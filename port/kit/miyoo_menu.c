/**
 * Miyoo Mini in-game menu (MENU button), on a 640x480 screen. From the miyoo64 port kit (MIT, port/kit/LICENSE;
 * goldeneye-007/port/kit/platform/miyoo_menu.c at the commit in port/kit/README.md), adapted for this port: no SDL.
 * The kit's drawing (an 8x8 bitmap font, miyoo_font.h, scaled up, over a dimmed snapshot of the last game frame),
 * its colours, panel and navigation are unchanged; what differs:
 *   - surfaces are plain XRGB buffers; the picture goes to the screen through host_play.c's present thread
 *     (host_screen_present at 640x480, turned 180 degrees there as every frame is), the backdrop comes from
 *     host_screen_last (the renderer's 320x240 picture, doubled here as the kit does);
 *   - keys come from host_input.c (host_keys_menu_next: the key-downs pressed while the menu is open, which the game
 *     never sees; key-ups reach the game as they happen: the kit's B6);
 *   - items for this phase: RESUME and EXIT GAME (no save states yet; volume and brightness stay the OS's, as in the
 *     kit's Miyoo menu). EXIT GAME asks ARE YOU SURE? (A) first, as the kit does, then the clean exit play mode has
 *     (the save written, the screen restored);
 *   - the game is paused by its caller (play.c: the virtual clock held, the sound stepped down to silence);
 *   - miyoo_message_show (ours, with the kit's font and colours): a message instead of the game when no US ROM
 *     is found (host_rom.c), on a plain background, until a button is pressed or a time is up.
 * Keys: up/down choose, A (or START) activates (twice where it asks "Are you sure?"), B backs out of a question or
 * resumes, MENU resumes. A quit signal (the OS ending the game) closes the menu: the game loop then quits and saves.
 * Tests: PORT_MENU_SHOT=1 writes every picture the menu shows to PORT_OUT/menu_<n>.ppm (as composed, not turned).
 * With the PORT_EVDEV stand-in, the menu's n-th turn reads the records up to frame + 1 + n (its turns are 30 a second).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "host.h"
#include "miyoo_font.h"

#define SCREEN_W 640
#define SCREEN_H 480
#define FPS_MENU 30

typedef struct { uint32_t *pixels; int w, h, pitch; } Surf; /* XRGB, pitch in bytes (the kit's SDL_Surface) */

enum { I_RESUME, I_EXIT, I_COUNT };
static const char *ITEM[I_COUNT] = { "RESUME", "EXIT GAME" };
#define TITLE "CONKER'S BAD FUR DAY"

static Surf sBackupS, sDrawS, *sBackup, *sDraw; /* dimmed frozen frame, compose */
static uint32_t *sRaw;                          /* the frame itself, shown again on RESUME */
static int sRawW, sRawH, sRawOk, sInited, sShotN, sShot = -1;

static const uint32_t C_TEXT = 0xFFECECECu, C_DIM = 0xFF808080u, C_SEL = 0xFFFFC040u, C_PANEL = 0xFF101418u,
                      C_EDGE = 0xFF505860u;

/// -------- drawing (32-bit 0xAARRGGBB surfaces) --------
static void fill(Surf *s, int x, int y, int w, int h, uint32_t c) {
    for (int yy = y < 0 ? 0 : y; yy < y + h && yy < s->h; yy++) {
        uint32_t *row = (uint32_t *)((uint8_t *)s->pixels + yy * s->pitch);
        for (int xx = x < 0 ? 0 : x; xx < x + w && xx < s->w; xx++) row[xx] = c;
    }
}

