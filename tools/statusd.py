#!/usr/bin/env python3
"""A read-only status page served by the i.MX, reporting in the whoami format.

    python3 statusd.py [--port 8080] [--bind ::]
    python3 statusd.py --report     the whoami report alone, to standard output
    python3 statusd.py --once       the whole HTML page, to standard output
    python3 statusd.py --selftest   parse our own report back; no port, no board

RUNS ON THE BOARD, not on a host.

  /          the HTML page
  /whoami    the same facts as a conformant whoami report, text/plain

WHY THE WHOAMI FORMAT RATHER THAN SOMETHING AD HOC. This bench already has a
frozen grammar for "what are you", with reference readers in eleven languages
and a test corpus, and two other emitters on this board family already use it.
A second format would mean a second parser in every script that reads either.
The grammar is a label in character positions 1 to 11 and a value from
position 12, so parsing a line is a slice rather than a search for
whitespace.

THE GRAMMAR IS NOT REIMPLEMENTED HERE. `shared/whoami.py` is the vendored
reference emitter and parser, byte-identical to the one in the spec
repository, and this file calls it. Writing a second emitter is how two
implementations of one format drift apart, and the one that drifts is always
the hand-rolled copy.

SELF-CHECKED AGAINST THE REFERENCE PARSER. `--selftest` emits the report and
reads it back with the same vendored parser a consumer would use, then checks
every label fits the 10-character field and every counted block's count
matches the lines that follow. A format claim nobody verified is how a
malformed report ships.

IT SHOWS NO SECRET, AND THAT IS ENFORCED BY WHAT IT CANNOT RUN. The wireless
key lives in NetworkManager's profile store, reachable with `nmcli -s` or by
reading the profile file. Neither appears here, and every command is checked
against a fixed allowlist built at import time, so a key cannot be printed by
a page with no way to ask for one.

NO SHELL IS USED. Every command is a list passed to subprocess, so a value
read from the board can never become part of a command.

A FIELD THAT CANNOT BE READ SAYS SO, because a blank one gets believed. This
service has already published two false claims about the board by letting a
failed read fall through to a default: that the coprocessor would be reflashed
on every boot, while the hold was in force, and that no services were running
on a board running twenty-one. So a failed read carries its reason onto the
page, a count is never synthesized from a call that failed, and a value that
is genuinely absent is reported with what its absence means.
"""

import argparse
import os
import re
import shutil
import socket
import subprocess
import sys
import threading
import time

# NO http.server, NO socketserver, NO html. MEASURED ON THIS IMAGE, 2026-11-28:
# its python3 is 3.10.15 with a SPLIT standard library, and `html`,
# `socketserver`, `dataclasses` and `sqlite3` are absent. `http.server` imports
# `html` at module level, so it raises too. There is no opkg, rpm, dpkg, apk or
# pip on the image, so a missing module cannot be installed and is a constraint
# to design against rather than a dependency to add.
#
# What that costs is about forty lines: one accept loop, a bounded request
# read, and a five-replacement escape. What it buys is a service with no
# standard-library surface left to be missing, which is why this is not worth
# undoing if a later image ships the full set.

HERE = os.path.dirname(os.path.abspath(__file__))
# Deployed, the vendored grammar sits beside this file. In the repository it
# is in shared/, so both are tried - otherwise the selftest would exercise a
# different import than the service does.
for _cand in (HERE, os.path.join(os.path.dirname(HERE), "shared")):
    if os.path.isdir(_cand) and _cand not in sys.path:
        sys.path.insert(0, _cand)

# The vendored grammar. Its absence is reported rather than raised, because a
# status page that cannot serve its identity block is still worth serving for
# everything else - and a traceback at import time would take the whole
# service down for one missing file.
try:
    import whoami
    WHOAMI_ERR = None
except Exception as exc:                                  # noqa: BLE001
    whoami = None
    WHOAMI_ERR = "%s: %s" % (type(exc).__name__, exc)

REFRESH = 10
SERVICE_VERSION = "0.1.0"

# NOT YET IN whoami-registry/tokens.txt. The registry holds portenta-x8-m7 and
# portenta-x8-m4; the Linux core is a third emitter on this board and has no
# line there. Registering it is a one-line change in a repository this file
# does not touch, so the report carries the gap as a note instead of implying
# a contract that has not been agreed.
APPID_TOKEN = "portenta-x8-linux"
APPID_REGISTERED = False

# Interpreters, compilers and build tools worth reporting, with the argument
# each one answers a version on. The argument differs per tool - `go version`
# takes no dashes and `java -version` writes to stderr - so a single
# "--version" for everything would report absent tools as present and broken.
TOOLS = (
    ("python3", ["python3", "--version"]),
    ("python2", ["python2", "--version"]),
    ("pip3", ["pip3", "--version"]),
    ("perl", ["perl", "-e", "print $^V"]),
    ("bash", ["bash", "--version"]),
    # -W version, not --version: this image's awk is not GNU awk and answers
    # the long form with "unrecognized option", which the page then printed as
    # if it were a version string. -W version is understood by both.
    ("awk", ["awk", "-W", "version"]),
    ("gcc", ["gcc", "--version"]),
    ("g++", ["g++", "--version"]),
    ("cc", ["cc", "--version"]),
    ("clang", ["clang", "--version"]),
    ("make", ["make", "--version"]),
    ("cmake", ["cmake", "--version"]),
    ("ld", ["ld", "--version"]),
    ("node", ["node", "--version"]),
    ("ruby", ["ruby", "--version"]),
    ("lua", ["lua", "-v"]),
    ("java", ["java", "-version"]),
    ("go", ["go", "version"]),
    ("rustc", ["rustc", "--version"]),
    ("git", ["git", "--version"]),
    ("openssl", ["openssl", "version"]),
    ("docker", ["docker", "--version"]),
    ("openocd", ["openocd", "--version"]),
    ("systemctl", ["systemctl", "--version"]),
)

PKG_MANAGERS = (
    ("opkg", ["opkg", "--version"]),
    ("rpm", ["rpm", "--version"]),
    ("dpkg", ["dpkg", "--version"]),
    ("apk", ["apk", "--version"]),
)

# The complete set of programs this service may execute, fixed at import.
# Anything absent is refused before execution, which is what keeps the
# wireless key out of reach: no tool that can read it is in here.
ALLOWED = ({"ip", "iw", "uptime", "systemctl", "timedatectl"}
           | {argv[0] for _, argv in TOOLS}
           | {argv[0] for _, argv in PKG_MANAGERS})


# Where to look for a program when PATH does not name it.
#
# MEASURED, AND IT WAS A REAL DEFECT. `ip` and `iw` live in /usr/sbin on this
# image, which is not on the PATH of the unprivileged account the service runs
# as. The first deployment therefore served a page whose every network field
# read "not installed" while the service itself looked healthy - the hardware
# addresses were there, because those come from sysfs, so the page was
# plausible and wrong. Resolving against a fixed list removes the dependence
# on an inherited PATH.
BIN_DIRS = ("/usr/sbin", "/sbin", "/usr/bin", "/bin",
            "/usr/local/sbin", "/usr/local/bin")


