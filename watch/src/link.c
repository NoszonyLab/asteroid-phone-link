/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "fast.h"
#include "hci.h"
#include "plink.h"
#include "session.h"
#include "wake.h"

#define SOL_BLUETOOTH 274
#define BT_SECURITY 4
#define BT_SECURITY_HIGH 3 /* encrypted, with a bond that was authenticated */
#define BT_SNDMTU 12
#define BT_RCVMTU 13
#define BTPROTO_L2CAP 0
#define BDADDR_LE_PUBLIC 1
#define RX_MTU 2048

/* The kernel returns L2CAP credits when a packet arrives and not when it is
 * read, then drops what does not fit the socket: room for every window at once. */
#define RX_BUF (4 * 1024 * 1024)
/* Short: what waits here cannot be overtaken */
#define TX_BUF 16384

#define CONNS 2 /* one phone, and one that has yet to say hello */
#define HELLO_MS 10000
#define REFUSE_MAX 5
#define REFUSE_MS 30000

struct sockaddr_l2 {
    sa_family_t family;
    uint16_t psm; /* little endian */
    uint8_t bdaddr[6];
    uint16_t cid;
    uint8_t type;
};

struct bt_security {
    uint8_t level, key_size;
};

struct conn {
    struct ev ev;
    struct timer timer;
    size_t mtu;
    bool blocked, public;
    uint8_t local[6], peer[6];
    struct session s;
};

static struct conn conns[CONNS] = { { .ev.fd = -1 }, { .ev.fd = -1 } };
static struct conn *active;
static struct ev listener = { .fd = -1 };
static unsigned failures;
static uint32_t sessions, refused;
static uint64_t old_rx, old_tx, old_path[PATHS];
static uint64_t wait_link, wait_window;
static int64_t wait_at;

static void on_conn(void *arg, uint32_t events);
static void listen_again(void *arg);
static struct timer pause_timer = { .cb = listen_again };

struct mux *link_mux(void)
{
    return active && active->s.mux.online ? &active->s.mux : NULL;
}

uint64_t link_rx(void) { return old_rx + (active ? active->s.mux.rx_bytes : 0); }
uint64_t link_tx(void) { return old_tx + (active ? active->s.mux.tx_bytes : 0); }
void link_bytes(uint64_t *le, uint64_t *fast)
{
    *le = old_path[PATH_LE] + (active ? active->s.bytes[PATH_LE] : 0);
    *fast = old_path[PATH_FAST] + (active ? active->s.bytes[PATH_FAST] : 0);
}

void link_describe(char *out, size_t len)
{
    size_t n;

    if (!active) {
        snprintf(out, len, "%s", "");
        return;
    }
    hci_describe(out, len);
    n = strlen(out);
    snprintf(out + n, len - n, "%sMTU %zu", n ? ", " : "", active->mtu);
}

uint32_t link_sessions(void) { return sessions; }
uint32_t link_refused(void) { return refused; }

static void conn_close(struct conn *c, const char *why)
{
    bool was = c == active, known = c->s.mux.online;

    if (c->ev.fd < 0)
        return;
    fprintf(stderr, "%s: %s\n", was ? "phone" : "connection", c->s.error ? c->s.error : why);
    if (was) {
        old_rx += c->s.mux.rx_bytes;
        old_tx += c->s.mux.tx_bytes;
        old_path[PATH_LE] += c->s.bytes[PATH_LE];
        old_path[PATH_FAST] += c->s.bytes[PATH_FAST];
        active = NULL;
        fast_session(NULL, NULL, NULL, false);
        hci_follow(-1, NULL);
    }
    session_end(&c->s, MC_LINK);
    timer_stop(&c->timer);
    ev_set(&c->ev, 0);
    close(c->ev.fd);
    c->ev.fd = -1;
    if (was) {
        flow_offline();
        speed_offline();
        state_changed();
    } else if (!known) {
        refused++;
        if (++failures >= REFUSE_MAX) {
            failures = 0;
            link_stop();
            timer_set(&pause_timer, REFUSE_MS);
        }
    }
}

static void conn_timeout(void *arg)
{
    conn_close(arg, "no hello");
}

