# Journal

A running log. Newest first. What belongs here is reasoning that is too
specific to one working session to earn a place in `docs/`, but too expensive
to rediscover — wrong turns, things that looked settled and were not, and the
order in which facts arrived.

Measured results go in `docs/MEASURED.md`. Facts read from a datasheet or a
vendor source tree go in `docs/HARDWARE_FROM_MANUAL.md`. This file is for the
account of getting there.

---

## 2026-12-10 — formats S and P, and the hunt, in plain terms

Written because the letters and the word "hunt" read as jargon to the
project's owner, which means they read that way to everyone else too.

### Two formats, because there are two possible drivers

Linux talks to the M7 coprocessor over the serial peripheral interface
(SPI). Each exchange is a fixed 256-byte block, sent in both directions at
once. How that block is laid out depends on which driver Linux has loaded:

- **Format S** is the stock code from Arduino's message format: what the
  vendor's own driver sends, the one on the factory image. Bytes, no error
  check.
- **Format P** is the custom project code from this repository: what this
  project's host driver sends. 32-bit words, with a cyclic redundancy check
  (CRC) at the end of the block, so a damaged block is detected.

The M7 has no way to ask which driver is loaded. It has to work it out from
the bytes that arrive.

### The hunt

Since 0.2.3 the M7 starts out expecting format S, because a board straight
from the factory speaks that. It judges every block it receives. A block that
makes sense resets the count. Eight blocks in a row that do not make sense,
and it assumes Linux is speaking the other format and switches. Eight more
failures and it switches back. That is all the hunt is.

Under pure noise it therefore changes format once every eight blocks, and
nothing reaches the application, because nothing passes either format's
checks.

### The backlog, which is the one way the hunt could fail

The M7 does not judge a block the instant it arrives. The hardware keeps
receiving into a small queue while the judging code catches up. So at the
moment of a switch, a few blocks still waiting in the queue arrived in the
old format. They get judged under the new format, fail, and count toward the
new format's eight.

With seven or more blocks waiting, those leftovers alone would reach eight.
The M7 would switch back before it ever saw a real block in the new format,
and would flip between the two indefinitely. The queue holds at most four, so
this cannot happen today. `shared/x8h7_hunt_selftest.c` fails the build's
emulator run if the queue depth or the limit of eight ever change enough for
it to.

### The size of 85

A block's header declares how many payload bytes follow. 85 is the byte
0x55, which reads the same whichever way the bytes are ordered, so a header
declaring 85 can still look valid when it is read in the wrong format. The
test sends that size on purpose, so the other checks have to be what refuses
it. The detail is in `docs/notes/shared/x8h7_hunt_selftest.md`.

---

## 2026-11-24 — end of the plan's software, and what the hardware still owes

Everything in the plan that can be built and proved without a converter board
and without replacing the vendor's bridge firmware is done. What remains is
listed here so the next session starts from facts rather than from reading the
tree.

### Proved on hardware

- The board answers over both routes, and the bring-up state is captured.
- The link sustains **2380 exchanges per second**, which settles the design
  question the plan deferred: batching is mandatory, bandwidth is not the
  constraint, and raw sample blocks can cross if wanted.
- The coprocessor was **erased, rewritten and restarted from Linux** while the
  operating system kept running. That was the keystone the staging rested on,
  and it is now a measurement rather than a claim.
- Die temperature is 62 degrees Celsius at idle with the first throttle point
  at 75, which makes thermal headroom a design input for anything streaming.

### Proved under emulation, on the same compiler the firmware uses

Five selftests, each with a defect planted deliberately to watch it fail:

| layer | the planted defect it caught |
|---|---|
| superframe protocol | trusting the unprotected subframe length |
| inner frames | flushing on resync instead of shifting one byte |
| verb table | a missing authorization hook failing open |
| identity | emitting a body after refusing a major |
| acquisition seam | clamping an implausible interval instead of refusing |

Plus three host suites, two of which check a Python implementation against
bytes the C actually emitted.

### Both firmware images build

```
m4  FLASH 19352 B (1.85%)  RAM 18052 B (6.12%)  sp=0x10003600  launch check PASS
m7  FLASH 20464 B (1.95%)  RAM 19076 B (3.64%)  sp=0x24003A00  bank 1
```

### What the hardware still owes, and why neither is a software gap

