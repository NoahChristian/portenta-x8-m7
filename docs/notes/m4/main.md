# Notes on `m4/src/main.c`

Design reasoning and history moved out of the source's comments. The source
keeps what each piece does and the constraint that keeps it correct; each
heading here is the name a comment in the source cites.

## What this file is

**What this file is.** Wiring, and almost nothing else. Every layer it touches is
already tested on its own and proved to refuse the things it should:

```
  shared/acq.{c,h}        blocks, provenance, the depth-one slot
  shared/acq_synth.c      a source, until a converter exists
  shared/linkframe.{c,h}  self-delimiting frames
  shared/linkverb.{c,h}   the verb table, authorization failing closed
  shared/whoami_app.{c,h} identity, and the refusal when asked for a major
                          this build does not speak
```

So the useful question about this file is not whether the pieces work - that
is settled by tests/linkframe under emulation - but whether they are connected
in the right order. The two places that could go wrong are both marked in the
source: where time comes from, and which side of the slot the stateful work
happens on.

**Time comes from one place.** Every timestamp and every interval in a block is
read from `k_uptime_ticks()` converted to microseconds. Mixing two clocks -
one for the block start and another for its end - would produce an interval
that is the difference of two unrelated counters, which is a wrong number that
looks reasonable.

**Stateful work happens before the slot, never after it.** The slot overwrites, so
anything downstream of it sees an irregular subset of blocks. A filter or an
integrator placed there would change its own time constant whenever a block
was dropped and report a confident wrong answer. Results cross; state does
not.
