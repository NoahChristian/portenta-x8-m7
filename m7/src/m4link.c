/*
 * m4link - start the STM32's Cortex-M4 and carry its verbs.
 *
 * SPDX-License-Identifier: MIT
 *
 * TWO JOBS. Start the other core when flash bank 2 holds an image it can
 * run, and open the inter-core channel to it, so that requests for verbs in
 * the M4's range (shared/m4route.h) are passed across and its replies come
 * back to the byte pipe.
 *
 * WHEN THE OTHER CORE RUNS. The part starts the M4 by itself only when its
 * BCM4 option byte is set, and then Zephyr releases it during initialization
 * regardless of configuration - see x8h7_m4_state(). With the option byte
 * clear nothing starts it, and this file does, through the boot request bit
 * ST documents for exactly this: the M7 starting the M4 after its own
 * initialization. This board's option byte is SET (2026-12-08, read by both
 * cores at run time), so the request should be the fallback for a board
 * whose option bytes differ - but the read at boot comes back clear; see
 * bcm4_set().
 *
 * ONLY AN IMAGE THAT WILL RUN. The first word of an Arm vector table is the
 * initial stack pointer, and the M4's stack lives in the domain-2 memory seen
 * at 0x10000000. An erased bank reads 0xFFFFFFFF; anything else outside that
 * memory is not an image built for this core. Either way the core is left
 * halted and the reason is reported, because a core started on erased flash
 * takes a fault at its first instruction with nothing to say so.
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/ipc/ipc_service.h>
#include <zephyr/sys/printk.h>
#include <soc.h>
#include <stm32h7xx_ll_bus.h>
#include <string.h>

#include "m4link.h"
#include "m4route.h"

#define M4_FLASH_BASE  0x08100000u
#define M4_STACK_TOP_BYTE 0x10000000u

static const struct device *const ipc = DEVICE_DT_GET(DT_NODELABEL(ipc0));

static struct ipc_ept ep;
static volatile int bound;
static m4link_rx_fn rx_fn;

static uint32_t first_word;
static int started_here;
static int open_rc;
static int register_rc;
static uint32_t sent_n;
static uint32_t send_errors_n;
static uint32_t too_big_n;
static uint32_t received_n;
static uint32_t received_bytes;
static const char *why = "not initialized";

/* The boot-time BCM4 evidence; see m4link_init(). */
static uint32_t ur1_first;
static bool ur1_first_taken;
static uint32_t ur1_boot;
static uint32_t ur1_retry;
static uint32_t apb4enr_boot;
static uint32_t hsem4_boot;

static void on_bound(void *priv)
{
	ARG_UNUSED(priv);
	bound = 1;
	why = NULL;
}

static void on_received(const void *data, size_t len, void *priv)
{
	ARG_UNUSED(priv);
	received_n++;
	received_bytes += (uint32_t)len;
	if (rx_fn != NULL) {
		rx_fn((const uint8_t *)data, len);
	}
}

static struct ipc_ept_cfg ep_cfg = {
	.name = M4_IPC_ENDPOINT,
	.cb = {
		.bound = on_bound,
		.received = on_received,
	},
};

static int bcm4_set(void)
{
	/*
	 * CLOCK FIRST. The option-byte mirror reads 0 while the SYSCFG clock
	 * is off: on 2026-12-08 the status report's read gave 0 without this
	 * line and 1 with it, matching the M4's own read.
	 *
	 * THE BOOT-TIME READ IS NOT EXPLAINED BY THIS. The record kept in
	 * m4link_init() shows the SYSCFG clock was already on at boot, and UR1
	 * reading 0x00010000 there - BCM4 clear - twice, 1 ms apart, between a
	 * Zephyr start-up read that came back set and a run-time read of
	 * 0x00010001. A 0 here sends the boot request to a core that is
	 * already running, which does nothing. See `bcm4-reads-clear-at-boot`
	 * in tools/linkgaps.py.
	 */
	uint32_t ur1;

	LL_APB4_GRP1_EnableClock(LL_APB4_GRP1_PERIPH_SYSCFG);
	ur1 = SYSCFG->UR1;
	if (!ur1_first_taken) {
		ur1_first = ur1;
		ur1_first_taken = true;
	}
	return (ur1 & SYSCFG_UR1_BCM4) ? 1 : 0;
}

