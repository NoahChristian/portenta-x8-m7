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

#include "x8h7.h"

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
 * NO FREQUENCY IS REQUESTED. The application processor owns the clock, so
 * whatever it drives is what happens - this board's device tree says 10 MHz
 * for this image (docs/MEASURED.md, 2026-11-24), and a newer image could
 * double that without this file changing.
 */
static const struct spi_config bus_cfg = {
	.frequency = 0,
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
static uint8_t tx_hdr[X8H7_HDR_BYTES];
static uint8_t rx_hdr[X8H7_HDR_BYTES];
static uint8_t tx_payload[X8H7_MAX_SUPERFRAME];
static uint8_t rx_payload[X8H7_MAX_SUPERFRAME];

static struct x8h7_stats bus_stats;

static int exchange(uint8_t *tx, uint8_t *rx, size_t len)
{
	const struct spi_buf txb = { .buf = tx, .len = len };
	const struct spi_buf rxb = { .buf = rx, .len = len };
	const struct spi_buf_set txs = { .buffers = &txb, .count = 1 };
	const struct spi_buf_set rxs = { .buffers = &rxb, .count = 1 };

	return spi_transceive(bus_dev, &bus_cfg, &txs, &rxs);
}

static void set_request(bool wanted)
{
#if HAVE_REQ_LINE
	/* Active low, and HELD rather than pulsed - see the top of this file. */
	gpio_pin_set_dt(&req_line, wanted ? 0 : 1);
#else
	ARG_UNUSED(wanted);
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
		size_t len;
		int rc;

		/*
		 * Build our side BEFORE the header goes out, because the
		 * header states the length and the length has to be true. A
		 * build that happened after would announce one size and send
		 * another, and the far end trusts the header's length field -
		 * it is the only field in this protocol with a check on it.
		 */
		our_total = x8h7_build_outgoing(tx_payload, sizeof(tx_payload));
		if (our_total < X8H7_HDR_BYTES) {
			/* Nothing could be built. Announce an empty
			 * superframe rather than skipping the exchange: the
			 * controller is going to clock one either way. */
			our_total = X8H7_HDR_BYTES;
			x8h7_write_header(tx_payload, 0);
		}
		our_payload = (uint16_t)(our_total - X8H7_HDR_BYTES);

		/* The header the builder already wrote, sent on its own. */
		memcpy(tx_hdr, tx_payload, X8H7_HDR_BYTES);

		set_request(our_payload > 0u || x8h7_bus_pending() != 0);

		/* --- transfer 1: four bytes each way, blocks until clocked - */
		rc = exchange(tx_hdr, rx_hdr, X8H7_HDR_BYTES);
		if (rc < 0) {
			continue;
		}
		if ((size_t)rc < X8H7_HDR_BYTES) {
			/* The controller clocked a partial header. There is no
			 * length to trust, so nothing is parsed and the next
			 * exchange starts clean. */
			bus_stats.malformed++;
			continue;
		}
		if (x8h7_parse_header(rx_hdr, &their_payload, &bus_stats) != X8H7_OK) {
			/* Counted inside parse_header. The payload transfer
			 * still has to happen, because the controller has
			 * already decided how many bytes it is clocking and
			 * refusing to participate desynchronizes the bus. */
			their_payload = 0;
		}

		/* --- transfer 2: the longer of the two lengths ------------- */
		len = (our_payload > their_payload) ? our_payload : their_payload;
		if (len > X8H7_MAX_SUPERFRAME) {
			len = X8H7_MAX_SUPERFRAME;
		}
		if (len == 0u) {
			/* Both sides had nothing. The exchange is complete. */
			set_request(false);
			continue;
		}

		/* Anything past our own payload must be defined rather than
		 * stale: without this the far end receives whatever the last
		 * exchange left in the buffer, which is well-formed-looking
		 * protocol data from an earlier moment. */
		if (len > our_payload) {
			memset(&tx_payload[X8H7_HDR_BYTES + our_payload], 0,
			       len - our_payload);
		}

		rc = exchange(&tx_payload[X8H7_HDR_BYTES], rx_payload, len);
		if (rc < 0) {
			continue;
		}

		/*
		 * Our bytes are gone, so the request is withdrawn here and
		 * not before. Withdrawing it earlier - at the header, say -
		 * would release the line while the payload was still queued.
		 */
		set_request(false);

		/* Parse only what actually arrived, never the buffer's
		 * length: a short transfer leaves the tail holding the
		 * previous exchange's bytes. */
		if (their_payload > 0u) {
			uint16_t got = (uint16_t)(((size_t)rc < their_payload)
						  ? (size_t)rc : their_payload);
			x8h7_consume_incoming(rx_payload, got);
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
	if (gpio_pin_configure_dt(&req_line, GPIO_OUTPUT_INACTIVE) < 0) {
		return -1;
	}
#endif

	k_thread_create(&bus_thread, bus_stack, K_THREAD_STACK_SIZEOF(bus_stack),
			bus_loop, NULL, NULL, NULL, BUS_PRIORITY, 0, K_NO_WAIT);
	k_thread_name_set(&bus_thread, "x8h7_bus");
	return 0;
}

const struct x8h7_stats *x8h7_bus_stats(void)
{
	return &bus_stats;
}
