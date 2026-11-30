/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "hci.h"

#include <endian.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#include "ev.h"
#include "fast.h"
#include "plink.h"

#define BTPROTO_HCI 1
#define HCI_CHANNEL_RAW 0
#define HCI_CHANNEL_CONTROL 3
#define HCI_DEV_NONE 0xffff
#define SOL_HCI 0
#define HCI_FILTER 2
#define SOL_L2CAP 6
#define L2CAP_CONNINFO 2
#define HCIGETDEVINFO _IOR('H', 211, int)

/* management */
#define OP_READ_INDEX 0x0003
#define OP_PIN_NEG 0x0017
#define OP_CONFIRM_NEG 0x001d
#define OP_PASSKEY_NEG 0x001f
#define OP_DISCONNECT 0x0014
#define OP_ADD_DEVICE 0x0033
#define OP_REMOVE_DEVICE 0x0034
#define OP_GET_PHY 0x0044
#define OP_SET_PHY 0x0045
#define OP_GET_CONN_INFO 0x0031
#define EV_CMD_COMPLETE 0x0001
#define EV_CMD_STATUS 0x0002
#define EV_INDEX_ADDED 0x0004
#define EV_NEW_SETTINGS 0x0006
#define EV_PIN_CODE 0x000e
#define EV_USER_CONFIRM 0x000f
#define EV_USER_PASSKEY 0x0010
#define EV_AUTH_FAILED 0x0011
#define EV_PASSKEY 0x0017
#define STATUS_AUTH_FAILED 5
#define EV_DEVICE_ADDED 0x001a
#define SETTING_POWERED 1u
#define PHY_LE_2M (1u << 11 | 1u << 12)
#define BDADDR_BREDR 0
#define BDADDR_LE_PUBLIC 1

/* HCI */
#define PKT_COMMAND 1
#define PKT_EVENT 4
#define EVT_DISCONNECTED 0x05
#define EVT_CMD_COMPLETE 0x0e
#define EVT_CMD_STATUS 0x0f
#define EVT_ROLE_CHANGE 0x12
#define EVT_COMPLETED 0x13
#define EVT_MODE_CHANGE 0x14
#define EVT_LE_META 0x3e
#define LE_CONN 0x01
#define LE_CONN_UPDATE 0x03
#define LE_DATA_LEN 0x07
#define LE_ENH_CONN 0x0a
#define LE_PHY 0x0c
#define OP_DISCONNECT_HCI 0x0406
#define OP_EXIT_SNIFF 0x0804
#define OP_ROLE 0x0809
#define OP_LINK_POLICY 0x080d
#define POLICY_ROLE_SWITCH 1 /* and no hold, sniff or park */
#define OP_LE_READ_BUFFERS 0x2002
#define OP_LE_CONN_UPDATE 0x2013
#define OP_LE_READ_PHY 0x2030
#define OP_LE_SET_PHY 0x2032

/* 11.25 to 15 ms, the phone's own idea of a high priority */
#define FAST_MIN 9
#define FAST_MAX 12
/* if the phone does not want that */
#define FAIR_MIN 12
#define FAIR_MAX 24
#define HURRY_MS 3000
/* of a packet of 230 bytes, 2 are the length of the SDU */
#define CREDIT_BYTES 228
#define CONNS 4

struct sockaddr_hci {
    uint16_t family, dev, channel;
};

struct hci_filter {
    uint32_t type_mask, event_mask[2];
    uint16_t opcode;
};

struct mgmt_hdr {
    uint16_t op, index, len;
} __attribute__((packed));

struct l2cap_conninfo {
    uint16_t handle;
    uint8_t dev_class[3];
};

struct conn {
    bool used;
    uint16_t handle, interval, latency;
    uint8_t tx_phy, rx_phy;
    uint16_t tx_len, rx_len;
};

static struct ev mgmt, raw;
static struct conn conns[CONNS];
static struct conn *phone;
static int64_t hurried;
static unsigned hurries;
static uint16_t buf_len, buf_count;
static bool buf_known;
static int rssi; /* 0: not known */
static int acl = -1;
static int acl_mode, acl_role = -1;
static uint16_t acl_sniff;
static unsigned sniffs;
static bool counting;
static unsigned sent_le, sent_acl;
static uint16_t dev = HCI_DEV_NONE;
static uint8_t no_page[6];
static bool no_page_set, no_page_removed;

