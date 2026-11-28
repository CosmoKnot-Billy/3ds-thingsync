#include "util.h"
#include "app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../platform/platform.h"
#include "st.h"
#include "bep.h"
#include "discover.h"
#include "mdns.h"

#define TURN_IDLE_MS 30000  /* up to date this long: next device's turn */
#define ANNOUNCE_MS 30000

app_state g_app;

#define CP(dst, src) snprintf((dst), sizeof(dst), "%s", (src))

int app_start(const char *state_dir, const char *version, const char *my_id, int loopback,
              const char *browse_root)
{
    memset(&g_app, 0, sizeof(g_app));
    g_app.peer = -1;
    g_app.web.fd = -1;
    g_app.bep_fd = -1;
    g_app.in_conn.fd = -1;
    CP(g_app.state_dir, state_dir);
    snprintf(g_app.cfg_path, sizeof(g_app.cfg_path), "%s/config.ini", state_dir);
    if (cfg_load(&g_app.cfg, g_app.cfg_path) < 0) st_log("Could not read config.ini\n");
    CP(g_app.rt.version, version);
    CP(g_app.rt.my_id, my_id);
    CP(g_app.rt.status, "Starting");
    {
        /* A marker file exists while the app runs; still there at start =
         * the last run didn't end normally. */
        char flag[700];
        FILE *f;
        snprintf(flag, sizeof(flag), "%s/running.flag", state_dir);
        if ((f = fopen(flag, "rb")) != NULL) {
            fclose(f);
            g_app.rt.last_run_crashed = 1;
        }
        if ((f = fopen(flag, "wb")) != NULL) fclose(f);
    }
    st_idle_hook = app_poll;
    plat_local_ip(g_app.rt.ip, sizeof(g_app.rt.ip));
    if (getenv("ST_DEMO_IP")) CP(g_app.rt.ip, getenv("ST_DEMO_IP")); /* screenshots: no real address */
    api_init(&g_app.api, &g_app.cfg, g_app.cfg_path, &g_app.rt, browse_root);
    g_app.web80.fd = -1;
    if (!loopback) {
        /* Also on the standard web port, so "http://ThingSync.local" works
         * without ":8080", and answer that name on the LAN (mDNS). */
        if (g_app.cfg.gui_port != 80 && web_start(&g_app.web80, 80, 0, api_handle, &g_app.api) == 0)
            g_app.web80_ok = 1;
        if (mdns_start() == 0) g_app.mdns_ok = 1;
    }
    if (web_start(&g_app.web, g_app.cfg.gui_port, loopback, api_handle, &g_app.api) == 0) {
        g_app.web_ok = 1;
        if (g_app.rt.last_run_crashed)
            st_log("Note: the last run didn't end normally (crash, freeze or power off?).\n"
                   "If that was a problem, use \"Download bug report\" on the web page.\n");
        st_log("Web page: http://%s:%d\n", g_app.rt.ip[0] ? g_app.rt.ip : "127.0.0.1",
               g_app.cfg.gui_port);
    } else {
        st_log("The web page couldn't start (port %d busy?)\n", g_app.cfg.gui_port);
    }
    return 0;
}

void app_listen(const st_identity *me, int bep_port)
{
    g_app.me = me;
    if (bep_port <= 0) return;
    g_app.bep_fd = plat_tcp_listen(bep_port, 0);
    if (g_app.bep_fd < 0) {
        st_log("Can't accept connections on port %d (in use?); connecting out only.\n", bep_port);
        return;
    }
    discover_set_port(bep_port);
    st_log("Other devices can connect to this one on port %d.\n", bep_port);
}

static int active_devices(void)
{
    int i, n = 0;
    for (i = 0; i < g_app.cfg.ndevices; i++) n += !g_app.cfg.devices[i].paused;
    return n;
}

int app_should_rotate(void)
{
    uint64_t now = plat_time_ms();
    if (!g_app.idle_since) return 0; /* busy, or not connected: never cut a transfer */
    if (g_app.incoming) return 1;    /* someone is knocking: answer while it waits */
    return active_devices() > 1 && now - g_app.idle_since > TURN_IDLE_MS;
}

