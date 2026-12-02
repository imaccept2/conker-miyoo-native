/* Play mode: the game on the Miyoo's screen in real time. PORT_PLAY=1 (set by the launcher, never in headless runs).
 *
 * Headless runs keep the virtual clock (os_sched.c): time jumps to the next event and a frame costs no time, which
 * is what makes them repeatable. In play mode the virtual clock follows CLOCK_MONOTONIC instead:
 *   - every scheduling pass (fire_due) and every clock read (osGetTime, osGetCount) brings gPortNow up to real time,
 *     so retraces, timers and the audio interface's events fall due at their real moments, and the game paces itself
 *     from the retraces as on the N64 (20 to 30 frames a second);
 *   - when every game thread waits, the scheduler waits on the real clock for the next event (host_wait_until_ns:
 *     sleeps only while more than 12 ms remain, yields through the rest);
 *   - late retraces are not delivered in a burst: at most one retrace fires between two switches into a game thread
 *     (os_sched.c), so the game's scheduler thread sees each one as its own interrupt and counts it, as the N64 would
 *     when a frame runs long (the game itself treats more than 10 retraces in a frame, 20 in cutscenes, as 2:
 *     scheduler.c); and if the program falls more than PLAY_MAX_LAG behind real time (a stall the N64 never has: the
 *     process stopped, a slow card read), the clock slips: the time beyond that is dropped, not replayed;
 *   - a sleep or stop (Onion's sleep: SIGSTOP, then SIGCONT on wake), seen by host_play.c's watch thread: whatever
 *     lag is left is dropped too, so not even the 20 retraces of the slip come quickly after a wake;
 *   - the in-game menu (MENU alone; port/kit/miyoo_menu.c) runs inside a controller read with the game paused: the
 *     time it is open is taken out of the clock (base_ns moves on by it), so nothing is owed when the game goes on;
 *   - the screen off with the program still running (host_play.c's watch reads the backlight): the same pause until
 *     it is on again (port_play_screen_check).
 * Every graphics task is drawn (port/gfx/conker_port.c), on the render thread beside the game unless PORT_ASYNC_DRAW=0
 * (its DP done message once drawn: os_dev.c; a wait below ends early when it finishes a task), and the picture of the
 * task whose colour image the game passes to osViSwapBuffer goes to the screen (host_play.c: /dev/fb0, or
 * PORT_FB=<file> as a stand-in). The report line's renderer time is then the render thread's, beside the logic.
 * PORT_LOG=<file>: the log (host_play.c); a line every 5 s with frame timings and memory use.
 */
#include "port.h"
#include <PR/sched.h>

int gPortPlay;

#define PLAY_MAX_LAG (20 * PORT_TICKS_PER_VI) /* a third of a second */
#define REPORT_VIS 300                        /* a report line every 5 s */

static unsigned long long base_ns; /* the real time at virtual tick 0 (moves forward when the clock slips) */
static unsigned long long slipped_ns;
static unsigned wakes_seen;

static u64 ns_to_ticks(unsigned long long ns) { return ns * 3 / 64; } /* 46,875,000 ticks a second */
static unsigned long long ticks_to_ns(u64 t) { return t * 64 / 3; }

/* the window of the current report line */
static struct {
    unsigned long long t0, render_ns, idle_ns, swap_ns, slipped_ns, render_max_ns;
    long frames0, vis0, late, unmatched;
} w;

static void *last_fb; /* the colour image of the last graphics task drawn, and its frame */
static long last_frame, shown_frame;
static unsigned last_render_us; /* its drawing time */
static long shown_vi;           /* the retrace of the last swap */

void port_play_init(void) {
    gPortPlay = host_env_long("PORT_PLAY", 0) > 0;
    if (!gPortPlay) return;
    host_play_open(); /* the screen, the quit signals and their watchdog */
    base_ns = host_now_ns() - ticks_to_ns(gPortNow);
    w.t0 = host_now_ns();
    host_log("[play] real time on: retraces at 60 Hz on the monotonic clock, every graphics task drawn\n");
}

static void tick_report(void);
void port_play_close(void) {
    if (!gPortPlay) return;
    tick_report();
    host_screen_close();
}

