/*
 * event.h - Lightweight poll()-based event loop backed by Machina Allocator.
 */
#ifndef SPINDLE_EVENT_H
#define SPINDLE_EVENT_H

#include "machina/base.h"

typedef enum EvFlags {
    EV_READ  = 1u << 0,
    EV_WRITE = 1u << 1,
    EV_HUP   = 1u << 2,
    EV_ERR   = 1u << 3
} EvFlags;

typedef void (*EvCallback)(int fd, u32 revents, void *ctx);

typedef struct EvEntry {
    int        fd;
    u32        events;
    EvCallback cb;
    void      *ctx;
} EvEntry;

typedef struct EventLoop {
    Allocator      alloc;
    EvEntry       *entries;
    void          *pfds; /* struct pollfd array */
    usize          count;
    usize          cap;
} EventLoop;

void ev_init(EventLoop *loop, Allocator alloc);
void ev_free(EventLoop *loop);
void ev_clear(EventLoop *loop);
bool ev_add(EventLoop *loop, int fd, u32 events, EvCallback cb, void *ctx);

/* Waits up to timeout_ms (-1 for infinite) and dispatches callbacks.
 * Returns number of ready descriptors, 0 on timeout, or -1 on error. */
int  ev_poll(EventLoop *loop, int timeout_ms);

#endif /* SPINDLE_EVENT_H */
