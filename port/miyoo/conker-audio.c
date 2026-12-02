/* conker-audio: the native port's sound to the Miyoo's speaker. Built by port/tools/build_port.py as
 * port/build/conker-audio, linked dynamically against the device's glibc (2.28); not part of the game.
 *
 * Why. The game (conker) is linked statically for its fixed memory layout, so LD_PRELOAD=libpadsp.so, the library
 * that carries OSS /dev/dsp calls to Onion's audioserver (which owns the audio hardware), cannot reach it. This
 * helper can be preloaded: the launcher (port/miyoo/app/ConkerNative/launch.sh) makes a FIFO, starts the helper on
 * it with libpadsp, and the game's play-mode writer (port/audio/port_audio.c, PORT_DSP=<fifo>) writes into it.
 *
 *   conker-audio [options] FIFO           copy the game's stream from FIFO to PATH (default /dev/dsp); ends when
 *                                         the writer closes the FIFO (the game's exit)
 *   conker-audio [options] [--rate HZ] --tone HZ [--seconds S]
 *                                         a generated sine (not from the ROM), in turn 2 s on both sides, 2 s on the
 *                                         left only, 2 s on the right only (default 440 Hz, 6 s, made at 22,050 Hz)
 *   conker-audio --probe S                what the device's path does, measured with silence
 *   options: --dsp PATH; --out-rate HZ (default 48000; 0: the stream's own rate, no resampling); --block FRAMES
 *            (a chunk, default 256: what the server reads at a time); --cushion MS (default 40); --cushion-max MS
 *            (off: each short gap raises the cushion by 10 ms up to this); --no-declick
 *            (tests); --mute (the same timing, silence written: tests near people)
 *
 * What the device needs (measured on the Miyoo): libpadsp's /dev/dsp is the audioserver's
 * FIFO (/tmp/audio_fifo_server, a 4,096-byte pipe), so a blocking write is the only pacing there is; the shim answers
 * SNDCTL_DSP_GETODELAY with 0 and GETOSPACE with a fixed 2 x 1,024 bytes, whatever is queued, so neither says what
 * the device holds. The server mixes at 48 kHz and resamples any other rate itself, audibly (miyoo64's ports, which
 * reach it through SDL 1.2's OSS driver, found that "loud, smooth sounds crackled"). And libpadsp crashes when the first
 * file a process opens through it is /dev/dsp: any open before it avoids that.
 * The server wakes on the kernel's 10 ms tick and reads 1,024-byte chunks (256 frames, 5.3 ms) until its own queue
 * (about 4 KB, 21 ms) is full; on that one-page pipe poll() reports room only when the pipe is empty; timers round up
 * to the 10 ms tick, so the writer is paced by events, not sleeps (measured with --probe).
 * So: the stream is resampled here to 48 kHz (miyoo64's banjo-kazooie/hh/audio/hh_audio_sdl.c: linear, its state
 * carried across blocks) into a ring at the device rate; a writer thread at real-time priority writes one chunk of 256
 * frames each time the server has emptied the pipe, so the pipe holds 5.3 ms at most (blocking writes kept it full,
 * 21 ms). After any gap (the first sound, a ring that ran dry, a sleep) it writes silence until the ring holds the
 * cushion (40 ms) and fades in over 10 ms; while it plays it keeps 3 ms back, so a ring that runs dry fades them out
 * (miyoo64's hh_declick.h rules); at full gain the samples pass untouched. An underrun is a gap, never a stall.
 *
 * The stream. The writer first sends a 16-byte header of host-order 32-bit words: "CKAU", the rate, 2 (channels),
 * 16 (bits); then stereo signed 16-bit frames, left first, little-endian. Bytes without the header are taken as
 * such frames at --rate.
 * PATH. A character device gets the OSS setup: S16_LE, stereo, the output rate, 2 fragments of 4 x BLOCK bytes (as
 * SDL 1.2). A FIFO gets the header and the frames at the tone's rate, paced as the game paces itself (FIFO.state,
 * below): the tone through a second helper is the game's whole path. Anything else is a stand-in file for tests under
 * qemu: no ioctls, written at the pace of a 1,024-frame device by a clock model; each run of silence it gets is listed
 * in PATH.gaps ("<frame offset> <frames>" a line), so the file minus those runs is exactly the (resampled) stream.
 * Timing. FIFO.state, a shared file of 32-bit words (below), tells the game ST_PLAYED, the frames of its stream the
 * server has read (on the server's pipe: everything written before it went empty; else blocks whose write returned),
 * and ST_DEPTH, how many frames the game should keep ahead of that count: the cushion, the chunk in the pipe and a FIFO
 * block. The game's writer keeps what it has sent minus ST_PLAYED at ST_DEPTH (it waits on the word as a futex, which
 * this helper wakes at each change), so its audio manager produces at the device's pace and the ring here stays at
 * the cushion.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <poll.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/soundcard.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define HDR_MAGIC 0x55414B43u   /* "CKAU", the stream's header (port_audio.c) */
