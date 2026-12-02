/* C rewrites of the hand-written collision queries (game/Collision):
 *   GroundQuery/groundquery.s    collision_gatherGroundTris, collision_getTriHeightAt
 *   PropGround/propground.s      collision_gatherPropGroundTris
 *   PropTris/proptris.s          collision_transformPropTris and the full-table ground scan .L150A4A94
 *                                (collision_setCurMap is in port/hasm/collision.c)
 *   ActorHitMesh/actorhitmesh.s  collision_updateActorHitMesh
 *   ActorGround/actorground.s    collision_gatherActorGroundTris
 *   PropQuery/propquery.s        collision_findPropsAt, func_150A6538
 *   PropBoxQuery/propboxquery.s  collision_findPropsInBox, func_150A6760
 *   View/CylinderInView/cylinderinview.s: collision_findPropsBelow (a wrapper of collision_findPropsInBox)
 *
 * Each routine follows its assembly's operations in order; see port/hasm/math.c for the rules. The assembly's private
 * conventions become ordinary C:
 *  - The four ground gatherers (collision_gatherGroundTris, collision_gatherPropGroundTris,
 *    collision_gatherActorGroundTris and the scan .L150A4A94) jump into one shared tail, .L150A3BAC .. .L150A3F50, with
 *    their loop head as the return address set by hand. Here each loop calls ground_testTri; the registers they share
 *    (x and z, the candidate cursor and count, the triangle and bounds tables, the vertex base, the maintainer, the last
 *    triangle index) are a GroundScan. The tail's "restore and return" (collision_groundQueryReturn) is the return.
 *  - The tail's height computation (func_150A3CBC on) and collision_getTriHeightAt's (func_150A411C on) are the same
 *    instructions over other registers: both call tri_lowestZFirst and tri_heightAt.
 *  - Saving the callee-saved registers in FPRs ($f0..$f9, $f15) has no C equivalent and is left out.
 *
 * Byte order: everything read here is native. The quadtree (gCurMapQuadTree) and its leaf triangle streams (bytes,
 * collision_writeLeafTris), the triangle tables and bounds, the model triangle and vertex-run tables are built by the
 * port's C; vertices are Vtx; the code tree and its start table are built by game/Zone/CodeTree; the zone bit stream
 * (D_800BE5D0, a ROM resource that no loader converts) is read byte by byte, which needs no conversion.
 */
#include <ultra64.h>
#include "conker/collision.h"
#include "conker/actor.h"
#include "conker/gfx.h"
#include "conker/game.h"
#include "conker/model.h"
#include "conker/heap.h"
#include "conker/zone.h"

/* game/Collision/GroundQuery/groundquery.s .bss: a word past the 40 ground candidates that collision_gatherGroundTris
 * clears and nothing reads. The linker places it at its N64 address (0x800D3584). */
extern s32 D_800D3584;

/* game/Zone/CodeTree/codetree.s .bss (no header declares them; the linker places them at their N64 addresses):
 * per zone a start position in the bit stream D_800BE5D0, and the decoding tree (6-byte nodes: a value, or -1 and the
 * byte offsets of the two children). */
typedef struct ZoneCodeStart {
    /* 0x0 */ u16 byte; /* offset in the bit stream */
    /* 0x2 */ s16 bit;  /* bits left in that byte */
} ZoneCodeStart;
extern ZoneCodeStart *D_800BE5D4;
extern s16 *gBitmapCodeTree;

#include "hasm_fpconv.h" /* cvt_w_s: the FPU's conversion, out of range as the reference runtime gives it */

/* sll by 8 of a signed value */
static s32 shl8(s32 v) { return (s32)((u32)v << 8); }

/* div (the low word, mflo) as the VR4300 computes it, without trapping: a zero divisor gives -1 for a non-negative
 * dividend and 1 for a negative one, 0x80000000 / -1 gives 0x80000000. Only tri_heightAt's last division can meet a
 * zero divisor (both edges at the same x); its quotient is then multiplied by x - xE, which is 0 or 1 there. */
static s32 mips_div(s32 n, s32 d) {
    if (d == 0) return n < 0 ? 1 : -1;
    if (d == -1) return (s32)(0u - (u32)n);
    return n / d;
}

/* ================================================================== the ground probe (GroundQuery) */

/* A triangle vertex: the three halfwords of a Vtx (or Vec3s), sign-extended. */
typedef struct TriPt {
    s32 x, y, z;
} TriPt;

static TriPt tri_point(s16 *v) {
    TriPt p;
    p.x = v[0];
    p.y = v[1];
    p.z = v[2];
    return p;
}

static void tri_swap(TriPt *a, TriPt *b) {
    TriPt t = *a;
    *a = *b;
    *b = t;
}

/* .L150A3C40 .. func_150A3CBC (collision_getTriHeightAt: func_150A40A8 .. func_150A411C): the vertex with the
 * smallest z goes first. */
