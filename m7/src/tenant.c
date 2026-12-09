/*
 * tenant - the table of fast-path streams. See tenant.h and docs/TENANT.md.
 *
 * SPDX-License-Identifier: MIT
 */
#include <zephyr/sys/util.h>

#include "tenant.h"
#include "adcdual.h"

/* Adding a stream is one row. Earlier rows take the room first. */
const struct tenant_stream tenant_streams[] = {
	{ "adcdual", adcdual_pending, adcdual_drain },
};

const size_t tenant_stream_count = ARRAY_SIZE(tenant_streams);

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
