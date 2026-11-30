/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Streams, datagrams and DNS queries in one ordered byte pipe; see docs/protocol.md */
#ifndef MUX_H
#define MUX_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define MUX_VERSION 1
#define MUX_STREAMS 32
#define MUX_WINDOW 16384u
#define MUX_WINDOW_FAST 65536u /* while the faster transport is in use; and the ring */
#define MUX_FEATURE_FAST 1
#define MUX_FEATURE_ACKS 2 /* confirms the last records of the fast path as well, soon */
#define MUX_DATA 1024
#define MUX_DGRAM 1472
#define MUX_HDR 5
#define MUX_CTL 16384

enum mux_type {
    FR_HELLO = 1, FR_OPEN, FR_OPEN_OK, FR_OPEN_FAIL, FR_DATA, FR_WINDOW, FR_FIN, FR_RESET,
    FR_DGRAM, FR_DNS, FR_DNS_REPLY, FR_POLICY, FR_PING, FR_PONG, FR_CLOSE,
    FR_PAD = 0x80,
};

enum mux_kind { KIND_TCP = 1, KIND_UDP, KIND_SOURCE, KIND_SINK };

enum mux_code {
    MC_OK, MC_REFUSED, MC_UNREACHABLE, MC_TIMEOUT, MC_POLICY, MC_QUOTA, MC_LIMIT, MC_ABORT, MC_LINK,
};

enum mux_policy { POL_ONLINE = 1, POL_METERED = 2 };

struct mux;

struct mux_stream {
    struct mux *mux;
    uint16_t id;
    uint8_t kind;
    bool used, opening;
    bool tx_ready, tx_fin, rx_fin, rx_fin_told;
    uint32_t tx_window, rx_window;
    uint64_t moved; /* both ways */
    uint8_t *ring;
    uint32_t head, len;
    uint32_t arg; /* bytes of KIND_SOURCE */
    void *user;
};

struct mux_ops {
    void (*hello)(void *ctx);
    /* The answer to mux_open(); on failure the stream is gone after the call */
    void (*opened)(void *ctx, struct mux_stream *st, uint8_t code);
    /* The peer opens a test stream; false refuses */
    bool (*incoming)(void *ctx, struct mux_stream *st);
    /* Bytes taken, 0 when full, -1 when the local end is gone */
    ssize_t (*write)(void *ctx, struct mux_stream *st, const uint8_t *p, size_t len);
    /* Bytes, 0 at the end, -1 nothing now, -2 local end is gone */
    ssize_t (*read)(void *ctx, struct mux_stream *st, uint8_t *p, size_t len);
    /* The peer has finished and everything was written */
    void (*fin)(void *ctx, struct mux_stream *st);
    /* Last call for this stream unless the caller has reset it */
    void (*closed)(void *ctx, struct mux_stream *st, uint8_t code);
    void (*dgram)(void *ctx, struct mux_stream *st, const uint8_t *p, size_t len);
    void (*dns_reply)(void *ctx, uint16_t id, const uint8_t *p, size_t len);
    void (*policy)(void *ctx, uint8_t flags, uint32_t kib);
    void (*pong)(void *ctx, const uint8_t cookie[8]);
};

struct mux {
    const struct mux_ops *ops;
    void *ctx;
    bool online;
    const char *error;
    uint16_t next_id;
    uint32_t peer_window;
    uint16_t peer_streams;
    uint8_t peer_features;
    uint32_t window; /* what a stream may have under way to us */
    size_t max;
    unsigned rr;
    struct mux_stream st[MUX_STREAMS];
    uint8_t ctl[MUX_CTL];
    uint32_t ctl_head, ctl_len;
    uint64_t rx_bytes, tx_bytes;
};

/* max: what mux_fill() will be given room for */
void mux_init(struct mux *m, size_t max, uint8_t features, const struct mux_ops *ops, void *ctx);
/* Ends every stream, with closed(code) */
void mux_shutdown(struct mux *m, uint8_t code);
/* 0, or -1 with m->error set: the session has to end */
int mux_input(struct mux *m, const uint8_t *p, size_t len);
size_t mux_fill(struct mux *m, uint8_t *out, size_t max);
bool mux_pending(const struct mux *m);
/* Something to send, and the peer has no window for it */
bool mux_starved(const struct mux *m);

struct mux_stream *mux_open(struct mux *m, uint8_t kind, uint32_t addr, uint16_t port, void *user);
struct mux_stream *mux_open_test(struct mux *m, uint8_t kind, uint32_t bytes, void *user);
void mux_reset(struct mux_stream *st, uint8_t code);
void mux_readable(struct mux_stream *st);
void mux_writable(struct mux_stream *st);
bool mux_want_read(const struct mux_stream *st);
bool mux_dgram(struct mux_stream *st, const uint8_t *p, size_t len);
bool mux_dns(struct mux *m, uint16_t id, const uint8_t *p, size_t len);
bool mux_ping(struct mux *m, const uint8_t cookie[8]);
/* Says nothing */
void mux_pad(struct mux *m, size_t len);
void mux_close(struct mux *m, uint8_t code);
#endif