**The bus driver.** Serial peripheral interface 3 in slave mode with direct
memory access, plus the interrupt line. It is the one piece no emulator can
stand in for, and it is isolated behind a weak symbol so every layer above it
is already reachable and tested. The default never exchanges anything, so a
host sees a timeout from a board that is otherwise running and the `stats`
counters stay at zero - which says the bus is the part that did not happen.

**The converter.** One of three boards is populated and in use on another
project. The synthetic source exists so this was never on the critical path,
and it keeps earning its place afterwards: a triangle has a closed form, so a
consumer's arithmetic can be checked against what the answer must be.

### The inter-core channel — settled the same day, from upstream

It was about to be deferred to the next session. It did not need to be: Zephyr
already runs both cores of this exact part, and the channel between them is
upstream with working overlays.

**`stm32h747i_disco` is the same silicon as this board**, and
`samples/subsys/ipc/ipc_service/icmsg` carries overlays for both of its cores.
That is the recipe, and it was taken rather than invented:

- **The small messaging backend**, not the asymmetric-multiprocessing stack.
  No resource table and no virtual input/output layer to move a few hundred
  bytes. What had been written here before was wired for the heavier one.
- **D3-domain memory at 0x38000000**, cut into two 32 KB halves.
- **Hardware semaphore channels 10 and 11** as the two doorbells.

**The mechanism is a crossing, and that is the whole trick.** Each core calls
the same half by a different name: what one transmits into is what the other
receives from. The halves are swapped between the two device trees, and the
doorbells are swapped with them.

**Two things about it are easy to get wrong and produce no error.**

The crossing itself. Reverse it and both device trees compile, both images
link, both flash, and then each core waits for a doorbell the other is not
ringing. Measured, not assumed: a deliberately reversed crossing **built
clean** - 24040 bytes, zero errors, zero warnings.

And the cache attribute. This core has a data cache and the other does not, so
without `NOCACHE` a write can sit in one core's cache while the other reads the
stale memory underneath. Nothing in the build has an opinion about it.

So `tools/ipccheck.py` reads **the device trees the build generated** rather
than the board files that were written - an application overlay can redefine
any of it, after which the board file and the image say different things. It
checks the crossing both ways, the doorbells both ways, that the two
directions do not overlap, and that both regions are uncached. The reversed
crossing above produced four findings by name.

**Writing that checker caught a defect in the checker.** Its first version
searched the generated tree for `ATTR_MPU_RAM_NOCACHE` and reported a
correctly configured pair as broken, because the tree is run through the C
preprocessor and the name never survives into it - the value is `0x200000`.
The derivation is now in the file beside the constant. The same shape as the
word-list lesson: a check is evidence only about the thing it actually looks
at.

**Both the crossing in the board definition, rather than in each application.**
Upstream puts it in overlays; each core's device tree already knows which core
it is, so stating it once per core means an application cannot get the
direction backwards.

### What this leaves for the next session

The staging inverted, and the reason is worth keeping: Stage 2 was ordered
before Stage 3 because it did not touch the Cortex-M7, and for the framing and
the verbs that held. For the transport it does not. Pairing a Zephyr Cortex-M4
with the **vendor's** Cortex-M7 means matching a layout and endpoint names that
are not documented; pairing it with a Zephyr Cortex-M7 is four files from
upstream. Replacing the vendor firmware is the cheaper path, and the recovery
it depended on has been exercised.

What is left is the bus driver and the converter, both described above.

---

## 2026-11-24 — a rule about comments, after writing fourteen bad ones

This repository's comments borrow a register from older projects on this bench
where it was earned: a hook that sat dead for weeks, six firmware images
shipped with the wrong version, a scrub that reported clean because it read a
filter rather than a tree. Those sentences are short because the cost behind
them was long.

**Writing in that voice without the cost behind it produces sentences that
sound like evidence and are not.** Caught in review, the worst of them:

> Not dropped quietly - that would hide the gap, and a gap nobody can see is
> indistinguishable from data nobody collected.

Two unobservables being indistinguishable is true by definition. It names no
consequence, nothing to do, and nobody who would be affected. It is a
tautology in the costume of a hard-won lesson.

**And the real damage is not that one comment is empty.** It is that it sits
beside the earned ones in the same voice, so a reader cannot tell which
comments encode paid-for cost and which are decoration. That devalues the
ones that are real — the same false-clean problem this bench keeps paying for,
wearing prose instead of a gate.

### The test: delete everything after "because"

If what remains does not say what a person would wrongly conclude, the
sentence is decoration.

