/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Minimal ACPI support for power management.
 *
 * Finds the RSDP in the EBDA or the 0xE0000-0xFFFFF BIOS area, walks the
 * RSDT/XSDT to locate the FADT, reads the DSDT and scans its AML for the
 * _S5_ package (sleep type for soft power off), and exposes the FADT reset
 * register for reboot.  No AML interpreter is needed for either operation.
 */
#include "acpi.h"
#include "io.h"
#include "layout.h"
#include "printf.h"
#include "string.h"
#include "types.h"

struct acpi_state {
    int valid;
    int s5_found;
    u8 revision;
    u64 rsdp;
    u64 rsdt;
    u64 fadt;
    u64 dsdt;
    u32 pm1a_cnt;
    u32 pm1b_cnt;
    u32 slp_typa;
    u32 slp_typb;
    u64 reset_addr;
    u8 reset_space;
    u8 reset_value;
};

static struct acpi_state g_acpi;

static const u8 *phys_ptr(u64 pa)
{
    return (const u8 *)phys_to_virt(pa);
}

static u32 rd32(const u8 *p, u32 off)
{
    return (u32)p[off] | ((u32)p[off + 1] << 8) |
           ((u32)p[off + 2] << 16) | ((u32)p[off + 3] << 24);
}

static u64 rd64(const u8 *p, u32 off)
{
    return (u64)rd32(p, off) | ((u64)rd32(p, off + 4) << 32);
}

static int sum_ok(const u8 *p, u32 len)
{
    u8 sum = 0;
    for (u32 i = 0; i < len; i++)
        sum = (u8)(sum + p[i]);
    return sum == 0;
}

static u64 rsdp_scan(u64 start, u64 end)
{
    u64 a = (start + 15) & ~15ULL;
    for (; a + 20 <= end; a += 16) {
        const u8 *p = phys_ptr(a);
        if (memcmp(p, "RSD PTR ", 8) == 0 && sum_ok(p, 20))
            return a;
    }
    return 0;
}

static u64 rsdp_search(void)
{
    u64 ebda = ((u64)(*(volatile u16 *)phys_ptr(0x40EULL))) << 4;
    if (ebda >= 0x80000 && ebda + 1024 <= 0xA0000) {
        u64 found = rsdp_scan(ebda, ebda + 1024);
        if (found)
            return found;
    }
    return rsdp_scan(0xE0000, 0x100000);
}

static u64 rsdt_find(u8 rev, u64 rsdp, const char *sig)
{
    const u8 *rp = phys_ptr(rsdp);
    u64 rsdt = (u64)rd32(rp, 16);
    u64 xsdt = rev >= 2 ? rd64(rp, 24) : 0;

    if (xsdt) {
        const u8 *xt = phys_ptr(xsdt);
        u32 xlen = rd32(xt, 4);
        if (xlen >= 36 && xlen <= (1u << 20) && sum_ok(xt, xlen)) {
            g_acpi.rsdt = xsdt;
            u32 n = (xlen - 36) / 8;
            for (u32 i = 0; i < n; i++) {
                u64 t = rd64(xt, 36 + i * 8);
                if (!t)
                    continue;
                const u8 *tp = phys_ptr(t);
                if (memcmp(tp, sig, 4) == 0)
                    return t;
            }
        }
    }
    if (rsdt) {
        const u8 *rt = phys_ptr(rsdt);
        u32 len = rd32(rt, 4);
        if (len >= 36 && len <= (1u << 20) && sum_ok(rt, len)) {
            g_acpi.rsdt = rsdt;
            u32 n = (len - 36) / 4;
            for (u32 i = 0; i < n; i++) {
                u32 t = rd32(rt, 36 + i * 4);
                if (!t)
                    continue;
                const u8 *tp = phys_ptr((u64)t);
                if (memcmp(tp, sig, 4) == 0)
                    return (u64)t;
            }
        }
    }
    return 0;
}

/* Decode the first two integer elements of a DSDT _S5_ package. */
static int find_s5(const u8 *dsdt, u32 len, u32 *typa, u32 *typb)
{
    for (u32 i = 0; i + 5 <= len; i++) {
        if (!(dsdt[i] == '_' && dsdt[i + 1] == 'S' && dsdt[i + 2] == '5' &&
              dsdt[i + 3] == '_'))
            continue;
        u32 j = i + 4;
        if (j >= len || dsdt[j] != 0x12) /* PackageOp */
            continue;
        j++;
        if (j >= len)
            continue;
        u32 nbytes = dsdt[j] >> 6;
        j += 1 + nbytes;
        if (j >= len)
            continue;
        j++; /* NumElements */
        u32 vals[2] = {0, 0};
        int got = 0;
        while (got < 2 && j < len) {
            u8 op = dsdt[j];
            if (op == 0x00) {          /* ZeroOp */
                vals[got++] = 0;
                j += 1;
            } else if (op == 0x01) {   /* OneOp */
                vals[got++] = 1;
                j += 1;
            } else if (op == 0xFF) {   /* OnesOp */
                vals[got++] = 0xFFFFFFFFu;
                j += 1;
            } else if (op == 0x0A && j + 1 < len) { /* BytePrefix */
                vals[got++] = dsdt[j + 1];
                j += 2;
            } else if (op == 0x0B && j + 2 < len) { /* WordPrefix */
                vals[got++] = (u32)dsdt[j + 1] | ((u32)dsdt[j + 2] << 8);
                j += 3;
            } else if (op == 0x0C && j + 4 < len) { /* DWordPrefix */
                vals[got++] = rd32(dsdt, j + 1);
                j += 5;
            } else if (op == 0x0D && j + 8 < len) { /* QWordPrefix (low 32) */
                vals[got++] = rd32(dsdt, j + 1);
                j += 9;
            } else {
                break;
            }
        }
        if (got >= 2) {
            *typa = vals[0];
            *typb = vals[1];
            return 1;
        }
    }
    return 0;
}

