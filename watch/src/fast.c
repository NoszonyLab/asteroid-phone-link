/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "fast.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "hci.h"
#include "plink.h"
#include "save.h"
#include "sdp.h"
#include "wake.h"

#define SOL_RFCOMM 18
#define RFCOMM_CONNINFO 2
#define SOL_BLUETOOTH 274
#define BT_SECURITY 4
#define BT_SECURITY_HIGH 3
#define BTPROTO_L2CAP 0
#define BTPROTO_RFCOMM 3
#define TX_BUF 32768
#define BURST_GAP_MS 1500 /* a pause of this length ends what counts as one transfer */
#define ANSWER_MS 4000    /* of the phone, over LE */
#define HELLO_MS 5000
#define RESUME_MS 10000
#define TICK_MS 500
#define HURT_MS 4000      /* of connecting, in which LE carries less than a quarter */
#define GRACE_MS 3000     /* until the slow path has brought what it still had */
#define SLOW_TICKS 10
#define CONFIRM_MS 100
#define PRIME 4096
#define STRIKES 3
#define STRIKE_REST_MS 3000
#define REFUSE_MS 30000   /* after the last attempt: a pairing that it began may still come */
#define BURST_RATE 8      /* kB/s: less than that is not something that waits for the link */

struct sockaddr_l2 {
    sa_family_t family;
    uint16_t psm;
    uint8_t bdaddr[6];
    uint16_t cid;
    uint8_t type;
};

struct sockaddr_rc {
    sa_family_t family;
    uint8_t bdaddr[6];
    uint8_t channel;
};

enum state { ST_IDLE, ST_RETRY, ST_PSM, ST_ASKED, ST_SDP, ST_CONNECT, ST_HELLO, ST_ON };

enum fast_mode fast_mode = FM_AUTO;

static struct session *s;
static bool possible, key;
static char lost_key[CLASSIC_KEY]; /* that the phone has no longer */
static int64_t refuse_until;
static uint8_t local_addr[6], peer_addr[6];
static enum state state;
static struct ev ev = { .fd = -1 };
static struct sdp sdp;
static uint8_t token[FAST_TOKEN];
static int64_t last_traffic, burst_since, rest_until;
static uint64_t burst;
static int rest_ms;
static const char *reason = "";
/* Attempts in a row */
static int tries;
static int64_t series_until;
static int channel; /* that the phone has told, 0 if it cannot */
/* LE while connecting, against what it was before */
static uint64_t le_rate, le_bytes;
static int64_t connect_since;
/* The fast path while it is on */
static uint64_t confirmed, window_confirmed;
static int64_t progress, on_since;
static int busy_ticks, ticks, strikes;

static int hold; /* 1 up, -1 down */
static fast_done *hold_done;
static void *hold_arg;

static void on_deadline(void *arg);
static void on_quiet(void *arg);
static void on_resume(void *arg);
static void on_tick(void *arg);
static void on_retry(void *arg);
static void on_confirm(void *arg);
static struct timer deadline = { .cb = on_deadline }, quiet = { .cb = on_quiet }, resume = { .cb = on_resume },
                    tick = { .cb = on_tick }, retry = { .cb = on_retry }, confirm = { .cb = on_confirm };

static const char *const modes[] = { "off", "auto" };

const char *fast_mode_name(enum fast_mode m) { return modes[m]; }
const char *fast_reason(void) { return reason; }

const char *fast_state(void)
{
    if (!s)
        return "";
    if (state == ST_ON)
        return "on";
    if (state != ST_IDLE)
        return "connecting";
    if (fast_mode == FM_OFF)
        return "off";
    if (!possible || !key)
        return "not possible";
    return rest_until > now_ms() ? "resting" : "idle";
}

bool fast_busy(void)
{
    /* on as well: asleep, nobody would close it */
    return state != ST_IDLE || (s && s->fast == FAST_RESUMING);
}

/* Why there is no classic key to use, or NULL */
static const char *no_key(void)
{
    char k[CLASSIC_KEY];

    if (cfg.fast_path)
        return NULL;
    if (!hci_classic_key(local_addr, peer_addr, k))
        return "no authenticated classic key, pair again";
    return *lost_key && !strcmp(k, lost_key) ? "the phone has lost the classic key, pair again" : NULL;
}

