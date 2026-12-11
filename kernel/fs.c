/* A very simple file system (OSTEP 40). In 4 KiB blocks from the partition's start:
 *
 *   super | inode bitmap | data bitmap | inodes... | data...
 *
 * One sleeplock covers all of it. It is not journalled: it holds programs and small
 * files, and everything that must survive a crash goes in the order log instead.
 * tools/mkdisk.py writes the same layout. */
#include "kernel.h"

#define FS_MAGIC   0x31305346204a5aUL           /* "ZJ FS01" */
#define ROOT_INO   1
#define NDIRECT    12
#define NINDIRECT  (BSIZE / 4)
#define MAXFILE    ((u64)(NDIRECT + NINDIRECT) * BSIZE)
#define IPB        (BSIZE / sizeof(struct dinode))
enum { T_FREE, T_FILE, T_DIR };

struct fsuper { u64 magic; u32 nblocks, ninodes, ibmap, dbmap, itable, data; };
struct dinode { u16 type, nlink; u32 pad; u64 size; u32 addr[NDIRECT], indirect; u32 unused[15]; };
struct dent   { u32 ino; char name[28]; };
_Static_assert(sizeof(struct dinode) == 128 && sizeof(struct dent) == 32, "on-disk layout");

struct inode { u32 ino; int ref; struct dinode d; };

struct disk_label disk_label;
static struct fsuper super;
static u32 fs_base;                             /* the partition's first block */
static bool mounted;
static struct sleeplock lock;
#define NINODE 32
static struct inode icache[NINODE];

bool fs_mounted(void) { return mounted; }

bool fs_init(void)
{
    sleep_init(&lock, "fs");
    u8 *s = page_alloc(0);
    if (!s || blk_read(0, s, 1)) return false;
    memcpy(&disk_label, s, sizeof disk_label);
    page_free(s, 0);
    if (memcmp(disk_label.magic, "ZJDISK1", 8)) { kprintf("fs: disk has no label; use tools/mkdisk.py\n"); return false; }
    fs_base = (u32)(disk_label.fs_start / (BSIZE / SECTOR));
    struct buf *b = bread(fs_base);
    memcpy(&super, b->data, sizeof super);
    brelse(b);
    if (super.magic != FS_MAGIC) { kprintf("fs: bad superblock\n"); return false; }
    mounted = true;
    kprintf("fs: %u blocks, %u inodes\n", super.nblocks, super.ninodes);
    return true;
}

/* ---------- blocks and inodes; all of it runs holding the lock ---------- */
static i64 bitmap_alloc(u32 block, u32 limit)
{
    struct buf *b = bread(fs_base + block);
    i64 r = -ZJ_ENOSPC;
    for (u32 i = 0; i < limit; i++)
        if (!(b->data[i / 8] & (1 << (i % 8)))) { b->data[i / 8] |= (u8)(1 << (i % 8)); bwrite(b); r = i; break; }
    brelse(b);
    return r;
}
static void bitmap_free(u32 block, u32 i)
{
    struct buf *b = bread(fs_base + block);
    b->data[i / 8] &= (u8)~(1 << (i % 8));
    bwrite(b);
    brelse(b);
}

static u32 alloc_block(void)                    /* zeroed; 0 when full */
{
    i64 i = bitmap_alloc(super.dbmap, super.nblocks);
    if (i < 0) return 0;
    struct buf *b = bread(fs_base + (u32)i);
    memset(b->data, 0, BSIZE);
    bwrite(b);
    brelse(b);
    return (u32)i;
}