A comparison is not a consequence. These all assert a ranking and stop:

- `worse than`
- `indistinguishable from`
- `is the failure this prevents`
- `cannot be mistaken for`

### Corrected the same day: a reason does not rescue a ranking

The first version of this rule allowed `worse than` whenever a clause
explained it, and offered this as a passing example:

> an unregistered token is worse than none, because a host will match on it
> and be confidently wrong

That is still wrong, and the reviewer said why in one line:

> guessing would be worse than refusing — they are both bad

Both sides of every one of these comparisons is a failure, and the reader is
not choosing between them. Ranking two defects contributes nothing even with
a reason attached.

**So delete the comparison. What remains has to be the whole explanation.**

If a sentence needs the ranking to make sense, it is ranking defects instead
of describing behavior. `tools/aphorismcheck.py` refuses these outright now,
with no reason-attached exemption, and three of its cases exist specifically
because they used to pass.

### And then the replacement turned out to be false

Deleting the comparison produced this, which was committed:

> a host matches on whatever token arrives and is then confidently wrong
> about which device it is holding

The reviewer took it apart immediately: a host matching on tokens holds a list
of the ones it cares about. An unregistered token is not in that list, so
nothing matches and nothing acts. **No harm follows from what was written.**

The real failure is collision, and the registry states it: two applications
claiming one token means detection takes whichever answered first and
everything downstream is confidently wrong. Registering is not what makes a
token work — it is the only step that checks whether something else already
claims it, because no device can see the others.

**The caveat this earns, and it is the important part.** "Name a consequence"
creates pressure to produce one. An invented consequence gets believed,
repeated and reasoned from — somebody designs around a harm that does not
exist, or dismisses a real one because the stated reason turned out to be
wrong. Both of the sentences above were written in the same session, and the
second was written *while fixing* the first.

So the rule needs a second half: **the consequence has to be mechanically
traceable, not merely plausible.** If the chain from the code to the harm
cannot be followed step by step — this value reaches that function, which
reports that number, which someone reads as this — then it is not known and
should not be asserted. "I cannot name the consequence" is an available
answer, and it is the honest one more often than it gets used.

### So, three rules

1. **Name the observable consequence** — who reads what, and what they
   wrongly conclude. Not a ranking of two options.
2. **Where a test asserts the behavior, let the prose be thin and point at
   the test.** The urge to write a maxim is strongest exactly where the code
   cannot prove the claim, which is where it should be trusted least.
3. **An incident is datable; an aphorism is not.** A comment recording a real
   failure can carry a date, a repository or a measurement. One that cannot
   should state the mechanism plainly rather than borrow the voice of one.

Fixed the same day in `shared/acq.c`, `shared/acq_selftest.c` and
`shared/linkframe.c`. The gap comment now says that a consumer integrating
these blocks reports a total short by the missing span, and its reader sees a
lower load rather than an incomplete measurement — which is a thing somebody
can check, and act on.

---

## 2026-11-23 — scaffolding, a board definition, and a board that never appeared

First session. The repository was empty at the start of it.

### What was established, none of which needed the board attached

**A Zephyr board definition for this board, which did not exist anywhere.**
Upstream Zephyr ships the 168-pin sibling module only. The vendor's own Zephyr
core covers eight other boards in its range and does not list this one — read
out of the installed package index rather than inferred. Both cores build.

**The silent-no-boot trap, found and fixed.** This is the one worth the
session on its own.

`0x10000000` and `0x30000000` are the **same 288 KB** of domain-2 static
random-access memory (SRAM), reached over two different buses — the advanced
extensible interface (AXI) and the advanced high-performance bus (AHB).
Zephyr's device tree for this part declares that memory at its AHB address.
The Cortex-M7 decides whether to start the Cortex-M4 by testing the top byte
of the image's first word, and it demands the AXI address.

So a stock Zephyr Cortex-M4 image builds, links, flashes, and is then
**ignored with no error, no log and no output**. The board does nothing and
there is nothing to debug against.

Cured with one device-tree node. Verified from the linked binary rather than
assumed — initial stack pointer `0x100015C0`, top byte `0x10`, check passes.
Then guarded with a build assertion, and the assertion was **proved to fire**
by planting the mistake deliberately and watching the build refuse by name.