static void tri_lowestZFirst(TriPt *a, TriPt *b, TriPt *c) {
    if (a->z < b->z) {
        if (c->z < a->z) tri_swap(a, c); /* .L150A3C58 */
    } else if (b->z < c->z) {            /* .L150A3C84 */
        tri_swap(a, b);
    } else {
        tri_swap(a, c);                  /* .L150A3C58 */
    }
}

/* func_150A3CBC .. .L150A3F30 (collision_getTriHeightAt: func_150A411C .. .L150A4388): the height of triangle abc (a
 * lowest in z) at (x, z), in 24.8 fixed point and clamped to the triangle's y range. Returns 0 when (x, z) is outside:
 * z outside the triangle's z range, or x not between the edge ac and the edge ab or bc at z (widened by one unit). */
static s32 tri_heightAt(s32 x, s32 z, TriPt a, TriPt b, TriPt c, s32 *height) {
    s32 spanAC, dzA, xAC, spanE, dzB, dzE, ex0, ex1, xE, d0, d1, step;
    s32 top, bottom, yAC, ey0, ey1, yE, slope, h;

    if (z < a.z) return 0;
    if (c.z < b.z) tri_swap(&b, &c);
    /* .L150A3CF8 */
    if (c.z < z) return 0;
    spanAC = (c.z - a.z) + 1;                      /* $f11 */
    slope = mips_div(shl8(c.x - a.x), spanAC);
    dzA = z - a.z;                                 /* $f10 */
    xAC = ((dzA * slope) >> 8) + a.x;
    spanE = c.z - b.z;
    dzB = z - b.z;                                 /* $f14 */
    dzE = dzB;
    ex0 = b.x;
    ex1 = c.x;
    if (dzE < 0) { /* below b: the edge ab */
        spanE = b.z - a.z;
        dzE = z - a.z;
        ex1 = b.x;
        ex0 = a.x;
    }
    /* .L150A3D78 */
    spanE = spanE + 1;                             /* $f13 */
    slope = mips_div(shl8(ex1 - ex0), spanE);      /* dzE: $f12 */
    xE = ((dzE * slope) >> 8) + ex0;
    d0 = xE - x;
    d1 = xAC - x;
    step = -1;
    if (d0 < d1) step = 1;
    /* .L150A3DD4 */
    d0 = d0 - step;
    d1 = d1 + step;
    if ((d1 ^ d0) >= 0) return 0;

    top = a.y;
    if (top < b.y) top = b.y;
    /* .L150A3E00 */
    if (top < c.y) top = c.y;
    /* .L150A3E10 */
    top = shl8(top);
    slope = mips_div(shl8(c.y - a.y), spanAC);
    bottom = a.y;
    if (b.y < bottom) bottom = b.y;
    /* .L150A3E44 */
    if (c.y < bottom) bottom = c.y;
    /* .L150A3E68 */
    yAC = shl8(a.y) + dzA * slope;
    ey0 = b.y;
    ey1 = c.y;
    if (dzB < 0) {
        ey1 = b.y;
        ey0 = a.y;
    }
    /* .L150A3E94 */
    bottom = shl8(bottom);
    slope = mips_div(shl8(ey1 - ey0), spanE);
    yE = dzE * slope + shl8(ey0);
    slope = mips_div(shl8(yAC - yE), xAC - xE);
    h = yE + (((x - xE) * slope) >> 8);
    if (top < h) h = top;
    /* .L150A3F20 */
    if (h < bottom) h = bottom;
    /* .L150A3F30 */
    *height = h;
    return 1;
}

/* The registers the ground gatherers share with their common tail .L150A3BAC. */
typedef struct GroundScan {
    s32 x, z;              /* $a0, $a1 */
    GroundCandidate *next; /* $t2: the candidate being filled */
    s32 count;             /* $v0 */
    u8 *tris;              /* $t3: 12-byte triangles, three vertex words each */
    u8 *bounds;            /* $t4: per triangle the s16 minX, minZ, maxX, maxZ */
    u32 vtxBase;           /* $t0: added to the vertex words */
    s32 owner;             /* $gp */
    s32 prev;              /* $v1: the last triangle tested (the quadtree streams hold deltas from it) */
} GroundScan;

static void ground_begin(GroundScan *s, s32 x, s32 z) {
    s->x = x;
    s->z = z;
    s->next = gGroundCandidates;
    s->count = 0;
    s->tris = NULL;
    s->bounds = NULL;
    s->vtxBase = 0;
    s->owner = 0;
    /* $v1 is not set by the routines: the first entry of every leaf stream is an absolute index */
    s->prev = 0;
}

/* .L150A3BAC .. .L150A3F50: triangle `index` of the scan's tables; when (x, z) is over it, its height becomes a
 * candidate. 40 candidates at most: once 39 are counted, the last one is overwritten. */
