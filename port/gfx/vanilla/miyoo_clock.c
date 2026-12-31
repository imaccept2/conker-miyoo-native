/* miyoo_clock: the CPU clock while the game runs (see miyoo_clock.h).
 * From the miyoo64 port kit (MIT). The PLL programming follows the register sequence Onion's cpuclock tool uses
 * (OnionUI src/cpuclock): the CPU clock comes from the MPLL's low-pass-filter (LPF) frequency synthesiser,
 * LPF = 432 MHz * 2^19 / (clk / 16 * post_div / 2). */
#if defined(MIYOO)
#include "miyoo_clock.h"
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define RIU_BASE 0x1F000000u
#define MPLL_BASE (RIU_BASE + 0x103000u * 2)
#define MPLL_SIZE 0x1000u
#define CPUFREQ "/sys/devices/system/cpu/cpu0/cpufreq/"
#define GOV CPUFREQ "scaling_governor"
#define SETSPEED CPUFREQ "scaling_setspeed"
#define MINF CPUFREQ "scaling_min_freq"
#define MAXF CPUFREQ "scaling_max_freq"
#define CURF CPUFREQ "scaling_cur_freq"
#define TOPF CPUFREQ "cpuinfo_max_freq"
#define CPU1_ONLINE "/sys/devices/system/cpu/cpu1/online"
#define RECORD "/tmp/conker-clock.saved"
#define NOWFILE "/tmp/conker-clock.mhz" /* the clock as set, for the bench's sampler; removed by the restore */
#define MHZ_MAX 1800 /* miyoo64's clock on the Mini Plus; Onion's cpuclock goes to 1900 for its heaviest core */
static const uint64_t kDivSrc = 432000000ull * 524288;

/* What was found (the first miyoo_clock_set), as text ready to write back: the restore needs no formatting. */
static struct {
    int valid;
    char gov[24], min[16], max[16], cur[16];
    int pll;     /* MHz read from the PLL */
    int pll_set; /* the PLL was written directly (above the cpufreq table) */
} S;
static volatile int sClaimed; /* a restore took the saved state */
static volatile int sOff;     /* a restore began: the watch keeps its hands off */
static int sWantMHz;          /* the setting (0: none) */
static long sWantSetspeed;    /* scaling_setspeed as the setting left it (kHz) */
static pthread_mutex_t sLock = PTHREAD_MUTEX_INITIALIZER;

/* 283 Mini, 354 Mini Plus, 0 anything else (left alone; Onion's 285, the Mini Flip, included). Onion's runtime.sh
 * writes /tmp/deviceModel at boot from its own test (285 with the Flip's lid sensor, else 354 when the Plus's AXP
 * power chip answers, else 283). PORT_MODEL=<number> stands in for the file (a test of the other model's branch;
 * launch.sh reads it too). */
static int sModelForced;
static int model(void) {
    static int id = -1;
    if (id < 0) {
        const char *t = getenv("PORT_MODEL");
        id = 0;
        if (t && *t) { id = atoi(t); sModelForced = 1; }
        else {
            FILE *f = fopen("/tmp/deviceModel", "r"); /* Onion writes it at boot */
            if (f) { if (fscanf(f, "%d", &id) != 1) id = 0; fclose(f); }
        }
        if (id != 283 && id != 354) id = 0;
    }
    return id;
}
/* The scene clock's cap when none is given: 1800 on a Mini Plus (the clock the miyoo64 games hold there), 1500 on a
 * Mini and on anything not recognised as a Plus (miyoo64's maintainer: a regular Mini runs the game at 1500). */
static int default_cap(void) { return model() == 354 ? 1800 : 1500; }
static const char *model_name(void) { return model() == 354 ? "Mini Plus" : model() == 283 ? "Mini" : "not recognised"; }

static volatile uint16_t *map_pll(int *fd) {
    *fd = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);
    if (*fd < 0) return NULL;
    void *p = mmap(NULL, MPLL_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, *fd, MPLL_BASE);
    if (p == MAP_FAILED) { close(*fd); return NULL; }
    return (volatile uint16_t *)p;
}
static void unmap_pll(volatile uint16_t *p, int fd) { munmap((void *)p, MPLL_SIZE); close(fd); }

