// SPDX-License-Identifier: MIT
/*
 * x8h7_drv - the application processor's end of the inter-chip link.
 *
 * Every exchange is one full-duplex SPI transfer of `exchange_bytes`: a
 * four-byte header (length, length XOR 0x5555), subframes, padding, and a
 * 32-bit check word in the last word of the transfer. This module clocks the
 * exchanges, checks what comes back, and hands each received subframe to the
 * receiver attached for its peripheral number.
 *
 * Written for this project from the wire format in shared/x8h7.h and the
 * coprocessor's own half in m7/src; see docs/PROVENANCE.md.
 * See docs/notes/kernel/x8h7_host.md, "The link module".
 */
#include <linux/module.h>
#include <linux/spi/spi.h>
#include <linux/of.h>
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/gpio/consumer.h>
#include <linux/mutex.h>
#include <linux/wait.h>
#include <linux/workqueue.h>
#include <linux/random.h>
#include <linux/delay.h>
#include <linux/slab.h>
#include <linux/ktime.h>
#include <linux/pm.h>
#include <asm/unaligned.h>

#include "x8h7_core.h"

/* The wire. Names kept as tools/linkpair.py reads them. */
#define X8H7_BUF_SIZE           65536u
#define X8H7_HDR_BYTES          4u
#define X8H7_SUBHDR_BYTES       4u
#define X8H7_CRC_BYTES          4u
#define X8H7_BURST_BYTES        (32u * 4u)
#define X8H7_REGION_BYTES(exch) \
	((unsigned int)(exch) - X8H7_HDR_BYTES - X8H7_CRC_BYTES)
#define X8H7_HDR_XOR            0x5555u

/* The fallback state, which is also the boot state. It must equal the
 * coprocessor's X8H7_FALLBACK_BYTES and X8H7_FALLBACK_HZ. */
#define X8H7_EXCHANGE_FALLBACK  256u
#define X8H7_FALLBACK_HZ        12500000u

/* Consecutive exchanges carrying nothing valid before the length in force is
 * abandoned. Above the few a commanded change costs while the ends switch. */
#define X8H7_IDLE_LIMIT         8u

/* CRC-32/MPEG-2: the coprocessor's peripheral computes the same in hardware. */
#define X8H7_CRC_POLY           0x04C11DB7u
#define X8H7_CRC_INIT           0xFFFFFFFFu
#define X8H7_CRC_CHECK          0x0376E6E7u

/* The transport's own channel: text keys and values. */
#define X8H7_OP_STATUS          0x20
#define X8H7_OP_STATUS_GET      0x21
/* The frame stamp: boot epoch's low byte, then a frame number. */
#define X8H7_OP_SEQ             0x22
/* The reply tag: one byte naming the subframe after it. */
#define X8H7_OP_TAG             0x23
#define X8H7_TAG_BYTES          1
#define X8H7_SEQ_BYTES          2u
#define X8H7_PROTO_MAX          256u

#define X8H7_FLOW_POLL_US       5u
#define X8H7_FLOW_RECHECK_MS    100u

struct x8h7_link {
	struct spi_device    *spi;
	struct mutex          lock;      /* the bus, both buffers, rx_sf */
	u32                   dt_hz;
	u8                   *tx;
	u8                   *rx;
	unsigned int          tx_used;   /* subframe bytes queued after the header */
	struct x8h7_subframe *rx_sf;
	struct gpio_desc     *flow;
	int                   flow_irq;
	wait_queue_head_t     flow_wq;
	unsigned int          irq_dt_type;
	bool                  wake_armed;
};

static struct x8h7_link *x8h7_link;

static struct {
	x8h7_rx_fn fn;
	void      *ctx;
} x8h7_rx[X8H7_PERIPH_COUNT];

static void (*x8h7_tap_fn)(void *ctx, const u8 *frame, u16 len);
static void *x8h7_tap_ctx;

/* ------------------------------------------------------------ parameters */

static bool crc_enable;
module_param(crc_enable, bool, 0444);

/*
 * A TEST SWITCH: clock the stock driver's format instead of this driver's -
 * 256 bytes in 8-bit words, with no check field - so the coprocessor's
 * format S and its hunt can be exercised without a stock image on the board.
 * Not for use: nothing above the fallback length is reachable while it is
 * set. See docs/STOCK_STARTUP.md.
 */
static bool stock_format;
module_param(stock_format, bool, 0644);
MODULE_PARM_DESC(stock_format,
	"test only: clock the stock driver's wire format (256 bytes, 8-bit words, no check field)");
MODULE_PARM_DESC(crc_enable,
	"check every exchange with the 32-bit word in its last word; load time "
	"only, and must match the coprocessor firmware");

static bool pkt_debug;
module_param(pkt_debug, bool, 0644);
MODULE_PARM_DESC(pkt_debug, "log every exchange's subframes; slow");

static unsigned int link_hz;
module_param(link_hz, uint, 0644);
MODULE_PARM_DESC(link_hz,
	"link clock in Hz, overriding spi-max-frequency; takes effect on the "
	"next transfer; 0 uses the device tree");

static unsigned long x8h7_idle_run;
static unsigned int exchange_bytes = X8H7_EXCHANGE_FALLBACK;

static int x8h7_set_exchange(const char *val, const struct kernel_param *kp)
{
	unsigned int n;
	int ret = kstrtouint(val, 0, &n);

	if (ret)
		return ret;
	if (n < X8H7_EXCHANGE_FALLBACK || n > X8H7_BUF_SIZE ||
	    n % X8H7_BURST_BYTES) {
		pr_warn("x8h7: refusing exchange_bytes %u: must be a multiple of %u from %u to %u\n",
			n, X8H7_BURST_BYTES, X8H7_EXCHANGE_FALLBACK,
			X8H7_BUF_SIZE);
		return -EINVAL;
	}
	if (x8h7_link) {
		size_t cap = spi_max_transfer_size(x8h7_link->spi);

		if (cap && n > cap) {
			pr_warn("x8h7: refusing exchange_bytes %u: this controller moves at most %zu a transfer\n",
				n, cap);
			return -EINVAL;
		}
	}
	WRITE_ONCE(exchange_bytes, n);
	/* A commanded length starts its own run of failures. */
	x8h7_idle_run = 0;
	pr_info("x8h7: exchange_bytes now %u\n", n);
	return 0;
}

static const struct kernel_param_ops x8h7_exchange_ops = {
	.set = x8h7_set_exchange,
	.get = param_get_uint,
};
module_param_cb(exchange_bytes, &x8h7_exchange_ops, &exchange_bytes, 0644);
MODULE_PARM_DESC(exchange_bytes,
	"bytes per exchange, a multiple of 128 from 256 to 65536; must match "
	"the coprocessor, which is commanded separately");

