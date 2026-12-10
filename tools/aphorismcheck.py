#!/usr/bin/env python3
r"""Refuse comments that compare two bad outcomes instead of naming a consequence.

RAW, AND IT HAS TO STAY RAW. This docstring quotes regular expressions, and
`\W` is not a valid escape in an ordinary string: Python warns today and
raises `SyntaxError` with warnings as errors, which means a future release
would refuse to import this file and the gate would stop running. Found the
day it was introduced, by reading the warning a commit printed.

    python tools/aphorismcheck.py                  every tracked text file
    python tools/aphorismcheck.py --staged         added lines only, for the hook
    python tools/aphorismcheck.py --paths a b c
    python tools/aphorismcheck.py --selftest       both directions

WHY THIS EXISTS, AND WHY IT IS A SCRIPT RATHER THAN A PARAGRAPH. The rule was
written into the global instructions on 2026-11-24 after an agent filled this
repository with sentences that sound like hard-won lessons and carry nothing to
act on. The canonical one:

    a gap nobody can see is indistinguishable from data nobody collected

Within the same session, with that rule in place and the offending comments
already fixed once, the same agent wrote:

    an image blocking on a port nobody reads is indistinguishable from one
    that crashed

So the rule was read and not followed, which is this bench's most-documented
failure: a rule with no gate is a paragraph. This is the gate.

WHAT IT CHECKS. Two tiers, because the phrases differ in how salvageable they
are.

  ALWAYS REFUSED. Constructions whose entire content is that two bad things
  resemble each other. "Indistinguishable from" cannot be rescued by adding a
  reason, because the comparison itself is the problem - two unobservables
  being alike is true by definition and tells a reader nothing to do.

  REFUSED WITHOUT A REASON. "Worse than" and friends rank two options. That is
  fine when a clause says who is harmed and how, and empty when it stops. So
  these are allowed only when a justifier - "because", "so a", "which means" -
  appears within the next couple of lines.

WHICH WAY THE ERRORS FALL. A phrase missing from the lists below is a false
CLEAN, and that is the weakness: this catches shapes, not emptiness in
general. It is still worth having, because these particular shapes are the
ones actually produced. A line wrongly flagged is loud and curable in one
edit - add the reason, or mark it.

A MISS CLASS THIS WILL NOT CATCH, recorded 2026-11-25 with its specimen. The
lists above hold comparisons between two named outcomes, so there is always a
literal claim left once the ranking is deleted. This passed clean:

    So the two states are a switch, not a spectrum.

Both halves are figures of speech, and neither was introduced anywhere, so
the reader has to guess what range was being denied before the sentence says
anything - the reader who had to was the owner, who asked what "spectrum"
meant. Deleting the comparison here leaves nothing, because the sentence was
only the comparison; the actual content sat in the sentence after it, and the
cure was to delete this one. No pattern is added for it: a stoplist entry for
"spectrum" would fire on this one occurrence and on nothing else, and
figurative use is not detectable by shape. It is listed so the next reader
knows the checker does not cover it.

THE SAME CLASS, SECOND SPECIMEN, 2026-11-28. Written in conversation rather
than into a file, so the checker never saw it and could not have:

    So the X8 trades the Giga's exact strength for its exact weakness.

Three defects in one sentence, and the owner named the third. "Trades X for Y"
does not say which direction. "Exact strength" and "exact weakness" are a
mirror, and neither had been stated. And "its" has no referent - the two
candidate antecedents are the two boards being contrasted, which is the one
place a pronoun cannot be left to the reader.

The cure was the same as the first specimen's: delete the sentence and write
what it stood in for, which turned out to be four separable mechanisms - a
second slot, a check that can refuse, a confirmation step, an automatic revert
- named one at a time in docs/OTA.md. A mirrored phrase had been standing in
for a list of four.

Recorded here because the class has now happened twice, and a checker that
reads tracked files cannot see the place it happened either time first. The
pressure that produces it is the pull toward a sentence that sounds settled
before the content is settled.

THIRD SPECIMEN, 2026-12-06, AND WITH IT THE TEST THAT FINDS THIS CLASS BY
HAND. Said in conversation again, about a hardware semaphore whose identifier
is defined to zero when the Kconfig option guarding it is absent:

    a lock that protects nothing and says so to no one

This checker passed it, and passed it correctly: no phrase from the lists
below appears in it. It was then defended on the grounds that both halves are
true - which they are, because the vendor's inline function keeps its entire
body inside an `#if` and nothing warns when the option is off. Truth was never
the question this file asks. The sentence names no symbol to look at and
nothing to do.

THE OWNER SUPPLIED THE TEST, AND IT IS THE INVERSE OF THE ONE ABOVE. Rather
than deleting a comparison, INSERT one:

    indistinguishable from a lock that protects nothing and says so to no one

The meaning does not change. So the sentence already was that comparison, and
it reached the page only because the marker words had been left off - which is
why no pattern can catch it. A sentence that carries a mechanism refuses the
insertion by failing to parse:

    indistinguishable from CFG_HW_RCC_SEMID is 0U unless
    CONFIG_STM32H7_DUAL_CORE is set, so a build without it takes a lock that
    returns immediately

That second sentence is the cure as well as the diagnostic: it names the
symbol, the condition it depends on, and what the other core is then free to
do to the registers being written.

So the two tests answer different questions, and the new one is the test to
reach for when this checker reports clean. Deleting a comparison asks whether
what remains explains anything, and needs the marker words to be present.
Inserting one asks whether the sentence was ever more than a comparison, and
works on the unmarked case - which is the only case that gets this far.

REVIEW CLOSED OUT 2026-12-06, and the decisions are here so the sweep does
not get run again to re-derive them. The tree was swept against this rule:
6 findings a pattern could reach, 4 only the insertion test could, 1 false
mechanism, 15 arguable, 8 dated captures, 24 inspected and cleared.

WHAT WAS FIXED:

- The join, below, which had confined cross-line matching to unindented
  prose. Four of the six pattern findings were that one defect, and it was
  hiding five wrapped comparisons in tracked files.
- Those five: four rewritten to name a consequence, one judged a false
  positive and reworded to say the same thing without a listed phrase.
- The false mechanism, at the head of `docs/coreclock-runtime.md` - a
  sentence that REFUSED the insertion test, read as a hard constraint and
  was not true. No checker can reach that class; it is the one where a clean
  report is the problem, because a design document opens on it.
- One decoration headline on a sound comment, in `m7/src/x8h7_slave.c`,
  deleted rather than rewritten: the sentences under it already carried the
  mechanism.

WHAT WAS CONSIDERED AND REFUSED - four synonyms, `looks exactly like`,
`looks identical to`, `is the same as`, and `indistinguishable` with no
preposition. Measured against this tree before deciding: 15 hits, 1 of them
a real finding. The reason is in the rule itself rather than in the tree.
This gate's own message asks for the wrong conclusion a reader would draw,
and naming one generally requires saying that two things look alike - so the
construction the rule demands and the construction these patterns match are
the same construction. What separates them is whether either side is
OBSERVABLE, which is the test `docs/notes.md` already records: two unobservables
being indistinguishable is true by definition. No pattern can see
observability. Fourteen false positives to reach one mild finding is how a
gate stops being run.

WHAT IS LEFT, DELIBERATELY:

- A bounded gap for intervening words, `worse(?:\W+\w+){0,4}\W+than`, which
  reaches the remaining two pattern findings. It fires on
  `tests/linkframe/src/main.c:47`, where the shape comparison is the point
  and is the same case the credential gate was narrowed for, so it needs its
  exemption decided in the same change.
- Stripping emphasis markers (`*`, `_`) alongside backticks.
- Four findings only the insertion test reaches: `nothing to say it with`,
  `of no use to anyone`, `a number nobody asked for`, and the headline
  deleted above. They share no marker, stopword or shape.

DELIBERATE QUOTING IS EXEMPT, or this file could not describe its own rule.
A line beginning with ">" is a quotation, and a line containing the marker
"aphorism-ok" is an author saying they meant it. The marker is deliberately
ugly so that reaching for it is a decision.
"""

