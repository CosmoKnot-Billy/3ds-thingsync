#include <wolfssl/wolfcrypt/settings.h>
#include <wolfssl/ssl.h>
#include <wolfssl/wolfcrypt/asn_public.h>
#include <wolfssl/wolfcrypt/ecc.h>
#include <wolfssl/wolfcrypt/random.h>
#include <wolfssl/wolfcrypt/hash.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"
#include "../platform/platform.h"
#include "bep.h"
#include "st.h"
#include "tlsconn.h"

#define CONNECT_TIMEOUT_S 10
#define SOCKET_TIMEOUT_MS 30000 /* one wait; reads retry a few times */
#define READ_RETRIES 4          /* so up to ~2 minutes inside one message */

static WC_RNG g_rng;
static int g_rng_ready;

static int rng(WC_RNG **out)
{
    if (!g_rng_ready) {
        if (wc_InitRng(&g_rng) != 0) return ST_EIO;
        g_rng_ready = 1;
    }
    *out = &g_rng;
    return 0;
}

int st_random(void *out, size_t len)
{
    WC_RNG *r;
    if (rng(&r) < 0) return ST_EIO;
    return wc_RNG_GenerateBlock(r, out, (word32)len) == 0 ? 0 : ST_EIO;
}

/* ---- identity ---- */

static int read_file(const char *path, uint8_t *buf, int cap)
{
    FILE *f = fopen(path, "rb");
    int n;
    if (!f) return -1;
    n = (int)fread(buf, 1, (size_t)cap, f);
    if (!feof(f)) n = -1; /* larger than the buffer: not ours */
    fclose(f);
    return n;
}

static int write_file(const char *path, const uint8_t *buf, int len)
{
    FILE *f = fopen(path, "wb");
    int ok;
    if (!f) return -1;
    ok = fwrite(buf, 1, (size_t)len, f) == (size_t)len;
    ok = (fclose(f) == 0) && ok;
    return ok ? 0 : -1;
}

static int make_identity(st_identity *me)
{
    WC_RNG *r;
    ecc_key key;
    Cert cert;
    int ret = ST_EIO;

    if (rng(&r) < 0) return ST_EIO;
    wc_ecc_init(&key);
    if (wc_ecc_make_key_ex(r, 32, &key, ECC_SECP256R1) != 0) goto out;
    wc_InitCert(&cert);
    strcpy(cert.subject.commonName, "syncthing"); /* Syncthing's default */
    cert.daysValid = 365 * 20;
    cert.sigType = CTC_SHA256wECDSA;
    if (wc_MakeCert(&cert, me->cert, sizeof(me->cert), NULL, &key, r) < 0) goto out;
    me->cert_len = wc_SignCert(cert.bodySz, cert.sigType, me->cert,
                               sizeof(me->cert), NULL, &key, r);
    if (me->cert_len < 0) goto out;
    me->key_len = wc_EccKeyToDer(&key, me->key, sizeof(me->key));
    if (me->key_len < 0) goto out;
    ret = 0;
out:
    wc_ecc_free(&key);
    return ret;
}

int st_identity_load_or_create(st_identity *me, const char *state_dir)
{
    char cpath[512], kpath[512];
    int created = 0;

    snprintf(cpath, sizeof(cpath), "%s/cert.der", state_dir);
    snprintf(kpath, sizeof(kpath), "%s/key.der", state_dir);
    me->cert_len = read_file(cpath, me->cert, sizeof(me->cert));
    me->key_len = read_file(kpath, me->key, sizeof(me->key));
    if (me->cert_len <= 0 || me->key_len <= 0) {
        if (me->cert_len > 0 || me->key_len > 0) {
            st_log("Only one of cert.der / key.der exists in %s; refusing to "
                   "replace it. Move both away to make a new identity.\n", state_dir);
            return ST_ECONFIG;
        }
        if (make_identity(me) < 0) {
            st_log("Could not make a certificate\n");
            return ST_EIO;
        }
        if (write_file(kpath, me->key, me->key_len) < 0 ||
            write_file(cpath, me->cert, me->cert_len) < 0) {
            st_log("Could not save the certificate in %s\n", state_dir);
            return ST_EIO;
        }
        created = 1;
    }
    wc_Sha256Hash(me->cert, (word32)me->cert_len, me->id);
    st_device_id_format(me->id, me->id_str);
    return created;
}

/* ---- connection ---- */

/* The peer's certificate, captured during the handshake. Syncthing certs
 * are self-signed: trust comes from the device ID, checked after the
 * handshake, not from a CA. wolfSSL still verifies that the peer owns the
 * certificate's key (TLS 1.3 CertificateVerify). */
static uint8_t g_peer_der[4096];
static word32 g_peer_len;

