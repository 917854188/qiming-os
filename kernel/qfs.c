/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * QFS1 -- persistent filesystem on a block device (M3 slice).
 *
 * See qfs.h for the on-disk layout.  The file table is loaded into memory
 * when the filesystem is mounted and written back on every change; file data
 * is stored in a single contiguous run of 512-byte sectors and rewritten on
 * every write from the VFS (files are capped at QFS_MAX_FILE_SIZE).
 */
#include "qfs.h"
#include "blk.h"
#include "vfs.h"
#include "kheap.h"
#include "io.h"
#include "printf.h"
#include "string.h"

struct qfs_super {
    char magic[4];
    u32 version;
    u32 block_size;
    u32 total_blocks;
    u32 table_lba;
    u32 table_entries;
    u32 data_lba;
    u32 flags;
} __attribute__((packed));

struct qfs_entry {
    char name[QFS_NAME_MAX];
    u32 size;
    u32 start;
    u32 blocks;
    u32 used;
    u16 mode;
    u16 uid;
    u16 gid;
    u16 pad;
    u8 reserved[8];
} __attribute__((packed));

static struct blockdev *qfs_dev;
static u8 *qfs_table;
static u32 qfs_total_blocks;

static struct qfs_entry *entries(void)
{
    return (struct qfs_entry *)qfs_table;
}

static bool entry_active(const struct qfs_entry *e)
{
    return e->used == 1 && e->name[0] != '\0';
}

static bool super_valid(const u8 *sb_raw, const struct blockdev *dev, u32 *total_out)
{
    struct qfs_super sb;
    memcpy(&sb, sb_raw, sizeof(sb));
    if (memcmp(sb.magic, QFS_MAGIC, 4) != 0)
        return false;
    if (sb.version != QFS_VERSION || sb.block_size != QFS_BLOCK_SIZE)
        return false;
    if (sb.table_lba != QFS_TABLE_LBA || sb.table_entries != QFS_ENTRY_COUNT)
        return false;
    if (sb.data_lba != QFS_DATA_LBA || sb.flags != 0)
        return false;
    if (sb.table_lba + QFS_TABLE_SECTORS > sb.data_lba)
        return false;
    if (sb.total_blocks < sb.data_lba + 16 || sb.total_blocks > dev->sector_count)
        return false;
    *total_out = sb.total_blocks;
    return true;
}

static int table_store(void)
{
    if (!qfs_dev || !qfs_table)
        return -1;
    return blk_write(qfs_dev, QFS_TABLE_LBA, QFS_TABLE_SECTORS, qfs_table);
}

static bool run_free(u32 start, u32 need, const struct qfs_entry *skip)
{
    if (need == 0 || start < QFS_DATA_LBA || start >= qfs_total_blocks)
        return false;
    if (need > qfs_total_blocks - start)
        return false;
    u32 end = start + need;
    struct qfs_entry *es = entries();
    for (u32 i = 0; i < QFS_ENTRY_COUNT; i++) {
        const struct qfs_entry *e = &es[i];
        if (e == skip || !entry_active(e) || e->blocks == 0)
            continue;
        u32 s = e->start;
        u32 e_end = e->start + e->blocks;
        if (start < e_end && s < end)
            return false;
    }
    return true;
}

static struct qfs_entry *entry_find(const char *name)
{
    if (!name || !*name)
        return NULL;
    struct qfs_entry *es = entries();
    for (u32 i = 0; i < QFS_ENTRY_COUNT; i++) {
        if (entry_active(&es[i]) && strcmp(es[i].name, name) == 0)
            return &es[i];
    }
    return NULL;
}

static struct qfs_entry *entry_alloc(void)
{
    struct qfs_entry *es = entries();
    for (u32 i = 0; i < QFS_ENTRY_COUNT; i++) {
        if (!entry_active(&es[i]))
            return &es[i];
    }
    return NULL;
}

