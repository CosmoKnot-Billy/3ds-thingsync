/* Mac command-line front end for the sync client.
 * This is the same core code the 3DS app will use, run on the Mac so it
 * can be tested quickly against a local Syncthing.
 *
 *   st3ds id   --state DIR
 *   st3ds sync --state DIR --dir DIR --host H --port P --peer ID --folder ID
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../core/api.h"
#include "../core/app.h"
#include "../core/discover.h"
#include "../core/pb.h"
#include "../core/sync.h"
#include "../core/tlsconn.h"
#include "../core/st.h"
#include "../platform/platform.h"

void st_log(const char *fmt, ...)
{
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    fputs(buf, stdout);
    fflush(stdout);
    api_log(buf);
}

static const char *arg(int argc, char **argv, const char *name, const char *def)
{
    int i;
    for (i = 2; i + 1 < argc; i++)
        if (strcmp(argv[i], name) == 0) return argv[i + 1];
    return def;
}

static int print_found(const discovered *d, void *ctx)
{
    (void)ctx;
    printf("%s %s %d\n", d->id, d->host, d->port);
    return 0;
}

static void print_folder(const char *id, const char *label, void *ctx)
{
    (void)ctx;
    printf("FOLDER %s (%s)\n", id, label);
}

/* Builds announcements the way Syncthing does and checks we read them right. */
static int selftest_discovery(void)
{
    static const struct { const char *addr; const char *host; int port; } cases[] = {
        {"tcp://0.0.0.0:22000", "192.168.1.5", 22000},
        {"tcp://:22001", "192.168.1.5", 22001},
        {"tcp://10.0.0.9:22000", "10.0.0.9", 22000},
        {"tcp4://10.0.0.9:22000", "10.0.0.9", 22000},
    };
    uint8_t id[32];
    char want[ST_DEVICE_ID_STR_LEN];
    unsigned i;
    int fails = 0;
    for (i = 0; i < 32; i++) id[i] = (uint8_t)(i * 7);
    st_device_id_format(id, want);
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        pb_buf b = {0};
        uint8_t magic[4] = {0x2E, 0xA7, 0xD9, 0x0B};
        discovered d;
        pb_put_raw(&b, magic, 4);
        pb_put_bytes_field(&b, 1, id, 32);
        pb_put_string_field(&b, 2, "quic://0.0.0.0:22000");
        pb_put_string_field(&b, 2, "tcp://[::]:22000");
        pb_put_string_field(&b, 2, cases[i].addr);
        pb_put_varint_field(&b, 3, 12345);
        if (!discover_parse(b.buf, b.len, "192.168.1.5", &d) || strcmp(d.id, want) != 0 ||
            strcmp(d.host, cases[i].host) != 0 || d.port != cases[i].port) {
            printf("FAIL %s -> %s:%d\n", cases[i].addr, d.host, d.port);
            fails++;
        }
        pb_buf_free(&b);
    }
    {
        uint8_t bad[8] = {0x7D, 0x79, 0xBC, 0x40, 0, 0, 0, 0};
        discovered d;
        if (discover_parse(bad, sizeof(bad), "1.2.3.4", &d)) { printf("FAIL old magic accepted\n"); fails++; }
    }
    printf(fails ? "discovery selftest FAILED\n" : "discovery selftest passed\n");
    return fails ? 1 : 0;
}

/* ---- "run": like the 3DS app, without the screen ----
 * Reads DIR/config.ini, serves the web page on 127.0.0.1, syncs with the
 * first device that isn't paused, stays connected, picks up settings
 * changed on the page. Ends on the page's "quit", after --seconds, or
 * (with auto_exit) once in sync. */
static int usage(void);
static uint64_t g_run_until;

static int run_stop(void)
{
    if (g_run_until && plat_time_ms() >= g_run_until) return 1;
    return app_stop_requested();
}

static int run_wait(unsigned ms)
{
    uint64_t end = plat_time_ms() + ms;
    while (plat_time_ms() < end) {
        if (run_stop()) return 1;
        if (g_app.incoming) return 0; /* a device is connecting: serve it */
        plat_wait_readable(g_app.web.fd, 100);
    }
    return 0;
}

