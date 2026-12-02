/* miyoo_worker: the Mini's second core (see miyoo_worker.h). */
#if defined(MIYOO)
#define _GNU_SOURCE
#include "miyoo_worker.h"
/* The port's savestate.h (every handheld port has one next to its platform files): SAVESTATE_EXCLUDE,
 * and in the kit ports hh_game.h's HH_ENV. A state load rewrites the save-state region; the handoff's
 * counters and flags must never be rolled back under a live worker (it would then wait for a job that
 * already came, or the caller for a worker that never started: a state saved with the worker on and
 * loaded with it off, or before it started). Found by the GoldenEye port, 2026-10-09. */
#if defined(__has_include)
#if __has_include("savestate.h")
#include "savestate.h"
#endif
#endif
#ifndef SAVESTATE_EXCLUDE
#define SAVESTATE_EXCLUDE
#endif
#include <linux/futex.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

/* The A/B switch's name: the port's own prefix (-DMIYOO_WORKER_ENV='"MK64_THREADS"'), else HH_ENV's. */
#ifndef MIYOO_WORKER_ENV
#if defined(HH_ENV)
#define MIYOO_WORKER_ENV HH_ENV("THREADS")
#else
#define MIYOO_WORKER_ENV "MIYOO_THREADS"
#endif
#endif

/* How long each side spins before sleeping, by the clock (read every 256 spins: a vDSO read is ~130 ns).
 * Big triangles come every ~100-200 us while a frame draws, so the worker keeps spinning through a
 * frame's drawing and sleeps only across the game logic between frames; a futex wake per split (tens of
 * us on the device) would eat the gain (GoldenEye). The caller's wait is usually short:
 * both shares end together. */
#define WORKER_SPIN_NS 2000000LL
#define CALLER_SPIN_NS 2000000LL

static volatile int sReady SAVESTATE_EXCLUDE = -1;
static void (*volatile sFn)(void *) SAVESTATE_EXCLUDE;
static void *volatile sArg SAVESTATE_EXCLUDE;
static volatile int sSeq SAVESTATE_EXCLUDE;           /* jobs handed over */
static volatile int sDone SAVESTATE_EXCLUDE;          /* jobs finished */
static volatile int sClaim SAVESTATE_EXCLUDE;         /* jobs claimed, by the worker or (not started yet) the caller */
static unsigned sStolen SAVESTATE_EXCLUDE;            /* jobs the caller ran itself (the worker had not started them) */
static int sStealOn SAVESTATE_EXCLUDE = -1;
static volatile int sWorkerAsleep SAVESTATE_EXCLUDE;  /* the worker is (about to be) in futex_wait on sSeq */
static volatile int sCallerAsleep SAVESTATE_EXCLUDE;  /* the caller is (about to be) in futex_wait on sDone */
static unsigned sJobs SAVESTATE_EXCLUDE, sSleeps SAVESTATE_EXCLUDE;
static unsigned long long sSpins SAVESTATE_EXCLUDE;
static int sCallerCpu SAVESTATE_EXCLUDE = 0, sWorkerCpu SAVESTATE_EXCLUDE = 1, sOff SAVESTATE_EXCLUDE;

static inline void cpu_relax(void) {
#if defined(__arm__) || defined(__aarch64__)
    __asm__ __volatile__("yield" ::: "memory");
#else
    __asm__ __volatile__("" ::: "memory");
#endif
}
static inline int ld(volatile int *p) { return __atomic_load_n(p, __ATOMIC_SEQ_CST); }
static inline void st(volatile int *p, int v) { __atomic_store_n(p, v, __ATOMIC_SEQ_CST); }
static void fwait(volatile int *addr, int val) { syscall(SYS_futex, (int *) addr, FUTEX_WAIT_PRIVATE, val, NULL, NULL, 0); }
static void fwake(volatile int *addr) { syscall(SYS_futex, (int *) addr, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0); }
static long long now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000000LL + t.tv_nsec; }
/* Spin until *p != v or about `ns` have passed; returns the spins. */
static unsigned spin_while_eq(volatile int *p, int v, long long ns) {
    unsigned n = 0;
    long long end = 0;
    while (ld(p) == v) {
        cpu_relax();
        if ((++n & 255) == 0) {
            const long long t = now_ns();
            if (!end) end = t + ns;
            else if (t >= end) break;
        }
    }
    return n;
}

/* miyoo_worker_share (the pipelined renderer). One word holds the items left, [lo, hi), and the chunk size:
 * the caller takes from lo upwards, the worker from hi downwards, each with a compare-and-swap of the whole word, so
 * every item is run exactly once. The descriptor (fn, ctx) is read only after a successful take, and the caller posts
 * the next share only once every item of this one is done, so a take always runs the share that is posted (a stale
 * word that compares equal to a later share's word takes that share's items, which is just as right). sShDone counts
 * the worker's items, added after they ran (release): the caller waits for it, then reads their outputs. */
