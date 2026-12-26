/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Loadable kernel modules (M4 slice 3.4).
 *
 * A module is an ELF64 relocatable object (ET_REL, EM_X86_64) on the ramfs.
 * module_load() reads the file, lays its SHF_ALLOC sections out in the
 * kernel heap (PROGBITS copied, NOBITS zeroed), resolves undefined symbols
 * against a small exported-symbol table, applies the SHT_RELA relocations
 * (R_X86_64_64, PC32, PLT32, 32 and 32S) and calls the module's
 * `qiming_module_init`.  The module may also define `qiming_module_exit`,
 * which module_unload() calls before freeing the image.
 *
 * Because the kernel runs with 2 MiB executable mappings for the physmap
 * (no NX), heap memory holding the module's text is executable.
 */
#include "module.h"
#include "vfs.h"
#include "kheap.h"
#include "printf.h"
#include "string.h"
#include "shell.h"
#include "sched.h"
#include "types.h"
#include <qiming/syscall.h>

#define MODULE_NAME_MAX 32
#define MODULE_MAX_FILE (256 * 1024)
#define MODULE_MAX_SECTIONS 64
#define MODULE_MAX_IMAGE (512 * 1024)

struct module_entry {
    int used;
    char name[MODULE_NAME_MAX];
    u8 *base;
    void *alloc;
    u64 size;
    void (*exit_fn)(void);
};

static struct module_entry modules[MODULE_MAX];

/* ---- exported kernel symbols ------------------------------------------ */

struct ksym {
    const char *name;
    u64 addr;
};

static const struct ksym exported_symbols[] = {
    { "kprintf", (u64)(unsigned long)(void (*)(void))kprintf },
    { "kmalloc", (u64)(unsigned long)(void *(*)(u64))kmalloc },
    { "kfree", (u64)(unsigned long)(void (*)(void *))kfree },
    { "memset", (u64)(unsigned long)(void *(*)(void *, int, u64))memset },
    { "memcpy", (u64)(unsigned long)(void *(*)(void *, const void *, u64))memcpy },
    { "strcmp", (u64)(unsigned long)(int (*)(const char *, const char *))strcmp },
    { "shell_register_command",
      (u64)(unsigned long)(int (*)(const char *, void (*)(char *)))shell_register_command },
    { "shell_unregister_command",
      (u64)(unsigned long)(int (*)(const char *))shell_unregister_command },
    { "sched_sleep_ms",
      (u64)(unsigned long)(void (*)(u64))sched_sleep_ms },
};

u64 module_lookup_symbol(const char *name)
{
    if (!name)
        return 0;
    for (u64 i = 0; i < sizeof(exported_symbols) / sizeof(exported_symbols[0]); i++) {
        if (strcmp(exported_symbols[i].name, name) == 0)
            return exported_symbols[i].addr;
    }
    return 0;
}

/* ---- ELF64 relocatable definitions ------------------------------------- */

struct elf64_ehdr {
    u8 ident[16];
    u16 type;
    u16 machine;
    u32 version;
    u64 entry;
    u64 phoff;
    u64 shoff;
    u32 flags;
    u16 ehsize;
    u16 phentsize;
    u16 phnum;
    u16 shentsize;
    u16 shnum;
    u16 shstrndx;
};

struct elf64_shdr {
    u32 name;
    u32 type;
    u64 flags;
    u64 addr;
    u64 offset;
    u64 size;
    u32 link;
    u32 info;
    u64 addralign;
    u64 entsize;
};

struct elf64_sym {
    u32 name;
    u8 info;
    u8 other;
    u16 shndx;
    u64 value;
    u64 size;
};

struct elf64_rela {
    u64 offset;
    u64 info;
    i64 addend;
};

#define ET_REL 1
#define EM_X86_64 62
#define SHT_PROGBITS 1
#define SHT_SYMTAB 2
#define SHT_STRTAB 3
#define SHT_RELA 4
#define SHT_NOBITS 8
#define SHF_ALLOC 0x2
#define SHN_UNDEF 0
#define SHN_ABS 0xfff1

