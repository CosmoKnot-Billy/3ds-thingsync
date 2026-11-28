#include "util.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "../platform/platform.h"

int st_make_dirs(const char *path, int whole)
{
    char tmp[1200];
    char *p, *start;
    size_t n = strlen(path);
    plat_stat_t st;

    if (n >= sizeof(tmp)) return -1;
    memcpy(tmp, path, n + 1);
    if (!whole) {
        p = strrchr(tmp, '/');
        if (!p) return 0;
        *p = 0;
    }
    /* Skip a device prefix ("sdmc:/") and a leading '/': never mkdir those. */
    start = strchr(tmp, ':');
    start = start ? start + 1 : tmp;
    while (*start == '/') start++;

    for (p = start; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        if (plat_stat(tmp, &st) != 0 && mkdir(tmp, 0777) < 0 && errno != EEXIST) return -1;
        *p = '/';
    }
    if (*start && plat_stat(tmp, &st) != 0 && mkdir(tmp, 0777) < 0 && errno != EEXIST) return -1;
    return 0;
}

int st_replace_file(const char *tmp, const char *path)
{
    char old[1300];
    plat_stat_t st;

    if (rename(tmp, path) == 0) return 0;
    if (plat_stat(path, &st) != 0) return -1; /* failed for another reason */
    snprintf(old, sizeof(old), "%s.old", path);
    remove(old);
    if (rename(path, old) != 0) return -1;
    if (rename(tmp, path) != 0) {
        rename(old, path); /* put the old one back */
        return -1;
    }
    remove(old);
    return 0;
}

void (*st_idle_hook)(void);

void st_idle(void)
{
    static uint64_t last;
    uint64_t now;
    if (!st_idle_hook) return;
    now = plat_time_ms();
    if (now - last < 100) return;
    last = now;
    st_idle_hook();
}
