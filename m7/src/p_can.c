/*
 * p_can - the two controller area network (CAN) controllers, FDCAN1 and
 * FDCAN2, identifiers 0x03 and 0x04.
 *
 * SPDX-License-Identifier: MIT
 *
 * THE WIRE, from the host's module (interface fact; docs/PROVENANCE.md).
 * Every multi-byte field is little-endian.
 *
 *   0x10 init      brp, tseg1, tseg2, sjw  (4 x uint32)   stop, time, start
 *   0x11 deinit    nothing                                stop
 *   0x12 bittiming brp, tseg1, tseg2, sjw  (4 x uint32)   re-time
 *   0x01 frame     id (uint32), length (uint8), data      both directions
 *   0x40 status    interrupt flags (uint8), error flags (uint8), to the host
 *   0x50 filter    index, id, mask         (3 x uint32)
 *
 * In the identifier word, bit 31 marks an extended identifier and bit 30 a
 * remote request - the same bits Linux uses in its own CAN frame, which is
 * why the module passes them through untouched.
 *
 * THE HOST ASSUMES A 100 MHz CAN CLOCK. Its module computes the prescaler
 * and segments against `clock-frequency` from its device tree and falls back
 * to 100 MHz, and this board's tree does not set it. So the controllers are
 * clocked from the second loop's Q output at exactly that, in the overlay,
 * and the rate actually in force is reported as `can_clock_hz` so a mismatch
 * is visible rather than a bus that silently runs at the wrong speed.
 *
 * THE HOST'S SEGMENTS ARE APPLIED AS SENT. Its module sends
 * tseg1 = prop + phase1 - phase2 and tseg2 = 2 x phase2. That keeps the bit
 * time - so the bit rate is right - but moves the sample point earlier than
 * the one Linux reports. It is the host's arithmetic, and it is left as sent:
 * changing it here would make this firmware sample at a different point from
 * every other firmware that module talks to, for the same `ip link` command.
 * A fix belongs in the host's module.
 *
 * A FRAME IS ACKNOWLEDGED WHEN IT IS ON THE BUS. The host stops its queue
 * after each frame and restarts it only on a transmit-complete status, so a
 * frame that never completes - no other node to acknowledge it - leaves the
 * host's queue stopped. That is the host's design; this side reports the
 * error that caused it.
 *
 * Pins, from the board's pinout: FDCAN1 receive PD0, transmit PD1; FDCAN2
 * receive PB5, transmit PB6. Set in the application overlay.
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/can.h>
#include <zephyr/sys/printk.h>
#include <string.h>

#include "periph.h"
#include "x8h7.h"

#define OP_FRAME   0x01u
#define OP_INIT    0x10u
#define OP_DEINIT  0x11u
#define OP_BITTIM  0x12u
#define OP_STATUS  0x40u
#define OP_FILTER  0x50u

#define WIRE_EFF   0x80000000u
#define WIRE_RTR   0x40000000u
#define WIRE_SFF_MASK 0x000007FFu
#define WIRE_EFF_MASK 0x1FFFFFFFu

/* Status interrupt flags, then error flags, as the host's module reads them. */
#define STS_TX_COMPLETE 0x01u
#define STS_ERR         0x04u
#define FLG_RX_OVR      0x01u
#define FLG_TX_BO       0x02u
#define FLG_TX_EP       0x04u
#define FLG_RX_EP       0x08u
#define FLG_TX_WAR      0x10u
#define FLG_RX_WAR      0x20u
#define FLG_EWARN       0x40u
#define FLG_TX_OVR      0x80u

#define FRAME_HDR_BYTES 5u
#define FRAME_MAX_DATA  8u

/* The host's filter index ranges, standard then extended. */
#define HOST_STD_FILTERS 128u
#define HOST_EXT_FILTERS 64u

/* An error-counter value at or above which a node is error passive, and the
 * warning threshold below it - CAN's own numbers. */
