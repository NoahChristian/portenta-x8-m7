// SPDX-License-Identifier: MIT
/*
 * x8h7_can - the coprocessor's two controller area network (CAN)
 * controllers, FDCAN1 and FDCAN2, as the network devices can0 and can1.
 *
 * One driver, two instances. The device-tree node's unit address picks the
 * controller: can@1 is FDCAN1 (peripheral 0x03, named can0), can@2 is FDCAN2
 * (0x04, can1). Classic CAN only: the coprocessor carries at most 8 data
 * bytes a frame. No request on this peripheral is answered; frames and
 * status arrive unsolicited.
 * See docs/notes/kernel/x8h7_host.md, "The CAN module".
 */
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/netdevice.h>
#include <linux/workqueue.h>
#include <linux/spinlock.h>
#include <linux/mutex.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <linux/can/dev.h>
#include <linux/can/skb.h>
#include <linux/can/error.h>
#include <asm/unaligned.h>

#include "x8h7_core.h"

#define XCAN_NAME           "x8h7_can"
#define XCAN_CLOCK_HZ       100000000u  /* without clock-frequency in the tree */

/* Opcodes, as m7/src/p_can.c serves them. */
#define XCAN_OP_FRAME       0x01  /* a frame, either direction */
#define XCAN_OP_START       0x10  /* stop, set timing, start */
#define XCAN_OP_HALT        0x11  /* stop */
#define XCAN_OP_STATUS      0x40  /* event byte, error byte; to the host */
#define XCAN_OP_FILTER      0x50  /* index, identifier, mask */

/* Status event byte. */
#define XCAN_EV_SENT        0x01  /* the frame in flight is on the bus */
#define XCAN_EV_FAULT       0x04  /* the error byte is meaningful */

/* Status error byte. */
#define XCAN_EF_RX_LOST     0x01  /* a received frame never reached us */
#define XCAN_EF_BUS_OFF     0x02  /* bus-off, or the frame could not go */
#define XCAN_EF_TX_PASSIVE  0x04
#define XCAN_EF_RX_PASSIVE  0x08
#define XCAN_EF_TX_WARN     0x10
#define XCAN_EF_RX_WARN     0x20
#define XCAN_EF_WARN        0x40
#define XCAN_EF_TX_REFUSED  0x80  /* controller's transmit queue was full */
#define XCAN_EF_STATE       (XCAN_EF_BUS_OFF | XCAN_EF_TX_PASSIVE | \
			     XCAN_EF_RX_PASSIVE | XCAN_EF_TX_WARN | \
			     XCAN_EF_RX_WARN | XCAN_EF_WARN)

/* Frame subframe: identifier (le32), length (u8), then the data. */
#define XCAN_FRAME_HDR_BYTES 5u
#define XCAN_FRAME_MAX_BYTES (XCAN_FRAME_HDR_BYTES + CAN_MAX_DLEN)
#define XCAN_TIMING_BYTES    16u
#define XCAN_FILTER_BYTES    12u

/* Filter indexes the coprocessor accepts, standard then extended. */
#define XCAN_STD_SLOTS      128u
#define XCAN_EXT_SLOTS      64u

struct xcan_slot {
	u32  id;
	u32  mask;
	bool set;
};

struct xcan {
	struct can_priv          can;   /* first: the CAN core reads it there */
	struct net_device       *net;
	u8                       periph;
	struct workqueue_struct *wq;
	struct work_struct       tx_work;
	spinlock_t               tx_lock;
	bool                     tx_busy;   /* a frame holds echo slot 0 */
	u8                       tx_wire[XCAN_FRAME_MAX_BYTES];
	u16                      tx_bytes;
	struct mutex             flt_lock;
	struct xcan_slot         std[XCAN_STD_SLOTS];
	struct xcan_slot         ext[XCAN_EXT_SLOTS];
};

/* The FDCAN's nominal-rate field widths. */
static const struct can_bittiming_const xcan_timing_limits = {
	.name      = XCAN_NAME,
	.tseg1_min = 1,
	.tseg1_max = 256,
	.tseg2_min = 1,
	.tseg2_max = 128,
	.sjw_max   = 128,
	.brp_min   = 1,
	.brp_max   = 512,
	.brp_inc   = 1,
};

