# The bridge driver patch series

Thirty patches to the vendor's `x8h7` kernel modules — the inter-chip link
between the application processor and the coprocessor — plus the recipe that
builds them.

**License: GPL-2.0 for the patches, not this tree's MIT.** Every patch here is
a diff against the vendor's GPL version 2 modules, so the patches are governed
by that license. Only `x8h7_drv.c` carries `GPL-2.0-or-later`; the other files
the patches touch name no version beyond 2. The recipe is the vendor layer's
metadata and is MIT. `LICENSE` in this directory sets out both. The
boundary is the same one `docs/LICENSING.md` draws: a patch to a
copyleft work travels under that work's license, and nothing else in this
repository is affected by it.

## Why these files are here at all

They were not, until 2026-11-29. The patches and the modified recipe lived in
the vendor layer's working tree on one machine — not in this repository, not in
any commit, not in a backup. The layer is a `repo`-managed checkout, so a sync
would have discarded the lot.

Every other change this project makes to that layer already had a script here
that reproduces it. This series was the one that did not, and so the one that
could be lost.

```
python kernel/install_x8h7_patches.py            install, then verify
python kernel/install_x8h7_patches.py --check    verify only
X8H7_LAYER=<path> python kernel/install_x8h7_patches.py
```

`--check` prints one line per patch **including the ones that are fine**,
because those lines are what show the file was compared at all.

## The order is load-bearing

Each patch was generated against the tree with its predecessors applied, so
the numeric order is the order they apply in, and `SRC_URI` must name them in
that order. The installer refuses a series with a gap in the numbering: a
missing number means a patch was dropped without regenerating the ones after
it, and those will not apply.

## What each one does, and what it was measured to fix

| # | What it changes | The fault it was measured against |
|---|---|---|
| 0001 | validates the received frame header | a frame whose checksum disagrees with its length was parsed anyway |
| 0002 | matches a reply to the request that asked for it | one attribute returned another's answer; replies arrive about 350 ms late and the wait was 100 ms |
| 0003 | lets the coprocessor wake the application processor | the wake source was never declared, so an interrupt could not end a sleep |
| 0004 | stops the clock and the input expander reporting stale or missing data as a reading | a clock read returned whatever the caller's structure already held; a weekday of 0 was sent to a chip that defines 1 to 7 |
| 0005 | makes the per-transfer dump a runtime switch, off by default | the dump wrote both 256-byte buffers to a serial console on every exchange, pacing the link at 3 round trips a second against 1045 |
| 0006 | stops the analog and pulse peripherals reporting a failure as a reading | a timed-out analog read reached userspace as a successful reading of −110, because the caller tested `== -1` and the value was `-ETIMEDOUT` |
| 0028 | sizes each serial transmit record to the exchange in force, and compiles the serial module's trace prints out | a serial loopback carried 87 bytes/s at any baud, because several prints per packet went to the 115200 baud console; and at a 256-byte exchange a write over 239 bytes was refused with `-ENOMEM` after leaving the transmit buffer, so it was lost |
| 0029 | keeps a transmit window from the coprocessor's serial status | a single 20,000-byte write at 115200 kept 4,226 bytes in place, because the coprocessor's 4096-byte ring overflowed |
| 0030 | enables the clock alarm | `RTC_ALM_SET` returned `EINVAL`: the alarm operations were compiled but left out of the operations table under `#if 0` |

Rows for 0007 to 0027 are not written here yet. Each patch's own message
says what it changes and why.

`docs/MEASURED.md` carries the measurement behind each row, with the command
that produced it.

## The revision is deliberate and should not be moved

`SRCREV` pins `c0b3550`, which performs one fixed 256-byte transfer. The
protocol document describes a two-phase header-then-payload exchange and a
later revision implements that, so the pin looks wrong and was changed once,
on 2026-11-29, and changed back the same day. The coprocessor's own transfer
register reads `TSIZE = 256`, which is what `c0b3550` matches; the two-phase
revision sent 4 bytes against a 256-byte transfer and nothing crossed. The
recipe carries the full reasoning as a comment above the line.

## What is not here

- **The build configuration.** `local.conf` holds `ACCEPT_FSL_EULA`, the
  `-DDEBUG` flag that compiles the dump in, and `rm_work`. It also holds
  build-host thread counts, which do not belong in this repository, so the
  file is not tracked and the flag is documented in `kernel/README.md`
  instead.
- **The other three edits to that layer**, which have their own scripts in
  `kernel/`: the machine configuration, the bootloader environment template,
  and the coprocessor firmware recipe's toolchain path.
