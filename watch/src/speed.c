/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Throughput and latency, against the phone's test streams; and the watch's
 * end of the tests that the phone starts. */
#include <glob.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "fast.h"
#include "hci.h"
#include "plink.h"
#include "wake.h"

#define TEST_MS 180000
#define SAMPLE_MS 500
#define TEST_MAX (16u << 20)

static struct mux_stream *mine, *theirs;
static uint32_t left;
static uint64_t got;
static int64_t start, first;
static speed_done *done_cb;
static void *done_arg;
static uint8_t want_kind;
static uint32_t want_bytes;
static int64_t ua_sum;
static unsigned ua_count;

static uint32_t their_left;

static void on_deadline(void *arg);
static void on_sample(void *arg);
static struct timer deadline = { .cb = on_deadline }, sampler = { .cb = on_sample };

static bool current_now(int64_t *ua)
{
    glob_t g;
    bool ok = false;

    if (glob("/sys/class/power_supply/*/current_now", 0, NULL, &g))
        return false;
    for (size_t i = 0; i < g.gl_pathc && !ok; i++) {
        FILE *f = fopen(g.gl_pathv[i], "re");
        long long v;

        if (!f)
            continue;
        if (fscanf(f, "%lld", &v) == 1 && v) {
            *ua = v;
            ok = true;
        }
        fclose(f);
    }
    globfree(&g);
    return ok;
}

static void on_sample(void *arg)
{
    int64_t ua;

    (void)arg;
    if (!mine)
        return;
    if (current_now(&ua)) {
        ua_sum += ua;
        ua_count++;
    }
    timer_set(&sampler, SAMPLE_MS);
}

static void finish(const char *error)
{
    speed_done *cb = done_cb;

    timer_stop(&deadline);
    timer_stop(&sampler);
    mine = NULL;
    done_cb = NULL;
    fast_release();
    if (cb)
        cb(done_arg, error, got, now_ms() - start, first ? first - start : 0, ua_count ? ua_sum / ua_count : 0);
}

static void on_deadline(void *arg)
{
    (void)arg;
    if (mine)
        mux_reset(mine, MC_TIMEOUT);
    finish("too slow");
}

static void begin(void *arg, bool ok)
{
    struct mux *m = link_mux();

    (void)arg;
    start = now_ms();
    if (!ok) {
        finish(*fast_reason() ? fast_reason() : "no classic connection");
        return;
    }
    /* source: the phone sends */
    mine = m ? mux_open_test(m, want_kind, want_bytes, NULL) : NULL;
    if (!mine) {
        finish("no phone");
        return;
    }
    hci_hurry();
    timer_set(&deadline, TEST_MS);
    timer_set(&sampler, SAMPLE_MS);
}

int speed_start(uint8_t kind, uint32_t bytes, enum speed_on on, speed_done *done, void *arg)
{
    struct mux *m = link_mux();

    if (done_cb || !bytes || bytes > TEST_MAX || !m)
        return -1;
    want_kind = kind;
    want_bytes = bytes;
    done_cb = done;
    done_arg = arg;
    got = first = ua_sum = ua_count = 0;
    left = kind == KIND_SINK ? bytes : 0;
    start = now_ms();
    if (on == ON_ANY)
        begin(NULL, true);
    else
        fast_hold(on == ON_CLASSIC, begin, NULL);
    return 0;
}

bool speed_owns(const struct mux_stream *st)
{
    return st->kind == KIND_SOURCE || st->kind == KIND_SINK;
}

bool speed_incoming(struct mux_stream *st)
{
    if (theirs || st->arg > TEST_MAX)
        return false;
    theirs = st;
    their_left = st->kind == KIND_SOURCE ? st->arg : 0;
    mux_readable(st);
    return true;
}

void speed_opened(struct mux_stream *st, uint8_t code)
{
    if (code == MC_OK)
        mux_readable(st); /* source: the FIN at once */
    else
        finish("refused");
}

ssize_t speed_write(struct mux_stream *st, size_t len)
{
    if (st == mine) {
        if (!first)
            first = now_ms();
        got += len;
    }
    return len;
}

ssize_t speed_read(struct mux_stream *st, uint8_t *p, size_t len)
{
    uint32_t *n = st == mine ? &left : &their_left;

    /* a sink ends when its sender has */
    if (st == theirs && st->kind == KIND_SINK && !st->rx_fin_told)
        return -1;
    if (len > *n)
        len = *n;
    for (size_t i = 0; i < len; i++)
        p[i] = (uint8_t)(*n - i) * 31;
    *n -= len;
    if (st == mine)
        got += len;
    return len;
}

void speed_fin(struct mux_stream *st)
{
    mux_readable(st);
}

void speed_closed(struct mux_stream *st, uint8_t code)
{
    if (st == theirs)
        theirs = NULL;
    if (st == mine)
        finish(code == MC_OK ? NULL : "broken off");
}

/* Latency */

static unsigned ping_left, ping_got, ping_lost, ping_gap;
static uint64_t ping_min, ping_max, ping_sum;
static struct timespec ping_sent;
static uint64_t cookie_next;
static uint8_t cookie[8];
static bool ping_out;
static ping_done *ping_cb;
static void *ping_arg;

static void ping_tick(void *arg);
static struct timer ping_timer = { .cb = ping_tick };

#define PING_WAIT_MS 5000

static void ping_finish(void)
{
    ping_done *cb = ping_cb;

    timer_stop(&ping_timer);
    ping_cb = NULL;
    ping_out = false;
    if (cb)
        cb(ping_arg, ping_got, ping_lost, ping_got ? ping_min : 0, ping_got ? ping_sum / ping_got : 0, ping_max);
}

static void ping_tick(void *arg)
{
    struct mux *m = link_mux();

    (void)arg;
    if (ping_out) {
        ping_lost++;
        ping_out = false;
    }
    if (!ping_left || !m) {
        ping_finish();
        return;
    }
    ping_left--;
    cookie_next++;
    memcpy(cookie, &cookie_next, 8);
    clock_gettime(CLOCK_BOOTTIME, &ping_sent);
    if (!mux_ping(m, cookie)) {
        ping_lost++;
        ping_finish();
        return;
    }
    ping_out = true;
    wake_touch();
    hci_hurry();
    timer_set(&ping_timer, PING_WAIT_MS);
}

void speed_pong(const uint8_t c[8])
{
    struct timespec t;
    uint64_t us;

    if (!ping_out || memcmp(c, cookie, 8))
        return;
    clock_gettime(CLOCK_BOOTTIME, &t);
    us = (t.tv_sec - ping_sent.tv_sec) * 1000000ULL + (t.tv_nsec - ping_sent.tv_nsec) / 1000;
    ping_out = false;
    ping_got++;
    ping_sum += us;
    if (us < ping_min)
        ping_min = us;
    if (us > ping_max)
        ping_max = us;
    if (ping_left)
        timer_set(&ping_timer, ping_gap);
    else
        ping_finish();
}

int speed_ping(unsigned count, unsigned gap_ms, ping_done *done, void *arg)
{
    if (ping_cb || !count || count > 1000 || gap_ms > 60000 || !link_mux())
        return -1;
    ping_left = count;
    ping_gap = gap_ms;
    ping_got = ping_lost = ping_sum = ping_max = 0;
    ping_min = UINT64_MAX;
    ping_cb = done;
    ping_arg = arg;
    ping_tick(NULL);
    return 0;
}

void speed_offline(void)
{
    if (ping_cb)
        ping_finish();
}