void m4link_init(m4link_rx_fn fn)
{
	rx_fn = fn;
	first_word = *(const volatile uint32_t *)M4_FLASH_BASE;

	if ((first_word & 0xFF000000u) != M4_STACK_TOP_BYTE) {
		why = (first_word == 0xFFFFFFFFu) ?
		      "m4 bank erased, nothing to run" :
		      "m4 bank holds no image for this core";
		return;
	}

	/*
	 * THE BOOT-TIME EVIDENCE, kept raw for the report, because the decision
	 * below has come out "clear" on a part whose option byte reads set at
	 * run time (`bcm4-reads-clear-at-boot` in tools/linkgaps.py):
	 *
	 *   apb4enr_boot  RCC APB4 enables BEFORE this file turns the SYSCFG
	 *                 clock on, so the report shows whether it was off
	 *   ur1_boot      the whole option-byte mirror word, as read here
	 *   ur1_retry     read again 1 ms later, only when the first was clear
	 *   hsem4_boot    hardware semaphore 4. Zephyr's own start-up code
	 *                 (stm32h7_m4_wakeup) locks it only when ITS read of
	 *                 BCM4 came back set, so this records the earlier
	 *                 read's outcome without patching Zephyr
	 */
	apb4enr_boot = RCC->APB4ENR;
	hsem4_boot = HSEM->RLR[4];
	if (!bcm4_set()) {
		k_busy_wait(1000);
		ur1_retry = SYSCFG->UR1;
		/* The boot request for the second core. */
		RCC->GCR |= RCC_GCR_BOOT_C2;
		started_here = 1;
	}
	ur1_boot = ur1_first;

	why = "m4 started, channel not yet bound";
	open_rc = ipc_service_open_instance(ipc);
	if (open_rc != 0 && open_rc != -EALREADY) {
		why = "inter-core channel would not open";
		return;
	}
	register_rc = ipc_service_register_endpoint(ipc, &ep, &ep_cfg);
	if (register_rc < 0) {
		why = "inter-core endpoint would not register";
	}
}

int m4link_send(const uint8_t *data, size_t len)
{
	int rc;

	if (!bound) {
		return -ENOTCONN;
	}
	/* Past the far side's read buffer the message would never be read and
	 * would hold up everything after it: see CONFIG_PBUF_RX_READ_BUF_SIZE
	 * in m7/prj.conf. Refused here, where it can be counted. */
	if (len > CONFIG_PBUF_RX_READ_BUF_SIZE) {
		too_big_n++;
		return -EMSGSIZE;
	}
	rc = ipc_service_send(&ep, data, len);
	if (rc < 0) {
		send_errors_n++;
		return rc;
	}
	sent_n++;
	return 0;
}

const char *m4link_why_not(void)
{
	return bound ? NULL : why;
}

int m4link_report(char *out, size_t cap)
{
	int n = snprintk(out, cap,
	                 "m4_first_word 0x%08x\nm4_bcm4 %d\nm4_started_here %d\n"
	                 "m4_bound %d\nm4_open_rc %d\nm4_register_rc %d\n"
	                 "m4_sent %u\nm4_send_errors %u\nm4_too_big %u\n"
	                 "m4_received %u\n"
	                 "m4_received_bytes %u\nm4_why_not %s\n"
	                 "m4_ur1_boot 0x%08x\nm4_ur1_retry 0x%08x\n"
	                 "m4_apb4enr_boot 0x%08x\nm4_hsem4_boot 0x%08x\n"
	                 "m4_hsem4_now 0x%08x\n",
	                 (unsigned)first_word, bcm4_set(), started_here,
	                 bound, open_rc, register_rc, (unsigned)sent_n,
	                 (unsigned)send_errors_n, (unsigned)too_big_n,
	                 (unsigned)received_n,
	                 (unsigned)received_bytes,
	                 bound ? "-" : why,
	                 (unsigned)ur1_boot, (unsigned)ur1_retry,
	                 (unsigned)apb4enr_boot, (unsigned)hsem4_boot,
	                 (unsigned)HSEM->RLR[4]);

	return (n < 0 || (size_t)n >= cap) ? -1 : n;
}
