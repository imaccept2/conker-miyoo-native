/* port/hasm/script_fx.c's effect routines against the recompiled originals: the wave-vertex routines
 * (game/Prop/WaveVertices/wavevertices.s: five entries; their labels and the cosine subroutine func_150A76F0 run inside
 * them), libc_fillBytes, colourfb_toGreyscale and effect_drawStarField. Vertices, wave parameters, stars and pixels are
 * written in each side's layout (halfwords and bytes); gCosTable, gViews, gCurrentView and gSkyData are linked at
 * their N64 addresses, so both sides read the same table. */
#include <ultra64.h>
#include "structs.h"
#include "conker/actor.h"
#include "conker/collision.h"
#include "conker/effect.h"
#include "conker/env.h"
#include "conker/math.h"
#include "conker/view.h"
#include "harness.h"

void libc_fillBytes(u8 *dst, s32 value, s32 count);
extern float sqrtf(float);

/* ------------------------------------------------------------------ the wave-vertex routines */
#define WAVE_MAX 600
typedef struct {
    s16 ob[WAVE_MAX][3];
    u16 flag[WAVE_MAX];
    s16 tc[WAVE_MAX][2];
    u8 cn[WAVE_MAX][4];
    s16 dob[WAVE_MAX][3];
    u16 dflag[WAVE_MAX];
    s16 dtc[WAVE_MAX][2];
    u8 dcn[WAVE_MAX][4];
    s8 phase[WAVE_MAX];
    u8 angle[WAVE_MAX];
    float weight[WAVE_MAX];
    u8 unk[6];
    float falloff, amplitude;
    u16 radius, wphase;
    s16 center[3];
    s8 speed, phaseStep;
    int count, alias, unkInParams;
} Wave;

static void write_vtx(hu32 a, const s16 *ob, u16 flag, const s16 *tc, const u8 *cn, int side) {
    int j;
    for (j = 0; j < 3; j++) h_w16n(a + 2 * j, (unsigned short)ob[j], side);
    h_w16n(a + 6, flag, side);
    h_w16n(a + 8, (unsigned short)tc[0], side);
    h_w16n(a + 10, (unsigned short)tc[1], side);
    for (j = 0; j < 4; j++) h_w8n(a + 12 + j, cn[j], side);
}

static float wave_weight(int mode) {
    int r = (int)(h_rand() % 100), rare = mode >= 3 ? 3 : 10; /* modes 3 and 4 stop advancing after a weight <= 0 */
    if (r < rare) return h_chance(30) ? 0.0f : h_chance(30) ? h_fbits(0x80000000u) : h_f32lo(-50.0f, 0.0f);
    if (r < 80) return h_f32lo(0.0f, 80.0f);
    if (r < 90) return h_f32lo(-0.001f, 3.0f);
    return h_f32(80.0f);
}

static void make_wave(Wave *w, int mode) {
    int k, j;
    w->count = h_chance(90) ? 1 + (int)(h_rand() % 48) : 1 + (int)(h_rand() % WAVE_MAX);
    w->alias = h_chance(10);
    w->unkInParams = h_chance(50);
    for (k = 0; k < w->count; k++) {
        for (j = 0; j < 3; j++) {
            w->ob[k][j] = h_chance(5) ? (s16)(h_chance(50) ? 32767 - (h_rand() % 50) : -32768 + (h_rand() % 50))
                                      : (s16)h_rand();
            w->dob[k][j] = (s16)h_rand();
        }
        w->flag[k] = (u16)h_rand(); w->dflag[k] = (u16)h_rand();
        for (j = 0; j < 2; j++) { w->tc[k][j] = (s16)h_rand(); w->dtc[k][j] = (s16)h_rand(); }
        for (j = 0; j < 4; j++) { w->cn[k][j] = (u8)h_rand(); w->dcn[k][j] = (u8)h_rand(); }
        w->phase[k] = (s8)h_rand();
        w->angle[k] = (u8)h_rand();
        w->weight[k] = wave_weight(mode);
    }
    for (j = 0; j < 6; j++) w->unk[j] = (u8)h_rand();
    w->falloff = h_f32(1.0f);
    w->amplitude = h_chance(90) ? h_f32(60.0f) : h_f32(3.0e9f);
    w->radius = (u16)h_rand();
    for (j = 0; j < 3; j++) w->center[j] = (s16)h_rand();
    w->wphase = (u16)(h_chance(80) ? h_rand() & 0xFFF : h_rand());
    w->speed = (s8)h_rand();
    w->phaseStep = (s8)h_rand();
}

