/* The in-game call trace of the hand-written routines whose results depend on game state (PORT_CALLTRACE=a,b on the
 * native port, RT_CALLTRACE=a,b on the reference runtime): for every call made while the graphics frame count is in
 * [a, b], one line with the frame, the nesting depth, the routine, its arguments, its result and a digest of what it
 * wrote. port/tools/calltrace_diff.py aligns the two logs. A third field "full" (a,b,full) also prints every value of
 * every output region (large logs).
 *
 * One file for both runtimes, so that both log exactly the same things: port/platform/calltrace.c (native,
 * linker --wrap) and the reference runtime's rt/rt_calltrace.c (tools/miyoo/ref-patches/rt-calltrace.patch;
 * tools/miyoo/ref-build.sh copies this file next to it) include it after defining:
 *   CT_W(a), CT_H(a), CT_B(a)  the u32, u16 and u8 value at game address a (native: a host pointer; the reference:
 *                              an N64 address in its word-swapped RAM)
 *   CT_HEAP_W(a)               optional: a heap block header's word (default CT_W; the native's are N64 byte order)
 *   CT_G(name)                 the address of the game global `name` (one of CT_GLOBALS), with
 *   CT_DECLARE_GLOBAL(name, a) what CT_G needs declared (a is the N64 address)
 *   CT_ENV                     the switch's name
 *   ct_frame()                 the graphics tasks started so far (the count RT_SHOT and PORT_SHOT use)
 *   ct_getenv(name)            the environment
 *   ct_emit(text, size, first) append to the log (first: the first write of the run, which truncates it)
 *   CT_SNPRINTF                snprintf
 *
 * Values are logged as values, never as raw bytes, so the logs compare across byte orders: integers in decimal,
 * floats as their bits (f + 8 hex digits), other words as x + hex. A pointer into the game heap is the heap block's
 * index (from gHeapFirstBlock) and the offset from its payload (h<index>.<offset>), so that a heap shifted by a few
 * bytes still compares; other pointers are @ + hex (the diff tool names them from each side's symbols); 0 is NULL.
 * Output regions print as name=<count>#<hash> (64-bit FNV-1a over the region's value tokens), with full as
 * name:v,v,...=<count>#<hash>. Structure offsets are the N64's (port/platform/calltrace.c checks them against the
 * native layouts); the game's structures are native in the port, so a field read with
 * CT_W/CT_H/CT_B gives the same value on both runtimes.
 */
#ifndef CALLTRACE_FNS_H
#define CALLTRACE_FNS_H

typedef unsigned int ct_u32;
typedef unsigned long long ct_u64;

/* The game globals the digests read, with their N64 addresses (conker/build/conker.us.elf). */
#define CT_GLOBALS(X)                                                                                                \
    X(gHeapFirstBlock, 0x800380B4) X(gGroundCandidates, 0x800D3300) X(D_800D3584, 0x800D3584)                         \
    X(gCurMapTris, 0x800DBE3C) X(gCurMapTriXZBounds, 0x800DBE40) X(gCurMapTriYBounds, 0x800DBE44)                     \
    X(gCurMapQuadTree, 0x800DBE48) X(db_Object_array, 0x800DBEF4) X(gWorldObjectCount, 0x800DBEF0)                     \
    X(gObjectBlocks, 0x800DBEF8) X(gObjectBlockDelays, 0x800DBEFC) X(gSurfSetA, 0x800D37E0) X(gSurfSetB, 0x800D3830)   \
    X(movement_obj, 0x800CC2D0) X(gModelTriCounts, 0x800C5918) X(gModelVertexCounts, 0x800C57A0)                     \
    X(gWorldObjectContacts, 0x800DBF94) X(gActorTouchedObject, 0x800CBDA0) X(gLedgeX, 0x800CBDFC)                      \
    X(gLedgeZ, 0x800CBD90) X(gLedgeHeight1, 0x800CBDF4) X(gLedgeAngle1, 0x800CBD94) X(gLedgeHeight2, 0x800CBDF8)       \
    X(gLedgeAngle2, 0x800CBD98) X(D_800CBDD4, 0x800CBDD4) X(gTriPlaneNormalX, 0x800CC210)                             \
    X(gTriPlaneNormalY, 0x800CC214) X(gTriPlaneNormalZ, 0x800CC218) X(gTriPlaneDist, 0x800CC21C)                     \
    X(gShadowFaceFlags, 0x800D3668) X(gShadowFaceFlagsEnd, 0x800D366C) X(gAnimModAngle, 0x8008857C)                  \
    X(D_80088554, 0x80088554) X(D_80088558, 0x80088558) X(D_800BE5D0, 0x800BE5D0) X(D_800BE5D4, 0x800BE5D4)          \
    X(gBitmapCodeTree, 0x800BE5D8) X(D_800D3848, 0x800D3848)
