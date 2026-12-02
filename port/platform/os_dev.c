/* The N64's devices for native code: video (VI), cartridge (PI), controllers and EEPROM (SI), audio (AI),
 * the RSP tasks, the clock, and the small system-library calls that have nothing to do natively.
 *
 * Behaviour follows the earlier experiment's runtime (miyoo-port/port/rt/rt_dev.c and the hooks of its
 * recompiler config). Headless for now: graphics tasks go to the renderer when one is attached
 * (port_gfx_task), audio tasks to the audio HLE (port/audio), controllers report no buttons.
 */
#include "port.h"
#include <PR/sched.h>
#include "../audio/port_audio.h"
#undef osMotorStart
#undef osMotorStop

#define CLOCK_STEP 938 /* each clock read moves virtual time 0.02 ms, so a wait on the clock ends */

long gPortViCount;
static long n_frames, n_audio_tasks, n_presented;
static double start_cpu, gfx_seconds;
long port_frame_count(void) { return n_frames; } /* graphics tasks started (calltrace.c) */

/* ------------------------------------------------------------------ VI */
static OSMesgQueue *vi_mq;
static OSMesg vi_msg;
static u32 vi_every = 1;
static void *vi_cur_fb, *vi_next_fb;

/* libultra's VI state; Rare's code reads it in a few places */
static u32 vi_ctx[2][16];
void *__osViCurr = vi_ctx[0];
void *__osViNext = vi_ctx[1];

static int eeprom_dirty;
static long eeprom_dirty_vi;
static void eeprom_flush(void);

/* PORT_TIME_LOAD=1: for every second (60 VIs) in which the game inflated data, the CPU time of that second and the
 * inflater's share (boot_decompress, port/hasm/inflate.c). A level load spreads over a few seconds: the game keeps
 * running its frames while it loads. */
int gPortTimeLoad;
extern double gPortInflateSeconds;
extern u32 gPortInflateStreams, gPortInflateBytes;
static void time_load(void) {
    static double last, inflate_last;
    static u32 streams_last, bytes_last;
    double now;
    if (gPortViCount % 60 != 0) return;
    now = host_cpu_seconds();
    if (gPortInflateStreams != streams_last)
        host_log("[load] VIs %ld-%ld: %.0f ms CPU, inflate %.0f ms (%u streams, %u KB out)\n", gPortViCount - 60,
                 gPortViCount, (now - last) * 1000, (gPortInflateSeconds - inflate_last) * 1000,
                 gPortInflateStreams - streams_last, (gPortInflateBytes - bytes_last) >> 10);
    last = now;
    inflate_last = gPortInflateSeconds;
    streams_last = gPortInflateStreams;
    bytes_last = gPortInflateBytes;
}

void port_vi_tick(void) {
    gPortViCount++;
    if (gPortTimeLoad) time_load();
    if (vi_next_fb != vi_cur_fb) {
        vi_cur_fb = vi_next_fb;
        n_presented++;
    }
    if (vi_mq && gPortViCount % vi_every == 0) port_send(vi_mq, vi_msg);
    if (eeprom_dirty && gPortViCount - eeprom_dirty_vi >= 60) eeprom_flush(); /* a second after a save's last block */
    if (gPortViLimit && gPortViCount >= gPortViLimit) port_stop();
    if (gPortPlay) port_play_vi(); /* lateness, the 5 s report line */
}

void osCreateViManager(OSPri pri) { (void)pri; }
void osViSetMode(OSViMode *mode) { (void)mode; }
void osViSetEvent(OSMesgQueue *mq, OSMesg msg, u32 retraceCount) {
    vi_mq = mq;
    vi_msg = msg;
    vi_every = retraceCount ? retraceCount : 1;
}
void port_gfx_swapped(void *fb);
void osViSwapBuffer(void *fb) {
    vi_next_fb = fb;
    port_gfx_swapped(fb);
    if (gPortPlay) port_play_swap(fb); /* the picture to the screen */
}
void *osViGetCurrentFramebuffer(void) { return vi_cur_fb; }
void *osViGetNextFramebuffer(void) { return vi_next_fb; }
void osViBlack(u8 active) { (void)active; }
void osViSetSpecialFeatures(u32 func) { (void)func; }
void __osViInit(void) {}