static const hu32 wave_fn[5] = {0x150A6FA0, 0x150A70C0, 0x150A71C8, 0x150A7360, 0x150A751C};
/* The labels the original enters with a return address set by hand (jr to a register): the recompiler made them
 * functions that are called indirectly, so they are named here for build.py to include them. In
 * prop_waveVerticesMode2Weighted: the cosine subroutine func_150A76F0 (0x150A76F0) returns to D_150A75BC
 * (0x150A75BC), D_150A75F0 (0x150A75F0), D_150A760C (0x150A760C), D_150A7624 (0x150A7624), D_150A763C (0x150A763C)
 * and D_150A7654 (0x150A7654); func_150A769C (0x150A769C) is its loop's tail. The other routines' labels are
 * func_150A7068 (0x150A7068), func_150A7080 (0x150A7080), func_150A717C (0x150A717C), func_150A72B4 (0x150A72B4),
 * func_150A745C (0x150A745C) and func_150A74CC (0x150A74CC). */
static int wave_mode;

/* mode 0 prop_waveVerticesWeighted, 1 prop_waveVertices, 2 prop_waveVerticesMode1, 3 prop_waveVerticesMode1Weighted,
 * 4 prop_waveVerticesMode2Weighted */
static void t_wave(int i) {
    static Wave w;
    int mode = wave_mode, k, j;
    make_wave(&w, mode);
    h_case("count=%d alias=%d amplitude=%s phase=%04X speed=%d unk=%02X %02X %02X %02X %02X %02X weights %s %s %s "
           "phases %d %d %d", w.count, w.alias, h_fs(w.amplitude), w.wphase, w.speed, w.unk[0], w.unk[1], w.unk[2],
           w.unk[3], w.unk[4], w.unk[5], h_fs(w.weight[0]), h_fs(w.weight[1 % w.count]), h_fs(w.weight[2 % w.count]),
           w.phase[0], w.phase[1 % w.count], w.phase[2 % w.count]);
    for (k = 0; k < 2; k++) {
        hu32 dst, src, par, ph, wt, an, unk;
        h_side(k);
        src = h_alloc(16 * w.count, 8);
        dst = w.alias ? src : h_alloc(16 * w.count, 8);
        par = h_alloc(0x1C, 8);
        ph = h_alloc(w.count, 4);
        wt = h_alloc(4 * w.count, 4);
        an = h_alloc(w.count, 4);
        unk = w.unkInParams ? par + 0x14 : h_alloc(8, 4);
        if (k == H_REF) {
            h_obj(src, 16 * w.count, "h6b4");
            if (!w.alias) h_obj(dst, 16 * w.count, "h6b4");
            h_obj(par, 0x1C, "f2h5b10");
            h_obj(ph, (w.count + 3) & ~3, "b"); /* whole words: the arena's filler converts like the bytes */
            h_obj(wt, 4 * w.count, "f");
            h_obj(an, (w.count + 3) & ~3, "b");
            if (!w.unkInParams) h_obj(unk, 8, "b");
        }
        for (j = 0; j < w.count; j++) {
            if (!w.alias) write_vtx(dst + 16 * j, w.dob[j], w.dflag[j], w.dtc[j], w.dcn[j], k);
            write_vtx(src + 16 * j, w.ob[j], w.flag[j], w.tc[j], w.cn[j], k);
            h_w8n(ph + j, (unsigned char)w.phase[j], k);
            h_w8n(an + j, w.angle[j], k);
            h_wf(wt + 4 * j, w.weight[j]);
        }
        h_wf(par, w.falloff);
        h_wf(par + 4, w.amplitude);
        h_w16n(par + 8, w.radius, k);
        for (j = 0; j < 3; j++) h_w16n(par + 0xA + 2 * j, (unsigned short)w.center[j], k);
        h_w16n(par + 0x10, w.wphase, k);
        h_w8n(par + 0x12, (unsigned char)w.speed, k);
        h_w8n(par + 0x13, (unsigned char)w.phaseStep, k);
        for (j = 0; j < 6; j++) h_w8n(unk + j, w.unk[j], k);
        if (k == H_REF) {
            ref_begin(); ref_a(0, dst); ref_a(1, (hu32)w.count); ref_a(2, par);
            switch (mode) {
                case 0: ref_a(3, ph); ref_stack(16, wt); ref_stack(20, src); break;
                case 1: ref_a(3, ph); ref_stack(16, src); break;
                case 2: ref_a(3, unk); ref_stack(16, ph); ref_stack(20, src); break;
                case 3: ref_a(3, unk); ref_stack(16, ph); ref_stack(20, wt); ref_stack(24, src); break;
                default: ref_a(3, an); ref_stack(16, ph); ref_stack(20, wt); ref_stack(24, src); break;
            }
            ref_call(wave_fn[mode]);
        } else {
            Vtx *d = h_ptr(dst), *s = h_ptr(src);
            WaveParams *p = h_ptr(par);
            switch (mode) {
                case 0: prop_waveVerticesWeighted(d, (u16)w.count, p, h_ptr(ph), h_ptr(wt), s); break;
                case 1: prop_waveVertices(d, (u16)w.count, p, h_ptr(ph), s); break;
                case 2: prop_waveVerticesMode1(d, (u16)w.count, p, h_ptr(unk), h_ptr(ph), s); break;
                case 3: prop_waveVerticesMode1Weighted(d, (u16)w.count, p, h_ptr(unk), h_ptr(ph), h_ptr(wt), s); break;
                default: prop_waveVerticesMode2Weighted(d, (u16)w.count, p, h_ptr(an), h_ptr(ph), h_ptr(wt), s); break;
            }
        }
    }
}

