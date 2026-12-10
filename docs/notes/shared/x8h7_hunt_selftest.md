# Notes on `shared/x8h7_hunt_selftest.c`

Design reasoning moved out of the source's comments. Each heading here is
the name a comment in the source cites.

## What this adds

`x8h7x_selftest` drives the hunt between formats S and P through
`x8h7x_note_valid` and `x8h7x_note_invalid` directly, and `x8h7_selftest`
tests the format S validity rules on single frames. Neither joins the two.
This file does: a peer sends whole exchanges, each is judged in the format
this side had armed for it, and the verdict feeds the hunt. The cases are
the ones `docs/STOCK_STARTUP.md` names:

- each format's frames pass in their own format and fail in the other,
  the stock driver's all-zero idle frame included, and noise fails in both;
- the hunt from S to P and from P to S, at the exchange the boundary rule
  predicts, with no length revert;
- a peer that changes format, as the host driver's `stock_format` switch
  makes it, followed after one run each time;
- sporadic errors, one exchange in four, which must not switch the format;
- noise, under which the format must keep switching without stalling or
  delivering anything, and recovery from noise to either format.

Not covered: the M7 thread's bookkeeping around the verdict, the solicit
budget that asks for exchanges while the format is in doubt, and the
counters. Those live in `m7/src/x8h7_slave_thread.c` and run only on the
part.

## The bytes on the wire are the reference

Format S clocks 8-bit words, so memory holds the wire's order. Format P
clocks 32-bit words most significant byte first into little-endian memory,
so each word lands reversed. Its check word is CRC-32/MPEG-2 over the 63
words before it; fed most significant byte first, that is the CRC of the
wire bytes in order. `tools/linkcheck.py` derives the same convention from
both ends' code, and the test pins its CRC to the published check value
before using it.

## The declared size of 85

A header read in the other format still agrees with its check, because the
check is the size exclusive-or 0x5555, and 0x5555 reads the same with its
bytes swapped. The size reads swapped too, and among sizes up to the stock
cap of 248 only 85 still fits under the cap after the swap. So the peers
declare every size from 4 to 248, and the frames declaring 85 are the ones
only the rest of the judgment can refuse: the check word in format P, and
the subframe walk in format S.

Planted faults, each in a copy of `shared/`, on 2026-12-10:

| Fault | Result |
|---|---|
| format P check word ignored | fails: a format S exchange passes in format P |
| a format is never staged | fails, 70 cases |
| a valid exchange does not end the run | fails, 21 cases |
| the stock tail check and the walk both off | fails: a format P exchange passes in format S |
| the stock tail check alone off | passes: the walk already refuses every format P frame these peers send. `x8h7_selftest` tests the tail rule directly |
| the run not cleared where a switch comes into force | passes: the fallback call has already cleared it, so the two are the same program |

## The thread's lag

The completion handler arms the next exchange before the thread judges the
last one. A switch staged by the judgment of exchange k therefore comes into
force at the completion of exchange k + 1 + lag, and the exchanges clocked
in the old format meanwhile are judged after the switch. Their failures
land on the new format's run: lag + 1 of them.

So the hunt settles while lag + 1 is under the run limit of 8, which is lags
0 to 6, and the test shows it failing to settle at 7 and 8. That is the
prediction the test was written against, and it held on the first run.

The firmware carves at most `X8H7X_RX_DEPTH_WANT` slots, 4
(`rx_carve_plan` in `m7/src/x8h7_slave_priv.h`), and the thread cannot fall
further behind than the ring is deep. The test checks that the ring depth
plus one stays under the run limit, so raising one or lowering the other
until they meet fails here instead of on a board.

## The rate under noise

The run counts judgments, not exchanges in one format: each run is the
exchanges carried over from the last format plus the rest from this one. So
a switch follows every 8 failures whatever the lag: 249 switches in 2000
exchanges at every lag from 0 to 6.
