/* SPDX-License-Identifier: GPL-3.0-or-later */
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
/* A short interval for a transfer. The phone ends it. */
void hci_hurry(void);
/* Asks for the signal strength; hci_describe() has it a moment later */
void hci_measure(const uint8_t peer[6]);
/* Whether the phone has granted what a transfer wants: 15 ms at most, no latency */
bool hci_hurried(void);
/* There is a connection whose parameters are known */
bool hci_followed(void);

/* The classic connection of the fast path, -1 for none: stays in active mode */
void hci_classic(int handle);
/* Ends it with everything that the controller still has for it */
void hci_classic_end(void);
/* Its mode, if there is anything to say */
void hci_classic_describe(char *out, size_t len);

/* Counts the packets that the controller has sent, for the speed test */
void hci_count(bool on);
void hci_counted(unsigned *le, unsigned *classic);

/* Wants PATH of the bluetooth daemon's storage; the phone has a classic key that was authenticated */
#define CLASSIC_KEY 33
bool hci_classic_key(const uint8_t local[6], const uint8_t peer[6], char key[CLASSIC_KEY]);
/* No scanning for pages of the phone: this side calls. NULL: no longer */
void hci_no_page_scan(const uint8_t peer[6]);
/* As it was before, for the phone of the session */
void hci_page_scan(const uint8_t peer[6]);
#endif
