#include "bep.h"

#include <stdlib.h>
#include <string.h>

#include "../platform/platform.h"
#include "lz4.h"
#include "st.h"

bep_stats g_bep_stats;

static void be16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)v;
}
static uint16_t rd16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static uint32_t rd32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static void copy_str(char *dst, size_t cap, const uint8_t *src, size_t len)
{
    if (cap == 0) return;
    if (len >= cap) len = cap - 1;
    memcpy(dst, src, len);
    dst[len] = 0;
}

/* ---- Hello ---- */

int bep_send_hello(st_conn *c, const char *device_name, const char *client_name,
                   const char *client_version, int64_t now_unix)
{
    pb_buf b = {0};
    uint8_t hdr[6];
    int ret;

    pb_put_string_field(&b, 1, device_name);
    pb_put_string_field(&b, 2, client_name);
    pb_put_string_field(&b, 3, client_version);
    pb_put_varint_field(&b, 4, 1); /* one connection only */
    pb_put_varint_field(&b, 5, (uint64_t)now_unix * 1000000000ull);
    if (b.err || b.len > 32767) {
        pb_buf_free(&b);
        return ST_ENOMEM;
    }
    be32(hdr, BEP_HELLO_MAGIC);
    be16(hdr + 4, (uint16_t)b.len);
    ret = st_conn_write(c, hdr, 6);
    if (ret == ST_OK) ret = st_conn_write(c, b.buf, b.len);
    pb_buf_free(&b);
    return ret;
}

int bep_recv_hello(st_conn *c, bep_hello *out)
{
    uint8_t hdr[6], *buf;
    uint16_t len;
    pb_reader r;
    uint32_t field;
    int wt, ret;

    memset(out, 0, sizeof(*out));
    if ((ret = st_conn_read(c, hdr, 6, 0)) != ST_OK) return ret;
    if (rd32(hdr) != BEP_HELLO_MAGIC) {
        st_log("The other side doesn't speak BEP v1 (magic %08lX)\n", (unsigned long)rd32(hdr));
        return ST_EPROTO;
    }
    len = rd16(hdr + 4);
    if (len > 32767) return ST_EPROTO;
    /* On the heap: a 32 KB stack buffer overflowed the 3DS's default stack. */
    buf = malloc(len ? len : 1);
    if (!buf) return ST_ENOMEM;
    if ((ret = st_conn_read(c, buf, len, 0)) != ST_OK) {
        free(buf);
        return ret;
    }

    r = pb_reader_init(buf, len);
    while (pb_next(&r, &field, &wt)) {
        const uint8_t *d;
        size_t n;
        if (wt == PB_LEN && field >= 1 && field <= 3) {
            n = pb_bytes(&r, &d);
            if (field == 1) copy_str(out->device_name, sizeof(out->device_name), d, n);
            if (field == 2) copy_str(out->client_name, sizeof(out->client_name), d, n);
            if (field == 3) copy_str(out->client_version, sizeof(out->client_version), d, n);
        } else if (wt == PB_VARINT && field == 4) {
            out->num_connections = (int)pb_varint(&r);
        } else if (wt == PB_VARINT && field == 5) {
            out->timestamp_ns = (int64_t)pb_varint(&r);
        } else {
            pb_skip(&r, wt);
        }
    }
    free(buf);
    return r.err ? ST_EPROTO : ST_OK;
}

/* ---- framing ---- */

int bep_send(st_conn *c, int type, const pb_buf *body)
{
    pb_buf hdr = {0}, out = {0};
    uint8_t len[4];
    int ret;

    if (body->err) return ST_ENOMEM;
    pb_put_varint_field(&hdr, 1, (uint64_t)type);
    /* compression field left at 0 = none */
    be16(len, (uint16_t)hdr.len);
    pb_put_raw(&out, len, 2);
    pb_put_raw(&out, hdr.buf, hdr.len);
    be32(len, (uint32_t)body->len);
    pb_put_raw(&out, len, 4);
    pb_put_raw(&out, body->buf, body->len);
    ret = out.err || hdr.err ? ST_ENOMEM : st_conn_write(c, out.buf, out.len);
    pb_buf_free(&hdr);
    pb_buf_free(&out);
    return ret;
}

