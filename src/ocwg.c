/*
 * oc-wireguard - native WireGuard manager for the Creator 5 (OpenCreator plugin)
 *
 * Phase 1: loads the kernel modules, creates wg0, manages users (peers)
 * with QR codes and .conf files, admin login. Web page + JSON API.
 *
 * Build: make CROSS_COMPILE=/path/to/mips-xburst2-linux-gnu-
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <poll.h>
#include <pthread.h>
#include <netdb.h>
#include <time.h>
#include <unistd.h>

#include "wireguard.h"
#include "qrcodegen.h"
#include "sha256.h"
#include "screen.h"
#include "oc_peer.h"

#define VERSION   "0.7.0"
#define SCREEN_PORT 8085  /* touchscreen-server */
#define IFACE     "wg0"
#define NET_PFX   "10.87.92."   /* fixed /24; 10.8.0. up to 0.6.5, the one of OpenVPN */
#define MAX_PEERS 64
#define MAX_REQ   16384
#define SESS_MAX  8
#define SESS_TTL  (24 * 3600)

/* ------------------------------------------------------------------ state */

typedef struct {
	int  id;            /* last octet of the VPN address */
	char name[33];
	char pub[45];
	char priv[45];      /* client key, kept so the QR can be shown again */
	long created;
	int  role;          /* ROLE_VIEWER .. ROLE_ADMIN */
	int  off;           /* switched off: kept, but WireGuard does not know him */
	/* not saved, from watch_peers() */
	int  seen, first, live;
	unsigned long long rx;
	long hs, rx_at;
} peer_t;

/* viewer: live page; operator: + pause/resume/cancel and reprint from history;
 * full: + Mainsail/Moonraker; admin: + management page (users, QR, settings) */
enum { ROLE_VIEWER = 0, ROLE_OPERATOR = 1, ROLE_FULL = 2, ROLE_ADMIN = 3, ROLE_N = 4 };
static const char *role_name[] = { "viewer", "operator", "full", "admin" };

static int role_from(const char *s)
{
	for (int i = 0; i < ROLE_N; i++) if (!strcmp(s, role_name[i])) return i;
	return -1;
}

static struct {
	int  port;          /* UDP listen port */
	int  enabled;
	char endpoint[128]; /* public host[:port] written in client configs */
	char dns[64];
	char sbc_host[64];  /* external Klipper host, resolved with mDNS */
	char soc_ip[48];    /* Creator LAN address for QR codes; empty = detected */
	char srv_priv[45];
	char admin_user[33];
	char admin_salt[33];
	char admin_hash[65];
} cfg = { 51820, 1, "", "", "", "", "", "", "", "" };

static peer_t peers[MAX_PEERS];
static int    npeers;

static struct { char tok[33]; time_t exp; } sess[SESS_MAX];

static char data_dir[256] = "/usr/data/opencreator/oc_wireguard_data";
static char web_dir[256]  = "web";
static char mod_dir[256]  = "modules";
static int  http_port     = 8792;
static char last_error[256];

static volatile sig_atomic_t quit;

/* The daemon works in one thread; the one of the touchscreen comes in through the app_* functions. Recursive: what
 * happypage.c asks for while a request of the web page is handled comes from the same thread. */
static pthread_mutex_t big;
static void lock(void) { pthread_mutex_lock(&big); }
static void unlock(void) { pthread_mutex_unlock(&big); }

static void ip_forward_on(void);

/* ------------------------------------------------------------------ utils */

static void logm(const char *fmt, ...)
{
	va_list ap;
	time_t t = time(NULL);
	char ts[32];
	struct tm tm;
	strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", localtime_r(&t, &tm));
	flockfile(stderr);
	fprintf(stderr, "[oc-wireguard %s] ", ts);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	funlockfile(stderr);
}

static void seterr(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(last_error, sizeof last_error, fmt, ap);
	va_end(ap);
	logm("%s", last_error);
}

static void rand_bytes(void *buf, size_t n)
{
	int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
	size_t got = 0;
	if (fd >= 0) {
		while (got < n) {
			ssize_t r = read(fd, (char *)buf + got, n - got);
			if (r <= 0) break;
			got += r;
		}
		close(fd);
	}
	if (got < n) { /* should never happen */
		for (size_t i = got; i < n; i++) ((unsigned char *)buf)[i] = rand();
	}
}

static void rand_hex(char *out, size_t nbytes)
{
	unsigned char b[64];
	if (nbytes > sizeof b) nbytes = sizeof b;
	rand_bytes(b, nbytes);
	for (size_t i = 0; i < nbytes; i++) sprintf(out + i * 2, "%02x", b[i]);
}

static void hash_pw(const char *salt, const char *pw, char out[65])
{
	unsigned char d[32];
	sha256_ctx c;
	/* a few thousand rounds: cheap on the printer, slow for brute force */
	sha256_init(&c);
	sha256_update(&c, salt, strlen(salt));
	sha256_update(&c, pw, strlen(pw));
	sha256_final(&c, d);
	for (int i = 0; i < 4999; i++) {
		sha256_init(&c);
		sha256_update(&c, d, 32);
		sha256_update(&c, salt, strlen(salt));
		sha256_final(&c, d);
	}
	for (int i = 0; i < 32; i++) sprintf(out + i * 2, "%02x", d[i]);
}

static int ct_equal(const char *a, const char *b)
{
	size_t la = strlen(a), lb = strlen(b);
	unsigned char r = la != lb;
	for (size_t i = 0; i < la && i < lb; i++) r |= a[i] ^ b[i];
	return r == 0;
}

static int valid_chars(const char *s, const char *extra, size_t maxlen)
{
	size_t n = strlen(s);
	if (n > maxlen) return 0;
	for (; *s; s++)
		if (!isalnum((unsigned char)*s) && !strchr(extra, *s)) return 0;
	return 1;
}

/* growable string buffer */
typedef struct { char *p; size_t len, cap; } sb_t;

static void sb_add(sb_t *b, const char *s, size_t n)
{
	if (b->len + n + 1 > b->cap) {
		size_t nc = b->cap ? b->cap : 1024;
		while (nc < b->len + n + 1) nc *= 2;
		char *np = realloc(b->p, nc);
		if (!np) return;
		b->p = np; b->cap = nc;
	}
	memcpy(b->p + b->len, s, n);
	b->len += n;
	b->p[b->len] = 0;
}

static void sb_printf(sb_t *b, const char *fmt, ...)
{
	char tmp[1024];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
	va_end(ap);
	if (n < 0) return;
	if ((size_t)n >= sizeof tmp) n = sizeof tmp - 1;
	sb_add(b, tmp, n);
}

static void sb_json_str(sb_t *b, const char *s)
{
	sb_add(b, "\"", 1);
	for (; *s; s++) {
		unsigned char c = *s;
		if (c == '"' || c == '\\') { char e[2] = { '\\', c }; sb_add(b, e, 2); }
		else if (c < 0x20) sb_printf(b, "\\u%04x", c);
		else sb_add(b, (char *)&c, 1);
	}
	sb_add(b, "\"", 1);
}

/* ----------------------------------------------------------- persistence */

static void path_of(char *out, size_t n, const char *file)
{
	snprintf(out, n, "%s/%s", data_dir, file);
}

static int write_file_atomic(const char *file, const char *content)
{
	char p[300], tmp[310];
	path_of(p, sizeof p, file);
	snprintf(tmp, sizeof tmp, "%s.tmp", p);
	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0) return -1;
	size_t len = strlen(content), off = 0;
	while (off < len) {
		ssize_t w = write(fd, content + off, len - off);
		if (w <= 0) { close(fd); unlink(tmp); return -1; }
		off += w;
	}
	fsync(fd);
	close(fd);
	return rename(tmp, p);
}

static void save_config(void)
{
	sb_t b = { 0 };
	sb_printf(&b, "port=%d\nenabled=%d\nendpoint=%s\ndns=%s\nsbc_host=%s\nsoc_ip=%s\nsrv_priv=%s\n"
		      "admin_user=%s\nadmin_salt=%s\nadmin_hash=%s\n",
		  cfg.port, cfg.enabled, cfg.endpoint, cfg.dns, cfg.sbc_host, cfg.soc_ip, cfg.srv_priv,
		  cfg.admin_user, cfg.admin_salt, cfg.admin_hash);
	if (write_file_atomic("config", b.p ? b.p : "") < 0) seterr("cannot save config: %s", strerror(errno));
	free(b.p);
}

static void save_peers(void)
{
	sb_t b = { 0 };
	sb_add(&b, "", 0);
	for (int i = 0; i < npeers; i++)
		sb_printf(&b, "%d|%s|%s|%s|%ld|%s|%s\n", peers[i].id, peers[i].name,
			  peers[i].pub, peers[i].priv, peers[i].created, role_name[peers[i].role], peers[i].off ? "off" : "on");
	if (write_file_atomic("peers", b.p ? b.p : "") < 0) seterr("cannot save peers: %s", strerror(errno));
	free(b.p);
}

static void cpy(char *dst, size_t n, const char *src)
{
	snprintf(dst, n, "%s", src);
}

static void load_config(void)
{
	char p[300], line[512];
	path_of(p, sizeof p, "config");
	FILE *f = fopen(p, "r");
	if (f) {
		while (fgets(line, sizeof line, f)) {
			line[strcspn(line, "\r\n")] = 0;
			char *v = strchr(line, '=');
			if (!v) continue;
			*v++ = 0;
			if (!strcmp(line, "port")) cfg.port = atoi(v);
			else if (!strcmp(line, "enabled")) cfg.enabled = atoi(v);
			else if (!strcmp(line, "endpoint")) cpy(cfg.endpoint, sizeof cfg.endpoint, v);
			else if (!strcmp(line, "dns")) cpy(cfg.dns, sizeof cfg.dns, v);
			else if (!strcmp(line, "soc_ip")) cpy(cfg.soc_ip, sizeof cfg.soc_ip, v);
			else if (!strcmp(line, "sbc_host")) cpy(cfg.sbc_host, sizeof cfg.sbc_host, v);
			else if (!strcmp(line, "srv_priv")) cpy(cfg.srv_priv, sizeof cfg.srv_priv, v);
			else if (!strcmp(line, "admin_user")) cpy(cfg.admin_user, sizeof cfg.admin_user, v);
			else if (!strcmp(line, "admin_salt")) cpy(cfg.admin_salt, sizeof cfg.admin_salt, v);
			else if (!strcmp(line, "admin_hash")) cpy(cfg.admin_hash, sizeof cfg.admin_hash, v);
		}
		fclose(f);
	}
	if (cfg.port < 1 || cfg.port > 65535) cfg.port = 51820;

	if (!cfg.srv_priv[0]) {
		wg_key k;
		wg_key_b64_string s;
		wg_generate_private_key(k);
		wg_key_to_base64(s, k);
		cpy(cfg.srv_priv, sizeof cfg.srv_priv, s);
		save_config();
		logm("generated server key");
	}

	path_of(p, sizeof p, "peers");
	npeers = 0;
	f = fopen(p, "r");
	if (!f) return;
	while (npeers < MAX_PEERS && fgets(line, sizeof line, f)) {
		line[strcspn(line, "\r\n")] = 0;
		char *fld[7];
		int n = 0;
		char *s = line, *t;
		while (n < 7 && (t = strsep(&s, "|"))) fld[n++] = t;
		if (n < 5) continue;
		peer_t *pe = &peers[npeers];
		memset(pe, 0, sizeof *pe);
		pe->off = n > 6 && !strcmp(fld[6], "off");
		pe->id = atoi(fld[0]);
		if (pe->id < 2 || pe->id > 254) continue;
		cpy(pe->name, sizeof pe->name, fld[1]);
		cpy(pe->pub, sizeof pe->pub, fld[2]);
		cpy(pe->priv, sizeof pe->priv, fld[3]);
		pe->created = atol(fld[4]);
		/* role by name; 0.4.0 stored numbers (0 viewer, 1 operator, 2 admin);
		 * users made before roles keep full access */
		if (n < 6 || !fld[5][0]) pe->role = ROLE_ADMIN;
		else if (isdigit((unsigned char)fld[5][0])) { int v = atoi(fld[5]); pe->role = v == 2 ? ROLE_ADMIN : v == 1 ? ROLE_OPERATOR : ROLE_VIEWER; }
		else { pe->role = role_from(fld[5]); if (pe->role < 0) pe->role = ROLE_VIEWER; }
		npeers++;
	}
	fclose(f);
}