static void tell(bool ok)
{
    fast_done *cb = hold_done;

    hold_done = NULL;
    if (cb)
        cb(hold_arg, ok);
}

static void close_fd(void)
{
    if (ev.fd < 0)
        return;
    ev_set(&ev, 0);
    close(ev.fd);
    ev.fd = -1;
}

static void stop(const char *why)
{
    enum state was = state;

    if (was == ST_IDLE)
        return;
    fprintf(stderr, "fast path: %s\n", why);
    reason = "";
    state = ST_IDLE;
    timer_stop(&quiet);
    timer_stop(&tick);
    timer_stop(&retry);
    timer_stop(&confirm);
    timer_stop(&deadline);
    close_fd();
    hci_classic(-1);
    memset(token, 0, sizeof(token));
    burst = 0;
    if (s) {
        if (was == ST_HELLO || was == ST_ON) {
            session_fast_down(s);
            timer_set(&resume, RESUME_MS);
        } else if (was != ST_PSM && was != ST_RETRY) {
            session_control(s, PATH_LE, CT_CANCEL, &s->gen, 1);
        }
    }
    state_changed();
}

/* Worth no second try for a while, and longer each time */
static void given_up(const char *why)
{
    tries = 0;
    rest_ms = rest_ms ? rest_ms * 2 : cfg.fast_rest_ms;
    if (rest_ms > cfg.fast_rest_max_ms)
        rest_ms = cfg.fast_rest_max_ms;
    rest_until = now_ms() + rest_ms;
    stop(why);
    reason = why;
    tell(false);
}

/* This attempt. The phone's radio may be busy with something else for some
 * seconds, so there are others, at moments that do not follow a pattern. */
static void failed(const char *why)
{
    int wait = 500 + rand() % 2000;

    if (!s || state == ST_ON || tries >= cfg.fast_attempts || now_ms() + wait >= series_until) {
        given_up(why);
        return;
    }
    stop(why);
    reason = why;
    state = ST_RETRY;
    timer_set(&retry, wait);
}

static void on_deadline(void *arg)
{
    (void)arg;
    if (state != ST_IDLE && state != ST_ON)
        failed(state == ST_ASKED ? "no answer" : state == ST_SDP ? "not found in time"
               : state == ST_CONNECT                             ? "not connected in time"
                                                                 : "no greeting");
}

static void on_resume(void *arg)
{
    (void)arg;
    if (s && s->fast == FAST_RESUMING && !s->error)
        s->error = "the phone does not take over from the fast path";
}

static void on_quiet(void *arg)
{
    int64_t idle = now_ms() - last_traffic;

    (void)arg;
    if (state != ST_ON)
        return;
    /* not while it only waits for what the slow path still has to bring */
    if (hold == 1 || s->unacked_bytes >= FAST_UNACKED)
        timer_set(&quiet, cfg.fast_quiet_ms);
    else if (idle < cfg.fast_quiet_ms)
        timer_set(&quiet, cfg.fast_quiet_ms - idle);
    else {
        strikes = 0;
        stop("quiet");
    }
}

static void on_psm(bool saving)
{
    if (state != ST_PSM)
        return;
    if (!s) {
        state = ST_IDLE;
    } else if (saving) {
        state = ST_IDLE;
        reason = "power saving";
        rest_until = now_ms() + cfg.fast_rest_ms;
        tell(false);
        state_changed();
    } else {
        s->gen++;
        if (!s->gen)
            s->gen = 1;
        state = ST_ASKED;
        session_control(s, PATH_LE, CT_REQUEST, &s->gen, 1);
        timer_set(&deadline, ANSWER_MS);
        state_changed();
    }
}

static bool can(void)
{
    return s && possible && fast_mode == FM_AUTO && (state == ST_IDLE || state == ST_RETRY) && s->fast == FAST_OFF && !s->resend &&
           s->mux.online;
}

