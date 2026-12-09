# Based on recipes-kernel/kernel-modules/x8h7.bb from arduino/meta-partner-arduino,
# whose metadata is MIT licensed. The MIT permission notice that comes with it
# is reproduced in full in LICENSE beside this file. This recipe stays under
# MIT; the LICENSE value below is the license of the module it builds.
#
# THE MODULE'S LICENSE, PER FILE. The vendor recipe said "GPLv2", which
# kirkstone maps to GPL-2.0-only. The sources are more specific than that and
# not uniform: x8h7_drv.c carries SPDX GPL-2.0-or-later, and the other modules
# and headers carry no notice beyond MODULE_LICENSE("GPL v2") and the GPL
# version 2 COPYING. Both apply to the built package, so both are named.

SUMMARY = "Arduino Portenta X8 x8h7 driver"
LICENSE = "GPL-2.0-only & GPL-2.0-or-later"
LIC_FILES_CHKSUM = "file://COPYING;md5=12f884d2ae1ff87c09e5b7ccc2c4ca7e"

inherit module

PR = "r1"
PV = "0.1"

# THE REVISION BELOW IS THE VENDOR'S AND IT IS CORRECT. Do not repin it to the
# two-phase revision; that was tried on 2026-11-29 and reverted the same day.
#
# What the repin was reasoning from: the protocol document describes a 4-byte
# header exchange followed by a payload exchange, and c0b3550 performs ONE
# transfer of a fixed 256 bytes instead. f64ada7 performs the two phases. The
# link was dead, so the mismatch looked like the cause.
#
# What the part actually asks for, read over the debug port from Linux while
# the coprocessor ran its resident firmware:
#
#   SPI3 CR2  0x00000100   TSIZE = 256, and still 256 after a reset
#
# So the coprocessor arms a 256-byte transfer and c0b3550 is what matches it.
# With f64ada7 the host sent 4 bytes against a 256-byte transfer, the slave
# stalled part way through - SR showed CTSIZE outstanding - and nothing
# crossed in either direction.
#
# WHY THE REVERT DID NOT APPEAR TO FIX IT, which is the trap worth recording:
# the coprocessor sits on its own reset line and REBOOTING LINUX DOES NOT
# RESET IT. Once desynchronized it stayed that way across every reboot and
# every root filesystem, so a bank carrying this correct revision booted into
# an already-wedged part and looked just as broken. Resetting the coprocessor
# is what brought the link up, with this revision in place.
#
# Measured afterwards: 10 of 10 attribute reads answered, framed packets
# parsed with correct checksums, 0 out-of-sync errors, and a real reading out
# of the bridged analog input.

# ON 0008, WHICH IS APPLIED as of 2026-11-29, together with coprocessor
# firmware whose `X8H7_DEFAULT_SUPERFRAME` is `X8H7_SUPERFRAME_ONE_FRAME`.
# (That symbol was `X8H7_MAX_SUPERFRAME` until 2026-12-01, when the one
# constant doing two jobs was split: `X8H7_MAX_SUPERFRAME` is now the build's
# absolute ceiling and the default is what pairs with the figure below. Naming
# the ceiling here would state a pairing that does not exist.) It
# raises the exchange from 256 to 1024 bytes, and the coprocessor arms the
# same length, so one side alone leaves the other mid-transfer with bytes
# outstanding and nothing crossing in either direction - with no error at
# either end, which is the part that makes it expensive to diagnose.
#
# It also widens the cap on a declared payload from `X8H7_BUF_SIZE - 8` to
# `- 4`. The old bound is four bytes tighter than the payload region, so it
# refused a maximal frame; the firmware tracks the same choice in
# `X8H7_MAX_DECLARED`, which names both values and selects one.
#
# THE COMMENTARY STAYS OUT OF THE ASSIGNMENT BELOW. A `#` line between the
# continuations of a multi-line value is not a comment to bitbake, it is a
# parse error:
#
#   There is a comment on line 48 ... which is in the middle of a multiline
#   expression. This syntax is invalid, please correct it.
#
# That is how this recipe arrived broken: the switched-off form of the 0008
# line had been written as a commented line INSIDE the value, which read as
# the obvious way to keep the reason beside the switch and stopped the recipe
# parsing the moment the line above it stopped being a comment too.

