/*
 * The slave-select edge driven transport.
 *
 * RUN ON HARDWARE AT 256 BYTES, and the header used to say it never had. On
 * 2026-11-29 the health gate passed on it, `whoami` crossed the byte pipe and
 * returned, and the transport carried every exchange. **It has NOT run at the
 * 1024 bytes it is now built for**: that needs driver patch 0008 on the other
 * side in the same change, because this side arms its transfer for exactly
 * X8H7X_EXCHANGE_BYTES and whichever side is left behind leaves the other
 * mid-transfer with nothing crossing afterwards and no error at either end.
 *
 * SPDX-License-Identifier: MIT
 *
 * This replaces a transport built on Zephyr's serial peripheral interface API,
 * which cannot express this protocol. The reasons are recorded in
 * docs/MEASURED.md and are worth restating because they decide the shape of
 * everything below:
 *
 *   - Arming through that API costs a mutex and a peripheral reconfiguration,
 *     which does not complete before the controller's next falling edge, so
 *     the exchange after it opens with an unarmed engine. Measured while this
 *     transport still followed the document's two-phase exchange: the
 *     peripheral armed too late and caught three of four header bytes -
 *     TSIZE 4, CTSIZE 1 - then waited forever. ONE PHASE WIDENS THAT WINDOW
 *     from the gap between two phases to a whole slave-select assertion, and
 *     the cost of missing it is unchanged.
 *   - `spi.h` has no slave-select callback of any kind for peripheral mode,
 *     and `spi_stm32.c` exposes no slave-select edge. There is no hook to
 *     re-arm at, and the peripheral path waits `K_FOREVER` by design.
 *   - Direct memory access is refused outright in peripheral mode by that
 *     driver: "SPI DMA is only supported for full-duplex controller mode".
 *
 * So the peripheral is driven directly here, and the exchange boundary is an
 * interrupt rather than something inferred from a completion.
 *
 * HOW THE EDGE IS AVAILABLE AT ALL. PA15 is the hardware slave-select input,
 * muxed to the serial peripheral by pin control. The external interrupt
 * controller watches a port and pin independently of that mux, and Zephyr's
 * `gpio_pin_interrupt_configure` only programs the interrupt controller - it
 * does NOT change the pin's mode, which was checked in `gpio_stm32.c` rather
 * than assumed. So the pin stays slave-select for the peripheral AND delivers
 * edges here.
 *
 *   `gpio_pin_configure_dt()` MUST NEVER BE CALLED ON THIS PIN. That is the
 *   call that would re-mux it to a plain input and silently take slave-select
 *   away from the peripheral.
 *
 * TWO INTERRUPTS, AND ONLY ONE OF THEM ACTS.
 *
 *   The PERIPHERAL's end-of-transfer interrupt drives the cycle: it asks the
 *   exchange state machine in shared/x8h7_xchg.c what to arm next, arms it,
 *   and wakes the thread. It does not parse, does not build, does not take a
 *   lock and does not touch the protocol layers. All of that happens on the
 *   thread, against the buffer set that is not being clocked - which is why
 *   there are two of each.
 *
 *   The SLAVE-SELECT edge only counts. It writes nothing to the peripheral.
 *   It is kept for the one case completion cannot see: the controller
 *   releasing chip select before the agreed length, which raises no
 *   end-of-transfer at all.
 *
 * THE EDGE USED TO DRIVE THE CYCLE, AND THAT WAS THE DEFECT. Measured
 * 2026-11-29: 217 of 336 times the handler ran, the controller had already
 * asserted chip select for the next exchange before the handler reached its
 * first register read - so aborting there destroyed a transfer in flight,
 * every time. Proved by arming once and touching nothing afterwards, which
 * delivered a complete 256-byte exchange with a valid header.
 *
 * THE BUFFERS ARE UNCACHED. This core has a data cache and the direct memory
 * access engine does not see through it, so a cached buffer gives the far end
 * stale bytes and gives this side bytes the engine already replaced. They are
 * placed in the uncached section rather than flushed and invalidated by hand,
 * because a flush in the arming path is exactly the work this design exists to
 * remove.
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/clock_control.h>
#include <zephyr/drivers/clock_control/stm32_clock_control.h>
#include <zephyr/drivers/dma.h>
#include <zephyr/drivers/dma/dma_stm32.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/pinctrl.h>
#include <zephyr/irq.h>
#include <zephyr/sys/barrier.h>

#include <stm32_ll_spi.h>

#include "x8h7.h"
#include "x8h7_xchg.h"

/* Provided by main.c, which owns the protocol layers above this one. */
size_t x8h7_build_outgoing(uint8_t *buf, size_t cap);
void x8h7_consume_incoming(const uint8_t *payload, uint16_t size);
int x8h7_bus_pending(void);

#define BUS_NODE  DT_NODELABEL(spi3)
#define USER_NODE DT_PATH(zephyr_user)

#if !DT_NODE_HAS_STATUS(BUS_NODE, okay)
#error "spi3 must be enabled: this transport drives its registers directly."
#endif

#if !DT_NODE_HAS_PROP(BUS_NODE, dmas)
#error "spi3 needs tx and rx dmas: this transport arms them per exchange, which \
is the entire reason it exists."
#endif

