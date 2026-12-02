/* port/hasm/collision_*.c against the recompiled originals: the functions that synthetic inputs can drive (the
 * triangle/box tests and a triangle's height). The others read the current map, the props or the actors
 * (functions.md lists what each needs). The test box and plane globals are linked at their N64 addresses here, so
 * both sides read and write the same words. */
#include <ultra64.h>
#include "structs.h"
#include "conker/actor.h"
#include "conker/collision.h"
#include "conker/gfx.h"
#include "conker/math.h"
#include "harness.h"

s32 math_triCubeOverlap(Tri3f *tri, f32 halfX, f32 halfY, f32 halfZ);
s32 fuzz_func_150A6538(s16 x, s16 z, s32 *groups, u16 mask, s32 ix, s32 iz); /* expose_collision_query.h */
extern f32 gProbeHeight;    /* game/Collision/Probe/probe.c; no header declares them */
extern f32 gProbeMidHeight;
extern s32 D_800D3584;      /* collision_gatherGroundTris clears it (collision_query.c) */

/* game/Math/TriBox/tribox.c's math_setTestBox, copied: that file defines the test box and plane globals, which must
 * stay at their N64 addresses here (both sides share them), so it is not linked. collision_walls.c calls it. */
void math_setTestBox(f32 width, f32 height, f32 depth) {
    gTestBoxWidth = width;
    gTestBoxHeight = height;
    gTestBoxDepth = depth;
    gTestBoxHalfWidth = width / 2;
    gTestBoxHalfHeight = height / 2;
    gTestBoxHalfDepth = depth / 2;

    if (width == 0.0f) {
        width = 0.001000000047f;
    }

    gTestBoxHeightRatio = height / width;
    gTestBoxDepthRatio = depth / width;
}

static int fix_ok32(float v) { return v >= -2147483648.0f && v < 2147483648.0f; } /* cvt.w.s in range; not NaN */
static int finite(float v) { return (h_bits(v) & 0x7F800000u) != 0x7F800000u; }

/* the plane globals math_storeTriPlane writes: compared every case */
static void plane_objs(void) {
    h_obj(h_addr(&gTriPlaneNormalX), 4, "f");
    h_obj(h_addr(&gTriPlaneNormalY), 4, "f");
    h_obj(h_addr(&gTriPlaneNormalZ), 4, "f");
    h_obj(h_addr(&gTriPlaneDist), 4, "f");
}

/* a test box as math_setTestBox (game/Math/TriBox/tribox.c) leaves it */
typedef struct { float hx, hy, hz, rh, rd; } Box;
static Box make_box(void) {
    Box b;
    float w = h_chance(5) ? 0.0f : h_f32lo(1.0f, 400.0f), hgt = h_f32lo(1.0f, 400.0f), d = h_f32lo(1.0f, 400.0f);
    if (h_chance(10)) hgt = w;
    if (h_chance(10)) d = w;
    b.hx = w / 2;
    b.hy = hgt / 2;
    b.hz = d / 2;
    if (w == 0.0f) w = 0.001000000047f;
    b.rh = hgt / w;
    b.rd = d / w;
    return b;
}
static void write_box(const Box *b) {
    h_wf(h_addr(&gTestBoxHalfWidth), b->hx);
    h_wf(h_addr(&gTestBoxHalfHeight), b->hy);
    h_wf(h_addr(&gTestBoxHalfDepth), b->hz);
    h_wf(h_addr(&gTestBoxHeightRatio), b->rh);
    h_wf(h_addr(&gTestBoxDepthRatio), b->rd);
}

/* a triangle around the box: random, through it, degenerate, on its faces, or with edge values */
static void make_tri(Tri3f *t, const Box *b) {
    float h[3];
    int k, j, mode = (int)(h_rand() % 10);
    h[0] = b->hx; h[1] = b->hy; h[2] = b->hz;
    for (k = 0; k < 3; k++)
        for (j = 0; j < 3; j++) {
            float s = h[j] > 0 ? h[j] : 1.0f, *p = &t->pts[k].x + j;
            if (mode < 4) *p = h_f32lo(-3 * s, 3 * s);
            else if (mode < 6) *p = h_f32lo(-30 * s, 30 * s);
            else if (mode == 6) *p = (h_rand() & 1 ? 1 : -1) * h[j] * (h_chance(50) ? 1.0f : h_f32lo(0.0f, 2.0f));
            else *p = h_f32(3 * s);
        }
    if (mode == 7) t->pts[1] = t->pts[0];        /* two points the same */
    if (mode == 8) {                              /* collinear */
        float a = h_f32lo(-2.0f, 2.0f);
        t->pts[2].x = t->pts[0].x + a * (t->pts[1].x - t->pts[0].x);
        t->pts[2].y = t->pts[0].y + a * (t->pts[1].y - t->pts[0].y);
        t->pts[2].z = t->pts[0].z + a * (t->pts[1].z - t->pts[0].z);
    }
    if (mode == 9) t->pts[2] = t->pts[1] = t->pts[0]; /* a point */
}