/* The includer's declarations for CT_G (native: the link names; the reference: the addresses). */
CT_GLOBALS(CT_DECLARE_GLOBAL)

/* N64 structure offsets (include/structs.h) */
#define CT_ACTOR_SIZE 0x32C
#define CT_ACTOR_CHARACTER_TYPE 0x004
#define CT_ACTOR_XPOS 0x014
#define CT_ACTOR_HIT_VTX 0x264
#define CT_ACTOR_HIT_BOX 0x268
#define CT_ACTOR_HIT_YLIMIT 0x26C
#define CT_ACTOR_TOUCHING_CHAR 0x275
#define CT_OBJ_SIZE 0xA0
#define CT_OBJ_NUM_VERTICES 0x16
#define CT_OBJ_NUM_TRIS 0x56
#define CT_OBJ_FIRST_TRI 0x58
#define CT_TASK_BSS_SIZE 0x06
#define CT_TASK_BSS_OFFSET 0x0A

/* The traced routines: the name both logs use (the port's), the N64 address, and the argument kinds in o32 order:
 * i s32, h s16, H u16, f f32, p pointer (logged as a pointer), o output pointer (logged only as 0 or 1: what it
 * points to is in the outputs), r the caller's return address (not an argument; logged as a pointer). */
#define CT_FUNCS(X)                                                                                                  \
    X(collision_gatherGroundTris, 150A3A70, "ii")                                                                    \
    X(collision_gatherPropGroundTris, 150A43E0, "iiip")                                                              \
    X(collision_gatherActorGroundTris, 150A4FA0, "ii")                                                               \
    X(collision_transformPropTris, 150A44F0, "ipi")                                                                  \
    X(collision_updateActorHitMesh, 150A4B04, "p")                                                                   \
    X(collision_findPropsInBox, 150A6568, "hhoHiiii")                                                                \
    X(collision_findPropsAt, 150A6500, "hhoH")                                                                       \
    X(collision_findPropsBelow, 150A64C8, "hhoi")                                                                    \
    X(func_150A6760, 150A6760, "i")                                                                                  \
    X(collision_castRayWorld, 150AC9C0, "ffffffoooooooof")                                                           \
    X(collision_resolveMapWalls, 150AB1F0, "fffpi")                                                                  \
    X(collision_findLedge, 150AC3E4, "fffpi")                                                                        \
    X(anim_buildBoneMatrices, 150A81D0, "ppppippi")                                                                  \
    X(gfx_copyLevelDlCulled, 150A5378, "pppiii")                                                                     \
    X(func_150183D0, 150183D0, "iipp")                                                                               \
    X(script_runTask, 150ADAF0, "pi")                                                                                \
    X(math_random, 150ADA20, "r")                                                                                    \
    X(math_randomFloat, 150ADA68, "r")

enum {
#define CT_ENUM(name, addr, args) CT_##name,
    CT_FUNCS(CT_ENUM)
#undef CT_ENUM
    CT_N
};
static const struct {
    const char *name;
    const char *args;
} ct_fns[CT_N] = {
#define CT_ROW(name, addr, args) { #name, args },
    CT_FUNCS(CT_ROW)
#undef CT_ROW
};

