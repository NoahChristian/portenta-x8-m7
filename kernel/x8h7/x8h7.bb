SUMMARY = "Arduino Portenta X8 x8h7 driver"
LICENSE = "GPLv2"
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
# firmware whose `X8H7_MAX_SUPERFRAME` is `X8H7_SUPERFRAME_ONE_FRAME`. It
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
"
SRCREV = "c0b3550691d234c043b5cd69b36275154cb19a8f"

S = "${WORKDIR}/git"

do_install:append() {
    bbwarn "Blacklisting x8h7 modules"
    install -d ${D}/${sysconfdir}/modprobe.d
    install -m 644 ${S}/blacklist.conf ${D}/${sysconfdir}/modprobe.d/blacklist.conf
}

FILES:${PN}:append = " ${sysconfdir}"
