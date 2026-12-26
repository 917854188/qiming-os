/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_VFS_H
#define QK_VFS_H

#include "types.h"

/*
 * Virtual filesystem layer (v1).
 *
 * Paths are resolved by the VFS front-end (vfs_lookup / vfs_create_file);
 * the only backend implemented so far is ramfs, an in-memory tree of nodes
 * populated from the initrd archive embedded in the kernel image.  Nodes are
 * plain files, directories and character-device nodes (/dev/null, /dev/zero,
 * /dev/console, ...); there are no symlinks or permissions yet.  File
 * contents live on the kernel heap and may be modified in place.
 */

#define VFS_NAME_MAX 32
#define VFS_PATH_MAX 128

#define VFS_TYPE_FILE 1
#define VFS_TYPE_DIR  2
#define VFS_TYPE_DEV  3

/* Storage backend of a node: plain ramfs (heap), the QFS1 disk filesystem
 * mounted at /disk, or a character device.  QFS nodes write through to the
 * disk on every change. */
#define VFS_BACKEND_RAM 0
#define VFS_BACKEND_QFS 1
#define VFS_BACKEND_DEV 2

/* Device numbers stored in vfs_node.dev for VFS_TYPE_DEV nodes. */
#define VFS_DEV_NULL    1 /* reads return EOF, writes are discarded */
#define VFS_DEV_ZERO    2 /* reads return zero bytes, writes are discarded */
#define VFS_DEV_CONSOLE 3 /* console/tty: line reads, console writes */
#define VFS_DEV_MEM     4 /* placeholder: reads/writes fail with -EPERM */

struct vfs_node {
    char name[VFS_NAME_MAX];
    u8 type;
    u8 backend;
    u8 dev;
    u16 mode; /* permission bits including setuid/setgid (low 12 bits) */
    u16 uid;  /* owner user id (0 = root) */
    u16 gid;  /* owner group id (0 = root) */
    u16 pad;
    u32 size;
    u32 capacity;
    u8 *data;
    struct vfs_node *parent;
    struct vfs_node *children;
    struct vfs_node *next;
};

/* Mount the ramfs and unpack the embedded initrd (QIR1 archive) into it.
 * Returns false if the archive is missing or malformed. */
bool vfs_init(void);

/* Resolve an absolute path ("/" is the root). Relative paths are resolved
 * against the root. "." and ".." components are supported. */
struct vfs_node *vfs_lookup(const char *path);

/* Resolve `path` against directory `base` (or the root when `base` is NULL
 * or `path` is absolute). Used for per-process current directories. */
struct vfs_node *vfs_lookup_from(struct vfs_node *base, const char *path);

/* Return the data pointer and size of a regular file (not copied). */
const u8 *vfs_file_data(struct vfs_node *node, u64 *size);

/* Look up `path`, creating an empty regular file if it does not exist.
 * Parent directories must already exist. With truncate=true an existing
 * file is emptied. Returns NULL on failure (bad path, directory, no space). */
struct vfs_node *vfs_create_file(const char *path, bool truncate);

/* Like vfs_create_file(), resolving a relative path against `base`. */
struct vfs_node *vfs_create_file_from(struct vfs_node *base, const char *path,
                                      bool truncate);

/* Return the `index`-th child of directory `dir` (0-based), or NULL. */
struct vfs_node *vfs_dir_entry(struct vfs_node *dir, u32 index);

/* The ramfs root directory. */
struct vfs_node *vfs_root(void);

/* Read/write at byte offset. Return bytes transferred, or -1 on error. */
i64 vfs_read(struct vfs_node *node, u64 offset, void *buf, u64 len);
i64 vfs_write(struct vfs_node *node, u64 offset, const void *buf, u64 len);

/* Enumerate the entries of a directory (index 0, 1, ...). Copies the name
 * into `name` and returns 1, or returns 0 when the index is past the end. */
int vfs_readdir(struct vfs_node *dir, u32 index, char *name, size_t name_len);

u32 vfs_file_count(void);
u64 vfs_bytes_total(void);

/* Ensure the directory `path` exists (creating it and any missing intermediate
 * components) and tag it with `backend`.  Used by filesystem backends to
 * publish a mount point such as /disk.  Returns the directory node or NULL. */
struct vfs_node *vfs_ensure_dir(const char *path, u8 backend);

/* Add a regular file node `name` inside directory `dir`, copying `data`
 * (a zero-length file may pass NULL).  Returns the node or NULL. */
struct vfs_node *vfs_add_file(struct vfs_node *dir, const char *name,
                              const u8 *data, u64 size, u8 backend);

/* Create a directory (ramfs only; the QFS1 root is flat and returns -EROFS
 * for an existing disk directory).  Returns 0 or -errno. */
int vfs_mkdir_from(struct vfs_node *base, const char *path);

/* Unlink a regular file (removing it from QFS1 too when it lives there).
 * Returns 0, -ENOENT, -EISDIR, -EPERM (device nodes) or -EIO. */
int vfs_unlink_from(struct vfs_node *base, const char *path);

/* Rename or move a regular file on the same backend (overwriting an
 * existing regular file at the destination): ramfs nodes move between
 * directories, QFS1 entries are renamed in the on-disk table.  Directories
 * and device nodes are refused with -EPERM; crossing backends with -EXDEV.
 * Returns 0 or -errno. */
int vfs_rename_from(struct vfs_node *base, const char *oldpath,
                    const char *newpath);

/* Create /dev and its character-device nodes: null, zero, console, tty,
 * tty0, ttyS0, kbd0 (console aliases) and mem.  Device nodes are not
 * counted as ramfs files. */
void vfs_dev_init(void);

/* ---- permissions (M5 slice 5.4) --------------------------------------- */

/* Access mask bits for vfs_access_node() and the *_access_from() helpers. */
#define VFS_ACCESS_R 4
#define VFS_ACCESS_W 2
#define VFS_ACCESS_X 1

/* Does user `uid` in group `gid` have all bits of `mask` on `node`?
 * uid 0 (root) bypasses permission checks. */
bool vfs_access_node(struct vfs_node *node, u32 uid, u32 gid, int mask);

/* Check access to the file named by `path` (relative to `base`).  Returns 0
 * or -ENOENT / -EACCES. */
int vfs_access_from(struct vfs_node *base, const char *path, u32 uid,
                    u32 gid, int mask);

/* Check access to the parent directory of `path`.  Creating, removing or
 * renaming an entry needs W|X on its parent.  Returns 0, -ENOENT or
 * -EACCES. */
int vfs_parent_access_from(struct vfs_node *base, const char *path, u32 uid,
                           u32 gid, int mask);

/* Set a node's mode (low 07777 bits), owner and group, writing QFS1
 * metadata through to disk.  Returns 0 or -EIO. */
int vfs_set_attr(struct vfs_node *node, u32 mode, u32 uid, u32 gid);

/* chmod()/chown() with permission checks: chmod requires the caller to be
 * the owner or root; chown requires root (uid/gid of (u32)-1 keep the
 * current field). */
int vfs_chmod_from(struct vfs_node *base, const char *path, u32 mode,
                   u32 caller_uid);
int vfs_chown_from(struct vfs_node *base, const char *path, u32 new_uid,
                   u32 new_gid, u32 caller_uid);

#endif /* QK_VFS_H */