static uint16_t le16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return le16(p) | (uint32_t)le16(p + 2) << 16; }

static void mgmt_cmd(uint16_t op, uint16_t index, const void *p, size_t len)
{
    uint8_t buf[sizeof(struct mgmt_hdr) + 8];
    struct mgmt_hdr h = { htole16(op), htole16(index), htole16(len) };

    memcpy(buf, &h, sizeof(h));
    if (len)
        memcpy(buf + sizeof(h), p, len);
    if (write(mgmt.fd, buf, sizeof(h) + len) < 0)
        fprintf(stderr, "mgmt 0x%04x: %m\n", op);
}

static void command(uint16_t op, const void *p, uint8_t len)
{
    uint8_t buf[4 + 32] = { PKT_COMMAND, op, op >> 8, len };

    if (raw.fd < 0)
        return;
    if (len)
        memcpy(buf + 4, p, len);
    if (write(raw.fd, buf, 4 + len) < 0)
        fprintf(stderr, "hci 0x%04x: %m\n", op);
}

static void raw_close(void);
static int filter(void);

static struct conn *find(uint16_t handle, bool create)
{
    struct conn *c;

    handle &= 0xfff;
    for (int i = 0; i < CONNS; i++)
        if (conns[i].used && conns[i].handle == handle)
            return &conns[i];
    if (!create)
        return NULL;
    c = phone == &conns[0] ? &conns[1] : &conns[0];
    for (int i = 0; i < CONNS; i++)
        if (!conns[i].used) {
            c = &conns[i];
            break;
        }
    memset(c, 0, sizeof(*c));
    c->used = true;
    c->handle = handle;
    return c;
}

static void describe_change(struct conn *c)
{
    char text[240];

    if (c != phone)
        return;
    hci_describe(text, sizeof(text));
    fprintf(stderr, "link: %s\n", text);
    state_changed();
}

static void on_raw(void *arg, uint32_t events)
{
    uint8_t b[512], *p = b + 3;
    ssize_t n = read(raw.fd, b, sizeof(b));
    struct conn *c;

    (void)arg, (void)events;
    if (n < 0 && errno == EAGAIN)
        return;
    if (n <= 0) {
        raw_close();
        return;
    }
    if (n < 4 || b[0] != PKT_EVENT)
        return;
    n -= 3;
    if (b[1] == EVT_MODE_CHANGE && n >= 6) {
        if (p[0] || acl < 0 || (le16(p + 1) & 0xfff) != acl)
            return;
        acl_mode = p[3];
        acl_sniff = le16(p + 4);
        if (acl_mode) {
            uint8_t exit[2] = { acl, acl >> 8 };

            sniffs++;
            fprintf(stderr, "link: classic left active mode for %d, interval %.1f ms\n", acl_mode, acl_sniff * 0.625);
            command(OP_EXIT_SNIFF, exit, sizeof(exit));
        } else {
            fprintf(stderr, "link: classic active again\n");
        }
        return;
    }
    if (b[1] == EVT_DISCONNECTED && n >= 4) {
        /* the number may be somebody else's next */
        if (!p[0] && acl >= 0 && (le16(p + 1) & 0xfff) == acl) {
            acl = -1;
            filter();
        }
        return;
    }
    if (b[1] == EVT_ROLE_CHANGE && n >= 8) {
        if (!p[0] && acl >= 0)
            acl_role = p[7];
        return;
    }
    if (b[1] == EVT_COMPLETED && n >= 1) {
        for (int i = 0; i < p[0] && n >= 5 + 4 * i; i++)
            *((le16(p + 1 + 4 * i) & 0xfff) == acl ? &sent_acl : &sent_le) += le16(p + 3 + 4 * i);
        return;
    }
    if (b[1] == EVT_CMD_COMPLETE && n >= 7 && le16(p + 1) == OP_ROLE && !p[3]) {
        acl_role = p[6];
        return;
    }
    if (b[1] == EVT_CMD_STATUS) {
        if (n >= 4 && p[0] && (le16(p + 2) == OP_LE_CONN_UPDATE || le16(p + 2) == OP_LE_SET_PHY))
            fprintf(stderr, "link: %s refused by the controller, 0x%02x\n",
                    le16(p + 2) == OP_LE_SET_PHY ? "2M PHY" : "short interval", p[0]);
        return;
    }
    if (b[1] == EVT_CMD_COMPLETE && n >= 7 && le16(p + 1) == OP_LE_READ_BUFFERS && !p[3]) {
        buf_len = le16(p + 4);
        buf_count = p[6];
        buf_known = true;
        return;
    }
    if (b[1] == EVT_CMD_COMPLETE && n >= 8 && le16(p + 1) == OP_LE_READ_PHY && !p[3]) {
        if ((c = find(le16(p + 4), false))) {
            c->tx_phy = p[6];
            c->rx_phy = p[7];
            describe_change(c);
        }
        return;
    }
    if (b[1] != EVT_LE_META)
        return;
    if ((p[0] == LE_CONN && n >= 19) || (p[0] == LE_ENH_CONN && n >= 31)) {
        const uint8_t *q = p + (p[0] == LE_CONN ? 12 : 24);

        if (p[1])
            return;
        if ((c = find(le16(p + 2), false)))
            c->used = false;
        c = find(le16(p + 2), true);
        c->interval = le16(q);
        c->latency = le16(q + 2);
        c->tx_phy = c->rx_phy = 1;
        c->tx_len = c->rx_len = 27;
    } else if (p[0] == LE_CONN_UPDATE && n >= 10 && p[1]) {
        fprintf(stderr, "link: short interval refused by the phone, 0x%02x\n", p[1]);
    } else if (p[0] == LE_CONN_UPDATE && n >= 10) {
        c = find(le16(p + 2), true);
        c->interval = le16(p + 4);
        c->latency = le16(p + 6);
        describe_change(c);
    } else if (p[0] == LE_PHY && n >= 6 && !p[1]) {
        c = find(le16(p + 2), true);
        c->tx_phy = p[4];
        c->rx_phy = p[5];
        describe_change(c);
    } else if (p[0] == LE_DATA_LEN && n >= 11) {
        c = find(le16(p + 1), true);
        c->tx_len = le16(p + 3);
        c->rx_len = le16(p + 7);
        describe_change(c);
    }
}

