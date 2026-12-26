/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_PCI_H
#define QK_PCI_H

#include "types.h"

/* PCI configuration space access through the legacy I/O ports 0xCF8/0xCFC. */
u32 pci_read32(u8 bus, u8 dev, u8 fn, u8 off);
void pci_write32(u8 bus, u8 dev, u8 fn, u8 off, u32 val);
u16 pci_read16(u8 bus, u8 dev, u8 fn, u8 off);
void pci_write16(u8 bus, u8 dev, u8 fn, u8 off, u16 val);

/* Find the first function with the given vendor/device id. Returns 0 on hit. */
int pci_find(u16 vendor, u16 device, u8 *bus, u8 *dev, u8 *fn);

/* Find the first function with the given class/subclass/prog-if. Returns 0 on hit. */
int pci_find_class(u8 base_class, u8 subclass, u8 progif,
                   u8 *bus, u8 *dev, u8 *fn);

/* Human-readable class name for the top byte of the class register. */
const char *pci_class_name(u32 class_reg);

/* Shell command: list every PCI function found on bus 0. */
void pci_list(void);

#endif /* QK_PCI_H */
