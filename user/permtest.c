/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * permtest: ring-3 check of multi-user permissions (M5 slice 5.4).
 *
 *   - root credentials (uid/gid 0); a child can setuid(1000) and then
 *     cannot regain uid 0
 *   - default modes: /etc/motd 0644, /bin/sh 0755, /bin/su setuid 04755
 *   - chmod/chown update the mode and owner reported by stat
 *   - uid 1000 owner: can read its own 0644 file and chmod it, but cannot
 *     write root-owned files, chown, unlink or mkdir in a root-owned dir
 *   - executing /bin/su (setuid root) from uid 1000 elevates to uid 0
 *
 * No libc: linked with user/user.ld and embedded as /bin/permtest.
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

static long write_str(const char *s)
{
    long n = 0;

    while (s[n])
        n++;
    return syscall3(QK_SYS_write, 1, (long)s, n);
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
    write_str("permtest: ");
    write_str(ok ? "PASS " : "FAIL ");
    write_str(name);
    write_str("\n");
    if (ok)
        passed++;
    else
        failed++;
}

static long open_rw(const char *path, long flags)
{
    return syscall4(QK_SYS_openat, -100, (long)path, flags, 0644);
}

static long stat_path(const char *path, struct qk_stat *st)
{
    return syscall2(QK_SYS_stat, (long)path, (long)st);
}

static long chmod_path(const char *path, long mode)
{
    return syscall2(QK_SYS_chmod, (long)path, mode);
}

static long chown_path(const char *path, long uid, long gid)
{
    return syscall3(QK_SYS_chown, (long)path, uid, gid);
}

static long fork_child(void)
{
    return syscall3(QK_SYS_fork, 0, 0, 0);
}

static void child_exit(int code)
{
    syscall1(QK_SYS_exit, code);
    for (;;)
        ;
}

static int wait_status_ok(long pid)
{
    long st = 0;
    long w = syscall4(QK_SYS_wait4, pid, (long)&st, 0, 0);

    return (w == pid && QK_WIFEXITED(st) && QK_WEXITSTATUS(st) == 0);
}

static int file_contains(const char *path, const char *needle)
{
    char buf[128];
    long fd = open_rw(path, QK_O_RDONLY);
    long n;
    int found = 0;

    if (fd < 0)
        return 0;
    n = syscall3(QK_SYS_read, fd, (long)buf, (long)(sizeof(buf) - 1));
    syscall1(QK_SYS_close, fd);
    if (n <= 0)
        return 0;
    buf[n] = '\0';
    for (long i = 0; i + 1 < n; i++) {
        long j = 0;

        while (needle[j] && buf[i + j] == needle[j])
            j++;
        if (!needle[j]) {
            found = 1;
            break;
        }
    }
    return found;
}

