/* System calls: number in a7, arguments in a0 to a5, result in a0. Pointers from user
 * space are only ever touched through copyin and copyout. */
#include "kernel.h"

#define MAXPATH 128

static i64 alloc_fd(struct proc *p, struct file *f)
{
    for (int i = 3; i < NOFILE; i++) if (!p->ofile[i]) { p->ofile[i] = f; return i; }
    file_close(f);
    return -ZJ_EMFILE;
}
static struct file *fd_file(struct proc *p, u64 fd) { return fd < NOFILE ? p->ofile[fd] : NULL; }

static i64 sys_write(struct proc *p, u64 fd, u64 ubuf, u64 n)
{
    if (fd != 1 && fd != 2) { struct file *f = fd_file(p, fd); return f ? file_write(f, ubuf, n) : -ZJ_EBADF; }
    char buf[256];
    for (u64 done = 0; done < n;) {
        u64 k = MIN(n - done, sizeof buf);
        if (copyin(buf, ubuf + done, k)) return -ZJ_EFAULT;
        kputs_n(buf, k);
        done += k;
    }
    return (i64)n;
}

static i64 sys_exec(u64 upath, u64 uargv)
{
    char path[MAXPATH], *argv[MAXARG + 1];
    if (copyinstr(path, upath, sizeof path) < 0) return -ZJ_EFAULT;
    char *strs = page_alloc(0);
    if (!strs) return -ZJ_ENOMEM;
    i64 r = 0; u64 used = 0; int argc = 0;
    for (;; argc++) {
        u64 uarg;
        if (argc > MAXARG || copyin(&uarg, uargv + 8 * (u64)argc, 8)) { r = -ZJ_EFAULT; break; }
        if (!uarg) break;
        if (argc == MAXARG) { r = -ZJ_EINVAL; break; }
        int n = copyinstr(strs + used, uarg, PGSIZE - used);
        if (n < 0) { r = -ZJ_EFAULT; break; }
        argv[argc] = strs + used;
        used += (u64)n + 1;
    }
    if (!r) { argv[argc] = NULL; r = proc_exec(path, argv); }
    page_free(strs, 0);
    return r;
}

static i64 sys_mmap(struct proc *p, u64 len, u64 flags)
{
    struct mm *mm = p->mm;
    bool huge = flags & ZJ_MAP_HUGE;
    len = ALIGN_UP(len, huge ? MEGAPAGE : PGSIZE);
    if (!len || len > (16UL << 30)) return -ZJ_EINVAL;
    spin_lock(&mm->lock);
    u64 start = mm->mmap_next;
    int e = mm_add_vma(mm, start, start + len, PTE_R | PTE_W,
                       (huge ? VMA_HUGE : 0) | (flags & ZJ_MAP_SHARED ? VMA_SHARED : 0));
    if (!e) mm->mmap_next = ALIGN_UP(start + len, MEGAPAGE) + MEGAPAGE;     /* a guard gap between maps */
    spin_unlock(&mm->lock);
    if (!e && (flags & ZJ_MAP_POPULATE)) e = mm_populate(mm, start, start + len);
    if (e == -ZJ_ENOMEM) mm_unmap(mm, start, len);
    return e ? e : (i64)start;
}

static i64 sys_olog_append(u64 type, u64 ubuf, u64 len)
{
    return len > ZJ_REC_MAX ? -ZJ_EINVAL : olog_append((u32)type, ubuf, NULL, (u32)len);
}
static i64 sys_olog_read(u64 ucursor, u64 urec, u64 ubuf, u64 max)
{
    u64 cur; struct zj_olog_rec rec;
    if (copyin(&cur, ucursor, 8)) return -ZJ_EFAULT;
    int r = olog_read(&cur, &rec, ubuf, (u32)max);
    if (r > 0 && (copyout(ucursor, &cur, 8) || copyout(urec, &rec, sizeof rec))) return -ZJ_EFAULT;
    return r;
}

static i64 sys_sysinfo(u64 u)
{
    struct zj_sysinfo s = { .timebase = machine.timebase, .ram_bytes = machine.ram_size, .free_bytes = pages_free() * PGSIZE,
        .hz = tick_hz, .vm_faults = vm_faults_total, .ncpu = (u32)machine.ncpu, .isolated_mask = isolated_mask,
        .online_mask = online_mask, .tick_mode = tick_mode };
    strlcpy(s.sched, policy->name, sizeof s.sched);
    return copyout(u, &s, sizeof s) ? -ZJ_EFAULT : 0;
}

