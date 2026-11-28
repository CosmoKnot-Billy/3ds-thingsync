/* What the web page talks to (JSON over HTTP, see web.h):
 *
 *   GET  /                  the page itself (web/index.html, built in)
 *   GET  /api/status        live state: connection, folders, progress
 *   GET  /api/config        the settings
 *   POST /api/config        new settings (saved to config.ini; the app
 *                           restarts its sync with them)
 *   POST /api/sync          sync now
 *   POST /api/quit          close the app (back to the HOME Menu)
 *   POST /api/dismiss?id=   forget a "wants to share" folder offer
 *   GET  /api/browse?path=  folders and files at a path (pick SD paths)
 *   GET  /api/log?after=N   log lines after number N
 *
 * POSTs must carry the header "X-3DS-Sync: 1" (our page's scripts add
 * it; other websites can't), so a random web page can't change settings.
 * With a password set, every request needs it (HTTP Basic, any user). */
#ifndef ST_API_H
#define ST_API_H

#include "config.h"
#include "web.h"

#define API_MAX_OFFERS 8

typedef struct {
    /* filled by the app */
    char version[32];
    char my_id[64];
    char ip[48];
    char status[96];
    char result[3][64];
    int result_kind;          /* 1 good, 0 neutral, -1 problem */
    char peer_name[64];
    char peer_client[64];
    char peer_id[64];
    int connected;
    int files_done, files_total;
    long long bytes_done, bytes_total;
    char current_file[160];
    long long cur_done, cur_total;
    char folder_state[CFG_MAX_FOLDERS][16]; /* by index in the config */
    struct {
        char id[128];
        char label[128];
        char device[64];
    } offers[API_MAX_OFFERS];
    int noffers;
    struct {
        char id[64];
        char name[64];
        char ip[48];
    } pending[API_MAX_OFFERS];  /* unknown devices that tried to connect */
    int npending;
    char platform[48];        /* e.g. "New 3DS", for bug reports */
    char prev_log[300];       /* the previous run's log file, "" if none */
    int last_run_crashed;     /* the previous run didn't end normally */
    /* set by the page, cleared by the app */
    int want_sync;
    int reload;    /* settings changed: restart with config.ini */
    int want_quit;
} st_runtime;

typedef struct {
    st_config shown;          /* the settings as the page sees them */
    const char *cfg_path;
    st_runtime *rt;
    const char *root_hint;    /* where browsing starts, e.g. "sdmc:/" */
    int rev;                  /* goes up each time `shown` changes; a page
                                 saving an older copy is turned away */
} st_api;

void api_init(st_api *a, const st_config *cfg, const char *cfg_path, st_runtime *rt,
              const char *root_hint);
/* The app changed the settings itself (e.g. learned an address). */
void api_config_changed(st_api *a, const st_config *cfg);
void api_handle(const web_req *req, web_resp *resp, void *ctx);

/* The log as the page sees it: the app passes every log line here. */
void api_log(const char *text);

/* Engine callbacks map onto these. */
void api_folder_state(st_api *a, const char *folder_id, const char *state);
void api_offer(st_api *a, const char *folder_id, const char *label, const char *device);
/* An unknown device tried to connect ("wants to connect" on the page). */
void api_pending_device(st_api *a, const char *id, const char *name, const char *ip);

#endif
