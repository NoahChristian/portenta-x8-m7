# Why a self-built kernel cannot boot under the board's own bootloader

Observed 2026-11-24. Every figure is output from the board or from its eMMC
backup, not recollection.

## The question this answers

Whether the Xenomai 4 kernel and the debug-enabled modules can be put onto the
board without replacing the bootloader. Keeping the vendor's bootloader is the
lower-risk option by a wide margin, because the only recovery path for a bad
one is restoring the whole eMMC. The answer is no, and the reason is a signing
key.

## The deployed kernel is not a kernel

```
$ od -An -tx1 -N4 /boot/ostree/lmp-<checksum>/vmlinuz-5.10.93-lmp-standard
 d0 0d fe ed
```

`d00dfeed` is the device-tree magic. The file called `vmlinuz` is a flattened
image tree (FIT) — a container holding the kernel and every device tree.
Decompiled with `dtc -I dtb -O dts`, it holds `kernel-1`,
`fdt-arduino_portenta-x8.dtb`, `fdt-freescale_fsl-imx8mm-evk.dtb` and about
thirty carrier overlays. u-boot boots a named configuration out of it:

```
bootcmd_dtb=imxtract ${fit_addr}#conf-${fdt_file_final} fdt-${fdt_file_final} ${fdt_addr}
fdt_file_final=arduino_portenta-x8.dtb
```

There is no `.dtb` file anywhere on the root filesystem. The parameters a
replacement would have to match are in that container and were read from it
rather than guessed: the kernel is `gzip` compressed with load and entry both
`0x40480000`; base device trees load at `0x43000000`; overlays carry no load
address; every image has `hash-1 { algo = "sha256" }`.

## Every configuration in it is signed

```
signature-1 {
    algo = "sha256,rsa2048";
    key-name-hint = "ubootdev";
    sign-images = "kernel\0fdt\0ramdisk";
    signer-name = "mkimage";
    signer-version = "2022.01";
};
```

## And the bootloader requires that signature

This is the measurement that settles it. The bootloader area was taken from
the eMMC backup rather than from the running system, starting at the sector
the machine configuration names (`IMX_BOOT_SEEK = "33"`), and every
device-tree blob inside it was decompiled. Two carry a `/signature` node:

```
u-boot control device tree:
    key-ubootdev { required = "conf"; algo = "sha256,rsa2048"; }

secondary program loader control device tree:
    key-spldev   { required = "conf"; algo = "sha256,rsa2048"; }
```

**`required = "conf"` means every FIT configuration must verify against that
key before u-boot will boot it.** The chain is two deep: the loader requires
the u-boot container signed with `spldev`, and u-boot requires the kernel
container — and the boot script, which is also a FIT — signed with
`ubootdev`. Neither private key is in the layers; both are generated at build
time by whoever built the shipped image.

So no kernel this project builds can boot under this bootloader. Nothing
about the kernel, the modules or the device tree changes that.

## Our own bootloader does not require signatures

```
UBOOT_SIGN_ENABLE="0"
SPL_SIGN_ENABLE="0"
signature nodes in the built u-boot device tree: 0
```

Which is the way in, and the cost of taking it. Replacing the bootloader with
one that verifies nothing removes verified boot from the board. For a bench
instrument that is acceptable and it is reversible, because the stock
bootloader is in the backup; it is recorded here so that it is a decision
rather than a side effect.

### What switching it off actually changes, which is narrower than it sounds

**Against someone holding the board, nothing.** Both boot switches ON puts
the chip in serial download mode, where the eMMC is ignored entirely and it
waits to be handed code over the cable - which is how this board gets
flashed and how it gets recovered. Nothing here indicates the chip's secure
boot fuses are closed, and this project has never closed them. With that
path open, signature enforcement in the bootloader was never an obstacle to
anybody with physical access and a cable.

