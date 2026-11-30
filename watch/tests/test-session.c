/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Records in pieces, lost, repeated, reordered and damaged; and over a fast path
 * that comes, breaks at any byte and is given up at any moment */
#include "test.h"

#include "session.h"

static unsigned hellos;
static uint64_t expect[2]; /* the next answer to each side's pings */
static void hello(void *ctx) { (void)ctx; hellos++; }
static void op_closed(void *ctx, struct mux_stream *st, uint8_t code) { (void)ctx, (void)st, (void)code; }
static void policy(void *ctx, uint8_t f, uint32_t k) { (void)ctx, (void)f, (void)k; }
static void pong(void *ctx, const uint8_t c[8]);
static void control(void *ctx, enum control type, const uint8_t *p, size_t len);

static const struct mux_ops ops = { .hello = hello, .pong = pong, .closed = op_closed, .policy = policy };

static struct session a, b; /* watch, phone */
static const uint8_t cookie[8] = { 1 };
static bool unordered;

static void pong(void *ctx, const uint8_t c[8])
{
    uint64_t v;
    int side = ctx == &b;

    memcpy(&v, c, 8);
    if (unordered)
        return;
    CHECK(v == expect[side]); /* each once and in order */
    expect[side]++;
}

static int move(struct session *from, struct session *to, size_t max)
{
    const uint8_t *p;
    size_t n, total = 0;

    while (total < max && (n = session_output(from, PATH_LE, &p))) {
        size_t k = 1 + rand() % 64;

        if (k > n)
            k = n;
        if (k > max - total)
            k = max - total;
        if (session_input(to, PATH_LE, p, k) < 0)
            return -1;
        session_sent(from, PATH_LE, k);
        total += k;
    }
    return total;
}

static void start(size_t mtu)
{
    session_end(&a, MC_LINK);
    session_end(&b, MC_LINK);
    session_init(&a, mtu, 1, &ops, control, &a);
    session_init(&b, mtu, 1, &ops, control, &b);
    hellos = 0;
    memset(expect, 0, sizeof(expect));
}

static void connected(void)
{
    start(1024);
    CHECK(move(&a, &b, 1 << 20) >= 0 && move(&b, &a, 1 << 20) >= 0);
    CHECK(hellos == 2 && a.mux.online && b.mux.online && a.mux.peer_features == 1);
}

static void ping(struct session *s, uint64_t *next)
{
    uint8_t c[8];

    memcpy(c, next, 8);
    if (mux_ping(&s->mux, c))
        ++*next;
}

/* One record of a, as sent */
static size_t record(uint8_t *out)
{
    const uint8_t *p;
    size_t n;

    CHECK(mux_ping(&a.mux, cookie));
    n = session_output(&a, PATH_LE, &p);
    CHECK(n == REC_HDR + MUX_HDR + 8);
    memcpy(out, p, n);
    session_sent(&a, PATH_LE, n);
    return n;
}

static void slow_only(void)
{
    uint8_t one[64], two[64], junk[256];
    uint64_t next = 0;
    const uint8_t *p;
    size_t n;

    connected();
    for (int i = 0; i < 70000; i++) { /* the numbers come round */
        ping(&a, &next);
        CHECK(move(&a, &b, 1 << 20) > 0 && move(&b, &a, 1 << 20) > 0);
    }
    CHECK(expect[0] == 70000);

    connected();
    n = record(one);
    record(two);
    CHECK(session_input(&b, PATH_LE, two, n) < 0 && !strcmp(b.error, "record lost"));
    CHECK(session_input(&b, PATH_LE, one, n) < 0 && session_output(&b, PATH_LE, &p) == 0);

    connected();
    n = record(one);
    CHECK(session_input(&b, PATH_LE, one, n) == 0 && session_input(&b, PATH_LE, one, n) < 0);

    /* nothing is taken from a path that is not open */
    connected();
    n = record(one);
    CHECK(session_input(&b, PATH_FAST, one, n) < 0);

    for (size_t mtu = 300; mtu < 2100; mtu += 100) {
        start(mtu);
        CHECK(move(&b, &a, 1 << 20) >= 0);
        for (int i = 0; i < 20; i++) {
            memset(junk, i, sizeof(junk));
            mux_dns(&a.mux, i, junk, 250);
        }
        while ((n = session_output(&a, PATH_LE, &p))) {
            CHECK(n <= mtu && n <= REC_HDR + REC_SEND);
            session_sent(&a, PATH_LE, n);
        }
    }

    start(1024);
    CHECK(session_input(&b, PATH_LE, (const uint8_t *)"\x7f\xff\0\0x", 5) < 0 && !strcmp(b.error, "bad record length"));
    start(1024);
    CHECK(session_input(&b, PATH_LE, (const uint8_t *)"\0\0\0\0x", 5) < 0);
    /* confirms what was never sent */
    start(1024);
    CHECK(session_input(&b, PATH_LE, (const uint8_t *)"\x80\x01\0\x09\x01", 5) < 0);

    for (int i = 0; i < 20000; i++) {
        start(1024);
        n = rand() % sizeof(junk);
        for (size_t k = 0; k < n; k++)
            junk[k] = rand();
        junk[2] = junk[3] = 0;
        session_input(&b, PATH_LE, junk, n);
        CHECK(!hellos);
    }
    for (size_t cut = 0; cut < 200; cut++) {
        start(1024);
        move(&a, &b, cut);
        session_end(&b, MC_LINK);
        CHECK(session_input(&b, PATH_LE, (const uint8_t *)"x", 1) < 0 && session_output(&b, PATH_LE, &p) == 0);
    }
}