/*
 * The slave-select pin, named separately from the peripheral's pin control so
 * that the edge and the mux are obviously two different uses of one pin.
 */
#define NSS_GPIOS_NODE DT_PHANDLE_BY_IDX(USER_NODE, x8h7_nss_gpios, 0)
#if !DT_NODE_HAS_PROP(USER_NODE, x8h7_nss_gpios)
#error "zephyr,user needs x8h7-nss-gpios naming the slave-select pin, so the \
exchange boundary can be taken as an interrupt."
#endif

static const struct gpio_dt_spec nss = GPIO_DT_SPEC_GET(USER_NODE, x8h7_nss_gpios);

#if DT_NODE_HAS_PROP(USER_NODE, x8h7_req_gpios)
#define HAVE_REQ_LINE 1
static const struct gpio_dt_spec req_line =
	GPIO_DT_SPEC_GET(USER_NODE, x8h7_req_gpios);
#else
#define HAVE_REQ_LINE 0
#endif

PINCTRL_DT_DEFINE(BUS_NODE);

#define SPI_REG ((SPI_TypeDef *)DT_REG_ADDR(BUS_NODE))

/* ------------------------------------------------------------- buffers */

/*
 * Two sets, so the thread never writes the bytes being clocked. Uncached for
 * the reason in the file header.
 */
static uint8_t tx_buf[2][X8H7X_EXCHANGE_BYTES] __nocache __aligned(4);
static uint8_t rx_buf[2][X8H7X_EXCHANGE_BYTES] __nocache __aligned(4);

static struct x8h7x xchg;
static struct x8h7_stats bus_stats;
static uint32_t arm_failures;

/*
 * The completion-driven cycle's own counters.
 *
 * `eot_n` is exchanges the peripheral reported finished, and is the number
 * that says this transport is running at all. `nss_edges_n` is chip-select
 * releases seen. `spi_spurious_n` is this peripheral's interrupt firing for
 * something other than completion, which is where an overrun or underrun
 * shows up instead of being silent.
 *
 * eot_n climbing with nss_edges_n is a working link. nss_edges_n climbing
 * while eot_n stays put means exchanges are being started and not finished.
 */
static uint32_t eot_n;
static uint32_t nss_edges_n;
static uint32_t spi_spurious_n;

/*
 * Exchanges whose check field disagreed. THE QUALITY MEASUREMENT: a
 * throughput figure with no error count beside it says nothing about a link
 * running faster than its vendor configured it, which is what the clock
 * change this counter precedes is for.
 */
static uint32_t check_errors_n;
static uint32_t check_dropped_n;

/* Raised by the interrupt when an exchange finished; consumed by the thread. */
static K_SEM_DEFINE(exchange_done, 0, 1);

/* Which buffer set the completed exchange landed in, for the thread to read.
 * Written in the interrupt, read on the thread, one word, so it needs no
 * lock - but it does need to not be cached in a register across the wait. */
static volatile uint8_t completed_buf;

/* Whether that buffer's check field disagreed, handed over with it so the
 * thread never has to read a flag belonging to a later transfer. */
static volatile uint8_t completed_bad;

/*
 * How many payload bytes each buffer set is carrying, and therefore whether
 * anything is still waiting for a clock.
 *
 * WHY THIS IS NOT A QUESTION FOR THE PROTOCOL LAYER. Building empties its
 * queues, so asking them afterwards always answers "nothing pending" while a
 * reply sits in a buffer. And a reply reaches the buffer AFTER the arming for
 * the next exchange has already happened, so it leaves one exchange later
 * than the one that asked for it - the request line has to stay asserted
 * across that gap, or the reply waits for traffic that may never come and its
 * reader times out.
 *
 * Measured 2026-11-29: asserting on what was just built got the identity
 * reply out two attempts in three. Asserting on what is actually armed is
 * what closes the third.
 */
static volatile uint16_t tx_payload[2];

/* ----------------------------------------------------------------- DMA */

static const struct device *dma_tx_dev =
	DEVICE_DT_GET(DT_DMAS_CTLR_BY_NAME(BUS_NODE, tx));
static const struct device *dma_rx_dev =
	DEVICE_DT_GET(DT_DMAS_CTLR_BY_NAME(BUS_NODE, rx));

#define DMA_TX_CHANNEL DT_DMAS_CELL_BY_NAME(BUS_NODE, tx, channel)
#define DMA_RX_CHANNEL DT_DMAS_CELL_BY_NAME(BUS_NODE, rx, channel)
#define DMA_TX_SLOT    DT_DMAS_CELL_BY_NAME(BUS_NODE, tx, slot)
#define DMA_RX_SLOT    DT_DMAS_CELL_BY_NAME(BUS_NODE, rx, slot)

static struct dma_block_config tx_block;
static struct dma_block_config rx_block;
static struct dma_config tx_cfg;
static struct dma_config rx_cfg;

