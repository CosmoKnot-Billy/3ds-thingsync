/* Block Exchange Protocol v1: message framing, plus encoders and decoders
 * for the messages we use. Field numbers follow Syncthing v2.0.14's
 * proto/bep/bep.proto. */
#ifndef ST_BEP_H
#define ST_BEP_H

#include <stddef.h>
#include <stdint.h>

#include "pb.h"
#include "tlsconn.h"

#define BEP_HELLO_MAGIC 0x2EA7D90Bu

enum {
    BEP_CLUSTER_CONFIG = 0,
    BEP_INDEX = 1,
    BEP_INDEX_UPDATE = 2,
    BEP_REQUEST = 3,
    BEP_RESPONSE = 4,
    BEP_DOWNLOAD_PROGRESS = 5,
    BEP_PING = 6,
    BEP_CLOSE = 7
};

enum { BEP_FOLDER_SEND_RECEIVE = 0, BEP_FOLDER_SEND_ONLY = 1, BEP_FOLDER_RECEIVE_ONLY = 2 };
enum { BEP_FILE = 0, BEP_DIRECTORY = 1, BEP_SYMLINK_FILE = 2, BEP_SYMLINK_DIR = 3, BEP_SYMLINK = 4 };
enum { BEP_ERR_NONE = 0, BEP_ERR_GENERIC = 1, BEP_ERR_NO_SUCH_FILE = 2, BEP_ERR_INVALID_FILE = 3 };

/* ---- framing ---- */

typedef struct {
    char device_name[64];
    char client_name[32];
    char client_version[32];
    int num_connections;
    int64_t timestamp_ns; /* their clock (UTC), 0 if not sent */
} bep_hello;

int bep_send_hello(st_conn *c, const char *device_name, const char *client_name,
                   const char *client_version, int64_t now_unix);
int bep_recv_hello(st_conn *c, bep_hello *out);

/* Sends one message (never compressed: that is always allowed). */
int bep_send(st_conn *c, int type, const pb_buf *body);
/* Receives one message, decompressing if needed. *msg is malloc'd (the
 * caller frees it). Messages larger than max_len are refused. With
 * may_timeout set, returns ST_ETIMEOUT if nothing arrived. */
int bep_recv(st_conn *c, int *type, uint8_t **msg, size_t *len,
             size_t max_len, int may_timeout);

/* Counters, for tests and the log. */
typedef struct {
    long messages_in, compressed_in;
    /* Download timing in microseconds: waiting for/receiving network data,
     * reading message bodies (network + TLS decryption), LZ4, checksums,
     * SD card writes, screen updates, sending requests; whole downloads. */
    uint64_t net_us, body_us, lz4_us, hash_us, write_us, ui_us, send_us, dl_us;
    uint64_t dl_bytes;
    long net_reads;
} bep_stats;
extern bep_stats g_bep_stats;

/* ---- messages we send ---- */

typedef struct {
    const char *folder_id, *folder_label;
    int folder_type;
    const uint8_t *their_id; const char *their_name;
    int64_t their_max_sequence; uint64_t their_index_id; /* what we have of theirs */
    const uint8_t *our_id; const char *our_name;
    int64_t our_max_sequence; uint64_t our_index_id;
} bep_cc_args;

void bep_enc_cluster_config(pb_buf *b, const bep_cc_args *a);
void bep_enc_request(pb_buf *b, int32_t id, const char *folder, const char *name,
                     int64_t offset, int32_t size, const uint8_t hash[32], int32_t block_no);
void bep_enc_response_error(pb_buf *b, int32_t id, int code);
void bep_enc_close(pb_buf *b, const char *reason);

/* ---- messages we receive ---- */

typedef struct {
    int found_folder, found_device;
    int folder_type;      /* BEP_FOLDER_* as the other side has it */
    int stop_reason;      /* 1 = paused */
    int64_t max_sequence; /* of the device we looked up */
    uint64_t index_id;
} bep_cc_entry;

