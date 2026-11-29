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

SRC_URI = " \
    git://github.com/arduino/portentax8-x8h7.git;branch=main;protocol=https \
    file://0001-validate-the-received-header.patch \
    file://0002-match-a-reply-to-the-request-that-asked-for-it.patch \
    file://0003-let-the-coprocessor-wake-the-application-processor.patch \
    file://0004-stop-the-clock-and-expander-reporting-stale-data.patch \
    file://0005-make-the-per-transfer-dump-switchable-at-runtime.patch \
    file://0006-stop-reporting-a-failed-read-as-a-reading.patch \
    file://0007-time-the-four-parts-of-a-round-trip.patch \
#
# 0008 IS PRESENT AND DELIBERATELY NOT APPLIED. It raises the exchange from
# 256 to 1024 bytes, and the coprocessor arms the same length, so applying it
# while the firmware is still built for 256 leaves the slave mid-transfer with
# bytes outstanding and nothing crossing in either direction. The two change
# together.
#
# The line stays here rather than being left out, so that enabling it is
# uncommenting one line and the reason it is off is where the switch is. Turn
# it on in the same change that builds the firmware with its exchange size set
# to X8H7_SUPERFRAME_ONE_FRAME.
#
#   file://0008-raise-the-exchange-to-1024-bytes.patch \
"
SRCREV = "c0b3550691d234c043b5cd69b36275154cb19a8f"

S = "${WORKDIR}/git"

do_install:append() {
    bbwarn "Blacklisting x8h7 modules"
    install -d ${D}/${sysconfdir}/modprobe.d
    install -m 644 ${S}/blacklist.conf ${D}/${sysconfdir}/modprobe.d/blacklist.conf
}

FILES:${PN}:append = " ${sysconfdir}"