/*
 * Arm one exchange: abort whatever the peripheral was doing, start both
 * engines, declare the length, then enable the peripheral and let the engines
 * fill the queue before any clock arrives.
 *
 * CALLED FROM THE INTERRUPT. Everything here is register writes and
 * `dma_reload`, which exists so a configured channel can be given a new
 * address and length without reconfiguration. `dma_config` is not on this
 * path; it runs once at init.
 *
 * ==========================================================================
 * THE ORDER IS THE WHOLE POINT, AND IT IS NOW THE VENDOR'S ORDER.
 * ==========================================================================
 *
 * Taken from `HAL_SPI_TransmitReceive_DMA` in the vendor's own driver for this
 * part, which does: start the receive engine, start the transmit engine, set
 * the transfer size, then enable the peripheral LAST - and sets `CSTART` only
 * inside `if (hspi->Init.Mode == SPI_MODE_MASTER)`.
 *
 * WHY THIS ORDER WORKS. A peripheral-mode transmit engine cannot move a byte
 * until the peripheral is enabled, because the request that moves each byte
 * comes from the peripheral. So with both engines already started and their
 * requests already enabled in CFG1, enabling the peripheral is what releases
 * the first request - and it is served immediately, while the controller has
 * not yet asserted slave-select, let alone produced a clock edge. The queue
 * is therefore full before the first edge without anything being written by
 * hand.
 *
 * ==========================================================================
 * WHAT WAS HERE BEFORE, AND WHY IT WENT
 * ==========================================================================
 *
 * This function used to enable the peripheral FIRST, write the exchange's
 * first byte straight into the transmit register, and give the engine
 * `len - 1` bytes starting at the second. That existed to fix a real measured
 * failure: an even earlier version started the engines and then enabled the
 * peripheral and immediately set `CSTART`, which left the queue empty at the
 * first clock - thirty-five exchanges, under the document's two-phase
 * exchange, every header arriving complete and every payload short.
 *
 * MEASURED 2026-11-29, first hardware run: the primed version moved NOTHING.
 * Both engines sat at their full remaining counts with their enable bits set,
 * the receive buffer was all zeros, and 24 slave-select edges were counted.
 * See docs/MEASURED.md.
 *
 * The prime was a patch for a window that the old ordering created. Enabling
 * the peripheral before the engines are running is what leaves the queue
 * empty; arming first removes the window, so the hand-written byte has
 * nothing left to fix and the engine gets the whole buffer.
 *
 * `CSTART` IS NOT SET HERE AT ALL. The vendor's driver sets it only for a
 * controller, and the reference header describes it as "Start effective
 * transfer on wire for Master configuration". A previous comment in this file
 * asserted the opposite - that in peripheral mode it is a gate the hardware
 * needs before it will look at the clock - and that claim had no support in
 * the vendor's code, which never sets it for a peripheral.
 */
static void arm_exchange(const struct x8h7x_arm *a)
{
	SPI_TypeDef *spi = SPI_REG;
	const uint8_t *src = &tx_buf[a->buf][a->offset];
	int rc;

	/*
	 * ------------------------------------------------------------------
	 * ABORT. Not just clearing the enable bit.
	 * ------------------------------------------------------------------
	 *
	 * `SPI_AbortTransfer` in the silicon vendor's driver clears the enable
	 * bit, GATES BOTH ENGINE REQUESTS, and clears every status flag. This
	 * path used to do only the first of those, and left the request lines
	 * enabled permanently from initialization - so the peripheral could be
	 * asserting a stale request while the engines were being reloaded
	 * underneath it, and a flag latched by the previous attempt was never
	 * cleared by anything.
	 */
	LL_SPI_Disable(spi);
	LL_SPI_DisableDMAReq_TX(spi);
	LL_SPI_DisableDMAReq_RX(spi);
	LL_SPI_DisableIT_EOT(spi);
	LL_SPI_DisableIT_OVR(spi);
	LL_SPI_DisableIT_UDR(spi);

	/* Every flag the vendor's abort clears, in the same order. These are
	 * write-to-clear, so clearing one that was not set costs nothing. */
	LL_SPI_ClearFlag_EOT(spi);
	LL_SPI_ClearFlag_TXTF(spi);
	LL_SPI_ClearFlag_OVR(spi);
	LL_SPI_ClearFlag_UDR(spi);
	LL_SPI_ClearFlag_FRE(spi);
	LL_SPI_ClearFlag_MODF(spi);
	LL_SPI_ClearFlag_SUSP(spi);

	/*
	 * ------------------------------------------------------------------
	 * ARM. Each engine started, then ITS OWN request enabled.
	 * ------------------------------------------------------------------
	 *
	 * The order is the vendor's: start the engine, then open the request
	 * line to it. Opening the request before the engine is running is what
	 * lets the peripheral ask for a byte that nothing is listening for.
	 */

	/* Receive first, because it has nowhere to put a byte until armed, and
	 * the first byte arrives on the same edge as the first one sent. */
	rc = dma_reload(dma_rx_dev, DMA_RX_CHANNEL,
			(uint32_t)LL_SPI_DMA_GetRxRegAddr(spi),
			(uint32_t)&rx_buf[a->buf][a->offset], a->len);
	if (rc < 0) {
		arm_failures++;
		return;
	}
	if (dma_start(dma_rx_dev, DMA_RX_CHANNEL) < 0) {
		arm_failures++;
		return;
	}
	LL_SPI_EnableDMAReq_RX(spi);

	/* Transmit gets the WHOLE buffer: no byte is written by hand, so there
	 * is no length to adjust and nothing to account for against the
	 * transfer size. */
	rc = dma_reload(dma_tx_dev, DMA_TX_CHANNEL,
			(uint32_t)src,
			(uint32_t)LL_SPI_DMA_GetTxRegAddr(spi), a->len);
	if (rc < 0) {
		arm_failures++;
		return;
	}
	if (dma_start(dma_tx_dev, DMA_TX_CHANNEL) < 0) {
		arm_failures++;
		return;
	}
	LL_SPI_EnableDMAReq_TX(spi);

	LL_SPI_SetTransferSize(spi, a->len);

	/*
	 * The completion interrupt, re-enabled per exchange because the abort
	 * above disabled it. This is what drives the cycle; without it the
	 * peripheral finishes an exchange and nothing ever hears about it.
	 *
	 * The error interrupts come with it so an overrun or underrun arrives
	 * as a count rather than as a link that has quietly stopped.
	 */
	LL_SPI_EnableIT_EOT(spi);
	LL_SPI_EnableIT_OVR(spi);
	LL_SPI_EnableIT_UDR(spi);

	/*
	 * ENABLED LAST. Both engines are running and both request lines are
	 * open, so the transmit request is raised and served the moment the
	 * peripheral comes up - before the controller's next falling edge. The
	 * fence makes that write visible before this handler returns.
	 */
	LL_SPI_Enable(spi);
	barrier_dsync_fence_full();
}

