/* Play mode's buttons: the Miyoo Mini Plus's keys from evdev, and the PORT_RECORD file (host side of
 * input_play.c, which turns the keys into controller 1's state).
 *
 * PORT_PLAY=1: every /dev/input/event0..15 that opens is read without waiting, once per controller read, and not
 * grabbed (the OS still sees MENU, POWER and the volume keys). The keys held at start count as held.
 * PORT_EVDEV=<file>: a stand-in for the devices, for tests under qemu: a file of struct input_event records (16
 * bytes each on the Miyoo's 32-bit ARM: seconds, microseconds, type, code, value) read by the same code; a
 * record's seconds field is the graphics frame at which it arrives (records in frame order).
 *
 * MENU pressed and released with no other key pressed meanwhile opens the in-game menu (port/kit/miyoo_menu.c;
 * MENU+POWER is the OS's screenshot, MENU with the d-pad is the half-way stick). A MENU hold runs from its press to
 * its release; a release followed by a press within MENU_BOUNCE_US is no release (a bounce), and a second press with
 * no release between (an injected event) changes nothing. Any other key down during the hold, or already down when
 * it starts, spoils it: no menu. At the release no key at all may be down (as the events said, and as EVIOCGKEY
 * says on the devices). The menu opens once the release has stood for MENU_BOUNCE_US (event times: the monotonic
 * clock on the devices, EVIOCSCLOCKID; the stand-in's seconds are frames, so a hold's length is in frames there).
 * Each hold logs one line ("[keys] MENU hold ...": the other keys, its length, the verdict). While it is open,
 * key-downs go to
 * the menu (host_keys_menu_next), not to the game: a key pressed in the menu stays hidden from the game until it is
 * released (the kit's B6: a key let go in the menu is let go in the game too). Its EXIT GAME asks for the quit
 * (host_keys_quit). In play mode SIGTERM, SIGINT and SIGHUP are host_play.c's (the quit, with its watchdog); without
 * it (PORT_EVDEV tests) they ask the game to quit here, and a second one, or five seconds without a controller read,
 * ends the program at once.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>
#include "host.h"
#include "host_volume_osd.h"

#ifndef input_event_sec /* kernel headers before 4.16 */
#define input_event_sec time.tv_sec
#endif
#ifndef input_event_usec
#define input_event_usec time.tv_usec
#endif
_Static_assert(sizeof(struct input_event) == 16, "the stand-in file's records are the 32-bit ARM layout");

/* The Mini Plus's key codes (as the earlier experiment read them from /dev/input/event0). */
static const struct { unsigned short code, bit; } keys[] = {
    { KEY_UP, HOST_KEY_UP }, { KEY_DOWN, HOST_KEY_DOWN }, { KEY_LEFT, HOST_KEY_LEFT }, { KEY_RIGHT, HOST_KEY_RIGHT },
    { KEY_SPACE, HOST_KEY_A }, { KEY_LEFTCTRL, HOST_KEY_B }, { KEY_LEFTSHIFT, HOST_KEY_X }, { KEY_LEFTALT, HOST_KEY_Y },
    { KEY_E, HOST_KEY_L1 }, { KEY_T, HOST_KEY_R1 }, { KEY_TAB, HOST_KEY_L2 }, { KEY_BACKSPACE, HOST_KEY_R2 },
    { KEY_RIGHTCTRL, HOST_KEY_SELECT }, { KEY_ENTER, HOST_KEY_START }, { KEY_ESC, HOST_KEY_MENU },
};

#define MAX_DEVS 16
static int fds[MAX_DEVS], n_fds;
static int state = -1;           /* -1: not opened yet, 0: off, 1: devices, 2: stand-in file */
static unsigned held;            /* HOST_KEY_ bits */
static int quit_menu, menu_req, menu_mode;
static unsigned char down_bits[KEY_CNT / 8]; /* every key code down now, mapped or not (POWER, volume) */
static clockid_t ev_clock = CLOCK_REALTIME; /* the devices' event times (CLOCK_MONOTONIC once EVIOCSCLOCKID took) */
static long cur_frame;

#define MENU_BOUNCE_US 60000 /* a MENU release followed by a press within this is no release */
static struct {              /* the MENU hold in progress */
    int active, pending, spoiled, downs, n_other;
    long long t0, t_up;      /* its press and its (pending) release, event time in microseconds */
    long frame0;
    unsigned short other[6]; /* the other keys pressed during it (the first few; 0: one held from before) */
} mh;
static unsigned swallow;         /* keys pressed while the menu was open: hidden from the game until released */
static unsigned short downq[16]; /* the menu's key-downs, in order */
static unsigned dq_head, dq_tail;
static volatile sig_atomic_t quit_signal;
static struct input_event next_ev; /* stand-in: the record read ahead, not yet due */
static int have_next;

static unsigned key_bit(unsigned code) {
    unsigned i;
    for (i = 0; i < sizeof keys / sizeof keys[0]; i++)
        if (keys[i].code == code) return keys[i].bit;
    return 0;
}

static long long ev_us(const struct input_event *ev) {
    return (long long)ev->input_event_sec * 1000000 + ev->input_event_usec;
}

