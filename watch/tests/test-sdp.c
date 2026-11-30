/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "sdp.h"
#include "test.h"

static const char *const uuid_text = "00004002-0000-0000-0000-00a57e401d05";

static size_t answer(uint8_t *out, uint16_t id, const uint8_t *lists, size_t len, const uint8_t *state)
{
    out[0] = 7;
    out[1] = id >> 8;
    out[2] = id;
    out[3] = (len + 3 + state[0]) >> 8;
    out[4] = len + 3 + state[0];
    out[5] = len >> 8;
    out[6] = len;
    memcpy(out + 7, lists, len);
    memcpy(out + 7 + len, state, 1 + state[0]);
    return 8 + len + state[0];
}

int main(void)
{
    /* one record: protocol descriptors L2CAP, RFCOMM channel 5 */
    static const uint8_t one[] = { 0x35, 0x13, 0x35, 0x11, 0x09, 0, 4, 0x35, 0x0c, 0x35, 3, 0x19, 1, 0,
                                   0x35, 5, 0x19, 0, 3, 0x08, 5 };
    /* the same with the long form of the UUID and alternatives around it */
    static const uint8_t two[] = { 0x36, 0, 0x23, 0x35, 0x21, 0x09, 0, 4, 0x3d, 0x1c, 0x35, 0x1a, 0x35, 3, 0x19, 1, 0,
                                   0x35, 0x13, 0x1c, 0, 0, 0, 3, 0, 0, 0x10, 0, 0x80, 0, 0, 0x80, 0x5f, 0x9b, 0x34,
                                   0xfb, 0x08, 9 };
    static const uint8_t none[] = { 0x35, 0 }, no_channel[] = { 0x35, 7, 0x35, 5, 0x19, 0, 3, 0x09, 0 };
    static const uint8_t done[] = { 0 };
    uint8_t uuid[16], req[SDP_REQUEST], rsp[3000], state[17] = { 8, 1, 2, 3, 4, 5, 6, 7, 8 };
    struct sdp s;
    size_t n;

    CHECK(!uuid_parse(uuid_text, uuid) && uuid[2] == 0x40 && uuid[15] == 5);
    CHECK(uuid_parse("00004002-0000-0000-0000-00a57e401d0", uuid) && uuid_parse("", uuid));
    CHECK(uuid_parse("00004002-0000-0000-0000-00a57e401d05x", uuid) && uuid_parse("0000400200000000000000a57e401d05", uuid));
    uuid_parse(uuid_text, uuid);

    sdp_init(&s, uuid);
    n = sdp_request(&s, req);
    CHECK(n == 5 + 19 + 2 + 5 + 1 && req[0] == 6 && req[4] == n - 5 && !memcmp(req + 8, uuid, 16));
    CHECK(sdp_response(&s, rsp, answer(rsp, 1, one, sizeof(one), done)) == 5);

    sdp_init(&s, uuid);
    sdp_request(&s, req);
    n = answer(rsp, 1, two, sizeof(two), done);
    CHECK(sdp_response(&s, rsp, n) == 9);

    /* in parts */
    sdp_init(&s, uuid);
    sdp_request(&s, req);
    CHECK(sdp_response(&s, rsp, answer(rsp, 1, one, 10, state)) == 0);
    n = sdp_request(&s, req);
    CHECK(n == 5 + 19 + 2 + 5 + 9 && !memcmp(req + n - 9, state, 9));
    CHECK(sdp_response(&s, rsp, answer(rsp, 2, one + 10, sizeof(one) - 10, done)) == 5);

    /* nothing there, another id, an error, too much */
    sdp_init(&s, uuid);
    sdp_request(&s, req);
    CHECK(sdp_response(&s, rsp, answer(rsp, 1, none, sizeof(none), done)) == -1);
    sdp_init(&s, uuid);
    sdp_request(&s, req);
    CHECK(sdp_response(&s, rsp, answer(rsp, 1, no_channel, sizeof(no_channel), done)) == -1);
    sdp_init(&s, uuid);
    sdp_request(&s, req);
    CHECK(sdp_response(&s, rsp, answer(rsp, 7, one, sizeof(one), done)) == -1);
    CHECK(sdp_response(&s, (const uint8_t *)"\1\0\1\0\2\0\2", 7) == -1);
    for (int i = 0; i < 10; i++) {
        uint8_t big[500] = { 0 };

        n = answer(rsp, s.id, big, sizeof(big), state);
        if (sdp_response(&s, rsp, n) < 0)
            break;
        CHECK(i < 5);
    }
    /* every cut */
    for (size_t cut = 0; cut < sizeof(one) + 8; cut++) {
        sdp_init(&s, uuid);
        sdp_request(&s, req);
        n = answer(rsp, 1, one, sizeof(one), done);
        CHECK((sdp_response(&s, rsp, cut) == 5) == (cut == n));
    }
    puts("sdp: ok");
}
