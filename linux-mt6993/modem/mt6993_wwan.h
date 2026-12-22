/* SPDX-License-Identifier: GPL-2.0 */
/* Hooks between the CCIF transport (md1_ccif_hs2) and the WWAN device. */
#ifndef MT6993_WWAN_H
#define MT6993_WWAN_H

#include <linux/types.h>

typedef int (*mt6993_at_tx_t)(const void *buf, size_t len, void *ctx);

int mt6993_wwan_at_attach(mt6993_at_tx_t tx, void *ctx);
void mt6993_wwan_at_detach(void);
void mt6993_wwan_at_rx(const void *buf, size_t len);

#endif
