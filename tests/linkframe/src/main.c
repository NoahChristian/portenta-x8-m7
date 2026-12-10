/*
 * Run the frame library's selftest and say plainly whether it passed.
 *
 * SPDX-License-Identifier: MIT
 *
 * THE EXIT MESSAGE IS THE CONTRACT. A harness greps for "RESULT pass", and a
 * run that crashes, hangs or is cut off never prints that line, so the grep
 * finds nothing and the harness reports failure. Printing "ok" at the top
 * instead would mean a log truncated after the first line satisfies the grep,
 * and whoever reads the report files a pass for a run that never finished.
 */

#include <zephyr/kernel.h>

#include "linkframe.h"
#include "linkstatus.h"
#include "linkverb.h"
#include "whoami_app.h"
#include "acq.h"
#include "x8h7.h"
#include "x8h7_phase.h"
#include "x8h7_xchg.h"
#include "coreclock_plan.h"

/*
 * Emit encoded frames as hexadecimal so another implementation of this format
 * can be checked against THIS one rather than against its own reading of the
 * specification.
 *
 * The lengths chosen are not arbitrary: 254 and 255 sit either side of the
 * point where the short form escapes to the extended one, which is the single
 * most likely place for two implementations to disagree.
 */
static void dump_vector(uint8_t type, const uint8_t *payload, size_t len)
{
	static uint8_t frame[LINKF_MAX_FRAME];
	size_t n = 0;
	size_t i;

	if (linkf_encode(type, payload, len, frame, sizeof(frame), &n) != LINKF_OK) {
		printk("VECTOR %02x ENCODE-FAILED len=%u\n", type, (unsigned)len);
		return;
	}
	/*
	 * BYTES ARE SPACE-SEPARATED AND FIELDS ARE PIPE-DELIMITED, for a
	 * reason that is not cosmetic. An unbroken run of twelve hexadecimal
	 * digits is indistinguishable in shape from a bare hardware address,
	 * and this bench's commit gate refuses those by pattern - correctly,
	 * since it cannot know this one is a frame dump. A gate that fires on
	 * routine work is one people learn to bypass, so the data is written
	 * in a form that cannot be mistaken rather than the check weakened.
	 */
	printk("VECTOR %02x %u |", type, (unsigned)len);
	for (i = 0; i < len; i++) {
		printk(" %02x", payload[i]);
	}
	printk(" |");
	for (i = 0; i < n; i++) {
		printk(" %02x", frame[i]);
	}
	printk("\n");
}

static void dump_vectors(void)
{
	static uint8_t buf[256];
	size_t i;

	for (i = 0; i < sizeof(buf); i++) {
		buf[i] = (uint8_t)(i & 0xFFu);
	}

	printk("VECTORS-BEGIN\n");
	printk("CRC-CHECK %04x\n", linkf_crc16((const uint8_t *)"123456789", 9));
	dump_vector(0x01u, buf, 0);
	dump_vector(0x01u, (const uint8_t *)"hello", 5);
	dump_vector(0x7Eu, (const uint8_t *)"xyz", 3);
	dump_vector(0xFFu, buf, 16);
	dump_vector(0x02u, buf, LINKF_SHORT_MAX);        /* 254: last short form */
	dump_vector(0x02u, buf, LINKF_SHORT_MAX + 1u);   /* 255: first extended */
	printk("VECTORS-END\n");
}

/*
 * Emit encoded acquisition blocks the same way, and for the same reason: the
 * host has its own decoder, and two decoders of one layout drift silently.
 * Small blocks on purpose, so the hexadecimal stays readable - the geometry
 * and the flag placement are what a second implementation gets wrong, not the
 * sample count.
 */
static void dump_block_vectors(void)
{
	static uint8_t wire[2048];
	static struct acq_block b;
	struct acq_limits limits = { .min_interval_us = 1u,
				     .max_interval_us = 1000000u };
	int32_t v[4];
	size_t n = 0;
	size_t i;

	printk("BLOCKS-BEGIN\n");

	/* Three sets, four channels, one of them reconstructed. Values chosen
	 * to catch a byte-order or sign mistake: a negative, a large
	 * positive, and the extremes. */
	acq_begin(&b, 0x0102030405060708u, 4u);
	v[0] = 1;          v[1] = -1;          v[2] = 65536;    v[3] = -65536;
	acq_push(&b, v, ACQ_F_GOOD);
	v[0] = 2147483647; v[1] = -2147483647; v[2] = 0;        v[3] = 255;
	acq_push(&b, v, ACQ_F_FILLED);
	v[0] = -2;         v[1] = 2;           v[2] = -1000000; v[3] = 1000000;
	acq_push(&b, v, ACQ_F_CLIPPED | ACQ_F_SUSPECT);
	acq_close(&b, 0x0102030405060708u + 750u, &limits, NULL);

	if (acq_encode(&b, wire, sizeof(wire), &n) == ACQ_OK) {
		printk("BLOCK %u %u %u |", (unsigned)b.sets, (unsigned)b.channels,
		       (unsigned)b.interval_us);
		for (i = 0; i < n; i++) {
			printk(" %02x", wire[i]);
		}
		printk("\n");
	}

	/* A single set, one channel: the smallest legal block, which is where
	 * an off-by-one in the flag offset shows up. */
	acq_begin(&b, 0u, 1u);
	v[0] = -559038737;   /* 0xDEADBEEF as a signed value */
	acq_push(&b, v, ACQ_F_GOOD);
	acq_close(&b, 250u, &limits, NULL);
	if (acq_encode(&b, wire, sizeof(wire), &n) == ACQ_OK) {
		printk("BLOCK %u %u %u |", (unsigned)b.sets, (unsigned)b.channels,
		       (unsigned)b.interval_us);
		for (i = 0; i < n; i++) {
			printk(" %02x", wire[i]);
		}
		printk("\n");
	}

	printk("BLOCKS-END\n");
}

