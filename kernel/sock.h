/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_SOCK_H
#define QK_SOCK_H

#include "types.h"

/*
 * Minimal BSD-style socket layer: UDP datagrams and a client-side TCP
 * stream (connect, stop-and-wait send, receive with FIN/EOF).  Sockets are
 * referenced from file descriptors; see kernel/sock.c for the protocol
 * details and include/uapi/qiming/syscall.h for the user-space ABI.
 */
struct qk_sock;
struct qk_file;

/* Allocate a fresh socket of the given type (QK_SOCK_STREAM or
 * QK_SOCK_DGRAM) with one reference, or NULL when the table is full. */
struct qk_sock *sock_alloc(int type);
void sock_retain(struct qk_sock *s);
void sock_release(struct qk_sock *s);

/* read()/write() on a socket file descriptor. */
i64 sock_read_user(struct qk_sock *s, u64 ubuf, u64 len);
i64 sock_write_user(struct qk_sock *s, u64 ubuf, u64 len);

/* Number of bytes available without blocking (diagnostics / fstat). */
u32 sock_pending(const struct qk_sock *s);

/* System call implementations (qiming/syscall.h numbers 34..41). */
i64 sock_sys_socket(u64 domain, u64 type, u64 proto);
i64 sock_sys_bind(u64 fd, u64 uaddr, u64 alen);
i64 sock_sys_connect(u64 fd, u64 uaddr, u64 alen);
i64 sock_sys_sendto(u64 fd, u64 ubuf, u64 len, u64 flags, u64 uaddr, u64 alen);
i64 sock_sys_recvfrom(u64 fd, u64 ubuf, u64 len, u64 flags, u64 uaddr,
                      u64 ualen);
i64 sock_sys_listen(u64 fd, u64 backlog);
i64 sock_sys_accept(u64 fd, u64 uaddr, u64 ualen);

/* Called by kernel/net.c when an IPv4 UDP or TCP segment arrives.  Ports
 * and addresses are host-order integers. */
void sock_udp_input(u32 src_ip, u16 src_port, u16 dst_port, const u8 *data,
                    u16 len);
void sock_tcp_input(u32 src_ip, u16 src_port, u16 dst_port, u32 seq, u32 ack,
                    u8 flags, u16 window, const u8 *data, u16 len);

#endif /* QK_SOCK_H */