static void ground_testTri(GroundScan *s, s32 index) {
    u32 off;
    s16 *bounds;
    u32 *tri;
    TriPt a, b, c;
    s32 height;

    s->prev = index;
    off = (u32)index << 3;
    bounds = (s16 *)(s->bounds + off);
    if (s->x < bounds[0] - 2) return;
    if (s->z < bounds[1] - 2) return;
    if (bounds[2] + 2 < s->x) return;
    if (bounds[3] + 2 < s->z) return;
    tri = (u32 *)(s->tris + off + (off >> 1));
    a = tri_point((s16 *)(tri[0] + s->vtxBase));
    b = tri_point((s16 *)(tri[1] + s->vtxBase));
    c = tri_point((s16 *)(tri[2] + s->vtxBase));
    tri_lowestZFirst(&a, &b, &c);
    if (!tri_heightAt(s->x, s->z, a, b, c, &height)) return;
    s->next->tri = (s32 *)tri;
    s->next->height = height;
    s->next->vtxBase = (s32)s->vtxBase;
    s->next->owner = s->owner;
    if (s->count != 39) {
        s->count++;
        s->next++;
    }
}

/* game/Collision/PropTris/proptris.s .L150A4A94: collision_gatherGroundTris before the quadtree exists: every
 * triangle of the current map. The routine leaves $gp (the maintainer) as its caller had it; the game's code keeps $gp at
 * 0, the world mesh's owner. */
static s32 ground_scanAllTris(s32 x, s32 z) {
    GroundScan s;
    s32 i, n;

    ground_begin(&s, x, z);
    s.bounds = (u8 *)gCurMapTriXZBounds;
    s.tris = (u8 *)gCurMapTris;
    n = gCurMapTriCount;
    for (i = 0; i != n; i++) { /* D_150A4AF4 */
        ground_testTri(&s, i);
    }
    return s.count;
}

/* The candidate ground hits of the world mesh under (x, z): the triangles of the first quadtree leaf that contains
 * (x, z), from its delta-coded triangle stream. */
s32 collision_gatherGroundTris(s32 x, s32 z) {
    GroundScan s;
    ZoneNode *node;
    u8 *p;
    s32 d, half, code, index;

    if (gMeshBuilt == 0) return ground_scanAllTris(x, z);
    D_800D3584 = 0;
    ground_begin(&s, x, z);
    s.bounds = (u8 *)gCurMapTriXZBounds;
    s.tris = (u8 *)gCurMapTris;
    node = gCurMapQuadTree;
    for (;;) { /* func_150A3B20 */
        half = node->halfSize;
        d = x - node->x;
        if (d <= 0) d = -d;
        /* .L150A3B38 */
        if (!(half < d)) {
            d = z - node->z;
            if (d < 0) d = -d;
            /* .L150A3B4C */
            if (!(half < d)) {
                if (node->child == 0) break; /* .L150A3B84: a leaf */
                node = (ZoneNode *)((u8 *)node + node->child);
                continue;
            }
        }
        /* .L150A3B68 */
        if (node->next == 0) return s.count; /* collision_groundQueryReturn */
        node = (ZoneNode *)((u8 *)node + node->next);
    }
    p = (u8 *)node + 0xE;
    for (;;) { /* D_150A3B88 */
        code = *p;
        if (code == 0) break;
        index = code & 0x7F;
        if (code == index) {
            index = index + s.prev; /* a byte: the delta from the previous triangle */
        } else {
            p++; /* two bytes: the index, big-endian, bit 15 set */
            index = (index << 8) | *p;
        }
        ground_testTri(&s, index); /* .L150A3BAC */
        p++;                       /* .L150A3F50 */
    }
    return s.count; /* collision_groundQueryReturn */
}

/* The height at (x, z) of a triangle given by its three vertex pointers (tri NULL) or by its vertices; *y gets it in
 * units. Returns 0 when (x, z) is not over the triangle or when tri's first or second 8 bytes are all zero, otherwise
 * the routine leaves y itself in $v0 (callers only test it against 0). */
s32 collision_getTriHeightAt(f32 x, f32 z, Vec3s **triVerts, Vec3s *tri, f32 *y) {
    s32 ix, iz, h;
    TriPt a, b, c;

    ix = cvt_w_s(x);
    iz = cvt_w_s(z);
    if (tri == NULL) {
        a = tri_point(&triVerts[0]->x);
        b = tri_point(&triVerts[1]->x);
        c = tri_point(&triVerts[2]->x);
    } else {
        /* .L150A4044: ldl/ldr of bytes 0..7 and 8..15 (zero tests, so the byte order does not matter) */
        u16 *w = (u16 *)tri;
        if ((w[0] | w[1] | w[2] | w[3]) == 0) return 0; /* .L150A3FBC */
        if ((w[4] | w[5] | w[6] | w[7]) == 0) return 0;
        a = tri_point(&tri[0].x);
        b = tri_point(&tri[1].x);
        c = tri_point(&tri[2].x);
    }
    tri_lowestZFirst(&a, &b, &c); /* func_150A40A8 */
    if (!tri_heightAt(ix, iz, a, b, c, &h)) return 0; /* .L150A43B0 */
    /* .L150A4388 */
    *y = 0.00390625f * (f32)h;
    return (s32)y;
}

