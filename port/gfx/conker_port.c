/* conker_port.c -- what the miyoo64 renderer (generated gfx_pc.c, gfx_soft.c) expects from the game port: logging,
 * the clock, the services Majora's Mask's port layer provided (most of them have no equivalent here and say
 * "nothing"), and the entry point the platform layer calls for each graphics task (port_gfx_task).
 * Brought over from the earlier experiment (miyoo-port/port/gfx2/conker_port.c).
 *
 *   PORT_GFX=1          draw every frame (timing runs; PORT_SHOT also draws)
 *   PORT_PLAY=1         play mode (port/platform/play.c): every frame drawn, and shown on the screen
 *   PORT_SHOT="600,2400" write those frames as PPM files into PORT_OUT (default /tmp)
 *   CONKER_GFX_RES=WxH  picture size (default 320x240, the size miyoo64's ports draw at)
 *   CONKER_GFX_LOG=1    the renderer's own log lines on stderr
 *   CONKER_GFX_TRACE="600"  per-draw trace of those frames (long)
 */
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <PR/gbi.h>
#include "gfx_pc.h"
#include "gfx_rendering_api.h"
#include "gfx_window_manager_api.h"
#include "hh_interp.h"
#include "port.h"

/* ---------------------------------------------------------------- services */
static int sLog = -1;
void port_log_always(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}
void port_log(const char *fmt, ...) {
    if (sLog < 0) sLog = getenv("CONKER_GFX_LOG") != NULL;
    if (!sLog) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}
uint32_t port_time_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t) ts.tv_sec * 1000000u + (uint32_t) ts.tv_nsec / 1000u; /* 32-bit: wraps, as its users expect */
}

uint32_t gPortProfFrame[PROF_COUNT];
uint32_t gPortProfLast[PROF_COUNT];
volatile uint32_t gPortProfFlipUs;
int gHhAbPhase;
float identity_matrix[4][4] = { { 1, 0, 0, 0 }, { 0, 1, 0, 0 }, { 0, 0, 1, 0 }, { 0, 0, 0, 1 } };

/* An address that is neither a host pointer nor in a segment the display list set: RDRAM, physical. */
void *port_seg_to_ptr(uintptr_t addr) {
    if (addr == 0) return NULL;
    return (void *) (uintptr_t) (0x80000000u | ((uint32_t) addr & 0x7FFFFFu));
}
/* The RSP reads whatever RDRAM holds and never faults; the host must not leave RDRAM. */
static uint8_t *sSnapBuf;  /* the render thread's copy of the RSP's inputs (below) */
static uint32_t sSnapLen;
int port_ptr_ok(const void *p, size_t n) {
    const uint32_t a = (uint32_t) (uintptr_t) p;
    if (a >= 0x80000000u && a < 0x80800000u) return n <= 0x80800000u - a;
    if (a >= 0xA0000000u && a < 0xA0800000u) return n <= 0xA0800000u - a;
    if (sSnapLen && (const uint8_t *) p >= sSnapBuf && (const uint8_t *) p < sSnapBuf + sSnapLen)
        return n <= (size_t) (sSnapBuf + sSnapLen - (const uint8_t *) p);
    return 0;
}

float hh_acosf(float x) { return acosf(x); }
Gfx *hh_sun_dl_for(uintptr_t w1) { (void) w1; return NULL; }
void port_gfx_overlay(void) {}
int savestate_boot_load_pending(void) { return 0; }

/* In-between frames are not wired up yet: no swaps. */
const FiRepl *gHhFiRepl;
const float *port_fi_lookup(const FiRepl *r, const void *dest) { (void) r; (void) dest; return NULL; }
const void *port_fi_vtx_lookup(const FiRepl *r, const void *src, unsigned bytes) { (void) r; (void) bytes; return src; }
int port_fi_tile_lookup(const FiRepl *r, const void *cmd, uint32_t *w0, uint32_t *w1) { (void) r; (void) cmd; (void) w0; (void) w1; return 0; }
const uint32_t *port_fi_cmd_lookup(const FiRepl *r, const void *cmd) { (void) r; (void) cmd; return NULL; }
void Port_FiDontInterpolateFrame(void) {}

/* ---------------------------------------------------------------- a window manager with no window */
extern struct GfxRenderingAPI gfx_soft_api;
extern void gfx_soft_set_render_res(int nat_w, int nat_h, int int_w, int int_h);
extern void gfx_soft_dump_ppm(const char *path);
extern int gfx_trace_frames;

static int sW = 320, sH = 240;
static void wm_init(const char *name, bool fullscreen) {
    (void) name; (void) fullscreen;
    const char *e = getenv("CONKER_GFX_RES");
    if (e != NULL && sscanf(e, "%dx%d", &sW, &sH) != 2) { sW = 320; sH = 240; }
    gfx_current_dimensions.width = (uint32_t) sW;
    gfx_current_dimensions.height = (uint32_t) sH;
    gfx_current_dimensions.aspect_ratio = (float) sW / (float) sH;
    gfx_soft_set_render_res(sW, sH, sW, sH);
}
static void wm_set_keyboard_callbacks(bool (*d)(int), bool (*u)(int), void (*a)(void)) { (void) d; (void) u; (void) a; }
static void wm_set_fullscreen_changed_callback(void (*cb)(bool)) { (void) cb; }
static void wm_set_fullscreen(bool on) { (void) on; }
static void wm_main_loop(void (*iter)(void)) { iter(); }
static void wm_get_dimensions(uint32_t *w, uint32_t *h) { *w = (uint32_t) sW; *h = (uint32_t) sH; }
static void wm_handle_events(void) {}
static bool wm_start_frame(void) { return true; }
/* The finished picture goes to whoever shows it (miyoo/conker_miyoo.c on the device). */
void (*conker_present_hook)(const uint32_t *xrgb, int w, int h);
extern uint32_t *gfx_soft_get_framebuffer(int *w, int *h);
static void wm_swap_buffers_begin(void) {
    if (conker_present_hook != NULL) {
        int w = 0, h = 0;
        const uint32_t *fb = gfx_soft_get_framebuffer(&w, &h);
        conker_present_hook(fb, w, h);
    }
}
static void wm_swap_buffers_end(void) {}
static double wm_get_time(void) { return port_time_us() / 1000000.0; }
static struct GfxWindowManagerAPI sWm = {
    wm_init, wm_set_keyboard_callbacks, wm_set_fullscreen_changed_callback, wm_set_fullscreen, wm_main_loop,
    wm_get_dimensions, wm_handle_events, wm_start_frame, wm_swap_buffers_begin, wm_swap_buffers_end, wm_get_time,
};

/* ---------------------------------------------------------------- debug: imported textures as pictures */
/* CONKER_TEXDUMP=<dir> with CONKER_GFX_TRACE=<frame>: every texture the front end hands to the rasteriser during
 * the traced frame, as PPM files (what the game's texels became after conversion). */
static struct GfxRenderingAPI sApi;
static void (*sUpload)(const uint8_t *buf, int width, int height, unsigned int type);
static int sTexDumpOn, sTexDumpN;
static void upload_and_dump(const uint8_t *buf, int w, int h, unsigned int type) {
    const char *dir = getenv("CONKER_TEXDUMP");
    if (sTexDumpOn && dir != NULL && sTexDumpN < 400 && w > 0 && h > 0) {
        char path[512];
        snprintf(path, sizeof path, "%s/tex_%03d_%dx%d_t%u.ppm", dir, sTexDumpN++, w, h, type);
        FILE *f = fopen(path, "wb");
        if (f != NULL) {
            fprintf(f, "P6\n%d %d\n255\n", w, h);
            for (int i = 0; i < w * h; i++) {
                uint8_t rgb[3];
                if (type == 3) { rgb[0] = buf[4 * i]; rgb[1] = buf[4 * i + 1]; rgb[2] = buf[4 * i + 2]; }
                else {
                    const uint16_t v = (uint16_t) (buf[2 * i] | (buf[2 * i + 1] << 8));
                    if (type == 2) { rgb[0] = (v & 15) * 17; rgb[1] = ((v >> 4) & 15) * 17; rgb[2] = ((v >> 8) & 15) * 17; }
                    else { rgb[0] = (v & 31) * 255 / 31; rgb[1] = ((v >> 5) & 31) * 255 / 31; rgb[2] = ((v >> 10) & 31) * 255 / 31; }
                }
                fwrite(rgb, 1, 3, f);
            }
            fclose(f);
            port_log("  texdump %s\n", path);
        }
    }
    sUpload(buf, w, h, type);
}

