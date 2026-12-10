#!/usr/bin/env python3
"""Assert that the two ends of the link agree on the constants that pair them.

WHY THIS EXISTS. The negotiated exchange length is recoverable only because
both ends, having lost each other, independently choose the SAME fallback and
so meet again. That is the invariant the whole scheme rests on - and the two
values live in different trees with no shared header: one in the coprocessor
firmware, one in the host's kernel module. Nothing
compiled either of them together, so nothing would have noticed them drifting
apart, and the symptom of drift is a link that cannot recover from the one
failure the design exists to recover from.

The boot default has no recovery at all. At boot neither end has anything to
fall back FROM, so if the defaults disagree the link is mismatched from its
first exchange and reverting cannot converge it: both ends are already where
reverting would send them.

WHAT IT DOES NOT DO. It compares the text of two declarations, so it proves
the sources agree; it cannot prove the running image and the loaded module
agree, which is what `wire` and the module parameters report at runtime. A
clean result here is a statement about the tree.

    python tools/linkpair.py            check, exit 1 on any disagreement
    python tools/linkpair.py --selftest prove the parser rejects a planted
                                        disagreement, so a clean result is
                                        evidence rather than a tautology
"""

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# The coprocessor firmware's half.
FW_XCHG = ROOT / "shared" / "x8h7_xchg.h"
FW_WIRE = ROOT / "shared" / "x8h7.h"

FW_SLAVE = ROOT / "m7" / "src" / "x8h7_slave.c"

# THE LINE THAT ACTUALLY LOADS THE MODULE, which is a third place the boot
# state is declared and the only one that takes effect on a real boot. The
# driver's compiled-in default is what applies when this file names nothing,
# so a module built from one tree and a drop-in written for another disagree
# with no symptom until a reboot.
DRV_PARAMS = ROOT / "tools" / "x8h7-params.conf"

# The application processor's half: this project's own link module. Until
# 2026-12-08 it was read out of the vendor driver's patch series, which is why
# the parsers below still tolerate a leading `+` on a line.
DRV_DIR = ROOT / "kernel" / "x8h7_host"
DRV_SOURCES = (DRV_DIR / "x8h7_drv.c", DRV_DIR / "x8h7_core.h")


def drv_text():
    """The link module's source and its header, as one text."""
    return "\n".join(p.read_text(encoding="utf-8") for p in DRV_SOURCES)


def define(text, name):
    """The integer a `#define <name> <value>` gives, or None.

    Tolerates a `u` suffix, surrounding parentheses and added-line markers in
    a patch, because the driver's constants are read out of a diff - and a
    value derived from other constants, because the shared header stopped
    repeating numbers and started deriving them. `resolve` does all of that;
    this name is kept because the pairs below read better with it.
    """
    return resolve(text, name)


def initializer(text, name):
    """The integer a `static ... <name> = <value>;` gives, or None.

    The value may be a symbol rather than a literal, which is the point of
    patch 0021: the boot length is written as the fallback constant so the
    two cannot drift apart by editing one of them. A symbol is resolved
    through `define` in the same text.
    """
    pat = re.compile(
        r"^\+?\s*static\s+[\w\s]*\b" + re.escape(name) + r"\s*=\s*(\w+)\s*;",
        re.MULTILINE,
    )
    m = pat.search(text)
    if not m:
        return None
    value = m.group(1)
    if value.isdigit():
        return int(value)
    return define(text, value)


def datawidth(slave_text):
    """The data width the coprocessor's peripheral is set to clock, in bits.

    Read from the call rather than from a constant, because the call is what
    takes effect. A constant naming a width the peripheral is never set to
    would pair agreeably with the host and clock something else.
    """
    return _width_in(slave_text, "void program_peripheral(")


def stock_datawidth(slave_text):
    """The width format S programs, in bits: the first call in
    `apply_format`, whose first branch is format S. See
    docs/STOCK_STARTUP.md.
    """
    return _width_in(slave_text, "static void apply_format(")