static unsigned long x8h7_size_reverts;
module_param_named(size_reverts, x8h7_size_reverts, ulong, 0444);
MODULE_PARM_DESC(size_reverts,
	"times a run of invalid exchanges drove the length back to the fallback");

static unsigned long x8h7_crc_checked, x8h7_crc_errors;
module_param_named(crc_checked, x8h7_crc_checked, ulong, 0444);
module_param_named(crc_errors, x8h7_crc_errors, ulong, 0444);

static unsigned long x8h7_rx_bad_header, x8h7_rx_oversize;
static unsigned long x8h7_rx_malformed, x8h7_rx_sub_dropped, x8h7_tx_dropped;
module_param_named(rx_bad_header, x8h7_rx_bad_header, ulong, 0444);
module_param_named(rx_oversize, x8h7_rx_oversize, ulong, 0444);
module_param_named(rx_malformed, x8h7_rx_malformed, ulong, 0444);
module_param_named(rx_sub_dropped, x8h7_rx_sub_dropped, ulong, 0444);

/* The reply tag: whether the coprocessor said it echoes one, tags sent and
 * received, and replies refused for carrying another call's tag. */
static bool x8h7_reply_tags;
static int x8h7_rx_cur_tag = -1;   /* the tag of the subframe being delivered */
static unsigned long x8h7_tags_sent, x8h7_rx_tags, x8h7_rx_stale_replies;
module_param_named(reply_tags, x8h7_reply_tags, bool, 0444);
module_param_named(tags_sent, x8h7_tags_sent, ulong, 0444);
module_param_named(rx_tags, x8h7_rx_tags, ulong, 0444);
module_param_named(rx_stale_replies, x8h7_rx_stale_replies, ulong, 0444);
/* Whether the coprocessor answers a tagged clock write with its status. */
static bool x8h7_rtc_ack;
module_param_named(rtc_ack, x8h7_rtc_ack, bool, 0444);
module_param_named(tx_dropped, x8h7_tx_dropped, ulong, 0444);

/* Frame stamps: frames that carried one, repeats dropped, numbers skipped. */
static unsigned long x8h7_rx_stamped, x8h7_rx_repeats, x8h7_rx_seq_gaps;
module_param_named(rx_stamped, x8h7_rx_stamped, ulong, 0444);
module_param_named(rx_repeats, x8h7_rx_repeats, ulong, 0444);
MODULE_PARM_DESC(rx_repeats,
	"received frames dropped for repeating the last frame's stamp");
module_param_named(rx_seq_gaps, x8h7_rx_seq_gaps, ulong, 0444);
MODULE_PARM_DESC(rx_seq_gaps,
	"frame numbers skipped between stamped frames: coprocessor frames lost");
static bool x8h7_seq_seen;
static u8 x8h7_seq_epoch, x8h7_seq_last;

/* Back pressure: pauses, and which path ended each one. */
static unsigned long x8h7_flow_pause, x8h7_flow_wakes, x8h7_flow_recheck;
static int x8h7_flow_irq_nr = -1;
module_param_named(flow_pause, x8h7_flow_pause, ulong, 0444);
module_param_named(flow_wakes, x8h7_flow_wakes, ulong, 0444);
module_param_named(flow_recheck, x8h7_flow_recheck, ulong, 0444);
module_param_named(flow_irq, x8h7_flow_irq_nr, int, 0444);

/*
 * Timing, nanoseconds summed with a count beside each; read before and after
 * a run and divide. See docs/notes/kernel/x8h7_host.md, "The timing counters".
 */
static unsigned long x8h7_trx_n, x8h7_trx_sum, x8h7_trx_max;
static unsigned long x8h7_trx_min = ~0UL;
static unsigned long x8h7_turn_n, x8h7_turn_sum, x8h7_turn_max;
static unsigned long x8h7_wake_n, x8h7_wake_sum, x8h7_wake_max;
static unsigned long x8h7_pre_n, x8h7_pre_sum, x8h7_pre_max;
static unsigned long x8h7_held_n, x8h7_held_sum, x8h7_held_max;
static unsigned long x8h7_hard_n;
static unsigned long x8h7_txcrc_n, x8h7_txcrc_sum;
static unsigned long x8h7_flow_n, x8h7_flow_sum;
static unsigned long x8h7_rxcrc_n, x8h7_rxcrc_sum;
static unsigned long x8h7_parse_n, x8h7_parse_sum;
static unsigned long x8h7_wipe_n, x8h7_wipe_sum;
module_param_named(t_trx_n, x8h7_trx_n, ulong, 0444);
module_param_named(t_trx_sum, x8h7_trx_sum, ulong, 0444);
module_param_named(t_trx_min, x8h7_trx_min, ulong, 0444);
module_param_named(t_trx_max, x8h7_trx_max, ulong, 0444);
module_param_named(t_turn_n, x8h7_turn_n, ulong, 0444);
module_param_named(t_turn_sum, x8h7_turn_sum, ulong, 0444);
module_param_named(t_turn_max, x8h7_turn_max, ulong, 0444);
module_param_named(t_wake_n, x8h7_wake_n, ulong, 0444);
module_param_named(t_wake_sum, x8h7_wake_sum, ulong, 0444);
module_param_named(t_wake_max, x8h7_wake_max, ulong, 0444);
module_param_named(t_pre_n, x8h7_pre_n, ulong, 0444);
module_param_named(t_pre_sum, x8h7_pre_sum, ulong, 0444);
module_param_named(t_pre_max, x8h7_pre_max, ulong, 0444);
module_param_named(t_held_n, x8h7_held_n, ulong, 0444);
module_param_named(t_held_sum, x8h7_held_sum, ulong, 0444);
module_param_named(t_held_max, x8h7_held_max, ulong, 0444);
module_param_named(t_hard_n, x8h7_hard_n, ulong, 0444);
module_param_named(t_txcrc_n, x8h7_txcrc_n, ulong, 0444);
module_param_named(t_txcrc_sum, x8h7_txcrc_sum, ulong, 0444);
module_param_named(t_flow_n, x8h7_flow_n, ulong, 0444);
module_param_named(t_flow_sum, x8h7_flow_sum, ulong, 0444);
module_param_named(t_rxcrc_n, x8h7_rxcrc_n, ulong, 0444);
module_param_named(t_rxcrc_sum, x8h7_rxcrc_sum, ulong, 0444);
module_param_named(t_parse_n, x8h7_parse_n, ulong, 0444);
module_param_named(t_parse_sum, x8h7_parse_sum, ulong, 0444);
module_param_named(t_wipe_n, x8h7_wipe_n, ulong, 0444);
module_param_named(t_wipe_sum, x8h7_wipe_sum, ulong, 0444);

