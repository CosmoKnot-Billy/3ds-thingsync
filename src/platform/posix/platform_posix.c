/* Platform layer for macOS (and other POSIX systems): the test harness. */
#include "../platform.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "../../core/st.h"

int plat_rand_seed(unsigned char *out, unsigned int len)
{
    while (len > 0) {
        unsigned int n = len > 256 ? 256 : len; /* getentropy's limit */
        if (getentropy(out, n) != 0) return -1;
        out += n;
        len -= n;
    }
    return 0;
}

uint64_t plat_time_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

uint64_t plat_time_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

int64_t plat_unix_time(void) { return (int64_t)time(NULL); }
void plat_learn_clock(int64_t utc_now) { (void)utc_now; } /* the Mac clock is UTC-aware */
int64_t plat_clock_offset(void) { return 0; }

int plat_tcp_connect(const char *host, const char *port, int timeout_s)
{
    struct addrinfo hints, *res, *ai;
    int fd = -1, err;

    memset(&hints, 0, sizeof(hints));
    hints.ai_socktype = SOCK_STREAM;
    if ((err = getaddrinfo(host, port, &hints, &res)) != 0) {
        st_log("Cannot find %s (%s)\n", host, gai_strerror(err));
        return -1;
    }
    for (ai = res; ai; ai = ai->ai_next) {
        struct pollfd p;
        int flags, soerr = 0;
        socklen_t sl = sizeof(soerr);

        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) continue;
        flags = fcntl(fd, F_GETFL, 0);
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) {
            fcntl(fd, F_SETFL, flags);
            break;
        }
        p.fd = fd;
        p.events = POLLOUT;
        if (errno == EINPROGRESS && poll(&p, 1, timeout_s * 1000) == 1 &&
            getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &sl) == 0 && soerr == 0) {
            fcntl(fd, F_SETFL, flags);
            break;
        }
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) {
        st_log("Cannot connect to %s:%s (is Syncthing running?)\n", host, port);
        return -1;
    }
#ifdef SO_NOSIGPIPE
    {
        /* A write after the peer hung up must return an error, not kill us. */
        int one = 1;
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
    }
#endif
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
    p.fd = fd;
    p.events = POLLIN;
    n = poll(&p, 1, timeout_ms);
    if (n == 0) return PLAT_TIMEOUT;
    if (n < 0) return errno == EINTR ? PLAT_TIMEOUT : -1;
    n = (int)recv(fd, buf, (size_t)len, 0);
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) return PLAT_TIMEOUT;
    return n;
}

int plat_send(int fd, const void *buf, int len)
{
    int n = (int)send(fd, buf, (size_t)len, 0);
    if (n < 0 && errno == EINTR) return 0;
    return n;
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
#ifdef SO_NOSIGPIPE
    {
        int one = 1;
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
    }
#endif
    return fd;
}

void plat_local_ip(char *out, int cap)
{
    /* The address the system would use to reach the outside: a UDP
     * "connect" sends nothing but picks the interface. */
    struct sockaddr_in a;
    socklen_t al = sizeof(a);
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    out[0] = 0;
    if (fd < 0) return;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(9);
    a.sin_addr.s_addr = htonl(0xC0A80001); /* 192.168.0.1 */
    if (connect(fd, (struct sockaddr *)&a, sizeof(a)) == 0 &&
        getsockname(fd, (struct sockaddr *)&a, &al) == 0)
        snprintf(out, (size_t)cap, "%s", inet_ntoa(a.sin_addr));
    close(fd);
}

int plat_udp_open(int port)
{
    struct sockaddr_in a;
    int fd = socket(AF_INET, SOCK_DGRAM, 0), one = 1;
    if (fd < 0) return -1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#ifdef SO_REUSEPORT
    setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one));
#endif
    setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (port == 0) return fd; /* just for sending: no bind (the 3DS refuses port 0) */
    if (bind(fd, (struct sockaddr *)&a, sizeof(a)) != 0) {
        st_log("Cannot listen for local discovery on port %d (%s)\n", port, strerror(errno));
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
    n = (int)recvfrom(fd, buf, (size_t)cap, 0, (struct sockaddr *)&a, &al);
    if (n >= 0) inet_ntop(AF_INET, &a.sin_addr, from_ip, (socklen_t)ip_cap);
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

int plat_flush_file(void *stdio_file)
{
    FILE *fp = stdio_file;
    if (fflush(fp) != 0) return -1;
    return fsync(fileno(fp));
}

int plat_set_mtime(const char *path, int64_t sec, int32_t nsec)
{
    struct timeval tv[2];
    tv[0].tv_sec = tv[1].tv_sec = (time_t)sec;
    tv[0].tv_usec = tv[1].tv_usec = nsec / 1000;
    return utimes(path, tv);
}

int plat_list_dir(const char *dir, plat_dir_cb cb, void *ctx)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    if (!d) return -1;
    while ((e = readdir(d)) != NULL) {
        char path[1200];
        plat_stat_t st;
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        if (plat_stat(path, &st) < 0) continue;
        if (cb(e->d_name, &st, ctx)) break;
    }
    closedir(d);
    return 0;
}

int plat_stat(const char *path, plat_stat_t *out)
{
    struct stat st;
    memset(out, 0, sizeof(*out));
    if (lstat(path, &st) != 0) return -1;
    out->type = S_ISREG(st.st_mode) ? PLAT_FILE : S_ISDIR(st.st_mode) ? PLAT_DIR : PLAT_OTHER;
    out->size = (int64_t)st.st_size;
#ifdef __APPLE__
    out->mtime_s = (int64_t)st.st_mtimespec.tv_sec;
    out->mtime_ns = (int32_t)st.st_mtimespec.tv_nsec;
#else
    out->mtime_s = (int64_t)st.st_mtim.tv_sec;
    out->mtime_ns = (int32_t)st.st_mtim.tv_nsec;
#endif
    out->mode = (uint32_t)(st.st_mode & 0777);
    return 0;
}