/* ------------------------------------------------ the exchange boundary */

static struct gpio_callback nss_cb;

/*
 * Slave-select went high: an exchange ended.
 *
 * HOW MANY BYTES MOVED IS READ FROM THE PERIPHERAL, not assumed from what was
 * armed. The remaining-count register is what told us, on hardware, that a
 * previous design had caught three of four header bytes - and a transport that
 * assumed four would have reported a clean exchange of garbage.
 */
/*
 * ==========================================================================
 * COMPLETION DRIVES THE CYCLE. THE PIN EDGE ONLY REPORTS.
 * ==========================================================================
 *
 * The peripheral raises end-of-transfer when it has moved the frames it was
 * armed for, and THAT is what hands the buffer up and arms the next exchange.
 * It cannot fire part way through a transfer, because it is the end of one.
 *
 * WHY IT IS NOT THE PIN EDGE ANY MORE. It used to be, and that was the
 * defect. Measured 2026-11-29: the handler ran on chip-select release and its
 * first act was to abort - and 217 of 336 times the controller had ALREADY
 * asserted chip select for the next transfer before the handler reached its
 * first register read. So each exchange was torn down while the following one
 * was running, forever. Proved by arming once and touching nothing
 * afterwards: a full 256-byte exchange completed both directions with a valid
 * header and end-of-transfer set. See docs/MEASURED.md.
 *
 * WHAT THE PIN EDGE IS STILL FOR. A SHORT exchange - the controller releasing
 * chip select before the agreed length - never raises end-of-transfer, so
 * completion alone cannot see it. The edge handler counts those. It does not
 * abort and does not re-arm, because that is exactly what destroyed the link.
 *
 * KNOWN GAP, written down rather than guessed at: a genuinely short exchange
 * leaves the peripheral armed and waiting with no completion coming, so the
 * link stalls until something re-arms it. Recovery belongs on the thread with
 * a timeout, where it can act on a stall it has confirmed rather than on an
 * edge it has misread. Not built; the counter is what will show whether it is
 * ever needed.
 */

/*
 * ==========================================================================
 * X8H7_ARM_ONCE - A MEASUREMENT, NOT A MODE. Leave it 0 for normal operation.
 * ==========================================================================
 *
 * Set to 1 and this handler only counts: it does not read the counters, does
 * not abort, does not re-arm, and does not touch the peripheral at all. One
 * exchange is armed at startup and then left completely alone.
 *
 * WHAT IT SEPARATES. After four images the receive path had never captured a
 * frame - `RXP` clear, `RXPLVL` zero, `OVR` clear, receive buffer all zeros -
 * while the application processor's controller was clocking 256 bytes per
 * transfer, thousands of times, with no errors of its own. Two explanations
 * remained and no register could tell them apart:
 *
 *   the peripheral cannot receive in this configuration at all
 *   the peripheral can, and this handler destroys each transfer
 *
 * With this set to 1, nothing of ours runs during or after a transfer. If the
 * receive buffer then holds a real superframe header, the peripheral was
 * always fine and the arming path is the fault. If it stays zero, the fault
 * is in the configuration and the arming path was never the problem.
 *
 * It is kept rather than deleted because it is the only way to ask that
 * question, and the question will come back whenever this transport is
 * changed.
 */
#define X8H7_ARM_ONCE 0

/*
 * End of transfer: the peripheral has moved every frame it was armed for.
 *
 * THIS IS THE ONLY PLACE THAT RE-ARMS. It runs after the last clock of an
 * exchange, so it cannot tear down a transfer that is still going - which is
 * the whole reason the cycle moved here off the pin edge.
 */
