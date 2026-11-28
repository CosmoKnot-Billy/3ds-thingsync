#include "api.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../platform/platform.h"
#include "json.h"
#include "webpage.h"

/* ----------------------------------------------------------------- log */

#define LOG_KEEP 300
#define LOG_W 200

static char g_log[LOG_KEEP][LOG_W];
static long g_log_count;          /* lines ever added */
static char g_partial[LOG_W];

static void log_add(const char *line)
{
    snprintf(g_log[g_log_count % LOG_KEEP], LOG_W, "%s", line);
    g_log_count++;
}

void api_log(const char *text)
{
    for (;;) {
        const char *nl = strchr(text, '\n');
        size_t have = strlen(g_partial), n = nl ? (size_t)(nl - text) : strlen(text);
        if (have + n >= LOG_W) n = LOG_W - 1 - have;
        memcpy(g_partial + have, text, n);
        g_partial[have + n] = 0;
        if (!nl) return;
        log_add(g_partial);
        g_partial[0] = 0;
        text = nl + 1;
    }
}

/* ----------------------------------------------------------- the state */

void api_init(st_api *a, const st_config *cfg, const char *cfg_path, st_runtime *rt,
              const char *root_hint)
{
    memset(a, 0, sizeof(*a));
    a->shown = *cfg;
    a->cfg_path = cfg_path;
    a->rt = rt;
    a->root_hint = root_hint;
}

void api_config_changed(st_api *a, const st_config *cfg)
{
    if (a->rt->reload) return; /* don't undo an edit not yet applied */
    if (memcmp(&a->shown, cfg, sizeof(*cfg)) != 0) a->rev++;
    a->shown = *cfg;
}

void api_folder_state(st_api *a, const char *folder_id, const char *state)
{
    int i;
    for (i = 0; i < a->shown.nfolders; i++)
        if (strcmp(a->shown.folders[i].id, folder_id) == 0)
            snprintf(a->rt->folder_state[i], sizeof(a->rt->folder_state[i]), "%s", state);
}

void api_pending_device(st_api *a, const char *id, const char *name, const char *ip)
{
    st_runtime *rt = a->rt;
    int i;
    for (i = 0; i < rt->npending; i++)
        if (strcmp(rt->pending[i].id, id) == 0) break;
    if (i == rt->npending) {
        if (rt->npending >= API_MAX_OFFERS) return;
        rt->npending++;
    }
    snprintf(rt->pending[i].id, sizeof(rt->pending[0].id), "%s", id);
    snprintf(rt->pending[i].name, sizeof(rt->pending[0].name), "%s", name ? name : "");
    snprintf(rt->pending[i].ip, sizeof(rt->pending[0].ip), "%s", ip ? ip : "");
}

void api_offer(st_api *a, const char *folder_id, const char *label, const char *device)
{
    st_runtime *rt = a->rt;
    int i;
    for (i = 0; i < rt->noffers; i++)
        if (strcmp(rt->offers[i].id, folder_id) == 0) return;
    if (rt->noffers >= API_MAX_OFFERS) return;
    snprintf(rt->offers[rt->noffers].id, sizeof(rt->offers[0].id), "%s", folder_id);
    snprintf(rt->offers[rt->noffers].label, sizeof(rt->offers[0].label), "%s", label);
    snprintf(rt->offers[rt->noffers].device, sizeof(rt->offers[0].device), "%s", device);
    rt->noffers++;
}

/* ------------------------------------------------------------- helpers */

static void reply_json(web_resp *r, jw *w)
{
    if (w->err) {
        jw_free(w);
        r->status = 500;
        r->static_body = "{\"error\":\"out of memory\"}";
        r->len = strlen(r->static_body);
        return;
    }
    r->body = w->buf;
    r->len = w->len;
    w->buf = NULL;
}

static void reply_error(web_resp *r, int status, const char *msg)
{
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "error", msg);
    jw_end_obj(&w);
    r->status = status;
    reply_json(r, &w);
}

