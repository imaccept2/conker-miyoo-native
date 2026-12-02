/* C rewrites of the hand-written display-list culling, view tests and zone code tree:
 *   game/Gfx/CullDl/culldl.s, game/Gfx/CullLevelDl/cullleveldl.s, game/View/QuadInView/quadinview.s,
 *   game/View/CylinderInView/cylinderinview.s (view_testCylinderInView), game/Zone/CodeTree/codetree.s.
 *
 * Each routine follows its assembly operation by operation (see port/hasm/math.c for the rules). Display lists are
 * 32-bit words with the N64's values: where the assembly loads a byte of a command, the C takes it from the word, and
 * where it moves a whole command through a 64-bit register (ld/sd/ldc1/sdc1) the C uses a u64 with w0 in the high
 * half, which is the value that register held. Vertices, the zone tree and the face flags are native.
 * The private routines (values in odd registers, the face-index base in $gp, a return through $s4) are static C
 * functions with ordinary parameters; the assembly label of each piece is in a comment.
 */
#include <ultra64.h>
#include "structs.h"
#include "conker/gfx.h"
#include "conker/collision.h"
#include "conker/view.h"
#include "conker/zone.h"
#include "conker/heap.h"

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

#include "hasm_fpconv.h" /* cvt_w_s: the FPU's conversion, out of range as the reference runtime gives it */
/* abs.s */
static f32 abs_s(f32 x) { return __builtin_fabsf(x); }

/* 0x800D35E4, the vertical frustum slope, has no symbol of its own (as in game/View/Projection/projection.c) */
#define D_800D35E4 ((&gCullVtxFlags)[-1])

/* A display-list command as a 64-bit register holds it after ld: w0 in the high word. */
typedef u64 DlCmd;
static DlCmd cmd_load(const Gfx *g) { return ((u64)g->words.w0 << 32) | g->words.w1; }
static void cmd_store(Gfx *g, DlCmd c) {
    g->words.w0 = (u32)(c >> 32);
    g->words.w1 = (u32)c;
}
static void cmd_copy(Gfx *dst, const Gfx *src) { /* ld then sd */
    dst->words.w0 = src->words.w0;
    dst->words.w1 = src->words.w1;
}
/* c.eq.d on two commands held in FPRs (G_TEXTURE): compared as doubles */
static s32 cmd_eq_d(DlCmd a, DlCmd b) {
    union {
        u64 u;
        double d;
    } x, y;
    x.u = a;
    y.u = b;
    return x.d == y.d;
}

/* ================================================================== game/Gfx/CullDl/culldl.s */
/* The view matrix terms the plain-list cull keeps in registers. */
typedef struct {
    f32 m00, m02; /* $f20 $f2 */
    f32 m10, m12; /* $f22 $f4 */
    f32 m20, m22; /* $f24 $f6 */
    f32 m30, m32; /* $f26 $f8 */
    f32 slopeX;   /* $f28: gFrustumSlopeX */
} DlCullView;

/* L150A5230 .. func_150A52F4 (cullleveldl.s): a G_VTX. Each vertex gets four bytes of gCullVtxFlags, from the first:
 * byte 0 the sign of its view x, byte 1 set unless |z| <= |x| * slope (outside the side planes), byte 2 set unless
 * 0 <= z (behind the camera). The vertices are read from w1 + vtxOffset ($gp). */
static void cull_classifyVertices(const DlCullView *c, const Gfx *cmd, s32 vtxOffset) {
    u8 *flags = (u8 *)&gCullVtxFlags;                                       /* $t2 */
    Vtx *v = (Vtx *)(cmd->words.w1 + (u32)vtxOffset);                       /* $t0 */
    Vtx *end = (Vtx *)((u8 *)v + ((cmd->words.w0 >> 8) & 0xFFF0));          /* $t1: n * 16 bytes */
    do {
        f32 x = (f32)(s32)v->v.ob[0]; /* $f18 */
        f32 y = (f32)(s32)v->v.ob[1]; /* $f30 */
        f32 z = (f32)(s32)v->v.ob[2]; /* $f10 */
        f32 f12, f14, f16;
        u8 t6, t3;
        flags += 4;
        f12 = x * c->m02;
        f12 = f12 + c->m32;
        f14 = y * c->m12;
        f12 = f12 + f14;
        f14 = z * c->m22;
        t6 = 1;
        f16 = f12 + f14; /* view z */
        if (0.0f <= f16) t6 = 0;
        v++;
        /* L150A52B0 */
        f12 = x * c->m00;
        f16 = abs_s(f16);
        f14 = y * c->m10;
        f12 = f12 + c->m30;
        z = z * c->m20;
        f12 = f12 + f14;
        flags[-2] = t6;
        f12 = f12 + z; /* view x */
        t3 = (u8)((f_bits(f12) & 0x80000000) >> 31);
        f12 = abs_s(f12);
        f12 = f12 * c->slopeX;
        flags[-4] = t3;
        t6 = 1;
        if (f16 <= f12) t6 = 0; /* L150A5304 */
        /* func_150A52F4 */
        flags[-3] = t6;
    } while (v != end);
}

