/* port/hasm/cull.c against the recompiled originals: the view tests and the plain display-list cull, driven with
 * synthetic view matrices, points and display lists. The level cull and the zone code tree read the level's zone
 * data (functions.md). The view globals are linked at their N64 addresses here: both sides share them. */
#include <ultra64.h>
#include "structs.h"
#include "conker/gfx.h"
#include "conker/view.h"
#include "conker/collision.h"
#include "conker/math.h"
#include "harness.h"

static int fix_ok32(float v) { return v >= -2147483648.0f && v < 2147483648.0f; }

/* a view matrix: a camera (rotation and translation) most of the time, else random values */
static void make_view(float *m) {
    int k;
    if (h_chance(70)) {
        MtxF r;
        math_mtxRotateRPYF(r, h_f32lo(-180.0f, 180.0f), h_f32lo(-180.0f, 180.0f), h_f32lo(-180.0f, 180.0f));
        for (k = 0; k < 16; k++) m[k] = (&r[0][0])[k];
        m[12] = h_f32lo(-3000.0f, 3000.0f);
        m[13] = h_f32lo(-3000.0f, 3000.0f);
        m[14] = h_f32lo(-3000.0f, 3000.0f);
        if (h_chance(10)) m[h_rand() % 16] = h_f32e();
    } else {
        for (k = 0; k < 16; k++) m[k] = h_f32(k >= 12 ? 3000.0f : 2.0f);
    }
}
static const char *mtx_s(const float *m) {
    static char b[2][700];
    static int n;
    char *s = b[n++ & 1];
    int k, o = 0;
    for (k = 0; k < 16; k++) o += h_sprintf(s + o, "%s%s", k ? " " : "[", h_fs(m[k]));
    h_sprintf(s + o, "]");
    return s;
}
static void write_floats(hu32 a, const float *v, int n, int side) {
    int k;
    if (side == H_REF) h_obj(a, n * 4, "f");
    for (k = 0; k < n; k++) h_wf(a + 4 * k, v[k]);
}

#define SLOPE_Y_ADDR (h_addr(&gCullVtxFlags) - 4) /* D_800D35E4, the word before gCullVtxFlags */

/* ------------------------------------------------------------------ view_getQuadViewDepth */
static void t_quadViewDepth(int i) {
    float m[16], x, y, z, w, hgt, far, nearv, sx, sy, d;
    hu32 r = 0, n = 0;
    int k;
    make_view(m);
    x = h_f32(4000.0f); y = h_f32(4000.0f); z = h_f32(4000.0f);
    w = h_f32lo(0.0f, 600.0f); hgt = h_f32lo(0.0f, 600.0f); far = h_f32lo(100.0f, 30000.0f);
    nearv = h_f32lo(1.0f, 60.0f); sx = h_f32lo(0.3f, 3.0f); sy = h_f32lo(0.3f, 3.0f);
    if (h_chance(10)) w = h_f32(600.0f);
    if (h_chance(10)) far = h_f32(30000.0f);
    d = -((m[2] * x + m[6] * y) + (m[10] * z + m[14]));
    if (!fix_ok32(d)) h_outside();
    h_case("m=%s p=%s %s %s w=%s h=%s far=%s near=%s slopes=%s %s", mtx_s(m), h_fs(x), h_fs(y), h_fs(z), h_fs(w),
           h_fs(hgt), h_fs(far), h_fs(nearv), h_fs(sx), h_fs(sy));
    for (k = 0; k < 2; k++) {
        hu32 pm;
        h_side(k);
        pm = h_alloc(64, 8);
        write_floats(pm, m, 16, k);
        h_wf(h_addr(&gDefaultNear), nearv);
        h_wf(h_addr(&gFrustumSlopeX), sx);
        h_wf(SLOPE_Y_ADDR, sy);
        if (k == H_REF) {
            ref_begin(); ref_a(0, pm); ref_ai(1, x); ref_ai(2, y); ref_ai(3, z);
            ref_stackf(16, w); ref_stackf(20, hgt); ref_stackf(24, far);
            ref_call(0x150A6210);
            r = ref_v0();
        } else {
            n = (hu32)view_getQuadViewDepth(h_ptr(pm), x, y, z, w, hgt, far);
        }
    }
    h_cmp_u32("result", r, n);
}

