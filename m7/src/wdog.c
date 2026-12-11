/*
 * wdog - see wdog.h, and docs/notes/m7/wdog.md for the numbers.
 *
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/watchdog.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/printk.h>

#include "wdog.h"

/* The hardware's own limit: no feed for this long and the part resets. */
#define WDOG_TIMEOUT_MS 4000u
/* How often the feed is considered. */
#define WDOG_CHECK_MS   500u
/* A watched thread with no beat for this long stops the feed. */
#define WDOG_STALE_MS   8000u
/* A thread that has not beaten once yet is given this long from start. */
#define WDOG_GRACE_MS   15000u

static const struct device *const wdt = DEVICE_DT_GET(DT_NODELABEL(iwdg1));

static atomic_t beats[WDOG_SOURCES];
static atomic_val_t seen[WDOG_SOURCES];
static uint32_t changed_ms[WDOG_SOURCES];
static int channel = -1;
static uint32_t started_ms;

static uint32_t feeds;
static uint32_t withheld;
static int start_error;

static const char *const source_names[WDOG_SOURCES] = { "bus", "periph" };

/* The test hook's request: which thread, from when. -1 is none. */
static atomic_t hang_src = ATOMIC_INIT(-1);
static uint32_t hang_at_ms;

void wdog_beat(enum wdog_source s)
{
	if (s >= WDOG_SOURCES) {
		return;
	}
	if (atomic_get(&hang_src) == (atomic_val_t)s &&
	    (int32_t)(k_uptime_get_32() - hang_at_ms) >= 0) {
		/* The hang the hook asked for: this thread never beats again. */
		for (;;) {
			k_sleep(K_FOREVER);
		}
	}
	(void)atomic_inc(&beats[s]);
}

int wdog_hang(enum wdog_source s, uint32_t delay_ms)
{
	if (s >= WDOG_SOURCES || channel < 0) {
		return -1;
	}
	hang_at_ms = k_uptime_get_32() + delay_ms;
	atomic_set(&hang_src, (atomic_val_t)s);
	return 0;
}

/* True while every watched thread has beaten recently enough. */
static bool all_alive(uint32_t now)
{
	bool alive = true;
	int s;

	for (s = 0; s < WDOG_SOURCES; s++) {
		atomic_val_t v = atomic_get(&beats[s]);

		if (v != seen[s]) {
			seen[s] = v;
			changed_ms[s] = now;
		} else if (v == 0) {
			if (now - started_ms > WDOG_GRACE_MS) {
				alive = false;
			}
		} else if (now - changed_ms[s] > WDOG_STALE_MS) {
			alive = false;
		}
	}
	return alive;
}

/*
 * A timer, not a thread: a feeder thread at low priority would starve
 * whenever the link runs flat out at a slow core clock, and reset a part
 * that is only busy. The watched threads are what must make progress.
 */
static void check(struct k_timer *t)
{
	ARG_UNUSED(t);

	if (all_alive(k_uptime_get_32())) {
		if (wdt_feed(wdt, channel) == 0) {
			feeds++;
		}
	} else {
		withheld++;
	}
}

static K_TIMER_DEFINE(check_timer, check, NULL);

void wdog_start(void)
{
	struct wdt_timeout_cfg cfg = {
		.window = { .min = 0u, .max = WDOG_TIMEOUT_MS },
		.callback = NULL,
		.flags = WDT_FLAG_RESET_SOC,
	};

	if (channel >= 0) {
		return;
	}
	if (!device_is_ready(wdt)) {
		start_error = -ENODEV;
		return;
	}
	channel = wdt_install_timeout(wdt, &cfg);
	if (channel < 0) {
		start_error = channel;
		return;
	}
	started_ms = k_uptime_get_32();
	/* Paused while a debugger holds the core halted, or every halt
	 * longer than the timeout would reset the part under the probe. */
	start_error = wdt_setup(wdt, WDT_OPT_PAUSE_HALTED_BY_DBG);
	if (start_error != 0) {
		channel = -1;
		return;
	}
	k_timer_start(&check_timer, K_MSEC(WDOG_CHECK_MS), K_MSEC(WDOG_CHECK_MS));
}

int wdog_report(char *out, size_t cap)
{
	uint32_t now = k_uptime_get_32();
	size_t used = 0;
	int n;
	int s;

	n = snprintk(out, cap,
	             "wdog_running %u\nwdog_timeout_ms %u\nwdog_stale_ms %u\n"
	             "wdog_feeds %u\nwdog_withheld %u\nwdog_start_error %d\n",
	             channel >= 0 ? 1u : 0u, WDOG_TIMEOUT_MS, WDOG_STALE_MS,
	             (unsigned)feeds, (unsigned)withheld, start_error);
	if (n < 0 || (size_t)n >= cap) {
		return -1;
	}
	used = (size_t)n;
	for (s = 0; s < WDOG_SOURCES; s++) {
		n = snprintk(&out[used], cap - used,
		             "wdog_%s_beats %u\nwdog_%s_quiet_ms %u\n",
		             source_names[s], (unsigned)atomic_get(&beats[s]),
		             source_names[s], (unsigned)(now - changed_ms[s]));
		if (n < 0 || (size_t)n >= cap - used) {
			return -1;
		}
		used += (size_t)n;
	}
	return (int)used;
}