static const char *tri_s(const Tri3f *t) {
    static char b[2][600];
    static int n;
    char *s = b[n++ & 1];
    h_sprintf(s, "[%s %s %s | %s %s %s | %s %s %s]", h_fs(t->pts[0].x), h_fs(t->pts[0].y), h_fs(t->pts[0].z),
              h_fs(t->pts[1].x), h_fs(t->pts[1].y), h_fs(t->pts[1].z), h_fs(t->pts[2].x), h_fs(t->pts[2].y),
              h_fs(t->pts[2].z));
    return s;
}

/* ------------------------------------------------------------------ math_triCubeOverlap: private convention, the
 * triangle in $f23..$f31 and the half sizes in $f0..$f2 (collision_walls' routines are its callers) */
static void t_triCubeOverlap(int i) {
    Box b = make_box();
    Tri3f t;
    hu32 r = 0, n = 0;
    int k, j;
    make_tri(&t, &b);
    h_case("tri=%s half=%s %s %s ratios=%s %s", tri_s(&t), h_fs(b.hx), h_fs(b.hy), h_fs(b.hz), h_fs(b.rh), h_fs(b.rd));
    for (k = 0; k < 2; k++) {
        hu32 p;
        h_side(k);
        if (k == H_REF) plane_objs();
        write_box(&b);
        p = h_alloc(sizeof(Tri3f), 4); /* the rewrite takes the triangle by address: the same bytes on both sides */
        *(Tri3f *)h_ptr(p) = t;
        if (k == H_REF) {
            ref_begin();
            for (j = 0; j < 9; j++) ref_f(23 + j, (&t.pts[0].x)[j]);
            ref_f(0, b.hx); ref_f(1, b.hy); ref_f(2, b.hz);
            ref_call(0x150AAA20);
            r = ref_v0();
        } else {
            n = (hu32)math_triCubeOverlap(h_ptr(p), b.hx, b.hy, b.hz);
        }
    }
    h_cmp_u32("result", r, n);
}

/* ------------------------------------------------------------------ math_triBoxOverlap(Tri3f tri): by value, o32
 * puts its first four words in $a0..$a3 and the rest at $sp + 16 */
static void t_triBoxOverlap(int i) {
    Box b = make_box();
    Tri3f t;
    hu32 r = 0, n = 0;
    int k, j;
    make_tri(&t, &b);
    h_case("tri=%s half=%s %s %s ratios=%s %s", tri_s(&t), h_fs(b.hx), h_fs(b.hy), h_fs(b.hz), h_fs(b.rh), h_fs(b.rd));
    for (k = 0; k < 2; k++) {
        h_side(k);
        if (k == H_REF) plane_objs();
        write_box(&b);
        if (k == H_REF) {
            ref_begin();
            for (j = 0; j < 9; j++) {
                hu32 w = h_bits((&t.pts[0].x)[j]);
                if (j < 4) ref_a(j, w);
                ref_stack(j * 4, w); /* the home area too, as a caller that built the struct there leaves it */
            }
            ref_call(0x150AAD98);
            r = ref_v0();
        } else {
            n = (hu32)math_triBoxOverlap(t);
        }
    }
    h_cmp_u32("result", r, n);
}

