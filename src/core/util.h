/* File helpers that behave the same on the Mac and the 3DS's FAT card. */
#ifndef ST_UTIL_H
#define ST_UTIL_H

/* mkdir -p for the folder part of path (or all of it if whole is set).
 * Understands device prefixes such as "sdmc:/". Returns 0 or -1. */
int st_make_dirs(const char *path, int whole);

/* Called now and then during long waits (network, hashing, discovery) so
 * the app can keep its web page answering. Must be quick; may be NULL. */
extern void (*st_idle_hook)(void);
void st_idle(void); /* calls the hook at most every 100 ms */

/* Puts tmp in place as path, replacing any existing file. FAT can't rename
 * over an existing file, so the old one is first moved to path.old and
 * removed only after the new one is in place. Returns 0 or -1. */
int st_replace_file(const char *tmp, const char *path);

#endif