/* Two sessions, pipes with bytes under way, and what fast.c and the app do */
struct pipe {
    uint8_t data[1 << 19];
    size_t len;
};

static struct pipe le[2], fast[2]; /* [0] from a */
static bool open_fast, live;
static const uint8_t token[FAST_TOKEN] = { 7 };
static unsigned ups, downs, stashes, resent;

static void control(void *ctx, enum control type, const uint8_t *p, size_t len)
{
    struct session *s = ctx;
    uint8_t m[1 + FAST_TOKEN];

    if (!live || !len)
        return;
    m[0] = p[0];
    memcpy(m + 1, token, FAST_TOKEN);
    switch (type) {
    case CT_REQUEST:
        CHECK(s == &b && s->fast == FAST_OFF);
        s->gen = p[0];
        session_control(s, PATH_LE, CT_OFFER, m, sizeof(m));
        break;
    case CT_OFFER:
        if (p[0] != s->gen || open_fast || a.fast != FAST_OFF)
            break;
        fast[0].len = fast[1].len = 0;
        open_fast = true;
        session_fast_open(&a);
        session_fast_open(&b);
        s->fast = FAST_HELLO;
        session_control(s, PATH_FAST, CT_HELLO, m, sizeof(m));
        break;
    case CT_HELLO:
        CHECK(!memcmp(p + 1, token, FAST_TOKEN));
        if (p[0] != s->gen || s->fast != FAST_OFF)
            break;
        session_fast_up(s);
        session_control(s, PATH_FAST, CT_READY, m, 1);
        break;
    case CT_READY:
        if (s->fast != FAST_HELLO)
            break;
        session_fast_up(s);
        ups++;
        break;
    case CT_RESUME:
        open_fast = false;
        break;
    default:
        break;
    }
}

static void pump_out(struct session *s, enum path path, struct pipe *to)
{
    const uint8_t *p;
    size_t n = session_output(s, path, &p), k;

    if (!n || to->len > 60000)
        return;
    k = 1 + rand() % n;
    if (path == PATH_LE)
        k = n; /* packets */
    memcpy(to->data + to->len, p, k);
    to->len += k;
    session_sent(s, path, k);
}

static void pump_in(struct session *s, enum path path, struct pipe *from)
{
    size_t k;
    uint8_t chunk[4096];

    if (!from->len)
        return;
    k = 1 + rand() % from->len;
    if (k > sizeof(chunk))
        k = sizeof(chunk);
    memcpy(chunk, from->data, k);
    memmove(from->data, from->data + k, from->len -= k);
    if (session_input(s, path, chunk, k) < 0) {
        fprintf(stderr, "%s: %s\n", s == &a ? "watch" : "phone", s->error);
        abort();
    }
    if (s->stash)
        stashes++;
}