/*
 * Stop, time and start the controller. The coprocessor applies tseg1 and
 * tseg2 as sent, with no propagation segment of its own, so tseg1 carries
 * propagation plus phase 1: the sample point is the one Linux reports.
 */
static int xcan_begin(struct xcan *xc)
{
	const struct can_bittiming *bt = &xc->can.bittiming;
	u8 msg[XCAN_TIMING_BYTES];

	put_unaligned_le32(bt->brp, &msg[0]);
	put_unaligned_le32(bt->prop_seg + bt->phase_seg1, &msg[4]);
	put_unaligned_le32(bt->phase_seg2, &msg[8]);
	put_unaligned_le32(bt->sjw, &msg[12]);
	return x8h7_send(xc->periph, XCAN_OP_START, sizeof(msg), msg);
}

/*
 * End the frame in flight: echo it up if it reached the bus, drop it if it
 * did not. Whoever clears tx_busy owns the echo slot, so a status and a
 * failed send cannot both settle one frame. The queue stays stopped until
 * the slot is empty, so the next frame never lands in it early.
 */
static void xcan_settle(struct xcan *xc, bool sent, bool wake)
{
	struct net_device *net = xc->net;
	unsigned int len;
	bool was;

	spin_lock_bh(&xc->tx_lock);
	was = xc->tx_busy;
	xc->tx_busy = false;
	spin_unlock_bh(&xc->tx_lock);
	if (!was)
		return;

	if (sent) {
		len = can_get_echo_skb(net, 0, NULL);
		net->stats.tx_packets++;
		net->stats.tx_bytes += len;
	} else {
		can_free_echo_skb(net, 0, NULL);
		net->stats.tx_errors++;
	}
	if (wake)
		netif_wake_queue(net);
}

static void xcan_rx_frame(struct xcan *xc, const struct x8h7_subframe *sf)
{
	struct net_device *net = xc->net;
	struct can_frame *cf;
	struct sk_buff *skb;
	u32 id;
	u8 len;

	if (sf->size < XCAN_FRAME_HDR_BYTES)
		goto bad;
	id = get_unaligned_le32(&sf->data[0]);
	len = sf->data[4];
	if (len > CAN_MAX_DLEN || sf->size < XCAN_FRAME_HDR_BYTES + len)
		goto bad;

	skb = alloc_can_skb(net, &cf);
	if (!skb) {
		net->stats.rx_dropped++;
		return;
	}
	/* Bit 31 extended and bit 30 remote, the same bits as Linux uses. */
	if (id & CAN_EFF_FLAG)
		cf->can_id = CAN_EFF_FLAG | (id & CAN_EFF_MASK);
	else
		cf->can_id = id & CAN_SFF_MASK;
	cf->len = len;
	if (id & CAN_RTR_FLAG) {
		cf->can_id |= CAN_RTR_FLAG;
	} else {
		memcpy(cf->data, &sf->data[XCAN_FRAME_HDR_BYTES], len);
		net->stats.rx_bytes += len;
	}
	net->stats.rx_packets++;
	netif_rx(skb);
	return;

bad:
	net->stats.rx_errors++;
	net->stats.rx_length_errors++;
}

static enum can_state xcan_tx_state(u8 ef)
{
	if (ef & XCAN_EF_BUS_OFF)
		return CAN_STATE_BUS_OFF;
	if (ef & XCAN_EF_TX_PASSIVE)
		return CAN_STATE_ERROR_PASSIVE;
	if (ef & XCAN_EF_TX_WARN)
		return CAN_STATE_ERROR_WARNING;
	/* Warning with neither side named: charge it to transmit. */
	if ((ef & XCAN_EF_WARN) && !(ef & XCAN_EF_RX_WARN))
		return CAN_STATE_ERROR_WARNING;
	return CAN_STATE_ERROR_ACTIVE;
}

