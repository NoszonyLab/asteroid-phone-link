/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The interface and the policy routing around it */
#ifndef TUN_H
#define TUN_H
#include <stdbool.h>
#include <stdint.h>

#define TUN_ADDR 0xc6123701u /* 198.18.55.1 */
#define TUN_GW 0xc6123702u   /* 198.18.55.2: name server */
#define TUN_NET 0xc6123700u
#define TUN_NET_BITS 30
#define TUN_MTU 1500

/* Descriptor, or -1 */
int tun_open(const char *name);
/* Sends what has no route of its own from these users here */
int tun_route(bool on, uint32_t uid_first, uint32_t uid_last);
void tun_close(void);
#endif
