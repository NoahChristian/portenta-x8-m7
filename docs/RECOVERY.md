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

The reset status register is sticky and accumulates causes since power-up. Bit
0 is the power-on class and **no watchdog bit is set.** The offsets are stated
because they were read the wrong way round at first: the boot configuration
word is at `0x58` and the status at `0x5C`, and swapping them turns a boot
configuration into a reset cause and invites a confident wrong answer.

The core is **powered, out of reset and executing**, with external debug access
disabled, so it cannot be halted from this bench at all. Debug reads succeeded
about one try in six while the board was cycling, and ten of ten once the
boot-select switches were set for serial download.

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