# ------------------------------------------------------------------ caching
#
# WHY THIS EXISTS, AND WHY IT IS NOT "MAKE THE PROBES FASTER". Timed on the
# board 2026-11-29 by importing this module there and calling each gather:
#
#   interfaces 14   routing 7    resolvers 1   wireless 17
#   services 55     toolchains 319   coprocessor 302   reflash_state 37
#   sum of medians        752 ms
#   report_lines()        736 ms
#   page()               1492 ms
#
# `page()` cost almost exactly twice the sum, because `report_lines()` gathers
# every section for the report text and `page()` then gathered every section
# AGAIN for the HTML tables. **The duplicate was the larger half of the cost**,
# and no amount of making an individual probe faster would have found it: each
# one was already as fast as the thing it asks.
#
# THREE LIFETIMES, EACH FROM WHAT THE VALUE ANSWERS:
#
#   LIVE (5s)      addresses, routes, services, temperature. Long enough that
#                  one request gathers once instead of twice, short enough
#                  that the answer is never older than a page which refreshes
#                  itself every 10 seconds.
#   SLOW (30s)     the coprocessor version. The read blocks and then fails on
#                  this image - the kernel waits on the inter-chip link and
#                  returns a timeout after about 300 ms - so it is the single
#                  most expensive thing on the page and the thing least likely
#                  to have changed. Its age is printed.
#   STATIC (1h)    the toolchain inventory, which answers what this image
#                  contains and cannot change while the image is running. Its
#                  age is printed.
#
# THE AGE IS SHOWN FOR ANYTHING KEPT LONGER THAN THE REFRESH, because a page
# that presents a cached answer as a current one is the defect this file keeps
# finding elsewhere. A reader can see which figures were taken now and which
# were taken a while ago.
LIVE_TTL = 5.0
SLOW_TTL = 30.0
STATIC_TTL = 3600.0

_CACHE = {}
_CACHE_LOCK = threading.Lock()


def cached(seconds):
    """Keep a gather's result for `seconds`, and remember when it was taken.

    THE VALUE IS COMPUTED OUTSIDE THE LOCK, so two requests arriving together
    may both compute it. That is deliberate: these are read-only probes and
    computing one twice is harmless, while holding a lock across a 300 ms
    kernel read would make every request wait for whichever arrived first.
    """
    def wrap(fn):
        key = fn.__name__

        def inner(*args):
            now = time.time()
            with _CACHE_LOCK:
                hit = _CACHE.get(key)
                if hit is not None and now - hit[0] < seconds:
                    return hit[1]
            value = fn(*args)
            with _CACHE_LOCK:
                _CACHE[key] = (time.time(), value)
            return value

        inner.__name__ = key
        inner.__doc__ = fn.__doc__
        inner.uncached = fn
        inner.ttl = seconds
        return inner
    return wrap


def cache_age(name):
    """Seconds since `name`'s value was taken, or None if it never has been."""
    with _CACHE_LOCK:
        hit = _CACHE.get(name)
    return None if hit is None else time.time() - hit[0]


def age_note(name):
    """' (measured Ns ago)' when a value is old enough for that to matter."""
    age = cache_age(name)
    if age is None or age < 1.0:
        return ""
    if age < 90:
        return " (measured %ds ago)" % int(age)
    return " (measured %dm ago)" % int(age / 60)


def cache_clear():
    """Drop every kept value. For the selftest, and for a reload."""
    with _CACHE_LOCK:
        _CACHE.clear()


def which_abs(name):
    """Absolute path of a program, PATH first and then the fixed list."""
    found = shutil.which(name)
    if found:
        return found
    for d in BIN_DIRS:
        cand = os.path.join(d, name)
        if os.path.isfile(cand) and os.access(cand, os.X_OK):
            return cand
    return None


def run(args, timeout=6, strict=False):
    """Run one allowed program. Returns (output, reason-it-failed).

    `strict` makes a non-zero exit a failure whatever was printed. It exists
    because the lenient default MANUFACTURED A FALSE FACT: `systemctl
    list-units` failed with "Transport endpoint is not connected" on stderr,
    the lenient path returned that text as output, nothing in it parsed as a
    unit, and the page reported "0 running, 0 failed" for a board with
    twenty-two running services. Version banners still need the lenient path,
    since several write to stderr and exit non-zero while having answered.

    The allowlist is checked against the BARE NAME, and the name is then
    resolved to an absolute path for execution. Checking a resolved path
    against the list would let a directory ordering decide whether a program
    is permitted.
    """
    if args[0] not in ALLOWED:
        return None, "refused: %s is not in the allowed list" % args[0]
    exe = which_abs(args[0])
    if exe is None:
        return None, "not installed"
    args = [exe] + list(args[1:])
    try:
        p = subprocess.run(args, capture_output=True, timeout=timeout,
                           text=True, errors="replace")
    except subprocess.TimeoutExpired:
        return None, "timed out after %ss" % timeout
    except OSError as exc:
        return None, "could not run: %s" % exc
    # Several version flags write to stderr and exit non-zero while still
    # having answered, so output is preferred over the exit status here.
    text = (p.stdout or "") + (p.stderr or "")
    if strict and p.returncode != 0:
        first = next((l for l in text.splitlines() if l.strip()), "no message")
        return None, "exit %d: %s" % (p.returncode, oneline(first, 120))
    if not text.strip():
        return None, "exit %d with no output" % p.returncode
    return text, None


def readfile(path, limit=64 * 1024):
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as fh:
            return fh.read(limit).strip(), None
    except FileNotFoundError:
        return None, "absent: %s" % path
    except PermissionError:
        return None, "not readable by this service"
    except OSError as exc:
        return None, "could not read: %s" % exc


def dt_string(name):
    val, err = readfile("/proc/device-tree/" + name)
    if val is None:
        return None, err
    return val.replace("\x00", " ").strip(), None


def oneline(text, limit=200):
    """Collapse to a single line. A value containing a newline would break the
    grammar by making its remainder look like a new label."""
    if text is None:
        return ""
    s = re.sub(r"[\x00-\x1f\x7f]+", " ", str(text)).strip()
    s = re.sub(r"\s{2,}", " ", s)
    return s[:limit]


def first_version_line(text):
    """The first non-empty line of a version banner, trimmed."""
    for line in (text or "").splitlines():
        if line.strip():
            return oneline(line, 120)
    return ""


# ---------------------------------------------------------------- collectors

def uptime_seconds():
    up, err = readfile("/proc/uptime")
    if up is None:
        return None, err
    try:
        return int(float(up.split()[0])), None
    except (ValueError, IndexError):
        return None, "unexpected contents in /proc/uptime"


def fmt_uptime(secs):
    d, rem = divmod(secs, 86400)
    h, rem = divmod(rem, 3600)
    m, s = divmod(rem, 60)
    return "%dd %02d:%02d:%02d" % (d, h, m, s)