/* Text with its top-left at x, y, each font pixel k x k screen pixels. */
static void text_at(Surf *s, int x, int y, int k, const char *t, uint32_t c) {
    for (; *t; t++, x += 8 * k) {
        const unsigned ch = (unsigned char)*t;
        if (ch < 0x20 || ch > 0x7E) continue;
        const uint8_t *g = kMiyooFont[ch - 0x20];
        for (int gy = 0; gy < 8; gy++)
            for (int gx = 0; gx < 8; gx++) {
                if (!(g[gy] & (1u << gx))) continue;
                for (int dy = 0; dy < k; dy++) {
                    const int yy = y + gy * k + dy;
                    if (yy < 0 || yy >= s->h) continue;
                    uint32_t *row = (uint32_t *)((uint8_t *)s->pixels + yy * s->pitch);
                    for (int dx = 0; dx < k; dx++) {
                        const int xx = x + gx * k + dx;
                        if (xx < 0 || xx >= s->w) continue;
                        row[xx] = c;
                    }
                }
            }
    }
}
static int text_w(const char *t, int k) { return (int)strlen(t) * 8 * k; }
static void text_centered(Surf *s, int cy, int k, const char *t, uint32_t c) {
    text_at(s, (s->w - text_w(t, k)) / 2, cy - 4 * k, k, t, c);
}

static int menu_init(void) {
    if (sInited) return 1;
    sBackupS = (Surf){ host_alloc(SCREEN_W * SCREEN_H * 4), SCREEN_W, SCREEN_H, SCREEN_W * 4 };
    sDrawS = (Surf){ host_alloc(SCREEN_W * SCREEN_H * 4), SCREEN_W, SCREEN_H, SCREEN_W * 4 };
    sRaw = host_alloc(SCREEN_W * SCREEN_H * 4);
    sBackup = &sBackupS;
    sDraw = &sDrawS;
    sInited = 1;
    return 1;
}

/* The last game frame, dimmed to 40%, doubled to the screen. */
static void snapshot_game_frame(void) {
    int w = 0, h = 0;
    sRawOk = host_screen_last(sRaw, SCREEN_W * SCREEN_H, &w, &h);
    sRawW = w;
    sRawH = h;
    const uint32_t *fb = sRawOk ? sRaw : NULL;
    for (int y = 0; y < SCREEN_H; y++) {
        uint32_t *dst = (uint32_t *)((uint8_t *)sBackup->pixels + y * sBackup->pitch);
        if (!fb || w <= 0 || h <= 0) { memset(dst, 0, SCREEN_W * 4); continue; }
        const uint32_t *src = fb + (y * h / SCREEN_H) * w;
        for (int x = 0; x < SCREEN_W; x++) {
            const uint32_t p = src[x * w / SCREEN_W];
            dst[x] = 0xFF000000u | (((p >> 16 & 0xFF) * 2 / 5) << 16) | (((p >> 8 & 0xFF) * 2 / 5) << 8) | ((p & 0xFF) * 2 / 5);
        }
    }
}

static void panel(Surf *s, int x, int y, int w, int h) {
    fill(s, x - 2, y - 2, w + 4, h + 4, C_EDGE);
    fill(s, x, y, w, h, C_PANEL);
}

static void compose_menu(int cur, int confirm) {
    memcpy(sDraw->pixels, sBackup->pixels, (size_t)SCREEN_H * sBackup->pitch);
    const int pw = 420, ph = 236, px = (sDraw->w - pw) / 2, py = (sDraw->h - ph) / 2; /* centred */
    panel(sDraw, px, py, pw, ph);
    text_centered(sDraw, py + 34, 2, TITLE, C_TEXT); /* the kit's title is 3x; this name needs 2x to fit */
    fill(sDraw, px + 30, py + 62, pw - 60, 2, C_EDGE);
    for (int i = 0; i < I_COUNT; i++) {
        const int cy = py + 100 + i * 44;
        if (i == cur) fill(sDraw, px + 20, cy - 18, pw - 40, 36, 0xFF283038u);
        text_centered(sDraw, cy, 3, ITEM[i], i == cur ? C_SEL : C_TEXT);
    }
    const int info_y = py + ph - 44;
    if (cur == I_EXIT && confirm) text_centered(sDraw, info_y, 2, "ARE YOU SURE? (A)", C_SEL);
    else text_centered(sDraw, info_y, 2, "A: SELECT   B/MENU: BACK", C_DIM);
}

static void dump_ppm(const Surf *s, const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", s->w, s->h);
    for (int y = 0; y < s->h; y++) {
        const uint32_t *row = (const uint32_t *)((const uint8_t *)s->pixels + y * s->pitch);
        for (int x = 0; x < s->w; x++) {
            const uint8_t rgb[3] = { (uint8_t)(row[x] >> 16), (uint8_t)(row[x] >> 8), (uint8_t)row[x] };
            fwrite(rgb, 1, 3, f);
        }
    }
    fclose(f);
}

