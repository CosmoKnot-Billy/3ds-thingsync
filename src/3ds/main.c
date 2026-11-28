/* 3DS Syncthing: the console app.
 *
 * Top screen: status. Bottom screen: log. Every run also writes a log file
 * to sdmc:/3ds/3ds-ThingSync/logs/, and when started with 3dslink the log
 * is mirrored to the Mac too (3dslink -s).
 *
 * Settings live in sdmc:/3ds/3ds-ThingSync/config.ini and are edited on the
 * web page the app serves while it's open (address on the top screen; see
 * core/api.c). First run: the Mac's Syncthing is found on the network (you
 * confirm its ID); folders it shares show up on the page as "wants to
 * share". Test builds can bake defaults in (DEV_* in the Makefile).
 */
#include <3ds.h>

#include <dirent.h>
#include <malloc.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include "../core/api.h"
#include "../core/app.h"
#include "ui.h"
#include "../core/config.h"
#include "../core/deviceid.h"
#include "../core/discover.h"
#include "../core/st.h"
#include "../core/sync.h"
#include "../core/tlsconn.h"
#include "../core/util.h"
#include "../platform/platform.h"

#ifndef APP_VERSION /* set by Makefile.3ds (VER_*) */
#define APP_VERSION "?"
#endif
#ifdef DEV_FRESH /* test build: a brand-new setup in its own folder */
#define BASE "sdmc:/3ds/3ds-ThingSync-fresh"
#else
#define BASE "sdmc:/3ds/3ds-ThingSync"
#endif
#define OLD_BASE "sdmc:/3ds/3ds-syncthing" /* before 0.5.0 beta 2 */
#define AUTO_SYNC_MS (60 * 1000) /* while open, sync again this often */
#define CONFIG_PATH BASE "/config.ini"
#define LOG_DIR BASE "/logs"
#define KEEP_LOGS 20
#define SOC_BUFFER_SIZE 0x100000

#ifndef DEV_PEER
#define DEV_PEER ""
#endif
#ifndef DEV_HOST
#define DEV_HOST ""
#endif
#ifndef DEV_PORT
#define DEV_PORT "22000"
#endif
#ifndef DEV_FOLDER
#define DEV_FOLDER ""
#endif

/* libctru's default stack is 32 KB; TLS plus our path buffers need more.
 * (A 32 KB buffer on the stack crashed the first hardware run.) */
u32 __stacksize__ = 512 * 1024;

#define CFG (g_app.cfg) /* the settings (core/config.h) */

static cfg_device *peer_dev(void)
{
    return g_app.peer >= 0 ? &CFG.devices[g_app.peer] : NULL;
}

static PrintConsole g_bottom; /* the log; the top screen is ui.c */
static LightLock g_con; /* guards the bottom console */
static FILE *g_logfile;
static int g_linked; /* started by 3dslink: mirror the log to the Mac */
static st_identity g_me;
static char g_status[96] = "Starting";
static char g_result[3][64];
static int g_result_color = 37;
static char g_overall[64];

/* ------------------------------------------------------------- logging */

static u64 g_start_ms;

/* Log lines get the seconds since the app started, to see where time goes. */
/* The bottom screen's log is also kept here, so it can be scrolled back
 * (D-pad Up/Down a line, L/R a page). */
#define LOG_LINES 400
#define LOG_COLS 40
#define LOG_ROWS 30
static char g_lines[LOG_LINES][LOG_COLS + 1];
static int g_nlines;  /* finished lines; the one being written is g_nlines */
static int g_curlen;
static int g_scroll;  /* lines scrolled back from the newest */

static void log_store(const char *t)
{
    for (; *t; t++) {
        char *cur = g_lines[g_nlines % LOG_LINES];
        if (*t == '\n' || g_curlen == LOG_COLS) {
            g_nlines++;
            g_curlen = 0;
            g_lines[g_nlines % LOG_LINES][0] = 0;
            if (*t == '\n') continue;
            cur = g_lines[g_nlines % LOG_LINES];
        }
        cur[g_curlen++] = *t;
        cur[g_curlen] = 0;
    }
}

static void log_redraw(void)
{
    int total = g_nlines + 1, end = total - g_scroll, rows = g_scroll ? LOG_ROWS - 1 : LOG_ROWS;
    int start = end - rows, i;
    if (start < 0) start = 0;
    if (start < total - LOG_LINES) start = total - LOG_LINES;
    LightLock_Lock(&g_con);
    consoleSelect(&g_bottom);
    /* Overwrite every row in place (clearing first made it flicker). */
    for (i = 0; i < LOG_ROWS; i++) {
        int line = start + i;
        printf("\x1b[%d;1H", i + 1);
        if (g_scroll && i == LOG_ROWS - 1) {
            char tag[48];
            snprintf(tag, sizeof(tag), "-- %d lines back. Down: newer --", g_scroll);
            printf("\x1b[33m%-40.40s\x1b[0m", tag);
        } else {
            printf("%-40.40s", line < end ? g_lines[line % LOG_LINES] : "");
        }
    }
    /* Leave the cursor after the newest text, so new lines continue there. */
    if (!g_scroll) printf("\x1b[%d;%dH", (end - 1 - start) + 1, g_curlen + 1);
    LightLock_Unlock(&g_con);
    gfxFlushBuffers();
}

