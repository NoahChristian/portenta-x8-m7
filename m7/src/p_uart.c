/*
 * p_uart - the serial port the host sees as /dev/ttyX0, identifier 0x05.
 *
 * SPDX-License-Identifier: MIT
 *
 * THE WIRE, from the host's module (interface fact; docs/PROVENANCE.md):
 *
 *   0x10 configure  4 bytes, one little-endian word:
 *                     bits 3..0  data bits (7 or 8)
 *                     bits 5..4  stop bits (1 or 2)
 *                     bits 7..6  parity: 0 even, 1 odd, 2 none
 *                     bit  8     hardware flow control
 *                     bits 31..9 baud rate
 *   0x01 data       bytes to transmit, host to here; bytes received,
 *                   here to host, same opcode
 *   0x02 status     here to host only, 13 bytes:
 *                     byte 0      bit 0 set when the transmit ring is empty
 *                     bytes 1-4   transmit ring size in bytes
 *                     bytes 5-8   bytes accepted from the host since boot,
 *                                 counting any the ring had no room for
 *                     bytes 9-12  bytes taken out of the ring since boot
 *                   all little-endian. Defined by this project: the host's
 *                   module named the opcode and stored its first byte, and
 *                   nothing sent it.
 *
 * Which universal synchronous/asynchronous receiver/transmitter (USART) and
 * which pins: USART2, transmit PD5, receive PD6, request to send PD4, clear
 * to send PD3 - the board's pinout. Set in the application overlay.
 *
 * TWO RINGS, because neither side may wait for the other. The host's writes
 * arrive a subframe at a time, and at 9600 baud a full subframe takes a
 * quarter of a second to leave. So writes land in a transmit ring the
 * interrupt drains, and a write that does not fit is COUNTED, not blocked
 * on. Received bytes land in a receive ring the interrupt fills and the
 * peripheral thread empties into subframes.
 *
 * BACK PRESSURE IS A WINDOW THE HOST KEEPS, from the status above. The host
 * sends only while what it has sent, less what this side reports taken, is
 * under the ring's size, so a host that keeps to it never overfills the
 * ring. Without it a single 20000-byte write at 115200 baud overflowed the
 * ring and lost all but 4226 bytes, measured 2026-12-08.
 *
 * The counts run from boot and are never reset, so a status lost or sent
 * twice changes nothing: the next one carries the whole state. A status goes
 * out when the host configures the port, at boot, each time another
 * UART_TX_REPORT_BYTES have been taken, and when the ring runs empty. The
 * last is what lets a host whose window is full always resume: the ring
 * empties, and that is reported.
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/ring_buffer.h>

#include "periph.h"
#include "x8h7.h"

#define OP_DATA      0x01u
#define OP_STATUS    0x02u
#define OP_CONFIGURE 0x10u

#define UART_TX_RING_BYTES 4096u
#define UART_RX_RING_BYTES 2048u

/*
 * How much the ring drains between status reports while it is not empty.
 * A quarter of the ring, so a host whose window is full gets room back
 * while three quarters are still queued and the line never runs dry
 * waiting for the link. At 921600 baud that is one status every 11 ms.
 */
#define UART_TX_REPORT_BYTES (UART_TX_RING_BYTES / 4u)

#define UART_STATUS_BYTES 13u
#define UART_STATUS_TX_EMPTY 0x01u

/*
 * The most received bytes put in one subframe. Small enough that a burst is
 * spread across exchanges rather than holding one up, large enough that a
 * steady stream at the fastest baud the host allows does not cost a
 * subframe per byte.
 */
#define UART_RX_CHUNK_BYTES 240u

static const struct device *const port = DEVICE_DT_GET(DT_NODELABEL(usart2));

RING_BUF_DECLARE(tx_ring, UART_TX_RING_BYTES);
RING_BUF_DECLARE(rx_ring, UART_RX_RING_BYTES);

static int ready;
static uint32_t tx_bytes;
static uint32_t tx_dropped_bytes;
static uint32_t rx_bytes;
static uint32_t rx_dropped_bytes;
static uint32_t configs;
static uint32_t config_errors;
static int last_config_rc;
static uint32_t baud_now;
static uint32_t bad_op_n;

/* The window's two counts, from boot, wrapping. Accepted is written by the
 * peripheral thread, taken by the transmit interrupt. */
