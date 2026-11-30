/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Records in pieces, lost, repeated, reordered and damaged */
#include "test.h"

#include "session.h"

static unsigned hellos, pongs;
static void hello(void *ctx) { (void)ctx; hellos++; }
static void pong(void *ctx, const uint8_t c[8]) { (void)ctx, (void)c; pongs++; }
static void op_closed(void *ctx, struct mux_stream *st, uint8_t code) { (void)ctx, (void)st, (void)code; }
static void policy(void *ctx, uint8_t f, uint32_t k) { (void)ctx, (void)f, (void)k; }

static const struct mux_ops ops = { .hello = hello, .pong = pong, .closed = op_closed, .policy = policy };

static struct session a, b;
static const uint8_t cookie[8] = { 1 };

static int move(struct session *from, struct session *to, size_t max)
{
    const uint8_t *p;
    size_t n, total = 0;

    while (total < max && (n = session_output(from, &p))) {
        size_t k = 1 + rand() % 64;

        if (k > n)
            k = n;
        if (k > max - total)
            k = max - total;
        if (session_input(to, p, k) < 0)
            return -1;
        session_sent(from, k);
        total += k;
    }
    return total;
}

static void start(size_t mtu)
{
    session_init(&a, mtu, &ops, NULL);
    session_init(&b, mtu, &ops, NULL);
    hellos = 0;
}

static void connected(void)
{
    start(1024);
    CHECK(move(&a, &b, 1 << 20) >= 0 && move(&b, &a, 1 << 20) >= 0);
    CHECK(hellos == 2 && a.mux.online && b.mux.online);
}

/* One record of a, as sent */
static size_t record(uint8_t *out)
{
    const uint8_t *p;
    size_t n;

    CHECK(mux_ping(&a.mux, cookie));
    n = session_output(&a, &p);
    CHECK(n == REC_HDR + MUX_HDR + 8);
    memcpy(out, p, n);
    session_sent(&a, n);
    return n;
}

int main(void)
{
    uint8_t one[64], two[64], junk[256];
    const uint8_t *p;
    size_t n;

    connected();
    for (int i = 0; i < 70000; i++) { /* the numbers come round */
        mux_ping(&a.mux, cookie);
        CHECK(move(&a, &b, 1 << 20) > 0 && move(&b, &a, 1 << 20) > 0);
    }
    CHECK(pongs == 70000);

    connected();
    n = record(one);
    record(two);
    CHECK(session_input(&b, two, n) < 0 && !strcmp(b.error, "record lost"));
    CHECK(session_input(&b, one, n) < 0 && session_output(&b, &p) == 0);

    connected();
    n = record(one);
    CHECK(session_input(&b, one, n) == 0 && session_input(&b, one, n) < 0);

    /* what came before the gap is delivered, what comes after it is not */
    connected();
    n = record(one);
    record(two);
    n = record(two);
    memcpy(junk, one, n);
    memcpy(junk + n, two, n);
    CHECK(session_input(&b, junk, 2 * n) < 0 && b.rx_seq == a.tx_seq - 2);

    /* a record is one packet of the link, whatever its MTU */
    for (size_t mtu = 300; mtu < 2100; mtu += 100) {
        start(mtu);
        CHECK(move(&b, &a, 1 << 20) >= 0);
        for (int i = 0; i < 20; i++) {
            memset(junk, i, sizeof(junk));
            mux_dns(&a.mux, i, junk, 250);
        }
        while ((n = session_output(&a, &p))) {
            CHECK(n <= mtu && n <= REC_HDR + REC_SEND);
            session_sent(&a, n);
        }
    }

    start(1024);
    CHECK(session_input(&b, (const uint8_t *)"\xff\xff\0\0x", 5) < 0 && !strcmp(b.error, "bad record length"));
    start(1024);
    CHECK(session_input(&b, (const uint8_t *)"\0\0\0\0x", 5) < 0);

    for (int i = 0; i < 20000; i++) {
        start(1024);
        n = rand() % sizeof(junk);
        for (size_t k = 0; k < n; k++)
            junk[k] = rand();
        junk[2] = junk[3] = 0;
        session_input(&b, junk, n);
        CHECK(!hellos);
    }
    for (size_t cut = 0; cut < 200; cut++) {
        start(1024);
        move(&a, &b, cut);
        session_end(&b, MC_LINK);
        CHECK(session_input(&b, (const uint8_t *)"x", 1) < 0 && session_output(&b, &p) == 0);
    }
    puts("session: ok");
}
