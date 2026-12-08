/*
 * p_gpio - the 34-pin general-purpose input/output (GPIO) expander,
 * identifier 0x07.
 *
 * SPDX-License-Identifier: MIT
 *
 * THE WIRE, from the host's module (interface fact; docs/PROVENANCE.md):
 *
 *   0x10 direction   [pin, mode]  mode 0x00 input, 0x01 push-pull output,
 *                                 0x11 open-drain output
 *   0x11 irq type    [pin, type]  bit 0 rising edge, bit 1 falling edge
 *   0x20 write       [pin, level]
 *   0x30 read        [pin]        reply 0x30 [pin, level], exactly 2 bytes
 *   0x40 irq enable  [pin, on]
 *   0x50 interrupt   [pin]        sent unasked when an enabled edge occurs
 *   0x60 irq ack     [pin]        accepted and counted; nothing waits on it
 *
 * WHICH PIN IS WHICH NUMBER. The board's order, from its pinout: seven plain
 * pins, then the eight analog inputs, the two CAN pairs, the four serial
 * pins and the PWM pins. So most of these pins are ALSO a peripheral's pin,
 * and the host may take one as a plain pin at any time; this side obeys,
 * which takes it from the peripheral until that peripheral is set up again.
 * That is the stock behavior and the hardware's, not a choice made here.
 *
 * ONE PIN IS REFUSED AN INTERRUPT. The part has one external interrupt line
 * per pin NUMBER, shared by every port, and line 15 is the inter-chip link's
 * slave-select edge on PA15. Expander pin 28 is PD15; enabling its interrupt
 * would move line 15 to port D and the link would stop seeing its own
 * exchanges begin. The pin still works as an input and an output.
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/sys/printk.h>
#include <string.h>

#include "periph.h"
#include "x8h7.h"

#define GPIO_PINS 34u

#define OP_DIR      0x10u
#define OP_IRQ_TYPE 0x11u
#define OP_WRITE    0x20u
#define OP_READ     0x30u
#define OP_IRQ_EN   0x40u
#define OP_IRQ      0x50u
#define OP_IRQ_ACK  0x60u

#define XMODE_INPUT  0x00u
#define XMODE_PP     0x01u
#define XMODE_OD     0x11u

#define EDGE_RISE   0x01u
#define EDGE_FALL   0x02u

/* The external interrupt line the link's slave-select edge uses. */
#define LINK_EXTI_PIN 15u

enum { PA, PB, PC, PD, PE, PF, PORTS };

static const struct device *const ports[PORTS] = {
	DEVICE_DT_GET(DT_NODELABEL(gpioa)),
	DEVICE_DT_GET(DT_NODELABEL(gpiob)),
	DEVICE_DT_GET(DT_NODELABEL(gpioc)),
	DEVICE_DT_GET(DT_NODELABEL(gpiod)),
	DEVICE_DT_GET(DT_NODELABEL(gpioe)),
	DEVICE_DT_GET(DT_NODELABEL(gpiof)),
};

struct xpin {
	uint8_t port;
	uint8_t pin;
};

/* The board's expander numbering, 0..33. */
static const struct xpin xpins[GPIO_PINS] = {
	{ PF, 8 }, { PF, 6 }, { PF, 3 }, { PF, 4 }, { PF, 12 },
	{ PE, 10 }, { PE, 11 },
	/* the analog inputs, A0..A7 */
	{ PF, 11 }, { PA, 6 }, { PF, 13 }, { PB, 1 }, { PC, 4 },
	{ PF, 7 }, { PF, 9 }, { PF, 5 },
	/* the first CAN pair, then the second */
	{ PD, 1 }, { PD, 0 }, { PB, 6 }, { PB, 5 },
	/* the serial port: transmit, receive, request and clear to send */
	{ PD, 5 }, { PD, 6 }, { PD, 4 }, { PD, 3 },
	/* the PWM pins */
	{ PC, 7 }, { PA, 9 }, { PA, 10 }, { PB, 10 }, { PA, 11 },
	{ PD, 15 }, { PA, 8 }, { PC, 6 }, { PA, 12 }, { PC, 8 },
};

static uint8_t edges[GPIO_PINS];     /* EDGE_* as the host last set them */
static struct gpio_callback cbs[PORTS];
static gpio_port_pins_t armed[PORTS]; /* pins whose callback is live */

static uint32_t ops_n;
static uint32_t bad_pin_n;
static uint32_t bad_size_n;
static uint32_t bad_op_n;
static uint32_t errors_n;
static uint32_t irqs_n;
static uint32_t irq_refused_n;
static uint32_t acks_n;
static int last_err;

static int index_of(uint8_t port, uint8_t pin)
{
	uint8_t i;

	for (i = 0u; i < GPIO_PINS; i++) {
		if (xpins[i].port == port && xpins[i].pin == pin) {
			return i;
		}
	}
	return -1;
}

/* Interrupt context: say which pin moved, and nothing else. */
static void on_edge(const struct device *dev, struct gpio_callback *cb,
                    gpio_port_pins_t pins)
{
	uint8_t port = (uint8_t)(cb - cbs);
	uint8_t pin;

	ARG_UNUSED(dev);

	for (pin = 0u; pin < 16u; pin++) {
		int idx;
		uint8_t b;

		if ((pins & BIT(pin)) == 0u || (armed[port] & BIT(pin)) == 0u) {
			continue;
		}
		idx = index_of(port, pin);
		if (idx < 0) {
			continue;
		}
		b = (uint8_t)idx;
		irqs_n++;
		(void)periph_reply(X8H7_PERIPH_GPIO, OP_IRQ, &b, 1u);
	}
}

