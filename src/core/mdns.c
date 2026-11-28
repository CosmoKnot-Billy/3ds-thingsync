#include "mdns.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "../platform/platform.h"

#define MDNS_PORT 5353
#define MDNS_GROUP "224.0.0.251"

static int g_fd = -1;

int mdns_start(void)
{
    g_fd = plat_udp_mcast_open(MDNS_PORT, MDNS_GROUP);
    return g_fd < 0 ? -1 : 0;
}

void mdns_stop(void)
{
    if (g_fd >= 0) plat_close_socket(g_fd);
    g_fd = -1;
}

/* Does the name at q[*pos] equal MDNS_NAME.local? Moves *pos past it.
 * -1 for a malformed name. (Compressed names never match: a question's
 * own name is written out in full.) */
static int name_is_ours(const unsigned char *q, int qlen, int *pos)
{
    static const char *const want[] = {MDNS_NAME, "local"};
    int p = *pos, part = 0, ours = 1;
    for (;;) {
        int n, i;
        if (p >= qlen) return -1;
        n = q[p++];
        if (n == 0) break;
        if ((n & 0xC0) == 0xC0) { /* pointer: ends the name */
            if (p >= qlen) return -1;
            p++;
            ours = 0;
            break;
        }
        if (n > 63 || p + n > qlen) return -1;
        if (part >= 2 || (int)strlen(want[part]) != n) ours = 0;
        else
            for (i = 0; i < n; i++)
                if (tolower(q[p + i]) != want[part][i]) ours = 0;
        p += n;
        part++;
    }
    *pos = p;
    return ours && part == 2;
}

static int parse_ip(const char *ip, unsigned char out[4])
{
    unsigned a, b, c, d;
    if (!ip || sscanf(ip, "%u.%u.%u.%u", &a, &b, &c, &d) != 4 || a > 255 || b > 255 || c > 255 || d > 255)
        return -1;
    out[0] = (unsigned char)a; out[1] = (unsigned char)b; out[2] = (unsigned char)c; out[3] = (unsigned char)d;
    return 0;
}

int mdns_answer(const unsigned char *q, int qlen, const char *ip, unsigned char *out, int cap)
{
    int nq, i, pos = 12, asked = 0, n;
    unsigned char addr[4];
    if (qlen < 12 || (q[2] & 0x80) || parse_ip(ip, addr) < 0) return 0; /* not a query */
    nq = (q[4] << 8) | q[5];
    for (i = 0; i < nq; i++) {
        int ours = name_is_ours(q, qlen, &pos), type;
        if (ours < 0 || pos + 4 > qlen) return 0;
        type = (q[pos] << 8) | q[pos + 1];
        pos += 4;
        if (ours && (type == 1 || type == 255)) asked = 1;
    }
    if (!asked) return 0;
    /* header: id 0, response + authoritative, 0 questions, 1 answer */
    n = 0;
    if (cap < 12 + 1 + (int)strlen(MDNS_NAME) + 7 + 10 + 4) return 0;
    memset(out, 0, 12);
    out[2] = 0x84;
    out[7] = 1;
    n = 12;
    out[n++] = (unsigned char)strlen(MDNS_NAME);
    memcpy(out + n, MDNS_NAME, strlen(MDNS_NAME));
    n += (int)strlen(MDNS_NAME);
    out[n++] = 5;
    memcpy(out + n, "local", 5);
    n += 5;
    out[n++] = 0;
    out[n++] = 0; out[n++] = 1;      /* type A */
    out[n++] = 0x80; out[n++] = 1;   /* class IN, cache-flush */
    out[n++] = 0; out[n++] = 0; out[n++] = 0; out[n++] = 120; /* TTL 2 min */
    out[n++] = 0; out[n++] = 4;
    memcpy(out + n, addr, 4);
    n += 4;
    return n;
}

void mdns_poll(const char *ip)
{
    unsigned char q[1500], a[128];
    char from[64];
    int i;
    if (g_fd < 0 || !ip || !ip[0]) return;
    for (i = 0; i < 8; i++) { /* a few per call; never blocks */
        int n = plat_udp_recv(g_fd, q, sizeof(q), 0, from, sizeof(from)), m;
        if (n <= 0) return;
        m = mdns_answer(q, n, ip, a, sizeof(a));
        if (m > 0) plat_udp_send(g_fd, MDNS_GROUP, MDNS_PORT, a, m);
    }
}
