# SPDX-License-Identifier: MIT
#
# The host's bridge modules, built from this repository's own sources in
# kernel/x8h7_host/. kernel/install_x8h7_host.py copies this recipe over the
# layer's recipes-kernel/kernel-modules/x8h7.bb and the sources beside it.
#
# Module and recipe are both MIT; nothing is fetched from the vendor.

SUMMARY = "Portenta X8 inter-chip link modules"
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://LICENSE;md5=f483d24586c86f58951d93f544acf1cd"

inherit module

PV = "0.2.2"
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
