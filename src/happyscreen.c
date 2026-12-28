#define _GNU_SOURCE
#include "happyscreen.h"
#include "util.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#define MOST_MESSAGE (1024 * 1024)

static HsConf C;
static pthread_mutex_t M = PTHREAD_MUTEX_INITIALIZER;   /* guards what follows; the *_l functions want it held */
static Json *now;                                       /* {"rev", "on", "items"}, valid */
static char own[700], board[700], command[700], note[300];
static int placed = -1, busy, changes;                  /* the page as it was last asked for; being asked now */
static struct timespec seen;
static off_t seen_size = -1;
static ino_t seen_ino;

static void say(const char *what, const char *more)
{
    char t[400];
    snprintf(t, sizeof(t), "touchscreen: %s%.300s", what, more);
    if (C.log) C.log(t);
}

static void spawn(void *(*fn)(void *), size_t stack)
{
    pthread_t t;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, stack);
    if (pthread_create(&t, &at, fn, NULL) != 0) say("no thread: ", strerror(errno));
    pthread_attr_destroy(&at);
}

/* ------------------------------------------------------------ the choice */

/* A valid copy of the items. *wrong counts those left out. */
static Json *clean(const Json *raw, int check, int *wrong)
{
    Json *out = jarr();
    size_t k, q;
    *wrong = 0;
    if (!raw || raw->t != J_ARR) { *wrong = 1; return out; }
    for (k = 0; k < raw->len; k++) {
        const Json *x = raw->items[k];
        int ok = x->t == J_STR && x->s[0] && strlen(x->s) <= HS_ID && out->len < HS_MOST;
        for (q = 0; ok && q < out->len; q++) if (!strcmp(out->items[q]->s, x->s)) ok = 0;
        if (ok && check && !C.valid(x->s)) {
            const Json *had = jget(now, "items");        /* ticked before and gone since: harmless */
            for (ok = 0, q = 0; q < had->len; q++) if (!strcmp(had->items[q]->s, x->s)) ok = 1;
        }
        if (ok) jpush(out, jstr(x->s));
        else (*wrong)++;
    }
    return out;
}

static Json *read_choice(const char *path)
{
    size_t n;
    char err[80], *txt = read_file(path, &n, 64 * 1024);
    Json *j, *r = NULL;
    const Json *rev, *items, *on;
    int wrong;
    if (!txt) return NULL;
    j = json_parse(txt, n, err, sizeof(err));
    free(txt);
    rev = j && j->t == J_OBJ ? jget(j, "rev") : NULL;
    items = rev ? jget(j, "items") : NULL;
    if (rev && rev->t == J_INT && rev->i >= 0 && items && items->t == J_ARR) {
        on = jget(j, "on");
        r = jobj();
        jset(r, "rev", jint(rev->i));
        jset(r, "on", jbool(on && on->t == J_BOOL && on->b));
        jset(r, "items", clean(items, 0, &wrong));
    }
    json_free(j);
    return r;
}

static long long rev_of(const Json *s) { return s ? jget(s, "rev")->i : -1; }
static int is_on_l(void) { return jget(now, "on")->b; }

static void write_l(int also_board)
{
    size_t n;
    char *t = json_dump(now, -1, 1, &n);
    if (write_file_atomic(own, t, n, 0644) != 0) say("cannot write ", own);
    if (also_board) {
        char dir[700], *s;
        snprintf(dir, sizeof(dir), "%s", board);
        if ((s = strrchr(dir, '/'))) *s = '\0';
        mkdir_p(dir, 0755);
        if (write_file_atomic(board, t, n, 0644) != 0) say("cannot write ", board);
    }
    free(t);
}

/* Runs the command of the API Server, once at start and then when "on" changes. */
static void *page_thread(void *arg)
{
    (void)arg;
    for (;;) {
        char err[300] = "", said[300] = "", *out = NULL;
        size_t n = 0;
        int on;
        pthread_mutex_lock(&M);
        on = is_on_l();
        if (on == placed) {
            busy = 0;
            pthread_mutex_unlock(&M);
            return NULL;
        }
        placed = on;
        pthread_mutex_unlock(&M);
        if (access(command, X_OK) == 0) {
            char *argv[] = {command, "--own", on ? "install" : "remove", (char *)C.page, NULL};
            run_child(argv, "", 0, &out, &n, err, sizeof(err), 30);
            snprintf(said, sizeof(said), "%.290s", out && n ? out : err);
            str_trim(said);
        }
        free(out);
        if (on && (!said[0] || !strcmp(said, "bad request"))) snprintf(said, sizeof(said), "Update api-server on the printer.");
        if (said[0]) say("", said);
        pthread_mutex_lock(&M);
        snprintf(note, sizeof(note), "%s", said);
        pthread_mutex_unlock(&M);
    }
}