@cached(LIVE_TTL)
def interfaces():
    """One record per interface: hardware address, addresses, lease, carrier."""
    out = []
    base = "/sys/class/net"
    try:
        names = sorted(os.listdir(base))
    except OSError as exc:
        return [], "could not list %s: %s" % (base, exc)

    addr_text, addr_err = run(["ip", "-o", "addr", "show"])
    for n in names:
        if n == "lo":
            continue
        d = {"name": n}
        d["mac"], _ = readfile("%s/%s/address" % (base, n))
        d["operstate"], _ = readfile("%s/%s/operstate" % (base, n))
        carrier, _ = readfile("%s/%s/carrier" % (base, n))
        d["carrier"] = {"1": "yes", "0": "no"}.get(carrier, carrier or "n/a")
        d["wireless"] = os.path.isdir("%s/%s/wireless" % (base, n))
        v4, v6, lease, dynamic = [], [], None, False
        if addr_text:
            for line in addr_text.splitlines():
                f = line.split()
                if len(f) < 4 or f[1] != n:
                    continue
                if f[2] == "inet":
                    v4.append(f[3])
                    dynamic = dynamic or (" dynamic " in " " + line + " ")
                    m = re.search(r"valid_lft (\d+)sec", line)
                    if m:
                        lease = int(m.group(1))
                elif f[2] == "inet6" and " link " not in " " + line + " ":
                    v6.append(f[3])
        d["v4"], d["v6"], d["dynamic"], d["lease"] = v4, v6, dynamic, lease
        out.append(d)
    return out, addr_err


@cached(LIVE_TTL)
def routing():
    text, err = run(["ip", "route", "show", "default"])
    if text is None:
        return [], err
    rows, best = [], None
    for line in text.splitlines():
        if not line.strip():
            continue
        m_dev = re.search(r"dev (\S+)", line)
        m_met = re.search(r"metric (\d+)", line)
        m_via = re.search(r"via (\S+)", line)
        metric = int(m_met.group(1)) if m_met else 0
        rows.append({"dev": m_dev.group(1) if m_dev else "?",
                     "via": m_via.group(1) if m_via else "on-link",
                     "metric": metric,
                     "proto": "dhcp" if " proto dhcp" in line else
                              ("static" if " proto static" in line
                               else "other")})
        if best is None or metric < best:
            best = metric
    for r in rows:
        r["active"] = (r["metric"] == best)
    return rows, None


@cached(LIVE_TTL)
def resolvers():
    text, err = readfile("/etc/resolv.conf")
    if text is None:
        return [], [], err
    # DEDUPLICATED, ORDER KEPT. This file carried every server twice on the
    # board, because more than one writer appends to it, and a list that
    # repeats itself reads as eight resolvers when there are four.
    def uniq(seq):
        seen, out = set(), []
        for item in seq:
            if item not in seen:
                seen.add(item)
                out.append(item)
        return out

    return (uniq(re.findall(r"^nameserver\s+(\S+)", text, re.M)),
            uniq(re.findall(r"^(?:search|domain)\s+(.+)$", text, re.M)), None)


@cached(LIVE_TTL)
def wireless():
    if not os.path.isdir("/sys/class/ieee80211"):
        return {"state": "no 802.11 device registered by the kernel"}, None
    text, err = run(["iw", "dev"])
    if text is None:
        return {}, err
    m = re.search(r"Interface (\S+)", text)
    if not m:
        return {}, "no wireless interface listed by iw"
    iface = m.group(1)
    link, err = run(["iw", "dev", iface, "link"])
    if link is None:
        return {}, err
    if "Not connected" in link:
        return {"iface": iface,
                "state": "NOT associated - the radio is up and idle, so "
                         "nothing is wrong with it"}, None
    d = {"iface": iface, "state": "associated"}
    for key, pat in (("ap", r"Connected to (\S+)"),
                     ("ssid", r"SSID: (.+)"),
                     ("freq", r"freq: (\d+)"),
                     ("signal", r"signal: (.+)"),
                     ("rx", r"rx bitrate: (.+)"),
                     ("tx", r"tx bitrate: (.+)")):
        mm = re.search(pat, link)
        if mm:
            d[key] = oneline(mm.group(1))
    if "freq" in d:
        try:
            mhz = int(d["freq"])
            ch = (mhz - 2407) // 5 if 2412 <= mhz <= 2484 else None
            d["freq"] = "%d MHz%s" % (mhz, " (channel %d)" % ch if ch else "")
        except ValueError:
            pass
    return d, None


@cached(LIVE_TTL)
def services():
    """Running and failed systemd services.

    Returns (running_lines, counts, error). The lines are the opaque body of a
    counted block, so their shape is this file's choice; the count is what a
    reader relies on.
    """
    run_text, run_err = run(["systemctl", "list-units", "--type=service",
                             "--state=running", "--no-pager", "--no-legend",
                             "--plain"], timeout=15, strict=True)
    fail_text, fail_err = run(["systemctl", "list-units", "--type=service",
                               "--state=failed", "--no-pager", "--no-legend",
                               "--plain"], timeout=15, strict=True)
    err = run_err or fail_err
    if err:
        # A count of zero would be a claim. There is no board on which no
        # service is running, so reporting the failure is the only honest
        # answer available.
        return [], None, err

    def names(text):
        out = []
        for line in (text or "").splitlines():
            f = line.split()
            if not f or not f[0].endswith(".service"):
                continue
            unit = f[0][: -len(".service")]
            desc = " ".join(f[4:]) if len(f) > 4 else ""
            out.append((unit, oneline(desc, 90)))
        return out

    running = names(run_text)
    failed = names(fail_text)
    width = max([len(u) for u, _ in running] + [1]) if running else 1
    lines = ["%-*s  %s" % (width, u, d) for u, d in running]
    counts = {"running": len(running), "failed": len(failed),
              "failed_names": [u for u, _ in failed]}
    return lines, counts, None


@cached(STATIC_TTL)
def toolchains():
    """Which interpreters, compilers and build tools this image actually has."""
    found, missing = [], []
    for name, argv in TOOLS:
        path = which_abs(argv[0])
        if path is None:
            missing.append(name)
            continue
        text, err = run(argv)
        ver = first_version_line(text) if text else None
        # SOME BUILDS HAVE NO VERSION FLAG AT ALL. This image's awk answers
        # both --version and -W version with a complaint about the option, and
        # printing that complaint in the version column reads as though the
        # probe is broken rather than as though the tool has nothing to say.
        if ver and re.search(r"unrecognized option|option .* is ignored|"
                             r"invalid option|unknown option", ver, re.I):
            ver = "present; this build reports no version"
        if not ver:
            ver = "present; version unreadable: %s" % err
        found.append((name, path, ver))

    extra = []
    if which_abs("python3"):
        # Where the interpreter would import from and install to. A version
        # alone does not say whether a package can be added, which is the
        # question that matters when deciding what may run on the board.
        code = ("import sys,sysconfig,importlib.util as u;"
                "print(sys.executable);"
                "print(sys.prefix);"
                "print(sysconfig.get_paths().get('purelib',''));"
                "print('yes' if u.find_spec('pip') else 'no');"
                "print('yes' if u.find_spec('venv') else 'no')")
        text, err = run(["python3", "-I", "-c", code])
        if text:
            f = [ln.strip() for ln in text.splitlines() if ln.strip()]
            labels = ["executable", "prefix", "site-packages", "pip module",
                      "venv module"]
            extra = list(zip(labels, f))
        else:
            extra = [("python3 detail", "could not read: %s" % err)]

    pkg = []
    for name, argv in PKG_MANAGERS:
        if which_abs(argv[0]):
            text, _ = run(argv)
            pkg.append((name, first_version_line(text) or "present"))
    return found, missing, extra, pkg