static int read_mhz(volatile uint16_t *p16) {
    volatile uint8_t *p8 = (volatile uint8_t *)p16;
    uint32_t lpf = p16[0x2A4] + ((uint32_t)p16[0x2A6] << 16);
    const uint32_t post_div = (p16[0x232] & 0x0F) + 1;
    if (!lpf) lpf = ((uint32_t)p8[0x2C2 << 1] << 16) + ((uint32_t)p8[0x2C1 << 1] << 8) + p8[0x2C0 << 1];
    if (!lpf) return 0;
    return (int)(kDivSrc / lpf * 2 / post_div * 16 / 1000000);
}

static void set_khz(volatile uint16_t *p16, uint32_t khz) {
    const uint32_t post_div = khz >= 800000 ? 2 : khz >= 400000 ? 4 : khz >= 200000 ? 8 : 16;
    const uint32_t rate = khz * 1000 / 16 * post_div / 2;
    const uint32_t lpf = (uint32_t)(kDivSrc / rate);
    uint32_t d = (p16[0x232] & 0x0F) + 1;
    while (post_div > d) { d <<= 1; p16[0x232] = (p16[0x232] & 0xF0) | ((d - 1) & 0x0F); } /* slower first */
    p16[0x2A8] = 0x0000;  /* LPF off */
    p16[0x2AE] = 0x000F;  /* update count */
    p16[0x2A4] = lpf & 0xFFFF; /* target, high slot */
    p16[0x2A6] = lpf >> 16;
    p16[0x2B0] = 0x0001;  /* LPF control */
    p16[0x2B2] |= 0x1000; /* low -> high */
    p16[0x2A8] = 0x0001;  /* LPF on */
    for (int i = 0; i < 10000000 && !(p16[0x2BA] & 1); i++) { } /* done (bounded) */
    p16[0x2A0] = lpf & 0xFFFF; /* and the low slot */
    p16[0x2A2] = lpf >> 16;
    while (post_div < d) { d >>= 1; p16[0x232] = (p16[0x232] & 0xF0) | ((d - 1) & 0x0F); } /* faster last */
}

static int pll_write(int mhz) {
    int fd;
    volatile uint16_t *p = map_pll(&fd);
    if (!p) return 0;
    set_khz(p, (uint32_t)mhz * 1000);
    const int now = read_mhz(p);
    unmap_pll(p, fd);
    return now;
}

int miyoo_clock_mhz(void) {
    int fd;
    volatile uint16_t *p = model() ? map_pll(&fd) : NULL;
    if (!p) return 0;
    const int m = read_mhz(p);
    unmap_pll(p, fd);
    return m;
}

/* sysfs: system calls only (also used by the crash path) */
static void put(const char *path, const char *s) {
    const int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd >= 0) { if (write(fd, s, strlen(s)) < 0) { /* the driver refused: the read-back shows it */ } close(fd); }
}
static int get(const char *path, char *out, int n) { /* the file's first word ("" if unreadable) */
    out[0] = 0;
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    const int r = (int)read(fd, out, (size_t)n - 1);
    close(fd);
    out[r > 0 ? r : 0] = 0;
    for (int i = 0; out[i]; i++) if (out[i] == '\n' || out[i] == ' ') { out[i] = 0; break; }
    return out[0] != 0;
}
static long get_long(const char *path) {
    char s[32];
    return get(path, s, sizeof s) && s[0] >= '0' && s[0] <= '9' ? atol(s) : -1;
}
static void put_long(const char *path, long v) { char s[24]; snprintf(s, sizeof s, "%ld", v); put(path, s); }

static void write_record(void) {
    FILE *f = fopen(RECORD ".new", "w");
    if (!f) return;
    fprintf(f, "%s %s %s %s %d %d\n", S.gov, S.min, S.max, S.cur, S.pll, S.pll_set);
    fclose(f);
    rename(RECORD ".new", RECORD);
}

