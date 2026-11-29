#!/usr/bin/env python3
"""Give this board a persistent store, so a reset leaves a record.

SPDX-License-Identifier: MIT

    x8pstore.py show       what the loader and the kernel have now
    x8pstore.py install    build and install the overlay, set the loader up
    x8pstore.py verify     prove the region exists and survives a reboot
    x8pstore.py revert     put the loader environment back
    x8pstore.py --selftest no board needed

WHY THERE IS NO STORE TODAY. `CONFIG_PSTORE_RAM=y` and `/sys/fs/pstore` is
mounted, and there is no backing region: no `ramoops` node anywhere in the
device tree. So a reset keeps nothing, which is why the light sleep state's
reset is still undiagnosed - it restarts the board and destroys its own
evidence.

THREE WAYS TO GET A REGION, AND WHY THIS IS THE ONE.

  a) `mem=` on the kernel command line, carving the top of memory, with
     `ramoops.mem_address` pointing into the carve. REJECTED, and this is a
     measurement rather than a preference: the loader relocates itself to the
     top of the memory the device tree declares, and its configuration here
     is CONFIG_SYS_MALLOC_LEN=0x8000000 with CONFIG_STACK_SIZE=0x1000000 -
     128 MiB of heap and 16 MiB of stack. A region carved off the top of
     memory is inside the loader's own footprint, so every reboot would run
     through it. Clearing it would mean giving up about 160 MiB.

  b) Replacing the device tree on the shared boot partition. REJECTED
     because both banks load it, so a bad one takes out the whole board, and
     this board has no local console to recover through.

  c) A device tree OVERLAY, which is what this does. The stock boot script
     applies overlays with `${ovlload} ... && fdt apply`, so an overlay that
     fails to load is SKIPPED and the boot continues. The file lives in the
     bank's own filesystem, so the two banks can differ. The one loader
     variable this changes is revertible from Linux.

WHERE THE REGION GOES, AND WHY NOT SOMEWHERE ROUNDER. 0x50000000, which is
256 MiB into a 2 GiB space that starts at 0x40000000. The loader loads the
kernel at 0x40400000, the device tree at 0x43000000 and overlay scratch at
0x43600000, and relocates itself to the top. 0x50000000 is clear of the load
addresses below it and about 1.6 GiB below the loader's own area.

A COLD POWER CYCLE STILL LOSES IT, and that is the hardware, not a defect
here: the region is ordinary memory that nothing refreshes while the board is
off. What it survives is a reset - a panic, a watchdog, a reboot - which is
every case this was wanted for.
"""

import argparse
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import x8bank  # noqa: E402  - same directory, deliberate

OVERLAY = "ov_pstore_ramoops"
OVLPATH = "/boot/devicetree"
REGION = 0x50000000
SIZE = 0x100000
RECORD = 0x20000

# ERROR CORRECTION IS OFF, AND THAT IS A MEASUREMENT.
#
# The first working region was built with `ecc-size = <16>`. It registered,
# the kernel accepted it, /dev/pmsg0 appeared - and after a reboot pstore held
# nothing at all: not the marker written to /dev/pmsg0, and not the console
# zone, which is written continuously while the board runs.
#
# The log says why, eight times on every boot, once per zone:
#
#   ramoops: uncorrectable error in header
#
# On a first boot that is correct and expected - the region holds whatever was
# in memory. On the SECOND boot the zones ramoops itself had just written
# should verify. They did not, which points at the correction code rather than
# at the address: a header written with an error-correcting code that the same
# driver then cannot verify is discarded every time, and the store is
# permanently empty while looking healthy.
#
# The direct test - write a pattern to the physical address and read it back
# after a reset - could not be run: /dev/mem refuses a reserved region here
# with CONFIG_STRICT_DEVMEM, so it would have proved nothing either way.
#
# Without correction, a single flipped bit in a record is read as data rather
# than rejected. For a crash log that is the better trade: a slightly corrupt
# panic message is worth having and a rejected one is not.
ECC = 0

