// SPDX-License-Identifier: MIT
/*
 * x8h7_h7 - the coprocessor's identity, peripheral 0x09.
 *
 *   /sys/kernel/x8h7_firmware/version   the firmware's version string
 *   /sys/kernel/x8h7_firmware/chip_uid  its 96-bit unique identifier, in hex
 *   /dev/x8h7_h7                        the vendor's ioctl interface
 *
 * The vendor's flashing script reads `version` to decide whether to reflash,
 * so its format is exactly the string the firmware returns.
 * See docs/notes/kernel/x8h7_host.md, "The identity module".
 */
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/kobject.h>
#include <linux/sysfs.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/uaccess.h>

#include "x8h7_core.h"
#include "x8h7_ioctl.h"

#define X8H7_H7_NAME        "x8h7_h7"
#define X8H7_H7_OP_VERSION  0x10
#define X8H7_H7_OP_UID      0x78
#define X8H7_H7_UID_BYTES   12
/* The coprocessor answers identity requests within a few exchanges. */
#define X8H7_H7_TIMEOUT     msecs_to_jiffies(1500)

/* Debug mode keeps the last few received superframes for read(). */
#define X8H7_H7_TAP_SLOTS   16
#define X8H7_H7_TAP_BYTES   4096
#define X8H7_H7_READ_WAIT   (2 * HZ)

struct x8h7_h7_frame {
	u16 len;
	u8  data[X8H7_H7_TAP_BYTES];
};

struct x8h7_h7 {
	dev_t                 devt;
	struct cdev           cdev;
	struct class         *class;
	struct device        *dev;
	struct kobject       *kobj;
	struct mutex          call_lock;   /* one request at a time */
	struct x8h7_reply     reply;
	u32                   mode;
	spinlock_t            tap_lock;
	wait_queue_head_t     tap_wait;
	unsigned int          tap_head, tap_count;
	struct x8h7_h7_frame *tap;         /* X8H7_H7_TAP_SLOTS of them */
};

static struct x8h7_h7 *x8h7_h7;

static void x8h7_h7_rx(void *ctx, const struct x8h7_subframe *sf)
{
	struct x8h7_h7 *h7 = ctx;

	x8h7_reply_offer(&h7->reply, sf);
}

/* Runs inside the exchange: copy and wake, oldest frame overwritten. */
static void x8h7_h7_tap(void *ctx, const u8 *frame, u16 len)
{
	struct x8h7_h7 *h7 = ctx;
	struct x8h7_h7_frame *f;
	unsigned long flags;

	spin_lock_irqsave(&h7->tap_lock, flags);
	f = &h7->tap[(h7->tap_head + h7->tap_count) % X8H7_H7_TAP_SLOTS];
	f->len = min_t(u16, len, X8H7_H7_TAP_BYTES);
	memcpy(f->data, frame, f->len);
	if (h7->tap_count < X8H7_H7_TAP_SLOTS)
		h7->tap_count++;
	else
		h7->tap_head = (h7->tap_head + 1) % X8H7_H7_TAP_SLOTS;
	spin_unlock_irqrestore(&h7->tap_lock, flags);
	wake_up_interruptible(&h7->tap_wait);
}

/* Ask, and wait for the answer carrying the same opcode. */
static int x8h7_h7_ask(struct x8h7_h7 *h7, u8 op, struct x8h7_subframe *out)
{
	int ret;

	mutex_lock(&h7->call_lock);
	ret = x8h7_call(&h7->reply, X8H7_PERIPH_H7, op, 0, NULL, op,
			X8H7_H7_TIMEOUT);
	if (!ret && !h7->reply.sf.size)
		ret = -EIO;
	if (!ret)
		memcpy(out, &h7->reply.sf, sizeof(*out));
	mutex_unlock(&h7->call_lock);
	return ret;
}

static ssize_t version_show(struct kobject *kobj, struct kobj_attribute *attr,
			    char *buf)
{
	struct x8h7_subframe *sf = kmalloc(sizeof(*sf), GFP_KERNEL);
	size_t n;
	int ret;

	if (!sf)
		return -ENOMEM;
	ret = x8h7_h7_ask(x8h7_h7, X8H7_H7_OP_VERSION, sf);
	if (ret) {
		kfree(sf);
		return ret;
	}
	/* The string as sent, up to its terminator if it carries one. */
	n = strnlen(sf->data, min_t(size_t, sf->size, PAGE_SIZE - 1));
	memcpy(buf, sf->data, n);
	buf[n] = '\0';
	kfree(sf);
	return n;
}

