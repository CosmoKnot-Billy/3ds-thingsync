#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "deviceid.h"
#include "util.h"

void cfg_folder_defaults(cfg_folder *f)
{
    memset(f, 0, sizeof(*f));
    snprintf(f->type, sizeof(f->type), "sendreceive");
    snprintf(f->versioning, sizeof(f->versioning), "simple");
    f->keep = 5;
    f->rescan_s = 60;
}

void cfg_defaults(st_config *c)
{
    int i;
    memset(c, 0, sizeof(*c));
    snprintf(c->device_name, sizeof(c->device_name), "Nintendo 3DS");
    c->gui_port = 8080;
    for (i = 0; i < CFG_MAX_FOLDERS; i++) cfg_folder_defaults(&c->folders[i]);
    c->night_mode = 1;
}

static void trim(char *s)
{
    char *b = s, *e;
    while (*b == ' ' || *b == '\t') b++;
    if (b != s) memmove(s, b, strlen(b) + 1);
    e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) *--e = 0;
}

/* Values are one line: newlines are stored as \n and backslashes as \\. */
static void unescape(char *s)
{
    char *w = s;
    for (; *s; s++) {
        if (*s == '\\' && s[1] == 'n') { *w++ = '\n'; s++; }
        else if (*s == '\\' && s[1] == '\\') { *w++ = '\\'; s++; }
        else *w++ = *s;
    }
    *w = 0;
}

static void put(FILE *f, const char *key, const char *v)
{
    fprintf(f, "%s = ", key);
    for (; *v; v++) {
        if (*v == '\n') fputs("\\n", f);
        else if (*v == '\\') fputs("\\\\", f);
        else if (*v != '\r') fputc(*v, f);
    }
    fputc('\n', f);
}

#define S(dst, src) snprintf((dst), sizeof(dst), "%s", (src))

static int set_device(cfg_device *d, const char *k, const char *v)
{
    if (!strcmp(k, "id")) S(d->id, v);
    else if (!strcmp(k, "name")) S(d->name, v);
    else if (!strcmp(k, "address")) S(d->address, v);
    else if (!strcmp(k, "paused")) d->paused = atoi(v);
    else if (!strcmp(k, "host")) S(d->host, v);
    else if (!strcmp(k, "port")) S(d->port, v);
    else return 0;
    return 1;
}

static int set_folder(cfg_folder *f, const char *k, const char *v)
{
    if (!strcmp(k, "id")) S(f->id, v);
    else if (!strcmp(k, "label")) S(f->label, v);
    else if (!strcmp(k, "path")) S(f->path, v);
    else if (!strcmp(k, "type")) S(f->type, v);
    else if (!strcmp(k, "mode")) /* older files */
        S(f->type, strcmp(v, "receive-only") == 0 ? "receiveonly" : "sendreceive");
    else if (!strcmp(k, "paused")) f->paused = atoi(v);
    else if (!strcmp(k, "devices")) S(f->devices, v);
    else if (!strcmp(k, "rescan")) f->rescan_s = atoi(v);
    else if (!strcmp(k, "include")) S(f->include, v);
    else if (!strcmp(k, "ignore")) S(f->ignore, v);
    else if (!strcmp(k, "convert")) S(f->convert, v);
    else if (!strcmp(k, "app")) S(f->app, v);
    else if (!strcmp(k, "versioning")) S(f->versioning, v);
    else if (!strcmp(k, "keep")) f->keep = atoi(v);
    else if (!strcmp(k, "days")) f->days = atoi(v);
    else return 0;
    return 1;
}

/* "device3.name" -> index 2, rest "name". */
static int indexed(const char *k, const char *prefix, int max, const char **rest)
{
    size_t pl = strlen(prefix);
    char *end;
    long n;
    if (strncmp(k, prefix, pl) != 0 || k[pl] < '1' || k[pl] > '9') return -1;
    n = strtol(k + pl, &end, 10);
    if (*end != '.' || n < 1 || n > max) return -1;
    *rest = end + 1;
    return (int)n - 1;
}