/* The retraces follow the panel's vsync (host_play.c's tick). The device's kernel
 * cannot wake a thread at a time of our choosing (its timers end on a 10 ms tick), but the vsync's interrupt can, so
 * the clock is kept in step with it: at each vsync seen, base_ns moves by a quarter of the distance between the vsync
 * and the nearest retrace's due time less TICK_LEAD_NS (the retrace falls due just before its vsync, so the thread the
 * vsync wakes finds it due), plus the difference of the two periods, at most TICK_STEP_NS a vsync (1.2% of the game's
 * speed while it catches up, about 0.7 s after a start or a pause; the sound regulates against its device within
 * 1.4%). In step, a picture swapped on a retrace is on the screen a fixed time later. No vsyncs (PORT_VSYNC_WAIT=0, the
 * stand-in screen, a wait that failed): base_ns stays where it is, the retraces as before.
 * The game still gets 60 retraces a second: the panel's 59.67 Hz would run it 0.55% slow, and its sound, which it
 * makes by the retrace, came 0.55% short (device: 175 gaps and 4.8 s of silence in 875 s against 26 and
 * 1.2 s). So what the clock was moved by is added up (tick_owed), and once it is a whole retrace the clock jumps one
 * retrace ahead: the two retraces then due come one after the other at the same vsync (about every 3 s with this
 * panel), the vsyncs stay where the retraces are, and the game's time is real time again. The first of the two is
 * late by design and is not counted as a late retrace (tick_caught). */
#define TICK_LEAD_NS 300000ll
#define TICK_STEP_NS 200000ll
#define TICK_IN_STEP_NS 700000ll /* closer than this: in step (the wait then sleeps for the vsync; host_tick_plan) */
static unsigned long long tick_seen;
static long long tick_owed; /* how far the clock was moved back to follow the vsync, less the retraces caught up */
static int tick_caught;     /* the next retrace is one caught up: late by design */
static struct {
    long n, in_step;
    long long abs_sum, abs_max, moved;
    long caught;
} tk;
static void tick_follow(void) {
    const unsigned long long t = host_tick_last();
    long long e, c, k, p, lim;
    if (t == 0 || t == tick_seen) return;
    p = (long long)host_tick_period();
    k = tick_seen && t > tick_seen ? ((long long)(t - tick_seen) + p / 2) / p : 1; /* vsyncs since the last one seen */
    if (k < 1 || k > 8) k = 1;
    tick_seen = t;
    if (t <= base_ns) return;
    e = (long long)ticks_to_ns(ns_to_ticks(t - base_ns) % PORT_TICKS_PER_VI); /* where the vsync fell in the retrace's period */
    if (e > (long long)ticks_to_ns(PORT_TICKS_PER_VI) / 2) e -= (long long)ticks_to_ns(PORT_TICKS_PER_VI);
    e -= TICK_LEAD_NS; /* 0: the retrace falls due TICK_LEAD_NS before its vsync; more: the vsync comes later than that */
    c = e / 4 + k * (p - (long long)ticks_to_ns(PORT_TICKS_PER_VI));
    lim = k * TICK_STEP_NS;
    if (c > lim) c = lim;
    if (c < -lim) c = -lim;
    base_ns += (unsigned long long)c;
    tick_owed += c;
    if (tick_owed >= (long long)ticks_to_ns(PORT_TICKS_PER_VI)) { /* a whole retrace behind 60 Hz: one more now */
        base_ns -= ticks_to_ns(PORT_TICKS_PER_VI);
        tick_owed -= (long long)ticks_to_ns(PORT_TICKS_PER_VI);
        tick_caught = 1;
        tk.caught++;
    } else if (tick_owed <= -(long long)ticks_to_ns(PORT_TICKS_PER_VI)) { /* a panel faster than 60 Hz: one vsync without a retrace */
        base_ns += ticks_to_ns(PORT_TICKS_PER_VI);
        tick_owed += (long long)ticks_to_ns(PORT_TICKS_PER_VI);
        tk.caught--;
    }
    if (e < 0) e = -e;
    tk.n++;
    tk.moved += c;
    if (e < TICK_IN_STEP_NS) {
        tk.in_step++;
        tk.abs_sum += e;
        if (e > tk.abs_max) tk.abs_max = e;
    }
}

static void tick_report(void) {
    if (tk.n)
        host_log("[play] the retraces followed the vsync: %ld vsyncs used, %ld of them in step (%.1f%%; there the retrace's "
                 "due time was %.0f us from its place, mean, %.0f at most); the clock moved %.1f ms in all against the "
                 "monotonic one\n", tk.n, tk.in_step, 100.0 * tk.in_step / tk.n, tk.in_step ? tk.abs_sum / 1e3 / tk.in_step : 0.0,
                 tk.abs_max / 1e3, tk.moved / 1e6);
    if (tk.caught)
        host_log("[play] the retraces stayed at 60 a second: %ld caught up, two at one vsync (less than 0: vsyncs without "
                 "a retrace)\n", tk.caught);
}