static void ask(void)
{
    if (!can())
        return;
    timer_stop(&retry);
    /* it can have come in the meantime, with a new pairing */
    key = !no_key();
    if (!key) {
        state = ST_IDLE;
        rest_until = now_ms() + cfg.fast_rest_ms;
        reason = no_key();
        tell(false);
        state_changed();
        return;
    }
    if (state == ST_IDLE) {
        int64_t lasted = now_ms() - burst_since;

        tries = 0;
        series_until = now_ms() + cfg.fast_total_ms;
        le_rate = burst && lasted >= 500 ? burst / lasted : 0;
    }
    tries++;
    state = ST_PSM;
    burst = 0;
    bus_power_saving(on_psm);
}

/* The transfer may be over before the connection is there */
static bool needed(void)
{
    for (int i = 0; s && i < MUX_STREAMS; i++)
        if (s->mux.st[i].used)
            return true;
    return hold == 1;
}

static void on_retry(void *arg)
{
    (void)arg;
    if (state != ST_RETRY)
        return;
    if (!needed())
        stop("no longer needed");
    else if (now_ms() >= series_until)
        given_up(reason);
    else if (can())
        ask();
    else
        timer_set(&retry, TICK_MS); /* what the last attempt has left behind */
}

/* Everything but the attempt at hand comes before it */
static void slow_down(const char *why)
{
    if (++strikes < STRIKES) {
        stop(why);
        reason = why;
        rest_until = now_ms() + STRIKE_REST_MS;
        tell(false);
    } else {
        strikes = 0;
        given_up(why);
    }
}

static void on_confirm(void *arg)
{
    (void)arg;
    if (s && state == ST_ON)
        session_fast_ack(s);
}

static void on_tick(void *arg)
{
    int64_t now = now_ms();
    bool busy;

    (void)arg;
    if (!s || state == ST_IDLE)
        return;
    timer_set(&tick, TICK_MS);
    if (state == ST_SDP || state == ST_CONNECT) {
        if (!needed())
            stop("no longer needed");
        else if (hold != 1 && le_rate && now - connect_since >= HURT_MS &&
            le_bytes < le_rate * (uint64_t)(now - connect_since) / 4)
            given_up("LE has come to a halt meanwhile");
        return;
    }
    if (state != ST_ON)
        return;
    busy = (ev.mask & EPOLLOUT) || s->unacked_bytes >= FAST_UNACKED / 2;
    if (s->confirmed != confirmed || !s->unacked_bytes)
        progress = now;
    confirmed = s->confirmed;
    if (now - on_since < GRACE_MS && confirmed == window_confirmed) {
        progress = now;
        return;
    }
    /* what the controller still holds would be in the way of LE, and the next one
     * had better be a new connection */
    if (now - progress >= cfg.fast_stall_ms &&
        ((s->mux.peer_features & MUX_FEATURE_ACKS) || s->unacked_bytes >= FAST_ACK)) {
        hci_classic_end();
        slow_down("stalled");
        return;
    }
    busy_ticks += busy;
    if (++ticks < SLOW_TICKS)
        return;
    if (busy_ticks >= SLOW_TICKS * 8 / 10 &&
        confirmed - window_confirmed < (uint64_t)cfg.fast_min_rate * TICK_MS * SLOW_TICKS) {
        hci_classic_end();
        slow_down("slower than LE");
        return;
    }
    ticks = busy_ticks = 0;
    window_confirmed = confirmed;
}

static void maybe(void)
{
    int64_t now = now_ms();

    if (hold || rest_until > now || state != ST_IDLE || !can())
        return;
    if (burst >= cfg.fast_bytes ||
        (now - burst_since >= cfg.fast_queue_ms && burst >= (uint64_t)(now - burst_since) * BURST_RATE))
        ask();
}

void fast_traffic(size_t n)
{
    int64_t now = now_ms();

    if (now - last_traffic > BURST_GAP_MS || !burst) {
        burst = 0;
        burst_since = now;
    }
    last_traffic = now;
    burst += n;
    le_bytes += n;
    if (state != ST_ON && burst >= cfg.fast_bytes / 16)
        hci_hurry();
    maybe();
}

static int nonblocking_connect(int fd, const void *a, socklen_t len)
{
    if (fd < 0)
        return -1;
    if (connect(fd, a, len) < 0 && errno != EINPROGRESS && errno != EAGAIN)
        return -1;
    return 0;
}