def _width_in(slave_text, start_marker):
    """The first data width set after `start_marker`, or None.

    READ FROM ONE FUNCTION, not the file. Format P's width is programmed in
    `program_peripheral` and format S's in `apply_format`, so the first call
    in the file says nothing about which state it belongs to.
    """
    pat = re.compile(r"LL_SPI_SetDataWidth\s*\([^,]+,\s*"
                     r"LL_SPI_DATAWIDTH_(\d+)BIT\s*\)")
    start = slave_text.find(start_marker)
    if start < 0:
        return None
    m = pat.search(slave_text, start)
    return int(m.group(1)) if m else None


def insmod_arg(conf_text, name):
    """The integer `name=<value>` on the drop-in's `insmod` line, or None.

    Read from the line that loads the module rather than from a comment about
    it. Only a line that is actually an `insmod` counts, so a value mentioned
    in the surrounding prose - and that file is mostly prose - cannot satisfy
    this.
    """
    for line in conf_text.splitlines():
        if "insmod" not in line or line.lstrip().startswith("#"):
            continue
        m = re.search(r"\b" + re.escape(name) + r"=(\d+)\b", line)
        if m:
            return int(m.group(1))
    return None


def host_region(drv_text, length):
    """What the driver leaves the superframe, in bytes, at `length`.

    Read out of the patch's own `X8H7_REGION_BYTES(exch)` macro rather than
    recomputed here, so this reports what the module will do and not what
    this file believes it should.

    WHY IT IS READ AT ALL. The same quantity is computed at the other end by
    a different route - see `co_region` - and the two drifted apart the day
    the check field moved inside the transferred length. Three sites in the
    driver subtracted the four-byte header and nothing else, which was right
    while the check rode outside the length, and none of them followed it
    inside. The driver then built superframes three bytes past what the
    coprocessor accepts; the coprocessor refuses an oversize superframe whole
    rather than clamping it, so every subframe in it is lost and the link
    exchanges its bytes while delivering no payload.
    """
    pat = re.compile(r"^\+?\s*#\s*define\s+X8H7_REGION_BYTES\s*\(\s*(\w+)\s*\)"
                     r"\s*\\?\s*\n?\+?\s*(.+)$", re.MULTILINE)
    m = pat.search(drv_text)
    if not m:
        return None
    param, body = m.group(1), m.group(2).strip()
    body = re.sub(r"\(\s*unsigned\s+int\s*\)", "", body)
    body = re.sub(r"\b" + re.escape(param) + r"\b", str(length), body)
    return evaluate(drv_text, body, 8)


def co_region(wire_text, length):
    """What the coprocessor leaves the superframe, in bytes, at `length`.

    BY ITS OWN ROUTE, which is the whole value of comparing the two. This end
    never subtracts the check word: its peripheral appends the field out of a
    register and the transfer-size count it is armed with already excludes
    that word, so the region is the armed word count times the word size,
    less the header. The host end has no such register and has to subtract
    the word explicitly.

    Two different derivations of one number is what makes the comparison
    able to fail. Recomputing the host's formula here would agree with itself
    whatever either end does.
    """
    word = resolve(wire_text, "X8H7_WORD_BYTES")
    hdr = resolve(wire_text, "X8H7_HDR_BYTES")
    if not word or hdr is None or length % word:
        return None
    armed = length // word - 1
    return armed * word - hdr


def bits_per_word(text):
    """The width the controller is told to clock, in bits.

    ABSENT MEANS 8, and that is a reading rather than a default this tool
    invents: the serial peripheral interface core treats an unset
    `bits_per_word` as 8, so a driver that sets nothing clocks 8-bit words.
    Returning None instead would report the host side as unknown and refuse
    every flash, which is how a gate gets switched off.
    """
    pat = re.compile(r"^\+?\s*(?:t\.)?bits_per_word\s*=\s*(\d+)\s*;",
                     re.MULTILINE)
    m = pat.search(text)
    return int(m.group(1)) if m else 8


