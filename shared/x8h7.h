/*
 * x8h7 - the superframe protocol the application processor already speaks.
 *
 * SPDX-License-Identifier: MIT
 *
 * NOT OUR DESIGN, AND THAT IS THE POINT. This is the vendor's wire format
 * between the application processor and this coprocessor, implemented here
 * from its published protocol document so that the Linux kernel modules
 * already on the board keep working against our firmware. A wire format is
 * not copyrightable, which is what keeps this tree permissively licensed.
 *
 * IT IS NOT A CLEAN-ROOM IMPLEMENTATION, and this file said it was until
 * 2026-12-03. A clean-room claim means the implementer never saw the
 * copyleft work; the vendor's GPL-3.0 coprocessor firmware was read while
 * diagnosing a dead link, and its GPL-2.0 Linux modules have been read for
 * the protocol constants below and for the far end's behavioral limits.
 * docs/PROVENANCE.md already recorded the first of those and now records the
 * second, with the specific facts taken from each.
 *
 * What is true is narrower and auditable: nothing was copied verbatim, no
 * control flow was transcribed, and what crossed from those works is
 * interface facts - identifier values, opcode values, declared sizes - which
 * are what interoperating with the far end requires. The record is the
 * defense here, because a reader can check it, and "nobody looked" cannot be
 * checked at all.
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
 * Selected: 1024, since 2026-11-29. Bring-up ran at 256 so that "whose
 * firmware is running" was the only thing that changed and a dead link had
 * one candidate cause instead of two; that is done, and the transport carries
 * every exchange at 256 with the health gate passing on it.
 *
 * DRIVER PATCH 0008 IS PART OF THIS VALUE. It raises `X8H7_BUF_SIZE` to match
 * and widens the cap below. The two are applied in one change, because the
 * coprocessor arms its transfer for exactly this many bytes: whichever side
 * is left behind leaves the other mid-transfer with bytes outstanding, and
 * nothing crosses afterwards in either direction with no error at either end.
 *
 * The 2048 above is the document's number and is not a candidate: with our
 * own firmware and a single-phase exchange the size is ours to choose, and
 * nothing makes 2048 special.
 */
#define X8H7_SUPERFRAME_DRIVER_STOCK  256u
#define X8H7_SUPERFRAME_ONE_FRAME    1024u

/*
 * The 16-bit ceiling, rounded down to a whole number of words.
 *
 * 65532 rather than 65535 because the length must be a multiple of four: the
 * header is four bytes and the payload region is what remains, so a length
 * that is not a whole number of words leaves a partial one at the end that
 * neither side has a field for. 65535 is the largest value the protocol's
 * `size` field and the coprocessor's frame counter can express; 65532 is the
 * largest that is also a legal length.
 */
#define X8H7_SUPERFRAME_CEILING     65532u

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
 * THE FALLBACK IS ONE STATE, AND THE BOOT STATE IS THAT SAME STATE.
 *
 * It was two. The length both ends retreat to was 256 while the length in
 * force at boot was 1024, and both of those agreed across the two trees, so
 * the checker reported agreement while the link had two different meeting
 * points. What that costs, measured 2026-12-03: a coprocessor reset brought
 * the far end up at 1024 while this end was holding the 256 it had reverted
 * to, and the result is a link that clocks nothing, fails no check, resyncs
 * never, and answers no verb. It reads as a coprocessor that did not come
 * back, and it is two ends sitting at different lengths with no shared state
 * to meet at.
 *
 * So there is one fallback state, named once here, and it covers all three
 * things that have to agree before a single byte is readable:
 *
 *   length  how many bytes an exchange carries
 *   format  the data width the peripheral clocks, and the width of the
 *           check field that rides past the payload
 *   clock   the rate the controller drives
 *
 * A length alone was never enough. Two ends agreeing on 256 bytes while one
 * clocks 8-bit words and the other 32-bit read different frames out of the
 * same wire, and two ends agreeing on length and format while the controller
 * drives a rate the coprocessor cannot service at its core clock lose the
 * link just as completely - that one is also measured, at 25 MHz on the
 * 32 MHz rung, where the framer resyncs continuously and no verb completes.
 *
 * Every path that can lose synchronization lands exactly here: boot, a
 * coprocessor reset, the idle-limit revert, and a refused command. The
 * driver half of these lives in its own tree, so `tools/linkpair.py` asserts
 * the two halves match and `tools/m7load.py` refuses to flash when they do
 * not.
 */
