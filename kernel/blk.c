/* The block layer: the driver, optionally behind a fault injector.
 *
 * Killing QEMU only loses requests that had not finished, because completed writes are
 * safe in the host's page cache. A real disk may also reorder or drop anything written
 * since the last flush. fault=N simulates that: writes are held in RAM until a flush,
 * and when request N arrives the power "fails" - each held write is independently kept,
 * lost or torn, in random order. faultseed=S makes any crash repeatable. */
#include "kernel.h"

struct held { u64 sector; u32 nsect; u8 *data; struct held *next; };
static struct sleeplock lock;
static struct held *first, **last = &first;
static u64 fault_at, nreq, rng;

static u32 rnd(void) { rng = rng * 6364136223846793005UL + 1442695040888963407UL; return (u32)(rng >> 33); }

void blk_init(void)
{
    sleep_init(&lock, "blk");
    fault_at = bootarg_u64("fault", 0);
    rng = bootarg_u64("faultseed", 1) * 0x9e3779b97f4a7c15UL + 1;
    if (fault_at) kprintf("blk: power will fail at request %lu\n", fault_at);
}

static void power_cut(void)
{
    u32 n = 0, kept = 0, torn = 0;
    for (struct held *h = first; h; h = h->next) n++;
    u8 *old = page_alloc(0);
    for (u32 left = n; left; left--) {          /* pick the held writes in random order */
        struct held **pp = &first;
        for (u32 i = rnd() % left; i; i--) pp = &(*pp)->next;
        struct held *h = *pp;
        *pp = h->next;
        u32 fate = rnd() % 3;
        if (fate == 0) { virtio_blk_rw(h->sector, h->data, h->nsect, true); kept++; }
        if (fate == 1) {                        /* a prefix of the sectors, and part of the next */
            u32 whole = rnd() % h->nsect, bytes = rnd() % SECTOR;
            if (whole) virtio_blk_rw(h->sector, h->data, whole, true);
            virtio_blk_rw(h->sector + whole, old, 1, false);
            memcpy(old, h->data + (u64)whole * SECTOR, bytes);
            virtio_blk_rw(h->sector + whole, old, 1, true);
            torn++;
        }
    }
    virtio_blk_flush();
    kprintf("\nblk: power cut at request %lu: of %u unflushed writes, %u survived, %u torn, %u lost\n",
            nreq, n, kept, torn, n - kept - torn);
    sbi_shutdown(false);
}

int blk_write(u64 sector, const void *buf, u32 nsect)
{
    if (!fault_at) return virtio_blk_rw(sector, (void *)buf, nsect, true);
    sleep_lock(&lock);
    if (++nreq >= fault_at) power_cut();
    struct held *h = kmalloc(sizeof *h);
    u8 *copy = h ? kmalloc((u64)nsect * SECTOR) : NULL;
    if (!copy) panic("fault injector out of memory");
    memcpy(copy, buf, (u64)nsect * SECTOR);
    *h = (struct held){ sector, nsect, copy, NULL };
    *last = h; last = &h->next;
    sleep_unlock(&lock);
    return 0;
}

int blk_read(u64 sector, void *buf, u32 nsect)
{
    if (!fault_at) return virtio_blk_rw(sector, buf, nsect, false);
    sleep_lock(&lock);
    int e = virtio_blk_rw(sector, buf, nsect, false);
    for (struct held *h = first; h && !e; h = h->next)      /* the cache is newer than the disk */
        for (u32 i = 0; i < h->nsect; i++)
            if (h->sector + i >= sector && h->sector + i < sector + nsect)
                memcpy((u8 *)buf + (h->sector + i - sector) * SECTOR, h->data + (u64)i * SECTOR, SECTOR);
    sleep_unlock(&lock);
    return e;
}

int blk_flush(void)
{
    if (!fault_at) return virtio_blk_flush();
    sleep_lock(&lock);
    if (++nreq >= fault_at) power_cut();
    int e = 0;
    while (first) {
        struct held *h = first;
        first = h->next;
        if (!e) e = virtio_blk_rw(h->sector, h->data, h->nsect, true);
        kfree(h->data); kfree(h);
    }
    last = &first;
    if (!e) e = virtio_blk_flush();
    sleep_unlock(&lock);
    return e;
}
