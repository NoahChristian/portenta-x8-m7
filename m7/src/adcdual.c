/*
 * adcdual - ADC1 and ADC2 in dual regular simultaneous mode, streamed to the
 * host over the byte pipe as fast as the link will carry.
 *
 * SPDX-License-Identifier: MIT
 *
 * THE ARRANGEMENT. The two converters share a clock and a trigger, and in
 * dual regular simultaneous mode one software start on ADC1 starts a
 * conversion on both at once, continuously. With the common data format set
 * for 32 down to 10 bits, every completed pair appears as one 32-bit word in
 * the common data register: ADC1's result in the low half, ADC2's in the high
 * half. One DMA channel copies that word into a circular ring, so the
 * processor touches no sample until it sends it.
 *
 *   ADC1  input 2, pin PF11, the board's A0
 *   ADC2  input 3, pin PA6,  the board's A1
 *
 * THE PRODUCER IS COUNTED, NOT ESTIMATED. The DMA engine raises an interrupt
 * at each half of the ring and at its end, and each one advances a count of
 * half-rings; the engine's own remaining-length register gives the position
 * inside the current half. Together they give the absolute number of pairs
 * the converters have produced since the start, which is what sizes every
 * loss below.
 *
 * THE CONSUMER IS THE EXCHANGE BUILDER. Each exchange takes the oldest pairs
 * not yet sent, in chunks that each fill one subframe, and every chunk
 * carries the index of its first pair. A host reader that sees an index
 * jump knows how many pairs were never sent, and the count of those here
 * must agree with it.
 *
 * WHEN THE CONVERTERS OUTRUN THE LINK, which at the short sampling times
 * they do by several times, the ring fills. Rather than send pairs the DMA
 * engine is about to overwrite, the builder skips forward to keep a margin
 * of a quarter of the ring between what it reads and what the engine
 * writes, and counts every pair it skipped as dropped. A chunk the engine
 * still overtook during the copy is marked torn in its header and counted.
 *
 * WHY THE TWO CONVERTERS ARE TAKEN AWAY FROM ZEPHYR'S DRIVER WHILE THIS
 * RUNS. The driver services ADC1 and ADC2 from one shared interrupt, and its
 * handler runs for BOTH converters whenever either raises it, deciding from
 * the conversion flags rather than from the interrupt enables. A
 * free-running ADC1 sets those flags continuously, so the first conversion
 * on ADC2 would make the handler store ADC1 readings through the buffer
 * pointer of whatever read last finished - memory this module does not own.
 * So the stream masks that interrupt, and every conversion of the eight
 * analog inputs on ADC1 or ADC2 is refused until it stops: an industrial
 * input/output read of A0 to A4 gets no reply, and an acquisition set is
 * represented as filled. ADC3, with its own interrupt, is not touched.
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/dma.h>
#include <zephyr/irq.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/printk.h>
#include <soc.h>
#include <stm32h7xx_ll_adc.h>
#include <stm32h7xx_ll_dma.h>
#include <string.h>

#include "adcdual.h"
#include "tenant.h"

/* This stream is the first fast-path tenant; its header is that path's. */
BUILD_ASSERT(ADCDUAL_MAGIC == TENANT_CHUNK_MAGIC, "fast-path magic");
BUILD_ASSERT(ADCDUAL_HDR_BYTES == TENANT_CHUNK_HDR, "fast-path header");

/* ------------------------------------------------------------ the ring */

/*
 * 128 KiB, so that one exchange of the longest length - 65528 bytes of
 * payload, about 16 thousand pairs - is half the ring. The builder keeps a
 * quarter of the ring as margin from the engine, so a ring of one exchange
 * would let it send at most three quarters of what the link could carry,
 * and the figure measured would be this buffer instead of the link.
 *
 * Uncached, because the DMA engine writes it behind the data cache's back.
 */
#define RING_PAIRS    32768u
#define RING_HALF     (RING_PAIRS / 2u)
#define MARGIN_PAIRS  (RING_PAIRS / 4u)

static uint32_t ring[RING_PAIRS] __nocache __aligned(32);

/* ------------------------------------------------------- the DMA engine */

/* DMAMUX1 channel 2 is DMA1 stream 2. Channels 0 and 1 carry the link's
 * serial transfers (see the overlay's spi3 node), and with equal priority
 * the engine serves the lower stream first, so a contended cycle delays a
 * converter pair - counted as an overrun - rather than the link. */
