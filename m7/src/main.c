/*
 * The Cortex-M7 application: the link to Linux, and the other core.
 *
 * SPDX-License-Identifier: MIT
 *
 * The application processor is the bus master and starts every exchange;
 * this core answers. Serial peripheral interface 3 in slave mode, direct
 * memory access both directions, with an interrupt line raised to ask for an
 * exchange. Pins come from the board definition. Nothing in this file
 * guesses at them. The bus is the one layer not tested in tests/linkframe.
 *
 * 0x09, the firmware identity, must keep answering: the vendor's flashing
 * script reads the version through it and reflashes on every boot without
 * it. 0x0A, the generic byte pipe, is the one our own protocol rides.
 *
 * See docs/notes/m7/main.md, "What this image replaces, and what is tested".
 */

#include <zephyr/kernel.h>
#include <zephyr/linker/section_tags.h>
#include <zephyr/device.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/sys/printk.h>
#include <soc.h>                /* UID_BASE, the part's unique identifier */
#include <string.h>

#include "acq.h"
#include "bootepoch.h"
#include "coreclock.h"
#include "linkframe.h"
#include "linkstatus.h"
#include "linkverb.h"
#include "adcdual.h"
#include "tenant.h"
#include "m4link.h"
#include "m4route.h"
#include "periph.h"
#include "wdog.h"
#include "whoami_app.h"
#include "x8h7.h"
#include "verbs.h"

/*
 * The firmware version. It moves when what the other end can observe
 * changes, or when two images cannot be paired; images that share a number
 * are told apart by digest. The length gate is keyed on this version, so a
 * code change left at an old number is swept on that number's attestation.
 *
 * See docs/notes/m7/main.md, "Version history".
 */
#define FW_VERSION "0.2.4"

/*
 * The string the vendor's flashing script compares against what is in the
 * candidate image. Keeping the shape it expects means that script keeps
 * working rather than reflashing on every boot.
 */
static const char fw_version_string[] = "portenta-x8-m7 " FW_VERSION;

/* Requests for the M4's verbs passed across, and ones answered here instead
 * because the M4 could not be reached. */
uint32_t m4_routed;
uint32_t m4_refused;

struct acq_slot g_slot;
struct acq_stats g_acq_stats;
/*
 * THE STATE THE HOT PATH TOUCHES, in the tightly-coupled memory with the
 * buffers below it. `g_rx` holds the read offset, the length and the
 * counters that `parse_front` reads and writes on every byte, and the two
 * counter structures are incremented per frame and per subframe. Leaving
 * them in the bus-side memory would have left a cached access in the middle
 * of a path put here to have none.
 */
struct linkv_counters g_verb_counters __dtcm_bss_section;
struct x8h7_stats g_bus_stats __dtcm_bss_section;
struct linkf_rx g_rx __dtcm_bss_section;
/*
 * THE FRAMER'S BUFFERS LIVE IN THE TIGHTLY-COUPLED MEMORY: 128 KB at
 * 0x20000000 on a bus private to the core, zero wait state, so no other
 * master can contend for them. Only buffers this core alone reads and writes
 * may live here. The memory-access engine (`dma1` through `dmamux1`) cannot
 * address the tightly-coupled memories at all, so `rx_buf` and `tx_buf` must
 * stay in the AXI memory or the transfer fails. The section tag needs
 * `zephyr,dtcm` chosen in the board device tree, or it silently places into
 * FLASH and the build still succeeds.
 *
 * See docs/notes/m7/main.md, "Framer buffers in tightly-coupled memory".
 */
static uint8_t g_rx_buf[LINKF_MAX_FRAME] __dtcm_bss_section;
static uint8_t g_tx_buf[LINKF_MAX_FRAME] __dtcm_bss_section;

/*
 * Outbound bytes waiting for the master to collect them. The bus master
 * decides when an exchange happens, so this side can only queue.
 *
 * SIZED IN WHOLE FRAMES, NOT TO AN EXCHANGE: a frame of LINKF_MAX_FRAME must
 * fit whole, and the queue is drained across as many exchanges as it takes
 * (see x8h7_build_outgoing). Eight frames lets a burst of replies queue. Not
 * the exchange ceiling: a queue that large would not fit in the
 * tightly-coupled memory beside the framer's two. g_out_dropped counts what
 * does not fit, so a drop is visible.
 *
 * See docs/notes/m7/main.md, "Sizing the outbound queue".
 */
#define G_OUT_BYTES   (8u * LINKF_MAX_FRAME)

static uint8_t g_out[G_OUT_BYTES] __dtcm_bss_section;
static size_t g_out_len;
uint32_t g_out_dropped;
struct k_spinlock g_out_lock;

/* The number in the next frame stamp. Only x8h7_build_outgoing touches it,
 * and only the transport's thread calls that. */
static uint8_t g_frame_seq;

/*
 * The return-path generator's state. See the note beside V_TXFILL.
 *
 * `g_fill_bytes` is how many payload bytes to add per exchange, and zero is
 * off. `g_fill_next` is the next byte of the counting pattern and is NOT
 * reset between exchanges - that continuity is the whole point, because it is
 * what makes a duplicate or a gap visible at the far end.
 *
 * THE PATTERN IS WRITTEN ONCE AND READ FROM AN OFFSET. `g_fill_ring` holds
 * the counting sequence 0, 1, ... 255, 0, 1, ... for one subframe past a full
 * cycle, so the run of `take` bytes starting at any value `v` is
 * `&g_fill_ring[v]`, and the builder copies it straight into the slot.
 * Filled on the first use, because nothing reads it before the generator is
 * switched on.
 *
 * See docs/notes/m7/main.md, "The fill pattern ring".
 */
