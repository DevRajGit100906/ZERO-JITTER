/* Sv39 page tables, the kernel's own address space, and user address spaces with
 * demand-zero memory, copy-on-write and superpages. */
#include "kernel.h"

#define VPN(va, level) (((va) >> (PGSHIFT + 9 * (level))) & 511)
#define LEVEL_SIZE(level) ((u64)PGSIZE << (9 * (level)))
#define USER_BITS (PTE_V | PTE_U | PTE_A | PTE_D)
#define KERN_BITS (PTE_V | PTE_G | PTE_A | PTE_D)       /* preset A and D: no Svade faults */
#define USTACK_SIZE (256 * 1024)

extern char _text_start[], _text_end[], _rodata_start[], _rodata_end[], _data_start[], _kernel_end[];

u64 kernel_satp, kernel_pa_offset, vm_faults_total;
static pte_t *kroot;

/* ---------- the boot page table ----------
 * Runs with paging off and the code executing at its physical address, so it must
 * only use PC-relative addressing (-mcmodel=medany guarantees it). */
static pte_t boot_root[512] __attribute__((aligned(PGSIZE)));
static pte_t boot_l1[512] __attribute__((aligned(PGSIZE)));

u64 early_map(u64 kpa)
{
    const u64 rwx = PTE_V | PTE_R | PTE_W | PTE_X | PTE_A | PTE_D;
    boot_root[VPN(kpa, 2)] = PA_PTE(ALIGN_DOWN(kpa, GIGAPAGE)) | rwx;       /* identity */
    for (u64 i = 0; i < DIRECT_GIGS; i++)
        boot_root[VPN(DIRECT_BASE, 2) + i] = PA_PTE(i * GIGAPAGE) | rwx;
    boot_root[VPN(KERNEL_BASE, 2)] = PA_PTE((u64)boot_l1) | PTE_V;
    for (u64 i = 0; i < 32; i++)                                            /* 64 MiB of image */
        boot_l1[i] = PA_PTE(kpa + i * MEGAPAGE) | rwx;
    return SATP_SV39 | ((u64)boot_root >> PGSHIFT);
}

/* ---------- walking and mapping ---------- */

/* Find the entry for va at *level, or the leaf above it if a superpage covers va;
 * *level becomes the level actually reached. NULL if a table is missing. */
pte_t *vm_walk(pte_t *pt, u64 va, int *level, bool alloc)
{
    for (int l = 2;; l--) {
        pte_t *pte = &pt[VPN(va, l)];
        if (l == *level || ((*pte & PTE_V) && PTE_LEAF(*pte))) { *level = l; return pte; }
        if (!(*pte & PTE_V)) {
            void *next = alloc ? page_zalloc(0) : NULL;
            if (!next) return NULL;
            wmb();                              /* the zeroes must be visible before the link */
            WRITE_ONCE(*pte, PA_PTE(va2pa(next)) | PTE_V);
        }
        pt = pa2va(PTE_PA(*pte));
    }
}

int vm_map(pte_t *root, u64 va, u64 pa, int level, u64 perm)
{
    int l = level;
    pte_t *pte = vm_walk(root, va, &l, true);
    if (!pte) return -ZJ_ENOMEM;
    if (*pte & PTE_V) return -ZJ_EEXIST;
    wmb();
    WRITE_ONCE(*pte, PA_PTE(pa) | perm | PTE_V);
    return 0;
}

/* Map a range with the largest pages its alignment allows, up to maxlevel. */
int vm_map_range(pte_t *root, u64 va, u64 pa, u64 len, u64 perm, int maxlevel)
{
    for (u64 end = va + len; va < end;) {
        int l = maxlevel;
        while (l && (((va | pa) & (LEVEL_SIZE(l) - 1)) || end - va < LEVEL_SIZE(l))) l--;
        int e = vm_map(root, va, pa, l, perm);
        if (e) return e;
        va += LEVEL_SIZE(l); pa += LEVEL_SIZE(l);
    }
    return 0;
}

/* Clear the entry and return what was there. The caller fences before reusing the frame. */
pte_t vm_unmap(pte_t *root, u64 va, int *level)
{
    *level = 0;
    pte_t *pte = vm_walk(root, va, level, false);
    if (!pte || !(*pte & PTE_V)) return 0;
    pte_t old = *pte;
    WRITE_ONCE(*pte, 0);
    return old;
}

