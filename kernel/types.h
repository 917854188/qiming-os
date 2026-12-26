/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_TYPES_H
#define QK_TYPES_H

typedef unsigned char u8;
typedef signed char i8;
typedef unsigned short u16;
typedef short i16;
typedef unsigned int u32;
typedef int i32;
typedef unsigned long long u64;
typedef long long i64;
typedef u64 size_t;
typedef i64 ssize_t;
typedef u64 uintptr_t;
typedef i64 intptr_t;

#ifndef NULL
#define NULL ((void *)0)
#endif

typedef int bool;
#define true 1
#define false 0

#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))
#define ALIGN_UP(x, a) (((x) + ((a) - 1)) & ~((u64)(a) - 1))
#define ALIGN_DOWN(x, a) ((x) & ~((u64)(a) - 1))
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))

#define PAGE_SIZE 4096ULL

#endif /* QK_TYPES_H */
