/*
 * The state and constants the transport's four files share:
 * x8h7_slave.c (the buffers, the arming and the completion interrupt),
 * x8h7_slave_thread.c, x8h7_slave_start.c and x8h7_slave_stats.c.
 * Nothing outside the transport includes it; the rest of the image
 * uses x8h7_slave.h.
 *
 * SPDX-License-Identifier: MIT
 *
 * The pin and controller handles below are static on purpose, one copy
 * per file: they are build-time constants, and as statics the compiler
 * folds them into the code that uses them, which an extern would turn
 * into a load on every arming.
 *
 * See docs/notes/m7/x8h7_slave.md, "Transport design and history".
 */

#ifndef X8H7_SLAVE_PRIV_H
#define X8H7_SLAVE_PRIV_H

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
#include <zephyr/sys/reboot.h>

#include <stm32_ll_bus.h>
#include <stm32_ll_spi.h>

#include "x8h7.h"
#include "x8h7_xchg.h"
#include "bootepoch.h"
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

static const struct gpio_dt_spec nss __unused = GPIO_DT_SPEC_GET(USER_NODE, x8h7_nss_gpios);

#if DT_NODE_HAS_PROP(USER_NODE, x8h7_req_gpios)
#define HAVE_REQ_LINE 1
static const struct gpio_dt_spec req_line __unused =
	GPIO_DT_SPEC_GET(USER_NODE, x8h7_req_gpios);

/*
 * The back-pressure line. Asserted while the receive ring has no free slot for
 * the completion AFTER the one the engine is armed for, so the controller
 * stops starting exchanges before one arrives that could not be parsed. It
 * leads by one exchange because it cannot retract one already begun. If the
 * ring fills anyway, `arm_or_park` leaves the engine unarmed, so bytes are
 * never taken in and then discarded.
 *
 * See docs/notes/m7/x8h7_slave.md, "The back-pressure line".
 */
static const struct gpio_dt_spec flow_line __unused =
	GPIO_DT_SPEC_GET(USER_NODE, x8h7_flow_gpios);
#else
#define HAVE_REQ_LINE 0
#endif
#define SPI_REG ((SPI_TypeDef *)DT_REG_ADDR(BUS_NODE))
/*
 * Buffers are sized for the maximum exchange, because the length is negotiated
 * at runtime and cannot be resized under a live controller.
 *
 * A CACHED incoming buffer must be INVALIDATED after the engine fills it and
 * before this core reads it; a cached outgoing buffer must be FLUSHED before
 * the engine reads it. Either mistake is silent, and the check field is what
 * makes it loud.
 *
 * Buffers are aligned and padded to a 32-byte cache line, so maintenance on
 * one can never discard another's bytes.
 *
 * See docs/notes/m7/x8h7_slave.md, "Buffer sizing and cache maintenance".
 */
#define XCHG_LINE    32u

/*
 * HOW MUCH THE ENGINE MOVES PER REQUEST, IN BYTES.
 *
 * One element, so single transfers rather than a burst - which is what this
 * bus has always asked for. It is a constant of its own rather than the
 * element size written twice, because the rule that matters is that it be a
 * whole number of elements and a BUILD_ASSERT cannot state that about a
 * number compared with itself.
 *
 * It was a literal 1 while an element was one byte, and a literal 1 against a
 * four-byte element is what the framework refuses.
 */
#define XCHG_BURST_BYTES  (1u * X8H7_WORD_BYTES)
/*
 * IN BYTES, AND THE MULTIPLICATION IS THE WHOLE POINT.
 * `X8H7X_EXCHANGE_MAX_WORDS` counts WORDS and the arena is carved in bytes.
 * The constant carries its unit in its name so a mix-up cannot be written
 * without the compiler naming it.
 *
 * See docs/notes/m7/x8h7_slave.md, "The stride is in bytes".
 */
#define XCHG_STRIDE \
	ROUND_UP(X8H7X_EXCHANGE_MAX_WORDS * X8H7_WORD_BYTES, XCHG_LINE)

/*
 * THE RECEIVE ARENA, carved into slots at the length in force. Static and
 * carved by hand, not taken from a heap: two ceiling-sized slots per arena,
 * divided into as many as the ring will use at shorter lengths.
 *
 * THE INVARIANT THE CARVE RESTS ON: A SLOT MAY BE LARGER THAN THE LENGTH IN
 * FORCE, NEVER SMALLER. A carve that enlarges slots must happen BEFORE the
 * length rises, and one that shrinks them only AFTER it falls. The only rise
 * is a commanded one, so `x8h7_command_exchange` arranges and refuses it.
 *
 * See docs/notes/m7/x8h7_slave.md, "The receive arena".
 */
