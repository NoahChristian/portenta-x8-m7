/*
 * periph - the bridged STM32 peripherals, answered the way the host's stock
 * kernel modules expect.
 *
 * SPDX-License-Identifier: MIT
 *
 * WHAT THIS RESTORES. On the stock board the Cortex-M7 answers the inter-chip
 * link for seven peripheral identifiers and Linux sees ordinary devices: an
 * industrial input/output (IIO) converter, a pulse-width modulation (PWM)
 * chip, two controller area network (CAN) interfaces, a serial port, a
 * real-time clock (RTC) and a general-purpose input/output (GPIO) chip. This
 * firmware answered none of them until 2026-12-08. These files answer all
 * seven again, written here against the wire format the host's modules speak
 * and against ST's reference manual for the part - not ported from the
 * vendor's firmware, whose license would then govern this image.
 * docs/PROVENANCE.md records which facts came from where.
 *
 * TWO QUEUES AND ONE THREAD, and the reason is the bus thread's deadline.
 * The subframe walk runs in the window between one exchange completing and
 * the next being armed. A converter read takes microseconds, a serial write at
 * 9600 baud takes a millisecond a byte, and a CAN send can wait on a bus that
 * is not there. None of that may happen in that window, so a request is
 * COPIED onto a queue there and served by a thread of its own, and every
 * answer - including the unsolicited ones from interrupt handlers - goes onto
 * a second queue that the exchange builder drains.
 *
 * NOTHING HERE TIMES OUT AGAINST THE HOST. A reply is queued and the request
 * line is raised; when the host clocks it is the host's business. See the
 * memory note on back pressure: the link promises no deadline.
 */

#ifndef PERIPH_H
#define PERIPH_H

#include <stddef.h>
#include <stdint.h>

struct x8h7_builder;

/*
 * The largest payload one queued record may carry, in bytes. The host's
 * module accepts up to X8H7_PEER_SUBPKT_MAX in a subframe; nothing this layer
 * produces comes near it (a CAN frame is 13 bytes, a serial chunk is capped
 * below), so the bound is chosen for the request side, where a serial write
 * from the host can be as large as a subframe.
 */
#define PERIPH_REC_MAX_BYTES 1024u

/*
 * Take a request for peripherals 0x01 to 0x07. Called from the bus thread's
 * subframe walk. Returns 1 when the identifier is one this layer serves -
 * whether or not the queue had room, which is counted separately - and 0 for
 * anything else, so the caller's unknown-peripheral count stays meaningful.
 */
int periph_request(uint8_t periph, uint8_t opcode, const uint8_t *data,
                   uint16_t len_bytes);

/*
 * Queue an answer for the host. Callable from any context, interrupt
 * handlers included. Returns 0, or -1 when the queue was full, which is
 * counted per peripheral and never waits.
 */
int periph_reply(uint8_t periph, uint8_t opcode, const void *data,
                 uint16_t len_bytes);

/* Whether any answer is waiting for an exchange. */
int periph_out_pending(void);

/*
 * Move as many queued answers into the superframe being built as fit.
 * Called by the exchange builder with its own lock held. A record that does
 * not fit stays at the head of the queue for the next exchange, so answers
 * keep their order.
 */
void periph_out_drain(struct x8h7_builder *b);

/* Start the peripheral thread and every peripheral behind it. */
void periph_init(void);

/*
 * The counters, as text, for the `periph` verb. Plain `key value` lines in
 * the same grammar as `wire`, so the host's existing parser reads them.
 * Returns the length written, or -1 when it did not fit.
 *
 * In sections, because all of them together are over two kilobytes and a
 * verb reply is one frame of at most 1016:
 *
 *   0  the two queues, per peripheral
 *   1  converter and pulse outputs
 *   2  both CAN controllers
 *   3  serial port, clock and pin expander
 *
 * The `periph` verb answers section PERIPH_REPORT_SECTIONS itself, with the
 * M4 channel's counters.
 */
#define PERIPH_REPORT_SECTIONS 4u
int periph_report(char *out, size_t cap, uint8_t section);

/* --------------------------------------------- what each peripheral offers */

/*
 * Each peripheral is a pair: an init that runs once on the peripheral thread
 * before any request is served, and a handler that runs there for each
 * request. Handlers queue their own answers through periph_reply().
 */
void p_adc_init(void);
void p_adc_handle(uint8_t opcode, const uint8_t *d, uint16_t n);
int p_adc_report(char *out, size_t cap);

void p_pwm_init(void);
void p_pwm_handle(uint8_t opcode, const uint8_t *d, uint16_t n);
int p_pwm_report(char *out, size_t cap);
/* Re-time the running outputs for the timer clock now in force. Called after
 * every core clock change; see p_pwm.c. */
void p_pwm_clock_changed(void);

void p_can_init(void);
void p_can_handle(uint8_t which, uint8_t opcode, const uint8_t *d, uint16_t n);
int p_can_report(char *out, size_t cap);

void p_uart_init(void);
void p_uart_handle(uint8_t opcode, const uint8_t *d, uint16_t n);
void p_uart_service(void);
int p_uart_report(char *out, size_t cap);

void p_rtc_init(void);
void p_rtc_handle(uint8_t opcode, const uint8_t *d, uint16_t n);
int p_rtc_report(char *out, size_t cap);

void p_gpio_init(void);
void p_gpio_handle(uint8_t opcode, const uint8_t *d, uint16_t n);
int p_gpio_report(char *out, size_t cap);

/* Wake the peripheral thread without a request, for work an interrupt left. */
void periph_wake(void);

/*
 * The analog inputs as an acquisition source. Lives in the converter's file
 * because it shares the converters with the IIO path, and the two must
 * serialize on them rather than each believing it owns them.
 */
struct acq_source;
struct acq_source p_adc_acq_source(void);

/* How many analog inputs the acquisition stream carries. */
#define P_ADC_CHANNELS 8u

/* Ask the bus layer for an exchange because something was queued. */
void x8h7_bus_kick(void);

#endif /* PERIPH_H */
