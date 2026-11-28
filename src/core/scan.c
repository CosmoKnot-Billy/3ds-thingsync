#include <wolfssl/wolfcrypt/settings.h>
#include <wolfssl/wolfcrypt/hash.h>

#include "util.h"
#include "scan.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../platform/platform.h"
#include "st.h"
#include "vv.h"

#define MIN_BLOCK (128 * 1024)
#define MAX_BLOCK (16 * 1024 * 1024)
#define DESIRED_BLOCKS 2000

int (*scan_stop_requested)(void);

int32_t scan_block_size(int64_t size)
{
    int32_t bs;
    for (bs = MIN_BLOCK; bs < MAX_BLOCK; bs *= 2)
        if (size < (int64_t)DESIRED_BLOCKS * bs) break;
    return bs;
}

int scan_is_internal(const char *name)
{
    static const char *const top[] = {".stfolder", ".stignore", ".stversions"};
    const char *base = strrchr(name, '/');
    size_t i, n;

    for (i = 0; i < sizeof(top) / sizeof(top[0]); i++) {
        n = strlen(top[i]);
        if (strncmp(name, top[i], n) == 0 && (name[n] == 0 || name[n] == '/')) return 1;
    }
    base = base ? base + 1 : name;
    n = strlen(base);
    return strncmp(base, ".syncthing.", 11) == 0 && n > 15 && strcmp(base + n - 4, ".tmp") == 0;
}

/* Clutter other computers leave on SD cards: macOS "._name" copies and
 * folder files, Windows thumbnails. Never worth syncing from here. */
static int scan_is_junk(const char *base)
{
    static const char *const junk[] = {".DS_Store", ".Spotlight-V100", ".Trashes", ".fseventsd",
                                       ".TemporaryItems", "Thumbs.db", "desktop.ini"};
    size_t i;
    if (base[0] == '.' && base[1] == '_') return 1;
    for (i = 0; i < sizeof(junk) / sizeof(junk[0]); i++)
        if (strcmp(base, junk[i]) == 0) return 1;
    return 0;
}

/* Syncthing sends names in Unicode NFC. We can't normalise names without
 * Unicode tables, so a name containing combining accent marks (typical of
 * the decomposed NFD form) is skipped with a warning rather than sent in
 * the wrong form. Covers U+0300..U+036F. */
static int maybe_not_nfc(const char *name)
{
    const unsigned char *p = (const unsigned char *)name;
    for (; *p; p++)
        if ((p[0] == 0xCC && p[1] >= 0x80) || (p[0] == 0xCD && p[1] <= 0xAF && p[1] >= 0x80))
            return 1;
    return 0;
}

int scan_hash_file(const char *path, int64_t size, st_block **blocks, int *nblocks,
                   int32_t *block_size, uint8_t blocks_hash[32])
{
    int32_t bs = scan_block_size(size);
    int n = size == 0 ? 1 : (int)((size + bs - 1) / bs);
    st_block *bl = calloc((size_t)n, sizeof(*bl));
    uint8_t *buf = malloc((size_t)bs);
    FILE *fp = fopen(path, "rb");
    wc_Sha256 all;
    int i, ok = bl && buf && fp;
    int64_t off = 0;

    if (ok) wc_InitSha256(&all);
    for (i = 0; ok && i < n; i++) {
        size_t want = (size_t)(size - off < bs ? size - off : bs);
        if (fread(buf, 1, want, fp) != want) { ok = 0; break; }
        bl[i].offset = off;
        bl[i].size = (int32_t)want;
        wc_Sha256Hash(buf, (word32)want, bl[i].hash);
        wc_Sha256Update(&all, bl[i].hash, 32);
        off += (int64_t)want;
        st_idle();
    }
    if (ok && fgetc(fp) != EOF) ok = 0; /* it grew while we read it */
    if (ok) wc_Sha256Final(&all, blocks_hash);
    if (fp) fclose(fp);
    free(buf);
    if (!ok) {
        free(bl);
        return -1;
    }
    *blocks = bl;
    *nblocks = n;
    *block_size = bs;
    return 0;
}

int scan_hash_buf(const uint8_t *data, int64_t size, st_block **blocks, int *nblocks,
                  int32_t *block_size, uint8_t blocks_hash[32])
{
    int32_t bs = scan_block_size(size);
    int n = size == 0 ? 1 : (int)((size + bs - 1) / bs);
    st_block *bl = calloc((size_t)n, sizeof(*bl));
    wc_Sha256 all;
    int i;
    int64_t off = 0;
    if (!bl) return -1;
    wc_InitSha256(&all);
    for (i = 0; i < n; i++) {
        int32_t want = (int32_t)(size - off < bs ? size - off : bs);
        bl[i].offset = off;
        bl[i].size = want;
        wc_Sha256Hash(data + off, (word32)want, bl[i].hash);
        wc_Sha256Update(&all, bl[i].hash, 32);
        off += want;
    }
    wc_Sha256Final(&all, blocks_hash);
    *blocks = bl;
    *nblocks = n;
    *block_size = bs;
    return 0;
}

