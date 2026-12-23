/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Keeps vivo's fingerprint library open and takes one-letter commands on standard input:
 *   e enrol   a authenticate   c cancel   d finger down   u finger up   1/0 screen on/off
 *   r<hex id>\n remove a finger   l list fingers
 * Answers on standard output: "ready", "result <cmd> <code>", "event <type> <a> <b> <c>".
 * The library's own log goes to standard error. */
#include "teeauth.h"
struct hw_module; struct hw_methods { int (*open)(const struct hw_module *, const char *, void **); };
struct hw_module { uint32_t tag; uint16_t mod_api, hal_api; const char *id, *name, *author; struct hw_methods *methods; void *dso; };
enum { SET_NOTIFY = 16, CHALLENGE, ENROLL = 19, CANCEL = 22, ENUMERATE, REMOVE, SET_GROUP, AUTHENTICATE, STATE = 30 };
#define FINGER 0x7f16
static volatile uint64_t challenge; static volatile int have_challenge;
static void **D;
#define CALL(slot, ...) ((long (*)())D[slot])(D, ##__VA_ARGS__)

static void notify(const uint32_t *m)
{
	if (m[0] == 7) { memcpy((void *)&challenge, m + 2, 8); have_challenge = 1; return; }
	dprintf(1, "event %d %x %x %x\n", (int)m[0], m[1] ? m[1] : m[2], m[3], m[4]);
}

/* The secure app wants a token signed by Gatekeeper before it adds a finger. The
 * password behind it is random and forgotten: who may enrol is decided by the service. */
static long enroll(void)
{
	static uint8_t h[80], t[80], pw[32]; int fd = open("/dev/urandom", 0); long r = -1;
	if (fd < 0 || read(fd, pw, sizeof(pw)) != sizeof(pw)) return -1;
	close(fd); have_challenge = 0;
	if ((r = CALL(CHALLENGE))) return r;
	for (int i = 0; i < 60 && !have_challenge; i++) usleep(50000);
	if (!have_challenge || gk_enroll(pw, sizeof(pw), h) || gk_verify(challenge, h, pw, sizeof(pw), t)) r = -1;
	else r = CALL(ENROLL, t, 0, 600);
	memset(pw, 0, sizeof(pw)); memset(t, 0, sizeof(t));
	return r;
}

int main(void)
{
	void *lib, *l2, ***pc; struct hw_module *m; int (*screen)(void *, unsigned); char ch;
	if (shared_key() || gk_open()) { dprintf(1, "failed keys\n"); return 1; }
	lib = dlopen("/vendor/lib64/hw/udfp_ultrasonic_goodix_gum5328.default.so", 2);
	m = lib ? dlsym(lib, "HMI") : 0;
	if (!m || m->methods->open(m, "fingerprint", (void **)&D) || !D) { dprintf(1, "failed sensor\n"); return 1; }
	l2 = dlopen("/vendor/lib64/libgum5328_hal.so", 2); pc = dlsym(0, "gf_ctx");
	screen = l2 ? dlsym(l2, "_ZN6goodix17UsFingerprintCore11screenStateEj") : 0;
	if (CALL(SET_NOTIFY, notify) || CALL(SET_GROUP, 0, "/data/vendor_de/0/fpdata")) { dprintf(1, "failed group\n"); return 1; }
	usleep(300000);
	if (screen && pc && *pc) screen((*pc)[1], 1);
	dprintf(1, "ready\n");
	while (read(0, &ch, 1) == 1) {
		long r = 0;
		switch (ch) {
		case 'e': r = enroll(); break;
		case 'a': r = CALL(AUTHENTICATE, (uint64_t)0, 0); break;
		case 'c': r = CALL(CANCEL); break;
		case 'd': case 'u': r = CALL(STATE, FINGER, ch == 'u', 0, 0); break;
		case '0': case '1': if (screen && pc && *pc) r = screen((*pc)[1], ch == '1'); break;
		case 'l': r = CALL(ENUMERATE); break;
		case 'r': {
			uint32_t id = 0; char x;
			while (read(0, &x, 1) == 1 && x != '\n') id = id << 4 | (x <= '9' ? x - '0' : (x | 32) - 'a' + 10);
			r = id ? CALL(REMOVE, 0, id) : -1;	/* 0 would mean every finger */
			break; }
		default: continue;
		}
		if (ch != 'd' && ch != 'u') dprintf(1, "result %c %ld\n", ch, r);
	}
	CALL(CANCEL); usleep(200000);
	return 0;
}
#include "crt.h"