/* Virtual time up to real time (fire_due and clock reads). */
void port_play_sync(void) {
    long long ahead;
    u64 real;
    if (host_play_quit()) port_stop(); /* SIGTERM or SIGINT: the scheduler loop ends, the save is written */
    tick_follow();
    ahead = (long long)(host_now_ns() - base_ns);
    if (ahead < 0) return;
    real = ns_to_ticks((unsigned long long)ahead);
    if (host_play_wakes() != wakes_seen) { /* a sleep or stop: no lag at all is kept */
        wakes_seen = host_play_wakes();
        if (real > gPortNow) {
            u64 extra = real - gPortNow;
            base_ns += ticks_to_ns(extra);
            slipped_ns += ticks_to_ns(extra);
            host_log("[play] after the wake: %.0f ms of lag dropped, the game goes on from where it stopped\n",
                     ticks_to_ns(extra) / 1e6);
            real = gPortNow;
        }
    }
    if (real > gPortNow + PLAY_MAX_LAG) { /* a stall: slip the clock */
        u64 extra = real - gPortNow - PLAY_MAX_LAG;
        base_ns += ticks_to_ns(extra);
        slipped_ns += ticks_to_ns(extra);
        real = gPortNow + PLAY_MAX_LAG;
    }
    if (real > gPortNow) gPortNow = real;
}

/* MENU pressed and released alone (input_play.c, inside a controller read): the kit's menu over the paused game.
 * The game's threads do not run meanwhile (they are coroutines of this one); the sound writer stops at silence and
 * fades in again after (port_audio.c); the time the menu was open is taken out of the virtual clock. Works without
 * play mode too (PORT_EVDEV tests): the menu then only reads keys, and the virtual clock does not move at all. */
void port_audio_pause(int on); /* port/audio/port_audio.c */
void port_play_menu(long frame) {
    const unsigned long long t0 = host_now_ns();
    unsigned long long d;
    int exiting;
    port_audio_pause(1);
    exiting = miyoo_menu_run(frame);
    if (!exiting) port_audio_pause(0); /* EXIT GAME: silent through the exit, as the kit does */
    d = host_now_ns() - t0;
    if (gPortPlay) {
        base_ns += d;
        w.t0 += d;
    }
    host_log("[play] menu open %.1f s at frame %ld%s\n", d / 1e9, frame, gPortPlay ? ", taken out of the game's clock" : "");
}

/* The screen off while the program runs (the first play on the Miyoo: keymon's standby with /tmp/stay_awake darkens
 * the screen but sends no SIGSTOP, so the game ran on at the powersave clock): held here, inside the controller read
 * as the menu is, until the screen is on again. The game's threads stand still, nothing is drawn, the sound writer
 * steps down to silence (and fades in after), keys pressed meanwhile stay hidden from the game until let go, and
 * the time is taken out of the clock. A quit signal ends the wait (the game loop then saves and exits, silent). When
 * the OS stops the program instead (Onion's standby without stay_awake), the watch's wake detection does the rest;
 * if the screen is still off once it runs again, this holds it until the screen is on. */
void port_play_screen_check(long frame) {
    unsigned long long t0, d;
    int quitting;
    if (!gPortPlay || !host_play_screen_off()) return;
    t0 = host_now_ns();
    host_log("[play] screen off: paused at frame %ld\n", frame);
    port_audio_pause(1);
    host_keys_menu_mode(1);
    while (host_play_screen_off() && !host_play_quit() && !host_keys_quit_signal()) {
        host_sleep_ms(100);
        while (host_keys_menu_next(frame)) {
        }
    }
    host_keys_menu_mode(0);
    quitting = host_play_quit() || host_keys_quit_signal();
    if (!quitting) port_audio_pause(0);
    d = host_now_ns() - t0;
    base_ns += d;
    w.t0 += d;
    if (quitting) host_log("[play] screen off %.1f s, then a quit signal: the game ends\n", d / 1e9);
    else host_log("[play] screen on after %.1f s: resumed, taken out of the game's clock\n", d / 1e9);
}

/* Every thread waits: wait on the real clock for the next event, due at virtual time `when`. With the render thread
 * (PORT_ASYNC_DRAW) the wait ends early when it has drawn a task (1: the scheduler then sends its DP done). */
