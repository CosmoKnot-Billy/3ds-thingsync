#include "deviceid.h"

#include <ctype.h>
#include <string.h>

static const char B32[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";

void st_device_id_format(const uint8_t hash[32], char out[ST_DEVICE_ID_STR_LEN])
{
    char b32[53], full[56];
    uint32_t acc = 0;
    int bits = 0, n = 0, i, g;

    for (i = 0; i < 32; i++) {
        acc = (acc << 8) | hash[i];
        bits += 8;
        while (bits >= 5) {
            b32[n++] = B32[(acc >> (bits - 5)) & 31];
            bits -= 5;
        }
    }
    b32[n++] = B32[(acc << (5 - bits)) & 31]; /* 256 bits leave 1 over */

    /* Luhn mod 32 check character after each group of 13. */
    for (g = 0; g < 4; g++) {
        int factor = 1, sum = 0;
        for (i = 0; i < 13; i++) {
            char c = b32[g * 13 + i];
            int add = factor * (int)(strchr(B32, c) - B32);
            factor = (factor == 2) ? 1 : 2;
            sum += add / 32 + add % 32;
            full[g * 14 + i] = c;
        }
        full[g * 14 + 13] = B32[(32 - sum % 32) % 32];
    }
    for (i = 0, n = 0; i < 56; i++) {
        if (i && i % 7 == 0) out[n++] = '-';
        out[n++] = full[i];
    }
    out[n] = 0;
}

static void normalize(const char *in, char *out, size_t cap)
{
    size_t n = 0;
    for (; *in && n + 1 < cap; in++) {
        if (*in == '-' || *in == ' ') continue;
        out[n++] = (char)toupper((unsigned char)*in);
    }
    out[n] = 0;
}

int st_device_id_equal(const char *a, const char *b)
{
    char na[80], nb[80];
    normalize(a, na, sizeof(na));
    normalize(b, nb, sizeof(nb));
    return strlen(na) == 56 && strcmp(na, nb) == 0;
}
