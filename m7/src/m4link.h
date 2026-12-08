/*
 * m4link - start the STM32's Cortex-M4 and carry its verbs. See m4link.c.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef M4LINK_H
#define M4LINK_H

#include <stddef.h>
#include <stdint.h>

/* Bytes from the M4: whole frames, one per message. */
typedef void (*m4link_rx_fn)(const uint8_t *data, size_t len);

/* Start the M4 if bank 2 holds an image for it, and open the channel. */
void m4link_init(m4link_rx_fn fn);

/* Pass a whole frame to the M4. Returns 0, or -ENOTCONN when unbound. */
int m4link_send(const uint8_t *data, size_t len);

/* Why the M4 cannot be reached, or NULL when it can. */
const char *m4link_why_not(void);

/* The channel's counters as `key value` lines. */
int m4link_report(char *out, size_t cap);

#endif /* M4LINK_H */
