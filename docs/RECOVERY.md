# The state to return to, and what took the board out of it

**Read this before resuming work on the board.** Written 2026-11-30, after a
session spent trying to reach a board that would not boot. The sequence that
put it there was spread across a conversation, and a sequence that lives only
in a conversation survives exactly as long as the conversation.

Two separate things are recorded here: the configuration that was measured
working, so there is a target to return to, and the order of operations that
left the board unreachable, so it is not repeated.

## The configuration that was measured working

Gated on 2026-11-29, before anything below:

```
  gate: PASS
  whoami answered: appid 'portenta-x8-m7 fw 0.1.0'
  4 exchanges, 1024 bytes per round trip
  g_out_dropped 0   unknown_type 0   crc_errors 0   resyncs 0
  0 frames rejected
```

| | |
|---|---|
| coprocessor | our 256-byte firmware, **confirmed**, its hash and the gate's own sentence stored in `/var/lib/x8m7/current.json` with `confirmed: true` |
| kernel modules | the 256-byte set, nine modules, in `/lib/modules/<release>/extra/` |
| the exchange | **both ends agreed at 256 bytes.** That agreement is what makes the pair work, and either end moved alone breaks it |
| what a revert returns to | `/var/lib/x8m7/previous.bin` |

### A copy that exists only on the board is not a backup

**Moved on 2026-12-07:** the loader's state is in `/data/x8m7` now, on the
data partition both banks mount, because the copy in a bank's root
filesystem was lost when that bank was overwritten. That survives a bank
switch, a fresh image and a clone. It does not survive a full reflash of
the eMMC, which erases `/data` too, so everything below still holds.

**The confirmed 256-byte image of ours exists nowhere except the board**, at
`/var/lib/x8m7/previous.bin`. It cannot be fetched while the board is down,
which is precisely when it is wanted. What is held off the board:

| | |
|---|---|
| `backup/STM32H747AII6_CM7-lmp-4.0.3-674-88.bin` | the **vendor's** coprocessor image, which pairs with the stock 256-byte driver |
| `backup/emmc-full-lmp-4.0.3-674-88.img.gz` | a full image of the board's flash storage, taken 2026-11-24 |
| `backup/mmcblk2p1-boot-4.0.3-674-88.img.gz` | the boot partition |

So a rebuilt board can be put back to the vendor pairing, and the work of ours
that passed its gate has to be rebuilt from source rather than restored.

## What was done, in order

1. Built the 1024-byte firmware, and the nine matching kernel modules with
   driver patch 0008 applied.
2. **Flashed the firmware first.** It was written and read back equal and the
   part was reset. From that moment the board held a 1024-byte coprocessor
   against a 256-byte driver, and **no exchange could complete.**
3. Ran the module deploy, which moves stale backup directories out of the
   module search path, then unloads the dependent peripheral modules, then
   unloads the bridge driver, then installs the new set.
4. **The unload never returned.** The bridged peripheral modules talk to the
   coprocessor on their way out - an interface brought down, a port drained, a
   timer released - and each of those sends a request and waits for a reply.
   With no replies possible, a stop path waited in the kernel where it cannot
   be killed. The session's channel timed out at 600 seconds and the board
   left the network.

The reasoning behind step 2 was that flashing runs over the debug path and
needs no link, while the module install is the quick step. The first clause is
true and the conclusion does not follow: **the module install contains an
unload, and the unload needs the link.** The mismatched window is the same
length in either order; only one of the two orders puts an uninterruptible
wait inside it.

### The state the board was left in

| | |
|---|---|
| coprocessor flash | the 1024-byte image, **on trial and never gated** |
| `extra/` | still the **256-byte** modules, because the install writes after the unload |
| the module index | may still name a backup directory that was moved out from under it |
| a kernel thread | in an uninterruptible wait |

Then followed repeated power cycles, several boot-select switch positions, and
three different carriers.

## What is wrong now, separating measured from inferred

> **The conclusion drawn in this section - that the board stops at or before
> DRAM initialization - is WITHDRAWN.** It boots through to user space. The
> readings below are kept because they were taken, but the single-word reads
> of on-chip RAM do not show what they were said to show, and nothing here
> should be carried forward without reading the third-pass section at the end
> of this file first.