#define DMA_CHANNEL   2u
/* The ADC1 request on DMAMUX1, from ST's request table. In dual mode the
 * master's request carries the pair. */
#define DMA_SLOT      9u

static const struct device *const dma_dev = DEVICE_DT_GET(DT_NODELABEL(dmamux1));

static struct dma_config dcfg;
static struct dma_block_config dblk;

/* Half-rings completed, advanced from the engine's interrupt. */
static volatile uint32_t halves;
static volatile uint32_t dma_errors;

static void on_dma(const struct device *dev, void *user, uint32_t channel,
                   int status)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(user);
	ARG_UNUSED(channel);

	if (status == DMA_STATUS_BLOCK || status == DMA_STATUS_COMPLETE) {
		halves++;
	} else if (status < 0) {
		dma_errors++;
	}
}

/* ------------------------------------------------------- ownership */

/*
 * A FLAG AND AN IN-FLIGHT COUNT, NOT A SEMAPHORE TAKEN WITHOUT WAITING.
 * A semaphore would also be refused between the two ordinary users, the
 * industrial input/output read and the acquisition thread, which until now
 * simply queued on the driver's own lock - a refusal that had nothing to do
 * with this stream. The begin side counts itself in and then reads the flag;
 * the start side sets the flag and then waits for the count to reach zero.
 * Both are sequentially consistent, so one of them always sees the other.
 */
static atomic_t owned;
static atomic_t in_flight;
static uint32_t refused_reads;

bool adcdual_adc12_begin(void)
{
	atomic_inc(&in_flight);
	if (atomic_get(&owned) != 0) {
		atomic_dec(&in_flight);
		refused_reads++;
		return false;
	}
	return true;
}

void adcdual_adc12_end(void)
{
	atomic_dec(&in_flight);
}

/* --------------------------------------------------------- run state */

static bool active;
static uint8_t smp_now;
static uint64_t consumed;     /* pairs sent or skipped */
static uint64_t delivered;    /* pairs put into subframes */
static uint64_t dropped;      /* pairs skipped because the ring overran */
static uint64_t left_at_stop; /* produced but never sent, at the last stop */
static uint64_t produced_at_stop;
static uint32_t torn;         /* chunks the engine may have overtaken */
static uint32_t chunks;
static uint32_t ovr1, ovr2;   /* converter overruns, from their own flags */
static uint32_t runs;
static int last_rc;
static const char *why = "never started";
static int64_t started_ms;
static int64_t stopped_ms;
static uint32_t start_cycles; /* cycle counter at start, for a fine window */
static uint32_t stop_cycles;

/* Saved so that stopping hands the converters back exactly as found. */
struct adc_save {
	uint32_t cfgr, cfgr2, smpr1, smpr2, pcsel, sqr1, ier;
};
static struct adc_save save1, save2;
static uint32_t save_ccr;
static bool irq_was_on;

static void adc_save(ADC_TypeDef *a, struct adc_save *s)
{
	s->cfgr = a->CFGR;
	s->cfgr2 = a->CFGR2;
	s->smpr1 = a->SMPR1;
	s->smpr2 = a->SMPR2;
	s->pcsel = a->PCSEL;
	s->sqr1 = a->SQR1;
	s->ier = a->IER;
}

static void adc_restore(ADC_TypeDef *a, const struct adc_save *s)
{
	a->CFGR = s->cfgr;
	a->CFGR2 = s->cfgr2;
	a->SMPR1 = s->smpr1;
	a->SMPR2 = s->smpr2;
	a->PCSEL = s->pcsel;
	a->SQR1 = s->sqr1;
	a->ISR = 0x7FFu;       /* every flag, written as ones to clear */
	a->IER = s->ier;
}

/* Bounded waits: a converter that does not answer is a refusal with a
 * reason, never a hang of the thread that services the link. */
#define SPIN_LIMIT 2000000u

static int wait_stopped(ADC_TypeDef *a)
{
	uint32_t n;

	for (n = 0u; n < SPIN_LIMIT; n++) {
		if (!LL_ADC_REG_IsConversionOngoing(a)) {
			return 0;
		}
	}
	return -ETIMEDOUT;
}

