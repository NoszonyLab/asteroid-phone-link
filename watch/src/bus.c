/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <systemd/sd-bus.h>
#include <time.h>

#include "fast.h"
#include "hci.h"
#include "plink.h"

#define PATH "/org/asteroidos/PhoneLink"
#define NAME "org.asteroidos.PhoneLink"
#define IFACE "org.asteroidos.PhoneLink1"
#define HOLDERS 8
#define ADMIN "org.asteroidos.PhoneLink1.Admin"

static sd_bus *bus;
static struct ev ev;
static struct timer timer;

static int prop_state(sd_bus *b, const char *path, const char *iface, const char *prop, sd_bus_message *reply,
                      void *data, sd_bus_error *err)
{
    (void)b, (void)path, (void)iface, (void)data, (void)err;
    if (!strcmp(prop, "State"))
        return sd_bus_message_append(reply, "s", state_name());
    if (!strcmp(prop, "Mode"))
        return sd_bus_message_append(reply, "s", mode_name(mode));
    if (!strcmp(prop, "Online"))
        return sd_bus_message_append(reply, "b", link_mux() && phone_online);
    if (!strcmp(prop, "Metered"))
        return sd_bus_message_append(reply, "b", phone_metered);
    if (!strcmp(prop, "Psm"))
        return sd_bus_message_append(reply, "q", link_psm());
    if (!strcmp(prop, "Link")) {
        char text[400];
        size_t n;

        link_measure();
        link_describe(text, sizeof(text));
        n = strlen(text);
        if (n && link_mux()) {
            char classic[80];

            hci_classic_describe(classic, sizeof(classic));
            snprintf(text + n, sizeof(text) - n, "%s%s", *classic ? "; " : "", classic);
        }
        return sd_bus_message_append(reply, "s", text);
    }
    if (!strcmp(prop, "Fast"))
        return sd_bus_message_append(reply, "s", fast_state());
    if (!strcmp(prop, "FastReason"))
        return sd_bus_message_append(reply, "s", fast_reason());
    if (!strcmp(prop, "FastMode"))
        return sd_bus_message_append(reply, "s", fast_mode_name(fast_mode));
    if (!strcmp(prop, "LinkWaitMs") || !strcmp(prop, "WindowWaitMs")) {
        uint64_t link, window;

        link_waits(&link, &window);
        return sd_bus_message_append(reply, "t", *prop == 'L' ? link : window);
    }
    if (!strcmp(prop, "LeBytes") || !strcmp(prop, "FastBytes")) {
        uint64_t le, fast;

        link_bytes(&le, &fast);
        return sd_bus_message_append(reply, "t", *prop == 'L' ? le : fast);
    }
    if (!strcmp(prop, "RxBytes"))
        return sd_bus_message_append(reply, "t", link_rx());
    if (!strcmp(prop, "TxBytes"))
        return sd_bus_message_append(reply, "t", link_tx());
    if (!strcmp(prop, "Sessions"))
        return sd_bus_message_append(reply, "u", link_sessions());
    if (!strcmp(prop, "Refused"))
        return sd_bus_message_append(reply, "u", link_refused());
    return -ENOENT;
}

/* Who has called Acquire */
static struct holder {
    char name[32];
    sd_bus_slot *slot;
} holders[HOLDERS];

static struct holder *holder_find(const char *name)
{
    for (int i = 0; i < HOLDERS; i++)
        if (holders[i].slot && !strcmp(holders[i].name, name))
            return &holders[i];
    return NULL;
}

static void holders_update(void)
{
    acquired = 0;
    for (int i = 0; i < HOLDERS; i++)
        acquired += holders[i].slot != NULL;
    flow_update();
    state_changed();
}

static int on_owner(sd_bus_message *m, void *data, sd_bus_error *err)
{
    struct holder *h = data;
    const char *name, *old, *new;

    (void)err;
    if (sd_bus_message_read(m, "sss", &name, &old, &new) >= 0 && !*new && !strcmp(name, h->name)) {
        h->slot = sd_bus_slot_unref(h->slot);
        holders_update();
    }
    return 0;
}

