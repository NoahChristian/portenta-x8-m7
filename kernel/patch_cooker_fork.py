#!/usr/bin/env python3
"""Give BitBake's recipe parser an explicit fork context. No root needed.

SPDX-License-Identifier: MIT

THE PROBLEM, once more with the detail that matters. Python 3.14 defaults to
the `forkserver` start method on Linux, which pickles the object handed to the
child. BitBake 2.0's parser cannot be pickled:

    _pickle.PicklingError: Can't pickle local object
        CoreRecipeInfo.init_cacheData.<locals>.<lambda>
    ...
    when serializing bb.cooker.Parser object

WHAT DID NOT WORK, AND WHY IT IS WORTH RECORDING. Two earlier attempts set the
start method globally - a `sitecustomize.py` on PYTHONPATH, then a patch to
`bitbake/bin/bitbake` itself. Neither helped, because the recipe parsing does
not happen in the process either of those touched: BitBake runs a separate
server process, and that is where the Parser is created. Setting a default in
the client reaches nothing.

So this patches the object that actually fails, in the file that creates it.

WHY ALL FOUR SITES AND NOT JUST THE CLASS. A queue created in one context and
handed to a process started in another is not guaranteed to work; the context
owns the handle types. `Parser`, its base-class call, and both queues it is
given therefore all come from the same explicit fork context.

THIS IS A LOCAL PATCH TO A FETCHED TREE. `repo sync` reverts it. Idempotent,
so re-running after a sync is the fix. Recorded in kernel/README.md.
"""

import os
import shutil
import sys

MARKER = "_bb_fork_ctx"

CTX_DEF = '''
# --- PortentaX8_BringUp: explicit fork context ---
# Python 3.14 defaults to `forkserver`, which cannot pickle the Parser below.
# This BitBake was written for fork and has only ever run on fork. See
# kernel/patch_cooker_fork.py.
_bb_fork_ctx = multiprocessing.get_context("fork")
# --- end PortentaX8_BringUp ---
'''

EDITS = [
    ("class Parser(multiprocessing.Process):",
     "class Parser(_bb_fork_ctx.Process):"),
    ("        multiprocessing.Process.__init__(self)",
     "        _bb_fork_ctx.Process.__init__(self)"),
    ("multiprocessing.Queue(maxsize=self.num_processes)",
     "_bb_fork_ctx.Queue(maxsize=self.num_processes)"),
    ("self.result_queue = multiprocessing.Queue()",
     "self.result_queue = _bb_fork_ctx.Queue()"),
]


def main(argv):
    path = argv[1] if len(argv) > 1 else os.path.expanduser(
        "~/lmp/bitbake/lib/bb/cooker.py")

    if not os.path.isfile(path):
        print(f"not found: {path}", file=sys.stderr)
        return 2

    with open(path, encoding="utf-8") as fh:
        text = fh.read()

    if MARKER in text:
        print("already patched")
        return 0

    missing = [old for old, _ in EDITS if old not in text]
    if missing:
        print("these lines were not found, so this BitBake differs from the "
              "one this patch was written for:", file=sys.stderr)
        for m in missing:
            print("  " + m, file=sys.stderr)
        return 1

    shutil.copyfile(path, path + ".prefork.bak")

    # Define the context after the import block, before first use.
    anchor = "import multiprocessing\n"
    if anchor not in text:
        print("no 'import multiprocessing' to anchor the context definition",
              file=sys.stderr)
        return 1
    text = text.replace(anchor, anchor + CTX_DEF, 1)

    for old, new in EDITS:
        text = text.replace(old, new)

    with open(path, "w", encoding="utf-8", newline="") as fh:
        fh.write(text)

    print(f"patched {path}")
    print(f"backup  {path}.prefork.bak")
    for _, new in EDITS:
        print("  now: " + new.strip())
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
