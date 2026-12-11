/*
 * m4probe - read memory and peripheral registers from the i.MX 8M Mini's
 * own Cortex-M4 and report each result through data TCM.
 *
 * SPDX-License-Identifier: MIT
 *
 * Each probe is one read. A refused read raises a bus fault, which is
 * recorded with its fault status and skipped, so one refusal does not stop
 * the run. Results are written as each probe finishes, so a probe that
 * never returns leaves the ones before it readable. Only side-effect-free
 * registers of peripherals whose clock Linux keeps on are listed: on this
 * part a read of a clock-gated peripheral can stall the bus instead of
 * faulting. docs/MEASURED.md, "the M4 reads the chip".
 */
#include <stdint.h>

#define SHARED   ((volatile uint32_t *)0x2001F000u)  /* Linux: 0x0081F000 */
#define MAGIC    0x4B4F344Du                         /* "M4OK" */
#define DONE     0x454E4F44u                         /* "DONE" */
#define ENTRY0   8u                                  /* words before entry 0 */

#define SHCSR    (*(volatile uint32_t *)0xE000ED24u)
#define CFSR     (*(volatile uint32_t *)0xE000ED28u)
#define DEMCR    (*(volatile uint32_t *)0xE000EDFCu)
#define DWTCTRL  (*(volatile uint32_t *)0xE0001000u)
#define CYCCNT   (*(volatile uint32_t *)0xE0001004u)

struct probe {
	uint32_t addr;
	uint32_t width;   /* bytes: 2 or 4 */
};

/* Ordered from the M4's own memory outward. */
static const struct probe probes[] = {
	{ 0x20000000u, 4 },   /* data TCM, its own */
	{ 0x20200000u, 4 },   /* OCRAM */
	{ 0x20180000u, 4 },   /* OCRAM_S */
	{ 0x40000000u, 4 },   /* DRAM, Linux's first page */
	{ 0x80000000u, 4 },   /* DRAM, where NXP's kit puts M4 code */
	{ 0x30388080u, 4 },   /* clock controller: the M4's own clock root */
	{ 0x3039000Cu, 4 },   /* reset controller: the M4's own reset bits */
	{ 0x303D0000u, 4 },   /* RDC version, readable from Linux */
	{ 0x30200008u, 4 },   /* GPIO1 pad status */
	{ 0x30210008u, 4 },   /* GPIO2 pad status */
	{ 0x30280000u, 2 },   /* watchdog 1 control, 16-bit */
	{ 0x30860080u, 4 },   /* UART1 control 1 */
	{ 0x30820008u, 4 },   /* SPI1 (ECSPI1) control */
};

/* Kept in the report area: the linker script places code only. */
#define faulted    SHARED[6]
#define fault_cfsr SHARED[7]

void reset_handler(void);
void fault_entry(void);

__attribute__((section(".vectors"), used))
const uintptr_t vectors[16] = {
	0x20020000u, (uintptr_t)reset_handler,
	(uintptr_t)fault_entry, (uintptr_t)fault_entry,   /* NMI, HardFault */
	(uintptr_t)fault_entry, (uintptr_t)fault_entry,   /* MemManage, BusFault */
	(uintptr_t)fault_entry,                           /* UsageFault */
};

/* Record the fault and resume after the faulting instruction. */
__attribute__((used)) void fault_c(uint32_t *frame)
{
	uint32_t pc = frame[6];
	uint16_t hw = *(volatile uint16_t *)pc;

	fault_cfsr = CFSR;
	CFSR = fault_cfsr;                     /* write-one-to-clear */
	faulted = 1;
	frame[6] = pc + (((hw & 0xF800u) >= 0xE800u) ? 4u : 2u);
}

__attribute__((naked)) void fault_entry(void)
{
	__asm volatile("tst lr, #4\n"
		       "ite eq\n"
		       "mrseq r0, msp\n"
		       "mrsne r0, psp\n"
		       "b fault_c\n");
}

static uint32_t read_at(uint32_t addr, uint32_t width)
{
	uint32_t v = 0xDEADBEEFu;

	if (width == 2)
		__asm volatile("ldrh %0, [%1]" : "+l"(v) : "l"(addr) : "memory");
	else
		__asm volatile("ldr %0, [%1]" : "+l"(v) : "l"(addr) : "memory");
	return v;
}

void reset_handler(void)
{
	uint32_t n = sizeof(probes) / sizeof(probes[0]);
	uint32_t loops = 0;

	SHCSR |= (1u << 17) | (1u << 16) | (1u << 18);   /* bus, mem, usage */
	DEMCR |= 1u << 24;
	CYCCNT = 0;
	DWTCTRL |= 1u;
	SHARED[3] = n;
	SHARED[0] = MAGIC;
	for (uint32_t i = 0; i < n; i++) {
		volatile uint32_t *e = &SHARED[ENTRY0 + 4u * i];
		uint32_t v;

		e[0] = probes[i].addr;
		faulted = 0;
		v = read_at(probes[i].addr, probes[i].width);
		e[1] = v;
		e[2] = faulted;
		e[3] = faulted ? fault_cfsr : 0u;
		SHARED[4] = i + 1u;                    /* probes finished */
	}
	SHARED[5] = DONE;
	for (;;) {
		SHARED[1] = CYCCNT;
		SHARED[2] = ++loops;
	}
}
