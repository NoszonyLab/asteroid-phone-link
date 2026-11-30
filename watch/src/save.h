/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Settings that are kept over a restart: one word in a file each */
#ifndef SAVE_H
#define SAVE_H

/* The index in names of what was saved, or -1 */
int save_load(const char *dir, const char *file, const char *const *names, int count);
/* All of it or nothing; what was saved before stays if that fails (-1, errno) */
int save_store(const char *dir, const char *file, const char *word);
#endif
