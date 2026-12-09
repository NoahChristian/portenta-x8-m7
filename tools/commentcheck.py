#!/usr/bin/env python3
"""Keep the firmware's comments short, and their pointers into docs/ live.

SPDX-License-Identifier: MIT

    python tools/commentcheck.py              check the tree
    python tools/commentcheck.py FILE...      check these files
    python tools/commentcheck.py --selftest   planted cases, then the tree

Two rules, over the C sources in m7/, m4/ and shared/:

  * no comment block longer than 20 lines. Reasoning and history go in
    docs/notes/<dir>/<stem>.md, and the comment keeps what the code does
    and the constraint that keeps it correct;
  * every `See docs/....md, "Heading".` names a file that exists and a
    heading in it, so moving a section cannot strand the comment citing it.

The vendored identity core is exempt: it must stay byte-identical to its
reference (tools/whoami_vendor_check.py).
"""

import os
import re
import subprocess
import sys

LIMIT = 20
ROOTS = ("m7/", "m4/", "shared/", "kernel/x8h7_host/")
EXEMPT = ("shared/whoami_core.c", "shared/whoami_core.h")
POINTER_RE = re.compile(r'See (docs/[\w./-]+\.md), "([^"]+)"')
HEAD_RE = re.compile(r"^#{1,6}\s+(.*?)\s*$", re.M)

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def comment_blocks(text):
    """(first line, line count, body) for each /* */ block."""
    out = []
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        if c in "\"'":
            j = i + 1
            while j < n and text[j] != c and text[j] != "\n":
                j += 2 if text[j] == "\\" else 1
            i = j + 1
        elif text.startswith("/*", i):
            j = text.find("*/", i + 2)
            j = n if j < 0 else j + 2
            first = text.count("\n", 0, i) + 1
            out.append((first, text.count("\n", i, j) + 1, text[i:j]))
            i = j
        elif text.startswith("//", i):
            j = text.find("\n", i)
            i = n if j < 0 else j
        else:
            i += 1
    return out


def headings(path, cache):
    if path not in cache:
        try:
            with open(os.path.join(REPO, path), encoding="utf-8") as fh:
                cache[path] = set(HEAD_RE.findall(fh.read()))
        except OSError:
            cache[path] = None
    return cache[path]


def check_text(name, text, cache):
    problems = []
    for first, count, body in comment_blocks(text):
        if count > LIMIT:
            problems.append("%s:%d: a comment of %d lines; the limit is %d. "
                            "Move the reasoning to docs/notes/ and point at it"
                            % (name, first, count, LIMIT))
        flat = re.sub(r"\s*\n\s*\*?\s*", " ", body)
        for doc, head in POINTER_RE.findall(flat):
            found = headings(doc, cache)
            if found is None:
                problems.append("%s:%d: points at %s, which does not exist"
                                % (name, first, doc))
            elif head not in found:
                problems.append('%s:%d: points at "%s" in %s, which has no '
                                "such heading" % (name, first, head, doc))
    return problems


def tree_files():
    out = subprocess.run(["git", "-C", REPO, "ls-files", "-co",
                          "--exclude-standard", "*.c", "*.h"],
                         capture_output=True, text=True, check=True).stdout
    return sorted(f for f in out.split()
                  if f.startswith(ROOTS) and f not in EXEMPT)


def check_files(files):
    cache, problems = {}, []
    for f in files:
        with open(os.path.join(REPO, f), encoding="utf-8") as fh:
            problems += check_text(f, fh.read(), cache)
    return problems


def selftest():
    cache = {"docs/x.md": {"Real heading"}}
    long_block = "/*\n" + " * line\n" * 25 + " */\nint a;\n"
    cases = [
        ("short comment", "/* fine */\nint a;\n", 0),
        ("a block of exactly the limit",
         "/*\n" + " * l\n" * (LIMIT - 2) + " */\n", 0),
        ("a pointer to a real heading",
         '/* See docs/x.md, "Real heading". */\n', 0),
        ("a pointer wrapped over two lines",
         '/* See docs/x.md,\n * "Real heading". */\n', 0),
        ("a comment marker inside a string", 'char *s = "/*";\n', 0),
        ("a block over the limit", long_block, 1),
        ("a block one over the limit",
         "/*\n" + " * l\n" * (LIMIT - 1) + " */\n", 1),
        ("a pointer to a missing heading",
         '/* See docs/x.md, "Gone". */\n', 1),
        ("a pointer to a missing file",
         '/* See docs/nowhere.md, "Real heading". */\n', 1),
    ]
    fails = 0
    for name, text, want in cases:
        got = len(check_text("case", text, dict(cache)))
        ok = got == want
        fails += not ok
        print("  %s %-36s %d problem(s)" % ("ok  " if ok else "FAIL", name, got))
    print("# %d case(s), %d failure(s); 4 of them exist to show a refusal"
          % (len(cases), fails))
    files = tree_files()
    problems = check_files(files)
    for p in problems:
        print("  " + p)
    print("# the tree: %d file(s), %d problem(s)" % (len(files), len(problems)))
    bad = fails or problems or not files
    print("# RESULT %s" % ("FAIL" if bad else "pass"))
    return 1 if bad else 0


def main(argv):
    if "--selftest" in argv:
        return selftest()
    files = argv or tree_files()
    problems = check_files(files)
    for p in problems:
        print(p)
    print("%d file(s), %d problem(s)" % (len(files), len(problems)))
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