static int disable_adc(ADC_TypeDef *a)
{
	uint32_t n;

	if (LL_ADC_REG_IsConversionOngoing(a)) {
		LL_ADC_REG_StopConversion(a);
		if (wait_stopped(a) != 0) {
			return -ETIMEDOUT;
		}
	}
	if (!LL_ADC_IsEnabled(a)) {
		return 0;
	}
	LL_ADC_Disable(a);
	for (n = 0u; n < SPIN_LIMIT; n++) {
		if (!LL_ADC_IsEnabled(a)) {
			return 0;
		}
	}
	return -ETIMEDOUT;
}

static int enable_adc(ADC_TypeDef *a)
{
	uint32_t n;

	LL_ADC_ClearFlag_ADRDY(a);
	LL_ADC_Enable(a);
	for (n = 0u; n < SPIN_LIMIT; n++) {
		if (LL_ADC_IsActiveFlag_ADRDY(a)) {
			return 0;
		}
	}
	return -ETIMEDOUT;
}

static const uint32_t smp_ll[ADCDUAL_SMP_CODES] = {
	LL_ADC_SAMPLINGTIME_1CYCLE_5,
	LL_ADC_SAMPLINGTIME_2CYCLES_5,
	LL_ADC_SAMPLINGTIME_8CYCLES_5,
	LL_ADC_SAMPLINGTIME_16CYCLES_5,
	LL_ADC_SAMPLINGTIME_32CYCLES_5,
	LL_ADC_SAMPLINGTIME_64CYCLES_5,
	LL_ADC_SAMPLINGTIME_387CYCLES_5,
	LL_ADC_SAMPLINGTIME_810CYCLES_5,
};

/* Tenths of a cycle, for the report. */
static const uint16_t smp_tenths[ADCDUAL_SMP_CODES] = {
	15u, 25u, 85u, 165u, 325u, 645u, 3875u, 8105u,
};

static void set_one(ADC_TypeDef *a, uint32_t channel, uint8_t smp)
{
	LL_ADC_SetResolution(a, LL_ADC_RESOLUTION_16B);
	LL_ADC_REG_SetTriggerSource(a, LL_ADC_REG_TRIG_SOFTWARE);
	LL_ADC_REG_SetContinuousMode(a, LL_ADC_REG_CONV_CONTINUOUS);
	LL_ADC_REG_SetDataTransferMode(a, LL_ADC_REG_DMA_TRANSFER_UNLIMITED);
	LL_ADC_REG_SetOverrun(a, LL_ADC_REG_OVR_DATA_OVERWRITTEN);
	LL_ADC_REG_SetSequencerLength(a, LL_ADC_REG_SEQ_SCAN_DISABLE);
	LL_ADC_REG_SetSequencerRanks(a, LL_ADC_REG_RANK_1, channel);
	LL_ADC_SetChannelPreselection(a, channel);
	LL_ADC_SetChannelSamplingTime(a, channel, smp_ll[smp]);
	a->IER = 0u;
	a->ISR = 0x7FFu;
}

/*
 * Pairs produced since the start of this run. Called with interrupts held
 * off, so the engine's interrupt cannot move `halves` between the two reads
 * - but the engine itself keeps running, and may have crossed a half or the
 * end since the last count. The parity of `halves` says which half the
 * position should be in; a position in the other one is a crossing not yet
 * counted, and only the crossing at the END moves the base.
 */
static uint64_t produced_locked(void)
{
	struct dma_status st;
	uint32_t h = halves;
	uint32_t pos;
	uint64_t base;

	if (dma_get_status(dma_dev, DMA_CHANNEL, &st) != 0) {
		return (uint64_t)h * RING_HALF;
	}
	pos = RING_PAIRS - (st.pending_length / ADCDUAL_PAIR_BYTES);
	if (pos >= RING_PAIRS) {
		pos = 0u;
	}
	base = (uint64_t)(h / 2u) * RING_PAIRS;
	if ((h & 1u) != 0u && pos < RING_HALF) {
		/* Past the half, and the position has wrapped: the end was
		 * crossed and its interrupt has not run yet. */
		base += RING_PAIRS;
	}
	return base + pos;
}

static void release(const char *reason, int rc)
{
	why = reason;
	last_rc = rc;
	atomic_set(&owned, 0);
}

