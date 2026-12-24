/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_SPINLOCK_H
#define QK_SPINLOCK_H

#include "types.h"

/*
 * Minimal ticket-less spinlock for the single-CPU kernel and for future SMP
 * bring-up. Atomic builtins compile to lock-prefixed instructions on x86-64.
 *
 * Rules: a spinlock never sleeps; code holding one must not block. On a
 * uniprocessor, disable interrupts around a spinlock that can be taken from
 * interrupt context (irq_save/spin_lock/.../spin_unlock/irq_restore) to avoid
 * a same-CPU deadlock.
 */
typedef struct {
    volatile u32 locked;
} spinlock_t;

#define SPINLOCK_INIT { 0 }

static inline void cpu_relax(void)
{
    __asm__ volatile("pause" : : : "memory");
}

static inline void spin_lock(spinlock_t *l)
{
    while (__atomic_exchange_n(&l->locked, 1u, __ATOMIC_ACQUIRE)) {
        while (__atomic_load_n(&l->locked, __ATOMIC_RELAXED))
            cpu_relax();
    }
}

static inline bool spin_trylock(spinlock_t *l)
{
    return __atomic_exchange_n(&l->locked, 1u, __ATOMIC_ACQUIRE) == 0;
}

static inline void spin_unlock(spinlock_t *l)
{
    __atomic_store_n(&l->locked, 0u, __ATOMIC_RELEASE);
}

static inline bool spin_is_locked(const spinlock_t *l)
{
    return __atomic_load_n(&l->locked, __ATOMIC_RELAXED) != 0;
}

#endif /* QK_SPINLOCK_H */
