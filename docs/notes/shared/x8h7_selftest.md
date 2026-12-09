# Notes on `shared/x8h7_selftest.c`

Design reasoning and history moved out of the source's comments. The source
keeps what each piece does and the constraint that keeps it correct; each
heading here is the name a comment in the source cites.

## The selftest exchange size

The exchange size these cases build against, `SELFTEST_FRAME`.

**Not** X8H7_MAX_SUPERFRAME, which became the build's absolute **ceiling** when the
length was made negotiable, and is not a length the link ever runs at. Sizing
these buffers from it put about 131 KB of statics into a test binary that runs
on a simulated Cortex-M, to exercise arithmetic that is identical at every
length. The default is a length the link does use, so a failure here is a
failure at a real size.

**And not the boot default either, which it used to be.** The boot length is now
the fallback, 256 bytes, so that every path which loses synchronization lands
in one place. Inheriting it here would have made these buffers 320 bytes, and
the size this suite builds against would then move whenever that
configuration choice moved - silently, since the cases do not name a length. A
suite whose coverage follows a configuration constant is one nobody can read a
result from, so the length is named here: still a length the link really runs
at, and the one every result recorded from this suite was taken at.

Five cases in this file fail at either length, and they failed before this
constant was touched. They are the stale ceiling checks on the open list, not
a consequence of the length.

## The oversize-header case

**Must reject:** a length past what this build will accept, even though the check
field is correct and the protocol's own `size` field can express it.

**This case used to name** X8H7_DOC_MAX **and had stopped testing anything.** It was
written when the build's maximum was 1024, below the document's 2048, so the
document's own maximum was the shortest length this build would truncate. The
ceiling later rose to 65532 and 2048 became an ordinary legal length - so the
case asserted a rejection that correct code no longer performs, and the seven
failures it caused sat unnoticed because nothing had run this harness since.
Written against the limit rather than against a constant that happened to
exceed it, it follows the limit instead.

**Against the region cap, not the transferred ceiling.** This field declares the
payload region, and the ceiling is now 65536 - above what a 16-bit field can
hold - so `ceiling + 1` wrapped to 1 here and this case declared a one-byte
superframe and asserted that a correct parser rejected it. The band that is
both expressible and illegal is the one just above the region cap: 65529
through 65535 against a cap of 65528.
