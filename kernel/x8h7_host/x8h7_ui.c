// SPDX-License-Identifier: MIT
/*
 * x8h7_ui - the byte pipe, /dev/x8h7_ui.
 *
 * Writes are cut into subframes of peripheral 0x0A, opcode 0x01, packed as
 * many to an exchange as fit. Received data lands in a queue sized for
 * several of the largest exchanges; a subframe that does not fit is dropped
 * whole and counted, never blocked on, because the receiver runs inside the
 * exchange. A write returns the bytes that went out, so a retry resends only
 * the rest.
 *
 * ONE READER AT A TIME. A second open for reading fails with -EBUSY,
 * because two readers of one queue each take bytes the other was waiting
 * for. Opens for writing only are not limited: a write takes nothing off
 * the queue, and a write is never split between exchanges with another's.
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

static unsigned long ui_rx_dropped_subframes;
module_param(ui_rx_dropped_subframes, ulong, 0444);
MODULE_PARM_DESC(ui_rx_dropped_subframes,
	"received subframes discarded whole because the queue was full");

static unsigned long ui_open_refused;
module_param(ui_open_refused, ulong, 0444);
MODULE_PARM_DESC(ui_open_refused,
	"opens for reading refused with -EBUSY because another reader held it");

/*
 * THE DEVICE'S STATE LIVES AS LONG AS THE MODULE, not as long as the bound
 * device. Unbinding through sysfs runs remove while a file can still be
 * open, and an open file holds a reference to the module (cdev.owner) but
 * not to the platform device. So nothing a file can reach is freed in
 * remove while that file is open: the queue's buffer is freed by remove only
 * when no file is open, and otherwise by the last release. `life` guards
 * `bound`, `openers`, `reading` and the buffer's ownership.
 */
struct x8h7_ui {
	dev_t             devt;
	struct cdev       cdev;
	struct class     *class;
	struct device    *dev;
	struct kfifo      rx;
	void             *rx_buf;
	struct mutex      life;
	struct mutex      read_lock;
	struct mutex      write_lock;
	wait_queue_head_t rx_wait;
	bool              bound;    /* probed and not yet removed */
	unsigned int      openers;  /* open files, readers and writers */
	bool              reading;  /* an open file may read */
};

static struct x8h7_ui x8h7_ui_dev = {
	.life       = __MUTEX_INITIALIZER(x8h7_ui_dev.life),
	.read_lock  = __MUTEX_INITIALIZER(x8h7_ui_dev.read_lock),
	.write_lock = __MUTEX_INITIALIZER(x8h7_ui_dev.write_lock),
	.rx_wait    = __WAIT_QUEUE_HEAD_INITIALIZER(x8h7_ui_dev.rx_wait),
};

/* Read without `life`: a stale answer is corrected by the next check, and
 * nothing is freed while the file asking is open. */
static bool x8h7_ui_gone(struct x8h7_ui *ui)
{
	return !READ_ONCE(ui->bound);
}

/*
 * One producer (this, under the link lock) and one consumer (read, under
 * read_lock), which is what kfifo needs without a lock of its own.
 *
 * A SUBFRAME IS QUEUED WHOLE OR NOT AT ALL. A reader splits the pipe at
 * boundaries the far end wrote, a frame or a stream chunk per subframe, and
 * reads a chunk's length from its own header. Keeping the head of a subframe
 * and losing its tail would send that reader past the cut into the next
 * subframe's bytes. Dropped whole, the loss is a gap the reader's index check
 * sees.
 */
static void x8h7_ui_rx(void *ctx, const struct x8h7_subframe *sf)
{
	struct x8h7_ui *ui = ctx;

	if (sf->opcode != X8H7_UI_OP_DATA)
		return;
	if (kfifo_avail(&ui->rx) < sf->size) {
		ui_rx_dropped += sf->size;
		ui_rx_dropped_subframes++;
		return;
	}
	kfifo_in(&ui->rx, sf->data, sf->size);
	wake_up_interruptible(&ui->rx_wait);
}

static int x8h7_ui_open(struct inode *inode, struct file *file)
{
	struct x8h7_ui *ui = &x8h7_ui_dev;
	bool reads = file->f_mode & FMODE_READ;
	int ret = 0;

	mutex_lock(&ui->life);
	if (!ui->bound) {
		ret = -ENODEV;
	} else if (reads && ui->reading) {
		ui_open_refused++;
		ret = -EBUSY;
	} else {
		ui->openers++;
		if (reads)
			ui->reading = true;
		file->private_data = ui;
	}
	mutex_unlock(&ui->life);
	return ret ? ret : nonseekable_open(inode, file);
}

static int x8h7_ui_release(struct inode *inode, struct file *file)
{
	struct x8h7_ui *ui = file->private_data;

	mutex_lock(&ui->life);
	ui->openers--;
	if (file->f_mode & FMODE_READ)
		ui->reading = false;
	/* Removed while files were open: the last one frees the buffer. */
	if (!ui->bound && !ui->openers && ui->rx_buf) {
		kvfree(ui->rx_buf);
		ui->rx_buf = NULL;
	}
	mutex_unlock(&ui->life);
	return 0;
}

