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
 *   capture   opcode = 0x60 | output, payload ignored. Reply with the same
 *             opcode and the same 8-byte layout, carrying the measured high
 *             time as the duty and the measured period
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
 * A PIN IS TAKEN ONLY BY AN OUTPUT THAT HAS BEEN GIVEN A PERIOD. Six of the
 * ten pins are also expander pins the host may be using as such. The host's
 * module enables an output the moment it is exported in sysfs, with whatever
 * period and duty it last sent for ANY output - it keeps one packet for all
 * ten. So "enabled, period 0" arrives for an output nobody configured, and
 * an export can arrive carrying another output's settings. An output that
 * has never had a period leaves its pin alone; once it has run, off means
 * held at the inactive level, because an undriven pin reads as whatever the
 * load pulls it to, which is not "off" for a gate driver with no pull
 * resistor.
 *
 * THE FREQUENCY HOLDS ACROSS A CORE CLOCK CHANGE. The timers count a clock
 * derived from the core clock, so the dividers an output was given are only
 * right for the clock they were worked out at. `p_pwm_clock_changed()` runs
 * after every change and re-times each running timer from the period and
 * duty the host asked for. The new dividers are written to the timer's
 * preload registers, so they take effect at the end of the period in
 * progress: no period is cut short, and the one period that straddles the
 * change runs at the old dividers and the new clock. Between the clock
 * moving and this call - the change itself, while the core is parked - the
 * outputs run at whatever clock the timers have. Counted as `pwm_retimed`.
 *
 * CAPTURE MEASURES A SIGNAL APPLIED TO THE OUTPUT'S PIN. The timer channel
 * behind the pin is switched to input capture on both edges and the pin to
 * the timer's input, so while it measures, that output does not drive. The
 * measurement waits for a falling edge, then takes three - rising, falling,
 * rising - timestamped at the full timer clock with overflows counted, so a
 * period of any length up to the deadline resolves to one timer tick (4.2 ns
 * at 240 MHz). Waiting costs up to one period, so with the deadline below a
 * signal is measured whole up to a period of about 300 ms. The timer and
 * the pin are restored afterwards, exactly as they were.
 *
 * Refused, with no reply, so the host's module reports a timeout and not a
 * reading nobody took:
 *   - another output on the same timer is running: the capture would stop
 *     it and change its period (`pwm_capture_shared`);
 *   - a capture is already in progress (`pwm_capture_busy`);
 *   - three edges did not arrive within CAPTURE_DEADLINE_MS: no signal, or
 *     one too slow (`pwm_capture_no_signal`);
 *   - the core clock moved during the measurement, so its ticks no longer
 *     convert to nanoseconds (`pwm_capture_clock_moved`).
 * An edge that cannot be classified - the next one arrived before the
 * interrupt read the pin - restarts the sequence (`pwm_capture_restarts`),
 * so a signal whose high or low time is shorter than the interrupt's
 * latency never completes and times out rather than reporting a guess.
 */

#include <zephyr/kernel.h>
#include <zephyr/irq.h>
#include <zephyr/spinlock.h>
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
#define PWM_TIMERS      4u

/*
 * The host's sysfs capture waits one second (the kernel's `capture` attribute
 * passes jiffies_to_msecs(HZ)). The reply has to cross the link inside that,
 * so the measurement gives up first.
 */
#define CAPTURE_DEADLINE_MS 900u

/* Below the link's own interrupt, beside the clock alarm. */
#define CAPTURE_IRQ_PRIO 3u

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

static TIM_TypeDef *const timers[PWM_TIMERS] = { TIM1, TIM2, TIM3, TIM4 };

struct pwm_state {
	uint32_t duty_ns;
	uint32_t period_ns;
	uint8_t enabled;
	uint8_t inverted;
	uint8_t taken;       /* the pin has been given to the timer */
};

static struct pwm_state state[PWM_OUTPUTS];

/* The timer clock each timer's dividers were worked out for; 0 when idle. */
static uint32_t programmed_hz[PWM_TIMERS];

/* Register and pin state put back after a capture. */
struct saved {
	uint32_t cr1, cr2, smcr, dier, psc, arr, ccmr1, ccmr2, ccer, bdtr;
	uint32_t ccr[4];
	uint32_t moder, afr, otyper, ospeedr, pupdr;
};