/* ------------------------------------------------------- kernel modules */

static const char *modules[][2] = {
	/* file,                     /sys/module name */
	{ "wgcompat",                "wgcompat" },
	{ "udp_tunnel",              "udp_tunnel" },
	{ "libchacha",               "libchacha" },
	{ "poly1305-mips",           "poly1305_mips" },
	{ "libchacha20poly1305",     "libchacha20poly1305" },
	{ "libcurve25519-generic",   "libcurve25519_generic" },
	{ "libcurve25519",           "libcurve25519" },
	{ "wireguard",               "wireguard" },
};

/* optional: REJECT target, so a forbidden port is refused at once instead of timing out */
static const char *opt_modules[][2] = {
	{ "nf_reject_ipv4",          "nf_reject_ipv4" },
	{ "ipt_REJECT",              "ipt_REJECT" },
};

static int load_modules(void)
{
	char p[400];
	for (size_t i = 0; i < sizeof modules / sizeof modules[0]; i++) {
		snprintf(p, sizeof p, "/sys/module/%s", modules[i][1]);
		if (access(p, F_OK) == 0) continue;
		snprintf(p, sizeof p, "%s/%s.ko", mod_dir, modules[i][0]);
		int fd = open(p, O_RDONLY | O_CLOEXEC);
		if (fd < 0) { seterr("module missing: %s", p); return -1; }
		long r = syscall(SYS_finit_module, fd, "", 0);
		int e = errno;
		close(fd);
		if (r != 0 && e != EEXIST) {
			seterr("insmod %s failed: %s (see dmesg)", modules[i][0], strerror(e));
			return -1;
		}
		logm("loaded %s.ko", modules[i][0]);
	}
	for (size_t i = 0; i < sizeof opt_modules / sizeof opt_modules[0]; i++) {
		snprintf(p, sizeof p, "/sys/module/%s", opt_modules[i][1]);
		if (access(p, F_OK) == 0) continue;
		snprintf(p, sizeof p, "%s/%s.ko", mod_dir, opt_modules[i][0]);
		int fd = open(p, O_RDONLY | O_CLOEXEC);
		if (fd < 0) break;
		long r = syscall(SYS_finit_module, fd, "", 0);
		int e = errno;
		close(fd);
		if (r != 0 && e != EEXIST) { logm("optional %s.ko not loaded: %s", opt_modules[i][0], strerror(e)); break; }
		logm("loaded %s.ko", opt_modules[i][0]);
	}
	return 0;
}

/* ------------------------------------------------------------- interface */

static int set_if_addr(void)
{
	int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (s < 0) return -1;
	struct ifreq ifr;
	struct sockaddr_in *sin = (struct sockaddr_in *)&ifr.ifr_addr;
	int rc = 0;

	memset(&ifr, 0, sizeof ifr);
	cpy(ifr.ifr_name, IFNAMSIZ, IFACE);
	sin->sin_family = AF_INET;
	inet_pton(AF_INET, NET_PFX "1", &sin->sin_addr);
	if (ioctl(s, SIOCSIFADDR, &ifr) < 0) { seterr("SIOCSIFADDR: %s", strerror(errno)); rc = -1; }

	inet_pton(AF_INET, "255.255.255.0", &sin->sin_addr);
	if (rc == 0 && ioctl(s, SIOCSIFNETMASK, &ifr) < 0) { seterr("SIOCSIFNETMASK: %s", strerror(errno)); rc = -1; }

	if (rc == 0 && ioctl(s, SIOCGIFFLAGS, &ifr) == 0) {
		ifr.ifr_flags |= IFF_UP | IFF_RUNNING;
		if (ioctl(s, SIOCSIFFLAGS, &ifr) < 0) { seterr("SIOCSIFFLAGS: %s", strerror(errno)); rc = -1; }
	}
	close(s);
	return rc;
}

static void apply_firewall(void);
static int apply_device(void)
{
	wg_device dev;
	static wg_peer wp[MAX_PEERS];
	static wg_allowedip wa[MAX_PEERS];

	if (!cfg.enabled) {
		wg_del_device(IFACE);
		return 0;
	}
	if (load_modules() < 0) return -1;

	int r = wg_add_device(IFACE);
	if (r < 0 && r != -EEXIST) { seterr("cannot create %s: %s", IFACE, strerror(-r)); return -1; }

	memset(&dev, 0, sizeof dev);
	cpy(dev.name, sizeof dev.name, IFACE);
	dev.flags = WGDEVICE_HAS_PRIVATE_KEY | WGDEVICE_HAS_LISTEN_PORT | WGDEVICE_REPLACE_PEERS;
	dev.listen_port = cfg.port;
	if (wg_key_from_base64(dev.private_key, cfg.srv_priv) < 0) { seterr("bad server key"); return -1; }

	wg_peer *prev = NULL;
	for (int i = 0; i < npeers; i++) {
		memset(&wp[i], 0, sizeof wp[i]);
		memset(&wa[i], 0, sizeof wa[i]);
		if (peers[i].off) continue;
		if (wg_key_from_base64(wp[i].public_key, peers[i].pub) < 0) continue;
		wp[i].flags = WGPEER_HAS_PUBLIC_KEY | WGPEER_REPLACE_ALLOWEDIPS;
		wa[i].family = AF_INET;
		char ip[20];
		snprintf(ip, sizeof ip, NET_PFX "%d", peers[i].id);
		inet_pton(AF_INET, ip, &wa[i].ip4);
		wa[i].cidr = 32;
		wp[i].first_allowedip = wp[i].last_allowedip = &wa[i];
		if (prev) prev->next_peer = &wp[i]; else dev.first_peer = &wp[i];
		dev.last_peer = &wp[i];
		prev = &wp[i];
	}

	r = wg_set_device(&dev);
	if (r < 0) { seterr("wg_set_device: %s", strerror(-r)); return -1; }
	if (set_if_addr() < 0) return -1;
	ip_forward_on(); /* lets VPN clients reach the SBC in tunneled mode */
	apply_firewall();
	last_error[0] = 0;
	return 0;
}

static long mono(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec;
}

/* Only this user is put in or taken away: the others stay connected */
static int apply_peer(peer_t *p)
{
	wg_device dev;
	wg_peer wp;
	wg_allowedip wa;
	char ip[20];
	if (!cfg.enabled) return 0;
	memset(&dev, 0, sizeof dev);
	memset(&wp, 0, sizeof wp);
	memset(&wa, 0, sizeof wa);
	cpy(dev.name, sizeof dev.name, IFACE);
	if (wg_key_from_base64(wp.public_key, p->pub) < 0) { seterr("bad key of '%s'", p->name); return -1; }
	wp.flags = WGPEER_HAS_PUBLIC_KEY;
	if (p->off) wp.flags |= WGPEER_REMOVE_ME;
	else {
		wp.flags |= WGPEER_REPLACE_ALLOWEDIPS;
		wa.family = AF_INET;
		snprintf(ip, sizeof ip, NET_PFX "%d", p->id);
		inet_pton(AF_INET, ip, &wa.ip4);
		wa.cidr = 32;
		wp.first_allowedip = wp.last_allowedip = &wa;
	}
	dev.first_peer = dev.last_peer = &wp;
	int r = wg_set_device(&dev);
	if (r < 0) return apply_device();   /* the interface was not there */
	return 0;
}

static int set_peer_off(peer_t *p, int off)
{
	if (p->off == off) return 0;
	p->off = off;
	p->seen = p->live = 0;
	save_peers();
	logm("user '%s' %s", p->name, off ? "disabled" : "enabled");
	return apply_peer(p);
}

/* Who is connected: received bytes grew in the last 40 s (the client configurations have a 25 s keepalive). Until they
 * grow the first time in front of us, a recent handshake will do. Looked at every 15 s, and when somebody asks. */
static void watch_peers(const wg_device *dev)
{
	long now = mono(), clock = time(NULL);
	for (int i = 0; i < npeers; i++) {
		peer_t *p = &peers[i];
		wg_peer *wp;
		wg_key k;
		int there = 0;
		if (dev && !p->off && wg_key_from_base64(k, p->pub) == 0)
			wg_for_each_peer(dev, wp) {
				if (memcmp(wp->public_key, k, sizeof k)) continue;
				there = 1;
				if (!p->seen) { p->seen = p->first = 1; p->rx = wp->rx_bytes; p->rx_at = now; }
				else if (p->rx != wp->rx_bytes) { p->first = 0; p->rx = wp->rx_bytes; p->rx_at = now; }
				if (wp->last_handshake_time.tv_sec) p->hs = (long)wp->last_handshake_time.tv_sec;
				p->live = wp->last_handshake_time.tv_sec && now - p->rx_at < 40 && (!p->first || clock - p->hs < 150);
			}
		if (!there) p->seen = p->live = 0;
	}
}

static void watch(void)
{
	wg_device *dev = NULL;
	if (cfg.enabled) wg_get_device(&dev, IFACE);
	watch_peers(dev);
	if (dev) wg_free_device(dev);
}

/* ------------------------------------------------------------------ mDNS */

/* One-shot mDNS "legacy unicast" A query (RFC 6762 6.7): sent from an
 * ephemeral port to 224.0.0.251:5353, responders answer straight to us. */