static int verify_cb(int preverify, WOLFSSL_X509_STORE_CTX *store)
{
    (void)preverify;
    if (store->totalCerts > 0 && store->certs[0].length <= sizeof(g_peer_der)) {
        g_peer_len = store->certs[0].length;
        memcpy(g_peer_der, store->certs[0].buffer, g_peer_len);
    }
    return 1;
}

/* wolfSSL network callbacks: our own, so timeouts work the same on every
 * platform (the 3DS has no socket receive timeout option). */
#define READ_AHEAD (32 * 1024)

static int io_recv(WOLFSSL *ssl, char *buf, int sz, void *ctx)
{
    st_conn *c = ctx;
    int n;
    (void)ssl;
    if (c->rpos >= c->rlen) {
        /* wolfSSL asks for 5-byte headers and then record bodies; reading
         * whatever has arrived in one go is much faster on the 3DS. */
        uint64_t t0 = plat_time_us();
        {
            /* Wait in short slices so the app can answer its web page. */
            int waited = 0;
            while (waited < SOCKET_TIMEOUT_MS && !plat_wait_readable(c->fd, 100)) {
                waited += 100;
                st_idle();
            }
        }
        n = plat_recv(c->fd, c->rbuf, READ_AHEAD, 100);
        g_bep_stats.net_us += plat_time_us() - t0;
        g_bep_stats.net_reads++;
        if (n > 0) {
            c->rlen = n;
            c->rpos = 0;
        }
    } else {
        n = 1;
    }
    if (n > 0) {
        int take = c->rlen - c->rpos < sz ? c->rlen - c->rpos : sz;
        memcpy(buf, c->rbuf + c->rpos, (size_t)take);
        c->rpos += take;
        return take;
    }
    if (n == 0) return WOLFSSL_CBIO_ERR_CONN_CLOSE;
    if (n == PLAT_TIMEOUT) return WOLFSSL_CBIO_ERR_WANT_READ;
    return WOLFSSL_CBIO_ERR_GENERAL;
}

static int io_send(WOLFSSL *ssl, char *buf, int sz, void *ctx)
{
    st_conn *c = ctx;
    int n = plat_send(c->fd, buf, sz);
    (void)ssl;
    if (n > 0) return n;
    if (n == 0) return WOLFSSL_CBIO_ERR_WANT_WRITE;
    return WOLFSSL_CBIO_ERR_CONN_CLOSE;
}

/* TLS on an open socket c->fd, as client or server (server: the other
 * side must show a certificate). Fills in the peer's device ID. */
static int handshake(st_conn *c, const st_identity *me, int server)
{
    WOLFSSL_CTX *ctx;
    WOLFSSL *ssl;
    int err;

    ctx = wolfSSL_CTX_new(server ? wolfTLSv1_3_server_method() : wolfTLSv1_3_client_method());
    if (!ctx) return ST_ENOMEM;
    c->ctx = ctx;
    wolfSSL_CTX_set_verify(ctx,
                           WOLFSSL_VERIFY_PEER | (server ? WOLFSSL_VERIFY_FAIL_IF_NO_PEER_CERT : 0),
                           verify_cb);
    if (wolfSSL_CTX_use_certificate_buffer(ctx, me->cert, me->cert_len,
            WOLFSSL_FILETYPE_ASN1) != WOLFSSL_SUCCESS ||
        wolfSSL_CTX_use_PrivateKey_buffer(ctx, me->key, me->key_len,
            WOLFSSL_FILETYPE_ASN1) != WOLFSSL_SUCCESS) {
        st_log("Could not load our certificate into TLS\n");
        return ST_EIO;
    }
    ssl = wolfSSL_new(ctx);
    if (!ssl) return ST_ENOMEM;
    c->ssl = ssl;
    wolfSSL_SSLSetIORecv(ssl, io_recv);
    wolfSSL_SSLSetIOSend(ssl, io_send);
    wolfSSL_SetIOReadCtx(ssl, c);
    wolfSSL_SetIOWriteCtx(ssl, c);
    wolfSSL_UseALPN(ssl, (char *)"bep/1.0", 7, WOLFSSL_ALPN_FAILED_ON_MISMATCH);

    g_peer_len = 0;
    {
        int tries = 0, r;
        while ((r = server ? wolfSSL_accept(ssl) : wolfSSL_connect(ssl)) != WOLFSSL_SUCCESS &&
               wolfSSL_get_error(ssl, r) == WOLFSSL_ERROR_WANT_READ && ++tries <= READ_RETRIES) {
        }
        err = r == WOLFSSL_SUCCESS ? 0 : wolfSSL_get_error(ssl, r);
    }
    if (err != 0) {
        char msg[80];
        wolfSSL_ERR_error_string((unsigned long)err, msg);
        st_log("TLS handshake failed (%d: %s)\n", err, msg);
        return ST_EIO;
    }
    if (g_peer_len == 0) {
        st_log("TLS handshake gave no peer certificate\n");
        return ST_EPEER;
    }
    wc_Sha256Hash(g_peer_der, g_peer_len, c->peer_id);
    st_device_id_format(c->peer_id, c->peer_id_str);
    return ST_OK;
}

