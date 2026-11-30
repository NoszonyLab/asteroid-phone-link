/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Packets of the interface to streams of the phone.
 *
 * The kernel's own TCP ends the connections: packets to the outside are sent
 * back into the interface with the listener as their destination and a port of
 * the gateway, one per connection, as their source. The SYN waits until the
 * phone has connected, so that connect() fails as it would anywhere else. */
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "packet.h"
#include "plink.h"
#include "tun.h"
#include "wake.h"

#define FLOWS 128
#define QUERIES 32
#define WAIT_LINK_MS 4000   /* for a phone that is not connected */
#define OPEN_MS 25000
#define DNS_MS 8000
#define LINGER_MS 60000
#define ANSWER_MS 5000
#define GRACE_MS 20000
#define TCP_IDLE_MS 300000  /* the phone may not wake the watch for ever */
#define UDP_IDLE_MS 30000
#define SOCK_BUF 32768
#define FIRST_PORT 10000

enum flow_state { FL_FREE, FL_WAIT, FL_OPENING, FL_ACCEPT, FL_OPEN, FL_LINGER };

struct flow {
    enum flow_state state;
    uint8_t proto;
    uint16_t sport, dport, nat;
    uint32_t dst;
    struct mux_stream *st;
    struct ev ev;
    int64_t until;
    uint8_t head[128]; /* TCP: the SYN; UDP: the headers */
    size_t head_len;
    bool fin; /* shut down for writing */
};

struct query {
    bool used, sent;
    uint16_t sport, id;
    int64_t until;
    uint16_t len;
    uint8_t data[512];
};

static struct flow flows[FLOWS];
static struct query queries[QUERIES];
static struct ev tun_ev, listen_ev;
static uint16_t listen_port, next_nat = FIRST_PORT, next_query;

static void tick(void *arg);
static struct timer timer = { .cb = tick };

/* The routes outlive the link for as long as the phone may need to come back */
static void grace_over(void *arg);
static struct timer grace = { .cb = grace_over };

static void tun_send(const uint8_t *p, size_t len)
{
    if (len && write(tun_ev.fd, p, len) < 0 && errno != EAGAIN)
        fprintf(stderr, "tun: %m\n");
}

static void arm(int64_t until)
{
    int64_t now = now_ms();

    if (!timer.at || timer.at > until)
        timer_set(&timer, until > now ? until - now : 0);
}

static void flow_until(struct flow *f, int64_t ms)
{
    f->until = now_ms() + ms;
    arm(f->until);
}

static void flow_close_fd(struct flow *f, bool reset)
{
    if (f->ev.fd < 0)
        return;
    ev_set(&f->ev, 0);
    if (reset) {
        struct linger l = { 1, 0 };

        setsockopt(f->ev.fd, SOL_SOCKET, SO_LINGER, &l, sizeof(l));
    }
    close(f->ev.fd);
    f->ev.fd = -1;
}

/* What the application gets for a connection that never came to be */
static void flow_refuse(struct flow *f, uint8_t code)
{
    uint8_t out[128];

    if (f->proto == IPPROTO_TCP && code == MC_REFUSED) {
        struct packet p;

        if (packet_parse(&p, f->head, f->head_len))
            tun_send(out, packet_rst(out, &p));
        return;
    }
    tun_send(out, packet_unreachable(out, TUN_GW,
                                     code == MC_POLICY || code == MC_QUOTA ? 13
                                     : f->proto == IPPROTO_UDP             ? 3
                                                                           : 1,
                                     f->head, f->head_len));
}

/* The entry stays for the packets that still follow */
static void flow_end(struct flow *f)
{
    f->st = NULL;
    f->state = f->proto == IPPROTO_TCP ? FL_LINGER : FL_FREE;
    flow_until(f, LINGER_MS);
}

static void flow_fail(struct flow *f, uint8_t code)
{
    if (f->st) {
        mux_reset(f->st, MC_ABORT);
        f->st = NULL;
    }
    if (f->state == FL_WAIT || f->state == FL_OPENING) {
        flow_refuse(f, code);
        f->state = FL_FREE;
        return;
    }
    flow_close_fd(f, true);
    flow_end(f);
}

static void flow_poll(struct flow *f)
{
    uint32_t mask = 0;

    if (f->ev.fd < 0)
        return;
    if (f->st && mux_want_read(f->st))
        mask |= EPOLLIN;
    if (f->st && f->st->len)
        mask |= EPOLLOUT;
    ev_set(&f->ev, mask);
}

