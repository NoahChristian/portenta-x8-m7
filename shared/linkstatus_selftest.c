/*
 * linkstatus selftest - and most of these cases exist to show a refusal.
 *
 * SPDX-License-Identifier: MIT
 *
 * The property this format is bought for is that an end can add a key
 * without the other end being rebuilt. That property is worth nothing if the
 * reader quietly accepts something it did not understand, so the cases below
 * are weighted towards what has to be refused or counted:
 *
 *   a value carrying a newline, which would split one key into two
 *   a key this build does not know, which must be counted and skipped
 *   a key that is absent, which must be distinguishable from a zero
 *   a known key whose value is not readable, which must not read as zero
 *   a package that was truncated, which must not parse as a short one
 *
 * And one case that is the whole reason the file exists: an epoch that
 * repeats must not be reported as a restart, while an epoch that moves must.
 */

#include "linkstatus.h"

#include <string.h>

const char *links_selftest_failed_case = NULL;

#define CHECK(cond, name)                                         \
	do {                                                      \
		if (!(cond)) {                                    \
			if (links_selftest_failed_case == NULL) { \
				links_selftest_failed_case = (name); \
			}                                         \
			fails++;                                  \
		}                                                 \
	} while (0)

struct count_ctx {
	uint32_t pairs;
};

static void count_pair(void *ctx, const char *key, size_t key_len,
                       const char *value, size_t value_len)
{
	struct count_ctx *c = (struct count_ctx *)ctx;

	(void)key;
	(void)key_len;
	(void)value;
	(void)value_len;
	c->pairs++;
}

