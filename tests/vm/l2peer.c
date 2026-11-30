// SPDX-License-Identifier: GPL-2.0-or-later
/* The phone's adapter (hci1) against the daemon on the watch's (hci0), both
 * virtual: pairing over mgmt, L2CAP channels of any security level, and an
 * RFCOMM service with its record. */
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define SOL_BLUETOOTH 274
#define BT_SECURITY 4
#define BT_SNDMTU 12
#define BT_RCVMTU 13
#define BDADDR_LE_PUBLIC 1

struct sockaddr_hci { uint16_t family, dev, channel; };
struct sockaddr_l2 { sa_family_t family; uint16_t psm; uint8_t bdaddr[6]; uint16_t cid; uint8_t type; };
struct bt_security { uint8_t level, key_size; };

static int mgmt = -1;
static uint8_t addr[2][6];
static int eager, confirms, keys, auth_failed, link_keys, link_key_type = -1;

static void on_event(uint8_t *b, ssize_t n);

static void request(uint16_t op, uint16_t index, const void *p, uint16_t len)
{
    uint8_t b[300] = { op, op >> 8, index, index >> 8, len, len >> 8 };

    memcpy(b + 6, p, len);
    if (write(mgmt, b, 6 + len) < 0)
        perror("mgmt");
}

/* Runs the events until the command is answered; its status, -1 for a timeout */
static int wait_for(uint16_t op, uint16_t index, int ms, uint8_t *out)
{
    time_t end = time(NULL) + ms / 1000 + 1;

    while (time(NULL) < end) {
        struct pollfd p = { mgmt, POLLIN, 0 };
        uint8_t b[1024];
        ssize_t n;

        if (poll(&p, 1, 200) <= 0)
            continue;
        n = read(mgmt, b, sizeof(b));
        if (n < 6)
            continue;
        if ((b[0] == 1 || b[0] == 2) && !b[1] && n >= 9 && (b[6] | b[7] << 8) == op && (b[2] | b[3] << 8) == index) {
            if (out && n > 9)
                memcpy(out, b + 9, n - 9 < 280 ? n - 9 : 280);
            return b[8];
        }
        on_event(b, n);
    }
    return -1;
}

static int cmd(uint16_t op, uint16_t index, const void *p, uint16_t len)
{
    int r;

    request(op, index, p, len);
    r = wait_for(op, index, 5000, NULL);
    if (r)
        printf("  mgmt 0x%04x hci%d: status %d\n", op, index, r);
    return r;
}

static void on_event(uint8_t *b, ssize_t n)
{
    uint16_t ev = b[0] | b[1] << 8, index = b[2] | b[3] << 8;

    (void)n;
    if (ev == 0x000f) { /* compare the numbers: the same on both, so yes */
        confirms++;
        /* on the watch, the user has not looked yet */
        if (!eager || index == 1)
            request(0x001c, index, b + 6, 7);
    } else if (ev == 0x000a) {
        keys++;
    } else if (ev == 0x0009) {
        link_keys++;
        link_key_type = b[6 + 1 + 7];
    } else if (ev == 0x0011) {
        auth_failed++;
    }
}

static void mgmt_open(void)
{
    struct sockaddr_hci a = { AF_BLUETOOTH, 0xffff, 3 };
    uint8_t info[300];

    if (mgmt >= 0)
        return;
    mgmt = socket(AF_BLUETOOTH, SOCK_RAW, 1);
    if (mgmt < 0 || bind(mgmt, (struct sockaddr *)&a, sizeof(a)) < 0) {
        perror("mgmt");
        exit(1);
    }
    for (int i = 0; i < 2; i++) {
        request(0x0004, i, NULL, 0);
        if (wait_for(0x0004, i, 3000, info) == 0)
            memcpy(addr[i], info, 6);
    }
}

static int setup(int dual)
{
    static const uint8_t on = 1, off = 0, connectable = 2;
    int r = 0;

    for (int i = 0; i < 2; i++) {
        r |= cmd(0x0005, i, &off, 1);
        r |= cmd(0x000d, i, &on, 1);
        if (dual) {
            r |= cmd(0x000b, i, &on, 1);
            cmd(0x0007, i, &off, 1);
        } else {
            cmd(0x002a, i, &off, 1);
        }
        r |= cmd(0x002d, i, &on, 1);
        r |= cmd(0x0009, i, &on, 1);
        r |= cmd(0x0005, i, &on, 1);
    }
    /* the phone answers pages, the watch does not */
    cmd(0x0007, dual ? 1 : 0, &on, 1);
    r |= cmd(0x0029, 0, &connectable, 1);
    return r;
}