void run_permtest(void)
{
    long pid;

    /* 1. root credentials and the setuid restriction. */
    long ok_root = (syscall1(QK_SYS_getuid, 0) == 0 &&
                    syscall1(QK_SYS_getgid, 0) == 0);
    pid = fork_child();
    if (pid == 0) {
        long ok = (syscall1(QK_SYS_setgid, 1000) == 0 &&
                   syscall1(QK_SYS_setuid, 1000) == 0 &&
                   syscall1(QK_SYS_getuid, 0) == 1000 &&
                   syscall1(QK_SYS_getgid, 0) == 1000 &&
                   syscall1(QK_SYS_setuid, 0) < 0);
        child_exit(ok ? 0 : 1);
    }
    check(ok_root && wait_status_ok(pid),
          "root starts as uid 0 and uid 1000 cannot regain root");

    /* 2. default modes and the setuid bit. */
    struct qk_stat motd, sh, su, cat;
    long ok_mode = (stat_path("/etc/motd", &motd) == 0 &&
                    (motd.st_mode & 07777) == 0644 &&
                    (motd.st_mode & 0170000) == QK_S_IFREG &&
                    motd.st_uid == 0 && motd.st_gid == 0 &&
                    stat_path("/bin/sh", &sh) == 0 &&
                    (sh.st_mode & 07777) == 0755 &&
                    stat_path("/bin/cat", &cat) == 0 &&
                    (cat.st_mode & 07777) == 0755 &&
                    stat_path("/bin/su", &su) == 0 &&
                    (su.st_mode & 07777) == 04755 &&
                    su.st_uid == 0);
    check(ok_mode, "default modes 0644 files, 0755 bin and setuid /bin/su");

    /* 3. chmod and chown update stat. */
    long fd = open_rw("/perm.txt", QK_O_WRONLY | QK_O_CREAT | QK_O_TRUNC);
    long ok_attr = (fd >= 0);
    if (fd >= 0) {
        syscall3(QK_SYS_write, fd, (long)"perm\n", 5);
        syscall1(QK_SYS_close, fd);
        struct qk_stat st;
        ok_attr = ok_attr && chmod_path("/perm.txt", 0600) == 0 &&
                  stat_path("/perm.txt", &st) == 0 &&
                  (st.st_mode & 07777) == 0600 &&
                  chown_path("/perm.txt", 1000, 1000) == 0 &&
                  stat_path("/perm.txt", &st) == 0 &&
                  st.st_uid == 1000 && st.st_gid == 1000 &&
                  chmod_path("/perm.txt", 0644) == 0;
    }
    check(ok_attr, "chmod and chown update the stat mode and owner");

    /* 4. permission checks for an unprivileged owner. */
    pid = fork_child();
    if (pid == 0) {
        long ok = (syscall1(QK_SYS_setgid, 1000) == 0 &&
                   syscall1(QK_SYS_setuid, 1000) == 0);
        long rfd = open_rw("/perm.txt", QK_O_RDONLY);
        ok = ok && rfd >= 0;
        if (rfd >= 0)
            syscall1(QK_SYS_close, rfd);
        ok = ok && open_rw("/etc/motd", QK_O_WRONLY) < 0;
        ok = ok && open_rw("/bin/sh", QK_O_RDONLY) >= 0;
        ok = ok && open_rw("/bin/sh", QK_O_WRONLY) < 0;
        ok = ok && chmod_path("/perm.txt", 0600) == 0;
        ok = ok && chown_path("/perm.txt", 0, 0) < 0;
        ok = ok && syscall1(QK_SYS_unlink, (long)"/perm.txt") < 0;
        ok = ok && syscall1(QK_SYS_mkdir, (long)"/noperm") < 0;
        child_exit(ok ? 0 : 1);
    }
    check(wait_status_ok(pid),
          "uid 1000 can chmod its file but not write root files or unlink");

    /* 5. a setuid root binary elevates a uid 1000 child. */
    long sfd = open_rw("/suout", QK_O_WRONLY | QK_O_CREAT | QK_O_TRUNC);
    if (sfd >= 0) {
        syscall1(QK_SYS_close, sfd);
        chown_path("/suout", 1000, 1000);
    }
    pid = fork_child();
    if (pid == 0) {
        long ok = (syscall1(QK_SYS_setgid, 1000) == 0 &&
                   syscall1(QK_SYS_setuid, 1000) == 0);
        long ofd = open_rw("/suout", QK_O_WRONLY);
        if (!ok || ofd < 0)
            child_exit(2);
        syscall2(QK_SYS_dup2, ofd, 1);
        syscall1(QK_SYS_close, ofd);
        char *argv[3];
        argv[0] = "su";
        argv[1] = "--print-ids";
        argv[2] = 0;
        syscall3(QK_SYS_execve, (long)"/bin/su", (long)argv, 0);
        child_exit(3);
    }
    int elev = wait_status_ok(pid) && file_contains("/suout", "uid=0");
    syscall1(QK_SYS_unlink, (long)"/suout");
    syscall1(QK_SYS_unlink, (long)"/perm.txt");
    check(elev, "a setuid root /bin/su elevates a uid 1000 child");

    write_str("permtest: ");
    write_num(passed);
    write_str(" passed, ");
    write_num(failed);
    write_str(" failed\n");
    child_exit(failed ? 1 : 0);
}

__attribute__((naked)) void _start(void)
{
    __asm__ volatile("call run_permtest\n"
                     "ud2\n");
}
