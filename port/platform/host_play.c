/* Host side of play mode (play.c): the real clock and pacing, the Miyoo Mini Plus's screen, the quit signals with
 * their watchdog, the log file and memory use. Compiled against glibc (host.h's plain types only).
 *
 * Screen: /dev/fb0, 640x480, 32 bits, mounted upside down. The renderer's picture (320x240 XRGB, the game's 288x216
 * view already filling it) is doubled and turned 180 degrees into a hidden page by a present thread, which then pans
 * to it (FBIOPAN_DISPLAY with the virtual height: two or more pages; the pan returns at the panel's vsync). With
 * three or more pages the console's own page is never drawn on. At exit, from any path (the game's end, SIGTERM or
 * SIGINT, a crash or a fatal error), the framebuffer's original mode and page come back; if the console's page had
 * to be used, it is cleared to black. Logic from the earlier experiment (miyoo-port/port/miyoo/conker_miyoo.c).
 *   PORT_FB=<file>   stand-in for /dev/fb0 (tests under qemu): a plain file of two 640x480x32 pages, no ioctls;
 *                    with PORT_SHOT, each listed frame's shown page is also written as PORT_OUT/fb_<frame>.ppm,
 *                    exactly as it lies in the framebuffer (turned), for port/tools/fb_check.py.
 * Quit: SIGTERM, SIGINT or SIGHUP asks the scheduler loop to stop (the save is written, the screen restored); a
 * watchdog restores the screen and ends the program if that has not happened after 3 s of running; a second signal
 * ends it at once.
 * Sleep and wake (as the kit's miyoo_clock.c watch, docs/SLEEP-AND-WAKE.md in miyoo64): Onion's sleep stops the game
 * with SIGSTOP and continues it with SIGCONT. The watch thread ticks every 250 ms; a tick more than 1 s late (the
 * program was stopped) or CLOCK_BOOTTIME more than 1 s ahead of CLOCK_MONOTONIC (the system slept) is a wake: one log
 * line, host_play_wakes() counts it (play.c drops the clock's lag), and the quit watchdog counts its 3 s again
 * ("a sleep or stop, not a stall") instead of ending a game that was only asleep.
 * The screen off: the watch thread also reads the backlight each tick (keymon's standby writes the PWM's duty cycle
 * 0 and may disable it; PORT_SCREEN_STATE=<file> names a stand-in file instead, for tests). Two ticks in a row that
 * read 0 are "the screen off" (host_play_screen_off; only once it has read on since the start, in case a device
 * reads 0 there anyway), one that does not is "on": play.c then holds the game as the
 * menu does. This is what pauses the game when the OS darkens the screen without stopping it (keymon's standby with
 * /tmp/stay_awake skips its SIGSTOP; other OSes may never stop it).
 * On a wake nothing else is touched
 * (no thread is unpinned, nothing exits) but the CPU clock: the watch sets it again if the standby changed it
 * (miyoo_clock_keep); the watchdog's and the second signal's exits put it back.
 */
#define _GNU_SOURCE
#include "../gfx/vanilla/miyoo_clock.h" /* the CPU clock */
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

#include "host.h"
#include "host_volume_osd.h"

#ifndef FBIO_WAITFORVSYNC
#define FBIO_WAITFORVSYNC _IOW('F', 0x20, __u32)
#endif

#define FPU_CHECK(name) host_fpu_check(name) /* flush-to-zero in every thread (host_fpu.c) */

/* ------------------------------------------------------------------ clock and pacing */
unsigned long long host_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long long)ts.tv_sec * 1000000000ull + (unsigned long long)ts.tv_nsec;
}

static volatile sig_atomic_t sQuitReq;
int host_play_quit(void) { return sQuitReq != 0; }

/* ------------------------------------------------------------------ the panel's vsync as the retraces' tick
 * The Mini's kernel has no high-resolution timers: a sleep ends on its 10 ms tick,
 * so the old wait slept only while more than 12 ms remained and yielded in a loop through the rest, which took about
 * half of core 0 from the renderer's worker. The one interrupt that comes at the right moments is the panel's vsync:
 * FBIO_WAITFORVSYNC on /dev/fb0 blocks until it, and so does the pan. Both hold the framebuffer's lock in the kernel
 * while they wait and no signal ends them (measured: a pan beside a thread that waits for every vsync took 0.3 s on
 * average, 5.7 s at worst), so only the present thread makes them, and it waits for a vsync only when asked
 * (host_tick_request: the game thread is about to sleep until one and no picture can be handed over meanwhile). Each
 * return, the wait's or a pan's, is noted as a tick; play.c keeps the retraces in step with the ticks, and a wait
 * whose deadline has a vsync at it sleeps until that tick.
 *   PORT_PRECISE_WAIT=0   the old wait and the old clock (retraces at 60 Hz on the monotonic clock)
 *   PORT_VSYNC_WAIT=0     no vsync waits and the old clock (the render thread still wakes the game thread while it
 *                         draws: port/gfx/conker_port.c)
 *   PORT_VSYNC_SIM=<us>   tests only: with the PORT_FB stand-in, a vsync every <us> microseconds from a sleep */
