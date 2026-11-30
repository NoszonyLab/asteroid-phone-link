/* SPDX-License-Identifier: GPL-3.0-or-later */
/* One thread: descriptors, timers that run only while something is in flight */
#ifndef EV_H
#define EV_H
#include <stdbool.h>
#include <stdint.h>
#include <sys/epoll.h>

struct ev {
    int fd;
    uint32_t mask;
    bool added;
    void (*cb)(void *arg, uint32_t events);
    void *arg;
};

struct timer {
    struct timer *next;
    int64_t at; /* 0: not running */
    void (*cb)(void *arg);
    void *arg;
};

int ev_init(void);
int ev_set(struct ev *e, uint32_t mask); /* 0 removes it */
int64_t now_ms(void);                    /* counts suspend */
void timer_set(struct timer *t, int64_t ms);
void timer_stop(struct timer *t);
int64_t timers_run(void); /* ms to the next one, -1 without */
int ev_wait(int64_t ms);  /* handles one event */
#endif
