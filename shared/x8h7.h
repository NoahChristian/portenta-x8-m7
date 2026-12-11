/*
 * x8h7 - the superframe protocol the application processor already speaks.
 *
 * SPDX-License-Identifier: MIT
 *
 * The vendor's wire format, implemented from its published protocol document
 * so the Linux modules already on the board work against this firmware. NOT
 * clean-room: docs/PROVENANCE.md records what was read and what crossed.
 *
 *   header (4 bytes)   size      u16   total superframe length
 *                      checksum  u16   size XOR 0x5555
 *   superframe         zero or more subframes, concatenated
 *     subframe         peripheral u8, opcode u8, size u16, data size bytes
 *
 * The header check covers the length alone: no payload checksum, no
 * acknowledgment, no retry. PLATFORM-FREE: no clock, no allocation, no input
 * or output. The caller owns the buffers and the bus.
 *
 * See docs/notes/shared/x8h7.md, "Provenance and the wire format".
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
 * BOTH SIDES ARM THE SAME LENGTH, so a disagreement leaves the link silent in
 * both directions with no error anywhere; the two named values make which one
 * is selected a visible line. 256 is the stock driver's `X8H7_BUF_SIZE`.
 * At that length the stock driver clocks 8-bit words with no check field,
 * which is format S; this project's driver clocks 32-bit words with a check
 * field in the last four bytes, format P. The firmware starts in format S
 * and hunts between the two (shared/x8h7_xchg.h). 1024 was the patched
 * vendor driver's size, which `kernel/x8h7_host/` replaced.
 *
 * The stock driver's declared-payload cap is `X8H7_BUF_SIZE - 8`, four bytes
 * under the payload region, so a declared size must stay under it.
 *
 * See docs/notes/shared/x8h7.md, "The exchange size and driver patch 0008".
 */
#define X8H7_SUPERFRAME_DRIVER_STOCK  256u
#define X8H7_SUPERFRAME_ONE_FRAME    1024u

/*
 * A WORD IS FOUR BYTES, and from here on it is the unit the link is measured
 * in. This is the term both trees already use - "rounded down to a whole
 * number of words" below, and `bits_per_word` in the controller's driver -
 * and it is used here instead of "frame" because this tree already has three
 * meanings for that: the link frame, the superframe and the subframe.
 */
#define X8H7_WORD_BYTES     4u

/*
 * HOW MANY WORDS THE CONTROLLER MOVES IN ONE BURST AT MOST, which is why
 * lengths are counted in words at all.
 *
 * The controller's driver takes the largest burst, up to half its 64-entry
 * queue, that divides the length exactly, and more bursts cost more time
 * even for a shorter transfer. So every transferred length is made a whole
 * number of 32-word bursts.
 *
 * See docs/notes/shared/x8h7.md, "The burst size".
 */
#define X8H7_BURST_WORDS    32u

/*
 * THE 16-BIT CEILING, AND IT IS A POWER OF TWO NOW: counted in WORDS, 65536
 * bytes is 16384 words, which fits a 16-bit length field with room to spare.
 *
 * See docs/notes/shared/x8h7.md, "The 16-bit ceiling".
 */
#define X8H7_SUPERFRAME_CEILING     65536u

/*
 * ONE CONSTANT WAS DOING TWO JOBS, and separating them is what lets the
 * length be negotiated at runtime.
 *
 * `X8H7_MAX_SUPERFRAME` is the ABSOLUTE bound: what the buffers are sized
 * for and the largest length the parser will entertain. It is a property of
 * the build.
 *
 * `X8H7_DEFAULT_SUPERFRAME` is the length IN FORCE at boot, before either
 * side has asked for anything else. It is a property of the moment.
 *
 * While they were the same symbol, every length derived from it - the
 * declared cap below, the builder's limits, the buffer sizes - described
 * whichever of the two the reader happened to have in mind. The builder
 * already takes its capacity as an argument, so passing the length in force
 * there makes its two limits resolve to that length without any change to
 * how it works; see the minimum taken in `x8h7_room`.
 */
#define X8H7_MAX_SUPERFRAME     X8H7_SUPERFRAME_CEILING