/* ------------------------------------------------------------------ PI: the cartridge */
void port_rom_copy(void *dst, u32 romAddr, u32 size) {
    romAddr &= 0x0FFFFFFF;
    if ((u64)romAddr + size > host_rom_size) host_fatal("cartridge read past the end of the ROM: %08X + %X", romAddr, size);
    __builtin_memcpy(dst, host_rom + romAddr, size);
}

u32 port_rom_word(u32 romAddr) {
    romAddr &= 0x0FFFFFFF;
    if (romAddr + 4 > host_rom_size) host_fatal("cartridge word read past the end of the ROM: %08X", romAddr);
    return port_be32(host_rom + romAddr);
}

OSDevMgr __osPiDevMgr;
void osCreatePiManager(OSPri pri, OSMesgQueue *cmdQ, OSMesg *cmdBuf, s32 cmdMsgCnt) {
    (void)pri;
    osCreateMesgQueue(cmdQ, cmdBuf, cmdMsgCnt);
    __osPiDevMgr.active = 1;
    __osPiDevMgr.cmdQueue = cmdQ;
}
void __osPiGetAccess(void) {}
void __osPiRelAccess(void) {}

/* The DMA is done at once. libultra fills the request block in before queueing it; the game's sound loader
 * reads it back when the "done" message arrives, to find which instrument the data belongs to. */
s32 osPiStartDma(OSIoMesg *mb, s32 pri, s32 dir, u32 devAddr, void *vAddr, u32 nbytes, OSMesgQueue *mq) {
    if (dir == OS_READ) port_rom_copy(vAddr, devAddr, nbytes);
    mb->hdr.type = dir == OS_READ ? OS_MESG_TYPE_DMAREAD : OS_MESG_TYPE_DMAWRITE;
    mb->hdr.pri = (u8)pri;
    mb->hdr.retQueue = mq;
    mb->dramAddr = vAddr;
    mb->devAddr = devAddr;
    mb->size = nbytes;
    port_send(mq, (OSMesg)mb);
    port_resched();
    return 0;
}
u32 osPiGetStatus(void) { return 0; }
s32 osEPiRawStartDma(OSPiHandle *h, s32 dir, u32 devAddr, void *vAddr, u32 nbytes) {
    (void)h;
    if (dir == OS_READ) port_rom_copy(vAddr, devAddr, nbytes);
    return 0;
}
s32 osPiRawStartDma(s32 dir, u32 devAddr, void *vAddr, u32 nbytes) {
    if (dir == OS_READ) port_rom_copy(vAddr, devAddr, nbytes);
    return 0;
}
s32 osPiRawReadIo(u32 devAddr, u32 *data) {
    *data = port_rom_word(devAddr);
    return 0;
}
s32 osPiReadIo(u32 devAddr, u32 *data) {
    *data = port_rom_word(devAddr);
    return 0;
}

/* ------------------------------------------------------------------ SI: controllers, EEPROM, paks */
/* 16K EEPROM, in the N64's byte order: the save code writes its checksums big-endian (savedata.c), so a save file
 * is the same 2,048 bytes as the N64's EEPROM and an emulator's .eep file. */
static u8 eeprom[2048];

/* libultra's EEPROM timer queue: Rare's save code paces its writes with one-shot timers on it (the
 * reference runtime creates it after the game's first osContInit; so does this one). */
OSTimer __osEepromTimer;
OSMesgQueue __osEepromTimerQ;
OSMesg __osEepromTimerMsg;
u8 __osContLastCmd;
u8 __osMaxControllers = 4;

