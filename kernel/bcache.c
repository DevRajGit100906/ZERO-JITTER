/* A cache of 4 KiB disk blocks with LRU replacement. bcache=wt (the default) writes
 * through on every bwrite; bcache=wb lets writes pile up until eviction or sync. */
#include "kernel.h"

#define NBUF 64
#define SPB (BSIZE / SECTOR)

static struct buf bufs[NBUF];
static struct spinlock lock;                    /* the LRU list and every ref */
static struct list lru;                         /* most recently released first */
static bool write_back;
static u64 hits, misses, writes;

void bcache_init(void)
{
    char v[8];
    spin_init(&lock, "bcache");
    list_init(&lru);
    write_back = bootarg("bcache", v, sizeof v) && !strcmp(v, "wb");
    for (int i = 0; i < NBUF; i++) {
        sleep_init(&bufs[i].lock, "buf");
        bufs[i].blockno = ~0u;
        bufs[i].data = page_alloc(0);
        if (!bufs[i].data) panic("no memory for the buffer cache");
        list_add(&lru, &bufs[i].lru);
    }
}

static void flush_buf(struct buf *b)            /* holds b->lock */
{
    if (blk_write((u64)b->blockno * SPB, b->data, SPB)) panic("bcache: write of block %u failed", b->blockno);
    b->dirty = false;
    writes++;
}

static struct buf *get(u32 blockno)
{
    for (;;) {
        struct buf *victim = NULL;
        spin_lock(&lock);
        for (struct list *l = lru.next; l != &lru; l = l->next) {
            struct buf *b = container_of(l, struct buf, lru);
            if (b->blockno == blockno) {
                b->ref++; hits++;
                spin_unlock(&lock);
                sleep_lock(&b->lock);
                return b;
            }
            if (!b->ref) victim = b;            /* ends up as the least recently used free one */
        }
        if (!victim) panic("bcache: every buffer is in use");
        victim->ref++;
        if (!victim->dirty) {
            victim->blockno = blockno; victim->valid = false; misses++;
            spin_unlock(&lock);
            sleep_lock(&victim->lock);
            return victim;
        }
        spin_unlock(&lock);                     /* clean it, then look again: the world has moved */
        sleep_lock(&victim->lock);
        if (victim->dirty) flush_buf(victim);
        brelse(victim);
    }
}

struct buf *bread(u32 blockno)                  /* returned locked */
{
    struct buf *b = get(blockno);
    if (!b->valid) {
        if (blk_read((u64)blockno * SPB, b->data, SPB)) panic("bcache: read of block %u failed", blockno);
        b->valid = true;
    }
    return b;
}

void bwrite(struct buf *b) { b->dirty = true; if (!write_back) flush_buf(b); }

void brelse(struct buf *b)
{
    sleep_unlock(&b->lock);
    spin_lock(&lock);
    if (--b->ref == 0) { list_del(&b->lru); list_add(&lru, &b->lru); }
    spin_unlock(&lock);
}

void bcache_sync(void)
{
    if (!fs_mounted()) return;
    for (int i = 0; i < NBUF; i++) {
        struct buf *b = &bufs[i];
        spin_lock(&lock);
        bool d = b->dirty;
        if (d) b->ref++;
        spin_unlock(&lock);
        if (!d) continue;
        sleep_lock(&b->lock);
        if (b->dirty) flush_buf(b);
        brelse(b);
    }
    blk_flush();
}

void bcache_stats(u64 *h, u64 *m, u64 *w) { *h = hits; *m = misses; *w = writes; }
