/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PHY_H
#define PHY_H
/* Lets the controller agree to the 2M PHY; the kernel's default is 1M only. */
int phy_start(void);
#endif