def evaluate(text, expr, depth):
    """A constant expression's value, for the few forms this tree uses.

    WHY THIS EXISTS. The shared header stopped repeating numbers and started
    deriving them - the fallback length is `(X8H7_FALLBACK_BYTES /
    X8H7_WORD_BYTES)`, the check width is `X8H7_WORD_BYTES` - which is better
    engineering and made this checker report two constants it could not parse
    as ABSENT. A gate that reports a present constant missing is the
    false-alarm failure that gets gates switched off, and the fix belongs here
    rather than in the tree: asking the header to repeat numbers so a parser
    stays simple is the wrong trade.

    Deliberately not a general expression evaluator. It handles a name, a
    decimal literal with an optional `u`, and binary operators between those,
    with parentheses. Anything else returns None, which reports as not found
    rather than as a wrong number - a parser that guesses is worse here than
    one that declines.

    IT DID GUESS, AND IT RETURNED A WRONG NUMBER. Found 2026-12-04. The split
    was `re.fullmatch(r"(.+?)\\s*([-+*/])\\s*(.+)")`, non-greedy on the left,
    so it broke at the FIRST operator and nested everything after it to the
    right: `a - b - c` was read as `a - (b - c)`. With two subtractions of
    equal value that is `a`, exactly. The first expression in this tree to
    have two - the driver's superframe region, `exch - X8H7_HDR_BYTES -
    X8H7_CRC_BYTES`, where both terms are 4 - therefore evaluated to the
    length itself: 256 instead of 248. The pair reporting on it printed
    "coprocessor 248 host 256 DIFFER", which was the right verdict reached
    through a wrong host figure, and had the two terms differed it would have
    printed a plausible number instead.

    So the split is now on the LAST operator at the top level, which is what
    makes subtraction and division left-associative, and the two precedence
    levels are tried in order so `a - b * c` groups the multiply first.
    """
    expr = expr.strip()
    while expr.startswith("(") and expr.endswith(")"):
        inner = expr[1:-1]
        # Only strip a pair that actually wraps the whole expression. In
        # `(a) - (b)` the outer characters are parentheses and are not a
        # pair, and stripping them leaves `a) - (b`.
        depth_scan = 0
        wraps = True
        for i, ch in enumerate(inner):
            if ch == "(":
                depth_scan += 1
            elif ch == ")":
                depth_scan -= 1
                if depth_scan < 0:
                    wraps = False
                    break
        if not wraps or depth_scan != 0:
            break
        expr = inner.strip()

    # The last top-level operator, lowest precedence first, so the left side
    # is the longer one and the grouping is left to right.
    for ops in ("+-", "*/"):
        level = 0
        cut = -1
        for i, ch in enumerate(expr):
            if ch == "(":
                level += 1
            elif ch == ")":
                level -= 1
            elif level == 0 and ch in ops and i > 0:
                cut = i
        if cut > 0:
            left = evaluate(text, expr[:cut], depth - 1)
            right = evaluate(text, expr[cut + 1:], depth - 1)
            if left is None or right is None:
                return None
            op = expr[cut]
            if op == "/":
                if right == 0:
                    return None
                return left // right
            if op == "*":
                return left * right
            if op == "-":
                return left - right
            return left + right

    m = re.fullmatch(r"(\d+)[uU]?", expr)
    if m:
        return int(m.group(1))
    if re.fullmatch(r"\w+", expr):
        return resolve(text, expr, depth - 1)
    return None