#define VS_NS 16666667ull             /* a retrace */
#define TICK_EARLY_NS 1000000ull      /* a vsync this long before a deadline still wakes for it (the rest is yielded) */
#define TICK_LATE_NS 1500000ull       /* ... or this long after it */
#define TICK_GUARD_NS 3000000ull      /* the sleep's own timeout, after the expected vsync (rounded up by the kernel) */
static int sFb = -1, sQuit;
static int sVsOn;                     /* the present thread waits for a vsync when asked */
static int sVsWant;                   /* asked (sLock, declared with the screen below) */
static unsigned long long sVsSimNs;   /* PORT_VSYNC_SIM */
static unsigned long long sTickNs;    /* atomic: the last vsync, while they come steadily (else 0) */
static unsigned sTickPeriodNs = VS_NS; /* atomic: the vsyncs' period, averaged */
static pthread_mutex_t sTickLock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t sTickCv; /* on CLOCK_MONOTONIC */
static int sTickSleeper;
/* the present thread's own: the vsyncs as a grid (a time and a period), which the returns' times correct */
static unsigned long long sTickLast, sTickCount, sTickGaps, sTickOdd, sTickWaits, sTickOnN;
static unsigned sTickSteady, sTickOff, sTickQuick, sTickFail;
static double sTickGrid, sTickAvg = (double)VS_NS, sTickErrSum, sTickErrMax;

unsigned long long host_tick_last(void) { return __atomic_load_n(&sTickNs, __ATOMIC_ACQUIRE); }
unsigned host_tick_period(void) { return __atomic_load_n(&sTickPeriodNs, __ATOMIC_RELAXED); }

/* A wait for `deadline` at `now`: 1 if a vsync is expected at the deadline (up to TICK_EARLY_NS before it, TICK_LATE_NS
 * after) and has not come: ask for the vsync wait (host_tick_request) and sleep until the tick's wake, until *until at
 * the latest. 0: wait the old way. -1: the same, and the vsyncs' times are not known at present (none noted for a
 * second, or not yet three in a row): a vsync wait would find them again. */
#define TICK_KEEP_NS 1000000000ull /* the grid holds this long without a note (the period is known to a microsecond) */
int host_tick_plan(unsigned long long now, unsigned long long deadline, unsigned long long *until) {
    const unsigned long long t = host_tick_last(), p = host_tick_period();
    unsigned long long last, at;
    if (!sVsOn) return 0;
    if (t == 0 || now < t || now - t > TICK_KEEP_NS) return -1;
    last = t + (now - t) / p * p;                               /* the last vsync by the grid */
    if (deadline <= last + TICK_EARLY_NS) return 0;             /* its vsync has come */
    at = last + (deadline - TICK_EARLY_NS - last + p - 1) / p * p; /* the first vsync that may wake for it */
    if (at > deadline + TICK_LATE_NS) return 0;                 /* a deadline between two vsyncs */
    *until = at + TICK_GUARD_NS;
    return 1;
}

void port_gfx_tick(void) __attribute__((weak)); /* port/gfx/conker_port.c: the game thread sleeps on its lock there */

/* A vsync at t (the present thread: its vsync wait or its pan returned). The panel's vsyncs come from a crystal, the
 * times they are noted at come late by whatever kept this thread from running, so the ticks are kept as a grid: the
 * last vsync's time and the period. A return within TICK_ON_NS of where the grid expects a vsync corrects both a little
 * (an eighth of the difference to the time, a 128th to the period); another one (noted late, or after vsyncs nobody
 * waited for) only moves the grid on by whole periods; four of those in a row start the grid again from that return.
 * What the game thread gets is the grid's time of the last vsync, once three in a row were on it. */
#define TICK_ON_NS 1.5e6
static void tick_note(unsigned long long t) {
    const double p = sTickAvg, since = sTickLast ? (double)t - sTickGrid : 0;
    const double k = (double)(long long)(since / p + 0.5), err = since - k * p;
    const unsigned long long d = sTickLast ? t - sTickLast : 0;
    sTickCount++;
    if (!sTickLast) sTickGrid = (double)t;
    else if (k >= 1 && k <= 8 && err > -TICK_ON_NS && err < TICK_ON_NS) { /* on the grid, k vsyncs after the last */
        sTickGrid += k * p + err / 8;
        sTickAvg += err / k / 128;
        if (sTickAvg < 15.0e6) sTickAvg = 15.0e6; /* 55 to 66 Hz */
        if (sTickAvg > 18.2e6) sTickAvg = 18.2e6;
        __atomic_store_n(&sTickPeriodNs, (unsigned)sTickAvg, __ATOMIC_RELAXED);
        if (k > 1) sTickGaps++;
        if (sTickSteady < 1000) sTickSteady++;
        if (sTickSteady > 8) { /* the report: how far the returns were from the grid */
            sTickOnN++;
            sTickErrSum += err < 0 ? -err : err;
            if (err > sTickErrMax) sTickErrMax = err;
            if (-err > sTickErrMax) sTickErrMax = -err;
        }
        sTickOff = sTickQuick = 0;
    } else {
        sTickOdd++;
        if (k >= 1) sTickGrid += k * p;
        if (++sTickOff >= 4) { /* not this grid: from here again */
            sTickGrid = (double)t;
            sTickSteady = sTickOff = 0;
        }
        if (d < 4000000ull && ++sTickQuick >= 16 && sVsOn) { /* returns that do not wait for anything */
            sVsOn = 0;
            host_log("[play] vsync: FBIO_WAITFORVSYNC does not wait for the vsync here: the old wait from now on\n");
        }
    }
    sTickLast = t;
    __atomic_store_n(&sTickNs, sTickSteady >= 3 && sVsOn ? (unsigned long long)sTickGrid : 0, __ATOMIC_RELEASE);
    pthread_mutex_lock(&sTickLock);
    if (sTickSleeper) pthread_cond_broadcast(&sTickCv);
    pthread_mutex_unlock(&sTickLock);
    if (port_gfx_tick) port_gfx_tick();
}