/* gfx_copyDlCulled: copies the display list dl to gfx without the G_TRI1s that the view cannot see, a G_VTX that no
 * kept triangle used and a G_LOADBLOCK that no kept triangle followed (it becomes a G_NOOP). The G_ENDDL is not
 * copied: returns the end of the copy. The last argument (named viewMask in the header) is added to the vertex
 * addresses; arg3 and arg4 are not used. */
Gfx *gfx_copyDlCulled(Gfx *dl, Gfx *gfx, MtxF viewMtx, s32 arg3, s32 arg4, s32 viewMask) {
    DlCullView c;
    u8 *flags = (u8 *)&gCullVtxFlags; /* $t7 */
    Gfx *lastLoad = NULL;             /* $t9: the copied G_LOADBLOCK that no kept triangle follows yet */
    Gfx *in = dl;                     /* $a0 */
    Gfx *out = gfx;                   /* $a1 */
    s32 vtxOffset = viewMask;         /* $gp */

    c.slopeX = gFrustumSlopeX;
    c.m00 = viewMtx[0][0];
    c.m02 = viewMtx[0][2];
    c.m10 = viewMtx[1][0];
    c.m12 = viewMtx[1][2];
    c.m20 = viewMtx[2][0];
    c.m22 = viewMtx[2][2];
    c.m30 = viewMtx[3][0];
    c.m32 = viewMtx[3][2];

    for (;;) {
        /* func_150A5174 */
        u32 w0 = in->words.w0;
        u32 op = w0 >> 24;
        if (op == 0x05) { /* G_TRI1: L150A51A8 */
            u8 *f0 = flags + ((w0 >> 16) & 0xFF) * 2; /* $s0: byte 1 is the vertex index * 2 */
            u8 *f1 = flags + ((w0 >> 8) & 0xFF) * 2;  /* $s1 */
            u8 *f2 = flags + (w0 & 0xFF) * 2;         /* $s2 */
            u32 inSides = (u32)f0[1] + f1[1] + f2[1];   /* $t1 */
            u32 inFront = (u32)f0[2] + f1[2] + f2[2];   /* $t2 */
            u32 negX = (u32)f0[0] + f1[0] + f2[0];      /* $t4 */
            if (inFront == 0) {
                in++;
                continue;
            }
            if (inSides != 0 || negX == 1 || negX == 2) {
                /* func_150A515C: keep it */
                lastLoad = NULL;
                cmd_copy(out, in);
                out++;
                in++;
                continue;
            }
            in++;
            continue;
        }
        if (op == 0x01) { /* G_VTX: L150A5230 */
            if ((s8)(out[-1].words.w0 >> 24) == 1) out--; /* the last command copied is a G_VTX: replace it */
            cull_classifyVertices(&c, in, vtxOffset);
            in++;
            goto copy; /* func_150A5198 */
        }
        if (op == 0xF3) { /* G_LOADBLOCK: L150A530C */
            if (lastLoad != NULL) {
                lastLoad->words.w0 = 0;
                lastLoad->words.w1 = 0;
            }
            in++;
            lastLoad = out;
            goto copy;
        }
        in++;
        if (op == 0xDF) return out; /* G_ENDDL: L150A5328 */
    copy: /* func_150A5198 */
        cmd_copy(out, in - 1);
        out++;
    }
}

/* ================================================================== game/Gfx/CullLevelDl/cullleveldl.s */
/* The view terms the level cull keeps in registers. */
typedef struct {
    f32 m00, m01, m02; /* $f20 $f1 $f2 */
    f32 m10, m11, m12; /* $f22 $f3 $f4 */
    f32 m20, m21, m22; /* $f24 $f5 $f6 */
    f32 m30, m31, m32; /* $f26 $f7 $f8 */
    f32 negSlopeX;     /* $f28: -gFrustumSlopeX */
    f32 negSlopeY;     /* $f27: -D_800D35E4 */
    f32 farZ;          /* $f29: gCullFarZ */
} LevelCullView;

/* gfx_clipCodePoint ($t0, $t1, $t2 in, $t3 out): the clip code of the world point (x, y, z): 0x10 beyond the far
 * plane, else 0x20 behind the camera; 8 / 2 outside the left / right side plane, 1 / 4 outside the lower / upper one. */
