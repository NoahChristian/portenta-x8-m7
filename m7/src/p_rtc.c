/*
 * p_rtc - the real-time clock (RTC), identifier 0x06.
 *
 * SPDX-License-Identifier: MIT
 *
 * THE WIRE, from the host's module as this project patched it (interface
 * fact; docs/PROVENANCE.md and kernel/x8h7/0004):
 *   0x01 set date    7 bytes: sec, min, hour, day of month, month 0..11,
 *                    years since 2000, weekday 1 Monday .. 7 Sunday
 *   0x02 get date    nothing; reply 0x02 with the same 7 bytes
 *   0x11 set alarm   7 bytes, same layout
 *   0x12 get alarm   nothing; reply 0x12 with the same 7 bytes
 *   0x13 alarm irq   1 byte: Linux's alarm flag (0x20) to enable, anything
 *                    else to disable
 *   0x14 alarm       1 byte, sent unasked when the alarm fires
 * The chip's own weekday numbering crosses. REGISTERS, NOT ZEPHYR'S DRIVER:
 * this file NEVER resets the backup domain, where the restart count lives.
 * See docs/notes/m7/p_rtc.md, "Why registers and not Zephyr's driver".
 */

#include <zephyr/kernel.h>
#include <zephyr/irq.h>
#include <zephyr/sys/printk.h>
#include <soc.h>
#include <stm32_ll_bus.h>
#include <stm32_ll_pwr.h>
#include <stm32_ll_exti.h>
#include <string.h>

#include "periph.h"
#include "x8h7.h"

#define OP_SET_DATE  0x01u
#define OP_GET_DATE  0x02u
#define OP_SET_ALARM 0x11u
#define OP_GET_ALARM 0x12u
#define OP_ALARM_IEN 0x13u
#define OP_ALARM_INT 0x14u

#define RTC_DATE_BYTES 7u
#define LINUX_RTC_AF   0x20u

/* Clock source field values in the backup-domain control register. */
#define RTCSEL_NONE 0u
#define RTCSEL_LSE  1u

/* Prescalers for a 32768 Hz crystal: 128 x 256 = 32768, one second. */
#define PREDIV_A 127u
#define PREDIV_S 255u

/* The RTC alarm reaches the core through external interrupt line 17. */
#define ALARM_EXTI_LINE LL_EXTI_LINE_17

/*
 * How long a register handshake may take before it is called a failure. The
 * initialization flag sets within two clock periods of the RTC clock, about
 * 60 us at 32768 Hz; the shadow-register sync within one. Bounded so a dead
 * crystal produces an error and a report rather than a hung thread.
 */
#define HANDSHAKE_US 20000u

enum rtc_state { RTC_OFF = 0, RTC_WAITING_LSE, RTC_READY, RTC_FOREIGN };

static enum rtc_state state;
static uint32_t source;          /* the source field as found */
static uint8_t alarm_copy[RTC_DATE_BYTES];
static int alarm_set;

static uint32_t reads_n;
static uint32_t writes_n;
static uint32_t alarms_n;
static uint32_t errors_n;
static uint32_t not_ready_n;
static uint32_t bad_size_n;
static uint32_t bad_op_n;
static uint32_t calendar_seeded;

static uint8_t to_bcd(uint8_t v)
{
	return (uint8_t)(((v / 10u) << 4) | (v % 10u));
}

static uint8_t from_bcd(uint8_t v)
{
	return (uint8_t)(((v >> 4) * 10u) + (v & 0xFu));
}

static int wait_bit(volatile uint32_t *reg, uint32_t bit, int want_set)
{
	uint32_t waited = 0u;

	while (((*reg & bit) != 0u) != (want_set != 0)) {
		if (waited >= HANDSHAKE_US) {
			return -ETIMEDOUT;
		}
		k_busy_wait(10);
		waited += 10u;
	}
	return 0;
}

/*
 * WRITE ACCESS TO THE BACKUP DOMAIN IS OPENED PER WRITE AND CLOSED AFTER, the
 * same discipline m7/src/bootepoch.c keeps: it closes access once the restart
 * count is stored, so a stray write elsewhere cannot reach those registers.
 * Leaving it open here would undo that for the whole run.
 */
static void bkp_open(void)
{
	LL_APB4_GRP1_EnableClock(LL_APB4_GRP1_PERIPH_RTCAPB);
	LL_PWR_EnableBkUpAccess();
}

static void bkp_close(void)
{
	LL_PWR_DisableBkUpAccess();
}

static void unlock(void)
{
	bkp_open();
	RTC->WPR = 0xCAu;
	RTC->WPR = 0x53u;
}

static void lock(void)
{
	RTC->WPR = 0xFFu;
	bkp_close();
}