Measured 2026-11-30 through the debug header, with no Linux running, each read
on its own invocation and with a control address alongside:

```
  0x40000000  DRAM            0x00000000
  0x40080000  DRAM            0x00000000
  0x00900000  on-chip RAM     0x1C885CB0
  0x00910000  on-chip RAM     0x42200760
  0x00180000  on-chip RAM     0x00180060

  0x3039005C  reset status           0x00000001
  0x30390058  boot configuration     0x00002A23
  0x80410314  core power and reset   0x000002AB
  0x80410088  core status            0x02003C02
```

**On-chip RAM holds content and DRAM holds nothing.** The boot read-only memory
runs and loads the `SPL` into on-chip RAM, which is what those non-zero words
are. DRAM is where u-boot proper and the kernel are copied to, and it is never
written. So the board stops at or before DRAM initialization.

The offsets are stated because they were read the wrong way round at first:
the boot configuration word is at `0x58` and the status at `0x5C`, and
swapping them turns a boot configuration into a reset cause and invites a
confident wrong answer.

**WITHDRAWN: "bit 0 is the power-on class and no watchdog bit is set" was
used as evidence about the resets, and it is evidence about nothing.** That
register accumulates causes since power-up and nothing clears it, so after a
cold start it reads the power-on class forever regardless of what has happened
since. Clearing it deliberately and reading it again produced values that
disagreed with each other within seconds. No reset cause is established from
it, and no later reasoning should lean on it.

The core is **powered, out of reset and executing.** It cannot be halted from
this bench, but **not because of the authentication bits** - those were read
clear after a true cold start. The refusal is the pinned probe software, which
carries no entry for this core. Debug reads succeeded about one try in six
while the board was cycling, and ten of ten once the boot-select switches were
set for serial download.

### Retracted the same day it was claimed

A `USB` device appearing and vanishing on a period was used as a reset-cycle
signal, and a period of roughly 88 seconds was derived from it. **Withdrawn.**
`USB` on this board does not come up without its Linux driver, so the device
being absent carries no information about how far boot got, and a device that
enumerates and then fails its descriptor read is the ordinary appearance of
this board with no working driver behind it. The period built on it is not
evidence and `USB` is not an instrument here.

What survives that retraction is the debug-port behavior and the DRAM reads,
which were taken independently of `USB`.

## What is NOT explained, and is the first thing to test

The prior session changed the coprocessor image and the kernel modules.
**Neither of those runs before DRAM is initialized, so neither explains a
failure there.** A module that never loads and a firmware the `SPL` never
talks to cannot reach that far down.

The one physical path found from those changes to this symptom is the
coprocessor's own lines into the `AP`. They share `GPIO1_IO8`, `IO15`, `IO10`,
`IO9`, `IO14` and `IO7`, and the bench reports that the coprocessor can reset
the `AP`. A coprocessor image that drives one of those lines differently from
the vendor's is the only mechanism identified that could affect boot this
early.

**That is a hypothesis and not a cause.** It is written here as the first
thing to test once the board boots, not as a finding. Two alternatives are not
ruled out: the power path, and a thermal condition - the `AP` was reported near
75 C and the coprocessor near 55 C before the switch experiments began.

**And it is weaker than it reads, found 2026-11-30.** A search of the
coprocessor firmware, the shared layers, the board definition and the driver
patches for any watchdog, reset-assertion or reboot path found **none**. There
is no code of ours on that part that drives a reset line or starts a watchdog,
so the mechanism this paragraph proposes has nothing to execute it. The
hypothesis survives only if the vendor code we replaced was doing something
our image stopped doing, which is a different claim and is not tested.

Holding the coprocessor's reset line low from the debug port was attempted and
**proved nothing**, because every reset of the application processor returns
that pin to an input and releases the part, so the hold covered only part of
each cycle. Reported here so it is not mistaken for a negative result.

## Rules this leaves

1. **Modules first, then firmware.** Already enforced: the deploy reads the
   firmware version attribute before it unloads anything and exits 4 when the
   coprocessor does not answer, naming the consequence.
