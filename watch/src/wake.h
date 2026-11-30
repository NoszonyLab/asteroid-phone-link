/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef WAKE_H
#define WAKE_H
/* Keeps the watch awake for a short while; a timed lock cannot stay behind. */
void wake_init(const char *path);
void wake_touch(void);
#endif