static i64 dispatch(struct proc *p, u64 num, u64 a0, u64 a1, u64 a2, u64 a3)
{
    char path[MAXPATH];
    switch (num) {
    case SYS_exit: proc_exit((int)(a0 & 0xff));
    case SYS_fork: return proc_fork();
    case SYS_exec: return sys_exec(a0, a1);
    case SYS_wait: {
        int status; struct zj_procstat st;
        int pid = proc_wait(&status, &st);
        if (pid > 0 && a0 && copyout(a0, &status, sizeof status)) return -ZJ_EFAULT;
        if (pid > 0 && a1 && copyout(a1, &st, sizeof st)) return -ZJ_EFAULT;
        return pid;
    }
    case SYS_getpid: return p->pid;
    case SYS_yield: yield(); return 0;
    case SYS_sleep: sleep_ms(a0); return 0;
    case SYS_sbrk: return mm_sbrk(p->mm, (i64)a0);
    case SYS_write: return sys_write(p, a0, a1, a2);
    case SYS_read: {
        if (a0 == 0) return console_read(a1, a2);
        struct file *f = fd_file(p, a0);
        return f ? file_read(f, a1, a2) : -ZJ_EBADF;
    }
    case SYS_open: {
        struct file *f;
        if (copyinstr(path, a0, sizeof path) < 0) return -ZJ_EFAULT;
        int e = fs_open(path, (int)a1, &f);
        return e ? e : alloc_fd(p, f);
    }
    case SYS_close: {
        struct file *f = fd_file(p, a0);
        if (!f) return -ZJ_EBADF;
        p->ofile[a0] = NULL;
        file_close(f);
        return 0;
    }
    case SYS_unlink: return copyinstr(path, a0, sizeof path) < 0 ? -ZJ_EFAULT : fs_unlink(path);
    case SYS_mkdir:  return copyinstr(path, a0, sizeof path) < 0 ? -ZJ_EFAULT : fs_mkdir(path);
    case SYS_readdir: { struct file *f = fd_file(p, a0); return f ? file_readdir(f, a1) : -ZJ_EBADF; }
    case SYS_time: return (i64)rdtime();
    case SYS_thread: return proc_thread(a0, a1, a2, a3);
    case SYS_affinity: return proc_affinity((u32)a0);
    case SYS_mmap: return sys_mmap(p, a0, a1);
    case SYS_munmap: return mm_unmap(p->mm, a0, a1);
    case SYS_pin: return mm_pin(p->mm, a0, a1);
    case SYS_hartstat: {
        struct zj_hartstat s;
        if (a0 >= (u64)machine.ncpu) return -ZJ_EINVAL;
        hartstat_get((int)a0, &s);
        return copyout(a1, &s, sizeof s) ? -ZJ_EFAULT : 0;
    }
    case SYS_trace_read: return a0 < (u64)machine.ncpu ? trace_copy((int)a0, a1, a2) : -ZJ_EINVAL;
    case SYS_settickets: if (a0 < 1 || a0 > 10000) return -ZJ_EINVAL; p->tickets = a0; return 0;
    case SYS_kill: return proc_kill((int)a0);
    case SYS_poweroff: bcache_sync(); kprintf("powering off\n"); sbi_shutdown(a0 != 0);
    case SYS_olog_append: return sys_olog_append(a0, a1, a2);
    case SYS_olog_commit: return olog_commit();
    case SYS_olog_read: return sys_olog_read(a0, a1, a2, a3);
    case SYS_olog_info: { struct zj_olog_info i; olog_info(&i); return copyout(a0, &i, sizeof i) ? -ZJ_EFAULT : 0; }
    case SYS_sysinfo: return sys_sysinfo(a0);
    case SYS_ps: {
        struct zj_psinfo i;
        int r = proc_info((int)a0, &i);
        return r == 1 && copyout(a1, &i, sizeof i) ? -ZJ_EFAULT : r;
    }
    case SYS_pmu: { u64 v; int e = pmu_read((int)a0, &v); return e ? e : copyout(a1, &v, 8) ? -ZJ_EFAULT : 0; }
    case SYS_sync: bcache_sync(); return 0;
    default: return -ZJ_ENOSYS;
    }
}

void syscall(struct trapframe *tf)
{
    struct proc *p = myproc();
    /* exec replaces the trap frame and its return value is argc, so a0 is set either way. */
    tf->x[10] = (u64)dispatch(p, tf->x[17], tf->x[10], tf->x[11], tf->x[12], tf->x[13]);
}