2. **Never unload the bridge modules while the link is down.** The unload is
   the operation that needs the link, and it waits where it cannot be killed.
3. **Gate and confirm a coprocessor image before the session ends.** An
   unconfirmed image and a dead link cannot be reverted remotely, because the
   revert needs code of ours running on the `AP`.
4. **Keep every confirmed coprocessor image off the board.** The one that
   passed its gate is on the board and nowhere else, which is the wrong place
   for the thing a recovery needs.
5. **Before flashing a coprocessor image, know which shared lines it
   configures.** The coprocessor can reset the `AP`, so a fault there is
   recoverable neither from Linux nor from the debug header.
6. **When the link cannot come up, revert the firmware before anything else.**

## What the debug header is actually for

It reaches the **application processor**, not the coprocessor -
`docs/HARDWARE_FROM_MANUAL.md` said the opposite and is corrected. It cannot
halt the core. It can read registers and memory with no Linux running, which
is how everything in this file was measured, and that is the only read path
into this board when the network is down and no console is wired.

`tools/m7probe.py` connects and reports what answered. `tools/imxpeek.py`
reads registers and memory, one read per invocation, with a control address
alongside every target, and a block at a time with `--count`.

## Later the same day: the board gets further, and the probe hits its ceiling

### The pre-DRAM failure is gone

After moving to a third carrier and taking a **true** cold start - board power
off **and the probe unplugged**, because the debug header feeds power in, so
pulling the supply alone never gives the part a power-on reset:

| | earlier | after |
|---|---|---|
| debug reads | about 1 in 6 | 5 to 6 of 6 |
| DRAM at `0x40000000` | `0x00000000` everywhere | initialized, holding code |
| boot progress | stopped at or before DRAM initialization | past it, running code |
| network | nothing | still nothing |

```
  0x40480000  B100C01F 9A9FC270 9A8AC021 9A8BC042
  0x40480010  4CCE7055 4CCF7056 4CD07057 4C407058
  0x40480020  4E020318 17FFFEDF 4CDFA98E 4E284888
```

Those are 64-bit instructions - vector load and store, conditional select,
add - with register fields that march, which is loaded code rather than
trained but unwritten memory. **Which change fixed it is NOT established**:
the carrier and the cold start moved together, and neither was isolated.

### `TotalIRLen = 4` - the four-wire interface works now

```
  JTAG chain detection found 1 devices:
   #0 Id: 0x5BA00477, IRLen: 04, CoreSight JTAG-DP
```

Reliable at 1000, 200, 100 and 50 kHz. It needed the data-in line wired to the
probe, which a ten-pin debug cable leaves unconnected. The diagnosis sequence
is worth keeping because each step named the next: data-out constant **low**
is that line not connected at all; wiring it gave constant **high**, which is
the signature of data-in floating or of the two lines swapped; wiring data-in
gave the chain.

**And the authentication bits cleared on the cold start.** `0x80410314` went
from `0x000002AB` to `0x00000001` - the operating-system lock and the external
debug access disable both gone. So the part is not locked against a debugger.

### The core still cannot be halted, and that is the probe software, not the chip

Everything up to the last step succeeds - chain, access-port map, the table
walk, `Cortex-A53 @ 0x80410000 (detected)`, the debug architecture, the
breakpoint counts - and then a bare refusal. Supplying the topology by hand
changed nothing. **The pinned probe software does not support this core**, and
it says so in a dialog.

**That dialog is the dangerous part**, because it holds the probe: every later
probe command then blocks inside its open call with no error, no timeout and
no message, which reads as a dead board. `tools/m7probe.py` refuses the
request up front rather than raising it.

The ways out are all closed on this bench, and are recorded so they are not
re-litigated: newer probe software would support the core and **upgrades the
probe's firmware on open with no way back**; the open-source debugger supports
this core but needs a driver this probe cannot present here; a different
adapter would work and is not on the bench.

### Two retractions from this session

**A USB device appearing and vanishing is not a reset signal on this board,
and a link light is not a connection.** Both were used as evidence and both
are withdrawn. Every network sweep, with a known-open control port, found no
host - that is the measurement.