static int m_acquire(sd_bus_message *m, void *data, sd_bus_error *err)
{
    const char *name = sd_bus_message_get_sender(m);
    struct holder *h = NULL;
    char match[200];
    int r;

    (void)data;
    if (mode == MODE_OFF)
        return sd_bus_error_set(err, IFACE ".Error.Off", "switched off");
    if (!name || strlen(name) >= sizeof(h->name))
        return -EINVAL;
    if (!holder_find(name)) {
        for (int i = 0; i < HOLDERS; i++)
            if (!holders[i].slot)
                h = &holders[i];
        if (!h)
            return sd_bus_error_set(err, SD_BUS_ERROR_LIMITS_EXCEEDED, "too many");
        strcpy(h->name, name);
        snprintf(match, sizeof(match), "type='signal',sender='org.freedesktop.DBus',member='NameOwnerChanged',arg0='%s'",
                 name);
        if ((r = sd_bus_add_match_async(bus, &h->slot, match, on_owner, NULL, h)) < 0)
            return r;
        holders_update();
    }
    return sd_bus_reply_method_return(m, "");
}

static int m_release(sd_bus_message *m, void *data, sd_bus_error *err)
{
    const char *name = sd_bus_message_get_sender(m);
    struct holder *h = name ? holder_find(name) : NULL;

    (void)data, (void)err;
    if (h) {
        h->slot = sd_bus_slot_unref(h->slot);
        holders_update();
    }
    return sd_bus_reply_method_return(m, "");
}

static int m_mode(sd_bus_message *m, void *data, sd_bus_error *err)
{
    const char *s;
    int r = sd_bus_message_read(m, "s", &s);

    (void)data;
    if (r < 0)
        return r;
    for (enum mode i = MODE_OFF; i <= MODE_AUTO; i++)
        if (!strcmp(s, mode_name(i))) {
            mode_set(i);
            return sd_bus_reply_method_return(m, "");
        }
    return sd_bus_error_set(err, SD_BUS_ERROR_INVALID_ARGS, "off, request or auto");
}

static int m_fast(sd_bus_message *m, void *data, sd_bus_error *err)
{
    const char *s;
    int r = sd_bus_message_read(m, "s", &s);

    (void)data;
    if (r < 0)
        return r;
    for (enum fast_mode i = FM_OFF; i <= FM_AUTO; i++)
        if (!strcmp(s, fast_mode_name(i))) {
            fast_set_mode(i);
            return sd_bus_reply_method_return(m, "");
        }
    return sd_bus_error_set(err, SD_BUS_ERROR_INVALID_ARGS, "off or auto");
}

static void (*saving_cb)(bool saving);

static int on_saving(sd_bus_message *m, void *data, sd_bus_error *err)
{
    void (*cb)(bool) = saving_cb;
    int saving = 0;

    (void)data, (void)err;
    if (sd_bus_message_is_method_error(m, NULL) || sd_bus_message_read(m, "b", &saving) < 0)
        saving = 0;
    saving_cb = NULL;
    if (cb)
        cb(saving);
    return 0;
}

void bus_power_saving(void (*cb)(bool saving))
{
    if (saving_cb) {
        saving_cb = cb;
        return;
    }
    saving_cb = cb;
    if (!bus || sd_bus_call_method_async(bus, NULL, "com.nokia.mce", "/com/nokia/mce/request",
                                         "com.nokia.mce.request", "get_psm_state", on_saving, NULL, "") < 0) {
        saving_cb = NULL;
        cb(false);
    }
}

static void speed_reply(void *arg, const char *error, uint64_t bytes, uint64_t ms, uint64_t first_ms, int64_t ua,
                        const char *note)
{
    sd_bus_message *m = arg;

    if (!error)
        sd_bus_reply_method_return(m, "tttxs", bytes, ms, first_ms, ua, note);
    else
        sd_bus_reply_method_errorf(m, IFACE ".Error.Failed", "%s, after %llu bytes", error,
                                   (unsigned long long)bytes);
    sd_bus_message_unref(m);
}

static int m_speed(sd_bus_message *m, void *data, sd_bus_error *err)
{
    const char *dir, *on;
    uint32_t bytes;
    int r = sd_bus_message_read(m, "sus", &dir, &bytes, &on);

    (void)data;
    if (r < 0)
        return r;
    if (speed_start(!strcmp(dir, "up") ? KIND_SINK : KIND_SOURCE, bytes,
                    !strcmp(on, "le") ? ON_LE : !strcmp(on, "classic") ? ON_CLASSIC : ON_ANY, speed_reply,
                    sd_bus_message_ref(m)) < 0) {
        sd_bus_message_unref(m);
        return sd_bus_error_set(err, IFACE ".Error.Failed", "no phone, or a test is running");
    }
    return 1;
}

