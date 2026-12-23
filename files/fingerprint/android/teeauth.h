/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Enrolment tokens the way Android gets them: KeyMint's secure app agrees the
 * boot-time shared key, Gatekeeper's signs a token for our challenge. */
#pragma once
#include "bionic.h"
typedef struct { uint32_t a; uint8_t b[4]; uint64_t c[8]; } ctx_t;
typedef struct { uint64_t c[16]; } sess_t;
typedef struct { uint32_t l; uint16_t m, h; uint8_t n[8]; } teec_uuid;
typedef struct { uint32_t started, types; union { struct { void *p; size_t n; } tmp; struct { uint32_t a, b; } val; uint64_t raw[3]; } prm[4]; uint64_t imp[4]; } teec_op;
uint32_t TEEC_InitializeContext(const char *, ctx_t *); void TEEC_FinalizeContext(ctx_t *);
uint32_t TEEC_OpenSession(ctx_t *, sess_t *, const teec_uuid *, uint32_t, const void *, teec_op *, uint32_t *); void TEEC_CloseSession(sess_t *);
uint32_t TEEC_InvokeCommand(sess_t *, uint32_t, teec_op *, uint32_t *);

static void hex(const char *n, const void *p, int len) { const uint8_t *b = p; dprintf(2, "%s (%d):", n, len); for (int i = 0; i < len; i++) dprintf(2, " %02x", b[i]); dprintf(2, "\n"); }

static int km_call(sess_t *s, void *in, int n, uint8_t *out, size_t *on)
{
	teec_op op; memset(&op, 0, sizeof(op)); uint32_t org = 0;
	op.types = 0x65; op.prm[0].tmp.p = in; op.prm[0].tmp.n = n; op.prm[1].tmp.p = out; op.prm[1].tmp.n = *on;
	uint32_t r = TEEC_InvokeCommand(s, 0, &op, &org); *on = op.prm[1].tmp.n;
	if (r) dprintf(2, "keymint: invoke %x origin %u\n", r, org);
	return r;
}

/* Only the two shared-secret operations (0x51, 0x52); neither stores anything */
static int shared_key(void)
{
	static const teec_uuid km = { 0x07060000, 0, 0, { 0, 0, 0, 0, 0, 0, 0, 0x4d } };
	static ctx_t c; static sess_t s; static uint8_t out[8448]; size_t on = sizeof(out); uint32_t org = 0, r;
	uint8_t get[] = { 0x82, 0x18, 0x51, 0x80 }, cmp[80] = { 0x82, 0x18, 0x52, 0x81, 0x81 };
	if ((r = TEEC_InitializeContext(0, &c)) || (r = TEEC_OpenSession(&c, &s, &km, 0, 0, 0, &org))) { dprintf(2, "keymint: open %x origin %u\n", r, org); return -1; }
	if (km_call(&s, get, sizeof(get), out, &on)) return -1;
	hex("shared parameters", out, on > 60 ? 60 : on);
	int i, n; for (i = 0; i + 36 < (int)on && !(out[i] == 0x82 && (out[i + 1] & 0xe0) == 0x40 && i > 4); i++) ;
	n = on - i; if (n < 36 || n > 70) { dprintf(2, "keymint: unexpected answer\n"); return -1; }
	memcpy(cmp + 5, out + i, n); on = sizeof(out);
	if (km_call(&s, cmp, 5 + n, out, &on)) return -1;
	dprintf(2, "shared key answer %zu bytes, status %02x %02x\n", on, out[0], out[1]);
	TEEC_CloseSession(&s); TEEC_FinalizeContext(&c);
	return out[1] ? -1 : 0;
}

/* Gatekeeper: vivo's TeeSession code, called inside its service binary */
static uint8_t *gk_base, gk_obj[1024] __attribute__((aligned(16)));
#define GK_UID 1000u
static int gk_open(void)
{
	void *h = dlopen("/vendor/bin/hw/android.hardware.gatekeeper-service.trustonic", 2);
	if (!h) { dprintf(2, "gatekeeper: %s\n", dlerror()); return -1; }
	struct { const char *f; void *base; const char *s; void *a; } di; int dladdr(const void *, void *);
	void *sym = dlsym(h, "__progname");
	/* base from the memory map: the binary exports no functions */
	int fd = open("/proc/self/maps", 0); static char m[200000]; int n = 0, k; while ((k = read(fd, m + n, sizeof(m) - 1 - n)) > 0) n += k; close(fd); m[n] = 0;
	for (char *l = m; *l;) { char *e = l; while (*e && *e != '\n') e++; char *q = e; while (q > l && q[-1] != '/') q--; if (!strncmp(q, "android.hardware.gatekeeper-service", 35)) { gk_base = (void *)strtoul(l, 0, 16); break; } l = *e ? e + 1 : e; }
	if (!gk_base) return -1;
	int r = ((int (*)(void *))(gk_base + 0x4dc0))(gk_obj);
	dprintf(2, "gatekeeper: base %p open %d\n", gk_base, r);
	return r;
}
static int gk_enroll(const uint8_t *pw, uint32_t n, uint8_t *handle)
{
	uint32_t retry = 0; memset(handle, 0, 80);
	int r = ((int (*)(void *, uint32_t, const void *, uint32_t, const void *, uint32_t, const void *, uint32_t, void *, uint32_t *))(gk_base + 0x5430))(gk_obj, GK_UID, 0, 0, 0, 0, pw, n, handle, &retry);
	dprintf(2, "gatekeeper: enroll %d retry %u\n", r, retry); return r;
}
static int gk_verify(uint64_t challenge, const uint8_t *handle, const uint8_t *pw, uint32_t n, uint8_t *token)
{
	uint32_t retry = 0; uint8_t re = 0;
	int r = ((int (*)(void *, uint32_t, uint64_t, const void *, uint32_t, const void *, uint32_t, void *, uint8_t *, uint32_t *))(gk_base + 0x5960))(gk_obj, GK_UID, challenge, handle, 58, pw, n, token, &re, &retry);
	dprintf(2, "gatekeeper: verify %d retry %u re-enroll %u\n", r, retry, re); return r;
}
