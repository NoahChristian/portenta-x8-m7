# Notes on `shared/m4route.h`

Design reasoning and history moved out of the source's comments. The source
keeps what each piece does and the constraint that keeps it correct; each
heading here is the name a comment in the source cites.

## Why a verb range

**A range rather than a flag**, so that routing needs nothing beyond the verb byte
the request already carries, and an old host that never asks for these
numbers sees no change at all. The M7's own verbs stay below 0x80; the range
is wide enough that neither side has to renumber to grow.

The M4's verbs are numbered from the base, so its identity is 0x80 - the same
verb as the M7's 0x01, offset into this range.

Included by both cores' firmware and by nothing else, so the two cannot
disagree about where the line is.
