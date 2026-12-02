/* Our own volume indicator (play mode). Onion's keymon draws its volume bar straight into the framebuffer, on the
 * page shown at that moment, and redraws it for 2 s after its last volume event; our present thread flips to a
 * freshly drawn page 20 to 30 times a second, so keymon's bar flickered. This one is drawn into every page we show
 * for SHOW_NS after the last volume key event, in the in-game menu's look (port/kit/miyoo_menu.c: its colours, the
 * kit's 8x8 font), so it is steady. It costs one clock read per shown frame while hidden, and it never touches the
 * game's picture in RAM, the renderer or the shots (only the page, after the blit).
 *
 * The level comes from where the OS keeps it, read again every READ_NS while the bar shows:
 *   - the audio driver: keymon sets the volume with MI_AO ioctls on /dev/mi_ao (read from its ARM code,
 *     2026-11-29: GETVOLUME 0xC008690C, then SETVOLUME 0x4008690B with level 0..20 as
 *     round(48 * log10(level + 1)) - 60 dB, 0 and mute as -60; the Mini v4, model 285, 57 * level / 20 - 60).
 *     We only GET (the same call keymon makes before each change) and take the nearest level. The level in
 *     /mnt/SDCARD/system.json ("vol") is what keymon loads at boot and saves later (standby, power-off), not on
 *     each key, so it can be stale while a game runs.
 *   - PORT_VOLUME_STATE=<file>: a stand-in for tests (the level 0..20 as text).
 * Keymon changes the volume on a key's release and on autorepeat, a few milliseconds after the event we see, so the
 * bar re-reads the level until it hides. With MENU held keymon changes the brightness instead: no bar then.
 * Keymon's own bar cannot be switched off without changing an Onion setting (Tweaks: its meter width 0); its edge
 * meter (config/display/meterWidth pixels wide, the panel's left edge, full height) is drawn over in our frames by
 * a meter of the same shape (PORT_VOLUME_METER=<pixels> overrides the width, for tests; none in keymon's panel mode,
 * config/.osdPanel).
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "host.h"
#include "host_volume_osd.h"
#include "../kit/miyoo_font.h"

#define KEY_VOLUMEDOWN_CODE 114
#define KEY_VOLUMEUP_CODE 115
#define SHOW_NS 2100000000ull /* keymon's bar lasts 2 s after its last event: ours outlasts it, so it is covered */
#define READ_NS 40000000ull
#define LEVEL_MAX 20
#define MI_AO_GETVOLUME 0xC008690Cu
#define ONION_CONFIG "/mnt/SDCARD/.tmp_update/config/"

#define W 640
#define H 480
static const uint32_t C_TEXT = 0xFFECECECu, C_SEL = 0xFFFFC040u, C_PANEL = 0xFF101418u, C_EDGE = 0xFF505860u,
                      C_OFF = 0xFF283038u; /* the menu's colours; C_OFF is its selection bar */

static unsigned long long sLastEv; /* host_now_ns of the last volume event (0: none yet); written by any thread */
static unsigned long long sReadNs;
static int sInit, sShowing, sLevel = -1, sDb, sMeterW, sModel;
static const char *sStandIn;

void host_volume_key(int code, int value, int menu_down) {
    if (code != KEY_VOLUMEUP_CODE && code != KEY_VOLUMEDOWN_CODE) return;
    (void)value; /* press, release and autorepeat alike: keymon acts on release and repeat, shows on press */
    if (menu_down) return;
    __atomic_store_n(&sLastEv, host_now_ns(), __ATOMIC_RELAXED);
}

static int read_int_file(const char *path, int fallback) {
    char b[32];
    int fd = open(path, O_RDONLY | O_CLOEXEC), n;
    if (fd < 0) return fallback;
    n = (int)read(fd, b, sizeof b - 1);
    close(fd);
    if (n <= 0) return fallback;
    b[n] = 0;
    return atoi(b);
}

static void init_once(void) {
    const char *m = host_getenv("PORT_VOLUME_METER");
    sInit = 1;
    sStandIn = host_getenv("PORT_VOLUME_STATE");
    if (sStandIn && !*sStandIn) sStandIn = NULL;
    sModel = read_int_file("/tmp/deviceModel", 354);
    if (m && *m) sMeterW = atoi(m);
    else if (access(ONION_CONFIG ".osdPanel", F_OK) == 0) sMeterW = 0; /* keymon draws a panel, not the edge meter */
    else sMeterW = read_int_file(ONION_CONFIG "display/meterWidth", 0);
    if (sMeterW < 0) sMeterW = 0;
    if (sMeterW > 32) sMeterW = 32;
}