static void raw_close(void)
{
    if (raw.fd >= 0) {
        ev_set(&raw, 0);
        close(raw.fd);
    }
    raw.fd = -1;
    dev = HCI_DEV_NONE;
}

/* As little as possible: every event is a wakeup */
static int filter(void)
{
    struct hci_filter f = { .type_mask = 1u << PKT_EVENT,
                            .event_mask = { 1u << EVT_CMD_COMPLETE | 1u << EVT_CMD_STATUS, 1u << (EVT_LE_META - 32) } };

    if (acl >= 0)
        f.event_mask[0] |= 1u << EVT_MODE_CHANGE | 1u << EVT_ROLE_CHANGE | 1u << EVT_DISCONNECTED;
    if (counting)
        f.event_mask[0] |= 1u << EVT_COMPLETED;
    return raw.fd < 0 ? 0 : setsockopt(raw.fd, SOL_HCI, HCI_FILTER, &f, sizeof(f));
}

static void raw_open(uint16_t index)
{
    struct sockaddr_hci a = { AF_BLUETOOTH, index, HCI_CHANNEL_RAW };

    if (raw.fd >= 0 || dev != HCI_DEV_NONE)
        return;
    raw = (struct ev){ .fd = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC | SOCK_NONBLOCK, BTPROTO_HCI), .cb = on_raw };
    if (raw.fd < 0)
        return;
    if (filter() < 0 ||
        bind(raw.fd, (struct sockaddr *)&a, sizeof(a)) < 0) {
        close(raw.fd);
        raw.fd = -1;
        return;
    }
    dev = index;
    ev_set(&raw, EPOLLIN);
    command(OP_LE_READ_BUFFERS, NULL, 0);
}

void hci_no_page_scan(const uint8_t peer[6])
{
    uint8_t p[7];

    if (mgmt.fd < 0 || dev == HCI_DEV_NONE)
        return;
    /* not added again: it may not be the watch's phone any more */
    if (!peer || memcmp(no_page, peer, 6))
        no_page_set = no_page_removed = false;
    if (!peer)
        return;
    memcpy(no_page, peer, 6);
    no_page_set = true;
    memcpy(p, peer, 6);
    p[6] = BDADDR_BREDR;
    mgmt_cmd(OP_REMOVE_DEVICE, dev, p, sizeof(p));
}