/*
 * THE FALLBACK IS ONE STATE, AND THE BOOT STATE IS THAT SAME STATE. It
 * covers all three things that have to agree before a byte is readable:
 *
 *   length  how many bytes an exchange carries
 *   format  the data width the peripheral clocks, and the check field width
 *   clock   the rate the controller drives
 *
 * Every path that can lose synchronization lands exactly here: boot, a
 * coprocessor reset, the idle-limit revert, and a refused command. The
 * driver half lives in its own tree; `tools/linkpair.py` asserts the two
 * halves match and `tools/m7load.py` refuses to flash when they do not.
 *
 * See docs/notes/shared/x8h7.md, "One fallback state".
 */
/*
 * THE THREE LENGTHS, AND THEY ARE DIFFERENT NUMBERS, derived from one another
 * here rather than written out at each site.
 *
 *   transferred  what is clocked on the wire and both engines are programmed
 *                with; a whole number of 32-word bursts; what is negotiated
 *   armed        one word less: the check unit appends the last word itself
 *   region       one word less again: the first word is the header
 *
 * At the fallback: 64 words transferred, 63 armed, 62 of region - 256, 252
 * and 248 bytes. The check field is INSIDE the transferred length.
 *
 * See docs/notes/shared/x8h7.md, "The three lengths".
 */
#define X8H7_FALLBACK_WORDS     (X8H7_SUPERFRAME_DRIVER_STOCK \
				 / X8H7_WORD_BYTES)
#define X8H7_FALLBACK_BYTES     X8H7_SUPERFRAME_DRIVER_STOCK
/*
 * 32 BITS SINCE LENGTHS WENT TO WORDS. It was 8, and at 8 bits the burst the
 * controller picks is a count of single bytes, so the largest burst available
 * was 32 bytes against 128 at a 32-bit width. Both parts stop at 32: the
 * controller's driver declares a 1-to-32 range and the coprocessor's own
 * header lists 32-bit as its top data width, so neither end can go further
 * and 64 is not a candidate.
 */
#define X8H7_FALLBACK_DATAWIDTH 32u
/* Defined further down this header; a macro body resolves where it is used,
 * so the order here does not matter and keeping the fallback state in one
 * block does.
 */
#define X8H7_FALLBACK_CHECK     X8H7_CHECK_BYTES

/*
 * The rate the fallback is driven at, which the controller owns because the
 * coprocessor is the peripheral and does not choose the clock.
 *
 * 12.5 MHz because it is the fastest rate measured clean at the slowest core
 * clock swept so far: at a 32 MHz core and 256 bytes it carried 1806
 * exchanges with no check error, where 25 MHz gave 623 bad of 2179. A
 * fallback clock has to be one the slowest supported rung can carry, since
 * it is the rate the link is expected to recover at rather than the rate it
 * is expected to be fast at.
 */
#define X8H7_FALLBACK_HZ        12500000u

#define X8H7_DEFAULT_SUPERFRAME X8H7_FALLBACK_BYTES

/*
 * The largest payload length the driver will accept in a header: STOCK is
 * `X8H7_BUF_SIZE - 8`, and patch 0008's is `X8H7_BUF_SIZE - 4`, the region.
 *
 * NOW THE ABSOLUTE CEILING, NOT THE REGION: derived from the build's maximum,
 * so never the binding limit. What refuses an undeliverable frame is the
 * CAPACITY handed to `x8h7_build_outgoing`, the length in force, by the
 * minimum taken in `x8h7_room`. It is still REPORTED separately from the
 * payload region by the `wire` verb, so a disagreement stays visible.
 *
 * See docs/notes/shared/x8h7.md, "The declared-payload cap".
 */
#define X8H7_DECLARED_CAP_STOCK  (X8H7_MAX_SUPERFRAME - 8u)
#define X8H7_DECLARED_CAP_0008   (X8H7_MAX_SUPERFRAME - 4u)

/*
 * THE BOUND IS THE REGION, AND THE REGION LOST A WORD ON 2026-12-04.
 *
 * This was `X8H7_DECLARED_CAP_0008`, the transfer less the four-byte header,
 * which was right while the check field rode outside the transferred length.
 * The field is now the last word INSIDE it, so a superframe declaring more
 * than this overlaps it: the check is written after the superframe is built,
 * so the overlap destroys payload silently and the check still passes,
 * because it is computed over the bytes as they finally stand.
 *
 * Written from the two things subtracted rather than as a number, so it
 * follows a change to either. The two constants above are kept as the record
 * of what the stock driver and patch 0008 declared; neither is the bound any
 * more, and the stock one is only numerically equal to this by coincidence of
 * the ceiling having moved to 65536.
 */
