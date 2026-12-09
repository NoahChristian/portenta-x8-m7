/* SPDX-License-Identifier: MIT */
/*
 * x8h7_ioctl.h - the identity module's user-space interface, /dev/x8h7_h7.
 *
 * The command numbers and the packet layout are what the vendor's user-space
 * programs were built against, so they are kept: a 4-byte head and 1020 bytes
 * of data, little-endian.
 */
#ifndef X8H7_IOCTL_H
#define X8H7_IOCTL_H

#include <linux/types.h>
#include <linux/ioctl.h>

#define X8H7_MODE_DEBUG          0x00000001u

struct x8h7_ioc_pkt {
	__u8  peripheral;
	__u8  opcode;
	__u16 size;
	__u8  data[1020];
};

#define X8H7_IOCTL_MAGIC         0xB5
#define X8H7_IOCTL_MODE_SET      _IOW(X8H7_IOCTL_MAGIC, 0, __u32 *)
#define X8H7_IOCTL_MODE_GET      _IOR(X8H7_IOCTL_MAGIC, 1, __u32 *)
#define X8H7_IOCTL_FW_VER        _IOR(X8H7_IOCTL_MAGIC, 2, struct x8h7_ioc_pkt *)
#define X8H7_IOCTL_PKT_INIT      _IO(X8H7_IOCTL_MAGIC, 3)
#define X8H7_IOCTL_PKT_SYNC_SEND _IOW(X8H7_IOCTL_MAGIC, 4, struct x8h7_ioc_pkt *)

#endif /* X8H7_IOCTL_H */
