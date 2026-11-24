/*
 * The bus to the application processor: SPI3 in peripheral mode.
 *
 * SPDX-License-Identifier: MIT
 *
 * This is the one layer of this firmware that no emulator stands in for, and
 * it overrides the weak stub in main.c. Everything above it - the superframe
 * protocol, the inner frames, the verb table, the identity report and the
 * acquisition seam - is exercised by five selftests under emulation. This
 * file is exercised by the board or not at all.
 *
 * THE SHAPE OF AN EXCHANGE, AND WHY IT IS TWO TRANSFERS
 *
 * The application processor is the bus controller and starts everything; this
 * core answers. One exchange is two transfers:
 *
 *   1. Four bytes each way. Each side sends a header giving the length it
 *      wants to send. Neither side knows the other's length until this
 *      completes, which is the whole reason the exchange is split in two.
 *   2. max(our length, their length) bytes each way, full duplex. A side with
 *      nothing to say still clocks through the other side's bytes.
 *
 * A peripheral-mode transfer here blocks until the controller clocks it -
 * Zephyr's STM32 driver passes K_FOREVER in peripheral mode, since a
 * peripheral cannot know when a transfer will begin. So this runs on its own
 * thread and the blocking is the point: the thread sleeps in the driver until
 * the controller arrives, with no polling and no timer.
 *
 * WHAT THE DRIVER RETURNS IN PERIPHERAL MODE, AND WHY IT IS USED. On success
 * it returns the number of frames actually received rather than zero. A
 * controller that clocked fewer bytes than the buffer expected is therefore
 * detectable instead of appearing as a complete transfer padded with
 * whatever was in the buffer. A short header is discarded; a short payload is
 * parsed only up to what arrived.
 *
 * THE REQUEST LINE IS WHAT MAKES THIS USABLE, NOT A LATENCY TRICK
 *
 * PC1, from the board schematic - net `PC1_STM32` - and active low and
 * level-triggered because the host's own device tree says so:
 * `interrupts = <9 8>` under GPIO1, where flag 8 is IRQ_TYPE_LEVEL_LOW.
 *
 * HELD, NOT PULSED. A level-triggered request persists until withdrawn, so
 * this code drives the line low while bytes are queued and releases it only
 * once they have been handed over. Pulsing it would let a request land while
 * the host is not looking and then be gone, leaving bytes queued here and a
 * host that was never told about them.
 *
 * AND THE LINK IS NEARLY USELESS WITHOUT IT. An earlier version of this
 * comment had it the other way round, on the strength of a cadence figure of
 * roughly 2400 exchanges per second. That figure was measured while the link
 * was being driven hard. At idle this board does **1.26 exchanges per
 * second** - 45674 transfers across 36206 seconds of uptime - because the
 * host exchanges when it has work and not otherwise. A coprocessor that
 * cannot ask would wait most of a second, or indefinitely.
 *
 * The code still treats the property as optional, so the image builds and
 * runs without it. That is a build-time convenience and not a statement that
 * the line is spare.
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/timing/timing.h>

#include "x8h7.h"

/*
 * ==========================================================================
 * TIMING THE WIRE, WHICH ONLY THIS SIDE CAN DO
 * ==========================================================================
 *
 * THE QUESTION. A sweep run from Linux measured about 1.79 microseconds per
 * byte across this link (docs/MEASURED.md, 2026-11-24). Eight bits at 10 MHz
 * is 0.8 microseconds, so either the serial clock is slower than the device
 * tree's 10 MHz, or it is 10 MHz and something is idle more than half the
 * time. Timing a whole transfer cannot tell those apart, and the controller's
 * divider registers would - but `CONFIG_STRICT_DEVMEM` on this image refuses
 * to map them and the serial clock is a buried net between two ball-grid
 * packages with nowhere to put a probe.
 *
 * WHY THIS SIDE IS THE RIGHT INSTRUMENT, AND NOT MERELY THE LAST ONE. That
 * 1.79 figure was measured around a `write()` call, so it contains the
 * driver, the bridge and the scheduler as well as the bus. This core sees
 * only the bus: a peripheral-mode transfer begins when the controller starts
 * clocking and ends when the last bit lands. Measuring here subtracts the
 * entire host software stack from the number by construction.
 *
 * SO THE TWO OUTCOMES MEAN DIFFERENT THINGS. Around 0.8 microseconds per byte
 * here says the wire is near-continuous at 10 MHz and the rest of the 1.79
 * was host overhead - in which case the link has roughly twice the headroom
 * this project has been assuming, and the saturation figure is pessimistic.
 * Around 1.8 says the cost really is on the wire.
 *
 * HOW. Zephyr's timing functions, which on this core read the debug watchpoint
 * unit's cycle counter. This core runs from the internal oscillator at 64 MHz,
 * so one cycle is about 15.6 nanoseconds and a byte at 10 MHz is roughly 51
 * cycles - coarse enough to see, fine enough to separate 0.8 from 1.8.
 *
 * WHAT IS RECORDED. Counts, bytes and cycles per size bucket, so a slope can
 * be fitted. The slope is what answers the question; a single size cannot,
 * which is the same trap the first Linux sweep fell into. Buckets mirror the
 * kernel's own histogram so the two sides can be compared directly.
 *
 * NOT A DEBUG EXTRA. This stays in the shipping image. It costs two counter
 * reads per transfer, and it is the only way anybody will ever see what this
 * bus actually does.
 */

