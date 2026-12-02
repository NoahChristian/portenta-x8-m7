/*
 * The slave-select edge driven transport.
 *
 * SUPERSEDED, 2026-12-01: THE EXCHANGE LENGTH IS NEGOTIATED AT RUNTIME, so
 * the paragraph below is history rather than instruction. It has run on
 * hardware at 256, at 1024 and at 4096; driver patch 0008 is applied; and
 * this side no longer arms X8H7X_EXCHANGE_BYTES - it arms the length in
 * force, which either end can change without a flash. The requirement that
 * the two sides move "in the same change" is exactly what patch 0014 and the
 * `exch` verb remove. What has NOT changed is that they must agree at every
 * instant; what changed is that recovering from a disagreement no longer
 * needs a reflash. Kept because the measurement it records is still the
 * provenance for this transport working at all.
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
#include <zephyr/cache.h>
#include <zephyr/linker/section_tags.h>
#include <zephyr/kernel/thread_stack.h>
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

/*
 * The back-pressure line. Asserted while a finished exchange is waiting for
 * the thread, so the controller holds off starting the next one rather than
 * overwriting the handoff - the path that produces `rx_dropped`.
 *
 * IT IS ONLY HALF THE MECHANISM, AND THE HALF THAT IS SAFE ALONE. Driving
 * this line costs nothing if the controller ignores it, which the running
 * driver does today: the bridge claims the pin at probe and never reads it.
 * So this firmware can ship before the driver patch, and the driver patch can
 * ship before this firmware, and neither order breaks the link - unlike the
 * exchange length, where both ends must change together or the peripheral
 * stalls mid-transfer.
 */
static const struct gpio_dt_spec flow_line =
	GPIO_DT_SPEC_GET(USER_NODE, x8h7_flow_gpios);

/* How often this side has told the controller it is not ready, and whether
 * it is saying so now, so the effect of the mechanism is a measurement
 * rather than a claim.
 *
 * NAMED FOR WHAT IT MEANS RATHER THAN FOR THE WIRE. It counted `asserts`,
 * which describes a pin being driven and leaves a reader to work out what
 * that asks for. Holding off is the thing being counted, and the controller
 * side counts the matching pauses. */
static uint32_t flow_holdoff_n;
static volatile uint8_t flow_held;

/* A deliberate hold, commanded over the link so the controller's side of the
 * mechanism can be seen to fire. Declared here rather than beside
 * `x8h7_flow_hold` below because the thread's release path has to check it:
 * releasing on handoff while a commanded hold is in force would drop the line
 * the test is waiting to observe. */
static uint32_t flow_hold_until;
static uint8_t flow_hold_active;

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
/*
 * SIZED FOR THE MAXIMUM, NOT FOR THE LENGTH IN FORCE, because the length is
 * negotiated at runtime and a buffer cannot be resized while the controller
 * may begin an exchange at any moment. Four of them at the maximum is the
 * standing cost of being able to change the length at all.
 *
 * Non-cached because the memory-access engine and this core's data cache
 * would otherwise disagree about what is in them: a write sitting in the
 * cache is clocked out as whatever the memory underneath still held. The
 * controller at the other end does its own cache maintenance per transfer
 * instead, which is a per-byte cost it pays and this side does not.
 */
/*
 * CACHED, WITH MAINTENANCE BY HAND - changed 2026-12-01, and measured
 * rather than assumed.
 *
 * Uncached was the safe choice and it was expensive: with the work brackets
 * added, parsing one 1024-byte exchange cost 1472 of 1505 microseconds at a
 * 120 MHz core, which is 178 core cycles for every payload byte, against a
 * table lookup and a copy that should need about ten. Building showed the
 * same shape at long lengths - 3113 microseconds of a 3800 microsecond pass
 * at 16384 bytes, nearly all of it zeroing padding. Both figures are reads
 * and writes crossing the bus one access at a time with no line fill, which
 * is what uncached memory means on this part.
 *
 * So the maintenance is done here instead, once per exchange over the
 * length that was actually clocked, rather than per byte by the hardware:
 *
 *   - the incoming buffer is INVALIDATED after the engine has filled it and
 *     before this core reads it, or a stale line shadows what arrived
 *   - the outgoing buffer is FLUSHED after this core fills it and before
 *     the engine reads it, or the engine clocks what memory held before
 *
 * GET EITHER ORDER WRONG AND THE FAILURE IS SILENT, which is why the
 * previous choice was uncached. The check field is what makes it loud: a
 * flush that did not happen clocks stale bytes, and the controller counts
 * them as a check error rather than delivering them.
 *
 * ALIGNED AND PADDED TO A CACHE LINE. A line is 32 bytes on this core and
 * invalidating a range discards whole lines, so two buffers sharing a line
 * would let maintenance on one throw away the other's bytes. The stride
 * rounds the exchange maximum up to a line so buffer 1 starts on its own.
 */
