/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdlib.h>
#include <string.h>

#include "sdp.h"

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t len)
{
    static struct sdp s;
    uint8_t req[SDP_REQUEST];

    sdp_init(&s, (const uint8_t *)"0123456789abcdef");
    while (len > 1) {
        size_t n = d[0] < len - 1 ? d[0] : len - 1;
        uint8_t *buf = malloc(n + 5);

        sdp_request(&s, req);
        /* a header that fits, the rest is free */
        buf[0] = 7;
        buf[1] = s.id >> 8;
        buf[2] = s.id;
        buf[3] = n >> 8;
        buf[4] = n;
        memcpy(buf + 5, d + 1, n);
        int r = sdp_response(&s, buf, n + 5);
        free(buf);
        if (r)
            break;
        d += 1 + n;
        len -= 1 + n;
    }
    return 0;
}