static ssize_t chip_uid_show(struct kobject *kobj, struct kobj_attribute *attr,
			     char *buf)
{
	struct x8h7_subframe *sf = kmalloc(sizeof(*sf), GFP_KERNEL);
	unsigned int i, n;
	int ret, len = 0;

	if (!sf)
		return -ENOMEM;
	ret = x8h7_h7_ask(x8h7_h7, X8H7_H7_OP_UID, sf);
	if (ret) {
		kfree(sf);
		return ret;
	}
	n = min_t(unsigned int, sf->size, X8H7_H7_UID_BYTES);
	for (i = 0; i < n; i++)
		len += sysfs_emit_at(buf, len, "%02X", sf->data[i]);
	kfree(sf);
	return len;
}

static struct kobj_attribute x8h7_h7_version_attr = __ATTR_RO(version);
static struct kobj_attribute x8h7_h7_uid_attr = __ATTR_RO(chip_uid);

static struct attribute *x8h7_h7_attrs[] = {
	&x8h7_h7_version_attr.attr,
	&x8h7_h7_uid_attr.attr,
	NULL,
};

static const struct attribute_group x8h7_h7_group = {
	.attrs = x8h7_h7_attrs,
};

/* Debug mode only: the next received superframe, header included. */
static ssize_t x8h7_h7_read(struct file *file, char __user *buf, size_t count,
			    loff_t *ppos)
{
	struct x8h7_h7 *h7 = x8h7_h7;
	struct x8h7_h7_frame *f;
	unsigned long flags;
	size_t n;
	long ret;
	u8 *copy;

	if (!(h7->mode & X8H7_MODE_DEBUG))
		return -EPERM;
	ret = wait_event_interruptible_timeout(h7->tap_wait,
					       READ_ONCE(h7->tap_count),
					       X8H7_H7_READ_WAIT);
	if (ret < 0)
		return ret;
	if (!ret)
		return -ETIMEDOUT;

	copy = kmalloc(X8H7_H7_TAP_BYTES, GFP_KERNEL);
	if (!copy)
		return -ENOMEM;
	spin_lock_irqsave(&h7->tap_lock, flags);
	f = &h7->tap[h7->tap_head];
	n = min_t(size_t, count, f->len);
	memcpy(copy, f->data, n);
	h7->tap_head = (h7->tap_head + 1) % X8H7_H7_TAP_SLOTS;
	h7->tap_count--;
	spin_unlock_irqrestore(&h7->tap_lock, flags);

	ret = copy_to_user(buf, copy, n) ? -EFAULT : (long)n;
	kfree(copy);
	return ret;
}

static long x8h7_h7_ioctl(struct file *file, unsigned int cmd,
			  unsigned long arg)
{
	struct x8h7_h7 *h7 = x8h7_h7;
	void __user *uarg = (void __user *)arg;
	struct x8h7_ioc_pkt *pkt;
	long ret = 0;
	u32 mode;

	switch (cmd) {
	case X8H7_IOCTL_MODE_SET:
		if (get_user(mode, (u32 __user *)uarg))
			return -EFAULT;
		h7->mode = mode;
		return x8h7_tap((mode & X8H7_MODE_DEBUG) ? x8h7_h7_tap : NULL,
				h7);
	case X8H7_IOCTL_MODE_GET:
		return put_user(h7->mode, (u32 __user *)uarg);
	case X8H7_IOCTL_FW_VER:
	case X8H7_IOCTL_PKT_SYNC_SEND:
		break;
	default:
		return -ENOTTY;
	}

	pkt = kzalloc(sizeof(*pkt), GFP_KERNEL);
	if (!pkt)
		return -ENOMEM;
	if (cmd == X8H7_IOCTL_FW_VER) {
		struct x8h7_subframe *sf = (struct x8h7_subframe *)pkt;

		BUILD_BUG_ON(sizeof(*sf) != sizeof(*pkt));
		ret = x8h7_h7_ask(h7, X8H7_H7_OP_VERSION, sf);
		if (!ret && copy_to_user(uarg, pkt, sizeof(*pkt)))
			ret = -EFAULT;
	} else {
		if (copy_from_user(pkt, uarg, sizeof(*pkt)))
			ret = -EFAULT;
		else if (pkt->size > sizeof(pkt->data))
			ret = -EINVAL;
		else
			ret = x8h7_send(pkt->peripheral, pkt->opcode,
					pkt->size, pkt->data);
	}
	kfree(pkt);
	return ret;
}

