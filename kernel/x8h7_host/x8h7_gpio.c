// SPDX-License-Identifier: MIT
/*
 * x8h7_gpio - the coprocessor's 34 general-purpose input/output (GPIO)
 * lines, peripheral 0x07, as one GPIO chip with an interrupt controller.
 *
 * Every line operation is a subframe to the coprocessor, so the chip sleeps.
 * A read is the only request answered; an enabled edge arrives unasked as an
 * interrupt event, and its handler runs from a work item because a receiver
 * runs inside the exchange and must not send.
 * See docs/notes/kernel/x8h7_host.md, "The GPIO module".
 */
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/bitmap.h>
#include <linux/gpio/driver.h>
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/irqdomain.h>
#include <linux/mutex.h>
#include <linux/pinctrl/pinconf-generic.h>
#include <linux/workqueue.h>

#include "x8h7_core.h"

#define X8H7_GPIO_NAME       "x8h7_gpio"
#define X8H7_GPIO_LINES      34
#define X8H7_GPIO_BASE       160   /* when the device tree gives no `base` */

/* Opcodes and payloads, as m7/src/p_gpio.c defines them. */
#define X8H7_GPIO_OP_MODE    0x10  /* [line, mode] */
#define X8H7_GPIO_OP_EDGE    0x11  /* [line, edges] */
#define X8H7_GPIO_OP_LEVEL   0x20  /* [line, level] */
#define X8H7_GPIO_OP_READ    0x30  /* [line], answered [line, level] */
#define X8H7_GPIO_OP_ARM     0x40  /* [line, on] */
#define X8H7_GPIO_OP_EVENT   0x50  /* [line], sent unasked */

#define X8H7_GPIO_MODE_IN    0x00
#define X8H7_GPIO_MODE_PP    0x01
#define X8H7_GPIO_MODE_OD    0x11

#define X8H7_GPIO_RISE       0x01
#define X8H7_GPIO_FALL       0x02
#define X8H7_GPIO_EDGE_UNSET 0xff  /* this side has not told it yet */

/*
 * Line 28 is PD15. The coprocessor refuses it an interrupt, silently,
 * because external interrupt line 15 is the link's slave-select edge, so it
 * is left out of the interrupt-capable lines here.
 */
#define X8H7_GPIO_NO_IRQ     28

/* The same allowance the identity module gives its replies. */
#define X8H7_GPIO_TIMEOUT    msecs_to_jiffies(1500)

static unsigned long gpio_events;
module_param(gpio_events, ulong, 0444);
MODULE_PARM_DESC(gpio_events, "interrupt events received from the coprocessor");

static unsigned long gpio_events_dropped;
module_param(gpio_events_dropped, ulong, 0444);
MODULE_PARM_DESC(gpio_events_dropped,
	"interrupt events malformed or for a line with no interrupt mapped");

struct x8h7_gpio {
	struct gpio_chip         gc;
	struct mutex             line_lock;  /* one line request at a time */
	struct x8h7_reply        reply;
	DECLARE_BITMAP(output, X8H7_GPIO_LINES);
	DECLARE_BITMAP(open_drain, X8H7_GPIO_LINES);

	struct mutex             irq_lock;   /* the interrupt chip's bus lock */
	DECLARE_BITMAP(armed_want, X8H7_GPIO_LINES);
	DECLARE_BITMAP(armed_sent, X8H7_GPIO_LINES);
	u8                       edge_want[X8H7_GPIO_LINES];
	u8                       edge_sent[X8H7_GPIO_LINES];

	DECLARE_BITMAP(fired, X8H7_GPIO_LINES);
	struct workqueue_struct *wq;
	struct work_struct       deliver;
};

static int x8h7_gpio_tell(u8 opcode, unsigned int line, u8 arg)
{
	u8 msg[2] = { line, arg };

	return x8h7_send(X8H7_PERIPH_GPIO, opcode, sizeof(msg), msg);
}

/* ------------------------------------------------------------- receiving */

/* Inside the exchange: note the line and leave the handler to the work. */
static void x8h7_gpio_rx(void *ctx, const struct x8h7_subframe *sf)
{
	struct x8h7_gpio *g = ctx;

	if (sf->opcode != X8H7_GPIO_OP_EVENT) {
		x8h7_reply_offer(&g->reply, sf);
		return;
	}
	gpio_events++;
	if (sf->size != 1 || sf->data[0] >= X8H7_GPIO_LINES) {
		gpio_events_dropped++;
		return;
	}
	set_bit(sf->data[0], g->fired);
	queue_work(g->wq, &g->deliver);
}