import argparse
import os
import re
import subprocess
import sys

# Constructions that explain by ranking two outcomes.
#
# TIGHTENED 2026-11-24, AND THE FIRST VERSION OF THIS CHECKER WAS WRONG.
# It allowed "worse than" whenever a reason was attached, on the theory that
# the reason carried the content. It does not. Both sides of these comparisons
# are failures, and the reader is not choosing between them - so the ranking
# contributes nothing even when a reason follows it. The reviewer's words:
# "guessing would be worse than refusing - they are both bad."
#
# The test that replaced it: delete the comparison. What remains has to be the
# whole explanation. If the sentence needs the ranking to make sense, it is
# ranking defects instead of describing behavior.
#
# This is why there is no longer a second tier. A reason is still required -
# but it has to stand on its own, which means the comparison can simply go.
ALWAYS = [
    "indistinguishable from",
    "is no different from",
    "amounts to the same thing",
    "might as well be",
    "worse than",
    "better than",
    "preferable to",
    "cannot be mistaken for",
    "can not be mistaken for",
    "is the failure this",
    "is the failure that",
]

# Kept empty on purpose. The tier existed and let the bad frame survive behind
# a "because"; leaving the list here, empty, records that rather than hiding
# it behind a deleted branch.
NEEDS_REASON = []