/* The present thread, asked: until the next vsync. */
static void vsync_wait(void) {
    int r, e;
    unsigned long long t;
    if (sVsSimNs) { /* the stand-in: a sleep to the next multiple of the period */
        const unsigned long long due = (host_now_ns() / sVsSimNs + 1) * sVsSimNs;
        struct timespec ts = { (time_t)(due / 1000000000ull), (long)(due % 1000000000ull) };
        e = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
        r = e ? -1 : 0;
    } else {
        unsigned zero = 0;
        r = ioctl(sFb, FBIO_WAITFORVSYNC, &zero);
        e = errno;
    }
    t = host_now_ns();
    sTickWaits++;
    if (r == 0) {
        sTickFail = 0;
        tick_note(t);
    } else if (e != EINTR && ++sTickFail >= 3 && sVsOn) {
        sVsOn = 0;
        __atomic_store_n(&sTickNs, 0, __ATOMIC_RELEASE);
        host_log("[play] vsync: FBIO_WAITFORVSYNC failed (%s): the old wait from now on\n", strerror(e));
    }
}

/* The old wait (and the one for a deadline without a vsync): the Mini's kernel rounds a sleep up to its ~10 ms
 * tick, so sleep only while more than 12 ms remain (for all but the last 12 ms), then yield up to the deadline. With
 * a vsync expected at the deadline: sleep until its tick. A quit request ends the wait. */
#define SLEEP_ABOVE_NS 12000000ull
void host_tick_request(void);
void host_wait_until_ns(unsigned long long deadline) {
    for (;;) {
        unsigned long long now = host_now_ns(), until = 0;
        int tick;
        if (now >= deadline || sQuitReq) return;
        pthread_mutex_lock(&sTickLock);
        tick = host_tick_plan(now, deadline, &until);
        if (tick) host_tick_request(); /* (no render thread here: no picture comes while this thread waits) */
        if (tick > 0) {
            struct timespec ts = { (time_t)(until / 1000000000ull), (long)(until % 1000000000ull) };
            sTickSleeper = 1;
            pthread_cond_timedwait(&sTickCv, &sTickLock, &ts);
            sTickSleeper = 0;
        }
        pthread_mutex_unlock(&sTickLock);
        if (tick > 0) continue;
        if (deadline - now > SLEEP_ABOVE_NS) {
            unsigned long long d = deadline - now - SLEEP_ABOVE_NS;
            struct timespec ts = { (time_t)(d / 1000000000ull), (long)(d % 1000000000ull) };
            nanosleep(&ts, NULL);
        } else
            sched_yield();
    }
}

/* ------------------------------------------------------------------ log and memory */
/* PORT_LOG=<file>: stderr goes to the file (every [port] line, the crash handler's raw lines, the [play] reports);
 * the previous run's log is kept as <file>.old, so a crash's log survives the next launch. */
void host_log_open(void) {
    const char *path = getenv("PORT_LOG");
    char old[1024];
    int fd;
    if (!path || !*path) return;
    if (snprintf(old, sizeof old, "%s.old", path) < (int)sizeof old) rename(path, old);
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND, 0644);
    if (fd < 0) return;
    dup2(fd, 2);
    close(fd);
}

int host_mem_kb(unsigned *rss, unsigned *hwm) {
    char line[128];
    FILE *f = fopen("/proc/self/status", "r");
    *rss = *hwm = 0;
    if (!f) return -1;
    while (fgets(line, sizeof line, f)) {
        if (!strncmp(line, "VmRSS:", 6)) *rss = (unsigned)strtoul(line + 6, NULL, 10);
        else if (!strncmp(line, "VmHWM:", 6)) *hwm = (unsigned)strtoul(line + 6, NULL, 10);
    }
    fclose(f);
    return 0;
}

/* ------------------------------------------------------------------ the screen */
#define OUT_W 640
#define OUT_H 480
#define SRC_MAX (640 * 480)

static int sOpen, sStandIn, sModeSet, sRestored, sUsedConsole; /* (sFb, sQuit: above, with the vsync wait) */
static uint8_t *sMem;
static size_t sMemLen;
static int sPages, sLine, sShown, sConsolePage, sPageA, sPageB;
static struct fb_var_screeninfo sVar, sOrig;

static pthread_t sThread;
static int sThreadOn;
static pthread_mutex_t sLock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t sCond = PTHREAD_COND_INITIALIZER;
/* three picture buffers: the present thread reads one, one may wait (ready), the game thread fills the third */
static uint32_t *sBuf[3];
static int sBufW[3], sBufH[3];
static long sBufFrame[3];
static int sRead = 2, sReady = -1, sWrite = 0;
static unsigned sShownN, sReplacedN;
static unsigned long long sBlitNs, sFlipNs;
static unsigned sStatN;