static ktime_t x8h7_t_trx_end, x8h7_t_hard, x8h7_t_thread, x8h7_t_unmask;

static void x8h7_acc(unsigned long *n, unsigned long *sum, unsigned long *max,
		     s64 ns)
{
	if (ns <= 0)
		return;
	(*n)++;
	*sum += (unsigned long)ns;
	if (max && (unsigned long)ns > *max)
		*max = (unsigned long)ns;
}

static void x8h7_since(unsigned long *n, unsigned long *sum, ktime_t t0)
{
	x8h7_acc(n, sum, NULL, ktime_to_ns(ktime_sub(ktime_get(), t0)));
}

/* ---------------------------------------------------------- check field */

static u32 x8h7_crc_tab[8][256];

static u32 x8h7_crc_shift(u32 reg, unsigned int bits)
{
	while (bits--)
		reg = (reg & 0x80000000u) ? (reg << 1) ^ X8H7_CRC_POLY : reg << 1;
	return reg;
}

/* Table k: what byte n contributes with k more bytes after it. */
static void x8h7_crc_init(void)
{
	unsigned int k, n;

	for (n = 0; n < 256; n++)
		x8h7_crc_tab[0][n] = x8h7_crc_shift((u32)n << 24, 8);
	for (k = 1; k < 8; k++)
		for (n = 0; n < 256; n++) {
			u32 v = x8h7_crc_tab[k - 1][n];

			x8h7_crc_tab[k][n] = (v << 8) ^ x8h7_crc_tab[0][v >> 24];
		}
}

/* Plain bytes in order, most significant bit first. */
static u32 x8h7_crc_bytes(const u8 *p, unsigned int len)
{
	u32 crc = X8H7_CRC_INIT;

	while (len--)
		crc = (crc << 8) ^ x8h7_crc_tab[0][(crc >> 24) ^ *p++];
	return crc;
}

/*
 * The exchange's check: each 32-bit word most significant byte first, which
 * is the order the coprocessor's shift register sees. A word read
 * little-endian already has that byte on top, so the words are fed whole.
 */
static u32 x8h7_crc_words(const u8 *p, unsigned int words)
{
	const u32 (*t)[256] = x8h7_crc_tab;
	u32 crc = X8H7_CRC_INIT;

	for (; words >= 2; words -= 2, p += 8) {
		u32 a = crc ^ get_unaligned_le32(p);
		u32 b = get_unaligned_le32(p + 4);

		crc = t[7][a >> 24] ^ t[6][(a >> 16) & 0xff] ^
		      t[5][(a >> 8) & 0xff] ^ t[4][a & 0xff] ^
		      t[3][b >> 24] ^ t[2][(b >> 16) & 0xff] ^
		      t[1][(b >> 8) & 0xff] ^ t[0][b & 0xff];
	}
	if (words) {
		u32 a = crc ^ get_unaligned_le32(p);

		crc = t[3][a >> 24] ^ t[2][(a >> 16) & 0xff] ^
		      t[1][(a >> 8) & 0xff] ^ t[0][a & 0xff];
	}
	return crc;
}

/* Refuse to attach on a wrong table: one bad entry would pass every
 * exchange whose bytes avoid it. */
static int x8h7_crc_selftest(struct device *dev)
{
	static const u8 vec[] = "123456789";
	static u8 buf[256], swapped[256];
	unsigned int k, n;

	x8h7_crc_init();
	for (k = 0; k < 8; k++)
		for (n = 0; n < 256; n++)
			if (x8h7_crc_tab[k][n] !=
			    x8h7_crc_shift((u32)n << 24, 8 * (k + 1)))
				goto bad;
	if (x8h7_crc_bytes(vec, 9) != X8H7_CRC_CHECK)
		goto bad;
	for (n = 0; n < sizeof(buf); n++)
		buf[n] = (u8)n;
	for (n = 0; n < sizeof(buf); n++)
		swapped[n] = buf[(n & ~3u) | (3u - (n & 3u))];
	for (n = 1; n <= sizeof(buf) / 4; n++)
		if (x8h7_crc_words(buf, n) != x8h7_crc_bytes(swapped, 4 * n))
			goto bad;
	/* The word order must actually change the result. */
	if (x8h7_crc_words(buf, 64) == x8h7_crc_bytes(buf, 256))
		goto bad;
	return 0;
bad:
	dev_err(dev, "x8h7: check field selftest failed; refusing to attach\n");
	return -EINVAL;
}

/* ------------------------------------------------------ fallback and run */

static void x8h7_note_valid(void)
{
	x8h7_idle_run = 0;
}

static void x8h7_note_invalid(void)
{
	if (++x8h7_idle_run < X8H7_IDLE_LIMIT)
		return;
	x8h7_idle_run = 0;
	/* At the fallback already: the length is not the problem. */
	if (READ_ONCE(exchange_bytes) == X8H7_EXCHANGE_FALLBACK)
		return;
	pr_warn("x8h7: %u exchanges carried nothing valid at %u bytes, falling back to %u (%lu so far)\n",
		X8H7_IDLE_LIMIT, exchange_bytes, X8H7_EXCHANGE_FALLBACK,
		x8h7_size_reverts + 1);
	WRITE_ONCE(exchange_bytes, X8H7_EXCHANGE_FALLBACK);
	/* The fallback is one state: the clock returns with the length. */
	if (READ_ONCE(link_hz) != X8H7_FALLBACK_HZ) {
		pr_warn("x8h7: and the clock from %u to %u\n", link_hz,
			X8H7_FALLBACK_HZ);
		WRITE_ONCE(link_hz, X8H7_FALLBACK_HZ);
	}
	x8h7_size_reverts++;
}

/* ---------------------------------------------------------------- dump */

static void x8h7_dump(const char *what, const u8 *buf)
{
	unsigned int size = get_unaligned_le16(buf);
	unsigned int off = 0;

	pr_info("x8h7 %s: header size %u check %04x\n", what, size,
		get_unaligned_le16(buf + 2));
	if (size > X8H7_REGION_BYTES(READ_ONCE(exchange_bytes)))
		return;
	buf += X8H7_HDR_BYTES;
	while (off + X8H7_SUBHDR_BYTES <= size) {
		unsigned int len = get_unaligned_le16(buf + off + 2);

		if (!buf[off] || !len || off + X8H7_SUBHDR_BYTES + len > size)
			break;
		pr_info("x8h7 %s: peripheral %02x opcode %02x size %u\n", what,
			buf[off], buf[off + 1], len);
		print_hex_dump(KERN_INFO, "x8h7   ", DUMP_PREFIX_OFFSET, 16, 1,
			       buf + off + X8H7_SUBHDR_BYTES, min(len, 64u),
			       false);
		off += X8H7_SUBHDR_BYTES + len;
	}
}

