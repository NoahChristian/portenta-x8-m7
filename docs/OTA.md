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

It began as the basis for deciding, before anything was built. Both halves
are built now: the coprocessor loader, `tools/m7load.py` ("The coprocessor
loader, as built"), and the two-bank Linux update, `tools/x8bank.py` ("The
i.MX side, as a two-bank update"). The sections before those are kept as the
record of the decision.

---

## What was measured, and when

**On the board, 2026-11-28**, over secure shell. Commands and full output are
in `MEASURED.md`; this is the part that constrains an update design.

### The Linux side shipped with no atomic update and no rollback

*The measurements in this section are the starting condition, not the current
one. A two-bank layout with an automatic revert was built, installed and
exercised on 2026-11-28 — see "The i.MX side, as a two-bank update" below.
This section is kept because it is what the design had to answer, and because
a second board still arrives in this state.*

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

### The four mechanisms, named one at a time

A two-slot update is not one feature. It is four, and they are separable:

1. **a second slot** — somewhere to put the new image that is not where the
   running image lives
2. **a check that can refuse** — something inspects the image and declines to
   install it, before it is ever reachable by the processor
3. **a confirmation step** — the new image has to assert that it works, and
   silence means it did not
4. **an automatic revert** — the previous image comes back with no operator
   and no tool involved

**The serial wire debug path on this board provides none of the four.**
OpenOCD erases bank 1 and writes the file it was handed. There is no second
copy, nothing inspects the file, nothing asks afterward whether the result
runs, and nothing puts the old image back. A wrong file flashes exactly as
readily as a right one, and the flashing tool reports success either way.

**What this path provides instead is independence from the image it writes.**
Serial wire debug is a port on the silicon, answered by the debug hardware
rather than by the running program, so it works whether or not the
coprocessor is executing anything. That is why there is no bench visit here:
the Linux side can always rewrite the flash.

Those are different properties and neither substitutes for the other.
Independence from the written image makes a bad flash **repairable**; the four
mechanisms above are what make one **unlikely, detected, and undone**. This
board starts with the first and has to be given the rest, and it has to be
given them in software on the Linux side, because there is no bootloader in
the path to supply them.

Measured 2026-11-28: a second slot is not blocked by capacity. Bank 1 is 1 MB
and our Zephyr coprocessor image is 28,384 bytes, so a second slot costs under
3% of the bank. What it needs is code on the coprocessor to choose between the
slots at startup.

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

## What the vendor's own tooling does

Read from Arduino's documentation source, 2026-11-28, rather than from the
rendered pages — the published page is assembled in the browser and a fetch of
it returns an empty document.

### For this board there are three documented paths, and they are not peers

| path | what it is | what it costs |
|---|---|---|
| the board's own web wizard | a page served from the board, reached by forwarding a port over the Android Debug Bridge (ADB); one button checks and one applies | **"not a complete over-the-air update. It only updates the default image and containers, overwriting any custom container applications."** Their warning, not ours |
| the board manager | the real update path: a Foundries.io Factory, with deployments rolled out through its "Waves" mechanism | **an Arduino Cloud for Business account with the Portenta X8 Manager** |
| NXP's Universal Update Utility (`uuu`) | whole-image reflash over universal serial bus with the board in its boot programming mode | everything on the board |

The reflash artifacts are `lmp-factory-image-portenta-x8.wic.gz` and
`mfgtool-files-portenta-x8.tar.gz`, published as one archive, applied with
`uuu full_image.uuu`. Entering programming mode is a hardware act: on one
carrier, hold `BOOT` within two to three seconds of power-on, press reset, and
release both; there is also a documented sequence that rewrites the bootloader
sector so the internal bootloader defaults to that mode.

### Two findings that bear directly on the choice below

**Option B is the vendor's supported path, not a novel idea — and it is
Foundries.io.** The board manager path *is* ostree deployment with an update
client, operated from a Factory. So the objection raised under Option B about
needing a deployment source and a key is not speculative: it is documented as
a commercial account dependency. Self-hosting an alternative source is
possible and is a separate decision.

**This board has been taken off that path, by us.** The image reports
`IMAGE_VERSION=local-image` and names itself "(no ostree)", and `fioctl` and
`aktualizr-lite` are both absent. A locally built image is not a Factory
deployment, so the vendor update mechanism has nothing to talk to. That was
the right trade for kernel work and it is worth recording as a trade rather
than discovering it when an update is wanted.

**And the vendor's own wizard would overwrite Option A's artifacts.** It
updates "the default image and containers", so containers of ours are not
protected from the vendor path either. Whichever option is taken, the vendor
wizard is not a thing to run casually on a configured board.

### Patterns from Arduino's newer boards worth taking

Their current flasher — for other boards, not this one, which uses a different
silicon vendor's download mode — carries four patterns this project should
copy regardless of which option below is chosen.

- **A dedicated user-data partition that survives a reflash.** On one of those
  boards a `userdata` partition is mounted at a fixed path and preserved by
  default, with an explicit flag to keep it; on another there is no such
  partition and the documentation says plainly that flashing erases
  everything. **This is the direct answer to Option B's worst objection**, and
  this board has no such partition: a single 14.5 GB root, measured above.
  Carving one and keeping board state in it is cheap and makes a reflash
  survivable.
- **Downloading and applying are separate verbs.** An image can be fetched in
  advance and a local file flashed later. That makes the network failure and
  the flash failure two different events with two different recoveries.
- **Versions are enumerable and pinnable.** A command lists what is available
  and a flag selects a specific version instead of the newest. Updating to
  "latest" with no way to name a version is how a fleet becomes
  unreproducible.
- **The recovery tool is separate from the integrated path and does not need
  the board to be reachable.** The happy path lives in the application; a
  standalone command-line tool exists for a board that no longer answers.

One more, stated as a caution rather than a pattern: their flasher documents
that **flashing cannot be stopped once it starts**, and the remedy for a
failure is to retry, possibly several times. There is no atomicity being
offered. Any design of ours should say so with the same directness rather than
implying a safety it does not have.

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
  deployment. **Mitigated by a user-data partition**, which is what the
  vendor's newer boards do and what this board does not have — see the
  patterns section above. Carving one is worth doing before a rebuild rather
  than after.
- **The deployment source is a commercial dependency as documented.** The
  vendor's supported route is a Foundries.io Factory reached with an Arduino
  Cloud for Business account. Self-hosting an ostree remote avoids the account
  and adds a server of ours to own.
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
| is the vendor's supported path | no — the vendor wizard overwrites custom containers | yes, via a Foundries.io Factory |
| needs a commercial account as documented | no | yes, unless an ostree remote is self-hosted |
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

**Two things to settle before Option B starts.**

First, a **user-data partition**, carved before the rebuild rather than after.
Every item of board state listed under Option B's objections either lives
there and survives a reflash, or becomes an image recipe, or gets re-applied
by hand every time. The list is short today and will be longer later, and it
is the part of a platform rebuild that is discovered rather than planned.

Second, **where deployments come from**: the vendor's Factory, with the
account that implies, or an ostree remote of our own. That choice decides
whether anti-rollback and signed deployments arrive with the platform or
become ours to build, so it belongs before the first build rather than after
it.

---

## The four patterns, as implemented

Two host tools, both runnable with no board present for everything except the
verbs that must touch one.

| pattern | where it lives | state |
|---|---|---|
| fetching and applying are separate verbs | `tools/x8image.py download` / `apply` | download, verify and the refusal path all exercised; `apply` refuses and says why |
| versions enumerable and pinnable | `tools/x8image.py list` | works, and the limit is upstream's, recorded below |
| recovery does not need the board reachable | `tools/x8image.py`, host-side, no board contact for `list`, `download`, `verify`, `selftest` | exercised |
| state survives a reflash | `tools/x8state.py capture` / `plan` / `restore` | capture, plan, both refusal paths and a full restore all exercised on hardware; the partition is still to carve |

### What upstream allows, and what the store adds

Measured 2026-11-28 against the vendor's download repository:

```
image-latest.tar.gz              200   786192438 bytes   Wed, 03 Jun 2026
image-95.3 / 95 / 888.tar.gz     404   every version form tried
.sha256 / .md5 / SHA256SUMS / .sig   404, all of them
ETag, Last-Modified, Accept-Ranges: bytes    all present
```

**Upstream keeps one artifact and no archive.** So pinning is something the
local store provides and the vendor does not: once a version is in the store
it stays, and without a local copy there is no way back to an image that was
known to work on this board. `list` prints what is stored alongside what
upstream currently offers and whether they differ by entity tag.

**There is no upstream integrity source at all.** A first download is trusted
because it arrived over a secured transport from the expected host and nothing
more. The hash the store records is computed from what was received, so it
detects later corruption of the stored copy and detects upstream changing the
artifact underneath us; it cannot detect a substitution that happened before
the first fetch. That is stated in the tool's own header too, because a
corrupted image flashed to this board is an unbootable board recovered only by
physical access.

Range requests are offered, so the roughly 750 MB transfer resumes rather than
restarting. A short file is **refused rather than recorded**, because
recording one would leave a truncated archive looking like a stored image that
a later reflash could use.

### The image is downloaded, and the store now has something to fall back to

```
local store
  2026-06-03-e41db4ca   749.8 MB   version 1007
  sha256 d11b6230e86c0539c5160199b9721476f1591e70f2c88b37fb888c8c3729e6f0

upstream, right now
  ALREADY STORED as 2026-06-03-e41db4ca
```

Verified after the fact against the hash recorded at download: size and digest
both match. **Before this, a reflash would have had to take whatever upstream
happened to be serving that day**; there is now a specific image that can be
asked for by name.

The archive's layout, which is where the version comes from:

```
1007/
1007/u-boot-portenta-x8.itb
1007/lmp-factory-image-portenta-x8.wic.gz
1007/mfgtool-files-portenta-x8.tar.gz
1007/sit-portenta-x8.bin
1007/imx-boot-portenta-x8
```

**A defect worth recording, because it shipped and then ran.** The first
version of the version-reading code searched the file names for digits and
recorded the version as **`8`** — taken from `portenta-x8.wic`, the board's
own name. The function's own comment had warned that guessing a version would
put a wrong number on a stored image, and the code guessed anyway. A wrong
version label is believed, because the store is what a later reflash picks
from and nobody re-reads a 750 MB archive to check a label.

Cured by reading the archive's top-level directory and requiring it to be all
digits, with a null version and a stated reason when the layout is anything
else. A `reindex` verb corrects a stored manifest without a second transfer,
and the selftest now carries the measured layout as a case — proved to fail
against the old rule rather than assumed to.

### The pinned image would erase the coprocessor, and that changes what recovery means

Found 2026-11-28 by reading the vendor's boot-time flashing script; the
capture is in `docs/MEASURED.md`.

The stored image is the vendor's factory image, so it does not carry the
reflash hold that our own build carries. A recovery using it runs
`stm32h7-program.service` on the first boot, at `sysinit.target`, before
anything of ours exists to stop it — and on this board that service always
takes its update branch, because the version it compares against is read over
a link this kernel cannot speak and comes back empty.

The coprocessor's flash is not touched by writing the eMMC. It would survive
the reflash and then be overwritten by the first boot after it.

**So a reflash is not only a Linux-side event, and the bundle is not the whole
of what has to be put back.** Three things follow, and none of them is code:

- the coprocessor image has to be re-flashed after any recovery, as a step in
  the procedure rather than as something noticed afterward
- the hold has to be reinstated before the second boot, or every boot keeps
  reflashing
- the vendor's version convention — a string at offset `0x40000` — is the
  alternative to fighting that service: an image of ours carrying one there
  would be installed **by** it

**CONFIRMED against the archive, 2026-11-28.** This was written as a
prediction read off the vendor's boot script. The stored image was then
decompressed and searched, and the capture is in `docs/MEASURED.md`: neither
the hold's own message nor its filename is anywhere in the 2.38 GB image,
while the vendor's flashing unit, its script and its coprocessor binary are
all present. Three controls had to match for the scan to count, and all three
did.

So this is an observation now. A recovery with the stored image reflashes the
coprocessor on its first boot, and the coprocessor image has to be written
again afterwards as a step in the procedure.

### `apply` refuses, and that is the finished behavior for now

The flashing step is deliberately not implemented past its checks. **Universal
serial bus has never once enumerated this board on this bench**, across every
cable, connector and role combination tried — recorded in `MEASURED.md` — so
the transport a reflash depends on has not been seen to work here. Code
driving it would be an untested recovery path, and a recovery path that has
never run is not one.

What is ready is the half that has to exist first: a verified, pinned local
copy of the image. The tool prints the remaining manual steps and exits
non-zero rather than returning success.

### The state bundle, and what it refuses to do

`tools/x8state.py` manages seven files and one **absence**. The absence is the
part a file-copying tool would lose: the coprocessor reflash hold is in force
precisely because nothing in `/etc` shadows the image's own drop-in, so
restore removes any shadow rather than only writing files. A fresh image
carrying a stray shadow would reflash the coprocessor every boot and overwrite
our image within one restart.

Every managed item carries the consequence of losing it, and the tool's own
selftest **fails** if an item's stated reason is too short to act on. That
check caught two of the seven when it was written.

Two refusals, both proved by planting the violation:

- **No key is ever captured.** The wireless profile's key line is stripped at
  capture and replaced by a marker; restore reads the key from the environment
  and refuses without it, because writing the profile keyless would leave a
  connection that cannot associate and the board's only fallback path silently
  gone. Verified by searching the finished bundle for the actual key value
  rather than for the pattern that should have removed it.
- **A bundle may not be written inside this repository.** It carries the
  wireless network's name and the board's identifiers, and this repository is
  swept for that class of value before anything is published. The check runs
  before the directory is created.

`plan` contacts nothing and prints exactly what `restore` would write, which
is the verb to trust while the gap below stands.

**The gap, stated rather than discovered later:** restore has been exercised
against *this* board, where most items already matched. That tests the
transport and the file writing. It does not test the case it exists for — a
fresh image — and it cannot until there is one.

### The bundle now lives where a reboot does not clear it

The first bundle was captured into a session scratch directory. That directory
is cleared by a reboot or by routine cleanup, and the reflash the bundle exists
to survive is an event that tends to involve a reboot.

It is now captured into a dated directory under `board-state\portenta-x8\`,
outside every repository on this bench. Outside because the in-repository
refusal above applies to any location; dated because a capture taken after the
next configuration change belongs beside this one rather than on top of it.

It was captured fresh from the board rather than copied out of the scratch
directory, so the durable copy came off the board through the path a later one
will use. Read back from disk afterward:

```
bundle captured 2026-11-27T19:08:41
  from: portenta-x8

  ok     arp          613 bytes  8b0f80617e0f4f4a
  ok     mdns         544 bytes  147daa9307dc1f77
  ok     wifi         359 bytes  d0243477b442f9af
  ok     avahi       1481 bytes  a43f4c9e310556e8
  ok     unit        2501 bytes  6a86cb0e8da30058
  ok     statusd    48509 bytes  52580eb2934f4ace
         restore writes the repository's tools/statusd.py, which is identical to the captured copy
  ok     whoami     11678 bytes  9f6cb329eb069b50
         restore writes the repository's shared/whoami.py, which is identical to the captured copy

# 7 file(s) matched, 0 problem(s)
# RESULT pass
```

**`verify` is new, and it is what the word durable is doing here.** A bundle is
written once and read during a recovery, so a file that lost bytes in a copy or
a manifest that stopped matching its files would be found at the moment the
board is already unconfigured. The verb re-reads every file in the bundle and
checks it against the byte count and the secure hash algorithm (SHA-256) digest
recorded at capture. It contacts nothing, and it is a statement about the copy
rather than about the board — the board can be reconfigured after a capture and
the bundle will still verify.

Four failures, each planted in the selftest and watched to fire by name:

- a file whose contents no longer match the digest recorded for it
- a truncated file whose manifest length was edited to agree with it, which the
  length check accepts and the digest catches
- a key written back into the bundle by hand. Every stored file is checked
  against every managed item's key pattern rather than only its own, because a
  key in the bundle travels to every place the bundle is copied to
- a file under `files/` that no manifest entry claims. Restore never writes it,
  so it is content in a recovery artifact that nobody will account for

It also reports whether the two items restore takes from the repository still
match what the board is running. Both are byte-identical today, so the code on
the board has not drifted from the tree.

**One copy on one disk is what this is.** `verify` answers whether that copy is
still intact and does nothing about the disk being lost. An off-machine copy is
a separate decision; the bundle is deliberately safe to copy, because the key
is not in it.

### The i.MX side, as a two-bank update

Built 2026-11-28, after reading the boot chain end to end; the captures are
in `docs/MEASURED.md`. This is Option B's property — an update that can be
undone — reached without rebuilding the image as an ostree deployment, and it
reuses the loader this board already runs.

`tools/x8bank.py` and `tools/uEnv.x8bank.txt`. The four mechanisms named
earlier in this document, and where each one now lives:

| mechanism | how it is provided |
|---|---|
| a second slot | partition 3, a second root filesystem of the same size as the first |
| a check that can refuse | the bank is read back and hashed after it is written, and `activate` refuses a bank with no kernel of its own |
| a confirmation step | `confirm` requires the running root to **be** the bank on trial before it marks anything good |
| an automatic revert | the boot script counts boots and returns to the known-good bank past `bootlimit`, with no tool and no operator — **installed and observed firing, 2026-11-28: four boots counted 1, 2, 3 and then reverted** |

**The loader needs no rebuild.** Its boot command sources `/boot.scr` from the
FAT partition, that script imports `/uEnv.txt` as environment, and the
environment itself is a 16 KB file on the same partition that `fw_printenv -c`
and `fw_setenv -c` can read and write. So the whole scheme is two text files
and a tool.

**With no state stored, the board boots the way it boots today.** Bank 2,
kernel from the FAT partition. That is the deliberate shape of the defaults,
because a lost or checksum-failed environment has to degrade to a bootable
board: recovering an unbootable one here needs the universal serial bus path
that has never enumerated this unit.

Four properties worth stating because each one was a decision:

- **The kernel and the base device tree both come from the bank being
  booted.** A kernel's modules are built against that kernel, so pairing one
  bank's root filesystem with another bank's kernel produces a board that
  comes up with peripherals silently absent. The boot script refuses a bank
  selection that has no kernel path and falls back to bank 2.
- **Overlays come from the bank being booted, and the vendor's loop is used
  unchanged to do it.** This bullet has been wrong twice in one day and the
  second version is retracted along with the premise it rested on: it said
  overlays are not carried per bank "because this board applies none", on the
  reading that the loader truncated the overlay loop at its first line. There
  was no truncation — that was an artifact of a sorted capture, retracted in
  `docs/MEASURED.md`. The loop is intact and runs.

  So nothing in it is edited. It already reads `${ovldev}:${ovlpart}`, and
  `bootcmd_bankguard` sets those two from `rootdev` and `rootpart` after any
  fallback it decides. Overlays are compiled against a base device tree, so
  taking them from one bank while the device tree comes from another gives a
  board that starts with peripherals missing and nothing reporting it.
- **The boot partition is mounted only while in use, and read-only unless a
  write is being made.** A boot partition left writable is one power cut away
  from a loader that cannot read it, and that is the one failure this board
  has no local recovery from.
- **`write` and `activate` are separate verbs**, so a written bank can be
  inspected before anything boots differently.
- **`write` refuses to touch the running bank**, which it identifies from
  `/proc/cmdline` rather than from an argument.

The update unit is a **whole filesystem image written with `dd`**, not an
archive unpacked into place, because `mkfs.ext4` is absent from the board and
the board therefore cannot create a filesystem. Compression is gzip, because
`xz` is absent too.

**The installed boot configuration is generated, not copied.**
`tools/uEnv.x8bank.txt` is the reviewed source and carries comments;
`python tools/x8bank.py uenv` emits what is actually installed, with every
comment and blank line removed. 23 variables, 2130 bytes out of a 9500-byte
source.

The reason is a dependency removed rather than researched: `/boot.scr` runs
`env import -t` on that file, and **whether that command skips a line
beginning with `#` is not established on this board** — the stock `uEnv.txt`
contains no comment and no blank line, so nothing here demonstrates either
way. Guessing wrong gives a loader that imports a malformed environment at
every boot, on a board whose recovery needs the universal serial bus path
that has never enumerated it. The selftest proves the stripper keeps every
assignment and removes a planted comment.

**And the generator now refuses the construct it used to preserve.** The
loader keeps one physical line per variable: a value continued with a
trailing backslash is stored as its first line alone, and the rest is
discarded without a message. That is measured, variable by variable, in
`docs/MEASURED.md`. It was found while preparing to install this file, and
the version about to be installed would have produced `root=/dev/mmcblkp2`
and a board waiting on `rootwait` forever, with its own fallback removed by
the same cut. The source is now one line per variable, nesting is expressed
with `run`, `else` is not used because no `else` on this board has ever
executed, and four selftest checks refuse each of those forms by line number.

**The boot counter only counts while a bank is on trial.** With nothing
pending there is no selection to revert and no fallback to revert to, so
counting every ordinary boot would write the environment to the boot
partition at every start and announce a fallback every fourth one. It would
also destroy the signal the count carries: a count of 3 could mean three
failed trial boots or three ordinary ones, with nothing to tell them apart.

### The counter can be proved without a console, and that is the next step

The boot counting is the mechanism every later step relies on, and it uses
two commands — `setexpr` and `saveenv` — that are present in the loader
binary but have never been seen to execute here. A mechanism relied on for
recovery and never seen to fire has not been tested.

It can be exercised without risking a boot, because the trial flag and the
bank selection are separate variables. Setting `bank_pending` while leaving
`rootpart` and `rootdev` at their current values makes every boot an ordinary
boot of the running system *and* takes the counting path. The count is then
read back from Linux with `fw_printenv`, which is how the result becomes
evidence rather than an assumption:

| boot | expected `bootcount` | what it proves if seen |
|---|---|---|
| 1 | 1 | `setexpr` and `saveenv` both ran in the boot script |
| 2 | 2 | the stored count is read back and incremented, not reset |
| 3 | 3 | `test … -gt` does not fire early |
| 4 | 1, `bank_pending` cleared | the fallback fires, and `bc_revert` ran |

Only after that is the root filesystem pointed anywhere new, because only
then is the thing that brings it back something that has been observed
working rather than something that has been written down.

**The rehearsal was run, and the revert fires.** 2026-11-28, after the chain
was moved into the stored environment where it actually runs. Four boots with
`bank_pending` set and the bank selection left at its defaults, so every boot
was an ordinary boot of the running system and still took the counting path:

```
  armed      bootcount=-  bank_pending=1
boot 1       bootcount=1  bank_pending=1   root=/dev/mmcblk2p2
boot 2       bootcount=2  bank_pending=1   root=/dev/mmcblk2p2
boot 3       bootcount=3  bank_pending=1   root=/dev/mmcblk2p2
boot 4       bootcount=1  bank_pending=-   root=/dev/mmcblk2p2
```

`setexpr` increments and persists, `test -gt` does not fire early, and past
`bootlimit` the loader clears the trial and puts the selection back to the
known-good bank with nothing of ours running. The full captures and the two
false starts that preceded them are in `docs/MEASURED.md`.

**The first attempt measured nothing, for a reason worth keeping.** It armed
the counter while the chain still lived only in `/uEnv.txt`, and nothing in
the chain that actually ran read `bank_pending` — the variables that read it
were in a file the loader never opens. A mechanism can be installed, correct,
and verified byte for byte on the medium, and still not be in the path.

**`bc_count` calls `saveenv` itself**, rather than leaning on the stock
`bootcmd_saveenv`. That one is conditional on `envsave`, which the vendor's
carrier detection sets to 0 whenever the carrier has not changed — so a
counter built on it would stop counting on every board in normal service,
which is the fleet this exists to protect.

The install procedure had the matching defect and it is fixed: `carve` used
to print `cp tools/uEnv.x8bank.txt /mnt/uEnv.txt`, which would have installed
the commented source. It now generates the file and keeps the stock one
beside it as `uEnv.txt.stock`.

### The carve is a retrofit, and a second board should never need one

Settled 2026-11-27. **No procedure here may depend on an SD card.** The
module carries its eMMC soldered on; the card slot belongs to the carrier, so
a different carrier, a second board, or this board in a cabinet may have no
card at all. A procedure written around one cannot be followed at the moment
it is wanted.

So the dependency is confined, and it is worth naming exactly where it is:

- **The two-bank design does not use a card.** Once the layout exists, every
  bank write, trial boot, confirmation and revert happens from the running
  system. The card appears nowhere in that cycle.
- **A future board gets the layout from its own image.** The four partitions
  belong in the wic specification at build time, so a freshly flashed board
  comes up already banked and no carve ever runs. That is the right home for
  the numbers in `x8bank.py layout`, and moving them there is the work that
  removes this dependency for good.
- **The carve exists to retrofit THIS unit**, which already carries
  configuration, a wireless profile and a coprocessor image worth keeping,
  and which cannot be reflashed here anyway because the universal serial bus
  has never enumerated it.

Two SD-free retrofit routes exist and are recorded rather than built, so that
the card being present today does not quietly become the only known way:

- an initramfs that resizes the filesystem before the root is mounted. The
  image ships no initrd and the boot command passes `-` in its place, but one
  can be assembled on a host from the board's own busybox and e2fsprogs
  binaries.
- pivoting into a tmpfs copy of a minimal system, unmounting the root, and
  resizing from there. It needs no bootloader change at all, and it ends the
  session that starts it, so it has to run detached and report afterwards.

Neither is needed while a card is in the slot. Both are the answer if one
is not.

**The layout is installed, and the whole cycle has been exercised.** Done
2026-11-28; the captures are in `docs/MEASURED.md`. A mounted ext4 filesystem
cannot be shrunk, and the one that had to shrink was the one any command would
have been running from, so the board was booted from a clone of its own root
on a card and the eMMC was operated on from there:

| | |
|---|---|
| partitions | p2 and p3 at 8388608 sectors each, p4 at 13602816 |
| the shrink | verified to fit **before** the table was written, which is the one state nothing recovers automatically |
| the table | 66 bytes written with `dd` and read back byte for byte, partition 1's entry copied rather than regenerated |
| bank 3 | filled by `clone-bank` from the running bank, `e2fsck` clean, kernel path resolving |
| the switch | `activate` then a reboot: root on p3, kernel and device tree read out of the bank by `ext4load` |
| the revert | observed firing, 1 → 2 → 3 → return |

`write`, `activate`, `confirm` and `revert` were each proved to refuse by name
against the single-bank board before the layout existed. That is worth keeping
in mind now that they succeed: the refusals were tested on a board that could
not satisfy them, which is the only time such a test is free.

**And this is where the coprocessor rejoins the story.** A bank write does not
touch the STM32's flash, so a two-bank Linux update leaves the coprocessor
image alone — which is the opposite of the factory-image recovery described
above, where the first boot reflashes it. Keeping the coprocessor's firmware
across an update is a reason to prefer a bank write over a reflash even once
the reflash path works.

### The coprocessor loader, as built

Built 2026-11-28. `tools/imgsign.py`, `tools/ecdsa_p256.py`,
`tools/m7load.py`, and a board-side relay transport completed in
`tools/x8link.py`.

**What it replaces.** The vendor flashes this core from `program-h7.sh` at
every boot, comparing a version read over the link against one read out of
the image on disk. On this board that comparison cannot succeed, so the
script always takes its update branch; it is held off by local policy. This
is what takes its place: the same OpenOCD invocation with a decision in front
of it and a proof behind it.

**The steps are separate verbs.** `stage` decides, `flash` writes, `gate`
asks the firmware to speak for itself, `confirm` is the only thing that marks
an image good. `flash` and `revert` additionally require `--yes-flash`,
because that is where erase cycles start being spent.

The trailer, unchanged from the format this document already specified:

```
[ image bytes ][ signature, DER ][ uint16 siglen, little endian ][ magic ]
```

The magic is last so a reader seeks from the end; the hash covers
`image || magic` so the per-core magic is inside the signed bytes. Both
halves of that were exercised rather than argued:

```
ok   a correctly signed image for this core        accepted
ok   an unsigned image                             refused
ok   an image signed for the other core            refused
ok   an image signed by a different key            refused
ok   a truncated image                             refused
ok   an image with one byte changed                refused

# 6 case(s), 0 failure(s); 5 of them exist to show a refusal
```

`python tools/m7load.py rehearse` runs that and needs no hardware, so there
is no excuse for not having run it. Retargeting an image by editing its magic
is covered by its own case in `imgsign.py selftest`: the edit changes the
signed bytes, so the signature stops verifying instead of the image changing
target.

**Verification is standard library only, and that was forced.** The board has
no `cryptography`, no package manager and no compiler — measured. A signature
check that imports a library runs on the host and nowhere else, and a check
that runs only on the host is one an operator bypasses by copying a file to
the board by hand. So `tools/ecdsa_p256.py` verifies P-256 with nothing but
`hashlib` and integer arithmetic. It does **not** sign: a private key and a
per-signature random value are involved, and getting the random value wrong
leaks the key, so signing stays with a reviewed library on a host that has
one. Every positive case in the selftest is therefore also a
cross-implementation agreement test between OpenSSL and this file.

**And until 2026-12-11 it ran on the host only**, which is the case the
paragraph above warns about. `stage` verified against whatever `--pub` it
was given, and `flash` trusted a hash in a record on the board. Now
`prepare` pins one public key on the board, at `/etc/x8m7/update_pubkey.h`,
with this checker beside it. `stage` refuses a key that is not the pinned
one, and `flash` runs the checker on the board over the signed file and
refuses unless it verifies and its image hash equals the image about to be
written. A different key is pinned only with `prepare --repin`. What this
does not stop is root on the board, which can replace the key or run OpenOCD
itself; nothing on the Linux side can. A board prepared before that date
has no pinned key, and `flash` refuses it until `prepare` is run again.

**Which checks decide what.** The signature decides whether an image may run.
The length and read-back checks are transfer-integrity guards — they catch a
copy that stopped early or a write that did not take — and they are named
that way in the code so that a passing read-back is never read later as an
authenticity result. The read-back is an independent dump and hash rather
than OpenOCD's own `verify`, which is the writer checking itself.

**The pending record is written before the flash, not after.** A power cut
between the write and the record would otherwise leave an unconfirmed image
with nothing marking it unconfirmed, and the boot-time revert would have
nothing to act on.

**The revert target is chosen before the flash**, while the previous image is
still known. On a first flash there is no image of ours to go back to, so the
target is the vendor binary that ships in the root filesystem at
`/usr/arduino/extra/STM32H747AII6_CM7.bin` — always present, and a valid
image for this core.

#### Three gaps, each stated rather than discovered later

- **The revert needs Linux to boot.** There is no bootloader on the
  coprocessor to choose between two images, so an unconfirmed flash is undone
  by `x8m7confirm.service` on the next Linux boot. If Linux boots, the revert
  is automatic. If Linux does not boot, the coprocessor stays on the
  unconfirmed image — recoverable, because serial wire debug answers whether
  or not that core is running anything, but recoverable by hand. Closing it
  properly means a second slot and a selector on the coprocessor itself.
  **The flash geometry allows one:** bank 1 is 1 MB and our Zephyr image is
  28,384 bytes, so a second slot costs under 3% of the bank. Not built, and
  it is the next decision rather than an oversight.
- **No rollback protection.** The trailer carries no version field, and
  adding one would make the format differ from the one this document
  specifies. So nothing refuses an older but correctly signed image. What the
  loader does instead is narrower and is stated as such: it records the digest
  of any image that failed its gate and refuses to flash that exact image
  again.
- **The gate cannot pass today, and that is the loader being right.** The
  health gate asks `whoami` over the link and the link does not answer while
  the vendor firmware is resident — the transfer-size mismatch recorded in
  `docs/MEASURED.md`. Exercised against the board:

  ```
  gate pass: False
  note: the coprocessor did not answer whoami: the relay did not return
        within 60s: TimeoutError.
  ```

  So every flash would stay pending and the next boot would revert it. The
  loader refuses to mark an image good on the strength of the flashing tool's
  exit status, which is a claim about the writer rather than about the
  firmware. The gap is in the firmware, not in the loader, and it closes when
  our own image is resident.

#### The link transport, which had been declared and never written

`tools/x8link.py` has carried a `--host` option since it was written, and
`main` refused every use of it with a hard-coded message. A declared option
that cannot be used sends its reader looking for a configuration mistake they
will not find, and the health gate needs that transport: a gate that can
never open the link refuses every image regardless of the image, which reads
as a careful loader and is a broken one.

It now drives `tools/board/x8relay_board.py`, which already existed for exactly
this reason — the byte pipe is root-owned and blocks on read, so the host
cannot hold it open across a write and a read. The pre-refusal is gone,
because a tool that refuses by hard-coded verdict can never report that the
far end started answering. A silent link is now reported as a silent link,
with the measured cause named.

### The partition is carved; it has no filesystem, and nothing on the board can give it one

**Closed 2026-12-07.** An ext4 image labeled `data` was made off the board,
written to p4, verified by hash and grown with `resize2fs` to 6.1 GB. Both
banks mount it at `/data` by label, and it holds the loader's state. See
`docs/MEASURED.md`, "The data partition, and /data in both banks". What
follows is the record from before that.

Updated 2026-11-28. Partition 4 exists — 13602816 sectors at 16973824 — and
is empty. The carve was done by booting a clone of the root from a card, so
the "it cannot be done now" that stood here is resolved.

**What remains is not the partition but the filesystem on it.** `mkfs.ext4`,
`mke2fs` and `tune2fs` are absent from the installed image, and the carve
procedure's assumption that the card would supply them does not hold either:
the card carries a clone of the installed system, made because the factory
image turned out to be an ostree deployment this loader configuration cannot
boot. So whatever is missing from the installed system is missing from the
card too, and measured:

```
  mkfs.ext4    ABSENT
  mke2fs       ABSENT
  tune2fs      ABSENT
  dumpe2fs     ABSENT
```

Three ways to close it, and the first folds into work already wanted:

- **add e2fsprogs' creation tools to the image.** A rebuilt image is already
  needed for the bridge driver pin, and it can now be delivered into a bank
  and reverted if it fails, so this costs a line in a recipe rather than a
  separate exercise.
- write a filesystem image onto p4 from the host, the way a bank is filled.
  It needs no tool on the board at all.
- create it on another machine that has the card in a reader.

The rest of the requirement stands, and is unchanged by the carve:

- move the seven managed files onto it, with the ones under `/etc` becoming
  symbolic links or an after-boot step that copies them into place
- keep the bundle tooling regardless, because a partition preserves state
  across a reflash of *this* board and does nothing to reproduce it on a
  second one

### Interim, and it costs nothing

Until either option is in place, there is no update mechanism at all and the
board's configuration exists only on the board. **Two things are worth having
immediately:**

- the reflash artifacts and the matching `uuu` procedure confirmed to work on
  this unit, so the recovery floor is known rather than assumed — the same
  reasoning that made reading back and reflashing the coprocessor image worth
  doing before anything depended on it
- board state captured as a script that reproduces it from a fresh image, which
  is the thing that makes any reflash, planned or not, cost an hour instead of
  a day

---

## Not decided here

- Whether the demonstration tenant's data path tolerates an application
  restart, which decides whether a container update needs a quiescent window.
- Whether the Linux root should stay a single read-write filesystem at all
  once Option B is on the table.
- Whether coprocessor images are served from the same source as the
  application, or kept separate so a Linux update cannot carry a coprocessor
  image with it.
