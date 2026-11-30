/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "wake.h"

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "ev.h"

#define WAKE_MS 2000
#define RENEW_MS 1000

static int fd = -1;
static int64_t last;

void wake_init(const char *path)
{
    fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        fprintf(stderr, "no wake locks: %s: %m\n", path);
}

void wake_touch(void)
{
    static const char req[] = "phone-link 2000000000\n";
    int64_t now;

    if (fd < 0)
        return;
    now = now_ms();
    if (last && now - last < RENEW_MS)
        return;
    last = now;
    _Static_assert(WAKE_MS == 2000 && RENEW_MS < WAKE_MS, "the request above");
    if (write(fd, req, sizeof(req) - 1) < 0) {
        fprintf(stderr, "wake lock: %m\n");
        close(fd);
        fd = -1;
    }
}