int main(void)
{
	int frame_fails = linkf_selftest();
	int verb_fails = linkv_selftest();
	int whoami_fails = whoami_app_selftest();
	int acq_fails = acq_selftest();
	int x8h7_fails = x8h7_selftest();
	int phase_fails = x8h7p_selftest();
	int xchg_fails = x8h7x_selftest();
	int hunt_fails = x8h7_hunt_selftest();
	int status_fails = links_selftest();
	int clk_fails = x8h7_clk_plan_selftest();
	int fails = frame_fails + verb_fails + whoami_fails + acq_fails + x8h7_fails +
		    phase_fails + xchg_fails + hunt_fails + status_fails + clk_fails;

	dump_vectors();
	dump_block_vectors();

	printk("linkframe selftest\n");
	printk("  max frame    %u bytes\n", (unsigned)LINKF_MAX_FRAME);
	printk("  max payload  %u bytes\n", (unsigned)LINKF_MAX_PAYLOAD);
	printk("  short form   up to %u bytes\n", (unsigned)LINKF_SHORT_MAX);
	printk("  failures     %d\n", frame_fails);
	if (frame_fails != 0) {
		printk("  first failing case: %s\n",
		       linkf_selftest_failed_case ? linkf_selftest_failed_case
						  : "(not recorded)");
	}

	printk("linkverb selftest\n");
	printk("  failures     %d\n", verb_fails);
	if (verb_fails != 0) {
		printk("  first failing case: %s\n",
		       linkv_selftest_failed_case ? linkv_selftest_failed_case
						  : "(not recorded)");
	}

	/* Print the real thing, both ways round. A test that only counts
	 * assertions leaves nobody able to see what the device actually says,
	 * and the refusal in particular is easier to trust when it is visible
	 * that the body really is absent. */
	{
		static char rpt[1024];
		struct whoami_app_cfg cfg = {
			.fw = "0.1.0",
			.project = "Portenta X8 bring-up",
			.board = "arduino_portenta_x8",
			.uptime_ms = NULL,
		};

		whoami_app_init(&cfg);

		printk("REPORT-BEGIN asked-for major %d\n", WHOAMI_CORE_MAJOR);
		if (whoami_app_render(rpt, sizeof(rpt), WHOAMI_CORE_MAJOR) > 0u) {
			printk("%s", rpt);
		}
		printk("REPORT-END\n");

		printk("REFUSAL-BEGIN asked-for major 99\n");
		if (whoami_app_render(rpt, sizeof(rpt), 99) > 0u) {
			printk("%s", rpt);
		}
		printk("REFUSAL-END\n");
	}

	printk("x8h7 selftest\n");
	printk("  superframe   %u bytes max (document says %u; far end truncates)\n",
	       (unsigned)X8H7_MAX_SUPERFRAME, (unsigned)X8H7_DOC_MAX);
	printk("  failures     %d\n", x8h7_fails);
	if (x8h7_fails != 0) {
		printk("  first failing case: %s\n",
		       x8h7_selftest_failed_case ? x8h7_selftest_failed_case
						 : "(not recorded)");
	}

	printk("x8h7_phase selftest\n");
	printk("  payload      %u bytes, constant so no parse in the window\n",
	       (unsigned)X8H7P_PAYLOAD_BYTES);
	printk("  failures     %d\n", phase_fails);
	if (phase_fails != 0) {
		printk("  first failing case: %s\n",
		       x8h7p_selftest_failed_case ? x8h7p_selftest_failed_case
						  : "(not recorded)");
	}

	/* The single-phase exchange machine, which is what the firmware
	 * actually runs - unlike the two-phase one above it, which is kept
	 * for a driver revision that may require it. Its receive depth is
	 * reported as a range rather than a number, because the depth is
	 * carved at the length in force and this build is not carving
	 * anything. */
	/*
	 * BOTH UNITS, EVERY TIME, because one of these three was being
	 * announced to the far end in the wrong one.
	 *
	 * These constants all count WORDS. The line below said "bytes" and
	 * printed them raw, and the same confusion reached the wire: the
	 * status announcement in m7/src/main.c sent the word-counted maximum
	 * under a key the driver sends bytes in, so this end declared 16384
	 * where it can carry 65536. Printing the pair is what makes a figure
	 * in the wrong unit visible by reading the output.
	 *
	 * AND THIS FILE DID NOT COMPILE WHEN THAT WAS FOUND. It still named
	 * `X8H7X_EXCHANGE_BYTES`, which became `X8H7X_EXCHANGE_WORDS` when
	 * the length moved to words - so the simulated selftest, which is the
	 * whole no-hardware half of this project's verification, had been
	 * unbuildable since that rename and nothing said so.
	 */
	printk("x8h7_xchg selftest\n");
	printk("  exchange     %u words at boot, %u max, %u fallback\n",
	       (unsigned)X8H7X_EXCHANGE_WORDS,
	       (unsigned)X8H7X_EXCHANGE_MAX_WORDS,
	       (unsigned)X8H7X_EXCHANGE_FALLBACK);
	printk("               %u bytes at boot, %u max, %u fallback\n",
	       (unsigned)X8H7X_EXCHANGE_WORDS * X8H7_WORD_BYTES,
	       (unsigned)X8H7X_EXCHANGE_MAX_WORDS * X8H7_WORD_BYTES,
	       (unsigned)X8H7X_EXCHANGE_FALLBACK * X8H7_WORD_BYTES);
	printk("  rx depth     %u wanted, %u..%u served\n",
	       (unsigned)X8H7X_RX_DEPTH_WANT, (unsigned)X8H7X_RX_DEPTH_MIN,
	       (unsigned)X8H7X_RX_DEPTH_MAX);
	printk("  failures     %d\n", xchg_fails);
	if (xchg_fails != 0) {
		printk("  first failing case: %s\n",
		       x8h7x_selftest_failed_case ? x8h7x_selftest_failed_case
						  : "(not recorded)");
	}

	printk("x8h7 hunt selftest\n");
	printk("  run limit    %u invalid exchanges, ring %u deep in the firmware\n",
	       (unsigned)X8H7X_IDLE_LIMIT, (unsigned)X8H7X_RX_DEPTH_WANT);
	printk("  failures     %d\n", hunt_fails);
	if (hunt_fails != 0) {
		printk("  first failing case: %s\n",
		       x8h7_hunt_selftest_failed_case
			       ? x8h7_hunt_selftest_failed_case
			       : "(not recorded)");
	}

	printk("coreclock plan selftest\n");
	printk("  failures     %d\n", clk_fails);
	if (clk_fails != 0) {
		printk("  first failing case: %s\n",
		       x8h7_clk_plan_failed_case ? x8h7_clk_plan_failed_case
						 : "(not recorded)");
	}

	printk("linkstatus selftest\n");
	printk("  package      %u bytes max, %u-byte keys, %u-byte values\n",
	       (unsigned)LINKS_MAX_PACKAGE, (unsigned)LINKS_MAX_KEY,
	       (unsigned)LINKS_MAX_VALUE);
	printk("  failures     %d\n", status_fails);
	if (status_fails != 0) {
		printk("  first failing case: %s\n",
		       links_selftest_failed_case ? links_selftest_failed_case
						  : "(not recorded)");
	}

	printk("acq selftest\n");
	printk("  block        %u samples max: %u sets x %u channels, "
	       "%u sets x %u channels\n",
	       (unsigned)ACQ_MAX_SAMPLES,
	       (unsigned)ACQ_SETS_FOR(ACQ_MAX_CHANNELS),
	       (unsigned)ACQ_MAX_CHANNELS,
	       (unsigned)ACQ_SETS_FOR(1u), 1u);
	printk("  failures     %d\n", acq_fails);
	if (acq_fails != 0) {
		printk("  first failing case: %s\n",
		       acq_selftest_failed_case ? acq_selftest_failed_case
						: "(not recorded)");
	}

	printk("whoami_app selftest\n");
	printk("  token        %s\n", WHOAMI_APP_TOKEN);
	printk("  failures     %d\n", whoami_fails);
	if (whoami_fails != 0) {
		printk("  first failing case: %s\n",
		       whoami_app_selftest_failed_case
		       ? whoami_app_selftest_failed_case : "(not recorded)");
	}

	/* One verdict line covering all three, printed last. A run that dies
	 * before here prints no verdict, so the harness's grep finds nothing
	 * and reports failure. */
	printk("RESULT %s\n", fails == 0 ? "pass" : "fail");
	return 0;
}
