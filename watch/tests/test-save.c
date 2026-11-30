/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "save.h"

#include <errno.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "test.h"

static const char *const names[] = { "off", "request", "auto" };
static char dir[] = "/tmp/test-save-XXXXXX";

static int load(void)
{
    return save_load(dir, "mode", names, 3);
}

static void put(const char *file, const char *text)
{
    char path[100];
    FILE *f;

    snprintf(path, sizeof(path), "%s/%s", dir, file);
    CHECK((f = fopen(path, "w")));
    fputs(text, f);
    fclose(f);
}

static int status(pid_t pid)
{
    int s;

    CHECK(waitpid(pid, &s, 0) == pid);
    return s;
}

int main(void)
{
    char path[100], new[100];
    struct stat st;
    pid_t pid;

    CHECK(mkdtemp(dir));
    snprintf(path, sizeof(path), "%s/mode", dir);
    snprintf(new, sizeof(new), "%s/mode.new", dir);
    CHECK(load() == -1);
    for (int i = 0; i < 3; i++)
        CHECK(!save_store(dir, "mode", names[i]) && load() == i);
    CHECK(!stat(path, &st) && (st.st_mode & 0777) == 0600);
    CHECK(stat(new, &st) < 0);

    /* not ours, or cut */
    static const char *const bad[] = { "", "\n", "of", "offf", "auto-and-much-more-than-fits", "Off" };
    for (unsigned i = 0; i < sizeof(bad) / sizeof(*bad); i++) {
        put("mode", bad[i]);
        CHECK(load() == -1);
    }
    put("mode", "off");
    CHECK(load() == 0);

    /* interrupted: what it left is not read, and is no obstacle */
    put("mode.new", "au");
    CHECK(load() == 0);
    CHECK(!save_store(dir, "mode", "request") && load() == 1);
    CHECK(stat(new, &st) < 0);

    /* a file that cannot be written, wholly or in part */
    for (int room = 0; room < 4; room += 3) {
        CHECK((pid = fork()) >= 0);
        if (!pid) {
            struct rlimit l = { room, room };

            signal(SIGXFSZ, SIG_IGN);
            setrlimit(RLIMIT_FSIZE, &l);
            _exit(save_store(dir, "mode", "auto") == -1 && errno ? 7 : 1);
        }
        CHECK(status(pid) == 7 << 8);
        CHECK(load() == 1 && stat(new, &st) < 0);
    }
    CHECK(save_store("/nowhere", "mode", "auto") == -1 && errno == ENOENT);
    CHECK(save_store(dir, "mode", "a word that is longer than any of them") == -1 && load() == 1);

    /* killed at any moment, and read at any moment */
    for (int i = 0; i < 100; i++) {
        CHECK((pid = fork()) >= 0);
        if (!pid)
            for (int j = 0;; j++)
                save_store(dir, "mode", names[j % 3]);
        for (int j = 0; j < 20; j++)
            CHECK(load() >= 0);
        usleep(i * 37 % 1500);
        kill(pid, SIGKILL);
        status(pid);
        CHECK(load() >= 0);
    }
    unlink(path);
    unlink(new);
    CHECK(!rmdir(dir));
    puts("save: ok");
}
