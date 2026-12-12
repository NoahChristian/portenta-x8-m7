# Notes on `shared/x8h7_xchg.h` and `shared/x8h7_xchg.c`

Design reasoning and history moved out of the source's comments. The source
keeps what each piece does and the constraint that keeps it correct; each
heading here is the name a comment in the source cites.

## The single-phase exchange

**Why this replaces** x8h7_phase. That module implements the protocol document's
two-phase exchange - four header bytes clocked under one slave-select
assertion, then the payload under a second - and re-arms the peripheral in the
window between them. This one implements what the Linux driver on this board
actually does: **One** transfer per exchange, of a length both ends agree on and
can renegotiate.

**Why one phase, and the reason is not the one this comment used to give.**

It said the application processor's bus controller costs about 216 us per
transfer "charged per **transfer** regardless of its length", so two phases would
charge it twice per exchange. That premise was measured at a 256-byte exchange
and read as a fixed cost. Fitting three later points says it is not: the cost
is about 0.93 us per **byte** at 25 MHz with an intercept near zero, and the fixed
part was never 216 - it is around 62. See docs/**measured**.md, 2026-12-01.

One phase is still right, and the surviving reason is the paragraph below
rather than the arithmetic above: it retires the most delicate code in the
tree. The residual per-transfer cost of ~62 us does still make two phases
dearer, by that much per exchange rather than by 216.

Two phases need the peripheral re-armed inside the gap the document describes
as "before the 2nd CS falling edge", and getting that wrong is what caught
three of four header bytes on hardware - TSIZE 4, CTSIZE 1 - and then waited
forever. One phase needs one arming per exchange, with a whole slave-select
assertion of margin.

x8h7_phase.{c,h} and its selftest are **kept in the tree**, unreferenced. The
two-phase shape is what the published document specifies, so a future driver
revision could require it, and the cost of rebuilding that machinery is higher
than the cost of carrying it.

**What it models**

```
    CS falls -> N bytes, full duplex -> CS rises
```

with N agreed by both sides in advance - **Negotiable at runtime**, not fixed at
build time, which is what the length-in-force machinery is for. This side must
have the peripheral armed before each falling edge, which it cannot predict,
so the arming happens as soon as the previous exchange finishes.

**What tells it an exchange finished:** the peripheral's own end-of-transfer
interrupt, raised once it has moved the frames it was armed for. **Not** the
slave-select edge. The edge was used for this and it was the defect - measured
2026-11-29, the controller had already begun the next exchange before the edge
handler reached its first register read two times in three, so re-arming there
tore down a transfer that was still running. End of transfer cannot fire part
way through one, because it is the end of one.

**Two buffer sets, and why.** The set being clocked cannot be the set being built
into, because the controller may begin the next exchange immediately and does
not wait for a thread to be scheduled. So one set is armed while the protocol
layer fills the other, and they swap only when the fill is declared complete.

**No hardware in here.** The register writes live in m7/src and do as little
thinking as possible; the decisions live here where they can be tested on a
host. That split is what let the two-phase bugs be found in a selftest rather
than on a board.

**Nothing built means an empty superframe.** When an exchange completes and the
protocol layer has not yet finished building the next superframe, the slot
just clocked out is armed again, and the transport has already written a
header declaring zero payload into it. So the next exchange carries no
subframes, which the protocol allows: a side with nothing to say still clocks
the other side's bytes. `tx_empty` counts these exchanges. The first
single-phase design armed the same buffer with its contents intact, as
x8h7_phase did, so the far end received every subframe in it a second time;
"The outgoing ring" below records that and the change that ended it.

## Exchange length counted in words

**Counted in words, not bytes, and the compiler is what settled it.**

These were byte counts in a `uint16_t`. Raising the ceiling to 65536 - a power
of two for the first time, because moving the check field inside the transfer
made it reachable - put the largest legal length one past what that type
holds, and the build said so: "conversion from unsigned int to uint16_t
changes value from 65536 to 0". A length field that silently reads zero at the
maximum is the worst available failure.

So the unit is a word. 65536 bytes is 16384 words, which fits with room to
spare, and the transferred length is a multiple of 32 words anyway - see
X8H7_BURST_WORDS - so nothing expressible is lost.

**Which of the three lengths this is:** the transferred one, what both
memory-access engines are programmed with and what is clocked on the wire. The
armed count is one word less, because the check occupies the last word; the
payload region is one less again, for the header. See "**the three lengths**" in
x8h7.h, which is where they are derived from one another.

## The largest exchange

**The largest exchange this build can be asked for**, and therefore the size of the
**Outgoing** buffers. Two are reserved, so this costs twice itself in non-cached
memory, permanently, whatever size is in force.

Taken from the wire format's own ceiling rather than restated here, so the
buffers cannot be sized for one bound while the parser enforces another.

**The incoming side no longer works this way.** It used to reserve two more of
these, which is where the "four, two each direction" this comment described
came from. The receive side is now a ring whose slots are carved at the length
in force rather than at this ceiling, so its memory is a fixed arena and its
**Depth** is what varies - see X8H7X_RX_DEPTH_WANT. Lowering this constant now
costs only the top of the negotiable range and the outgoing pair; the bound
check in `x8h7x_set_exchange` becomes **reachable** when it does. At the present
value that check is compiled, because 65532 is below what a 16-bit argument
can hold, but it can never fire: the only larger values are 65533, 65534 and
65535, and each fails the multiple-of-four test before the bound is reached.

## The receive ring

**The receive ring**, which is here because two buffers were not depth.

**What two buffers could not do.** One set is being filled by the engine while the
other holds a completed exchange, and the handoff to the thread was one deep -
so the thread could be at most **one** exchange behind. A second completion before
the thread took the first overwrote it, and up to a whole exchange of payload,
holding any number of subframes for any peripherals, was never parsed.

**And back pressure alone cannot close it.** The flow-control line stops the
controller **starting** an exchange; it cannot retract one already begun. This
side learns a slot is occupied at the completion that occupies it, which is
the earliest it can know, and by then the controller may already be clocking
the next. So the line has to be asserted while there is no free slot for the
**Next** completion rather than when the current one arrives, and that needs
somewhere for the next completion to go - which is depth.

**Depth is not a speed fix.** A faster consumer moves the rate at which this
starts losing; it does not remove the loss. **No packet is dropped at any clock
rate**, and what makes that true is structural: a completion always has a free
slot, because the controller is held off before the last one is taken. Depth
is what buys the lead that the hold-off needs.

**Why the wanted depth is a want rather than the depth.** The slots are carved out
of one fixed arena at the length in force, so the number that fits depends on
that length: at 1024 bytes there is room for far more than this, and at the
65536-byte ceiling there is room for exactly two, which is where this
transport started. The depth achieved is reported rather than assumed, because
a reader who derives it from this constant would be wrong at every length
where the arena binds first.

**Two is the floor and it is a real bound**, not a formality: at depth one the
engine would be re-armed into the slot the thread is parsing, so there is no
length this side can serve with less than two.

## What the idle counter cannot see

How many consecutive exchanges may carry nothing valid before this side gives
up on the size in force.

**It has to exceed the switch window.** A commanded size takes effect here two
armings after the thread sees the command, and on the other side when it
chooses, so even a successful change costs a short run of mismatched
exchanges. A threshold at or below that run would revert every successful
negotiation back to the fallback, so every size this side was told to use
would last a few exchanges and then be abandoned, and the counters would
report a working link that never changes size.

**What this counter cannot see**, and why a second mechanism exists beside it.

This peripheral is configured for **software** slave-select management, so it does
not gate shifting on its slave-select input: it shifts on the clock and the
exchange ends when the armed frame count has moved. It is a clock counter, not
a framer, and it does not resynchronize on a chip-select edge.

Two consequences follow, and both were got wrong before they were traced:

**A length mismatch does not necessarily break framing.** Armed at four times what
the controller clocks per transfer, this side simply accumulates four of the
controller's transfers into one exchange and completes. Byte zero of the
buffer is then the controller's genuine header, every cycle, so a header check
passes and this counter is reset by a link that is mis-framed. Only the check
field spans the whole exchange and therefore notices. **Negotiation is safe only
with the check field on.**

**And the counter only counts exchanges that complete.** When the armed count is
never reached - because the controller stopped clocking - no completion
arrives, the thread is never woken, and nothing here is called at all. A run
of zero is not a healthy link; it can equally be a link that has stopped.
Distinguishing those needs a timeout on the thread, sampling the peripheral's
own remaining-frame count, which is a separate mechanism and not redundant
with this one.

## The settling window

**How many invalid exchanges are forgiven immediately after a length change.**

**The problem this solves**, measured on hardware 2026-12-04.

A length change is two writes to two processors and there is no instant at
which both are true. This end is commanded over the link and applies the new
length at the next arming; the controller is moved by writing its module
parameter. Between the two the link is mismatched, every exchange in the
window fails its check, and `x8h7x_note_invalid` is what a failed check calls
- so each end reaches `X8H7X_IDLE_LIMIT` and retreats to the fallback,
correctly, and because the other has not moved yet. Both ends then sit at the
fallback and the commanded length is never established.

**Why it was not seen until that day.** The flag a failed check sets was read
inside a conditional compiled for the 16-bit check field while the 32-bit one
was selected, so `note_invalid` was never called for a bad check at all. This
end applied a commanded length and sat there indefinitely while the
controller caught up, and the negotiation worked for weeks on the strength of
a detector that could not fire. Repairing the detector is right and it is
what made the window visible.

**Why not hold the flow-control line instead.** That was the first design and it
deadlocks: the line tells the controller not to send, and what this end is
waiting for is an exchange **from** the controller at the new length. Hold the
line until one arrives and none can. `shared/x8h7_xchg.c` records that same
deadlock from an earlier attempt to park while waiting for the rings to drain
(see "Nothing gates the length" below).

**So the window is forgiven rather than prevented.** For this many invalid
exchanges after a length comes into force, a failure does not count toward the
fallback. The first **valid** exchange ends the window early, because a valid
exchange is proof the controller has followed. If the window runs out with no
valid exchange, the ordinary count resumes and the fallback still happens - so
a length that genuinely cannot be carried still recovers, which is the
property the detector exists for.

**Counted in exchanges, not time**, because this layer is platform-free standard C
with a host selftest and has no clock. The quantity being waited for is the
controller's own switch, which `tools/board/linktable_board.py` makes
microseconds by issuing both writes from one process on the board - so anything
above a handful is margin. 256 is about thirteen milliseconds of mismatched
exchanges at the fallback, which is room for the whole procedure and still a
twentieth of a second before a hopeless length gives up.

**Nothing invalid is delivered during the window.** A failed check already
discards its superframe before this is reached; forgiving it changes only
whether it counts toward retreating.

## The removed payload-region constant

**There is no payload-region constant**, deliberately, and this note is here so
one does not come back.

`X8H7X_PAYLOAD_BYTES` used to live in `x8h7_xchg.h` as the exchange less its
four-byte header, with a comment saying "**the declared length is always this**,
never the number of bytes actually built". Both halves stopped being true: the
firmware now declares what it built rather than the whole region, and the
region itself follows the length in force rather than a constant. It had no
users left when it was removed.

The region is `x8h7x_exchange_words(x) * 4 - 8`, computed where it is needed -
and, in the receive path, from the length the completed exchange was **armed** at
rather than the length now in force. Those differ on every size increase,
which is precisely the bug a convenient constant would have hidden.

## Units in the arm fields

**Both fields of** `struct x8h7x_arm` **carry their unit in their name**, and the
second one is why.

`len_words` was `len`, and the transport used it for two things that are
counted differently: the peripheral's transfer-size register, which counts
data frames and so counts **words** at a 32-bit width, and the memory-access
engine's reload, whose size argument is in **bytes.** Both took the same 63 at the
fallback. The register was right; the engines moved a quarter of the data,
underran at once, and the exchange never completed - so the coprocessor
clocked nothing, the controller received 252 zero bytes, and the only sign was
a check field of 00000000 against a value that turned out to be exactly the
check of an all-zero buffer.

The rename is the guard. Four earlier sites of this same class were found by
renaming an accessor so the linker had to name every caller; this one is a
**Struct field**, so no link step could name it and it survived that pass.
Renaming the field is what makes the compiler walk the uses.

## The empty-superframe count

`tx_empty` counts exchanges that went out carrying an **empty** superframe,
because the producer had nothing built when the exchange was armed.

**It used to count something else and call it harmless.** As `overruns` it counted
exchanges where the previous superframe was clocked a second time, and its own
comment said that was "harmless and expected on an idle link". It was not
harmless: the far end cannot tell a repeat from a fresh superframe, so every
subframe in it was delivered twice. Now a freed slot declares zero payload, so
the same situation sends nothing instead of sending it again, and this is the
count of the wire time that cost.

Captures from before 2026-12-02 read against the old meaning: 58140 of 92135
on the morning of 2026-12-01, when the coprocessor ran at 64 MHz and the
thread could not keep up, every one of which was also a duplicate delivery.
After the core went to 480 MHz it fell to 1 in 5785 - which is the measurement
that made it look harmless, because a fast enough processor hides it rather
than fixing it.

## The longest invalid run

`idle_run_max` is **the longest run of consecutive invalid exchanges this length
has seen**, which is the number `reverts` cannot give on its own.

A revert needs X8H7X_IDLE_LIMIT consecutive failures, so a length that fails
constantly and a length that fails in bursts of one both read as zero reverts
- and on 2026-12-05 the second was mistaken for the first. This says how close
the detector came: a maximum of one says the failures are isolated and the
length is working between them, and a maximum just under the limit says the
detector is being missed rather than not triggered.

Reset with the run itself when the fallback is taken, so it describes the
length currently in force rather than the worst run since boot.

## The outgoing ring

**The outgoing ring**, and it is a ring for the same reason the incoming one is -
plus one the incoming one does not have.

**What two buffers and a flag did.** One set was armed and the other was built
into, swapping when the build was declared complete. If a completion arrived
before the producer had finished, there was nothing new to arm, so **the same
buffer was armed again** - and its bytes went out a second time. The far end has
no way to tell a repeat from a fresh superframe: it parses the subframes and
hands them to the peripherals again. On a byte pipe that is duplicated bytes
in the stream. The count for it was called `overruns` and was documented as
"harmless and expected on an idle link".

**So a freed slot now declares zero payload**, which the protocol allows - a side
with nothing to say still clocks the other side's bytes. Arming it sends an
empty superframe instead of a repeat, and `tx_empty` counts that rather than
pretending a duplicate is nothing.

**The four fields are the mirror of the incoming ring's**, with the two parties
swapped: there the hardware fills and software consumes, here software fills
and the hardware consumes.

```
  tx_fill   the next slot the producer will build into
  tx_send   the oldest built slot not yet armed
  tx_full   how many are built and waiting to be armed
  tx_slot   what is armed NOW, which the engine is reading
```

**The armed slot is never available to the producer**, which is why the free count
is `depth - tx_full - 1` and not `depth - tx_full`. The engine is reading it,
so building into it is the same mistake as receiving into a slot being parsed
- and on this side it would clock out half a superframe whose header describes
the other half.

The depth is the arena divided at the length in force, exactly as on the
incoming side, and the two are independent numbers because the two arenas
are.

**Why depth helps here at all**, since something can always be armed: it is the
producer that gains. With one spare slot the producer can only ever be one
superframe ahead, so every exchange it is late for goes out empty and the
payload waits a whole exchange. With depth it builds ahead, and an exchange
finds something to carry even when the producer was busy. That is the whole of
what fills the return direction.

## The incoming ring's four fields

**The incoming ring.** Four fields, and each one is a different party's view of
the same slots.

`rx_slot` is what the receive engine is armed into, so it is the slot the **next**
completion will have filled. It advances by one per exchange handed up,
whatever the outgoing side does - which is why it is a field of its own and
not the outgoing index. While one index served both engines, an exchange with
nothing new to send left both alone and the engine was re-armed into the slot
just handed to the consumer: the hardware writing one end of a buffer while
the parser read the other.

`rx_take` is the oldest slot the consumer has not taken yet, so the ring
delivers exchanges in the order they arrived.

`rx_filled` is how many are completed and unclaimed. `rx_parsing` is 1 while
the consumer holds one. **The sum is what the engine must not reach:** slots in
use are contiguous and end just before `rx_slot`, so `rx_slot` is free exactly
while that sum is below the depth. That one sentence is the whole safety
argument, and every function in `x8h7_xchg.c` is written to keep it true.

**Why** `rx_parsing` **is counted as in use even though the slot is no longer
filled.** The consumer parses in place rather than copying out, so the slot is
still being read. Dropping it from the count would make the engine free to be
armed into the slot being parsed, which is the exact hazard depth exists to
remove, and the corruption would arrive after the check field was computed and
so be invisible.

## Completing an exchange

`x8h7x_exchange_done`: the peripheral's end-of-transfer interrupt ended an
exchange whose memory-access engine moved `moved` words. That is one word
short of the transferred length, because the check unit sends the last word
from a register.

Returns X8H7X_TAKEN if that was a complete exchange **and** the ring had a free
slot for it, so the caller should publish the slot it just filled and build
the next outgoing superframe; X8H7X_NO_SLOT if it completed with nowhere to
go, which is counted here and must not be published; X8H7X_SHORT if it was
short. In every case `*arm` is filled with what to arm before the next falling
edge, so the transport always has something to do.

**The slot just filled is the caller's** `rx_slot` **as it was before this call**,
which is why the transport reads it first. On X8H7X_TAKEN this call has
advanced it, so reading it afterwards names the slot the next exchange will
fill instead - a one-exchange-late descriptor, which is the kind of mistake
that delivers one exchange's length with another's bytes.

**A short exchange is recovered, not fatal.** The same buffer is re-armed at
offset zero and full length, and the count is what says it happened. The
length is taken from the peripheral's own remaining-frame register rather than
from what was armed: a transport that trusts the armed length hands truncated
data up as a complete superframe, and the protocol layer parses it and acts on
it.

**Safe to call from an interrupt.** It touches only this struct, takes no lock,
allocates nothing, and does not look at the received bytes.

## The accessor rename to words

The transferred length in **words**, and the name `x8h7x_exchange_words` says so.

**It was** `x8h7x_exchange_size` **and that nearly shipped a broken link.** When the
unit changed from bytes to words the fields were renamed but this accessor was
not, so not one of its callers had to be re-read - and four of them went on
treating the result as bytes. Every one was valid arithmetic, so the firmware
compiled and linked clean: the arena was carved a quarter of the size it
needed, and the builder was told it had 60 bytes of region where it had 248.

Renaming it is the guard. A caller that wants bytes now has to say so, and one
that was never re-read does not compile at all.

## Valid and invalid exchanges

Told by the layer above whether an exchange that **completed** carried something
this side could act on.

**It sees only completed exchanges**, which is the limit worth stating here rather
than leaving to be discovered. An earlier version of this comment called it
"the only thing that can distinguish a working link from a stalled one"; that
is false, because a stalled link produces no completion and so never calls
either of these. See the note beside X8H7X_IDLE_LIMIT for what covers that
case.

**Why validity is not decided here.** It means a header that checks out and, when
the check field is on, a check that passes - neither visible to this file,
which sees only how many bytes moved. Under software slave-select management a
mismatched length still moves exactly the armed count, so `moved` is always
the armed length and can never report a mismatch.

`x8h7x_note_invalid` returns 1 if this was the exchange that drove the length
back to the fallback, so the caller can record it once rather than polling for
a change.

## A stopped exchange

**An exchange stopped partway**, which is the strongest evidence the two ends
disagree about the length: the peripheral was armed for one count and the
controller clocked another, so the transfer never finished.

It used to go straight to the fallback with no run and no tolerance, on the
reasoning that a stopped exchange can mean nothing else. During a length
change it means something else: the other end has not followed yet. The two
are the same observation with different causes, and the first cannot be
distinguished from the second except by knowing a change is in progress.

So `x8h7x_note_stopped` forgives a stop while the settling window is open,
spending one of it, and retreats to the fallback once the window is closed or
spent. A length nothing ever answers at still ends up at the fallback - it
just takes the window first.

**Measured** 2026-12-04: this path, not the check field, is what reverted every
commanded length. 119 stalls in 140 exchanges across one switch, each one
retreating immediately, while the window sat open and forgave the 101
failures that went through `x8h7x_note_invalid`.

Returns 1 if this was the stop that drove the length back to the fallback.

## Nothing gates the length

**Nothing gates the length** in `arm_active`, and three attempts to gate it cost
two rungs of a sweep.

The length applies at this arming, two after the command, exactly as it did
before the rings existed. It was briefly held back until both rings were idle,
so that the arena could be re-divided for the new length - and every version
of that was wrong:

- waiting on the incoming ring alone let the length rise while the division
  did not, so the engines were armed for more bytes than a slot holds;

- parking while it waited deadlocked, because the wait needed the outgoing
  ring to drain and draining needs exchanges to complete;

- refusing the producer to force the drain still took several exchanges, and
  **Measured at** 120 MHz the coprocessor's own idle run reached eight invalid
  exchanges first and replaced the staged rise with the fallback - so no
  length above 256 could ever be established. At 480 MHz the same code
  worked, because the apply beat the controller's switch.

**The lesson, and it is about what may depend on what:** the division of the arena
cannot depend on the length in force, because the length is being negotiated
with another processor on a deadline neither end controls. The arena is
divided once, for the largest length the build allows, and never again - see
`x8h7x_rx_depth`.

## Why lengths are whole bursts

`n` **is a word count.** See X8H7X_EXCHANGE_WORDS for why the unit changed and
what it is a count of - the transferred length, which is what both
memory-access engines are programmed with.

The lower bound is the fallback, because a length below it would leave nowhere
to retreat to: the fallback itself would be an increase, and the two sides
would be negotiating upward from a state they entered by failing.

**A whole number of maximum bursts**, which replaces the old multiple-of-four
rule. That rule was the header's - four bytes, and the region is what remains
- and it was a convention: two `if` statements, with a data width of 8 bits
and a byte-wide engine underneath that did not care. Lengths of 1500, 1300 and
260 were accepted on hardware.

This is not a convention. The controller picks its burst size by factorizing
the length it is given, taking the largest count up to 32 that divides it
exactly; a length that is a multiple of 32 words gets the maximum burst and
any other length gets less. Measured three separate ways, a transfer cut into
more bursts costs more time even when it is shorter. And at a 32-bit data
width the part cannot clock a partial word at all, so the word alignment the
old rule only asked for is now a property of the silicon.

## The unreachable no-slot return

**Unreachable by construction**, and kept as the trap that says so.

Bytes can only arrive in a slot the engine was armed into, and the engine is
never armed with no slot free: `arm->park` leaves it idle instead. So a
completion always finds somewhere to put what it received, and the exchange
that would have been dropped never happens on the wire at all.

Reaching the X8H7X_NO_SLOT return would mean the peripheral completed a
transfer this side never armed. **Nothing is published and no index moves**, so
the queue keeps what it holds, in order - the alternative, publishing over a
slot the consumer owns, is the defect this ring was built to remove, and the
corruption would arrive after the check field had already passed over it.

The transport counts this return, and that count is to read zero forever
rather than small: it is a claim about the design, not a measurement of it.
