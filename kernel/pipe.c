/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Anonymous pipes (M2 slice: pipes and redirection).
 *
 * The pipe table lives in the kernel; per-process file tables hold pointers
 * to it (struct qk_file.pipe) and reference counts on each end.  Blocking is
 * cooperative: readers and writers yield the CPU while waiting for the peer.
 */
#include "pipe.h"
#include "io.h"
#include "sched.h"
#include "string.h"
#include <qiming/syscall.h>

static struct qk_pipe pipes[PIPE_MAX];

struct qk_pipe *pipe_create(void)
{
    u64 flags = irq_save();
    for (int i = 0; i < PIPE_MAX; i++) {
        if (!pipes[i].used) {
            memset(&pipes[i], 0, sizeof(pipes[i]));
            pipes[i].used = 1;
            irq_restore(flags);
            return &pipes[i];
        }
    }
    irq_restore(flags);
    return NULL;
}

void pipe_retain_read(struct qk_pipe *p)
{
    if (!p)
        return;
    u64 flags = irq_save();
    p->readers++;
    irq_restore(flags);
}

void pipe_retain_write(struct qk_pipe *p)
{
    if (!p)
        return;
    u64 flags = irq_save();
    p->writers++;
    irq_restore(flags);
}

static void pipe_maybe_free(struct qk_pipe *p)
{
    if (p->readers <= 0 && p->writers <= 0) {
        p->used = 0;
        p->head = 0;
        p->tail = 0;
        p->count = 0;
    }
}

void pipe_release_read(struct qk_pipe *p)
{
    if (!p)
        return;
    u64 flags = irq_save();
    if (p->readers > 0)
        p->readers--;
    pipe_maybe_free(p);
    irq_restore(flags);
}

void pipe_release_write(struct qk_pipe *p)
{
    if (!p)
        return;
    u64 flags = irq_save();
    if (p->writers > 0)
        p->writers--;
    pipe_maybe_free(p);
    irq_restore(flags);
}

i64 pipe_read_buf(struct qk_pipe *p, void *dst, size_t len)
{
    if (!p || len == 0)
        return 0;
    u8 *out = (u8 *)dst;
    for (;;) {
        u64 flags = irq_save();
        if (p->count > 0) {
            size_t n = (size_t)(p->count < len ? p->count : len);
            size_t first = PIPE_BUF_SIZE - p->head;
            if (first > n)
                first = n;
            memcpy(out, p->buf + p->head, first);
            if (n > first)
                memcpy(out + first, p->buf, n - first);
            p->head = (u32)((p->head + n) % PIPE_BUF_SIZE);
            p->count -= (u32)n;
            irq_restore(flags);
            return (i64)n;
        }
        int writers = p->writers;
        irq_restore(flags);
        if (writers <= 0)
            return 0; /* no writer left: end of file */
        sched_yield();
    }
}

i64 pipe_write_buf(struct qk_pipe *p, const void *src, size_t len)
{
    if (!p || len == 0)
        return 0;
    const u8 *in = (const u8 *)src;
    for (;;) {
        u64 flags = irq_save();
        if (p->readers <= 0) {
            irq_restore(flags);
            return -QK_EPIPE;
        }
        u32 space = PIPE_BUF_SIZE - p->count;
        if (space > 0) {
            size_t n = (size_t)(space < len ? space : len);
            size_t first = PIPE_BUF_SIZE - p->tail;
            if (first > n)
                first = n;
            memcpy(p->buf + p->tail, in, first);
            if (n > first)
                memcpy(p->buf, in + first, n - first);
            p->tail = (u32)((p->tail + n) % PIPE_BUF_SIZE);
            p->count += (u32)n;
            irq_restore(flags);
            return (i64)n;
        }
        irq_restore(flags);
        sched_yield();
    }
}
