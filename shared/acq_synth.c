/*
 * acq_synth - a source with no hardware behind it.
 *
 * SPDX-License-Identifier: MIT
 *
 * WHY A SYNTHETIC SOURCE IS NOT A STOPGAP. It exists so everything above the
 * seam can be exercised before a converter is built, which is why it is here
 * now. But it keeps earning its place afterwards, for two reasons a real
 * converter cannot provide:
 *
 *   A KNOWN ANSWER. The signal is a triangle with an exact closed form, so a
 *   consumer's arithmetic can be checked against what the result must be
 *   rather than against what it produced last time. A real front end gives
 *   you numbers nobody can independently confirm.
 *
 *   THE AWKWARD PATH, BY DEFAULT. It injects a reconstructed sample set at a
 *   configurable rate, so the represented-not-skipped path is traveled on
 *   every run. A real converter produces gaps only when something is wrong,
 *   which means the code handling them is never exercised until the day it
 *   matters.
 *
 * A triangle rather than a sine on purpose: no floating point, no table, and
 * the value at any index can be checked by hand.
 */

#include "acq.h"

#include <string.h>

struct synth_state {
	struct acq_synth_cfg cfg;
	uint32_t index;        /* sample sets produced since start */
	int started;
};

/* One triangle period: rises to +amplitude, falls to -amplitude, returns. */
static int32_t triangle(uint32_t index, uint32_t period, int32_t amp)
{
	uint32_t pos;
	uint32_t quarter;
	int32_t v;

	if (period == 0u) {
		return 0;
	}
	pos = index % period;
	quarter = period / 4u;
	if (quarter == 0u) {
		return 0;
	}

	if (pos < quarter) {
		/* 0 -> +amp */
		v = (int32_t)((int64_t)amp * (int64_t)pos / (int64_t)quarter);
	} else if (pos < 3u * quarter) {
		/* +amp -> -amp */
		v = (int32_t)(amp - (int32_t)((int64_t)2 * amp *
		     (int64_t)(pos - quarter) / (int64_t)(2u * quarter)));
	} else {
		/* -amp -> 0 */
		v = (int32_t)(-amp + (int32_t)((int64_t)amp *
		     (int64_t)(pos - 3u * quarter) / (int64_t)quarter));
	}
	return v;
}

static struct synth_state s_state;

void acq_synth_init(struct acq_synth_cfg *cfg)
{
	if (cfg == NULL) {
		return;
	}
	memset(&s_state, 0, sizeof(s_state));
	s_state.cfg = *cfg;
	if (s_state.cfg.channels == 0u || s_state.cfg.channels > ACQ_MAX_CHANNELS) {
		s_state.cfg.channels = 1u;
	}
	if (s_state.cfg.sets_per_block == 0u ||
	    s_state.cfg.sets_per_block > ACQ_SETS_FOR(s_state.cfg.channels)) {
		s_state.cfg.sets_per_block = ACQ_SETS_FOR(s_state.cfg.channels);
	}
	if (s_state.cfg.period_sets < 4u) {
		s_state.cfg.period_sets = 4u;
	}
	if (s_state.cfg.set_interval_us == 0u) {
		s_state.cfg.set_interval_us = 250u;  /* 4 kSPS */
	}
}

static int synth_start(void *ctx)
{
	(void)ctx;
	s_state.index = 0;
	s_state.started = 1;
	return ACQ_OK;
}

static int synth_fill(void *ctx, struct acq_block *b, uint64_t now_us)
{
	int32_t values[ACQ_MAX_CHANNELS];
	uint16_t i;
	uint8_t c;
	uint8_t flag;
	int rc;

	(void)ctx;

	if (!s_state.started) {
		return ACQ_E_ARG;
	}

	rc = acq_begin(b, now_us, s_state.cfg.channels);
	if (rc != ACQ_OK) {
		return rc;
	}

	for (i = 0; i < s_state.cfg.sets_per_block; i++) {
		for (c = 0; c < s_state.cfg.channels; c++) {
			/* Each channel is the same triangle, offset by a
			 * quarter period per channel, so a consumer mixing
			 * channels up produces a visibly wrong answer rather
			 * than a plausible one. */
			values[c] = triangle(s_state.index +
			                     (uint32_t)c * (s_state.cfg.period_sets / 4u),
			                     s_state.cfg.period_sets,
			                     s_state.cfg.amplitude);
		}

		/*
		 * A reconstructed set, on schedule. The position is still
		 * occupied and the value is still the one the signal should
		 * have had - what differs is that the flag says nobody
		 * measured it. That is invariant 2: represented, not skipped.
		 */
		flag = ACQ_F_GOOD;
		if (s_state.cfg.fill_every != 0u &&
		    (s_state.index % s_state.cfg.fill_every) == 0u &&
		    s_state.index != 0u) {
			flag = ACQ_F_FILLED;
		}

		rc = acq_push(b, values, flag);
		if (rc != ACQ_OK) {
			return rc;
		}
		s_state.index++;
	}

	return (int)b->sets;
}

struct acq_source acq_synth_source(struct acq_synth_cfg *cfg)
{
	struct acq_source src;

	acq_synth_init(cfg);
	src.name = "synthetic triangle";
	src.start = synth_start;
	src.fill = synth_fill;
	src.ctx = NULL;
	return src;
}
