/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Numbered records over one byte pipe or, for a while, over a second and faster
 * one. Every record is delivered once and in order, whichever way it came. */
#ifndef SESSION_H
#define SESSION_H
#include "mux.h"

#define REC_HDR 4
#define REC_MAX 2044                     /* taken */
#define REC_SEND (MUX_HDR + MUX_DGRAM)   /* sent, or less for a smaller MTU */
#define REC_CONTROL 0x8000u
#define FAST_UNACKED 65536               /* sent on the fast path and not yet confirmed */
#define FAST_ACK 8192
#define FAST_TOKEN 16

enum path { PATH_LE, PATH_FAST, PATHS };

/* Records without a number; their place has the number that is expected next */
enum control {
    CT_ACK = 1, CT_REQUEST, CT_OFFER, CT_REFUSE, CT_HELLO, CT_READY, CT_CANCEL, CT_RESUME,
};

/* Where the fast path is, as far as records are concerned */
enum fast { FAST_OFF, FAST_HELLO, FAST_ON, FAST_RESUMING };

struct record;

struct session {
    const char *error;
    size_t max; /* payload of a record to send */
    struct mux mux;
    uint16_t tx_seq, rx_seq;
    enum fast fast;
    uint8_t gen; /* of the attempts to get a fast path */
    void (*control)(void *ctx, enum control type, const uint8_t *p, size_t len);
    void *ctx;
    struct {
        uint8_t in[REC_HDR + REC_MAX];
        size_t in_len;
        uint8_t out[REC_HDR + REC_MAX];
        size_t out_len, out_off;
        uint8_t ctl[256];
        size_t ctl_len;
    } path[PATHS];
    /* Sent on the fast path; what is left when it breaks goes out again */
    struct record *unacked, *unacked_last, *resend;
    size_t unacked_bytes, rx_unacked;
    /* Came on the fast path ahead of what is still on its way on the other one */
    struct record *stash;
    size_t stash_bytes;
    uint64_t bytes[PATHS]; /* both ways */
    uint32_t resent;
    uint64_t confirmed; /* bytes of the fast path */
};

void session_init(struct session *s, size_t mtu, uint8_t features, const struct mux_ops *ops,
                  void (*control)(void *ctx, enum control type, const uint8_t *p, size_t len), void *ctx);
/* 0, or -1 with s->error: close everything */
int session_input(struct session *s, enum path path, const uint8_t *p, size_t len);
/* Bytes to send there now, at most one record; session_sent() tells how many went */
size_t session_output(struct session *s, enum path path, const uint8_t **p);
void session_sent(struct session *s, enum path path, size_t n);
bool session_pending(const struct session *s, enum path path);
void session_end(struct session *s, uint8_t code);

void session_control(struct session *s, enum path path, enum control type, const void *p, size_t len);
/* A new connection for the fast path: nothing of an older one is left */
void session_fast_open(struct session *s);
/* The peer has proved itself on the fast path: records go there */
void session_fast_up(struct session *s);
/* Confirms what came, if there is anything */
void session_fast_ack(struct session *s);
/* The fast path is gone, for whatever reason, or the attempt is given up */
void session_fast_down(struct session *s);
#endif
