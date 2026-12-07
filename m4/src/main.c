/*
 * The Cortex-M4 application: acquire, and answer.
 *
 * SPDX-License-Identifier: MIT
 *
 * WHAT THIS FILE IS. Wiring, and almost nothing else. Every layer it touches
 * is already tested on its own and proved to refuse the things it should:
 *
 *   shared/acq.{c,h}        blocks, provenance, the depth-one slot
 *   shared/acq_synth.c      a source, until a converter exists
 *   shared/linkframe.{c,h}  self-delimiting frames
 *   shared/linkverb.{c,h}   the verb table, authorization failing closed
 *   shared/whoami_app.{c,h} identity, and the refusal when asked for a major
 *                           this build does not speak
 *
 * So the useful question about this file is not whether the pieces work - that
 * is settled by tests/linkframe under emulation - but whether they are
 * connected in the right order. The two places that could go wrong are both
 * marked below: where time comes from, and which side of the slot the stateful
 * work happens on.
 *
 * TIME COMES FROM ONE PLACE. Every timestamp and every interval in a block is
 * read from k_uptime_ticks() converted to microseconds. Mixing two clocks -
 * one for the block start and another for its end - would produce an interval
 * that is the difference of two unrelated counters, which is a wrong number
 * that looks reasonable.
 *
 * STATEFUL WORK HAPPENS BEFORE THE SLOT, NEVER AFTER IT. The slot overwrites,
 * so anything downstream of it sees an irregular subset of blocks. A filter or
 * an integrator placed there would change its own time constant whenever a
 * block was dropped and report a confident wrong answer. Results cross; state
 * does not.
 */

#include <zephyr/kernel.h>
#include <zephyr/devicetree.h>
#include <zephyr/sys/printk.h>

#include "acq.h"
#include "linkframe.h"
#include "linkverb.h"
#include "whoami_app.h"

/* ------------------------------------------------- will the M7 start this */

/*
 * The Cortex-M7 decides whether to start this core by reading the first word
 * of flash bank 2 and testing its top byte:
 *
 *   (first_word & 0xFF000000) == 0x10000000
 *
 * The first word of an Arm vector table is the initial stack pointer, so an
 * image whose stack is not in 0x10xxxxxx is never started - with no error and
 * no output. This assertion turns that into a failed build, because the
 * failure it guards against cannot be observed on the board.
 *
 * It lives in this file because this is the image that ships, and continuous
 * integration builds it on every push.
 *
 * The region is read from the device tree rather than written down here, so
 * changing the board file changes this check too. See
 * docs/HARDWARE_FROM_MANUAL.md for why two addresses name one memory.
 */
#if defined(CONFIG_SOC_STM32H747XX_M4)

#define M4_STACK_REGION_BASE DT_REG_ADDR(DT_CHOSEN(zephyr_sram))

BUILD_ASSERT((M4_STACK_REGION_BASE & 0xFF000000UL) == 0x10000000UL,
	     "This Cortex-M4 image would be SILENTLY IGNORED by the Cortex-M7. "
	     "Its stack must live in the D2 memory seen over AXI at "
	     "0x10000000, not the same memory seen over AHB at 0x30000000. "
	     "Point zephyr,sram at the 0x10000000 node in the board device "
	     "tree. See docs/HARDWARE_FROM_MANUAL.md.");

#endif /* CONFIG_SOC_STM32H747XX_M4 */

#define FW_VERSION "0.1.0"

/* ------------------------------------------------------------------- verbs */

/*
 * Verb identifiers above the ones the transport reserves. WHOAMI is 0x01 and
 * is defined by the transport because a host needs it before it knows what
 * any other number here means.
 */
#define V_BLOCK  0x10u   /* the most recent acquisition block */
#define V_STATS  0x11u   /* counters: what we are not being told */

static struct acq_slot g_slot;
static struct acq_stats g_acq_stats;
static struct linkv_counters g_verb_counters;
static struct linkf_rx g_rx;
static uint8_t g_rx_buf[LINKF_MAX_FRAME];
static uint8_t g_tx_buf[LINKF_MAX_FRAME];

static uint64_t now_us(void)
{
	return (uint64_t)k_ticks_to_us_floor64(k_uptime_ticks());
}

