#include "vv.h"

#include <stdlib.h>
#include <string.h>

int vv_compare(const st_counter *a, int na, const st_counter *b, int nb)
{
    int ai = 0, bi = 0, result = VV_EQUAL;

    while (ai < na || bi < nb) {
        int a_missing = ai >= na, b_missing = bi >= nb;
        st_counter av = a_missing ? (st_counter){0, 0} : a[ai];
        st_counter bv = b_missing ? (st_counter){0, 0} : b[bi];

        if (!a_missing && !b_missing && av.id == bv.id) {
            if (av.value > bv.value) {
                if (result == VV_LESSER) return VV_CONCURRENT_LESSER;
                result = VV_GREATER;
            } else if (av.value < bv.value) {
                if (result == VV_GREATER) return VV_CONCURRENT_GREATER;
                result = VV_LESSER;
            }
        } else if ((!a_missing && av.id < bv.id) || b_missing) {
            if (av.value > 0) {
                if (result == VV_LESSER) return VV_CONCURRENT_LESSER;
                result = VV_GREATER;
            }
        } else if ((!b_missing && bv.id < av.id) || a_missing) {
            if (bv.value > 0) {
                if (result == VV_GREATER) return VV_CONCURRENT_GREATER;
                result = VV_LESSER;
            }
        }
        if (ai < na && (b_missing || av.id <= bv.id)) ai++;
        if (bi < nb && (a_missing || bv.id <= av.id)) bi++;
    }
    return result;
}

int vv_update(st_counter **v, int *n, uint64_t id, uint64_t now)
{
    int i;
    st_counter *nv;

    for (i = 0; i < *n; i++) {
        if ((*v)[i].id == id) {
            uint64_t next = (*v)[i].value + 1;
            (*v)[i].value = next > now ? next : now;
            return 0;
        }
        if ((*v)[i].id > id) break;
    }
    nv = realloc(*v, sizeof(*nv) * (size_t)(*n + 1));
    if (!nv) return -1;
    memmove(nv + i + 1, nv + i, sizeof(*nv) * (size_t)(*n - i));
    nv[i].id = id;
    nv[i].value = now > 1 ? now : 1;
    *v = nv;
    (*n)++;
    return 0;
}

int vv_copy(st_counter **a, int *na, const st_counter *b, int nb)
{
    st_counter *nv = NULL;
    if (nb > 0) {
        nv = malloc(sizeof(*nv) * (size_t)nb);
        if (!nv) return -1;
        memcpy(nv, b, sizeof(*nv) * (size_t)nb);
    }
    free(*a);
    *a = nv;
    *na = nb;
    return 0;
}

uint64_t vv_short_id(const uint8_t device_id[32])
{
    uint64_t v = 0;
    int i;
    for (i = 0; i < 8; i++) v = (v << 8) | device_id[i];
    return v;
}

void vv_short_id_str(uint64_t id, char out[8])
{
    static const char B32[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";
    uint8_t b[8];
    uint32_t acc = 0;
    int bits = 0, n = 0, i;

    for (i = 0; i < 8; i++) b[i] = (uint8_t)(id >> (56 - 8 * i));
    for (i = 0; i < 8 && n < 7; i++) {
        acc = (acc << 8) | b[i];
        bits += 8;
        while (bits >= 5 && n < 7) {
            out[n++] = B32[(acc >> (bits - 5)) & 31];
            bits -= 5;
        }
    }
    out[7] = 0;
}
