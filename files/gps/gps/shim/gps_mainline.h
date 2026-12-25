/* SPDX-License-Identifier: GPL-2.0 */
/* Force-included: what MediaTek's kernel has and mainline does not. */
#ifndef GPS_MAINLINE_H
#define GPS_MAINLINE_H
#include <linux/string.h>
#include <linux/timer.h>
#define MTK_SIP_KERNEL_GPS_CONTROL	0xC2000537
struct conninfra_plat_data;
struct connlog_emi_config;
#define strncpy(d, s, n)	(strscpy_pad(d, s, n), (d))
#define del_timer		timer_delete
#define del_timer_sync		timer_delete_sync
#endif
