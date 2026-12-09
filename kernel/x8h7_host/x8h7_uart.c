// SPDX-License-Identifier: MIT
/*
 * x8h7_uart - the coprocessor's serial port, /dev/ttyX0.
 *
 * Peripheral 0x05. Opcode 0x10 configures the line, 0x01 carries data both
 * ways, and 0x02 is the coprocessor's status: its transmit ring's size and
 * two counts from its boot, bytes accepted and bytes taken out of the ring.
 * This module keeps a transmit window from that status and never has more
 * than the ring's size outstanding. Sending sleeps, so it runs in a work
 * item; the receiver only copies into the tty layer and wakes that work.
 * See docs/notes/kernel/x8h7_host.md, "The UART module".
 */
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/serial.h>
#include <linux/serial_core.h>
#include <linux/tty.h>
#include <linux/tty_flip.h>
#include <linux/workqueue.h>
#include <linux/spinlock.h>
#include <linux/wait.h>
#include <linux/slab.h>
#include <asm/unaligned.h>

#include "x8h7_core.h"

#define X8H7_UART_NAME       "x8h7_uart"
#define X8H7_UART_TTY        "ttyX"
#define X8H7_UART_MAJOR      204
#define X8H7_UART_MINOR      5
#define X8H7_UART_PORT_TYPE  1000
#define X8H7_UART_CLOCK_HZ   24000000u
#define X8H7_UART_BAUD_MAX   2000000u

#define X8H7_UART_OP_DATA    0x01
#define X8H7_UART_OP_STATUS  0x02
#define X8H7_UART_OP_CONFIG  0x10

/* The status body: flags, ring size, accepted, taken; little-endian. */
#define X8H7_UART_STATUS_LEN 13
#define X8H7_UART_ST_EMPTY   0x01

/* Configure word fields, as m7/src/p_uart.c decodes them. */
#define X8H7_UART_CFG_STOP_SHIFT   4
#define X8H7_UART_CFG_PARITY_SHIFT 6
#define X8H7_UART_CFG_FLOW         BIT(8)
#define X8H7_UART_CFG_BAUD_SHIFT   9
#define X8H7_UART_PARITY_EVEN      0u
#define X8H7_UART_PARITY_ODD       1u
#define X8H7_UART_PARITY_NONE      2u

/* How long a configure waits for the first status; see the work item. */
#define X8H7_UART_FIRST_STATUS_MS  100
/* Refusals of one chunk before it is dropped rather than retried. */
#define X8H7_UART_SEND_TRIES       3

static unsigned long uart_tx_dropped_bytes;
module_param(uart_tx_dropped_bytes, ulong, 0444);
MODULE_PARM_DESC(uart_tx_dropped_bytes,
	"bytes taken from the transmit buffer that the link refused");

static unsigned long uart_rx_dropped_bytes;
module_param(uart_rx_dropped_bytes, ulong, 0444);
MODULE_PARM_DESC(uart_rx_dropped_bytes,
	"received bytes the tty layer had no room for");

static unsigned long uart_resyncs;
module_param(uart_resyncs, ulong, 0444);
MODULE_PARM_DESC(uart_resyncs,
	"times the sent count was reset to the coprocessor's accepted count");

struct x8h7_uart {
	struct uart_port         port;
	struct workqueue_struct *wq;
	struct work_struct       tx_work;
	wait_queue_head_t        status_wait;
	bool                     rx_on;      /* under port.lock */

	/* The pending configure, under port.lock. */
	bool                     cfg_due;
	u32                      cfg_word;
	/* Bumped by flush_buffer, under port.lock. */
	unsigned int             tx_gen;

	/* The transmit window, under win_lock. All counts wrap. */
	spinlock_t               win_lock;
	bool                     win_known;  /* a status has arrived */
	bool                     win_empty;  /* its ring was empty */
	u32                      win_ring;   /* ring size in bytes */
	u32                      win_sent;   /* on the coprocessor's scale */
	u32                      win_taken;

	u8                       tx_buf[X8H7_SUBFRAME_MAX];
};

