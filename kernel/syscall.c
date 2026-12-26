/* SPDX-License-Identifier: GPL-2.0-only */
#include "syscall.h"
#include "cpu.h"
#include "io.h"
#include "proc.h"
#include "console.h"
#include "input.h"
#include "sched.h"
#include "vfs.h"
#include "pipe.h"
#include "sock.h"
#include "net.h"
#include "pit.h"
#include "string.h"
#include "types.h"
#include <qiming/syscall.h>

#define MSR_EFER   0xC0000080U
#define MSR_STAR   0xC0000081U
#define MSR_LSTAR  0xC0000082U
#define MSR_SFMASK 0xC0000084U
#define EFER_SCE   (1ULL << 0)

/* Match SFMASK: IF | DF | TF are cleared on SYSCALL entry. */
#define SYSCALL_SFMASK 0x700ULL

extern void syscall_entry(void);

void syscall_init(void)
{
    u64 efer = rdmsr(MSR_EFER);
    wrmsr(MSR_EFER, efer | EFER_SCE);

    /* SYSCALL: CS = STAR[47:32] (0x08), SS = STAR[47:32] + 8 (0x10)
     * SYSRET:  CS = STAR[63:48] + 16 + 3 (0x23), SS = STAR[63:48] + 8 + 3 (0x1B) */
    u64 star = ((u64)GDT_KERNEL_DATA << 48) | ((u64)GDT_KERNEL_CODE << 32);
    wrmsr(MSR_STAR, star);
    wrmsr(MSR_LSTAR, (u64)(uintptr_t)syscall_entry);
    wrmsr(MSR_SFMASK, SYSCALL_SFMASK);
}

/* ---- console and file I/O ---------------------------------------------- */

static i64 console_write_user(u64 ubuf, u64 len)
{
    char kbuf[256];
    u64 done = 0;
    while (done < len) {
        size_t chunk = (size_t)MIN((u64)sizeof(kbuf), len - done);
        if (copy_from_user(kbuf, ubuf + done, chunk) != 0)
            return done ? (i64)done : -QK_EFAULT;
        console_write_n(kbuf, chunk);
        done += chunk;
    }
    return (i64)done;
}

/* Write to the console (fds 0..2 by default), a pipe, or an open file. */
static i64 sys_write(u64 fd, u64 ubuf, u64 len)
{
    struct qk_file *f = proc_fd_get_any((int)fd);
    if (!f)
        return -QK_EBADF;
    if ((f->flags & QK_O_ACCMODE) == QK_O_RDONLY)
        return -QK_EBADF;
    if (len == 0)
        return 0;
    if (f->sock)
        return sock_write_user(f->sock, ubuf, len);
    if (f->console)
        return console_write_user(ubuf, len);

    if (f->node && f->node->type == VFS_TYPE_DEV) {
        switch (f->node->dev) {
        case VFS_DEV_NULL:
        case VFS_DEV_ZERO:
            return (i64)len;
        case VFS_DEV_CONSOLE:
            return console_write_user(ubuf, len);
        default:
            return -QK_EPERM;
        }
    }

    if (f->pipe) {
        char kbuf[256];
        u64 done = 0;
        while (done < len) {
            size_t chunk = (size_t)MIN((u64)sizeof(kbuf), len - done);
            if (copy_from_user(kbuf, ubuf + done, chunk) != 0)
                return done ? (i64)done : -QK_EFAULT;
            i64 w = pipe_write_buf(f->pipe, kbuf, chunk);
            if (w < 0)
                return done ? (i64)done : w;
            done += (u64)w;
        }
        return (i64)done;
    }

    if (!f->node || f->node->type != VFS_TYPE_FILE)
        return -QK_EBADF;
    if (f->flags & QK_O_APPEND)
        f->offset = f->node->size;

    char kbuf[256];
    u64 done = 0;
    while (done < len) {
        size_t chunk = (size_t)MIN((u64)sizeof(kbuf), len - done);
        if (copy_from_user(kbuf, ubuf + done, chunk) != 0)
            return done ? (i64)done : -QK_EFAULT;
        i64 w = vfs_write(f->node, f->offset, kbuf, chunk);
        if (w < 0)
            return done ? (i64)done : -QK_ENOSPC;
        f->offset += (u64)w;
        done += (u64)w;
        if ((u64)w < chunk)
            break;
    }
    return (i64)done;
}

/* Read one line from the console into user memory (shared by the console fds
 * 0/1/2 and the /dev/console family of device nodes). */