# What counts as naming a consequence.
REASONS = [
    "because", "so that", "which means", "so a ", "so the ", "so an ",
    "otherwise", "the cost is", "costs ", "and then", "leaving ",
]

LOOKAHEAD = 2        # lines a reason may appear on, after the phrase
EXEMPT_MARK = "aphorism-ok"

TEXT_EXT = (".c", ".h", ".py", ".md", ".conf", ".txt", ".dts", ".dtsi",
            ".yaml", ".yml", ".cmake", ".sh", ".ps1")


# Files this repository copies rather than writes. Editing them to satisfy a
# local style rule would break the byte-comparison that keeps the copy honest,
# and the upstream author's prose is not ours to rewrite.
SKIP_FILES = (
    # ITSELF. The file defining the refused constructions necessarily contains
    # every one of them - in the lists, in the docstring and in the selftest
    # cases. Without this it reports eighteen findings against itself, which
    # is the second self-matching gate written in one session: a guard against
    # literal passwords in another file here flagged its own search string the
    # same way. The shape recurs, so it is worth naming: a checker that reads
    # source is source.
    "tools/aphorismcheck.py",
    "shared/whoami_core.c",
    "shared/whoami_core.h",
    "shared/whoami.py",
    "tools/acrocheck.py",
    "tools/whoami_vendor_check.py",
)

CODE_SPAN = re.compile(r"`[^`]*`")


def skipped_file(path):
    norm = path.replace("\\", "/")
    return any(norm.endswith(s) for s in SKIP_FILES)


def strip_spans(line):
    """Blank out inline code spans.

    A phrase inside backticks is being NAMED, not asserted - which is how a
    document can list the constructions this checker refuses without tripping
    it. Without this, the page defining the rule is its own first violation.
    """
    return CODE_SPAN.sub(lambda m: " " * len(m.group(0)), line)


