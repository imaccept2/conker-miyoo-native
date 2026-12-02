/* The sound: the game's audio tasks, run by mupen64plus-rsp-hle (port/audio/rsp_hle, GPL-2: its LICENSES), and
 * where the finished samples go. Host side (glibc); port/platform/os_dev.c calls it (port_audio.h).
 *
 * The audio microcode. Each frame the audio thread builds a command list and sends it as an M_AUDTASK with Rare's
 * "naudio" microcode, Conker's own variant, which the HLE knows (ucode data word 0x10 = 0x1AB0140C,
 * alist_process_naudio_cbfd). The MP3 speech is half CPU, half RSP: the game's decoder (game/Audio/Mp3Decoder,
 * its hand-written parts in port/hasm/mp3.c) does the Huffman decoding and the IMDCTs on the CPU; the command list
 * then has the RSP's MP3 command (0x07, mp3_task: the polyphase synthesis into 16-bit samples) run on them.
 *
 * Memory. The HLE reads and writes the game's RAM at 0x80000000 + physical address (osVirtualToPhysical). It is
 * built with PORT_NATURAL_ORDER: no address swizzle, as on a big-endian host, because the port's memory holds
 * bytes in N64 order (sample data, read as the ROM has it) and halfwords and words in host order at their own
 * addresses (the command list, ADPCM books and loop states, which port/platform/conv_audio.c converts, the MP3
 * decoder's output). A finished buffer is then stereo 16-bit, left first, in host order: what a WAV file and
 * /dev/dsp take, without conversion. The reference runtime keeps N64 words in host order and reads the same values.
 *
 * Headless runs: PORT_AUDIO_OUT=<file> writes every buffer the AI accepted to a WAV file (the rate from
 * osAiSetFrequency), as the reference runtime's RT_WAV does; the AI stays on the platform's virtual clock.
 *
 * Play mode (PORT_PLAY=1): the buffers the AI accepts are copied into a ring; a writer thread hands them to
 * /dev/dsp (OSS: stereo, signed 16-bit, the game's rate, 22,050 Hz for the game's 22,0xx as the reference does;
 * 4 fragments of 256 frames). The write blocks at the device's pace, so what the writer has taken from the ring
 * is what the device has used, give or take its 1,024-frame buffer; os_dev.c's AI follows that count (a buffer
 * is "playing" until the writer has taken all of it), so the game's audio manager regulates itself against the
 * device's clock (its short frames when the AI runs ahead) and drift between the device's clock and the frame
 * clock cannot accumulate. When the ring runs dry and the device is about to be empty, the writer writes silence
 * (an underrun is a gap, never a stall); the game's thread never waits for the writer. Without /dev/dsp (qemu)
 * play mode runs silent on the virtual clock. PORT_DSP=<file> stands in for the device: a regular file is written
 * at the device's pace by a clock model of a 1,024-frame device buffer (an underrun's gap goes in as silence, so
 * the file is what one would hear); a character device is used as /dev/dsp.
 * PORT_DSP=<FIFO> (the Miyoo's launcher): the stream goes to port/miyoo/conker-audio.c, a dynamically linked helper
 * that the launcher starts with libpadsp.so preloaded (the audioserver's OSS shim; this program is static, so the
 * preload cannot reach it). The FIFO is opened without waiting: no helper reading it, silent play. The writer sends
 * a header (rate, channels, bits), then exactly the AI's samples (the helper writes the underrun silence, next to the
 * device). The device's count comes back in <FIFO>.state, the frames of the stream the audioserver has read: the
 * writer keeps what it sent minus that count at the helper's HS_DEPTH (its 40 ms cushion plus the chunk in the
 * server's pipe and a block in the FIFO), else at DEV_FRAMES, as with /dev/dsp itself; it waits on the count as a
 * futex the helper wakes (the Mini's timers round every sleep up to 10 ms). In play mode it runs at SCHED_FIFO (it
 * only ever blocks), as the helper's threads do. Without that file, or if its count
 * stops for 0.5 s, the clock model paces the writer (and the helper's count paces it again once it moves). A helper
 * that is gone (EPIPE) or takes nothing for 1 s costs sound, never a stall: the writer goes on at the clock model's
 * pace and drops the samples. Those timeouts count only time the program runs: Onion's sleep stops the game and the
 * helper (SIGSTOP) and continues both (SIGCONT), and a loop that comes back more than 250 ms after its last turn
 * (it never waits longer than 20 ms) was stopped: its timeout starts again.
 * The in-game menu (port_audio_pause): the sound stops at silence and starts again with a fade (the kit's declick).
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/soundcard.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include "host.h"
#include "port_audio.h"
#include "rsp_hle/hle.h"
#include "rsp_hle/hle_external.h"
#include "rsp_hle/hle_internal.h"
#include "rsp_hle/ucodes.h"

/* ------------------------------------------------------------------ the HLE */
static struct hle_t hle;
static unsigned char dmem[0x1000], imem[0x1000];
static unsigned int regs[20];
static int hle_state; /* 0 not started, 1 Conker's microcode, -1 not recognised: tasks skipped */
static int warned;
static unsigned long n_tasks;
static double task_seconds;   /* process CPU (every thread) while a task ran: what the [audio] line has always shown */
static double thread_seconds; /* the game thread's own CPU in the HLE alone (the other threads' left out) */