/* ------------------------------------------------------------------ libc_fillBytes: count >= 1 (0 runs on) */
static void t_fillBytes(int i) {
    int count = h_chance(90) ? 1 + (int)(h_rand() % 300) : 1 + (int)(h_rand() % 6000), off = (int)(h_rand() % 16), k, j;
    hs32 value = h_chance(70) ? (hs32)(h_rand() & 0xFF) : (hs32)h_rand();
    h_case("offset=%d value=%08X count=%d", off, (hu32)value, count);
    for (k = 0; k < 2; k++) {
        hu32 buf, size = (hu32)(count + 48) & ~15u;
        h_side(k);
        buf = h_alloc(size, 16);
        if (k == H_REF) h_obj(buf, size, "b");
        for (j = 0; j < (int)size; j++) h_w8n(buf + j, (unsigned char)(j * 37 + 11), k);
        if (k == H_REF) {
            ref_begin(); ref_a(0, buf + off); ref_a(1, (hu32)value); ref_a(2, (hu32)count);
            ref_call(0x150A7770);
        } else {
            libc_fillBytes(h_ptr(buf + off), value, count);
        }
    }
}

/* ------------------------------------------------------------------ colourfb_toGreyscale: start 8-aligned (ld/sd),
 * sixteen bytes a step while below end (at least one step) */
