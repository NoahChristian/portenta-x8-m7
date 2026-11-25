#!/usr/bin/env python3
"""Host-key policy for the board, in one place so the callers cannot drift.

WHY THIS FILE EXISTS, AND WHAT IT FIXES.

Two tools opened their own connection, and both did this:

    client.load_system_host_keys()
    client.set_missing_host_key_policy(paramiko.AutoAddPolicy())

One carried a comment saying this was so that a reinstalled board's changed
host key would not break the tools. **That is the one case the policy does
not cover.** A missing-host-key policy is consulted only for a host absent
from the known-hosts store; a host that is PRESENT with a DIFFERENT key
raises BadHostKeyException whatever the policy says. So the stated reason
described a protection the code did not have, and could not have.

The second half is worse, because it is silent. `load_system_host_keys()`
fills `_system_host_keys` and leaves `_host_keys_filename` as None.
`AutoAddPolicy` writes the key it accepted only when that filename is set.
So the accepted key lived in memory for one process and was discarded, and
the NEXT run accepted whatever answered, again, with no record and no
warning. That is not trust-on-first-use. It is no verification at all,
every time, for the life of the tool.

WHAT THIS DOES INSTEAD.

A known-hosts file of the project's own, written to and read from, so:

  - first contact with a board is accepted and RECORDED,
  - a later change of key FAILS, which is the protection the comment
    wanted,
  - and the record is per-checkout rather than in the user's own
    ~/.ssh/known_hosts, so a bench board being reflashed does not teach the
    user's everyday ssh client to distrust it, and clearing it is deleting
    one file.

The user's own known-hosts file is still consulted, so a board already
trusted there keeps working.

WHAT THIS IS NOT. It is not authentication of the board to a standard that
matters off a trusted segment. First contact is still accepted sight
unseen, so an adversary already in position for the very first connection
is recorded as the board and then trusted afterwards. On an isolated
segment that is an acceptable trade and the window is one connection; on a
shared network it is not, and the answer there is to place the board's key
in the file deliberately rather than to let first contact do it.

NOT YET EXERCISED. paramiko is not installed on the machine where this was
written, so `configure()` has never run and no key has ever been recorded by
it. What is established is the reason the previous code could not work -
`load_system_host_keys()` does not set `_host_keys_filename`, and
`AutoAddPolicy` writes only when it is set - and that this calls
`load_host_keys()`, which does. That is a reading of the library, not a
test of this file, and the difference is worth stating in the one place
someone would otherwise assume otherwise.

To settle it on first use: connect once, confirm `tools/known_hosts` gains a
line, then connect again and confirm it is not re-added. A changed key can
be rehearsed by editing that line by hand - the connection must then refuse
rather than prompt.

WHY IT MATTERS MORE THAN A LOGIN.

These tools prompt for a password and hand it to whatever answered, then
file the output as a capture to be curated into the measurement record. So
an impostor on the segment collects the credential AND returns whatever
output it likes. A failed capture is designed to be distinguishable from
an empty one; a forged capture looks like a successful one. The risk this
closes is fabricated evidence entering the record through the intended
workflow.
"""
import os

KNOWN_HOSTS_NAME = "known_hosts"


def known_hosts_path():
    """The project's own known-hosts file, beside this script."""
    return os.path.join(os.path.dirname(os.path.abspath(__file__)),
                        KNOWN_HOSTS_NAME)


def configure(client, paramiko):
    """Apply the policy to a paramiko SSHClient. Returns the path used.

    `paramiko` is passed in rather than imported here so that a caller which
    has already failed to import it reports that in its own words.
    """
    client.load_system_host_keys()

    path = known_hosts_path()
    if not os.path.exists(path):
        # paramiko will not create it, and an absent file is not an error -
        # it is the first run.
        with open(path, "a", encoding="utf-8"):
            pass

    # This is the call the original was missing. It sets
    # _host_keys_filename, which is what makes AutoAddPolicy persist, and
    # which is what makes a CHANGED key start failing on the next run.
    client.load_host_keys(path)
    client.set_missing_host_key_policy(paramiko.AutoAddPolicy())
    return path


def changed_key_help(host):
    """What to tell a user whose board key has legitimately changed."""
    return (
        "The board's host key does not match the one recorded on first\n"
        "  contact. Reflashing the board changes its key, so this is expected\n"
        "  after a reflash and is a refusal to proceed rather than a fault.\n"
        "  If the change is one you caused, remove the entry and reconnect:\n"
        "    ssh-keygen -f %s -R %s\n"
        "  If it is not, something else is answering at that address and the\n"
        "  password must not be sent to it."
        % (known_hosts_path(), host))
