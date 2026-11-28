/* The app's settings (config.ini): this device, the Syncthing devices it
 * talks to, and the folders it syncs. Shared by the 3DS app, the Mac test
 * build and the web page (which edits it as JSON, see api.c).
 *
 * config.ini is plain "key = value" lines:
 *   device_name, gui_port, gui_password, auto_exit, rescan
 *   deviceN.id / name / address / paused / host / port     (N = 1..8)
 *   folderN.id / label / path / type / paused / devices / rescan /
 *          include / ignore / convert / app / versioning / keep / days
 *                                                          (N = 1..16)
 * Older files (peer_id/host/port, folder_id/folder_path, folderN.mode)
 * are read too and turned into the new form. */
#ifndef ST_CONFIG_H
#define ST_CONFIG_H

#define CFG_MAX_DEVICES 8
#define CFG_MAX_FOLDERS 16

typedef struct {
    char id[64];        /* device ID, as Syncthing shows it */
    char name[64];
    char address[128];  /* "dynamic" (find it on the network) or host:port */
    int paused;
    /* Where it was last found (kept up to date automatically). */
    char host[64];
    char port[8];
} cfg_device;

typedef struct {
    char id[128];       /* Syncthing's folder ID */
    char label[128];
    char path[256];     /* where it lives on this device */
    char type[16];      /* sendreceive, sendonly, receiveonly */
    int paused;
    char devices[600];  /* device IDs it's shared with, comma-separated;
                           empty = every device */
    int rescan_s;       /* look for local changes this often (0 = 60 s) */
    char include[256];  /* only these files, e.g. *.gba;*.zip (rules.h) */
    char ignore[512];   /* .stignore-style patterns, one per line */
    char convert[32];   /* retroarch-states, retroarch-states-auto-first */
    char app[32];       /* gpsp3d: point gpSP-3D's save folder here */
    char versioning[16];/* none, trashcan, simple, staggered */
    int keep;           /* simple: how many old versions per file */
    int days;           /* trashcan / staggered: delete after N days (0 = never) */
} cfg_folder;

typedef struct {
    char device_name[64];
    int gui_port;          /* the web page; default 8080 */
    char gui_password[64]; /* empty = none */
    int auto_exit;         /* 1 = quit once everything is in sync */
    int night_mode;        /* 1 = lid closed: screens off, keep syncing; 0 = let it sleep */
    cfg_device devices[CFG_MAX_DEVICES];
    int ndevices;
    cfg_folder folders[CFG_MAX_FOLDERS];
    int nfolders;
} st_config;

void cfg_defaults(st_config *c);
void cfg_folder_defaults(cfg_folder *f);
/* Loads path over the defaults. Returns 1 if the file existed, 0 if not
 * (defaults only), -1 if it couldn't be read. */
int cfg_load(st_config *c, const char *path);
/* Writes path safely (temp file + replace). 0 or -1. */
int cfg_save(const st_config *c, const char *path);

/* Is this folder shared with this device? (empty list = everyone) */
int cfg_folder_shared_with(const cfg_folder *f, const char *device_id);
cfg_device *cfg_find_device(st_config *c, const char *id);
cfg_folder *cfg_find_folder(st_config *c, const char *id);

/* Checks a config for mistakes; on error writes a plain-words reason to
 * why and returns -1. */
int cfg_check(const st_config *c, char *why, int cap);

#endif