**Against a remote attacker, a great deal.** With `required = "conf"`
enforced, someone who gets root once cannot leave a kernel of their own
behind: the bootloader refuses it at the next boot, so the compromise does
not survive a power cycle. With enforcement off, that same one-time root
becomes permanent and sits below the operating system. Given that the board
ships with a guessable default login that grants root - see
`bringup_sop.md` - that is the realistic path, not the cable.

So the property being given up is **resistance to persistence after a
remote compromise**, and the mitigation for it is the network posture in the
runbook rather than anything in the bootloader.

## Why the modules cannot be loaded into the running kernel instead

```
$ zcat /proc/config.gz | grep MODULE_SIG
CONFIG_MODULE_SIG=y
CONFIG_MODULE_SIG_FORCE=y
```

The running kernel refuses unsigned modules, and that key is not available
either. Three cheaper routes were checked and all are closed:

- **No debug switch at run time.** `x8h7_drv` exposes exactly one parameter,
  `bufsiz`.
- **`x8h7_dbg_set` is not a level setter.** Its signature is
  `int x8h7_dbg_set(void (*hook)(void*, uint8_t*, uint16_t), void *priv)` —
  it registers a callback from another module, and that module would have to
  be loaded, which is the same wall.
- **Dynamic debug needs privilege the session does not have.** The running
  kernel does set `CONFIG_DYNAMIC_DEBUG=y`, but
  `/sys/kernel/debug/dynamic_debug/control` is unreadable as `fio` and sudo
  is password-gated.

## A correction: symbol presence was never the right test

`pkt_dump` was earlier reported as proven present in the built module because
`nm` showed `T pkt_dump`. **The stock module exports that symbol too.** The
driver defines the function twice and selects between them with
`#if defined(DEBUG)` — a real implementation and an empty stub — and the call
sites are unconditional. So the symbol is present either way and says
nothing. The size is what distinguishes them:

```
our 6.1.24 build:   0000000000000000 0000000000000178 T pkt_dump
stock 5.10 module:  0000000000000410 0000000000000018 T pkt_dump
```

376 bytes against 24. The conclusion held; the evidence for it did not.

## A correction: the automatic rollback is narrower than it looked

The bootloader does carry rollback machinery, and an earlier note here
claiming there was none was too pessimistic:

```
bootcount=0   bootlimit=5   rollback=0   upgrade_available=0
load_image=... else echo "error occured while loading ${image_path},
    scheduling rollback after reset ..."; run rollback_setup;
    run saveenv_mmc; run set_primary_boot; reset; fi;
```

A kernel container that fails to **load** does trigger a rollback and reset
with no help from Linux. But `fw_printenv` shows **no `altbootcmd`**, so the
`bootlimit` counter has nothing to fall back to, and a container that loads
and then fails verification fails later, inside `bootm`. Recovery for that
case is the eMMC restore, not the counter.

## An aside that cost three diagnoses: a 502 that was not a server fault

Recorded here because the failure mode is worth recognizing rather than
because it touches signing. The Xenomai 4 userspace would not fetch:

    git clone --bare --mirror https://source.denx.de/.../libevl.git
        failed with exit code 128, no output

Read as an upstream outage first - wrong, the host answers. Then as broken
IPv6, because the build environment resolved only an address of that family -
wrong, forcing either family gives the same result and both environments
reach the same address. What it is:

    default client identification (curl, git):  http 502
    browser-like identification:                http 200

Five attempts each way. The host runs a proof-of-work gate that answers
browsers and refuses automated clients, and reports that refusal as a
gateway error. So the message said the server was failing when the server was
fine and the client was being turned away.

**The gate was not worked around.** Two reasons, and the second is the one
that mattered: defeating it is what it exists to prevent, and it would not
have fixed anything, because the host is being retired - its operator
announced a wind-down and entered liquidation in July 2025. The URL was
stale, not blocked.

The project's current location is GitLab, and the move was **verified as the
same history rather than as a URL that works**, because a fork or a re-import
would also fetch and would build different sources under the same revision
name:

```
git cat-file -e 49beb39a88fbb7bca43ab27ac9e53abbb1695262   present
merge-base --is-ancestor <that> refs/heads/master          yes
```

