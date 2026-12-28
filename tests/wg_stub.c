/* A WireGuard without the kernel, for the tests: the peers are kept here. In the folder $WG_STUB: "peers", the public keys that
 * may connect; "calls", what was asked; "traffic", written by the test: lines of "key bytes seconds-since-the-handshake". */
#include "../src/wireguard.h"
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static wg_key key[64];
static int n, up;

static FILE *in(const char *name, const char *mode)
{
	char p[300];
	snprintf(p, sizeof p, "%s/%s", getenv("WG_STUB"), name);
	return fopen(p, mode);
}

int __wrap_wg_add_device(const char *name) { (void)name; if (up) return -EEXIST; up = 1; return 0; }
int __wrap_wg_del_device(const char *name) { (void)name; up = n = 0; return 0; }

int __wrap_wg_set_device(wg_device *d)
{
	wg_peer *p;
	if (!up) return -ENODEV;
	if (d->flags & WGDEVICE_REPLACE_PEERS) n = 0;
	wg_for_each_peer(d, p) {
		int k = 0;
		while (k < n && memcmp(key[k], p->public_key, 32)) k++;
		if (p->flags & WGPEER_REMOVE_ME) { if (k < n) memmove(key[k], key[k + 1], (size_t)(--n - k) * 32); }
		else if (k == n) memcpy(key[n++], p->public_key, 32);
	}
	FILE *f = in("calls", "a");
	fprintf(f, "%s\n", d->flags & WGDEVICE_REPLACE_PEERS ? "all" : d->first_peer->flags & WGPEER_REMOVE_ME ? "remove" : "add");
	fclose(f);
	f = in("peers", "w");
	for (int k = 0; k < n; k++) { wg_key_b64_string s; wg_key_to_base64(s, key[k]); fprintf(f, "%s\n", s); }
	fclose(f);
	return 0;
}

int __wrap_wg_get_device(wg_device **out, const char *name)
{
	(void)name;
	if (!up) return -ENODEV;
	wg_device *d = calloc(1, sizeof *d);
	for (int k = 0; k < n; k++) {
		wg_peer *p = calloc(1, sizeof *p);
		wg_key_b64_string s;
		char line[200], who[60];
		unsigned long long rx;
		long ago;
		memcpy(p->public_key, key[k], 32);
		wg_key_to_base64(s, key[k]);
		FILE *f = in("traffic", "r");
		while (f && fgets(line, sizeof line, f))
			if (sscanf(line, "%59s %llu %ld", who, &rx, &ago) == 3 && !strcmp(who, s)) { p->rx_bytes = rx; p->last_handshake_time.tv_sec = time(NULL) - ago; }
		if (f) fclose(f);
		p->next_peer = d->first_peer;
		d->first_peer = p;
	}
	*out = d;
	return 0;
}

int __wrap_ioctl(int fd, unsigned long what, ...) { (void)fd; (void)what; return 0; }
long __wrap_syscall(long what, ...) { (void)what; return 0; }     /* finit_module */
