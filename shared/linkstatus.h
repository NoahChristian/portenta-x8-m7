/*
 * linkstatus - the transport describing itself, in keys and values.
 *
 * SPDX-License-Identifier: MIT
 *
 * The problem this solves is that neither end of this link announces a
 * restart and neither end looks for one. Every reflash, module reload and
 * silent revert leaves the other end reasoning about an image that no longer
 * exists, and it has cost this project a day more than once: Linux holding a
 * negotiated exchange length and a half-finished handoff from a coprocessor
 * that had been replaced underneath it.
 *
 * Text, not a struct, and that is the whole design. A reader skips a key it
 * does not know, and a key that is absent means this end does not report
 * that - so a field can be added at either end without the other being
 * rebuilt. The alternative is a versioned binary layout with a table of
 * sentinel values meaning things, kept in step across two repositories under
 * two licenses, which is the arrangement that has to be got right twice
 * every time it changes.
 *
 * It costs about a hundred bytes once per restart. That is why a format this
 * verbose is affordable on a transport where the rest of the code counts
 * microseconds: the package is not in any loop. Anything that needs to be
 * read per exchange does not belong here.
 *
 * What it is not:
 *
 *   It is not `whoami`. That is an application verb inside the frame layer,
 *   and the Linux driver has no frame parser - it dispatches subframes to
 *   peripheral hooks. Reading `whoami` to configure the transport would mean
 *   userspace reading an application verb and writing a transport parameter
 *   back down, which is the application telling the transport how to behave.
 *
 *   It is not a request. Nothing here asks the far end to change anything.
 *   One side says what it is; the other adapts or does not.
 *
 * Platform-free standard C, like everything else in this directory: no
 * clock, no allocation, no input or output. The caller supplies the buffer.
 */

#ifndef LINKSTATUS_H
#define LINKSTATUS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * One package, with room to grow into. Six keys is about a hundred bytes;
 * the rest is headroom so that adding a key is never a size decision as
 * well as a protocol one.
 */
#define LINKS_MAX_PACKAGE 256u

/*
 * A key is a word and a value is a token. The limits exist so that a reader
 * can hold a value in a fixed array without deciding what to do about a
 * sender that declares a longer one - a line past either limit is counted
 * malformed and skipped, which is the same treatment as any other line this
 * end cannot read.
 */
#define LINKS_MAX_KEY   23u
#define LINKS_MAX_VALUE 47u

/*
 * The keys this build knows. Named here rather than spelled at each use so
 * that the writer and the reader cannot disagree by a letter - the kind of
 * difference that produces a package which parses cleanly and reports
 * nothing.
 *
 * A key absent from this list is not an error. `links_absorb` counts it, so
 * a far end sending something newer is visible rather than silently ignored.
 */
#define LINKS_KEY_EPOCH        "epoch"
#define LINKS_KEY_EPOCH_VALID  "epoch_valid"
#define LINKS_KEY_RATE_BPS     "rate_bps"
#define LINKS_KEY_RATE_GEN     "rate_gen"
#define LINKS_KEY_CRC_POLICY   "crc_policy"
#define LINKS_KEY_EXCHANGE_MAX "exchange_max"
/*
 * The length in force, beside the largest this end would accept. Both are
 * reported because the failure this link has actually suffered is the two
 * ends disagreeing about the negotiated length after one of them restarted,
 * and a reader cannot see that from the ceiling alone.
 */
#define LINKS_KEY_EXCHANGE_NOW "exchange_now"

#define LINKS_OK         0
#define LINKS_E_ARG    (-1)   /* a key or a value this format cannot carry */
#define LINKS_E_NO_ROOM (-2)

/* ---------------------------------------------------------------- writing */

struct links_builder {
	char *buf;
	size_t cap;
	size_t len;
	int overflowed;   /* a line did not fit; see links_finish */
};

void links_begin(struct links_builder *b, char *buf, size_t cap);

/*
 * Append `key value` and a newline.
 *
 * A value containing a newline or a non-printable byte is refused rather
 * than written, because a newline inside a value would split one key into
 * two and the second half would parse as a key the far end does not know -
 * which is the one failure this format is supposed to make impossible.
 */
int links_add(struct links_builder *b, const char *key, const char *value);
int links_add_u32(struct links_builder *b, const char *key, uint32_t value);

/*
 * The length, or a refusal if any earlier add did not fit.
 *
 * Reported once at the end rather than per add, for the same reason as the
 * superframe builder beside it: a package that overflowed produces nothing,
 * instead of one missing whichever key happened to be last.
 */
int links_finish(const struct links_builder *b, size_t *len);

/* ---------------------------------------------------------------- reading */

typedef void (*links_pair_fn)(void *ctx, const char *key, size_t key_len,
                              const char *value, size_t value_len);

/*
 * Walk every line, calling `fn` for each key and value. Returns the number
 * of lines that were not a key followed by a value, so a sender writing
 * something this end cannot read shows up as a number rather than as
 * silence. `fn` may be NULL, which counts without reporting.
 */
uint32_t links_walk(const char *buf, size_t len, links_pair_fn fn, void *ctx);

/*
 * Find one key. Returns 1 and points `value` into `buf` when present, 0 when
 * absent. The value is not copied and not terminated: it lives in the
 * caller's buffer, which on both ends of this link is a receive buffer that
 * the next exchange overwrites.
 */
int links_find(const char *buf, size_t len, const char *key,
               const char **value, size_t *value_len);

/* As above, for a decimal value. Returns 0 when the key is absent, and also
 * when it is present but not a decimal number this end can hold - a reader
 * that cannot read a value has not read it, whichever of the two it was. */
int links_find_u32(const char *buf, size_t len, const char *key,
                   uint32_t *out);

/* ------------------------------------------------- what a reader holds on to */

/*
 * The far end as this end last heard it.
 *
 * Every field has a `have_` flag because absent and zero are different
 * answers: a rate of zero would be a far end that can service nothing,
 * while an absent rate is one that has not measured yet - which is the
 * honest state of a coprocessor on its first exchange after boot, before
 * any traffic has crossed.
 */
struct links_peer {
	uint32_t epoch;
	uint32_t rate_bps;
	uint32_t rate_gen;
	uint32_t exchange_max;
	uint32_t exchange_now;
	char crc_policy[LINKS_MAX_VALUE + 1u];

	uint8_t have_epoch;
	uint8_t have_epoch_valid;
	uint8_t have_rate_bps;
	uint8_t have_rate_gen;
	uint8_t have_exchange_max;
	uint8_t have_exchange_now;
	uint8_t have_crc_policy;

	/*
	 * The far end's own word on whether its epoch survived. Zero means
	 * its counter restarted from one, so an epoch lower than the held one
	 * is explained rather than looking like a package arriving out of
	 * order.
	 */
	uint8_t epoch_valid;

	uint32_t packages;      /* absorbed, including the first */
	uint32_t epoch_changes; /* the count this whole thing exists for */
	uint32_t unknown_keys;  /* a far end newer than this build */
	uint32_t malformed;     /* lines that were not a key and a value */
};

/*
 * Apply a package. Returns 1 when the epoch in it differs from the one held
 * - the far end restarted and everything cached about it is void - and 0
 * otherwise, including when no epoch was reported at all.
 *
 * The first package absorbed counts as a change, because a reader that has
 * never heard an epoch has nothing valid to keep either.
 */
int links_absorb(struct links_peer *p, const char *buf, size_t len);

int links_selftest(void);
extern const char *links_selftest_failed_case;

#ifdef __cplusplus
}
#endif

#endif /* LINKSTATUS_H */
