/* Platform layer for the Nintendo 3DS (libctru). The app must call
 * psInit() and socInit() before using it. */
#include "../platform.h"

#include <3ds.h>
#include <arpa/inet.h>
#include <errno.h>
#include <limits.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "../../core/st.h"

/* The console's clock is local time with no time zone. Once Syncthing
 * tells us the real time we know how far off it is. */
static int64_t g_offset;

int plat_rand_seed(unsigned char *out, unsigned int len)
{
    return R_SUCCEEDED(PS_GenerateRandomBytes(out, len)) ? 0 : -1;
}

uint64_t plat_time_ms(void) { return osGetTime(); }

uint64_t plat_time_us(void)
{
    return svcGetSystemTick() / (SYSCLOCK_ARM11 / 1000000ULL);
}

int64_t plat_unix_time(void) { return (int64_t)time(NULL) - g_offset; }

void plat_learn_clock(int64_t utc_now)
{
    int64_t diff = (int64_t)time(NULL) - utc_now;
    /* Time zones are whole quarter hours; anything left over is clock drift,
     * which we don't try to fix (it doesn't matter for syncing). */
    g_offset = ((diff + (diff >= 0 ? 450 : -450)) / 900) * 900;
}

int64_t plat_clock_offset(void) { return g_offset; }

int plat_tcp_connect(const char *host, const char *port, int timeout_s)
{
    struct addrinfo hints, *res, *ai;
    int fd = -1, err;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if ((err = getaddrinfo(host, port, &hints, &res)) != 0) {
        st_log("Cannot find %s (error %d)\n", host, err);
        return -1;
    }
    /* A plain blocking connect. (Tried first: non-blocking connect + poll +
     * SO_ERROR, as on the Mac. On real hardware the connection was actually
     * made but the check reported failure, so we hung up mid-handshake.
     * The system's own connect timeout applies instead of timeout_s.) */
    (void)timeout_s;
    for (ai = res; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) continue;
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) break;
        st_log("  connect failed (errno %d)\n", errno);
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) {
        st_log("Cannot connect to %s:%s\n", host, port);
        return -1;
    }
    {
        int size = 48 * 1024; /* bigger buffers: much faster on the 3DS */
        setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &size, sizeof(size));
        setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &size, sizeof(size));
    }
    return fd;
}

int plat_wait_readable(int fd, int timeout_ms)
{
    struct pollfd p;
    p.fd = fd;
    p.events = POLLIN;
    return poll(&p, 1, timeout_ms) > 0;
}

int plat_recv(int fd, void *buf, int len, int timeout_ms)
{
    struct pollfd p;
    int n;
    /* Take whatever has already arrived without waiting; only poll when
     * there is nothing. (Polling before every read made the first hardware
     * test download at about 45 KB/s.) */
    n = recv(fd, buf, (size_t)len, MSG_DONTWAIT);
    if (n >= 0) return n;
    if (errno != EAGAIN && errno != EWOULDBLOCK) return -1;
    p.fd = fd;
    p.events = POLLIN;
    n = poll(&p, 1, timeout_ms);
    if (n == 0) return PLAT_TIMEOUT;
    if (n < 0) return -1;
    n = recv(fd, buf, (size_t)len, MSG_DONTWAIT);
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return PLAT_TIMEOUT;
    return n;
}

int plat_send(int fd, const void *buf, int len)
{
    return send(fd, buf, (size_t)len, 0);
}

void plat_close_socket(int fd) { close(fd); }

int plat_tcp_listen(int port, int loopback)
{
    struct sockaddr_in a;
    int fd = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    if (fd < 0) return -1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(loopback ? INADDR_LOOPBACK : INADDR_ANY);
    if (bind(fd, (struct sockaddr *)&a, sizeof(a)) != 0 || listen(fd, 8) != 0) {
        st_log("Cannot listen on port %d (errno %d)\n", port, errno);
        close(fd);
        return -1;
    }
    return fd;
}

int plat_tcp_accept(int lfd, char *from_ip, int ip_cap)
{
    struct sockaddr_in a;
    socklen_t al = sizeof(a);
    int fd, flags;
    if (!plat_wait_readable(lfd, 0)) return PLAT_TIMEOUT;
    fd = accept(lfd, (struct sockaddr *)&a, &al);
    if (fd < 0) return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR ? PLAT_TIMEOUT : -1;
    /* Some systems hand out sockets that inherit the listener's flags. */
    flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0 && (flags & O_NONBLOCK)) fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);
    if (from_ip) snprintf(from_ip, (size_t)ip_cap, "%s", inet_ntoa(a.sin_addr));
    return fd;
}

void plat_local_ip(char *out, int cap)
{
    struct in_addr a;
    a.s_addr = (in_addr_t)gethostid();
    snprintf(out, (size_t)cap, "%s", a.s_addr ? inet_ntoa(a) : "");
}

int plat_udp_open(int port)
{
    struct sockaddr_in a;
    int fd = socket(AF_INET, SOCK_DGRAM, 0), one = 1;
    if (fd < 0) return -1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (port == 0) return fd; /* just for sending: no bind (the 3DS refuses port 0) */
    if (bind(fd, (struct sockaddr *)&a, sizeof(a)) != 0) {
        st_log("Cannot listen for local discovery on port %d (errno %d)\n", port, errno);
        close(fd);
        return -1;
    }
    return fd;
}

