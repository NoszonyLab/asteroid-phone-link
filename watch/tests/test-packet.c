/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "packet.h"
#include "test.h"

static uint16_t checksum(const uint8_t *p, size_t len, uint32_t acc)
{
    for (; len > 1; p += 2, len -= 2)
        acc += p[0] << 8 | p[1];
    if (len)
        acc += p[0] << 8;
    while (acc >> 16)
        acc = (acc & 0xffff) + (acc >> 16);
    return acc;
}

static void valid(const uint8_t *p, size_t len)
{
    size_t l4 = len - 20;

    CHECK(checksum(p, 20, 0) == 0xffff);
    if (p[9] == 1)
        CHECK(checksum(p + 20, l4, 0) == 0xffff);
    else
        CHECK(checksum(p + 20, l4, checksum(p + 12, 8, 0) + p[9] + l4) == 0xffff);
}

int main(void)
{
    uint8_t buf[1500], out[1500], data[1400];
    struct packet p;

    for (int round = 0; round < 20000; round++) {
        size_t n = rand() % sizeof(data), len;

        for (size_t i = 0; i < n; i++)
            data[i] = rand();
        len = packet_udp(buf, rand(), rand(), rand(), rand(), data, n);
        CHECK(len == 28 + n);
        valid(buf, len);
        CHECK(packet_parse(&p, buf, len) && p.proto == 17 && p.data_len == n && !memcmp(p.data, data, n));
        len = packet_unreachable(out, 0x01020304, 1, buf, len);
        CHECK(len == 56);
        valid(out, len);

        /* a TCP segment with a valid checksum, to be rewritten */
        memset(buf, 0, 40);
        buf[0] = 0x45;
        len = 40 + n % 1000;
        buf[2] = len >> 8;
        buf[3] = len;
        buf[9] = 6;
        for (int i = 12; i < 20; i++)
            buf[i] = rand();
        for (size_t i = 20; i < len; i++)
            buf[i] = rand();
        buf[32] = 5 << 4;
        buf[36] = buf[37] = 0;
        uint16_t ck = ~checksum(buf + 20, len - 20, checksum(buf + 12, 8, 0) + 6 + len - 20);
        buf[36] = ck >> 8;
        buf[37] = ck;
        CHECK(packet_parse(&p, buf, len) && p.proto == 6);
        packet_rewrite(&p, rand(), rand(), rand(), rand());
        valid(buf, len);
        len = packet_rst(out, &p);
        valid(out, len);
        CHECK(out[33] & TCP_RST);

        /* any cut and any noise */
        n = rand() % (len + 1);
        memcpy(data, out, n);
        packet_parse(&p, data, n);
        for (size_t i = 0; i < 64; i++)
            data[i] = rand();
        data[0] = 0x45;
        packet_parse(&p, data, 64);
    }

    {
        static const uint8_t q[] = "\x12\x34\1\0\0\1\0\0\0\0\0\0\3www\7example\3com\0\0\x1c\0\1";
        size_t len = sizeof(q) - 1, n;

        CHECK(dns_type(q, len) == 28);
        n = dns_empty(out, q, len, 0);
        CHECK(n == len && out[0] == 0x12 && out[2] == 0x81 && out[3] == 0x80 && out[5] == 1);
        CHECK(!memcmp(out + 12, q + 12, len - 12));
        for (n = 0; n < len; n++)
            CHECK(!dns_type(q, n) && !dns_empty(out, q, n, 2));
    }
    puts("packet: ok");
}