static s32 cont_init(OSMesgQueue *mq, u8 *bits, OSContStatus *status) {
    int i;
    (void)mq;
    *bits = 1;
    for (i = 0; i < 4; i++) {
        status[i].type = i == 0 ? CONT_TYPE_NORMAL : 0;
        status[i].status = 0;
        status[i].errno = i == 0 ? 0 : CONT_NO_RESPONSE_ERROR;
    }
    if (__osEepromTimerQ.msgCount == 0) osCreateMesgQueue(&__osEepromTimerQ, &__osEepromTimerMsg, 1);
    return 0;
}
s32 osContInit(OSMesgQueue *mq, u8 *bits, OSContStatus *status) { return cont_init(mq, bits, status); }
s32 osContInit2(OSMesgQueue *mq, u8 *bits, OSContStatus *status) { return cont_init(mq, bits, status); }

s32 osContStartReadData(OSMesgQueue *mq) {
    OSMesg msg = NULL;
    OSMesgQueue *si = port_event_queue(OS_EVENT_SI, &msg);
    port_post_later(mq, si == mq ? msg : NULL, 1);
    return 0;
}

/* Controller 1 as the front end last read it (N64 button bits; stick -80..80). */
u16 gPortPadButtons;
s8 gPortPadX, gPortPadY;
static int quit_wanted;
void osContGetReadData(OSContPad *pad) {
    int i;
    port_input_poll(n_frames, &gPortPadButtons, &gPortPadX, &gPortPadY); /* PORT_INPUT: a script's state */
    /* PORT_PLAY / PORT_EVDEV: the Miyoo's buttons; PORT_RECORD: the states written down (input_play.c). A quit
     * waits until no save block has been written for half a second (a save is a burst of 8-byte blocks), then
     * stops the game the normal way: port_report writes the save file. */
    if (port_play_poll(n_frames, gPortViCount, &gPortPadButtons, &gPortPadX, &gPortPadY)) quit_wanted = 1;
    if (quit_wanted && (!eeprom_dirty || gPortViCount - eeprom_dirty_vi >= 30)) port_stop();
    for (i = 0; i < 4; i++) {
        pad[i].button = i == 0 ? gPortPadButtons : 0;
        pad[i].stick_x = i == 0 ? gPortPadX : 0;
        pad[i].stick_y = i == 0 ? gPortPadY : 0;
        pad[i].errno = i == 0 ? 0 : CONT_NO_RESPONSE_ERROR;
    }
}

s32 osEepromProbe(OSMesgQueue *mq) {
    (void)mq;
    return EEPROM_TYPE_16K;
}
s32 osEepromRead(OSMesgQueue *mq, u8 address, u8 *buffer) {
    int i;
    (void)mq;
    for (i = 0; i < 8; i++) buffer[i] = eeprom[address * 8 + i];
    return 0;
}
s32 osEepromWrite(OSMesgQueue *mq, u8 address, u8 *buffer) {
    int i;
    (void)mq;
    for (i = 0; i < 8; i++) eeprom[address * 8 + i] = buffer[i];
    if (host_env_long("PORT_TRACE_EEPROM", 0)) host_log("[eeprom] write block %02X at VI %ld\n", address, gPortViCount);
    eeprom_dirty = 1;
    eeprom_dirty_vi = gPortViCount;
    return 0;
}
s32 __osEepStatus(OSMesgQueue *mq, OSContStatus *data) {
    (void)mq;
    data->type = CONT_EEPROM | CONT_EEP16K;
    data->status = 0;
    data->errno = 0;
    return 0;
}

/* The save on disk: PORT_SAVE=<file>. Written a second after the last change (a save is a burst of 8-byte writes,
 * one per 12 ms timer) and at exit, through a temporary file renamed over the old one, so a power cut leaves the
 * old save whole. A missing file is a new EEPROM (all zero, as the reference runtime starts). */