static void with_fast(unsigned seed)
{
    uint64_t next[2] = { 0, 0 };
    bool a_knows = true, b_knows = true;

    srand(seed);
    connected();
    memset(le, 0, sizeof(le));
    memset(fast, 0, sizeof(fast));
    open_fast = false;
    for (int step = 0; step < 60000 || expect[0] < next[0] || expect[1] < next[1]; step++) {
        bool busy = step < 60000;

        CHECK(step < 2000000);
        if (busy && rand() % 2)
            ping(&a, &next[0]);
        if (busy && rand() % 2)
            ping(&b, &next[1]);
        if (busy && rand() % 400 == 0 && a.fast == FAST_OFF && !a.resend && !open_fast && a_knows && b_knows) {
            if (!++a.gen)
                a.gen = 1;
            session_control(&a, PATH_LE, CT_REQUEST, &a.gen, 1);
        }
        /* breaks with whatever is under way; both notice, one later or by the other's word */
        if (open_fast && rand() % (busy ? 1500 : 60) == 0) {
            open_fast = false;
            fast[0].len = fast[1].len = 0;
            a_knows = b_knows = false;
            downs++;
        }
        if (!open_fast && !a_knows && rand() % 20 == 0) {
            a_knows = true;
            session_fast_down(&a);
        }
        if (!open_fast && !b_knows && rand() % 20 == 0) {
            b_knows = true;
            session_fast_down(&b);
        }
        /* the slow one is slow */
        if (rand() % 3 == 0) {
            pump_out(&a, PATH_LE, &le[0]);
            pump_out(&b, PATH_LE, &le[1]);
            pump_in(&b, PATH_LE, &le[0]);
            pump_in(&a, PATH_LE, &le[1]);
        }
        if (open_fast) {
            pump_out(&a, PATH_FAST, &fast[0]);
            pump_out(&b, PATH_FAST, &fast[1]);
            if (open_fast)
                pump_in(&b, PATH_FAST, &fast[0]);
            if (open_fast)
                pump_in(&a, PATH_FAST, &fast[1]);
        }
        CHECK(!a.error && !b.error);
        CHECK(a.unacked_bytes <= FAST_UNACKED + REC_MAX && b.unacked_bytes <= FAST_UNACKED + REC_MAX);
    }
    resent += a.resent + b.resent;
    CHECK(expect[0] == next[0] && expect[1] == next[1]);
    CHECK(a.bytes[PATH_FAST] > 10000);
}

/* Given up between the question and the answer */
static void cancelled(void)
{
    connected();
    a.gen = 1;
    session_control(&a, PATH_LE, CT_REQUEST, &a.gen, 1);
    CHECK(move(&a, &b, 1 << 20) > 0);
    a.fast = FAST_HELLO;
    session_fast_down(&a);
    CHECK(a.fast == FAST_RESUMING);
    /* nothing is sent before the other side has confirmed */
    uint64_t next = 0;
    ping(&a, &next);
    CHECK(move(&a, &b, 1 << 20) == REC_HDR + 2);
    CHECK(move(&b, &a, 1 << 20) > 0 && a.fast == FAST_OFF);
    CHECK(move(&a, &b, 1 << 20) > 0 && move(&b, &a, 1 << 20) > 0 && expect[0] == 1);
}

/* A phone that fills memory ahead of what it owes */
static void ahead(void)
{
    uint8_t r[REC_HDR + 1000] = { 1000 >> 8, 1000 & 255 };
    int i;

    connected();
    b.gen = 1;
    session_fast_up(&b);
    for (i = 1; i < 1000; i++) {
        uint16_t seq = b.rx_seq + i;

        r[2] = seq >> 8;
        r[3] = seq;
        if (session_input(&b, PATH_FAST, r, sizeof(r)) < 0)
            break;
    }
    CHECK(i > 100 && i < 200 && !strcmp(b.error, "too much ahead"));
}

/* Everything on the fast path arrives before the last of the slow one: its
 * confirmations must not be used up before they can say anything */
static void late(void)
{
    const uint8_t *p;
    size_t n, le_len = 0;
    static uint8_t le_data[8192];

    connected();
    unordered = true;
    mux_ping(&a.mux, cookie);
    n = session_output(&a, PATH_LE, &p);
    memcpy(le_data, p, le_len = n);
    session_sent(&a, PATH_LE, n);
    a.gen = b.gen = 1;
    session_fast_up(&a);
    session_fast_up(&b);
    for (int i = 0; i < 200; i++) {
        for (int k = 0; k < 100; k++)
            mux_ping(&a.mux, cookie);
        while ((n = session_output(&a, PATH_FAST, &p))) {
            CHECK(session_input(&b, PATH_FAST, p, n) == 0);
            session_sent(&a, PATH_FAST, n);
        }
    }
    CHECK(a.unacked_bytes >= FAST_UNACKED && b.stash);
    CHECK(session_input(&b, PATH_LE, le_data, le_len) == 0 && !b.stash);
    for (int i = 0; i < 4; i++)
        while ((n = session_output(&b, PATH_FAST, &p))) {
            CHECK(session_input(&a, PATH_FAST, p, n) == 0);
            session_sent(&b, PATH_FAST, n);
        }
    CHECK(a.unacked_bytes < FAST_ACK);
    unordered = false;
}

int main(int argc, char **argv)
{
    unsigned rounds = argc > 1 ? atoi(argv[1]) : 30;

    slow_only();
    live = true;
    cancelled();
    ahead();
    late();
    for (unsigned s = 1; s <= rounds; s++)
        with_fast(s);
    CHECK(ups > rounds && downs > rounds && stashes && resent);
    session_end(&a, MC_LINK);
    session_end(&b, MC_LINK);
    printf("session: ok (%u times fast, %u broken, %u records sent again)\n", ups, downs, resent);
}
