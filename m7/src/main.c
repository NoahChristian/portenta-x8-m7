/*
 * The Cortex-M7 application: the link to Linux, and the other core.
 *
 * SPDX-License-Identifier: MIT
 *
 * WHAT THIS REPLACES, AND WHAT THAT COSTS. The vendor's firmware on this core
 * presents the coprocessor's peripherals to Linux as kernel devices: an
 * analog-to-digital converter in the industrial input/output tree, a
 * general-purpose input/output chip, two controller-area-network interfaces, a
 * real-time clock, a serial port. Flashing this image removes all of them.
 * Running `cat` on an industrial input/output channel afterwards returns an
 * error, and the kernel modules stay loaded with nothing answering them.
 *
 * TWO PERIPHERALS ARE SERVED ANYWAY, FOR DIFFERENT REASONS.
 *
 *   0x09, the firmware identity. The vendor's own flashing script reads the
 *   version string through it to decide whether to reflash, so dropping it
 *   would make that script reflash on every boot. A few lines keeps the
 *   vendor's update path working.
 *
 *   0x0A, the generic byte pipe. This is the one our own protocol rides, and
 *   it already exists as a character device on the Linux side. The plan of
 *   needing no kernel work did not hold; kernel/x8h7/ has the driver patches.
 *
 * THE LAYERS BELOW ARE ALL TESTED ELSEWHERE. tests/linkframe runs five
 * selftests on a simulated Cortex-M: the superframe protocol, the inner
 * frames, the verb table, the identity report and the acquisition seam. What
 * is NOT tested anywhere is the part this file cannot fake - the bus itself.
 *
 * THE BUS IS THE UNTESTED PIECE, AND IT IS ISOLATED BELOW. The application
 * processor is the bus master and starts every exchange; this core answers.
 * Serial peripheral interface 3 in slave mode, direct memory access both
 * directions, with an interrupt line raised to ask for an exchange. Pins come
 * from the board definition. Nothing in this file guesses at them.
 */

#include <zephyr/kernel.h>
#include <zephyr/linker/section_tags.h>
#include <zephyr/device.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/sys/printk.h>
#include <soc.h>                /* UID_BASE, the part's unique identifier */
#include <string.h>

#include "acq.h"
#include "bootepoch.h"
#include "coreclock.h"
#include "linkframe.h"
#include "linkstatus.h"
#include "linkverb.h"
#include "adcdual.h"
#include "tenant.h"
#include "m4link.h"
#include "m4route.h"
#include "periph.h"
#include "whoami_app.h"
#include "x8h7.h"

/*
 * 0.1.1 since 2026-12-02, when the receive path gained depth.
 *
 * WHY IT MOVED HERE AND NOT BEFORE. Every change up to this point was to a
 * link that had never answered anyone but this bench, so one version covered
 * the whole of bring-up. This one changes what the OTHER END can observe:
 * `wire` reports fields that did not exist, `flow_holdoff` stops firing once
 * per exchange and starts firing only under load, and an exchange is held off
 * rather than taken in and discarded. A capture from before and one from
 * after are not comparable, and the version is what says so.
 *
 * `docs/MEASURED.md` carries captures that read 0.1.0 and they stay that way:
 * each records what the board said on the day, which is the only thing a
 * measurement is good for.
 */
/*
 * 0.1.3, the same day and the third version in it, because each one changes
 * what the other end sees.
 *
 *   0.1.1  both directions given depth; the duplicate send replaced by an
 *          empty superframe; the sized return path added.
 *   0.1.2  a parked receive engine holds the controller off, so a park is
 *          not a window in which this side is simply deaf.
 *   0.1.3  a length RISE waits for both rings to be idle, not just the
 *          incoming one. Without this a rise applied while a reply sat in
 *          the outgoing ring, the arena was then not re-divided, and the
 *          engines were armed for more bytes than a slot holds - which
 *          reached the controller as a check field of 0000 and refused
 *          every exchange length above the fallback at the 120 MHz rung.
 *
 * CAPTURES ARE NOT COMPARABLE ACROSS THESE. 0.1.1 and 0.1.2 could not
 * establish a length above 256 at low core clocks, so any table from them
 * covers one length; and `flow_holdoff` counts differently in each.
 */
/*
 * 0.1.6: the fallback became ONE state, and the boot state became that same
 * state.
 *
 * Up to 0.1.5 this end booted at 1024 bytes and retreated to 256, and the
 * controller's half agreed with both numbers - so the cross-tree checker
 * reported agreement while the link had two meeting points. A reset brought
 * this end up where the other end was not, and the result clocked nothing,
 * failed no check, resynced never and answered no verb.
 *
 * A capture from 0.1.5 and one from 0.1.6 are not comparable at the fallback,
 * because the fallback is a different length: 256 bytes is now also the boot
 * length, so a table's first point is taken at a length 0.1.5 never booted
 * into. The clock is part of the state now as well - the controller returns
 * the rate along with the length on a revert - so a run that reverted under
 * 0.1.5 carried on at whatever rate was set and a run that reverts under
 * 0.1.6 carries on at 12.5 MHz.
 *
 * `tools/linkpair.py` asserts both halves of that state against the driver
 * tree and `tools/m7load.py` refuses to flash while they disagree, so this
 * version cannot reach a board paired with a driver that retreats elsewhere.
 *
 * WHAT THIS NUMBER IS NOT. The standing rule reserved the next bump for the
 * image that carries the link at the slow core clocks, and 0.1.5 is the image
 * that did that: its sweep carried all nine lengths to 65532 bytes at the
 * 32 MHz rung. 0.1.6 is a recovery change and nothing in its measured
 * throughput differs - the wire table matches 0.1.5 to the third decimal at
 * most cells, which is the expected result for a change that only decides
 * where the two ends land after a reset, a reboot or a revert. It takes a
 * number because captures either side of it are not comparable: the first
 * point of any table is now taken at a different length.
 *
 * The compile-time assertions beside `LL_SPI_SetDataWidth` and
 * `LL_SPI_SetCRCWidth` in x8h7_slave.c arrived after the first 0.1.6 image
 * was flashed and change no behavior, so they do NOT take a number. Two
 * images therefore report 0.1.6 and are told apart by their digest, which is
 * what every sweep row and the trial-and-confirm path already record.
 */
/*
 * 0.1.7: the exchange is counted in WORDS and the check field sits in the
 * last word INSIDE the transferred length.
 *
 * THIS NUMBER IS NOT OPTIONAL, and that is the difference between it and the
 * assertions above that took no number. A 0.1.6 image and a 0.1.7 image
 * cannot talk to each other at all: the word width changed from 8 bits to
 * 32, the check field moved from two bytes past the length to the last four
 * inside it, and the polynomial changed with it. Paired the wrong way round
 * the link clocks a different number of bytes than the other end expects and
 * nothing recovers that, because reverting sends each end to a fallback the
 * other no longer agrees about. Two images that cannot be paired must not
 * report the same version, whatever a digest could tell apart afterwards.
 *
 * What it buys. The transferred length is a whole number of 32-word bursts,
 * so the controller's memory-access engine serves every length in the table
 * at its largest burst - 128 bytes, where the old arrangement reached 6 at
 * 256 bytes and 2 at 512 because a length two more than a multiple of four
 * factorizes badly. And the ceiling becomes 65536 rather than 65532, a power
 * of two, because the length no longer has to leave room outside itself.
 *
 * No capture from before it is comparable, and this is a wider break than
 * 0.1.6's. Every row in sweep_log.csv and all five measured_<N>MHz.md files
 * were taken at a burst of 2, 6, 17, 25, 27, 29 or 31 bytes and at a wire
 * length two bytes longer than the exchange, so they measure the burst
 * accident as much as the rung. The old file is kept beside the new one
 * rather than appended to - the row has three more columns now, so the
 * writer refuses the old header anyway.
 *
 * WHAT THIS NUMBER STILL IS NOT. The standing rule reserves a bump for the
 * image that carries the link at the slow core clocks. This is not that
 * image: 24 MHz and below are unswept and 32 MHz is unsorted. It takes a
 * number for the pairing reason above and for no other.
 */
/*
 * 0.1.8: THE RESERVED BUMP. This is the image that carries the link at the
 * slow core clocks, which 0.1.5 through 0.1.7 each declined to claim.
 *
 * The criterion, and what met it. Every rung from 480 MHz down to 32 MHz
 * establishes all nine exchange lengths, 256 bytes to 65536. 480, 240, 120
 * and 64 MHz each take the full 54 points - nine lengths by six bus clocks -
 * with ZERO bad check fields: 67198, 64271, 55053 and 45085 exchanges
 * checked. 32 MHz establishes all nine too and took 50 of the 54 points,
 * losing four at 1024 bytes alone, with 9 bad of 28095. It was recorded as
 * unsorted when 0.1.7 took its number and is sorted now.
 *
 * THE POINT COUNT IS NOT REPRODUCIBLE BELOW 64 MHz and the figures above are
 * one sweep rather than a constant. 32 MHz has returned 54 points and 50;
 * 24 MHz has returned 29, 33, 34, 35 and 40. The four fast rungs return 54
 * every time. A rung at the edge is a range, and `sweep_log.csv` holds the
 * sample these numbers come from.
 *
 * Below 32 MHz the envelope is mapped rather than blank: 24 MHz took 33
 * points with 41% of its checks bad, 16 MHz and 8 MHz reach the fallback
 * alone and fail 80% and 91% of it, and 4 MHz answers no verb at all - zero
 * transfers, with the controller correctly parked at the fallback.
 * `sweep_log.csv` and the eight measured_<N>MHz.md files are that
 * measurement, every row taken on this version.
 *
 * WHAT CHANGED TO EARN IT, and none of it is on the wire:
 *
 *   - the stall classifier no longer reads the controller's mid-exchange
 *     queue refill as a stopped exchange. It was re-arming into a live
 *     transfer, which disables the engines, and that is why 256 bytes - one
 *     controller queue load, clocked with no pause - was the only length
 *     that worked. Chip select tells a pause from an abandonment.
 *   - the builder refuses a length too short to hold a header and a check
 *     word, which is the startup call made one line before the transport is
 *     initialized. The 16-bit types had been containing that underflow by
 *     wrapping it to a plausible number.
 *   - the byte-valued exchange length is 32 bits, so 65536 is expressible
 *     and the ceiling is reachable.
 *   - `spi_ovr`, `spi_udr`, `stall_paused` and `build_unsized` are published,
 *     because the counter that named the first of these faults was being
 *     incremented and read by nothing.
 *
 * SO THIS IS NOT A PAIRING BUMP, unlike 0.1.7's. The wire format, the word
 * width, the check field's width, position and polynomial and the fallback
 * are all unchanged, so a 0.1.7 driver pairing and a 0.1.8 image talk to each
 * other correctly - they differ in which lengths they can be commanded to,
 * not in how they clock any one of them. It takes a number because the
 * standing rule reserved one for this result.
 *
 * AND IT RESETS THE LENGTH GATE, which is the point of keying that gate on
 * the version rather than the digest. `length_gate.csv` has no pass for
 * 0.1.8 until `tools/linklen.py` records one, and `tools/linktable.py`
 * refuses to sweep without it - so the length axis is proven again on this
 * code before any performance figure taken from it is believed.
 *
 * WHAT IT SHIPPED WITH is the wedge below, which 0.1.9 closes.
 */
/*
 * 0.1.9: THE WEDGE THAT NEEDED A REFLASH.
 *
 * 0.1.8's chip-select test left a paused exchange alone for as long as the
 * pause lasted, with NO BOUND. That is right while the controller refills its
 * queue and wrong for one state: the two ends armed at different lengths,
 * where no completion arrives to arm the next exchange and nothing else arms
 * the engine. Returning from 65536 bytes to the fallback the link wedged
 * there, and the only cure was a person reflashing the part.
 *
 * IT IS A RACE, NOT A CLOCK. An earlier draft of this block said the fault was
 * core-clock dependent and that the fast rung lost. It is not: 480 MHz failed
 * that return 3 times in 4, 240 MHz 1 in 1, 120 MHz passed 2 of 2, 64 MHz
 * failed one and passed two, and every rung below passed every time. The clock
 * shifts the odds and does not decide the outcome. The counted table is in
 * docs/MEASURED.md; the story it replaced was built from two failures in a row
 * at one rung.
 *
 * THE FIX IS THAT THE BOUND IS PROGRESS RATHER THAN TIME. A refill pause ends
 * by itself, so the question is not how long chip select has been asserted but
 * whether the outstanding-frame count has moved since the last poll - and
 * those polls are 50 milliseconds apart where a refill is microseconds. A
 * count frozen across consecutive polls has stopped whatever the chip-select
 * level says, so the level no longer decides anything and is kept as a
 * counter. A pause the controller will end is still waited out without a
 * bound, which is the property that must not be lost.
 *
 * AND THE VERDICT IS ONE PER RUN, NOT ONE PER POLL, which is where the
 * withdrawn attempt went wrong rather than in its bound. That version called
 * `x8h7x_note_stopped` on every firing; it spends a settling-window credit,
 * the frozen condition recurs every poll for as long as the controller has not
 * followed a change, and all 256 credits went in one switch - 261 were counted
 * - so the length reverted before the controller could follow and 65536 bytes
 * stopped establishing 3 attempts out of 3. Here a stop re-arms and asks for a
 * clock, and the length is only abandoned once a run of recoveries has
 * produced no valid exchange.
 *
 * AND IT CANNOT NEED A REFLASH AGAIN. If no length this end chooses restores
 * exchanges within about thirty seconds, the part restarts with a reason in a
 * register the reset does not clear, and `whoami` reports it. A wedge now
 * explains itself after the fact instead of being rediscovered as a dead link.
 * See BOOTEPOCH_REASON_WEDGE.
 *
 * `stall_frozen` and `stall_giveup` are published for the same reason the
 * 0.1.8 counters were: the first climbing alone is the repair working, both
 * climbing is a length the other end is not following to.
 *
 * NOT A PAIRING BUMP, for the same reasons 0.1.8 was not. The wire format, the
 * word width, the check field and the fallback are untouched - this changes
 * only when this end gives up on an exchange that has stopped. It takes a
 * number because the length gate is keyed on the version, and a code change
 * left at 0.1.8 would be swept on 0.1.8's attestation: `tools/linktable.py`
 * accepts a pass recorded against another BUILD of the same version, which is
 * right for a rung series differing by a clock divider and wrong for this.
 *
 * WHAT 0.1.9 GOT WRONG, found by sweeping it: see 0.1.10 below.
 */
/*
 * 0.1.10: THE WEDGE FIX, WITHOUT THE DATA IT COST.
 *
 * 0.1.9 closed the wedge and broke the data. It read the chip-select level
 * and let it decide NOTHING, treating a count frozen across consecutive polls
 * as stopped whether or not the controller still held the transfer. Swept at
 * 32 MHz that produced 533 short exchanges, 544 transmit underruns and 535
 * check errors - one event counted three ways, this side re-arming under a
 * live transfer, which `dma_reload` does by disabling the stream.
 *
 * 512 BYTES CARRIED IT WORST, which is the length that would: 128 words is
 * two controller queue loads, so it has exactly one refill pause and that
 * pause sits in the middle of a short exchange. Measured against 0.1.8 point
 * for point at the same rung:
 *
 *   512 bytes, 16.7 MHz    0.000% of checks bad on 0.1.8    1.405% on 0.1.9
 *   512 bytes, 12.5 MHz    0.000%                           0.544%
 *
 * 0.1.8 drove about 1500 checks at each of those points, where a 1.4% rate
 * predicts twenty errors, so its zeros were a measurement and not a gap. The
 * regression is real and it is this side's doing.
 *
 * THE CORRECTION IS THAT THE LEVEL CHOOSES THE BOUND AND NOT THE VERDICT.
 * Chip select asserted means cutting the exchange cuts a live one, so that
 * case waits 200 polls - about ten seconds, three orders of magnitude past
 * any queue refill and past the 400 milliseconds that broke 0.1.9. Released
 * means nothing is in flight, so 8 polls is enough and recovery is free.
 * Neither end of that is a guess: both come from the two measurements above.
 *
 * AND THE ESCALATIONS ARE COUNTED IN POLLS, not in recoveries, because those
 * two bounds differ by twenty-five times and a limit in recoveries would have
 * meant twenty seconds down one path and eight minutes down the other.
 *
 * `stall_stranded` is published alongside `stall_frozen`, because it is the
 * count of the only case that can still cost an exchange - and it is what
 * would have shown 0.1.9's regression as it happened rather than a sweep
 * later.
 *
 * WHAT 0.1.10 STILL COST, found by sweeping it: see 0.1.11 below.
 */
