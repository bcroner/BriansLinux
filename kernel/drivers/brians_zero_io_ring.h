/* SPDX-License-Identifier: GPL-2.0-only OR Apache-2.0 */
/*
 * Userspace side of the zero-copy ring: header-only, C11 or C++.
 *
 * Records are a 4-byte length followed by the payload, padded to 8 bytes.
 * Indices are free-running 32-bit counters, so "full" and "empty" are distinct
 * and wrap-around needs no special case.
 *
 *   producer:  p = zio_reserve(&r, len);  fill p;  zio_commit(&r, len);
 *   consumer:  p = zio_peek(&r, &len);    use p;   zio_release(&r, len);
 */
#ifndef BRIANS_ZERO_IO_RING_H
#define BRIANS_ZERO_IO_RING_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct {
	uint32_t *head;	/* written by the producer only */
	uint32_t *tail;	/* written by the consumer only */
	uint8_t  *data;	/* mapped twice, back to back */
	uint32_t  size;	/* power of two */
} zio_ring_t;

/* `base` is the mmap()ed region, `page` and `size` come from the CREATE ioctl. */
static inline zio_ring_t zio_attach(void *base, uint32_t page, uint32_t size)
{
	zio_ring_t r;
	r.head = (uint32_t *)base;
	r.tail = (uint32_t *)((uint8_t *)base + page);
	r.data = (uint8_t *)base + 2u * (size_t)page;
	r.size = size;
	return r;
}

/* Bytes in the ring. Correct across 32-bit index overflow, and when full. */
static inline uint32_t zio_used(uint32_t head, uint32_t tail)
{
	return head - tail;
}

static inline uint32_t zio_record_bytes(uint32_t len)
{
	return (len + 4u + 7u) & ~7u;
}

/* Largest payload the ring accepts. */
static inline uint32_t zio_max_payload(const zio_ring_t *r)
{
	return r->size - 8u;
}

/* Contiguous space for `len` payload bytes, or NULL if there is no room now. */
static inline void *zio_reserve(zio_ring_t *r, uint32_t len)
{
	uint32_t head, tail;
	if (len > zio_max_payload(r))
		return NULL;
	head = __atomic_load_n(r->head, __ATOMIC_RELAXED);
	tail = __atomic_load_n(r->tail, __ATOMIC_ACQUIRE);
	if (r->size - zio_used(head, tail) < zio_record_bytes(len))
		return NULL;
	return r->data + (head & (r->size - 1u)) + 4u;
}

/* Publish the record filled in after zio_reserve() with the same `len`. */
static inline void zio_commit(zio_ring_t *r, uint32_t len)
{
	uint32_t head = __atomic_load_n(r->head, __ATOMIC_RELAXED);
	memcpy(r->data + (head & (r->size - 1u)), &len, sizeof(len));
	__atomic_store_n(r->head, head + zio_record_bytes(len), __ATOMIC_RELEASE);
}

/*
 * Oldest record in place, or NULL if the ring is empty. If the producer wrote an
 * impossible length, returns NULL and sets *len to UINT32_MAX.
 */
static inline const void *zio_peek(zio_ring_t *r, uint32_t *len)
{
	uint32_t tail = __atomic_load_n(r->tail, __ATOMIC_RELAXED);
	uint32_t head = __atomic_load_n(r->head, __ATOMIC_ACQUIRE);
	uint32_t used = zio_used(head, tail);
	const uint8_t *rec = r->data + (tail & (r->size - 1u));
	*len = 0;
	if (used == 0)
		return NULL;
	memcpy(len, rec, sizeof(*len));
	if (used > r->size || *len > zio_max_payload(r) || zio_record_bytes(*len) > used) {
		*len = UINT32_MAX;
		return NULL;
	}
	return rec + 4;
}

/* Free the record returned by zio_peek(); `len` is the length it reported. */
static inline void zio_release(zio_ring_t *r, uint32_t len)
{
	uint32_t tail = __atomic_load_n(r->tail, __ATOMIC_RELAXED);
	__atomic_store_n(r->tail, tail + zio_record_bytes(len), __ATOMIC_RELEASE);
}

#endif
