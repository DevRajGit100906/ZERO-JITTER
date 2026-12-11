/* Three spinners with 1:2:3 tickets on one hart: under sched=stride their CPU time must
 * divide 1:2:3. Argument: seconds to run. Fails if any share is off by more than 3%. */
#include "ulib.h"

int main(int argc, char **argv)
{
    unsigned secs = argc > 1 ? (unsigned)atoi(argv[1]) : 3;
    struct zj_sysinfo s; struct zj_procstat st; int pid[3], status;
    uint64_t cpu[3] = { 0 }, total = 0;
    sysinfo(&s);
    affinity(1);
    settickets(10000);                          /* so that we wake on time to stop them */
    for (int i = 0; i < 3; i++) {
        pid[i] = fork();
        if (pid[i] == 0) { settickets(100 * (i + 1)); for (;;) cpu_relax(); }
    }
    sleep_ms(secs * 1000);
    for (int i = 0; i < 3; i++) kill(pid[i]);
    for (int i = 0; i < 3; i++) {
        int p = waitstat(&status, &st);
        for (int j = 0; j < 3; j++) if (pid[j] == p) total += cpu[j] = st.utime + st.stime;
    }
    int ok = 1;
    for (int i = 0; i < 3; i++) {
        long got = (long)(cpu[i] * 10000 / total), want = 10000 * (i + 1) / 6, off = got > want ? got - want : want - got;
        printf("tickets %d: %lu ms, share %ld.%02ld%%, expected %ld.%02ld%%\n", 100 * (i + 1), cpu[i] * 1000 / s.timebase,
               got / 100, got % 100, want / 100, want % 100);
        if (off > 300) ok = 0;
    }
    printf("STRIDE %s (policy %s)\n", ok ? "PASS" : "FAIL", s.sched);
    return !ok;
}