/*
 * 0.1.11: TWO STORES OUT OF THE ARMING WINDOW.
 *
 * 0.1.9 and 0.1.10 both lost data at 512 bytes and the stall logic was not
 * the reason. Measured at a 32 MHz core and a 12.5 MHz bus, five runs each in
 * the SAME 1.5-second window 0.1.8 used:
 *
 *   0.1.8     0 bad checks of 1454
 *   0.1.10    4, 10, 16, 35 and 47 of about 1400 - 0.28% to 3.29%
 *
 * So it was not the longer window exposing something old, which was the first
 * explanation and had to be tested before anything else: the same window
 * gives 0.1.8 a clean cell and 0.1.10 a dirty one. And `stall_frozen` and
 * `stall_stranded` stayed FLAT across all five of the long runs, so the
 * verdict never fired - the cost was in the arming, not the recovery.
 *
 * THE FIRST EXPLANATION WAS WRONG AND IS KEPT BECAUSE THE REFUTATION IS THE
 * RESULT. 0.1.10 cleared two stall-path statics inside `arm_exchange`,
 * between the transfer size and the enable, on cache lines that nothing else
 * touches between polls 50 milliseconds apart - so two cold line fills inside
 * the one window that function says must not be widened. Removing them
 * measured 0.000% to 0.038% where 0.1.10 measured 0.94% to 2.85%, which
 * looked conclusive.
 *
 * IT WAS NOT. A second build with those stores still removed, differing ONLY
 * in whether two diagnostic counters increment on every poll past the limit
 * or once on the crossing - a change in the idle thread that cannot touch the
 * arming path at all - measured 0.81% to 1.22%. Each image is reproducible:
 * the clean one was re-flashed after the dirty one and came back clean.
 *
 *   image 5ae2cd02   stores removed                      0.017 - 0.038%
 *   image 978331c5   and the counters moved into an if   0.813 - 1.215%
 *
 * SO THE REAL FINDING IS THAT 512 BYTES AT THIS RUNG IS DECIDED BY CODE
 * LAYOUT. The timing margin is thin enough that where the compiler puts the
 * hot path - instruction cache lines, branch alignment - moves the underrun
 * rate by thirty times. Both of this file's causal stories for 512 are
 * therefore suspect, and the one for 0.1.9 survives only because it had
 * counter evidence of its own: 533 short exchanges with `stall_frozen`
 * actually firing.
 *
 * WHAT 0.1.11 IS, THEN. Two changes that are right by inspection and neither
 * of which is claimed to fix 512: the stores are out of the arming window,
 * because cold-line stores do not belong in a window that races the
 * controller's falling edge; and the frozen counters increment once per
 * crossing, because counting every poll past the limit made them report 296
 * where 24 short exchanges had happened - the `flow_us` defect again, a loop
 * count wearing another unit.
 *
 * **512 BYTES AT 32 MHz IS NOT FIXED**, and the cause is in doubt rather than
 * located. Two suspects have been raised and both are now measured out:
 *
 *   THE ARMING, exonerated by its own instrument - 1319 cycles mean against
 *   1434 maximum over 116000 armings, so no tail, and a sporadic failure
 *   needs one.
 *
 *   THE STALL PATH, exonerated under load: across a 30-second 512-byte run
 *   `exchanges` rose 29464 and `stalls` rose 80. Its misfire - declaring a
 *   stop on every poll - is an IDLE-link effect, so a claim that spurious
 *   re-arms carry this link was wrong and is withdrawn here.
 *
 * What is left is that the two regimes track the IMAGE, reproducibly, with
 * no mechanism yet connecting layout to an underrun. Measure it again on one
 * image across lengths with `tools/linkcell.py`, never between images.
 *
 * ==========================================================================
 * THE VERSION IS PARKED AT 0.1.11 UNTIL 512 BYTES AT 32 MHz IS SORTED.
 * ==========================================================================
 *
 * Decided 2026-12-05. Images under this number will differ - the instrument
 * below arrived after the first of them - and they are told apart by hash,
 * which `m7load.py` records and `length_gate.csv` stores beside every pass.
 * The number stops moving because a version is worth something only when it
 * names an outcome, and the outcome being worked toward has not happened.
 *
 * WHAT THIS COSTS, AND IT IS ACCEPTED RATHER THAN OVERLOOKED: the length gate
 * is keyed on the VERSION, and `tools/linktable.py` accepts a pass recorded
 * against another BUILD of the same version with only a printed note. So
 * while this is parked, a sweep can run on the strength of a gate pass taken
 * from a different 0.1.11 image. That is the right trade for a number that
 * would otherwise move three times in an afternoon, and it is why the note
 * printed in that case names the attested image's digest.
 *
 * `X8H7_DWT_LSU` in x8h7_slave.c is the instrument, and the core's own
 * `DWT_LSUCNT` is what it reads: a layout-sensitive load-store stall is
 * precisely what that counter measures, which revives it for a different
 * reason than the timing peak it was first asked for and then retired.
 *
 * ==========================================================================
 * 0.1.12: THE PARK ENDS, ON A BASELINE RATHER THAN ON THAT OUTCOME.
 * ==========================================================================
 *
 * Decided 2026-12-07. Image `f2651ee8`, a 0.1.11 build, swept clean at every
 * point at 480, 240, 120 and 32 MHz, and carried 24 and 16 MHz only partway.
 * Tag `v0.1.11` marks the commit holding that sweep, and the source there
 * is what that image was built from. 0.1.12 starts with the loop multiplier
 * joining the runtime clock sequence, so 64 and 4 MHz can be commanded.
 * Because the length gate is keyed on the version, a pass recorded against
 * any 0.1.11 image does not admit a sweep of this one.
 *
 * ==========================================================================
 * 0.2.0: THE BRIDGED PERIPHERALS ANSWER AGAIN, AND THE M4 IS REACHABLE.
 * ==========================================================================
 *
 * 2026-12-08. The criterion this version marks: identifiers 0x01 to 0x07 are
 * answered - converter, pulse outputs, both CAN controllers, the serial port,
 * the clock and the pin expander - so Linux gets its devices back, and the
 * eight analog inputs replace the synthetic source as what `block` returns.
 * Verbs 0x80 to 0xBF are carried to the Cortex-M4. A minor rather than a
 * patch step because the host sees a different device set, not a fix.
 *
 * ==========================================================================
 * 0.2.1: THE BRIDGED PERIPHERALS ARE EXERCISED END TO END.
 * ==========================================================================
 *
 * 2026-12-08, the number chosen by the project's owner. What it carries over
 * 0.2.0: pulse-width capture served and outputs re-timed across core clock
 * changes; the serial port's status message (opcode 0x02), which lets the
 * host keep a transmit window so a write of any size arrives whole; and the
 * peripherals checked through Linux against outside sources - two analog
 * inputs against a source-measure unit, pin levels and edges, frames on a
 * bus with a second CAN node, serial loopback at the line rate, and the
 * clock alarm. Host driver patches 0028 to 0030 go with it. docs/MEASURED.md
 * holds every figure.
 */
#define FW_VERSION "0.2.1"

/*
 * The string the vendor's flashing script compares against what is in the
 * candidate image. Keeping the shape it expects means that script keeps
 * working rather than reflashing on every boot.
 */
static const char fw_version_string[] = "portenta-x8-m7 " FW_VERSION;

#define V_BLOCK  0x10u
#define V_STATS  0x11u
#define V_WIRE   0x12u
#define V_EXCH   0x13u
/* What this end does about the application frame's check field: 0 mandatory,
 * 1 optional, 2 ignored. Settable because the field is narrow on this
 * transport - the exchange beneath it already carries a hardware check - so
 * whether a second one is worth its cost is the application's decision.
 */
#define V_CRCPOL 0x14u
/*
 * Hold the back-pressure line asserted for a commanded number of
 * milliseconds, so the controller's half of the mechanism can be seen to
 * fire. In normal running the line is asserted for microseconds between an
 * exchange completing and the thread collecting it, and the controller looks
 * only when it is about to start a transfer - so it has never found the line
 * asserted, and a controller that cannot see the pin at all would look
 * exactly the same from here.
 */
#define V_FLOWHOLD 0x15u
/*
 * What this end would say about itself on the protocol channel, and what it
 * last heard the other end say. A verb for it because the channel's traffic
 * is one subframe per restart: without this the only way to see whether the
 * announcement mechanism works is to watch the wire at the moment it fires.
 */
#define V_PROTO    0x16u

/*
 * ==========================================================================
 * THE SIZED RETURN PATH, which is a measuring instrument and nothing else.
 * ==========================================================================
 *
 * WHY THE LINK CANNOT BE MEASURED WITHOUT IT. One exchange carries both
 * directions at once, and everything this firmware sends unprompted is tiny:
 * a status package of a few dozen bytes, and verb replies, each of which is
 * an answer to a question the other end asked. So every throughput figure
 * this project has ever taken filled the controller-to-coprocessor direction
 * and left the return direction nearly empty - which on a full-duplex
 * exchange is not a smaller measurement, it is a different one. A link that
 * is wire-limited and a link that is limited by whichever side's consumer
 * saturates first look identical until both directions carry payload.
 *
 * WHAT IT SENDS: a continuous counting pattern on the byte pipe, so many
 * payload bytes per exchange, until it is told zero.
 *
 * A COUNTER AND NOT A CONSTANT, because the pattern has to be checkable. A
 * block of one repeated byte proves bytes arrived; a counter that steps by
 * one and never restarts proves they arrived ONCE, IN ORDER and WITHOUT
 * REPETITION. That is the only instrument that would have caught what this
 * transport was doing until today: re-arming a slot whose contents had
 * already gone out, so the far end was handed the same subframes twice.
 * Against a counter a duplicate is a step backwards and a loss is a jump.
 *
 * IT CANNOT WEDGE THE LINK, unlike the flow-control hold: it adds payload to
 * exchanges that are happening anyway. If nothing reads the byte pipe the
 * controller's own queue fills and its driver counts the overflow, which is
 * that end's business and is reported there.
 */
#define V_TXFILL   0x17u

/*
 * The arming's cost in core cycles and in load-store stall cycles, which is
 * the instrument for the 512-byte underruns at a 32 MHz core, and the
 * magnitude of the short exchanges those underruns turn out to be. Its own
 * verb rather than more lines in `wire`, because that reply is one frame and
 * refused whole when it does not fit: MEASURED at 973 bytes of a 1016-byte
 * cap on 2026-12-05, so 43 bytes are left and five more lines there would
 * have stopped the verb answering. See `verb_dwt`.
 *
 * The figure in this comment was 133 bytes until it was measured off the
 * wire, and the one beside `spi_ovr` in `verb_wire` said 883 bytes with
 * about 130 left. Both were taken when they were written and neither was
 * retaken as the counters grew digits, which is the whole mechanism this
 * margin exists to guard against.
 */
#define V_DWT      0x18u

/*
 * Command the core clock, and report what the part is actually running at.
 *
 * ITS OWN VERB BECAUSE IT IS THE PROVENANCE OF EVERY OTHER FIGURE, not
 * because `wire` had no room. Once one image can run at any rung, the rung a
 * measurement was taken at stops being a property of the build and becomes
 * something the firmware has to say - `tools/rungs.py` already compares the
 * clock an image reports against the clock it was asked for, and that check
 * changes from a safety net into the only record of which rung a row belongs
 * to. A reader of `sweep_log.csv` needs that figure to come from one place.
 *
 * WITH NO ARGUMENT IT CHANGES NOTHING and reports. That is the form to use
 * when recording conditions, so taking the reading cannot perturb the rate it
 * is reading.
 *
 * THE ARGUMENT IS MEGAHERTZ AND `x8h7_coreclock_set` TAKES HERTZ, which is
 * the mistake `verb_exch` made with bytes and words and paid for on hardware
 * on 2026-12-04. The conversion is done once, at the call, with both
 * quantities named for their unit.
 */
#define V_CLK      0x19u

/*
 * THE BRIDGED PERIPHERALS' COUNTERS, AND THE M4 CHANNEL'S. Read-only, in the
 * `key value` grammar `wire` uses. One verb for both because both answer the
 * same question - what this firmware is doing on someone else's behalf - and
 * because the M4's state is what explains a routed verb that went unanswered.
 */
#define V_PERIPH   0x1Au

/*
 * THE DUAL-CONVERTER STREAM: ADC1 and ADC2 converting together, sent to the
 * host on the byte pipe as fast as the link carries. `start <code>` with a
 * sampling-time code 0..7, `stop`, or nothing for the counters alone. The
 * reply is always the counters, with `cmd_rc` saying what the command did,
 * so a capture holding the start and stop replies holds the whole run's
 * accounting. See m7/src/adcdual.c.
 */
#define V_ADCDUAL  0x1Bu

/* Requests for the M4's verbs passed across, and ones answered here instead
 * because the M4 could not be reached. */
static uint32_t m4_routed;
static uint32_t m4_refused;

static struct acq_slot g_slot;
static struct acq_stats g_acq_stats;
/*
 * THE STATE THE HOT PATH TOUCHES, in the tightly-coupled memory with the
 * buffers below it. `g_rx` holds the read offset, the length and the
 * counters that `parse_front` reads and writes on every byte, and the two
 * counter structures are incremented per frame and per subframe. Leaving
 * them in the bus-side memory would have left a cached access in the middle
 * of a path put here to have none.
 */
static struct linkv_counters g_verb_counters __dtcm_bss_section;
static struct x8h7_stats g_bus_stats __dtcm_bss_section;
static struct linkf_rx g_rx __dtcm_bss_section;
/*
 * ======================================================================
 * THE FRAMER'S BUFFERS LIVE IN THE TIGHTLY-COUPLED MEMORY
 * ======================================================================
 *
 * This core's default RAM is the 512 KB AXI static memory in the D1 domain
 * - see `zephyr,sram` in the board's device tree - which reaches the rest of
 * the chip through the bus matrix and is therefore shared with every other
 * master on it. The one that matters here is the memory-access engine
 * streaming an exchange into `rx_buf` while this code is parsing the
 * previous one.
 *
 * The data tightly-coupled memory is 128 KB at 0x20000000 on a bus private
 * to the core, 64 bits wide and ZERO WAIT STATE at any core frequency. No
 * other master can reach it, so no other master can contend for it. That is
 * the whole reason to put these three here.
 *
 * WHICH BUFFERS MAY MOVE, AND WHICH MAY NOT. The engine cannot address the
 * tightly-coupled memories at all - the link is served by `dma1` through
 * `dmamux1`, a bus-matrix master with no path to them - so `rx_buf` and
 * `tx_buf` must stay in the AXI memory or the transfer does not merely slow
 * down, it fails. They also would not fit: each pair is 128 KB, the whole
 * of this region. These three are 1 KB each, are named by no engine
 * channel, and are only ever read and written by this core:
 *
 *   g_rx_buf   the framer copies arriving bytes into it, then re-reads them
 *              to find frames and to walk the check field
 *   g_tx_buf   verb replies are built in it
 *   g_out      replies wait in it until an exchange can carry them, and are
 *              copied from it into the outgoing buffer
 *
 * SO THE COPY STILL CROSSES THE BUS, ONCE, LINEARLY - which is the access a
 * cache line fill serves best - and everything after it runs against memory
 * nothing else touches: the per-byte parse checks and the check-field walk,
 * which the brackets put at 88% of a pass.
 *
 * ======================================================================
 * AND IT BOUGHT NOTHING MEASURABLE. THE MOVE WAS MADE TO TEST A THEORY
 * AND THE THEORY WAS WRONG.
 * ======================================================================
 *
 * It was done to find out whether the frame layer's cost was being stalled
 * by the memory-access engine streaming an exchange on the same bus. The
 * frame layer's nanoseconds per byte, 16384-byte exchanges on a 60 MHz core,
 * before and after the move:
 *
 *   link MHz    6.25   8.33   10.0    12.5   16.67   25.0
 *   AXI         2963   1148   1670   14242    2520   1773
 *   this        3133   1156   1663   20354    2657   1775
 *
 * Unchanged within noise at every ordinary clock, and the one anomalous
 * cell got WORSE. So contention is not what the frame layer is paying for,
 * and the per-byte cost is computation rather than stalling - which also
 * says the 12.5 MHz anomaly is something else again, still unexplained,
 * with no stall, drop, resync or negotiation counter moving under it.
 *
 * THE BUFFERS STAY HERE ANYWAY, for reasons that are not performance: it
 * frees 3 KB of the region the engine does contend for, and the declaration
 * it needed - `zephyr,dtcm` in the board device tree - fixes a trap for
 * whoever uses this section tag next. Without that chosen node the
 * architecture's linker script omits its whole tightly-coupled group, and
 * the tag silently places into FLASH: measured at 0x08009d28 with the region
 * reporting zero bytes used, on buffers this firmware writes every byte that
 * arrives. The build succeeded and the image grew by exactly these three
 * buffers; only the map file showed it.
 */
static uint8_t g_rx_buf[LINKF_MAX_FRAME] __dtcm_bss_section;
static uint8_t g_tx_buf[LINKF_MAX_FRAME] __dtcm_bss_section;

/*
 * Outbound bytes waiting for the master to collect them. The bus master
 * decides when an exchange happens, so this side can only queue.
 *
 * SIZED TO A WHOLE FRAME, NOT TO AN EXCHANGE. The frame layer can produce a
 * frame of LINKF_MAX_FRAME, and the whoami answer alone is 258 bytes framed -
 * measured 2026-11-29 - so a queue the size of one exchange cannot hold it.
 * It could not hold it, `queue_out` dropped it with nothing to show for the
 * drop, and `whoami` therefore got no answer at all while every counter in
 * the path said the request had been served. g_out_dropped exists so the next
 * one is visible.
 *
 * The queue is drained across as many exchanges as it takes: see
 * x8h7_build_outgoing.
 */
/*
 * HOW MUCH MAY WAIT FOR AN EXCHANGE, raised from one frame.
 *
 * At one frame the queue could never hold more than a single subframe's
 * worth, so a long exchange had nothing to fill it with even once the
 * builder above learned to emit several. Eight frames lets a burst of
 * replies queue and lets a filled exchange carry more than one.
 *
 * NOT THE EXCHANGE CEILING, deliberately. Sixty-four kilobytes would be
 * capacity for a producer that does not exist: the only thing that queues
 * here today is verb replies, and the acquisition seam that would produce
 * more is still synthetic. Sizing for a load nobody generates would put
 * the number beyond what any measurement here could justify - and it would
 * push this buffer out of the tightly-coupled memory, which holds 128 KB
 * and is shared with the framer's two.
 */
#define G_OUT_BYTES   (8u * LINKF_MAX_FRAME)

static uint8_t g_out[G_OUT_BYTES] __dtcm_bss_section;
static size_t g_out_len;
static uint32_t g_out_dropped;
static struct k_spinlock g_out_lock;

