/*
 * p_pwm - the ten pulse-width modulation (PWM) outputs, identifier 0x02.
 *
 * SPDX-License-Identifier: MIT
 *
 * THE WIRE, from the host's module (interface fact; docs/PROVENANCE.md):
 *
 *   request   opcode = output number (0..9), payload 8 bytes:
 *               word 0, little-endian: bit 0 enable, bit 1 polarity,
 *                                      bits 31..2 duty in nanoseconds
 *               word 1, little-endian: period in nanoseconds
 *   capture   opcode = 0x60 | output - NOT ANSWERED here, see below
 *
 * No reply to a setting; the module does not wait for one.
 *
 * WHY THE TIMERS ARE DRIVEN DIRECTLY rather than through Zephyr's PWM
 * driver. That driver fixes each timer's prescaler in the device tree, so a
 * 16-bit timer at this part's 240 MHz timer clock tops out at a period of
 * 65536 / 240 MHz = 273 us. The host asks in nanoseconds for anything from
 * about one microsecond to a 20 ms servo frame, so the prescaler has to be
 * chosen per request, which the driver does not do. Register meanings are
 * ST's (reference manual, general-purpose and advanced timers).
 *
 * OUTPUTS SHARE TIMERS, AND THEREFORE PERIODS. Four outputs are on one
 * timer and four on another, and a timer has one period. Setting a period on
 * one output re-times its siblings: each keeps the duty it was given in
 * nanoseconds, against the new period. The count `pwm_period_shared` says how
 * often a request moved a sibling's period. The stock arrangement has the
 * same hardware and therefore the same limit.
 *
 * THE TIMER CLOCK IS READ AT EACH REQUEST, because the core clock on this
 * board moves at runtime (the `clk` verb). An output already running keeps
 * the dividers it was given, so after a clock change its frequency is wrong
 * until the host sets it again. A core clock trial is a bench instrument
 * here, so the output is left wrong for its length rather than re-timed
 * behind the host's back.
 *
 * CAPTURE is not served. The host asks for a measured period and duty on an
 * output pin, which needs that timer's input path reconfigured. A reply of
 * zeros would reach the host as a measured signal with no period, a reading
 * nobody took; with no reply the module reports a timeout, which says that
 * nothing was measured. Counted, so a user of it is visible.
 */

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <soc.h>
#include <stm32_ll_bus.h>
#include <stm32_ll_gpio.h>
#include <string.h>

#include "periph.h"
#include "x8h7.h"

#define PWM_OUTPUTS     10u
#define PWM_CAPTURE_OP  0x60u
#define PWM_PKT_BYTES   8u

struct pwm_out {
	TIM_TypeDef *tim;
	uint8_t ch;          /* timer channel, 1..4 */
	GPIO_TypeDef *port;
	uint32_t pin;        /* LL pin mask */
	uint32_t af;         /* alternate function number */
	uint8_t apb2;        /* 1 for a timer on the second peripheral bus */
	uint8_t wide;        /* 1 for a 32-bit counter */
};

/*
 * The output order is the board's, PWM0 to PWM9. Pin to timer channel and
 * alternate function are ST's datasheet table for this part; which pin is
 * PWMn is the board's pinout.
 */