static void show(void) {
    host_screen_present(sDraw->pixels, SCREEN_W, SCREEN_H, -1); /* the present thread turns it, as every frame */
    if (sShot < 0) sShot = host_env_long("PORT_MENU_SHOT", 0) > 0;
    if (sShot) {
        char path[600];
        const char *dir = host_getenv("PORT_OUT");
        snprintf(path, sizeof path, "%s/menu_%03d.ppm", dir && *dir ? dir : "/tmp", sShotN++);
        dump_ppm(sDraw, path);
        host_log("[menu] picture -> %s\n", path);
    }
}

static void sleep_until(unsigned long long t) {
    const unsigned long long now = host_now_ns();
    if (now >= t) return;
    struct timespec ts = { (time_t)((t - now) / 1000000000ull), (long)((t - now) % 1000000000ull) };
    nanosleep(&ts, NULL);
}

/// -------- the menu (play.c's port_play_menu) --------
int miyoo_menu_run(long frame) {
    int cur = I_RESUME, confirm = 0, running = 1, dirty = 1, exiting = 0;
    long tick = 0;
    if (!menu_init()) return 0;
    snapshot_game_frame();
    host_keys_menu_mode(1);
    host_log("[menu] open at frame %ld\n", frame);
    while (running) {
        const unsigned long long t0 = host_now_ns();
        unsigned k;
        if (host_play_quit() || host_keys_quit_signal()) break; /* the OS ends the game: back to the game loop, which saves */
        while (running && (k = host_keys_menu_next(frame + 1 + tick)) != 0) {
            switch (k) {
            case HOST_KEY_MENU:
                running = 0;
                break;
            case HOST_KEY_B:
                if (confirm) { confirm = 0; dirty = 1; }
                else running = 0;
                break;
            case HOST_KEY_DOWN:
                cur = (cur + 1) % I_COUNT; confirm = 0; dirty = 1;
                break;
            case HOST_KEY_UP:
                cur = (cur + I_COUNT - 1) % I_COUNT; confirm = 0; dirty = 1;
                break;
            case HOST_KEY_A:
            case HOST_KEY_START:
                if (cur == I_RESUME) running = 0;
                else if (cur == I_EXIT) {
                    if (confirm) { exiting = 1; running = 0; }
                    else { confirm = 1; dirty = 1; }
                }
                break;
            default:
                break;
            }
        }
        if (dirty && running) { compose_menu(cur, confirm); show(); dirty = 0; }
        tick++;
        if (running) sleep_until(t0 + 1000000000ull / FPS_MENU);
    }
    host_keys_menu_mode(0);
    if (exiting) host_keys_quit();
    else if (sRawOk) host_screen_present(sRaw, sRawW, sRawH, -1); /* the game's own picture again, undimmed */
    host_log("[menu] closed after %ld turns: %s\n", tick, exiting ? "EXIT GAME" : "resume");
    return exiting;
}

/// -------- a message instead of the game (host_rom.c: no US ROM found) --------
/* The game has not started, so the screen and the keys are opened here (play mode only: headless, nothing is
 * shown and the log has the text). A plain background, the game's title, `text` wrapped to the screen at the
 * spaces (a "\n" ends a line, so "\n\n" leaves a blank one; the first line in the selection colour) and a hint
 * line; shown until any button is pressed, a quit signal comes or max_seconds pass. The caller's host_exit closes
 * the screen. Pictures to PORT_OUT with PORT_MENU_SHOT=1, as the menu's. */
#define MSG_K 2                                                /* the text's scale: 16-pixel glyphs */
#define MSG_MARGIN 32
#define MSG_COLS ((SCREEN_W - 2 * MSG_MARGIN) / (8 * MSG_K))  /* 36 characters a line */
#define MSG_LINES 17
#define MSG_TOP 76
#define MSG_LINE_H 20

/* Wraps text into at most max lines of MSG_COLS characters at the spaces. A word longer than a line (a SHA-1) is
 * cut into pieces as equal as can be, the first after a short word on the same line. Returns the number of lines. */