#define CAN_EP_LEVEL 128u
#define CAN_WARN_LEVEL 96u

struct ctl {
	const struct device *dev;
	struct can_state_change_callback state_cb;
	uint8_t periph;
	int started;
	int16_t std_id[HOST_STD_FILTERS];   /* Zephyr filter id, or -1 */
	int16_t ext_id[HOST_EXT_FILTERS];
	uint32_t tx;
	uint32_t tx_done;
	uint32_t tx_errors;
	uint32_t tx_busy;
	uint32_t rx;
	uint32_t timing_errors;
	int last_timing_rc;
	uint32_t filter_errors;
	int last_filter_rc;
	uint32_t bad_op;
	uint32_t bad_size;
	uint8_t state;
};

static struct ctl ctls[2] = {
	{ .dev = DEVICE_DT_GET(DT_NODELABEL(fdcan1)),
	  .periph = X8H7_PERIPH_FDCAN1 },
	{ .dev = DEVICE_DT_GET(DT_NODELABEL(fdcan2)),
	  .periph = X8H7_PERIPH_FDCAN2 },
};

static uint32_t le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void put_le32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

static void status(struct ctl *c, uint8_t intf, uint8_t eflag)
{
	uint8_t s[2] = { intf, eflag };

	(void)periph_reply(c->periph, OP_STATUS, s, sizeof(s));
}

/* Interrupt context. A received frame, as the host's module reads one. */
static void on_rx(const struct device *dev, struct can_frame *f, void *user)
{
	struct ctl *c = user;
	uint8_t out[FRAME_HDR_BYTES + FRAME_MAX_DATA];
	uint8_t len = can_dlc_to_bytes(f->dlc);
	uint32_t id;

	ARG_UNUSED(dev);

	if (len > FRAME_MAX_DATA) {
		len = FRAME_MAX_DATA;
	}
	id = (f->flags & CAN_FRAME_IDE) ? (WIRE_EFF | (f->id & WIRE_EFF_MASK)) :
	                                  (f->id & WIRE_SFF_MASK);
	if (f->flags & CAN_FRAME_RTR) {
		id |= WIRE_RTR;
	}
	put_le32(out, id);
	out[4] = len;
	memcpy(&out[FRAME_HDR_BYTES], f->data, len);
	c->rx++;
	if (periph_reply(c->periph, OP_FRAME, out,
	                 (uint16_t)(FRAME_HDR_BYTES + len)) != 0) {
		/* The host never sees this frame; say so as an overrun. */
		status(c, STS_ERR, FLG_RX_OVR);
	}
}

static uint8_t state_flags(enum can_state s, struct can_bus_err_cnt e)
{
	uint8_t f = 0u;

	if (s == CAN_STATE_BUS_OFF) {
		f |= FLG_TX_BO;
	}
	if (e.tx_err_cnt >= CAN_EP_LEVEL) {
		f |= FLG_TX_EP;
	} else if (e.tx_err_cnt >= CAN_WARN_LEVEL) {
		f |= FLG_TX_WAR;
	}
	if (e.rx_err_cnt >= CAN_EP_LEVEL) {
		f |= FLG_RX_EP;
	} else if (e.rx_err_cnt >= CAN_WARN_LEVEL) {
		f |= FLG_RX_WAR;
	}
	if (s == CAN_STATE_ERROR_WARNING) {
		f |= FLG_EWARN;
	}
	return f;
}

static void on_state(const struct device *dev,
                     struct can_state_change_callback *cb, enum can_state s,
                     struct can_bus_err_cnt e)
{
	struct ctl *c = CONTAINER_OF(cb, struct ctl, state_cb);

	ARG_UNUSED(dev);
	c->state = (uint8_t)s;
	if (s != CAN_STATE_ERROR_ACTIVE) {
		status(c, STS_ERR, state_flags(s, e));
	}
}

