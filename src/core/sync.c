#include <wolfssl/wolfcrypt/settings.h>
#include <wolfssl/wolfcrypt/hash.h>

#include "sync.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "../platform/platform.h"
#include "bep.h"
#include "db.h"
#include "rules.h"
#include "scan.h"
#include "st.h"
#include "tlsconn.h"
#include "util.h"
#include "vv.h"

#define CLIENT_NAME "3ds-syncthing"
#define CLIENT_VERSION "v0.9.0-beta"
#define MAX_MESSAGE (64u << 20)
#define MAX_BLOCK (16 << 20)
#define MAX_FOLDERS 16
#define WINDOW 8                 /* block requests in flight */
#define INDEX_BATCH 500          /* files per Index message */
#define PING_EVERY_MS 60000
#define IDLE_LIMIT_MS 120000     /* silence that ends a session */
#define PEER_WAIT_IDLE_MS 60000  /* no progress from Syncthing: stop waiting */
#define PEER_WAIT_TOTAL_MS 600000

typedef struct {
    st_file *f;   /* their latest entry */
    int failed;   /* gave up on this version for this session */
} rentry;

/* Everything about one folder during a session. */
typedef struct {
    sync_folder cfg;
    st_rules rules;
    char safe_id[128];  /* folder ID usable in file names */
    st_db db;
    char db_path[600];
    int have_db;
    int shared;         /* Syncthing shares it with us */
    rentry *remote;
    int nremote, capremote;
    int have_cc;
    int64_t their_max_seq;
    int their_folder_type;
    int64_t seen_seq;
    int index_sent;
    int64_t sent_seq;   /* highest of our sequences they have */
    uint64_t last_scan_ms;
} fld;

typedef struct {
    const sync_opts *o;
    sync_result *res;
    st_identity me;
    uint64_t my_short;
    st_conn conn;
    fld *f;
    int nf;
    int got_cc;
    int32_t next_req_id;
    uint64_t last_send_ms;
    uint64_t last_progress_ms; /* last Request/Index from them */
    int dirty;                             /* their index changed: pull again */
    int ov_files, ov_files_done;           /* overall progress of downloads */
    long long ov_bytes, ov_bytes_done;
} sess;

static void fstate(sess *s, const fld *F, const char *state);

/* ---------------------------------------------------------------- utils */

static int send_msg(sess *s, int type, pb_buf *b)
{
    int ret = bep_send(&s->conn, type, b);
    pb_buf_free(b);
    s->last_send_ms = plat_time_ms();
    return ret;
}

static int safe_name(const char *name)
{
    const char *p = name;
    if (!*name || *name == '/' || strlen(name) > 900) return 0; /* (paths must never be cut short) */
    while (*p) {
        const char *slash = strchr(p, '/');
        size_t n = slash ? (size_t)(slash - p) : strlen(p);
        if (n == 0 || (n == 1 && p[0] == '.') || (n == 2 && p[0] == '.' && p[1] == '.'))
            return 0;
        if (!slash) break;
        p = slash + 1;
        if (!*p) return 0;
    }
    return 1;
}

static fld *find_folder(sess *s, const char *id)
{
    int i;
    for (i = 0; i < s->nf; i++)
        if (strcmp(s->f[i].cfg.id, id) == 0) return &s->f[i];
    return NULL;
}

/* Where a file lives on disk (usually dir/name; see rules_disk_path). */
static void local_path(const fld *F, const char *name, char *out, size_t cap)
{
    if (rules_disk_path(&F->rules, F->cfg.dir, name, out, cap) < 0)
        snprintf(out, cap, "%s/%s", F->cfg.dir, name);
}

static void stamp(char *out, size_t cap)
{
    time_t t = (time_t)plat_unix_time();
    strftime(out, cap, "%Y%m%d-%H%M%S", localtime(&t));
}

/* Splits name into prefix and extension the way Go's filepath.Ext does:
 * the extension starts at the last '.' of the last path element. */
static const char *ext_of(const char *name)
{
    const char *base = strrchr(name, '/');
    const char *dot;
    base = base ? base + 1 : name;
    dot = strrchr(base, '.');
    return dot ? dot : name + strlen(name);
}

/* ------------------------------------------------------- file versions
 * Old copies go to <state>/versions/<folder>/name~YYYYMMDD-HHMMSS.ext,
 * outside the synced folder so apps reading it never see them. What is
 * kept depends on the folder's versioning type (see sync.h). */
typedef struct {
    const char *prefix, *ext; /* "name~" and ".ext" of one file's versions */
    size_t plen, elen;
    int64_t when[256];
    char names[256][96];
    int n;
} vlist;

static int collect_version(const char *fname, const plat_stat_t *st, void *ctx)
{
    vlist *v = ctx;
    size_t n = strlen(fname);
    struct tm tm;
    const char *t;
    if (st->type != PLAT_FILE || v->n >= 256 || n >= sizeof(v->names[0])) return 0;
    if (n != v->plen + 15 + v->elen || strncmp(fname, v->prefix, v->plen) != 0 ||
        strcmp(fname + n - v->elen, v->ext) != 0)
        return 0;
    t = fname + v->plen; /* YYYYMMDD-HHMMSS */
    memset(&tm, 0, sizeof(tm));
    if (sscanf(t, "%4d%2d%2d-%2d%2d%2d", &tm.tm_year, &tm.tm_mon, &tm.tm_mday, &tm.tm_hour,
               &tm.tm_min, &tm.tm_sec) != 6)
        return 0;
    tm.tm_year -= 1900;
    tm.tm_mon -= 1;
    tm.tm_isdst = -1;
    v->when[v->n] = (int64_t)mktime(&tm);
    snprintf(v->names[v->n], sizeof(v->names[0]), "%s", fname);
    v->n++;
    return 0;
}

/* Staggered: how far apart kept versions must be at a given age. */
static int64_t stagger_gap(int64_t age)
{
    if (age < 3600) return 30;              /* first hour: one per 30 s */
    if (age < 86400) return 3600;           /* first day: one per hour */
    if (age < 30 * 86400LL) return 86400;   /* first month: one per day */
    return 7 * 86400LL;                     /* then one per week */
}

/* Thins out the versions of one file (dir holds them; base is "name.ext"). */
static void prune_versions(const fld *F, const char *dir, const char *base)
{
    const char *type = F->cfg.versioning ? F->cfg.versioning : "simple";
    int keep = F->cfg.keep > 0 ? F->cfg.keep : 5, days = F->cfg.days, i, j;
    int64_t now = plat_unix_time(), last_kept = 0;
    vlist *v = calloc(1, sizeof(*v));
    char prefix[200], path[1400];
    const char *ext = ext_of(base);
    if (!v) return;
    snprintf(prefix, sizeof(prefix), "%.*s~", (int)(ext - base), base);
    v->prefix = prefix;
    v->plen = strlen(prefix);
    v->ext = ext;
    v->elen = strlen(ext);
    plat_list_dir(dir, collect_version, v);
    /* newest first */
    for (i = 1; i < v->n; i++)
        for (j = i; j > 0 && v->when[j] > v->when[j - 1]; j--) {
            int64_t tw = v->when[j];
            char tn[96];
            v->when[j] = v->when[j - 1];
            v->when[j - 1] = tw;
            memcpy(tn, v->names[j], sizeof(tn));
            memcpy(v->names[j], v->names[j - 1], sizeof(tn));
            memcpy(v->names[j - 1], tn, sizeof(tn));
        }
    if (strcmp(type, "staggered") == 0 && days <= 0) days = 365;
    if (strcmp(type, "trashcan") == 0) keep = 1; /* the bin keeps the last copy */
    for (i = 0; i < v->n; i++) {
        int64_t age = now - v->when[i];
        int drop = days > 0 && age > (int64_t)days * 86400;
        if (strcmp(type, "staggered") == 0) {
            if (i > 0 && last_kept - v->when[i] < stagger_gap(age)) drop = 1;
            if (!drop) last_kept = v->when[i];
        } else if (i >= keep) {
            drop = 1;
        }
        if (drop) {
            snprintf(path, sizeof(path), "%s/%s", dir, v->names[i]);
            remove(path);
        }
    }
    free(v);
}

/* always_keep: keep a copy even with versioning "none" (for files the app
 * moves aside itself, not ones Syncthing replaced). */