int bep_recv(st_conn *c, int *type, uint8_t **msg, size_t *len,
             size_t max_len, int may_timeout)
{
    uint8_t b4[4], hbuf[256];
    int16_t hlen;
    uint32_t mlen;
    int compression = 0, ret;
    uint8_t *raw;
    pb_reader r;
    uint32_t field;
    int wt;

    *msg = NULL;
    *len = 0;
    *type = 0;
    if ((ret = st_conn_read(c, b4, 2, may_timeout)) != ST_OK) return ret;
    hlen = (int16_t)rd16(b4);
    if (hlen < 0 || (size_t)hlen > sizeof(hbuf)) return ST_EPROTO;
    if ((ret = st_conn_read(c, hbuf, (size_t)hlen, 0)) != ST_OK) return ret;
    r = pb_reader_init(hbuf, (size_t)hlen);
    while (pb_next(&r, &field, &wt)) {
        if (wt == PB_VARINT && field == 1) *type = (int)pb_varint(&r);
        else if (wt == PB_VARINT && field == 2) compression = (int)pb_varint(&r);
        else pb_skip(&r, wt);
    }
    if (r.err) return ST_EPROTO;

    if ((ret = st_conn_read(c, b4, 4, 0)) != ST_OK) return ret;
    mlen = rd32(b4);
    if (mlen > 0x7fffffffu || mlen > max_len) {
        st_log("Message too large (%lu bytes)\n", (unsigned long)mlen);
        return ST_EPROTO;
    }
    raw = malloc(mlen ? mlen : 1);
    if (!raw) return ST_ENOMEM;
    {
        uint64_t t0 = plat_time_us();
        ret = st_conn_read(c, raw, mlen, 0);
        g_bep_stats.body_us += plat_time_us() - t0;
    }
    if (ret != ST_OK) {
        free(raw);
        return ret;
    }

    g_bep_stats.messages_in++;
    if (compression == 1) g_bep_stats.compressed_in++;
    if (compression == 0) {
        *msg = raw;
        *len = mlen;
        return ST_OK;
    }
    if (compression == 1) { /* LZ4: 4-byte uncompressed size, then a block */
        uint32_t ulen;
        uint8_t *out;
        long n;
        if (mlen < 4) { free(raw); return ST_EPROTO; }
        ulen = rd32(raw);
        if (ulen > max_len) { free(raw); return ST_EPROTO; }
        out = malloc(ulen ? ulen : 1);
        if (!out) { free(raw); return ST_ENOMEM; }
        {
            uint64_t t0 = plat_time_us();
            n = lz4_decompress_block(raw + 4, mlen - 4, out, ulen);
            g_bep_stats.lz4_us += plat_time_us() - t0;
        }
        free(raw);
        if (n < 0) {
            free(out);
            st_log("Bad LZ4 data in a message\n");
            return ST_EPROTO;
        }
        *msg = out;
        *len = (size_t)n;
        return ST_OK;
    }
    free(raw);
    st_log("Unknown message compression %d\n", compression);
    return ST_EPROTO;
}

/* ---- encoders ---- */

static void enc_device(pb_buf *folder, const uint8_t *id, const char *name,
                       int64_t max_seq, uint64_t index_id)
{
    pb_buf d = {0};
    pb_put_bytes_field(&d, 1, id, 32);
    pb_put_string_field(&d, 2, name);
    pb_put_string_field(&d, 3, "dynamic");
    /* 4 compression: 0 = metadata (Syncthing's default) */
    pb_put_string_field(&d, 5, "syncthing"); /* cert_name */
    pb_put_varint_field(&d, 6, (uint64_t)max_seq);
    pb_put_varint_field(&d, 8, index_id);
    pb_put_message_field(folder, 16, &d);
}