/* D-pad Up/Down (held repeats) and L/R page through the log. */
static void log_scroll_keys(void)
{
    u32 k = hidKeysDownRepeat();
    int old = g_scroll, max = g_nlines + 1 - (LOG_ROWS - 1);
    if (k & KEY_DUP) g_scroll++;
    if (k & KEY_DDOWN) g_scroll--;
    if (k & KEY_L) g_scroll += LOG_ROWS - 2;
    if (k & KEY_R) g_scroll -= LOG_ROWS - 2;
    if (max > LOG_LINES - LOG_ROWS) max = LOG_LINES - LOG_ROWS;
    if (g_scroll > max) g_scroll = max;
    if (g_scroll < 0) g_scroll = 0;
    if (g_scroll != old) log_redraw();
}

void st_log(const char *fmt, ...)
{
    static int at_line_start = 1;
    char stamp[16] = "", text[1024];
    va_list ap;
    if (at_line_start)
        snprintf(stamp, sizeof(stamp), "[%5.1f] ", (osGetTime() - g_start_ms) / 1000.0);
    at_line_start = fmt[0] && fmt[strlen(fmt) - 1] == '\n';
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    log_store(text);
    api_log(text);
    if (g_scroll == 0) { /* showing the newest lines: just add these */
        LightLock_Lock(&g_con);
        consoleSelect(&g_bottom);
        fputs(text, stdout);
        LightLock_Unlock(&g_con);
    }
    if (g_logfile) {
        fputs(stamp, g_logfile);
        va_start(ap, fmt);
        vfprintf(g_logfile, fmt, ap);
        va_end(ap);
        fflush(g_logfile);
    }
    if (g_linked) {
        fputs(stamp, stderr);
        va_start(ap, fmt);
        vfprintf(stderr, fmt, ap);
        va_end(ap);
    }
}