@cached(LIVE_TTL)
def clocks():
    """Both real-time clocks, and which one anything should believe.

    THE TWO ARE NOT INTERCHANGEABLE AND ONE OF THEM LIES. rtc0 is this
    processor's own, in the secure non-volatile storage block: the kernel
    reads it at boot and writes it back once network time is synchronized, so
    it is the authoritative clock. rtc1 is the coprocessor's, reached over the
    inter-chip link, and the firmware this board carries answers a date
    request with a constant - measured 2026-11-29: minute, hour and day all
    fixed at 15 with month and year zero, and only the seconds byte
    advancing. A set is accepted and discarded.

    It is on the page because its reading is PLAUSIBLE rather than obviously
    broken: a date in 2000 looks like a clock that has lost its backup rather
    than one that was never implemented, and anything timestamping with it
    would produce records that look merely stale.
    """
    rows = []
    base = "/sys/class/rtc"

    # THE THIRD ELEMENT OF A ROW IS AN ERROR, NOT A NOTE, and the renderer
    # puts "could not read" in front of it and drops the value entirely. The
    # first version of this section passed its explanations there, so every
    # clock was reported unreadable while its reading sat right beside the
    # code that discarded it. Annotations go in a row keyed "note", which is
    # this file's existing convention for exactly that.
    sync, serr = run(["timedatectl", "show", "-p", "NTPSynchronized",
                      "--value"], 8)
    rows.append(("network time synchronized",
                 (sync or "").strip() or None, serr))

    if not os.path.isdir(base):
        return rows + [("clocks", None, "absent: " + base)]

    for d in sorted(os.listdir(base)):
        name, _ = readfile("%s/%s/name" % (base, d))
        date, derr = readfile("%s/%s/date" % (base, d))
        clock, cerr = readfile("%s/%s/time" % (base, d))
        hcto, _ = readfile("%s/%s/hctosys" % (base, d))
        label = "%s (%s)" % (d, (name or "unnamed").split()[0])

        if date is None or clock is None:
            rows.append((label, None, derr or cerr or "unreadable"))
            continue

        date, clock = date.strip(), clock.strip()
        rows.append((label, "%s %s" % (date, clock), None))

        notes = []
        if (hcto or "").strip() == "1":
            notes.append("the system clock is set from this one at boot")
        if not os.path.exists("%s/%s/wakealarm" % (base, d)):
            notes.append("it cannot arm a wake alarm, so it cannot bring the "
                         "board back from a suspend")
        # The stub answers with these exact fields. Saying so beats leaving a
        # reader to judge whether a date in 2000 is plausible.
        if clock.startswith("15:15") or date.startswith("2000-01-15"):
            notes.append("this reading is a constant, not a clock: the "
                         "coprocessor firmware accepts a set, stores "
                         "nothing, and advances only the seconds")
        for n in notes:
            rows.append(("note", n))
    return rows


@cached(SLOW_TTL)
def coprocessor():
    rows = []
    # THIS READ BLOCKS AND THEN FAILS, every time, on this image. The attribute
    # is answered over the inter-chip link, whose kernel driver speaks a
    # different framing than the resident firmware, so the kernel waits for a
    # reply that never comes and returns ETIMEDOUT. It is read in a thread with
    # a deadline because a page that stalls on it is a page nobody loads, and
    # the delay would otherwise be charged to the whole service.
    box = {}

    def _read():
        box["v"], box["e"] = readfile("/sys/kernel/x8h7_firmware/version")

    t = threading.Thread(target=_read, daemon=True)
    t.start()
    t.join(2.0)
    if t.is_alive():
        ver, err = None, ("the read did not return within 2s; this attribute "
                          "is answered over the inter-chip link, which is "
                          "silent on this image")
    else:
        ver, err = box.get("v"), box.get("e")
    if err:
        rows.append(("Cortex-M7 firmware version", None, err))
    elif not ver:
        rows.append(("Cortex-M7 firmware version",
                     "EMPTY, and expected on this image: the version is read "
                     "over the inter-chip link, whose kernel driver speaks a "
                     "different framing than the resident firmware, so the "
                     "read returns nothing", None))
    else:
        rows.append(("Cortex-M7 firmware version", ver, None))
    rows.append(reflash_state())
    return rows


# Where the image ships the hold, and where a local override would shadow it.
# Both are world readable, so this does not depend on the privilege of the
# account the service runs as.
HOLD_SHIPPED = "/usr/lib/systemd/system/stm32h7-program.service.d/hold-m7.conf"
HOLD_LOCAL = "/etc/systemd/system/stm32h7-program.service.d/hold-m7.conf"


@cached(LIVE_TTL)
def reflash_state():
    """Is the automatic coprocessor reflash held? Three answers, not two.

    THIS REPORTED THE OPPOSITE OF THE TRUTH ONCE. The first version asked
    systemctl for the effective ExecStart and treated the absence of the words
    "held by local policy" as proof the reflash was ACTIVE. Under the transient
    account the unit runs as, systemctl returns no usable ExecStart - so the
    page announced that the coprocessor would be reflashed on every boot while
    the hold was in force. An unreadable field became a positive claim about
    hardware, which is the one direction this must never fail in.

    So each answer now needs its own evidence, and "cannot tell" is a result.
    """
    text, err = run(["systemctl", "show", "-p", "ExecStart", "-p",
                     "DropInPaths", "stm32h7-program.service"], strict=True)
    exec_line = ""
    if text:
        for line in text.splitlines():
            if line.startswith("ExecStart="):
                exec_line += line
    if "held by local policy" in exec_line:
        return ("automatic reflash", "HELD, so no erase cycle per boot", None)
    if "argv[]=" in exec_line or "path=" in exec_line:
        # A real ExecStart was returned and it is not the hold.
        return ("automatic reflash",
                "ACTIVE, so this service reflashes the coprocessor on a "
                "version mismatch every boot", None)

    # systemctl could not answer. Fall back to the files themselves, which say
    # what WOULD take effect, and label the answer as the weaker evidence it is.
    shipped = os.path.isfile(HOLD_SHIPPED)
    local = os.path.isfile(HOLD_LOCAL)
    why = err or "systemctl returned no ExecStart to this account"
    if local:
        body, _ = readfile(HOLD_LOCAL)
        held = bool(body) and "held by local policy" in body
        return ("automatic reflash",
                "from the drop-in files rather than from systemd (%s): a local "
                "override exists in /etc and it %s the hold"
                % (why, "IS" if held else "is NOT"), None)
    if shipped:
        return ("automatic reflash",
                "from the drop-in files rather than from systemd (%s): the "
                "image's own hold is in place and nothing in /etc shadows it, "
                "so the reflash is held" % why, None)
    return ("automatic reflash", None,
            "%s, and neither drop-in file is present, so whether the reflash "
            "is held cannot be determined from here" % why)