/* ------------------------------------------------------------------ collision_getTriHeightAt */
static void t_getTriHeightAt(int i) {
    s16 v[3][3];
    float x, z;
    hu32 r = 0, n = 0;
    int k, j, use_tri = h_chance(50), packed = use_tri || h_chance(50), zero_half = h_chance(5);
    s32 cx = h_s32(20000), cz = h_s32(20000), span = h_chance(70) ? 1 + (s32)(h_rand() % 600) : 1 + (s32)(h_rand() % 12000);
    if (cx > 30000 || cx < -30000) cx = (s32)(h_rand() % 60000) - 30000;
    if (cz > 30000 || cz < -30000) cz = (s32)(h_rand() % 60000) - 30000;
    for (k = 0; k < 3; k++) {
        s32 a = cx + (s32)(h_rand() % (2 * span + 1)) - span, c = cz + (s32)(h_rand() % (2 * span + 1)) - span;
        v[k][0] = (s16)a;
        v[k][1] = (s16)((s32)(h_rand() % 4001) - 2000);
        v[k][2] = (s16)c;
    }
    if (h_chance(10)) { v[1][2] = v[0][2]; } /* an edge along x */
    if (h_chance(5)) { v[2][0] = v[1][0]; v[2][2] = v[1][2]; }
    if (zero_half && use_tri) { v[0][0] = v[0][1] = v[0][2] = 0; v[1][0] = 0; } /* the zero tests on bytes 0..15 */
    x = (float)cx + h_f32lo(-(float)span, (float)span);
    z = (float)cz + h_f32lo(-(float)span, (float)span);
    if (h_chance(10)) { x = (float)v[h_rand() % 3][0]; z = (float)v[h_rand() % 3][2]; } /* on a vertex */
    if (h_chance(8)) { x = h_f32(1.0e5f); z = h_f32(1.0e5f); }
    if (!fix_ok32(x) || !fix_ok32(z)) h_outside();
    h_case("x=%s z=%s %s v=(%d %d %d) (%d %d %d) (%d %d %d)%s", h_fs(x), h_fs(z), use_tri ? "tri" : "triVerts",
           v[0][0], v[0][1], v[0][2], v[1][0], v[1][1], v[1][2], v[2][0], v[2][1], v[2][2], packed ? " packed" : "");
    for (k = 0; k < 2; k++) {
        hu32 verts, ptrs, py;
        h_side(k);
        /* the three Vec3s: one packed array (2-byte aligned elements) or one block each */
        verts = h_alloc(packed ? 20 : 24, 4);
        ptrs = h_alloc(12, 4);
        py = h_alloc(4, 4);
        if (k == H_REF) { h_obj(verts, packed ? 20 : 24, "h"); h_obj(py, 4, "f"); }
        for (j = 0; j < 3; j++) {
            hu32 a = verts + (packed ? 6 * j : 8 * j);
            h_w16n(a, (unsigned short)v[j][0], k);
            h_w16n(a + 2, (unsigned short)v[j][1], k);
            h_w16n(a + 4, (unsigned short)v[j][2], k);
            h_w32(ptrs + 4 * j, a);
        }
        if (k == H_REF) {
            ref_begin(); ref_af(0, x); ref_af(1, z); ref_a(2, ptrs); ref_a(3, use_tri ? verts : 0); ref_stack(16, py);
            ref_call(0x150A3FC4);
            r = ref_v0();
        } else {
            n = (hu32)collision_getTriHeightAt(x, z, h_ptr(ptrs), use_tri ? h_ptr(verts) : 0, h_ptr(py));
        }
    }
    h_cmp_u32("result", r, n);
}

/* ------------------------------------------------------------------ collision_setCurMap(map): five table entries
 * copied to the current-map globals (map 0..3, the tables' size) */
static void t_setCurMap(int i) {
    s32 map = (s32)(h_rand() % 4), k, j;
    hu32 tab[5][4], cur[6];
    void *tables[5];
    void *curs[6];
    tables[0] = gMapTriTables; tables[1] = gMapTriXZBounds; tables[2] = gMapTriYBounds; tables[3] = gMapQuadTrees;
    tables[4] = gMapTriCounts;
    curs[0] = &gCurMapTris; curs[1] = &gCurMapTriXZBounds; curs[2] = &gCurMapTriYBounds; curs[3] = &gCurMapQuadTree;
    curs[4] = &gCurMapTriCount; curs[5] = &gCurMap;
    for (k = 0; k < 5; k++)
        for (j = 0; j < 4; j++) tab[k][j] = h_rand();
    for (k = 0; k < 6; k++) cur[k] = h_rand();
    h_case("map=%d tables[map]=%08X %08X %08X %08X %08X", map, tab[0][map], tab[1][map], tab[2][map], tab[3][map],
           tab[4][map]);
    for (k = 0; k < 2; k++) {
        h_side(k);
        if (k == H_REF)
            for (j = 0; j < 6; j++) h_obj(h_addr(curs[j]), 4, "w");
        for (j = 0; j < 5; j++) {
            int e;
            for (e = 0; e < 4; e++) h_w32(h_addr(tables[j]) + 4 * e, tab[j][e]);
        }
        for (j = 0; j < 6; j++) h_w32(h_addr(curs[j]), cur[j]);
        if (k == H_REF) { ref_begin(); ref_a(0, (hu32)map); ref_call(0x150A49F4); }
        else collision_setCurMap(map);
    }
}

/* a word global outside the arena: reset to its initial value and compared */
static void word_obj(void *p) { h_obj(h_addr(p), 4, "w"); }

