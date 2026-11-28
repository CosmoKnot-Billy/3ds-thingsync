#include "rules.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"

#define MAX_CONVERT (32u << 20) /* states are ~400 KB; refuse anything silly */

int rules_glob(const char *pat, size_t patlen, const char *name)
{
    while (patlen > 0) {
        if (patlen >= 2 && pat[0] == '*' && pat[1] == '*') {
            /* '**' takes any run of characters, '/' included. */
            pat += 2;
            patlen -= 2;
            for (;;) {
                if (rules_glob(pat, patlen, name)) return 1;
                if (!*name) return 0;
                name++;
            }
        }
        if (*pat == '*') {
            /* '*' takes any run of characters except '/'. */
            pat++;
            patlen--;
            for (;;) {
                if (rules_glob(pat, patlen, name)) return 1;
                if (!*name || *name == '/') return 0;
                name++;
            }
        }
        if (!*name) return 0;
        if (*pat == '?') {
            if (*name == '/') return 0;
        } else if (tolower((unsigned char)*pat) != tolower((unsigned char)*name)) {
            return 0;
        }
        pat++;
        patlen--;
        name++;
    }
    return *name == 0;
}

/* macOS litters external drives with "._name" files (AppleDouble
 * metadata). They're never useful on other devices. */
static int apple_double(const char *name)
{
    const char *base = strrchr(name, '/');
    base = base ? base + 1 : name;
    return base[0] == '.' && base[1] == '_';
}

/* Splits off a save-state ending: ".state.auto" -> slot -1, ".state" -> 0,
 * ".stateN" -> N. Returns the length of the part before it, or -1. */
static int state_slot(const char *name, int *slot)
{
    const char *base = strrchr(name, '/'), *p;
    size_t n = strlen(name);
    base = base ? base + 1 : name;
    if (n > 11 && strcmp(name + n - 11, ".state.auto") == 0 && name + n - 11 > base) {
        *slot = -1;
        return (int)(n - 11);
    }
    p = strrchr(base, '.');
    if (!p || p == base || strncmp(p, ".state", 6) != 0) return -1;
    if (!p[6]) { *slot = 0; return (int)(p - name); }
    if (strlen(p + 6) > 3) return -1;
    {
        const char *d;
        for (d = p + 6; *d; d++)
            if (!isdigit((unsigned char)*d)) return -1;
    }
    *slot = atoi(p + 6);
    return (int)(p - name);
}

static void state_name(const char *name, int stem, int slot, char *out, size_t cap)
{
    if (slot < 0) snprintf(out, cap, "%.*s.state.auto", stem, name);
    else if (slot == 0) snprintf(out, cap, "%.*s.state", stem, name);
    else snprintf(out, cap, "%.*s.state%d", stem, name, slot);
}

int rules_is_state(const char *name)
{
    int slot;
    return state_slot(name, &slot) >= 0;
}

int rules_disk_path(const st_rules *r, const char *root, const char *name, char *out, size_t cap)
{
    int slot, stem;
    char disk[1100];
    if (r && r->ra_states && r->ra_auto_first && (stem = state_slot(name, &slot)) >= 0) {
        if (slot >= 9) return -1; /* no room for it on disk */
        /* auto -> disk slot 0; RetroArch slot k -> disk slot k+1 */
        state_name(name, stem, slot < 0 ? 0 : slot + 1, disk, sizeof(disk));
        snprintf(out, cap, "%s/%s", root, disk);
        return 0;
    }
    snprintf(out, cap, "%s/%s", root, name);
    return 0;
}

int rules_wire_name(const st_rules *r, const char *disk_name, char *out, size_t cap)
{
    int slot, stem;
    if (r && r->ra_states && r->ra_auto_first && (stem = state_slot(disk_name, &slot)) >= 0) {
        if (slot < 0 || slot > 9) return -1; /* not a slot the app makes */
        state_name(disk_name, stem, slot - 1, out, cap); /* disk 0 -> auto, k -> k-1 */
        return 0;
    }
    snprintf(out, cap, "%s", disk_name);
    return 0;
}

/* Does one .stignore pattern (already trimmed, without "!" or "(?i)")
 * match this path or a folder it sits in? A leading "/" ties it to the
 * top of the folder; otherwise it matches at any depth. */