static int mdns_resolve(const char *name, char *out, size_t outn, int timeout_ms)
{
	if (oc_peer_known(name, out, outn) == 0) return 0;
	unsigned char q[300], r[1500];
	size_t n = 12;
	memset(q, 0, 12);
	q[5] = 1; /* qdcount */
	const char *p = name;
	while (*p) {
		const char *dot = strchr(p, '.');
		size_t l = dot ? (size_t)(dot - p) : strlen(p);
		if (l == 0 || l > 63 || n + l + 6 > sizeof q) return -1;
		q[n++] = l;
		memcpy(q + n, p, l);
		n += l;
		p += l + (dot ? 1 : 0);
	}
	q[n++] = 0;
	q[n++] = 0; q[n++] = 1;   /* type A */
	q[n++] = 0; q[n++] = 1;   /* class IN */

	int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (s < 0) return -1;
	unsigned char ttl = 255;
	setsockopt(s, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof ttl);
	struct sockaddr_in dst = { .sin_family = AF_INET, .sin_port = htons(5353) };
	inet_pton(AF_INET, "224.0.0.251", &dst.sin_addr);
	if (sendto(s, q, n, 0, (struct sockaddr *)&dst, sizeof dst) < 0) { close(s); return -1; }

	struct timeval tv = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
	setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
	int rc = -1;
	for (int tries = 0; tries < 8 && rc < 0; tries++) {
		ssize_t got = recv(s, r, sizeof r, 0);
		if (got < 12) break;
		int qd = r[4] << 8 | r[5], an = r[6] << 8 | r[7];
		size_t o = 12;
		/* skip a (possibly compressed) name */
#define SKIPNAME() do { while (o < (size_t)got) { unsigned char c = r[o]; \
			if (c == 0) { o++; break; } \
			if ((c & 0xC0) == 0xC0) { o += 2; break; } \
			o += c + 1; } } while (0)
		for (int i = 0; i < qd && o < (size_t)got; i++) { SKIPNAME(); o += 4; }
		for (int i = 0; i < an && o + 10 <= (size_t)got; i++) {
			SKIPNAME();
			if (o + 10 > (size_t)got) break;
			int type = r[o] << 8 | r[o + 1];
			int rdl = r[o + 8] << 8 | r[o + 9];
			o += 10;
			if (o + rdl > (size_t)got) break;
			if (type == 1 && rdl == 4) {
				inet_ntop(AF_INET, r + o, out, outn);
				rc = 0;
				break;
			}
			o += rdl;
		}
#undef SKIPNAME
	}
	close(s);
	return rc;
}

static char   sbc_ip[48];
static time_t sbc_checked;

/* IP of the SBC: from OpenCreator's link, which follows it when it changes. Without the link the setting is a static IP; while
 * it is empty we try opencreatorsbc.local every 30 s and, when it answers, save its IP as the setting. */
#define SBC_MDNS_NAME "opencreatorsbc.local"
static void save_config(void);
static const char *sbc_addr(int force)
{
	time_t now = time(NULL);
	struct in_addr tmp;
	if (oc_peer_linked(sbc_ip, sizeof sbc_ip) == 0) return sbc_ip;
	if (cfg.sbc_host[0] && inet_pton(AF_INET, cfg.sbc_host, &tmp) == 1) {
		cpy(sbc_ip, sizeof sbc_ip, cfg.sbc_host);
		return sbc_ip;
	}
	sbc_ip[0] = 0;
	if (!force && now - sbc_checked < 30) return sbc_ip;
	sbc_checked = now;
	char ip[48];
	const char *name = cfg.sbc_host[0] ? cfg.sbc_host : SBC_MDNS_NAME; /* old configs may hold a name */
	if (mdns_resolve(name, ip, sizeof ip, 800) == 0) {
		logm("%s -> %s, saved as SBC IP", name, ip);
		cpy(cfg.sbc_host, sizeof cfg.sbc_host, ip);
		cpy(sbc_ip, sizeof sbc_ip, ip);
		save_config();
	}
	return sbc_ip;
}

static void ip_forward_on(void)
{
	int fd = open("/proc/sys/net/ipv4/ip_forward", O_WRONLY | O_CLOEXEC);
	if (fd >= 0) { if (write(fd, "1", 1) < 0) {} close(fd); }
}


/* -------------------------------------------------------------- firewall */

/* Roles are enforced with iptables on traffic coming in from wg0 only:
 *   viewer   -> this page (8792)
 *   operator -> same port, + actions of this page
 *   full     -> + Mainsail (80) and Moonraker (7125), on the Creator and the SBC,
 *               and the screen of the Creator (8085)
 *   admin    -> everything
 * Own chains OCWG_IN (INPUT) and OCWG_FWD (FORWARD); nothing else is touched. */
static const char *ipt_bin;
static int  fw_ok;
static char fw_msg[160];

static const char *find_iptables(void)
{
	static const char *c[] = { "/opt/sbin/iptables", "/usr/sbin/iptables", "/sbin/iptables", "/opt/bin/iptables", NULL };
	for (int i = 0; c[i]; i++) if (access(c[i], X_OK) == 0) return c[i];
	return NULL;
}

static int ipt(const char *a0, ...)
{
	const char *argv[24];
	int n = 0;
	va_list ap;
	if (!ipt_bin) return -1;
	argv[n++] = ipt_bin;
	argv[n++] = "-w";
	argv[n++] = a0;
	va_start(ap, a0);
	const char *x;
	while (n < 23 && (x = va_arg(ap, const char *))) argv[n++] = x;
	va_end(ap);
	argv[n] = NULL;
	pid_t pid = fork();
	if (pid < 0) return -1;
	if (pid == 0) {
		int dn = open("/dev/null", O_RDWR);
		if (dn >= 0) { dup2(dn, 1); dup2(dn, 2); }
		execv(ipt_bin, (char **)argv);
		_exit(127);
	}
	int st;
	while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
	return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

/* old iptables builds don't know -w: retry without it */
static int ipt_nowait;
#define IPT(...) (ipt_nowait ? ipt_plain(__VA_ARGS__, NULL) : ipt(__VA_ARGS__, NULL))
static int ipt_plain(const char *a0, ...)
{
	const char *argv[24];
	int n = 0;
	va_list ap;
	argv[n++] = ipt_bin;
	argv[n++] = a0;
	va_start(ap, a0);
	const char *x;
	while (n < 23 && (x = va_arg(ap, const char *))) argv[n++] = x;
	va_end(ap);
	argv[n] = NULL;
	pid_t pid = fork();
	if (pid < 0) return -1;
	if (pid == 0) {
		int dn = open("/dev/null", O_RDWR);
		if (dn >= 0) { dup2(dn, 1); dup2(dn, 2); }
		execv(ipt_bin, (char **)argv);
		_exit(127);
	}
	int st;
	while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
	return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static void fw_fail(const char *what)
{
	fw_ok = 0;
	snprintf(fw_msg, sizeof fw_msg, "%s", what);
	logm("firewall: %s", what);
}

static const char *sbc_addr(int force);

static void apply_firewall(void)
{
	char ip[24];
	static const char *op_ports[] = { "80", "7125", "8085", "8792" }; /* "full" role */
	const char *sbc = sbc_addr(0);

	if (!ipt_bin) ipt_bin = find_iptables();
	if (!ipt_bin) { fw_fail("iptables missing (opkg install iptables)"); return; }
	if (ipt("-L", "INPUT", "-n", NULL) != 0) {
		ipt_nowait = 1;
		if (IPT("-L", "INPUT", "-n") != 0) { fw_fail("iptables does not work"); return; }
	}
	IPT("-N", "OCWG_IN");
	IPT("-N", "OCWG_FWD");
	if (IPT("-F", "OCWG_IN") != 0 || IPT("-F", "OCWG_FWD") != 0) { fw_fail("cannot create chains"); return; }

	int bad = 0;
	bad |= IPT("-A", "OCWG_IN", "-p", "icmp", "-j", "ACCEPT") != 0;
	for (int i = 0; i < npeers; i++) {
		snprintf(ip, sizeof ip, NET_PFX "%d", peers[i].id);
		if (peers[i].role == ROLE_ADMIN) {
			bad |= IPT("-A", "OCWG_IN", "-s", ip, "-j", "ACCEPT") != 0;
			bad |= IPT("-A", "OCWG_FWD", "-s", ip, "-j", "ACCEPT") != 0;
			continue;
		}
		int np = peers[i].role == ROLE_FULL ? (int)(sizeof op_ports / sizeof op_ports[0]) : 0;
		bad |= IPT("-A", "OCWG_IN", "-s", ip, "-p", "tcp", "--dport", "8792", "-j", "ACCEPT") != 0;
		for (int k = 0; k < np; k++) {
			if (!strcmp(op_ports[k], "8792")) continue;
			bad |= IPT("-A", "OCWG_IN", "-s", ip, "-p", "tcp", "--dport", op_ports[k], "-j", "ACCEPT") != 0;
			if (sbc[0] && strcmp(op_ports[k], "8085"))
				bad |= IPT("-A", "OCWG_FWD", "-s", ip, "-d", sbc, "-p", "tcp", "--dport", op_ports[k], "-j", "ACCEPT") != 0;
		}
	}
	const char *deny = "DROP";
	{
		FILE *t = fopen("/proc/net/ip_tables_targets", "r");
		char l[64];
		if (t) { while (fgets(l, sizeof l, t)) if (!strncmp(l, "REJECT", 6)) deny = "REJECT"; fclose(t); }
	}
	bad |= IPT("-A", "OCWG_IN", "-j", deny) != 0;
	bad |= IPT("-A", "OCWG_FWD", "-j", deny) != 0;
	if (IPT("-C", "INPUT", "-i", IFACE, "-j", "OCWG_IN") != 0)
		bad |= IPT("-I", "INPUT", "1", "-i", IFACE, "-j", "OCWG_IN") != 0;
	if (IPT("-C", "FORWARD", "-i", IFACE, "-j", "OCWG_FWD") != 0)
		bad |= IPT("-I", "FORWARD", "1", "-i", IFACE, "-j", "OCWG_FWD") != 0;
	if (bad) { fw_fail("some rules were refused (see log)"); return; }
	if (!fw_ok) logm("firewall on (%s)", ipt_bin);
	fw_ok = 1;
	fw_msg[0] = 0;
}

/* periodic check: the hooks may be flushed by other software */
static void check_firewall(void)
{
	if (!ipt_bin || !fw_ok) { apply_firewall(); return; }
	if (IPT("-C", "INPUT", "-i", IFACE, "-j", "OCWG_IN") != 0 ||
	    IPT("-C", "FORWARD", "-i", IFACE, "-j", "OCWG_FWD") != 0) {
		logm("firewall hooks missing, re-applying");
		fw_ok = 0;
		apply_firewall();
	}
}

/* ----------------------------------------------------------- http client */

/* GET http://host:port/path (HTTP/1.0, no chunks). Returns status, body in out. */
static int http_req(const char *method, const char *host, int port, const char *path, sb_t *out, size_t maxlen, char *ctype, size_t ctn);
static int http_get(const char *host, int port, const char *path, sb_t *out, size_t maxlen, char *ctype, size_t ctn)
{
	return http_req("GET", host, port, path, out, maxlen, ctype, ctn);
}

static int http_req(const char *method, const char *host, int port, const char *path, sb_t *out, size_t maxlen, char *ctype, size_t ctn)
{
	struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port) };
	if (inet_pton(AF_INET, host, &a.sin_addr) != 1) return -1;
	int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (s < 0) return -1;
	struct timeval tv = { 3, 0 };
	setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
	setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
	if (connect(s, (struct sockaddr *)&a, sizeof a) < 0) { close(s); return -1; }
	char req[1400];
	int n = snprintf(req, sizeof req, "%s %s HTTP/1.0\r\nHost: %s\r\nContent-Length: 0\r\nConnection: close\r\n\r\n", method, path, host);
	if (n >= (int)sizeof req) { close(s); return -1; }
	if (send(s, req, n, MSG_NOSIGNAL) != n) { close(s); return -1; }
	sb_t raw = { 0 };
	char buf[8192];
	ssize_t r;
	while ((r = recv(s, buf, sizeof buf, 0)) > 0) {
		sb_add(&raw, buf, r);
		if (raw.len > maxlen + 4096) break;
	}
	close(s);
	if (!raw.p) return -1;
	char *he = strstr(raw.p, "\r\n\r\n");
	int code = -1;
	if (he && sscanf(raw.p, "HTTP/%*s %d", &code) == 1) {
		*he = 0;
		if (ctype) {
			ctype[0] = 0;
			char *c = strcasestr(raw.p, "\r\nContent-Type:");
			if (c) {
				c += 15;
				while (*c == ' ') c++;
				size_t l = strcspn(c, "\r\n;");
				if (l >= ctn) l = ctn - 1;
				memcpy(ctype, c, l);
				ctype[l] = 0;
			}
		}
		size_t off = he + 4 - raw.p;
		sb_add(out, raw.p + off, raw.len - off);
	}
	free(raw.p);
	return code;
}