**Isolated non-zero words are not content.** On-chip RAM was read one word at
a time, came back non-zero, and was reported as holding the loader. A block
read showed one non-zero word followed by zeros. `--count` exists because of
this: a sample cannot distinguish loaded code from empty memory, and the
single-word reads invited exactly the wrong conclusion.

A related trap in the same tool: a share of bytes in the printable range was
treated as evidence of loaded content. It read 50% for a block of pure vector
code. The tool now prints the number and draws no verdict from it.

## 2026-11-30, third pass: the recovery route, and a sweep of what was wrong

The board was recovered by rewriting its flash storage from this machine. What
follows is the route, then every claim from earlier in the day that did not
survive. The withdrawals are longer than the findings, which is the honest
shape of the day.

### The downloader was never broken. It was being run where no USB exists.

**This is the single most useful fact in this file.** The vendor recovery path
had been recorded as never having enumerated this unit, and that conclusion
came from running the downloader **inside a Linux compatibility layer on this
Windows machine, which has no USB passthrough at all.** No device of any kind
appears there unless one is explicitly attached from the host side, so the tool
saw nothing no matter which port, cable or connector type was tried - and the
symptom never varied with any of them, which should have been the tell.

Run natively on the host, with the boot-select switches set for serial
download, the board answered immediately and on the first attempt:

```
  Path   Chip    Pro   Vid     Pid     BcdVersion
  1:9    MX8MM   SDP:  0x1FC9  0x0134  0x0101
```

No driver had to be installed: that device is a vendor-defined input device
and the operating system binds it itself. Records of earlier enumerations were
already present on the machine, on more than one port, including the loader's
own download gadget - so the whole flow had worked here before and nobody had
looked.

**The rule: before concluding that hardware will not enumerate, confirm the
tool is running somewhere that can see USB at all.**

### What the recovery actually ran

With both boot-select switches ON, the probe unplugged and the power cycled,
one invocation of the downloader's whole-image script wrote the stock image
and then the bootloader, every stage reporting success:

```
  SDP: boot                        Okay (1.684s)
  SDPV: write -skipspl / jump      Okay
  FB: flash -raw2sparse all <wic>  Okay (97.72s)
  FB: flash bootloader <boot bin>  Okay (0.207s)
  FB: ucmd mmc partconf            Okay
```

**It replaces the whole device**, so the two-bank layout is gone and the board
is back to the factory single-bank table. Redoing the carve needs the
card-boot procedure again. The confirmed coprocessor image of ours that lived
only at `/var/lib/x8m7/previous.bin` went with it, which is rule 4 in this
file collecting its debt.

**And it does not touch the coprocessor.** That part still holds the untested
1024-byte image until the vendor's own flashing service replaces it, which
needs the board to stay up long enough to run.

### What the loader can do once it is in memory, with no console

Loading only the bootloader - the downloader's loader-only script - leaves the
loader running in memory with its download gadget answering, and that is a
command channel. Arbitrary loader commands run over it. Their text output is
not returned, which is the one real limitation.

That is enough to read the flash storage without a console and without a
network: have the loader read sectors into memory, then read that memory out
through the debug port. Proved on sector 0, which came back with a valid
signature and a partition table showing the two-bank layout intact. **So the
flash storage was never corrupt**, and the earlier plan to write an image to
it one word at a time through the debug port was never needed - a route that
would have taken weeks at the achievable rate.

**Command output is not returned, but values can be.** The loader's variable
query answers for any variable named with the query prefix, so
`setenv <prefix>.q ${name}` followed by a query of `q` reads any variable
back - a 64-byte answer, so long values truncate. That is a two-way channel
with no console at all, and it is how the boot variables below were read.

**Where this image keeps its boot logic, and where it does NOT.** The boot
script's first two lines load `/uEnv.txt` from the boot partition and import
it as environment, then it sets the overlay lists and runs the boot command
that the imported file defined. So **that text file is the configuration**,
and the whole boot sequence - which device, which overlays, the kernel
command line - is editable without rebuilding anything.

**Saving the environment from the loader does NOT persist here.** Variables
were set, saved, the part was reset and a fresh loader read them back
**unset**. Measured, not assumed. The file is the only route that sticks, and
the downloader has a script that writes one file into that partition.

