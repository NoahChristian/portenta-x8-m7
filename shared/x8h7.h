/*
 * x8h7 - the superframe protocol the application processor already speaks.
 *
 * SPDX-License-Identifier: MIT
 *
 * NOT OUR DESIGN, AND THAT IS THE POINT. This is the vendor's wire format
 * between the application processor and this coprocessor, implemented here
 * from its published protocol document so that the Linux kernel modules
 * already on the board keep working against our firmware. A wire format is
 * not copyrightable, so this is a clean-room implementation rather than a
 * fork, which is what keeps this tree permissively licensed.
 *
 * THE FORMAT
 *
 *   Every exchange is two transfers, and the application processor starts
 *   both. It is the bus master; this part answers and raises an interrupt
 *   line when it wants an exchange.
 *
 *   header (4 bytes)   size      u16   total superframe length
 *                      checksum  u16   size XOR 0x5555
 *
 *   superframe         zero or more subframes, concatenated
 *     subframe         peripheral u8
 *                      opcode     u8
 *                      size       u16
 *                      data       size bytes
 *
 *   The payload exchange is full duplex and its length is the LARGER of the
 *   two sides' queued lengths, so a side with nothing to say still clocks
 *   through the other side's bytes.
 *
 * WHAT IS NOT IN IT. No payload checksum, no acknowledgment, no retry. The
 * only integrity field is the 2-byte header check, and it covers the length
 * alone. A corrupted subframe therefore arrives looking valid - which is why
 * our own traffic rides inside a framed channel with its own check field. The
 * two layers are not redundant: this one delimits an exchange, and the inner
 * one tells us whether its contents survived.
 *
 * THE SIZE LIMITS DISAGREE, AND THIS FILE GOT IT WRONG. The cap below is
 * 1024 and should be the document's 2048.
 *
 * The mistake was conflating two different limits. `X8H7_PKT_SIZE` is 1024,
 * and the Linux driver uses it as `if (p.size > X8H7_PKT_SIZE)` - on
 * `p.size`, a SUBFRAME's size. It is the largest single subframe, not the
 * largest superframe. This comment previously cited that check as evidence
 * that the far end enforced 1024 on superframes, which it does not.
 *
 * MEASURED ON HARDWARE, 2026-11-24: with traffic queued, the controller asked
 * for a 1188-byte superframe and then a 1192-byte one - both valid, both
 * correctly checksummed, both refused here as oversize. Twenty-one of them in
 * nine seconds.
 *
 * NOT RAISED YET, BECAUSE IT IS NOT A ONE-LINE CHANGE. The coprocessor
 * declares the maximum payload on every exchange, which is what makes the
 * payload phase a constant size and keeps the header parse out of the arming
 * window. At 2044 bytes that constant is about 3.7 ms of wire time per
 * exchange at the measured per-byte cost, which would dominate everything.
 * The constant-length strategy and a 2048-byte cap pull against each other
 * and the choice between them is a design decision, recorded in
 * docs/MEASURED.md rather than guessed at here.
 *
 * PLATFORM-FREE, like everything else in this directory: no clock, no
 * allocation, no input or output. The caller owns the buffers and the bus.
 */

#ifndef X8H7_H
#define X8H7_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define X8H7_HDR_BYTES      4u
#define X8H7_SUBHDR_BYTES   4u

/* The document's ceiling. */
#define X8H7_DOC_MAX        2048u

/*
 * THE EXCHANGE SIZE, AND WHY BOTH VALUES STAY HERE.
 *
 * BOTH SIDES ARM THE SAME LENGTH. The coprocessor sets its transfer size to
 * exactly this and the driver clocks exactly this, so a disagreement leaves
 * the slave stalled mid-transfer with bytes outstanding and nothing crossing
 * in either direction. Changing one side alone produces a link that is
 * silent in both directions with no error reported anywhere, so the two named
 * values below exist to make which one is selected a visible line rather than
 * a number someone edited.
 *
 * 256 is what the stock driver uses: `X8H7_BUF_SIZE (256)`, one fixed
 * transfer, needing no driver change.
 *
 * THE DRIVER'S OWN CAP ON A DECLARED PAYLOAD IS `X8H7_BUF_SIZE - 8`, 248 at
 * this size - and that is a separate number from the payload region, which is
 * the exchange less its four-byte header, 252. An earlier version of this
 * comment said the two "agree exactly"; they do not, and the mistake cost
 * every frame this side sent. The driver discarded all of them:
 *
 *     x8h7: header claims 252 bytes, buffer holds 248, discarded
 *
 * So a declared size must stay at or under 248 here. `build_into` declares
 * what it actually built rather than the maximum, which keeps it under the
 * cap in normal use. See docs/MEASURED.md, 2026-11-29.
 *
 * 1024 is what this firmware is for: one application frame per exchange,
 * which 248 bytes cannot hold. It requires the driver's `X8H7_BUF_SIZE`
 * raised to match, which is driver patch 0008 - and that patch must also fix
 * the cap, because `X8H7_BUF_SIZE - 8` is four bytes tighter than the payload
 * region and rejects a legitimate maximal frame.
 *
 * Selected: 256, for bring-up. Our firmware replaces the vendor's with the
 * exchange size held constant, so "whose firmware is running" is the only
 * thing that changed and a dead link has one candidate cause instead of two.
 * Raise to X8H7_SUPERFRAME_ONE_FRAME and apply patch 0008 together.
 *
 * The 2048 above is the document's number and is not a candidate: with our
 * own firmware and a single-phase exchange the size is ours to choose, and
 * nothing makes 2048 special.
 */