static void x8h7_spi_isr(const void *arg)
{
	SPI_TypeDef *spi = SPI_REG;
	struct x8h7x_arm next;
	uint16_t armed;
	uint16_t remaining;
	uint16_t moved;
	uint8_t finished_buf;
	uint8_t check_bad = 0u;

	ARG_UNUSED(arg);

	if (!LL_SPI_IsActiveFlag_EOT(spi)) {
		/*
		 * Something else woke this. The error flags are enabled so an
		 * overrun or underrun is visible rather than silent; count it
		 * and clear, because a flag left set would re-enter this
		 * handler forever.
		 */
		spi_spurious_n++;
		LL_SPI_ClearFlag_OVR(spi);
		LL_SPI_ClearFlag_UDR(spi);
		LL_SPI_ClearFlag_FRE(spi);
		LL_SPI_ClearFlag_MODF(spi);
		return;
	}

	LL_SPI_ClearFlag_EOT(spi);
	LL_SPI_ClearFlag_TXTF(spi);
	eot_n++;

#if X8H7_CHECK_FIELD == X8H7_CHECK_FIELD_CRC16
	/*
	 * THE CHECK FIELD DISAGREED, so what arrived is not what was sent.
	 *
	 * Read before anything else is decided about this exchange, because
	 * the flag belongs to the transfer that just ended and the next one
	 * can start during this handler.
	 *
	 * The payload is NOT parsed. Its header would very likely still check
	 * out - four bytes guarded by one exclusive-or of the length - so
	 * passing it on would deliver corrupted subframes to peripherals that
	 * have nothing of their own over them.
	 *
	 * NOT A STALL. The exchange is counted and the cycle continues; the
	 * controller reissues a request whose answer it did not get, and the
	 * next exchange carries it. Stopping here would turn one corrupted
	 * transfer into a dead link.
	 */
	check_bad = LL_SPI_IsActiveFlag_CRCERR(spi) ? 1u : 0u;
	if (check_bad) {
		LL_SPI_ClearFlag_CRCERR(spi);
		check_errors_n++;
	}
#endif

	/* Read what moved rather than assuming the full length: the count is
	 * what told us, on hardware, that a previous design reported a clean
	 * exchange of data it had never received. */
	armed = (uint16_t)LL_SPI_GetTransferSize(spi);
	remaining = (uint16_t)LL_SPI_GetRemainingDataFrames(spi);
	moved = (remaining > armed) ? 0u : (uint16_t)(armed - remaining);

	finished_buf = xchg.active;

	if (x8h7x_exchange_done(&xchg, moved, &next)) {
		completed_buf = finished_buf;
		completed_bad = check_bad;
		/* That set's payload has been clocked out, so it is no longer
		 * waiting for anything. */
		tx_payload[finished_buf] = 0u;
		/* Arm before waking anyone: the controller may start the next
		 * exchange immediately and does not wait for a thread. */
		arm_exchange(&next);
		k_sem_give(&exchange_done);
		return;
	}

	arm_exchange(&next);
}

static void nss_rising(const struct device *port, struct gpio_callback *cb,
		       gpio_port_pins_t pins)
{
	ARG_UNUSED(port);
	ARG_UNUSED(cb);
	ARG_UNUSED(pins);

#if X8H7_ARM_ONCE
	xchg.stats.short_exchanges++;
	return;
#endif

	/*
	 * REPORT ONLY. No abort, no re-arm, nothing written to the peripheral.
	 *
	 * End-of-transfer owns the cycle. This handler exists for the one case
	 * completion cannot see: the controller releasing chip select before
	 * the agreed length, which raises no completion at all.
	 *
	 * It does not try to tell a short exchange from a complete one here.
	 * By the time it runs the next transfer is often already under way, so
	 * the peripheral's counters describe THAT transfer rather than the one
	 * that just ended - which is how reading them here produced a figure
	 * for bytes moved that no engine, buffer or error flag agreed with.
	 * The edge is counted; completion reports the lengths.
	 */
	nss_edges_n++;
}

/* -------------------------------------------------------- the request line */

static void request_release(void)
{
#if HAVE_REQ_LINE
	gpio_pin_set_dt(&req_line, 0);
#endif
}

static void request_assert(void)
{
#if HAVE_REQ_LINE
	/*
	 * A deliberate falling edge. The controller's interrupt is edge
	 * triggered - `/proc/interrupts` reports `Edge` for it, overriding
	 * what the host device tree says - so asserting a line that is
	 * already asserted produces nothing at all.
	 */
	gpio_pin_set_dt(&req_line, 0);
	k_busy_wait(1);
	gpio_pin_set_dt(&req_line, 1);
#endif
}

/* ------------------------------------------------------------- the thread */

#define SLAVE_STACK 2048
#define SLAVE_PRIORITY 3

static K_THREAD_STACK_DEFINE(slave_stack, SLAVE_STACK);
static struct k_thread slave_thread;

/*
 * Build a superframe into a buffer set and declare the maximum payload.
 *
 * THE DECLARED LENGTH IS ALWAYS THE MAXIMUM, which is what keeps every
 * exchange the same size, so the next one can be armed without reading the
 * bytes that just arrived. The subframes are self-delimiting, so the trailing
 * zeros are simply not subframes.
 */
