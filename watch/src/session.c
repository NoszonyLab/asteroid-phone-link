/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "session.h"

#include <stdlib.h>
#include <string.h>

struct record {
    struct record *next;
    uint16_t seq;
    size_t len;
    uint8_t data[];
};

static int fail(struct session *s, const char *why)
{
    if (!s->error)
        s->error = why;
    return -1;
}

void session_init(struct session *s, size_t mtu, uint8_t features, const struct mux_ops *ops,
                  void (*control)(void *ctx, enum control type, const uint8_t *p, size_t len), void *ctx)
{
    memset(s, 0, sizeof(*s));
    s->max = mtu < REC_HDR + REC_SEND ? mtu - REC_HDR : REC_SEND;
    s->control = control;
    s->ctx = ctx;
    mux_init(&s->mux, s->max, features, ops, ctx);
}

static void free_list(struct record **list)
{
    while (*list) {
        struct record *r = *list;

        *list = r->next;
        free(r);
    }
}

static struct record *record_new(uint16_t seq, const uint8_t *p, size_t len)
{
    struct record *r = malloc(sizeof(*r) + len);

    if (r) {
        r->next = NULL;
        r->seq = seq;
        r->len = len;
        memcpy(r->data, p, len);
    }
    return r;
}

static void head(uint8_t *p, uint16_t len, uint16_t seq)
{
    p[0] = len >> 8;
    p[1] = len;
    p[2] = seq >> 8;
    p[3] = seq;
}

void session_control(struct session *s, enum path path, enum control type, const void *p, size_t len)
{
    uint8_t *c = s->path[path].ctl + s->path[path].ctl_len;

    if (s->path[path].ctl_len + REC_HDR + 1 + len > sizeof(s->path[path].ctl)) {
        fail(s, "control queue full");
        return;
    }
    head(c, REC_CONTROL | (1 + len), s->rx_seq);
    c[REC_HDR] = type;
    if (len)
        memcpy(c + REC_HDR + 1, p, len);
    s->path[path].ctl_len += REC_HDR + 1 + len;
}

static void acked(struct session *s, uint16_t next)
{
    while (s->unacked && (int16_t)(s->unacked->seq - next) < 0) {
        struct record *r = s->unacked;

        if (s->resend == r)
            s->resend = r->next;
        s->unacked = r->next;
        s->unacked_bytes -= r->len;
        s->confirmed += r->len;
        free(r);
    }
    if (!s->unacked)
        s->unacked_last = NULL;
}

void session_fast_up(struct session *s)
{
    s->fast = FAST_ON;
    s->mux.window = MUX_WINDOW_FAST;
    s->rx_unacked = 0;
}

static void path_clear(struct session *s, enum path path)
{
    s->path[path].in_len = s->path[path].out_len = s->path[path].out_off = s->path[path].ctl_len = 0;
}

void session_fast_open(struct session *s)
{
    path_clear(s, PATH_FAST);
}

void session_fast_down(struct session *s)
{
    if (s->fast != FAST_ON && s->fast != FAST_HELLO)
        return;
    s->fast = FAST_RESUMING;
    s->mux.window = MUX_WINDOW;
    path_clear(s, PATH_FAST);
    free_list(&s->stash);
    s->stash_bytes = 0;
    session_control(s, PATH_LE, CT_RESUME, &s->gen, 1);
}

static void resume(struct session *s, uint16_t next)
{
    session_fast_down(s);
    if (s->fast == FAST_OFF) {
        /* it never was one here, the peer wants to be sure */
        session_control(s, PATH_LE, CT_RESUME, &s->gen, 1);
        return;
    }
    acked(s, next);
    for (struct record *r = s->unacked; r; r = r->next)
        s->resent++;
    s->resend = s->unacked;
    s->fast = FAST_OFF;
}

static int rx_control(struct session *s, enum path path, const uint8_t *p, size_t len, uint16_t next)
{
    uint16_t span = s->tx_seq - next;

    /* not before the greeting */
    if (path == PATH_FAST && s->fast != FAST_ON && (p[0] == CT_ACK || p[0] == CT_RESUME))
        return fail(s, "no greeting");

    if (span > 0x4000)
        return fail(s, "bad confirmation");
    switch (p[0]) {
    case CT_ACK:
        acked(s, next);
        return 0;
    case CT_RESUME:
        if (len < 2)
            return fail(s, "bad control");
        if (p[1] == s->gen) {
            s->control(s->ctx, CT_RESUME, p + 1, len - 1);
            resume(s, next);
        }
        return 0;
    default:
        s->control(s->ctx, p[0], p + 1, len - 1);
        return s->error ? -1 : 0;
    }
}

static int deliver(struct session *s, const uint8_t *p, size_t len)
{
    s->rx_seq++;
    if (mux_input(&s->mux, p, len) < 0)
        return fail(s, s->mux.error);
    return 0;
}

void session_fast_ack(struct session *s)
{
    if (!s->rx_unacked || s->fast != FAST_ON)
        return;
    s->rx_unacked = 0;
    session_control(s, PATH_FAST, CT_ACK, NULL, 0);
}

