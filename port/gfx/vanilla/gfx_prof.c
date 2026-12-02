/* gfx_prof: a sampling profiler for the device (renderer speed). Off unless PORT_PROF is set.
 *
 *   PORT_PROF=<file>                 where the samples go (binary, written when the last window ends)
 *   PORT_PROF_FRAMES=a-b[,c-d...]    graphics-frame windows to sample (port_frame_count()); default all frames
 *   PORT_PROF_US=<n>                 the timer's period in CPU microseconds (default 1000)
 *
 * One timer per thread, on that thread's own CPU clock (timer_create on the thread's CPU clock, SIGEV_THREAD_ID): each
 * thread is sampled by the CPU time it uses (a process-wide ITIMER_PROF, tried first, gave the worker a third of its
 * share: the kernel checks the process timer on one core's tick). Threads are looked up in /proc/self/task when a
 * window opens. The kernel checks CPU timers on its tick, so a thread gets at most HZ samples a second (the Miyoo's
 * kernel: 100). Each sample is four words, host
 * order: the graphics frame, the thread id, the interrupted PC and LR. port/tools/prof_report.py symbolises them
 * with the unstripped ELF. Nothing here changes what is drawn: the handler only reads the interrupted context and
 * stores into its own buffer. */
#if defined(__linux__)
#define _GNU_SOURCE
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <dirent.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#ifndef SIGEV_THREAD_ID
#define SIGEV_THREAD_ID 4
#endif
#define PROF_MAX_SAMPLES (1u << 20) /* 16 MB of address space, touched only as it fills */
#define PROF_MAX_WIN 8

static uint32_t (*sBuf)[4];
static volatile uint32_t sN;
static volatile uint32_t sFrame;
static volatile int sOn;
static int sState; /* 0 not read, 1 off, 2 armed, 3 written */
static const char *sPath;
static long sWin[PROF_MAX_WIN][2];
static int sNWin;
static long sUs = 1000;
#define PROF_MAX_THREADS 32
static int sTid[PROF_MAX_THREADS], sNTid;
static int sTimer[PROF_MAX_THREADS];

/* A timer on every thread that has none yet (the renderer's worker starts with the first draw). */
static void prof_threads(void) {
    DIR *d = opendir("/proc/self/task");
    if (d == NULL) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL && sNTid < PROF_MAX_THREADS) {
        const int tid = atoi(e->d_name);
        if (tid <= 0) continue;
        int seen = 0;
        for (int i = 0; i < sNTid; i++) if (sTid[i] == tid) seen = 1;
        if (seen) continue;
        struct sigevent sev;
        memset(&sev, 0, sizeof sev);
        sev.sigev_notify = SIGEV_THREAD_ID;
        sev.sigev_signo = SIGPROF;
        sev._sigev_un._tid = tid;
        const clockid_t clk = (clockid_t) ((~(unsigned) tid) << 3) | 6; /* the thread's CPU clock (sched) */
        int id = -1;
        if (syscall(SYS_timer_create, clk, &sev, &id) != 0) continue;
        struct itimerspec its;
        its.it_interval.tv_sec = sUs / 1000000; its.it_interval.tv_nsec = (sUs % 1000000) * 1000;
        its.it_value = its.it_interval;
        syscall(SYS_timer_settime, id, 0, &its, NULL);
        sTid[sNTid] = tid; sTimer[sNTid] = id; sNTid++;
    }
    closedir(d);
}

static void on_prof(int sig, siginfo_t *si, void *uc_) {
    (void) sig; (void) si;
    if (!sOn) return;
    uint32_t i = __atomic_fetch_add(&sN, 1, __ATOMIC_RELAXED);
    if (i >= PROF_MAX_SAMPLES) return;
    const ucontext_t *uc = (const ucontext_t *) uc_;
    sBuf[i][0] = sFrame;
    sBuf[i][1] = (uint32_t) syscall(SYS_gettid);
#if defined(__arm__)
    sBuf[i][2] = (uint32_t) uc->uc_mcontext.arm_pc;
    sBuf[i][3] = (uint32_t) uc->uc_mcontext.arm_lr;
#else
    sBuf[i][2] = 0; sBuf[i][3] = 0; (void) uc;
#endif
}

static void prof_write(void) {
    for (int i = 0; i < sNTid; i++) syscall(SYS_timer_delete, sTimer[i]);
    sOn = 0;
    uint32_t n = sN < PROF_MAX_SAMPLES ? sN : PROF_MAX_SAMPLES;
    FILE *f = fopen(sPath, "wb");
    if (f != NULL) {
        fwrite(sBuf, 16, n, f);
        fclose(f);
    }
    fprintf(stderr, "[prof] %u samples -> %s (main tid %ld, %d threads timed)\n", n, sPath, (long) getpid(), sNTid);
    sState = 3;
}

static void prof_init(void) {
    sState = 1;
    sPath = getenv("PORT_PROF");
    if (sPath == NULL || !*sPath) return;
    const char *w = getenv("PORT_PROF_FRAMES");
    while (w != NULL && *w && sNWin < PROF_MAX_WIN) {
        char *e;
        long a = strtol(w, &e, 10), b = a;
        if (*e == '-') b = strtol(e + 1, &e, 10);
        sWin[sNWin][0] = a; sWin[sNWin][1] = b; sNWin++;
        w = (*e == ',') ? e + 1 : NULL;
    }
    if (sNWin == 0) { sWin[0][0] = 0; sWin[0][1] = 0x7fffffff; sNWin = 1; }
    void *m = mmap(NULL, (size_t) PROF_MAX_SAMPLES * 16, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED) { fprintf(stderr, "[prof] no buffer\n"); return; }
    sBuf = m;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_prof;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGPROF, &sa, NULL);
    long us = getenv("PORT_PROF_US") ? strtol(getenv("PORT_PROF_US"), NULL, 10) : 1000;
    sUs = us > 0 ? us : 1000;
    fprintf(stderr, "[prof] sampling every %ld us of each thread's CPU into %s, %d window(s), last ends at frame %ld\n", sUs, sPath,
            sNWin, sWin[sNWin - 1][1]);
    sState = 2;
}

/* Called at the start of every drawn frame (gfx_start_frame). */
void gfx_prof_frame(void) {
    if (sState == 0) prof_init();
    if (sState != 2) return;
    extern long port_frame_count(void);
    const long fr = port_frame_count();
    int on = 0;
    for (int i = 0; i < sNWin; i++) if (fr >= sWin[i][0] && fr <= sWin[i][1]) on = 1;
    sFrame = (uint32_t) fr;
    if (on && !sOn) prof_threads();
    sOn = on;
    if (fr > sWin[sNWin - 1][1]) prof_write();
}
#else
void gfx_prof_frame(void) {}
#endif