/* Enter initialization mode with writes unlocked. Leave with leave_init(). */
static int enter_init(void)
{
	unlock();
	RTC->ISR |= RTC_ISR_INIT;
	if (wait_bit(&RTC->ISR, RTC_ISR_INITF, 1) != 0) {
		RTC->ISR &= ~RTC_ISR_INIT;
		lock();
		return -ETIMEDOUT;
	}
	return 0;
}

static int leave_init(void)
{
	RTC->ISR &= ~RTC_ISR_INIT;
	/* The calendar shadow registers resynchronize after INIT clears;
	 * reading before then returns the time from before the write. */
	RTC->ISR &= ~RTC_ISR_RSF;
	lock();
	return wait_bit(&RTC->ISR, RTC_ISR_RSF, 1);
}

static void seed_calendar(void)
{
	/* 2000-01-01 00:00:00, a Saturday: a valid date, plainly not now. */
	if (enter_init() != 0) {
		errors_n++;
		return;
	}
	RTC->CR &= ~RTC_CR_FMT;
	RTC->PRER = (PREDIV_A << RTC_PRER_PREDIV_A_Pos) |
	            (PREDIV_S << RTC_PRER_PREDIV_S_Pos);
	RTC->TR = 0u;
	RTC->DR = (6u << RTC_DR_WDU_Pos) | (1u << RTC_DR_MU_Pos) |
	          (1u << RTC_DR_DU_Pos);
	if (leave_init() != 0) {
		errors_n++;
		return;
	}
	calendar_seeded++;
}

static void alarm_isr(const void *arg)
{
	uint8_t flag = LINUX_RTC_AF;

	ARG_UNUSED(arg);

	if (RTC->ISR & RTC_ISR_ALRAF) {
		/* Clear the flag without touching INIT, as the manual asks:
		 * every other flag bit is written 1, which leaves it alone.
		 * The write needs backup-domain access, which is closed. */
		bkp_open();
		RTC->ISR = (~(RTC_ISR_ALRAF | RTC_ISR_INIT) & 0x0001FFFFu) |
		           (RTC->ISR & RTC_ISR_INIT);
		bkp_close();
		alarms_n++;
		(void)periph_reply(X8H7_PERIPH_RTC, OP_ALARM_INT, &flag, 1u);
	}
	LL_EXTI_ClearFlag_0_31(ALARM_EXTI_LINE);
}

/*
 * Finish bringing the clock up once its crystal is running. Safe to call
 * repeatedly; does nothing once ready.
 */
static void try_ready(void)
{
	if (state != RTC_WAITING_LSE) {
		return;
	}
	if ((RCC->BDCR & RCC_BDCR_LSERDY) == 0u) {
		return;
	}
	bkp_open();
	if (((RCC->BDCR & RCC_BDCR_RTCSEL_Msk) >> RCC_BDCR_RTCSEL_Pos) ==
	    RTCSEL_NONE) {
		/* Writable without a reset, because nothing was chosen yet. */
		RCC->BDCR |= (RTCSEL_LSE << RCC_BDCR_RTCSEL_Pos);
	}
	RCC->BDCR |= RCC_BDCR_RTCEN;
	bkp_close();
	if ((RTC->ISR & RTC_ISR_INITS) == 0u) {
		seed_calendar();
	}
	state = RTC_READY;
}

void p_rtc_init(void)
{
	bkp_open();
	source = (RCC->BDCR & RCC_BDCR_RTCSEL_Msk) >> RCC_BDCR_RTCSEL_Pos;
	if (source != RTCSEL_NONE && source != RTCSEL_LSE) {
		/* Some other source was chosen by an earlier firmware and only
		 * a backup-domain reset can change it. Not done; see above. */
		RCC->BDCR |= RCC_BDCR_RTCEN;
		bkp_close();
		state = RTC_FOREIGN;
	} else {
		if ((RCC->BDCR & RCC_BDCR_LSEON) == 0u) {
			RCC->BDCR |= RCC_BDCR_LSEON;
		}
		bkp_close();
		state = RTC_WAITING_LSE;
		try_ready();
	}

	IRQ_CONNECT(RTC_Alarm_IRQn, 3, alarm_isr, NULL, 0);
	LL_EXTI_EnableRisingTrig_0_31(ALARM_EXTI_LINE);
	LL_EXTI_EnableIT_0_31(ALARM_EXTI_LINE);
	irq_enable(RTC_Alarm_IRQn);
}

