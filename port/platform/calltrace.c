/* PORT_CALLTRACE=a,b[,full]: the call trace of the state-dependent hand-written routines (port/platform/calltrace_fns.h
 * says what it logs) for graphics frames a..b, into $PORT_OUT/calltrace.txt. The reference runtime logs the same
 * with RT_CALLTRACE (tools/miyoo/ref-patches/rt-calltrace.patch); port/tools/calltrace_diff.py compares the two.
 *
 * The routines are wrapped at link time (port/tools/build_port.py passes --wrap=<name> for each of CT_FUNCS), so
 * port/hasm stays as it is: a call from another object goes to __wrap_<name> here, which calls __real_<name>. A call
 * inside the object that defines the routine (port/hasm's own helpers) is not seen; the reference sees some of those
 * (its routines call each other through their N64 entry points) at a nesting depth above 0, which the diff reports
 * apart. Switched off, a wrapper only asks ct_enabled() and calls the routine.
 */
#include <ultra64.h>
#include "structs.h"
#include "host.h"

long port_frame_count(void);                                                            /* os_dev.c */
int host_append_file(const char *path, const void *data, unsigned size, int truncate); /* host_append.c */

#define CT_ENV "PORT_CALLTRACE"
#define CT_W(a) (*(volatile u32 *)(unsigned long)(ct_u32)(a))
#define CT_H(a) (*(volatile u16 *)(unsigned long)(ct_u32)(a))
#define CT_B(a) (*(volatile u8 *)(unsigned long)(ct_u32)(a))
#define CT_HEAP_W(a) __builtin_bswap32(CT_W(a)) /* heap block headers: N64 byte order (AllocatorBlock, structs.h) */
/* the game's globals by their link names (no game header: their declared types do not matter here) */
#define CT_DECLARE_GLOBAL(name, n64) extern char ct_g_##name[] __asm__(#name);
#define CT_G(name) ((ct_u32)(unsigned long)ct_g_##name)
#define CT_SNPRINTF host_snprintf
static long ct_frame(void) { return port_frame_count(); }
static const char *ct_getenv(const char *name) { return host_getenv(name); }
static void ct_emit(const char *text, unsigned size, int first) {
    char path[512];
    const char *dir = host_getenv("PORT_OUT");
    host_snprintf(path, sizeof path, "%s/calltrace.txt", dir ? dir : "/tmp");
    if (host_append_file(path, text, size, first) != 0) host_fatal("[calltrace] cannot write %s", path);
}
#include "calltrace_fns.h"

/* The N64 offsets the digests use are the native ones. */
#define CT_CAT(a, b) a##b
#define CT_ASSERT(cond, line) typedef char CT_CAT(ct_check_, line)[(cond) ? 1 : -1]
CT_ASSERT(sizeof(Actor) == CT_ACTOR_SIZE, __LINE__);
CT_ASSERT(__builtin_offsetof(Actor, character_type) == CT_ACTOR_CHARACTER_TYPE, __LINE__);
CT_ASSERT(__builtin_offsetof(Actor, xpos) == CT_ACTOR_XPOS, __LINE__);
CT_ASSERT(__builtin_offsetof(Actor, hit_vtx_array) == CT_ACTOR_HIT_VTX, __LINE__);
CT_ASSERT(__builtin_offsetof(Actor, hit_box_array) == CT_ACTOR_HIT_BOX, __LINE__);
CT_ASSERT(__builtin_offsetof(Actor, hit_ylimit_array) == CT_ACTOR_HIT_YLIMIT, __LINE__);
CT_ASSERT(__builtin_offsetof(Actor, touching_char) == CT_ACTOR_TOUCHING_CHAR, __LINE__);
CT_ASSERT(sizeof(WorldObject) == CT_OBJ_SIZE, __LINE__);
CT_ASSERT(__builtin_offsetof(WorldObject, numVertices) == CT_OBJ_NUM_VERTICES, __LINE__);
CT_ASSERT(__builtin_offsetof(WorldObject, numTris) == CT_OBJ_NUM_TRIS, __LINE__);
CT_ASSERT(__builtin_offsetof(WorldObject, firstTri) == CT_OBJ_FIRST_TRI, __LINE__);
CT_ASSERT(__builtin_offsetof(IdRecord, BSSSize) == CT_TASK_BSS_SIZE, __LINE__);
CT_ASSERT(__builtin_offsetof(IdRecord, BssOffset) == CT_TASK_BSS_OFFSET, __LINE__);
CT_ASSERT(sizeof(GroundCandidate) == 16 && __builtin_offsetof(GroundCandidate, tri) == 4, __LINE__);
CT_ASSERT(__builtin_offsetof(GroundCandidate, vtxBase) == 8 && __builtin_offsetof(GroundCandidate, owner) == 12, __LINE__);
CT_ASSERT(__builtin_offsetof(ZoneNode, views) == 2 && __builtin_offsetof(ZoneNode, next) == 4, __LINE__);
CT_ASSERT(__builtin_offsetof(ZoneNode, child) == 0xC, __LINE__);
CT_ASSERT(__builtin_offsetof(AllocatorBlock, taggedSize) == 8, __LINE__);