static void reply_ok(web_resp *r)
{
    r->static_body = "{\"ok\":true}";
    r->len = strlen(r->static_body);
}

static int b64v(int c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

/* "Basic dXNlcjpwYXNz" -> does the password part match? */
static int password_ok(const char *auth, const char *want)
{
    char out[128];
    size_t w = 0;
    unsigned acc = 0;
    int bits = 0;
    const char *p, *colon;
    if (strncmp(auth, "Basic ", 6) != 0) return 0;
    for (p = auth + 6; *p && *p != '=' && w + 1 < sizeof(out); p++) {
        int v = b64v((unsigned char)*p);
        if (v < 0) return 0;
        acc = acc << 6 | (unsigned)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out[w++] = (char)(acc >> bits & 0xFF);
        }
    }
    out[w] = 0;
    colon = strchr(out, ':');
    return colon && strcmp(colon + 1, want) == 0;
}

/* ------------------------------------------------------------ the JSON */

static void write_config(jw *w, const st_config *c, int rev)
{
    int i;
    jw_obj(w);
    jw_kint(w, "rev", rev);
    jw_kstr(w, "deviceName", c->device_name);
    jw_kint(w, "guiPort", c->gui_port);
    jw_kbool(w, "hasPassword", c->gui_password[0] != 0);
    jw_kbool(w, "autoExit", c->auto_exit);
    jw_kbool(w, "nightMode", c->night_mode);
    jw_key(w, "devices");
    jw_arr(w);
    for (i = 0; i < c->ndevices; i++) {
        const cfg_device *d = &c->devices[i];
        jw_obj(w);
        jw_kstr(w, "id", d->id);
        jw_kstr(w, "name", d->name);
        jw_kstr(w, "address", d->address);
        jw_kbool(w, "paused", d->paused);
        jw_kstr(w, "lastAddress", d->host[0] ? d->host : "");
        jw_kstr(w, "lastPort", d->port);
        jw_end_obj(w);
    }
    jw_end_arr(w);
    jw_key(w, "folders");
    jw_arr(w);
    for (i = 0; i < c->nfolders; i++) {
        const cfg_folder *f = &c->folders[i];
        jw_obj(w);
        jw_kstr(w, "id", f->id);
        jw_kstr(w, "label", f->label);
        jw_kstr(w, "path", f->path);
        jw_kstr(w, "type", f->type);
        jw_kbool(w, "paused", f->paused);
        jw_kstr(w, "devices", f->devices);
        jw_kint(w, "rescan", f->rescan_s);
        jw_kstr(w, "include", f->include);
        jw_kstr(w, "ignore", f->ignore);
        jw_kstr(w, "convert", f->convert);
        jw_kstr(w, "app", f->app);
        jw_kstr(w, "versioning", f->versioning);
        jw_kint(w, "keep", f->keep);
        jw_kint(w, "days", f->days);
        jw_end_obj(w);
    }
    jw_end_arr(w);
    jw_end_obj(w);
}

#define CP(dst, src) snprintf((dst), sizeof(dst), "%s", (src))

/* Builds a config from the page's JSON. Things the page doesn't edit
 * (password unless given, devices' last-seen addresses) come from old. */