/* Source w x h (XRGB) to the 640x480 page, scaled to fill it (nearest), turned 180 degrees: the output pixel (ox, oy)
 * shows the source pixel ((639 - ox) * w / 640, (479 - oy) * h / 480). Alpha set opaque. */
static void blit_page(const uint32_t *src, int w, int h, int page) {
    uint8_t *base = sMem + (size_t)page * OUT_H * sLine;
    if (w * 2 == OUT_W && h * 2 == OUT_H) { /* the renderer's 320x240: each pixel doubled */
        for (int y = 0; y < h; y++) {
            const uint32_t *s = src + y * w;
            uint32_t *d0 = (uint32_t *)(base + (size_t)(OUT_H - 1 - 2 * y) * sLine);
            uint32_t *d1 = (uint32_t *)(base + (size_t)(OUT_H - 2 - 2 * y) * sLine);
            int x = 0;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
            const uint32x4_t opaque = vdupq_n_u32(0xFF000000u);
            for (; x + 4 <= w; x += 4) {
                /* source pixels x..x+3 land, reversed and doubled, at output 632 - 2x .. 639 - 2x */
                uint32x4_t v = vorrq_u32(vld1q_u32(s + x), opaque);
                v = vrev64q_u32(v);
                v = vcombine_u32(vget_high_u32(v), vget_low_u32(v)); /* s[x+3], s[x+2], s[x+1], s[x] */
                const uint32x4x2_t z = vzipq_u32(v, v);              /* each twice */
                uint32_t *o0 = d0 + (OUT_W - 8 - 2 * x), *o1 = d1 + (OUT_W - 8 - 2 * x);
                vst1q_u32(o0, z.val[0]);
                vst1q_u32(o0 + 4, z.val[1]);
                vst1q_u32(o1, z.val[0]);
                vst1q_u32(o1 + 4, z.val[1]);
            }
#endif
            for (; x < w; x++) {
                const uint32_t p = s[x] | 0xFF000000u;
                const int ox = OUT_W - 2 - 2 * x;
                d0[ox] = p; d0[ox + 1] = p; d1[ox] = p; d1[ox + 1] = p;
            }
        }
        host_volume_draw(base, sLine, sBufFrame[sRead] >= 0); /* our volume bar, when due */
        return;
    }
    for (int oy = 0; oy < OUT_H; oy++) { /* any other size (CONKER_GFX_RES) */
        const uint32_t *s = src + (size_t)((OUT_H - 1 - oy) * h / OUT_H) * w;
        uint32_t *d = (uint32_t *)(base + (size_t)oy * sLine);
        for (int ox = 0; ox < OUT_W; ox++) d[ox] = s[(OUT_W - 1 - ox) * w / OUT_W] | 0xFF000000u;
    }
    host_volume_draw(base, sLine, sBufFrame[sRead] >= 0);
}

/* PORT_FB with PORT_SHOT: the shown page as it lies in memory, for fb_check.py. */
static void dump_page(int page, long frame) {
    char path[600];
    const char *dir = getenv("PORT_OUT");
    FILE *f;
    snprintf(path, sizeof path, "%s/fb_%05ld.ppm", dir ? dir : "/tmp", frame);
    f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", OUT_W, OUT_H);
    for (int y = 0; y < OUT_H; y++) {
        const uint32_t *row = (const uint32_t *)(sMem + ((size_t)page * OUT_H + y) * sLine);
        uint8_t rgb[OUT_W * 3];
        for (int x = 0; x < OUT_W; x++) {
            rgb[3 * x] = (uint8_t)(row[x] >> 16);
            rgb[3 * x + 1] = (uint8_t)(row[x] >> 8);
            rgb[3 * x + 2] = (uint8_t)row[x];
        }
        fwrite(rgb, 1, sizeof rgb, f);
    }
    fclose(f);
    host_log("[play] frame %ld shown on page %d -> %s\n", frame, page, path);
}

#define VS_BLIT_NS 1500000ull /* the blit (1.0 ms on the device) and a margin */
/* The next vsync by the grid comes too soon for a blit to be done and its pan made before it. */
static int vsync_close(void) {
    const double since = (double)host_now_ns() - sTickGrid;
    if (sTickSteady < 3 || sStandIn || since < 0) return 0;
    return sTickAvg - (since - (double)(long long)(since / sTickAvg) * sTickAvg) < (double)VS_BLIT_NS;
}

/* The game thread is about to sleep until the next vsync: the present thread waits for it (a picture it is
 * showing meanwhile does as well: its pan returns at that vsync). Only where no picture can be handed over before
 * that vsync, since the wait cannot be ended and a pan behind it would come a vsync late. */
void host_tick_request(void) {
    if (!sVsOn) return;
    pthread_mutex_lock(&sLock);
    if (!sVsWant) {
        sVsWant = 1;
        pthread_cond_signal(&sCond);
    }
    pthread_mutex_unlock(&sLock);
}

static void pan_to(int page) {
    sVar.yoffset = (unsigned)page * OUT_H;
    if (!sStandIn) ioctl(sFb, FBIOPAN_DISPLAY, &sVar); /* returns at vsync */
    sShown = page;
}