void p_gpio_init(void)
{
	uint8_t p;

	for (p = 0u; p < PORTS; p++) {
		gpio_init_callback(&cbs[p], on_edge, 0u);
		armed[p] = 0u;
	}
	memset(edges, 0, sizeof(edges));
	/*
	 * No pin is touched here. Every one of them belongs to a peripheral
	 * or is left as the reset state set it until the host says otherwise.
	 */
}

static void note(int rc)
{
	if (rc != 0) {
		errors_n++;
		last_err = rc;
	}
}

static void pin_irq_enable(uint8_t i, int on)
{
	const struct xpin *x = &xpins[i];
	const struct device *dev = ports[x->port];
	gpio_flags_t trig;

	if (!on) {
		note(gpio_pin_interrupt_configure(dev, x->pin,
		                                  GPIO_INT_DISABLE));
		armed[x->port] &= ~BIT(x->pin);
		cbs[x->port].pin_mask = armed[x->port];
		if (armed[x->port] == 0u) {
			(void)gpio_remove_callback(dev, &cbs[x->port]);
		}
		return;
	}

	if (x->pin == LINK_EXTI_PIN) {
		irq_refused_n++;
		return;
	}

	switch (edges[i] & (EDGE_RISE | EDGE_FALL)) {
	case EDGE_RISE:
		trig = GPIO_INT_EDGE_RISING;
		break;
	case EDGE_FALL:
		trig = GPIO_INT_EDGE_FALLING;
		break;
	default:
		/* Both, and also the host enabling before it set a type. */
		trig = GPIO_INT_EDGE_BOTH;
		break;
	}

	armed[x->port] |= BIT(x->pin);
	cbs[x->port].pin_mask = armed[x->port];
	(void)gpio_add_callback(dev, &cbs[x->port]);
	note(gpio_pin_interrupt_configure(dev, x->pin, trig));
}

void p_gpio_handle(uint8_t opcode, const uint8_t *d, uint16_t n)
{
	const struct xpin *x;
	const struct device *dev;
	uint8_t i;
	uint8_t reply[2];
	int v;

	ops_n++;
	if (n < 1u) {
		bad_size_n++;
		return;
	}
	i = d[0];
	if (i >= GPIO_PINS) {
		bad_pin_n++;
		return;
	}
	x = &xpins[i];
	dev = ports[x->port];

	switch (opcode) {
	case OP_DIR:
		if (n < 2u) {
			bad_size_n++;
			return;
		}
		switch (d[1]) {
		case XMODE_INPUT:
			note(gpio_pin_configure(dev, x->pin, GPIO_INPUT));
			break;
		case XMODE_PP:
			/* The level the host last wrote is kept by the port's
			 * output register, so it is what the pin drives. */
			note(gpio_pin_configure(dev, x->pin, GPIO_OUTPUT));
			break;
		case XMODE_OD:
			note(gpio_pin_configure(dev, x->pin,
			                        GPIO_OUTPUT | GPIO_OPEN_DRAIN));
			break;
		default:
			bad_op_n++;
			break;
		}
		return;

	case OP_IRQ_TYPE:
		if (n < 2u) {
			bad_size_n++;
			return;
		}
		edges[i] = d[1];
		if (armed[x->port] & BIT(x->pin)) {
			/* Already live: re-arm with the new edge. */
			pin_irq_enable(i, 1);
		}
		return;

	case OP_WRITE:
		if (n < 2u) {
			bad_size_n++;
			return;
		}
		note(gpio_pin_set_raw(dev, x->pin, d[1] ? 1 : 0));
		return;

	case OP_READ:
		v = gpio_pin_get_raw(dev, x->pin);
		if (v < 0) {
			/* No reply: a level this side could not read is not a
			 * zero, and the host's module reports the timeout. */
			note(v);
			return;
		}
		reply[0] = i;
		reply[1] = (uint8_t)(v ? 1u : 0u);
		(void)periph_reply(X8H7_PERIPH_GPIO, OP_READ, reply,
		                   sizeof(reply));
		return;

	case OP_IRQ_EN:
		if (n < 2u) {
			bad_size_n++;
			return;
		}
		pin_irq_enable(i, d[1] != 0u);
		return;

	case OP_IRQ_ACK:
		acks_n++;
		return;

	default:
		bad_op_n++;
		return;
	}
}

int p_gpio_report(char *out, size_t cap)
{
	int n = snprintk(out, cap,
	                 "gpio_ops %u\ngpio_bad_pin %u\ngpio_bad_size %u\n"
	                 "gpio_bad_op %u\ngpio_errors %u\ngpio_last_err %d\n"
	                 "gpio_irqs %u\ngpio_irq_refused %u\ngpio_acks %u\n",
	                 (unsigned)ops_n, (unsigned)bad_pin_n,
	                 (unsigned)bad_size_n, (unsigned)bad_op_n,
	                 (unsigned)errors_n, last_err, (unsigned)irqs_n,
	                 (unsigned)irq_refused_n, (unsigned)acks_n);

	return (n < 0 || (size_t)n >= cap) ? -1 : n;
}
