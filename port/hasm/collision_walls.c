/* C rewrite of game/Collision/WallCollide/wallcollide.s: collision_resolveMapWalls (pushes an actor out of the
 * walls of the current collision map while it moves to a target) and collision_findLedge (finds the ledge in front
 * of it). Both share one body (func_150AB228); four code addresses that each entry stores at 0x1D0..0x1DC of the
 * frame pick their variants:
 *
 *   slot   collision_resolveMapWalls      collision_findLedge
 *   0x1D0  D_150AB4A8 (wall_box)          D_150AB40C (wall_ledgeBox)          the test box
 *   0x1D4  func_150AB644 (the tree walk)  D_150AB60C (wall_ledgeFacing), then func_150AB644
 *   0x1D8  D_150AB988 (wall_testTri)      func_150AC480 (wall_testLedgeTri)   one candidate triangle
 *   0x1DC  D_150AC2AC (wall_store)        D_150AC9B0 (straight to the epilogue)
 *
 * The assembly keeps its state in callee-saved registers and frame slots shared by all the routines; here they are
 * the fields of WallCtx, named after the register or the slot. Its loop (func_150AB644: walk the zone tree,
 * func_150AB6F0: decode the next triangle, the 0x1D8 test, back to func_150AB6F0) is the state machine of wall_run.
 * Every test ends at func_150AB6F0. A wall that moves the actor goes through func_150AC1B4, which loads $t0 with
 * func_150AB6F0 and falls into func_150AC1C4, the shared subroutine that recomputes the swept box and returns with
 * `jr $t0`: so after a push the walk goes on with the next triangle (wall_moved).
 *
 * Each routine follows its assembly's operations in order (see port/hasm/math.c for the rules). The data read here
 * is all in host order: the zone tree and the triangle bounds are built by the game's C (quadtree.c), a leaf's
 * triangle stream is bytes, the vertices are Vtx or the s16 copies written by the prop and hit-mesh routines, the
 * materials are converted by the level-model loader.
 */
#include <ultra64.h>
#include "conker/actor.h"
#include "conker/collision.h"
#include "conker/gfx.h"
#include "conker/math.h"
#include "conker/model.h"

typedef union {
    f32 f;
    u32 u;
} FBits;
static f32 bits_f(u32 u) {
    FBits b;
    b.u = u;
    return b.f;
}
static u32 f_bits(f32 f) {
    FBits b;
    b.f = f;
    return b.u;
}

extern float sqrtf(float);
extern float sinf(float);
extern float cosf(float);
#include "hasm_fpconv.h" /* cvt_w_s, trunc_w_s: the FPU's conversions, out of range as the reference runtime gives them */
/* abs.s */
static f32 abs_s(f32 x) { return __builtin_fabsf(x); }
/* The unordered FPU compares: c.ult.s (a < b or unordered) and c.ule.s (a <= b or unordered). */
#define C_ULT(a, b) (!((a) >= (b)))
#define C_ULE(a, b) (!((a) > (b)))

/* The file's .rodata, as words. */
#define WALL_DEG_TO_RAD bits_f(0x3C8EFA35)   /* gWallCollideDegToRad: 0.017453292f (pi/180) */
#define WALL_LEDGE_MIN_UP bits_f(0x3F666666) /* gWallCollideDegToRad + 4: 0.9f */
#define WALL_STEEP_SLOPE bits_f(0x47AFC800)  /* D_8009F6F8: 90000.0f */
#define WALL_LEDGE_REACH2 bits_f(0x43DC8000) /* D_8009F6FC: 441.0f */
#define WALL_RAD_TO_DEG bits_f(0x42652EE1)   /* gWallCollideRadToDeg: 57.29578f (180/pi) */

/* game/Collision/Probe/probe.c defines these; no header declares them. */
extern f32 gProbeHeight;
extern f32 gProbeMidHeight;

/* game/Math/TriCube/tricube.s, written by another family; no prototype yet. Its private convention takes the
 * triangle's nine coordinates in $f23..$f31 (x0 y0 z0 x1 y1 z1 x2 y2 z2, here tri) and the box's half sizes in
 * $f0..$f2, the box centred on the origin. Returns 1 when they do not overlap, 0 when they do; it then leaves the
 * triangle's plane in gTriPlaneNormalX/Y/Z and gTriPlaneDist (math_storeTriPlane). The registers this file relies
 * on after the call ($f23..$f31, $s0..$s7, $fp, $gp) are not changed by it. */
extern s32 math_triCubeOverlap(Tri3f *tri, f32 halfX, f32 halfY, f32 halfZ);

/* collision_findPropsBelow (game/View/CylinderInView/cylinderinview.s). The header declares it void, but it returns
 * collision_findPropsInBox's $v0 (the number of props written to gSurfSetA), which this file uses: this name is the
 * same symbol with that result. */
extern s32 port_findPropsBelow(s16 x, s16 z, s32 *groups, s32 y); /* collision_query.c: with the count */
#define wall_findPropsBelow port_findPropsBelow

/* The per-triangle bounds of game/Collision/QuadTree/quadtree.c (struct XZRange, struct YRange), and the same
 * layout in an actor's hit_box_array / hit_ylimit_array. */
typedef struct WallXZ {
    s16 minX;
    s16 minZ;
    s16 maxX;
    s16 maxZ;
} WallXZ;
typedef struct WallY {
    s16 min;
    s16 max;
} WallY;

