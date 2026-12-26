/* SPDX-License-Identifier: GPL-2.0-only */
#include "vfs.h"
#include "kheap.h"
#include "qfs.h"
#include "string.h"
#include <qiming/syscall.h>

/*
 * VFS front-end + ramfs backend.
 *
 * Initrd archive format (all integers little-endian), produced by
 * tools/mkinitrd.py:
 *
 *   header: "QIR1" (4 bytes), u32 version (= 1), u32 entry_count
 *   entry : u32 name_len, u32 data_len, name (no leading '/'), data
 *
 * The archive may also be wrapped in an LZ4 block to keep the kernel image
 * below the bootloader limit:
 *
 *   header: "QILZ" (4 bytes), u32 unpacked_len, u32 compressed_len
 *   body  : LZ4 block that expands to the QIR1 archive above
 *
 * Directories are implicit in the entry names (e.g. "sbin/init").
 */

#define INITRD_MAGIC 0x31524951u        /* "QIR1" in memory (little-endian) */
#define INITRD_PACKED_MAGIC 0x5A4C4951u /* "QILZ" in memory (little-endian) */
#define INITRD_UNPACKED_MAX (4u * 1024 * 1024)
#define VFS_MAX_FILES 64
#define VFS_FILE_MAX  (64 * 1024)

extern const u8 initrd_start[];
extern const u8 initrd_end[];

static struct vfs_node root;
static u32 file_count;
static u64 bytes_total;

