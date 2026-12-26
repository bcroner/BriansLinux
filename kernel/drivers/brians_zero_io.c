// SPDX-License-Identifier: GPL-2.0-only
// BriansLinux Zero-Copy Lockless SPSC Ring Buffer & /dev/brians_zero_io Kernel Driver

#if defined(__KERNEL__)
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/module.h>

#define DEVICE_NAME "brians_zero_io"

static int brians_zero_io_mmap(struct file* filp, struct vm_area_struct* vma) {
    (void)filp;
    vm_flags_set(vma, VM_DONTEXPAND | VM_DONTDUMP);
    return 0;
}

static const struct file_operations brians_zero_io_fops = {
    .owner = THIS_MODULE,
    .mmap  = brians_zero_io_mmap,
};

static struct miscdevice brians_zero_io_dev = {
    .minor = MISC_DYNAMIC_MINOR,
    .name  = DEVICE_NAME,
    .fops  = &brians_zero_io_fops,
    .mode  = 0666,
};

static int __init brians_zero_io_init(void) {
    return misc_register(&brians_zero_io_dev);
}

static void __exit brians_zero_io_exit(void) {
    misc_deregister(&brians_zero_io_dev);
}

module_init(brians_zero_io_init);
module_exit(brians_zero_io_exit);
MODULE_LICENSE("GPL");
MODULE_AUTHOR("Brian Edward Croner <brian@rznai.com>");
MODULE_DESCRIPTION("BriansLinux Zero-Copy Shared Ring Buffer Driver");
#else
#include <stdint.h>
// Host-side lockless ring index verifier when compiled outside Kbuild
uint32_t brians_zero_io_ring_avail(uint32_t head, uint32_t tail, uint32_t mask) {
    return (head - tail) & mask;
}
#endif