# A COMMENT MARKER OPENING THE CONTINUATION LINE. The two-line window below
# used to join the next line verbatim, so its own prefix landed in the middle
# of the window and a phrase straddling the wrap read as "is worse  * than
# none", matching nothing. Cross-line matching therefore reached unindented
# prose only, and every C, Python and shell comment in this tree - which is
# most of the prose in it - could carry a wrapped comparison past the gate.
# Five were doing so when this was fixed on 2026-12-06, one of them a
# verbatim phrase from the list above.
#
# Only genuine comment markers are stripped. A markdown list marker is left
# alone: a wrapped list item indents its continuation instead of repeating
# the bullet, so collapsing whitespace already joins it, and stripping a
# leading "-" would splice two separate list items into one sentence.
CONT_PREFIX = re.compile(r"^\s*(?:\*|#|//|--)\s*")


def prose(line, continuation=False):
    """A line reduced to what phrase matching should see.

    Runs of whitespace collapse to a single space, so an indent sitting
    inside the window cannot separate two words a reader sees as adjacent.
    On a continuation line the opening comment marker goes as well.
    """
    s = strip_spans(line)
    if continuation:
        s = CONT_PREFIX.sub("", s)
    return re.sub(r"\s+", " ", s).strip().lower()


def exempt(line):
    s = line.strip()
    # A quotation, in markdown or in a C or shell comment.
    if s.startswith(">") or s.startswith("* >") or s.startswith("# >"):
        return True
    return EXEMPT_MARK in line


def has_reason(lines, i):
    # Normalized the same way as the matching window. A reason word is one
    # word rather than two, so a marker could not split it here - but a
    # second join written to different rules is one that drifts from the
    # first, and this one already shared its defect.
    parts = [prose(lines[i])]
    for l in lines[i + 1:i + 1 + LOOKAHEAD]:
        parts.append(prose(l, continuation=True))
    window = " ".join(parts)
    return any(r in window for r in REASONS)


def scan_lines(lines, label, out):
    if skipped_file(label):
        return
    for i, line in enumerate(lines):
        if exempt(line):
            continue

        # TWO LINES, NOT ONE. Phrase matching read a single line, so a
        # construction split by a line wrap matched nothing: "is worse" ending
        # one line and "than none" opening the next passed this gate, in a
        # file written in the same session that fixed the rule, and was caught
        # by reading. Comments here are wrapped at 79 columns, so a two-word
        # phrase straddling the wrap is routine rather than unlucky.
        # NORMALIZED ON BOTH SIDES, and the head as well as the continuation.
        # The position test below reads `len(head)` to decide whether a match
        # begins on this line, so a head measured before collapsing and a
        # window measured after would put that boundary in the wrong place
        # and report the finding against the previous line.
        head = prose(line)
        window = head
        if i + 1 < len(lines) and not exempt(lines[i + 1]):
            window = head + " " + prose(lines[i + 1], continuation=True)

        for phrase in ALWAYS:
            pos = window.find(phrase)
            # Only a match that BEGINS on this line is reported from this
            # window. A phrase sitting wholly on the next line is found when
            # the loop reaches it, and reporting it from both windows would
            # print one finding twice, which reads as two.
            if 0 <= pos < len(head):
                out.append((label, i + 1, phrase,
                            "explains by ranking two outcomes; delete the "
                            "comparison and say what happens"))
        for phrase in NEEDS_REASON:
            pos = window.find(phrase)
            if 0 <= pos < len(head) and not has_reason(lines, i):
                out.append((label, i + 1, phrase,
                            "ranks two options with no reason attached"))


def tracked_files():
    try:
        # DECODED AS UTF-8 EXPLICITLY. Without it Python uses the platform's
        # locale encoding, which on this machine cannot decode a byte over
        # 0x7F and raises instead of returning - so the gate CRASHED on a
        # document containing box-drawing characters, and a crashing gate
        # reports neither a pass nor a finding. `acrocheck.py` already reads
        # git this way, which is why it survived the same commit.
        out = subprocess.run(["git", "ls-files"], capture_output=True,
                             text=True, check=False,
                             encoding="utf-8", errors="replace")
    except OSError:
        return []
    if out.returncode != 0:
        return []
    return [p for p in out.stdout.splitlines()
            if p.lower().endswith(TEXT_EXT)]