#define X8H7_MAX_DECLARED   (X8H7_MAX_SUPERFRAME - X8H7_HDR_BYTES \
			     - X8H7_CHECK_BYTES)

/*
 * THE LARGEST SUBFRAME THE OTHER END WILL ACCEPT, which is not the largest
 * one this end can declare.
 *
 * It mirrors `X8H7_SUBPKT_MAX` in the controller's driver, which TRUNCATES a
 * bigger subframe rather than refusing it, and no check notices. SO A SENDER
 * HAS TO SPLIT at this number; a long exchange is filled with many subframes.
 * If that driver's constant moves, this one has to move with it.
 *
 * See docs/notes/shared/x8h7.md, "The largest subframe the peer accepts".
 */
#define X8H7_PEER_SUBPKT_MAX   1020u

#define X8H7_CHECK_XOR      0x5555u

/*
 * THE CHECK FIELD OVER THE WHOLE EXCHANGE, because the header check guards
 * only the length.
 *
 * ALWAYS CLOCKED, CHECKED BY POLICY: the word goes out on every exchange, so
 * the two ends cannot disagree about framing; only the response to a
 * mismatch is configurable. It occupies the LAST WORD OF THE TRANSFER. The
 * coprocessor's peripheral computes it in hardware; the driver computes it in
 * software, walking each word's bytes in reverse because the wire order
 * within a 32-bit word is the reverse of the little-endian buffer order.
 *
 * See docs/notes/shared/x8h7.md, "The check field over the whole exchange".
 */
#define X8H7_CHECK_POLY     0x04C11DB7u
#define X8H7_CHECK_INIT     0xFFFFFFFFu
#define X8H7_CHECK_BYTES    X8H7_WORD_BYTES

/*
 * THE POLYNOMIAL AS THE COPROCESSOR'S REGISTER NEEDS IT, which is not the
 * polynomial. The implicit leading term has to be stated to the hardware.
 *
 * At 32 bits on this full-featured serial peripheral the register takes the
 * polynomial BARE and the wide-computation bit `CRC33_17` must be SET, via
 * `LL_SPI_EnableFullSizeCRC`. At 16 bits it was the reverse: the leading
 * term ORed in (0x11021) and that bit left clear.
 *
 * THE ONE PLACE A WIDTH CHANGE CAN GO WRONG SILENTLY: the wrong form gives a
 * part that appends a value no standard check produces.
 *
 * See docs/notes/shared/x8h7.md, "The polynomial register form".
 */
#define X8H7_CHECK_POLY_REG X8H7_CHECK_POLY

#define X8H7_CHECK_FIELD_NONE   0
#define X8H7_CHECK_FIELD_CRC16  1

/*
 * The 32-bit field, which is one word and sits INSIDE the transferred length
 * rather than past it. Added when lengths went to words: a two-byte field
 * inside the transfer would leave either the transferred or the armed length
 * off a word boundary, and the part cannot clock half a word at a 32-bit
 * data width.
 *
 * The 16-bit value above is kept rather than removed, because the two differ
 * in three ways at once - width, polynomial register form, and where the
 * field sits - so going back has to be one deliberate change of this line
 * and not a reconstruction.
 */
#define X8H7_CHECK_FIELD_CRC32  2

/*
 * Selected: CRC32, because the field had to move inside the transferred
 * length. The CRC16 field is still selectable and was proved on hardware in
 * both directions; it needs driver patch 0009 and `tools/crc-enable.conf`.
 *
 * WHAT HAS TO BE RE-PROVED BEFORE THIS LINE IS TRUSTED: the width, the
 * polynomial register form and the offset changed together, and a zero error
 * count can mean a check agreeing with itself. The negative direction - a
 * deliberately corrupted block counted and retried - is the one that matters.
 *
 * See docs/notes/shared/x8h7.md, "Selecting the check field".
 */
#define X8H7_CHECK_FIELD    X8H7_CHECK_FIELD_CRC32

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

/*
 * The transport describing itself: a restart epoch and a measured service
 * rate, as keys and values. See shared/linkstatus.h for the package and
 * docs/PROTOCOL.md for the reasoning. Ours, and the first identifier past
 * the vendor's range.
 *
 * NOT AN OPCODE ON 0x09: the vendor's module for that peripheral keeps one
 * unfiltered receive slot, so an unsolicited package there would be returned
 * by the next version read instead of the version. That holds while the
 * vendor's module serves 0x09.
 *
 * See docs/notes/shared/x8h7.md, "Why the protocol channel is not 0x09".
 */
