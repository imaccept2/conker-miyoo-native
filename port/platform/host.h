/* The host services the platform layer uses (port/platform/host_*.c, compiled against glibc). Files that use
 * the game's types (ultra64.h) cannot include host headers, so this interface uses plain C types only. */
#ifndef PORT_HOST_H
#define PORT_HOST_H

/* Logging; host_fatal prints a backtrace and the platform's state (port_dump_state), then exits. */
void host_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void host_fatal(const char *fmt, ...) __attribute__((noreturn, format(printf, 1, 2)));
int host_snprintf(char *buf, unsigned size, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
void host_backtrace(void);
const char *host_getenv(const char *name);
long host_env_long(const char *name, long fallback);
/* Is n in the comma-separated list held by the environment variable (e.g. PORT_SHOT="100,250")? */
int host_env_list_has(const char *name, long n);
double host_cpu_seconds(void);

/* The cartridge: the user's ROM, read only, in N64 byte order. */
/* The ROM in the N64's byte order (host_rom.c): from the path given, else found in the program's folder or
 * /mnt/SDCARD/Roms/N64; exits with a message when there is no US ROM. */
const unsigned char *host_open_rom(const char *path_or_null, unsigned *size);
const char *host_app_dir(char *buf, unsigned size); /* the program's folder, NULL if unknown */
extern const unsigned char *host_rom;
extern unsigned host_rom_size;

/* The N64's float settings (host_fpu.c): host_fpu_set_ftz() sets the ARM's flush-to-zero bit, first thing in
 * main(); every thread calls host_fpu_check(its name) at its entry (it aborts when the bit is clear). */
void host_fpu_set_ftz(void);
void host_fpu_check(const char *thread);

/* Coroutines for the game's threads (ucontext): a context runs entry() on its own stack. */
void *host_ctx_create(void (*entry)(void), unsigned stack_size);
void *host_ctx_main(void);
void host_ctx_switch(void *save_into, void *resume);

/* Files (debug output: pictures, memory dumps, saves). */
int host_write_file(const char *path, const void *data, unsigned size);
int host_read_file(const char *path, void *data, unsigned size);
int host_replace_file(const char *path, const void *data, unsigned size); /* through path.tmp and a rename */

/* Play mode's buttons (host_input.c): the Miyoo's keys, read from evdev without waiting, once per controller read.
 * Active with PORT_PLAY=1 (every /dev/input/event*) or PORT_EVDEV=<file> (a stand-in file of struct input_event
 * records, whose seconds field is the graphics frame at which each record arrives). Returns the HOST_KEY_ bits
 * held (less those pressed inside the in-game menu and not yet released), or -1 when neither is set. *quit becomes 1
 * when the player asks to quit: EXIT GAME in the menu (host_keys_quit), or SIGTERM/SIGINT/SIGHUP. */
enum {
    HOST_KEY_UP = 0x0001, HOST_KEY_DOWN = 0x0002, HOST_KEY_LEFT = 0x0004, HOST_KEY_RIGHT = 0x0008,
    HOST_KEY_A = 0x0010, HOST_KEY_B = 0x0020, HOST_KEY_X = 0x0040, HOST_KEY_Y = 0x0080,
    HOST_KEY_L1 = 0x0100, HOST_KEY_R1 = 0x0200, HOST_KEY_L2 = 0x0400, HOST_KEY_R2 = 0x0800,
    HOST_KEY_SELECT = 0x1000, HOST_KEY_START = 0x2000, HOST_KEY_MENU = 0x4000,
};
int host_keys_poll(long frame, int *quit);
/* The in-game menu (port/kit/miyoo_menu.c): MENU pressed and released alone asked for it (once per press); menu mode
 * on/off (key-downs queued for the menu, hidden from the game); the next queued key-down (a HOST_KEY_ bit, 0: none;
 * stand-in records up to `frame`); EXIT GAME's quit; a quit signal came (host_input.c's own, PORT_EVDEV runs). */
int host_keys_menu_wanted(void);
void host_keys_menu_mode(int on);
unsigned host_keys_menu_next(long frame);
void host_keys_quit(void);
int host_keys_quit_signal(void);
/* PORT_RECORD=<file>: appends text to it (created afresh by the first call); flush: write it out now. */
void host_record_write(const char *text, int flush);

/* Raw deflate (zlib): returns the bytes written, or -1. */

/* Memory of the program's own (outside the game's RAM), kept to the end; host_fatal when there is none. */
void *host_alloc(unsigned size);

void host_exit(int code) __attribute__((noreturn));

/* Play mode (host_play.c; play.c drives it): the real clock, pacing, the screen, quit signals, the log file. */
unsigned long long host_now_ns(void);                  /* CLOCK_MONOTONIC */
void host_wait_until_ns(unsigned long long deadline);  /* until the vsync at the deadline; else a sleep, then yields */
int host_play_quit(void);                              /* SIGTERM, SIGINT or SIGHUP came */
unsigned long long host_tick_last(void);               /* the panel's last vsync (host_play.c; 0: none, or not steady) */
unsigned host_tick_period(void);                       /* the vsyncs' period in ns, averaged */
int host_tick_plan(unsigned long long now, unsigned long long deadline, unsigned long long *until); /* 1: sleep for the vsync */
void host_tick_request(void);                          /* the present thread waits for the next vsync */
unsigned host_play_wakes(void);                        /* sleeps or stops the watch thread has seen (host_play.c) */
int host_play_screen_off(void);                        /* the backlight is off (the watch thread reads it, 4 a second) */
void host_play_frame(unsigned vis, unsigned render_us); /* a frame shown: its retraces and its drawing (the clock's auto) */
void host_sleep_ms(unsigned ms);
void host_play_open(void);                             /* quit signals and watchdog, /dev/fb0 (PORT_FB: a file) */
void host_screen_present(const unsigned *xrgb, int w, int h, long frame);
int host_screen_last(unsigned *xrgb, int max_pixels, int *w, int *h); /* the last picture handed over; 0: none */
int host_screen_is_open(void);                         /* the screen opened (host_play_open found one) */
void host_screen_stats(unsigned *shown, unsigned *replaced, double *blit_ms, double *flip_ms); /* since the last call */
void host_screen_close(void);                          /* the clean path: the framebuffer's mode and page back */
void host_screen_emergency(void);                      /* the same from host_fatal or a signal: no waiting */
void host_log_open(void);                              /* PORT_LOG=<file>: stderr into it */
int host_mem_kb(unsigned *rss, unsigned *hwm);         /* VmRSS, VmHWM */

/* The in-game menu (port/kit/miyoo_menu.c, host side): modal over the paused game; 1 when EXIT GAME was chosen. */
int miyoo_menu_run(long frame);
/* A message instead of the game (the same file; host_rom.c: no US ROM): in play mode it opens the screen and the
 * keys, shows the text wrapped and waits for a button, a quit signal or max_seconds; headless it does nothing. */
void miyoo_message_show(const char *text, int max_seconds);

/* Called by the platform: the per-run state dump for host_fatal. */
void port_dump_state(void);
#endif
