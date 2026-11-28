#include "json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------- writer */

void jw_init(jw *w)
{
    memset(w, 0, sizeof(*w));
    w->first[0] = 1;
}

void jw_free(jw *w)
{
    free(w->buf);
    memset(w, 0, sizeof(*w));
}

void jw_raw(jw *w, const char *s, size_t n)
{
    if (w->err) return;
    if (w->len + n + 1 > w->cap) {
        size_t nc = w->cap ? w->cap : 1024;
        char *nb;
        while (nc < w->len + n + 1) nc *= 2;
        if (!(nb = realloc(w->buf, nc))) { w->err = 1; return; }
        w->buf = nb;
        w->cap = nc;
    }
    memcpy(w->buf + w->len, s, n);
    w->len += n;
    w->buf[w->len] = 0;
}

static void lit(jw *w, const char *s) { jw_raw(w, s, strlen(s)); }

/* Before a value (or key): a comma unless it's the first at this level. */
static void sep(jw *w)
{
    if (!w->first[w->depth]) lit(w, ",");
    w->first[w->depth] = 0;
}

static void jopen(jw *w, const char *c)
{
    sep(w);
    lit(w, c);
    if (w->depth < 31) w->depth++;
    w->first[w->depth] = 1;
}

static void close_(jw *w, const char *c)
{
    if (w->depth > 0) w->depth--;
    lit(w, c);
}

void jw_obj(jw *w) { jopen(w, "{"); }
void jw_arr(jw *w) { jopen(w, "["); }
void jw_end_obj(jw *w) { close_(w, "}"); }
void jw_end_arr(jw *w) { close_(w, "]"); }

static void quoted(jw *w, const char *s)
{
    lit(w, "\"");
    for (; s && *s; s++) {
        unsigned char c = (unsigned char)*s;
        char e[8];
        if (c == '"') lit(w, "\\\"");
        else if (c == '\\') lit(w, "\\\\");
        else if (c == '\n') lit(w, "\\n");
        else if (c == '\r') lit(w, "\\r");
        else if (c == '\t') lit(w, "\\t");
        else if (c < 0x20 || c == '<') { /* '<': safe to drop into HTML */
            snprintf(e, sizeof(e), "\\u%04x", c);
            lit(w, e);
        } else jw_raw(w, (const char *)&c, 1);
    }
    lit(w, "\"");
}

void jw_key(jw *w, const char *k)
{
    sep(w);
    quoted(w, k);
    lit(w, ":");
    w->first[w->depth] = 1; /* the value that follows needs no comma */
}

void jw_str(jw *w, const char *s) { sep(w); quoted(w, s); }

void jw_int(jw *w, long long v)
{
    char b[32];
    sep(w);
    snprintf(b, sizeof(b), "%lld", v);
    lit(w, b);
}

void jw_bool(jw *w, int v) { sep(w); lit(w, v ? "true" : "false"); }
void jw_null(jw *w) { sep(w); lit(w, "null"); }
void jw_kstr(jw *w, const char *k, const char *s) { jw_key(w, k); jw_str(w, s); }
void jw_kint(jw *w, const char *k, long long v) { jw_key(w, k); jw_int(w, v); }
void jw_kbool(jw *w, const char *k, int v) { jw_key(w, k); jw_bool(w, v); }

/* ------------------------------------------------------------- reader */

typedef struct {
    const char *p, *end;
    jdoc *d;
    int depth;
} rd;

static void ws(rd *r)
{
    while (r->p < r->end && (*r->p == ' ' || *r->p == '\t' || *r->p == '\n' || *r->p == '\r')) r->p++;
}

