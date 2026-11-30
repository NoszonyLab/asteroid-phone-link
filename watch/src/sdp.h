/* SPDX-License-Identifier: GPL-2.0-or-later */
/* One question of the service discovery protocol: the RFCOMM channel of a service */
#ifndef SDP_H
#define SDP_H
#include <stddef.h>
#include <stdint.h>

#define SDP_PSM 1
#define SDP_REQUEST 64
#define SDP_LISTS 2048

struct sdp {
    uint8_t uuid[16];
    uint16_t id;
    uint8_t state[17]; /* length and contents, for the next part */
    uint8_t lists[SDP_LISTS];
    size_t len;
};

void sdp_init(struct sdp *s, const uint8_t uuid[16]);
size_t sdp_request(struct sdp *s, uint8_t out[SDP_REQUEST]);
/* 1 to 30: the channel; 0: ask again for the rest; -1: no such service, or nonsense */
int sdp_response(struct sdp *s, const uint8_t *p, size_t len);
/* 8-4-4-4-12; 0 or -1 */
int uuid_parse(const char *text, uint8_t uuid[16]);
#endif