static int cmp_str(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* Keeps the newest KEEP_LOGS log files (names sort by date). */
static void prune_logs(void)
{
    DIR *d = opendir(LOG_DIR);
    struct dirent *e;
    char *names[256];
    int n = 0, i;
    if (!d) return;
    while ((e = readdir(d)) != NULL && n < 256)
        if (strncmp(e->d_name, "sync-", 5) == 0) names[n++] = strdup(e->d_name);
    closedir(d);
    qsort(names, (size_t)n, sizeof(names[0]), cmp_str);
    for (i = 0; i < n; i++) {
        if (i < n - KEEP_LOGS) {
            char p[300];
            snprintf(p, sizeof(p), "%s/%s", LOG_DIR, names[i]);
            remove(p);
        }
        free(names[i]);
    }
}

static char g_prev_log[300]; /* the newest log from before this run */

static void open_log(void)
{
    char path[300], stamp[32];
    time_t t = time(NULL);
    DIR *d;
    st_make_dirs(LOG_DIR, 1);
    if ((d = opendir(LOG_DIR)) != NULL) {
        struct dirent *e;
        char best[256] = "";
        while ((e = readdir(d)) != NULL)
            if (strncmp(e->d_name, "sync-", 5) == 0 && strcmp(e->d_name, best) > 0)
                snprintf(best, sizeof(best), "%s", e->d_name);
        closedir(d);
        if (best[0]) snprintf(g_prev_log, sizeof(g_prev_log), "%s/%s", LOG_DIR, best);
    }
    strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", gmtime(&t)); /* console clock */
    snprintf(path, sizeof(path), "%s/sync-%s.txt", LOG_DIR, stamp);
    g_logfile = fopen(path, "w");
    prune_logs();
}

/* -------------------------------------------------------------- screen */

static volatile int g_busy; /* the logo spins while set */
static int g_qr_big;        /* X: the big QR code of our ID */
static void draw_top(void);
/* Night mode: lid closed -> both screens off, syncing goes on (the app
 * keeps the 3DS awake); lid open -> screens back on. Checked a few times a
 * second from the button loops. With night mode off the 3DS sleeps as usual. */
static int g_screens_off;

static void night_poll(void)
{
    static u64 last;
    u8 open = 1;
    u64 now = osGetTime();
    if (now - last < 300) return;
    last = now;
    if (R_FAILED(PTMU_GetShellState(&open))) return;
    if (!open && !g_screens_off && CFG.night_mode) {
        g_screens_off = 1;
        ui_pause(1);
        GSPLCD_PowerOffBacklight(GSPLCD_SCREEN_BOTH);
        st_log("Lid closed: screens off, still syncing (night mode).\n");
    } else if (open && g_screens_off) {
        g_screens_off = 0;
        GSPLCD_PowerOnBacklight(GSPLCD_SCREEN_BOTH);
        ui_pause(0);
        st_log("Lid open: screens on.\n");
    }
}

static int g_quit; /* START, HOME, or the system asked us to close */

/* X anywhere: show or hide the big QR code of this 3DS's ID. HOME closes
 * the app (stopping the sync safely): going to the HOME Menu with the app
 * suspended froze it, so HOME means "quit" here, as in some other apps. */
static void check_qr_key(void)
{
    night_poll();
    if (aptCheckHomePressRejected() && !g_quit) {
        st_log("HOME pressed: closing the app.\n");
        g_quit = 1;
    }
    if (hidKeysDown() & KEY_X) { /* ID QR -> page QR -> off */
        g_qr_big = (g_qr_big + 1) % 3;
        if (g_qr_big == 2 && !(g_app.rt.ip[0] && g_app.web_ok)) g_qr_big = 0;
        draw_top();
    }
}

static int g_bar_pct = -1; /* progress bar, -1 = none (label in g_overall) */

/* Fills the top screen's state and hands it to the drawing thread (ui.c). */
static void draw_top(void)
{
    ui_state u;
    memset(&u, 0, sizeof(u));
    snprintf(u.version, sizeof(u.version), "v%s", APP_VERSION);
    /* 63-character ID: split after the 4th group. */
    snprintf(u.id1, sizeof(u.id1), "%.31s", g_me.id_str);
    snprintf(u.id2, sizeof(u.id2), "%s", g_me.id_str[0] ? g_me.id_str + 32 : "");
    {
        cfg_device *d = peer_dev();
        char host[64] = "", port[8] = "";
        if (d) app_device_addr(d, host, sizeof(host), port, sizeof(port));
        snprintf(u.peer, sizeof(u.peer), "%.60s",
                 d ? (d->name[0] ? d->name : d->id) : CFG.ndevices ? "(next device)" : "(no devices yet)");
        snprintf(u.peer_addr, sizeof(u.peer_addr), "%s%s%s%s%d folder%s", host, port[0] ? ":" : "", port,
                 host[0] ? "   " : "", CFG.nfolders, CFG.nfolders == 1 ? "" : "s");
    }
    if (g_app.rt.ip[0] && g_app.web_ok)
        snprintf(u.url, sizeof(u.url), "http://%s:%d", g_app.rt.ip, CFG.gui_port);
    snprintf(u.status, sizeof(u.status), "%s", g_status);
    u.busy = g_busy;
    u.bar_pct = g_bar_pct;
    snprintf(u.bar_label, sizeof(u.bar_label), "%s", g_overall);
    memcpy(u.result, g_result, sizeof(u.result));
    u.result_color = g_result_color;
    snprintf(u.hints[0], sizeof(u.hints[0]), "A sync  B stop  X QR code  SELECT find device  START/HOME quit");
    snprintf(u.qr_text, sizeof(u.qr_text), "%s", g_me.id_str);
    u.qr_small = CFG.ndevices == 0;
    u.qr_big = g_qr_big;
    if (u.url[0]) {
        snprintf(u.qr_url, sizeof(u.qr_url), "%s", u.url);
        if (g_app.mdns_ok) snprintf(u.url2, sizeof(u.url2), "http://ThingSync.local");
    }
    ui_set(&u);
}

static void set_status(const char *text)
{
    g_busy = 0;
    snprintf(g_status, sizeof(g_status), "%s", text);
    app_note_status(text);
    draw_top();
}

static void set_busy(const char *text)
{
    set_status(text);
    g_busy = 1;
    draw_top();
}

/* A progress bar under the status line: the whole sync when several
 * files are coming, otherwise the current file. */
static int g_multi; /* several files in this sync */

static void make_bar(int pct, const char *label)
{
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    g_bar_pct = pct;
    snprintf(g_overall, sizeof(g_overall), "%d%%%s%.16s", pct, label[0] ? "  " : "", label);
}

/* Transfer progress from the engine: name, percentage, speed. */
static void on_progress(const char *what, long long done, long long total)
{
    static u64 last_draw, file_start;
    static char current[64];
    char line[96];
    u64 now = osGetTime();
    double secs;

    if (strncmp(current, what, sizeof(current) - 1) != 0) {
        snprintf(current, sizeof(current), "%s", what);
        file_start = now;
    }
    if (!g_multi && total > 0) {
        if (done >= total) g_overall[0] = 0, g_bar_pct = -1; /* finished: the bar goes away */
        else make_bar((int)(done * 100 / total), "");
    }
    if (now - last_draw < 150 && !(total > 0 && done >= total)) return;
    last_draw = now;
    secs = (now - file_start) / 1000.0;
    if (total > 0)
        snprintf(line, sizeof(line), "%.28s %3d%%  %.0f KB/s", what, (int)(done * 100 / total),
                 secs > 0.05 ? done / 1024.0 / secs : 0.0);
    else
        snprintf(line, sizeof(line), "%.28s %lld KB", what, done / 1024);
    set_busy(line);
}

static void on_overall(int files_done, int files_total, long long bytes_done, long long bytes_total)
{
    char label[24];
    g_multi = files_total > 1;
    if (!g_multi) return;
    if (files_done >= files_total) { /* all done: the bar goes away */
        g_overall[0] = 0, g_bar_pct = -1;
        return;
    }
    snprintf(label, sizeof(label), "%d/%d files", files_done, files_total);
    make_bar(bytes_total > 0 ? (int)(bytes_done * 100 / bytes_total) : 0, label);
}

static void set_result(int color, const char *a, const char *b, const char *c)
{
    g_result_color = color;
    snprintf(g_result[0], sizeof(g_result[0]), "%s", a ? a : "");
    snprintf(g_result[1], sizeof(g_result[1]), "%s", b ? b : "");
    snprintf(g_result[2], sizeof(g_result[2]), "%s", c ? c : "");
    app_note_result(color == 32 ? 1 : color == 31 ? -1 : 0, a, b, c);
    draw_top();
}

/* Waits for one of the given buttons. Returns the button, or 0 if the
 * system asked us to quit. */
/* START, HOME or the system closing the app: a sync in progress stops safely
 * (g_quit is declared above, with the HOME handling). */

static int g_cancel; /* B: stop this sync, stay in the app */

static int stop_requested(void)
{
    if (!aptMainLoop()) g_quit = 1;
    hidScanInput();
    check_qr_key();
    if (hidKeysDown() & KEY_START) g_quit = 1;
    if (hidKeysDown() & KEY_B) g_cancel = 1;
    log_scroll_keys();
    if (app_stop_requested() && g_app.rt.want_quit) g_quit = 1;
    return g_quit || g_cancel || g_app.rt.reload || g_app.rt.want_sync || g_app.rotating;
}

/* Like wait_keys, but gives up after ms (returns 0), showing a countdown
 * in the status line. */
static u32 wait_keys_for(u32 mask, u32 ms, const char *what)
{
    u64 end = osGetTime() + ms;
    int shown = -1;
    while (aptMainLoop()) {
        u32 k;
        int left = (int)((end - osGetTime() + 999) / 1000);
        if (osGetTime() >= end) return 0;
        if (left != shown) {
            char line[64];
            snprintf(line, sizeof(line), "%s in %d s  (A: now)", what, left);
            set_status(line);
            shown = left;
        }
        hidScanInput();
        check_qr_key();
        if (g_quit) return 0; /* HOME */
        log_scroll_keys();
        k = hidKeysDown() & mask;
        if (k) return k;
        app_poll();
        if (g_app.rt.want_quit) break;
        if (g_app.rt.reload || g_app.rt.want_sync || g_app.incoming) return KEY_A;
        gspWaitForVBlank();
    }
    g_quit = 1;
    return 0;
}

static u32 wait_keys(u32 mask)
{
    while (aptMainLoop()) {
        u32 k;
        hidScanInput();
        check_qr_key();
        if (g_quit) return 0; /* HOME */
        k = hidKeysDown() & mask;
        if (k) return k;
        gspWaitForVBlank();
    }
    return 0;
}

/* A simple chooser on the top screen. Returns the index, or -1 for B. */
static int choose(const char *title, const char *const *lines, int n)
{
    ui_state u;
    int sel = 0, i;
    if (n > UI_MENU_MAX) n = UI_MENU_MAX;
    memset(&u, 0, sizeof(u));
    u.menu = 1;
    u.menu_n = n;
    snprintf(u.menu_title, sizeof(u.menu_title), "%s", title);
    for (i = 0; i < n; i++) snprintf(u.menu_items[i], sizeof(u.menu_items[0]), "%s", lines[i]);
    for (;;) {
        u32 k;
        u.menu_sel = sel;
        ui_set(&u);
        k = wait_keys(KEY_UP | KEY_DOWN | KEY_A | KEY_B);
        if (k & KEY_UP) sel = (sel + n - 1) % n;
        else if (k & KEY_DOWN) sel = (sel + 1) % n;
        else {
            draw_top(); /* back to the main view */
            return (k & KEY_A) ? sel : -1;
        }
    }
}

/* -------------------------------------------------------------- config */

static void trim(char *s)
{
    char *e;
    while (*s == ' ' || *s == '\t') memmove(s, s + 1, strlen(s));
    e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) *--e = 0;
}