static uint16_t build_into(uint8_t which)
{
	size_t total;
	uint16_t payload;

	total = x8h7_build_outgoing(tx_buf[which], X8H7X_EXCHANGE_BYTES);
	if (total < X8H7_HDR_BYTES) {
		total = X8H7_HDR_BYTES;
	}
	payload = (uint16_t)(total - X8H7_HDR_BYTES);

	/* Clear the rest of the region so no previous exchange's bytes are
	 * clocked out behind this one's subframes. */
	if (payload < X8H7X_PAYLOAD_BYTES) {
		memset(&tx_buf[which][X8H7_HDR_BYTES + payload], 0,
		       X8H7X_PAYLOAD_BYTES - payload);
	}

	/*
	 * DECLARE WHAT WAS BUILT, NOT THE MAXIMUM.
	 *
	 * This used to always declare the full region, on the reasoning that a
	 * constant declared length keeps the arming free of any dependence on
	 * the bytes just received. That reasoning does not apply: the arming
	 * uses the peripheral's transfer size, which is constant regardless,
	 * and the declared length only tells the other end how many payload
	 * bytes to parse.
	 *
	 * And always declaring the maximum made every frame illegal. The
	 * application processor's driver bounds the declared size at
	 * `X8H7_PKT_SIZE`, which is the exchange less EIGHT - 248 at this
	 * size - while the full region is the exchange less the four-byte
	 * header, 252. So every frame this side built declared 252 and was
	 * discarded by the driver's own header check:
	 *
	 *     x8h7: header claims 252 bytes, buffer holds 248, discarded
	 *
	 * Found 2026-11-29, by the header validation this project added to
	 * that driver, which counted 177 discards before anything else noticed
	 * - see docs/MEASURED.md.
	 *
	 * Declaring the real length also means the other end parses only the
	 * subframes that exist instead of walking the whole region.
	 */
	x8h7_write_header(tx_buf[which], payload);

	/* Recorded so the request line can be held until this actually goes
	 * out, and returned for the caller's convenience. */
	tx_payload[which] = payload;
	return payload;
}

/* Is any buffer set still holding payload that has not been clocked out? */
static inline int tx_waiting(void)
{
	return (tx_payload[0] != 0u) || (tx_payload[1] != 0u);
}

static void slave_loop(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	for (;;) {
		uint8_t done;
		uint8_t bad;
		uint16_t built;
		uint16_t their_payload = 0;

		k_sem_take(&exchange_done, K_FOREVER);
		done = completed_buf;
		bad = completed_bad;

		request_release();

		/*
		 * A FAILED CHECK FIELD IS COUNTED AND THE PAYLOAD DROPPED.
		 *
		 * Dropped before the header is even read: a four-byte header
		 * guarded by one exclusive-or of its own length will usually
		 * still check out over corrupted bytes, so parsing it would
		 * hand damaged subframes to peripherals that have no check of
		 * their own.
		 */
		if (bad) {
			check_dropped_n++;
			goto build;
		}

		/* Parse the header AFTER the fact, off the arming path. */
		if (x8h7_parse_header(rx_buf[done], &their_payload,
				      &bus_stats) == X8H7_OK &&
		    their_payload > 0u) {
			uint16_t got = their_payload > X8H7X_PAYLOAD_BYTES
				     ? X8H7X_PAYLOAD_BYTES : their_payload;

			x8h7_consume_incoming(&rx_buf[done][X8H7_HDR_BYTES], got);
		}

build:
		/* Fill the set that is not being clocked, then publish it. */
		built = build_into(x8h7x_build_target(&xchg));
		x8h7x_buffer_ready(&xchg);

		/*
		 * ASK FOR AN EXCHANGE WHILE ANYTHING IS STILL WAITING TO GO.
		 *
		 * `tx_waiting` covers both buffer sets, which is what matters:
		 * a reply built now is armed for the exchange AFTER the one
		 * already armed, so the line has to stay asserted until it has
		 * actually been clocked rather than until it has been built.
		 *
		 * `built` is folded in so a payload built this pass counts
		 * immediately, without depending on the interrupt that clears
		 * the other set having run yet.
		 */
		if (built > 0u || tx_waiting() || x8h7_bus_pending() != 0) {
			request_assert();
		}
	}
}

/* ---------------------------------------------------------------- startup */

