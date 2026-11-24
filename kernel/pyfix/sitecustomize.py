"""Restore the `fork` multiprocessing start method for BitBake.

SPDX-License-Identifier: MIT

WHY THIS EXISTS. This host runs Python 3.14, which changed the default
multiprocessing start method on Linux from `fork` to `forkserver`. The new
default has to pickle the object it hands to the child, and BitBake 2.0 - the
version LmP's kirkstone release pins - keeps unpicklable lambdas in its
parser state:

    _pickle.PicklingError: Can't pickle local object
        CoreRecipeInfo.init_cacheData.<locals>.<lambda>
    ...
    when serializing bb.cooker.Parser object

So bitbake cannot parse a single recipe on this host. It is not a
configuration fault and no amount of fixing bblayers.conf reaches it: the
build tool is older than the interpreter it is being run on.

WHAT THIS DOES. Python imports `sitecustomize` automatically at startup if it
is importable, so putting this directory on PYTHONPATH sets the start method
back to `fork` for the build shell and nothing else. No system packages are
changed, no interpreter is replaced, and removing the directory from
PYTHONPATH undoes it completely.

WHY FORK IS ACCEPTABLE HERE DESPITE BEING DEPRECATED. Python moved away from
it because forking a process that holds threads or locks can deadlock the
child. That risk is real in general - and this particular program was written
for fork, has always run on fork, and is what every supported Yocto host for
this release uses. Choosing it is restoring the tested configuration rather
than opting into a novel one.

The alternative was an older interpreter, which this release of the
distribution does not carry.
"""

import multiprocessing
import os
import sys

if sys.platform.startswith("linux"):
    try:
        if multiprocessing.get_start_method(allow_none=True) != "fork":
            multiprocessing.set_start_method("fork", force=True)
    except (RuntimeError, ValueError) as exc:  # pragma: no cover
        # Say so rather than failing silently: a build that then dies with an
        # unpicklable-object error should not look like a fresh mystery.
        print(f"sitecustomize: could not select the fork start method: {exc}",
              file=sys.stderr)

    if os.environ.get("LMP_PYFIX_VERBOSE"):
        print(f"sitecustomize: multiprocessing start method is "
              f"{multiprocessing.get_start_method(allow_none=True)}",
              file=sys.stderr)