static enum can_state xcan_rx_state(u8 ef)
{
	if (ef & XCAN_EF_RX_PASSIVE)
		return CAN_STATE_ERROR_PASSIVE;
	if (ef & XCAN_EF_RX_WARN)
		return CAN_STATE_ERROR_WARNING;
	return CAN_STATE_ERROR_ACTIVE;
}

/*
 * A fault status. The coprocessor sends one for a state change, for a lost
 * received frame, and for a frame that failed to send; an error byte with
 * bus-off, transmit-refused or nothing at all set is the last kind, so it
 * ends the frame in flight. Passive and warning alone do not: the controller
 * is still retrying that frame.
 */
static void xcan_rx_fault(struct xcan *xc, u8 ef)
{
	struct net_device *net = xc->net;
	enum can_state tx_st, rx_st;
	struct can_frame *cf;
	struct sk_buff *skb;

	skb = alloc_can_err_skb(net, &cf);   /* cf is NULL when skb is */

	if (ef & XCAN_EF_RX_LOST) {
		net->stats.rx_errors++;
		net->stats.rx_over_errors++;
		if (cf) {
			cf->can_id |= CAN_ERR_CRTL;
			cf->data[1] |= CAN_ERR_CRTL_RX_OVERFLOW;
		}
	}
	if ((ef & XCAN_EF_TX_REFUSED) && cf) {
		cf->can_id |= CAN_ERR_CRTL;
		cf->data[1] |= CAN_ERR_CRTL_TX_OVERFLOW;
	}

	if (ef & XCAN_EF_STATE) {
		tx_st = xcan_tx_state(ef);
		rx_st = xcan_rx_state(ef);
		if (max(tx_st, rx_st) != xc->can.state) {
			can_change_state(net, cf, tx_st, rx_st);
			if (tx_st == CAN_STATE_BUS_OFF) {
				netif_stop_queue(net);
				can_bus_off(net);
			}
		}
	}

	if (!ef || (ef & (XCAN_EF_BUS_OFF | XCAN_EF_TX_REFUSED)))
		xcan_settle(xc, false, !(ef & XCAN_EF_BUS_OFF));

	if (!skb)
		return;
	if (cf->can_id == CAN_ERR_FLAG)
		kfree_skb(skb);     /* nothing to say */
	else
		netif_rx(skb);
}

/* The receiver. Runs under the link lock: it must not send. */
static void xcan_rx(void *ctx, const struct x8h7_subframe *sf)
{
	struct xcan *xc = ctx;

	switch (sf->opcode) {
	case XCAN_OP_FRAME:
		xcan_rx_frame(xc, sf);
		break;
	case XCAN_OP_STATUS:
		if (sf->size < 2)
			break;
		if (sf->data[0] & XCAN_EV_FAULT)
			xcan_rx_fault(xc, sf->data[1]);
		if (sf->data[0] & XCAN_EV_SENT)
			xcan_settle(xc, true, true);
		break;
	default:
		break;
	}
}

/* Sends the frame start_xmit staged. Process context: x8h7_send sleeps. */
static void xcan_tx_work(struct work_struct *work)
{
	struct xcan *xc = container_of(work, struct xcan, tx_work);
	int ret;

	ret = x8h7_send(xc->periph, XCAN_OP_FRAME, xc->tx_bytes, xc->tx_wire);
	if (ret) {
		netdev_warn_once(xc->net, "frame not sent: %d\n", ret);
		xcan_settle(xc, false, true);
	}
}

/*
 * Softirq context: stage the frame and hand it to the work item. One frame
 * is in flight at a time, because the coprocessor's "sent" status does not
 * say which frame it is for.
 */