static bool name_valid(const char *name)
{
    if (!name || !*name)
        return false;
    size_t n = strlen(name);
    if (n == 0 || n >= QFS_NAME_MAX)
        return false;
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
        return false;
    for (size_t i = 0; i < n; i++) {
        if (name[i] == '/')
            return false;
    }
    return true;
}

u64 qfs_free_bytes(void)
{
    if (!qfs_dev || !qfs_table || qfs_total_blocks <= QFS_DATA_LBA)
        return 0;
    u64 total = (u64)(qfs_total_blocks - QFS_DATA_LBA) * QFS_BLOCK_SIZE;
    struct qfs_entry *es = entries();
    for (u32 i = 0; i < QFS_ENTRY_COUNT; i++) {
        if (entry_active(&es[i]))
            total -= (u64)es[i].blocks * QFS_BLOCK_SIZE;
    }
    return total;
}

u32 qfs_file_count(void)
{
    if (!qfs_dev || !qfs_table)
        return 0;
    u32 n = 0;
    struct qfs_entry *es = entries();
    for (u32 i = 0; i < QFS_ENTRY_COUNT; i++) {
        if (entry_active(&es[i]))
            n++;
    }
    return n;
}

bool qfs_mounted(void)
{
    return qfs_dev != NULL;
}

const char *qfs_dev_name(void)
{
    return qfs_dev ? qfs_dev->name : "";
}

int qfs_file_create(const char *name)
{
    if (!qfs_mounted() || !name_valid(name))
        return -1;
    u64 flags = irq_save();
    if (entry_find(name)) {
        irq_restore(flags);
        return 0;
    }
    struct qfs_entry *e = entry_alloc();
    if (!e) {
        irq_restore(flags);
        return -1;
    }
    memset(e, 0, sizeof(*e));
    strncpy(e->name, name, QFS_NAME_MAX - 1);
    e->used = 1;
    e->mode = 0644;
    int r = table_store();
    if (r != 0)
        memset(e, 0, sizeof(*e)); /* keep memory in step with the disk */
    irq_restore(flags);
    return r;
}

int qfs_file_set_attr(const char *name, u16 mode, u16 uid, u16 gid)
{
    if (!qfs_mounted())
        return -1;
    u64 flags = irq_save();
    struct qfs_entry *e = entry_find(name);
    if (!e) {
        irq_restore(flags);
        return -1;
    }
    struct qfs_entry old = *e;
    e->mode = (u16)(mode & 07777);
    e->uid = uid;
    e->gid = gid;
    int r = table_store();
    if (r != 0)
        *e = old;
    irq_restore(flags);
    return r;
}

int qfs_file_truncate(const char *name)
{
    if (!qfs_mounted())
        return -1;
    u64 flags = irq_save();
    struct qfs_entry *e = entry_find(name);
    if (!e) {
        irq_restore(flags);
        return -1;
    }
    struct qfs_entry old = *e;
    e->size = 0;
    e->start = 0;
    e->blocks = 0;
    int r = table_store();
    if (r != 0)
        *e = old;
    irq_restore(flags);
    return r;
}

