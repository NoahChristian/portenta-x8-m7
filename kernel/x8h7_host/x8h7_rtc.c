// SPDX-License-Identifier: MIT
/*
 * x8h7_rtc - the coprocessor's real-time clock (RTC), peripheral 0x06.
 *
 * Registers one Linux RTC device (rtc1 on this board) with time and alarm.
 * The coprocessor keeps the calendar; this module only moves a 7-byte date
 * across the link: second, minute, hour, day of month, month 0..11, years
 * since 2000, weekday 1 (Monday) .. 7 (Sunday). The coprocessor answers the
 * two reads and never the writes, and sends opcode 0x14 unasked when the
 * alarm fires.
 * See docs/notes/kernel/x8h7_host.md, "The RTC module".
 */
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/mutex.h>
#include <linux/rtc.h>

#include "x8h7_core.h"

#define XRTC_NAME         "x8h7_rtc"

/* Opcodes, as m7/src/p_rtc.c serves them. */
#define XRTC_OP_TIME_PUT  0x01
#define XRTC_OP_TIME_GET  0x02
#define XRTC_OP_ALRM_PUT  0x11
#define XRTC_OP_ALRM_GET  0x12
#define XRTC_OP_ALRM_IEN  0x13
#define XRTC_OP_ALRM_FIRE 0x14

#define XRTC_DATE_BYTES   7
/* The coprocessor enables its alarm interrupt for this byte only. */
#define XRTC_IEN_ON       RTC_AF
#define XRTC_IEN_OFF      0x00
/* A reply comes within a few exchanges; none comes while the crystal is
 * still starting, so this bounds a read of a clock that cannot answer. */
#define XRTC_REPLY_WAIT   msecs_to_jiffies(1500)
/*
 * The coprocessor's alarm compares second, minute, hour and day of month
 * only, so an alarm further ahead than the shortest month could match early.
 * Linux 6.1 has no field to declare that limit, so set_alarm refuses it.
 */
#define XRTC_ALARM_LEAD_MAX_S (28LL * 24 * 3600)

struct xrtc {
	struct rtc_device *rtc;
	struct mutex       lock;       /* one request on the link at a time */
	struct x8h7_reply  reply;
	bool               live;       /* registered: alarm events may go up */
	bool               irq_on;     /* last interrupt state sent */
	bool               fired;      /* an alarm event since the last set */
};

/* Linux counts weekdays 0 (Sunday) .. 6; the chip 1 (Monday) .. 7. */
static u8 xrtc_wday_out(int wday)
{
	return wday ? (u8)wday : 7;
}

static int xrtc_wday_in(u8 wday)
{
	return wday % 7;
}

/* The weekday is derived from the date, never trusted from the caller. */
static void xrtc_encode(struct rtc_time *tm, u8 *b)
{
	struct rtc_time norm;

	rtc_time64_to_tm(rtc_tm_to_time64(tm), &norm);
	b[0] = norm.tm_sec;
	b[1] = norm.tm_min;
	b[2] = norm.tm_hour;
	b[3] = norm.tm_mday;
	b[4] = norm.tm_mon;
	b[5] = norm.tm_year - 100;
	b[6] = xrtc_wday_out(norm.tm_wday);
}

static void xrtc_decode(const u8 *b, struct rtc_time *tm)
{
	memset(tm, 0, sizeof(*tm));
	tm->tm_sec  = b[0];
	tm->tm_min  = b[1];
	tm->tm_hour = b[2];
	tm->tm_mday = b[3];
	tm->tm_mon  = b[4];
	tm->tm_year = b[5] + 100;
	tm->tm_wday = xrtc_wday_in(b[6]);
	tm->tm_yday = rtc_year_days(tm->tm_mday, tm->tm_mon, tm->tm_year);
}

static int xrtc_status(u8 st);

/*
 * Ask for a date and wait for the reply of the same opcode. Any failure is
 * returned as an error and tm is left alone: a timeout, a wrong length or a
 * date that does not validate never reaches the caller as a reading. A
 * one-byte reply is the status a tagged read gets in place of a date.
 */