/* ---------- the kernel's address space ---------- */
static void kmap(u64 va, u64 pa, u64 len, u64 perm, int maxlevel)
{
    int e = vm_map_range(kroot, va, pa, len, perm | KERN_BITS, maxlevel);
    if (e) panic("kernel map %lx -> %lx: error %d", va, pa, e);
}
static void kmap_mmio(u64 pa, u64 len)
{
    u64 base = ALIGN_DOWN(pa, PGSIZE), end = ALIGN_UP(pa + len, PGSIZE);
    for (; base < end; base += PGSIZE) {        /* devices can share a page: ignore repeats */
        int e = vm_map(kroot, base + DIRECT_BASE, base, 0, PTE_R | PTE_W | KERN_BITS);
        if (e && e != -ZJ_EEXIST) panic("mmio map %lx: error %d", base, e);
    }
}

pte_t *kernel_root(void) { return kroot; }

void kvm_init(void)
{
    u64 kpa = machine.kernel_pa, ram_end = machine.ram_base + machine.ram_size;
    u64 text = _text_end - _text_start, ro = _rodata_end - _text_start, all = _kernel_end - _text_start;
    kernel_pa_offset = KERNEL_BASE - kpa;
    kroot = page_zalloc(0);

    /* The image: nothing is ever both writable and executable. */
    kmap(KERNEL_BASE, kpa, text, PTE_R | PTE_X, 0);
    kmap(KERNEL_BASE + text, kpa + text, ro - text, PTE_R, 0);
    kmap(KERNEL_BASE + ro, kpa + ro, ALIGN_UP(all, PGSIZE) - ro, PTE_R | PTE_W, 0);

    /* The direct map covers the same frames again, so the image's read-only part must
     * be read-only here too or W^X has a back door. Firmware memory is left out. */
    kmap(DIRECT_BASE + kpa, kpa, ro, PTE_R, 2);
    kmap(DIRECT_BASE + kpa + ro, kpa + ro, ram_end - (kpa + ro), PTE_R | PTE_W, 2);

    if (machine.uart.base) kmap_mmio(machine.uart.base, PGSIZE);
    if (machine.plic.base) kmap_mmio(machine.plic.base, 0x400000);
    for (int i = 0; i < machine.nvirtio; i++) kmap_mmio(machine.virtio[i].base, 0x1000);

    /* One stack per thread slot plus one per hart, each above an unmapped guard. All
     * mapped now, so no hart ever caches a stale "not present" for one. */
    for (int i = 0; i < NPROC + NCPU; i++) {
        if (i >= NPROC + machine.ncpu) break;
        void *frames = page_alloc(KSTACK_SHIFT - PGSHIFT);
        if (!frames) panic("no memory for kernel stacks");
        kmap(KSTACK_BASE + (u64)i * KSTACK_SLOT + KSTACK_SIZE, va2pa(frames), KSTACK_SIZE, PTE_R | PTE_W, 0);
    }

    /* User tables copy the top 256 root entries, so every one the kernel will ever
     * need has to exist before the first process does. */
    int l = 1;
    if (!vm_walk(kroot, PAGER_BASE, &l, true)) panic("no memory for the pager window");

    kernel_satp = SATP_SV39 | (va2pa(kroot) >> PGSHIFT);
    csr_write(satp, kernel_satp);               /* the identity map is gone from here on */
    sfence_all();
}

static int count_wx(pte_t *pt, int level)
{
    int bad = 0;
    for (int i = 0; i < 512; i++) {
        if (!(pt[i] & PTE_V)) continue;
        if (!PTE_LEAF(pt[i])) { bad += count_wx(pa2va(PTE_PA(pt[i])), level - 1); continue; }
        u64 pa = PTE_PA(pt[i]), text_pa = machine.kernel_pa;
        if ((pt[i] & PTE_W) && (pt[i] & PTE_X)) bad++;
        if ((pt[i] & PTE_W) && pa < text_pa + (u64)(_rodata_end - _text_start) && pa + LEVEL_SIZE(level) > text_pa) bad++;
    }
    return bad;
}
int kvm_count_wx(void) { return count_wx(kroot, 2); }

/* ---------- TLB shootdown ---------- */

/* Flush va..va+len of mm here and on every other hart running it. The remote half is
 * an SBI call that interrupts those harts in machine mode: our tracer cannot see it
 * happen, so it is charged to them here. */