/*
 * The return-path generator's state. See the note beside V_TXFILL.
 *
 * `g_fill_bytes` is how many payload bytes to add per exchange, and zero is
 * off. `g_fill_next` is the next byte of the counting pattern and is NOT
 * reset between exchanges - that continuity is the whole point, because it is
 * what makes a duplicate or a gap visible at the far end.
 *
 * THE PATTERN IS WRITTEN ONCE AND READ FROM AN OFFSET. `g_fill_ring` holds
 * the counting sequence 0, 1, ... 255, 0, 1, ... for one subframe past a full
 * cycle, so the run of `take` bytes starting at any value `v` is
 * `&g_fill_ring[v]`, and the builder copies it straight into the slot.
 *
 * It replaced a scratch page refilled one byte at a time before every
 * subframe. Sampling the program counter at a 65536-byte exchange put about
 * 70% of the 410 us frame build on that loop and about 20% on the copy after
 * it, and the build is what the host's request waits on once the host's own
 * check field is fast (`t_held` 125 us on driver 0026). Filled on the first
 * use, because nothing reads it before the generator is switched on.
 */
#define G_FILL_RING_BYTES  (256u + X8H7_PEER_SUBPKT_MAX)

static uint32_t g_fill_bytes;
static uint8_t g_fill_next;
static uint64_t g_fill_total;
static uint8_t g_fill_ring[G_FILL_RING_BYTES];
static bool g_fill_ring_ready;

/*
 * ONE PENDING REPLY FOR THE IDENTITY PERIPHERAL.
 *
 * Separate from the byte pipe's queue above, because the two are different
 * shapes. The pipe is a stream: bytes accumulate and go out in whatever
 * subframe carries them. Identity is request and response: the application
 * processor asks a question and waits for an answer with the SAME opcode, so
 * the reply has to keep its opcode and cannot be appended to a stream.
 *
 * ONE SLOT, NOT A QUEUE. The driver sends one request and blocks until it is
 * answered or its two-second timeout expires, so a second request cannot be
 * outstanding. A slot that is already full means the previous answer has not
 * been collected yet, which is counted rather than queued - a second answer
 * to a question nobody is still asking is of no use to anyone.
 *
 * Guarded by `g_out_lock`, the same lock as the pipe, so that one exchange's
 * worth of outgoing state is decided atomically.
 */
#define H7_REPLY_MAX 32u
static uint8_t g_h7_reply[H7_REPLY_MAX];
static uint16_t g_h7_reply_len;
static uint8_t g_h7_reply_opcode;
static bool g_h7_reply_pending;
static uint32_t g_h7_reply_dropped;

static uint64_t now_us(void)
{
	return (uint64_t)k_ticks_to_us_floor64(k_uptime_ticks());
}

static uint64_t uptime_ms(void)
{
	return (uint64_t)k_uptime_get();
}

/* ------------------------------------------------------------------ verbs */

static uint8_t verb_block(void *ctx, const uint8_t *args, uint16_t args_len,
                          uint8_t *out, size_t out_cap, size_t *out_len)
{
	struct acq_block blk;
	size_t n = 0;

	ARG_UNUSED(ctx);
	ARG_UNUSED(args);

	if (args_len != 0u) {
		return LINKV_S_BAD_ARGS;
	}
	if (!acq_slot_take(&g_slot, &blk)) {
		/* An OK with no payload would be read as a block of zero
		 * samples, which is a measurement nobody made. */
		return LINKV_S_FAILED;
	}
	if (acq_encode(&blk, out, out_cap, &n) != ACQ_OK) {
		return LINKV_S_TOO_BIG;
	}
	*out_len = n;
	return LINKV_S_OK;
}

/*
 * The transport's counters. Declared here rather than in a header because the
 * transport is the only other file in this image, and a header for two
 * accessors would be ceremony.
 */
#include "x8h7_xchg.h"
const struct x8h7x_stats *x8h7_xchg_stats(void);
uint32_t x8h7_arm_failures(void);
/* The peripheral's fault flags, counted apart, and the magnitude of the last
 * short exchange. Added 2026-12-04 because the lumped counter behind them was
 * incremented and published nowhere, so a length above the fallback failed
 * with nothing on the link able to say which fault stopped the transfer. */
uint32_t x8h7_spi_spurious(void);
uint32_t x8h7_spi_ovr(void);
uint32_t x8h7_spi_resets(void);
uint32_t x8h7_spi_udr(void);
uint32_t x8h7_spi_fre(void);
uint32_t x8h7_spi_modf(void);
uint16_t x8h7_short_armed_words(void);
uint16_t x8h7_short_moved_words(void);
uint16_t x8h7_first_short_armed_words(void);
uint16_t x8h7_first_short_moved_words(void);
uint16_t x8h7_first_short_in_force_words(void);
uint32_t x8h7_bad_hdr_first(void);
uint32_t x8h7_bad_hdr_last(void);
uint16_t x8h7_bad_hdr_first_words(void);
uint16_t x8h7_bad_hdr_last_words(void);
uint32_t x8h7_bad_hdr_count(void);
int x8h7_short_seen(void);
void x8h7_recarve(uint32_t *applied, uint32_t *deferred);
uint32_t x8h7_stall_paused(void);
uint32_t x8h7_build_unsized(void);
void x8h7_stall_wedge(uint32_t *frozen, uint32_t *stranded,
		      uint32_t *giveups);
void x8h7_dwt_arming(uint32_t *n, uint32_t *cyc_tot, uint32_t *cyc_max,
		     uint32_t *lsu_tot, uint32_t *lsu_max, uint32_t *lsu_sat);
uint32_t x8h7_stall_wedges(void);
void x8h7_stall_seen(uint32_t *edges, uint32_t *armed, uint32_t *remaining);
/* Whether the edge count above is being kept at all - see X8H7_NSS_COUNT. */
int x8h7_nss_counted(void);
void x8h7_check_counts(uint32_t *errors, uint32_t *dropped);
int x8h7_check_field(void);
uint32_t x8h7_exchange_bytes(void);
int x8h7_command_exchange(uint16_t n);
void x8h7_rx_counts(uint32_t *oversize, uint32_t *dropped, uint32_t *parked);
void x8h7_rx_ring(uint32_t *depth, uint32_t *stride, uint32_t *free_slots,
                  uint32_t *high);
void x8h7_tx_ring(uint32_t *depth, uint32_t *full, uint32_t *free_slots,
                  uint32_t *high, uint32_t *empty, uint32_t *blocked);
void x8h7_m4_state(int *bcm4, int *released);
uint32_t x8h7_rx_arena_bytes(void);
uint32_t x8h7_stalls(void);
uint32_t x8h7_flow_holdoff(void);
int x8h7_flow_held(void);
int x8h7_flow_hold(uint32_t ms);
int x8h7_flow_hold_remaining(void);
void x8h7_load_us(uint32_t *isr_us, uint32_t *thread_us);
void x8h7_work_us(uint32_t *iters, uint32_t *consume_us, uint32_t *build_us);

/*
 * WHERE THE PARSE COST ACTUALLY GOES.
 *
 * The thread-level brackets put 1373 of 1432 microseconds of a pass into
 * `x8h7_consume_incoming` at a 1024-byte exchange, and 325 into the same
 * call at 16384 bytes - for the SAME 1016 payload bytes, because the byte
 * pipe caps one write at 1024 whatever the exchange length. A per-byte cost
 * cannot do that, so these two split the call further.
 *
 * `verb_cycles` NESTS INSIDE `feed_cycles`: the frame layer calls on_frame
 * as it completes each frame. So the framer's own work is the difference,
 * and reporting the two separately rather than the difference is what lets
 * a reader see that the nesting was accounted for.
 *
 * DECLARED HERE, ABOVE THE VERB THAT REPORTS THEM, rather than beside the
 * functions that write them further down - which is where they were first
 * put, and the build refused it.
 */
static uint64_t feed_cycles;
static uint64_t verb_cycles;

/*
 * HOW MUCH THERE WAS TO DO, so the cost above can be divided by it.
 *
 * Every per-exchange figure this firmware reports has been read as a cost
 * for about 990 payload bytes, which was verified only at a 1024-byte
 * exchange - the length where the exchange itself is the limit. Nothing
 * caps how many of the host's 1024-byte writes accumulate into ONE longer
 * exchange, so a 16384-byte exchange may carry several times as much, and
 * at a slow clock the host has longer to queue more. If so, the cost that
 * appeared to track the exchange period was tracking the work, and these
 * two counters are what tells those apart.
 */
static uint32_t feed_bytes;
static uint32_t feed_frames;

static inline void add_cycles(uint64_t *acc, uint32_t started)
{
	*acc += (uint64_t)(uint32_t)(k_cycle_get_32() - started);
}

/*
 * ======================================================================
 * THE TRANSPORT SAYING WHAT IT IS, ON ITS OWN CHANNEL
 * ======================================================================
 *
 * Neither end of this link announced a restart and neither end looked for
 * one, which is the defect behind a day lost more than once: the other end
 * holding a negotiated exchange length and a half-finished handoff from a
 * coprocessor that had been replaced underneath it.
 *
 * Two numbers answer two different questions and must not be folded into
 * one:
 *
 *   `epoch` is identity. It changes when this core restarts and at no other
 *   time. A reader seeing a value it does not hold knows that everything it
 *   cached is void.
 *
 *   `rate_bps` is capability, and it is MEASURED rather than derived. The
 *   core clock was the first candidate and is the wrong thing to report: it
 *   makes the reader compute a rate from ingredients it has no business
 *   knowing - cycles a byte, what the check policy costs, the exchange
 *   length. One measured number accounts for all of them without modeling
 *   any of them, and this image has been measuring it all along.
 *
 * Folding both into one field would leave a reader unable to tell "throw
 * everything away" from "the rate moved", and this core throttles.
 *
 * WHAT THE RATE IS DIVIDED BY, and it is not the whole thread cost. An idle
 * link still exchanges, so charging the empty exchanges against zero
 * payload would report a capability that falls while nothing is being
 * asked of it. The denominator is the framer's own cost for bytes it was
 * actually given - `feed_cycles` with the nested verb work taken back out,
 * because what a verb costs depends on what was asked for rather than on
 * how many bytes carried the request.
 */
#define RATE_MIN_BYTES 4096u    /* below this the average is noise */
#define STATUS_PERIOD  K_SECONDS(1)

static struct links_peer g_peer;
static char g_status_buf[LINKS_MAX_PACKAGE];
static size_t g_status_len;
static bool g_status_due;
static uint32_t g_status_sent;
static uint32_t g_status_deferred;
static uint32_t g_status_rx;
static uint32_t g_rate_bps;
static uint32_t g_rate_gen;

static void status_due(void)
{
	k_spinlock_key_t key = k_spin_lock(&g_out_lock);

	g_status_due = true;
	k_spin_unlock(&g_out_lock, key);
}

/*
 * Prepared here and copied under the lock, so that the builder - which runs
 * in the window between the controller starting an exchange and this side
 * arming the next one - does no formatting of its own. The scratch buffer is
 * static rather than automatic because the work queue's stack is 1 KB and
 * this would be a quarter of it; only this function writes it, and its two
 * callers cannot run at once (main runs before the work item is scheduled,
 * and the work queue serializes the rest).
 *
 * Returns true when what this end would say has changed since the last
 * build, which is what the periodic caller uses to decide whether to say it
 * again. Comparing the bytes rather than watching each field means a field
 * added later is announced without anything else being taught about it.
 */
static bool status_build(void)
{
	static char scratch[LINKS_MAX_PACKAGE];
	struct links_builder b;
	k_spinlock_key_t key;
	uint32_t epoch = bootepoch_count();
	uint32_t now = x8h7_exchange_bytes();
	size_t len = 0u;
	bool changed;

	links_begin(&b, scratch, sizeof(scratch));

	/*
	 * An epoch of zero means the counter could not be advanced, and the
	 * key is left out rather than sent as a zero: an epoch that never
	 * changes reads as a core that never restarts, which is the one
	 * conclusion this channel exists to prevent.
	 */
	if (epoch != 0u) {
		(void)links_add_u32(&b, LINKS_KEY_EPOCH, epoch);
		(void)links_add_u32(&b, LINKS_KEY_EPOCH_VALID,
		                    bootepoch_kept() ? 1u : 0u);
	}

	/*
	 * Absent until enough bytes have crossed to average over, which is
	 * the honest state on the first exchange after boot. `rate_gen` is
	 * what lets a reader hold a rate across packages that do not carry
	 * one.
	 */
	if (g_rate_bps != 0u) {
		(void)links_add_u32(&b, LINKS_KEY_RATE_BPS, g_rate_bps);
		(void)links_add_u32(&b, LINKS_KEY_RATE_GEN, g_rate_gen);
	}

	(void)links_add(&b, LINKS_KEY_CRC_POLICY,
	                linkf_crc_policy_name(linkf_rx_crc_policy(&g_rx)));
	/*
	 * IN BYTES, BECAUSE THAT IS THE UNIT THE PEER ANNOUNCES THIS KEY IN.
	 *
	 * The driver writes `exchange_max` from its own byte-counted ceiling -
	 * see the status package in
	 * kernel/x8h7/0018-let-each-end-say-what-it-is-and-when-it-restarted
	 * .patch - and this end sent the word-counted constant raw. Read off
	 * the board on 2026-12-05: `peer_exchange_max 65536` from the driver
	 * beside `pkg exchange_max 16384` from here, for one link with one
	 * ceiling.
	 *
	 * The cost is that this end declares a quarter of what it can carry,
	 * so a consumer that sizes its requests from the announcement - which
	 * is what the announcement is for - would refuse every length above
	 * 16384 as beyond the far end's ceiling.
	 *
	 * THE SAME FAULT WAS FOUND AND FIXED SIXTY LINES BELOW AND THIS SITE
	 * WAS MISSED: see the note at the `wire` verb's `exchange_max`, where
	 * two figures "were printed out of the word-counted constants and read
	 * 16384 and 64". That pass corrected the sites it opened. The
	 * constant now carries its unit in its name so the compiler walks
	 * every use.
	 */
	(void)links_add_u32(&b, LINKS_KEY_EXCHANGE_MAX,
	                    (uint32_t)X8H7X_EXCHANGE_MAX_WORDS
	                    * X8H7_WORD_BYTES);

	/*
	 * LEFT OUT WHILE IT IS ZERO, which is its state at boot: the exchange
	 * structure is given its length inside x8h7_bus_start(), and this
	 * function runs before that so the announcement can ride the first
	 * exchange. An absent key says this end is not reporting a length
	 * yet, which is so; a zero says it is clocking no bytes at all.
	 *
	 * MEASURED ON THE BOARD 2026-12-02, before this guard existed. The
	 * announcement went out carrying `exchange_now 0`, the driver
	 * compared it against its own 1024 and logged "set exchange_bytes to
	 * match or the link carries nothing" - about a link that was at that
	 * moment carrying 1026-byte transfers with no check errors. Acting on
	 * that instruction is what would have broken it.
	 */
	if (now != 0u) {
		(void)links_add_u32(&b, LINKS_KEY_EXCHANGE_NOW, (uint32_t)now);
	}

	if (links_finish(&b, &len) != LINKS_OK) {
		len = 0u;
	}

	key = k_spin_lock(&g_out_lock);
	changed = (len != g_status_len) ||
	          (len > 0u && memcmp(g_status_buf, scratch, len) != 0);
	if (len > 0u) {
		memcpy(g_status_buf, scratch, len);
	}
	g_status_len = len;
	k_spin_unlock(&g_out_lock, key);

	return changed;
}

/*
 * Re-measure, and mark a package due when the figure has moved enough to be
 * worth another subframe.
 *
 * A sixteenth is the threshold, which is wide on purpose: the measurement is
 * a running average over the life of the run, so it drifts by small amounts
 * continuously and a tighter bound would announce the drift rather than a
 * change in what this end can do.
 */
static void rate_sample(void)
{
	uint64_t feed = feed_cycles;
	uint64_t verb = verb_cycles;
	uint32_t bytes = feed_bytes;
	uint32_t hz = (uint32_t)sys_clock_hw_cycles_per_sec();
	uint64_t cost;
	uint64_t rate;
	uint32_t moved;

	if (bytes < RATE_MIN_BYTES || hz == 0u) {
		return;
	}
	if (feed <= verb) {
		/*
		 * The two counters are read without a lock, and the bus
		 * thread writes them, so a pair read across one update can
		 * come back inconsistent. That shows up as the nested cost
		 * exceeding the one it nests in, and the sample is dropped
		 * rather than yielding a rate from numbers that were never
		 * true together. The next tick is a second away.
		 */
		return;
	}
	cost = feed - verb;
	if (cost == 0u) {
		return;
	}

	rate = ((uint64_t)bytes * (uint64_t)hz) / cost;
	if (rate > 0xFFFFFFFFu) {
		rate = 0xFFFFFFFFu;
	}

	moved = (uint32_t)rate;
	if (g_rate_bps == 0u) {
		g_rate_bps = moved;
		g_rate_gen++;
		return;
	}

	if (moved > g_rate_bps) {
		if ((moved - g_rate_bps) <= (g_rate_bps >> 4)) {
			return;
		}
	} else {
		if ((g_rate_bps - moved) <= (g_rate_bps >> 4)) {
			return;
		}
	}

	g_rate_bps = moved;
	g_rate_gen++;
}