/* ------------------------------------------------------------ the queue */

static int x8h7_enqueue(struct x8h7_link *l, u8 periph, u8 op, u16 len,
			const void *data)
{
	unsigned int region = X8H7_REGION_BYTES(READ_ONCE(exchange_bytes));
	u8 *p;

	/* Strictly below the region: x8h7_room() is derived from this test. */
	if (l->tx_used + X8H7_SUBHDR_BYTES + len >= region)
		return -ENOMEM;
	p = l->tx + X8H7_HDR_BYTES + l->tx_used;
	p[0] = periph;
	p[1] = op;
	put_unaligned_le16(len, p + 2);
	if (len) {
		if (data)
			memcpy(p + X8H7_SUBHDR_BYTES, data, len);
		else
			memset(p + X8H7_SUBHDR_BYTES, 0, len);
	}
	l->tx_used += X8H7_SUBHDR_BYTES + len;
	return 0;
}

/* --------------------------------------------------------- back pressure */

static irqreturn_t x8h7_flow_isr(int irq, void *dev_id)
{
	struct x8h7_link *l = dev_id;

	x8h7_flow_wakes++;
	wake_up(&l->flow_wq);
	return IRQ_HANDLED;
}

/*
 * Wait while the coprocessor holds its flow line asserted, with no bound: a
 * transfer into a coprocessor that is not ready overwrites an exchange it has
 * not collected. A coprocessor reset releases the line.
 * See docs/notes/kernel/x8h7_host.md, "Back pressure has no deadline".
 */
static void x8h7_flow_wait(struct x8h7_link *l)
{
	unsigned long before;

	if (!l->flow)
		return;
	before = READ_ONCE(x8h7_flow_wakes);
	if (!gpiod_get_value(l->flow))
		return;
	x8h7_flow_pause++;
	if (l->flow_irq < 0) {
		while (gpiod_get_value(l->flow))
			usleep_range(X8H7_FLOW_POLL_US, 2 * X8H7_FLOW_POLL_US);
		return;
	}
	/* The level is re-read after each wake; the timeout is a re-check,
	 * not a limit on the pause. */
	while (gpiod_get_value(l->flow))
		wait_event_timeout(l->flow_wq, !gpiod_get_value(l->flow),
				   msecs_to_jiffies(X8H7_FLOW_RECHECK_MS));
	if (READ_ONCE(x8h7_flow_wakes) == before)
		x8h7_flow_recheck++;
}

/* ------------------------------------------------------------ the exchange */

static int x8h7_transfer(struct x8h7_link *l, unsigned int len, bool bytes)
{
	struct spi_transfer t = {
		.tx_buf = l->tx,
		.rx_buf = l->rx,
		.len    = len,
	};
	unsigned int hz = READ_ONCE(link_hz);
	ktime_t t0, t1;
	s64 d;
	int ret;

	/* Words, so the controller's bursts are counted in 32-bit words. The
	 * literal is what tools/linkpair.py pairs with the coprocessor. */
	t.bits_per_word = 32;
	/* Bytes only under the stock_format test switch. */
	if (bytes)
		t.bits_per_word = 8;
	t.speed_hz = hz ? hz : l->dt_hz;

	if (x8h7_t_thread) {
		x8h7_acc(&x8h7_pre_n, &x8h7_pre_sum, &x8h7_pre_max,
			 ktime_to_ns(ktime_sub(ktime_get(), x8h7_t_thread)));
		x8h7_t_thread = 0;
	}
	t0 = ktime_get();
	ret = spi_sync_transfer(l->spi, &t, 1);
	t1 = ktime_get();
	d = ktime_to_ns(ktime_sub(t1, t0));
	x8h7_acc(&x8h7_trx_n, &x8h7_trx_sum, &x8h7_trx_max, d);
	if (d > 0 && (unsigned long)d < x8h7_trx_min)
		x8h7_trx_min = (unsigned long)d;
	x8h7_t_trx_end = t1;
	return ret;
}

/* Clear both buffers over every byte that can be clocked next. */
static void x8h7_wipe(struct x8h7_link *l, unsigned int exch)
{
	unsigned int next = READ_ONCE(exchange_bytes);
	unsigned int n = max(exch, next);

	memset(l->tx, 0, n);
	memset(l->rx, 0, n);
	l->tx_used = 0;
}

static void x8h7_walk(struct x8h7_link *l, const u8 *p, unsigned int size)
{
	unsigned int off = 0;
	int tag = -1;

	while (off + X8H7_SUBHDR_BYTES <= size) {
		u8 periph = p[off];
		u8 op = p[off + 1];
		unsigned int len = get_unaligned_le16(p + off + 2);
		struct x8h7_subframe *sf = l->rx_sf;
		int this_tag = tag;

		/* A zero peripheral or length ends the superframe. */
		if (!periph || !len)
			return;
		if (off + X8H7_SUBHDR_BYTES + len > size) {
			x8h7_rx_malformed++;
			pr_warn_ratelimited("x8h7: subframe of %u bytes runs past a %u-byte superframe\n",
					    len, size);
			return;
		}
		/* A reply tag names the next subframe only; one of the wrong
		 * size names nothing. See docs/PROTOCOL.md, "The reply tag". */
		tag = -1;
		if (periph == X8H7_PERIPH_PROTOCOL && op == X8H7_OP_TAG) {
			if (len == X8H7_TAG_BYTES)
				tag = p[off + X8H7_SUBHDR_BYTES];
			x8h7_rx_tags++;
			off += X8H7_SUBHDR_BYTES + len;
			continue;
		}
		/* Too long for a receiver: dropped whole, never handed over cut
		 * short as if complete. The walk continues past it. */
		if (len > X8H7_SUBFRAME_MAX) {
			x8h7_rx_sub_dropped++;
			pr_warn_ratelimited("x8h7: peripheral %u sent a %u-byte subframe, over %u, dropped (%lu so far)\n",
					    periph, len, X8H7_SUBFRAME_MAX,
					    x8h7_rx_sub_dropped);
		} else if (periph < X8H7_PERIPH_COUNT && x8h7_rx[periph].fn) {
			sf->peripheral = periph;
			sf->opcode = op;
			sf->size = len;
			memcpy(sf->data, p + off + X8H7_SUBHDR_BYTES, sf->size);
			/* Beside the subframe rather than in it: the
			 * structure is also the identity device's user ABI.
			 * Receivers run here, under the link lock. */
			x8h7_rx_cur_tag = this_tag;
			x8h7_rx[periph].fn(x8h7_rx[periph].ctx, sf);
			x8h7_rx_cur_tag = -1;
		}
		off += X8H7_SUBHDR_BYTES + len;
	}
}