void hci_page_scan(const uint8_t peer[6])
{
    uint8_t p[8];

    if (no_page_removed && !memcmp(no_page, peer, 6)) {
        memcpy(p, peer, 6);
        p[6] = BDADDR_BREDR;
        p[7] = 1; /* may connect */
        mgmt_cmd(OP_ADD_DEVICE, dev, p, sizeof(p));
    }
    hci_no_page_scan(NULL);
}

static void on_mgmt(void *arg, uint32_t events)
{
    uint8_t buf[1024], *p = buf + sizeof(struct mgmt_hdr);
    ssize_t n = read(mgmt.fd, buf, sizeof(buf));
    uint16_t op, index;

    (void)arg, (void)events;
    if (n < (ssize_t)sizeof(struct mgmt_hdr)) {
        ev_set(&mgmt, 0);
        return;
    }
    op = le16(buf);
    index = le16(buf + 2);
    n -= sizeof(struct mgmt_hdr);
    if (op == EV_INDEX_ADDED) {
        raw_open(index);
        mgmt_cmd(OP_GET_PHY, index, NULL, 0);
    } else if (op == EV_NEW_SETTINGS && n >= 4 && (le32(p) & SETTING_POWERED)) {
        mgmt_cmd(OP_GET_PHY, index, NULL, 0);
    } else if ((op == EV_USER_CONFIRM || op == EV_USER_PASSKEY || op == EV_PASSKEY || op == EV_PIN_CODE) && n >= 7 &&
               p[6] == BDADDR_BREDR && fast_called(p)) {
        /* The phone has no key any more and the kernel would pair anew. Not because of a download. */
        mgmt_cmd(op == EV_USER_CONFIRM   ? OP_CONFIRM_NEG
                 : op == EV_USER_PASSKEY ? OP_PASSKEY_NEG
                 : op == EV_PIN_CODE     ? OP_PIN_NEG
                                         : OP_DISCONNECT,
                 index, p, 7);
        fast_no_key();
    } else if (op == EV_AUTH_FAILED && n >= 8 && p[6] == BDADDR_BREDR && p[7] == STATUS_AUTH_FAILED && fast_called(p)) {
        fast_no_key();
    } else if (op == EV_DEVICE_ADDED && n >= 7 && no_page_set && p[6] == BDADDR_BREDR && !memcmp(p, no_page, 6)) {
        hci_no_page_scan(no_page);
    } else if ((op == EV_CMD_STATUS || op == EV_CMD_COMPLETE) && n >= 3 && p[2]) {
        /* a device that is not in the list, or a controller that is off */
        if (le16(p) != OP_REMOVE_DEVICE && le16(p) != OP_SET_PHY && le16(p) != OP_GET_CONN_INFO)
            fprintf(stderr, "hci%u: mgmt 0x%04x: status %u\n", index, le16(p), p[2]);
    } else if (op == EV_CMD_COMPLETE && n >= 3) {
        uint16_t done = le16(p);

        p += 3;
        n -= 3;
        if (done == OP_REMOVE_DEVICE) {
            no_page_removed |= no_page_set;
        } else if (done == OP_READ_INDEX && n >= 2) {
            for (int i = 0, count = le16(p); i < count && n >= 4 + 2 * i; i++) {
                raw_open(le16(p + 2 + 2 * i));
                mgmt_cmd(OP_GET_PHY, le16(p + 2 + 2 * i), NULL, 0);
            }
        } else if (done == OP_GET_PHY && n >= 12) {
            uint32_t supported = le32(p), selected = le32(p + 8), want = selected | (supported & PHY_LE_2M);

            fprintf(stderr, "hci%u: 2M PHY %s\n", index,
                    !(supported & PHY_LE_2M) ? "not supported" : want != selected ? "to be allowed" : "allowed");
            /* The kernel allows its controller nothing but 1M */
            if (want != selected && cfg.phy_2m) {
                uint32_t v = htole32(want);

                mgmt_cmd(OP_SET_PHY, index, &v, 4);
            }
        } else if (done == OP_GET_CONN_INFO && n >= 8) {
            rssi = (int8_t)p[7];
        } else if (done == OP_SET_PHY) {
            mgmt_cmd(OP_GET_PHY, index, NULL, 0);
        }
    }
}