static int read_config(const jdoc *d, const st_config *old, st_config *c, char *why, int cap)
{
    int arr, n, i;
    cfg_defaults(c);
    if (d->count < 1 || d->n[0].type != JT_OBJ) { snprintf(why, cap, "Expected an object."); return -1; }
    CP(c->device_name, json_gstr(d, 0, "deviceName", old->device_name));
    c->gui_port = (int)json_gint(d, 0, "guiPort", old->gui_port);
    c->auto_exit = json_gbool(d, 0, "autoExit", old->auto_exit);
    c->night_mode = json_gbool(d, 0, "nightMode", old->night_mode);
    if (json_get(d, 0, "password") >= 0) CP(c->gui_password, json_gstr(d, 0, "password", ""));
    else CP(c->gui_password, old->gui_password);

    arr = json_get(d, 0, "devices");
    if (arr >= 0 && d->n[arr].type == JT_ARR) {
        for (n = d->n[arr].child; n >= 0; n = d->n[n].next) {
            cfg_device *dv;
            const cfg_device *was;
            if (c->ndevices >= CFG_MAX_DEVICES) { snprintf(why, cap, "At most %d devices.", CFG_MAX_DEVICES); return -1; }
            dv = &c->devices[c->ndevices++];
            memset(dv, 0, sizeof(*dv));
            CP(dv->id, json_gstr(d, n, "id", ""));
            CP(dv->name, json_gstr(d, n, "name", ""));
            CP(dv->address, json_gstr(d, n, "address", "dynamic"));
            if (!dv->address[0]) CP(dv->address, "dynamic");
            dv->paused = json_gbool(d, n, "paused", 0);
            was = cfg_find_device((st_config *)old, dv->id);
            if (was) {
                CP(dv->host, was->host);
                CP(dv->port, was->port);
            }
        }
    }
    arr = json_get(d, 0, "folders");
    if (arr >= 0 && d->n[arr].type == JT_ARR) {
        for (n = d->n[arr].child; n >= 0; n = d->n[n].next) {
            cfg_folder *f;
            if (c->nfolders >= CFG_MAX_FOLDERS) { snprintf(why, cap, "At most %d folders.", CFG_MAX_FOLDERS); return -1; }
            f = &c->folders[c->nfolders++];
            cfg_folder_defaults(f);
            CP(f->id, json_gstr(d, n, "id", ""));
            CP(f->label, json_gstr(d, n, "label", ""));
            CP(f->path, json_gstr(d, n, "path", ""));
            CP(f->type, json_gstr(d, n, "type", "sendreceive"));
            f->paused = json_gbool(d, n, "paused", 0);
            CP(f->devices, json_gstr(d, n, "devices", ""));
            f->rescan_s = (int)json_gint(d, n, "rescan", 60);
            CP(f->include, json_gstr(d, n, "include", ""));
            CP(f->ignore, json_gstr(d, n, "ignore", ""));
            CP(f->convert, json_gstr(d, n, "convert", ""));
            CP(f->app, json_gstr(d, n, "app", ""));
            CP(f->versioning, json_gstr(d, n, "versioning", "simple"));
            f->keep = (int)json_gint(d, n, "keep", 5);
            f->days = (int)json_gint(d, n, "days", 0);
        }
    }
    /* Trim stray spaces in IDs and paths (copy-paste). */
    for (i = 0; i < c->nfolders; i++) {
        char *p = c->folders[i].path;
        size_t L = strlen(p);
        while (L > 1 && (p[L - 1] == ' ' || (p[L - 1] == '/' && p[L - 2] != ':'))) p[--L] = 0;
    }
    return cfg_check(c, why, cap);
}