#define G_FILL_RING_BYTES  (256u + X8H7_PEER_SUBPKT_MAX)

uint32_t g_fill_bytes;
static uint8_t g_fill_next;
uint64_t g_fill_total;
static uint8_t g_fill_ring[G_FILL_RING_BYTES];
static bool g_fill_ring_ready;

/*
 * ONE PENDING REPLY FOR THE IDENTITY PERIPHERAL.
 *
 * Separate from the byte pipe's queue above, because the two are different
 * shapes. The pipe is a stream: bytes accumulate and go out in whatever
 * subframe carries them. Identity is request and response: the application
 * processor asks a question and waits for an answer with the SAME opcode, so
 * the reply has to keep its opcode and cannot be appended to a stream.
 *
 * ONE SLOT, NOT A QUEUE. The driver sends one request and blocks until it is
 * answered or its two-second timeout expires, so a second request cannot be
 * outstanding. A slot that is already full means the previous answer has not
 * been collected yet, which is counted rather than queued - a second answer
 * to a question nobody is still asking is of no use to anyone.
 *
 * Guarded by `g_out_lock`, the same lock as the pipe, so that one exchange's
 * worth of outgoing state is decided atomically.
 */
#define H7_REPLY_MAX 32u
static uint8_t g_h7_reply[H7_REPLY_MAX];
static uint16_t g_h7_reply_len;
static uint8_t g_h7_reply_opcode;
static int g_h7_reply_tag = -1;
static bool g_h7_reply_pending;
static uint32_t g_h7_reply_dropped;

/*
 * The reply tag the host sent for the subframe that comes next, or -1. Set
 * by a tag subframe and consumed by whatever subframe follows it, tagged or
 * not, so a tag never outlives the one subframe it names. Bus thread only.
 */
static int g_rx_tag = -1;
static uint32_t g_tags_rx;

static uint64_t now_us(void)
{
	return (uint64_t)k_ticks_to_us_floor64(k_uptime_ticks());
}

static uint64_t uptime_ms(void)
{
	return (uint64_t)k_uptime_get();
}

/* The transport's counters, and the calls it makes into this file. */
#include "x8h7_slave.h"

/*
 * WHERE THE PARSE COST ACTUALLY GOES: these two split
 * `x8h7_consume_incoming` further. `verb_cycles` NESTS INSIDE `feed_cycles`
 * - the frame layer calls on_frame as it completes each frame - so the
 * framer's own work is the difference. Declared here, above the verb that
 * reports them; the build refuses them further down.
 *
 * See docs/notes/m7/main.md, "Where the parse cost goes".
 */
uint64_t feed_cycles;
uint64_t verb_cycles;

/*
 * HOW MUCH THERE WAS TO DO, so the cost above can be divided by it.
 *
 * Every per-exchange figure this firmware reports has been read as a cost
 * for about 990 payload bytes, which was verified only at a 1024-byte
 * exchange - the length where the exchange itself is the limit. Nothing
 * caps how many of the host's 1024-byte writes accumulate into ONE longer
 * exchange, so a 16384-byte exchange may carry several times as much, and
 * at a slow clock the host has longer to queue more. If so, the cost that
 * appeared to track the exchange period was tracking the work, and these
 * two counters are what tells those apart.
 */
uint32_t feed_bytes;
uint32_t feed_frames;

static inline void add_cycles(uint64_t *acc, uint32_t started)
{
	*acc += (uint64_t)(uint32_t)(k_cycle_get_32() - started);
}

/*
 * ======================================================================
 * THE TRANSPORT SAYING WHAT IT IS, ON ITS OWN CHANNEL
 * ======================================================================
 *
 * Two numbers answer two different questions and must not be folded into
 * one. `epoch` is identity: it changes when this core restarts and at no
 * other time, so a reader seeing a value it does not hold knows everything
 * it cached is void. `rate_bps` is capability, MEASURED rather than derived
 * from the core clock, and this core throttles.
 *
 * The rate is divided by the framer's own cost for bytes it was actually
 * given - `feed_cycles` less the nested verb work - not the whole thread
 * cost, so an idle link does not report a falling capability.
 *
 * See docs/notes/m7/main.md, "The status channel's epoch and rate".
 */
#define RATE_MIN_BYTES 4096u    /* below this the average is noise */
#define STATUS_PERIOD  K_SECONDS(1)

struct links_peer g_peer;
char g_status_buf[LINKS_MAX_PACKAGE];
size_t g_status_len;
bool g_status_due;
uint32_t g_status_sent;
uint32_t g_status_deferred;
uint32_t g_status_rx;
uint32_t g_rate_bps;
uint32_t g_rate_gen;

static void status_due(void)
{
	k_spinlock_key_t key = k_spin_lock(&g_out_lock);

	g_status_due = true;
	k_spin_unlock(&g_out_lock, key);
}

/*
 * The link switched into format P. The announcement marked due at boot rode
 * the first exchange, which was in format S, where this project's driver
 * reads nothing - and that driver is the one that needs the epoch. So it is
 * due again. See docs/STOCK_STARTUP.md.
 */