def staged_added():
    """{path: [added lines]} from the staged diff."""
    # Same explicit decoding as above: a staged diff carries whatever the
    # document carries, and the gate has to survive all of it.
    out = subprocess.run(["git", "diff", "--cached", "--unified=0",
                          "--no-color"], capture_output=True, text=True,
                         encoding="utf-8", errors="replace",
                         check=False)
    if out.returncode != 0:
        return {}
    files = {}
    path = None
    for line in out.stdout.splitlines():
        if line.startswith("+++ b/"):
            path = line[6:]
        elif line.startswith("+") and not line.startswith("+++") and path:
            if path.lower().endswith(TEXT_EXT):
                files.setdefault(path, []).append(line[1:])
    return files


def report(findings, what):
    if not findings:
        print("aphorismcheck: no comparison-only claims in %s" % what)
        return 0
    print("")
    print("  Name the consequence, not a comparison. Delete everything after")
    print('  "because" - if what remains does not say what a person would')
    print("  wrongly conclude, rewrite it.")
    print("")
    for label, lineno, phrase, why in findings:
        print("  %-44s %s" % ("%s:%s" % (label, lineno), phrase))
        print("      %s" % why)
    print("")
    print("  %d finding(s). Quoting one deliberately? Begin the line with '>'"
          % len(findings))
    print("  or add the marker %s." % EXEMPT_MARK)
    return 1