# ON 0009, WHICH IS SAFE TO APPLY ON ITS OWN, unlike 0008. It adds the
# software half of the exchange check field, and the field it computes is
# OFF by default: the module loads with the wire format unchanged and must be
# given `crc_enable=1` to append the two bytes. So applying this patch alone
# changes nothing on the wire, and the pairing with the coprocessor's
# `X8H7_CHECK_FIELD` is made at load time rather than at build time.
#
# The argument is read-only at 0444 on purpose. It selects a wire format, so
# writing it under a running link would change the length this end clocks
# without changing the length the coprocessor arms for - the same failure as
# a one-sided 0008, reached from a sysfs write instead of a build.
#
# WHY THE SOFTWARE HALF IS NEEDED AT ALL: the coprocessor's serial peripheral
# has a register for this and spends nothing, and this processor's controller
# has none. The two were only ever asserted to compute the same function.
# This pins the software half to the variant's published check value, 0x29B1
# over "123456789", asserted at probe with the driver refusing to attach if it
# disagrees - so both ends are tested against a third party rather than
# against each other, and cannot agree on being wrong.
#
# IT IS ALSO THE INSTRUMENT THE CLOCK STEP NEEDS. This link is clocked at
# 16.67 MHz where the vendor's own tree runs it at 10, and the next rate the
# divider can produce is 25, which is above a reported corruption threshold
# for this family in slave mode. `crc_errors` beside a throughput figure is
# what separates a link running faster from a link running corrupt; the two
# produce the same bytes per second.

# ON 0010, WHICH IS WHAT ANY EXCHANGE ABOVE 1024 NEEDS FIRST. The vendor's
# parse path declares the packet it hands to a peripheral hook as a local, and
# that type carries the payload region of an exchange - so the exchange size
# was tied to the kernel stack. On this board that stack is 16 KB, the build
# warns past 2048 bytes of frame, and a virtually-mapped stack turns an
# overflow into a panic rather than quiet corruption. 16384 is the whole
# stack, and 16384 is the size worth measuring. This moves the packet onto the
# device beside the transmit and receive buffers, serialized by the mutex they
# already rely on, which makes every exchange size legal instead of moving the
# ceiling up one step.
#
# A BIGGER STACK WAS THE OTHER CANDIDATE AND WAS NOT TAKEN. `THREAD_SHIFT` is
# a literal with no Kconfig behind it, and this project builds its own kernel,
# so it was available. It appears in head.S and entry.S because overflow
# detection is a bit test resting on the stack alignment, every task carries
# the change, and the frame-size warning would have to be raised too - two
# guards disabled to permit one oversized local. The memory was affordable and
# was not the objection.
#
# IT WANTS 0009 BEFORE IT, for context rather than for behavior: one hunk
# lands next to the buffer sizing 0009 introduces. Nothing in it depends on
# the check field, and the order here is the order they were written.

