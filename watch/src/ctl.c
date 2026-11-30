/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <systemd/sd-bus.h>

#define NAME "org.asteroidos.PhoneLink"
#define PATH "/org/asteroidos/PhoneLink"
#define IFACE "org.asteroidos.PhoneLink1"
#define ADMIN "org.asteroidos.PhoneLink1.Admin"

static sd_bus *bus;

static int die(const sd_bus_error *e, int r)
{
    fprintf(stderr, "%s\n", e && e->message ? e->message : strerror(-r));
    return 1;
}

static int call(sd_bus_message **reply, const char *method, uint64_t timeout, const char *types, ...)
{
    sd_bus_error e = SD_BUS_ERROR_NULL;
    sd_bus_message *m = NULL;
    va_list ap;
    int r;

    r = sd_bus_message_new_method_call(bus, &m, NAME, PATH, ADMIN, method);
    if (r >= 0 && types) {
        va_start(ap, types);
        r = sd_bus_message_appendv(m, types, ap);
        va_end(ap);
    }
    if (r >= 0)
        r = sd_bus_call(bus, m, timeout, &e, reply);
    sd_bus_message_unref(m);
    if (r < 0)
        die(&e, r);
    sd_bus_error_free(&e);
    return r;
}

static int status(void)
{
    static const char *const s[] = { "State", "Mode", "Link", "Fast", "FastReason", "FastMode" };
    static const char *const b[] = { "Online", "Metered" };
    static const char *const t[] = { "RxBytes", "TxBytes", "LeBytes", "FastBytes" };
    static const char *const u[] = { "Sessions", "Refused" };
    sd_bus_error e = SD_BUS_ERROR_NULL;
    int r;

    for (int i = 0; i < 6; i++) {
        char *v = NULL;

        if ((r = sd_bus_get_property_string(bus, NAME, PATH, IFACE, s[i], &e, &v)) < 0)
            return die(&e, r);
        if (*v)
            printf("%s: %s\n", s[i], v);
        free(v);
    }
    for (int i = 0; i < 2; i++) {
        int v;

        if ((r = sd_bus_get_property_trivial(bus, NAME, PATH, IFACE, b[i], &e, 'b', &v)) < 0)
            return die(&e, r);
        printf("%s: %s\n", b[i], v ? "yes" : "no");
    }
    {
        uint16_t v;

        if ((r = sd_bus_get_property_trivial(bus, NAME, PATH, IFACE, "Psm", &e, 'q', &v)) < 0)
            return die(&e, r);
        printf("Psm: 0x%02x\n", v);
    }
    for (int i = 0; i < 4; i++) {
        uint64_t v;

        if ((r = sd_bus_get_property_trivial(bus, NAME, PATH, IFACE, t[i], &e, 't', &v)) < 0)
            return die(&e, r);
        printf("%s: %" PRIu64 "\n", t[i], v);
    }
    for (int i = 0; i < 2; i++) {
        uint32_t v;

        if ((r = sd_bus_get_property_trivial(bus, NAME, PATH, IFACE, u[i], &e, 'u', &v)) < 0)
            return die(&e, r);
        printf("%s: %" PRIu32 "\n", u[i], v);
    }
    return 0;
}

static int speed(const char *dir, const char *kb, const char *on)
{
    uint64_t bytes, ms, first;
    int64_t ua;
    sd_bus_message *m = NULL;

    if (call(&m, "SpeedTest", 220 * 1000000ULL, "sus", dir, (uint32_t)(kb ? strtoul(kb, NULL, 10) : 256) * 1000, on) < 0 ||
        sd_bus_message_read(m, "tttx", &bytes, &ms, &first, &ua) < 0)
        return 1;
    printf("%s: %" PRIu64 " bytes in %" PRIu64 " ms, %.1f kB/s", dir, bytes, ms, ms ? (double)bytes / ms : 0);
    if (first)
        printf(", first after %" PRIu64 " ms", first);
    if (ua)
        printf(", battery %.1f mA", ua / 1000.0);
    putchar('\n');
    return 0;
}

static int ping(const char *count, const char *gap)
{
    uint32_t got, lost;
    uint64_t min, avg, max;
    sd_bus_message *m = NULL;

    if (call(&m, "Ping", 0xffffffffULL * 1000, "uu", (uint32_t)(count ? strtoul(count, NULL, 10) : 10),
             (uint32_t)(gap ? strtoul(gap, NULL, 10) : 200)) < 0 ||
        sd_bus_message_read(m, "uuttt", &got, &lost, &min, &avg, &max) < 0)
        return 1;
    printf("%u answers, %u lost; %.1f / %.1f / %.1f ms\n", got, lost, min / 1e3, avg / 1e3, max / 1e3);
    return lost || !got;
}

int main(int argc, char **argv)
{
    const char *cmd = argc > 1 ? argv[1] : "status", *a = argc > 2 ? argv[2] : NULL, *b = argc > 3 ? argv[3] : NULL;
    sd_bus_message *m = NULL;
    int r = sd_bus_open_system(&bus);

    if (r < 0)
        return die(NULL, r);
    if (!strcmp(cmd, "status"))
        return status();
    if (!strcmp(cmd, "mode") && a)
        return call(&m, "SetMode", 0, "s", a) < 0;
    if (!strcmp(cmd, "speed") && a && (!strcmp(a, "down") || !strcmp(a, "up")))
        return speed(a, b, argc > 4 ? argv[4] : "any");
    if (!strcmp(cmd, "fast") && a)
        return call(&m, "SetFast", 0, "s", a) < 0;
    if (!strcmp(cmd, "ping"))
        return ping(a, b);
    fputs("usage: phone-linkctl [status | mode off|request|auto |\n"
          "                      fast off|auto | speed down|up [kB [any|le|classic]] |\n"
          "                      ping [count [gap ms]]]\n", stderr);
    return 2;
}