Writing it was verified by reading it back FROM THE BOARD rather than by
trusting the write's own success: the loader reported the file's new length,
which matched the edited file and differed from the stock one. A write that
reports success proves delivery, not storage - the same lesson as the data
register echo above.

**And the carrier overlays are selectable from that file.** The boot script
documents two variables that disable carrier auto-detection and take an
explicit overlay list, so a single overlay can be dropped - which is how the
bridge node was removed so that nothing would probe the coprocessor. That
change did not bring the board back, and with no console, no network and no
device appearing over the universal serial bus, **whether it even reached user
space is not established.** Recorded as attempted and unresolved rather than
as a result.

### Claims from earlier today that are WITHDRAWN

- **"The board stops at or before DRAM initialization."** It boots through the
  first-stage loader, the secure firmware, the loader proper and the kernel,
  and reaches user space. Program-counter sampling shows kernel and user-space
  execution directly.
- **"The resets are power-on class, so nothing software did caused them."**
  Both status registers that say so are sticky from the original power-up and
  were never cleared, so they describe a cold start that happened before any
  of this. Clearing one deliberately produced values that contradicted each
  other within seconds. **No reset cause is established.**
- **"There is no reset loop; the sticky reset flag was core idle."** Wrong,
  and wrong in the most expensive direction, because it contradicted what the
  bench could see directly: the board **is** restarting about every fifteen
  seconds, with Linux up for about ten of them, observed by eye. The trace that
  argued otherwise had the reset window **filtered out of it** - samples
  carrying no valid value were discarded as noise, and the window where the
  core is in reset is exactly when the sample register reads invalid. Deleting
  the evidence and then reasoning from its absence.
- **"Boot code closes the system access port."** Built on two failed reads
  against a port that independently fails about one read in six. Twenty reads
  of a control address during a normal boot answered eighteen times.
- **"Writes work"**, as first reported. The write path's own read-back is an
  echo: the data register keeps what was written to it, so a write that landed
  nowhere reads back correct. Writes **are** real - confirmed from separate
  invocations - but only a read in a fresh invocation can show it.
- **"The four-wire interface is unusable because the header leaves a pin
  unconnected."** The pin was wired and the chain is detected. The halt
  refusal is the probe software, which has no entry for this core.
- **"Resetting the chip from the debug port works."** The program counter was
  found in boot read-only memory right afterwards, but the board restarts on
  its own every fifteen seconds, so that observation is confounded and proves
  nothing.

### The power path: a candidate, and the swap that does NOT establish it

**This section was committed claiming more than it had and is corrected here
the same evening.** It said a substitution had promoted the power path to the
leading candidate. The substitution does not support that, for a reason found
by searching the captures afterwards rather than by asking at the time.

What is reported: a second module on a second carrier restarts the same way,
on the same period, and does so on more than one carrier. That is the bench
owner's observation and is taken as given.

What makes it uninformative about the cause: **the second module has no
history in this project at all.** Every capture in `captures/` carries one
board identifier and only that one, three times over six files, and the
module worked on all evening is that one - its identifier matched what the
loader's download gadget reported. So the second module was never recorded
here, is of unknown provenance, and **may carry the same programming as the
first**. The bench owner raised exactly this: that both may have been
programmed during a bring-up. If so, two modules failing alike is one defect
observed twice, not two independent samples, and it argues FOR a module-side
cause rather than against one.

**So the coprocessor hypothesis is not retired.** An earlier version of this
section said it was. It remains live, and the swap neither supports nor
refutes it.

The power path stays a candidate on its own merits - it would explain a
power-on class reset with no watchdog bit, firing once the kernel raises the
load while leaving the loader untouched through a 97-second write. That is a
consistent story, not a measured one.

**What would actually settle it**, and neither was done at the time: power
the carrier from its own supply rather than a host port, with the debug
header unplugged, and read the console. It was settled a different way the
same night - see below.

### RESOLVED: it was the cable, and there were two faults

**The restarting was a bad universal serial bus cable.** Established by
substitution, with one variable moved: a module taken out of the box
restarted on the same fifteen-second period, and a known-good cable left it
stable. The module worked on all evening then reached eight minutes of
uptime, a network address, and a secure shell - after a whole session of
being unreachable by every route.