/* Answers a knock: TLS, then who is it? 1 = a known device (g_app.peer set). */
static int take_incoming(void)
{
    char ip[64] = "";
    int fd, i;
    cfg_device *d;
    g_app.incoming = 0;
    if (g_app.bep_fd < 0 || !g_app.me) return 0;
    fd = plat_tcp_accept(g_app.bep_fd, ip, sizeof(ip));
    if (fd < 0) return 0;
    if (st_conn_accept(&g_app.in_conn, g_app.me, fd) < 0) {
        st_log("A device at %s tried to connect, but the handshake failed.\n", ip);
        return 0;
    }
    d = cfg_find_device(&g_app.cfg, g_app.in_conn.peer_id_str);
    if (!d) {
        bep_hello h;
        memset(&h, 0, sizeof(h));
        bep_recv_hello(&g_app.in_conn, &h); /* for its name; may fail, that's fine */
        api_pending_device(&g_app.api, g_app.in_conn.peer_id_str, h.device_name, ip);
        st_log("Device \"%s\" (%.7s, at %s) wants to connect: add it on the web page.\n",
               h.device_name[0] ? h.device_name : "?", g_app.in_conn.peer_id_str, ip);
        st_conn_close(&g_app.in_conn);
        return 0;
    }
    if (d->paused) {
        st_log("%s connected, but it's paused here.\n", d->name[0] ? d->name : d->id);
        st_conn_close(&g_app.in_conn);
        return 0;
    }
    i = (int)(d - g_app.cfg.devices);
    g_app.peer = i;
    CP(g_app.rt.peer_id, d->id);
    if (strcmp(d->host, ip) != 0) { /* remember where it is, to call it later */
        CP(d->host, ip);
        if (!d->port[0]) CP(d->port, "22000");
        app_save_config();
    }
    return 1;
}

int app_begin_turn(char *host, int hcap, char *port, int pcap)
{
    int i, n = g_app.cfg.ndevices, any_active = 0;
    if (g_app.in_conn.ssl) st_conn_close(&g_app.in_conn); /* unused from before */
    if ((g_app.incoming || (g_app.bep_fd >= 0 && plat_wait_readable(g_app.bep_fd, 0) > 0)) &&
        take_incoming())
        return 1;
    if (n == 0) return -1;
    for (i = 1; i <= n; i++) { /* the next device after the last one */
        int k = ((g_app.peer < 0 ? -1 : g_app.peer) + i) % n;
        cfg_device *d = &g_app.cfg.devices[k];
        if (d->paused) continue;
        any_active = 1;
        if (app_device_addr(d, host, hcap, port, pcap) < 0) continue;
        g_app.peer = k;
        CP(g_app.rt.peer_id, d->id);
        return 0;
    }
    return any_active ? -3 : -2;
}

void app_stop(void)
{
    char flag[700];
    snprintf(flag, sizeof(flag), "%s/running.flag", g_app.state_dir);
    remove(flag);
    web_stop(&g_app.web);
    if (g_app.web80_ok) web_stop(&g_app.web80);
    mdns_stop();
}

void app_poll(void)
{
    static uint64_t last_ip;
    static int busy;
    if (busy) return; /* (called again from inside a long wait) */
    busy = 1;
    if (g_app.web_ok) web_poll(&g_app.web, 0);
    if (g_app.web80_ok) web_poll(&g_app.web80, 0);
    if (g_app.mdns_ok) mdns_poll(g_app.rt.ip);
    if (g_app.bep_fd >= 0) {
        if (!g_app.incoming && plat_wait_readable(g_app.bep_fd, 0) > 0) g_app.incoming = 1;
        if (g_app.me && plat_time_ms() - g_app.last_announce > ANNOUNCE_MS) {
            g_app.last_announce = plat_time_ms();
            discover_announce(g_app.me->id);
        }
    }
    if (plat_time_ms() - last_ip > 10000) { /* Wi-Fi may come and go */
        last_ip = plat_time_ms();
        if (!getenv("ST_DEMO_IP")) plat_local_ip(g_app.rt.ip, sizeof(g_app.rt.ip));
    }
    busy = 0;
}

int app_reload_if_needed(void)
{
    if (!g_app.rt.reload) return 0;
    if (cfg_load(&g_app.cfg, g_app.cfg_path) < 0) st_log("Could not read config.ini\n");
    g_app.rt.reload = 0;
    api_config_changed(&g_app.api, &g_app.cfg);
    st_log("Settings changed on the web page; using them now.\n");
    return 1;
}

void app_save_config(void)
{
    if (cfg_save(&g_app.cfg, g_app.cfg_path) < 0) st_log("Could not save config.ini\n");
    api_config_changed(&g_app.api, &g_app.cfg);
}

int app_pick_peer(void)
{
    int i;
    g_app.peer = -1;
    for (i = 0; i < g_app.cfg.ndevices; i++)
        if (!g_app.cfg.devices[i].paused) {
            g_app.peer = i;
            break;
        }
    if (g_app.peer >= 0) CP(g_app.rt.peer_id, g_app.cfg.devices[g_app.peer].id);
    return g_app.peer;
}

int app_device_addr(const cfg_device *d, char *host, int hcap, char *port, int pcap)
{
    if (d->address[0] && strcmp(d->address, "dynamic") != 0) {
        const char *a = d->address, *colon;
        if (strncmp(a, "tcp://", 6) == 0) a += 6;
        colon = strrchr(a, ':');
        if (colon) {
            snprintf(host, (size_t)hcap, "%.*s", (int)(colon - a), a);
            snprintf(port, (size_t)pcap, "%s", colon + 1);
        } else {
            snprintf(host, (size_t)hcap, "%s", a);
            snprintf(port, (size_t)pcap, "22000");
        }
        return 0;
    }
    if (!d->host[0]) return -1;
    snprintf(host, (size_t)hcap, "%s", d->host);
    snprintf(port, (size_t)pcap, "%s", d->port[0] ? d->port : "22000");
    return 0;
}

