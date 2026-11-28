/* Our local index of one folder (index.db): for every file and folder we
 * know, its current version as we announce it to Syncthing, plus the size
 * and modified time we last saw on disk. Deleted entries are kept, so the
 * deletion itself can be synced.
 *
 * On disk: "ST3DSDB1" then one protobuf message:
 *   1: header { 1: folder id, 2: index id, 3: max sequence, 4: device id }
 *   2: repeated FileInfo (with local-only fields 2000/2001)
 * Saved by writing a temp file and renaming it over the old one. */
#ifndef ST_DB_H
#define ST_DB_H

#include <stdint.h>

#include "bep.h"

typedef struct {
    char folder_id[256];
    uint64_t index_id;   /* random; changes if the database is ever reset */
    int64_t max_seq;     /* last sequence number we handed out */
    uint8_t device_id[32];
    st_file **recs;
    int n, cap;
} st_db;

/* Loads the database, or starts an empty one (new index ID) if there is
 * none or it belongs to another folder or device. Returns 1 if new, 0 if
 * loaded, negative on error (a damaged file is not overwritten). */
int db_load(st_db *db, const char *path, const char *folder_id,
            const uint8_t device_id[32]);
int db_save(const st_db *db, const char *path);
void db_free(st_db *db);

st_file *db_find(const st_db *db, const char *name);
/* Inserts or replaces the entry with the same name. Takes ownership.
 * Gives it the next sequence number. Returns 0 or ST_ENOMEM. */
int db_put(st_db *db, st_file *f);

#endif