static ssize_t x8h7_ui_read(struct file *file, char __user *buf, size_t count,
			    loff_t *ppos)
{
	struct x8h7_ui *ui = file->private_data;
	unsigned int copied;
	int ret;

	if (!count)
		return 0;
	if (kfifo_is_empty(&ui->rx)) {
		if (x8h7_ui_gone(ui))
			return -ENODEV;
		if (file->f_flags & O_NONBLOCK)
			return -EAGAIN;
		ret = wait_event_interruptible(ui->rx_wait,
					       !kfifo_is_empty(&ui->rx) ||
					       x8h7_ui_gone(ui));
		if (ret)
			return ret;
		if (kfifo_is_empty(&ui->rx))
			return -ENODEV;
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
	struct x8h7_ui *ui = file->private_data;
	size_t len = min_t(size_t, count, X8H7_UI_WRITE_MAX);
	size_t off = 0;
	size_t sent = 0;   /* bytes in exchanges that completed */
	bool queued = false;
	u8 *data;
	int ret = 0;

	if (!len)
		return 0;
	if (x8h7_ui_gone(ui))
		return -ENODEV;
	data = kvmalloc(len, GFP_KERNEL);
	if (!data)
		return -ENOMEM;
	if (copy_from_user(data, buf, len)) {
		kvfree(data);
		return -EFAULT;
	}

	/* One writer at a time, so two writes' chunks never interleave. */
	mutex_lock(&ui->write_lock);
	while (off < len) {
		size_t chunk = min_t(size_t, len - off, X8H7_SUBFRAME_MAX);

		ret = x8h7_queue(X8H7_PERIPH_UI, X8H7_UI_OP_DATA, chunk,
				 data + off);
		if (ret == -ENOMEM && queued) {
			/* The exchange is full: send it and start the next. A
			 * failed exchange discards what was queued, so either
			 * way nothing of this write is left waiting. */
			queued = false;
			ret = x8h7_flush();
			if (ret)
				break;
			sent = off;
			continue;
		}
		if (ret == -ENOMEM)
			ret = -EMSGSIZE;   /* too big for an empty exchange */
		if (ret)
			break;
		off += chunk;
		queued = true;
	}
	/*
	 * SENT EVEN AFTER A REFUSED CHUNK, so no part of this write rides an
	 * exchange started by some later caller, after this one has returned.
	 */
	if (queued) {
		int fret = x8h7_flush();

		if (!fret)
			sent = off;
		else if (!ret)
			ret = fret;
	}
	mutex_unlock(&ui->write_lock);
	kvfree(data);
	/* What went out, when anything did: an error here would make a caller
	 * that retries send those bytes twice. */
	return sent ? (ssize_t)sent : ret;
}

static __poll_t x8h7_ui_poll(struct file *file, poll_table *wait)
{
	struct x8h7_ui *ui = file->private_data;

	poll_wait(file, &ui->rx_wait, wait);
	if (x8h7_ui_gone(ui))
		return EPOLLHUP | EPOLLERR;
	return (kfifo_is_empty(&ui->rx) ? 0 : EPOLLIN | EPOLLRDNORM) |
	       EPOLLOUT | EPOLLWRNORM;
}

static const struct file_operations x8h7_ui_fops = {
	.owner   = THIS_MODULE,
	.open    = x8h7_ui_open,
	.release = x8h7_ui_release,
	.read    = x8h7_ui_read,
	.write   = x8h7_ui_write,
	.poll    = x8h7_ui_poll,
	.llseek  = no_llseek,
};

static int x8h7_ui_probe(struct platform_device *pdev)
{
	struct x8h7_ui *ui = &x8h7_ui_dev;
	unsigned int depth = clamp(ui_rx_depth, 1u, X8H7_UI_DEPTH_MAX);
	size_t size = roundup_pow_of_two((size_t)depth * X8H7_UI_WRITE_MAX);
	int ret;

	/* A file opened before an unbind still holds the old queue. Binding
	 * again under it would hand that file a second device's state. */
	mutex_lock(&ui->life);
	if (ui->openers || ui->bound) {
		mutex_unlock(&ui->life);
		return -EBUSY;
	}
	ui->rx_buf = kvmalloc(size, GFP_KERNEL);
	if (!ui->rx_buf) {
		mutex_unlock(&ui->life);
		return -ENOMEM;
	}
	kfifo_init(&ui->rx, ui->rx_buf, size);
	ui_rx_bytes = size;
	mutex_unlock(&ui->life);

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

	platform_set_drvdata(pdev, ui);
	ret = x8h7_attach(X8H7_PERIPH_UI, x8h7_ui_rx, ui);
	if (ret)
		goto err_dev;
	WRITE_ONCE(ui->bound, true);
	return 0;

err_dev:
	device_destroy(ui->class, ui->devt);
err_cdev:
	cdev_del(&ui->cdev);
err_class:
	class_destroy(ui->class);
err_region:
	unregister_chrdev_region(ui->devt, 1);
err_buf:
	mutex_lock(&ui->life);
	kvfree(ui->rx_buf);
	ui->rx_buf = NULL;
	mutex_unlock(&ui->life);
	return ret;
}

static int x8h7_ui_remove(struct platform_device *pdev)
{
	struct x8h7_ui *ui = platform_get_drvdata(pdev);

	/* Under the link lock, so no receive into the queue is running once
	 * this returns. */
	x8h7_attach(X8H7_PERIPH_UI, NULL, NULL);
	device_destroy(ui->class, ui->devt);
	cdev_del(&ui->cdev);
	class_destroy(ui->class);
	unregister_chrdev_region(ui->devt, 1);

	mutex_lock(&ui->life);
	WRITE_ONCE(ui->bound, false);
	/* With a file open, the last release frees the buffer instead: a
	 * reader may be inside kfifo_to_user on it right now. */
	if (!ui->openers) {
		kvfree(ui->rx_buf);
		ui->rx_buf = NULL;
	}
	mutex_unlock(&ui->life);
	/* A reader blocked on an empty queue wakes and returns -ENODEV. */
	wake_up_interruptible(&ui->rx_wait);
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
