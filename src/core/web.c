#include "web.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "../platform/platform.h"
#include "st.h"

#define MAX_HEADER (8 * 1024)
#define MAX_BODY (256 * 1024)
#define READ_TIMEOUT_MS 2000

int web_start(web_server *s, int port, int loopback, web_handler h, void *ctx)
{
    s->handler = h;
    s->ctx = ctx;
    s->fd = plat_tcp_listen(port, loopback);
    return s->fd < 0 ? -1 : 0;
}

void web_stop(web_server *s)
{
    if (s->fd >= 0) plat_close_socket(s->fd);
    s->fd = -1;
}

static int send_all(int fd, const char *p, size_t n)
{
    while (n > 0) {
        int k = plat_send(fd, p, n > 32768 ? 32768 : (int)n);
        if (k < 0) return -1;
        p += k;
        n -= (size_t)k;
    }
    return 0;
}

static const char *reason(int status)
{
    switch (status) {
    case 200: return "OK";
    case 204: return "No Content";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 413: return "Payload Too Large";
    default: return "Error";
    }
}

static void respond(int fd, web_resp *r)
{
    char head[600];
    const char *body = r->body ? r->body : r->static_body;
    size_t len = body ? r->len : 0;
    int n = snprintf(head, sizeof(head),
                     "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %lu\r\n"
                     "Cache-Control: no-store\r\nConnection: close\r\n"
                     "X-Content-Type-Options: nosniff\r\n%s\r\n",
                     r->status, reason(r->status), r->ctype ? r->ctype : "application/json",
                     (unsigned long)len, r->extra_headers ? r->extra_headers : "");
    if (send_all(fd, head, (size_t)n) == 0 && len) send_all(fd, body, len);
}

static void simple(int fd, int status, const char *text)
{
    web_resp r;
    memset(&r, 0, sizeof(r));
    r.status = status;
    r.ctype = "text/plain; charset=utf-8";
    r.static_body = text;
    r.len = strlen(text);
    respond(fd, &r);
}

/* Finds a header's value (case-insensitive name) in the header block. */
static int header(const char *head, const char *name, char *out, size_t cap)
{
    size_t nl = strlen(name);
    const char *p = strstr(head, "\r\n");
    while (p && p[2]) {
        p += 2;
        if (strncasecmp(p, name, nl) == 0 && p[nl] == ':') {
            const char *v = p + nl + 1, *e;
            while (*v == ' ' || *v == '\t') v++;
            e = strstr(v, "\r\n");
            if (!e) e = v + strlen(v);
            snprintf(out, cap, "%.*s", (int)(e - v), v);
            return 1;
        }
        p = strstr(p, "\r\n");
    }
    return 0;
}

static void serve_one(web_server *s, int fd, const char *ip)
{
    char *buf = malloc(MAX_HEADER + 1);
    char *body = NULL, *hend, tmp[64];
    size_t got = 0, clen = 0, have;
    web_req req;
    web_resp resp;
    uint64_t start = plat_time_ms();

    if (!buf) return;
    /* headers */
    for (;;) {
        int n;
        buf[got] = 0;
        if ((hend = strstr(buf, "\r\n\r\n")) != NULL) break;
        if (got >= MAX_HEADER || plat_time_ms() - start > READ_TIMEOUT_MS) {
            simple(fd, 400, "Request too big or too slow\n");
            free(buf);
            return;
        }
        n = plat_recv(fd, buf + got, (int)(MAX_HEADER - got), READ_TIMEOUT_MS);
        if (n <= 0) { free(buf); return; }
        got += (size_t)n;
    }
    hend[2] = 0; /* header block ends with one \r\n */
    memset(&req, 0, sizeof(req));
    snprintf(req.from_ip, sizeof(req.from_ip), "%s", ip);
    {
        const char *sp1 = strchr(buf, ' '), *sp2 = sp1 ? strchr(sp1 + 1, ' ') : NULL, *q;
        if (!sp1 || !sp2 || sp1 - buf >= (long)sizeof(req.method)) {
            simple(fd, 400, "Bad request\n");
            free(buf);
            return;
        }
        snprintf(req.method, sizeof(req.method), "%.*s", (int)(sp1 - buf), buf);
        sp1++;
        q = memchr(sp1, '?', (size_t)(sp2 - sp1));
        snprintf(req.path, sizeof(req.path), "%.*s", (int)((q ? q : sp2) - sp1), sp1);
        if (q) snprintf(req.query, sizeof(req.query), "%.*s", (int)(sp2 - q - 1), q + 1);
    }
    header(buf, "Authorization", req.auth, sizeof(req.auth));
    header(buf, "Host", req.host, sizeof(req.host));
    req.api_header = header(buf, "X-3DS-Sync", tmp, sizeof(tmp)) && strcmp(tmp, "1") == 0;
    if (header(buf, "Content-Length", tmp, sizeof(tmp))) clen = (size_t)strtoul(tmp, NULL, 10);
    if (clen > MAX_BODY) {
        simple(fd, 413, "Too big\n");
        free(buf);
        return;
    }
    /* body: part may already be in buf after the headers */
    if (clen > 0) {
        if (!(body = malloc(clen + 1))) { free(buf); return; }
        have = got - (size_t)(hend + 4 - buf);
        if (have > clen) have = clen;
        memcpy(body, hend + 4, have);
        while (have < clen) {
            int n = plat_recv(fd, body + have, (int)(clen - have), READ_TIMEOUT_MS);
            if (n <= 0) { free(body); free(buf); return; }
            have += (size_t)n;
        }
        body[clen] = 0;
    }
    req.body = body;
    req.body_len = clen;

    memset(&resp, 0, sizeof(resp));
    resp.status = 200;
    s->handler(&req, &resp, s->ctx);
    respond(fd, &resp);
    free(resp.body);
    free(body);
    free(buf);
}

void web_poll(web_server *s, unsigned budget_ms)
{
    uint64_t start = plat_time_ms();
    if (s->fd < 0) return;
    do {
        char ip[48];
        int fd = plat_tcp_accept(s->fd, ip, sizeof(ip));
        if (fd < 0) return;
        serve_one(s, fd, ip);
        plat_close_socket(fd);
    } while (plat_time_ms() - start < budget_ms);
}

static int hexv(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    c = tolower(c);
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

int web_query(const char *q, const char *key, char *out, size_t cap)
{
    size_t kl = strlen(key);
    while (q && *q) {
        const char *end = strchr(q, '&');
        if (!end) end = q + strlen(q);
        if (strncmp(q, key, kl) == 0 && q[kl] == '=') {
            const char *p = q + kl + 1;
            size_t w = 0;
            while (p < end && w + 1 < cap) {
                if (*p == '%' && end - p >= 3 && hexv(p[1]) >= 0 && hexv(p[2]) >= 0) {
                    out[w++] = (char)(hexv(p[1]) * 16 + hexv(p[2]));
                    p += 3;
                } else {
                    out[w++] = *p == '+' ? ' ' : *p;
                    p++;
                }
            }
            out[w] = 0;
            return 1;
        }
        q = *end ? end + 1 : end;
    }
    if (cap) out[0] = 0;
    return 0;
}
