/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <fcntl.h>
#include <getopt.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/signalfd.h>
#include <sys/stat.h>
#include <systemd/sd-daemon.h>
#include <unistd.h>

#include "fast.h"
#include "hci.h"
#include "plink.h"
#include "sdp.h"
#include "tun.h"
#include "wake.h"

#define BUSY_MS 1000
#define FAST_UUID "00004002-0000-0000-0000-00a57e401d05"

struct config cfg = {
    .tun = "phone0",
    .state_dir = "/var/lib/phone-link",
    .wake_path = "/sys/power/wake_lock",
    .uid_first = 1000,
    .uid_last = 1000,
    .psm = 0xd7,
    .phy_2m = true,
    .le_credits = 10,
    .bluez_dir = "/var/lib/bluetooth",
    .fast_bytes = 96 * 1024,
    .fast_queue_ms = 3000,
    .fast_quiet_ms = 8000,
    .fast_timeout_ms = 10000,
    .fast_attempts = 4,
    .fast_total_ms = 45000,
    .fast_stall_ms = 3000,
    .fast_min_rate = 25,
    .fast_rest_ms = 60000,
    .fast_rest_max_ms = 30 * 60000,
    .no_page_scan = true,
};

enum mode mode = MODE_AUTO;
unsigned acquired;
bool phone_online, phone_metered;

static bool dirty, stop;

static void on_busy(void *arg);
static struct timer busy = { .cb = on_busy };

static const char *const modes[] = { "off", "request", "auto" };

const char *mode_name(enum mode m) { return modes[m]; }

const char *state_name(void)
{
    if (mode == MODE_OFF)
        return "off";
    if (!link_mux())
        return "disconnected";
    return flow_busy() ? "active" : "idle";
}

void state_changed(void)
{
    dirty = true;
}

static void mode_load(void)
{
    char path[256], s[16] = "";
    FILE *f;

    snprintf(path, sizeof(path), "%s/mode", cfg.state_dir);
    if (!(f = fopen(path, "re")))
        return;
    if (fscanf(f, "%15s", s) == 1)
        for (enum mode i = MODE_OFF; i <= MODE_AUTO; i++)
            if (!strcmp(s, modes[i]))
                mode = i;
    fclose(f);
}

void mode_set(enum mode m)
{
    char path[256];
    FILE *f;

    mode = m;
    snprintf(path, sizeof(path), "%s/mode", cfg.state_dir);
    if (!(f = fopen(path, "we")) || fprintf(f, "%s\n", modes[m]) < 0)
        fprintf(stderr, "%s: %m\n", path);
    if (f)
        fclose(f);
    flow_update();
    if (m == MODE_OFF)
        link_drop();
    link_start();
    state_changed();
}

static void on_busy(void *arg)
{
    (void)arg;
    if (flow_busy() || fast_busy()) {
        wake_touch();
        timer_set(&busy, BUSY_MS);
    } else {
        state_changed();
    }
}

static void on_signal(void *arg, uint32_t events)
{
    (void)arg, (void)events;
    stop = true;
}

static int fast_option(const char *arg)
{
    const struct { const char *name; int *to; } times[] = {
        { "queue", &cfg.fast_queue_ms }, { "quiet", &cfg.fast_quiet_ms }, { "timeout", &cfg.fast_timeout_ms },
        { "rest", &cfg.fast_rest_ms }, { "restmax", &cfg.fast_rest_max_ms }, { "attempts", &cfg.fast_attempts }, { "credits", &cfg.le_credits },
        { "total", &cfg.fast_total_ms }, { "stall", &cfg.fast_stall_ms },
    };
    const char *v = strchr(arg, '=');
    size_t n;

    if (!v)
        return -1;
    n = v++ - arg;
    if (n == 4 && !strncmp(arg, "uuid", n))
        return uuid_parse(v, cfg.fast_uuid);
    if (n == 5 && !strncmp(arg, "bytes", n)) {
        cfg.fast_bytes = strtoul(v, NULL, 10);
        return cfg.fast_bytes ? 0 : -1;
    }
    if (n == 4 && !strncmp(arg, "rate", n)) {
        cfg.fast_min_rate = strtoul(v, NULL, 10);
        return 0;
    }
    if (n == 4 && !strncmp(arg, "mode", n)) {
        fast_mode = strcmp(v, "off") ? FM_AUTO : FM_OFF;
        return 0;
    }
    for (unsigned i = 0; i < sizeof(times) / sizeof(*times); i++)
        if (strlen(times[i].name) == n && !strncmp(arg, times[i].name, n))
            return (*times[i].to = atoi(v)) > 0 ? 0 : -1;
    return -1;
}

