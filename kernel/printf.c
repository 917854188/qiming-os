/* SPDX-License-Identifier: GPL-2.0-only */
#include "printf.h"
#include "console.h"
#include "string.h"

/*
 * Minimal printf: %d %i %u %x %X %p %s %c %% with '-', '0', width and
 * l/ll/z length modifiers. Enough for kernel logging and shell output.
 */

static void out_char(char *buf, size_t n, size_t *pos, char c)
{
    if (n > 0 && *pos + 1 < n)
        buf[*pos] = c;
    (*pos)++;
}

static void out_repeat(char *buf, size_t n, size_t *pos, char c, int count)
{
    while (count-- > 0)
        out_char(buf, n, pos, c);
}

static void out_unsigned(char *buf, size_t n, size_t *pos, u64 value,
                         unsigned base, int upper, int neg, int width,
                         int zero_pad, int left)
{
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    char tmp[32];
    int len = 0;

    if (value == 0)
        tmp[len++] = '0';
    while (value) {
        tmp[len++] = digits[value % base];
        value /= base;
    }

    int total = len + (neg ? 1 : 0);
    int pad = width > total ? width - total : 0;

    if (!left && !zero_pad)
        out_repeat(buf, n, pos, ' ', pad);
    if (neg)
        out_char(buf, n, pos, '-');
    if (!left && zero_pad)
        out_repeat(buf, n, pos, '0', pad);
    for (int i = len - 1; i >= 0; i--)
        out_char(buf, n, pos, tmp[i]);
    if (left)
        out_repeat(buf, n, pos, ' ', pad);
}

int kvsnprintf(char *buf, size_t n, const char *fmt, va_list ap)
{
    size_t pos = 0;

    for (; *fmt; fmt++) {
        if (*fmt != '%') {
            out_char(buf, n, &pos, *fmt);
            continue;
        }
        fmt++;

        int left = 0, zero_pad = 0, width = 0, is_long = 0;
        if (*fmt == '-') {
            left = 1;
            fmt++;
        }
        if (*fmt == '0') {
            zero_pad = 1;
            fmt++;
        }
        while (*fmt >= '0' && *fmt <= '9') {
            width = width * 10 + (*fmt - '0');
            fmt++;
        }
        if (*fmt == 'l') {
            is_long = 1;
            fmt++;
            if (*fmt == 'l') {
                is_long = 2;
                fmt++;
            }
        } else if (*fmt == 'z') {
            is_long = 1;
            fmt++;
        }

        switch (*fmt) {
        case 'd':
        case 'i': {
            i64 v = is_long ? va_arg(ap, i64) : (i64)va_arg(ap, i32);
            int neg = v < 0;
            u64 mag = neg ? (u64)(-(v + 1)) + 1 : (u64)v;
            out_unsigned(buf, n, &pos, mag, 10, 0, neg, width, zero_pad, left);
            break;
        }
        case 'u': {
            u64 v = is_long ? va_arg(ap, u64) : (u64)va_arg(ap, u32);
            out_unsigned(buf, n, &pos, v, 10, 0, 0, width, zero_pad, left);
            break;
        }
        case 'x':
        case 'X': {
            u64 v = is_long ? va_arg(ap, u64) : (u64)va_arg(ap, u32);
            out_unsigned(buf, n, &pos, v, 16, *fmt == 'X', 0, width, zero_pad, left);
            break;
        }
        case 'p': {
            u64 v = va_arg(ap, u64);
            out_char(buf, n, &pos, '0');
            out_char(buf, n, &pos, 'x');
            out_unsigned(buf, n, &pos, v, 16, 0, 0, 16, 1, 0);
            break;
        }
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s)
                s = "(null)";
            int len = (int)strlen(s);
            if (!left)
                out_repeat(buf, n, &pos, ' ', width - len);
            for (int i = 0; i < len; i++)
                out_char(buf, n, &pos, s[i]);
            if (left)
                out_repeat(buf, n, &pos, ' ', width - len);
            break;
        }
        case 'c': {
            char c = (char)va_arg(ap, int);
            out_char(buf, n, &pos, c);
            break;
        }
        case '%':
            out_char(buf, n, &pos, '%');
            break;
        case '\0':
            goto done;
        default:
            out_char(buf, n, &pos, '%');
            out_char(buf, n, &pos, *fmt);
            break;
        }
    }

done:
    if (n > 0)
        buf[pos < n ? pos : n - 1] = '\0';
    return (int)pos;
}

int ksnprintf(char *buf, size_t n, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = kvsnprintf(buf, n, fmt, ap);
    va_end(ap);
    return r;
}

int kprintf(const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int len = kvsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    console_write(buf);
    return len;
}