static const struct pwm_out outs[PWM_OUTPUTS] = {
	{ TIM3, 2u, GPIOC, LL_GPIO_PIN_7,  LL_GPIO_AF_2, 0u, 0u },  /* PWM0 PC7  */
	{ TIM1, 2u, GPIOA, LL_GPIO_PIN_9,  LL_GPIO_AF_1, 1u, 0u },  /* PWM1 PA9  */
	{ TIM1, 3u, GPIOA, LL_GPIO_PIN_10, LL_GPIO_AF_1, 1u, 0u },  /* PWM2 PA10 */
	{ TIM2, 3u, GPIOB, LL_GPIO_PIN_10, LL_GPIO_AF_1, 0u, 1u },  /* PWM3 PB10 */
	{ TIM1, 4u, GPIOA, LL_GPIO_PIN_11, LL_GPIO_AF_1, 1u, 0u },  /* PWM4 PA11 */
	{ TIM4, 4u, GPIOD, LL_GPIO_PIN_15, LL_GPIO_AF_2, 0u, 0u },  /* PWM5 PD15 */
	{ TIM1, 1u, GPIOA, LL_GPIO_PIN_8,  LL_GPIO_AF_1, 1u, 0u },  /* PWM6 PA8  */
	{ TIM3, 1u, GPIOC, LL_GPIO_PIN_6,  LL_GPIO_AF_2, 0u, 0u },  /* PWM7 PC6  */
	{ TIM3, 4u, GPIOC, LL_GPIO_PIN_9,  LL_GPIO_AF_2, 0u, 0u },  /* PWM8 PC9  */
	{ TIM3, 3u, GPIOC, LL_GPIO_PIN_8,  LL_GPIO_AF_2, 0u, 0u },  /* PWM9 PC8  */
};

struct pwm_state {
	uint32_t duty_ns;
	uint32_t period_ns;
	uint8_t enabled;
	uint8_t inverted;
};

static struct pwm_state state[PWM_OUTPUTS];

static uint32_t set_n;
static uint32_t bad_size_n;
static uint32_t bad_output_n;
static uint32_t capture_n;
static uint32_t period_shared_n;
static uint32_t period_clamped_n;
static uint32_t last_timer_hz;

/* ------------------------------------------------------------ the clock */

/* AHB and core prescaler fields: 0xxx divides by 1, then 2..512. */
static uint32_t ahb_div(uint32_t field)
{
	static const uint16_t div[8] = { 2, 4, 8, 16, 64, 128, 256, 512 };

	return (field & 0x8u) ? div[field & 0x7u] : 1u;
}

/* Peripheral bus prescaler fields: 0xx divides by 1, then 2..16. */
static uint32_t apb_div(uint32_t field)
{
	return (field & 0x4u) ? (2u << (field & 0x3u)) : 1u;
}

/*
 * The clock a timer on the given bus counts, from the registers in force.
 * SystemCoreClock is the core clock and is kept current by the runtime clock
 * change; the bus dividers are read here rather than assumed.
 */
static uint32_t timer_hz(uint8_t apb2)
{
	uint32_t hpre = (RCC->D1CFGR & RCC_D1CFGR_HPRE_Msk) >> RCC_D1CFGR_HPRE_Pos;
	uint32_t hclk = SystemCoreClock / ahb_div(hpre);
	uint32_t field = apb2 ?
		(RCC->D2CFGR & RCC_D2CFGR_D2PPRE2_Msk) >> RCC_D2CFGR_D2PPRE2_Pos :
		(RCC->D2CFGR & RCC_D2CFGR_D2PPRE1_Msk) >> RCC_D2CFGR_D2PPRE1_Pos;
	uint32_t div = apb_div(field);
	uint32_t pclk = hclk / div;

	if ((RCC->CFGR & RCC_CFGR_TIMPRE) == 0u) {
		return (div == 1u) ? hclk : 2u * pclk;
	}
	return (div <= 4u) ? hclk : 4u * pclk;
}

/* --------------------------------------------------------- the registers */

static volatile uint32_t *ccr_of(TIM_TypeDef *t, uint8_t ch)
{
	switch (ch) {
	case 1u: return &t->CCR1;
	case 2u: return &t->CCR2;
	case 3u: return &t->CCR3;
	default: return &t->CCR4;
	}
}

/* Output compare mode for one channel: 0b0110 is PWM mode 1, 0b0100 is
 * forced inactive. Preload is set so a new duty lands on a period edge. */
