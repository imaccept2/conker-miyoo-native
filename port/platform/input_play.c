/* Play mode's controller 1 and the pad recorder (called by every controller read, after the scripted pad).
 *
 * PORT_PLAY=1 (the launcher sets it) or PORT_EVDEV=<file> (tests): the Miyoo's keys (host_input.c) replace
 * controller 1's state. The Mini Plus has no analog stick, so the d-pad is the stick:
 *
 *   d-pad         stick, full push (80; a diagonal is 57,57: as long as a straight push)
 *   MENU + d-pad  stick, half push (40; diagonal 28,28): walking, careful steps
 *   A  A          B  B          X  C-up       Y  C-down
 *   L1 C-left     R1 C-right    L2 Z          R2 R          SELECT L      START START
 *   MENU alone    the in-game menu (pressed and released with no other key; play.c, port/kit/miyoo_menu.c):
 *                 RESUME, EXIT GAME (the save is written, then the normal exit)
 * The screen off (play mode, the backlight read by host_play.c's watch): the game is held here until it is on
 * again (play.c, port_play_screen_check).
 *
 * PORT_RECORD=<file>: controller 1's state as the game read it, written in the replay format of
 * port/platform/input_script.c (tools/miyoo/replays/*.txt): one line per change, at the first controller read of
 * a graphics frame (a replay gives every read of a frame the same state); the retrace count follows as a comment.
 * Works with the scripted pad too (the recorder's test: tools/miyoo/record-test.sh).
 */
#include "port.h"

static const struct { u16 key, bits; } map[] = {
    { HOST_KEY_A, A_BUTTON }, { HOST_KEY_B, B_BUTTON }, { HOST_KEY_X, U_CBUTTONS }, { HOST_KEY_Y, D_CBUTTONS },
    { HOST_KEY_L1, L_CBUTTONS }, { HOST_KEY_R1, R_CBUTTONS }, { HOST_KEY_L2, Z_TRIG }, { HOST_KEY_R2, R_TRIG },
    { HOST_KEY_SELECT, L_TRIG }, { HOST_KEY_START, START_BUTTON },
};
#define STICK_FULL 80
#define STICK_HALF 40

/* The replay format's button names, in the N64's bit order. */
static const struct { const char *name; u16 bits; } names[] = {
    { "A", A_BUTTON }, { "B", B_BUTTON }, { "Z", Z_TRIG }, { "START", START_BUTTON },
    { "DU", U_JPAD }, { "DD", D_JPAD }, { "DL", L_JPAD }, { "DR", R_JPAD },
    { "L", L_TRIG }, { "R", R_TRIG },
    { "CU", U_CBUTTONS }, { "CD", D_CBUTTONS }, { "CL", L_CBUTTONS }, { "CR", R_CBUTTONS },
};

static void record(long frame, long vi, u16 b, s8 x, s8 y) {
    char line[160], *p = line, *end = line + sizeof line;
    u16 rest = b;
    unsigned i;
    p += host_snprintf(p, end - p, "%ld ", frame);
    if (!b) p += host_snprintf(p, end - p, "-");
    for (i = 0; i < sizeof names / sizeof names[0]; i++)
        if (b & names[i].bits) {
            p += host_snprintf(p, end - p, "%s%s", rest != b ? "+" : "", names[i].name);
            rest &= ~names[i].bits;
        }
    if (rest) p += host_snprintf(p, end - p, "%s0x%04X", rest != b ? "+" : "", rest);
    host_snprintf(p, end - p, " %d %d # vi %ld\n", x, y, vi);
    host_record_write(line, 0);
}

int port_play_poll(long frame, long vi, u16 *pad_buttons, s8 *pad_x, s8 *pad_y) {
    static int started, keys_on = 1, rec_on, quit;
    static long last_frame = -1, flushed_vi;
    static u16 rec_b;
    static s8 rec_x, rec_y;
    int keys, q = 0;
    if (!started) {
        const char *path = host_getenv("PORT_RECORD");
        started = 1;
        rec_on = path && *path;
        if (rec_on) {
            host_record_write("# PORT_RECORD: controller 1 as the game read it, one line per change (format: "
                              "port/platform/input_script.c; the comment is the retrace count)\n", 1);
            host_log("[record] pad states to %s\n", path);
        }
    }
    port_play_screen_check(frame); /* the screen off: held until it is on again */
    if (keys_on && (keys = host_keys_poll(frame, &q)) >= 0) {
        int s, x = 0, y = 0;
        if (host_keys_menu_wanted()) { /* MENU alone: the menu, modal, inside this controller read */
            port_play_menu(frame);
            keys = host_keys_poll(frame, &q);
        }
        s = keys & HOST_KEY_MENU ? STICK_HALF : STICK_FULL;
        u16 b = 0;
        unsigned i;
        for (i = 0; i < sizeof map / sizeof map[0]; i++)
            if (keys & map[i].key) b |= map[i].bits;
        if (keys & HOST_KEY_RIGHT) x += s;
        if (keys & HOST_KEY_LEFT) x -= s;
        if (keys & HOST_KEY_UP) y += s;
        if (keys & HOST_KEY_DOWN) y -= s;
        if (x && y) { x = x * 57 / 80; y = y * 57 / 80; } /* a diagonal as long as a straight push */
        *pad_buttons = b;
        *pad_x = (s8)x;
        *pad_y = (s8)y;
    } else keys_on = 0;
    if (rec_on && frame != last_frame) {
        last_frame = frame;
        if (*pad_buttons != rec_b || *pad_x != rec_x || *pad_y != rec_y) {
            rec_b = *pad_buttons;
            rec_x = *pad_x;
            rec_y = *pad_y;
            record(frame, vi, rec_b, rec_x, rec_y);
        }
        if (vi - flushed_vi >= 60 || (q && !quit)) { /* on the card within a second, and before a quit */
            host_record_write("", 1);
            flushed_vi = vi;
        }
    }
    if (q) quit = 1;
    return quit;
}
