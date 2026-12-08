/*
 * p_adc - the eight analog inputs, as the host's industrial input/output
 * (IIO) converter on identifier 0x01 AND as the acquisition stream.
 *
 * SPDX-License-Identifier: MIT
 *
 * THE WIRE, from the host's module (interface fact; docs/PROVENANCE.md):
 *
 *   request   opcode = channel + 1 (1..8), no payload
 *   reply     same opcode, payload = the raw reading, uint16 little-endian
 *
 * The module reports the reading through IIO unchanged, so the width chosen
 * here is the width a reader sees: 16 bits, full scale 65535.
 *
 * WHICH PIN IS WHICH CHANNEL. The input order is the board's: channel 0 is
 * the pin the carrier labels A0, and so on. Each pin is wired to a specific
 * converter input on this part, so the table below is a fact about the
 * silicon (ST's datasheet, pin definitions) and the board (the pinout's
 * A0..A7), not a choice:
 *
 *   ch  pin   converter input
 *   0   PF11  ADC1 INP2
 *   1   PA6   ADC2 INP3      (also reachable from ADC1; ADC2 is used so the
 *   2   PF13  ADC2 INP2       two converters split the load four and one)
 *   3   PB1   ADC2 INP5
 *   4   PC4   ADC2 INP4
 *   5   PF7   ADC3 INP3
 *   6   PF9   ADC3 INP2
 *   7   PF5   ADC3 INP4
 *
 * ONE SET IS THREE CONVERSIONS, not eight. Each converter takes its own
 * channels in one sequence, and a sequence returns them in ASCENDING CHANNEL
 * NUMBER, not in the order the table lists them - so the `slot` column below
 * is where in its converter's result each input lands. Getting that wrong
 * swaps inputs silently: every value is a real reading, of the wrong pin.
 *
 * NOT SIMULTANEOUS. The three converters are started one after another, so
 * the inputs of one set are a few microseconds apart. The block format has a
 * reserved byte for exactly this kind of change and it is not used yet:
 * shared/acq.h assumes a simultaneous converter, and this one is not that.
 * At a 1 ms set interval the skew is under 1% of a set.
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/adc.h>
#include <zephyr/sys/printk.h>
#include <string.h>

#include "acq.h"
#include "adcdual.h"
#include "periph.h"
#include "x8h7.h"

#define ADC_RESOLUTION_BITS 16u
#define ADC_FULL_SCALE      0xFFFFu

/*
 * Sampling time in converter clock cycles, from the binding's list for this
 * part. 64.5 cycles, rounded up to 65 the way the binding writes it: long
 * enough for a source impedance of a few kilohms, short enough that a set of
 * eight still converts in a few tens of microseconds.
 */
#define ADC_SAMPLE_CYCLES 65

enum { CONV_1 = 0, CONV_2, CONV_3, CONV_COUNT };

static const struct device *const conv[CONV_COUNT] = {
	DEVICE_DT_GET(DT_NODELABEL(adc1)),
	DEVICE_DT_GET(DT_NODELABEL(adc2)),
	DEVICE_DT_GET(DT_NODELABEL(adc3)),
};

struct ain {
	uint8_t conv;      /* which converter */
	uint8_t input;     /* its input number */
	uint8_t slot;      /* position in that converter's ascending sequence */
};

static const struct ain ains[P_ADC_CHANNELS] = {
	{ CONV_1, 2u, 0u },   /* A0 PF11 */
	{ CONV_2, 3u, 1u },   /* A1 PA6  */
	{ CONV_2, 2u, 0u },   /* A2 PF13 */
	{ CONV_2, 5u, 3u },   /* A3 PB1  */
	{ CONV_2, 4u, 2u },   /* A4 PC4  */
	{ CONV_3, 3u, 1u },   /* A5 PF7  */
	{ CONV_3, 2u, 0u },   /* A6 PF9  */
	{ CONV_3, 4u, 2u },   /* A7 PF5  */
};

/* Each converter's inputs as a mask, and how many results its sequence
 * returns. Derived from the table at init rather than written twice. */
static uint32_t conv_mask[CONV_COUNT];
static uint8_t conv_n[CONV_COUNT];

static int ready;            /* 1 once every channel is set up */
static int setup_failed_rc;  /* the first setup error, for the report */

static uint32_t iio_reads;
static uint32_t iio_errors;
static uint32_t iio_bad_channel;
static uint32_t iio_configure;
static uint32_t acq_sets;
static uint32_t acq_missed;
static uint32_t acq_errors;
static uint32_t busy_refused;   /* ADC1/ADC2 reads refused during a stream */

