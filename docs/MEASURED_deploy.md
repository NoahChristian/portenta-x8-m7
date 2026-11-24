# What the board is running, and why the kernel cannot simply be swapped

Observed on hardware 2026-11-24. Every figure below is output, not recollection.

## The instrument was built, and it works

The Xenomai 4 kernel and the debug-enabled modules exist and are verified:

```
linux-lmp-fslc-imx-xeno4-6.1.24+gitAUTOINC+fbe5b02b65_25aa4b67c7

CONFIG_EVL=y            CONFIG_DOVETAIL=y       CONFIG_IRQ_PIPELINE=y
CONFIG_PREEMPT=y        CONFIG_HIGH_RES_TIMERS=y
# CONFIG_MODULE_SIG is not set

Image--6.1.24+git0+...-portenta-x8-20261124205011.bin   22,864,384 bytes
modules--6.1.24+git0+...-portenta-x8-20261124205011.tgz  8,762,462 bytes
```

The debug dump is in the binary rather than merely requested. From the
deployed package, not the work tree:

```
x8h7_drv.ko   20448 B   0000000000000000 T pkt_dump
```

It is in **only** that module - checking `x8h7_ui.ko` instead reported a false
negative, because the dump belongs to the core driver.

## The running system is a generation behind what was built

```
$ uname -a
Linux portenta-x8 5.10.93-lmp-standard #1 SMP PREEMPT Thu Jan 20 20:01:30 UTC 2022

$ cat /etc/os-release
VERSION="4.0.3-674-88"            ID=lmp-xwayland
```

So the board runs **5.10.93** and the build produced **6.1.24**. That is a
major version jump, not a kernel swap, and it is the fact that decides the
deployment route.

## Why the modules cannot be loaded onto the running kernel

```
$ zcat /proc/config.gz | grep MODULE_SIG
CONFIG_MODULE_SIG=y
CONFIG_MODULE_SIG_FORCE=y
CONFIG_MODULE_SIG_ALL=y
```

The running kernel refuses unsigned modules outright. The newly built kernel
does not set `CONFIG_MODULE_SIG` at all, so the debug modules load there -
but only there. Loading them means booting that kernel.

## Why booting only the new kernel is not viable either

```
$ ostree admin status
* lmp 85654f4f56a2f4d58e0701ffbc4da029dd759437e8da16fa3b4a53f92aca38f9.0
    Version: 4.0.3-674-88
    origin refspec: lmp:portenta-x8-lmp

$ ls -la /boot/ostree/*/
-rw-r--r-- 2 root root        0  initramfs-5.10.93-lmp-standard.img
-rw-r--r-- 3 root root 15703506  vmlinuz-5.10.93-lmp-standard

$ df -h / /boot
/dev/mmcblk2p2   14G  1.8G   12G  14% /
/dev/mmcblk2p2   14G  1.8G   12G  14% /boot
```

Three findings, and the third is the blocker:

- **There is no initramfs.** The file is zero bytes, so the kernel boots
  directly. This would have made a kernel swap easier, not harder.
- **`/boot` is a directory on the root filesystem**, not the separate
  `mmcblk2p1` partition that was backed up. The kernel lives inside the
  OSTree deployment, keyed to its checksum.
- **The device tree and the drivers have to match the kernel.** A 6.1 kernel
  needs the device tree built alongside it; the one on the board was built
  for 5.10. Placing a 6.1 kernel beside a 5.10 device tree and a userspace
  from 2022 changes three things at once, which is the opposite of what an
  instrument is for.

**There is exactly one deployment, so there is no rollback slot.** OSTree
usually keeps the previous deployment to fall back to; this board has only
the current one. Recovery from a bad image is therefore the full eMMC backup,
not `ostree admin undeploy`.

## The route chosen, and what makes it safe

Build the complete image so kernel, device tree, modules and userspace are
one consistent set, then flash it. The safety net is already in place and
independently verified:

```
emmc-full-4.0.3-674-88.img.gz    940,861,054 compressed
                              15,655,239,680 uncompressed = exact device size
                              md5 cd6e1e8bb92b31c8c6600beccc2dcc53
```

## The baseline this has to reproduce afterwards

```
$ cat /sys/kernel/x8h7_firmware/version
0.0.2-next-0980463-20221013

$ ls -la /dev/x8h7_ui
crw------- 1 root root 511, 0 /dev/x8h7_ui
```

Those two are the check that the new image still has a working bridge at all,
before any conclusion is drawn from what `pkt_dump` prints.