#define TIMING_BUCKETS 8

struct bus_timing {
	uint32_t count[TIMING_BUCKETS];
	uint32_t bytes[TIMING_BUCKETS];
	uint64_t cycles[TIMING_BUCKETS];
	uint32_t overflows;
};

static struct bus_timing timing;

/*
 * Transfers the driver refused. Counted separately from anything the protocol
 * layers see, because a refused transfer never reached the bus - treating it
 * as a bus error would blame the far end for a configuration fault on this
 * side, which is exactly the wrong place to look.
 */
static uint32_t bus_errors;

/* Bucket by size, log2, so bucket n holds 2^n .. 2^(n+1)-1 bytes. */
static int size_bucket(size_t len)
{
	int b = 0;

	while (len > 1u && b < TIMING_BUCKETS - 1) {
		len >>= 1;
		b++;
	}
	return b;
}

/* Provided by main.c, which owns the layers above this one. */
size_t x8h7_build_outgoing(uint8_t *buf, size_t cap);
void x8h7_consume_incoming(const uint8_t *payload, uint16_t size);
int x8h7_bus_pending(void);

#define BUS_NODE DT_NODELABEL(spi3)

#if !DT_NODE_HAS_STATUS(BUS_NODE, okay)
#error "spi3 is not enabled. The bus to the application processor is this \
firmware's only channel, so building without it would produce an image that \
runs and cannot be reached."
#endif

/*
 * The request line. Read from `zephyr,user` rather than from the bus node,
 * because Zephyr validates properties against each node's binding and the
 * serial peripheral interface binding has no request line in it - putting it
 * there fails the build.
 */
#define USER_NODE DT_PATH(zephyr_user)
#define HAVE_REQ_LINE DT_NODE_HAS_PROP(USER_NODE, x8h7_req_gpios)

#if HAVE_REQ_LINE
static const struct gpio_dt_spec req_line =
	GPIO_DT_SPEC_GET(USER_NODE, x8h7_req_gpios);
#else
#warning "No x8h7-req-gpios: this image cannot ask for an exchange, and the \
host only exchanges when it has work - about once a second at idle. It will \
run, and anything it queues will leave late or not at all."
#endif

#define BUS_STACK 2048
#define BUS_PRIORITY 3   /* above the acquisition thread: the controller waits */

static K_THREAD_STACK_DEFINE(bus_stack, BUS_STACK);
static struct k_thread bus_thread;

static const struct device *bus_dev;

/*
 * Mode 0, 8-bit, most significant bit first, peripheral.
 *
 * MODE 0 IS WRITTEN AS THE ABSENCE OF TWO FLAGS, which is why no mode appears
 * below. Zephyr has `SPI_MODE_CPOL` and `SPI_MODE_CPHA` and nothing that
 * spells out mode 0; clock polarity low with capture on the leading edge is
 * what you get by setting neither. `SPI_TRANSFER_MSB` is likewise defined as
 * zero. Both are named here in a comment rather than in the expression so
 * that the configuration is not mistaken for an incomplete one.
 *
 * A FREQUENCY MUST BE GIVEN EVEN THOUGH THIS SIDE DOES NOT DRIVE THE CLOCK.
 * This was zero at first, with a comment explaining that the application
 * processor owns the clock - which is true and still produced a link that
 * could not work. `spi_stm32_configure` searches the prescaler table for the
 * first divider whose output is at or below the requested frequency:
 *
 *     for (br = 0; br < ARRAY_SIZE(scaler); ++br) {
 *             uint32_t clk = clock >> (br + shift);
 *             if (clk <= config->frequency) { break; }
 *     }
 *     if (br >= ARRAY_SIZE(scaler)) { return -EINVAL; }
 *
 * Nothing is at or below zero, so the search runs off the end and EVERY
 * transfer returns `-EINVAL` before touching the bus. The prescaler it
 * computes is then ignored, because a peripheral takes its clock from the
 * controller - but it has to be computable.
 *
 * So this is the rate the bus actually runs at, measured rather than assumed
 * (docs/MEASURED.md, 2026-11-24). Any achievable value would do; a real one
 * means the number does not mislead the next reader.
 */