void bep_enc_cluster_config(pb_buf *b, const bep_cc_args *a)
{
    pb_buf f = {0};
    pb_put_string_field(&f, 1, a->folder_id);
    pb_put_string_field(&f, 2, a->folder_label);
    pb_put_varint_field(&f, 3, (uint64_t)a->folder_type);
    enc_device(&f, a->their_id, a->their_name, a->their_max_sequence, a->their_index_id);
    enc_device(&f, a->our_id, a->our_name, a->our_max_sequence, a->our_index_id);
    pb_put_message_field(b, 1, &f);
}

void bep_enc_request(pb_buf *b, int32_t id, const char *folder, const char *name,
                     int64_t offset, int32_t size, const uint8_t hash[32], int32_t block_no)
{
    pb_put_varint_field(b, 1, (uint64_t)(uint32_t)id);
    pb_put_string_field(b, 2, folder);
    pb_put_string_field(b, 3, name);
    pb_put_varint_field(b, 4, (uint64_t)offset);
    pb_put_varint_field(b, 5, (uint64_t)(uint32_t)size);
    pb_put_bytes_field(b, 6, hash, 32);
    pb_put_varint_field(b, 9, (uint64_t)(uint32_t)block_no);
}

void bep_enc_response_error(pb_buf *b, int32_t id, int code)
{
    pb_put_varint_field(b, 1, (uint64_t)(uint32_t)id);
    pb_put_varint_field(b, 3, (uint64_t)code);
}

void bep_enc_close(pb_buf *b, const char *reason)
{
    pb_put_string_field(b, 1, reason);
}

/* ---- decoders ---- */

int bep_dec_cc_folders(const uint8_t *msg, size_t len, bep_folder_cb cb, void *ctx)
{
    pb_reader r = pb_reader_init(msg, len);
    uint32_t field;
    int wt;
    while (pb_next(&r, &field, &wt)) {
        pb_reader fr;
        char id[256] = "", label[256] = "";
        if (!(field == 1 && wt == PB_LEN)) { pb_skip(&r, wt); continue; }
        fr = pb_sub(&r);
        while (pb_next(&fr, &field, &wt)) {
            const uint8_t *d;
            size_t n;
            if ((field == 1 || field == 2) && wt == PB_LEN) {
                n = pb_bytes(&fr, &d);
                copy_str(field == 1 ? id : label, 256, d, n);
            } else {
                pb_skip(&fr, wt);
            }
        }
        if (fr.err) return ST_EPROTO;
        if (id[0]) cb(id, label, ctx);
    }
    return r.err ? ST_EPROTO : ST_OK;
}

