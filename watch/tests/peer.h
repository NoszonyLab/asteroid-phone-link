/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Frames as the phone writes them */
#include <stdint.h>

#include "mux.h"

struct peer {
    uint8_t buf[65536];
    size_t len;
};

static inline void peer_frame(struct peer *p, uint8_t type, uint16_t id, const void *data, size_t len)
{
    uint8_t *f = p->buf + p->len;

    CHECK(p->len + MUX_HDR + len <= sizeof(p->buf));
    f[0] = type;
    f[1] = id >> 8;
    f[2] = id;
    f[3] = len >> 8;
    f[4] = len;
    if (len)
        memcpy(f + 5, data, len);
    p->len += MUX_HDR + len;
}

static inline void peer_hello(struct peer *p, uint32_t window, uint16_t streams)
{
    uint8_t h[7] = { MUX_VERSION, window >> 24, window >> 16, window >> 8, window, streams >> 8, streams };

    peer_frame(p, FR_HELLO, 0, h, 7);
}

static inline void peer_window(struct peer *p, uint16_t id, uint32_t n)
{
    uint8_t w[4] = { n >> 24, n >> 16, n >> 8, n };

    peer_frame(p, FR_WINDOW, id, w, 4);
}
