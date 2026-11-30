/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Streams against a phone that answers at random speed, with local ends that
 * take and give at random speed; and everything that has to end a session. */
#include "test.h"

#include "mux.h"
#include "peer.h"

#define STREAMS 24

struct end {
    struct mux_stream *st;
    uint32_t to_send, sent, received, expect;
    bool opened, fin, closed;
    uint8_t code;
};

static struct end ends[STREAMS];
static unsigned hellos, policies, pongs, replies, dgrams;
static bool stall;
static bool die_on_write;

static uint8_t pattern(uint32_t i, int salt) { return i * 7 + (i >> 8) + salt; }

static void hello(void *ctx) { (void)ctx; hellos++; }

static void opened(void *ctx, struct mux_stream *st, uint8_t code)
{
    struct end *e = st->user;

    (void)ctx;
    e->opened = code == MC_OK;
    e->code = code;
    if (code)
        e->st = NULL;
    else
        mux_readable(st);
}

static bool incoming(void *ctx, struct mux_stream *st)
{
    (void)ctx;
    st->user = &ends[STREAMS - 1];
    ends[STREAMS - 1].st = st;
    return true;
}

static ssize_t op_write(void *ctx, struct mux_stream *st, const uint8_t *p, size_t len)
{
    struct end *e = st->user;
    size_t n = stall ? 0 : rand() % (len + 1);

    (void)ctx;
    if (die_on_write)
        return -1;
    for (size_t i = 0; i < n; i++)
        CHECK(p[i] == pattern(e->received++, 3));
    return n;
}

static ssize_t op_read(void *ctx, struct mux_stream *st, uint8_t *p, size_t len)
{
    struct end *e = st->user;

    (void)ctx;
    if (e->sent == e->to_send)
        return 0;
    if (rand() % 4 == 0)
        return -1;
    if (len > e->to_send - e->sent)
        len = e->to_send - e->sent;
    len = 1 + rand() % len;
    for (size_t i = 0; i < len; i++)
        p[i] = pattern(e->sent++, 5);
    return len;
}

static void fin(void *ctx, struct mux_stream *st)
{
    struct end *e = st->user;

    (void)ctx;
    CHECK(!e->fin);
    e->fin = true;
}

static void op_closed(void *ctx, struct mux_stream *st, uint8_t code)
{
    struct end *e = st->user;

    (void)ctx;
    CHECK(!e->closed);
    e->closed = true;
    e->code = code;
    e->st = NULL;
}

static void dgram(void *ctx, struct mux_stream *st, const uint8_t *p, size_t len)
{
    (void)ctx, (void)st, (void)p, (void)len;
    dgrams++;
}
static void dns_reply(void *ctx, uint16_t id, const uint8_t *p, size_t len)
{
    (void)ctx, (void)p;
    CHECK(id == 77 && len == 3);
    replies++;
}
static void policy(void *ctx, uint8_t f, uint32_t k) { (void)ctx; CHECK(f == 3 && k == 258); policies++; }
static void pong(void *ctx, const uint8_t c[8]) { (void)ctx; CHECK(c[0] == 9); pongs++; }

static const struct mux_ops ops = { hello, opened, incoming, op_write, op_read, fin, op_closed, dgram, dns_reply,
                                    policy, pong };

static struct mux m;
static struct peer out;

static void fresh(void)
{
    mux_shutdown(&m, MC_LINK);
    memset(ends, 0, sizeof(ends));
    stall = die_on_write = false;
    mux_init(&m, 1408, 0, &ops, NULL);
    out.len = 0;
    peer_hello(&out, 65536, 64);
    CHECK(mux_input(&m, out.buf, out.len) == 0);
    out.len = 0;
}

/* The far end of every stream */
struct far {
    bool open, fin_sent, fin_seen;
    uint32_t window, sent, received, unacked;
};

static struct far fars[STREAMS];
static uint32_t far_total;