void tlb_shootdown(struct mm *mm, u64 va, u64 len)
{
    push_off();
    if (len > 64 * PGSIZE) sfence_user();
    else for (u64 a = va; a < va + len; a += PGSIZE) sfence_va(a);
    mb();                                       /* PTE writes before reading who is active */
    u32 others = __atomic_load_n(&mm->active, __ATOMIC_SEQ_CST) & ~(1u << mycpu()->id);
    u64 harts = 0;
    for (int i = 0; i < machine.ncpu; i++)
        if (others & (1u << i)) {
            harts |= 1UL << cpus[i].hartid;
            __atomic_fetch_add(&cpus[i].st.shootdowns, 1, __ATOMIC_RELAXED);
        }
    if (harts) sbi_remote_sfence(harts, va, len);
    pop_off();
}

/* ---------- user address spaces ---------- */
struct mm *mm_create(void)
{
    struct mm *mm = kzalloc(sizeof *mm);
    if (!mm) return NULL;
    spin_init(&mm->lock, "mm");
    mm->ref = 1;
    mm->mmap_next = USER_MMAP;
    mm->root = page_zalloc(0);
    if (!mm->root) { kfree(mm); return NULL; }
    memcpy(&mm->root[256], &kroot[256], 256 * sizeof(pte_t));   /* share the kernel half */
    return mm;
}

static void free_tables(pte_t *pt, int level, int top)
{
    for (int i = 0; i < top; i++) {
        if (!(pt[i] & PTE_V)) continue;
        if (PTE_LEAF(pt[i])) page_put(PTE_PA(pt[i]), 9 * level);
        else free_tables(pa2va(PTE_PA(pt[i])), level - 1, 512);
    }
    page_free(pt, 0);
}
static void mm_destroy(void *arg)
{
    struct mm *mm = arg;
    ASSERT(mm->active == 0);
    free_tables(mm->root, 2, 256);              /* never the shared kernel half */
    kfree(mm);
}
void mm_get(struct mm *mm) { __atomic_fetch_add(&mm->ref, 1, __ATOMIC_RELAXED); }
void mm_put(struct mm *mm)
{
    if (__atomic_fetch_sub(&mm->ref, 1, __ATOMIC_ACQ_REL) != 1) return;
    if (mycpu()->isolated) defer(mm_destroy, mm);               /* housekeeping is hart 0's job */
    else mm_destroy(mm);
}

static struct vma *find_vma(struct mm *mm, u64 va)
{
    for (int i = 0; i < mm->nvma; i++)
        if (va >= mm->vma[i].start && va < mm->vma[i].end) return &mm->vma[i];
    return NULL;
}

int mm_add_vma(struct mm *mm, u64 start, u64 end, u32 perm, u32 flags)
{
    if (mm->nvma == NVMA) return -ZJ_ENOMEM;
    if (start < USER_TEXT || end > USER_TOP || start > end) return -ZJ_EINVAL;
    for (int i = 0; i < mm->nvma; i++)
        if (start < mm->vma[i].end && end > mm->vma[i].start) return -ZJ_EEXIST;
    mm->vma[mm->nvma++] = (struct vma){ start, end, perm, flags };
    return 0;
}

/* Make one page usable for the given kind of access. Holds mm->lock. Every reason a
 * user access can fault and be fixed is in here:
 *   not mapped yet          -> a zeroed frame (demand zero)
 *   store to a shared page  -> a private copy (copy-on-write)
 *   A or D bit clear        -> set it (cores without hardware A/D updates)
 *   already fine            -> another thread fixed it first; just retry */