@cached(LIVE_TTL)
def thermal():
    rows, base = [], "/sys/class/thermal"
    if not os.path.isdir(base):
        return [("thermal zones", None, "absent: " + base)]
    for z in sorted(os.listdir(base)):
        if not z.startswith("thermal_zone"):
            continue
        t, terr = readfile("%s/%s/temp" % (base, z))
        name, _ = readfile("%s/%s/type" % (base, z))
        if t is None:
            rows.append((name or z, None, terr))
        else:
            try:
                rows.append((name or z, "%.1f C" % (int(t) / 1000.0), None))
            except ValueError:
                rows.append((name or z, t, None))
    return rows or [("thermal zones", "none present", None)]


def hottest():
    for label, val, err in thermal():
        if val and val.endswith(" C"):
            return "%s %s" % (val, label)
    return ""


# ------------------------------------------------------------ whoami report

def field(label, value):
    """One report line. The label occupies character positions 1 to 11 and
    the value starts at position 12, which is what makes parsing a slice."""
    lab = str(label)
    if len(lab) > 10:
        raise ValueError("label %r is longer than the 10-character field; a "
                         "value hard against its label forces every reader "
                         "back to guessing where the boundary is" % lab)
    return "%-11s%s" % (lab, oneline(value))


def report_lines():
    """The whoami report as a list of lines, or a one-line explanation."""
    if whoami is None:
        return ["the vendored whoami grammar could not be imported: %s"
                % WHOAMI_ERR]

    secs, up_err = uptime_seconds()
    model, _ = dt_string("model")
    compat, _ = dt_string("compatible")
    osr, _ = readfile("/etc/os-release")
    pretty = ""
    if osr:
        m = re.search(r'^PRETTY_NAME="?([^"\n]+)"?', osr, re.M)
        pretty = m.group(1) if m else ""
    kern, _ = readfile("/proc/version")
    krel = kern.split(" (")[0].replace("Linux version ", "") if kern else ""

    try:
        built = time.strftime("%b %d %Y %H:%M:%S",
                              time.localtime(os.path.getmtime(
                                  os.path.abspath(__file__))))
        built += "   (this service, interpreted rather than compiled)"
    except OSError as exc:
        built = "unknown: %s" % exc

    pyver = "%d.%d.%d" % sys.version_info[:3]
    info = {
        "token": APPID_TOKEN,
        "fw": SERVICE_VERSION,
        "project": "Portenta X8 bring-up, the i.MX 8M Mini Linux core",
        "board": "arduino-portenta-x8/imx8mm/ca53",
        "built": built,
        "uptime": fmt_uptime(secs) if secs is not None
                  else "unknown: %s" % up_err,
        "attest": "none",
    }
    lines = whoami.emit(info, requested_major=1)

    # Recommended spellings, then extras. Order is fixed so two captures of
    # this board can be compared with a line-by-line difference.
    lines.append(field("hostname", socket.gethostname()))
    lines.append(field("image", pretty or "unknown"))
    lines.append(field("core", "Linux %s, Python %s   (neither compiled by "
                                "this service)" % (krel or "?", pyver)))
    lines.append(field("model", model or "unknown"))
    lines.append(field("compat", compat or "unknown"))

    ifs, _ = interfaces()
    for d in ifs:
        if d["name"] == "docker0":
            continue
        val = "%s  hw %s  %s" % (
            d["operstate"] or "?", d["mac"] or "none",
            ", ".join(d["v4"]) or "no address")
        if d["lease"] is not None:
            val += "  lease %dm%02ds%s" % (
                d["lease"] // 60, d["lease"] % 60,
                "" if d["dynamic"] else " static")
        lines.append(field(d["name"][:10], val))

    routes, _ = routing()
    for r in routes:
        lines.append(field("gateway", "%s via %s metric %d, by %s%s"
                           % (r["dev"], r["via"], r["metric"], r["proto"],
                              "   (carrying traffic)" if r["active"] else "")))

    ns, search, _ = resolvers()
    if ns:
        lines.append(field("resolver", ", ".join(ns)
                           + ("   (search %s)" % " ".join(search)
                              if search else "")))

    w, w_err = wireless()
    if w_err:
        lines.append(field("wireless", "could not read: %s" % w_err))
    elif w.get("state") == "associated":
        lines.append(field("wireless", "%s on %s, %s, rx %s, tx %s"
                           % (w.get("iface", "?"), w.get("freq", "?"),
                              w.get("signal", "?"), w.get("rx", "?"),
                              w.get("tx", "?"))))
    else:
        lines.append(field("wireless", w.get("state", "unknown")))

    for label, val, err in coprocessor():
        key = "m7fw" if "firmware" in label else "reflash"
        # The collectors already phrase their own failures, so prefixing again
        # produced "could not read: could not read: ..." on the board.
        lines.append(field(key, val if val else err))

    temp = hottest()
    if temp:
        lines.append(field("cputemp", temp))

    svc_lines, counts, svc_err = services()
    if svc_err or counts is None:
        lines.append(field("services", "could not enumerate units: %s"
                           % (svc_err or "no counts returned")))
    else:
        lines.append(field("services", "%d running, %d failed%s"
                           % (counts["running"], counts["failed"],
                              "   (" + ", ".join(counts["failed_names"]) + ")"
                              if counts["failed_names"] else "")))

    found, missing, extra, pkg = toolchains()
    lines.append(field("toolchain", "%d of %d probed tools present%s"
                       % (len(found), len(TOOLS), age_note("toolchains"))))
    lines.append(field("pkgmgr", ", ".join(n for n, _ in pkg)
                       or "none - packages cannot be added or queried here"))

    # Counted blocks last. Each is capped below the parser's own per-block
    # limit, and a truncation says so on its final line rather than quietly
    # shortening the list.
    cap = whoami.MAX_SPECIAL - 1

    def capped(body, what):
        if len(body) > cap:
            return body[:cap] + ["... %d more %s not listed; the block limit "
                                 "is %d lines" % (len(body) - cap, what, cap)]
        return body

    if svc_err:
        block = whoami.special("x8.services",
                               ["could not list units: %s" % svc_err])
    else:
        block = whoami.special("x8.services", capped(svc_lines, "services"))
    lines += block or [field("special", "0 x8.services.unavailable")]

    tool_body = []
    width = max([len(n) for n, _, _ in found] + [1]) if found else 1
    for name, path, ver in found:
        tool_body.append("%-*s  %-28s  %s" % (width, name, path, ver))
    for label, val in extra:
        tool_body.append("%-*s  %s" % (width, "python3." + label, val))
    if missing:
        tool_body.append("absent: " + ", ".join(missing))
    block = whoami.special("x8.toolchain", capped(tool_body, "tools"))
    lines += block or [field("special", "0 x8.toolchain.unavailable")]

    note = []
    if not APPID_REGISTERED:
        note.append("appid %s is NOT yet in whoami-registry/tokens.txt; the "
                    "registry holds portenta-x8-m7 and portenta-x8-m4 and has "
                    "no line for the Linux core" % APPID_TOKEN)
    note.append("reset and previous are omitted rather than guessed: this "
                "image keeps no persistent journal, so no record of the "
                "previous run survives a restart")
    note.append("this image's clock starts at a fixed past date every boot "
                "and is corrected afterwards, so an early-boot timestamp is "
                "not trustworthy")
    lines += whoami.special("note.operator", note)

    return lines