void p_adc_init(void)
{
	struct adc_channel_cfg cfg;
	uint8_t i;
	int rc;

	memset(conv_mask, 0, sizeof(conv_mask));
	memset(conv_n, 0, sizeof(conv_n));

	for (i = 0u; i < P_ADC_CHANNELS; i++) {
		const struct ain *a = &ains[i];

		if (!device_is_ready(conv[a->conv])) {
			setup_failed_rc = -ENODEV;
			return;
		}
		memset(&cfg, 0, sizeof(cfg));
		cfg.gain = ADC_GAIN_1;
		cfg.reference = ADC_REF_INTERNAL;
		cfg.acquisition_time = ADC_ACQ_TIME(ADC_ACQ_TIME_TICKS,
		                                    ADC_SAMPLE_CYCLES);
		cfg.channel_id = a->input;
		cfg.differential = 0u;
		rc = adc_channel_setup(conv[a->conv], &cfg);
		if (rc != 0) {
			setup_failed_rc = rc;
			return;
		}
		conv_mask[a->conv] |= BIT(a->input);
		conv_n[a->conv]++;
	}
	ready = 1;
}

/*
 * One converter, one or more of its inputs, into `out` in ascending order.
 *
 * ADC1 AND ADC2 MAY BE TAKEN by the dual-converter stream (m7/src/adcdual.c),
 * which runs them outside Zephyr's driver. While it does, a conversion on
 * either is refused with -EBUSY rather than attempted, and the callers'
 * existing failure paths apply: no reply to the host's read, and a filled
 * acquisition set.
 */
static int convert(uint8_t c, uint32_t mask, uint16_t *out, size_t n)
{
	struct adc_sequence seq;
	bool shared = (c == CONV_1 || c == CONV_2);
	int rc;

	if (shared && !adcdual_adc12_begin()) {
		busy_refused++;
		return -EBUSY;
	}
	memset(&seq, 0, sizeof(seq));
	seq.channels = mask;
	seq.buffer = out;
	seq.buffer_size = n * sizeof(uint16_t);
	seq.resolution = ADC_RESOLUTION_BITS;
	rc = adc_read(conv[c], &seq);
	if (shared) {
		adcdual_adc12_end();
	}
	return rc;
}

void p_adc_handle(uint8_t opcode, const uint8_t *d, uint16_t n)
{
	uint8_t ch;
	uint16_t raw;
	uint8_t le[2];

	ARG_UNUSED(d);
	ARG_UNUSED(n);

	if (opcode == 0x10u) {
		/*
		 * CONFIGURE. The host's module defines it and never sends it;
		 * counted so that a module which starts to will be noticed
		 * rather than silently ignored.
		 */
		iio_configure++;
		return;
	}

	ch = (uint8_t)(opcode - 1u);
	if (opcode == 0u || ch >= P_ADC_CHANNELS) {
		iio_bad_channel++;
		return;
	}

	/*
	 * NO REPLY ON FAILURE. A reading of zero would be a measurement
	 * nobody made, and the host's module - patched to tell a timeout from
	 * a value - reports a missing reply as an error. That is the right
	 * outcome for a converter that could not convert.
	 */
	if (!ready) {
		iio_errors++;
		return;
	}
	iio_reads++;
	if (convert(ains[ch].conv, BIT(ains[ch].input), &raw, 1u) != 0) {
		iio_errors++;
		return;
	}
	le[0] = (uint8_t)(raw & 0xFFu);
	le[1] = (uint8_t)(raw >> 8);
	(void)periph_reply(X8H7_PERIPH_ADC, opcode, le, sizeof(le));
}

int p_adc_report(char *out, size_t cap)
{
	int n = snprintk(out, cap,
	                 "adc_ready %d\nadc_setup_rc %d\nadc_iio_reads %u\n"
	                 "adc_iio_errors %u\nadc_iio_bad_channel %u\n"
	                 "adc_iio_configure %u\nadc_acq_sets %u\n"
	                 "adc_acq_missed_sets %u\nadc_acq_errors %u\n"
	                 "adc_busy_refused %u\n",
	                 ready, setup_failed_rc, (unsigned)iio_reads,
	                 (unsigned)iio_errors, (unsigned)iio_bad_channel,
	                 (unsigned)iio_configure, (unsigned)acq_sets,
	                 (unsigned)acq_missed, (unsigned)acq_errors,
	                 (unsigned)busy_refused);

	return (n < 0 || (size_t)n >= cap) ? -1 : n;
}

/* ------------------------------------------------- the acquisition source */

/*
 * PACED BY A TIMER, NOT BY A SLEEP AFTER THE WORK. A sleep after the work
 * makes the set interval the sleep plus however long the work took, which
 * drifts with load. A periodic timer keeps its own phase, and when the
 * thread falls behind the timer COUNTS the periods it missed - which is how a
 * missed set becomes a represented one rather than a silently closed gap.
 */