static void eeprom_flush(void) {
    const char *path = host_getenv("PORT_SAVE");
    if (!eeprom_dirty || !path) return;
    if (host_replace_file(path, eeprom, sizeof eeprom) == 0) eeprom_dirty = 0;
    else host_log("[port] cannot write the save %s\n", path);
}
static void eeprom_load(void) {
    const char *path = host_getenv("PORT_SAVE");
    int n = path ? host_read_file(path, eeprom, sizeof eeprom) : -1;
    if (n >= 0 && n != (int)sizeof eeprom) host_log("[port] %s is shorter than a save: starting from what it holds\n", path);
}

s32 osPfsInit(OSMesgQueue *mq, OSPfs *pfs, int channel) {
    (void)mq; (void)pfs; (void)channel;
    return PFS_ERR_NOPACK;
}
s32 osMotorInit(OSMesgQueue *mq, OSPfs *pfs, int channel) {
    (void)mq; (void)pfs; (void)channel;
    return PFS_ERR_NOPACK;
}
#undef osMotorStart
#undef osMotorStop
s32 osMotorStart(OSPfs *pfs) { (void)pfs; return 0; }
s32 osMotorStop(OSPfs *pfs) { (void)pfs; return 0; }

/* ------------------------------------------------------------------ AI */
/* Headless (and play mode without a sound device): the AI plays its two buffers on the platform's clock, as the
 * reference runtime does. Play mode with a device (port/audio/port_audio.c): a buffer plays until the writer
 * thread has taken all of it from the ring, so osAiGetLength and osAiGetStatus follow what the device has used. */
static u32 ai_len[2], ai_freq = 22050;
static int ai_n, ai_live = -1; /* -1 until the first buffer opens play mode's device, or not */
static u64 ai_start;
static u32 ai_end[2], ai_queued; /* play mode with a device: the stream frame at which each queued buffer ends */
static long ai_refused;           /* buffers given while two were queued (the N64's AI ignores them too) */
static u64 ai_ticks(u32 len) { return (u64)(len / 4) * PORT_TICKS_PER_SEC / ai_freq; }

static void ai_done(void) { /* the DMA of the current buffer ended: the AI event */
    OSMesg msg = NULL;
    OSMesgQueue *mq = port_event_queue(OS_EVENT_AI, &msg);
    if (mq) port_send(mq, msg);
}
static u32 ai_live_sync(void) { /* returns the writer's count it synced to */
    u32 taken = port_audio_taken();
    while (ai_n > 0 && (s32)(taken - ai_end[0]) >= 0) {
        ai_len[0] = ai_len[1];
        ai_end[0] = ai_end[1];
        ai_n--;
        ai_done();
    }
    return taken;
}

void port_ai_tick(void) {
    if (ai_n > 0) {
        ai_len[0] = ai_len[1];
        ai_n--;
    }
    if (ai_n > 0) {
        ai_start = gPortNow;
        port_event_add(gPortNow + ai_ticks(ai_len[0]), PORT_EV_AI, NULL, NULL, 0, NULL);
    }
    ai_done();
}
s32 osAiSetFrequency(u32 freq) {
    if (freq) ai_freq = freq;
    return (s32)ai_freq;
}
s32 osAiSetNextBuffer(void *buf, u32 len) {
    if (ai_live < 0) ai_live = port_audio_open(ai_freq);
    if (ai_live) {
        if (ai_n >= 2) port_audio_wait_taken(ai_end[0]); /* PORT_AUDIO_TEST_PACE=1 only */
        ai_live_sync();
    }
    if (ai_n >= 2) {
        ai_refused++;
        return -1;
    }
    if (len == 0) return 0;
    port_audio_buffer(buf, len, ai_freq);
    if (ai_live) {
        ai_queued += len / 4;
        ai_end[ai_n] = ai_queued;
        ai_len[ai_n++] = len;
        return 0;
    }
    ai_len[ai_n++] = len;
    if (ai_n == 1) {
        ai_start = gPortNow;
        port_event_add(gPortNow + ai_ticks(len), PORT_EV_AI, NULL, NULL, 0, NULL);
    }
    return 0;
}
u32 osAiGetLength(void) {
    u64 played;
    if (ai_live > 0) {
        u32 taken = ai_live_sync();
        return ai_n ? (ai_end[0] - taken) * 4 : 0;
    }
    if (!ai_n) return 0;
    played = (gPortNow - ai_start) * ai_freq / PORT_TICKS_PER_SEC * 4;
    return played >= ai_len[0] ? 0 : (ai_len[0] - (u32)played) & ~3u;
}
u32 osAiGetStatus(void) {
    if (ai_live > 0) ai_live_sync();
    return (ai_n >= 2 ? AI_STATUS_FIFO_FULL : 0) | (ai_n >= 1 ? AI_STATUS_DMA_BUSY : 0);
}