One near-miss worth keeping: `git ls-remote` reported that revision
**absent**, because it lists only ref tips and the pinned commit is older
than any of them. Taken at face value that would have condemned the correct
host.

## What signing cost, concretely

It is worth separating the principle from the bill. Verified boot is a good
property and the vendor was right to ship it. What it cost here was a day,
and the cost landed in a specific shape worth recognizing before anyone
repeats it.

**It made the cheap deployment route impossible, and only measurement showed
that.** The obvious plan was to leave the working bootloader and the working
userspace alone and put only a kernel and its modules onto the board - small,
reversible, no bootloader risk. That plan is dead on arrival, because the
bootloader will not load a kernel container it cannot verify, and the key is
not available. No amount of care on the kernel side changes it.

**The failure would not have announced itself.** Nothing in the build warns
that the kernel it produces cannot boot on the target. A flash would have
succeeded, and the board would have come up on its old kernel or not at all,
with the cause three layers away from anything on screen. It was found by
decompiling the bootloader's own control device tree out of the eMMC backup -
which is not where anyone looks first.

**It forced a larger change than the goal required.** Because the trust
anchor lives inside the bootloader, replacing the kernel meant replacing the
bootloader, and replacing the bootloader meant flashing a whole image:
bootloader, kernel, device trees and userspace together, on a board whose
only recovery is a full eMMC restore. The goal was to observe one link. The
blast radius became the entire system image.

**And the key is unobtainable rather than merely unavailable.** It is
generated at build time by whoever built the shipped image. There is no
customer-facing way to request it, and there should not be - a development
signing key that could be handed out would not be a signing key. So the
options really were "replace the chain of trust with one you control" or
"never run your own kernel".

## How to turn signing back on

The configuration supports it; it is off because this bench needed to boot
its own kernel, not because it is hard. The variables already exist, and the
key name already matches what the vendor's bootloader looks for:

```
UBOOT_SIGN_ENABLE  = "0"      <- off
SPL_SIGN_ENABLE    = "0"      <- off
UBOOT_SIGN_KEYNAME = "ubootdev"
UBOOT_SIGN_KEYDIR  = "<build>/conf/keys"
FIT_GENERATE_KEYS  = "0"
FIT_KEY_GENRSA_ARGS = "-F4"
```

To sign with a chain you own:

1. **Make keys**, RSA-2048, one per stage - `ubootdev` for the bootloader
   verifying the kernel, `spldev` for the loader verifying the bootloader -
   and put them in `UBOOT_SIGN_KEYDIR`. Setting `FIT_GENERATE_KEYS = "1"`
   lets the build create them instead; take that only if you accept keys
   whose generation you did not witness.
2. **Enable both stages**: `UBOOT_SIGN_ENABLE = "1"` and
   `SPL_SIGN_ENABLE = "1"`. Signing only the kernel leaves the loader
   accepting any bootloader, which verifies the lock and leaves the door off.
3. **Flash the bootloader and the kernel as a set.** The public key is
   embedded in the bootloader's control device tree, so a kernel signed with
   a new key will not boot under an old bootloader, and vice versa. This is
   the step that bites: they are one unit from now on.
4. **Keep the private keys out of the repository.** `*.pem` is already
   ignored by name and by extension. A key committed once is a key to
   regenerate, and every image signed with it to re-sign.

The thing to understand before choosing: **signing moves the recovery
problem.** Today a bad image is recoverable because the loader will run
anything. Once the chain is closed, a mistake in the signing configuration
is recoverable only through the serial download path, because the board will
refuse everything else - including the image you just built. That is the
property you are buying, working exactly as intended.

## What is reversible, and how

`fw_setenv` works from Linux against `/mnt/boot/uboot.env`, so the boot
target can be changed back as long as Linux still boots. Beyond that the
backup is the recovery path, and it is verified: uncompressed length equal to
the device size exactly, contents `md5 cd6e1e8bb92b31c8c6600beccc2dcc53`.
