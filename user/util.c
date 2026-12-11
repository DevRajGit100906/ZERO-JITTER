/* The small commands, in one binary that looks at its own name. */
#include "ulib.h"

static int ls(const char *path)
{
    struct zj_dirent d;
    int fd = open(path, ZJ_O_READ), r;
    if (fd < 0) { printf("ls: %s: error %d\n", path, fd); return 1; }
    while ((r = readdir(fd, &d)) == 1) printf("%c %8lu %s\n", d.type == 2 ? 'd' : '-', d.size, d.name);
    if (r < 0) printf("ls: %s is not a directory\n", path);
    close(fd);
    return r < 0;
}
static int cat(const char *path)
{
    char b[512]; long n;
    int fd = open(path, ZJ_O_READ);
    if (fd < 0) { printf("cat: %s: error %d\n", path, fd); return 1; }
    while ((n = read(fd, b, sizeof b)) > 0) write(1, b, (size_t)n);
    close(fd);
    return n < 0;
}
static int ps(void)
{
    static const char *const st[] = { "unused", "embryo", "ready", "running", "sleeping", "zombie" };
    struct zj_psinfo p; int r;
    printf("  pid  ppid cpu state       user us     kern us switches name\n");
    for (int i = 0; (r = psinfo(i, &p)) >= 0; i++)
        if (r) printf("%5d %5d %3d %-8s %10lu  %10lu %8lu %s\n", p.pid, p.ppid, p.cpu, st[p.state],
                      p.utime * 1000000 / timebase(), p.stime * 1000000 / timebase(), p.switches, p.name);
    return 0;
}
static int stat(void)
{
    struct zj_sysinfo s; struct zj_hartstat h;
    sysinfo(&s);
    printf("sched %s, tick %s at %lu Hz, %lu MiB free of %lu\n", s.sched,
           s.tick_mode == 0 ? "periodic" : s.tick_mode == 1 ? "idle" : "full", s.hz, s.free_bytes >> 20, s.ram_bytes >> 20);
    printf("cpu      traps     timer       ipi   device    ecall   fault shootdowns  idle ms\n");
    for (unsigned i = 0; i < s.ncpu; i++) {
        hartstat((int)i, &h);
        printf("%2u%c %9lu %9lu %9lu %8lu %8lu %7lu %10lu %8lu\n", i, h.isolated ? '*' : ' ', h.traps, h.timer, h.ipi,
               h.external, h.ecalls, h.faults, h.shootdowns, h.idle_time * 1000 / s.timebase);
    }
    return 0;
}

int main(int argc, char **argv)
{
    const char *me = argv[0];
    for (const char *s = me; *s; s++) if (*s == '/') me = s + 1;
    if (!strcmp(me, "ls")) return ls(argc > 1 ? argv[1] : "/");
    if (!strcmp(me, "cat")) { int e = 0; for (int i = 1; i < argc; i++) e |= cat(argv[i]); return e; }
    if (!strcmp(me, "echo")) { for (int i = 1; i < argc; i++) printf("%s%s", argv[i], i + 1 < argc ? " " : ""); printf("\n"); return 0; }
    if (!strcmp(me, "ps")) return ps();
    if (!strcmp(me, "stat")) return stat();
    if (!strcmp(me, "mkdir")) return argc > 1 && mkdir(argv[1]);
    if (!strcmp(me, "rm")) return argc > 1 && unlink(argv[1]);
    return 127;
}
