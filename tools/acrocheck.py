#!/usr/bin/env python3
"""Abbreviations used in the documentation must be defined somewhere.

    python tools/acrocheck.py                 # report, exit 1 if anything found
    python tools/acrocheck.py --list          # unknown terms with counts, for
                                              #   curating acronyms.md
    python tools/acrocheck.py --staged        # pre-commit mode: added lines only
    python tools/acrocheck.py --first-use README.md [...]
                                              # stricter: is it expanded at its
                                              #   first appearance in the file?
    python tools/acrocheck.py --selftest      # 24 cases, both directions

WHY THIS EXISTS. The rule - expand an abbreviation on first use, then use the
short form - was written once, in one document of one project on this bench,
and stayed there. Everything since has been written without it. This README
reached a public remote using SMU, DUT, PSRR, NVS, OTA, DAC and EEPROM with
not one of them expanded, in the two files a stranger opens first.

WHAT IT CHECKS, and what it deliberately does not. The checkable part is not
"was it expanded in this paragraph" - that is a judgment about prose. It is
**is this term defined anywhere a reader can reach**, which is a fact about
`acronyms.md`. So the default gate asks exactly that, and the per-file
first-use question is a separate opt-in (`--first-use`) for the documents worth
holding to it - README and ARCHITECTURE, not every capture in docs/.

WHICH WAY THE ERRORS FALL, which is the only reason a list-based check is
tolerable here. Two lists decide a verdict:

  * `acronyms.md`, the glossary. A term MISSING from it is reported. That is a
    true positive - it is precisely the term a reader cannot resolve.
  * `NOT_ACRONYMS` below, the all-caps words that are emphasis rather than
    abbreviation: NOT, BOTH, SHAPE, ARMED. A word missing from THAT list is a
    false POSITIVE - noisy, visible, and cured in one line.

So neither list can produce a false clean, which is the failure this bench
keeps paying for. The spelling checker's own lesson was that a list-based check
is evidence only about its entries; the design answer is to arrange for the
gap to be loud rather than silent.

EXEMPT, or it becomes the gate that cries wolf:

  * anything inside a code span or fenced block - identifiers, captures, and
    quoted output are not prose. `ADC_TIMEOUT_MS` is a name, not a word.
  * link targets and image paths.
  * part and register numbers, by pattern: LTC2485, RSTSR0, BD139, ADS131M04.
  * single letters, and units.

A MISSING `acronyms.md` IS EXIT 2, NOT A PASS. The glossary is the thing being
checked against; without it nothing was checked, and a runner that reads that
as green is the false clean this file exists to avoid.
"""

import io
import os
import re
import subprocess
import sys

GLOSSARY = 'acronyms.md'

MD_SUFFIXES = ('.md', '.markdown')

# A candidate: two to seven upper-case characters or digits, starting with a
# letter, optionally pluralized with a trailing lower-case s.  Not glued to a
# longer word or an underscore, so V_CE, I_C and ADC_TIMEOUT_MS are not
# candidates - those are identifiers and symbols, which the docstring exempts.
#
# Internal hyphens between upper-case runs are part of the TERM, so SAM-BA is
# one candidate and not two.  Without this the scan reported `SAM` and `BA`
# separately, and both would have had to be defined - two wrong entries
# instead of the one real one.
CAND_RE = re.compile(r'(?<![A-Za-z0-9_-])([A-Z][A-Z0-9]{1,6}'
                     r'(?:-[A-Z0-9]{1,6})*)(s?)(?![A-Za-z0-9_-])')

# A part, register, package or device number: up to six capitals, then a digit
# or a hyphen, then capitals, digits and hyphens.  The lookahead requires a
# digit SOMEWHERE, which is what keeps emphasis words out - no all-caps English
# word carries one.  Covers LTC2485, RSTSR0, BD139, ADS131M04, DC2591A,
# LT1970A, ESP32-S3, LTC2655-H16, LT5400-3 and TO-92.
#
# I2C is excluded by name.  It has a digit in the middle, so the pattern would
# otherwise excuse the one abbreviation on nearly every page here - and the
# term nobody checks is the term nobody defines.  It lives in the glossary.
PARTNUM_RE = re.compile(r'^(?=.*\d)(?!I2C$)[A-Z]{1,6}[-0-9][A-Z0-9-]*$')

FENCE_RE = re.compile(r'^```.*?^```', re.S | re.M)
SPAN_RE = re.compile(r'`[^`\n]*`')
LINK_RE = re.compile(r'\]\([^)]*\)')
URL_RE = re.compile(r'\b(?:https?|file)://\S+')