/* split http://host[:port]/path (host must be an IPv4) */
static int split_url(const char *url, const char *defhost, char *host, size_t hn, int *port, char *path, size_t pn)
{
	*port = 80;
	if (url[0] == '/') { cpy(host, hn, defhost); cpy(path, pn, url); return 0; }
	if (strncmp(url, "http://", 7)) return -1;
	const char *h = url + 7, *sl = strchr(h, '/');
	size_t hl = sl ? (size_t)(sl - h) : strlen(h);
	char hp[128];
	if (hl >= sizeof hp) return -1;
	memcpy(hp, h, hl); hp[hl] = 0;
	char *c = strchr(hp, ':');
	if (c) { *c = 0; *port = atoi(c + 1); }
	cpy(host, hn, hp);
	cpy(path, pn, sl ? sl : "/");
	return 0;
}

/* ---------------------------------------------------------------- helpers */

static void lan_ip(char *out, size_t n)
{
	struct ifaddrs *ifa, *i;
	cpy(out, n, "");
	if (getifaddrs(&ifa) < 0) return;
	for (i = ifa; i; i = i->ifa_next) {
		if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET) continue;
		if (!strcmp(i->ifa_name, "lo") || !strcmp(i->ifa_name, IFACE)) continue;
		inet_ntop(AF_INET, &((struct sockaddr_in *)i->ifa_addr)->sin_addr, out, n);
		break;
	}
	freeifaddrs(ifa);
}

/* Creator LAN address used in QR codes: configured, or detected */
static void soc_addr(char *out, size_t n)
{
	if (cfg.soc_ip[0]) cpy(out, n, cfg.soc_ip);
	else lan_ip(out, n);
}

static void endpoint_str(char *out, size_t n)
{
	char host[128];
	if (!cfg.endpoint[0]) { cpy(out, n, ""); return; } /* mandatory: public IP or DDNS */
	cpy(host, sizeof host, cfg.endpoint);
	if (strchr(host, ':')) cpy(out, n, host);
	else snprintf(out, n, "%s:%d", host, cfg.port);
}

static void srv_pub(char out[45])
{
	wg_key k, p;
	wg_key_b64_string s;
	out[0] = 0;
	if (wg_key_from_base64(k, cfg.srv_priv) < 0) return;
	wg_generate_public_key(p, k);
	wg_key_to_base64(s, p);
	cpy(out, 45, s);
}

static peer_t *find_peer(int id)
{
	for (int i = 0; i < npeers; i++)
		if (peers[i].id == id) return &peers[i];
	return NULL;
}

static void client_conf(const peer_t *p, sb_t *b)
{
	char pub[45], ep[160];
	srv_pub(pub);
	endpoint_str(ep, sizeof ep);
	sb_printf(b, "[Interface]\nPrivateKey = %s\nAddress = " NET_PFX "%d/32\n", p->priv, p->id);
	if (cfg.dns[0]) sb_printf(b, "DNS = %s\n", cfg.dns);
	const char *sbc = sbc_addr(0);
	sb_printf(b, "\n[Peer]\nPublicKey = %s\nEndpoint = %s\nAllowedIPs = " NET_PFX "0/24", pub, ep);
	char lip[48];
	soc_addr(lip, sizeof lip);  /* Creator by its LAN address too */
	if (lip[0]) sb_printf(b, ", %s/32", lip);
	if (sbc[0] && strcmp(sbc, lip)) sb_printf(b, ", %s/32", sbc);
	sb_printf(b, "\nPersistentKeepalive = 25\n");
}

/* same marker as oc-wled: tunneled.sh executable = tunneled, otherwise SoC */
static const char *oc_mode(void)
{
	const char *m = getenv("OC_TUNNELED_SCRIPT");
	struct stat st;
	if (!m || !*m) m = "/usr/data/opencreator/tunneled/tunneled.sh";
	if (stat(m, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0111)) return "tunneled";
	return "soc";
}

static long read_kb(const char *file, const char *key)
{
	FILE *f = fopen(file, "r");
	char line[256];
	long v = -1;
	if (!f) return -1;
	size_t kl = strlen(key);
	while (fgets(line, sizeof line, f))
		if (!strncmp(line, key, kl)) { v = atol(line + kl); break; }
	fclose(f);
	return v;
}

static long modules_bytes(void)
{
	FILE *f = fopen("/proc/modules", "r");
	char name[64];
	long sz, tot = 0;
	if (!f) return -1;
	while (fscanf(f, "%63s %ld %*[^\n]", name, &sz) == 2)
		for (size_t i = 0; i < sizeof modules / sizeof modules[0]; i++)
			if (!strcmp(name, modules[i][1])) tot += sz;
	fclose(f);
	return tot;
}

/* ------------------------------------------------------------------- HTTP */

typedef struct {
	char method[8];
	char path[256];
	char query[512];
	char cookie[128];
	char *body;
	size_t body_len;
	char ip[48];
} req_t;

static void send_all(int fd, const char *p, size_t n)
{
	while (n) {
		ssize_t w = send(fd, p, n, MSG_NOSIGNAL);
		if (w <= 0) return;
		p += w; n -= w;
	}
}

static void respond(int fd, int code, const char *ctype, const char *extra, const char *body, size_t len)
{
	char h[512];
	const char *st = code == 200 ? "OK" : code == 400 ? "Bad Request" : code == 401 ? "Unauthorized" :
			 code == 403 ? "Forbidden" : code == 404 ? "Not Found" : "Error";
	int n = snprintf(h, sizeof h,
			 "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
			 "Cache-Control: no-store\r\nConnection: close\r\n%s\r\n",
			 code, st, ctype, len, extra ? extra : "");
	send_all(fd, h, n);
	if (len) send_all(fd, body, len);
}

static void respond_json(int fd, int code, sb_t *b)
{
	respond(fd, code, "application/json", NULL, b->p ? b->p : "{}", b->p ? b->len : 2);
}

static void json_msg(int fd, int code, const char *key, const char *msg)
{
	sb_t b = { 0 };
	sb_add(&b, "{", 1);
	sb_json_str(&b, key);
	sb_add(&b, ":", 1);
	sb_json_str(&b, msg);
	sb_add(&b, "}", 1);
	respond_json(fd, code, &b);
	free(b.p);
}

static int hexv(int c)
{
	if (c >= '0' && c <= '9') return c - '0';
	c = tolower(c);
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	return -1;
}

/* get a field from application/x-www-form-urlencoded data */
static int form_get(const char *data, size_t len, const char *key, char *out, size_t outn)
{
	size_t kl = strlen(key);
	const char *p = data, *end = data + len;
	while (p < end) {
		const char *amp = memchr(p, '&', end - p);
		if (!amp) amp = end;
		if ((size_t)(amp - p) > kl && !strncmp(p, key, kl) && p[kl] == '=') {
			const char *v = p + kl + 1;
			size_t o = 0;
			while (v < amp && o + 1 < outn) {
				if (*v == '+') { out[o++] = ' '; v++; }
				else if (*v == '%' && amp - v >= 3 && hexv(v[1]) >= 0 && hexv(v[2]) >= 0) {
					out[o++] = hexv(v[1]) * 16 + hexv(v[2]); v += 3;
				} else out[o++] = *v++;
			}
			out[o] = 0;
			return 1;
		}
		p = amp + 1;
	}
	if (outn) out[0] = 0;
	return 0;
}

static int read_request(int fd, char *buf, req_t *r)
{
	size_t got = 0;
	char *hend = NULL;
	while (got < MAX_REQ - 1) {
		ssize_t n = recv(fd, buf + got, MAX_REQ - 1 - got, 0);
		if (n <= 0) return -1;
		got += n;
		buf[got] = 0;
		if ((hend = strstr(buf, "\r\n\r\n"))) break;
	}
	if (!hend) return -1;
	*hend = 0;
	char *body = hend + 4;

	char target[800];
	if (sscanf(buf, "%7s %799s", r->method, target) != 2) return -1;
	char *q = strchr(target, '?');
	if (q) { *q++ = 0; cpy(r->query, sizeof r->query, q); } else r->query[0] = 0;
	cpy(r->path, sizeof r->path, target);

	size_t clen = 0;
	r->cookie[0] = 0;
	for (char *l = strstr(buf, "\r\n"); l; l = strstr(l + 2, "\r\n")) {
		char *h = l + 2;
		if (!strncasecmp(h, "Content-Length:", 15)) clen = strtoul(h + 15, NULL, 10);
		else if (!strncasecmp(h, "Cookie:", 7)) {
			char *c = strstr(h, "ocwg=");
			if (c) {
				c += 5;
				size_t n = strspn(c, "0123456789abcdef");
				if (n >= sizeof r->cookie) n = sizeof r->cookie - 1;
				memcpy(r->cookie, c, n);
				r->cookie[n] = 0;
			}
		}
	}
	if (clen > (size_t)(MAX_REQ - 1 - (body - buf))) return -1;
	size_t have = got - (body - buf);
	while (have < clen) {
		ssize_t n = recv(fd, body + have, clen - have, 0);
		if (n <= 0) return -1;
		have += n;
	}
	body[clen] = 0;
	r->body = body;
	r->body_len = clen;
	return 0;
}

/* ---------------------------------------------------------------- sessions */

static int logged_in(const req_t *r)
{
	time_t now = time(NULL);
	if (!r->cookie[0]) return 0;
	for (int i = 0; i < SESS_MAX; i++)
		if (sess[i].tok[0] && sess[i].exp > now && ct_equal(sess[i].tok, r->cookie)) {
			sess[i].exp = now + SESS_TTL;
			return 1;
		}
	return 0;
}

static void new_session(char tok[33])
{
	int slot = 0;
	time_t now = time(NULL);
	for (int i = 0; i < SESS_MAX; i++) {
		if (!sess[i].tok[0] || sess[i].exp <= now) { slot = i; break; }
		if (sess[i].exp < sess[slot].exp) slot = i;
	}
	rand_hex(sess[slot].tok, 16);
	sess[slot].exp = now + SESS_TTL;
	cpy(tok, 33, sess[slot].tok);
}