typedef struct WallCtx {
    s32 ledge; /* 0: collision_resolveMapWalls, 1: collision_findLedge (the code addresses at 0x1D0..0x1DC) */
    /* registers kept across the routines */
    ZoneNode *node;     /* $s0: zone-tree cursor, NULL past the last leaf */
    s32 propCount;      /* $s1: props under the actor (map 2), 0 otherwise */
    s32 minX;           /* $s2..$s5: the swept box (func_150AC1C4) */
    s32 maxX;
    s32 minZ;
    s32 maxZ;
    s32 tri;            /* $s6: triangle index */
    u8 *stream;         /* $s7: the leaf's triangle stream */
    s32 midY;           /* $fp: the actor's y, rounded */
    s32 seenCount;      /* $gp, saved at 0x68: entries of seen */
    WallXZ *xzBounds;   /* $a2 */
    WallY *yBounds;     /* $a3 */
    /* the frame */
    u32 mask;           /* 0x28: material bits a triangle must have */
    f32 dirZ;           /* 0x2C: the frame's direction: (dirX, dirZ) = (sin, -cos) of the heading */
    f32 dirX;           /* 0x30 */
    f32 pos[3];         /* 0x34: the actor's position, moved out of the walls */
    f32 target[3];      /* 0x40: where it moves to (x, y, z) */
    u32 yspd;           /* 0x4C: the actor's yspd word; 0 makes wall_store clear yspd */
    f32 dy;             /* 0x50: yspd, then pos y - target y */
    f32 midHeight;      /* 0x54: gProbeMidHeight */
    f32 half[3];        /* 0x58: gTestBoxHalfWidth, gTestBoxHalfHeight, gTestBoxHalfDepth */
    s32 prevTri;        /* 0x64: the previous index of the triangle stream */
    u16 seen[100];      /* 0x6C: map triangles already tested */
    f32 centre[3];      /* 0x134: the box centre */
    Actor *actor;       /* 0x140 */
    u32 sel;            /* 0x148: 0 (map), the prop's index (map 2) or the movement_obj entry (map 3) */
    u32 selEnd;         /* 0x14C: the prop's first triangle, or the end of movement_obj */
    u32 vtxBase;        /* 0x150: added to the triangles' vertex words */
    s32 listPos;        /* 0x154: the prop's position in gSurfSetA, or the actor's triangle count */
    s32 width;          /* 0x158 (actor_computeSize's outWidth) */
    s32 depth;          /* 0x15C (outDepth) */
    f32 radius;         /* 0x160: walls only, (f32)depth */
    s32 result;         /* 0x164: 1 when a wall moved the actor */
    s32 arg4;           /* 0x168 */
    u32 matFlag;        /* 0x16C: the triangle's material bit 0x01000000 */
    f32 ledgeLow;       /* 0x1E0 */
    f32 ledgeHigh;      /* 0x1E4 */
    f32 ledgeNearX;     /* 0x1E8: the best edge: the point of its line nearest the actor */
    f32 ledgeNearZ;     /* 0x1EC */
    f32 ledgeSlope;     /* 0x1F0 */
    f32 ledgeIcept;     /* 0x1F4 */
    f32 ledgeX1;        /* 0x1F8 */
    f32 ledgeX2;        /* 0x200 */
    f32 ledgeBest;      /* 0x208: its squared distance */
    f32 tv[9];          /* 0x20C: the triangle in the box's frame */
} WallCtx;

/* Frame slot 0x144: the movement_obj index + 1 of the actor whose hit mesh is walked (map 3). The prop walk (map 2)
 * reads it too, without setting it, in the arg4 == 0 case of wall_testTri: on the N64 the slot then still holds
 * what the previous call, collision_resolveActorWalls' set 3 one, left there. This static keeps that value. */
static s32 sWallActorSlot;

enum { WALL_WALK, WALL_NEXT, WALL_TEST, WALL_DONE };

/* Edges (A, B) of a triangle in the order the routines take them: (v1, v0), (v2, v1), (v0, v2). */
static const u8 kEdgeA[3] = { 3, 6, 0 };
static const u8 kEdgeB[3] = { 0, 3, 6 };

/* (actor - movement_obj) / 0x32C: the assembly divides the byte offset (div, signed). */
static s32 wall_actorNum(Actor *actor) {
    return (s32)((u32)actor - (u32)movement_obj) / 0x32C;
}

/* ------------------------------------------------------------------ func_150AC1C4 */
/* The swept box from the actor's position (px, py, pz) to the target, widened by width, and the direction of the
 * move. Private convention: (px, py, pz) in $f6..$f8, the target in $f29..$f31; it returns with `jr $t0`, the caller
 * continues. */
static void wall_setBounds(WallCtx *c, f32 px, f32 py, f32 pz) {
    f32 tx = c->target[0], ty = c->target[1], tz = c->target[2];
    f32 dx, dy, dz, l, l2, xlo, xhi, zlo, zhi;

    c->midY = cvt_w_s(py);
    dx = px - tx;
    dy = py - ty;
    dz = pz - tz;
    c->dy = dy;
    l = dx * dx;
    l2 = dz * dz;
    l = l + l2;
    if (!(l == 0.0f)) {
        l = sqrtf(l);
        dz = -dz;
        dx = dx / l;
        c->dirX = dx;
        dz = dz / l;
        c->dirZ = dz;
    }
    /* .L150AC218 */
    if (C_ULT(tx, px)) {
        xlo = tx;
        xhi = px;
    } else {
        xlo = px;
        xhi = tx;
    }
    /* func_150AC238 */
    if (C_ULT(tz, pz)) {
        zlo = tz;
        zhi = pz;
    } else {
        zlo = pz;
        zhi = tz;
    }
    /* func_150AC258 */
    c->minX = trunc_w_s(xlo) - c->width;
    c->maxX = trunc_w_s(xhi) + c->width;
    c->minZ = trunc_w_s(zlo) - c->width;
    c->maxZ = trunc_w_s(zhi) + c->width;
}

/* func_150AC1B4: a wall moved the actor (pos). It sets the result, then falls into func_150AC1C4 with $t0 =
 * func_150AB6F0: the walk continues with the next triangle (the caller returns WALL_NEXT). */
static void wall_moved(WallCtx *c) {
    c->result = 1;
    wall_setBounds(c, c->pos[0], c->pos[1], c->pos[2]);
}

/* ------------------------------------------------------------------ the test boxes (slot 0x1D0) */
/* D_150AB4A8 (collision_resolveMapWalls) */
static void wall_box(WallCtx *c, s32 depth, s32 width, f32 fdepth) {
    f32 w, d, dx, dz;

    c->radius = fdepth;
    c->depth = depth;
    c->width = width;
    c->midHeight = gProbeMidHeight;
    d = (f32)c->depth;
    d = d * 2.0f;
    dx = c->target[0];
    dz = c->target[2];
    dx = dx - c->actor->xpos;
    dx = dx * dx;
    dz = dz - c->actor->zpos;
    dz = dz * dz;
    dx = dx + dz;
    dx = sqrtf(dx);
    d = d + dx;
    w = (f32)c->width;
    w = w * 2.0f;
    math_setTestBox(w, gProbeHeight, d);
    /* falls into func_150AB540 */
}

