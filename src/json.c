#include "json.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- construction ---------------- */

static Json *jnew(JType t)
{
    Json *j = calloc(1, sizeof(*j));
    if (!j)
        abort();
    j->t = t;
    return j;
}

Json *jnull(void) { return jnew(J_NULL); }
Json *jbool(int v) { Json *j = jnew(J_BOOL); j->b = v ? 1 : 0; return j; }
Json *jint(long long v) { Json *j = jnew(J_INT); j->i = v; return j; }
Json *jdbl(double v) { Json *j = jnew(J_DBL); j->d = v; return j; }
Json *jarr(void) { return jnew(J_ARR); }
Json *jobj(void) { return jnew(J_OBJ); }

Json *jstrn(const char *s, size_t n)
{
    Json *j = jnew(J_STR);
    j->s = malloc(n + 1);
    if (!j->s)
        abort();
    memcpy(j->s, s, n);
    j->s[n] = '\0';
    j->len = n;
    return j;
}

Json *jstr(const char *s) { return jstrn(s, strlen(s)); }

void json_free(Json *j)
{
    size_t k;
    if (!j)
        return;
    if (j->t == J_STR)
        free(j->s);
    if (j->t == J_ARR || j->t == J_OBJ) {
        for (k = 0; k < j->len; k++) {
            json_free(j->items[k]);
            if (j->t == J_OBJ)
                free(j->keys[k]);
        }
        free(j->items);
        free(j->keys);
    }
    free(j);
}

Json *json_dup(const Json *j)
{
    Json *c;
    size_t k;
    if (!j)
        return NULL;
    switch (j->t) {
    case J_NULL: return jnull();
    case J_BOOL: return jbool(j->b);
    case J_INT: return jint(j->i);
    case J_DBL: return jdbl(j->d);
    case J_STR: return jstrn(j->s, j->len);
    case J_ARR:
        c = jarr();
        for (k = 0; k < j->len; k++)
            jpush(c, json_dup(j->items[k]));
        return c;
    default:
        c = jobj();
        for (k = 0; k < j->len; k++)
            jset(c, j->keys[k], json_dup(j->items[k]));
        return c;
    }
}

static void grow(Json *j)
{
    if (j->len < j->cap)
        return;
    j->cap = j->cap ? j->cap * 2 : 4;
    j->items = realloc(j->items, j->cap * sizeof(*j->items));
    if (j->t == J_OBJ)
        j->keys = realloc(j->keys, j->cap * sizeof(*j->keys));
    if (!j->items || (j->t == J_OBJ && !j->keys))
        abort();
}

void jpush(Json *arr, Json *val)
{
    grow(arr);
    arr->items[arr->len++] = val;
}

Json *jget(const Json *obj, const char *key)
{
    size_t k;
    if (!obj || obj->t != J_OBJ)
        return NULL;
    for (k = 0; k < obj->len; k++)
        if (strcmp(obj->keys[k], key) == 0)
            return obj->items[k];
    return NULL;
}

void jset(Json *obj, const char *key, Json *val)
{
    size_t k;
    for (k = 0; k < obj->len; k++) {
        if (strcmp(obj->keys[k], key) == 0) {
            json_free(obj->items[k]);
            obj->items[k] = val;
            return;
        }
    }
    grow(obj);
    obj->keys[obj->len] = strdup(key);
    obj->items[obj->len++] = val;
}

int jdel(Json *obj, const char *key)
{
    size_t k;
    for (k = 0; k < obj->len; k++) {
        if (strcmp(obj->keys[k], key) == 0) {
            json_free(obj->items[k]);
            free(obj->keys[k]);
            memmove(obj->items + k, obj->items + k + 1, (obj->len - k - 1) * sizeof(*obj->items));
            memmove(obj->keys + k, obj->keys + k + 1, (obj->len - k - 1) * sizeof(*obj->keys));
            obj->len--;
            return 1;
        }
    }
    return 0;
}

/* ---------------- Python-like accessors ---------------- */