static void drop_session(const char *tok)
{
	for (int i = 0; i < SESS_MAX; i++)
		if (sess[i].tok[0] && ct_equal(sess[i].tok, tok)) sess[i].tok[0] = 0;
}

static void login_ok(int fd)
{
	char tok[33], hdr[200];
	new_session(tok);
	snprintf(hdr, sizeof hdr, "Set-Cookie: ocwg=%s; Path=/; HttpOnly; SameSite=Strict; Max-Age=%d\r\n", tok, SESS_TTL);
	respond(fd, 200, "application/json", hdr, "{\"ok\":true}", 11);
}

/* ---------------------------------------------------------------- handlers */

static void h_whoami(int fd, req_t *r)
{
	sb_t b = { 0 };
	sb_printf(&b, "{\"setup\":%s,\"logged\":%s,\"mode\":\"%s\",\"version\":\"" VERSION "\"}",
		  cfg.admin_hash[0] ? "false" : "true", logged_in(r) ? "true" : "false", oc_mode());
	respond_json(fd, 200, &b);
	free(b.p);
}

static int check_creds(const char *u, const char *pw, char *err, size_t en)
{
	if (!valid_chars(u, "._-", 32) || strlen(u) < 1) { cpy(err, en, "invalid user (letters, digits, . _ -)"); return 0; }
	if (strlen(pw) < 6 || strlen(pw) > 64) { cpy(err, en, "password must be 6 to 64 characters"); return 0; }
	return 1;
}

static void set_admin(const char *u, const char *pw)
{
	cpy(cfg.admin_user, sizeof cfg.admin_user, u);
	rand_hex(cfg.admin_salt, 16);
	hash_pw(cfg.admin_salt, pw, cfg.admin_hash);
	save_config();
}

static void h_setup(int fd, req_t *r)
{
	char u[64], pw[80], err[100];
	if (cfg.admin_hash[0]) { json_msg(fd, 403, "error", "admin already configured"); return; }
	form_get(r->body, r->body_len, "user", u, sizeof u);
	form_get(r->body, r->body_len, "pass", pw, sizeof pw);
	if (!check_creds(u, pw, err, sizeof err)) { json_msg(fd, 400, "error", err); return; }
	set_admin(u, pw);
	logm("admin '%s' created from %s", u, r->ip);
	login_ok(fd);
}

static void h_login(int fd, req_t *r)
{
	char u[64], pw[80], h[65];
	form_get(r->body, r->body_len, "user", u, sizeof u);
	form_get(r->body, r->body_len, "pass", pw, sizeof pw);
	if (cfg.admin_hash[0]) {
		hash_pw(cfg.admin_salt, pw, h);
		if (ct_equal(u, cfg.admin_user) && ct_equal(h, cfg.admin_hash)) {
			logm("login ok from %s", r->ip);
			login_ok(fd);
			return;
		}
	}
	logm("login FAILED from %s", r->ip);
	sleep(1); /* slow down guessing */
	json_msg(fd, 401, "error", "wrong user or password");
}

static void h_logout(int fd, req_t *r)
{
	drop_session(r->cookie);
	respond(fd, 200, "application/json", "Set-Cookie: ocwg=; Path=/; Max-Age=0\r\n", "{\"ok\":true}", 11);
}

static void h_password(int fd, req_t *r)
{
	char old[80], nu[80], u[64], h[65], err[100];
	form_get(r->body, r->body_len, "old", old, sizeof old);
	form_get(r->body, r->body_len, "new", nu, sizeof nu);
	if (!form_get(r->body, r->body_len, "user", u, sizeof u) || !u[0]) cpy(u, sizeof u, cfg.admin_user);
	hash_pw(cfg.admin_salt, old, h);
	if (!ct_equal(h, cfg.admin_hash)) { sleep(1); json_msg(fd, 403, "error", "current password is wrong"); return; }
	if (!check_creds(u, nu, err, sizeof err)) { json_msg(fd, 400, "error", err); return; }
	set_admin(u, nu);
	json_msg(fd, 200, "ok", "credentials updated");
}

static peer_t *req_peer(const req_t *r);
static void h_status(int fd, req_t *r)
{
	wg_device *dev = NULL;
	char pub[45], ep[160], lip[48];
	sb_t b = { 0 };

	if (cfg.enabled) wg_get_device(&dev, IFACE);
	watch_peers(dev);
	srv_pub(pub);
	endpoint_str(ep, sizeof ep);
	lan_ip(lip, sizeof lip);

	sb_printf(&b, "{\"version\":\"" VERSION "\",\"mode\":\"%s\",\"enabled\":%s,\"up\":%s,\"port\":%d,",
		  oc_mode(), cfg.enabled ? "true" : "false", dev ? "true" : "false", cfg.port);
	sb_add(&b, "\"endpoint\":", 11); sb_json_str(&b, cfg.endpoint);
	sb_add(&b, ",\"endpoint_eff\":", 16); sb_json_str(&b, ep);
	sb_add(&b, ",\"lan_ip\":", 10); sb_json_str(&b, lip);
	sb_add(&b, ",\"dns\":", 7); sb_json_str(&b, cfg.dns);
	sb_add(&b, ",\"sbc_host\":", 12); sb_json_str(&b, cfg.sbc_host);
	sb_add(&b, ",\"soc_ip\":", 10); sb_json_str(&b, cfg.soc_ip);
	sb_add(&b, ",\"sbc_ip\":", 10); sb_json_str(&b, sbc_addr(0));
	sb_add(&b, ",\"pubkey\":", 10); sb_json_str(&b, pub);
	sb_add(&b, ",\"admin_user\":", 14); sb_json_str(&b, cfg.admin_user);
	sb_add(&b, ",\"error\":", 9); sb_json_str(&b, last_error);
	sb_printf(&b, ",\"firewall\":%s", fw_ok ? "true" : "false");
	sb_add(&b, ",\"fw_msg\":", 10); sb_json_str(&b, fw_msg);
	sb_printf(&b, ",\"net\":\"" NET_PFX "0/24\",\"ram\":{\"modules\":%ld,\"daemon_kb\":%ld,\"avail_kb\":%ld},",
		  modules_bytes(), read_kb("/proc/self/status", "VmRSS:"), read_kb("/proc/meminfo", "MemAvailable:"));
	sb_add(&b, "\"peers\":[", 9);

	for (int i = 0; i < npeers; i++) {
		peer_t *p = &peers[i];
		long hs = p->hs;
		unsigned long long rx = 0, tx = 0;
		char epst[64] = "";
		if (dev) {
			wg_peer *wp;
			wg_key k;
			if (wg_key_from_base64(k, p->pub) == 0)
				wg_for_each_peer(dev, wp) {
					if (memcmp(wp->public_key, k, sizeof k)) continue;
					rx = wp->rx_bytes; tx = wp->tx_bytes;
					if (wp->endpoint.addr.sa_family == AF_INET) {
						char a[32];
						inet_ntop(AF_INET, &wp->endpoint.addr4.sin_addr, a, sizeof a);
						snprintf(epst, sizeof epst, "%s:%d", a, ntohs(wp->endpoint.addr4.sin_port));
					}
				}
		}
		sb_printf(&b, "%s{\"id\":%d,\"ip\":\"" NET_PFX "%d\",\"name\":", i ? "," : "", p->id, p->id);
		sb_json_str(&b, p->name);
		sb_printf(&b, ",\"role\":\"%s\",\"on\":%s,\"connected\":%s", role_name[p->role],
			  p->off ? "false" : "true", p->live ? "true" : "false");
		sb_printf(&b, ",\"created\":%ld,\"handshake\":%ld,\"rx\":%llu,\"tx\":%llu,\"endpoint\":",
			  p->created, hs, rx, tx);
		sb_json_str(&b, epst);
		sb_add(&b, "}", 1);
	}
	peer_t *me = req_peer(r);
	sb_printf(&b, "],\"you\":%d,\"now\":%ld}", me ? me->id : 0, (long)time(NULL));
	if (dev) wg_free_device(dev);
	respond_json(fd, 200, &b);
	free(b.p);
}

static void h_settings(int fd, req_t *r)
{
	char port[16], ep[128], dns[64], en[8], sbc[64], soc[48];
	struct in_addr ia;
	form_get(r->body, r->body_len, "port", port, sizeof port);
	form_get(r->body, r->body_len, "endpoint", ep, sizeof ep);
	form_get(r->body, r->body_len, "dns", dns, sizeof dns);
	form_get(r->body, r->body_len, "enabled", en, sizeof en);
	form_get(r->body, r->body_len, "sbc_host", sbc, sizeof sbc);
	form_get(r->body, r->body_len, "soc_ip", soc, sizeof soc);
	int pn = atoi(port);
	if (pn < 1 || pn > 65535) { json_msg(fd, 400, "error", "invalid port"); return; }
	if (!ep[0]) { json_msg(fd, 400, "error", "endpoint required (public IP or DDNS)"); return; }
	if (!valid_chars(ep, ".-:", 120)) { json_msg(fd, 400, "error", "invalid endpoint (host or host:port)"); return; }
	if (!valid_chars(dns, ".,: ", 60)) { json_msg(fd, 400, "error", "invalid DNS"); return; }
	if (soc[0] && inet_pton(AF_INET, soc, &ia) != 1) { json_msg(fd, 400, "error", "invalid SoC IP"); return; }
	if (sbc[0] && inet_pton(AF_INET, sbc, &ia) != 1) { json_msg(fd, 400, "error", "invalid SBC IP"); return; }
	if (pn == http_port) { json_msg(fd, 400, "error", "port already used by the web page"); return; }
	cfg.port = pn;
	cpy(cfg.endpoint, sizeof cfg.endpoint, ep);
	cpy(cfg.dns, sizeof cfg.dns, dns);
	cpy(cfg.soc_ip, sizeof cfg.soc_ip, soc);
	cpy(cfg.sbc_host, sizeof cfg.sbc_host, sbc);
	sbc_addr(1);
	apply_firewall();
	cfg.enabled = !strcmp(en, "1");
	save_config();
	if (apply_device() < 0) { json_msg(fd, 500, "error", last_error); return; }
	json_msg(fd, 200, "ok", "settings applied");
}

static void h_peer_add(int fd, req_t *r)
{
	char name[64];
	form_get(r->body, r->body_len, "name", name, sizeof name);
	if (!name[0] || !valid_chars(name, " ._-", 32)) {
		json_msg(fd, 400, "error", "invalid name (max 32: letters, digits, space . _ -)");
		return;
	}
	if (npeers >= MAX_PEERS) { json_msg(fd, 400, "error", "too many users"); return; }
	int id = 0;
	for (int c = 2; c <= 254 && !id; c++) if (!find_peer(c)) id = c;
	if (!id) { json_msg(fd, 400, "error", "no free addresses"); return; }

	peer_t *p = &peers[npeers];
	wg_key k, pk;
	wg_key_b64_string s;
	memset(p, 0, sizeof *p);
	p->id = id;
	cpy(p->name, sizeof p->name, name);
	wg_generate_private_key(k);
	wg_generate_public_key(pk, k);
	wg_key_to_base64(s, k);  cpy(p->priv, sizeof p->priv, s);
	wg_key_to_base64(s, pk); cpy(p->pub, sizeof p->pub, s);
	p->created = time(NULL);
	{
		char rs[16];
		form_get(r->body, r->body_len, "role", rs, sizeof rs);
		p->role = role_from(rs);
		if (p->role < 0) p->role = ROLE_VIEWER;
	}
	npeers++;
	save_peers();
	apply_device();
	logm("peer '%s' added (" NET_PFX "%d)", name, id);
	screen_added(id);
	sb_t b = { 0 };
	sb_printf(&b, "{\"ok\":true,\"id\":%d}", id);
	respond_json(fd, 200, &b);
	free(b.p);
}