static const struct file_operations x8h7_h7_fops = {
	.owner          = THIS_MODULE,
	.read           = x8h7_h7_read,
	.unlocked_ioctl = x8h7_h7_ioctl,
	.llseek         = no_llseek,
};

static int x8h7_h7_probe(struct platform_device *pdev)
{
	struct x8h7_h7 *h7;
	int ret;

	h7 = devm_kzalloc(&pdev->dev, sizeof(*h7), GFP_KERNEL);
	if (!h7)
		return -ENOMEM;
	h7->tap = devm_kcalloc(&pdev->dev, X8H7_H7_TAP_SLOTS, sizeof(*h7->tap),
			       GFP_KERNEL);
	if (!h7->tap)
		return -ENOMEM;
	mutex_init(&h7->call_lock);
	x8h7_reply_init(&h7->reply);
	spin_lock_init(&h7->tap_lock);
	init_waitqueue_head(&h7->tap_wait);

	ret = alloc_chrdev_region(&h7->devt, 0, 1, X8H7_H7_NAME);
	if (ret)
		return ret;
	h7->class = class_create(THIS_MODULE, X8H7_H7_NAME);
	if (IS_ERR(h7->class)) {
		ret = PTR_ERR(h7->class);
		goto err_region;
	}
	cdev_init(&h7->cdev, &x8h7_h7_fops);
	h7->cdev.owner = THIS_MODULE;
	ret = cdev_add(&h7->cdev, h7->devt, 1);
	if (ret)
		goto err_class;
	h7->dev = device_create(h7->class, &pdev->dev, h7->devt, NULL,
				X8H7_H7_NAME);
	if (IS_ERR(h7->dev)) {
		ret = PTR_ERR(h7->dev);
		goto err_cdev;
	}

	x8h7_h7 = h7;
	platform_set_drvdata(pdev, h7);
	ret = x8h7_attach(X8H7_PERIPH_H7, x8h7_h7_rx, h7);
	if (ret)
		goto err_dev;

	h7->kobj = kobject_create_and_add("x8h7_firmware", kernel_kobj);
	if (!h7->kobj) {
		ret = -ENOMEM;
		goto err_attach;
	}
	ret = sysfs_create_group(h7->kobj, &x8h7_h7_group);
	if (ret)
		goto err_kobj;
	return 0;

err_kobj:
	kobject_put(h7->kobj);
err_attach:
	x8h7_attach(X8H7_PERIPH_H7, NULL, NULL);
err_dev:
	x8h7_h7 = NULL;
	device_destroy(h7->class, h7->devt);
err_cdev:
	cdev_del(&h7->cdev);
err_class:
	class_destroy(h7->class);
err_region:
	unregister_chrdev_region(h7->devt, 1);
	return ret;
}

static int x8h7_h7_remove(struct platform_device *pdev)
{
	struct x8h7_h7 *h7 = platform_get_drvdata(pdev);

	sysfs_remove_group(h7->kobj, &x8h7_h7_group);
	kobject_put(h7->kobj);
	x8h7_tap(NULL, NULL);
	x8h7_attach(X8H7_PERIPH_H7, NULL, NULL);
	device_destroy(h7->class, h7->devt);
	cdev_del(&h7->cdev);
	class_destroy(h7->class);
	unregister_chrdev_region(h7->devt, 1);
	x8h7_h7 = NULL;
	return 0;
}

static const struct of_device_id x8h7_h7_of_match[] = {
	{ .compatible = "portenta,x8h7_h7" },
	{ }
};
MODULE_DEVICE_TABLE(of, x8h7_h7_of_match);

static struct platform_driver x8h7_h7_driver = {
	.driver = {
		.name           = X8H7_H7_NAME,
		.of_match_table = x8h7_h7_of_match,
	},
	.probe  = x8h7_h7_probe,
	.remove = x8h7_h7_remove,
};
module_platform_driver(x8h7_h7_driver);

MODULE_DESCRIPTION("Portenta X8 STM32H747 firmware identity");
MODULE_LICENSE("Dual MIT/GPL");
MODULE_VERSION(X8H7_HOST_VERSION);