/* ================================================================== PropGround */

/* The candidate ground hits of `count` props (db_Object_array indices) under (x, z), from their transformed
 * vertices (gObjectBlocks, collision_transformPropTris). */
s32 collision_gatherPropGroundTris(s32 x, s32 z, s32 count, u16 *props) {
    GroundScan s;
    u16 *end;
    WorldObject *obj;
    u32 first;
    s32 index, i, n;

    if (count == 0) return 0; /* .L150A43D8 */
    ground_begin(&s, x, z);
    end = props + count;
    while (props != end) { /* .L150A4460 */
        index = *props;
        props++;
        obj = &db_Object_array[index];
        first = (u32)obj->firstTri << 3;
        s.bounds = (u8 *)gCurMapTriXZBounds + first;
        s.tris = (u8 *)gCurMapTris + first + (first >> 1);
        s.vtxBase = (u32)gObjectBlocks[index];
        s.owner = index;
        if (s.vtxBase == 0) continue;
        n = obj->numTris;
        for (i = 0; i != n; i++) { /* D_150A44DC */
            ground_testTri(&s, i);
        }
    }
    return s.count; /* collision_groundQueryReturn */
}

/* ================================================================== ActorGround */

/* The candidate ground hits under (x, z) on the hit meshes of the other actors (collision_updateActorHitMesh). */
s32 collision_gatherActorGroundTris(s32 x, s32 z) {
    GroundScan s;
    Actor *actor, *end;
    s32 self, slot, model, i, n;

    ground_begin(&s, x, z);
    actor = movement_obj;
    end = &movement_obj[25];
    slot = -1;
    self = gCurrentActorSlot - 1; /* $f16 */
    for (;;) { /* .L150A5000 */
        slot++;
        if (end == actor) break;
        actor++;
        if (slot == self) continue;
        if (actor[-1].type == 0) continue;
        if ((actor[-1].noshove & 0x4000) == 0) continue;
        s.vtxBase = (u32)actor[-1].hit_vtx_array;
        s.bounds = (u8 *)actor[-1].hit_box_array;
        model = actor[-1].character_type;
        if (s.vtxBase == 0) continue;
        n = gModelTriCounts[model];
        s.tris = (u8 *)gModelTris[model];
        if (s.bounds == NULL) continue;
        s.owner = slot;
        for (i = 0; i != n; i++) { /* D_150A5070 */
            ground_testTri(&s, i);
        }
    }
    return s.count; /* .L150A5080 */
}

/* ================================================================== PropTris */

static const union {
    u32 u;
    f32 f;
} gPropTrisDegToRad = { 0x3C8EFA35 }; /* 0.017453292f (pi/180) */

/* A prop's transform as the assembly holds it in registers: out = (x * m0 + y * m1 + t) + z * m2, per column. */
typedef struct PropXform {
    f32 m00, m01, m02; /* $f2, $f6, $f5 */
    f32 m10, m11, m12; /* $f14, $f10, $f15 */
    f32 m20, m21, m22; /* $f16, $f12, $f17 */
    f32 tx, ty, tz;    /* $f3, $f4, $f7 */
} PropXform;

/* func_150A4670: the frame's identity matrix for objects without a transform (attach 0xFF), otherwise the object's
 * rotation (degrees), scale and position. */
static void proptris_getXform(WorldObject *obj, s32 buf, PropXform *xf) {
    f32 deg = gPropTrisDegToRad.f; /* $f20 */
    f32 a, c1, s1, ns1, c2, s2, ns2, c3, s3, ns3;
    f32 f10, f12, f9, f11, f2, f5, f18, f15, f19, f14, f16, f17, f1;
    f32 xs, ys, zs;

    if (obj->attach == 0xFF) {
        f32 *m = &gObjectIdentityMtxs[buf != 0 ? 1 : 0][0][0]; /* .L150A468C */
        xf->m00 = m[0];
        xf->m01 = m[1];
        xf->m02 = m[2];
        xf->m10 = m[4];
        xf->m11 = m[5];
        xf->m12 = m[6];
        xf->m20 = m[8];
        xf->m21 = m[9];
        xf->m22 = m[10];
        xf->tx = m[12];
        xf->ty = m[13];
        xf->tz = m[14];
        return;
    }
    /* .L150A46C0 */
    a = obj->t * deg;
    c1 = math_cos(a); /* $f1 */
    s1 = math_sin(a); /* $f3 */
    ns1 = -s1;        /* $f2 */
    a = obj->u * deg;
    c2 = math_cos(a); /* $f7 */
    s2 = math_sin(a); /* $f13 */
    a = obj->v * deg;
    ns2 = -s2; /* $f8 */
    c3 = math_cos(a); /* $f4 */
    s3 = math_sin(a); /* $f6 */
    f10 = c1 * c3;
    f12 = ns1 * c3;
    ns3 = -s3; /* $f5 */
    f9 = c1 * ns3;
    f11 = ns1 * ns3;
    f2 = c3 * c2;
    f5 = c3 * ns2;
    xs = obj->xScale;
    f18 = f9 * c2;
    ys = obj->yScale;
    f15 = s1 * s2;
    zs = obj->zScale;
    f19 = f9 * ns2;
    f14 = f18 + f15;
    f16 = s1 * c2;
    f18 = f11 * c2;
    f15 = f19 + f16;
    f16 = c1 * s2;
    f19 = f11 * ns2;
    f16 = f18 + f16;
    f1 = c1 * c2;
    xf->m00 = f2 * xs;
    f17 = f19 + f1;
    xf->m01 = s3 * xs;
    xf->tx = (f32)obj->x;
    xf->m02 = f5 * xs;
    xf->ty = (f32)obj->y + obj->yOffset;
    xf->m10 = f14 * ys;
    xf->tz = (f32)obj->z;
    xf->m11 = f10 * ys;
    xf->m12 = f15 * ys;
    xf->m20 = f16 * zs;
    xf->m21 = f12 * zs;
    xf->m22 = f17 * zs;
}