def resolve(text, name, depth=8):
    """The integer `name` reaches, following aliases rather than one hop.

    FOLLOWING ONE HOP WAS A DEFECT AND IT REPORTED AS A MISSING CONSTANT.
    Each of these used to resolve exactly one alias, which was enough while
    the boot length was `X8H7_SUPERFRAME_ONE_FRAME`. Naming the fallback
    state put a second name in the way - the boot length is the fallback
    length, which is the stock driver length - and the resolver then returned
    nothing and the gate reported the constant absent. A constant that exists
    and is reported missing is the kind of false alarm that gets a gate
    switched off, and the chain is only going to get longer.

    `depth` bounds it, so a `#define A B` / `#define B A` pair stops rather
    than recursing until the interpreter gives up.
    """
    if depth <= 0:
        return None

    # THE WHOLE DEFINITION, NOT THE FIRST WORD OF IT, so a derived constant
    # reaches `evaluate` instead of being read as the name of its first
    # operand. `(A / B)` used to match as `A` and resolve to A's value, which
    # is a wrong number rather than a refusal - the one outcome a checker
    # must never produce.
    pat = re.compile(r"^\+?[ \t]*#[ \t]*define[ \t]+" + re.escape(name) +
                     r"[ \t]+(.+?)[ \t]*(?:/\*.*)?$", re.MULTILINE)
    m = pat.search(text)
    if not m:
        return None
    body = m.group(1).strip()
    # A CONTINUATION IS JOINED NOW, where this used to decline it.
    #
    # The comment here said the tree only continues a definition for text and
    # never for a number worth comparing. That stopped being true the day
    # `X8H7_MAX_DECLARED` became the ceiling less the header less the check
    # word, which does not fit a line - and declining it reported a constant
    # that exists as absent, which is the false-alarm failure that gets a
    # gate switched off.
    #
    # Only the continuation lines of this definition are taken, and the join
    # stops at the first line that does not end in a backslash, so a run of
    # unrelated definitions below cannot be swallowed.
    if body.endswith("\\"):
        # THE LEADING NEWLINE IS STRIPPED FIRST. The match ends at the end of
        # its own line, so without this the first element of `splitlines` is
        # the empty string before that newline - which joins nothing, clears
        # the backslash, and loses the continuation it came here to read.
        tail = text[m.end():].lstrip("\r\n")
        for line in tail.splitlines():
            body = body[:-1] + " " + line.strip().lstrip("+").strip()
            if not body.endswith("\\"):
                break
        body = body.strip()
        if body.endswith("\\"):
            return None
    if not re.fullmatch(r"[\w\s()+\-*/]+", body):
        return None
    return evaluate(text, body, depth)




def resolve_default(wire_text):
    """The length in force at boot, however many names it is given."""
    return resolve(wire_text, "X8H7_DEFAULT_SUPERFRAME")


def resolve_ceiling(wire_text):
    """The absolute bound, however many names it is given."""
    return resolve(wire_text, "X8H7_MAX_SUPERFRAME")


def gather(xchg_text, wire_text, drv_text, slave_text=""):
    """Every pair, as (label, coprocessor value, host value, why it matters)."""
    # BOTH FIRMWARE HEADERS AS ONE TEXT FOR THE COPROCESSOR SIDE, because its
    # constants are now derived ACROSS files: the exchange layer's fallback is
    # the wire header's fallback divided by the word size. Resolving against
    # one file reported a constant that exists as absent.
    fw_text = xchg_text + "\n" + wire_text
    return [
        (
            # NORMALIZED TO BYTES, because the two ends count in different
            # units now and comparing them raw reported 64 against 256 as a
            # disagreement when they are the same length. The coprocessor
            # counts words, because that is what its engines are programmed
            # with and what a 16-bit field can still hold at a 65536-byte
            # ceiling; the controller's module parameter is named
            # `exchange_bytes` and holds bytes, which is a published
            # interface. Bytes is the common unit, and the label says so.
            "fallback, bytes",
            (define(fw_text, "X8H7X_EXCHANGE_FALLBACK") or 0)
            * (resolve(wire_text, "X8H7_WORD_BYTES") or 0) or None,
            define(drv_text, "X8H7_EXCHANGE_FALLBACK"),
            "the length both ends retreat to; if they differ they retreat "
            "past each other and never meet",
        ),
        (
            "idle limit",
            define(xchg_text, "X8H7X_IDLE_LIMIT"),
            define(drv_text, "X8H7_IDLE_LIMIT"),
            "how many invalid exchanges each end tolerates; a large "
            "difference makes one end revert while the other is still "
            "waiting, so they trade places instead of converging",
        ),
        (
            "boot default",
            resolve_default(wire_text),
            initializer(drv_text, "exchange_bytes"),
            "the length in force before anything is commanded; a "
            "disagreement here is mismatched from the first exchange, with "
            "nothing to fall back FROM",
        ),
        (
            "ceiling",
            resolve_ceiling(wire_text),
            define(drv_text, "X8H7_BUF_SIZE"),
            "the largest length either end can be commanded to; if the host "
            "ceiling is higher it can command a length the coprocessor "
            "refuses, and the refusal is only visible in a counter",
        ),
        (
            "fallback clock",
            define(wire_text, "X8H7_FALLBACK_HZ"),
            define(drv_text, "X8H7_FALLBACK_HZ"),
            "the rate the link retreats to; the controller owns the clock, "
            "so a disagreement means it drives a rate the coprocessor was "
            "not built to service at its core clock, and the framer then "
            "resyncs continuously while no verb completes",
        ),
        (
            "check width",
            define(wire_text, "X8H7_CHECK_BYTES"),
            define(drv_text, "X8H7_CRC_BYTES"),
            "how many bytes ride past the payload on every exchange; if "
            "they differ the two ends disagree about where the payload ends "
            "and every check fails on correct data",
        ),
        (
            "data width",
            datawidth(slave_text),
            bits_per_word(drv_text),
            "the width the peripheral clocks; at the same length and the "
            "same rate two ends with different widths read different frames "
            "out of the same wire",
        ),
        (
            # THE PAIR THAT WAS MISSING WHEN IT WAS NEEDED, added 2026-12-04.
            # Every pair above agreed while the two ends disagreed about how
            # much of an exchange a superframe may occupy: this end left 248
            # bytes at the fallback and the host filled 251. The host built
            # it, this end refused it whole, and the link would have run
            # every point of every sweep exchanging bytes and delivering no
            # payload. Caught by walking the two formulas on the host, which
            # is what this pair now does on every run.
            "superframe region at the fallback, bytes",
            co_region(wire_text, resolve_fallback(wire_text) or 0),
            host_region(drv_text, define(drv_text,
                                        "X8H7_EXCHANGE_FALLBACK") or 0),
            "how much of one exchange the superframe may use. The two ends "
            "reach it differently - this end's engine count already excludes "
            "the check word while the host has to subtract it - so a "
            "disagreement here is a superframe one end builds and the other "
            "discards entire, with every subframe in it lost and only an "
            "oversize counter to say so",
        ),
    ]