**And there were two independent faults, which is why nothing added up.**

| | |
|---|---|
| the cable | caused the restarts, on every module plugged into it, including a brand-new one |
| the coprocessor pairing | killed the link, and is real: reading the firmware version attribute **times out** |

Each produced the other's apparent symptom. The restarts looked like the
pairing fault, and the dead link looked like a board that had not booted.

**The vendor recommends the other connector type for flashing**, and warns
the system may not flash properly otherwise - while that same cable may not
power the board adequately for any operation. So one cable cannot serve both
roles, and underpowering gets written up as a broken board: the module is
replaced or reflashed while the cable stays in the setup, and the next
module fails the same way. Flash with what the vendor asks for, then change
the cable before booting.

### The carve procedure's step order is wrong for a freshly flashed board

`x8bank.py carve` says to move the root off the device with
`fw_setenv rootdev 1`. **That variable belongs to the two-bank chain, and a
board that has just been flashed does not have it.** The chain is installed
by `install-env`, which the printed procedure lists as step 10 - after the
carve - because when the carve was first performed the chain was already
there and step 10 was a re-install.

Measured 2026-12-01 on a freshly flashed board: the stored environment holds
the factory chain, in which the device comes from `devnum`, and `devnum` is
set by the loader *while it runs*, from the device it booted out of. Writing
`devnum` into the stored environment and rebooting changed nothing - the
board came back on the internal device with a fresh uptime, so it did reboot
and did ignore the stored value. The loader sets variables at run time here,
which the carrier-detection variables already showed.

**So `install-env` comes FIRST on a board in this state**, and that also
supplies the trial guard the procedure relies on for a failed card boot,
which the factory chain has no equivalent of.

**And use the tool rather than `fw_setenv` by hand.** Two attempts to set the
chain's variables through a shell quoted the values wrongly: one value
swallowed the remainder of the command line, leaving the environment holding
shell text where a load command belongs. A reboot in that window would not
have booted. `install-env` exists partly because this tool takes one argument
per *word* of a value, which its own notes record, and it writes `bootcmd` last
so that a partial write leaves every other variable inert.

What made that recoverable was having the whole environment off the board
before touching it: 16 KB, pulled to the host, written back in one piece.
**Capture the environment as a file, not as a list of variables** - putting
three values back by hand is the operation that broke it.

### Two corrections this resolution forces

**The image written during recovery is NOT the vendor factory image.** It was
called stock repeatedly in this session and it is not: it reports a
real-time kernel with the interrupt pipeline enabled, a base image with no
ostree, and a locally built image version. The vendor image on an untouched
module reports a different name, a different version and a stock kernel. Any
claim here about "restored to factory" means only "restored to the image we
had on hand".

**A board with no universal serial bus device is not a board that failed to
boot.** `tools/probe.py` already says so in its own header - that a board can
boot perfectly and present no device at all, measured across every cable,
connector and role - and that was read tonight as evidence of a stuck
userspace. The board was fully up, with a network address and a shell, the
whole time that conclusion was being drawn.

### Why the vendor's own reflash did not repair the pairing

The reflash unit is **held by our own policy**, and the hold is recorded in
`docs/MEASURED.md`. Its start command is blanked and replaced by a message
saying so, so the unit runs and reports success while flashing nothing.
Nothing is wrong with it; it was switched off deliberately, and the recovery
step is to run the script it would have run.

Worth knowing before doing that: **neither of the unit's surrounding scripts
unloads anything** - both only insert modules. The unkillable unload that
cost this project a board was in our own deploy path, not the vendor's.

That explains every observation without any of the mechanisms proposed
earlier. A rail that sags when the application processor raises its load
produces a genuine power-on class reset, which is what both status registers
reported and what was wrongly dismissed; it leaves no watchdog bit; it fires
once the kernel brings up the physical layer, the flash storage and the
clocks; and it leaves the loader alone, which is why a 97-second write
completed without a stumble while nothing else could stay up for fifteen
seconds.