/*
 * True when a received payload repeats the last stamped frame accepted.
 *
 * The coprocessor re-sends a slot when it counts an exchange short, and the
 * count can read short for a frame this end already took whole: measured with
 * the coprocessor's core halted, in docs/MEASURED.md. The re-sent frame keeps
 * its stamp, so a stamp equal to the last one is that repeat. A frame with no
 * stamp (older firmware, or an empty frame) is never a repeat.
 */
static bool x8h7_repeat(const u8 *p, unsigned int size)
{
	u8 epoch, seq;

	if (size < X8H7_SUBHDR_BYTES + X8H7_SEQ_BYTES ||
	    p[0] != X8H7_PERIPH_PROTOCOL || p[1] != X8H7_OP_SEQ ||
	    get_unaligned_le16(p + 2) != X8H7_SEQ_BYTES)
		return false;
	epoch = p[X8H7_SUBHDR_BYTES];
	seq = p[X8H7_SUBHDR_BYTES + 1];
	x8h7_rx_stamped++;
	if (x8h7_seq_seen && epoch == x8h7_seq_epoch) {
		if (seq == x8h7_seq_last) {
			x8h7_rx_repeats++;
			pr_info_ratelimited("x8h7: frame %u repeated, dropped (%lu so far)\n",
					    seq, x8h7_rx_repeats);
			return true;
		}
		x8h7_rx_seq_gaps += (u8)(seq - x8h7_seq_last - 1);
	}
	/* A new epoch byte is a restarted coprocessor: its numbering starts
	 * over and nothing is compared across it. */
	x8h7_seq_seen = true;
	x8h7_seq_epoch = epoch;
	x8h7_seq_last = seq;
	return false;
}

/* The received header decides whether the exchange counts as evidence that
 * both ends agree on the length. All zeros is the absence of a frame. */
static void x8h7_take(struct x8h7_link *l, unsigned int exch)
{
	unsigned int size = get_unaligned_le16(l->rx);
	unsigned int chk = get_unaligned_le16(l->rx + 2);

	if (chk != (size ^ X8H7_HDR_XOR)) {
		x8h7_rx_bad_header++;
		pr_warn_ratelimited("x8h7: header size %u check %04x does not match, discarded (%lu so far)\n",
				    size, chk, x8h7_rx_bad_header);
		x8h7_note_invalid();
		return;
	}
	if (size > X8H7_REGION_BYTES(exch)) {
		x8h7_rx_oversize++;
		pr_warn_ratelimited("x8h7: header claims %u bytes, the exchange carries %u, discarded (%lu so far)\n",
				    size, X8H7_REGION_BYTES(exch),
				    x8h7_rx_oversize);
		x8h7_note_invalid();
		return;
	}
	x8h7_note_valid();
	if (pkt_debug)
		x8h7_dump("recv", l->rx);
	if (!size)
		return;
	if (x8h7_repeat(l->rx + X8H7_HDR_BYTES, size))
		return;
	if (x8h7_tap_fn)
		x8h7_tap_fn(x8h7_tap_ctx, l->rx, size + X8H7_HDR_BYTES);
	else
		x8h7_walk(l, l->rx + X8H7_HDR_BYTES, size);
}

/* One exchange. Called with l->lock held. */
static int x8h7_exchange(struct x8h7_link *l)
{
	/* Read once: a write to the parameter mid-exchange must not change the
	 * length the two check fields are computed over. */
	const bool stock = READ_ONCE(stock_format);
	const unsigned int exch = stock ? X8H7_EXCHANGE_FALLBACK
					: READ_ONCE(exchange_bytes);
	const unsigned int body = exch - X8H7_CRC_BYTES;
	const bool crc = crc_enable && !stock;
	bool crc_bad = false;
	ktime_t t0;
	int ret;

	/* Packed against a longer length that has since been abandoned. */
	if (l->tx_used > X8H7_REGION_BYTES(exch)) {
		x8h7_tx_dropped++;
		pr_warn_ratelimited("x8h7: %u bytes queued for an exchange that now carries %u, dropped\n",
				    l->tx_used, X8H7_REGION_BYTES(exch));
		x8h7_wipe(l, exch);
		return -EMSGSIZE;
	}

	/* An empty superframe is size 0 with check 0x5555, never all zeros. */
	put_unaligned_le16(l->tx_used, l->tx);
	put_unaligned_le16(l->tx_used ^ X8H7_HDR_XOR, l->tx + 2);

	if (crc) {
		t0 = ktime_get();
		put_unaligned_le32(x8h7_crc_words(l->tx, body / 4), l->tx + body);
		x8h7_since(&x8h7_txcrc_n, &x8h7_txcrc_sum, t0);
	}
	if (pkt_debug)
		x8h7_dump("send", l->tx);

	t0 = ktime_get();
	x8h7_flow_wait(l);
	x8h7_since(&x8h7_flow_n, &x8h7_flow_sum, t0);

	ret = x8h7_transfer(l, exch, stock);
	if (ret) {
		pr_warn_ratelimited("x8h7: transfer of %u bytes failed (%d)\n",
				    exch, ret);
		x8h7_note_invalid();
		x8h7_wipe(l, exch);
		return ret;
	}

	if (crc) {
		u32 want, got;

		t0 = ktime_get();
		want = x8h7_crc_words(l->rx, body / 4);
		got = get_unaligned_le32(l->rx + body);
		x8h7_since(&x8h7_rxcrc_n, &x8h7_rxcrc_sum, t0);
		x8h7_crc_checked++;
		if (want != got) {
			x8h7_crc_errors++;
			crc_bad = true;
			pr_warn_ratelimited("x8h7: check word %08x, computed %08x over %u bytes, discarded (%lu bad of %lu)\n",
					    got, want, body, x8h7_crc_errors,
					    x8h7_crc_checked);
			x8h7_note_invalid();
		} else {
			x8h7_note_valid();
		}
	}

	t0 = ktime_get();
	if (!crc_bad)
		x8h7_take(l, exch);
	x8h7_since(&x8h7_parse_n, &x8h7_parse_sum, t0);

	t0 = ktime_get();
	x8h7_wipe(l, exch);
	x8h7_since(&x8h7_wipe_n, &x8h7_wipe_sum, t0);
	return 0;
}

/* ------------------------------------------------------------ the exports */

int x8h7_attach(u8 peripheral, x8h7_rx_fn fn, void *ctx)
{
	struct x8h7_link *l = x8h7_link;

	if (peripheral >= X8H7_PERIPH_COUNT)
		return -EINVAL;
	/* Under the lock, so a receiver running on another core finishes
	 * before its module can go. */
	if (l)
		mutex_lock(&l->lock);
	x8h7_rx[peripheral].fn = fn;
	x8h7_rx[peripheral].ctx = ctx;
	if (l)
		mutex_unlock(&l->lock);
	return 0;
}
EXPORT_SYMBOL(x8h7_attach);

