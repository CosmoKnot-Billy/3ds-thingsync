/* The few things the core needs from the operating system that plain C
 * and POSIX file calls don't cover. One implementation per platform:
 * platform/posix (Mac, used for testing) and later platform/3ds. */
#ifndef ST_PLATFORM_H
#define ST_PLATFORM_H

#include <stdint.h>

/* Fills out with real random bytes. 0 on success. wolfSSL seeds from this. */
int plat_rand_seed(unsigned char *out, unsigned int len);

/* Milliseconds from some fixed point; only differences are meaningful. */
uint64_t plat_time_ms(void);
uint64_t plat_time_us(void); /* for measuring where time goes */

/* Wall-clock seconds since 1970 (UTC). On the 3DS the clock is local
 * time with no time zone; plat_learn_clock() corrects for that. */
int64_t plat_unix_time(void);

/* Tells the platform the real UTC time (from Syncthing's Hello), so it can
 * work out the console's clock offset (rounded to 15 minutes). Affects
 * plat_unix_time() and the file times plat_stat() reports. No-op on the Mac. */
void plat_learn_clock(int64_t utc_now);
/* The offset in use, in seconds (local clock minus UTC). */
int64_t plat_clock_offset(void);

/* TCP connect with a timeout. Returns a socket, or -1 (reason logged). */
int plat_tcp_connect(const char *host, const char *port, int timeout_s);
/* Reads up to len bytes, waiting at most timeout_ms.
 * Returns bytes read, 0 if the other side closed, PLAT_TIMEOUT, or -1. */
#define PLAT_TIMEOUT (-2)
int plat_recv(int fd, void *buf, int len, int timeout_ms);
/* 1 if data is waiting to be read within timeout_ms, else 0. */
int plat_wait_readable(int fd, int timeout_ms);
/* Sends up to len bytes; returns bytes sent or -1. */
int plat_send(int fd, const void *buf, int len);
void plat_close_socket(int fd);

/* TCP server: a listening socket on port (all interfaces, or 127.0.0.1
 * only if loopback). Returns it, or -1. */
int plat_tcp_listen(int port, int loopback);
/* Takes one waiting connection if there is one (never blocks). Returns
 * a blocking socket, PLAT_TIMEOUT if nobody is waiting, or -1. */
int plat_tcp_accept(int lfd, char *from_ip, int ip_cap);
/* This device's address on the Wi-Fi as text ("" if unknown). */
void plat_local_ip(char *out, int cap);

/* UDP for local discovery: a socket bound to port (with address reuse). */
int plat_udp_open(int port);
/* Receives one datagram; from_ip gets the sender's IPv4 address as text.
 * Returns its length, PLAT_TIMEOUT, or -1. */
int plat_udp_recv(int fd, void *buf, int cap, int timeout_ms, char *from_ip, int ip_cap);
/* Broadcasts one datagram to 255.255.255.255:port. Returns 0 or -1. */
int plat_udp_broadcast(int fd, int port, const void *buf, int len);
/* A UDP socket on port that also gets multicast sent to group (mDNS). */
int plat_udp_mcast_open(int port, const char *group);
int plat_udp_send(int fd, const char *ip, int port, const void *buf, int len);

/* Makes written data durable (fsync where the platform has it). */
int plat_flush_file(void *stdio_file);

/* What is at a path, without following symlinks. */
enum { PLAT_NONE = 0, PLAT_FILE = 1, PLAT_DIR = 2, PLAT_OTHER = 3 };
typedef struct {
    int type;
    int64_t size;
    int64_t mtime_s;
    int32_t mtime_ns;
    uint32_t mode; /* permission bits, 0 if the platform has none */
} plat_stat_t;
/* Returns 0 and fills st, or -1 if nothing is there (st->type = PLAT_NONE). */
int plat_stat(const char *path, plat_stat_t *st);

/* Lists a folder with each entry's details (not "." or ".."), as cheaply
 * as the platform allows (on the 3DS, opening every file just to learn its
 * size made a scan take ~0.1 s per file). cb returning nonzero stops.
 * Returns 0, or -1 if the folder can't be read. */
typedef int (*plat_dir_cb)(const char *name, const plat_stat_t *st, void *ctx);
int plat_list_dir(const char *dir, plat_dir_cb cb, void *ctx);

/* Sets a file's modification time. Returns -1 if the platform can't. */
int plat_set_mtime(const char *path, int64_t sec, int32_t nsec);

#endif
