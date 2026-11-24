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
	${CMAKE_CURRENT_SOURCE_DIR}/../../shared/linkverb.c
	${CMAKE_CURRENT_SOURCE_DIR}/../../shared/linkverb_selftest.c
)
target_include_directories(app PRIVATE
	${CMAKE_CURRENT_SOURCE_DIR}/../../shared
)