int qfs_file_store(const char *name, const u8 *data, u64 size)
{
    if (!qfs_mounted() || !name_valid(name))
        return -1;
    if (size > QFS_MAX_FILE_SIZE)
        return -1;
    if (size != 0 && !data)
        return -1;
    u64 flags = irq_save();
    struct qfs_entry *e = entry_find(name);
    if (!e) {
        irq_restore(flags);
        return -1;
    }
    if (size == 0) {
        struct qfs_entry old = *e;
        e->size = 0;
        e->start = 0;
        e->blocks = 0;
        int r = table_store();
        if (r != 0)
            *e = old;
        irq_restore(flags);
        return r;
    }

    u32 need = (u32)((size + QFS_BLOCK_SIZE - 1) / QFS_BLOCK_SIZE);
    u32 run = 0;
    bool found = false;
    for (u32 s = QFS_DATA_LBA; s + need <= qfs_total_blocks; s++) {
        if (run_free(s, need, e)) {
            run = s;
            found = true;
            break;
        }
    }
    if (!found) {
        irq_restore(flags);
        return -1;
    }

    u8 *buf = (u8 *)kmalloc((size_t)need * QFS_BLOCK_SIZE);
    if (!buf) {
        irq_restore(flags);
        return -1;
    }
    memset(buf, 0, (size_t)need * QFS_BLOCK_SIZE);
    memcpy(buf, data, (size_t)size);
    int r = blk_write(qfs_dev, run, need, buf);
    kfree(buf);
    if (r != 0) {
        irq_restore(flags);
        return -1;
    }
    u32 old_size = e->size;
    u32 old_start = e->start;
    u32 old_blocks = e->blocks;
    e->size = (u32)size;
    e->start = run;
    e->blocks = need;
    r = table_store();
    if (r != 0) {
        e->size = old_size;
        e->start = old_start;
        e->blocks = old_blocks;
    }
    irq_restore(flags);
    return r;
}

int qfs_file_remove(const char *name)
{
    if (!qfs_mounted())
        return -1;
    u64 flags = irq_save();
    struct qfs_entry *e = entry_find(name);
    if (!e) {
        irq_restore(flags);
        return -1;
    }
    struct qfs_entry old = *e;
    memset(e, 0, sizeof(*e));
    int r = table_store();
    if (r != 0)
        *e = old;
    irq_restore(flags);
    return r;
}

int qfs_file_rename(const char *old_name, const char *new_name)
{
    if (!qfs_mounted() || !name_valid(old_name) || !name_valid(new_name))
        return -1;
    u64 flags = irq_save();
    struct qfs_entry *e = entry_find(old_name);
    if (!e || entry_find(new_name)) {
        irq_restore(flags);
        return -1;
    }
    char old_name_buf[QFS_NAME_MAX];
    memset(old_name_buf, 0, sizeof(old_name_buf));
    strncpy(old_name_buf, e->name, QFS_NAME_MAX - 1);
    memset(e->name, 0, sizeof(e->name));
    strncpy(e->name, new_name, QFS_NAME_MAX - 1);
    int r = table_store();
    if (r != 0) {
        memset(e->name, 0, sizeof(e->name));
        strncpy(e->name, old_name_buf, QFS_NAME_MAX - 1);
    }
    irq_restore(flags);
    return r;
}

