/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Preloaded into vivo's GPS program: logs to stderr, the few
 * properties it needs, and binder service registration that does nothing. */
#include "bionic.h"
static void out(int prio, const char *tag, const char *msg)
{
	char b[1400]; int n = snprintf(b, sizeof(b), "%c/%s: %s\n", "??VDIWEFS"[prio & 7], tag ? tag : "", msg);
	if (n > (int)sizeof(b)) n = sizeof(b);
	write(2, b, n);
}
int __android_log_write(int p, const char *t, const char *m) { out(p, t, m); return 1; }
int __android_log_buf_write(int b, int p, const char *t, const char *m) { out(p, t, m); return 1; }
int __android_log_vprint(int p, const char *t, const char *f, va_list ap) { char m[1200]; vsnprintf(m, sizeof(m), f, ap); out(p, t, m); return 1; }
int __android_log_print(int p, const char *t, const char *f, ...) { va_list a; va_start(a, f); int r = __android_log_vprint(p, t, f, a); va_end(a); return r; }
int __android_log_buf_print(int b, int p, const char *t, const char *f, ...) { va_list a; va_start(a, f); int r = __android_log_vprint(p, t, f, a); va_end(a); return r; }
int __android_log_is_loggable(int p, const char *t, int d) { return 1; }
static const char *prop(const char *k)
{
	static const char *const list[][2] = {
		{ "ro.board.platform", "mt6993" }, { "ro.vendor.mediatek.platform", "MT6993" },
		{ "persist.vendor.connsys.chipid", "0x6993" }, { "ro.build.type", "user" },
		{ "vendor.connsys.driver.ready", "yes" }, { "vendor.connsys.gps.adie.chipid", "0x6686" },
	};
	for (unsigned i = 0; i < sizeof(list) / sizeof(list[0]); i++)
		if (!strcmp(k, list[i][0])) return list[i][1];
	return NULL;
}
int property_get(const char *k, char *v, const char *d)
{
	const char *p = prop(k);
	if (getenv("SHIM_PROPS")) dprintf(2, "property_get %s -> %s\n", k, p ? p : d ? d : "(none)");
	if (!p) p = d;
	if (!p) p = "";
	strcpy(v, p); return strlen(v);
}
int property_set(const char *k, const char *v) { dprintf(2, "property_set %s=%s\n", k, v); return 0; }
int __system_property_get(const char *k, char *v) { return property_get(k, v, NULL); }
int __system_property_set(const char *k, const char *v) { return property_set(k, v); }
int AServiceManager_addService(void *b, const char *n) { dprintf(2, "shim: service %s not published\n", n); return 0; }
int AServiceManager_registerLazyService(void *b, const char *n) { return 0; }
void *AServiceManager_getService(const char *n) { return NULL; }
void *AServiceManager_checkService(const char *n) { return NULL; }
void *AServiceManager_waitForService(const char *n) { return NULL; }
bool AServiceManager_isDeclared(const char *n) { return false; }
bool ABinderProcess_setThreadPoolMaxThreadCount(uint32_t n) { return true; }
void ABinderProcess_startThreadPool(void) {}
void ABinderProcess_joinThreadPool(void) {}

