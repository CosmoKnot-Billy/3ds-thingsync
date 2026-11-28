#include "util.h"
#include "discover.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../platform/platform.h"
#include "pb.h"
#include "st.h"
#include "tlsconn.h"

#define MAGIC 0x2EA7D90Bu
#define MAX_SEEN 16

/* "tcp://1.2.3.4:22000", "tcp://0.0.0.0:22000", "tcp://:22000",
 * "tcp4://..." -> host + port. IPv6 and other schemes are skipped.
 * An unspecified host means "the address this came from". */
static int parse_addr(const char *a, size_t n, const char *from_ip, char *host, size_t hcap, int *port)
{
    char buf[128];
    const char *p, *colon;
    size_t hl;
    long pt;
    char *end;

    if (n >= sizeof(buf)) return 0;
    memcpy(buf, a, n);
    buf[n] = 0;
    if (strncmp(buf, "tcp://", 6) == 0) p = buf + 6;
    else if (strncmp(buf, "tcp4://", 7) == 0) p = buf + 7;
    else return 0;
    if (*p == '[') return 0; /* IPv6 */
    colon = strrchr(p, ':');
    if (!colon) return 0;
    hl = (size_t)(colon - p);
    pt = strtol(colon + 1, &end, 10);
    if (pt <= 0 || pt > 65535 || (*end && *end != '/' && *end != '?')) return 0;
    if (hl == 0 || (hl == 7 && strncmp(p, "0.0.0.0", 7) == 0)) {
        snprintf(host, hcap, "%s", from_ip);
    } else {
        size_t i;
        if (hl >= hcap) return 0;
        for (i = 0; i < hl; i++)
            if (!((p[i] >= '0' && p[i] <= '9') || p[i] == '.')) return 0; /* IPv4 only */
        memcpy(host, p, hl);
        host[hl] = 0;
    }
    *port = (int)pt;
    return 1;
}

int discover_parse(const uint8_t *pkt, size_t len, const char *from_ip, discovered *out)
{
    pb_reader r;
    uint32_t field;
    int wt, have_id = 0, have_addr = 0;

    memset(out, 0, sizeof(*out));
    if (len < 4 || (((uint32_t)pkt[0] << 24) | ((uint32_t)pkt[1] << 16) |
                    ((uint32_t)pkt[2] << 8) | pkt[3]) != MAGIC)
        return 0;
    r = pb_reader_init(pkt + 4, len - 4);
    while (pb_next(&r, &field, &wt)) {
        const uint8_t *d;
        size_t n;
        if (field == 1 && wt == PB_LEN) {
            n = pb_bytes(&r, &d);
            if (n == 32) {
                st_device_id_format(d, out->id);
                have_id = 1;
            }
        } else if (field == 2 && wt == PB_LEN) {
            char host[64];
            int port;
            n = pb_bytes(&r, &d);
            /* Prefer an explicit address over "same as sender"; take the first. */
            if (!r.err && !have_addr && parse_addr((const char *)d, n, from_ip, host, sizeof(host), &port)) {
                snprintf(out->host, sizeof(out->host), "%s", host);
                out->port = port;
                have_addr = 1;
            }
        } else {
            pb_skip(&r, wt);
        }
    }
    return !r.err && have_id && have_addr;
}

static int g_bep_port;      /* our listening port, 0 = we don't listen */
static int64_t g_instance;

void discover_set_port(int port) { g_bep_port = port; }

/* Our announcement: ID, our address if we listen ("0.0.0.0" = the address
 * the packet came from), and an instance ID. */
static void build_announce(pb_buf *b, const uint8_t our_id[32])
{
    static const uint8_t magic[4] = {0x2E, 0xA7, 0xD9, 0x0B};
    while (g_instance <= 0) {
        st_random(&g_instance, sizeof(g_instance));
        if (g_instance < 0) g_instance = -g_instance;
    }
    pb_put_raw(b, magic, 4);
    pb_put_bytes_field(b, 1, our_id, 32);
    if (g_bep_port > 0) {
        char addr[40];
        snprintf(addr, sizeof(addr), "tcp://0.0.0.0:%d", g_bep_port);
        pb_put_bytes_field(b, 2, (const uint8_t *)addr, strlen(addr));
    }
    pb_put_varint_field(b, 3, (uint64_t)g_instance);
}

int discover_announce(const uint8_t our_id[32])
{
    pb_buf b = {0};
    int fd = plat_udp_open(0), ret = -1;
    if (fd < 0) return -1;
    build_announce(&b, our_id);
    if (!b.err) ret = plat_udp_broadcast(fd, DISCOVERY_PORT, b.buf, (int)b.len);
    pb_buf_free(&b);
    plat_close_socket(fd);
    return ret;
}

int discover_run(const uint8_t our_id[32], int timeout_ms, discover_cb cb, void *ctx)
{
    char seen[MAX_SEEN][ST_DEVICE_ID_STR_LEN];
    int nseen = 0, fd, stop = 0;
    uint64_t start = plat_time_ms(), last_announce = 0;
    pb_buf b = {0};

    fd = plat_udp_open(DISCOVERY_PORT);
    if (fd < 0) return -1;

    /* A new instance ID makes every Syncthing that hears it answer at
     * once (it otherwise waits for its next 30-second announcement). */
    g_instance = 0;
    build_announce(&b, our_id);

    while (!stop) {
        uint8_t pkt[2048];
        char from[64] = "";
        discovered d;
        uint64_t now = plat_time_ms();
        int n, i, dup = 0;

        if (now - start >= (uint64_t)timeout_ms) break;
        if (!b.err && (last_announce == 0 || now - last_announce >= 5000)) {
            plat_udp_broadcast(fd, DISCOVERY_PORT, b.buf, (int)b.len);
            last_announce = now;
        }
        st_idle();
        n = plat_udp_recv(fd, pkt, sizeof(pkt), 100, from, sizeof(from));
        if (n <= 0) continue;
        if (!discover_parse(pkt, (size_t)n, from, &d)) continue;
        {
            char ours[ST_DEVICE_ID_STR_LEN];
            st_device_id_format(our_id, ours);
            if (strcmp(ours, d.id) == 0) continue; /* our own broadcast */
        }
        for (i = 0; i < nseen; i++)
            if (strcmp(seen[i], d.id) == 0) dup = 1;
        if (dup) continue;
        if (nseen < MAX_SEEN) snprintf(seen[nseen++], ST_DEVICE_ID_STR_LEN, "%s", d.id);
        st_log("Found Syncthing %.7s at %s:%d\n", d.id, d.host, d.port);
        stop = cb(&d, ctx);
    }
    pb_buf_free(&b);
    plat_close_socket(fd);
    return nseen;
}