#define SH_LO(w) ((int) ((w) & 1023u))
#define SH_HI(w) ((int) (((w) >> 10) & 1023u))
#define SH_CHUNK(w) ((int) ((w) >> 20))
static void (*volatile sShFn)(void *, int, int) SAVESTATE_EXCLUDE;
static void *volatile sShCtx SAVESTATE_EXCLUDE;
static unsigned sShWord __attribute__((aligned(64))) SAVESTATE_EXCLUDE;
static int sShDone __attribute__((aligned(64))) SAVESTATE_EXCLUDE;
static unsigned long long sShItems SAVESTATE_EXCLUDE, sShHelped SAVESTATE_EXCLUDE;
static int sShOn SAVESTATE_EXCLUDE = -1;

int miyoo_worker_help(void) {
    int ran = 0;
    unsigned w = __atomic_load_n(&sShWord, __ATOMIC_ACQUIRE);
    while (SH_LO(w) < SH_HI(w)) {
        const int hi = SH_HI(w), a = hi - SH_CHUNK(w) > SH_LO(w) ? hi - SH_CHUNK(w) : SH_LO(w);
        const unsigned nw = (w & ~(1023u << 10)) | ((unsigned) a << 10);
        if (!__atomic_compare_exchange_n(&sShWord, &w, nw, 1, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) continue;
        sShFn(sShCtx, a, hi);
        __atomic_fetch_add(&sShDone, hi - a, __ATOMIC_RELEASE);
        ran += hi - a;
        w = __atomic_load_n(&sShWord, __ATOMIC_ACQUIRE);
    }
    sShHelped += (unsigned) ran; /* (the worker's own counter: read for the report only) */
    return ran;
}

void miyoo_worker_share(void (*fn)(void *, int, int), void *ctx, int n, int chunk) {
    if (sShOn < 0) { const char *e = getenv("PORT_SHARE"); sShOn = !(e && e[0] == '0'); }
    if (sReady != 1 || !sShOn || n <= chunk || n > 1023 || chunk < 1 || chunk > 255) { fn(ctx, 0, n); return; }
    sShFn = fn;
    sShCtx = ctx;
    __atomic_store_n(&sShDone, 0, __ATOMIC_RELAXED);
    unsigned w = ((unsigned) chunk << 20) | ((unsigned) n << 10);
    __atomic_store_n(&sShWord, w, __ATOMIC_RELEASE);
    int mine = 0;
    while (SH_LO(w) < SH_HI(w)) {
        const int lo = SH_LO(w), b = lo + SH_CHUNK(w) < SH_HI(w) ? lo + SH_CHUNK(w) : SH_HI(w);
        const unsigned nw = (w & ~1023u) | (unsigned) b;
        if (!__atomic_compare_exchange_n(&sShWord, &w, nw, 1, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) continue;
        fn(ctx, lo, b);
        mine += b - lo;
        w = __atomic_load_n(&sShWord, __ATOMIC_ACQUIRE);
    }
    const int want = n - mine; /* the worker's items: all taken by now, wait until they are done */
    while (__atomic_load_n(&sShDone, __ATOMIC_ACQUIRE) != want) cpu_relax();
    sShItems += (unsigned) n;
}

void miyoo_worker_share_stats(unsigned long long *items, unsigned long long *helped) {
    if (items) *items = sShItems;
    if (helped) *helped = sShHelped;
    sShItems = sShHelped = 0;
}

/* The worker's idle spin: as spin_while_eq, but it runs shared items as they come (and spins on after them). */
static void spin_help(volatile int *p, int v, long long ns) {
    unsigned n = 0;
    long long end = 0;
    while (ld(p) == v) {
        const unsigned w = __atomic_load_n(&sShWord, __ATOMIC_RELAXED);
        if (SH_LO(w) < SH_HI(w) && miyoo_worker_help()) { end = 0; continue; }
        cpu_relax();
        if ((++n & 255) == 0) {
            const long long t = now_ns();
            if (!end) end = t + ns;
            else if (t >= end) break;
        }
    }
}

extern int gPortPlay; /* port/platform/play.c */
void miyoo_worker_pin_self(int cpu) {
    cpu_set_t set;
    /* Only on the device's two cores in play mode: in headless runs under qemu the pinning reaches the Docker VM and
     * put every emulated run on the same two CPUs. The worker never changes a pixel. */
    if (!gPortPlay) return;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    sched_setaffinity(0, sizeof(set), &set);
}

void host_fpu_check(const char *thread); /* port/platform/host_fpu.c: aborts unless flush-to-zero is set */
static void *worker_main(void *unused) {
    (void) unused;
    host_fpu_check("renderer worker"); /* flush-to-zero, inherited from main (port/platform/host_fpu.c) */
    if (sWorkerCpu >= 0) miyoo_worker_pin_self(sWorkerCpu);
    int seen = 0;
    for (;;) {
        spin_help(&sSeq, seen, WORKER_SPIN_NS);
        while (ld(&sSeq) == seen) {   /* idle: sleep until the next run (Dekker with run's store) */
            st(&sWorkerAsleep, 1);
            if (ld(&sSeq) == seen) fwait(&sSeq, seen);
            st(&sWorkerAsleep, 0);
        }
        seen = ld(&sSeq);
        int expect = seen - 1; /* claim it, unless the caller took it back (miyoo_worker_wait) */
        if (!__atomic_compare_exchange_n(&sClaim, &expect, seen, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) continue;
        sFn(sArg);
        st(&sDone, seen);
        if (ld(&sCallerAsleep)) fwake(&sDone);
    }
    return NULL;
}

void miyoo_worker_config(int caller_cpu, int worker_cpu, int off) {
    sCallerCpu = caller_cpu;
    sWorkerCpu = worker_cpu;
    sOff = off;
}

int miyoo_worker_start(void) {
    if (sReady >= 0) return sReady;
    sReady = 0;
    const char *e = getenv(MIYOO_WORKER_ENV);
    const long cores = sysconf(_SC_NPROCESSORS_ONLN);
    if (e && e[0] == '1') { fprintf(stderr, "worker: off (%s=1), %ld cores online\n", MIYOO_WORKER_ENV, cores); return 0; }
    if (sOff) { fprintf(stderr, "worker: off (PORT_DRAW_CORES), %ld cores online\n", cores); return 0; }
    if (cores < 2) { fprintf(stderr, "worker: off, %ld core online\n", cores); return 0; }
    pthread_t t;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 256 * 1024);
    if (pthread_create(&t, &a, worker_main, NULL) != 0) { fprintf(stderr, "worker: off, pthread_create failed\n"); return 0; }
    pthread_attr_destroy(&a);
    pthread_detach(t);
    if (sCallerCpu >= 0) miyoo_worker_pin_self(sCallerCpu); /* by default the caller (drawing) on core 0, the worker on 1 */
    sReady = 1;
    if (sCallerCpu == 0 && sWorkerCpu == 1)
        fprintf(stderr, "worker: on, %ld cores online (game thread on core 0, worker on core 1)\n", cores);
    else
        fprintf(stderr, "worker: on, %ld cores online (the render thread's helper; worker on core %d, -1: not pinned)\n", cores,
                sWorkerCpu);
    return 1;
}

int miyoo_worker_ready(void) { return sReady == 1; }
unsigned miyoo_worker_stolen(void) { return sStolen; }

void miyoo_worker_run(void (*fn)(void *), void *arg) {
    if (sReady != 1) { fn(arg); return; }  /* no worker: the job runs here, and wait returns at once */
    sFn = fn;
    sArg = arg;
    st(&sSeq, ld(&sSeq) + 1);
    if (ld(&sWorkerAsleep)) fwake(&sSeq);
    sJobs++;
}

/* The caller's wait. A job the worker has not started yet (it shares a core with the game thread in play mode, and
 * the kernel ran that one) is taken back and run here: the caller would otherwise wait for a whole time slice, idle,
 * and the job's rules (disjoint rows, nothing order-dependent, the edge notes kept apart by tEnShare) make the
 * pixels the same whichever core runs it. A steal job (MM_STEALROWS, the bands) finds its rows taken and returns;
 * the stream finds its stop. PORT_WORKER_STEAL=0: always wait for the worker. */
void miyoo_worker_wait(void) {
    if (sReady != 1) return;
    const int want = ld(&sSeq);
    if (ld(&sDone) == want) return;
    if (sStealOn < 0) { const char *e = getenv("PORT_WORKER_STEAL"); sStealOn = !(e && e[0] == '0'); }
    int expect = want - 1;
    if (sStealOn && __atomic_compare_exchange_n(&sClaim, &expect, want, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        sFn(sArg);
        st(&sDone, want);
        sStolen++;
        return;
    }
    /* sDone only moves up to want: spin while it still holds the value before */
    sSpins += spin_while_eq(&sDone, want - 1, CALLER_SPIN_NS);
    if (ld(&sDone) == want) return;
    sSleeps++;
    while (ld(&sDone) != want) {
        st(&sCallerAsleep, 1);
        const int d = ld(&sDone);
        if (d != want) fwait(&sDone, d);
        st(&sCallerAsleep, 0);
    }
}

void miyoo_worker_stats(unsigned *jobs, unsigned *sleeps, unsigned long long *spins) {
    if (jobs) *jobs = sJobs;
    if (sleeps) *sleeps = sSleeps;
    if (spins) *spins = sSpins;
    sJobs = sSleeps = 0;
    sSpins = 0;
}
#endif