#define R_X86_64_NONE 0
#define R_X86_64_64 1
#define R_X86_64_PC32 2
#define R_X86_64_PLT32 4
#define R_X86_64_32 10
#define R_X86_64_32S 11

static u64 align_up(u64 v, u64 a)
{
    return (v + a - 1) & ~(a - 1);
}

/* Copy a NUL-terminated name out of the image's string table, bounded by
 * the table size.  Returns false if the offset or the NUL is out of range. */
static bool str_copy(char *dst, u64 cap, const u8 *strtab, u64 strtab_size,
                     u32 off)
{
    if (off >= strtab_size || cap == 0)
        return false;
    u64 n = 0;
    while (off + n < strtab_size && n + 1 < cap) {
        char c = (char)strtab[off + n];
        dst[n] = c;
        if (c == '\0')
            return true;
        n++;
    }
    return false;
}

/* Derive a module name from its path: basename without a trailing ".ko". */
static bool module_name_from_path(const char *path, char *name)
{
    const char *base = path;
    for (const char *p = path; *p; p++)
        if (*p == '/')
            base = p + 1;
    u64 len = strlen(base);
    if (len > 3 && strcmp(base + len - 3, ".ko") == 0)
        len -= 3;
    if (len == 0 || len >= MODULE_NAME_MAX)
        return false;
    for (u64 i = 0; i < len; i++)
        name[i] = base[i];
    name[len] = '\0';
    return true;
}

static const struct elf64_shdr *section_at(const u8 *image,
                                           const struct elf64_ehdr *eh, u32 i)
{
    return (const struct elf64_shdr *)(image + eh->shoff +
                                       (u64)i * eh->shentsize);
}

/* Find a defined symbol in the module's symbol table.  Returns its address
 * in the loaded image (base + section offset + st_value). */
static bool find_module_symbol(const u8 *image, const struct elf64_ehdr *eh,
                               const struct elf64_shdr *symtab_sh,
                               const char *wanted, u64 base,
                               const u64 *secoff, const u8 *sec_alloc,
                               u64 *out)
{
    if (symtab_sh->type != SHT_SYMTAB || symtab_sh->link >= eh->shnum)
        return false;
    const struct elf64_shdr *str_sh = section_at(image, eh, symtab_sh->link);
    if (str_sh->type != SHT_STRTAB)
        return false;
    const struct elf64_sym *syms =
        (const struct elf64_sym *)(image + symtab_sh->offset);
    u64 nsyms = symtab_sh->size / sizeof(struct elf64_sym);
    const u8 *strtab = image + str_sh->offset;
    char name[MODULE_NAME_MAX + 16];

    for (u64 i = 0; i < nsyms; i++) {
        const struct elf64_sym *sym = &syms[i];
        if (sym->shndx == SHN_UNDEF)
            continue;
        if (!str_copy(name, sizeof(name), strtab, str_sh->size, sym->name))
            continue;
        if (strcmp(name, wanted) != 0)
            continue;
        if (sym->shndx >= eh->shnum || !sec_alloc[sym->shndx])
            return false;
        *out = base + secoff[sym->shndx] + sym->value;
        return true;
    }
    return false;
}

/* ---- loader ------------------------------------------------------------ */

