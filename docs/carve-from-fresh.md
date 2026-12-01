# Installing the two-bank layout on a factory-fresh board

**This is a second procedure, not a replacement.** `python tools/x8bank.py
carve` prints the original, which was written from the install performed on
2026-11-28 and is correct for the board it was performed on - a board that
already had the two-bank chain in its loader environment. This one starts
from a board that has just been written from an image, where that chain does
not exist yet, and the step order is different because of it.

Written 2026-12-01, from an attempt that got as far as the card boot and
stopped there. **The parts marked as measured were measured; the rest is
planned and has not been performed in this order.** Setbacks are expected
and the point of writing it down is to not pay for the same ones twice.

## What is different from the original procedure

| | original | from fresh |
|---|---|---|
| the chain | already installed; step 10 re-installs it | **absent, and installed first** |
| moving the root to the card | `fw_setenv rootdev 1` | the same, but only after the chain exists |
| a failed card boot | returns by itself on the trial counter | **no way back until the chain is installed** |
| the root filesystem | 2.28 GB as the factory image ships it | **grown to fill the device on first boot** |

**Why the chain comes first, measured 2026-12-01.** A freshly written board
boots the factory chain, in which the device to boot from comes from
`devnum`. That variable is set by the loader *while it runs*, from the device
it booted out of, so writing it into the stored environment changes nothing:
the board was observed to reboot, with a fresh uptime, and come back on the
internal device anyway. The two-bank chain reads `rootdev` instead, which is
a variable of its own that nothing overwrites. So the card cannot be booted
until that chain is installed.

**And the trial counter is part of the chain.** With the factory chain there
is no automatic return from a card that will not boot; the way back is to
write the whole image again. Installing the chain first turns that into a
power cycle.

## Before anything: the cable

The chip vendor recommends the rectangular connector for the flashing
utility and warns that the write may not complete otherwise. That same cable
**may not power the board adequately for any operation**, including a bare
board running a stock image. Measured 2026-11-30: two separate modules, one
taken out of the box, restarted every fifteen seconds on one cable and ran
for minutes on another, with nothing else changed.

So: write the image with the cable the vendor asks for, then **change the
cable before booting**, and treat an unexplained restart as a cable question
before instrumenting anything. A whole session was spent reading registers
through a debug probe to explain what one cable swap settled.

## Step 0 - write the image, and know what you wrote

Boot-mode switches all on, power cycled, then the flashing utility's
whole-image script. Every stage reports success or the write did not happen.

**Check what the image actually is.** An image built here is not the factory
image: one reports a real-time kernel with the interrupt pipeline enabled, a
base image with no ostree, and a local image version, while the vendor's
untouched module reports a different name, a different version and a stock
kernel. Both are reasonable to install; calling the wrong one "factory" led
to an evening of wrong conclusions.

## Step 1 - first boot, and what it changes underneath you

**The first boot rewrites the partition table and grows the root filesystem
to fill the device.** Measured: an image whose table gave the root about one
gigabyte came up with a root partition of fifteen. So the layout you flashed
is not the layout you have, and the shrink in step 7 is against the grown
size, not the image's.

A consequence worth considering: writing the two-bank table *before* the
first boot would be undone by that growth, so it cannot be used to avoid the
offline shrink.

## Step 2 - reach the board, and know which board it is

Two routes, and a board can boot perfectly while offering only one of them:

- **Secure shell over the network**, which on this board family is the more
  dependable of the two. `tools/probe.py --host <address>` captures the whole
  state over it.
- **The debug bridge over the serial bus.** `tools/probe.py` uses this by
  default. A board that presents no device on that bus **has not necessarily
  failed to boot** - `probe.py` says so in its own header, measured across
  every cable, connector and role, and that was read as a stuck userspace
  during the 2026-11-30 session while the board was up with a shell.

Identify the board by its serial over the bridge, against the identifiers in
`captures/`. A module with no entry there has no history in this project, so
nothing recorded here describes it.

## Step 3 - the three things to take off the board first

1. **The loader environment, as a file.** Mount the boot partition read
   only, copy the environment file off whole, and keep it on the host. It is
   16 KB.

   **Not as a list of variables.** Measured 2026-12-01: setting three of
   them back by hand through a shell quoted one value so that it swallowed
   the rest of the command line, leaving the environment holding shell text
   where a load command belongs. A reboot in that window would not have
   booted. Writing the saved file back in one piece repaired it exactly.