def relations(xchg_text, wire_text, drv_text, slave_text="", conf_text=""):
    """The fallback state's own consistency, within each tree.

    THE HOLE THE PAIRS ALONE LEFT. Every pair above can agree across the two
    trees while the link still has two meeting points, because `fallback` and
    `boot default` were two different numbers that each agreed with their
    counterpart. 256 and 1024 both paired cleanly, and a coprocessor reset
    then brought one end up where the other was not.

    So these are not host-against-coprocessor; they are the fallback state
    against the state each end actually starts in. Returned in the same shape
    as the pairs so one reporter prints both.
    """
    return [
        (
            "coprocessor boot is the fallback",
            resolve_default(wire_text),
            resolve_fallback(wire_text),
            "the length the coprocessor arms at boot and after a reset must "
            "be the length it retreats to; if they differ a reset lands it "
            "somewhere the other end will not be, and nothing recovers that "
            "because reverting sends each end where it already is",
        ),
        (
            "host boot is the fallback",
            initializer(drv_text, "exchange_bytes"),
            define(drv_text, "X8H7_EXCHANGE_FALLBACK"),
            "the length the driver holds at load must be the length it "
            "reverts to, for the same reason, and a module reload is the "
            "host-side equivalent of the coprocessor reset",
        ),
        (
            "the fallback is a whole number of maximum bursts",
            (resolve(xchg_text + "\n" + wire_text, "X8H7X_EXCHANGE_FALLBACK")
             or 0) % (resolve(wire_text, "X8H7_BURST_WORDS") or 1),
            0,
            "the fallback is the length the link retreats to, so it is the "
            "one length that must always get the controller's maximum burst; "
            "a fallback that is not a whole number of bursts makes the "
            "recovery state the slowest length on the table. This replaced a "
            "comparison of the exchange layer's fallback against the wire "
            "header's, which became true by construction when the first was "
            "derived from the second - and a check that cannot fail is not a "
            "check",
        ),
        (
            "coprocessor width is the fallback width",
            datawidth(slave_text),
            define(wire_text, "X8H7_FALLBACK_DATAWIDTH"),
            "the width the peripheral is actually set to clock must be the "
            "width the fallback declares, or the declared fallback state is "
            "not the state the part comes up in",
        ),
        (
            "format S width is the stock driver's",
            stock_datawidth(slave_text),
            8,
            "the stock driver sets no bits_per_word, so it clocks 8-bit "
            "words; format S exists to meet it, so a different width there "
            "answers nothing the stock image sends (docs/STOCK_STARTUP.md)",
        ),
        (
            "format S length is the fallback length",
            resolve(wire_text, "X8H7_STOCK_BYTES"),
            resolve_fallback(wire_text),
            "the two formats share one length, which is what lets the format "
            "hunt while the length stays put: at equal lengths every "
            "exchange completes in either format and can be judged",
        ),
        (
            "boot argument length is the fallback",
            insmod_arg(conf_text, "exchange_bytes"),
            resolve_fallback(wire_text),
            "the length on the drop-in's `insmod` line is what the module "
            "really boots with; leaving it out boots whatever the installed "
            "build compiled in, which is how flashing one half alone leaves "
            "the two ends at different lengths after a reboot",
        ),
        (
            "boot argument clock is the fallback",
            insmod_arg(conf_text, "link_hz"),
            define(wire_text, "X8H7_FALLBACK_HZ"),
            "and the rate it boots at, for the same reason: the fallback is "
            "a length and a format and a clock, so booting at the fallback "
            "length on another rate is still not the fallback state",
        ),
    ]


