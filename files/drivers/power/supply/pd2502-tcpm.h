/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PD2502_TCPM_H
#define PD2502_TCPM_H
struct power_supply;
int pd2502_tcpm_claim(struct power_supply *usb);
int pd2502_tcpm_limit(struct power_supply *usb, int ua);
void pd2502_tcpm_release(struct power_supply *usb);
#endif