enum cap_phase { CAP_IDLE = 0, CAP_RUN, CAP_DONE };

struct capture {
	enum cap_phase phase;
	uint8_t out;              /* output index */
	TIM_TypeDef *tim;
	uint32_t hz;              /* timer clock at the start */
	uint64_t top;             /* ARR + 1: ticks per overflow */
	uint64_t ovf;             /* overflows counted so far */
	uint8_t seen_fall;        /* a falling edge has gone by: the next
	                           * rising edge is a whole one */
	uint8_t edges;            /* 0..3 edges taken in sequence */
	uint64_t ts[3];           /* rising, falling, rising */
	uint8_t dirty;            /* a setting arrived for this timer */
	struct saved sv;
};

static struct capture cap;
static struct k_spinlock pwm_lock;

static void cap_done_fn(struct k_work *w);
static void cap_timeout_fn(struct k_work *w);
static K_WORK_DEFINE(cap_done_work, cap_done_fn);
static K_WORK_DELAYABLE_DEFINE(cap_timeout_work, cap_timeout_fn);

static uint32_t set_n;
static uint32_t bad_size_n;
static uint32_t bad_output_n;
static uint32_t period_shared_n;
static uint32_t period_clamped_n;
static uint32_t last_timer_hz;
static uint32_t retimed_n;
static uint32_t untaken_n;
static uint32_t capture_n;
static uint32_t capture_replied_n;
static uint32_t capture_shared_n;
static uint32_t capture_busy_n;
static uint32_t capture_no_signal_n;
static uint32_t capture_clock_moved_n;
static uint32_t capture_restarts_n;
static uint32_t capture_reply_full_n;
static uint32_t last_cap_period_ns;
static uint32_t last_cap_high_ns;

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

static uint32_t timer_index(const TIM_TypeDef *t)
{
	uint32_t k;

	for (k = 0u; k < PWM_TIMERS; k++) {
		if (timers[k] == t) {
			return k;
		}
	}
	return 0u;
}