/* D_150AB40C (collision_findLedge) */
static void wall_ledgeBox(WallCtx *c, s32 depth, s32 width) {
    f32 w, d, h;

    /* lw $t1, 0x28(actor): read (shad) and not used */
    depth = depth + 10;
    width = width + 10;
    c->depth = depth;
    c->width = width;
    c->ledgeLow = 64.0f;
    c->ledgeHigh = 65.0f;
    c->midHeight = gProbeMidHeight;
    d = (f32)c->depth;
    d = d * 2.0f;
    w = (f32)c->width;
    w = w * 2.0f;
    h = gProbeHeight;
    h = h + 0.0f;
    math_setTestBox(w, h, d);
    /* j func_150AB540 */
}

/* ------------------------------------------------------------------ func_150AB540, D_150AB5C8 */
static void wall_begin(WallCtx *c) {
    s32 k;

    for (k = 0; k < 100; k++) c->seen[k] = 0xFFFF;
    c->seenCount = 0;
    c->dirX = 0.0f;
    c->dirZ = -1.0f;
    c->pos[0] = c->actor->xpos;
    c->pos[1] = c->actor->ypos;
    c->pos[2] = c->actor->zpos;
    wall_setBounds(c, c->pos[0], c->pos[1], c->pos[2]); /* jal func_150AC1C4, $t0 = D_150AB5C8 */
    /* D_150AB5C8 */
    c->yspd = f_bits(c->actor->yspd);
    c->dy = bits_f(c->yspd);
    c->half[0] = gTestBoxHalfWidth;
    c->half[1] = gTestBoxHalfHeight;
    c->half[2] = gTestBoxHalfDepth;
    c->node = gCurMapQuadTree;
    /* jr 0x1D4 */
}

/* D_150AB60C (collision_findLedge, slot 0x1D4): the frame faces the actor's heading; falls into func_150AB644. */
static void wall_ledgeFacing(WallCtx *c) {
    f32 a = c->actor->theta;
    a = a * WALL_DEG_TO_RAD;
    c->dirX = sinf(a);
    c->dirZ = -cosf(a);
}

/* ------------------------------------------------------------------ func_150AB644 .. func_150AB6B0 */
/* Walks the zone tree to the next leaf that the swept box overlaps. Returns WALL_NEXT at func_150AB6F0 (a leaf's
 * triangle stream is entered, or, map 3, the actors are walked instead), WALL_DONE at func_150AC2A0. */
static s32 wall_walkTree(WallCtx *c) {
    ZoneNode *n;
    s32 off;

    for (;;) {
        /* func_150AB644 */
        if (c->propCount == 0 && c->sel != 0) return WALL_NEXT;
        /* .L150AB654 */
        n = c->node;
        if (!(c->maxX < n->x - n->halfSize) && !(n->x + n->halfSize < c->minX) && !(c->maxZ < n->z - n->halfSize) &&
            !(n->z + n->halfSize < c->minZ)) {
            /* func_150AB6B0: overlapped: its first child, or the leaf's triangles */
            off = n->child;
            c->node = (ZoneNode *)((u8 *)n + off);
            if (off != 0) continue;
            c->stream = (u8 *)n + 0xE;
            off = n->next;
            c->node = off == 0 ? NULL : (ZoneNode *)((u8 *)n + off);
            if (c->propCount != 0) {
                c->stream = c->stream + c->selEnd;
                c->prevTri = (s32)c->selEnd - 1;
            }
            /* .L150AB6EC: lw $gp, 0x68($sp) (c->seenCount) */
            return WALL_NEXT;
        }
        /* .L150AB69C: the next sibling */
        off = n->next;
        c->node = (ZoneNode *)((u8 *)n + off);
        if (off != 0) continue;
        return WALL_DONE;
    }
}

/* ------------------------------------------------------------------ func_150AB8DC .. .L150AB980 */
/* The triangle's bounds against the swept box and the actor's height; map triangles are tested once each (they can
 * be in several leaves; up to 100 are remembered). Returns WALL_TEST (jr 0x1D8) or WALL_NEXT. */
static s32 wall_boxTest(WallCtx *c, const WallXZ *xz) {
    const WallY *yr;
    s32 k;

    if (!(xz->minX < c->maxX)) return WALL_NEXT;
    if (!(c->minX < xz->maxX)) return WALL_NEXT;
    if (!(xz->minZ < c->maxZ)) return WALL_NEXT;
    if (!(c->minZ < xz->maxZ)) return WALL_NEXT;
    yr = &c->yBounds[c->tri];
    if (!(yr->min < c->midY + 200)) return WALL_NEXT;
    if (!(c->midY - 200 < yr->max)) return WALL_NEXT;
    if (c->sel == 0 && c->propCount == 0) {
        /* .L150AB950 */
        for (k = 0; k < c->seenCount; k++)
            if ((s32)c->seen[k] == c->tri) return WALL_NEXT;
        /* .L150AB968 */
        if (c->seenCount != 100) {
            c->seen[c->seenCount] = (u16)c->tri;
            c->seenCount++;
        }
    }
    /* .L150AB980 */
    return WALL_TEST;
}

/* ------------------------------------------------------------------ func_150AB6F0 .. func_150AB8B8 */
/* The next triangle: of the leaf's stream (maps 0..2) or of the other actors' hit meshes (map 3). Returns
 * WALL_TEST, WALL_NEXT (rejected: func_150AB6F0 again), WALL_WALK (the leaf is over: func_150AB644) or
 * WALL_DONE (func_150AC2A0). */
