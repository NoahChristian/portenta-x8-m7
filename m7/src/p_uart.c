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
 *
 * Which universal synchronous/asynchronous receiver/transmitter (USART) and
 * which pins: USART2, transmit PD5, receive PD6, request to send PD4, clear
 * to send PD3 - the board's pinout. Set in the application overlay.
 *
 * TWO RINGS, because neither side may wait for the other. The host's writes
 * arrive a subframe at a time with nothing on the link to say "slow down",
 * and at 9600 baud a full subframe takes a quarter of a second to leave. So
 * writes land in a transmit ring the interrupt drains, and a write that does
 * not fit is COUNTED, not blocked on. Received bytes land in a receive ring
 * the interrupt fills and the peripheral thread empties into subframes.
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/ring_buffer.h>

#include "periph.h"
#include "x8h7.h"

#define OP_DATA      0x01u
#define OP_CONFIGURE 0x10u

#define UART_TX_RING_BYTES 4096u
#define UART_RX_RING_BYTES 2048u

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
			} else {
				uart_irq_tx_disable(dev);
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
	ready = 1;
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

void p_uart_service(void)
{
	uint8_t chunk[UART_RX_CHUNK_BYTES];
	unsigned int key;
	uint32_t got;

	if (!ready) {
		return;
	}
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
	                 "uart_bad_op %u\n",
	                 ready, (unsigned)baud_now, (unsigned)configs,
	                 (unsigned)config_errors, last_config_rc,
	                 (unsigned)tx_bytes, (unsigned)tx_dropped_bytes,
	                 (unsigned)rx_bytes, (unsigned)rx_dropped_bytes,
	                 (unsigned)bad_op_n);

	return (n < 0 || (size_t)n >= cap) ? -1 : n;
}