/* The date in the wire's layout. Returns 0, or a negative errno. */
static int read_date(uint8_t *out)
{
	uint32_t tr;
	uint32_t dr;
	uint8_t mon;
	uint8_t wd;

	if (wait_bit(&RTC->ISR, RTC_ISR_RSF, 1) != 0) {
		return -ETIMEDOUT;
	}
	/* Reading TR freezes DR until DR is read, so the two agree. */
	tr = RTC->TR;
	dr = RTC->DR;

	out[0] = from_bcd((uint8_t)((tr & (RTC_TR_ST_Msk | RTC_TR_SU_Msk)) >>
	                            RTC_TR_SU_Pos));
	out[1] = from_bcd((uint8_t)((tr & (RTC_TR_MNT_Msk | RTC_TR_MNU_Msk)) >>
	                            RTC_TR_MNU_Pos));
	out[2] = from_bcd((uint8_t)((tr & (RTC_TR_HT_Msk | RTC_TR_HU_Msk)) >>
	                            RTC_TR_HU_Pos));
	out[3] = from_bcd((uint8_t)((dr & (RTC_DR_DT_Msk | RTC_DR_DU_Msk)) >>
	                            RTC_DR_DU_Pos));
	mon = from_bcd((uint8_t)((dr & (RTC_DR_MT_Msk | RTC_DR_MU_Msk)) >>
	                         RTC_DR_MU_Pos));
	out[4] = (uint8_t)(mon > 0u ? mon - 1u : 0u);   /* the chip counts 1..12 */
	out[5] = from_bcd((uint8_t)((dr & (RTC_DR_YT_Msk | RTC_DR_YU_Msk)) >>
	                            RTC_DR_YU_Pos));
	wd = (uint8_t)((dr & RTC_DR_WDU_Msk) >> RTC_DR_WDU_Pos);
	out[6] = wd;
	return 0;
}

static int write_date(const uint8_t *d)
{
	uint32_t tr;
	uint32_t dr;
	uint8_t wd = (d[6] >= 1u && d[6] <= 7u) ? d[6] : 1u;

	if (d[0] > 59u || d[1] > 59u || d[2] > 23u || d[3] < 1u ||
	    d[3] > 31u || d[4] > 11u || d[5] > 99u) {
		return -EINVAL;
	}
	tr = ((uint32_t)to_bcd(d[0]) << RTC_TR_SU_Pos) |
	     ((uint32_t)to_bcd(d[1]) << RTC_TR_MNU_Pos) |
	     ((uint32_t)to_bcd(d[2]) << RTC_TR_HU_Pos);
	dr = ((uint32_t)to_bcd(d[3]) << RTC_DR_DU_Pos) |
	     ((uint32_t)to_bcd((uint8_t)(d[4] + 1u)) << RTC_DR_MU_Pos) |
	     ((uint32_t)to_bcd(d[5]) << RTC_DR_YU_Pos) |
	     ((uint32_t)wd << RTC_DR_WDU_Pos);

	if (enter_init() != 0) {
		return -ETIMEDOUT;
	}
	RTC->CR &= ~RTC_CR_FMT;
	RTC->TR = tr;
	RTC->DR = dr;
	return leave_init();
}

/* Alarm A on second, minute, hour and day of month; weekday not compared. */
static int write_alarm(const uint8_t *d)
{
	uint32_t a;

	if (d[0] > 59u || d[1] > 59u || d[2] > 23u || d[3] < 1u || d[3] > 31u) {
		return -EINVAL;
	}
	a = ((uint32_t)to_bcd(d[3]) << RTC_ALRMAR_DU_Pos) |
	    ((uint32_t)to_bcd(d[2]) << RTC_ALRMAR_HU_Pos) |
	    ((uint32_t)to_bcd(d[1]) << RTC_ALRMAR_MNU_Pos) |
	    ((uint32_t)to_bcd(d[0]) << RTC_ALRMAR_SU_Pos);

	unlock();
	RTC->CR &= ~RTC_CR_ALRAE;
	if (wait_bit(&RTC->ISR, RTC_ISR_ALRAWF, 1) != 0) {
		lock();
		return -ETIMEDOUT;
	}
	RTC->ALRMAR = a;
	RTC->ALRMASSR = 0u;                /* sub-seconds not compared */
	RTC->CR |= RTC_CR_ALRAE;
	lock();
	memcpy(alarm_copy, d, RTC_DATE_BYTES);
	alarm_set = 1;
	return 0;
}

static void alarm_irq(int on)
{
	unlock();
	if (on) {
		RTC->CR |= RTC_CR_ALRAIE;
	} else {
		RTC->CR &= ~RTC_CR_ALRAIE;
	}
	lock();
}

/*
 * A STATUS BYTE under the request's own opcode, sent only when the request
 * carried a reply tag: every write gets one, and a read gets one in place of
 * the date it cannot give. Only this project's host tags, so the vendor's
 * driver never sees one. See docs/PROTOCOL.md, "Clock status".
 */
