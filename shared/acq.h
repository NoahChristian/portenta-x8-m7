/*
 * acq - the acquisition seam: blocks of samples, and what is true about them.
 *
 * SPDX-License-Identifier: MIT
 *
 * A block says enough about itself that a consumer never asks the producer.
 * 1. THE INTERVAL IS MEASURED, NOT NOMINAL: the span taken from a counter.
 * 2. A MISSING CONVERSION IS REPRESENTED, NOT SKIPPED: every position has a
 *    sample and a provenance flag, so consecutive samples are consecutive.
 * 3. AN IMPLAUSIBLE INTERVAL IS REJECTED, NOT SCALED: it is refused and its
 *    time added to a visible gap total.
 * 4. THE PRODUCER NEVER WAITS FOR THE CONSUMER: a depth-one slot overwrites
 *    and counts what it overwrote.
 * Anything with memory - a filter, an integrator, a running statistic - is
 * computed where the samples are produced; only its result crosses the slot.
 * No allocation, no clock, no input or output: time arrives as an argument.
 * See docs/notes/shared/acq.md, "The seam and its four invariants".
 */

#ifndef ACQ_H
#define ACQ_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * SIZED TO FIT ONE FRAME. The transport caps a payload at LINKF_MAX_PAYLOAD
 * (1016 bytes). A sample costs 4 bytes and a set costs 1 byte of provenance
 * on top of its samples, and the block header is 16:
 *
 *     16 + 192 x 4 + 48 x 1 = 832 bytes, inside 1016 with room to spare.
 *
 * THE BOUND IS ON SAMPLES, NOT ON CHANNELS TIMES SETS, so every block that
 * can be built fits one frame whatever its shape. Eight channels get 24
 * sets, four still get 48.
 * See docs/notes/shared/acq.md, "Block sizing".
 */
#define ACQ_MAX_CHANNELS 8u
#define ACQ_MAX_SETS     48u
#define ACQ_MAX_SAMPLES  192u

/* The most sets a block of `channels` can hold. */
#define ACQ_SETS_FOR(channels) \
	((uint16_t)((ACQ_MAX_SAMPLES / (channels)) < ACQ_MAX_SETS ? \
		    (ACQ_MAX_SAMPLES / (channels)) : ACQ_MAX_SETS))

/* One flag per SAMPLE SET, not per channel: the converter this is built for
 * samples all channels simultaneously, so a conversion is good or bad for the
 * whole set. A multiplexed front end would need per-channel flags and a
 * format change, which is why the reserved byte below exists. */
#define ACQ_F_GOOD     0x00u
#define ACQ_F_FILLED   0x01u  /* reconstructed, NOT acquired */
#define ACQ_F_CLIPPED  0x02u  /* at or beyond the converter's range */
#define ACQ_F_SUSPECT  0x04u  /* acquired, but the frame check failed */

struct acq_block {
	uint64_t t_start_us;   /* when the first set in this block was taken */
	uint32_t interval_us;  /* MEASURED span of the block; see invariant 1 */
	uint16_t sets;         /* sample sets held */
	uint8_t  channels;
	uint8_t  reserved;     /* zero; the escape hatch for a format change */
	int32_t  sample[ACQ_MAX_SAMPLES];
	uint8_t  flag[ACQ_MAX_SETS];
};

/* Counters a consumer can read to find out what it is not being told. */
struct acq_stats {
	uint32_t blocks;           /* closed and plausible */
	uint32_t rejected;         /* closed and refused on interval grounds */
	uint64_t gap_us;           /* time inside rejected blocks; see invariant 3 */
	uint32_t filled_sets;      /* positions represented but not acquired */
	uint32_t overwritten;      /* blocks a slow consumer never saw */
};

/* Bounds on a plausible block span. A block outside these is refused. */
struct acq_limits {
	uint32_t min_interval_us;
	uint32_t max_interval_us;
};

/* ------------------------------------------------------------------ block */