/* What a call saw before it ran (for the digests that need it). */
typedef struct CtPre {
    ct_u32 a[16];    /* the arguments, o32 slots (floats as bits) */
    ct_u32 cursor;   /* anim_buildBoneMatrices: *cursor at entry */
    ct_u32 sp;       /* the caller's stack pointer (set by the wrapper): pointers near it are logged as stk */
    unsigned n;      /* the line so far (frame, depth, name, arguments, inputs), made before the call */
    char text[4096];
} CtPre;

static long ct_lo = -1, ct_hi = -2;
static int ct_full, ct_ready, ct_first = 1;
int ct_depth; /* traced calls in progress (the wrappers count it) */

/* ------------------------------------------------------------------ output */
#define CT_OUT_SIZE (1u << 20)
static char ct_out[CT_OUT_SIZE + 4096];
static unsigned ct_out_n;
static long ct_out_frame = -1;

static void ct_flush(void) {
    if (ct_out_n) {
        ct_emit(ct_out, ct_out_n, ct_first);
        ct_first = 0;
        ct_out_n = 0;
    }
}
static CtPre *ct_sink; /* while set, the text goes to the call's own line (made before the call runs) */
static void ct_puts(const char *s) {
    if (ct_sink) {
        while (*s && ct_sink->n < sizeof ct_sink->text - 1) ct_sink->text[ct_sink->n++] = *s++;
        ct_sink->text[ct_sink->n] = 0;
        return;
    }
    while (*s) {
        if (ct_out_n >= CT_OUT_SIZE) ct_flush();
        ct_out[ct_out_n++] = *s++;
    }
}

/* ------------------------------------------------------------------ the switch */
static long ct_number(const char **p) {
    long v = 0;
    while (**p >= '0' && **p <= '9') v = v * 10 + (*(*p)++ - '0');
    return v;
}
static void ct_init(void) {
    const char *s = ct_getenv(CT_ENV);
    ct_ready = 1;
    if (!s || !*s) return;
    ct_lo = ct_number(&s);
    ct_hi = ct_lo;
    if (*s == ',') {
        s++;
        ct_hi = ct_number(&s);
    }
    if (*s == ',' && s[1] == 'f') ct_full = 1;
}
/* Is a call now traced? (cheap: the wrappers ask it on every call) */
static int ct_enabled(void) {
    long f;
    if (!ct_ready) ct_init();
    if (ct_lo > ct_hi) return 0;
    f = ct_frame();
    if (f != ct_out_frame) { /* a new frame: write out the last one */
        ct_flush();
        ct_out_frame = f;
    }
    return f >= ct_lo && f <= ct_hi;
}

/* ------------------------------------------------------------------ values and regions */
static ct_u64 ct_hash;
static unsigned ct_count, ct_in_region;

static void ct_hash_str(const char *s) {
    for (; *s; s++) ct_hash = (ct_hash ^ (unsigned char)*s) * 0x100000001B3ull;
    ct_hash = (ct_hash ^ ',') * 0x100000001B3ull;
}
/* A value token: into the current region's hash (and, with full, the line), or straight into the line. */
static void ct_tok(const char *t) {
    if (ct_in_region) {
        ct_hash_str(t);
        if (ct_full) {
            ct_puts(ct_count ? "," : ":");
            ct_puts(t);
        }
        ct_count++;
    } else {
        ct_puts(t);
    }
}
static void ct_i(ct_u32 v) {
    char b[16];
    CT_SNPRINTF(b, sizeof b, "%d", (int)v);
    ct_tok(b);
}
static void ct_x(ct_u32 v) {
    char b[16];
    CT_SNPRINTF(b, sizeof b, "x%x", v);
    ct_tok(b);
}
static void ct_f(ct_u32 bits) {
    char b[16];
    CT_SNPRINTF(b, sizeof b, "f%08x", bits);
    ct_tok(b);
}
static void ct_s16(ct_u32 v) { ct_i((ct_u32)(int)(short)v); }