static s32 gfx_clipCodePoint(const LevelCullView *c, s32 x, s32 y, s32 z) {
    f32 f18 = (f32)x, f30 = (f32)y, f9;
    f32 f10, f11, f12, f13, f14, f16;
    s32 t3;
    u32 at;
    f12 = f18 * c->m02;
    f9 = (f32)z;
    f11 = f18 * c->m00;
    f12 = f12 + c->m32;
    f14 = f30 * c->m12;
    f13 = f30 * c->m10;
    f12 = f12 + f14;
    f14 = f9 * c->m22;
    f11 = f11 + c->m30;
    f16 = f12 + f14; /* view z */
    f10 = f9 * c->m20;
    if (f16 <= c->farZ) {
        t3 = 0x10;
    } else if (0.0f <= f16) {
        t3 = 0x20;
    } else {
        t3 = 0;
    }
    /* L150A5B14 */
    f13 = f11 + f13;
    f12 = f18 * c->m01;
    f14 = f13 + f10; /* view x */
    f11 = f30 * c->m11;
    at = f_bits(f14);
    f12 = f12 + c->m31;
    f10 = f9 * c->m21;
    f12 = f12 + f11;
    f13 = abs_s(f14);
    f12 = f12 + f10; /* view y */
    f13 = f13 * c->negSlopeX;
    f11 = abs_s(f12);
    f11 = f11 * c->negSlopeY;
    if (!(f16 <= f13)) t3 |= ((s32)at < 0) ? 8 : 2;
    /* L150A5B60 */
    at = f_bits(f12);
    if (!(f16 <= f11)) t3 |= ((s32)at < 0) ? 1 : 4;
    /* L150A5B74 */
    return t3;
}

/* One corner of a zone's box in the walk below: a corner inside after one outside makes the zone partly visible. */
#define ZONE_CORNER(cx, cy, cz)                    \
    code = gfx_clipCodePoint(c, (cx), (cy), (cz)); \
    sum += code;                                   \
    all &= code;                                   \
    if (code == 0 && sum != 0) goto visible;

/* func_150A547C, func_150A55BC, func_150A5610: walks the zone tree gCurMapQuadTree (threaded: `next` of a last child
 * leads on past its parent). A zone hidden in this view (unk0 & viewMask) or whose box (x, z +- halfSize; y from unk0 to
 * views) is wholly outside one plane loses the view's bit in `views`, with all its subtree; any other zone gets it, and
 * a visible leaf marks its faces in gShadowFaceFlags. Below a zone wholly in view the boxes are not tested. */
static void cull_walkZones(const LevelCullView *c, s32 viewMask) {
    ZoneNode *node = gCurMapQuadTree; /* $s3 */
    u8 *faceFlags = gShadowFaceFlags; /* $s4 */
    ZoneNode *insideEnd = NULL;       /* $s5: the end of the subtree wholly in view */
    s32 inside = 4;                   /* $a3: 1 inside that subtree */
    u32 face = 0;                     /* $gp: the last face index (the caller's $gp on the N64; each list starts absolute) */

    for (;;) {
        /* func_150A547C */
        s32 x, z, half, minY, views, code, all, sum, next;
        u8 *list;
        x = node->x; /* $s0 */
        if (!((s32)(u32)node < (s32)(u32)insideEnd)) inside = 4; /* slt: the addresses compared signed */
        views = node->views & ~viewMask; /* $t8 */
        node->views = (s16)views;
        minY = node->unk0; /* $t6 */
        if (minY & viewMask) goto hidden;
        z = node->z; /* $s1 */
        if (inside == 1) goto visible;
        half = node->halfSize; /* $s2 */
        code = gfx_clipCodePoint(c, x + half, minY, z + half);
        all = code; /* $t4 */
        sum = code; /* $t7 */
        ZONE_CORNER(x + half, views, z + half);
        ZONE_CORNER(x - half, minY, z + half);
        ZONE_CORNER(x - half, views, z + half);
        ZONE_CORNER(x + half, minY, z - half);
        ZONE_CORNER(x + half, views, z - half);
        ZONE_CORNER(x - half, minY, z - half);
        code = gfx_clipCodePoint(c, x - half, views, z - half);
        all &= code;
        sum += code;
        if (all != 0) goto hidden;
        if (sum != 0) goto visible;
        insideEnd = (ZoneNode *)((u8 *)node + node->next); /* wholly in view */
        inside = 1;

    visible: /* L150A5598 */
        node->views = (s16)(views | viewMask);
        list = (u8 *)node + 0xE; /* $t7 */
        if (node->child != 0) {
            node = (ZoneNode *)((u8 *)node + node->child);
            continue;
        }
        /* L150A55B8, func_150A55BC: the leaf's faces, a 0-terminated stream of a byte delta below 0x80 or a
         * big-endian halfword index with bit 15 set */
        for (;;) {
            u32 b = *list++;    /* $t5 */
            u32 idx = b & 0x7F; /* $s0 */
            u8 *flag;
            if (b == 0) break;
            if (b == idx) {
                idx = idx + face;
            } else {
                idx = (idx << 8) | *list++;
            }
            /* L150A55E4 */
            flag = faceFlags + idx;
            face = idx;
            if (*(s8 *)flag == 0) *flag = 1;
        }
        goto nextNode;

    hidden: /* L150A55FC: clear the view's bit in the whole subtree */
    {
        ZoneNode *end = (ZoneNode *)((u8 *)node + node->next); /* $s0 */
        ZoneNode *p = node;                                    /* $s1 */
        s32 v = p->views;                                      /* $t8 */
        s32 off;                                               /* $s2 */
        for (;;) {
            /* func_150A5610 */
            off = p->child;
            v &= ~viewMask;
            p->views = (s16)v;
            p = (ZoneNode *)((u8 *)p + off);
            if (off != 0) {
                v = p->views; /* L150A560C */
                continue;
            }
            off = p->next;
            p = (ZoneNode *)((u8 *)p + off);
            if (off == 0) return; /* L150A5654: the last zone */
            if (end == p) break;
            v = p->views;
        }
    }

    nextNode: /* L150A5640 */
        next = node->next;
        node = (ZoneNode *)((u8 *)node + next);
        if (next == 0) return; /* L150A5654 */
    }
}

