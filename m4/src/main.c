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
#include <soc.h>

#include "acq.h"
#include "m4route.h"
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

/* Kept equal to the Cortex-M7's FW_VERSION, which is how the two have been
 * numbered since this core first answered. */
#define FW_VERSION "1.2.1"

/* ------------------------------------------------------------------- verbs */

/*
 * SINCE 0.2.0 EVERY VERB HERE IS IN THE M4's RANGE, shared/m4route.h, because
 * the host reaches this core only through the Cortex-M7, which answers 0x01
 * and everything else below 0x80 itself. Identity is 0x80, the same verb
 * offset into the range.
 */
#define V_WHOAMI M4_V_WHOAMI  /* identity, as the M7's 0x01 */
#define V_BLOCK  M4_V_BLOCK   /* the most recent acquisition block */
#define V_STATS  M4_V_STATS   /* counters: what we are not being told */

/* The channel's counters, kept in transport_ipc.c. */
extern uint32_t x8_ipc_sent;
extern uint32_t x8_ipc_send_errors;
extern uint32_t x8_ipc_unbound_drops;
extern uint32_t x8_ipc_received;
extern uint32_t x8_ipc_too_big;
int x8_ipc_start(void);
int x8_ipc_bound(void);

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
	             "unknown_type %u\nrequests %u\ndenied %u\n"
	             "ipc_bound %d\nipc_sent %u\nipc_send_errors %u\n"
	             "ipc_unbound_drops %u\nipc_received %u\n",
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
	             (unsigned)g_verb_counters.denied,
	             x8_ipc_bound(), (unsigned)x8_ipc_sent,
	             (unsigned)x8_ipc_send_errors,
	             (unsigned)x8_ipc_unbound_drops,
	             (unsigned)x8_ipc_received);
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
	{ V_WHOAMI, LINKV_OPEN, "whoami", whoami_app_verb },
	{ V_BLOCK,  LINKV_OPEN, "block",  verb_block },
	{ V_STATS,  LINKV_OPEN, "stats",  verb_stats },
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

/* ---------------------------------------------------------------- identity */

/*
 * THIS CORE'S IDENTITY IS A SECOND PROCESSOR'S, relayed. The host reaches it
 * only through the Cortex-M7, which passes the report through exactly as it
 * was emitted here, so the report says what this chip is and what its role
 * is doing - not what the board is, which is the M7's report to make.
 */

/* The clock this core runs at, read from the registers that set it. The
 * Cortex-M7 moves the first loop at run time (its `clk` verb), and this
 * core's clock is derived from the same loop, so a figure fixed at boot
 * would go on naming the old rate through every clock trial. */
static uint32_t ahb_div(uint32_t code)
{
	static const uint16_t div[8] = { 2, 4, 8, 16, 64, 128, 256, 512 };

	return (code & 0x8u) ? div[code & 0x7u] : 1u;
}

static uint32_t m4_hz_now(void)
{
	uint32_t hsi = 64000000u >> ((RCC->CR & RCC_CR_HSIDIV_Msk) >>
	                             RCC_CR_HSIDIV_Pos);
	uint32_t sws = (RCC->CFGR & RCC_CFGR_SWS_Msk) >> RCC_CFGR_SWS_Pos;
	uint64_t sys = hsi;

	if (sws == 3u) {
		/* The first loop. This board runs it from the internal
		 * oscillator; another source reads as unreported rather than
		 * as a rate computed from the wrong reference. */
		uint32_t src = (RCC->PLLCKSELR & RCC_PLLCKSELR_PLLSRC_Msk) >>
		               RCC_PLLCKSELR_PLLSRC_Pos;
		uint32_t m = (RCC->PLLCKSELR & RCC_PLLCKSELR_DIVM1_Msk) >>
		             RCC_PLLCKSELR_DIVM1_Pos;
		uint32_t n = ((RCC->PLL1DIVR & RCC_PLL1DIVR_N1_Msk) >>
		              RCC_PLL1DIVR_N1_Pos) + 1u;
		uint32_t p = ((RCC->PLL1DIVR & RCC_PLL1DIVR_P1_Msk) >>
		              RCC_PLL1DIVR_P1_Pos) + 1u;

		if (src != 0u || m == 0u) {
			return 0u;
		}
		sys = ((uint64_t)hsi / m) * n / p;
	} else if (sws != 0u) {
		return 0u;
	}
	sys /= ahb_div((RCC->D1CFGR & RCC_D1CFGR_D1CPRE_Msk) >>
	               RCC_D1CFGR_D1CPRE_Pos);
	sys /= ahb_div((RCC->D1CFGR & RCC_D1CFGR_HPRE_Msk) >>
	               RCC_D1CFGR_HPRE_Pos);
	return (uint32_t)sys;
}