static int backup(sess *s, fld *F, const char *path, const char *name, int always_keep)
{
    char dst[1300], st[32], *slash;
    const char *ext = ext_of(name);
    if (!always_keep && F->cfg.versioning && strcmp(F->cfg.versioning, "none") == 0) {
        if (remove(path) < 0) {
            st_log("  ! could not remove the old %s (%s); leaving it alone\n", name, strerror(errno));
            return -1;
        }
        return 0;
    }
    stamp(st, sizeof(st));
    snprintf(dst, sizeof(dst), "%s/versions/%s/%.*s~%s%s", s->o->state_dir, F->safe_id,
             (int)(ext - name), name, st, ext);
    if (st_make_dirs(dst, 0) < 0 || rename(path, dst) < 0) {
        st_log("  ! could not keep a copy of %s (%s); leaving it alone\n", name, strerror(errno));
        return -1;
    }
    slash = strrchr(dst, '/');
    *slash = 0;
    {
        const char *b = strrchr(name, '/');
        prune_versions(F, dst, b ? b + 1 : name);
    }
    return 0;
}

/* Syncthing's conflict name: name.sync-conflict-YYYYMMDD-HHMMSS-XXXXXXX.ext */
static void conflict_name(const char *name, uint64_t by, char *out, size_t cap)
{
    char st[32], id[8] = "";
    const char *ext = ext_of(name);
    stamp(st, sizeof(st));
    if (by) vv_short_id_str(by, id);
    snprintf(out, cap, "%.*s.sync-conflict-%s-%s%s", (int)(ext - name), name, st, id, ext);
}

static int64_t disk_size(const st_file *l)
{
    return l->has_local_size ? l->local_size : l->size;
}

/* Does the disk still look like our record? (Nothing changed since the scan.) */
static int disk_matches(const fld *F, const st_file *l, const char *name)
{
    char path[1100];
    plat_stat_t st;
    int there;
    local_path(F, name, path, sizeof(path));
    there = plat_stat(path, &st) == 0;
    if (!l || l->deleted || l->invalid) return l && l->invalid ? 1 : !there;
    if (!there) return 0;
    if (l->type == BEP_DIRECTORY) return st.type == PLAT_DIR;
    return st.type == PLAT_FILE && st.size == disk_size(l) &&
           st.mtime_s == l->local_mtime_s && st.mtime_ns == l->local_mtime_ns;
}

/* Is this name one this folder syncs? */
static int wanted(const fld *F, const st_file *f)
{
    return rules_included(&F->rules, f->name, f->type == BEP_DIRECTORY);
}

/* -------------------------------------------------------- remote index */

static rentry *remote_find(fld *F, const char *name)
{
    int i;
    for (i = 0; i < F->nremote; i++)
        if (strcmp(F->remote[i].f->name, name) == 0) return &F->remote[i];
    return NULL;
}

static int on_file(st_file *f, void *ctx)
{
    fld *F = ctx;
    rentry *e;

    if (f->sequence > F->seen_seq) F->seen_seq = f->sequence;
    if (!safe_name(f->name) || scan_is_internal(f->name)) {
        st_log("  ! ignoring unsafe name from Syncthing: %s\n", f->name);
        st_file_free(f);
        return ST_OK;
    }
    if ((e = remote_find(F, f->name)) != NULL) {
        if (f->sequence >= e->f->sequence) {
            st_file_free(e->f);
            e->f = f;
            e->failed = 0;
        } else {
            st_file_free(f);
        }
        return ST_OK;
    }
    if (F->nremote == F->capremote) {
        int cap = F->capremote ? F->capremote * 2 : 64;
        rentry *ne = realloc(F->remote, sizeof(*ne) * (size_t)cap);
        if (!ne) {
            st_file_free(f);
            return ST_ENOMEM;
        }
        F->remote = ne;
        F->capremote = cap;
    }
    F->remote[F->nremote].f = f;
    F->remote[F->nremote].failed = 0;
    F->nremote++;
    return ST_OK;
}

/* ------------------------------------------------------- our index out */

static int cmp_seq(const void *a, const void *b)
{
    int64_t x = (*(st_file *const *)a)->sequence, y = (*(st_file *const *)b)->sequence;
    return x < y ? -1 : x > y;
}

/* In a receive-only folder our own changes are never announced: Syncthing
 * would fetch them. Only what came from Syncthing (or that we ignore). */
static int announce(sess *s, const fld *F, const st_file *l)
{
    if (!F->cfg.receive_only || l->invalid) return 1;
    return l->modified_by != s->my_short;
}

/* Sends every record with sequence > after. The very first message of a
 * full index is an Index (which replaces whatever they had of ours). */
static int send_index(sess *s, fld *F, int full)
{
    st_file **list;
    int i, n = 0, ret = ST_OK, first = full;
    int64_t after = full ? 0 : F->sent_seq;

    if (!F->shared || !F->index_sent) return ST_OK;
    list = malloc(sizeof(*list) * (size_t)(F->db.n ? F->db.n : 1));
    if (!list) return ST_ENOMEM;
    for (i = 0; i < F->db.n; i++)
        if (F->db.recs[i]->sequence > after && announce(s, F, F->db.recs[i]))
            list[n++] = F->db.recs[i];
    qsort(list, (size_t)n, sizeof(*list), cmp_seq);
    for (i = 0; i < n && ret >= 0; i += INDEX_BATCH) {
        int count = n - i < INDEX_BATCH ? n - i : INDEX_BATCH;
        pb_buf b = {0};
        bep_enc_index(&b, F->cfg.id, list + i, count, !first, F->sent_seq);
        ret = send_msg(s, first ? BEP_INDEX : BEP_INDEX_UPDATE, &b);
        first = 0;
        F->sent_seq = list[i + count - 1]->sequence;
    }
    free(list);
    return ret;
}

/* -------------------------------------------------- serving their asks */

static int serve(sess *s, const uint8_t *msg, size_t len)
{
    bep_request q;
    st_file *f = NULL;
    fld *F;
    pb_buf b = {0};
    int code = BEP_ERR_NONE;
    uint8_t *data = NULL;

    if (bep_dec_request(msg, len, &q) < 0) return ST_EPROTO;
    s->last_progress_ms = plat_time_ms();
    F = find_folder(s, q.folder);
    if (F) f = db_find(&F->db, q.name);
    if (!F || !F->shared || !safe_name(q.name) || q.size < 0 || q.size > MAX_BLOCK ||
        q.offset < 0) {
        code = BEP_ERR_GENERIC;
    } else if (!f || f->deleted || f->invalid || f->type != BEP_FILE ||
               q.offset + q.size > f->size || !announce(s, F, f)) {
        code = BEP_ERR_NO_SUCH_FILE;
    } else {
        char path[1100];
        local_path(F, q.name, path, sizeof(path));
        data = malloc(q.size ? (size_t)q.size : 1);
        if (!data) {
            code = BEP_ERR_GENERIC;
        } else if (rules_converts(&F->rules, q.name)) {
            /* Stored in another form here: build Syncthing's form. */
            uint8_t *wire = NULL;
            size_t wn = 0;
            if (rules_read_wire(&F->rules, path, q.name, &wire, &wn) < 0 ||
                (size_t)(q.offset + q.size) > wn)
                code = BEP_ERR_GENERIC;
            else
                memcpy(data, wire + q.offset, (size_t)q.size);
            free(wire);
        } else {
            FILE *fp = fopen(path, "rb");
            if (!fp || fseeko(fp, q.offset, SEEK_SET) != 0 ||
                fread(data, 1, (size_t)q.size, fp) != (size_t)q.size)
                code = BEP_ERR_GENERIC;
            if (fp) fclose(fp);
        }
        if (code == BEP_ERR_NONE && q.has_hash) {
            uint8_t h[32];
            wc_Sha256Hash(data, (word32)q.size, h);
            if (memcmp(h, q.hash, 32) != 0) code = BEP_ERR_INVALID_FILE; /* changed on disk */
        }
    }
    if (code == BEP_ERR_NONE) {
        bep_enc_response(&b, q.id, data, (size_t)q.size);
        s->res->served_blocks++;
        s->res->served_bytes += q.size;
        if (s->o->progress) s->o->progress("Sending to the other device", s->res->served_bytes, 0);
    } else {
        bep_enc_response_error(&b, q.id, code);
    }
    free(data);
    return send_msg(s, BEP_RESPONSE, &b);
}

