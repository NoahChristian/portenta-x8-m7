/*
 * linkstatus - see linkstatus.h for what this is and why it is text.
 *
 * SPDX-License-Identifier: MIT
 *
 * Nothing here calls a clock, allocates, or reads anything. The two halves
 * are a builder that refuses what it cannot write and a reader that counts
 * what it cannot read, so neither end can produce a package that parses
 * cleanly and means nothing.
 */

#include "linkstatus.h"

#include <stdio.h>
#include <string.h>

/* A key is a lowercase word. Restricted on purpose: a key is compared byte
 * for byte at the far end, so a format that allowed case or punctuation
 * would let two spellings of one key both be legal and never match. */
static int key_ok(const char *key, size_t *len_out)
{
	size_t i;

	if (key == NULL) {
		return 0;
	}
	for (i = 0u; key[i] != '\0'; i++) {
		char c = key[i];

		if (i >= LINKS_MAX_KEY) {
			return 0;
		}
		if (i == 0u) {
			if (c < 'a' || c > 'z') {
				return 0;
			}
			continue;
		}
		if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
		    c == '_') {
			continue;
		}
		return 0;
	}
	if (i == 0u) {
		return 0;
	}
	*len_out = i;
	return 1;
}

/*
 * A value runs to the end of its line, so it may hold spaces - a version
 * string does. What it may not hold is a newline, which would split one key
 * into two and leave the second half parsing as a key the far end does not
 * know. Non-printable bytes are refused with it: they cannot be read back
 * out of a log, which is where these packages get looked at.
 */
static int value_ok(const char *value, size_t *len_out)
{
	size_t i;

	if (value == NULL) {
		return 0;
	}
	for (i = 0u; value[i] != '\0'; i++) {
		unsigned char c = (unsigned char)value[i];

		if (i >= LINKS_MAX_VALUE) {
			return 0;
		}
		if (c < 0x20u || c > 0x7Eu) {
			return 0;
		}
	}
	if (i == 0u) {
		return 0;
	}
	*len_out = i;
	return 1;
}

void links_begin(struct links_builder *b, char *buf, size_t cap)
{
	if (b == NULL) {
		return;
	}
	b->buf = buf;
	b->cap = (buf == NULL) ? 0u : cap;
	b->len = 0u;
	b->overflowed = 0;
}

int links_add(struct links_builder *b, const char *key, const char *value)
{
	size_t key_len;
	size_t value_len;
	size_t need;

	if (b == NULL || b->buf == NULL) {
		return LINKS_E_ARG;
	}
	if (!key_ok(key, &key_len) || !value_ok(value, &value_len)) {
		/*
		 * Not counted as an overflow, because it is not one: a key or
		 * value this builder refuses is a fault in the caller, and
		 * marking the package overflowed would report it as a size
		 * problem to whoever reads the refusal later.
		 */
		return LINKS_E_ARG;
	}

	need = key_len + 1u + value_len + 1u;
	if (b->len + need > b->cap) {
		b->overflowed = 1;
		return LINKS_E_NO_ROOM;
	}

	memcpy(&b->buf[b->len], key, key_len);
	b->len += key_len;
	b->buf[b->len++] = ' ';
	memcpy(&b->buf[b->len], value, value_len);
	b->len += value_len;
	b->buf[b->len++] = '\n';
	return LINKS_OK;
}

int links_add_u32(struct links_builder *b, const char *key, uint32_t value)
{
	char text[12];

	(void)snprintf(text, sizeof(text), "%u", (unsigned)value);
	return links_add(b, key, text);
}

int links_finish(const struct links_builder *b, size_t *len)
{
	if (b == NULL || b->buf == NULL || len == NULL) {
		return LINKS_E_ARG;
	}
	if (b->overflowed) {
		return LINKS_E_NO_ROOM;
	}
	*len = b->len;
	return LINKS_OK;
}

uint32_t links_walk(const char *buf, size_t len, links_pair_fn fn, void *ctx)
{
	uint32_t bad = 0u;
	size_t i = 0u;

	if (buf == NULL) {
		return 0u;
	}

	while (i < len) {
		const char *line = &buf[i];
		size_t line_len = 0u;
		size_t space;
		int terminated = 0;

		while ((i + line_len) < len) {
			if (line[line_len] == '\n') {
				terminated = 1;
				break;
			}
			line_len++;
		}
		i += line_len + (terminated ? 1u : 0u);

		if (!terminated) {
			/*
			 * A package that stops mid-line was truncated on the
			 * way here. Counted rather than parsed: the key might
			 * be complete and its value cut short, which would
			 * read as a smaller number rather than as a fault.
			 */
			bad++;
			break;
		}
		if (line_len == 0u) {
			/* Padding. The builder never writes one, so the only
			 * way an empty line arrives is a sender rounding a
			 * package up to some length, and there is nothing to
			 * report about it. */
			continue;
		}

		for (space = 0u; space < line_len; space++) {
			if (line[space] == ' ') {
				break;
			}
		}
		if (space == 0u || space >= line_len ||
		    (line_len - space - 1u) == 0u) {
			bad++;
			continue;
		}
		if (fn != NULL) {
			fn(ctx, line, space, &line[space + 1u],
			   line_len - space - 1u);
		}
	}

	return bad;
}

struct find_ctx {
	const char *key;
	size_t key_len;
	const char *value;
	size_t value_len;
	int found;
};