static void get_status(st_api *a, web_resp *r)
{
    st_runtime *rt = a->rt;
    jw w;
    int i;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "version", rt->version);
    jw_kstr(&w, "myID", rt->my_id);
    jw_kstr(&w, "ip", rt->ip);
    jw_kstr(&w, "status", rt->status);
    jw_key(&w, "result");
    jw_arr(&w);
    for (i = 0; i < 3; i++)
        if (rt->result[i][0]) jw_str(&w, rt->result[i]);
    jw_end_arr(&w);
    jw_kint(&w, "resultKind", rt->result_kind);
    jw_kbool(&w, "connected", rt->connected);
    jw_kstr(&w, "peerName", rt->peer_name);
    jw_kstr(&w, "peerClient", rt->peer_client);
    jw_kstr(&w, "peerID", rt->peer_id);
    jw_kint(&w, "filesDone", rt->files_done);
    jw_kint(&w, "filesTotal", rt->files_total);
    jw_kint(&w, "bytesDone", rt->bytes_done);
    jw_kint(&w, "bytesTotal", rt->bytes_total);
    jw_kstr(&w, "currentFile", rt->current_file);
    jw_kint(&w, "curDone", rt->cur_done);
    jw_kint(&w, "curTotal", rt->cur_total);
    jw_kbool(&w, "pendingRestart", rt->reload);
    jw_kint(&w, "configRev", a->rev);
    jw_kbool(&w, "lastRunCrashed", rt->last_run_crashed);
    jw_key(&w, "folders");
    jw_obj(&w);
    for (i = 0; i < a->shown.nfolders; i++)
        jw_kstr(&w, a->shown.folders[i].id,
                a->shown.folders[i].paused ? "paused" : rt->folder_state[i][0] ? rt->folder_state[i] : "unknown");
    jw_end_obj(&w);
    jw_key(&w, "offers");
    jw_arr(&w);
    for (i = 0; i < rt->noffers; i++) {
        jw_obj(&w);
        jw_kstr(&w, "id", rt->offers[i].id);
        jw_kstr(&w, "label", rt->offers[i].label);
        jw_kstr(&w, "device", rt->offers[i].device);
        jw_end_obj(&w);
    }
    jw_end_arr(&w);
    jw_key(&w, "pendingDevices");
    jw_arr(&w);
    for (i = 0; i < rt->npending; i++) {
        jw_obj(&w);
        jw_kstr(&w, "id", rt->pending[i].id);
        jw_kstr(&w, "name", rt->pending[i].name);
        jw_kstr(&w, "ip", rt->pending[i].ip);
        jw_end_obj(&w);
    }
    jw_end_arr(&w);
    jw_kint(&w, "logCount", g_log_count);
    jw_end_obj(&w);
    reply_json(r, &w);
}

/* ------------------------------------------------------------ bug report
 * One text file with what's needed to look into a problem: versions,
 * settings (no password), state, this run's log and the previous run's. */
typedef struct { char *buf; size_t len, cap; int err; } tbuf;

static void tb_add(tbuf *t, const char *fmt, ...)
{
    va_list ap;
    int n;
    if (t->err) return;
    for (;;) {
        size_t room = t->cap - t->len;
        va_start(ap, fmt);
        n = vsnprintf(t->buf ? t->buf + t->len : NULL, room, fmt, ap);
        va_end(ap);
        if (n < 0) { t->err = 1; return; }
        if ((size_t)n < room) { t->len += (size_t)n; return; }
        {
            size_t nc = (t->cap ? t->cap * 2 : 16384) + (size_t)n;
            char *nb = realloc(t->buf, nc);
            if (!nb) { t->err = 1; return; }
            t->buf = nb;
            t->cap = nc;
        }
    }
}