static int run_daemon(int argc, char **argv)
{
    const char *state = arg(argc, argv, "--state", NULL);
    int secs = atoi(arg(argc, argv, "--seconds", "0")), last_ok = 0;
    st_identity me;
    if (!state) return usage();
    if (st_identity_load_or_create(&me, state) < 0) return 1;
    if (secs > 0) g_run_until = plat_time_ms() + (uint64_t)secs * 1000u;
    app_start(state, getenv("ST_DEMO_VERSION") ? getenv("ST_DEMO_VERSION") : "mac-test", me.id_str, 1, "/");
    app_listen(&me, atoi(arg(argc, argv, "--listen", "0")));
    st_log("This device: %s\n", me.id_str);
    for (;;) {
        sync_opts o;
        sync_result r;
        char host[128], port[16];
        int ret;
        app_reload_if_needed();
        g_app.rt.want_sync = 0;
        if (g_app.rt.want_quit || (g_run_until && plat_time_ms() >= g_run_until)) break;
        {
            int turn = app_begin_turn(host, sizeof(host), port, sizeof(port));
            if (turn < 0) {
                app_note_status(turn == -1 ? "No device set up: add one on the web page"
                                : turn == -2 ? "Every device is paused"
                                             : "Waiting for devices to connect");
                if (run_wait(turn == -3 ? 2000 : 60000) && !g_app.rt.reload && !g_app.rt.want_sync &&
                    !g_app.incoming)
                    break;
                continue;
            }
            app_fill_opts(&o);
            if (turn == 1) o.incoming = &g_app.in_conn;
        }
        o.host = host;
        o.port = port;
        o.stop_requested = run_stop;
        o.rescan_ms = (unsigned)atoi(arg(argc, argv, "--rescan-seconds", "60")) * 1000u;
        g_app.rotating = 0;
        ret = sync_run(&o, &r);
        app_note_disconnected();
        if (g_app.rotating) { /* next device's turn */
            g_app.rotating = 0;
            continue;
        }
        last_ok = (ret == 0 || ret == ST_ECANCEL) && r.failed == 0;
        if (r.unknown_device) app_note_result(-1, "The other device doesn't know this one yet.", "Add this device's ID there.", "");
        else if (ret == ST_ECANCEL || g_app.rt.reload || g_app.rt.want_sync) app_note_result(0, "", "", "");
        else if (last_ok) app_note_result(1, "All in sync.", "", "");
        else app_note_result(-1, "Stopped with a problem: see the log.", "", "");
        app_note_status(last_ok ? "Idle" : "Disconnected");
        if (g_app.cfg.auto_exit && last_ok && !g_app.rt.reload && !g_app.rt.want_sync) {
            st_log("In sync; quitting (auto exit).\n");
            break;
        }
        if (g_app.rt.reload || g_app.rt.want_sync) continue;
        if (run_wait(last_ok ? 60000 : 10000) && !g_app.rt.reload && !g_app.rt.want_sync) break;
    }
    app_stop();
    printf("RUN ENDED\n");
    return last_ok ? 0 : 1;
}

static int usage(void)
{
    fprintf(stderr,
            "usage:\n"
            "  st3ds id   --state DIR\n"
            "  st3ds sync --state DIR --dir DIR --peer DEVICE-ID --folder FOLDER-ID\n"
            "             [--host 127.0.0.1] [--port 22000] [--name NAME]\n"
            "  st3ds sync --state DIR --peer DEVICE-ID --fspec SPEC [--fspec SPEC ...]\n"
            "  st3ds run  --state DIR [--seconds N] [--listen PORT]\n"
            "             (settings in DIR/config.ini, web page; --listen: accept devices)\n"
            "      SPEC = ID|DIR|two-way or receive-only|INCLUDE PATTERNS|retroarch-states\n");
    return 2;
}

/* --fspec "ID|DIR|MODE|INCLUDE|CONVERT" (later fields optional). */
static char g_specs[16][1200];
static sync_folder g_folders[16];