/* The heap blocks (address order), read once per line. */
#define CT_MAX_BLOCKS 32768
static ct_u32 ct_blocks[CT_MAX_BLOCKS];
static unsigned ct_nblocks;
static int ct_blocks_valid;
static ct_u32 ct_heap_end;

/* CT_HEAP_W(a): a word of a heap block header (the native defines its own: it keeps them in the N64's byte order) */
#ifndef CT_HEAP_W
#define CT_HEAP_W(a) CT_W(a)
#endif
static void ct_read_heap(void) {
    ct_u32 b = CT_W(CT_G(gHeapFirstBlock)), last = 0;
    ct_nblocks = 0;
    while (b && ct_nblocks < CT_MAX_BLOCKS) {
        if (b <= last || b < 0x80000000u || b >= 0x80800000u) break; /* not a block list (yet) */
        ct_blocks[ct_nblocks++] = b;
        last = b;
        b = CT_HEAP_W(b);
    }
    ct_heap_end = ct_nblocks ? last + 12 + (CT_HEAP_W(last + 8) & 0xFFFFFF) : 0;
    ct_blocks_valid = 1;
}
static ct_u32 ct_sp; /* the traced call's caller's stack pointer */
static void ct_p(ct_u32 p) {
    char b[32];
    if (p == 0) {
        ct_tok("0");
        return;
    }
    if (p - (ct_sp - 0x10000u) < 0x20000u) { /* the caller's locals: the two runtimes' stacks have nothing in common */
        ct_tok("stk");
        return;
    }
    if (!ct_blocks_valid) ct_read_heap();
    if (ct_nblocks && p >= ct_blocks[0] && p < ct_heap_end) {
        unsigned lo = 0, hi = ct_nblocks; /* the last block that starts at or below p */
        while (hi - lo > 1) {
            unsigned mid = (lo + hi) / 2;
            if (ct_blocks[mid] <= p) lo = mid;
            else hi = mid;
        }
        CT_SNPRINTF(b, sizeof b, "h%u.%d", lo, (int)(p - ct_blocks[lo] - 12));
    } else {
        CT_SNPRINTF(b, sizeof b, "@%x", p);
    }
    ct_tok(b);
}
static void ct_field(const char *name) {
    ct_puts(" ");
    ct_puts(name);
    ct_puts("=");
}
static void ct_rb(const char *name) {
    ct_puts(" ");
    ct_puts(name);
    ct_hash = 0xCBF29CE484222325ull;
    ct_count = 0;
    ct_in_region = 1;
}
static void ct_re(void) {
    char b[48];
    ct_in_region = 0;
    CT_SNPRINTF(b, sizeof b, "=%u#%016llx", ct_count, ct_hash);
    ct_puts(b);
}

/* ------------------------------------------------------------------ digests shared by several routines */
#define CT_MAX_REGION 400000u
static ct_u32 ct_cap(ct_u32 n) { return n > CT_MAX_REGION ? CT_MAX_REGION : n; }