static netdev_tx_t xcan_start_xmit(struct sk_buff *skb, struct net_device *net)
{
	struct xcan *xc = netdev_priv(net);
	const struct can_frame *cf = (const struct can_frame *)skb->data;
	u32 id;

	if (can_dropped_invalid_skb(net, skb))
		return NETDEV_TX_OK;

	spin_lock_bh(&xc->tx_lock);
	if (xc->tx_busy) {
		spin_unlock_bh(&xc->tx_lock);
		netif_stop_queue(net);
		return NETDEV_TX_BUSY;
	}
	xc->tx_busy = true;
	spin_unlock_bh(&xc->tx_lock);
	netif_stop_queue(net);

	if (cf->can_id & CAN_EFF_FLAG)
		id = CAN_EFF_FLAG | (cf->can_id & CAN_EFF_MASK);
	else
		id = cf->can_id & CAN_SFF_MASK;
	id |= cf->can_id & CAN_RTR_FLAG;
	put_unaligned_le32(id, &xc->tx_wire[0]);
	xc->tx_wire[4] = cf->len;
	memcpy(&xc->tx_wire[XCAN_FRAME_HDR_BYTES], cf->data, cf->len);
	xc->tx_bytes = XCAN_FRAME_HDR_BYTES + cf->len;

	can_put_echo_skb(skb, net, 0, 0);
	queue_work(xc->wq, &xc->tx_work);
	return NETDEV_TX_OK;
}

static int xcan_open(struct net_device *net)
{
	struct xcan *xc = netdev_priv(net);
	int ret;

	ret = open_candev(net);
	if (ret)
		return ret;

	xc->tx_busy = false;
	xc->can.state = CAN_STATE_ERROR_ACTIVE;
	x8h7_attach(xc->periph, xcan_rx, xc);
	ret = xcan_begin(xc);
	if (ret) {
		netdev_err(net, "controller did not start: %d\n", ret);
		x8h7_attach(xc->periph, NULL, NULL);
		xc->can.state = CAN_STATE_STOPPED;
		close_candev(net);
		return ret;
	}
	netif_start_queue(net);
	return 0;
}

/*
 * The receiver goes first, so nothing settles or wakes the queue while it
 * is torn down; close_candev then waits out a restart in progress, so no
 * start can follow the halt.
 */
static int xcan_stop(struct net_device *net)
{
	struct xcan *xc = netdev_priv(net);
	int ret;

	netif_stop_queue(net);
	x8h7_attach(xc->periph, NULL, NULL);
	cancel_work_sync(&xc->tx_work);
	close_candev(net);
	xc->tx_busy = false;
	ret = x8h7_send(xc->periph, XCAN_OP_HALT, 0, NULL);
	if (ret)
		netdev_warn(net, "controller not halted: %d\n", ret);
	xc->can.state = CAN_STATE_STOPPED;
	return 0;
}

/*
 * Restart after bus-off, from the core's restart work or from netlink, both
 * process context. The core has already flushed the echo slot; a start
 * re-times the controller, which takes it out of bus-off.
 */
static int xcan_set_mode(struct net_device *net, enum can_mode mode)
{
	struct xcan *xc = netdev_priv(net);
	int ret;

	if (mode != CAN_MODE_START)
		return -EOPNOTSUPP;

	cancel_work_sync(&xc->tx_work);
	spin_lock_bh(&xc->tx_lock);
	xc->tx_busy = false;
	spin_unlock_bh(&xc->tx_lock);
	ret = xcan_begin(xc);
	if (ret)
		return ret;
	xc->can.state = CAN_STATE_ERROR_ACTIVE;
	netif_wake_queue(net);
	return 0;
}

static const struct net_device_ops xcan_netdev_ops = {
	.ndo_open       = xcan_open,
	.ndo_stop       = xcan_stop,
	.ndo_start_xmit = xcan_start_xmit,
};

/*
 * Filters, under /sys/class/net/canN/x8h7can/: write "index id mask" in
 * hexadecimal; read back every index this host has written. A write that
 * did not reach the coprocessor fails and leaves the table as it was.
 */