static void on_fast(void *arg, uint32_t events);
static void discover(void);

static void connect_to(int channel)
{
#ifdef TEST_TRANSPORT
    struct sockaddr_un u = { .sun_family = AF_UNIX };

    if (cfg.fast_path) {
        ev = (struct ev){ .fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0), .cb = on_fast };
        snprintf(u.sun_path, sizeof(u.sun_path), "%s", cfg.fast_path);
        state = ST_CONNECT;
        if (nonblocking_connect(ev.fd, &u, sizeof(u)) < 0)
            failed("not connected");
        else
            ev_set(&ev, EPOLLOUT);
        return;
    }
#endif
    struct sockaddr_rc a = { .family = AF_BLUETOOTH, .channel = channel };
    struct { uint8_t level, key_size; } sec = { BT_SECURITY_HIGH, 0 };

    close_fd();
    memcpy(a.bdaddr, peer_addr, 6);
    ev = (struct ev){ .fd = socket(AF_BLUETOOTH, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, BTPROTO_RFCOMM), .cb = on_fast };
    state = ST_CONNECT;
    if (ev.fd < 0 || setsockopt(ev.fd, SOL_BLUETOOTH, BT_SECURITY, &sec, sizeof(sec)) < 0)
        given_up("no RFCOMM");
    else if (nonblocking_connect(ev.fd, &a, sizeof(a)) < 0)
        failed("not connected"); /* the last one may still be closing */
    else
        ev_set(&ev, EPOLLOUT);
}

static void connecting(void)
{
    connect_since = now_ms();
    refuse_until = connect_since + cfg.fast_timeout_ms + REFUSE_MS;
    le_bytes = 0;
    timer_set(&deadline, cfg.fast_timeout_ms);
    timer_set(&tick, TICK_MS);
}

static void discover(void)
{
    struct sockaddr_l2 a = { .family = AF_BLUETOOTH, .psm = SDP_PSM };

#ifdef TEST_TRANSPORT
    if (cfg.fast_path) {
        connect_to(0);
        return;
    }
#endif
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    a.psm = __builtin_bswap16(a.psm);
#endif
    memcpy(a.bdaddr, peer_addr, 6);
    sdp_init(&sdp, cfg.fast_uuid);
    ev = (struct ev){ .fd = socket(AF_BLUETOOTH, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, BTPROTO_L2CAP), .cb = on_fast };
    state = ST_SDP;
    if (nonblocking_connect(ev.fd, &a, sizeof(a)) < 0)
        failed("no SDP");
    else
        ev_set(&ev, EPOLLOUT);
}

static bool so_error(void)
{
    int err = 0;

    getsockopt(ev.fd, SOL_SOCKET, SO_ERROR, &err, &(socklen_t){ sizeof(err) });
    if (err)
        fprintf(stderr, "fast path: %s\n", strerror(err));
    return err != 0;
}

static void on_sdp(uint32_t events)
{
    uint8_t b[1024];
    ssize_t n;
    int channel;

    if (events & EPOLLOUT) {
        n = sdp_request(&sdp, b);
        if (so_error() || send(ev.fd, b, n, MSG_NOSIGNAL) != n)
            failed("not reachable");
        else
            ev_set(&ev, EPOLLIN);
        return;
    }
    n = recv(ev.fd, b, sizeof(b), MSG_DONTWAIT);
    if (n < 0 && errno == EAGAIN)
        return;
    channel = n > 0 ? sdp_response(&sdp, b, n) : -1;
    if (channel < 0)
        failed("no such service");
    else if (channel)
        connect_to(channel);
    else
        ev_set(&ev, EPOLLOUT);
}