static void get_report(st_api *a, web_resp *r)
{
    const st_config *c = &a->shown;
    const st_runtime *rt = a->rt;
    tbuf t = {0};
    long i, from;
    FILE *f;
    tb_add(&t, "3DS ThingSync bug report\n========================\n");
    tb_add(&t, "App version: %s\nRunning on: %s\nThis device: %.7s\nWeb page port: %d\n",
           rt->version, rt->platform[0] ? rt->platform : "?", rt->my_id, c->gui_port);
    tb_add(&t, "Previous run ended normally: %s\n\n", rt->last_run_crashed ? "NO (crash, freeze or power off?)" : "yes");
    tb_add(&t, "Status: %s\nConnected: %s%s%s\nLast result: %s / %s / %s\n\n", rt->status,
           rt->connected ? "yes, to " : "no", rt->connected ? rt->peer_name : "",
           rt->connected ? "" : "", rt->result[0], rt->result[1], rt->result[2]);
    tb_add(&t, "Devices (%d):\n", c->ndevices);
    for (i = 0; i < c->ndevices; i++)
        tb_add(&t, "  %ld. \"%s\" %.7s  address=%s last-seen=%s:%s%s\n", i + 1, c->devices[i].name,
               c->devices[i].id, c->devices[i].address, c->devices[i].host, c->devices[i].port,
               c->devices[i].paused ? "  PAUSED" : "");
    tb_add(&t, "Folders (%d):\n", c->nfolders);
    for (i = 0; i < c->nfolders; i++) {
        const cfg_folder *fo = &c->folders[i];
        tb_add(&t, "  %ld. \"%s\" (%s) %s  type=%s state=%s%s\n     devices=%s include=%s ignore=%s convert=%s app=%s versioning=%s keep=%d days=%d rescan=%d\n",
               i + 1, fo->label, fo->id, fo->path, fo->type,
               fo->paused ? "paused" : rt->folder_state[i][0] ? rt->folder_state[i] : "unknown",
               fo->paused ? "  PAUSED" : "", fo->devices[0] ? fo->devices : "(all)", fo->include,
               fo->ignore, fo->convert, fo->app, fo->versioning, fo->keep, fo->days, fo->rescan_s);
    }
    tb_add(&t, "Waiting offers: %d folders, %d devices\n", rt->noffers, rt->npending);
    tb_add(&t, "\n---- This run's log (newest %d lines) ----\n", LOG_KEEP);
    from = g_log_count > LOG_KEEP ? g_log_count - LOG_KEEP : 0;
    for (i = from; i < g_log_count; i++) tb_add(&t, "%s\n", g_log[i % LOG_KEEP]);
    if (rt->prev_log[0] && (f = fopen(rt->prev_log, "rb")) != NULL) {
        static char chunk[4096];
        size_t n;
        long size;
        fseek(f, 0, SEEK_END);
        size = ftell(f);
        if (size > 96 * 1024) fseek(f, size - 96 * 1024, SEEK_SET); /* its end matters most */
        else fseek(f, 0, SEEK_SET);
        tb_add(&t, "\n---- Previous run's log (%s%s) ----\n", rt->prev_log, size > 96 * 1024 ? ", last 96 KB" : "");
        while ((n = fread(chunk, 1, sizeof(chunk) - 1, f)) > 0) {
            chunk[n] = 0;
            tb_add(&t, "%s", chunk);
        }
        fclose(f);
    }
    if (t.err) {
        free(t.buf);
        reply_error(r, 500, "Out of memory making the report.");
        return;
    }
    r->ctype = "text/plain; charset=utf-8";
    r->body = t.buf;
    r->len = t.len;
    r->extra_headers = "Content-Disposition: attachment; filename=\"3DS-ThingSync-report.txt\"\r\n";
}

static void get_log(web_resp *r, const char *query)
{
    char v[32];
    long after = 0, i;
    jw w;
    if (web_query(query, "after", v, sizeof(v))) after = atol(v);
    if (after < g_log_count - LOG_KEEP) after = g_log_count - LOG_KEEP;
    if (after < 0) after = 0;
    jw_init(&w);
    jw_obj(&w);
    jw_kint(&w, "count", g_log_count);
    jw_key(&w, "lines");
    jw_arr(&w);
    for (i = after; i < g_log_count; i++) jw_str(&w, g_log[i % LOG_KEEP]);
    jw_end_arr(&w);
    jw_end_obj(&w);
    reply_json(r, &w);
}

typedef struct {
    jw *w;
    int dirs_only;
    int n;
} browse_ctx;

static int browse_one(const char *name, const plat_stat_t *st, void *ctx)
{
    browse_ctx *b = ctx;
    if (b->n >= 400) return 1;
    if (name[0] == '.') return 0; /* hidden, and macOS "._" files */
    if (st->type != PLAT_DIR && st->type != PLAT_FILE) return 0;
    jw_obj(b->w);
    jw_kstr(b->w, "name", name);
    jw_kbool(b->w, "dir", st->type == PLAT_DIR);
    if (st->type == PLAT_FILE) jw_kint(b->w, "size", st->size);
    jw_end_obj(b->w);
    b->n++;
    return 0;
}