static int pair(uint8_t io)
{
    uint8_t p[8];
    int r;

    cmd(0x0018, 0, &io, 1);
    cmd(0x0018, 1, &io, 1);
    memcpy(p, addr[0], 6);
    p[6] = BDADDR_LE_PUBLIC;
    p[7] = io;
    request(0x0019, 1, p, 8);
    r = wait_for(0x0019, 1, 20000, NULL);
    /* the keys of the other side */
    wait_for(0xffff, 0, 1000, NULL);
    printf("pair: status %d, %d comparisons, %d keys, %d failures; %d classic keys, type %d\n", r, confirms, keys,
           auth_failed, link_keys, link_key_type);
    return r;
}

static void unpair(void)
{
    for (int i = 0; i < 2; i++) {
        uint8_t p[8];

        memcpy(p, addr[!i], 6);
        p[6] = BDADDR_LE_PUBLIC;
        p[7] = 1;
        cmd(0x001b, i, p, 8);
    }
}

/* As bluetoothd stores it on the watch, for a key of this type */
static void store(int type)
{
    char path[200];
    FILE *f;

    mkdir("/var/lib/bluetooth", 0700);
    snprintf(path, sizeof(path), "/var/lib/bluetooth/%02X:%02X:%02X:%02X:%02X:%02X", addr[0][5], addr[0][4],
             addr[0][3], addr[0][2], addr[0][1], addr[0][0]);
    mkdir(path, 0700);
    snprintf(path + strlen(path), sizeof(path) - strlen(path), "/%02X:%02X:%02X:%02X:%02X:%02X", addr[1][5],
             addr[1][4], addr[1][3], addr[1][2], addr[1][1], addr[1][0]);
    mkdir(path, 0700);
    strcat(path, "/info");
    f = fopen(path, "w");
    fprintf(f, "[General]\nType=1\n[LongTermKey]\nType=2\n");
    if (type >= 0)
        fprintf(f, "\n[LinkKey]\nKey=00\nType=%d\nPINLength=0\n", type);
    fclose(f);
}

/* One side's keys for the other one */
static void forget(int i, uint8_t type)
{
    uint8_t p[8];

    memcpy(p, addr[!i], 6);
    p[6] = type;
    p[7] = 0;
    cmd(0x001b, i, p, 8);
}

/* bluetoothd has the kernel wait for pages of every bonded classic device */
static void accept_pages(void)
{
    uint8_t p[8];

    memcpy(p, addr[1], 6);
    p[6] = 0;
    p[7] = 1;
    cmd(0x0033, 0, p, 8);
}

static int page_scan(void)
{
    struct { uint16_t id; char name[8]; uint8_t addr[6]; uint32_t flags; uint8_t rest[200]; } info = { 0 };
    int fd = socket(AF_BLUETOOTH, SOCK_RAW, 1), r;

    r = ioctl(fd, _IOR('H', 211, int), &info);
    close(fd);
    return r < 0 ? -1 : !!(info.flags & 1 << 3);
}

struct sockaddr_rc { sa_family_t family; uint8_t bdaddr[6]; uint8_t channel; };

static void pump(int a, int b)
{
    for (;;) {
        struct pollfd p[2] = { { a, POLLIN, 0 }, { b, POLLIN, 0 } };
        uint8_t buf[8192];

        poll(p, 2, -1);
        for (int i = 0; i < 2; i++)
            if (p[i].revents) {
                ssize_t n = read(p[i].fd, buf, sizeof(buf));

                for (ssize_t at = 0, w; n > 0 && at < n; at += w)
                    if ((w = write(p[!i].fd, buf + at, n - at)) <= 0)
                        return;
                if (n <= 0)
                    return;
            }
    }
}