static void ping_reply(void *arg, unsigned got, unsigned lost, uint64_t min, uint64_t avg, uint64_t max)
{
    sd_bus_message *m = arg;

    sd_bus_reply_method_return(m, "uuttt", got, lost, min, avg, max);
    sd_bus_message_unref(m);
}

static int m_ping(sd_bus_message *m, void *data, sd_bus_error *err)
{
    uint32_t count, gap;
    int r = sd_bus_message_read(m, "uu", &count, &gap);

    (void)data;
    if (r < 0)
        return r;
    if (speed_ping(count, gap, ping_reply, sd_bus_message_ref(m)) < 0) {
        sd_bus_message_unref(m);
        return sd_bus_error_set(err, IFACE ".Error.Failed", "no phone, or a test is running");
    }
    return 1;
}

static const sd_bus_vtable vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_PROPERTY("State", "s", prop_state, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("Online", "b", prop_state, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("Metered", "b", prop_state, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("Mode", "s", prop_state, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("Psm", "q", prop_state, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("Link", "s", prop_state, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("Fast", "s", prop_state, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("FastReason", "s", prop_state, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("FastMode", "s", prop_state, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("LeBytes", "t", prop_state, 0, 0),
    SD_BUS_PROPERTY("LinkWaitMs", "t", prop_state, 0, 0),
    SD_BUS_PROPERTY("WindowWaitMs", "t", prop_state, 0, 0),
    SD_BUS_PROPERTY("FastBytes", "t", prop_state, 0, 0),
    SD_BUS_PROPERTY("RxBytes", "t", prop_state, 0, 0),
    SD_BUS_PROPERTY("TxBytes", "t", prop_state, 0, 0),
    SD_BUS_PROPERTY("Sessions", "u", prop_state, 0, 0),
    SD_BUS_PROPERTY("Refused", "u", prop_state, 0, 0),
    SD_BUS_METHOD("Acquire", "", "", m_acquire, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Release", "", "", m_release, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END,
};

static const sd_bus_vtable admin[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("SetMode", "s", "", m_mode, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SetFast", "s", "", m_fast, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SpeedTest", "sus", "tttxs", m_speed, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Ping", "uu", "uuttt", m_ping, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END,
};

void bus_changed(void)
{
    if (bus)
        sd_bus_emit_properties_changed(bus, PATH, IFACE, "State", "Online", "Metered", "Mode", "Psm", "Link", "Fast",
                                       "FastReason", "FastMode", NULL);
}

void bus_process(void)
{
    uint64_t until;
    int events, r;

    if (!bus)
        return;
    do
        r = sd_bus_process(bus, NULL);
    while (r > 0);
    if (r < 0 || (events = sd_bus_get_events(bus)) < 0) {
        /* the units start again together */
        fprintf(stderr, "system bus: %s\n", strerror(-r));
        ev_set(&ev, 0);
        bus = sd_bus_unref(bus);
        return;
    }
    ev_set(&ev, events ? (uint32_t)events : EPOLLIN);
    if (sd_bus_get_timeout(bus, &until) >= 0 && until != UINT64_MAX) {
        struct timespec ts;
        int64_t us;

        clock_gettime(CLOCK_MONOTONIC, &ts);
        us = (int64_t)until - (ts.tv_sec * 1000000LL + ts.tv_nsec / 1000);
        timer_set(&timer, us > 0 ? us / 1000 + 1 : 0);
    } else {
        timer_stop(&timer);
    }
}

static void on_bus(void *arg, uint32_t events)
{
    (void)arg, (void)events; /* bus_process() follows every event */
}

static void on_timer(void *arg)
{
    (void)arg;
}

int bus_start(void)
{
    int r;

    timer.cb = on_timer;
    if ((r = sd_bus_open_system(&bus)) < 0 ||
        (r = sd_bus_add_object_vtable(bus, NULL, PATH, IFACE, vtable, NULL)) < 0 ||
        (r = sd_bus_add_object_vtable(bus, NULL, PATH, ADMIN, admin, NULL)) < 0 ||
        (r = sd_bus_request_name(bus, NAME, 0)) < 0) {
        fprintf(stderr, "system bus: %s\n", strerror(-r));
        return -1;
    }
    ev = (struct ev){ .fd = sd_bus_get_fd(bus), .cb = on_bus };
    bus_process();
    return 0;
}
