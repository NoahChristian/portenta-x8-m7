# SPDX-License-Identifier: MIT
#
# Points the vendor's coprocessor firmware recipe at its compiler. The recipe
# depends on gcc-arm-none-eabi-native, which stages the compiler under
# ${datadir}/gcc-arm-none-eabi/bin, off PATH, so a bare `make` fails with
# "arm-none-eabi-gcc: command not found". The recipe still matters: it
# installs the reset and programming scripts the recovery path uses.

do_compile() {
    bbnote "Building stm32h7 firmware with cortex-m7 arch"
    unset LDFLAGS CFLAGS CPPFLAGS CFLAGS_ASM
    make CROSS_COMPILE="${RECIPE_SYSROOT_NATIVE}${datadir}/gcc-arm-none-eabi/bin/arm-none-eabi-"
}
