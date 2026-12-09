# Notes on `shared/linkverb.h`

Design reasoning and history moved out of the source's comments. The source
keeps what each piece does and the constraint that keeps it correct; each
heading here is the name a comment in the source cites.

## Why verbs are a table

**A table, not a chain of comparisons**, and the authorization requirement is
declared **in the same place** as the verb. That is the structural answer to a
defect this bench has shipped twice: when registration is written
individually, per call site, the one that forgets the check is the one written
individually. Here a verb cannot be added without its requirement being
stated, because they are fields of the same row.

**What rides on what.** Frames come from linkframe, which has already proved the
bytes are intact and the boundaries are right. This layer only decides what a
verified frame **means.** Keeping those apart is why the framing could be tested
to destruction without knowing a single verb.

**The request and reply shape**

```
request   frame type LINKV_T_REQUEST
          payload: verb(1) seq(1) args...
reply     frame type LINKV_T_REPLY
          payload: verb(1) seq(1) status(1) data...
```

The sequence byte is echoed, not interpreted. A caller that wants to match
replies to requests can; one that does not can ignore it. It is one byte and
it costs nothing, whereas adding it later would be a format change.

**Status is a sentence where it can be.** A refusal carries a reason in its data,
because "refused" alone sends the next reader to the source code.
