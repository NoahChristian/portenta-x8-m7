# Notes on `shared/acq_synth.c`

Design reasoning and history moved out of the source's comments. The source
keeps what each piece does and the constraint that keeps it correct; each
heading here is the name a comment in the source cites.

## Not a stopgap

**Why a synthetic source is not a stopgap.** It exists so everything above the
seam can be exercised before a converter is built, which is why it is here
now. But it keeps earning its place afterwards, for two reasons a real
converter cannot provide:

- **A known answer.** The signal is a triangle with an exact closed form, so a
  consumer's arithmetic can be checked against what the result must be rather
  than against what it produced last time. A real front end gives you numbers
  nobody can independently confirm.

- **The awkward path, by default.** It injects a reconstructed sample set at a
  configurable rate, so the represented-not-skipped path is traveled on every
  run. A real converter produces gaps only when something is wrong, which
  means the code handling them is never exercised until the day it matters.

A triangle rather than a sine on purpose: no floating point, no table, and the
value at any index can be checked by hand.