int x8h7_tap(void (*fn)(void *ctx, const u8 *frame, u16 len), void *ctx)
{
	struct x8h7_link *l = x8h7_link;

	if (l)
		mutex_lock(&l->lock);
	x8h7_tap_fn = fn;
	x8h7_tap_ctx = ctx;
	if (l)
		mutex_unlock(&l->lock);
	return 0;
}
EXPORT_SYMBOL(x8h7_tap);

int x8h7_queue(u8 peripheral, u8 opcode, u16 len, const void *data)
{
	struct x8h7_link *l = x8h7_link;
	int ret;

	if (!l)
		return -ENODEV;
	mutex_lock(&l->lock);
	ret = x8h7_enqueue(l, peripheral, opcode, len, data);
	mutex_unlock(&l->lock);
	return ret;
}
EXPORT_SYMBOL(x8h7_queue);

int x8h7_flush(void)
{
	struct x8h7_link *l = x8h7_link;
	int ret;

	if (!l)
		return -ENODEV;
	mutex_lock(&l->lock);
	ret = x8h7_exchange(l);
	mutex_unlock(&l->lock);
	return ret;
}
EXPORT_SYMBOL(x8h7_flush);

int x8h7_send(u8 peripheral, u8 opcode, u16 len, const void *data)
{
	struct x8h7_link *l = x8h7_link;
	int ret;

	if (!l)
		return -ENODEV;
	mutex_lock(&l->lock);
	ret = x8h7_enqueue(l, peripheral, opcode, len, data);
	if (!ret)
		ret = x8h7_exchange(l);
	mutex_unlock(&l->lock);
	return ret;
}
EXPORT_SYMBOL(x8h7_send);

/*
 * One request preceded by its reply tag, in one exchange. Both or neither: a
 * tag left queued without its request would name whatever subframe a later
 * sender queued next.
 */
static int x8h7_send_tagged(u8 peripheral, u8 opcode, u16 len,
			    const void *data, u8 tag)
{
	struct x8h7_link *l = x8h7_link;
	unsigned int region;
	int ret;

	if (!l)
		return -ENODEV;
	mutex_lock(&l->lock);
	region = X8H7_REGION_BYTES(READ_ONCE(exchange_bytes));
	/* The same strict test x8h7_enqueue applies, for both together. */
	if (l->tx_used + 2 * X8H7_SUBHDR_BYTES + X8H7_TAG_BYTES + len >=
	    region) {
		mutex_unlock(&l->lock);
		return -ENOMEM;
	}
	ret = x8h7_enqueue(l, X8H7_PERIPH_PROTOCOL, X8H7_OP_TAG,
			   X8H7_TAG_BYTES, &tag);
	if (!ret)
		ret = x8h7_enqueue(l, peripheral, opcode, len, data);
	if (!ret) {
		x8h7_tags_sent++;
		ret = x8h7_exchange(l);
	}
	mutex_unlock(&l->lock);
	return ret;
}

unsigned int x8h7_room(void)
{
	unsigned int room = X8H7_REGION_BYTES(READ_ONCE(exchange_bytes)) -
			    X8H7_SUBHDR_BYTES - 1;

	return min(room, X8H7_SUBFRAME_MAX);
}
EXPORT_SYMBOL(x8h7_room);

void x8h7_reply_init(struct x8h7_reply *r)
{
	spin_lock_init(&r->lock);
	init_waitqueue_head(&r->wait);
	r->want = -1;
	r->want_tag = -1;
	r->done = false;
}
EXPORT_SYMBOL(x8h7_reply_init);

bool x8h7_reply_offer(struct x8h7_reply *r, const struct x8h7_subframe *sf)
{
	unsigned long flags;
	bool took = false;

	spin_lock_irqsave(&r->lock, flags);
	if (r->want == sf->opcode && !r->done) {
		/* A tagged call takes only its own tag. An untagged reply
		 * with the awaited opcode is an earlier untagged call's. */
		int tag = READ_ONCE(x8h7_rx_cur_tag);

		if (r->want_tag >= 0 && tag != r->want_tag) {
			x8h7_rx_stale_replies++;
			spin_unlock_irqrestore(&r->lock, flags);
			pr_info_ratelimited("x8h7: reply to peripheral %u opcode %u carries tag %d, awaiting %d; refused as a late reply (%lu so far)\n",
					    sf->peripheral, sf->opcode, tag,
					    r->want_tag, x8h7_rx_stale_replies);
			return false;
		}
		r->sf.peripheral = sf->peripheral;
		r->sf.opcode = sf->opcode;
		r->sf.size = sf->size;
		memcpy(r->sf.data, sf->data, sf->size);
		r->done = true;
		took = true;
	}
	spin_unlock_irqrestore(&r->lock, flags);
	if (took)
		wake_up(&r->wait);
	return took;
}
EXPORT_SYMBOL(x8h7_reply_offer);

static bool x8h7_reply_done(struct x8h7_reply *r)
{
	unsigned long flags;
	bool done;

	spin_lock_irqsave(&r->lock, flags);
	done = r->done;
	spin_unlock_irqrestore(&r->lock, flags);
	return done;
}

int x8h7_call(struct x8h7_reply *r, u8 peripheral, u8 opcode, u16 len,
	      const void *data, u8 reply_opcode, long timeout)
{
	static atomic_t next_tag = ATOMIC_INIT(0);
	bool tagged = READ_ONCE(x8h7_reply_tags);
	u8 tag = (u8)atomic_inc_return(&next_tag);
	unsigned long flags;
	int ret;

	/* Armed before the request goes, so a reply cannot arrive unawaited. */
	spin_lock_irqsave(&r->lock, flags);
	r->want = reply_opcode;
	r->want_tag = tagged ? tag : -1;
	r->done = false;
	spin_unlock_irqrestore(&r->lock, flags);

	if (tagged)
		ret = x8h7_send_tagged(peripheral, opcode, len, data, tag);
	else
		ret = x8h7_send(peripheral, opcode, len, data);
	if (!ret)
		wait_event_timeout(r->wait, x8h7_reply_done(r), timeout);

	spin_lock_irqsave(&r->lock, flags);
	if (!ret && !r->done)
		ret = -ETIMEDOUT;
	r->want = -1;
	r->want_tag = -1;
	spin_unlock_irqrestore(&r->lock, flags);
	return ret;
}
EXPORT_SYMBOL(x8h7_call);

bool x8h7_peer_acks_rtc(void)
{
	return READ_ONCE(x8h7_reply_tags) && READ_ONCE(x8h7_rtc_ack);
}
EXPORT_SYMBOL(x8h7_peer_acks_rtc);

/* ------------------------------------------------------ protocol channel */

