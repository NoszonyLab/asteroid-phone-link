/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PACKET_H
#define PACKET_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define TCP_FIN 1
#define TCP_SYN 2
#define TCP_RST 4
#define TCP_ACK 16

struct packet {
    uint8_t *ip, *l4, *data;
    size_t len, l4_len, data_len;
    uint32_t src, dst;
    uint8_t proto;
    uint16_t sport, dport;
    uint32_t seq, ack;
    uint8_t flags;
};

/* IPv4 with TCP or UDP inside, whole and not a fragment */
bool packet_parse(struct packet *p, uint8_t *buf, size_t len);
/* New addresses and ports, checksums adjusted */
void packet_rewrite(struct packet *p, uint32_t src, uint16_t sport, uint32_t dst, uint16_t dport);
/* out has room for 1500 bytes; the length */
size_t packet_udp(uint8_t *out, uint32_t src, uint16_t sport, uint32_t dst, uint16_t dport, const uint8_t *data,
                  size_t len);
size_t packet_rst(uint8_t *out, const struct packet *p);
/* Unreachable, from gw, about the packet that starts with these bytes */
size_t packet_unreachable(uint8_t *out, uint32_t gw, uint8_t code, const uint8_t *orig, size_t len);

/* Type of a DNS query with one question, 0 if it is something else */
uint16_t dns_type(const uint8_t *q, size_t len);
/* An answer without records; rcode 0 or 2. Returns its length. */
size_t dns_empty(uint8_t *out, const uint8_t *q, size_t len, uint8_t rcode);
#endif