/* ---------------------------------------------------------------- the platform layer's entry point */
extern void *osViGetNextFramebuffer(void);
extern void gfx_conker_note_screen(uint32_t addr);
extern int host_env_list_has(const char *name, long n);

extern int gPortPlay; /* port/platform/play.c */
static int gfx_enabled(void) { return getenv("PORT_SHOT") != NULL || getenv("PORT_GFX") != NULL || gPortPlay; }

/* Timing report at exit: wall-clock cost of drawing, per 300 frames (10 s of a 30 fps game), with the renderer's
 * own buckets (3D rasterising, 2D, texture conversion, compositing, clears) and the second core's use. */
#define REP_WIN 300
#define REP_MAX 400
static struct { uint32_t n, sum_us, max_us, prof[PROF_COUNT]; uint32_t hist[8]; } sRep[REP_MAX];
static long sRepFrames;
static const uint32_t sHistEdge[8] = { 8000, 12000, 16667, 25000, 33333, 50000, 100000, 0xFFFFFFFFu };
static void rt_report(void);
void port_gfx_report(void) {
    if (sRepFrames == 0) return;
    rt_report();
    unsigned jobs = 0, sleeps = 0; unsigned long long spins = 0;
#if defined(MIYOO)
    { extern void miyoo_worker_stats(unsigned *, unsigned *, unsigned long long *); miyoo_worker_stats(&jobs, &sleeps, &spins); }
#endif
    fprintf(stderr, "[gfx] drawing cost by wall clock, per %d frames: mean ms, max ms | 3D 2D tex comp clear (mean ms) | frames under 8 12 16.7 25 33.3 50 100 ms, over\n", REP_WIN);
    uint64_t total = 0;
    for (int w = 0; w < REP_MAX && sRep[w].n; w++) {
        const double n = sRep[w].n;
        total += sRep[w].sum_us;
        fprintf(stderr, "[gfx] %5d %7.2f %7.2f | %6.2f %6.2f %6.2f %6.2f %6.2f |", w * REP_WIN, sRep[w].sum_us / n / 1000.0, sRep[w].max_us / 1000.0,
                sRep[w].prof[PROF_R3D] / n / 1000.0, sRep[w].prof[PROF_R2D] / n / 1000.0, sRep[w].prof[PROF_TEX] / n / 1000.0,
                sRep[w].prof[PROF_COMP] / n / 1000.0, sRep[w].prof[PROF_CLR] / n / 1000.0);
        for (int i = 0; i < 8; i++) fprintf(stderr, " %u", sRep[w].hist[i]);
        fprintf(stderr, "\n");
    }
    unsigned stolen = 0;
#if defined(MIYOO)
    { extern unsigned miyoo_worker_stolen(void); stolen = miyoo_worker_stolen(); }
#endif
    fprintf(stderr, "[gfx] %ld frames, %.2f ms mean wall per frame; second core: %u jobs (%u run by the caller: the worker "
            "had not started them), %u sleeps\n", sRepFrames, total / 1000.0 / sRepFrames, jobs, stolen, sleeps);
    extern uint64_t gCkRamUs; /* conker_gfx.inc.c: the picture and depth written into RAM (included above) */
    fprintf(stderr, "[gfx] images into RAM: %.3f ms mean per frame (%.2f%% of drawing)\n", gCkRamUs / 1000.0 / sRepFrames,
            total ? 100.0 * (double) gCkRamUs / (double) total : 0.0);
}

/* `screen`: the colour image the VI shows next, read on the game thread as the task started (osSpTaskStartGo). */
static void render_frame(uint32_t display_list, long frame, uint32_t screen) {
    static int inited;
    if (!inited) {
        inited = 1;
        sApi = gfx_soft_api;
        sUpload = sApi.upload_texture;
        sApi.upload_texture = upload_and_dump;
        gfx_init(&sWm, &sApi, "Conker's Bad Fur Day", true);
    }
    if (screen != 0) gfx_conker_note_screen(screen);
    sTexDumpOn = 0;
    if (host_env_list_has("PORT_GFX_TRACE", frame)) {
        sLog = 1; gfx_trace_frames = 1; sTexDumpOn = 1;
        if (getenv("CONKER_TEXDUMP") != NULL) { extern void gfx_debug_flush_texture_cache(void); gfx_debug_flush_texture_cache(); }
    }
    const uint32_t t0 = port_time_us();
    memset(gPortProfFrame, 0, sizeof gPortProfFrame);
    gfx_start_frame();
    gfx_run((Gfx *) (uintptr_t) display_list);
    gfx_end_frame();
    { extern void gfx_conker_task_end(void); gfx_conker_task_end(); } /* the picture and depth into RAM */
    {
        const uint32_t us = port_time_us() - t0;
        const long w = sRepFrames / REP_WIN;
        if (w < REP_MAX) {
            sRep[w].n++; sRep[w].sum_us += us;
            if (us > sRep[w].max_us) sRep[w].max_us = us;
            for (int i = 0; i < PROF_COUNT; i++) sRep[w].prof[i] += gPortProfFrame[i];
            for (int i = 0; i < 8; i++) if (us < sHistEdge[i]) { sRep[w].hist[i]++; break; }
        }
        sRepFrames++;
    }
    if (host_env_list_has("PORT_SHOT", frame)) {
        char path[512];
        snprintf(path, sizeof path, "%s/shot_%05ld.ppm", getenv("PORT_OUT") ? getenv("PORT_OUT") : "/tmp", frame);
        gfx_soft_dump_ppm(path);
        fprintf(stderr, "[gfx] frame %ld -> %s\n", frame, path);
    }
}

/* A graphics task (port/platform/os_dev.c): its display list is the task's data pointer (OSTask_t + 0x30). */
void port_gfx_task(void *task, long frame) {
    if (!gfx_enabled()) return;
    const uint32_t t0 = port_time_us();
    render_frame(((const uint32_t *) task)[12], frame, (uint32_t) (uintptr_t) osViGetNextFramebuffer());
    if (gPortPlay) {
        extern void port_play_gfx_done(void *task, long frame, unsigned render_us);
        port_play_gfx_done(task, frame, port_time_us() - t0);
    }
}

/* ---------------------------------------------------------------- the render thread (PORT_ASYNC_DRAW)
 * As the N64's RDP draws beside the CPU: osSpTaskStartGo hands a graphics task to this thread and returns; the game's
 * threads, the retraces and the audio tasks go on meanwhile. The thread draws the task, writes the RDP's images into
 * RAM (gfx_conker_task_end), and marks it drawn; the platform's event loop takes it (port_gfx_take_done, on the game
 * thread) and sends the task's DP done message then (os_dev.c). One task at a time, as the RDP: a second hand-over
 * waits for the first to finish. Only this thread draws; the game thread reads the renderer's picture (present) and
 * its counters (the report) only while it is idle.
 *   PORT_ASYNC_DRAW   play mode: on unless 0. Headless: off unless 1, and then each DP done message is still sent at
 *                     the virtual time it has when drawn inline (the event loop waits for this thread first): the
 *                     same run, with the drawing beside the game's code (a test that the game leaves alone what the
 *                     renderer still reads).
 *   PORT_DRAW_CORES   play mode only (pinning is for the device): split (default: the game thread on core 0, this
 *                     thread on core 1, the renderer's worker on core 0), alone (the same without the worker),
 *                     shared (the game and this thread on core 0, the worker on core 1: the old split), float (the
 *                     game thread and this thread as split, the worker on either core), free (no pinning, the worker
 *                     on). */
#include <pthread.h>
#include <sched.h>
extern void host_fpu_check(const char *thread);
extern int host_play_quit(void);
extern unsigned long long host_now_ns(void);
#if defined(MIYOO)
#include "miyoo_worker.h"
#endif

typedef struct { void *task; uint32_t dl, screen; long frame; int copy; } RtJob;
static int sRtOn = -1;
static pthread_mutex_t sRtLock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t sRtJobCv = PTHREAD_COND_INITIALIZER, sRtDoneCv; /* sRtDoneCv: on CLOCK_MONOTONIC */
static RtJob sRtJob;
static long sRtGiven, sRtDrawn, sRtTaken;       /* tasks handed over, drawn, taken by the event loop */
static unsigned sRtUs;                          /* the last task's drawing, wall clock */
static double sRtCpu;                           /* this thread's CPU time over all tasks */
static unsigned long long sRtWaitNs[4];         /* the game thread waited for this thread: hand-over, present, sync,
                                                 * a task that draws into RAM */
static unsigned sRtWaits[4];
static int sGameCpu = -1, sRenderCpu = -1;
static const char *sCoresName = "free";

