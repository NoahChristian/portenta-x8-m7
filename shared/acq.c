/*
 * acq - implementation. See acq.h for the invariants.
 *
 * SPDX-License-Identifier: MIT
 */

#include "acq.h"

#include <string.h>

#define HDR_BYTES 16u

/* ------------------------------------------------------------------ block */

int acq_begin(struct acq_block *b, uint64_t t_start_us, uint8_t channels)
{
	if (b == NULL || channels == 0u || channels > ACQ_MAX_CHANNELS) {
		return ACQ_E_ARG;
	}
	memset(b, 0, sizeof(*b));
	b->t_start_us = t_start_us;
	b->channels = channels;
	return ACQ_OK;
}

int acq_push(struct acq_block *b, const int32_t *values, uint8_t flag)
{
	size_t base;
	uint8_t c;

	if (b == NULL || values == NULL || b->channels == 0u) {
		return ACQ_E_ARG;
	}
	if (b->sets >= ACQ_MAX_SETS ||
	    ((size_t)b->sets + 1u) * (size_t)b->channels > ACQ_MAX_SAMPLES) {
		return ACQ_E_FULL;
	}

	base = (size_t)b->sets * (size_t)b->channels;
	for (c = 0; c < b->channels; c++) {
		b->sample[base + c] = values[c];
	}
	b->flag[b->sets] = flag;
	b->sets++;
	return ACQ_OK;
}

int acq_close(struct acq_block *b, uint64_t t_end_us,
              const struct acq_limits *limits, struct acq_stats *stats)
{
	uint64_t span;
	uint16_t i;

	if (b == NULL || limits == NULL) {
		return ACQ_E_ARG;
	}
	if (t_end_us < b->t_start_us) {
		/* Time went backwards. Refusing is the only honest answer: a
		 * negative span is not a small span. */
		if (stats != NULL) {
			stats->rejected++;
		}
		b->interval_us = 0;
		return ACQ_E_INTERVAL;
	}

	span = t_end_us - b->t_start_us;

	/*
	 * INVARIANT 3. Outside the bounds, the block is refused and its time
	 * is added to gap_us.
	 *
	 * Scaling it would invent samples at positions nothing was measured
	 * at. Dropping it quietly is the one that does real damage: a consumer
	 * integrating these blocks - energy, charge, a count of events - would
	 * produce a total short by whatever happened during the missing span,
	 * with nothing in its output saying so. The reader of that total sees
	 * a lower load, not an incomplete measurement, and has no way to tell
	 * the difference. gap_us is what lets them tell.
	 */
	if (span < (uint64_t)limits->min_interval_us ||
	    span > (uint64_t)limits->max_interval_us) {
		if (stats != NULL) {
			stats->rejected++;
			stats->gap_us += span;
		}
		b->interval_us = 0;
		return ACQ_E_INTERVAL;
	}

	/* INVARIANT 1. The span that happened, from a counter the caller read,
	 * never the span that was intended. */
	b->interval_us = (uint32_t)span;

	if (stats != NULL) {
		stats->blocks++;
		for (i = 0; i < b->sets; i++) {
			if ((b->flag[i] & ACQ_F_FILLED) != 0u) {
				stats->filled_sets++;
			}
		}
	}
	return ACQ_OK;
}

/* --------------------------------------------------------------- the wire */

static void put16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xFFu);
	p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xFFu);
	p[1] = (uint8_t)((v >> 8) & 0xFFu);
	p[2] = (uint8_t)((v >> 16) & 0xFFu);
	p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void put64(uint8_t *p, uint64_t v)
{
	put32(p, (uint32_t)(v & 0xFFFFFFFFu));
	put32(p + 4, (uint32_t)((v >> 32) & 0xFFFFFFFFu));
}

static uint16_t get16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t get32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t get64(const uint8_t *p)
{
	return (uint64_t)get32(p) | ((uint64_t)get32(p + 4) << 32);
}