**And the image itself warns about this.** The boot script's carrier overlay
list carries, verbatim, a warning that this carrier needs its external supply
provided or peripherals will not work. A host port's current limit is below
what this combination draws once the kernel is up, so powering the carrier
from the host rather than from its own supply is a configuration the vendor
flags as insufficient. The debug header also feeds power in and should be
unplugged while testing this.

**What a swap would be worth, done properly.** Swapping one part at a time
costs minutes and was available from the first hour. But a swap is only
evidence when the replacement's history is known: a second module that may
have been programmed the same way is not a control, and treating it as one
produced a conclusion in this file that had to be withdrawn within the hour.
**Ask what the replacement has had done to it before drawing anything from
it.**

### What this cost, and the one habit that caused most of it

Several hours, and a working theory discarded roughly every forty minutes.
Nearly every wrong turn has the same shape: **a weak reading was promoted to
a mechanism, and then the next measurement was chosen to extend it rather than
to test it.** The register reads are intermittent, the sticky bits mean more
than one thing, and single samples do not distinguish anything - all of which
was already written in this file before the day started.

Two rules, and they are cheap:

1. **State the prediction and what would falsify it BEFORE running the
   measurement.** The one time this was done properly - holding the
   coprocessor's reset line - the result was correctly read as inconclusive
   instead of as a finding.
2. **When the bench can see something directly, that outranks an inference
   from a register.** "I can see it rebooting" is a measurement. A sampling
   artifact is not.

## Whole-device backup and restore, through the SD card and the host

Used on 2026-12-09 to put a stock image on the board and bring this
project's system back afterwards, byte for byte. The result is in
`docs/MEASURED.md`, "path 2 on a stock image".

**1. Copy the embedded MultiMediaCard (eMMC) to the SD card, from the
running system.** Give the card a raw partition at least as large as the
eMMC's user area plus its two 4 MiB boot areas, and copy region by region.
Freeze `/` and `/data` with `fsfreeze` while their own ranges are read, and
read both devices with direct input and output for the comparison. Two
things went wrong here first:

- **This kernel restarts on a long freeze.** `hung_task_panic` is 1 and the
  timeout 120 s, so a writer blocked for two minutes behind a frozen `/data`
  panics the kernel, and it reboots 5 s later. The first copy did exactly
  that. Set `hung_task_panic` to 0 for the copy and put it back after, on
  every exit path.
- **A freeze that ends early is not a consistent copy.** A safety timer that
  thaws after N minutes must start at the freeze, not when the script
  starts. Record per-chunk hashes taken while frozen, and re-copy any chunk
  whose card copy differs; on 2026-12-09 that was 4 of 256 root chunks and
  9 of 416 data chunks.

**2. Pull the copy to the host and check it.** Linux read the card without
error at 38.9 MB/s over secure shell (SSH). Write the user area, boot0 and
boot1 to three files, and check each against the hashes recorded in step 1.

**3. Restore from the host, not from the card.** The manufacturing loader's
own SD card reads failed: one 256 MiB read worked, and then every
multi-sector read failed within milliseconds, including at addresses that
had just been read. The eMMC side was reliable throughout. So the restore
uses the downloader's own write path:

```
  FB: flash -raw2sparse -no-bmap all <user-area image>
```

With no block map, the downloader sends every block as raw data, zeros
included (`libuuu/sparse.cpp`), so nothing on the device is left behind as
"don't care". It took 1,414 s for 15.6 GB.

**4. The boot areas, through the loader's buffer.** This loader does not
set `fastboot_buffer` after a download, so a script using
`${fastboot_buffer}` writes from address 0 and fails. Its download buffer is
`CONFIG_FASTBOOT_BUF_ADDR`, `0x42800000`; a random marker confirmed that,
**within one downloader session**. Checks made from a separate session
reported no match. So download, spot-check some of the file's words with
`itest.l`, write, read back and `cmp.l`, all in one script, for each boot
area. Then `mmc partconf 2 0 1 0` puts the boot setting back. Values the
loader holds can be read back with `setenv fastboot.q ${name}` and
`getvar q`, as above.

**5. Check from the restored system.** Hash boot0, boot1 and the
unmounted head region against the record before anything writes to them.
