// SPDX-License-Identifier: GPL-2.0
/* The GPS firmware's log and memory dumps are not collected. */
#include <linux/module.h>
#include "plat_def.h"
#include "conninfra.h"
#include "connsys_debug_utility.h"

int connsys_log_init(int t) { return 0; }
EXPORT_SYMBOL(connsys_log_init);
int connsys_log_deinit(int t) { return 0; }
EXPORT_SYMBOL(connsys_log_deinit);
unsigned int connsys_log_get_buf_size(int t) { return 0; }
EXPORT_SYMBOL(connsys_log_get_buf_size);
int connsys_log_register_event_cb(int t, CONNLOG_EVENT_CB f) { return 0; }
EXPORT_SYMBOL(connsys_log_register_event_cb);
ssize_t connsys_log_read_to_user(int t, char __user *b, size_t n) { return 0; }
EXPORT_SYMBOL(connsys_log_read_to_user);
ssize_t connsys_log_read(int t, char *b, size_t n) { return 0; }
EXPORT_SYMBOL(connsys_log_read);
int connsys_log_irq_handler(int t) { return 0; }
EXPORT_SYMBOL(connsys_log_irq_handler);

void *connsys_coredump_init(int t, struct coredump_event_cb *cb) { return cb; }
EXPORT_SYMBOL(connsys_coredump_init);
void connsys_coredump_deinit(void *h) { }
EXPORT_SYMBOL(connsys_coredump_deinit);
int connsys_coredump_start(void *h, unsigned int prop, int drv, char *reason)
{
	pr_err("conninfra: GPS firmware stopped: %s\n", reason);
	return 0;
}
EXPORT_SYMBOL(connsys_coredump_start);
void connsys_coredump_clean(void *h) { }
EXPORT_SYMBOL(connsys_coredump_clean);

struct conn_metlog_info;
int conn_metlog_start(struct conn_metlog_info *info) { return -EOPNOTSUPP; }
EXPORT_SYMBOL(conn_metlog_start);
int conn_metlog_stop(int type) { return 0; }
EXPORT_SYMBOL(conn_metlog_stop);