/* ------------------------------------------------------------------ SP: graphics and audio tasks */
void osSpTaskLoad(OSTask *task) { (void)task; }
void osSpTaskYield(void) {}
OSYieldResult osSpTaskYielded(OSTask *task) { (void)task; return 0; }

/* The renderer (port/gfx) draws a graphics task; without it, frames are counted only. */
void port_gfx_task(void *task, long frame) __attribute__((weak));
void port_memdump_frame(long frame); /* PORT_RAMDUMP, PORT_WATCH: memdump.c */

/* PORT_ASYNC_DRAW (port/gfx/conker_port.c): a render thread draws each graphics task beside the game, as the N64's
 * RDP draws beside the CPU. The SP done message comes 1 tick after the start as before (the RSP's part; the game's
 * scheduler then runs the audio tasks meanwhile, as on the N64); the DP done message once the task is drawn and the
 * RDP's images are in RAM. Play mode: when a scheduling pass finds the task drawn (port_gfx_poll, fire_due), and
 * not before 2 ticks after the start. Headless: at 2 ticks after the start, as when drawn inline, the event loop
 * waiting for the render thread first (PORT_EV_DRAWN): the same run, the drawing beside the game's code. */
int port_gfx_async(void) __attribute__((weak));
void port_gfx_submit(void *task, long frame, void *picture) __attribute__((weak));
int port_gfx_take_done(void **task, long *frame, unsigned *render_us, double *cpu_s) __attribute__((weak));
void port_gfx_sync(void) __attribute__((weak));
void port_play_gfx_done(void *task, long frame, unsigned render_us); /* play.c */
int gPortDrawAsync = -1;
static OSMesgQueue *drawn_mq; /* play mode: the DP done of the task on the render thread */
static OSMesg drawn_msg;
static u64 drawn_when;

/* Play mode, the frame pacing (PORT_DRAW_EARLY, conker_port.c): the next graphics task is handed to the render thread
 * before the game's scheduler starts it on a retrace, once the last one is drawn, its picture swapped (the scheduler's
 * sched_finishGfxTask, the only place the game swaps) and its done message read, every game thread waiting. */
extern OSMesgQueue gSchedTaskQueue; /* the game's scheduler's queue of graphics tasks (schedinit.c) */
int port_gfx_early_ready(void) __attribute__((weak));
void port_gfx_submit_early(void *task, long frame, void *picture) __attribute__((weak));
static OSScTask *last_sc; /* the graphics task started last (play mode, the render thread) */
static int last_sc_state; /* 0 started, 1 its DP done sent, 2 its picture swapped */
static int early_on = -1;
static OSScTask *early_sc; /* handed over early, not yet started */
void port_gfx_swapped(void *fb) {
    if (last_sc && last_sc_state == 1 && fb == last_sc->framebuffer) last_sc_state = 2;
}
int port_gfx_early(void) {
    OSScTask *sc;
    if (gPortDrawAsync < 0) return 0; /* decided at the first graphics task */
    if (early_on < 0) early_on = gPortPlay && gPortDrawAsync > 0 && port_gfx_early_ready && host_env_long("PORT_DRAW_EARLY", 1) > 0;
    if (!early_on || early_sc || !last_sc || last_sc_state != 2) return 0;
    if (last_sc->msgQ && last_sc->msgQ->validCount != 0) return 0; /* its done message not read yet */
    if (gSchedTaskQueue.validCount <= 0) return 0;
    sc = (OSScTask *)gSchedTaskQueue.msg[gSchedTaskQueue.first];
    if (sc == last_sc || sc->list.t.type != M_GFXTASK || !port_gfx_early_ready()) return 0;
    early_sc = sc;
    port_gfx_submit_early(&sc->list, n_frames + 1, sc->framebuffer);
    return 1;
}