#define X8H7_SUPERFRAME_DRIVER_STOCK  256u
#define X8H7_SUPERFRAME_ONE_FRAME    1024u

#define X8H7_MAX_SUPERFRAME X8H7_SUPERFRAME_DRIVER_STOCK

/*
 * The largest payload length the driver will accept in a header, which is
 * `X8H7_BUF_SIZE - 8` there. Four bytes tighter than the payload region, for
 * no reason this side can see, and the gap is not academic: a superframe
 * declaring the full region is discarded whole by the header check, so the
 * subframes inside it are never delivered and nothing says why except the
 * driver's own log.
 *
 * Every length this side declares is checked against this rather than against
 * the region, so a frame that cannot be delivered is refused here, where the
 * caller can do something about it.
 */
#define X8H7_MAX_DECLARED   (X8H7_MAX_SUPERFRAME - 8u)

#define X8H7_CHECK_XOR      0x5555u

/*
 * Peripheral identifiers, from the vendor's Linux driver family. Ours is the
 * generic byte pipe, which is why this project needs no kernel work: it is
 * already exposed as a character device.
 */
#define X8H7_PERIPH_ADC     0x01u
#define X8H7_PERIPH_PWM     0x02u
#define X8H7_PERIPH_FDCAN1  0x03u
#define X8H7_PERIPH_FDCAN2  0x04u
#define X8H7_PERIPH_UART    0x05u
#define X8H7_PERIPH_RTC     0x06u
#define X8H7_PERIPH_GPIO    0x07u
#define X8H7_PERIPH_H7      0x09u  /* firmware version and unique identifier */
#define X8H7_PERIPH_UI      0x0Au  /* the generic byte pipe - ours */

/* Opcodes on the H7 peripheral, which is the one a replacement firmware must
 * answer whatever else it drops: the vendor's flashing script reads the
 * version through it to decide whether to reflash. */
#define X8H7_OP_FW_VERSION  0x10u
#define X8H7_OP_BOOT_M4     0x77u
#define X8H7_OP_GET_UID     0x78u

/* The byte pipe carries data under one opcode. */
#define X8H7_OP_DATA        0x01u

#define X8H7_OK            0
#define X8H7_E_ARG       (-1)
#define X8H7_E_NO_ROOM   (-2)
#define X8H7_E_CHECK     (-3)   /* header length and its check disagree */
#define X8H7_E_TOO_LONG  (-4)
#define X8H7_E_MALFORMED (-5)   /* a subframe runs past the superframe */

/* --------------------------------------------------------------- building */

/*
 * Accumulate subframes into a buffer, then cap it with a header.
 *
 * The header cannot be written until the total is known, so the builder
 * reserves room for it and fills it in at finish(). A caller that forgets to
 * finish sends a superframe whose header still reads zero, so finish()
 * returns the byte count and there is no way to get a length without it.
 */
struct x8h7_builder {
	uint8_t *buf;
	size_t cap;
	size_t len;      /* bytes used, including the reserved header */
	int overflowed;  /* a subframe did not fit; see x8h7_finish */
};

int x8h7_begin(struct x8h7_builder *b, uint8_t *buf, size_t cap);
int x8h7_add(struct x8h7_builder *b, uint8_t peripheral, uint8_t opcode,
             const void *data, uint16_t len);

/*
 * How many data bytes one more subframe can still carry. Zero when another
 * subframe will not fit at all.
 *
 * A STREAM LONGER THAN THIS HAS TO BE SPLIT, and the sender is the only one
 * who can do it: the byte pipe carries no message boundaries of its own, so
 * the far end reassembles from the inner frames' own lengths and cannot tell
 * a split from a slow writer. Without this the caller's only options are to
 * send the whole thing or drop it, and dropping it is silent.
 */
size_t x8h7_room(const struct x8h7_builder *b);

/*
 * Write the header and return the total length through *total.
 *
 * Returns X8H7_E_NO_ROOM if any earlier add() did not fit. That is
 * deliberate: the failure is reported once, at the end, rather than needing a
 * caller to check every add - and a builder that overflowed produces nothing
 * rather than a superframe missing whichever subframe happened to be last.
 */
int x8h7_finish(struct x8h7_builder *b, size_t *total);

/* ---------------------------------------------------------------- parsing */

/*
 * Called for each subframe in a verified superframe. Return 1 if the
 * peripheral was recognized, 0 if not, so the caller can count what it is
 * ignoring.
 */
typedef int (*x8h7_sub_fn)(void *ctx, uint8_t peripheral, uint8_t opcode,
                           const uint8_t *data, uint16_t len);

struct x8h7_stats {
	uint32_t superframes;
	uint32_t subframes;
	uint32_t unknown_periph;
	uint32_t check_errors;   /* header length disagreed with its check */
	uint32_t malformed;      /* a subframe ran past the superframe end */
	uint32_t oversize;       /* a length past what the other end accepts */
};

/* Read a 4-byte header. Writes the superframe length through *size. */
int x8h7_parse_header(const uint8_t *hdr, uint16_t *size,
                      struct x8h7_stats *stats);

/* Walk a superframe payload, delivering each subframe. */
int x8h7_parse_payload(const uint8_t *payload, uint16_t size,
                       x8h7_sub_fn cb, void *ctx, struct x8h7_stats *stats);

/* Build a header for a payload of this length, into a 4-byte buffer. */
void x8h7_write_header(uint8_t *hdr, uint16_t size);

int x8h7_selftest(void);
extern const char *x8h7_selftest_failed_case;

#ifdef __cplusplus
}
#endif

#endif /* X8H7_H */