static void *present_main(void *arg) {
    (void)arg;
    FPU_CHECK("present");
    pthread_setname_np(pthread_self(), "conker-present");
    for (;;) {
        pthread_mutex_lock(&sLock);
        while (sReady < 0 && !sQuit && !(sVsOn && sVsWant)) pthread_cond_wait(&sCond, &sLock);
        if (sQuit) {
            pthread_mutex_unlock(&sLock);
            break;
        }
        if (sVsOn && sVsWant && (sReady < 0 || vsync_close())) {
            /* a vsync wait asked for, and nothing to show (or a picture whose blit would not be done by the next
             * vsync: that vsync is noted first, for the thread that sleeps until it; the picture comes after) */
            sVsWant = 0;
            pthread_mutex_unlock(&sLock);
            vsync_wait();
            continue;
        }
        if (sReady < 0) { /* (the vsync waits were given up meanwhile) */
            sVsWant = 0;
            pthread_mutex_unlock(&sLock);
            continue;
        }
        sRead = sReady;
        sReady = -1;
        pthread_mutex_unlock(&sLock);

        const int page = sShown == sPageA ? sPageB : sPageA;
        const unsigned long long t0 = host_now_ns();
        blit_page(sBuf[sRead], sBufW[sRead], sBufH[sRead], page);
        const unsigned long long t1 = host_now_ns();
        if (sQuit) break; /* restore may have run meanwhile: do not pan away from the console's page */
        pan_to(page);
        if (sVsOn && !sStandIn) { /* the pan returned at a vsync: the tick a waiting thread asked for */
            tick_note(host_now_ns());
            pthread_mutex_lock(&sLock);
            sVsWant = 0;
            pthread_mutex_unlock(&sLock);
        }
        if (page == sConsolePage) sUsedConsole = 1;
        if (sStandIn && host_env_list_has("PORT_SHOT", sBufFrame[sRead])) dump_page(page, sBufFrame[sRead]);
        pthread_mutex_lock(&sLock);
        sBlitNs += t1 - t0;
        sFlipNs += host_now_ns() - t1;
        sShownN++;
        sStatN++;
        pthread_mutex_unlock(&sLock);
    }
    return NULL;
}

/* The renderer's finished picture (XRGB). Copied, then handed to the present thread; never waits for the screen:
 * a picture still waiting is replaced by the newer one. */
void host_screen_present(const unsigned *xrgb, int w, int h, long frame) {
    if (!sOpen || !xrgb || w <= 0 || h <= 0 || w * h > SRC_MAX) return;
    memcpy(sBuf[sWrite], xrgb, (size_t)w * h * 4);
    sBufW[sWrite] = w;
    sBufH[sWrite] = h;
    sBufFrame[sWrite] = frame;
    pthread_mutex_lock(&sLock);
    if (sReady >= 0) {
        sReplacedN++;
        const int old = sReady;
        sReady = sWrite;
        sWrite = old;
    } else {
        sReady = sWrite;
        sWrite = 3 - sRead - sReady;
    }
    pthread_cond_signal(&sCond);
    pthread_mutex_unlock(&sLock);
}

int host_screen_is_open(void) { return sOpen; }

/* The last picture handed to the screen (the one waiting, else the one shown last) for the in-game menu's backdrop.
 * Only the game thread writes the buffers (host_screen_present), and it is the caller: reading one is safe. */
int host_screen_last(unsigned *xrgb, int max_pixels, int *w, int *h) {
    int i;
    if (!sOpen) return 0;
    pthread_mutex_lock(&sLock);
    i = sReady >= 0 ? sReady : sRead;
    pthread_mutex_unlock(&sLock);
    if (sBufW[i] <= 0 || sBufH[i] <= 0 || sBufW[i] * sBufH[i] > max_pixels) return 0;
    memcpy(xrgb, sBuf[i], (size_t)sBufW[i] * sBufH[i] * 4);
    *w = sBufW[i];
    *h = sBufH[i];
    return 1;
}

void host_screen_stats(unsigned *shown, unsigned *replaced, double *blit_ms, double *flip_ms) {
    pthread_mutex_lock(&sLock);
    *shown = sShownN;
    *replaced = sReplacedN;
    *blit_ms = sStatN ? sBlitNs / 1e6 / sStatN : 0;
    *flip_ms = sStatN ? sFlipNs / 1e6 / sStatN : 0;
    sShownN = sReplacedN = sStatN = 0;
    sBlitNs = sFlipNs = 0;
    pthread_mutex_unlock(&sLock);
}

/* The framebuffer's original mode and page back. Only system calls and memset: also used from a signal handler. */
static void restore_screen(void) {
    if (!sOpen || sRestored) return;
    sRestored = 1;
    sQuit = 1;
    if (sUsedConsole) memset(sMem + (size_t)sConsolePage * OUT_H * sLine, 0, (size_t)OUT_H * sLine);
    if (sStandIn) {
        sVar.yoffset = sOrig.yoffset;
        sShown = sConsolePage;
        return;
    }
    if (sModeSet) {
        struct fb_var_screeninfo v = sOrig;
        ioctl(sFb, FBIOPUT_VSCREENINFO, &v);
    }
    sVar = sOrig;
    ioctl(sFb, FBIOPAN_DISPLAY, &sVar);
}

