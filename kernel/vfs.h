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
 * plain files and directories; there are no symlinks, devices or permissions
 * yet.  File contents live on the kernel heap and may be modified in place.
 */

#define VFS_NAME_MAX 32
#define VFS_PATH_MAX 128

#define VFS_TYPE_FILE 1
#define VFS_TYPE_DIR  2

/* Storage backend of a node: plain ramfs (heap) or the QFS1 disk filesystem
 * mounted at /disk.  QFS nodes write through to the disk on every change. */
#define VFS_BACKEND_RAM 0
#define VFS_BACKEND_QFS 1

struct vfs_node {
    char name[VFS_NAME_MAX];
    u8 type;
    u8 backend;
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
 * Returns 0, -ENOENT, -EISDIR or -EIO. */
int vfs_unlink_from(struct vfs_node *base, const char *path);

#endif /* QK_VFS_H */