#define ACQ_OK            0
#define ACQ_E_ARG       (-1)
#define ACQ_E_FULL      (-2)
#define ACQ_E_INTERVAL  (-3)   /* refused: outside the plausible bounds */
#define ACQ_E_NO_ROOM   (-4)

/* Begin a block. channels must be 1..ACQ_MAX_CHANNELS. */
int acq_begin(struct acq_block *b, uint64_t t_start_us, uint8_t channels);

/*
 * Add one sample set. `values` holds `channels` samples; `flag` is its
 * provenance.
 *
 * There is no way to add a set WITHOUT a flag, on purpose. An interface that
 * let a caller omit provenance would be an interface whose callers omit it.
 */
int acq_push(struct acq_block *b, const int32_t *values, uint8_t flag);

/*
 * Close a block at t_end_us and judge it.
 *
 * Returns ACQ_OK and fills in the measured interval, or ACQ_E_INTERVAL when
 * the span is outside the limits - in which case the block is NOT usable and
 * its time has been added to stats->gap_us. The caller must not treat a
 * refused block as data.
 */
int acq_close(struct acq_block *b, uint64_t t_end_us,
              const struct acq_limits *limits, struct acq_stats *stats);

/* --------------------------------------------------------------- the wire */

/*
 * Serialize for the link. Little-endian throughout, matching the frame layer.
 *
 *   t_start_us  u64    interval_us u32    sets u16
 *   channels    u8     reserved    u8
 *   sample      i32 x (sets x channels), interleaved by set
 *   flag        u8  x sets
 */
size_t acq_encoded_size(const struct acq_block *b);
int acq_encode(const struct acq_block *b, uint8_t *out, size_t cap, size_t *len);
int acq_decode(struct acq_block *b, const uint8_t *in, size_t len);

/* ------------------------------------------------- the depth-one slot */

/*
 * One block, latest wins. See invariant 4.
 *
 * acq_slot_put NEVER FAILS and never waits. That is the contract: the
 * acquisition path must not be able to block on a consumer, so a put over an
 * unread block replaces it and increments a counter. Losing an intermediate
 * block and saying so is correct; stalling the converter is not.
 */
struct acq_slot {
	struct acq_block blk;
	int full;
	uint32_t overwritten;
};

void acq_slot_init(struct acq_slot *s);
void acq_slot_put(struct acq_slot *s, const struct acq_block *b);
int acq_slot_take(struct acq_slot *s, struct acq_block *out);

/* ------------------------------------------------------------ the source */

/*
 * What a converter looks like from above. A later project replaces the
 * implementation; nothing above this line changes.
 *
 * fill() returns the number of sets written, or a negative ACQ_E_*. It is
 * handed the block to fill rather than returning one, so the caller owns the
 * memory and this stays allocation-free.
 */
struct acq_source {
	const char *name;
	int (*start)(void *ctx);
	int (*fill)(void *ctx, struct acq_block *b, uint64_t now_us);
	void *ctx;
};

/*
 * A synthetic source, so everything above the seam can be exercised before a
 * converter exists - and afterwards, when a test needs a signal whose answer
 * is already known.
 *
 * It generates a triangle so that a consumer's arithmetic can be checked
 * against a closed form, and injects a filled set every `fill_every` sets
 * (0 to never) so the represented-not-skipped path is exercised by default
 * rather than only when something breaks.
 */
struct acq_synth_cfg {
	uint8_t channels;
	uint16_t sets_per_block;
	uint32_t period_sets;    /* triangle period, in sample sets */
	int32_t amplitude;
	uint16_t fill_every;     /* inject a FILLED set this often; 0 = never */
	uint32_t set_interval_us;
};

void acq_synth_init(struct acq_synth_cfg *cfg);
struct acq_source acq_synth_source(struct acq_synth_cfg *cfg);

int acq_selftest(void);
extern const char *acq_selftest_failed_case;

#ifdef __cplusplus
}
#endif

#endif /* ACQ_H */