static void on_socket(void *arg, uint32_t events)
{
    struct flow *f = arg;

    if (!f->st) {
        flow_close_fd(f, true);
        return;
    }
    if (events & EPOLLOUT) {
        mux_writable(f->st);
        if (!f->st)
            return;
    }
    if (events & (EPOLLIN | EPOLLHUP | EPOLLERR))
        mux_readable(f->st);
    if (events & (EPOLLHUP | EPOLLERR) && !(events & EPOLLIN) && f->st->tx_fin) {
        /* both directions are over or the application is gone */
        flow_fail(f, MC_ABORT);
        return;
    }
    flow_poll(f);
}

static struct flow *by_nat(uint16_t nat)
{
    for (int i = 0; i < FLOWS; i++)
        if (flows[i].state != FL_FREE && flows[i].proto == IPPROTO_TCP && flows[i].nat == nat)
            return &flows[i];
    return NULL;
}

static struct flow *by_tuple(const struct packet *p)
{
    for (int i = 0; i < FLOWS; i++) {
        struct flow *f = &flows[i];

        if (f->state != FL_FREE && f->proto == p->proto && f->sport == p->sport && f->dport == p->dport &&
            f->dst == p->dst)
            return f;
    }
    return NULL;
}

static struct flow *flow_new(const struct packet *p)
{
    struct flow *f = NULL;

    for (int i = 0; i < FLOWS; i++) {
        if (flows[i].state == FL_FREE) {
            f = &flows[i];
            break;
        }
        if (flows[i].state == FL_LINGER && (!f || flows[i].until < f->until))
            f = &flows[i];
    }
    if (!f)
        return NULL;
    memset(f, 0, sizeof(*f));
    f->proto = p->proto;
    f->sport = p->sport;
    f->dport = p->dport;
    f->dst = p->dst;
    f->ev = (struct ev){ .fd = -1, .cb = on_socket, .arg = f };
    if (f->proto == IPPROTO_TCP) {
        do {
            next_nat = next_nat == 65535 ? FIRST_PORT : next_nat + 1;
        } while (by_nat(next_nat));
        f->nat = next_nat;
    }
    f->head_len = p->len < sizeof(f->head) ? p->len : sizeof(f->head);
    memcpy(f->head, p->ip, f->head_len);
    return f;
}

static bool flow_open(struct flow *f)
{
    struct mux *m = link_mux();

    if (!m || !(f->st = mux_open(m, f->proto == IPPROTO_TCP ? KIND_TCP : KIND_UDP, f->dst, f->dport, f)))
        return false;
    f->state = f->proto == IPPROTO_TCP ? FL_OPENING : FL_OPEN;
    flow_until(f, f->proto == IPPROTO_TCP ? OPEN_MS : UDP_IDLE_MS);
    return true;
}

/* The first packets of everything that waits */
static void flows_kick(void)
{
    struct mux *m = link_mux();

    if (!m)
        return;
    for (int i = 0; i < FLOWS; i++)
        if (flows[i].state == FL_WAIT)
            flow_open(&flows[i]);
    for (int i = 0; i < QUERIES; i++) {
        struct query *q = &queries[i];

        if (q->used && !q->sent && mux_dns(m, q->id, q->data, q->len)) {
            q->sent = true;
            q->until = now_ms() + DNS_MS;
        }
    }
}

static void tcp_packet(struct packet *p)
{
    uint8_t out[64];
    struct flow *f;

    if (p->dst == TUN_GW) {
        if (p->sport == listen_port && (f = by_nat(p->dport))) {
            packet_rewrite(p, f->dst, f->dport, TUN_ADDR, f->sport);
            tun_send(p->ip, p->len);
        } else if (!(p->flags & TCP_RST)) {
            tun_send(out, packet_rst(out, p));
        }
        return;
    }
    f = by_tuple(p);
    if ((p->flags & (TCP_SYN | TCP_ACK | TCP_RST)) == TCP_SYN && (!f || f->state == FL_LINGER)) {
        if (f)
            f->state = FL_FREE; /* the port is used again */
        if (p->len > sizeof(f->head) || !(f = flow_new(p))) {
            tun_send(out, packet_rst(out, p));
            return;
        }
        wake_touch();
        f->state = FL_WAIT;
        if (!flow_open(f))
            flow_until(f, link_mux() ? OPEN_MS : WAIT_LINK_MS);
        return;
    }
    if (!f) {
        if (!(p->flags & TCP_RST))
            tun_send(out, packet_rst(out, p));
        return;
    }
    if (f->state == FL_WAIT || f->state == FL_OPENING) {
        if (p->flags & TCP_RST)
            flow_fail(f, MC_ABORT);
        return; /* the SYN again */
    }
    packet_rewrite(p, TUN_GW, f->nat, TUN_ADDR, listen_port);
    tun_send(p->ip, p->len);
}

