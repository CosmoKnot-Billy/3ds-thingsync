/* wolfSSL feature list for the 3DS build: only what a Syncthing (BEP)
 * client needs. TLS 1.3 client, ECDSA P-256/P-384, Ed25519, X25519,
 * AES-GCM and ChaCha20-Poly1305, certificate generation, ALPN. */
#ifndef USER_SETTINGS_H
#define USER_SETTINGS_H

/* Platform */
#define SINGLE_THREADED
#define NO_FILESYSTEM
#define NO_WRITEV
#define WOLFSSL_SMALL_STACK
#define SIZEOF_LONG_LONG 8

/* Real randomness from the console (see plat_rand_seed in src/platform) */
extern int plat_rand_seed(unsigned char *out, unsigned int len);
#define CUSTOM_RAND_GENERATE_SEED plat_rand_seed

/* TLS: 1.3 only; client, and server for devices connecting to us */
#define WOLFSSL_TLS13
#define WOLFSSL_NO_TLS12
#define NO_OLD_TLS
#define HAVE_TLS_EXTENSIONS
#define HAVE_SUPPORTED_CURVES
#define HAVE_ALPN
#define HAVE_HKDF
#define NO_SESSION_CACHE
#define NO_PSK

/* Public-key: ECC (P-256 + P-384), Ed25519, X25519 */
#define HAVE_ECC
#define HAVE_ECC384
#define ECC_SHAMIR
#define ECC_TIMING_RESISTANT
#define HAVE_ED25519
#define HAVE_CURVE25519
#define CURVE25519_SMALL
#define ED25519_SMALL
#define NO_RSA
#define NO_DH
#define NO_DSA

/* Big-number maths: portable C for now; ARM assembly is a later speed-up */
#define WOLFSSL_SP_MATH_ALL
#define SP_WORD_SIZE 32
#define WOLFSSL_SP_384
#define SP_INT_BITS 384

/* Hashes and ciphers */
#define WOLFSSL_SHA384
#define WOLFSSL_SHA512
#define HAVE_AESGCM
#define GCM_TABLE_4BIT
#define HAVE_CHACHA
#define HAVE_POLY1305
#define NO_MD4
#define NO_MD5
#define NO_DES3
#define NO_RC4
#define NO_PWDBASED

/* Certificates: we make our own self-signed one */
#define WOLFSSL_CERT_GEN
#define WOLFSSL_ASN_TEMPLATE

#endif
