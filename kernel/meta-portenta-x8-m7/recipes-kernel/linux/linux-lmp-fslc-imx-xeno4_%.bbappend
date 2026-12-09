# SPDX-License-Identifier: MIT
#
# The kernel patch and configuration fragments, each from its one copy under
# kernel/ in the repository:
#
#   0002 patch    spi-imx/   each direct memory access (DMA) burst one refill
#                            long, when the board asks (GPL-2.0-or-later)
#   tracing       tracing/   function tracing and latency tracers
#   pstore        pstore/    oops logs kept across a reboot
#   cpufreq       cpufreq/   processor speed control
#
# and the vendor's DVFS-0001 patch, already in meta-partner-arduino and
# listed there only for the standard kernel: it adds the speed table's
# points below 1.2 GHz.

FILESEXTRAPATHS:prepend := "${PX8M7_KERNEL}/spi-imx:${PX8M7_KERNEL}/tracing:${PX8M7_KERNEL}/pstore:${PX8M7_KERNEL}/cpufreq:"

SRC_URI:append:portenta-x8 = " \
  file://portenta-x8-tracing.cfg \
  file://portenta-x8-pstore.cfg \
  file://0002-burst-one-dma-refill-at-a-time-when-asked.patch \
  file://portenta-x8-cpufreq.cfg \
  file://DVFS-0001-Add_400MHz_200MHz_100MHz.patch \
"