/* ------------------------------------------------------------------ view_testCylinderInView */
static void t_cylinderInView(int i) {
    float m[16], planes[12], x, y, z, rad, hgt, far, nearv, d;
    hu32 r = 0, n = 0;
    int k;
    make_view(m);
    if (h_chance(70)) { /* the side planes of a symmetric frustum */
        float ax = h_f32lo(0.2f, 1.4f), ay = h_f32lo(0.2f, 1.4f);
        float cx = math_cos(ax), snx = math_sin(ax), cy = math_cos(ay), sny = math_sin(ay);
        float p[12];
        p[0] = cx; p[1] = 0; p[2] = snx; p[3] = -cx; p[4] = 0; p[5] = snx;
        p[6] = 0; p[7] = cy; p[8] = sny; p[9] = 0; p[10] = -cy; p[11] = sny;
        for (k = 0; k < 12; k++) planes[k] = p[k];
    } else {
        for (k = 0; k < 12; k++) planes[k] = h_f32(1.5f);
    }
    x = h_f32(4000.0f); y = h_f32(4000.0f); z = h_f32(4000.0f);
    rad = h_f32lo(0.0f, 300.0f); hgt = h_f32lo(0.0f, 300.0f); far = h_f32lo(100.0f, 30000.0f);
    nearv = h_f32lo(1.0f, 60.0f);
    if (h_chance(10)) rad = h_f32(300.0f);
    d = (m[2] * x + m[6] * y) + (m[10] * z + m[14]);
    if (!fix_ok32(d)) h_outside();
    h_case("m=%s planes=[%s %s %s %s %s %s ...] p=%s %s %s r=%s h=%s far=%s near=%s", mtx_s(m), h_fs(planes[0]),
           h_fs(planes[2]), h_fs(planes[3]), h_fs(planes[5]), h_fs(planes[7]), h_fs(planes[8]), h_fs(x), h_fs(y),
           h_fs(z), h_fs(rad), h_fs(hgt), h_fs(far), h_fs(nearv));
    for (k = 0; k < 2; k++) {
        hu32 pv, pm;
        h_side(k);
        pv = h_alloc(sizeof(RenderView), 8);
        pm = h_alloc(64, 8);
        write_floats(pm, m, 16, k);
        write_floats(pv + 0x88, planes, 12, k); /* frustumPlanes, the only field it reads */
        h_wf(h_addr(&gDefaultNear), nearv);
        if (k == H_REF) {
            ref_begin(); ref_a(0, pv); ref_a(1, pm); ref_ai(2, x); ref_ai(3, y);
            ref_stackf(16, z); ref_stackf(20, rad); ref_stackf(24, hgt); ref_stackf(28, far);
            ref_call(0x150A6360);
            r = ref_v0();
        } else {
            n = (hu32)view_testCylinderInView(h_ptr(pv), h_ptr(pm), x, y, z, rad, hgt, far);
        }
    }
    h_cmp_u32("result", r, n);
}

/* ------------------------------------------------------------------ gfx_copyDlCulled */
#define MAX_CMDS 160
#define MAX_VTX 128
typedef struct {
    hu32 w[MAX_CMDS][2];
    int ncmd;
    s16 ob[MAX_VTX][3];
    s16 tc[MAX_VTX][2];
    u8 cn[MAX_VTX][4];
    int nvtx;
    struct { int cmd, first, n; } vtx[8];
    int ngroups;
} Dl;

static void dl_add(Dl *d, hu32 w0, hu32 w1) {
    if (d->ncmd < MAX_CMDS - 1) { d->w[d->ncmd][0] = w0; d->w[d->ncmd][1] = w1; d->ncmd++; }
}

static void make_dl(Dl *d, const float *m) {
    static const hu32 others[] = {0xE7000000, 0xFC121824, 0xD9FFFFFF, 0xE3000A01, 0xFD100000, 0xF5100000, 0xDB060000,
                                  0x06000204, 0xD7000002, 0xE6000000, 0xF2000000, 0x00000000};
    int g, k, groups = 1 + (int)(h_rand() % 4);
    /* points around what the camera looks at: the inverse of the rotation applied to a point in front of it */
    float cx = -(m[12] * m[0] + m[13] * m[1] + m[14] * m[2]), cy = -(m[12] * m[4] + m[13] * m[5] + m[14] * m[6]);
    float cz = -(m[12] * m[8] + m[13] * m[9] + m[14] * m[10]);
    d->ncmd = d->nvtx = d->ngroups = 0;
    for (g = 0; g < groups; g++) {
        int n = 1 + (int)(h_rand() % 32), ntri = (int)(h_rand() % 14), spread = h_chance(50) ? 400 : 4000;
        while (h_chance(30)) dl_add(d, others[h_rand() % 12], h_rand());
        if (h_chance(50)) dl_add(d, 0xF3000000 | (h_rand() & 0xFFFFFF), h_rand());
        if (d->nvtx + n > MAX_VTX) n = MAX_VTX - d->nvtx;
        if (n <= 0) break;
        d->vtx[d->ngroups].cmd = d->ncmd;
        d->vtx[d->ngroups].first = d->nvtx;
        d->vtx[d->ngroups].n = n;
        d->ngroups++;
        dl_add(d, 0x01000000 | ((hu32)n << 12) | ((hu32)(n * 2) & 0xFF), 0); /* w1: the vertices, filled in later */
        for (k = 0; k < n; k++) {
            float bx = cx - m[2] * 1000.0f, by = cy - m[6] * 1000.0f, bz = cz - m[10] * 1000.0f;
            s32 j, v[3];
            v[0] = (s32)bx + (s32)(h_rand() % (2 * spread + 1)) - spread;
            v[1] = (s32)by + (s32)(h_rand() % (2 * spread + 1)) - spread;
            v[2] = (s32)bz + (s32)(h_rand() % (2 * spread + 1)) - spread;
            if (h_chance(5)) v[0] = (s32)(h_rand() & 0xFFFF) - 0x8000;
            for (j = 0; j < 3; j++) d->ob[d->nvtx][j] = (s16)v[j];
            d->tc[d->nvtx][0] = (s16)h_rand();
            d->tc[d->nvtx][1] = (s16)h_rand();
            for (j = 0; j < 4; j++) d->cn[d->nvtx][j] = (u8)h_rand();
            d->nvtx++;
        }
        for (k = 0; k < ntri; k++) {
            hu32 a = h_rand() % n, b = h_rand() % n, c = h_rand() % n;
            if (h_chance(10)) dl_add(d, others[h_rand() % 12], h_rand());
            dl_add(d, 0x05000000 | (a * 2) << 16 | (b * 2) << 8 | (c * 2), 0);
        }
    }
    dl_add(d, 0xDF000000, 0);
}