#define RX_ARENA_BYTES (X8H7X_RX_DEPTH_MIN * XCHG_STRIDE)
#define TX_ARENA_BYTES (X8H7X_RX_DEPTH_MIN * XCHG_STRIDE)
/*
 * `len_bytes`, NOT `len`, AND 32 BITS WIDE.
 *
 * This divides an arena, so its argument has always been a byte count - but
 * it was a `uint16_t`, which held every byte count while the ceiling was
 * 65532 and holds none of 65536. A caller passing the maximum through a
 * 16-bit parameter truncates it to zero and carves nothing.
 *
 * The unit is in the name because the length the link negotiates is counted
 * in words now, and the two differ by four. Converting at the call is
 * visible; converting nowhere was not.
 */
static inline uint8_t rx_carve_plan(uint32_t len_bytes, uint32_t *stride_out)
{
	uint32_t stride = ROUND_UP(len_bytes, XCHG_LINE);
	uint32_t fits;

	if (stride == 0u) {
		return 0u;
	}
	fits = (uint32_t)RX_ARENA_BYTES / stride;
	if (fits < X8H7X_RX_DEPTH_MIN) {
		return 0u;
	}
	if (fits > X8H7X_RX_DEPTH_WANT) {
		fits = X8H7X_RX_DEPTH_WANT;
	}
	if (stride_out != NULL) {
		*stride_out = stride;
	}
	return (uint8_t)fits;
}

static inline void cyc_add(uint64_t *acc, uint32_t started)
{
	*acc += (uint64_t)(uint32_t)(k_cycle_get_32() - started);
}

/*
 * X8H7_DWT_LSU - THE CORE'S OWN LOAD-STORE STALL COUNTER, over the arming.
 * `DWT_LSUCNT` counts cycles the core waits on a load or a store, measured
 * across `arm_exchange`, which primes the transmit queue.
 *
 * IT PERTURBS WHAT IT MEASURES. A figure from this build may be compared only
 * with other lengths on the SAME image, never with another build.
 *
 * Inside the window it makes two debug-block register accesses and touches no
 * cached memory; every accumulator store happens after the enable and the
 * fence. `LSUCNT` is eight bits and wraps at 256, so a saturated arming is
 * counted in `lsu_sat` and its total is a floor. Set to 0 for the
 * uninstrumented layout.
 *
 * See docs/notes/m7/x8h7_slave.md, "The load-store stall instrument".
 */
#define X8H7_DWT_LSU 1

static const struct device *dma_tx_dev __unused =
	DEVICE_DT_GET(DT_DMAS_CTLR_BY_NAME(BUS_NODE, tx));
static const struct device *dma_rx_dev __unused =
	DEVICE_DT_GET(DT_DMAS_CTLR_BY_NAME(BUS_NODE, rx));

#define DMA_TX_CHANNEL DT_DMAS_CELL_BY_NAME(BUS_NODE, tx, channel)
#define DMA_RX_CHANNEL DT_DMAS_CELL_BY_NAME(BUS_NODE, rx, channel)
#define DMA_TX_SLOT    DT_DMAS_CELL_BY_NAME(BUS_NODE, tx, slot)
#define DMA_RX_SLOT    DT_DMAS_CELL_BY_NAME(BUS_NODE, rx, slot)

/*
 * X8H7_ARM_ONCE - A MEASUREMENT, NOT A MODE. Leave it 0 for normal operation.
 *
 * Set to 1 and this handler only counts: one exchange is armed at startup and
 * then nothing touches the peripheral. A real header in the receive buffer
 * then clears the peripheral and blames the arming path; zeros blame the
 * configuration. Kept because it is the only way to ask that question.
 *
 * See docs/notes/m7/x8h7_slave.md, "The arm-once measurement".
 */
#define X8H7_ARM_ONCE 0

/*
 * COUNTING SLAVE-SELECT EDGES COSTS 196,500 INTERRUPTS A SECOND, SO IT IS OFF.
 *
 * The controller negates chip select once per 32-bit word, so a release says
 * nothing about an exchange ending early, and each edge enters the EXTI15_10
 * group routine, which takes a hardware semaphore per line. The peripheral is
 * in software slave-select mode and ignores the pin.
 *
 * A SWITCH AND NOT A DELETION: set it to 1 to get the counter back for a
 * diagnosis. `X8H7_ARM_ONCE` needs the edge too and turns it on by itself.
 *
 * See docs/notes/m7/x8h7_slave.md, "Counting slave-select edges".
 */
#define X8H7_NSS_COUNT 0

/*
 * THE EDGE IS WANTED BY TWO THINGS, so the brackets test this rather than
 * either switch alone: the counter above, and `X8H7_ARM_ONCE`.
 *
 * DEFINED HERE, BELOW BOTH SWITCHES AND ABOVE EVERY BRACKET THAT TESTS IT.
 * `#if` on an undefined identifier is 0 in C, so there is an `#error` on it
 * beside the handler.
 *
 * See docs/notes/m7/x8h7_slave.md, "Where the edge switch is defined".
 */
