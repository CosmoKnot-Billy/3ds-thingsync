/* The glue both apps (3DS and the Mac test build) share: the settings,
 * the web page, and turning settings into a sync. One instance per
 * program. The app keeps its own screen; it calls these and adds its
 * own buttons on top. */
#ifndef ST_APP_H
#define ST_APP_H

#include "api.h"
#include "config.h"
#include "sync.h"
#include "tlsconn.h"

typedef struct {
    st_config cfg;           /* the settings in use */
    char cfg_path[600];
    char state_dir[600];
    st_runtime rt;           /* what the page shows */
    st_api api;
    web_server web;
    int web_ok;
    web_server web80;        /* the page on port 80 too (3DS only) */
    int web80_ok, mdns_ok;   /* mdns: answers "ThingSync.local" */
    int peer;                /* index of the device being synced, -1 none */
    sync_folder sf[CFG_MAX_FOLDERS];
    /* devices connecting to us */
    const st_identity *me;
    int bep_fd;              /* listening socket, -1 if we don't listen */
    int incoming;            /* a device is knocking (connection waiting) */
    uint64_t idle_since;     /* when the current session became up to date */
    uint64_t last_announce;
    int rotating;            /* the session was ended to give another device a turn */
    st_conn in_conn;         /* an accepted connection for the next turn */
} app_state;

extern app_state g_app;

/* Loads config.ini from state_dir and starts the web page.
 * loopback: only this machine may open the page (Mac tests). */
int app_start(const char *state_dir, const char *version, const char *my_id, int loopback,
              const char *browse_root);
/* Accept devices connecting to us on bep_port, and announce ourselves on
 * the LAN (0: don't listen). Call after app_start. */
void app_listen(const st_identity *me, int bep_port);

/* Picks who to sync with next, taking turns:
 *   1  a device connected to us: g_app.peer is it, use &g_app.in_conn
 *   0  connect out to g_app.peer at host:port
 *  -1  no devices set up   -2  every device paused
 *  -3  no address known for any (wait for them to connect, or discover) */
int app_begin_turn(char *host, int hcap, char *port, int pcap);
/* Should the current session end to give another device its turn? */
int app_should_rotate(void);
/* At a normal exit: marks the run as ended cleanly, stops the page. */
void app_stop(void);
/* Answers the web page. Call often. */
void app_poll(void);
/* The page changed the settings: reload them. Returns 1 if it did. */
int app_reload_if_needed(void);
/* Saves the settings (and tells the page). */
void app_save_config(void);
/* The device to sync with: the first one not paused (-1: none). */
int app_pick_peer(void);
/* Fills o for a sync with device g_app.peer: its folders (shared with it,
 * not paused), name, state dir, and callbacks that keep the page up to
 * date. The app may wrap status/progress/overall/stop_requested; its
 * wrappers should call the app_note_* / app_stop_requested below. */
void app_fill_opts(sync_opts *o);
int app_stop_requested(void);   /* page asked to stop/reload/quit/sync now */
void app_note_status(const char *text);
void app_note_progress(const char *what, long long done, long long total);
void app_note_overall(int files_done, int files_total, long long bytes_done, long long bytes_total);
void app_note_result(int kind, const char *a, const char *b, const char *c);
void app_note_disconnected(void);
/* Host and port to reach device d: its fixed address, or where it was
 * last found. 0, or -1 if unknown. */
int app_device_addr(const cfg_device *d, char *host, int hcap, char *port, int pcap);

#endif
