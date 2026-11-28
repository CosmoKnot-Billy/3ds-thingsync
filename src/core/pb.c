#include "pb.h"

#include <stdlib.h>
#include <string.h>

pb_reader pb_reader_init(const uint8_t *data, size_t len)
{
    pb_reader r;
    r.p = data;
    r.end = data + len;
    r.err = 0;
    return r;
}

uint64_t pb_varint(pb_reader *r)
{
    uint64_t v = 0;
    int shift;
    for (shift = 0; shift < 64; shift += 7) {
        uint8_t byte;
        if (r->err || r->p >= r->end) {
            r->err = 1;
            return 0;
        }
        byte = *r->p++;
        v |= (uint64_t)(byte & 0x7f) << shift;
        if (!(byte & 0x80)) return v;
    }
    r->err = 1;
    return 0;
}

int pb_next(pb_reader *r, uint32_t *field, int *wiretype)
{
    uint64_t tag;
    if (r->err || r->p >= r->end) return 0;
    tag = pb_varint(r);
    if (r->err || (tag >> 3) == 0 || (tag >> 3) > 0x1fffffff) {
        r->err = 1;
        return 0;
    }
    *field = (uint32_t)(tag >> 3);
    *wiretype = (int)(tag & 7);
    return 1;
}

size_t pb_bytes(pb_reader *r, const uint8_t **data)
{
    uint64_t len = pb_varint(r);
    if (r->err || len > (uint64_t)(r->end - r->p)) {
        r->err = 1;
        *data = NULL;
        return 0;
    }
    *data = r->p;
    r->p += len;
    return (size_t)len;
}

pb_reader pb_sub(pb_reader *r)
{
    const uint8_t *d;
    size_t n = pb_bytes(r, &d);
    pb_reader sub = pb_reader_init(d, n);
    sub.err = r->err;
    return sub;
}

void pb_skip(pb_reader *r, int wiretype)
{
    const uint8_t *d;
    size_t n = 0;
    switch (wiretype) {
    case PB_VARINT: pb_varint(r); return;
    case PB_LEN: pb_bytes(r, &d); return;
    case PB_FIXED64: n = 8; break;
    case PB_FIXED32: n = 4; break;
    default: r->err = 1; return;
    }
    if ((size_t)(r->end - r->p) < n) r->err = 1;
    else r->p += n;
}

/* ---- writer ---- */

void pb_buf_free(pb_buf *b)
{
    free(b->buf);
    b->buf = NULL;
    b->len = b->cap = 0;
}

void pb_put_raw(pb_buf *b, const void *data, size_t len)
{
    if (b->err) return;
    if (b->len + len > b->cap) {
        size_t cap = b->cap ? b->cap : 64;
        uint8_t *nb;
        while (cap < b->len + len) cap *= 2;
        nb = realloc(b->buf, cap);
        if (!nb) {
            b->err = 1;
            return;
        }
        b->buf = nb;
        b->cap = cap;
    }
    if (len) memcpy(b->buf + b->len, data, len);
    b->len += len;
}

static void put_varint(pb_buf *b, uint64_t v)
{
    uint8_t tmp[10];
    int n = 0;
    do {
        tmp[n] = (uint8_t)(v & 0x7f);
        v >>= 7;
        if (v) tmp[n] |= 0x80;
        n++;
    } while (v);
    pb_put_raw(b, tmp, (size_t)n);
}

void pb_put_varint_field(pb_buf *b, uint32_t field, uint64_t v)
{
    if (v == 0) return; /* proto3: zero is the default and is not sent */
    put_varint(b, ((uint64_t)field << 3) | PB_VARINT);
    put_varint(b, v);
}

void pb_put_bytes_field(pb_buf *b, uint32_t field, const void *data, size_t len)
{
    put_varint(b, ((uint64_t)field << 3) | PB_LEN);
    put_varint(b, len);
    pb_put_raw(b, data, len);
}

void pb_put_string_field(pb_buf *b, uint32_t field, const char *s)
{
    if (s && *s) pb_put_bytes_field(b, field, s, strlen(s));
}

void pb_put_message_field(pb_buf *b, uint32_t field, pb_buf *sub)
{
    if (sub->err) b->err = 1;
    pb_put_bytes_field(b, field, sub->buf, sub->len);
    pb_buf_free(sub);
}
