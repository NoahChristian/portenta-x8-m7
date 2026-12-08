# SPDX-License-Identifier: MIT
#
#   west build -b arduino_portenta_x8/stm32h747xx/m4 -d build/m4 m4 \
#       -- -DBOARD_ROOT=<this repository>
#
# The image lands in flash bank 2 at 0x08100000 and its stack must live in the
# D2 memory seen over AXI, or the Cortex-M7 will not start it - see
# docs/HARDWARE_FROM_MANUAL.md. Both of those come from the board definition
# rather than from here, and src/main.c carries a build assertion that fails
# loudly if the second one is ever undone.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(portenta_x8_m4)

target_sources(app PRIVATE
	src/main.c
	src/transport_ipc.c
	${CMAKE_CURRENT_SOURCE_DIR}/../shared/linkframe.c
	${CMAKE_CURRENT_SOURCE_DIR}/../shared/linkverb.c
	${CMAKE_CURRENT_SOURCE_DIR}/../shared/whoami_core.c
	${CMAKE_CURRENT_SOURCE_DIR}/../shared/whoami_app.c
	${CMAKE_CURRENT_SOURCE_DIR}/../shared/acq.c
	${CMAKE_CURRENT_SOURCE_DIR}/../shared/acq_synth.c
)
target_include_directories(app PRIVATE
	${CMAKE_CURRENT_SOURCE_DIR}/../shared
)

# The selftests are NOT linked here. They exist to prove the layers in
# tests/linkframe, under emulation, where a failure is a build-time answer
# rather than something to discover on a board. Carrying them into the image
# would cost flash to re-prove what is already settled.