int bep_dec_cc_lookup(const uint8_t *msg, size_t len, const char *folder_id,
                      const uint8_t device_id[32], bep_cc_entry *out)
{
    pb_reader r = pb_reader_init(msg, len);
    uint32_t field;
    int wt;
    size_t fid_len = strlen(folder_id);

    memset(out, 0, sizeof(*out));
    while (pb_next(&r, &field, &wt)) {
        pb_reader fr;
        int match = 0;
        bep_cc_entry e;

        if (!(field == 1 && wt == PB_LEN)) { pb_skip(&r, wt); continue; }
        fr = pb_sub(&r);
        memset(&e, 0, sizeof(e));
        while (pb_next(&fr, &field, &wt)) {
            const uint8_t *d;
            size_t n;
            if (field == 1 && wt == PB_LEN) {
                n = pb_bytes(&fr, &d);
                match = (n == fid_len && memcmp(d, folder_id, n) == 0);
            } else if (field == 3 && wt == PB_VARINT) {
                e.folder_type = (int)pb_varint(&fr);
            } else if (field == 7 && wt == PB_VARINT) {
                e.stop_reason = (int)pb_varint(&fr);
            } else if (field == 16 && wt == PB_LEN) {
                pb_reader dr = pb_sub(&fr);
                int is_dev = 0;
                int64_t max_seq = 0;
                uint64_t index_id = 0;
                while (pb_next(&dr, &field, &wt)) {
                    if (field == 1 && wt == PB_LEN) {
                        n = pb_bytes(&dr, &d);
                        is_dev = (n == 32 && memcmp(d, device_id, 32) == 0);
                    } else if (field == 6 && wt == PB_VARINT) {
                        max_seq = (int64_t)pb_varint(&dr);
                    } else if (field == 8 && wt == PB_VARINT) {
                        index_id = pb_varint(&dr);
                    } else {
                        pb_skip(&dr, wt);
                    }
                }
                if (dr.err) fr.err = 1;
                if (is_dev) {
                    e.found_device = 1;
                    e.max_sequence = max_seq;
                    e.index_id = index_id;
                }
            } else {
                pb_skip(&fr, wt);
            }
        }
        if (fr.err) return ST_EPROTO;
        if (match) {
            e.found_folder = 1;
            *out = e;
        }
    }
    return r.err ? ST_EPROTO : ST_OK;
}

void st_file_free(st_file *f)
{
    if (!f) return;
    free(f->name);
    free(f->blocks);
    free(f->version);
    free(f);
}

static int dec_block(pb_reader *r, st_block *b)
{
    uint32_t field;
    int wt, have_hash = 0;
    memset(b, 0, sizeof(*b));
    while (pb_next(r, &field, &wt)) {
        const uint8_t *d;
        size_t n;
        if (field == 1 && wt == PB_VARINT) b->offset = (int64_t)pb_varint(r);
        else if (field == 2 && wt == PB_VARINT) b->size = (int32_t)pb_varint(r);
        else if (field == 3 && wt == PB_LEN) {
            n = pb_bytes(r, &d);
            if (n == 32) { memcpy(b->hash, d, 32); have_hash = 1; }
        } else pb_skip(r, wt);
    }
    return (!r->err && have_hash && b->offset >= 0 && b->size >= 0) ? 0 : -1;
}

static void dec_vector(pb_reader *r, st_file *f)
{
    uint32_t field;
    int wt;
    while (pb_next(r, &field, &wt)) {
        if (field == 1 && wt == PB_LEN) {
            pb_reader cr = pb_sub(r);
            st_counter c = {0, 0}, *nv;
            while (pb_next(&cr, &field, &wt)) {
                if (field == 1 && wt == PB_VARINT) c.id = pb_varint(&cr);
                else if (field == 2 && wt == PB_VARINT) c.value = pb_varint(&cr);
                else pb_skip(&cr, wt);
            }
            if (cr.err) { r->err = 1; return; }
            nv = realloc(f->version, sizeof(*nv) * (size_t)(f->nversion + 1));
            if (!nv) { r->err = 1; return; }
            f->version = nv;
            f->version[f->nversion++] = c;
        } else {
            pb_skip(r, wt);
        }
    }
}