#define X8H7_NSS_IRQ (X8H7_NSS_COUNT || X8H7_ARM_ONCE)

#define SLAVE_STACK 2048
#define SLAVE_PRIORITY 3

#include "x8h7_slave.h"

/* Defined in x8h7_slave.c. */
#if HAVE_REQ_LINE
extern uint32_t flow_holdoff_n;
extern volatile uint8_t flow_held;
extern uint32_t flow_hold_until;
extern uint8_t flow_hold_active;
#endif
extern uint8_t tx_arena[TX_ARENA_BYTES];
extern uint8_t rx_arena[RX_ARENA_BYTES];
extern uint8_t *tx_slot_at[X8H7X_RX_DEPTH_MAX];
extern uint8_t *rx_slot_at[X8H7X_RX_DEPTH_MAX];
extern uint32_t rx_stride;
extern uint32_t rx_carved_for;
extern uint8_t rx_slots;
extern uint32_t recarve_n;
extern uint32_t recarve_deferred_n;
void rx_carve_apply(uint32_t len_bytes, uint8_t depth, uint32_t stride);
extern struct x8h7x xchg;
extern struct x8h7_stats bus_stats;
extern uint32_t arm_failures;
void recarve_for_length(int take_falls);
extern uint32_t nss_edges_n;
extern uint32_t spi_spurious_n;
extern uint32_t spi_ovr_n;
extern uint32_t spi_udr_n;
extern uint32_t spi_fre_n;
extern uint32_t spi_modf_n;
extern uint32_t spi_resets_n;
extern uint16_t short_armed_words;
extern uint16_t short_moved_words;
extern uint16_t first_short_armed_words;
extern uint16_t first_short_moved_words;
extern uint16_t first_short_in_force_words;
extern uint8_t first_short_seen;
extern uint8_t bad_hdr_first[4];
extern uint8_t bad_hdr_last[4];
extern uint16_t bad_hdr_first_words;
extern uint16_t bad_hdr_last_words;
extern uint32_t bad_hdr_n;
extern uint32_t stall_paused_n;
extern uint32_t stall_frozen_passes;
extern uint16_t stall_last_remaining;
extern uint16_t stall_last_armed;
extern uint8_t stall_last_valid;
extern uint32_t stall_stops;
extern uint8_t stall_gave_up;
extern uint32_t stall_frozen_n;
extern uint32_t stall_stranded_n;
extern uint32_t stall_giveups_n;
extern uint32_t stall_wedges_n;
extern uint32_t build_unsized_n;
extern uint32_t check_errors_n;
extern uint32_t check_dropped_n;
extern struct k_sem exchange_done;
extern volatile uint16_t rx_len_of[X8H7X_RX_DEPTH_MAX];
extern volatile uint8_t rx_bad_of[X8H7X_RX_DEPTH_MAX];
extern volatile uint8_t rx_fmt_of[X8H7X_RX_DEPTH_MAX];
extern uint8_t periph_format;
extern uint32_t format_programmed_n;
extern uint32_t stock_invalid_n;
extern uint32_t hunt_solicits_n;
extern uint8_t rx_parked;
extern uint32_t rx_parks_n;
extern uint32_t tx_blocked_n;
extern uint32_t rx_dropped_n;
extern uint32_t rx_oversize_n;
extern uint64_t thread_cycles;
extern uint32_t thread_iters;
extern uint64_t consume_cycles;
extern uint64_t build_cycles;
extern volatile uint16_t tx_payload[X8H7X_RX_DEPTH_MAX];
#if X8H7_DWT_LSU
extern uint32_t dwt_arm_n;
extern uint32_t dwt_arm_cyc_tot;
extern uint32_t dwt_arm_cyc_max;
extern uint32_t dwt_lsu_tot;
extern uint32_t dwt_lsu_max;
extern uint32_t dwt_lsu_sat;
void dwt_lsu_init(void);
#endif
extern struct dma_block_config tx_block;
extern struct dma_block_config rx_block;
extern struct dma_config tx_cfg;
extern struct dma_config rx_cfg;
void arm_or_park(struct x8h7x_arm *a);
void x8h7_spi_isr(const void *arg);
#if X8H7_NSS_IRQ
extern struct gpio_callback nss_cb;
void nss_rising(const struct device *port, struct gpio_callback *cb,
		gpio_port_pins_t pins);
#endif
void program_peripheral(SPI_TypeDef *spi);

/* Defined in x8h7_slave_thread.c. */
K_KERNEL_STACK_DECLARE(slave_stack, SLAVE_STACK);
extern struct k_thread slave_thread;
uint16_t build_into(uint8_t which);
extern uint32_t stalls_n;
void slave_loop(void *a, void *b, void *c);

#endif /* X8H7_SLAVE_PRIV_H */
