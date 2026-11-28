# Updating this board, and why it is two problems

Over-the-air (OTA) update on the Portenta X8 is not one mechanism. The
STM32H747's two cores and the i.MX 8M Mini's Linux system fail differently,
recover differently, and are owned by different tooling. Treating them as one
program is how a design ends up with a safe coprocessor path bolted to a Linux
path that cannot be rolled back.

This page records what was measured on the board, which parts of an existing
update design on this bench transfer, one place where our own plan is stronger
than the design it cites, and the decision the Linux half needs before
anything is written.

Nothing here is implemented yet. It is the basis for deciding.

---

## What was measured, and when

**On the board, 2026-11-28**, over secure shell. Commands and full output are
in `MEASURED.md`; this is the part that constrains an update design.

### The Linux side has no atomic update and no rollback

```
PRETTY_NAME="Linux-microPlatform Base (no ostree) 4.0.22"

ostree              /usr/bin/ostree      <- the binary is present
/ostree             absent               <- the system is NOT ostree-deployed
/sysroot/ostree     absent
aktualizr-lite      absent
fioctl              absent
swupdate            absent
rauc                absent
mender              absent

/dev/mmcblk2p2  /  ext4  rw,relatime     <- single read-write root
root=/dev/mmcblk2p2

mmcblk2      14.6G disk
|-mmcblk2p1  83.2M part                  <- boot
`-mmcblk2p2  14.5G part /                <- the only root; there is no second

units matching ota|update|aktualizr|sota:  none that pull anything
```

**The `ostree` binary being present and the system not being deployed by it is
the whole finding.** The tool is in the image and the image does not use it, so
a search for the command answers yes and the capability is absent. The image
says so in its own name, and the filesystem confirms it.

Consequences, in order of how much they shape a design:

- An update that rewrites files in place and fails part way through leaves a
  mixed system, and there is no previous deployment to return to.
- The kernel, device tree, kernel modules, systemd units and firmware blobs
  have no delivery path at all today.
- Nothing on the image is watching for an update, so any trigger is ours to
  build.

### The board can neither compile nor install

```
absent: gcc, g++, cc, clang, make, cmake, ld, python2, pip3, perl,
        node, ruby, lua, java, go, rustc
package managers: opkg, rpm, dpkg, apk - all absent
python3 pip module: no      python3 venv module: no
```

Present as delivery channels: `docker` 25.0.2-ce, `ctr`, `git`, `curl`, `wget`,
`scp`. Present and useful: `openssl` 3.0.15, `openocd` 0.11.0, `bash`, `awk`,
`systemd` 250.

**So an update to this board is a copied artifact or a container image, built
elsewhere.** Nothing can be assembled on the board itself.

### The coprocessor side already has a flashing path, and it is the strong half

```
/usr/arduino/extra/
    openocd_script-imx_gpio.cfg
    program.sh      program-h7.sh      reset.sh
    load_modules_pre.sh   load_modules_post.sh   unload_modules.sh