static int conn_init(st_conn *c)
{
    memset(c, 0, sizeof(*c));
    c->fd = -1;
    c->rbuf = malloc(READ_AHEAD);
    if (!c->rbuf) return ST_ENOMEM;
    wolfSSL_Init();
    return ST_OK;
}

int st_conn_open(st_conn *c, const st_identity *me, const char *host,
                 const char *port, const char *expect_peer)
{
    int ret;
    if ((ret = conn_init(c)) < 0) return ret;
    c->fd = plat_tcp_connect(host, port, CONNECT_TIMEOUT_S);
    if (c->fd < 0) {
        st_conn_close(c);
        return ST_EIO;
    }
    if ((ret = handshake(c, me, 0)) < 0) {
        st_conn_close(c);
        return ret;
    }
    if (expect_peer && !st_device_id_equal(expect_peer, c->peer_id_str)) {
        st_log("Refusing: the device at %s:%s is %s, not the expected %s\n",
               host, port, c->peer_id_str, expect_peer);
        st_conn_close(c);
        return ST_EPEER;
    }
    st_log("TLS cipher: %s\n", wolfSSL_get_cipher((WOLFSSL *)c->ssl));
    return ST_OK;
}

int st_conn_accept(st_conn *c, const st_identity *me, int fd)
{
    int ret;
    if ((ret = conn_init(c)) < 0) {
        plat_close_socket(fd);
        return ret;
    }
    c->fd = fd;
    if ((ret = handshake(c, me, 1)) < 0) {
        st_conn_close(c);
        return ret;
    }
    return ST_OK;
}

int st_conn_wait(st_conn *c, int timeout_ms)
{
    if (c->rpos < c->rlen || wolfSSL_pending((WOLFSSL *)c->ssl) > 0) return 1;
    return plat_wait_readable(c->fd, timeout_ms);
}

int st_conn_read(st_conn *c, void *buf, size_t len, int may_timeout)
{
    uint8_t *p = buf;
    size_t got = 0;
    int retries = 0;

    while (got < len) {
        int chunk = len - got > 0x40000000 ? 0x40000000 : (int)(len - got);
        int n = wolfSSL_read((WOLFSSL *)c->ssl, p + got, chunk);
        if (n > 0) {
            got += (size_t)n;
            continue;
        }
        switch (wolfSSL_get_error((WOLFSSL *)c->ssl, n)) {
        case WOLFSSL_ERROR_WANT_READ:
            if (got == 0 && may_timeout) return ST_ETIMEOUT;
            if (++retries > READ_RETRIES) return ST_ETIMEOUT;
            continue;
        case WOLFSSL_ERROR_ZERO_RETURN:
        case SOCKET_PEER_CLOSED_E:
            return ST_ECLOSED;
        default:
            return got == 0 ? ST_ECLOSED : ST_EIO;
        }
    }
    return ST_OK;
}

int st_conn_write(st_conn *c, const void *buf, size_t len)
{
    const uint8_t *p = buf;
    size_t done = 0;

    while (done < len) {
        int chunk = len - done > 0x40000000 ? 0x40000000 : (int)(len - done);
        int n = wolfSSL_write((WOLFSSL *)c->ssl, p + done, chunk);
        if (n <= 0) {
            int err = wolfSSL_get_error((WOLFSSL *)c->ssl, n);
            if (err == WOLFSSL_ERROR_WANT_WRITE) continue;
            return ST_EIO;
        }
        done += (size_t)n;
    }
    return ST_OK;
}

void st_conn_move(st_conn *dst, st_conn *src)
{
    *dst = *src;
    if (dst->ssl) { /* the network callbacks find the connection by address */
        wolfSSL_SetIOReadCtx((WOLFSSL *)dst->ssl, dst);
        wolfSSL_SetIOWriteCtx((WOLFSSL *)dst->ssl, dst);
    }
    src->ssl = src->ctx = NULL;
    src->rbuf = NULL;
    src->fd = -1;
    src->rlen = src->rpos = 0;
}

void st_conn_close(st_conn *c)
{
    if (c->ssl) {
        wolfSSL_shutdown((WOLFSSL *)c->ssl);
        wolfSSL_free((WOLFSSL *)c->ssl);
    }
    if (c->fd >= 0) plat_close_socket(c->fd);
    if (c->ctx) wolfSSL_CTX_free((WOLFSSL_CTX *)c->ctx);
    c->ssl = c->ctx = NULL;
    c->fd = -1;
    free(c->rbuf);
    c->rbuf = NULL;
    c->rlen = c->rpos = 0;
}
