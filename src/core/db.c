#include "db.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../platform/platform.h"
#include "st.h"
#include "tlsconn.h"
#include "util.h"

#define MAGIC "ST3DSDB1"

static void db_reset(st_db *db, const char *folder_id, const uint8_t device_id[32])
{
    db_free(db);
    snprintf(db->folder_id, sizeof(db->folder_id), "%s", folder_id);
    memcpy(db->device_id, device_id, 32);
    db->max_seq = 0;
    db->index_id = 0;
    while (db->index_id == 0) st_random(&db->index_id, sizeof(db->index_id));
}

void db_free(st_db *db)
{
    int i;
    for (i = 0; i < db->n; i++) st_file_free(db->recs[i]);
    free(db->recs);
    db->recs = NULL;
    db->n = db->cap = 0;
}

st_file *db_find(const st_db *db, const char *name)
{
    int i;
    for (i = 0; i < db->n; i++)
        if (strcmp(db->recs[i]->name, name) == 0) return db->recs[i];
    return NULL;
}

static int append(st_db *db, st_file *f)
{
    if (db->n == db->cap) {
        int cap = db->cap ? db->cap * 2 : 64;
        st_file **nr = realloc(db->recs, sizeof(*nr) * (size_t)cap);
        if (!nr) return ST_ENOMEM;
        db->recs = nr;
        db->cap = cap;
    }
    db->recs[db->n++] = f;
    return 0;
}

int db_put(st_db *db, st_file *f)
{
    int i;
    f->sequence = ++db->max_seq;
    for (i = 0; i < db->n; i++) {
        if (strcmp(db->recs[i]->name, f->name) == 0) {
            st_file_free(db->recs[i]);
            db->recs[i] = f;
            return 0;
        }
    }
    if (append(db, f) < 0) {
        st_file_free(f);
        return ST_ENOMEM;
    }
    return 0;
}

int db_load(st_db *db, const char *path, const char *folder_id,
            const uint8_t device_id[32])
{
    FILE *fp;
    long size;
    uint8_t *buf;
    pb_reader r;
    uint32_t field;
    int wt, ok_header = 0;
    char fid[256] = "";
    uint8_t did[32] = {0};

    memset(db, 0, sizeof(*db));
    fp = fopen(path, "rb");
    if (!fp) {
        /* A save interrupted between its two renames leaves only .old. */
        char old[1300];
        snprintf(old, sizeof(old), "%s.old", path);
        fp = fopen(old, "rb");
    }
    if (!fp) {
        db_reset(db, folder_id, device_id);
        return 1;
    }
    if (fseek(fp, 0, SEEK_END) != 0 || (size = ftell(fp)) < 8 || fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        st_log("index.db at %s is damaged; not touching it. Move it away to start over.\n", path);
        return ST_EIO;
    }
    buf = malloc((size_t)size);
    if (!buf || fread(buf, 1, (size_t)size, fp) != (size_t)size) {
        free(buf);
        fclose(fp);
        return ST_EIO;
    }
    fclose(fp);
    if (memcmp(buf, MAGIC, 8) != 0) {
        free(buf);
        st_log("index.db at %s is not ours; not touching it.\n", path);
        return ST_EIO;
    }

    r = pb_reader_init(buf + 8, (size_t)size - 8);
    while (pb_next(&r, &field, &wt)) {
        if (field == 1 && wt == PB_LEN) {
            pb_reader h = pb_sub(&r);
            while (pb_next(&h, &field, &wt)) {
                const uint8_t *d;
                size_t n;
                if (field == 1 && wt == PB_LEN) {
                    n = pb_bytes(&h, &d);
                    if (n < sizeof(fid)) { memcpy(fid, d, n); fid[n] = 0; }
                } else if (field == 2 && wt == PB_VARINT) db->index_id = pb_varint(&h);
                else if (field == 3 && wt == PB_VARINT) db->max_seq = (int64_t)pb_varint(&h);
                else if (field == 4 && wt == PB_LEN) {
                    n = pb_bytes(&h, &d);
                    if (n == 32) memcpy(did, d, 32);
                } else pb_skip(&h, wt);
            }
            if (h.err) r.err = 1;
            ok_header = 1;
        } else if (field == 2 && wt == PB_LEN) {
            const uint8_t *d;
            size_t n = pb_bytes(&r, &d);
            st_file *f;
            if (r.err) break;
            f = bep_dec_fileinfo(d, n);
            if (!f || append(db, f) < 0) {
                st_file_free(f);
                r.err = 1;
                break;
            }
        } else {
            pb_skip(&r, wt);
        }
    }
    free(buf);
    if (r.err || !ok_header) {
        db_free(db);
        st_log("index.db at %s is damaged; not touching it. Move it away to start over.\n", path);
        return ST_EIO;
    }
    if (strcmp(fid, folder_id) != 0 || memcmp(did, device_id, 32) != 0) {
        st_log("index.db belongs to another folder or device identity; starting fresh.\n");
        db_reset(db, folder_id, device_id);
        return 1;
    }
    snprintf(db->folder_id, sizeof(db->folder_id), "%s", folder_id);
    memcpy(db->device_id, device_id, 32);
    return 0;
}

int db_save(const st_db *db, const char *path)
{
    pb_buf b = {0}, h = {0};
    char tmp[1100];
    FILE *fp;
    int i, ok;

    pb_put_raw(&b, MAGIC, 8);
    pb_put_string_field(&h, 1, db->folder_id);
    pb_put_varint_field(&h, 2, db->index_id);
    pb_put_varint_field(&h, 3, (uint64_t)db->max_seq);
    pb_put_bytes_field(&h, 4, db->device_id, 32);
    pb_put_message_field(&b, 1, &h);
    for (i = 0; i < db->n; i++) {
        pb_buf f = {0};
        bep_enc_fileinfo(&f, db->recs[i], 1);
        pb_put_message_field(&b, 2, &f);
    }
    if (b.err) {
        pb_buf_free(&b);
        return ST_ENOMEM;
    }
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    fp = fopen(tmp, "wb");
    if (!fp) {
        pb_buf_free(&b);
        return ST_EIO;
    }
    ok = fwrite(b.buf, 1, b.len, fp) == b.len;
    ok = plat_flush_file(fp) == 0 && ok;
    ok = fclose(fp) == 0 && ok;
    pb_buf_free(&b);
    if (!ok || st_replace_file(tmp, path) != 0) {
        remove(tmp);
        st_log("Could not save %s\n", path);
        return ST_EIO;
    }
    return 0;
}
