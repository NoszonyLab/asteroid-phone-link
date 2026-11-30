/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PLINK_H
#define PLINK_H
#include <stdbool.h>
#include <stdint.h>

#include "ev.h"
#include "mux.h"

enum mode { MODE_OFF, MODE_REQUEST, MODE_AUTO };

struct config {
    const char *tun, *state_dir, *wake_path;
    uint32_t uid_first, uid_last;
    uint16_t psm;
    bool phy_2m;
    int le_credits; /* of the kernel, for the status only */
    const char *bluez_dir;
    /* the faster path, see fast.h */
    uint8_t fast_uuid[16];
    uint32_t fast_bytes;   /* of one transfer, before it is asked for */
    int fast_queue_ms;     /* or a transfer that lasts as long as this */
    int fast_quiet_ms;     /* closed after */
    int fast_timeout_ms;   /* for one attempt to reach the phone */
    int fast_attempts;     /* in a row */
    int fast_total_ms;     /* for all of them */
    int fast_stall_ms;     /* without a confirmation, given up */
    uint32_t fast_min_rate; /* kB/s of a transfer, below that LE is as good */
    int fast_rest_ms, fast_rest_max_ms; /* after a failure, doubled each time */
    bool no_page_scan;
    const char *unix_path, *fast_path; /* tests */
};

extern struct config cfg;

/* link.c: the listener and the sessions */
int link_start(void);
void link_stop(void);
void link_drop(void); /* every connection */
struct mux *link_mux(void); /* NULL without the phone */
uint16_t link_psm(void);    /* 0 when nothing listens */
void link_flush(void);
uint64_t link_rx(void), link_tx(void);
void link_bytes(uint64_t *le, uint64_t *fast);
/* Time in which something waited for the LE link, or for the phone's window */
void link_waits(uint64_t *link_ms, uint64_t *window_ms);
/* One line: why LE does not go faster */
void link_status(char *out, size_t len);
/* A moment later: how strong the signal is */
void link_measure(void);
void link_describe(char *out, size_t len);
uint32_t link_sessions(void), link_refused(void);

/* flow.c: packets to streams */
int flow_start(int tun_fd);
void flow_online(void);
void flow_offline(void);
void flow_update(void); /* routes for the mode and the link */
bool flow_busy(void);
extern const struct mux_ops flow_ops;

/* speed.c */
enum speed_on { ON_ANY, ON_LE, ON_CLASSIC };
typedef void speed_done(void *arg, const char *error, uint64_t bytes, uint64_t ms, uint64_t first_ms, int64_t ua,
                        const char *note);
int speed_start(uint8_t kind, uint32_t bytes, enum speed_on on, speed_done *done, void *arg);
typedef void ping_done(void *arg, unsigned got, unsigned lost, uint64_t min_us, uint64_t avg_us, uint64_t max_us);
int speed_ping(unsigned count, unsigned gap_ms, ping_done *done, void *arg);
void speed_pong(const uint8_t cookie[8]);
bool speed_incoming(struct mux_stream *st);
bool speed_owns(const struct mux_stream *st);
void speed_opened(struct mux_stream *st, uint8_t code);
ssize_t speed_write(struct mux_stream *st, size_t len);
ssize_t speed_read(struct mux_stream *st, uint8_t *p, size_t len);
void speed_fin(struct mux_stream *st);
void speed_closed(struct mux_stream *st, uint8_t code);
void speed_offline(void);

/* main.c: what D-Bus sees */
extern enum mode mode;
extern unsigned acquired;
extern bool phone_online, phone_metered;
void state_changed(void);
void mode_set(enum mode m);
const char *mode_name(enum mode m);
const char *state_name(void);

/* bus.c */
int bus_start(void);
void bus_process(void);
void bus_changed(void);
/* Whether the watch is in its power saving mode; calls back later, or at once if nobody knows */
void bus_power_saving(void (*cb)(bool saving));
#endif