/* gGroundCandidates[0..n): height, triangle, vertex base, owner */
static void ct_candidates(ct_u32 n) {
    ct_u32 e = CT_G(gGroundCandidates), k;
    if (n > 40) n = 40;
    ct_rb("cand");
    for (k = 0; k < n; k++, e += 16) {
        ct_i(CT_W(e));
        ct_p(CT_W(e + 4));
        ct_p(CT_W(e + 8));
        ct_i(CT_W(e + 12));
    }
    ct_re();
}
/* n halfword lists: u16 values */
static void ct_u16s(const char *name, ct_u32 a, ct_u32 n) {
    ct_u32 k;
    n = a ? ct_cap(n) : 0;
    ct_rb(name);
    for (k = 0; k < n; k++) ct_i(CT_H(a + 2 * k));
    ct_re();
}
static void ct_s16s(const char *name, ct_u32 a, ct_u32 n) {
    ct_u32 k;
    n = a ? ct_cap(n) : 0;
    ct_rb(name);
    for (k = 0; k < n; k++) ct_s16(CT_H(a + 2 * k));
    ct_re();
}
/* n 16-byte vertices: x y z (s16) */
static void ct_vtx3(const char *name, ct_u32 a, ct_u32 n) {
    ct_u32 k;
    n = a ? ct_cap(n) : 0;
    ct_rb(name);
    for (k = 0; k < n; k++, a += 16) {
        ct_s16(CT_H(a));
        ct_s16(CT_H(a + 2));
        ct_s16(CT_H(a + 4));
    }
    ct_re();
}
static void ct_words_f(const char *name, ct_u32 a, ct_u32 n) {
    ct_u32 k;
    n = a ? ct_cap(n) : 0;
    ct_rb(name);
    for (k = 0; k < n; k++) ct_f(CT_W(a + 4 * k));
    ct_re();
}
static void ct_words_i(const char *name, ct_u32 a, ct_u32 n) {
    ct_u32 k;
    n = a ? ct_cap(n) : 0;
    ct_rb(name);
    for (k = 0; k < n; k++) ct_i(CT_W(a + 4 * k));
    ct_re();
}
static int ct_sext16(ct_u32 v) { return (int)(short)v; }
/* The zone tree (gCurMapQuadTree) in func_150A6760's order: halfword `field` of every node. */
static void ct_zones(const char *name, ct_u32 field) {
    ct_u32 node = CT_W(CT_G(gCurMapQuadTree)), k = 0;
    ct_rb(name);
    while (node && k++ < CT_MAX_REGION) {
        int child = ct_sext16(CT_H(node + 0xC)), next = ct_sext16(CT_H(node + 4));
        ct_s16(CT_H(node + field));
        if (child) node += child;
        else if (next) node += next;
        else break;
    }
    ct_re();
}
static void ct_props(const char *name, ct_u32 props, ct_u32 count) { ct_u16s(name, props, count); }
static void ct_ptr_field(const char *name, ct_u32 p) {
    ct_field(name);
    ct_p(p);
}
static void ct_int_field(const char *name, ct_u32 v) {
    ct_field(name);
    ct_i(v);
}
static void ct_f_field(const char *name, ct_u32 v) {
    ct_field(name);
    ct_f(v);
}
/* A display-list word pair; the words that hold addresses (G_VTX, G_DL, G_MTX, G_MOVEMEM, G_SETTIMG, G_SETZIMG,
 * G_SETCIMG, G_RDPHALF_1) are logged as pointers when they are KSEG0 or physical RAM addresses. */
static void ct_gfx(ct_u32 w0, ct_u32 w1) {
    ct_u32 op = w0 >> 24;
    ct_x(w0);
    if ((op == 0x01 || op == 0xDE || op == 0xDA || op == 0xDC || op == 0xFD || op == 0xFE || op == 0xFF || op == 0xE1)
        && ((w1 >= 0x80000000u && w1 < 0x80800000u) || w1 < 0x00800000u) && w1 != 0) {
        ct_p(w1 | 0x80000000u);
    } else {
        ct_x(w1);
    }
}

/* ------------------------------------------------------------------ per routine */
static void ct_line_begin(int fn, const CtPre *pre) {
    char b[64];
    const char *k = ct_fns[fn].args;
    int i;
    ct_blocks_valid = 0;
    CT_SNPRINTF(b, sizeof b, "%ld %d %s a=", ct_frame(), ct_depth, ct_fns[fn].name);
    ct_puts(b);
    for (i = 0; k[i]; i++) {
        ct_u32 v = pre->a[i];
        if (i) ct_puts(",");
        switch (k[i]) {
        case 'h': ct_s16(v); break;
        case 'H': ct_i(v & 0xFFFF); break;
        case 'f': ct_f(v); break;
        case 'p': ct_p(v); break;
        case 'r': ct_p(v); break; /* the caller's return address */
        case 'o': ct_tok(v ? "1" : "0"); break;
        default: ct_i(v); break;
        }
    }
}