static struct uart_driver x8h7_uart_driver;

static struct x8h7_uart *to_x8h7_uart(struct uart_port *port)
{
	return container_of(port, struct x8h7_uart, port);
}

/*
 * Claim up to want bytes of the window and count them as sent, before they
 * are on the link: a status counting them as accepted can arrive while the
 * send is still running, and counted afterwards it would find the
 * coprocessor ahead of this side. Returns the claim, 0 when closed. Before
 * the first status nothing is paced.
 */
static unsigned int x8h7_uart_claim(struct x8h7_uart *u, unsigned int want)
{
	unsigned long flags;
	u32 out;

	spin_lock_irqsave(&u->win_lock, flags);
	if (u->win_known) {
		out = u->win_sent - u->win_taken;
		want = out >= u->win_ring ? 0 : min_t(u32, want, u->win_ring - out);
	}
	u->win_sent += want;
	spin_unlock_irqrestore(&u->win_lock, flags);
	return want;
}

/* Give back a claim whose bytes never reached the coprocessor. */
static void x8h7_uart_unclaim(struct x8h7_uart *u, unsigned int n)
{
	unsigned long flags;

	spin_lock_irqsave(&u->win_lock, flags);
	u->win_sent -= n;
	spin_unlock_irqrestore(&u->win_lock, flags);
}

/*
 * Take a status. In flight (sent less accepted) stays within 0..ring while
 * both counts share a start. Outside it they do not: this module loaded
 * after the coprocessor booted, or the coprocessor restarted under an open
 * port. Its count describes its ring, so it is adopted.
 */
static void x8h7_uart_status(struct x8h7_uart *u, const u8 *d, u16 len)
{
	unsigned long flags;
	u32 ring, accepted, taken;
	s32 in_flight;

	if (len < X8H7_UART_STATUS_LEN)
		return;
	ring = get_unaligned_le32(d + 1);
	accepted = get_unaligned_le32(d + 5);
	taken = get_unaligned_le32(d + 9);
	if (!ring)
		return;

	spin_lock_irqsave(&u->win_lock, flags);
	in_flight = (s32)(u->win_sent - accepted);
	if (!u->win_known || in_flight < 0 || (u32)in_flight > ring) {
		if (u->win_known)
			uart_resyncs++;
		u->win_sent = accepted;
	}
	u->win_ring = ring;
	u->win_taken = taken;
	u->win_empty = d[0] & X8H7_UART_ST_EMPTY;
	u->win_known = true;
	spin_unlock_irqrestore(&u->win_lock, flags);

	/* The serial core bounds a drain by fifosize character times, and
	 * what is still to leave the line is the whole ring. */
	WRITE_ONCE(u->port.fifosize, ring);
	wake_up(&u->status_wait);
	/* A closed window ended the last pass; this may reopen it. */
	queue_work(u->wq, &u->tx_work);
}

/* Runs with the link lock held: copies into the tty layer and never sends. */
static void x8h7_uart_rx(void *ctx, const struct x8h7_subframe *sf)
{
	struct x8h7_uart *u = ctx;
	struct uart_port *port = &u->port;
	unsigned long flags;
	unsigned int took;

	if (sf->opcode == X8H7_UART_OP_STATUS) {
		x8h7_uart_status(u, sf->data, sf->size);
		return;
	}
	if (sf->opcode != X8H7_UART_OP_DATA || !sf->size)
		return;

	spin_lock_irqsave(&port->lock, flags);
	if (!u->rx_on) {
		/* Closed: nobody reads, so it is not kept for the next open. */
		spin_unlock_irqrestore(&port->lock, flags);
		return;
	}
	took = tty_insert_flip_string(&port->state->port, sf->data, sf->size);
	port->icount.rx += took;
	if (took < sf->size) {
		port->icount.buf_overrun += sf->size - took;
		uart_rx_dropped_bytes += sf->size - took;
	}
	spin_unlock_irqrestore(&port->lock, flags);
	tty_flip_buffer_push(&port->state->port);
}

