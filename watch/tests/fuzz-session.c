/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Any bytes in any pieces, up to the frames */
#include "session.h"

static void hello(void *ctx) { (void)ctx; }
static void policy(void *ctx, uint8_t f, uint32_t k) { (void)ctx, (void)f, (void)k; }
static void pong(void *ctx, const uint8_t c[8]) { (void)ctx, (void)c; }
static void dns(void *ctx, uint16_t id, const uint8_t *p, size_t len) { (void)ctx, (void)id, (void)p, (void)len; }
static bool incoming(void *ctx, struct mux_stream *st) { (void)ctx, (void)st; return false; }
static const struct mux_ops ops = { .hello = hello, .policy = policy, .pong = pong, .dns_reply = dns,
                                    .incoming = incoming };

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t len)
{
    static struct session s;
    const uint8_t *p;

    session_init(&s, 512, &ops, NULL);
    while (len > 1) {
        size_t n = 1 + d[0];

        d++;
        len--;
        if (n > len)
            n = len;
        if (session_input(&s, d, n) < 0)
            break;
        session_sent(&s, session_output(&s, &p));
        d += n;
        len -= n;
    }
    session_end(&s, MC_LINK);
    return 0;
}