#undef ZONE_CORNER

/* The level copy's pending state (registers and the 0x100-byte table at sp+0x58 in the assembly). A command is held
 * back until a visible triangle needs it, and one equal to the last emitted is dropped. */
typedef struct {
    DlCmd tiles[32];   /* sp+0x58, by tile (byte 4 of the command): pending G_SETTILE [0..7], the last emitted [8..15],
                          pending G_SETTILESIZE [16..23], the last emitted [24..31] */
    DlCmd vtx;         /* $t6: G_VTX */
    DlCmd loadBlock;   /* $t5: G_LOADBLOCK */
    DlCmd otherMode;   /* $t9: G_RDPSETOTHERMODE */
    DlCmd lastOtherMode; /* $s2 */
    DlCmd combine;     /* $s3: G_SETCOMBINE */
    DlCmd lastCombine; /* $s4 */
    DlCmd texImage;    /* $s5: G_SETTIMG */
    DlCmd lastTexImage; /* $s6 */
    DlCmd texImage2;   /* $a3: a G_SETTIMG after the G_LOADBLOCK */
    DlCmd loadTlut;    /* $s7: G_LOADTLUT */
    DlCmd texture;     /* $f7: G_TEXTURE */
    DlCmd lastTexture; /* $f8 */
    u32 dirty;         /* $t4: 1 G_VTX, 2 G_LOADBLOCK, 0x20 othermode, 0x40 combine, 0x80 texture, 0x200 tiles */
    s32 afterLoad;     /* $a2: a G_LOADBLOCK and no triangle since */
} LevelDlState;

#define CMD_LOADSYNC 0xE600000000000000ull /* $f1: G_RDPLOADSYNC */
#define CMD_PIPESYNC 0xE700000000000000ull /* $f4: G_RDPPIPESYNC */

/* func_150A5828: emits the pending commands before a visible triangle (the assembly writes them at fixed offsets
 * and steps back over the empty ones: the result is this sequence). */
static Gfx *cull_flushState(LevelDlState *s, Gfx *out) {
    s32 i;
    s->dirty &= 0xFFFE;
    if (s->dirty != 0) cmd_store(out++, CMD_PIPESYNC);
    /* L150A5838 */
    if (s->otherMode != 0) {
        cmd_store(out++, s->otherMode);
        s->lastOtherMode = s->otherMode;
    }
    /* L150A5848 */
    if (!cmd_eq_d(s->texture, 0)) {
        cmd_store(out++, s->texture);
        s->lastTexture = s->texture;
    }
    /* L150A585C */
    if (s->combine != 0) {
        cmd_store(out++, s->combine);
        s->lastCombine = s->combine;
    }
    /* L150A586C */
    if (s->texImage != 0) {
        cmd_store(out++, s->texImage);
        s->lastTexImage = s->texImage;
    }
    /* L150A587C, L150A5884 */
    for (i = 0; i < 8; i++) {
        if (s->tiles[i] != 0) {
            cmd_store(out++, s->tiles[i]);
            s->tiles[8 + i] = s->tiles[i];
            s->tiles[i] = 0;
        }
        /* L150A58A0 */
        if (s->tiles[16 + i] != 0) {
            cmd_store(out++, s->tiles[16 + i]);
            s->tiles[24 + i] = s->tiles[16 + i];
            s->tiles[16 + i] = 0;
        }
    }
    if (s->loadBlock != 0) cmd_store(out++, s->loadBlock);
    /* L150A58D0 */
    if (s->texImage2 != 0) {
        cmd_store(out++, s->texImage2);
        s->lastTexImage = s->texImage2;
    }
    /* L150A58E0 */
    if (s->loadTlut != 0) {
        cmd_store(out++, CMD_LOADSYNC);
        cmd_store(out++, s->loadTlut);
    }
    /* L150A58F0 */
    if (s->vtx != 0) cmd_store(out++, s->vtx);
    /* L150A5900 (it also zeroes $t7, $f2, $f5, $f10 and points $v0 at the G_VTX copy: none is read again) */
    s->otherMode = 0;
    s->texture = 0;
    s->combine = 0;
    s->texImage = 0;
    s->loadBlock = 0;
    s->loadTlut = 0;
    s->texImage2 = 0;
    s->vtx = 0;
    s->dirty = 0;
    return out;
}