void x8h7_link_now_project(void)
{
	status_due();
}

/*
 * Prepared here and copied under the lock, so that the builder - which runs
 * in the window between the controller starting an exchange and this side
 * arming the next one - does no formatting of its own. The scratch buffer is
 * static rather than automatic because the work queue's stack is 1 KB and
 * this would be a quarter of it; only this function writes it, and its two
 * callers cannot run at once (main runs before the work item is scheduled,
 * and the work queue serializes the rest).
 *
 * Returns true when what this end would say has changed since the last
 * build, which is what the periodic caller uses to decide whether to say it
 * again. Comparing the bytes rather than watching each field means a field
 * added later is announced without anything else being taught about it.
 */
static bool status_build(void)
{
	static char scratch[LINKS_MAX_PACKAGE];
	struct links_builder b;
	k_spinlock_key_t key;
	uint32_t epoch = bootepoch_count();
	uint32_t now = x8h7_exchange_bytes();
	size_t len = 0u;
	bool changed;

	links_begin(&b, scratch, sizeof(scratch));

	/*
	 * An epoch of zero means the counter could not be advanced, and the
	 * key is left out rather than sent as a zero: an epoch that never
	 * changes reads as a core that never restarts, which is the one
	 * conclusion this channel exists to prevent.
	 */
	if (epoch != 0u) {
		(void)links_add_u32(&b, LINKS_KEY_EPOCH, epoch);
		(void)links_add_u32(&b, LINKS_KEY_EPOCH_VALID,
		                    bootepoch_kept() ? 1u : 0u);
	}

	/*
	 * Absent until enough bytes have crossed to average over, which is
	 * the honest state on the first exchange after boot. `rate_gen` is
	 * what lets a reader hold a rate across packages that do not carry
	 * one.
	 */
	if (g_rate_bps != 0u) {
		(void)links_add_u32(&b, LINKS_KEY_RATE_BPS, g_rate_bps);
		(void)links_add_u32(&b, LINKS_KEY_RATE_GEN, g_rate_gen);
	}

	(void)links_add(&b, LINKS_KEY_CRC_POLICY,
	                linkf_crc_policy_name(linkf_rx_crc_policy(&g_rx)));
	/*
	 * IN BYTES, BECAUSE THAT IS THE UNIT THE PEER ANNOUNCES THIS KEY IN.
	 * The driver writes `exchange_max` from its own byte-counted ceiling;
	 * the word-counted constant sent raw declares a quarter of what this
	 * end can carry. The constant carries its unit in its name so the
	 * compiler walks every use.
	 *
	 * See docs/notes/m7/main.md, "exchange_max in bytes".
	 */
	(void)links_add_u32(&b, LINKS_KEY_EXCHANGE_MAX,
	                    (uint32_t)X8H7X_EXCHANGE_MAX_WORDS
	                    * X8H7_WORD_BYTES);

	/*
	 * LEFT OUT WHILE IT IS ZERO, which is its state at boot: the exchange
	 * structure is given its length inside x8h7_bus_start(), and this
	 * function runs before that so the announcement can ride the first
	 * exchange. An absent key says this end is not reporting a length
	 * yet, which is so; a zero says it is clocking no bytes at all.
	 *
	 * See docs/notes/m7/main.md, "exchange_now left out while zero".
	 */
	if (now != 0u) {
		(void)links_add_u32(&b, LINKS_KEY_EXCHANGE_NOW, (uint32_t)now);
	}

	/* This build copies a request's tag onto its answer; the host tags
	 * only after reading this. */
	(void)links_add_u32(&b, LINKS_KEY_REPLY_TAG, 1u);
	/* And answers a tagged clock write with its status. */
	(void)links_add_u32(&b, LINKS_KEY_RTC_ACK, 1u);

	if (links_finish(&b, &len) != LINKS_OK) {
		len = 0u;
	}

	key = k_spin_lock(&g_out_lock);
	changed = (len != g_status_len) ||
	          (len > 0u && memcmp(g_status_buf, scratch, len) != 0);
	if (len > 0u) {
		memcpy(g_status_buf, scratch, len);
	}
	g_status_len = len;
	k_spin_unlock(&g_out_lock, key);

	return changed;
}

/*
 * Re-measure, and mark a package due when the figure has moved enough to be
 * worth another subframe.
 *
 * A sixteenth is the threshold, which is wide on purpose: the measurement is
 * a running average over the life of the run, so it drifts by small amounts
 * continuously and a tighter bound would announce the drift rather than a
 * change in what this end can do.
 */
static void rate_sample(void)
{
	uint64_t feed = feed_cycles;
	uint64_t verb = verb_cycles;
	uint32_t bytes = feed_bytes;
	uint32_t hz = (uint32_t)sys_clock_hw_cycles_per_sec();
	uint64_t cost;
	uint64_t rate;
	uint32_t moved;

	if (bytes < RATE_MIN_BYTES || hz == 0u) {
		return;
	}
	if (feed <= verb) {
		/*
		 * The two counters are read without a lock, and the bus
		 * thread writes them, so a pair read across one update can
		 * come back inconsistent. That shows up as the nested cost
		 * exceeding the one it nests in, and the sample is dropped
		 * rather than yielding a rate from numbers that were never
		 * true together. The next tick is a second away.
		 */
		return;
	}
	cost = feed - verb;
	if (cost == 0u) {
		return;
	}

	rate = ((uint64_t)bytes * (uint64_t)hz) / cost;
	if (rate > 0xFFFFFFFFu) {
		rate = 0xFFFFFFFFu;
	}

	moved = (uint32_t)rate;
	if (g_rate_bps == 0u) {
		g_rate_bps = moved;
		g_rate_gen++;
		return;
	}

	if (moved > g_rate_bps) {
		if ((moved - g_rate_bps) <= (g_rate_bps >> 4)) {
			return;
		}
	} else {
		if ((g_rate_bps - moved) <= (g_rate_bps >> 4)) {
			return;
		}
	}

	g_rate_bps = moved;
	g_rate_gen++;
}