static void page_l(void)
{
    if (busy || is_on_l() == placed) return;
    busy = 1;
    spawn(page_thread, 128 * 1024);
}

/* The board against the copy here. */
static void sync_l(void)
{
    struct stat st;
    Json *there;
    int same = stat(board, &st) == 0;
    if (!same && rev_of(now) > 0) {
        write_l(1);
        same = stat(board, &st) == 0;
    }
    if (same && !(st.st_size == seen_size && st.st_ino == seen_ino && st.st_mtim.tv_sec == seen.tv_sec && st.st_mtim.tv_nsec == seen.tv_nsec)) {
        there = read_choice(board);
        if (rev_of(there) > rev_of(now)) {
            json_free(now);
            now = there;
            write_l(0);
        } else {
            long long rev = rev_of(there);
            json_free(there);
            if (rev < rev_of(now) && rev_of(now) > 0) {
                write_l(1);
                stat(board, &st);
            }
        }
        seen = st.st_mtim;
        seen_size = st.st_size;
        seen_ino = st.st_ino;
    }
    page_l();
}

static Json *shown_l(void)
{
    Json *r = json_dup(now);
    jset(r, "note", jstr(note));
    return r;
}

Json *hs_shown(void)
{
    Json *r;
    pthread_mutex_lock(&M);
    sync_l();
    r = shown_l();
    pthread_mutex_unlock(&M);
    return r;
}

Json *hs_set(const Json *data, char *err, size_t esz)
{
    const Json *on = jget(data, "on"), *raw = jget(data, "items");
    Json *items = NULL, *r;
    int wrong = 0;
    if ((!on && !raw) || (on && on->t != J_BOOL)) { snprintf(err, esz, "'items' or 'on' expected"); return NULL; }
    pthread_mutex_lock(&M);
    sync_l();
    if (raw) items = clean(raw, 1, &wrong);
    if (wrong) {
        pthread_mutex_unlock(&M);
        json_free(items);
        snprintf(err, esz, "at most %d known items, each one once", HS_MOST);
        return NULL;
    }
    jset(now, "rev", jint(rev_of(now) + 1));
    if (on) jset(now, "on", jbool(on->b));
    if (items) jset(now, "items", items);
    write_l(1);
    seen_size = -1;
    page_l();
    r = shown_l();
    pthread_mutex_unlock(&M);
    return r;
}

Json *hs_items(void)
{
    Json *r;
    pthread_mutex_lock(&M);
    sync_l();
    r = json_dup(jget(now, "items"));
    pthread_mutex_unlock(&M);
    return r;
}

void hs_label(char *out, size_t sz)
{
    pthread_mutex_lock(&M);
    snprintf(out, sz, "%lld.%d", rev_of(now), changes);
    pthread_mutex_unlock(&M);
}

void hs_edited(void)
{
    pthread_mutex_lock(&M);
    changes++;
    pthread_mutex_unlock(&M);
}

/* ------------------------------------------------------------ the agent: a websocket to Moonraker */

typedef struct {
    int fd;
    char url[300];
    unsigned char buf[4096];
    size_t at, n;
} Ws;

/* The Moonraker to be signed up to, or "" */
static void wanted(char *url, size_t sz)
{
    int on;
    pthread_mutex_lock(&M);
    on = is_on_l();
    pthread_mutex_unlock(&M);
    url[0] = '\0';
    if (on && C.moonraker(url, sz) != 0) url[0] = '\0';
}