#define BUS_NOMINAL_HZ 10000000

static const struct spi_config bus_cfg = {
	.frequency = BUS_NOMINAL_HZ,
	.operation = SPI_OP_MODE_PERIPHERAL | SPI_WORD_SET(8) |
		     SPI_TRANSFER_MSB,
	.slave = 0,
	/*
	 * No chip-select control. In peripheral mode the application
	 * processor drives slave select, so there is nothing for this side to
	 * assert - the field is left at its zero value rather than written,
	 * which is also what silences a missing-braces warning about
	 * initializing a nested struct with a flat zero.
	 */
};

/*
 * Buffers. Static and separate per direction, because a peripheral-mode
 * transfer is handed to direct memory access and must not move or be shared
 * with the thread that fills it.
 */
/*
 * The largest payload the far end accepts, and the total every exchange
 * moves. The cap is the Linux driver's, not the protocol document's: the
 * document allows 2048 and the driver truncates at 1024, so 1024 is the
 * figure that matters (see shared/x8h7.h).
 */
#define X8H7_MAX_PAYLOAD      (X8H7_MAX_SUPERFRAME - X8H7_HDR_BYTES)
#define X8H7_FIXED_EXCHANGE   X8H7_MAX_SUPERFRAME

static uint8_t tx_buf[X8H7_FIXED_EXCHANGE];
static uint8_t rx_buf[X8H7_FIXED_EXCHANGE];

static struct x8h7_stats bus_stats;

static int exchange(uint8_t *tx, uint8_t *rx, size_t len)
{
	const struct spi_buf txb = { .buf = tx, .len = len };
	const struct spi_buf rxb = { .buf = rx, .len = len };
	const struct spi_buf_set txs = { .buffers = &txb, .count = 1 };
	const struct spi_buf_set rxs = { .buffers = &rxb, .count = 1 };
	timing_t t0, t1;
	uint64_t elapsed;
	int rc;
	int b;

	/*
	 * The counter is read as late and as early as possible around the
	 * call. Everything between the two reads is the driver arming the
	 * peripheral and then BLOCKING until the controller clocks - and that
	 * block is most of it, since this side waits for a bus it does not
	 * drive. So this interval is dominated by the controller's own
	 * timing rather than by anything measurable here, which is exactly
	 * what makes it the wire measurement.
	 */
	t0 = timing_counter_get();
	rc = spi_transceive(bus_dev, &bus_cfg, &txs, &rxs);
	t1 = timing_counter_get();

	if (rc < 0) {
		return rc;
	}

	elapsed = timing_cycles_get(&t0, &t1);
	b = size_bucket(len);

	/*
	 * A transfer that waited a long time for the controller to arrive
	 * tells us nothing about the clock - it measures how idle the bus was.
	 * Those are counted separately rather than averaged in, because a
	 * single idle wait of a second would swamp thousands of real
	 * measurements and the mean would then describe the wait.
	 *
	 * The threshold is one millisecond, which is far longer than any
	 * legitimate transfer here: 1024 bytes at even 1 MHz is 8 ms, so this
	 * does admit a pathologically slow clock. It is a guard against idle
	 * waits, not a correctness check.
	 */
	if (elapsed > (uint64_t)sys_clock_hw_cycles_per_sec() / 1000u) {
		timing.overflows++;
		return rc;
	}

	timing.count[b]++;
	timing.bytes[b] += (uint32_t)len;
	timing.cycles[b] += elapsed;
	return rc;
}

const struct bus_timing *x8h7_bus_timing(void)
{
	return &timing;
}

uint32_t x8h7_bus_timing_hz(void)
{
	return (uint32_t)sys_clock_hw_cycles_per_sec();
}

