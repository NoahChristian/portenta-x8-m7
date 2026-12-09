# Notes on the firmware's source

The reasoning and history behind the firmware, moved out of its comments on
2026-12-08 so the code can be read. One file per source, mirroring the tree:
`m7/src/x8h7_slave.c` has `docs/notes/m7/x8h7_slave.md`, and a header and its
source share one file.

A comment in the source keeps what the code does and the constraint that keeps
it correct, and ends with the section to read:

```
See docs/notes/m7/x8h7_slave.md, "<Heading>".
```

The text was moved, not rewritten: dates, measurements and register names are
as the comments had them, and the house voice's capitalized lead-ins are in
bold. `tools/commentcheck.py` keeps it this way. It refuses a comment block
over 20 lines in `m7/`, `m4/` or `shared/`, and a pointer whose file or
heading does not exist, and `tools/selftests.py` runs it.