/* Any key down besides `except` (a key code, or -1): as the events said, and (devices) on the devices themselves. */
static int key_down_besides(int except, int devices) {
    unsigned char bits[KEY_CNT / 8];
    unsigned i;
    int d;
    for (i = 0; i < sizeof down_bits; i++)
        if (down_bits[i] & ~(except >= 0 && (unsigned)except / 8 == i ? 1u << (except % 8) : 0u)) return 1;
    if (state != 1 || !devices) return 0;
    for (d = 0; d < n_fds; d++) {
        memset(bits, 0, sizeof bits);
        if (ioctl(fds[d], EVIOCGKEY(sizeof bits), bits) < 0) continue;
        for (i = 0; i < sizeof bits; i++)
            if (bits[i] & ~(except >= 0 && (unsigned)except / 8 == i ? 1u << (except % 8) : 0u)) return 1;
    }
    return 0;
}

/* The pending MENU release has stood for MENU_BOUNCE_US by `now`: the hold is over; the menu if MENU was alone. */
static void menu_resolve(long long now) {
    char keys[64] = "none", *p = keys;
    const char *verdict;
    int i;
    if (!mh.pending || now - mh.t_up < MENU_BOUNCE_US) return;
    if (mh.spoiled) verdict = "no menu (another key during the hold)";
    else if (key_down_besides(-1, 1)) verdict = "no menu (a key still down at the release)";
    else if (quit_menu) verdict = "no menu (quitting)";
    else {
        verdict = "the menu";
        menu_req = 1;
    }
    for (i = 0; i < mh.n_other && i < (int)(sizeof mh.other / sizeof mh.other[0]); i++)
        p += snprintf(p, (size_t)(keys + sizeof keys - p), "%s%u", i ? " " : "", mh.other[i]);
    if (mh.n_other > i) snprintf(p, (size_t)(keys + sizeof keys - p), " +%d", mh.n_other - i);
    host_log("[keys] MENU hold at frame %ld: %.2f s, pressed %d time%s, other keys %s: %s\n", mh.frame0,
             (mh.t_up - mh.t0) / 1e6, mh.downs, mh.downs == 1 ? "" : "s", keys, verdict);
    if (menu_req) host_log("[keys] MENU alone: the menu\n");
    memset(&mh, 0, sizeof mh);
}

static void key_event(const struct input_event *ev) {
    unsigned bit;
    long long t;
    if (ev->type == EV_KEY && (ev->code == KEY_VOLUMEUP || ev->code == KEY_VOLUMEDOWN)) /* our volume bar */
        host_volume_key(ev->code, ev->value, (down_bits[KEY_ESC / 8] >> (KEY_ESC % 8)) & 1);
    if (ev->type != EV_KEY || ev->value == 2) return; /* autorepeat */
    t = ev_us(ev);
    if (!menu_mode) menu_resolve(t); /* a release that stood long enough ended its hold before this event */
    bit = key_bit(ev->code);
    if (ev->code < KEY_CNT) {
        if (ev->value) down_bits[ev->code / 8] |= (unsigned char)(1u << (ev->code % 8));
        else down_bits[ev->code / 8] &= (unsigned char)~(1u << (ev->code % 8));
    }
    if (ev->value) {
        if (menu_mode) { /* the menu's: queued for it, hidden from the game until released */
            swallow |= bit;
            if (bit && dq_head - dq_tail < sizeof downq / sizeof downq[0]) downq[dq_head++ % (sizeof downq / sizeof downq[0])] = (unsigned short)bit;
        } else if (ev->code == KEY_ESC) { /* MENU */
            if (mh.active) { /* pressed again within MENU_BOUNCE_US of its release, or with no release between */
                mh.pending = 0;
                mh.downs++;
            } else {
                mh.active = mh.downs = 1;
                mh.t0 = t;
                mh.frame0 = cur_frame;
                mh.spoiled = key_down_besides(KEY_ESC, 0); /* another key already down: no menu from this hold */
                if (mh.spoiled) mh.other[mh.n_other++] = 0;
            }
        } else if (mh.active) { /* any other key, POWER and the volume keys included */
            mh.spoiled = 1;
            if (mh.n_other < (int)(sizeof mh.other / sizeof mh.other[0])) mh.other[mh.n_other] = ev->code;
            mh.n_other++;
        }
        held |= bit;
    } else {
        if (ev->code == KEY_ESC && mh.active && !mh.pending && !menu_mode) {
            mh.pending = 1;
            mh.t_up = t;
        }
        held &= ~bit;
        swallow &= ~bit;
    }
}

static void on_signal(int sig) {
    if (quit_signal) {
        signal(sig, SIG_DFL);
        raise(sig);
        return;
    }
    quit_signal = sig;
    alarm(5); /* if no controller read comes to stop the game, SIGALRM's default ends the program */
}

static void catch_signal(int sig) {
    struct sigaction old, sa;
    if (sigaction(sig, NULL, &old) != 0 || old.sa_handler != SIG_DFL) return; /* someone else's */
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(sig, &sa, NULL);
}