static int parse_specs(int argc, char **argv)
{
    int i, n = 0;
    for (i = 2; i + 1 < argc && n < 16; i++) {
        char *f[5] = {0}, *p;
        int k = 0;
        if (strcmp(argv[i], "--fspec") != 0) continue;
        snprintf(g_specs[n], sizeof(g_specs[n]), "%s", argv[++i]);
        for (p = g_specs[n]; k < 5; k++) {
            f[k] = p;
            p = strchr(p, '|');
            if (!p) break;
            *p++ = 0;
        }
        if (!f[0] || !f[1] || !f[0][0] || !f[1][0]) return -1;
        memset(&g_folders[n], 0, sizeof(g_folders[n]));
        g_folders[n].id = f[0];
        g_folders[n].dir = f[1];
        g_folders[n].receive_only = f[2] && strcmp(f[2], "receive-only") == 0;
        g_folders[n].include = f[3] && f[3][0] ? f[3] : NULL;
        g_folders[n].ra_states = f[4] && strncmp(f[4], "retroarch-states", 16) == 0;
        g_folders[n].ra_auto_first = f[4] && strcmp(f[4], "retroarch-states-auto-first") == 0;
        n++;
    }
    return n;
}

int main(int argc, char **argv)
{
    sync_opts o;
    sync_result r;
    int ret, ok, nspec;

    if (argc < 2) return usage();
    if (strcmp(argv[1], "id") == 0) {
        const char *state = arg(argc, argv, "--state", NULL);
        if (!state) return usage();
        return sync_show_id(state) == 0 ? 0 : 1;
    }
    if (strcmp(argv[1], "discover") == 0) { /* listen on the LAN */
        st_identity me;
        int n;
        if (!arg(argc, argv, "--state", NULL)) return usage();
        if (st_identity_load_or_create(&me, arg(argc, argv, "--state", NULL)) < 0) return 1;
        n = discover_run(me.id, 10000, print_found, NULL);
        return n > 0 ? 0 : 1;
    }
    if (strcmp(argv[1], "selftest-discovery") == 0) return selftest_discovery();
    if (strcmp(argv[1], "run") == 0) return run_daemon(argc, argv);
    if (strcmp(argv[1], "folders") == 0) {
        sync_opts lo;
        sync_result lr;
        memset(&lo, 0, sizeof(lo));
        lo.state_dir = arg(argc, argv, "--state", NULL);
        lo.peer_id = arg(argc, argv, "--peer", NULL);
        lo.host = arg(argc, argv, "--host", "127.0.0.1");
        lo.port = arg(argc, argv, "--port", "22000");
        lo.device_name = arg(argc, argv, "--name", "3ds-syncthing (Mac test)");
        if (!lo.state_dir || !lo.peer_id) return usage();
        return sync_list_folders(&lo, print_folder, NULL, &lr) == 0 ? 0 : 1;
    }
    if (strcmp(argv[1], "sync") != 0) return usage();

    memset(&o, 0, sizeof(o));
    o.state_dir = arg(argc, argv, "--state", NULL);
    o.dir = arg(argc, argv, "--dir", NULL);
    o.peer_id = arg(argc, argv, "--peer", NULL);
    o.folder_id = arg(argc, argv, "--folder", NULL);
    o.host = arg(argc, argv, "--host", "127.0.0.1");
    o.port = arg(argc, argv, "--port", "22000");
    o.device_name = arg(argc, argv, "--name", "3ds-syncthing (Mac test)");
    if ((nspec = parse_specs(argc, argv)) < 0) return usage();
    if (arg(argc, argv, "--stay-seconds", NULL)) { /* test the stay-connected mode */
        o.stay_connected = 1;
        o.stay_ms = (unsigned)atoi(arg(argc, argv, "--stay-seconds", "0")) * 1000u;
        o.rescan_ms = (unsigned)atoi(arg(argc, argv, "--rescan-seconds", "60")) * 1000u;
    }
    o.folders = g_folders;
    o.nfolders = nspec;
    if (!o.state_dir || !o.peer_id || (nspec == 0 && (!o.dir || !o.folder_id))) return usage();

    ret = sync_run(&o, &r);
    ok = ret == 0 && r.failed == 0 && !r.peer_incomplete;
    printf("\n%s: sent %d new, %d changed, %d deleted; received %d files (%lld bytes), "
           "%d deletions, %d folders, %d matched; %d conflicts; served %d blocks; "
           "%d skipped, %d failed, %d ignored%s\n",
           ok ? "DONE" : "PROBLEM", r.scan_added, r.scan_changed, r.scan_deleted,
           r.pulled, r.pulled_bytes, r.deleted, r.dirs, r.adopted, r.conflicts,
           r.served_blocks, r.skipped + r.scan_skipped, r.failed, r.ignored,
           r.peer_incomplete ? "; Syncthing not finished" : "");
    return ok ? 0 : 1;
}