static s32 wall_nextTri(WallCtx *c) {
    u32 material;
    s32 t4, t8;
    const WallXZ *xz;
    WorldObject *o;
    Actor *obj;

    /* func_150AB6F0 */
    if (c->propCount == 0 && c->sel != 0) {
        c->tri++;
        if (c->tri == c->listPos) {
            /* .L150AB718: the next other actor that collides and has a hit mesh */
            u32 a = c->sel;
            s32 num = sWallActorSlot;
            for (;;) {
                a += 0x32C;
                num++;
                if (a == c->selEnd) return WALL_DONE;
                if (a == (u32)c->actor) continue;
                obj = (Actor *)a;
                if (obj->type == 0) continue;
                if (!(obj->noshove & 0x4000)) continue;
                if (obj->hit_vtx_array == 0) continue;
                break;
            }
            c->sel = a;
            sWallActorSlot = num;
            c->vtxBase = (u32)obj->hit_vtx_array;
            gCurMapTris = (MeshTri *)gModelTris[obj->character_type];
            c->listPos = gModelTriCounts[obj->character_type];
            c->tri = 0;
        }
        /* .L150AB790 */
        obj = (Actor *)c->sel;
        xz = (const WallXZ *)obj->hit_box_array + c->tri;
        c->yBounds = (WallY *)obj->hit_ylimit_array;
        return wall_boxTest(c, xz); /* j func_150AB8DC */
    }
    /* .L150AB7B4: the next entry of the stream: a byte delta below 0x80, else a big-endian halfword index with
     * bit 15 set; 0 ends it */
    c->xzBounds = (WallXZ *)gCurMapTriXZBounds;
    c->yBounds = (WallY *)gCurMapTriYBounds;
    t8 = c->prevTri;
    t4 = *c->stream++;
    c->tri = t4 & 0x7F;
    if (t4 == 0) {
        /* .L150AC290 (sw $gp, 0x68($sp): c->seenCount) */
        if (c->node == NULL) return WALL_DONE;
        return WALL_WALK;
    }
    if (c->tri == t4) {
        c->tri = c->tri + t8;
    } else {
        t4 = *c->stream++;
        c->tri = (c->tri << 8) | t4;
    }
    /* .L150AB7F0 */
    if (c->propCount != 0) {
        u32 first = c->selEnd, numTris;
        o = &db_Object_array[c->sel];
        numTris = o->numTris;
        if (!(c->tri < (s32)(numTris + first))) {
            /* past the prop's triangles: the next prop of gSurfSetA, from its first triangle */
            s32 k = c->listPos + 1;
            u32 newFirst;
            c->listPos = k;
            if (k == c->propCount) return WALL_DONE;
            c->sel = gSurfSetA[k];
            o = &db_Object_array[c->sel];
            newFirst = o->firstTri;
            c->tri = newFirst;
            c->selEnd = newFirst;
            c->vtxBase = (u32)gObjectBlocks[c->sel];
            c->stream = (u8 *)((u32)c->stream + newFirst - first - numTris);
            material = (u32)o->floorHitAttrib;
            goto func_150AB8B8;
        }
    }
    /* .L150AB89C */
    material = 0;
    if (gMeshTriMaterials != NULL) material = gMeshTriMaterials[c->tri];
func_150AB8B8:
    c->prevTri = c->tri;
    xz = &c->xzBounds[c->tri];
    if ((material & c->mask) != c->mask) return WALL_NEXT;
    c->matFlag = material & 0x01000000;
    return wall_boxTest(c, xz); /* func_150AB8DC */
}

/* ------------------------------------------------------------------ func_150AC344 */
/* The triangle's three vertices (their words plus vtxBase point at s16 x, y, z) relative to the centre (cx, cy, cz)
 * and turned into the frame (s, cs) = (dirX, dirZ): v[0..8] are the assembly's $f23..$f31. */
static void wall_loadTri(const u32 *tri, u32 vtxBase, f32 s, f32 cs, f32 cx, f32 cy, f32 cz, f32 *v) {
    s32 k;

    for (k = 0; k < 3; k++) {
        /* func_150AC350 */
        const s16 *p = (const s16 *)(tri[k] + vtxBase);
        f32 x = (f32)p[0], y = (f32)p[1], z = (f32)p[2];
        f32 f3, f4, f5, f6;
        x = x - cx;
        y = y - cy;
        z = z - cz;
        f3 = x * cs;
        f4 = z * s;
        f5 = x * s;
        f6 = z * cs;
        v[k * 3 + 1] = y;
        v[k * 3 + 0] = f3 + f4;
        v[k * 3 + 2] = f6 - f5;
    }
}

/* ------------------------------------------------------------------ func_150ABD20 .. func_150ABE90 */
/* Projects the point (px, py, pz) onto the triangle's plane and tells whether it falls inside the triangle c->tv:
 * returns 1 (inside) or 0 ($t0). *outF4 gets the assembly's $f4 on return, the second edge's cross product along
 * the dominant axis, which the caller compares (see wall_resolve). */
static s32 wall_pointInTri(WallCtx *c, f32 nx, f32 ny, f32 nz, f32 d, f32 px, f32 py, f32 pz, f32 *outF4) {
    f32 cross[9]; /* 0x230 */
    f32 t, f4, f5, qx, qy, qz, ax, ay, az, c0, c1, c2;
    s32 i, comp, bits;

    t = nx * px;
    f4 = ny * py;
    f5 = nz * pz;
    t = d - t;
    t = t - f4;
    t = t - f5;
    f4 = nx * nx;
    f5 = ny * ny;
    f4 = f4 + f5;
    f5 = nz * nz;
    f4 = f4 + f5;
    t = t / f4;
    qx = t * nx;
    qx = qx + px;
    qy = t * ny;
    qy = qy + py;
    qz = t * nz;
    qz = qz + pz;
    for (i = 0; i < 3; i++) {
        /* .L150ABD7C, func_150ABDE0: (edge) x (point - its start) */
        const f32 *a = &c->tv[kEdgeA[i]], *b = &c->tv[kEdgeB[i]];
        f32 ex = a[0] - b[0], ey = a[1] - b[1], ez = a[2] - b[2];
        f32 rx = qx - b[0], ry = qy - b[1], rz = qz - b[2];
        f32 m, n;
        m = ey * rz;
        n = ez * ry;
        cross[i * 3 + 0] = m - n;
        m = ez * rx;
        n = ex * rz;
        cross[i * 3 + 1] = m - n;
        m = ex * ry;
        n = ey * rx;
        cross[i * 3 + 2] = m - n;
    }
    ax = abs_s(cross[0]);
    ay = abs_s(cross[1]);
    az = abs_s(cross[2]);
    if (ax <= ay) {
        /* .L150ABE80 */
        comp = !C_ULE(az, ay) ? 2 : 1;
    } else {
        comp = !C_ULE(az, ax) ? 2 : 0;
    }
    /* func_150ABE90: the three cross products' signs along that axis */
    bits = 0;
    c0 = cross[comp];
    c1 = cross[3 + comp];
    c2 = cross[6 + comp];
    if (c0 < 0.0f) bits |= 1;
    if (c1 < 0.0f) bits |= 2;
    if (c2 < 0.0f) bits |= 4;
    *outF4 = c1;
    if (bits == 0 || bits == 7) return 1;
    return 0;
}

