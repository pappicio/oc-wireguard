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
#include <time.h>
#include <unistd.h>

#include "wireguard.h"
#include "qrcodegen.h"
#include "sha256.h"

#define VERSION   "0.3.8"
#define IFACE     "wg0"
#define NET_PFX   "10.8.0."   /* phase 1: fixed /24 */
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
} peer_t;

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

static void ip_forward_on(void);

/* ------------------------------------------------------------------ utils */

static void logm(const char *fmt, ...)
{
	va_list ap;
	time_t t = time(NULL);
	char ts[32];
	strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", localtime(&t));
	fprintf(stderr, "[oc-wireguard %s] ", ts);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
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
		sb_printf(&b, "%d|%s|%s|%s|%ld\n", peers[i].id, peers[i].name,
			  peers[i].pub, peers[i].priv, peers[i].created);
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
		char *fld[5];
		int n = 0;
		char *s = line, *t;
		while (n < 5 && (t = strsep(&s, "|"))) fld[n++] = t;
		if (n < 5) continue;
		peer_t *pe = &peers[npeers];
		pe->id = atoi(fld[0]);
		if (pe->id < 2 || pe->id > 254) continue;
		cpy(pe->name, sizeof pe->name, fld[1]);
		cpy(pe->pub, sizeof pe->pub, fld[2]);
		cpy(pe->priv, sizeof pe->priv, fld[3]);
		pe->created = atol(fld[4]);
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
	last_error[0] = 0;
	return 0;
}


/* ------------------------------------------------------------------ mDNS */

/* One-shot mDNS "legacy unicast" A query (RFC 6762 6.7): sent from an
 * ephemeral port to 224.0.0.251:5353, responders answer straight to us. */
static int mdns_resolve(const char *name, char *out, size_t outn, int timeout_ms)
{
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

/* IP of the SBC. The setting is a static IP; while it is empty we try
 * opencreatorsbc.local every 30 s and, when it answers, save its IP as the setting. */
#define SBC_MDNS_NAME "opencreatorsbc.local"
static void save_config(void);
static const char *sbc_addr(int force)
{
	time_t now = time(NULL);
	struct in_addr tmp;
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

static void h_static(int fd)
{
	char p[300];
	snprintf(p, sizeof p, "%s/index.html", web_dir);
	FILE *f = fopen(p, "rb");
	if (!f) { respond(fd, 404, "text/plain", NULL, "index.html missing", 18); return; }
	sb_t b = { 0 };
	char buf[4096];
	size_t n;
	while ((n = fread(buf, 1, sizeof buf, f)) > 0) sb_add(&b, buf, n);
	fclose(f);
	respond(fd, 200, "text/html; charset=utf-8", NULL, b.p ? b.p : "", b.len);
	free(b.p);
}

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

static void h_status(int fd)
{
	wg_device *dev = NULL;
	char pub[45], ep[160], lip[48];
	sb_t b = { 0 };

	if (cfg.enabled) wg_get_device(&dev, IFACE);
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
	sb_printf(&b, ",\"net\":\"" NET_PFX "0/24\",\"ram\":{\"modules\":%ld,\"daemon_kb\":%ld,\"avail_kb\":%ld},",
		  modules_bytes(), read_kb("/proc/self/status", "VmRSS:"), read_kb("/proc/meminfo", "MemAvailable:"));
	sb_add(&b, "\"peers\":[", 9);

	for (int i = 0; i < npeers; i++) {
		peer_t *p = &peers[i];
		long hs = 0;
		unsigned long long rx = 0, tx = 0;
		char epst[64] = "";
		if (dev) {
			wg_peer *wp;
			wg_key k;
			if (wg_key_from_base64(k, p->pub) == 0)
				wg_for_each_peer(dev, wp) {
					if (memcmp(wp->public_key, k, sizeof k)) continue;
					hs = (long)wp->last_handshake_time.tv_sec;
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
		sb_printf(&b, ",\"created\":%ld,\"handshake\":%ld,\"rx\":%llu,\"tx\":%llu,\"endpoint\":",
			  p->created, hs, rx, tx);
		sb_json_str(&b, epst);
		sb_add(&b, "}", 1);
	}
	sb_printf(&b, "],\"now\":%ld}", (long)time(NULL));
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
	npeers++;
	save_peers();
	apply_device();
	logm("peer '%s' added (" NET_PFX "%d)", name, id);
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

static void handle(int fd, struct sockaddr_in *peer)
{
	static char buf[MAX_REQ];
	req_t r;
	memset(&r, 0, sizeof r);
	inet_ntop(AF_INET, &peer->sin_addr, r.ip, sizeof r.ip);
	if (read_request(fd, buf, &r) < 0) return;

	int get = !strcmp(r.method, "GET"), post = !strcmp(r.method, "POST");

	if (get && (!strcmp(r.path, "/") || !strcmp(r.path, "/index.html"))) { h_static(fd); return; }
	if (get && !strcmp(r.path, "/api/whoami")) { h_whoami(fd, &r); return; }
	if (post && !strcmp(r.path, "/api/setup")) { h_setup(fd, &r); return; }
	if (post && !strcmp(r.path, "/api/login")) { h_login(fd, &r); return; }
	if (post && !strcmp(r.path, "/api/logout")) { h_logout(fd, &r); return; }

	if (strncmp(r.path, "/api/", 5)) { respond(fd, 404, "text/plain", NULL, "not found", 9); return; }
	if (!logged_in(&r)) { json_msg(fd, 401, "error", "login required"); return; }

	if (get && !strcmp(r.path, "/api/status")) h_status(fd);
	else if (post && !strcmp(r.path, "/api/settings")) h_settings(fd, &r);
	else if (post && !strcmp(r.path, "/api/password")) h_password(fd, &r);
	else if (post && !strcmp(r.path, "/api/peer/add")) h_peer_add(fd, &r);
	else if (post && !strcmp(r.path, "/api/peer/del")) h_peer_del(fd, &r);
	else if (get && !strcmp(r.path, "/api/peer/conf")) h_peer_conf(fd, &r);
	else if (get && !strcmp(r.path, "/api/peer/qr")) h_peer_qr(fd, &r);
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
	umask(077);
	mkdir(data_dir, 0700);
	signal(SIGPIPE, SIG_IGN);
	signal(SIGTERM, on_sig);
	signal(SIGINT, on_sig);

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

	while (!quit) {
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