static void get_browse(st_api *a, web_resp *r, const char *query)
{
    char path[512];
    browse_ctx b;
    jw w;
    if (!web_query(query, "path", path, sizeof(path)) || !path[0])
        snprintf(path, sizeof(path), "%s", a->root_hint ? a->root_hint : "/");
    if (strstr(path, "..")) { reply_error(r, 400, "No \"..\" in paths."); return; }
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "path", path);
    jw_key(&w, "entries");
    jw_arr(&w);
    memset(&b, 0, sizeof(b));
    b.w = &w;
    if (plat_list_dir(path, browse_one, &b) < 0) {
        jw_free(&w);
        reply_error(r, 404, "That folder doesn't exist (yet).");
        return;
    }
    jw_end_arr(&w);
    jw_end_obj(&w);
    reply_json(r, &w);
}

/* A folder removed on the page: forget its sync records (index-<id>.db
 * in the settings folder), so adding it again starts fresh. Files are
 * never touched. */
static void forget_folder(const st_api *a, const char *id)
{
    char dir[600], path[900], safe[128];
    const char *slash = strrchr(a->cfg_path, '/');
    int i;
    snprintf(dir, sizeof(dir), "%.*s", slash ? (int)(slash - a->cfg_path) : 1, slash ? a->cfg_path : ".");
    for (i = 0; id[i] && i < (int)sizeof(safe) - 1; i++)
        safe[i] = (id[i] == '/' || id[i] == '\\' || id[i] == ':') ? '_' : id[i];
    safe[i] = 0;
    snprintf(path, sizeof(path), "%s/index-%s.db", dir, safe);
    remove(path);
}

static void post_config(st_api *a, const web_req *req, web_resp *r)
{
    jdoc d;
    st_config *c;
    char why[160];
    if (json_parse(&d, req->body ? req->body : "", req->body_len) < 0) {
        reply_error(r, 400, "That isn't valid JSON.");
        return;
    }
    if (!(c = malloc(sizeof(*c)))) {
        jdoc_free(&d);
        reply_error(r, 500, "Out of memory.");
        return;
    }
    if (json_get(&d, 0, "rev") >= 0 && json_gint(&d, 0, "rev", -1) != a->rev) {
        /* Saved from a page showing old settings: it would undo newer ones. */
        reply_error(r, 409, "The settings changed since this page loaded them. "
                            "They've been reloaded: please make your change again.");
    } else if (read_config(&d, &a->shown, c, why, sizeof(why)) < 0) {
        reply_error(r, 400, why);
    } else if (cfg_save(c, a->cfg_path) < 0) {
        reply_error(r, 500, "Couldn't save config.ini on the SD card.");
    } else {
        int i, j;
        /* Offers that are now set up disappear. */
        for (i = 0, j = 0; i < a->rt->noffers; i++)
            if (!cfg_find_folder(c, a->rt->offers[i].id)) a->rt->offers[j++] = a->rt->offers[i];
        a->rt->noffers = j;
        for (i = 0, j = 0; i < a->rt->npending; i++)
            if (!cfg_find_device(c, a->rt->pending[i].id)) a->rt->pending[j++] = a->rt->pending[i];
        a->rt->npending = j;
        memset(a->rt->folder_state, 0, sizeof(a->rt->folder_state));
        for (i = 0; i < a->shown.nfolders; i++)
            if (!cfg_find_folder(c, a->shown.folders[i].id)) forget_folder(a, a->shown.folders[i].id);
        a->shown = *c;
        a->rev++;
        a->rt->reload = 1;
        reply_ok(r);
    }
    free(c);
    jdoc_free(&d);
}

/* Only answer requests addressed to us by IP, a .local name or localhost.
 * Stops "DNS rebinding": a web site pointing its own name at the 3DS so
 * the visitor's browser would let it read and change the settings. */