static void set_oc_mode(TIM_TypeDef *t, uint8_t ch, uint32_t mode)
{
	volatile uint32_t *ccmr = (ch <= 2u) ? &t->CCMR1 : &t->CCMR2;
	uint32_t shift = (ch == 1u || ch == 3u) ? 0u : 8u;
	uint32_t clear = (TIM_CCMR1_OC1M_Msk | TIM_CCMR1_OC1PE_Msk |
	                  TIM_CCMR1_CC1S_Msk) << shift;
	uint32_t set = (((mode & 0x7u) << TIM_CCMR1_OC1M_Pos) |
	                ((mode & 0x8u) ? TIM_CCMR1_OC1M_3 : 0u) |
	                TIM_CCMR1_OC1PE) << shift;

	*ccmr = (*ccmr & ~clear) | set;
}

static void route_pin(const struct pwm_out *o)
{
	if (o->pin <= LL_GPIO_PIN_7) {
		LL_GPIO_SetAFPin_0_7(o->port, o->pin, o->af);
	} else {
		LL_GPIO_SetAFPin_8_15(o->port, o->pin, o->af);
	}
	LL_GPIO_SetPinOutputType(o->port, o->pin, LL_GPIO_OUTPUT_PUSHPULL);
	LL_GPIO_SetPinSpeed(o->port, o->pin, LL_GPIO_SPEED_FREQ_MEDIUM);
	LL_GPIO_SetPinPull(o->port, o->pin, LL_GPIO_PULL_NO);
	LL_GPIO_SetPinMode(o->port, o->pin, LL_GPIO_MODE_ALTERNATE);
}

/*
 * Choose a prescaler and auto-reload for a period, in timer counts. Returns
 * the counts per tick (prescaler + 1), with the reload through *arr.
 */
static uint32_t divide(uint64_t counts, uint8_t wide, uint32_t *arr)
{
	uint64_t top = wide ? 0x100000000ull : 0x10000ull;
	uint64_t psc1 = (counts + top - 1u) / top;

	if (psc1 == 0u) {
		psc1 = 1u;
	}
	if (psc1 > 0x10000u) {
		/* Longer than the timer can count even fully prescaled. */
		psc1 = 0x10000u;
		period_clamped_n++;
	}
	*arr = (uint32_t)((counts / psc1 > 0u) ? (counts / psc1) - 1u : 0u);
	if (!wide && *arr > 0xFFFFu) {
		*arr = 0xFFFFu;
	}
	return (uint32_t)psc1;
}

/* Re-time every enabled output on a timer from the period just set. */
static void apply_timer(TIM_TypeDef *t, uint8_t apb2, uint8_t wide,
                        uint32_t period_ns)
{
	uint32_t hz = timer_hz(apb2);
	uint64_t counts = ((uint64_t)period_ns * hz) / 1000000000ull;
	uint32_t arr;
	uint32_t psc1 = divide(counts, wide, &arr);
	uint8_t i;

	last_timer_hz = hz;

	t->CR1 &= ~TIM_CR1_CEN;
	t->PSC = psc1 - 1u;
	t->ARR = arr;
	for (i = 0u; i < PWM_OUTPUTS; i++) {
		uint64_t ccr;

		if (outs[i].tim != t) {
			continue;
		}
		ccr = ((uint64_t)state[i].duty_ns * hz) / 1000000000ull / psc1;
		if (ccr > (uint64_t)arr + 1u) {
			ccr = (uint64_t)arr + 1u;   /* 100%: the compare never trips */
		}
		*ccr_of(t, outs[i].ch) = (uint32_t)ccr;
	}
	t->CR1 |= TIM_CR1_ARPE;
	/* Load the shadow registers now, so the first period is the new one. */
	t->EGR = TIM_EGR_UG;
	if (IS_TIM_BREAK_INSTANCE(t)) {
		/* The advanced timer gates every output on main output enable. */
		t->BDTR |= TIM_BDTR_MOE;
	}
	t->CR1 |= TIM_CR1_CEN;
}