static i64 console_read_user(u64 ubuf, u64 len)
{
    char kbuf[256];
    size_t cap = (size_t)MIN((u64)sizeof(kbuf), len);
    size_t count = 0;
    for (;;) {
        char c;
        while (!input_try_getchar(&c))
            sched_yield();
        if (c == '\n') {
            if (count < cap)
                kbuf[count++] = '\n';
            console_write_n("\n", 1);
            break;
        }
        if (c == 0x03) {
            /* Ctrl-C: echo ^C and queue SIGINT on the reading process.  An
             * installed handler runs on the return to user mode; read()
             * reports -QK_EINTR afterwards. */
            console_write_n("^C\n", 3);
            int me = proc_current_pid();
            if (me > 0)
                proc_kill(me, QK_SIGINT);
            return -QK_EINTR;
        }
        if (c == 0x1a) {
            /* Ctrl-Z: echo ^Z and queue SIGTSTP on the reading process it
             * stops this process (unless it ignores SIGTSTP) on return to
             * user mode; read() reports -QK_EINTR. */
            console_write_n("^Z\n", 3);
            int me = proc_current_pid();
            if (me > 0)
                proc_kill(me, QK_SIGTSTP);
            return -QK_EINTR;
        }
        if (c == '\b' || c == 0x7f) {
            if (count > 0) {
                count--;
                console_write_n("\b \b", 3);
            }
            continue;
        }
        if (c >= 32 && c < 127 && count < cap) {
            kbuf[count++] = c;
            console_write_n(&c, 1);
        }
    }
    if (count == 0)
        return 0;
    if (copy_to_user(ubuf, kbuf, count) != 0)
        return -QK_EFAULT;
    return (i64)count;
}

/* Read a line from the console, or bytes from a device, pipe or open file. */
static i64 sys_read(u64 fd, u64 ubuf, u64 len)
{
    if (len == 0)
        return 0;
    struct qk_file *f = proc_fd_get_any((int)fd);
    if (!f)
        return -QK_EBADF;
    if ((f->flags & QK_O_ACCMODE) == QK_O_WRONLY)
        return -QK_EBADF;
    if (f->sock)
        return sock_read_user(f->sock, ubuf, len);

    if (f->console)
        return console_read_user(ubuf, len);

    if (f->node && f->node->type == VFS_TYPE_DEV) {
        switch (f->node->dev) {
        case VFS_DEV_NULL:
            return 0;
        case VFS_DEV_ZERO: {
            char zeros[256];
            memset(zeros, 0, sizeof(zeros));
            u64 done = 0;
            while (done < len) {
                size_t chunk = (size_t)MIN((u64)sizeof(zeros), len - done);
                if (copy_to_user(ubuf + done, zeros, chunk) != 0)
                    return done ? (i64)done : -QK_EFAULT;
                done += chunk;
            }
            return (i64)done;
        }
        case VFS_DEV_CONSOLE:
            return console_read_user(ubuf, len);
        default:
            return -QK_EPERM;
        }
    }

    if (f->pipe) {
        char kbuf[256];
        size_t chunk = (size_t)MIN((u64)sizeof(kbuf), len);
        i64 r = pipe_read_buf(f->pipe, kbuf, chunk);
        if (r < 0)
            return r;
        if (r == 0)
            return 0; /* EOF: all writers closed */
        if (copy_to_user(ubuf, kbuf, (size_t)r) != 0)
            return -QK_EFAULT;
        return r;
    }

    if (!f->node)
        return -QK_EBADF;
    if (f->node->type == VFS_TYPE_DIR)
        return -QK_EISDIR;

    char kbuf[256];
    u64 done = 0;
    while (done < len) {
        size_t chunk = (size_t)MIN((u64)sizeof(kbuf), len - done);
        i64 r = vfs_read(f->node, f->offset, kbuf, chunk);
        if (r < 0)
            return done ? (i64)done : -QK_EIO;
        if (r == 0)
            break;
        if (copy_to_user(ubuf + done, kbuf, (size_t)r) != 0)
            return done ? (i64)done : -QK_EFAULT;
        f->offset += (u64)r;
        done += (u64)r;
        if ((u64)r < chunk)
            break;
    }
    return (i64)done;
}

