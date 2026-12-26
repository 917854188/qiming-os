/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * FAT32 read-only filesystem driver (M5 slice 6.5).
 *
 * Reads FAT32 volumes stored on any 512-byte block device: parses the BPB,
 * walks cluster chains through the FAT, resolves 8.3 short names and
 * sub-directories (case-insensitive, "." and ".." skipped), lists
 * directories and streams file contents into a caller buffer.  Long file
 * names are skipped and files are only read, never written.
 */
#include "fat.h"
#include "blk.h"
#include "printf.h"
#include "string.h"

#define FAT_SECTOR      512u
#define FAT_DIRENT      32u
#define FAT_ATTR_DIRECTORY 0x10u
#define FAT_ATTR_VOLUME_ID 0x08u
#define FAT_ATTR_LFN    0x0Fu
#define FAT_EOC         0x0FFFFFF8u
#define FAT_NAME_MAX    13

struct fat_vol {
    struct blockdev *dev;
    const char *devname;
    u32 spc;
    u32 fat_start;
    u32 fat_size;
    u32 num_fats;
    u32 data_start;
    u32 root_cluster;
    u32 clusters;
    u32 cluster_bytes;
    char label[12];
};

struct fat_entry {
    char name[FAT_NAME_MAX];
    u8 attr;
    u32 cluster;
    u32 size;
};

struct find_ctx {
    const char *want;
    struct fat_entry *out;
    int found;
};

struct list_ctx {
    u32 count;
};

static u16 fat_le16(const u8 *p)
{
    return (u16)((u16)p[0] | ((u16)p[1] << 8));
}

static u32 fat_le32(const u8 *p)
{
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) |
           ((u32)p[3] << 24);
}

static char fat_lower(char c)
{
    if (c >= 'A' && c <= 'Z')
        return (char)(c - 'A' + 'a');
    return c;
}