int hci_start(void)
{
    struct sockaddr_hci a = { AF_BLUETOOTH, HCI_DEV_NONE, HCI_CHANNEL_CONTROL };

    raw.fd = -1;
    mgmt = (struct ev){ .fd = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC | SOCK_NONBLOCK, BTPROTO_HCI), .cb = on_mgmt };
    if (mgmt.fd < 0)
        return -1;
    if (bind(mgmt.fd, (struct sockaddr *)&a, sizeof(a)) < 0) {
        close(mgmt.fd);
        mgmt.fd = -1;
        return -1;
    }
    ev_set(&mgmt, EPOLLIN);
    mgmt_cmd(OP_READ_INDEX, HCI_DEV_NONE, NULL, 0);
    return 0;
}

/* The controller with this address */
static int dev_of(const uint8_t addr[6])
{
    int r = -1, fd = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, BTPROTO_HCI);

    for (int i = 0; i < 4 && r < 0; i++) {
        /* struct hci_dev_info, of which the beginning matters */
        struct { uint16_t id; char name[8]; uint8_t addr[6]; uint8_t rest[200]; } info = { .id = i };

        if (ioctl(fd, HCIGETDEVINFO, &info) == 0 && !memcmp(info.addr, addr, 6))
            r = i;
    }
    if (fd >= 0)
        close(fd);
    return r;
}

void hci_follow(int fd, const uint8_t local[6])
{
    struct l2cap_conninfo info;
    int index;

    phone = NULL;
    hurried = 0;
    hurries = 0;
    rssi = 0;
    if (fd < 0 || getsockopt(fd, SOL_L2CAP, L2CAP_CONNINFO, &info, &(socklen_t){ sizeof(info) }) < 0)
        return;
    if ((index = dev_of(local)) >= 0 && index != dev) {
        raw_close();
        memset(conns, 0, sizeof(conns));
        raw_open(index);
    }
    phone = find(info.handle, true);
    command(OP_LE_READ_PHY, &(uint16_t){ htole16(phone->handle) }, 2);
    if (cfg.phy_2m && phone->tx_phy != 2) {
        uint8_t set[7] = { phone->handle, phone->handle >> 8, 0, 2, 2 };

        command(OP_LE_SET_PHY, set, sizeof(set));
    }
}

void hci_hurry(void)
{
    uint8_t p[14] = { 0 };
    int64_t now = now_ms();

    bool fair;

    if (!phone || hci_hurried() || (hurried && now - hurried < HURRY_MS))
        return;
    /* a new transfer, or the first wish was not granted: a smaller one in turn */
    if (!hurried || now - hurried > 4 * HURRY_MS)
        hurries = 0;
    fair = hurries++ % 2;
    if (fair && phone->interval && phone->interval <= FAIR_MAX && !phone->latency)
        return;
    hurried = now;
    p[0] = phone->handle;
    p[1] = phone->handle >> 8;
    p[2] = fair ? FAIR_MIN : FAST_MIN;
    p[4] = fair ? FAIR_MAX : FAST_MAX;
    p[8] = 500 & 0xff; /* supervision timeout: 5 s */
    p[9] = 500 >> 8;
    command(OP_LE_CONN_UPDATE, p, sizeof(p));
}

static const char *phy_name(uint8_t phy)
{
    return phy == 1 ? "1M" : phy == 2 ? "2M" : phy == 3 ? "coded" : "?";
}