openocd  /usr/bin/openocd
```

Linux drives serial wire debug (SWD) into the STM32 by bit-banging i.MX
general-purpose input/output pins. **It does not depend on the STM32
running.** That single property is what separates this board from most
coprocessor update designs and is returned to below.

---

## The pattern worth inheriting

A sibling project on this bench implements signed OTA for an Arduino board and
documents both what it protects and what it does not. Its design is sound and
most of it transfers unchanged. What follows is the transferable part, not a
description of that project.

### Transfers verbatim

- **Verify the signature before staging anything.** Elliptic Curve Digital
  Signature Algorithm over the P-256 curve (ECDSA P-256), hashing with the
  Secure Hash Algorithm at 256 bits (SHA-256). The device carries only the
  public key, so reading a board's flash gives no way to sign for it.
- **That makes the transport nearly irrelevant.** Plain Hypertext Transfer
  Protocol (HTTP), a hostile server, name resolution we do not control: an
  image not signed by the matching private key is rejected before any staging
  file is touched. Transport Layer Security (TLS) buys confidentiality, which
  is a different property and costs flash.
- **Magic last in the trailer, so the reader seeks from the end:**
  `[ image bytes ][ signature, distinguished encoding rules ][ uint16 signature length ][ magic ]`
- **The trigger is local.** The unit commands its own update; nothing inbound
  starts a flash. This is an attack-surface property rather than a
  convenience.
- **A missing signing key is a build failure with no artifact**, never a
  warning and never a fallback to a default key. A build that can silently
  fall back to a default key eventually does, and then images are signed by a
  key the fleet does not expect.
- **One key per application, and prove the separation with a key that must be
  refused** rather than only with one that must pass. A test that only ever
  exercises acceptance cannot tell a working check from an absent one.
- **Completeness guards are named as transfer integrity, in the code and in
  the documentation.** A declared length and a stall timeout catch dropped
  connections and crashed servers. An attacker serves a complete image of the
  correct length, so these guards decide nothing about whether an image may
  run.
- **Ask the block device for its geometry; never hardcode an erase size.** One
  recovery command there erased three regions whose erase units were 256 KB,
  4 KB and 128 KB. A hardcoded size was legal in one region and rejected in
  another, and left uncleared exactly the area the command existed to clear.
- **Verify each step rather than trusting a composite verb.** A single
  "upgrade" command that uploads and flashes reports success for the upload
  and says nothing about the flash.
- **Ship the update path, then use it as the development path.** An update
  mechanism exercised only at release is a mechanism nobody has tested.

### What a signature does not give

- **No rollback protection.** An older, legitimately signed image replays.
  Signed and versioned is a separate property, and a monotonic version check
  refused by the device is what provides it. Our `whoami` negotiation makes
  versions legible; it does not refuse an old one.
- **No statement about whether the image runs.** The signature is checked
  before staging and the bootloader applies what it is given.
- **No secrecy for anything compiled into the image.** Every copy of an image
  served carries whatever was built into it, so credentials belong in a
  partition outside the update unit.

### One correction: the per-core magic has to be inside the signed hash

This project's plan, which is held outside this repository, asserts that the
hash covers `image || magic` with distinct per-core magics, so that a
Cortex-M4 image presented for the Cortex-M7 bank is *invalid* rather than
merely misrouted — and cites this bench's existing design as the precedent.

**That precedent does not do it.** Reading its signing tool: the signature is
computed over the firmware bytes alone, and its per-board magic lives in a
separate container protected by a cyclic redundancy check. The two facts are
not bound together, so relabeling an image for another target does not break
its signature.

So the binding is **ours to specify**, not ours to inherit. It matters more
here than there, because this board has two flash banks on two cores reached
through one tool, and the realistic failure is a stale argument naming the
wrong file rather than an attacker.

---

## The coprocessor path: the X8 removes the failure that design could not cover

The existing design states its own gap plainly: an image that is complete,
correctly signed, and does not boot is installed anyway, and the cost is a
visit to the board with a cable. One slot, no revert, and a bootloader with no
opinion about whether what it applied will run.

**On this board that row changes.** Linux keeps the previous image, owns both
STM32 cores' flash over SWD, and SWD works whatever the coprocessor is doing —
so a coprocessor image that does not boot is recovered locally and
automatically, with no cable and no jumper. Exercised already: a stock image
was read back, reflashed and confirmed, with Linux never restarting.

What the coprocessor path still needs, and none of it is hard:

- the per-core magic inside the signed hash, per the correction above
- a monotonic version refused on rollback
- confirmation from a health gate — `whoami` answering with the expected
  version over the link — rather than from the flashing tool's exit status
- pending state on disk, so a reboot inside the confirmation window reverts
  with no code of ours needing to run
- update resources acquired once per boot, so a refused update leaves the
  system able to try again

---

## The Linux path: a decision before any code

Two routes. They are **not exclusive**, and the recommendation below is that
the eventual arrangement uses both.

### Option A — containerize the application

Deliver the application as a container image. `docker` and `containerd` are
already on the board, so this needs no platform work.

**For:**

- **The root filesystem stops being the update unit.** A failed pull leaves
  the previous image running, and the runtime keeps prior images so a revert
  is selecting an earlier digest.
- **Nothing has to be built or installed on the board**, which is the only
  thing that fits the measured absence of a compiler and a package manager.
- **No platform rebuild, no reflash, no bootloader risk.** The vendor image,
  its kernel and its coprocessor reflash path stay exactly as measured.
- **Versioning and rollback are native.** Image digests are already the
  identity, so "which version is running" needs no scheme of ours.
- **Cheap to start.** A registry, or a tar file and `docker load` over the
  network, is enough to begin.

**Against:**

- **It covers the application and nothing else.** The kernel, device tree,
  kernel modules, systemd units, network configuration and firmware blobs
  remain undeliverable.
- **It cannot deliver what this project already needs.** The inter-chip link
  is silent because the kernel's bridge driver and every vendor coprocessor
  firmware on this image implement different framings, and the fix is a kernel
  recipe revision. No container can carry a kernel module for a kernel it does
  not build.
- **The isolation erodes where this project needs the host.** Reading `/sys`,
  driving SWD through `openocd`, and talking netlink all need host namespaces
  or privilege, so the parts of our system that matter most run with the
  isolation turned off.
- **No atomicity underneath.** The layer store sits on the same single
  read-write root, so a power loss during a pull can still leave that store
  damaged, with nothing to fall back to.
- **An operational chore arrives with it.** The layer store grows and needs
  pruning, on a board nobody is watching.
- **The runtime itself is part of the platform.** A fix needed in `docker`,
  the kernel or `openssl` requires the other route regardless.

### Option B — rebuild as an ostree-deployed image

Rebuild the platform image with ostree deployment and an update client, and
reflash the board once to get there.

**For:**

- **Whole-system atomicity and rollback.** Kernel, device tree, modules,
  units and firmware are versioned together, and a deployment that does not
  boot falls back to the previous one. This is the property the Linux side
  lacks entirely today.
- **It delivers what the project is blocked on.** The kernel-side driver
  revision that would make the inter-chip link speak is reachable only this
  way.
- **It is the platform's intended design.** The image names its own absence of
  it, the `ostree` binary is already present, and the build layers are already
  fetched on the build host, so this is configuration and a build rather than
  new ground.
- **Signed deployments and anti-rollback come from the platform's own client**
  instead of being hand-rolled beside it.
- **One mechanism to reason about** for everything below the application.

**Against:**

- **It discards the current board state unless that state is reproduced in the
  image.** Everything standing up right now lives in `/etc` or
  `/usr/local`: the coprocessor reflash hold, the wireless profile, the
  address-resolution settings, the multicast resolution fix, and the status
  service. Each becomes an image recipe or is re-applied by hand after every
  deployment.
- **A reflash is a chance to make the board unbootable**, recoverable only
  over universal serial bus in device firmware upgrade mode. The partition
  layout and `root=` handling both change.
- **Build cycles are long and a mistake costs another one.** The first build
  is the longest.
- **It needs a deployment source and a key.** The update client and the
  signing arrangement are absent from this image and bring a decision about a
  vendor cloud account or a self-hosted source.
- **More parts to own permanently:** a build, a signing key, a deployment
  server and a client on the board.
- **Application iteration slows down.** Every application change becomes an
  image build unless Option A is adopted as well.

### Side by side

| | containerized application | ostree-deployed rebuild |
|---|---|---|
| covers the application | yes | yes |
| covers kernel, device tree, modules, units | **no** | yes |
| delivers the driver revision this project needs | **no** | **yes** |
| rollback of what it covers | by image digest | whole deployment |
| atomicity of the filesystem underneath | none | yes |
| needs a platform rebuild | no | yes |
| needs a reflash, with a chance of an unbootable board | no | yes |
| risk to the state the board carries today | none | **loses it unless reproduced** |
| already supported by this image | yes, measured | no, absent |
| new infrastructure to own | a registry or a file drop | build, key, deployment source, client |
| time to first working update | hours | days |

### Recommendation

**Both, in that order, and for different jobs.**

Option A first, because it costs nothing this image does not already provide
and it makes the application independent of the platform immediately. Option B
when the kernel-side change is wanted — which it already is, since the
inter-chip link cannot be fixed any other way.

The mature arrangement is the one the platform was designed for: ostree for
everything below the application, containers for the application. Reaching it
in that order means the application update path is working and exercised
before the platform rebuild begins, so a failed rebuild does not also take the
application's delivery path with it.

**One thing to settle before Option B starts:** every item of board state
listed under its objections needs to become part of the image, or an
after-deployment step that runs by itself. The list is short today and will be
longer later, and it is the part of a platform rebuild that is discovered
rather than planned.

---

## Not decided here

- Whether the demonstration tenant's data path tolerates an application
  restart, which decides whether a container update needs a quiescent window.
- Whether the Linux root should stay a single read-write filesystem at all
  once Option B is on the table.
- Whether coprocessor images are served from the same source as the
  application, or kept separate so a Linux update cannot carry a coprocessor
  image with it.