static void on_tx(const struct device *dev, int error, void *user)
{
	struct ctl *c = user;
	enum can_state s;
	struct can_bus_err_cnt e;

	if (error == 0) {
		c->tx_done++;
		status(c, STS_TX_COMPLETE, 0u);
		return;
	}
	c->tx_errors++;
	if (can_get_state(dev, &s, &e) != 0) {
		s = CAN_STATE_BUS_OFF;
		memset(&e, 0, sizeof(e));
	}
	status(c, STS_ERR, state_flags(s, e));
}

/* Install or replace one host filter index. */
static void set_filter(struct ctl *c, uint32_t idx, uint32_t id, uint32_t mask)
{
	struct can_filter f;
	int16_t *slot;
	int rc;

	memset(&f, 0, sizeof(f));
	if (id & WIRE_EFF) {
		if (idx >= HOST_EXT_FILTERS) {
			c->filter_errors++;
			return;
		}
		slot = &c->ext_id[idx];
		f.flags = CAN_FILTER_IDE;
		f.id = id & WIRE_EFF_MASK;
		f.mask = mask & WIRE_EFF_MASK;
	} else {
		if (idx >= HOST_STD_FILTERS) {
			c->filter_errors++;
			return;
		}
		slot = &c->std_id[idx];
		f.id = id & WIRE_SFF_MASK;
		f.mask = mask & WIRE_SFF_MASK;
	}

	if (*slot >= 0) {
		can_remove_rx_filter(c->dev, *slot);
		*slot = -1;
	}
	rc = can_add_rx_filter(c->dev, on_rx, c, &f);
	if (rc < 0) {
		/* Out of hardware filter slots, most likely: this part has 28
		 * standard and 8 extended per controller, the host offers 128
		 * and 64. */
		c->filter_errors++;
		c->last_filter_rc = rc;
		return;
	}
	*slot = (int16_t)rc;
}

static int timing_from(struct ctl *c, const uint8_t *d)
{
	struct can_timing t;
	int rc;

	memset(&t, 0, sizeof(t));
	t.prescaler = le32(&d[0]);
	t.prop_seg = 0u;
	t.phase_seg1 = le32(&d[4]);
	t.phase_seg2 = le32(&d[8]);
	t.sjw = le32(&d[12]);
	rc = can_set_timing(c->dev, &t);
	c->last_timing_rc = rc;
	if (rc != 0) {
		c->timing_errors++;
	}
	return rc;
}

void p_can_init(void)
{
	uint8_t i;
	uint32_t k;

	for (i = 0u; i < 2u; i++) {
		struct ctl *c = &ctls[i];

		for (k = 0u; k < HOST_STD_FILTERS; k++) {
			c->std_id[k] = -1;
		}
		for (k = 0u; k < HOST_EXT_FILTERS; k++) {
			c->ext_id[k] = -1;
		}
		if (!device_is_ready(c->dev)) {
			continue;
		}
		can_init_state_change_callback(&c->state_cb, on_state);
		(void)can_add_state_change_callback(c->dev, &c->state_cb);
		/*
		 * Accept everything until the host says otherwise, standard
		 * and extended, in the host's index 0 of each. The host's own
		 * filter table starts out as "match all", so a controller that
		 * started out deaf would disagree with what Linux reports.
		 */
		set_filter(c, 0u, 0u, 0u);
		set_filter(c, 0u, WIRE_EFF, 0u);
	}
}