static uint32_t tx_accepted_bytes;
static volatile uint32_t tx_taken_bytes;
/* Taken as of the last status the reply queue accepted, and as of the last
 * wake the interrupt raised for one. */
static uint32_t tx_reported_bytes;
static uint32_t tx_wake_mark_bytes;
/* Set by configure, at boot, and by the interrupt each UART_TX_REPORT_BYTES
 * taken; a status goes out whatever the counts. */
static volatile int status_due;
static uint32_t status_sent;
static uint32_t status_refused;

static void isr(const struct device *dev, void *user)
{
	uint8_t buf[32];
	int got;
	uint32_t put;

	ARG_UNUSED(user);

	uart_irq_update(dev);
	while (uart_irq_is_pending(dev)) {
		if (uart_irq_rx_ready(dev)) {
			got = uart_fifo_read(dev, buf, sizeof(buf));
			if (got > 0) {
				put = ring_buf_put(&rx_ring, buf, (uint32_t)got);
				rx_bytes += put;
				rx_dropped_bytes += (uint32_t)got - put;
				periph_wake();
			}
		}
		if (uart_irq_tx_ready(dev)) {
			/*
			 * ONE BYTE PER READY, because that is what this
			 * part's serial peripheral takes with its FIFO off,
			 * which is how Zephyr runs it. Ready means room for
			 * at least one, so the fill below cannot refuse the
			 * byte just taken out of the ring.
			 */
			uint8_t ch;

			if (ring_buf_get(&tx_ring, &ch, 1u) == 1u) {
				if (uart_fifo_fill(dev, &ch, 1) == 1) {
					tx_bytes++;
				} else {
					tx_dropped_bytes++;
				}
				/* Taken either way: the ring has the room back. */
				tx_taken_bytes++;
				if (tx_taken_bytes - tx_wake_mark_bytes >=
				    UART_TX_REPORT_BYTES) {
					tx_wake_mark_bytes = tx_taken_bytes;
					status_due = 1;
					periph_wake();
				}
			} else {
				uart_irq_tx_disable(dev);
				/* Empty: the thread reports it if the host
				 * has not heard the final count. */
				periph_wake();
			}
		}
		uart_irq_update(dev);
	}
}

void p_uart_init(void)
{
	if (!device_is_ready(port)) {
		return;
	}
	(void)uart_irq_callback_user_data_set(port, isr, NULL);
	uart_irq_rx_enable(port);
	/* A host that had the port open across a reset of this side holds
	 * counts from before it; the first status tells it they restarted. */
	status_due = 1;
	ready = 1;
	periph_wake();
}

static void configure(const uint8_t *d)
{
	uint32_t w = (uint32_t)d[0] | ((uint32_t)d[1] << 8) |
	             ((uint32_t)d[2] << 16) | ((uint32_t)d[3] << 24);
	uint32_t bits = w & 0xFu;
	uint32_t stop = (w >> 4) & 0x3u;
	uint32_t parity = (w >> 6) & 0x3u;
	uint32_t flow = (w >> 8) & 0x1u;
	uint32_t baud = w >> 9;
	struct uart_config cfg;

	configs++;
	cfg.baudrate = baud;
	cfg.data_bits = (bits == 7u) ? UART_CFG_DATA_BITS_7 :
	                               UART_CFG_DATA_BITS_8;
	cfg.stop_bits = (stop == 2u) ? UART_CFG_STOP_BITS_2 :
	                               UART_CFG_STOP_BITS_1;
	switch (parity) {
	case 0u:
		cfg.parity = UART_CFG_PARITY_EVEN;
		break;
	case 1u:
		cfg.parity = UART_CFG_PARITY_ODD;
		break;
	default:
		cfg.parity = UART_CFG_PARITY_NONE;
		break;
	}
	cfg.flow_ctrl = flow ? UART_CFG_FLOW_CTRL_RTS_CTS :
	                       UART_CFG_FLOW_CTRL_NONE;

	last_config_rc = uart_configure(port, &cfg);
	if (last_config_rc != 0) {
		config_errors++;
		return;
	}
	baud_now = baud;
}