/* config.ini is read by app_start(). Builds with settings baked in add
 * them here, once: after that the web page owns them. */
static void load_config(void)
{
    int changed = 0;
#if defined(DEV_PRESET_GBA) || defined(DEV_PRESET_GBA_TEST)
    {
        /* A GBA setup (gpSP-3D) baked into personal builds: ROMs mirrored,
         * saves and states two-way, RetroArch states converted. A folder
         * is (re)set from here only while it has no label, i.e. until it
         * has been saved by this version or the web page. The real
         * folder IDs live in preset_local.h, which isn't published. */
        static const struct {
            const char *id, *label, *path, *type, *include, *convert, *app;
        } preset[2] = {
#ifdef DEV_PRESET_GBA
#include "preset_local.h"
#else
            {"roms", "GBA (test)", BASE "/test-gba/roms", "receiveonly", "*.gba", "", ""},
            {"saves", "GBA Saves (test)", BASE "/test-gba/roms/saves", "sendreceive",
             "*.srm;*.state;*.state?;*.state??", "retroarch-states", ""},
#endif
        };
        int i;
        for (i = 0; i < 2; i++) {
            cfg_folder *f = cfg_find_folder(&CFG, preset[i].id);
            if (f && f->label[0]) continue;
            if (!f) {
                if (CFG.nfolders >= CFG_MAX_FOLDERS) continue;
                f = &CFG.folders[CFG.nfolders++];
                cfg_folder_defaults(f);
            }
            snprintf(f->id, sizeof(f->id), "%s", preset[i].id);
            snprintf(f->label, sizeof(f->label), "%s", preset[i].label);
            snprintf(f->path, sizeof(f->path), "%s", preset[i].path);
            snprintf(f->type, sizeof(f->type), "%s", preset[i].type);
            snprintf(f->include, sizeof(f->include), "%s", preset[i].include);
            snprintf(f->convert, sizeof(f->convert), "%s", preset[i].convert);
            snprintf(f->app, sizeof(f->app), "%s", preset[i].app);
            changed = 1;
        }
    }
#endif
    /* Test builds: the test Syncthing and its folder. */
    if (CFG.ndevices == 0 && DEV_PEER[0]) {
        cfg_device *d = &CFG.devices[CFG.ndevices++];
        memset(d, 0, sizeof(*d));
        snprintf(d->id, sizeof(d->id), "%s", DEV_PEER);
        snprintf(d->address, sizeof(d->address), "dynamic");
        snprintf(d->host, sizeof(d->host), "%s", DEV_HOST);
        snprintf(d->port, sizeof(d->port), "%s", DEV_PORT);
        changed = 1;
    }
    if (CFG.nfolders == 0 && DEV_FOLDER[0]) {
        cfg_folder *f = &CFG.folders[CFG.nfolders++];
        cfg_folder_defaults(f);
        snprintf(f->id, sizeof(f->id), "%s", DEV_FOLDER);
        snprintf(f->path, sizeof(f->path), "%s/test-folder", BASE);
        changed = 1;
    }
    if (changed) app_save_config();
    app_pick_peer();
}

/* ----------------------------------------------------------- discovery */

typedef struct {
    discovered found[8];
    int n;
    const char *want; /* stop as soon as this device is heard */
} disc_ctx;

