/*
 * x8h7 - implementation. See x8h7.h for the format and where it came from.
 *
 * SPDX-License-Identifier: MIT
 */

#include "x8h7.h"

#include <string.h>

static void put16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xFFu);
	p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static uint16_t get16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

void x8h7_write_header(uint8_t *hdr, uint16_t size)
{
	if (hdr == NULL) {
		return;
	}
	put16(&hdr[0], size);
	put16(&hdr[2], (uint16_t)(size ^ X8H7_CHECK_XOR));
}

/* --------------------------------------------------------------- building */

int x8h7_begin(struct x8h7_builder *b, uint8_t *buf, size_t cap)
{
	if (b == NULL || buf == NULL) {
		return X8H7_E_ARG;
	}
	if (cap < X8H7_HDR_BYTES) {
		return X8H7_E_NO_ROOM;
	}
	b->buf = buf;
	b->cap = cap;
	b->len = X8H7_HDR_BYTES;   /* reserved; written by finish() */
	b->overflowed = 0;
	b->seq_end = 0u;
	memset(buf, 0, X8H7_HDR_BYTES);
	return X8H7_OK;
}

int x8h7_add(struct x8h7_builder *b, uint8_t peripheral, uint8_t opcode,
             const void *data, uint16_t len)
{
	size_t need;

	if (b == NULL || b->buf == NULL) {
		return X8H7_E_ARG;
	}
	if (len > 0u && data == NULL) {
		return X8H7_E_ARG;
	}

	need = X8H7_SUBHDR_BYTES + (size_t)len;

	/*
	 * Checked against what the other end accepts, not against the
	 * document's larger figure or against the room in the buffer. The
	 * driver's header check discards a superframe whose declared length is
	 * past X8H7_MAX_DECLARED, and it discards the whole thing - so every
	 * subframe inside a frame four bytes too long goes undelivered. The
	 * sender has to be the one that refuses.
	 */
	if (b->len - X8H7_HDR_BYTES + need > X8H7_MAX_DECLARED ||
	    b->len + need > b->cap) {
		b->overflowed = 1;
		return X8H7_E_NO_ROOM;
	}

	b->buf[b->len++] = peripheral;
	b->buf[b->len++] = opcode;
	put16(&b->buf[b->len], len);
	b->len += 2u;
	if (len > 0u) {
		memcpy(&b->buf[b->len], data, len);
		b->len += len;
	}
	return X8H7_OK;
}

size_t x8h7_room(const struct x8h7_builder *b)
{
	size_t used;
	size_t limit;

	if (b == NULL || b->buf == NULL) {
		return 0u;
	}

	/* The same two limits add() applies, so a caller that asks and then
	 * adds that many bytes is never refused. */
	used = b->len - X8H7_HDR_BYTES;
	limit = X8H7_MAX_DECLARED;
	if (b->cap - X8H7_HDR_BYTES < limit) {
		limit = b->cap - X8H7_HDR_BYTES;
	}
	if (used + X8H7_SUBHDR_BYTES >= limit) {
		return 0u;
	}
	return limit - used - X8H7_SUBHDR_BYTES;
}

int x8h7_finish(struct x8h7_builder *b, size_t *total)
{
	uint16_t payload;

	if (b == NULL || b->buf == NULL) {
		return X8H7_E_ARG;
	}
	/*
	 * An overflow earlier means this superframe is missing a subframe
	 * somebody asked for. Reporting it here, once, produces nothing -
	 * rather than a superframe that looks complete and is short whichever
	 * subframe happened not to fit.
	 */
	if (b->overflowed) {
		return X8H7_E_NO_ROOM;
	}

	/* A stamp with nothing after it is taken back out: an empty superframe
	 * repeated changes nothing, so it needs no number. */
	if (b->seq_end != 0u && b->len == b->seq_end) {
		b->len = X8H7_HDR_BYTES;
		b->seq_end = 0u;
	}

	payload = (uint16_t)(b->len - X8H7_HDR_BYTES);
	x8h7_write_header(b->buf, payload);
	if (total != NULL) {
		*total = b->len;
	}
	return X8H7_OK;
}

int x8h7_add_seq(struct x8h7_builder *b, uint8_t epoch, uint8_t seq)
{
	const uint8_t d[X8H7_SEQ_BYTES] = { epoch, seq };
	int rc;

	if (b == NULL || b->buf == NULL) {
		return X8H7_E_ARG;
	}
	/* First or not at all: the host looks for it at the start only. */
	if (b->len != X8H7_HDR_BYTES) {
		return X8H7_E_ARG;
	}
	rc = x8h7_add(b, X8H7_PERIPH_PROTOCOL, X8H7_OP_SEQ, d,
	              (uint16_t)X8H7_SEQ_BYTES);
	if (rc == X8H7_OK) {
		b->seq_end = b->len;
	}
	return rc;
}

int x8h7_add_tagged(struct x8h7_builder *b, uint8_t peripheral,
                    uint8_t opcode, const void *data, uint16_t len, int tag)
{
	uint8_t t;
	int rc;

	if (tag < 0) {
		return x8h7_add(b, peripheral, opcode, data, len);
	}
	if (tag > 0xFF) {
		return X8H7_E_ARG;
	}
	/* Room for the tag's byte, the second subframe header and the data,
	 * checked before either is added. */
	if (x8h7_room(b) < X8H7_TAG_BYTES + X8H7_SUBHDR_BYTES + (size_t)len) {
		return X8H7_E_NO_ROOM;
	}
	t = (uint8_t)tag;
	rc = x8h7_add(b, X8H7_PERIPH_PROTOCOL, X8H7_OP_TAG, &t,
	              (uint16_t)X8H7_TAG_BYTES);
	if (rc != X8H7_OK) {
		return rc;
	}
	return x8h7_add(b, peripheral, opcode, data, len);
}