def selftest():
    cases = [
        # (text, should_flag)
        ("a gap nobody can see is indistinguishable from data nobody collected",
         True),
        ("an image blocking on a port nobody reads is indistinguishable from "
         "one that crashed", True),
        ("a stalled converter is worse than a dropped block.", True),
        ("this is no different from not measuring at all", True),
        ("it cannot be mistaken for data", True),
        ("that is the failure this slot prevents", True),
        # STILL REFUSED EVEN WITH A REASON. Both sides are failures and the
        # reader is not choosing between them, so the ranking adds nothing.
        # These three were PASSING cases in the first version of this file.
        ("an unregistered token is worse than none, because a host will match "
         "on it and be confidently wrong", True),
        ("refusing is worse than clamping because the caller is told nothing",
         True),
        ("a stalled thread is better than a dropped block, because the block "
         "is already captured", True),
        # The shape to write instead: a traceable mechanism, no ranking.
        #
        # The first version of this case said "a host matches on an
        # unregistered token and is confidently wrong about which device it
        # holds" - which has no ranking in it and is also FALSE. A host
        # matching on tokens holds a list of the ones it wants; an
        # unregistered token is not in it, so nothing matches and nothing
        # acts. Deleting a comparison does not make a sentence true, and the
        # pressure to name a consequence is pressure to invent one.
        ("two images answering to one token means a host takes whichever "
         "replied first and attributes that board's identity to the other",
         False),
        ("the reader sees a lower load, so the operator is billed for power "
         "never delivered", False),
        # Ordinary prose must not flag.
        ("the interval is measured from the same counter at both ends", False),
        ("a block arrives from firmware that may be a different version",
         False),
        # Exemptions.
        ("> a gap nobody can see is indistinguishable from data nobody "
         "collected", False),
        ("quoting the bad one: indistinguishable from  aphorism-ok", False),
    ]

    fails = 0
    fires = 0
    for text, should in cases:
        found = []
        scan_lines([text], "case", found)
        got = bool(found)
        if should:
            fires += 1
        if got != should:
            print("selftest FAIL: expected %s, got %s for: %s"
                  % ("flag" if should else "clean",
                     "flag" if got else "clean", text[:70]), file=sys.stderr)
            fails += 1

    # A reason on the next line no longer rescues a ranking: the comparison
    # itself is the problem, so this MUST now flag.
    found = []
    scan_lines(["a stalled converter is worse than a dropped block,",
                "because the converter's buffer overruns and samples are lost"],
               "case", found)
    if not found:
        print("selftest FAIL: a ranking with a reason on the next line was "
              "not flagged",
              file=sys.stderr)
        fails += 1

    # A phrase BROKEN BY THE LINE WRAP. This is what the single-line match
    # missed, so it exists only to show the gate now fires.
    extra = 1
    found = []
    scan_lines(["an option honored for two steps out of eleven is worse",
                "than none, and the other nine keep writing the old tree"],
               "case", found)
    if not found:
        print("selftest FAIL: a comparison split across a line wrap was not "
              "flagged", file=sys.stderr)
        fails += 1
    fires += 1

    # THE SAME WRAP, BEHIND A COMMENT MARKER. The case above is unindented
    # and unprefixed, which is the one shape the old join already handled -
    # so it could not fail and reported nothing about the other shapes. Each
    # of these four exists only to show the gate now fires on them, and each
    # was confirmed to pass the gate before the join was normalized.
    for prefix, what in ((" * ", "a C comment"),
                         ("# ", "a shell or Python comment"),
                         ("    ", "an indented block"),
                         ("  ", "a wrapped list item")):
        extra += 1
        fires += 1
        found = []
        scan_lines([prefix + "an option honored for two steps is worse",
                    prefix + "than none, and the rest keep the old tree"],
                   "case", found)
        if not found:
            print("selftest FAIL: a comparison split across a line wrap in "
                  "%s was not flagged" % what, file=sys.stderr)
            fails += 1

    # THE JOIN REACHES ONE LINE, NOT TWO. A blank line between the halves
    # leaves them unjoined, so collapsing whitespace cannot assemble a
    # comparison out of two separate paragraphs.
    extra += 1
    found = []
    scan_lines(["the counter ranks worse", "", "than nothing at all"],
               "case", found)
    if found:
        print("selftest FAIL: halves separated by a blank line were joined: "
              "%r" % (found,), file=sys.stderr)
        fails += 1

    # A LIST MARKER IS NOT A COMMENT MARKER. Two list items, the first
    # ending and the second opening on words that would form a phrase if the
    # bullet were stripped. Stripping it would splice two separate items.
    extra += 1
    found = []
    scan_lines(["- the first option is no different",
                "- from the start it refused the write"], "case", found)
    if found:
        print("selftest FAIL: two list items were spliced into one "
              "sentence: %r" % (found,), file=sys.stderr)
        fails += 1

    # And it must be reported ONCE, from the line the phrase starts on.
    extra += 1
    found = []
    scan_lines(["the first line says nothing at all",
                "a stalled converter is worse than a dropped block",
                "and the third line says nothing either"], "case", found)
    if len(found) != 1 or found[0][1] != 2:
        print("selftest FAIL: expected one finding on line 2, got %r"
              % (found,), file=sys.stderr)
        fails += 1

    print("# %d case(s), %d failure(s); %d exist only to show it still fires"
          % (len(cases) + 1 + extra, fails, fires))
    print("# RESULT %s" % ("pass" if fails == 0 else "FAIL"))
    return 1 if fails else 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--staged", action="store_true")
    ap.add_argument("--paths", nargs="*")
    ap.add_argument("--selftest", action="store_true")
    args = ap.parse_args()

    if args.selftest:
        return selftest()

    findings = []
    if args.staged:
        files = staged_added()
        for path, lines in sorted(files.items()):
            scan_lines(lines, path, findings)
        return report(findings, "the lines this commit adds")

    paths = args.paths if args.paths else tracked_files()
    if not paths:
        # Nothing to read is not a pass; it is a run that checked nothing.
        print("aphorismcheck: no files to check - this verified NOTHING",
              file=sys.stderr)
        return 2
    for path in paths:
        if not os.path.isfile(path):
            continue
        with open(path, "r", encoding="utf-8", errors="replace") as fh:
            scan_lines(fh.read().splitlines(), path, findings)
    return report(findings, "%d file(s)" % len(paths))


if __name__ == "__main__":
    sys.exit(main())