void HleVerboseMessage(void *u, const char *m, ...) { (void)u; (void)m; }
void HleInfoMessage(void *u, const char *m, ...) { (void)u; (void)m; }
static void say(const char *kind, const char *m, va_list ap) {
    char line[256];
    if (warned++ > 20) return;
    vsnprintf(line, sizeof line, m, ap);
    host_log("[audio] %s: %s\n", kind, line);
}
void HleErrorMessage(void *u, const char *m, ...) { va_list ap; (void)u; va_start(ap, m); say("error", m, ap); va_end(ap); }
void HleWarnMessage(void *u, const char *m, ...) { va_list ap; (void)u; va_start(ap, m); say("warning", m, ap); va_end(ap); }
void HleCheckInterrupts(void *u) { (void)u; }
void HleProcessDlistList(void *u) { (void)u; }
void HleProcessAlistList(void *u) { (void)u; }
void HleProcessRdpList(void *u) { (void)u; }
void HleShowCFB(void *u) { (void)u; }
int HleForwardTask(void *u) { (void)u; return 0; }

/* PORT_AUDIO_HASH=1 (a check that a change to the HLE keeps its output bit-identical): one 64-bit hash of every
 * buffer the AI accepted (the PCM), one of the HLE's buffers and state after each task (what it left there), printed
 * at exit. PORT_AUDIO_PROF=1: the wall time each command took, in total and per task, printed at exit. */
