// SPDX-License-Identifier: MIT
/*
 * x8h7_ui - the byte pipe, /dev/x8h7_ui.
 *
 * Writes are cut into subframes of peripheral 0x0A, opcode 0x01, packed as
 * many to an exchange as fit. Received data lands in a queue sized for
 * several of the largest exchanges; what does not fit is counted, never
 * blocked on, because the receiver runs inside the exchange.
 * See docs/notes/kernel/x8h7_host.md, "The byte pipe".
 */
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/kfifo.h>
#include <linux/log2.h>
#include <linux/mm.h>
#include <linux/mutex.h>
#include <linux/poll.h>
#include <linux/slab.h>
#include <linux/uaccess.h>

#include "x8h7_core.h"

#define X8H7_UI_NAME        "x8h7_ui"
#define X8H7_UI_OP_DATA     0x01
/* The most one write takes: one exchange's region at the ceiling. */
#define X8H7_UI_WRITE_MAX   65532u
#define X8H7_UI_DEPTH_MAX   64u

static unsigned int ui_rx_depth = 4;
module_param(ui_rx_depth, uint, 0444);
MODULE_PARM_DESC(ui_rx_depth,
	"largest exchanges the receive queue holds, clamped to 1..64");

static unsigned long ui_rx_bytes;
module_param(ui_rx_bytes, ulong, 0444);
MODULE_PARM_DESC(ui_rx_bytes, "bytes the receive queue holds");

static unsigned long ui_rx_dropped;
module_param(ui_rx_dropped, ulong, 0444);
MODULE_PARM_DESC(ui_rx_dropped,
	"received bytes discarded because the queue was full");

struct x8h7_ui {
	dev_t             devt;
	struct cdev       cdev;
	struct class     *class;
	struct device    *dev;
	struct kfifo      rx;
	void             *rx_buf;
	struct mutex      read_lock;
	struct mutex      write_lock;
	wait_queue_head_t rx_wait;
};

static struct x8h7_ui *x8h7_ui;

/* One producer (this, under the link lock) and one consumer (read, under
 * read_lock), which is what kfifo needs without a lock of its own. */
static void x8h7_ui_rx(void *ctx, const struct x8h7_subframe *sf)
{
	struct x8h7_ui *ui = ctx;
	unsigned int took;

	if (sf->opcode != X8H7_UI_OP_DATA)
		return;
	took = kfifo_in(&ui->rx, sf->data, sf->size);
	if (took < sf->size)
		ui_rx_dropped += sf->size - took;
	wake_up_interruptible(&ui->rx_wait);
}

static ssize_t x8h7_ui_read(struct file *file, char __user *buf, size_t count,
			    loff_t *ppos)
{
	struct x8h7_ui *ui = x8h7_ui;
	unsigned int copied;
	int ret;

	if (!count)
		return 0;
	if (kfifo_is_empty(&ui->rx)) {
		if (file->f_flags & O_NONBLOCK)
			return -EAGAIN;
		ret = wait_event_interruptible(ui->rx_wait,
					       !kfifo_is_empty(&ui->rx));
		if (ret)
			return ret;
	}
	if (mutex_lock_interruptible(&ui->read_lock))
		return -ERESTARTSYS;
	ret = kfifo_to_user(&ui->rx, buf, count, &copied);
	mutex_unlock(&ui->read_lock);
	return ret ? ret : copied;
}

static ssize_t x8h7_ui_write(struct file *file, const char __user *buf,
			     size_t count, loff_t *ppos)
{
	size_t len = min_t(size_t, count, X8H7_UI_WRITE_MAX);
	size_t off = 0;
	bool queued = false;
	u8 *data;
	int ret = 0;

	if (!len)
		return 0;
	data = kvmalloc(len, GFP_KERNEL);
	if (!data)
		return -ENOMEM;
	if (copy_from_user(data, buf, len)) {
		kvfree(data);
		return -EFAULT;
	}

	/* One writer at a time, so two writes' chunks never interleave. */
	mutex_lock(&x8h7_ui->write_lock);
	while (off < len) {
		size_t chunk = min_t(size_t, len - off, X8H7_SUBFRAME_MAX);

		ret = x8h7_queue(X8H7_PERIPH_UI, X8H7_UI_OP_DATA, chunk,
				 data + off);
		if (ret == -ENOMEM && queued) {
			/* The exchange is full: send it and start the next. */
			ret = x8h7_flush();
			if (ret)
				break;
			queued = false;
			continue;
		}
		if (ret == -ENOMEM)
			ret = -EMSGSIZE;   /* too big for an empty exchange */
		if (ret)
			break;
		off += chunk;
		queued = true;
	}
	if (!ret && queued)
		ret = x8h7_flush();
	mutex_unlock(&x8h7_ui->write_lock);
	kvfree(data);
	return ret ? ret : len;
}

