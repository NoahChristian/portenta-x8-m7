# SPDX-License-Identifier: MIT
#
# This project's build configuration. Required from local.conf:
#
#     require conf/portenta-x8-m7.inc
#
# Two values stay in local.conf because they belong to one bench and must
# not be committed, PX8_ETHADDR and PX8_SSH_PUBKEY; see README.md. So does
# build parallelism, which belongs to the build machine (kernel/fix_parallelism.py).

# A plain root with /boot/Image, which the two-bank boot chain boots. The
# `lmp` distribution builds an ostree sysroot instead, and auto.conf's
# `DISTRO ?= "lmp"` is rewritten whenever setup-environment runs without
# DISTRO set.
DISTRO = "lmp-base"

# The real-time kernel.
PREFERRED_PROVIDER_virtual/kernel:mx8mm-nxp-bsp = "linux-lmp-fslc-imx-xeno4"

# Its userspace. xenomai4_git.bb requires this machine feature, and
# declaring it also makes lmp-base-console-image pull the package in.
MACHINE_FEATURES:append = " xeno4"

# The bootloader Arduino's patch series was written for. The newer one LmP
# selects needs six repairs. Repeated with the override because BitBake
# resolves by override specificity, so a plain assignment would lose.
PREFERRED_VERSION_u-boot-fio:mx8mm-nxp-bsp = "imx-2022.04"

# The bootloader in the UBOOT_CONFIG style, so imx-boot's loops over
# UBOOT_CONFIG run and the bootloader image is assembled. The second field
# is left empty: uboot-config.bbclass appends it to IMAGE_FSTYPES. "emmc" is
# a filename label; "fspi" and "nand" would change what imx-boot builds.
# The machine's UBOOT_MACHINE is removed by the class below, because
# uboot-config.bbclass refuses both styles at once.
UBOOT_CONFIG:portenta-x8 = "emmc"
UBOOT_CONFIG[emmc] = "portenta-x8_config"
INHERIT += "px8m7-uboot-config"

# Also build the combined SPL and U-Boot container, the only form
# `uuu -b emmc_all` can upload. An append, so it adds to the machine's own
# target list rather than restating it.
IMXBOOT_TARGETS:append:mx8mm-nxp-bsp = " flash_evk"

# Packages the board turned out to need:
#   lmp-device-tree   the x8h7 overlay, without which the driver binds to nothing
#   openocd           the coprocessor recovery path; its scripts ship, the tool did not
#   coreutils         diagnostics need options busybox lacks
#   libubootenv-bin   fw_printenv and fw_setenv, to read and set the overlay list
IMAGE_INSTALL:append = " lmp-device-tree openocd coreutils libubootenv-bin"

# Hold the coprocessor at the firmware it runs: the image's first boot would
# otherwise reflash it with the vendor's.
INHERIT += "hold-m7"

# The authorized key, when PX8_SSH_PUBKEY is set.
INHERIT += "pin-ssh-key"