/* ------------------------------------------------------------------ collision_gatherGroundTris before the quadtree
 * exists (gMeshBuilt 0): the scan of every triangle of the current map, proptris.s .L150A4A94 and its loop
 * D_150A4AF4, into the shared tail (candidates in gGroundCandidates, at most 40) */
#define GT_MAX 64
static void t_groundScan(int i) {
    static s16 v[GT_MAX * 3][3], b[GT_MAX][4];
    s32 x = h_s32(15000), z = h_s32(15000), n = (s32)(h_rand() % (GT_MAX + 1)), k, j, big = h_chance(25);
    hu32 r = 0, nr = 0;
    if (x > 30000 || x < -30000) x = (s32)(h_rand() % 60000) - 30000;
    if (z > 30000 || z < -30000) z = (s32)(h_rand() % 60000) - 30000;
    if (h_chance(5)) n = 0;
    for (k = 0; k < 3 * n; k++) {
        s32 span = big ? 3000 : h_chance(50) ? 200 : 2000;
        v[k][0] = (s16)(x + (s32)(h_rand() % (2 * span + 1)) - span);
        v[k][1] = (s16)((s32)(h_rand() % 4001) - 2000);
        v[k][2] = (s16)(z + (s32)(h_rand() % (2 * span + 1)) - span);
        if (big && k % 3 == 0) { v[k][0] = (s16)(x - 2500); v[k][2] = (s16)(z - 2500); } /* a triangle over (x, z) */
        if (big && k % 3 == 1) { v[k][0] = (s16)(x + 2500); v[k][2] = (s16)(z - 2500); }
        if (big && k % 3 == 2) { v[k][0] = (s16)x; v[k][2] = (s16)(z + 2500); }
    }
    for (k = 0; k < n; k++) { /* bounds from the vertices, sometimes off by a little or random */
        s16 *a = v[3 * k], *c = v[3 * k + 1], *d = v[3 * k + 2];
        b[k][0] = a[0] < c[0] ? (a[0] < d[0] ? a[0] : d[0]) : (c[0] < d[0] ? c[0] : d[0]);
        b[k][1] = a[2] < c[2] ? (a[2] < d[2] ? a[2] : d[2]) : (c[2] < d[2] ? c[2] : d[2]);
        b[k][2] = a[0] > c[0] ? (a[0] > d[0] ? a[0] : d[0]) : (c[0] > d[0] ? c[0] : d[0]);
        b[k][3] = a[2] > c[2] ? (a[2] > d[2] ? a[2] : d[2]) : (c[2] > d[2] ? c[2] : d[2]);
        if (h_chance(10)) for (j = 0; j < 4; j++) b[k][j] = (s16)(b[k][j] + (s32)(h_rand() % 9) - 4);
        if (h_chance(3)) for (j = 0; j < 4; j++) b[k][j] = (s16)h_rand();
    }
    h_case("x=%d z=%d tris=%d%s first=(%d %d %d) (%d %d %d) (%d %d %d)", x, z, n, big ? " big" : "", v[0][0], v[0][1],
           v[0][2], v[1][0], v[1][1], v[1][2], v[2][0], v[2][1], v[2][2]);
    for (k = 0; k < 2; k++) {
        hu32 pv, pt, pb;
        h_side(k);
        pv = h_alloc(8 * 3 * GT_MAX, 8);
        pt = h_alloc(12 * GT_MAX, 8);
        pb = h_alloc(8 * GT_MAX, 8);
        if (k == H_REF) {
            h_obj(pv, 8 * 3 * GT_MAX, "h");
            h_obj(pb, 8 * GT_MAX, "h");
            h_obj(h_addr(gGroundCandidates), 40 * 16, "w");
            h_obj(h_addr(&gMeshBuilt) & ~3u, 4, "b4");
            word_obj(&D_800D3584);
            word_obj(&gCurMapTris); word_obj(&gCurMapTriXZBounds); word_obj(&gCurMapTriCount);
        }
        for (j = 0; j < 3 * n; j++) {
            h_w16n(pv + 8 * j, (unsigned short)v[j][0], k);
            h_w16n(pv + 8 * j + 2, (unsigned short)v[j][1], k);
            h_w16n(pv + 8 * j + 4, (unsigned short)v[j][2], k);
            h_w32(pt + 4 * j, pv + 8 * j);
        }
        for (j = 0; j < 4 * n; j++) h_w16n(pb + 2 * j, (unsigned short)b[j / 4][j % 4], k);
        h_w8n(h_addr(&gMeshBuilt), 0, k);
        h_w32(h_addr(&gCurMapTris), pt);
        h_w32(h_addr(&gCurMapTriXZBounds), pb);
        h_w32(h_addr(&gCurMapTriCount), (hu32)n);
        if (k == H_REF) {
            ref_begin(); ref_a(0, (hu32)x); ref_a(1, (hu32)z);
            ref_call(0x150A3A70);
            r = ref_v0();
        } else {
            nr = (hu32)collision_gatherGroundTris(x, z);
        }
    }
    h_cmp_u32("result", r, nr);
}