/*
 * ===========================================================================
 * THE REQUEST LINE IS EDGE-TRIGGERED. PULSE IT, DO NOT HOLD IT.
 * ===========================================================================
 *
 * This had two bugs stacked on each other, and the first one hid the second.
 *
 * WRONG TRIGGER. The host's device tree says `interrupts = <9 8>`, and flag 8
 * is `IRQ_TYPE_LEVEL_LOW`, so this code held the line asserted while bytes
 * were queued. The device tree is not what the kernel ends up using: the
 * driver asks for the interrupt with `IRQF_TRIGGER_FALLING`, which overrides
 * the tree. The running system says so plainly:
 *
 *     $ grep x8h7 /proc/interrupts
 *     78:  11454  0  0  0  gpio-mxc  9  Edge  x8h7
 *                                       ^^^^
 *
 * `Edge`. Holding the line low therefore produces exactly ONE interrupt ever
 * - the first assertion - and every request after it is silent, because there
 * is no new falling edge to see.
 *
 * The earlier comment here had the reasoning backwards: it warned that
 * pulsing "lets a request land while the host is not looking", which is the
 * hazard for a LEVEL line. For an edge line the hazard is the opposite, and
 * holding is the broken choice.
 *
 * WRONG POLARITY TOO. The pin is declared `GPIO_ACTIVE_LOW`, so Zephyr's
 * logical 1 means asserted and drives the pin low. The old code asserted by
 * writing 0, which released it instead. The two bugs together meant the line
 * went high at boot and never moved again - and because the host also starts
 * an exchange whenever something is queued, nothing obviously broke, which is
 * how this survived three flashes.
 *
 * 11454 interrupts under the vendor's firmware is the measure of how much this
 * line does. It is not decoration.
 */

static void request_release(void)
{
#if HAVE_REQ_LINE
	/* Logical 0 on an active-low pin: released, driven high. */
	gpio_pin_set_dt(&req_line, 0);
#endif
}

static void request_assert(void)
{
#if HAVE_REQ_LINE
	/*
	 * A falling edge, built deliberately: make sure the line is high, let
	 * it settle, then drive it low. Asserting a line that is already
	 * asserted creates no edge at all, which is the bug above.
	 *
	 * One microsecond is far longer than this pin needs and far shorter
	 * than anything that cares. It is spent once per exchange request.
	 */
	gpio_pin_set_dt(&req_line, 0);
	k_busy_wait(1);
	gpio_pin_set_dt(&req_line, 1);
#endif
}

