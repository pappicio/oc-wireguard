#define _GNU_SOURCE
#include "util.h"
#include "oc_peer.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* ---------------- string builder ---------------- */

void sb_init(SB *b)
{
    b->p = NULL;
    b->n = b->cap = 0;
}

static void sb_reserve(SB *b, size_t extra)
{
    if (b->n + extra + 1 > b->cap) {
        b->cap = (b->n + extra + 1) * 2;
        b->p = realloc(b->p, b->cap);
        if (!b->p)
            abort();
    }
}

void sb_addn(SB *b, const char *s, size_t n)
{
    sb_reserve(b, n);
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = '\0';
}

void sb_add(SB *b, const char *s) { sb_addn(b, s, strlen(s)); }

void sb_addf(SB *b, const char *fmt, ...)
{
    va_list ap, ap2;
    int n;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n > 0) {
        sb_reserve(b, (size_t)n);
        vsnprintf(b->p + b->n, (size_t)n + 1, fmt, ap2);
        b->n += (size_t)n;
    }
    va_end(ap2);
    if (!b->p)
        sb_reserve(b, 0);
}

char *sb_take(SB *b)
{
    char *p = b->p;
    if (!p) {
        p = malloc(1);
        p[0] = '\0';
    }
    sb_init(b);
    return p;
}

void sb_free(SB *b)
{
    free(b->p);
    sb_init(b);
}

/* ---------------- logging ---------------- */

static char log_path[512];
static pthread_mutex_t log_mu = PTHREAD_MUTEX_INITIALIZER;

void log_open(const char *path) { snprintf(log_path, sizeof(log_path), "%s", path); }

static void log_rotate(void)
{
    char a[560], b[560];
    int k;
    for (k = 3; k >= 1; k--) {
        snprintf(a, sizeof(a), "%s.%d", log_path, k);
        if (k == 3) {
            unlink(a);
        } else {
            snprintf(b, sizeof(b), "%s.%d", log_path, k + 1);
            rename(a, b);
        }
    }
    snprintf(b, sizeof(b), "%s.1", log_path);
    rename(log_path, b);
}

void oc_log(int level, const char *fmt, ...)
{
    static const char *names[] = {"INFO", "WARNING", "ERROR"};
    char msg[1536], ts[32];
    struct timeval tv;
    struct tm tmv;
    struct stat st;
    va_list ap;
    FILE *f;

    if (!log_path[0])
        return;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    gettimeofday(&tv, NULL);
    localtime_r(&tv.tv_sec, &tmv);
    strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tmv);

    pthread_mutex_lock(&log_mu);
    if (stat(log_path, &st) == 0 && st.st_size >= 1024 * 1024)
        log_rotate();
    f = fopen(log_path, "a");
    if (f) {
        fprintf(f, "%s,%03d %s %s\n", ts, (int)(tv.tv_usec / 1000), names[level], msg);
        fclose(f);
    }
    pthread_mutex_unlock(&log_mu);
}

/* ---------------- strings ---------------- */

char *str_trim(char *s)
{
    size_t n = strlen(s), a = 0;
    while (n > 0 && isspace((unsigned char)s[n - 1]))
        s[--n] = '\0';
    while (s[a] && isspace((unsigned char)s[a]))
        a++;
    if (a)
        memmove(s, s + a, strlen(s + a) + 1);
    return s;
}

char *xstrdup(const char *s)
{
    char *d = strdup(s ? s : "");
    if (!d)
        abort();
    return d;
}

int starts_with(const char *s, const char *prefix) { return strncmp(s, prefix, strlen(prefix)) == 0; }

void str_upper(char *s)
{
    for (; *s; s++)
        *s = (char)toupper((unsigned char)*s);
}

void str_lower(char *s)
{
    for (; *s; s++)
        *s = (char)tolower((unsigned char)*s);
}