void port_gfx_poll(void) {
    void *task;
    long frame;
    unsigned us;
    double cpu;
    if (gPortDrawAsync <= 0 || !port_gfx_take_done(&task, &frame, &us, &cpu)) return;
    gfx_seconds += cpu;
    port_play_gfx_done(task, frame, us);
    if (last_sc && task == &last_sc->list) last_sc_state = 1;
    if (drawn_mq) port_event_add(drawn_when > gPortNow ? drawn_when : gPortNow, PORT_EV_MSG, drawn_mq, drawn_msg, 0, NULL);
}

/* The game's camera reads its depth row (cameraocclusion.c, TARGET_MIYOO): conker_port.c waits for the render
 * thread's copy into it; without the renderer, nothing to wait for. */
__attribute__((weak)) void port_zrow_read(const void *row) { (void)row; }
__attribute__((weak)) void port_ram_image_gpu_only(const void *image) { (void)image; }

void port_gfx_drawn(void) {
    void *task;
    long frame;
    unsigned us;
    double cpu;
    if (gPortDrawAsync <= 0) return;
    port_gfx_sync();
    if (port_gfx_take_done(&task, &frame, &us, &cpu)) gfx_seconds += cpu;
}

void osSpTaskStartGo(OSTask *task) {
    OSMesg msg = NULL, dp_msg = NULL;
    OSMesgQueue *sp_mq = port_event_queue(OS_EVENT_SP, &msg), *dp_mq;
    if (task->t.type == M_GFXTASK) {
        n_frames++;
        port_memdump_frame(n_frames);
        if (gPortDrawAsync < 0) gPortDrawAsync = port_gfx_async ? port_gfx_async() : 0;
        if (gPortDrawAsync > 0) {
            dp_mq = port_event_queue(OS_EVENT_DP, &dp_msg);
            port_gfx_submit(task, n_frames, ((OSScTask *)((char *)task - __builtin_offsetof(OSScTask, list)))->framebuffer);
            port_post_later(sp_mq, msg, 1);
            if (gPortPlay) {
                last_sc = (OSScTask *)((char *)task - __builtin_offsetof(OSScTask, list));
                last_sc_state = 0;
                early_sc = NULL; /* (it was this one, or port_gfx_submit dropped its drawing) */
                drawn_mq = dp_mq;
                drawn_msg = dp_msg;
                drawn_when = gPortNow + 2;
            } else
                port_event_add(gPortNow + 2, PORT_EV_DRAWN, dp_mq, dp_msg, 0, NULL);
            return;
        }
        if (port_gfx_task) {
            double g0 = host_cpu_seconds();
            port_gfx_task(task, n_frames);
            gfx_seconds += host_cpu_seconds() - g0;
        }
        dp_mq = port_event_queue(OS_EVENT_DP, &dp_msg);
        port_post_later(sp_mq, msg, 1);
        port_post_later(dp_mq, dp_msg, 2);
    } else {
        n_audio_tasks++;
        if (task->t.type == M_AUDTASK) port_audio_task(task); /* the HLE writes the samples into the game's RAM */
        port_post_later(sp_mq, msg, 1);
    }
}

/* ------------------------------------------------------------------ time */
static void timer_set(OSTimer *t, OSTime countdown, OSTime interval, OSMesgQueue *mq, OSMesg msg) {
    port_event_cancel(PORT_EV_MSG, t);
    t->interval = interval;
    t->value = countdown;
    t->mq = mq;
    t->msg = msg;
    port_event_add(gPortNow + (countdown ? countdown : interval), PORT_EV_MSG, mq, msg, interval, t);
}
int osSetTimer(OSTimer *t, OSTime countdown, OSTime interval, OSMesgQueue *mq, OSMesg msg) {
    timer_set(t, countdown, interval, mq, msg);
    return 0;
}
int osStopTimer(OSTimer *t) {
    port_event_cancel(PORT_EV_MSG, t);
    return 0;
}