**Package reality: general-purpose input/output (GPIO) ports A through H
only.** Port I is absent as well, not just J and K. Counted by listing the pin
node names in each package's pin-control file and comparing the sets, rather
than taken from a summary — and the summary was what had it wrong. This
invalidates more of the sibling board's device tree than the usual claim
admits: its console receive pin, one of its serial peripheral interface
buses, and a universal serial bus control pin are all on ports that do not
exist here.

**The core-supply line that could have deadlocked the part.** Zephyr's own
binding warns that a value not matching the hardware deadlocks the chip during
boot and prevents debugging or re-programming. The sibling board declares a
switched-mode arrangement and it is entirely plausible this board matches —
same vendor, same part, same form factor. That resemblance is exactly the bet
the warning is about, so the conservative value was taken instead, the
reasoning written down, and the question logged for verification before the
first Cortex-M7 flash.

**Four gates proved firing, and the identity layer confirmed live.** Spelling,
secrets, abbreviations and one-line commit message were each tested by
planting a violation and watching the commit be refused. Two of them caught
real mistakes on their first firing rather than only the planted ones.

The identity schema this project will vendor was also confirmed answering on
two other boards on this bench, over two different transports — a console
shell on one and a web request on the other, same schema, two renderings. That
is better evidence than reading the specification, and it settled that the
layer ports without modification.

### What did not happen

**The board never presented a universal serial bus (USB) device.** Not once,
across every cable and connector arrangement tried: charge-only against data,
type-C to type-C against type-C to type-A, through a hub against direct, the
carrier's connector against the module's own.

It boots — the light pattern that the vendor's documentation calls a
successful boot was present throughout. So power and the operating-system
image are fine, and the fault is on the board's own device-mode gadget rather
than anywhere between it and the host. That cannot be diagnosed from the host
at all; it needs the debug serial console or a network route to the board.

The time that went into this was the single largest cost of the session and
produced no information beyond the above. Worth remembering before spending
another afternoon the same way: **once the board boots and still enumerates
nothing on a known-good cable, stop changing cables.**

A trap found while hunting it, which cost real time: the development
environment's port list is **not filtered by the selected board**. A port
belonging to an entirely different board can be selected for this one with no
complaint, and an upload then goes to the wrong chip. Seeing a board named in
a menu is not evidence that it is attached. This board has exactly one USB
identity and it is written down in `docs/HARDWARE_FROM_MANUAL.md`.

### Decisions taken

- **Zephyr rather than the vendor's Mbed path.** Decided partway through, and
  it improved the licensing position rather than only the tooling: a Zephyr
  Cortex-M7 firmware is a clean-room implementation of a documented wire
  protocol, not a fork of the vendor's copyleft bridge firmware, so the tree
  stays permissively licensed throughout. *Superseded 2026-12-03: not
  clean-room - the vendor's GPL firmware and modules were read.
  `docs/PROVENANCE.md` has the record.*
- **Userspace only on the Linux side.** No kernel module, no device-tree
  change, no operating-system image rebuild. The generic byte pipe the vendor's
  kernel modules already expose is enough. *Superseded: the vendor's bridge
  driver now carries 27 patches from this tree (`kernel/x8h7/`), the serial
  controller driver two more (`kernel/spi-imx/`), and the operating-system
  image is built here (`kernel/README.md`).*
- **Streaming rather than burst acquisition**, so the platform does not carry
  a duty-cycle hole.
- **The reduction boundary is deferred to measurement**, and the frame format
  was chosen so that moving it later needs no flag day.

### Still open

The board being unreachable blocks everything that needs hardware. The
specific open questions are listed with what settles each one at the end of
`docs/MEASURED.md` — core supply, the actual Cortex-M4 clock, whether the
console pins come out on this carrier, and the link measurement that decides
where the reduction boundary goes.

### The platform question, which is now worth asking out loud

This project exists because the vendor's own split spends the fastest
microcontroller core on message forwarding and gives user code the slowest.
A session of bring-up has added to that rather than softened it: no Zephyr
support in the vendor's own next-generation toolchain, an undocumented
device-tree requirement that silently prevents booting, a supply setting that
can lock the part, and a board that will not present itself to a host.

The vendor's newer product in this space drops the hidden bridge core and lets
the microcontroller run user code directly, which reads as an admission about
the arrangement this board uses.

Nothing in this repository is wasted either way. The frame format, the
identity layer, the host-reflashes-coprocessor pattern and the
reduction-boundary question are all platform-independent and would carry to a
different system-on-chip with the transport swapped. Only the board definition
and the link details are specific to this board. **That is worth deciding
before building more on top of this particular one.**
