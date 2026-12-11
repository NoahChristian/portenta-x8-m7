/*
 * m4spin - a bare-metal program for the i.MX 8M Mini's own Cortex-M4.
 *
 * SPDX-License-Identifier: MIT
 *
 * Starts the cycle counter and publishes it, a loop count and a running value
 * in the top 4 KiB of the data tightly coupled memory (TCM), where Linux reads
 * them through /dev/mem. Loaded and started by imxm4ctl.c.
 */
#include <stdint.h>

#define SHARED  ((volatile uint32_t *)0x2001F000u)  /* A53 view: 0x0081F000 */
#define DEMCR   (*(volatile uint32_t *)0xE000EDFCu)
#define DWTCTRL (*(volatile uint32_t *)0xE0001000u)
#define CYCCNT  (*(volatile uint32_t *)0xE0001004u)
#define CPUID   (*(volatile uint32_t *)0xE000ED00u)

void reset_handler(void);

__attribute__((section(".vectors"), used))
const uintptr_t vectors[2] = { 0x20020000u, (uintptr_t)reset_handler };

void reset_handler(void)
{
	uint32_t n = 0;
	uint32_t x = 1;

	DEMCR |= 1u << 24;          /* trace enable, so the DWT runs */
	CYCCNT = 0;
	DWTCTRL |= 1u;              /* cycle counter on */
	SHARED[4] = CPUID;
	SHARED[0] = 0x4B4F344Du;    /* "M4OK" */
	for (;;) {
		x = x * 1664525u + 1013904223u;
		n++;
		SHARED[1] = CYCCNT;
		SHARED[2] = n;
		SHARED[3] = x;
	}
}