/* ------------------------------------------------------------------ func_150A6538 (no caller): collision_findPropsAt
 * without the box's far corner: collision_findPropsInBox reads it from two words below the caller's $sp (0x10 and 0x14
 * of func_150A6538's frame), here ix and iz. The reference has no entry at 0x150A6538 (with no caller, the recompiler
 * left it inside collision_findPropsAt's function), so its side runs the routine's body: it allocates 0x20 bytes,
 * stores -10000 and 20000 at 0x18 and 0x1C and calls collision_findPropsInBox (0x150A6568) with $a0..$a3 as they
 * came; 0x10 and 0x14 keep what was there. */
#define WO_MAX 40
static void t_findProps6538(int i) {
    static s16 ox[WO_MAX], oy[WO_MAX], oz[WO_MAX];
    static u16 rxz[WO_MAX], ry[WO_MAX];
    static u8 st[WO_MAX], ina[WO_MAX];
    s32 n = (s32)(h_rand() % (WO_MAX + 1)), k, j;
    s16 x = (s16)h_s32(8000), z = (s16)h_s32(8000);
    u16 mask = (u16)(h_chance(50) ? 0 : h_chance(80) ? 1 + h_rand() % (WO_MAX + 1) : h_rand());
    s32 ix = h_chance(80) ? x + (s32)(h_rand() % 801) - 400 : h_s32(40000);
    s32 iz = h_chance(80) ? z + (s32)(h_rand() % 801) - 400 : h_s32(40000);
    hu32 r = 0, nr = 0;
    if (h_chance(5)) n = 0;
    for (k = 0; k < n; k++) {
        static const u8 kinds[4] = {0x00, 0x20, 0x40, 0x60};
        ox[k] = (s16)(x + (s32)(h_rand() % 1201) - 600);
        oz[k] = (s16)(z + (s32)(h_rand() % 1201) - 600);
        oy[k] = (s16)((s32)(h_rand() % 40001) - 20000);
        if (h_chance(5)) { ox[k] = (s16)h_rand(); oz[k] = (s16)h_rand(); oy[k] = (s16)h_rand(); }
        rxz[k] = (u16)(h_chance(90) ? h_rand() % 700 : h_rand());
        ry[k] = (u16)(h_chance(90) ? h_rand() % 30000 : h_rand());
        st[k] = (u8)(kinds[h_rand() % 4] | (h_chance(30) ? h_rand() & 0x9F : 0));
        ina[k] = (u8)(h_chance(85) ? 0 : h_chance(50) ? 1 : h_rand());
    }
    h_case("x=%d z=%d mask=%u far corner=%d %d objects=%d", x, z, mask, ix, iz, n);
    for (k = 0; k < 2; k++) {
        hu32 objs, groups;
        h_side(k);
        objs = h_alloc(0xA0 * (WO_MAX + 1), 16);
        groups = h_alloc(4, 4);
        if (k == H_REF) {
            /* WorldObject: x, y, z at 0x10, the status byte at 0x4F, the radii at 0x50, inactive at 0x6E */
            h_obj(objs, 0xA0 * (WO_MAX + 1), "w4h30b4h2w6b4w12");
            h_obj(h_addr(gSurfSetA), 2 * WO_MAX, "h");
            h_obj(h_addr(gSurfSetB), 2 * WO_MAX, "h");
            word_obj(&db_Object_array); word_obj(&gWorldObjectCount);
        }
        for (j = 0; j < n; j++) {
            hu32 o = objs + 0xA0 * j;
            h_w16n(o + 0x10, (unsigned short)ox[j], k);
            h_w16n(o + 0x12, (unsigned short)oy[j], k);
            h_w16n(o + 0x14, (unsigned short)oz[j], k);
            h_w8n(o + 0x4F, st[j], k);
            h_w16n(o + 0x50, rxz[j], k);
            h_w16n(o + 0x52, ry[j], k);
            h_w8n(o + 0x6E, ina[j], k);
        }
        h_w32(h_addr(&db_Object_array), objs);
        h_w32(h_addr(&gWorldObjectCount), (hu32)n);
        if (k == H_REF) {
            ref_begin(); ref_a(0, (hu32)(s32)x); ref_a(1, (hu32)(s32)z); ref_a(2, groups); ref_a(3, mask);
            ref_stack(16, (hu32)ix); ref_stack(20, (hu32)iz); /* func_150A6538's frame: $sp - 0x20 + 0x10, 0x14 */
            ref_stack(24, (hu32)-10000); ref_stack(28, 20000);
            ref_call(0x150A6568);
            r = ref_v0();
        } else {
            nr = (hu32)fuzz_func_150A6538(x, z, h_ptr(groups), mask, ix, iz);
        }
    }
    h_cmp_u32("result", r, nr);
}

