/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ev.h"

#include <errno.h>
#include <time.h>

static int ep = -1;
static struct timer *timers;

int ev_init(void)
{
    return ep = epoll_create1(EPOLL_CLOEXEC);
}

int ev_set(struct ev *e, uint32_t mask)
{
    struct epoll_event ee = { .events = mask, .data.ptr = e };
    int op = e->added ? EPOLL_CTL_MOD : EPOLL_CTL_ADD;

    if (e->added && !mask) {
        e->added = false;
        e->mask = 0;
        return epoll_ctl(ep, EPOLL_CTL_DEL, e->fd, &ee);
    }
    if (!mask || (e->added && e->mask == mask))
        return 0;
    if (epoll_ctl(ep, op, e->fd, &ee) < 0)
        return -1;
    e->added = true;
    e->mask = mask;
    return 0;
}

int64_t now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_BOOTTIME, &ts);
    return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

void timer_stop(struct timer *t)
{
    for (struct timer **p = &timers; *p; p = &(*p)->next)
        if (*p == t) {
            *p = t->next;
            break;
        }
    t->at = 0;
}

void timer_set(struct timer *t, int64_t ms)
{
    timer_stop(t);
    t->at = now_ms() + ms;
    t->next = timers;
    timers = t;
}

int64_t timers_run(void)
{
    for (;;) {
        struct timer *first = NULL;
        int64_t now = now_ms();

        for (struct timer *t = timers; t; t = t->next)
            if (!first || t->at < first->at)
                first = t;
        if (!first)
            return -1;
        if (first->at > now)
            return first->at - now;
        timer_stop(first);
        first->cb(first->arg);
    }
}

int ev_wait(int64_t ms)
{
    struct epoll_event ee;
    int n = epoll_wait(ep, &ee, 1, ms < 0 ? -1 : ms > 1 << 30 ? 1 << 30 : (int)ms);

    if (n < 0)
        return errno == EINTR ? 0 : -1;
    if (n == 1) {
        struct ev *e = ee.data.ptr;

        e->cb(e->arg, ee.events);
    }
    return n;
}