static i64 sys_pipe(u64 ufds)
{
    struct qk_pipe *p = pipe_create();
    if (!p)
        return -QK_ENFILE;
    p->readers = 1;
    p->writers = 1;
    int rfd = proc_fd_alloc_pipe(p, QK_O_RDONLY);
    if (rfd < 0) {
        pipe_release_read(p);
        pipe_release_write(p);
        return rfd;
    }
    int wfd = proc_fd_alloc_pipe(p, QK_O_WRONLY);
    if (wfd < 0) {
        proc_fd_close(rfd);
        pipe_release_write(p);
        return wfd;
    }
    int fds[2];
    fds[0] = rfd;
    fds[1] = wfd;
    if (copy_to_user(ufds, fds, sizeof(fds)) != 0) {
        proc_fd_close(rfd);
        proc_fd_close(wfd);
        return -QK_EFAULT;
    }
    return 0;
}

static i64 sys_dup2(u64 uold, u64 unew)
{
    if ((i64)uold < 0 || (i64)uold >= PROC_MAX_FDS ||
        (i64)unew < 0 || (i64)unew >= PROC_MAX_FDS)
        return -QK_EBADF;
    return proc_dup2((int)uold, (int)unew);
}

static i64 sys_openat(u64 dirfd, u64 upath, u64 flags, u64 mode)
{
    (void)mode;
    char path[VFS_PATH_MAX];
    int r = copy_string_from_user(path, upath, sizeof(path));
    if (r != 0)
        return r;
    u32 fl = (u32)flags;
    u32 acc = fl & QK_O_ACCMODE;
    if (acc > QK_O_RDWR)
        return -QK_EINVAL;

    struct vfs_node *base = NULL; /* NULL means the root (absolute path) */
    if (path[0] != '/') {
        i64 dfd = (i64)dirfd;
        if (dfd == QK_AT_FDCWD) {
            base = proc_cwd();
            if (!base)
                base = vfs_root();
        } else if (dfd >= 3) {
            struct qk_file *df = proc_fd_get((int)dfd);
            if (!df)
                return -QK_EBADF;
            if (!df->node || df->node->type != VFS_TYPE_DIR)
                return -QK_ENOTDIR;
            base = df->node;
        } else {
            return -QK_EBADF;
        }
    }

    u32 uid = proc_current_uid();
    u32 gid = proc_current_gid();
    int need = 0;
    if (acc == QK_O_RDONLY || acc == QK_O_RDWR)
        need |= VFS_ACCESS_R;
    if (acc == QK_O_WRONLY || acc == QK_O_RDWR)
        need |= VFS_ACCESS_W;
    if (fl & QK_O_TRUNC)
        need |= VFS_ACCESS_W;

    struct vfs_node *node = vfs_lookup_from(base, path);
    if (!node) {
        if (!(fl & QK_O_CREAT))
            return -QK_ENOENT;
        int pr = vfs_parent_access_from(base, path, uid, gid,
                                        VFS_ACCESS_W | VFS_ACCESS_X);
        if (pr != 0)
            return pr;
        node = vfs_create_file_from(base, path, false);
        if (!node)
            return -QK_ENOSPC;
        vfs_set_attr(node, 0644, uid, gid);
    } else if (node->type == VFS_TYPE_DIR) {
        if (acc != QK_O_RDONLY || (fl & (QK_O_CREAT | QK_O_TRUNC | QK_O_APPEND)))
            return -QK_EISDIR;
        if (!vfs_access_node(node, uid, gid, VFS_ACCESS_R))
            return -QK_EACCES;
    } else {
        if (!vfs_access_node(node, uid, gid, need))
            return -QK_EACCES;
        if (node->type == VFS_TYPE_FILE && (fl & QK_O_TRUNC)) {
            node = vfs_create_file_from(base, path, true);
            if (!node)
                return -QK_EIO;
        }
    }

    return proc_fd_alloc(node, fl);
}

static i64 sys_close(u64 fd)
{
    if (fd >= PROC_MAX_FDS)
        return -QK_EBADF;
    return proc_fd_close((int)fd);
}

static i64 sys_lseek(u64 fd, u64 uoff, u64 whence)
{
    struct qk_file *f = proc_fd_get_any((int)fd);
    if (!f)
        return -QK_EBADF;
    if (f->console || f->pipe || f->sock)
        return -QK_ESPIPE;
    if (!f->node)
        return -QK_EBADF;
    if (f->node->type != VFS_TYPE_FILE)
        return -QK_ESPIPE;

    i64 off = (i64)uoff;
    i64 base;
    switch ((int)whence) {
    case QK_SEEK_SET:
        base = 0;
        break;
    case QK_SEEK_CUR:
        base = (i64)f->offset;
        break;
    case QK_SEEK_END:
        base = (i64)f->node->size;
        break;
    default:
        return -QK_EINVAL;
    }
    i64 n = base + off;
    if (n < 0)
        return -QK_EINVAL;
    f->offset = (u64)n;
    return n;
}

