# SPDX-License-Identifier: MIT
#
# Removes the machine's UBOOT_MACHINE:portenta-x8 so the UBOOT_CONFIG set in
# conf/portenta-x8-m7.inc takes effect.
#
# uboot-config.bbclass refuses UBOOT_MACHINE and UBOOT_CONFIG together, and
# the machine's override cannot be undone by assignment from outside:
#   - a plain UBOOT_MACHINE = "" loses to the more specific override;
#   - an override assignment or :forcevariable wins, but then also masks the
#     value uboot-config.bbclass appends to the base variable, so
#     UBOOT_MACHINE expands empty and U-Boot builds no configuration;
#   - this BitBake's `unset` statement cannot name an override.
#
# Deleting the override is what remains. This class is inherited through
# INHERIT, so it is part of the global configuration, and its anonymous
# function runs before those of any class a recipe inherits, including
# uboot-config's check.

python () {
    if d.getVar('MACHINE') == 'portenta-x8' and d.getVar('UBOOT_CONFIG'):
        d.delVar('UBOOT_MACHINE:portenta-x8')
}