# ON 0011, WHICH IS WHAT 0010 TURNED OUT NOT TO BE. Measured at a 16384-byte
# exchange, 0010 cleared one oversized stack frame and three remained, so the
# cause was not any one declaration: `x8h7_pkt_t` was sized from the exchange
# and is used as a stack local and as a per-device structure member across six
# modules, which wired the exchange size into all of them.
#
# This splits the one constant that was doing two unrelated jobs. The header
# cap stays tied to the exchange because it is a property of the wire; the
# data array inside `x8h7_pkt_t` becomes `X8H7_SUBPKT_MAX`, a property of
# memory. It is 1020, which is exactly what it evaluates to at the committed
# 1024-byte exchange, so **this patch changes no behavior today** - it stops
# the value growing when the exchange does.
#
# A LARGE EXCHANGE DOES NOT NEED A LARGE SUBFRAME, which is what makes the
# split free rather than a compromise. The superframe holds many subframes and
# the measured 216 us is charged per transfer, so sixteen 1020-byte subframes
# in a 16 KB exchange amortize it exactly as one giant subframe would, for
# four header bytes each.
#
# It also BOUNDS THE PACKET DUMP, which was `sprintf` into a fixed 8192-byte
# stack buffer over a length taken off the wire. At 1024 the worst case fits,
# which is why it has never failed; at 16384 it is about 49140 characters into
# 8192, reachable by writing 1 to the runtime parameter patch 0005 added. So
# raising the exchange would have armed a stack overflow, and it is fixed here
# rather than left for the step that would trigger it.
#
# AND IT COUNTS A TRUNCATED SUBFRAME, which the original reported only through
# a macro compiled out of a normal build - so a truncated subframe reached the
# hook as a short one with nothing said. The count cannot move while the two
# limits are equal, so a non-zero value means a peripheral and this driver
# disagree about the subframe limit.

SRC_URI = " \
    git://github.com/arduino/portentax8-x8h7.git;branch=main;protocol=https \
    file://0001-validate-the-received-header.patch \
    file://0002-match-a-reply-to-the-request-that-asked-for-it.patch \
    file://0003-let-the-coprocessor-wake-the-application-processor.patch \
    file://0004-stop-the-clock-and-expander-reporting-stale-data.patch \
    file://0005-make-the-per-transfer-dump-switchable-at-runtime.patch \
    file://0006-stop-reporting-a-failed-read-as-a-reading.patch \
    file://0007-time-the-four-parts-of-a-round-trip.patch \
    file://0008-raise-the-exchange-to-1024-bytes.patch \
    file://0009-check-the-exchange-with-a-crc-the-coprocessor-computes-in-hardware.patch \
    file://0010-hold-the-parsed-packet-on-the-device-not-the-kernel-stack.patch \
    file://0011-size-the-peripheral-subframe-independently-of-the-exchange.patch \
    file://0012-compute-the-check-field-from-a-table.patch \
    file://0013-make-the-link-clock-settable-at-runtime.patch \
    file://0014-negotiate-the-exchange-length-at-runtime.patch \
    file://0015-wait-for-the-coprocessor-before-each-transfer.patch \
    file://0016-let-one-byte-pipe-write-fill-a-whole-exchange.patch \
    file://0017-keep-what-a-reader-did-not-ask-for-and-count-what-is-dropped.patch \
    file://0018-let-each-end-say-what-it-is-and-when-it-restarted.patch \
    file://0019-do-not-transfer-into-a-coprocessor-that-is-not-ready.patch \
    file://0020-give-the-byte-pipes-receive-queue-more-than-one-exchange-of-depth.patch \
    file://0021-make-the-fallback-one-state-and-boot-into-it.patch \
    file://0022-count-the-exchange-in-words-and-check-it-with-a-word.patch \
    file://0023-wake-a-paused-transfer-on-the-flow-lines-release-instead-of-polling.patch \
    file://0024-send-an-empty-header-when-nothing-is-queued.patch \
    file://0025-time-the-send-paths-own-work-and-how-long-a-request-waits-on-it.patch \
    file://0026-check-eight-bytes-a-step.patch \
    file://0027-undo-at-remove-what-each-module-registered-at-probe.patch \
    file://0028-size-each-serial-chunk-to-the-exchange-and-stop-tracing-every-packet.patch \
    file://0029-keep-a-transmit-window-on-the-serial-port-from-the-coprocessor-status.patch \
    file://0030-enable-the-clock-alarm.patch \
"
SRCREV = "c0b3550691d234c043b5cd69b36275154cb19a8f"

S = "${WORKDIR}/git"

do_install:append() {
    bbwarn "Blacklisting x8h7 modules"
    install -d ${D}/${sysconfdir}/modprobe.d
    install -m 644 ${S}/blacklist.conf ${D}/${sysconfdir}/modprobe.d/blacklist.conf
}

FILES:${PN}:append = " ${sysconfdir}"
