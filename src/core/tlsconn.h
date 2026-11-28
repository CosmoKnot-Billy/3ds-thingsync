/* Our identity (certificate + key) and one TLS 1.3 connection to a
 * Syncthing device, with ALPN bep/1.0 and the peer's device ID pinned. */
#ifndef ST_TLSCONN_H
#define ST_TLSCONN_H

#include <stddef.h>
#include <stdint.h>

#include "deviceid.h"

typedef struct {
    uint8_t cert[2048];
    int cert_len;
    uint8_t key[256];
    int key_len;
    uint8_t id[32];                        /* SHA-256 of cert */
    char id_str[ST_DEVICE_ID_STR_LEN];
} st_identity;

/* Loads cert.der + key.der from state_dir, or makes and saves new ones.
 * Returns 0 if loaded, 1 if newly created, negative on error. */
int st_identity_load_or_create(st_identity *me, const char *state_dir);

typedef struct st_conn_s {
    void *ctx, *ssl; /* WOLFSSL_CTX*, WOLFSSL* */
    int fd;
    uint8_t peer_id[32];
    uint8_t *rbuf;  /* read-ahead buffer: fewer, larger network reads */
    int rlen, rpos;
    char peer_id_str[ST_DEVICE_ID_STR_LEN];
} st_conn;

/* Connects and handshakes. If expect_peer is not NULL, the peer must have
 * that device ID or the connection is refused (ST_EPEER). */
int st_conn_open(st_conn *c, const st_identity *me, const char *host,
                 const char *port, const char *expect_peer);

/* TLS server side on an accepted socket (it is closed on failure). The
 * caller checks c->peer_id_str: anyone with a certificate gets this far. */
int st_conn_accept(st_conn *c, const st_identity *me, int fd);

/* Reads exactly len bytes. With may_timeout set, returns ST_ETIMEOUT if
 * nothing at all arrived within the socket timeout. */
int st_conn_read(st_conn *c, void *buf, size_t len, int may_timeout);
int st_conn_write(st_conn *c, const void *buf, size_t len);
/* 1 if something can be read now or arrives within timeout_ms. */
int st_conn_wait(st_conn *c, int timeout_ms);
void st_conn_close(st_conn *c);
/* Hands a connection to another st_conn variable (src is left empty). */
void st_conn_move(st_conn *dst, st_conn *src);

/* Random bytes from wolfSSL's generator (seeded from the platform). */
int st_random(void *out, size_t len);

#endif
