/* SPDX-License-Identifier: GPL-2.0-only */
#include "kheap.h"
#include "layout.h"
#include "io.h"
#include "pmm.h"
#include "panic.h"
#include "printf.h"
#include "string.h"

/*
 * Kernel heap: a 2 MiB contiguous region obtained from the PMM, carved up
 * with a first-fit allocator. Every allocation is preceded by a 32-byte
 * header; freed neighbours are coalesced.
 */
#define KHEAP_SIZE (2ULL * 1024 * 1024)
#define KHEAP_MAGIC 0x51484B50u /* "QHKP" */

typedef struct kblock {
    u64 size;            /* payload size in bytes */
    u64 magic;
    struct kblock *next;
    u32 free;
    u32 pad;
} kblock_t;

static u64 heap_phys;
static u8 *heap_base;
static kblock_t *heap_head;
static u64 heap_bytes_allocated;
static u64 block_count;

static inline kblock_t *block_of(void *ptr)
{
    return (kblock_t *)((u8 *)ptr - sizeof(kblock_t));
}

void kheap_init(void)
{
    heap_phys = pmm_alloc_frames(KHEAP_SIZE / PAGE_SIZE);
    if (!heap_phys)
        panic("kheap: cannot allocate %u bytes of physical memory", (u32)KHEAP_SIZE);

    heap_base = (u8 *)phys_to_virt(heap_phys);
    heap_head = (kblock_t *)heap_base;
    heap_head->size = KHEAP_SIZE - sizeof(kblock_t);
    heap_head->magic = KHEAP_MAGIC;
    heap_head->next = NULL;
    heap_head->free = 1;
    heap_head->pad = 0;
    heap_bytes_allocated = 0;
    block_count = 1;
}

static kblock_t *split_block(kblock_t *b, size_t need)
{
    /* Split only if the remainder can hold a header plus a useful payload. */
    if (b->size < need + sizeof(kblock_t) + 16)
        return b;

    kblock_t *rest = (kblock_t *)((u8 *)(b + 1) + need);
    rest->size = b->size - need - sizeof(kblock_t);
    rest->magic = KHEAP_MAGIC;
    rest->next = b->next;
    rest->free = 1;
    rest->pad = 0;

    b->size = need;
    b->next = rest;
    block_count++;
    return b;
}

void *kmalloc(size_t size)
{
    if (size == 0)
        size = 1;
    size = ALIGN_UP(size, 16);
    if (size > KHEAP_SIZE - sizeof(kblock_t))
        return NULL;

    u64 flags = irq_save();

    kblock_t *b = heap_head;
    for (u32 guard = 0; b && guard < 262144; guard++, b = b->next) {
        if (b->magic != KHEAP_MAGIC) {
            kprintf("[kheap] corruption: bad magic at %p\n", (void *)b);
            irq_restore(flags);
            return NULL;
        }
        if (b->free && b->size >= size) {
            b = split_block(b, size);
            b->free = 0;
            heap_bytes_allocated += b->size;
            irq_restore(flags);
            return (void *)(b + 1);
        }
    }

    irq_restore(flags);
    return NULL;
}

void *kzalloc(size_t size)
{
    void *p = kmalloc(size);
    if (p) {
        /* Re-read the rounded size from the header. */
        memset(p, 0, block_of(p)->size);
    }
    return p;
}

void kfree(void *ptr)
{
    if (!ptr)
        return;

    /* Reject pointers outside the heap before walking the block list. */
    if ((u8 *)ptr < heap_base + sizeof(kblock_t) ||
        (u8 *)ptr >= heap_base + KHEAP_SIZE) {
        kprintf("[kheap] warning: kfree(%p) outside heap\n", ptr);
        return;
    }

    u64 flags = irq_save();

    kblock_t *b = heap_head;
    kblock_t *found = NULL;
    for (u32 guard = 0; b && guard < 262144; guard++, b = b->next) {
        if (b->magic != KHEAP_MAGIC) {
            irq_restore(flags);
            kprintf("[kheap] warning: corrupt heap at %p during kfree\n", (void *)b);
            return;
        }
        if ((u8 *)b + sizeof(kblock_t) == (u8 *)ptr) {
            found = b;
            break;
        }
    }

    if (!found || found->free) {
        irq_restore(flags);
        kprintf("[kheap] warning: invalid kfree(%p)%s\n", ptr,
                found ? " (double free)" : "");
        return;
    }

    found->free = 1;
    heap_bytes_allocated -= found->size;
    /* Poison the payload so stale pointers become visible in tests. */
    memset((u8 *)found + sizeof(kblock_t), 0xDD, found->size);

    /* Forward coalesce. */
    if (found->next && found->next->free) {
        kblock_t *n = found->next;
        found->size += sizeof(kblock_t) + n->size;
        found->next = n->next;
        n->magic = 0;
        block_count--;
    }

    /* Backward coalesce: scan from the head for the block just before us. */
    kblock_t *prev = NULL;
    for (kblock_t *it = heap_head; it && it != found; it = it->next)
        prev = it;
    if (prev && prev->free) {
        prev->size += sizeof(kblock_t) + found->size;
        prev->next = found->next;
        found->magic = 0;
        block_count--;
    }

    irq_restore(flags);
}

void kheap_stats(u64 *allocated, u64 *free_bytes)
{
    if (allocated)
        *allocated = heap_bytes_allocated;
    if (free_bytes)
        *free_bytes = (KHEAP_SIZE - sizeof(kblock_t)) - heap_bytes_allocated;
}

u64 kheap_size(void)
{
    return KHEAP_SIZE;
}

u64 kheap_largest_free(void)
{
    u64 flags = irq_save();
    u64 best = 0;
    kblock_t *b = heap_head;
    for (u32 guard = 0; b && guard < 262144; guard++, b = b->next) {
        if (b->magic != KHEAP_MAGIC)
            break;
        if (b->free && b->size > best)
            best = b->size;
    }
    irq_restore(flags);
    return best;
}

u64 kheap_block_count(void)
{
    return block_count;
}

bool kheap_validate(void)
{
    u64 flags = irq_save();
    u64 used = 0;
    u64 counted = 0;
    u64 bytes = 0;
    bool prev_free = false;
    bool ok = true;

    for (kblock_t *b = heap_head; b; b = b->next) {
        if (b->magic != KHEAP_MAGIC) {
            ok = false;
            break;
        }
        counted++;
        if (counted > 262144) { /* cycle guard */
            ok = false;
            break;
        }
        u64 total = sizeof(kblock_t) + b->size;
        if (total > KHEAP_SIZE || bytes + total > KHEAP_SIZE) {
            ok = false;
            break;
        }
        bytes += total;
        if (b->free) {
            if (prev_free)
                ok = false; /* adjacent free blocks must have been coalesced */
        } else {
            used += b->size;
        }
        prev_free = b->free;
    }

    ok = ok && bytes == KHEAP_SIZE && counted == block_count &&
         used == heap_bytes_allocated;
    irq_restore(flags);
    return ok;
}