# All-caps words this bench writes for EMPHASIS, not as abbreviations.  A word
# missing here is a false positive: loud, and cured by adding one entry.  Every
# one of these was observed in the documentation of this repository or in the
# global instructions file.
NOT_ACRONYMS = {
    'A', 'I', 'AND', 'ANY', 'ALL', 'ARE', 'AS', 'AT', 'AXIS', 'BE', 'BOTH',
    'BUT', 'RUNGS', 'THESE', 'LAST', 'BUILD', 'ARMING', 'INSIDE', 'COULD',
    'ONCE', 'RUNG', 'ACROSS', 'CLOCKS', 'WITHOUT', 'GOOD', 'LONGER',
    'RETRIED', 'SLOT', 'BEEN', 'CLOCKED', 'FRAME', 'TYPE', 'RISE', 'FALL',
    'GONE', 'PROVE', 'CHECK', 'ERRORS', 'TIMING', 'RULE', 'KEPT', 'UNDER',
    'LEAVES', 'ABOVE', 'FIXED', 'TREE', 'FLAT', 'SKIPPED', 'MANUAL',
    'SAYS', 'CANNOT', 'BETWEEN', 'CURRENT', 'GIVES', 'LAYOUT', 'MOVING',
    'OUTSIDE',
    'BY', 'CAN', 'DID', 'DO', 'DOES', 'EVERY', 'FOR', 'FROM', 'HAD', 'HAS',
    'HAVE', 'HOW', 'IF', 'IN', 'IS', 'IT', 'ITS', 'MAY', 'MUST', 'NEVER',
    'NEW', 'NO', 'NONE', 'NOR', 'NOT', 'OF', 'OK', 'OLD', 'ON', 'ONE', 'ONLY',
    'OR', 'SAME', 'SO', 'THAT', 'THE', 'THEN', 'THIS', 'TO', 'TWO', 'UP',
    'WAS', 'WHAT', 'WHEN', 'WHERE', 'WHY', 'WITH', 'YES',
    # longer emphasis words, all observed in this repository's prose
    'AGAIN', 'ALREADY', 'BIT', 'EMPTIES', 'END', 'LINK', 'NEXT', 'START',
    'THEM', 'WHICH', 'WHOLE',
    'ADVANCE', 'COUNTER', 'SPLIT', 'PARK',
    'ABSENT', 'ADDED', 'ADDS', 'ALWAYS', 'ARMED', 'BACKUP', 'BEFORE',
    'BELOW',
    'BETTER', 'BLOBS', 'BLOCK', 'BOOT', 'CLEAN', 'CLOSED', 'CODES', 'DEAD',
    'EXACTLY', 'FAILED', 'FIRST', 'GAP', 'GATE', 'HEADER', 'HOLDS', 'LOSES',
    'LUMPED', 'MAX',
    'MERGES', 'MISSING', 'MIN', 'MOVE', 'MOVES', 'NOTHING', 'ODD', 'OPEN',
    'PARITY', 'PASSES', 'PENDING', 'RANGED', 'RAW', 'READ', 'REFUSED',
    'REPORTED', 'RESULT',
    'RUN', 'RUNS', 'SAFE', 'SHAPE', 'SHOULD', 'SINK', 'SIZE', 'SLOPE',
    'SHORT', 'STAGE', 'STARTS', 'STATE', 'STATUS', 'STOP', 'SUM', 'TASK',
    'THEREFORE', 'TRUE',
    'USED',
    'VERSION', 'WORKING', 'WORST', 'WOULD', 'WRONG', 'ZERO',
    # words the sequencer and the record use in caps as plain words
    'ARM', 'DONE', 'IDLE', 'OFF',
    # emphasis in the loader-environment entries: which copy of the
    # environment runs, what it holds, and whether a command took effect -
    # "the STORED chain is what runs", "/uEnv.txt is INERT", "saveenv WRITES".
    'STORED', 'CHAIN', 'INERT', 'WORKS', 'SCRIPT', 'WRITES', 'FULLY',
    # quoting the firmware's own capitalized comment: "THE PAYLOAD LENGTH IS
    # CONSTANT". The word is also a protocol term, expanded where it is
    # introduced.
    'PAYLOAD',
    # the official pinout's own label for three lines between the two
    # microcontrollers: "SPARE (free for user code)".
    'SPARE',
    # a hexadecimal byte inside captured packet data - "00 00 FF FF FF FF" is
    # what the coprocessor returned, not an abbreviation.
    'FF',
    # quoting a tool's own uppercase message back: "THE BOARD DID NOT COME
    # BACK". The words are ordinary and only capitalized because the message
    # is.
    'COME', 'BACK',
    # emphasis on the pin that the vendor originally shipped, against the one
    # it was changed to.
    'SHIPPED',
    # 'NEW FILE' is git's own phrase for a created path, written in caps for
    # emphasis.  'NEW' was already listed; 'FILE' was not, so the pair fired.
    'FILE', 'FILES', 'HUNK', 'HUNKS',
    # emphasis while explaining which of two identical lines a patch anchors
    # on: "anchor on the CALL line, not on the argument".
    'CALL', 'CALLS', 'LINE', 'LINES',
    # emphasis on what a diff does to a line: "the line the patch wants to
    # REMOVE no longer exists".
    'REMOVE', 'REMOVES', 'KEEP', 'KEEPS',
    # file names written bare in prose - "the README", not an abbreviation.
    # ARCHITECTURE and MEMORY are longer than the candidate pattern allows and
    # never reach here, which is why only this one needs naming.
    'README',
    # a whole sentence in caps, where the warning has to be unmissable: "THE
    # BOARD COMES UP WITH A KNOWN USERNAME AND PASSWORD, AND THEY ARE
    # COMPLETELY GUESSABLE".  Capitalizing one word is emphasis the checker
    # already knows; capitalizing a sentence sweeps in ordinary words that had
    # never appeared that way before.
    'BOARD', 'COMES', 'KNOWN', 'THEY',
    # Same class, from a measurement entry that capitalized the word the
    # finding turned on: the host refuses on LENGTH, and the VENDOR firmware
    # was resident.
    'LENGTH', 'VENDOR', 'OTHER', 'OUR',
    # Same class again, this time from QUOTING a source comment whose title is
    # shouted: "THE SIZE LIMITS DISAGREE, AND THIS FILE GOT IT WRONG". Quoting
    # a capitalized heading verbatim is how this class will keep arriving, and
    # rewording the quotation to satisfy the checker would misquote the file.
    'LIMITS', 'GOT',
}