static int write_all(int fd, const char *p, size_t n)
{
    while (n) {
        ssize_t w = send(fd, p, n, MSG_NOSIGNAL);
        if (w < 0) { if (errno == EINTR) continue; return -1; }
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

static int ws_send(Ws *w, int opcode, const char *data, size_t n)
{
    unsigned char head[14], mask[4];
    size_t h = 2, k;
    char hex[9], *out;
    unsigned v = 0;
    int r;
    if (n > 65535) return -1;
    rand_hex(hex, 4);
    sscanf(hex, "%x", &v);
    for (k = 0; k < 4; k++) mask[k] = (unsigned char)(v >> (8 * k));
    head[0] = (unsigned char)(0x80 | opcode);
    if (n < 126) head[1] = (unsigned char)(0x80 | n);
    else {
        head[1] = 0x80 | 126;
        head[2] = (unsigned char)(n >> 8);
        head[3] = (unsigned char)n;
        h = 4;
    }
    memcpy(head + h, mask, 4);
    h += 4;
    out = malloc(h + n + 1);
    if (!out) return -1;
    memcpy(out, head, h);
    for (k = 0; k < n; k++) out[h + k] = (char)((unsigned char)data[k] ^ mask[k & 3]);
    r = write_all(w->fd, out, h + n);
    free(out);
    return r;
}

/* The next n bytes (out may be NULL: thrown away). A quiet line is asked if it is still there: after 20 seconds it is not. */
static int ws_read(Ws *w, void *out, size_t n)
{
    unsigned char *o = out;
    int quiet = 0;
    while (n) {
        size_t part;
        if (w->at == w->n) {
            char url[300];
            ssize_t r;
            struct pollfd pf = {w->fd, POLLIN, 0};
            wanted(url, sizeof(url));
            if (strcmp(url, w->url) != 0) return -1;
            if (poll(&pf, 1, 2500) == 0) {
                if (++quiet > 8) return -1;
                if (quiet % 4 == 0 && ws_send(w, 9, "", 0) != 0) return -1;
                continue;
            }
            r = recv(w->fd, w->buf, sizeof(w->buf), 0);
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) return -1;
            w->at = 0;
            w->n = (size_t)r;
            quiet = 0;
        }
        part = w->n - w->at < n ? w->n - w->at : n;
        if (o) { memcpy(o, w->buf + w->at, part); o += part; }
        w->at += part;
        n -= part;
    }
    return 0;
}

static int ws_open(Ws *w)
{
    char host[256], ip[64], *colon, *h = host, line[600];
    int port = 80, v6 = 0, k, one = 1;
    struct sockaddr_storage ss;
    socklen_t sl;
    struct timeval tv = {5, 0};
    size_t n = 0;
    SB q;
    unsigned char c;
    if (!starts_with(w->url, "http://")) return -1;
    snprintf(host, sizeof(host), "%s", w->url + 7);
    if ((colon = strchr(host, '/'))) *colon = '\0';
    if (host[0] == '[') {
        char *rb = strchr(host, ']');
        if (!rb) return -1;
        *rb = '\0';
        h = host + 1;
        if (rb[1] == ':') port = atoi(rb + 2);
    } else if ((colon = strrchr(host, ':'))) { *colon = '\0'; port = atoi(colon + 1); }
    if (port < 1 || port > 65535 || resolve_host_ip(h, ip, sizeof(ip), &v6) != 0) return -1;
    memset(&ss, 0, sizeof(ss));
    if (v6) {
        struct sockaddr_in6 *a = (struct sockaddr_in6 *)&ss;
        a->sin6_family = AF_INET6;
        a->sin6_port = htons((uint16_t)port);
        inet_pton(AF_INET6, ip, &a->sin6_addr);
        sl = sizeof(*a);
    } else {
        struct sockaddr_in *a = (struct sockaddr_in *)&ss;
        a->sin_family = AF_INET;
        a->sin_port = htons((uint16_t)port);
        inet_pton(AF_INET, ip, &a->sin_addr);
        sl = sizeof(*a);
    }
    w->fd = socket(ss.ss_family, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (w->fd < 0) return -1;
    setsockopt(w->fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));    /* for connect too */
    setsockopt(w->fd, IPPROTO_TCP, 1 /* TCP_NODELAY */, &one, sizeof(one));
    if (connect(w->fd, (struct sockaddr *)&ss, sl) != 0) return -1;
    sb_init(&q);
    sb_addf(&q, "GET /websocket HTTP/1.1\r\nHost: %s%s%s:%d\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                "Sec-WebSocket-Key: b2Mtd2xlZC1hZ2VudC0wMQ==\r\nSec-WebSocket-Version: 13\r\n\r\n", v6 ? "[" : "", h, v6 ? "]" : "", port);
    k = write_all(w->fd, q.p, q.n);
    sb_free(&q);
    if (k != 0) return -1;
    for (k = 0; k < 60; k++) {          /* the answer, line by line up to the empty one */
        n = 0;
        do {
            if (ws_read(w, &c, 1) != 0) return -1;
            if (n + 1 < sizeof(line)) line[n++] = (char)c;
        } while (c != '\n');
        line[n] = '\0';
        if (k == 0 && !strstr(line, " 101")) return -1;
        if (!strcmp(line, "\r\n")) return 0;
    }
    return -1;
}

/* One text message in *out (malloc), or -1. */
static int ws_message(Ws *w, char **out, size_t *len)
{
    char *text = NULL;
    size_t total = 0;
    for (;;) {
        unsigned char head[2], ext[8], small[126];
        unsigned long long size;
        int op, k;
        if (ws_read(w, head, 2) != 0) break;
        op = head[0] & 0x0F;
        size = head[1] & 0x7F;
        if (size > 125) {
            int bytes = size == 126 ? 2 : 8;
            if (ws_read(w, ext, (size_t)bytes) != 0) break;
            for (size = 0, k = 0; k < bytes; k++) size = size << 8 | ext[k];
        }
        if (size > MOST_MESSAGE || total + size > MOST_MESSAGE || op == 8) break;
        if (op == 0 || op == 1) {
            char *t;
            if (op == 1) total = 0;
            t = realloc(text, total + (size_t)size + 1);
            if (!t) break;
            text = t;
            if (ws_read(w, text + total, (size_t)size) != 0) break;
            total += (size_t)size;
            if (head[0] & 0x80) {
                text[total] = '\0';
                *out = text;
                *len = total;
                return 0;
            }
        } else if (op == 9 && size <= 125) {
            if (ws_read(w, small, (size_t)size) != 0 || ws_send(w, 10, (char *)small, (size_t)size) != 0) break;
        } else if (ws_read(w, NULL, (size_t)size) != 0) break;
    }
    free(text);
    return -1;
}

static int ws_json(Ws *w, Json *j)
{
    size_t n;
    char *t = json_dump(j, -1, 1, &n);
    int r = ws_send(w, 1, t, n);
    free(t);
    json_free(j);
    return r;
}

static void agent_talk(Ws *w)
{
    Json *j = jobj(), *p = jobj();
    char *text;
    size_t n;
    if (ws_open(w) != 0) { json_free(j); json_free(p); return; }
    jset(p, "client_name", jstr(C.agent));
    jset(p, "version", jstr(C.version));
    jset(p, "type", jstr("agent"));
    jset(p, "url", jstr("https://github.com/pappicio"));
    jset(j, "jsonrpc", jstr("2.0"));
    jset(j, "id", jint(1));
    jset(j, "method", jstr("server.connection.identify"));
    jset(j, "params", p);
    if (ws_json(w, j) != 0) return;
    while (ws_message(w, &text, &n) == 0) {
        const Json *id, *m, *a;
        char err[200] = "";
        int r = 0;
        if (!strstr(text, "\"id\"")) { free(text); continue; }      /* the news Moonraker sends to everybody */
        j = json_parse(text, n, err, sizeof(err));
        free(text);
        if (!j || j->t != J_OBJ) { json_free(j); return; }
        id = jget(j, "id");
        m = jget(j, "method");
        a = jget(j, "params");
        if (id && m && m->t == J_STR) {
            Json *none = jobj(), *out = jobj(), *res;
            err[0] = '\0';
            res = C.answer(m->s, a && a->t == J_OBJ ? a : none, err, sizeof(err));
            jset(out, "jsonrpc", jstr("2.0"));
            jset(out, "id", json_dup(id));
            if (res) jset(out, "result", res);
            else {
                Json *e = jobj();
                jset(e, "code", jint(400));
                jset(e, "message", jstr(err));
                jset(out, "error", e);
            }
            json_free(none);
            r = ws_json(w, out);
        } else if (!m && jget(j, "error")) {        /* the one before is still signed up: later */
            r = -1;
        }
        json_free(j);
        if (r != 0) return;
    }
}

static void *agent_thread(void *arg)
{
    static Ws w;
    (void)arg;
    for (;;) {
        wanted(w.url, sizeof(w.url));
        w.fd = -1;
        w.at = w.n = 0;
        if (w.url[0]) agent_talk(&w);
        if (w.fd >= 0) {
            shutdown(w.fd, SHUT_RDWR);      /* also for a child that has it open */
            close(w.fd);
        }
        sleep(w.url[0] ? 5 : 2);
    }
    return NULL;
}

void hs_start(const HsConf *conf)
{
    pthread_mutex_lock(&M);
    C = *conf;
    snprintf(own, sizeof(own), "%s/screen.json", C.data);
    snprintf(board, sizeof(board), "%s/bridge/data/%s", C.root, C.key);
    snprintf(command, sizeof(command), "%s/bridge/cmd/oc-happyscreen", C.root);
    now = read_choice(own);
    if (!now) {
        now = jobj();
        jset(now, "rev", jint(0));
        jset(now, "on", jbool(0));
        jset(now, "items", jarr());
    }
    if (!rev_of(now)) placed = 0;       /* never used: nothing to take away */
    sync_l();
    pthread_mutex_unlock(&M);
    spawn(agent_thread, 192 * 1024);
}
