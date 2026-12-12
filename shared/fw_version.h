/*
 * fw_version - the firmware version, one definition for both cores.
 *
 * SPDX-License-Identifier: MIT
 *
 * It moves when what the other end can observe changes, or when two images
 * cannot be paired; images that share a number are told apart by digest. The
 * length gate is keyed on this version, so a code change left at an old
 * number is swept on that number's attestation.
 *
 * ONE FILE FOR BOTH CORES. Until 0.2.5 each core defined its own, kept equal
 * by convention, and the M4's was left behind at 0.2.1 through two releases.
 * Included by m7/src/main.c and m4/src/main.c, so a release moves both.
 *
 * See docs/notes/m7/main.md, "Version history".
 */
#ifndef FW_VERSION_H
#define FW_VERSION_H

#define FW_VERSION "0.2.5"

#endif /* FW_VERSION_H */
