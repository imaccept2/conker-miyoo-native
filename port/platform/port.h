/* Shared declarations of the platform layer's N64-side files (they use the game's types). */
#ifndef PORT_PORT_H
#define PORT_PORT_H

#include <ultra64.h>
#include "host.h"

/* The N64's CPU counter runs at 46,875,000 ticks a second; a retrace (NTSC) every 1/60 s. */
#define PORT_TICKS_PER_SEC 46875000ull
#define PORT_TICKS_PER_VI (PORT_TICKS_PER_SEC / 60)

/* ---- os_sched.c: threads, virtual time, events, message queues */
extern u64 gPortNow;           /* virtual time, in CPU-counter ticks */
extern long gPortViCount;      /* retraces so far */
extern long gPortViLimit;      /* stop after this many retraces (0: never) */
enum { PORT_EV_MSG = 1, PORT_EV_VI, PORT_EV_AI, PORT_EV_WAKE, PORT_EV_DRAWN };
void port_event_add(u64 when, int kind, void *a, void *b, u64 interval, void *key);
void port_event_cancel(int kind, void *key);
void port_post_later(OSMesgQueue *mq, OSMesg msg, u64 delay);
int port_send(OSMesgQueue *mq, OSMesg msg); /* non-blocking, from "interrupts": -1 when full */
OSMesgQueue *port_event_queue(int event, OSMesg *msg);
void port_resched(void);
void port_sleep_ticks(u64 ticks);
void port_stop(void);
void port_clock_read(void);
OSThread *port_current_thread(void);

/* ---- os_dev.c: the devices */
void port_dev_init(void);
void port_vi_tick(void);
void port_ai_tick(void);
void port_report(void);
void port_rom_copy(void *dst, u32 romAddr, u32 size);
extern int gPortDrawAsync;    /* PORT_ASYNC_DRAW: graphics tasks drawn on the render thread (decided at the first) */
void port_gfx_poll(void);     /* play mode, each scheduling pass: a task the render thread drew gets its DP done */
void port_gfx_drawn(void);    /* headless, PORT_EV_DRAWN: wait for the render thread before the DP done message */
u32 port_rom_word(u32 romAddr);

/* ---- play.c: play mode (PORT_PLAY=1): real time, every frame drawn and shown */
extern int gPortPlay;
void port_play_init(void);
void port_play_close(void);
void port_play_sync(void);     /* virtual time up to real time */
int port_play_wait(u64 when);  /* every thread waits: the real clock up to virtual time `when` (1: woken early by
                                * the render thread, a task drawn) */
void port_play_swap(void *fb); /* osViSwapBuffer */
void port_play_vi(void);       /* each retrace */
void port_play_menu(long frame); /* the in-game menu over the paused game (MENU alone) */
void port_play_screen_check(long frame); /* the screen off (the backlight): the game held until it is on again */

/* ---- input_script.c: PORT_INPUT=<file>, scripted controller input for replays */
void port_input_poll(long frame, u16 *pad_buttons, s8 *pad_x, s8 *pad_y);

/* ---- input_play.c: PORT_PLAY / PORT_EVDEV, the Miyoo's buttons as controller 1; PORT_RECORD, the states written
 * down as a replay. Returns 1 once the player has asked to quit. */
int port_play_poll(long frame, long vi, u16 *pad_buttons, s8 *pad_x, s8 *pad_y);

/* ---- boot.c */
void port_boot_main(void);

/* ---- romdata.c: data still taken from the ROM, converted to the host's byte order */
void port_convert_rom_data(void);

/* ---- byte order */
static inline u32 port_bswap32(u32 x) { return __builtin_bswap32(x); }
static inline u16 port_bswap16(u16 x) { return __builtin_bswap16(x); }
void port_swap32(void *p, u32 bytes);
void port_swap16(void *p, u32 bytes);
static inline u32 port_be32(const void *p) {
    const u8 *b = (const u8 *)p;
    return ((u32)b[0] << 24) | ((u32)b[1] << 16) | ((u32)b[2] << 8) | b[3];
}
static inline u16 port_be16(const void *p) {
    const u8 *b = (const u8 *)p;
    return (u16)((b[0] << 8) | b[1]);
}

/* ---- conversion bookkeeping (convert.c): a block of loaded data is converted once */
int port_mark_converted(const void *p);

void port_unimplemented(const char *name) __attribute__((noreturn));
#endif