int x8h7_stamped(const struct x8h7_builder *b)
{
	return (b != NULL && b->seq_end != 0u) ? 1 : 0;
}

/* ---------------------------------------------------------------- parsing */

int x8h7_parse_header(const uint8_t *hdr, uint16_t *size,
                      struct x8h7_stats *stats)
{
	uint16_t len;
	uint16_t check;

	if (hdr == NULL || size == NULL) {
		return X8H7_E_ARG;
	}

	len = get16(&hdr[0]);
	check = get16(&hdr[2]);

	/*
	 * The only integrity field in the whole protocol, and it protects the
	 * length alone. A length that passes this is still only a claim about
	 * what follows, which is why the payload walk below bounds every
	 * subframe against it rather than trusting the subframe sizes.
	 */
	if ((uint16_t)(len ^ X8H7_CHECK_XOR) != check) {
		if (stats != NULL) {
			stats->check_errors++;
		}
		return X8H7_E_CHECK;
	}
	/*
	 * BOUNDED AGAINST THE PAYLOAD REGION, NOT THE TRANSFER, and it used to
	 * be the transfer.
	 *
	 * This field declares the region - what follows the four-byte header
	 * and precedes the check word - so the largest value that can ever be
	 * legitimate is the largest region any build carries, which is the
	 * transferred ceiling less the header and the check. Bounding against
	 * the transferred length let through a declaration four words longer
	 * than the buffer behind it.
	 *
	 * AND BOUNDING AGAINST THE TRANSFER STOPPED BEING REACHABLE AT ALL
	 * when the ceiling became 65536. This field is 16 bits, so it cannot
	 * hold a value above 65535, and `len > 65536` is a comparison no input
	 * can satisfy - a check that can never fire, with a selftest asserting
	 * that it does. Against the region cap of 65528 the band 65529 through
	 * 65535 is both expressible and illegal, which is a real defense.
	 */
	if (len > X8H7_MAX_DECLARED) {
		if (stats != NULL) {
			stats->oversize++;
		}
		return X8H7_E_TOO_LONG;
	}

	*size = len;
	return X8H7_OK;
}

int x8h7_stock_valid(const uint8_t *frame, size_t len, uint16_t *size)
{
	uint16_t declared;
	uint16_t check;
	size_t i;

	if (frame == NULL || size == NULL || len < X8H7_HDR_BYTES) {
		return X8H7_E_ARG;
	}

	declared = get16(&frame[0]);
	check = get16(&frame[2]);

	/* The stock driver's idle frame is all zero, header included, where
	 * this project's empty frame carries the check 0x5555. Both are an
	 * empty frame. */
	if (!(declared == 0u && check == 0u) &&
	    (uint16_t)(declared ^ X8H7_CHECK_XOR) != check) {
		return X8H7_E_CHECK;
	}
	if (declared > X8H7_STOCK_MAX_DECLARED ||
	    (size_t)declared > len - X8H7_HDR_BYTES) {
		return X8H7_E_TOO_LONG;
	}
	if (x8h7_parse_payload(&frame[X8H7_HDR_BYTES], declared, NULL, NULL,
	                       NULL) != X8H7_OK) {
		return X8H7_E_MALFORMED;
	}
	/*
	 * THE ZERO TAIL, which is the test that matters. A format P exchange
	 * read as format S ends in its check word, which is zero only once in
	 * about 4 billion exchanges.
	 */
	for (i = X8H7_HDR_BYTES + (size_t)declared; i < len; i++) {
		if (frame[i] != 0u) {
			return X8H7_E_TAIL;
		}
	}

	*size = declared;
	return X8H7_OK;
}

int x8h7_parse_payload(const uint8_t *payload, uint16_t size,
                       x8h7_sub_fn cb, void *ctx, struct x8h7_stats *stats)
{
	uint16_t pos = 0;

	if (payload == NULL && size > 0u) {
		return X8H7_E_ARG;
	}
	if (stats != NULL) {
		stats->superframes++;
	}

	while (pos < size) {
		uint8_t periph;
		uint8_t opcode;
		uint16_t len;

		/* A subframe header must fit entirely inside what is left. */
		if ((uint16_t)(size - pos) < X8H7_SUBHDR_BYTES) {
			if (stats != NULL) {
				stats->malformed++;
			}
			return X8H7_E_MALFORMED;
		}

		periph = payload[pos];
		opcode = payload[pos + 1u];
		len = get16(&payload[pos + 2u]);
		pos += X8H7_SUBHDR_BYTES;

		/*
		 * The subframe's own length is checked against the remaining
		 * superframe BEFORE it is used. The superframe length came
		 * from a field with a checksum; these did not, so a subframe
		 * claiming more than is left would read past the buffer.
		 */
		if (len > (uint16_t)(size - pos)) {
			if (stats != NULL) {
				stats->malformed++;
			}
			return X8H7_E_MALFORMED;
		}

		if (stats != NULL) {
			stats->subframes++;
		}
		if (cb != NULL) {
			if (cb(ctx, periph, opcode, &payload[pos], len) == 0) {
				if (stats != NULL) {
					stats->unknown_periph++;
				}
			}
		} else if (stats != NULL) {
			stats->unknown_periph++;
		}

		pos += len;
	}

	return X8H7_OK;
}
