/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "packet.h"

#include <string.h>

static uint16_t get16(const uint8_t *p) { return p[0] << 8 | p[1]; }
static uint32_t get32(const uint8_t *p) { return (uint32_t)get16(p) << 16 | get16(p + 2); }
static void put16(uint8_t *p, uint16_t v) { p[0] = v >> 8; p[1] = v; }
static void put32(uint8_t *p, uint32_t v) { put16(p, v >> 16); put16(p + 2, v); }

static uint32_t sum(uint32_t acc, const uint8_t *p, size_t len)
{
    for (; len > 1; p += 2, len -= 2)
        acc += get16(p);
    if (len)
        acc += p[0] << 8;
    return acc;
}

static uint16_t fold(uint32_t acc)
{
    while (acc >> 16)
        acc = (acc & 0xffff) + (acc >> 16);
    return ~acc;
}

static uint16_t l4_sum(const uint8_t *ip, const uint8_t *l4, size_t len)
{
    return fold(sum(sum(ip[9] + len, ip + 12, 8), l4, len));
}

bool packet_parse(struct packet *p, uint8_t *buf, size_t len)
{
    size_t ihl, total, off;

    memset(p, 0, sizeof(*p));
    if (len < 20 || buf[0] >> 4 != 4)
        return false;
    ihl = (buf[0] & 15) * 4;
    total = get16(buf + 2);
    if (ihl < 20 || total < ihl || total > len || (get16(buf + 6) & 0x3fff))
        return false;
    p->ip = buf;
    p->len = total;
    p->proto = buf[9];
    p->src = get32(buf + 12);
    p->dst = get32(buf + 16);
    p->l4 = buf + ihl;
    p->l4_len = total - ihl;
    if (p->proto == 6) {
        if (p->l4_len < 20)
            return false;
        off = (p->l4[12] >> 4) * 4;
        if (off < 20 || off > p->l4_len)
            return false;
        p->seq = get32(p->l4 + 4);
        p->ack = get32(p->l4 + 8);
        p->flags = p->l4[13];
    } else if (p->proto == 17) {
        off = 8;
        if (p->l4_len < off || get16(p->l4 + 4) < off || get16(p->l4 + 4) > p->l4_len)
            return false;
        p->l4_len = get16(p->l4 + 4);
    } else {
        return false;
    }
    p->sport = get16(p->l4);
    p->dport = get16(p->l4 + 2);
    p->data = p->l4 + off;
    p->data_len = p->l4_len - off;
    return true;
}

void packet_rewrite(struct packet *p, uint32_t src, uint16_t sport, uint32_t dst, uint16_t dport)
{
    uint8_t *ck = p->l4 + 16;
    uint32_t acc;

    /* TCP only: UDP is always built anew. RFC 1624 */
    acc = (uint16_t)~get16(ck);
    acc += (uint16_t)~(p->src >> 16) + (uint16_t)~p->src + (uint16_t)~(p->dst >> 16) + (uint16_t)~p->dst +
           (uint16_t)~p->sport + (uint16_t)~p->dport;
    acc += (src >> 16) + (src & 0xffff) + (dst >> 16) + (dst & 0xffff) + sport + dport;
    put16(ck, fold(acc));
    put16(p->l4, p->sport = sport);
    put16(p->l4 + 2, p->dport = dport);
    put32(p->ip + 12, p->src = src);
    put32(p->ip + 16, p->dst = dst);
    put16(p->ip + 10, 0);
    put16(p->ip + 10, fold(sum(0, p->ip, p->l4 - p->ip)));
}

static void ip_head(uint8_t *ip, uint8_t proto, uint32_t src, uint32_t dst, size_t len)
{
    memset(ip, 0, 20);
    ip[0] = 0x45;
    put16(ip + 2, 20 + len);
    ip[6] = 0x40;
    ip[8] = 64;
    ip[9] = proto;
    put32(ip + 12, src);
    put32(ip + 16, dst);
    put16(ip + 10, fold(sum(0, ip, 20)));
}

size_t packet_udp(uint8_t *out, uint32_t src, uint16_t sport, uint32_t dst, uint16_t dport, const uint8_t *data,
                  size_t len)
{
    uint8_t *l4 = out + 20;
    uint16_t ck;

    ip_head(out, 17, src, dst, 8 + len);
    put16(l4, sport);
    put16(l4 + 2, dport);
    put16(l4 + 4, 8 + len);
    put16(l4 + 6, 0);
    memcpy(l4 + 8, data, len);
    ck = l4_sum(out, l4, 8 + len);
    put16(l4 + 6, ck ? ck : 0xffff);
    return 28 + len;
}

size_t packet_rst(uint8_t *out, const struct packet *p)
{
    uint8_t *l4 = out + 20;

    ip_head(out, 6, p->dst, p->src, 20);
    memset(l4, 0, 20);
    put16(l4, p->dport);
    put16(l4 + 2, p->sport);
    l4[12] = 5 << 4;
    if (p->flags & TCP_ACK) {
        put32(l4 + 4, p->ack);
        l4[13] = TCP_RST;
    } else {
        put32(l4 + 8, p->seq + p->data_len + !!(p->flags & TCP_SYN) + !!(p->flags & TCP_FIN));
        l4[13] = TCP_RST | TCP_ACK;
    }
    put16(l4 + 16, l4_sum(out, l4, 20));
    return 40;
}

size_t packet_unreachable(uint8_t *out, uint32_t gw, uint8_t code, const uint8_t *orig, size_t len)
{
    uint8_t *l4 = out + 20;

    if (len > 28)
        len = 28;
    ip_head(out, 1, gw, get32(orig + 12), 8 + len);
    memset(l4, 0, 8);
    l4[0] = 3;
    l4[1] = code;
    memcpy(l4 + 8, orig, len);
    put16(l4 + 2, fold(sum(0, l4, 8 + len)));
    return 28 + len;
}

/* Length of the header and the one question, 0 if it has another form */
static size_t dns_question(const uint8_t *q, size_t len)
{
    size_t at = 12;

    if (len < 12 || (q[2] & 0xf8) || get16(q + 4) != 1)
        return 0;
    for (;;) {
        if (at >= len || q[at] > 63)
            return 0;
        if (!q[at])
            break;
        at += 1 + q[at];
    }
    at += 5;
    return at <= len ? at : 0;
}

uint16_t dns_type(const uint8_t *q, size_t len)
{
    size_t n = dns_question(q, len);

    return n ? get16(q + n - 4) : 0;
}

size_t dns_empty(uint8_t *out, const uint8_t *q, size_t len, uint8_t rcode)
{
    size_t n = dns_question(q, len);

    if (!n)
        return 0;
    memcpy(out, q, n);
    out[2] = 0x80 | (q[2] & 1);
    out[3] = 0x80 | rcode;
    memset(out + 6, 0, 6);
    return n;
}
