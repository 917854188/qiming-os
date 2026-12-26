/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_NVME_H
#define QK_NVME_H

/* Probe the first NVMe controller (PCI class 01/08/02) and register its
 * first namespace as a 512-byte block device ("nvme0"). Polled, one command
 * at a time. */
void nvme_probe(void);

#endif /* QK_NVME_H */