/* func_150A47E8, func_150A47FC: the object's numVertices source vertices through xf into dst (16-byte entries, x y z
 * only). A do-while, as in the assembly. */
static void proptris_transformVerts(WorldObject *obj, s16 *dst, PropXform *xf) {
    s16 *end = (s16 *)((u8 *)dst + ((u32)obj->numVertices << 4));
    s16 *src = (s16 *)obj->srcVertices;
    f32 x, y, z, r0, r1, r2, p;

    do {
        x = (f32)src[0];
        y = (f32)src[1];
        z = (f32)src[2];
        r0 = x * xf->m00;
        p = y * xf->m10;
        r0 = r0 + p;
        r0 = r0 + xf->tx;
        r0 = r0 + z * xf->m20;
        r1 = x * xf->m01;
        p = y * xf->m11;
        r1 = r1 + p;
        r1 = r1 + xf->ty;
        r1 = r1 + z * xf->m21;
        r2 = x * xf->m02;
        p = y * xf->m12;
        r2 = r2 + p;
        r2 = r2 + xf->tz;
        r2 = r2 + z * xf->m22;
        dst[0] = (s16)cvt_w_s(r0);
        dst[1] = (s16)cvt_w_s(r1);
        dst[2] = (s16)cvt_w_s(r2);
        dst += 8;
        src += 8;
    } while (dst != end);
}

/* .L150A48B0 .. .L150A4980: the x/z and y bounds of the object's triangles (from firstTri, numTris of them) from
 * its transformed vertices. A do-while, as in the assembly. */
static void proptris_updateBounds(WorldObject *obj, u32 vtxBase, u8 *xzTable, u8 *yTable, u8 *trisTable) {
    u32 first = (u32)obj->firstTri << 3;
    s16 *xz = (s16 *)(xzTable + first);
    u32 *tri = (u32 *)(trisTable + first + (first >> 1));
    s16 *yb = (s16 *)(yTable + (first >> 1));
    s16 *end = (s16 *)((u8 *)xz + ((u32)obj->numTris << 3));
    s16 *v;
    s32 minX, minY, minZ, maxX, maxY, maxZ, vx, vy, vz;
    u32 p, last;

    do { /* .L150A48D4 */
        v = (s16 *)(tri[0] + vtxBase);
        minX = maxX = v[0];
        minY = maxY = v[1];
        minZ = maxZ = v[2];
        p = tri[1] + vtxBase;
        last = tri[2] + vtxBase;
        for (;;) { /* .L150A4904: the second vertex, then the third */
            v = (s16 *)p;
            vx = v[0];
            vy = v[1];
            vz = v[2];
            if (vx < minX) minX = vx;
            else if (maxX < vx) maxX = vx;
            /* .L150A4928 */
            if (vy < minY) minY = vy;
            else if (maxY < vy) maxY = vy;
            /* .L150A4940 */
            if (vz < minZ) minZ = vz;
            else if (maxZ < vz) maxZ = vz;
            /* .L150A4958 */
            if (p == last) break;
            p = last;
        }
        xz[0] = minX;
        xz[2] = maxX;
        xz[1] = minZ;
        xz[3] = maxZ;
        xz += 4;
        yb[0] = minY;
        yb[1] = maxY;
        yb += 2;
        tri += 3;
    } while (xz != end);
}

/* The tables collision_transformPropTris loads once ($s4..$s7, $fp, $f23). */
typedef struct PropTables {
    u8 *xz;          /* $s4: gCurMapTriXZBounds */
    u8 *y;           /* $s5: gCurMapTriYBounds */
    u8 *tris;        /* $s6: gCurMapTris */
    void **blocks;   /* $s7: gObjectBlocks */
    WorldObject *objects; /* $fp: db_Object_array */
    u8 *delays;      /* $f23: gObjectBlockDelays */
} PropTables;

/* .L150A45A8 .. .L150A4988: one prop. arg2 0: transform its vertices into its frame block (made here, or the object's
 * per-frame vertices when it has them) unless it already has one, then update its triangle bounds unless it is
 * hidden. arg2 nonzero: transform into a temporary block, update the bounds, free the block. */