static ssize_t xcan_filter_store(struct device *dev, const char *buf,
				 size_t count, bool ext)
{
	struct xcan *xc = netdev_priv(to_net_dev(dev));
	u32 limit = ext ? XCAN_EXT_SLOTS : XCAN_STD_SLOTS;
	u32 width = ext ? CAN_EFF_MASK : CAN_SFF_MASK;
	struct xcan_slot *slot;
	u8 msg[XCAN_FILTER_BYTES];
	u32 idx, id, mask;
	int ret;

	if (sscanf(buf, "%x %x %x", &idx, &id, &mask) != 3)
		return -EINVAL;
	if (idx >= limit || (id & ~width) || (mask & ~width))
		return -EINVAL;

	put_unaligned_le32(idx, &msg[0]);
	put_unaligned_le32(ext ? (id | CAN_EFF_FLAG) : id, &msg[4]);
	put_unaligned_le32(mask, &msg[8]);

	mutex_lock(&xc->flt_lock);
	ret = x8h7_send(xc->periph, XCAN_OP_FILTER, sizeof(msg), msg);
	if (!ret) {
		slot = ext ? &xc->ext[idx] : &xc->std[idx];
		slot->id = id;
		slot->mask = mask;
		slot->set = true;
	}
	mutex_unlock(&xc->flt_lock);
	return ret ? ret : count;
}

static ssize_t xcan_filter_show(struct device *dev, char *buf, bool ext)
{
	struct xcan *xc = netdev_priv(to_net_dev(dev));
	const struct xcan_slot *table = ext ? xc->ext : xc->std;
	u32 limit = ext ? XCAN_EXT_SLOTS : XCAN_STD_SLOTS;
	int len = 0;
	u32 i;

	mutex_lock(&xc->flt_lock);
	for (i = 0; i < limit; i++)
		if (table[i].set)
			len += sysfs_emit_at(buf, len, "%02X %08X %08X\n", i,
					     table[i].id, table[i].mask);
	mutex_unlock(&xc->flt_lock);
	return len;
}

static ssize_t std_flt_show(struct device *dev, struct device_attribute *attr,
			    char *buf)
{
	return xcan_filter_show(dev, buf, false);
}

static ssize_t std_flt_store(struct device *dev, struct device_attribute *attr,
			     const char *buf, size_t count)
{
	return xcan_filter_store(dev, buf, count, false);
}

static ssize_t ext_flt_show(struct device *dev, struct device_attribute *attr,
			    char *buf)
{
	return xcan_filter_show(dev, buf, true);
}

static ssize_t ext_flt_store(struct device *dev, struct device_attribute *attr,
			     const char *buf, size_t count)
{
	return xcan_filter_store(dev, buf, count, true);
}

static const char *xcan_state_name(enum can_state s)
{
	switch (s) {
	case CAN_STATE_ERROR_ACTIVE:  return "error active";
	case CAN_STATE_ERROR_WARNING: return "error warning";
	case CAN_STATE_ERROR_PASSIVE: return "error passive";
	case CAN_STATE_BUS_OFF:       return "bus off";
	case CAN_STATE_STOPPED:       return "stopped";
	case CAN_STATE_SLEEPING:      return "sleeping";
	default:                      return "unknown";
	}
}

static ssize_t status_show(struct device *dev, struct device_attribute *attr,
			   char *buf)
{
	struct net_device *net = to_net_dev(dev);
	struct xcan *xc = netdev_priv(net);

	return sysfs_emit(buf,
			  "status         %d %s\n"
			  "error warning  %u\n"
			  "error passive  %u\n"
			  "bus off        %u\n"
			  "tx packets     %lu\n"
			  "tx bytes       %lu\n"
			  "tx errors      %lu\n"
			  "rx packets     %lu\n"
			  "rx bytes       %lu\n"
			  "rx over_errors %lu\n"
			  "rx errors      %lu\n"
			  "rx dropped     %lu\n",
			  xc->can.state, xcan_state_name(xc->can.state),
			  xc->can.can_stats.error_warning,
			  xc->can.can_stats.error_passive,
			  xc->can.can_stats.bus_off,
			  net->stats.tx_packets, net->stats.tx_bytes,
			  net->stats.tx_errors,
			  net->stats.rx_packets, net->stats.rx_bytes,
			  net->stats.rx_over_errors, net->stats.rx_errors,
			  net->stats.rx_dropped);
}