int plat_udp_recv(int fd, void *buf, int cap, int timeout_ms, char *from_ip, int ip_cap)
{
    struct pollfd p;
    struct sockaddr_in a;
    socklen_t al = sizeof(a);
    int n;
    p.fd = fd;
    p.events = POLLIN;
    n = poll(&p, 1, timeout_ms);
    if (n == 0) return PLAT_TIMEOUT;
    if (n < 0) return -1;
    n = recvfrom(fd, buf, (size_t)cap, 0, (struct sockaddr *)&a, &al);
    if (n >= 0) snprintf(from_ip, (size_t)ip_cap, "%s", inet_ntoa(a.sin_addr));
    return n;
}

int plat_udp_broadcast(int fd, int port, const void *buf, int len)
{
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    return sendto(fd, buf, (size_t)len, 0, (struct sockaddr *)&a, sizeof(a)) == len ? 0 : -1;
}

/* mDNS: a UDP socket on `port` that also receives multicast to `group`. */
int plat_udp_mcast_open(int port, const char *group)
{
    struct ip_mreq m;
    int fd = plat_udp_open(port);
    if (fd < 0) return -1;
    memset(&m, 0, sizeof(m));
    m.imr_multiaddr.s_addr = inet_addr(group);
    m.imr_interface.s_addr = htonl(INADDR_ANY);
    if (setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &m, sizeof(m)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

int plat_udp_send(int fd, const char *ip, int port, const void *buf, int len)
{
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = inet_addr(ip);
    return sendto(fd, buf, (size_t)len, 0, (struct sockaddr *)&a, sizeof(a)) == len ? 0 : -1;
}

/* libctru writes go straight to the SD card's filesystem service; there is
 * no separate fsync. */
int plat_flush_file(void *stdio_file) { return fflush((FILE *)stdio_file); }

/* The 3DS filesystem service can't set modified times. */
int plat_set_mtime(const char *path, int64_t sec, int32_t nsec)
{
    (void)path; (void)sec; (void)nsec;
    return -1;
}

/* The SD card, opened once for fast folder listings. */
static FS_Archive g_sd;
static int g_sd_open;

int plat_list_dir(const char *dir, plat_dir_cb cb, void *ctx)
{
    static FS_DirectoryEntry ents[32];
    static uint16_t wpath[1024];
    Handle h;
    const char *p = dir;
    ssize_t n;
    u32 got;
    int stop = 0;

    /* Only "sdmc:/..." paths take the fast way. */
    if (strncmp(p, "sdmc:", 5) != 0) return -1;
    p += 5;
    if (!g_sd_open) {
        if (R_FAILED(FSUSER_OpenArchive(&g_sd, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, "")))) return -1;
        g_sd_open = 1;
    }
    n = utf8_to_utf16(wpath, (const uint8_t *)(*p ? p : "/"), 1023);
    if (n < 0) return -1;
    wpath[n] = 0;
    if (R_FAILED(FSUSER_OpenDirectory(&h, g_sd, fsMakePath(PATH_UTF16, wpath)))) return -1;
    while (!stop && R_SUCCEEDED(FSDIR_Read(h, &got, 32, ents)) && got > 0) {
        u32 i;
        for (i = 0; i < got && !stop; i++) {
            char name[NAME_MAX * 3 + 1], path[1200];
            plat_stat_t st;
            u64 mt = 0;
            ssize_t len = utf16_to_utf8((uint8_t *)name, ents[i].name, sizeof(name) - 1);
            if (len <= 0) continue;
            name[len] = 0;
            memset(&st, 0, sizeof(st));
            if (ents[i].attributes & FS_ATTRIBUTE_DIRECTORY) {
                st.type = PLAT_DIR;
            } else {
                st.type = PLAT_FILE;
                st.size = (int64_t)ents[i].fileSize;
                snprintf(path, sizeof(path), "%s/%s", dir, name);
                /* One quick call for the time (no opening the file). */
                if (R_SUCCEEDED(archive_getmtime(path, &mt)) && mt > 0)
                    st.mtime_s = (int64_t)mt - g_offset;
            }
            stop = cb(name, &st, ctx);
        }
    }
    FSDIR_Close(h);
    return 0;
}

int plat_stat(const char *path, plat_stat_t *out)
{
    struct stat st;
    u64 mt = 0;
    memset(out, 0, sizeof(*out));
    if (stat(path, &st) != 0) return -1;
    out->type = S_ISREG(st.st_mode) ? PLAT_FILE : S_ISDIR(st.st_mode) ? PLAT_DIR : PLAT_OTHER;
    out->size = (int64_t)st.st_size;
    /* FAT times: local time, 2-second steps. archive_getmtime gives seconds
     * since 1970 of that local time; correct it to UTC. */
    if (out->type == PLAT_FILE && R_SUCCEEDED(archive_getmtime(path, &mt)) && mt > 0)
        out->mtime_s = (int64_t)mt - g_offset;
    else
        out->mtime_s = (int64_t)st.st_mtime - g_offset;
    out->mtime_ns = 0;
    out->mode = 0; /* FAT has no permissions */
    return 0;
}