def report_text():
    return "\n".join(report_lines()) + "\n"


# ---------------------------------------------------------------- rendering

CSS = """
:root { color-scheme: light dark; }
body { font: 14px/1.5 ui-monospace, "Cascadia Mono", Consolas, monospace;
       margin: 0; padding: 1.5rem; background: Canvas; color: CanvasText; }
h1 { font-size: 1.15rem; margin: 0 0 .25rem; }
h2 { font-size: .95rem; margin: 1.75rem 0 .4rem; padding-bottom: .2rem;
     border-bottom: 1px solid color-mix(in srgb, CanvasText 25%, Canvas); }
.sub { opacity: .7; margin: 0 0 .5rem; }
table { border-collapse: collapse; width: 100%; max-width: 76rem; }
td, th { text-align: left; vertical-align: top; padding: .25rem .7rem .25rem 0;
         border-bottom: 1px solid color-mix(in srgb, CanvasText 12%, Canvas); }
th { font-weight: 600; opacity: .75; font-size: .85rem; }
td.k { width: 17rem; opacity: .8; }
pre { overflow-x: auto; padding: .8rem; margin: 0;
      background: color-mix(in srgb, CanvasText 6%, Canvas);
      border: 1px solid color-mix(in srgb, CanvasText 18%, Canvas); }
.err { color: #b4433a; }
@media (prefers-color-scheme: dark) { .err { color: #ff8a7e; } }
.note { opacity: .65; font-style: italic; }
.on { font-weight: 700; }
.off { opacity: .55; }
.pill { display: inline-block; padding: 0 .45rem; border-radius: .6rem;
        font-size: .8rem; border: 1px solid currentColor; }
a { color: inherit; }
footer { margin-top: 2rem; opacity: .6; font-size: .85rem; }
"""


def esc(v):
    """Escape for HTML text and for a double-quoted attribute.

    Stands in for html.escape, which this image does not ship. The ampersand
    must be replaced FIRST or the replacements rewrite each other's output and
    `<` becomes `&amp;lt;` on the page.
    """
    s = str(v)
    for bad, good in (("&", "&amp;"), ("<", "&lt;"), (">", "&gt;"),
                      ('"', "&quot;"), ("'", "&#x27;")):
        s = s.replace(bad, good)
    return s


def kv_table(rows):
    out = ["<table>"]
    for item in rows:
        if len(item) == 2:
            key, val, err = item[0], item[1], None
        else:
            key, val, err = item
        if err:
            cell = '<span class="err">could not read &mdash; %s</span>' % esc(err)
        elif key == "note":
            cell = '<span class="note">%s</span>' % esc(val)
        else:
            cell = esc(val)
        out.append('<tr><td class="k">%s</td><td>%s</td></tr>'
                   % (esc(key), cell))
    out.append("</table>")
    return "".join(out)


def page():
    p = ['<!doctype html><html lang="en"><head><meta charset="utf-8">',
         '<meta name="viewport" content="width=device-width,initial-scale=1">',
         '<meta http-equiv="refresh" content="%d">' % REFRESH,
         "<title>Portenta X8 status</title><style>%s</style></head><body>" % CSS,
         "<h1>Portenta X8 &mdash; board status</h1>",
         '<p class="sub">Served by the i.MX 8M Mini. Read only; no value on '
         'this page is a credential.</p>']

    p.append("<h2>Identity report</h2>")
    # "COLUMNS" MEANT CHARACTER POSITIONS AND WAS READ AS TABLE COLUMNS.
    # Reported by the owner: the sentence sat above a fixed-width block on a
    # page whose every other section is a two-column table, so "columns 1 to
    # 11" invited counting columns in a table and finding two. The format is
    # the point of the grammar - a label padded to a fixed width means a
    # reader can slice a line instead of parsing it - so the sentence stays,
    # saying which kind of column it means.
    p.append('<p class="sub">The block below is fixed-width, which is what '
             'the whoami grammar is for: each line carries its label in '
             'character positions 1 to 11 and its value from position 12, so '
             'a reader can slice a line rather than parse it. The same text '
             'on its own is at <a href="/whoami">/whoami</a>.</p>')
    p.append("<pre>%s</pre>" % esc(report_text()))

    p.append("<h2>Network interfaces</h2>")
    ifs, err = interfaces()
    if err:
        p.append('<p class="err">could not read addresses &mdash; %s</p>'
                 % esc(err))
    p.append("<table><tr><th>interface</th><th>state</th><th>carrier</th>"
             "<th>hardware address</th><th>addresses</th>"
             "<th>lease remaining</th></tr>")
    for d in ifs:
        v4 = "<br>".join(esc(a) for a in d["v4"]) or \
             '<span class="off">none</span>'
        v6 = "<br>".join('<span class="off">%s</span>' % esc(a)
                         for a in d["v6"])
        if d["lease"] is None:
            lease = '<span class="off">%s</span>' % (
                "static or none" if d["v4"] else "n/a")
        else:
            mins, secs = divmod(d["lease"], 60)
            lease = "%dm %ds%s" % (mins, secs,
                                   "" if d["dynamic"] else " (not dynamic)")
        p.append('<tr><td>%s%s</td><td class="%s">%s</td><td>%s</td>'
                 "<td>%s</td><td>%s%s</td><td>%s</td></tr>"
                 % (esc(d["name"]),
                    ' <span class="pill">radio</span>' if d["wireless"] else "",
                    "on" if d["operstate"] == "up" else "off",
                    esc(d["operstate"] or "?"), esc(d["carrier"]),
                    esc(d["mac"] or "none"), v4, ("<br>" + v6) if v6 else "",
                    lease))
    p.append("</table>")
    p.append('<p class="note">A lease is borrowed. An address with a countdown '
             'above can change, so a script should prefer the hostname.</p>')

    p.append("<h2>Default route</h2>")
    routes, err = routing()
    if err:
        p.append('<p class="err">could not read routes &mdash; %s</p>'
                 % esc(err))
    else:
        p.append("<table><tr><th>interface</th><th>gateway</th><th>metric</th>"
                 "<th>assigned by</th><th></th></tr>")
        for r in routes:
            p.append('<tr><td class="%s">%s</td><td>%s</td><td>%d</td>'
                     "<td>%s</td><td>%s</td></tr>"
                     % ("on" if r["active"] else "off", esc(r["dev"]),
                        esc(r["via"]), r["metric"], esc(r["proto"]),
                        '<span class="pill">carrying traffic</span>'
                        if r["active"] else ""))
        p.append("</table>")
        p.append('<p class="note">The lowest metric wins. When the preferred '
                 'interface loses its carrier its route leaves with it and the '
                 'next one takes over unprompted.</p>')

    p.append("<h2>Services running on the Linux core</h2>")
    svc_lines, counts, svc_err = services()
    if svc_err:
        p.append('<p class="err">could not list units &mdash; %s</p>'
                 % esc(svc_err))
    else:
        p.append('<p class="sub">%d running, %d failed.%s</p>'
                 % (counts["running"], counts["failed"],
                    " Failed: " + esc(", ".join(counts["failed_names"]))
                    if counts["failed_names"] else ""))
        p.append("<pre>%s</pre>" % esc("\n".join(svc_lines)))

    p.append("<h2>Interpreters, compilers and build tools%s</h2>"
             % esc(age_note("toolchains")))
    found, missing, extra, pkg = toolchains()
    p.append("<table><tr><th>tool</th><th>path</th><th>version</th></tr>")
    for name, path, ver in found:
        p.append("<tr><td>%s</td><td>%s</td><td>%s</td></tr>"
                 % (esc(name), esc(path), esc(ver)))
    p.append("</table>")
    if extra:
        p.append("<h2>Python environment</h2>")
        p.append(kv_table([(k, v) for k, v in extra]))
    p.append(kv_table([
        ("package managers", ", ".join("%s (%s)" % (n, v) for n, v in pkg)
         or "none present, so packages cannot be added or queried here"),
        ("probed and absent", ", ".join(missing) or "none"),
    ]))

    p.append("<h2>STM32H747 coprocessor%s</h2>" % esc(age_note("coprocessor")))
    p.append(kv_table(coprocessor()))

    p.append("<h2>Real-time clocks%s</h2>" % esc(age_note("clocks")))
    p.append(kv_table(clocks()))

    p.append("<h2>Temperature</h2>")
    p.append(kv_table(thermal()))

    p.append("<footer>generated %s &middot; refreshes every %ds &middot; "
             "live figures kept %gs, the coprocessor read %gs, the tool "
             "inventory %gm, and anything older than this page says so "
             "&middot; x8status %s</footer>"
             % (esc(time.strftime("%Y-%m-%d %H:%M:%S %Z")), REFRESH,
                LIVE_TTL, SLOW_TTL, STATIC_TTL / 60,
                esc(SERVICE_VERSION)))
    p.append("</body></html>")
    return "".join(p)


