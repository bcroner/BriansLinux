/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
/*
 * /dev/brians_zero_io ABI.
 *
 * One open file description owns one single-producer/single-consumer byte ring.
 * Share it with another process by fork() or by passing the fd over a unix socket.
 *
 * mmap(MAP_SHARED, offset 0) layout, in pages:
 *
 *   [0] producer page   head index, written only by the producer
 *   [1] consumer page   tail index, written only by the consumer
 *   [2 .. 2+N)          data
 *   [2+N .. 2+2N)       the same data pages again
 *
 * Because the data is mapped twice back to back, a record that crosses the end of
 * the ring is still contiguous in memory, so neither side ever has to copy it.
 */
#ifndef BRIANS_ZERO_IO_H
#define BRIANS_ZERO_IO_H

#include <linux/ioctl.h>
#include <linux/types.h>

#define BRIANS_ZERO_IO_MIN_BYTES (4096u)
#define BRIANS_ZERO_IO_MAX_BYTES (16u << 20)

struct brians_zero_io_create {
	__u32 data_bytes; /* in: wanted capacity; out: rounded-up power of two */
	__u32 flags;      /* must be 0 */
	__u64 mmap_bytes; /* out: exact length to pass to mmap() */
	__u32 page_bytes; /* out: size of each of the two index pages */
	__u32 reserved;   /* out: 0 */
};

/* Allocate the ring. Once per open file; EBUSY after that. */
#define BRIANS_ZERO_IO_CREATE _IOWR('B', 0x01, struct brians_zero_io_create)
/* Wake whoever is in poll() on this ring, after publishing or releasing data. */
#define BRIANS_ZERO_IO_NOTIFY _IO('B', 0x02)

#endif