/* ------------------------------------------------------------------ func_150ABEEC, func_150ABF60 */
/* The point (px, py, pz) is outside the triangle: the nearest point of its edges; when it is nearer than radius, the
 * actor is pushed away from it. */
static void wall_edgePush(WallCtx *c, f32 s, f32 cs, f32 px, f32 py, f32 pz) {
    f32 best = 65536.0f, bx = 0.0f, by = 0.0f, bz = 0.0f; /* 0x254, 0x258 */
    f32 x9, x10, x11, l, u, a;
    s32 i;

    for (i = 0; i < 3; i++) {
        /* .L150ABEFC, func_150ABF60: the point of the edge (A, B) nearest P */
        f32 a3 = c->tv[kEdgeA[i]], a4 = c->tv[kEdgeA[i] + 1], a5 = c->tv[kEdgeA[i] + 2];
        f32 b6 = c->tv[kEdgeB[i]], b7 = c->tv[kEdgeB[i] + 1], b8 = c->tv[kEdgeB[i] + 2];
        f32 ex, ey, ez, t, w;
        ex = b6 - a3;
        ey = b7 - a4;
        ez = b8 - a5;
        t = ex * px;
        u = ey * py;
        t = t + u;
        u = ez * pz;
        t = t + u;
        u = ex * a3;
        t = t - u;
        u = ey * a4;
        t = t - u;
        u = ez * a5;
        t = t - u;
        u = ex * ex;
        w = ey * ey;
        u = u + w;
        w = ez * ez;
        u = u + w;
        t = t / u;
        if (t < 0.0f) {
            t = 0.0f;
        } else if (!C_ULE(t, 1.0f)) {
            t = 1.0f;
        }
        /* .L150ABFDC */
        u = t * ex;
        a3 = a3 + u;
        u = t * ey;
        a4 = a4 + u;
        u = t * ez;
        a5 = a5 + u;
        t = a3 - px;
        t = t * t;
        u = a4 - py;
        u = u * u;
        t = t + u;
        u = a5 - pz;
        u = u * u;
        t = t + u;
        t = sqrtf(t);
        if (C_ULT(t, best)) {
            best = t;
            bx = a3;
            by = a4;
            bz = a5;
        }
        /* .L150AC038 */
    }
    if (!C_ULT(best, c->radius)) return;
    x9 = px - bx;
    x10 = py - by;
    x11 = pz - bz;
    l = x9 * x9;
    u = x10 * x10;
    l = l + u;
    u = x11 * x11;
    l = l + u;
    l = sqrtf(l);
    u = c->radius - best;
    l = u / l;
    x9 = x9 * l;
    x10 = x10 * l;
    x11 = x11 * l;
    /* back out of the frame */
    a = x9 * cs;
    u = x11 * s;
    a = a - u;
    u = x9 * s;
    x11 = x11 * cs;
    x11 = x11 + u;
    c->pos[0] = c->pos[0] + a;
    c->pos[1] = c->pos[1] + x10;
    c->pos[2] = c->pos[2] + x11;
    wall_moved(c); /* j func_150AC1B4 */
}

/* ------------------------------------------------------------------ .L150AC0F8 */
/* The point (px, py, pz) is inside the triangle: push the actor out along the plane's normal, to radius from it.
 * Falls into func_150AC1B4. */
static void wall_planePush(WallCtx *c, f32 nx, f32 ny, f32 nz, f32 d, f32 len2, f32 len, f32 s, f32 cs, f32 px,
                           f32 py, f32 pz) {
    f32 x9 = c->pos[0], x10 = c->pos[1], x11 = c->pos[2];
    f32 a, dist, up, k, f3, f4, f5, f6, f7, f8;

    a = c->radius;
    a = a * len;
    d = d + a;
    a = nx * px;
    dist = d - a;
    a = ny * py;
    dist = dist - a;
    a = nz * pz;
    dist = dist - a;
    up = ny / len;
    if (dist <= 0.0f) return;
    if (C_ULT(up, bits_f(0xBE4CCCCD))) { /* -0.2f: a ceiling */
        if (!(c->dy <= 0.0f)) c->yspd = 0;
    }
    /* .L150AC160 */
    k = dist / len2;
    f3 = nx * cs;
    f4 = nz * s;
    f3 = f3 - f4;
    f4 = nx * s;
    f5 = nz * cs;
    f4 = f5 + f4;
    f6 = k * f3;
    f7 = k * ny;
    f8 = k * f4;
    f6 = f6 + x9;
    f7 = f7 + x10;
    f8 = f8 + x11;
    c->pos[0] = f6;
    c->pos[1] = f7;
    c->pos[2] = f8;
    wall_moved(c); /* func_150AC1B4 */
}

/* ------------------------------------------------------------------ func_150ABAA8 .. .L150ABD1C */
/* The triangle v (in the box's frame) overlaps the actor's box: its plane is in gTriPlane*. Pushes the actor out
 * of it when it faces the move and is steep enough. */