static void dns_answer(uint16_t port, const uint8_t *p, size_t len)
{
    uint8_t out[TUN_MTU];

    if (len && len <= MUX_DGRAM)
        tun_send(out, packet_udp(out, TUN_GW, 53, TUN_ADDR, port, p, len));
}

static void dns_fail(struct query *q)
{
    uint8_t out[512];

    dns_answer(q->sport, out, dns_empty(out, q->data, q->len, 2));
    q->used = false;
}

static void dns_packet(struct packet *p)
{
    uint8_t out[512];
    struct query *q = NULL;
    uint16_t type;

    if (p->data_len > sizeof(q->data))
        return;
    type = dns_type(p->data, p->data_len);
    if (!type)
        return;
    /* no IPv6 here: saves a query */
    if (type == 28) {
        dns_answer(p->sport, out, dns_empty(out, p->data, p->data_len, 0));
        return;
    }
    for (int i = 0; i < QUERIES; i++) {
        struct query *o = &queries[i];

        /* asked again */
        if (o->used && o->sport == p->sport && o->len == p->data_len && !memcmp(o->data, p->data, o->len))
            return;
        if (!o->used && !q)
            q = o;
    }
    if (!q) {
        dns_answer(p->sport, out, dns_empty(out, p->data, p->data_len, 2));
        return;
    }
    wake_touch();
    q->used = true;
    q->sent = false;
    q->sport = p->sport;
    q->id = ++next_query;
    q->len = p->data_len;
    memcpy(q->data, p->data, p->data_len);
    q->until = now_ms() + WAIT_LINK_MS;
    arm(q->until);
    flows_kick();
}

static void udp_packet(struct packet *p)
{
    struct flow *f;

    if (p->dst == TUN_GW) {
        if (p->dport == 53)
            dns_packet(p);
        return;
    }
    f = by_tuple(p);
    if (!f) {
        if (!(f = flow_new(p)))
            return;
        f->state = FL_WAIT;
        if (!flow_open(f)) {
            /* not kept: whoever sent it sends it again */
            f->state = FL_FREE;
            flow_refuse(f, MC_UNREACHABLE);
            return;
        }
    }
    if (f->st && mux_dgram(f->st, p->data, p->data_len))
        flow_until(f, UDP_IDLE_MS);
    wake_touch();
}

static bool no_unicast(uint32_t a)
{
    return a >> 28 >= 14 || a >> 24 == 0 || a >> 24 == 127;
}

static void on_tun(void *arg, uint32_t events)
{
    uint8_t buf[2048];
    struct packet p;

    (void)arg;
    (void)events;
    for (int i = 0; i < 32; i++) {
        ssize_t n = read(tun_ev.fd, buf, sizeof(buf));

        if (n <= 0)
            return;
        if (!packet_parse(&p, buf, n) || p.src != TUN_ADDR || no_unicast(p.dst))
            continue;
        if (p.proto == IPPROTO_TCP)
            tcp_packet(&p);
        else
            udp_packet(&p);
    }
}

static void on_accept(void *arg, uint32_t events)
{
    struct sockaddr_in a;
    socklen_t len = sizeof(a);
    int fd = accept4(listen_ev.fd, (struct sockaddr *)&a, &len, SOCK_CLOEXEC | SOCK_NONBLOCK);
    struct flow *f;

    (void)arg;
    (void)events;
    if (fd < 0)
        return;
    f = ntohl(a.sin_addr.s_addr) == TUN_GW ? by_nat(ntohs(a.sin_port)) : NULL;
    if (!f || f->state != FL_ACCEPT || !f->st) {
        struct linger l = { 1, 0 };

        setsockopt(fd, SOL_SOCKET, SO_LINGER, &l, sizeof(l));
        close(fd);
        return;
    }
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &(int){ 1 }, sizeof(int));
    f->ev.fd = fd;
    f->state = FL_OPEN;
    flow_until(f, TCP_IDLE_MS);
    /* what the server sent in the meantime */
    mux_writable(f->st);
    if (!f->st)
        return;
    if (f->st->rx_fin_told)
        shutdown(fd, SHUT_WR);
    flow_poll(f);
}