static int fault_one(struct mm *mm, u64 va, u64 need)
{
    struct vma *v = find_vma(mm, va);
    if (!v || !(v->perm & need)) return -ZJ_EFAULT;
    int level = 0;
    pte_t *pte = vm_walk(mm->root, va, &level, false);

    if (pte && (*pte & PTE_V)) {
        if (need == PTE_W && (*pte & PTE_COW)) {
            u64 old = PTE_PA(*pte), bits = (*pte & 0x3ff & ~PTE_COW) | PTE_W | PTE_D | PTE_A;
            if (READ_ONCE(pa2page(old)->ref) == 1) {            /* the other side has gone */
                WRITE_ONCE(*pte, PA_PTE(old) | bits);
                sfence_va(va);
                return 0;
            }
            void *copy = page_alloc(9 * level);
            if (!copy) return -ZJ_ENOMEM;
            memcpy(copy, pa2va(old), LEVEL_SIZE(level));
            WRITE_ONCE(*pte, PA_PTE(va2pa(copy)) | bits);
            /* Sibling threads may still read the old frame: flush them before letting go. */
            tlb_shootdown(mm, ALIGN_DOWN(va, LEVEL_SIZE(level)), LEVEL_SIZE(level));
            page_put(old, 9 * level);
            return 0;
        }
        if (!(*pte & need)) return -ZJ_EFAULT;
        WRITE_ONCE(*pte, *pte | PTE_A | (need == PTE_W ? PTE_D : 0));
        sfence_va(va);
        return 0;
    }

    level = v->flags & VMA_HUGE ? 1 : 0;
    void *frame = page_zalloc(9 * level);
    if (!frame) return -ZJ_ENOMEM;
    int e = vm_map(mm->root, ALIGN_DOWN(va, LEVEL_SIZE(level)), va2pa(frame), level,
                   USER_BITS | v->perm | (v->flags & VMA_SHARED ? PTE_SHARED : 0));
    if (e) { page_free(frame, 9 * level); return e; }
    sfence_va(va);                              /* cores may cache "not present" too */
    return 0;
}

int vm_fault(struct mm *mm, u64 va, u64 cause)
{
    if (va >= USER_TOP) return -ZJ_EFAULT;
    spin_lock(&mm->lock);
    mm->faults++;
    int e = fault_one(mm, va, cause == EXC_STORE_PF ? PTE_W : cause == EXC_INSN_PF ? PTE_X : PTE_R);
    spin_unlock(&mm->lock);
    __atomic_fetch_add(&vm_faults_total, 1, __ATOMIC_RELAXED);
    return e;
}

/* Fault a range in ahead of time, one page per lock hold so interrupts still land. */
int mm_populate(struct mm *mm, u64 start, u64 end)
{
    for (u64 va = ALIGN_DOWN(start, PGSIZE); va < end;) {
        spin_lock(&mm->lock);
        struct vma *v = find_vma(mm, va);
        int e = v ? fault_one(mm, va, v->perm & PTE_W ? PTE_W : PTE_R) : -ZJ_EFAULT;
        u64 step = v && (v->flags & VMA_HUGE) ? MEGAPAGE : PGSIZE;
        spin_unlock(&mm->lock);
        if (e) return e;
        va = ALIGN_DOWN(va, step) + step;
    }
    return 0;
}

/* Pre-fault and lock down. From here the space takes no faults and, because every
 * unmap is refused, can never be the target of a shootdown. */
int mm_pin(struct mm *mm, u64 start, u64 len)
{
    int e = 0;
    if (start) e = mm_populate(mm, start, start + len);
    else for (int i = 0; i < mm->nvma && !e; i++) e = mm_populate(mm, mm->vma[i].start, mm->vma[i].end);
    if (!e) WRITE_ONCE(mm->pinned, true);
    return e;
}

/* Remove pages in two passes around one shootdown: no frame is reused while any hart
 * could still reach it through a stale translation. Holds mm->lock. */
static void zap_range(struct mm *mm, u64 start, u64 end, int leaf_level)
{
    for (int pass = 0; pass < 2; pass++) {
        for (u64 va = start; va < end;) {
            int level = leaf_level;
            pte_t *pte = vm_walk(mm->root, va, &level, false);
            if (!pte) { va = ALIGN_DOWN(va, MEGAPAGE) + MEGAPAGE; continue; }   /* no table here */
            if (pass == 0) {
                if (*pte & PTE_V) WRITE_ONCE(*pte, *pte & ~PTE_V);
            } else if (*pte) {
                pte_t old = *pte;
                WRITE_ONCE(*pte, 0);
                page_put(PTE_PA(old), 9 * level);
            }
            va = ALIGN_DOWN(va, LEVEL_SIZE(level)) + LEVEL_SIZE(level);
        }
        if (pass == 0) tlb_shootdown(mm, start, end - start);
    }
}

int mm_unmap(struct mm *mm, u64 start, u64 len)
{
    spin_lock(&mm->lock);
    int e = mm->pinned ? -ZJ_EPERM : -ZJ_EINVAL;
    for (int i = 0; i < mm->nvma && !mm->pinned; i++)
        if (mm->vma[i].start == start && mm->vma[i].end == start + ALIGN_UP(len, mm->vma[i].flags & VMA_HUGE ? MEGAPAGE : PGSIZE)) {
            zap_range(mm, start, mm->vma[i].end, mm->vma[i].flags & VMA_HUGE ? 1 : 0);
            mm->vma[i] = mm->vma[--mm->nvma];
            e = 0;
            break;
        }
    spin_unlock(&mm->lock);
    return e;
}

