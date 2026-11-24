/*
 * linkframe - implementation. See linkframe.h for the format and the rules.
 *
 * SPDX-License-Identifier: MIT
 */

#include "linkframe.h"

#include <string.h>

/* ---------------------------------------------------------------- checksum */

uint16_t linkf_crc16_update(uint16_t crc, const uint8_t *data, size_t len)
{
	size_t i;
	int bit;

	if (data == NULL) {
		return crc;
	}

	for (i = 0; i < len; i++) {
		crc ^= (uint16_t)((uint16_t)data[i] << 8);
		for (bit = 0; bit < 8; bit++) {
			if (crc & 0x8000u) {
				crc = (uint16_t)((uint16_t)(crc << 1) ^ 0x1021u);
			} else {
				crc = (uint16_t)(crc << 1);
			}
		}
	}
	return crc;
}

uint16_t linkf_crc16(const uint8_t *data, size_t len)
{
	return linkf_crc16_update(0xFFFFu, data, len);
}

/* ------------------------------------------------------------------ encode */

size_t linkf_encoded_size(size_t payload_len)
{
	if (payload_len <= LINKF_SHORT_MAX) {
		return LINKF_OVERHEAD_SHORT + payload_len;
	}
	return LINKF_OVERHEAD_EXT + payload_len;
}

int linkf_encode(uint8_t type, const void *payload, size_t payload_len,
                 uint8_t *out, size_t out_cap, size_t *out_len)
{
	const uint8_t *p = (const uint8_t *)payload;
	size_t need;
	size_t n = 0;
	uint16_t crc;

	if (out == NULL) {
		return LINKF_E_ARG;
	}
	if (payload_len > 0u && p == NULL) {
		return LINKF_E_ARG;
	}
	/* A length that cannot be legal is an error, NOT something to clamp.
	 * Clamping would put a shorter payload on the wire with a length field
	 * agreeing with it and a correct check field, so the receiver accepts
	 * a well-formed frame carrying truncated data and has no way to know
	 * the sender meant to say more. The sender's own call returned
	 * success. Nobody on either end can detect it. */
	if (payload_len > LINKF_MAX_PAYLOAD) {
		return LINKF_E_TOO_LONG;
	}

	need = linkf_encoded_size(payload_len);
	if (out_cap < need) {
		return LINKF_E_NO_ROOM;
	}

	out[n++] = LINKF_SYNC0;
	out[n++] = LINKF_SYNC1;

	/* The checksum starts at the type byte: the synchronization bytes are
	 * fixed and so carry nothing worth protecting. */
	crc = 0xFFFFu;

	out[n++] = type;
	if (payload_len <= LINKF_SHORT_MAX) {
		out[n++] = (uint8_t)payload_len;
	} else {
		out[n++] = (uint8_t)LINKF_LEN_ESCAPE;
		out[n++] = (uint8_t)(payload_len & 0xFFu);
		out[n++] = (uint8_t)((payload_len >> 8) & 0xFFu);
	}
	/* Over the type and the length field exactly as transmitted. */
	crc = linkf_crc16_update(crc, &out[2], n - 2u);

	if (payload_len > 0u) {
		memcpy(&out[n], p, payload_len);
		crc = linkf_crc16_update(crc, &out[n], payload_len);
		n += payload_len;
	}

	out[n++] = (uint8_t)(crc & 0xFFu);
	out[n++] = (uint8_t)((crc >> 8) & 0xFFu);

	if (out_len != NULL) {
		*out_len = n;
	}
	return LINKF_OK;
}

/* ------------------------------------------------------------------ decode */

int linkf_rx_init(struct linkf_rx *rx, uint8_t *buf, size_t cap,
                  linkf_frame_fn cb, void *ctx)
{
	if (rx == NULL || buf == NULL) {
		return LINKF_E_ARG;
	}
	/* The parser holds one whole frame before delivering it, so a smaller
	 * buffer would make the largest legal frame undeliverable - and it
	 * would do so only when one eventually arrived. Refuse at init. */
	if (cap < LINKF_MAX_FRAME) {
		return LINKF_E_NO_ROOM;
	}

	memset(rx, 0, sizeof(*rx));
	rx->buf = buf;
	rx->cap = cap;
	rx->len = 0;
	rx->cb = cb;
	rx->ctx = ctx;
	return LINKF_OK;
}

