/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "save.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int save_load(const char *dir, const char *file, const char *const *names, int count)
{
    char path[256], s[17] = "";
    int r = -1;
    FILE *f;

    if (snprintf(path, sizeof(path), "%s/%s", dir, file) >= (int)sizeof(path) || !(f = fopen(path, "re")))
        return -1;
    if (fscanf(f, "%16s", s) == 1)
        for (int i = 0; i < count; i++)
            if (!strcmp(s, names[i]))
                r = i;
    fclose(f);
    return r;
}

int save_store(const char *dir, const char *file, const char *word)
{
    char path[256], new[256], s[32];
    int n = snprintf(s, sizeof(s), "%s\n", word), fd, err = 0;
    ssize_t w;

    if (n >= (int)sizeof(s) || snprintf(path, sizeof(path), "%s/%s", dir, file) >= (int)sizeof(path) ||
        snprintf(new, sizeof(new), "%s/%s.new", dir, file) >= (int)sizeof(new)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    if ((fd = open(new, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600)) < 0)
        return -1;
    w = write(fd, s, n);
    if (w != n)
        err = w < 0 ? errno : ENOSPC;
    else if (fsync(fd) < 0)
        err = errno;
    if (close(fd) < 0 && !err)
        err = errno;
    if (!err && rename(new, path) < 0)
        err = errno;
    if (!err) {
        /* the new name as well */
        if ((fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC)) >= 0) {
            fsync(fd);
            close(fd);
        }
        return 0;
    }
    unlink(new);
    errno = err;
    return -1;
}