#define STATE_MAGIC 0x53414B43u /* "CKAS", FIFO.state's first word */
enum { ST_MAGIC, ST_PLAYED, ST_RECEIVED, ST_RATE, ST_SOURCE, ST_UNDERRUNS, ST_SILENCE, ST_BEAT, ST_DEPTH, ST_WORDS = 16 };
#define IN_BLOCK 256       /* frames a block into the FIFO (the game's writer, port_audio.c: at most PIPE_BUF) */
#define DEV_FRAMES 1024    /* the stand-in's device buffer */
#define RING_FRAMES 32768  /* at the device rate: 683 ms at 48 kHz */
#define MAX_BLOCK 4096
#define GAIN_ONE 32768

static const char *out_path = "/dev/dsp";
static int out_fd = -1, out_kind;   /* 0 OSS device, 1 FIFO (header sent), 2 stand-in file */
static int in_rate = 22050, out_rate = 48000, block = 256, cushion_ms = 40, cushion_max_ms = 0, declick = 1, mute;
static uint32_t depth(void);
static int source;                  /* 3 the stand-in's clock model, 4 blocking writes */
static uint32_t step;               /* 16.16 input frames per output frame */
static uint64_t out_frames;         /* frames written to PATH (stream and silence) */
static double model_t0;             /* the stand-in's clock model: it had played model_p0 frames at model_t0 */
static uint64_t model_p0;
static FILE *gaps;
static volatile uint32_t *st;       /* FIFO.state */
static const char *source_name[] = {"-", "SNDCTL_DSP_GETODELAY", "SNDCTL_DSP_GETOSPACE", "a clock model",
                                    "its blocking writes"};

/* the ring, at the device rate: the reader (or the tone) resamples into it, the writer thread takes blocks */
static int16_t ring[RING_FRAMES * 2];
static uint32_t ring_wr, ring_rd; /* output frames put in / taken out, free-running */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t room_cv = PTHREAD_COND_INITIALIZER, data_cv = PTHREAD_COND_INITIALIZER;
static int eos;                   /* the stream has ended: play out what is left */
static int in_fd = -1;            /* the FIFO (copy mode): what it holds counts toward the cushion */
static uint64_t received;         /* frames of the stream taken in */
static unsigned long underruns, silence, gaps_after; /* ran dry; frames of silence after the first sound; restarts */

static void say(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fputs("conker-audio: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}
static double now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}
static void pause_s(double s) {
    struct timespec ts;
    ts.tv_sec = (time_t)s;
    ts.tv_nsec = (long)((s - ts.tv_sec) * 1e9);
    nanosleep(&ts, NULL);
}
static void put(int w, uint32_t v) {
    if (st) __atomic_store_n(&st[w], v, __ATOMIC_RELEASE);
}
static int write_all(const void *p, size_t n) {
    const char *c = p;
    while (n) {
        ssize_t k = write(out_fd, c, n);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) return -1;
        c += k;
        n -= (size_t)k;
    }
    return 0;
}

static void raw_write(const void *s, uint32_t n, int quiet) {
    static int failed;
    if (!n) return;
    if (quiet && gaps) fprintf(gaps, "%llu %u\n", (unsigned long long)out_frames, n);
    if (write_all(s, (size_t)n * 4) < 0) {
        if (out_kind == 1) exit(0); /* the reader of the FIFO is gone */
        if (!failed++) say("write to %s failed: %s", out_path, strerror(errno));
        pause_s(0.005);
    }
    out_frames += n;
}

/* The stand-in: frames its clock-model device holds; a device that played everything stopped (an underrun), and
 * the gap goes into the file as silence, so the file is what one would hear. */
static uint32_t model_fill(void) {
    const double t = now();
    const uint64_t played = model_p0 + (uint64_t)((t - model_t0) * out_rate);
    if (played < out_frames) return (uint32_t)(out_frames - played);
    if (played > out_frames && out_frames) {
        static int16_t zero[2 * 256];
        uint64_t gap = played - out_frames;
        while (gap) {
            uint32_t k = gap > 256 ? 256 : (uint32_t)gap;
            raw_write(zero, k, 1);
            gap -= k;
        }
    }
    model_p0 = out_frames;
    model_t0 = t;
    return 0;
}

