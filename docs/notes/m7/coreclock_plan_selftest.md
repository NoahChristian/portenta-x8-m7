# Notes on `m7/src/coreclock_plan_selftest.c`

Design reasoning and history moved out of the source's comments. The source
keeps what each piece does and the constraint that keeps it correct; each
heading here is the name a comment in the source cites.

## What these cases are evidence about

**What these are evidence about**, stated because a passing selftest has been
mistaken for a working transport in this tree before. They test the
arithmetic: which divider reaches a rate, which rates are refused, and which
bus clock the flash wait states have to cover. They say nothing about whether
the loop re-locks, whether the part survives the transition, or whether the
link keeps running across it. Those need the board.