int links_selftest(void)
{
	static char buf[LINKS_MAX_PACKAGE];
	static char small[16];
	struct links_builder b;
	struct links_peer peer;
	struct count_ctx counted;
	const char *value;
	size_t value_len;
	size_t len;
	uint32_t number;
	int fails = 0;

	links_selftest_failed_case = NULL;

	/* ---------------------------------------------- it round-trips */
	links_begin(&b, buf, sizeof(buf));
	CHECK(links_add_u32(&b, LINKS_KEY_EPOCH, 7u) == LINKS_OK,
	      "a decimal key is accepted");
	CHECK(links_add_u32(&b, LINKS_KEY_RATE_BPS, 1100000u) == LINKS_OK,
	      "a large decimal key is accepted");
	CHECK(links_add(&b, LINKS_KEY_CRC_POLICY, "mandatory") == LINKS_OK,
	      "a word value is accepted");
	CHECK(links_finish(&b, &len) == LINKS_OK,
	      "a package that fitted reports its length");

	CHECK(links_find_u32(buf, len, LINKS_KEY_EPOCH, &number) &&
	      number == 7u,
	      "the epoch reads back as what was written");
	CHECK(links_find_u32(buf, len, LINKS_KEY_RATE_BPS, &number) &&
	      number == 1100000u,
	      "the rate reads back as what was written");
	CHECK(links_find(buf, len, LINKS_KEY_CRC_POLICY, &value,
	                 &value_len) &&
	      value_len == 9u && memcmp(value, "mandatory", 9u) == 0,
	      "a word value reads back without its newline");

	/* An absent key is not a zero. This is the case a reader gets wrong
	 * by using a plain struct: a field nobody set reads as 0, and 0 bytes
	 * a second is a far end that can service nothing. */
	CHECK(links_find_u32(buf, len, LINKS_KEY_RATE_GEN, &number) == 0,
	      "an absent key is reported absent rather than zero");

	/* ------------------------------------------- refusals by the builder */
	links_begin(&b, buf, sizeof(buf));
	CHECK(links_add(&b, "epoch", "7\n8") == LINKS_E_ARG,
	      "a value carrying a newline is refused");
	CHECK(links_add(&b, "Epoch", "7") == LINKS_E_ARG,
	      "a key with a capital letter is refused");
	CHECK(links_add(&b, "7epoch", "7") == LINKS_E_ARG,
	      "a key starting with a digit is refused");
	CHECK(links_add(&b, "epoch", "") == LINKS_E_ARG,
	      "an empty value is refused");
	CHECK(links_add(&b, "epoch-count", "7") == LINKS_E_ARG,
	      "a key with punctuation is refused");
	CHECK(links_add(&b, "this_key_is_far_too_long_to_carry", "7")
	      == LINKS_E_ARG,
	      "a key past the limit is refused");
	CHECK(links_finish(&b, &len) == LINKS_OK && len == 0u,
	      "a refused line leaves the package empty rather than overflowed");

	/* ----------------------------------------------------- it overflows */
	links_begin(&b, small, sizeof(small));
	CHECK(links_add_u32(&b, "aaa", 1u) == LINKS_OK,
	      "the first line fits the small buffer");
	while (links_add_u32(&b, "bbb", 222222u) == LINKS_OK) {
		/* until it does not */
	}
	CHECK(links_finish(&b, &len) == LINKS_E_NO_ROOM,
	      "a package that overflowed produces nothing, not a short one");

	/* --------------------------------------- what the reader counts */
	counted.pairs = 0u;
	CHECK(links_walk("epoch 7\nrate_bps 10\n", 20u, count_pair,
	                 &counted) == 0u && counted.pairs == 2u,
	      "two clean lines are two pairs and no complaint");

	CHECK(links_walk("epoch\n", 6u, NULL, NULL) == 1u,
	      "a line with no value is counted");
	CHECK(links_walk(" 7\n", 3u, NULL, NULL) == 1u,
	      "a line with no key is counted");
	CHECK(links_walk("epoch 7", 7u, NULL, NULL) == 1u,
	      "a package that stops mid-line is counted rather than parsed");

	counted.pairs = 0u;
	CHECK(links_walk("epoch 7\n\nrate_bps 10\n", 21u, count_pair,
	                 &counted) == 0u && counted.pairs == 2u,
	      "an empty line is padding and is not complained about");

	CHECK(links_find_u32("epoch 12x\n", 10u, "epoch", &number) == 0,
	      "a value that is nearly a number is not one");
	CHECK(links_find_u32("epoch 4294967296\n", 17u, "epoch",
	                     &number) == 0,
	      "a value past 32 bits is refused rather than wrapped");
	CHECK(links_find_u32("epoch 4294967295\n", 17u, "epoch", &number) &&
	      number == 4294967295u,
	      "the largest 32-bit value still reads");

	CHECK(links_find_u32("epoch 7\nepoch 9\n", 16u, "epoch", &number) &&
	      number == 7u,
	      "the first occurrence of a repeated key wins");

	/* -------------------------------------------- what absorb concludes */
	memset(&peer, 0, sizeof(peer));
	CHECK(links_absorb(&peer, "epoch 7\nrate_bps 100\n", 21u) == 1,
	      "the first package counts as a change");
	CHECK(peer.have_epoch && peer.epoch == 7u,
	      "the epoch is held");
	CHECK(peer.have_rate_bps && peer.rate_bps == 100u,
	      "the rate is held");
	CHECK(peer.have_rate_gen == 0u,
	      "a key the far end did not send is not claimed as held");

	CHECK(links_absorb(&peer, "epoch 7\nrate_bps 200\n", 21u) == 0,
	      "an epoch that repeats is not a restart");
	CHECK(peer.rate_bps == 200u,
	      "a rate that moves is taken even when the epoch did not");
	CHECK(peer.epoch_changes == 1u,
	      "a repeated epoch does not count as a change");

	CHECK(links_absorb(&peer, "epoch 8\n", 8u) == 1,
	      "an epoch that moves is a restart");
	CHECK(peer.epoch_changes == 2u && peer.epoch == 8u,
	      "the change is counted once and the new epoch held");

	/* An epoch that went backwards is still a change, and the far end's
	 * own epoch_valid is what explains it: its counter lost its store and
	 * restarted from one. Without that key a reader would have to guess
	 * between a restart and a package arriving out of order. */
	CHECK(links_absorb(&peer, "epoch 1\nepoch_valid 0\n", 22u) == 1,
	      "an epoch that went backwards is a restart");
	CHECK(peer.have_epoch_valid && peer.epoch_valid == 0u,
	      "the far end's word on whether its counter survived is held");

	/* A key this build does not know is counted and skipped, and the
	 * known keys beside it still read. This is the property the format
	 * was chosen for. */
	CHECK(links_absorb(&peer, "epoch 9\nsomething_newer 4\n", 26u) == 1,
	      "a package with an unknown key is still absorbed");
	CHECK(peer.unknown_keys == 1u && peer.epoch == 9u,
	      "the unknown key is counted and the known one read");

	/* A known key whose value cannot be read must not read as zero. */
	number = peer.rate_bps;
	CHECK(links_absorb(&peer, "rate_bps fast\n", 14u) == 0,
	      "a package with no epoch is not a restart");
	CHECK(peer.rate_bps == number,
	      "an unreadable value leaves the held one alone");
	CHECK(peer.malformed == 1u,
	      "an unreadable value for a known key is counted malformed");

	CHECK(links_absorb(&peer, "crc_policy ignored\n", 19u) == 0 &&
	      peer.have_crc_policy &&
	      strcmp(peer.crc_policy, "ignored") == 0,
	      "a text value is copied and terminated");

	return fails;
}
