/* Just enough JSON for the web page: a writer that builds text in a
 * growing buffer, and a reader that parses a document into a tree. */
#ifndef ST_JSON_H
#define ST_JSON_H

#include <stddef.h>

/* ---- writing ---- */
typedef struct {
    char *buf;
    size_t len, cap;
    int err;            /* out of memory: buf holds a partial result */
    int depth;
    unsigned char first[32]; /* per level: no comma needed yet */
} jw;

void jw_init(jw *w);
void jw_free(jw *w);
void jw_obj(jw *w);              /* { */
void jw_arr(jw *w);              /* [ */
void jw_end_obj(jw *w);          /* } */
void jw_end_arr(jw *w);          /* ] */
void jw_key(jw *w, const char *k);
void jw_str(jw *w, const char *s);
void jw_int(jw *w, long long v);
void jw_bool(jw *w, int v);
void jw_null(jw *w);
/* key + value in one go */
void jw_kstr(jw *w, const char *k, const char *s);
void jw_kint(jw *w, const char *k, long long v);
void jw_kbool(jw *w, const char *k, int v);
/* Appends raw text (no comma handling). */
void jw_raw(jw *w, const char *s, size_t n);

/* ---- reading ---- */
enum { JT_NULL, JT_BOOL, JT_NUM, JT_STR, JT_ARR, JT_OBJ };

typedef struct {
    int type;
    char *key;       /* inside an object: this member's key */
    char *str;       /* JT_STR */
    double num;      /* JT_NUM, JT_BOOL (0/1) */
    int child;       /* first child (JT_ARR/JT_OBJ), -1 if none */
    int next;        /* next sibling, -1 if none */
} jnode;

typedef struct {
    jnode *n;
    int count, cap;
} jdoc;

/* Parses text. Returns 0 (root is node 0) or -1. Free with jdoc_free. */
int json_parse(jdoc *d, const char *text, size_t len);
void jdoc_free(jdoc *d);

/* Member of object node obj by key, or -1. */
int json_get(const jdoc *d, int obj, const char *key);
/* Helpers that fall back to def when missing or of the wrong type. */
const char *json_gstr(const jdoc *d, int obj, const char *key, const char *def);
long long json_gint(const jdoc *d, int obj, const char *key, long long def);
int json_gbool(const jdoc *d, int obj, const char *key, int def);

#endif