static void fast_send(void)
{
    const uint8_t *p;
    size_t n;

    while (s && ev.fd >= 0 && (state == ST_ON || state == ST_HELLO) && (n = session_output(s, PATH_FAST, &p))) {
        ssize_t w = send(ev.fd, p, n, MSG_DONTWAIT | MSG_NOSIGNAL);

        if (w < 0 && (errno == EAGAIN || errno == EINTR)) {
            ev_set(&ev, EPOLLIN | EPOLLOUT);
            return;
        }
        if (w <= 0) {
            /* the phone can have closed it before it was greeted: one attempt of several */
            if (state == ST_HELLO)
                failed("not accepted");
            else
                slow_down("send failed");
            return;
        }
        session_sent(s, PATH_FAST, w);
        fast_traffic(w);
        wake_touch();
    }
    if (ev.fd >= 0 && (state == ST_ON || state == ST_HELLO))
        ev_set(&ev, EPOLLIN);
}

static void on_fast(void *arg, uint32_t events)
{
    uint8_t b[16384];
    ssize_t n;

    (void)arg;
    if (state == ST_SDP) {
        on_sdp(events);
        return;
    }
    if (state == ST_CONNECT) {
        uint8_t hello[1 + FAST_TOKEN];
        bool refused = so_error();

        if (refused || (events & (EPOLLHUP | EPOLLERR))) {
            /* the channel is not what the phone believed: look it up */
            if (channel > 0 && now_ms() - connect_since < cfg.fast_timeout_ms / 2) {
                channel = 0;
                close_fd();
                discover();
            } else {
                /* or it was connected and closed at once */
                failed(refused ? "refused" : "not accepted");
            }
            return;
        }
        setsockopt(ev.fd, SOL_SOCKET, SO_SNDBUF, &(int){ TX_BUF }, sizeof(int));
        {
            struct { uint16_t handle; uint8_t class[3]; } info;

            if (!cfg.fast_path &&
                getsockopt(ev.fd, SOL_RFCOMM, RFCOMM_CONNINFO, &info, &(socklen_t){ sizeof(info) }) == 0)
                hci_classic(info.handle);
        }
        state = ST_HELLO;
        timer_set(&deadline, HELLO_MS);
        session_fast_open(s);
        s->fast = FAST_HELLO;
        hello[0] = s->gen;
        memcpy(hello + 1, token, FAST_TOKEN);
        session_control(s, PATH_FAST, CT_HELLO, hello, sizeof(hello));
        fast_send();
        return;
    }
    if (events & EPOLLOUT)
        fast_send();
    if (ev.fd < 0 || !(events & ~EPOLLOUT))
        return;
    n = recv(ev.fd, b, sizeof(b), MSG_DONTWAIT);
    if (n < 0 && (errno == EAGAIN || errno == EINTR))
        return;
    if (n <= 0) {
        if (state == ST_ON)
            slow_down("closed by the phone");
        else
            failed("not accepted");
        return;
    }
    wake_touch();
    fast_traffic(n);
    {
        bool greeting = state == ST_HELLO && !s->error;

        session_input(s, PATH_FAST, b, n); /* link_flush() looks for errors */
        if (greeting && state == ST_HELLO && s->error) {
            /* another service has that channel: this attempt, not the session */
            s->error = NULL;
            failed("not the phone's service");
        }
    }
}

void fast_flush(void)
{
    /* LE can have brought what the records of the fast path waited for */
    if (s && state == ST_ON && s->rx_unacked && !confirm.at)
        timer_set(&confirm, CONFIRM_MS);
    if (s && ev.fd >= 0 && (ev.mask & EPOLLOUT) == 0 && session_pending(s, PATH_FAST))
        fast_send();
}

bool fast_called(const uint8_t peer[6])
{
    return now_ms() < refuse_until && !memcmp(peer, peer_addr, 6);
}

void fast_no_key(void)
{
    /* Remembered over sessions: BlueZ ends the LE connection as well for it */
    hci_classic_key(local_addr, peer_addr, lost_key);
    key = false;
    given_up("the phone has lost the classic key, pair again");
}

