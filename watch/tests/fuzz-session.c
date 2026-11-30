/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Any bytes in any pieces on both paths, with the fast one in any state */
#include <stdlib.h>

#include "session.h"

static void hello(void *ctx) { (void)ctx; }
static void policy(void *ctx, uint8_t f, uint32_t k) { (void)ctx, (void)f, (void)k; }
static void pong(void *ctx, const uint8_t c[8]) { (void)ctx, (void)c; }
static void dns(void *ctx, uint16_t id, const uint8_t *p, size_t len) { (void)ctx, (void)id, (void)p, (void)len; }
static bool incoming(void *ctx, struct mux_stream *st) { (void)ctx, (void)st; return false; }
static const struct mux_ops ops = { .hello = hello, .policy = policy, .pong = pong, .dns_reply = dns,
                                    .incoming = incoming };

static void control(void *ctx, enum control type, const uint8_t *p, size_t len)
{
    struct session *s = ctx;

    (void)p, (void)len;
    if (type == CT_READY && s->fast == FAST_HELLO)
        session_fast_up(s);
}

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t len)
{
    static struct session s;
    const uint8_t *p;

    session_init(&s, 512, 1, &ops, control, &s);
    while (len > 1 && !s.error) {
        size_t n = 1 + (d[0] & 63);
        enum path path = d[0] >> 7;

        if ((d[0] & 0x40) && !path) {
            switch (d[1] & 3) {
            case 0: s.gen = 1; if (s.fast == FAST_OFF) s.fast = FAST_HELLO; break;
            case 1: if (s.fast == FAST_OFF || s.fast == FAST_HELLO) { s.gen = 1; session_fast_up(&s); } break;
            case 2: session_fast_down(&s); break;
            case 3: mux_ping(&s.mux, (const uint8_t *)"12345678"); break;
            }
            d += 2;
            len -= 2;
            continue;
        }
        d++;
        len--;
        if (n > len)
            n = len;
        if ((path == PATH_LE || s.fast == FAST_ON || s.fast == FAST_HELLO) && session_input(&s, path, d, n) < 0)
            break;
        for (int i = 0; i < PATHS; i++)
            session_sent(&s, i, session_output(&s, i, &p));
        d += n;
        len -= n;
    }
    session_end(&s, MC_LINK);
    return 0;
}