/*
 * Runs each fired line's handler. Edges on one line that arrive before the
 * work runs collapse into one call, which is what an edge interrupt promises.
 */
static void x8h7_gpio_deliver(struct work_struct *work)
{
	struct x8h7_gpio *g = container_of(work, struct x8h7_gpio, deliver);
	unsigned int line, virq;

	for (line = 0; line < X8H7_GPIO_LINES; line++) {
		if (!test_and_clear_bit(line, g->fired))
			continue;
		virq = irq_find_mapping(g->gc.irq.domain, line);
		if (virq)
			handle_nested_irq(virq);
		else
			gpio_events_dropped++;
	}
}

/* ---------------------------------------------------------------- lines */

/* A level is returned only from a reply naming this line; anything else is
 * an error, never a remembered value. */
static int x8h7_gpio_line_read(struct gpio_chip *gc, unsigned int line)
{
	struct x8h7_gpio *g = gpiochip_get_data(gc);
	const struct x8h7_subframe *sf = &g->reply.sf;
	u8 msg = line;
	int ret;

	mutex_lock(&g->line_lock);
	ret = x8h7_call(&g->reply, X8H7_PERIPH_GPIO, X8H7_GPIO_OP_READ,
			sizeof(msg), &msg, X8H7_GPIO_OP_READ,
			X8H7_GPIO_TIMEOUT);
	if (!ret && (sf->size != 2 || sf->data[0] != line))
		ret = -EIO;
	if (!ret)
		ret = sf->data[1] ? 1 : 0;
	mutex_unlock(&g->line_lock);
	return ret;
}

static void x8h7_gpio_line_write(struct gpio_chip *gc, unsigned int line,
				 int value)
{
	struct x8h7_gpio *g = gpiochip_get_data(gc);
	int ret;

	mutex_lock(&g->line_lock);
	ret = x8h7_gpio_tell(X8H7_GPIO_OP_LEVEL, line, value ? 1 : 0);
	mutex_unlock(&g->line_lock);
	if (ret)
		dev_warn_ratelimited(gc->parent, "line %u: write failed: %d\n",
				     line, ret);
}

static int x8h7_gpio_make_input(struct gpio_chip *gc, unsigned int line)
{
	struct x8h7_gpio *g = gpiochip_get_data(gc);
	int ret;

	mutex_lock(&g->line_lock);
	ret = x8h7_gpio_tell(X8H7_GPIO_OP_MODE, line, X8H7_GPIO_MODE_IN);
	if (!ret)
		__clear_bit(line, g->output);
	mutex_unlock(&g->line_lock);
	return ret;
}

/* The level goes first, so the line drives it from the moment it is an
 * output; the drive is whatever set_config last chose for the line. */
static int x8h7_gpio_make_output(struct gpio_chip *gc, unsigned int line,
				 int value)
{
	struct x8h7_gpio *g = gpiochip_get_data(gc);
	u8 mode;
	int ret;

	mutex_lock(&g->line_lock);
	mode = test_bit(line, g->open_drain) ? X8H7_GPIO_MODE_OD :
					       X8H7_GPIO_MODE_PP;
	ret = x8h7_gpio_tell(X8H7_GPIO_OP_LEVEL, line, value ? 1 : 0);
	if (!ret)
		ret = x8h7_gpio_tell(X8H7_GPIO_OP_MODE, line, mode);
	if (!ret)
		__set_bit(line, g->output);
	mutex_unlock(&g->line_lock);
	return ret;
}

/* The coprocessor cannot be asked, so this is the last direction this
 * module set; a line it has never set reports input. */
static int x8h7_gpio_direction(struct gpio_chip *gc, unsigned int line)
{
	struct x8h7_gpio *g = gpiochip_get_data(gc);

	return test_bit(line, g->output) ? GPIO_LINE_DIRECTION_OUT :
					   GPIO_LINE_DIRECTION_IN;
}

/* Open drain or push-pull. Recorded for the next output, and applied now
 * to a line that is already one. */
