/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "session.h"

#include <string.h>

static int fail(struct session *s, const char *why)
{
    s->error = why;
    return -1;
}

void session_init(struct session *s, size_t mtu, const struct mux_ops *ops, void *ctx)
{
    memset(s, 0, sizeof(*s));
    s->max = mtu < REC_HDR + REC_SEND ? mtu - REC_HDR : REC_SEND;
    mux_init(&s->mux, s->max, ops, ctx);
}

int session_input(struct session *s, const uint8_t *p, size_t len)
{
    while (len) {
        size_t want = REC_HDR, n;

        if (s->error)
            return -1;
        if (s->in_len >= REC_HDR) {
            want += (size_t)s->in[0] << 8 | s->in[1];
            if (want > sizeof(s->in) || want == REC_HDR)
                return fail(s, "bad record length");
            /* The kernel drops what does not fit the socket's buffer */
            if ((s->in[2] << 8 | s->in[3]) != s->rx_seq)
                return fail(s, "record lost");
        }
        n = want - s->in_len;
        if (n > len)
            n = len;
        memcpy(s->in + s->in_len, p, n);
        s->in_len += n;
        p += n;
        len -= n;
        if (want > REC_HDR && s->in_len == want) {
            s->in_len = 0;
            s->rx_seq++;
            if (mux_input(&s->mux, s->in + REC_HDR, want - REC_HDR) < 0)
                return fail(s, s->mux.error);
        }
    }
    return s->error ? -1 : 0;
}

size_t session_output(struct session *s, const uint8_t **p)
{
    if (s->error)
        return 0;
    if (s->out_off == s->out_len) {
        size_t n = mux_fill(&s->mux, s->out + REC_HDR, s->max);

        s->out_off = s->out_len = 0;
        if (n) {
            s->out[0] = n >> 8;
            s->out[1] = n;
            s->out[2] = s->tx_seq >> 8;
            s->out[3] = s->tx_seq;
            s->tx_seq++;
            s->out_len = REC_HDR + n;
        }
    }
    *p = s->out + s->out_off;
    return s->out_len - s->out_off;
}

void session_sent(struct session *s, size_t n)
{
    s->out_off += n;
}

bool session_pending(const struct session *s)
{
    return !s->error && (s->out_off < s->out_len || mux_pending(&s->mux));
}

void session_end(struct session *s, uint8_t code)
{
    if (!s->error)
        s->error = "closed";
    mux_shutdown(&s->mux, code);
}