void hci_describe(char *out, size_t len)
{
    int back = cfg.le_credits - (cfg.le_credits + 1) / 2 + 1;
    char interval[40] = "interval unknown", data[40] = "", signal[24] = "", buffers[40] = "", limit[60] = "";

    if (!phone) {
        snprintf(out, len, "%s", "");
        return;
    }
    if (phone->interval)
        snprintf(interval, sizeof(interval), "interval %.2f ms, latency %u", phone->interval * 1.25, phone->latency);
    if (phone->tx_len)
        snprintf(data, sizeof(data), ", data length %u/%u", phone->tx_len, phone->rx_len);
    if (rssi)
        snprintf(signal, sizeof(signal), ", RSSI %d", rssi);
    if (buf_known && buf_len)
        snprintf(buffers, sizeof(buffers), ", buffers %u of %u", buf_count, buf_len);
    else if (buf_known)
        snprintf(buffers, sizeof(buffers), ", buffers shared with classic");
    /* how much can come in an interval: credits that return in the next one, or at
     * once. The kernel returns them when fewer than half are left. */
    if (phone->interval)
        snprintf(limit, sizeof(limit), ", credits for %.0f to %.0f kB/s", back * CREDIT_BYTES / (phone->interval * 1.25),
                 cfg.le_credits * CREDIT_BYTES / (phone->interval * 1.25));
    snprintf(out, len, "PHY %s/%s, %s%s%s%s%s", phy_name(phone->tx_phy), phy_name(phone->rx_phy), interval, data, signal,
             buffers, limit);
}

void hci_measure(const uint8_t peer[6])
{
    uint8_t p[7];

    if (mgmt.fd < 0 || dev == HCI_DEV_NONE)
        return;
    memcpy(p, peer, 6);
    p[6] = BDADDR_LE_PUBLIC;
    mgmt_cmd(OP_GET_CONN_INFO, dev, p, sizeof(p));
}

bool hci_followed(void)
{
    return phone && phone->interval;
}

bool hci_hurried(void)
{
    return phone && phone->interval && phone->interval <= FAST_MAX && !phone->latency;
}

void hci_classic(int handle)
{
    uint8_t policy[4] = { handle, handle >> 8, POLICY_ROLE_SWITCH, 0 };

    acl = handle;
    acl_mode = 0;
    acl_role = -1;
    sniffs = 0;
    filter();
    if (handle < 0)
        return;
    /* A phone saves power by sniffing as soon as it believes the connection
     * idle. Refused, and left if it is too late for that; an error then is the
     * usual answer. */
    command(OP_LINK_POLICY, policy, sizeof(policy));
    command(OP_EXIT_SNIFF, policy, 2);
    command(OP_ROLE, policy, 2);
}

void hci_classic_end(void)
{
    uint8_t p[3] = { acl, acl >> 8, 0x13 };

    if (acl >= 0)
        command(OP_DISCONNECT_HCI, p, sizeof(p));
}

void hci_classic_describe(char *out, size_t len)
{
    if (acl < 0)
        snprintf(out, len, "%s", "");
    else
        snprintf(out, len, "classic %s%s%s", acl_mode ? "NOT ACTIVE" : "active", sniffs ? ", left it before" : "",
                 acl_role < 0 ? "" : acl_role ? ", the phone leads" : ", the watch leads");
}

void hci_count(bool on)
{
    counting = on;
    sent_le = sent_acl = 0;
    filter();
}

void hci_counted(unsigned *le, unsigned *classic)
{
    *le = sent_le;
    *classic = sent_acl;
    sent_le = sent_acl = 0;
}

bool hci_classic_key(const uint8_t local[6], const uint8_t peer[6], char key[CLASSIC_KEY])
{
    char path[160], line[200];
    bool in = false;
    int type = -1;
    FILE *f;

    key[0] = 0;
    snprintf(path, sizeof(path), "%s/%02X:%02X:%02X:%02X:%02X:%02X/%02X:%02X:%02X:%02X:%02X:%02X/info", cfg.bluez_dir,
             local[5], local[4], local[3], local[2], local[1], local[0], peer[5], peer[4], peer[3], peer[2], peer[1],
             peer[0]);
    if (!(f = fopen(path, "re")))
        return false;
    while (fgets(line, sizeof(line), f)) {
        if (*line == '[')
            in = !strncmp(line, "[LinkKey]", 9);
        else if (in && !strncmp(line, "Type=", 5))
            type = atoi(line + 5);
        else if (in && !strncmp(line, "Key=", 4))
            snprintf(key, CLASSIC_KEY, "%.*s", CLASSIC_KEY - 1, line + 4);
    }
    fclose(f);
    /* combination keys that were authenticated, P-192 and P-256 */
    return type == 5 || type == 8;
}