static st_file *dec_fileinfo(pb_reader *r)
{
    st_file *f = calloc(1, sizeof(*f));
    uint32_t field;
    int wt, bad_block = 0;

    if (!f) return NULL;
    while (pb_next(r, &field, &wt)) {
        const uint8_t *d;
        size_t n;
        if (wt == PB_VARINT) {
            uint64_t v = pb_varint(r);
            switch (field) {
            case 2: f->type = (int)v; break;
            case 3: f->size = (int64_t)v; break;
            case 4: f->permissions = (uint32_t)v; break;
            case 5: f->mod_s = (int64_t)v; break;
            case 6: f->deleted = v != 0; break;
            case 7: f->invalid = v != 0; break;
            case 8: f->no_permissions = v != 0; break;
            case 10: f->sequence = (int64_t)v; break;
            case 11: f->mod_ns = (int32_t)v; break;
            case 12: f->modified_by = v; break;
            case 13: f->block_size = (int32_t)v; break;
            case ST_FIELD_LOCAL_MTIME_S: f->local_mtime_s = (int64_t)v; break;
            case ST_FIELD_LOCAL_MTIME_NS: f->local_mtime_ns = (int32_t)v; break;
            case ST_FIELD_LOCAL_SIZE: f->local_size = (int64_t)v; f->has_local_size = 1; break;
            default: break;
            }
        } else if (wt == PB_LEN && field == 1) {
            n = pb_bytes(r, &d);
            if (r->err || memchr(d, 0, n)) { r->err = 1; break; }
            free(f->name);
            f->name = malloc(n + 1);
            if (!f->name) { r->err = 1; break; }
            memcpy(f->name, d, n);
            f->name[n] = 0;
        } else if (wt == PB_LEN && (field == 18 || field == 20)) {
            n = pb_bytes(r, &d);
            if (n == 32 && field == 18) { memcpy(f->blocks_hash, d, 32); f->has_blocks_hash = 1; }
            if (n == 32 && field == 20) { memcpy(f->prev_blocks_hash, d, 32); f->has_prev_blocks_hash = 1; }
        } else if (wt == PB_LEN && field == 9) {
            pb_reader vr = pb_sub(r);
            dec_vector(&vr, f);
            if (vr.err) r->err = 1;
        } else if (wt == PB_LEN && field == 16) {
            pb_reader br = pb_sub(r);
            st_block *nb = realloc(f->blocks, sizeof(*nb) * (size_t)(f->nblocks + 1));
            if (!nb) { r->err = 1; break; }
            f->blocks = nb;
            if (dec_block(&br, &f->blocks[f->nblocks]) < 0) bad_block = 1;
            f->nblocks++;
        } else {
            pb_skip(r, wt);
        }
    }
    if (r->err || !f->name) {
        st_file_free(f);
        return NULL;
    }
    if (bad_block) f->invalid = 1; /* never download a file we can't verify */
    return f;
}

st_file *bep_dec_fileinfo(const uint8_t *data, size_t len)
{
    pb_reader r = pb_reader_init(data, len);
    return dec_fileinfo(&r);
}

st_file *st_file_dup(const st_file *f)
{
    st_file *c = malloc(sizeof(*c));
    if (!c) return NULL;
    *c = *f;
    c->name = NULL;
    c->blocks = NULL;
    c->version = NULL;
    c->name = malloc(strlen(f->name) + 1);
    if (f->nblocks) c->blocks = malloc(sizeof(st_block) * (size_t)f->nblocks);
    if (f->nversion) c->version = malloc(sizeof(st_counter) * (size_t)f->nversion);
    if (!c->name || (f->nblocks && !c->blocks) || (f->nversion && !c->version)) {
        st_file_free(c);
        return NULL;
    }
    strcpy(c->name, f->name);
    if (f->nblocks) memcpy(c->blocks, f->blocks, sizeof(st_block) * (size_t)f->nblocks);
    if (f->nversion) memcpy(c->version, f->version, sizeof(st_counter) * (size_t)f->nversion);
    return c;
}