static ct_u32 ct_bits(f32 f) {
    union {
        f32 f;
        ct_u32 u;
    } b;
    b.f = f;
    return b.u;
}
#define P(x) ((ct_u32)(unsigned long)(x))
#define F(x) ct_bits(x)
#define S16(x) ((ct_u32)(s32)(x))

/* A wrapper: `fill` stores the arguments in pre.a (o32 order, floats as bits). The traced half is its own function
 * so that the untraced path does not carry its frame. */
#define CT_WRAP(type, name, params, args, fill)                                                                     \
    extern type __real_##name params;                                                                               \
    static __attribute__((noinline)) type ct_traced_##name params {                                                 \
        CtPre pre;                                                                                                  \
        type r;                                                                                                     \
        pre.sp = P(&pre);                                                                                           \
        fill;                                                                                                       \
        ct_before(CT_##name, &pre);                                                                                 \
        ct_depth++;                                                                                                 \
        r = __real_##name args;                                                                                     \
        ct_depth--;                                                                                                 \
        ct_after(CT_##name, &pre, P(r));                                                                            \
        return r;                                                                                                   \
    }                                                                                                               \
    type __wrap_##name params { return ct_enabled() ? ct_traced_##name args : __real_##name args; }
#define CT_WRAP_VOID(name, params, args, fill)                                                                      \
    extern void __real_##name params;                                                                               \
    static __attribute__((noinline)) void ct_traced_##name params {                                                 \
        CtPre pre;                                                                                                  \
        pre.sp = P(&pre);                                                                                           \
        fill;                                                                                                       \
        ct_before(CT_##name, &pre);                                                                                 \
        ct_depth++;                                                                                                 \
        __real_##name args;                                                                                         \
        ct_depth--;                                                                                                 \
        ct_after(CT_##name, &pre, 0);                                                                               \
    }                                                                                                               \
    void __wrap_##name params {                                                                                     \
        if (ct_enabled()) ct_traced_##name args;                                                                    \
        else __real_##name args;                                                                                    \
    }

CT_WRAP(s32, collision_gatherGroundTris, (s32 x, s32 z), (x, z), (pre.a[0] = x, pre.a[1] = z))
CT_WRAP(s32, collision_gatherPropGroundTris, (s32 x, s32 z, s32 count, u16 *props), (x, z, count, props),
        (pre.a[0] = x, pre.a[1] = z, pre.a[2] = count, pre.a[3] = P(props)))
CT_WRAP(s32, collision_gatherActorGroundTris, (s32 x, s32 z), (x, z), (pre.a[0] = x, pre.a[1] = z))
CT_WRAP_VOID(collision_transformPropTris, (s32 count, u16 *props, s32 arg2), (count, props, arg2),
             (pre.a[0] = count, pre.a[1] = P(props), pre.a[2] = arg2))
CT_WRAP_VOID(collision_updateActorHitMesh, (void *actor), (actor), (pre.a[0] = P(actor)))
CT_WRAP(s32, collision_findPropsInBox, (s16 x, s16 z, s32 *groups, u16 group, s32 ix, s32 iz, s32 minY, s32 maxY),
        (x, z, groups, group, ix, iz, minY, maxY),
        (pre.a[0] = S16(x), pre.a[1] = S16(z), pre.a[2] = P(groups), pre.a[3] = group, pre.a[4] = ix, pre.a[5] = iz,
         pre.a[6] = minY, pre.a[7] = maxY))
CT_WRAP(s32, collision_findPropsAt, (s16 x, s16 z, s32 *groups, u16 mask), (x, z, groups, mask),
        (pre.a[0] = S16(x), pre.a[1] = S16(z), pre.a[2] = P(groups), pre.a[3] = mask))
CT_WRAP_VOID(func_150A6760, (s32 index), (index), (pre.a[0] = index))
CT_WRAP(s32, collision_castRayWorld,
        (f32 x, f32 y, f32 z, f32 dx, f32 dy, f32 dz, void *outTriVerts, void *outTri, f32 *hitX, f32 *hitY, f32 *hitZ,
         f32 *outDist, s32 *outObject, s32 *outSurface, f32 maxDist),
        (x, y, z, dx, dy, dz, outTriVerts, outTri, hitX, hitY, hitZ, outDist, outObject, outSurface, maxDist),
        (pre.a[0] = F(x), pre.a[1] = F(y), pre.a[2] = F(z), pre.a[3] = F(dx), pre.a[4] = F(dy), pre.a[5] = F(dz),
         pre.a[6] = P(outTriVerts), pre.a[7] = P(outTri), pre.a[8] = P(hitX), pre.a[9] = P(hitY), pre.a[10] = P(hitZ),
         pre.a[11] = P(outDist), pre.a[12] = P(outObject), pre.a[13] = P(outSurface), pre.a[14] = F(maxDist)))
CT_WRAP(s32, collision_resolveMapWalls, (f32 x, f32 y, f32 z, void *actor, s32 arg4), (x, y, z, actor, arg4),
        (pre.a[0] = F(x), pre.a[1] = F(y), pre.a[2] = F(z), pre.a[3] = P(actor), pre.a[4] = arg4))
CT_WRAP_VOID(collision_findLedge, (f32 x, f32 y, f32 z, void *actor, s32 arg4), (x, y, z, actor, arg4),
             (pre.a[0] = F(x), pre.a[1] = F(y), pre.a[2] = F(z), pre.a[3] = P(actor), pre.a[4] = arg4))
CT_WRAP_VOID(anim_buildBoneMatrices,
             (void *cursor, void *transform, void *anim, s32 arg3, s32 numParts, s16 *arg5, u8 *remap, s32 scale),
             (cursor, transform, anim, arg3, numParts, arg5, remap, scale),
             (pre.a[0] = P(cursor), pre.a[1] = P(transform), pre.a[2] = P(anim), pre.a[3] = arg3, pre.a[4] = numParts,
              pre.a[5] = P(arg5), pre.a[6] = P(remap), pre.a[7] = scale))
CT_WRAP(void *, gfx_copyLevelDlCulled, (void *dl, void *gfx, void *viewMtx, s32 arg3, s32 arg4, s32 viewMask),
        (dl, gfx, viewMtx, arg3, arg4, viewMask),
        (pre.a[0] = P(dl), pre.a[1] = P(gfx), pre.a[2] = P(viewMtx), pre.a[3] = arg3, pre.a[4] = arg4,
         pre.a[5] = viewMask))
/* The random generator: the argument logged is the caller's return address. math_randomU8 is math_random's other
 * name on the N64 (one entry point), so it is logged as math_random. */
#define CT_WRAP_RAND(type, name, real, id)                                                                          \
    extern type real(void);                                                                                         \
    static __attribute__((noinline)) type ct_traced_##name(ct_u32 ra) {                                             \
        CtPre pre;                                                                                                  \
        type r;                                                                                                     \
        pre.sp = P(&pre);                                                                                           \
        pre.a[0] = ra;                                                                                              \
        ct_before(id, &pre);                                                                                        \
        ct_depth++;                                                                                                 \
        r = real();                                                                                                 \
        ct_depth--;                                                                                                 \
        ct_after(id, &pre, (ct_u32)(u32)r);                                                                         \
        return r;                                                                                                   \
    }                                                                                                               \
    type __wrap_##name(void) {                                                                                      \
        return ct_enabled() ? ct_traced_##name(P(__builtin_return_address(0))) : real();                           \
    }