static void far_frames(const uint8_t *p, size_t len)
{
    while (len) {
        uint16_t id = p[1] << 8 | p[2];
        size_t n = p[3] << 8 | p[4];
        struct far *f = &fars[id / 2 % STREAMS];

        CHECK(len >= MUX_HDR + n);
        switch (p[0]) {
        case FR_OPEN:
            CHECK(n == 8 && p[5] == KIND_TCP);
            f->open = true;
            f->window = MUX_WINDOW;
            peer_frame(&out, FR_OPEN_OK, id, NULL, 0);
            break;
        case FR_DATA:
            CHECK(f->open && !f->fin_seen && n <= MUX_DATA);
            for (size_t i = 0; i < n; i++)
                CHECK(p[5 + i] == pattern(f->received++, 5));
            f->unacked += n;
            CHECK(f->unacked <= 65536);
            break;
        case FR_WINDOW:
            f->window += (uint32_t)p[5] << 24 | p[6] << 16 | p[7] << 8 | p[8];
            CHECK(f->window <= MUX_WINDOW);
            break;
        case FR_FIN:
            CHECK(!f->fin_seen);
            f->fin_seen = true;
            break;
        case FR_HELLO:
            break;
        default:
            CHECK(!"frame");
        }
        p += MUX_HDR + n;
        len -= MUX_HDR + n;
    }
}

static void transfers(unsigned seed)
{
    unsigned rounds = 0, live;

    srand(seed);
    fresh();
    memset(fars, 0, sizeof(fars));
    far_total = 20000 + rand() % 100000;
    for (int i = 0; i < STREAMS; i++) {
        ends[i].to_send = rand() % 120000;
        ends[i].expect = far_total;
        CHECK((ends[i].st = mux_open(&m, KIND_TCP, 0x01020304, 80, &ends[i])));
    }
    do {
        uint8_t buf[1408];
        size_t n = mux_fill(&m, buf, 300 + rand() % 1100);

        CHECK(!m.error);
        far_frames(buf, n);
        for (int i = 0; i < STREAMS; i++) {
            struct far *f = &fars[i];
            uint16_t id = i * 2 + 1;
            uint8_t data[MUX_DATA];
            uint32_t k = 1 + rand() % MUX_DATA;

            if (!f->open || out.len > 8000)
                continue;
            if (f->unacked && rand() % 3 == 0) {
                peer_window(&out, id, f->unacked);
                f->unacked = 0;
            }
            if (k > f->window)
                k = f->window;
            if (k > far_total - f->sent)
                k = far_total - f->sent;
            if (k) {
                for (uint32_t j = 0; j < k; j++)
                    data[j] = pattern(f->sent++, 3);
                f->window -= k;
                peer_frame(&out, FR_DATA, id, data, k);
            } else if (f->sent == far_total && !f->fin_sent) {
                f->fin_sent = true;
                peer_frame(&out, FR_FIN, id, NULL, 0);
            }
        }
        CHECK(mux_input(&m, out.buf, out.len) == 0);
        out.len = 0;
        live = 0;
        for (int i = 0; i < STREAMS; i++)
            if (ends[i].st) {
                live++;
                mux_readable(ends[i].st);
                mux_writable(ends[i].st);
            }
        CHECK(++rounds < 200000);
    } while (live || mux_pending(&m));
    for (int i = 0; i < STREAMS; i++) {
        CHECK(ends[i].closed && ends[i].code == MC_OK && ends[i].fin);
        CHECK(ends[i].received == far_total && fars[i].received == ends[i].to_send && fars[i].fin_seen);
    }
}

static void dies(const char *why)
{
    CHECK(mux_input(&m, out.buf, out.len) == -1);
    CHECK(m.error);
    if (strcmp(m.error, why)) {
        fprintf(stderr, "got \"%s\", expected \"%s\"\n", m.error, why);
        abort();
    }
}

static struct mux_stream *open_one(bool answer)
{
    struct mux_stream *st;

    fresh();
    CHECK((st = ends[0].st = mux_open(&m, KIND_TCP, 1, 2, &ends[0])));
    if (answer)
        peer_frame(&out, FR_OPEN_OK, 1, NULL, 0);
    return st;
}