static st_file *new_record(const char *name, const st_file *old, uint64_t me)
{
    st_file *f = calloc(1, sizeof(*f));
    if (!f) return NULL;
    f->name = malloc(strlen(name) + 1);
    if (!f->name) { free(f); return NULL; }
    strcpy(f->name, name);
    if (old && vv_copy(&f->version, &f->nversion, old->version, old->nversion) < 0) {
        st_file_free(f);
        return NULL;
    }
    if (vv_update(&f->version, &f->nversion, me, (uint64_t)plat_unix_time()) < 0) {
        st_file_free(f);
        return NULL;
    }
    f->modified_by = me;
    f->no_permissions = 1; /* the 3DS has none; never impose ours */
    return f;
}

static int record_dir(st_db *db, const char *name, const plat_stat_t *st, uint64_t me,
                      scan_result *res)
{
    st_file *old = db_find(db, name), *f;
    if (old && !old->deleted && old->type == BEP_DIRECTORY) {
        res->unchanged++;
        return 0;
    }
    f = new_record(name, old, me);
    if (!f) return ST_ENOMEM;
    f->type = BEP_DIRECTORY;
    f->permissions = st->mode ? st->mode : 0755;
    f->mod_s = f->local_mtime_s = st->mtime_s;
    f->mod_ns = f->local_mtime_ns = st->mtime_ns;
    if (old && !old->deleted) res->changed++; else res->added++;
    return db_put(db, f);
}

static int record_file(st_db *db, const char *root, const char *name,
                       const plat_stat_t *st, uint64_t me, const st_rules *rules,
                       int force, scan_result *res)
{
    char path[1100];
    st_file *old = db_find(db, name), *f;
    st_block *blocks;
    int nblocks;
    int32_t bs;
    uint8_t bh[32];
    int64_t wire_size = st->size;
    int live = old && !old->deleted && old->type == BEP_FILE;

    if (!force && live && (old->has_local_size ? old->local_size : old->size) == st->size &&
        old->local_mtime_s == st->mtime_s && old->local_mtime_ns == st->mtime_ns) {
        res->unchanged++;
        return 0;
    }
    if (rules_disk_path(rules, root, name, path, sizeof(path)) < 0) return 0;
    if (rules_converts(rules, name)) {
        /* Stored in another form here: hash what Syncthing will get. */
        uint8_t *wire = NULL;
        size_t wn;
        if (rules_read_wire(rules, path, name, &wire, &wn) < 0 ||
            scan_hash_buf(wire, (int64_t)wn, &blocks, &nblocks, &bs, bh) < 0) {
            if (wire) free(wire);
            st_log("  ! could not read %s; will look again next time\n", name);
            res->skipped++;
            return 0;
        }
        free(wire);
        wire_size = (int64_t)wn;
    } else if (scan_hash_file(path, st->size, &blocks, &nblocks, &bs, bh) < 0) {
        st_log("  ! %s changed while being read; will look again next time\n", name);
        res->skipped++;
        return 0;
    }
    if (!force && live && old->has_blocks_hash && memcmp(old->blocks_hash, bh, 32) == 0) {
        /* Same contents, only the timestamp moved: remember it, announce nothing. */
        free(blocks);
        old->local_mtime_s = st->mtime_s;
        old->local_mtime_ns = st->mtime_ns;
        old->has_local_size = wire_size != st->size;
        old->local_size = old->has_local_size ? st->size : 0;
        res->unchanged++;
        return 0;
    }
    f = new_record(name, old, me);
    if (!f) { free(blocks); return ST_ENOMEM; }
    f->type = BEP_FILE;
    f->size = wire_size;
    if (wire_size != st->size) {
        f->has_local_size = 1;
        f->local_size = st->size;
    }
    f->permissions = st->mode ? st->mode : 0644;
    f->mod_s = f->local_mtime_s = st->mtime_s;
    f->mod_ns = f->local_mtime_ns = st->mtime_ns;
    f->blocks = blocks;
    f->nblocks = nblocks;
    f->block_size = bs;
    memcpy(f->blocks_hash, bh, 32);
    f->has_blocks_hash = 1;
    if (live && old->has_blocks_hash) {
        memcpy(f->prev_blocks_hash, old->blocks_hash, 32);
        f->has_prev_blocks_hash = 1;
    }
    if (live) res->changed++; else res->added++;
    return db_put(db, f);
}

typedef struct {
    char *name;
    plat_stat_t st;
} dent;

typedef struct {
    dent *v;
    int n, cap;
} dent_list;

static int collect(const char *name, const plat_stat_t *st, void *ctx)
{
    dent_list *l = ctx;
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 64;
        dent *nv = realloc(l->v, sizeof(*nv) * (size_t)cap);
        if (!nv) return 1;
        l->v = nv;
        l->cap = cap;
    }
    if (!(l->v[l->n].name = malloc(strlen(name) + 1))) return 1;
    strcpy(l->v[l->n].name, name);
    l->v[l->n].st = *st;
    l->n++;
    return 0;
}

