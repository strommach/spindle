/*
 * util_ring.h - Power-of-two circular byte queue backed by Machina Allocator.
 *
 * Used for non-blocking socket/PTY output queues without memory shifting.
 */
#ifndef SPINDLE_UTIL_RING_H
#define SPINDLE_UTIL_RING_H

#include "machina/base.h"

typedef struct RingBuf {
    Allocator alloc;
    u8       *data;
    usize     cap;   /* Always a power of two */
    usize     head;  /* Read index (unmasked monotonic counter) */
    usize     tail;  /* Write index (unmasked monotonic counter) */
} RingBuf;

bool  ringbuf_init(RingBuf *r, Allocator alloc, usize min_cap);
void  ringbuf_free(RingBuf *r);
void  ringbuf_clear(RingBuf *r);

OS_STATIC_INLINE usize ringbuf_len(const RingBuf *r) {
    return r ? (r->tail - r->head) : 0u;
}

OS_STATIC_INLINE usize ringbuf_avail(const RingBuf *r) {
    return r ? (r->cap - (r->tail - r->head)) : 0u;
}

OS_STATIC_INLINE bool ringbuf_is_empty(const RingBuf *r) {
    return ringbuf_len(r) == 0u;
}

/* Writes up to len bytes; returns number of bytes written. */
usize ringbuf_write(RingBuf *r, const void *src, usize len);

/* Reads up to len bytes; returns number of bytes read. */
usize ringbuf_read(RingBuf *r, void *dst, usize len);

/* Returns the largest contiguous readable slice at the head (zero-copy). */
Str8  ringbuf_peek_contig(const RingBuf *r);

/* Advances head by n bytes (clamped to current length). */
void  ringbuf_consume(RingBuf *r, usize n);

#endif /* SPINDLE_UTIL_RING_H */