void bep_enc_fileinfo(pb_buf *b, const st_file *f, int include_local)
{
    pb_buf v = {0};
    int i;

    pb_put_string_field(b, 1, f->name);
    pb_put_varint_field(b, 2, (uint64_t)f->type);
    pb_put_varint_field(b, 3, (uint64_t)f->size);
    pb_put_varint_field(b, 4, f->permissions);
    pb_put_varint_field(b, 5, (uint64_t)f->mod_s);
    pb_put_varint_field(b, 6, (uint64_t)f->deleted);
    pb_put_varint_field(b, 7, (uint64_t)f->invalid);
    pb_put_varint_field(b, 8, (uint64_t)f->no_permissions);
    for (i = 0; i < f->nversion; i++) {
        pb_buf c = {0};
        pb_put_varint_field(&c, 1, f->version[i].id);
        pb_put_varint_field(&c, 2, f->version[i].value);
        pb_put_message_field(&v, 1, &c);
    }
    pb_put_message_field(b, 9, &v);
    pb_put_varint_field(b, 10, (uint64_t)f->sequence);
    pb_put_varint_field(b, 11, (uint64_t)(uint32_t)f->mod_ns);
    pb_put_varint_field(b, 12, f->modified_by);
    pb_put_varint_field(b, 13, (uint64_t)(uint32_t)f->block_size);
    for (i = 0; i < f->nblocks; i++) {
        pb_buf bl = {0};
        pb_put_varint_field(&bl, 1, (uint64_t)f->blocks[i].offset);
        pb_put_varint_field(&bl, 2, (uint64_t)(uint32_t)f->blocks[i].size);
        pb_put_bytes_field(&bl, 3, f->blocks[i].hash, 32);
        pb_put_message_field(b, 16, &bl);
    }
    if (f->has_blocks_hash) pb_put_bytes_field(b, 18, f->blocks_hash, 32);
    if (f->has_prev_blocks_hash) pb_put_bytes_field(b, 20, f->prev_blocks_hash, 32);
    if (include_local) {
        pb_put_varint_field(b, ST_FIELD_LOCAL_MTIME_S, (uint64_t)f->local_mtime_s);
        pb_put_varint_field(b, ST_FIELD_LOCAL_MTIME_NS, (uint64_t)(uint32_t)f->local_mtime_ns);
        if (f->has_local_size) pb_put_varint_field(b, ST_FIELD_LOCAL_SIZE, (uint64_t)f->local_size);
    }
}

void bep_enc_index(pb_buf *b, const char *folder, st_file *const *files, int n,
                   int update, int64_t prev_sequence)
{
    int i;
    pb_put_string_field(b, 1, folder);
    for (i = 0; i < n; i++) {
        pb_buf f = {0};
        bep_enc_fileinfo(&f, files[i], 0);
        pb_put_message_field(b, 2, &f);
    }
    if (n > 0) pb_put_varint_field(b, 3, (uint64_t)files[n - 1]->sequence);
    if (update) pb_put_varint_field(b, 4, (uint64_t)prev_sequence);
}

void bep_enc_response(pb_buf *b, int32_t id, const uint8_t *data, size_t len)
{
    pb_put_varint_field(b, 1, (uint64_t)(uint32_t)id);
    pb_put_bytes_field(b, 2, data, len);
}

int bep_dec_request(const uint8_t *msg, size_t len, bep_request *out)
{
    pb_reader r = pb_reader_init(msg, len);
    uint32_t field;
    int wt;

    memset(out, 0, sizeof(*out));
    while (pb_next(&r, &field, &wt)) {
        const uint8_t *d;
        size_t n;
        if (wt == PB_VARINT) {
            uint64_t v = pb_varint(&r);
            if (field == 1) out->id = (int32_t)v;
            else if (field == 4) out->offset = (int64_t)v;
            else if (field == 5) out->size = (int32_t)v;
        } else if (wt == PB_LEN && (field == 2 || field == 3 || field == 6)) {
            n = pb_bytes(&r, &d);
            if (r.err) break;
            if (field == 2) {
                if (n >= sizeof(out->folder) || memchr(d, 0, n)) return ST_EPROTO;
                memcpy(out->folder, d, n);
                out->folder[n] = 0;
            } else if (field == 3) {
                if (n >= sizeof(out->name) || memchr(d, 0, n)) return ST_EPROTO;
                memcpy(out->name, d, n);
                out->name[n] = 0;
            } else if (n == 32) {
                memcpy(out->hash, d, 32);
                out->has_hash = 1;
            }
        } else {
            pb_skip(&r, wt);
        }
    }
    return r.err ? ST_EPROTO : ST_OK;
}

