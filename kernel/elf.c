/* ELF64 loading, and the programs embedded in the kernel image. */
#include "kernel.h"

struct ehdr {
    u8 ident[16]; u16 type, machine; u32 version; u64 entry, phoff, shoff; u32 flags;
    u16 ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
};
struct phdr { u32 type, flags; u64 off, vaddr, paddr, filesz, memsz, align; };
#define PT_LOAD 1
#define EM_RISCV 243

/* The image is untrusted: every offset is checked before it is used. Segments must be
 * page-aligned, which user/user.ld guarantees, so no page ever needs two permissions. */
int elf_load(struct mm *mm, const u8 *img, u64 size, u64 *entry)
{
    const struct ehdr *eh = (const void *)img;
    if (size < sizeof *eh || memcmp(eh->ident, "\x7f" "ELF\2\1", 6) || eh->machine != EM_RISCV || eh->type != 2)
        return -ZJ_EINVAL;
    if (eh->phoff > size || eh->phnum * sizeof(struct phdr) > size - eh->phoff || (eh->phoff & 7)) return -ZJ_EINVAL;
    const struct phdr *ph = (const void *)(img + eh->phoff);
    u64 top = 0;
    for (int i = 0; i < eh->phnum; i++, ph++) {
        if (ph->type != PT_LOAD || !ph->memsz) continue;
        if (ph->filesz > ph->memsz || ph->off > size || ph->filesz > size - ph->off) return -ZJ_EINVAL;
        if ((ph->vaddr & (PGSIZE - 1)) || ph->vaddr >= USER_MMAP || ph->memsz > USER_MMAP - ph->vaddr) return -ZJ_EINVAL;
        u32 perm = (ph->flags & 4 ? PTE_R : 0) | (ph->flags & 2 ? PTE_R | PTE_W : 0) | (ph->flags & 1 ? PTE_X : 0);
        if ((perm & PTE_W) && (perm & PTE_X)) return -ZJ_EINVAL;        /* W^X for users too */
        u64 end = ALIGN_UP(ph->vaddr + ph->memsz, PGSIZE);
        int e = mm_add_vma(mm, ph->vaddr, end, perm, 0);
        if (e) return e;
        for (u64 off = 0; off < ph->filesz; off += PGSIZE) {            /* BSS is left to demand-zero */
            u8 *frame = page_zalloc(0);
            if (!frame) return -ZJ_ENOMEM;
            memcpy(frame, img + ph->off + off, MIN((u64)PGSIZE, ph->filesz - off));
            e = vm_map(mm->root, ph->vaddr + off, va2pa(frame), 0, PTE_U | PTE_A | PTE_D | perm);
            if (e) { page_free(frame, 0); return e; }
        }
        if (end > top) top = end;
    }
    if (!top || eh->entry >= top) return -ZJ_EINVAL;
    *entry = eh->entry;
    mm->brk_start = mm->brk = top;
    return mm_add_vma(mm, top, top, PTE_R | PTE_W, 0);                  /* the heap, empty for now */
}

/* ---------- embedded programs ----------
 * A table built by the Makefile. The file system comes first once a disk is mounted;
 * these remain for booting without one, which is every board with no virtio disk. */
struct initfile { const char *name; const u8 *start, *end; };
extern const struct initfile initfs[];

const void *initfs_find(const char *path, u64 *size)
{
    const char *base = path;
    for (const char *s = path; *s; s++) if (*s == '/') base = s + 1;
    for (const struct initfile *f = initfs; f->name; f++)
        if (!strcmp(f->name, base)) { *size = (u64)(f->end - f->start); return f->start; }
    return NULL;
}
void initfs_list(void)
{
    for (const struct initfile *f = initfs; f->name; f++) kprintf(" %s", f->name);
    kprintf("\n");
}
