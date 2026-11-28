/* A tiny HTTP/1.1 server for the settings web page. It never runs on its
 * own: the app calls web_poll() often (between sync steps and while
 * idle), which answers whatever browsers are waiting and returns. One
 * request per connection; small requests only. */
#ifndef ST_WEB_H
#define ST_WEB_H

#include <stddef.h>

typedef struct {
    char method[8];
    char path[512];     /* without the query */
    char query[512];    /* after '?', still %-encoded */
    char auth[128];     /* Authorization header */
    int api_header;     /* had "X-3DS-Sync: 1" (set by our page's scripts) */
    const char *body;
    size_t body_len;
    char from_ip[48];
    char host[128];     /* Host header, "" if none */
} web_req;

typedef struct {
    int status;            /* 200 by default */
    const char *ctype;     /* "application/json" by default */
    char *body;            /* malloc'd; freed by the server */
    const char *static_body; /* or this (not freed) */
    size_t len;
    const char *extra_headers; /* e.g. "WWW-Authenticate: ...\r\n" */
} web_resp;

typedef void (*web_handler)(const web_req *req, web_resp *resp, void *ctx);

typedef struct {
    int fd;
    web_handler handler;
    void *ctx;
} web_server;

/* Starts listening. loopback = only this machine (Mac tests). 0 or -1. */
int web_start(web_server *s, int port, int loopback, web_handler h, void *ctx);
/* Answers waiting browsers; spends at most ~budget_ms when busy. */
void web_poll(web_server *s, unsigned budget_ms);
void web_stop(web_server *s);

/* Decodes a %-encoded query value: web_query(q, "path", out, cap). 1 if found. */
int web_query(const char *query, const char *key, char *out, size_t cap);

#endif