static void find_pair(void *ctx, const char *key, size_t key_len,
                      const char *value, size_t value_len)
{
	struct find_ctx *f = (struct find_ctx *)ctx;

	if (f->found) {
		/*
		 * The first occurrence wins, and a second is ignored rather
		 * than overwriting it: a package carrying one key twice is
		 * malformed, and taking the last value would mean a sender
		 * could change a reader's mind by appending.
		 */
		return;
	}
	if (key_len != f->key_len) {
		return;
	}
	if (memcmp(key, f->key, key_len) != 0) {
		return;
	}
	f->value = value;
	f->value_len = value_len;
	f->found = 1;
}

int links_find(const char *buf, size_t len, const char *key,
               const char **value, size_t *value_len)
{
	struct find_ctx f;

	if (buf == NULL || key == NULL || value == NULL || value_len == NULL) {
		return 0;
	}
	memset(&f, 0, sizeof(f));
	f.key = key;
	f.key_len = strlen(key);
	if (f.key_len == 0u) {
		return 0;
	}

	(void)links_walk(buf, len, find_pair, &f);
	if (!f.found) {
		return 0;
	}
	*value = f.value;
	*value_len = f.value_len;
	return 1;
}

/* Decimal, whole-value, no sign and no overflow. A value that is nearly a
 * number is not one: "12x" and "4294967296" both fail rather than yielding
 * 12 and a wrapped total. */
static int parse_u32(const char *text, size_t len, uint32_t *out)
{
	uint32_t acc = 0u;
	size_t i;

	if (len == 0u || len > 10u) {
		return 0;
	}
	for (i = 0u; i < len; i++) {
		uint32_t digit;

		if (text[i] < '0' || text[i] > '9') {
			return 0;
		}
		digit = (uint32_t)(text[i] - '0');
		if (acc > ((0xFFFFFFFFu - digit) / 10u)) {
			return 0;
		}
		acc = (acc * 10u) + digit;
	}
	*out = acc;
	return 1;
}

int links_find_u32(const char *buf, size_t len, const char *key,
                   uint32_t *out)
{
	const char *value;
	size_t value_len;

	if (out == NULL) {
		return 0;
	}
	if (!links_find(buf, len, key, &value, &value_len)) {
		return 0;
	}
	return parse_u32(value, value_len, out);
}

struct absorb_ctx {
	struct links_peer *p;
};

static int known_key(const char *key, size_t key_len, const char *name)
{
	size_t n = strlen(name);

	return (key_len == n) && (memcmp(key, name, n) == 0);
}

static void absorb_pair(void *ctx, const char *key, size_t key_len,
                        const char *value, size_t value_len)
{
	struct absorb_ctx *a = (struct absorb_ctx *)ctx;
	struct links_peer *p = a->p;
	uint32_t number;

	if (known_key(key, key_len, LINKS_KEY_CRC_POLICY)) {
		size_t take = value_len;

		if (take > LINKS_MAX_VALUE) {
			take = LINKS_MAX_VALUE;
		}
		memcpy(p->crc_policy, value, take);
		p->crc_policy[take] = '\0';
		p->have_crc_policy = 1u;
		return;
	}

	if (!parse_u32(value, value_len, &number)) {
		/*
		 * A key this build knows, carrying a value it cannot read.
		 * Counted with the lines that were not a key and a value at
		 * all, because the outcome is the same: this end did not
		 * learn what the far end was reporting.
		 */
		if (known_key(key, key_len, LINKS_KEY_EPOCH) ||
		    known_key(key, key_len, LINKS_KEY_EPOCH_VALID) ||
		    known_key(key, key_len, LINKS_KEY_RATE_BPS) ||
		    known_key(key, key_len, LINKS_KEY_RATE_GEN) ||
		    known_key(key, key_len, LINKS_KEY_EXCHANGE_MAX) ||
		    known_key(key, key_len, LINKS_KEY_EXCHANGE_NOW)) {
			p->malformed++;
		} else {
			p->unknown_keys++;
		}
		return;
	}

	if (known_key(key, key_len, LINKS_KEY_EPOCH)) {
		p->epoch = number;
		p->have_epoch = 1u;
	} else if (known_key(key, key_len, LINKS_KEY_EPOCH_VALID)) {
		p->epoch_valid = (number != 0u) ? 1u : 0u;
		p->have_epoch_valid = 1u;
	} else if (known_key(key, key_len, LINKS_KEY_RATE_BPS)) {
		p->rate_bps = number;
		p->have_rate_bps = 1u;
	} else if (known_key(key, key_len, LINKS_KEY_RATE_GEN)) {
		p->rate_gen = number;
		p->have_rate_gen = 1u;
	} else if (known_key(key, key_len, LINKS_KEY_EXCHANGE_MAX)) {
		p->exchange_max = number;
		p->have_exchange_max = 1u;
	} else if (known_key(key, key_len, LINKS_KEY_EXCHANGE_NOW)) {
		p->exchange_now = number;
		p->have_exchange_now = 1u;
	} else {
		p->unknown_keys++;
	}
}

int links_absorb(struct links_peer *p, const char *buf, size_t len)
{
	struct absorb_ctx a;
	uint32_t held = 0u;
	uint8_t had = 0u;
	int changed;

	if (p == NULL || buf == NULL) {
		return 0;
	}

	held = p->epoch;
	had = p->have_epoch;

	a.p = p;
	p->malformed += links_walk(buf, len, absorb_pair, &a);
	p->packages++;

	changed = 0;
	if (p->have_epoch) {
		if (!had || p->epoch != held) {
			/* The first one counts: a reader that has never heard
			 * an epoch has nothing valid cached either. */
			changed = 1;
			p->epoch_changes++;
		}
	}
	return changed;
}