static void conn_send(struct conn *c)
{
    const uint8_t *p;
    size_t n;

    while ((n = session_output(&c->s, PATH_LE, &p))) {
        ssize_t w = send(c->ev.fd, p, n < c->mtu ? n : c->mtu, MSG_DONTWAIT | MSG_NOSIGNAL);

        if (w < 0 && (errno == EAGAIN || errno == EINTR)) {
            c->blocked = true;
            ev_set(&c->ev, EPOLLIN | EPOLLOUT);
            return;
        }
        if (w <= 0) {
            conn_close(c, "send failed");
            return;
        }
        session_sent(&c->s, PATH_LE, w);
        if (c == active) {
            wake_touch();
            fast_traffic(w);
        }
    }
    c->blocked = false;
    ev_set(&c->ev, EPOLLIN);
}

/* The time since the last call belongs to what is true now */
static void account(void)
{
    int64_t now = now_ms(), since = now - wait_at;

    wait_at = now;
    /* longer than anything that waits is polled: was asleep, or idle */
    if (!active || since > 2000 || active->s.fast != FAST_OFF)
        return;
    if (active->blocked)
        wait_link += since;
    else if (mux_starved(&active->s.mux))
        wait_window += since;
}

void link_waits(uint64_t *link_ms, uint64_t *window_ms)
{
    *link_ms = wait_link;
    *window_ms = wait_window;
}

void link_status(char *out, size_t len)
{
    int space = 0;

    if (!active) {
        snprintf(out, len, "no phone");
        return;
    }
    /* the free part of the socket's buffer */
    if (ioctl(active->ev.fd, TIOCOUTQ, &space) < 0)
        space = 0;
    /* with room in the buffer, what it waits for are the phone's credits */
    snprintf(out, len, "LE %s, queue free %d, %s",
             active->blocked ? space > TX_BUF ? "waits for credits" : "waits for the controller" : "free", space,
             mux_starved(&active->s.mux) ? "no window" : "window open");
}

void link_measure(void)
{
    if (active && active->public)
        hci_measure(active->peer);
}

void link_flush(void)
{
    account();
    for (int i = 0; i < CONNS; i++) {
        struct conn *c = &conns[i];

        if (c->ev.fd < 0)
            continue;
        if (!c->blocked && session_pending(&c->s, PATH_LE))
            conn_send(c);
        if (c == active)
            fast_flush();
        if (c->ev.fd >= 0 && (c->s.error || c->s.mux.error))
            conn_close(c, c->s.mux.error ? c->s.mux.error : c->s.error);
    }
}

static void on_conn(void *arg, uint32_t events)
{
    struct conn *c = arg;
    uint8_t buf[8192];
    ssize_t n;

    if (events & EPOLLOUT) {
        conn_send(c);
        if (c->ev.fd < 0)
            return;
    }
    if (!(events & ~EPOLLOUT))
        return;
    n = recv(c->ev.fd, buf, sizeof(buf), MSG_DONTWAIT);
    if (n < 0 && (errno == EAGAIN || errno == EINTR))
        return;
    if (n <= 0) {
        conn_close(c, n ? strerror(errno) : "disconnected");
        return;
    }
    if (c == active) {
        wake_touch();
        fast_traffic(n);
    }
    if (session_input(&c->s, PATH_LE, buf, n) < 0) {
        conn_close(c, "protocol error");
        return;
    }
}

/* mux_ops.hello */
static void on_hello(void *ctx)
{
    struct conn *c = ctx, *old = active;

    /* the phone is back before its old connection timed out */
    if (old)
        conn_close(old, "replaced");
    active = c;
    timer_stop(&c->timer);
    failures = 0;
    sessions++;
    wake_touch();
    hci_follow(c->ev.fd, c->local);
    fast_session(&c->s, c->local, c->peer, c->public || cfg.fast_path);
    flow_online();
    state_changed();
}

static void on_control(void *ctx, enum control type, const uint8_t *p, size_t len)
{
    if (ctx == active)
        fast_control(type, p, len);
}

static struct mux_ops ops;

/* The kernel has refused everybody else already; not to depend on it alone */
static bool authentic(int fd)
{
    struct bt_security sec = { 0 };

    if (cfg.unix_path)
        return true;
    if (getsockopt(fd, SOL_BLUETOOTH, BT_SECURITY, &sec, &(socklen_t){ sizeof(sec) }) == 0 &&
        sec.level >= BT_SECURITY_HIGH)
        return true;
    fprintf(stderr, "connection refused: security level %d\n", sec.level);
    refused++;
    return false;
}

