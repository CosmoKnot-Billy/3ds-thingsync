/* Per-folder rules: which files a folder takes, and files stored on disk in
 * another form than Syncthing has them.
 *
 * include: patterns separated by ';' (e.g. "*.gba;*.zip"). A file is synced
 *   only if its whole path inside the folder matches one of them; empty or
 *   NULL means everything. Case doesn't matter. '*' and '?' never match '/',
 *   so "*.gba" means ROMs at the top of the folder only. Files that don't
 *   match are left alone on both sides (Syncthing is told they're ignored).
 *   With patterns set, macOS "._name" metadata files are always left out.
 *
 * ra_states: RetroArch save states (name.state, name.state1, ...) are kept
 *   on disk the way gpSP-3D (and other standalone libretro apps) write them:
 *   just the core's data. Syncthing gets them the way RetroArch writes
 *   them: the same data wrapped in a small "RASTATE" header. */
#ifndef ST_RULES_H
#define ST_RULES_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    const char *include;
    const char *ignore;   /* .stignore-style lines: "*.tmp", "/top", "!keep", "// note" */
    int ra_states;
    /* With ra_states: RetroArch's auto-resume state (name.state.auto) is
     * slot 0 on disk, and RetroArch's slots 0-8 are slots 1-9 on disk
     * (gpSP-3D has slots 0-9 and no auto state). RetroArch slots 9 and up
     * are left out. */
    int ra_auto_first;
} st_rules;

/* Should this file or folder (path inside the synced folder) be synced? */
int rules_included(const st_rules *r, const char *name, int is_dir);
/* Does a .stignore-style pattern list ignore this path? (First match wins;
 * "!" un-ignores; "(?i)" accepted, matching is always case-insensitive.) */
int rules_ignored(const char *patterns, const char *name);

/* Where a file Syncthing calls `name` lives on disk, as a path under root.
 * Usually root/name; differs only with ra_auto_first. -1 if it has no
 * place on disk (and so isn't synced). */
int rules_disk_path(const st_rules *r, const char *root, const char *name, char *out, size_t cap);

/* The reverse: the Syncthing name of a file found on disk (path inside the
 * folder). -1 if it doesn't correspond to anything we sync. */
int rules_wire_name(const st_rules *r, const char *disk_name, char *out, size_t cap);

/* Is this a save state name (".state", ".stateN" or ".state.auto")? */
int rules_is_state(const char *name);

/* Is this a file stored in another form on disk? */
int rules_converts(const st_rules *r, const char *name);

/* Case-insensitive glob match of a whole name; '*' and '?' don't match '/'. */
int rules_glob(const char *pat, size_t patlen, const char *name);

/* RetroArch's state wrapper. wrap: data -> "RASTATE" form (malloc'd).
 * unwrap: if buf is a RetroArch state holding only the core's data,
 * points *data at it and returns 1; otherwise returns 0. */
int rastate_wrap(const uint8_t *data, size_t n, uint8_t **out, size_t *outn);
int rastate_unwrap(const uint8_t *buf, size_t n, const uint8_t **data, size_t *dn);

/* Reads a local file the way Syncthing should see it (converted if the
 * rules say so). *buf is malloc'd. Only for small files (states). 0 or -1. */
int rules_read_wire(const st_rules *r, const char *path, const char *name,
                    uint8_t **buf, size_t *n);

/* Turns a downloaded file (Syncthing's form) into the disk form, in place.
 * Returns 0 (also when nothing needed doing) or -1. */
int rules_to_disk(const st_rules *r, const char *path, const char *name);

#endif