/*
 * Send the configure if one is due. The coprocessor answers it with a
 * status if it keeps the window at all; that first status is waited for
 * once, so the first write after an open is paced. The wait bounds a
 * capability question, not back pressure: a coprocessor without a status
 * costs each configure 100 ms and is then sent to unpaced.
 */
static void x8h7_uart_send_config(struct x8h7_uart *u)
{
	unsigned long flags;
	__le32 word;
	bool due;
	int ret;

	spin_lock_irqsave(&u->port.lock, flags);
	due = u->cfg_due;
	u->cfg_due = false;
	word = cpu_to_le32(u->cfg_word);
	spin_unlock_irqrestore(&u->port.lock, flags);
	if (!due)
		return;

	ret = x8h7_send(X8H7_PERIPH_UART, X8H7_UART_OP_CONFIG, sizeof(word),
			&word);
	if (ret) {
		pr_warn_ratelimited(X8H7_UART_NAME ": configure not sent (%d)\n",
				    ret);
		return;
	}
	if (!READ_ONCE(u->win_known))
		wait_event_timeout(u->status_wait, READ_ONCE(u->win_known),
				   msecs_to_jiffies(X8H7_UART_FIRST_STATUS_MS));
}

/*
 * Copy the next chunk out of the transmit buffer WITHOUT consuming it, so a
 * refused send leaves the characters queued. Bounded by the window and by
 * x8h7_room(): a subframe larger than the exchange in force is refused
 * whole. Returns the length, 0 when there is nothing to send now.
 */
static unsigned int x8h7_uart_take(struct x8h7_uart *u, unsigned int room,
				   unsigned int *gen)
{
	struct uart_port *port = &u->port;
	struct circ_buf *xmit = &port->state->xmit;
	unsigned long flags;
	unsigned int n = 0, first;

	spin_lock_irqsave(&port->lock, flags);
	if (!xmit->buf || uart_circ_empty(xmit) || uart_tx_stopped(port))
		goto out;
	n = min_t(unsigned int, uart_circ_chars_pending(xmit), room);
	n = x8h7_uart_claim(u, n);
	if (!n)
		goto out;
	first = min_t(unsigned int, n, UART_XMIT_SIZE - xmit->tail);
	memcpy(u->tx_buf, xmit->buf + xmit->tail, first);
	memcpy(u->tx_buf + first, xmit->buf, n - first);
	*gen = u->tx_gen;
out:
	spin_unlock_irqrestore(&port->lock, flags);
	return n;
}

/*
 * Consume n characters, sent or dropped, unless the buffer was flushed
 * meanwhile. Writers are woken here as room frees: this is the only place
 * the buffer drains.
 */
static void x8h7_uart_consume(struct x8h7_uart *u, unsigned int n,
			      unsigned int gen, bool sent)
{
	struct uart_port *port = &u->port;
	struct circ_buf *xmit = &port->state->xmit;
	unsigned long flags;

	spin_lock_irqsave(&port->lock, flags);
	if (xmit->buf && gen == u->tx_gen) {
		xmit->tail = (xmit->tail + n) & (UART_XMIT_SIZE - 1);
		if (sent)
			port->icount.tx += n;
		if (uart_circ_chars_pending(xmit) < WAKEUP_CHARS)
			uart_write_wakeup(port);
	}
	spin_unlock_irqrestore(&port->lock, flags);
}

/*
 * A start or stop character the core asked for (software flow control
 * with IXOFF) goes ahead of the buffer, inside the window like any byte.
 */
static void x8h7_uart_send_xchar(struct x8h7_uart *u)
{
	struct uart_port *port = &u->port;
	unsigned long flags;
	u8 ch;

	spin_lock_irqsave(&port->lock, flags);
	ch = port->x_char;
	spin_unlock_irqrestore(&port->lock, flags);
	if (!ch || !x8h7_uart_claim(u, 1))
		return;
	if (x8h7_send(X8H7_PERIPH_UART, X8H7_UART_OP_DATA, 1, &ch)) {
		x8h7_uart_unclaim(u, 1);
		return;
	}
	spin_lock_irqsave(&port->lock, flags);
	if (port->x_char == ch)
		port->x_char = 0;
	port->icount.tx++;
	spin_unlock_irqrestore(&port->lock, flags);
}