/* ------------------------------------------------------ incoming other */

typedef struct {
    sess *s;
} offer_ctx;

static void offer_one(const char *id, const char *label, void *ctx)
{
    offer_ctx *oc = ctx;
    if (!find_folder(oc->s, id) && oc->s->o->offered) oc->s->o->offered(id, label);
}

static int on_cluster_config(sess *s, const uint8_t *msg, size_t len)
{
    int i, ret = ST_OK, any = 0;
    if (s->o->offered) {
        offer_ctx oc = {s};
        bep_dec_cc_folders(msg, len, offer_one, &oc);
    }
    for (i = 0; i < s->nf; i++) {
        fld *F = &s->f[i];
        bep_cc_entry them, us;
        int full;
        if (bep_dec_cc_lookup(msg, len, F->cfg.id, s->conn.peer_id, &them) < 0 ||
            bep_dec_cc_lookup(msg, len, F->cfg.id, s->me.id, &us) < 0)
            return ST_EPROTO;
        if (!them.found_folder) {
            if (!F->have_cc) {
                s->res->not_shared = 1;
                st_log("Syncthing has not shared folder \"%s\" with this device.\n"
                       "In Syncthing, share the folder with device %s\n",
                       F->cfg.id, s->me.id_str);
            }
            F->shared = 0;
            F->have_cc = 1;
            fstate(s, F, "not-shared");
            continue;
        }
        if (them.stop_reason == 1) {
            if (!F->have_cc) st_log("Folder \"%s\" is paused in Syncthing.\n", F->cfg.id);
            fstate(s, F, "paused-remote");
            F->shared = 0;
            F->have_cc = 1;
            continue;
        }
        any = 1;
        F->shared = 1;
        F->their_max_seq = them.max_sequence;
        F->their_folder_type = them.folder_type;
        F->have_cc = 1;
        if (F->index_sent) continue;
        /* Delta index if they remember this index of ours. */
        full = !(us.found_device && us.index_id == F->db.index_id &&
                 us.max_sequence <= F->db.max_seq);
        F->sent_seq = full ? 0 : us.max_sequence;
        F->index_sent = 1;
        if ((ret = send_index(s, F, full)) < 0) return ret;
    }
    s->got_cc = 1;
    /* No folders set up yet: stay connected anyway, so offers show up. */
    return any || s->nf == 0 ? ST_OK : ST_ECONFIG;
}

static int handle_msg(sess *s, int type, const uint8_t *msg, size_t len)
{
    switch (type) {
    case BEP_CLUSTER_CONFIG:
        return on_cluster_config(s, msg, len);
    case BEP_INDEX:
    case BEP_INDEX_UPDATE: {
        char folder[256];
        int64_t last, prev;
        int ret;
        fld *F;
        s->last_progress_ms = plat_time_ms();
        bep_peek_index_folder(msg, len, folder, sizeof(folder));
        F = find_folder(s, folder);
        if (!F) return ST_OK; /* a folder we don't sync */
        ret = bep_dec_index(msg, len, folder, sizeof(folder), &last, &prev, on_file, F);
        if (ret < 0) return ret;
        s->dirty = 1;
        if (last > F->seen_seq) F->seen_seq = last;
        return ST_OK;
    }
    case BEP_REQUEST:
        return serve(s, msg, len);
    case BEP_DOWNLOAD_PROGRESS:
        s->last_progress_ms = plat_time_ms();
        return ST_OK;
    case BEP_CLOSE: {
        char reason[256];
        bep_dec_close(msg, len, reason, sizeof(reason));
        st_log("Syncthing closed the connection: %s\n", reason[0] ? reason : "(no reason)");
        return ST_ECLOSED;
    }
    default: /* Ping, stray Responses, unknown types */
        return ST_OK;
    }
}

/* Waits for one message, pinging while quiet. */
static int next_msg(sess *s, int *type, uint8_t **msg, size_t *len, uint64_t limit_ms)
{
    uint64_t start = plat_time_ms();
    for (;;) {
        int ret;
        if (s->o->stop_requested && s->o->stop_requested()) return ST_ECANCEL;
        if (plat_time_ms() - s->last_send_ms >= PING_EVERY_MS) {
            pb_buf b = {0};
            if ((ret = send_msg(s, BEP_PING, &b)) < 0) return ret;
        }
        /* Wait in short steps, so buttons (stop/quit) are noticed quickly. */
        if (!st_conn_wait(&s->conn, 100)) {
            if (plat_time_ms() - start >= limit_ms) return ST_ETIMEOUT;
            continue;
        }
        ret = bep_recv(&s->conn, type, msg, len, MAX_MESSAGE, 1);
        if (ret != ST_ETIMEOUT) return ret;
        if (plat_time_ms() - start >= limit_ms) return ST_ETIMEOUT;
    }
}

static int pump_one(sess *s, uint64_t limit_ms)
{
    int type, ret;
    uint8_t *msg;
    size_t len;
    if ((ret = next_msg(s, &type, &msg, &len, limit_ms)) < 0) return ret;
    ret = handle_msg(s, type, msg, len);
    free(msg);
    return ret;
}

/* ---------------------------------------------------------- downloading */

typedef struct {
    int32_t id;
    int block;
} slot;

/* malloc'd memory is only 8-byte aligned; round up to 64 by hand (the
 * 3DS C library has no posix_memalign). Free with aligned_free. */
static uint8_t *aligned_buf(int32_t size)
{
    uint8_t *raw = malloc((size > 0 ? (size_t)size : 1) + 64), *p;
    if (!raw) return NULL;
    p = (uint8_t *)(((uintptr_t)raw + 64) & ~(uintptr_t)63);
    p[-1] = (uint8_t)(p - raw); /* 1..64: how far back the real start is */
    return p;
}

static void aligned_free(uint8_t *p)
{
    if (p) free(p - p[-1]);
}

/* Downloads f into tmp, checking every block. 0 ok, 1 failed (file only),
 * negative = the connection is gone. */