static void t_greyscale(int i) {
    int npx = h_chance(90) ? 1 + (int)(h_rand() % 512) : (int)(h_rand() % 40) - 20, off = h_chance(50) ? 8 : 0, k, j;
    hu32 seed = h_rand();
    if (npx <= 0) h_edge(); /* end at or before start: one step */
    h_case("offset=%d pixels=%d seed=%08X", off, npx, seed);
    for (k = 0; k < 2; k++) {
        hu32 buf, size = 2 * 560 + 32, start;
        h_side(k);
        buf = h_alloc(size, 16);
        if (k == H_REF) h_obj(buf, size, "h");
        for (j = 0; j < (int)size / 2; j++) h_w16n(buf + 2 * j, (unsigned short)(seed * (hu32)(j + 1) >> 7), k);
        start = buf + 32 + off;
        if (k == H_REF) {
            ref_begin(); ref_a(0, start); ref_a(1, start + 2 * npx);
            ref_call(0x150B1DB0);
        } else {
            colourfb_toGreyscale(h_ptr(start), h_ptr(start + 2 * npx));
        }
    }
}

/* ------------------------------------------------------------------ effect_drawStarField: 0x1F40 stars at gSkyData;
 * the stars at 0 are skipped (w = 0), so a case draws at most its active ones */