def _git(args):
    """Runs git, and REFUSES rather than returning nothing on failure.

    Copied in spirit from the spelling checker beside it, for the reason given
    there: `out.stdout or ''` on a failure means zero files scanned and a
    clean verdict, which is a check everybody believes and nobody has.
    """
    out = subprocess.run(args, capture_output=True, text=True,
                         encoding='utf-8', errors='replace')
    if out.returncode != 0:
        sys.stderr.write('acrocheck: %s failed: %s\n'
                         % (' '.join(args), (out.stderr or '').strip()))
        sys.stderr.write('acrocheck: nothing was scanned; refusing to report '
                         'a clean tree it could not read\n')
        raise SystemExit(2)
    return out.stdout or ''


def repo_root():
    return _git(['git', 'rev-parse', '--show-toplevel']).strip()


def load_glossary(root):
    """Terms and expansions from acronyms.md.

    The parsed shape is a markdown table row: | `TERM` | expansion |.  Rows
    whose first cell is not a single bare term are ignored, so prose and the
    header rule do not become entries.
    """
    path = os.path.join(root, GLOSSARY)
    try:
        s = io.open(path, encoding='utf-8', newline='').read()
    except OSError:
        sys.stderr.write('acrocheck: %s not found\n' % path)
        sys.stderr.write('acrocheck: that file IS the thing being checked '
                         'against; nothing was checked\n')
        raise SystemExit(2)

    terms, no_expand = {}, set()
    row = re.compile(r'^\|\s*`([A-Z][A-Z0-9]{1,6}(?:-[A-Z0-9]{1,6})*)`\s*'
                     r'\|\s*(.+?)\s*\|')
    # A heading saying so marks its section exempt from --first-use: product
    # names and units are defined once here and never expanded in prose,
    # because "the Matrix Laboratory (MATLAB) script" reads as an error.  The
    # exemption lives in the glossary where a human sees it, rather than in a
    # list inside this file where only the checker does.
    exempt = False
    for line in s.splitlines():
        if line.startswith('## '):
            exempt = 'not expanded' in line.lower()
        m = row.match(line)
        if m:
            terms[m.group(1)] = m.group(2)
            if exempt:
                no_expand.add(m.group(1))
    if not terms:
        sys.stderr.write('acrocheck: %s parsed to zero terms\n' % path)
        sys.stderr.write('acrocheck: a glossary that reads empty would pass '
                         'everything; refusing\n')
        raise SystemExit(2)
    return terms, no_expand