static int ignore_one(const char *pat, size_t n, const char *name)
{
    const char *p = name;
    int anchored = n > 0 && pat[0] == '/';
    char part[1024];
    size_t len = strlen(name), i;
    if (anchored) { pat++; n--; }
    while (n > 0 && pat[n - 1] == '/') n--; /* "dir/" = "dir" */
    if (n == 0 || len >= sizeof(part)) return 0;
    /* Try the whole path and each folder above it ("a/b/c": a, a/b, a/b/c). */
    for (i = 0; i <= len; i++) {
        if (name[i] != '/' && name[i] != 0) continue;
        memcpy(part, name, i);
        part[i] = 0;
        if (anchored) {
            if (rules_glob(pat, n, part)) return 1;
        } else {
            /* any depth: match from the start or after any '/' */
            for (p = part;; p++) {
                if ((p == part || p[-1] == '/') && rules_glob(pat, n, p)) return 1;
                if (!*p) break;
            }
        }
    }
    return 0;
}

int rules_ignored(const char *patterns, const char *name)
{
    const char *p = patterns;
    if (!p) return 0;
    while (*p) {
        const char *end = strchr(p, '\n');
        size_t n = end ? (size_t)(end - p) : strlen(p);
        const char *q = p;
        int negate = 0;
        while (n > 0 && (*q == ' ' || *q == '\t')) { q++; n--; }
        while (n > 0 && (q[n - 1] == ' ' || q[n - 1] == '\t' || q[n - 1] == '\r')) n--;
        for (;;) { /* prefixes, in any order */
            if (n > 0 && *q == '!') { negate = !negate; q++; n--; }
            else if (n >= 4 && (strncmp(q, "(?i)", 4) == 0 || strncmp(q, "(?d)", 4) == 0)) { q += 4; n -= 4; }
            else break;
        }
        if (n > 0 && !(n >= 2 && q[0] == '/' && q[1] == '/') && *q != '#' &&
            ignore_one(q, n, name))
            return !negate; /* first matching line decides */
        if (!end) break;
        p = end + 1;
    }
    return 0;
}

int rules_included(const st_rules *r, const char *name, int is_dir)
{
    if (r && rules_ignored(r->ignore, name)) return 0;
    const char *p;
    int slot;
    if (!is_dir && r && r->ra_states && r->ra_auto_first && state_slot(name, &slot) >= 0 && slot >= 9)
        return 0; /* RetroArch slots 9+ have no slot on disk */
    if (!r || !r->include || !r->include[0]) return 1;
    if (!is_dir && apple_double(name)) return 0;
    if (is_dir) return strchr(r->include, '/') != NULL; /* only patterns with '/' reach inside */
    for (p = r->include; *p;) {
        const char *end = strchr(p, ';');
        size_t n = end ? (size_t)(end - p) : strlen(p);
        while (n > 0 && *p == ' ') { p++; n--; }
        while (n > 0 && p[n - 1] == ' ') n--;
        if (n > 0 && rules_glob(p, n, name)) return 1;
        if (!end) break;
        p = end + 1;
    }
    return 0;
}

int rules_converts(const st_rules *r, const char *name)
{
    const char *base = strrchr(name, '/'), *dot;
    if (!r || !r->ra_states) return 0;
    {
        int slot;
        if (r->ra_auto_first && state_slot(name, &slot) >= 0 && slot < 0) return 1;
    }
    base = base ? base + 1 : name;
    dot = strrchr(base, '.');
    if (!dot || dot == base) return 0;
    /* ".state" or ".state" + digits; not ".state.auto", not ".png". */
    if (strncmp(dot, ".state", 6) != 0) return 0;
    for (dot += 6; *dot; dot++)
        if (!isdigit((unsigned char)*dot)) return 0;
    return 1;
}

/* ---- RetroArch's state file ----
 * "RASTATE" + version byte 1, then blocks: 4-byte tag, 4-byte little-endian
 * length, data padded to 8 bytes. "MEM " holds the core's data, "END "
 * (length 0) ends it. Other blocks (achievements, replays) may exist. */
static const uint8_t RA_MAGIC[8] = {'R', 'A', 'S', 'T', 'A', 'T', 'E', 1};

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

int rastate_wrap(const uint8_t *data, size_t n, uint8_t **out, size_t *outn)
{
    size_t padded = (n + 7) & ~(size_t)7, total = 8 + 8 + padded + 8;
    uint8_t *b;
    if (n > 0xffffffffu || !(b = calloc(1, total))) return -1;
    memcpy(b, RA_MAGIC, 8);
    memcpy(b + 8, "MEM ", 4);
    put32(b + 12, (uint32_t)n);
    memcpy(b + 16, data, n);
    memcpy(b + 16 + padded, "END ", 4);
    put32(b + 20 + padded, 0);
    *out = b;
    *outn = total;
    return 0;
}

