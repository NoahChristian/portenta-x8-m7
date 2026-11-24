/*
 * linkverb - implementation. See linkverb.h for the shape and the reasoning.
 *
 * SPDX-License-Identifier: MIT
 */

#include "linkverb.h"

#include <string.h>

const struct linkv_row *linkv_find(const struct linkv_table *table, uint8_t verb)
{
	size_t i;

	if (table == NULL || table->rows == NULL) {
		return NULL;
	}
	for (i = 0; i < table->count; i++) {
		if (table->rows[i].verb == verb) {
			return &table->rows[i];
		}
	}
	return NULL;
}

/* Build and send one reply frame. */
static void reply(const struct linkv_table *table,
                  struct linkv_counters *counters,
                  uint8_t verb, uint8_t seq, uint8_t status,
                  const uint8_t *data, size_t data_len,
                  void (*send)(void *ctx, const uint8_t *data, size_t n),
                  void *send_ctx,
                  uint8_t *scratch, size_t scratch_cap)
{
	static uint8_t payload[LINKF_MAX_PAYLOAD];
	size_t n;

	(void)table;

	if (send == NULL) {
		return;
	}
	if (data_len > sizeof(payload) - 3u) {
		/* The answer does not fit. Say so rather than sending a
		 * truncated one that looks complete. */
		status = LINKV_S_TOO_BIG;
		data = NULL;
		data_len = 0;
		if (counters != NULL) {
			counters->too_big++;
		}
	}

	payload[0] = verb;
	payload[1] = seq;
	payload[2] = status;
	if (data_len > 0u && data != NULL) {
		memcpy(&payload[3], data, data_len);
	}

	if (linkf_encode(LINKV_T_REPLY, payload, data_len + 3u,
	                 scratch, scratch_cap, &n) != LINKF_OK) {
		return;
	}
	if (counters != NULL) {
		counters->replies++;
	}
	send(send_ctx, scratch, n);
}

int linkv_handle(const struct linkv_table *table,
                 struct linkv_counters *counters,
                 uint8_t frame_type, const uint8_t *payload, uint16_t len,
                 void (*send)(void *ctx, const uint8_t *data, size_t n),
                 void *send_ctx,
                 uint8_t *scratch, size_t scratch_cap)
{
	static uint8_t out[LINKF_MAX_PAYLOAD];
	const struct linkv_row *row;
	uint8_t verb;
	uint8_t seq;
	uint8_t status;
	size_t out_len = 0;

	/* Not our frame type. Say so, so the framer counts it rather than
	 * this layer silently absorbing somebody else's message. */
	if (frame_type != LINKV_T_REQUEST) {
		return 0;
	}
	if (table == NULL) {
		return 0;
	}

	if (counters != NULL) {
		counters->requests++;
	}

	/* A request needs at least a verb and a sequence byte. */
	if (len < 2u || payload == NULL) {
		if (counters != NULL) {
			counters->bad_args++;
		}
		/* No sequence byte to echo, so echo zero. The status still
		 * tells the caller what was wrong. */
		reply(table, counters, 0x00u, 0x00u, LINKV_S_BAD_ARGS,
		      (const uint8_t *)"request too short", 17u,
		      send, send_ctx, scratch, scratch_cap);
		return 1;
	}

	verb = payload[0];
	seq = payload[1];

	row = linkv_find(table, verb);
	if (row == NULL) {
		if (counters != NULL) {
			counters->unknown_verb++;
		}
		reply(table, counters, verb, seq, LINKV_S_UNKNOWN,
		      (const uint8_t *)"no such verb on this build", 26u,
		      send, send_ctx, scratch, scratch_cap);
		return 1;
	}

	/*
	 * AUTHORIZATION IS CHECKED BEFORE THE ARGUMENTS ARE LOOKED AT FOR
	 * MEANING. An unauthorized request must not reach a verb's parser, let
	 * alone whatever that parser controls.
	 *
	 * A missing hook denies. The fail-safe direction for an authorization
	 * check nobody wired up is to refuse everything, not to serve it.
	 */
	if (row->auth == LINKV_AUTH) {
		if (table->authorized == NULL || table->authorized(table->ctx) == 0) {
			if (counters != NULL) {
				counters->denied++;
			}
			reply(table, counters, verb, seq, LINKV_S_DENIED,
			      (const uint8_t *)"not authorized", 14u,
			      send, send_ctx, scratch, scratch_cap);
			return 1;
		}
	}

	if (row->fn == NULL) {
		reply(table, counters, verb, seq, LINKV_S_FAILED,
		      (const uint8_t *)"verb has no implementation", 26u,
		      send, send_ctx, scratch, scratch_cap);
		return 1;
	}

	status = row->fn(table->ctx, &payload[2], (uint16_t)(len - 2u),
	                 out, sizeof(out), &out_len);
	if (status == LINKV_S_BAD_ARGS && counters != NULL) {
		counters->bad_args++;
	}
	reply(table, counters, verb, seq, status, out, out_len,
	      send, send_ctx, scratch, scratch_cap);
	return 1;
}