/* ------------------------------------------------------------------ collision_findLedge on a synthetic map (map 0 or
 * 1): a zone tree of a root and two leaves (the second away from the actor), floor triangles about 64 above the actor
 * and random ones, the actor in movement_obj (type 0 or 44: actor_computeSize's fixed sizes). It reaches the ledge
 * test func_150AC480 and its labels func_150AC5FC, func_150AC694, func_150AC738 and func_150AC964, through the tree
 * walk and the triangle stream that collision_resolveMapWalls shares. */
#define LT_MAX 40
typedef struct {
    s16 v[3 * LT_MAX][3], xz[LT_MAX][4], y[LT_MAX][2];
    u32 mat[LT_MAX];
    u8 stream[3 * LT_MAX + 4];
    int nstream, ntri;
} LedgeMap;

static void ledge_tri(LedgeMap *m, int t, float px, float py, float pz, float floorY) {
    int k, j, kind = (int)(h_rand() % 20);
    float cx = px + h_f32lo(-70.0f, 70.0f), cz = pz + h_f32lo(-70.0f, 70.0f), cy = floorY + h_f32lo(-6.0f, 6.0f);
    for (k = 0; k < 3; k++) {
        s16 *p = m->v[3 * t + k];
        float s = h_chance(50) ? 40.0f : 120.0f;
        if (kind < 13) { /* a floor, flat or a little sloped */
            p[0] = (s16)(s32)(cx + h_f32lo(-s, s));
            p[1] = (s16)(s32)(cy + (h_chance(50) ? 0.0f : h_f32lo(-8.0f, 8.0f)));
            p[2] = (s16)(s32)(cz + h_f32lo(-s, s));
        } else { /* anything around the actor */
            p[0] = (s16)(s32)(px + h_f32lo(-150.0f, 150.0f));
            p[1] = (s16)(s32)(py + h_f32lo(-150.0f, 250.0f));
            p[2] = (s16)(s32)(pz + h_f32lo(-150.0f, 150.0f));
        }
    }
    if (kind == 18) { /* an edge along z or x (the slope's 0 and infinite cases), or a short edge */
        j = h_chance(50) ? 0 : 2;
        m->v[3 * t + 1][j] = m->v[3 * t][j];
        if (h_chance(30)) {
            m->v[3 * t + 2][0] = (s16)(m->v[3 * t][0] + 2);
            m->v[3 * t + 2][2] = (s16)(m->v[3 * t][2] - 1);
        }
    }
    if (kind == 19)
        for (j = 0; j < 3; j++) m->v[3 * t + 1][j] = m->v[3 * t][j];
    for (j = 0; j < 4; j++) m->xz[t][j] = m->v[3 * t][j & 1 ? 2 : 0];
    m->y[t][0] = m->y[t][1] = m->v[3 * t][1];
    for (k = 1; k < 3; k++) {
        s16 *p = m->v[3 * t + k];
        if (p[0] < m->xz[t][0]) m->xz[t][0] = p[0];
        if (p[2] < m->xz[t][1]) m->xz[t][1] = p[2];
        if (p[0] > m->xz[t][2]) m->xz[t][2] = p[0];
        if (p[2] > m->xz[t][3]) m->xz[t][3] = p[2];
        if (p[1] < m->y[t][0]) m->y[t][0] = p[1];
        if (p[1] > m->y[t][1]) m->y[t][1] = p[1];
    }
    m->mat[t] = h_chance(85) ? 0x0E000000u | (h_rand() & 0xF1FFFFFFu) : h_rand();
}

/* a zone node: halfwords 0..0xD (a leaf's stream bytes follow at 0xE) */
static void ledge_node(hu32 a, s16 x, s16 z, u16 half, s16 child, s16 next, int side) {
    h_w16n(a + 0x0, 0, side);
    h_w16n(a + 0x2, 0, side);
    h_w16n(a + 0x4, (unsigned short)next, side);
    h_w16n(a + 0x6, half, side);
    h_w16n(a + 0x8, (unsigned short)x, side);
    h_w16n(a + 0xA, (unsigned short)z, side);
    h_w16n(a + 0xC, (unsigned short)child, side);
}