static __poll_t x8h7_ui_poll(struct file *file, poll_table *wait)
{
	struct x8h7_ui *ui = x8h7_ui;

	poll_wait(file, &ui->rx_wait, wait);
	return (kfifo_is_empty(&ui->rx) ? 0 : EPOLLIN | EPOLLRDNORM) |
	       EPOLLOUT | EPOLLWRNORM;
}

static const struct file_operations x8h7_ui_fops = {
	.owner  = THIS_MODULE,
	.read   = x8h7_ui_read,
	.write  = x8h7_ui_write,
	.poll   = x8h7_ui_poll,
	.llseek = no_llseek,
};

static int x8h7_ui_probe(struct platform_device *pdev)
{
	struct x8h7_ui *ui;
	unsigned int depth = clamp(ui_rx_depth, 1u, X8H7_UI_DEPTH_MAX);
	size_t size = roundup_pow_of_two((size_t)depth * X8H7_UI_WRITE_MAX);
	int ret;

	ui = devm_kzalloc(&pdev->dev, sizeof(*ui), GFP_KERNEL);
	if (!ui)
		return -ENOMEM;
	ui->rx_buf = kvmalloc(size, GFP_KERNEL);
	if (!ui->rx_buf)
		return -ENOMEM;
	kfifo_init(&ui->rx, ui->rx_buf, size);
	ui_rx_bytes = size;
	mutex_init(&ui->read_lock);
	mutex_init(&ui->write_lock);
	init_waitqueue_head(&ui->rx_wait);

	ret = alloc_chrdev_region(&ui->devt, 0, 1, X8H7_UI_NAME);
	if (ret)
		goto err_buf;
	ui->class = class_create(THIS_MODULE, X8H7_UI_NAME);
	if (IS_ERR(ui->class)) {
		ret = PTR_ERR(ui->class);
		goto err_region;
	}
	cdev_init(&ui->cdev, &x8h7_ui_fops);
	ui->cdev.owner = THIS_MODULE;
	ret = cdev_add(&ui->cdev, ui->devt, 1);
	if (ret)
		goto err_class;
	ui->dev = device_create(ui->class, &pdev->dev, ui->devt, NULL,
				X8H7_UI_NAME);
	if (IS_ERR(ui->dev)) {
		ret = PTR_ERR(ui->dev);
		goto err_cdev;
	}

	x8h7_ui = ui;
	platform_set_drvdata(pdev, ui);
	ret = x8h7_attach(X8H7_PERIPH_UI, x8h7_ui_rx, ui);
	if (ret)
		goto err_dev;
	return 0;

err_dev:
	x8h7_ui = NULL;
	device_destroy(ui->class, ui->devt);
err_cdev:
	cdev_del(&ui->cdev);
err_class:
	class_destroy(ui->class);
err_region:
	unregister_chrdev_region(ui->devt, 1);
err_buf:
	kvfree(ui->rx_buf);
	return ret;
}

static int x8h7_ui_remove(struct platform_device *pdev)
{
	struct x8h7_ui *ui = platform_get_drvdata(pdev);

	x8h7_attach(X8H7_PERIPH_UI, NULL, NULL);
	device_destroy(ui->class, ui->devt);
	cdev_del(&ui->cdev);
	class_destroy(ui->class);
	unregister_chrdev_region(ui->devt, 1);
	x8h7_ui = NULL;
	kvfree(ui->rx_buf);
	return 0;
}

static const struct of_device_id x8h7_ui_of_match[] = {
	{ .compatible = "portenta,x8h7_ui" },
	{ }
};
MODULE_DEVICE_TABLE(of, x8h7_ui_of_match);

static struct platform_driver x8h7_ui_driver = {
	.driver = {
		.name           = X8H7_UI_NAME,
		.of_match_table = x8h7_ui_of_match,
	},
	.probe  = x8h7_ui_probe,
	.remove = x8h7_ui_remove,
};
module_platform_driver(x8h7_ui_driver);

MODULE_DESCRIPTION("Portenta X8 byte pipe to the STM32H747");
MODULE_LICENSE("Dual MIT/GPL");
MODULE_VERSION(X8H7_HOST_VERSION);