static int fat_name_eq(const char *a, const char *b)
{
    while (*a && *b) {
        if (fat_lower(*a) != fat_lower(*b))
            return 0;
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

static void fat_format_name(const u8 *d, char *out)
{
    int n = 0;
    for (int i = 0; i < 8; i++) {
        if (d[i] == ' ')
            break;
        out[n++] = (char)d[i];
    }
    char ext[4];
    int e = 0;
    for (int i = 8; i < 11; i++) {
        if (d[i] != ' ')
            ext[e++] = (char)d[i];
    }
    if (e > 0) {
        out[n++] = '.';
        for (int i = 0; i < e; i++)
            out[n++] = ext[i];
    }
    out[n] = 0;
}

static u32 fat_cluster_sector(const struct fat_vol *v, u32 cluster)
{
    return v->data_start + (cluster - 2u) * v->spc;
}

static int fat_next_cluster(const struct fat_vol *v, u32 cluster, u32 *next)
{
    u32 off = cluster * 4u;
    u32 sec = v->fat_start + off / FAT_SECTOR;
    u32 idx = off % FAT_SECTOR;
    u8 s[FAT_SECTOR];
    if (blk_read(v->dev, sec, 1, s) != 0)
        return -1;
    *next = fat_le32(s + idx) & 0x0FFFFFFFu;
    return 0;
}

static int fat_mount(const char *devname, struct fat_vol *v)
{
    memset(v, 0, sizeof(*v));
    v->devname = devname;
    struct blockdev *dev = blk_find(devname);
    if (!dev) {
        kprintf("fat: no such device: %s\n", devname);
        return -1;
    }
    if (dev->sector_size != BLK_SECTOR_SIZE) {
        kprintf("fat: %s: unsupported sector size %u\n", devname,
                dev->sector_size);
        return -1;
    }
    u8 b[FAT_SECTOR];
    if (blk_read(dev, 0, 1, b) != 0) {
        kprintf("fat: %s: read failed\n", devname);
        return -1;
    }
    if (b[510] != 0x55 || b[511] != 0xAA || memcmp(b + 82, "FAT32", 5) != 0) {
        kprintf("fat: %s: not a FAT32 volume\n", devname);
        return -1;
    }
    u32 bps = fat_le16(b + 11);
    u32 spc = b[13];
    u32 reserved = fat_le16(b + 14);
    u32 nfats = b[16];
    u32 fat_size = fat_le32(b + 36);
    u32 root = fat_le32(b + 44);
    u32 total = fat_le16(b + 19);
    if (!total)
        total = fat_le32(b + 32);
    if (bps != FAT_SECTOR || spc == 0 || (spc & (spc - 1)) || spc > 128 ||
        reserved == 0 || nfats < 1 || nfats > 4 || fat_size == 0 ||
        root < 2 || total == 0) {
        kprintf("fat: %s: invalid BPB\n", devname);
        return -1;
    }
    u32 data_start = reserved + nfats * fat_size;
    if (total <= data_start) {
        kprintf("fat: %s: invalid BPB\n", devname);
        return -1;
    }
    u32 clusters = (total - data_start) / spc;
    if (clusters < 1 || root > clusters + 1) {
        kprintf("fat: %s: invalid BPB\n", devname);
        return -1;
    }
    v->dev = dev;
    v->spc = spc;
    v->fat_start = reserved;
    v->fat_size = fat_size;
    v->num_fats = nfats;
    v->data_start = data_start;
    v->root_cluster = root;
    v->clusters = clusters;
    v->cluster_bytes = spc * FAT_SECTOR;
    int n = 0;
    for (int i = 0; i < 11; i++) {
        if (b[71 + i] != ' ')
            v->label[n++] = (char)b[71 + i];
    }
    v->label[n] = 0;
    if (n == 0)
        strcpy(v->label, "NO NAME");
    return 0;
}

static int find_cb(const struct fat_entry *e, void *ctx)
{
    struct find_ctx *fc = (struct find_ctx *)ctx;
    if (fat_name_eq(e->name, fc->want)) {
        *fc->out = *e;
        fc->found = 1;
        return 1;
    }
    return 0;
}

static int list_cb(const struct fat_entry *e, void *ctx)
{
    struct list_ctx *lc = (struct list_ctx *)ctx;
    lc->count++;
    if (e->attr & FAT_ATTR_DIRECTORY)
        kprintf("fat: %s  <DIR>\n", e->name);
    else
        kprintf("fat: %s  %u\n", e->name, e->size);
    return 0;
}

static int fat_walk_dir(const struct fat_vol *v, u32 cluster,
                        int (*cb)(const struct fat_entry *e, void *ctx),
                        void *ctx)
{
    u8 sec[FAT_SECTOR];
    u32 guard = 0;
    while (cluster >= 2u && cluster <= v->clusters + 1u) {
        if (guard++ > v->clusters)
            return -2;
        u32 base = fat_cluster_sector(v, cluster);
        for (u32 s = 0; s < v->spc; s++) {
            if (blk_read(v->dev, (u64)base + s, 1, sec) != 0)
                return -2;
            for (u32 i = 0; i < FAT_SECTOR / FAT_DIRENT; i++) {
                const u8 *d = sec + i * FAT_DIRENT;
                if (d[0] == 0x00)
                    return 0;
                if (d[0] == 0xE5)
                    continue;
                u8 attr = d[11];
                if (attr == FAT_ATTR_LFN || (attr & FAT_ATTR_VOLUME_ID))
                    continue;
                struct fat_entry e;
                fat_format_name(d, e.name);
                if (strcmp(e.name, ".") == 0 || strcmp(e.name, "..") == 0)
                    continue;
                e.attr = attr;
                e.cluster = ((u32)fat_le16(d + 20) << 16) |
                            fat_le16(d + 26);
                e.size = fat_le32(d + 28);
                int r = cb(&e, ctx);
                if (r != 0)
                    return r;
            }
        }
        u32 next = 0;
        if (fat_next_cluster(v, cluster, &next) != 0)
            return -2;
        if (next >= FAT_EOC)
            break;
        if (next < 2u || next > v->clusters + 1u)
            return -2;
        cluster = next;
    }
    return 0;
}

/* Resolve an absolute path (leading '/' optional) relative to the root
 * directory.  Returns 0 for a root path (*is_root=1), 0 for a found entry,
 * -1 when a component is missing, -2 on I/O errors or invalid paths. */
static int fat_resolve(const struct fat_vol *v, const char *path,
                       struct fat_entry *out, int *is_root, u32 *dir_cluster)
{
    *is_root = 0;
    const char *p = path ? path : "";
    while (*p == '/')
        p++;
    if (*p == 0) {
        *is_root = 1;
        return 0;
    }
    u32 cluster = v->root_cluster;
    while (*p) {
        char comp[FAT_NAME_MAX];
        int n = 0;
        while (*p && *p != '/') {
            if (n >= FAT_NAME_MAX - 1)
                return -2;
            comp[n++] = *p++;
        }
        comp[n] = 0;
        while (*p == '/')
            p++;
        int more = (*p != 0);
        struct fat_entry ent;
        struct find_ctx fc;
        memset(&fc, 0, sizeof(fc));
        fc.want = comp;
        fc.out = &ent;
        int r = fat_walk_dir(v, cluster, find_cb, &fc);
        if (r < 0)
            return -2;
        if (!fc.found)
            return -1;
        if (more) {
            if (!(ent.attr & FAT_ATTR_DIRECTORY))
                return -1;
            if (ent.cluster < 2u || ent.cluster > v->clusters + 1u)
                return -1;
            cluster = ent.cluster;
        } else {
            *out = ent;
            if (dir_cluster)
                *dir_cluster = cluster;
            return 0;
        }
    }
    *is_root = 1;
    return 0;
}

int fat_list(const char *devname, const char *path)
{
    struct fat_vol v;
    if (fat_mount(devname, &v) != 0)
        return -1;
    kprintf("fat: %s: FAT32 volume '%s', %u clusters, %u-byte clusters\n",
            devname, v.label, v.clusters, v.cluster_bytes);
    struct fat_entry ent;
    int is_root = 0;
    u32 dir = v.root_cluster;
    int r = fat_resolve(&v, path, &ent, &is_root, &dir);
    if (r == -1) {
        kprintf("fat: %s: no such file or directory\n", path ? path : "");
        return -1;
    }
    if (r < 0) {
        kprintf("fat: %s: not a valid FAT32 path\n", path ? path : "");
        return -1;
    }
    struct list_ctx lc;
    memset(&lc, 0, sizeof(lc));
    if (is_root) {
        r = fat_walk_dir(&v, v.root_cluster, list_cb, &lc);
    } else if (ent.attr & FAT_ATTR_DIRECTORY) {
        if (ent.cluster < 2u || ent.cluster > v.clusters + 1u) {
            kprintf("fat: %s: invalid directory cluster\n", ent.name);
            return -1;
        }
        r = fat_walk_dir(&v, ent.cluster, list_cb, &lc);
    } else {
        kprintf("fat: %s  %u\n", ent.name, ent.size);
        return 0;
    }
    if (r == -2) {
        kprintf("fat: %s: read failed\n", devname);
        return -1;
    }
    return 0;
}

int fat_read_file(const char *devname, const char *path, u8 *buf, u32 cap,
                  u32 *out_len)
{
    struct fat_vol v;
    if (fat_mount(devname, &v) != 0)
        return -1;
    struct fat_entry ent;
    int is_root = 0;
    int r = fat_resolve(&v, path, &ent, &is_root, 0);
    if (r == -1) {
        kprintf("fat: cannot open %s\n", path ? path : "");
        return -1;
    }
    if (r < 0) {
        kprintf("fat: cannot open %s\n", path ? path : "");
        return -1;
    }
    if (is_root || (ent.attr & FAT_ATTR_DIRECTORY)) {
        kprintf("fat: %s: is a directory\n", path ? path : "");
        return -1;
    }
    if (ent.size > cap) {
        kprintf("fat: %s: file too large (%u bytes, buffer %u)\n",
                ent.name, ent.size, cap);
        return -1;
    }
    u32 remaining = ent.size;
    u32 pos = 0;
    u32 cluster = ent.cluster;
    if (remaining > 0 && (cluster < 2u || cluster > v.clusters + 1u)) {
        kprintf("fat: %s: invalid cluster chain\n", ent.name);
        return -1;
    }
    u8 sec[FAT_SECTOR];
    u32 guard = 0;
    while (remaining > 0) {
        if (guard++ > v.clusters) {
            kprintf("fat: %s: cluster loop\n", ent.name);
            return -1;
        }
        u32 base = fat_cluster_sector(&v, cluster);
        for (u32 s = 0; s < v.spc && remaining > 0; s++) {
            if (blk_read(v.dev, (u64)base + s, 1, sec) != 0) {
                kprintf("fat: %s: read failed\n", devname);
                return -1;
            }
            u32 take = remaining < FAT_SECTOR ? remaining : FAT_SECTOR;
            memcpy(buf + pos, sec, take);
            pos += take;
            remaining -= take;
        }
        if (remaining > 0) {
            u32 next = 0;
            if (fat_next_cluster(&v, cluster, &next) != 0) {
                kprintf("fat: %s: read failed\n", devname);
                return -1;
            }
            if (next >= FAT_EOC || next < 2u || next > v.clusters + 1u) {
                kprintf("fat: %s: truncated cluster chain\n", ent.name);
                return -1;
            }
            cluster = next;
        }
    }
    if (out_len)
        *out_len = pos;
    return 0;
}