static void status_work_fn(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(g_status_work, status_work_fn);

static void status_work_fn(struct k_work *work)
{
	ARG_UNUSED(work);

	/*
	 * Sampled before building, so a tick that moves the rate puts the new
	 * figure into the package this tick sends rather than into the one
	 * after it.
	 *
	 * ONE RULE FOR WHEN TO SPEAK: the package goes out when its bytes
	 * differ from the ones last prepared. That is what carries a
	 * correction out unasked, which the rate's own threshold did not do -
	 * MEASURED ON THE BOARD 2026-12-02, where the boot announcement's
	 * `exchange_now 0` stood on the driver's side for the rest of the run
	 * because the only thing that marked a package due was the rate
	 * moving, and the rate had not yet been measured at all. The
	 * corrected package was prepared every second and never sent.
	 */
	rate_sample();
	if (status_build()) {
		status_due();
	}
	(void)k_work_schedule(&g_status_work, STATUS_PERIOD);
}

/*
 * ======================================================================
 * THE PART'S OWN TEMPERATURE, IN MILLIDEGREES, OR A REASON.
 * ======================================================================
 *
 * A NEGATIVE VALUE IS NOT A COLD PART. It says the reading could not be
 * taken, and the two have to be distinguishable: a sensor that reported a
 * plausible number while not working would have that number believed, and a
 * reader would conclude the part is cool when nothing has measured it.
 *
 *   -1  the device never became ready, so the driver or its converter did
 *       not initialize
 *   -2  the sample could not be fetched
 *   -3  the sample could not be converted to a value
 *
 * Read on demand rather than polled. It is wanted beside a measurement, and
 * a background poller would put a converter sequence inside the arming
 * window this transport exists to keep empty.
 */
#define DIE_TEMP_NOT_READY   (-1)
#define DIE_TEMP_NO_FETCH    (-2)
#define DIE_TEMP_NO_VALUE    (-3)

static int32_t die_temp_millidegrees(void)
{
#if DT_HAS_COMPAT_STATUS_OKAY(st_stm32_temp_cal)
	const struct device *dev = DEVICE_DT_GET_ONE(st_stm32_temp_cal);
	struct sensor_value val;

	if (!device_is_ready(dev)) {
		return DIE_TEMP_NOT_READY;
	}
	if (sensor_sample_fetch(dev) != 0) {
		return DIE_TEMP_NO_FETCH;
	}
	if (sensor_channel_get(dev, SENSOR_CHAN_DIE_TEMP, &val) != 0) {
		return DIE_TEMP_NO_VALUE;
	}
	/* val1 is whole degrees, val2 is millionths. */
	return (int32_t)(val.val1 * 1000 + val.val2 / 1000);
#else
	return DIE_TEMP_NOT_READY;
#endif
}

static uint8_t verb_stats(void *ctx, const uint8_t *args, uint16_t args_len,
                          uint8_t *out, size_t out_cap, size_t *out_len)
{
	int n;

	ARG_UNUSED(ctx);
	ARG_UNUSED(args);
	ARG_UNUSED(args_len);

	n = snprintk((char *)out, out_cap,
	             "blocks %u\nrejected %u\ngap_us %llu\nfilled %u\n"
	             /* `unknown_type` was counted in the frame layer and
	              * reported nowhere, which is how a test came to
	              * difference it and read zero either way. Added
	              * 2026-12-01, with the frames it is a subset of.
	              */
	             "overwritten %u\nframes %u\nunknown_type %u\n"
	             "crc_errors %u\nresyncs %u\n"
	             "superframes %u\nbus_check_errors %u\nbus_malformed %u\n"
	             "requests %u\nout_dropped %u\n"
	             /*
	              * ===========================================================
	              * THE RECOVERY DETECTOR'S WORST RUN, AND THE BYTES THAT FED
	              * IT. HERE RATHER THAN IN `wire` FOR A MEASURED REASON.
	              * ===========================================================
	              *
	              * `wire` was 977 bytes of a 1016-byte buffer on 2026-12-06
	              * and returns `LINKV_S_TOO_BIG` rather than truncating, so
	              * these six lines would have stopped it answering at all.
	              * They sit beside `bus_check_errors` and `bus_malformed`
	              * anyway, which are the counters that count the failures the
	              * bytes below are samples of.
	              *
	              * `idle_run_max` IS WHAT `reverts` CANNOT SAY. A revert needs
	              * eight consecutive invalid exchanges, so a length failing in
	              * isolated bursts and a length failing constantly both report
	              * zero reverts - and on 2026-12-05 the second was read for
	              * the first. A maximum of one says the link is working
	              * between failures; a maximum of seven says the detector is
	              * being missed rather than not provoked.
	              *
	              * `bad_hdr_first` AND `bad_hdr_last` ARE FOUR BYTES EACH,
	              * little-endian, of a header that would not parse: `size` in
	              * the low half, its check in the high half, the check being
	              * the size exclusive-ored with 0x5555. This is the branch
	              * that reverts 512 through 4096 under load, which
	              * `docs/returnpath.md` records as unexplained - and no
	              * counter can separate a header shifted by a byte from one
	              * that is all zeros from one whose check alone is wrong.
	              * Those want different repairs. A zero here with a non-zero
	              * `bad_hdr` means the bytes really were zero.
	              */
	             "idle_run_max %u\nbad_hdr %u\n"
	             "bad_hdr_first 0x%08x\nbad_hdr_first_words %u\n"
	             "bad_hdr_last 0x%08x\nbad_hdr_last_words %u\n",
	             (unsigned)g_acq_stats.blocks,
	             (unsigned)g_acq_stats.rejected,
	             (unsigned long long)g_acq_stats.gap_us,
	             (unsigned)g_acq_stats.filled_sets,
	             (unsigned)g_slot.overwritten,
	             (unsigned)g_rx.stats.frames,
	             (unsigned)g_rx.stats.unknown_type,
	             (unsigned)g_rx.stats.crc_errors,
	             (unsigned)g_rx.stats.resyncs,
	             (unsigned)g_bus_stats.superframes,
	             (unsigned)g_bus_stats.check_errors,
	             (unsigned)g_bus_stats.malformed,
	             (unsigned)g_verb_counters.requests,
	             (unsigned)g_out_dropped,
	             (unsigned)x8h7_xchg_stats()->idle_run_max,
	             (unsigned)x8h7_bad_hdr_count(),
	             (unsigned)x8h7_bad_hdr_first(),
	             (unsigned)x8h7_bad_hdr_first_words(),
	             (unsigned)x8h7_bad_hdr_last(),
	             (unsigned)x8h7_bad_hdr_last_words());
	if (n < 0 || (size_t)n >= out_cap) {
		return LINKV_S_TOO_BIG;
	}
	*out_len = (size_t)n;
	return LINKV_S_OK;
}

/*
 * What the transport did, emitted raw.
 *
 * THESE ARE THE NUMBERS THAT DISTINGUISH THE FAILURE MODES, and each one was
 * earned by a failure that looked like something else:
 *
 *   exchanges      both phases completed in order. Zero here with a busy
 *                  controller means the arming window is being missed.
 *   resyncs        a phase ended at an unexpected length. A few at startup are
 *                  normal; a count that tracks `exchanges` means this side is
 *                  losing step every time.
 *   short_header   the controller released slave-select before four bytes.
 *                  This is the signature of arming too late - on hardware it
 *                  showed as TSIZE 4 with one frame outstanding.
 *   short_payload  the controller skipped or truncated the payload phase,
 *                  which it does deliberately when it has nothing to send and
 *                  accidentally when it rejected our header's checksum.
 *   tx_empty       an exchange was armed with nothing built, so it carried an
 *                  empty superframe. It was called `overruns` and the
 *                  previous superframe was clocked AGAIN instead, which
 *                  delivered every subframe in it twice - described in that
 *                  comment as "harmless once".
 *   arm_failures   the engine refused a reload. This side's fault, not the
 *                  bus's, and it is counted separately for that reason.
 */
static uint8_t verb_wire(void *ctx, const uint8_t *args, uint16_t args_len,
                         uint8_t *out, size_t out_cap, size_t *out_len)
{
	const struct x8h7x_stats *p = x8h7_xchg_stats();
	uint32_t check_errors = 0;
	uint32_t check_dropped = 0;
	uint32_t exchanges = 0;
	uint32_t rx_oversize = 0;
	uint32_t rx_dropped = 0;
	uint32_t rx_parked = 0;
	uint32_t rx_depth = 0;
	uint32_t rx_stride = 0;
	uint32_t rx_free = 0;
	uint32_t rx_high = 0;
	uint32_t tx_depth = 0;
	uint32_t tx_full = 0;
	uint32_t tx_free = 0;
	uint32_t tx_high = 0;
	uint32_t tx_empty = 0;
	uint32_t tx_blocked = 0;
	int m4_bcm4 = 0;
	int m4_released = 0;
	uint32_t isr_us = 0;
	uint32_t thread_us = 0;
	uint32_t thread_iters = 0;
	uint32_t consume_us = 0;
	uint32_t build_us = 0;
	uint32_t in_force = x8h7_exchange_bytes();
	uint32_t wedge_frozen = 0;
	uint32_t wedge_stranded = 0;
	uint32_t wedge_giveups = 0;
	int n;

	ARG_UNUSED(ctx);
	ARG_UNUSED(args);

	x8h7_stall_wedge(&wedge_frozen, &wedge_stranded, &wedge_giveups);

	if (args_len != 0u) {
		return LINKV_S_BAD_ARGS;
	}

	/*
	 * The field names follow the single-phase machine. `resyncs`,
	 * `short_header` and `short_payload` were reported here while the
	 * exchange had two phases; with one there is one way to come up
	 * short, and reporting three counters that could only ever move
	 * together would be three chances to read a link fault as three
	 * faults.
	 */
	x8h7_check_counts(&check_errors, &check_dropped);
	x8h7_rx_counts(&rx_oversize, &rx_dropped, &rx_parked);
	x8h7_rx_ring(&rx_depth, &rx_stride, &rx_free, &rx_high);
	x8h7_tx_ring(&tx_depth, &tx_full, &tx_free, &tx_high, &tx_empty,
	             &tx_blocked);
	x8h7_m4_state(&m4_bcm4, &m4_released);
	/*
	 * THE LOAD FIGURES ARE RUNNING TOTALS, NOT A PERCENTAGE, and that is
	 * deliberate. A percentage needs a window, and this side has no way to
	 * know which window the reader cares about; totals plus `uptime_ms`
	 * let the reader difference two reports and get the load over exactly
	 * the interval they measured. Reporting a percentage computed here
	 * would be the load since boot, which for a link that has been idle
	 * most of its life is a number nobody asked for.
	 */
	x8h7_load_us(&isr_us, &thread_us);
	x8h7_work_us(&thread_iters, &consume_us, &build_us);
	/*
	 * SAMPLED HERE, BESIDE `thread_iters`, AND NOT IN THE ARGUMENT LIST
	 * BELOW - because the two are a matched pair and the whole point of
	 * them is that they are equal.
	 *
	 * Reading `exchanges` from the statistics during the format put
	 * several exchanges' worth of time between the two samples, so on a
	 * busy link the later one was always the larger: 18280 against 18273
	 * at the 120 MHz rung, read as seven exchanges nobody serviced. The
	 * detector that cannot miss was reporting a loss that had not
	 * happened, which sends a reader looking for a defect in the receive
	 * path that is not there - the same mistake the length field made
	 * when it was read once per line.
	 */
	exchanges = p->exchanges;
	n = snprintk((char *)out, out_cap,
	             "exchanges %u\nshort_exchanges %u\ntx_empty %u\n"
	             "arm_failures %u\nexchange_bytes %u\npayload_bytes %u\n"
	             "exchange_max %u\nexchange_fallback %u\n"
	             "sizes_taken %u\nsizes_refused %u\nsize_reverts %u\n"
	             /* THE SETTLING WINDOW, reported because it is the only
	              * way to see whether a length change is landing cleanly
	              * or only just inside the window. `settles` counts the
	              * changes that came into force; `settle_forgiven` counts
	              * the invalid exchanges they cost. Zero forgiven across
	              * many settles means the controller is following before
	              * a single exchange fails. */
	             "settles %u\nsettle_forgiven %u\n"
	             /* `rx_dropped` IS A TRAP, NOT A RATE. No packet is
	              * dropped: with no free slot the receive engine is not
	              * armed, so the exchange does not happen rather than
	              * happening and being discarded. Zero is the only value
	              * this has, and a nonzero one means the peripheral
	              * completed a transfer this side never armed - a defect
	              * here, not a busy link. `rx_parked` below is the figure
	              * that moves when the consumer is the limit. */
	             "rx_oversize %u\nrx_dropped %u\nstalls %u\n"
	             /* THE RECEIVE RING, which is what makes that zero
	              * structural rather than lucky.
	              *
	              * `rx_depth` is slots, `rx_slot_bytes` what each one
	              * spans, and `rx_arena_bytes` the fixed memory they are
	              * carved out of - so the depth can be checked against
	              * the memory that produced it rather than taken on
	              * trust. The depth is the arena divided by the length in
	              * force, so it CHANGES WITH THAT LENGTH and cannot be
	              * derived from any build constant a reader has.
	              *
	              * `rx_high` is the most slots ever in use at once. It is
	              * the field that says whether the depth is doing
	              * anything: at 1 the consumer never fell behind, and at
	              * `rx_depth` the next increment of load is where
	              * exchanges start being held off - which is the warning
	              * that arrives before a drop would have. */
	             /* `rx_parked` is times the engine was left unarmed
	              * because the consumer had not caught up. It is the
	              * receive side of the controller's `flow_pause` and it
	              * measures the mechanism working: the link was paced by
	              * this side's consumer, and nothing was lost doing it.
	              *
	              * `rx_ring_bytes` IS WHAT THE RING USES; `rx_arena_bytes`
	              * is what is reserved for it. They differ by a lot and
	              * are both worth printing: the reserve is sized so that
	              * the LARGEST negotiable exchange still divides into two
	              * slots, so at the length in force most of it is idle. A
	              * reader who saw only the reserve would think this
	              * transport spends 128 KB on a 4 KB ring; one who saw
	              * only the ring would not know why a longer exchange is
	              * accepted at all.
	              *
	              * AND NEITHER IS COMPARABLE TO THE CONTROLLER'S
	              * `ui_rx_bytes`. These hold whole exchanges that have
	              * arrived and not yet been parsed, on this side, in
	              * static memory. That one holds payload the controller
	              * has ALREADY parsed out of exchanges and queued for a
	              * userspace reader. Different stage, different side, and
	              * the two numbers answer different questions. */
	             "rx_depth %u\nrx_slot_bytes %u\nrx_free %u\nrx_high %u\n"
	             "rx_parked %u\nrx_ring_bytes %u\nrx_arena_bytes %u\n"
	             /* THE OTHER DIRECTION, in the same shape, because one
	              * exchange carries both at once and whichever side runs
	              * out of slots first stops the other. A report with five
	              * `rx_` fields and no `tx_` ones invites the conclusion
	              * that the link is understood.
	              *
	              * `tx_blocked` is the producer's twin of `rx_parked`:
	              * passes on which every outgoing slot was already built,
	              * so this side was ready to send faster than the wire
	              * would carry it. Nothing is lost - the payload waits a
	              * pass - so it is the signature of a saturated return
	              * direction rather than a fault. */
	             "tx_depth %u\ntx_full %u\ntx_free %u\ntx_high %u\n"
	             "tx_blocked %u\n"
	             /* Whether the other core was started by hardware, and so
	              * whether anything else is executing on this part while
	              * these figures are taken. It cannot be settled by this
	              * build - see prj.conf - so it is reported. */
	             "m4_bcm4 %d\nm4_released %d\n"
	             /* Back pressure: how often this side told the controller it
	              * was not ready, and whether it is saying so now.
	              *
	              * READ THEM AGAINST `rx_parked` AND `rx_high` BELOW, which
	              * are the same mechanism one step further on: the line is
	              * asserted while the ring has one slot left, and the engine
	              * is left unarmed when it has none. A climbing
	              * `flow_holdoff` is this side pacing the link, and it costs
	              * throughput and nothing else - no exchange is taken in
	              * that cannot be parsed. */
	             "flow_holdoff %u\nflow_held %d\n"
	             "declared_cap %u\ncheck_field %d\ncheck_errors %u\n"
	             "check_dropped %u\n"
	             /* THREAD ITERATIONS, against `exchanges` above. The two
	              * are equal when the thread services one exchange per
	              * pass; more iterations than exchanges means the per-pass
	              * cost derived from thread_us is overstated by that
	              * ratio, and fewer means exchanges completed with nobody
	              * reading them. Without this field thread_us/exchanges
	              * cannot be told apart from the exchange period, which
	              * is what it came to equal at a low core clock.
	              *
	              * consume_us and build_us bracket the two places the
	              * work is, so what is left of thread_us is everything
	              * else in the pass rather than an unattributed total.
	              */
	             /* Inside consume_us: the frame layer's feed, and the verb
	              * dispatch nested inside that. The framer's own work is
	              * feed_us minus verb_us, and consume_us minus feed_us is
	              * the superframe walk that reached it.
	              */
	             "thread_iters %u\nconsume_us %u\nbuild_us %u\n"
	             "feed_us %u\nverb_us %u\n"
	             "feed_bytes %u\nfeed_frames %u\n"
	             "isr_us %u\nthread_us %u\nuptime_ms %u\ncpu_hz %u\n"
	             "die_temp_mc %d\n"
	             /* The frame check field's policy on THIS end, with the
	              * two counters only a relaxed policy can move. Reported
	              * so the combination in force across the two ends is
	              * readable rather than assumed from whatever was last
	              * commanded.
	              */
	             "frame_crc %s\nframe_crc_accepted_bad %u\n"
	             "frame_crc_unchecked %u\n"
	             /* Times the framer squeezed its held bytes down to make
	              * room. It replaced a move per frame delivered with a
	              * move per bufferful, and this is the only place that
	              * difference is observable - without it the counter
	              * would be as unreadable as the controller's flow
	              * counters were when they lived on its device
	              * structure. */
	             "frame_compactions %u\nframe_parse_calls %u\n"
	             /*
	              * THE PERIPHERAL'S OWN FAULT FLAGS, apart rather than
	              * lumped, and the magnitude of the last short exchange.
	              *
	              * Every length above the fallback fails its check at the
	              * controller while this end reports the exchange short,
	              * and the counter that said which fault stopped the
	              * transfer was incremented and never published - so the
	              * failure could not be named from the link at all. These
	              * are read-only and cost one line each.
	              */
	             /*
	              * THREE LINES, AND THE FIRST ELEVEN DRAFTS OF THIS WERE
	              * NINE TOO MANY.
	              *
	              * This reply is built in one frame and refused whole with
	              * LINKV_S_TOO_BIG when it does not fit. The report was
	              * already close to 1016 bytes, so adding eleven
	              * diagnostic lines made the verb stop answering ONCE THE
	              * COUNTERS GREW ENOUGH DIGITS - it replied cleanly
	              * straight after a flash and refused later in the same
	              * session, which reads as a dead link rather than a
	              * report that outgrew its frame.
	              *
	              * So only what cannot be inferred stays: `spi_udr` and
	              * `spi_ovr` name which fault stopped a transfer, and
	              * `stall_paused` is the only evidence that a paused
	              * exchange was waited out rather than destroyed. The
	              * accessors for the rest are still there and a verb of
	              * their own is the place for them.
	              */
	             /*
	              * MEASURED MARGIN, so the next line added here is a
	              * decision rather than a surprise: RE-MEASURED off the
	              * wire on 2026-12-05 this reply is 973 bytes of a
	              * 1016-byte cap, leaving 43. It read 883 bytes with
	              * about 130 left when the four below were added, and
	              * the ninety bytes went into digits the counters grew -
	              * so this figure has to be retaken rather than quoted.
	              *
	              * AT 43 BYTES THERE IS NO ROOM FOR A FIELD HERE. The
	              * five short-exchange figures asked for on 2026-12-05
	              * would have needed about 138 and went to `verb_dwt`,
	              * which is a fifth of its cap. Eleven lines were added
	              * at once before and the verb began refusing itself
	              * whole once the counters grew digits, which reads from
	              * the host as a link that has died.
	              */
	             "spi_ovr %u\nspi_udr %u\nstall_paused %u\n"
	             "build_unsized %u\n"
	             /*
	              * THE WEDGE PATH, and these two are read together.
	              *
	              * `stall_frozen` climbing with `stall_giveup` at zero is
	              * the repair working: an outstanding count confirmed
	              * stopped across consecutive polls, re-armed, and the
	              * link carried on. Both climbing is a length the other
	              * end is not following to, which ends at the fallback.
	              *
	              * Four lines were added to this reply on 2026-12-04 after
	              * eleven overflowed it: it is built in ONE frame and
	              * refused whole with LINKV_S_TOO_BIG when it does not
	              * fit, which presented as a dead link once the counters
	              * grew digits. The measured margin was 883 bytes of 1016
	              * with those four, so these two fit with room; anything
	              * further added here needs that margin re-measured
	              * rather than assumed.
	              */
	             "stall_frozen %u\nstall_stranded %u\n"
	             /*
	              * ===============================================
	              * THIS REPLY IS 39 BYTES FROM ITS LIMIT. MEASURED
	              * 2026-12-06: 977 BYTES AGAINST A 1016-BYTE
	              * BUFFER.
	              * ===============================================
	              *
	              * `LINKF_MAX_PAYLOAD` is the cap and the code
	              * below returns `LINKV_S_TOO_BIG` rather than
	              * truncating - so one more counter does not
	              * corrupt the reply, it removes it, and the
	              * primary instrument for every link measurement
	              * stops answering at all.
	              *
	              * SO NEW COUNTERS GO IN `stats`, which has most of
	              * a kilobyte free. The six fields added for the
	              * recovery investigation on 2026-12-06 were
	              * written here first and moved for exactly this
	              * reason; they would have overflowed it by 78
	              * bytes.
	              */
	             "stall_giveup %u\n",
	             (unsigned)exchanges, (unsigned)p->short_exchanges,
	             (unsigned)p->tx_empty, (unsigned)x8h7_arm_failures(),
	             /*
	              * THE LENGTH IN FORCE, read from the transport rather
	              * than from the constant it booted with, and read ONCE
	              * into `in_force` above.
	              *
	              * Reading it per field let the completion handler change
	              * it between two lines of the same report, so a single
	              * capture could disagree with itself about the one number
	              * it exists to pin down - and every rate a reader derives
	              * from it would be wrong by that ratio.
	              */
	             (unsigned)in_force,
	             /* THE REGION, WHICH IS LESS THE CHECK WORD TOO. This read
	              * `in_force - X8H7_HDR_BYTES` and reported 252 at the
	              * 256-byte fallback where the superframe may really use
	              * 248, because the check field moved inside the
	              * transferred length on 2026-12-04. A reported capacity
	              * four bytes above the real one is what a host would size
	              * its writes against. */
	             (unsigned)(in_force - X8H7_HDR_BYTES - X8H7_CHECK_BYTES),
	             /* BYTES, like every other length in this report. These
	              * two were printed out of the word-counted constants and
	              * read 16384 and 64 beside an `exchange_bytes` of 256. */
	             (unsigned)((uint32_t)X8H7X_EXCHANGE_MAX_WORDS
	                        * X8H7_WORD_BYTES),
	             (unsigned)((uint32_t)X8H7X_EXCHANGE_FALLBACK
	                        * X8H7_WORD_BYTES),
	             (unsigned)p->sizes_taken, (unsigned)p->sizes_refused,
	             (unsigned)p->reverts,
	             (unsigned)p->settles, (unsigned)p->settle_forgiven,
	             (unsigned)rx_oversize, (unsigned)rx_dropped,
	             (unsigned)x8h7_stalls(),
	             (unsigned)rx_depth, (unsigned)rx_stride,
	             (unsigned)rx_free, (unsigned)rx_high,
	             (unsigned)rx_parked, (unsigned)(rx_depth * rx_stride),
	             (unsigned)x8h7_rx_arena_bytes(),
	             (unsigned)tx_depth, (unsigned)tx_full, (unsigned)tx_free,
	             (unsigned)tx_high, (unsigned)tx_blocked,
	             m4_bcm4, m4_released,
	             (unsigned)x8h7_flow_holdoff(), x8h7_flow_held(),
	             /*
	              * THE BUILD'S ABSOLUTE CAP, not the payload region.
	              *
	              * This briefly printed the region instead, which made it
	              * a duplicate of `payload_bytes` and identical at 1024 to
	              * every capture taken before - so the change of meaning
	              * was invisible and the two could no longer be compared.
	              * The field exists because the cap and the region once
	              * disagreed and every frame this side sent was discarded
	              * for it; reporting them as equal by construction retires
	              * the only way to see that again.
	              */
	             (unsigned)X8H7_MAX_DECLARED,
	             x8h7_check_field(),
	             (unsigned)check_errors, (unsigned)check_dropped,
	             (unsigned)thread_iters, (unsigned)consume_us,
	             (unsigned)build_us,
	             (unsigned)k_cyc_to_us_floor64(feed_cycles),
	             (unsigned)k_cyc_to_us_floor64(verb_cycles),
	             (unsigned)feed_bytes, (unsigned)feed_frames,
	             (unsigned)isr_us, (unsigned)thread_us,
	             (unsigned)k_uptime_get(),
	             (unsigned)sys_clock_hw_cycles_per_sec(),
	             (int)die_temp_millidegrees(),
	             linkf_crc_policy_name(linkf_rx_crc_policy(&g_rx)),
	             (unsigned)g_rx.stats.crc_accepted_bad,
	             (unsigned)g_rx.stats.crc_unchecked,
	             (unsigned)g_rx.stats.compactions,
	             (unsigned)g_rx.stats.parse_calls,
	             (unsigned)x8h7_spi_ovr(), (unsigned)x8h7_spi_udr(),
	             (unsigned)x8h7_stall_paused(),
	             (unsigned)x8h7_build_unsized(),
	             (unsigned)wedge_frozen, (unsigned)wedge_stranded,
	             (unsigned)wedge_giveups);
	if (n < 0 || (size_t)n >= out_cap) {
		return LINKV_S_TOO_BIG;
	}
	*out_len = (size_t)n;
	return LINKV_S_OK;
}

/*
 * Command the exchange length. The argument is decimal text, matching the
 * text every other verb here replies in, so it can be driven from a shell
 * without a client that knows a binary layout.
 *
 * THE REPLY IS CLOCKED AT THE OLD LENGTH. The new one is staged and comes
 * into force at the next arming, so the exchange carrying this reply is the
 * one that was already armed when the command arrived. A caller that changes
 * its own length before reading the reply will not receive it.
 *
 * AND THE REPLY IS NOT AN AGREEMENT. It says this side accepted the number
 * and will arm it next; it cannot say the controller is clocking the same
 * number, because nothing that crosses this link can - a reply can be lost
 * after being sent. What recovers a disagreement is the idle run on both
 * sides and the fallback they both know, not this message.
 */
static uint8_t verb_exch(void *ctx, const uint8_t *args, uint16_t args_len,
                         uint8_t *out, size_t out_cap, size_t *out_len)
{
	uint32_t want = 0u;
	uint16_t i;
	int digits = 0;
	int ok;
	int n;

	(void)ctx;

	for (i = 0u; i < args_len; i++) {
		uint8_t c = args[i];

		if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
			/* Trailing space is ordinary from a shell; a space
			 * between digits is not, and ends the number. */
			if (digits > 0) {
				break;
			}
			continue;
		}
		if (c < '0' || c > '9') {
			return LINKV_S_BAD_ARGS;
		}
		want = want * 10u + (uint32_t)(c - '0');
		digits++;
		/*
		 * Bounded while parsing rather than after. A length is at most
		 * five digits, and accumulating an unbounded run of them would
		 * wrap the accumulator and turn a refusal into an accepted
		 * number that is not the one sent.
		 */
		/*
		 * THE CEILING IS 65536 BYTES AND NO LONGER FITS 16 BITS, which
		 * is why this reads against the real bound rather than against
		 * 0xFFFF. The old guard refused the largest length the part can
		 * carry, as a parse error, before anything had a chance to
		 * accept it.
		 */
		if (digits > 5
		    || want > (uint32_t)X8H7X_EXCHANGE_MAX_WORDS * X8H7_WORD_BYTES) {
			return LINKV_S_BAD_ARGS;
		}
	}

	if (digits == 0) {
		return LINKV_S_BAD_ARGS;
	}

	/*
	 * ======================================================================
	 * THE ARGUMENT IS BYTES AND THE CALL TAKES WORDS. CONVERT HERE.
	 * ======================================================================
	 *
	 * This verb is the published interface and it has always been given a
	 * byte count - the controller's own module parameter is named
	 * `exchange_bytes` and the host writes the same number into both. But
	 * `x8h7_command_exchange` counts words, and said so in its own comment,
	 * while this passed the byte figure straight into it.
	 *
	 * What that did, found on hardware 2026-12-04:
	 *
	 *   asked 512    staged 512 WORDS, 2048 bytes, against a controller set
	 *                to 512 bytes - a real length disagreement, so the
	 *                controller's idle limit reverted it and the sweep read
	 *                "this end reads 256 after being set to 512"
	 *   asked 65536  65536 words is past the maximum of 16384, so it was
	 *                refused with a status the host printed as 0x03
	 *   asked 256    staged 1024 bytes, mismatched, and BOTH ends reverted
	 *                to the 256-byte fallback - which is the number the
	 *                caller asked for, so the agreement check passed and the
	 *                point was measured. The only length that appeared to
	 *                work was the one whose failure landed on the right
	 *                answer.
	 *
	 * So eight of nine lengths were refused and the ninth was a false pass.
	 */
	if ((want % X8H7_WORD_BYTES) != 0u) {
		/* Refused here rather than truncated by the division below,
		 * which would stage a length the caller never asked for. */
		ok = 0;
	} else {
		ok = x8h7_command_exchange((uint16_t)(want
						      / X8H7_WORD_BYTES));
	}

	n = snprintk((char *)out, out_cap,
	             /* ALL FOUR IN BYTES. `max` and `fallback` were printed
	              * straight out of the word-counted constants beside an
	              * `in_force` in bytes, so this reply read
	              * "in_force 256, max 16384, fallback 64" - three units in
	              * four lines, and a reader sizing a request against that
	              * max would ask for a quarter of what the part can carry.
	              */
	             "%s %u\nin_force %u\nmax %u\nfallback %u\n",
	             ok ? "staged" : "refused", (unsigned)want,
	             (unsigned)x8h7_exchange_bytes(),
	             (unsigned)((uint32_t)X8H7X_EXCHANGE_MAX_WORDS
	                        * X8H7_WORD_BYTES),
	             (unsigned)((uint32_t)X8H7X_EXCHANGE_FALLBACK
	                        * X8H7_WORD_BYTES));
	if (n < 0 || (size_t)n >= out_cap) {
		return LINKV_S_TOO_BIG;
	}
	*out_len = (size_t)n;
	return LINKV_S_OK;
}