/* Answers the one question of the watch, in two parts */
static void sdp_server(int l, int channel)
{
    uint8_t lists[] = { 0x35, 0x13, 0x35, 0x11, 0x09, 0, 4, 0x35, 0x0c, 0x35, 3, 0x19, 1, 0, 0x35, 5, 0x19, 0, 3, 8, channel };

    for (;;) {
        int fd = accept(l, NULL, NULL);
        uint8_t q[256], a[256];
        ssize_t n;

        while (fd >= 0 && (n = recv(fd, q, sizeof(q), 0)) > 5) {
            int second = q[n - 1] == 0x55 && q[n - 2] == 1, off = second ? 10 : 0, len = second ? sizeof(lists) - 10 : 10;

            memcpy(a, (uint8_t[]){ 7, q[1], q[2], 0, len + (second ? 3 : 4), 0, len }, 7);
            memcpy(a + 7, lists + off, len);
            a[7 + len] = !second;
            a[8 + len] = 0x55;
            send(fd, a, len + (second ? 8 : 9), 0);
        }
        close(fd);
    }
}

/* An RFCOMM service without any security of its own, to a unix socket */
static int rfcomm(const char *path, int sdp)
{
    struct sockaddr_rc a = { .family = AF_BLUETOOTH, .channel = 7 };
    struct sockaddr_l2 s = { .family = AF_BLUETOOTH, .psm = 1 };
    int l = socket(AF_BLUETOOTH, SOCK_STREAM, 3), d = socket(AF_BLUETOOTH, SOCK_SEQPACKET, 0);

    memcpy(a.bdaddr, addr[1], 6);
    memcpy(s.bdaddr, addr[1], 6);
    if (bind(l, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(l, 2) < 0 ||
        bind(d, (struct sockaddr *)&s, sizeof(s)) < 0 || listen(d, 2) < 0) {
        perror("rfcomm");
        return 1;
    }
    if (sdp && !fork())
        sdp_server(d, 7);
    if (!sdp)
        close(d);
    for (;;) {
        struct sockaddr_un u = { .sun_family = AF_UNIX };
        int c = accept(l, NULL, NULL), f = socket(AF_UNIX, SOCK_STREAM, 0);

        strcpy(u.sun_path, path);
        printf("rfcomm: accepted\n");
        if (c >= 0 && connect(f, (struct sockaddr *)&u, sizeof(u)) == 0)
            pump(c, f);
        close(c);
        close(f);
    }
}

static void disconnect(void)
{
    uint8_t p[7];

    memcpy(p, addr[0], 6);
    p[6] = BDADDR_LE_PUBLIC;
    cmd(0x0014, 1, p, 7);
}

static int channel(int level, int *err)
{
    struct sockaddr_l2 a = { .family = AF_BLUETOOTH, .type = BDADDR_LE_PUBLIC };
    int fd = socket(AF_BLUETOOTH, SOCK_SEQPACKET, 0);

    memcpy(a.bdaddr, addr[1], 6);
    bind(fd, (struct sockaddr *)&a, sizeof(a));
    setsockopt(fd, SOL_BLUETOOTH, BT_SECURITY, &(struct bt_security){ .level = level }, sizeof(struct bt_security));
    setsockopt(fd, SOL_BLUETOOTH, BT_RCVMTU, &(uint16_t){ 2048 }, 2);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &(struct timeval){ 8, 0 }, sizeof(struct timeval));
    a.psm = 0xd7;
    memcpy(a.bdaddr, addr[0], 6);
    *err = 0;
    if (connect(fd, (struct sockaddr *)&a, sizeof(a)) < 0) {
        *err = errno;
        close(fd);
        return -1;
    }
    return fd;
}

static int try_channel(int level)
{
    uint8_t b[2048];
    int err, fd = channel(level, &err);
    ssize_t n = -1;
    struct bt_security sec = { 0 };
    uint16_t mtu = 0;

    if (fd >= 0) {
        struct pollfd p = { fd, POLLIN, 0 };

        if (poll(&p, 1, 3000) > 0)
            n = recv(fd, b, sizeof(b), 0);
        getsockopt(fd, SOL_BLUETOOTH, BT_SECURITY, &sec, &(socklen_t){ sizeof(sec) });
        getsockopt(fd, SOL_BLUETOOTH, BT_SNDMTU, &mtu, &(socklen_t){ 2 });
        close(fd);
    }
    if (n > 0)
        printf("channel (level %d): open, security %d, MTU %d, hello of %zd bytes\n", level, sec.level, mtu, n);
    else
        printf("channel (level %d): refused, %s\n", level, err ? strerror(err) : "closed");
    return n > 0;
}

