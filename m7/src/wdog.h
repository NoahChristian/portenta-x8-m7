/*
 * wdog - the independent watchdog, fed only while the threads that serve the
 * link keep making progress.
 *
 * SPDX-License-Identifier: MIT
 *
 * A coprocessor that hangs holding its flow line stops every bridged driver
 * on the host, which waits on that line with no deadline by design. This
 * resets it instead, and the reset releases the line. Paused while a debugger
 * holds the core halted. See docs/notes/m7/wdog.md.
 */

#ifndef WDOG_H
#define WDOG_H

#include <stddef.h>
#include <stdint.h>

/* The threads whose progress keeps the watchdog fed. */
enum wdog_source {
	WDOG_BUS = 0,     /* the bus thread, every pass of its loop */
	WDOG_PERIPH,      /* the peripheral thread, every request and every idle wake */
	WDOG_SOURCES
};

/* The longest a watched thread may wait idle before it beats again. */
#define WDOG_BEAT_IDLE_MS 1000

/* Progress from one watched thread. Callable from any thread. */
void wdog_beat(enum wdog_source s);

/* Start the watchdog. Once started it cannot be stopped short of a reset. */
void wdog_start(void);

/*
 * TEST HOOK: the watched thread s stops for good at its first beat after
 * delay_ms, so the watchdog must reset the part. The delay lets the verb's
 * reply leave first. Refused (-1) unless the watchdog is running, because
 * without it the hang would last until a power cycle.
 */
int wdog_hang(enum wdog_source s, uint32_t delay_ms);

/* The counters, as "key value" lines. Returns the length, or -1. */
int wdog_report(char *out, size_t cap);

#endif /* WDOG_H */
