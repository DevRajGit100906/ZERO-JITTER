/* The order log: append-only, checksummed, and crash-consistent (OSTEP 42, 43, 45). It
 * has a raw partition to itself, so nothing here depends on the file system.
 *
 *   sector 0, 1   two copies of the superblock, written alternately: a torn update
 *                 always leaves the other one intact
 *   sector 8 on   batches:  [record][record]...[zeroes to the sector's end][commit marker]
 *
 * Commit is: write the records, flush, write the marker, flush, and only then tell the
 * caller. The marker has a sector to itself and the next batch starts in a new sector,
 * so no later write can tear anything already promised.
 *
 * Recovery reads forward from the checkpoint and stops at the first thing that does not
 * verify. Records with no marker after them were never acknowledged and are dropped.
 *
 * Every mount starts a new epoch. Space after the recovered tail may hold good records
 * from an abandoned batch; their older epoch is what stops them being believed later. */
#include "kernel.h"

#define SB_MAGIC    0x31474f4c4f4a5aUL          /* "ZJOLOG1" */
#define REC_MAGIC   0x5a4a5245                  /* "ERJZ" */
#define TYPE_COMMIT 0xc0
#define DATA_START  8                           /* sectors */
#define STAGE_ORDER 6
#define STAGE       ((u64)PGSIZE << STAGE_ORDER)
#define WIN_ORDER   4
#define WIN         ((u64)PGSIZE << WIN_ORDER)

struct superblock { u64 magic, gen, ckpt_sector, ckpt_seq; u32 epoch, crc; };
struct rec { u32 magic, crc; u64 seq; u32 len, type, epoch, pad; };
_Static_assert(sizeof(struct rec) == 32 && sizeof(struct superblock) == 40, "on-disk layout");

static struct {
    bool ok, skip_flush;
    struct sleeplock lock;
    u64 start, nsect;                           /* the partition */
    struct superblock sb;
    u64 next_seq;                               /* of the next record appended */
    u64 tail, committed_seq;                    /* first free sector, last acknowledged record */
    u64 recovered_seq, discarded;
    u8 *stage; u64 used, stage_sector;          /* the open batch, and where its first byte goes */
    u8 *win; u64 win_pos; bool win_ok;          /* read window */
    u8 *rbuf;
    u8 *sector;
} lg;

static u32 rec_crc(const struct rec *r, const void *payload)
{
    struct rec h = *r;
    h.crc = 0;
    return crc32c(crc32c(0, &h, sizeof h), payload, r->len);
}
static u32 sb_crc(const struct superblock *s) { return crc32c(0, s, offsetof(struct superblock, crc)); }

static int lwrite(u64 sector, const void *buf, u64 nsect)
{
    lg.win_ok = false;
    return blk_write(lg.start + sector, buf, (u32)nsect);
}

static int write_sb(void)
{
    lg.sb.gen++;
    lg.sb.crc = sb_crc(&lg.sb);
    memset(lg.sector, 0, SECTOR);
    memcpy(lg.sector, &lg.sb, sizeof lg.sb);
    int e = lwrite(lg.sb.gen & 1, lg.sector, 1);
    return e ? e : blk_flush();
}

/* Read bytes at a byte position, through a window so that scanning is sequential I/O. */
static int rbytes(u64 pos, void *dst, u64 n)
{
    for (u8 *out = dst; n;) {
        u64 base = ALIGN_DOWN(pos, WIN);
        if (base >= lg.nsect * SECTOR) return -ZJ_EIO;
        if (!lg.win_ok || lg.win_pos != base) {
            u64 ns = MIN(WIN / SECTOR, lg.nsect - base / SECTOR);
            lg.win_ok = false;
            memset(lg.win, 0, WIN);
            if (blk_read(lg.start + base / SECTOR, lg.win, (u32)ns)) return -ZJ_EIO;
            lg.win_pos = base; lg.win_ok = true;
        }
        u64 off = pos - base, k = MIN(n, WIN - off);
        memcpy(out, lg.win + off, k);
        out += k; pos += k; n -= k;
    }
    return 0;
}

