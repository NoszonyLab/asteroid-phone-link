/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "mux.h"

#include <stdlib.h>
#include <string.h>

static uint16_t get16(const uint8_t *p) { return p[0] << 8 | p[1]; }
static uint32_t get32(const uint8_t *p) { return (uint32_t)get16(p) << 16 | get16(p + 2); }
static void put16(uint8_t *p, uint16_t v) { p[0] = v >> 8; p[1] = v; }
static void put32(uint8_t *p, uint32_t v) { put16(p, v >> 16); put16(p + 2, v); }

static size_t frame_head(uint8_t *p, uint8_t type, uint16_t id, uint16_t len)
{
    p[0] = type;
    put16(p + 1, id);
    put16(p + 3, len);
    return MUX_HDR;
}

/* Bulky frames leave a quarter of the queue to what a stream needs to end. */
static bool ctl_put(struct mux *m, uint8_t type, uint16_t id, const void *p, size_t len, bool bulk)
{
    uint8_t head[MUX_HDR];
    size_t limit = bulk ? MUX_CTL * 3 / 4 : MUX_CTL;

    if (MUX_HDR + len > m->max || m->ctl_len + MUX_HDR + len > limit) {
        if (!bulk)
            m->error = "control queue full";
        return false;
    }
    if (m->ctl_head + m->ctl_len + MUX_HDR + len > MUX_CTL) {
        memmove(m->ctl, m->ctl + m->ctl_head, m->ctl_len);
        m->ctl_head = 0;
    }
    frame_head(head, type, id, len);
    memcpy(m->ctl + m->ctl_head + m->ctl_len, head, MUX_HDR);
    if (len)
        memcpy(m->ctl + m->ctl_head + m->ctl_len + MUX_HDR, p, len);
    m->ctl_len += MUX_HDR + len;
    return true;
}

void mux_init(struct mux *m, size_t max, uint8_t features, const struct mux_ops *ops, void *ctx)
{
    uint8_t hello[8] = { MUX_VERSION };

    memset(m, 0, sizeof(*m));
    m->ops = ops;
    m->ctx = ctx;
    m->max = max;
    m->next_id = 1;
    m->window = MUX_WINDOW;
    put32(hello + 1, MUX_WINDOW);
    put16(hello + 5, MUX_STREAMS);
    hello[7] = features;
    ctl_put(m, FR_HELLO, 0, hello, sizeof(hello), false);
}

static void stream_free(struct mux_stream *st)
{
    free(st->ring);
    memset(st, 0, sizeof(*st));
}

static void stream_closed(struct mux_stream *st, uint8_t code)
{
    struct mux *m = st->mux;

    m->ops->closed(m->ctx, st, code);
    if (st->used)
        stream_free(st);
}

void mux_shutdown(struct mux *m, uint8_t code)
{
    m->online = false;
    for (int i = 0; i < MUX_STREAMS; i++)
        if (m->st[i].used)
            stream_closed(&m->st[i], code);
}

static struct mux_stream *find(struct mux *m, uint16_t id)
{
    for (int i = 0; i < MUX_STREAMS; i++)
        if (m->st[i].used && m->st[i].id == id)
            return &m->st[i];
    return NULL;
}

static struct mux_stream *stream_new(struct mux *m, uint16_t id, uint8_t kind)
{
    for (int i = 0; i < MUX_STREAMS; i++) {
        struct mux_stream *st = &m->st[i];

        if (st->used)
            continue;
        st->used = true;
        st->mux = m;
        st->id = id;
        st->kind = kind;
        st->tx_window = m->peer_window;
        st->rx_window = MUX_WINDOW;
        return st;
    }
    return NULL;
}

static struct mux_stream *open_common(struct mux *m, uint8_t kind, const uint8_t *p, size_t len, void *user)
{
    struct mux_stream *st;
    unsigned used = 0;

    if (!m->online)
        return NULL;
    for (int i = 0; i < MUX_STREAMS; i++)
        used += m->st[i].used;
    if (used >= m->peer_streams)
        return NULL;
    while (find(m, m->next_id))
        m->next_id += 2;
    if (!(st = stream_new(m, m->next_id, kind)))
        return NULL;
    if (!ctl_put(m, FR_OPEN, st->id, p, len, true)) {
        stream_free(st);
        return NULL;
    }
    m->next_id += 2;
    st->opening = true;
    st->user = user;
    return st;
}