#define XCHG_LINE    32u
#define XCHG_STRIDE  ROUND_UP(X8H7X_EXCHANGE_MAX, XCHG_LINE)

/*
 * SPLIT, AND THE SPLIT IS MEASURED. Caching both directions was tried at a
 * 120 MHz core on 2026-12-01 and only one direction gained:
 *
 *   parse, 16384 bytes   665 -> 325 us   cached wins, a clear halving
 *   build, 16384 bytes  3113 -> 3463 us  cached LOSES
 *
 * Caching the outgoing buffer cannot win, which is obvious once measured:
 * this core writes every byte of it, so the flush writes every line back
 * and the bus carries exactly what the uncached writes carried, with the
 * maintenance walk added on top. The incoming buffer is read, where a line
 * fill serves 32 bytes for one bus access.
 *
 * So the outgoing buffer stays uncached and needs no maintenance, and the
 * incoming one is cached and is invalidated before each read.
 */
static uint8_t tx_buf[2][X8H7X_EXCHANGE_MAX] __nocache __aligned(4);
static uint8_t rx_buf[2][XCHG_STRIDE] __aligned(XCHG_LINE);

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
 * How many bytes that buffer was armed for, handed over for the same reason
 * as the flag above and for a sharper one.
 *
 * THE LENGTH IN FORCE IS NOT THIS LENGTH once a size change is staged. The
 * completion handler applies a staged length and then releases the
 * semaphore, so by the time the thread looks, `x8h7x_exchange_size` reports
 * the length the NEXT exchange will use. A thread that bounds the buffer it
 * is holding by that number bounds it by the wrong one, in the unsafe
 * direction on every increase. Read from the peripheral's own transfer-size
 * register so it is what the hardware was told to move.
 */
static volatile uint16_t completed_len;

/*
 * Set when a completed exchange is waiting for the thread, cleared once the
 * thread has taken it.
 *
 * WHAT IT IS FOR: counting what the semaphore hides. `exchange_done` has a
 * limit of one, so when two exchanges complete before the thread runs the
 * second `k_sem_give` is absorbed - but the handoff variables are overwritten,
 * so the first buffer is never parsed and, before this, nothing said so. The
 * run-of-invalid detector counts exchanges the thread SAMPLED rather than
 * exchanges that happened, so a dropped buffer silently widens the window the
 * fallback is measuring over.
 *
 * It is diagnostic and approximate: the clear on the thread races the set in
 * the interrupt, so a drop at that instant may be missed. It is read to find
 * out whether drops happen at all, which it answers, rather than to account
 * for every one.
 */
static volatile uint8_t completed_pending;
static uint32_t rx_dropped_n;

/*
 * Received headers declaring more than the exchange actually carried.
 *
 * THE MISMATCH COUNTER. With the check field off this is the only sign that
 * the two ends disagree about the length, so it is the one to read when a
 * link is up and delivering nothing usable.
 */
static uint32_t rx_oversize_n;

/*
 * How much of this core's time the link costs: cycles inside the completion
 * interrupt, and cycles the thread spends servicing a completed exchange.
 *
 * WHY THIS IS MEASURED HERE AND NOT WITH ZEPHYR'S THREAD STATISTICS. The
 * runtime-statistics option reports per-thread usage against the idle thread,
 * which answers "how busy is this core" - and almost all of that is this
 * link, so the two would read the same today and diverge silently the moment
 * anything else runs on the core. These two accumulators attribute the cost
 * to the link whatever else is added later, and they need no build option, so
 * a reader cannot turn the measurement off without noticing.
 *
 * BOTH HALVES ARE NEEDED AND NEITHER IS THE ANSWER ALONE. The interrupt does
 * the arming and the check field; the thread does the parsing and the
 * building. Reporting only the thread would miss the half that runs at
 * interrupt priority, and that half is what competes with everything else on
 * the core.
 *
 * 64-BIT ACCUMULATORS FED BY 32-BIT DIFFERENCES. `k_cycle_get_32` wraps about
 * every nine seconds at this core's rate, so the difference across one
 * section is correct while a running total in 32 bits would not be.
 */
static uint64_t isr_cycles;
static uint64_t thread_cycles;

/*
 * WHAT THE THREAD'S FIGURE CANNOT SAY ON ITS OWN, and why these exist.
 *
 * `thread_cycles / exchanges` was read as the cost of servicing one
 * exchange. It is not: it accumulates elapsed time per LOOP ITERATION and is
 * divided by exchanges, so a thread that runs two iterations per exchange is
 * reported at twice its per-iteration cost, and a thread that never catches
 * up is reported at the exchange period whatever its work costs. At 120 MHz
 * it read 1469 microseconds against a 1476 microsecond period, which is
 * consistent with one exchange costing that much AND with the thread simply
 * running all the time - two different findings the counter cannot separate.
 *
 * The same figure also moved with the LINK clock, 1469 microseconds at
 * 12.5 MHz against 940 at 25 MHz for the same payload on the same core. A
 * cost per exchange cannot depend on the wire rate, so the figure was
 * tracking the period rather than the work.
 *
 * So: count the iterations, and bracket the two places the work actually
 * happens. Iterations against exchanges settles which claim is true, and the
 * two brackets attribute the cost instead of leaving it to be guessed at.
 */
