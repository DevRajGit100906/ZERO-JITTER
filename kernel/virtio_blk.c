/* virtio-blk over virtio-mmio, version 2 ("modern") only, with one split virtqueue.
 *
 * Each request slot owns three consecutive descriptors - header, data, status - so there
 * is no descriptor allocator. A thread submits and sleeps; the completion interrupt,
 * always on hart 0, wakes it. disk=polled spins on the used ring instead. */
#include "kernel.h"

enum {
    MAGIC = 0x000, VERSION = 0x004, DEVICE_ID = 0x008, DEV_FEATURES = 0x010, DEV_FEATURES_SEL = 0x014,
    DRV_FEATURES = 0x020, DRV_FEATURES_SEL = 0x024, QUEUE_SEL = 0x030, QUEUE_NUM_MAX = 0x034,
    QUEUE_NUM = 0x038, QUEUE_READY = 0x044, QUEUE_NOTIFY = 0x050, INTR_STATUS = 0x060, INTR_ACK = 0x064,
    STATUS = 0x070, QUEUE_DESC = 0x080, QUEUE_DRIVER = 0x090, QUEUE_DEVICE = 0x0a0, CONFIG = 0x100,
};
enum { S_ACK = 1, S_DRIVER = 2, S_DRIVER_OK = 4, S_FEATURES_OK = 8, S_FAILED = 128 };
#define F_BLK_FLUSH (1UL << 9)
#define F_VERSION_1 (1UL << 32)
enum { T_IN = 0, T_OUT = 1, T_FLUSH = 4 };

#define QSIZE 64
#define NREQ  (QSIZE / 3)
struct desc  { u64 addr; u32 len; u16 flags, next; };
struct avail { u16 flags, idx, ring[QSIZE], used_event; };
struct used  { u16 flags, idx; struct { u32 id, len; } ring[QSIZE]; u16 avail_event; };
#define D_NEXT  1
#define D_WRITE 2               /* the device writes this buffer */
struct blk_hdr { u32 type, reserved; u64 sector; };
struct shared  { struct { struct blk_hdr hdr; u8 status; } req[NREQ]; };    /* DMA-visible */

static struct {
    u64 base; u32 irq;
    u64 sectors;
    struct spinlock lock;
    struct desc *desc; struct avail *avail; struct used *used; struct shared *sh;
    u16 seen;                   /* used-ring entries already handled */
    bool polled;
    struct { bool busy, done; struct waitq wq; } req[NREQ];
    struct waitq freeq;
} d;

static u32 rd(u32 off) { return *(volatile u32 *)((u8 *)pa2va(d.base) + off); }
static void wr(u32 off, u32 v) { *(volatile u32 *)((u8 *)pa2va(d.base) + off) = v; }
static void wr64(u32 off, u64 v) { wr(off, (u32)v); wr(off + 4, (u32)(v >> 32)); }

static u64 dma_addr(const void *p)              /* heap pages or the kernel image, never a stack */
{
    u64 va = (u64)p;
    if (va >= KERNEL_BASE) return va - kernel_pa_offset;
    ASSERT(va >= DIRECT_BASE && va < KSTACK_BASE);
    return va2pa(p);
}

bool virtio_blk_init(void)
{
    for (int i = 0; i < machine.nvirtio && !d.irq; i++) {
        d.base = machine.virtio[i].base;
        if (rd(MAGIC) != 0x74726976 || rd(DEVICE_ID) != 2) continue;
        if (rd(VERSION) != 2) {
            kprintf("virtio: legacy device; run QEMU with -global virtio-mmio.force-legacy=false\n");
            continue;
        }
        d.irq = machine.virtio[i].irq;
    }
    if (!d.irq) { kprintf("virtio: no block device\n"); return false; }

    wr(STATUS, 0);                              /* reset, then the spec's start-up sequence */
    wr(STATUS, S_ACK);
    wr(STATUS, S_ACK | S_DRIVER);
    wr(DEV_FEATURES_SEL, 0); u64 have = rd(DEV_FEATURES);
    wr(DEV_FEATURES_SEL, 1); have |= (u64)rd(DEV_FEATURES) << 32;
    const u64 want = F_BLK_FLUSH | F_VERSION_1; /* no flush, no durable log: refuse the disk */
    if ((have & want) != want) { wr(STATUS, S_FAILED); kprintf("virtio: disk cannot flush\n"); return false; }
    wr(DRV_FEATURES_SEL, 0); wr(DRV_FEATURES, (u32)want);
    wr(DRV_FEATURES_SEL, 1); wr(DRV_FEATURES, (u32)(want >> 32));
    wr(STATUS, S_ACK | S_DRIVER | S_FEATURES_OK);
    if (!(rd(STATUS) & S_FEATURES_OK)) { kprintf("virtio: features refused\n"); return false; }

    wr(QUEUE_SEL, 0);
    if (rd(QUEUE_READY) || rd(QUEUE_NUM_MAX) < QSIZE) panic("virtio: queue 0 unusable");
    d.desc = page_zalloc(0); d.avail = page_zalloc(0); d.used = page_zalloc(0); d.sh = page_zalloc(0);
    if (!d.desc || !d.avail || !d.used || !d.sh) panic("no memory for the virtqueue");
    spin_init(&d.lock, "virtio");
    wq_init(&d.freeq, "virtio.free");
    for (int i = 0; i < NREQ; i++) wq_init(&d.req[i].wq, "virtio.req");
    wr(QUEUE_NUM, QSIZE);
    wr64(QUEUE_DESC, dma_addr(d.desc));
    wr64(QUEUE_DRIVER, dma_addr(d.avail));
    wr64(QUEUE_DEVICE, dma_addr(d.used));
    wr(QUEUE_READY, 1);
    wr(STATUS, S_ACK | S_DRIVER | S_FEATURES_OK | S_DRIVER_OK);
    d.sectors = rd(CONFIG) | (u64)rd(CONFIG + 4) << 32;
    plic_enable(d.irq);
    kprintf("virtio: disk at %lx irq %u, %lu MiB\n", d.base, d.irq, d.sectors >> 11);
    return true;
}