int jtruthy(const Json *j)
{
    if (!j)
        return 0;
    switch (j->t) {
    case J_NULL: return 0;
    case J_BOOL: return j->b;
    case J_INT: return j->i != 0;
    case J_DBL: return j->d != 0.0;
    case J_STR: return j->len > 0;
    default: return j->len > 0;
    }
}

const char *jstr_or(const Json *obj, const char *key, const char *def)
{
    Json *v = jget(obj, key);
    return (v && v->t == J_STR) ? v->s : def;
}

int jto_int(const Json *j, long long *out)
{
    char *end;
    if (!j)
        return -1;
    switch (j->t) {
    case J_INT: *out = j->i; return 0;
    case J_BOOL: *out = j->b; return 0;
    case J_DBL:
        if (isnan(j->d) || isinf(j->d))
            return -1;
        *out = (long long)j->d;
        return 0;
    case J_STR: {
        const char *p = j->s;
        while (*p == ' ' || *p == '\t' || *p == '\n')
            p++;
        if (!*p)
            return -1;
        *out = strtoll(p, &end, 10);
        while (*end == ' ' || *end == '\t' || *end == '\n')
            end++;
        return *end ? -1 : 0;
    }
    default: return -1;
    }
}

int jto_double(const Json *j, double *out)
{
    char *end;
    if (!j || j->t == J_NULL) {
        *out = 0.0;
        return 0;
    }
    switch (j->t) {
    case J_INT: *out = (double)j->i; return 0;
    case J_BOOL: *out = j->b; return 0;
    case J_DBL: *out = j->d; return 0;
    case J_STR:
        *out = strtod(j->s, &end);
        return (*j->s && !*end) ? 0 : -1;
    default: return -1;
    }
}

/* ---------------- parsing ---------------- */

struct P {
    const char *s;
    size_t n, i;
    char *err;
    size_t errsz;
};

static void perr(struct P *p, const char *msg)
{
    if (p->err && p->err[0] == '\0')
        snprintf(p->err, p->errsz, "%s at position %zu", msg, p->i);
}

static void ws(struct P *p)
{
    while (p->i < p->n && (p->s[p->i] == ' ' || p->s[p->i] == '\t' || p->s[p->i] == '\n' || p->s[p->i] == '\r'))
        p->i++;
}

static int utf8_valid(const unsigned char *s, size_t n)
{
    size_t i = 0;
    while (i < n) {
        unsigned char c = s[i];
        size_t k;
        unsigned cp;
        if (c < 0x80) { i++; continue; }
        if (c >= 0xC2 && c <= 0xDF) { k = 1; cp = c & 0x1F; }
        else if (c >= 0xE0 && c <= 0xEF) { k = 2; cp = c & 0x0F; }
        else if (c >= 0xF0 && c <= 0xF4) { k = 3; cp = c & 0x07; }
        else return 0;
        if (i + k >= n)
            return 0;
        {
            size_t m;
            for (m = 1; m <= k; m++) {
                if ((s[i + m] & 0xC0) != 0x80)
                    return 0;
                cp = (cp << 6) | (s[i + m] & 0x3F);
            }
        }
        if ((k == 2 && cp < 0x800) || (k == 3 && (cp < 0x10000 || cp > 0x10FFFF)) || (cp >= 0xD800 && cp <= 0xDFFF))
            return 0;
        i += k + 1;
    }
    return 1;
}