void p_can_handle(uint8_t which, uint8_t opcode, const uint8_t *d, uint16_t n)
{
	struct ctl *c = &ctls[which & 1u];
	struct can_frame f;
	uint32_t id;
	uint8_t len;
	int was_started;
	int rc;

	if (!device_is_ready(c->dev)) {
		c->bad_op++;
		return;
	}

	switch (opcode) {
	case OP_INIT:
	case OP_BITTIM:
		if (n != 16u) {
			c->bad_size++;
			return;
		}
		/* Timing can only be set on a stopped controller. */
		was_started = c->started;
		if (c->started) {
			(void)can_stop(c->dev);
			c->started = 0;
		}
		if (timing_from(c, d) != 0) {
			return;
		}
		/* Init always starts it; re-timing leaves it as it was. */
		if (opcode == OP_INIT || was_started) {
			if (can_start(c->dev) == 0) {
				c->started = 1;
			}
		}
		return;

	case OP_DEINIT:
		if (c->started) {
			(void)can_stop(c->dev);
			c->started = 0;
		}
		return;

	case OP_FILTER:
		if (n != 12u) {
			c->bad_size++;
			return;
		}
		set_filter(c, le32(&d[0]), le32(&d[4]), le32(&d[8]));
		return;

	case OP_FRAME:
		if (n < FRAME_HDR_BYTES) {
			c->bad_size++;
			return;
		}
		id = le32(&d[0]);
		len = d[4];
		if (len > FRAME_MAX_DATA ||
		    n < (uint16_t)(FRAME_HDR_BYTES + len)) {
			c->bad_size++;
			return;
		}
		memset(&f, 0, sizeof(f));
		if (id & WIRE_EFF) {
			f.flags |= CAN_FRAME_IDE;
			f.id = id & WIRE_EFF_MASK;
		} else {
			f.id = id & WIRE_SFF_MASK;
		}
		if (id & WIRE_RTR) {
			f.flags |= CAN_FRAME_RTR;
		}
		f.dlc = can_bytes_to_dlc(len);
		memcpy(f.data, &d[FRAME_HDR_BYTES], len);
		c->tx++;
		rc = can_send(c->dev, &f, K_NO_WAIT, on_tx, c);
		if (rc == -EAGAIN) {
			c->tx_busy++;
			status(c, STS_ERR, FLG_TX_OVR);
		} else if (rc != 0) {
			c->tx_errors++;
			status(c, STS_ERR, FLG_TX_BO);
		}
		return;

	default:
		c->bad_op++;
		return;
	}
}

int p_can_report(char *out, size_t cap)
{
	size_t used = 0;
	uint32_t hz;
	uint8_t i;
	int n;

	for (i = 0u; i < 2u; i++) {
		struct ctl *c = &ctls[i];

		hz = 0u;
		if (device_is_ready(c->dev)) {
			(void)can_get_core_clock(c->dev, &hz);
		}
		n = snprintk(&out[used], cap - used,
		             "can%u_ready %d\ncan%u_clock_hz %u\ncan%u_started %d\n"
		             "can%u_state %u\ncan%u_tx %u\ncan%u_tx_done %u\n"
		             "can%u_tx_errors %u\ncan%u_tx_busy %u\ncan%u_rx %u\n"
		             "can%u_timing_errors %u\ncan%u_timing_rc %d\n"
		             "can%u_filter_errors %u\ncan%u_filter_rc %d\n"
		             "can%u_bad_op %u\ncan%u_bad_size %u\n",
		             i + 1u, device_is_ready(c->dev) ? 1 : 0,
		             i + 1u, (unsigned)hz, i + 1u, c->started,
		             i + 1u, (unsigned)c->state, i + 1u, (unsigned)c->tx,
		             i + 1u, (unsigned)c->tx_done,
		             i + 1u, (unsigned)c->tx_errors,
		             i + 1u, (unsigned)c->tx_busy, i + 1u, (unsigned)c->rx,
		             i + 1u, (unsigned)c->timing_errors,
		             i + 1u, c->last_timing_rc,
		             i + 1u, (unsigned)c->filter_errors,
		             i + 1u, c->last_filter_rc,
		             i + 1u, (unsigned)c->bad_op,
		             i + 1u, (unsigned)c->bad_size);
		if (n < 0 || (size_t)n >= cap - used) {
			return -1;
		}
		used += (size_t)n;
	}
	return (int)used;
}