int adcdual_start(uint8_t smp_code)
{
	unsigned int key;
	int rc;
	int waited;

	if (active) {
		why = "already running";
		return -EALREADY;
	}
	if (smp_code >= ADCDUAL_SMP_CODES) {
		why = "sampling-time code out of range";
		return -EINVAL;
	}
	if (!device_is_ready(dma_dev)) {
		why = "dma device not ready";
		return -ENODEV;
	}

	/* Take the converters, then wait for a read already inside the
	 * driver to finish. A read is a few tens of microseconds. */
	atomic_set(&owned, 1);
	for (waited = 0; atomic_get(&in_flight) != 0; waited++) {
		if (waited >= 100) {
			release("a converter read did not finish within 100 ms",
			        -EBUSY);
			return -EBUSY;
		}
		k_sleep(K_MSEC(1));
	}

	irq_was_on = irq_is_enabled(ADC_IRQn) != 0;
	irq_disable(ADC_IRQn);

	adc_save(ADC1, &save1);
	adc_save(ADC2, &save2);
	save_ccr = ADC12_COMMON->CCR;

	rc = disable_adc(ADC1);
	if (rc == 0) {
		rc = disable_adc(ADC2);
	}
	if (rc != 0) {
		goto undo;
	}

	LL_ADC_SetMultimode(ADC12_COMMON, LL_ADC_MULTI_DUAL_REG_SIMULT);
	LL_ADC_SetMultiDMATransfer(ADC12_COMMON,
	                           LL_ADC_MULTI_REG_DMA_RES_32_10B);
	set_one(ADC1, LL_ADC_CHANNEL_2, smp_code);
	set_one(ADC2, LL_ADC_CHANNEL_3, smp_code);

	rc = enable_adc(ADC1);
	if (rc == 0) {
		rc = enable_adc(ADC2);
	}
	if (rc != 0) {
		goto undo;
	}

	memset(&dblk, 0, sizeof(dblk));
	dblk.source_address = (uint32_t)&ADC12_COMMON->CDR;
	dblk.dest_address = (uint32_t)&ring[0];
	/*
	 * A PLACEHOLDER LENGTH, CORRECTED BELOW. Zephyr's driver compares
	 * `block_size`, which is in bytes, against 0xFFFF, the hardware's limit
	 * in ITEMS - so it refuses this 128 KiB ring with -EINVAL although the
	 * stream's counter holds its 32768 pairs. Measured 2026-12-08: the first
	 * start came back -22 and ran nothing. The DMAMUX layer reports every
	 * failure underneath it as -EINVAL, so the code alone does not name the
	 * check; reading the configure path against this configuration left
	 * only this one. Configured here with a length
	 * that passes the check, then the real item count is written to the
	 * stream directly while it is still disabled; everything the driver does
	 * afterwards reads that register back from the hardware.
	 */
	/* One pair under half the ring, so 65532 bytes: half exactly is
	 * 65536 and fails the same check, which is how the second start was
	 * refused. */
	dblk.block_size = (RING_HALF - 1u) * ADCDUAL_PAIR_BYTES;
	dblk.source_addr_adj = DMA_ADDR_ADJ_NO_CHANGE;
	dblk.dest_addr_adj = DMA_ADDR_ADJ_INCREMENT;
	dblk.source_reload_en = 1;
	dblk.dest_reload_en = 1;

	memset(&dcfg, 0, sizeof(dcfg));
	dcfg.dma_slot = DMA_SLOT;
	dcfg.channel_direction = PERIPHERAL_TO_MEMORY;
	dcfg.source_data_size = ADCDUAL_PAIR_BYTES;
	dcfg.dest_data_size = ADCDUAL_PAIR_BYTES;
	/* Bytes, so the quotient is one transfer a beat; see configure_dma
	 * in x8h7_slave.c for what a literal 1 did at a four-byte width. */
	dcfg.source_burst_length = ADCDUAL_PAIR_BYTES;
	dcfg.dest_burst_length = ADCDUAL_PAIR_BYTES;
	dcfg.block_count = 1;
	dcfg.head_block = &dblk;
	dcfg.dma_callback = on_dma;

	key = irq_lock();
	halves = 0u;
	consumed = 0u;
	delivered = 0u;
	dropped = 0u;
	torn = 0u;
	chunks = 0u;
	ovr1 = 0u;
	ovr2 = 0u;
	irq_unlock(key);
	dma_errors = 0u;

	rc = dma_config(dma_dev, DMA_CHANNEL, &dcfg);
	if (rc == 0) {
		/* The real length; see the placeholder above. DMAMUX1 channel
		 * N is DMA1 stream N on this part. */
		LL_DMA_SetDataLength(DMA1, DMA_CHANNEL, RING_PAIRS);
		if (LL_DMA_GetDataLength(DMA1, DMA_CHANNEL) != RING_PAIRS) {
			rc = -EIO;
		}
	}
	if (rc == 0) {
		rc = dma_start(dma_dev, DMA_CHANNEL);
	}
	if (rc != 0) {
		goto undo;
	}

	smp_now = smp_code;
	started_ms = k_uptime_get();
	start_cycles = k_cycle_get_32();
	runs++;
	why = "running";
	last_rc = 0;
	/* Last: from here the builder may drain, and the master's start
	 * starts both converters. */
	active = true;
	LL_ADC_REG_StartConversion(ADC1);
	return 0;

undo:
	(void)disable_adc(ADC1);
	(void)disable_adc(ADC2);
	ADC12_COMMON->CCR = save_ccr;
	adc_restore(ADC1, &save1);
	adc_restore(ADC2, &save2);
	if (irq_was_on) {
		irq_enable(ADC_IRQn);
	}
	release("converter or dma setup failed; converters handed back", rc);
	return rc;
}