/* [A-Za-z0-9_][A-Za-z0-9_-(.)]{0,maxlen-1}; allow_dot: '.' in tail; dash_ok: '-' in tail */
int match_name(const char *s, int allow_dot, int dash_ok, size_t maxlen)
{
    size_t n = strlen(s), k;
    if (n == 0 || n > maxlen)
        return 0;
    if (!(isalnum((unsigned char)s[0]) || s[0] == '_') || (unsigned char)s[0] > 127)
        return 0;
    for (k = 1; k < n; k++) {
        unsigned char c = (unsigned char)s[k];
        if (c > 127)
            return 0;
        if (isalnum(c) || c == '_')
            continue;
        if (c == '.' && allow_dot)
            continue;
        if (c == '-' && dash_ok)
            continue;
        return 0;
    }
    return 1;
}

/* ---------------- files ---------------- */

char *read_file(const char *path, size_t *len, size_t max)
{
    FILE *f = fopen(path, "rb");
    SB b;
    char buf[4096];
    size_t r;

    if (!f)
        return NULL;
    sb_init(&b);
    while ((r = fread(buf, 1, sizeof(buf), f)) > 0) {
        if (max && b.n + r > max) {
            fclose(f);
            sb_free(&b);
            errno = EFBIG;
            return NULL;
        }
        sb_addn(&b, buf, r);
    }
    fclose(f);
    if (len)
        *len = b.n;
    return sb_take(&b);
}

int write_file_atomic(const char *path, const char *data, size_t len, mode_t mode)
{
    char tmp[1100];
    int fd;
    ssize_t w;

    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, mode);
    if (fd < 0)
        return -1;
    fchmod(fd, mode);
    while (len) {
        w = write(fd, data, len);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            close(fd);
            unlink(tmp);
            return -1;
        }
        data += w;
        len -= (size_t)w;
    }
    if (fsync(fd) < 0 || close(fd) < 0 || rename(tmp, path) < 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

int mkdir_p(const char *path, mode_t mode)
{
    char tmp[1024];
    size_t i, n = strlen(path);

    if (n == 0 || n >= sizeof(tmp))
        return -1;
    memcpy(tmp, path, n + 1);
    for (i = 1; i < n; i++) {
        if (tmp[i] == '/') {
            tmp[i] = '\0';
            mkdir(tmp, mode);
            tmp[i] = '/';
        }
    }
    return (mkdir(tmp, mode) == 0 || errno == EEXIST) ? 0 : -1;
}

/* ---------------- misc ---------------- */

void rand_hex(char *out, size_t nbytes)
{
    static const char hex[] = "0123456789abcdef";
    unsigned char buf[64];
    size_t k;
    int fd = open("/dev/urandom", O_RDONLY);

    if (nbytes > sizeof(buf))
        nbytes = sizeof(buf);
    if (fd < 0 || read(fd, buf, nbytes) != (ssize_t)nbytes) {
        for (k = 0; k < nbytes; k++)
            buf[k] = (unsigned char)(rand() ^ (int)time(NULL));
    }
    if (fd >= 0)
        close(fd);
    for (k = 0; k < nbytes; k++) {
        out[2 * k] = hex[buf[k] >> 4];
        out[2 * k + 1] = hex[buf[k] & 15];
    }
    out[2 * nbytes] = '\0';
}

int b64_decode(const char *in, unsigned char *out, size_t cap, size_t *outlen)
{
    static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t n = strlen(in), o = 0, k;
    unsigned acc = 0;
    int bits = 0, pad = 0;

    if (n % 4)
        return -1;
    for (k = 0; k < n; k++) {
        const char *p;
        if (in[k] == '=') {
            pad++;
            if (k < n - 2 || pad > 2)
                return -1;
            continue;
        }
        if (pad)
            return -1;
        p = strchr(tbl, in[k]);
        if (!p || !in[k])
            return -1;
        acc = (acc << 6) | (unsigned)(p - tbl);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (o >= cap)
                return -1;
            out[o++] = (unsigned char)((acc >> bits) & 0xFF);
        }
    }
    *outlen = o;
    return 0;
}

int const_time_eq(const char *a, const char *b)
{
    size_t la = strlen(a), lb = strlen(b), k;
    unsigned char d = (unsigned char)(la != lb);
    for (k = 0; k < la; k++)
        d |= (unsigned char)(a[k] ^ b[k < lb ? k : 0]);
    return d == 0;
}

