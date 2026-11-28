#include "lz4.h"

#include <string.h>

/* Reads an LZ4 length extension: bytes of 255 continue, anything less ends. */
static int read_len(const uint8_t **ip, const uint8_t *iend, size_t *len)
{
    uint8_t b;
    do {
        if (*ip >= iend) return -1;
        b = *(*ip)++;
        if (*len > (size_t)-1 - 255) return -1;
        *len += b;
    } while (b == 255);
    return 0;
}

long lz4_decompress_block(const uint8_t *src, size_t srclen,
                          uint8_t *dst, size_t dstcap)
{
    const uint8_t *ip = src, *iend = src + srclen;
    uint8_t *op = dst, *oend = dst + dstcap;

    if (srclen == 0) return -1;
    for (;;) {
        uint8_t token;
        size_t lit, match, offset;

        if (ip >= iend) return -1;
        token = *ip++;

        lit = token >> 4;
        if (lit == 15 && read_len(&ip, iend, &lit) < 0) return -1;
        if (lit > (size_t)(iend - ip) || lit > (size_t)(oend - op)) return -1;
        memcpy(op, ip, lit);
        ip += lit;
        op += lit;

        if (ip == iend) break; /* the last sequence has literals only */

        if (iend - ip < 2) return -1;
        offset = (size_t)ip[0] | ((size_t)ip[1] << 8);
        ip += 2;
        if (offset == 0 || offset > (size_t)(op - dst)) return -1;

        match = token & 15;
        if (match == 15 && read_len(&ip, iend, &match) < 0) return -1;
        match += 4;
        if (match > (size_t)(oend - op)) return -1;

        /* Byte by byte: source and destination may overlap (repeats). */
        {
            const uint8_t *m = op - offset;
            while (match--) *op++ = *m++;
        }
    }
    return (long)(op - dst);
}
