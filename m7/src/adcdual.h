/*
 * adcdual - ADC1 and ADC2 converting together, streamed to the host as fast
 * as the link will carry.
 *
 * SPDX-License-Identifier: MIT
 *
 * A measurement instrument, not an acquisition mode: it answers how fast
 * samples from the part's own analog-to-digital converters (ADCs) can reach
 * the application processor, with every sample numbered so that a loss
 * anywhere between the converter and the host's reader is counted rather
 * than inferred. See m7/src/adcdual.c for the arrangement.
 */
#ifndef ADCDUAL_H
#define ADCDUAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "x8h7.h"

/* The chunk header that leads every subframe of the stream, little-endian:
 *
 *   0   0xAD             magic
 *   1   0xC2 or 0xC3     0xC3 marks a chunk the converter may have
 *                        overwritten while it was being copied
 *   2   uint16           pairs in this chunk
 *   4   uint32           index of the first pair, counted from the start
 *                        of this run, modulo 2^32
 *   8   pairs, four bytes each: ADC1's reading in the low half, ADC2's in
 *       the high half, both 16 bits
 *
 * 0xAD cannot begin a link frame, whose first byte is 0xA5, so a reader can
 * tell the two apart at a boundary without a length table. */
#define ADCDUAL_MAGIC        0xADu
#define ADCDUAL_KIND_CLEAN   0xC2u
#define ADCDUAL_KIND_TORN    0xC3u
#define ADCDUAL_HDR_BYTES    8u
#define ADCDUAL_PAIR_BYTES   4u

/* Sampling-time codes 0..7 select 1.5, 2.5, 8.5, 16.5, 32.5, 64.5, 387.5
 * and 810.5 converter clock cycles, the part's own list. */
#define ADCDUAL_SMP_CODES    8u

/* The two shared converters, ADC1 and ADC2, are owned by this stream while
 * it runs. A conversion through Zephyr's driver must bracket itself with
 * these: begin returns false while the stream owns them, and then the
 * conversion must not be attempted. */
bool adcdual_adc12_begin(void);
void adcdual_adc12_end(void);

/* Start with a sampling-time code, or stop. Both return 0 or a negative
 * errno; the reason for a refusal is in the report. */
int adcdual_start(uint8_t smp_code);
int adcdual_stop(void);

bool adcdual_active(void);

/* Whether the stream has pairs waiting, for the request line. */
bool adcdual_pending(void);

/* Add as much of the stream as fits to the superframe being built. Called
 * with the builder's lock held, which holds interrupts off. */
void adcdual_drain(struct x8h7_builder *b);

/* `key value` lines. Returns the length, or -1 when it does not fit. */
int adcdual_report(char *out, size_t cap);

#endif /* ADCDUAL_H */
