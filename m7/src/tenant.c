/*
 * tenant - the table of fast-path streams. See tenant.h and docs/TENANT.md.
 *
 * SPDX-License-Identifier: MIT
 */
#include <zephyr/sys/util.h>

#include "tenant.h"
#include "adcdual.h"
#include "periph.h"

/*
 * THE EIGHT ANALOG INPUTS, since 0.2.0. The source paces itself from a
 * periodic timer (m7/src/p_adc.c): 24 sets of eight inputs at 1 ms a set, so
 * a block spans 24 ms nominal. The bounds are half and four times that, wide
 * on purpose: they exist to catch a clock step or a stalled thread, not to
 * police scheduling jitter. A block outside them is refused and its time
 * counted as a gap. The synthetic source in shared/ is the one with a known
 * answer, for tests.
 */
const struct tenant_acq tenant_acq = {
	.source = p_adc_acq_source,
	.bounds = {
		.min_interval_us = 12000u,
		.max_interval_us = 96000u,
	},
};

/* Adding a stream is one row. Earlier rows take the room first. */
const struct tenant_stream tenant_streams[] = {
	{ "adcdual", adcdual_pending, adcdual_drain },
};

const size_t tenant_stream_count = ARRAY_SIZE(tenant_streams);

/*
 * EVERY KIND BYTE ONCE, CHECKED BY THE COMPILER. A reader tells streams apart
 * by this byte alone, so two tenants on one byte would have their chunks read
 * as one stream's. A duplicate case label is a compile error. Add both of a
 * new tenant's kinds here.
 */
static inline __unused void tenant_kinds_are_unique(uint8_t kind)
{
	switch (kind) {
	case ADCDUAL_KIND_CLEAN: case ADCDUAL_KIND_TORN:
		break;
	default:
		break;
	}
}

void tenant_drain_all(struct x8h7_builder *b)
{
	size_t i;

	for (i = 0u; i < tenant_stream_count; i++) {
		tenant_streams[i].drain(b);
	}
}

bool tenant_any_pending(void)
{
	size_t i;

	for (i = 0u; i < tenant_stream_count; i++) {
		if (tenant_streams[i].pending()) {
			return true;
		}
	}
	return false;
}
