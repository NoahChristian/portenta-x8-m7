# Notes on `shared/linkstatus.h`

Design reasoning and history moved out of the source's comments. The source
keeps what each piece does and the constraint that keeps it correct; each
heading here is the name a comment in the source cites.

## Why the status is text

The problem this solves is that neither end of this link announces a restart
and neither end looks for one. Every reflash, module reload and silent revert
leaves the other end reasoning about an image that no longer exists, and it
has cost this project a day more than once: Linux holding a negotiated
exchange length and a half-finished handoff from a coprocessor that had been
replaced underneath it.

Text, not a struct, and that is the whole design. A reader skips a key it
does not know, and a key that is absent means this end does not report that -
so a field can be added at either end without the other being rebuilt. The
alternative is a versioned binary layout with a table of sentinel values
meaning things, kept in step across two repositories under two licenses,
which is the arrangement that has to be got right twice every time it changes.

It costs about a hundred bytes once per restart. That is why a format this
verbose is affordable on a transport where the rest of the code counts
microseconds: the package is not in any loop. Anything that needs to be read
per exchange does not belong here.

What it is not:

- It is not `whoami`. That is an application verb inside the frame layer, and
  the Linux driver has no frame parser - it dispatches subframes to peripheral
  hooks. Reading `whoami` to configure the transport would mean userspace
  reading an application verb and writing a transport parameter back down,
  which is the application telling the transport how to behave.
- It is not a request. Nothing here asks the far end to change anything. One
  side says what it is; the other adapts or does not.