/* Drop the first n bytes, keeping the rest. Used for both the one-byte
 * resynchronization shift and for consuming a delivered frame. */
static void consume(struct linkf_rx *rx, size_t n)
{
	if (n >= rx->len) {
		rx->len = 0;
		return;
	}
	memmove(rx->buf, rx->buf + n, rx->len - n);
	rx->len -= n;
}

/*
 * Try to parse one frame from the front of the buffer.
 *
 * Returns the number of bytes consumed, or 0 when more data is needed. The
 * caller loops until this returns 0.
 */
static size_t parse_front(struct linkf_rx *rx)
{
	size_t hdr;
	size_t total;
	uint32_t payload_len;
	uint16_t want;
	uint16_t got;
	const uint8_t *b = rx->buf;

	if (rx->len < 2u) {
		return 0;
	}

	/* Not a frame start. Advance ONE byte: a real frame may begin inside
	 * what we are looking at, and flushing would lose it. */
	if (b[0] != LINKF_SYNC0 || b[1] != LINKF_SYNC1) {
		rx->stats.resyncs++;
		consume(rx, 1);
		return (size_t)1u; /* progress was made; keep going */
	}

	if (rx->len < 4u) {
		return 0;  /* need type and at least the short length */
	}

	if (b[3] != LINKF_LEN_ESCAPE) {
		payload_len = b[3];
		hdr = 4u;
	} else {
		if (rx->len < 6u) {
			return 0;  /* need the 16-bit length */
		}
		payload_len = (uint32_t)b[4] | ((uint32_t)b[5] << 8);
		hdr = 6u;

		/* An extended length that could have been short is malformed:
		 * one length must have exactly one encoding, or the checksum
		 * covers a field two senders disagree about. */
		if (payload_len <= LINKF_SHORT_MAX) {
			rx->stats.bad_length++;
			rx->stats.resyncs++;
			consume(rx, 1);
			return (size_t)1u;
		}
	}

	if (payload_len > LINKF_MAX_PAYLOAD) {
		rx->stats.bad_length++;
		rx->stats.resyncs++;
		consume(rx, 1);
		return (size_t)1u;
	}

	total = hdr + payload_len + 2u;
	if (rx->len < total) {
		return 0;  /* the rest has not arrived yet */
	}

	want = linkf_crc16(&b[2], hdr - 2u + payload_len);
	got = (uint16_t)((uint16_t)b[total - 2u] | ((uint16_t)b[total - 1u] << 8));

	if (want != got) {
		/* Shift one, do not flush: these bytes were not a frame, but a
		 * frame may start one byte further in. */
		rx->stats.crc_errors++;
		rx->stats.resyncs++;
		consume(rx, 1);
		return (size_t)1u;
	}

	rx->stats.frames++;
	if (rx->cb != NULL) {
		if (rx->cb(rx->ctx, b[2], &b[hdr], (uint16_t)payload_len) == 0) {
			/* The callback did not recognize the type. Counted, so
			 * that "we are ignoring something" is visible rather
			 * than looking like silence. */
			rx->stats.unknown_type++;
		}
	} else {
		rx->stats.unknown_type++;
	}

	consume(rx, total);
	return total;
}

void linkf_rx_feed(struct linkf_rx *rx, const uint8_t *data, size_t len)
{
	size_t i;

	if (rx == NULL || rx->buf == NULL) {
		return;
	}

	for (i = 0; i < len; i++) {
		if (rx->len == rx->cap) {
			/* The buffer is full and the front still does not hold
			 * a complete valid frame, so the front cannot be one.
			 * Shift by one rather than flushing, for the same
			 * reason as every other rejection here. */
			rx->stats.resyncs++;
			consume(rx, 1);
		}
		rx->buf[rx->len++] = data[i];

		while (parse_front(rx) != 0u) {
			/* keep going while progress is being made */
		}
	}
}

void linkf_rx_idle(struct linkf_rx *rx)
{
	if (rx == NULL) {
		return;
	}
	if (rx->len == 0u) {
		return;
	}

	/* The ONE case where held bytes are discarded instead of shifted. The
	 * sender stopped mid-frame, so what is held is stale by definition and
	 * keeping it only delays the next good frame. */
	rx->stats.timeouts++;
	rx->stats.dropped_bytes += (uint32_t)rx->len;
	rx->len = 0;
}
