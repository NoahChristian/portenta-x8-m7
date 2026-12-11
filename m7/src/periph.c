/*
 * periph - the two queues and the thread that serve the bridged peripherals.
 * See periph.h for why there are two queues and one thread.
 *
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <string.h>

#include "periph.h"
#include "wdog.h"
#include "x8h7.h"

/*
 * A record is a six-byte head - peripheral, opcode, length low, length high,
 * whether it carries a reply tag, the tag - and then that many bytes. Records
 * are written and read through the ring in two copies at most, so a record
 * never needs to be contiguous in the ring and no space is wasted on a wrap
 * marker.
 */
#define REC_HEAD_BYTES 6u
#define REC_NO_TAG     (-1)

struct ring {
	uint8_t *buf;
	uint32_t cap_bytes;
	uint32_t head;        /* next byte written */
	uint32_t used_bytes;
	struct k_spinlock lock;
};

static void ring_copy_in(struct ring *r, uint32_t at, const uint8_t *src,
                         uint32_t n)
{
	uint32_t first = r->cap_bytes - at;

	if (first > n) {
		first = n;
	}
	memcpy(&r->buf[at], src, first);
	memcpy(&r->buf[0], &src[first], n - first);
}

static void ring_copy_out(const struct ring *r, uint32_t at, uint8_t *dst,
                          uint32_t n)
{
	uint32_t first = r->cap_bytes - at;

	if (first > n) {
		first = n;
	}
	memcpy(dst, &r->buf[at], first);
	memcpy(&dst[first], &r->buf[0], n - first);
}

/* Caller holds the lock. Returns 0, or -1 with nothing written. */
static int ring_put_locked(struct ring *r, uint8_t periph, uint8_t opcode,
                           const uint8_t *data, uint16_t len_bytes, int tag)
{
	uint8_t head[REC_HEAD_BYTES];
	uint32_t need = REC_HEAD_BYTES + len_bytes;

	if (len_bytes > PERIPH_REC_MAX_BYTES ||
	    r->cap_bytes - r->used_bytes < need) {
		return -1;
	}
	head[0] = periph;
	head[1] = opcode;
	head[2] = (uint8_t)(len_bytes & 0xFFu);
	head[3] = (uint8_t)(len_bytes >> 8);
	head[4] = (tag >= 0) ? 1u : 0u;
	head[5] = (tag >= 0) ? (uint8_t)tag : 0u;
	ring_copy_in(r, r->head, head, REC_HEAD_BYTES);
	ring_copy_in(r, (r->head + REC_HEAD_BYTES) % r->cap_bytes, data,
	             len_bytes);
	r->head = (r->head + need) % r->cap_bytes;
	r->used_bytes += need;
	return 0;
}

/* Caller holds the lock. The read position is derived, not stored. */
static uint32_t ring_tail(const struct ring *r)
{
	return (r->head + r->cap_bytes - r->used_bytes) % r->cap_bytes;
}

/* Caller holds the lock. Returns 0 and fills the head, or -1 when empty. */
static int ring_peek_locked(const struct ring *r, uint8_t *periph,
                            uint8_t *opcode, uint16_t *len_bytes, int *tag)
{
	uint8_t head[REC_HEAD_BYTES];

	if (r->used_bytes < REC_HEAD_BYTES) {
		return -1;
	}
	ring_copy_out(r, ring_tail(r), head, REC_HEAD_BYTES);
	*periph = head[0];
	*opcode = head[1];
	*len_bytes = (uint16_t)(head[2] | ((uint16_t)head[3] << 8));
	*tag = head[4] ? (int)head[5] : REC_NO_TAG;
	return 0;
}

/* Caller holds the lock and has peeked. Copies the body out and drops it. */
static void ring_take_locked(struct ring *r, uint8_t *body, uint16_t len_bytes)
{
	uint32_t at = (ring_tail(r) + REC_HEAD_BYTES) % r->cap_bytes;

	ring_copy_out(r, at, body, len_bytes);
	r->used_bytes -= REC_HEAD_BYTES + len_bytes;
}