static int setup_fb(void) {
    struct fb_fix_screeninfo fix;
    const char *standin = getenv("PORT_FB");
    if (standin && *standin) { /* a plain file in place of /dev/fb0: two pages, as a two-page panel */
        memset(&sVar, 0, sizeof sVar);
        sVar.xres = sVar.xres_virtual = OUT_W;
        sVar.yres = OUT_H;
        sVar.yres_virtual = 2 * OUT_H;
        sVar.bits_per_pixel = 32;
        sOrig = sVar;
        sStandIn = 1;
        sLine = OUT_W * 4;
        sPages = 2;
        sMemLen = (size_t)sPages * OUT_H * sLine;
        sFb = open(standin, O_RDWR | O_CREAT | O_TRUNC, 0644);
        if (sFb < 0 || ftruncate(sFb, (off_t)sMemLen) != 0) {
            host_log("[play] screen: cannot make the stand-in %s: %s\n", standin, strerror(errno));
            return -1;
        }
        host_log("[play] screen: stand-in file %s (640x480, 32 bits, 2 pages; no ioctls)\n", standin);
    } else {
        sFb = open("/dev/fb0", O_RDWR);
        if (sFb < 0) {
            host_log("[play] screen: cannot open /dev/fb0: %s\n", strerror(errno));
            return -1;
        }
        if (ioctl(sFb, FBIOGET_VSCREENINFO, &sVar) < 0) {
            host_log("[play] screen: no mode information: %s\n", strerror(errno));
            return -1;
        }
        sOrig = sVar;
        host_log("[play] screen: found %ux%u, virtual %ux%u, %u bits, offset %u\n", sVar.xres, sVar.yres, sVar.xres_virtual,
                 sVar.yres_virtual, sVar.bits_per_pixel, sVar.yoffset);
        if (sVar.xres != OUT_W || sVar.yres != OUT_H || sVar.bits_per_pixel != 32 || sVar.yres_virtual < 2 * OUT_H) {
            sVar.xres = sVar.xres_virtual = OUT_W;
            sVar.yres = OUT_H;
            sVar.yres_virtual = 2 * OUT_H;
            sVar.bits_per_pixel = 32;
            sVar.xoffset = sVar.yoffset = 0;
            sModeSet = 1;
            if (ioctl(sFb, FBIOPUT_VSCREENINFO, &sVar) < 0)
                host_log("[play] screen: could not set 640x480x32 with two pages: %s\n", strerror(errno));
            ioctl(sFb, FBIOGET_VSCREENINFO, &sVar);
            if (system("killall -SIGUSR1 batmon keymon 2>/dev/null") != 0) { /* they draw overlays: the mode changed */ }
            host_log("[play] screen: now %ux%u, virtual %ux%u, %u bits\n", sVar.xres, sVar.yres, sVar.xres_virtual,
                     sVar.yres_virtual, sVar.bits_per_pixel);
        }
        if (ioctl(sFb, FBIOGET_FSCREENINFO, &fix) < 0 || sVar.xres != OUT_W || sVar.yres != OUT_H || sVar.bits_per_pixel != 32) {
            host_log("[play] screen: not a 640x480 32-bit screen, giving up\n");
            if (sModeSet) ioctl(sFb, FBIOPUT_VSCREENINFO, &sOrig);
            return -1;
        }
        sLine = (int)fix.line_length;
        sPages = (int)(sVar.yres_virtual / OUT_H);
        sMemLen = fix.smem_len;
        if ((size_t)sPages * OUT_H * sLine > sMemLen) sPages = (int)(sMemLen / ((size_t)OUT_H * sLine));
        if (sPages < 1) {
            host_log("[play] screen: the framebuffer's memory holds no whole page\n");
            if (sModeSet) ioctl(sFb, FBIOPUT_VSCREENINFO, &sOrig);
            return -1;
        }
    }
    sMem = mmap(NULL, sMemLen, PROT_READ | PROT_WRITE, MAP_SHARED, sFb, 0);
    if (sMem == MAP_FAILED) {
        sMem = NULL;
        host_log("[play] screen: cannot map the framebuffer (%u bytes)\n", (unsigned)sMemLen);
        if (sModeSet) ioctl(sFb, FBIOPUT_VSCREENINFO, &sOrig);
        return -1;
    }
    sConsolePage = (int)(sVar.yoffset / OUT_H) % sPages;
    sShown = sConsolePage;
    if (sPages >= 3) { /* the two pages that are not the console's */
        sPageA = sConsolePage == 0 ? 1 : 0;
        sPageB = sConsolePage == 2 ? 1 : 2;
    } else { /* draw on the other page first, then alternate (the console's page is cleared at exit) */
        sPageA = sPages >= 2 ? 1 - sConsolePage : 0;
        sPageB = sConsolePage;
    }
    host_log("[play] screen: %d pages, %d bytes a line, console on page %d, drawing on pages %d and %d%s\n", sPages, sLine,
             sConsolePage, sPageA, sPageB, sPages < 2 ? " (one page: no flip)" : "");
    return 0;
}

/* ------------------------------------------------------------------ quit, the watch and its watchdog */
static int sWatchOn;
static volatile unsigned sWakes;
#define WATCHDOG_NS 3000000000ll /* the quit's clean exit must come within 3 s of running */
#define WATCH_TICK_NS 250000000ll
#define WAKE_NS 1000000000ll

/* The frames for the CPU clock (miyoo_clock_tick, PORT_CPU_MHZ=auto): play.c's swap on the game thread adds, the watch
 * takes them every tick. A frame of more than 6 retraces is a stall (loading, the menu, a wake), not a frame's work. */
