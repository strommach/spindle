#include "util_buf.h"

#include <stdio.h>
#include <string.h>

void bytebuf_init(ByteBuf *b, Allocator alloc) {
    if (!b) return;
    b->alloc = alloc;
    b->data  = NULL;
    b->len   = 0;
    b->cap   = 0;
}

void bytebuf_free(ByteBuf *b) {
    if (!b) return;
    if (b->data && b->cap > 0) {
        alloc_free(b->alloc, b->data, b->cap);
    }
    b->data = NULL;
    b->len  = 0;
    b->cap  = 0;
}

void bytebuf_clear(ByteBuf *b) {
    if (!b) return;
    b->len = 0;
}

bool bytebuf_reserve(ByteBuf *b, usize min_cap) {
    if (!b || !allocator_is_valid(b->alloc)) return false;
    if (min_cap <= b->cap) return true;

    usize new_cap = b->cap ? b->cap : 256u;
    while (new_cap < min_cap) {
        if (new_cap > ((usize)-1) / 2u) {
            new_cap = min_cap;
            break;
        }
        new_cap *= 2u;
    }

    u8 *next = (u8 *)alloc_realloc(b->alloc, b->data, b->cap, new_cap, 1u);
    if (!next) return false;
    b->data = next;
    b->cap  = new_cap;
    return true;
}

bool bytebuf_push(ByteBuf *b, const void *data, usize len) {
    if (!b) return false;
    if (len == 0) return true;
    if (!data) return false;
    if (len > ((usize)-1) - b->len) return false;
    if (!bytebuf_reserve(b, b->len + len)) return false;
    memcpy(b->data + b->len, data, len);
    b->len += len;
    return true;
}

bool bytebuf_push_byte(ByteBuf *b, u8 ch) {
    if (!b) return false;
    if (b->len == (usize)-1) return false;
    if (b->len + 1u > b->cap) {
        if (!bytebuf_reserve(b, b->len + 1u)) return false;
    }
    b->data[b->len++] = ch;
    return true;
}

bool bytebuf_push_str(ByteBuf *b, Str8 s) {
    return bytebuf_push(b, s.data, s.len);
}

bool bytebuf_push_cstr(ByteBuf *b, const char *cstr) {
    if (!cstr) return true;
    return bytebuf_push(b, cstr, strlen(cstr));
}

bool bytebuf_push_fmt(ByteBuf *b, const char *fmt, ...) {
    if (!b || !fmt) return false;
    char stack_buf[512];
    va_list ap, ap_copy;
    va_start(ap, fmt);
    va_copy(ap_copy, ap);
    int needed = vsnprintf(stack_buf, sizeof(stack_buf), fmt, ap);
    va_end(ap);

    if (needed < 0) {
        va_end(ap_copy);
        return false;
    }
    if ((usize)needed < sizeof(stack_buf)) {
        va_end(ap_copy);
        return bytebuf_push(b, stack_buf, (usize)needed);
    }

    usize add = (usize)needed;
    if (add > ((usize)-1) - b->len - 1u) {
        va_end(ap_copy);
        return false;
    }
    if (!bytebuf_reserve(b, b->len + add + 1u)) {
        va_end(ap_copy);
        return false;
    }
    vsnprintf((char *)(b->data + b->len), add + 1u, fmt, ap_copy);
    va_end(ap_copy);
    b->len += add;
    return true;
}

static isize bytebuf__write_proc(void *ctx, const u8 *buf, usize len) {
    ByteBuf *b = (ByteBuf *)ctx;
    if (!b) return IO_ERR_INVALID;
    if (!bytebuf_push(b, buf, len)) return IO_ERR_NOMEM;
    return (isize)len;
}

Writer bytebuf_writer(ByteBuf *b) {
    Writer w;
    w.write = bytebuf__write_proc;
    w.ctx   = b;
    return w;
}