int cfg_load(st_config *c, const char *path)
{
    FILE *f;
    char line[1200];
    /* older single-peer / single-folder keys */
    char peer[64] = "", host[64] = "", port[8] = "", fid[128] = "", fpath[256] = "";
    int i;

    cfg_defaults(c);
    if (!(f = fopen(path, "r"))) return 0;
    while (fgets(line, sizeof(line), f)) {
        char *eq = strchr(line, '='), *k = line, *v;
        const char *rest;
        int n;
        if (line[0] == '#' || !eq) continue;
        *eq = 0;
        v = eq + 1;
        trim(k);
        trim(v);
        unescape(v);
        if (!strcmp(k, "device_name")) S(c->device_name, v);
        else if (!strcmp(k, "gui_port")) c->gui_port = atoi(v);
        else if (!strcmp(k, "gui_password")) S(c->gui_password, v);
        else if (!strcmp(k, "auto_exit")) c->auto_exit = atoi(v);
        else if (!strcmp(k, "night_mode")) c->night_mode = atoi(v);
        else if (!strcmp(k, "peer_id")) S(peer, v);
        else if (!strcmp(k, "host")) S(host, v);
        else if (!strcmp(k, "port")) S(port, v);
        else if (!strcmp(k, "folder_id")) S(fid, v);
        else if (!strcmp(k, "folder_path")) S(fpath, v);
        else if ((n = indexed(k, "device", CFG_MAX_DEVICES, &rest)) >= 0) {
            if (set_device(&c->devices[n], rest, v) && n + 1 > c->ndevices) c->ndevices = n + 1;
        } else if ((n = indexed(k, "folder", CFG_MAX_FOLDERS, &rest)) >= 0) {
            if (set_folder(&c->folders[n], rest, v) && n + 1 > c->nfolders) c->nfolders = n + 1;
        }
    }
    fclose(f);

    /* Older files: one peer, maybe one folder. */
    if (peer[0] && !cfg_find_device(c, peer) && c->ndevices < CFG_MAX_DEVICES) {
        cfg_device *d = &c->devices[c->ndevices++];
        memset(d, 0, sizeof(*d));
        S(d->id, peer);
        S(d->name, "");
        S(d->address, "dynamic");
        S(d->host, host);
        S(d->port, port);
    }
    if (fid[0] && fpath[0] && c->nfolders == 0) {
        cfg_folder *fo = &c->folders[c->nfolders++];
        cfg_folder_defaults(fo);
        S(fo->id, fid);
        S(fo->path, fpath);
    }

    /* Drop holes (e.g. folder1 and folder3 set, folder2 not). */
    {
        int w = 0;
        for (i = 0; i < c->ndevices; i++)
            if (c->devices[i].id[0]) c->devices[w++] = c->devices[i];
        for (i = w; i < CFG_MAX_DEVICES; i++) memset(&c->devices[i], 0, sizeof(c->devices[i]));
        c->ndevices = w;
        w = 0;
        for (i = 0; i < c->nfolders; i++)
            if (c->folders[i].id[0]) c->folders[w++] = c->folders[i];
        for (i = w; i < CFG_MAX_FOLDERS; i++) cfg_folder_defaults(&c->folders[i]);
        c->nfolders = w;
    }
    for (i = 0; i < c->ndevices; i++)
        if (!c->devices[i].address[0]) S(c->devices[i].address, "dynamic");
    if (c->gui_port <= 0 || c->gui_port > 65535) c->gui_port = 8080;
    return 1;
}

int cfg_save(const st_config *c, const char *path)
{
    char tmp[600], key[40];
    FILE *f;
    int i;

    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    if (!(f = fopen(tmp, "w"))) return -1;
    fprintf(f, "# 3DS ThingSync settings. Easiest to change on the web page the app\n"
               "# shows while it's open (http://<3DS address>:%d).\n\n", c->gui_port);
    put(f, "device_name", c->device_name);
    fprintf(f, "gui_port = %d\n", c->gui_port);
    put(f, "gui_password", c->gui_password);
    fprintf(f, "auto_exit = %d\n", c->auto_exit);
    fprintf(f, "night_mode = %d\n", c->night_mode);
    for (i = 0; i < c->ndevices; i++) {
        const cfg_device *d = &c->devices[i];
        fputc('\n', f);
#define DK(name) snprintf(key, sizeof(key), "device%d." #name, i + 1)
        DK(id); put(f, key, d->id);
        DK(name); put(f, key, d->name);
        DK(address); put(f, key, d->address);
        fprintf(f, "device%d.paused = %d\n", i + 1, d->paused);
        DK(host); put(f, key, d->host);
        DK(port); put(f, key, d->port);
#undef DK
    }
    for (i = 0; i < c->nfolders; i++) {
        const cfg_folder *fo = &c->folders[i];
        fputc('\n', f);
#define FK(name) snprintf(key, sizeof(key), "folder%d." #name, i + 1)
        FK(id); put(f, key, fo->id);
        FK(label); put(f, key, fo->label);
        FK(path); put(f, key, fo->path);
        FK(type); put(f, key, fo->type);
        fprintf(f, "folder%d.paused = %d\n", i + 1, fo->paused);
        FK(devices); put(f, key, fo->devices);
        fprintf(f, "folder%d.rescan = %d\n", i + 1, fo->rescan_s);
        FK(include); put(f, key, fo->include);
        FK(ignore); put(f, key, fo->ignore);
        FK(convert); put(f, key, fo->convert);
        FK(app); put(f, key, fo->app);
        FK(versioning); put(f, key, fo->versioning);
        fprintf(f, "folder%d.keep = %d\nfolder%d.days = %d\n", i + 1, fo->keep, i + 1, fo->days);
#undef FK
    }
    if (fclose(f) != 0) {
        remove(tmp);
        return -1;
    }
    return st_replace_file(tmp, path);
}