static unsigned sFrames, sLateFrames, sRenderMaxUs;
void host_play_frame(unsigned vis, unsigned render_us) {
    if (vis < 1 || vis > 6) return;
    __atomic_add_fetch(&sFrames, 1, __ATOMIC_RELAXED);
    if (vis >= 3) __atomic_add_fetch(&sLateFrames, 1, __ATOMIC_RELAXED);
    if (render_us > __atomic_load_n(&sRenderMaxUs, __ATOMIC_RELAXED)) __atomic_store_n(&sRenderMaxUs, render_us, __ATOMIC_RELAXED);
}

static void raw_log(const char *s) {
    if (write(2, s, strlen(s)) < 0) { /* nothing to do */ }
}

void host_screen_emergency(void) { /* host_fatal and the watchdog: no waiting, no locks */
    if (!sOpen || sRestored) return;
    sQuit = 1; /* the present thread makes no more vsync waits (one going holds the framebuffer's lock to its vsync) */
    restore_screen();
    struct timespec ts = { 0, 50000000 }; /* a pan the present thread had started lands first; then pan back again */
    nanosleep(&ts, NULL);
    if (!sStandIn) ioctl(sFb, FBIOPAN_DISPLAY, &sOrig);
    raw_log("[play] screen restored (emergency path)\n");
}

static void on_quit(int sig) {
    if (sQuitReq) { /* a second request: at once */
        host_screen_emergency();
        miyoo_clock_restore_now(); /* the CPU clock as found */
        _exit(128 + sig);
    }
    sQuitReq = sig;
}

unsigned host_play_wakes(void) { return sWakes; }

