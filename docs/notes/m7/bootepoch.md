# Notes on `m7/src/bootepoch.h`

Design reasoning and history moved out of the source's comments. The source
keeps what each piece does and the constraint that keeps it correct; each
heading here is the name a comment in the source cites.

## Where the count is kept

The transport's status package needs a number that changes when this end
restarts and at no other time, so that the far end can tell "everything I
cached about you is void" from "something about you moved". A counter was
chosen over a random per-session value because the count itself has
diagnostic worth here: an end that restarted four times in a day is a
different problem from one that restarted once, and that distinction has been
wanted on most days of this project.

Where it is kept, and why not the obvious places:

- The backup registers in the real-time clock block. Thirty-two 32-bit
  registers in the backup domain, reset only by a backup domain reset or by
  that domain losing power - not by a system reset, a watchdog, or the reset
  the application processor asserts to reflash this core, which is the case
  that matters.

- Not main memory, because a reset clears it. This was established the
  expensive way on the other processor in this system - a persistent store was
  built, installed and registered there, and kept nothing across a reset at
  two addresses far apart, because the reset re-initializes the memory
  controller from scratch.

- Not internal flash, because that is one erase cycle per boot of a part with
  a finite number of them, to store a number that is allowed to restart.

- Not the backup static memory in the same domain, which would also work and
  is what Zephyr's own sample for this silicon uses. Its driver spins on a
  hardware ready flag while enabling the backup regulator, during kernel
  initialization, in an image with no console: if that flag never came up the
  board would be dead with nothing to read. The backup registers need no
  regulator, so that wait does not exist. Four bytes is all this needs.

What it honestly cannot do: survive the board losing power. The backup domain
is retained from the backup supply pin, which is not wired to a cell on this
carrier, so a power cycle takes the count with it. That is reported rather
than hidden - see `bootepoch_kept` - and it is not a gap in the mechanism,
because a power cycle takes the application processor's cached state too.

## The wedge this reason names

`BOOTEPOCH_REASON_WEDGE`. **The fault this names**, measured 2026-12-04: returning
from the longest exchange to the fallback left this side armed for 16383
words while the controller clocked 64. Nothing completes, so no completion
arrives to arm the next exchange, and neither end's recovery can advance
because advancing it needs an exchange to finish. The cure was a person
reflashing the part, which is the outcome every reason code here exists to
retire.
