# SPDX-License-Identifier: MIT
#
# Runs the frame library's selftest on a simulated Cortex-M, using the same
# ARM toolchain the real firmware is built with. That is better evidence than
# a host compiler would give: it is the compiler, word size and alignment
# rules the code will actually meet.
#
#   west build -b qemu_cortex_m3 -d build/t tests/linkframe && west build -d build/t -t run

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(linkframe_test)

target_sources(app PRIVATE
	src/main.c
	${CMAKE_CURRENT_SOURCE_DIR}/../../shared/linkframe.c
	${CMAKE_CURRENT_SOURCE_DIR}/../../shared/linkframe_selftest.c
	${CMAKE_CURRENT_SOURCE_DIR}/../../shared/linkstatus.c
	${CMAKE_CURRENT_SOURCE_DIR}/../../shared/linkstatus_selftest.c
	${CMAKE_CURRENT_SOURCE_DIR}/../../shared/linkverb.c
	${CMAKE_CURRENT_SOURCE_DIR}/../../shared/linkverb_selftest.c
	${CMAKE_CURRENT_SOURCE_DIR}/../../shared/whoami_core.c
	${CMAKE_CURRENT_SOURCE_DIR}/../../shared/whoami_app.c
	${CMAKE_CURRENT_SOURCE_DIR}/../../shared/whoami_app_selftest.c
	${CMAKE_CURRENT_SOURCE_DIR}/../../shared/acq.c
	${CMAKE_CURRENT_SOURCE_DIR}/../../shared/acq_synth.c
	${CMAKE_CURRENT_SOURCE_DIR}/../../shared/acq_selftest.c
	${CMAKE_CURRENT_SOURCE_DIR}/../../shared/x8h7.c
	${CMAKE_CURRENT_SOURCE_DIR}/../../shared/x8h7_selftest.c
	${CMAKE_CURRENT_SOURCE_DIR}/../../shared/x8h7_phase.c
	${CMAKE_CURRENT_SOURCE_DIR}/../../shared/x8h7_phase_selftest.c
	# ADDED 2026-12-02, AND IT HAD NEVER BEEN RUN. x8h7_xchg.c carries its
	# own selftest and nothing anywhere called it: the two-phase machine
	# beside it was in this list and the single-phase one that replaced it
	# was not. So the exchange state machine - the length in force, the
	# fallback, the buffer alternation and now the receive ring - was
	# tested only by running it on hardware.
	${CMAKE_CURRENT_SOURCE_DIR}/../../shared/x8h7_xchg.c
	# The hunt between formats S and P, driven by frame bytes rather than
	# by verdicts. See docs/STOCK_STARTUP.md.
	${CMAKE_CURRENT_SOURCE_DIR}/../../shared/x8h7_hunt_selftest.c
	# THE CORE-CLOCK PLANNER, from m7/ rather than shared/ because it is
	# this part's clock tree and no other target in the repository has one.
	# It is listed here for the reason the note above gives: arithmetic that
	# only ever ran on hardware is arithmetic nothing has checked. The
	# register sequence beside it - coreclock.c - cannot be listed, because
	# it reads this part's registers and the emulated target has none.
	${CMAKE_CURRENT_SOURCE_DIR}/../../m7/src/coreclock_plan.c
	${CMAKE_CURRENT_SOURCE_DIR}/../../m7/src/coreclock_plan_selftest.c
)

# The emulated target is neither Cortex-M core, so it has no token of its own.
# It is given the Cortex-M4 one on purpose: this test exercises the real code
# path, and a made-up token here would be testing something nobody ships.
target_compile_definitions(app PRIVATE WHOAMI_APP_TOKEN="portenta-x8-m4")
target_include_directories(app PRIVATE
	${CMAKE_CURRENT_SOURCE_DIR}/../../shared
	${CMAKE_CURRENT_SOURCE_DIR}/../../m7/src
)