static int pipe_ok; /* below: out_fd is the server's pipe */
static int raw_fill(int fd);
static void open_out(void) {
    struct stat s;
    int have = stat(out_path, &s) == 0;
    out_kind = have && S_ISCHR(s.st_mode) ? 0 : have && S_ISFIFO(s.st_mode) ? 1 : 2;
    if (out_kind == 0) close(open("/dev/null", O_RDONLY)); /* libpadsp crashes if /dev/dsp is its first open */
    out_fd = out_kind == 2 ? open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0644) : open(out_path, O_WRONLY);
    if (out_fd < 0) {
        say("cannot open %s: %s", out_path, strerror(errno));
        exit(1);
    }
    if (out_rate <= 0 || out_kind == 1) out_rate = in_rate;
    if (out_kind == 0) {
        int fmt = AFMT_S16_LE, ch = 2, speed = out_rate, frag = 2 << 16, b = -1, bytes = block * 4;
        audio_buf_info bi;
        while (bytes > 1 && (1 << (frag & 0xFFFF)) < bytes) frag++; /* 2 fragments of a block each, as SDL 1.2 */
        ioctl(out_fd, SNDCTL_DSP_SETFRAGMENT, &frag);
        if (ioctl(out_fd, SNDCTL_DSP_SETFMT, &fmt) < 0 || ioctl(out_fd, SNDCTL_DSP_CHANNELS, &ch) < 0 ||
            ioctl(out_fd, SNDCTL_DSP_SPEED, &speed) < 0)
            say("%s refused a setting (format %d, channels %d, rate %d)", out_path, fmt, ch, speed);
        if (fmt != AFMT_S16_LE || ch != 2) say("%s took format %d, %d channels: the sound will be wrong", out_path, fmt, ch);
        if (speed >= 8000 && speed <= 96000) out_rate = speed;
        memset(&bi, 0, sizeof bi);
        ioctl(out_fd, SNDCTL_DSP_GETODELAY, &b);
        ioctl(out_fd, SNDCTL_DSP_GETOSPACE, &bi);
        source = 4;
        {
            const int sz = (int)syscall(SYS_fcntl, out_fd, 1032 /* F_GETPIPE_SZ */);
            pipe_ok = raw_fill(out_fd) >= 0 && sz > 0;
            say("%s: OSS, S16_LE stereo, %d Hz, chunks of %d frames; the shim says GETODELAY %d, GETOSPACE %d x %d "
                "(not used); %s", out_path, out_rate, block, b, bi.fragstotal, bi.fragsize,
                pipe_ok ? "it is the server's pipe: a chunk each time the server has read the last one" :
                          "not a pipe: the blocking writes keep time");
            if (pipe_ok && sz > 4096) say("the pipe holds %d bytes, not one page: chunks may queue in it", sz);
        }
        mlockall(MCL_CURRENT | MCL_FUTURE); /* no page faults in the writer (best effort) */
    } else if (out_kind == 1) {
        uint32_t h[4] = {HDR_MAGIC, (uint32_t)in_rate, 2, 16};
        source = 3;
        if (write_all(h, sizeof h) < 0) exit(0);
        say("%s: a FIFO, the stream with its header at %d Hz", out_path, in_rate);
    } else {
        char name[512];
        source = 3;
        snprintf(name, sizeof name, "%s.gaps", out_path);
        gaps = fopen(name, "w");
        say("%s: a stand-in file (ioctls skipped), paced as a 1,024-frame device at %d Hz; silence listed in %s",
            out_path, out_rate, name);
    }
    step = (uint32_t)(((uint64_t)in_rate << 16) / (uint32_t)out_rate);
    model_t0 = now();
    put(ST_RATE, (uint32_t)out_rate);
    put(ST_SOURCE, (uint32_t)source);
}

/* The stream's frames into the ring at the device rate: linear, stateful across calls (miyoo64's hh_audio_sdl.c):
 * phase is the 16.16 position of the next output frame after prev, the last input frame of the call before. Waits
 * for room (back-pressure on the FIFO), never drops. */
static void ring_push(const int16_t *s, uint32_t n) {
    static int32_t prev_l, prev_r;
    static uint32_t phase = 0x10000;
    const uint32_t most = step == 0x10000 ? n : (uint32_t)(((uint64_t)n << 16) / step) + 2;
    uint32_t wr, out = 0, k;
    if (!n) return;
    pthread_mutex_lock(&lock);
    while (RING_FRAMES - (ring_wr - ring_rd) < most) pthread_cond_wait(&room_cv, &lock);
    wr = ring_wr;
    pthread_mutex_unlock(&lock);
    if (step == 0x10000) { /* the same rate: as it is */
        for (k = 0; k < n; k++, out++) {
            ring[(wr + out) % RING_FRAMES * 2] = s[2 * k];
            ring[(wr + out) % RING_FRAMES * 2 + 1] = s[2 * k + 1];
        }
    } else {
        while ((k = phase >> 16) < n) { /* 0: between prev and s[0], else s[k-1]..s[k] */
            const int64_t f = phase & 0xFFFF;
            const int32_t l0 = k ? s[2 * k - 2] : prev_l, r0 = k ? s[2 * k - 1] : prev_r;
            const uint32_t w = (wr + out) % RING_FRAMES;
            ring[w * 2] = (int16_t)(l0 + (((s[2 * k] - l0) * f) >> 16));
            ring[w * 2 + 1] = (int16_t)(r0 + (((s[2 * k + 1] - r0) * f) >> 16));
            out++;
            phase += step;
        }
        phase -= n << 16;
        prev_l = s[2 * n - 2];
        prev_r = s[2 * n - 1];
    }
    pthread_mutex_lock(&lock);
    ring_wr += out;
    received += n;
    pthread_cond_signal(&data_cv);
    pthread_mutex_unlock(&lock);
    put(ST_RECEIVED, (uint32_t)received);
}