int port_gfx_wait_until_ns(unsigned long long deadline); /* port/gfx/conker_port.c */
int port_play_wait(u64 when) {
    unsigned long long t0 = host_now_ns();
    int early = 0;
    if (gPortDrawAsync > 0) early = port_gfx_wait_until_ns(base_ns + ticks_to_ns(when));
    else host_wait_until_ns(base_ns + ticks_to_ns(when));
    w.idle_ns += host_now_ns() - t0;
    return early;
}

/* A graphics task was drawn (conker_port.c; with the render thread, os_dev.c's port_gfx_poll on the game thread):
 * remember which colour image it was for (OSScTask.framebuffer; the game's scheduler passes &task->list to
 * osSpTaskStartGo). */
void port_play_gfx_done(void *task, long frame, unsigned render_us) {
    OSScTask *sc = (OSScTask *)((char *)task - __builtin_offsetof(OSScTask, list));
    unsigned long long ns = (unsigned long long)render_us * 1000;
    last_fb = sc->framebuffer;
    last_frame = frame;
    last_render_us = render_us;
    w.render_ns += ns;
    if (ns > w.render_max_ns) w.render_max_ns = ns;
}

/* osViSwapBuffer (os_dev.c): the picture of the task that drew this image goes to the screen. The game swaps a
 * task's image before the next task starts (scheduler.c's state machine), so the renderer still holds it. */
void port_gfx_present(long frame); /* conker_port.c */
void port_play_swap(void *fb) {
    unsigned long long t0;
    if (fb != last_fb || last_frame <= shown_frame) {
        w.unmatched++; /* an image no task drew (the boot screen), or the same one again */
        return;
    }
    t0 = host_now_ns();
    port_gfx_present(last_frame);
    shown_frame = last_frame;
    host_play_frame((unsigned)(gPortViCount - shown_vi), last_render_us); /* for the CPU clock's auto (host_play.c) */
    shown_vi = gPortViCount;
    w.swap_ns += host_now_ns() - t0;
}

/* Each retrace (os_dev.c): lateness and, every 5 s, the report line. */
long port_frame_count(void);
void port_play_vi(void) {
    unsigned long long now = host_now_ns(), wall;
    long frames, vis;
    double nf, logic;
    unsigned shown, replaced, rss, hwm;
    double blit_ms, flip_ms;
    long long late = (long long)ns_to_ticks(now - base_ns) - (long long)((u64)gPortViCount * PORT_TICKS_PER_VI);
    if (late > (long long)PORT_TICKS_PER_VI) {
        if (tick_caught) tick_caught = 0; /* the retrace caught up to stay at 60 a second (tick_follow) */
        else w.late++;
    }
    if (gPortViCount % REPORT_VIS != 0) return;
    wall = now - w.t0;
    frames = port_frame_count() - w.frames0;
    vis = gPortViCount - w.vis0;
    nf = frames > 0 ? (double)frames : 1.0;
    /* the game thread's own time; with the render thread the drawing runs beside it (renderer: that thread's time) */
    logic = ((double)wall - (gPortDrawAsync > 0 ? 0 : w.render_ns) - w.idle_ns - w.swap_ns) / 1e6 / nf;
    host_screen_stats(&shown, &replaced, &blit_ms, &flip_ms);
    host_mem_kb(&rss, &hwm);
    host_log("[play] %.0f s, frame %ld: %ld frames %.1f fps, %ld VIs (%ld late); ms a frame: logic %.1f, renderer %.1f (max %.1f), "
             "present %.2f + blit %.2f, idle %.1f; flip wait %.1f ms; %u shown, %u replaced, %ld swaps not drawn; "
             "slipped %.0f ms; VmRSS %u kB, VmHWM %u kB\n",
             (double)gPortNow / PORT_TICKS_PER_SEC, port_frame_count(), frames, frames * 1e9 / (double)(wall ? wall : 1), vis, w.late, logic,
             w.render_ns / 1e6 / nf, w.render_max_ns / 1e6, w.swap_ns / 1e6 / nf, blit_ms, w.idle_ns / 1e6 / nf, flip_ms,
             shown, replaced, w.unmatched, (slipped_ns - w.slipped_ns) / 1e6, rss, hwm);
    w.t0 = now;
    w.render_ns = w.idle_ns = w.swap_ns = w.render_max_ns = 0;
    w.slipped_ns = slipped_ns;
    w.frames0 = port_frame_count();
    w.vis0 = gPortViCount;
    w.late = w.unmatched = 0;
}