i64 mm_sbrk(struct mm *mm, i64 delta)
{
    spin_lock(&mm->lock);
    u64 old = mm->brk, new = old + (u64)delta;
    struct vma *heap = NULL;
    for (int i = 0; i < mm->nvma; i++) if (mm->vma[i].start == mm->brk_start) heap = &mm->vma[i];
    i64 r = (i64)old;
    if (!heap || new < mm->brk_start || new > USER_MMAP) r = -ZJ_ENOMEM;
    else if (delta < 0 && mm->pinned) r = -ZJ_EPERM;
    else {
        u64 end = ALIGN_UP(new, PGSIZE);
        if (end < heap->end) zap_range(mm, end, heap->end, 0);
        heap->end = end;
        mm->brk = new;
    }
    bool pinned = mm->pinned;
    spin_unlock(&mm->lock);
    if (r >= 0 && delta > 0 && pinned && mm_populate(mm, old, new)) return -ZJ_ENOMEM;
    return r;
}

/* Share every page with the child. Writable private pages become read-only in both,
 * marked COW in a bit the hardware ignores; the first writer gets a copy. */
struct mm *mm_fork(struct mm *mm)
{
    struct mm *n = mm_create();
    if (!n) return NULL;
    bool downgraded = false;
    int e = 0;
    spin_lock(&mm->lock);
    memcpy(n->vma, mm->vma, sizeof n->vma);
    n->nvma = mm->nvma; n->brk_start = mm->brk_start; n->brk = mm->brk; n->mmap_next = mm->mmap_next;
    if (mm->pinned) e = -ZJ_EPERM;              /* COW would put faults back on the hot path */
    for (int i = 0; i < mm->nvma && !e; i++)
        for (u64 va = mm->vma[i].start; va < mm->vma[i].end && !e;) {
            int level = 0;
            pte_t *pte = vm_walk(mm->root, va, &level, false);
            if (!pte) { va = ALIGN_DOWN(va, MEGAPAGE) + MEGAPAGE; continue; }
            if (*pte & PTE_V) {
                if ((*pte & PTE_W) && !(*pte & PTE_SHARED)) {
                    WRITE_ONCE(*pte, (*pte & ~PTE_W) | PTE_COW);
                    downgraded = true;
                }
                page_get(PTE_PA(*pte));
                e = vm_map(n->root, va, PTE_PA(*pte), level, *pte & 0x3ff);
                if (e) page_put(PTE_PA(*pte), 9 * level);
            }
            va += LEVEL_SIZE(level);
        }
    if (downgraded) tlb_shootdown(mm, 0, USER_TOP);     /* including our own stale W entries */
    spin_unlock(&mm->lock);
    if (e) { mm_put(n); return NULL; }
    return n;
}

/* Called with interrupts off. `active` is set before the table is live and cleared
 * after it is gone, so a shootdown can overshoot but never miss a hart. */
void mm_activate(struct mm *mm)
{
    __atomic_fetch_or(&mm->active, 1u << mycpu()->id, __ATOMIC_SEQ_CST);
    csr_write(satp, SATP_SV39 | (va2pa(mm->root) >> PGSHIFT));
    sfence_user();
    fence_i();                                  /* its code may have been written elsewhere */
}
void mm_deactivate(struct mm *mm)
{
    csr_write(satp, kernel_satp);
    sfence_user();
    __atomic_fetch_and(&mm->active, ~(1u << mycpu()->id), __ATOMIC_SEQ_CST);
}

/* ---------- crossing the boundary ---------- */
static bool user_range(u64 va, u64 n) { return va < USER_TOP && n <= USER_TOP - va; }

int copyin(void *dst, u64 uva, u64 n) { return user_range(uva, n) ? __ucopy(dst, (void *)uva, n) : -1; }
int copyout(u64 uva, const void *src, u64 n) { return user_range(uva, n) ? __ucopy((void *)uva, src, n) : -1; }
int copyinstr(char *dst, u64 uva, u64 max)
{
    for (u64 i = 0; i < max; i++) {
        if (copyin(&dst[i], uva + i, 1)) return -1;
        if (!dst[i]) return (int)i;
    }
    return -1;                                  /* not terminated within max */
}