/* Inputs, logged before the call runs: what the pointer arguments point to. */
static void ct_inputs(int fn, CtPre *pre) {
    ct_u32 *a = pre->a;
    switch (fn) {
    case CT_collision_gatherPropGroundTris:
        ct_props("i.props", a[3], a[2]);
        break;
    case CT_collision_transformPropTris:
        ct_props("i.props", a[1], a[0]);
        break;
    case CT_collision_updateActorHitMesh:
    case CT_collision_resolveMapWalls:
    case CT_collision_findLedge: {
        ct_u32 actor = fn == CT_collision_updateActorHitMesh ? a[0] : a[3];
        ct_u32 slot = (actor - CT_G(movement_obj)) / CT_ACTOR_SIZE;
        ct_int_field("i.slot", slot < 26 ? slot : (ct_u32)-1); /* -1: not one of movement_obj */
        ct_words_f("i.pos", actor + CT_ACTOR_XPOS, 3);
        break;
    }
    case CT_anim_buildBoneMatrices:
        pre->cursor = CT_W(a[0]);
        ct_ptr_field("i.cursor", pre->cursor);
        ct_rb("i.transform"); /* the affine part: the callers leave the w column unset (stack garbage) */
        {
            ct_u32 k;
            for (k = 0; k < 16; k++)
                if ((k & 3) != 3) ct_f(CT_W(a[1] + 4 * k));
        }
        ct_re();
        break;
    case CT_gfx_copyLevelDlCulled:
        ct_words_f("i.view", a[2], 16);
        break;
    case CT_script_runTask:
        ct_int_field("i.task", CT_H(a[0]));
        break;
    default:
        break;
    }
}

