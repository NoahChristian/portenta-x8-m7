# SPDX-License-Identifier: MIT
#
# A fixed hardware address, when PX8_ETHADDR is set in local.conf. The
# bootloader's address is otherwise random on every boot. The boot script
# imports uEnv.txt first, so ethaddr is in the environment before anything
# needs it, and the bootloader passes it to the kernel's device tree. Use a
# locally administered address: second hex digit 2, 6, A or E.

PX8_ETHADDR ??= ""

do_compile:append() {
    if [ -n "${PX8_ETHADDR}" ]; then
        printf '%s\n' '# fixed hardware address, PX8_ETHADDR in local.conf' \
            'ethaddr=${PX8_ETHADDR}' >> uEnv.txt
    fi
}
