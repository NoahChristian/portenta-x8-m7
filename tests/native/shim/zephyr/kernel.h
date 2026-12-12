/*
 * The one Zephyr header tests/linkframe/src/main.c includes, for a build on
 * the host. Its only use there is printk.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef NATIVE_SHIM_ZEPHYR_KERNEL_H
#define NATIVE_SHIM_ZEPHYR_KERNEL_H

#include <stdio.h>

#define printk printf

#endif