struct mux_stream *mux_open(struct mux *m, uint8_t kind, uint32_t addr, uint16_t port, void *user)
{
    uint8_t p[8];

    p[0] = kind;
    put16(p + 1, port);
    p[3] = 4;
    put32(p + 4, addr);
    return open_common(m, kind, p, sizeof(p), user);
}

struct mux_stream *mux_open_test(struct mux *m, uint8_t kind, uint32_t bytes, void *user)
{
    uint8_t p[5];

    p[0] = kind;
    put32(p + 1, bytes);
    return open_common(m, kind, p, sizeof(p), user);
}

void mux_reset(struct mux_stream *st, uint8_t code)
{
    if (!st->used)
        return;
    ctl_put(st->mux, FR_RESET, st->id, &code, 1, false);
    stream_free(st);
}

void mux_readable(struct mux_stream *st)
{
    st->tx_ready = true;
}

bool mux_want_read(const struct mux_stream *st)
{
    return !st->opening && !st->tx_fin && !st->tx_ready && st->tx_window;
}

static void stream_done(struct mux_stream *st)
{
    if (st->rx_fin && !st->len && !st->rx_fin_told) {
        uint16_t id = st->id;

        st->rx_fin_told = true;
        st->mux->ops->fin(st->mux->ctx, st);
        if (!st->used || st->id != id)
            return;
    }
    if (st->rx_fin_told && st->tx_fin)
        stream_closed(st, MC_OK);
}

/* false when the stream is gone */
static bool consumed(struct mux_stream *st, ssize_t n)
{
    if (n < 0) {
        struct mux *m = st->mux;
        uint8_t code = MC_ABORT;

        ctl_put(m, FR_RESET, st->id, &code, 1, false);
        stream_closed(st, MC_ABORT);
        return false;
    }
    return true;
}

void mux_writable(struct mux_stream *st)
{
    while (st->len) {
        uint32_t n = MUX_WINDOW_FAST - st->head;
        ssize_t w;

        if (n > st->len)
            n = st->len;
        w = st->mux->ops->write(st->mux->ctx, st, st->ring + st->head, n);
        if (!consumed(st, w))
            return;
        if (!w)
            return;
        st->head = (st->head + w) % MUX_WINDOW_FAST;
        st->len -= w;
    }
    stream_done(st);
}

bool mux_dgram(struct mux_stream *st, const uint8_t *p, size_t len)
{
    return len <= MUX_DGRAM && ctl_put(st->mux, FR_DGRAM, st->id, p, len, true);
}

bool mux_dns(struct mux *m, uint16_t id, const uint8_t *p, size_t len)
{
    return m->online && len <= MUX_DGRAM && ctl_put(m, FR_DNS, id, p, len, true);
}

bool mux_ping(struct mux *m, const uint8_t cookie[8])
{
    return m->online && ctl_put(m, FR_PING, 0, cookie, 8, true);
}

void mux_pad(struct mux *m, size_t len)
{
    static const uint8_t nothing[MUX_DATA];

    for (size_t n; len; len -= n) {
        n = len < sizeof(nothing) ? len : sizeof(nothing);
        ctl_put(m, FR_PAD, 0, nothing, n, true);
    }
}

void mux_close(struct mux *m, uint8_t code)
{
    ctl_put(m, FR_CLOSE, 0, &code, 1, false);
}

static int fail(struct mux *m, const char *why)
{
    m->error = why;
    return -1;
}

static int rx_data(struct mux *m, struct mux_stream *st, const uint8_t *p, size_t len)
{
    size_t done = 0;

    if (st->kind == KIND_UDP)
        return fail(m, "data on a datagram stream");
    if (st->rx_fin)
        return fail(m, "data after the end");
    if (len > st->rx_window)
        return fail(m, "window exceeded");
    st->rx_window -= len;
    m->rx_bytes += len;
    st->moved += len;
    if (!st->len) {
        ssize_t w = m->ops->write(m->ctx, st, p, len);

        if (!consumed(st, w))
            return 0;
        done = w;
    }
    if (done < len && !st->ring && !(st->ring = malloc(MUX_WINDOW_FAST))) {
        consumed(st, -1);
        return 0;
    }
    while (done < len) {
        uint32_t at = (st->head + st->len) % MUX_WINDOW_FAST, n = MUX_WINDOW_FAST - at;

        if (n > len - done)
            n = len - done;
        memcpy(st->ring + at, p + done, n);
        st->len += n;
        done += n;
    }
    return 0;
}