static uint64_t uptime_ms(void)
{
	return (uint64_t)k_uptime_get();
}

static uint8_t verb_block(void *ctx, const uint8_t *args, uint16_t args_len,
                          uint8_t *out, size_t out_cap, size_t *out_len)
{
	struct acq_block blk;
	size_t n = 0;

	(void)ctx;
	(void)args;

	if (args_len != 0u) {
		return LINKV_S_BAD_ARGS;
	}
	if (!acq_slot_take(&g_slot, &blk)) {
		/*
		 * Nothing acquired yet, or the consumer has already taken the
		 * latest. An empty answer with OK would be read as a block of
		 * zero samples, which is a measurement nobody made.
		 */
		return LINKV_S_FAILED;
	}
	if (acq_encode(&blk, out, out_cap, &n) != ACQ_OK) {
		return LINKV_S_TOO_BIG;
	}
	*out_len = n;
	return LINKV_S_OK;
}

static uint8_t verb_stats(void *ctx, const uint8_t *args, uint16_t args_len,
                          uint8_t *out, size_t out_cap, size_t *out_len)
{
	int n;

	(void)ctx;
	(void)args;
	(void)args_len;

	/*
	 * Plain text rather than a packed struct. These are counters a person
	 * reads while deciding whether to trust a measurement, and a struct
	 * would need a decoder to drift from.
	 */
	n = snprintk((char *)out, out_cap,
	             "blocks %u\nrejected %u\ngap_us %llu\nfilled %u\n"
	             "overwritten %u\nframes %u\ncrc_errors %u\nresyncs %u\n"
	             "unknown_type %u\nrequests %u\ndenied %u\n",
	             (unsigned)g_acq_stats.blocks,
	             (unsigned)g_acq_stats.rejected,
	             (unsigned long long)g_acq_stats.gap_us,
	             (unsigned)g_acq_stats.filled_sets,
	             (unsigned)g_slot.overwritten,
	             (unsigned)g_rx.stats.frames,
	             (unsigned)g_rx.stats.crc_errors,
	             (unsigned)g_rx.stats.resyncs,
	             (unsigned)g_rx.stats.unknown_type,
	             (unsigned)g_verb_counters.requests,
	             (unsigned)g_verb_counters.denied);
	if (n < 0 || (size_t)n >= out_cap) {
		return LINKV_S_TOO_BIG;
	}
	*out_len = (size_t)n;
	return LINKV_S_OK;
}

/*
 * Every verb here is LINKV_OPEN, and that is a decision rather than an
 * oversight. All three disclose measurements and counters, and none of them
 * changes anything. The first verb that moves an output, writes a
 * calibration, or starts a conversion is LINKV_AUTH - and the authorization
 * hook below has to exist by then, because a NULL hook refuses every guarded
 * verb rather than allowing it.
 */
static const struct linkv_row verb_rows[] = {
	{ LINKV_V_WHOAMI, LINKV_OPEN, "whoami", whoami_app_verb },
	{ V_BLOCK,        LINKV_OPEN, "block",  verb_block },
	{ V_STATS,        LINKV_OPEN, "stats",  verb_stats },
};

static const struct linkv_table verb_table = {
	.rows = verb_rows,
	.count = ARRAY_SIZE(verb_rows),
	.authorized = NULL,   /* nothing guarded yet; see the note above */
	.ctx = NULL,
};

/* --------------------------------------------------------------- transport */

/*
 * Bytes leave through the inter-core channel. Declared as a weak hook so this
 * file builds and can be exercised before that channel is brought up: the
 * default drops the bytes and counts nothing, which is visible as a host
 * timeout rather than as a wrong answer.
 */
__weak void x8_transport_send(const uint8_t *data, size_t len)
{
	ARG_UNUSED(data);
	ARG_UNUSED(len);
}

static void send_bytes(void *ctx, const uint8_t *data, size_t n)
{
	ARG_UNUSED(ctx);
	x8_transport_send(data, n);
}