/*
 * The only sender. A work item never runs concurrently with itself, so the
 * configure always precedes data queued after it, and chunks keep order.
 * A closed window ends the pass with the characters still queued; the next
 * status queues this again, so nothing here waits or times out on it.
 */
static void x8h7_uart_tx_work(struct work_struct *work)
{
	struct x8h7_uart *u = container_of(work, struct x8h7_uart, tx_work);
	unsigned int tries = 0, room, n, gen = 0;
	int ret;

	x8h7_uart_send_config(u);
	x8h7_uart_send_xchar(u);

	for (;;) {
		room = x8h7_room();
		n = x8h7_uart_take(u, room, &gen);
		if (!n)
			return;
		ret = x8h7_send(X8H7_PERIPH_UART, X8H7_UART_OP_DATA, n,
				u->tx_buf);
		if (!ret) {
			tries = 0;
			x8h7_uart_consume(u, n, gen, true);
			continue;
		}
		x8h7_uart_unclaim(u, n);
		/* Refused at an unchanged length: other modules' queued
		 * subframes are taking the room, so send them first. A
		 * changed length is handled by the next take. */
		if (ret == -ENOMEM && x8h7_room() == room)
			x8h7_flush();
		if (++tries < X8H7_UART_SEND_TRIES)
			continue;
		pr_warn_ratelimited(X8H7_UART_NAME ": the link refused %u characters %d times (%d); dropped\n",
				    n, X8H7_UART_SEND_TRIES, ret);
		uart_tx_dropped_bytes += n;
		x8h7_uart_consume(u, n, gen, false);
		tries = 0;
	}
}

/* Called with the port lock held: sending sleeps, so it is deferred. */
static void x8h7_uart_start_tx(struct uart_port *port)
{
	struct x8h7_uart *u = to_x8h7_uart(port);

	queue_work(u->wq, &u->tx_work);
}

/* The work checks uart_tx_stopped() before each chunk. */
static void x8h7_uart_stop_tx(struct uart_port *port)
{
}

static void x8h7_uart_stop_rx(struct uart_port *port)
{
	to_x8h7_uart(port)->rx_on = false;
}

/* Called with the port lock held, after the core has emptied the buffer. */
static void x8h7_uart_flush_buffer(struct uart_port *port)
{
	to_x8h7_uart(port)->tx_gen++;
}

/*
 * The core asks only once the transmit buffer is empty, and characters
 * leave it only after the link took them. With the window kept, empty also
 * needs the coprocessor to have taken every byte sent and reported its ring
 * empty, so a drain waits for the line and not only for the link.
 */
static unsigned int x8h7_uart_tx_empty(struct uart_port *port)
{
	struct x8h7_uart *u = to_x8h7_uart(port);
	unsigned long flags;
	bool drained = true;

	spin_lock_irqsave(&u->win_lock, flags);
	if (u->win_known)
		drained = u->win_empty && u->win_taken == u->win_sent;
	spin_unlock_irqrestore(&u->win_lock, flags);
	return drained ? TIOCSER_TEMT : 0;
}

/* The coprocessor reports no modem lines; the old module said these two. */
static unsigned int x8h7_uart_get_mctrl(struct uart_port *port)
{
	return TIOCM_DSR | TIOCM_CAR;
}

/* Request to send is driven by the coprocessor's peripheral when asked. */
static void x8h7_uart_set_mctrl(struct uart_port *port, unsigned int mctrl)
{
}

static int x8h7_uart_startup(struct uart_port *port)
{
	struct x8h7_uart *u = to_x8h7_uart(port);
	unsigned long flags;

	spin_lock_irqsave(&port->lock, flags);
	u->rx_on = true;
	spin_unlock_irqrestore(&port->lock, flags);
	return 0;
}