static int hash_on;
static uint64_t hash_pcm = 1469598103934665603ull, hash_dmem = 1469598103934665603ull;
static unsigned long hash_pcm_bytes;
static void hash_words(uint64_t *h, const void *p, unsigned bytes) {
    const uint32_t *w = (const uint32_t *)p;
    uint64_t v = *h;
    unsigned i;
    for (i = 0; i < bytes / 4; i++) v = (v ^ w[i]) * 1099511628211ull;
    for (i = bytes & ~3u; i < bytes; i++) v = (v ^ ((const uint8_t *)p)[i]) * 1099511628211ull;
    *h = v;
}
static double prof_sec[16];
double *alist_prof;
unsigned long alist_prof_n[16];
double alist_prof_clock(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static const uint32_t *ram_word(uint32_t addr) { return (const uint32_t *)(uintptr_t)(0x80000000u | (addr & 0xFFFFFCu)); }
static uint32_t swap32(uint32_t v) { return (v >> 24) | ((v >> 8) & 0xFF00u) | ((v << 8) & 0xFF0000u) | (v << 24); }

/* The task's microcode must be Conker's naudio variant (hle.c's detection: the data's word 0x10, here in either
 * byte order, since the microcode data is ROM bytes; the HLE would read it as a host-order word). */
static void hle_start(void) {
    uint32_t ud = *(const uint32_t *)(dmem + 0xFD8), w10 = ram_word(ud + 0x10)[0];
    hle_init(&hle, (unsigned char *)(uintptr_t)0x80000000u, dmem, imem, &regs[0], &regs[1], &regs[2], &regs[3],
             &regs[4], &regs[5], &regs[6], &regs[7], &regs[8], &regs[9], &regs[10], &regs[11], &regs[12], &regs[13],
             &regs[14], &regs[15], &regs[16], &regs[17], NULL);
    if (w10 == 0x1AB0140Cu || swap32(w10) == 0x1AB0140Cu) {
        hle_state = 1;
        host_log("[audio] audio microcode: naudio, Conker's variant (data at %08X)\n", ud);
    } else {
        hle_state = -1;
        host_log("[audio] audio microcode not recognised (data at %08X, word 0x10 %08X): audio tasks skipped\n", ud, w10);
    }
}

/* PORT_AUDIO_TRACE=1: a line every 30 tasks: list length and the commands; also commands whose RAM address is
 * not an N64 physical address (a host pointer would reach the wrong memory). */
static void trace_list(void) {
    static int on = -1;
    static unsigned n, bytes, ops[16], bad;
    const uint32_t list = *(const uint32_t *)(dmem + 0xFF0), size = *(const uint32_t *)(dmem + 0xFF4);
    const uint32_t *w = ram_word(list);
    uint32_t o;
    if (on < 0) on = host_env_long("PORT_AUDIO_TRACE", 0) != 0;
    for (o = 0; o + 8 <= size && o < 0x8000; o += 8, w += 2) {
        unsigned op = (w[0] >> 24) & 15;
        if ((op == 4 || op == 6 || op == 11 || op == 15) && (w[1] >> 24) != 0 && bad++ < 10)
            host_log("[audio] task %lu: command %08X %08X: not an N64 address\n", n_tasks, w[0], w[1]);
        ops[op]++;
    }
    if (!on) return;
    bytes += size;
    if (++n % 30 == 0) {
        char line[256];
        int len = 0, i;
        for (i = 0; i < 16; i++)
            if (ops[i]) len += snprintf(line + len, sizeof line - len, " %02X:%u", i, ops[i] / 30);
        host_log("[audio] task %u: %u bytes a list; commands:%s\n", n, bytes / 30, len ? line : "");
        bytes = 0;
        memset(ops, 0, sizeof ops);
    }
}

/* PORT_BENCH=1 (tools/miyoo/bench.sh; report only): every 300 graphics frames one line with the wall time a frame
 * took, the audio HLE's wall and CPU time a frame, the process's CPU a frame (all threads) and the boot clock (the
 * clock of /proc/uptime, which the device-side sampler logs), so per-scene numbers can be cut from a run. */
static int bench_on;
static double bench_clock(clockid_t c) {
    struct timespec ts;
    clock_gettime(c, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}
static void bench_window(double hle_wall, double hle_cpu) {
    extern long port_frame_count(void); /* os_dev.c: graphics tasks started */
    static long from = -1;
    static double w0, c0, wall_sum, cpu_sum;
    static unsigned tasks;
    const long f = port_frame_count();
    if (from < 0) { from = f; w0 = bench_clock(CLOCK_MONOTONIC); c0 = host_cpu_seconds(); return; }
    wall_sum += hle_wall; cpu_sum += hle_cpu; tasks++;
    if (f / 300 == from / 300 || f <= from) return;
    const double w = bench_clock(CLOCK_MONOTONIC), c = host_cpu_seconds(), n = (double)(f - from);
    host_log("[bench] frames %ld-%ld: %.2f ms a frame (wall), audio HLE %.2f ms a frame (wall; %u tasks, CPU %.2f), "
             "process CPU %.2f ms a frame; boot clock %.2f s\n", from, f, (w - w0) * 1000.0 / n, wall_sum * 1000.0 / n,
             tasks, cpu_sum * 1000.0 / n, (c - c0) * 1000.0 / n, bench_clock(CLOCK_BOOTTIME));
    from = f; w0 = w; c0 = c; wall_sum = cpu_sum = 0; tasks = 0;
}

void port_audio_task(const void *task) {
    static int off = -1;
    double t0 = host_cpu_seconds();
    if (off < 0) {
        off = host_env_long("PORT_NO_AUDIO", 0) != 0; /* test only: the tasks skipped, as before the HLE */
        bench_on = host_env_long("PORT_BENCH", 0) != 0;
        hash_on = host_env_long("PORT_AUDIO_HASH", 0) != 0;
        if (host_env_long("PORT_AUDIO_PROF", 0)) alist_prof = prof_sec;
    }
    if (off) return;
    const double tw = bench_on ? bench_clock(CLOCK_MONOTONIC) : 0;
    /* the boot microcode copies the task header to the end of the RSP's data memory: the HLE reads it there */
    memcpy(dmem + 0xFC0, task, 0x40);
    if (hle_state == 0) hle_start();
    if (hle_state < 0) return;
    trace_list();
    const double th = bench_clock(CLOCK_THREAD_CPUTIME_ID);
    alist_process_naudio_cbfd(&hle);
    thread_seconds += bench_clock(CLOCK_THREAD_CPUTIME_ID) - th;
    if (hash_on) { /* the HLE's own memories: the audio list's buffer, the MP3 buffer, the list's state */
        hash_words(&hash_dmem, hle.alist_buffer, sizeof hle.alist_buffer);
        hash_words(&hash_dmem, hle.mp3_buffer, sizeof hle.mp3_buffer);
        hash_words(&hash_dmem, &hle.alist_naudio, sizeof hle.alist_naudio);
    }
    n_tasks++;
    task_seconds += host_cpu_seconds() - t0;
    if (bench_on) bench_window(bench_clock(CLOCK_MONOTONIC) - tw, host_cpu_seconds() - t0);
}

/* ------------------------------------------------------------------ the WAV file (PORT_AUDIO_OUT) */
static FILE *wav;
static uint32_t wav_bytes, wav_rate, n_buffers;

static void wav_header(void) {
    uint8_t h[44];
    const uint32_t riff = 36 + wav_bytes, fmt = 16, byte_rate = wav_rate * 4;
    const uint16_t pcm = 1, ch = 2, align = 4, bits = 16;
    memcpy(h, "RIFF", 4); memcpy(h + 4, &riff, 4); memcpy(h + 8, "WAVEfmt ", 8); memcpy(h + 16, &fmt, 4);
    memcpy(h + 20, &pcm, 2); memcpy(h + 22, &ch, 2); memcpy(h + 24, &wav_rate, 4); memcpy(h + 28, &byte_rate, 4);
    memcpy(h + 32, &align, 2); memcpy(h + 34, &bits, 2); memcpy(h + 36, "data", 4); memcpy(h + 40, &wav_bytes, 4);
    fseek(wav, 0, SEEK_SET);
    fwrite(h, 1, sizeof h, wav);
    fseek(wav, 0, SEEK_END);
}

/* ------------------------------------------------------------------ play mode */
#define RING_FRAMES 8192  /* the AI's two buffers at most (about 400 frames each), with room to spare */
#define BLOCK 256         /* frames a write: one OSS fragment */
#define DEV_FRAMES 1024   /* the device's buffer: 4 fragments */
static int16_t ring[RING_FRAMES * 2];
static uint32_t ring_head, ring_tail; /* frames put in / taken out, free-running */
static pthread_mutex_t ring_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t ring_put = PTHREAD_COND_INITIALIZER, ring_took = PTHREAD_COND_INITIALIZER;
static pthread_t writer;
static int live, dev_fd = -1, dev_sim, dev_rate, test_pace;
static unsigned long underruns, overruns, silence_frames, written_frames;
static double model_t0;  /* clock model of the device: it has played model_p0 frames at model_t0 */
static uint64_t model_p0, model_written;
/* the in-game menu: paused; the ramp to silence written; frames of fade-in still to go; the last frame written */
#define RAMP_FRAMES 66     /* 3 ms at 22,050 Hz (HHD_OUT_MS) */
#define FADE_IN_FRAMES 220 /* 10 ms (HHD_IN_MS) */
#define STOPPED_S 0.25     /* a loop turn this late: the program was stopped (a sleep) */
static volatile int paused;
static int ramped, fade_left;
static int16_t last_l, last_r;
static volatile uint32_t *helper_map; /* the helper's state words, also while the clock model paces (helper NULL) */
static uint32_t helper_dropped_at;    /* its count when it was set aside */
static unsigned long stops_seen;
/* The sound's lead over the AI (the helper): from the moment the writer takes a block (the AI has played it) to the
 * moment the server reads it, measured at each block sent: the wait for room plus what is ahead of it. */
static double take_t, lead_sum, lead_max;
static unsigned long lead_n;
static int futex_bad;
/* The FIFO to port/miyoo/conker-audio.c (its header and state words; the helper has the same numbers). */
#ifndef F_SETPIPE_SZ
#define F_SETPIPE_SZ 1031
#endif
#define HELPER_HDR_MAGIC 0x55414B43u   /* "CKAU" */
#define HELPER_STATE_MAGIC 0x53414B43u /* "CKAS" */
enum { HS_MAGIC, HS_PLAYED, HS_RECEIVED, HS_RATE, HS_SOURCE, HS_UNDERRUNS, HS_SILENCE, HS_BEAT, HS_DEPTH, HS_WORDS = 16 };
static int dev_fifo;              /* PORT_DSP names a FIFO: the helper reads it */
static volatile uint32_t *helper; /* its state, <FIFO>.state; NULL: the clock model paces the writer */
static unsigned long fifo_dropped;

static double now_seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}
/* Frames the device holds and has not played yet: OSS's own count, else the clock model (which stops the device
 * when it has played everything: an underrun; for the file stand-in the gap goes into the file as silence). */
static uint32_t model_fill(double now) {
    uint64_t played = model_p0 + (uint64_t)((now - model_t0) * dev_rate);
    if (played > model_written) {
        if (dev_sim && model_written) { /* the device played silence meanwhile: the file gets it */
            static int16_t zero[2 * BLOCK];
            uint64_t gap = played - model_written;
            silence_frames += gap;
            model_written = played;
            while (gap) {
                uint32_t k = gap > BLOCK ? BLOCK : (uint32_t)gap;
                if (write(dev_fd, zero, k * 4) < 0) break;
                gap -= k;
            }
        }
        model_p0 = model_written; /* the device stopped when it ran out */
        model_t0 = now;
        return 0;
    }
    return (uint32_t)(model_written - played);
}
static uint32_t dev_fill(void) {
    int bytes;
    if (helper) { /* what we sent minus what the helper says the device has played */
        int32_t f = (int32_t)((uint32_t)model_written - __atomic_load_n(&helper[HS_PLAYED], __ATOMIC_ACQUIRE));
        return f > 0 ? (uint32_t)f : 0;
    }
    if (!dev_sim && !dev_fifo && ioctl(dev_fd, SNDCTL_DSP_GETODELAY, &bytes) == 0) return (uint32_t)bytes / 4;
    return model_fill(now_seconds());
}
/* One block into the FIFO (at most PIPE_BUF bytes: written whole or not at all). */
static void fifo_write(const void *p, uint32_t bytes) {
    double t0 = now_seconds(), prev = t0;
    while (dev_fd >= 0) {
        ssize_t r = write(dev_fd, p, bytes);
        if (r == (ssize_t)bytes) return;
        if (r < 0 && errno == EINTR) continue;
        if (r < 0 && errno == EAGAIN) {
            struct pollfd pf = {dev_fd, POLLOUT, 0};
            const double now = now_seconds();
            if (now - prev > STOPPED_S) t0 = now; /* stopped meanwhile (a sleep): the second starts again */
            prev = now;
            if (now - t0 < 1.0) {
                poll(&pf, 1, 20);
                continue;
            }
            if (!fifo_dropped++) host_log("[audio] play mode: the helper took nothing for 1 s: samples dropped\n");
            return;
        }
        host_log("[audio] play mode: the helper closed the FIFO (%s): silent from here\n", r < 0 ? strerror(errno) : "short write");
        close(dev_fd);
        dev_fd = -1;
        helper = NULL;
        model_p0 = model_written;
        model_t0 = now_seconds();
    }
}
static void dev_write(const int16_t *s, uint32_t frames) {
    if (dev_sim || dev_fifo) { /* wait as a device whose buffer is full would: the helper's count, or the model */
        double t0 = now_seconds(), prev = t0;
        for (;;) {
            double now = now_seconds();
            const uint32_t seen = helper ? __atomic_load_n(&helper[HS_PLAYED], __ATOMIC_ACQUIRE) : 0;
            uint32_t fill = helper ? dev_fill() : model_fill(now);
            /* the helper's own target (its cushion plus the chunk in the server's pipe), else one device buffer */
            uint32_t depth = helper ? __atomic_load_n(&helper[HS_DEPTH], __ATOMIC_ACQUIRE) : 0;
            struct timespec ts;
            double wait;
            if (depth < BLOCK || depth > RING_FRAMES) depth = DEV_FRAMES;
            if (fill + frames <= depth) {
                if (helper && take_t > 0 && now - take_t < STOPPED_S) { /* ahead of it: what the server has not read */
                    const double lead = now - take_t + (double)fill / dev_rate;
                    lead_sum += lead;
                    lead_n++;
                    if (lead > lead_max) lead_max = lead;
                }
                break;
            }
            if (now - prev > STOPPED_S) { /* stopped meanwhile (a sleep): the helper was too; wait for it afresh */
                if (!stops_seen++) host_log("[audio] play mode: the writer was stopped for %.1f s (a sleep): goes on\n", now - prev);
                t0 = now;
            }
            prev = now;
            if (helper && now - t0 > 0.5) {
                host_log("[audio] play mode: the helper's count stood still for 0.5 s: the clock model from here\n");
                helper_dropped_at = helper[HS_PLAYED];
                helper = NULL;
                model_p0 = model_written;
                model_t0 = now;
                break;
            }
            if (helper && !futex_bad) { /* the helper wakes this the moment its count moves (a futex on the shared word) */
                struct timespec to = {0, 20000000};
                if (syscall(SYS_futex, (uint32_t *)&helper[HS_PLAYED], 0 /* FUTEX_WAIT, shared */, seen, &to, NULL, 0) != 0 &&
                    errno != EAGAIN && errno != ETIMEDOUT && errno != EINTR) {
                    host_log("[audio] play mode: futex wait refused (%s): the count is read every 2 ms\n", strerror(errno));
                    futex_bad = 1; /* never a busy loop at real-time priority */
                }
                continue;
            }
            wait = (double)(fill + frames - depth) / dev_rate;
            if (helper && wait > 0.002) wait = 0.002; /* read the count again soon */
            ts.tv_sec = (time_t)wait;
            ts.tv_nsec = (long)((wait - ts.tv_sec) * 1e9) + 100000;
            nanosleep(&ts, NULL);
        }
    } else if (model_written == model_p0) {
        model_t0 = now_seconds(); /* the model restarts with the device */
    }
    if (dev_fifo) {
        fifo_write(s, frames * 4);
    } else if (write(dev_fd, s, frames * 4) < 0) {
        struct timespec ts = {0, 5000000};
        nanosleep(&ts, NULL);
    }
    model_written += frames;
    written_frames += frames;
}

static void *writer_main(void *arg) {
    static int16_t block[2 * BLOCK];
    int starved = 0;
    sigset_t pipe_sig;
    (void)arg;
    host_fpu_check("audio"); /* flush-to-zero, as in every thread (port/platform/host_fpu.c) */
    if (!dev_sim) { /* the renderer keeps both cores busy: this thread only ever blocks, so real-time is safe */
        struct sched_param sp = {18};
        const int r = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
        if (r == 0) host_log("[audio] play mode: the writer thread runs at SCHED_FIFO 18\n");
        else if (setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), -10) == 0)
            host_log("[audio] play mode: the writer thread at nice -10 (SCHED_FIFO: %s)\n", strerror(r));
        else host_log("[audio] play mode: the writer thread at normal priority (SCHED_FIFO: %s)\n", strerror(r));
    }
    sigemptyset(&pipe_sig); /* a helper that is gone: EPIPE from write, not the signal */
    sigaddset(&pipe_sig, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &pipe_sig, NULL);
    if (dev_fifo) {
        const uint32_t h[4] = {HELPER_HDR_MAGIC, (uint32_t)dev_rate, 2, 16};
        fifo_write(h, sizeof h);
    }
    for (;;) {
        uint32_t n, i;
        pthread_mutex_lock(&ring_lock);
        if (ring_head == ring_tail) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += 2000000;
            if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
            pthread_cond_timedwait(&ring_put, &ring_lock, &ts);
        }
        n = ring_head - ring_tail;
        if (n > BLOCK) n = BLOCK;
        for (i = 0; i < n; i++) {
            uint32_t k = (ring_tail + i) % RING_FRAMES;
            block[2 * i] = ring[2 * k];
            block[2 * i + 1] = ring[2 * k + 1];
        }
        ring_tail += n;
        if (n) pthread_cond_broadcast(&ring_took);
        pthread_mutex_unlock(&ring_lock);
        if (n) take_t = now_seconds(); /* the AI has played these frames: the sound's lead starts */
        if (helper_map && !helper && dev_fd >= 0 && helper_map[HS_PLAYED] != helper_dropped_at) {
            helper = helper_map; /* the helper's count moves again (it was stopped longer than the program) */
            host_log("[audio] play mode: the helper's count moves again: paced by it\n");
        }
        if (n) {
            starved = 0;
            ramped = 0;
            for (i = 0; fade_left > 0 && i < n; i++, fade_left--) { /* after the menu: up from silence */
                const int32_t g = (FADE_IN_FRAMES - fade_left) * 32768 / FADE_IN_FRAMES;
                block[2 * i] = (int16_t)(block[2 * i] * g / 32768);
                block[2 * i + 1] = (int16_t)(block[2 * i + 1] * g / 32768);
            }
            last_l = block[2 * n - 2];
            last_r = block[2 * n - 1];
            dev_write(block, n);
        } else if (paused && !ramped) { /* the menu: the ring played out, down to silence from the last frame */
            for (i = 0; i < RAMP_FRAMES; i++) {
                const int32_t g = (RAMP_FRAMES - 1 - (int32_t)i) * 32768 / RAMP_FRAMES;
                block[2 * i] = (int16_t)(last_l * g / 32768);
                block[2 * i + 1] = (int16_t)(last_r * g / 32768);
            }
            last_l = last_r = 0;
            ramped = 1;
            fade_left = FADE_IN_FRAMES;
            dev_write(block, RAMP_FRAMES);
        } else if (!dev_fifo && dev_fill() < BLOCK / 2) { /* the game is late and the device about to run dry: silence */
            if (!starved && !paused) underruns++;
            starved = 1;
            memset(block, 0, sizeof block);
            dev_write(block, BLOCK / 4);
            silence_frames += BLOCK / 4;
        }
    }
    return NULL;
}