static void open_devices(void) {
    int i;
    for (i = 0; i < MAX_DEVS; i++) {
        char path[32], name[64] = "?";
        unsigned char bits[KEY_MAX / 8 + 1];
        unsigned k;
        int fd, clk = CLOCK_MONOTONIC;
        snprintf(path, sizeof path, "/dev/input/event%d", i);
        fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) {
            if (errno != ENOENT) host_log("[keys] %s: %s\n", path, strerror(errno));
            continue;
        }
        ioctl(fd, EVIOCGNAME(sizeof name - 1), name);
        memset(bits, 0, sizeof bits);
        if (ioctl(fd, EVIOCGKEY(sizeof bits), bits) >= 0) { /* keys already held */
            for (k = 0; k < sizeof keys / sizeof keys[0]; k++)
                if (bits[keys[k].code / 8] & (1 << (keys[k].code % 8))) held |= keys[k].bit;
            for (k = 0; k < sizeof down_bits && k < sizeof bits; k++) down_bits[k] |= bits[k];
        }
        if (ioctl(fd, EVIOCSCLOCKID, &clk) == 0) ev_clock = CLOCK_MONOTONIC; /* event times beside clock_gettime's */
        else host_log("[keys] %s: event times stay on the real-time clock\n", path);
        host_log("[keys] %s (%s)\n", path, name);
        fds[n_fds++] = fd;
    }
    if (!n_fds) host_log("[keys] no input device opens: no buttons\n");
    catch_signal(SIGTERM);
    catch_signal(SIGINT);
    catch_signal(SIGHUP);
}

static void read_events(long frame) {
    struct input_event ev[32];
    int i;
    cur_frame = frame;
    if (state == 2) {
        for (;;) {
            if (!have_next) {
                ssize_t n = read(fds[0], &next_ev, sizeof next_ev);
                if (n != (ssize_t)sizeof next_ev) break; /* the end (a partial record is ignored) */
                have_next = 1;
            }
            if (next_ev.input_event_sec > frame) break;
            key_event(&next_ev);
            have_next = 0;
        }
        if (!menu_mode) menu_resolve((long long)frame * 1000000 + 999999); /* the stand-in: the end of this frame */
    } else if (state == 1) {
        struct timespec ts;
        for (i = 0; i < n_fds; i++)
            for (;;) {
                ssize_t n = read(fds[i], ev, sizeof ev), j;
                if (n <= 0) break;
                for (j = 0; j < n / (ssize_t)sizeof ev[0]; j++) key_event(&ev[j]);
            }
        clock_gettime(ev_clock, &ts);
        if (!menu_mode) menu_resolve((long long)ts.tv_sec * 1000000 + ts.tv_nsec / 1000);
    }
}

int host_keys_poll(long frame, int *quit) {
    if (state < 0) {
        const char *file = getenv("PORT_EVDEV"), *play = getenv("PORT_PLAY");
        state = 0;
        if (file && *file) {
            fds[0] = open(file, O_RDONLY | O_CLOEXEC);
            if (fds[0] < 0) host_fatal("[keys] cannot read %s", file);
            n_fds = 1;
            state = 2;
            host_log("[keys] stand-in events from %s\n", file);
        } else if (play && *play && strcmp(play, "0") != 0) {
            open_devices();
            state = 1;
        }
    }
    if (!state) return -1;
    read_events(frame);
    if (quit_signal) {
        static int logged;
        if (!logged++) host_log("[keys] signal %d: quitting\n", (int)quit_signal);
        alarm(5); /* restarted at each read: the five seconds count from the last one */
    }
    *quit = quit_menu || quit_signal;
    return (int)(held & ~swallow);
}

/* The in-game menu's side (port/kit/miyoo_menu.c, through play.c). */
int host_keys_menu_wanted(void) {
    int r = menu_req;
    menu_req = 0;
    return r;
}
void host_keys_menu_mode(int on) {
    menu_mode = on;
    memset(&mh, 0, sizeof mh); /* no hold runs into or out of the menu (or the screen-off pause) */
    dq_head = dq_tail = 0;
}
unsigned host_keys_menu_next(long frame) {
    read_events(frame);
    if (dq_tail == dq_head) return 0;
    return downq[dq_tail++ % (sizeof downq / sizeof downq[0])];
}
void host_keys_quit(void) {
    quit_menu = 1;
    host_log("[keys] EXIT GAME: quitting\n");
}
int host_keys_quit_signal(void) { return quit_signal != 0; }

/* ------------------------------------------------------------------ PORT_RECORD */
static FILE *rec;

static void record_close(void) {
    if (rec) fclose(rec);
    rec = NULL;
}

void host_record_write(const char *text, int flush) {
    static int failed;
    if (!rec && !failed) {
        const char *path = getenv("PORT_RECORD");
        rec = path && *path ? fopen(path, "w") : NULL;
        if (!rec) {
            failed = 1;
            host_log("[record] cannot write %s\n", path ? path : "(PORT_RECORD unset)");
            return;
        }
        atexit(record_close);
    }
    if (!rec) return;
    fputs(text, rec);
    if (flush) fflush(rec);
}