/*
 * Choose what this end does about the application frame's check field.
 *
 * ARGUMENT IS 0, 1 OR 2 - mandatory, optional, ignored - as decimal text,
 * matching every other verb here so it can be driven from a shell.
 *
 * THIS VERB CANNOT TAKE THE LINK DOWN, unlike `exch`. The field is still
 * written on every frame this end sends whatever the policy is, so the two
 * ends' policies are independent and all nine combinations carry data. What
 * changes is only whether THIS end checks what arrives.
 *
 * AND THE REQUEST ITSELF IS CHECKED UNDER THE OLD POLICY, because the frame
 * carrying it was parsed before this ran. A request to stop checking is
 * therefore verified; a request to start checking is not. That asymmetry is
 * in the safe direction and is worth knowing rather than discovering.
 */
/*
 * flowhold <milliseconds>  -  assert the back-pressure line for that long.
 *
 * Zero releases it. The reply goes out before the hold takes effect in any
 * meaningful sense, because the exchange carrying it is already armed - so a
 * caller gets its acknowledgment and then the line stays down for the
 * commanded time.
 */
/*
 * Arm or disarm the return-path generator. The argument is payload bytes per
 * exchange in decimal; zero stops it.
 *
 * BOUNDED BY THE EXCHANGE LENGTH IN FORCE, not by a constant, because asking
 * for more than an exchange can carry is asking for something this cannot do:
 * the builder would add what fits and the rest would be silently absent from
 * the figure the caller thinks it set. Refused instead, with the length in
 * force reported back so the caller can ask again.
 */
static uint8_t verb_txfill(void *ctx, const uint8_t *args, uint16_t args_len,
                           uint8_t *out, size_t out_cap, size_t *out_len)
{
	uint32_t want = 0u;
	uint16_t i;
	int digits = 0;
	int n;
	uint32_t in_force = x8h7_exchange_bytes();
	/* Less the header AND the check word, which is the last word inside
	 * the transferred length since 2026-12-04. Filling to the old figure
	 * would write over the check field. */
	uint16_t region = (uint16_t)(in_force - X8H7_HDR_BYTES
				     - X8H7_CHECK_BYTES);
	uint64_t total_now = 0;

	(void)ctx;

	for (i = 0u; i < args_len; i++) {
		uint8_t c = args[i];

		if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
			if (digits > 0) {
				break;
			}
			continue;
		}
		if (c < '0' || c > '9') {
			return LINKV_S_BAD_ARGS;
		}
		want = want * 10u + (uint32_t)(c - '0');
		digits++;
		if (digits > 5 || want > (uint32_t)X8H7_MAX_SUPERFRAME) {
			return LINKV_S_BAD_ARGS;
		}
	}

	if (digits == 0) {
		return LINKV_S_BAD_ARGS;
	}
	if (want > region) {
		return LINKV_S_BAD_ARGS;
	}

	{
		k_spinlock_key_t key = k_spin_lock(&g_out_lock);

		g_fill_bytes = want;
		/* Taken under the lock with it: the builder adds to it from
		 * the same thread but inside its own critical section, and a
		 * 64-bit read torn across an update prints a figure that was
		 * never the total. */
		total_now = g_fill_total;
		/*
		 * THE PATTERN IS NOT RESTARTED HERE. A reader that was already
		 * following it would see the restart as a jump backwards,
		 * which is exactly the signature of a duplicated exchange -
		 * so arming or re-arming would look like the defect this is
		 * meant to detect. The counter runs from boot, and the reader
		 * synchronizes on whatever value it first sees.
		 */
		k_spin_unlock(&g_out_lock, key);
	}

	/*
	 * `fill_total` IS SIXTY-FOUR BITS WIDE AND WAS PRINTED THROUGH A
	 * THIRTY-TWO BIT CAST.
	 *
	 * It is the only measurement of how many bytes this side produced, and
	 * the host reconciles the pattern against it to size a loss - so the
	 * figure wrapping silently is a loss reported against a total that
	 * went backwards. At the ceiling this link reaches about 1.5 MB a
	 * second, which is four gibibytes in roughly forty-five minutes of
	 * saturated traffic, and the uptime here has passed thirty minutes
	 * routinely today.
	 *
	 * `tools/linkfill.py` works in modulo-2^32 deltas, so it survives one
	 * wrap inside a capture, and its `--seconds` is bounded at 30 for the
	 * same reason. Neither of those is a reason to keep printing a
	 * truncated number: the host's arithmetic cannot tell a wrap from a
	 * counter that was reset, and `%llu` is already used for `gap_us`
	 * sixty lines above, so the width costs nothing to carry.
	 */
	n = snprintk((char *)out, out_cap,
	             "fill_bytes %u\nexchange_bytes %u\npayload_bytes %u\n"
	             "fill_total %llu\n",
	             (unsigned)want, (unsigned)in_force, (unsigned)region,
	             (unsigned long long)total_now);
	if (n < 0 || (size_t)n >= out_cap) {
		return LINKV_S_TOO_BIG;
	}
	*out_len = (size_t)n;
	return LINKV_S_OK;
}

