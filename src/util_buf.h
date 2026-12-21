/*
 * util_buf.h - Growable byte buffer backed by a Machina Allocator.
 */
#ifndef SPINDLE_UTIL_BUF_H
#define SPINDLE_UTIL_BUF_H

#include "machina/base.h"

typedef struct ByteBuf {
    Allocator alloc;
    u8       *data;
    usize     len;
    usize     cap;
} ByteBuf;

void   bytebuf_init(ByteBuf *b, Allocator alloc);
void   bytebuf_free(ByteBuf *b);
void   bytebuf_clear(ByteBuf *b);
bool   bytebuf_reserve(ByteBuf *b, usize min_cap);
bool   bytebuf_push(ByteBuf *b, const void *data, usize len);
bool   bytebuf_push_byte(ByteBuf *b, u8 ch);
bool   bytebuf_push_str(ByteBuf *b, Str8 s);
bool   bytebuf_push_cstr(ByteBuf *b, const char *cstr);
bool   bytebuf_push_fmt(ByteBuf *b, const char *fmt, ...) OS_PRINTF_LIKE(2, 3);
Writer bytebuf_writer(ByteBuf *b);

OS_STATIC_INLINE Str8 bytebuf_str(const ByteBuf *b) {
    if (!b || !b->data) return str8_empty();
    return str8(b->data, b->len);
}

#endif /* SPINDLE_UTIL_BUF_H */