static void proptris_transformProp(s32 index, s32 arg2, s32 buf, PropTables *t) {
    void **block;
    WorldObject *obj;
    s16 *verts;
    void *temp = NULL; /* 0x54($sp) */
    PropXform xf;

    t->delays[index] = 3; /* in the delay slot: stored either way */
    block = &t->blocks[index];
    if (*block != NULL) return;
    obj = &t->objects[index];
    if (arg2 == 0 && (obj->state & 1)) {
        verts = (s16 *)obj->vertices[buf];
        *block = verts;
    } else {
        if (arg2 != 0) { /* .L150A4604 */
            verts = allocate_memory(obj->numVertices << 4, 1, 0, 2);
            temp = verts;
        } else {         /* .L150A4630 */
            if (obj->attach == 3 && *block != NULL) return;
            /* .L150A464C */
            verts = allocate_memory(obj->numVertices << 4, 1, 0, 2);
            *block = verts;
            if (verts == NULL) return;
        }
        proptris_getXform(obj, buf, &xf);         /* func_150A4670 */
        proptris_transformVerts(obj, verts, &xf); /* func_150A47E8 */
    }
    /* func_150A4898 */
    if (arg2 != 0 || (obj->viewFlags & 0x80) == 0) {
        proptris_updateBounds(obj, (u32)verts, t->xz, t->y, t->tris);
    }
    /* .L150A4988 */
    if (temp != NULL) heap_free(temp);
}

/* Transforms the collision vertices of `count` props (db_Object_array indices) and updates their triangle bounds in
 * the current map's tables. */
void collision_transformPropTris(s32 count, u16 *props, s32 arg2) {
    PropTables t;
    u16 *last;
    s32 buf;

    if (count == 0) return; /* .L150A49EC */
    last = props + (count - 1);
    buf = gDrawBufferIndex;
    t.xz = (u8 *)gCurMapTriXZBounds;
    t.y = (u8 *)gCurMapTriYBounds;
    t.tris = (u8 *)gCurMapTris;
    t.blocks = gObjectBlocks;
    t.objects = db_Object_array;
    t.delays = gObjectBlockDelays;
    do {
        proptris_transformProp(*props, arg2, buf, &t);
    } while (props++ != last); /* .L150A499C */
}

/* ================================================================== ActorHitMesh */

/* func_150A4F5C: frees the actor's hit mesh. */
static void hitmesh_free(Actor *actor) {
    s32 p;

    p = actor->hit_vtx_array;
    actor->hit_vtx_array = 0;
    if (p != 0) heap_free((void *)p);
    /* .L150A4F70 */
    p = actor->hit_box_array;
    actor->hit_box_array = 0;
    if (p != 0) heap_free((void *)p);
    /* .L150A4F84 */
    p = actor->hit_ylimit_array;
    actor->hit_ylimit_array = 0;
    if (p != 0) heap_free((void *)p);
}

/* While another active actor is within the actor's cull radius (in x/z), keeps its hit mesh: its model's vertices
 * through its bone matrices (hit_vtx_array, 16-byte entries) and its triangles' x/z bounds (hit_box_array) and y
 * bounds (hit_ylimit_array), which collision_gatherActorGroundTris reads. Otherwise frees it. */