static int on_found(const discovered *d, void *ctx)
{
    disc_ctx *c = ctx;
    if (c->n < 8) c->found[c->n++] = *d;
    return c->want && st_device_id_equal(c->want, d->id);
}

/* First run: pick which Syncthing on the network to trust. */
static int setup_peer(void)
{
    disc_ctx c;
    char lines[8][120];
    const char *ptrs[8];
    int i, pick;

    memset(&c, 0, sizeof(c));
    set_busy("Looking for Syncthing on this Wi-Fi...");
    st_log("Listening for Syncthing devices for 10 seconds...\n");
    discover_run(g_me.id, 10000, on_found, &c);
    if (c.n == 0) {
        set_result(31, "No Syncthing found on this Wi-Fi.",
                   "Is Syncthing running on the other device,",
                   "3DS on the same network? Press A to retry.");
        return -1;
    }
    for (i = 0; i < c.n; i++) {
        snprintf(lines[i], sizeof(lines[i]), "%.31s\n    %s\n    at %s:%d", c.found[i].id,
                 c.found[i].id + 32, c.found[i].host, c.found[i].port);
        ptrs[i] = lines[i];
    }
    pick = choose("Which device should this 3DS sync with?\n"
                  "Compare with Syncthing on that device:\n"
                  "Actions > Show ID.", ptrs, c.n);
    if (pick < 0) return -1;
    {
        cfg_device *d = cfg_find_device(&CFG, c.found[pick].id);
        if (!d) {
            if (CFG.ndevices >= CFG_MAX_DEVICES) CFG.ndevices = CFG_MAX_DEVICES - 1;
            d = &CFG.devices[CFG.ndevices++];
            memset(d, 0, sizeof(*d));
            snprintf(d->id, sizeof(d->id), "%s", c.found[pick].id);
            snprintf(d->address, sizeof(d->address), "dynamic");
        }
        d->paused = 0;
        snprintf(d->host, sizeof(d->host), "%s", c.found[pick].host);
        snprintf(d->port, sizeof(d->port), "%d", c.found[pick].port);
        g_app.peer = (int)(d - CFG.devices) - 1; /* its turn next */
    }
    app_save_config();
    return 0;
}

/* Devices' addresses may change: listen for their announcements and
 * update every device set to "dynamic" that we hear. want: stop early
 * once this one is heard (NULL: listen the full time). */
static int refresh_hosts(const char *want)
{
    disc_ctx c;
    int i, changed = 0, heard = 0;
    memset(&c, 0, sizeof(c));
    c.want = want;
    set_busy("Looking for your devices on this Wi-Fi...");
    if (discover_run(g_me.id, 4000, on_found, &c) < 0) return 1; /* can't tell: try anyway */
    for (i = 0; i < c.n; i++) {
        cfg_device *d = cfg_find_device(&CFG, c.found[i].id);
        char port[8];
        if (want && st_device_id_equal(want, c.found[i].id)) heard = 1;
        if (!d || (d->address[0] && strcmp(d->address, "dynamic") != 0)) continue;
        snprintf(port, sizeof(port), "%d", c.found[i].port);
        if (strcmp(d->host, c.found[i].host) != 0 || strcmp(d->port, port) != 0) {
            snprintf(d->host, sizeof(d->host), "%s", c.found[i].host);
            snprintf(d->port, sizeof(d->port), "%s", port);
            changed = 1;
        }
    }
    if (changed) app_save_config();
    return heard;
}

/* ------------------------------------------------------------- options */

static char g_host[64], g_port[8];

static void ui_overall(int a, int b, long long c, long long d) { on_overall(a, b, c, d); app_note_overall(a, b, c, d); }
static void ui_progress(const char *w, long long d, long long t) { on_progress(w, d, t); app_note_progress(w, d, t); }

static int g_incoming_turn; /* this turn's device connected to us */

static void fill_opts(sync_opts *o)
{
    app_fill_opts(o);
    if (g_incoming_turn) o->incoming = &g_app.in_conn;
    o->host = g_host;
    o->port = g_port;
    o->status = set_busy;
    o->progress = ui_progress;
    o->overall = ui_overall;
    o->stop_requested = stop_requested;
    o->rescan_ms = 60 * 1000;   /* look for changes here every minute */
}

static void show_add_device_help(void)
{
    set_result(33, "That device doesn't know this 3DS yet. In its",
               "Syncthing, accept this 3DS (\"Add Device\"), or",
               "add the ID shown above. Then press A.");
}

/* ---------------------------------------------------------------- sync */

#ifdef DEV_SURVEY
/* Test build: look around the SD card (read only) to find where the GBA
 * emulator keeps ROMs and saves. Logs folders at the top, everything in
 * sdmc:/3ds/, and any folder holding GBA-looking files, with counts. */
static const char *ci_find(const char *h, const char *n)
{
    size_t ln = strlen(n);
    for (; *h; h++)
        if (strncasecmp(h, n, ln) == 0) return h;
    return NULL;
}
#define strcasestr ci_find

static int has_ext(const char *n, const char *e)
{
    size_t ln = strlen(n), le = strlen(e);
    return ln > le && strcasecmp(n + ln - le, e) == 0;
}