/* The pipe under /dev/dsp (libpadsp's descriptor is the audioserver's FIFO, one 4,096-byte page): raw syscalls, as
 * libpadsp's own ioctl answers FIONREAD with an error. On a one-page pipe poll() reports room only when it is empty. */
static int pipe_ok; /* out_fd is that pipe: one chunk is written each time the server has read the last one */
static int raw_fill(int fd) {
    int n = -1;
    if (syscall(SYS_ioctl, fd, FIONREAD, &n) != 0) return -1;
    return n;
}
static int raw_wait_empty(int fd, int ms) {
    struct pollfd p = {fd, POLLOUT, 0};
    return (int)syscall(SYS_poll, &p, 1, ms);
}
static void futex_wake(volatile uint32_t *w) {
    if (w) syscall(SYS_futex, (uint32_t *)w, 1 /* FUTEX_WAKE, shared: the game waits on it */, 0x7FFFFFFF, NULL, NULL, 0);
}
/* Real-time priority for a thread that only ever blocks (the writer, the reader): the renderer keeps both cores busy
 * at nice 0. Onion runs apps as root, so SCHED_FIFO is allowed; else nice -10. */
static char prio_note[240];
static void raise_priority(int fifo_prio, const char *who) {
    struct sched_param sp = {fifo_prio};
    const size_t k = strlen(prio_note);
    int r = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    if (r == 0)
        snprintf(prio_note + k, sizeof prio_note - k, "%s%s SCHED_FIFO %d", k ? ", " : "", who, fifo_prio);
    else if (setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), -10) == 0)
        snprintf(prio_note + k, sizeof prio_note - k, "%s%s nice -10 (SCHED_FIFO: %s)", k ? ", " : "", who, strerror(r));
    else
        snprintf(prio_note + k, sizeof prio_note - k, "%s%s normal (SCHED_FIFO and nice refused)", k ? ", " : "", who);
}
static void publish_played(uint64_t played, uint32_t *played_in) {
    uint64_t p = step == 0x10000 ? played : (played * step) >> 16; /* in the stream's frames */
    if (p > received) p = received;
    if ((uint32_t)p != *played_in) {
        put(ST_PLAYED, *played_in = (uint32_t)p);
        futex_wake(st ? &st[ST_PLAYED] : NULL);
    }
}

/* The writer thread: a chunk at a time, at the device's pace. On the server's pipe: each time it is empty (the server
 * has read the last chunk), so the pipe holds one chunk at most; else the blocking write (or the stand-in's model)
 * keeps time. After a gap it writes silence until the ring holds the cushion, then fades in over 10 ms; while it plays
 * it keeps the last 3 ms back, so that a ring that runs dry fades them out instead of stopping on a sample. */
