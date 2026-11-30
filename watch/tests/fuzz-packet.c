/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdlib.h>
#include <string.h>

#include "packet.h"

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t len)
{
    uint8_t out[1500], *buf;
    struct packet p;

    if (len > 1500)
        return 0;
    /* exactly sized, so that a byte too many is seen */
    buf = malloc(len + !len);
    memcpy(buf, d, len);
    if (packet_parse(&p, buf, len)) {
        packet_unreachable(out, 1, 1, p.ip, p.len);
        if (p.proto == 6) {
            packet_rst(out, &p);
            packet_rewrite(&p, 1, 2, 3, 4);
        } else if (p.data_len <= 512) {
            dns_type(p.data, p.data_len);
            dns_empty(out, p.data, p.data_len, 2);
        }
    }
    if (len <= 512) {
        dns_type(buf, len);
        dns_empty(out, buf, len, 0);
    }
    free(buf);
    return 0;
}