/*
 * SIZED FOR WHAT ARRIVES IN A BURST, not for an average. The request side
 * sees the host's serial writes, which come a subframe at a time with no flow
 * control on the link, so it holds several. The reply side sees received CAN
 * traffic and serial input, both of which arrive whether or not the host is
 * clocking, so it is the larger of the two.
 */
#define REQ_RING_BYTES   4096u
#define REPLY_RING_BYTES 8192u

static uint8_t req_buf[REQ_RING_BYTES];
static uint8_t reply_buf[REPLY_RING_BYTES];
static struct ring req_ring = { .buf = req_buf, .cap_bytes = REQ_RING_BYTES };
static struct ring reply_ring = { .buf = reply_buf,
				  .cap_bytes = REPLY_RING_BYTES };

static K_SEM_DEFINE(periph_sem, 0, 1);

/* Indexed by peripheral identifier; 0 and 8 and up are unused. */
#define PERIPH_IDS 8u

struct periph_counts {
	uint32_t requests;
	uint32_t req_dropped;
	uint32_t replies;
	uint32_t reply_dropped;
};

static struct periph_counts counts[PERIPH_IDS];
static uint32_t reply_high_bytes;
static uint32_t replies_tagged;

/*
 * The request the peripheral thread is serving, so an answer it queues while
 * serving it carries that request's tag. Written and read on that thread only.
 */
static struct k_thread periph_thread;
static int serving_tag = REC_NO_TAG;
static uint8_t serving_periph;

int periph_request(uint8_t periph, uint8_t opcode, const uint8_t *data,
                   uint16_t len_bytes, int tag)
{
	k_spinlock_key_t key;
	int rc;

	if (periph == 0u || periph >= PERIPH_IDS) {
		return 0;
	}
	key = k_spin_lock(&req_ring.lock);
	rc = ring_put_locked(&req_ring, periph, opcode, data, len_bytes, tag);
	if (rc == 0) {
		counts[periph].requests++;
	} else {
		counts[periph].req_dropped++;
	}
	k_spin_unlock(&req_ring.lock, key);
	if (rc == 0) {
		k_sem_give(&periph_sem);
	}
	return 1;
}

int periph_reply(uint8_t periph, uint8_t opcode, const void *data,
                 uint16_t len_bytes)
{
	int tag = REC_NO_TAG;

	/*
	 * TAGGED ONLY WHEN IT ANSWERS THE TAGGED REQUEST: queued on the
	 * peripheral thread, outside an interrupt (which reads the interrupted
	 * thread as current), for the peripheral being served. An interrupt's
	 * answer is unsolicited and stays untagged.
	 */
	if (periph == serving_periph) {
		tag = periph_serving_tag();
	}
	return periph_reply_tagged(periph, opcode, data, len_bytes, tag);
}

int periph_serving_tag(void)
{
	if (k_is_in_isr() || k_current_get() != &periph_thread) {
		return REC_NO_TAG;
	}
	return serving_tag;
}

int periph_reply_tagged(uint8_t periph, uint8_t opcode, const void *data,
                        uint16_t len_bytes, int tag)
{
	k_spinlock_key_t key;
	int rc;

	key = k_spin_lock(&reply_ring.lock);
	rc = ring_put_locked(&reply_ring, periph, opcode,
	                     (const uint8_t *)data, len_bytes, tag);
	if (rc == 0 && tag != REC_NO_TAG) {
		replies_tagged++;
	}
	if (periph < PERIPH_IDS) {
		if (rc == 0) {
			counts[periph].replies++;
		} else {
			counts[periph].reply_dropped++;
		}
	}
	if (reply_ring.used_bytes > reply_high_bytes) {
		reply_high_bytes = reply_ring.used_bytes;
	}
	k_spin_unlock(&reply_ring.lock, key);

	if (rc == 0) {
		x8h7_bus_kick();
	}
	return rc;
}

