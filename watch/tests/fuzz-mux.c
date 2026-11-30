/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Frames of a phone that has the key and means harm */
#include <stdlib.h>
#include <string.h>

#include "mux.h"

static const uint8_t *more;
static size_t more_len;

static uint8_t next(void)
{
    return more_len ? more_len--, *more++ : 0;
}

static void hello(void *ctx) { (void)ctx; }
static void opened(void *ctx, struct mux_stream *st, uint8_t code)
{
    (void)ctx;
    if (!code)
        mux_readable(st);
}
static bool incoming(void *ctx, struct mux_stream *st)
{
    (void)ctx;
    mux_readable(st);
    return next() & 1;
}
static ssize_t op_write(void *ctx, struct mux_stream *st, const uint8_t *p, size_t len)
{
    volatile uint8_t sink = 0;
    uint8_t k = next();

    (void)ctx, (void)st;
    for (size_t i = 0; i < len; i++)
        sink ^= p[i];
    return k == 255 ? -1 : k & 1 ? (ssize_t)len : (ssize_t)(len * (k >> 1) / 128);
}
static ssize_t op_read(void *ctx, struct mux_stream *st, uint8_t *p, size_t len)
{
    uint8_t k = next();

    (void)ctx, (void)st;
    if (k < 4)
        return k - 2 > 0 ? 0 : k - 2;
    memset(p, k, len);
    return len;
}
static void fin(void *ctx, struct mux_stream *st) { (void)ctx, (void)st; }
static void op_closed(void *ctx, struct mux_stream *st, uint8_t code) { (void)ctx, (void)st, (void)code; }
static void dgram(void *ctx, struct mux_stream *st, const uint8_t *p, size_t len)
{
    (void)ctx, (void)p;
    mux_dgram(st, (const uint8_t *)"x", len ? 1 : 0);
}
static void dns(void *ctx, uint16_t id, const uint8_t *p, size_t len) { (void)ctx, (void)id, (void)p, (void)len; }
static void policy(void *ctx, uint8_t f, uint32_t k) { (void)ctx, (void)f, (void)k; }
static void pong(void *ctx, const uint8_t c[8]) { (void)ctx, (void)c; }

static const struct mux_ops ops = { hello, opened, incoming, op_write, op_read, fin, op_closed, dgram, dns, policy,
                                    pong };

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t len)
{
    static struct mux m;
    static const uint8_t greeting[] = { FR_HELLO, 0, 0, 0, 7, MUX_VERSION, 0, 1, 0, 0, 0, 64 };
    uint8_t out[1477];

    if (len < 4)
        return 0;
    mux_init(&m, sizeof(out), 0, &ops, NULL);
    mux_input(&m, greeting, sizeof(greeting));
    for (int i = 0; i < 1 + d[0] % 3; i++)
        mux_open(&m, i ? KIND_TCP : KIND_UDP, 1, 2, NULL);
    /* the tail feeds the local ends */
    more_len = d[1] < len - 2 ? d[1] : 0;
    more = d + len - more_len;
    d += 2;
    len -= 2 + more_len;
    while (len > 1 && !m.error) {
        size_t n = 1 + d[0];

        d++;
        len--;
        if (n > len)
            n = len;
        if (mux_input(&m, d, n) < 0)
            break;
        for (int i = 0; i < MUX_STREAMS; i++)
            if (m.st[i].used)
                mux_writable(&m.st[i]);
        for (int i = 0; i < 4 && mux_fill(&m, out, sizeof(out)); i++)
            ;
        d += n;
        len -= n;
    }
    mux_shutdown(&m, MC_LINK);
    return 0;
}