static int xrtc_fetch(struct xrtc *x, u8 op, struct rtc_time *tm)
{
	u8 b[XRTC_DATE_BYTES];
	int ret;

	mutex_lock(&x->lock);
	ret = x8h7_call(&x->reply, X8H7_PERIPH_RTC, op, 0, NULL, op,
			XRTC_REPLY_WAIT);
	if (!ret && x->reply.sf.size == 1)
		ret = xrtc_status(x->reply.sf.data[0]) ?: -EIO;
	else if (!ret && x->reply.sf.size != XRTC_DATE_BYTES)
		ret = -EIO;
	if (!ret)
		memcpy(b, x->reply.sf.data, sizeof(b));
	mutex_unlock(&x->lock);
	if (ret)
		return ret;

	xrtc_decode(b, tm);
	return rtc_valid_tm(tm);
}

/* The status byte a write is answered with, and a read that cannot be:
 * docs/PROTOCOL.md, "Clock status". */
#define XRTC_ST_OK        0
#define XRTC_ST_NOT_READY 1
#define XRTC_ST_TIMEOUT   2
#define XRTC_ST_BAD_SIZE  3
#define XRTC_ST_BAD_VALUE 4

static int xrtc_status(u8 st)
{
	switch (st) {
	case XRTC_ST_OK:        return 0;
	case XRTC_ST_NOT_READY: return -EAGAIN;   /* crystal not started yet */
	case XRTC_ST_BAD_SIZE:  return -EPROTO;   /* module and firmware disagree */
	case XRTC_ST_BAD_VALUE: return -EINVAL;
	default:                return -EIO;      /* a register timed out */
	}
}

/*
 * A write. Where the coprocessor says it answers one, wait for its status,
 * so a write it refused is an error here rather than a success. Older
 * firmware and the vendor's send no answer, and there success means sent.
 */
static int xrtc_post(struct xrtc *x, u8 op, u16 len, const u8 *data)
{
	int ret;

	mutex_lock(&x->lock);
	if (!x8h7_peer_acks_rtc()) {
		ret = x8h7_send(X8H7_PERIPH_RTC, op, len, data);
		mutex_unlock(&x->lock);
		return ret;
	}
	ret = x8h7_call(&x->reply, X8H7_PERIPH_RTC, op, len, data, op,
			XRTC_REPLY_WAIT);
	if (!ret && x->reply.sf.size != 1)
		ret = -EIO;
	if (!ret)
		ret = xrtc_status(x->reply.sf.data[0]);
	mutex_unlock(&x->lock);
	if (ret && ret != -EAGAIN)
		dev_warn_ratelimited(&x->rtc->dev, "write 0x%02x refused: %d\n",
				     op, ret);
	return ret;
}

static int xrtc_get_time(struct device *dev, struct rtc_time *tm)
{
	return xrtc_fetch(dev_get_drvdata(dev), XRTC_OP_TIME_GET, tm);
}

static int xrtc_put_time(struct device *dev, struct rtc_time *tm)
{
	u8 b[XRTC_DATE_BYTES];

	xrtc_encode(tm, b);
	return xrtc_post(dev_get_drvdata(dev), XRTC_OP_TIME_PUT, sizeof(b), b);
}

static int xrtc_alarm_irq(struct device *dev, unsigned int enabled)
{
	struct xrtc *x = dev_get_drvdata(dev);
	u8 v = enabled ? XRTC_IEN_ON : XRTC_IEN_OFF;
	int ret;

	ret = xrtc_post(x, XRTC_OP_ALRM_IEN, 1, &v);
	if (!ret)
		WRITE_ONCE(x->irq_on, !!enabled);
	return ret;
}

static int xrtc_get_alarm(struct device *dev, struct rtc_wkalrm *wa)
{
	struct xrtc *x = dev_get_drvdata(dev);
	int ret;

	ret = xrtc_fetch(x, XRTC_OP_ALRM_GET, &wa->time);
	if (ret)
		return ret;
	wa->enabled = READ_ONCE(x->irq_on);
	wa->pending = READ_ONCE(x->fired);
	return 0;
}

/*
 * Interrupt off, time written, interrupt on if asked: an interrupt left on
 * by an earlier alarm cannot fire between the writes. The interrupt is
 * enabled here because the clock core arms its timers through set_alarm
 * alone and calls alarm_irq_enable only to turn the interrupt off.
 */