static void wall_resolve(WallCtx *c, const f32 *v) {
    f32 nx = gTriPlaneNormalX, ny = gTriPlaneNormalY, nz = gTriPlaneNormalZ, d;
    f32 a, b, e, len2, len, s, cs, tx, ty, tz, cx, cy, cz, x9, x10, x11, p6, p7, p8, px, py, pz, f4;
    s32 k, in;

    a = nx * nx;
    d = gTriPlaneDist;
    b = ny * ny;
    a = a + b;
    b = nz * nz;
    len2 = a + b;
    if (len2 == 0.0f) len2 = 1.0f;
    /* .L150ABAF4 */
    len = sqrtf(len2);
    for (k = 0; k < 9; k++) c->tv[k] = v[k];
    tx = c->target[0];
    ty = c->target[1];
    tz = c->target[2];
    cx = c->centre[0];
    cy = c->centre[1];
    cz = c->centre[2];
    a = cx - tx;
    b = cy - ty;
    e = cz - tz;
    s = c->dirX;
    cs = c->dirZ;
    /* the target relative to the triangle's first vertex, in the frame, against the plane */
    x9 = a * cs;
    x9 = x9 + v[0];
    x10 = e * s;
    x9 = x9 + x10;
    x11 = a * s;
    x11 = v[2] - x11;
    x10 = e * cs;
    x11 = x11 + x10;
    x10 = v[1] + b;
    a = nx * x9;
    b = ny * x10;
    a = a + b;
    e = nz * x11;
    a = a + e;
    if (!C_ULT(a, 0.0f)) return;
    if (c->matFlag == 0 && gWallProbeIsCamera == 0) {
        f4 = ny / len;
        if (!C_ULT(f4, 0.5f)) return; /* too flat for a wall */
    }
    /* .L150ABBB4 */
    p6 = c->pos[0];
    p7 = c->pos[1];
    if (D_800CBDD4 == 0) {
        /* a move longer than 60 is cut to 60 */
        p8 = c->pos[2];
        x9 = p6 - tx;
        a = x9 * x9;
        x10 = p7 - ty;
        b = x10 * x10;
        x11 = p8 - tz;
        e = x11 * x11;
        a = a + b;
        D_800CBDD4 = 0;
        a = a + e;
        a = sqrtf(a);
        if (!(a == 0.0f) && !(a <= 60.0f)) {
            a = 60.0f / a;
            x9 = x9 * a;
            x9 = x9 + tx;
            c->pos[0] = x9;
            x9 = x9 + tx;
            x9 = x9 * 0.5f;
            c->centre[0] = x9;
            x10 = x10 * a;
            x10 = x10 + ty;
            c->pos[1] = x10;
            x10 = x10 + ty;
            x10 = x10 * 0.5f;
            c->centre[1] = x10;
            x11 = x11 * a;
            x11 = x11 + tz;
            c->pos[2] = x11;
            x11 = x11 + tz;
            x11 = x11 * 0.5f;
            c->centre[2] = x11;
        }
    } else {
        p8 = cz; /* $f8 is not reloaded on this path: it still holds the box centre's z */
    }
    /* .L150ABC64: the target relative to the position (as loaded above), in the frame */
    a = tx - p6;
    py = ty - p7;
    e = tz - p8;
    p6 = a * cs;
    p8 = e * s;
    px = p6 + p8;
    a = a * s;
    e = e * cs;
    pz = e - a;
    in = wall_pointInTri(c, nx, ny, nz, d, px, py, pz, &f4); /* jal func_150ABD20 */
    /* the position relative to the box centre, in the frame */
    x9 = c->pos[0];
    x10 = c->pos[1];
    x11 = c->pos[2];
    p6 = c->centre[0];
    p7 = c->centre[1];
    p8 = c->centre[2];
    a = x9 - p6;
    py = x10 - p7;
    e = x11 - p8;
    p6 = a * cs;
    p8 = e * s;
    px = p6 + p8;
    a = a * s;
    e = e * cs;
    pz = e - a;
    /* $f4 is func_150ABD20's (the second edge's cross product), compared with 0.8f */
    if (D_800CBDD3 != 0 && f4 <= bits_f(0x3F4CCCCD)) goto L150AC0F8;
    /* .L150ABCF4 */
    if (in == 1) goto L150AC0F8;
    in = wall_pointInTri(c, nx, ny, nz, d, px, py, pz, &f4); /* jal func_150ABD20 */
    if (in == 1) goto L150AC0F8;
    wall_edgePush(c, s, cs, px, py, pz); /* j func_150ABEEC */
    return;
L150AC0F8:
    wall_planePush(c, nx, ny, nz, d, len2, len, s, cs, px, py, pz);
}

/* ------------------------------------------------------------------ D_150AB988 (slot 0x1D8, walls) */
static void wall_testTri(WallCtx *c) {
    const u32 *tri = (const u32 *)((u8 *)gCurMapTris + (u32)c->tri * 12);
    f32 s = c->dirX, cs = c->dirZ;
    f32 cx, cy, cz, mid;
    f32 v[9];

    cx = c->target[0];
    cy = c->target[1];
    cz = c->target[2];
    cx = cx + c->pos[0];
    cy = cy + c->pos[1];
    cz = cz + c->pos[2];
    cx = cx * 0.5f;
    mid = c->midHeight;
    cy = cy * 0.5f;
    c->centre[0] = cx;
    c->centre[1] = cy;
    cy = cy + mid;
    cz = cz * 0.5f;
    c->centre[2] = cz;
    wall_loadTri(tri, c->vtxBase, s, cs, cx, cy, cz, v); /* jal func_150AC344 */
    if (math_triCubeOverlap((Tri3f *)v, c->half[0], c->half[1], c->half[2]) != 0) return;
    if (c->propCount != 0 && c->arg4 != 0) {
        /* a prop: mark it touched, by this actor */
        s32 obj = (s32)c->sel;
        s32 num = wall_actorNum(c->actor);
        db_Object_array[obj].object_status |= 0x80;
        gWorldObjectContacts[obj] |= (s32)(1u << (num & 31));
    } else if (c->sel != 0) {
        /* .L150ABA94 */
        c->actor->touching_char = (u8)sWallActorSlot;
    }
    wall_resolve(c, v); /* func_150ABAA8 */
}

/* ------------------------------------------------------------------ func_150AC480 (slot 0x1D8, ledge) */
/* A floor triangle about 64 above the actor whose edge crosses the line ahead of it: the ledge (its height, the
 * point of the edge 21 from the actor, the edge's angle). The nearest such edge over all triangles wins. */