/* L150A5654 .. func_150A579C: copies the level display list, keeping the triangles whose faces the walk marked (one
 * flag byte a face, in the list's order) and the state commands they need. Returns the end (no G_ENDDL). */
static Gfx *cull_copyLevelDl(Gfx *in, Gfx *out) {
    LevelDlState s;
    u8 *faces = gShadowFaceFlags; /* $t1 */
    s32 i;
    for (i = 0; i < 32; i++) s.tiles[i] = 0; /* L150A565C */
    s.vtx = 0;
    s.loadBlock = 0;
    s.otherMode = 0;
    s.lastOtherMode = 0;
    s.combine = 0;
    s.lastCombine = 0;
    s.texImage = 0;
    s.lastTexImage = 0;
    s.texImage2 = 0;
    s.loadTlut = 0;
    s.texture = 0;
    s.lastTexture = 0;
    s.dirty = 0;
    s.afterLoad = 0;
    /* ($f13 is loaded with D_8009F690, 0.1f, and never read) */

    for (;;) {
        /* func_150A579C */
        u32 op = in->words.w0 >> 24;
        u32 bits;
        DlCmd cmd;
        s32 tile;
        in++;
        cmd = cmd_load(in - 1);
        if ((op >> 4) == 1) { /* L150A576C: Conker's G_TRI4 (0x10..0x1F), four faces */
            bits = ((u32)faces[0] << 24) | ((u32)faces[1] << 16) | ((u32)faces[2] << 8) | faces[3]; /* lwl/lwr */
            s.afterLoad = 0;
            bits &= 0x01010101;
            faces += 4;
            if (bits == 0) continue;
            if (s.dirty != 0) out = cull_flushState(&s, out);
            goto copy; /* func_150A5790 */
        }
        switch (op) {
        case 0x01: /* G_VTX: L150A593C */
            s.vtx = cmd;
            s.dirty |= 1;
            continue;
        case 0x05: /* G_TRI1: L150A5740 */
            bits = (u32)(s32)(s8)faces[0];
            s.afterLoad = 0;
            bits &= 0x01010101;
            faces += 1;
            if (bits == 0) continue;
            if (s.dirty != 0) out = cull_flushState(&s, out);
            goto copy;
        case 0x06: /* G_TRI2: func_150A5708 */
            s.afterLoad = 0;
            bits = ((u32)(s32)(s8)faces[0] << 8) | (u32)(s32)(s8)faces[1];
            bits &= 0x01010101;
            faces += 2;
            if (bits == 0) continue;
            if (s.dirty != 0) out = cull_flushState(&s, out);
            goto copy;
        case 0xF5: /* G_SETTILE: L150A59B8 */
            tile = (s32)((in - 1)->words.w1 >> 24);
            s.dirty |= 0x200;
            s.dirty = 0x200; /* (addiu: the other bits are dropped) */
            if (cmd == s.tiles[8 + tile]) cmd = 0;
            s.tiles[tile] = cmd;
            continue;
        case 0xF2: /* G_SETTILESIZE: L150A59EC */
            tile = (s32)((in - 1)->words.w1 >> 24);
            s.dirty |= 0x200;
            s.dirty = 0x200;
            if (cmd == s.tiles[24 + tile]) cmd = 0;
            s.tiles[16 + tile] = cmd;
            continue;
        case 0xF3: /* G_LOADBLOCK: L150A5948 */
            s.loadBlock = cmd;
            s.afterLoad = 1;
            s.loadTlut = 0;
            s.dirty |= 2;
            continue;
        case 0xEF: /* G_RDPSETOTHERMODE: L150A595C */
            s.otherMode = cmd;
            s.dirty |= 0x20;
            if (s.otherMode == s.lastOtherMode) {
                s.otherMode = 0;
                s.dirty ^= 0x20;
            }
            continue;
        case 0xFC: /* G_SETCOMBINE: L150A5978 */
            s.combine = cmd;
            s.dirty |= 0x40;
            if (s.combine == s.lastCombine) {
                s.combine = 0;
                s.dirty ^= 0x40;
            }
            continue;
        case 0xFD: /* G_SETTIMG: L150A5994 */
            if (s.afterLoad != 0) { /* L150A59B0 */
                s.texImage2 = cmd;
                continue;
            }
            s.texImage = cmd;
            if (s.texImage == s.lastTexImage) s.texImage = 0;
            continue;
        case 0xD7: /* G_TEXTURE: L150A5A20 */
            s.texture = cmd;
            s.dirty |= 0x80;
            if (cmd_eq_d(s.texture, s.lastTexture)) {
                s.texture = 0;
                s.dirty ^= 0x80;
            }
            continue;
        case 0xF0: /* G_LOADTLUT: L150A5A40 */
            s.loadTlut = cmd;
            continue;
        case 0xE7: /* G_RDPPIPESYNC */
        case 0xE6: /* G_RDPLOADSYNC: dropped (the flush emits its own) */
            continue;
        case 0xDF: /* G_ENDDL: L150A5A48 */
            return out;
        default:
            break;
        }
    copy: /* func_150A5790, func_150A5798 */
        cmd_copy(out, in - 1);
        out++;
    }
}