int periph_out_pending(void)
{
	k_spinlock_key_t key = k_spin_lock(&reply_ring.lock);
	int pending = reply_ring.used_bytes > 0u;

	k_spin_unlock(&reply_ring.lock, key);
	return pending;
}

void periph_out_drain(struct x8h7_builder *b)
{
	static uint8_t body[PERIPH_REC_MAX_BYTES];
	uint8_t periph;
	uint8_t opcode;
	uint16_t len_bytes;
	int tag;
	size_t need;
	k_spinlock_key_t key;

	for (;;) {
		key = k_spin_lock(&reply_ring.lock);
		if (ring_peek_locked(&reply_ring, &periph, &opcode,
		                     &len_bytes, &tag) != 0) {
			k_spin_unlock(&reply_ring.lock, key);
			return;
		}
		/* A tagged answer needs room for its tag subframe as well. */
		need = len_bytes;
		if (tag != REC_NO_TAG) {
			need += X8H7_TAG_BYTES + X8H7_SUBHDR_BYTES;
		}
		if (x8h7_room(b) < need) {
			/*
			 * Empty, or the next answer does not fit this
			 * exchange. It is NOT split: a subframe is one
			 * message to the host's modules, and half a CAN frame
			 * is not a CAN frame. It waits for the next exchange.
			 */
			k_spin_unlock(&reply_ring.lock, key);
			return;
		}
		ring_take_locked(&reply_ring, body, len_bytes);
		k_spin_unlock(&reply_ring.lock, key);

		if (x8h7_add_tagged(b, periph, opcode, body, len_bytes, tag)
		    != X8H7_OK) {
			/*
			 * Room was checked above and only this thread adds,
			 * so this is not expected. Counted rather than
			 * retried: the record is already out of the ring.
			 */
			if (periph < PERIPH_IDS) {
				counts[periph].reply_dropped++;
			}
			return;
		}
	}
}

void periph_wake(void)
{
	k_sem_give(&periph_sem);
}

/* ------------------------------------------------------------- the thread */

#define PERIPH_STACK_BYTES 3072
#define PERIPH_PRIORITY    6

static K_THREAD_STACK_DEFINE(periph_stack, PERIPH_STACK_BYTES);

static void dispatch(uint8_t periph, uint8_t opcode, const uint8_t *d,
                     uint16_t n)
{
	switch (periph) {
	case X8H7_PERIPH_ADC:
		p_adc_handle(opcode, d, n);
		break;
	case X8H7_PERIPH_PWM:
		p_pwm_handle(opcode, d, n);
		break;
	case X8H7_PERIPH_FDCAN1:
		p_can_handle(0u, opcode, d, n);
		break;
	case X8H7_PERIPH_FDCAN2:
		p_can_handle(1u, opcode, d, n);
		break;
	case X8H7_PERIPH_UART:
		p_uart_handle(opcode, d, n);
		break;
	case X8H7_PERIPH_RTC:
		p_rtc_handle(opcode, d, n);
		break;
	case X8H7_PERIPH_GPIO:
		p_gpio_handle(opcode, d, n);
		break;
	default:
		break;
	}
}