#define X8H7_PERIPH_PROTOCOL 0x0Bu

/* Opcodes on the H7 peripheral, which is the one a replacement firmware must
 * answer whatever else it drops: the vendor's flashing script reads the
 * version through it to decide whether to reflash. */
#define X8H7_OP_FW_VERSION  0x10u
#define X8H7_OP_BOOT_M4     0x77u
#define X8H7_OP_GET_UID     0x78u

/* The byte pipe carries data under one opcode. */
#define X8H7_OP_DATA        0x01u

/*
 * Opcodes on the protocol channel. Numbered away from 0x01 although opcodes
 * are scoped to their peripheral, so that a subframe quoted out of context -
 * in a packet dump, which is how this link gets read - cannot be taken for
 * byte-pipe data.
 */
#define X8H7_OP_STATUS      0x20u  /* a package, unsolicited or in answer */
#define X8H7_OP_STATUS_GET  0x21u  /* ask for one */

/*
 * The frame stamp, coprocessor to host only: first subframe of every
 * superframe that carries anything, two bytes - the low byte of the boot
 * epoch, then a number that advances once per superframe built. A short
 * exchange re-sends its slot unchanged, so a repeat carries the same pair and
 * the host drops it. See docs/PROTOCOL.md, "The frame stamp".
 */
#define X8H7_OP_SEQ         0x22u
#define X8H7_SEQ_BYTES      2u

/*
 * The reply tag, both directions: one byte that names the subframe directly
 * after it. The host tags a request; the coprocessor copies the tag onto the
 * reply, so a reply that arrives after its request timed out is not taken
 * for the next request's answer. Untagged traffic is unchanged, and the
 * coprocessor announces `reply_tag 1` before the host sends one.
 * See docs/PROTOCOL.md, "The reply tag".
 */
#define X8H7_OP_TAG         0x23u
#define X8H7_TAG_BYTES      1u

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
	size_t seq_end;  /* where the stamp ends, 0 with no stamp */
};

int x8h7_begin(struct x8h7_builder *b, uint8_t *buf, size_t cap);
int x8h7_add(struct x8h7_builder *b, uint8_t peripheral, uint8_t opcode,
             const void *data, uint16_t len);

/*
 * Put the frame stamp first. Call straight after x8h7_begin. If nothing else
 * is added, x8h7_finish takes the stamp back out, so an empty superframe stays
 * header only and does not use up a number.
 */
int x8h7_add_seq(struct x8h7_builder *b, uint8_t epoch, uint8_t seq);

/*
 * Add a subframe, preceded by a reply tag when tag is 0 to 255. Both or
 * neither: a tag left at the end of a superframe would name whatever
 * subframe came first in the next one. A negative tag adds the subframe alone.
 */
int x8h7_add_tagged(struct x8h7_builder *b, uint8_t peripheral,
                    uint8_t opcode, const void *data, uint16_t len, int tag);

/* After a successful x8h7_finish: 1 if the superframe went out stamped,
 * which is when the caller advances its number. */
int x8h7_stamped(const struct x8h7_builder *b);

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

/*
 * ==========================================================================
 * THE STOCK DRIVER'S FRAME, for format S (shared/x8h7_xchg.h).
 * ==========================================================================
 *
 * As the vendor's `x8h7_drv.c` builds it: one 256-byte exchange, the same
 * header and subframes as here, at most `X8H7_BUF_SIZE - 8` = 248 bytes
 * declared, and every byte past the frame zero, because it zeroes its
 * buffer after every exchange. Its idle frame is all zero, header included.
 *
 * With no check field, validity is structural, and `x8h7_stock_valid`
 * requires all of it: the header (or an all-zero one), the cap, a walk
 * that ends exactly at the declared size, and a zero tail. The tail is what
 * keeps format P traffic out: its check word sits in the last four bytes.
 *
 * See docs/STOCK_STARTUP.md, "What counts as valid in format S".
 */
#define X8H7_STOCK_BYTES        256u
#define X8H7_STOCK_MAX_DECLARED 248u
#define X8H7_E_TAIL      (-6)   /* a nonzero byte past a stock frame */

/* `len` is the bytes carried. Writes the declared size through *size. */
int x8h7_stock_valid(const uint8_t *frame, size_t len, uint16_t *size);

int x8h7_selftest(void);
extern const char *x8h7_selftest_failed_case;

#ifdef __cplusplus
}
#endif

#endif /* X8H7_H */