void collision_updateActorHitMesh(Actor *actor) {
    Actor *other, *end;
    VtxRun *run;
    VtxTri *tri, *triEnd;
    f32 ax, az, r2, dx, dz;
    f32 *m;
    f32 m0, m1, m2, m3, m4, m5, m6, m7, m8, m9, m10, m11;
    f32 x, y, z, r0, r1, r2v, p, q;
    s32 model, runs, n, nverts, ntris;
    s32 vtxBuf, boxBuf, ylimBuf;
    s16 *dst, *src, *v, *box, *ylim;
    s32 minX, minY, minZ, maxX, maxY, maxZ, vx, vy, vz;

    if (actor->type == 0) goto release;
    if (actor->ob_matrix_ptr == NULL) goto release;
    if ((actor->noshove & 0x4000) == 0) goto release;
    model = actor->character_type;
    run = gModelVtxRuns[model];
    if (run == NULL) goto release;
    other = movement_obj;
    end = &movement_obj[25];
    ax = actor->xpos; /* $f12 */
    az = actor->zpos; /* $f14 */
    r2 = actor->cull_radius_xz;
    r2 = r2 * r2;     /* $f3 */
    for (;;) {        /* .L150A4BC0 */
        if (actor != other && other->type != 0) {
            dx = other->xpos - ax;
            dz = other->zpos - az;
            dx = dx * dx;
            dz = dz * dz;
            if (dx + dz <= r2) break; /* .L150A4C08 */
        }
        /* .L150A4BF8 */
        other++;
        if (other == end) goto release;
    }

    /* .L150A4C08 */
    runs = gModelVtxRunCounts[model] - 1;
    nverts = gModelVertexCounts[model];
    vtxBuf = actor->hit_vtx_array;
    if (vtxBuf == 0) {
        vtxBuf = (s32)allocate_memory(nverts << 4, 1, 1, 2);
        if (vtxBuf == 0) goto release;
        actor->hit_vtx_array = vtxBuf;
    }
    /* .L150A4C58 */
    ntris = gModelTriCounts[model];
    boxBuf = actor->hit_box_array;
    if (boxBuf == 0) {
        boxBuf = (s32)allocate_memory(ntris << 3, 1, 1, 2);
        if (boxBuf == 0) goto release;
        actor->hit_box_array = boxBuf;
    }
    /* .L150A4C94 */
    ylimBuf = actor->hit_ylimit_array;
    if (ylimBuf == 0) {
        ylimBuf = (s32)allocate_memory(ntris << 2, 1, 1, 2);
        if (ylimBuf == 0) goto release;
        actor->hit_ylimit_array = ylimBuf;
    }

    dst = (s16 *)vtxBuf;
    do { /* .L150A4CBC: one vertex run, through its bone's matrix */
        src = (s16 *)run->start;
        n = run->count;
        m = (f32 *)((u8 *)actor->ob_matrix_ptr + (run->mtxIndex << 6));
        run++;
        if (n != 0) {
            m0 = m[0];
            m1 = m[1];
            m2 = m[2];
            m3 = m[4];
            m4 = m[5];
            m5 = m[6];
            m6 = m[8];
            m7 = m[9];
            m8 = m[10];
            m9 = m[12];
            m10 = m[13];
            m11 = m[14];
            for (; n != 0; n--) { /* .L150A4D10 */
                x = (f32)src[0];
                y = (f32)src[1];
                z = (f32)src[2];
                r0 = m0 * x;
                p = m3 * y;
                r0 = r0 + p;
                q = m6 * z;
                q = q + m9;
                r0 = r0 + q;
                r1 = m1 * x;
                p = m4 * y;
                q = m7 * z;
                r1 = r1 + p;
                q = q + m10;
                r1 = r1 + q;
                r2v = m2 * x;
                p = m5 * y;
                q = m8 * z;
                r2v = r2v + p;
                q = q + m11;
                r2v = r2v + q;
                dst[0] = (s16)cvt_w_s(r0);
                dst[1] = (s16)cvt_w_s(r1);
                dst[2] = (s16)cvt_w_s(r2v);
                src += 8;
                dst += 8;
            }
        }
        /* .L150A4DB0 */
    } while (runs-- != 0);

    tri = gModelTris[model];
    triEnd = tri + gModelTriCounts[model];
    box = (s16 *)boxBuf;
    ylim = (s16 *)ylimBuf;
    do { /* .L150A4DF4: a triangle's bounds */
        v = (s16 *)(tri->v[0] + vtxBuf);
        minX = maxX = v[0];
        minY = maxY = v[1];
        minZ = maxZ = v[2];
        v = (s16 *)(tri->v[1] + vtxBuf);
        vx = v[0];
        vy = v[1];
        vz = v[2];
        if (vx < minX) minX = vx;
        else if (maxX < vx) maxX = vx;
        /* .L150A4E44 */
        if (vy < minY) minY = vy;
        else if (maxY < vy) maxY = vy;
        /* .L150A4E5C */
        if (vz < minZ) minZ = vz;
        else if (maxZ < vz) maxZ = vz;
        /* .L150A4E74 */
        v = (s16 *)(tri->v[2] + vtxBuf);
        vx = v[0];
        vy = v[1];
        vz = v[2];
        if (vx < minX) minX = vx;
        else if (maxX < vx) maxX = vx;
        /* .L150A4E9C */
        box[0] = minX;
        if (vz < minZ) minZ = vz;
        else if (maxZ < vz) maxZ = vz;
        /* .L150A4EB8 */
        box[2] = maxX;
        if (vy < minY) minY = vy;
        else if (maxY < vy) maxY = vy;
        /* .L150A4ED4 */
        box[1] = minZ;
        box[3] = maxZ;
        tri++;
        ylim[0] = minY;
        ylim[1] = maxY;
        ylim += 2;
        box += 4;
    } while (tri != triEnd);
    return; /* func_150A4EF4 */

release:
    hitmesh_free(actor); /* func_150A4F5C */
}

/* ================================================================== PropQuery, PropBoxQuery */

/* The props (db_Object_array indices) whose bounds overlap the box from (x, z) to (ix, iz) and, unless their status
 * has bit 0x40, the y range from minY to maxY; the object group - 1 is left out. Props whose status has no 0x60 bit
 * go to gSurfSetA (the count is returned), the others (status 0x40 or 0x60; 0x20 ones are skipped) to gSurfSetB
 * (their count in *groups). */
