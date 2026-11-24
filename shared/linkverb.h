/*
 * linkverb - a table of the things this device will do when asked.
 *
 * SPDX-License-Identifier: MIT
 *
 * A TABLE, NOT A CHAIN OF COMPARISONS, and the authorization requirement is
 * declared IN THE SAME PLACE as the verb. That is the structural answer to a
 * defect this bench has shipped twice: when registration is written
 * individually, per call site, the one that forgets the check is the one
 * written individually. Here a verb cannot be added without its requirement
 * being stated, because they are fields of the same row.
 *
 * WHAT RIDES ON WHAT. Frames come from linkframe, which has already proved
 * the bytes are intact and the boundaries are right. This layer only decides
 * what a verified frame MEANS. Keeping those apart is why the framing could
 * be tested to destruction without knowing a single verb.
 *
 * THE REQUEST AND REPLY SHAPE
 *
 *   request   frame type LINKV_T_REQUEST
 *             payload: verb(1) seq(1) args...
 *   reply     frame type LINKV_T_REPLY
 *             payload: verb(1) seq(1) status(1) data...
 *
 * The sequence byte is echoed, not interpreted. A caller that wants to match
 * replies to requests can; one that does not can ignore it. It is one byte
 * and it costs nothing, whereas adding it later would be a format change.
 *
 * STATUS IS A SENTENCE WHERE IT CAN BE. A refusal carries a reason in its
 * data, because "refused" alone sends the next reader to the source code.
 */

#ifndef LINKVERB_H
#define LINKVERB_H

#include <stddef.h>
#include <stdint.h>

#include "linkframe.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Frame types this layer claims. They sit in the host-to-device and
 * device-to-host ranges defined in docs/PROTOCOL.md. */
#define LINKV_T_REQUEST  0x83u
#define LINKV_T_REPLY    0x04u

/* Verb identifiers. WHOAMI is 0x01 and is the only one guaranteed to exist at
 * every version of this protocol - it is how a host finds out what the rest
 * of the numbers mean. */
#define LINKV_V_WHOAMI   0x01u

/* Status byte in a reply. */
#define LINKV_S_OK          0x00u
#define LINKV_S_UNKNOWN     0x01u  /* no such verb on this build */
#define LINKV_S_DENIED      0x02u  /* recognized, but not authorized */
#define LINKV_S_BAD_ARGS    0x03u
#define LINKV_S_TOO_BIG     0x04u  /* the answer will not fit one frame */
#define LINKV_S_FAILED      0x05u  /* the verb ran and could not comply */

/* Does a verb require the caller to be authorized? Declared per row, beside
 * the verb, for the reason in the header comment. */
enum linkv_auth {
	LINKV_OPEN = 0,   /* anyone may ask; the answer discloses nothing */
	LINKV_AUTH = 1    /* must be authorized */
};

/*
 * A verb's implementation.
 *
 * Writes its answer into out[0 .. out_cap-1] and sets *out_len. Returns a
 * LINKV_S_* status. Returning anything other than OK means out is a reason
 * string rather than data, which is why a refusal is readable.
 */
typedef uint8_t (*linkv_fn)(void *ctx,
                            const uint8_t *args, uint16_t args_len,
                            uint8_t *out, size_t out_cap, size_t *out_len);

struct linkv_row {
	uint8_t verb;
	enum linkv_auth auth;
	const char *name;     /* for diagnostics; never parsed */
	linkv_fn fn;
};

struct linkv_table {
	const struct linkv_row *rows;
	size_t count;

	/*
	 * Is the caller currently authorized? Supplied by the application
	 * because this layer has no opinion about what authorization means on
	 * a given transport.
	 *
	 * A NULL hook means NOTHING is authorized, so every LINKV_AUTH verb is
	 * refused. That is deliberate: the fail-safe direction for a missing
	 * authorization check is to deny, not to allow. A build that forgot to
	 * wire this up refuses loudly instead of serving everything.
	 */
	int (*authorized)(void *ctx);
	void *ctx;
};

struct linkv_counters {
	uint32_t requests;
	uint32_t replies;
	uint32_t unknown_verb;
	uint32_t denied;
	uint32_t bad_args;
	uint32_t too_big;
};

/*
 * Handle one verified frame.
 *
 * Returns 1 if this layer claimed the frame type, 0 if it did not - which is
 * exactly the contract linkframe's callback wants, so this can be wired
 * straight in. A frame type that is not ours is left for someone else and
 * counted as unknown by the framer, not swallowed here.
 *
 * Any reply is written through send(), which the application supplies because
 * only it knows how bytes leave this core.
 */
int linkv_handle(const struct linkv_table *table,
                 struct linkv_counters *counters,
                 uint8_t frame_type, const uint8_t *payload, uint16_t len,
                 void (*send)(void *ctx, const uint8_t *data, size_t n),
                 void *send_ctx,
                 uint8_t *scratch, size_t scratch_cap);

/* Look a verb up, for diagnostics and for tests. NULL when absent. */
const struct linkv_row *linkv_find(const struct linkv_table *table, uint8_t verb);

/* Exercises dispatch, refusal and the authorization default. Returns the
 * number of failures, so zero is a pass. */
int linkv_selftest(void);
extern const char *linkv_selftest_failed_case;

#ifdef __cplusplus
}
#endif

#endif /* LINKVERB_H */