static unsigned long levels[5]; /* the ring's level at each chunk */
static void *writer_main(void *arg) {
    static int16_t buf[2 * MAX_BLOCK];
    const uint32_t want = (uint32_t)block;
    uint32_t cushion = (uint32_t)((uint64_t)out_rate * cushion_ms / 1000);
    double t_dry = 0, gap = -1; /* when the ring last ran dry while playing; how long until data came again */
    const uint32_t stall_frames = (uint32_t)out_rate / 10, in_step = GAIN_ONE / (out_rate / 100); /* 100, 10 ms */
    const uint32_t fade_out = (uint32_t)out_rate * 3 / 1000, hold = declick ? fade_out : 0;      /* 3 ms */
    const uint32_t ms = (uint32_t)out_rate / 1000;
    uint32_t last_have = 0, stalled = 0, played_in = 0;
    uint64_t played = 0; /* frames of the (resampled) stream written to the device */
    int primed = 0, sounded = 0, end = 0;
    int32_t gain = 0;
    double prev = now();
    (void)arg;
    if (out_kind == 0) raise_priority(20, "writer");
    while (!end) {
        uint32_t have, n = 0, i;
        int dry = 0;
        double t;
        /* room on the device: the server took the last chunk (pipe), or the stand-in's model device has room */
        if (out_kind == 0 && pipe_ok) {
            while (raw_wait_empty(out_fd, 100) == 0) {}
            publish_played(played, &played_in); /* everything written has been read by the server */
        } else if (out_kind == 2) {
            for (;;) {
                uint32_t fill = model_fill();
                if (fill + want <= DEV_FRAMES) break;
                pause_s((double)(fill + want - DEV_FRAMES) / out_rate + 0.0001);
            }
        }
        t = now();
        if (t - prev > 0.25 && primed) primed = 0; /* the process was stopped (a sleep): a gap, so fade in after it */
        prev = t;
        pthread_mutex_lock(&lock);
        have = ring_wr - ring_rd;
        if (eos && !have) end = 1;
        if (!primed && !end && t_dry > 0 && gap < 0 && have) gap = now() - t_dry; /* the game's data again */
        if (!primed && !end) { /* after a gap: the cushion, or a ring that stopped growing for 100 ms, or the end */
            uint32_t pending = 0; /* frames already in the FIFO, not read yet (a reader that is late) */
            int b = 0;
            if (in_fd >= 0 && have >= want && ioctl(in_fd, FIONREAD, &b) == 0 && b > 0)
                pending = (uint32_t)((uint64_t)b / 4 * (uint32_t)out_rate / (uint32_t)in_rate);
            if ((have >= want + hold && have + pending >= cushion) || (eos && have)) primed = 1;
            else if (have && have == last_have && (stalled += want) >= stall_frames) primed = 1;
            else if (have != last_have) stalled = 0;
            last_have = have;
            if (primed) {
                gain = declick ? 0 : GAIN_ONE;
                stalled = 0;
                if (sounded) gaps_after++;
                /* --cushion-max (off by default): a short gap (the game's audio came late, behind a drawn frame;
                 * not a load or a sleep, which are long) raises the cushion by 10 ms up to that, and the game keeps
                 * that much more ahead (ST_DEPTH). Not in the first 5 s of sound (the boot's loads). Measured on the
                 * Miyoo it rose to its limit: most gaps there are audio the game did not make, not lateness. */
                if (t_dry > 0 && gap >= 0 && gap < 0.3 && received > (uint64_t)in_rate * 5 &&
                    cushion_ms + 10 <= cushion_max_ms) {
                    cushion_ms += 10;
                    cushion = (uint32_t)((uint64_t)out_rate * cushion_ms / 1000);
                    put(ST_DEPTH, depth());
                    say("a gap of %.0f ms: cushion %d ms, the game keeps %u frames ahead", gap * 1e3, cushion_ms, depth());
                }
                t_dry = 0;
                gap = -1;
            }
        }
        /* No waiting for the game here: the server is reading an empty pipe now, and a wait rounds up to the 10 ms
         * tick, so a short ring is an underrun at once (faded out, then silence the server gets): the server and
         * the hardware never run dry, which on the device crackled. */
        if (primed) {
            const uint32_t lv = have / ms;
            levels[have < want + hold ? 0 : lv < 10 ? 1 : lv < 20 ? 2 : lv < 40 ? 3 : 4]++;
            dry = !eos && have < want + hold; /* ran dry: what is left, faded out, then silence */
            n = have < want ? have : want;
            for (i = 0; i < n; i++) {
                const uint32_t k = (ring_rd + i) % RING_FRAMES;
                buf[2 * i] = ring[2 * k];
                buf[2 * i + 1] = ring[2 * k + 1];
            }
            ring_rd += n;
            if (n) pthread_cond_signal(&room_cv);
        }
        pthread_mutex_unlock(&lock);
        if (end) break;
        memset(buf + 2 * n, 0, (want - n) * 4);
        if (declick && n) {
            const uint32_t from = dry ? (n > fade_out ? n - fade_out : 0) : n;
            for (i = 0; i < from && gain < GAIN_ONE; i++) {
                gain = gain + (int32_t)in_step > GAIN_ONE ? GAIN_ONE : gain + (int32_t)in_step;
                buf[2 * i] = (int16_t)((buf[2 * i] * gain) >> 15);
                buf[2 * i + 1] = (int16_t)((buf[2 * i + 1] * gain) >> 15);
            }
            for (i = from; i < n; i++) { /* from the gain it had down to 0 at the last frame */
                const int32_t g = (int32_t)((int64_t)gain * (n - 1 - i) / (n - from));
                buf[2 * i] = (int16_t)((buf[2 * i] * g) >> 15);
                buf[2 * i + 1] = (int16_t)((buf[2 * i + 1] * g) >> 15);
            }
        }
        if (dry) {
            t_dry = now();
            underruns++;
            primed = 0;
            last_have = stalled = 0;
        }
        if (mute) memset(buf, 0, (size_t)n * 4); /* tests near people: the same timing, nothing heard */
        raw_write(buf, n, 0);
        raw_write(buf + 2 * n, want - n, 1);
        if (n) sounded = 1;
        if (sounded) silence += want - n;
        played += n;
        if (!(out_kind == 0 && pipe_ok)) publish_played(played, &played_in); /* written (blocking write, stand-in) */
        put(ST_UNDERRUNS, (uint32_t)underruns);
        put(ST_SILENCE, (uint32_t)silence);
        if (st) put(ST_BEAT, st[ST_BEAT] + 1);
    }
    return NULL;
}