/* Called by the frame layer for each frame whose check field verified. */
static int on_frame(void *ctx, uint8_t type, const uint8_t *payload,
                    uint16_t len)
{
	ARG_UNUSED(ctx);
	return linkv_handle(&verb_table, &g_verb_counters, type, payload, len,
	                    send_bytes, NULL, g_tx_buf, sizeof(g_tx_buf));
}

/* Feed received bytes in. Called from whichever transport is wired up. */
void x8_transport_receive(const uint8_t *data, size_t len)
{
	linkf_rx_feed(&g_rx, data, len);
}

/* ------------------------------------------------------- the acquisition */

#define ACQ_STACK 2048
#define ACQ_PRIORITY 5

static K_THREAD_STACK_DEFINE(acq_stack, ACQ_STACK);
static struct k_thread acq_thread;

static struct acq_synth_cfg synth_cfg = {
	.channels = 4u,
	.sets_per_block = ACQ_MAX_SETS,
	.period_sets = 256u,
	.amplitude = 8388607,          /* a 24-bit converter's positive rail */
	.fill_every = 97u,             /* prime, so gaps do not align with blocks */
	.set_interval_us = 250u,       /* 4 kSPS */
};

static const struct acq_limits acq_bounds = {
	/*
	 * A block is 48 sets at 250 us, so 12 ms nominal. The bounds are
	 * deliberately wide around that rather than tight: their job is to
	 * catch a clock step or a stalled thread, not to police normal
	 * scheduling jitter. A bound tight enough to fire on jitter would
	 * reject good data and teach whoever reads gap_us to ignore it.
	 */
	.min_interval_us = 6000u,
	.max_interval_us = 48000u,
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

	src = acq_synth_source(&synth_cfg);
	if (src.start(src.ctx) != ACQ_OK) {
		printk("acq: source refused to start\n");
		return;
	}

	for (;;) {
		/* Both ends of the interval come from the same counter. */
		t0 = now_us();
		rc = src.fill(src.ctx, &blk, t0);
		if (rc < 0) {
			printk("acq: fill failed %d\n", rc);
			k_msleep(100);
			continue;
		}

		/*
		 * Sleep for the span the block represents, so the measured
		 * interval reflects real elapsed time rather than how fast
		 * this loop can run. A real converter supplies the pacing; the
		 * synthetic one has to be paced deliberately or every block
		 * would close in microseconds and be refused by the bounds.
		 */
		k_msleep((int32_t)((synth_cfg.sets_per_block *
		                    synth_cfg.set_interval_us) / 1000u));

		rc = acq_close(&blk, now_us(), &acq_bounds, &g_acq_stats);
		if (rc != ACQ_OK) {
			/* Refused: the time is already in gap_us. Do not
			 * publish it - a block with no interval is not data. */
			continue;
		}

		/* Anything stateful would be computed HERE, before the slot. */
		acq_slot_put(&g_slot, &blk);
	}
}

/* ------------------------------------------------------------------ main */

int main(void)
{
	struct whoami_app_cfg id = {
		.fw = FW_VERSION,
		.project = "Portenta X8 bring-up",
		.board = CONFIG_BOARD_TARGET,
		.uptime_ms = uptime_ms,
	};

	acq_slot_init(&g_slot);
	whoami_app_init(&id);

	if (linkf_rx_init(&g_rx, g_rx_buf, sizeof(g_rx_buf), on_frame, NULL)
	    != LINKF_OK) {
		printk("link: receive buffer refused at init\n");
		return 0;
	}

	k_thread_create(&acq_thread, acq_stack, K_THREAD_STACK_SIZEOF(acq_stack),
	                acq_loop, NULL, NULL, NULL,
	                ACQ_PRIORITY, 0, K_NO_WAIT);
	k_thread_name_set(&acq_thread, "acq");

	printk("m4: %s fw %s, %u verbs, %u-set blocks x %u channels\n",
	       WHOAMI_APP_TOKEN, FW_VERSION, (unsigned)ARRAY_SIZE(verb_rows),
	       (unsigned)synth_cfg.sets_per_block, (unsigned)synth_cfg.channels);

	/*
	 * Nothing to do on this thread. The acquisition thread produces and
	 * the transport's callback consumes, so main has no loop of its own -
	 * a busy-wait here would only compete with the thread that has a
	 * deadline.
	 */
	return 0;
}