void p_uart_handle(uint8_t opcode, const uint8_t *d, uint16_t n)
{
	unsigned int key;
	uint32_t put;

	if (!ready) {
		return;
	}
	switch (opcode) {
	case OP_CONFIGURE:
		if (n != 4u) {
			config_errors++;
			return;
		}
		configure(d);
		/* Answered with a status whether or not it took: it is how
		 * the host learns this side keeps the window at all. */
		status_due = 1;
		return;

	case OP_DATA:
		/*
		 * Interrupts held off across the put: the transmit interrupt
		 * claims from this ring, and Zephyr's ring buffer leaves
		 * concurrency to its caller.
		 */
		key = irq_lock();
		put = ring_buf_put(&tx_ring, d, n);
		irq_unlock(key);
		/* All n, stored or not: the host counted all n as sent, and
		 * the difference shows up as dropped, not as a window that
		 * never closes. */
		tx_accepted_bytes += n;
		tx_dropped_bytes += (uint32_t)n - put;
		if (put > 0u) {
			uart_irq_tx_enable(port);
		}
		return;

	default:
		bad_op_n++;
		return;
	}
}

static void put_le32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

/*
 * Send a status if one is due. Not sent is not lost: tx_reported_bytes moves
 * only when the reply queue accepts one, so a refused status is tried again
 * on the next pass, and the empty-ring rule below keeps it due until then.
 */
static void status_retry_fn(struct k_timer *t)
{
	ARG_UNUSED(t);
	periph_wake();
}

/*
 * A refused status is retried on a timer rather than on the next traffic,
 * because there may be none: a host whose window is full sends nothing
 * until it hears this status, and with the ring empty the interrupt raises
 * nothing either.
 */
static K_TIMER_DEFINE(status_retry, status_retry_fn, NULL);

static void status_service(void)
{
	uint8_t s[UART_STATUS_BYTES];
	unsigned int key;
	uint32_t taken;
	int empty;
	int due;

	/* Claimed before the counts are read, so one the interrupt sets
	 * after this point is kept for the next pass. */
	key = irq_lock();
	due = status_due;
	status_due = 0;
	taken = tx_taken_bytes;
	empty = ring_buf_is_empty(&tx_ring);
	irq_unlock(key);

	if (!due && !(empty && taken != tx_reported_bytes)) {
		return;
	}
	s[0] = empty ? UART_STATUS_TX_EMPTY : 0u;
	put_le32(&s[1], UART_TX_RING_BYTES);
	put_le32(&s[5], tx_accepted_bytes);
	put_le32(&s[9], taken);
	if (periph_reply(X8H7_PERIPH_UART, OP_STATUS, s, sizeof(s)) != 0) {
		status_refused++;
		status_due = 1;
		k_timer_start(&status_retry, K_MSEC(1), K_NO_WAIT);
		return;
	}
	status_sent++;
	tx_reported_bytes = taken;
}

void p_uart_service(void)
{
	uint8_t chunk[UART_RX_CHUNK_BYTES];
	unsigned int key;
	uint32_t got;

	if (!ready) {
		return;
	}
	status_service();
	for (;;) {
		key = irq_lock();
		got = ring_buf_get(&rx_ring, chunk, sizeof(chunk));
		irq_unlock(key);
		if (got == 0u) {
			return;
		}
		if (periph_reply(X8H7_PERIPH_UART, OP_DATA, chunk,
		                 (uint16_t)got) != 0) {
			/* Counted by the queue; these bytes are gone. */
			rx_dropped_bytes += got;
		}
	}
}

int p_uart_report(char *out, size_t cap)
{
	int n = snprintk(out, cap,
	                 "uart_ready %d\nuart_baud %u\nuart_configs %u\n"
	                 "uart_config_errors %u\nuart_config_rc %d\n"
	                 "uart_tx_bytes %u\nuart_tx_dropped_bytes %u\n"
	                 "uart_rx_bytes %u\nuart_rx_dropped_bytes %u\n"
	                 "uart_bad_op %u\nuart_tx_accepted_bytes %u\n"
	                 "uart_tx_taken_bytes %u\nuart_status_sent %u\n"
	                 "uart_status_refused %u\n",
	                 ready, (unsigned)baud_now, (unsigned)configs,
	                 (unsigned)config_errors, last_config_rc,
	                 (unsigned)tx_bytes, (unsigned)tx_dropped_bytes,
	                 (unsigned)rx_bytes, (unsigned)rx_dropped_bytes,
	                 (unsigned)bad_op_n, (unsigned)tx_accepted_bytes,
	                 (unsigned)tx_taken_bytes, (unsigned)status_sent,
	                 (unsigned)status_refused);

	return (n < 0 || (size_t)n >= cap) ? -1 : n;
}