2. **The whole boot partition, imaged onto the card.** About 87 MB, and it
   lands somewhere a carve of the internal device cannot reach. Every other
   file on that partition is reproducible from the image you flashed; the
   environment file is not, which is why it is also taken separately.

3. **The configuration bundle** - `tools/x8state.py capture`. On a freshly
   written board most of it reports absent, which is the correct answer and
   worth having recorded as the starting point.

## Step 4 - install the chain, with the tool and not by hand

```
  python tools/x8bank.py install-env --host <address>
```

**Use the tool.** It writes `bootcmd` last, so a write that fails part way
leaves every other variable inert - nothing names them yet. And this board's
environment writer takes one argument per *word* of a value, which the tool
accounts for and a shell command does not.

Then confirm `rootdev` and the trial variables are present by reading them
back **from the board**, not from the command's own output.

## Step 5 - the table, built from the device's own first sector

```
  # take the device's first 512 bytes to the host, then
  python tools/x8bank.py mbr --sector0 s0.bin --out table66.bin
```

It prints the table now on the device and the table it would install, and
the second one should read as the first partition unchanged, two banks of
4295.0 MB, and the remainder as a data partition. Partition 1 is copied
rather than regenerated, so the loader's own load path is untouched.

Keep `s0.bin` as well as `table66.bin`: the table is 66 bytes and the sector
is what lets it be rebuilt or reverted.

## Step 6 - move the root to the card

With the chain installed, set the card as the device and arm the trial so a
failure returns on its own. The card needs, and this was verified
2026-12-01 on the card already in the slot:

- a full root filesystem, **not** an ostree deployment - the loader
  configuration here cannot boot one
- the same image version as the running root, so its modules match its
  kernel
- its own kernel and device tree on its first partition
- its own overlay directory
- `dd`, `resize2fs`, `e2fsck`, `od` and `blockdev`

**Unmount everything before rebooting.** A read-only mount left over from
looking at the card made a later read-write mount fail with a complaint that
reads as a write-protected card; the card was not write protected, and
`blockdev --getro` reporting zero is what says so.

## Step 7 - from the card, and only from the card

Confirm you are on the card before touching the internal device: the root
device, and a fresh uptime. A reboot requested in a way that dies with the
session does not happen at all - an uptime that keeps climbing is the tell,
and it was observed once.

Then the original procedure's steps, which are unchanged and are the
dangerous part:

```
  # inventory, then identify the target by all three
  blockdev --getsize64 <dev>     # must be 15655239680
  dd if=<dev> bs=1 skip=440 count=4 | od -An -tx1   # the live signature
  # and partition 1 must start at sector 16384

  e2fsck -f <dev>p2
  resize2fs <dev>p2 4000M
  e2fsck -n -f <dev>p2           # blocks x 4096 must be under 4294967296

  dd if=table66.bin of=<dev> bs=1 seek=446 count=66 conv=notrunc
  dd if=<dev> bs=1 skip=446 count=66 | od -An -tx1    # read it back

  resize2fs <dev>p2
```

**Between the shrink and the table write is the state nothing recovers.**
Check the shrink before writing the table, and read the table back after.

## Step 8 - fill the second bank, reinstall the chain, and what stays open

```
  python tools/x8bank.py clone-bank --host <address>
  python tools/x8bank.py install-env --host <address>
  python tools/x8bank.py install-uenv --host <address> --ethaddr <addr>
```

The second file is for the one path that reads it: an erased or
checksum-failed environment. On a board whose environment is intact it is
never read, which is measured and is why the chain goes in the environment.

**Still open: the data partition gets no filesystem.** The creation tools are
absent from the image and from any clone of it. Close it by adding them to a
rebuilt image, by writing a filesystem image onto the partition from the
host, or by formatting the card in a reader on another machine.

**And the coprocessor.** A recovery image carries no reflash hold, so the
first boot of a fresh system reflashes that part to whatever the image
carries. Check which version that is - two images on this bench carry
different ones - and put ours back afterwards with `tools/m7load.py`.

## The habits this procedure is trying to enforce

- **Say what the measurement would show under each outcome before running
  it.** Two measurements during the 2026-11-30 session could not have
  detected what they were pointed at: a sampling burst covering three
  seconds against a fifteen-second period, and a trace with the very window
  of interest filtered out of it as noise.
- **Verify from a separate read, on the board.** A write that reports success
  has been delivered, not stored. A tool reading back its own write through
  the same path proves the path is consistent and nothing else.
- **What the bench can see outranks an inference.** When someone watching the
  board says it is restarting, that is the measurement.