/* The setting onto the hardware: userspace and setspeed (within min/max), then the PLL past the table's top. */
static void apply(void) {
    const long top = get_long(TOPF) > 0 ? get_long(TOPF) : 1200000;
    const long khz = (long)sWantMHz * 1000, sp = khz < top ? khz : top;
    char gov[24];
    if (!get(GOV, gov, sizeof gov) || strcmp(gov, "userspace") != 0) put(GOV, "userspace"); /* cpufreq keeps off the PLL */
    if (get_long(MAXF) < sp) put_long(MAXF, sp);
    if (get_long(MINF) > sp) put_long(MINF, sp);
    put_long(SETSPEED, sp); /* cpufreq's own step first (its voltage for the top of its table)... */
    sWantSetspeed = get_long(SETSPEED);
    if (khz > top) pll_write(sWantMHz); /* ...then the PLL past it */
    else { /* down from past the table to its top: setspeed was already there, so cpufreq left the PLL as it was */
        const int now = miyoo_clock_mhz();
        if (now > 0 && (now < sWantMHz - 10 || now > sWantMHz + 10)) pll_write(sWantMHz);
    }
    char m[16]; /* the clock as set, for the bench's sampler (cpufreq says 1200 while the PLL runs past it) */
    const int fd = open(NOWFILE ".new", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd >= 0) {
        snprintf(m, sizeof m, "%d\n", sWantMHz);
        if (write(fd, m, strlen(m)) < 0) { /* the sampler falls back to cpufreq */ }
        close(fd);
        rename(NOWFILE ".new", NOWFILE);
    }
}

int miyoo_clock_set(int mhz, const char *why) {
    if (mhz <= 0) { fprintf(stderr, "[clock] left alone (%s: 0)\n", why); return 0; }
    if (!model()) { fprintf(stderr, "[clock] left alone (not a Miyoo Mini or Mini Plus)\n"); return 0; }
    if (mhz < 400) mhz = 400;
    if (mhz > MHZ_MAX) mhz = MHZ_MAX;
    pthread_mutex_lock(&sLock);
    if (!S.valid) {
        if (!get(GOV, S.gov, sizeof S.gov) || !get(MINF, S.min, sizeof S.min) || !get(MAXF, S.max, sizeof S.max) ||
            !get(CURF, S.cur, sizeof S.cur)) {
            pthread_mutex_unlock(&sLock);
            fprintf(stderr, "[clock] left alone (cpufreq not readable)\n");
            return 0;
        }
        S.pll = miyoo_clock_mhz();
        if (S.pll <= 0) {
            pthread_mutex_unlock(&sLock);
            fprintf(stderr, "[clock] left alone (the PLL cannot be read: no /dev/mem)\n");
            return 0;
        }
        S.pll_set = 0;
        sClaimed = 0;
        sOff = 0;
        S.valid = 1;
        write_record();
        atexit(miyoo_clock_restore);
    }
    const long top = get_long(TOPF) > 0 ? get_long(TOPF) : 1200000;
    sWantMHz = mhz;
    if ((long)mhz * 1000 > top && !S.pll_set) { S.pll_set = 1; write_record(); } /* the restore writes the PLL back */
    apply();
    char gov[24];
    get(GOV, gov, sizeof gov);
    const int now = miyoo_clock_mhz();
    pthread_mutex_unlock(&sLock);
    fprintf(stderr, "[clock] %d MHz (%s): was governor %s, min %s, max %s, clock %d MHz; now governor %s, setspeed %ld kHz, "
            "the PLL %s, clock %d MHz\n", mhz, why, S.gov, S.min, S.max, S.pll, gov, sWantSetspeed,
            S.pll_set ? "written directly" : "by cpufreq", now);
    return now;
}

void miyoo_clock_keep(int woke, int paused) {
    static int sReported; /* the same drift logged at most 3 times in a row */
    if (!sWantMHz || sOff) return;
    if (paused) return; /* screen off, game paused: the standby's powersave stays */
    pthread_mutex_lock(&sLock);
    if (sOff) { pthread_mutex_unlock(&sLock); return; }
    char gov[24], line[200];
    const int have_gov = get(GOV, gov, sizeof gov);
    const long sp = get_long(SETSPEED), cpu1 = get_long(CPU1_ONLINE);
    const int mhz = miyoo_clock_mhz();
    int drift = 0;
    if (have_gov && strcmp(gov, "userspace") != 0) drift |= 1;
    if (sp >= 0 && sp != sWantSetspeed) drift |= 2;
    if (mhz > 0 && (mhz < sWantMHz - 10 || mhz > sWantMHz + 10)) drift |= 4;
    if (cpu1 == 0) drift |= 8;
    line[0] = 0;
    if (drift) {
        if (drift & 8) put(CPU1_ONLINE, "1");
        apply();
        char g2[24];
        if (!get(GOV, g2, sizeof g2)) strcpy(g2, "?");
        if (sReported++ < 3)
            snprintf(line, sizeof line, "[clock] set again%s: governor %s -> %s, setspeed %ld -> %ld kHz, clock %d -> %d MHz%s%s\n",
                     woke ? " after the wake" : "", have_gov ? gov : "?", g2, sp, get_long(SETSPEED), mhz, miyoo_clock_mhz(),
                     drift & 8 ? ", cpu1 back online" : "", sReported == 3 ? " (not logged again until it holds)" : "");
    } else {
        sReported = 0;
        if (woke) snprintf(line, sizeof line, "[clock] after the wake: %d MHz as set (governor %s)\n", mhz, gov);
    }
    pthread_mutex_unlock(&sLock);
    if (line[0]) fputs(line, stderr);
}