static int x8h7_gpio_config(struct gpio_chip *gc, unsigned int line,
			    unsigned long config)
{
	struct x8h7_gpio *g = gpiochip_get_data(gc);
	bool od;
	int ret = 0;

	switch (pinconf_to_config_param(config)) {
	case PIN_CONFIG_DRIVE_OPEN_DRAIN:
		od = true;
		break;
	case PIN_CONFIG_DRIVE_PUSH_PULL:
		od = false;
		break;
	default:
		return -ENOTSUPP;
	}

	mutex_lock(&g->line_lock);
	if (test_bit(line, g->output))
		ret = x8h7_gpio_tell(X8H7_GPIO_OP_MODE, line,
				     od ? X8H7_GPIO_MODE_OD :
					  X8H7_GPIO_MODE_PP);
	if (!ret)
		__assign_bit(line, g->open_drain, od);
	mutex_unlock(&g->line_lock);
	return ret;
}

/* ------------------------------------------------------------ interrupts */

/*
 * Mask, unmask and set_type run under a spinlock and only record what is
 * wanted; the bus unlock that follows them sends the difference. The edge
 * goes before the enable, because the coprocessor arms an enabled line with
 * whatever edge it holds at that moment.
 */
static void x8h7_gpio_irq_off(struct irq_data *d)
{
	struct gpio_chip *gc = irq_data_get_irq_chip_data(d);
	struct x8h7_gpio *g = gpiochip_get_data(gc);
	irq_hw_number_t line = irqd_to_hwirq(d);

	clear_bit(line, g->armed_want);
	gpiochip_disable_irq(gc, line);
}

static void x8h7_gpio_irq_on(struct irq_data *d)
{
	struct gpio_chip *gc = irq_data_get_irq_chip_data(d);
	struct x8h7_gpio *g = gpiochip_get_data(gc);
	irq_hw_number_t line = irqd_to_hwirq(d);

	gpiochip_enable_irq(gc, line);
	set_bit(line, g->armed_want);
}

/* Edges only: the coprocessor reports a change, never a held level. */
static int x8h7_gpio_irq_edge(struct irq_data *d, unsigned int type)
{
	struct x8h7_gpio *g = gpiochip_get_data(irq_data_get_irq_chip_data(d));
	u8 edges;

	switch (type & IRQ_TYPE_SENSE_MASK) {
	case IRQ_TYPE_EDGE_RISING:
		edges = X8H7_GPIO_RISE;
		break;
	case IRQ_TYPE_EDGE_FALLING:
		edges = X8H7_GPIO_FALL;
		break;
	case IRQ_TYPE_EDGE_BOTH:
		edges = X8H7_GPIO_RISE | X8H7_GPIO_FALL;
		break;
	default:
		return -EINVAL;
	}
	g->edge_want[irqd_to_hwirq(d)] = edges;
	return 0;
}

static void x8h7_gpio_irq_lock(struct irq_data *d)
{
	struct x8h7_gpio *g = gpiochip_get_data(irq_data_get_irq_chip_data(d));

	mutex_lock(&g->irq_lock);
}

/* What fails to send stays unsent, so the next unlock retries it. */
static void x8h7_gpio_irq_commit(struct irq_data *d)
{
	struct gpio_chip *gc = irq_data_get_irq_chip_data(d);
	struct x8h7_gpio *g = gpiochip_get_data(gc);
	irq_hw_number_t line = irqd_to_hwirq(d);
	bool armed = test_bit(line, g->armed_want);
	int ret = 0;

	if (g->edge_want[line] != g->edge_sent[line]) {
		ret = x8h7_gpio_tell(X8H7_GPIO_OP_EDGE, line,
				     g->edge_want[line]);
		if (!ret)
			g->edge_sent[line] = g->edge_want[line];
	}
	if (!ret && armed != test_bit(line, g->armed_sent)) {
		ret = x8h7_gpio_tell(X8H7_GPIO_OP_ARM, line, armed);
		if (!ret)
			__assign_bit(line, g->armed_sent, armed);
	}
	mutex_unlock(&g->irq_lock);
	if (ret)
		dev_warn_ratelimited(gc->parent,
				     "line %lu: interrupt setup failed: %d\n",
				     line, ret);
}

static const struct irq_chip x8h7_gpio_irq_chip = {
	.name                = "x8h7_gpio-irq",
	.irq_mask            = x8h7_gpio_irq_off,
	.irq_unmask          = x8h7_gpio_irq_on,
	.irq_set_type        = x8h7_gpio_irq_edge,
	.irq_bus_lock        = x8h7_gpio_irq_lock,
	.irq_bus_sync_unlock = x8h7_gpio_irq_commit,
	.flags               = IRQCHIP_IMMUTABLE,
	GPIOCHIP_IRQ_RESOURCE_HELPERS,
};