/* Deadlines. Runs only while something has one. */
static void tick(void *arg)
{
    int64_t now = now_ms(), next = 0;

    (void)arg;
    for (int i = 0; i < FLOWS; i++) {
        struct flow *f = &flows[i];

        if (f->state == FL_FREE)
            continue;
        if (f->until <= now) {
            if (f->state == FL_LINGER)
                f->state = FL_FREE;
            else
                flow_fail(f, f->state == FL_WAIT ? MC_LINK : MC_TIMEOUT);
        }
        if (f->state != FL_FREE && (!next || f->until < next))
            next = f->until;
    }
    for (int i = 0; i < QUERIES; i++) {
        struct query *q = &queries[i];

        if (q->used && q->until <= now)
            dns_fail(q);
        else if (q->used && (!next || q->until < next))
            next = q->until;
    }
    if (next)
        arm(next);
}

/* Something is waiting for an answer of the phone. A connection that says
 * nothing for a while lets the watch sleep. */
bool flow_busy(void)
{
    int64_t quiet = now_ms() + TCP_IDLE_MS - ANSWER_MS;

    for (int i = 0; i < FLOWS; i++)
        if (flows[i].state == FL_WAIT || flows[i].state == FL_OPENING || flows[i].state == FL_ACCEPT ||
            (flows[i].state == FL_OPEN && flows[i].proto == IPPROTO_TCP && flows[i].until > quiet))
            return true;
    for (int i = 0; i < QUERIES; i++)
        if (queries[i].used)
            return true;
    return false;
}

static void grace_over(void *arg)
{
    (void)arg;
    flow_update();
}

void flow_online(void)
{
    timer_stop(&grace);
    flow_update();
    flows_kick();
}

void flow_offline(void)
{
    timer_set(&grace, GRACE_MS);
    for (int i = 0; i < FLOWS; i++)
        if (flows[i].state == FL_OPENING) {
            /* never answered: asked again after the reconnect */
            flows[i].st = NULL;
            flows[i].state = FL_WAIT;
            flow_until(&flows[i], WAIT_LINK_MS);
        }
    for (int i = 0; i < QUERIES; i++)
        if (queries[i].used && queries[i].sent) {
            queries[i].sent = false;
            queries[i].until = now_ms() + WAIT_LINK_MS;
            arm(queries[i].until);
        }
}

void flow_update(void)
{
    bool on = (mode == MODE_AUTO || (mode == MODE_REQUEST && acquired)) && (link_mux() || grace.at);

    if (tun_route(on, cfg.uid_first, cfg.uid_last) < 0)
        fprintf(stderr, "routes: %m\n");
    if (mode == MODE_OFF)
        for (int i = 0; i < FLOWS; i++)
            if (flows[i].state != FL_FREE && flows[i].state != FL_LINGER)
                flow_fail(&flows[i], MC_POLICY);
}

/* Streams */

static void op_opened(void *ctx, struct mux_stream *st, uint8_t code)
{
    struct flow *f = st->user;
    struct packet p;
    uint8_t syn[128];

    (void)ctx;
    if (speed_owns(st)) {
        speed_opened(st, code);
        return;
    }
    if (code != MC_OK) {
        f->st = NULL;
        if (code == MC_LIMIT) {
            f->state = FL_WAIT; /* until another one closes */
            return;
        }
        flow_refuse(f, code);
        f->state = FL_FREE;
        return;
    }
    if (f->proto == IPPROTO_UDP)
        return;
    f->state = FL_ACCEPT;
    memcpy(syn, f->head, f->head_len);
    if (!packet_parse(&p, syn, f->head_len))
        return;
    packet_rewrite(&p, TUN_GW, f->nat, TUN_ADDR, listen_port);
    tun_send(p.ip, p.len);
}

static bool op_incoming(void *ctx, struct mux_stream *st)
{
    (void)ctx;
    return speed_incoming(st);
}

static ssize_t op_write(void *ctx, struct mux_stream *st, const uint8_t *p, size_t len)
{
    struct flow *f = st->user;
    ssize_t n;

    (void)ctx;
    if (speed_owns(st))
        return speed_write(st, len);
    if (f->ev.fd < 0)
        return f->state == FL_ACCEPT ? 0 : -1;
    n = send(f->ev.fd, p, len, MSG_DONTWAIT | MSG_NOSIGNAL);
    if (n < 0)
        n = errno == EAGAIN || errno == EINTR ? 0 : -1;
    flow_until(f, TCP_IDLE_MS);
    if ((size_t)n < len)
        ev_set(&f->ev, f->ev.mask | EPOLLOUT);
    return n;
}