# The overlay targets /reserved-memory by path rather than by a label,
# because this device tree's label for it is not something an overlay can
# count on across image versions, and the path is fixed by the binding.
#
# #address-cells AND #size-cells ARE DECLARED, both <2>, matching the base
# tree - the OP-TEE reservations there carry 16-byte reg properties, which is
# two address cells and two size cells.
#
# A first version left them out, on the reasoning that the target node
# already has them and redeclaring is one more thing that can disagree. dtc
# then validated the fragment against ITS OWN defaults of 2 and 1 and warned
# that a 16-byte reg has an invalid length. The bytes were right and would
# have merged correctly, because a property is just bytes and the base node's
# cells decide how they are read - but the warning says the region is
# malformed, so the next person to read it has to re-derive all of the above
# before they can carry on.
OVERLAY_DTS = """/dts-v1/;
/plugin/;

/ {
    fragment@0 {
        target-path = "/reserved-memory";
        __overlay__ {
            #address-cells = <2>;
            #size-cells = <2>;

            pstore_ramoops: ramoops@%(addr)x {
                compatible = "ramoops";
                reg = <0x00 0x%(addr)x 0x00 0x%(size)x>;
                record-size  = <0x%(record)x>;
                console-size = <0x%(record)x>;
                pmsg-size    = <0x%(record)x>;
                ecc-size     = <%(ecc)d>;
            };
        };
    };
};
""" % {"addr": REGION, "size": SIZE, "record": RECORD, "ecc": ECC}


def overlay_text(region=None):
    """The overlay source, optionally at a different address.

    THE ADDRESS IS A PARAMETER BECAUSE IT HAD TO BE TESTED. The region at
    0x50000000 registered and kept nothing across a reset, and that has two
    very different causes: something else writing there, or the memory itself
    not surviving a reset on this part. Trying a second address well clear of
    the first separates them, and nothing else available here does - /dev/mem
    refuses a reserved region, so the pattern test that would settle it
    directly cannot run.
    """
    if region is None:
        return OVERLAY_DTS
    return OVERLAY_DTS.replace("%x" % REGION, "%x" % region)


def plan_overlays(current, carrier_custom):
    """What `overlays` should become, and whether anything needs writing.

    THE LOADER REBUILDS `overlays` AT EVERY BOOT unless `carrier_custom` is
    set - `bootcmd_ovl_auto_detect` reads the carrier name and overwrites the
    list. So appending to `overlays` alone would be undone on the next boot,
    silently, and the overlay would simply never be applied again.

    Returns (new_overlays, pairs_to_write). `pairs_to_write` is empty when
    everything is already as it should be, so install is idempotent.
    """
    names = (current or "").split()
    pairs = []
    if OVERLAY not in names:
        names = names + [OVERLAY]
        pairs.append(("overlays", " ".join(names)))
    if (carrier_custom or "") == "":
        # Set to the overlay's own name rather than to 1, so that anyone
        # reading the environment later can see WHY auto-detection was
        # pinned, without having to find this file.
        pairs.append(("carrier_custom", OVERLAY))
    return " ".join(names), pairs


def show(board):
    names = ["overlays", "carrier_custom", "som_ovl", "mid_ovl", "max_ovl",
             "ovlpath", "ovlload", "ovltype", "ovldev", "ovlpart"]
    env, err = board.getenv(names)
    if err:
        print("could not read the loader environment: %s" % err)
        return 1
    print("loader environment:")
    for n in names:
        v = env.get(n)
        print("  %-15s %s" % (n, "<unset>" if v is None else v))

    out, _ = board.sudo(
        "echo '--- pstore'; findmnt -no TARGET,FSTYPE /sys/fs/pstore; "
        "ls -1 /sys/fs/pstore | wc -l; "
        "echo '--- ramoops in the running tree'; "
        "ls -d /proc/device-tree/reserved-memory/ramoops* 2>/dev/null "
        "|| echo none; "
        "echo '--- what the kernel said'; "
        "dmesg | grep -iE 'ramoops|pstore' | head -6")
    print("")
    print(out.strip())
    print("")
    print("  an empty 'what the kernel said' with no ramoops node is the")
    print("  state this tool exists to change")
    return 0


