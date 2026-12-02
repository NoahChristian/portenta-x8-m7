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
)

# The emulated target is neither Cortex-M core, so it has no token of its own.
# It is given the Cortex-M4 one on purpose: this test exercises the real code
# path, and a made-up token here would be testing something nobody ships.
target_compile_definitions(app PRIVATE WHOAMI_APP_TOKEN="portenta-x8-m4")
target_include_directories(app PRIVATE
	${CMAKE_CURRENT_SOURCE_DIR}/../../shared
)