void host_sleep_ms(unsigned ms) {
    struct timespec ts = { (time_t)(ms / 1000), (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

#define BACKLIGHT "/sys/devices/soc0/soc/1f003400.pwm/pwm/pwmchip0/pwm0/"
static const char *sScreenFiles[2] = { BACKLIGHT "duty_cycle", BACKLIGHT "enable" };
static volatile int sScreenOff;
int host_play_screen_off(void) { return sScreenOff; }

/* Any of the files reads exactly 0 (a file that does not open does not count). */
static int screen_reads_off(void) {
    int i;
    for (i = 0; i < 2 && sScreenFiles[i]; i++) {
        char b[16];
        const int fd = open(sScreenFiles[i], O_RDONLY | O_CLOEXEC);
        ssize_t n;
        if (fd < 0) continue;
        n = read(fd, b, sizeof b - 1);
        close(fd);
        if (n > 0 && b[0] == '0' && (n == 1 || b[1] < '0' || b[1] > '9')) return 1;
    }
    return 0;
}

static long long ns_of(clockid_t c) {
    struct timespec ts;
    clock_gettime(c, &ts);
    return (long long)ts.tv_sec * 1000000000ll + ts.tv_nsec;
}

static void *watch_main(void *arg) {
    long long prev = ns_of(CLOCK_MONOTONIC), prev_boot = ns_of(CLOCK_BOOTTIME), quit_left = -1, next_clock = 0;
    int clock_wake = 0; /* a wake the clock's check has not seen yet (the screen was still off) */
    const char *stand_in = getenv("PORT_SCREEN_STATE");
    int off_ticks = 0, seen_on = 0; /* "off" counts only once the screen has read on (a device whose files read 0 anyway) */
    (void)arg;
    if (stand_in && *stand_in) {
        sScreenFiles[0] = stand_in;
        sScreenFiles[1] = NULL;
        host_log("[play] screen state from %s (a stand-in for the backlight)\n", stand_in);
    }
    FPU_CHECK("watch");
    pthread_setname_np(pthread_self(), "conker-watch");
    for (;;) {
        struct timespec ts = { 0, WATCH_TICK_NS };
        nanosleep(&ts, NULL); /* a signal may end it early: the tick is then only shorter */
        const long long now = ns_of(CLOCK_MONOTONIC), boot = ns_of(CLOCK_BOOTTIME);
        const long long late = now - prev - WATCH_TICK_NS, jump = (boot - prev_boot) - (now - prev);
        const int woke = late > WAKE_NS || jump > WAKE_NS;
        if (woke) {
            sWakes++;
            if (jump > WAKE_NS)
                host_log("[play] wake: the system slept %.1f s (CLOCK_BOOTTIME ahead of CLOCK_MONOTONIC)\n", jump / 1e9);
            else
                host_log("[play] wake: the program was stopped %.1f s (the watch's tick came that late)\n", late / 1e9);
        }
        const int was_off = sScreenOff;
        if (screen_reads_off()) {
            if (seen_on && ++off_ticks >= 2) sScreenOff = 1;
        } else {
            off_ticks = 0;
            seen_on = 1;
            sScreenOff = 0;
        }
        /* the CPU clock as set (miyoo_clock.c): once a second, at once after a wake or when the screen comes on;
         * left to the standby's powersave while the screen is off and the game paused */
        clock_wake |= woke;
        miyoo_clock_tick((int)__atomic_exchange_n(&sFrames, 0, __ATOMIC_RELAXED),
                         (int)__atomic_exchange_n(&sLateFrames, 0, __ATOMIC_RELAXED),
                         __atomic_exchange_n(&sRenderMaxUs, 0, __ATOMIC_RELAXED), woke || sScreenOff);
        if (woke || now >= next_clock || (was_off && !sScreenOff)) {
            miyoo_clock_keep(clock_wake, sScreenOff);
            if (!sScreenOff) clock_wake = 0;
            next_clock = now + 1000000000ll;
        }
        if (sQuitReq) {
            if (quit_left < 0) quit_left = WATCHDOG_NS;
            else if (woke) {
                host_log("[play] watchdog: a sleep or stop (%lld ms late), not a stall: counting 3 s again\n",
                         (late > jump ? late : jump) / 1000000);
                quit_left = WATCHDOG_NS;
            } else
                quit_left -= now - prev;
            if (quit_left <= 0) {
                raw_log("[play] watchdog: no clean exit 3 s after the quit signal\n");
                host_screen_emergency();
                miyoo_clock_restore_now();
                _exit(2);
            }
        }
        prev = now;
        prev_boot = boot;
    }
    return NULL;
}

static void play_atexit(void) { host_screen_close(); }

/* The vsync's ticks: on unless PORT_PRECISE_WAIT=0 or PORT_VSYNC_WAIT=0; the real screen only (the stand-in:
 * PORT_VSYNC_SIM, tests). */
static void vsync_setup(void) {
    const char *e = getenv("PORT_VSYNC_WAIT"), *all = getenv("PORT_PRECISE_WAIT"), *sim = getenv("PORT_VSYNC_SIM");
    pthread_condattr_t ca;
    pthread_condattr_init(&ca);
    pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
    pthread_cond_init(&sTickCv, &ca);
    pthread_condattr_destroy(&ca);
    if ((e && atoi(e) <= 0) || (all && atoi(all) <= 0)) {
        host_log("[play] vsync: %s=0, no vsync waits, the retraces at 60 Hz on the monotonic clock\n",
                 all && atoi(all) <= 0 ? "PORT_PRECISE_WAIT" : "PORT_VSYNC_WAIT");
        return;
    }
    if (sStandIn) {
        if (!sim || atoi(sim) < 1000) return;
        sVsSimNs = (unsigned long long)atoi(sim) * 1000ull;
        sTickAvg = (double)sVsSimNs;
    } else {
        unsigned zero = 0;
        const unsigned long long t0 = host_now_ns();
        if (ioctl(sFb, FBIO_WAITFORVSYNC, &zero) != 0) {
            host_log("[play] vsync: no FBIO_WAITFORVSYNC on the screen (%s): the old wait\n", strerror(errno));
            return;
        }
        host_log("[play] vsync: the first wait took %.1f ms\n", (host_now_ns() - t0) / 1e6);
    }
    sVsOn = 1;
    host_log("[play] vsync: the retraces follow the panel's vsync%s; the game thread sleeps until it (PORT_VSYNC_WAIT=0: "
             "off)\n", sVsSimNs ? " (PORT_VSYNC_SIM: a sleep stands in for it)" : "");
}

void host_play_open(void) {
    struct sigaction sa;
    pthread_t t;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_quit;
    sigaction(SIGTERM, &sa, NULL); /* the OS or launcher ending the game */
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    if (pthread_create(&t, NULL, watch_main, NULL) == 0) {
        pthread_detach(t);
        sWatchOn = 1;
    } else
        host_log("[play] no watch thread: no wake detection, no quit watchdog\n");
    if (setup_fb() != 0) {
        host_log("[play] screen: none, the game runs without a picture\n");
        return;
    }
    for (int i = 0; i < 3; i++) sBuf[i] = host_alloc(SRC_MAX * 4);
    sOpen = 1;
    atexit(play_atexit);
    vsync_setup();
    if (pthread_create(&sThread, NULL, present_main, NULL) == 0) sThreadOn = 1;
    else {
        sVsOn = 0;
        host_log("[play] screen: no present thread\n");
    }
}

/* The clean path (the scheduler loop ended): the present thread stops, then the screen comes back. */
void host_screen_close(void) {
    if (!sOpen || sRestored) return;
    pthread_mutex_lock(&sLock);
    sQuit = 1;
    pthread_cond_broadcast(&sCond);
    pthread_mutex_unlock(&sLock);
    if (sTickCount)
        host_log("[play] vsync: %llu noted, period %.4f ms (%.4f Hz); noted %.0f us from the grid (mean), %.0f at most; "
                 "%llu off it (noted late), %llu after one or more not noted; %llu of them from a vsync wait, the rest from "
                 "pans%s\n", sTickCount, sTickAvg / 1e6, 1e9 / sTickAvg, sTickOnN ? sTickErrSum / 1e3 / sTickOnN : 0.0,
                 sTickErrMax / 1e3, sTickOdd, sTickGaps, sTickWaits, sVsOn ? "" : "; given up during the run");
    if (sThreadOn) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_sec += 1;
        pthread_timedjoin_np(sThread, NULL, &ts);
        sThreadOn = 0;
    }
    restore_screen();
    if (sModeSet) {
        if (system("killall -SIGUSR1 batmon keymon 2>/dev/null") != 0) { /* the mode changed back */ }
    }
    host_log("[play] screen restored: page %d (offset %u), mode %ux%u virtual %ux%u, %u bits%s\n", sShown, sOrig.yoffset,
             sOrig.xres, sOrig.yres, sOrig.xres_virtual, sOrig.yres_virtual, sOrig.bits_per_pixel,
             sUsedConsole ? "; its page cleared" : "");
}