static void t_findLedge(int i) {
    static LedgeMap m;
    static int found;
    int slot = (int)(h_rand() % 25), k, j, prev = -1, type = h_chance(70) ? 0 : 44;
    float px = h_f32lo(-15000.0f, 15000.0f), py = h_f32lo(-3000.0f, 3000.0f), pz = h_f32lo(-15000.0f, 15000.0f);
    float tx = px + (h_chance(20) ? 0.0f : h_f32lo(-30.0f, 30.0f));
    float ty = py + (h_chance(30) ? 0.0f : h_f32lo(-40.0f, 40.0f));
    float tz = pz + (h_chance(20) ? 0.0f : h_f32lo(-30.0f, 30.0f));
    float yspd = h_chance(85) ? (h_chance(20) ? 0.0f : h_f32lo(-20.0f, 0.0f)) : h_f32lo(0.0f, 20.0f);
    float theta = h_f32lo(0.0f, 360.0f), probeH = h_f32lo(100.0f, 260.0f), probeMid = h_f32lo(20.0f, 120.0f);
    hs32 arg4 = (hs32)(h_rand() & 1), map = (hs32)(h_rand() % 2);
    m.ntri = 1 + (int)(h_rand() % LT_MAX);
    for (k = 0; k < m.ntri; k++) ledge_tri(&m, k, px, py, pz, (ty + py) * 0.5f + 64.0f);
    if (h_chance(10)) { /* edge values */
        float *e[6];
        e[0] = &px; e[1] = &py; e[2] = &tx; e[3] = &ty; e[4] = &theta; e[5] = &yspd;
        *e[h_rand() % 6] = h_f32e();
    }
    m.nstream = 0; /* the leaf's stream: byte deltas below 0x80, or big-endian halfword indices with bit 15 set */
    for (k = 0; k < m.ntri; k++) {
        int t = h_chance(8) && k > 0 ? (int)(h_rand() % k) : k; /* some repeats: tested once */
        if (prev >= 0 && t > prev && t - prev < 0x80 && h_chance(60)) {
            m.stream[m.nstream++] = (u8)(t - prev);
        } else {
            m.stream[m.nstream++] = (u8)(0x80 | (t >> 8));
            m.stream[m.nstream++] = (u8)t;
        }
        prev = t;
    }
    m.stream[m.nstream++] = 0;
    h_case("map=%d actor %d type %d at %s %s %s to %s %s %s yspd=%s theta=%s probe=%s %s arg4=%d tris=%d first=(%d %d %d) "
           "(%d %d %d) (%d %d %d) mat %08X", map, slot, type, h_fs(px), h_fs(py), h_fs(pz), h_fs(tx), h_fs(ty), h_fs(tz),
           h_fs(yspd), h_fs(theta), h_fs(probeH), h_fs(probeMid), arg4, m.ntri, m.v[0][0], m.v[0][1], m.v[0][2],
           m.v[1][0], m.v[1][1], m.v[1][2], m.v[2][0], m.v[2][1], m.v[2][2], m.mat[0]);
    for (k = 0; k < 2; k++) {
        hu32 actor = h_addr(&movement_obj[slot]), tree, leafB, pv, pt, pxz, pyb, pm, slen;
        hu32 *z;
        s16 ax = (s16)(s32)px, az = (s16)(s32)pz;
        char lay[16];
        h_side(k);
        tree = h_alloc(64 + m.nstream, 16);
        leafB = (tree + 30 + m.nstream + 3) & ~3u; /* the second leaf, 4-aligned after the first one's stream */
        slen = leafB - (tree + 30);               /* the first leaf's stream bytes and padding, from its 0xE */
        h_sprintf(lay, "hb%u", slen);
        pv = h_alloc(8 * 3 * LT_MAX, 8);
        pt = h_alloc(12 * LT_MAX, 8);
        pxz = h_alloc(8 * LT_MAX, 8);
        pyb = h_alloc(4 * LT_MAX, 8);
        pm = h_alloc(4 * LT_MAX, 8);
        if (k == H_REF) {
            h_obj(tree, 16, "h");
            h_obj(tree + 16, 12, "h");
            h_obj(tree + 28, slen + 2, lay); /* the child halfword, then the stream's bytes */
            h_obj(leafB, 12, "h");
            h_obj(leafB + 12, 8, "hb6");
            h_obj(pv, 8 * 3 * LT_MAX, "h");
            h_obj(pxz, 8 * LT_MAX, "h");
            h_obj(pyb, 4 * LT_MAX, "h");
            h_obj(actor, 0x32C, "w");
            h_obj(h_addr(&gLedgeZ), 12, "f");       /* gLedgeZ, gLedgeAngle1, gLedgeAngle2 */
            h_obj(h_addr(gActorTouchedObject), 52, "h");
            h_obj(h_addr(&gProbeHeight), 8, "f");   /* and gProbeMidHeight */
            h_obj(h_addr(&gLedgeHeight1), 12, "f"); /* gLedgeHeight1, gLedgeHeight2, gLedgeX */
            h_obj(h_addr(&gTestBoxWidth), 32, "f");
            plane_objs();
            word_obj(&gCurMapTris); word_obj(&gCurMapTriXZBounds); word_obj(&gCurMapTriYBounds);
            word_obj(&gCurMapQuadTree); word_obj(&gCurMap); word_obj(&gMeshTriMaterials);
        }
        z = h_ptr(actor);
        for (j = 0; j < 0x32C / 4; j++) z[j] = 0;
        h_w32(actor + __builtin_offsetof(Actor, type), (hu32)type);
        h_wf(actor + __builtin_offsetof(Actor, xpos), px);
        h_wf(actor + __builtin_offsetof(Actor, ypos), py);
        h_wf(actor + __builtin_offsetof(Actor, zpos), pz);
        h_wf(actor + __builtin_offsetof(Actor, yspd), yspd);
        h_wf(actor + __builtin_offsetof(Actor, theta), theta);
        ledge_node(tree, ax, az, 3000, 16, 0, k);                    /* the root */
        ledge_node(tree + 16, ax, az, 600, 0, (s16)(14 + slen), k);  /* the actor's leaf */
        for (j = 0; j < (int)slen; j++) h_w8n(tree + 30 + j, j < m.nstream ? m.stream[j] : 0, k);
        ledge_node(leafB, (s16)(ax > 0 ? ax - 12000 : ax + 12000), az, 600, 0, 0, k); /* one the box misses */
        for (j = 0; j < 6; j++) h_w8n(leafB + 14 + j, (unsigned char)(j == 0 ? 0x80 : j == 1 ? 1 : 0), k);
        for (j = 0; j < 3 * m.ntri; j++) {
            h_w16n(pv + 8 * j, (unsigned short)m.v[j][0], k);
            h_w16n(pv + 8 * j + 2, (unsigned short)m.v[j][1], k);
            h_w16n(pv + 8 * j + 4, (unsigned short)m.v[j][2], k);
            h_w32(pt + 4 * j, pv + 8 * j);
        }
        for (j = 0; j < m.ntri; j++) {
            int e;
            for (e = 0; e < 4; e++) h_w16n(pxz + 8 * j + 2 * e, (unsigned short)m.xz[j][e], k);
            h_w16n(pyb + 4 * j, (unsigned short)m.y[j][0], k);
            h_w16n(pyb + 4 * j + 2, (unsigned short)m.y[j][1], k);
            h_w32(pm + 4 * j, m.mat[j]);
        }
        h_w32(h_addr(&gCurMapTris), pt);
        h_w32(h_addr(&gCurMapTriXZBounds), pxz);
        h_w32(h_addr(&gCurMapTriYBounds), pyb);
        h_w32(h_addr(&gCurMapQuadTree), tree);
        h_w32(h_addr(&gCurMap), (hu32)map);
        h_w32(h_addr(&gMeshTriMaterials), pm);
        h_wf(h_addr(&gProbeHeight), probeH);
        h_wf(h_addr(&gProbeMidHeight), probeMid);
        if (k == H_REF) {
            ref_begin(); ref_af(0, tx); ref_af(1, ty); ref_ai(2, tz); ref_a(3, actor); ref_stack(16, (hu32)arg4);
            ref_call(0x150AC3E4);
        } else {
            collision_findLedge(tx, ty, tz, h_ptr(actor), arg4);
            if (gActorTouchedObject[slot] == 1) found++; /* the end of the ledge test, func_150AC964 */
        }
    }
    if (i == h_cases() - 1) h_note("the rewrite found a ledge in %d of %d cases", found, h_cases());
}

void fuzz_family(void) {
    h_run("collision_setCurMap", t_setCurMap);
    h_run("math_triCubeOverlap", t_triCubeOverlap);
    h_run("math_triBoxOverlap", t_triBoxOverlap);
    h_run("collision_getTriHeightAt", t_getTriHeightAt);
    h_run("D_150A4AF4", t_groundScan); /* collision_gatherGroundTris with gMeshBuilt 0 */
    h_run("func_150A6538", t_findProps6538);
    h_run("collision_findLedge", t_findLedge);
}
