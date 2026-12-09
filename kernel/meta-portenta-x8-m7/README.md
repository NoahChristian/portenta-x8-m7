# meta-portenta-x8-m7

This project's Yocto layer, for Linux microPlatform (LmP) kirkstone. It
holds every change the image build makes to the pinned upstream layers, so
a `repo sync` no longer reverts any of them and nothing has to be reapplied.

## Using it

`kernel/lmp_conf.sh` does both steps, as `QUICKSTART.md` path 3 runs it.
By hand, in this order, because `bitbake-layers` parses `local.conf` and
cannot find the configuration file until the layer is listed:

```sh
bitbake-layers add-layer <this repo>/kernel/meta-portenta-x8-m7
```

then in `conf/local.conf`:

```
require conf/portenta-x8-m7.inc

# Optional, per bench, never committed:
PX8_ETHADDR = "AA:BB:CC:11:22:33"
PX8_SSH_PUBKEY = "ssh-ed25519 AAAA... you@example"
```

Adding the layer alone changes nothing; the `require` line opts in. Build
parallelism stays in `local.conf` too, because it belongs to the build
machine: `kernel/fix_parallelism.py` sets it.

## What it changes

| Change | Where | Why |
|---|---|---|
| distribution `lmp-base`, kernel `linux-lmp-fslc-imx-xeno4` | `conf/portenta-x8-m7.inc` | a plain root the two-bank boot chain can boot, on the real-time kernel |
| machine feature `xeno4` | same | the Xenomai 4 userspace refuses to build without it |
| U-Boot `imx-2022.04` | same | the version Arduino's bootloader patches were written for |
| U-Boot in the `UBOOT_CONFIG` style | same, and `classes/px8m7-uboot-config.bbclass` | otherwise the bootloader image is never assembled |
| combined boot container `flash_evk` | same | the only form the flashing tool can upload |
| packages `lmp-device-tree openocd coreutils libubootenv-bin` | same | the bridge's device tree overlay, the coprocessor recovery tool, and diagnostics |
| hold the coprocessor reflash | `classes/hold-m7.bbclass` | the first boot would otherwise write the vendor's firmware over this project's |
| authorized key | `classes/pin-ssh-key.bbclass` | a flash would otherwise take remote access with it |
| fixed hardware address | `recipes-bsp/u-boot/u-boot-base-scr.bbappend` | the bootloader's address is otherwise random every boot |
| the MIT bridge driver | `kernel/x8h7_host/x8h7.bb`, built in place | replaces the vendor's driver, at a higher layer priority |
| kernel patch and fragments | `recipes-kernel/linux/` | direct memory access (DMA) burst patch, tracing, oops-log store, processor speed control |
| coprocessor firmware recipe's compiler | `recipes-kernel/linux-firmware/` | the vendor recipe's `make` cannot find its compiler |
| Xenomai 4 userspace source | `recipes-kernel/xenomai4/` | its old host refuses automated fetches |

Until 2026-12-09 each of these was a script under `kernel/` that edited the
fetched layers or `local.conf`, run in order by `kernel/apply_local_fixes.py`.
Each script's account of the failure it fixed is in git history.

## License

MIT, like the rest of the repository, except the kernel patch it applies
from `kernel/spi-imx/`, which is GPL-2.0-or-later.