static pthread_t writer;
static void writer_start(void) {
    if (pthread_create(&writer, NULL, writer_main, NULL) != 0) {
        say("no writer thread");
        exit(1);
    }
}
static void writer_finish(void) {
    pthread_mutex_lock(&lock);
    eos = 1;
    pthread_mutex_unlock(&lock);
    pthread_join(writer, NULL);
    if (out_kind == 0) pause_s(0.1); /* the server's pipe and queue play out */
}

/* The frames the game should keep ahead of ST_PLAYED (what the server has read), in its stream's frames: the
 * cushion in the ring, the chunk in the server's pipe and a FIFO block in transit. */
static uint32_t depth(void) {
    const uint64_t c = (uint64_t)in_rate * cushion_ms / 1000;
    const uint64_t b = (uint64_t)block * in_rate / (uint32_t)(out_rate > 0 ? out_rate : in_rate) + 1;
    return (uint32_t)(c + b + IN_BLOCK);
}

/* --tone into a FIFO: as the game's writer sends it, paced by the reader's FIFO.state when it has one. */
static void feed(const int16_t *s, uint32_t n) {
    static volatile uint32_t *rs;
    static int tried, unpaced;
    static uint64_t sent;
    if (!tried) {
        char name[512];
        int fd;
        void *m;
        tried = 1;
        snprintf(name, sizeof name, "%s.state", out_path);
        if ((fd = open(name, O_RDONLY)) >= 0) {
            m = mmap(NULL, ST_WORDS * 4, PROT_READ, MAP_SHARED, fd, 0);
            close(fd);
            if (m != MAP_FAILED && ((volatile uint32_t *)m)[ST_MAGIC] == STATE_MAGIC) rs = m;
        }
        say("%s: %s", out_path, rs ? "paced by the reader's count, as the game" : "no state: blocking writes only");
    }
    if (rs && !unpaced) {
        const double t0 = now();
        for (;;) {
            const uint32_t d = rs[ST_DEPTH] ? rs[ST_DEPTH] : DEV_FRAMES;
            const int32_t ahead = (int32_t)((uint32_t)sent - rs[ST_PLAYED]);
            if (ahead + (int32_t)n <= (int32_t)d) break;
            if (now() - t0 > 0.5) {
                say("the reader's count stood still for 0.5 s: blocking writes only from here");
                unpaced = 1;
                break;
            }
            pause_s(0.002);
        }
    }
    raw_write(s, n, 0);
    sent += n;
}

static int tone(double hz, double seconds) {
    static int16_t blk[2 * IN_BLOCK];
    const uint64_t total = (uint64_t)(seconds * in_rate);
    uint64_t i = 0;
    open_out();
    say("tone: %.0f Hz for %.1f s made at %d Hz, played at %d Hz: in turn 2 s on both sides, 2 s left only, 2 s right"
        " only", hz, seconds, in_rate, out_rate);
    if (out_kind != 1) writer_start();
    while (i < total) {
        uint32_t n = total - i > IN_BLOCK ? IN_BLOCK : (uint32_t)(total - i), k;
        for (k = 0; k < n; k++, i++) {
            const int part = (int)(i / (2 * (uint64_t)in_rate)) % 3; /* 0 both, 1 left, 2 right */
            const int16_t v = (int16_t)lrint(6000.0 * sin(2.0 * M_PI * hz * (double)(i % (uint64_t)in_rate) / in_rate));
            blk[2 * k] = part == 2 ? 0 : v;
            blk[2 * k + 1] = part == 1 ? 0 : v;
        }
        if (out_kind == 1) feed(blk, n);
        else ring_push(blk, n);
    }
    if (out_kind != 1) writer_finish();
    close(out_fd);
    say("tone: %llu frames written (%lu underruns)", (unsigned long long)out_frames, underruns);
    return 0;
}


/* --probe S: what the device's path does, measured with silence (nothing is heard): the timer's granularity, real-time
 * priority, the pipe under /dev/dsp (raw FIONREAD, its size), and how the server reads it: S/2 seconds with blocking
 * writes (the pipe kept full), S/2 seconds writing one block only when the pipe is empty (raw poll). */