static void h_peer_del(int fd, req_t *r)
{
	char ids[16];
	form_get(r->body, r->body_len, "id", ids, sizeof ids);
	int id = atoi(ids);
	for (int i = 0; i < npeers; i++) {
		if (peers[i].id != id) continue;
		logm("peer '%s' removed", peers[i].name);
		memmove(&peers[i], &peers[i + 1], (npeers - i - 1) * sizeof peers[0]);
		npeers--;
		save_peers();
		apply_device();
		screen_gone(id);
		json_msg(fd, 200, "ok", "user deleted");
		return;
	}
	json_msg(fd, 404, "error", "user not found");
}

static void h_peer_conf(int fd, req_t *r)
{
	char ids[16], hdr[200], fname[40];
	form_get(r->query, strlen(r->query), "id", ids, sizeof ids);
	peer_t *p = find_peer(atoi(ids));
	if (!p) { json_msg(fd, 404, "error", "user not found"); return; }
	if (!cfg.endpoint[0]) { json_msg(fd, 400, "error", "set the public endpoint first"); return; }
	sb_t b = { 0 };
	client_conf(p, &b);
	/* filename: name with unsafe chars replaced */
	size_t j = 0;
	for (const char *c = p->name; *c && j < sizeof fname - 6; c++)
		fname[j++] = isalnum((unsigned char)*c) || *c == '-' || *c == '_' ? *c : '_';
	fname[j] = 0;
	snprintf(hdr, sizeof hdr, "Content-Disposition: attachment; filename=\"%s.conf\"\r\n", fname[0] ? fname : "peer");
	respond(fd, 200, "text/plain; charset=utf-8", hdr, b.p, b.len);
	free(b.p);
}

static void h_peer_qr(int fd, req_t *r)
{
	char ids[16];
	form_get(r->query, strlen(r->query), "id", ids, sizeof ids);
	peer_t *p = find_peer(atoi(ids));
	if (!p) { json_msg(fd, 404, "error", "user not found"); return; }
	if (!cfg.endpoint[0]) { json_msg(fd, 400, "error", "set the public endpoint first"); return; }

	static uint8_t qr[qrcodegen_BUFFER_LEN_MAX], tmp[qrcodegen_BUFFER_LEN_MAX];
	sb_t conf = { 0 }, svg = { 0 };
	client_conf(p, &conf);
	if (!qrcodegen_encodeText(conf.p, tmp, qr, qrcodegen_Ecc_LOW, qrcodegen_VERSION_MIN,
				  qrcodegen_VERSION_MAX, qrcodegen_Mask_AUTO, true)) {
		free(conf.p);
		json_msg(fd, 500, "error", "QR too large");
		return;
	}
	free(conf.p);
	int sz = qrcodegen_getSize(qr), border = 4;
	sb_printf(&svg, "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 %d %d\" shape-rendering=\"crispEdges\">"
			"<rect width=\"100%%\" height=\"100%%\" fill=\"#fff\"/><path fill=\"#000\" d=\"",
		  sz + border * 2, sz + border * 2);
	for (int y = 0; y < sz; y++)
		for (int x = 0; x < sz; x++)
			if (qrcodegen_getModule(qr, x, y)) sb_printf(&svg, "M%d,%dh1v1h-1z", x + border, y + border);
	sb_add(&svg, "\"/></svg>", 9);
	respond(fd, 200, "image/svg+xml", NULL, svg.p, svg.len);
	free(svg.p);
}


/* -------------------------------------------------------- live (viewers) */

/* who is asking: a VPN user by its fixed address, otherwise someone on the LAN */
static peer_t *req_peer(const req_t *r)
{
	if (strncmp(r->ip, NET_PFX, strlen(NET_PFX))) return NULL;
	return find_peer(atoi(r->ip + strlen(NET_PFX)));
}

/* "admin" also for the LAN: the management page still needs the login */
static int req_role(const req_t *r)
{
	if (strncmp(r->ip, NET_PFX, strlen(NET_PFX))) return ROLE_ADMIN;
	peer_t *p = req_peer(r);
	return p ? p->role : ROLE_VIEWER;
}

/* Moonraker in use: the Creator in SoC mode, the SBC in tunneled mode */
static const char *moon_host(void)
{
	if (!strcmp(oc_mode(), "tunneled")) {
		const char *s = sbc_addr(0);
		return s[0] ? s : NULL;
	}
	return "127.0.0.1";
}

/* 1 when something listens there; does not wait longer than ms */
static int port_open(const char *host, int port, int ms)
{
	struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port) };
	int err = 0;
	socklen_t n = sizeof err;
	if (inet_pton(AF_INET, host, &a.sin_addr) != 1) return 0;
	int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (s < 0) return 0;
	int ok = connect(s, (struct sockaddr *)&a, sizeof a) == 0;
	if (!ok && errno == EINPROGRESS) {
		struct pollfd p = { .fd = s, .events = POLLOUT };
		ok = poll(&p, 1, ms) == 1 && getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &n) == 0 && !err;
	}
	close(s);
	return ok;
}

/* The touchscreen in use: OpenCreator (oc-switchscreen) leaves only that one executable */
static const char *screen_name(void)
{
	static const char *s[][2] = {
		{ "/usr/data/happyscreen/happyscreen", "HappyScreen" },
		{ "/usr/data/grumpyscreen/grumpyscreen", "GrumpyScreen" },
		{ "/usr/data/helixscreen/bin/helix-screen", "HelixScreen" },
	};
	for (size_t i = 0; i < sizeof s / sizeof s[0]; i++) if (access(s[i][0], X_OK) == 0) return s[i][1];
	return "";
}

static void h_me(int fd, req_t *r)
{
	peer_t *p = req_peer(r);
	char lip[48];
	soc_addr(lip, sizeof lip);
	const char *mh = moon_host();
	sb_t b = { 0 };
	sb_printf(&b, "{\"version\":\"" VERSION "\",\"mode\":\"%s\",\"role\":\"%s\",\"vpn\":%s,\"name\":",
		  oc_mode(), role_name[req_role(r)], p ? "true" : "false");
	sb_json_str(&b, p ? p->name : "");
	/* Mainsail link for operators/admins: Creator in SoC, SBC in tunneled */
	sb_add(&b, ",\"mainsail\":", 12);
	char ms[80] = "";
	if (mh && strcmp(mh, "127.0.0.1")) snprintf(ms, sizeof ms, "http://%s/", mh);
	else if (lip[0]) snprintf(ms, sizeof ms, "http://%s/", lip);
	sb_json_str(&b, req_role(r) >= ROLE_FULL ? ms : "");
	/* the touchscreen of the Creator to see and touch (touchscreen-server), same roles;
	 * empty when that is not running */
	char scr[80] = "";
	if (req_role(r) >= ROLE_FULL && lip[0] && port_open("127.0.0.1", SCREEN_PORT, 300))
		snprintf(scr, sizeof scr, "http://%s:%d/", lip, SCREEN_PORT);
	sb_add(&b, ",\"screen\":", 10); sb_json_str(&b, scr);
	sb_add(&b, ",\"screen_name\":", 15); sb_json_str(&b, scr[0] ? screen_name() : "");
	/* actions: VPN operators and up; on the LAN only with the admin login */
	int can = p ? p->role >= ROLE_OPERATOR : (strncmp(r->ip, NET_PFX, strlen(NET_PFX)) && logged_in(r));
	sb_printf(&b, ",\"can_act\":%s}", can ? "true" : "false");
	respond_json(fd, 200, &b);
	free(b.p);
}

#define LIVE_OBJECTS "/printer/objects/query?print_stats&display_status&virtual_sdcard&heater_bed&extruder&extruder1&extruder2&extruder3&toolhead&webhooks"

static void h_live(int fd)
{
	const char *mh = moon_host();
	sb_t b = { 0 }, o = { 0 }, w = { 0 };
	int c1 = -1, c2 = -1;
	if (mh) {
		c1 = http_get(mh, 7125, LIVE_OBJECTS, &o, 256 * 1024, NULL, 0);
		c2 = http_get(mh, 7125, "/server/webcams/list", &w, 64 * 1024, NULL, 0);
	}
	sb_printf(&b, "{\"mode\":\"%s\",\"moonraker\":", oc_mode());
	sb_json_str(&b, mh ? mh : "");
	sb_add(&b, ",\"objects\":", 11);
	if (c1 == 200 && o.p) sb_add(&b, o.p, o.len); else sb_add(&b, "null", 4);
	sb_add(&b, ",\"webcams\":", 11);
	if (c2 == 200 && w.p) sb_add(&b, w.p, w.len); else sb_add(&b, "null", 4);
	sb_add(&b, "}", 1);
	respond_json(fd, 200, &b);
	free(b.p); free(o.p); free(w.p);
}

/* position of "key" followed by : and an opening quote (spaces allowed), or NULL */
static const char *json_key(const char *from, const char *to, const char *key)
{
	char pat[40];
	snprintf(pat, sizeof pat, "\"%s\"", key);
	for (const char *p = strstr(from, pat); p && p < to; p = strstr(p + 1, pat)) {
		const char *q = p + strlen(pat);
		while (*q == ' ') q++;
		if (*q != ':') continue;
		q++;
		while (*q == ' ') q++;
		if (*q == '"') return p;
	}
	return NULL;
}

/* value of "key":"..." inside [from, to), JSON escapes decoded (\uXXXX -> UTF-8) */
static int json_str_in(const char *from, const char *to, const char *key, char *out, size_t n)
{
	const char *p = json_key(from, to, key);
	if (!p) return 0;
	p = strchr(p + strlen(key) + 2, '"') + 1;
	size_t o = 0;
	while (p < to && *p && *p != '"') {
		unsigned c = (unsigned char)*p++;
		if (c == '\\' && p < to) {
			char e = *p++;
			if (e == 'u' && to - p >= 4) {
				char hx[5] = { p[0], p[1], p[2], p[3], 0 };
				c = (unsigned)strtoul(hx, NULL, 16);
				p += 4;
			} else c = e == 'n' ? '\n' : e == 't' ? '\t' : (unsigned char)e;
		}
		/* UTF-8 encode (BMP is enough for file names) */
		if (c < 0x80) { if (o + 1 < n) out[o++] = c; }
		else if (c < 0x800) { if (o + 2 < n) { out[o++] = 0xC0 | c >> 6; out[o++] = 0x80 | (c & 63); } }
		else if (o + 3 < n) { out[o++] = 0xE0 | c >> 12; out[o++] = 0x80 | ((c >> 6) & 63); out[o++] = 0x80 | (c & 63); }
	}
	out[o] = 0;
	return 1;
}