static int configure_peripheral(void)
{
	SPI_TypeDef *spi = SPI_REG;
	struct stm32_pclken pclken[] = STM32_DT_CLOCKS(BUS_NODE);
	const struct device *clk = DEVICE_DT_GET(STM32_CLOCK_CONTROL_NODE);
	int rc;

	/*
	 * The bus clock, and then the kernel clock source. The second entry
	 * matters: the silicon's device tree points this peripheral's kernel
	 * clock at a phase-locked loop, this board runs none, and selecting an
	 * absent source is what made the stock driver refuse to initialize at
	 * all. The board device tree re-points it; this applies that choice.
	 */
	rc = clock_control_on(clk, (clock_control_subsys_t)&pclken[0]);
	if (rc < 0) {
		return rc;
	}
	if (ARRAY_SIZE(pclken) > 1) {
		rc = clock_control_configure(clk,
					     (clock_control_subsys_t)&pclken[1],
					     NULL);
		if (rc < 0) {
			return rc;
		}
	}

	rc = pinctrl_apply_state(PINCTRL_DT_DEV_CONFIG_GET(BUS_NODE),
				 PINCTRL_STATE_DEFAULT);
	if (rc < 0) {
		return rc;
	}

	LL_SPI_Disable(spi);

	LL_SPI_SetMode(spi, LL_SPI_MODE_SLAVE);
	LL_SPI_SetClockPolarity(spi, LL_SPI_POLARITY_LOW);     /* mode 0 */
	LL_SPI_SetClockPhase(spi, LL_SPI_PHASE_1EDGE);
	LL_SPI_SetTransferBitOrder(spi, LL_SPI_MSB_FIRST);
	LL_SPI_SetDataWidth(spi, LL_SPI_DATAWIDTH_8BIT);
	LL_SPI_SetTransferDirection(spi, LL_SPI_FULL_DUPLEX);

#if X8H7_CHECK_FIELD == X8H7_CHECK_FIELD_CRC16
	/*
	 * THE CHECK FIELD, IN THE PERIPHERAL'S OWN REGISTER.
	 *
	 * It costs this core nothing: the shift register computes it as the
	 * bits go past. Two bytes follow the payload on every exchange and are
	 * NOT counted in the transfer size - the silicon vendor's own driver
	 * writes the data count there and never adds for this, so the engines
	 * stay programmed for the payload alone and never see these bytes.
	 *
	 * Written while the peripheral is disabled, which is the only time the
	 * enable bit may move, and left alone by `arm_exchange` afterwards.
	 */
	LL_SPI_SetCRCWidth(spi, LL_SPI_CRC_16BIT);
	/* The register form, with the leading term written out. Passing the
	 * bare polynomial here is what made the part append a value no
	 * standard check could produce - see X8H7_CHECK_POLY_REG.
	 */
	LL_SPI_SetCRCPolynomial(spi, X8H7_CHECK_POLY_REG);
	LL_SPI_SetTxCRCInitPattern(spi, LL_SPI_TXCRCINIT_ALL_ONES_PATTERN);
	LL_SPI_SetRxCRCInitPattern(spi, LL_SPI_RXCRCINIT_ALL_ONES_PATTERN);
	LL_SPI_EnableCRC(spi);
#else
	LL_SPI_DisableCRC(spi);
#endif

	/*
	 * ==================================================================
	 * SOFTWARE SLAVE-SELECT, WHICH IS WHAT THE VENDOR'S FIRMWARE USES.
	 * ==================================================================
	 *
	 * `SPI_NSS_SOFT` in `MX_SPI3_Init` of the vendor's own coprocessor
	 * firmware, which runs on this board, on these pins, against this
	 * controller driver - re-proved on 2026-11-29 by reverting to it and
	 * watching the link answer immediately.
	 *
	 * WHAT IT CHANGES. With software management the peripheral does not
	 * gate shifting on its slave-select input at all: it shifts on the
	 * clock, and the exchange is bounded by the transfer size. With
	 * hardware management - which is what this line used to select - the
	 * peripheral requires its own slave-select input to be asserted
	 * before it will shift, and on this board it never shifted.
	 *
	 * MEASURED 2026-11-29. With hardware slave-select: the peripheral
	 * enabled, pins muxed, queue full, 24 slave-select edges counted, and
	 * both engines still at their full counts with the receive buffer all
	 * zeros. Not one frame moved in either direction. See
	 * docs/MEASURED.md.
	 *
	 * THE EDGE INTERRUPT IS UNAFFECTED. It comes from the external
	 * interrupt controller, which watches the pin independently of which
	 * peripheral owns it - that was proved by the same measurement, where
	 * edges were counted while the data path was dead. So this side still
	 * learns when an exchange ended and still re-arms on it.
	 *
	 * The vendor also leaves PA15 as a plain input rather than handing it
	 * to this peripheral. That is consistent with software management
	 * ignoring the pin, and is not required for the bus to work.
	 */
	LL_SPI_SetNSSMode(spi, LL_SPI_NSS_SOFT);

	/*
	 * THE ENGINE REQUEST LINES ARE NOT OPENED HERE ANY MORE. They used to
	 * be enabled once, at initialization, and left on for the life of the
	 * firmware. `arm_exchange` now gates them per exchange, the way the
	 * silicon vendor's driver does: closed while the engines are reloaded,
	 * and each one opened immediately after its own engine is started.
	 *
	 * Leaving them open across a reload means the peripheral can raise a
	 * request against an engine that is being reprogrammed underneath it.
	 */

	return 0;
}