static void violations(void)
{
    uint8_t big[2000] = { 0 }, zero8[8] = { 9 }, code = MC_REFUSED;

    mux_init(&m, 1408, 0, &ops, NULL);
    CHECK(!mux_open(&m, KIND_TCP, 1, 2, &ends[0])); /* not before the peer's hello */
    out.len = 0;
    peer_frame(&out, FR_PING, 0, zero8, 8);
    dies("no hello");

    mux_init(&m, 1408, 0, &ops, NULL);
    out.len = 0;
    peer_frame(&out, FR_HELLO, 0, "\2\0\1\0\0\0\1", 7);
    dies("other version");

    mux_init(&m, 1408, 0, &ops, NULL);
    out.len = 0;
    peer_hello(&out, 0, 4);
    dies("bad hello");

    fresh();
    peer_hello(&out, 1, 1);
    dies("second hello");

    open_one(true);
    stall = true;
    for (uint32_t n = 0; n < MUX_WINDOW; n += 1024)
        peer_frame(&out, FR_DATA, 1, big, 1024);
    CHECK(mux_input(&m, out.buf, out.len) == 0);
    CHECK(m.st[0].len == MUX_WINDOW);
    out.len = 0;
    peer_frame(&out, FR_DATA, 1, big, 1);
    dies("window exceeded");

    open_one(false);
    peer_frame(&out, FR_DATA, 1, big, 1);
    dies("data before the stream is open");

    open_one(true);
    peer_frame(&out, FR_OPEN_OK, 1, NULL, 0);
    dies("opened twice");

    open_one(true);
    peer_frame(&out, FR_DATA, 1, big, 0);
    dies("bad length");

    open_one(true);
    peer_frame(&out, FR_DATA, 1, big, 1025);
    dies("bad length");

    open_one(true);
    peer_frame(&out, FR_FIN, 1, NULL, 0);
    peer_frame(&out, FR_FIN, 1, NULL, 0);
    dies("bad end");

    open_one(true);
    peer_window(&out, 1, 0xffffffff);
    dies("window overflow");

    open_one(true);
    peer_frame(&out, FR_DGRAM, 1, big, 5);
    dies("datagram on a stream");

    fresh();
    peer_frame(&out, FR_OPEN, 1, "\3\0\0\0\1", 5); /* the watch's ids */
    dies("bad stream id");

    fresh();
    peer_frame(&out, 0x50, 0, NULL, 0);
    dies("unknown frame");

    fresh();
    peer_frame(&out, FR_DATA, 9, big, 100);
    out.len -= 1;
    dies("truncated frame");

    fresh();
    peer_frame(&out, FR_CLOSE, 0, &code, 1);
    dies("closed by the peer");

    /* the phone cannot make the watch connect anywhere */
    fresh();
    peer_frame(&out, FR_OPEN, 2, "\1\0\x50\4\1\2\3\4", 8);
    CHECK(mux_input(&m, out.buf, out.len) == 0);
    {
        uint8_t buf[100];
        size_t n = mux_fill(&m, buf, sizeof(buf));

        CHECK(n == 13 + 6 && buf[13] == FR_OPEN_FAIL && buf[18] == MC_POLICY);
    }

    /* a flood that nobody reads ends the session, memory is bounded */
    fresh();
    for (int i = 0; i < 4000; i++)
        peer_frame(&out, FR_OPEN, 2, "\1", 1);
    dies("control queue full");
    fresh();
    for (int i = 0; i < 4000; i++)
        peer_frame(&out, FR_PING, 0, zero8, 8);
    CHECK(mux_input(&m, out.buf, out.len) == 0 && m.ctl_len <= MUX_CTL * 3 / 4);
}

