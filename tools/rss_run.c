/* SPDX-License-Identifier: GPL-3.0-or-later */
/* rss-run CMD [ARGS...] - run a command, measure its peak resident set size
 * and wall time, and print one machine-readable line to stdout:
 *
 *     <rss_kib> <wall_ms> <exit>
 *
 * for the D-019 resource-budget harness (tools/perf-budget.sh, T-E-05a). Peak
 * RSS comes from wait4()'s struct rusage ru_maxrss (KiB on Linux) rather than
 * GNU time, so the harness has no external dependency. The child's stdout is
 * sent to /dev/null (we only care about RSS/time/exit); its stderr is inherited
 * so real diagnostics still surface.
 *
 * NOTE (arm64): when the child is `qemu-aarch64 <target>`, ru_maxrss is QEMU's
 * own RSS, not the emulated target's, and the wall time is skewed by emulation.
 * The harness therefore treats every arm64 figure as informational only - real
 * numbers come from the L4-perf VM and the VIM1S (docs/VIM1S.md). `exit` is the
 * child's exit status, or 128+signal if it was killed, or 127 on exec failure. */
#define _DEFAULT_SOURCE          /* wait4() */
#define _POSIX_C_SOURCE 200809L  /* clock_gettime(CLOCK_MONOTONIC) */
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE         /* wait4() + ru_maxrss under _POSIX_C_SOURCE */
#endif
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/resource.h>
#include <sys/types.h>
#include <sys/wait.h>

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: rss-run CMD [ARGS...]\n");
        return 2;
    }

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);

    pid_t pid = fork();
    if (pid < 0) {
        perror("rss-run: fork");
        return 2;
    }
    if (pid == 0) {
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
            if (devnull > STDERR_FILENO) close(devnull);
        }
        execvp(argv[1], &argv[1]);
        _exit(127); /* exec failed */
    }

    int status = 0;
    struct rusage ru;
    memset(&ru, 0, sizeof(ru));
    if (wait4(pid, &status, 0, &ru) < 0) {
        perror("rss-run: wait4");
        return 2;
    }

    clock_gettime(CLOCK_MONOTONIC, &t1);
    long wall_ms = (t1.tv_sec - t0.tv_sec) * 1000
                 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
    if (wall_ms < 0) wall_ms = 0;

    int ec;
    if (WIFEXITED(status))        ec = WEXITSTATUS(status);
    else if (WIFSIGNALED(status)) ec = 128 + WTERMSIG(status);
    else                          ec = -1;

    /* ru_maxrss is KiB on Linux but BYTES on macOS/Darwin; normalise to KiB so
     * the harness does not overstate RSS by 1024x (and falsely fail) there. */
#if defined(__APPLE__)
    long rss_kib = (long)(ru.ru_maxrss / 1024);
#else
    long rss_kib = (long)ru.ru_maxrss;
#endif
    printf("%ld %ld %d\n", rss_kib, wall_ms, ec);
    return 0;
}