def mask_nonprose(s):
    """Character positions that are not prose, as a 0/1 mask."""
    mask = bytearray(len(s))
    for rx in (FENCE_RE, SPAN_RE, LINK_RE, URL_RE):
        for m in rx.finditer(s):
            mask[m.start():m.end()] = b'\x01' * (m.end() - m.start())
    return mask


def candidates(s, is_md=True):
    """(term, offset) for every prose candidate, in order of appearance."""
    mask = mask_nonprose(s) if is_md else bytearray(len(s))
    out = []
    for m in CAND_RE.finditer(s):
        if mask[m.start()]:
            continue
        term = m.group(1)
        if term in NOT_ACRONYMS or PARTNUM_RE.match(term):
            continue
        out.append((term, m.start()))
    return out


def line_of(s, off):
    return s.count('\n', 0, off) + 1


def doc_files(root):
    for line in _git(['git', 'ls-files']).splitlines():
        if line.lower().endswith(MD_SUFFIXES) and line != GLOSSARY:
            yield line


def report(findings, n_files, n_hit):
    for path, term, ln in findings:
        print('  %-44s %-8s line %d' % (path, term, ln))
    print('\n%d term(s) in %d of %d file(s) read, absent from %s'
          % (len(findings), n_hit, n_files, GLOSSARY))


def run_tree(root, listing):
    terms, _ = load_glossary(root)
    findings, counts, n_files, hit = [], {}, 0, set()
    for rel in doc_files(root):
        path = os.path.join(root, rel)
        try:
            s = io.open(path, encoding='utf-8', newline='').read()
        except (OSError, UnicodeDecodeError):
            continue
        n_files += 1
        seen = set()
        for term, off in candidates(s):
            if term in terms or term in seen:
                continue
            seen.add(term)
            hit.add(rel)
            findings.append((rel, term, line_of(s, off)))
            counts[term] = counts.get(term, 0) + 1

    if listing:
        for term in sorted(counts, key=lambda t: (-counts[t], t)):
            print('%-10s %d file(s)' % (term, counts[term]))
        print('\n%d unknown term(s) across %d of %d file(s) read'
              % (len(counts), len(hit), n_files))
        return 1 if counts else 0

    if findings:
        print('Not in %s - a reader has nowhere to look these up:\n'
              % GLOSSARY)
    report(findings, n_files, len(hit))
    return 1 if findings else 0


def run_first_use(root, paths):
    """Stricter, per file: is the term expanded at or before its first use?

    'Expanded' means the expansion's text appears in the file no later than
    the term's first prose appearance - the parenthetical form
    'analog-to-digital converter (ADC)' and the reversed 'ADC (analog-to-
    digital converter)' both satisfy it, because the second puts the
    expansion within the same sentence and this compares offsets, not shapes.
    """
    terms, no_expand = load_glossary(root)
    findings, n_files = [], 0
    for rel in paths:
        path = rel if os.path.isabs(rel) else os.path.join(root, rel)
        try:
            s = io.open(path, encoding='utf-8', newline='').read()
        except (OSError, UnicodeDecodeError):
            sys.stderr.write('acrocheck: cannot read %s\n' % path)
            raise SystemExit(2)
        n_files += 1
        # Compare against a whitespace-collapsed copy, and keep a map from
        # each original offset into it.  Prose here is hard-wrapped at 79
        # columns, so an expansion lands with a newline in the middle of it
        # about one time in three - "its Universal Serial\nBus (USB) console"
        # is the rule being followed, and a raw substring search called it a
        # violation.  Every one of this check's first five findings was that.
        flat, pos, prev_space = [], [0] * (len(s) + 1), False
        for i, ch in enumerate(s):
            pos[i] = len(flat)
            if ch.isspace():
                if not prev_space:
                    flat.append(' ')
                prev_space = True
            else:
                flat.append(ch)
                prev_space = False
        pos[len(s)] = len(flat)
        low = ''.join(flat).lower()
        seen = set()
        for term, off in candidates(s):
            if term in seen or term not in terms or term in no_expand:
                continue
            seen.add(term)
            # The expansion as written in the glossary, up to the first
            # comma or semicolon - the rest of a glossary cell is commentary.
            # A colon ends the expansion too.  Without it the glossary cell
            # "source-measure unit: a supply that measures what it delivers"
            # was searched for WITH the colon, found nowhere, and reported a
            # term the file expands in its first sentence.
            exp = re.split(r'[,;:(]', terms[term])[0]
            exp = re.sub(r'\s+', ' ', exp).strip().lower()
            if len(exp) < 4:
                continue
            at = low.find(exp)
            if at < 0 or at > pos[off]:
                findings.append((rel, term, line_of(s, off)))

    if findings:
        print('Used before it is expanded in the file:\n')
        for path, term, ln in findings:
            print('  %-44s %-8s line %d' % (path, term, ln))
    print('\n%d term(s) in %d file(s) read' % (len(findings), n_files))
    return 1 if findings else 0


