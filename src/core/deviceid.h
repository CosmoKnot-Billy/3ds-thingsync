/* Syncthing device IDs: SHA-256 of the certificate (32 bytes), shown as
 * base32 with a Luhn check character after every 13, grouped in 7s. */
#ifndef ST_DEVICEID_H
#define ST_DEVICEID_H

#include <stdint.h>

#define ST_DEVICE_ID_STR_LEN 64 /* 63 characters + terminator */

/* hash: the 32-byte SHA-256 of the certificate DER. */
void st_device_id_format(const uint8_t hash[32], char out[ST_DEVICE_ID_STR_LEN]);

/* Compares two device ID strings, ignoring dashes, spaces and case.
 * Returns 1 if they are the same device. */
int st_device_id_equal(const char *a, const char *b);

#endif
