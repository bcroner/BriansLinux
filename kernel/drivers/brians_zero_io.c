// SPDX-License-Identifier: GPL-2.0-only
/*
 * BriansLinux zero-copy SPSC ring device: /dev/brians_zero_io
 *
 * The kernel allocates the pages, maps them into both sides, and provides
 * poll()/wakeup. Data moves purely through shared memory. The indices live in
 * user-writable memory, so the driver only ever compares them; it never uses
 * them to address anything.
 */
#include <linux/compat.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/log2.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/poll.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>
#include <linux/wait.h>

#include "brians_zero_io.h"

struct zio_ring {
	struct mutex lock;	/* serialises CREATE */
	wait_queue_head_t wait;
	void *mem;		/* producer page, consumer page, data; set once */
	u32 data_bytes;
};

static u32 *zio_head(void *mem)
{
	return mem;
}

static u32 *zio_tail(void *mem)
{
	return mem + PAGE_SIZE;
}

static int zio_open(struct inode *inode, struct file *filp)
{
	struct zio_ring *r = kzalloc(sizeof(*r), GFP_KERNEL_ACCOUNT);

	if (!r)
		return -ENOMEM;
	mutex_init(&r->lock);
	init_waitqueue_head(&r->wait);
	filp->private_data = r;	/* replaces the miscdevice pointer */
	return nonseekable_open(inode, filp);
}

static int zio_release(struct inode *inode, struct file *filp)
{
	struct zio_ring *r = filp->private_data;

	/* A live mapping pins the file, so no mapping can outlast this. */
	vfree(r->mem);
	kfree(r);
	return 0;
}

static long zio_create(struct zio_ring *r, void __user *uarg)
{
	struct brians_zero_io_create c;
	u32 bytes;
	void *mem;
	long ret = 0;

	if (copy_from_user(&c, uarg, sizeof(c)))
		return -EFAULT;
	if (c.flags || !c.data_bytes || c.data_bytes > BRIANS_ZERO_IO_MAX_BYTES)
		return -EINVAL;

	bytes = roundup_pow_of_two(max_t(u32, c.data_bytes, PAGE_SIZE));

	c.data_bytes = bytes;
	c.page_bytes = PAGE_SIZE;
	c.mmap_bytes = 2ULL * PAGE_SIZE + 2ULL * bytes;
	c.reserved = 0;

	mutex_lock(&r->lock);
	if (r->mem) {
		ret = -EBUSY;
		goto out;
	}
	/* Accounted to the caller's memcg, zeroed so no kernel memory leaks. */
	mem = __vmalloc(2 * PAGE_SIZE + bytes, GFP_KERNEL_ACCOUNT | __GFP_ZERO);
	if (!mem) {
		ret = -ENOMEM;
		goto out;
	}
	if (copy_to_user(uarg, &c, sizeof(c))) {
		vfree(mem);
		ret = -EFAULT;
		goto out;
	}
	r->data_bytes = bytes;
	smp_store_release(&r->mem, mem);	/* pairs with zio_mem() */
out:
	mutex_unlock(&r->lock);
	return ret;
}

static void *zio_mem(struct zio_ring *r)
{
	return smp_load_acquire(&r->mem);	/* pairs with zio_create() */
}

static long zio_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	struct zio_ring *r = filp->private_data;

	switch (cmd) {
	case BRIANS_ZERO_IO_CREATE:
		return zio_create(r, (void __user *)arg);
	case BRIANS_ZERO_IO_NOTIFY:
		if (!zio_mem(r))
			return -ENXIO;
		if (wq_has_sleeper(&r->wait))
			wake_up_interruptible_poll(&r->wait, EPOLLIN | EPOLLOUT);
		return 0;
	default:
		return -ENOTTY;
	}
}

static int zio_mmap(struct file *filp, struct vm_area_struct *vma)
{
	struct zio_ring *r = filp->private_data;
	void *mem = zio_mem(r);
	unsigned long addr = vma->vm_start;
	unsigned long i, first, data;
	int ret;

	if (!mem)
		return -ENXIO;
	/* A private mapping would silently copy-on-write instead of sharing. */
	if (!(vma->vm_flags & VM_SHARED) || (vma->vm_flags & VM_EXEC) || vma->vm_pgoff)
		return -EINVAL;

	data = r->data_bytes >> PAGE_SHIFT;
	first = 2 + data;
	if (vma_pages(vma) != first + data)
		return -EINVAL;

	vm_flags_mod(vma, VM_DONTEXPAND | VM_DONTDUMP, VM_MAYEXEC);

	for (i = 0; i < first + data; i++, addr += PAGE_SIZE) {
		unsigned long page = i < first ? i : i - data;

		ret = vm_insert_page(vma, addr, vmalloc_to_page(mem + (page << PAGE_SHIFT)));
		if (ret)
			return ret;	/* the core unmaps what was inserted */
	}
	return 0;
}

static __poll_t zio_poll(struct file *filp, poll_table *pt)
{
	struct zio_ring *r = filp->private_data;
	void *mem = zio_mem(r);
	__poll_t mask = 0;
	u32 used;

	if (!mem)
		return EPOLLERR;

	poll_wait(filp, &r->wait, pt);
	/* Queue ourselves before looking; pairs with wq_has_sleeper(). */
	smp_mb();
	used = READ_ONCE(*zio_head(mem)) - READ_ONCE(*zio_tail(mem));
	if (used)
		mask |= EPOLLIN | EPOLLRDNORM;
	if (used < r->data_bytes)
		mask |= EPOLLOUT | EPOLLWRNORM;
	return mask;
}

static const struct file_operations zio_fops = {
	.owner		= THIS_MODULE,
	.open		= zio_open,
	.release	= zio_release,
	.unlocked_ioctl	= zio_ioctl,
	.compat_ioctl	= compat_ptr_ioctl,
	.mmap		= zio_mmap,
	.poll		= zio_poll,
};

static struct miscdevice zio_dev = {
	.minor	= MISC_DYNAMIC_MINOR,
	.name	= "brians_zero_io",
	.fops	= &zio_fops,
	.mode	= 0666,
};
module_misc_device(zio_dev);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Brian Edward Croner <brian@rznai.com>");
MODULE_DESCRIPTION("BriansLinux zero-copy shared ring buffer");