HUNK_RE = re.compile(r'^@@ -\d+(?:,\d+)? \+(\d+)(?:,(\d+))? @@')


def added_lines(diff):
    """{path: set of 1-based line numbers this commit adds}, from a -U0 diff."""
    out, path = {}, None
    for line in diff.splitlines():
        if line.startswith('+++ b/'):
            path = line[6:]
            out.setdefault(path, set())
            continue
        m = HUNK_RE.match(line)
        if m and path:
            start = int(m.group(1))
            n = int(m.group(2)) if m.group(2) is not None else 1
            out[path].update(range(start, start + n))
    return out


def run_staged(root):
    """Only the lines this commit ADDS, which is what a hook should judge.

    Same reasoning as the spelling hook beside it: re-policing history would
    make every commit carry an unrelated diff, and a hook like that is
    bypassed within a day.

    BUT THE SCAN READS THE WHOLE STAGED FILE, not the diff hunks, and then
    keeps only the findings that land on an added line.  That is the fix for
    a disagreement this gate had with its own tree scan, found by it refusing
    the commit that introduced Details.md: a -U0 diff shows added lines
    without their surroundings, so a scan of the hunks alone cannot know it is
    inside a fenced code block.  Every fenced example in that file -
    `GET /api/runs`, `POST /api/run/delete`, the `AA:BB:CC:11:22:33` MAC
    placeholder, `2 NOT CHECKED` - came back as an undefined term while
    `acrocheck.py` with no arguments reported the same file clean.

    The spelling checker beside this one meets the same problem and answers it
    the other way, by not tracking fences and accepting the false positives.
    That is the right trade THERE, where a missed British spelling is the
    worse outcome.  Here the false positives land on every API example in
    every document, which is the gate that cries wolf and gets bypassed.
    Reading the staged blob costs one `git show` per changed file and removes
    the trade entirely: correct fence state AND added lines only.
    """
    terms, _ = load_glossary(root)
    diff = _git(['git', 'diff', '--cached', '--diff-filter=ACM', '-U0'])
    bad = []
    for path, lines in sorted(added_lines(diff).items()):
        if path == GLOSSARY or os.path.basename(path) == 'acrocheck.py':
            continue
        if not path.lower().endswith(MD_SUFFIXES):
            continue
        # The INDEX version, not the working tree: that is what is being
        # committed, and the two differ whenever a file was edited after
        # `git add`.
        staged = _git(['git', 'show', ':' + path])
        for term, off in candidates(staged):
            if term in terms:
                continue
            if line_of(staged, off) in lines and (path, term) not in bad:
                bad.append((path, term))
    if bad:
        print('Define these in %s - they are in lines you are adding:\n'
              % GLOSSARY)
        for path, term in bad:
            print('  %-44s %s' % (path, term))
        print('\n  python tools/acrocheck.py --list   shows the whole tree')
        return 1
    print('acrocheck: no undefined terms in the lines being added')
    return 0