static uint8_t verb_flowhold(void *ctx, const uint8_t *args, uint16_t args_len,
                             uint8_t *out, size_t out_cap, size_t *out_len)
{
	uint32_t ms = 0u;
	uint16_t i;
	int digits = 0;
	int n;

	(void)ctx;

	for (i = 0u; i < args_len; i++) {
		uint8_t c = args[i];

		if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
			if (digits > 0) {
				break;
			}
			continue;
		}
		if (c < '0' || c > '9') {
			return LINKV_S_BAD_ARGS;
		}
		ms = ms * 10u + (uint32_t)(c - '0');
		digits++;
		if (digits > 5 || ms > 5000u) {
			return LINKV_S_BAD_ARGS;
		}
	}

	if (digits == 0) {
		return LINKV_S_BAD_ARGS;
	}

	if (!x8h7_flow_hold(ms)) {
		return LINKV_S_BAD_ARGS;
	}

	n = snprintk((char *)out, out_cap,
	             "flow_hold_ms %u\nflow_holdoff %u\n",
	             (unsigned)ms, (unsigned)x8h7_flow_holdoff());
	if (n < 0 || (size_t)n >= out_cap) {
		return LINKV_S_TOO_BIG;
	}
	*out_len = (size_t)n;
	return LINKV_S_OK;
}

static uint8_t verb_crcpol(void *ctx, const uint8_t *args, uint16_t args_len,
                           uint8_t *out, size_t out_cap, size_t *out_len)
{
	uint32_t want = 0u;
	uint16_t i;
	int digits = 0;
	int ok;
	int n;

	(void)ctx;

	for (i = 0u; i < args_len; i++) {
		uint8_t c = args[i];

		if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
			if (digits > 0) {
				break;
			}
			continue;
		}
		if (c < '0' || c > '9') {
			return LINKV_S_BAD_ARGS;
		}
		want = want * 10u + (uint32_t)(c - '0');
		digits++;
		if (digits > 2 || want > 99u) {
			return LINKV_S_BAD_ARGS;
		}
	}

	if (digits == 0) {
		return LINKV_S_BAD_ARGS;
	}

	ok = linkf_rx_set_crc_policy(&g_rx, (enum linkf_crc_policy)want);

	n = snprintk((char *)out, out_cap,
	             "%s %u\nin_force %s\naccepted_bad %u\nunchecked %u\n",
	             ok ? "taken" : "refused", (unsigned)want,
	             linkf_crc_policy_name(linkf_rx_crc_policy(&g_rx)),
	             (unsigned)g_rx.stats.crc_accepted_bad,
	             (unsigned)g_rx.stats.crc_unchecked);
	if (n < 0 || (size_t)n >= out_cap) {
		return LINKV_S_TOO_BIG;
	}
	*out_len = (size_t)n;
	return LINKV_S_OK;
}

/*
 * A peer field as text, or the word for not having been told.
 *
 * `struct links_peer` carries a presence flag per field because an absent
 * key and a zero are different claims - that distinction is the reason this
 * format exists rather than a packed structure with sentinel values. A
 * report that prints the held zero throws it away at the last step.
 *
 * MEASURED ON THE BOARD 2026-12-02: this verb printed `peer_epoch_valid 0`
 * about a driver that does not send that key at all, which reads as the far
 * end declaring its epoch untrustworthy. `peer_crc_policy` was already doing
 * this correctly, so the two halves of one report disagreed about what an
 * unreported field looks like.
 */
static const char *peer_u32(char *buf, size_t cap, int have, uint32_t value)
{
	if (!have) {
		return "unreported";
	}

	(void)snprintk(buf, cap, "%u", (unsigned)value);
	return buf;
}

/*
 * What this end would announce, and what it last heard announced at it.
 *
 * The package itself is echoed line by line under a `pkg` key, rather than
 * described, so that the bytes a reader would receive can be compared with
 * the bytes this end believes it is sending. A description of a format is
 * not evidence about it.
 *
 * The peer fields are read without taking the lock, the same way the other
 * counter verbs here read theirs: the bus thread writes them, so a report
 * can catch one mid-update. For a diagnostic that is the right trade -
 * holding the lock across a reply this long would put the formatting inside
 * the window the transport exists to keep empty.
 */
/*
 * THE ARMING'S COST, IN ITS OWN VERB RATHER THAN IN `wire`.
 *
 * `wire` is built into ONE frame and refused whole with LINKV_S_TOO_BIG when
 * it does not fit. It measures 883 bytes of a 1016-byte cap, and six more
 * lines whose counters grow digits would spend most of what is left - which
 * has already presented once as a dead link, when eleven added lines
 * overflowed it and the verb stopped answering. A verb of its own costs one
 * table row and leaves that margin alone.
 *
 * Read as DELTAS across one length's traffic, and never compared against
 * another image: see X8H7_DWT_LSU in x8h7_slave.c for why.
 */
static uint8_t verb_dwt(void *ctx, const uint8_t *args, uint16_t args_len,
                        uint8_t *out, size_t out_cap, size_t *out_len)
{
	uint32_t n = 0;
	uint32_t cyc_tot = 0;
	uint32_t cyc_max = 0;
	uint32_t lsu_tot = 0;
	uint32_t lsu_max = 0;
	uint32_t lsu_sat = 0;
	uint32_t edges = 0;
	uint32_t armed = 0;
	uint32_t remaining = 0;
	int len;

	(void)ctx;
	(void)args;
	(void)args_len;

	x8h7_dwt_arming(&n, &cyc_tot, &cyc_max, &lsu_tot, &lsu_max, &lsu_sat);
	x8h7_stall_seen(&edges, &armed, &remaining);

	/*
	 * `nss_edges` IS PRINTED AS A WORD WHEN IT IS NOT COUNTED.
	 *
	 * The slave-select interrupt that increments it is compiled out by
	 * default, because it arrives once per 32-bit word and ran 196,500
	 * times a second at the fallback length - see X8H7_NSS_COUNT in
	 * m7/src/x8h7_slave.c. A zero here would read as "no edges", which is
	 * the false clean this tree keeps paying for, and the host tools parse
	 * `name value` pairs only when the value is an integer - so a word
	 * makes the field absent to them rather than zero.
	 */
	char b_edges[12];

	if (x8h7_nss_counted()) {
		(void)snprintk(b_edges, sizeof(b_edges), "%u", (unsigned)edges);
	} else {
		(void)snprintk(b_edges, sizeof(b_edges), "off");
	}

	/*
	 * THE SHORT EXCHANGE'S MAGNITUDE, which named the failure at a 32 MHz
	 * core and could not be read over the link at all until now.
	 *
	 * Five accessors existed, were declared in this file, and were called
	 * by nothing - so the figures had to be lifted out of memory over the
	 * debug port to answer a question the link was carrying the whole
	 * time. They are here rather than in `wire` because that reply is
	 * built in ONE frame and refused whole when it does not fit: measured
	 * 2026-12-05 it is 973 bytes of a 1016-byte cap, so five more lines
	 * would push it past and the verb would stop answering. This reply is
	 * about 180 bytes, and `last_armed` and `last_remaining` beside them
	 * come off the same two registers.
	 *
	 * ALL FIVE PRINT AS A WORD WHEN NOTHING IS SHORT YET, for the reason
	 * x8h7_short_seen states: the first short exchange measured moved
	 * ZERO words, which is also what the field holds before any short
	 * exchange, so a number there cannot say which of the two it is.
	 *
	 * THE ARMED FIELDS ARE GATED ON THE SAME FLAG rather than on their
	 * own value, although a real short exchange is always armed for at
	 * least one word and a zero there could therefore have served as its
	 * own sentinel. Reasoning that a reading cannot occur is what put the
	 * ambiguity in the moved fields; one flag read by all five of them
	 * leaves nothing for a reader to infer.
	 */
	char b_s_armed[12];
	char b_s_moved[12];
	char b_fs_armed[12];
	char b_fs_moved[12];
	char b_fs_force[12];

	if (x8h7_short_seen()) {
		(void)snprintk(b_s_armed, sizeof(b_s_armed), "%u",
		               (unsigned)x8h7_short_armed_words());
		(void)snprintk(b_s_moved, sizeof(b_s_moved), "%u",
		               (unsigned)x8h7_short_moved_words());
		(void)snprintk(b_fs_armed, sizeof(b_fs_armed), "%u",
		               (unsigned)x8h7_first_short_armed_words());
		(void)snprintk(b_fs_moved, sizeof(b_fs_moved), "%u",
		               (unsigned)x8h7_first_short_moved_words());
		(void)snprintk(b_fs_force, sizeof(b_fs_force), "%u",
		               (unsigned)x8h7_first_short_in_force_words());
	} else {
		(void)snprintk(b_s_armed, sizeof(b_s_armed), "none");
		(void)snprintk(b_s_moved, sizeof(b_s_moved), "none");
		(void)snprintk(b_fs_armed, sizeof(b_fs_armed), "none");
		(void)snprintk(b_fs_moved, sizeof(b_fs_moved), "none");
		(void)snprintk(b_fs_force, sizeof(b_fs_force), "none");
	}

	/*
	 * THE ARENA RE-DIVISION, BOTH NUMBERS. `recarve_deferred` climbing
	 * while `recarve_applied` stays put means a ring is never idle at an
	 * arming, so no depth is ever gained - which is what had this
	 * mechanism removed on 2026-12-02.
	 *
	 * Publishing only the applied count would let a reader conclude the
	 * division was already right for the length in force, and go on
	 * attributing the controller's paused transfers to the wire while
	 * back pressure stayed asserted on every exchange.
	 */
	uint32_t recarve_applied = 0;
	uint32_t recarve_deferred = 0;

	x8h7_recarve(&recarve_applied, &recarve_deferred);

	len = snprintk((char *)out, out_cap,
	               "arm_n %u\narm_cyc_tot %u\narm_cyc_max %u\n"
	               "lsu_tot %u\nlsu_max %u\nlsu_sat %u\n"
	               "stall_wedges %u\nnss_edges %s\n"
	               "recarve_applied %u\nrecarve_deferred %u\n"
	               "last_armed %u\nlast_remaining %u\n"
	               "short_armed_words %s\nshort_moved_words %s\n"
	               "first_short_armed_words %s\n"
	               "first_short_moved_words %s\n"
	               "first_short_force_words %s\n"
	               /* Resets of the peripheral after an overrun, here
	                * because `wire` has no room. Climbing with `spi_ovr`
	                * is the recovery running; see `spi_ovr_since_arm`. */
	               "spi_resets %u\n"
	               "cpu_hz %u\n",
	               (unsigned)n, (unsigned)cyc_tot, (unsigned)cyc_max,
	               (unsigned)lsu_tot, (unsigned)lsu_max,
	               (unsigned)lsu_sat,
	               (unsigned)x8h7_stall_wedges(),
	               b_edges,
	               (unsigned)recarve_applied, (unsigned)recarve_deferred,
	               (unsigned)armed, (unsigned)remaining,
	               b_s_armed, b_s_moved,
	               b_fs_armed, b_fs_moved, b_fs_force,
	               (unsigned)x8h7_spi_resets(),
	               (unsigned)sys_clock_hw_cycles_per_sec());
	if (len < 0 || (size_t)len >= out_cap) {
		return LINKV_S_TOO_BIG;
	}
	*out_len = (size_t)len;
	return LINKV_S_OK;
}

static uint8_t verb_proto(void *ctx, const uint8_t *args, uint16_t args_len,
                          uint8_t *out, size_t out_cap, size_t *out_len)
{
	char b_epoch[12];
	char b_evalid[12];
	char b_rate[12];
	char b_gen[12];
	char b_max[12];
	char b_now[12];
	size_t used = 0;
	size_t i;
	size_t line;
	int n;

	(void)ctx;
	(void)args;
	(void)args_len;

	n = snprintk((char *)out, out_cap,
	             "epoch %u\nepoch_valid %u\nrate_bps %u\nrate_gen %u\n"
	             "package_bytes %u\nsent %u\ndeferred %u\ndue %u\n"
	             "received %u\npeer_packages %u\npeer_epoch %s\n"
	             "peer_epoch_held %u\npeer_epoch_valid %s\n"
	             "peer_restarts %u\npeer_rate_bps %s\npeer_rate_gen %s\n"
	             "peer_exchange_max %s\npeer_exchange_now %s\n"
	             "peer_crc_policy %s\npeer_unknown_keys %u\n"
	             "peer_malformed %u\n",
	             (unsigned)bootepoch_count(),
	             (unsigned)(bootepoch_kept() ? 1 : 0),
	             (unsigned)g_rate_bps, (unsigned)g_rate_gen,
	             (unsigned)g_status_len, (unsigned)g_status_sent,
	             (unsigned)g_status_deferred,
	             (unsigned)(g_status_due ? 1 : 0),
	             (unsigned)g_status_rx,
	             (unsigned)g_peer.packages,
	             peer_u32(b_epoch, sizeof(b_epoch), g_peer.have_epoch,
	                      g_peer.epoch),
	             (unsigned)g_peer.have_epoch,
	             peer_u32(b_evalid, sizeof(b_evalid),
	                      g_peer.have_epoch_valid, g_peer.epoch_valid),
	             (unsigned)g_peer.epoch_changes,
	             peer_u32(b_rate, sizeof(b_rate), g_peer.have_rate_bps,
	                      g_peer.rate_bps),
	             peer_u32(b_gen, sizeof(b_gen), g_peer.have_rate_gen,
	                      g_peer.rate_gen),
	             peer_u32(b_max, sizeof(b_max), g_peer.have_exchange_max,
	                      g_peer.exchange_max),
	             peer_u32(b_now, sizeof(b_now), g_peer.have_exchange_now,
	                      g_peer.exchange_now),
	             g_peer.have_crc_policy ? g_peer.crc_policy : "unreported",
	             (unsigned)g_peer.unknown_keys,
	             (unsigned)g_peer.malformed);
	if (n < 0 || (size_t)n >= out_cap) {
		return LINKV_S_TOO_BIG;
	}
	used = (size_t)n;

	/* The prepared package, one line at a time. */
	i = 0u;
	while (i < g_status_len) {
		for (line = i; line < g_status_len; line++) {
			if (g_status_buf[line] == '\n') {
				break;
			}
		}
		n = snprintk((char *)out + used, out_cap - used, "pkg %.*s\n",
		             (int)(line - i), &g_status_buf[i]);
		if (n < 0 || (size_t)n >= (out_cap - used)) {
			return LINKV_S_TOO_BIG;
		}
		used += (size_t)n;
		i = line + 1u;
	}

	*out_len = used;
	return LINKV_S_OK;
}

/*
 * WHY THE OUTCOME IS A WORD RATHER THAN A NUMBER. This reply is read by a
 * person at a shell and by `tools/rungs.py`, and three of the five outcomes
 * leave the part at a rate other than the one commanded. A numeric code would
 * put the burden of knowing which is which on every reader; the word says it.
 */
static const char *clk_status_text(int rc)
{
	switch (rc) {
	case X8H7_CLK_OK:          return "ok";
	case X8H7_CLK_UNREACHABLE: return "unreachable";
	case X8H7_CLK_ABOVE_BOOT:  return "above_boot";
	case X8H7_CLK_WAITSTATES:  return "waitstates";
	case X8H7_CLK_PARKED:      return "parked";
	case X8H7_CLK_DIVP_REFUSED: return "divp_refused";
	case X8H7_CLK_LOOP_STUCK:  return "loop_stuck";
	case X8H7_CLK_VOLTAGE:     return "voltage";
	default:                   return "unknown";
	}
}

static uint8_t verb_clk(void *ctx, const uint8_t *args, uint16_t args_len,
                        uint8_t *out, size_t out_cap, size_t *out_len)
{
	struct x8h7_clk_report r;
	struct x8h7_clk_trace t;
	uint32_t want_mhz = 0u;
	uint32_t hold_s = 0u;
	uint16_t i = 0u;
	int digits = 0;
	int hold_digits = 0;
	int rc = X8H7_CLK_OK;
	const char *status = "report";
	int n;

	(void)ctx;

	/*
	 * `clk keep` HOLDS THE RATE A TRIAL REACHED, and is recognized before
	 * the number parse because it is the one argument that is not one.
	 * Matched on the whole word rather than its first letter, so a
	 * mistyped rate cannot silently cancel a deadline the caller is
	 * relying on to get the part back.
	 */
	if (args_len >= 4u && args[0] == 'k' && args[1] == 'e' &&
	    args[2] == 'e' && args[3] == 'p') {
		status = x8h7_coreclock_keep() ? "kept" : "nothing_to_keep";
		goto report;
	}

	for (; i < args_len; i++) {
		uint8_t c = args[i];

		if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
			if (digits > 0) {
				break;
			}
			continue;
		}
		if (c < '0' || c > '9') {
			return LINKV_S_BAD_ARGS;
		}
		want_mhz = want_mhz * 10u + (uint32_t)(c - '0');
		digits++;
		/*
		 * Bounded while parsing. The highest rung is 480, so four
		 * digits is already past anything this part can run; letting
		 * the accumulator take an unbounded run of them would wrap it
		 * and turn a refusal into an accepted number that is not the
		 * one sent.
		 */
		if (digits > 4 || want_mhz > 1000u) {
			return LINKV_S_BAD_ARGS;
		}
	}

	/*
	 * A SECOND NUMBER IS THE DEADLINE IN SECONDS, and its absence means no
	 * deadline - so every caller written before this existed keeps the
	 * behavior it was written against.
	 *
	 * BOUNDED AT 300 BECAUSE IT IS A RECOVERY MECHANISM, not a schedule.
	 * The point of it is that a rung which kills the link releases the
	 * part by itself, and a deadline longer than a person waits before
	 * reaching for the debug port has stopped serving that purpose. The
	 * bound also keeps `K_SECONDS` far from overflowing its tick
	 * conversion, which an unbounded value read off the wire would not.
	 */
	for (; i < args_len; i++) {
		uint8_t c = args[i];

		if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
			if (hold_digits > 0) {
				break;
			}
			continue;
		}
		if (c < '0' || c > '9') {
			return LINKV_S_BAD_ARGS;
		}
		hold_s = hold_s * 10u + (uint32_t)(c - '0');
		hold_digits++;
		if (hold_digits > 3 || hold_s > 300u) {
			return LINKV_S_BAD_ARGS;
		}
	}

	if (digits > 0) {
		/* MEGAHERTZ IN, HERTZ OUT. The one conversion, named. */
		const uint32_t want_hz = want_mhz * 1000000u;

		/*
		 * ONE ENTRY POINT FOR BOTH, with a zero deadline meaning none,
		 * so there is no second copy of the sequence to keep in step.
		 */
		rc = x8h7_coreclock_set_for(want_hz, hold_s);
		status = clk_status_text(rc);
	}

