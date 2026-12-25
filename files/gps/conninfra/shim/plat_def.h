/* SPDX-License-Identifier: GPL-2.0 */
/* What MediaTek's MT6993 files need from their driver framework, on mainline. */
#ifndef PLAT_DEF_H
#define PLAT_DEF_H
#include <linux/arm-smccc.h>
#include <linux/atomic.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/types.h>

#define MTK_SIP_KERNEL_CONNSYS_CONTROL	0xC2000534
#define mapped_addr void __iomem *
#define strnlcat(des, src, length, size) strncat(des, src, length)
struct conninfra_plat_data;
struct connlog_emi_config;
#define CONN_SEMA_GET_SUCCESS	0
#define CONN_SEMA_GET_FAIL	1
#define CONN_SEMA_TIMEOUT	1000
#define osal_malloc(n)	kzalloc(n, GFP_KERNEL)
#define osal_free(p)	kfree(p)
#endif