#define RTC_ST_OK        0u
#define RTC_ST_NOT_READY 1u   /* the crystal has not started */
#define RTC_ST_TIMEOUT   2u   /* a calendar register would not get ready */
#define RTC_ST_BAD_SIZE  3u
#define RTC_ST_BAD_VALUE 4u

static void tagged_status(uint8_t opcode, uint8_t status)
{
	if (periph_serving_tag() >= 0) {
		(void)periph_reply(X8H7_PERIPH_RTC, opcode, &status, 1u);
	}
}

static uint8_t status_of(int rc)
{
	if (rc == 0) {
		return RTC_ST_OK;
	}
	return (rc == -EINVAL) ? RTC_ST_BAD_VALUE : RTC_ST_TIMEOUT;
}

static int is_known(uint8_t opcode)
{
	return opcode == OP_SET_DATE || opcode == OP_SET_ALARM ||
	       opcode == OP_ALARM_IEN || opcode == OP_GET_DATE ||
	       opcode == OP_GET_ALARM;
}

void p_rtc_handle(uint8_t opcode, const uint8_t *d, uint16_t n)
{
	uint8_t out[RTC_DATE_BYTES];
	int rc;

	try_ready();
	if (state != RTC_READY && state != RTC_FOREIGN) {
		/* The crystal has not started yet. No date reply: a time from
		 * an unclocked calendar is not a time. A tagged request is told
		 * so at once, rather than left to the host's reply wait. */
		not_ready_n++;
		if (is_known(opcode)) {
			tagged_status(opcode, RTC_ST_NOT_READY);
		}
		return;
	}

	switch (opcode) {
	case OP_GET_DATE:
		reads_n++;
		if (read_date(out) != 0) {
			errors_n++;
			tagged_status(opcode, RTC_ST_TIMEOUT);
			return;
		}
		(void)periph_reply(X8H7_PERIPH_RTC, OP_GET_DATE, out,
		                   RTC_DATE_BYTES);
		return;

	case OP_SET_DATE:
		if (n != RTC_DATE_BYTES) {
			bad_size_n++;
			tagged_status(opcode, RTC_ST_BAD_SIZE);
			return;
		}
		writes_n++;
		rc = write_date(d);
		if (rc != 0) {
			errors_n++;
		}
		tagged_status(opcode, status_of(rc));
		return;

	case OP_SET_ALARM:
		if (n != RTC_DATE_BYTES) {
			bad_size_n++;
			tagged_status(opcode, RTC_ST_BAD_SIZE);
			return;
		}
		rc = write_alarm(d);
		if (rc != 0) {
			errors_n++;
		}
		tagged_status(opcode, status_of(rc));
		return;

	case OP_GET_ALARM:
		if (!alarm_set) {
			/* Nothing was ever set: the current date is what an
			 * unset alarm reads as, rather than an invented one. */
			if (read_date(out) != 0) {
				errors_n++;
				tagged_status(opcode, RTC_ST_TIMEOUT);
				return;
			}
		} else {
			memcpy(out, alarm_copy, RTC_DATE_BYTES);
		}
		(void)periph_reply(X8H7_PERIPH_RTC, OP_GET_ALARM, out,
		                   RTC_DATE_BYTES);
		return;

	case OP_ALARM_IEN:
		if (n != 1u) {
			bad_size_n++;
			tagged_status(opcode, RTC_ST_BAD_SIZE);
			return;
		}
		alarm_irq(d[0] == LINUX_RTC_AF);
		tagged_status(opcode, RTC_ST_OK);
		return;

	default:
		bad_op_n++;
		return;
	}
}

int p_rtc_report(char *out, size_t cap)
{
	static const char *const names[] = {
		"off", "waiting_lse", "ready", "foreign_source"
	};
	int n = snprintk(out, cap,
	                 "rtc_state %s\nrtc_source %u\nrtc_lse_ready %d\n"
	                 "rtc_seeded %u\nrtc_reads %u\nrtc_writes %u\n"
	                 "rtc_alarms %u\nrtc_errors %u\nrtc_not_ready %u\n"
	                 "rtc_bad_size %u\nrtc_bad_op %u\n",
	                 names[state], (unsigned)source,
	                 (RCC->BDCR & RCC_BDCR_LSERDY) ? 1 : 0,
	                 (unsigned)calendar_seeded, (unsigned)reads_n,
	                 (unsigned)writes_n, (unsigned)alarms_n,
	                 (unsigned)errors_n, (unsigned)not_ready_n,
	                 (unsigned)bad_size_n, (unsigned)bad_op_n);

	return (n < 0 || (size_t)n >= cap) ? -1 : n;
}
