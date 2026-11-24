#!/usr/bin/env python3
"""Make BitBake select the `fork` start method explicitly. No root needed.

SPDX-License-Identifier: MIT

THE PROBLEM. This host runs Python 3.14, which changed the default
multiprocessing start method on Linux from `fork` to `forkserver`. The new
default pickles the object handed to the child, and BitBake 2.0 - the version
LmP's kirkstone release pins - keeps unpicklable lambdas in its parser state:

    _pickle.PicklingError: Can't pickle local object
        CoreRecipeInfo.init_cacheData.<locals>.<lambda>
    ...
    when serializing bb.cooker.Parser object

BitBake cannot parse one recipe on this host. It is not a configuration fault:
the build tool is older than the interpreter.

WHY NOT sitecustomize.py. That was tried first. BitBake's own environment
handling means `PYTHONPATH` set before `setup-environment` is discarded, and
the server process that does the parsing is not reliably reached that way
either. Patching the entry point puts the selection where it cannot be lost.

WHY NOT AN OLDER PYTHON. This release of the distribution carries only 3.14;
no older interpreter is installable from its repositories.

WHY FORK IS THE RIGHT CHOICE DESPITE BEING DEPRECATED. Python moved away from
it because forking a process holding threads or locks can deadlock the child.
This program was written for fork, has only ever run on fork, and fork is what
every supported host for this release uses. This restores the tested
configuration rather than opting into a new one.

THIS IS A LOCAL PATCH TO A FETCHED TREE. `repo sync` will revert it. It is
idempotent, so running it again after a sync is the fix. Recorded in
kernel/README.md so it is not a surprise later.
"""

import os
import shutil
import sys

MARKER = "# --- PortentaX8_BringUp: force the fork start method ---"

BLOCK = '''%s
# Python 3.14 defaults to the forkserver start method, which cannot pickle
# this BitBake's parser state. Select fork explicitly, before anything else
# imports multiprocessing and caches a context. See
# kernel/patch_bitbake_fork.py for why this is the tested configuration
# rather than a workaround.
import multiprocessing as _mp
try:
    if _mp.get_start_method(allow_none=True) != "fork":
        _mp.set_start_method("fork", force=True)
except (RuntimeError, ValueError) as _exc:
    sys.stderr.write("bitbake: could not select the fork start method: "
                     "%%s\\n" %% (_exc,))
# --- end PortentaX8_BringUp ---
''' % MARKER


def main(argv):
    path = argv[1] if len(argv) > 1 else os.path.expanduser(
        "~/lmp/bitbake/bin/bitbake")

    if not os.path.isfile(path):
        print(f"not found: {path}", file=sys.stderr)
        return 2

    with open(path, encoding="utf-8") as fh:
        text = fh.read()

    if MARKER in text:
        print("already patched")
        return 0

    # Insert after the last top-level `import sys`, so `sys` exists for the
    # error path and nothing has imported multiprocessing yet.
    lines = text.splitlines(keepends=True)
    insert_at = None
    for i, line in enumerate(lines):
        if line.strip() == "import sys":
            insert_at = i + 1
    if insert_at is None:
        print("could not find 'import sys' to anchor the patch", file=sys.stderr)
        return 1

    shutil.copyfile(path, path + ".prefork.bak")
    lines.insert(insert_at, BLOCK)

    with open(path, "w", encoding="utf-8", newline="") as fh:
        fh.writelines(lines)

    print(f"patched {path}")
    print(f"backup  {path}.prefork.bak")
    print("inserted after line", insert_at)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