/* Terminal ioctls on the console fds and the console device nodes. */
static i64 sys_ioctl(u64 fd, u64 req, u64 arg)
{
    struct qk_file *f = proc_fd_get_any((int)fd);
    if (!f)
        return -QK_EBADF;
    bool tty = f->console ||
               (f->node && f->node->type == VFS_TYPE_DEV &&
                f->node->dev == VFS_DEV_CONSOLE);
    if (!tty)
        return -QK_ENOTTY;
    if (req == QK_TIOCGWINSZ) {
        struct qk_winsize ws;
        ws.ws_row = 25;
        ws.ws_col = 80;
        ws.ws_xpixel = 0;
        ws.ws_ypixel = 0;
        if (!arg || copy_to_user(arg, &ws, sizeof(ws)) != 0)
            return -QK_EFAULT;
        return 0;
    }
    return -QK_ENOTTY;
}

static i64 sys_getdents64(u64 fd, u64 ubuf, u64 count);

/* ---- metadata, directories and the current directory ------------------ */

static void fill_stat(struct vfs_node *node, struct qk_stat *st)
{
    memset(st, 0, sizeof(*st));
    st->st_uid = node->uid;
    st->st_gid = node->gid;
    if (node->type == VFS_TYPE_DIR) {
        st->st_mode = QK_S_IFDIR | (node->mode & 07777);
        st->st_size = 0;
    } else if (node->type == VFS_TYPE_DEV) {
        st->st_mode = QK_S_IFCHR | (node->mode & 07777);
        st->st_size = 0;
    } else {
        st->st_mode = QK_S_IFREG | (node->mode & 07777);
        st->st_size = node->size;
    }
}

static i64 sys_stat(u64 upath, u64 ustat)
{
    char path[VFS_PATH_MAX];
    int r = copy_string_from_user(path, upath, sizeof(path));
    if (r != 0)
        return r;
    struct vfs_node *base = proc_cwd();
    struct vfs_node *node = vfs_lookup_from(base, path);
    if (!node)
        return -QK_ENOENT;
    struct qk_stat st;
    fill_stat(node, &st);
    if (copy_to_user(ustat, &st, sizeof(st)) != 0)
        return -QK_EFAULT;
    return 0;
}

static i64 sys_fstat(u64 fd, u64 ustat)
{
    struct qk_stat st;
    memset(&st, 0, sizeof(st));
    struct qk_file *f = proc_fd_get_any((int)fd);
    if (!f)
        return -QK_EBADF;
    if (f->console) {
        st.st_mode = QK_S_IFCHR | 0666;
        st.st_size = 0;
    } else if (f->pipe) {
        st.st_mode = QK_S_IFIFO | 0600;
        st.st_size = 0;
    } else if (f->sock) {
        st.st_mode = QK_S_IFSOCK | 0600;
        st.st_size = (unsigned long long)sock_pending(f->sock);
    } else if (f->node) {
        fill_stat(f->node, &st);
    } else {
        return -QK_EBADF;
    }
    if (copy_to_user(ustat, &st, sizeof(st)) != 0)
        return -QK_EFAULT;
    return 0;
}

static i64 sys_getcwd(u64 ubuf, u64 usize)
{
    struct vfs_node *cur = proc_cwd();
    if (!cur)
        cur = vfs_root();

    const char *parts[32];
    int np = 0;
    while (cur && cur != vfs_root() && np < 32) {
        parts[np++] = cur->name;
        cur = cur->parent;
    }
    if (cur && cur != vfs_root())
        return -QK_ERANGE;

    char path[VFS_PATH_MAX];
    size_t len = 0;
    if (np == 0) {
        path[len++] = '/';
    } else {
        for (int i = np - 1; i >= 0; i--) {
            size_t l = strlen(parts[i]);
            if (len + l + 2 > sizeof(path))
                return -QK_ERANGE;
            path[len++] = '/';
            memcpy(path + len, parts[i], l);
            len += l;
        }
    }
    path[len] = '\0';
    if (usize < (u64)len + 1)
        return -QK_ERANGE;
    if (copy_to_user(ubuf, path, len + 1) != 0)
        return -QK_EFAULT;
    return (i64)len;
}