void fast_control(enum control type, const uint8_t *p, size_t len)
{
    if (len < 1 || p[0] != s->gen)
        return;
    switch (type) {
    case CT_OFFER:
        if (state == ST_ASKED && len >= 1 + FAST_TOKEN) {
            memcpy(token, p + 1, FAST_TOKEN);
            channel = len > 1 + FAST_TOKEN && p[1 + FAST_TOKEN] <= 30 ? p[1 + FAST_TOKEN] : 0;
            connecting();
            if (channel)
                connect_to(channel);
            else
                discover();
        }
        break;
    case CT_REFUSE:
        if (state == ST_ASKED)
            given_up(len > 1 && p[1] == 2 ? "the phone saves power" : len > 1 && p[1] == 1 ? "switched off on the phone"
                                                                                       : "refused by the phone");
        break;
    case CT_READY:
        if (state != ST_HELLO)
            break;
        state = ST_ON;
        rest_ms = 0;
        reason = "";
        tries = 0;
        timer_stop(&deadline);
        last_traffic = progress = on_since = now_ms();
        confirmed = window_confirmed = s->confirmed;
        ticks = busy_ticks = 0;
        session_fast_up(s);
        /* A connection that only receives is seen to crawl, one that has sent is not: send */
        mux_pad(&s->mux, PRIME);
        timer_set(&quiet, cfg.fast_quiet_ms);
        fprintf(stderr, "fast path: on\n");
        tell(true);
        state_changed();
        break;
    case CT_RESUME:
        if (state == ST_HELLO || state == ST_ON) {
            stop("ended by the phone");
            reason = "ended by the phone";
            tell(false);
        }
        timer_stop(&resume);
        break;
    default:
        break;
    }
}

static void page_scan(void)
{
    hci_no_page_scan(possible && fast_mode == FM_AUTO && !cfg.fast_path && cfg.no_page_scan ? peer_addr : NULL);
}

void fast_session(struct session *new, const uint8_t local[6], const uint8_t peer[6], bool classic)
{
    if (state != ST_IDLE) {
        s = NULL; /* nothing more to say to it */
        stop("the phone is gone");
    }
    timer_stop(&resume);
    tell(false);
    s = new;
    tries = 0;
    burst = 0;
    rest_until = rest_ms = strikes = 0;
    possible = key = false;
    reason = "";
    if (!s)
        return;
    if (classic && local)
        memcpy(local_addr, local, 6), memcpy(peer_addr, peer, 6);
    if (!(s->mux.peer_features & MUX_FEATURE_FAST))
        reason = "the phone's app is older";
    else if (!classic)
        reason = "no public address";
    else
        possible = true;
    if (possible) {
        const char *why = no_key();

        key = !why;
        if (why)
            reason = why;
    }
    page_scan();
}

void fast_describe(char *out, size_t len)
{
    char classic[80];

    if (state != ST_ON) {
        snprintf(out, len, "fast path %s", fast_state());
        return;
    }
    hci_classic_describe(classic, sizeof(classic));
    snprintf(out, len, "%s, unconfirmed %zu for %lld ms, %s, ahead %zu", classic, s->unacked_bytes,
             (long long)(s->unacked_bytes ? now_ms() - progress : 0), ev.mask & EPOLLOUT ? "socket full" : "socket free",
             s->stash_bytes);
}

void fast_load(void)
{
    int m = save_load(cfg.state_dir, "fast", modes, FM_AUTO + 1);

    if (m >= 0)
        fast_mode = m;
}

void fast_set_mode(enum fast_mode m)
{
    fast_mode = m;
    if (save_store(cfg.state_dir, "fast", modes[m]) < 0)
        fprintf(stderr, "%s/fast: %m\n", cfg.state_dir);
    if (m == FM_OFF) {
        stop("switched off");
        reason = "switched off";
        tell(false);
    } else {
        lost_key[0] = 0;
        key = possible && !no_key();
        reason = possible && !key ? no_key() : "";
    }
    if (s && possible && m == FM_OFF)
        hci_page_scan(peer_addr);
    else if (s)
        page_scan();
    rest_until = rest_ms = 0;
    state_changed();
}

void fast_hold(bool up, fast_done *done, void *arg)
{
    hold = up ? 1 : -1;
    hold_done = done;
    hold_arg = arg;
    if (!up) {
        stop("speed test");
        tell(true);
    } else if (state == ST_ON) {
        tell(true);
    } else if (!can()) {
        if (state == ST_IDLE && !*reason)
            reason = "not now";
        if (state == ST_IDLE)
            tell(false);
    } else {
        ask();
    }
}

void fast_release(void)
{
    hold = 0;
    last_traffic = now_ms();
}