int cfg_folder_shared_with(const cfg_folder *f, const char *device_id)
{
    const char *p = f->devices;
    if (!p[0]) return 1;
    while (*p) {
        char one[80];
        size_t n = strcspn(p, ",");
        snprintf(one, sizeof(one), "%.*s", (int)(n < 79 ? n : 79), p);
        trim(one);
        if (one[0] && st_device_id_equal(one, device_id)) return 1;
        p += n;
        if (*p == ',') p++;
    }
    return 0;
}

cfg_device *cfg_find_device(st_config *c, const char *id)
{
    int i;
    for (i = 0; i < c->ndevices; i++)
        if (st_device_id_equal(c->devices[i].id, id)) return &c->devices[i];
    return NULL;
}

cfg_folder *cfg_find_folder(st_config *c, const char *id)
{
    int i;
    for (i = 0; i < c->nfolders; i++)
        if (strcmp(c->folders[i].id, id) == 0) return &c->folders[i];
    return NULL;
}

static int one_of(const char *v, const char *const *list)
{
    for (; *list; list++)
        if (strcmp(v, *list) == 0) return 1;
    return 0;
}

int cfg_check(const st_config *c, char *why, int cap)
{
    static const char *const types[] = {"sendreceive", "sendonly", "receiveonly", NULL};
    static const char *const vers[] = {"none", "trashcan", "simple", "staggered", NULL};
    static const char *const conv[] = {"", "retroarch-states", "retroarch-states-auto-first", NULL};
    static const char *const apps[] = {"", "gpsp3d", NULL};
    int i, j;
    if (!c->device_name[0]) { snprintf(why, cap, "This device needs a name."); return -1; }
    if (c->gui_port < 1 || c->gui_port > 65535) { snprintf(why, cap, "The web page port must be 1-65535."); return -1; }
    for (i = 0; i < c->ndevices; i++) {
        const cfg_device *d = &c->devices[i];
        if (strlen(d->id) < 52) {
            snprintf(why, cap, "Device %d: that doesn't look like a Syncthing device ID.", i + 1);
            return -1;
        }
        for (j = 0; j < i; j++)
            if (st_device_id_equal(d->id, c->devices[j].id)) {
                snprintf(why, cap, "Device \"%s\" is listed twice.", d->name[0] ? d->name : d->id);
                return -1;
            }
    }
    for (i = 0; i < c->nfolders; i++) {
        const cfg_folder *f = &c->folders[i];
        const char *name = f->label[0] ? f->label : f->id;
        if (!f->id[0]) { snprintf(why, cap, "Folder %d needs a folder ID.", i + 1); return -1; }
        if (!f->path[0]) { snprintf(why, cap, "Folder \"%s\" needs a path on the SD card.", name); return -1; }
        if (strstr(f->path, "..")) { snprintf(why, cap, "Folder \"%s\": the path can't contain \"..\".", name); return -1; }
        if (!one_of(f->type, types)) { snprintf(why, cap, "Folder \"%s\": unknown folder type.", name); return -1; }
        if (!one_of(f->versioning, vers)) { snprintf(why, cap, "Folder \"%s\": unknown versioning.", name); return -1; }
        if (!one_of(f->convert, conv)) { snprintf(why, cap, "Folder \"%s\": unknown conversion.", name); return -1; }
        if (!one_of(f->app, apps)) { snprintf(why, cap, "Folder \"%s\": unknown app.", name); return -1; }
        if (f->rescan_s < 10 || f->rescan_s > 86400) { snprintf(why, cap, "Folder \"%s\": rescan must be 10-86400 seconds.", name); return -1; }
        if (f->keep < 0 || f->days < 0) { snprintf(why, cap, "Folder \"%s\": versioning numbers can't be negative.", name); return -1; }
        for (j = 0; j < i; j++)
            if (strcmp(f->id, c->folders[j].id) == 0) {
                snprintf(why, cap, "Folder ID \"%s\" is listed twice.", f->id);
                return -1;
            }
    }
    return 0;
}