/* ------------------------------------------------------------------ auto: the clock follows the frames
 * (PORT_CPU_MHZ=auto, play mode). The game shows a frame every 2
 * retraces (30 fps) when its work fits in 33.3 ms, else every 3 or more (20 fps or less). host_play.c's watch thread
 * passes, every tick (250 ms), the frames shown since the last tick, how many of them took 3 or more retraces (late)
 * and the renderer's longest frame. The rule:
 *   - up one step (two when a quarter of them were late) as soon as 2 frames were late within half a second at the
 *     current clock, to the cap at most;
 *   - down one step only after `dwell` ticks (1 s at first) at the current clock with no late frame and at least 3
 *     frames in each tick, and only if the renderer would still be quick enough one step lower: each tick's longest
 *     frame, averaged over the dwell, times this clock over the lower one, at most PORT_CPU_RENDER_MS (27 ms);
 *   - a step up within 3 s of a step down (the lower clock did not hold) doubles the dwell, up to 8 s; it is halved
 *     again after 10 s without that;
 *   - nothing while the screen is off, the program was stopped or no frames come (the in-game menu, loading).
 * Steps: 400, 600, 800, 1000, 1100, 1200 (cpufreq's table), then every 100 MHz to 1800 (the PLL). Floor
 * PORT_CPU_MIN (800), cap PORT_CPU_MAX (without it 1800 on a Mini Plus, 1500 on a Mini), both rounded down to a step. The writes are made on the watch thread,
 * never on the game's or the renderer's; at most one change a tick. Every tick also counts the time at each clock
 * (fixed clocks too) for the report at exit. */
static const int kSteps[] = { 400, 600, 800, 1000, 1100, 1200, 1300, 1400, 1500, 1600, 1700, 1800 };
#define NSTEPS ((int)(sizeof kSteps / sizeof kSteps[0]))
#define RING 32
#define DWELL_MIN 4  /* ticks: 1 s */
#define DWELL_MAX 32 /* 8 s */
#define LOG_CHANGES 300
static struct {
    int on, lo, hi, cur; /* step indices: floor, cap, now */
    int render_ms;       /* the step-down limit */
    int fr[RING], late[RING];
    unsigned rmax[RING];
    int n; /* ticks pushed since the last pause (ring index n % RING) */
    int since_change, dwell, last_down, since_revert;
    long changes, ups, downs, reverts;
    long long t_last, change_ns, change_ns_max;
    double secs[19], off; /* seconds at each clock (MHz / 100); off: the screen off or the program stopped */
} A;

static long long now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000000ll + ts.tv_nsec;
}
static int step_of(int mhz) { /* the highest step at or below mhz */
    int i = 0;
    while (i + 1 < NSTEPS && kSteps[i + 1] <= mhz) i++;
    return i;
}

int miyoo_clock_auto(int lo, int hi) {
    const char *r = getenv("PORT_CPU_RENDER_MS");
    const int given = hi > 0;
    if (lo <= 0) lo = 800;
    if (!given) hi = default_cap();
    if (hi > MHZ_MAX) hi = MHZ_MAX;
    if (lo > hi) lo = hi;
    A.lo = step_of(lo);
    A.hi = step_of(hi);
    A.render_ms = r && atoi(r) > 0 ? atoi(r) : 27;
    A.cur = step_of(1200); /* the start: play mode's fixed clock */
    if (A.cur < A.lo) A.cur = A.lo;
    if (A.cur > A.hi) A.cur = A.hi;
    A.dwell = DWELL_MIN;
    char why[200];
    snprintf(why, sizeof why, "PORT_CPU_MHZ=auto: %d to %d MHz by the frames, the cap %s, renderer limit %d ms; model %d, "
             "%s%s", kSteps[A.lo], kSteps[A.hi], given ? "from PORT_CPU_MAX" : "the model's default", A.render_ms,
             model(), model_name(), sModelForced ? ", forced by PORT_MODEL" : "");
    const int now = miyoo_clock_set(kSteps[A.cur], why);
    A.on = now > 0; /* a Miyoo whose clock could be set */
    return now;
}

