/* Syncthing local discovery (LAN only): UDP broadcast on port 21027.
 * Packet: 4-byte magic 0x2EA7D90B, then protobuf Announce
 *   { 1: device id (32 bytes), 2: repeated address, 3: instance id }.
 * We broadcast our own Announce, with our address when we listen for
 * incoming connections (discover_set_port), so other devices find us.
 * Syncthing answers a device it hasn't heard from with an immediate
 * announcement of its own, so we usually hear back within a second. */
#ifndef ST_DISCOVER_H
#define ST_DISCOVER_H

#include <stddef.h>
#include <stdint.h>

#include "deviceid.h"

#define DISCOVERY_PORT 21027

typedef struct {
    char id[ST_DEVICE_ID_STR_LEN];
    char host[64];   /* IPv4 address to connect to */
    int port;        /* BEP TCP port */
} discovered;

/* Called for each device heard (repeats are filtered). Return nonzero to stop. */
typedef int (*discover_cb)(const discovered *d, void *ctx);

/* Listens for up to timeout_ms. Returns the number of devices found, or
 * -1 if the discovery port couldn't be opened. */
int discover_run(const uint8_t our_id[32], int timeout_ms, discover_cb cb, void *ctx);

/* Our BEP listening port for announcements (0: we don't listen). */
void discover_set_port(int port);
/* Sends one announcement now (call every ~30 s). 0 or -1. */
int discover_announce(const uint8_t our_id[32]);

/* Parses one packet (exposed for tests). Returns 1 if it is a valid
 * announcement with a usable IPv4 TCP address, else 0. */
int discover_parse(const uint8_t *pkt, size_t len, const char *from_ip, discovered *out);

#endif