/*
 * Each end says what it is and when it restarted, as text "key value" lines.
 * This end reads `epoch` and `exchange_now` and publishes the rest verbatim.
 * See docs/PROTOCOL.md, "The transport's own channel — `0x0B`, keys and
 * values".
 */
static char x8h7_proto_status[X8H7_PROTO_MAX + 1];
module_param_string(proto_status, x8h7_proto_status,
		    sizeof(x8h7_proto_status), 0444);
static unsigned long x8h7_proto_epoch, x8h7_proto_restarts;
static unsigned long x8h7_proto_packages, x8h7_proto_malformed;
static unsigned long x8h7_proto_self_epoch, x8h7_proto_announced;
module_param_named(proto_epoch, x8h7_proto_epoch, ulong, 0444);
module_param_named(proto_restarts, x8h7_proto_restarts, ulong, 0444);
module_param_named(proto_packages, x8h7_proto_packages, ulong, 0444);
module_param_named(proto_malformed, x8h7_proto_malformed, ulong, 0444);
module_param_named(proto_self_epoch, x8h7_proto_self_epoch, ulong, 0444);
module_param_named(proto_announced, x8h7_proto_announced, ulong, 0444);
static bool x8h7_proto_seen;

/* The value of one "key value" line, refused unless it is a whole decimal
 * number that fits 32 bits. A truncated package yields nothing. */
static bool x8h7_proto_value(const char *buf, size_t len, const char *key,
			     u32 *out)
{
	size_t klen = strlen(key);
	const char *p = buf, *end = buf + len;

	while (p < end) {
		const char *nl = memchr(p, '\n', end - p);
		char num[11];
		size_t vlen;

		if (!nl)
			return false;
		if ((size_t)(nl - p) > klen + 1 && !memcmp(p, key, klen) &&
		    p[klen] == ' ') {
			vlen = nl - (p + klen + 1);
			if (!vlen || vlen >= sizeof(num))
				return false;
			memcpy(num, p + klen + 1, vlen);
			num[vlen] = '\0';
			if (num[0] < '0' || num[0] > '9')
				return false;
			return kstrtou32(num, 10, out) == 0;
		}
		p = nl + 1;
	}
	return false;
}

static void x8h7_proto_announce(struct work_struct *work)
{
	char pkg[X8H7_PROTO_MAX];
	int n;

	n = scnprintf(pkg, sizeof(pkg),
		      "epoch %lu\nexchange_now %u\nexchange_max %u\n",
		      x8h7_proto_self_epoch, READ_ONCE(exchange_bytes),
		      X8H7_BUF_SIZE);
	if (n > 0 && !x8h7_send(X8H7_PERIPH_PROTOCOL, X8H7_OP_STATUS, n, pkg))
		x8h7_proto_announced++;
}
static DECLARE_WORK(x8h7_proto_work, x8h7_proto_announce);

/* Runs inside the exchange, so it never sends: the work item does. */
static void x8h7_proto_rx(void *ctx, const struct x8h7_subframe *sf)
{
	size_t n = min_t(size_t, sf->size, X8H7_PROTO_MAX);
	u32 epoch, theirs;

	if (sf->opcode == X8H7_OP_STATUS_GET) {
		schedule_work(&x8h7_proto_work);
		return;
	}
	if (sf->opcode != X8H7_OP_STATUS)
		return;

	/* Cleared first, so a reader never sees two packages spliced. */
	memset(x8h7_proto_status, 0, sizeof(x8h7_proto_status));
	memcpy(x8h7_proto_status, sf->data, n);
	x8h7_proto_packages++;

	/* Every package, not only a restart's: firmware replaced by a build
	 * without tags must stop being sent them at once. */
	{
		u32 tags = 0;

		(void)x8h7_proto_value(x8h7_proto_status, n, "reply_tag",
				       &tags);
		WRITE_ONCE(x8h7_reply_tags, tags == 1);
		tags = 0;
		(void)x8h7_proto_value(x8h7_proto_status, n, "rtc_ack",
				       &tags);
		WRITE_ONCE(x8h7_rtc_ack, tags == 1);
	}

	if (!x8h7_proto_value(x8h7_proto_status, n, "epoch", &epoch)) {
		x8h7_proto_malformed++;
		return;
	}
	if (x8h7_proto_seen && epoch == x8h7_proto_epoch)
		return;
	/* The first package after a load is not evidence of a restart. */
	if (x8h7_proto_seen)
		pr_info("x8h7: coprocessor epoch %u: it restarted\n", epoch);
	else
		pr_info("x8h7: coprocessor epoch %u\n", epoch);
	x8h7_proto_seen = true;
	x8h7_proto_epoch = epoch;
	x8h7_proto_restarts++;
	if (x8h7_proto_value(x8h7_proto_status, n, "exchange_now", &theirs) &&
	    theirs != READ_ONCE(exchange_bytes))
		pr_warn("x8h7: the coprocessor clocks %u bytes an exchange and this end %u; set exchange_bytes to match\n",
			theirs, exchange_bytes);
	schedule_work(&x8h7_proto_work);
}

/* Writing anything asks the coprocessor for a package. */
static int x8h7_proto_ask(const char *val, const struct kernel_param *kp)
{
	u8 ask = 1;

	return x8h7_send(X8H7_PERIPH_PROTOCOL, X8H7_OP_STATUS_GET, 1, &ask);
}

static const struct kernel_param_ops x8h7_proto_request_ops = {
	.set = x8h7_proto_ask,
};
module_param_cb(proto_request, &x8h7_proto_request_ops, NULL, 0200);

/* ---------------------------------------------------------- interrupts */

/* Only timestamps, so the request's latency can be split from the thread's. */
static irqreturn_t x8h7_hard_isr(int irq, void *data)
{
	x8h7_t_hard = ktime_get();
	x8h7_hard_n++;
	if (x8h7_t_unmask)
		x8h7_acc(&x8h7_held_n, &x8h7_held_sum, &x8h7_held_max,
			 ktime_to_ns(ktime_sub(x8h7_t_hard, x8h7_t_unmask)));
	if (x8h7_t_trx_end)
		x8h7_acc(&x8h7_turn_n, &x8h7_turn_sum, &x8h7_turn_max,
			 ktime_to_ns(ktime_sub(x8h7_t_hard, x8h7_t_trx_end)));
	return IRQ_WAKE_THREAD;
}

static irqreturn_t x8h7_thread_isr(int irq, void *data)
{
	struct x8h7_link *l = data;
	ktime_t now = ktime_get();

	x8h7_acc(&x8h7_wake_n, &x8h7_wake_sum, &x8h7_wake_max,
		 ktime_to_ns(ktime_sub(now, x8h7_t_hard)));
	x8h7_t_thread = now;

	mutex_lock(&l->lock);
	x8h7_exchange(l);
	mutex_unlock(&l->lock);

	x8h7_t_unmask = ktime_get();
	return IRQ_HANDLED;
}