static int download(sess *s, fld *F, const st_file *f, const char *tmp)
{
    FILE *fp;
    slot slots[WINDOW];
    int nslots = 0, next = 0, done = 0, i, ret = ST_OK, failed = 0;
    long long fbytes = 0; /* bytes of this file received (pieces can arrive out of order) */
    int32_t max_block = 0;
    uint8_t *wbuf;
    uint64_t dl_start, t0;

    for (i = 0; i < f->nblocks; i++) {
        const st_block *b = &f->blocks[i];
        if (b->offset + b->size > f->size || b->size > MAX_BLOCK) {
            st_log("  ! %s has an impossible block list; skipped\n", f->name);
            return 1;
        }
        if (b->size > max_block) max_block = b->size;
    }
    /* Received data sits at odd places in memory. On the 3DS, writing from
     * such a place is about 40x slower (measured: 42 KB/s vs 4 MB/s), so
     * each block is copied to a neatly aligned buffer first. */
    wbuf = aligned_buf(max_block);
    if (!wbuf) return ST_ENOMEM;
    fp = fopen(tmp, "wb");
    if (!fp) {
        st_log("  ! cannot write %s (%s)\n", tmp, strerror(errno));
        aligned_free(wbuf);
        return 1;
    }
    /* Reserving the full size first is a little faster on the SD card. */
    if (f->size > 0) (void)ftruncate(fileno(fp), (off_t)f->size);
    dl_start = plat_time_us();
    while (done < f->nblocks && !failed) {
        int type;
        uint8_t *msg;
        size_t len;

        while (nslots < WINDOW && next < f->nblocks) {
            const st_block *b = &f->blocks[next];
            pb_buf rb = {0};
            if (b->size == 0) { next++; done++; continue; }
            bep_enc_request(&rb, s->next_req_id, F->cfg.id, f->name,
                            b->offset, b->size, b->hash, next);
            t0 = plat_time_us();
            ret = send_msg(s, BEP_REQUEST, &rb);
            g_bep_stats.send_us += plat_time_us() - t0;
            if (ret < 0) goto out;
            slots[nslots].id = s->next_req_id++;
            slots[nslots].block = next++;
            nslots++;
        }
        if (done >= f->nblocks) break;

        if ((ret = next_msg(s, &type, &msg, &len, IDLE_LIMIT_MS)) < 0) goto out;
        if (type == BEP_RESPONSE) {
            int32_t id;
            const uint8_t *data;
            size_t dlen;
            int code;
            if (bep_dec_response(msg, len, &id, &data, &dlen, &code) < 0) {
                free(msg);
                ret = ST_EPROTO;
                goto out;
            }
            for (i = 0; i < nslots && slots[i].id != id; i++) {}
            if (i < nslots) {
                const st_block *b = &f->blocks[slots[i].block];
                uint8_t h[32];
                slots[i] = slots[--nslots];
                if (code != BEP_ERR_NONE) {
                    st_log("  ! Syncthing could not send part of %s (error %d)\n", f->name, code);
                    failed = 1;
                } else {
                    int bad_write;
                    t0 = plat_time_us();
                    wc_Sha256Hash(data, (word32)dlen, h);
                    g_bep_stats.hash_us += plat_time_us() - t0;
                    if (dlen != (size_t)b->size || memcmp(h, b->hash, 32) != 0) {
                        st_log("  ! %s: a block failed its checksum; not saved\n", f->name);
                        failed = 1;
                    } else {
                        t0 = plat_time_us();
                        memcpy(wbuf, data, dlen);
                        bad_write = fseeko(fp, b->offset, SEEK_SET) != 0 ||
                                    fwrite(wbuf, 1, dlen, fp) != dlen;
                        g_bep_stats.write_us += plat_time_us() - t0;
                        if (bad_write) {
                            st_log("  ! %s: write failed (%s)\n", f->name, strerror(errno));
                            failed = 1;
                        } else {
                            done++;
                            g_bep_stats.dl_bytes += dlen;
                            s->ov_bytes_done += (long long)dlen;
                            fbytes += (long long)dlen;
                            t0 = plat_time_us();
                            if (s->o->progress) s->o->progress(f->name, fbytes, f->size);
                            if (s->o->overall)
                                s->o->overall(s->ov_files_done, s->ov_files, s->ov_bytes_done,
                                              s->ov_bytes);
                            g_bep_stats.ui_us += plat_time_us() - t0;
                        }
                    }
                }
            }
        } else {
            ret = handle_msg(s, type, msg, len);
        }
        free(msg);
        if (ret < 0) goto out;
    }
    if (plat_flush_file(fp) != 0) failed = 1;
out:
    t0 = plat_time_us();
    if (fclose(fp) != 0) failed = 1;
    g_bep_stats.write_us += plat_time_us() - t0;
    g_bep_stats.dl_us += plat_time_us() - dl_start;
    aligned_free(wbuf);
    if (ret < 0 || failed) {
        remove(tmp);
        return ret < 0 ? ret : 1;
    }
    {
        plat_stat_t st;
        if (plat_stat(tmp, &st) < 0 || st.size != f->size) {
            st_log("  ! %s came out the wrong size; not saved\n", f->name);
            remove(tmp);
            return 1;
        }
    }
    /* Converted files (save states) are stored in their disk form. */
    if (rules_to_disk(&F->rules, tmp, f->name) < 0) {
        st_log("  ! could not convert %s; not saved\n", f->name);
        remove(tmp);
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------ deciding */

enum { ACT_NONE, ACT_PULL, ACT_ADOPT };

static int64_t mtime_ns(const st_file *f)
{
    return f->mod_s * 1000000000LL + f->mod_ns;
}

/* Syncthing v2's choice between two concurrent versions
 * (internal/db/sqlite fileRow.Compare): newer modified time wins, then
 * the version vector's device tie-break. Both sides must agree. */
static int remote_wins_conflict(const st_file *r, const st_file *l, int cmp)
{
    if (mtime_ns(r) != mtime_ns(l)) return mtime_ns(r) > mtime_ns(l);
    return cmp == VV_CONCURRENT_GREATER;
}

static int same_content(const st_file *r, const st_file *l)
{
    if (r->deleted != l->deleted || r->type != l->type) return 0;
    if (r->deleted || r->type == BEP_DIRECTORY) return 1;
    return r->has_blocks_hash && l->has_blocks_hash &&
           memcmp(r->blocks_hash, l->blocks_hash, 32) == 0;
}

static int decide(const fld *F, const st_file *r, const st_file *l)
{
    int c;
    if (r->invalid || (r->type != BEP_FILE && r->type != BEP_DIRECTORY)) return ACT_NONE;
    if (F->cfg.send_only) return ACT_NONE; /* theirs never applied here */
    if (l && l->invalid) l = NULL; /* it was ignored before; now it's wanted */
    if (!l) return r->deleted ? ACT_NONE : ACT_PULL;
    c = vv_compare(r->version, r->nversion, l->version, l->nversion);
    if (c == VV_EQUAL || c == VV_LESSER) return ACT_NONE;
    /* Receive only: whenever their copy changes, it wins. */
    if (!F->cfg.receive_only && (c == VV_CONCURRENT_GREATER || c == VV_CONCURRENT_LESSER) &&
        !remote_wins_conflict(r, l, c))
        return ACT_NONE;
    return same_content(r, l) ? ACT_ADOPT : ACT_PULL;
}

/* Syncthing's FileInfo.InConflictWith: replacing l with r loses local work. */
static int in_conflict(const fld *F, const st_file *r, const st_file *l)
{
    int c;
    if (F->cfg.receive_only) return 0; /* our copy is backed up instead */
    if (!l || l->deleted || l->invalid || l->type != BEP_FILE) return 0;
    c = vv_compare(r->version, r->nversion, l->version, l->nversion);
    if (c == VV_GREATER || c == VV_EQUAL) return 0;
    if (!r->has_prev_blocks_hash || !l->has_blocks_hash) return 1;
    return memcmp(r->prev_blocks_hash, l->blocks_hash, 32) != 0;
}

/* Our record becomes their version (we now have exactly what they have). */
static int take_remote(fld *F, const st_file *r)
{
    char path[1100];
    plat_stat_t st;
    st_file *nf = st_file_dup(r);
    if (!nf) return ST_ENOMEM;
    nf->has_local_size = 0;
    nf->local_size = 0;
    local_path(F, r->name, path, sizeof(path));
    if (plat_stat(path, &st) == 0) {
        nf->local_mtime_s = st.mtime_s;
        nf->local_mtime_ns = st.mtime_ns;
        if (st.type == PLAT_FILE && st.size != r->size) {
            nf->has_local_size = 1;
            nf->local_size = st.size;
        }
    }
    return db_put(&F->db, nf);
}

/* A file of theirs we leave alone: we tell Syncthing it's ignored here
 * (as Syncthing itself does), so it doesn't wait for us to fetch it. */
static int note_ignored(sess *s, fld *F, const st_file *r)
{
    st_file *l = db_find(&F->db, r->name), *nf;
    if (l && l->invalid &&
        vv_compare(r->version, r->nversion, l->version, l->nversion) == VV_EQUAL)
        return 0;
    if (l && !l->invalid) {
        /* We have a copy from before the rules changed. In a two-way
         * folder it's the user's: keep it. A receive-only mirror tidies
         * it away (into versions/, so nothing is lost). */
        char path[1100];
        plat_stat_t st;
        if (!F->cfg.receive_only) return 0;
        local_path(F, r->name, path, sizeof(path));
        if (plat_stat(path, &st) == 0 && st.type == PLAT_FILE) {
            if (backup(s, F, path, r->name, 1) < 0) return 0;
            st_log("  - %s (outside the folder rules now; moved to versions/)\n", r->name);
        }
    }
    if (!(nf = st_file_dup(r))) return ST_ENOMEM;
    free(nf->blocks);
    nf->blocks = NULL;
    nf->nblocks = 0;
    nf->invalid = 1;
    nf->has_local_size = 0;
    nf->local_mtime_s = 0;
    nf->local_mtime_ns = 0;
    s->res->ignored++;
    return db_put(&F->db, nf) < 0 ? ST_ENOMEM : 1;
}

/* Moves our losing copy aside as a conflict file and records it as a new
 * local file, so it syncs to Syncthing too. */
static int keep_conflict_copy(sess *s, fld *F, const st_file *r, const char *path)
{
    char cname[1100], cpath[1200];
    int ret;
    conflict_name(r->name, r->modified_by, cname, sizeof(cname));
    local_path(F, cname, cpath, sizeof(cpath));
    if (rename(path, cpath) < 0) {
        st_log("  ! could not set aside %s as a conflict copy (%s)\n", r->name, strerror(errno));
        return 1;
    }
    st_log("  ! conflict: kept our version of %s as %s\n", r->name, cname);
    s->res->conflicts++;
    ret = scan_one_file(&F->db, F->cfg.dir, cname, s->my_short, &F->rules);
    return ret < 0 ? ret : 0;
}

/* Our copy of a file is about to be replaced or removed. */
static int set_aside(sess *s, fld *F, const st_file *r, const char *path, int conflict)
{
    return conflict ? keep_conflict_copy(s, F, r, path) : backup(s, F, path, r->name, 0) < 0 ? 1 : 0;
}

/* The 3DS's SD card (like most Mac and Windows disks) can't tell "Save.srm"
 * from "save.srm". Another live name here or there that differs from
 * `name` only in upper/lowercase is the same file on disk. */
static const char *case_twin(const fld *F, const char *name)
{
    int i;
    for (i = 0; i < F->db.n; i++) {
        const st_file *f = F->db.recs[i];
        if (!f->deleted && !f->invalid && strcmp(f->name, name) != 0 && strcasecmp(f->name, name) == 0)
            return f->name;
    }
    for (i = 0; i < F->nremote; i++) {
        const st_file *f = F->remote[i].f;
        if (!f->deleted && strcmp(f->name, name) != 0 && strcasecmp(f->name, name) == 0) return f->name;
    }
    return NULL;
}

/* Brings one entry in line with Syncthing. 0 ok, 1 failed, <0 fatal. */
static int apply_one(sess *s, fld *F, rentry *e)
{
    const st_file *r = e->f;
    st_file *l = db_find(&F->db, r->name);
    int act = decide(F, r, l), ret, conflict;
    char path[1100];
    plat_stat_t st;

    if (act == ACT_NONE) return 0;
    if (l && l->invalid) l = NULL;
    if (!disk_matches(F, l, r->name) && !(F->cfg.receive_only && act == ACT_PULL)) {
        /* (A receive-only mirror takes their copy anyway; ours is backed up.) */
        st_log("  ! %s changed on this side during the sync; it will sync next time\n", r->name);
        return 1;
    }
    if (act == ACT_ADOPT) {
        s->res->adopted++;
        return take_remote(F, r);
    }
    local_path(F, r->name, path, sizeof(path));
    conflict = in_conflict(F, r, l);

    if (r->type == BEP_DIRECTORY && !r->deleted) {
        if (plat_stat(path, &st) == 0 && st.type != PLAT_DIR) {
            if ((ret = set_aside(s, F, r, path, conflict)) != 0) return ret < 0 ? ret : 1;
        }
        if (st_make_dirs(path, 1) < 0) {
            st_log("  ! cannot create folder %s\n", r->name);
            return 1;
        }
        s->res->dirs++;
        return take_remote(F, r);
    }

    if (r->deleted) {
        if (plat_stat(path, &st) == 0) {
            if (r->type == BEP_DIRECTORY && st.type == PLAT_DIR) {
                if (rmdir(path) < 0) {
                    st_log("  ! folder %s is not empty here; keeping it\n", r->name);
                    return 1;
                }
                st_log("  x %s/ (folder deleted)\n", r->name);
            } else {
                if ((ret = set_aside(s, F, r, path, conflict)) != 0) return ret;
                if (!conflict) st_log("  x %s (deleted; old copy kept in versions/)\n", r->name);
            }
            s->res->deleted++;
        }
        return take_remote(F, r);
    }

    /* A file: download beside it, then swap it in. */
    {
        const char *twin = case_twin(F, r->name);
        if (twin && db_find(&F->db, twin) && !db_find(&F->db, twin)->deleted) {
            /* We have "a.srm"; they now send "A.srm" too (still live):
             * one file on this card. Leave both alone rather than mix them. */
            st_log("  ! %s and %s differ only in upper/lowercase; this SD card can't keep both.\n"
                   "    Rename one of them on the other device.\n", r->name, twin);
            return 1;
        }
    }
    {
        char tmp[1200];
        const char *slash = strrchr(path, '/');
        snprintf(tmp, sizeof(tmp), "%.*s/.syncthing.%s.tmp", (int)(slash - path), path, slash + 1);
        if (st_make_dirs(path, 0) < 0) {
            st_log("  ! cannot create folder for %s\n", r->name);
            return 1;
        }
        if (s->o->status) {
            char line[80];
            snprintf(line, sizeof(line), "Getting %.60s", r->name);
            s->o->status(line);
        }
        ret = download(s, F, r, tmp);
        if (ret != 0) return ret;
        /* Re-check: a long download gives the user time to change things. */
        if (!F->cfg.receive_only && !disk_matches(F, l, r->name)) {
            remove(tmp);
            st_log("  ! %s changed on this side during the sync; it will sync next time\n", r->name);
            return 1;
        }
        if (plat_stat(path, &st) == 0) {
            if (st.type == PLAT_DIR) {
                if (rmdir(path) < 0) {
                    remove(tmp);
                    st_log("  ! %s is a non-empty folder here; skipped\n", r->name);
                    return 1;
                }
            } else if ((ret = set_aside(s, F, r, path, conflict)) != 0) {
                remove(tmp);
                return ret < 0 ? ret : 1;
            }
        }
        if (rename(tmp, path) < 0) {
            st_log("  ! could not put %s in place (%s)\n", r->name, strerror(errno));
            remove(tmp);
            return 1;
        }
        plat_set_mtime(path, r->mod_s, r->mod_ns);
        st_log("  + %s (%lld bytes)\n", r->name, (long long)r->size);
        if (s->o->progress) s->o->progress(r->name, r->size, r->size); /* show 100% */
        s->ov_files_done++;
        if (s->o->overall)
            s->o->overall(s->ov_files_done, s->ov_files, s->ov_bytes_done, s->ov_bytes);
        s->res->pulled++;
        s->res->pulled_bytes += r->size;
        return take_remote(F, r);
    }
}

static int stage_of(const st_file *f)
{
    if (!f->deleted) return f->type == BEP_DIRECTORY ? 0 : 1;
    return f->type == BEP_DIRECTORY ? 3 : 2;
}

static int cmp_work(const void *a, const void *b)
{
    const st_file *x = (*(rentry *const *)a)->f, *y = (*(rentry *const *)b)->f;
    int sx = stage_of(x), sy = stage_of(y), c;
    if (sx != sy) return sx - sy;
    c = strcmp(x->name, y->name);
    return sx == 3 ? -c : c; /* delete folders deepest first */
}

/* Records their files we leave alone. Returns <0 if fatal. */
static int note_all_ignored(sess *s, fld *F)
{
    int i, changed = 0, ret;
    for (i = 0; i < F->nremote; i++) {
        if (wanted(F, F->remote[i].f)) continue;
        if ((ret = note_ignored(s, F, F->remote[i].f)) < 0) return ret;
        changed |= ret;
    }
    if (!changed) return ST_OK;
    if ((ret = db_save(&F->db, F->db_path)) < 0) return ret;
    return send_index(s, F, 0);
}

/* Does everything their index asks of us in one folder. <0 only if fatal. */
static int pull_folder(sess *s, fld *F)
{
    int ret;
    if (!F->shared) return ST_OK;
    if ((ret = note_all_ignored(s, F)) < 0) return ret;
    for (;;) {
        rentry **work;
        int i, n = 0;
        ret = ST_OK;
        work = malloc(sizeof(*work) * (size_t)(F->nremote ? F->nremote : 1));
        if (!work) return ST_ENOMEM;
        for (i = 0; i < F->nremote; i++) {
            rentry *e = &F->remote[i];
            if (!e->failed && wanted(F, e->f) &&
                decide(F, e->f, db_find(&F->db, e->f->name)) != ACT_NONE)
                work[n++] = e;
        }
        if (n == 0) {
            free(work);
            fstate(s, F, "idle");
            return ST_OK;
        }
        fstate(s, F, "syncing");
        qsort(work, (size_t)n, sizeof(*work), cmp_work);
        {
            /* A rename that only changes upper/lowercase ("a.srm" -> "A.srm")
             * is one file on this SD card: delete the old name first, or
             * deleting it after the download would delete the new file. */
            int k, front = 0;
            for (k = 0; k < n; k++) {
                if (!work[k]->f->deleted || !case_twin(F, work[k]->f->name)) continue;
                {
                    rentry *t = work[k];
                    memmove(&work[front + 1], &work[front], sizeof(*work) * (size_t)(k - front));
                    work[front++] = t;
                }
            }
        }
        /* Index updates arriving mid-download can move entries (realloc),
         * so keep names, not pointers, and look each one up again. */
        {
            char **names = calloc((size_t)n, sizeof(*names));
            if (!names) {
                free(work);
                return ST_ENOMEM;
            }
            for (i = 0; i < n; i++) {
                names[i] = malloc(strlen(work[i]->f->name) + 1);
                if (names[i]) strcpy(names[i], work[i]->f->name);
            }
            free(work);
            for (i = 0; i < n && ret >= 0; i++) {
                rentry *e = names[i] ? remote_find(F, names[i]) : NULL;
                if (s->o->stop_requested && s->o->stop_requested()) { ret = ST_ECANCEL; break; }
                if (!e || e->failed) continue;
                ret = apply_one(s, F, e);
                if (ret > 0) {
                    e = remote_find(F, names[i]);
                    if (e) e->failed = 1;
                    s->res->failed++;
                    ret = 0;
                } else if (ret == 0) {
                    if ((ret = db_save(&F->db, F->db_path)) == 0) ret = send_index(s, F, 0);
                }
            }
            for (i = 0; i < n; i++) free(names[i]);
            free(names);
        }
        if (ret < 0) return ret;
    }
}

/* How much is there to download, in all folders? (For the progress line.) */
static void count_work(sess *s)
{
    int i, j;
    s->ov_files = s->ov_files_done = 0;
    s->ov_bytes = s->ov_bytes_done = 0;
    for (i = 0; i < s->nf; i++) {
        fld *F = &s->f[i];
        if (!F->shared) continue;
        for (j = 0; j < F->nremote; j++) {
            const st_file *r = F->remote[j].f;
            if (F->remote[j].failed || !wanted(F, r) || r->deleted || r->type != BEP_FILE) continue;
            if (decide(F, r, db_find(&F->db, r->name)) != ACT_PULL) continue;
            s->ov_files++;
            s->ov_bytes += r->size;
        }
    }
}

static int pull_all(sess *s)
{
    int i, ret;
    count_work(s);
    for (i = 0; i < s->nf; i++)
        if ((ret = pull_folder(s, &s->f[i])) < 0) return ret;
    return ST_OK;
}

/* Has Syncthing got every change of ours (or something newer)? */
static int peer_has_folder(sess *s, fld *F)
{
    int i;
    if (!F->shared || F->cfg.receive_only) return 1; /* nothing of ours to take */
    if (F->their_folder_type == BEP_FOLDER_SEND_ONLY) return 1; /* it never takes ours */
    for (i = 0; i < F->db.n; i++) {
        const st_file *l = F->db.recs[i];
        rentry *e;
        int c;
        if (l->invalid) continue;
        e = remote_find(F, l->name);
        if (!e) {
            if (l->deleted) continue;
            return 0;
        }
        if (e->f->invalid || e->failed) continue;
        c = vv_compare(e->f->version, e->f->nversion, l->version, l->nversion);
        if (c == VV_EQUAL || c == VV_GREATER) continue;
        if ((c == VV_CONCURRENT_GREATER || c == VV_CONCURRENT_LESSER) &&
            remote_wins_conflict(e->f, l, c))
            continue;
        return 0;
    }
    return 1;
}

static int peer_has_all(sess *s)
{
    int i;
    for (i = 0; i < s->nf; i++)
        if (!peer_has_folder(s, &s->f[i])) return 0;
    return 1;
}

/* Have we read their whole index of every shared folder? */
static int read_all_indexes(sess *s)
{
    int i;
    if (!s->got_cc) return 0;
    for (i = 0; i < s->nf; i++)
        if (s->f[i].shared && s->f[i].seen_seq < s->f[i].their_max_seq) return 0;
    return 1;
}

/* ------------------------------------------------------------- session */

int sync_show_id(const char *state_dir)
{
    st_identity me;
    int r;
    if (st_make_dirs(state_dir, 1) < 0) return ST_EIO;
    r = st_identity_load_or_create(&me, state_dir);
    if (r < 0) return r;
    st_log("%s\n", me.id_str);
    return ST_OK;
}

static void status(sess *s, const char *text)
{
    if (s->o->status) s->o->status(text);
}

static void fstate(sess *s, const fld *F, const char *state)
{
    if (s->o->folder_state) s->o->folder_state(F->cfg.id, state);
}

/* Identity, TCP + TLS, Hello. Learns the real time from Syncthing. */
static int open_session(sess *s, bep_hello *hello)
{
    int ret = st_identity_load_or_create(&s->me, s->o->state_dir);
    if (ret < 0) return ret;
    s->my_short = vv_short_id(s->me.id);
    st_log("This device: %s%s\n", s->me.id_str, ret == 1 ? " (new)" : "");

    if (s->o->incoming) {
        st_conn_move(&s->conn, s->o->incoming); /* we own it now */
        if (s->o->peer_id && !st_device_id_equal(s->o->peer_id, s->conn.peer_id_str))
            return ST_EPEER;
        st_log("%.7s connected to us\n", s->conn.peer_id_str);
    } else {
        status(s, "Connecting");
        st_log("Connecting to %s:%s ...\n", s->o->host, s->o->port);
        if ((ret = st_conn_open(&s->conn, &s->me, s->o->host, s->o->port, s->o->peer_id)) < 0)
            return ret;
    }
    s->last_send_ms = plat_time_ms();
    if ((ret = bep_send_hello(&s->conn, s->o->device_name, CLIENT_NAME, CLIENT_VERSION,
                              plat_unix_time())) < 0 ||
        (ret = bep_recv_hello(&s->conn, hello)) < 0)
        return ret;
    st_log("Connected to \"%s\" (%s %s)\n", hello->device_name, hello->client_name,
           hello->client_version);
    if (s->o->connected) s->o->connected(hello->device_name, hello->client_name, hello->client_version);
    if (hello->timestamp_ns > 0) {
        plat_learn_clock(hello->timestamp_ns / 1000000000LL);
        if (plat_clock_offset() != 0)
            st_log("This clock is %+lld min from UTC; correcting file times.\n",
                   (long long)(plat_clock_offset() / 60));
    }
    return ST_OK;
}

static void hung_up_hint(sess *s, int ret)
{
    if ((ret == ST_ECLOSED || ret == ST_EIO) && s->conn.ssl && !s->got_cc) {
        s->res->unknown_device = 1;
        st_log("Syncthing hung up before sharing anything. It probably doesn't\n"
               "know this device yet: add device %s in Syncthing\n"
               "and share the folder with it, then try again.\n", s->me.id_str);
    }
}

typedef struct {
    sync_folder_cb cb;
    void *ctx;
    int count;
} list_ctx;

static void count_folder(const char *id, const char *label, void *ctx)
{
    list_ctx *l = ctx;
    l->count++;
    l->cb(id, label, l->ctx);
}

int sync_list_folders(const sync_opts *o, sync_folder_cb cb, void *ctx, sync_result *res)
{
    sess s;
    bep_hello hello;
    pb_buf b = {0};
    int ret;

    memset(&s, 0, sizeof(s));
    memset(res, 0, sizeof(*res));
    s.o = o;
    s.res = res;
    s.conn.fd = -1;
    if (st_make_dirs(o->state_dir, 1) < 0) return ST_EIO;
    if ((ret = open_session(&s, &hello)) < 0) goto out;
    /* An empty ClusterConfig: we share nothing; they tell us what they share. */
    if ((ret = send_msg(&s, BEP_CLUSTER_CONFIG, &b)) < 0) goto out;
    status(&s, "Asking which folders are shared");
    while (!s.got_cc) {
        int type;
        uint8_t *msg;
        size_t len;
        if ((ret = next_msg(&s, &type, &msg, &len, IDLE_LIMIT_MS)) < 0) goto out;
        if (type == BEP_CLUSTER_CONFIG) {
            list_ctx l = {cb, ctx, 0};
            ret = bep_dec_cc_folders(msg, len, count_folder, &l);
            s.got_cc = 1;
            st_log("Syncthing shares %d folder(s) with this device\n", l.count);
        } else if (type == BEP_CLOSE) {
            ret = handle_msg(&s, type, msg, len);
        }
        free(msg);
        if (ret < 0) goto out;
    }
    bep_enc_close(&b, "just looking");
    send_msg(&s, BEP_CLOSE, &b);
    ret = ST_OK;
out:
    hung_up_hint(&s, ret);
    st_conn_close(&s.conn);
    return ret;
}

/* Looks for local changes again while connected; announces them. */
static int rescan_folder(sess *s, fld *F)
{
    scan_result sr;
    int ret;
    /* A receive-only mirror never sends our changes: nothing to look for. */
    F->last_scan_ms = plat_time_ms();
    if (!F->shared || F->cfg.receive_only) return ST_OK;
    {
        /* Folder moved or deleted while we were connected? Stop before
         * its files look deleted (the next session leaves it out). */
        char marker[1200];
        plat_stat_t st;
        snprintf(marker, sizeof(marker), "%s/.stfolder", F->cfg.dir);
        if (plat_stat(marker, &st) != 0) {
            st_log("  ! %s: the folder (or its .stfolder marker) disappeared; stopping.\n", F->cfg.dir);
            return ST_EIO;
        }
    }
    fstate(s, F, "scanning");
    ret = scan_folder(&F->db, F->cfg.dir, s->my_short, &F->rules, &sr);
    fstate(s, F, "idle");
    if (ret < 0) return ret;
    if (sr.added + sr.changed + sr.deleted == 0) return ST_OK;
    s->res->scan_added += sr.added;
    s->res->scan_changed += sr.changed;
    s->res->scan_deleted += sr.deleted;
    st_log("%s: %d new, %d changed, %d deleted here%s\n", F->cfg.id, sr.added, sr.changed,
           sr.deleted, F->cfg.receive_only ? " (not sent: receive only)" : "");
    if ((ret = db_save(&F->db, F->db_path)) < 0) return ret;
    return send_index(s, F, 0);
}

/* After the first sync: stay connected until asked to stop. */
static int stay_connected(sess *s)
{
    uint64_t start = plat_time_ms();
    unsigned rescan = s->o->rescan_ms ? s->o->rescan_ms : 60000;
    int i, ret;
    st_log("Staying connected (changes sync as they happen; START quits).\n");
    for (i = 0; i < s->nf; i++) s->f[i].last_scan_ms = start;
    status(s, "Connected: up to date");
    for (;;) {
        if (s->o->stop_requested && s->o->stop_requested()) return ST_OK;
        if (s->o->stay_ms && plat_time_ms() - start >= s->o->stay_ms) return ST_OK;
        ret = pump_one(s, 1000);
        if (ret == ST_ECANCEL) return ST_OK;
        if (ret < 0 && ret != ST_ETIMEOUT) return ret;
        if (s->dirty) {
            s->dirty = 0;
            if ((ret = pull_all(s)) < 0) return ret == ST_ECANCEL ? ST_OK : ret;
            status(s, "Connected: up to date");
        }
        for (i = 0; i < s->nf; i++) {
            fld *F = &s->f[i];
            uint64_t every = F->cfg.rescan_s ? F->cfg.rescan_s * 1000ull : rescan;
            if (plat_time_ms() - F->last_scan_ms < every) continue;
            status(s, "Connected: looking for changes");
            if ((ret = rescan_folder(s, F)) < 0) return ret == ST_ECANCEL ? ST_OK : ret;
            status(s, "Connected: up to date");
        }
    }
}

/* State slot numbering on disk changed (e.g. auto-resume became slot 0)?
 * Then the state files here are under the old numbers: reading them with
 * the new ones would send the wrong slot to Syncthing. So, once: move them
 * all to versions/, and mark our records of them as "not here", so every
 * state comes fresh from Syncthing under the new numbers. Nothing is sent. */
typedef struct {
    sess *s;
    fld *F;
} mig_ctx;

static int move_state_away(const char *name, const plat_stat_t *st, void *ctx)
{
    mig_ctx *m = ctx;
    char path[1200];
    if (st->type != PLAT_FILE || !rules_is_state(name)) return 0;
    snprintf(path, sizeof(path), "%s/%s", m->F->cfg.dir, name);
    backup(m->s, m->F, path, name, 1);
    return 0;
}

static int migrate_layout(sess *s, fld *F)
{
    char marker[700], have[32] = "";
    const char *want = F->rules.ra_auto_first ? "auto-first" : "same";
    FILE *fp;
    int i, ret;
    if (!F->rules.ra_states) return ST_OK;
    snprintf(marker, sizeof(marker), "%s/layout-%s.txt", s->o->state_dir, F->safe_id);
    if ((fp = fopen(marker, "r")) != NULL) {
        if (!fgets(have, sizeof(have), fp)) have[0] = 0;
        fclose(fp);
        have[strcspn(have, "\r\n")] = 0;
    }
    if (strcmp(have, want) == 0) return ST_OK;
    if (have[0] || F->rules.ra_auto_first) { /* (no marker = the plain layout) */
        mig_ctx m = {s, F};
        st_log("%s: save-state slot numbering changed; old states moved to versions/,\n"
               "  fresh copies come from Syncthing.\n", F->cfg.id);
        plat_list_dir(F->cfg.dir, move_state_away, &m);
        for (i = 0; i < F->db.n; i++) {
            st_file *l = F->db.recs[i], *nf;
            if (l->deleted || l->invalid || !rules_is_state(l->name)) continue;
            if (!(nf = st_file_dup(l))) return ST_ENOMEM;
            free(nf->blocks);
            nf->blocks = NULL;
            nf->nblocks = 0;
            nf->invalid = 1;
            nf->has_local_size = 0;
            nf->local_mtime_s = 0;
            nf->local_mtime_ns = 0;
            if ((ret = db_put(&F->db, nf)) < 0) return ret;
        }
        if ((ret = db_save(&F->db, F->db_path)) < 0) return ret;
    }
    if (!(fp = fopen(marker, "w"))) return ST_EIO;
    fprintf(fp, "%s\n", want);
    fclose(fp);
    return ST_OK;
}

/* Loads index.db and finds local changes in one folder. */
static int prepare_folder(sess *s, fld *F)
{
    scan_result sr;
    int i, ret;
    for (i = 0; F->cfg.id[i] && i < (int)sizeof(F->safe_id) - 1; i++)
        F->safe_id[i] = (F->cfg.id[i] == '/' || F->cfg.id[i] == '\\' || F->cfg.id[i] == ':')
                            ? '_' : F->cfg.id[i];
    F->safe_id[i] = 0;
    snprintf(F->db_path, sizeof(F->db_path), "%s/index-%s.db", s->o->state_dir, F->safe_id);
    if ((ret = db_load(&F->db, F->db_path, F->cfg.id, s->me.id)) < 0) return ret;
    F->have_db = 1;
    {
        /* The .stfolder marker, as in Syncthing: a folder we have synced
         * before but whose marker is gone was probably moved, renamed or
         * deleted. Syncing it would tell every other device that all its
         * files were deleted, so it's left out. (Folders from versions
         * without markers get one if any of their files are still there.) */
        char marker[1200], path[1200];
        plat_stat_t st;
        snprintf(marker, sizeof(marker), "%s/.stfolder", F->cfg.dir);
        if (plat_stat(marker, &st) != 0) {
            int live = 0, present = 0, k;
            for (k = 0; k < F->db.n && !present; k++) {
                const st_file *r = F->db.recs[k];
                if (r->deleted || r->invalid || r->type != BEP_FILE) continue;
                live++;
                local_path(F, r->name, path, sizeof(path));
                if (plat_stat(path, &st) == 0) present = 1;
            }
            if (live > 0 && !present) {
                st_log("  ! Folder \"%s\" (%s) is missing or empty, and its .stfolder marker\n"
                       "    is gone: it was probably moved, renamed or deleted. Not syncing\n"
                       "    it, so your other devices don't delete their copies. Put it\n"
                       "    back, or remove the folder on the web page and add it again.\n",
                       F->cfg.label ? F->cfg.label : F->cfg.id, F->cfg.dir);
                fstate(s, F, "error");
                return 1; /* leave this folder out */
            }
            if (st_make_dirs(marker, 1) < 0) {
                st_log("Cannot create %s\n", marker);
                return ST_EIO;
            }
        }
    }
    if ((ret = migrate_layout(s, F)) < 0) return ret;
    status(s, "Looking for changes here");
    fstate(s, F, "scanning");
    st_log("Looking for changes in %s%s ...\n", F->cfg.dir,
           F->cfg.receive_only ? " (receive only)" : "");
    if ((ret = scan_folder(&F->db, F->cfg.dir, s->my_short, &F->rules, &sr)) < 0) return ret;
    s->res->scan_added += sr.added;
    s->res->scan_changed += sr.changed;
    s->res->scan_deleted += sr.deleted;
    s->res->scan_skipped += sr.skipped;
    st_log("  %d new, %d changed, %d deleted, %d unchanged here%s\n",
           sr.added, sr.changed, sr.deleted, sr.unchanged,
           F->cfg.receive_only && sr.added + sr.changed + sr.deleted > 0
               ? " (not sent: receive only)" : "");
    return db_save(&F->db, F->db_path);
}

int sync_run(const sync_opts *o, sync_result *res)
{
    sess s;
    bep_hello hello;
    pb_buf b = {0};
    fld folders[MAX_FOLDERS];
    uint64_t wait_start;
    int ret, i;

    memset(&s, 0, sizeof(s));
    memset(res, 0, sizeof(*res));
    memset(&g_bep_stats, 0, sizeof(g_bep_stats));
    memset(folders, 0, sizeof(folders));
    s.o = o;
    s.res = res;
    s.conn.fd = -1;
    s.next_req_id = 1;
    s.f = folders;
    if (o->nfolders > 0) {
        s.nf = o->nfolders > MAX_FOLDERS ? MAX_FOLDERS : o->nfolders;
        for (i = 0; i < s.nf; i++) folders[i].cfg = o->folders[i];
    } else if (o->folder_id && o->dir) {
        s.nf = 1;
        folders[0].cfg.id = o->folder_id;
        folders[0].cfg.dir = o->dir;
    }
    for (i = 0; i < s.nf; i++) {
        folders[i].rules.include = folders[i].cfg.include;
        folders[i].rules.ignore = folders[i].cfg.ignore;
        folders[i].rules.ra_states = folders[i].cfg.ra_states;
        folders[i].rules.ra_auto_first = folders[i].cfg.ra_auto_first;
    }

    if (st_make_dirs(o->state_dir, 1) < 0) {
        st_log("Cannot create %s\n", o->state_dir);
        return ST_EIO;
    }
    scan_stop_requested = o->stop_requested;

    /* 1. Connect first: Syncthing's Hello tells us the real time, which
     *    the 3DS needs before it can turn file times into UTC. */
    if ((ret = open_session(&s, &hello)) < 0) goto out;

    /* 2. Local changes. */
    for (i = 0; i < s.nf; i++) {
        if ((ret = prepare_folder(&s, &folders[i])) < 0) goto out;
        if (ret == 1) { /* left out (see prepare_folder): drop it from this session */
            if (folders[i].have_db) db_free(&folders[i].db);
            memmove(&folders[i], &folders[i + 1], sizeof(folders[0]) * (size_t)(s.nf - i - 1));
            s.nf--;
            i--;
        }
    }
    ret = 0;

    /* 3. Our ClusterConfig (every folder); each folder's index goes out
     *    when theirs arrives. */
    for (i = 0; i < s.nf; i++) {
        bep_cc_args cc;
        memset(&cc, 0, sizeof(cc));
        cc.folder_id = folders[i].cfg.id;
        cc.folder_label = folders[i].cfg.label && folders[i].cfg.label[0] ? folders[i].cfg.label
                                                                          : folders[i].cfg.id;
        cc.folder_type = folders[i].cfg.receive_only ? BEP_FOLDER_RECEIVE_ONLY
                         : folders[i].cfg.send_only  ? BEP_FOLDER_SEND_ONLY
                                                     : BEP_FOLDER_SEND_RECEIVE;
        cc.their_id = s.conn.peer_id;
        cc.their_name = hello.device_name;
        cc.our_id = s.me.id;
        cc.our_name = o->device_name;
        cc.our_max_sequence = folders[i].db.max_seq;
        cc.our_index_id = folders[i].db.index_id;
        bep_enc_cluster_config(&b, &cc); /* each call adds one folder */
    }
    if ((ret = send_msg(&s, BEP_CLUSTER_CONFIG, &b)) < 0) goto out;

    status(&s, "Reading the file list");
    st_log("Reading the file list ...\n");
    while (!read_all_indexes(&s))
        if ((ret = pump_one(&s, IDLE_LIMIT_MS)) < 0) goto out;
    for (i = 0; i < s.nf; i++)
        if (folders[i].shared)
            st_log("%s: %d entries on the other side\n", folders[i].cfg.id, folders[i].nremote);

    /* 4 + 5. Pull what we need; serve what they need; until both agree. */
    wait_start = s.last_progress_ms = plat_time_ms();
    for (;;) {
        if ((ret = pull_all(&s)) < 0) goto out;
        if (peer_has_all(&s)) break;
        status(&s, "Sending our changes");
        if (plat_time_ms() - s.last_progress_ms >= PEER_WAIT_IDLE_MS ||
            plat_time_ms() - wait_start >= PEER_WAIT_TOTAL_MS) {
            st_log("Syncthing hasn't taken all of our changes yet; they'll go next time.\n");
            res->peer_incomplete = 1;
            break;
        }
        ret = pump_one(&s, PEER_WAIT_IDLE_MS);
        if (ret == ST_ETIMEOUT) continue;
        if (ret < 0) goto out;
    }

    if (o->stay_connected) {
        s.dirty = 0;
        if ((ret = stay_connected(&s)) < 0) goto out;
    }
    if (res->ignored) st_log("Left alone (outside the folder rules): %d\n", res->ignored);
    st_log("Messages received: %ld (%ld LZ4-compressed)\n",
           g_bep_stats.messages_in, g_bep_stats.compressed_in);
    if (g_bep_stats.dl_bytes > 0) {
        bep_stats *t = &g_bep_stats;
        st_log("Download timing: %llu KB in %llu ms (%llu KB/s)\n",
               (unsigned long long)(t->dl_bytes / 1024), (unsigned long long)(t->dl_us / 1000),
               (unsigned long long)(t->dl_us ? t->dl_bytes * 1000000ull / 1024 / t->dl_us : 0));
        st_log("  network %llu ms (%ld reads), decrypt+read %llu ms, lz4 %llu ms\n",
               (unsigned long long)(t->net_us / 1000), t->net_reads,
               (unsigned long long)((t->body_us > t->net_us ? t->body_us - t->net_us : 0) / 1000),
               (unsigned long long)(t->lz4_us / 1000));
        st_log("  checksum %llu ms, SD write %llu ms, screen %llu ms, requests %llu ms\n",
               (unsigned long long)(t->hash_us / 1000), (unsigned long long)(t->write_us / 1000),
               (unsigned long long)(t->ui_us / 1000), (unsigned long long)(t->send_us / 1000));
    }
    bep_enc_close(&b, "sync finished");
    send_msg(&s, BEP_CLOSE, &b);
    ret = ST_OK;
out:
    if (ret == ST_ECANCEL) {
        st_log("Stopped. Anything half-downloaded was thrown away.\n");
        bep_enc_close(&b, "stopped by the user");
        send_msg(&s, BEP_CLOSE, &b);
    }
    hung_up_hint(&s, ret);
    st_conn_close(&s.conn);
    for (i = 0; i < s.nf; i++) {
        fld *F = &folders[i];
        int j;
        if (F->have_db) db_save(&F->db, F->db_path);
        db_free(&F->db);
        for (j = 0; j < F->nremote; j++) st_file_free(F->remote[j].f);
        free(F->remote);
    }
    return ret;
}
