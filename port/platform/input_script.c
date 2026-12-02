/* Scripted controller input: PORT_INPUT=<file> replaces controller 1 with the states a plain-text script gives,
 * so a replay drives the game the same way on every run. The reference runtime reads the same files with
 * RT_INPUT=<file> (tools/miyoo/ref-patches/rt-input.patch); both apply a state at the same point of the same
 * frame, so one script gives the same game on both sides. Scripts live in tools/miyoo/replays/.
 *
 * Format, one state per line:
 *
 *     <frame> <buttons> [<stick x> <stick y>]
 *
 *   frame    the graphics frame at which the state starts: the number of graphics tasks started so far, the
 *            count PORT_SHOT and RT_SHOT use. Every controller read made after the frame-th graphics task has
 *            started (and before the next line's frame) returns this state. Frames must increase from line
 *            to line. Before the first line: no buttons, stick centred.
 *   buttons  "-" or 0 for none, or names joined by "+": A B Z START L R DU DD DL DR (the cross) CU CD CL CR
 *            (the C buttons), or a number in the N64's button bits (0x1000 is START, 0x9000 is A+START).
 *            Names and numbers can be mixed ("A+0x0010"); names ignore case.
 *   stick x, stick y  -128..127 (a real stick reads about -80..80; up and right are positive); default 0 0.
 *
 * "#" starts a comment; blank lines are ignored. A state holds until the next line, so a press needs a line
 * that starts it and one that ends it:
 *
 *     # press START for 4 frames at frame 200
 *     200 START 0 0
 *     204 -     0 0
 *
 * Each state is logged when the game first reads it ("[input] frame F: buttons B stick X Y"), so the two
 * runtimes' logs show where each state reached the game.
 */
#include "port.h"

#define MAX_LINES 4096
#define MAX_BYTES (256 * 1024)

static struct { long frame; u16 buttons; s8 x, y; } lines[MAX_LINES];
static int n_lines, loaded, cur = -1;
static char text[MAX_BYTES + 1];

static const struct { const char *name; u16 bits; } names[] = {
    { "A", A_BUTTON }, { "B", B_BUTTON }, { "Z", Z_TRIG }, { "START", START_BUTTON },
    { "DU", U_JPAD }, { "DD", D_JPAD }, { "DL", L_JPAD }, { "DR", R_JPAD },
    { "L", L_TRIG }, { "R", R_TRIG },
    { "CU", U_CBUTTONS }, { "CD", D_CBUTTONS }, { "CL", L_CBUTTONS }, { "CR", R_CBUTTONS },
};

static int is_space(char c) { return c == ' ' || c == '\t' || c == '\r'; }
static char upper(char c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }

/* A number (decimal, or hex after 0x) from s..e; returns 0 when it is not one. */
static int number(const char *s, const char *e, long *out) {
    long v = 0, sign = 1, base = 10;
    if (s < e && (*s == '-' || *s == '+')) { if (*s == '-') sign = -1; s++; }
    if (e - s > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { base = 16; s += 2; }
    if (s >= e) return 0;
    for (; s < e; s++) {
        int d = *s >= '0' && *s <= '9' ? *s - '0' : upper(*s) >= 'A' && upper(*s) <= 'F' ? upper(*s) - 'A' + 10 : 99;
        if (d >= base) return 0;
        v = v * base + d;
    }
    *out = v * sign;
    return 1;
}

static int buttons(const char *s, const char *e, u16 *out) {
    u16 bits = 0;
    if (e - s == 1 && *s == '-') { *out = 0; return 1; }
    while (s < e) {
        const char *t = s;
        long v;
        unsigned i;
        while (t < e && *t != '+') t++;
        if (number(s, t, &v)) bits |= (u16)v;
        else {
            for (i = 0; i < sizeof names / sizeof names[0]; i++) {
                const char *n = names[i].name, *p = s;
                while (*n && p < t && upper(*p) == *n) { n++; p++; }
                if (!*n && p == t) break;
            }
            if (i == sizeof names / sizeof names[0]) return 0;
            bits |= names[i].bits;
        }
        s = t < e ? t + 1 : t;
    }
    *out = bits;
    return 1;
}

static void load(const char *path) {
    int size = host_read_file(path, text, MAX_BYTES), line_no = 0;
    char *p = text, *end;
    if (size < 0) host_fatal("[input] cannot read %s", path);
    if (size == MAX_BYTES) host_fatal("[input] %s: larger than %d bytes", path, MAX_BYTES);
    end = text + size;
    *end = '\n';
    while (p < end) {
        const char *f[4], *fe[4];
        int n = 0;
        long frame, x = 0, y = 0;
        u16 b;
        line_no++;
        while (p < end && *p != '\n' && *p != '#') {
            while (is_space(*p)) p++;
            if (*p == '\n' || *p == '#') break;
            if (n == 4) host_fatal("[input] %s:%d: more than 4 fields", path, line_no);
            f[n] = p;
            while (!is_space(*p) && *p != '\n' && *p != '#') p++;
            fe[n++] = p;
        }
        while (*p != '\n') p++;
        p++;
        if (n == 0) continue;
        if ((n != 2 && n != 4) || !number(f[0], fe[0], &frame) || frame < 0 || !buttons(f[1], fe[1], &b)
            || (n == 4 && (!number(f[2], fe[2], &x) || !number(f[3], fe[3], &y))) || x < -128 || x > 127 || y < -128
            || y > 127)
            host_fatal("[input] %s:%d: expected <frame> <buttons> [<stick x> <stick y>]", path, line_no);
        if (n_lines && frame <= lines[n_lines - 1].frame)
            host_fatal("[input] %s:%d: frame %ld does not follow frame %ld", path, line_no, frame, lines[n_lines - 1].frame);
        if (n_lines == MAX_LINES) host_fatal("[input] %s: more than %d lines", path, MAX_LINES);
        lines[n_lines].frame = frame;
        lines[n_lines].buttons = b;
        lines[n_lines].x = (s8)x;
        lines[n_lines].y = (s8)y;
        n_lines++;
    }
    host_log("[input] %d states from %s\n", n_lines, path);
}

/* Called by every controller read with the graphics-frame count: with a script, the state it gives for that
 * frame replaces controller 1's; without one (no PORT_INPUT), nothing changes. */
void port_input_poll(long frame, u16 *pad_buttons, s8 *pad_x, s8 *pad_y) {
    int i = cur;
    if (!loaded) {
        const char *path = host_getenv("PORT_INPUT");
        loaded = 1;
        if (path && *path) load(path);
    }
    if (!n_lines) return;
    while (i + 1 < n_lines && lines[i + 1].frame <= frame) i++;
    if (i != cur) {
        cur = i;
        host_log("[input] frame %ld: buttons %04X stick %d %d\n", frame, lines[i].buttons, lines[i].x, lines[i].y);
    }
    *pad_buttons = i < 0 ? 0 : lines[i].buttons;
    *pad_x = i < 0 ? 0 : lines[i].x;
    *pad_y = i < 0 ? 0 : lines[i].y;
}