void acpi_init(void)
{
    memset(&g_acpi, 0, sizeof(g_acpi));
    u64 rsdp = rsdp_search();
    if (!rsdp) {
        kprintf("[ ok ] acpi: no ACPI tables found\n");
        return;
    }
    const u8 *rp = phys_ptr(rsdp);
    g_acpi.rsdp = rsdp;
    g_acpi.revision = rp[15];

    u64 fadt = rsdt_find(g_acpi.revision, rsdp, "FACP");
    if (!fadt) {
        kprintf("[ ok ] acpi: RSDP 0x%08llx (rev %u), no FADT\n",
                rsdp, g_acpi.revision);
        return;
    }
    g_acpi.fadt = fadt;
    const u8 *fp = phys_ptr(fadt);
    u32 flen = rd32(fp, 4);
    if (flen < 116) {
        kprintf("[ ok ] acpi: FADT too small (%u bytes)\n", flen);
        return;
    }
    g_acpi.pm1a_cnt = rd32(fp, 64);
    g_acpi.pm1b_cnt = rd32(fp, 68);

    u64 dsdt = 0;
    if (flen >= 147)
        dsdt = rd64(fp, 139); /* X_DSDT */
    if (!dsdt)
        dsdt = rd32(fp, 40);  /* DSDT */
    if (dsdt) {
        const u8 *dp = phys_ptr(dsdt);
        u32 dlen = rd32(dp, 4);
        if (dlen >= 36 && dlen <= (1u << 20) && sum_ok(dp, dlen)) {
            g_acpi.dsdt = dsdt;
            g_acpi.s5_found = find_s5(dp, dlen, &g_acpi.slp_typa,
                                      &g_acpi.slp_typb);
        }
    }
    if (flen >= 129) {
        g_acpi.reset_space = fp[116];
        g_acpi.reset_addr = rd64(fp, 120);
        g_acpi.reset_value = fp[128];
    }
    g_acpi.valid = 1;

    kprintf("[ ok ] acpi: RSDP 0x%08llx (rev %u), RSDT 0x%08llx, "
            "FADT 0x%08llx, DSDT 0x%08llx\n",
            g_acpi.rsdp, g_acpi.revision, g_acpi.rsdt, g_acpi.fadt,
            g_acpi.dsdt);
    if (g_acpi.s5_found)
        kprintf("[ ok ] acpi: S5 SLP_TYP 0x%x/0x%x, PM1a_CNT 0x%04x, "
                "reset 0x%04x (value 0x%02x)\n",
                g_acpi.slp_typa, g_acpi.slp_typb, g_acpi.pm1a_cnt,
                (u32)g_acpi.reset_addr, (u32)g_acpi.reset_value);
    else
        kprintf("[ ok ] acpi: S5 sleep type not found\n");
}

void acpi_list(void)
{
    if (!g_acpi.valid) {
        kprintf("acpi: no ACPI tables found\n");
        return;
    }
    kprintf("acpi: RSDP 0x%08llx (rev %u)\n", g_acpi.rsdp, g_acpi.revision);
    kprintf("acpi: RSDT 0x%08llx\n", g_acpi.rsdt);
    kprintf("acpi: FADT 0x%08llx\n", g_acpi.fadt);
    kprintf("acpi: DSDT 0x%08llx\n", g_acpi.dsdt);
    if (g_acpi.s5_found)
        kprintf("acpi: S5 SLP_TYP 0x%x/0x%x\n",
                g_acpi.slp_typa, g_acpi.slp_typb);
    else
        kprintf("acpi: S5 sleep type not found\n");
    kprintf("acpi: PM1a_CNT 0x%04x PM1b_CNT 0x%04x\n",
            g_acpi.pm1a_cnt, g_acpi.pm1b_cnt);
    if (g_acpi.reset_addr)
        kprintf("acpi: reset register 0x%04x (space %u, value 0x%02x)\n",
                (u32)g_acpi.reset_addr, (u32)g_acpi.reset_space,
                (u32)g_acpi.reset_value);
    else
        kprintf("acpi: no reset register\n");
}

int acpi_poweroff(void)
{
    if (!g_acpi.valid || !g_acpi.s5_found || !g_acpi.pm1a_cnt)
        return -1;
    u16 val = (u16)(((g_acpi.slp_typa & 7) << 10) | (1u << 13));
    kprintf("acpi: powering off (S5 SLP_TYP 0x%x)\n", g_acpi.slp_typa);
    outw((u16)g_acpi.pm1a_cnt, val);
    if (g_acpi.pm1b_cnt)
        outw((u16)g_acpi.pm1b_cnt,
             (u16)(((g_acpi.slp_typb & 7) << 10) | (1u << 13)));
    for (int i = 0; i < 100000; i++)
        io_wait();
    cli();
    for (;;)
        hlt();
}

void acpi_reboot(void)
{
    kprintf("rebooting...\n");
    if (g_acpi.valid && g_acpi.reset_space == 1 && g_acpi.reset_addr &&
        g_acpi.reset_addr < 0x10000) {
        outb((u16)g_acpi.reset_addr, g_acpi.reset_value);
        for (int i = 0; i < 100000; i++)
            io_wait();
    }
    /* Fallback: pulse the CPU reset line through the 8042 keyboard
     * controller. */
    outb(0x64, 0xFE);
    cli();
    for (;;)
        hlt();
}
