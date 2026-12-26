/* PROF="6300,600": from that frame, sample the main thread every millisecond of real time for 600 frames,
   write frames/prof.bin (addresses) and frames/prof.maps, then exit.  profile.py reads them. */
#define _GNU_SOURCE
#if defined _WIN32 || defined PLAT                                /* the sampling profiler is for the WSL build only */
void prof_frame(unsigned long frame) { (void)frame; }
#else
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/time.h>
#include <ucontext.h>
#include <execinfo.h>
#include <unistd.h>

#define MAX (1 << 20)
#define DEPTH 10
static unsigned long long pc[MAX][DEPTH];
static volatile int n;
static void sample(int sig, siginfo_t* info, void* u) {
    (void)sig; (void)info;
    int slot = __atomic_fetch_add(&n, 1, __ATOMIC_RELAXED);   /* several threads may sample at once */
    if (slot >= MAX) return;
    void* bt[DEPTH + 2];
    int k = backtrace(bt, DEPTH + 2);        /* [0] this handler, [1] the signal trampoline */
    pc[slot][0] = ((ucontext_t*)u)->uc_mcontext.gregs[REG_RIP];
    for (int i = 1; i < DEPTH; i++) pc[slot][i] = i + 2 < k ? (unsigned long long)bt[i + 2] : 0;
}
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

void prof_frame(unsigned long frame) {
    static unsigned long from, count;
    static int asked;
    static double t0;
    if (!asked) { asked = 1; const char* s = getenv("PROF"); if (s) sscanf(s, "%lu,%lu", &from, &count); }
    if (!count) return;
    if (!t0 && frame >= from) {
        void* warm[2];
        backtrace(warm, 2);                  /* load the unwinder outside the handler */
        struct sigaction a;
        memset(&a, 0, sizeof a);
        a.sa_sigaction = sample;
        a.sa_flags = SA_SIGINFO | SA_RESTART;
        int cpu = getenv("PROF_CPU") != 0;   /* every thread's CPU time instead of the game thread's real time */
        sigaction(cpu ? SIGPROF : SIGALRM, &a, 0);
        struct itimerval it = { { 0, 1000 }, { 0, 1000 } };
        setitimer(cpu ? ITIMER_PROF : ITIMER_REAL, &it, 0);
        t0 = now();
        from = frame;
    } else if (t0 && frame >= from + count) {
        struct itimerval off = { { 0, 0 }, { 0, 0 } };
        setitimer(getenv("PROF_CPU") ? ITIMER_PROF : ITIMER_REAL, &off, 0);
        printf("[prof] %lu frames in %.2f s = %.1f frames/s, %d samples\n", frame - from, now() - t0, (frame - from) / (now() - t0), n);
        FILE* f = fopen("frames/prof.bin", "wb");
        fwrite(pc, 8 * DEPTH, n < MAX ? n : MAX, f);
        fclose(f);
        FILE* m = fopen("/proc/self/maps", "r");
        f = fopen("frames/prof.maps", "w");
        for (int c; (c = fgetc(m)) != EOF;) fputc(c, f);
        fclose(f);
        fflush(stdout);
        _exit(0);
    }
}
#endif