static ssize_t op_read(void *ctx, struct mux_stream *st, uint8_t *p, size_t len)
{
    struct flow *f = st->user;
    ssize_t n;

    (void)ctx;
    if (speed_owns(st))
        return speed_read(st, p, len);
    if (f->ev.fd < 0)
        return -1;
    n = recv(f->ev.fd, p, len, MSG_DONTWAIT);
    if (n < 0) {
        if (errno != EAGAIN && errno != EINTR)
            return -2;
        ev_set(&f->ev, f->ev.mask | EPOLLIN);
        return -1;
    }
    flow_until(f, TCP_IDLE_MS);
    if (!n)
        ev_set(&f->ev, f->ev.mask & ~EPOLLIN);
    return n;
}

static void op_fin(void *ctx, struct mux_stream *st)
{
    struct flow *f = st->user;

    (void)ctx;
    if (speed_owns(st))
        speed_fin(st);
    else if (f->ev.fd >= 0)
        shutdown(f->ev.fd, SHUT_WR);
}

static void op_closed(void *ctx, struct mux_stream *st, uint8_t code)
{
    struct flow *f = st->user;

    (void)ctx;
    if (speed_owns(st)) {
        speed_closed(st, code);
        return;
    }
    f->st = NULL;
    if (code == MC_LINK && f->state == FL_OPENING)
        return; /* flow_offline() */
    if (f->proto == IPPROTO_UDP) {
        if (code != MC_OK && code != MC_TIMEOUT && code != MC_LINK)
            flow_refuse(f, code);
        f->state = FL_FREE;
    } else {
        flow_close_fd(f, code != MC_OK);
        flow_end(f);
    }
    if (code != MC_LINK)
        flows_kick();
}

static void op_dgram(void *ctx, struct mux_stream *st, const uint8_t *p, size_t len)
{
    struct flow *f = st->user;
    uint8_t out[TUN_MTU];

    (void)ctx;
    if (len > MUX_DGRAM)
        return;
    tun_send(out, packet_udp(out, f->dst, f->dport, TUN_ADDR, f->sport, p, len));
    flow_until(f, UDP_IDLE_MS);
}

static void op_dns_reply(void *ctx, uint16_t id, const uint8_t *p, size_t len)
{
    (void)ctx;
    for (int i = 0; i < QUERIES; i++) {
        struct query *q = &queries[i];

        if (!q->used || !q->sent || q->id != id)
            continue;
        /* an answer to this question, whatever the id inside was made of */
        if (len >= 12 && len <= MUX_DGRAM && !memcmp(p, q->data, 2)) {
            dns_answer(q->sport, p, len);
            q->used = false;
        } else {
            dns_fail(q);
        }
        return;
    }
}

static void op_policy(void *ctx, uint8_t flags, uint32_t kib)
{
    (void)ctx;
    (void)kib;
    phone_online = flags & POL_ONLINE;
    phone_metered = flags & POL_METERED;
    state_changed();
}

static void op_pong(void *ctx, const uint8_t cookie[8])
{
    (void)ctx;
    speed_pong(cookie);
}

const struct mux_ops flow_ops = {
    .opened = op_opened, .incoming = op_incoming, .write = op_write, .read = op_read, .fin = op_fin,
    .closed = op_closed, .dgram = op_dgram, .dns_reply = op_dns_reply, .policy = op_policy, .pong = op_pong,
};

int flow_start(int fd)
{
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(TUN_ADDR) };
    socklen_t len = sizeof(a);

    for (int i = 0; i < FLOWS; i++)
        flows[i].ev.fd = -1;
    listen_ev = (struct ev){ .fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0), .cb = on_accept };
    if (listen_ev.fd < 0)
        return -1;
    /* inherited by the connections */
    setsockopt(listen_ev.fd, SOL_SOCKET, SO_RCVBUF, &(int){ SOCK_BUF }, sizeof(int));
    setsockopt(listen_ev.fd, SOL_SOCKET, SO_SNDBUF, &(int){ SOCK_BUF }, sizeof(int));
    if (bind(listen_ev.fd, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(listen_ev.fd, MUX_STREAMS) < 0 ||
        getsockname(listen_ev.fd, (struct sockaddr *)&a, &len) < 0)
        return -1;
    listen_port = ntohs(a.sin_port);
    tun_ev = (struct ev){ .fd = fd, .cb = on_tun };
    return ev_set(&listen_ev, EPOLLIN) < 0 || ev_set(&tun_ev, EPOLLIN) < 0 ? -1 : 0;
}
