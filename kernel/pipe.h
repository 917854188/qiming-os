/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_PIPE_H
#define QK_PIPE_H

#include "types.h"

#define PIPE_BUF_SIZE 4096
#define PIPE_MAX      16

/* A pipe is a shared kernel ring buffer with separate reader and writer
 * counts.  Reader ends hold a reference (readers++), writer ends hold a
 * reference (writers++); when both counts drop to zero the slot is freed. */
struct qk_pipe {
    u8 buf[PIPE_BUF_SIZE];
    u32 head;
    u32 tail;
    u32 count;
    int readers;
    int writers;
    int used;
};

/* Allocate an empty pipe (readers = writers = 0) or NULL if the table is
 * full. */
struct qk_pipe *pipe_create(void);

void pipe_retain_read(struct qk_pipe *p);
void pipe_retain_write(struct qk_pipe *p);
void pipe_release_read(struct qk_pipe *p);
void pipe_release_write(struct qk_pipe *p);

/* Blocking read/write on the ring buffer.  pipe_read_buf returns the number
 * of bytes read (0 on EOF, when no writer is left) and never sleeps with
 * interrupts disabled.  pipe_write_buf returns the number of bytes written
 * (possibly fewer than requested when the buffer fills) or -QK_EPIPE when
 * all reader ends have been closed. */
i64 pipe_read_buf(struct qk_pipe *p, void *dst, size_t len);
i64 pipe_write_buf(struct qk_pipe *p, const void *src, size_t len);

#endif /* QK_PIPE_H */