static void apply_output(uint8_t i)
{
	const struct pwm_out *o = &outs[i];
	struct pwm_state *s = &state[i];
	uint32_t ccer_e = TIM_CCER_CC1E << (4u * (o->ch - 1u));
	uint32_t ccer_p = TIM_CCER_CC1P << (4u * (o->ch - 1u));
	uint8_t j;

	/* A period that differs from a running sibling's moves that sibling. */
	for (j = 0u; j < PWM_OUTPUTS; j++) {
		if (j != i && outs[j].tim == o->tim && state[j].enabled &&
		    state[j].period_ns != s->period_ns) {
			state[j].period_ns = s->period_ns;
			period_shared_n++;
		}
	}

	if (s->inverted) {
		o->tim->CCER |= ccer_p;
	} else {
		o->tim->CCER &= ~ccer_p;
	}

	if (!s->enabled || s->period_ns == 0u) {
		/*
		 * Off means held at the inactive level, not let go. A channel
		 * with its output disabled stops driving the pin, and an
		 * undriven pin reads as whatever the load pulls it to - which
		 * is not "off" for a gate driver with no pull resistor.
		 */
		set_oc_mode(o->tim, o->ch, 0x4u);
		o->tim->CCER |= ccer_e;
		route_pin(o);
		if (IS_TIM_BREAK_INSTANCE(o->tim)) {
			o->tim->BDTR |= TIM_BDTR_MOE;
		}
		return;
	}

	set_oc_mode(o->tim, o->ch, 0x6u);
	apply_timer(o->tim, o->apb2, o->wide, s->period_ns);
	o->tim->CCER |= ccer_e;
	route_pin(o);
}

void p_pwm_init(void)
{
	LL_AHB4_GRP1_EnableClock(LL_AHB4_GRP1_PERIPH_GPIOA |
	                         LL_AHB4_GRP1_PERIPH_GPIOB |
	                         LL_AHB4_GRP1_PERIPH_GPIOC |
	                         LL_AHB4_GRP1_PERIPH_GPIOD);
	LL_APB2_GRP1_EnableClock(LL_APB2_GRP1_PERIPH_TIM1);
	LL_APB1_GRP1_EnableClock(LL_APB1_GRP1_PERIPH_TIM2 |
	                         LL_APB1_GRP1_PERIPH_TIM3 |
	                         LL_APB1_GRP1_PERIPH_TIM4);
	memset(state, 0, sizeof(state));
	/*
	 * The pins are NOT taken here. Until the host asks for an output, its
	 * pin stays whatever it was - which matters because six of the ten
	 * are also general-purpose pins the host may be using as such.
	 */
}

static uint32_t le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

void p_pwm_handle(uint8_t opcode, const uint8_t *d, uint16_t n)
{
	uint32_t w0;
	uint8_t i;

	if ((opcode & 0xF0u) == PWM_CAPTURE_OP) {
		capture_n++;
		return;
	}
	i = opcode;
	if (i >= PWM_OUTPUTS) {
		bad_output_n++;
		return;
	}
	if (n != PWM_PKT_BYTES) {
		bad_size_n++;
		return;
	}

	w0 = le32(&d[0]);
	state[i].enabled = (uint8_t)(w0 & 0x1u);
	state[i].inverted = (uint8_t)((w0 >> 1) & 0x1u);
	state[i].duty_ns = w0 >> 2;
	state[i].period_ns = le32(&d[4]);
	if (state[i].duty_ns > state[i].period_ns) {
		state[i].duty_ns = state[i].period_ns;
	}
	set_n++;
	apply_output(i);
}

int p_pwm_report(char *out, size_t cap)
{
	int n = snprintk(out, cap,
	                 "pwm_sets %u\npwm_bad_size %u\npwm_bad_output %u\n"
	                 "pwm_capture_unserved %u\npwm_period_shared %u\n"
	                 "pwm_period_clamped %u\npwm_timer_hz %u\n",
	                 (unsigned)set_n, (unsigned)bad_size_n,
	                 (unsigned)bad_output_n, (unsigned)capture_n,
	                 (unsigned)period_shared_n, (unsigned)period_clamped_n,
	                 (unsigned)last_timer_hz);

	return (n < 0 || (size_t)n >= cap) ? -1 : n;
}