/* --------------------------------------------------------------- device */

static int x8h7_probe(struct spi_device *spi)
{
	struct device *dev = &spi->dev;
	struct x8h7_link *l;
	u32 hz;
	int ret;

	ret = x8h7_crc_selftest(dev);
	if (ret)
		return ret;

	l = devm_kzalloc(dev, sizeof(*l), GFP_KERNEL);
	if (!l)
		return -ENOMEM;
	l->spi = spi;
	mutex_init(&l->lock);
	init_waitqueue_head(&l->flow_wq);
	l->flow_irq = -1;

	if (!of_property_read_u32(dev->of_node, "spi-max-frequency", &hz))
		l->dt_hz = hz;
	if (link_hz)
		dev_info(dev, "x8h7: link clock %u Hz, the device tree says %u\n",
			 link_hz, l->dt_hz);

	l->tx = devm_kzalloc(dev, X8H7_BUF_SIZE, GFP_KERNEL);
	l->rx = devm_kzalloc(dev, X8H7_BUF_SIZE, GFP_KERNEL);
	l->rx_sf = devm_kzalloc(dev, sizeof(*l->rx_sf), GFP_KERNEL);
	if (!l->tx || !l->rx || !l->rx_sf)
		return -ENOMEM;

	if (crc_enable)
		dev_info(dev, "x8h7: check word on, %u of each %u-byte exchange\n",
			 X8H7_CRC_BYTES, exchange_bytes);

	l->flow = devm_gpiod_get_optional(dev, "flow-ctrl", GPIOD_IN);
	if (IS_ERR(l->flow))
		return dev_err_probe(dev, PTR_ERR(l->flow),
				     "x8h7: flow-ctrl-gpios\n");
	if (l->flow) {
		int irq = gpiod_to_irq(l->flow);

		dev_info(dev, "x8h7: flow control present, asserted=%d at probe\n",
			 gpiod_get_value_cansleep(l->flow));
		/* Rising: the line is active low and released by going high. */
		ret = irq < 0 ? irq :
		      request_irq(irq, x8h7_flow_isr, IRQF_TRIGGER_RISING,
				  "x8h7-flow", l);
		if (ret)
			dev_warn(dev, "x8h7: no interrupt on the flow line (%d), so a paused transfer polls\n",
				 ret);
		else
			l->flow_irq = irq;
	} else {
		dev_info(dev, "x8h7: no flow-ctrl-gpios, so transfers never wait\n");
	}
	x8h7_flow_irq_nr = l->flow_irq;
	x8h7_flow_pause = 0;
	x8h7_flow_wakes = 0;
	x8h7_flow_recheck = 0;

	if (spi->irq > 0) {
		/* The request rewrites the trigger type; remove restores it,
		 * or the next load's mapping fails as a type mismatch. */
		l->irq_dt_type = irq_get_trigger_type(spi->irq);
		ret = request_threaded_irq(spi->irq, x8h7_hard_isr,
					   x8h7_thread_isr,
					   IRQF_TRIGGER_FALLING | IRQF_ONESHOT,
					   "x8h7", l);
		if (ret) {
			dev_err(dev, "x8h7: request of irq %d failed (%d)\n",
				spi->irq, ret);
			if (l->flow_irq >= 0)
				free_irq(l->flow_irq, l);
			return ret;
		}
		device_init_wakeup(dev, true);
	} else {
		dev_warn(dev, "x8h7: no request interrupt, so the coprocessor cannot start an exchange\n");
	}

	spi_set_drvdata(spi, l);
	x8h7_link = l;

	/* A fresh identity per load: nothing here survives a reload. */
	x8h7_proto_self_epoch = get_random_u32();
	x8h7_proto_seen = false;
	x8h7_attach(X8H7_PERIPH_PROTOCOL, x8h7_proto_rx, NULL);
	schedule_work(&x8h7_proto_work);
	dev_info(dev, "x8h7: link up at %u bytes an exchange\n", exchange_bytes);
	return 0;
}

static void x8h7_remove(struct spi_device *spi)
{
	struct x8h7_link *l = spi_get_drvdata(spi);

	/* Detach first, then wait: a receiver could reschedule the work. */
	x8h7_attach(X8H7_PERIPH_PROTOCOL, NULL, NULL);
	cancel_work_sync(&x8h7_proto_work);

	/* Before the memory goes, which devres would free only afterwards. */
	if (l->flow_irq >= 0)
		free_irq(l->flow_irq, l);
	if (spi->irq > 0) {
		free_irq(spi->irq, l);
		if (l->irq_dt_type != IRQ_TYPE_NONE)
			irq_set_irq_type(spi->irq, l->irq_dt_type);
		device_init_wakeup(&spi->dev, false);
	}
	x8h7_link = NULL;
}

/* Arm the request line as a wake source when the operator has enabled it. */
static int __maybe_unused x8h7_suspend(struct device *dev)
{
	struct spi_device *spi = to_spi_device(dev);
	struct x8h7_link *l = spi_get_drvdata(spi);

	if (!l || spi->irq <= 0)
		return 0;
	l->wake_armed = device_may_wakeup(dev) && !enable_irq_wake(spi->irq);
	return 0;
}

static int __maybe_unused x8h7_resume(struct device *dev)
{
	struct spi_device *spi = to_spi_device(dev);
	struct x8h7_link *l = spi_get_drvdata(spi);

	if (l && l->wake_armed) {
		disable_irq_wake(spi->irq);
		l->wake_armed = false;
	}
	return 0;
}

static SIMPLE_DEV_PM_OPS(x8h7_pm_ops, x8h7_suspend, x8h7_resume);

static const struct of_device_id x8h7_of_match[] = {
	{ .compatible = "portenta,x8h7" },
	{ }
};
MODULE_DEVICE_TABLE(of, x8h7_of_match);

static const struct spi_device_id x8h7_spi_ids[] = {
	{ "x8h7", 0 },
	{ }
};
MODULE_DEVICE_TABLE(spi, x8h7_spi_ids);

static struct spi_driver x8h7_driver = {
	.driver = {
		.name           = "x8h7",
		.of_match_table = x8h7_of_match,
		.pm             = &x8h7_pm_ops,
	},
	.id_table = x8h7_spi_ids,
	.probe    = x8h7_probe,
	.remove   = x8h7_remove,
};
module_spi_driver(x8h7_driver);

MODULE_DESCRIPTION("Portenta X8 inter-chip link to the STM32H747");
MODULE_LICENSE("Dual MIT/GPL");
MODULE_VERSION(X8H7_HOST_VERSION);