def resolve_fallback(wire_text):
    """The fallback length, however many names it is given."""
    return resolve(wire_text, "X8H7_FALLBACK_BYTES")


def report(pairs, left="coprocessor", right="host", verbose=True):
    """Print one line per pair, zeros included, and return the failure count.

    EVERY PAIR IS PRINTED, matching the one it agreed with. A checker that
    prints only its complaints cannot be told apart from a checker that did
    not run.

    The two side names are arguments because the same reporter prints the
    cross-tree pairs and the within-tree relations, and calling a relation's
    two halves "coprocessor" and "host" would describe neither.
    """
    bad = 0
    width = max(len(p[0]) for p in pairs)
    for label, fw, drv, why in pairs:
        if fw is None or drv is None:
            missing = left if fw is None else right
            if verbose:
                print(f"  {label:<{width}}  NOT FOUND on the {missing} side")
                print(f"    {why}")
            bad += 1
        elif fw != drv:
            if verbose:
                print(f"  {label:<{width}}  {left} {fw}  "
                      f"{right} {drv}  DIFFER")
                print(f"    {why}")
            bad += 1
        else:
            if verbose:
                print(f"  {label:<{width}}  {fw}  agreed")
    return bad


def selftest():
    """Prove the comparison fires, by planting a disagreement in memory.

    A list-based or text-based check is evidence only about what it was given,
    so a clean run is worth no more than a demonstration that a dirty run is
    refused.
    """
    xchg = FW_XCHG.read_text(encoding="utf-8")
    wire = FW_WIRE.read_text(encoding="utf-8")
    slave = FW_SLAVE.read_text(encoding="utf-8")
    conf = DRV_PARAMS.read_text(encoding="utf-8")
    drv = drv_text()

    state = {"cases": 0, "fails": 0}

    def check(label, texts):
        """Count a planted disagreement that must be refused.

        `texts` is the four sources with one of them damaged. The damage has
        to be visible to the parser, so a plant that changed nothing is
        reported as a failure of this test rather than quietly passing - a
        plant that missed proves nothing and looks exactly like a plant that
        was caught.
        """
        state["cases"] += 1
        # A CASE THAT DOES NOT TOUCH THE DROP-IN OMITS IT, so each plant below
        # names only the file it damages and the rest read as they really are.
        if len(texts) == 4:
            texts = tuple(texts) + (conf,)
        x, w, d, s, c = texts
        if (x, w, d, s, c) == (xchg, wire, drv, slave, conf):
            print(f"  FAIL: could not plant {label}")
            state["fails"] += 1
            return
        bad = (report(gather(x, w, d, s), verbose=False)
               + report(relations(x, w, d, s, c), verbose=False))
        if bad == 0:
            print(f"  FAIL: a planted {label} was NOT caught")
            state["fails"] += 1
        else:
            print(f"  refused: {label}  ({bad} disagreement(s))")

    # It passes as it stands, which is the only case that must come back zero.
    state["cases"] += 1
    clean = (report(gather(xchg, wire, drv, slave), verbose=False)
             + report(relations(xchg, wire, drv, slave, conf), verbose=False))
    if clean != 0:
        print(f"  FAIL: the tree itself does not agree ({clean})")
        state["fails"] += 1
    else:
        print("  clean: the tree as it stands")

    # THE REGRESSION THAT COST A SESSION, planted first because it is the one
    # the pairs alone could not see. Putting the boot length back to its own
    # constant leaves every cross-tree pair agreeing and the link with two
    # meeting points again.
    check("a boot length that is not the fallback", (
        xchg,
        wire.replace("#define X8H7_DEFAULT_SUPERFRAME X8H7_FALLBACK_BYTES",
                     "#define X8H7_DEFAULT_SUPERFRAME "
                     "X8H7_SUPERFRAME_ONE_FRAME"),
        drv, slave))

    # And the host's half of the same thing.
    check("a host boot length that is not the fallback", (
        xchg, wire,
        drv.replace("static unsigned int exchange_bytes = "
                    "X8H7_EXCHANGE_FALLBACK;",
                    "static unsigned int exchange_bytes = 1024;"),
        slave))

    # The three halves of the fallback state, one at a time.
    check("a fallback length disagreement", (
        xchg, wire,
        re.sub(r"#define X8H7_EXCHANGE_FALLBACK\s+256u",
               "#define X8H7_EXCHANGE_FALLBACK  512u", drv),
        slave))

    check("a fallback clock disagreement", (
        xchg, wire,
        re.sub(r"#define X8H7_FALLBACK_HZ\s+12500000u",
               "#define X8H7_FALLBACK_HZ        25000000u", drv),
        slave))

    check("a check-field width disagreement", (
        xchg, wire,
        re.sub(r"#define X8H7_CRC_BYTES\s+4u",
               "#define X8H7_CRC_BYTES          2u", drv),
        slave))

    # PLANTED THE OTHER WAY ROUND NOW. This replaced 8BIT with 32BIT while
    # the peripheral was set to 8; the peripheral is set to 32, so that
    # replacement changed nothing and the case reported that it could not
    # plant rather than silently passing - which is the behavior `check` has
    # for exactly this reason.
    check("a data-width disagreement", (
        xchg, wire, drv,
        slave.replace("LL_SPI_DATAWIDTH_32BIT", "LL_SPI_DATAWIDTH_8BIT")))

    # Format S at a width the stock driver does not clock.
    check("a format S width that is not the stock driver's", (
        xchg, wire, drv,
        slave.replace("LL_SPI_DATAWIDTH_8BIT", "LL_SPI_DATAWIDTH_16BIT")))

    # A width the host sets explicitly against the coprocessor's 32.
    check("a host data width set against the coprocessor's", (
        xchg, wire,
        drv.replace("t.bits_per_word = 32;", "t.bits_per_word = 16;"),
        slave))

    # A value the parser cannot find must be a failure, never a pass.
    check("a constant renamed out of reach", (
        xchg, wire,
        drv.replace("#define X8H7_IDLE_LIMIT", "#define X8H7_IDLE_LIMIT_X"),
        slave))

    # THE LINE THAT REALLY LOADS THE MODULE, both halves of it. Dropping the
    # length argument is the state this file was in until 2026-12-03: the
    # module then booted at whatever its build compiled in, which is how
    # flashing one half alone leaves the two ends apart after a reboot.
    check("a boot argument length that is not the fallback", (
        xchg, wire, drv, slave,
        conf.replace("link_hz=12500000 exchange_bytes=256",
                     "link_hz=12500000 exchange_bytes=1024")))

    check("a boot argument with no length at all", (
        xchg, wire, drv, slave,
        conf.replace("link_hz=12500000 exchange_bytes=256",
                     "link_hz=12500000")))

    check("a boot argument clock that is not the fallback", (
        xchg, wire, drv, slave,
        conf.replace("link_hz=12500000 exchange_bytes=256",
                     "link_hz=25000000 exchange_bytes=256")))

    # AND AN ALIAS THAT GOES NOWHERE, because the resolver now follows a
    # chain and a chain can be broken in the middle rather than at its head.
    check("a broken alias chain", (
        xchg,
        wire.replace("#define X8H7_FALLBACK_BYTES     "
                     "X8H7_SUPERFRAME_DRIVER_STOCK",
                     "#define X8H7_FALLBACK_BYTES     "
                     "X8H7_SUPERFRAME_NOT_A_THING"),
        drv, slave))

    # A REGION THE HOST COMPUTES DIFFERENTLY FROM THE COPROCESSOR, which is
    # the disagreement that was really in the tree on 2026-12-04 and that no
    # case here could have caught, because no pair looked at it. Planted by
    # taking the check word back out of the driver's macro, which is exactly
    # the state the patch was in.
    check("a superframe region that leaves out the check word", (
        xchg, wire,
        drv.replace("(exch) - X8H7_HDR_BYTES - X8H7_CRC_BYTES",
                    "(exch) - X8H7_HDR_BYTES"),
        slave))

    # ==================================================================
    # THE EXPRESSION EVALUATOR, on its own, because it returned a wrong
    # number rather than refusing.
    # ==================================================================
    #
    # It split at the FIRST operator and nested the rest to the right, so
    # `a - b - c` meant `a - (b - c)`. Nothing in the tree had two
    # same-level subtractions until the region macro did, and then the
    # answer came back as the length itself. These cases are arithmetic
    # with no tree in them, so they cannot be satisfied by a constant
    # being renamed.
    EVAL_CASES = [
        ("two subtractions group left to right", "256 - 4 - 4", 248),
        ("three of them", "100 - 10 - 20 - 30", 40),
        ("subtraction is not commuted", "10 - 7", 3),
        ("addition after subtraction", "10 - 7 + 5", 8),
        ("a multiply binds tighter than a minus", "100 - 4 * 5", 80),
        ("a divide binds tighter than a plus", "4 + 64 / 8", 12),
        ("parentheses override that", "(100 - 4) * 5", 480),
        ("a wrapped whole expression", "((256 - 4) - 4)", 248),
        ("two wrapped terms are not an outer pair", "(256) - (4)", 252),
        ("the u suffix", "64u * 4u", 256),
        ("integer division truncates", "65536 / 7", 9362),
        ("a divide by zero declines rather than raises", "4 / 0", None),
        ("a name that is nowhere declines", "NOT_A_CONSTANT_HERE", None),
    ]
    for label, expr, want in EVAL_CASES:
        state["cases"] += 1
        got = evaluate("", expr, 8)
        if got != want:
            print(f"  FAIL: {label}: {expr} gave {got!r}, wanted {want!r}")
            state["fails"] += 1
        else:
            print(f"  arithmetic: {label}  ({expr} = {got!r})")

    kept = state["cases"] - state["fails"]
    print(f"\nselftest: {kept} of {state['cases']} cases as expected")
    return 1 if state["fails"] else 0


def main():
    if "--selftest" in sys.argv:
        return selftest()

    for path in (FW_XCHG, FW_WIRE, FW_SLAVE, DRV_PARAMS):
        if not path.exists():
            # A check that cannot read its inputs must say so, not print
            # "agreed". A false clean is the worst outcome here.
            print(f"linkpair: cannot read {path}")
            return 1
    for path in DRV_SOURCES:
        if not path.exists():
            print(f"linkpair: cannot read {path}")
            return 1

    xchg = FW_XCHG.read_text(encoding="utf-8")
    wire = FW_WIRE.read_text(encoding="utf-8")
    slave = FW_SLAVE.read_text(encoding="utf-8")
    conf = DRV_PARAMS.read_text(encoding="utf-8")
    drv = drv_text()

    print("the constants that pair the two ends of the link:")
    bad = report(gather(xchg, wire, drv, slave))

    print("")
    print("the fallback state's own consistency, within each tree:")
    bad += report(relations(xchg, wire, drv, slave, conf),
                  left="in force", right="fallback says")

    if bad:
        print(f"\nlinkpair: {bad} disagreement(s)")
        return 1
    print("\nlinkpair: both ends agree, and the fallback is one state")
    return 0


if __name__ == "__main__":
    sys.exit(main())
