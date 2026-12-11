/*
 * transport_ipc - the M4's end of the inter-core channel.
 *
 * SPDX-License-Identifier: MIT
 *
 * The Cortex-M7 is the end of the host's byte pipe. It passes requests for
 * the verbs in shared/m4route.h across this channel, one whole frame per
 * message, and sends whatever comes back out on the pipe. So this file is
 * only the two hooks main.c already declares: bytes in, to the frame layer,
 * and bytes out, from the verb layer's replies.
 *
 * NOTHING HERE WAITS FOR THE M7. The channel binds when both cores have
 * opened it, in either order. A reply produced before it binds is counted and
 * dropped: the M7 only forwards requests once it is bound, so such a reply
 * would answer nobody.
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/ipc/ipc_service.h>

#include "m4route.h"
#include "linkframe.h"

/*
 * EACH CORE SENDS UP TO THE SHARED FRAME LIMIT AND RECEIVES INTO ITS OWN
 * BUFFER, so the buffer is checked against the shared limit, on both cores,
 * at build time. A buffer shrunk on one side fails that side's build, where
 * it used to jam the channel with nothing reported.
 */
BUILD_ASSERT(CONFIG_PBUF_RX_READ_BUF_SIZE >= LINKF_MAX_FRAME,
	     "the inter-core read buffer must hold the largest link frame");

void x8_transport_receive(const uint8_t *data, size_t len);

static const struct device *const ipc = DEVICE_DT_GET(DT_NODELABEL(ipc0));

static struct ipc_ept ep;
static volatile int bound;

uint32_t x8_ipc_sent;
uint32_t x8_ipc_send_errors;
uint32_t x8_ipc_unbound_drops;
uint32_t x8_ipc_too_big;
uint32_t x8_ipc_received;
int x8_ipc_open_rc;
int x8_ipc_register_rc;

static void on_bound(void *priv)
{
	ARG_UNUSED(priv);
	bound = 1;
}

static void on_received(const void *data, size_t len, void *priv)
{
	ARG_UNUSED(priv);
	x8_ipc_received++;
	x8_transport_receive((const uint8_t *)data, len);
}

static struct ipc_ept_cfg ep_cfg = {
	.name = M4_IPC_ENDPOINT,
	.cb = {
		.bound = on_bound,
		.received = on_received,
	},
};

/* Overrides the weak default in main.c, which drops everything. */
void x8_transport_send(const uint8_t *data, size_t len)
{
	if (!bound) {
		x8_ipc_unbound_drops++;
		return;
	}
	/* Past the shared frame limit, which the M7's read buffer is asserted
	 * to hold, a message would never be read and would hold up every reply
	 * after it - see m7/prj.conf. */
	if (len > LINKF_MAX_FRAME) {
		x8_ipc_too_big++;
		return;
	}
	if (ipc_service_send(&ep, data, len) < 0) {
		x8_ipc_send_errors++;
		return;
	}
	x8_ipc_sent++;
}

int x8_ipc_start(void)
{
	x8_ipc_open_rc = ipc_service_open_instance(ipc);
	if (x8_ipc_open_rc != 0 && x8_ipc_open_rc != -EALREADY) {
		return x8_ipc_open_rc;
	}
	x8_ipc_register_rc = ipc_service_register_endpoint(ipc, &ep, &ep_cfg);
	return (x8_ipc_register_rc < 0) ? x8_ipc_register_rc : 0;
}

int x8_ipc_bound(void)
{
	return bound;
}
