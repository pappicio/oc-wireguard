#ifndef OC_UTIL_H
#define OC_UTIL_H
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/* string builder */
typedef struct {
    char *p;
    size_t n, cap;
} SB;
void sb_init(SB *b);
void sb_addn(SB *b, const char *s, size_t n);
void sb_add(SB *b, const char *s);
void sb_addf(SB *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
char *sb_take(SB *b); /* returns malloc'd string, resets builder */
void sb_free(SB *b);

/* logging (RotatingFileHandler-like: 1 MB x 3 backups) */
enum { L_INFO, L_WARN, L_ERR };
void log_open(const char *path);
void oc_log(int level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
#define LOGI(...) oc_log(L_INFO, __VA_ARGS__)
#define LOGW(...) oc_log(L_WARN, __VA_ARGS__)
#define LOGE(...) oc_log(L_ERR, __VA_ARGS__)

/* strings */
char *str_trim(char *s);               /* in place, returns s */
char *xstrdup(const char *s);
int starts_with(const char *s, const char *prefix);
void str_upper(char *s);
void str_lower(char *s);
int match_name(const char *s, int allow_dot, int dash_ok, size_t maxlen); /* [A-Za-z0-9_][A-Za-z0-9_.-]{0,max-1} variants */

/* files */
char *read_file(const char *path, size_t *len, size_t max);
int write_file_atomic(const char *path, const char *data, size_t len, mode_t mode);
int mkdir_p(const char *path, mode_t mode);

/* misc */
void rand_hex(char *out, size_t nbytes); /* out needs 2*nbytes+1 */
int b64_decode(const char *in, unsigned char *out, size_t cap, size_t *outlen); /* strict */
int const_time_eq(const char *a, const char *b);

/* network */
typedef struct {
    int status;
    char *body;
    size_t len;
    char ctype[128];
    char err[160];
} HttpResp;
/* HTTP/1.0 client, http:// only. Returns 0 if a response was received. */
int http_request(const char *method, const char *url, const char *headers, const char *body, size_t bodylen,
                 int timeout_s, size_t max_body, HttpResp *r);
void http_resp_free(HttpResp *r);
int resolve_host_ip(const char *host, char *out, size_t outsz, int *is_v6);
int local_ipv4_nets(uint32_t *addrs, uint32_t *masks, int max); /* host byte order */
int first_local_ipv4(char *out, size_t outsz);

/* run a child, feed stdin, capture stdout/stderr. Returns exit status or -1. */
int run_child(char *const argv[], const char *in, size_t inlen, char **out, size_t *outlen, char *err, size_t errsz,
              int timeout_s);

#endif