static int configure_dma(void)
{
	if (!device_is_ready(dma_tx_dev) || !device_is_ready(dma_rx_dev)) {
		return -ENODEV;
	}

	/*
	 * Configured ONCE, here. Everything on the arming path afterwards is
	 * `dma_reload`, which changes address and length on an already
	 * configured channel. That distinction is the point of this file: a
	 * full reconfiguration between exchanges does not finish before the
	 * controller's next falling edge, so the exchange after it opens with
	 * an unarmed engine.
	 */
	tx_block.source_address = (uint32_t)&tx_buf[0][0];
	tx_block.dest_address = (uint32_t)LL_SPI_DMA_GetTxRegAddr(SPI_REG);
	tx_block.block_size = X8H7_HDR_BYTES;
	tx_block.source_addr_adj = DMA_ADDR_ADJ_INCREMENT;
	tx_block.dest_addr_adj = DMA_ADDR_ADJ_NO_CHANGE;

	tx_cfg.dma_slot = DMA_TX_SLOT;
	tx_cfg.channel_direction = MEMORY_TO_PERIPHERAL;
	tx_cfg.source_data_size = 1;
	tx_cfg.dest_data_size = 1;
	tx_cfg.source_burst_length = 1;
	tx_cfg.dest_burst_length = 1;
	tx_cfg.block_count = 1;
	tx_cfg.head_block = &tx_block;
	tx_cfg.complete_callback_en = 0;

	rx_block.source_address = (uint32_t)LL_SPI_DMA_GetRxRegAddr(SPI_REG);
	rx_block.dest_address = (uint32_t)&rx_buf[0][0];
	rx_block.block_size = X8H7_HDR_BYTES;
	rx_block.source_addr_adj = DMA_ADDR_ADJ_NO_CHANGE;
	rx_block.dest_addr_adj = DMA_ADDR_ADJ_INCREMENT;

	rx_cfg.dma_slot = DMA_RX_SLOT;
	rx_cfg.channel_direction = PERIPHERAL_TO_MEMORY;
	rx_cfg.source_data_size = 1;
	rx_cfg.dest_data_size = 1;
	rx_cfg.source_burst_length = 1;
	rx_cfg.dest_burst_length = 1;
	rx_cfg.block_count = 1;
	rx_cfg.head_block = &rx_block;
	rx_cfg.complete_callback_en = 0;

	if (dma_config(dma_tx_dev, DMA_TX_CHANNEL, &tx_cfg) < 0) {
		return -EIO;
	}
	if (dma_config(dma_rx_dev, DMA_RX_CHANNEL, &rx_cfg) < 0) {
		return -EIO;
	}
	return 0;
}

int x8h7_bus_start(void)
{
	struct x8h7x_arm first;
	int rc;

	rc = configure_peripheral();
	if (rc < 0) {
		return rc;
	}

	rc = configure_dma();
	if (rc < 0) {
		return rc;
	}

	if (!gpio_is_ready_dt(&nss)) {
		return -ENODEV;
	}
#if HAVE_REQ_LINE
	if (!gpio_is_ready_dt(&req_line)) {
		return -ENODEV;
	}
	if (gpio_pin_configure_dt(&req_line, GPIO_OUTPUT_INACTIVE) < 0) {
		return -EIO;
	}
#endif

	/*
	 * BUILD BEFORE ARMING. The controller can clock an exchange at any
	 * moment after this point, and an unbuilt buffer would be transmitted
	 * as a superframe whose header and body disagree - which nothing in
	 * this protocol can detect, since its only checksum covers the length.
	 */
	/* Nothing to ask for yet: the request line is for a reply waiting to
	 * go out, and at startup there is none. */
	(void)build_into(0);
	x8h7x_init(&xchg, &first);

	/*
	 * The edge, configured WITHOUT touching the pin's mode. Note there is
	 * no `gpio_pin_configure_dt` on this pin anywhere in this file: that
	 * call would re-mux it from slave-select to a plain input and take the
	 * framing away from the peripheral. Checked in `gpio_stm32.c`, which
	 * programs only the interrupt controller here.
	 */
	gpio_init_callback(&nss_cb, nss_rising, BIT(nss.pin));
	rc = gpio_add_callback(nss.port, &nss_cb);
	if (rc < 0) {
		return rc;
	}
	/*
	 * THE PHYSICAL rising edge, which is chip select being released.
	 *
	 * `GPIO_INT_EDGE_RISING` does not carry `GPIO_INT_LEVELS_LOGICAL`, and
	 * the framework applies the active-low inversion only when that bit is
	 * present - so declaring this pin active-low in the device tree does
	 * not flip the trigger. Confirmed in silicon rather than read off the
	 * header: `EXTI_RTSR1` bit 15 set, `EXTI_FTSR1` bit 15 clear.
	 */
	rc = gpio_pin_interrupt_configure_dt(&nss, GPIO_INT_EDGE_RISING);
	if (rc < 0) {
		return rc;
	}

	/*
	 * The peripheral's own interrupt, which is what drives the exchange
	 * cycle. Connected before the first arming, because `arm_exchange`
	 * enables the completion interrupt and a pending one with no handler
	 * installed would fault.
	 */
	IRQ_CONNECT(DT_IRQN(BUS_NODE), DT_IRQ(BUS_NODE, priority),
		    x8h7_spi_isr, NULL, 0);
	irq_enable(DT_IRQN(BUS_NODE));

	arm_exchange(&first);

	k_thread_create(&slave_thread, slave_stack,
			K_THREAD_STACK_SIZEOF(slave_stack), slave_loop,
			NULL, NULL, NULL, SLAVE_PRIORITY, 0, K_NO_WAIT);
	k_thread_name_set(&slave_thread, "x8h7_slave");
	return 0;
}

const struct x8h7x_stats *x8h7_xchg_stats(void)
{
	return &xchg.stats;
}

uint32_t x8h7_arm_failures(void)
{
	return arm_failures;
}

/*
 * Exchanges the peripheral's check field rejected, and how many payloads were
 * dropped as a result. The two are reported separately rather than as one
 * number: they differ when a rejected exchange was also short, and a single
 * figure would hide which of the two happened.
 */
void x8h7_check_counts(uint32_t *errors, uint32_t *dropped)
{
	if (errors != NULL) {
		*errors = check_errors_n;
	}
	if (dropped != NULL) {
		*dropped = check_dropped_n;
	}
}

/* Which check field this image was built with, so the report says what it
 * measured rather than leaving a zero to be read as "no errors". */
int x8h7_check_field(void)
{
	return X8H7_CHECK_FIELD;
}