/* Records between a unix socket and the channel, one for each packet */
static int bridge(const char *path, int level)
{
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    int l = socket(AF_UNIX, SOCK_STREAM, 0), c, fd, err;
    uint8_t in[65536], out[4096];
    size_t have = 0;

    strcpy(a.sun_path, path);
    unlink(path);
    bind(l, (struct sockaddr *)&a, sizeof(a));
    listen(l, 1);
    c = accept(l, NULL, NULL);
    fd = channel(level, &err);
    if (fd < 0) {
        printf("bridge: %s\n", strerror(err));
        return 1;
    }
    for (;;) {
        struct pollfd p[2] = { { c, POLLIN, 0 }, { fd, POLLIN, 0 } };

        poll(p, 2, -1);
        if (p[0].revents) {
            ssize_t n = read(c, in + have, sizeof(in) - have);

            if (n <= 0)
                return 0;
            have += n;
            while (have >= 4 && have >= 4u + ((in[0] & 0x7f) << 8 | in[1])) {
                size_t len = 4 + ((in[0] & 0x7f) << 8 | in[1]);

                if (send(fd, in, len, MSG_NOSIGNAL) != (ssize_t)len)
                    return 2;
                memmove(in, in + len, have -= len);
            }
        }
        if (p[1].revents) {
            ssize_t n = recv(fd, out, sizeof(out), 0);

            if (n <= 0 || write(c, out, n) != n)
                return 3;
        }
    }
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    for (int i = 1; i < argc; i++) {
        mgmt_open();
        if (!strcmp(argv[i], "setup")) {
            if (setup(0))
                return 1;
        } else if (!strcmp(argv[i], "setup-dual")) {
            if (setup(1))
                return 1;
        } else if (!strcmp(argv[i], "ctkd")) {
            if (pair(1) || link_keys != 2 || link_key_type != 8)
                return 1;
        } else if (!strncmp(argv[i], "store", 5)) {
            store(argv[i][5] ? atoi(argv[i] + 5) : -1);
        } else if (!strcmp(argv[i], "forget-classic-phone")) {
            forget(1, 0);
        } else if (!strcmp(argv[i], "accept-pages")) {
            accept_pages();
        } else if (!strncmp(argv[i], "pagescan", 8)) {
            int on = page_scan();

            printf("page scan of the watch: %d\n", on);
            if (on != argv[i][8] - '0')
                return 1;
        } else if (!strcmp(argv[i], "listen")) {
            eager = 1;
            for (time_t end = time(NULL) + atoi(argv[++i]); time(NULL) < end;)
                wait_for(0xffff, 0, 500, NULL);
            printf("heard: %d comparisons, %d keys, %d classic keys\n", confirms, keys, link_keys);
            if (link_keys)
                return 1;
        } else if (!strcmp(argv[i], "rfcomm")) {
            return rfcomm(argv[++i], 1);
        } else if (!strcmp(argv[i], "rfcomm-only")) {
            return rfcomm(argv[++i], 0);
        } else if (!strncmp(argv[i], "answer", 6)) {
            /* pages, or not: what a phone does not that calls somebody else */
            uint8_t on = argv[i][6] - '0';

            cmd(0x0007, 1, &on, 1);
        } else if (!strcmp(argv[i], "pair")) {
            if (pair(1)) /* display and buttons: both compare */
                return 1;
        } else if (!strcmp(argv[i], "pair-weak")) {
            if (pair(3)) /* neither: just works */
                return 1;
        } else if (!strcmp(argv[i], "unpair")) {
            unpair();
        } else if (!strcmp(argv[i], "disconnect")) {
            disconnect();
        } else if (!strncmp(argv[i], "open", 4) || !strncmp(argv[i], "shut", 4)) {
            if (try_channel(argv[i][4] - '0') != (argv[i][0] == 'o'))
                return 1;
        } else if (!strcmp(argv[i], "bridge")) {
            return bridge(argv[++i], 3);
        }
    }
    return 0;
}