static double thread_cpu(void) {
    struct timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

/* The RSP's inputs, copied as the task starts (the game thread, in port_gfx_submit). On the N64 the RSP reads a
 * task's display lists, vertices, matrices and MOVEMEM data (lights, viewport) within the first milliseconds, long
 * before the game writes the next frame's; the RDP reads only textures and images, later. The renderer reads all of
 * it while it draws (tens of ms), so the game's next frame could change what it still reads: the headless test found
 * it in the intro (frame 600, the ribbon round the N64 logo). So the display lists are walked here, every range the
 * RSP would read is copied, and the renderer's address
 * lookup (gfx_pc.c seg_addr, port_snap_ptr) returns the copy for an address inside one. Textures, colour and depth
 * images stay live in RAM, as the RDP's. The walk follows calls, branches (G_BRANCH_Z both ways) and segments as
 * the RSP would; a command it does not know reads nothing. */
#include <sys/mman.h>
#define SNAP_MAX (8u << 20)
#define SNAP_PAD 0u /* exact: a padded tail would catch a texture or a RAM image (the shadow) stored next to the data */
typedef struct { uint32_t lo, hi, off; } SnapRange;
static SnapRange *sSnapR;
static int sSnapN, sSnapCap, sSnapOk = -1;
static uint32_t sWalkSeg[16], sWalkHalf1, sWalkCmds, sWalkCimg0, sWalkCimg;
static int sWalkRamDraw; /* texture rectangles into another colour image than the task's picture: draws into RAM */
static int sWalkZrowLast, sWalkOtherLast; /* of those, the last one into a camera's depth row and the last other one */
static unsigned long long sRamDrawTasks, sRamWholeTasks;
static int sRtRamDone, sRtRamWant; /* this task's draws into RAM done by the render thread, and the walk's count */

/* The cameras' depth rows (camera_copyZRow's copy target), learnt from the game's reads (port_zrow_read): a draw
 * into one is waited for where the game reads the row, not at the task's start. PORT_ZROW_WAIT=0: at the start. */
static uint32_t sZrowAddr[8];
static int sNZrow, sZrowOn = -1, sZrowHeld;
static long sZrowTask;   /* the task (sRtGiven) whose draws into a depth row the game waits for */
static int sZrowWant;    /* its draws into RAM (counted as port_ram_drawn counts them) up to the last depth row's */
static unsigned long long sZrowNs, sZrowReads, sZrowWaits;
static int zrow_known(uint32_t a) {
    for (int i = 0; i < sNZrow; i++)
        if (((sZrowAddr[i] ^ a) & 0x1FFFFFFFu) == 0) return 1;
    return 0;
}

/* Images the game's CPU never reads (the shadow texture, realtimeshadow.c: drawn into and redrawn over itself, then
 * a texture of the same task): the render thread's draws into them are not waited for (a TARGET_MIYOO hook). */
static uint32_t sGpuOnly[8];
static int sNGpuOnly;
static int gpu_only_known(uint32_t a) {
    for (int i = 0; i < sNGpuOnly; i++)
        if (((sGpuOnly[i] ^ a) & 0x1FFFFFFFu) == 0) return 1;
    return 0;
}
void port_ram_image_gpu_only(const void *image) {
    const uint32_t a = (uint32_t) (uintptr_t) image;
    if (a != 0 && !gpu_only_known(a) && sNGpuOnly < 8) sGpuOnly[sNGpuOnly++] = a; /* (the game thread, as the walk) */
}

/* conker_gfx.inc.c, each texture rectangle into another image than the screen (the render thread, or the game
 * thread when drawing inline). */
void port_ram_drawn(void) {
    if (sRtOn != 1) return;
    pthread_mutex_lock(&sRtLock);
    ++sRtRamDone;
    if (sRtRamDone == sRtRamWant || (sRtGiven == sZrowTask && sRtRamDone == sZrowWant)) pthread_cond_broadcast(&sRtDoneCv);
    pthread_mutex_unlock(&sRtLock);
}
static unsigned long long sSnapBytes, sSnapNs, sSnapCopyNs, sSnapTasks, sCpByRender;
static int sCpSplit, sCpOn = 1; /* the copy's ranges from sCpSplit on go to the render thread; PORT_DRAW_COPY_SPLIT=0: all here */
/* Textures too (the RDP's reads; the game reuses memory a texture was in while the frame still draws: devrun1 frame
 * 1000, the Rareware logo's lower half), but none inside an image the renderer writes or reads back while it draws
 * (the task's picture, the depth image, every colour image it sets, the VI's two): those stay live (ck_tex_view). */
#define SNAP_IMAGE_SPAN 0x26000u
/* The renderer decodes a tile from the last load's address, and a tile can reach past that load (a texture loaded in
 * parts); the inline drawing then reads on in RAM, so the copy goes on too (devrun1 6000 and 7000). PORT_DRAW_SLACK. */
static uint32_t SNAP_TEX_SLACK = 4096; /* 320 x 240 x 2 rounded up: an image's extent from its address */
static SnapRange *sTexR;
static int sTexN, sTexCap;
static uint32_t sZones[64], sZoneLen[64];
static int sNZones;
/* the colour images the task sets: a small one (the camera's depth row) keeps only the rows drawn into it out of the
 * copy, so the textures stored after it are copied too; one with triangles drawn into it (the shadow image) keeps the
 * whole span */
typedef struct { uint32_t addr, rowbytes, rows; int tris; } WalkImage;
static WalkImage sImg[16];
static int sNImg, sCurImg = -1;
static uint32_t sTimg, sTimgSiz, sTimgW;
static void zone_add_len(uint32_t a, uint32_t len) {
    if (a != 0 && sNZones < 64) {
        sZoneLen[sNZones] = len;
        sZones[sNZones++] = 0x80000000u | (a & 0x1FFFFFFFu);
    }
}
static void zone_add(uint32_t a) { zone_add_len(a, SNAP_IMAGE_SPAN); }
static void tex_add(uint32_t lo, uint32_t n) {
    if (lo == 0 || n == 0) return;
    if (n > 0x10000u) n = 0x10000u;
    n += SNAP_TEX_SLACK;
    if (sTexN == sTexCap) {
        sTexCap = sTexCap ? 2 * sTexCap : 1024;
        sTexR = realloc(sTexR, sTexCap * sizeof *sTexR);
    }
    sTexR[sTexN].lo = lo;
    sTexR[sTexN++].hi = lo + n;
}

static void snap_add(uint32_t lo, uint32_t n) {
    if (n == 0 || !port_ptr_ok((const void *) (uintptr_t) lo, 1)) return;
    uint32_t hi = lo + n + SNAP_PAD;
    if (!port_ptr_ok((const void *) (uintptr_t) lo, hi - lo)) hi = (lo & 0xF0000000u) + 0x00800000u; /* RDRAM's end */
    if (sSnapN == sSnapCap) {
        sSnapCap = sSnapCap ? 2 * sSnapCap : 4096;
        sSnapR = realloc(sSnapR, sSnapCap * sizeof *sSnapR);
    }
    sSnapR[sSnapN].lo = lo;
    sSnapR[sSnapN++].hi = hi;
}

static uint32_t walk_addr(uint32_t w1) { /* gfx_pc.c's seg_addr with the walk's own segments */
    for (int depth = 0; depth < 4; depth++) {
        if (w1 >= 0x40000000u || w1 == 0) return w1;
        const uint32_t seg = w1 >> 24;
        if (seg >= 16) return w1;
        if (sWalkSeg[seg] == 0) return 0x80000000u | (w1 & 0x7FFFFFu);
        w1 = sWalkSeg[seg] + (w1 & 0x00FFFFFFu);
    }
    return w1;
}

static void walk_dl(uint32_t a, int depth) {
    uint32_t start = a;
    if (depth > 24) return;
    while (sWalkCmds++ < 400000u && port_ptr_ok((const void *) (uintptr_t) a, 8)) {
        const uint32_t w0 = ((const uint32_t *) (uintptr_t) a)[0], w1 = ((const uint32_t *) (uintptr_t) a)[1];
        switch ((uint8_t) (w0 >> 24)) {
            case (uint8_t) G_VTX: snap_add(walk_addr(w1), ((w0 >> 12) & 0xFF) * 16); break;
            case (uint8_t) G_MTX: snap_add(walk_addr(w1), 64); break;
            case (uint8_t) G_MOVEMEM: snap_add(walk_addr(w1), (((w0 >> 19) & 0x1F) + 1) * 8); break;
            case (uint8_t) G_MOVEWORD:
                if (((w0 >> 16) & 0xFF) == G_MW_SEGMENT) /* as gfx_pc.c: a physical form back to the pointer */
                    sWalkSeg[((w0 & 0xFFFF) >> 2) & 0xF] = w1 >= 0xC0000000u ? w1 + 0x80000000u : w1;
                break;
            case (uint8_t) G_RDPHALF_1: sWalkHalf1 = w1; break;
            case (uint8_t) G_BRANCH_Z: walk_dl(walk_addr(sWalkHalf1), depth + 1); break; /* taken or not: both */
            case (uint8_t) G_DL:
                if ((w0 >> 16) & 1) { /* a branch: this list ends here */
                    snap_add(start, a + 8 - start);
                    a = start = walk_addr(w1);
                    continue;
                }
                walk_dl(walk_addr(w1), depth + 1);
                break;
            case (uint8_t) G_ENDDL: snap_add(start, a + 8 - start); return;
            case (uint8_t) G_SETCIMG:
                sWalkCimg = walk_addr(w1);
                sCurImg = -1;
                for (int i = 0; i < sNImg; i++)
                    if (sImg[i].addr == sWalkCimg) sCurImg = i;
                if (sCurImg < 0 && sNImg < 16) {
                    sCurImg = sNImg++;
                    sImg[sCurImg].addr = sWalkCimg;
                    sImg[sCurImg].rowbytes = (((w0 & 0xFFF) + 1) << ((w0 >> 19) & 3)) >> 1;
                    sImg[sCurImg].rows = 0;
                    sImg[sCurImg].tris = 0;
                }
                break;
            case (uint8_t) G_FILLRECT:
                if (sCurImg >= 0 && ((w0 & 0xFFF) >> 2) + 1 > sImg[sCurImg].rows) sImg[sCurImg].rows = ((w0 & 0xFFF) >> 2) + 1;
                break;
            case (uint8_t) G_TRI1:
            case (uint8_t) G_TRI2:
            case (uint8_t) G_QUAD:
                if (sCurImg >= 0) sImg[sCurImg].tris = 1;
                break;
            case (uint8_t) G_SETZIMG: zone_add(walk_addr(w1)); break;
            case (uint8_t) G_SETTIMG:
                sTimg = walk_addr(w1);
                sTimgSiz = (w0 >> 19) & 3;
                sTimgW = (w0 & 0xFFF) + 1;
                break;
            case (uint8_t) G_LOADBLOCK: /* texels uls..lrs from row ult */
                tex_add(sTimg, (w0 & 0xFFF) * ((sTimgW << sTimgSiz) >> 1) + ((((w1 >> 12) & 0xFFF) + 1) << sTimgSiz >> 1) + 8);
                break;
            case (uint8_t) G_LOADTILE: /* rows up to lrt (10.2) */
                tex_add(sTimg, (((w1 & 0xFFF) >> 2) + 1) * ((sTimgW << sTimgSiz) >> 1) + 8);
                break;
            case (uint8_t) G_LOADTLUT: tex_add(sTimg, ((((w1 >> 14) & 0x3FF) + 1) * 2)); break;
            case (uint8_t) G_TEXRECT:
            case (uint8_t) G_TEXRECTFLIP:
                if (sWalkCimg != 0 && ((sWalkCimg ^ sWalkCimg0) & 0x1FFFFFFFu) != 0) {
                    sWalkRamDraw++; /* (port_ram_drawn counts every one) */
                    if (zrow_known(sWalkCimg)) sWalkZrowLast = sWalkRamDraw;
                    else if (!gpu_only_known(sWalkCimg)) {
                        sWalkOtherLast = sWalkRamDraw;
                        static int dbg = -1; /* PORT_RAMDRAW_LOG=1: the first 400 draws the game waits for at the start */
                        static long nd;
                        if (dbg < 0) dbg = getenv("PORT_RAMDRAW_LOG") != NULL;
                        if (dbg && nd++ < 400)
                            fprintf(stderr, "[ramdraw] task %ld, draw %d into %08X (picture %08X) from %08X\n", sRtGiven + 1,
                                    sWalkRamDraw, sWalkCimg, sWalkCimg0, sTimg);
                    }
                }
                if (sCurImg >= 0 && ((w0 & 0xFFF) >> 2) + 1 > sImg[sCurImg].rows) sImg[sCurImg].rows = ((w0 & 0xFFF) >> 2) + 1;
                break;
        }
        a += 8;
    }
    snap_add(start, a + 8 - start);
}

static int snap_cmp(const void *x, const void *y) {
    const SnapRange *a = x, *b = y;
    return a->lo < b->lo ? -1 : a->lo > b->lo;
}

/* The ranges by address. They number thousands a task, and qsort's comparisons took about 1 ms a task on the game
 * thread between two drawings (the throne room at 1800 MHz: msort and snap_cmp 6% of the game thread, plus its
 * memcpy). A counting sort on the address's low 24 bits in two stable passes instead; ranges outside one 16 MB block
 * (none in this game: all of RDRAM is one) go to qsort. The merge that follows gives the same ranges whatever the
 * order of equal starts, so the copy's layout is the same as before. */
static void snap_sort(void) {
    static SnapRange *tmp;
    static int cap;
    static uint32_t cnt[4096];
    const int n = sSnapN;
    if (n < 2) return;
    const uint32_t top = sSnapR[0].lo & 0xFF000000u;
    for (int i = 1; i < n; i++)
        if ((sSnapR[i].lo & 0xFF000000u) != top) { qsort(sSnapR, n, sizeof *sSnapR, snap_cmp); return; }
    if (cap < n) {
        SnapRange *t = realloc(tmp, (size_t) sSnapCap * sizeof *tmp);
        if (t == NULL) { qsort(sSnapR, n, sizeof *sSnapR, snap_cmp); return; }
        tmp = t;
        cap = sSnapCap;
    }
    SnapRange *src = sSnapR, *dst = tmp;
    for (int shift = 0; shift < 24; shift += 12) {
        uint32_t at = 0;
        memset(cnt, 0, sizeof cnt);
        for (int i = 0; i < n; i++) cnt[(src[i].lo >> shift) & 4095u]++;
        for (int k = 0; k < 4096; k++) { const uint32_t c = cnt[k]; cnt[k] = at; at += c; }
        for (int i = 0; i < n; i++) dst[cnt[(src[i].lo >> shift) & 4095u]++] = src[i];
        SnapRange *sw = src; src = dst; dst = sw;
    }
    /* two passes: the sorted ranges are back in sSnapR */
}

/* The game thread, the render thread idle: copy the task's RSP inputs. Returns the task's draws into RAM (below). */
static int snap_take(uint32_t dl, uint32_t picture) {
    const unsigned long long t0 = host_now_ns();
    if (sSnapOk < 0) {
        const char *e = getenv("PORT_DRAW_COPY");
        sSnapOk = 0;
        if (e == NULL || atoi(e) != 0) {
            /* above 0x40000000 (the renderer takes lower values for segment addresses), below the N64's RAM */
            void *m = mmap((void *) 0x90000000u, SNAP_MAX, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (m != MAP_FAILED && (uintptr_t) m >= 0x40000000u && (uintptr_t) m + SNAP_MAX <= 0xC0000000u &&
                !((uintptr_t) m < 0x80800000u && (uintptr_t) m + SNAP_MAX > 0x80000000u)) {
                sSnapBuf = m;
                sSnapOk = 1;
            } else fprintf(stderr, "[gfx] render thread: no room for the copy of the RSP's inputs (%p): drawn from RAM\n", m);
        } else fprintf(stderr, "[gfx] render thread: PORT_DRAW_COPY=0, the RSP's inputs read from RAM while drawing\n");
    }
    sSnapLen = 0;
    sSnapN = 0;
    if (!sSnapOk) return 1; /* no walk: every task drawn as if inline */
    memset(sWalkSeg, 0, sizeof sWalkSeg); /* as gfx_start_frame */
    sWalkCmds = sWalkCimg = 0;
    sWalkCimg0 = picture; /* OSScTask.framebuffer: the image the task draws to be shown (not the depth clear's) */
    sTexN = sNZones = sNImg = 0;
    sCurImg = -1;
    sTimg = sTimgSiz = sTimgW = 0;
    zone_add(picture);
    zone_add((uint32_t) (uintptr_t) osViGetNextFramebuffer());
    { extern void *osViGetCurrentFramebuffer(void); zone_add((uint32_t) (uintptr_t) osViGetCurrentFramebuffer()); }
    sWalkRamDraw = sWalkZrowLast = sWalkOtherLast = 0;
    walk_dl(dl, 0);
    for (int i = 0; i < sNImg; i++) /* the images set: a small one keeps only its rows drawn */
        zone_add_len(sImg[i].addr, sImg[i].tris || sImg[i].rows == 0 ? SNAP_IMAGE_SPAN : sImg[i].rows * sImg[i].rowbytes + 8);
    static int tex_on = -1; /* PORT_DRAW_COPY=1: the RSP's inputs only, no textures (a test) */
    if (tex_on < 0) {
        tex_on = !(getenv("PORT_DRAW_COPY") && atoi(getenv("PORT_DRAW_COPY")) == 1);
        if (getenv("PORT_DRAW_SLACK")) SNAP_TEX_SLACK = (uint32_t) atoi(getenv("PORT_DRAW_SLACK"));
    }
    for (int i = 0; tex_on && i < sTexN; i++) { /* the textures outside every image's extent */
        const uint32_t lo = 0x80000000u | (sTexR[i].lo & 0x1FFFFFFFu), hi = lo + (sTexR[i].hi - sTexR[i].lo);
        int ok = 1;
        for (int z = 0; z < sNZones && ok; z++)
            if (hi > sZones[z] && lo < sZones[z] + sZoneLen[z]) ok = 0;
        if (ok && (sTexR[i].lo & 0xE0000000u) == 0x80000000u) snap_add(sTexR[i].lo, sTexR[i].hi - sTexR[i].lo);
    }
    snap_sort();
    int n = 0;
    for (int i = 0; i < sSnapN; i++) { /* merge overlapping and touching ranges */
        if (n > 0 && sSnapR[i].lo <= sSnapR[n - 1].hi) {
            if (sSnapR[i].hi > sSnapR[n - 1].hi) sSnapR[n - 1].hi = sSnapR[i].hi;
        } else sSnapR[n++] = sSnapR[i];
    }
    uint32_t off = 0;
    for (int i = 0; i < n; i++) {
        const uint32_t len = sSnapR[i].hi - sSnapR[i].lo;
        if (off + len > SNAP_MAX) { n = i; break; } /* the rest read from RAM */
        sSnapR[i].off = off;
        off += len;
    }
    /* the copy itself in two halves by bytes: the first here, the second on the render thread (idle until this
     * task), both before the game goes on (port_gfx_submit, snap_copy_half) */
    sCpSplit = n;
    for (int i = 0; i < n; i++)
        if (sSnapR[i].off + (sSnapR[i].hi - sSnapR[i].lo) / 2 >= off / 2) { sCpSplit = i; break; }
    if (!sCpOn) sCpSplit = n;
    sSnapN = n;
    sSnapLen = off;
    sSnapBytes += off;
    sSnapTasks++;
    sSnapNs += host_now_ns() - t0;
    return sWalkRamDraw;
}

/* The copy of ranges a..b-1 (planned by snap_take). */
static void snap_copy(int a, int b) {
    for (int i = a; i < b; i++)
        memcpy(sSnapBuf + sSnapR[i].off, (const void *) (uintptr_t) sSnapR[i].lo, sSnapR[i].hi - sSnapR[i].lo);
}
/* The copy's second half: claimed by the render thread as it takes the task, or by the game thread once its own half
 * is done if the render thread has not woken by then; both go on once both halves are done. */
static int sCpClaim, sCpDone;
static void snap_copy_half(int who) {
    int expect = 0;
    if (__atomic_compare_exchange_n(&sCpClaim, &expect, who, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        snap_copy(sCpSplit, sSnapN);
        __atomic_fetch_add(&sCpDone, 1, __ATOMIC_RELEASE);
    }
}
static void snap_copy_wait(void) {
    while (__atomic_load_n(&sCpDone, __ATOMIC_ACQUIRE) != 2) {
#if defined(__arm__) || defined(__aarch64__)
        __asm__ __volatile__("yield" ::: "memory");
#endif
    }
}

/* gfx_pc.c's seg_addr (the render thread): an address inside a copied range -> the copy. */
static void clock_poll(void);
static int sClockArmed;
void *port_snap_ptr(void *p) {
    const uint32_t a = (uint32_t) (uintptr_t) p;
    int lo = 0, hi = sSnapN - 1;
    if (__builtin_expect(__atomic_load_n(&sClockArmed, __ATOMIC_RELAXED), 0)) { /* the game thread's deadline */
        static unsigned n; /* (the render thread only) the clock read at every eighth address: addresses come thousands
                            * a task, and a read at each one was 1 ms a frame of clock_gettime in the throne room */
        if ((++n & 7) == 0) clock_poll();
    }
    if (sSnapLen == 0) return p;
    while (lo <= hi) {
        const int mid = (lo + hi) / 2;
        if (a < sSnapR[mid].lo) hi = mid - 1;
        else if (a >= sSnapR[mid].hi) lo = mid + 1;
        else return sSnapBuf + sSnapR[mid].off + (a - sSnapR[mid].lo);
    }
    return p;
}

/* gfx_pc.c's texture cache (the render thread): an address inside the copy -> the game's own address, the texture's
 * identity from task to task (the ranges are sorted by address and packed in that order, so the offsets rise too). */
void *port_snap_orig(void *p) {
    const uintptr_t a = (uintptr_t) p, base = (uintptr_t) sSnapBuf;
    int lo = 0, hi = sSnapN - 1;
    if (sSnapLen == 0 || a < base || a >= base + sSnapLen) return p;
    const uint32_t off = (uint32_t) (a - base);
    while (lo <= hi) {
        const int mid = (lo + hi) / 2;
        if (off < sSnapR[mid].off) hi = mid - 1;
        else if (off >= sSnapR[mid].off + (sSnapR[mid].hi - sSnapR[mid].lo)) lo = mid + 1;
        else return (void *) (uintptr_t) (sSnapR[mid].lo + (off - sSnapR[mid].off));
    }
    return p;
}

static void *render_main(void *unused) {
    (void) unused;
    host_fpu_check("render thread"); /* flush-to-zero, inherited from main (port/platform/host_fpu.c) */
#if defined(MIYOO)
    if (sRenderCpu >= 0) miyoo_worker_pin_self(sRenderCpu);
#endif
    pthread_mutex_lock(&sRtLock);
    for (;;) {
        while (sRtDrawn == sRtGiven) pthread_cond_wait(&sRtJobCv, &sRtLock);
        const RtJob job = sRtJob;
        pthread_mutex_unlock(&sRtLock);
        const double c0 = thread_cpu();
        const uint32_t t0 = port_time_us();
        if (job.copy) { /* the second half of the copy of the RSP's inputs (snap_take), then the game's half done */
            snap_copy_half(1);
            snap_copy_wait();
        }
        render_frame((uint32_t) (uintptr_t) port_snap_ptr((void *) (uintptr_t) job.dl), job.frame, job.screen);
        const uint32_t us = port_time_us() - t0;
        const double c1 = thread_cpu();
        pthread_mutex_lock(&sRtLock);
        sRtUs = us;
        sRtCpu += c1 - c0;
        sRtDrawn++;
        pthread_cond_broadcast(&sRtDoneCv);
    }
    return NULL;
}

/* 1: graphics tasks go to the render thread (decided once, at the first task: play mode is known by then). */
int port_gfx_async(void) {
    if (sRtOn >= 0) return sRtOn;
    const char *e = getenv("PORT_ASYNC_DRAW");
    sRtOn = gfx_enabled() && (e != NULL ? atoi(e) > 0 : gPortPlay);
    if (!sRtOn) return 0;
    sZrowOn = getenv("PORT_ZROW_WAIT") == NULL || atoi(getenv("PORT_ZROW_WAIT")) != 0;
    sCpOn = getenv("PORT_DRAW_COPY_SPLIT") == NULL || atoi(getenv("PORT_DRAW_COPY_SPLIT")) != 0;
    const char *c = getenv("PORT_DRAW_CORES");
#if defined(MIYOO)
    if (!gPortPlay) miyoo_worker_config(-1, -1, 0); /* headless: nothing pinned */
    else if (c == NULL || strcmp(c, "split") == 0) { sCoresName = "split"; sGameCpu = 0; sRenderCpu = 1; miyoo_worker_config(-1, 0, 0); }
    else if (strcmp(c, "alone") == 0) { sCoresName = "alone"; sGameCpu = 0; sRenderCpu = 1; miyoo_worker_config(-1, -1, 1); }
    else if (strcmp(c, "shared") == 0) { sCoresName = "shared"; sGameCpu = 0; sRenderCpu = 0; miyoo_worker_config(-1, 1, 0); }
    else if (strcmp(c, "float") == 0) { sCoresName = "float"; sGameCpu = 0; sRenderCpu = 1; miyoo_worker_config(-1, -1, 0); }
    else { sCoresName = "free"; miyoo_worker_config(-1, -1, 0); }
#else
    (void) c;
#endif
    pthread_condattr_t ca;
    pthread_condattr_init(&ca);
    pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
    pthread_cond_init(&sRtDoneCv, &ca);
    pthread_condattr_destroy(&ca);
    pthread_t t;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 2 * 1024 * 1024);
    if (pthread_create(&t, &a, render_main, NULL) != 0) {
        fprintf(stderr, "[gfx] render thread: pthread_create failed, drawing inline\n");
        sRtOn = 0;
        return 0;
    }
    pthread_attr_destroy(&a);
    pthread_detach(t);
    fprintf(stderr, "[gfx] render thread on: tasks drawn beside the game%s; cores %s\n",
            gPortPlay ? "" : " (headless: each DP done at its inline virtual time)", gPortPlay ? sCoresName : "not pinned");
    return 1;
}

/* Wait (lock held) until the render thread has drawn everything handed over; `why` indexes the counters. */
static void rt_wait_idle_locked(int why) {
    if (sRtDrawn == sRtGiven) return;
    const unsigned long long t0 = host_now_ns();
    while (sRtDrawn != sRtGiven) pthread_cond_wait(&sRtDoneCv, &sRtLock);
    sRtWaitNs[why] += host_now_ns() - t0;
    sRtWaits[why]++;
}

/* Hand a task to the render thread (the game thread, lock held; the render thread idle once the previous task is
 * drawn): the walk and the copy of its RSP inputs, then the thread draws it. Returns the draws into RAM the game waits
 * for at the start (rt_start_locked), and in *zrow those up to the last into a camera's depth row. */
static int rt_hand_over_locked(void *task, long frame, void *picture, int *zrow) {
    rt_wait_idle_locked(0); /* the RDP draws one task at a time */
    sRtJob.task = task;
    sRtJob.dl = ((const uint32_t *) task)[12];
    sRtRamDone = sRtRamWant = 0;
    int ram_draw = snap_take(sRtJob.dl, (uint32_t) (uintptr_t) picture); /* the RSP's inputs as they are now */
    sRtJob.copy = sSnapOk == 1;
    sCpClaim = sCpDone = 0;
    sRtJob.screen = (uint32_t) (uintptr_t) osViGetNextFramebuffer();
    sRtJob.frame = frame;
    sRtGiven++;
    *zrow = 0;
    if (sZrowOn && sSnapOk == 1) { /* the depth rows: waited for where the game reads them (port_zrow_read); images
                                    * the CPU never reads: not at all; the rest at the start, rt_start_locked */
        *zrow = sWalkZrowLast;
        ram_draw = sWalkOtherLast;
    }
    pthread_cond_signal(&sRtJobCv);
    if (sRtJob.copy) { /* the copy: the first half here, the second on the render thread (or here if it is late) */
        pthread_mutex_unlock(&sRtLock);
        const unsigned long long tc = host_now_ns();
        snap_copy(0, sCpSplit);
        __atomic_fetch_add(&sCpDone, 1, __ATOMIC_RELEASE);
        snap_copy_half(2);
        snap_copy_wait();
        if (__atomic_load_n(&sCpClaim, __ATOMIC_RELAXED) == 1) sCpByRender++;
        pthread_mutex_lock(&sRtLock);
        sSnapCopyNs += host_now_ns() - tc;
        sSnapNs += host_now_ns() - tc; /* (snap_take counted its walk) */
    }
    return ram_draw;
}

/* The task's start (the game thread, lock held, the task handed over last). A task that copies an image into RAM (the
 * pause blur's copy into the depth image, the frame echo): the game's code reads those soon after the start, not at
 * the done message (the N64's RDP copies a rectangle in a millisecond or two), so the game waits here until the render
 * thread has done that many texture rectangles into other images (port_ram_drawn, conker_gfx.inc.c), or the whole
 * task. The headless test found it (devrun1 14000: the pause blur over the depth image). The camera's depth row is
 * waited for where the game reads it (port_zrow_read), from this task on; the shadow texture not at all
 * (port_ram_image_gpu_only). */
static void rt_start_locked(int ram_draw, int zrow) {
    sZrowTask = sRtGiven;
    sZrowWant = zrow;
    if (ram_draw) {
        const unsigned long long t0 = host_now_ns();
        sRamDrawTasks++;
        sRtRamWant = ram_draw;
        while (sRtRamDone < sRtRamWant && sRtDrawn != sRtGiven) pthread_cond_wait(&sRtDoneCv, &sRtLock);
        if (sRtDrawn == sRtGiven) sRamWholeTasks++;
        sRtWaitNs[3] += host_now_ns() - t0;
    }
}

/* Play mode, the frame pacing (PORT_DRAW_EARLY, on unless 0). The
 * game's scheduler starts a graphics task only on a retrace (sched_updateGfxTask), so a task handed over at its start
 * that takes 34 ms (the copy and the drawing) costs 3 retraces. Here the next task, already queued, goes to the render
 * thread as soon as the last one is drawn and swapped and every game thread waits (os_dev.c's port_gfx_early): the
 * drawing begins up to a retrace before the start. At the start (port_gfx_submit) the copy of its RSP inputs is
 * compared with RAM: the same, and the task goes on as if handed over then (its DP done once drawn, as before); not the
 * same (the game changed something meanwhile), and it is drawn again from RAM as it is now (counted). Nothing the game
 * reads changes before the start: the last task's done message has been read (its depth sampled by the flares), the
 * depth rows and the draws into RAM are waited for from the start, and the drawn task is not taken before it. */
static void *sEarlyTask; /* handed over early, not yet started */
static uint32_t sEarlyDl;
static int sEarlyRam, sEarlyZrow;
static unsigned long long sEarlyT0, sEarlyN, sEarlyStarted, sEarlyRedo, sEarlyOther, sEarlyLeadNs, sEarlyCmpNs;
int port_gfx_early_ready(void) {
    if (sRtOn != 1) return 0;
    pthread_mutex_lock(&sRtLock);
    const int r = sSnapOk == 1 && sRtDrawn == sRtGiven && sRtTaken == sRtDrawn && sEarlyTask == NULL;
    pthread_mutex_unlock(&sRtLock);
    return r;
}
void port_gfx_submit_early(void *task, long frame, void *picture) {
    pthread_mutex_lock(&sRtLock);
    sEarlyRam = rt_hand_over_locked(task, frame, picture, &sEarlyZrow);
    sEarlyTask = task;
    sEarlyDl = sRtJob.dl;
    sEarlyT0 = host_now_ns();
    sEarlyN++;
    pthread_mutex_unlock(&sRtLock);
}
static int snap_same(void) { /* the copy of the RSP's inputs against RAM now */
    for (int i = 0; i < sSnapN; i++)
        if (memcmp(sSnapBuf + sSnapR[i].off, (const void *) (uintptr_t) sSnapR[i].lo, sSnapR[i].hi - sSnapR[i].lo) != 0)
            return 0;
    return 1;
}

/* osSpTaskStartGo (the game thread): hand the task over, or start the one handed over early. */
void port_gfx_submit(void *task, long frame, void *picture) {
    int zrow, ram_draw;
    pthread_mutex_lock(&sRtLock);
    if (sEarlyTask != NULL) {
        const unsigned long long t0 = host_now_ns();
        const int same = sEarlyTask == task && sEarlyDl == ((const uint32_t *) task)[12] && snap_same();
        sEarlyCmpNs += host_now_ns() - t0;
        if (same) {
            sEarlyStarted++;
            sEarlyLeadNs += t0 - sEarlyT0;
            sEarlyTask = NULL;
            rt_start_locked(sEarlyRam, sEarlyZrow);
            pthread_mutex_unlock(&sRtLock);
            return;
        }
        if (sEarlyTask == task) sEarlyRedo++;
        else sEarlyOther++;
        rt_wait_idle_locked(0);
        sRtTaken = sRtDrawn; /* that drawing dropped: drawn again below */
        sEarlyTask = NULL;
    }
    ram_draw = rt_hand_over_locked(task, frame, picture, &zrow);
    rt_start_locked(ram_draw, zrow);
    pthread_mutex_unlock(&sRtLock);
}

/* The game's camera is about to read or clear its depth row `row` (camera_checkOcclusion, a TARGET_MIYOO hook in
 * cameraocclusion.c): the render thread's copy into it from the last task handed over must be done, as it was when
 * drawn inline (the N64's RDP had copied it long before; the game reads the row in the next frame's logic). Before,
 * the game waited for it at the task's start (port_gfx_submit), all game threads stopped while the world drew. Play
 * mode: the other game threads run meanwhile (port_sched_hold, os_sched.c), those of a lower priority held back.
 * Headless (PORT_ASYNC_DRAW=1): this host thread waits, so the threads run in the inline order. */
extern void port_sched_hold(int (*ready)(void));
static int zrow_ready_locked(void) { return sRtDrawn >= sZrowTask || sRtRamDone >= sZrowWant; }
static int zrow_ready(void) {
    pthread_mutex_lock(&sRtLock);
    const int r = zrow_ready_locked();
    pthread_mutex_unlock(&sRtLock);
    return r;
}
void port_zrow_read(const void *row) {
    if (sRtOn != 1 || !sZrowOn) return;
    const uint32_t a = (uint32_t) (uintptr_t) row;
    pthread_mutex_lock(&sRtLock);
    sZrowReads++;
    if (a != 0 && !zrow_known(a) && sNZrow < 8) sZrowAddr[sNZrow++] = a; /* from the next task on (this one waited) */
    if (zrow_ready_locked()) { pthread_mutex_unlock(&sRtLock); return; }
    const unsigned long long t0 = host_now_ns();
    sZrowWaits++;
    if (gPortPlay) {
        sZrowHeld = 1;
        pthread_mutex_unlock(&sRtLock);
        port_sched_hold(zrow_ready);
        pthread_mutex_lock(&sRtLock);
        sZrowHeld = 0;
    } else
        while (!zrow_ready_locked()) pthread_cond_wait(&sRtDoneCv, &sRtLock);
    sZrowNs += host_now_ns() - t0;
    pthread_mutex_unlock(&sRtLock);
}

/* The event loop (the game thread): a task drawn and not yet taken? Its wall-clock drawing time and this thread's
 * CPU seconds since the last take. The first take pins the game thread (play mode, PORT_DRAW_CORES). */
int port_gfx_take_done(void **task, long *frame, unsigned *render_us, double *cpu_s) {
    static int pinned;
    static double cpu_taken;
    int got = 0;
    pthread_mutex_lock(&sRtLock);
    if (sRtTaken < sRtDrawn && sEarlyTask == NULL) { /* (a task drawn early: not before its start) */
        sRtTaken = sRtDrawn;
        *task = sRtJob.task;
        *frame = sRtJob.frame;
        *render_us = sRtUs;
        *cpu_s = sRtCpu - cpu_taken;
        cpu_taken = sRtCpu;
        got = 1;
    }
    pthread_mutex_unlock(&sRtLock);
    if (got && !pinned) {
        pinned = 1; /* after the boot's threads (the sound writer) started, as the worker's pinning was */
#if defined(MIYOO)
        if (sGameCpu >= 0) miyoo_worker_pin_self(sGameCpu);
#endif
    }
    return got;
}

/* Wait until the render thread is idle (the game thread: the headless DP done event, the end of the run). */
void port_gfx_sync(void) {
    if (sRtOn != 1) return;
    pthread_mutex_lock(&sRtLock);
    rt_wait_idle_locked(2);
    pthread_mutex_unlock(&sRtLock);
}

/* Play mode, every game thread waiting (play.c): wait until the real time `deadline` or until a task is drawn and
 * not yet taken, whichever comes first (1: the task). The old wait, as host_wait_until_ns: sleeps only while more
 * than 12 ms remain (the device's kernel rounds a sleep up to its 10 ms tick), then yields; the render thread's wake
 * comes at once. The wait now in use sleeps for the panel's vsync instead (below, before wait_until_ns). */
/* PORT_SPIN_NICE (play mode; default 0: off; e.g. 10): the game thread's nice while it yields for the last 12 ms before
 * a deadline. Off by default (device runs at 1200 MHz: nice 10 gave 22.1 fps against 21.2 but delivered 4.9% of
 * the retraces late against 0.3%, and 11.6% at 1500 MHz; the sound's gaps were the same). The renderer's worker shares core 0 with it (cores split); at nice 0 a thread that only yields still takes
 * about half of the core from a busy worker (CFS picks it again while its virtual runtime lags), at 10 (weight 110
 * against 1024) about a tenth. It still runs at every tick, as before (a yield never preempts the worker between
 * ticks), so the deadlines are kept as well as they were. Set back to 0 before the game's code runs again. Needs the
 * right to lower the nice again (root on the device; else off). */
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
static int sSpinNice = -1, sSpinNiced;
static unsigned long long sSpinNiceN;
static void spin_nice(int on) {
    if (sSpinNice < 0) {
        const char *e = getenv("PORT_SPIN_NICE");
        sSpinNice = e != NULL ? atoi(e) : 0;
        struct rlimit rl; /* lowering the nice again: root, or RLIMIT_NICE up to 0 */
        const int back = geteuid() == 0 || (getrlimit(RLIMIT_NICE, &rl) == 0 && rl.rlim_cur >= 20);
        if (!gPortPlay || !back || sSpinNice < 0 || sSpinNice > 19) sSpinNice = 0;
    }
    if (sSpinNice == 0 || sSpinNiced == on) return;
    if (setpriority(PRIO_PROCESS, (id_t) syscall(SYS_gettid), on ? sSpinNice : 0) == 0) {
        sSpinNiced = on;
        sSpinNiceN += on;
    } else if (!on) sSpinNice = 0;
}
/* The precise wake-up. The device's kernel ends a sleep only on its 10 ms tick,
 * so the old wait yielded in a loop through the last 12 ms before a deadline. Now the game thread sleeps on the render
 * thread's condition variable and uses no CPU, and one of two things wakes it at the deadline:
 *  - the render thread, while it draws a task: at each address it resolves (port_snap_ptr, thousands a task) it
 *    looks whether a deadline is set and has passed (clock_poll: one load when none is set, a clock read when one
 *    is), and signals. A thread woken from a sleep runs at once on this kernel, beside a busy one on its core too
 *    (tools/miyoo/sleep-test.c: 0.02 ms on average);
 *  - the panel's vsync, while the render thread is idle (or the wait is not for the render thread at all): the
 *    retraces follow the vsync (play.c), host_play.c's present thread waits for it and signals (port_gfx_tick). Not
 *    while a task is being drawn: that wait holds the framebuffer's lock to its vsync and cannot be ended, so the
 *    picture of a task that got ready meanwhile would reach the screen a vsync later.
 * The sleep's own timeout is a guard (the deadline plus 3 ms, rounded up by the kernel). A deadline neither can serve
 * (a timer's between two vsyncs, the clock not yet in step, PORT_PRECISE_WAIT=0) is waited for the old way.
 * PORT_COOP_WAIT=0: the render thread wakes nobody (its part alone off). */
extern int host_tick_plan(unsigned long long now, unsigned long long deadline, unsigned long long *until);
extern void host_tick_request(void);
#define WAIT_GUARD_NS 3000000ull
static int sCoop = -1;      /* the render thread as the clock */
static int sTickWait;       /* the game thread sleeps for a vsync's tick (sRtLock) */
static int sClockArmed;     /* atomic: ... or for sClockDue, which the render thread watches */
static uint32_t sClockDue;  /* in 1024 ns units, modulo 2^32 (compared by difference) */
static unsigned long long sWaitN[4], sWaitGuardN[4], sWaitYieldNs, sWaitYieldN; /* [1] the vsync, [2] the render thread, [3] the kernel's tick */
static unsigned long long sWakeN[4], sWakeLateNs[4], sWakeMaxNs[4], sWakeOver2[4], sWakeOver8[4]; /* woken for a deadline: how late */
void port_gfx_tick(void) { /* host_play.c's present thread, at each vsync it notes */
    if (sRtOn != 1) return;
    pthread_mutex_lock(&sRtLock);
    if (sTickWait) pthread_cond_broadcast(&sRtDoneCv);
    pthread_mutex_unlock(&sRtLock);
}
static void clock_poll(void) { /* the render thread; a deadline is set */
    if ((int32_t) ((uint32_t) (host_now_ns() >> 10) - __atomic_load_n(&sClockDue, __ATOMIC_RELAXED)) < 0) return;
    pthread_mutex_lock(&sRtLock);
    if (sClockArmed) {
        __atomic_store_n(&sClockArmed, 0, __ATOMIC_RELAXED);
        pthread_cond_broadcast(&sRtDoneCv);
    }
    pthread_mutex_unlock(&sRtLock);
}
/* The rasterizer's rows (gfx_soft.c's pend_rows: each waiting triangle's rows in a band, on the render thread and on
 * its worker): the same look at the game thread's deadline, the clock read at every fourth call while one is set.
 * Without it the render thread went for several ms between two addresses while it drew a batch's bands, and a third
 * of the wake-ups came more than 2 ms late (device). */
void port_gfx_clock_poll(void) {
    static __thread unsigned n;
    if (!__atomic_load_n(&sClockArmed, __ATOMIC_RELAXED) || (++n & 3)) return;
    clock_poll();
}
static int wait_until_ns(unsigned long long deadline);
int port_gfx_wait_until_ns(unsigned long long deadline) {
    const int r = wait_until_ns(deadline);
    spin_nice(0);
    return r;
}
static int wait_until_ns(unsigned long long deadline) {
    unsigned long long yield0 = 0;
    int r, slept = 0; /* slept: how the last pass slept (1 the vsync, 2 the render thread, 3 the kernel's tick) */
    if (sCoop < 0) {
        const char *e = getenv("PORT_COOP_WAIT"), *all = getenv("PORT_PRECISE_WAIT");
        sCoop = !((e != NULL && atoi(e) <= 0) || (all != NULL && atoi(all) <= 0));
    }
    for (;;) {
        const unsigned long long now = host_now_ns();
        unsigned long long until = 0;
        int drawn;
        if ((slept == 1 || slept == 2) && now >= deadline) { /* woken for the deadline: how long after it */
            const unsigned long long late = now - deadline;
            sWakeN[slept]++;
            sWakeLateNs[slept] += late;
            if (late > sWakeMaxNs[slept]) sWakeMaxNs[slept] = late;
            sWakeOver2[slept] += late > 2000000ull;
            sWakeOver8[slept] += late > 8000000ull;
        }
        slept = 0;
        pthread_mutex_lock(&sRtLock);
        drawn = (sRtTaken < sRtDrawn && sEarlyTask == NULL) || (sZrowHeld && zrow_ready_locked());
        if (!drawn && now < deadline && !host_play_quit()) {
            const int busy = sRtDrawn != sRtGiven; /* the render thread draws: it is the clock, and no vsync wait */
            int how = 0;
            if (busy && sCoop) {
                how = 2;
                until = deadline + WAIT_GUARD_NS;
            } else if (!busy) {
                const int tick = host_tick_plan(now, deadline, &until);
                if (tick) host_tick_request(); /* (-1: to find the vsyncs again; the wait itself is the old one) */
                if (tick > 0) how = 1;
            }
            if (!how && deadline - now > 12000000ull) {
                how = 3;
                until = deadline - 12000000ull;
            }
            if (how) {
                const struct timespec ts = { (time_t) (until / 1000000000ull), (long) (until % 1000000000ull) };
                sTickWait = how == 1;
                if (how == 2) {
                    __atomic_store_n(&sClockDue, (uint32_t) (deadline >> 10), __ATOMIC_RELAXED);
                    __atomic_store_n(&sClockArmed, 1, __ATOMIC_RELEASE);
                }
                if (pthread_cond_timedwait(&sRtDoneCv, &sRtLock, &ts) != 0) sWaitGuardN[how]++;
                sTickWait = 0;
                __atomic_store_n(&sClockArmed, 0, __ATOMIC_RELAXED);
                sWaitN[how]++;
                slept = how;
                drawn = (sRtTaken < sRtDrawn && sEarlyTask == NULL) || (sZrowHeld && zrow_ready_locked());
                pthread_mutex_unlock(&sRtLock);
                if (drawn) { r = 1; break; }
                continue;
            }
        }
        pthread_mutex_unlock(&sRtLock);
        if (drawn) { r = 1; break; }
        if (now >= deadline || host_play_quit()) { r = 0; break; }
        if (!yield0) yield0 = now;
        spin_nice(1);
        sched_yield();
    }
    if (yield0) {
        sWaitYieldNs += host_now_ns() - yield0;
        sWaitYieldN++;
    }
    return r;
}

/* The report at exit (port_gfx_report, after port_gfx_sync). */
static void rt_report(void) {
    if (sRtOn != 1) return;
    fprintf(stderr, "[gfx] render thread: %ld tasks; the game waited for it %u times at a hand-over (%.1f ms), %u at a present "
            "(%.1f ms), %u at a sync (%.1f ms); cores %s\n", sRtDrawn, sRtWaits[0], sRtWaitNs[0] / 1e6, sRtWaits[1],
            sRtWaitNs[1] / 1e6, sRtWaits[2], sRtWaitNs[2] / 1e6, gPortPlay ? sCoresName : "not pinned");
    if (sSnapTasks)
        fprintf(stderr, "[gfx] the RSP's inputs copied at each start: %.1f KB and %.3f ms a task (the game thread; "
                "%.3f ms of it the copy); %llu tasks drew into RAM and were waited for until those draws were done "
                "(%.1f ms; %llu to their end)\n", sSnapBytes / 1024.0 / sSnapTasks, sSnapNs / 1e6 / sSnapTasks,
                sSnapCopyNs / 1e6 / sSnapTasks, sRamDrawTasks, sRtWaitNs[3] / 1e6,
                sRamWholeTasks);
    if (gPortPlay) {
        static const char *const who[3] = { "the panel's vsync", "the render thread", NULL };
        fprintf(stderr, "[gfx] the game thread's waits for a deadline: %llu sleeps for the panel's vsync (%llu ended by the "
                "guard's timeout), %llu for the render thread's signal (%llu by the guard), %llu on the kernel's tick; "
                "%llu waits yielded to the deadline (%.1f s in all)\n", sWaitN[1], sWaitGuardN[1], sWaitN[2], sWaitGuardN[2],
                sWaitN[3], sWaitYieldN, sWaitYieldNs / 1e9);
        for (int i = 1; i <= 2; i++)
            if (sWakeN[i])
                fprintf(stderr, "[gfx] woken for a deadline by %s %llu times: %.2f ms after it (mean), %.1f at most, %llu more "
                        "than 2 ms, %llu more than 8\n", who[i - 1], sWakeN[i], sWakeLateNs[i] / 1e6 / sWakeN[i],
                        sWakeMaxNs[i] / 1e6, sWakeOver2[i], sWakeOver8[i]);
    }
    if (sSpinNice > 0)
        fprintf(stderr, "[gfx] the game thread yielded at nice %d before a deadline %llu times (PORT_SPIN_NICE)\n", sSpinNice,
                sSpinNiceN);
    if (sSnapTasks)
        fprintf(stderr, "[gfx] the copy's second half: on the render thread for %llu of %llu tasks%s\n", sCpByRender,
                sSnapTasks, sCpOn ? "" : " (PORT_DRAW_COPY_SPLIT=0: all on the game thread)");
    if (sEarlyN)
        fprintf(stderr, "[gfx] drawn early (PORT_DRAW_EARLY): %llu tasks handed over before their start (%.1f ms before it, "
                "mean), %llu drawn again (their RSP inputs changed), %llu not the task started; the comparison %.3f ms a "
                "task\n", sEarlyN, sEarlyStarted ? sEarlyLeadNs / 1e6 / sEarlyStarted : 0.0, sEarlyRedo, sEarlyOther,
                sEarlyCmpNs / 1e6 / sEarlyN);
    if (sZrowOn)
        fprintf(stderr, "[gfx] the camera's depth row: %llu reads, %llu waited for the render thread (%.1f ms in all); "
                "%d rows known\n", sZrowReads, sZrowWaits, sZrowNs / 1e6, sNZrow);
    else fprintf(stderr, "[gfx] the camera's depth row: PORT_ZROW_WAIT=0, waited for at each task's start\n");
}

/* Play mode: the last task's picture to the screen (port/platform/play.c, on osViSwapBuffer; host_play.c shows it).
 * The game swaps a task's image after its DP done and before it starts the next task (scheduler.c), so the render
 * thread is idle here; the wait is a guard (counted in the report). */
void port_gfx_present(long frame) {
    extern void host_screen_present(const unsigned *xrgb, int w, int h, long frame);
    int w = 0, h = 0;
    if (sRtOn == 1) {
        pthread_mutex_lock(&sRtLock);
        rt_wait_idle_locked(1);
        pthread_mutex_unlock(&sRtLock);
    }
    const uint32_t *fb = gfx_soft_get_framebuffer(&w, &h);
    if (fb != NULL) host_screen_present((const unsigned *) fb, w, h, frame);
}