static int rx_record(struct session *s, enum path path, const uint8_t *p, size_t len, uint16_t seq)
{
    int16_t ahead = seq - s->rx_seq;

    if (path == PATH_FAST && s->fast != FAST_ON)
        return fail(s, "data on a path that is not open");
    if (ahead < 0) {
        /* sent again although it had come */
        if (s->gen)
            return 0;
        return fail(s, "record lost");
    }
    if (ahead > 0) {
        struct record **at = &s->stash;

        if (path != PATH_FAST)
            return fail(s, "record lost");
        if (s->stash_bytes + len > 2 * FAST_UNACKED)
            return fail(s, "too much ahead");
        while (*at && (int16_t)((*at)->seq - seq) < 0)
            at = &(*at)->next;
        if (*at && (*at)->seq == seq)
            return 0;
        struct record *r = record_new(seq, p, len);

        if (!r)
            return fail(s, "no memory");
        r->next = *at;
        *at = r;
        s->stash_bytes += len;
        return 0;
    }
    /* counted when it is delivered: only then a confirmation says something */
    if (path == PATH_FAST)
        s->rx_unacked += REC_HDR + len;
    if (deliver(s, p, len) < 0)
        return -1;
    while (s->stash && s->stash->seq == s->rx_seq) {
        struct record *r = s->stash;
        int err;

        s->stash = r->next;
        s->stash_bytes -= r->len;
        s->rx_unacked += REC_HDR + r->len;
        err = deliver(s, r->data, r->len);
        free(r);
        if (err < 0)
            return -1;
    }
    if (s->rx_unacked >= FAST_ACK)
        session_fast_ack(s);
    return 0;
}

int session_input(struct session *s, enum path path, const uint8_t *p, size_t len)
{
    uint8_t *in = s->path[path].in;

    s->bytes[path] += len;
    while (len) {
        size_t *have = &s->path[path].in_len, want = REC_HDR, n;
        uint16_t size = 0, seq = 0;

        if (s->error)
            return -1;
        if (*have >= REC_HDR) {
            size = in[0] << 8 | in[1];
            seq = in[2] << 8 | in[3];
            want += size & ~REC_CONTROL;
            if (want > REC_HDR + REC_MAX || want == REC_HDR)
                return fail(s, "bad record length");
            /* The kernel drops what does not fit the socket's buffer */
            if (path == PATH_LE && !(size & REC_CONTROL) && !s->gen && seq != s->rx_seq)
                return fail(s, "record lost");
        }
        n = want - *have;
        if (n > len)
            n = len;
        memcpy(in + *have, p, n);
        *have += n;
        p += n;
        len -= n;
        if (want > REC_HDR && *have == want) {
            int err;

            *have = 0;
            if (size & REC_CONTROL)
                err = rx_control(s, path, in + REC_HDR, want - REC_HDR, seq);
            else
                err = rx_record(s, path, in + REC_HDR, want - REC_HDR, seq);
            if (err < 0)
                return -1;
            /* a control record can have closed the path */
            if (path == PATH_FAST && s->fast != FAST_ON && s->fast != FAST_HELLO)
                return 0;
        }
    }
    return s->error ? -1 : 0;
}

/* The next whole record for a path, in its out buffer; its length */
static size_t next_record(struct session *s, enum path path)
{
    uint8_t *out = s->path[path].out;
    size_t n;

    if (s->path[path].ctl_len) {
        n = s->path[path].ctl_len;
        memcpy(out, s->path[path].ctl, n);
        s->path[path].ctl_len = 0;
        return n;
    }
    if (path == PATH_LE && s->resend) {
        struct record *r = s->resend;

        n = r->len;
        memcpy(out, r->data, n);
        acked(s, r->seq + 1);
        return n;
    }
    if (s->fast == FAST_RESUMING || path != (s->fast == FAST_ON ? PATH_FAST : PATH_LE))
        return 0;
    if (path == PATH_FAST && s->unacked_bytes >= FAST_UNACKED)
        return 0;
    n = mux_fill(&s->mux, out + REC_HDR, s->max);
    if (!n)
        return 0;
    head(out, n, s->tx_seq);
    n += REC_HDR;
    if (path == PATH_FAST) {
        struct record *r = record_new(s->tx_seq, out, n);

        if (!r) {
            fail(s, "no memory");
            return 0;
        }
        if (s->unacked_last)
            s->unacked_last->next = r;
        else
            s->unacked = r;
        s->unacked_last = r;
        s->unacked_bytes += n;
    }
    s->tx_seq++;
    return n;
}

size_t session_output(struct session *s, enum path path, const uint8_t **p)
{
    if (s->error)
        return 0;
    if (s->path[path].out_off == s->path[path].out_len) {
        s->path[path].out_off = 0;
        s->path[path].out_len = next_record(s, path);
    }
    *p = s->path[path].out + s->path[path].out_off;
    return s->path[path].out_len - s->path[path].out_off;
}

void session_sent(struct session *s, enum path path, size_t n)
{
    s->path[path].out_off += n;
    s->bytes[path] += n;
}

bool session_pending(const struct session *s, enum path path)
{
    if (s->error)
        return false;
    if (s->path[path].out_off < s->path[path].out_len || s->path[path].ctl_len)
        return true;
    if (path == PATH_LE && s->resend)
        return true;
    if (s->fast == FAST_RESUMING || path != (s->fast == FAST_ON ? PATH_FAST : PATH_LE))
        return false;
    return (path == PATH_LE || s->unacked_bytes < FAST_UNACKED) && mux_pending(&s->mux);
}

void session_end(struct session *s, uint8_t code)
{
    if (!s->error)
        s->error = "closed";
    mux_shutdown(&s->mux, code);
    free_list(&s->unacked);
    free_list(&s->stash);
    s->unacked_last = s->resend = NULL;
}
