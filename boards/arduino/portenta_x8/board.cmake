# SPDX-License-Identifier: Apache-2.0
#
# NO HOST-SIDE RUNNER, AND THAT IS NOT AN OMISSION.
#
# On this board neither of the usual Zephyr flash paths applies:
#
#   dfu-util - the Portenta H7 exposes a DFU bootloader over its own USB
#              connector. On this board the USB connector belongs to the
#              application processor, not to this microcontroller, so there is
#              no DFU device for a host to talk to.
#
#   jlink    - the debug pins are not brought out to a probe connector by
#              default. They are wired to general-purpose input/output lines of
#              the application processor, which bit-bangs serial wire debug to
#              them from its own Linux side.
#
# So flashing is done BY THE BOARD, not by this host:
#
#   Cortex-M7  OpenOCD running on the application processor, over bit-banged
#              serial wire debug, writing flash bank 1 at 0x08000000.
#   Cortex-M4  the same path, or the vendor service that watches for an
#              updated executable and linkable format file and flashes
#              flash bank 2.
#
# `west flash` therefore has nothing to do here and is deliberately left
# unconfigured. Naming a runner that cannot reach this part would mean
# `west flash` either errors inside a tool nobody expected to be involved, or
# programs whichever device that tool does find - and on this bench that is
# another board sitting on the same hub.
#
# See docs/PROTOCOL.md for the update path this project actually uses.