static uint32_t thread_iters;
static uint64_t consume_cycles;
static uint64_t build_cycles;

static inline void cyc_add(uint64_t *acc, uint32_t started)
{
	*acc += (uint64_t)(uint32_t)(k_cycle_get_32() - started);
}

/*
 * Reported in microseconds rather than cycles, because the reply is text and
 * a cycle count at this core's rate overflows a 32-bit field in nine seconds.
 * The conversion is Zephyr's, not an assumed clock rate.
 *
 * READ WITH INTERRUPTS OFF: `isr_cycles` is written at interrupt priority and
 * a 64-bit read on this core is two instructions, so a sample taken across
 * the completion handler could mix halves from before and after it.
 */
void x8h7_load_us(uint32_t *isr_us, uint32_t *thread_us)
{
	unsigned int key = irq_lock();
	uint64_t i = isr_cycles;
	uint64_t t = thread_cycles;

	irq_unlock(key);

	if (isr_us != NULL) {
		*isr_us = (uint32_t)k_cyc_to_us_floor64(i);
	}
	if (thread_us != NULL) {
		*thread_us = (uint32_t)k_cyc_to_us_floor64(t);
	}
}

/*
 * NO INTERRUPT LOCK HERE, unlike the function above, and the difference is
 * the point rather than an oversight. All three of these are written only by
 * the exchange thread, and the verb that reads them is dispatched from
 * `x8h7_consume_incoming` - which runs in that same thread. Writer and
 * reader are one context, so a 64-bit read cannot catch a half-written
 * value. Locking anyway would state a race that does not exist.
 */
void x8h7_work_us(uint32_t *iters, uint32_t *consume_us, uint32_t *build_us)
{
	if (iters != NULL) {
		*iters = thread_iters;
	}
	if (consume_us != NULL) {
		*consume_us = (uint32_t)k_cyc_to_us_floor64(consume_cycles);
	}
	if (build_us != NULL) {
		*build_us = (uint32_t)k_cyc_to_us_floor64(build_cycles);
	}
}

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
	const uint8_t *src = &tx_buf[a->tx_buf][a->offset];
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
			(uint32_t)&rx_buf[a->rx_buf][a->offset], a->len);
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
 * THAT GAP IS NOW CLOSED, and the note it replaces was right about where the
 * fix belonged and wrong about what would trigger it. It said recovery
 * "belongs on the thread with a timeout, where it can act on a stall it has
 * confirmed rather than on an edge it has misread" - correct, and the edge
 * count turned out to be unusable for a second reason: in a genuine stall no
 * edges arrive either, because nothing is clocking, so the count reads the
 * same as for a quiet link. What discriminates is the peripheral's own
 * outstanding-frame count sampled twice. See THE STALL PATH below.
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
 * THIS RE-ARMS EVERY EXCHANGE THAT COMPLETES, and for a long time it was the
 * only place that re-armed at all. It runs after the last clock of an
 * exchange, so it cannot tear down a transfer that is still going - which is
 * the whole reason the cycle moved here off the pin edge.
 *
 * ONE OTHER PLACE RE-ARMS NOW: the thread's stall path, for exchanges that
 * stop part way and therefore never reach here. It holds interrupts off while
 * it does, and only after sampling the outstanding-frame count twice to
 * confirm nothing is moving - because the hazard this comment used to rule out
 * by being the sole writer is now ruled out by that confirmation instead. A
 * reader changing either path needs to know about both.
 */
/*
 * WRAPPED RATHER THAN INSTRUMENTED AT EACH RETURN. The handler below leaves
 * by several paths - a spurious interrupt, a short exchange, a completion -
 * and timing it by adding a line to each one is a change that works until
 * someone adds the next return. The wrapper cannot miss a path.
 */
static void x8h7_spi_isr_body(const void *arg);

static void x8h7_spi_isr(const void *arg)
{
	uint32_t started = k_cycle_get_32();

	x8h7_spi_isr_body(arg);
	cyc_add(&isr_cycles, started);
}