/* Not under the port lock. Characters still queued are discarded with the
 * buffer; the core has already waited out closing_wait for them. */
static void x8h7_uart_shutdown(struct uart_port *port)
{
	struct x8h7_uart *u = to_x8h7_uart(port);
	unsigned long flags;

	spin_lock_irqsave(&port->lock, flags);
	u->rx_on = false;
	spin_unlock_irqrestore(&port->lock, flags);
	cancel_work_sync(&u->tx_work);
}

/*
 * Build the configure word. What the coprocessor cannot do is written back
 * to termios: 7 or 8 data bits (anything else becomes 8), no mark or space
 * parity. Hardware flow control is done by the coprocessor's peripheral,
 * so UPSTAT_AUTOCTS keeps the core from stopping transmit on a clear to
 * send line this side cannot see.
 */
static void x8h7_uart_set_termios(struct uart_port *port,
				  struct ktermios *termios,
				  const struct ktermios *old)
{
	struct x8h7_uart *u = to_x8h7_uart(port);
	unsigned long flags;
	unsigned int baud, bits, parity;
	u32 word;

	bits = (termios->c_cflag & CSIZE) == CS7 ? 7 : 8;
	termios->c_cflag &= ~(CSIZE | CMSPAR);
	termios->c_cflag |= bits == 7 ? CS7 : CS8;

	if (!(termios->c_cflag & PARENB))
		parity = X8H7_UART_PARITY_NONE;
	else if (termios->c_cflag & PARODD)
		parity = X8H7_UART_PARITY_ODD;
	else
		parity = X8H7_UART_PARITY_EVEN;

	baud = uart_get_baud_rate(port, termios, old, 0, X8H7_UART_BAUD_MAX);

	word = bits |
	       ((termios->c_cflag & CSTOPB ? 2u : 1u) << X8H7_UART_CFG_STOP_SHIFT) |
	       (parity << X8H7_UART_CFG_PARITY_SHIFT) |
	       (termios->c_cflag & CRTSCTS ? X8H7_UART_CFG_FLOW : 0) |
	       (baud << X8H7_UART_CFG_BAUD_SHIFT);

	spin_lock_irqsave(&port->lock, flags);
	uart_update_timeout(port, termios->c_cflag, baud);
	if (termios->c_cflag & CRTSCTS)
		port->status |= UPSTAT_AUTOCTS;
	else
		port->status &= ~UPSTAT_AUTOCTS;
	u->cfg_word = word;
	u->cfg_due = true;
	queue_work(u->wq, &u->tx_work);
	spin_unlock_irqrestore(&port->lock, flags);
}

static const char *x8h7_uart_type(struct uart_port *port)
{
	return port->type == X8H7_UART_PORT_TYPE ? "X8H7_UART" : NULL;
}

/* Nothing to claim: the port is a peripheral number on the link. */
static int x8h7_uart_request_port(struct uart_port *port)
{
	return 0;
}

static void x8h7_uart_release_port(struct uart_port *port)
{
}

static void x8h7_uart_config_port(struct uart_port *port, int flags)
{
	if (flags & UART_CONFIG_TYPE)
		port->type = X8H7_UART_PORT_TYPE;
}

static int x8h7_uart_verify_port(struct uart_port *port,
				 struct serial_struct *ser)
{
	if (ser->type != PORT_UNKNOWN && ser->type != X8H7_UART_PORT_TYPE)
		return -EINVAL;
	return 0;
}

static const struct uart_ops x8h7_uart_ops = {
	.tx_empty     = x8h7_uart_tx_empty,
	.set_mctrl    = x8h7_uart_set_mctrl,
	.get_mctrl    = x8h7_uart_get_mctrl,
	.stop_tx      = x8h7_uart_stop_tx,
	.start_tx     = x8h7_uart_start_tx,
	.stop_rx      = x8h7_uart_stop_rx,
	.flush_buffer = x8h7_uart_flush_buffer,
	.startup      = x8h7_uart_startup,
	.shutdown     = x8h7_uart_shutdown,
	.set_termios  = x8h7_uart_set_termios,
	.type         = x8h7_uart_type,
	.request_port = x8h7_uart_request_port,
	.release_port = x8h7_uart_release_port,
	.config_port  = x8h7_uart_config_port,
	.verify_port  = x8h7_uart_verify_port,
};