static void x8h7_gpio_irq_lines(struct gpio_chip *gc, unsigned long *valid,
				unsigned int ngpios)
{
	clear_bit(X8H7_GPIO_NO_IRQ, valid);
}

/* -------------------------------------------------------------- platform */

static int x8h7_gpio_probe(struct platform_device *pdev)
{
	struct x8h7_gpio *g;
	struct gpio_irq_chip *girq;
	u32 base;
	int ret;

	g = devm_kzalloc(&pdev->dev, sizeof(*g), GFP_KERNEL);
	if (!g)
		return -ENOMEM;
	if (of_property_read_u32(pdev->dev.of_node, "base", &base))
		base = X8H7_GPIO_BASE;
	mutex_init(&g->line_lock);
	mutex_init(&g->irq_lock);
	x8h7_reply_init(&g->reply);
	/* Both edges is what the coprocessor arms with when told none. */
	memset(g->edge_want, X8H7_GPIO_RISE | X8H7_GPIO_FALL,
	       sizeof(g->edge_want));
	memset(g->edge_sent, X8H7_GPIO_EDGE_UNSET, sizeof(g->edge_sent));
	INIT_WORK(&g->deliver, x8h7_gpio_deliver);
	g->wq = alloc_ordered_workqueue(X8H7_GPIO_NAME, WQ_HIGHPRI);
	if (!g->wq)
		return -ENOMEM;

	g->gc.label            = X8H7_GPIO_NAME;
	g->gc.parent           = &pdev->dev;
	g->gc.owner            = THIS_MODULE;
	g->gc.base             = base;
	g->gc.ngpio            = X8H7_GPIO_LINES;
	g->gc.can_sleep        = true;
	g->gc.get              = x8h7_gpio_line_read;
	g->gc.set              = x8h7_gpio_line_write;
	g->gc.direction_input  = x8h7_gpio_make_input;
	g->gc.direction_output = x8h7_gpio_make_output;
	g->gc.get_direction    = x8h7_gpio_direction;
	g->gc.set_config       = x8h7_gpio_config;

	girq = &g->gc.irq;
	gpio_irq_chip_set_chip(girq, &x8h7_gpio_irq_chip);
	girq->handler         = handle_simple_irq;
	girq->default_type    = IRQ_TYPE_NONE;
	girq->threaded        = true;
	girq->init_valid_mask = x8h7_gpio_irq_lines;

	ret = gpiochip_add_data(&g->gc, g);
	if (ret)
		goto err_wq;
	/* After the chip, so an event never meets a missing domain. */
	ret = x8h7_attach(X8H7_PERIPH_GPIO, x8h7_gpio_rx, g);
	if (ret)
		goto err_chip;
	platform_set_drvdata(pdev, g);
	return 0;

err_chip:
	gpiochip_remove(&g->gc);
err_wq:
	destroy_workqueue(g->wq);
	return ret;
}

/*
 * Probe in reverse: the receiver first, so no event queues work; the queue
 * next, which finishes any handler already queued; the chip last, which
 * disposes every mapped interrupt and removes the domain before this
 * module's text, which they point into, is freed.
 */
static int x8h7_gpio_remove(struct platform_device *pdev)
{
	struct x8h7_gpio *g = platform_get_drvdata(pdev);

	x8h7_attach(X8H7_PERIPH_GPIO, NULL, NULL);
	destroy_workqueue(g->wq);
	gpiochip_remove(&g->gc);
	return 0;
}

static const struct of_device_id x8h7_gpio_of_match[] = {
	{ .compatible = "portenta,x8h7_gpio" },
	{ }
};
MODULE_DEVICE_TABLE(of, x8h7_gpio_of_match);

static struct platform_driver x8h7_gpio_driver = {
	.driver = {
		.name           = X8H7_GPIO_NAME,
		.of_match_table = x8h7_gpio_of_match,
	},
	.probe  = x8h7_gpio_probe,
	.remove = x8h7_gpio_remove,
};
module_platform_driver(x8h7_gpio_driver);

MODULE_DESCRIPTION("Portenta X8 GPIO lines on the STM32H747");
MODULE_LICENSE("Dual MIT/GPL");
MODULE_VERSION(X8H7_HOST_VERSION);