static int xrtc_put_alarm(struct device *dev, struct rtc_wkalrm *wa)
{
	struct xrtc *x = dev_get_drvdata(dev);
	struct rtc_time now;
	u8 b[XRTC_DATE_BYTES];
	int ret;

	ret = xrtc_get_time(dev, &now);
	if (ret)
		return ret;
	if (rtc_tm_to_time64(&wa->time) - rtc_tm_to_time64(&now) >
	    XRTC_ALARM_LEAD_MAX_S)
		return -ERANGE;

	ret = xrtc_alarm_irq(dev, 0);
	if (ret)
		return ret;
	WRITE_ONCE(x->fired, false);

	xrtc_encode(&wa->time, b);
	ret = xrtc_post(x, XRTC_OP_ALRM_PUT, sizeof(b), b);
	if (ret)
		return ret;
	return wa->enabled ? xrtc_alarm_irq(dev, 1) : 0;
}

static const struct rtc_class_ops xrtc_ops = {
	.read_time        = xrtc_get_time,
	.set_time         = xrtc_put_time,
	.read_alarm       = xrtc_get_alarm,
	.set_alarm        = xrtc_put_alarm,
	.alarm_irq_enable = xrtc_alarm_irq,
};

/*
 * Runs with the link lock held, so it never sends. rtc_update_irq only
 * schedules the clock core's work item, which may sleep and send later; it
 * does not sleep here.
 */
static void xrtc_rx(void *ctx, const struct x8h7_subframe *sf)
{
	struct xrtc *x = ctx;

	if (x8h7_reply_offer(&x->reply, sf))
		return;
	if (sf->opcode != XRTC_OP_ALRM_FIRE || sf->size != 1)
		return;
	WRITE_ONCE(x->fired, true);
	if (READ_ONCE(x->live))
		rtc_update_irq(x->rtc, 1, RTC_IRQF | RTC_AF);
}

static void xrtc_detach(void *data)
{
	x8h7_attach(X8H7_PERIPH_RTC, NULL, NULL);
}

static void xrtc_quiet(void *data)
{
	struct xrtc *x = data;

	WRITE_ONCE(x->live, false);
}

/*
 * The receiver is attached before the device registers, because registering
 * reads the alarm and that reply needs somewhere to go. Teardown is devres,
 * in reverse: events stop, the device unregisters, then the receiver goes.
 */
static int xrtc_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct xrtc *x;
	int ret;

	x = devm_kzalloc(dev, sizeof(*x), GFP_KERNEL);
	if (!x)
		return -ENOMEM;
	mutex_init(&x->lock);
	x8h7_reply_init(&x->reply);
	platform_set_drvdata(pdev, x);

	x->rtc = devm_rtc_allocate_device(dev);
	if (IS_ERR(x->rtc))
		return PTR_ERR(x->rtc);
	x->rtc->ops = &xrtc_ops;
	x->rtc->range_min = RTC_TIMESTAMP_BEGIN_2000;
	x->rtc->range_max = RTC_TIMESTAMP_END_2099;

	ret = x8h7_attach(X8H7_PERIPH_RTC, xrtc_rx, x);
	if (ret)
		return ret;
	ret = devm_add_action_or_reset(dev, xrtc_detach, NULL);
	if (ret)
		return ret;

	ret = devm_rtc_register_device(x->rtc);
	if (ret)
		return ret;
	WRITE_ONCE(x->live, true);
	return devm_add_action_or_reset(dev, xrtc_quiet, x);
}

static const struct of_device_id xrtc_of_match[] = {
	{ .compatible = "portenta,x8h7_rtc" },
	{ }
};
MODULE_DEVICE_TABLE(of, xrtc_of_match);

static struct platform_driver xrtc_driver = {
	.driver = {
		.name           = XRTC_NAME,
		.of_match_table = xrtc_of_match,
	},
	.probe = xrtc_probe,
};
module_platform_driver(xrtc_driver);

MODULE_DESCRIPTION("Portenta X8 STM32H747 real-time clock");
MODULE_LICENSE("Dual MIT/GPL");
MODULE_VERSION(X8H7_HOST_VERSION);
