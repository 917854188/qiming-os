/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * socktest: ring-3 check of the socket layer (M5 slice 5.1).
 *
 *   - socket() creates UDP and TCP descriptors and rejects bad domains/types
 *   - bind() rejects a port already in use
 *   - UDP echo round trip to the host test server (argv[1], via 10.0.2.2)
 *   - TCP connect, HTTP request/response over write/read and EOF on close
 *   - TCP sendto()/recvfrom() with the peer address filled in
 *   - connecting to a closed TCP port (argv[3]) fails with ECONNREFUSED
 *   - fstat reports a socket, lseek returns ESPIPE, read before connect ENOTCONN
 *
 * Usage: socktest UDP_PORT HTTP_PORT CLOSED_PORT
 * No libc: linked with user/user.ld and embedded in the initrd as
 * /bin/socktest.
 */
#include <qiming/syscall.h>

static inline long syscall1(long nr, long a)
{
    long ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(nr), "D"(a) : "rcx", "r11", "memory");
    return ret;
}

static inline long syscall2(long nr, long a, long b)
{
    long ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(nr), "D"(a), "S"(b)
                     : "rcx", "r11", "memory");
    return ret;
}

static inline long syscall3(long nr, long a, long b, long c)
{
    long ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(nr), "D"(a), "S"(b), "d"(c)
                     : "rcx", "r11", "memory");
    return ret;
}

static inline long syscall4(long nr, long a, long b, long c, long d)
{
    long ret;
    register long r10 __asm__("r10") = d;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(nr), "D"(a), "S"(b), "d"(c), "r"(r10)
                     : "rcx", "r11", "memory");
    return ret;
}