static int usage(void)
{
    fputs("usage: phone-linkd [-i interface] [-p psm] [-u uid[-uid]] [-s state directory]\n"
          "                   [-w wake lock file] [-1] [-P] [-f name=value]...\n"
          "  -1  no 2M PHY\n"
          "  -P  leave page scan for the phone as it is\n"
          "  -f  fast path: bytes, queue, quiet, timeout, total, stall, rest, restmax (ms), attempts,\n"
          "      rate (kB/s), uuid, mode; credits: those of the kernel's LE channels, for the status\n", stderr);
    return 2;
}

int main(int argc, char **argv)
{
    static struct ev sig;
    sigset_t set;
    int opt, fd, r = 1;
    char *end;

    uuid_parse(FAST_UUID, cfg.fast_uuid);
    while ((opt = getopt(argc, argv, "i:p:u:s:w:f:1PU:F:")) != -1) {
        switch (opt) {
        case 'i': cfg.tun = optarg; break;
        case 'p': cfg.psm = strtoul(optarg, NULL, 0); break;
        case 'u':
            cfg.uid_first = cfg.uid_last = strtoul(optarg, &end, 10);
            if (*end == '-')
                cfg.uid_last = strtoul(end + 1, NULL, 10);
            break;
        case 's': cfg.state_dir = optarg; break;
        case 'w': cfg.wake_path = optarg; break;
        case '1': cfg.phy_2m = false; break;
        case 'P': cfg.no_page_scan = false; break;
        case 'f':
            if (fast_option(optarg) < 0)
                return usage();
            break;
#ifdef TEST_TRANSPORT
        case 'U': cfg.unix_path = optarg; break;
        case 'F': cfg.fast_path = optarg; break;
#endif
        default: return usage();
        }
    }
    if (optind != argc || cfg.psm < 0x80 || cfg.psm > 0xff || cfg.uid_last < cfg.uid_first)
        return usage();

    sigemptyset(&set);
    sigaddset(&set, SIGTERM);
    sigaddset(&set, SIGINT);
    sigprocmask(SIG_BLOCK, &set, NULL);
    signal(SIGPIPE, SIG_IGN);
    umask(077);
    if (ev_init() < 0)
        return 1;
    mkdir(cfg.state_dir, 0700);
    wake_init(cfg.wake_path);
    mode_load();
    if ((fd = tun_open(cfg.tun)) < 0 || flow_start(fd) < 0) {
        perror("interface");
        goto out;
    }
    if (bus_start() < 0)
        goto out;
    if (!cfg.unix_path && hci_start() < 0)
        perror("bluetooth management");
    flow_update();
    link_start();
    sig = (struct ev){ .fd = signalfd(-1, &set, SFD_CLOEXEC | SFD_NONBLOCK), .cb = on_signal };
    ev_set(&sig, EPOLLIN);
    sd_notify(0, "READY=1");

    while (!stop) {
        int64_t ms = timers_run();

        link_flush();
        if (!busy.at && (flow_busy() || fast_busy())) {
            wake_touch();
            hci_hurry();
            timer_set(&busy, BUSY_MS);
            state_changed();
        }
        if (dirty) {
            dirty = false;
            flow_update();
            bus_changed();
        }
        bus_process();
        /* what the steps above have set */
        ms = timers_run();
        link_flush();
        if (dirty)
            ms = 0;
        if (ev_wait(ms) < 0)
            goto out;
    }
    r = 0;
out:
    mode = MODE_OFF;
    link_drop();
    link_stop();
    tun_close();
    return r;
}