static void bus_loop(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	for (;;) {
		size_t our_total;
		uint16_t our_payload;
		uint16_t their_payload = 0;
		int rc;

		/*
		 * ==========================================================
		 * ARM EACH PHASE SEPARATELY. NOT TESTED AGAINST HARDWARE.
		 * ==========================================================
		 *
		 * This has never completed an exchange on a board. It is the
		 * design the evidence supports, written down so the next bench
		 * session starts from it instead of from the one it replaces.
		 *
		 * WHAT IT REPLACES, AND WHY. A previous version armed ONE
		 * transfer of the full superframe and let it cover both
		 * chip-select phases, which removed the re-arming window
		 * entirely. It cannot work, and the reason is in the
		 * controller's own driver: a failed header checksum makes the
		 * controller SKIP the payload phase. A single long armed
		 * transfer has no notion of phase, so once this side's
		 * position in its buffer diverges from the controller's phase
		 * boundaries - one missed exchange at startup is enough - the
		 * next header phase transmits bytes 4 to 7 instead of 0 to 3,
		 * the checksum fails, the payload is skipped, and this side
		 * waits forever for bytes that will never be sent. Nothing
		 * realigns it. One slip is permanent.
		 *
		 * Arming per phase costs a re-arming window and bounds the
		 * damage: every phase starts at a known offset, so a bad
		 * exchange costs one exchange.
		 *
		 * THE CONSTANT LENGTH IS KEPT, and it is the useful half of
		 * the refuted design. The controller clocks
		 * max(our length, their length) in the payload phase, so
		 * declaring the maximum every time makes that phase a constant
		 * size - and the second arm therefore needs NO header parse to
		 * size it. That takes the parse out of the window, which is
		 * the part that has to be fast.
		 *
		 * WHAT IS STILL WRONG WITH IT. The window is still an entire
		 * `spi_transceive` call, which takes a mutex and reconfigures
		 * the peripheral. The vendor requires direct memory access
		 * armed "BEFORE the 2nd CS falling edge", and the measured
		 * failure was exactly that: TSIZE 4, CTSIZE 1, three of four
		 * header bytes caught by a peripheral armed too late. This
		 * code is unlikely to beat that window; it is here because it
		 * is the right SHAPE, and because the real fix - a
		 * slave-select-edge driven path that re-arms in register
		 * writes - cannot be expressed through this API at all. See
		 * docs/MEASURED.md.
		 */
		our_total = x8h7_build_outgoing(tx_buf, sizeof(tx_buf));
		if (our_total < X8H7_HDR_BYTES) {
			our_total = X8H7_HDR_BYTES;
		}
		our_payload = (uint16_t)(our_total - X8H7_HDR_BYTES);

		/* Clear the tail BEFORE the exchange, never inside the window.
		 * Without it the far end receives whatever the last exchange
		 * left behind - protocol data from an earlier moment, which is
		 * the worst kind of garbage because it parses cleanly. */
		if (our_payload < X8H7_MAX_PAYLOAD) {
			memset(&tx_buf[X8H7_HDR_BYTES + our_payload], 0,
			       X8H7_MAX_PAYLOAD - our_payload);
		}

		/* Declare the maximum, not what was built: it makes the
		 * payload phase a constant size. The subframes are
		 * self-delimiting, so trailing zeros are simply not
		 * subframes and overstating the length misleads nobody. */
		x8h7_write_header(tx_buf, X8H7_MAX_PAYLOAD);

		if (our_payload > 0u || x8h7_bus_pending() != 0) {
			request_assert();
		}

		/* --- phase 1: the header, four bytes at offset zero -------- */
		rc = exchange(tx_buf, rx_buf, X8H7_HDR_BYTES);
		if (rc < 0) {
			/* BACK OFF rather than spin. A bare `continue` here once
			 * ran this thread flat out and starved the acquisition
			 * thread from 329 blocks in three seconds to zero,
			 * taking the rest of the firmware down with the link. */
			bus_errors++;
			k_msleep(1);
			continue;
		}

		/* --- phase 2: a constant-size payload, no parse first ------
		 *
		 * Armed immediately and unconditionally. Nothing is examined
		 * between the two calls, because anything examined here is
		 * spent inside the window. The received header is parsed
		 * afterwards, from bytes already in the buffer.
		 */
		rc = exchange(&tx_buf[X8H7_HDR_BYTES],
			      &rx_buf[X8H7_HDR_BYTES], X8H7_MAX_PAYLOAD);

		request_release();

		if (rc < 0) {
			bus_errors++;
			k_msleep(1);
			continue;
		}

		/* Now the header, after the fact. */
		if (x8h7_parse_header(rx_buf, &their_payload, &bus_stats) != X8H7_OK) {
			continue;
		}

		/*
		 * Walk only what arrived AND only what was declared. `rc` is
		 * what the driver really moved, which can be short of what was
		 * armed; the declared length can be shorter still. Trusting
		 * either alone reads the previous exchange out of the tail.
		 */
		if (their_payload > 0u) {
			uint16_t got = (uint16_t)((size_t)rc < their_payload
						 ? (size_t)rc : their_payload);

			if (got > 0u) {
				x8h7_consume_incoming(&rx_buf[X8H7_HDR_BYTES], got);
			}
		}
	}
}

int x8h7_bus_start(void)
{
	bus_dev = DEVICE_DT_GET(BUS_NODE);
	if (!device_is_ready(bus_dev)) {
		return -1;
	}

#if HAVE_REQ_LINE
	if (!gpio_is_ready_dt(&req_line)) {
		return -1;
	}
	/* Starts released: there is nothing to send yet, and a line asserted
	 * at boot asks for an exchange this firmware cannot yet fill. */
	/* Starts released - high on an active-low pin - so the first real
	 * request produces a genuine falling edge rather than relying on
	 * whatever level the pin happened to come up at. */
	if (gpio_pin_configure_dt(&req_line, GPIO_OUTPUT_INACTIVE) < 0) {
		return -1;
	}
#endif

	/*
	 * Started before the thread, so no transfer can be timed against an
	 * uninitialized counter. A counter that was never started reads zero
	 * forever, which would make every transfer look instantaneous.
	 */
	timing_init();
	timing_start();

	k_thread_create(&bus_thread, bus_stack, K_THREAD_STACK_SIZEOF(bus_stack),
			bus_loop, NULL, NULL, NULL, BUS_PRIORITY, 0, K_NO_WAIT);
	k_thread_name_set(&bus_thread, "x8h7_bus");
	return 0;
}

const struct x8h7_stats *x8h7_bus_stats(void)
{
	return &bus_stats;
}