/* ---------------- child processes ---------------- */

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int run_child(char *const argv[], const char *in, size_t inlen, char **out, size_t *outlen, char *err, size_t errsz,
              int timeout_s)
{
    int pi[2], po[2], pe[2];
    pid_t pid;
    SB ob;
    size_t inoff = 0, elen = 0;
    long long deadline = now_ms() + (long long)timeout_s * 1000;
    int status = 0, done = 0;

    if (out)
        *out = NULL;
    if (outlen)
        *outlen = 0;
    if (err && errsz)
        err[0] = '\0';
    if (pipe(pi) < 0)
        return -1;
    if (pipe(po) < 0) {
        close(pi[0]); close(pi[1]);
        return -1;
    }
    if (pipe(pe) < 0) {
        close(pi[0]); close(pi[1]); close(po[0]); close(po[1]);
        return -1;
    }

    pid = fork();
    if (pid < 0) {
        close(pi[0]); close(pi[1]); close(po[0]); close(po[1]); close(pe[0]); close(pe[1]);
        return -1;
    }
    if (pid == 0) {
        int fd;
        dup2(pi[0], 0);
        dup2(po[1], 1);
        dup2(pe[1], 2);
        for (fd = 3; fd < 256; fd++)
            close(fd);
        execv(argv[0], argv);
        _exit(127);
    }

    close(pi[0]); close(po[1]); close(pe[1]);
    fcntl(pi[1], F_SETFL, O_NONBLOCK);
    signal(SIGPIPE, SIG_IGN);
    sb_init(&ob);
    if (inlen == 0) {
        close(pi[1]);
        pi[1] = -1;
    }

    while (!done) {
        struct pollfd pf[3];
        int n = 0, ixo = -1, ixe = -1, ixi = -1;
        char buf[4096];
        long long left = deadline - now_ms();
        pid_t w;

        if (left <= 0) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            close(po[0]); close(pe[0]);
            if (pi[1] >= 0)
                close(pi[1]);
            sb_free(&ob);
            return -1;
        }
        if (po[0] >= 0) { pf[n].fd = po[0]; pf[n].events = POLLIN; ixo = n++; }
        if (pe[0] >= 0) { pf[n].fd = pe[0]; pf[n].events = POLLIN; ixe = n++; }
        if (pi[1] >= 0) { pf[n].fd = pi[1]; pf[n].events = POLLOUT; ixi = n++; }

        if (n == 0) {
            usleep(20000);
        } else {
            poll(pf, (nfds_t)n, left > 200 ? 200 : (int)left);
            if (ixi >= 0 && (pf[ixi].revents & (POLLOUT | POLLERR | POLLHUP))) {
                ssize_t wr = write(pi[1], in + inoff, inlen - inoff);
                if (wr > 0)
                    inoff += (size_t)wr;
                if (wr < 0 && errno != EAGAIN && errno != EINTR)
                    inoff = inlen;
                if (inoff >= inlen) {
                    close(pi[1]);
                    pi[1] = -1;
                }
            }
            if (ixo >= 0 && (pf[ixo].revents & (POLLIN | POLLHUP))) {
                ssize_t r = read(po[0], buf, sizeof(buf));
                if (r > 0) {
                    if (ob.n < 8 * 1024 * 1024)
                        sb_addn(&ob, buf, (size_t)r);
                } else if (r == 0 || (errno != EAGAIN && errno != EINTR)) {
                    close(po[0]);
                    po[0] = -1;
                }
            }
            if (ixe >= 0 && (pf[ixe].revents & (POLLIN | POLLHUP))) {
                ssize_t r = read(pe[0], buf, sizeof(buf));
                if (r > 0) {
                    if (err && elen + 1 < errsz) {
                        size_t take = (size_t)r < errsz - 1 - elen ? (size_t)r : errsz - 1 - elen;
                        memcpy(err + elen, buf, take);
                        elen += take;
                        err[elen] = '\0';
                    }
                } else if (r == 0 || (errno != EAGAIN && errno != EINTR)) {
                    close(pe[0]);
                    pe[0] = -1;
                }
            }
        }
        if (po[0] < 0 && pe[0] < 0) {
            waitpid(pid, &status, 0);
            done = 1;
        } else {
            w = waitpid(pid, &status, WNOHANG);
            if (w == pid) {
                /* drain whatever is left */
                int fdx[2] = {po[0], pe[0]}, q;
                for (q = 0; q < 2; q++) {
                    ssize_t r;
                    if (fdx[q] < 0)
                        continue;
                    fcntl(fdx[q], F_SETFL, O_NONBLOCK);
                    while ((r = read(fdx[q], buf, sizeof(buf))) > 0) {
                        if (q == 0)
                            sb_addn(&ob, buf, (size_t)r);
                        else if (err && elen + 1 < errsz) {
                            size_t take = (size_t)r < errsz - 1 - elen ? (size_t)r : errsz - 1 - elen;
                            memcpy(err + elen, buf, take);
                            elen += take;
                            err[elen] = '\0';
                        }
                    }
                    close(fdx[q]);
                }
                po[0] = pe[0] = -1;
                done = 1;
            }
        }
    }
    if (pi[1] >= 0)
        close(pi[1]);
    if (out) {
        if (outlen)
            *outlen = ob.n;
        *out = sb_take(&ob);
    } else {
        sb_free(&ob);
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

/* ---------------- networking ---------------- */

int local_ipv4_nets(uint32_t *addrs, uint32_t *masks, int max)
{
    struct ifaddrs *ifa, *p;
    int n = 0;

    if (getifaddrs(&ifa) != 0)
        return 0;
    for (p = ifa; p && n < max; p = p->ifa_next) {
        uint32_t a, m;
        if (!p->ifa_addr || !p->ifa_netmask || p->ifa_addr->sa_family != AF_INET || !(p->ifa_flags & IFF_UP))
            continue;
        a = ntohl(((struct sockaddr_in *)p->ifa_addr)->sin_addr.s_addr);
        m = ntohl(((struct sockaddr_in *)p->ifa_netmask)->sin_addr.s_addr);
        if ((a >> 24) == 127 || (a >> 16) == 0xA9FE) /* loopback, link-local */
            continue;
        addrs[n] = a;
        masks[n] = m;
        n++;
    }
    freeifaddrs(ifa);
    return n;
}

int first_local_ipv4(char *out, size_t outsz)
{
    uint32_t a[16], m[16];
    int n = local_ipv4_nets(a, m, 16);
    struct in_addr ia;

    if (n < 1)
        return -1;
    ia.s_addr = htonl(a[0]);
    inet_ntop(AF_INET, &ia, out, (socklen_t)outsz);
    return 0;
}

int resolve_host_ip(const char *host, char *out, size_t outsz, int *is_v6)
{
    struct in_addr a4;
    struct in6_addr a6;
    char *argv[4], *o = NULL, *save = NULL, *h, *ad, tmp[256];
    size_t ol;
    struct hostent *he;

    if (!host || !*host)
        return -1;
    if (inet_pton(AF_INET, host, &a4) == 1) {
        snprintf(out, outsz, "%s", host);
        if (is_v6) *is_v6 = 0;
        return 0;
    }
    if (inet_pton(AF_INET6, host, &a6) == 1) {
        inet_ntop(AF_INET6, &a6, out, (socklen_t)outsz); /* compressed form */
        if (is_v6) *is_v6 = 1;
        return 0;
    }
    if (strcmp(host, "localhost") == 0) {
        snprintf(out, outsz, "127.0.0.1");
        if (is_v6) *is_v6 = 0;
        return 0;
    }

    if (oc_peer_known(host, out, outsz) == 0) {
        if (is_v6) *is_v6 = 0;
        return 0;
    }

    /* The Creator libc cannot resolve .local names: ask Avahi first. */
    {
        const char *res = getenv("OC_AVAHI_RESOLVER");
        argv[0] = (char *)(res ? res : "/opt/bin/avahi-resolve-host-name");
        argv[1] = (char *)"-4";
        argv[2] = (char *)host;
        argv[3] = NULL;
        if (access(argv[0], X_OK) == 0 && run_child(argv, NULL, 0, &o, &ol, NULL, 0, 10) == 0 && o) {
            snprintf(tmp, sizeof(tmp), "%s", o);
            h = strtok_r(tmp, " \t\r\n", &save);
            ad = h ? strtok_r(NULL, " \t\r\n", &save) : NULL;
            if (ad && inet_pton(AF_INET, ad, &a4) == 1) {
                snprintf(out, outsz, "%s", ad);
                if (is_v6) *is_v6 = 0;
                free(o);
                return 0;
            }
        }
        free(o);
    }

    he = gethostbyname(host);
    if (he && he->h_addrtype == AF_INET && he->h_addr_list[0]) {
        inet_ntop(AF_INET, he->h_addr_list[0], out, (socklen_t)outsz);
        if (is_v6) *is_v6 = 0;
        return 0;
    }
    if (!strcasecmp(host, OC_NAME_SBC) && oc_peer_saved(out, outsz) == 0) {
        if (is_v6) *is_v6 = 0;
        return 0;
    }
    return -1;
}

void http_resp_free(HttpResp *r)
{
    free(r->body);
    r->body = NULL;
    r->len = 0;
}

static int tcp_connect(const char *ip, int v6, int port, int timeout_s, char *err, size_t errsz)
{
    struct sockaddr_storage ss;
    socklen_t sl;
    int fd, rc;
    struct pollfd pf;
    struct timeval tv = {timeout_s, 0};

    memset(&ss, 0, sizeof(ss));
    if (v6) {
        struct sockaddr_in6 *s6 = (struct sockaddr_in6 *)&ss;
        s6->sin6_family = AF_INET6;
        s6->sin6_port = htons((uint16_t)port);
        inet_pton(AF_INET6, ip, &s6->sin6_addr);
        sl = sizeof(*s6);
    } else {
        struct sockaddr_in *s4 = (struct sockaddr_in *)&ss;
        s4->sin_family = AF_INET;
        s4->sin_port = htons((uint16_t)port);
        inet_pton(AF_INET, ip, &s4->sin_addr);
        sl = sizeof(*s4);
    }
    fd = socket(ss.ss_family, SOCK_STREAM, 0);
    if (fd < 0) {
        snprintf(err, errsz, "socket: %s", strerror(errno));
        return -1;
    }
    fcntl(fd, F_SETFL, O_NONBLOCK);
    rc = connect(fd, (struct sockaddr *)&ss, sl);
    if (rc < 0 && errno == EINPROGRESS) {
        int soerr = 0;
        socklen_t el = sizeof(soerr);
        pf.fd = fd;
        pf.events = POLLOUT;
        if (poll(&pf, 1, timeout_s * 1000) <= 0) {
            snprintf(err, errsz, "connect timed out");
            close(fd);
            return -1;
        }
        getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &el);
        if (soerr) {
            snprintf(err, errsz, "connect: %s", strerror(soerr));
            close(fd);
            return -1;
        }
    } else if (rc < 0) {
        snprintf(err, errsz, "connect: %s", strerror(errno));
        close(fd);
        return -1;
    }
    fcntl(fd, F_SETFL, 0);
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    return fd;
}