/* ---------------------------------------------------- engine callbacks */

int app_stop_requested(void)
{
    app_poll();
    if (app_should_rotate()) g_app.rotating = 1;
    return g_app.rt.reload || g_app.rt.want_quit || g_app.rt.want_sync || g_app.rotating;
}

void app_note_status(const char *text)
{
    CP(g_app.rt.status, text);
    if (!strstr(text, "up to date")) g_app.idle_since = 0;
    else if (!g_app.idle_since) g_app.idle_since = plat_time_ms();
}

void app_note_progress(const char *what, long long done, long long total)
{
    CP(g_app.rt.current_file, what ? what : "");
    g_app.rt.cur_done = done;
    g_app.rt.cur_total = total;
}

void app_note_overall(int files_done, int files_total, long long bytes_done, long long bytes_total)
{
    g_app.rt.files_done = files_done;
    g_app.rt.files_total = files_total;
    g_app.rt.bytes_done = bytes_done;
    g_app.rt.bytes_total = bytes_total;
}

void app_note_result(int kind, const char *a, const char *b, const char *c)
{
    g_app.rt.result_kind = kind;
    CP(g_app.rt.result[0], a ? a : "");
    CP(g_app.rt.result[1], b ? b : "");
    CP(g_app.rt.result[2], c ? c : "");
}

void app_note_disconnected(void)
{
    g_app.rt.connected = 0;
    g_app.idle_since = 0;
    g_app.rt.files_total = g_app.rt.files_done = 0;
    g_app.rt.current_file[0] = 0;
}

static void on_folder_state(const char *id, const char *state)
{
    api_folder_state(&g_app.api, id, state);
}

static void on_offered(const char *id, const char *label)
{
    /* A folder we already have but paused isn't in our list to the other
     * side, so it looks new to the engine. It isn't: say nothing. */
    if (cfg_find_folder(&g_app.cfg, id)) return;
    api_offer(&g_app.api, id, label, g_app.peer >= 0 ? g_app.cfg.devices[g_app.peer].id : "");
    st_log("%s wants to share folder \"%s\" (%s): add it on the web page.\n",
           g_app.peer >= 0 && g_app.cfg.devices[g_app.peer].name[0] ? g_app.cfg.devices[g_app.peer].name
                                                                    : "The other device",
           label, id);
}

static void on_connected(const char *name, const char *client, const char *version)
{
    g_app.rt.connected = 1;
    CP(g_app.rt.peer_name, name);
    snprintf(g_app.rt.peer_client, sizeof(g_app.rt.peer_client), "%s %s", client, version);
    /* Remember its name if we didn't have one. */
    if (g_app.peer >= 0 && !g_app.cfg.devices[g_app.peer].name[0] && name[0]) {
        CP(g_app.cfg.devices[g_app.peer].name, name);
        app_save_config();
    }
}

void app_fill_opts(sync_opts *o)
{
    const cfg_device *d = g_app.peer >= 0 ? &g_app.cfg.devices[g_app.peer] : NULL;
    int i, n = 0;
    memset(o, 0, sizeof(*o));
    for (i = 0; d && i < g_app.cfg.nfolders; i++) {
        const cfg_folder *f = &g_app.cfg.folders[i];
        sync_folder *s = &g_app.sf[n];
        if (f->paused || !cfg_folder_shared_with(f, d->id)) continue;
        memset(s, 0, sizeof(*s));
        s->id = f->id;
        s->dir = f->path;
        s->label = f->label[0] ? f->label : NULL;
        s->receive_only = strcmp(f->type, "receiveonly") == 0;
        s->send_only = strcmp(f->type, "sendonly") == 0;
        s->include = f->include[0] ? f->include : NULL;
        s->ignore = f->ignore[0] ? f->ignore : NULL;
        s->ra_states = strncmp(f->convert, "retroarch-states", 16) == 0;
        s->ra_auto_first = strcmp(f->convert, "retroarch-states-auto-first") == 0;
        s->rescan_s = (unsigned)f->rescan_s;
        s->versioning = f->versioning;
        s->keep = f->keep;
        s->days = f->days;
        n++;
    }
    o->folders = g_app.sf;
    o->nfolders = n;
    o->peer_id = d ? d->id : NULL;
    o->state_dir = g_app.state_dir;
    o->device_name = g_app.cfg.device_name;
    o->status = app_note_status;
    o->progress = app_note_progress;
    o->overall = app_note_overall;
    o->stop_requested = app_stop_requested;
    o->folder_state = on_folder_state;
    o->offered = on_offered;
    o->connected = on_connected;
    o->stay_connected = !g_app.cfg.auto_exit;
    o->rescan_ms = 60 * 1000;
}