int adcdual_stop(void)
{
	unsigned int key;
	int rc;

	if (!active) {
		/* `why` is left alone: it holds the reason the last start was
		 * refused, and a stop sent to clean up must not erase it. */
		return -EALREADY;
	}

	LL_ADC_REG_StopConversion(ADC1);
	rc = wait_stopped(ADC1);
	if (rc == 0) {
		rc = wait_stopped(ADC2);
	}

	key = irq_lock();
	active = false;
	produced_at_stop = produced_locked();
	left_at_stop = produced_at_stop - consumed;
	stopped_ms = k_uptime_get();
	stop_cycles = k_cycle_get_32();
	irq_unlock(key);

	(void)dma_stop(dma_dev, DMA_CHANNEL);
	if (disable_adc(ADC1) != 0 || disable_adc(ADC2) != 0) {
		rc = -ETIMEDOUT;
	}
	ADC12_COMMON->CCR = save_ccr;
	adc_restore(ADC1, &save1);
	adc_restore(ADC2, &save2);
	/* Left disabled: Zephyr's driver enables a converter at the start of
	 * every read, and the calibration survives a disable because the
	 * internal regulator is not touched. */
	if (irq_was_on) {
		irq_enable(ADC_IRQn);
	}
	release(rc == 0 ? "stopped" : "stopped, but a converter did not "
	                              "settle in time", rc);
	return rc;
}

bool adcdual_active(void)
{
	return active;
}

bool adcdual_pending(void)
{
	unsigned int key;
	bool p;

	if (!active) {
		return false;
	}
	key = irq_lock();
	p = produced_locked() > consumed;
	irq_unlock(key);
	return p;
}

/* One subframe's worth, header and pairs together, because the builder
 * copies a single contiguous source. */
static uint8_t stage[X8H7_PEER_SUBPKT_MAX] __aligned(4);

static void copy_pairs(uint8_t *dst, uint64_t from, uint32_t n)
{
	uint32_t at = (uint32_t)(from % RING_PAIRS);
	uint32_t first = RING_PAIRS - at;

	if (first > n) {
		first = n;
	}
	memcpy(dst, &ring[at], (size_t)first * ADCDUAL_PAIR_BYTES);
	if (n > first) {
		memcpy(dst + (size_t)first * ADCDUAL_PAIR_BYTES, &ring[0],
		       (size_t)(n - first) * ADCDUAL_PAIR_BYTES);
	}
}

