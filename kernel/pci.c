/* SPDX-License-Identifier: GPL-2.0-only */
#include "pci.h"
#include "io.h"
#include "printf.h"
#include "string.h"

#define PCI_ADDR_PORT 0xCF8
#define PCI_DATA_PORT 0xCFC

static u32 pci_addr(u8 bus, u8 dev, u8 fn, u8 off)
{
    return 0x80000000u | ((u32)bus << 16) | ((u32)(dev & 0x1F) << 11) |
           ((u32)(fn & 7) << 8) | ((u32)(off & 0xFC));
}

u32 pci_read32(u8 bus, u8 dev, u8 fn, u8 off)
{
    outl(PCI_ADDR_PORT, pci_addr(bus, dev, fn, off));
    return inl(PCI_DATA_PORT);
}

void pci_write32(u8 bus, u8 dev, u8 fn, u8 off, u32 val)
{
    outl(PCI_ADDR_PORT, pci_addr(bus, dev, fn, off));
    outl(PCI_DATA_PORT, val);
}

u16 pci_read16(u8 bus, u8 dev, u8 fn, u8 off)
{
    u32 v = pci_read32(bus, dev, fn, off & 0xFC);
    return (u16)(v >> ((off & 2) * 8));
}

void pci_write16(u8 bus, u8 dev, u8 fn, u8 off, u16 val)
{
    u32 v = pci_read32(bus, dev, fn, off & 0xFC);
    u32 shift = (off & 2) * 8;
    v &= ~(0xFFFFu << shift);
    v |= (u32)val << shift;
    pci_write32(bus, dev, fn, off & 0xFC, v);
}

int pci_find(u16 vendor, u16 device, u8 *bus, u8 *dev, u8 *fn)
{
    for (u8 b = 0; b < 8; b++) {
        for (u8 d = 0; d < 32; d++) {
            for (u8 f = 0; f < 8; f++) {
                u32 id = pci_read32(b, d, f, 0);
                if (id == 0xFFFFFFFFu)
                    break;
                if ((u16)id == vendor && (u16)(id >> 16) == device) {
                    if (bus)
                        *bus = b;
                    if (dev)
                        *dev = d;
                    if (fn)
                        *fn = f;
                    return 0;
                }
                if (f == 0 && !(pci_read32(b, d, 0, 0x0C) & 0x00800000u))
                    break; /* not a multifunction device */
            }
        }
    }
    return -1;
}

int pci_find_class(u8 base_class, u8 subclass, u8 progif,
                   u8 *bus, u8 *dev, u8 *fn)
{
    for (u8 b = 0; b < 8; b++) {
        for (u8 d = 0; d < 32; d++) {
            for (u8 f = 0; f < 8; f++) {
                u32 id = pci_read32(b, d, f, 0);
                if (id == 0xFFFFFFFFu)
                    break;
                u32 cls = pci_read32(b, d, f, 0x08) >> 8;
                if (((cls >> 16) & 0xFFu) == base_class &&
                    ((cls >> 8) & 0xFFu) == subclass &&
                    (cls & 0xFFu) == progif) {
                    if (bus)
                        *bus = b;
                    if (dev)
                        *dev = d;
                    if (fn)
                        *fn = f;
                    return 0;
                }
                if (f == 0 && !(pci_read32(b, d, 0, 0x0C) & 0x00800000u))
                    break; /* not a multifunction device */
            }
        }
    }
    return -1;
}

const char *pci_class_name(u32 class_reg)
{
    u32 base = class_reg >> 24;
    switch (base) {
    case 0x00: return "unclassified";
    case 0x01: return "mass storage controller";
    case 0x02: return "Ethernet controller";
    case 0x03: return "display controller";
    case 0x04: return "multimedia controller";
    case 0x05: return "memory controller";
    case 0x06: return "bridge";
    case 0x07: return "communication controller";
    case 0x08: return "system peripheral";
    case 0x09: return "input device controller";
    case 0x0C: return "serial bus controller";
    default: return "PCI device";
    }
}

void pci_list(void)
{
    int found = 0;
    for (u8 b = 0; b < 8; b++) {
        for (u8 d = 0; d < 32; d++) {
            for (u8 f = 0; f < 8; f++) {
                u32 id = pci_read32(b, d, f, 0);
                if (id == 0xFFFFFFFFu)
                    break;
                u32 cls = pci_read32(b, d, f, 0x08);
                u32 bar0 = pci_read32(b, d, f, 0x10);
                kprintf("lspci: %02x:%02x.%u %04x:%04x class %06x %s bar0 0x%08x\n",
                        b, d, f, id & 0xFFFFu, id >> 16, cls >> 8,
                        pci_class_name(cls), bar0);
                found++;
                if (f == 0 && !(pci_read32(b, d, 0, 0x0C) & 0x00800000u))
                    break;
            }
        }
    }
    if (found == 0)
        kprintf("lspci: no PCI devices found\n");
}