static void iupdate(struct inode *ip)
{
    struct buf *b = bread(fs_base + super.itable + ip->ino / (u32)IPB);
    ((struct dinode *)b->data)[ip->ino % IPB] = ip->d;
    bwrite(b);
    brelse(b);
}
static struct inode *iget(u32 ino)
{
    struct inode *slot = NULL;
    for (int i = 0; i < NINODE; i++) {
        if (icache[i].ref && icache[i].ino == ino) { icache[i].ref++; return &icache[i]; }
        if (!icache[i].ref) slot = &icache[i];
    }
    if (!slot || !ino || ino >= super.ninodes) return NULL;
    struct buf *b = bread(fs_base + super.itable + ino / (u32)IPB);
    slot->d = ((struct dinode *)b->data)[ino % IPB];
    brelse(b);
    slot->ino = ino; slot->ref = 1;
    return slot;
}
static void iput(struct inode *ip) { if (ip) ip->ref--; }

/* The disk block holding file block n, allocating on the way if asked. 0 if none. */
static u32 bmap(struct inode *ip, u32 n, bool alloc)
{
    if (n < NDIRECT) {
        if (!ip->d.addr[n] && alloc) { ip->d.addr[n] = alloc_block(); iupdate(ip); }
        return ip->d.addr[n];
    }
    n -= NDIRECT;
    if (n >= NINDIRECT) return 0;
    if (!ip->d.indirect) {
        if (!alloc || !(ip->d.indirect = alloc_block())) return 0;
        iupdate(ip);
    }
    struct buf *b = bread(fs_base + ip->d.indirect);
    u32 a = ((u32 *)b->data)[n];
    if (!a && alloc && (a = alloc_block())) { ((u32 *)b->data)[n] = a; bwrite(b); }
    brelse(b);
    return a;
}

static void itrunc(struct inode *ip)
{
    for (int i = 0; i < NDIRECT; i++) if (ip->d.addr[i]) { bitmap_free(super.dbmap, ip->d.addr[i]); ip->d.addr[i] = 0; }
    if (ip->d.indirect) {
        struct buf *b = bread(fs_base + ip->d.indirect);
        for (u32 i = 0; i < NINDIRECT; i++) if (((u32 *)b->data)[i]) bitmap_free(super.dbmap, ((u32 *)b->data)[i]);
        brelse(b);
        bitmap_free(super.dbmap, ip->d.indirect);
        ip->d.indirect = 0;
    }
    ip->d.size = 0;
    iupdate(ip);
}

/* Move bytes between a file and memory; exactly one of ubuf and kbuf is used. */
static i64 iio(struct inode *ip, u64 off, u64 ubuf, void *kbuf, u64 n, bool write)
{
    if (!write) { if (off >= ip->d.size) return 0; n = MIN(n, ip->d.size - off); }
    else if (off > MAXFILE || n > MAXFILE - off) return -ZJ_ENOSPC;
    u64 done = 0;
    while (done < n) {
        u32 blk = bmap(ip, (u32)(off / BSIZE), write);
        if (!blk) break;                        /* disk full, or a file the inode lies about */
        u64 k = MIN(n - done, BSIZE - off % BSIZE);
        struct buf *b = bread(fs_base + blk);
        u8 *p = b->data + off % BSIZE;
        int e = 0;
        if (write) { if (kbuf) memcpy(p, (u8 *)kbuf + done, k); else e = copyin(p, ubuf + done, k); if (!e) bwrite(b); }
        else       { if (kbuf) memcpy((u8 *)kbuf + done, p, k); else e = copyout(ubuf + done, p, k); }
        brelse(b);
        if (e) return -ZJ_EFAULT;
        done += k; off += k;
    }
    if (write && off > ip->d.size) { ip->d.size = off; iupdate(ip); }
    return done || !n ? (i64)done : write ? -ZJ_ENOSPC : -ZJ_EIO;
}

/* ---------- names ---------- */
static u32 dir_find(struct inode *dir, const char *name, u64 *off)
{
    struct dent e;
    for (u64 o = 0; o < dir->d.size; o += sizeof e) {
        iio(dir, o, 0, &e, sizeof e, false);
        if (e.ino && !strncmp(e.name, name, sizeof e.name)) { if (off) *off = o; return e.ino; }
    }
    return 0;
}
static int dir_add(struct inode *dir, const char *name, u32 ino)
{
    struct dent e;
    u64 o = 0;
    for (; o < dir->d.size; o += sizeof e) { iio(dir, o, 0, &e, sizeof e, false); if (!e.ino) break; }
    memset(&e, 0, sizeof e);
    e.ino = ino;
    strlcpy(e.name, name, sizeof e.name);
    return iio(dir, o, 0, &e, sizeof e, true) == sizeof e ? 0 : -ZJ_ENOSPC;
}

