/* port/hasm/script_fx.c's script natives against the recompiled originals: the routines of the interpreter's native
 * table D_800886A4 that take the interpreter's stack pointer ($a0: the pushed words, the last pushed first) and return
 * a word. The rewrite's are static and reached through its table (expose_script_fx.h); the original's address is read
 * from the table in the N64 RAM, so the two tables are checked against each other too. gFrameSteps (a byte) and the
 * original's random state are linked at their N64 addresses; the rewrite's math_random has its own state (math.c). */
#include <ultra64.h>
#include "conker/game.h"
#include "conker/math.h"
#include "harness.h"

s32 fuzz_scriptNative(s32 index, s32 *rec);
extern u64 gRandomState;
#define REF_RANDOM_STATE 0x800885B0u /* gRandomState in the original's RAM */
#define NATIVE_TABLE 0x800886A4u     /* D_800886A4 */
#define FRAME_STEPS_WORD (h_addr(&gFrameSteps) & ~3u)

/* the table entries tested and the originals they hold */
static const struct { int index; hu32 vram; const char *name; } natives[] = {
    { 7, 0x150AE194, "func_150AE194" },  /* a random number below rec[0] */
    { 8, 0x150AE1B0, "func_150AE1B0" },  /* gFrameSteps */
    { 9, 0x150AE1F4, "func_150AE1F4" },  /* count-up timer step */
    { 10, 0x150AE234, "func_150AE234" }, /* count-down timer step */
    { 11, 0x150AE1C0, "func_150AE1C0" }, /* 16.16 product */
    { 12, 0x150AE1DC, "func_150AE1DC" }, /* 16.16 quotient */
};
static int cur;

static hs32 word_input(int which) {
    int n = natives[cur].index;
    hs32 v = h_s32(n == 11 || n == 12 ? 0x200000 : 300);
    if (h_chance(8)) v = (hs32)(h_rand() % 7) - 3; /* around the timers' thresholds and the zero divisor */
    if (n == 7 && which == 0 && h_chance(10)) v = (hs32)h_rand();
    return v;
}

static void t_native(int i) {
    hs32 a = word_input(0), b = word_input(1);
    unsigned char steps = (unsigned char)(h_chance(80) ? h_rand() % 5 : h_rand());
    hu64 s = h_rand64(), rs = 0, ns = 0;
    hu32 r = 0, n = 0, entry;
    int k;
    h_case("rec=%d %d (%08X %08X) frameSteps=%u state=0x%016llX", a, b, (hu32)a, (hu32)b, steps, s);
    for (k = 0; k < 2; k++) {
        hu32 rec;
        h_side(k);
        if (k == H_REF) {
            h_obj(FRAME_STEPS_WORD, 4, "b4");
            h_ignore(REF_RANDOM_STATE, 8);
        }
        h_w8n(h_addr(&gFrameSteps), steps, k);
        rec = h_alloc(8, 8);
        h_w32(rec, (hu32)a);
        h_w32(rec + 4, (hu32)b);
        if (k == H_REF) {
            entry = h_r32(NATIVE_TABLE + 4 * natives[cur].index);
            if (entry != natives[cur].vram) h_note("D_800886A4[%d] is %08X", natives[cur].index, entry);
            h_w32(REF_RANDOM_STATE, (hu32)(s >> 32));
            h_w32(REF_RANDOM_STATE + 4, (hu32)s);
            ref_begin(); ref_a(0, rec);
            ref_call(natives[cur].vram);
            r = ref_v0(); /* the interpreter stores the low word (sw) */
            rs = ((hu64)h_r32(REF_RANDOM_STATE) << 32) | h_r32(REF_RANDOM_STATE + 4);
        } else {
            gRandomState = s;
            n = (hu32)fuzz_scriptNative(natives[cur].index, h_ptr(rec));
            ns = gRandomState;
        }
    }
    h_cmp_u32("result", r, n);
    h_cmp_u64("random state", rs, ns);
}

void fuzz_family(void) {
    for (cur = 0; cur < (int)(sizeof natives / sizeof natives[0]); cur++) h_run(natives[cur].name, t_native);
}
