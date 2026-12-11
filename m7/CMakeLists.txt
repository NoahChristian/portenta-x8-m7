# SPDX-License-Identifier: MIT
#
#   west build -b arduino_portenta_x8/stm32h747xx/m7 -d build/m7 m7 \
#       -- -DBOARD_ROOT=<this repository>
#
# ZEPHYR 4.5 OR NEWER, and this is not a preference. The board definition's
# `board.yml` uses the `full_name` key, which older schemas do not define, so
# an older tree refuses the board by name before compiling anything:
#
#     Error finding board: arduino_portenta_x8
#     Key 'full_name' was not defined.  Path: '/board'
#
# Recorded because a 3.7.0 workspace was built to run this and got that far
# and no further. The version that produced the memory-region figures in
# docs/MEASURED.md is 4.5.99 with software development kit 1.0.1.
#
# FLASHING THIS REPLACES THE VENDOR'S BRIDGE FIRMWARE, and Linux loses the
# bridged analog, general-purpose input/output, controller-area-network, clock
# and serial devices with it. The way back is the vendor's own flashing
# script, which runs on the board and has been exercised - see
# docs/MEASURED.md, 2026-11-24, where the coprocessor was erased, rewritten
# and restarted while Linux kept running.
#
# MIT, not GPL. The superframe protocol is implemented from its published
# document, not forked from the vendor's firmware. It is NOT clean-room: the
# vendor's GPL firmware and kernel modules were read as a working reference.
# docs/PROVENANCE.md records which fact came from which source, and
# docs/LICENSING.md the position that follows from it.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(portenta_x8_m7)

target_sources(app PRIVATE
	src/main.c
	# The verb handlers and their table, sharing verbs.h with main.c.
	src/verbs.c
	# The transport, in four files sharing x8h7_slave_priv.h: the buffers,
	# arming and completion interrupt; the thread; bringing it up; and the
	# counters' accessors.
	src/x8h7_slave.c
	src/x8h7_slave_thread.c
	src/x8h7_slave_start.c
	src/x8h7_slave_stats.c
	# The restart counter, kept in the backup domain's registers. In m7/
	# rather than shared/ because it is the only file here that reads this
	# part's registers for something other than the bus.
	src/bootepoch.c
	# The runtime core-clock change, by the first loop's output divider.
	# In m7/ rather than shared/ for the same reason as bootepoch.c: it
	# reads this part's own reset and clock control registers, which no
	# other target in this tree has.
	src/coreclock.c
	# The planning arithmetic, split out so tests/linkframe can reach it.
	# coreclock.c does the registers; this decides which divider and which
	# wait states, and that is the part that is wrong silently.
	# coreclock_plan_selftest.c is NOT listed here - it is linked only by
	# the test application, so the cases cost the image nothing.
	src/coreclock_plan.c
	# The bridged peripherals, identifiers 0x01 to 0x07, since 0.2.0.
	# periph.c is the two queues and the thread; each p_*.c is one
	# peripheral. See periph.h for why requests do not run on the bus
	# thread.
	src/periph.c
	src/p_adc.c
	src/p_pwm.c
	src/p_can.c
	src/p_uart.c
	src/p_rtc.c
	src/p_gpio.c
	# Starting the Cortex-M4 and carrying its verbs, since 0.2.0.
	src/m4link.c
	# ADC1 and ADC2 together, streamed at the link's ceiling.
	src/adcdual.c
	# The fast-path table: streams drained into every exchange.
	src/tenant.c
	# The independent watchdog, fed while the bus and peripheral threads
	# make progress. See docs/notes/m7/wdog.md.
	src/wdog.c
	${CMAKE_CURRENT_SOURCE_DIR}/../shared/x8h7.c
	# x8h7_xchg.c replaced x8h7_phase.c on 2026-11-29: one transfer per
	# exchange rather than two. The reason given at the time - that the
	# application processor's bus controller charges about 216 us per
	# transfer "whatever its length" - did not survive measurement: the
	# cost is about 0.93 us per BYTE with a fixed part near 62 us, not 216
	# (docs/MEASURED.md, 2026-12-01). One transfer is still right, because
	# two need the peripheral re-armed inside the inter-phase gap and that
	# is what caught three of four header bytes on hardware.
	# x8h7_phase.c is still in shared/ and still compiles - the build-host
	# harness checks that - but nothing links it, so it is not listed here.
	${CMAKE_CURRENT_SOURCE_DIR}/../shared/x8h7_xchg.c
	${CMAKE_CURRENT_SOURCE_DIR}/../shared/linkframe.c
	${CMAKE_CURRENT_SOURCE_DIR}/../shared/linkstatus.c
	${CMAKE_CURRENT_SOURCE_DIR}/../shared/linkverb.c
	${CMAKE_CURRENT_SOURCE_DIR}/../shared/whoami_core.c
	${CMAKE_CURRENT_SOURCE_DIR}/../shared/whoami_app.c
	${CMAKE_CURRENT_SOURCE_DIR}/../shared/acq.c
	${CMAKE_CURRENT_SOURCE_DIR}/../shared/acq_synth.c
)
target_include_directories(app PRIVATE
	${CMAKE_CURRENT_SOURCE_DIR}/../shared
)