#define X8H7_FALLBACK_BYTES     X8H7_SUPERFRAME_DRIVER_STOCK
#define X8H7_FALLBACK_DATAWIDTH 8u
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
 * The largest payload length the driver will accept in a header.
 *
 * It is a property of the driver on the other end rather than of the wire
 * format, so it moves when the driver does, and it has two values because
 * patch 0008 corrects it:
 *
 *   STOCK  `X8H7_BUF_SIZE - 8`, four bytes tighter than the payload region
 *          for no reason this side can see. A superframe declaring the full
 *          region is discarded WHOLE by the header check, so every subframe
 *          inside it goes undelivered and nothing says why except the
 *          driver's own log. This cost a day.
 *
 *   0008   `X8H7_BUF_SIZE - 4`, which is the region exactly: the receive
 *          buffer holds X8H7_BUF_SIZE and the payload starts after the
 *          four-byte header, so a maximal frame becomes legal instead of
 *          being refused by a bound that was wrong.
 *
 * NOW THE ABSOLUTE CEILING, NOT THE REGION, and the two paragraphs above
 * describe what it meant before the exchange length became negotiable.
 *
 * It derives from X8H7_MAX_SUPERFRAME, which is the build's maximum rather
 * than any length the link runs at - so it is 65528, looser than the region
 * at every negotiable length and therefore never the binding limit. What
 * actually refuses an undeliverable frame is the CAPACITY handed to
 * `x8h7_build_outgoing`, which is the length in force: both of the builder's
 * limits resolve to it, by the minimum taken in `x8h7_room`. This constant
 * remains as the bound the parser applies to a declared length and as the
 * size the allocation must cover.
 *
 * It is still REPORTED separately from the payload region by the `wire` verb,
 * and that matters: the two once disagreed, every frame this side sent was
 * discarded for it, and a report that shows them equal by construction
 * retires the only way to see that happen again.
 */
#define X8H7_DECLARED_CAP_STOCK  (X8H7_MAX_SUPERFRAME - 8u)
#define X8H7_DECLARED_CAP_0008   (X8H7_MAX_SUPERFRAME - 4u)

#define X8H7_MAX_DECLARED   X8H7_DECLARED_CAP_0008

/*
 * THE LARGEST SUBFRAME THE OTHER END WILL ACCEPT, which is not the largest
 * one this end can declare.
 *
 * It mirrors `X8H7_SUBPKT_MAX` in the controller's driver, where it sizes
 * the data array inside the packet structure handed to each peripheral's
 * hook. A subframe bigger than that is TRUNCATED there rather than refused:
 * the driver clamps the size and delivers the first 1020 bytes, so the rest
 * are lost with nothing but its own log to say so. Nothing in the superframe
 * header or the check field notices, because the superframe was well formed
 * and the loss happens after it was parsed.
 *
 * SO A SENDER HAS TO SPLIT, and this is the number it splits at. The
 * superframe can hold many such subframes, up to the length in force, which
 * is how a long exchange is filled - not by one large subframe.
 *
 * It cannot be derived from the exchange length, because it is a property
 * of a structure in the other end's source rather than of the wire. If that
 * driver's constant moves, this one has to move with it, and a capture of
 * the driver's log is what would say so.
 */
#define X8H7_PEER_SUBPKT_MAX   1020u

#define X8H7_CHECK_XOR      0x5555u

/*
 * THE CHECK FIELD OVER THE WHOLE EXCHANGE.
 *
 * The header's own `size ^ 0x5555` guards the length and nothing else, so a
 * corrupted payload arrives with a header that checks out and is parsed. The
 * inner frames carry their own check field, but only our own traffic is
 * framed - a bridged peripheral's subframe has nothing over it at all.
 *
 * ALWAYS CLOCKED, CHECKED BY POLICY. The two bytes go out on every exchange
 * whatever either side intends to do about them, so the wire length is one
 * number plus a constant and the two ends cannot disagree about the framing
 * while disagreeing about the policy. What is configurable is the response to
 * a mismatch, which is the part that is safe to change at runtime.
 *
 * WHERE IT IS COMPUTED. The coprocessor's serial peripheral has the register
 * for it, so that side costs nothing; the application processor's controller
 * has none and computes it in software. A bit-serial register with this
 * polynomial and an all-ones start is the same function as `linkf_crc16`,
 * which has a published test vector - so the two implementations can be
 * checked against each other rather than against each other's output.
 *
 * ON THE WIRE the two bytes follow the payload, high byte first, which is
 * what the coprocessor's peripheral emits with most-significant-bit-first
 * transmission selected.
 */
#define X8H7_CHECK_POLY     0x1021u
#define X8H7_CHECK_INIT     0xFFFFu
#define X8H7_CHECK_BYTES    2u