static void survey_dir(const char *path, int depth)
{
    DIR *d = opendir(path);
    struct dirent *e;
    int gba = 0, sav = 0, srm = 0, st = 0, other = 0, dirs = 0;
    char sample[3][80] = {"", "", ""};
    int ns = 0;
    if (!d) return;
    while ((e = readdir(d)) != NULL) {
        char sub[512];
        if (e->d_name[0] == '.') continue;
        snprintf(sub, sizeof(sub), "%s%s%s", path,
                 path[strlen(path) - 1] == '/' ? "" : "/", e->d_name);
        if (e->d_type == DT_DIR) {
            dirs++;
            if (depth == 0 || (depth == 1 && strstr(path, "/3ds")))
                st_log("  [dir] %s\n", sub);
            if (depth < 4 && strcmp(e->d_name, "Nintendo 3DS") != 0)
                survey_dir(sub, depth + 1);
            continue;
        }
        if (has_ext(e->d_name, ".gba") || has_ext(e->d_name, ".zip")) gba++;
        else if (has_ext(e->d_name, ".sav")) sav++;
        else if (has_ext(e->d_name, ".srm")) srm++;
        else if (strcasestr(e->d_name, ".st") || strcasestr(e->d_name, ".state")) st++;
        else other++;
        if ((has_ext(e->d_name, ".sav") || has_ext(e->d_name, ".srm") ||
             strcasestr(e->d_name, ".st")) && ns < 3)
            snprintf(sample[ns++], sizeof(sample[0]), "%.79s", e->d_name);
    }
    closedir(d);
    if (gba || sav || srm || st || strcasestr(path, "gba") || strcasestr(path, "gpsp")) {
        int i;
        st_log("%s: %d rom, %d .sav, %d .srm, %d state, %d other, %d dirs\n",
               path, gba, sav, srm, st, other, dirs);
        for (i = 0; i < ns; i++) st_log("    e.g. %s\n", sample[i]);
    }
}
#endif

/* ------------------------------------------------------- other apps
 * folderN.app = gpsp3d: gpSP-3D keeps saves and states in save_dir= of
 * its settings file. Point it at the synced folder (once; the old settings
 * file is kept in backups/). gpSP-3D itself picks up saves that were next
 * to the ROMs the first time each game saves. */
#define GPSP3D_CFG "sdmc:/3ds/gpsp3d/gpsp3d.cfg"

static void gpsp3d_use_save_dir(const char *dir)
{
    FILE *f = fopen(GPSP3D_CFG, "r");
    char *buf, line[600], bak[300], tmp[300], stampbuf[32];
    size_t cap = 16384, len = 0;
    int found = 0, same = 0;
    time_t t = time(NULL);
    if (!f) {
        st_log("gpSP-3D settings not found (%s); start gpSP-3D once first\n", GPSP3D_CFG);
        return;
    }
    if (!(buf = malloc(cap))) { fclose(f); return; }
    buf[0] = 0;
    while (fgets(line, sizeof(line), f)) {
        size_t n;
        if (strncmp(line, "save_dir=", 9) == 0) {
            char cur[600];
            snprintf(cur, sizeof(cur), "%s", line + 9);
            trim(cur);
            found = 1;
            same = strcmp(cur, dir) == 0;
            snprintf(line, sizeof(line), "save_dir=%s\n", dir);
        }
        n = strlen(line);
        if (len + n + 1 >= cap) break;
        memcpy(buf + len, line, n + 1);
        len += n;
    }
    fclose(f);
    if (same) { free(buf); return; }
    if (!found && len + strlen(dir) + 12 < cap)
        len += (size_t)sprintf(buf + len, "save_dir=%s\n", dir);
    /* Keep the old settings file, then write the new one. */
    strftime(stampbuf, sizeof(stampbuf), "%Y%m%d-%H%M%S", gmtime(&t));
    snprintf(bak, sizeof(bak), "%s/backups/gpsp3d.cfg~%s", BASE, stampbuf);
    st_make_dirs(bak, 0);
    {
        FILE *in = fopen(GPSP3D_CFG, "rb"), *out = fopen(bak, "wb");
        int c, ok = in && out;
        while (ok && (c = fgetc(in)) != EOF) fputc(c, out);
        if (in) fclose(in);
        if (out && fclose(out) != 0) ok = 0;
        if (!ok) {
            st_log("Could not back up gpSP-3D's settings; not changing them\n");
            free(buf);
            return;
        }
    }
    snprintf(tmp, sizeof(tmp), "%s.tmp", GPSP3D_CFG);
    f = fopen(tmp, "wb");
    if (!f || fwrite(buf, 1, len, f) != len || fclose(f) != 0 || st_replace_file(tmp, GPSP3D_CFG) != 0) {
        if (f) remove(tmp);
        st_log("Could not update gpSP-3D's settings\n");
    } else {
        st_log("gpSP-3D now keeps saves in %s (old settings in backups/)\n", dir);
    }
    free(buf);
}

static void prepare_apps(void)
{
    int i;
    for (i = 0; i < CFG.nfolders; i++)
        if (strcmp(CFG.folders[i].app, "gpsp3d") == 0 && CFG.folders[i].path[0] && !CFG.folders[i].paused)
            gpsp3d_use_save_dir(CFG.folders[i].path);
}

