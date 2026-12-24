/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_KHEAP_H
#define QK_KHEAP_H

#include "types.h"

void kheap_init(void);
void *kmalloc(size_t size);
void *kzalloc(size_t size);
void kfree(void *ptr);

/* Bytes currently handed to callers / bytes never yet used. */
void kheap_stats(u64 *allocated, u64 *free_bytes);
/* Total heap size and how many blocks currently exist. */
u64 kheap_size(void);
u64 kheap_block_count(void);
/* Usable payload size of the largest free block (0 if none). */
u64 kheap_largest_free(void);
/* Walk the whole heap and check block magic, sizes and coalescing invariants.
 * Returns true if the heap is consistent. */
bool kheap_validate(void);

#endif /* QK_KHEAP_H */