void adcdual_drain(struct x8h7_builder *b)
{
	uint64_t prod;
	uint64_t avail;

	if (!active) {
		return;
	}

	if (LL_ADC_IsActiveFlag_OVR(ADC1)) {
		LL_ADC_ClearFlag_OVR(ADC1);
		ovr1++;
	}
	if (LL_ADC_IsActiveFlag_OVR(ADC2)) {
		LL_ADC_ClearFlag_OVR(ADC2);
		ovr2++;
	}

	prod = produced_locked();
	avail = prod - consumed;
	if (avail > RING_PAIRS - MARGIN_PAIRS) {
		uint64_t skip = avail - (RING_PAIRS - MARGIN_PAIRS);

		consumed += skip;
		dropped += skip;
		avail -= skip;
	}

	while (avail > 0u) {
		size_t room = x8h7_room(b);
		uint32_t n;
		uint64_t after;

		if (room > X8H7_PEER_SUBPKT_MAX) {
			room = X8H7_PEER_SUBPKT_MAX;
		}
		if (room < ADCDUAL_HDR_BYTES + ADCDUAL_PAIR_BYTES) {
			break;
		}
		n = (uint32_t)((room - ADCDUAL_HDR_BYTES) / ADCDUAL_PAIR_BYTES);
		if ((uint64_t)n > avail) {
			n = (uint32_t)avail;
		}

		copy_pairs(&stage[ADCDUAL_HDR_BYTES], consumed, n);
		/* The engine writes position `p` over the pair that was
		 * `p - RING_PAIRS`. If it has passed this chunk's first pair,
		 * some of what was just copied may be the next lap's. */
		after = produced_locked();
		stage[0] = ADCDUAL_MAGIC;
		stage[1] = (after > consumed + RING_PAIRS) ? ADCDUAL_KIND_TORN
		                                           : ADCDUAL_KIND_CLEAN;
		stage[2] = (uint8_t)(n & 0xFFu);
		stage[3] = (uint8_t)(n >> 8);
		stage[4] = (uint8_t)(consumed & 0xFFu);
		stage[5] = (uint8_t)((consumed >> 8) & 0xFFu);
		stage[6] = (uint8_t)((consumed >> 16) & 0xFFu);
		stage[7] = (uint8_t)((consumed >> 24) & 0xFFu);

		if (x8h7_add(b, X8H7_PERIPH_UI, X8H7_OP_DATA, stage,
		             (uint16_t)(ADCDUAL_HDR_BYTES +
		                        n * ADCDUAL_PAIR_BYTES)) != X8H7_OK) {
			break;
		}
		if (stage[1] == ADCDUAL_KIND_TORN) {
			torn++;
		}
		chunks++;
		consumed += n;
		delivered += n;
		avail -= n;
	}
}

int adcdual_report(char *out, size_t cap)
{
	unsigned int key;
	uint64_t prod, dlv, drp, left;
	uint32_t trn, chk, o1, o2;
	int64_t now_ms = k_uptime_get();
	uint32_t window_cycles;
	int n;

	key = irq_lock();
	prod = active ? produced_locked() : produced_at_stop;
	dlv = delivered;
	drp = dropped;
	left = active ? prod - consumed : left_at_stop;
	trn = torn;
	chk = chunks;
	o1 = ovr1;
	o2 = ovr2;
	window_cycles = (active ? k_cycle_get_32() : stop_cycles) - start_cycles;
	irq_unlock(key);

	n = snprintk(out, cap,
	             "active %d\nstate %s\nlast_rc %d\nruns %u\n"
	             "adc1_input 2\nadc2_input 3\n"
	             "smp_code %u\nsmp_tenths_cycles %u\n"
	             "ring_pairs %u\nmargin_pairs %u\n"
	             "produced %llu\ndelivered %llu\ndropped %llu\n"
	             "left %llu\nchunks %u\ntorn %u\n"
	             "ovr_adc1 %u\novr_adc2 %u\ndma_errors %u\n"
	             "refused_reads %u\n"
	             "uptime_ms %lld\nstarted_ms %lld\nstopped_ms %lld\n"
	             "window_cycles %u\ncycle_hz %u\n",
	             active ? 1 : 0, why, last_rc, (unsigned)runs,
	             (unsigned)smp_now, (unsigned)smp_tenths[smp_now],
	             (unsigned)RING_PAIRS, (unsigned)MARGIN_PAIRS,
	             (unsigned long long)prod, (unsigned long long)dlv,
	             (unsigned long long)drp, (unsigned long long)left,
	             (unsigned)chk, (unsigned)trn,
	             (unsigned)o1, (unsigned)o2, (unsigned)dma_errors,
	             (unsigned)refused_reads,
	             (long long)now_ms, (long long)started_ms,
	             (long long)stopped_ms,
	             (unsigned)window_cycles,
	             (unsigned)sys_clock_hw_cycles_per_sec());
	return (n < 0 || (size_t)n >= cap) ? -1 : n;
}