/* One turn with one device. Returns 1 to start the next turn right away. */
static int do_sync(void)
{
    sync_opts o;
    sync_result r;
    char a[64], b[64], c[64];
    u64 t0 = osGetTime();
    int ret, turn;

    set_result(37, "", "", "");
    turn = app_begin_turn(g_host, sizeof(g_host), g_port, sizeof(g_port));
    if (turn == -3) { /* no addresses yet: listen for them */
        refresh_hosts(NULL);
        turn = app_begin_turn(g_host, sizeof(g_host), g_port, sizeof(g_port));
    }
    {
        /* A device found by itself ("dynamic") is called only if it answers
         * on the Wi-Fi right now: calling one that's asleep or off makes
         * the 3DS wait minutes. Otherwise skip to the next device. */
        int tries = CFG.ndevices;
        while (turn == 0 && tries-- > 0 && strcmp(peer_dev()->address, "dynamic") == 0) {
            const cfg_device *d = peer_dev();
            if (refresh_hosts(d->id)) {
                app_device_addr(d, g_host, sizeof(g_host), g_port, sizeof(g_port));
                break;
            }
            st_log("%s isn't on this Wi-Fi right now; trying the next device.\n",
                   d->name[0] ? d->name : d->id);
            turn = tries > 0 ? app_begin_turn(g_host, sizeof(g_host), g_port, sizeof(g_port)) : -3;
        }
        if (turn == 0 && tries < 0) turn = -3;
    }
    if (turn == -1) {
        set_result(33, "No devices yet. In Syncthing on your computer,",
                   "Add Remote Device with this 3DS's ID (above),",
                   "or press SELECT to find computers on this Wi-Fi.");
        set_status("Waiting for devices");
        return 0;
    }
    if (turn == -2) {
        set_result(33, "Every device is paused.", "Resume one on the web page.", "");
        set_status("Waiting for you");
        return 0;
    }
    if (turn == -3) {
        set_result(33, "Waiting for your devices to connect.",
                   "(None heard on this Wi-Fi yet. Is Syncthing",
                   "running on them?)");
        set_status("Waiting for devices");
        return 0;
    }
    g_incoming_turn = turn == 1;
    draw_top();
    if (CFG.nfolders == 0)
        st_log("No folders yet: folders other devices share appear on the web page.\n");
    prepare_apps();

#ifdef DEV_TEST_FILE
    {
        /* Test builds: change a file on this side every run, to check the
         * 3DS -> Mac direction. Only ever inside the test folder. */
        char p[600];
        FILE *f;
        time_t t = time(NULL);
        if (CFG.nfolders == 0) goto no_test_file;
        snprintf(p, sizeof(p), "%s/made-on-3ds.txt", CFG.folders[0].path);
        st_make_dirs(p, 0);
        if ((f = fopen(p, "a")) != NULL) {
            fprintf(f, "3DS run at console time %lld\n", (long long)t);
            fclose(f);
        }
    }
no_test_file:
#endif
    fill_opts(&o);
    g_overall[0] = 0, g_bar_pct = -1;
    g_multi = 0;
    g_cancel = 0;
    g_app.rotating = 0;
    ret = sync_run(&o, &r);
    g_overall[0] = 0, g_bar_pct = -1;
    st_log("Took %.1f s\n", (osGetTime() - t0) / 1000.0);
    if (g_app.rotating && !g_quit && !g_cancel) {
        g_app.rotating = 0;
        app_note_disconnected();
        set_result(37, "Up to date. Next device's turn...", "", "");
        return 1;
    }
    g_app.rotating = 0;

    if (r.unknown_device) {
        show_add_device_help();
        set_status("Waiting for you");
        return 0;
    }
    app_note_disconnected();
    if ((ret == ST_ECANCEL || ret == 0) && (g_app.rt.reload || g_app.rt.want_sync)) {
        set_result(37, g_app.rt.reload ? "Using the new settings..." : "Syncing again...", "", "");
        return 0; /* the main loop sees reload/want_sync */
    }
    if (ret == ST_ECANCEL || (g_cancel && !g_quit)) {
        set_result(33, "Stopped (B).", "A: sync again now", "");
        set_status("Stopped");
        return 0;
    }
    if (ret == ST_ECONFIG && !r.not_shared) {
        set_result(33, "The folders are paused in Syncthing.",
                   "On the other device: Resume each folder.", "");
        set_status("Waiting for you");
        return 0;
    }
    if (r.not_shared && ret != 0) {
        set_result(33, "This folder isn't shared with this 3DS.",
                   "On the other device: edit the folder, Sharing,",
                   "tick this 3DS. Then press A.");
        set_status("Waiting for you");
        return 0;
    }
    snprintf(a, sizeof(a), "Sent: %d new, %d changed, %d deleted",
             r.scan_added, r.scan_changed, r.scan_deleted);
    snprintf(b, sizeof(b), "Got: %d files, %d deleted, %d conflicts",
             r.pulled, r.deleted, r.conflicts);
    if (ret == 0 && r.failed == 0 && !r.peer_incomplete) {
        snprintf(c, sizeof(c), "All in sync (%.1f s).", (osGetTime() - t0) / 1000.0);
        set_result(32, a, b, c);
        set_status("DONE");
    } else {
        snprintf(c, sizeof(c), "%d problems. See the log below.", r.failed + (ret != 0));
        set_result(31, a, b, c);
        set_status(ret != 0 ? "Stopped: see the log" : "Finished with problems");
    }
    return 0;
}

/* SELECT: look for computers running Syncthing on this Wi-Fi and add
 * one (devices can also connect to us, or be added on the web page). */
static void find_device(void)
{
    char status[sizeof(g_status)];
    snprintf(status, sizeof(status), "%s", g_status);
    if (setup_peer() == 0) {
        st_log("Device added; syncing with it next.\n");
        set_result(37, "", "", "");
    } else {
        set_status(status);
    }
}