MAX_REQUEST = 8192          # bytes of request line and headers accepted
REQUEST_TIMEOUT = 15        # seconds a single connection may occupy a thread

# What each path serves. A fixed table rather than a dispatch chain, so the
# set of things reachable from the network is one object to read.
ROUTES = {
    "/": ("text/html; charset=utf-8", page),
    "/index.html": ("text/html; charset=utf-8", page),
    "/whoami": ("text/plain; charset=utf-8", report_text),
}


def log(msg):
    # One line per request on stderr, which the journal collects. Silence
    # would make a service that is running and refusing look identical to one
    # that is not running at all.
    sys.stderr.write("%s %s\n" % (time.strftime("%H:%M:%S"), msg))
    sys.stderr.flush()


def http_response(status, ctype, body, extra=""):
    raw = body.encode("utf-8", "replace")
    head = ("HTTP/1.1 %s\r\n"
            "Server: x8status/%s\r\n"
            "Content-Type: %s\r\n"
            "Content-Length: %d\r\n"
            "Cache-Control: no-store\r\n"
            "Connection: close\r\n%s\r\n"
            % (status, SERVICE_VERSION, ctype, len(raw), extra))
    return head.encode("ascii", "replace") + raw


def read_request(conn):
    """Read the request line and headers, bounded. Returns (method, path).

    The read is capped and the connection is timed out, so a client that opens
    a socket and never finishes a request cannot hold a thread or grow the
    buffer without limit.
    """
    buf = b""
    while b"\r\n\r\n" not in buf and b"\n\n" not in buf:
        if len(buf) >= MAX_REQUEST:
            return None, None
        chunk = conn.recv(1024)
        if not chunk:
            break
        buf += chunk
    first = buf.split(b"\n", 1)[0].decode("latin-1").strip()
    parts = first.split()
    if len(parts) < 2:
        return None, None
    return parts[0].upper(), parts[1]


def serve_one(conn, addr):
    try:
        conn.settimeout(REQUEST_TIMEOUT)
        method, target = read_request(conn)
        if method is None:
            conn.sendall(http_response("400 Bad Request", "text/plain",
                                       "could not read a request line\n"))
            log("%s malformed request" % addr[0])
            return
        path = target.split("?")[0]
        if method not in ("GET", "HEAD"):
            conn.sendall(http_response("405 Method Not Allowed", "text/plain",
                                       "this service only reads\n",
                                       extra="Allow: GET, HEAD\r\n"))
            log("%s %s %s -> 405" % (addr[0], method, path))
            return
        if path not in ROUTES:
            conn.sendall(http_response(
                "404 Not Found", "text/plain",
                "only %s are served\n" % ", ".join(sorted(ROUTES))))
            log("%s %s %s -> 404" % (addr[0], method, path))
            return
        ctype, build = ROUTES[path]
        try:
            body = build()
        except Exception as exc:                          # noqa: BLE001
            # A collector that raises must not take the service down, and the
            # reply must say so rather than returning a blank page that reads
            # as "nothing is wrong here".
            log("%s %s %s -> 500 %s: %s"
                % (addr[0], method, path, type(exc).__name__, exc))
            conn.sendall(http_response(
                "500 Internal Server Error", "text/plain",
                "building this page failed: %s: %s\n" % (type(exc).__name__, exc)))
            return
        resp = http_response("200 OK", ctype, body)
        if method == "HEAD":
            resp = resp.split(b"\r\n\r\n", 1)[0] + b"\r\n\r\n"
        conn.sendall(resp)
        log("%s %s %s -> 200 (%d bytes)" % (addr[0], method, path, len(body)))
    except socket.timeout:
        log("%s timed out before finishing a request" % addr[0])
    except OSError as exc:
        log("%s connection failed: %s" % (addr[0], exc))
    finally:
        try:
            conn.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        conn.close()


def serve_forever(bind, port):
    # THE FAMILY FOLLOWS THE BIND ADDRESS, AND THE DEFAULT ACCEPTS BOTH.
    # Measured 2026-12-01, before this was so: the responder advertises this
    # host with an IPv6 address as well as an IPv4 one, and a listener on
    # 0.0.0.0 answers only the second. A client resolving the name reached
    # port 8080 over IPv6 first, found nothing bound there, waited, and
    # retried over IPv4 - so fetching /whoami by name cost 4170 ms where the
    # same fetch by address cost 90 ms, and every caller using the name paid
    # it. The name is the handle this board is meant to be reached by, because
    # its addresses come from a lease.
    #
    # An AF_INET6 socket with IPV6_V6ONLY cleared accepts both families on one
    # descriptor, so IPv4 callers keep working and arrive with addresses in
    # the ::ffff:0:0/96 form.
    family = socket.AF_INET6 if ":" in bind else socket.AF_INET
    srv = socket.socket(family, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    if family == socket.AF_INET6:
        # CLEARED EXPLICITLY RATHER THAN ASSUMED. Where this option is set,
        # the socket carries IPv6 alone and every IPv4 caller is refused -
        # which is the larger half of the callers on this bench. The failure
        # is reported rather than raised, because a service that still answers
        # IPv6 is worth starting and a traceback here would answer nobody.
        try:
            srv.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_V6ONLY, 0)
        except OSError as exc:
            log("could not clear IPV6_V6ONLY: IPv4 callers will be refused"
                " on this socket: %s" % exc)
    srv.bind((bind, port))
    srv.listen(16)
    log("x8status %s listening on %s:%d" % (SERVICE_VERSION, bind, port))
    try:
        while True:
            try:
                conn, addr = srv.accept()
            except OSError as exc:
                log("accept failed: %s" % exc)
                continue
            t = threading.Thread(target=serve_one, args=(conn, addr),
                                 daemon=True)
            t.start()
    except KeyboardInterrupt:
        pass
    finally:
        srv.close()