/* Read the record at *pos into r and rbuf, skipping padding. Advances *pos past it and
 * returns 1, or returns 0 at the end of what can be trusted. */
static int next_rec(u64 *pos, struct rec *r, u64 seq, u32 *epoch)
{
    if (rbytes(*pos, r, sizeof *r)) return 0;
    if (r->magic == 0 && *pos % SECTOR) {
        *pos = ALIGN_UP(*pos, SECTOR);
        if (rbytes(*pos, r, sizeof *r)) return 0;
    }
    bool commit = r->type == TYPE_COMMIT;
    if (r->magic != REC_MAGIC || r->len > ZJ_REC_MAX || r->epoch < *epoch || r->epoch > lg.sb.epoch) return 0;
    if (r->seq != seq + !commit || (commit && (*pos % SECTOR || r->len))) return 0;
    if (rbytes(*pos + sizeof *r, lg.rbuf, r->len) || rec_crc(r, lg.rbuf) != r->crc) return 0;
    *epoch = r->epoch;
    *pos += commit ? SECTOR : ALIGN_UP(sizeof *r + r->len, 8);
    return 1;
}

void olog_recover(void)
{
    struct rec r;
    u64 pos = lg.sb.ckpt_sector * SECTOR, seq = lg.sb.ckpt_seq;
    u32 epoch = 0;
    lg.win_ok = false;
    lg.tail = lg.sb.ckpt_sector;
    lg.committed_seq = seq;
    while (next_rec(&pos, &r, seq, &epoch)) {
        if (r.type == TYPE_COMMIT) { lg.committed_seq = seq; lg.tail = pos / SECTOR; }
        else seq++;
    }
    lg.recovered_seq = lg.committed_seq;
    lg.discarded = seq - lg.committed_seq;
    lg.next_seq = lg.committed_seq + 1;
    lg.stage_sector = lg.tail;
    lg.used = 0;
}

bool olog_init(void)
{
    char v[16];
    lg.start = disk_label.log_start; lg.nsect = disk_label.log_sectors;
    sleep_init(&lg.lock, "olog");
    lg.stage = page_alloc(STAGE_ORDER); lg.win = page_alloc(WIN_ORDER);
    lg.rbuf = page_alloc(3); lg.sector = page_alloc(0);
    if (!lg.stage || !lg.win || !lg.rbuf || !lg.sector) panic("no memory for the order log");
    _Static_assert(ZJ_REC_MAX <= 8 * PGSIZE, "rbuf");
    lg.skip_flush = bootarg("olog", v, sizeof v) && !strcmp(v, "noflush");
    if (lg.skip_flush) kprintf("olog: flushes disabled; the crash tester should catch this\n");

    for (int i = 0; i < 2; i++) {               /* the newest superblock that verifies */
        if (blk_read(lg.start + (u64)i, lg.sector, 1)) return false;
        struct superblock *s = (void *)lg.sector;
        if (s->magic == SB_MAGIC && s->crc == sb_crc(s) && (!lg.sb.magic || s->gen > lg.sb.gen)) lg.sb = *s;
    }
    if (!lg.sb.magic) { kprintf("olog: no valid superblock\n"); return false; }

    olog_recover();
    kprintf("olog: recovered seq=%lu discarded=%lu epoch=%u used=%lu KiB of %lu\n", lg.recovered_seq, lg.discarded,
            lg.sb.epoch, lg.tail / 2, lg.nsect / 2);
    lg.sb.epoch++;
    lg.sb.ckpt_sector = lg.tail;                /* everything before here has been verified */
    lg.sb.ckpt_seq = lg.committed_seq;
    if (write_sb()) return false;
    lg.ok = true;
    return true;
}

/* Push whole sectors of the open batch to the disk. Not durable until commit. */
static int spill(void)
{
    u64 ns = lg.used / SECTOR;
    if (!ns) return 0;
    int e = lwrite(lg.stage_sector, lg.stage, ns);
    if (e) return e;
    lg.stage_sector += ns;
    lg.used -= ns * SECTOR;
    memmove(lg.stage, lg.stage + ns * SECTOR, lg.used);
    return 0;
}

