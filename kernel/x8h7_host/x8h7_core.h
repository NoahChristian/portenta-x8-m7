/* SPDX-License-Identifier: MIT */
/*
 * x8h7_core.h - what the link module offers the peripheral modules.
 *
 * The link module (x8h7_drv) owns the serial peripheral interface (SPI)
 * device, clocks every exchange and walks each received superframe. A
 * peripheral module attaches a receiver for its peripheral number and sends
 * subframes; it never touches the bus.
 *
 * Receivers run with the link lock held, in the threaded interrupt or in a
 * sender's context. A receiver must not send: that would take the lock it is
 * already running under. Copy what is needed and wake a waiter instead.
 *
 * See docs/notes/kernel/x8h7_host.md, "The link module's interface".
 */
#ifndef X8H7_CORE_H
#define X8H7_CORE_H

#include <linux/types.h>
#include <linux/wait.h>
#include <linux/spinlock.h>

/*
 * The host modules' version, reported by every module as MODULE_VERSION
 * and matched by the recipe's PV. 0.2.3 adds the stock_format switch:
 * docs/notes/kernel/x8h7_host.md, "Version history".
 */
#define X8H7_HOST_VERSION "0.2.3"

/* Peripheral numbers, as the coprocessor firmware answers them. */
#define X8H7_PERIPH_ADC      0x01
#define X8H7_PERIPH_PWM      0x02
#define X8H7_PERIPH_FDCAN1   0x03
#define X8H7_PERIPH_FDCAN2   0x04
#define X8H7_PERIPH_UART     0x05
#define X8H7_PERIPH_RTC      0x06
#define X8H7_PERIPH_GPIO     0x07
#define X8H7_PERIPH_H7       0x09
#define X8H7_PERIPH_UI       0x0A
#define X8H7_PERIPH_PROTOCOL 0x0B
#define X8H7_PERIPH_COUNT    16

/*
 * The most data one received subframe can hand a receiver. The coprocessor
 * splits at the same number (X8H7_PEER_SUBPKT_MAX in shared/x8h7.h), so a
 * larger one is a disagreement and is dropped and counted.
 */
#define X8H7_SUBFRAME_MAX    1020u

/* How long a request waits for its reply unless the caller says otherwise.
 * The same 1500 ms the other modules use. See docs/notes/kernel/x8h7_host.md,
 * "A late reply". */
#define X8H7_REPLY_TIMEOUT   msecs_to_jiffies(1500)

struct x8h7_subframe {
	u8  peripheral;
	u8  opcode;
	u16 size;
	u8  data[X8H7_SUBFRAME_MAX];
};

typedef void (*x8h7_rx_fn)(void *ctx, const struct x8h7_subframe *sf);

/* Attach a receiver for one peripheral number; fn NULL detaches. Detaching
 * waits for a receiver already running, so the module may then unload. */
int x8h7_attach(u8 peripheral, x8h7_rx_fn fn, void *ctx);

/* Queue one subframe and run one exchange, which also collects whatever the
 * coprocessor had waiting. -ENOMEM means it does not fit the exchange. */
int x8h7_send(u8 peripheral, u8 opcode, u16 len, const void *data);

/* Queue only, for a sender packing several subframes into one exchange. */
int x8h7_queue(u8 peripheral, u8 opcode, u16 len, const void *data);

/* Run one exchange carrying whatever has been queued, possibly nothing. */
int x8h7_flush(void);

/* The most data one subframe can carry in an otherwise empty exchange at the
 * length in force, never more than X8H7_SUBFRAME_MAX. */
unsigned int x8h7_room(void);

/* Divert every received superframe, header included, to fn instead of the
 * receivers. For the identity module's debug mode; fn NULL ends it. */
int x8h7_tap(void (*fn)(void *ctx, const u8 *frame, u16 len), void *ctx);

/*
 * A request and its reply.
 *
 * The coprocessor answers some requests with a subframe on the same
 * peripheral, in a later exchange. A module keeps one x8h7_reply per
 * outstanding request, hands every received subframe to x8h7_reply_offer
 * from its receiver, and waits in x8h7_call. Only a subframe carrying the
 * awaited opcode completes the call, so an unsolicited one is never taken for
 * the answer. When the coprocessor announces `reply_tag 1`, the request is
 * also tagged and only a reply carrying that tag completes it, so a reply to
 * an earlier call that timed out is refused rather than taken.
 * See docs/notes/kernel/x8h7_host.md, "A late reply".
 */
struct x8h7_reply {
	spinlock_t           lock;
	wait_queue_head_t    wait;
	int                  want;     /* opcode awaited, or -1 when idle */
	int                  want_tag; /* tag awaited, or -1 for any */
	bool                 done;
	struct x8h7_subframe sf;       /* the reply, once done */
};

void x8h7_reply_init(struct x8h7_reply *r);

/* From a receiver. True when sf was the awaited reply and has been taken. */
bool x8h7_reply_offer(struct x8h7_reply *r, const struct x8h7_subframe *sf);

/*
 * Send a request and wait for the reply opcode. Returns 0 with the reply in
 * r->sf, -ETIMEDOUT, -ERESTARTSYS, or the send's error. One call at a time
 * per x8h7_reply: callers serialize with a lock of their own.
 */
int x8h7_call(struct x8h7_reply *r, u8 peripheral, u8 opcode, u16 len,
	      const void *data, u8 reply_opcode, long timeout);

/*
 * True when the coprocessor's announcement says it answers a tagged clock
 * write with a status byte, and tags are in use, so x8h7_call can wait for
 * that answer. False against older firmware and the vendor's.
 */
bool x8h7_peer_acks_rtc(void);

#endif /* X8H7_CORE_H */
