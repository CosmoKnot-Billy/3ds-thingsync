/* LZ4 block-format decompression (no frame format), bounds-checked.
 * BEP compresses a message as: 4-byte big-endian uncompressed size,
 * then one LZ4 block. */
#ifndef ST_LZ4_H
#define ST_LZ4_H

#include <stddef.h>
#include <stdint.h>

/* Returns the number of bytes written to dst, or -1 if the input is
 * malformed or would overflow dst. */
long lz4_decompress_block(const uint8_t *src, size_t srclen,
                          uint8_t *dst, size_t dstcap);

#endif