/* Add a record to the open batch, from user memory or the kernel's. */
int olog_append(u32 type, u64 ubuf, const void *kbuf, u32 len)
{
    if (!lg.ok) return -ZJ_EIO;
    if (len > ZJ_REC_MAX || type == TYPE_COMMIT) return -ZJ_EINVAL;
    u64 total = ALIGN_UP(sizeof(struct rec) + len, 8);
    sleep_lock(&lg.lock);
    int e = 0;
    if (lg.used + total > STAGE) e = spill();
    if (!e && lg.stage_sector * SECTOR + lg.used + total + 2 * SECTOR > lg.nsect * SECTOR) e = -ZJ_ENOSPC;
    if (!e) {
        struct rec *r = (void *)(lg.stage + lg.used);
        u8 *payload = (u8 *)(r + 1);
        memset((u8 *)r + total - 8, 0, 8);
        if (kbuf) memcpy(payload, kbuf, len);
        else if (copyin(payload, ubuf, len)) e = -ZJ_EFAULT;
        if (!e) {
            *r = (struct rec){ REC_MAGIC, 0, lg.next_seq++, len, type, lg.sb.epoch, 0 };
            r->crc = rec_crc(r, payload);
            lg.used += total;
        }
    }
    sleep_unlock(&lg.lock);
    return e;
}

int olog_commit(void)
{
    if (!lg.ok) return -ZJ_EIO;
    sleep_lock(&lg.lock);
    int e = 0;
    if (lg.next_seq - 1 > lg.committed_seq) {
        u64 padded = ALIGN_UP(lg.used, SECTOR);
        memset(lg.stage + lg.used, 0, padded - lg.used);
        lg.used = padded;
        e = spill();                                            /* 1. the records      */
        if (!e && !lg.skip_flush) e = blk_flush();              /* 2. are durable      */
        if (!e) {
            struct rec *m = (void *)lg.sector;
            memset(m, 0, SECTOR);
            *m = (struct rec){ REC_MAGIC, 0, lg.next_seq - 1, 0, TYPE_COMMIT, lg.sb.epoch, 0 };
            m->crc = rec_crc(m, NULL);
            e = lwrite(lg.stage_sector, m, 1);                  /* 3. so promise them  */
        }
        if (!e && !lg.skip_flush) e = blk_flush();              /* 4. and keep it      */
        if (!e) {
            lg.committed_seq = lg.next_seq - 1;
            lg.tail = ++lg.stage_sector;
        } else {
            lg.ok = false;                                      /* unknown state: stop writing */
        }
    }
    sleep_unlock(&lg.lock);
    return e;
}

/* Iterate over committed records. *cursor starts at 0 and is opaque. Returns 1 for a
 * record, 0 at the end. */
int olog_read(u64 *cursor, struct zj_olog_rec *out, u64 ubuf, u32 max)
{
    if (!lg.start) return -ZJ_EIO;
    struct rec r;
    u64 pos = *cursor ? *cursor : DATA_START * SECTOR;
    int got = 0;
    sleep_lock(&lg.lock);
    while (pos < lg.tail * SECTOR) {
        if (rbytes(pos, &r, sizeof r)) { got = -ZJ_EIO; break; }
        u32 any = 0;
        if (r.magic == 0) { pos = ALIGN_UP(pos + 1, SECTOR); continue; }
        if (!next_rec(&pos, &r, r.type == TYPE_COMMIT ? r.seq : r.seq - 1, &any)) { got = -ZJ_EIO; break; }
        if (r.type == TYPE_COMMIT) continue;
        *out = (struct zj_olog_rec){ r.seq, r.len, r.type };
        got = copyout(ubuf, lg.rbuf, MIN(r.len, max)) ? -ZJ_EFAULT : 1;
        break;
    }
    sleep_unlock(&lg.lock);
    *cursor = pos;
    return got;
}

void olog_info(struct zj_olog_info *i)
{
    *i = (struct zj_olog_info){ .last_seq = lg.committed_seq, .committed_bytes = lg.tail * SECTOR,
        .capacity_bytes = lg.nsect * SECTOR, .recovered_seq = lg.recovered_seq, .discarded = lg.discarded };
}