static void line_done(char lines[][MSG_COLS + 1], int *n, int *len, int max) {
    while (*len && lines[*n][*len - 1] == ' ') (*len)--;
    lines[(*n)++][*len] = 0;
    *len = 0;
    if (*n < max) lines[*n][0] = 0;
}
static int wrap_text(const char *text, char lines[][MSG_COLS + 1], int max) {
    int n = 0, len = 0;
    lines[0][0] = 0;
    while (*text && n < max) {
        if (*text == '\n') {
            line_done(lines, &n, &len, max);
            text++;
            continue;
        }
        if (*text == ' ') {
            if (len && len < MSG_COLS) lines[n][len++] = ' ';
            text++;
            continue;
        }
        const char *end = text;
        while (*end && *end != ' ' && *end != '\n') end++;
        const int wl = (int)(end - text);
        if (wl <= MSG_COLS) { /* on this line if it fits, else on the next */
            if (len + wl > MSG_COLS) {
                line_done(lines, &n, &len, max);
                if (n >= max) break;
            }
            memcpy(lines[n] + len, text, (size_t)wl);
            len += wl;
            lines[n][len] = 0;
        } else {
            const int fresh = (wl + MSG_COLS - 1) / MSG_COLS; /* the pieces from a line of its own */
            int room = MSG_COLS - len, pieces = 1 + (wl - room + MSG_COLS - 1) / MSG_COLS, at = 0;
            if (len && (pieces > fresh || room < MSG_COLS / 2)) {
                line_done(lines, &n, &len, max);
                if (n >= max) break;
                room = MSG_COLS;
                pieces = fresh;
            }
            while (at < wl && n < max) {
                int l = (wl - at + pieces - 1) / (pieces > 0 ? pieces : 1);
                if (l > room) l = room;
                memcpy(lines[n] + len, text + at, (size_t)l);
                len += l;
                lines[n][len] = 0;
                at += l;
                pieces--;
                if (at < wl) {
                    line_done(lines, &n, &len, max);
                    room = MSG_COLS;
                }
            }
        }
        text = end;
    }
    if (n < max && (len || n == 0)) line_done(lines, &n, &len, max);
    return n;
}

void miyoo_message_show(const char *text, int max_seconds) {
    char lines[MSG_LINES][MSG_COLS + 1];
    int n, quit = 0, pressed = 0;
    long tick = 0;
    unsigned long long t0;
    if (host_env_long("PORT_PLAY", 0) <= 0) return; /* headless: the log has the text */
    host_play_open();                                /* the screen and the quit signals (host_play.c) */
    if (!host_screen_is_open() || !menu_init()) return;
    host_keys_poll(0, &quit);                        /* opens the keys; those held at the start do not count */
    host_keys_menu_mode(1);                          /* the key-downs from here on are queued for us */
    n = wrap_text(text, lines, MSG_LINES);
    fill(sDraw, 0, 0, SCREEN_W, SCREEN_H, C_PANEL);
    text_centered(sDraw, 40, 3, TITLE, C_TEXT);
    fill(sDraw, MSG_MARGIN, 60, SCREEN_W - 2 * MSG_MARGIN, 2, C_EDGE);
    for (int i = 0; i < n; i++) text_at(sDraw, MSG_MARGIN, MSG_TOP + i * MSG_LINE_H, MSG_K, lines[i], i == 0 ? C_SEL : C_TEXT);
    text_centered(sDraw, SCREEN_H - 28, 2, "ANY BUTTON: BACK TO THE MENU", C_DIM);
    show();
    host_log("[rom] the message is on the screen (%d lines) until a button is pressed or %d s pass\n", n, max_seconds);
    t0 = host_now_ns();
    while (!(quit = host_play_quit()) && !(pressed = host_keys_menu_next(tick) != 0) &&
           host_now_ns() - t0 < (unsigned long long)max_seconds * 1000000000ull) {
        tick++;
        sleep_until(t0 + (unsigned long long)tick * (1000000000ull / FPS_MENU));
    }
    host_keys_menu_mode(0);
    host_log("[rom] message closed after %.1f s: %s\n", (host_now_ns() - t0) / 1e9,
             quit ? "a quit signal" : pressed ? "a button" : "the time is up");
}