void port_clock_read(void) {
    if (gPortPlay) port_play_sync(); /* play mode: the real clock */
    else gPortNow += CLOCK_STEP;
}
OSTime osGetTime(void) {
    port_clock_read();
    return gPortNow;
}
u32 osGetCount(void) {
    port_clock_read();
    return (u32)gPortNow;
}

/* ------------------------------------------------------------------ small system-library calls */
u64 osClockRate = 62500000;
u32 __osShutdown;

void __osInitialize_common(void) {}
void osInvalDCache(void *p, s32 n) { (void)p; (void)n; }
void osInvalICache(void *p, s32 n) { (void)p; (void)n; }
void osWritebackDCache(void *p, s32 n) { (void)p; (void)n; }
void osWritebackDCacheAll(void) {}
u32 __osDisableInt(void) { return 1; }
void __osRestoreInt(u32 mask) { (void)mask; }
OSIntMask osSetIntMask(OSIntMask mask) { (void)mask; return 0x003FFF01; }
u32 __osGetSR(void) { return 0; }
void __osSetSR(u32 v) { (void)v; }
u32 __osSetFpcCsr(u32 v) {
    static u32 csr = 0x01000800;
    u32 old = csr;
    csr = v;
    return old;
}
void __osSetCompare(u32 v) { (void)v; }
s32 __osProbeTLB(void *va) { (void)va; return -1; }
void osMapTLBRdb(void) {}
void osUnmapTLBAll(void) {}
u32 osVirtualToPhysical(void *addr) {
    u32 a = (u32)addr;
    if (a >= 0x80000000u && a < 0xC0000000u) return a & 0x1FFFFFFF;
    return a; /* not an N64 address: leave it alone (the renderer resolves host pointers itself) */
}

/* ------------------------------------------------------------------ setup and report */
void port_dev_init(void) {
    gPortTimeLoad = (int)host_env_long("PORT_TIME_LOAD", 0);
    eeprom_load();
    start_cpu = host_cpu_seconds();
}

void port_gfx_report(void) __attribute__((weak));
void port_report(void) {
    u32 h = 2166136261u;
    port_gfx_drawn(); /* the render thread idle: its counters, and the RDP's images in RAM before the hash */
    if (port_gfx_report) port_gfx_report();
    port_audio_report();
    if (ai_refused) host_log("[audio] %ld buffers refused: the AI had two queued\n", ai_refused);
    u32 *p;
    eeprom_flush();
    for (p = (u32 *)0x800E9D10; p < (u32 *)0x80400000; p++) h = (h ^ *p) * 16777619u;
    host_log("[port] %ld VIs (%.1f s of game time), %ld graphics tasks, %ld audio tasks, %ld buffers shown, %.2f s CPU\n",
             gPortViCount, gPortViCount / 60.0, n_frames, n_audio_tasks, n_presented, host_cpu_seconds() - start_cpu);
    host_log("[port] heap hash %08X\n", h);
    if (gPortTimeLoad)
        host_log("[load] inflate in all: %u streams, %u KB out, %.2f s CPU\n", gPortInflateStreams, gPortInflateBytes >> 10,
                 gPortInflateSeconds);
    if (gfx_seconds > 0)
        host_log("[port] renderer: %.2f s CPU, %.3f ms per frame\n", gfx_seconds, gfx_seconds * 1000.0 / (n_frames ? n_frames : 1));
}

/* init/Rom/RomDma: Rare's copy through uncached cartridge reads (no DMA) for small reads; the same bytes. */
void rom_copyUncached(u32 romAddr, void *dest, u32 size) { port_rom_copy(dest, romAddr, (size + 1) & ~1u); }