size_t acq_encoded_size(const struct acq_block *b)
{
	if (b == NULL) {
		return 0;
	}
	return HDR_BYTES + ((size_t)b->sets * (size_t)b->channels * 4u)
	       + (size_t)b->sets;
}

int acq_encode(const struct acq_block *b, uint8_t *out, size_t cap, size_t *len)
{
	size_t need;
	size_t n = 0;
	size_t count;
	size_t i;

	if (b == NULL || out == NULL) {
		return ACQ_E_ARG;
	}
	need = acq_encoded_size(b);
	if (cap < need) {
		return ACQ_E_NO_ROOM;
	}

	put64(&out[0], b->t_start_us);
	put32(&out[8], b->interval_us);
	put16(&out[12], b->sets);
	out[14] = b->channels;
	out[15] = 0u;            /* reserved, written zero rather than left */
	n = HDR_BYTES;

	count = (size_t)b->sets * (size_t)b->channels;
	for (i = 0; i < count; i++) {
		put32(&out[n], (uint32_t)b->sample[i]);
		n += 4u;
	}
	for (i = 0; i < (size_t)b->sets; i++) {
		out[n++] = b->flag[i];
	}

	if (len != NULL) {
		*len = n;
	}
	return ACQ_OK;
}

int acq_decode(struct acq_block *b, const uint8_t *in, size_t len)
{
	uint16_t sets;
	uint8_t channels;
	size_t need;
	size_t count;
	size_t i;
	size_t n;

	if (b == NULL || in == NULL || len < HDR_BYTES) {
		return ACQ_E_ARG;
	}

	sets = get16(&in[12]);
	channels = in[14];

	/*
	 * EVERY FIELD HERE IS INPUT, INCLUDING THE COUNTS. A block arrives
	 * over a link from something that may be a different version, so the
	 * counts are checked against what this build can hold BEFORE they are
	 * used to index anything. A length trusted without a bound is not a
	 * length, it is an instruction.
	 */
	if (channels == 0u || channels > ACQ_MAX_CHANNELS) {
		return ACQ_E_ARG;
	}
	if (sets > ACQ_MAX_SETS ||
	    (size_t)sets * (size_t)channels > ACQ_MAX_SAMPLES) {
		return ACQ_E_ARG;
	}
	need =HDR_BYTES + ((size_t)sets * (size_t)channels * 4u) + (size_t)sets;
	if (len < need) {
		return ACQ_E_ARG;
	}

	memset(b, 0, sizeof(*b));
	b->t_start_us = get64(&in[0]);
	b->interval_us = get32(&in[8]);
	b->sets = sets;
	b->channels = channels;
	b->reserved = in[15];

	n = HDR_BYTES;
	count = (size_t)sets * (size_t)channels;
	for (i = 0; i < count; i++) {
		b->sample[i] = (int32_t)get32(&in[n]);
		n += 4u;
	}
	for (i = 0; i < (size_t)sets; i++) {
		b->flag[i] = in[n++];
	}
	return ACQ_OK;
}

/* ------------------------------------------------------- the depth-one slot */

void acq_slot_init(struct acq_slot *s)
{
	if (s != NULL) {
		memset(s, 0, sizeof(*s));
	}
}

void acq_slot_put(struct acq_slot *s, const struct acq_block *b)
{
	if (s == NULL || b == NULL) {
		return;
	}
	/*
	 * INVARIANT 4. Never fails, never waits.
	 *
	 * The asymmetry is the argument. Blocking here would stall the thread
	 * reading the converter, so the converter's own buffer overruns and
	 * samples are lost AT THE SOURCE - unrecoverably, and the timestamps
	 * of everything after shift by however long the consumer took.
	 * Overwriting loses one already-captured block instead, which the
	 * counter below reports and a consumer can account for.
	 */
	if (s->full) {
		s->overwritten++;
	}
	s->blk = *b;
	s->full = 1;
}

int acq_slot_take(struct acq_slot *s, struct acq_block *out)
{
	if (s == NULL || out == NULL || !s->full) {
		return 0;
	}
	*out = s->blk;
	s->full = 0;
	return 1;
}