def install(board):
    print("== 1. building the overlay on the board ==")
    # dtc is on the board, so the overlay is compiled where it is used and
    # there is no cross-built artifact to keep in step with anything.
    src = "/tmp/%s.dts" % OVERLAY
    out, rc = board.sudo("command -v dtc >/dev/null || "
                         "{ echo 'no dtc on the board'; exit 1; }")
    if rc != 0:
        print("  %s" % out.strip())
        return 1

    # Written with printf rather than a shell redirection of a quoted blob:
    # the text contains braces, angle brackets and semicolons, and this
    # project has lost content to nested-shell quoting more than once.
    sftp = board.client.open_sftp()
    with sftp.open(src, "wb") as fh:
        fh.write(overlay_text().encode("utf-8"))
    sftp.close()
    print("  source written to %s" % src)

    out, rc = board.sudo("dtc -@ -I dts -O dtb -o /tmp/%s.dtbo %s 2>&1"
                         % (OVERLAY, src))
    print("  dtc said: %s" % (out.strip() or "nothing, which is success"))
    if rc != 0:
        print("  REFUSING to install an overlay that did not compile")
        return 1

    # PROVE THE COMPILED OVERLAY SAYS WHAT THE SOURCE SAID, by reading it
    # back rather than trusting dtc's exit code. A dtbo that compiled and
    # describes the wrong region would be applied without complaint.
    out, rc = board.sudo("fdtget -t x /tmp/%s.dtbo /fragment@0/__overlay__/ramoops@%x reg 2>&1"
                         % (OVERLAY, REGION))
    print("  region in the compiled overlay: %s" % out.strip())
    want = ["0", "%x" % REGION, "0", "%x" % SIZE]
    got = out.strip().split()
    if got != want:
        print("  MISMATCH: wanted %s" % " ".join(want))
        print("  REFUSING to install it")
        return 1
    print("  matches the source")

    print("")
    print("== 2. installing it where the loader looks ==")
    out, rc = board.sudo("install -m 644 /tmp/%s.dtbo %s/%s.dtbo && "
                         "ls -l %s/%s.dtbo"
                         % (OVERLAY, OVLPATH, OVERLAY, OVLPATH, OVERLAY))
    print("  %s" % out.strip())
    if rc != 0:
        return 1

    print("")
    print("== 3. the loader environment ==")
    env, err = board.getenv(["overlays", "carrier_custom"])
    if err:
        print("  could not read it: %s" % err)
        return 1
    print("  before: overlays=%s" % env.get("overlays"))
    print("          carrier_custom=%s" % env.get("carrier_custom"))
    new, pairs = plan_overlays(env.get("overlays"), env.get("carrier_custom"))
    if not pairs:
        print("  already set; nothing written")
    else:
        for k, v in pairs:
            print("  writing %s=%s" % (k, v))
        ok, err = board.setenv(pairs)
        if not ok:
            print("  FAILED: %s" % err)
            return 1
        env2, _ = board.getenv(["overlays", "carrier_custom"])
        print("  after:  overlays=%s" % env2.get("overlays"))
        print("          carrier_custom=%s" % env2.get("carrier_custom"))
        if env2.get("overlays") != new:
            print("  READ BACK DIFFERENT from what was written - stop here")
            return 1

    print("")
    print("  reboot, then run `x8pstore.py verify`.")
    print("  If the board does not come back, the overlay failed to APPLY")
    print("  rather than to load, which the boot script cannot skip. Recover")
    print("  by booting the other bank, whose filesystem has no such overlay.")
    return 0