#define ACQ_SET_INTERVAL_US 1000u

static struct k_timer set_timer;

static struct {
	int started;
	int have_next;            /* the tick that starts the next block */
	uint64_t next_tick_us;
	uint32_t carry_missed;    /* periods missed at the end of the last block */
	int32_t last[P_ADC_CHANNELS];
} st;

static uint64_t now_us(void)
{
	return (uint64_t)k_ticks_to_us_floor64(k_uptime_ticks());
}

static int adc_start(void *ctx)
{
	ARG_UNUSED(ctx);

	if (!ready) {
		return ACQ_E_ARG;
	}
	k_timer_init(&set_timer, NULL, NULL);
	k_timer_start(&set_timer, K_USEC(ACQ_SET_INTERVAL_US),
	              K_USEC(ACQ_SET_INTERVAL_US));
	memset(&st, 0, sizeof(st));
	st.started = 1;
	return ACQ_OK;
}

/* One set of all eight inputs. Returns 0, or a negative errno. */
static int convert_set(int32_t *values, uint8_t *flag)
{
	uint16_t raw[CONV_COUNT][4];
	uint8_t c;
	uint8_t i;
	int rc;

	for (c = 0u; c < CONV_COUNT; c++) {
		rc = convert(c, conv_mask[c], raw[c], conv_n[c]);
		if (rc != 0) {
			return rc;
		}
	}
	*flag = ACQ_F_GOOD;
	for (i = 0u; i < P_ADC_CHANNELS; i++) {
		uint16_t v = raw[ains[i].conv][ains[i].slot];

		values[i] = (int32_t)v;
		if (v == ADC_FULL_SCALE) {
			*flag |= ACQ_F_CLIPPED;
		}
	}
	return 0;
}

/*
 * A position that was due and not converted: the previous value, flagged as
 * filled. Invariant 2 - represented, not skipped.
 */
static int push_filled(struct acq_block *b)
{
	return acq_push(b, st.last, ACQ_F_FILLED);
}

static int adc_fill(void *ctx, struct acq_block *b, uint64_t now)
{
	const uint16_t sets = ACQ_SETS_FOR(P_ADC_CHANNELS);
	int32_t values[P_ADC_CHANNELS];
	uint8_t flag;
	uint32_t due;
	int rc;

	ARG_UNUSED(ctx);
	ARG_UNUSED(now);

	if (!st.started) {
		return ACQ_E_ARG;
	}

	/*
	 * The block starts at the tick that starts its first set. The
	 * previous block ended on that tick and kept it, so consecutive
	 * blocks tile time with no gap and no overlap.
	 */
	if (!st.have_next) {
		(void)k_timer_status_sync(&set_timer);
		st.next_tick_us = now_us();
		st.have_next = 1;
	}
	rc = acq_begin(b, st.next_tick_us, (uint8_t)P_ADC_CHANNELS);
	if (rc != ACQ_OK) {
		return rc;
	}
	while (st.carry_missed > 0u && b->sets < sets) {
		acq_missed++;
		rc = push_filled(b);
		if (rc != ACQ_OK) {
			return rc;
		}
		st.carry_missed--;
	}

	while (b->sets < sets) {
		if (convert_set(values, &flag) == 0) {
			memcpy(st.last, values, sizeof(st.last));
			rc = acq_push(b, values, flag);
			acq_sets++;
		} else {
			acq_errors++;
			rc = push_filled(b);
		}
		if (rc != ACQ_OK) {
			return rc;
		}
		if (b->sets >= sets) {
			break;
		}

		/*
		 * Wait for the next set's tick. More than one expiry means
		 * this thread was late and those positions passed with no
		 * conversion: each is represented as a filled set.
		 */
		due = k_timer_status_sync(&set_timer);
		while (due > 1u && b->sets < sets) {
			acq_missed++;
			rc = push_filled(b);
			if (rc != ACQ_OK) {
				return rc;
			}
			due--;
		}
	}

	/*
	 * The tick that ends this block starts the next one. Periods missed
	 * on the way to it belong to the next block, so they are carried
	 * there rather than dropped between the two.
	 */
	due = k_timer_status_sync(&set_timer);
	st.carry_missed = (due > 1u) ? due - 1u : 0u;
	st.next_tick_us = now_us();
	return (int)b->sets;
}

struct acq_source p_adc_acq_source(void)
{
	struct acq_source s = {
		.name = "ain8",
		.start = adc_start,
		.fill = adc_fill,
		.ctx = NULL,
	};
	return s;
}