/* gfx_copyLevelDlCulled: copies the level display list dl to gfx for the view whose bit is viewMask, keeping only the
 * faces of the zones that the view can see (it marks the zones' `views` bits and the faces in gShadowFaceFlags,
 * which it clears first) and removing state commands that repeat. arg3 and arg4 are not used. */
Gfx *gfx_copyLevelDlCulled(Gfx *dl, Gfx *gfx, MtxF viewMtx, s32 arg3, s32 arg4, s32 viewMask) {
    LevelCullView c;
    u8 *p = gShadowFaceFlags; /* $t2 */
    do {                      /* L150A5388: sd zero */
        ((u32 *)p)[0] = 0;
        ((u32 *)p)[1] = 0;
        p += 8;
    } while (p != gShadowFaceFlagsEnd);

    c.negSlopeX = gFrustumSlopeX;
    c.negSlopeY = D_800D35E4;
    c.negSlopeX = -c.negSlopeX;
    c.negSlopeY = -c.negSlopeY;
    c.farZ = gCullFarZ;
    c.m00 = viewMtx[0][0];
    c.m01 = viewMtx[0][1];
    c.m02 = viewMtx[0][2];
    c.m10 = viewMtx[1][0];
    c.m11 = viewMtx[1][1];
    c.m12 = viewMtx[1][2];
    c.m20 = viewMtx[2][0];
    c.m21 = viewMtx[2][1];
    c.m22 = viewMtx[2][2];
    c.m30 = viewMtx[3][0];
    c.m31 = viewMtx[3][1];
    c.m32 = viewMtx[3][2];
    /* ($s7 is loaded with gCurMapTris and never read) */
    cull_walkZones(&c, viewMask);
    return cull_copyLevelDl(dl, gfx);
}

/* ================================================================== game/View/QuadInView/quadinview.s */
#define gQuadInViewHalfSqrt2 bits_f(0x3F3504F3) /* 0.70710677f (sqrt(1/2)), the file's .rodata */

/* view_getQuadViewDepth (and func_150A6354, its exit): 0 when the square of half extents (width, height) centred on
 * (x, y, z) is outside the near plane, the depth arg6 or the side planes of the view mtx; else its view depth
 * (rounded). */
s32 view_getQuadViewDepth(MtxF mtx, f32 x, f32 y, f32 z, f32 width, f32 height, f32 arg6) {
    f32 f4, f5, f6, f7, f8, f9, f10, f11, f18, f20, f21;
    f5 = gDefaultNear;
    f8 = gQuadInViewHalfSqrt2;
    f4 = mtx[0][2] * x;
    f10 = mtx[1][2] * y;
    f11 = mtx[2][2] * z;
    f18 = f4 + f10;
    f4 = f11 + mtx[3][2];
    f5 = -f5;
    f18 = f18 + f4; /* view z */
    arg6 = -arg6;
    f4 = f18 - width;
    if (f4 > f5) return 0; /* c.ule.s, bc1f */
    f4 = f18 + width;
    if (f4 < arg6) return 0; /* c.olt.s, bc1t */
    f18 = -f18;
    f4 = mtx[0][0] * x;
    f10 = mtx[1][0] * y;
    f11 = mtx[2][0] * z;
    f9 = f4 + f10;
    f4 = f11 + mtx[3][0];
    f6 = gFrustumSlopeX;
    f9 = f9 + f4; /* view x */
    width = width * f8;
    f4 = f9 - width;
    f4 = f4 * f6;
    f20 = f18 + width;
    if (f4 > f20) return 0;
    f4 = f9 + width;
    f4 = f4 * f6;
    f21 = -f20;
    if (f4 < f21) return 0;
    f4 = mtx[0][1] * x;
    f10 = mtx[1][1] * y;
    f11 = mtx[2][1] * z;
    f9 = f4 + f10;
    f4 = f11 + mtx[3][1];
    f7 = D_800D35E4;
    f9 = f9 + f4; /* view y */
    height = height * f8;
    f4 = f9 - height;
    f4 = f4 * f7;
    if (f4 > f20) return 0;
    f4 = f9 + height;
    f4 = f4 * f7;
    if (f4 < f21) return 0;
    return cvt_w_s(f18);
}