int module_load(const char *path)
{
    if (!path || !*path)
        return -QK_EINVAL;
    char name[MODULE_NAME_MAX];
    if (!module_name_from_path(path, name)) {
        kprintf("[module] %s: bad module path\n", path);
        return -QK_EINVAL;
    }
    int slot = -1;
    for (int i = 0; i < MODULE_MAX; i++) {
        if (modules[i].used && strcmp(modules[i].name, name) == 0) {
            kprintf("[module] %s: already loaded\n", name);
            return -QK_EEXIST;
        }
        if (!modules[i].used && slot < 0)
            slot = i;
    }
    if (slot < 0) {
        kprintf("[module] %s: too many modules loaded\n", name);
        return -QK_ENOSPC;
    }

    struct vfs_node *node = vfs_lookup(path);
    if (!node) {
        kprintf("[module] %s: no such file\n", path);
        return -QK_ENOENT;
    }
    if (node->type != VFS_TYPE_FILE) {
        kprintf("[module] %s: not a regular file\n", path);
        return -QK_EINVAL;
    }
    u64 fsize = 0;
    const u8 *image = vfs_file_data(node, &fsize);
    if (!image || fsize < sizeof(struct elf64_ehdr) || fsize > MODULE_MAX_FILE) {
        kprintf("[module] %s: empty or oversized module file\n", path);
        return -QK_EINVAL;
    }

    const struct elf64_ehdr *eh = (const struct elf64_ehdr *)image;
    if (eh->ident[0] != 0x7f || eh->ident[1] != 'E' || eh->ident[2] != 'L' ||
        eh->ident[3] != 'F' || eh->ident[4] != 2 || eh->ident[5] != 1) {
        kprintf("[module] %s: not an ELF64 little-endian object\n", path);
        return -QK_EINVAL;
    }
    if (eh->type != ET_REL || eh->machine != EM_X86_64) {
        kprintf("[module] %s: expected an x86-64 relocatable object (ET_REL)\n",
                path);
        return -QK_EINVAL;
    }
    if (eh->shoff == 0 || eh->shnum == 0 || eh->shnum > MODULE_MAX_SECTIONS ||
        eh->shentsize < sizeof(struct elf64_shdr) ||
        eh->shoff + (u64)eh->shnum * eh->shentsize > fsize) {
        kprintf("[module] %s: malformed section table\n", path);
        return -QK_EINVAL;
    }

    /* Pass 1: lay out the allocated sections. */
    u64 secoff[MODULE_MAX_SECTIONS];
    u8 sec_alloc[MODULE_MAX_SECTIONS];
    memset(secoff, 0, sizeof(secoff));
    memset(sec_alloc, 0, sizeof(sec_alloc));
    u64 total = 0;
    u64 max_align = 16;
    for (u32 i = 0; i < eh->shnum; i++) {
        const struct elf64_shdr *s = section_at(image, eh, i);
        if (!(s->flags & SHF_ALLOC))
            continue;
        if (s->type != SHT_PROGBITS && s->type != SHT_NOBITS)
            continue;
        u64 align = s->addralign ? s->addralign : 1;
        if (align > 4096 || s->size > MODULE_MAX_IMAGE) {
            kprintf("[module] %s: section %u too large or misaligned\n", path, i);
            return -QK_EINVAL;
        }
        if (align > max_align)
            max_align = align;
        total = align_up(total, align);
        secoff[i] = total;
        sec_alloc[i] = 1;
        total += s->size;
    }
    if (total == 0) {
        kprintf("[module] %s: no loadable sections\n", path);
        return -QK_EINVAL;
    }
    if (total > MODULE_MAX_IMAGE) {
        kprintf("[module] %s: module image too large\n", path);
        return -QK_ENOSPC;
    }
    void *alloc = kmalloc(total + max_align);
    if (!alloc) {
        kprintf("[module] %s: out of memory\n", path);
        return -QK_ENOMEM;
    }
    u64 base = align_up((u64)(unsigned long)alloc, max_align);

    /* Pass 2: copy PROGBITS sections and zero NOBITS. */
    for (u32 i = 0; i < eh->shnum; i++) {
        if (!sec_alloc[i])
            continue;
        const struct elf64_shdr *s = section_at(image, eh, i);
        if (s->type == SHT_NOBITS) {
            memset((void *)(unsigned long)(base + secoff[i]), 0, s->size);
        } else {
            if (s->offset + s->size > fsize) {
                kprintf("[module] %s: section %u out of file bounds\n", path, i);
                kfree(alloc);
                return -QK_EINVAL;
            }
            memcpy((void *)(unsigned long)(base + secoff[i]),
                   image + s->offset, s->size);
        }
    }

    /* Find the symbol table (first SHT_SYMTAB) for entry points. */
    const struct elf64_shdr *symtab_sh = 0;
    for (u32 i = 0; i < eh->shnum; i++) {
        const struct elf64_shdr *s = section_at(image, eh, i);
        if (s->type == SHT_SYMTAB) {
            if (s->offset + s->size > fsize || s->link >= eh->shnum) {
                kprintf("[module] %s: malformed symbol table\n", path);
                kfree(alloc);
                return -QK_EINVAL;
            }
            const struct elf64_shdr *str_sh =
                section_at(image, eh, s->link);
            if (str_sh->type != SHT_STRTAB ||
                str_sh->offset + str_sh->size > fsize) {
                kprintf("[module] %s: malformed string table\n", path);
                kfree(alloc);
                return -QK_EINVAL;
            }
            symtab_sh = s;
            break;
        }
    }
    if (!symtab_sh) {
        kprintf("[module] %s: no symbol table\n", path);
        kfree(alloc);
        return -QK_EINVAL;
    }

    /* Pass 3: apply RELA relocations to allocated sections. */
    for (u32 i = 0; i < eh->shnum; i++) {
        const struct elf64_shdr *rs = section_at(image, eh, i);
        if (rs->type != SHT_RELA)
            continue;
        u32 target = rs->info;
        if (target >= eh->shnum || !sec_alloc[target])
            continue;
        u32 symsec = rs->link;
        if (symsec >= eh->shnum) {
            kprintf("[module] %s: relocation without symbol table\n", path);
            kfree(alloc);
            return -QK_EINVAL;
        }
        const struct elf64_shdr *ss = section_at(image, eh, symsec);
        if (ss->type != SHT_SYMTAB || ss->offset + ss->size > fsize ||
            rs->offset + rs->size > fsize) {
            kprintf("[module] %s: malformed relocation section\n", path);
            kfree(alloc);
            return -QK_EINVAL;
        }
        if (ss->link >= eh->shnum) {
            kprintf("[module] %s: relocation symbol table has no strings\n",
                    path);
            kfree(alloc);
            return -QK_EINVAL;
        }
        const struct elf64_shdr *strs = section_at(image, eh, ss->link);
        if (strs->type != SHT_STRTAB || strs->offset + strs->size > fsize) {
            kprintf("[module] %s: malformed string table\n", path);
            kfree(alloc);
            return -QK_EINVAL;
        }
        const struct elf64_sym *syms =
            (const struct elf64_sym *)(image + ss->offset);
        u64 nsyms = ss->size / sizeof(struct elf64_sym);
        const u8 *strtab = image + strs->offset;
        const struct elf64_rela *relas =
            (const struct elf64_rela *)(image + rs->offset);
        u64 nrela = rs->size / sizeof(struct elf64_rela);
        const struct elf64_shdr *ts = section_at(image, eh, target);
        char sname[MODULE_NAME_MAX + 16];

        for (u64 r = 0; r < nrela; r++) {
            const struct elf64_rela *rl = &relas[r];
            u32 symidx = (u32)(rl->info >> 32);
            u32 rtype = (u32)(rl->info & 0xffffffffu);
            u64 saddr = 0;
            if (symidx != 0) {
                if (symidx >= nsyms) {
                    kprintf("[module] %s: bad symbol index %u\n", path, symidx);
                    kfree(alloc);
                    return -QK_EINVAL;
                }
                const struct elf64_sym *sym = &syms[symidx];
                if (!str_copy(sname, sizeof(sname), strtab, strs->size,
                              sym->name)) {
                    kprintf("[module] %s: bad symbol name offset\n", path);
                    kfree(alloc);
                    return -QK_EINVAL;
                }
                if (sym->shndx == SHN_UNDEF) {
                    saddr = module_lookup_symbol(sname);
                    if (!saddr) {
                        kprintf("[module] %s: unresolved symbol '%s'\n", name,
                                sname);
                        kfree(alloc);
                        return -QK_ENOENT;
                    }
                } else if (sym->shndx == SHN_ABS) {
                    saddr = sym->value;
                } else if (sym->shndx < eh->shnum && sec_alloc[sym->shndx]) {
                    saddr = base + secoff[sym->shndx] + sym->value;
                } else {
                    kprintf("[module] %s: symbol '%s' in an unloadable section\n",
                            name, sname);
                    kfree(alloc);
                    return -QK_EINVAL;
                }
            }
            u64 P = base + secoff[target] + rl->offset;
            i64 A = rl->addend;
            u64 width = (rtype == R_X86_64_64) ? 8 : 4;
            if (rtype != R_X86_64_NONE &&
                (rl->offset > ts->size || rl->offset + width > ts->size)) {
                kprintf("[module] %s: relocation outside section\n", path);
                kfree(alloc);
                return -QK_EINVAL;
            }
            switch (rtype) {
            case R_X86_64_NONE:
                break;
            case R_X86_64_64:
                *(u64 *)(unsigned long)P = saddr + (u64)A;
                break;
            case R_X86_64_PC32:
            case R_X86_64_PLT32:
                *(i32 *)(unsigned long)P = (i32)((i64)saddr + A - (i64)P);
                break;
            case R_X86_64_32:
                *(u32 *)(unsigned long)P = (u32)(saddr + (u64)A);
                break;
            case R_X86_64_32S:
                *(i32 *)(unsigned long)P = (i32)((i64)saddr + A);
                break;
            default:
                kprintf("[module] %s: unsupported relocation type %u\n", name,
                        rtype);
                kfree(alloc);
                return -QK_EINVAL;
            }
        }
    }

    /* Entry points. */
    u64 init_addr = 0;
    u64 exit_addr = 0;
    if (!find_module_symbol(image, eh, symtab_sh, "qiming_module_init", base,
                            secoff, sec_alloc, &init_addr)) {
        kprintf("[module] %s: missing qiming_module_init\n", path);
        kfree(alloc);
        return -QK_EINVAL;
    }
    bool has_exit = find_module_symbol(image, eh, symtab_sh,
                                       "qiming_module_exit", base, secoff,
                                       sec_alloc, &exit_addr);

    kprintf("[module] %s: loading ELF64 relocatable module (%llu bytes)\n",
            name, fsize);
    int (*init_fn)(void) = (int (*)(void))(unsigned long)init_addr;
    void (*exit_fn)(void) = has_exit
        ? (void (*)(void))(unsigned long)exit_addr : 0;
    int rc = init_fn();
    if (rc != 0) {
        kprintf("[module] %s: qiming_module_init returned %d\n", name, rc);
        if (exit_fn)
            exit_fn();
        kfree(alloc);
        return -QK_EIO;
    }

    struct module_entry *me = &modules[slot];
    memset(me, 0, sizeof(*me));
    me->used = 1;
    strcpy(me->name, name);
    me->base = (u8 *)(unsigned long)base;
    me->alloc = alloc;
    me->size = total;
    me->exit_fn = exit_fn;
    kprintf("[module] loaded %s (%llu bytes)\n", name, total);
    return 0;
}

int module_unload(const char *name)
{
    if (!name || !*name)
        return -QK_EINVAL;
    for (int i = 0; i < MODULE_MAX; i++) {
        struct module_entry *me = &modules[i];
        if (!me->used || strcmp(me->name, name) != 0)
            continue;
        if (me->exit_fn)
            me->exit_fn();
        void *alloc = me->alloc;
        memset(me, 0, sizeof(*me));
        kfree(alloc);
        kprintf("[module] unloaded %s\n", name);
        return 0;
    }
    kprintf("[module] %s: not loaded\n", name);
    return -QK_ENOENT;
}

int module_list(void)
{
    int count = 0;
    for (int i = 0; i < MODULE_MAX; i++)
        if (modules[i].used)
            count++;
    if (count == 0) {
        kprintf("no modules loaded\n");
        return 0;
    }
    kprintf("%d module%s loaded:\n", count, count == 1 ? "" : "s");
    for (int i = 0; i < MODULE_MAX; i++) {
        if (!modules[i].used)
            continue;
        kprintf("  %s  base=0x%llx  size=%llu bytes\n", modules[i].name,
                (u64)(unsigned long)modules[i].base, modules[i].size);
    }
    return count;
}
