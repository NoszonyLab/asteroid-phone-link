/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "phy.h"

#include <endian.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "ev.h"

#define BTPROTO_HCI 1
#define HCI_CHANNEL_CONTROL 3
#define HCI_DEV_NONE 0xffff
#define OP_GET_PHY 0x0044
#define OP_SET_PHY 0x0045
#define OP_READ_INDEX 0x0003
#define EV_CMD_COMPLETE 0x0001
#define EV_INDEX_ADDED 0x0004
#define EV_NEW_SETTINGS 0x0006
#define SETTING_POWERED 1u
#define PHY_LE_2M (1u << 11 | 1u << 12)

struct sockaddr_hci {
    uint16_t family, dev, channel;
};

struct hdr {
    uint16_t op, index, len;
} __attribute__((packed));

static struct ev ev;

static void cmd(uint16_t op, uint16_t index, const void *p, size_t len)
{
    uint8_t buf[sizeof(struct hdr) + 8];
    struct hdr h = { htole16(op), htole16(index), htole16(len) };

    memcpy(buf, &h, sizeof(h));
    if (len)
        memcpy(buf + sizeof(h), p, len);
    if (write(ev.fd, buf, sizeof(h) + len) < 0)
        fprintf(stderr, "mgmt 0x%04x: %m\n", op);
}

static uint32_t le32(const uint8_t *p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static void on_event(void *arg, uint32_t events)
{
    uint8_t buf[1024], *p = buf + sizeof(struct hdr);
    ssize_t n = read(ev.fd, buf, sizeof(buf));
    struct hdr h;

    (void)arg;
    (void)events;
    if (n < (ssize_t)sizeof(h)) {
        ev_set(&ev, 0);
        return;
    }
    memcpy(&h, buf, sizeof(h));
    n -= sizeof(h);
    if (le16toh(h.op) == EV_INDEX_ADDED) {
        cmd(OP_GET_PHY, le16toh(h.index), NULL, 0);
    } else if (le16toh(h.op) == EV_NEW_SETTINGS && n >= 4 && (le32(p) & SETTING_POWERED)) {
        cmd(OP_GET_PHY, le16toh(h.index), NULL, 0);
    } else if (le16toh(h.op) == EV_CMD_COMPLETE && n >= 3 && !p[2]) {
        uint16_t op = p[0] | p[1] << 8;

        p += 3;
        n -= 3;
        if (op == OP_READ_INDEX && n >= 2) {
            for (int i = 0, count = p[0] | p[1] << 8; i < count && n >= 4 + 2 * i; i++)
                cmd(OP_GET_PHY, p[2 + 2 * i] | p[3 + 2 * i] << 8, NULL, 0);
        } else if (op == OP_GET_PHY && n >= 12) {
            uint32_t supported = le32(p), selected = le32(p + 8), want = selected | (supported & PHY_LE_2M);

            if (want != selected) {
                uint32_t v = htole32(want);

                cmd(OP_SET_PHY, le16toh(h.index), &v, 4);
            }
        }
    }
}

int phy_start(void)
{
    struct sockaddr_hci a = { AF_BLUETOOTH, HCI_DEV_NONE, HCI_CHANNEL_CONTROL };

    ev.fd = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC | SOCK_NONBLOCK, BTPROTO_HCI);
    if (ev.fd < 0)
        return -1;
    if (bind(ev.fd, (struct sockaddr *)&a, sizeof(a)) < 0) {
        close(ev.fd);
        return -1;
    }
    ev.cb = on_event;
    ev_set(&ev, EPOLLIN);
    cmd(OP_READ_INDEX, HCI_DEV_NONE, NULL, 0);
    return 0;
}
