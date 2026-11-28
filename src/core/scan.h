/* Finds local changes: walks the folder, compares each file's size and
 * modified time with what index.db last recorded, and re-hashes only
 * files that look different. A file whose contents turn out identical is
 * not announced as changed. Files that vanished become deletions. */
#ifndef ST_SCAN_H
#define ST_SCAN_H

#include <stdint.h>

#include "db.h"
#include "rules.h"

typedef struct {
    int added, changed, deleted, unchanged, skipped;
} scan_result;

/* rules may be NULL (everything, as it is). */
int scan_folder(st_db *db, const char *root, uint64_t me, const st_rules *rules,
                scan_result *res);

/* Records one file as a fresh local change (used for conflict copies).
 * Returns 0, 1 if it could not be read, or a negative ST_E* code. */
int scan_one_file(st_db *db, const char *root, const char *name, uint64_t me,
                  const st_rules *rules);

/* Hashes a local file into Syncthing blocks. *blocks is malloc'd.
 * Returns 0, or -1 if the file could not be read or changed size. */
int scan_hash_file(const char *path, int64_t size, st_block **blocks, int *nblocks,
                   int32_t *block_size, uint8_t blocks_hash[32]);

/* Same, for data already in memory. */
int scan_hash_buf(const uint8_t *data, int64_t size, st_block **blocks, int *nblocks,
                  int32_t *block_size, uint8_t blocks_hash[32]);

/* Syncthing's block size for a file of this size (128 KiB to 16 MiB). */
int32_t scan_block_size(int64_t size);

/* Optional: checked between files; nonzero stops the scan early (the
 * scan then returns ST_ECANCEL and records nothing more). */
extern int (*scan_stop_requested)(void);

/* Names Syncthing never syncs (.stfolder, temp files, ...). */
int scan_is_internal(const char *name);

#endif