static inline long syscall6(long nr, long a, long b, long c, long d, long e, long f)
{
    long ret;
    register long r10 __asm__("r10") = d;
    register long r8 __asm__("r8") = e;
    register long r9 __asm__("r9") = f;
    __asm__ volatile("syscall" : "=a"(ret)
                     : "a"(nr), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory");
    return ret;
}

static long slen(const char *s)
{
    long n = 0;
    while (s[n])
        n++;
    return n;
}

static long write_str(const char *s)
{
    return syscall3(QK_SYS_write, 1, (long)s, slen(s));
}

static void write_num(long v)
{
    char buf[24];
    int i = 0;
    unsigned long u;

    if (v < 0) {
        write_str("-");
        u = (unsigned long)(-(v + 1)) + 1;
    } else {
        u = (unsigned long)v;
    }
    if (u == 0) {
        buf[i++] = '0';
    } else {
        while (u > 0) {
            buf[i++] = (char)('0' + (u % 10));
            u /= 10;
        }
    }
    while (i > 0)
        syscall3(QK_SYS_write, 1, (long)&buf[--i], 1);
}

static long passed;
static long failed;

static void check(long ok, const char *name)
{
    write_str("socktest: ");
    write_str(ok ? "PASS " : "FAIL ");
    write_str(name);
    write_str("\n");
    if (ok)
        passed++;
    else
        failed++;
}

static long parse_port(const char *s)
{
    long v = 0;
    if (!s || !*s)
        return -1;
    while (*s) {
        if (*s < '0' || *s > '9')
            return -1;
        v = v * 10 + (*s - '0');
        s++;
    }
    if (v <= 0 || v > 65535)
        return -1;
    return v;
}

static unsigned short htons16(unsigned short v)
{
    return (unsigned short)((v >> 8) | (v << 8));
}

static unsigned int htonl32(unsigned int v)
{
    return __builtin_bswap32(v);
}

#define TEST_IP 0x0A000202u /* 10.0.2.2, the slirp host gateway */

static void set_addr(struct qk_sockaddr_in *a, unsigned int ip, unsigned short port)
{
    unsigned char *p = (unsigned char *)a;
    for (unsigned long i = 0; i < sizeof(*a); i++)
        p[i] = 0;
    a->sin_family = QK_AF_INET;
    a->sin_port = htons16(port);
    a->sin_addr = htonl32(ip);
}

static int mem_eq(const char *a, const char *b, long n)
{
    for (long i = 0; i < n; i++) {
        if (a[i] != b[i])
            return 0;
    }
    return 1;
}

static long str_find(const char *hay, long hlen, const char *needle)
{
    long nlen = slen(needle);
    for (long i = 0; i + nlen <= hlen; i++) {
        if (mem_eq(hay + i, needle, nlen))
            return i;
    }
    return -1;
}

static const char http_req[] =
    "GET /socktest HTTP/1.0\r\n"
    "Host: 10.0.2.2\r\n"
    "Connection: close\r\n"
    "\r\n";

static long tcp_exchange(long port, int use_sendto, int *saw_body, int *saw_eof,
                         unsigned long *from_port)
{
    struct qk_sockaddr_in addr;
    char buf[512];
    long fd, r, total = 0;
    int attempts;

    set_addr(&addr, TEST_IP, (unsigned short)port);
    fd = syscall3(QK_SYS_socket, QK_AF_INET, QK_SOCK_STREAM, 0);
    if (fd < 0)
        return fd;
    r = syscall3(QK_SYS_connect, fd, (long)&addr, sizeof(addr));
    if (r != 0) {
        syscall1(QK_SYS_close, fd);
        return r;
    }
    if (use_sendto) {
        r = syscall6(QK_SYS_sendto, fd, (long)http_req, (long)slen(http_req), 0,
                     (long)&addr, sizeof(addr));
    } else {
        r = syscall3(QK_SYS_write, fd, (long)http_req, slen(http_req));
    }
    if (r != slen(http_req)) {
        syscall1(QK_SYS_close, fd);
        return r < 0 ? r : -1;
    }
    *saw_body = 0;
    *saw_eof = 0;
    for (attempts = 0; attempts < 16; attempts++) {
        struct qk_sockaddr_in from;
        unsigned long flen = sizeof(from);
        for (unsigned long i = 0; i < sizeof(from); i++)
            ((unsigned char *)&from)[i] = 0;
        if (use_sendto) {
            r = syscall6(QK_SYS_recvfrom, fd, (long)buf, sizeof(buf), 0,
                         (long)&from, (long)flen);
        } else {
            r = syscall3(QK_SYS_read, fd, (long)buf, sizeof(buf));
        }
        if (r == 0) {
            *saw_eof = 1;
            break;
        }
        if (r < 0)
            break;
        if (use_sendto) {
            *from_port = ((unsigned long)from.sin_port >> 8) |
                         ((unsigned long)from.sin_port & 0xFF) << 8;
        }
        if (total + r <= (long)sizeof(buf)) {
            for (long i = 0; i < r; i++)
                buf[total + i] = buf[i];
            total += r;
        }
        if (str_find(buf, total, "socktest-ok") >= 0)
            *saw_body = 1;
        if (*saw_body && attempts > 2)
            break;
    }
    syscall1(QK_SYS_close, fd);
    return total;
}

void qk_socktest_start(long *sp)
{
    long argc = sp[0];
    char **argv = (char **)(sp + 1);
    long udp_port = -1, http_port = -1, closed_port = -1;
    struct qk_sockaddr_in addr, from;
    long fd, r;
    char buf[512];

    if (argc >= 4) {
        udp_port = parse_port(argv[1]);
        http_port = parse_port(argv[2]);
        closed_port = parse_port(argv[3]);
    }
    if (udp_port <= 0 || http_port <= 0 || closed_port <= 0) {
        write_str("socktest: usage: socktest UDP_PORT HTTP_PORT CLOSED_PORT\n");
        syscall1(QK_SYS_exit, 2);
    }

    /* 1-2: socket creation. */
    fd = syscall3(QK_SYS_socket, QK_AF_INET, QK_SOCK_DGRAM, 0);
    check(fd >= 3, "socket dgram returns a descriptor");
    syscall1(QK_SYS_close, fd);
    fd = syscall3(QK_SYS_socket, QK_AF_INET, QK_SOCK_STREAM, 0);
    check(fd >= 3, "socket stream returns a descriptor");
    syscall1(QK_SYS_close, fd);

    /* 3-4: invalid domain / type. */
    r = syscall3(QK_SYS_socket, 99, QK_SOCK_STREAM, 0);
    check(r == -QK_EAFNOSUPPORT, "unsupported domain is rejected");
    r = syscall3(QK_SYS_socket, QK_AF_INET, 99, 0);
    check(r == -QK_EINVAL, "unsupported type is rejected");

    /* 5: bind conflict. */
    long a = syscall3(QK_SYS_socket, QK_AF_INET, QK_SOCK_DGRAM, 0);
    long b = syscall3(QK_SYS_socket, QK_AF_INET, QK_SOCK_DGRAM, 0);
    set_addr(&addr, 0, 40123);
    r = syscall3(QK_SYS_bind, a, (long)&addr, sizeof(addr));
    long r2 = syscall3(QK_SYS_bind, b, (long)&addr, sizeof(addr));
    check(a >= 3 && b >= 3 && r == 0 && r2 == -QK_EADDRINUSE,
          "bind refuses an address in use");
    syscall1(QK_SYS_close, a);
    syscall1(QK_SYS_close, b);

    /* 6: UDP echo to the host server. */
    fd = syscall3(QK_SYS_socket, QK_AF_INET, QK_SOCK_DGRAM, 0);
    set_addr(&addr, 0, 40124);
    r = syscall3(QK_SYS_bind, fd, (long)&addr, sizeof(addr));
    int udp_ok = 0;
    if (fd >= 3 && r == 0) {
        set_addr(&addr, TEST_IP, (unsigned short)udp_port);
        const char msg[] = "ping-udp";
        r = syscall6(QK_SYS_sendto, fd, (long)msg, 8, 0, (long)&addr,
                     sizeof(addr));
        if (r == 8) {
            unsigned long flen = sizeof(from);
            for (unsigned long i = 0; i < sizeof(from); i++)
                ((unsigned char *)&from)[i] = 0;
            r = syscall6(QK_SYS_recvfrom, fd, (long)buf, sizeof(buf), 0,
                         (long)&from, (long)flen);
            unsigned long fport = ((unsigned long)from.sin_port >> 8) |
                                  ((unsigned long)from.sin_port & 0xFF) << 8;
            udp_ok = (r == 8 && mem_eq(buf, msg, 8) &&
                      fport == (unsigned long)udp_port);
        }
    }
    check(udp_ok, "UDP echo round trip");
    syscall1(QK_SYS_close, fd);

    /* 7-8: TCP HTTP over write/read with EOF. */
    {
        int saw_body = 0, saw_eof = 0;
        unsigned long fport = 0;
        long total = tcp_exchange(http_port, 0, &saw_body, &saw_eof, &fport);
        check(total > 0 && saw_body, "HTTP response over write/read");
        check(saw_eof, "the server's FIN is reported as EOF");
    }

    /* 9: TCP sendto/recvfrom pair. */
    {
        int saw_body = 0, saw_eof = 0;
        unsigned long fport = 0;
        long total = tcp_exchange(http_port, 1, &saw_body, &saw_eof, &fport);
        check(total > 0 && saw_body && fport == (unsigned long)http_port,
              "sendto/recvfrom work on a TCP socket");
    }

    /* 10: a closed port is refused. */
    {
        set_addr(&addr, TEST_IP, (unsigned short)closed_port);
        fd = syscall3(QK_SYS_socket, QK_AF_INET, QK_SOCK_STREAM, 0);
        r = syscall3(QK_SYS_connect, fd, (long)&addr, sizeof(addr));
        check(r == -QK_ECONNREFUSED, "a closed port is reported as ECONNREFUSED");
        syscall1(QK_SYS_close, fd);
    }

    /* 11: fstat mode, lseek error. */
    {
        struct qk_stat st;
        fd = syscall3(QK_SYS_socket, QK_AF_INET, QK_SOCK_STREAM, 0);
        for (unsigned long i = 0; i < sizeof(st); i++)
            ((unsigned char *)&st)[i] = 0;
        r = syscall2(QK_SYS_fstat, fd, (long)&st);
        long rl = syscall3(QK_SYS_lseek, fd, 0, QK_SEEK_SET);
        check(r == 0 && (st.st_mode & 0170000) == QK_S_IFSOCK &&
              rl == -QK_ESPIPE,
              "fstat reports a socket and lseek returns ESPIPE");
        syscall1(QK_SYS_close, fd);
    }

    /* 12: read before connect. */
    fd = syscall3(QK_SYS_socket, QK_AF_INET, QK_SOCK_STREAM, 0);
    r = syscall3(QK_SYS_read, fd, (long)buf, 8);
    check(r == -QK_ENOTCONN, "read before connect fails with ENOTCONN");
    syscall1(QK_SYS_close, fd);

    write_str("socktest: ");
    write_num(passed);
    write_str(" passed, ");
    write_num(failed);
    write_str(" failed\n");
    syscall1(QK_SYS_exit, failed ? 1 : 0);
}

__attribute__((naked, noreturn)) void _start(void)
{
    __asm__ volatile("mov %rsp, %rdi\n\tcall qk_socktest_start\n\tud2");
}