int main(void)
{
    u32 *soc_buf;
    bool is_new = false;
    u32 wifi = 0;
    Result rc;

    g_start_ms = osGetTime();
    LightLock_Init(&g_con);
    gfxInitDefault();
    consoleInit(GFX_BOTTOM, &g_bottom);
    consoleSelect(&g_bottom);
    ui_start();
    hidSetRepeatParameters(30, 6); /* held D-pad: start repeating after ~0.5 s */
#ifdef DEV_OLD3DS
    osSetSpeedupEnable(false); /* test build: run at Old 3DS speed */
#else
    osSetSpeedupEnable(true); /* New 3DS: faster CPU. Old 3DS: no effect. */
#endif
    aptSetSleepAllowed(false); /* until the settings say (night mode) */
    ptmuInit();
    gspLcdInit();
    aptSetHomeAllowed(false); /* HOME = close the app (see check_qr_key) */

    {
        /* The app's folder was renamed: move the old one over (keeps this
         * 3DS's identity, settings and sync records). */
        struct stat ost;
        if (stat(BASE, &ost) != 0 && stat(OLD_BASE, &ost) == 0) rename(OLD_BASE, BASE);
    }
    open_log();
    APT_CheckNew3DS(&is_new);
    st_log("3DS ThingSync %s on %s 3DS\n", APP_VERSION, is_new ? "New" : "Old");
#ifdef DEV_OLD3DS
    st_log("Test build: New 3DS speed-up OFF (Old 3DS speed)\n");
#endif

    if (R_FAILED(rc = psInit())) {
        st_log("Random source unavailable (%08lX)\n", rc);
        set_status("Can't start: no random source");
        wait_keys(KEY_START);
        goto out_gfx;
    }
    soc_buf = memalign(0x1000, SOC_BUFFER_SIZE);
    if (!soc_buf || R_FAILED(rc = socInit(soc_buf, SOC_BUFFER_SIZE))) {
        st_log("Network unavailable (%08lX)\n", rc);
        set_status("Can't start the network");
        wait_keys(KEY_START);
        goto out_ps;
    }
    if (__3dslink_host.s_addr != 0 && link3dsConnectToHost(false, true) >= 0) {
        g_linked = 1;
        st_log("Log mirrored to the Mac (3dslink)\n");
    }
    acInit();

    st_make_dirs(BASE, 1);
    if (st_identity_load_or_create(&g_me, BASE) < 0) {
        set_status("Can't make or read this 3DS's identity");
        wait_keys(KEY_START);
        goto out;
    }
    app_start(BASE, APP_VERSION, g_me.id_str, 0, "sdmc:/");
    app_listen(&g_me, 22000);
    snprintf(g_app.rt.platform, sizeof(g_app.rt.platform), "%s 3DS", is_new ? "New" : "Old");
    snprintf(g_app.rt.prev_log, sizeof(g_app.rt.prev_log), "%s", g_prev_log);
    load_config();
    aptSetSleepAllowed(!CFG.night_mode); /* night mode keeps it awake, lid closed */
    {
        struct stat ist;
        if (stat("sdmc:/3ds/3DS-ThingSync.3dsx", &ist) == 0)
            st_log("Installed copy: sdmc:/3ds/3DS-ThingSync.3dsx (%ld bytes)\n", (long)ist.st_size);
        else
            st_log("No installed copy in sdmc:/3ds/ yet\n");
    }
    {
        FS_ArchiveResource ar;
        if (R_SUCCEEDED(FSUSER_GetArchiveResource(&ar, SYSTEM_MEDIATYPE_SD)))
            st_log("SD card: %llu MB free\n",
                   (unsigned long long)ar.freeClusters * ar.clusterSize / (1024 * 1024));
    }
#ifdef DEV_SURVEY
    st_log("SD card survey (read only):\n");
    survey_dir("sdmc:/", 0);
    st_log("Survey done.\n");
#endif
    st_log("This 3DS: %s\n", g_me.id_str);
    {
        /* How does this console report file times? (Checked on hardware.) */
        FILE *f = fopen(BASE "/.timecheck", "w");
        u64 mt = 0;
        if (f) { fputs("x", f); fclose(f); }
        archive_getmtime(BASE "/.timecheck", &mt);
        st_log("Clock %lld, new file time %llu\n", (long long)time(NULL), (unsigned long long)mt);
        remove(BASE "/.timecheck");
    }
    set_status("Press A to sync");
    draw_top();
    g_app.peer = -1; /* the first turn goes to the first device */

    for (;;) {
        u32 k;
        if (app_reload_if_needed()) {
            aptSetSleepAllowed(!CFG.night_mode);
            app_pick_peer();
            prepare_apps();
            draw_top();
        }
        g_app.rt.want_sync = 0;
        if (R_SUCCEEDED(ACU_GetWifiStatus(&wifi)) && wifi == 0) {
            set_result(31, "Wi-Fi is off or not connected.", "Turn it on, then press A.", "");
        } else if (do_sync()) {
            continue; /* next device's turn */
        }
        if (g_quit || g_app.rt.want_quit) break;
        if (g_app.rt.reload || g_app.rt.want_sync) continue;
        if (CFG.auto_exit && g_result_color == 32) {
            st_log("In sync; back to the HOME Menu (auto exit is on).\n");
            break;
        }
        /* Keep syncing while the app is open, like Syncthing everywhere
         * else: again every minute, or now with A. */
        for (;;) {
            k = wait_keys_for(KEY_A | KEY_START | KEY_SELECT, AUTO_SYNC_MS, "Next sync");
            if (k == 0) k = g_quit ? KEY_START : KEY_A;
            if (k != KEY_SELECT) break;
            find_device();
        }
        if (k != KEY_A) break;
    }

    app_stop(); /* a normal exit (not a crash) */
out:
    acExit();
    socExit();
out_ps:
    psExit();
out_gfx:
    ui_stop();
    if (g_screens_off) GSPLCD_PowerOnBacklight(GSPLCD_SCREEN_BOTH);
    gspLcdExit();
    ptmuExit();
    aptSetSleepAllowed(true);
    if (g_logfile) fclose(g_logfile);
    gfxExit();
    return 0;
}