def selftest_cache():
    """The keeping of values, checked without touching the board's probes.

    Each case exists because getting it wrong produces a page that still
    renders: a cache that never hits leaves the duplicate gather in place, one
    that never expires serves yesterday's answer as today's, and one that
    reports no age presents a kept value as a fresh one.
    """
    fails = []
    cache_clear()
    calls = {"n": 0}

    @cached(0.4)
    def probe():
        calls["n"] += 1
        return ("value", calls["n"])

    first = probe()
    second = probe()
    if calls["n"] != 1:
        fails.append("a second call within the lifetime recomputed: %d calls"
                     % calls["n"])
    if first is not second:
        fails.append("the kept value was not the same object")

    time.sleep(0.5)
    third = probe()
    if calls["n"] != 2:
        fails.append("a call after the lifetime did not recompute: %d calls"
                     % calls["n"])
    if third is first:
        fails.append("the expired value was served again")

    # The age has to be readable and has to grow.
    if cache_age("probe") is None:
        fails.append("no age was recorded for a value that was computed")
    if cache_age("never-computed-anything") is not None:
        fails.append("an age was reported for a value never computed")
    if age_note("probe") != "":
        fails.append("a value under a second old was annotated as old: %r"
                     % age_note("probe"))
    with _CACHE_LOCK:
        _CACHE["probe"] = (time.time() - 42, ("value", 1))
    if "42s ago" not in age_note("probe"):
        fails.append("a 42-second-old value was not reported as such: %r"
                     % age_note("probe"))
    with _CACHE_LOCK:
        _CACHE["probe"] = (time.time() - 7200, ("value", 1))
    if "120m ago" not in age_note("probe"):
        fails.append("a two-hour-old value was not reported in minutes: %r"
                     % age_note("probe"))

    # Every gather that costs anything has to be kept, or the duplicate
    # gather comes back the next time someone adds a section to the page.
    for name in ("interfaces", "routing", "resolvers", "wireless", "services",
                 "thermal", "reflash_state", "coprocessor", "toolchains"):
        fn = globals().get(name)
        if not hasattr(fn, "ttl"):
            fails.append("%s is gathered without being kept, so the report "
                         "and the page would each pay for it" % name)
    if getattr(toolchains, "ttl", 0) <= REFRESH:
        fails.append("the tool inventory is kept no longer than the page "
                     "refresh, which is the case this was written for")
    if getattr(coprocessor, "ttl", 0) <= LIVE_TTL:
        fails.append("the coprocessor read is kept no longer than a live "
                     "figure, and it is the most expensive probe here")

    cache_clear()
    if cache_age("probe") is not None:
        fails.append("clearing left a value behind")
    print("# cache: %d case(s), %d failure(s)" % (14, len(fails)))
    for f in fails:
        print("  FAIL " + f)
    return fails


def selftest():
    """Emit the report and read it back with the vendored reference parser."""
    fails = selftest_cache()
    if whoami is None:
        print("FAIL: the vendored whoami grammar did not import: %s"
              % WHOAMI_ERR)
        return 1

    lines = report_lines()
    text = "\n".join(lines) + "\n"
    print("# report is %d lines, %d bytes" % (len(lines), len(text)))

    if len(lines) > whoami.MAX_LINES:
        fails.append("the report is %d lines, past the parser's limit of %d"
                     % (len(lines), whoami.MAX_LINES))

    # The preamble, which has the same grammar in every schema version.
    if not lines[0].startswith("schema "):
        fails.append("line 1 is not the schema line: %r" % lines[0][:40])
    if not lines[1].startswith("speaks "):
        fails.append("line 2 is not the speaks line: %r" % lines[1][:40])

    # Every label must fit the 10-character field, skipping the opaque bodies
    # of counted blocks - a line inside a block is whatever its source put
    # there and is explicitly not a label grid.
    i, n = 0, len(lines)
    while i < n:
        line = lines[i]
        label = line[:11].rstrip()
        if label == "special":
            m = re.match(r"(\d+) (\S+)$", line[11:].strip())
            if not m:
                fails.append("malformed special header: %r" % line)
                i += 1
                continue
            count, tag = int(m.group(1)), m.group(2)
            if "." not in tag:
                fails.append("block tag %r has no owned prefix" % tag)
            if i + 1 + count > n:
                fails.append("block %s claims %d lines but only %d follow"
                             % (tag, count, n - i - 1))
            i += 1 + count
            continue
        if len(label) > 10:
            fails.append("label %r is longer than 10 characters" % label)
        if label and line[11:12] == " ":
            # Not fatal, but it means the value was padded and a reader
            # trimming column 12 onward gets a different string than intended.
            pass
        i += 1

    # parse() RAISES rather than returning a status, and `fields` is a list of
    # pairs rather than a mapping. Both were got wrong in the first draft of
    # this check: a membership test against the list would have passed for any
    # label whose name happened to appear, and a missing exception handler
    # would have turned a rejected report into a traceback instead of a named
    # failure. Use the parser's own accessor.
    try:
        rep = whoami.parse(text)
    except whoami.WhoamiError as exc:
        fails.append("the reference parser rejected our own report: %s" % exc)
    else:
        print("# reference parser: schema %s, speaks %s, %d field(s), "
              "%d block(s)%s"
              % (rep.schema, rep.speaks, rep.fields_seen, rep.special_blocks,
                 " REFUSAL" if rep.refusal else ""))
        if rep.refusal:
            fails.append("the report parsed as a refusal, which means the "
                         "body never arrived")
        for req in ("appid", "project", "board", "built", "uptime", "attest"):
            if not rep.has(req):
                fails.append("required field %r did not survive the round "
                             "trip" % req)

    if fails:
        print("\n%d failure(s):" % len(fails))
        for f in fails:
            print("  " + f)
        return 1
    print("# RESULT pass")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--port", type=int, default=8080)
    # `::` serves both families, per the note in serve_forever. Pass an IPv4
    # address to serve that family alone; a value carrying a colon selects
    # IPv6 and, with IPV6_V6ONLY cleared, carries IPv4 callers with it.
    ap.add_argument("--bind", default="::")
    ap.add_argument("--once", action="store_true",
                    help="print the HTML page and exit; no port is opened")
    ap.add_argument("--report", action="store_true",
                    help="print the whoami report and exit")
    ap.add_argument("--selftest", action="store_true",
                    help="parse our own report with the reference parser")
    args = ap.parse_args()

    if args.selftest:
        return selftest()
    if args.report:
        sys.stdout.write(report_text())
        return 0
    if args.once:
        sys.stdout.write(page())
        return 0

    serve_forever(args.bind, args.port)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
