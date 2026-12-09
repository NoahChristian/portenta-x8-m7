/*
 * tenant - the fast path: streams written straight into each exchange.
 *
 * SPDX-License-Identifier: MIT
 *
 * A tenant on this path is two functions in the table in tenant.c. The
 * exchange builder calls every `drain` after verb replies, peripheral answers
 * and the return-path generator have taken their room, and the request line
 * stays asserted while any `pending` is true. docs/TENANT.md is the guide;
 * m7/src/adcdual.c is the worked example.
 */
#ifndef TENANT_H
#define TENANT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "x8h7.h"

/* Every chunk on the fast path opens with this byte and a kind byte. A link
 * frame opens with 0xA5, so a reader tells the two apart at a boundary. */
#define TENANT_CHUNK_MAGIC  0xADu
#define TENANT_CHUNK_HDR    8u

/*
 * Kind bytes, two per tenant: one for a clean chunk, one for a chunk the
 * producer may have overwritten while it was copied. Take the next free pair
 * and add it here, so no two tenants share one.
 *
 *   0xC2 0xC3   adcdual
 *   0xC4 0xC5   free
 */

struct tenant_stream {
	const char *name;
	/* True while data waits. Called with interrupts enabled or held off;
	 * it must not block. */
	bool (*pending)(void);
	/* Add chunks to the superframe being built, up to x8h7_room(b).
	 * Called with the builder's spinlock held, so interrupts are off:
	 * copy and return, never wait. */
	void (*drain)(struct x8h7_builder *b);
};

extern const struct tenant_stream tenant_streams[];
extern const size_t tenant_stream_count;

/* Drain every stream, in table order. */
void tenant_drain_all(struct x8h7_builder *b);

/* True when any stream has data waiting. */
bool tenant_any_pending(void);

#endif /* TENANT_H */