static void periph_loop(void *a, void *b, void *c)
{
	static uint8_t body[PERIPH_REC_MAX_BYTES];
	uint8_t periph;
	uint8_t opcode;
	uint16_t len_bytes;
	int tag;
	k_spinlock_key_t key;

	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	/*
	 * ON THIS THREAD, NOT IN main(), because some of these wait on
	 * hardware - the RTC's low-speed oscillator can take two seconds to
	 * start - and main() must reach the bus start without waiting on a
	 * crystal. A request that arrives meanwhile queues and is served once
	 * the init it needs has finished.
	 */
	p_gpio_init();
	p_adc_init();
	p_pwm_init();
	p_uart_init();
	p_can_init();
	p_rtc_init();

	for (;;) {
		/* Bounded, so an idle thread still shows the watchdog it is
		 * alive. See m7/src/wdog.h. */
		wdog_beat(WDOG_PERIPH);
		(void)k_sem_take(&periph_sem, K_MSEC(WDOG_BEAT_IDLE_MS));

		for (;;) {
			key = k_spin_lock(&req_ring.lock);
			if (ring_peek_locked(&req_ring, &periph, &opcode,
			                     &len_bytes, &tag) != 0) {
				k_spin_unlock(&req_ring.lock, key);
				break;
			}
			ring_take_locked(&req_ring, body, len_bytes);
			k_spin_unlock(&req_ring.lock, key);
			serving_tag = tag;
			serving_periph = periph;
			dispatch(periph, opcode, body, len_bytes);
			serving_tag = REC_NO_TAG;
			wdog_beat(WDOG_PERIPH);
		}

		/* Work an interrupt left that is not a request: serial input
		 * waiting to be packed into subframes. */
		p_uart_service();
	}
}

void periph_init(void)
{
	k_thread_create(&periph_thread, periph_stack,
	                K_THREAD_STACK_SIZEOF(periph_stack), periph_loop,
	                NULL, NULL, NULL, PERIPH_PRIORITY, 0, K_NO_WAIT);
	k_thread_name_set(&periph_thread, "periph");
}

/* ------------------------------------------------------------- reporting */

static const char *const periph_names[PERIPH_IDS] = {
	NULL, "adc", "pwm", "can1", "can2", "uart", "rtc", "gpio",
};

/* Two reports into one buffer; -1 if either did not fit. */
static int report_pair(char *out, size_t cap,
                       int (*a)(char *, size_t), int (*b)(char *, size_t))
{
	int n = a(out, cap);
	int m;

	if (n < 0) {
		return -1;
	}
	m = b(&out[n], cap - (size_t)n);
	if (m < 0) {
		return -1;
	}
	return n + m;
}

static int report_serial_clock_pins(char *out, size_t cap)
{
	int n = report_pair(out, cap, p_uart_report, p_rtc_report);
	int m;

	if (n < 0) {
		return -1;
	}
	m = p_gpio_report(&out[n], cap - (size_t)n);
	return (m < 0) ? -1 : n + m;
}

static int report_queues(char *out, size_t cap);

int periph_report(char *out, size_t cap, uint8_t section)
{
	switch (section) {
	case 0u:
		return report_queues(out, cap);
	case 1u:
		return report_pair(out, cap, p_adc_report, p_pwm_report);
	case 2u:
		return p_can_report(out, cap);
	case 3u:
		return report_serial_clock_pins(out, cap);
	default:
		return -1;
	}
}

static int report_queues(char *out, size_t cap)
{
	size_t used = 0;
	int n;
	uint8_t i;

	for (i = 1u; i < PERIPH_IDS; i++) {
		n = snprintk(&out[used], cap - used,
		             "%s_req %u\n%s_req_dropped %u\n"
		             "%s_replies %u\n%s_reply_dropped %u\n",
		             periph_names[i], (unsigned)counts[i].requests,
		             periph_names[i], (unsigned)counts[i].req_dropped,
		             periph_names[i], (unsigned)counts[i].replies,
		             periph_names[i], (unsigned)counts[i].reply_dropped);
		if (n < 0 || (size_t)n >= cap - used) {
			return -1;
		}
		used += (size_t)n;
	}
	n = snprintk(&out[used], cap - used,
	             "reply_ring_high_bytes %u\nreplies_tagged %u\n",
	             (unsigned)reply_high_bytes, (unsigned)replies_tagged);
	if (n < 0 || (size_t)n >= cap - used) {
		return -1;
	}
	used += (size_t)n;
	return (int)used;
}