/* ================================================================== game/View/CylinderInView/cylinderinview.s */
/* view_testCylinderInView (and func_150A64B8, its exit): 0 when the cylinder of the given radius and half height
 * centred on (x, y, z) is outside the near plane, the depth farDist or the view's four frustumPlanes; else its view
 * depth (rounded), 1 if that is 0. */
s32 view_testCylinderInView(RenderView *view, MtxF viewMtx, f32 x, f32 y, f32 z, f32 radius, f32 height, f32 farDist) {
    f32 f4, f5, f9, f10, f11, f18;
    s32 v0;
    f5 = gDefaultNear;
    f4 = viewMtx[0][2] * x;
    f10 = viewMtx[1][2] * y;
    f11 = viewMtx[2][2] * z;
    f18 = f4 + f10;
    f4 = f11 + viewMtx[3][2];
    f5 = -f5;
    f18 = f18 + f4; /* view z */
    farDist = -farDist;
    f4 = f18 - radius;
    if (f4 > f5) return 0; /* c.ule.s, bc1f */
    f4 = f18 + radius;
    if (f4 < farDist) return 0; /* c.olt.s, bc1t */
    f4 = viewMtx[0][0] * x;
    f10 = viewMtx[1][0] * y;
    f11 = viewMtx[2][0] * z;
    f9 = f4 + f10;
    f4 = f11 + viewMtx[3][0];
    f9 = f9 + f4; /* view x */
    f4 = f9 * view->frustumPlanes[0][0];
    radius = -radius;
    f10 = f18 * view->frustumPlanes[0][2];
    f4 = f4 + f10;
    if (!(f4 >= radius)) return 0; /* c.ult.s, bc1t */
    f4 = f9 * view->frustumPlanes[1][0];
    f10 = f18 * view->frustumPlanes[1][2];
    f4 = f4 + f10;
    if (!(f4 >= radius)) return 0;
    f4 = viewMtx[0][1] * x;
    f10 = viewMtx[1][1] * y;
    f11 = viewMtx[2][1] * z;
    f9 = f4 + f10;
    f4 = f11 + viewMtx[3][1];
    f10 = f18 * view->frustumPlanes[2][2];
    f9 = f9 + f4; /* view y */
    f4 = f9 * view->frustumPlanes[2][1];
    height = -height;
    f4 = f4 + f10;
    if (!(f4 >= height)) return 0;
    f4 = f9 * view->frustumPlanes[3][1];
    f10 = f18 * view->frustumPlanes[3][2];
    f4 = f4 + f10;
    if (!(f4 >= height)) return 0;
    v0 = cvt_w_s(f18);
    if (v0 != 0) return v0;
    return 1;
}

/* ================================================================== game/Zone/CodeTree/codetree.s */
/* The file's .bss, placed by the linker at the N64 addresses (D_800BE5D0 is declared in conker/zone.h). */
extern s16 *D_800BE5D4;      /* per bitmap row: {byte index, bit} where its first code starts, two halfwords */
extern s16 *gBitmapCodeTree; /* nodes of three halfwords: {symbol, or -1 inside; byte offset of child 0; of child 1} */

static s16 *code_node(s16 *tree, s32 off) { return (s16 *)((u8 *)tree + off); }

/* zone_buildCodeTree (a private routine of func_150183D0: it reads the caller's saved $a3 and returns through $s4):
 * builds gBitmapCodeTree from `cells`, the map's resource 2 * level + 1 of table 5: the tree's size in bytes, then
 * {code, length} for each symbol 0..255, codes read from their top bit. Nothing converts that resource (it is only
 * read here): its words are read big-endian. */