static void x8h7_spi_isr_body(const void *arg)
{
	SPI_TypeDef *spi = SPI_REG;
	struct x8h7x_arm next;
	uint16_t armed;
	uint16_t remaining;
	uint16_t moved;
	/* TWO INDICES, because the two engines no longer share one. The
	 * outgoing set is what has finished being clocked out; the incoming
	 * set is what has just been filled and is about to be handed up. They
	 * are equal until the first exchange is handed up and then diverge. */
	uint8_t finished_tx;
	uint8_t finished_rx;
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

	/* Both read BEFORE the call below, which is what advances them. */
	finished_tx = xchg.active;
	finished_rx = xchg.rx_active;

	if (x8h7x_exchange_done(&xchg, moved, &next)) {
		/* The thread has not taken the previous one, so overwriting
		 * the handoff below discards it. Counted rather than silent. */
		if (completed_pending) {
			rx_dropped_n++;
		}
		/* The set the receive engine filled, not the one the transmit
		 * engine emptied. Those were the same number until the two
		 * were separated, which is why the race this closes was
		 * invisible in the handoff itself. */
		completed_buf = finished_rx;
		completed_bad = check_bad;
		/* Taken from the peripheral, before the arming below can
		 * change what it reports. */
		completed_len = armed;
		completed_pending = 1u;
		/*
		 * Ask the controller to wait, because from here until the
		 * thread takes this buffer another finished exchange would
		 * overwrite it. Set before the arming below and before the
		 * wake, so the line is already low if the controller starts
		 * looking immediately.
		 */
		if (!flow_held) {
			flow_held = 1u;
			flow_holdoff_n++;
			gpio_pin_set_dt(&flow_line, 1);
		}
		/* That set's payload has been clocked out, so it is no longer
		 * waiting for anything. */
		tx_payload[finished_tx] = 0u;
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

/*
 * THE STACK GOES IN THE TIGHTLY-COUPLED MEMORY TOO, because every local in
 * the framer's loop and every call frame on the way into it lives here. A
 * path placed in that memory for its data and its instructions, running on
 * a stack in the bus-side memory, would still take a cached access per
 * local - which is most of what the inner loop touches.
 *
 * Z_KERNEL_STACK_DEFINE_IN rather than K_THREAD_STACK_DEFINE, which takes
 * no section argument, and rather than Z_THREAD_STACK_DEFINE_IN, which
 * looks like the obvious choice and is declared only when CONFIG_USERSPACE
 * is set. Without userspace a thread stack and a kernel stack are the same
 * object, and this is the variant that exists in that configuration.
 *
 * It being absent did not read as absent: the compiler parsed
 * `Z_THREAD_STACK_DEFINE_IN(slave_stack, SLAVE_STACK, ...)` as a function
 * declarator and complained about a numeric constant where it wanted a
 * parenthesis, forty-five columns into a line whose real problem was a
 * missing definition.
 *
 * NOINIT, not bss: a stack has nothing to initialize, and zeroing it at
 * boot would be work for no reason.
 */
static Z_KERNEL_STACK_DEFINE_IN(slave_stack, SLAVE_STACK,
				__attribute__((section(".dtcm_noinit"))));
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
	uint16_t in_force = x8h7x_exchange_size(&xchg);
	uint16_t region = (uint16_t)(in_force - X8H7_HDR_BYTES);

	/*
	 * THE CAPACITY IS THE LENGTH IN FORCE, and passing it here is what
	 * makes the whole builder follow a negotiated length without any
	 * change of its own. Both limits it applies - the declared cap and
	 * the room in the buffer - resolve to this number, because the
	 * declared cap is now the build's ceiling and is therefore the looser
	 * of the two. See the minimum taken in x8h7_room.
	 */
	total = x8h7_build_outgoing(tx_buf[which], in_force);
	if (total < X8H7_HDR_BYTES) {
		total = X8H7_HDR_BYTES;
	}
	payload = (uint16_t)(total - X8H7_HDR_BYTES);

	/*
	 * Clear the rest of the region so no previous exchange's bytes are
	 * clocked out behind this one's subframes.
	 *
	 * BOUNDED BY THE LENGTH IN FORCE, not by the buffer. The buffers are
	 * sized for the maximum, so clearing to their end would write up to
	 * 64 KB after every exchange - work proportional to the largest length
	 * the build allows rather than to the one being clocked. Bytes past
	 * the length in force are never clocked, so their contents cannot
	 * reach the other side.
	 */
	if (payload < region) {
		memset(&tx_buf[which][X8H7_HDR_BYTES + payload], 0,
		       (size_t)(region - payload));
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

	/* NO FLUSH: the outgoing buffer is uncached, for the measured reason
	 * beside its declaration. */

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

/*
 * The thread's way into the exchange state machine, with interrupts held off.
 *
 * WHY A LOCK IS NEEDED WHERE THE HEADER SAYS NONE IS. `x8h7x_exchange_done`
 * is documented as interrupt-safe because it takes no lock and touches only
 * its own struct. That is true and it is not sufficient: the THREAD touches
 * the same struct, and the fields overlap exactly. `pending_bytes` and
 * `pending_delay` are written here and cleared in the completion handler;
 * `idle_run` is a read-modify-write here and a plain store there.
 *
 * WHAT GOES WRONG WITHOUT IT is not corruption, it is a dropped recovery. A
 * completion landing in the middle of `note_invalid` can clear the fallback
 * this side just staged while the revert stays counted - so the counter
 * reports a return to the fallback that never happened, which is the one
 * mechanism the whole scheme depends on and the one number that would say it
 * failed. An increment of `idle_run` can be lost the same way, delaying the
 * recovery instead of dropping it.
 *
 * These are short - a handful of stores - so holding interrupts off across
 * them costs less than one byte's wire time at any clock this link runs.
 */
static void xchg_note_valid(void)
{
	unsigned int key = irq_lock();

	x8h7x_note_valid(&xchg);
	irq_unlock(key);
}

static void xchg_note_invalid(void)
{
	unsigned int key = irq_lock();

	(void)x8h7x_note_invalid(&xchg);
	irq_unlock(key);
}

static int xchg_set_exchange(uint16_t n)
{
	unsigned int key = irq_lock();
	int rc = x8h7x_set_exchange(&xchg, n);

	irq_unlock(key);
	return rc;
}

/*
 * ==========================================================================
 * THE STALL PATH, which is the only thing that can recover a link whose
 * exchanges have stopped rather than gone wrong.
 * ==========================================================================
 *
 * WHAT STALLS, AND WHY NOTHING ELSE SEES IT. This peripheral is configured
 * for software slave-select management, so it shifts on the clock and the
 * exchange ends when the armed frame count has moved - it does not
 * resynchronize on a chip-select edge. Armed for more frames than the
 * controller goes on to clock, it simply waits, with frames outstanding and
 * no end-of-transfer. The completion handler never runs, so the thread is
 * never woken, so every detector that counts completed exchanges counts
 * nothing. A run of zero invalid exchanges is not a healthy link here; it is
 * equally a link that has stopped.
 *
 * AND THE WAIT IS CIRCULAR, which is why it cannot clear itself. The
 * controller clocks an exchange when this side asks for one, and this side
 * asks from the thread - which is blocked. So a stalled peripheral needs
 * clocks it has no way to request.
 *
 * WHY THE SLAVE-SELECT EDGE COUNT IS NOT THE TRIGGER. It was the obvious
 * one and it cannot work. Edges advancing says the controller finished some
 * transfer; it says nothing about whether one is running right now, and the
 * edge handler's own note records that the next transfer is usually already
 * under way by the time it runs - 217 of 336, measured. Re-arming on that
 * would tear down live transfers, which is the defect this file was
 * restructured to remove. Worse, in the genuine stall NO edges arrive
 * either, because nothing is clocking - so the edge count reads identically
 * for a stall and for a quiet link, which are the two states that must be
 * told apart.
 *
 * WHAT DOES DISCRIMINATE: the peripheral's own outstanding-frame count,
 * sampled twice. It is the same register the completion handler reads.
 *
 *   remaining == armed, twice      nothing has been clocked into this
 *                                  exchange. A quiet link. Leave it alone.
 *   remaining falling              frames are moving. Leave it alone; this
 *                                  is the case that must never be touched.
 *   remaining < armed, unchanged   part of an exchange arrived and then the
 *                                  clock stopped. Confirmed stall.
 */
#define X8H7_STALL_MS      50
#define X8H7_STALL_SETTLE_US 200

static uint32_t stalls_n;

/*
 * Why the thread has been woken by its timeout rather than by a completion.
 *
 * TWO FAULTS NEED RECOVERING AND THEY LOOK NOTHING ALIKE. One is an exchange
 * that began and stopped; the other is a peripheral that was never armed,
 * which is what an arming that failed leaves behind - and an arming can fail
 * precisely when a length has just changed, because that is when it is
 * reprogrammed. In that state `sizes_taken` has already counted the new
 * length as adopted while nothing is armed to use it, so the counters report
 * a successful change and the link is silent forever.
 */
enum stall_reason {
	STALL_NONE = 0,   /* quiet, or frames still moving: leave it alone */
	STALL_STOPPED,    /* part of an exchange arrived, then the clock stopped */
	STALL_UNARMED,    /* nothing is armed at all; an arming failed */
};

static enum stall_reason stall_reason(void)
{
	SPI_TypeDef *spi = SPI_REG;
	uint16_t armed = (uint16_t)LL_SPI_GetTransferSize(spi);
	uint16_t first;
	uint16_t second;

	/*
	 * Nothing armed, and the thread has not been woken for the whole
	 * timeout. In normal running a transfer size is always programmed,
	 * because the completion handler arms the next exchange before it
	 * wakes anyone - so zero here, with no completions arriving, is an
	 * arming that did not finish.
	 */
	if (armed == 0u) {
		return STALL_UNARMED;
	}

	first = (uint16_t)LL_SPI_GetRemainingDataFrames(spi);

	if (first == 0u || first >= armed) {
		/*
		 * Already finished, or nothing clocked into this exchange
		 * yet. The second is an idle link - the controller has not
		 * asked for anything - which is not a fault and must not be
		 * driven to the fallback.
		 */
		return STALL_NONE;
	}

	k_busy_wait(X8H7_STALL_SETTLE_US);
	second = (uint16_t)LL_SPI_GetRemainingDataFrames(spi);

	/* Still falling means frames are moving, and that is the one state
	 * this must never touch. At the slowest clock this link runs, 200
	 * microseconds is several frames, so an unchanged count is a stopped
	 * one rather than a slow one. */
	return (second == first) ? STALL_STOPPED : STALL_NONE;
}

static void slave_loop(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	for (;;) {
		uint8_t done;
		uint8_t bad;
		uint16_t done_len;
		uint16_t built;
		uint16_t their_payload = 0;
		uint32_t work_started;


		/*
		 * A BOUNDED WAIT, not K_FOREVER, so a link whose exchanges
		 * have stopped is something this thread can notice. See the
		 * stall path above for why no counter of completed exchanges
		 * can see it.
		 */
		if (k_sem_take(&exchange_done, K_MSEC(X8H7_STALL_MS)) != 0) {
			unsigned int key;
			struct x8h7x_arm again;
			enum stall_reason why = stall_reason();

			if (why == STALL_NONE) {
				/* Quiet, or still moving. Both are fine, and
				 * both must be left alone. */
				continue;
			}

#if X8H7_ARM_ONCE
			/*
			 * The measurement mode arms once and touches nothing
			 * afterwards. Recovering here would make it measure
			 * this code instead of the peripheral, which is the
			 * one question it exists to answer.
			 */
			stalls_n++;
			continue;
#else
			stalls_n++;

			/*
			 * Interrupts held off across the whole recovery. A
			 * completion arriving midway would arm the next
			 * exchange from the handler while this is arming it
			 * here, and two armings of the same peripheral is the
			 * failure that cost this project a day.
			 */
			key = irq_lock();
			/*
			 * A STOPPED EXCHANGE MEANS THE LENGTH IS WRONG, so go
			 * to the fallback. A peripheral that was never armed
			 * says nothing about the length - the arming itself
			 * failed - so re-arm at the length in force and leave
			 * it alone. Falling back there would abandon a length
			 * that may be perfectly correct for a fault that was
			 * on this side.
			 */
			if (why == STALL_STOPPED) {
				(void)x8h7x_fallback(&xchg);
			}
			x8h7x_rearm(&xchg, &again);
			arm_exchange(&again);
			irq_unlock(key);

			/*
			 * ASK FOR A CLOCK, because the stall is circular: the
			 * controller clocks when this side requests, and this
			 * side could not request while it was blocked. Re-arming
			 * without asking leaves the peripheral ready and the
			 * link still silent.
			 */
			request_assert();
			continue;
#endif
		}

		/*
		 * From here to the bottom of the loop is the work a completed
		 * exchange costs this thread. The timeout paths above return
		 * by `continue` before this point, so a wait that found
		 * nothing is not counted as work - which is the distinction
		 * that makes the figure a load rather than an uptime.
		 */
		work_started = k_cycle_get_32();
		thread_iters++;

		done = completed_buf;
		bad = completed_bad;
		done_len = completed_len;
		completed_pending = 0u;

		/*
		 * INVALIDATE WHAT THE ENGINE JUST WROTE, before this core
		 * reads a byte of it. This core never writes the incoming
		 * buffers, so there is no dirty line to lose and invalidating
		 * can only discard a stale one.
		 *
		 * Over the length that was clocked rather than the whole
		 * buffer: at the ceiling that is 64 KB of lines to walk every
		 * exchange, which would spend most of what the cache was
		 * added to save.
		 */
		if (done_len > 0u) {
			sys_cache_data_invd_range(rx_buf[done],
						  ROUND_UP(done_len,
							   XCHG_LINE));
		}

		/*
		 * The handoff is free again, so let the controller proceed.
		 *
		 * RELEASED HERE RATHER THAN AFTER THE PARSE BELOW, and that is
		 * the deliberate part: the buffer is what the next exchange
		 * would overwrite, and it has just been taken out of the way.
		 * Holding the line through the parse as well would idle the
		 * link for the whole of this thread's work - which at the
		 * 65532-byte ceiling is around 640 microseconds - to protect a
		 * buffer that is no longer in danger.
		 */
		if (flow_held) {
			flow_held = 0u;
			/* NOT WHILE A COMMANDED HOLD IS IN FORCE. The handoff
			 * is free either way, but dropping the line here would
			 * end a deliberate hold early and the test watching
			 * for it would see nothing. */
			if (!flow_hold_active) {
				gpio_pin_set_dt(&flow_line, 0);
			}
		}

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
			/*
			 * A failed check is the signal the fallback runs on.
			 * It is what a length mismatch looks like from here:
			 * the exchange completed at the length this side
			 * armed, so nothing is short, and the bytes are
			 * nonsense because the other side was clocking a
			 * different number of them.
			 */
			xchg_note_invalid();
			goto build;
		}

		/* Parse the header AFTER the fact, off the arming path. */
		if (x8h7_parse_header(rx_buf[done], &their_payload,
				      &bus_stats) == X8H7_OK) {
			/*
			 * THE LENGTH THIS EXCHANGE WAS ARMED AT, handed over
			 * with the buffer, NOT the length now in force.
			 *
			 * They differ, and on every size increase. The
			 * interrupt applies a staged length and then releases
			 * the semaphore, so this thread always wakes with the
			 * NEW length in force while holding a buffer clocked
			 * at the OLD one. Asking for the current length here
			 * computed a region of 1020 for a buffer that carried
			 * 256 bytes, and the parser then walked 768 bytes that
			 * were never clocked in this exchange - stale content
			 * of a buffer sized for the maximum - and handed
			 * whatever they decoded to a peripheral as subframes.
			 *
			 * It is read off the peripheral's own transfer-size
			 * register in the completion handler, so it is what
			 * the hardware was told to move rather than what any
			 * software copy believes.
			 */
			uint16_t carried = done_len;
			uint16_t region = (uint16_t)(carried - X8H7_HDR_BYTES);

			if (their_payload > region) {
				/*
				 * REFUSED, NOT CLAMPED, and this is the one
				 * piece of evidence that a length disagreement
				 * exists at all when the check field is off.
				 *
				 * Clamping here marked the exchange valid,
				 * reset the idle run, and handed up a
				 * truncated superframe - so the strongest
				 * available sign of a mismatch was being read
				 * as proof of agreement, and the fallback
				 * could never fire. The controller end has
				 * always refused this case; this side did not.
				 */
				rx_oversize_n++;
				xchg_note_invalid();
				goto build;
			}

			/*
			 * A header that parses AND fits what this exchange
			 * carried is the evidence that both ends agree on the
			 * length. An empty payload still counts: the other end
			 * had nothing to say, not nothing to say it with.
			 *
			 * It is not conclusive on its own. Under software
			 * slave-select management a mis-framed link still
			 * presents this side with the controller's genuine
			 * header at offset zero, so this test passes on a link
			 * that is clocking the wrong length. Only the check
			 * field spans the whole exchange. See the note beside
			 * X8H7X_IDLE_LIMIT.
			 */
			xchg_note_valid();

			if (their_payload > 0u) {
				uint32_t t0 = k_cycle_get_32();

				x8h7_consume_incoming(
					&rx_buf[done][X8H7_HDR_BYTES],
					their_payload);
				cyc_add(&consume_cycles, t0);
			}
		} else {
			xchg_note_invalid();
		}

build:
		/* Fill the set that is not being clocked, then publish it. */
		{
			uint32_t t0 = k_cycle_get_32();

			built = build_into(x8h7x_build_target(&xchg));
			cyc_add(&build_cycles, t0);
		}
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

		cyc_add(&thread_cycles, work_started);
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
	/* Refused rather than skipped: a flow-control line that was never
	 * configured reads as "always clear to send" at the controller, so a
	 * silent failure here would remove the back pressure and leave the
	 * drop path exactly as it was, with nothing said. */
	if (!gpio_is_ready_dt(&flow_line)) {
		return -ENODEV;
	}
	if (gpio_pin_configure_dt(&flow_line, GPIO_OUTPUT_INACTIVE) < 0) {
		return -EIO;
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

/* The exchange length in force, which is what the other end has to be
 * clocking. Reported rather than assumed, because a reader that assumes it
 * derives every rate from a length that may not be the one running - which
 * has already produced one wrong measurement on this bench. */
uint16_t x8h7_exchange_bytes(void)
{
	return x8h7x_exchange_size(&xchg);
}

/*
 * The two counters that say a length disagreement is happening, as opposed to
 * the link merely being noisy.
 *
 * `oversize` is a header declaring more than its exchange carried, which with
 * the check field off is the only evidence of a mismatch this side can get.
 * `dropped` is completed exchanges the thread never sampled, which widens the
 * window every other detector measures over and is otherwise invisible.
 */
void x8h7_rx_counts(uint32_t *oversize, uint32_t *dropped)
{
	if (oversize != NULL) {
		*oversize = rx_oversize_n;
	}
	if (dropped != NULL) {
		*dropped = rx_dropped_n;
	}
}

/*
 * Confirmed stalls recovered: exchanges that began, stopped part way, and
 * were re-armed at the fallback by the thread rather than by a completion
 * that was never coming.
 *
 * READ IT BESIDE `size_reverts`. A revert with no stall is a length that was
 * wrong and detected by the check field; a stall is a length that was wrong
 * in the direction where nothing completes, which is the case the run of
 * invalid exchanges cannot count.
 */
uint32_t x8h7_stalls(void)
{
	return stalls_n;
}

/*
 * Times the back-pressure line was asserted, and whether it is asserted now.
 *
 * REPORTED BECAUSE A LINE NOBODY READS LOOKS EXACTLY LIKE A LINE NOBODY
 * DRIVES. The controller's driver ignores this pin today, so without a
 * counter the only observable effect of the mechanism would be the drop count
 * staying at zero - which it already does, for a different reason. This
 * number says the firmware asserted back pressure N times; comparing it
 * against the controller's behavior is what shows whether the other half is
 * listening.
 */
uint32_t x8h7_flow_holdoff(void)
{
	return flow_holdoff_n;
}

int x8h7_flow_held(void)
{
	return (int)flow_held;
}

/*
 * Hold the back-pressure line asserted for a while, on command.
 *
 * THIS EXISTS BECAUSE THE MECHANISM IS OTHERWISE UNTESTABLE FROM OUTSIDE.
 * In normal running the line is asserted between an exchange completing and
 * the thread collecting it, which at 480 MHz is a few microseconds against a
 * transfer roughly 1425 microseconds away - so the controller has never once
 * found it asserted, and its `flow_waits` counter has stayed at zero.
 *
 * A reader of that zero would conclude the controller honors the line and
 * has simply never needed to wait. A controller with the pin misrouted, the
 * polarity inverted, or the wait optimized out reports the same zero, so
 * nothing in it supports that conclusion.
 *
 * Holding the line deliberately for longer than one transfer interval forces
 * the question: the controller must either count a wait or start a transfer
 * with the line still asserted.
 *
 * IT DOES NOT TOUCH THE HANDOFF, so no data is at risk while it is held -
 * this asks the controller to wait, it does not make this side unready. If
 * the controller ignores the line the link simply runs as it does today,
 * which is why this is safe to leave in a shipped image.
 *
 * Bounded at five seconds, so a command that is never followed up cannot
 * wedge the link for longer than a person waits before looking.
 */
#define X8H7_FLOW_HOLD_MS_MAX   5000u

/*
 * A TIMER, NOT A POLL IN THE THREAD LOOP, and the first version got this
 * wrong in a way that made the test instrument lie.
 *
 * Releasing the hold from the thread's own loop cannot work, because the
 * thread runs when an exchange completes or when its 50 ms stall wait
 * expires - and a held line is precisely what stops exchanges completing. So
 * a commanded hold of 1 ms stayed asserted until the controller's own 2 ms
 * bound expired, and every short hold was recorded as a timeout. The branch
 * the test existed to demonstrate, a wait the line clears on its own, could
 * not happen at all.
 *
 * The mechanism being tested never had that circularity: its release comes
 * from the thread collecting a buffer that has already arrived, which needs
 * no further exchange.
 */
static void flow_hold_expired(struct k_timer *t)
{
	ARG_UNUSED(t);

	flow_hold_active = 0u;
	flow_hold_until = 0u;
	/* Only if the handoff is not itself holding the line, or this would
	 * release back pressure that is doing its real job. */
	if (!flow_held) {
		gpio_pin_set_dt(&flow_line, 0);
	}
}

static K_TIMER_DEFINE(flow_hold_timer, flow_hold_expired, NULL);

int x8h7_flow_hold(uint32_t ms)
{
	if (ms > X8H7_FLOW_HOLD_MS_MAX) {
		return 0;
	}

	if (ms == 0u) {
		k_timer_stop(&flow_hold_timer);
		flow_hold_expired(NULL);
		return 1;
	}

	flow_hold_until = k_uptime_get_32() + ms;
	flow_hold_active = 1u;
	flow_holdoff_n++;
	gpio_pin_set_dt(&flow_line, 1);
	k_timer_start(&flow_hold_timer, K_MSEC(ms), K_NO_WAIT);
	return 1;
}

int x8h7_flow_hold_remaining(void)
{
	if (!flow_hold_active) {
		return 0;
	}
	return (int)(flow_hold_until - k_uptime_get_32());
}

/*
 * Command a new exchange length. Returns 1 if accepted, 0 if refused.
 *
 * THE REPLY GOES OUT AT THE OLD LENGTH, and it has to. The new length is
 * staged and comes into force at the next arming, so the exchange carrying
 * this reply is still the one that was armed when the command arrived. A
 * caller that switches its own length before reading the reply will not get
 * one.
 *
 * WHAT THIS DOES NOT DO IS AGREE WITH THE OTHER END. It changes this side
 * only. If the command never arrives, or its reply is lost and the controller
 * switches anyway, the two ends are clocking different lengths and nothing
 * valid crosses - which is the case the idle run and the fallback exist for,
 * and the reason a reply is not treated as a handshake.
 */
int x8h7_command_exchange(uint16_t n)
{
	/* Through the locked wrapper: this runs on the thread, and the
	 * completion handler can clear the staging it is about to write. */
	return xchg_set_exchange(n);
}