static i64 sys_chdir(u64 upath)
{
    char path[VFS_PATH_MAX];
    int r = copy_string_from_user(path, upath, sizeof(path));
    if (r != 0)
        return r;
    struct vfs_node *cur = proc_cwd();
    if (!cur)
        cur = vfs_root();
    struct vfs_node *node = vfs_lookup_from(cur, path);
    if (!node)
        return -QK_ENOENT;
    if (node->type != VFS_TYPE_DIR)
        return -QK_ENOTDIR;
    if (!vfs_access_node(node, proc_current_uid(), proc_current_gid(),
                         VFS_ACCESS_X))
        return -QK_EACCES;
    proc_set_cwd(node);
    return 0;
}

static i64 sys_fchdir(u64 fd)
{
    struct qk_file *f = proc_fd_get_any((int)fd);
    if (!f)
        return -QK_EBADF;
    if (f->console || f->pipe || !f->node || f->node->type != VFS_TYPE_DIR)
        return -QK_ENOTDIR;
    proc_set_cwd(f->node);
    return 0;
}

static i64 sys_mkdir(u64 upath)
{
    char path[VFS_PATH_MAX];
    int r = copy_string_from_user(path, upath, sizeof(path));
    if (r != 0)
        return r;
    struct vfs_node *cur = proc_cwd();
    if (!cur)
        cur = vfs_root();
    u32 uid = proc_current_uid();
    u32 gid = proc_current_gid();
    int pr = vfs_parent_access_from(cur, path, uid, gid,
                                    VFS_ACCESS_W | VFS_ACCESS_X);
    if (pr != 0)
        return pr;
    int r2 = vfs_mkdir_from(cur, path);
    if (r2 != 0)
        return r2;
    struct vfs_node *n = vfs_lookup_from(cur, path);
    if (n)
        vfs_set_attr(n, 0755, uid, gid);
    return 0;
}

static i64 sys_unlink(u64 upath)
{
    char path[VFS_PATH_MAX];
    int r = copy_string_from_user(path, upath, sizeof(path));
    if (r != 0)
        return r;
    struct vfs_node *cur = proc_cwd();
    if (!cur)
        cur = vfs_root();
    int pr = vfs_parent_access_from(cur, path, proc_current_uid(),
                                    proc_current_gid(),
                                    VFS_ACCESS_W | VFS_ACCESS_X);
    if (pr != 0)
        return pr;
    return vfs_unlink_from(cur, path);
}

static i64 sys_rename(u64 uoldpath, u64 unewpath)
{
    char oldpath[VFS_PATH_MAX];
    char newpath[VFS_PATH_MAX];
    int r = copy_string_from_user(oldpath, uoldpath, sizeof(oldpath));
    if (r != 0)
        return r;
    r = copy_string_from_user(newpath, unewpath, sizeof(newpath));
    if (r != 0)
        return r;
    struct vfs_node *cur = proc_cwd();
    if (!cur)
        cur = vfs_root();
    u32 uid = proc_current_uid();
    u32 gid = proc_current_gid();
    int pr = vfs_parent_access_from(cur, oldpath, uid, gid,
                                    VFS_ACCESS_W | VFS_ACCESS_X);
    if (pr != 0)
        return pr;
    pr = vfs_parent_access_from(cur, newpath, uid, gid,
                                VFS_ACCESS_W | VFS_ACCESS_X);
    if (pr != 0)
        return pr;
    return vfs_rename_from(cur, oldpath, newpath);
}

static i64 sys_getuid(void)
{
    return (i64)proc_current_uid();
}

static i64 sys_getgid(void)
{
    return (i64)proc_current_gid();
}

static i64 sys_setuid(u64 uid)
{
    return proc_set_uid((u32)uid);
}

static i64 sys_setgid(u64 gid)
{
    return proc_set_gid((u32)gid);
}

static i64 sys_chmod(u64 upath, u64 mode)
{
    char path[VFS_PATH_MAX];
    int r = copy_string_from_user(path, upath, sizeof(path));
    if (r != 0)
        return r;
    struct vfs_node *cur = proc_cwd();
    if (!cur)
        cur = vfs_root();
    return vfs_chmod_from(cur, path, (u32)mode, proc_current_uid());
}

static i64 sys_chown(u64 upath, u64 uid, u64 gid)
{
    char path[VFS_PATH_MAX];
    int r = copy_string_from_user(path, upath, sizeof(path));
    if (r != 0)
        return r;
    struct vfs_node *cur = proc_cwd();
    if (!cur)
        cur = vfs_root();
    return vfs_chown_from(cur, path, (u32)uid, (u32)gid, proc_current_uid());
}