int rastate_unwrap(const uint8_t *buf, size_t n, const uint8_t **data, size_t *dn)
{
    size_t pos = 8;
    const uint8_t *mem = NULL;
    size_t memlen = 0;
    if (n < 8 || memcmp(buf, RA_MAGIC, 8) != 0) return 0;
    while (pos + 8 <= n) {
        uint32_t len = get32(buf + pos + 4);
        size_t padded = ((size_t)len + 7) & ~(size_t)7;
        if (memcmp(buf + pos, "END ", 4) == 0)
            /* Only plain states (just MEM + END) are converted, so that
             * wrapping again gives back exactly the same bytes. */
            break;
        if (pos + 8 + padded > n) return 0;
        if (memcmp(buf + pos, "MEM ", 4) != 0 || mem) return 0;
        mem = buf + pos + 8;
        memlen = len;
        pos += 8 + padded;
    }
    if (!mem || pos + 8 != n || memcmp(buf + pos, "END ", 4) != 0 || get32(buf + pos + 4) != 0)
        return 0;
    /* Padding must be zeros too, or re-wrapping would differ. */
    {
        size_t i, padded = (memlen + 7) & ~(size_t)7;
        for (i = memlen; i < padded; i++)
            if (mem[i] != 0) return 0;
    }
    *data = mem;
    *dn = memlen;
    return 1;
}

static int read_all(const char *path, uint8_t **buf, size_t *n)
{
    FILE *fp = fopen(path, "rb");
    long len;
    uint8_t *b;
    if (!fp) return -1;
    if (fseek(fp, 0, SEEK_END) != 0 || (len = ftell(fp)) < 0 || (unsigned long)len > MAX_CONVERT ||
        fseek(fp, 0, SEEK_SET) != 0 || !(b = malloc(len ? (size_t)len : 1))) {
        fclose(fp);
        return -1;
    }
    if (fread(b, 1, (size_t)len, fp) != (size_t)len) {
        free(b);
        fclose(fp);
        return -1;
    }
    fclose(fp);
    *buf = b;
    *n = (size_t)len;
    return 0;
}

int rules_read_wire(const st_rules *r, const char *path, const char *name,
                    uint8_t **buf, size_t *n)
{
    uint8_t *raw;
    size_t rn;
    const uint8_t *d;
    size_t dn;
    if (read_all(path, &raw, &rn) < 0) return -1;
    (void)d; (void)dn;
    if (!rules_converts(r, name) || (rn >= 8 && memcmp(raw, RA_MAGIC, 8) == 0)) {
        /* Not converted, or already in RetroArch's form: as it is. */
        *buf = raw;
        *n = rn;
        return 0;
    }
    if (rastate_wrap(raw, rn, buf, n) < 0) {
        free(raw);
        return -1;
    }
    free(raw);
    return 0;
}

int rules_to_disk(const st_rules *r, const char *path, const char *name)
{
    uint8_t *buf;
    size_t n, dn;
    const uint8_t *d;
    char tmp[1200];
    FILE *fp;
    int ok;
    if (!rules_converts(r, name)) return 0;
    if (read_all(path, &buf, &n) < 0) return -1;
    if (!rastate_unwrap(buf, n, &d, &dn)) { /* not a plain RetroArch state: keep */
        free(buf);
        return 0;
    }
    snprintf(tmp, sizeof(tmp), "%s.conv", path);
    /* Write from a 64-byte-aligned copy: the 3DS writes to the SD card
     * ~40x slower from unaligned memory (see download() in sync.c). */
    {
        uint8_t *raw = malloc(dn + 64), *al;
        if (!raw) { free(buf); return -1; }
        al = (uint8_t *)(((uintptr_t)raw + 63) & ~(uintptr_t)63);
        memcpy(al, d, dn);
        fp = fopen(tmp, "wb");
        ok = fp && fwrite(al, 1, dn, fp) == dn;
        free(raw);
    }
    if (fp && fclose(fp) != 0) ok = 0;
    free(buf);
    if (!ok || st_replace_file(tmp, path) < 0) {
        remove(tmp);
        return -1;
    }
    return 0;
}