/* Walk an absolute path. With parent set, stop one short and leave the last name there. */
static struct inode *walk(const char *path, char *parent, int *err)
{
    struct inode *ip = iget(ROOT_INO);
    *err = 0;
    for (;;) {
        char name[28]; size_t n = 0;
        while (*path == '/') path++;
        if (!*path) { if (parent) { iput(ip); *err = -ZJ_EINVAL; return NULL; } return ip; }
        while (*path && *path != '/') { if (n + 1 < sizeof name) name[n++] = *path; path++; }
        name[n] = 0;
        while (*path == '/') path++;
        if (ip->d.type != T_DIR) { iput(ip); *err = -ZJ_ENOTDIR; return NULL; }
        if (parent && !*path) { strlcpy(parent, name, 28); return ip; }
        u32 ino = dir_find(ip, name, NULL);
        iput(ip);
        ip = ino ? iget(ino) : NULL;
        if (!ip) { *err = -ZJ_ENOENT; return NULL; }
    }
}

static struct inode *create(const char *path, u16 type, int *err)
{
    char name[28];
    struct inode *dir = walk(path, name, err), *ip = NULL;
    if (!dir) return NULL;
    if (dir_find(dir, name, NULL)) { *err = -ZJ_EEXIST; iput(dir); return NULL; }
    i64 ino = bitmap_alloc(super.ibmap, super.ninodes);
    if (ino > 0) ip = iget((u32)ino);
    if (!ip) { *err = -ZJ_ENOSPC; iput(dir); return NULL; }
    memset(&ip->d, 0, sizeof ip->d);
    ip->d.type = type; ip->d.nlink = 1;
    iupdate(ip);                                /* the inode first, then the name that points at it */
    *err = dir_add(dir, name, (u32)ino);
    iput(dir);
    if (*err) { bitmap_free(super.ibmap, (u32)ino); iput(ip); return NULL; }
    return ip;
}

int fs_mkdir(const char *path)
{
    int e;
    if (!mounted) return -ZJ_EIO;
    sleep_lock(&lock);
    iput(create(path, T_DIR, &e));
    sleep_unlock(&lock);
    return e;
}

int fs_unlink(const char *path)
{
    if (!mounted) return -ZJ_EIO;
    char name[28]; int e; u64 off;
    sleep_lock(&lock);
    struct inode *dir = walk(path, name, &e), *ip = NULL;
    if (dir) {
        u32 ino = dir_find(dir, name, &off);
        ip = ino ? iget(ino) : NULL;
        if (!ip) e = -ZJ_ENOENT;
        else if (ip->ref > 1) e = -ZJ_EBUSY;    /* still open somewhere */
        else if (ip->d.type == T_DIR) {
            struct dent en;
            for (u64 o = 0; o < ip->d.size && !e; o += sizeof en) { iio(ip, o, 0, &en, sizeof en, false); if (en.ino) e = -ZJ_EBUSY; }
        }
        if (!e) {
            struct dent none = { 0 };
            iio(dir, off, 0, &none, sizeof none, true);     /* the name first, then what it named */
            itrunc(ip);
            ip->d.type = T_FREE;
            iupdate(ip);
            bitmap_free(super.ibmap, ino);
        }
        iput(ip);
        iput(dir);
    }
    sleep_unlock(&lock);
    return e;
}

/* ---------- open files ---------- */
static struct spinlock file_lock;
void file_init(void) { spin_init(&file_lock, "file"); }