static int rx_open(struct mux *m, uint16_t id, const uint8_t *p, size_t len)
{
    struct mux_stream *st;
    uint8_t code = MC_POLICY;

    /* The peer has the even ones and nothing but tests */
    if (id % 2 || !id || find(m, id))
        return fail(m, "bad stream id");
    if (len != 5 || (p[0] != KIND_SOURCE && p[0] != KIND_SINK)) {
        ctl_put(m, FR_OPEN_FAIL, id, &code, 1, false);
        return 0;
    }
    if (!(st = stream_new(m, id, p[0]))) {
        code = MC_LIMIT;
        ctl_put(m, FR_OPEN_FAIL, id, &code, 1, false);
        return 0;
    }
    st->arg = get32(p + 1);
    if (!m->ops->incoming(m->ctx, st)) {
        stream_free(st);
        ctl_put(m, FR_OPEN_FAIL, id, &code, 1, false);
        return 0;
    }
    ctl_put(m, FR_OPEN_OK, id, NULL, 0, false);
    return 0;
}

static int rx_frame(struct mux *m, uint8_t type, uint16_t id, const uint8_t *p, size_t len)
{
    struct mux_stream *st;

    if (!m->online) {
        if (type != FR_HELLO || len < 7 || id)
            return fail(m, "no hello");
        if (p[0] != MUX_VERSION)
            return fail(m, "other version");
        m->peer_window = get32(p + 1);
        m->peer_streams = get16(p + 5);
        m->peer_features = len > 7 ? p[7] : 0;
        if (!m->peer_window || m->peer_window > 1u << 24 || !m->peer_streams)
            return fail(m, "bad hello");
        m->online = true;
        m->ops->hello(m->ctx);
        return 0;
    }

    switch (type) {
    case FR_HELLO:
        return fail(m, "second hello");
    case FR_OPEN:
        return rx_open(m, id, p, len);
    case FR_DNS_REPLY:
        m->rx_bytes += len;
        m->ops->dns_reply(m->ctx, id, p, len);
        return 0;
    case FR_POLICY:
        if (len != 5)
            return fail(m, "bad policy");
        m->ops->policy(m->ctx, p[0], get32(p + 1));
        return 0;
    case FR_PING:
        if (len != 8)
            return fail(m, "bad ping");
        ctl_put(m, FR_PONG, 0, p, 8, true);
        return 0;
    case FR_PONG:
        if (len != 8)
            return fail(m, "bad pong");
        m->ops->pong(m->ctx, p);
        return 0;
    case FR_CLOSE:
        return fail(m, "closed by the peer");
    case FR_DNS:
        return fail(m, "query from the phone");
    default:
        if (type >= 0x80)
            return 0; /* for later versions */
        return fail(m, "unknown frame");
    case FR_OPEN_OK:
    case FR_OPEN_FAIL:
    case FR_DATA:
    case FR_WINDOW:
    case FR_FIN:
    case FR_RESET:
    case FR_DGRAM:
        break;
    }

    /* Lengths are checked before the stream is looked up: frames that crossed a
     * RESET are fine, malformed ones are not. */
    if (((type == FR_OPEN_OK || type == FR_FIN) && len) || ((type == FR_OPEN_FAIL || type == FR_RESET) && len != 1) ||
        (type == FR_WINDOW && len != 4) || (type == FR_DATA && (!len || len > MUX_DATA)) ||
        (type == FR_DGRAM && len > MUX_DGRAM))
        return fail(m, "bad length");
    if (!(st = find(m, id)))
        return 0;

    if (st->opening) {
        if (type == FR_OPEN_OK) {
            st->opening = false;
            m->ops->opened(m->ctx, st, MC_OK);
            return 0;
        }
        if (type == FR_OPEN_FAIL || type == FR_RESET) {
            m->ops->opened(m->ctx, st, p[0] ? p[0] : MC_ABORT);
            if (st->used && st->id == id)
                stream_free(st);
            return 0;
        }
        return fail(m, "data before the stream is open");
    }

    switch (type) {
    case FR_OPEN_OK:
    case FR_OPEN_FAIL:
        return fail(m, "opened twice");
    case FR_DATA:
        return rx_data(m, st, p, len);
    case FR_WINDOW: {
        uint32_t inc = get32(p);

        if (inc > 1u << 24 || st->tx_window + inc > 1u << 25)
            return fail(m, "window overflow");
        st->tx_window += inc;
        return 0;
    }
    case FR_FIN:
        if (st->rx_fin || st->kind == KIND_UDP)
            return fail(m, "bad end");
        st->rx_fin = true;
        stream_done(st);
        return 0;
    case FR_RESET:
        stream_closed(st, p[0] ? p[0] : MC_ABORT);
        return 0;
    case FR_DGRAM:
        if (st->kind != KIND_UDP)
            return fail(m, "datagram on a stream");
        m->rx_bytes += len;
        m->ops->dgram(m->ctx, st, p, len);
        return 0;
    }
    return 0;
}

