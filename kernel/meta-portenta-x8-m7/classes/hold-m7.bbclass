# SPDX-License-Identifier: MIT
#
# Empties ONLY ExecStart of stm32h7-program.service, so the M7 is not
# reflashed on first boot. ExecStartPre and ExecStartPost are deliberately
# left alone: they are the only thing that loads the x8h7 modules. Masking
# the unit instead would leave the bridge devices unregistered.

hold_m7_autoflash() {
    unit=${IMAGE_ROOTFS}${systemd_system_unitdir}/stm32h7-program.service
    if [ ! -e $unit ]; then
        bbwarn "hold-m7: stm32h7-program.service is not in this image, so nothing was held"
        return 0
    fi
    dropin=$unit.d
    install -d $dropin
    printf '%s\n' \
        '[Service]' \
        '# Local policy: hold the M7 at the firmware it is already running,' \
        '# so the kernel can be changed without also changing the M7.' \
        '# Written by the hold-m7 class; remove it and rebuild to restore' \
        '# the vendor behavior of reflashing on a version mismatch.' \
        'ExecStart=' \
        'ExecStart=/bin/echo stm32h7: automatic reflash held by local policy' \
        > $dropin/hold-m7.conf
    bbnote "hold-m7: wrote $dropin/hold-m7.conf"
}

ROOTFS_POSTPROCESS_COMMAND += "hold_m7_autoflash; "