static void put_utf8(char *out, size_t *o, unsigned cp)
{
    if (cp < 0x80) {
        out[(*o)++] = (char)cp;
    } else if (cp < 0x800) {
        out[(*o)++] = (char)(0xC0 | (cp >> 6));
        out[(*o)++] = (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out[(*o)++] = (char)(0xE0 | (cp >> 12));
        out[(*o)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[(*o)++] = (char)(0x80 | (cp & 0x3F));
    } else {
        out[(*o)++] = (char)(0xF0 | (cp >> 18));
        out[(*o)++] = (char)(0x80 | ((cp >> 12) & 0x3F));
        out[(*o)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[(*o)++] = (char)(0x80 | (cp & 0x3F));
    }
}

static int hex4(struct P *p, unsigned *out)
{
    unsigned v = 0;
    int k;
    if (p->i + 4 > p->n)
        return -1;
    for (k = 0; k < 4; k++) {
        char c = p->s[p->i++];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
        else return -1;
    }
    *out = v;
    return 0;
}

/* p->i at opening quote. Returns malloc'd string + length. */
static char *pstring(struct P *p, size_t *len)
{
    char *out = malloc(p->n - p->i + 1);
    size_t o = 0;

    if (!out)
        abort();
    p->i++;
    while (p->i < p->n) {
        unsigned char c = (unsigned char)p->s[p->i++];
        if (c == '"') {
            out[o] = '\0';
            *len = o;
            return out;
        }
        if (c < 0x20) {
            perr(p, "Invalid control character");
            break;
        }
        if (c != '\\') {
            out[o++] = (char)c;
            continue;
        }
        if (p->i >= p->n)
            break;
        c = (unsigned char)p->s[p->i++];
        switch (c) {
        case '"': out[o++] = '"'; break;
        case '\\': out[o++] = '\\'; break;
        case '/': out[o++] = '/'; break;
        case 'b': out[o++] = '\b'; break;
        case 'f': out[o++] = '\f'; break;
        case 'n': out[o++] = '\n'; break;
        case 'r': out[o++] = '\r'; break;
        case 't': out[o++] = '\t'; break;
        case 'u': {
            unsigned cp, lo;
            if (hex4(p, &cp) != 0) {
                perr(p, "Invalid \\u escape");
                free(out);
                return NULL;
            }
            if (cp >= 0xD800 && cp <= 0xDBFF && p->i + 1 < p->n && p->s[p->i] == '\\' && p->s[p->i + 1] == 'u') {
                size_t save = p->i;
                p->i += 2;
                if (hex4(p, &lo) == 0 && lo >= 0xDC00 && lo <= 0xDFFF)
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                else
                    p->i = save;
            }
            if (cp >= 0xD800 && cp <= 0xDFFF)
                cp = 0xFFFD; /* lone surrogate */
            put_utf8(out, &o, cp);
            break;
        }
        default:
            perr(p, "Invalid escape");
            free(out);
            return NULL;
        }
    }
    perr(p, "Unterminated string");
    free(out);
    return NULL;
}

static Json *pvalue(struct P *p, int depth)
{
    char c;
    Json *j;

    if (depth > 200) {
        perr(p, "Nesting too deep");
        return NULL;
    }
    ws(p);
    if (p->i >= p->n) {
        perr(p, "Unexpected end");
        return NULL;
    }
    c = p->s[p->i];

    if (c == '"') {
        size_t len;
        char *s = pstring(p, &len);
        if (!s)
            return NULL;
        j = jnew(J_STR);
        j->s = s;
        j->len = len;
        return j;
    }
    if (c == '{') {
        p->i++;
        j = jobj();
        ws(p);
        if (p->i < p->n && p->s[p->i] == '}') {
            p->i++;
            return j;
        }
        for (;;) {
            size_t klen;
            char *key;
            Json *v;
            ws(p);
            if (p->i >= p->n || p->s[p->i] != '"') {
                perr(p, "Expected property name");
                json_free(j);
                return NULL;
            }
            key = pstring(p, &klen);
            if (!key) {
                json_free(j);
                return NULL;
            }
            ws(p);
            if (p->i >= p->n || p->s[p->i] != ':') {
                perr(p, "Expected ':'");
                free(key);
                json_free(j);
                return NULL;
            }
            p->i++;
            v = pvalue(p, depth + 1);
            if (!v) {
                free(key);
                json_free(j);
                return NULL;
            }
            jset(j, key, v);
            free(key);
            ws(p);
            if (p->i < p->n && p->s[p->i] == ',') {
                p->i++;
                continue;
            }
            if (p->i < p->n && p->s[p->i] == '}') {
                p->i++;
                return j;
            }
            perr(p, "Expected ',' or '}'");
            json_free(j);
            return NULL;
        }
    }
    if (c == '[') {
        p->i++;
        j = jarr();
        ws(p);
        if (p->i < p->n && p->s[p->i] == ']') {
            p->i++;
            return j;
        }
        for (;;) {
            Json *v = pvalue(p, depth + 1);
            if (!v) {
                json_free(j);
                return NULL;
            }
            jpush(j, v);
            ws(p);
            if (p->i < p->n && p->s[p->i] == ',') {
                p->i++;
                continue;
            }
            if (p->i < p->n && p->s[p->i] == ']') {
                p->i++;
                return j;
            }
            perr(p, "Expected ',' or ']'");
            json_free(j);
            return NULL;
        }
    }
    if (strncmp(p->s + p->i, "true", p->n - p->i < 4 ? p->n - p->i : 4) == 0 && p->n - p->i >= 4) {
        p->i += 4;
        return jbool(1);
    }
    if (p->n - p->i >= 5 && strncmp(p->s + p->i, "false", 5) == 0) {
        p->i += 5;
        return jbool(0);
    }
    if (p->n - p->i >= 4 && strncmp(p->s + p->i, "null", 4) == 0) {
        p->i += 4;
        return jnull();
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
        size_t st = p->i;
        int is_float = 0;
        char buf[64], *end;

        if (p->s[p->i] == '-')
            p->i++;
        if (p->i >= p->n || p->s[p->i] < '0' || p->s[p->i] > '9') {
            perr(p, "Invalid number");
            return NULL;
        }
        if (p->s[p->i] == '0') {
            p->i++;
        } else {
            while (p->i < p->n && p->s[p->i] >= '0' && p->s[p->i] <= '9')
                p->i++;
        }
        if (p->i < p->n && p->s[p->i] == '.') {
            is_float = 1;
            p->i++;
            if (p->i >= p->n || p->s[p->i] < '0' || p->s[p->i] > '9') {
                perr(p, "Invalid number");
                return NULL;
            }
            while (p->i < p->n && p->s[p->i] >= '0' && p->s[p->i] <= '9')
                p->i++;
        }
        if (p->i < p->n && (p->s[p->i] == 'e' || p->s[p->i] == 'E')) {
            is_float = 1;
            p->i++;
            if (p->i < p->n && (p->s[p->i] == '+' || p->s[p->i] == '-'))
                p->i++;
            if (p->i >= p->n || p->s[p->i] < '0' || p->s[p->i] > '9') {
                perr(p, "Invalid number");
                return NULL;
            }
            while (p->i < p->n && p->s[p->i] >= '0' && p->s[p->i] <= '9')
                p->i++;
        }
        if (p->i - st >= sizeof(buf)) {
            perr(p, "Number too long");
            return NULL;
        }
        memcpy(buf, p->s + st, p->i - st);
        buf[p->i - st] = '\0';
        if (!is_float) {
            long long v;
            errno = 0;
            v = strtoll(buf, &end, 10);
            if (errno == 0)
                return jint(v);
        }
        return jdbl(strtod(buf, NULL));
    }
    perr(p, "Unexpected character");
    return NULL;
}

Json *json_parse(const char *s, size_t n, char *err, size_t errsz)
{
    struct P p = {s, n, 0, err, errsz};
    Json *j;

    if (err && errsz)
        err[0] = '\0';
    if (!utf8_valid((const unsigned char *)s, n)) {
        if (err && errsz)
            snprintf(err, errsz, "Invalid UTF-8");
        return NULL;
    }
    j = pvalue(&p, 0);
    if (!j)
        return NULL;
    ws(&p);
    if (p.i != n) {
        json_free(j);
        perr(&p, "Extra data");
        return NULL;
    }
    return j;
}

/* ---------------- dumping ---------------- */

typedef struct {
    char *p;
    size_t n, cap;
} B;

static void b_add(B *b, const char *s, size_t n)
{
    if (b->n + n + 1 > b->cap) {
        b->cap = (b->n + n + 1) * 2;
        b->p = realloc(b->p, b->cap);
        if (!b->p)
            abort();
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = '\0';
}

static void b_str(B *b, const char *s) { b_add(b, s, strlen(s)); }

static void dump_string(B *b, const char *s, size_t n, int ascii)
{
    size_t i = 0;
    char tmp[16];

    b_add(b, "\"", 1);
    while (i < n) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"') { b_str(b, "\\\""); i++; }
        else if (c == '\\') { b_str(b, "\\\\"); i++; }
        else if (c == '\n') { b_str(b, "\\n"); i++; }
        else if (c == '\r') { b_str(b, "\\r"); i++; }
        else if (c == '\t') { b_str(b, "\\t"); i++; }
        else if (c == '\b') { b_str(b, "\\b"); i++; }
        else if (c == '\f') { b_str(b, "\\f"); i++; }
        else if (c < 0x20) { snprintf(tmp, sizeof(tmp), "\\u%04x", c); b_str(b, tmp); i++; }
        else if (c == 0x7f && ascii) { b_str(b, "\\u007f"); i++; }
        else if (c < 0x80 || !ascii) { b_add(b, s + i, 1); i++; }
        else {
            unsigned cp;
            size_t k, m;
            if (c >= 0xF0) { k = 3; cp = c & 0x07; }
            else if (c >= 0xE0) { k = 2; cp = c & 0x0F; }
            else { k = 1; cp = c & 0x1F; }
            for (m = 1; m <= k && i + m < n; m++)
                cp = (cp << 6) | ((unsigned char)s[i + m] & 0x3F);
            i += k + 1;
            if (cp >= 0x10000) {
                unsigned v = cp - 0x10000;
                snprintf(tmp, sizeof(tmp), "\\u%04x\\u%04x", 0xD800 + (v >> 10), 0xDC00 + (v & 0x3FF));
            } else {
                snprintf(tmp, sizeof(tmp), "\\u%04x", cp);
            }
            b_str(b, tmp);
        }
    }
    b_add(b, "\"", 1);
}

static void nl(B *b, int indent, int level)
{
    int k;
    if (indent < 0)
        return;
    b_add(b, "\n", 1);
    for (k = 0; k < indent * level; k++)
        b_add(b, " ", 1);
}

static void dump(B *b, const Json *j, int indent, int ascii, int level)
{
    char tmp[64];
    size_t k;

    switch (j->t) {
    case J_NULL: b_str(b, "null"); break;
    case J_BOOL: b_str(b, j->b ? "true" : "false"); break;
    case J_INT: snprintf(tmp, sizeof(tmp), "%lld", j->i); b_str(b, tmp); break;
    case J_DBL: {
        int prec;
        for (prec = 1; prec <= 17; prec++) {
            snprintf(tmp, sizeof(tmp), "%.*g", prec, j->d);
            if (strtod(tmp, NULL) == j->d)
                break;
        }
        if (!strpbrk(tmp, ".eEn") && !strchr(tmp, 'i'))
            strcat(tmp, ".0");
        b_str(b, tmp);
        break;
    }
    case J_STR: dump_string(b, j->s, j->len, ascii); break;
    case J_ARR:
        if (j->len == 0) { b_str(b, "[]"); break; }
        b_add(b, "[", 1);
        for (k = 0; k < j->len; k++) {
            if (k)
                b_str(b, indent < 0 ? ", " : ",");
            nl(b, indent, level + 1);
            dump(b, j->items[k], indent, ascii, level + 1);
        }
        nl(b, indent, level);
        b_add(b, "]", 1);
        break;
    case J_OBJ:
        if (j->len == 0) { b_str(b, "{}"); break; }
        b_add(b, "{", 1);
        for (k = 0; k < j->len; k++) {
            if (k)
                b_str(b, indent < 0 ? ", " : ",");
            nl(b, indent, level + 1);
            dump_string(b, j->keys[k], strlen(j->keys[k]), ascii);
            b_str(b, ": ");
            dump(b, j->items[k], indent, ascii, level + 1);
        }
        nl(b, indent, level);
        b_add(b, "}", 1);
        break;
    }
}

char *json_dump(const Json *j, int indent, int ensure_ascii, size_t *outlen)
{
    B b = {NULL, 0, 0};
    b_add(&b, "", 0);
    dump(&b, j, indent, ensure_ascii, 0);
    if (outlen)
        *outlen = b.n;
    return b.p;
}