#define STARS 0x1F40
#define ACTIVE_MAX 600
static void t_starField(int i) {
    float m[16], vw[6];
    MtxF r;
    static hu32 sidx[ACTIVE_MAX];
    static unsigned short sxyz[ACTIVE_MAX][3];
    static unsigned char scol[ACTIVE_MAX][2];
    int nact = (int)(h_rand() % (ACTIVE_MAX + 1)), view = (int)(h_rand() % 2), odd = h_chance(50), k, j, e;
    float sx = h_f32lo(0.6f, 2.0f), sy = h_f32lo(0.6f, 2.0f);
    hu32 res = 0, nres = 0, out0 = 0;
    static hu32 drawn;
    math_mtxRotateRPYF(r, h_f32lo(-180.0f, 180.0f), h_f32lo(-180.0f, 180.0f), h_f32lo(-180.0f, 180.0f));
    for (k = 0; k < 16; k++) m[k] = h_f32n(2.0f);
    for (k = 0; k < 3; k++) {
        m[4 * k + 0] = r[0][k] * sx;
        m[4 * k + 1] = r[1][k] * sy;
        m[4 * k + 3] = r[2][k]; /* w: the forward axis, always finite (a NaN w would draw every star at 0) */
    }
    vw[0] = h_f32lo(100.0f, 640.0f); vw[1] = h_f32lo(100.0f, 480.0f); /* width, height */
    vw[2] = vw[0] / 2; vw[3] = vw[1] / 2;                             /* halfWidth, halfHeight */
    vw[4] = h_f32lo(0.0f, 40.0f); vw[5] = h_f32lo(0.0f, 40.0f);       /* top, left */
    if (h_chance(10)) {
        static const int cols[6] = {0, 1, 4, 5, 8, 9};
        m[cols[h_rand() % 6]] = h_f32e();
    }
    if (h_chance(5)) vw[h_rand() % 6] = h_f32e();
    e = h_chance(5);
    for (k = 0; k < nact; k++) {
        float d[3], len = 0;
        int near = h_chance(60);
        for (j = 0; j < 3; j++) {
            d[j] = h_f32lo(-1.0f, 1.0f) * (near ? 0.4f : 1.0f) + (near ? r[2][j] : 0.0f);
            len = len + d[j] * d[j];
        }
        len = sqrtf(len);
        if (!(len > 1e-3f)) len = 1.0f;
        sidx[k] = h_rand() % STARS;
        for (j = 0; j < 3; j++) sxyz[k][j] = (unsigned short)(h_bits(d[j] / len * 256.0f) >> 16);
        if (e && h_chance(20)) sxyz[k][h_rand() % 3] = (unsigned short)h_rand();
        scol[k][0] = (unsigned char)(h_chance(90) ? h_rand() % 4 : h_rand());
        scol[k][1] = (unsigned char)h_rand();
    }
    if (e) h_edge();
    h_case("m=[%s %s %s %s | %s %s %s %s | %s %s %s %s] view %d: %s %s %s %s top=%s left=%s stars=%d gfx+%d", h_fs(m[0]),
           h_fs(m[1]), h_fs(m[2]), h_fs(m[3]), h_fs(m[4]), h_fs(m[5]), h_fs(m[6]), h_fs(m[7]), h_fs(m[8]), h_fs(m[9]),
           h_fs(m[10]), h_fs(m[11]), view, h_fs(vw[0]), h_fs(vw[1]), h_fs(vw[2]), h_fs(vw[3]), h_fs(vw[4]),
           h_fs(vw[5]), nact, odd ? 8 : 0);
    for (k = 0; k < 2; k++) {
        hu32 pm, stars, views, out;
        hu32 *z;
        h_side(k);
        if (k == H_REF) {
            h_obj(h_addr(&gSkyData), 4, "w");
            h_obj(h_addr(&gViews), 4, "w");
            h_obj(h_addr(&gCurrentView), 4, "w");
        }
        pm = h_alloc(64, 8);
        stars = h_alloc(8 * STARS, 16);
        views = h_alloc(2 * sizeof(RenderView), 16);
        out = h_alloc(64 * nact + 48, 16) + (odd ? 8 : 0);
        if (k == H_REF) {
            h_obj(pm, 64, "f");
            h_obj(stars, 8 * STARS, "h3b2");
        }
        for (j = 0; j < 16; j++) h_wf(pm + 4 * j, m[j]);
        z = h_ptr(stars);
        for (j = 0; j < 2 * STARS; j++) z[j] = 0;
        for (j = 0; j < nact; j++) {
            hu32 a = stars + 8 * sidx[j];
            h_w16n(a, sxyz[j][0], k); h_w16n(a + 2, sxyz[j][1], k); h_w16n(a + 4, sxyz[j][2], k);
            h_w8n(a + 6, scol[j][0], k); h_w8n(a + 7, scol[j][1], k);
        }
        {
            hu32 v = views + view * sizeof(RenderView);
            h_wf(v + 0x04, vw[0]); h_wf(v + 0x08, vw[1]); h_wf(v + 0x0C, vw[2]); h_wf(v + 0x10, vw[3]);
            h_wf(v + 0x24, vw[4]); h_wf(v + 0x2C, vw[5]);
        }
        h_w32(h_addr(&gSkyData), stars);
        h_w32(h_addr(&gViews), views);
        h_w32(h_addr(&gCurrentView), (hu32)view);
        if (k == H_REF) {
            ref_begin(); ref_a(0, out); ref_a(1, pm);
            ref_call(0x150FB4C0);
            res = ref_v0();
        } else {
            out0 = out + (odd ? 8 : 0); /* the alignment G_NOOP: a whole number of stars after it */
            nres = h_addr(effect_drawStarField(h_ptr(out), h_ptr(pm)));
        }
    }
    h_cmp_u32("result", res, nres);
    drawn += (nres - out0) / 64;
    if (i == h_cases() - 1) h_note("the rewrite drew %u stars in %d cases", drawn, h_cases());
}

void fuzz_family(void) {
    static const char *names[5] = {"prop_waveVerticesWeighted", "prop_waveVertices", "prop_waveVerticesMode1",
                                   "prop_waveVerticesMode1Weighted", "prop_waveVerticesMode2Weighted"};
    for (wave_mode = 0; wave_mode < 5; wave_mode++) h_run(names[wave_mode], t_wave);
    h_run("libc_fillBytes", t_fillBytes);
    h_run("colourfb_toGreyscale", t_greyscale);
    h_run("effect_drawStarField", t_starField);
}