report:

	/*
	 * READ AFTER THE CHANGE, so `clk_hz` is what the part is running at
	 * rather than what was asked for. On the refusal paths that is the old
	 * rate, and on the parked path it is the oscillator - in both cases
	 * the number a measurement should be labeled with.
	 */
	x8h7_coreclock_report(&r);

	/*
	 * Read after the report for the same reason the report is read after
	 * the change: if this attempt faulted, this reply is not what answers -
	 * the next boot's is, and then `clk_fault_step` is the field that says
	 * where it stopped.
	 */
	x8h7_coreclock_trace(&t);

	n = snprintk((char *)out, out_cap,
	             "clk_status %s\n"
	             "clk_hz %u\nclk_hclk_hz %u\nclk_divp %u\n"
	             "clk_boot_hz %u\nclk_loop_hz %u\n"
	             "clk_changes %u\nclk_unreachable %u\nclk_above_boot %u\n"
	             "clk_waitstates %u\nclk_parked %u\nclk_divp_refused %u\n"
	             "clk_loop_stuck %u\n"
	             /*
	              * THE TRIAL STATE. `clk_trial_armed 1` means the part
	              * returns to `clk_boot_hz` on its own unless `clk keep`
	              * arrives, and `clk_auto_reverts` is how many times it
	              * has. A rung that killed the link is counted here and
	              * nowhere else: the reply that would have reported it
	              * never reached anybody, so the count is the only record
	              * that the descent was tried at all.
	              */
	             "clk_trial_armed %u\nclk_trials %u\n"
	             "clk_auto_reverts %u\nclk_kept %u\n"
	             /* Core cycles, and they span three different rates - the
	              * old one, the oscillator and the new one - so this is an
	              * order of magnitude for the change's cost rather than a
	              * duration that converts to microseconds. */
	             "clk_last_cyc %u\n"
	             /*
	              * THE BREADCRUMB, WHICH SURVIVES WHAT THE COUNTERS ABOVE
	              * DO NOT. Those live in memory the startup code clears, so
	              * after the restart that a bad change causes they read the
	              * same as they do before the first attempt - which cost
	              * most of an afternoon on 2026-12-06 to establish by
	              * inference from register contents. These come from a
	              * section that is not cleared.
	              *
	              * `clk_trace_valid 0` means the block has never been
	              * written by this image and every field beside it is to be
	              * ignored. `clk_fault_step` is the step a previous attempt
	              * died at, and `m7/src/coreclock.h` names the numbers.
	              */
	             "clk_trace_valid %u\nclk_step %u\nclk_fault_step %u\n"
	             "clk_attempts %u\nclk_faults %u\n"
	             "clk_trace_target_hz %u\nclk_trace_from_hz %u\n"
	             "clk_trace_divp %u\n"
	             /*
	              * THREE REGISTERS AS THE SEQUENCE SAW THEM, IN HEX BECAUSE
	              * THEY ARE READ BIT BY BIT. Nothing outside the sequence can
	              * take these readings: it masks interrupts, stops the loop,
	              * writes, restarts it and waits for the lock, so by the time
	              * this reply is composed the loop is running again and the
	              * registers say what was left rather than what was passed
	              * through. On 2026-12-06 that gap turned a measured finding
	              * into a finding plus an inference.
	              *
	              * `clk_cr_off` should show `PLL1ON` and `PLL1RDY` clear,
	              * `clk_divr_written` should show the divider accepted with
	              * the loop stopped, and `clk_cr_on` should show the lock
	              * returned. They are the whole chain of the mechanism.
	              */
	             "clk_cr_off 0x%08x\nclk_divr_written 0x%08x\n"
	             "clk_cr_on 0x%08x\n"
	             /*
	              * THE VOLTAGE SCALE, decoded and raw. `clk_vos` is 0 to 3
	              * with 0 the overdrive scale, and 4 for a reading that names
	              * no scale. The two registers are what it was decoded from:
	              * scale 0 and scale 1 share a field value, so a reader
	              * checking the decoding needs `ODEN` beside it. The trace
	              * pair is the move the last attempt planned.
	              */
	             "clk_vos %u\nclk_vos_boot %u\n"
	             "clk_vos_changes %u\nclk_vos_stuck %u\n"
	             "clk_d3cr 0x%08x\nclk_pwrcr 0x%08x\n"
	             "clk_trace_vos_from %u\nclk_trace_vos_to %u\n"
	             /*
	              * THE MULTIPLIER, beside the divider above: `clk_loop_hz`
	              * is `clk_ref_hz` times `clk_muln`, and `clk_hz` is that
	              * over `clk_divp`. `clk_ref_hz 0` means the loop booted
	              * fractional and the multiplier is never changed.
	              */
	             "clk_muln %u\nclk_ref_hz %u\nclk_trace_muln %u\n",
	             status,
	             (unsigned)r.now_hz, (unsigned)r.hclk_hz, (unsigned)r.divp,
	             (unsigned)r.boot_hz, (unsigned)r.loop_hz,
	             (unsigned)r.changes, (unsigned)r.unreachable,
	             (unsigned)r.above_boot, (unsigned)r.waitstates,
	             (unsigned)r.parked, (unsigned)r.divp_refused,
	             (unsigned)r.loop_stuck,
	             (unsigned)r.trial_armed, (unsigned)r.trials,
	             (unsigned)r.auto_reverts, (unsigned)r.kept,
	             (unsigned)r.last_cyc,
	             (unsigned)(t.magic != 0u), (unsigned)t.step,
	             (unsigned)t.fault_step, (unsigned)t.attempts,
	             (unsigned)t.faults, (unsigned)t.target_hz,
	             (unsigned)t.from_hz, (unsigned)t.divp,
	             (unsigned)t.cr_after_off, (unsigned)t.divr_after_write,
	             (unsigned)t.cr_after_on,
	             (unsigned)r.vos, (unsigned)r.vos_boot,
	             (unsigned)r.vos_changes, (unsigned)r.vos_stuck,
	             (unsigned)r.d3cr, (unsigned)r.pwrcr,
	             (unsigned)t.vos_from, (unsigned)t.vos_to,
	             (unsigned)r.muln, (unsigned)r.ref_hz, (unsigned)t.muln);
	if (n < 0 || (size_t)n >= out_cap) {
		return LINKV_S_TOO_BIG;
	}
	*out_len = (size_t)n;
	return LINKV_S_OK;
}

static uint8_t verb_periph(void *ctx, const uint8_t *args, uint16_t args_len,
                           uint8_t *out, size_t out_cap, size_t *out_len)
{
	uint8_t section = 0u;
	size_t used;
	int n;

	ARG_UNUSED(ctx);

	/*
	 * ONE SECTION PER REPLY, chosen by an optional argument byte. Every
	 * counter at once is over two kilobytes and a reply is one frame, so
	 * the sections are sized to fit: see periph_report().
	 */
	if (args_len > 1u) {
		return LINKV_S_BAD_ARGS;
	}
	if (args_len == 1u) {
		section = args[0];
	}
	if (section < PERIPH_REPORT_SECTIONS) {
		n = periph_report((char *)out, out_cap, section);
		if (n < 0) {
			return LINKV_S_TOO_BIG;
		}
		*out_len = (size_t)n;
		return LINKV_S_OK;
	}
	if (section != PERIPH_REPORT_SECTIONS) {
		return LINKV_S_BAD_ARGS;
	}
	n = m4link_report((char *)out, out_cap);
	if (n < 0) {
		return LINKV_S_TOO_BIG;
	}
	used = (size_t)n;
	n = snprintk((char *)&out[used], out_cap - used,
	             "m4_routed %u\nm4_refused %u\n",
	             (unsigned)m4_routed, (unsigned)m4_refused);
	if (n < 0 || (size_t)n >= out_cap - used) {
		return LINKV_S_TOO_BIG;
	}
	*out_len = used + (size_t)n;
	return LINKV_S_OK;
}

static uint8_t verb_adcdual(void *ctx, const uint8_t *args,
                            uint16_t args_len, uint8_t *out, size_t out_cap,
                            size_t *out_len)
{
	char cmd[16];
	size_t i = 0u;
	size_t k = 0u;
	int rc = 0;
	int n;
	int used;

	(void)ctx;

	while (i < args_len && args[i] == ' ') {
		i++;
	}
	while (i < args_len && args[i] != ' ' && k + 1u < sizeof(cmd)) {
		cmd[k++] = (char)args[i++];
	}
	cmd[k] = '\0';
	while (i < args_len && args[i] == ' ') {
		i++;
	}

	if (strcmp(cmd, "start") == 0) {
		uint32_t code = 0u;
		int digits = 0;

		while (i < args_len && args[i] >= '0' && args[i] <= '9' &&
		       digits < 2) {
			code = code * 10u + (uint32_t)(args[i++] - '0');
			digits++;
		}
		rc = (digits == 0) ? -EINVAL : adcdual_start((uint8_t)code);
	} else if (strcmp(cmd, "stop") == 0) {
		rc = adcdual_stop();
	} else if (k != 0u) {
		return LINKV_S_BAD_ARGS;
	}

	n = snprintk((char *)out, out_cap, "cmd_rc %d\n", rc);
	if (n < 0 || (size_t)n >= out_cap) {
		return LINKV_S_TOO_BIG;
	}
	used = adcdual_report((char *)out + n, out_cap - (size_t)n);
	if (used < 0) {
		return LINKV_S_TOO_BIG;
	}
	*out_len = (size_t)n + (size_t)used;
	return LINKV_S_OK;
}

static const struct linkv_row verb_rows[] = {
	{ LINKV_V_WHOAMI, LINKV_OPEN, "whoami", whoami_app_verb },
	{ V_PERIPH,       LINKV_OPEN, "periph", verb_periph },
	{ V_BLOCK,        LINKV_OPEN, "block",  verb_block },
	{ V_STATS,        LINKV_OPEN, "stats",  verb_stats },
	{ V_WIRE,         LINKV_OPEN, "wire",   verb_wire },
	{ V_EXCH,         LINKV_OPEN, "exch",   verb_exch },
	{ V_CRCPOL,       LINKV_OPEN, "crcpol", verb_crcpol },
	{ V_FLOWHOLD,     LINKV_OPEN, "flowhold", verb_flowhold },
	{ V_TXFILL,       LINKV_OPEN, "txfill", verb_txfill },
	{ V_PROTO,        LINKV_OPEN, "proto",  verb_proto },
	{ V_DWT,          LINKV_OPEN, "dwt",    verb_dwt },
	{ V_CLK,          LINKV_OPEN, "clk",    verb_clk },
	{ V_ADCDUAL,      LINKV_OPEN, "adcdual", verb_adcdual },
};

static const struct linkv_table verb_table = {
	.rows = verb_rows,
	.count = ARRAY_SIZE(verb_rows),
	/* Nothing guarded yet. A NULL hook refuses every LINKV_AUTH verb, so
	 * the first verb that moves an output cannot ship without one. */
	.authorized = NULL,
	.ctx = NULL,
};

/* ------------------------------------------------- the inner frame layer */

/* Queue bytes for the master to collect on its next exchange. */
static void queue_out(void *ctx, const uint8_t *data, size_t n)
{
	k_spinlock_key_t key;

	ARG_UNUSED(ctx);

	key = k_spin_lock(&g_out_lock);
	if (g_out_len + n <= sizeof(g_out)) {
		memcpy(&g_out[g_out_len], data, n);
		g_out_len += n;
	} else {
		g_out_dropped++;
	}
	/*
	 * Dropped when full, and the frame layer at the far end sees a gap it
	 * cannot resynchronize past until the next complete frame arrives.
	 * The inner frames carry their own length and check field, so the host
	 * discards the partial one and counts it rather than misreading it.
	 */
	k_spin_unlock(&g_out_lock, key);
}

/*
 * WHERE THE PARSE COST ACTUALLY GOES.
 *
 * The thread-level brackets put 1373 of 1432 microseconds of a pass into
 * `x8h7_consume_incoming` at a 1024-byte exchange, and 325 into the same
 * call at 16384 bytes - for the SAME 1016 payload bytes, because the byte
 * pipe caps one write at 1024 whatever the exchange length. A per-byte cost
 * cannot do that, so these two split the call further.
 *
 * `verb_cycles` NESTS INSIDE `feed_cycles`: the frame layer calls on_frame
 * as it completes each frame. So the framer's own work is the difference,
 * and reporting the two separately rather than the difference is what lets
 * a reader see that the nesting was accounted for.
 */
/*
 * A reply this core writes on the M4's behalf, when the M4 cannot be asked.
 * Same shape as any verb reply - verb, sequence, status, reason - so the host
 * reads a refusal with a sentence in it rather than waiting out a timeout.
 */
static void m4_refuse(const uint8_t *payload, uint16_t len, const char *why)
{
	uint8_t body[3 + 64];
	size_t why_len = strlen(why);
	size_t n = 0;

	if (why_len > sizeof(body) - 3u) {
		why_len = sizeof(body) - 3u;
	}
	body[0] = payload[0];
	body[1] = (len >= 2u) ? payload[1] : 0u;
	body[2] = LINKV_S_FAILED;
	memcpy(&body[3], why, why_len);
	if (linkf_encode(LINKV_T_REPLY, body, 3u + why_len, g_tx_buf,
	                 sizeof(g_tx_buf), &n) == LINKF_OK) {
		queue_out(NULL, g_tx_buf, n);
	}
}

/*
 * Frames from the M4 are whole replies, one per message, so they go onto the
 * outbound stream as they are. Called from the inter-core channel's own
 * context; queue_out takes the stream's lock.
 */
static void on_m4_bytes(const uint8_t *data, size_t len)
{
	queue_out(NULL, data, len);
	x8h7_bus_kick();
}

static int on_frame(void *ctx, uint8_t type, const uint8_t *payload,
                    uint16_t len)
{
	uint32_t t0 = k_cycle_get_32();
	int rc;

	ARG_UNUSED(ctx);
	feed_frames++;

	/*
	 * THE M4's VERBS ARE PASSED ACROSS, re-framed whole, before this
	 * core's table sees them. See shared/m4route.h for the range.
	 */
	if (type == LINKV_T_REQUEST && len >= 1u &&
	    M4_VERB_IS_ROUTED(payload[0])) {
		size_t n = 0;
		const char *why = m4link_why_not();

		if (why != NULL) {
			m4_refused++;
			m4_refuse(payload, len, why);
		} else if (linkf_encode(type, payload, len, g_tx_buf,
		                        sizeof(g_tx_buf), &n) != LINKF_OK ||
		           m4link_send(g_tx_buf, n) != 0) {
			m4_refused++;
			m4_refuse(payload, len, "m4 channel refused the request");
		} else {
			m4_routed++;
		}
		add_cycles(&verb_cycles, t0);
		return 1;
	}
	rc = linkv_handle(&verb_table, &g_verb_counters, type, payload, len,
	                  queue_out, NULL, g_tx_buf, sizeof(g_tx_buf));
	add_cycles(&verb_cycles, t0);
	return rc;
}

/* ------------------------------------------------------ the bus peripherals */

/*
 * Hold an answer for the identity peripheral until an exchange can carry it.
 *
 * Called from the bus thread, with the lock taken here rather than by the
 * caller so that the one place that fills the slot is the one place that
 * knows the rule for a slot already full.
 */
static void h7_reply(uint8_t opcode, const uint8_t *data, uint16_t len)
{
	k_spinlock_key_t key;

	if (len > H7_REPLY_MAX) {
		len = H7_REPLY_MAX;
	}

	key = k_spin_lock(&g_out_lock);
	if (g_h7_reply_pending) {
		/* The previous answer has not gone out yet. Counted, not
		 * queued: see the note on the slot. */
		g_h7_reply_dropped++;
	} else {
		memcpy(g_h7_reply, data, len);
		g_h7_reply_len = len;
		g_h7_reply_opcode = opcode;
		g_h7_reply_pending = true;
	}
	k_spin_unlock(&g_out_lock, key);
}

/*
 * The unique identifier, as three 32-bit words in the order the silicon
 * presents them.
 *
 * READ FROM THE CHIP, not stored. The address is the one the part documents
 * for its unique identifier. A firmware carrying a built-in value would give
 * the same answer on every board flashed with that image, so anything using
 * this to tell one unit from another would see them all as one.
 */
static void h7_reply_uid(uint8_t opcode)
{
	const volatile uint32_t *uid = (const volatile uint32_t *)UID_BASE;
	uint32_t words[3];

	words[0] = uid[0];
	words[1] = uid[1];
	words[2] = uid[2];

	h7_reply(opcode, (const uint8_t *)words, (uint16_t)sizeof(words));
}

