/* Minimal JSON tree (parse / build / dump), Python json.dumps compatible output. */
#ifndef OC_JSON_H
#define OC_JSON_H
#include <stddef.h>

typedef enum { J_NULL, J_BOOL, J_INT, J_DBL, J_STR, J_ARR, J_OBJ } JType;

typedef struct Json Json;
struct Json {
    JType t;
    int b;
    long long i;
    double d;
    char *s;      /* J_STR */
    Json **items; /* J_ARR / J_OBJ values */
    char **keys;  /* J_OBJ */
    size_t len, cap;
};

Json *json_parse(const char *s, size_t n, char *err, size_t errsz);
void json_free(Json *j);
Json *json_dup(const Json *j);

Json *jnull(void);
Json *jbool(int v);
Json *jint(long long v);
Json *jdbl(double v);
Json *jstr(const char *s);
Json *jstrn(const char *s, size_t n);
Json *jarr(void);
Json *jobj(void);

Json *jget(const Json *obj, const char *key);
void jset(Json *obj, const char *key, Json *val); /* takes ownership */
void jpush(Json *arr, Json *val);                 /* takes ownership */
int jdel(Json *obj, const char *key);

int jtruthy(const Json *j);                  /* Python bool() */
const char *jstr_or(const Json *obj, const char *key, const char *def); /* only real strings */
int jto_int(const Json *j, long long *out);  /* Python int(): 0 ok, -1 invalid */
int jto_double(const Json *j, double *out);  /* Python float(x or 0) style: 0 ok, -1 invalid */

/* indent < 0: compact (", " / ": "), else pretty with that indent. */
char *json_dump(const Json *j, int indent, int ensure_ascii, size_t *outlen);

#endif