static void wall_testLedgeTri(WallCtx *c) {
    const u32 *tri = (const u32 *)((u8 *)gCurMapTris + (u32)c->tri * 12);
    f32 s = c->dirX, cs = c->dirZ;
    f32 cx, cy, cz;
    f32 v[9];
    f32 nx, ny, nz, d, f0, f1, f2, f3, f4, f5, f6, f7, f8, f9, f10, f11, f12, f13, f14, f16, f24, best, zero;
    s32 first, t1, bits;

    cx = c->pos[0];
    f1 = c->pos[1];
    cz = c->pos[2];
    cy = c->target[1];
    cy = cy + f1;
    cy = cy * 0.5f;
    cy = cy + c->midHeight;
    c->centre[1] = cy;
    wall_loadTri(tri, c->vtxBase, s, cs, cx, cy, cz, v); /* jal func_150AC344 */
    if (math_triCubeOverlap((Tri3f *)v, c->half[0], c->half[1], c->half[2]) != 0) return;
    nx = gTriPlaneNormalX;
    ny = gTriPlaneNormalY;
    nz = gTriPlaneNormalZ;
    f0 = nx * nx;
    d = gTriPlaneDist;
    f1 = ny * ny;
    f0 = f0 + f1;
    f1 = nz * nz;
    f5 = f0 + f1;
    f6 = sqrtf(f5);
    if (f6 == 0.0f) return;
    f2 = WALL_LEDGE_MIN_UP;
    f1 = ny / f6;
    if (f1 <= f2) return; /* not a floor */
    f0 = d / ny;
    f1 = c->target[1];
    f2 = c->pos[1];
    f1 = f1 - f2;
    f1 = f1 * 0.5f;
    f2 = c->midHeight;
    f0 = f0 + f2;
    f3 = c->ledgeLow;
    f4 = c->ledgeHigh;
    f2 = f0 + f1;
    if (f2 <= f3) return;
    f2 = f0 - f1;
    if (!C_ULT(f2, f4)) return;
    /* the edges (x, z): the point of each one's line nearest the actor (the origin), kept within the edge */
    first = 1;
    f13 = 4.0f;
    f14 = 1.0f;
    best = 0.0f; /* $f15: set by the first edge kept (always one) */
    for (t1 = 0;; t1++) {
        /* .L150AC5A8 */
        if (t1 == 0) {
            f2 = v[0];
            f3 = v[2];
            f4 = v[3];
            f5 = v[5];
        } else if (t1 == 1) {
            /* .L150AC5C8 */
            f2 = v[3];
            f3 = v[5];
            f4 = v[6];
            f5 = v[8];
        } else {
            /* .L150AC5EC */
            f2 = v[6];
            f3 = v[8];
            f4 = v[0];
            f5 = v[2];
        }
        /* func_150AC5FC: a short edge is skipped, but for the last one when none was kept */
        f6 = f4 - f2;
        f0 = abs_s(f6);
        if (C_ULT(f0, f13)) {
            f1 = f5 - f3;
            f1 = abs_s(f1);
            if (C_ULT(f1, f13)) {
                if (first == 0) goto L150AC778;
                if (t1 < 2) goto L150AC778;
            }
        }
        /* .L150AC634 */
        f9 = f4;
        if (f6 == 0.0f) {
            f10 = 0.0f;
            f7 = WALL_STEEP_SLOPE;
            f8 = f9;
        } else {
            /* .L150AC654 */
            f7 = f5 - f3;
            f7 = f7 / f6;
            f8 = f5;
            if (f7 == 0.0f) {
                f9 = 0.0f;
                f10 = f5;
            } else {
                /* .L150AC674 */
                f8 = f7 * f2;
                f8 = f3 - f8;
                f0 = f7 * f7;
                f9 = -f8;
                f9 = f9 * f7;
                f0 = f0 + f14;
                f9 = f9 / f0;
                f10 = f8 / f0;
            }
        }
        /* func_150AC694 */
        f11 = f9;
        f12 = f10;
        if (!(f2 <= f4)) {
            f0 = f2;
            f2 = f4;
            f4 = f0;
            f0 = f3;
            f3 = f5;
            f5 = f0;
        }
        /* .L150AC6BC */
        if (!(f2 <= f9)) {
            f9 = f2;
            f10 = f3;
        } else if (C_ULT(f4, f9)) {
            /* .L150AC6D4 */
            f9 = f4;
            f10 = f5;
        } else {
            /* .L150AC6EC */
            if (!(f3 <= f5)) {
                f0 = f2;
                f2 = f4;
                f4 = f0;
                f0 = f3;
                f3 = f5;
                f5 = f0;
            }
            /* .L150AC70C */
            if (!(f3 <= f10)) {
                f9 = f2;
                f10 = f3;
            } else if (C_ULT(f5, f10)) {
                /* .L150AC724 */
                f9 = f4;
                f10 = f5;
            }
        }
        /* func_150AC738 */
        f0 = f9 * f9;
        f16 = f10 * f10;
        f0 = f0 + f16;
        if (first != 0 || C_ULT(f0, best)) {
            /* .L150AC758 */
            c->ledgeNearX = f11;
            c->ledgeNearZ = f12;
            best = f0;
            c->ledgeSlope = f7;
            c->ledgeIcept = f8;
            first = 0;
            c->ledgeX1 = f2;
            c->ledgeX2 = f4;
        }
    L150AC778:
        if (t1 == 2) break;
    }
    f0 = c->ledgeBest;
    if (!C_ULT(best, f0)) return;
    c->ledgeBest = best;
    f16 = c->ledgeX1;
    f9 = c->ledgeX2;
    /* the edge must cross x = 0, the line ahead of the actor */
    bits = 0;
    zero = 0.0f;
    if (!C_ULE(f16, zero)) {
        bits |= 1;
    } else if (!C_ULE(f9, zero)) {
        bits |= 1;
    }
    /* .L150AC7C0 */
    zero = -zero;
    if (f16 < zero) {
        bits |= 2;
    } else if (f9 < zero) {
        bits |= 2;
    }
    /* .L150AC7DC */
    f7 = c->ledgeSlope;
    if (bits != 3) return;
    f8 = c->ledgeIcept;
    f0 = abs_s(f7);
    f16 = 4.0f;
    if (!C_ULT(f0, f16)) return;
    if (ny == 0.0f) return;
    f0 = 54.0f;
    f16 = c->centre[1];
    f24 = d / ny;
    f0 = f16 - f0;
    f24 = f24 + f0;
    /* where the edge's line meets the circle of radius 21 round the actor: m x - z + b = 0 */
    f0 = f7 * f7;
    f2 = 1.0f;
    f3 = 2.0f;
    f2 = f2 + f0;
    f0 = c->ledgeNearX;
    f16 = c->ledgeNearZ;
    f9 = f7 * f0;
    f9 = f9 - f16;
    f3 = f3 * f9;
    f0 = f0 * f0;
    f4 = WALL_LEDGE_REACH2;
    f16 = f16 * f16;
    f4 = f0 - f4;
    f4 = f4 + f16;
    f0 = f3 * f3;
    f6 = 4.0f;
    f6 = f6 * f2;
    f6 = f6 * f4;
    f6 = f0 - f6;
    if (C_ULE(f6, 0.0f)) f6 = 0.0f;
    /* .L150AC894 */
    f6 = sqrtf(f6);
    if (!C_ULE(f8, 0.0f)) f6 = -f6;
    /* .L150AC8A4 */
    f6 = f6 - f3;
    f13 = 2.0f;
    f13 = f13 * f2;
    f13 = f6 / f13;
    f12 = -f7;
    f12 = f12 * f13;
    f0 = s;
    f16 = cs;
    f10 = f12 * f16;
    f9 = f13 * f0;
    f10 = f10 - f9;
    f11 = f12 * f0;
    f9 = f13 * f16;
    f11 = f11 + f9;
    f0 = c->actor->xpos;
    f16 = c->actor->zpos;
    f10 = f10 + f0;
    f11 = f11 + f16;
    gLedgeX = f10;
    gLedgeZ = f11;
    f0 = math_atan2(1.0f, f7);
    f1 = WALL_RAD_TO_DEG;
    f2 = 90.0f;
    f0 = f0 * f1;
    f0 = f0 - f2;
    if ((s32)f_bits(c->ledgeIcept) < 0) {
        gLedgeHeight1 = f24;
        gLedgeAngle1 = f0;
    } else {
        /* .L150AC954 */
        gLedgeHeight2 = f24;
        gLedgeAngle2 = f0;
    }
    /* func_150AC964: the assembly computes 0 or the prop's index + 1, then overwrites it with 1 before the store */
    gActorTouchedObject[wall_actorNum(c->actor)] = 1;
    /* j func_150AB6F0 */
}