static u32 rd32(const u8 *p)
{
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static struct vfs_node *node_alloc(const char *name, u8 type, struct vfs_node *parent)
{
    struct vfs_node *n = (struct vfs_node *)kzalloc(sizeof(*n));
    if (!n)
        return NULL;
    strncpy(n->name, name, VFS_NAME_MAX - 1);
    n->name[VFS_NAME_MAX - 1] = '\0';
    n->type = type;
    n->parent = parent;
    n->mode = (type == VFS_TYPE_DIR) ? 0755 :
              (type == VFS_TYPE_DEV ? 0666 : 0644);
    n->uid = 0;
    n->gid = 0;
    return n;
}

static void dir_add(struct vfs_node *dir, struct vfs_node *child)
{
    child->next = NULL;
    if (!dir->children) {
        dir->children = child;
        return;
    }
    struct vfs_node *c = dir->children;
    while (c->next)
        c = c->next;
    c->next = child;
}

static struct vfs_node *dir_find(struct vfs_node *dir, const char *name)
{
    for (struct vfs_node *c = dir->children; c; c = c->next) {
        if (strcmp(c->name, name) == 0)
            return c;
    }
    return NULL;
}

static struct vfs_node *dir_mkdir(struct vfs_node *dir, const char *name)
{
    struct vfs_node *n = dir_find(dir, name);
    if (n)
        return n->type == VFS_TYPE_DIR ? n : NULL;
    n = node_alloc(name, VFS_TYPE_DIR, dir);
    if (!n)
        return NULL;
    dir_add(dir, n);
    return n;
}

/*
 * Resolve all components of `path` except the last one and return the parent
 * directory; the last component is copied to `last`. `base` is the directory
 * relative paths start from (NULL, or an absolute path, means the root). When
 * `create` is true, missing intermediate directories are created (used while
 * unpacking the initrd). Returns NULL if the path is invalid or a component is
 * not a dir.
 */
static struct vfs_node *resolve_parent_from(struct vfs_node *base, const char *path,
                                            char *last, bool create)
{
    struct vfs_node *cur = &root;
    if (base && path[0] != '/')
        cur = base;
    const char *p = path;

    last[0] = '\0';
    while (*p == '/')
        p++;
    if (!*p) {
        strcpy(last, ".");
        return &root;
    }

    for (;;) {
        char comp[VFS_NAME_MAX];
        size_t len = 0;
        while (*p && *p != '/') {
            if (len + 1 >= sizeof(comp))
                return NULL;
            comp[len++] = *p++;
        }
        comp[len] = '\0';
        while (*p == '/')
            p++;
        if (!*p) {
            strcpy(last, comp);
            return cur;
        }
        if (strcmp(comp, ".") == 0)
            continue;
        if (strcmp(comp, "..") == 0) {
            if (cur->parent)
                cur = cur->parent;
            continue;
        }
        struct vfs_node *next = dir_find(cur, comp);
        if (!next && create)
            next = dir_mkdir(cur, comp);
        if (!next || next->type != VFS_TYPE_DIR)
            return NULL;
        cur = next;
    }
}

/* Decode an LZ4 block (no frame, no checksum) into out. Returns 0 on success. */
static int lz4_block_decode(const u8 *in, u64 in_len, u8 *out, u64 out_len)
{
    u64 ip = 0, op = 0;

    while (ip < in_len) {
        u8 token = in[ip++];
        u64 lit = token >> 4;

        if (lit == 15) {
            u8 b;
            do {
                if (ip >= in_len)
                    return -1;
                b = in[ip++];
                lit += b;
                if (lit > out_len - op)
                    return -1;
            } while (b == 255);
        }
        if (lit > in_len - ip || lit > out_len - op)
            return -1;
        memcpy(out + op, in + ip, lit);
        ip += lit;
        op += lit;
        if (ip >= in_len)
            break;
        if (in_len - ip < 2)
            return -1;

        u64 off = (u64)in[ip] | ((u64)in[ip + 1] << 8);
        ip += 2;
        if (off == 0 || off > op)
            return -1;

        u64 mlen = (u64)(token & 15) + 4;
        if ((token & 15) == 15) {
            u8 b;
            do {
                if (ip >= in_len)
                    return -1;
                b = in[ip++];
                mlen += b;
                if (mlen > out_len - op)
                    return -1;
            } while (b == 255);
        }
        if (mlen > out_len - op)
            return -1;
        for (u64 k = 0; k < mlen; k++) {
            out[op] = out[op - off];
            op++;
        }
    }
    return op == out_len ? 0 : -1;
}

static bool initrd_parse(const u8 *p, u64 len)
{
    u32 count = rd32(p + 8);
    u64 off = 12;
    for (u32 i = 0; i < count; i++) {
        if (off + 8 > len)
            return false;
        u32 nl = rd32(p + off);
        u32 sz = rd32(p + off + 4);
        off += 8;
        if (nl == 0 || nl >= VFS_PATH_MAX || off + nl > len || sz > len - off - nl)
            return false;

        char path[VFS_PATH_MAX];
        memcpy(path, p + off, nl);
        path[nl] = '\0';
        off += nl;

        char last[VFS_NAME_MAX];
        struct vfs_node *parent = resolve_parent_from(NULL, path, last, true);
        if (!parent || !last[0] || strcmp(last, ".") == 0 || strcmp(last, "..") == 0)
            return false;

        struct vfs_node *n = dir_find(parent, last);
        if (!n) {
            if (file_count >= VFS_MAX_FILES)
                return false;
            n = node_alloc(last, VFS_TYPE_FILE, parent);
            if (!n)
                return false;
            dir_add(parent, n);
            file_count++;
        }
        if (n->type != VFS_TYPE_FILE || sz > VFS_FILE_MAX)
            return false;
        if (n->data) {
            kfree(n->data);
            bytes_total -= n->size;
        }
        n->data = NULL;
        n->size = 0;
        n->capacity = 0;
        if (sz) {
            n->data = (u8 *)kmalloc(sz);
            if (!n->data)
                return false;
            memcpy(n->data, p + off, sz);
            n->size = sz;
            n->capacity = sz;
            bytes_total += sz;
        }
        /* Executables in /bin and /sbin are 0755 and /bin/su is setuid
         * root (M5 slice 5.4); everything else keeps the 0644 default. */
        const char *rp = path;
        while (*rp == '/')
            rp++;
        if (strncmp(rp, "bin/", 4) == 0 || strncmp(rp, "sbin/", 5) == 0)
            n->mode = 0755;
        if (strcmp(rp, "bin/su") == 0)
            n->mode = 04755;
        off += sz;
    }
    return true;
}

bool vfs_init(void)
{
    memset(&root, 0, sizeof(root));
    root.type = VFS_TYPE_DIR;
    file_count = 0;
    bytes_total = 0;

    const u8 *p = initrd_start;
    u64 len = (u64)(initrd_end - initrd_start);
    u8 *unpacked = NULL;

    if (len >= 12 && rd32(p) == INITRD_PACKED_MAGIC) {
        u32 raw_len = rd32(p + 4);
        u32 comp_len = rd32(p + 8);
        if (raw_len == 0 || raw_len > INITRD_UNPACKED_MAX ||
            (u64)comp_len + 12 > len)
            return false;
        unpacked = (u8 *)kmalloc(raw_len);
        if (!unpacked)
            return false;
        if (lz4_block_decode(p + 12, comp_len, unpacked, raw_len) != 0) {
            kfree(unpacked);
            return false;
        }
        p = unpacked;
        len = raw_len;
    }
    if (len < 12 || rd32(p) != INITRD_MAGIC || rd32(p + 4) != 1) {
        if (unpacked)
            kfree(unpacked);
        return false;
    }
    bool ok = initrd_parse(p, len);
    if (unpacked)
        kfree(unpacked);
    return ok;
}

struct vfs_node *vfs_lookup_from(struct vfs_node *base, const char *path)
{
    if (!path || !*path)
        return NULL;
    const char *p = path;
    if (*p == '/') {
        base = NULL;
        while (*p == '/')
            p++;
        if (!*p)
            return &root;
    } else if (!base) {
        base = &root;
    }

    char last[VFS_NAME_MAX];
    struct vfs_node *parent = resolve_parent_from(base, path, last, false);
    if (!parent)
        return NULL;
    if (strcmp(last, ".") == 0)
        return parent;
    if (strcmp(last, "..") == 0)
        return parent->parent ? parent->parent : &root;
    return dir_find(parent, last);
}

struct vfs_node *vfs_lookup(const char *path)
{
    return vfs_lookup_from(NULL, path);
}

const u8 *vfs_file_data(struct vfs_node *node, u64 *size)
{
    if (!node || node->type != VFS_TYPE_FILE)
        return NULL;
    if (size)
        *size = node->size;
    return node->data;
}

struct vfs_node *vfs_create_file_from(struct vfs_node *base, const char *path,
                                      bool truncate)
{
    struct vfs_node *n = vfs_lookup_from(base, path);
    if (n) {
        if (n->type != VFS_TYPE_FILE)
            return NULL;
        if (truncate) {
            if (n->backend == VFS_BACKEND_QFS && qfs_file_truncate(n->name) != 0)
                return NULL;
            bytes_total -= n->size;
            n->size = 0;
        }
        return n;
    }
    if (!path || !*path || file_count >= VFS_MAX_FILES)
        return NULL;

    if (path[0] == '/')
        base = NULL;
    else if (!base)
        base = &root;

    char last[VFS_NAME_MAX];
    struct vfs_node *parent = resolve_parent_from(base, path, last, false);
    if (!parent || !last[0] || strcmp(last, ".") == 0 || strcmp(last, "..") == 0)
        return NULL;

    bool disk = parent->backend == VFS_BACKEND_QFS;
    if (disk && qfs_file_create(last) != 0)
        return NULL;
    n = node_alloc(last, VFS_TYPE_FILE, parent);
    if (!n) {
        if (disk)
            qfs_file_remove(last);
        return NULL;
    }
    n->backend = parent->backend;
    dir_add(parent, n);
    file_count++;
    return n;
}

struct vfs_node *vfs_create_file(const char *path, bool truncate)
{
    return vfs_create_file_from(NULL, path, truncate);
}

struct vfs_node *vfs_dir_entry(struct vfs_node *dir, u32 index)
{
    if (!dir || dir->type != VFS_TYPE_DIR)
        return NULL;
    u32 i = 0;
    for (struct vfs_node *c = dir->children; c; c = c->next, i++) {
        if (i == index)
            return c;
    }
    return NULL;
}

struct vfs_node *vfs_root(void)
{
    return &root;
}

i64 vfs_read(struct vfs_node *node, u64 offset, void *buf, u64 len)
{
    if (!node || node->type != VFS_TYPE_FILE || !buf)
        return -1;
    if (offset >= node->size)
        return 0;
    u64 n = node->size - offset;
    if (n > len)
        n = len;
    if (n)
        memcpy(buf, node->data + offset, n);
    return (i64)n;
}

i64 vfs_write(struct vfs_node *node, u64 offset, const void *buf, u64 len)
{
    if (!node || node->type != VFS_TYPE_FILE || (!buf && len))
        return -1;
    if (len == 0)
        return 0;
    if (offset > VFS_FILE_MAX || len > VFS_FILE_MAX - offset)
        return -1;

    u64 end = offset + len;
    if (end > node->capacity) {
        u64 newcap = node->capacity ? node->capacity : 64;
        while (newcap < end) {
            if (newcap < 4096)
                newcap *= 2;
            else
                newcap += 4096;
        }
        if (newcap > VFS_FILE_MAX)
            newcap = VFS_FILE_MAX;
        u8 *nd = (u8 *)kmalloc((size_t)newcap);
        if (!nd)
            return -1;
        if (node->size)
            memcpy(nd, node->data, node->size);
        if (node->data)
            kfree(node->data);
        node->data = nd;
        node->capacity = (u32)newcap;
    }
    if (end > node->size) {
        if (offset > node->size)
            memset(node->data + node->size, 0, (size_t)(offset - node->size));
        bytes_total += end - node->size;
        node->size = (u32)end;
    }
    memcpy(node->data + offset, buf, len);
    if (node->backend == VFS_BACKEND_QFS) {
        if (qfs_file_store(node->name, node->data, node->size) != 0)
            return -1;
    }
    return (i64)len;
}

int vfs_readdir(struct vfs_node *dir, u32 index, char *name, size_t name_len)
{
    if (!dir || dir->type != VFS_TYPE_DIR || !name || name_len == 0)
        return 0;
    u32 i = 0;
    for (struct vfs_node *c = dir->children; c; c = c->next, i++) {
        if (i == index) {
            strncpy(name, c->name, name_len - 1);
            name[name_len - 1] = '\0';
            return 1;
        }
    }
    return 0;
}

u32 vfs_file_count(void)
{
    return file_count;
}

u64 vfs_bytes_total(void)
{
    return bytes_total;
}

struct vfs_node *vfs_ensure_dir(const char *path, u8 backend)
{
    if (!path || !*path)
        return NULL;
    char last[VFS_NAME_MAX];
    struct vfs_node *parent = resolve_parent_from(NULL, path, last, true);
    if (!parent || !last[0] || strcmp(last, ".") == 0 || strcmp(last, "..") == 0)
        return NULL;
    struct vfs_node *n = dir_find(parent, last);
    if (n) {
        if (n->type != VFS_TYPE_DIR)
            return NULL;
    } else {
        n = node_alloc(last, VFS_TYPE_DIR, parent);
        if (!n)
            return NULL;
        dir_add(parent, n);
    }
    n->backend = backend;
    return n;
}

struct vfs_node *vfs_add_file(struct vfs_node *dir, const char *name,
                              const u8 *data, u64 size, u8 backend)
{
    if (!dir || dir->type != VFS_TYPE_DIR || !name || !*name)
        return NULL;
    if (strlen(name) >= VFS_NAME_MAX || size > VFS_FILE_MAX)
        return NULL;
    if (file_count >= VFS_MAX_FILES || dir_find(dir, name))
        return NULL;

    struct vfs_node *n = node_alloc(name, VFS_TYPE_FILE, dir);
    if (!n)
        return NULL;
    n->backend = backend;
    if (size) {
        n->data = (u8 *)kmalloc((size_t)size);
        if (!n->data) {
            kfree(n);
            return NULL;
        }
        memcpy(n->data, data, (size_t)size);
        n->size = (u32)size;
        n->capacity = (u32)size;
        bytes_total += size;
    }
    dir_add(dir, n);
    file_count++;
    return n;
}

int vfs_mkdir_from(struct vfs_node *base, const char *path)
{
    if (!path || !*path)
        return -QK_EINVAL;
    if (path[0] == '/')
        base = NULL;
    else if (!base)
        base = &root;

    char last[VFS_NAME_MAX];
    struct vfs_node *parent = resolve_parent_from(base, path, last, false);
    if (!parent)
        return -QK_ENOENT;
    if (!last[0] || strcmp(last, ".") == 0 || strcmp(last, "..") == 0)
        return -QK_EEXIST;
    if (parent->backend != VFS_BACKEND_RAM)
        return -QK_EROFS;
    if (dir_find(parent, last))
        return -QK_EEXIST;

    struct vfs_node *n = node_alloc(last, VFS_TYPE_DIR, parent);
    if (!n)
        return -QK_ENOMEM;
    dir_add(parent, n);
    return 0;
}

int vfs_unlink_from(struct vfs_node *base, const char *path)
{
    if (!path || !*path)
        return -QK_EINVAL;
    if (path[0] == '/')
        base = NULL;
    else if (!base)
        base = &root;

    char last[VFS_NAME_MAX];
    struct vfs_node *parent = resolve_parent_from(base, path, last, false);
    if (!parent)
        return -QK_ENOENT;
    if (!last[0] || strcmp(last, ".") == 0 || strcmp(last, "..") == 0)
        return -QK_EINVAL;

    struct vfs_node *n = dir_find(parent, last);
    if (!n)
        return -QK_ENOENT;
    if (n->type == VFS_TYPE_DIR)
        return -QK_EISDIR;
    if (n->type == VFS_TYPE_DEV)
        return -QK_EPERM;
    if (n->backend == VFS_BACKEND_QFS && qfs_file_remove(n->name) != 0)
        return -QK_EIO;

    struct vfs_node **pp = &parent->children;
    while (*pp && *pp != n)
        pp = &(*pp)->next;
    if (*pp != n)
        return -QK_ENOENT;
    *pp = n->next;

    if (bytes_total >= n->size)
        bytes_total -= n->size;
    if (file_count > 0)
        file_count--;

    /* Open descriptors may still point at the node: detach and orphan it
     * instead of freeing it immediately (no descriptor reference counts yet). */
    n->next = NULL;
    n->parent = NULL;
    n->name[0] = '\0';
    n->type = VFS_TYPE_FILE;
    return 0;
}

int vfs_rename_from(struct vfs_node *base, const char *oldpath,
                    const char *newpath)
{
    if (!oldpath || !*oldpath || !newpath || !*newpath)
        return -QK_EINVAL;
    struct vfs_node *obase = (oldpath[0] == '/') ? NULL : (base ? base : &root);
    struct vfs_node *nbase = (newpath[0] == '/') ? NULL : (base ? base : &root);
    char olast[VFS_NAME_MAX];
    char nlast[VFS_NAME_MAX];
    struct vfs_node *oparent = resolve_parent_from(obase, oldpath, olast, false);
    struct vfs_node *nparent = resolve_parent_from(nbase, newpath, nlast, false);
    if (!oparent || !nparent)
        return -QK_ENOENT;
    if (!olast[0] || !nlast[0] || strcmp(olast, ".") == 0 ||
        strcmp(olast, "..") == 0 || strcmp(nlast, ".") == 0 ||
        strcmp(nlast, "..") == 0)
        return -QK_EINVAL;

    struct vfs_node *n = dir_find(oparent, olast);
    if (!n)
        return -QK_ENOENT;
    if (n->type != VFS_TYPE_FILE)
        return -QK_EPERM;
    if (oparent == nparent && strcmp(olast, nlast) == 0)
        return 0;
    if (n->backend != nparent->backend)
        return -QK_EXDEV;
    if (nparent->backend != VFS_BACKEND_RAM && nparent->backend != VFS_BACKEND_QFS)
        return -QK_EROFS;

    /* POSIX rename replaces an existing regular file at the destination. */
    struct vfs_node *t = dir_find(nparent, nlast);
    if (t) {
        if (t == n)
            return 0;
        if (t->type == VFS_TYPE_DIR)
            return -QK_EISDIR;
        if (t->type != VFS_TYPE_FILE)
            return -QK_EPERM;
        if (t->backend == VFS_BACKEND_QFS && qfs_file_remove(t->name) != 0)
            return -QK_EIO;
        struct vfs_node **tp = &nparent->children;
        while (*tp && *tp != t)
            tp = &(*tp)->next;
        if (*tp != t)
            return -QK_ENOENT;
        *tp = t->next;
        if (bytes_total >= t->size)
            bytes_total -= t->size;
        if (file_count > 0)
            file_count--;
        /* Open descriptors may still point at the replaced node. */
        t->next = NULL;
        t->parent = NULL;
        t->name[0] = '\0';
    }

    if (n->backend == VFS_BACKEND_QFS && qfs_file_rename(n->name, nlast) != 0)
        return -QK_EIO;

    struct vfs_node **pp = &oparent->children;
    while (*pp && *pp != n)
        pp = &(*pp)->next;
    if (*pp != n)
        return -QK_ENOENT;
    *pp = n->next;
    memset(n->name, 0, sizeof(n->name));
    strncpy(n->name, nlast, VFS_NAME_MAX - 1);
    n->parent = nparent;
    dir_add(nparent, n);
    return 0;
}

static struct vfs_node *add_dev(struct vfs_node *dir, const char *name, u8 dev)
{
    struct vfs_node *n = node_alloc(name, VFS_TYPE_DEV, dir);
    if (!n)
        return NULL;
    n->backend = VFS_BACKEND_DEV;
    n->dev = dev;
    dir_add(dir, n);
    /* Device nodes do not occupy ramfs file slots and carry no data. */
    return n;
}

void vfs_dev_init(void)
{
    struct vfs_node *dev = vfs_ensure_dir("/dev", VFS_BACKEND_RAM);
    if (!dev)
        return;
    add_dev(dev, "null", VFS_DEV_NULL);
    add_dev(dev, "zero", VFS_DEV_ZERO);
    add_dev(dev, "console", VFS_DEV_CONSOLE);
    add_dev(dev, "tty", VFS_DEV_CONSOLE);
    add_dev(dev, "tty0", VFS_DEV_CONSOLE);
    add_dev(dev, "ttyS0", VFS_DEV_CONSOLE);
    add_dev(dev, "kbd0", VFS_DEV_CONSOLE);
    add_dev(dev, "mem", VFS_DEV_MEM);
}

/* ---- permissions (M5 slice 5.4) --------------------------------------- */

bool vfs_access_node(struct vfs_node *node, u32 uid, u32 gid, int mask)
{
    if (!node)
        return false;
    if (uid == 0)
        return true;
    u32 bits;
    if (uid == node->uid)
        bits = (node->mode >> 6) & 7;
    else if (gid == node->gid)
        bits = (node->mode >> 3) & 7;
    else
        bits = node->mode & 7;
    return ((u32)mask & bits) == (u32)mask;
}

int vfs_access_from(struct vfs_node *base, const char *path, u32 uid,
                    u32 gid, int mask)
{
    struct vfs_node *n = vfs_lookup_from(base, path);
    if (!n)
        return -QK_ENOENT;
    return vfs_access_node(n, uid, gid, mask) ? 0 : -QK_EACCES;
}

int vfs_parent_access_from(struct vfs_node *base, const char *path, u32 uid,
                           u32 gid, int mask)
{
    if (!path || !*path)
        return -QK_EINVAL;
    if (path[0] == '/')
        base = NULL;
    else if (!base)
        base = &root;
    char last[VFS_NAME_MAX];
    struct vfs_node *parent = resolve_parent_from(base, path, last, false);
    if (!parent)
        return -QK_ENOENT;
    if (!last[0] || strcmp(last, ".") == 0 || strcmp(last, "..") == 0)
        return -QK_EINVAL;
    return vfs_access_node(parent, uid, gid, mask) ? 0 : -QK_EACCES;
}

int vfs_set_attr(struct vfs_node *node, u32 mode, u32 uid, u32 gid)
{
    if (!node)
        return -QK_EINVAL;
    u16 old_mode = node->mode, old_uid = node->uid, old_gid = node->gid;
    node->mode = (u16)(mode & 07777);
    node->uid = (u16)(uid & 0xffff);
    node->gid = (u16)(gid & 0xffff);
    if (node->backend == VFS_BACKEND_QFS &&
        qfs_file_set_attr(node->name, node->mode, node->uid, node->gid) != 0) {
        node->mode = old_mode;
        node->uid = old_uid;
        node->gid = old_gid;
        return -QK_EIO;
    }
    return 0;
}

int vfs_chmod_from(struct vfs_node *base, const char *path, u32 mode,
                   u32 caller_uid)
{
    struct vfs_node *n = vfs_lookup_from(base, path);
    if (!n)
        return -QK_ENOENT;
    if (caller_uid != 0 && caller_uid != n->uid)
        return -QK_EPERM;
    return vfs_set_attr(n, mode, n->uid, n->gid);
}

int vfs_chown_from(struct vfs_node *base, const char *path, u32 new_uid,
                   u32 new_gid, u32 caller_uid)
{
    struct vfs_node *n = vfs_lookup_from(base, path);
    if (!n)
        return -QK_ENOENT;
    if (caller_uid != 0)
        return -QK_EPERM;
    u32 nu = (new_uid == 0xffffffffu) ? n->uid : new_uid;
    u32 ng = (new_gid == 0xffffffffu) ? n->gid : new_gid;
    return vfs_set_attr(n, n->mode, nu, ng);
}