static void status_work_fn(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(g_status_work, status_work_fn);

static void status_work_fn(struct k_work *work)
{
	ARG_UNUSED(work);

	/*
	 * Sampled before building, so a tick that moves the rate puts the new
	 * figure into the package this tick sends rather than into the one
	 * after it.
	 *
	 * ONE RULE FOR WHEN TO SPEAK: the package goes out when its bytes
	 * differ from the ones last prepared. That is what carries a
	 * correction out unasked, which the rate's own threshold did not do.
	 *
	 * See docs/notes/m7/main.md, "One rule for when to speak".
	 */
	rate_sample();
	if (status_build()) {
		status_due();
	}
	(void)k_work_schedule(&g_status_work, STATUS_PERIOD);
}

/* ------------------------------------------------- the inner frame layer */

/* Queue bytes for the master to collect on its next exchange. */
static void queue_out(void *ctx, const uint8_t *data, size_t n)
{
	k_spinlock_key_t key;

	ARG_UNUSED(ctx);

	key = k_spin_lock(&g_out_lock);
	if (g_out_len + n <= sizeof(g_out)) {
		memcpy(&g_out[g_out_len], data, n);
		g_out_len += n;
	} else {
		g_out_dropped++;
	}
	/*
	 * Dropped when full, and the frame layer at the far end sees a gap it
	 * cannot resynchronize past until the next complete frame arrives.
	 * The inner frames carry their own length and check field, so the host
	 * discards the partial one and counts it rather than misreading it.
	 */
	k_spin_unlock(&g_out_lock, key);
}

/*
 * WHERE THE PARSE COST ACTUALLY GOES: `verb_cycles` nests inside
 * `feed_cycles`, so the framer's own work is the difference. Both are
 * declared above the verbs that report them.
 *
 * See docs/notes/m7/main.md, "Where the parse cost goes".
 */
/*
 * A reply this core writes on the M4's behalf, when the M4 cannot be asked.
 * Same shape as any verb reply - verb, sequence, status, reason - so the host
 * reads a refusal with a sentence in it rather than waiting out a timeout.
 */
static void m4_refuse(const uint8_t *payload, uint16_t len, const char *why)
{
	uint8_t body[3 + 64];
	size_t why_len = strlen(why);
	size_t n = 0;

	if (why_len > sizeof(body) - 3u) {
		why_len = sizeof(body) - 3u;
	}
	body[0] = payload[0];
	body[1] = (len >= 2u) ? payload[1] : 0u;
	body[2] = LINKV_S_FAILED;
	memcpy(&body[3], why, why_len);
	if (linkf_encode(LINKV_T_REPLY, body, 3u + why_len, g_tx_buf,
	                 sizeof(g_tx_buf), &n) == LINKF_OK) {
		queue_out(NULL, g_tx_buf, n);
	}
}

/*
 * Frames from the M4 are whole replies, one per message, so they go onto the
 * outbound stream as they are. Called from the inter-core channel's own
 * context; queue_out takes the stream's lock.
 */
static void on_m4_bytes(const uint8_t *data, size_t len)
{
	queue_out(NULL, data, len);
	x8h7_bus_kick();
}

static int on_frame(void *ctx, uint8_t type, const uint8_t *payload,
                    uint16_t len)
{
	uint32_t t0 = k_cycle_get_32();
	int rc;

	ARG_UNUSED(ctx);
	feed_frames++;

	/*
	 * THE M4's VERBS ARE PASSED ACROSS, re-framed whole, before this
	 * core's table sees them. See shared/m4route.h for the range.
	 */
	if (type == LINKV_T_REQUEST && len >= 1u &&
	    M4_VERB_IS_ROUTED(payload[0])) {
		size_t n = 0;
		const char *why = m4link_why_not();

		if (why != NULL) {
			m4_refused++;
			m4_refuse(payload, len, why);
		} else if (linkf_encode(type, payload, len, g_tx_buf,
		                        sizeof(g_tx_buf), &n) != LINKF_OK ||
		           m4link_send(g_tx_buf, n) != 0) {
			m4_refused++;
			m4_refuse(payload, len, "m4 channel refused the request");
		} else {
			m4_routed++;
		}
		add_cycles(&verb_cycles, t0);
		return 1;
	}
	rc = linkv_handle(&verb_table, &g_verb_counters, type, payload, len,
	                  queue_out, NULL, g_tx_buf, sizeof(g_tx_buf));
	add_cycles(&verb_cycles, t0);
	return rc;
}

/* ------------------------------------------------------ the bus peripherals */

/*
 * Hold an answer for the identity peripheral until an exchange can carry it.
 *
 * Called from the bus thread, with the lock taken here rather than by the
 * caller so that the one place that fills the slot is the one place that
 * knows the rule for a slot already full.
 */
static void h7_reply(uint8_t opcode, const uint8_t *data, uint16_t len,
                     int tag)
{
	k_spinlock_key_t key;

	if (len > H7_REPLY_MAX) {
		len = H7_REPLY_MAX;
	}

	key = k_spin_lock(&g_out_lock);
	if (g_h7_reply_pending) {
		/* The previous answer has not gone out yet. Counted, not
		 * queued: see the note on the slot. */
		g_h7_reply_dropped++;
	} else {
		memcpy(g_h7_reply, data, len);
		g_h7_reply_len = len;
		g_h7_reply_opcode = opcode;
		g_h7_reply_tag = tag;
		g_h7_reply_pending = true;
	}
	k_spin_unlock(&g_out_lock, key);
}

/*
 * The unique identifier, as three 32-bit words in the order the silicon
 * presents them.
 *
 * READ FROM THE CHIP, not stored. The address is the one the part documents
 * for its unique identifier. A firmware carrying a built-in value would give
 * the same answer on every board flashed with that image, so anything using
 * this to tell one unit from another would see them all as one.
 */
static void h7_reply_uid(uint8_t opcode, int tag)
{
	const volatile uint32_t *uid = (const volatile uint32_t *)UID_BASE;
	uint32_t words[3];

	words[0] = uid[0];
	words[1] = uid[1];
	words[2] = uid[2];

	h7_reply(opcode, (const uint8_t *)words, (uint16_t)sizeof(words), tag);
}

static int on_subframe(void *ctx, uint8_t periph, uint8_t opcode,
                       const uint8_t *data, uint16_t len)
{
	int tag = g_rx_tag;

	ARG_UNUSED(ctx);

	/* A reply tag names the next subframe and is consumed by it. A tag
	 * of the wrong size names nothing. See docs/PROTOCOL.md. */
	if (periph == X8H7_PERIPH_PROTOCOL && opcode == X8H7_OP_TAG) {
		g_rx_tag = (len == X8H7_TAG_BYTES) ? (int)data[0] : -1;
		g_tags_rx++;
		return 1;
	}
	g_rx_tag = -1;

	switch (periph) {
	case X8H7_PERIPH_UI:
		/* Our channel. The bytes are an inner frame stream, so they go
		 * to the frame layer rather than being interpreted here. */
		if (opcode == X8H7_OP_DATA) {
			uint32_t t0 = k_cycle_get_32();

			/* Counted BEFORE the feed, so a feed that throws
			 * bytes away still shows what it was given. */
			feed_bytes += len;
			linkf_rx_feed(&g_rx, data, len);
			add_cycles(&feed_cycles, t0);
		}
		return 1;

	case X8H7_PERIPH_H7:
		/*
		 * Identity, so the vendor's flashing script still works: it
		 * reads the version through this peripheral to decide whether
		 * to reflash, and a version it cannot read means it reflashes
		 * on every boot.
		 *
		 * THE REPLY CARRIES THE SAME OPCODE AS THE REQUEST. The
		 * driver matches on it - `rx_pkt.opcode == X8H7_H7_OC_FW_GET`
		 * - and discards anything else, so an answer with the wrong
		 * opcode is the same as no answer.
		 */
		switch (opcode) {
		case X8H7_OP_FW_VERSION:
			/* The driver requires size >= 1 and null-terminates
			 * at `data[size]`, so the length EXCLUDES the
			 * terminator. */
			h7_reply(opcode, (const uint8_t *)fw_version_string,
			         (uint16_t)strlen(fw_version_string), tag);
			return 1;

		case X8H7_OP_GET_UID:
			/* Three 32-bit words, which is what the driver's own
			 * union for this reply is sized for. */
			h7_reply_uid(opcode, tag);
			return 1;

		default:
			/* An identity opcode this firmware does not answer -
			 * counted by returning 0, so a request that goes
			 * unanswered is visible rather than looking like an
			 * idle bus. */
			return 0;
		}

	case X8H7_PERIPH_PROTOCOL:
		switch (opcode) {
		case X8H7_OP_STATUS:
			g_status_rx++;
			if (links_absorb(&g_peer, (const char *)data, len)) {
				/*
				 * The far end restarted, so whatever it knew
				 * about this one went with it. Answering
				 * without being asked is what closes the
				 * case this channel exists for: the end that
				 * did not restart is the one that has to
				 * speak up, and the end that did has no way
				 * of knowing it should ask.
				 *
				 * Marked under the same lock the builder
				 * clears it under. A plain store would race
				 * with that clear, and the set is the one
				 * that would be lost - leaving a restart
				 * unannounced, which is the whole failure.
				 */
				status_due();
			}
			return 1;

		case X8H7_OP_STATUS_GET:
			/*
			 * Asked for. The answer is the same package as the
			 * announcement rather than a different reply shape,
			 * so a missed announcement is recovered by asking
			 * rather than by a second code path that only runs
			 * when the first one failed.
			 */
			status_due();
			return 1;

		default:
			return 0;
		}

	case X8H7_PERIPH_ADC:
	case X8H7_PERIPH_PWM:
	case X8H7_PERIPH_FDCAN1:
	case X8H7_PERIPH_FDCAN2:
	case X8H7_PERIPH_UART:
	case X8H7_PERIPH_RTC:
	case X8H7_PERIPH_GPIO:
		/*
		 * The bridged peripherals. Copied onto a queue and served on
		 * their own thread, because nothing that waits on hardware may
		 * run here: see m7/src/periph.h.
		 */
		return periph_request(periph, opcode, data, len, tag);

	default:
		/* A peripheral this firmware does not serve. Returning 0 has
		 * it counted, so traffic for a device we dropped is visible
		 * in the stats rather than looking like an idle bus. */
		return 0;
	}
}

/*
 * Build this side's half of an exchange.
 *
 * Called by the bus layer when the master starts one. Returns the superframe
 * length, which is the header alone when there is nothing to send - the
 * master initiates every exchange, so saying nothing has to be expressible.
 */
size_t x8h7_build_outgoing(uint8_t *buf, size_t cap)
{
	struct x8h7_builder b;
	k_spinlock_key_t key;
	size_t total = 0;
	size_t n;

	if (x8h7_begin(&b, buf, cap) != X8H7_OK) {
		return 0;
	}

	/*
	 * THE FRAME STAMP, FIRST. A short exchange re-arms the slot this
	 * builds into without calling here again, so the re-sent frame carries
	 * the same stamp and the host drops it instead of delivering its bytes
	 * twice. If nothing follows, finish takes the stamp back out.
	 * See docs/PROTOCOL.md, "The frame stamp".
	 */
	(void)x8h7_add_seq(&b, (uint8_t)bootepoch_count(), g_frame_seq);

	key = k_spin_lock(&g_out_lock);

	/*
	 * THE IDENTITY REPLY GOES FIRST, because something is blocked waiting
	 * for it with a two-second timeout, while the byte pipe is a stream
	 * whose bytes keep until the next exchange. If only one subframe fits,
	 * it should be the one with a reader behind it.
	 */
	if (g_h7_reply_pending) {
		if (x8h7_add_tagged(&b, X8H7_PERIPH_H7, g_h7_reply_opcode,
		                    g_h7_reply, g_h7_reply_len, g_h7_reply_tag)
		    == X8H7_OK) {
			g_h7_reply_pending = false;
			g_h7_reply_len = 0;
		}
	}

	/*
	 * THE STATUS PACKAGE, WHEN ONE IS DUE - which for a run that is
	 * behaving is once, on the first exchange after boot.
	 *
	 * Second rather than first, because the identity reply has something
	 * blocked on a two-second timeout behind it while this has a
	 * subframe's worth of bytes and no deadline. Before the stream,
	 * because the stream will take every byte left and a package that
	 * waits for a quiet exchange on a busy link waits forever.
	 *
	 * Already formatted: the bytes were prepared outside this window, so
	 * what happens here is a length check and a copy.
	 */
	if (g_status_due && g_status_len > 0u) {
		if (x8h7_add(&b, X8H7_PERIPH_PROTOCOL, X8H7_OP_STATUS,
		             g_status_buf, (uint16_t)g_status_len)
		    == X8H7_OK) {
			g_status_due = false;
			g_status_sent++;
		} else {
			/* No room in this exchange. It stays due, so the
			 * announcement is late rather than lost, and the
			 * count says how often that happened. */
			g_status_deferred++;
		}
	}

	/*
	 * THE BRIDGED PERIPHERALS' ANSWERS, after the identity reply and the
	 * status package and before the stream. Each one has a reader in the
	 * host's kernel waiting on it with a timeout - a tenth of a second for
	 * a converter read - while the stream's bytes keep. A record that does
	 * not fit waits whole for the next exchange; see periph_out_drain().
	 */
	periph_out_drain(&b);

	/*
	 * AS MUCH OF THE STREAM AS FITS, AND THE REST KEEPS.
	 *
	 * The byte pipe carries no message boundaries, so a frame longer than
	 * one exchange is split and the far end reassembles from the inner
	 * frames' own lengths - it cannot tell a split from a slow writer.
	 * Sending all or nothing instead meant a 258-byte answer never left,
	 * because no exchange is that big: 244 bytes of stream is the most one
	 * subframe can declare at this exchange size.
	 */
	/*
	 * AS MANY SUBFRAMES AS FIT, NOT ONE AS LARGE AS FITS. No subframe may
	 * exceed X8H7_PEER_SUBPKT_MAX: the other end drops a longer one whole
	 * (it truncated before 2026-12-11), and only its counter shows it.
	 *
	 * An offset rather than a move per subframe: the queue is shifted once
	 * at the end, which at a filled exchange is one move instead of sixteen.
	 *
	 * See docs/notes/m7/main.md, "Many subframes, not one large one".
	 */
	n = g_out_len;
	if (n > 0u) {
		size_t off = 0;

		while (off < n) {
			size_t room = x8h7_room(&b);
			size_t take = n - off;

			if (take > room) {
				take = room;
			}
			if (take > X8H7_PEER_SUBPKT_MAX) {
				take = X8H7_PEER_SUBPKT_MAX;
			}
			if (take == 0u) {
				break;
			}
			if (x8h7_add(&b, X8H7_PERIPH_UI, X8H7_OP_DATA,
				     &g_out[off], (uint16_t)take) != X8H7_OK) {
				break;
			}
			off += take;
		}

		if (off > 0u) {
			g_out_len -= off;
			if (g_out_len > 0u) {
				memmove(g_out, &g_out[off], g_out_len);
			}
		}
	}

	/*
	 * THE RETURN-PATH GENERATOR, LAST, so it fills what is left rather
	 * than displacing anything real. A verb reply or a status package
	 * has a reader waiting; this has a measurement waiting, which can
	 * afford to take the room nobody else wanted.
	 */
	if (g_fill_bytes > 0u) {
		uint32_t want = g_fill_bytes;

		if (!g_fill_ring_ready) {
			size_t i;

			for (i = 0u; i < G_FILL_RING_BYTES; i++) {
				g_fill_ring[i] = (uint8_t)i;
			}
			g_fill_ring_ready = true;
		}

		while (want > 0u) {
			size_t room = x8h7_room(&b);
			size_t take = want;

			if (take > room) {
				take = room;
			}
			if (take > X8H7_PEER_SUBPKT_MAX) {
				take = X8H7_PEER_SUBPKT_MAX;
			}
			if (take == 0u) {
				break;
			}
			/*
			 * The counter moves only after the subframe is in.
			 * A generator that skipped values would show at the
			 * far end as a gap, and a gap is what a LOST exchange
			 * looks like - the one thing this pattern exists to
			 * detect.
			 */
			if (x8h7_add(&b, X8H7_PERIPH_UI, X8H7_OP_DATA,
			             &g_fill_ring[g_fill_next],
			             (uint16_t)take) != X8H7_OK) {
				break;
			}
			g_fill_next = (uint8_t)(g_fill_next + take);
			g_fill_total += take;
			want -= (uint32_t)take;
		}
	}

	/* The fast-path streams, after everything with a reader waiting on a
	 * timeout. They take whatever room is left; see tenant.h. */
	tenant_drain_all(&b);
	k_spin_unlock(&g_out_lock, key);

	if (x8h7_finish(&b, &total) != X8H7_OK) {
		/* A superframe that lost a subframe produces nothing, and the
		 * queued bytes stay queued for the next exchange. */
		return 0;
	}
	if (x8h7_stamped(&b)) {
		g_frame_seq++;
	}
	return total;
}

/* Handed a received superframe payload by the bus layer. */
void x8h7_consume_incoming(const uint8_t *payload, uint16_t size)
{
	(void)x8h7_parse_payload(payload, size, on_subframe, NULL, &g_bus_stats);
}

/*
 * The bus layer's counters live HERE, in the same object the subframe walk
 * uses, so that one `stats` reply describes the whole path. Two separate
 * counter structs would have the verb report the half it happened to hold,
 * and the bus layer's own half - header check failures, short transfers -
 * would be counted and never read by anyone.
 */
struct x8h7_stats *x8h7_stats_slot(void)
{
	return &g_bus_stats;
}

/*
 * Whether anything is waiting to go out, for the bus layer's request line.
 * Separate from the queue itself because the line has to be asserted while
 * bytes are pending and released once they are gone, and only this file knows
 * when that is.
 */
int x8h7_bus_pending(void)
{
	k_spinlock_key_t key;
	int pending;

	key = k_spin_lock(&g_out_lock);
	/*
	 * EITHER queue counts. An identity reply with nothing in the byte pipe
	 * would otherwise sit unsent until the application processor happened
	 * to start an exchange of its own, and the thing waiting for it gives
	 * up after two seconds.
	 */
	pending = (g_out_len > 0u) || g_h7_reply_pending;
	k_spin_unlock(&g_out_lock, key);
	/* And the peripherals' answers, which have their own lock. */
	pending = pending || periph_out_pending();
	/* And the fast-path streams, which have data waiting whenever they
	 * run: asking for the wire is how they reach the link's ceiling
	 * rather than the rate the host happens to clock at. */
	pending = pending || tenant_any_pending();
	return pending;
}

/*
 * THE BUS ITSELF. Weak, so this image builds and every layer above it is
 * reachable before the slave interface is brought up. The default never
 * exchanges anything, which the host sees as a timeout from a board that is
 * otherwise running - and the `stats` counters stay at zero, which says the
 * bus is the part that did not happen.
 */
__weak int x8h7_bus_start(void)
{
	return -1;
}

/* ------------------------------------------------------- the acquisition */

#define ACQ_STACK 2048
#define ACQ_PRIORITY 5

static K_THREAD_STACK_DEFINE(acq_stack, ACQ_STACK);
static struct k_thread acq_thread;

/*
 * THE EIGHT ANALOG INPUTS, since 0.2.0. The synthetic source this replaces
 * is still in shared/ and still exercised by the selftests, where a signal
 * with a known answer is what a test needs.
 *
 * The source paces itself from a periodic timer (m7/src/p_adc.c): 24 sets of
 * eight inputs at 1 ms a set, so a block spans 24 ms nominal. The bounds are
 * half and four times that, wide on purpose for the same reason the
 * synthetic source's were: they exist to catch a clock step or a stalled
 * thread, not to police scheduling jitter.
 */
static const struct acq_limits acq_bounds = {
	.min_interval_us = 12000u,
	.max_interval_us = 96000u,
};

static void acq_loop(void *a, void *b, void *c)
{
	static struct acq_block blk;
	struct acq_source src;
	uint64_t t0;
	int rc;

	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	/*
	 * RETRIED, NOT ABANDONED. The converters are set up on the peripheral
	 * thread, which may not have got there yet when this thread starts;
	 * giving up on the first refusal would leave `block` empty for the
	 * whole run over an ordering accident at boot.
	 */
	src = p_adc_acq_source();
	while (src.start(src.ctx) != ACQ_OK) {
		k_msleep(100);
	}

	for (;;) {
		t0 = now_us();
		rc = src.fill(src.ctx, &blk, t0);
		if (rc < 0) {
			k_msleep(100);
			continue;
		}

		if (acq_close(&blk, now_us(), &acq_bounds, &g_acq_stats) != ACQ_OK) {
			continue;
		}
		/* Anything stateful is computed HERE, before the slot. */
		acq_slot_put(&g_slot, &blk);
	}
}

/*
 * THE RATE RIGHT NOW, READ EVERY TIME IT IS ASKED FOR.
 *
 * The kernel's own figure, which `z_sys_clock_hw_cycles_per_sec_update`
 * moves as part of the clock change, so this cannot report a rate the part
 * is not running. It is deliberately not cached anywhere: caching it is what
 * made the announcement claim 480 MHz on a part running at 240 on
 * 2026-12-06, and a cache of a value that moves is the whole defect.
 *
 * The same source the `wire` verb reports as `cpu_hz` and the `clk` verb as
 * `clk_hz`, so the three cannot disagree about which clock is in force.
 */
static uint32_t cpu_hz_live(void)
{
	return (uint32_t)sys_clock_hw_cycles_per_sec();
}

/* ------------------------------------------------------------------ main */

int main(void)
{
	struct whoami_app_cfg id = {
		.fw = FW_VERSION,
		.project = "Portenta X8 bring-up",
		.board = CONFIG_BOARD_TARGET,
		.uptime_ms = uptime_ms,
		/*
		 * Why the last restart happened, read out of a register the
		 * reset does not clear. It is in the identity reply rather
		 * than a statistics verb because the fault it explains is
		 * this side being unable to answer a verb at all.
		 */
		.restart_reason = bootepoch_reason_text,
		/*
		 * The same source the `wire` verb reports as `cpu_hz`, so the
		 * two can never disagree about which clock this image runs
		 * at. Zephyr derives it from the device tree, which is where
		 * the clock tree is actually configured - a constant written
		 * here would be a second claim about the same fact, and the
		 * one that went stale after a device-tree change would be
		 * this one.
		 *
		 * THIS IS THE BOOTED RATE, AND THE ORDERING IS WHAT MAKES IT
		 * ONE: it is read here, before `x8h7_coreclock_init` below and
		 * so before any runtime change can have been commanded. It is
		 * also the ceiling the planner refuses above, which is the
		 * second reason a reader wants it beside the live rate.
		 */
		.cpu_hz = (uint32_t)sys_clock_hw_cycles_per_sec(),
		/*
		 * And the rate in force, which on this board moves. Supplying
		 * this is what makes the announcement carry `core clock` live
		 * with `boot clock` beside it rather than one frozen figure.
		 */
		.cpu_hz_now = cpu_hz_live,
	};

	/*
	 * FIRST, AND THE ORDER IS THE WHOLE REQUIREMENT. This captures the
	 * rate the image booted at and the loop frequency behind it, and both
	 * are derived from the rate in force times the divider in force. Any
	 * clock change before this call would be captured as the boot rate,
	 * which is the figure the ceiling check and every later target are
	 * measured against.
	 */
	x8h7_coreclock_init();

	acq_slot_init(&g_slot);
	whoami_app_init(&id);

	/*
	 * The restart count is advanced before anything can report it, so
	 * that the first exchange after boot carries the epoch this run will
	 * keep rather than the previous run's.
	 */
	bootepoch_init();

	if (linkf_rx_init(&g_rx, g_rx_buf, sizeof(g_rx_buf), on_frame, NULL)
	    != LINKF_OK) {
		return 0;
	}

	/*
	 * After the frame layer, because the package reports that layer's
	 * check policy and reading it before initialization would publish
	 * whatever the uninitialized structure happened to hold.
	 *
	 * Marked due immediately and built before the bus starts, so the
	 * announcement rides the FIRST exchange rather than waiting for
	 * anything to ask. The far end sees an epoch it does not hold and
	 * invalidates; that costs one subframe per restart and no polling.
	 *
	 * The price of being this early is that the exchange length is not in
	 * force yet, so the announcement carries no `exchange_now` - see
	 * status_build(). The periodic build sends it a second later.
	 */
	(void)status_build();
	status_due();
	(void)k_work_schedule(&g_status_work, STATUS_PERIOD);

	/*
	 * The peripherals before the bus, so their thread exists by the time
	 * a request can arrive; a request that beats their own setup waits on
	 * the queue. Then the M4: started, if bank 2 holds an image for it,
	 * and its channel opened.
	 */
	periph_init();
	m4link_init(on_m4_bytes);

	k_thread_create(&acq_thread, acq_stack, K_THREAD_STACK_SIZEOF(acq_stack),
	                acq_loop, NULL, NULL, NULL, ACQ_PRIORITY, 0, K_NO_WAIT);
	k_thread_name_set(&acq_thread, "acq");

	(void)x8h7_bus_start();

	/*
	 * LAST, once both watched threads exist. Each has a grace period for
	 * its first beat, so the RTC oscillator's start on the peripheral
	 * thread does not count against it. See m7/src/wdog.h.
	 */
	wdog_start();
	(void)fw_version_string;

	return 0;
}