static void reap(void)                          /* holds d.lock */
{
    while (d.seen != READ_ONCE(d.used->idx)) {
        rmb();                                  /* index before entry */
        u32 r = d.used->ring[d.seen++ % QSIZE].id / 3;
        ASSERT(r < NREQ && d.req[r].busy);
        d.req[r].done = true;
        wq_wake(&d.req[r].wq, 1);
    }
}

void virtio_blk_intr(void)
{
    spin_lock(&d.lock);
    wr(INTR_ACK, rd(INTR_STATUS) & 3);
    iomb();
    reap();
    spin_unlock(&d.lock);
}

/* Only a thread that holds no spinlock and has interrupts on may wait by sleeping. */
static bool can_sleep(void)
{
    push_off();
    struct cpu *c = mycpu();
    bool ok = c->noff == 1 && c->intena && c->proc;
    pop_off();
    return ok;
}

static int submit(u32 type, u64 sector, void *buf, u32 len)
{
    bool may_sleep = !d.polled && can_sleep();
    spin_lock(&d.lock);
    int r = -1;
    for (;;) {
        for (int i = 0; i < NREQ && r < 0; i++) if (!d.req[i].busy) r = i;
        if (r >= 0) break;
        if (may_sleep) wq_sleep(&d.freeq, &d.lock); else reap();
    }
    d.req[r].busy = true;
    d.req[r].done = false;
    d.sh->req[r].hdr = (struct blk_hdr){ type, 0, sector };
    d.sh->req[r].status = 0xff;

    u16 h = (u16)(3 * r), st = (u16)(h + 2);
    d.desc[h] = (struct desc){ dma_addr(&d.sh->req[r].hdr), sizeof(struct blk_hdr), D_NEXT, buf ? (u16)(h + 1) : st };
    if (buf) d.desc[h + 1] = (struct desc){ dma_addr(buf), len, (u16)(D_NEXT | (type == T_IN ? D_WRITE : 0)), st };
    d.desc[st] = (struct desc){ dma_addr(&d.sh->req[r].status), 1, D_WRITE, 0 };
    d.avail->ring[d.avail->idx % QSIZE] = h;
    wmb();                                      /* descriptors before the index that publishes them */
    WRITE_ONCE(d.avail->idx, (u16)(d.avail->idx + 1));
    iomb();                                     /* and the index before the doorbell */
    wr(QUEUE_NOTIFY, 0);

    while (!d.req[r].done) {
        if (may_sleep) wq_sleep(&d.req[r].wq, &d.lock);
        else { reap(); cpu_relax(); }
    }
    int e = d.sh->req[r].status == 0 ? 0 : -ZJ_EIO;
    d.req[r].busy = false;
    wq_wake(&d.freeq, 1);
    spin_unlock(&d.lock);
    return e;
}

int virtio_blk_rw(u64 sector, void *buf, u32 nsect, bool write)
{
    if (!d.irq || sector + nsect > d.sectors) return -ZJ_EIO;
    return submit(write ? T_OUT : T_IN, sector, buf, nsect * SECTOR);
}
int virtio_blk_flush(void) { return d.irq ? submit(T_FLUSH, 0, NULL, 0) : -ZJ_EIO; }
u64 virtio_blk_sectors(void) { return d.sectors; }
u32 virtio_blk_irq(void) { return d.irq; }
void virtio_blk_set_polled(bool on)
{
    d.polled = on;
    d.avail->flags = on ? 1 : 0;                /* ask the device not to interrupt either */
}
