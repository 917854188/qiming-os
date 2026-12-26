/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_AHCI_H
#define QK_AHCI_H

/*
 * AHCI (SATA) host controller driver.
 *
 * Probes the first AHCI controller (PCI class 01/06/01) and registers every
 * attached disk as a 512-byte block device named "ahci0", "ahci1", ...  The
 * driver is polled and transfers one command at a time (up to 8 sectors per
 * command); 48-bit LBA addressing is used for all data commands.
 */
void ahci_probe(void);

#endif /* QK_AHCI_H */
