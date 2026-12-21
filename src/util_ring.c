#include "util_ring.h"

#include <string.h>

static usize ringbuf__next_pow2(usize n) {
    if (n <= 16u) return 16u;
    if (OS_IS_POW2(n)) return n;
    usize p = 16u;
    while (p < n && p <= ((usize)-1) / 2u) {
        p <<= 1u;
    }
    return (p >= n) ? p : 0u;
}

bool ringbuf_init(RingBuf *r, Allocator alloc, usize min_cap) {
    if (!r || !allocator_is_valid(alloc)) return false;
    memset(r, 0, sizeof(*r));
    usize cap = ringbuf__next_pow2(min_cap);
    if (cap == 0u) return false;
    u8 *mem = (u8 *)alloc_mem(alloc, cap, 16u);
    if (!mem) return false;
    r->alloc = alloc;
    r->data  = mem;
    r->cap   = cap;
    r->head  = 0u;
    r->tail  = 0u;
    return true;
}

void ringbuf_free(RingBuf *r) {
    if (!r) return;
    if (r->data && r->cap > 0u) {
        alloc_free(r->alloc, r->data, r->cap);
    }
    memset(r, 0, sizeof(*r));
}

void ringbuf_clear(RingBuf *r) {
    if (!r) return;
    r->head = 0u;
    r->tail = 0u;
}

usize ringbuf_write(RingBuf *r, const void *src, usize len) {
    if (!r || !r->data || !src || len == 0u) return 0u;
    usize avail = ringbuf_avail(r);
    usize n = OS_MIN(len, avail);
    if (n == 0u) return 0u;

    usize mask  = r->cap - 1u;
    usize pos   = r->tail & mask;
    usize first = OS_MIN(n, r->cap - pos);
    memcpy(r->data + pos, src, first);
    if (n > first) {
        memcpy(r->data, (const u8 *)src + first, n - first);
    }
    r->tail += n;
    return n;
}

usize ringbuf_read(RingBuf *r, void *dst, usize len) {
    if (!r || !r->data || !dst || len == 0u) return 0u;
    usize cur = ringbuf_len(r);
    usize n = OS_MIN(len, cur);
    if (n == 0u) return 0u;

    usize mask  = r->cap - 1u;
    usize pos   = r->head & mask;
    usize first = OS_MIN(n, r->cap - pos);
    memcpy(dst, r->data + pos, first);
    if (n > first) {
        memcpy((u8 *)dst + first, r->data, n - first);
    }
    r->head += n;
    return n;
}

Str8 ringbuf_peek_contig(const RingBuf *r) {
    if (!r || !r->data) return str8_empty();
    usize cur = ringbuf_len(r);
    if (cur == 0u) return str8_empty();
    usize mask  = r->cap - 1u;
    usize pos   = r->head & mask;
    usize first = OS_MIN(cur, r->cap - pos);
    return str8(r->data + pos, first);
}

void ringbuf_consume(RingBuf *r, usize n) {
    if (!r) return;
    usize cur = ringbuf_len(r);
    if (n > cur) n = cur;
    r->head += n;
}