static bool fs_load(struct blockdev *dev)
{
    u8 sb_raw[QFS_BLOCK_SIZE];
    if (blk_read(dev, 0, 1, sb_raw) != 0)
        return false;
    u32 total = 0;
    if (!super_valid(sb_raw, dev, &total))
        return false;

    u8 *table = (u8 *)kmalloc(QFS_ENTRY_COUNT * QFS_ENTRY_BYTES);
    if (!table)
        return false;
    if (blk_read(dev, QFS_TABLE_LBA, QFS_TABLE_SECTORS, table) != 0) {
        kfree(table);
        return false;
    }

    qfs_table = table;
    qfs_total_blocks = total;
    qfs_dev = dev;

    struct vfs_node *dir = vfs_ensure_dir("/disk", VFS_BACKEND_QFS);
    if (!dir)
        goto fail;

    struct qfs_entry *es = entries();
    for (u32 i = 0; i < QFS_ENTRY_COUNT; i++) {
        struct qfs_entry *e = &es[i];
        if (!e->used)
            continue;
        /* Validate each active entry before trusting it. */
        if (e->name[0] == '\0' || e->name[QFS_NAME_MAX - 1] != '\0')
            goto fail;
        bool bad = false;
        for (u32 k = 0; k < QFS_NAME_MAX && e->name[k]; k++) {
            if (e->name[k] == '/')
                bad = true;
        }
        if (bad || e->size > QFS_MAX_FILE_SIZE || e->used != 1)
            goto fail;
        u32 need = (e->size + QFS_BLOCK_SIZE - 1) / QFS_BLOCK_SIZE;
        if (e->blocks != need)
            goto fail;
        if (need > 0) {
            if (e->start < QFS_DATA_LBA || e->start > total ||
                need > total - e->start)
                goto fail;
        }

        u8 *data = NULL;
        if (e->size > 0) {
            /* blk_read transfers whole 512-byte sectors, so use a sector-
             * aligned buffer; the VFS keeps only the file's bytes. */
            data = (u8 *)kmalloc((size_t)need * QFS_BLOCK_SIZE);
            if (!data)
                goto fail;
            if (blk_read(dev, e->start, need, data) != 0) {
                kfree(data);
                goto fail;
            }
        }
        struct vfs_node *n = vfs_add_file(dir, e->name, data, e->size,
                                          VFS_BACKEND_QFS);
        if (data)
            kfree(data);
        if (!n)
            goto fail;
        n->mode = e->mode ? (u16)(e->mode & 07777) : 0644;
        n->uid = e->uid;
        n->gid = e->gid;
    }

    kprintf("[ ok ] qfs: mounted %s at /disk (%u files, %llu KiB free)\n",
            dev->name, qfs_file_count(), qfs_free_bytes() / 1024);
    return true;

fail:
    qfs_dev = NULL;
    qfs_table = NULL;
    qfs_total_blocks = 0;
    kfree(table);
    return false;
}

bool qfs_mount_dev(struct blockdev *dev)
{
    if (!dev || dev->sector_size != QFS_BLOCK_SIZE)
        return false;
    if (qfs_mounted())
        return false;
    return fs_load(dev);
}

bool qfs_init(void)
{
    for (int i = 0; i < blk_device_count(); i++) {
        struct blockdev *d = blk_get(i);
        if (!d || d->sector_size != QFS_BLOCK_SIZE)
            continue;
        if (d->sector_count < QFS_DATA_LBA + 16)
            continue;
        if (strcmp(d->name, "ram0") == 0)
            continue;
        u8 sb[QFS_BLOCK_SIZE];
        if (blk_read(d, 0, 1, sb) != 0)
            continue;
        if (memcmp(sb, QFS_MAGIC, 4) != 0)
            continue;
        if (qfs_mount_dev(d))
            return true;
    }
    kprintf("[blk] qfs: no QFS1 filesystem found (attach a formatted disk as ata1)\n");
    return false;
}

int qfs_mkfs(struct blockdev *dev)
{
    if (!dev || dev->sector_size != QFS_BLOCK_SIZE)
        return -1;
    if (dev->sector_count < QFS_DATA_LBA + 16)
        return -1;

    u8 *sb_raw = (u8 *)kzalloc(QFS_BLOCK_SIZE);
    u8 *table = (u8 *)kzalloc(QFS_ENTRY_COUNT * QFS_ENTRY_BYTES);
    if (!sb_raw || !table) {
        if (sb_raw)
            kfree(sb_raw);
        if (table)
            kfree(table);
        return -1;
    }
    struct qfs_super sb;
    memset(&sb, 0, sizeof(sb));
    memcpy(sb.magic, QFS_MAGIC, 4);
    sb.version = QFS_VERSION;
    sb.block_size = QFS_BLOCK_SIZE;
    sb.total_blocks = (u32)dev->sector_count;
    sb.table_lba = QFS_TABLE_LBA;
    sb.table_entries = QFS_ENTRY_COUNT;
    sb.data_lba = QFS_DATA_LBA;
    sb.flags = 0;
    memcpy(sb_raw, &sb, sizeof(sb));

    int r = blk_write(dev, 0, 1, sb_raw);
    if (r == 0)
        r = blk_write(dev, QFS_TABLE_LBA, QFS_TABLE_SECTORS, table);
    kfree(sb_raw);
    kfree(table);
    return r;
}
