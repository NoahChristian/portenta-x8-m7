# SPDX-License-Identifier: MIT
#
# Installs PX8_SSH_PUBKEY, one public key line set in local.conf, as the
# fio account's authorized key, so a flash does not take remote access with
# it. Unset, the image carries no key.
#
# An image built with a key grants its holder a login on any board it is
# written to. It is a per-person, per-bench image; do not pass it around.

PX8_SSH_PUBKEY ??= ""

pin_ssh_key() {
    if [ -z "${PX8_SSH_PUBKEY}" ]; then
        bbnote "pin-ssh-key: PX8_SSH_PUBKEY is not set, no key installed"
        return 0
    fi
    d=${IMAGE_ROOTFS}/home/fio/.ssh
    install -d -m 700 $d
    printf '%s\n' '${PX8_SSH_PUBKEY}' > $d/authorized_keys
    chmod 600 $d/authorized_keys
    chown -R 1000:1000 ${IMAGE_ROOTFS}/home/fio/.ssh
    bbnote "pin-ssh-key: installed an authorized key for fio"
}

ROOTFS_POSTPROCESS_COMMAND += "pin_ssh_key; "
