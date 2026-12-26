/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_ACPI_H
#define QK_ACPI_H

/* Minimal ACPI support: RSDP/RSDT/FADT/DSDT discovery, the DSDT _S5 sleep
 * type for power off, and the FADT reset register for reboot. */
void acpi_init(void);
void acpi_list(void);
int acpi_poweroff(void);
void acpi_reboot(void);

#endif /* QK_ACPI_H */
