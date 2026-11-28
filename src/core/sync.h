/* Two-way sync of one or more folders with one Syncthing device.
 *
 *  1. Scan the folder for local changes (index.db remembers what we saw).
 *  2. Connect, exchange Hello + ClusterConfig, send our index (only what
 *     the other side doesn't have yet, if it remembers us).
 *  3. Receive their index. For each file decide, with Syncthing's own
 *     rules, whether their version should replace ours.
 *  4. Pull those files (every block checked by SHA-256), keeping old
 *     copies in <state>/versions/ and losing sides of conflicts as
 *     ".sync-conflict-..." files, exactly like Syncthing.
 *  5. Serve the blocks Syncthing asks for, and wait until it has our
 *     changes too. Then say goodbye.
 */
#ifndef ST_SYNC_H
#define ST_SYNC_H

/* One synced folder. */
typedef struct {
    const char *id;          /* Syncthing's folder ID */
    const char *dir;         /* the local copy */
    /* Receive only: a mirror of what Syncthing has. Our changes are never
     * sent; when Syncthing's copy changes it wins (ours goes to versions/). */
    int receive_only;
    const char *include;     /* see rules.h; NULL = everything */
    int ra_states;           /* RetroArch save states: see rules.h */
    int ra_auto_first;       /* ...with auto-resume as slot 0: see rules.h */
    const char *label;       /* shown in Syncthing; NULL = the ID */
    /* Send only: our changes go out, theirs are never applied here. */
    int send_only;
    unsigned rescan_s;       /* while connected: look for changes this often (0 = rescan_ms) */
    const char *ignore;      /* .stignore-style patterns, one per line (rules.h) */
    /* Old copies (replaced or deleted by a sync) in versions/:
     * "none" (thrown away), "trashcan" (kept; cleaned after `days`),
     * "simple" (newest `keep` per file; also cleaned after `days` if set),
     * "staggered" (thinned out over time; cleaned after `days`).
     * NULL = "simple" with keep 5. */
    const char *versioning;
    int keep, days;
} sync_folder;

typedef struct {
    const char *host, *port;
    const char *peer_id;     /* the Syncthing device we trust */
    /* A connection that device opened to us (already through TLS), used
     * instead of connecting to host:port. sync_run takes it over. */
    struct st_conn_s *incoming;
    /* The folders. If nfolders is 0, the single folder_id/dir is used. */
    const sync_folder *folders;
    int nfolders;
    const char *folder_id;
    const char *dir;         /* the local copy of the folder */
    const char *state_dir;   /* cert.der, key.der, index-*.db, versions/<folder>/ */
    const char *device_name; /* how we appear in Syncthing */
    /* Optional: called with short status lines ("Connecting", ...). */
    void (*status)(const char *text);
    /* Optional: called often during transfers (bytes so far, of total;
     * total 0 = unknown), so the app can show it is alive. */
    void (*progress)(const char *what, long long done, long long total);
    /* Optional: checked often; returning nonzero stops the sync safely
     * (half-downloaded files are thrown away) with ST_ECANCEL. */
    int (*stop_requested)(void);
    /* Stay connected after the first sync (like Syncthing itself): take
     * their changes as they come, look for ours every rescan_ms. Ends when
     * stop_requested says so (returns ST_OK then), when stay_ms has passed
     * (if nonzero), or when the connection drops. */
    int stay_connected;
    unsigned rescan_ms;
    unsigned stay_ms;
    /* Optional: overall download progress across all files (bytes). */
    void (*overall)(int files_done, int files_total, long long bytes_done, long long bytes_total);
    /* Optional, for the web page: */
    /* a folder's state changed: "scanning", "syncing", "idle" (up to
     * date), "not-shared" (the other side doesn't share it with us),
     * "paused-remote" (paused on the other side), "error" */
    void (*folder_state)(const char *folder_id, const char *state);
    /* the other side shares a folder we don't have (Syncthing's "wants
     * to share" notice) */
    void (*offered)(const char *folder_id, const char *label);
    /* connected (name/client/version of the other side) */
    void (*connected)(const char *name, const char *client, const char *version);
} sync_opts;

typedef struct {
    /* local changes found by the scan */
    int scan_added, scan_changed, scan_deleted, scan_skipped;
    /* what came from Syncthing */
    int pulled, deleted, dirs, adopted, conflicts;
    long long pulled_bytes;
    /* what we gave Syncthing */
    int served_blocks;
    long long served_bytes;
    int skipped, failed;
    int peer_incomplete; /* Syncthing hadn't taken all our changes when we stopped */
    int unknown_device;  /* Syncthing hung up: it doesn't know us yet */
    int not_shared;      /* connected, but a folder isn't shared with us */
    int ignored;         /* their files we leave alone (outside the rules) */
} sync_result;

int sync_run(const sync_opts *o, sync_result *res);

/* Connects and lists the folders Syncthing shares with us (o->folder_id
 * and o->dir are not needed). Sets res->unknown_device if it hangs up. */
typedef void (*sync_folder_cb)(const char *id, const char *label, void *ctx);
int sync_list_folders(const sync_opts *o, sync_folder_cb cb, void *ctx, sync_result *res);

/* Loads/creates the identity and prints our device ID. */
int sync_show_id(const char *state_dir);

#endif