static void zone_buildCodeTree(s32 *cells) {
    u8 *res = (u8 *)cells;
    s16 *tree;           /* $v0 */
    u8 *entry;           /* $a3 */
    u8 *table;           /* $s0 */
    s16 *freeNode;       /* $t6 */
    s32 sym;             /* $t8 */
    s16 *node, *parent;  /* $t4, $t5 */
    s16 *moved, *leaf;
    u32 code, dir, mine, theirs, ocode;
    s32 bit, off, olen, depth;
    u8 *other;

    tree = allocate_memory((s32)PORT_BE32(res), 1, 0, 0);
    gBitmapCodeTree = tree;
    entry = res + 4;
    table = entry;
    freeNode = tree + 3;
    sym = 0;
    tree[0] = -1;
    tree[1] = 0;
    tree[2] = 0;
    do {
        /* L15018548 */
        code = PORT_BE32(entry);             /* $t1 */
        bit = (s32)PORT_BE32(entry + 4);     /* $t0 */
        if (bit-- == 0) goto next;
        node = tree;
        for (;;) {
            /* L1501855C */
            dir = code & (1u << (bit & 31)); /* $t2 */
            if (node[0] != -1) goto split;   /* another symbol's leaf */
            parent = node;
            off = dir != 0 ? node[2] : node[1];
            if (off == 0) { /* an empty branch: this symbol's leaf */
                node = freeNode;
                freeNode += 3;
                node[0] = (s16)sym;
                node[1] = 0;
                node[2] = 0;
                if (dir != 0) {
                    parent[2] = (s16)((u8 *)node - (u8 *)tree);
                } else {
                    parent[1] = (s16)((u8 *)node - (u8 *)tree);
                }
                goto next; /* L150185B0 */
            }
            node = code_node(tree, off);
            /* L150186A8 */
            if (bit-- == 0) goto next;
        }

    split: /* L150185B8: move the other symbol's leaf down while the two codes agree, then split */
        other = table + (u32)(u16)node[0] * 8;
        olen = (s32)PORT_BE32(other + 4);           /* $s3 */
        ocode = PORT_BE32(other);                   /* $t9 */
        depth = (s32)PORT_BE32(entry + 4) - bit;    /* $s1 */
        for (;;) {
            /* func_150185D4 */
            mine = (code >> (bit & 31)) & 1;                  /* $s2 */
            theirs = (ocode >> ((olen - depth) & 31)) & 1;    /* $t2 */
            if (mine != theirs) break;
            depth++;
            bit--;
            moved = freeNode;
            freeNode += 3;
            moved[0] = node[0];
            moved[1] = node[1];
            moved[2] = node[2];
            node[0] = -1;
            if (theirs != 0) {
                node[1] = 0;
                node[2] = (s16)((u8 *)moved - (u8 *)tree);
            } else { /* L15018634 */
                node[1] = (s16)((u8 *)moved - (u8 *)tree);
                node[2] = 0;
            }
            node = moved; /* func_1501863C */
        }
        /* L15018644 */
        moved = freeNode;
        freeNode += 3;
        moved[0] = node[0];
        moved[1] = node[1];
        moved[2] = node[2];
        leaf = freeNode;
        freeNode += 3;
        leaf[0] = (s16)sym;
        leaf[1] = 0;
        leaf[2] = 0;
        node[0] = -1;
        if (theirs != 0) {
            node[1] = (s16)((u8 *)leaf - (u8 *)tree);
            node[2] = (s16)((u8 *)moved - (u8 *)tree);
        } else { /* L15018698 */
            node[1] = (s16)((u8 *)moved - (u8 *)tree);
            node[2] = (s16)((u8 *)leaf - (u8 *)tree);
        }
        /* func_150186A0 */

    next: /* func_150186B0 */
        entry += 8;
    } while (sym++ != 0xFF);
}

/* func_150183D0 (and func_15018470, func_150184B8): builds the code tree, keeps the bitmap in D_800BE5D0, and records
 * in D_800BE5D4 where each of the `height` rows of `stride` codes starts in the bitmap's bit stream (read from each
 * byte's top bit). */
void func_150183D0(s32 stride, s32 height, u8 *bitmap, s32 *cells) {
    s16 *rows;    /* $t2 */
    s16 *tree;    /* $t5 */
    s16 *node;    /* $t6 */
    s32 row = 0;  /* $t1 */
    s32 col;      /* $t0 */
    s32 byte = -1; /* $t3: the index of the byte being read */
    s32 bit = 0;  /* $t4: its bits still to read */
    u32 cur = 0;  /* $t7: that byte (loaded before its first use) */
    s32 off;

    zone_buildCodeTree(cells);
    D_800BE5D0 = (s32)bitmap;
    rows = allocate_memory(height << 2, 1, 0, 0);
    D_800BE5D4 = rows;
    tree = gBitmapCodeTree;
    do {
        /* L1501845C */
        col = 0;
        rows[0] = (s16)byte;
        rows[1] = (s16)bit;
        rows += 2;
        do {
            /* L1501846C */
            node = tree;
            while (node[0] < 0) {
                /* func_15018470, L15018484 */
                if (bit-- == 0) {
                    cur = *bitmap++;
                    byte++;
                    bit = 7;
                }
                /* L1501849C */
                off = ((cur >> (bit & 31)) & 1) != 0 ? node[2] : node[1];
                node = code_node(tree, off);
            }
            /* func_150184B8 */
        } while (++col != stride);
    } while (++row != height);
}