/* keymon's dB for a level (its setVolume), clamped as its setVolumeRaw clamps */
static int level_db(int v) {
    int raw = v <= 0 ? 0 : sModel == 285 ? 57 * v / 20 : (int)lround(48.0 * log10((double)v + 1.0));
    raw -= 60;
    return raw < -60 ? -60 : raw > 30 ? 30 : raw;
}

/* The level now (0..LEVEL_MAX), or -1; *db the driver's value (stand-in: the level's). */
static int read_level(int *db) {
    if (sStandIn) {
        int v = read_int_file(sStandIn, -1);
        if (v < 0) return -1;
        if (v > LEVEL_MAX) v = LEVEL_MAX;
        *db = level_db(v);
        return v;
    }
    int fd = open("/dev/mi_ao", O_RDWR | O_CLOEXEC);
    if (fd < 0) return -1;
    int32_t vol[2] = { 0, 0 }; /* AO device 0, its volume in dB */
    uint64_t arg[2] = { sizeof vol, (uintptr_t)vol };
    const int r = ioctl(fd, MI_AO_GETVOLUME, arg);
    close(fd);
    if (r < 0) return -1;
    *db = vol[1];
    int best = 0;
    for (int v = 1; v <= LEVEL_MAX; v++)
        if (abs(level_db(v) - vol[1]) < abs(level_db(best) - vol[1])) best = v;
    return best;
}

/* drawing in the maintainer's coordinates (x right, y down as the panel is seen); the page is turned 180 degrees */
static void fill(uint8_t *pg, int line, int x, int y, int w, int h, uint32_t c) {
    for (int yy = y < 0 ? 0 : y; yy < y + h && yy < H; yy++) {
        uint32_t *row = (uint32_t *)(pg + (size_t)(H - 1 - yy) * line);
        for (int xx = x < 0 ? 0 : x; xx < x + w && xx < W; xx++) row[W - 1 - xx] = c;
    }
}

static void text(uint8_t *pg, int line, int x, int y, int k, const char *t, uint32_t c) {
    for (; *t; t++, x += 8 * k) {
        const unsigned ch = (unsigned char)*t;
        if (ch < 0x20 || ch > 0x7E) continue;
        const uint8_t *g = kMiyooFont[ch - 0x20];
        for (int gy = 0; gy < 8; gy++)
            for (int gx = 0; gx < 8; gx++)
                if (g[gy] & (1u << gx)) fill(pg, line, x + gx * k, y + gy * k, k, k, c);
    }
}

void host_volume_draw(uint8_t *page, int line, int game_frame) {
    const unsigned long long last = __atomic_load_n(&sLastEv, __ATOMIC_RELAXED);
    if (!last) return;
    const unsigned long long now = host_now_ns();
    if (now - last > SHOW_NS) {
        sShowing = 0;
        return;
    }
    if (!game_frame) return;
    if (!sInit) init_once();
    if (!sShowing || now - sReadNs >= READ_NS) {
        int db = 0;
        const int v = read_level(&db);
        sReadNs = now;
        if (!sShowing || v != sLevel || db != sDb)
            host_log("[vol] %s: level %d of %d (%s %d dB)\n", sShowing ? "changed" : "shown", v, LEVEL_MAX,
                     sStandIn ? "stand-in" : "mi_ao", db);
        sLevel = v;
        sDb = db;
        sShowing = 1;
    }
    const int lv = sLevel < 0 ? 0 : sLevel;

    /* over keymon's edge meter: the same shape, filled from the bottom */
    if (sMeterW > 0) {
        const int fh = H * lv / LEVEL_MAX;
        fill(page, line, 0, 0, sMeterW, H - fh, C_PANEL);
        fill(page, line, 0, H - fh, sMeterW, fh, C_SEL);
    }
    /* the panel: VOL, 20 segments from the bottom, the number */
    const int pw = 56, ph = 232, px = sMeterW + 8, py = (H - ph) / 2;
    fill(page, line, px - 2, py - 2, pw + 4, ph + 4, C_EDGE);
    fill(page, line, px, py, pw, ph, C_PANEL);
    text(page, line, px + 4, py + 10, 2, "VOL", C_TEXT);
    for (int i = 0; i < LEVEL_MAX; i++)
        fill(page, line, px + 10, py + 36 + (LEVEL_MAX - 1 - i) * 8, pw - 20, 6, i < lv ? C_SEL : C_OFF);
    char num[8];
    if (sLevel < 0) snprintf(num, sizeof num, "?");
    else snprintf(num, sizeof num, "%d", sLevel);
    text(page, line, px + (pw - 16 * (int)strlen(num)) / 2, py + 206, 2, num, C_TEXT);
}