/* camera snapshot by index (only cameras listed by Moonraker: no open proxy) */
static void h_snapshot(int fd, req_t *r)
{
	char ids[8], svc[40], url[300], surl[300] = "", host[64], path[256], ct[64];
	int port, want, idx = 0;
	form_get(r->query, strlen(r->query), "cam", ids, sizeof ids);
	want = atoi(ids);
	const char *mh = moon_host();
	sb_t w = { 0 }, img = { 0 };
	if (!mh || http_get(mh, 7125, "/server/webcams/list", &w, 64 * 1024, NULL, 0) != 200 || !w.p) {
		free(w.p);
		respond(fd, 404, "text/plain", NULL, "no camera", 9);
		return;
	}
	url[0] = 0;
	const char *p = w.p, *wend = w.p + w.len;
	/* one webcam per "name" key */
	while ((p = json_key(p, wend, "name"))) {
		const char *next = json_key(p + 1, wend, "name");
		const char *end = next ? next : wend;
		svc[0] = 0;
		json_str_in(p, end, "service", svc, sizeof svc);
		char su[300] = "";
		json_str_in(p, end, "snapshot_url", su, sizeof su);
		if (strcmp(svc, "iframe") && su[0]) {
			if (idx == want) {
				cpy(url, sizeof url, su);
				json_str_in(p, end, "stream_url", surl, sizeof surl);
				break;
			}
			idx++;
		}
		p = end;
		if (!next) break;
	}
	free(w.p);
	if (!url[0] || split_url(url, mh, host, sizeof host, &port, path, sizeof path) < 0) {
		respond(fd, 404, "text/plain", NULL, "no camera", 9);
		return;
	}
	struct in_addr ia;
	if (inet_pton(AF_INET, host, &ia) != 1) { /* a name (e.g. .local): try mDNS once */
		char ip[48];
		if (mdns_resolve(host, ip, sizeof ip, 800) != 0) { respond(fd, 502, "text/plain", NULL, "camera host", 11); return; }
		cpy(host, sizeof host, ip);
	}
	int code = http_get(host, port, path, &img, 3 * 1024 * 1024, ct, sizeof ct);
	/* wrong snapshot URL (e.g. a typo): mjpg-streamer's stream URL with action=snapshot */
	char *act;
	if ((code != 200 || strncmp(ct, "image/", 6)) && (act = strstr(surl, "action=stream"))) {
		char alt[300];
		snprintf(alt, sizeof alt, "%.*saction=snapshot%s", (int)(act - surl), surl, act + 13);
		if (split_url(alt, mh, host, sizeof host, &port, path, sizeof path) == 0 && inet_pton(AF_INET, host, &ia) == 1) {
			free(img.p);
			img = (sb_t){ 0 };
			code = http_get(host, port, path, &img, 3 * 1024 * 1024, ct, sizeof ct);
		}
	}
	if (code != 200 || !img.p) { free(img.p); respond(fd, 502, "text/plain", NULL, "camera", 6); return; }
	respond(fd, 200, ct[0] ? ct : "image/jpeg", NULL, img.p, img.len);
	free(img.p);
}


/* ------------------------------------------------- operator actions */

static void url_enc(const char *in, char *out, size_t n)
{
	static const char hx[] = "0123456789ABCDEF";
	size_t o = 0;
	for (; *in && o + 4 < n; in++) {
		unsigned char c = *in;
		if (isalnum(c) || strchr("-_.~/", c)) out[o++] = c;
		else { out[o++] = '%'; out[o++] = hx[c >> 4]; out[o++] = hx[c & 15]; }
	}
	out[o] = 0;
}

/* current print_stats.state from Moonraker ("" if unknown) */
static void moon_state(const char *mh, char *st, size_t n)
{
	sb_t o = { 0 };
	st[0] = 0;
	if (http_get(mh, 7125, "/printer/objects/query?print_stats=state", &o, 16384, NULL, 0) == 200 && o.p)
		json_str_in(o.p, o.p + o.len, "state", st, n);
	free(o.p);
}

static void h_act(int fd, req_t *r)
{
	char a[16], path[64];
	const char *mh = moon_host();
	form_get(r->body, r->body_len, "action", a, sizeof a);
	if (!strcmp(a, "pause") || !strcmp(a, "resume") || !strcmp(a, "cancel"))
		snprintf(path, sizeof path, "/printer/print/%s", a);
	else { json_msg(fd, 400, "error", "unknown action"); return; }
	if (!mh) { json_msg(fd, 502, "error", "printer not reachable"); return; }
	sb_t o = { 0 };
	int c = http_req("POST", mh, 7125, path, &o, 65536, NULL, 0);
	free(o.p);
	peer_t *p = req_peer(r);
	logm("action %s by %s (%s): %d", a, p ? p->name : "LAN", r->ip, c);
	if (c != 200) { json_msg(fd, 502, "error", "printer refused the action"); return; }
	json_msg(fd, 200, "ok", a);
}

static void h_history(int fd)
{
	const char *mh = moon_host();
	sb_t o = { 0 };
	if (!mh || http_get(mh, 7125, "/server/history/list?limit=30&order=desc", &o, 512 * 1024, NULL, 0) != 200 || !o.p) {
		free(o.p);
		json_msg(fd, 502, "error", "printer not reachable");
		return;
	}
	respond(fd, 200, "application/json", NULL, o.p, o.len);
	free(o.p);
}

/* reprint: only a file of the recent history, only with the printer idle */
static int in_history(const char *mh, const char *fn);
static void h_reprint(int fd, req_t *r)
{
	char fn[256], st[32], enc[800], path[900];
	const char *mh = moon_host();
	form_get(r->body, r->body_len, "filename", fn, sizeof fn);
	if (!fn[0] || strstr(fn, "..") || fn[0] == '/') { json_msg(fd, 400, "error", "invalid file"); return; }
	if (!mh) { json_msg(fd, 502, "error", "printer not reachable"); return; }
	moon_state(mh, st, sizeof st);
	if (strcmp(st, "standby") && strcmp(st, "complete") && strcmp(st, "cancelled") && strcmp(st, "error")) {
		json_msg(fd, 409, "error", "printer is busy");
		return;
	}
	int found = in_history(mh, fn);
	if (!found) { json_msg(fd, 403, "error", "file not in history"); return; }
	url_enc(fn, enc, sizeof enc);
	snprintf(path, sizeof path, "/printer/print/start?filename=%s", enc);
	sb_t o = { 0 };
	int c = http_req("POST", mh, 7125, path, &o, 65536, NULL, 0);
	free(o.p);
	peer_t *p = req_peer(r);
	logm("reprint '%s' by %s (%s): %d", fn, p ? p->name : "LAN", r->ip, c);
	if (c != 200) { json_msg(fd, 502, "error", "printer refused the print (file missing?)"); return; }
	json_msg(fd, 200, "ok", "print started");
}

/* is fn one of the files of the recent history? */
static int in_history(const char *mh, const char *fn)
{
	sb_t h = { 0 };
	int found = 0;
	if (http_get(mh, 7125, "/server/history/list?limit=30&order=desc", &h, 512 * 1024, NULL, 0) == 200 && h.p) {
		const char *p = h.p, *end = h.p + h.len;
		char v[256];
		while ((p = json_key(p, end, "filename"))) {
			if (json_str_in(p, end, "filename", v, sizeof v) && !strcmp(v, fn)) { found = 1; break; }
			p++;
		}
	}
	free(h.p);
	return found;
}

/* slicer thumbnail of a G-code: the current print (everyone) or a file of the history (operators) */
static void h_thumb(int fd, req_t *r)
{
	char fn[256], enc[800], path[1200], rel[256], best[256] = "", ct[64];
	int bestw = -1;
	const char *mh = moon_host();
	if (!mh) { respond(fd, 404, "text/plain", NULL, "none", 4); return; }

	if (form_get(r->query, strlen(r->query), "current", fn, sizeof fn)) {
		sb_t o = { 0 };
		fn[0] = 0;
		if (http_get(mh, 7125, "/printer/objects/query?print_stats=filename", &o, 16384, NULL, 0) == 200 && o.p)
			json_str_in(o.p, o.p + o.len, "filename", fn, sizeof fn);
		free(o.p);
	} else {
		peer_t *pp = req_peer(r);
		int ok = pp ? pp->role >= ROLE_OPERATOR : (strncmp(r->ip, NET_PFX, strlen(NET_PFX)) && logged_in(r));
		form_get(r->query, strlen(r->query), "file", fn, sizeof fn);
		if (!ok || !fn[0] || !in_history(mh, fn)) { respond(fd, 404, "text/plain", NULL, "none", 4); return; }
	}
	if (!fn[0] || strstr(fn, "..")) { respond(fd, 404, "text/plain", NULL, "none", 4); return; }

	url_enc(fn, enc, sizeof enc);
	snprintf(path, sizeof path, "/server/files/metadata?filename=%s", enc);
	sb_t m = { 0 };
	if (http_get(mh, 7125, path, &m, 256 * 1024, NULL, 0) == 200 && m.p) {
		/* biggest thumbnail up to 400 px: each entry has "width" and "relative_path" */
		const char *p = m.p, *end = m.p + m.len;
		while ((p = json_key(p, end, "relative_path"))) {
			json_str_in(p, end, "relative_path", rel, sizeof rel);
			int w = 0;
			const char *k = p;
			for (int back = 0; back < 200 && k > m.p; back++, k--)
				if (!strncmp(k, "\"width\"", 7)) { const char *c = strchr(k + 7, ':'); if (c) w = atoi(c + 1); break; }
			if (w <= 400 && w > bestw) { bestw = w; cpy(best, sizeof best, rel); }
			p++;
		}
	}
	free(m.p);
	if (!best[0]) { respond(fd, 404, "text/plain", NULL, "none", 4); return; }

	/* the thumbnail path is relative to the folder of the G-code */
	char dir[256] = "", full[600], fenc[1300];
	const char *sl = strrchr(fn, '/');
	if (sl) { size_t l = sl - fn + 1; if (l < sizeof dir) { memcpy(dir, fn, l); dir[l] = 0; } }
	snprintf(full, sizeof full, "%s%s", dir, best);
	url_enc(full, fenc, sizeof fenc);
	snprintf(path, sizeof path, "/server/files/gcodes/%s", fenc);
	sb_t img = { 0 };
	int code = http_get(mh, 7125, path, &img, 1024 * 1024, ct, sizeof ct);
	if (code != 200 || !img.p) { free(img.p); respond(fd, 404, "text/plain", NULL, "none", 4); return; }
	respond(fd, 200, ct[0] ? ct : "image/png", NULL, img.p, img.len);
	free(img.p);
}

static void h_peer_role(int fd, req_t *r)
{
	char ids[16], rs[16];
	form_get(r->body, r->body_len, "id", ids, sizeof ids);
	form_get(r->body, r->body_len, "role", rs, sizeof rs);
	peer_t *p = find_peer(atoi(ids));
	if (!p) { json_msg(fd, 404, "error", "user not found"); return; }
	int role = role_from(rs);
	if (role < 0) { json_msg(fd, 400, "error", "invalid role"); return; }
	p->role = role;
	save_peers();
	apply_firewall();
	logm("peer '%s' is now %s", p->name, role_name[role]);
	json_msg(fd, 200, "ok", "role updated");
}