/* What started this core. With the BCM4 option byte clear the part does not
 * start it, so the only thing that can have is the M7's boot request. */
static const char *who_started(void)
{
	return (SYSCFG->UR1 & SYSCFG_UR1_BCM4) ?
	       "by the part at power-up (BCM4 set)" :
	       "by the Cortex-M7's boot request";
}

/* The channel this report travels on, as it stands now. */
static const char *channel_state(void)
{
	static char s[64];

	(void)snprintk(s, sizeof(s), "%s, %u in, %u out, %u too big",
	               x8_ipc_bound() ? "bound" : "not bound",
	               (unsigned)x8_ipc_received, (unsigned)x8_ipc_sent,
	               (unsigned)x8_ipc_too_big);
	return s;
}

static const char *acq_state(void)
{
	static char s[64];

	(void)snprintk(s, sizeof(s), "%u blocks, %u refused, %u sets filled",
	               (unsigned)g_acq_stats.blocks,
	               (unsigned)g_acq_stats.rejected,
	               (unsigned)g_acq_stats.filled_sets);
	return s;
}

/* This core's own reset flags, read once at boot and then cleared, so the
 * next start reports its own cause rather than this one's. */
static char reset_text[96];

static void capture_reset_cause(void)
{
	uint32_t r = RCC_C2->RSR;
	size_t n = 0;

	reset_text[0] = '\0';
#define RESET_FLAG(bit, word)                                                  \
	do {                                                                   \
		if ((r & (bit)) && n < sizeof(reset_text)) {                   \
			n += (size_t)snprintk(&reset_text[n],                  \
			                      sizeof(reset_text) - n, "%s%s",  \
			                      n ? ", " : "", (word));          \
		}                                                              \
	} while (0)
	RESET_FLAG(RCC_RSR_PORRSTF, "power-on");
	RESET_FLAG(RCC_RSR_BORRSTF, "brown-out");
	RESET_FLAG(RCC_RSR_PINRSTF, "pin");
	RESET_FLAG(RCC_RSR_SFT1RSTF, "software, from the M7");
	RESET_FLAG(RCC_RSR_SFT2RSTF, "software, this core");
	RESET_FLAG(RCC_RSR_IWDG2RSTF, "independent watchdog");
	RESET_FLAG(RCC_RSR_WWDG2RSTF, "window watchdog");
	RESET_FLAG(RCC_RSR_LPWR2RSTF, "low-power");
#undef RESET_FLAG
	if (n == 0u) {
		(void)snprintk(reset_text, sizeof(reset_text), "no flag set");
	}
	RCC_C2->RSR |= RCC_RSR_RMVF;
}

static const char *reset_cause(void)
{
	return reset_text;
}

static const struct whoami_app_field m4_fields[] = {
	{ "role",    "acquisition, behind the Cortex-M7", NULL },
	{ "source",  "synthetic, 4 channels, 250 us a set", NULL },
	{ "acquire", NULL, acq_state },
	{ "channel", NULL, channel_state },
	{ "started", NULL, who_started },
	{ "reset",   NULL, reset_cause },
};

/* ------------------------------------------------------------------ main */

int main(void)
{
	struct whoami_app_cfg id = {
		.fw = FW_VERSION,
		.project = "Portenta X8 bring-up, Cortex-M4 coprocessor",
		.board = CONFIG_BOARD_TARGET,
		.uptime_ms = uptime_ms,
		.cpu_hz = CONFIG_SYS_CLOCK_HW_CYCLES_PER_SEC,
		.cpu_hz_now = m4_hz_now,
		.link = "inter-core channel, relayed by the Cortex-M7",
		.fields = m4_fields,
		.field_count = ARRAY_SIZE(m4_fields),
	};

	capture_reset_cause();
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

	/* The channel to the M7, after the frame layer it feeds exists. */
	(void)x8_ipc_start();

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