static i64 sys_uname(u64 ubuf)
{
    struct qk_utsname u;
    memset(&u, 0, sizeof(u));
    strcpy(u.sysname, "QimingOS");
    strcpy(u.nodename, "qiming");
    strcpy(u.release, "0.1.0");
    strcpy(u.version, "M3 slice 2.3");
    strcpy(u.machine, "x86_64");
    if (!ubuf)
        return -QK_EFAULT;
    if (copy_to_user(ubuf, &u, sizeof(u)) != 0)
        return -QK_EFAULT;
    return 0;
}

#define DIRENT64_HDR 19 /* d_ino(8) + d_off(8) + d_reclen(2) + d_type(1) */

static i64 sys_getdents64(u64 fd, u64 ubuf, u64 count)
{
    struct qk_file *f = proc_fd_get((int)fd);
    if (!f)
        return -QK_EBADF;
    if (!f->node)
        return -QK_EBADF;
    if (f->node->type != VFS_TYPE_DIR)
        return -QK_ENOTDIR;
    if (count == 0)
        return -QK_EINVAL;

    u8 kbuf[512];
    u64 used = 0;
    u64 index = f->offset;
    for (;;) {
        const char *name;
        u8 type;
        if (index == 0) {
            name = ".";
            type = QK_DT_DIR;
        } else if (index == 1) {
            name = "..";
            type = QK_DT_DIR;
        } else {
            struct vfs_node *child = vfs_dir_entry(f->node, (u32)(index - 2));
            if (!child)
                break;
            name = child->name;
            type = child->type == VFS_TYPE_DIR ? QK_DT_DIR
                 : child->type == VFS_TYPE_DEV ? QK_DT_CHR : QK_DT_REG;
        }
        size_t nlen = strlen(name);
        u64 reclen = (DIRENT64_HDR + nlen + 1 + 7) & ~7ULL;
        if (reclen > sizeof(kbuf) || used + reclen > count) {
            if (used == 0)
                return -QK_EINVAL;
            break;
        }
        u8 *p = kbuf + used;
        memset(p, 0, (size_t)reclen);
        u64 ino = index + 1;
        i64 off = (i64)(index + 1);
        memcpy(p, &ino, 8);
        memcpy(p + 8, &off, 8);
        p[16] = (u8)(reclen & 0xff);
        p[17] = (u8)((reclen >> 8) & 0xff);
        p[18] = type;
        memcpy(p + DIRENT64_HDR, name, nlen + 1);
        used += reclen;
        index++;
    }
    if (used == 0)
        return 0;
    if (copy_to_user(ubuf, kbuf, (size_t)used) != 0)
        return -QK_EFAULT;
    f->offset = index;
    return (i64)used;
}

/* ---- process and timing syscalls --------------------------------------- */

static i64 sys_nanosleep(u64 ureq)
{
    struct qk_timespec ts;
    if (copy_from_user(&ts, ureq, sizeof(ts)) != 0)
        return -QK_EFAULT;
    if (ts.tv_sec < 0 || ts.tv_nsec < 0 || ts.tv_nsec >= 1000000000L)
        return -QK_EINVAL;

    u64 ms = (u64)ts.tv_sec * 1000ULL + ((u64)ts.tv_nsec + 999999ULL) / 1000000ULL;
    if (ms == 0)
        return 0;
    sched_sleep_ms(ms);
    return 0;
}

static i64 sys_getpid(void)
{
    int pid = proc_current_pid();
    return pid < 0 ? -QK_ESRCH : pid;
}

static i64 sys_sched_yield(void)
{
    sched_yield();
    return 0;
}

static i64 sys_fork(trap_frame_t *tf)
{
    return proc_fork(tf);
}

static i64 sys_execve(u64 upath, u64 uargv, u64 uenvp, trap_frame_t *tf)
{
    (void)uenvp; /* no environment yet: the new program starts with an empty envp */
    char path[VFS_PATH_MAX];
    int r = copy_string_from_user(path, upath, sizeof(path));
    if (r != 0)
        return r;
    return proc_execve(path, uargv, tf);
}