static int new_node(rd *r, int type)
{
    jdoc *d = r->d;
    if (d->count == d->cap) {
        int nc = d->cap ? d->cap * 2 : 64;
        jnode *nn;
        if (nc > 100000 || !(nn = realloc(d->n, sizeof(jnode) * (size_t)nc))) return -1;
        d->n = nn;
        d->cap = nc;
    }
    memset(&d->n[d->count], 0, sizeof(jnode));
    d->n[d->count].type = type;
    d->n[d->count].child = -1;
    d->n[d->count].next = -1;
    return d->count++;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void put_utf8(char **w, unsigned cp)
{
    char *o = *w;
    if (cp < 0x80) *o++ = (char)cp;
    else if (cp < 0x800) { *o++ = (char)(0xC0 | cp >> 6); *o++ = (char)(0x80 | (cp & 63)); }
    else if (cp < 0x10000) {
        *o++ = (char)(0xE0 | cp >> 12); *o++ = (char)(0x80 | (cp >> 6 & 63)); *o++ = (char)(0x80 | (cp & 63));
    } else {
        *o++ = (char)(0xF0 | cp >> 18); *o++ = (char)(0x80 | (cp >> 12 & 63));
        *o++ = (char)(0x80 | (cp >> 6 & 63)); *o++ = (char)(0x80 | (cp & 63));
    }
    *w = o;
}

static int hex4(rd *r, unsigned *out)
{
    int i;
    unsigned v = 0;
    if (r->end - r->p < 4) return -1;
    for (i = 0; i < 4; i++) {
        int h = hexval(r->p[i]);
        if (h < 0) return -1;
        v = v << 4 | (unsigned)h;
    }
    r->p += 4;
    *out = v;
    return 0;
}

/* Reads a "string" (r->p at the opening quote) into a malloc'd copy. */
static char *read_str(rd *r)
{
    const char *s = ++r->p;
    char *out, *w;
    while (r->p < r->end && *r->p != '"') {
        if (*r->p == '\\') r->p++;
        r->p++;
    }
    if (r->p >= r->end) return NULL;
    /* decoded text is never longer than the source */
    if (!(out = malloc((size_t)(r->p - s) + 1))) return NULL;
    r->p = s;
    w = out;
    while (*r->p != '"') {
        char c = *r->p++;
        if (c != '\\') { *w++ = c; continue; }
        c = *r->p++;
        switch (c) {
        case 'n': *w++ = '\n'; break;
        case 't': *w++ = '\t'; break;
        case 'r': *w++ = '\r'; break;
        case 'b': *w++ = '\b'; break;
        case 'f': *w++ = '\f'; break;
        case 'u': {
            unsigned cp, lo;
            if (hex4(r, &cp) < 0) { free(out); return NULL; }
            if (cp >= 0xD800 && cp < 0xDC00 && r->end - r->p >= 6 && r->p[0] == '\\' && r->p[1] == 'u') {
                r->p += 2;
                if (hex4(r, &lo) < 0) { free(out); return NULL; }
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
            }
            /* "\uXXXX" is 6 bytes, UTF-8 at most 4: always fits */
            put_utf8(&w, cp ? cp : ' ');
            break;
        }
        default: *w++ = c; break; /* \" \\ \/ */
        }
    }
    r->p++;
    *w = 0;
    return out;
}

static int value(rd *r);

static int container(rd *r, int type, char close)
{
    int me = new_node(r, type), last = -1;
    if (me < 0 || ++r->depth > 64) return -1;
    r->p++;
    ws(r);
    if (r->p < r->end && *r->p == close) { r->p++; r->depth--; return me; }
    for (;;) {
        char *key = NULL;
        int v;
        ws(r);
        if (type == JT_OBJ) {
            if (r->p >= r->end || *r->p != '"' || !(key = read_str(r))) return -1;
            ws(r);
            if (r->p >= r->end || *r->p != ':') { free(key); return -1; }
            r->p++;
        }
        v = value(r);
        if (v < 0) { free(key); return -1; }
        r->d->n[v].key = key;
        if (last < 0) r->d->n[me].child = v;
        else r->d->n[last].next = v;
        last = v;
        ws(r);
        if (r->p < r->end && *r->p == ',') { r->p++; continue; }
        if (r->p < r->end && *r->p == close) { r->p++; break; }
        return -1;
    }
    r->depth--;
    return me;
}

static int value(rd *r)
{
    int n;
    ws(r);
    if (r->p >= r->end) return -1;
    switch (*r->p) {
    case '{': return container(r, JT_OBJ, '}');
    case '[': return container(r, JT_ARR, ']');
    case '"': {
        char *s = read_str(r);
        if (!s || (n = new_node(r, JT_STR)) < 0) { free(s); return -1; }
        r->d->n[n].str = s;
        return n;
    }
    case 't':
        if (r->end - r->p < 4 || memcmp(r->p, "true", 4)) return -1;
        r->p += 4;
        if ((n = new_node(r, JT_BOOL)) >= 0) r->d->n[n].num = 1;
        return n;
    case 'f':
        if (r->end - r->p < 5 || memcmp(r->p, "false", 5)) return -1;
        r->p += 5;
        return new_node(r, JT_BOOL);
    case 'n':
        if (r->end - r->p < 4 || memcmp(r->p, "null", 4)) return -1;
        r->p += 4;
        return new_node(r, JT_NULL);
    default: {
        char buf[48], *e;
        size_t k = 0;
        double v;
        while (r->p + k < r->end && k < sizeof(buf) - 1 && strchr("+-0123456789.eE", r->p[k])) k++;
        if (k == 0) return -1;
        memcpy(buf, r->p, k);
        buf[k] = 0;
        v = strtod(buf, &e);
        if (*e) return -1;
        r->p += k;
        if ((n = new_node(r, JT_NUM)) >= 0) r->d->n[n].num = v;
        return n;
    }
    }
}

int json_parse(jdoc *d, const char *text, size_t len)
{
    rd r;
    memset(d, 0, sizeof(*d));
    r.p = text;
    r.end = text + len;
    r.d = d;
    r.depth = 0;
    if (value(&r) != 0) { jdoc_free(d); return -1; }
    ws(&r);
    if (r.p != r.end) { jdoc_free(d); return -1; }
    return 0;
}

void jdoc_free(jdoc *d)
{
    int i;
    for (i = 0; i < d->count; i++) {
        free(d->n[i].key);
        free(d->n[i].str);
    }
    free(d->n);
    memset(d, 0, sizeof(*d));
}

int json_get(const jdoc *d, int obj, const char *key)
{
    int c;
    if (obj < 0 || obj >= d->count || d->n[obj].type != JT_OBJ) return -1;
    for (c = d->n[obj].child; c >= 0; c = d->n[c].next)
        if (d->n[c].key && strcmp(d->n[c].key, key) == 0) return c;
    return -1;
}

const char *json_gstr(const jdoc *d, int obj, const char *key, const char *def)
{
    int n = json_get(d, obj, key);
    return n >= 0 && d->n[n].type == JT_STR ? d->n[n].str : def;
}

long long json_gint(const jdoc *d, int obj, const char *key, long long def)
{
    int n = json_get(d, obj, key);
    if (n < 0) return def;
    if (d->n[n].type == JT_NUM || d->n[n].type == JT_BOOL) return (long long)d->n[n].num;
    if (d->n[n].type == JT_STR && d->n[n].str[0]) return atoll(d->n[n].str);
    return def;
}

int json_gbool(const jdoc *d, int obj, const char *key, int def)
{
    int n = json_get(d, obj, key);
    if (n < 0) return def;
    if (d->n[n].type == JT_BOOL || d->n[n].type == JT_NUM) return d->n[n].num != 0;
    return def;
}