static DEVICE_ATTR_RW(std_flt);
static DEVICE_ATTR_RW(ext_flt);
static DEVICE_ATTR_RO(status);

static struct attribute *xcan_attrs[] = {
	&dev_attr_std_flt.attr,
	&dev_attr_ext_flt.attr,
	&dev_attr_status.attr,
	NULL,
};

static const struct attribute_group xcan_group = {
	.name  = "x8h7can",
	.attrs = xcan_attrs,
};

/* The unit address of can@1 or can@2, from the node's own name. */
static int xcan_unit(struct device_node *np, unsigned int *unit)
{
	const char *at = strrchr(np->full_name, '@');

	if (!at || kstrtouint(at + 1, 16, unit))
		return -EINVAL;
	return (*unit == 1 || *unit == 2) ? 0 : -EINVAL;
}

static int xcan_probe(struct platform_device *pdev)
{
	struct device_node *np = pdev->dev.of_node;
	u32 clock_hz = XCAN_CLOCK_HZ;
	struct net_device *net;
	struct xcan *xc;
	unsigned int unit;
	int ret;

	if (!np || xcan_unit(np, &unit)) {
		dev_err(&pdev->dev, "node is not can@1 or can@2\n");
		return -EINVAL;
	}
	of_property_read_u32(np, "clock-frequency", &clock_hz);

	net = alloc_candev(sizeof(*xc), 1);
	if (!net)
		return -ENOMEM;
	/* Named from the unit, so the name and controller agree whatever
	 * order the two instances probe in. */
	snprintf(net->name, IFNAMSIZ, "can%u", unit - 1);
	net->netdev_ops = &xcan_netdev_ops;
	net->flags |= IFF_ECHO;
	net->sysfs_groups[0] = &xcan_group;

	xc = netdev_priv(net);
	xc->net = net;
	xc->periph = unit == 1 ? X8H7_PERIPH_FDCAN1 : X8H7_PERIPH_FDCAN2;
	xc->can.clock.freq = clock_hz;
	xc->can.bittiming_const = &xcan_timing_limits;
	xc->can.do_set_mode = xcan_set_mode;
	xc->can.ctrlmode_supported = 0;
	spin_lock_init(&xc->tx_lock);
	mutex_init(&xc->flt_lock);
	INIT_WORK(&xc->tx_work, xcan_tx_work);

	xc->wq = alloc_ordered_workqueue("x8h7_can%u", WQ_MEM_RECLAIM,
					 unit - 1);
	if (!xc->wq) {
		ret = -ENOMEM;
		goto err_net;
	}

	SET_NETDEV_DEV(net, &pdev->dev);
	platform_set_drvdata(pdev, xc);
	ret = register_candev(net);
	if (ret) {
		dev_err(&pdev->dev, "%s not registered: %d\n", net->name, ret);
		goto err_wq;
	}
	return 0;

err_wq:
	destroy_workqueue(xc->wq);
err_net:
	free_candev(net);
	return ret;
}

/* Undoes the probe. Unregistering closes an open interface first, which
 * halts the controller and detaches the receiver, and removes the sysfs
 * group. */
static int xcan_remove(struct platform_device *pdev)
{
	struct xcan *xc = platform_get_drvdata(pdev);
	struct net_device *net = xc->net;

	unregister_candev(net);
	destroy_workqueue(xc->wq);
	free_candev(net);
	return 0;
}

static const struct of_device_id xcan_of_match[] = {
	{ .compatible = "portenta,x8h7_can" },
	{ }
};
MODULE_DEVICE_TABLE(of, xcan_of_match);

static struct platform_driver xcan_driver = {
	.driver = {
		.name           = XCAN_NAME,
		.of_match_table = xcan_of_match,
	},
	.probe  = xcan_probe,
	.remove = xcan_remove,
};
module_platform_driver(xcan_driver);

MODULE_DESCRIPTION("Portenta X8 CAN controllers on the STM32H747");
MODULE_LICENSE("Dual MIT/GPL");
MODULE_VERSION(X8H7_HOST_VERSION);