CASES = [
    # (text, expect_flagged)  - a term absent from the glossary is flagged.
    ('The PSRR figure is poor.', True),
    ('The SMU answers.', False),               # in the test glossary
    ('Two SMUs answer.', False),               # plural of a known term
    ('Three PSRRs.', True),                    # plural of an unknown term
    ('`PSRR` in a code span.', False),
    ('An LTC2485 converter.', False),          # part number
    ('The RSTSR0 register.', False),           # register number
    ('An ADS131M04 converter.', False),        # part number, digits inside
    ('The DC2591A board.', False),             # part number with a letter tail
    ('An ESP32-S3 host.', False),              # hyphenated part number
    ('An LTC2655-H16 quad.', False),           # hyphenated option suffix
    ('A TO-92 package.', False),               # digits only after the hyphen
    ('Atmel SAM-BA.', True),                   # NOT a part number: no digit
    # I2C has a digit in the middle and would otherwise be excused as a part
    # number, which would mean the one abbreviation on every page of this
    # repository is the one nothing checks.  This case exists to prove the
    # exemption does not swallow it: flagged until acronyms.md defines it.
    ('I2C is a bus.', True),
    ('That is NOT the same.', False),          # emphasis
    ('BOTH halves answer.', False),            # emphasis
    ('The SHAPE of a curve.', False),          # emphasis
    ('outputs ARMED 0x01', False),             # emphasis
    ('See [the PSRR note](docs/PSRR.md).', True),   # text flagged, target not
    ('![a PSRR chart](docs/psrr.png)', True),
    ('ADC_TIMEOUT_MS is 400.', False),         # identifier, underscore-glued
    ('V_CE against I_C.', False),              # symbols, underscore-glued
    ('A 10 V step.', False),                   # single letter
    ('```\nPSRR inside a fence\n```', False),
    ('https://example.com/PSRR', False),       # inside a URL
    ('The PSRR and the PSRR again.', True),    # reported once, not twice
    ('A DUT and a PSRR.', True),               # two unknowns, both reported
    ('Plain prose with no terms at all.', False),
    ('See the README for a summary.', False),   # a file name, not a term
]


def selftest():
    terms = {'SMU': 'source-measure unit', 'DUT': 'device under test'}
    fails = 0
    for i, (text, expect) in enumerate(CASES):
        seen, got = set(), []
        for term, _ in candidates(text):
            if term in terms or term in seen:
                continue
            seen.add(term)
            got.append(term)
        flagged = bool(got)
        if flagged != expect:
            fails += 1
            print('FAIL case %d: expected %s, got %s for %r'
                  % (i, expect, got or 'nothing', text))
    # The two-unknowns case must report BOTH, not just the first.
    seen, got = set(), []
    for term, _ in candidates('A DUT and a PSRR.'):
        if term in {'SMU'} or term in seen:
            continue
        seen.add(term)
        got.append(term)
    if sorted(got) != ['DUT', 'PSRR']:
        fails += 1
        print('FAIL multi: expected DUT and PSRR, got %s' % got)
    # And the repeat case must report once.
    seen, got = set(), []
    for term, _ in candidates('The PSRR and the PSRR again.'):
        if term in seen:
            continue
        seen.add(term)
        got.append(term)
    if got != ['PSRR']:
        fails += 1
        print('FAIL repeat: expected one PSRR, got %s' % got)

    n = len(CASES) + 2
    fires = sum(1 for _, e in CASES if e)
    print('\n# %d case(s), %d failure(s); %d exist only to show it still fires'
          % (n, fails, fires))
    print('# RESULT %s' % ('pass' if not fails else 'FAIL'))
    return 1 if fails else 0


USAGE = """\
acrocheck.py [--staged | --first-use FILE... | --selftest | --list]

  (no option)   check every documented file in the tree
  --staged      check only the lines this commit adds
  --first-use   report first use of each term in the named files
  --selftest    run the built-in cases
  --list        list the files that would be checked

It takes no bare file arguments. To check one file, use --first-use, or
check the tree.
"""


def main():
    argv = sys.argv[1:]

    # REFUSE WHAT IS NOT UNDERSTOOD, rather than falling through to the
    # whole-tree scan. Every unrecognized argument used to be discarded
    # silently, so `acrocheck.py docs/MEASURED.md` scanned the default set
    # instead and printed a clean result - a clean result about files the
    # caller had not asked about. That happened twice in one session and was
    # read as the named file passing.
    known = {'--staged', '--selftest', '--list', '--first-use',
             '--help', '-h'}
    if '--first-use' in argv:
        extra = argv[:argv.index('--first-use')]
    else:
        extra = argv
    unknown = [a for a in extra if a not in known]
    if unknown:
        sys.stderr.write('acrocheck: unrecognized argument(s): %s\n'
                         % ' '.join(unknown))
        sys.stderr.write(USAGE)
        return 2
    if '--help' in argv or '-h' in argv:
        sys.stdout.write(USAGE)
        return 0

    if '--selftest' in argv:
        return selftest()
    root = repo_root()
    if '--staged' in argv:
        return run_staged(root)
    if '--first-use' in argv:
        paths = [a for a in argv[argv.index('--first-use') + 1:]
                 if not a.startswith('-')]
        if not paths:
            sys.stderr.write('acrocheck: --first-use needs at least one '
                             'file\n')
            return 2
        return run_first_use(root, paths)
    return run_tree(root, '--list' in argv)


if __name__ == '__main__':
    sys.exit(main())