int http_request(const char *method, const char *url, const char *headers, const char *body, size_t bodylen,
                 int timeout_s, size_t max_body, HttpResp *r)
{
    char host[256], ip[64], *path, *hp, *colon, *hdr_end;
    const char *u;
    int port = 80, v6 = 0, fd;
    SB req, resp;
    char buf[8192];
    ssize_t n;
    long long deadline = now_ms() + (long long)timeout_s * 1000;
    size_t hdr_len;

    memset(r, 0, sizeof(*r));
    if (!starts_with(url, "http://")) {
        snprintf(r->err, sizeof(r->err), "unsupported URL scheme (only http://)");
        return -1;
    }
    u = url + 7;
    {
        const char *slash = strchr(u, '/');
        size_t hl = slash ? (size_t)(slash - u) : strlen(u);
        if (hl == 0 || hl >= sizeof(host)) {
            snprintf(r->err, sizeof(r->err), "invalid URL");
            return -1;
        }
        memcpy(host, u, hl);
        host[hl] = '\0';
        path = xstrdup(slash ? slash : "/");
    }
    hp = host;
    if (host[0] == '[') {
        char *rb = strchr(host, ']');
        if (!rb) {
            free(path);
            snprintf(r->err, sizeof(r->err), "invalid URL");
            return -1;
        }
        *rb = '\0';
        hp = host + 1;
        if (rb[1] == ':')
            port = atoi(rb + 2);
    } else if ((colon = strrchr(host, ':')) != NULL) {
        *colon = '\0';
        port = atoi(colon + 1);
    }
    if (port < 1 || port > 65535) {
        free(path);
        snprintf(r->err, sizeof(r->err), "invalid port");
        return -1;
    }
    if (resolve_host_ip(hp, ip, sizeof(ip), &v6) != 0) {
        free(path);
        snprintf(r->err, sizeof(r->err), "cannot resolve %.100s", hp);
        return -1;
    }
    fd = tcp_connect(ip, v6, port, timeout_s, r->err, sizeof(r->err));
    if (fd < 0) {
        free(path);
        return -1;
    }

    sb_init(&req);
    sb_addf(&req, "%s %s HTTP/1.0\r\nHost: %s%s%s:%d\r\nConnection: close\r\n", method, path, v6 ? "[" : "", hp,
            v6 ? "]" : "", port);
    if (headers)
        sb_add(&req, headers);
    if (body)
        sb_addf(&req, "Content-Length: %zu\r\n", bodylen);
    sb_add(&req, "\r\n");
    if (body)
        sb_addn(&req, body, bodylen);
    free(path);

    {
        size_t off = 0;
        while (off < req.n) {
            n = send(fd, req.p + off, req.n - off, MSG_NOSIGNAL);
            if (n < 0) {
                if (errno == EINTR)
                    continue;
                snprintf(r->err, sizeof(r->err), "send: %s", strerror(errno));
                sb_free(&req);
                close(fd);
                return -1;
            }
            off += (size_t)n;
        }
    }
    sb_free(&req);

    sb_init(&resp);
    while (now_ms() < deadline) {
        n = recv(fd, buf, sizeof(buf), 0);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        if (resp.n < max_body + 16384)
            sb_addn(&resp, buf, (size_t)n);
        else
            break;
    }
    close(fd);

    if (resp.n < 12 || strncmp(resp.p, "HTTP/", 5) != 0) {
        snprintf(r->err, sizeof(r->err), "invalid HTTP response");
        sb_free(&resp);
        return -1;
    }
    r->status = atoi(resp.p + 9);
    hdr_end = strstr(resp.p, "\r\n\r\n");
    if (!hdr_end) {
        snprintf(r->err, sizeof(r->err), "truncated HTTP response");
        sb_free(&resp);
        return -1;
    }
    hdr_len = (size_t)(hdr_end - resp.p) + 4;
    {
        char *h = resp.p, *line;
        char saved = *hdr_end;
        *hdr_end = '\0';
        for (line = strstr(h, "\r\n"); line; line = strstr(line + 2, "\r\n")) {
            if (strncasecmp(line + 2, "content-type:", 13) == 0) {
                const char *v = line + 2 + 13;
                size_t k = 0;
                while (*v == ' ')
                    v++;
                while (v[k] && v[k] != '\r' && k < sizeof(r->ctype) - 1) {
                    r->ctype[k] = v[k];
                    k++;
                }
                r->ctype[k] = '\0';
                break;
            }
        }
        *hdr_end = saved;
    }
    r->len = resp.n - hdr_len;
    if (r->len > max_body)
        r->len = max_body + 1; /* tells the caller it was truncated/too big */
    r->body = malloc(r->len + 1);
    if (!r->body)
        abort();
    memcpy(r->body, resp.p + hdr_len, r->len);
    r->body[r->len] = '\0';
    sb_free(&resp);
    return 0;
}