/* After the call: its result and what it wrote. */
static void ct_outputs(int fn, const CtPre *pre, ct_u32 r) {
    const ct_u32 *a = pre->a;
    ct_blocks_valid = 0; /* the call may have allocated or freed */
    switch (fn) {
    case CT_collision_gatherGroundTris:
    case CT_collision_gatherPropGroundTris:
    case CT_collision_gatherActorGroundTris:
        ct_int_field("r", r);
        ct_candidates(r);
        if (fn == CT_collision_gatherGroundTris) ct_int_field("D_800D3584", CT_W(CT_G(D_800D3584)));
        break;
    case CT_collision_transformPropTris: {
        ct_u32 count = a[0], props = a[1], k, objs = CT_W(CT_G(db_Object_array));
        ct_u32 blocks = CT_W(CT_G(gObjectBlocks)), delays = CT_W(CT_G(gObjectBlockDelays));
        ct_u32 xz = CT_W(CT_G(gCurMapTriXZBounds)), yb = CT_W(CT_G(gCurMapTriYBounds));
        ct_rb("delay");
        for (k = 0; k < count; k++) ct_i(CT_B(delays + CT_H(props + 2 * k)));
        ct_re();
        ct_rb("block");
        for (k = 0; k < count; k++) ct_p(CT_W(blocks + 4 * CT_H(props + 2 * k)));
        ct_re();
        ct_rb("vtx"); /* the props' transformed vertices (x y z) */
        for (k = 0; k < count && a[2] == 0; k++) {
            ct_u32 idx = CT_H(props + 2 * k), obj = objs + idx * CT_OBJ_SIZE, blk = CT_W(blocks + 4 * idx), n, v;
            if (!blk) continue;
            n = ct_cap(CT_H(obj + CT_OBJ_NUM_VERTICES));
            for (v = 0; v < n; v++) {
                ct_s16(CT_H(blk + 16 * v));
                ct_s16(CT_H(blk + 16 * v + 2));
                ct_s16(CT_H(blk + 16 * v + 4));
            }
        }
        ct_re();
        ct_rb("bounds"); /* the props' triangle bounds: minX minZ maxX maxZ, minY maxY */
        for (k = 0; k < count; k++) {
            ct_u32 obj = objs + CT_H(props + 2 * k) * CT_OBJ_SIZE, first = CT_H(obj + CT_OBJ_FIRST_TRI), t;
            ct_u32 n = ct_cap(CT_H(obj + CT_OBJ_NUM_TRIS));
            for (t = 0; t < n; t++) {
                ct_s16(CT_H(xz + 8 * (first + t)));
                ct_s16(CT_H(xz + 8 * (first + t) + 2));
                ct_s16(CT_H(xz + 8 * (first + t) + 4));
                ct_s16(CT_H(xz + 8 * (first + t) + 6));
                ct_s16(CT_H(yb + 4 * (first + t)));
                ct_s16(CT_H(yb + 4 * (first + t) + 2));
            }
        }
        ct_re();
        break;
    }
    case CT_collision_updateActorHitMesh: {
        ct_u32 actor = a[0], model = CT_B(actor + CT_ACTOR_CHARACTER_TYPE);
        ct_u32 vtx = CT_W(actor + CT_ACTOR_HIT_VTX), box = CT_W(actor + CT_ACTOR_HIT_BOX);
        ct_u32 yl = CT_W(actor + CT_ACTOR_HIT_YLIMIT), nt = CT_H(CT_G(gModelTriCounts) + 2 * model);
        ct_ptr_field("hit_vtx", vtx);
        ct_ptr_field("hit_box", box);
        ct_ptr_field("hit_ylimit", yl);
        if (vtx) ct_vtx3("vtx", vtx, CT_H(CT_G(gModelVertexCounts) + 2 * model));
        if (box) ct_s16s("box", box, 4 * nt);
        if (yl) ct_s16s("ylimit", yl, 2 * nt);
        break;
    }
    case CT_collision_findPropsInBox:
    case CT_collision_findPropsAt:
    case CT_collision_findPropsBelow: {
        ct_u32 groups = a[2], nb = CT_W(groups);
        ct_int_field("r", r);
        ct_int_field("groups", nb);
        ct_u16s("setA", CT_G(gSurfSetA), r > 40 ? 40 : r);
        ct_u16s("setB", CT_G(gSurfSetB), nb > 40 ? 40 : nb);
        break;
    }
    case CT_func_150A6760:
        ct_zones("zones", 0);
        break;
    case CT_collision_castRayWorld:
        ct_int_field("r", r);
        if (r) {
            if (a[6]) ct_ptr_field("tri", CT_W(a[6]));
            if (a[7]) ct_s16s("triv", a[7], 9);
            ct_rb("hit"); /* x y z distance */
            ct_f(a[8] ? CT_W(a[8]) : 0);
            ct_f(a[9] ? CT_W(a[9]) : 0);
            ct_f(a[10] ? CT_W(a[10]) : 0);
            ct_f(a[11] ? CT_W(a[11]) : 0);
            ct_re();
            if (a[12]) ct_int_field("object", CT_W(a[12]));
            if (a[13]) ct_int_field("surface", CT_W(a[13]));
        }
        ct_ptr_field("curMapTris", CT_W(CT_G(gCurMapTris)));
        break;
    case CT_collision_resolveMapWalls:
    case CT_collision_findLedge: {
        ct_u32 actor = a[3];
        if (fn == CT_collision_resolveMapWalls) ct_int_field("r", r);
        ct_words_f("pos", actor + CT_ACTOR_XPOS, 3);
        ct_int_field("touching", CT_B(actor + CT_ACTOR_TOUCHING_CHAR));
        ct_u16s("touched", CT_G(gActorTouchedObject), 25);
        ct_words_i("contacts", CT_W(CT_G(gWorldObjectContacts)), CT_W(CT_G(gWorldObjectCount)));
        ct_rb("ledge");
        ct_f(CT_W(CT_G(gLedgeX)));
        ct_f(CT_W(CT_G(gLedgeZ)));
        ct_f(CT_W(CT_G(gLedgeHeight1)));
        ct_f(CT_W(CT_G(gLedgeAngle1)));
        ct_f(CT_W(CT_G(gLedgeHeight2)));
        ct_f(CT_W(CT_G(gLedgeAngle2)));
        ct_re();
        ct_rb("plane");
        ct_f(CT_W(CT_G(gTriPlaneNormalX)));
        ct_f(CT_W(CT_G(gTriPlaneNormalY)));
        ct_f(CT_W(CT_G(gTriPlaneNormalZ)));
        ct_f(CT_W(CT_G(gTriPlaneDist)));
        ct_re();
        ct_int_field("D_800CBDD4", CT_B(CT_G(D_800CBDD4)));
        ct_ptr_field("curMapTris", CT_W(CT_G(gCurMapTris)));
        break;
    }
    case CT_anim_buildBoneMatrices: {
        ct_u32 n = a[2] ? a[4] : 1;
        ct_words_f("mtx", pre->cursor, 16 * (n > 256 ? 256 : n));
        ct_ptr_field("cursor", CT_W(a[0]));
        ct_int_field("modAngle", CT_W(CT_G(gAnimModAngle)));
        ct_int_field("D_80088554", CT_W(CT_G(D_80088554)));
        ct_int_field("D_80088558", CT_W(CT_G(D_80088558)));
        break;
    }
    case CT_gfx_copyLevelDlCulled: {
        ct_u32 g = a[1], n = (r - g) / 8, k, s = CT_W(CT_G(gShadowFaceFlags)), e = CT_W(CT_G(gShadowFaceFlagsEnd));
        ct_int_field("r", n); /* commands written */
        ct_rb("dl");
        for (k = 0; k < ct_cap(n); k++) ct_gfx(CT_W(g + 8 * k), CT_W(g + 8 * k + 4));
        ct_re();
        ct_rb("faces");
        for (k = 0; s + k < e && k < CT_MAX_REGION; k++) ct_i(CT_B(s + k));
        ct_re();
        ct_zones("views", 2);
        break;
    }
    case CT_func_150183D0: {
        ct_u32 rows = CT_W(CT_G(D_800BE5D4)), tree = CT_W(CT_G(gBitmapCodeTree)), k;
        static ct_u32 stack[4096];
        unsigned sp = 0, seen = 0;
        ct_ptr_field("bitmap", CT_W(CT_G(D_800BE5D0)));
        ct_ptr_field("rows", rows);
        ct_ptr_field("tree", tree);
        ct_rb("starts");
        for (k = 0; k < ct_cap(a[1]) && rows; k++) {
            ct_i(CT_H(rows + 4 * k));
            ct_s16(CT_H(rows + 4 * k + 2));
        }
        ct_re();
        ct_rb("codes"); /* the tree, depth first: leaf values, -1 for an inner node */
        if (tree) stack[sp++] = 0;
        while (sp && seen++ < 65536) {
            ct_u32 off = stack[--sp];
            int v = ct_sext16(CT_H(tree + off));
            ct_i((ct_u32)v);
            if (v < 0 && sp + 2 <= 4096) {
                stack[sp++] = CT_H(tree + off + 4);
                stack[sp++] = CT_H(tree + off + 2);
            }
        }
        ct_re();
        break;
    }
    case CT_math_random: /* the low word of the new state ($v0; math_randomFloat returns in $f0 and logs nothing) */
        ct_int_field("r", r);
        break;
    case CT_script_runTask: {
        ct_u32 node = a[0];
        ct_words_i("bss", node + CT_H(node + CT_TASK_BSS_OFFSET), CT_H(node + CT_TASK_BSS_SIZE) / 4);
        ct_int_field("result", CT_W(CT_G(D_800D3848)));
        break;
    }
    default:
        break;
    }
}

/* The wrappers' two halves: before the call (the start of its line: the arguments and what they point to; the
 * wrapper then runs the routine with ct_depth raised) and after it (the result and the outputs). The lines of
 * nested calls come out before their caller's. */
static void ct_before(int fn, CtPre *pre) {
    pre->n = 0;
    pre->text[0] = 0;
    ct_sink = pre;
    ct_sp = pre->sp;
    ct_line_begin(fn, pre);
    ct_inputs(fn, pre);
    ct_sink = 0;
}
static void ct_after(int fn, CtPre *pre, ct_u32 r) {
    ct_sp = pre->sp;
    ct_puts(pre->text);
    ct_outputs(fn, pre, r);
    ct_puts("\n");
}
#endif
