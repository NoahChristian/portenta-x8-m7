// SPDX-License-Identifier: MIT
/*
 * x8h7_pwm - the coprocessor's ten pulse-width modulation (PWM) outputs,
 * peripheral 0x02, as one pwm_chip of ten channels.
 *
 * A setting is opcode = output (0..9) with 8 bytes, little-endian: word 0 is
 * bit 0 enable, bit 1 inverted polarity, bits 31..2 duty in nanoseconds;
 * word 1 is the period in nanoseconds. It gets no reply. A capture is opcode
 * 0x60 | output, answered by the same opcode and layout carrying the measured
 * high time and period, or not answered at all when it cannot measure.
 * See docs/notes/kernel/x8h7_host.md, "The PWM module".
 */
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/pwm.h>
#include <linux/mutex.h>
#include <linux/jiffies.h>
#include <linux/minmax.h>
#include <asm/unaligned.h>

#include "x8h7_core.h"

#define X8H7_PWM_NAME        "x8h7_pwm"
#define X8H7_PWM_OUTPUTS     10
#define X8H7_PWM_OP_CAPTURE  0x60
#define X8H7_PWM_WIRE_BYTES  8
#define X8H7_PWM_ENABLE      BIT(0)
#define X8H7_PWM_INVERTED    BIT(1)
#define X8H7_PWM_DUTY_SHIFT  2
/* The duty field is 30 bits wide, the period field 32. */
#define X8H7_PWM_DUTY_MAX_NS   0x3FFFFFFFu
#define X8H7_PWM_PERIOD_MAX_NS U32_MAX

/* What was last sent for one output: the coprocessor has no read-back. */
struct x8h7_pwm_out {
	u32  period_ns;
	u32  duty_ns;
	bool enabled;
	bool inverted;
};

struct x8h7_pwm {
	struct pwm_chip     chip;
	struct mutex        lock;        /* out[] and the settings sent */
	struct mutex        call_lock;   /* one capture at a time */
	struct x8h7_reply   reply;
	struct x8h7_pwm_out out[X8H7_PWM_OUTPUTS];
};

static struct x8h7_pwm *x8h7_pwm_of(struct pwm_chip *chip)
{
	return container_of(chip, struct x8h7_pwm, chip);
}

/* Receivers run under the link lock: hand the subframe over, never send. */
static void x8h7_pwm_rx(void *ctx, const struct x8h7_subframe *sf)
{
	struct x8h7_pwm *p = ctx;

	x8h7_reply_offer(&p->reply, sf);
}

static void x8h7_pwm_encode(const struct x8h7_pwm_out *o,
			    u8 wire[X8H7_PWM_WIRE_BYTES])
{
	u32 w0 = o->duty_ns << X8H7_PWM_DUTY_SHIFT;

	if (o->enabled)
		w0 |= X8H7_PWM_ENABLE;
	if (o->inverted)
		w0 |= X8H7_PWM_INVERTED;
	put_unaligned_le32(w0, wire);
	put_unaligned_le32(o->period_ns, wire + 4);
}

/* Send one output's setting and record it only once the send succeeded, so
 * get_state never reports a setting the coprocessor was not given. Caller
 * holds p->lock. */
static int x8h7_pwm_send(struct x8h7_pwm *p, unsigned int hw,
			 const struct x8h7_pwm_out *o)
{
	u8 wire[X8H7_PWM_WIRE_BYTES];
	int ret;

	x8h7_pwm_encode(o, wire);
	ret = x8h7_send(X8H7_PERIPH_PWM, hw, sizeof(wire), wire);
	if (!ret)
		p->out[hw] = *o;
	return ret;
}

/*
 * The request is clamped to what the wire can carry - period to 32 bits,
 * duty to 30 bits and to the period - so get_state returns exactly what was
 * sent and reapplying it is a no-op. The coprocessor may round further to
 * its timer's resolution; that is not reported back.
 */
static int x8h7_pwm_apply(struct pwm_chip *chip, struct pwm_device *pwm,
			  const struct pwm_state *state)
{
	struct x8h7_pwm *p = x8h7_pwm_of(chip);
	struct x8h7_pwm_out o;
	u64 period = min_t(u64, state->period, X8H7_PWM_PERIOD_MAX_NS);
	u64 duty = min3(state->duty_cycle, period, (u64)X8H7_PWM_DUTY_MAX_NS);
	int ret;

	o.period_ns = period;
	o.duty_ns = duty;
	o.enabled = state->enabled;
	o.inverted = state->polarity == PWM_POLARITY_INVERSED;

	mutex_lock(&p->lock);
	ret = x8h7_pwm_send(p, pwm->hwpwm, &o);
	mutex_unlock(&p->lock);
	return ret;
}

/* 6.1's signature returns int; nothing here can fail. */
static int x8h7_pwm_get_state(struct pwm_chip *chip, struct pwm_device *pwm,
			      struct pwm_state *state)
{
	struct x8h7_pwm *p = x8h7_pwm_of(chip);
	const struct x8h7_pwm_out *o = &p->out[pwm->hwpwm];