static void endings(void)
{
    uint8_t code = MC_REFUSED, big[2000] = { 0 }, buf[1408];
    struct mux_stream *st;
    size_t n;

    open_one(false);
    peer_frame(&out, FR_OPEN_FAIL, 1, &code, 1);
    CHECK(mux_input(&m, out.buf, out.len) == 0);
    CHECK(!ends[0].opened && ends[0].code == MC_REFUSED && !m.st[0].used);

    open_one(true);
    peer_frame(&out, FR_RESET, 1, &code, 1);
    peer_frame(&out, FR_DATA, 1, big, 10); /* crossed */
    CHECK(mux_input(&m, out.buf, out.len) == 0);
    CHECK(ends[0].closed && ends[0].code == MC_REFUSED && !m.st[0].used);

    /* the local end disappears */
    open_one(true);
    die_on_write = true;
    peer_frame(&out, FR_DATA, 1, big, 10);
    peer_frame(&out, FR_DATA, 1, big, 10);
    CHECK(mux_input(&m, out.buf, out.len) == 0);
    CHECK(ends[0].closed && ends[0].code == MC_ABORT);
    n = mux_fill(&m, buf, sizeof(buf));
    CHECK(n >= 6 && buf[n - 6] == FR_RESET);

    st = open_one(true);
    CHECK(mux_input(&m, out.buf, out.len) == 0);
    mux_reset(st, MC_ABORT);
    mux_reset(st, MC_ABORT);
    CHECK(!ends[0].closed && !m.st[0].used);

    /* the link drops: everything is told once */
    fresh();
    for (int i = 0; i < STREAMS; i++)
        CHECK(mux_open(&m, i % 2 ? KIND_TCP : KIND_UDP, 1, 2, &ends[i]));
    mux_shutdown(&m, MC_LINK);
    for (int i = 0; i < STREAMS; i++)
        CHECK(ends[i].closed && ends[i].code == MC_LINK);
    CHECK(!mux_open(&m, KIND_TCP, 1, 2, &ends[0]));

    /* limits: ours and the peer's */
    fresh();
    for (int i = 0; i < MUX_STREAMS; i++)
        CHECK(mux_open(&m, KIND_UDP, 1, 2, &ends[0]));
    CHECK(!mux_open(&m, KIND_UDP, 1, 2, &ends[0]));
    for (int i = 0; i < MUX_STREAMS; i++)
        m.st[i].used = false;
    mux_init(&m, 1408, 0, &ops, NULL);
    out.len = 0;
    peer_hello(&out, 65536, 2);
    CHECK(mux_input(&m, out.buf, out.len) == 0);
    CHECK(mux_open(&m, KIND_UDP, 1, 2, &ends[0]) && mux_open(&m, KIND_UDP, 1, 2, &ends[1]));
    CHECK(!mux_open(&m, KIND_UDP, 1, 2, &ends[0]));

    /* ids come round without meeting a live stream */
    mux_shutdown(&m, MC_LINK);
    memset(ends, 0, sizeof(ends));
    mux_init(&m, 1408, 0, &ops, NULL);
    out.len = 0;
    peer_hello(&out, 65536, 64);
    CHECK(mux_input(&m, out.buf, out.len) == 0);
    st = mux_open(&m, KIND_UDP, 1, 2, &ends[0]);
    for (int i = 0; i < 70000; i++) {
        struct mux_stream *t = mux_open(&m, KIND_UDP, 1, 2, &ends[1]);

        CHECK(t && t->id % 2 && t->id != st->id);
        mux_reset(t, MC_ABORT);
        CHECK(!m.error);
        while (mux_fill(&m, buf, sizeof(buf)))
            ;
    }
}

static void others(void)
{
    uint8_t cookie[8] = { 9 }, buf[1408];
    size_t n;

    fresh();
    mux_fill(&m, buf, sizeof(buf));
    CHECK(mux_dns(&m, 77, (const uint8_t *)"abc", 3) && mux_ping(&m, cookie));
    n = mux_fill(&m, buf, sizeof(buf));
    CHECK(n == 8 + 13 && buf[0] == FR_DNS && buf[8] == FR_PING);
    peer_frame(&out, FR_DNS_REPLY, 77, "xyz", 3);
    peer_frame(&out, FR_PONG, 0, cookie, 8);
    peer_frame(&out, FR_POLICY, 0, "\3\0\0\1\2", 5);
    peer_frame(&out, 0x80, 0, "future", 6);
    CHECK(mux_input(&m, out.buf, out.len) == 0);
    CHECK(replies == 1 && pongs == 1 && policies == 1);
    /* a full queue drops datagrams and keeps room for the rest */
    ends[0].st = mux_open(&m, KIND_UDP, 1, 2, &ends[0]);
    for (n = 0; mux_dgram(ends[0].st, buf, 1400); n++)
        ;
    CHECK(n > 5 && n < 12);
    mux_reset(ends[0].st, MC_ABORT);
    CHECK(!m.error);

    /* the largest packet goes through, and what does not fit a record does not block it */
    fresh();
    m.max = 600;
    CHECK(!mux_dns(&m, 1, buf, 600) && mux_dns(&m, 2, buf, 595));
    n = mux_fill(&m, buf, 600);
    n += mux_fill(&m, buf, 600);
    CHECK(n == 13 + 600 && !m.ctl_len);
}

int main(int argc, char **argv)
{
    unsigned rounds = argc > 1 ? atoi(argv[1]) : 30;

    for (unsigned s = 1; s <= rounds; s++)
        transfers(s);
    violations();
    endings();
    others();
    mux_shutdown(&m, MC_LINK);
    puts("mux: ok");
}