static void on_accept(void *arg, uint32_t events)
{
    int fd = accept4(listener.fd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
    struct conn *c = NULL;
    uint16_t mtu = 23;

    (void)arg;
    (void)events;
    if (fd < 0)
        return;
    for (int i = 0; i < CONNS; i++)
        if (conns[i].ev.fd < 0)
            c = &conns[i];
    if (!c || !authentic(fd)) {
        close(fd);
        return;
    }
    if (cfg.unix_path || getsockopt(fd, SOL_BLUETOOTH, BT_SNDMTU, &mtu, &(socklen_t){ sizeof(mtu) }) < 0)
        mtu = 2048;
    c->mtu = mtu;
    if (setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &(int){ TX_BUF }, sizeof(int)) < 0 ||
        setsockopt(fd, SOL_SOCKET, SO_RCVBUFFORCE, &(int){ RX_BUF }, sizeof(int)) < 0)
        fprintf(stderr, "socket buffers: %m\n");
    c->ev = (struct ev){ .fd = fd, .cb = on_conn, .arg = c };
    c->timer = (struct timer){ .cb = conn_timeout, .arg = c };
    c->blocked = false;
    c->public = false;
    if (!cfg.unix_path) {
        struct sockaddr_l2 me = { 0 }, you = { 0 };

        c->public = getsockname(fd, (struct sockaddr *)&me, &(socklen_t){ sizeof(me) }) == 0 &&
                    getpeername(fd, (struct sockaddr *)&you, &(socklen_t){ sizeof(you) }) == 0 &&
                    you.type == BDADDR_LE_PUBLIC;
        memcpy(c->local, me.bdaddr, 6);
        memcpy(c->peer, you.bdaddr, 6);
    }
    session_init(&c->s, mtu, fast_mode == FM_OFF ? 0 : MUX_FEATURE_FAST | MUX_FEATURE_ACKS, &ops, on_control, c);
    timer_set(&c->timer, HELLO_MS);
    ev_set(&c->ev, EPOLLIN);
}

static int listen_l2cap(void)
{
    struct sockaddr_l2 a = { .family = AF_BLUETOOTH, .psm = cfg.psm, .type = BDADDR_LE_PUBLIC };
    int fd = socket(AF_BLUETOOTH, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, BTPROTO_L2CAP);

#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    a.psm = __builtin_bswap16(a.psm);
#endif
    if (fd < 0)
        return -1;
    if (bind(fd, (struct sockaddr *)&a, sizeof(a)) < 0 ||
        setsockopt(fd, SOL_BLUETOOTH, BT_SECURITY, &(struct bt_security){ .level = BT_SECURITY_HIGH },
                   sizeof(struct bt_security)) < 0 ||
        setsockopt(fd, SOL_BLUETOOTH, BT_RCVMTU, &(uint16_t){ RX_MTU }, sizeof(uint16_t)) < 0 || listen(fd, 1) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

#ifdef TEST_TRANSPORT
static int listen_unix(void)
{
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);

    if (fd < 0)
        return -1;
    snprintf(a.sun_path, sizeof(a.sun_path), "%s", cfg.unix_path);
    unlink(a.sun_path);
    if (bind(fd, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(fd, 1) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}
#endif

static void listen_again(void *arg)
{
    (void)arg;
    link_start();
}

uint16_t link_psm(void)
{
    return listener.fd >= 0 ? cfg.psm : 0;
}

int link_start(void)
{
    if (!ops.hello) {
        ops = flow_ops;
        ops.hello = on_hello;
    }
    if (mode == MODE_OFF) {
        link_stop();
        return 0;
    }
    if (listener.fd >= 0)
        return 0;
    if (pause_timer.at)
        return 0;
#ifdef TEST_TRANSPORT
    listener.fd = cfg.unix_path ? listen_unix() : listen_l2cap();
#else
    listener.fd = listen_l2cap();
#endif
    if (listener.fd < 0) {
        fprintf(stderr, "listen: %m\n");
        timer_set(&pause_timer, REFUSE_MS);
        return -1;
    }
    listener.cb = on_accept;
    state_changed();
    return ev_set(&listener, EPOLLIN);
}

void link_stop(void)
{
    if (listener.fd < 0)
        return;
    ev_set(&listener, 0);
    close(listener.fd);
    listener.fd = -1;
    state_changed();
}

void link_drop(void)
{
    for (int i = 0; i < CONNS; i++)
        if (conns[i].ev.fd >= 0)
            conn_close(&conns[i], "closed");
}
