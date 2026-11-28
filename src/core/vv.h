/* Version vectors, exactly as Syncthing v2.0.14 lib/protocol/vector.go:
 * a list of (device short ID, counter) pairs sorted by ID. */
#ifndef ST_VV_H
#define ST_VV_H

#include <stdint.h>

#include "bep.h"

enum {
    VV_EQUAL = 0,
    VV_GREATER = 1,           /* a is newer than b */
    VV_LESSER = 2,            /* a is older than b */
    VV_CONCURRENT_GREATER = 3,/* conflict; a has the better tie-break */
    VV_CONCURRENT_LESSER = 4  /* conflict; b has the better tie-break */
};

int vv_compare(const st_counter *a, int na, const st_counter *b, int nb);

/* Bumps our counter to max(old + 1, now), inserting it in ID order.
 * *v is realloc'd. Returns 0, or -1 if out of memory. */
int vv_update(st_counter **v, int *n, uint64_t id, uint64_t now);

/* Copies b into *a (replacing it). Returns 0 or -1. */
int vv_copy(st_counter **a, int *na, const st_counter *b, int nb);

/* Device short ID: first 8 bytes of the device ID, big-endian. */
uint64_t vv_short_id(const uint8_t device_id[32]);
/* Syncthing's 7-character form of a short ID (for conflict file names). */
void vv_short_id_str(uint64_t id, char out[8]);

#endif
