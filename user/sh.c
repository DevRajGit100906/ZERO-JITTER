/* A shell: read a line, fork, exec, wait. A trailing & runs it in the background. */
#include "ulib.h"

static void help(void)
{
    printf("builtins: help exit poweroff\nprograms: ls cat echo ps stat usertests workload stride\n"
           "          faultbench lockbench switchbench litmus noise\n"
           "          isotest logbench engine\n"
           "keys: Ctrl-P lists processes, Ctrl-T dumps the trap tracer\n");
}

int main(void)
{
    static char line[256];
    char *argv[16];
    printf("zj shell; try help\n");
    for (;;) {
        printf("$ ");
        long n = read(0, line, sizeof line - 1);
        if (n <= 0) exit(0);
        line[n] = 0;
        int argc = 0, bg = 0;
        for (char *s = line; *s && argc < 15;) {
            while (*s == ' ' || *s == '\n' || *s == '\t') *s++ = 0;
            if (!*s) break;
            argv[argc++] = s;
            while (*s && *s != ' ' && *s != '\n' && *s != '\t') s++;
        }
        if (argc && !strcmp(argv[argc - 1], "&")) { bg = 1; argc--; }
        argv[argc] = NULL;
        if (!argc) continue;
        if (!strcmp(argv[0], "exit")) exit(0);
        if (!strcmp(argv[0], "poweroff")) poweroff(0);
        if (!strcmp(argv[0], "help")) { help(); continue; }
        int pid = fork();
        if (pid < 0) { printf("sh: fork failed: %d\n", pid); continue; }
        if (pid == 0) {
            int e = exec(argv[0], argv);
            die("sh: %s: %s\n", argv[0], e == -ZJ_ENOENT ? "not found" : "cannot run");
        }
        if (bg) { printf("[%d]\n", pid); continue; }
        int status, got;
        while ((got = wait(&status)) != pid && got > 0) printf("[%d] done, status %d\n", got, status);
        if (status & ZJ_STATUS_KILLED) printf("sh: %s was killed (cause %d)\n", argv[0], status & 0xff);
        else if (status) printf("sh: %s exited with %d\n", argv[0], status);
    }
}