static void auto_set(int to) {
    const long long t0 = now_ns();
    pthread_mutex_lock(&sLock);
    if (sOff) { pthread_mutex_unlock(&sLock); return; }
    const long top = get_long(TOPF) > 0 ? get_long(TOPF) : 1200000;
    sWantMHz = kSteps[to];
    if ((long)sWantMHz * 1000 > top && !S.pll_set) { S.pll_set = 1; write_record(); } /* the restore writes the PLL back */
    apply();
    pthread_mutex_unlock(&sLock);
    const long long d = now_ns() - t0;
    A.change_ns += d;
    if (d > A.change_ns_max) A.change_ns_max = d;
    A.cur = to;
    A.changes++;
    A.since_change = 0;
}

void miyoo_clock_tick(int frames, int late, unsigned render_max_us, int paused) {
    const long long now = now_ns();
    if (!S.valid || sOff) return;
    if (A.t_last) {
        const double dt = (now - A.t_last) / 1e9;
        if (paused) A.off += dt;
        else A.secs[sWantMHz / 100 < 19 ? sWantMHz / 100 : 18] += dt;
    }
    A.t_last = now;
    if (!A.on) return;
    if (paused) { A.n = 0; A.since_change = 0; return; }
    const int i = A.n++ % RING;
    A.fr[i] = frames;
    A.late[i] = late;
    A.rmax[i] = render_max_us;
    A.since_change++;
    if (++A.since_revert > 40 && A.dwell > DWELL_MIN) { A.dwell /= 2; A.since_revert = 0; }
    int f2 = frames, l2 = late; /* the last half second at this clock */
    if (A.since_change >= 2 && A.n >= 2) { f2 += A.fr[(A.n - 2) % RING]; l2 += A.late[(A.n - 2) % RING]; }
    if (l2 >= 2) {
        if (A.cur >= A.hi) return;
        int to = A.cur + (l2 * 4 >= f2 ? 2 : 1);
        if (to > A.hi) to = A.hi;
        const int back = A.last_down && A.since_change <= 12;
        if (back) {
            A.reverts++;
            A.since_revert = 0;
            if (A.dwell < DWELL_MAX) A.dwell *= 2;
        }
        if (A.changes < LOG_CHANGES)
            fprintf(stderr, "[clock] auto: %d -> %d MHz (%d of %d frames late in %s s)%s\n", kSteps[A.cur], kSteps[to], l2,
                    f2, A.since_change >= 2 ? "0.5" : "0.25", back ? "; the step down did not hold: waiting longer" : "");
        A.last_down = 0;
        A.ups++;
        auto_set(to);
        return;
    }
    if (A.cur <= A.lo || A.since_change < A.dwell || A.n < A.dwell) return;
    unsigned long long rsum = 0;
    for (int k = 1; k <= A.dwell; k++) {
        const int j = (A.n - k) % RING;
        if (A.late[j] || A.fr[j] < 3) return;
        rsum += A.rmax[j];
    }
    const double r_here = (double)rsum / A.dwell / 1000.0, r_low = r_here * kSteps[A.cur] / kSteps[A.cur - 1];
    if (r_low > A.render_ms) return;
    if (A.changes < LOG_CHANGES)
        fprintf(stderr, "[clock] auto: %d -> %d MHz (%.2g s with no late frame; the renderer's longest %.1f ms, %.1f at %d)%s\n",
                kSteps[A.cur], kSteps[A.cur - 1], A.dwell / 4.0, r_here, r_low, kSteps[A.cur - 1],
                A.changes + 1 == LOG_CHANGES ? " (later changes not logged)" : "");
    A.last_down = 1;
    A.downs++;
    auto_set(A.cur - 1);
}

