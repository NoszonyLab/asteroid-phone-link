/* SPDX-License-Identifier: GPL-2.0-or-later */
/* When the faster path is worth its radio, and how it is opened */
#ifndef FAST_H
#define FAST_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "session.h"

enum fast_mode { FM_OFF, FM_AUTO };

/* Why not, in fast_reason() */
typedef void fast_done(void *arg, bool ok);

void fast_start(void);
/* The session with the phone has begun or is over (NULL). May classic be used for it? */
void fast_session(struct session *s, const uint8_t local[6], const uint8_t peer[6], bool classic);
void fast_control(enum control type, const uint8_t *p, size_t len);
/* Bytes moved */
void fast_traffic(size_t n);
void fast_flush(void);
bool fast_busy(void);
/* A classic connection to this address is being made; the phone turned out to have no key for it */
bool fast_connecting(const uint8_t peer[6]);
void fast_no_key(void);
/* For the tests: hold it up, or down, until released */
void fast_hold(bool up, fast_done *done, void *arg);
void fast_release(void);

const char *fast_state(void);
const char *fast_reason(void);
const char *fast_mode_name(enum fast_mode m);
void fast_set_mode(enum fast_mode m);
extern enum fast_mode fast_mode;
#endif
