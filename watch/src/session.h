/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Numbered records over a byte pipe */
#ifndef SESSION_H
#define SESSION_H
#include "mux.h"

#define REC_HDR 4
#define REC_MAX 2044  /* taken */
#define REC_SEND (MUX_HDR + MUX_DGRAM) /* sent, or less for a smaller MTU */

struct session {
    const char *error;
    uint16_t tx_seq, rx_seq;
    size_t max; /* payload of a record to send */
    struct mux mux;
    uint8_t in[REC_HDR + REC_MAX];
    size_t in_len;
    uint8_t out[REC_HDR + REC_MAX];
    size_t out_len, out_off;
};

void session_init(struct session *s, size_t mtu, const struct mux_ops *ops, void *ctx);
/* 0, or -1 with s->error: close the connection */
int session_input(struct session *s, const uint8_t *p, size_t len);
/* Bytes to send now, at most one record; session_sent() tells how many went */
size_t session_output(struct session *s, const uint8_t **p);
void session_sent(struct session *s, size_t n);
bool session_pending(const struct session *s);
void session_end(struct session *s, uint8_t code);
#endif
