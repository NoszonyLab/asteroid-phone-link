/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "sdp.h"

#include <stdio.h>
#include <string.h>

#define SEARCH_ATTR_REQ 6
#define SEARCH_ATTR_RSP 7
#define ATTR_PROTOCOLS 4
#define UUID_RFCOMM 3
#define DEPTH 6

enum { DE_UINT = 1, DE_UUID = 3, DE_SEQ = 6, DE_ALT = 7 };

static uint16_t get16(const uint8_t *p) { return p[0] << 8 | p[1]; }
static void put16(uint8_t *p, uint16_t v) { p[0] = v >> 8; p[1] = v; }

static int hex(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
}

int uuid_parse(const char *text, uint8_t uuid[16])
{
    for (int i = 0; i < 16; i++) {
        int a, b;

        if ((i == 4 || i == 6 || i == 8 || i == 10) && *text++ != '-')
            return -1;
        if ((a = hex(text[0])) < 0 || (b = hex(text[1])) < 0)
            return -1;
        uuid[i] = a << 4 | b;
        text += 2;
    }
    return *text ? -1 : 0;
}

void sdp_init(struct sdp *s, const uint8_t uuid[16])
{
    memset(s, 0, sizeof(*s));
    memcpy(s->uuid, uuid, 16);
}

size_t sdp_request(struct sdp *s, uint8_t out[SDP_REQUEST])
{
    uint8_t *p = out + 5;

    /* the service: a sequence of one UUID */
    *p++ = 0x35;
    *p++ = 17;
    *p++ = 0x1c;
    memcpy(p, s->uuid, 16);
    p += 16;
    put16(p, SDP_LISTS / 4);
    p += 2;
    /* the attribute */
    *p++ = 0x35;
    *p++ = 3;
    *p++ = 0x09;
    put16(p, ATTR_PROTOCOLS);
    p += 2;
    memcpy(p, s->state, 1 + s->state[0]);
    p += 1 + s->state[0];
    out[0] = SEARCH_ATTR_REQ;
    put16(out + 1, ++s->id);
    put16(out + 3, p - out - 5);
    return p - out;
}

struct de {
    int type;
    const uint8_t *p;
    size_t len;
};

/* The element at *p; NULL-terminated walks end with 0 */
static int element(const uint8_t **p, size_t *left, struct de *e)
{
    size_t head = 1, len;

    if (!*left)
        return 0;
    e->type = **p >> 3;
    switch (**p & 7) {
    case 5: head = 2; break;
    case 6: head = 3; break;
    case 7: head = 5; break;
    }
    if (*left < head)
        return 0;
    switch (head) {
    case 2: len = (*p)[1]; break;
    case 3: len = get16(*p + 1); break;
    case 5:
        if ((*p)[1] || (*p)[2])
            return 0;
        len = get16(*p + 3);
        break;
    default: len = e->type ? (size_t)1 << (**p & 7) : 0;
    }
    if (len > *left - head)
        return 0;
    e->p = *p + head;
    e->len = len;
    *p += head + len;
    *left -= head + len;
    return 1;
}

static int is_rfcomm(const struct de *e)
{
    static const uint8_t base[12] = { 0, 0, 0x10, 0, 0x80, 0, 0, 0x80, 0x5f, 0x9b, 0x34, 0xfb };

    if (e->type != DE_UUID)
        return 0;
    if (e->len == 2)
        return get16(e->p) == UUID_RFCOMM;
    if (e->len == 4 || (e->len == 16 && !memcmp(e->p + 4, base, 12)))
        return !get16(e->p) && get16(e->p + 2) == UUID_RFCOMM;
    return 0;
}

/* The number behind the RFCOMM UUID, at any depth */
static int channel(const uint8_t *p, size_t left, int depth)
{
    struct de e, v;

    while (element(&p, &left, &e)) {
        if (is_rfcomm(&e)) {
            const uint8_t *q = p;
            size_t rest = left;

            if (element(&q, &rest, &v) && v.type == DE_UINT && v.len == 1 && v.p[0] >= 1 && v.p[0] <= 30)
                return v.p[0];
        } else if ((e.type == DE_SEQ || e.type == DE_ALT) && depth < DEPTH) {
            int n = channel(e.p, e.len, depth + 1);

            if (n > 0)
                return n;
        }
    }
    return -1;
}

int sdp_response(struct sdp *s, const uint8_t *p, size_t len)
{
    size_t n, more;

    if (len < 5 || p[0] != SEARCH_ATTR_RSP || get16(p + 1) != s->id || get16(p + 3) != len - 5)
        return -1;
    p += 5;
    len -= 5;
    if (len < 3 || (n = get16(p)) > len - 3 || !n)
        return -1;
    more = p[2 + n];
    if (more > 16 || more != len - 3 - n || n > sizeof(s->lists) - s->len)
        return -1;
    memcpy(s->lists + s->len, p + 2, n);
    s->len += n;
    memcpy(s->state, p + 2 + n, 1 + more);
    return more ? 0 : channel(s->lists, s->len, 0);
}
