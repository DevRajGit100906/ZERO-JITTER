/* The kernel heap: eight size classes of slab, one page each, over the buddy
 * allocator. Anything bigger than half a page takes whole blocks. */
#include "kernel.h"

#define NCLASS 8                            /* 16, 32, ... 2048 bytes */
static struct { struct spinlock lock; struct list partial; } cls[NCLASS];
static u64 live_bytes, slab_bytes;

static u64 class_size(int c) { return 16UL << c; }

void kmalloc_init(void)
{
    for (int i = 0; i < NCLASS; i++) { spin_init(&cls[i].lock, "kmalloc"); list_init(&cls[i].partial); }
}

void *kmalloc(size_t n)
{
    int c = 0;
    while (c < NCLASS && class_size(c) < n) c++;
    if (c == NCLASS) {
        int order = 0;
        while (((u64)PGSIZE << order) < n) if (++order > MAX_ORDER) return NULL;
        void *p = page_alloc(order);
        if (p) pa2page(va2pa(p))->state = PG_LARGE;
        return p;
    }
    spin_lock(&cls[c].lock);
    if (list_empty(&cls[c].partial)) {
        u8 *pg = page_alloc(0);
        if (!pg) { spin_unlock(&cls[c].lock); return NULL; }
        struct page *s = pa2page(va2pa(pg));
        s->state = PG_SLAB; s->order = (u8)c; s->inuse = 0; s->freelist = NULL;
        for (u64 off = 0; off < PGSIZE; off += class_size(c)) {
            *(void **)(pg + off) = s->freelist;     /* free objects hold the list themselves */
            s->freelist = pg + off;
        }
        list_add(&cls[c].partial, &s->link);
        __atomic_fetch_add(&slab_bytes, PGSIZE, __ATOMIC_RELAXED);
    }
    struct page *s = container_of(cls[c].partial.next, struct page, link);
    void *obj = s->freelist;
    s->freelist = *(void **)obj;
    s->inuse++;
    if (!s->freelist) list_del(&s->link);           /* full slabs are on no list */
    __atomic_fetch_add(&live_bytes, class_size(c), __ATOMIC_RELAXED);
    spin_unlock(&cls[c].lock);
    return obj;
}

void *kzalloc(size_t n) { void *p = kmalloc(n); return p ? memset(p, 0, n) : NULL; }

void kfree(void *obj)
{
    if (!obj) return;
    struct page *s = pa2page(va2pa((void *)ALIGN_DOWN(obj, PGSIZE)));
    if (s->state == PG_LARGE) { s->state = PG_USED; page_free(obj, s->order); return; }
    if (s->state != PG_SLAB) panic("kfree of %p, which kmalloc never returned", obj);
    int c = s->order;
    spin_lock(&cls[c].lock);
#ifdef DEBUG
    memset(obj, 0x5b, class_size(c));
#endif
    bool was_full = !s->freelist;
    *(void **)obj = s->freelist;
    s->freelist = obj;
    s->inuse--;
    __atomic_fetch_sub(&live_bytes, class_size(c), __ATOMIC_RELAXED);
    if (was_full) list_add(&cls[c].partial, &s->link);
    if (!s->inuse) {                                /* empty: hand the page back */
        list_del(&s->link);
        s->state = PG_USED; s->order = 0;
        __atomic_fetch_sub(&slab_bytes, PGSIZE, __ATOMIC_RELAXED);
        page_free((void *)ALIGN_DOWN(obj, PGSIZE), 0);
    }
    spin_unlock(&cls[c].lock);
}

void kmalloc_stats(u64 *live, u64 *slabs) { *live = READ_ONCE(live_bytes); *slabs = READ_ONCE(slab_bytes); }