int mux_input(struct mux *m, const uint8_t *p, size_t len)
{
    while (len) {
        size_t n;

        if (len < MUX_HDR || (n = get16(p + 3)) > len - MUX_HDR)
            return fail(m, "truncated frame");
        if (rx_frame(m, p[0], get16(p + 1), p + MUX_HDR, n) < 0 || m->error)
            return -1;
        p += MUX_HDR + n;
        len -= MUX_HDR + n;
    }
    return 0;
}

/* What can be granted: the window without what is under way or waits here */
static uint32_t window_due(const struct mux_stream *st)
{
    uint32_t target = st->used ? st->mux->window : 0, n = st->rx_window + st->len;

    if (!st->used || st->opening || st->rx_fin || st->kind == KIND_UDP || n >= target || target - n < target / 2)
        return 0;
    return target - n;
}

static bool data_due(const struct mux_stream *st)
{
    return st->used && !st->opening && st->tx_ready && !st->tx_fin && st->tx_window;
}

bool mux_pending(const struct mux *m)
{
    if (m->ctl_len)
        return true;
    for (int i = 0; i < MUX_STREAMS; i++)
        if (window_due(&m->st[i]) || data_due(&m->st[i]))
            return true;
    return false;
}

bool mux_starved(const struct mux *m)
{
    for (int i = 0; i < MUX_STREAMS; i++) {
        const struct mux_stream *st = &m->st[i];

        if (st->used && !st->opening && st->tx_ready && !st->tx_fin && !st->tx_window)
            return true;
    }
    return false;
}

/* One frame of a stream; 0 when there was nothing to send after all */
static size_t fill_stream(struct mux *m, struct mux_stream *st, uint8_t *out, size_t max)
{
    size_t n = max - MUX_HDR;
    uint16_t id = st->id;
    ssize_t r;

    if (n > MUX_DATA)
        n = MUX_DATA;
    if (n > st->tx_window)
        n = st->tx_window;
    r = m->ops->read(m->ctx, st, out + MUX_HDR, n);
    if (r == -1) {
        st->tx_ready = false;
        return 0;
    }
    if (r > 0) {
        st->tx_window -= r;
        st->moved += r;
        m->tx_bytes += r;
        return frame_head(out, FR_DATA, id, r) + r;
    }
    if (r == 0) {
        st->tx_fin = true;
        stream_done(st);
        return frame_head(out, FR_FIN, id, 0);
    }
    stream_closed(st, MC_ABORT);
    out[MUX_HDR] = MC_ABORT;
    return frame_head(out, FR_RESET, id, 1) + 1;
}

size_t mux_fill(struct mux *m, uint8_t *out, size_t max)
{
    size_t at = 0;

    while (m->ctl_len) {
        size_t n = MUX_HDR + get16(m->ctl + m->ctl_head + 3);

        if (at + n > max)
            return at;
        memcpy(out + at, m->ctl + m->ctl_head, n);
        m->ctl_head += n;
        m->ctl_len -= n;
        at += n;
    }
    for (int i = 0; i < MUX_STREAMS; i++) {
        struct mux_stream *st = &m->st[i];
        uint32_t n = window_due(st);

        if (!n)
            continue;
        if (at + MUX_HDR + 4 > max)
            return at;
        at += frame_head(out + at, FR_WINDOW, st->id, 4);
        put32(out + at, n);
        at += 4;
        st->rx_window += n;
    }
    for (int idle = 0; idle < MUX_STREAMS; m->rr = (m->rr + 1) % MUX_STREAMS) {
        struct mux_stream *st = &m->st[m->rr];
        size_t n;

        if (!data_due(st)) {
            idle++;
            continue;
        }
        /* not worth a frame of a few bytes */
        if (max - at < MUX_HDR + 256)
            return at;
        n = fill_stream(m, st, out + at, max - at);
        at += n;
        idle = n ? 0 : idle + 1;
    }
    return at;
}