	mutex_lock(&p->lock);
	state->period = o->period_ns;
	state->duty_cycle = o->duty_ns;
	state->enabled = o->enabled;
	state->polarity = o->inverted ? PWM_POLARITY_INVERSED :
					PWM_POLARITY_NORMAL;
	mutex_unlock(&p->lock);
	return 0;
}

/* Releasing an output (unexport, or a consumer letting go) turns it off. */
static void x8h7_pwm_free(struct pwm_chip *chip, struct pwm_device *pwm)
{
	struct x8h7_pwm *p = x8h7_pwm_of(chip);
	struct x8h7_pwm_out o;

	mutex_lock(&p->lock);
	o = p->out[pwm->hwpwm];
	if (o.enabled) {
		o.enabled = false;
		if (x8h7_pwm_send(p, pwm->hwpwm, &o))
			dev_warn(chip->dev, "pwm%u: turning off on release failed\n",
				 pwm->hwpwm);
	}
	mutex_unlock(&p->lock);
}

/*
 * The framework's timeout is in milliseconds. Only a reply carrying this
 * output's capture opcode completes the call, and one arriving after the
 * call gave up is dropped, so a timeout or a short reply is an error and
 * never a reading. The payload is ignored by the coprocessor; the output's
 * own setting is sent so the request keeps its 8-byte length.
 */
static int x8h7_pwm_capture(struct pwm_chip *chip, struct pwm_device *pwm,
			    struct pwm_capture *result, unsigned long timeout)
{
	struct x8h7_pwm *p = x8h7_pwm_of(chip);
	u8 op = X8H7_PWM_OP_CAPTURE | pwm->hwpwm;
	u8 wire[X8H7_PWM_WIRE_BYTES];
	int ret;

	mutex_lock(&p->lock);
	x8h7_pwm_encode(&p->out[pwm->hwpwm], wire);
	mutex_unlock(&p->lock);

	mutex_lock(&p->call_lock);
	ret = x8h7_call(&p->reply, X8H7_PERIPH_PWM, op, sizeof(wire), wire, op,
			msecs_to_jiffies(timeout));
	if (!ret && p->reply.sf.size < X8H7_PWM_WIRE_BYTES)
		ret = -EIO;
	if (!ret) {
		result->duty_cycle = get_unaligned_le32(p->reply.sf.data) >>
				     X8H7_PWM_DUTY_SHIFT;
		result->period = get_unaligned_le32(p->reply.sf.data + 4);
	}
	mutex_unlock(&p->call_lock);
	return ret;
}

static const struct pwm_ops x8h7_pwm_ops = {
	.apply     = x8h7_pwm_apply,
	.get_state = x8h7_pwm_get_state,
	.free      = x8h7_pwm_free,
	.capture   = x8h7_pwm_capture,
	.owner     = THIS_MODULE,
};

static int x8h7_pwm_probe(struct platform_device *pdev)
{
	struct x8h7_pwm *p;
	int ret;

	p = devm_kzalloc(&pdev->dev, sizeof(*p), GFP_KERNEL);
	if (!p)
		return -ENOMEM;
	mutex_init(&p->lock);
	mutex_init(&p->call_lock);
	x8h7_reply_init(&p->reply);
	p->chip.dev = &pdev->dev;
	p->chip.ops = &x8h7_pwm_ops;
	p->chip.npwm = X8H7_PWM_OUTPUTS;
	platform_set_drvdata(pdev, p);

	ret = x8h7_attach(X8H7_PERIPH_PWM, x8h7_pwm_rx, p);
	if (ret)
		return ret;
	ret = pwmchip_add(&p->chip);
	if (ret) {
		x8h7_attach(X8H7_PERIPH_PWM, NULL, NULL);
		return ret;
	}
	return 0;
}

/* The chip goes first: removing it unexports every output, which sends the
 * turn-off from free and waits for a sysfs capture read in progress. Then
 * the receiver goes, so nothing calls into this module once it unloads. */
static int x8h7_pwm_remove(struct platform_device *pdev)
{
	struct x8h7_pwm *p = platform_get_drvdata(pdev);

	pwmchip_remove(&p->chip);
	x8h7_attach(X8H7_PERIPH_PWM, NULL, NULL);
	return 0;
}

static const struct of_device_id x8h7_pwm_of_match[] = {
	{ .compatible = "portenta,x8h7_pwm" },
	{ }
};
MODULE_DEVICE_TABLE(of, x8h7_pwm_of_match);

static struct platform_driver x8h7_pwm_driver = {
	.driver = {
		.name           = X8H7_PWM_NAME,
		.of_match_table = x8h7_pwm_of_match,
	},
	.probe  = x8h7_pwm_probe,
	.remove = x8h7_pwm_remove,
};
module_platform_driver(x8h7_pwm_driver);

MODULE_DESCRIPTION("Portenta X8 pulse-width modulation on the STM32H747");
MODULE_LICENSE("Dual MIT/GPL");
MODULE_VERSION(X8H7_HOST_VERSION);