static struct uart_driver x8h7_uart_driver = {
	.owner       = THIS_MODULE,
	.driver_name = X8H7_UART_TTY,
	.dev_name    = X8H7_UART_TTY,
	.major       = X8H7_UART_MAJOR,
	.minor       = X8H7_UART_MINOR,
	.nr          = 1,
};

/* The receiver is attached last, once the port it delivers to exists. */
static int x8h7_uart_probe(struct platform_device *pdev)
{
	struct x8h7_uart *u;
	struct uart_port *port;
	int ret;

	u = devm_kzalloc(&pdev->dev, sizeof(*u), GFP_KERNEL);
	if (!u)
		return -ENOMEM;
	spin_lock_init(&u->win_lock);
	init_waitqueue_head(&u->status_wait);
	INIT_WORK(&u->tx_work, x8h7_uart_tx_work);
	u->wq = alloc_ordered_workqueue(X8H7_UART_NAME, 0);
	if (!u->wq)
		return -ENOMEM;

	port = &u->port;
	port->dev = &pdev->dev;
	port->ops = &x8h7_uart_ops;
	port->line = 0;
	port->type = X8H7_UART_PORT_TYPE;
	port->iotype = UPIO_PORT;
	port->fifosize = 32;
	port->uartclk = X8H7_UART_CLOCK_HZ;
	spin_lock_init(&port->lock);

	ret = uart_add_one_port(&x8h7_uart_driver, port);
	if (ret)
		goto err_wq;
	platform_set_drvdata(pdev, u);
	ret = x8h7_attach(X8H7_PERIPH_UART, x8h7_uart_rx, u);
	if (ret)
		goto err_port;
	return 0;

err_port:
	uart_remove_one_port(&x8h7_uart_driver, port);
err_wq:
	destroy_workqueue(u->wq);
	return ret;
}

/* Probe in reverse: nothing arrives, then the port and its users go, then
 * the queue, which runs anything still queued on it. */
static int x8h7_uart_remove(struct platform_device *pdev)
{
	struct x8h7_uart *u = platform_get_drvdata(pdev);

	x8h7_attach(X8H7_PERIPH_UART, NULL, NULL);
	uart_remove_one_port(&x8h7_uart_driver, &u->port);
	cancel_work_sync(&u->tx_work);
	destroy_workqueue(u->wq);
	return 0;
}

static const struct of_device_id x8h7_uart_of_match[] = {
	{ .compatible = "portenta,x8h7_uart" },
	{ }
};
MODULE_DEVICE_TABLE(of, x8h7_uart_of_match);

static struct platform_driver x8h7_uart_platform = {
	.driver = {
		.name           = X8H7_UART_NAME,
		.of_match_table = x8h7_uart_of_match,
	},
	.probe  = x8h7_uart_probe,
	.remove = x8h7_uart_remove,
};

static int __init x8h7_uart_init(void)
{
	int ret;

	ret = uart_register_driver(&x8h7_uart_driver);
	if (ret)
		return ret;
	ret = platform_driver_register(&x8h7_uart_platform);
	if (ret)
		uart_unregister_driver(&x8h7_uart_driver);
	return ret;
}
module_init(x8h7_uart_init);

static void __exit x8h7_uart_exit(void)
{
	platform_driver_unregister(&x8h7_uart_platform);
	uart_unregister_driver(&x8h7_uart_driver);
}
module_exit(x8h7_uart_exit);

MODULE_DESCRIPTION("Portenta X8 serial port on the STM32H747");
MODULE_LICENSE("Dual MIT/GPL");
MODULE_VERSION(X8H7_HOST_VERSION);
MODULE_ALIAS_CHARDEV_MAJOR(X8H7_UART_MAJOR);