static void h_peer_enable(int fd, req_t *r)
{
	char ids[16], on[8];
	form_get(r->body, r->body_len, "id", ids, sizeof ids);
	form_get(r->body, r->body_len, "on", on, sizeof on);
	peer_t *p = find_peer(atoi(ids));
	if (!p) { json_msg(fd, 404, "error", "user not found"); return; }
	if (strcmp(on, "0") && strcmp(on, "1")) { json_msg(fd, 400, "error", "on or off?"); return; }
	if (set_peer_off(p, on[0] == '0') < 0) { json_msg(fd, 500, "error", last_error); return; }
	json_msg(fd, 200, "ok", on[0] == '1' ? "user enabled" : "user disabled");
}

/* the page on the touchscreen: the choice */
static void h_screen(int fd, req_t *r, int post)
{
	int code = 200;
	char *t = post ? screen_post(r->body, r->body_len, &code) : screen_get();
	respond(fd, code, "application/json", NULL, t, strlen(t));
	free(t);
}

/* ------------------------------------------- for the touchscreen (screen.h) */

int app_users(app_user *u, int max)
{
	long now = time(NULL);
	int n = 0;
	lock();
	watch();
	for (; n < npeers && n < max; n++) {
		peer_t *p = &peers[n];
		u[n].id = p->id;
		cpy(u[n].name, sizeof u[n].name, p->name);
		u[n].on = !p->off;
		u[n].live = p->live;
		u[n].ago = !p->hs ? -1 : now > p->hs ? now - p->hs : 0;
	}
	unlock();
	return n;
}

int app_vpn(char *why, size_t n)
{
	wg_device *dev = NULL;
	lock();
	int r = !cfg.enabled ? 0 : wg_get_device(&dev, IFACE) == 0 && dev ? 1 : -1;
	cpy(why, n, last_error[0] ? last_error : IFACE " is not there");
	if (dev) wg_free_device(dev);
	unlock();
	return r;
}

int app_user_set(int id, int on, char *err, size_t n)
{
	lock();
	peer_t *p = find_peer(id);
	int r = p ? set_peer_off(p, !on) : -1;
	if (r < 0) cpy(err, n, p ? last_error : "User not found");
	unlock();
	return r;
}

int app_moonraker(char *url, size_t n)
{
	const char *e = getenv("OC_MOONRAKER");         /* tests */
	if (e && *e) { cpy(url, n, e); return 0; }
	lock();
	const char *h = moon_host();
	if (h) snprintf(url, n, "http://%s:7125", h);
	unlock();
	return h ? 0 : -1;
}

void app_log(const char *text) { logm("%s", text); }

static void h_file(int fd, const char *name)
{
	char p[300];
	snprintf(p, sizeof p, "%s/%s", web_dir, name);
	FILE *f = fopen(p, "rb");
	if (!f) { respond(fd, 404, "text/plain", NULL, "page missing", 12); return; }
	sb_t b = { 0 };
	char buf[4096];
	size_t n;
	while ((n = fread(buf, 1, sizeof buf, f)) > 0) sb_add(&b, buf, n);
	fclose(f);
	respond(fd, 200, "text/html; charset=utf-8", NULL, b.p ? b.p : "", b.len);
	free(b.p);
}

static void serve(int fd, req_t *q);
static void handle(int fd, struct sockaddr_in *peer)
{
	static char buf[MAX_REQ];
	req_t r;
	memset(&r, 0, sizeof r);
	inet_ntop(AF_INET, &peer->sin_addr, r.ip, sizeof r.ip);
	if (read_request(fd, buf, &r) < 0) return;
	lock();
	serve(fd, &r);
	unlock();
}

static void serve(int fd, req_t *q)
{
	req_t r = *q;

	int get = !strcmp(r.method, "GET"), post = !strcmp(r.method, "POST");

	/* pages: VPN viewers/operators land on the live page, the rest on the management page */
	if (get && !strcmp(r.path, "/")) { h_file(fd, req_role(&r) == ROLE_ADMIN ? "index.html" : "live.html"); return; }
	if (get && (!strcmp(r.path, "/admin") || !strcmp(r.path, "/index.html"))) {
		if (req_role(&r) != ROLE_ADMIN) { respond(fd, 403, "text/plain", NULL, "forbidden", 9); return; }
		h_file(fd, "index.html");
		return;
	}
	if (get && !strcmp(r.path, "/live")) { h_file(fd, "live.html"); return; }
	if (get && !strcmp(r.path, "/api/me")) { h_me(fd, &r); return; }
	if (get && !strcmp(r.path, "/api/live")) { h_live(fd); return; }
	if (get && !strcmp(r.path, "/api/snapshot")) { h_snapshot(fd, &r); return; }
	if (get && !strcmp(r.path, "/api/thumb")) { h_thumb(fd, &r); return; }
	if (!strcmp(r.path, "/api/act") || !strcmp(r.path, "/api/history") || !strcmp(r.path, "/api/reprint")) {
		/* operators and up; from the LAN (not VPN) only with the admin login */
		int ok = req_peer(&r) ? req_role(&r) >= ROLE_OPERATOR : logged_in(&r);
		if (strncmp(r.ip, NET_PFX, strlen(NET_PFX)) == 0 && !req_peer(&r)) ok = 0;
		if (!ok) { json_msg(fd, 403, "error", "forbidden"); return; }
		if (post && !strcmp(r.path, "/api/act")) h_act(fd, &r);
		else if (get && !strcmp(r.path, "/api/history")) h_history(fd);
		else if (post && !strcmp(r.path, "/api/reprint")) h_reprint(fd, &r);
		else json_msg(fd, 404, "error", "unknown endpoint");
		return;
	}
	/* management API: never for VPN viewers/operators, even with a password */
	if (!strncmp(r.path, "/api/", 5) && req_role(&r) != ROLE_ADMIN) { json_msg(fd, 403, "error", "forbidden"); return; }
	if (get && !strcmp(r.path, "/api/whoami")) { h_whoami(fd, &r); return; }
	if (post && !strcmp(r.path, "/api/setup")) { h_setup(fd, &r); return; }
	if (post && !strcmp(r.path, "/api/login")) { h_login(fd, &r); return; }
	if (post && !strcmp(r.path, "/api/logout")) { h_logout(fd, &r); return; }

	if (strncmp(r.path, "/api/", 5)) { respond(fd, 404, "text/plain", NULL, "not found", 9); return; }
	if (!logged_in(&r)) { json_msg(fd, 401, "error", "login required"); return; }

	if (get && !strcmp(r.path, "/api/status")) h_status(fd, &r);
	else if (post && !strcmp(r.path, "/api/settings")) h_settings(fd, &r);
	else if (post && !strcmp(r.path, "/api/password")) h_password(fd, &r);
	else if (post && !strcmp(r.path, "/api/peer/add")) h_peer_add(fd, &r);
	else if (post && !strcmp(r.path, "/api/peer/del")) h_peer_del(fd, &r);
	else if (get && !strcmp(r.path, "/api/peer/conf")) h_peer_conf(fd, &r);
	else if (get && !strcmp(r.path, "/api/peer/qr")) h_peer_qr(fd, &r);
	else if (post && !strcmp(r.path, "/api/peer/role")) h_peer_role(fd, &r);
	else if (post && !strcmp(r.path, "/api/peer/enable")) h_peer_enable(fd, &r);
	else if ((get || post) && !strcmp(r.path, "/api/screen")) h_screen(fd, &r, post);
	else json_msg(fd, 404, "error", "unknown endpoint");
}

/* -------------------------------------------------------------------- main */

static void on_sig(int s) { (void)s; quit = 1; }

static void usage(const char *a)
{
	fprintf(stderr, "usage: %s [--data-dir D] [--web-dir D] [--modules-dir D] [--port N]\n", a);
	exit(2);
}

int main(int argc, char **argv)
{
	/* helper for the installer: oc-wireguard --resolve name.local -> prints the IPv4 */
	if (argc == 3 && !strcmp(argv[1], "--resolve")) {
		char ip[48];
		if (mdns_resolve(argv[2], ip, sizeof ip, 1500) != 0) return 1;
		puts(ip);
		return 0;
	}
	for (int i = 1; i < argc; i++) {
		if (i + 1 >= argc) usage(argv[0]);
		if (!strcmp(argv[i], "--data-dir")) cpy(data_dir, sizeof data_dir, argv[++i]);
		else if (!strcmp(argv[i], "--web-dir")) cpy(web_dir, sizeof web_dir, argv[++i]);
		else if (!strcmp(argv[i], "--modules-dir")) cpy(mod_dir, sizeof mod_dir, argv[++i]);
		else if (!strcmp(argv[i], "--port")) http_port = atoi(argv[++i]);
		else usage(argv[0]);
	}
	umask(022); /* the keys are written 0600, in a folder 0700 */
	mkdir(data_dir, 0700);
	signal(SIGPIPE, SIG_IGN);
	signal(SIGTERM, on_sig);
	signal(SIGINT, on_sig);

	{
		pthread_mutexattr_t at;
		pthread_mutexattr_init(&at);
		pthread_mutexattr_settype(&at, PTHREAD_MUTEX_RECURSIVE);
		pthread_mutex_init(&big, &at);
	}
	load_config();
	if (!cfg.soc_ip[0]) { /* first start: save the current LAN address as the SoC IP */
		lan_ip(cfg.soc_ip, sizeof cfg.soc_ip);
		if (cfg.soc_ip[0]) { logm("SoC IP %s", cfg.soc_ip); save_config(); }
	}
	sbc_addr(1);
	logm("v" VERSION " starting, %d users, VPN %s", npeers, cfg.enabled ? "on" : "off");
	if (apply_device() == 0 && cfg.enabled) logm("%s up, UDP %d", IFACE, cfg.port);

	int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0), one = 1;
	setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
	struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(http_port), .sin_addr.s_addr = INADDR_ANY };
	if (bind(s, (struct sockaddr *)&a, sizeof a) < 0 || listen(s, 16) < 0) {
		logm("cannot listen on %d: %s", http_port, strerror(errno));
		return 1;
	}
	logm("web page on port %d", http_port);

	struct sigaction sa = { .sa_handler = on_sig }; /* no SA_RESTART: accept() returns on signal */
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);

	watch();
	screen_start(data_dir, VERSION);

	long last_fw = mono(), last_watch = last_fw;
	while (!quit) {
		struct pollfd pf = { .fd = s, .events = POLLIN };
		int pr = poll(&pf, 1, 15000);
		lock();
		if (mono() - last_fw >= 60) { /* hooks re-checked every minute */
			last_fw = mono();
			if (cfg.enabled) check_firewall();
		}
		if (mono() - last_watch >= 14) {
			last_watch = mono();
			watch();
		}
		unlock();
		if (pr <= 0) continue;
		struct sockaddr_in pa;
		socklen_t pl = sizeof pa;
		int c = accept4(s, (struct sockaddr *)&pa, &pl, SOCK_CLOEXEC);
		if (c < 0) continue;
		struct timeval tv = { 5, 0 };
		setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
		setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
		handle(c, &pa);
		close(c);
	}
	close(s);
	/* interface and modules are left up on purpose: a restart of the
	 * daemon must not drop the VPN that the admin may be using */
	logm("stopped");
	return 0;
}