static volatile int probe_mode, probe_stop;
static void *probe_writer(void *arg) {
    static int16_t z[2 * MAX_BLOCK];
    (void)arg;
    while (!probe_stop) {
        if (probe_mode == 1) raw_wait_empty(out_fd, 50);
        if (write(out_fd, z, (size_t)block * 4) < 0) break;
        out_frames += (uint64_t)block;
    }
    return NULL;
}
static void probe(double seconds) {
    enum { EV = 20000 };
    static double et[EV];
    static int ev[EV];
    struct sched_param sp = {20};
    double mn = 1e9, mx = 0, sum = 0, t;
    int i, r, phase;
    pthread_t w;
    pthread_attr_t a;
    for (i = 0; i < 20; i++) {
        t = now();
        pause_s(0.001);
        t = now() - t;
        sum += t; if (t < mn) mn = t; if (t > mx) mx = t;
    }
    say("probe: nanosleep(1 ms) took %.2f / %.2f / %.2f ms (min / mean / max)", mn * 1e3, sum / 20 * 1e3, mx * 1e3);
    r = sched_setscheduler(0, SCHED_FIFO, &sp);
    say("probe: SCHED_FIFO 20 for this thread: %s; nice now %d", r == 0 ? "allowed" : strerror(errno), nice(0));
    sp.sched_priority = 0;
    sched_setscheduler(0, SCHED_OTHER, &sp);
    out_rate = 48000;
    open_out();
    {
        int n = -1, sz = (int)syscall(SYS_fcntl, out_fd, 1032 /* F_GETPIPE_SZ */);
        r = ioctl(out_fd, FIONREAD, &n);
        say("probe: raw FIONREAD %d, through libpadsp's ioctl %d (rc %d), pipe size %d", raw_fill(out_fd), n, r, sz);
    }
    pthread_attr_init(&a);
    pthread_attr_setinheritsched(&a, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&a, SCHED_FIFO);
    sp.sched_priority = 20;
    pthread_attr_setschedparam(&a, &sp);
    for (phase = 0; phase < 2; phase++) {
        int n = 0, last = -2, reads = 0, rsz[6] = {0}, zero_runs = 0;
        double t0, tl = 0, gap_max = 0, gap_sum = 0, zero_t = 0, zero_max = 0;
        uint64_t f0 = out_frames;
        probe_mode = phase;
        probe_stop = 0;
        if (pthread_create(&w, &a, probe_writer, NULL) != 0 && pthread_create(&w, NULL, probe_writer, NULL) != 0) return;
        t0 = now();
        while ((t = now()) - t0 < seconds / 2) {
            int f = raw_fill(out_fd);
            if (f != last) {
                if (n < EV) { et[n] = t - t0; ev[n] = f; n++; }
                if (last >= 0 && f < last) { /* the server read */
                    const int d = last - f;
                    rsz[d <= 512 ? 0 : d <= 1024 ? 1 : d <= 2048 ? 2 : d <= 3072 ? 3 : d <= 4096 ? 4 : 5]++;
                    if (reads++ && t - tl > gap_max) gap_max = t - tl;
                    if (reads > 1) gap_sum += t - tl;
                    tl = t;
                }
                if (f == 0) zero_t = t;
                if (last == 0 && zero_t > 0) { zero_runs++; if (t - zero_t > zero_max) zero_max = t - zero_t; }
                last = f;
            }
            sched_yield();
        }
        probe_stop = 1;
        pthread_join(w, NULL);
        say("probe %s: %.0f frames/s; %d server reads (<=512 B %d, <=1K %d, <=2K %d, <=3K %d, <=4K %d, more %d), "
            "between reads mean %.2f max %.2f ms; the pipe empty %d times, longest %.2f ms",
            phase ? "one block when empty" : "blocking writes", (out_frames - f0) / (now() - t0), reads, rsz[0], rsz[1],
            rsz[2], rsz[3], rsz[4], rsz[5], reads > 1 ? gap_sum / (reads - 1) * 1e3 : 0, gap_max * 1e3, zero_runs,
            zero_max * 1e3);
        {
            char line[2048];
            int k = 0, j;
            for (j = 0; j < n && j < 60 && k < (int)sizeof line - 32; j++)
                k += snprintf(line + k, sizeof line - k, " %.1f:%d", et[j] * 1e3, ev[j]);
            say("probe %d first events (ms:bytes):%s", phase, line);
        }
    }
    close(out_fd);
}

