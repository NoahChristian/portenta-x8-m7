/*
 * Run the frame library's selftest and say plainly whether it passed.
 *
 * SPDX-License-Identifier: MIT
 *
 * THE EXIT MESSAGE IS THE CONTRACT. A harness greps for "RESULT pass", so a
 * run that crashes, hangs or is cut off cannot be mistaken for a pass - the
 * line simply is not there. Printing "ok" at the top and the verdict at the
 * bottom would let a truncated log look like a success.
 */

#include <zephyr/kernel.h>

#include "linkframe.h"
#include "linkverb.h"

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

int main(void)
{
	int frame_fails = linkf_selftest();
	int verb_fails = linkv_selftest();
	int fails = frame_fails + verb_fails;

	dump_vectors();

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

	/* One verdict line, covering both. A harness greps for it, so a run
	 * that dies partway cannot be mistaken for a pass. */
	printk("RESULT %s\n", fails == 0 ? "pass" : "fail");
	return 0;
}