/* The bus and width of a timer, from the first output on it. */
static const struct pwm_out *any_out_on(const TIM_TypeDef *t)
{
	uint8_t i;

	for (i = 0u; i < PWM_OUTPUTS; i++) {
		if (outs[i].tim == t) {
			return &outs[i];
		}
	}
	return &outs[0];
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

static volatile uint32_t *ccmr_of(TIM_TypeDef *t, uint8_t ch)
{
	return (ch <= 2u) ? &t->CCMR1 : &t->CCMR2;
}

static uint32_t ccmr_shift(uint8_t ch)
{
	return (ch == 1u || ch == 3u) ? 0u : 8u;
}

/* Output compare mode for one channel: 0b0110 is PWM mode 1, 0b0100 is
 * forced inactive. Preload is set so a new duty lands on a period edge. */
static void set_oc_mode(TIM_TypeDef *t, uint8_t ch, uint32_t mode)
{
	volatile uint32_t *ccmr = ccmr_of(t, ch);
	uint32_t shift = ccmr_shift(ch);
	uint32_t clear = (TIM_CCMR1_OC1M_Msk | TIM_CCMR1_OC1PE_Msk |
	                  TIM_CCMR1_CC1S_Msk | TIM_CCMR1_IC1F_Msk) << shift;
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

/*
 * Work out and write one timer's dividers and every running output's compare
 * value on it, for the period given and the timer clock in force now.
 * `restart` loads them at once and starts a fresh period, which is what a
 * new setting wants; without it they wait in the preload registers for the
 * end of the period in progress, which is what a clock change wants.
 * Caller holds pwm_lock.
 */
static void program_timer(TIM_TypeDef *t, uint8_t apb2, uint8_t wide,
                          uint32_t period_ns, int restart)
{
	uint32_t hz = timer_hz(apb2);
	uint64_t counts = ((uint64_t)period_ns * hz) / 1000000000ull;
	uint32_t arr;
	uint32_t psc1 = divide(counts, wide, &arr);
	uint8_t i;

	last_timer_hz = hz;
	programmed_hz[timer_index(t)] = hz;

	if (restart) {
		t->CR1 &= ~TIM_CR1_CEN;
	}
	t->CR1 |= TIM_CR1_ARPE;
	t->PSC = psc1 - 1u;
	t->ARR = arr;
	for (i = 0u; i < PWM_OUTPUTS; i++) {
		uint64_t ccr;

		if (outs[i].tim != t || !state[i].enabled) {
			continue;
		}
		ccr = ((uint64_t)state[i].duty_ns * hz) / 1000000000ull / psc1;
		if (ccr > (uint64_t)arr + 1u) {
			ccr = (uint64_t)arr + 1u;   /* 100%: the compare never trips */
		}
		*ccr_of(t, outs[i].ch) = (uint32_t)ccr;
	}
	if (!restart) {
		return;
	}
	/* Load the shadow registers now, so the first period is the new one. */
	t->EGR = TIM_EGR_UG;
	if (IS_TIM_BREAK_INSTANCE(t)) {
		/* The advanced timer gates every output on main output enable. */
		t->BDTR |= TIM_BDTR_MOE;
	}
	t->CR1 |= TIM_CR1_CEN;
}

/* Caller holds pwm_lock, and no capture owns this output's timer. */
static void apply_output(uint8_t i)
{
	const struct pwm_out *o = &outs[i];
	struct pwm_state *s = &state[i];
	uint32_t ccer_e = TIM_CCER_CC1E << (4u * (o->ch - 1u));
	uint32_t ccer_p = TIM_CCER_CC1P << (4u * (o->ch - 1u));
	uint8_t j;

	if (!s->taken && (!s->enabled || s->period_ns == 0u)) {
		/* Never given a period: the pin is not ours to hold. */
		untaken_n++;
		return;
	}

	/* A period that differs from a running sibling's moves that sibling. */
	for (j = 0u; j < PWM_OUTPUTS; j++) {
		if (j != i && outs[j].tim == o->tim && state[j].enabled &&
		    state[j].period_ns != s->period_ns) {
			state[j].period_ns = s->period_ns;
			period_shared_n++;
		}
	}

	s->taken = 1u;

	if (s->inverted) {
		o->tim->CCER |= ccer_p;
	} else {
		o->tim->CCER &= ~ccer_p;
	}

	if (!s->enabled || s->period_ns == 0u) {
		/* Off means held at the inactive level, not let go. */
		set_oc_mode(o->tim, o->ch, 0x4u);
		o->tim->CCER |= ccer_e;
		route_pin(o);
		if (IS_TIM_BREAK_INSTANCE(o->tim)) {
			o->tim->BDTR |= TIM_BDTR_MOE;
		}
		return;
	}

	set_oc_mode(o->tim, o->ch, 0x6u);
	program_timer(o->tim, o->apb2, o->wide, s->period_ns, 1);
	o->tim->CCER |= ccer_e;
	route_pin(o);
}

/* The period the running outputs on a timer share, or 0 when none run. */
static uint32_t running_period(const TIM_TypeDef *t)
{
	uint8_t i;

	for (i = 0u; i < PWM_OUTPUTS; i++) {
		if (outs[i].tim == t && state[i].taken && state[i].enabled &&
		    state[i].period_ns != 0u) {
			return state[i].period_ns;
		}
	}
	return 0u;
}

void p_pwm_clock_changed(void)
{
	k_spinlock_key_t key = k_spin_lock(&pwm_lock);
	uint32_t k;

	for (k = 0u; k < PWM_TIMERS; k++) {
		TIM_TypeDef *t = timers[k];
		const struct pwm_out *o = any_out_on(t);
		uint32_t period = running_period(t);

		if (period == 0u || (cap.phase != CAP_IDLE && cap.tim == t)) {
			/* Idle, or the capture puts it back and re-times it. */
			continue;
		}
		if (timer_hz(o->apb2) == programmed_hz[k]) {
			continue;
		}
		program_timer(t, o->apb2, o->wide, period, 0);
		retimed_n++;
	}
	k_spin_unlock(&pwm_lock, key);
}

/* ------------------------------------------------------------- capture */

static uint32_t pin_pos(const struct pwm_out *o)
{
	return (uint32_t)__builtin_ctz(o->pin);
}

static void save_state(const struct pwm_out *o, struct saved *sv)
{
	TIM_TypeDef *t = o->tim;
	uint32_t p = pin_pos(o);
	volatile uint32_t *afr = &o->port->AFR[p >> 3];

	sv->cr1 = t->CR1;
	sv->cr2 = t->CR2;
	sv->smcr = t->SMCR;
	sv->dier = t->DIER;
	sv->psc = t->PSC;
	sv->arr = t->ARR;
	sv->ccmr1 = t->CCMR1;
	sv->ccmr2 = t->CCMR2;
	sv->ccer = t->CCER;
	sv->bdtr = IS_TIM_BREAK_INSTANCE(t) ? t->BDTR : 0u;
	sv->ccr[0] = t->CCR1;
	sv->ccr[1] = t->CCR2;
	sv->ccr[2] = t->CCR3;
	sv->ccr[3] = t->CCR4;
	sv->moder = (o->port->MODER >> (2u * p)) & 0x3u;
	sv->afr = (*afr >> (4u * (p & 7u))) & 0xFu;
	sv->otyper = (o->port->OTYPER >> p) & 0x1u;
	sv->ospeedr = (o->port->OSPEEDR >> (2u * p)) & 0x3u;
	sv->pupdr = (o->port->PUPDR >> (2u * p)) & 0x3u;
}

static void restore_state(const struct pwm_out *o, const struct saved *sv)
{
	TIM_TypeDef *t = o->tim;
	uint32_t p = pin_pos(o);
	volatile uint32_t *afr = &o->port->AFR[p >> 3];

	t->CR1 &= ~TIM_CR1_CEN;
	t->DIER = 0u;
	t->CCER = 0u;
	t->SMCR = sv->smcr;
	t->CR2 = sv->cr2;
	t->CCMR1 = sv->ccmr1;
	t->CCMR2 = sv->ccmr2;
	t->PSC = sv->psc;
	t->ARR = sv->arr;
	t->CCR1 = sv->ccr[0];
	t->CCR2 = sv->ccr[1];
	t->CCR3 = sv->ccr[2];
	t->CCR4 = sv->ccr[3];
	t->CNT = 0u;
	/* Load the preloaded values with the update request kept quiet. */
	t->CR1 = (sv->cr1 & ~TIM_CR1_CEN) | TIM_CR1_URS;
	t->EGR = TIM_EGR_UG;
	t->SR = 0u;
	t->CCER = sv->ccer;
	if (IS_TIM_BREAK_INSTANCE(t)) {
		t->BDTR = sv->bdtr;
	}
	t->DIER = sv->dier;
	t->CR1 = sv->cr1;

	*afr = (*afr & ~(0xFu << (4u * (p & 7u)))) | (sv->afr << (4u * (p & 7u)));
	o->port->OTYPER = (o->port->OTYPER & ~(1u << p)) | (sv->otyper << p);
	o->port->OSPEEDR = (o->port->OSPEEDR & ~(3u << (2u * p))) |
	                   (sv->ospeedr << (2u * p));
	o->port->PUPDR = (o->port->PUPDR & ~(3u << (2u * p))) |
	                 (sv->pupdr << (2u * p));
	o->port->MODER = (o->port->MODER & ~(3u << (2u * p))) |
	                 (sv->moder << (2u * p));
}

static uint32_t cc_flag(uint8_t ch)
{
	return TIM_SR_CC1IF << (ch - 1u);
}

static uint32_t cc_over(uint8_t ch)
{
	return TIM_SR_CC1OF << (ch - 1u);
}

/* Start a capture on output i. Caller holds pwm_lock. Returns 0 or -1. */
static int capture_start(uint8_t i)
{
	const struct pwm_out *o = &outs[i];
	TIM_TypeDef *t = o->tim;
	uint32_t shift = ccmr_shift(o->ch);
	uint32_t ccer_bits = (TIM_CCER_CC1E | TIM_CCER_CC1P | TIM_CCER_CC1NP)
	                     << (4u * (o->ch - 1u));
	volatile uint32_t *ccmr = ccmr_of(t, o->ch);
	uint8_t j;

	if (cap.phase != CAP_IDLE) {
		capture_busy_n++;
		return -1;
	}
	for (j = 0u; j < PWM_OUTPUTS; j++) {
		if (j != i && outs[j].tim == t && state[j].enabled &&
		    state[j].taken && state[j].period_ns != 0u) {
			capture_shared_n++;
			return -1;
		}
	}

	memset(&cap, 0, sizeof(cap));
	save_state(o, &cap.sv);
	cap.out = i;
	cap.tim = t;
	cap.hz = timer_hz(o->apb2);
	cap.top = o->wide ? 0x100000000ull : 0x10000ull;

	t->CR1 &= ~TIM_CR1_CEN;
	t->DIER = 0u;
	t->CCER &= ~ccer_bits;
	/* Input capture on this channel's own pin, both edges, no filter or
	 * prescaler: CCxS = 01. */
	*ccmr = (*ccmr & ~((TIM_CCMR1_CC1S_Msk | TIM_CCMR1_IC1F_Msk |
	                    TIM_CCMR1_IC1PSC_Msk | TIM_CCMR1_OC1M_Msk |
	                    TIM_CCMR1_OC1PE_Msk) << shift)) |
	        (TIM_CCMR1_CC1S_0 << shift);
	t->PSC = 0u;
	t->ARR = (uint32_t)(cap.top - 1u);
	t->CNT = 0u;
	t->CR1 = (t->CR1 & ~TIM_CR1_ARPE) | TIM_CR1_URS;
	t->EGR = TIM_EGR_UG;
	/*
	 * THE PIN IS CONNECTED BEFORE THE CHANNEL IS ENABLED. Connecting it
	 * moves the timer's input from the level an unrouted pin gives it to the
	 * pin's real level, and with the channel already listening that step is
	 * captured as an edge. Measured 2026-12-08: with the pin high at that
	 * moment, the capture began mid-pulse and the period came back short by
	 * the time already spent high, the low time exact every time.
	 */
	route_pin(o);
	t->SR = 0u;
	t->CCER |= ccer_bits;   /* enabled, both polarities: both edges */
	cap.phase = CAP_RUN;
	t->DIER = TIM_DIER_UIE | (TIM_DIER_CC1IE << (o->ch - 1u));
	t->CR1 |= TIM_CR1_CEN;

	(void)k_work_schedule(&cap_timeout_work, K_MSEC(CAPTURE_DEADLINE_MS));
	return 0;
}

/*
 * Stop a capture and put the timer and pin back. A setting that arrived for
 * this timer meanwhile, or a clock change, is applied afterwards. Caller
 * holds pwm_lock.
 */
static void capture_finish(void)
{
	const struct pwm_out *o = &outs[cap.out];
	TIM_TypeDef *t = cap.tim;
	uint32_t k = timer_index(t);
	uint8_t i;

	t->DIER = 0u;
	restore_state(o, &cap.sv);
	cap.phase = CAP_IDLE;

	if (cap.dirty) {
		for (i = 0u; i < PWM_OUTPUTS; i++) {
			if (outs[i].tim == t &&
			    (state[i].taken ||
			     (state[i].enabled && state[i].period_ns != 0u))) {
				apply_output(i);
			}
		}
	} else if (running_period(t) != 0u &&
	           timer_hz(o->apb2) != programmed_hz[k]) {
		program_timer(t, o->apb2, o->wide, running_period(t), 0);
		retimed_n++;
	}
}

/* Timer interrupt, all four timers and both of TIM1's vectors. */
static void tim_isr(const void *arg)
{
	TIM_TypeDef *t = (TIM_TypeDef *)arg;
	k_spinlock_key_t key = k_spin_lock(&pwm_lock);
	uint32_t sr = t->SR;
	const struct pwm_out *o;

	if (cap.phase != CAP_RUN || cap.tim != t) {
		t->SR = 0u;
		t->DIER = 0u;
		k_spin_unlock(&pwm_lock, key);
		return;
	}
	o = &outs[cap.out];

	if (sr & cc_flag(o->ch)) {
		uint32_t ccr = *ccr_of(t, o->ch);          /* clears the flag */
		uint32_t high = (o->port->IDR & o->pin) ? 1u : 0u;
		uint32_t after = t->SR;
		uint64_t ovf = cap.ovf;
		uint64_t ts;

		/* An overflow pending with a small capture happened first. */
		if ((sr & TIM_SR_UIF) && (uint64_t)ccr < cap.top / 2u) {
			ovf++;
		}
		ts = ovf * cap.top + ccr;

		if ((after & (cc_flag(o->ch) | cc_over(o->ch))) != 0u) {
			/* Another edge came before the pin was read: the level
			 * read may not be this edge's. Start again. */
			t->SR = ~cc_over(o->ch);
			cap.edges = 0u;
			cap.seen_fall = 0u;
			capture_restarts_n++;
		} else if (!cap.seen_fall) {
			/*
			 * NOTHING COUNTS UNTIL A FALLING EDGE HAS GONE BY. The first
			 * rising edge timed must be one the signal made, not one the
			 * capture's own start made; after a falling edge, the next
			 * rising edge can only be the signal's.
			 */
			cap.seen_fall = high ? 0u : 1u;
		} else {
			uint8_t want_high = (cap.edges == 1u) ? 0u : 1u;

			if (high != want_high) {
				/* Out of sequence: an edge was missed. Begin again,
				 * from this edge if it is a falling one. */
				capture_restarts_n++;
				cap.edges = 0u;
				cap.seen_fall = high ? 0u : 1u;
			} else {
				cap.ts[cap.edges] = ts;
				cap.edges++;
			}
		}
		if (cap.edges == 3u) {
			t->DIER = 0u;
			cap.phase = CAP_DONE;
			k_work_submit(&cap_done_work);
		}
	}
	if (sr & TIM_SR_UIF) {
		t->SR = ~TIM_SR_UIF;
		cap.ovf++;
	}
	k_spin_unlock(&pwm_lock, key);
}

static void put_le32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

static uint32_t ticks_to_ns(uint64_t ticks, uint32_t hz)
{
	uint64_t ns = (ticks * 1000000000ull + hz / 2u) / hz;

	return (ns > 0xFFFFFFFFull) ? 0xFFFFFFFFu : (uint32_t)ns;
}

static void cap_done_fn(struct k_work *w)
{
	k_spinlock_key_t key = k_spin_lock(&pwm_lock);
	uint8_t pkt[PWM_PKT_BYTES];
	uint8_t out;
	uint32_t period_ns, high_ns;
	int moved;

	ARG_UNUSED(w);
	if (cap.phase != CAP_DONE) {
		k_spin_unlock(&pwm_lock, key);
		return;
	}
	out = cap.out;
	moved = (timer_hz(outs[out].apb2) != cap.hz);
	period_ns = ticks_to_ns(cap.ts[2] - cap.ts[0], cap.hz);
	high_ns = ticks_to_ns(cap.ts[1] - cap.ts[0], cap.hz);
	/* Canceled under the lock: once it is released a new capture may arm
	 * its own deadline, and a cancel after that would take it away. */
	(void)k_work_cancel_delayable(&cap_timeout_work);
	capture_finish();
	if (moved) {
		capture_clock_moved_n++;
	} else {
		last_cap_period_ns = period_ns;
		last_cap_high_ns = high_ns;
	}
	k_spin_unlock(&pwm_lock, key);

	if (moved) {
		return;
	}
	/* Duty is 30 bits in the host's packet; enable and polarity left 0. */
	if (high_ns > 0x3FFFFFFFu) {
		high_ns = 0x3FFFFFFFu;
	}
	put_le32(&pkt[0], high_ns << 2);
	put_le32(&pkt[4], period_ns);
	if (periph_reply(X8H7_PERIPH_PWM, (uint8_t)(PWM_CAPTURE_OP | out), pkt,
	                 PWM_PKT_BYTES) == 0) {
		capture_replied_n++;
	} else {
		capture_reply_full_n++;
	}
}

static void cap_timeout_fn(struct k_work *w)
{
	k_spinlock_key_t key = k_spin_lock(&pwm_lock);

	ARG_UNUSED(w);
	if (cap.phase == CAP_RUN) {
		capture_finish();
		capture_no_signal_n++;
	}
	k_spin_unlock(&pwm_lock, key);
}

/* ---------------------------------------------------------------- entry */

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
	memset(&cap, 0, sizeof(cap));

	IRQ_CONNECT(TIM1_UP_IRQn, CAPTURE_IRQ_PRIO, tim_isr, TIM1, 0);
	IRQ_CONNECT(TIM1_CC_IRQn, CAPTURE_IRQ_PRIO, tim_isr, TIM1, 0);
	IRQ_CONNECT(TIM2_IRQn, CAPTURE_IRQ_PRIO, tim_isr, TIM2, 0);
	IRQ_CONNECT(TIM3_IRQn, CAPTURE_IRQ_PRIO, tim_isr, TIM3, 0);
	IRQ_CONNECT(TIM4_IRQn, CAPTURE_IRQ_PRIO, tim_isr, TIM4, 0);
	irq_enable(TIM1_UP_IRQn);
	irq_enable(TIM1_CC_IRQn);
	irq_enable(TIM2_IRQn);
	irq_enable(TIM3_IRQn);
	irq_enable(TIM4_IRQn);
	/*
	 * The pins are NOT taken here. Until the host gives an output a period,
	 * its pin stays whatever it was - which matters because six of the ten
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
	k_spinlock_key_t key;
	uint32_t w0;
	uint8_t i;

	if ((opcode & 0xF0u) == PWM_CAPTURE_OP) {
		i = opcode & 0x0Fu;
		if (i >= PWM_OUTPUTS) {
			bad_output_n++;
			return;
		}
		capture_n++;
		key = k_spin_lock(&pwm_lock);
		(void)capture_start(i);
		k_spin_unlock(&pwm_lock, key);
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

	key = k_spin_lock(&pwm_lock);
	w0 = le32(&d[0]);
	state[i].enabled = (uint8_t)(w0 & 0x1u);
	state[i].inverted = (uint8_t)((w0 >> 1) & 0x1u);
	state[i].duty_ns = w0 >> 2;
	state[i].period_ns = le32(&d[4]);
	if (state[i].duty_ns > state[i].period_ns) {
		state[i].duty_ns = state[i].period_ns;
	}
	set_n++;
	if (cap.phase != CAP_IDLE && cap.tim == outs[i].tim) {
		/* Applied when the capture hands the timer back. */
		cap.dirty = 1u;
	} else {
		apply_output(i);
	}
	k_spin_unlock(&pwm_lock, key);
}

