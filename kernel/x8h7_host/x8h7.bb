# SPDX-License-Identifier: MIT
#
# The host's bridge modules, built from this repository's own sources in
# kernel/x8h7_host/. The layer kernel/meta-portenta-x8-m7 builds this recipe
# in place, at a higher priority than the vendor's x8h7.bb, which is then not
# built.
#
# Module and recipe are both MIT; nothing is fetched from the vendor.

# The sources are beside this file, not in a subdirectory.
FILESEXTRAPATHS:prepend := "${THISDIR}:"

SUMMARY = "Portenta X8 inter-chip link modules"
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://LICENSE;md5=f483d24586c86f58951d93f544acf1cd"

inherit module

PV = "0.2.4"
PR = "r0"

SRC_URI = " \
    file://LICENSE \
    file://Makefile \
    file://blacklist.conf \
    file://x8h7_core.h \
    file://x8h7_ioctl.h \
    file://x8h7_drv.c \
    file://x8h7_ui.c \
    file://x8h7_h7.c \
    file://x8h7_adc.c \
    file://x8h7_gpio.c \
    file://x8h7_pwm.c \
    file://x8h7_rtc.c \
    file://x8h7_uart.c \
    file://x8h7_can.c \
"

S = "${WORKDIR}"

do_install:append() {
    install -d ${D}${sysconfdir}/modprobe.d
    install -m 644 ${S}/blacklist.conf ${D}${sysconfdir}/modprobe.d/blacklist.conf
}

FILES:${PN}:append = " ${sysconfdir}"