/* At exit (miyoo_clock_restore): the time at each clock and the changes, for the battery's estimate. */
static void auto_report(void) {
    char line[640];
    int n = 0;
    double on = 0, above = 0, mhz_s = 0;
    if (!A.t_last) return; /* no tick: headless */
    for (int k = 0; k < 19; k++) {
        on += A.secs[k];
        mhz_s += A.secs[k] * k * 100;
        if (k > 12) above += A.secs[k];
    }
    n += snprintf(line + n, sizeof line - n, "[clock] at exit (%s): %.0f s with the screen on:", A.on ? "auto" : "a fixed clock", on);
    for (int k = 0; k < 19 && n < (int)sizeof line - 40; k++)
        if (A.secs[k] >= 0.05) n += snprintf(line + n, sizeof line - n, " %d MHz %.1f s (%.1f%%),", k * 100, A.secs[k],
                                              on > 0 ? A.secs[k] * 100 / on : 0.0);
    snprintf(line + n, sizeof line - n, " mean %.0f MHz, above 1200 %.1f s; screen off or stopped %.1f s; %ld changes (%ld up, "
             "%ld down, %ld back up within 3 s of a step down), a change %.2f ms on average, %.2f at most\n",
             on > 0 ? mhz_s / on : 0.0, above, A.off, A.changes, A.ups, A.downs, A.reverts,
             A.changes ? A.change_ns / 1e6 / A.changes : 0.0, A.change_ns_max / 1e6);
    fputs(line, stderr);
}

/* PLL first (if it was written), then min/max, setspeed (so cpufreq's idea of the clock matches it), the governor */
static void restore_core(void) {
    if (S.pll_set && S.pll > 0) pll_write(S.pll);
    put(MAXF, S.max);
    put(MINF, S.min);
    put(MAXF, S.max); /* both orders: a saved min above the current max */
    put(GOV, "userspace");
    put(SETSPEED, S.cur);
    put(GOV, S.gov);
    unlink(NOWFILE);
    unlink(RECORD);
}

void miyoo_clock_restore(void) {
    sOff = 1;
    if (!S.valid) return;
    auto_report();
    pthread_mutex_lock(&sLock);
    const int mine = !__sync_lock_test_and_set(&sClaimed, 1);
    if (mine) restore_core();
    pthread_mutex_unlock(&sLock);
    if (!mine) return;
    char gov[24], mn[16], mx[16];
    get(GOV, gov, sizeof gov);
    get(MINF, mn, sizeof mn);
    get(MAXF, mx, sizeof mx);
    fprintf(stderr, "[clock] restored: governor %s, min %s, max %s, clock %d MHz (found: %s, %s, %s, %d MHz)\n", gov, mn, mx,
            miyoo_clock_mhz(), S.gov, S.min, S.max, S.pll);
}

void miyoo_clock_restore_now(void) {
    static const char msg[] = "[clock] restored (crash or watchdog path)\n";
    sOff = 1;
    if (!S.valid || __sync_lock_test_and_set(&sClaimed, 1)) return;
    for (int i = 0; i < 200 && pthread_mutex_trylock(&sLock) != 0; i++) { /* the watch mid-apply: let it finish */
        struct timespec ts = { 0, 1000000 };
        nanosleep(&ts, NULL);
    }
    restore_core();
    if (write(2, msg, sizeof msg - 1) < 0) { /* nothing to do */ }
}

int miyoo_clock_restore_file(void) {
    FILE *f = fopen(RECORD, "r");
    if (!f) { fprintf(stderr, "[clock] nothing to restore (no %s)\n", RECORD); return 0; }
    const int n = fscanf(f, "%23s %15s %15s %15s %d %d", S.gov, S.min, S.max, S.cur, &S.pll, &S.pll_set);
    fclose(f);
    if (n != 6 || !model()) { fprintf(stderr, "[clock] %s unreadable or not a Miyoo: left as is\n", RECORD); return 1; }
    char gov[24];
    get(GOV, gov, sizeof gov);
    const int was = miyoo_clock_mhz();
    S.valid = 1;
    restore_core();
    fprintf(stderr, "[clock] restored from %s (the program had not): governor %s -> %s, clock %d -> %d MHz, min %s, max %s\n",
            RECORD, gov, S.gov, was, miyoo_clock_mhz(), S.min, S.max);
    return 0;
}
#endif