int p_pwm_report(char *out, size_t cap_bytes)
{
	int n = snprintk(out, cap_bytes,
	                 "pwm_sets %u\npwm_bad_size %u\npwm_bad_output %u\n"
	                 "pwm_untaken %u\npwm_period_shared %u\n"
	                 "pwm_period_clamped %u\npwm_timer_hz %u\n"
	                 "pwm_retimed %u\npwm_captures %u\n"
	                 "pwm_capture_replied %u\npwm_capture_shared %u\n"
	                 "pwm_capture_busy %u\npwm_capture_no_signal %u\n"
	                 "pwm_capture_clock_moved %u\n"
	                 "pwm_capture_restarts %u\npwm_capture_reply_full %u\n"
	                 "pwm_capture_period_ns %u\npwm_capture_high_ns %u\n",
	                 (unsigned)set_n, (unsigned)bad_size_n,
	                 (unsigned)bad_output_n, (unsigned)untaken_n,
	                 (unsigned)period_shared_n, (unsigned)period_clamped_n,
	                 (unsigned)last_timer_hz, (unsigned)retimed_n,
	                 (unsigned)capture_n, (unsigned)capture_replied_n,
	                 (unsigned)capture_shared_n, (unsigned)capture_busy_n,
	                 (unsigned)capture_no_signal_n,
	                 (unsigned)capture_clock_moved_n,
	                 (unsigned)capture_restarts_n,
	                 (unsigned)capture_reply_full_n,
	                 (unsigned)last_cap_period_ns,
	                 (unsigned)last_cap_high_ns);

	return (n < 0 || (size_t)n >= cap_bytes) ? -1 : n;
}