static i64 sys_wait4(u64 upid, u64 ustatus, u64 options, u64 urusage)
{
    (void)urusage; /* no rusage accounting yet */
    i64 pid = (i64)upid;
    if (pid != -1 && pid <= 0)
        return -QK_EINVAL;
    if (options & ~(u64)(QK_WNOHANG | QK_WUNTRACED | QK_WCONTINUED))
        return -QK_EINVAL;

    int raw = 0;
    int child = proc_wait4((int)pid, &raw, (int)options);
    if (child < 0)
        return child;
    if (child == 0)
        return 0; /* QK_WNOHANG: no child changed state */

    if (ustatus) {
        int ws;
        if (raw == -131071)
            ws = 0xffff; /* continued (QK_WCONTINUED) */
        else if (raw < 0)
            ws = -raw; /* stopped: (signal << 8) | 0x7f */
        else if (raw >= 256)
            ws = raw - 256; /* killed by signal (signal in low bits) */
        else
            ws = (raw & 0xff) << 8; /* normal exit status in bits 8..15 */
        if (copy_to_user(ustatus, &ws, sizeof(ws)) != 0)
            return -QK_EFAULT;
    }
    return child;
}

static i64 sys_kill(u64 upid, u64 usig)
{
    if (usig > 31)
        return -QK_EINVAL;
    i64 pid = (i64)upid;
    if (pid > 0x7fffffffLL || pid < -0x80000000LL)
        return -QK_EINVAL;
    return proc_kill((int)pid, (int)usig);
}

static i64 sys_waitpid(u64 upid, u64 ustatus, u64 options)
{
    return sys_wait4(upid, ustatus, options, 0);
}

static i64 sys_sigaction(u64 usig, u64 uact, u64 uold)
{
    struct qk_sigaction act;
    struct qk_sigaction old;
    if (usig < 1 || usig > 31 || usig == QK_SIGKILL)
        return -QK_EINVAL;
    if (uact && copy_from_user(&act, uact, sizeof(act)) != 0)
        return -QK_EFAULT;
    int r = proc_sigaction((int)usig, uact ? &act : NULL,
                           uold ? &old : NULL);
    if (r < 0)
        return r;
    if (uold && copy_to_user(uold, &old, sizeof(old)) != 0)
        return -QK_EFAULT;
    return 0;
}

static i64 sys_sigreturn(trap_frame_t *tf)
{
    return proc_sigreturn(tf);
}

static i64 sys_gettimeofday(u64 utv, u64 utz)
{
    (void)utz; /* no timezone information */
    if (!utv)
        return 0;
    u64 ticks = pit_ticks();
    struct qk_timeval tv;
    tv.tv_sec = (long)(ticks / HZ);
    tv.tv_usec = (long)((ticks % HZ) * (1000000 / HZ));
    if (copy_to_user(utv, &tv, sizeof(tv)) != 0)
        return -QK_EFAULT;
    return 0;
}

static i64 sys_brk(u64 addr)
{
    return proc_brk(addr);
}

static i64 sys_mmap(u64 addr, u64 len, u64 prot, u64 flags, u64 ufd, u64 uoffset)
{
    return proc_mmap(addr, len, prot, flags, (i64)ufd, uoffset);
}

static i64 sys_munmap(u64 addr, u64 len)
{
    return proc_munmap(addr, len);
}

/* gethostbyname(39): resolve HOSTNAME via /etc/hosts or DNS and store the
 * IPv4 address in network byte order (like sin_addr) at *uaddr. */
static i64 sys_gethostbyname(u64 uname, u64 uaddr)
{
    char name[256];
    int r = copy_string_from_user(name, uname, sizeof(name));
    if (r != 0)
        return r;
    u32 ip = 0;
    i64 rr = net_dns_resolve(name, &ip);
    if (rr < 0)
        return rr;
    if (uaddr) {
        u32 net_ip = __builtin_bswap32(ip);
        if (copy_to_user(uaddr, &net_ip, sizeof(net_ip)) != 0)
            return -QK_EFAULT;
    }
    return 0;
}

static void sys_exit(u64 code)
{
    proc_exit_current((int)code);
}