static int host_ok(const char *host)
{
    char h[128];
    char *colon;
    size_t n, i;
    int ip = 1;
    if (!host[0]) return 1; /* very old clients send none */
    snprintf(h, sizeof(h), "%s", host);
    if (h[0] == '[') return 1; /* IPv6 literal */
    if ((colon = strrchr(h, ':')) != NULL) *colon = 0;
    n = strlen(h);
    for (i = 0; i < n; i++) {
        h[i] = (char)tolower((unsigned char)h[i]);
        if (!isdigit((unsigned char)h[i]) && h[i] != '.') ip = 0;
    }
    if (n > 0 && h[n - 1] == '.') h[--n] = 0;
    return ip || strcmp(h, "localhost") == 0 || (n > 6 && strcmp(h + n - 6, ".local") == 0);
}

void api_handle(const web_req *req, web_resp *r, void *ctx)
{
    st_api *a = ctx;
    int post = strcmp(req->method, "POST") == 0;

    if (!host_ok(req->host)) {
        r->status = 403;
        r->ctype = "text/plain";
        r->static_body = "Open this page by the 3DS's address (e.g. http://ThingSync.local).\n";
        r->len = strlen(r->static_body);
        return;
    }

    if (a->shown.gui_password[0] && !password_ok(req->auth, a->shown.gui_password)) {
        r->status = 401;
        r->ctype = "text/plain";
        r->static_body = "Password needed\n";
        r->len = strlen(r->static_body);
        r->extra_headers = "WWW-Authenticate: Basic realm=\"3DS Sync\"\r\n";
        return;
    }
    if (strcmp(req->path, "/") == 0 || strcmp(req->path, "/index.html") == 0) {
        r->ctype = "text/html; charset=utf-8";
        r->static_body = WEB_PAGE;
        r->len = WEB_PAGE_LEN;
        return;
    }
    if (strncmp(req->path, "/api/", 5) != 0) {
        reply_error(r, 404, "Not found");
        return;
    }
    if (post && !req->api_header) {
        reply_error(r, 403, "Missing X-3DS-Sync header");
        return;
    }
    if (!post && strcmp(req->method, "GET") != 0) {
        reply_error(r, 405, "GET or POST only");
        return;
    }
    if (!post && strcmp(req->path, "/api/status") == 0) get_status(a, r);
    else if (!post && strcmp(req->path, "/api/config") == 0) {
        jw w;
        jw_init(&w);
        write_config(&w, &a->shown, a->rev);
        reply_json(r, &w);
    } else if (!post && strcmp(req->path, "/api/log") == 0) get_log(r, req->query);
    else if (!post && strcmp(req->path, "/api/report") == 0) get_report(a, r);
    else if (!post && strcmp(req->path, "/api/browse") == 0) get_browse(a, r, req->query);
    else if (post && strcmp(req->path, "/api/config") == 0) post_config(a, req, r);
    else if (post && strcmp(req->path, "/api/sync") == 0) { a->rt->want_sync = 1; reply_ok(r); }
    else if (post && strcmp(req->path, "/api/quit") == 0) { a->rt->want_quit = 1; reply_ok(r); }
    else if (post && strcmp(req->path, "/api/dismiss") == 0) {
        char id[128];
        int i, j;
        web_query(req->query, "id", id, sizeof(id));
        for (i = 0, j = 0; i < a->rt->noffers; i++)
            if (strcmp(a->rt->offers[i].id, id) != 0) a->rt->offers[j++] = a->rt->offers[i];
        a->rt->noffers = j;
        for (i = 0, j = 0; i < a->rt->npending; i++)
            if (strcmp(a->rt->pending[i].id, id) != 0) a->rt->pending[j++] = a->rt->pending[i];
        a->rt->npending = j;
        reply_ok(r);
    } else reply_error(r, 404, "Not found");
}
