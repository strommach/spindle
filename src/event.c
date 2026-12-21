#include "event.h"

#include <errno.h>
#include <poll.h>
#include <string.h>

void ev_init(EventLoop *loop, Allocator alloc) {
    if (!loop) return;
    memset(loop, 0, sizeof(*loop));
    loop->alloc = alloc;
}

void ev_free(EventLoop *loop) {
    if (!loop) return;
    if (loop->entries && loop->cap > 0u) {
        alloc_delete_array(loop->alloc, EvEntry, loop->entries, loop->cap);
    }
    if (loop->pfds && loop->cap > 0u) {
        alloc_delete_array(loop->alloc, struct pollfd, loop->pfds, loop->cap);
    }
    memset(loop, 0, sizeof(*loop));
}

void ev_clear(EventLoop *loop) {
    if (!loop) return;
    loop->count = 0u;
}

bool ev_add(EventLoop *loop, int fd, u32 events, EvCallback cb, void *ctx) {
    if (!loop || fd < 0 || !cb) return false;

    if (loop->count == loop->cap) {
        usize new_cap = loop->cap ? loop->cap * 2u : 16u;
        EvEntry *ne = alloc_resize(loop->alloc, EvEntry, loop->entries, loop->cap, new_cap);
        if (!ne) return false;
        loop->entries = ne;

        struct pollfd *np = alloc_resize(loop->alloc, struct pollfd, loop->pfds, loop->cap, new_cap);
        if (!np) return false;
        loop->pfds = np;
        loop->cap  = new_cap;
    }

    EvEntry *e = &loop->entries[loop->count];
    e->fd      = fd;
    e->events  = events;
    e->cb      = cb;
    e->ctx     = ctx;

    struct pollfd *p = &((struct pollfd *)loop->pfds)[loop->count];
    p->fd      = fd;
    p->events  = 0;
    p->revents = 0;
    if (events & EV_READ)  p->events |= POLLIN;
    if (events & EV_WRITE) p->events |= POLLOUT;

    loop->count++;
    return true;
}

int ev_poll(EventLoop *loop, int timeout_ms) {
    if (!loop) return -1;
    struct pollfd *pfds = (struct pollfd *)loop->pfds;

    int ready;
    do {
        ready = poll(pfds, (nfds_t)loop->count, timeout_ms);
    } while (ready < 0 && errno == EINTR);

    if (ready <= 0) return ready;

    /* Snapshot count in case callbacks rebuild or clear the loop */
    usize n = loop->count;
    for (usize i = 0; i < n; ++i) {
        short rev = pfds[i].revents;
        if (rev == 0) continue;

        u32 mask = 0u;
        if (rev & POLLIN)  mask |= EV_READ;
        if (rev & POLLOUT) mask |= EV_WRITE;
        if (rev & POLLHUP) mask |= EV_HUP;
        if (rev & (POLLERR | POLLNVAL)) mask |= EV_ERR;

        EvEntry entry = loop->entries[i];
        entry.cb(entry.fd, mask, entry.ctx);
    }
    return ready;
}