static void mark_seen(st_db *db, const char *name)
{
    st_file *f = db_find(db, name);
    if (f) f->scan_seen = 1;
}

static int walk(st_db *db, const char *root, const char *rel, uint64_t me,
                const st_rules *rules, scan_result *res)
{
    char dirpath[1100];
    dent_list l = {0};
    int ret = 0, i;

    snprintf(dirpath, sizeof(dirpath), rel[0] ? "%s/%s" : "%s", root, rel);
    if (plat_list_dir(dirpath, collect, &l) < 0) {
        st_log("  ! cannot read folder %s\n", dirpath);
        return ST_EIO;
    }
    for (i = 0; i < l.n && ret >= 0; i++) {
        char name[1024];
        const plat_stat_t *st = &l.v[i].st;

        if (scan_stop_requested && scan_stop_requested()) {
            ret = ST_ECANCEL;
            break;
        }
        char dname[1024];
        if ((size_t)snprintf(dname, sizeof(dname), rel[0] ? "%s/%s" : "%s%s", rel, l.v[i].name) >= sizeof(dname))
            continue;
        if (scan_is_internal(dname) || scan_is_junk(l.v[i].name)) continue;
        /* The name Syncthing knows it by (differs for remapped states). */
        if (st->type == PLAT_FILE) {
            if (rules_wire_name(rules, dname, name, sizeof(name)) < 0) continue;
        } else {
            snprintf(name, sizeof(name), "%s", dname);
        }
        if (!rules_included(rules, name, st->type == PLAT_DIR)) continue; /* not ours: leave it alone */
        if (maybe_not_nfc(name)) {
            st_log("  ! skipping %s: its name uses decomposed accents; rename it\n", name);
            res->skipped++;
            continue;
        }
        if (st->type == PLAT_DIR) {
            ret = record_dir(db, name, st, me, res);
            mark_seen(db, name);
            if (ret >= 0) ret = walk(db, root, dname, me, rules, res);
        } else if (st->type == PLAT_FILE) {
            ret = record_file(db, root, name, st, me, rules, 0, res);
            mark_seen(db, name);
        } else {
            st_log("  - skipping %s (not a regular file or folder)\n", name);
            res->skipped++;
        }
    }
    for (i = 0; i < l.n; i++) free(l.v[i].name);
    free(l.v);
    return ret;
}

int scan_one_file(st_db *db, const char *root, const char *name, uint64_t me,
                  const st_rules *rules)
{
    char path[1100];
    plat_stat_t st;
    scan_result r = {0};
    if (rules_disk_path(rules, root, name, path, sizeof(path)) < 0) return 1;
    if (plat_stat(path, &st) < 0 || st.type != PLAT_FILE) return 1;
    return record_file(db, root, name, &st, me, rules, 1, &r);
}

int scan_folder(st_db *db, const char *root, uint64_t me, const st_rules *rules,
                scan_result *res)
{
    int i, n, ret;

    memset(res, 0, sizeof(*res));
    for (i = 0; i < db->n; i++) db->recs[i]->scan_seen = 0;
    ret = walk(db, root, "", me, rules, res);
    if (ret < 0) return ret;
    if (scan_stop_requested && scan_stop_requested()) return ST_ECANCEL;

    /* Anything recorded but no longer on disk was deleted here. */
    n = db->n;
    for (i = 0; i < n; i++) {
        st_file *old = db->recs[i], *f;
        char path[1100];
        plat_stat_t st;
        if (old->deleted || old->invalid) continue;
        /* Files outside the rules aren't ours: never announce them deleted. */
        if (!rules_included(rules, old->name, old->type == BEP_DIRECTORY)) continue;
        if (old->scan_seen) continue; /* seen during the walk: still there */
        {
            /* Clutter we once shared (before we skipped it) is withdrawn:
             * announced deleted even though it's still on the card. */
            const char *base = strrchr(old->name, '/');
            int junk = scan_is_junk(base ? base + 1 : old->name);
            if (!junk) {
                char tmp[1200];
                const char *slash;
                if (rules_disk_path(rules, root, old->name, path, sizeof(path)) < 0) continue;
                if (plat_stat(path, &st) == 0) continue;
                /* Gone, but its finished download is next to it: the app
                 * stopped (power cut?) between moving the old copy away and
                 * putting the new one in place. Not a deletion: the next
                 * sync fetches it again. */
                slash = strrchr(path, '/');
                if (slash) {
                    snprintf(tmp, sizeof(tmp), "%.*s/.syncthing.%s.tmp", (int)(slash - path), path, slash + 1);
                    if (plat_stat(tmp, &st) == 0) {
                        st_log("  ! %s is missing but its download is there; not treating it as deleted\n",
                               old->name);
                        continue;
                    }
                }
            }
        }
        f = new_record(old->name, old, me);
        if (!f) return ST_ENOMEM;
        f->type = old->type;
        f->deleted = 1;
        f->permissions = old->permissions;
        f->mod_s = plat_unix_time();
        if ((ret = db_put(db, f)) < 0) return ret;
        res->deleted++;
    }
    return 0;
}