/* ------------------------------------------------------------------ D_150AC2AC (slot 0x1DC, walls) */
static void wall_store(WallCtx *c) {
    Actor *actor = c->actor;
    actor->xpos = c->pos[0];
    actor->ypos = c->pos[1];
    actor->zpos = c->pos[2];
    if (c->yspd == 0) actor->yspd = 0.0f;
    /* func_150AC2D8 */
}

/* ------------------------------------------------------------------ func_150AB228 .. func_150AC2D8 */
static s32 wall_run(WallCtx *c, f32 x, f32 y, f32 z, Actor *actor, s32 arg4) {
    s16 height, width, depth; /* 0x1CC, 0x158, 0x15C */
    s32 step;

    c->actor = actor;
    c->vtxBase = 0;
    c->result = 0;
    c->arg4 = arg4;
    c->sel = 0;
    c->target[0] = x;
    c->target[1] = y;
    c->target[2] = z;
    /* not set before their first use on the N64 (a stream starts with an absolute index; $s6 is set before use) */
    c->prevTri = 0;
    c->tri = 0;
    c->stream = NULL;
    c->selEnd = 0;
    c->listPos = 0;
    actor_computeSize(actor, &height, &width, &depth);
    c->propCount = 0;
    if (gCurMap == 2) {
        /* the props under the actor, their triangles transformed */
        s32 groups; /* 0x1CC, over height */
        s32 n = wall_findPropsBelow((s16)cvt_w_s(x), (s16)cvt_w_s(z), &groups, cvt_w_s(y) + height);
        if (n == 0) return c->result; /* j func_150AC2D8 */
        c->propCount = n;
        collision_transformPropTris(c->propCount, gSurfSetA, 0);
        c->sel = gSurfSetA[0];
        c->selEnd = db_Object_array[c->sel].firstTri;
        c->vtxBase = (u32)gObjectBlocks[c->sel];
        if (c->vtxBase == 0) return 0; /* $v0 = 0, j func_150AC2D8: the epilogue returns 0x164 (0) */
        /* .L150AB3A4 */
        c->listPos = 0;
    } else if (gCurMap == 3) {
        /* .L150AB3B8: the other actors' hit meshes */
        c->selEnd = (u32)movement_obj + 0x4F4C; /* &movement_obj[25] */
        c->sel = (u32)movement_obj - 0x32C;     /* &movement_obj[-1] */
        c->tri = -1;
        c->listPos = 0;
        sWallActorSlot = 0;
    }
    /* func_150AB3E8 */
    c->matFlag = 0;
    if (c->ledge) wall_ledgeBox(c, depth, width); /* jr 0x1D0 */
    else wall_box(c, depth, width, (f32)depth);
    wall_begin(c); /* func_150AB540 */
    if (c->ledge) wall_ledgeFacing(c); /* jr 0x1D4 */
    step = WALL_WALK;
    while (step != WALL_DONE) {
        switch (step) {
            case WALL_WALK: /* func_150AB644 */
                step = wall_walkTree(c);
                break;
            case WALL_NEXT: /* func_150AB6F0 */
                step = wall_nextTri(c);
                break;
            default: /* WALL_TEST: jr 0x1D8; every path ends at func_150AB6F0 */
                if (c->ledge) wall_testLedgeTri(c);
                else wall_testTri(c);
                step = WALL_NEXT;
                break;
        }
    }
    /* func_150AC2A0: jr 0x1DC (collision_findLedge's D_150AC9B0 goes straight to the epilogue) */
    if (!c->ledge) wall_store(c);
    /* func_150AC2D8 */
    return c->result;
}

s32 collision_resolveMapWalls(f32 x, f32 y, f32 z, Actor *actor, s32 arg4) {
    WallCtx c;
    c.ledge = 0; /* D_150AB4A8, func_150AB644, D_150AB988, D_150AC2AC */
    c.mask = 0;
    return wall_run(&c, x, y, z, actor, arg4);
}

void collision_findLedge(f32 x, f32 y, f32 z, Actor *actor, s32 arg4) {
    WallCtx c;
    if ((s32)f_bits(actor->yspd) > 0) return; /* blez on the word: moving up */
    /* .L150AC3F8 */
    c.ledge = 1; /* D_150AB40C, D_150AB60C, func_150AC480, D_150AC9B0 */
    c.ledgeBest = 65536.0f;
    gActorTouchedObject[wall_actorNum(actor)] = 0;
    c.mask = 0x0E000000;
    wall_run(&c, x, y, z, actor, arg4); /* j func_150AB228 */
}