/* The FIFO is open: keep it small (the helper reads it at once) and map the helper's state words. */
static void helper_attach(const char *fifo) {
    char name[512];
    void *m;
    int fd;
    fcntl(dev_fd, F_SETPIPE_SZ, 4096); /* one page: 1,024 frames at most in the FIFO itself */
    snprintf(name, sizeof name, "%s.state", fifo);
    fd = open(name, O_RDONLY);
    if (fd < 0) return;
    m = mmap(NULL, HS_WORDS * 4, PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    if (m == MAP_FAILED) return;
    if (((volatile uint32_t *)m)[HS_MAGIC] == HELPER_STATE_MAGIC) helper = helper_map = m;
    else munmap(m, HS_WORDS * 4);
}

int port_audio_open(unsigned int rate) {
    const char *path = host_getenv("PORT_DSP");
    struct stat st;
    if (!host_env_long("PORT_PLAY", 0)) return 0;
    test_pace = (int)host_env_long("PORT_AUDIO_TEST_PACE", 0);
    dev_rate = rate > 22000 && rate < 22100 ? 22050 : (int)rate;
    if (path && !strcmp(path, "none")) { /* the launcher found no way to the speaker */
        host_log("[audio] play mode: PORT_DSP=none: silent\n");
        return 0;
    }
    if (path && *path && stat(path, &st) == 0 && S_ISFIFO(st.st_mode)) {
        dev_fifo = 1;
        dev_fd = open(path, O_WRONLY | O_NONBLOCK); /* at once: ENXIO when no helper reads it */
        if (dev_fd >= 0) helper_attach(path);
    } else if (path && *path) {
        dev_fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        dev_sim = dev_fd >= 0 && fstat(dev_fd, &st) == 0 && !S_ISCHR(st.st_mode);
    } else {
        path = "/dev/dsp";
        dev_fd = open(path, O_WRONLY);
    }
    if (dev_fd < 0) {
        host_log("[audio] play mode: cannot open %s (%s%s): silent\n", path, strerror(errno),
                 dev_fifo && errno == ENXIO ? ": no helper reads the FIFO" : "");
        dev_fifo = 0;
        return 0;
    }
    if (!dev_sim && !dev_fifo) {
        int fmt = AFMT_S16_LE, ch = 2, speed = dev_rate, frag = (4 << 16) | 10; /* 4 fragments of 1,024 bytes */
        ioctl(dev_fd, SNDCTL_DSP_SETFRAGMENT, &frag);
        if (ioctl(dev_fd, SNDCTL_DSP_SETFMT, &fmt) < 0 || ioctl(dev_fd, SNDCTL_DSP_CHANNELS, &ch) < 0 ||
            ioctl(dev_fd, SNDCTL_DSP_SPEED, &speed) < 0)
            host_log("[audio] play mode: %s refused a setting (format %d, channels %d, rate %d)\n", path, fmt, ch, speed);
        if (speed > 0) dev_rate = speed;
    }
    model_t0 = now_seconds();
    if (pthread_create(&writer, NULL, writer_main, NULL) != 0) {
        host_log("[audio] play mode: no writer thread: silent\n");
        close(dev_fd);
        dev_fd = -1;
        return 0;
    }
    host_log("[audio] play mode: %s%s, the game makes %u Hz, the device plays %d Hz\n", path,
             dev_sim ? " (stand-in file, paced as a device)"
             : dev_fifo ? (helper ? " (FIFO to conker-audio, paced by its device count)"
                                  : " (FIFO to conker-audio, no <FIFO>.state: paced by the clock model)")
                        : "",
             rate, dev_rate);
    live = 1;
    return 1;
}

void port_audio_pause(int on) {
    if (live) paused = on;
}

unsigned int port_audio_taken(void) {
    uint32_t t;
    pthread_mutex_lock(&ring_lock);
    t = ring_tail;
    pthread_mutex_unlock(&ring_lock);
    return t;
}

void port_audio_wait_taken(unsigned int frames) {
    if (!live || !test_pace) return;
    pthread_mutex_lock(&ring_lock);
    while ((int32_t)(frames - ring_tail) > 0) pthread_cond_wait(&ring_took, &ring_lock);
    pthread_mutex_unlock(&ring_lock);
}

/* ------------------------------------------------------------------ the buffers the AI accepted */
void port_audio_buffer(const void *buf, unsigned int len, unsigned int rate) {
    static int wav_tried;
    uint32_t frames = len / 4;
    n_buffers++;
    if (!wav_tried) {
        const char *path = host_getenv("PORT_AUDIO_OUT");
        wav_tried = 1;
        if (path && *path) {
            wav = fopen(path, "wb");
            if (!wav) host_log("[audio] cannot write %s\n", path);
            wav_rate = rate;
            if (wav) wav_header();
        }
    }
    if (hash_on) { hash_words(&hash_pcm, buf, frames * 4); hash_pcm_bytes += frames * 4; }
    if (wav) {
        fwrite(buf, 4, frames, wav);
        wav_bytes += frames * 4;
        if (n_buffers % 600 == 0) wav_header(); /* a run stopped by PORT_MAX_SECONDS still leaves a readable file */
    }
    if (live) {
        const int16_t *s = (const int16_t *)buf;
        uint32_t i;
        pthread_mutex_lock(&ring_lock);
        if (ring_head - ring_tail + frames > RING_FRAMES) {
            overruns++;
            frames = RING_FRAMES - (ring_head - ring_tail);
        }
        for (i = 0; i < frames; i++) {
            uint32_t k = (ring_head + i) % RING_FRAMES;
            ring[2 * k] = s[2 * i];
            ring[2 * k + 1] = s[2 * i + 1];
        }
        ring_head += frames;
        pthread_cond_signal(&ring_put);
        pthread_mutex_unlock(&ring_lock);
    }
}

void port_sched_report_drops(void);
void port_audio_report(void) {
    if (live) port_sched_report_drops(); /* play mode: messages the game lost to full queues (os_sched.c) */
    if (n_tasks)
        host_log("[audio] %lu audio tasks, %.2f s CPU, %.3f ms a task; %u buffers; the HLE's own thread CPU %.3f ms a "
                 "task\n", n_tasks, task_seconds, task_seconds * 1000.0 / n_tasks, n_buffers,
                 thread_seconds * 1000.0 / n_tasks);
    if (hash_on)
        host_log("[audio] hash: PCM %016llx (%lu bytes), HLE state %016llx (%lu tasks)\n", (unsigned long long)hash_pcm,
                 hash_pcm_bytes, (unsigned long long)hash_dmem, n_tasks);
    if (alist_prof && n_tasks) {
        static const char *name[16] = {"OVERLOAD", "ADPCM", "CLEARBUFF", "ENVMIXER", "LOADBUFF", "RESAMPLE", "SAVEBUFF",
                                       "MP3", "MP3ADDY", "SETVOL", "DMEMMOVE", "LOADADPCM", "MIXER", "INTERLEAVE",
                                       "POLEF/IIRF", "SETLOOP"};
        double all = 0;
        int i;
        for (i = 0; i < 16; i++) all += prof_sec[i];
        host_log("[audio] prof: %.3f ms a task in the commands\n", all * 1000.0 / n_tasks);
        for (i = 0; i < 16; i++)
            if (alist_prof_n[i])
                host_log("[audio] prof: %-10s %7.3f ms a task (%4.1f%%), %6.2f calls a task, %7.2f us a call\n", name[i],
                         prof_sec[i] * 1000.0 / n_tasks, all > 0 ? prof_sec[i] * 100.0 / all : 0.0,
                         (double)alist_prof_n[i] / n_tasks, prof_sec[i] * 1e6 / alist_prof_n[i]);
    }
    if (wav) {
        wav_header();
        fclose(wav);
        wav = NULL;
        host_log("[audio] %u bytes of sound at %u Hz -> %s\n", wav_bytes, wav_rate, host_getenv("PORT_AUDIO_OUT"));
    }
    if (live)
        host_log("[audio] play mode: %lu frames written, %lu underruns (%lu frames of silence), %lu overruns\n",
                 written_frames, underruns, silence_frames, overruns);
    if (live && dev_fifo) {
        static const char *src[] = {"-", "SNDCTL_DSP_GETODELAY", "SNDCTL_DSP_GETOSPACE", "a clock model",
                                    "its blocking writes"};
        const uint32_t s = helper ? helper[HS_SOURCE] : 0;
        if (helper)
            host_log("[audio] helper: %u frames received, device at %u Hz, its delay from %s; %u underruns (%u frames "
                     "of silence)\n", helper[HS_RECEIVED], helper[HS_RATE], src[s < 5 ? s : 0], helper[HS_UNDERRUNS],
                     helper[HS_SILENCE]);
        if (lead_n)
            host_log("[audio] helper: the server read each block %.1f ms (mean), %.1f ms (max) after the AI played it\n",
                     lead_sum * 1000.0 / lead_n, lead_max * 1000.0);
        if (fifo_dropped) host_log("[audio] play mode: %lu blocks dropped (the helper took nothing)\n", fifo_dropped);
    }
}
