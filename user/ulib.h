/* The user library: system calls, printf, strings, a small heap, threads. */
#ifndef ULIB_H
#define ULIB_H
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include "zj/abi.h"
#ifdef __cplusplus
extern "C" {
#endif

long __syscall(long a0, long a1, long a2, long a3, long a4, long a5, long num);

void  exit(int status) __attribute__((noreturn));
int   fork(void);
int   exec(const char *path, char *const argv[]);
int   wait(int *status);
int   waitstat(int *status, struct zj_procstat *);
int   getpid(void);
void  yield(void);
void  sleep_ms(unsigned ms);
void *sbrk(long delta);
long  write(int fd, const void *buf, size_t n);
long  read(int fd, void *buf, size_t n);
int   open(const char *path, int flags);
int   close(int fd);
int   unlink(const char *path);
int   mkdir(const char *path);
int   readdir(int fd, struct zj_dirent *);
int   affinity(unsigned mask);
void *mmap(size_t len, int flags);              /* NULL on failure */
int   munmap(void *p, size_t len);
int   pin(void *p, size_t len);                 /* NULL, 0: the whole address space */
int   hartstat(int cpu, struct zj_hartstat *);
int   trace_read(int cpu, struct zj_trace *, size_t max);
int   settickets(int n);
int   kill(int pid);
void  poweroff(int status) __attribute__((noreturn));
int   olog_append(int type, const void *buf, size_t n);
int   olog_commit(void);
int   olog_read(uint64_t *cursor, struct zj_olog_rec *, void *buf, size_t max);
int   olog_info(struct zj_olog_info *);
int   sysinfo(struct zj_sysinfo *);
int   psinfo(int idx, struct zj_psinfo *);
int   pmu(int event, uint64_t *value);
int   sync(void);

/* Threads share everything but registers and file tables. Join by waiting for the pid. */
int   thread(void (*fn)(void *), void *arg, size_t stack);
void  join(int tid);

void  printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
int   snprintf(char *, size_t, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
void *memset(void *, int, size_t);
void *memcpy(void *, const void *, size_t);
void *memmove(void *, const void *, size_t);
int   memcmp(const void *, const void *, size_t);
size_t strlen(const char *);
int   strcmp(const char *, const char *);
int   strncmp(const char *, const char *, size_t);
long  atoi(const char *);
void *malloc(size_t);                           /* never returns memory to the kernel */
void  free(void *);
void  sort_u32(uint32_t *a, size_t n);
void  sort_u64(uint64_t *a, size_t n);

static inline uint64_t rdcycle(void) { uint64_t v; __asm__ volatile("rdcycle %0" : "=r"(v)); return v; }
static inline uint64_t rdtime(void)  { uint64_t v; __asm__ volatile("rdtime %0" : "=r"(v)); return v; }
static inline void cpu_relax(void)   { __asm__ volatile("nop" ::: "memory"); }
uint64_t timebase(void);
uint64_t now_us(void);

#define die(...) do { printf(__VA_ARGS__); exit(1); } while (0)
#ifdef __cplusplus
}
#endif
#endif