void bep_peek_index_folder(const uint8_t *msg, size_t len, char *folder, size_t folder_cap)
{
    pb_reader r = pb_reader_init(msg, len);
    uint32_t field;
    int wt;
    folder[0] = 0;
    while (pb_next(&r, &field, &wt)) {
        const uint8_t *d;
        size_t n;
        if (field == 1 && wt == PB_LEN) { n = pb_bytes(&r, &d); copy_str(folder, folder_cap, d, n); return; }
        pb_skip(&r, wt);
    }
}

int bep_dec_index(const uint8_t *msg, size_t len, char *folder, size_t folder_cap,
                  int64_t *last_sequence, int64_t *prev_sequence,
                  bep_file_cb on_file, void *ctx)
{
    pb_reader r = pb_reader_init(msg, len);
    uint32_t field;
    int wt;

    folder[0] = 0;
    *last_sequence = *prev_sequence = 0;
    /* Read the folder first: the callback needs to know it. Protobuf
     * allows any field order, so do two passes. */
    while (pb_next(&r, &field, &wt)) {
        const uint8_t *d;
        size_t n;
        if (field == 1 && wt == PB_LEN) { n = pb_bytes(&r, &d); copy_str(folder, folder_cap, d, n); }
        else if (field == 3 && wt == PB_VARINT) *last_sequence = (int64_t)pb_varint(&r);
        else if (field == 4 && wt == PB_VARINT) *prev_sequence = (int64_t)pb_varint(&r);
        else pb_skip(&r, wt);
    }
    if (r.err) return ST_EPROTO;

    r = pb_reader_init(msg, len);
    while (pb_next(&r, &field, &wt)) {
        if (field == 2 && wt == PB_LEN) {
            pb_reader fr = pb_sub(&r);
            st_file *f = dec_fileinfo(&fr);
            int ret;
            if (!f) return ST_EPROTO;
            if ((ret = on_file(f, ctx)) != ST_OK) return ret;
        } else {
            pb_skip(&r, wt);
        }
    }
    return r.err ? ST_EPROTO : ST_OK;
}

int bep_dec_response(const uint8_t *msg, size_t len, int32_t *id,
                     const uint8_t **data, size_t *data_len, int *code)
{
    pb_reader r = pb_reader_init(msg, len);
    uint32_t field;
    int wt;

    *id = 0;
    *data = NULL;
    *data_len = 0;
    *code = 0;
    while (pb_next(&r, &field, &wt)) {
        if (field == 1 && wt == PB_VARINT) *id = (int32_t)pb_varint(&r);
        else if (field == 2 && wt == PB_LEN) *data_len = pb_bytes(&r, data);
        else if (field == 3 && wt == PB_VARINT) *code = (int)pb_varint(&r);
        else pb_skip(&r, wt);
    }
    return r.err ? ST_EPROTO : ST_OK;
}

int bep_dec_request_id(const uint8_t *msg, size_t len, int32_t *id)
{
    pb_reader r = pb_reader_init(msg, len);
    uint32_t field;
    int wt;
    *id = 0;
    while (pb_next(&r, &field, &wt)) {
        if (field == 1 && wt == PB_VARINT) *id = (int32_t)pb_varint(&r);
        else pb_skip(&r, wt);
    }
    return r.err ? ST_EPROTO : ST_OK;
}

void bep_dec_close(const uint8_t *msg, size_t len, char *reason, size_t cap)
{
    pb_reader r = pb_reader_init(msg, len);
    uint32_t field;
    int wt;
    reason[0] = 0;
    while (pb_next(&r, &field, &wt)) {
        const uint8_t *d;
        size_t n;
        if (field == 1 && wt == PB_LEN) { n = pb_bytes(&r, &d); copy_str(reason, cap, d, n); }
        else pb_skip(&r, wt);
    }
}