static void t_copyDlCulled(int i) {
    float m[16], sx = h_f32lo(0.3f, 3.0f);
    static Dl d;
    hu32 r = 0, n = 0, offset = h_chance(50) ? 0 : 0x80000000u;
    int k, j, g;
    make_view(m);
    make_dl(&d, m);
    h_case("m=%s slopeX=%s cmds=%d vertices=%d offset=%08X (first commands %08X %08X %08X %08X)", mtx_s(m), h_fs(sx),
           d.ncmd, d.nvtx, offset, d.w[0][0], d.w[1][0], d.w[2][0], d.w[3][0]);
    for (k = 0; k < 2; k++) {
        hu32 pm, pdl, pout, pv;
        h_side(k);
        pm = h_alloc(64, 8);
        pv = h_alloc(16 * MAX_VTX, 8);
        pdl = h_alloc(8 * MAX_CMDS, 8);
        pout = h_alloc(8 * MAX_CMDS + 8, 8) + 8; /* room for the out[-1] look-back */
        write_floats(pm, m, 16, k);
        h_wf(h_addr(&gFrustumSlopeX), sx);
        if (k == H_REF) {
            h_obj(pv, 16 * MAX_VTX, "h6b4");
            h_obj(h_addr(&gCullVtxFlags), 0x80, "b");
        }
        for (j = 0; j < 0x80; j++) h_w8n(h_addr(&gCullVtxFlags) + j, 0, k);
        for (j = 0; j < d.nvtx; j++) {
            hu32 a = pv + 16 * j;
            h_w16n(a, (unsigned short)d.ob[j][0], k);
            h_w16n(a + 2, (unsigned short)d.ob[j][1], k);
            h_w16n(a + 4, (unsigned short)d.ob[j][2], k);
            h_w16n(a + 6, 0, k);
            h_w16n(a + 8, (unsigned short)d.tc[j][0], k);
            h_w16n(a + 10, (unsigned short)d.tc[j][1], k);
            h_w8n(a + 12, d.cn[j][0], k); h_w8n(a + 13, d.cn[j][1], k);
            h_w8n(a + 14, d.cn[j][2], k); h_w8n(a + 15, d.cn[j][3], k);
        }
        for (j = 0; j < d.ncmd; j++) {
            hu32 w1 = d.w[j][1];
            for (g = 0; g < d.ngroups; g++)
                if (d.vtx[g].cmd == j) w1 = pv + 16 * d.vtx[g].first - offset;
            h_w32(pdl + 8 * j, d.w[j][0]);
            h_w32(pdl + 8 * j + 4, w1);
        }
        if (k == H_REF) {
            ref_begin(); ref_a(0, pdl); ref_a(1, pout); ref_a(2, pm); ref_a(3, 0);
            ref_stack(16, 0); ref_stack(20, offset);
            ref_call(0x150A50C0);
            r = ref_v0();
        } else {
            n = h_addr(gfx_copyDlCulled(h_ptr(pdl), h_ptr(pout), h_ptr(pm), 0, 0, (s32)offset));
        }
    }
    h_cmp_u32("result", r, n);
}

void fuzz_family(void) {
    h_run("view_getQuadViewDepth", t_quadViewDepth);
    h_run("view_testCylinderInView", t_cylinderInView);
    h_run("gfx_copyDlCulled", t_copyDlCulled);
}
