/* SPDX-License-Identifier: GPL-2.0-or-later */
/* What the radio link to the phone looks like, and what can be asked of it */
#ifndef HCI_H
#define HCI_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

int hci_start(void);
/* The LE connection that the channel of this socket is on, and the address of
 * this side; -1 for none */
void hci_follow(int l2cap_fd, const uint8_t local[6]);
/* For the phone: text of the connection as far as it is known */
void hci_describe(char *out, size_t len);
/* A short interval and the 2M PHY for a transfer. The phone ends it. */
void hci_hurry(void);

/* Wants PATH of the bluetooth daemon's storage; the phone has a classic key that was authenticated */
bool hci_classic_key(const uint8_t local[6], const uint8_t peer[6]);
/* No scanning for pages of the phone: this side calls */
void hci_no_page_scan(const uint8_t peer[6]);
#endif