/*
 * THE POLYNOMIAL AS THE COPROCESSOR'S REGISTER NEEDS IT, which is not the
 * polynomial. The implicit leading term has to be written out explicitly.
 *
 * FOUND 2026-12-01 IN THE CHIP VENDOR'S OWN DRIVER, which is the authority
 * for this part. Its serial peripheral setup does, for a check width whose
 * encoded size is `n`:
 *
 *     crc_poly_msb_mask = 0x1UL << ((crc_length >> CRCSIZE_Pos) + 0x1U);
 *     WRITE_REG(CRCPOLY, Init.CRCPolynomial | crc_poly_msb_mask);
 *
 * with the comment "Set MSB is mandatory for a correct CRC computation". For
 * a 16-bit width the encoded size is 15, so the mask is 1 << 16 and the
 * register takes 0x11021 rather than 0x1021.
 *
 * WHICH BRANCH APPLIES HERE, because the vendor's code has two. It writes the
 * polynomial bare, and sets a wide-computation bit instead, only for a
 * 16-bit width on a peripheral that is NOT one of the full-featured
 * instances, or a 32-bit width on one that is. This board's bridge runs on
 * the third serial peripheral, which that header lists among the
 * full-featured ones, at a 16-bit width - so neither case holds and the mask
 * is what applies. The wide-computation bit is left clear, which is its reset
 * state, so nothing has to clear it.
 *
 * WHAT IT COST TO NOT KNOW THIS. With 0x1021 in the register the part
 * appended 0x0E73 where this side computed 0x3223, every exchange, and a
 * sweep of 12544 parameter and span combinations found no standard check that
 * produced it - which is the signature of a malformed polynomial rather than
 * a disagreement about parameters. `tools/crcsweep.py` and the entries in
 * docs/MEASURED.md for this date are that search.
 */
#define X8H7_CHECK_POLY_REG (X8H7_CHECK_POLY | (1u << 16))

#define X8H7_CHECK_FIELD_NONE   0
#define X8H7_CHECK_FIELD_CRC16  1

/*
 * Selected: CRC16, since 2026-12-01, and proved in both directions on
 * hardware before this line moved.
 *
 * The condition the previous value waited on is met: driver patch 0009
 * computes the same field in software, and `tools/crc-enable.conf` turns it
 * on at module load - both committed, so neither side can be built or loaded
 * without the other being a deliberate choice.
 *
 * WHAT WAS MEASURED, and the negative direction first because it is the one
 * that proves the field is doing anything:
 *
 *   with the field on here and off on the application processor, every
 *   exchange was refused and counted - `crc_checked` equal to `crc_errors`,
 *   8 of 8 in the boot window and 70 of 70 in an earlier run
 *
 *   with both sides on, 603 consecutive exchanges were checked with ZERO
 *   errors, and the identity verb answered across them
 *
 * IT COSTS ABOUT 45 us A TRANSFER, measured: 1168.0 us against 1122.9 us
 * without it, about 4%. Two more bytes on the wire is 1 us of that; the rest
 * is the application processor computing the field in software twice per
 * transfer, once to append and once to verify. This side spends nothing,
 * because the peripheral has the register.
 *
 * The first attempt at this failed and the reason is in X8H7_CHECK_POLY_REG:
 * the polynomial register needs its leading term written out, which is a
 * requirement of the part rather than of the format.
 */
#define X8H7_CHECK_FIELD    X8H7_CHECK_FIELD_CRC16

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
 * A channel of its own rather than another opcode on 0x09, decided
 * 2026-12-02 and RE-ARGUED 2026-12-03 on a mechanical reason rather than the
 * one first given.
 *
 * The first reason was that a second meaning on the vendor's identity number
 * is one a reader has to be told about to get right. That is a preference,
 * and it was being cited back as though it were a rule.
 *
 * The reason that holds is in the vendor's own module for that peripheral:
 * its receive hook copies each packet into a single slot, increments a
 * counter and wakes a waiter, with no filtering on the opcode. So an
 * unsolicited package on 0x09 overwrites that slot and leaves the counter
 * raised with nobody consuming it, and the next genuine version read returns
 * immediately carrying the unsolicited bytes instead of the version. A
 * periodic announcement on 0x09 would therefore break the one thing 0x09 is
 * kept for.
 *
 * NOTE THE SCOPE of that reason: it holds while the vendor's module is what
 * serves 0x09 on the application processor. It is a fact about that module,
 * not about the number, and replacing the module would retire it.
 *
 * The number 0x08 was free as well and was not taken, because it is a gap
 * inside the vendor's own sequence and the next peripheral they add is
 * likelier to land in a gap than past the end.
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