def verify(board, reboot=True):
    print("== the region, as the kernel sees it ==")
    out, _ = board.sudo(
        "echo 'node:'; ls -d /proc/device-tree/reserved-memory/ramoops* "
        "2>/dev/null || echo '  none'; "
        "echo 'kernel log:'; dmesg | grep -iE 'ramoops|pstore' | head -8; "
        "echo 'pstore mount:'; findmnt -no TARGET,FSTYPE /sys/fs/pstore; "
        "echo 'pmsg device:'; ls -l /dev/pmsg0 2>&1")
    print(out.strip())

    if "ramoops" not in out:
        print("")
        print("FAILED: no ramoops region. The overlay did not take effect.")
        print("  Check that it is in the bank's %s and that `overlays`"
              % OVLPATH)
        print("  names it and `carrier_custom` is set, with `show`.")
        return 1

    if not reboot:
        return 0

    print("")
    print("== does it survive a reset ==")
    # PMSG RATHER THAN A CRASH, for the first proof. Writing a line and
    # finding it after a reboot shows the region is preserved across the
    # loader, which is the property in doubt. Whether a panic is captured is
    # a second question and is asked after this one passes, because a failed
    # panic test on an unpreserved region would look like a pstore problem.
    marker = "x8pstore marker %d" % int(time.time())
    out, rc = board.sudo("printf '%s\\n' > /dev/pmsg0" % marker)
    if rc != 0:
        print("  could not write /dev/pmsg0: %s" % out.strip())
        return 1
    print("  wrote to /dev/pmsg0: %s" % marker)

    # UPTIME BEFORE AND AFTER, because the reboot is the step most likely to
    # not happen. A first version backgrounded it as
    # `( sleep 1; systemctl reboot ) &` so the call would return cleanly;
    # sudo and the shell exited, the child was hung up, nothing restarted,
    # and the reconnect succeeded against the same session. The check then
    # reported truthfully on a board that had never re-read the overlay.
    before, _ = board.sudo("cut -d. -f1 /proc/uptime")
    print("  uptime before the reboot: %s s" % before.strip())
    print("  rebooting")
    board.umount_boot()
    try:
        board.sudo("sync; systemctl reboot", timeout=30)
    except Exception:                                           # noqa: BLE001
        pass
    board.client.close()
    time.sleep(20)

    host = board.host
    for attempt in range(1, 13):
        try:
            board2 = x8bank.Board(host, board.password)
            break
        except SystemExit:
            raise
        except Exception:                                       # noqa: BLE001
            time.sleep(5)
    else:
        print("  the board did not come back; check it before anything else")
        return 1
    print("  back after about %d s" % (20 + attempt * 5))

    out, _ = board2.sudo(
        "echo 'uptime after:'; cut -d. -f1 /proc/uptime; "
        "echo 'pstore entries:'; ls -1 /sys/fs/pstore 2>/dev/null; "
        "echo 'the marker:'; grep -r '%s' /sys/fs/pstore 2>/dev/null "
        "|| echo '  not found'" % marker)
    print(out.strip())
    if "uptime after" in out:
        secs = out.split("uptime after:")[1].split()[0]
        if secs.isdigit() and int(secs) > 300:
            print("")
            print("CANNOT DETERMINE: uptime is %s s, so the board did not"
                  % secs)
            print("  actually restart and nothing here was tested.")
            return 2

    if marker in out:
        print("")
        print("PASS: the marker written before the reboot was read back after")
        print("  it, so the region survives a reset and the loader does not")
        print("  run through it.")
        return 0
    print("")
    print("FAILED: the region exists and did not keep its contents across the")
    print("  reboot. That means something wrote to 0x%x between the two"
          % REGION)
    print("  boots - the loader is the candidate - so the region has to move.")
    return 1