/* Calls cb for every folder in a ClusterConfig. */
typedef void (*bep_folder_cb)(const char *id, const char *label, void *ctx);
int bep_dec_cc_folders(const uint8_t *msg, size_t len, bep_folder_cb cb, void *ctx);

/* Looks up one folder and one device inside a ClusterConfig. */
int bep_dec_cc_lookup(const uint8_t *msg, size_t len, const char *folder_id,
                      const uint8_t device_id[32], bep_cc_entry *out);

typedef struct {
    int64_t offset;
    int32_t size;
    uint8_t hash[32];
} st_block;

typedef struct {
    uint64_t id, value;
} st_counter;

typedef struct {
    char *name;
    int type;
    int64_t size;
    int64_t mod_s;
    int32_t mod_ns;
    uint32_t permissions;
    int deleted, invalid, no_permissions;
    int64_t sequence;
    int32_t block_size;
    int nblocks;
    st_block *blocks;
    int nversion;
    st_counter *version;
    uint64_t modified_by;          /* short ID of the device that changed it */
    int has_blocks_hash, has_prev_blocks_hash;
    uint8_t blocks_hash[32];       /* SHA-256 of all block hashes */
    uint8_t prev_blocks_hash[32];  /* blocks_hash of the version this replaced */
    /* Local only (index.db, never sent): the file as we last saw it on disk. */
    int64_t local_mtime_s;
    int32_t local_mtime_ns;
    /* Size on disk when it differs from the size Syncthing knows (a file
     * stored in another form, e.g. a converted save state). */
    int has_local_size;
    int64_t local_size;
    int scan_seen; /* scratch for the scanner; never stored */
} st_file;

/* Field numbers for the local-only fields when saved in index.db. */
#define ST_FIELD_LOCAL_MTIME_S 2000
#define ST_FIELD_LOCAL_MTIME_NS 2001
#define ST_FIELD_LOCAL_SIZE 2002

void st_file_free(st_file *f);
/* Deep copy. Returns NULL if out of memory. */
st_file *st_file_dup(const st_file *f);

/* Encodes a FileInfo (with the local-only fields if include_local). */
void bep_enc_fileinfo(pb_buf *b, const st_file *f, int include_local);
/* Decodes one FileInfo (including local-only fields if present). */
st_file *bep_dec_fileinfo(const uint8_t *data, size_t len);

/* Index (update = 0) or IndexUpdate (update = 1) with n files. */
void bep_enc_index(pb_buf *b, const char *folder, st_file *const *files, int n,
                   int update, int64_t prev_sequence);
void bep_enc_response(pb_buf *b, int32_t id, const uint8_t *data, size_t len);

typedef struct {
    int32_t id;
    char folder[256];
    char name[1024];
    int64_t offset;
    int32_t size;
    int has_hash;
    uint8_t hash[32];
} bep_request;
int bep_dec_request(const uint8_t *msg, size_t len, bep_request *out);

/* Decodes an Index or IndexUpdate. Calls on_file for each FileInfo; the
 * callback takes ownership of the st_file (and must free it). */
typedef int (*bep_file_cb)(st_file *f, void *ctx);
/* Just the folder ID of an Index or IndexUpdate. */
void bep_peek_index_folder(const uint8_t *msg, size_t len, char *folder, size_t folder_cap);
int bep_dec_index(const uint8_t *msg, size_t len, char *folder, size_t folder_cap,
                  int64_t *last_sequence, int64_t *prev_sequence,
                  bep_file_cb on_file, void *ctx);

int bep_dec_response(const uint8_t *msg, size_t len, int32_t *id,
                     const uint8_t **data, size_t *data_len, int *code);
int bep_dec_request_id(const uint8_t *msg, size_t len, int32_t *id);
void bep_dec_close(const uint8_t *msg, size_t len, char *reason, size_t cap);

#endif