CT_WRAP_RAND(u32, math_random, __real_math_random, CT_math_random)
CT_WRAP_RAND(s32, math_randomU8, __real_math_randomU8, CT_math_random)
CT_WRAP_RAND(f32, math_randomFloat, __real_math_randomFloat, CT_math_randomFloat)
CT_WRAP_VOID(func_150183D0, (s32 stride, s32 height, u8 *bitmap, s32 *cells), (stride, height, bitmap, cells),
             (pre.a[0] = stride, pre.a[1] = height, pre.a[2] = P(bitmap), pre.a[3] = P(cells)))
CT_WRAP_VOID(script_runTask, (void *node, s32 mode), (node, mode), (pre.a[0] = P(node), pre.a[1] = mode))

/* collision_findPropsBelow is void in C, but the N64 routine leaves collision_findPropsInBox's count in $v0, which the
 * trace logs: port/hasm/collision_query.c's collision_findPropsBelow is a call of port_findPropsBelow (the same
 * routine with the count), so the traced path calls that. */
extern void __real_collision_findPropsBelow(s16 x, s16 z, s32 *groups, s32 y);
extern s32 port_findPropsBelow(s16 x, s16 z, s32 *groups, s32 y);
static __attribute__((noinline)) void ct_traced_collision_findPropsBelow(s16 x, s16 z, s32 *groups, s32 y) {
    CtPre pre;
    s32 r;
    pre.a[0] = S16(x);
    pre.a[1] = S16(z);
    pre.a[2] = P(groups);
    pre.a[3] = y;
    pre.sp = P(&pre);
    ct_before(CT_collision_findPropsBelow, &pre);
    ct_depth++;
    r = port_findPropsBelow(x, z, groups, y);
    ct_depth--;
    ct_after(CT_collision_findPropsBelow, &pre, (ct_u32)r);
}
void __wrap_collision_findPropsBelow(s16 x, s16 z, s32 *groups, s32 y) {
    if (ct_enabled()) ct_traced_collision_findPropsBelow(x, z, groups, y);
    else __real_collision_findPropsBelow(x, z, groups, y);
}