int fs_open(const char *path, int flags, struct file **out)
{
    int e = 0;
    if (!mounted) return -ZJ_ENOENT;
    struct file *f = kzalloc(sizeof *f);
    if (!f) return -ZJ_ENOMEM;
    sleep_lock(&lock);
    struct inode *ip = walk(path, NULL, &e);
    if (!ip && e == -ZJ_ENOENT && (flags & ZJ_O_CREATE)) ip = create(path, T_FILE, &e);
    if (ip && (flags & ZJ_O_WRITE) && ip->d.type == T_DIR) { iput(ip); ip = NULL; e = -ZJ_EISDIR; }
    if (ip && (flags & ZJ_O_TRUNC) && (flags & ZJ_O_WRITE)) itrunc(ip);
    sleep_unlock(&lock);
    if (!ip) { kfree(f); return e; }
    *f = (struct file){ .type = FD_INODE, .ref = 1, .readable = flags & ZJ_O_READ, .writable = flags & ZJ_O_WRITE, .ip = ip };
    *out = f;
    return 0;
}

static i64 file_io(struct file *f, u64 ubuf, u64 n, bool write)
{
    if (!(write ? f->writable : f->readable)) return -ZJ_EBADF;
    sleep_lock(&lock);
    i64 r = f->ip->d.type == T_DIR ? -ZJ_EISDIR : iio(f->ip, f->off, ubuf, NULL, n, write);
    if (r > 0) f->off += (u64)r;
    sleep_unlock(&lock);
    return r;
}
i64 file_read(struct file *f, u64 ubuf, u64 n) { return file_io(f, ubuf, n, false); }
i64 file_write(struct file *f, u64 ubuf, u64 n) { return file_io(f, ubuf, n, true); }

struct file *file_dup(struct file *f) { spin_lock(&file_lock); f->ref++; spin_unlock(&file_lock); return f; }
void file_close(struct file *f)
{
    spin_lock(&file_lock);
    bool gone = --f->ref == 0;
    spin_unlock(&file_lock);
    if (!gone) return;
    sleep_lock(&lock);
    iput(f->ip);
    sleep_unlock(&lock);
    kfree(f);
}

int file_readdir(struct file *f, u64 udirent)   /* 1 for an entry, 0 at the end */
{
    struct dent e; struct zj_dirent o = { 0 };
    int r = 0;
    sleep_lock(&lock);
    if (f->ip->d.type != T_DIR) r = -ZJ_ENOTDIR;
    while (!r && f->off < f->ip->d.size) {
        iio(f->ip, f->off, 0, &e, sizeof e, false);
        f->off += sizeof e;
        if (!e.ino) continue;
        struct inode *ip = iget(e.ino);
        if (!ip) { r = -ZJ_EIO; break; }
        o.ino = e.ino; o.type = ip->d.type; o.size = ip->d.size;
        strlcpy(o.name, e.name, sizeof o.name);
        iput(ip);
        r = 1;
    }
    sleep_unlock(&lock);
    return r == 1 && copyout(udirent, &o, sizeof o) ? -ZJ_EFAULT : r;
}

/* Read a whole program into contiguous pages for exec. Plain names are looked for in /bin. */
void *fs_slurp(const char *path, u64 *size, int *order)
{
    char full[64]; int e;
    if (*path != '/') { ksnprintf(full, sizeof full, "/bin/%s", path); path = full; }
    sleep_lock(&lock);
    struct inode *ip = walk(path, NULL, &e);
    void *buf = NULL;
    if (ip && ip->d.type == T_FILE && ip->d.size && ip->d.size <= MEGAPAGE) {
        *order = 0;
        while (((u64)PGSIZE << *order) < ip->d.size) ++*order;
        buf = page_alloc(*order);
        if (buf && iio(ip, 0, 0, buf, ip->d.size, false) != (i64)ip->d.size) { page_free(buf, *order); buf = NULL; }
        *size = ip->d.size;
    }
    iput(ip);
    sleep_unlock(&lock);
    return buf;
}