def revert(board):
    print("putting the loader environment back")
    env, err = board.getenv(["overlays", "carrier_custom"])
    if err:
        print("  could not read it: %s" % err)
        return 1
    names = [n for n in (env.get("overlays") or "").split() if n != OVERLAY]
    pairs = [("overlays", " ".join(names))]
    # carrier_custom is DELETED rather than set empty, because
    # bootcmd_ovl_auto_detect tests `env exist carrier_custom` - a variable
    # set to the empty string still exists, so clearing it that way would
    # leave auto-detection pinned off with nothing to show why.
    if (env.get("carrier_custom") or "") == OVERLAY:
        pairs.append(("carrier_custom", None))
    for k, v in pairs:
        print("  %s" % (k if v is None else "%s=%s" % (k, v)))
    ok, err = board.setenv(pairs)
    if not ok:
        print("  FAILED: %s" % err)
        return 1
    print("  done. The overlay file is left in %s, which is harmless"
          % OVLPATH)
    print("  because nothing names it any more.")
    return 0


def selftest():
    fails = 0

    def case(name, got, want):
        nonlocal fails
        if got != want:
            print("selftest FAIL: %s\n  got  %r\n  want %r" % (name, got, want))
            fails += 1

    # Appending to a list that does not have it.
    case("appends when absent",
         plan_overlays("ov_som_x8h7 ov_carrier_mid_pcie_mini", ""),
         ("ov_som_x8h7 ov_carrier_mid_pcie_mini " + OVERLAY,
          [("overlays", "ov_som_x8h7 ov_carrier_mid_pcie_mini " + OVERLAY),
           ("carrier_custom", OVERLAY)]))
    # Idempotent: already there and already pinned means nothing to write.
    case("idempotent when present",
         plan_overlays("ov_som_x8h7 " + OVERLAY, OVERLAY),
         ("ov_som_x8h7 " + OVERLAY, []))
    # Present but auto-detection NOT pinned is the dangerous middle state:
    # the list would be rebuilt at the next boot and the overlay dropped.
    case("pins auto-detection even when the name is present",
         plan_overlays(OVERLAY, ""),
         (OVERLAY, [("carrier_custom", OVERLAY)]))
    # An empty environment must still produce a usable list.
    case("empty environment",
         plan_overlays(None, None),
         (OVERLAY, [("overlays", OVERLAY), ("carrier_custom", OVERLAY)]))

    # The overlay source must name the region in both places it appears, or
    # dtc produces a node whose name and reg disagree - which compiles.
    text = overlay_text()
    case("node name carries the address",
         ("ramoops@%x" % REGION) in text, True)
    case("reg carries the address",
         ("0x%x" % REGION) in text, True)
    case("no stale 2048 placeholder", "0x800" in text, False)

    print("# %d case(s), %d failure(s); 3 of them exist only to show the"
          % (7, fails))
    print("#   dangerous middle state and a mismatched region are caught")
    print("# RESULT %s" % ("pass" if fails == 0 else "FAIL"))
    return 0 if fails == 0 else 1


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("action", nargs="?",
                    choices=["show", "install", "verify", "revert"])
    # THE NAME, NOT AN ADDRESS. A lease belongs to one bench and tells a
    # reader elsewhere nothing, and this file's first version carried one as
    # the default until the commit gate refused it. The board publishes this
    # name over multicast DNS, which the avahi interface unit keeps pointed at
    # whichever interface currently has an address. Override with --host or
    # X8_HOST where that is not reachable.
    ap.add_argument("--host", default=os.environ.get("X8_HOST",
                                                     "portenta-x8.local"))
    ap.add_argument("--password", default=os.environ.get("X8_PASSWORD"))
    ap.add_argument("--no-reboot", action="store_true",
                    help="verify only what is live, without restarting")
    ap.add_argument("--selftest", action="store_true")
    a = ap.parse_args(argv)

    if a.selftest:
        return selftest()
    if not a.action:
        ap.error("an action is needed, or --selftest")
    if not a.password:
        ap.error("set X8_PASSWORD or pass --password")

    board = x8bank.Board(a.host, a.password)
    board.host = a.host
    try:
        if a.action == "show":
            return show(board)
        if a.action == "install":
            return install(board)
        if a.action == "verify":
            return verify(board, reboot=not a.no_reboot)
        return revert(board)
    finally:
        try:
            board.umount_boot()
            board.client.close()
        except Exception:                                       # noqa: BLE001
            pass


if __name__ == "__main__":
    sys.exit(main())