/* The game's stream from the FIFO. */
static int copy(const char *fifo) {
    static int16_t buf[2 * 1024];
    uint32_t hdr[4], have = 0;
    int in, fd, got = 0;
    char name[512];
    void *m;
    snprintf(name, sizeof name, "%s.state", fifo);
    fd = open(name, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0 && ftruncate(fd, ST_WORDS * 4) == 0 &&
        (m = mmap(NULL, ST_WORDS * 4, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0)) != MAP_FAILED) {
        st = m;
        put(ST_DEPTH, depth());
        put(ST_MAGIC, STATE_MAGIC);
    } else {
        say("no %s (%s): the game will use its clock model", name, strerror(errno));
    }
    if (fd >= 0) close(fd);
    in = open(fifo, O_RDONLY); /* waits for the game */
    if (in < 0) {
        say("cannot open %s: %s", fifo, strerror(errno));
        return 1;
    }
    in_fd = in;
    while (got < 16) { /* the header, or the first bytes of a stream without one */
        ssize_t k = read(in, (char *)hdr + got, 16 - got);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) break;
        got += (int)k;
    }
    if (got == 16 && hdr[0] == HDR_MAGIC) {
        if (hdr[1] >= 4000 && hdr[1] <= 96000) in_rate = (int)hdr[1];
        if (hdr[2] != 2 || hdr[3] != 16) say("header: %u channels, %u bits: taken as stereo 16-bit", hdr[2], hdr[3]);
    } else {
        say("no header: the stream is taken as stereo 16-bit at %d Hz", in_rate);
        memcpy(buf, hdr, (size_t)got);
        have = (uint32_t)got;
    }
    if (got == 0) return 0;
    open_out();
    if (out_kind == 1) {
        say("%s: copying into a FIFO is not supported", out_path);
        return 2;
    }
    put(ST_DEPTH, depth());
    if (out_kind == 0) raise_priority(19, "reader");
    say("the stream at %d Hz, the device at %d Hz; cushion %d ms, the game keeps %u frames (%.1f ms) ahead of the "
        "server's reads%s", in_rate, out_rate, cushion_ms, depth(), depth() * 1000.0 / in_rate, mute ? "; muted" : "");
    writer_start();
    for (;;) {
        ssize_t k = read(in, (char *)buf + have, sizeof buf - have);
        uint32_t n;
        if (k == 0) break; /* the writer closed the FIFO */
        if (k < 0 && errno != EINTR) break;
        if (k > 0) have += (uint32_t)k;
        n = have / 4;
        ring_push(buf, n);
        memmove(buf, (char *)buf + n * 4, have - n * 4);
        have -= n * 4;
    }
    writer_finish();
    say("end of stream: %llu frames from the FIFO at %d Hz, played at %d Hz; %lu underruns (%lu frames of silence "
        "after the first sound, %lu restarts after a gap); the delay from %s",
        (unsigned long long)received, in_rate, out_rate, underruns, silence, gaps_after, source_name[source]);
    say("the ring at each chunk: short %lu, under 10 ms %lu, 10-20 ms %lu, 20-40 ms %lu, more %lu; the cushion at the "
        "end %d ms; priority: %s", levels[0], levels[1], levels[2], levels[3], levels[4], cushion_ms,
        prio_note[0] ? prio_note : "normal");
    if (gaps) fclose(gaps);
    close(out_fd);
    return 0;
}

int main(int argc, char **argv) {
    double hz = 0, seconds = 6, probe_s = 0;
    const char *fifo = NULL;
    int i;
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--dsp") && i + 1 < argc) out_path = argv[++i];
        else if (!strcmp(argv[i], "--rate") && i + 1 < argc) in_rate = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--out-rate") && i + 1 < argc) out_rate = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--block") && i + 1 < argc) block = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--cushion") && i + 1 < argc) cushion_ms = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--cushion-max") && i + 1 < argc) cushion_max_ms = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--no-declick")) declick = 0;
        else if (!strcmp(argv[i], "--mute")) mute = 1;
        else if (!strcmp(argv[i], "--tone") && i + 1 < argc) hz = atof(argv[++i]);
        else if (!strcmp(argv[i], "--seconds") && i + 1 < argc) seconds = atof(argv[++i]);
        else if (!strcmp(argv[i], "--probe") && i + 1 < argc) probe_s = atof(argv[++i]);
        else if (argv[i][0] != '-' && !fifo) fifo = argv[i];
        else {
            fprintf(stderr, "usage: conker-audio [options] FIFO\n"
                            "       conker-audio [options] [--rate HZ] --tone HZ [--seconds S]\n"
                            "options: --dsp PATH, --out-rate HZ (0: no resampling), --block FRAMES, --cushion MS, "
                            "--cushion-max MS, --no-declick, --mute\n");
            return 2;
        }
    }
    if (in_rate < 4000 || in_rate > 96000) in_rate = 22050;
    if (out_rate && (out_rate < 8000 || out_rate > 96000)) out_rate = 48000;
    if (block < 64 || block > MAX_BLOCK) block = 256;
    if (cushion_ms < 5 || cushion_ms > 300) cushion_ms = 40;
    if (cushion_max_ms < cushion_ms || cushion_max_ms > 300) cushion_max_ms = cushion_ms;
    if (probe_s > 0) {
        probe(probe_s);
        return 0;
    }
    if (hz > 0) return tone(hz, seconds);
    if (!fifo) {
        fprintf(stderr, "conker-audio: no FIFO given (or --tone HZ)\n");
        return 2;
    }
    return copy(fifo);
}
