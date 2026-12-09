// SPDX-License-Identifier: MIT
/*
 * x8h7_adc - the coprocessor's eight analog inputs, peripheral 0x01, as an
 * industrial input/output (IIO) device.
 *
 *   /sys/bus/iio/devices/iio:deviceN/in_voltage<0..7>_raw   one conversion
 *   /sys/bus/iio/devices/iio:deviceN/in_voltage_scale       shared by all
 *
 * Input n is the board's pin An. A read asks the coprocessor for one
 * conversion with opcode n + 1 and waits for the reply carrying that same
 * opcode, a 16-bit little-endian count. A read that gets no reply returns an
 * error and never a number.
 * See docs/notes/kernel/x8h7_host.md, "The ADC module".
 */
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/mutex.h>
#include <linux/iio/iio.h>
#include <asm/unaligned.h>

#include "x8h7_core.h"

#define X8H7_ADC_NAME       "x8h7_adc"
#define X8H7_ADC_INPUTS     8
#define X8H7_ADC_REPLY_SIZE 2       /* bytes: one uint16, little-endian */
#define X8H7_ADC_FULL_SCALE 65535   /* counts */
/*
 * The span 65535 counts covers, in millivolts. Measured on 2026-12-08 by
 * sweeping A5 (converter 3) and A0 (converter 1) from 0 to 3.0 V: 21131.6
 * and 21152.6 counts per volt, so 3.10 V on both. A reference of 3.10 V and
 * one of 3.3 V with a 6.4% gain error read the same, so this is the
 * measured span, not a reference voltage.
 * See docs/notes/kernel/x8h7_host.md, "The ADC module".
 */
#define X8H7_ADC_SPAN_MV    3100

struct x8h7_adc {
	struct mutex      call_lock;    /* one conversion request at a time */
	struct x8h7_reply reply;
};

/* Opcode for input n is n + 1, both ways; 0 and anything past 8 are unused. */
static u8 x8h7_adc_opcode(unsigned int input)
{
	return input + 1;
}

/*
 * Runs with the link lock held, so it only hands the subframe on. The reply
 * matcher takes a subframe only while a read awaits exactly its opcode, so a
 * reply that arrives after its read gave up is dropped here rather than being
 * kept for the next read of that input.
 */
static void x8h7_adc_rx(void *ctx, const struct x8h7_subframe *sf)
{
	struct x8h7_adc *adc = ctx;

	x8h7_reply_offer(&adc->reply, sf);
}

/* One conversion. The count goes to *count only on success. */
static int x8h7_adc_convert(struct x8h7_adc *adc, unsigned int input,
			    u16 *count)
{
	u8 op = x8h7_adc_opcode(input);
	int ret;

	mutex_lock(&adc->call_lock);
	ret = x8h7_call(&adc->reply, X8H7_PERIPH_ADC, op, 0, NULL, op,
			X8H7_REPLY_TIMEOUT);
	if (!ret && adc->reply.sf.size != X8H7_ADC_REPLY_SIZE)
		ret = -EIO;
	if (!ret)
		*count = get_unaligned_le16(adc->reply.sf.data);
	mutex_unlock(&adc->call_lock);
	return ret;
}

static int x8h7_adc_read_raw(struct iio_dev *indio_dev,
			     const struct iio_chan_spec *chan,
			     int *val, int *val2, long mask)
{
	struct x8h7_adc *adc = iio_priv(indio_dev);
	u16 count;
	int ret;

	if (mask == IIO_CHAN_INFO_SCALE) {
		/* Millivolts per count: the measured 3.10 V span over 65535. */
		*val = X8H7_ADC_SPAN_MV;
		*val2 = X8H7_ADC_FULL_SCALE;
		return IIO_VAL_FRACTIONAL;
	}
	if (mask != IIO_CHAN_INFO_RAW)
		return -EINVAL;

	ret = x8h7_adc_convert(adc, chan->channel, &count);
	if (ret)
		return ret;
	*val = count;
	return IIO_VAL_INT;
}

static const struct iio_info x8h7_adc_iio_info = {
	.read_raw = x8h7_adc_read_raw,
};

#define X8H7_ADC_INPUT(n) {						\
	.type                     = IIO_VOLTAGE,			\
	.indexed                  = 1,					\
	.channel                  = (n),				\
	.info_mask_separate       = BIT(IIO_CHAN_INFO_RAW),		\
	.info_mask_shared_by_type = BIT(IIO_CHAN_INFO_SCALE),		\
}

static const struct iio_chan_spec x8h7_adc_inputs[X8H7_ADC_INPUTS] = {
	X8H7_ADC_INPUT(0), X8H7_ADC_INPUT(1),
	X8H7_ADC_INPUT(2), X8H7_ADC_INPUT(3),
	X8H7_ADC_INPUT(4), X8H7_ADC_INPUT(5),
	X8H7_ADC_INPUT(6), X8H7_ADC_INPUT(7),
};

static void x8h7_adc_detach(void *unused)
{
	x8h7_attach(X8H7_PERIPH_ADC, NULL, NULL);
}

/*
 * Everything is device-managed, so removal is devres unwinding in reverse:
 * the IIO device is unregistered first, its attribute files drained of
 * readers, and only then is the receiver detached. No read can be in flight
 * against a detached receiver, and none can reach this module after unload.
 */
static int x8h7_adc_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct iio_dev *indio_dev;
	struct x8h7_adc *adc;
	int ret;

	indio_dev = devm_iio_device_alloc(dev, sizeof(*adc));
	if (!indio_dev)
		return -ENOMEM;
	adc = iio_priv(indio_dev);
	mutex_init(&adc->call_lock);
	x8h7_reply_init(&adc->reply);

	/* The node's own name, which is what the bench reads back. */
	indio_dev->name = dev_name(dev);
	indio_dev->info = &x8h7_adc_iio_info;
	indio_dev->modes = INDIO_DIRECT_MODE;
	indio_dev->channels = x8h7_adc_inputs;
	indio_dev->num_channels = ARRAY_SIZE(x8h7_adc_inputs);

	ret = x8h7_attach(X8H7_PERIPH_ADC, x8h7_adc_rx, adc);
	if (ret)
		return dev_err_probe(dev, ret, "cannot attach to the link\n");
	ret = devm_add_action_or_reset(dev, x8h7_adc_detach, NULL);
	if (ret)
		return ret;

	ret = devm_iio_device_register(dev, indio_dev);
	if (ret)
		return dev_err_probe(dev, ret, "cannot register the IIO device\n");
	return 0;
}

static const struct of_device_id x8h7_adc_of_match[] = {
	{ .compatible = "portenta,x8h7_adc" },
	{ }
};
MODULE_DEVICE_TABLE(of, x8h7_adc_of_match);

static struct platform_driver x8h7_adc_driver = {
	.driver = {
		.name           = X8H7_ADC_NAME,
		.of_match_table = x8h7_adc_of_match,
	},
	.probe = x8h7_adc_probe,
};
module_platform_driver(x8h7_adc_driver);

MODULE_DESCRIPTION("Portenta X8 STM32H747 analog inputs");
MODULE_LICENSE("Dual MIT/GPL");
MODULE_VERSION(X8H7_HOST_VERSION);