void syscall_dispatch(trap_frame_t *tf)
{
    /* Only ring 3 may issue system calls. */
    if ((tf->cs & 3) != 3) {
        tf->rax = (u64)-QK_EINVAL;
        return;
    }
    if (proc_current_pid() < 0) {
        tf->rax = (u64)-QK_ESRCH;
        return;
    }

    u64 nr = tf->rax;
    u64 a1 = tf->rdi, a2 = tf->rsi, a3 = tf->rdx, a4 = tf->r10;
    u64 a5 = tf->r8, a6 = tf->r9; /* fifth and sixth arguments (mmap) */
    i64 ret;

    switch (nr) {
    case QK_SYS_read:
        ret = sys_read(a1, a2, a3);
        break;
    case QK_SYS_write:
        ret = sys_write(a1, a2, a3);
        break;
    case QK_SYS_open:
        ret = sys_openat((u64)(i64)QK_AT_FDCWD, a1, a2, a3);
        break;
    case QK_SYS_close:
        ret = sys_close(a1);
        break;
    case QK_SYS_stat:
        ret = sys_stat(a1, a2);
        break;
    case QK_SYS_fstat:
        ret = sys_fstat(a1, a2);
        break;
    case QK_SYS_lseek:
        ret = sys_lseek(a1, a2, a3);
        break;
    case QK_SYS_ioctl:
        ret = sys_ioctl(a1, a2, a3);
        break;
    case QK_SYS_dup2:
        ret = sys_dup2(a1, a2);
        break;
    case QK_SYS_pipe:
        ret = sys_pipe(a1);
        break;
    case QK_SYS_getcwd:
        ret = sys_getcwd(a1, a2);
        break;
    case QK_SYS_chdir:
        ret = sys_chdir(a1);
        break;
    case QK_SYS_mkdir:
        ret = sys_mkdir(a1);
        break;
    case QK_SYS_unlink:
        ret = sys_unlink(a1);
        break;
    case QK_SYS_rename:
        ret = sys_rename(a1, a2);
        break;
    case QK_SYS_uname:
        ret = sys_uname(a1);
        break;
    case QK_SYS_socket:
        ret = sock_sys_socket(a1, a2, a3);
        break;
    case QK_SYS_bind:
        ret = sock_sys_bind(a1, a2, a3);
        break;
    case QK_SYS_connect:
        ret = sock_sys_connect(a1, a2, a3);
        break;
    case QK_SYS_sendto:
        ret = sock_sys_sendto(a1, a2, a3, a4, a5, a6);
        break;
    case QK_SYS_recvfrom:
        ret = sock_sys_recvfrom(a1, a2, a3, a4, a5, a6);
        break;
    case QK_SYS_gethostbyname:
        ret = sys_gethostbyname(a1, a2);
        break;
    case QK_SYS_listen:
        ret = sock_sys_listen(a1, a2);
        break;
    case QK_SYS_accept:
        ret = sock_sys_accept(a1, a2, a3);
        break;
    case QK_SYS_getuid:
        ret = sys_getuid();
        break;
    case QK_SYS_getgid:
        ret = sys_getgid();
        break;
    case QK_SYS_setuid:
        ret = sys_setuid(a1);
        break;
    case QK_SYS_setgid:
        ret = sys_setgid(a1);
        break;
    case QK_SYS_chmod:
        ret = sys_chmod(a1, a2);
        break;
    case QK_SYS_chown:
        ret = sys_chown(a1, a2, a3);
        break;
    case QK_SYS_fork:
        ret = sys_fork(tf);
        break;
    case QK_SYS_execve:
        ret = sys_execve(a1, a2, a3, tf);
        break;
    case QK_SYS_wait4:
        ret = sys_wait4(a1, a2, a3, a4);
        break;
    case QK_SYS_exit:
        sys_exit(a1);
        ret = 0; /* not reached */
        break;
    case QK_SYS_getpid:
        ret = sys_getpid();
        break;
    case QK_SYS_nanosleep:
        ret = sys_nanosleep(a1);
        break;
    case QK_SYS_sched_yield:
        ret = sys_sched_yield();
        break;
    case QK_SYS_openat:
        ret = sys_openat(a1, a2, a3, a4);
        break;
    case QK_SYS_getdents64:
        ret = sys_getdents64(a1, a2, a3);
        break;
    case QK_SYS_kill:
        ret = sys_kill(a1, a2);
        break;
    case QK_SYS_gettimeofday:
        ret = sys_gettimeofday(a1, a2);
        break;
    case QK_SYS_fchdir:
        ret = sys_fchdir(a1);
        break;
    case QK_SYS_waitpid:
        ret = sys_waitpid(a1, a2, a3);
        break;
    case QK_SYS_sigaction:
        ret = sys_sigaction(a1, a2, a3);
        break;
    case QK_SYS_sigreturn:
        ret = sys_sigreturn(tf);
        break;
    case QK_SYS_mmap:
        ret = sys_mmap(a1, a2, a3, a4, a5, a6);
        break;
    case QK_SYS_munmap:
        ret = sys_munmap(a1, a2);
        break;
    case QK_SYS_brk:
        ret = sys_brk(a1);
        break;
    default:
        ret = -QK_ENOSYS;
        break;
    }
    tf->rax = (u64)ret;
    /* A signal queued on this process takes effect on the way back to ring 3:
     * a handler replaces the trap frame's RIP/RSP, the default action is
     * termination, so this may not return. */
    proc_check_signals(tf);
}