s32 collision_findPropsInBox(s16 x, s16 z, s32 *groups, u16 group, s32 ix, s32 iz, s32 minY, s32 maxY) {
    WorldObject *obj, *end;
    u16 *setA = gSurfSetA; /* $t9 */
    u16 *setB = gSurfSetB; /* $v1 */
    s32 countA = 0, countB = 0, index = 0, skip, kind, r, c, count;

    *groups = 0;
    count = gWorldObjectCount;
    if (count == 0) return 0; /* .L150A64C0 (game/View/CylinderInView/cylinderinview.s) */
    skip = (s32)group - 1;
    obj = db_Object_array;
    end = (WorldObject *)((u8 *)obj + (u32)count * 0xA0);
    do { /* .L150A6628 */
        if (obj->inactive != 0) goto next;
        kind = obj->object_status & 0x60;
        if (kind == 0x20) goto next;
        r = obj->cullRadiusXZ;
        c = obj->x;
        if (!(c - r < ix)) goto next;
        if (!(x < c + r)) goto next;
        c = obj->z;
        if (!(c - r < iz)) goto next;
        if (!(z < c + r)) goto next;
        if ((obj->object_status & 0x40) != 0x40) {
            r = obj->cullRadiusY;
            c = obj->y;
            if (!(c - r < maxY)) goto next;
            if (!(minY < c + r)) goto next;
        }
        /* .L150A66CC */
        if (index == skip) goto next;
        if (kind != 0) {
            countB++;
            *setB = index;
            setB++;
        } else { /* .L150A66F0 */
            countA++;
            *setA = index;
            setA++;
        }
    next: /* func_150A66FC */
        obj++;
        index++;
    } while (obj != end);
    *groups = countB;
    return countA;
}

/* collision_findPropsInBox at the point (x, z), over all heights. */
s32 collision_findPropsAt(s16 x, s16 z, s32 *groups, u16 mask) {
    return collision_findPropsInBox(x, z, groups, mask, x, z, -10000, 20000);
}

/* game/View/CylinderInView/cylinderinview.s collision_findPropsBelow: collision_findPropsInBox at the point (x, z)
 * from height -10000 up to y, no object left out (group 0). The assembly returns collision_findPropsInBox's count in
 * $v0, and game/Collision/WallCollide/wallcollide.s uses it; the header declares the function void, which is kept. */
s32 port_findPropsBelow(s16 x, s16 z, s32 *groups, s32 y) {
    return collision_findPropsInBox(x, z, groups, 0, x, z, -10000, y);
}
void collision_findPropsBelow(s16 x, s16 z, s32 *groups, s32 y) { port_findPropsBelow(x, z, groups, y); }

/* func_150A6538: nothing calls it. Like collision_findPropsAt, but it does not write the box's far corner (the fifth
 * and sixth stack arguments): collision_findPropsInBox reads two words of its frame that it never sets, here
 * ix and iz. It also stores $ra in its caller's frame (0x20 above its own $sp). */
static s32 __attribute__((unused)) func_150A6538(s16 x, s16 z, s32 *groups, u16 mask, s32 ix, s32 iz) {
    return collision_findPropsInBox(x, z, groups, mask, ix, iz, -10000, 20000);
}

/* Sets bit `index` (camera view) of the first halfword of every zone node of gCurMapQuadTree from the zone
 * visibility stream of camera index's current zone (gViewCameraZones[index]): values decoded with gBitmapCodeTree
 * from the bit stream D_800BE5D0, each giving the bits of eight nodes in tree order. */
void func_150A6760(s32 index) {
    u8 *bits = (u8 *)D_800BE5D0;
    u32 keep;
    ZoneNode *node;
    ZoneCodeStart *start;
    s16 *tree, *code;
    s32 group, bit, byte, value;

    if (bits == NULL) return; /* .L150A6850 */
    keep = ~(1u << (index & 31));
    node = gCurMapQuadTree;
    group = 0;
    start = (ZoneCodeStart *)((u8 *)D_800BE5D4 + gViewCameraZones[index] * 4);
    bit = start->bit;
    bits = bits + start->byte;
    byte = *bits;
    tree = gBitmapCodeTree;
    value = 0; /* always decoded before its first use: group starts at 0 */
    if (node == NULL) return;
    for (;;) { /* .L150A67C8 */
        code = tree;
        if (group == 0) {
            for (;;) { /* func_150A67D0 */
                value = code[0];
                if (value >= 0) break;
                if (bit-- == 0) {
                    bits++;
                    byte = *bits;
                    bit = 7;
                }
                /* .L150A67F0 */
                code = (s16 *)((u8 *)tree + ((((u32)byte >> (bit & 31)) & 1) ? code[2] : code[1]));
            }
        }
        /* .L150A680C */
        node->unk0 = (s16)(((s32)node->unk0 & keep) | (((((u32)value >> (group & 31)) & 1)) << (index & 31)));
        if (group < 7) group++;
        else group = 0;
        /* .L150A6838 */
        if (node->child != 0) {
            node = (ZoneNode *)((u8 *)node + node->child);
        } else if (node->next != 0) {
            node = (ZoneNode *)((u8 *)node + node->next);
        } else {
            return;
        }
    }
}
