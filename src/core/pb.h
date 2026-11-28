/* Minimal protobuf (proto3) wire-format reader and writer.
 * Only what BEP needs: varints, length-delimited fields, and skipping
 * fixed32/fixed64 fields we don't use. No allocation in the reader:
 * byte/string fields point into the message buffer. */
#ifndef ST_PB_H
#define ST_PB_H

#include <stddef.h>
#include <stdint.h>

enum { PB_VARINT = 0, PB_FIXED64 = 1, PB_LEN = 2, PB_FIXED32 = 5 };

typedef struct {
    const uint8_t *p, *end;
    int err; /* set on malformed input; all reads then return 0 */
} pb_reader;

pb_reader pb_reader_init(const uint8_t *data, size_t len);
/* Reads the next field tag. Returns 1 if there is one, 0 at end or on error. */
int pb_next(pb_reader *r, uint32_t *field, int *wiretype);
uint64_t pb_varint(pb_reader *r);
/* Length-delimited field: points *data into the buffer. */
size_t pb_bytes(pb_reader *r, const uint8_t **data);
/* Same, as a reader over the embedded message. */
pb_reader pb_sub(pb_reader *r);
void pb_skip(pb_reader *r, int wiretype);

typedef struct {
    uint8_t *buf;
    size_t len, cap;
    int err; /* out of memory */
} pb_buf;

void pb_buf_free(pb_buf *b);
void pb_put_raw(pb_buf *b, const void *data, size_t len);
void pb_put_varint_field(pb_buf *b, uint32_t field, uint64_t v);
void pb_put_bytes_field(pb_buf *b, uint32_t field, const void *data, size_t len);
void pb_put_string_field(pb_buf *b, uint32_t field, const char *s);
/* Appends a finished sub-message as a length-delimited field, then frees it. */
void pb_put_message_field(pb_buf *b, uint32_t field, pb_buf *sub);

#endif