static int on_subframe(void *ctx, uint8_t periph, uint8_t opcode,
                       const uint8_t *data, uint16_t len)
{
	ARG_UNUSED(ctx);

	switch (periph) {
	case X8H7_PERIPH_UI:
		/* Our channel. The bytes are an inner frame stream, so they go
		 * to the frame layer rather than being interpreted here. */
		if (opcode == X8H7_OP_DATA) {
			uint32_t t0 = k_cycle_get_32();

			/* Counted BEFORE the feed, so a feed that throws
			 * bytes away still shows what it was given. */
			feed_bytes += len;
			linkf_rx_feed(&g_rx, data, len);
			add_cycles(&feed_cycles, t0);
		}
		return 1;

	case X8H7_PERIPH_H7:
		/*
		 * Identity, so the vendor's flashing script still works: it
		 * reads the version through this peripheral to decide whether
		 * to reflash, and a version it cannot read means it reflashes
		 * on every boot.
		 *
		 * THE REPLY CARRIES THE SAME OPCODE AS THE REQUEST. The
		 * driver matches on it - `rx_pkt.opcode == X8H7_H7_OC_FW_GET`
		 * - and discards anything else, so an answer with the wrong
		 * opcode is the same as no answer.
		 */
		switch (opcode) {
		case X8H7_OP_FW_VERSION:
			/* The driver requires size >= 1 and null-terminates
			 * at `data[size]`, so the length EXCLUDES the
			 * terminator. */
			h7_reply(opcode, (const uint8_t *)fw_version_string,
			         (uint16_t)strlen(fw_version_string));
			return 1;

		case X8H7_OP_GET_UID:
			/* Three 32-bit words, which is what the driver's own
			 * union for this reply is sized for. */
			h7_reply_uid(opcode);
			return 1;

		default:
			/* An identity opcode this firmware does not answer -
			 * counted by returning 0, so a request that goes
			 * unanswered is visible rather than looking like an
			 * idle bus. */
			return 0;
		}

	case X8H7_PERIPH_PROTOCOL:
		switch (opcode) {
		case X8H7_OP_STATUS:
			g_status_rx++;
			if (links_absorb(&g_peer, (const char *)data, len)) {
				/*
				 * The far end restarted, so whatever it knew
				 * about this one went with it. Answering
				 * without being asked is what closes the
				 * case this channel exists for: the end that
				 * did not restart is the one that has to
				 * speak up, and the end that did has no way
				 * of knowing it should ask.
				 *
				 * Marked under the same lock the builder
				 * clears it under. A plain store would race
				 * with that clear, and the set is the one
				 * that would be lost - leaving a restart
				 * unannounced, which is the whole failure.
				 */
				status_due();
			}
			return 1;

		case X8H7_OP_STATUS_GET:
			/*
			 * Asked for. The answer is the same package as the
			 * announcement rather than a different reply shape,
			 * so a missed announcement is recovered by asking
			 * rather than by a second code path that only runs
			 * when the first one failed.
			 */
			status_due();
			return 1;

		default:
			return 0;
		}

	case X8H7_PERIPH_ADC:
	case X8H7_PERIPH_PWM:
	case X8H7_PERIPH_FDCAN1:
	case X8H7_PERIPH_FDCAN2:
	case X8H7_PERIPH_UART:
	case X8H7_PERIPH_RTC:
	case X8H7_PERIPH_GPIO:
		/*
		 * The bridged peripherals. Copied onto a queue and served on
		 * their own thread, because nothing that waits on hardware may
		 * run here: see m7/src/periph.h.
		 */
		return periph_request(periph, opcode, data, len);

	default:
		/* A peripheral this firmware does not serve. Returning 0 has
		 * it counted, so traffic for a device we dropped is visible
		 * in the stats rather than looking like an idle bus. */
		return 0;
	}
}

/*
 * Build this side's half of an exchange.
 *
 * Called by the bus layer when the master starts one. Returns the superframe
 * length, which is the header alone when there is nothing to send - the
 * master initiates every exchange, so saying nothing has to be expressible.
 */
size_t x8h7_build_outgoing(uint8_t *buf, size_t cap)
{
	struct x8h7_builder b;
	k_spinlock_key_t key;
	size_t total = 0;
	size_t n;

	if (x8h7_begin(&b, buf, cap) != X8H7_OK) {
		return 0;
	}

	key = k_spin_lock(&g_out_lock);

	/*
	 * THE IDENTITY REPLY GOES FIRST, because something is blocked waiting
	 * for it with a two-second timeout, while the byte pipe is a stream
	 * whose bytes keep until the next exchange. If only one subframe fits,
	 * it should be the one with a reader behind it.
	 */
	if (g_h7_reply_pending) {
		if (x8h7_add(&b, X8H7_PERIPH_H7, g_h7_reply_opcode,
		             g_h7_reply, g_h7_reply_len) == X8H7_OK) {
			g_h7_reply_pending = false;
			g_h7_reply_len = 0;
		}
	}

	/*
	 * THE STATUS PACKAGE, WHEN ONE IS DUE - which for a run that is
	 * behaving is once, on the first exchange after boot.
	 *
	 * Second rather than first, because the identity reply has something
	 * blocked on a two-second timeout behind it while this has a
	 * subframe's worth of bytes and no deadline. Before the stream,
	 * because the stream will take every byte left and a package that
	 * waits for a quiet exchange on a busy link waits forever.
	 *
	 * Already formatted: the bytes were prepared outside this window, so
	 * what happens here is a length check and a copy.
	 */
	if (g_status_due && g_status_len > 0u) {
		if (x8h7_add(&b, X8H7_PERIPH_PROTOCOL, X8H7_OP_STATUS,
		             g_status_buf, (uint16_t)g_status_len)
		    == X8H7_OK) {
			g_status_due = false;
			g_status_sent++;
		} else {
			/* No room in this exchange. It stays due, so the
			 * announcement is late rather than lost, and the
			 * count says how often that happened. */
			g_status_deferred++;
		}
	}

	/*
	 * THE BRIDGED PERIPHERALS' ANSWERS, after the identity reply and the
	 * status package and before the stream. Each one has a reader in the
	 * host's kernel waiting on it with a timeout - a tenth of a second for
	 * a converter read - while the stream's bytes keep. A record that does
	 * not fit waits whole for the next exchange; see periph_out_drain().
	 */
	periph_out_drain(&b);

	/*
	 * AS MUCH OF THE STREAM AS FITS, AND THE REST KEEPS.
	 *
	 * The byte pipe carries no message boundaries, so a frame longer than
	 * one exchange is split and the far end reassembles from the inner
	 * frames' own lengths - it cannot tell a split from a slow writer.
	 * Sending all or nothing instead meant a 258-byte answer never left,
	 * because no exchange is that big: 244 bytes of stream is the most one
	 * subframe can declare at this exchange size.
	 */
	/*
	 * AS MANY SUBFRAMES AS FIT, NOT ONE AS LARGE AS FITS.
	 *
	 * This added a single subframe of `min(queued, room)`, and at any
	 * exchange longer than about a kilobyte that is a subframe the other
	 * end TRUNCATES - see X8H7_PEER_SUBPKT_MAX. The bytes past 1020 were
	 * handed to the wire, passed the check field, and were dropped inside
	 * the driver with nothing on this side to show it. Reachable before
	 * any of today's changes: the queue holds 1024 bytes, so a take of
	 * 1021 to 1024 lost its tail.
	 *
	 * An offset rather than a move per subframe: the queue is drained
	 * from the front and shifting it once at the end costs one move
	 * instead of one per subframe, which at a filled exchange is the
	 * difference between one and sixteen.
	 */
	n = g_out_len;
	if (n > 0u) {
		size_t off = 0;

		while (off < n) {
			size_t room = x8h7_room(&b);
			size_t take = n - off;

			if (take > room) {
				take = room;
			}
			if (take > X8H7_PEER_SUBPKT_MAX) {
				take = X8H7_PEER_SUBPKT_MAX;
			}
			if (take == 0u) {
				break;
			}
			if (x8h7_add(&b, X8H7_PERIPH_UI, X8H7_OP_DATA,
				     &g_out[off], (uint16_t)take) != X8H7_OK) {
				break;
			}
			off += take;
		}

		if (off > 0u) {
			g_out_len -= off;
			if (g_out_len > 0u) {
				memmove(g_out, &g_out[off], g_out_len);
			}
		}
	}

	/*
	 * THE RETURN-PATH GENERATOR, LAST, so it fills what is left rather
	 * than displacing anything real. A verb reply or a status package
	 * has a reader waiting; this has a measurement waiting, which can
	 * afford to take the room nobody else wanted.
	 */
	if (g_fill_bytes > 0u) {
		uint32_t want = g_fill_bytes;

		if (!g_fill_ring_ready) {
			size_t i;

			for (i = 0u; i < G_FILL_RING_BYTES; i++) {
				g_fill_ring[i] = (uint8_t)i;
			}
			g_fill_ring_ready = true;
		}

		while (want > 0u) {
			size_t room = x8h7_room(&b);
			size_t take = want;

			if (take > room) {
				take = room;
			}
			if (take > X8H7_PEER_SUBPKT_MAX) {
				take = X8H7_PEER_SUBPKT_MAX;
			}
			if (take == 0u) {
				break;
			}
			/*
			 * The counter moves only after the subframe is in.
			 * A generator that skipped values would show at the
			 * far end as a gap, and a gap is what a LOST exchange
			 * looks like - the one thing this pattern exists to
			 * detect.
			 */
			if (x8h7_add(&b, X8H7_PERIPH_UI, X8H7_OP_DATA,
			             &g_fill_ring[g_fill_next],
			             (uint16_t)take) != X8H7_OK) {
				break;
			}
			g_fill_next = (uint8_t)(g_fill_next + take);
			g_fill_total += take;
			want -= (uint32_t)take;
		}
	}

	/* The fast-path streams, after everything with a reader waiting on a
	 * timeout. They take whatever room is left; see tenant.h. */
	tenant_drain_all(&b);
	k_spin_unlock(&g_out_lock, key);

	if (x8h7_finish(&b, &total) != X8H7_OK) {
		/* A superframe that lost a subframe produces nothing, and the
		 * queued bytes stay queued for the next exchange. */
		return 0;
	}
	return total;
}

/* Handed a received superframe payload by the bus layer. */
void x8h7_consume_incoming(const uint8_t *payload, uint16_t size)
{
	(void)x8h7_parse_payload(payload, size, on_subframe, NULL, &g_bus_stats);
}

/*
 * The bus layer's counters live HERE, in the same object the subframe walk
 * uses, so that one `stats` reply describes the whole path. Two separate
 * counter structs would have the verb report the half it happened to hold,
 * and the bus layer's own half - header check failures, short transfers -
 * would be counted and never read by anyone.
 */
struct x8h7_stats *x8h7_stats_slot(void)
{
	return &g_bus_stats;
}

/*
 * Whether anything is waiting to go out, for the bus layer's request line.
 * Separate from the queue itself because the line has to be asserted while
 * bytes are pending and released once they are gone, and only this file knows
 * when that is.
 */
int x8h7_bus_pending(void)
{
	k_spinlock_key_t key;
	int pending;

	key = k_spin_lock(&g_out_lock);
	/*
	 * EITHER queue counts. An identity reply with nothing in the byte pipe
	 * would otherwise sit unsent until the application processor happened
	 * to start an exchange of its own, and the thing waiting for it gives
	 * up after two seconds.
	 */
	pending = (g_out_len > 0u) || g_h7_reply_pending;
	k_spin_unlock(&g_out_lock, key);
	/* And the peripherals' answers, which have their own lock. */
	pending = pending || periph_out_pending();
	/* And the fast-path streams, which have data waiting whenever they
	 * run: asking for the wire is how they reach the link's ceiling
	 * rather than the rate the host happens to clock at. */
	pending = pending || tenant_any_pending();
	return pending;
}

/*
 * THE BUS ITSELF. Weak, so this image builds and every layer above it is
 * reachable before the slave interface is brought up. The default never
 * exchanges anything, which the host sees as a timeout from a board that is
 * otherwise running - and the `stats` counters stay at zero, which says the
 * bus is the part that did not happen.
 */
__weak int x8h7_bus_start(void)
{
	return -1;
}

/* ------------------------------------------------------- the acquisition */

#define ACQ_STACK 2048
#define ACQ_PRIORITY 5

static K_THREAD_STACK_DEFINE(acq_stack, ACQ_STACK);
static struct k_thread acq_thread;

/*
 * THE EIGHT ANALOG INPUTS, since 0.2.0. The synthetic source this replaces
 * is still in shared/ and still exercised by the selftests, where a signal
 * with a known answer is what a test needs.
 *
 * The source paces itself from a periodic timer (m7/src/p_adc.c): 24 sets of
 * eight inputs at 1 ms a set, so a block spans 24 ms nominal. The bounds are
 * half and four times that, wide on purpose for the same reason the
 * synthetic source's were: they exist to catch a clock step or a stalled
 * thread, not to police scheduling jitter.
 */
static const struct acq_limits acq_bounds = {
	.min_interval_us = 12000u,
	.max_interval_us = 96000u,
};

static void acq_loop(void *a, void *b, void *c)
{
	static struct acq_block blk;
	struct acq_source src;
	uint64_t t0;
	int rc;

	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	/*
	 * RETRIED, NOT ABANDONED. The converters are set up on the peripheral
	 * thread, which may not have got there yet when this thread starts;
	 * giving up on the first refusal would leave `block` empty for the
	 * whole run over an ordering accident at boot.
	 */
	src = p_adc_acq_source();
	while (src.start(src.ctx) != ACQ_OK) {
		k_msleep(100);
	}

	for (;;) {
		t0 = now_us();
		rc = src.fill(src.ctx, &blk, t0);
		if (rc < 0) {
			k_msleep(100);
			continue;
		}

		if (acq_close(&blk, now_us(), &acq_bounds, &g_acq_stats) != ACQ_OK) {
			continue;
		}
		/* Anything stateful is computed HERE, before the slot. */
		acq_slot_put(&g_slot, &blk);
	}
}

/*
 * THE RATE RIGHT NOW, READ EVERY TIME IT IS ASKED FOR.
 *
 * The kernel's own figure, which `z_sys_clock_hw_cycles_per_sec_update`
 * moves as part of the clock change, so this cannot report a rate the part
 * is not running. It is deliberately not cached anywhere: caching it is what
 * made the announcement claim 480 MHz on a part running at 240 on
 * 2026-12-06, and a cache of a value that moves is the whole defect.
 *
 * The same source the `wire` verb reports as `cpu_hz` and the `clk` verb as
 * `clk_hz`, so the three cannot disagree about which clock is in force.
 */
static uint32_t cpu_hz_live(void)
{
	return (uint32_t)sys_clock_hw_cycles_per_sec();
}

/* ------------------------------------------------------------------ main */

int main(void)
{
	struct whoami_app_cfg id = {
		.fw = FW_VERSION,
		.project = "Portenta X8 bring-up",
		.board = CONFIG_BOARD_TARGET,
		.uptime_ms = uptime_ms,
		/*
		 * Why the last restart happened, read out of a register the
		 * reset does not clear. It is in the identity reply rather
		 * than a statistics verb because the fault it explains is
		 * this side being unable to answer a verb at all.
		 */
		.restart_reason = bootepoch_reason_text,
		/*
		 * The same source the `wire` verb reports as `cpu_hz`, so the
		 * two can never disagree about which clock this image runs
		 * at. Zephyr derives it from the device tree, which is where
		 * the clock tree is actually configured - a constant written
		 * here would be a second claim about the same fact, and the
		 * one that went stale after a device-tree change would be
		 * this one.
		 *
		 * THIS IS THE BOOTED RATE, AND THE ORDERING IS WHAT MAKES IT
		 * ONE: it is read here, before `x8h7_coreclock_init` below and
		 * so before any runtime change can have been commanded. It is
		 * also the ceiling the planner refuses above, which is the
		 * second reason a reader wants it beside the live rate.
		 */
		.cpu_hz = (uint32_t)sys_clock_hw_cycles_per_sec(),
		/*
		 * And the rate in force, which on this board moves. Supplying
		 * this is what makes the announcement carry `core clock` live
		 * with `boot clock` beside it rather than one frozen figure.
		 */
		.cpu_hz_now = cpu_hz_live,
	};

	/*
	 * FIRST, AND THE ORDER IS THE WHOLE REQUIREMENT. This captures the
	 * rate the image booted at and the loop frequency behind it, and both
	 * are derived from the rate in force times the divider in force. Any
	 * clock change before this call would be captured as the boot rate,
	 * which is the figure the ceiling check and every later target are
	 * measured against.
	 */
	x8h7_coreclock_init();

	acq_slot_init(&g_slot);
	whoami_app_init(&id);

	/*
	 * The restart count is advanced before anything can report it, so
	 * that the first exchange after boot carries the epoch this run will
	 * keep rather than the previous run's.
	 */
	bootepoch_init();

	if (linkf_rx_init(&g_rx, g_rx_buf, sizeof(g_rx_buf), on_frame, NULL)
	    != LINKF_OK) {
		return 0;
	}

	/*
	 * After the frame layer, because the package reports that layer's
	 * check policy and reading it before initialization would publish
	 * whatever the uninitialized structure happened to hold.
	 *
	 * Marked due immediately and built before the bus starts, so the
	 * announcement rides the FIRST exchange rather than waiting for
	 * anything to ask. The far end sees an epoch it does not hold and
	 * invalidates; that costs one subframe per restart and no polling.
	 *
	 * The price of being this early is that the exchange length is not in
	 * force yet, so the announcement carries no `exchange_now` - see
	 * status_build(). The periodic build sends it a second later.
	 */
	(void)status_build();
	status_due();
	(void)k_work_schedule(&g_status_work, STATUS_PERIOD);

	/*
	 * The peripherals before the bus, so their thread exists by the time
	 * a request can arrive; a request that beats their own setup waits on
	 * the queue. Then the M4: started, if bank 2 holds an image for it,
	 * and its channel opened.
	 */
	periph_init();
	m4link_init(on_m4_bytes);

	k_thread_create(&acq_thread, acq_stack, K_THREAD_STACK_SIZEOF(acq_stack),
	                acq_loop, NULL, NULL, NULL, ACQ_PRIORITY, 0, K_NO_WAIT);
	k_thread_name_set(&acq_thread, "acq");

	(void)x8h7_bus_start();
	(void)fw_version_string;

	return 0;
}
