/* C rewrites of the hand-written ray cast and triangle/box tests:
 *   game/Collision/RayWorld/rayworld.s        collision_castRayWorld and its internal routines
 *   game/Math/TriBoxFace/triboxface.s          gQuarterSineTable, math_triBoxFacePlane
 *   game/Math/TriBoxBevel/triboxbevel.s        math_triBoxBevel2D, math_triBoxBevel3D, math_triBoxCheckPoint,
 *                                              math_triBoxCheckLine, math_triBoxSign3
 *   game/Math/TriBoxPointInTri/triboxpointintri.s  math_triBoxPointInTri
 *   game/Math/TriCube/tricube.s                math_storeTriPlane, math_triCubeOverlap (+ its tail func_150AAD84)
 *   game/Math/TriBoxOverlap/triboxoverlap.s    math_triBoxOverlap (+ its tail func_150AB1A0)
 *
 * Each routine follows its assembly operation by operation, in the same order, so the single-precision results
 * are bit-identical (see port/hasm/math.c for the rules). The assembly's private register conventions become
 * ordinary parameters; the comments name the registers. Every structure read here is built at run time by the
 * game's C or converted by a loader (the level models' material words), so nothing is read big-endian.
 */
#include <ultra64.h>
#include "conker/collision.h"
#include "conker/math.h"
#include "conker/gfx.h"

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
/* abs.s: clears the sign bit */
static f32 abs_s(f32 x) { return bits_f(f_bits(x) & 0x7FFFFFFF); }

extern float sqrtf(float);

/* The world objects are walked with a 0xA0-byte stride. */
typedef char WorldObjectSizeCheck[sizeof(WorldObject) == 0xA0 ? 1 : -1];

#define TRI_EPSILON bits_f(0x38D1B717) /* 0.0001f: stands in for a zero divisor */

/* ================================================================== game/Math/TriBoxFace/triboxface.s */

/* sin((i + 1) * pi / 1024) for i = 0..511, as the f32 bit patterns of the .s file. Nothing in the game reads it.
 * The .s file follows it with three unreferenced debug strings ("%s%sv %f %f %f\n", "%s%sp %f %f %f\n",
 * "n %d %d %d %d\n"), not reproduced. */
const u32 gQuarterSineTable[512] = {
    0x3B491080, 0x3BC91080, 0x3C16CC60, 0x3C491080, 0x3C7B506E, 0x3C96CA47, 0x3CAFEA3E, 0x3CC90A35,
    0x3CE22A2C, 0x3CFB4A23, 0x3D0A3401, 0x3D16C2F0, 0x3D2351DF, 0x3D2FDFC2, 0x3D3C6DA4, 0x3D48FB87,
    0x3D55885D, 0x3D621427, 0x3D6E9FF1, 0x3D7B2BBB, 0x3D83DB3C, 0x3D8A2014, 0x3D9064ED, 0x3D96A93F,
    0x3D9CED0B, 0x3DA33051, 0x3DA97397, 0x3DAFB656, 0x3DB5F916, 0x3DBC3AC9, 0x3DC27BF6, 0x3DC8BD23,
    0x3DCEFDCA, 0x3DD53DEA, 0x3DDB7CFE, 0x3DE1BC12, 0x3DE7FAA0, 0x3DEE38A8, 0x3DF475A3, 0x3DFAB29E,
    0x3E007747, 0x3E0394FB, 0x3E06B26C, 0x3E09CF9A, 0x3E0CEC42, 0x3E1008A7, 0x3E1324C8, 0x3E164064,
    0x3E195BFF, 0x3E1C76D1, 0x3E1F9160, 0x3E22ABAC, 0x3E25C572, 0x3E28DEF4, 0x3E2BF7F0, 0x3E2F10AA,
    0x3E3228DD, 0x3E354089, 0x3E3857F3, 0x3E3B6ED6, 0x3E3E8534, 0x3E419B4E, 0x3E44B09F, 0x3E47C5AC,
    0x3E4ADA34, 0x3E4DEE78, 0x3E5101F3, 0x3E5414E8, 0x3E57279A, 0x3E5A3982, 0x3E5D4B27, 0x3E605C03,
    0x3E636C9C, 0x3E667C6C, 0x3E698BB5, 0x3E6C9A78, 0x3E6FA8B5, 0x3E72B66B, 0x3E75C359, 0x3E78CFC0,
    0x3E7BDBA1, 0x3E7EE6FB, 0x3E80F8C6, 0x3E827DCC, 0x3E84026D, 0x3E8586CB, 0x3E870AE5, 0x3E888E9B,
    0x3E8A11ED, 0x3E8B94FB, 0x3E8D17C6, 0x3E8E9A2C, 0x3E901C2E, 0x3E919DED, 0x3E931F25, 0x3E94A03C,
    0x3E9620CD, 0x3E97A11B, 0x3E992104, 0x3E9AA088, 0x3E9C1FA7, 0x3E9D9E84, 0x3E9F1CDA, 0x3EA09AED,
    0x3EA2187A, 0x3EA395C4, 0x3EA512A9, 0x3EA68F08, 0x3EA80B24, 0x3EA986BA, 0x3EAB020C, 0x3EAC7CD9,
    0x3EADF740, 0x3EAF7143, 0x3EB0EAC0, 0x3EB263FA, 0x3EB3DCAD, 0x3EB554FC, 0x3EB6CCC4, 0x3EB84428,
    0x3EB9BB28, 0x3EBB31A1, 0x3EBCA7B5, 0x3EBE1D43, 0x3EBF926C, 0x3EC10710, 0x3EC27B4E, 0x3EC3EF07,
    0x3EC5625A, 0x3EC6D528, 0x3EC8476F, 0x3EC9B952, 0x3ECB2AAE, 0x3ECC9B84, 0x3ECE0BF6, 0x3ECF7BC0,
    0x3ED0EB25, 0x3ED25A04, 0x3ED3C85C, 0x3ED53650, 0x3ED6A39C, 0x3ED81062, 0x3ED97CC4, 0x3EDAE87D,
    0x3EDC53B1, 0x3EDDBE7F, 0x3EDF28A6, 0x3EE09247, 0x3EE1FB61, 0x3EE363F5, 0x3EE4CC03, 0x3EE6336A,
    0x3EE79A6B, 0x3EE900C5, 0x3EEA6677, 0x3EEBCBC5, 0x3EED306A, 0x3EEE948A, 0x3EEFF801, 0x3EF15AF3,
    0x3EF2BD3C, 0x3EF41F00, 0x3EF5803D, 0x3EF6E0D2, 0x3EF840C0, 0x3EF9A027, 0x3EFAFF09, 0x3EFC5D20,
    0x3EFDBAB2, 0x3EFF17BE, 0x3F003A00, 0x3F00E7DE, 0x3F019579, 0x3F0242AF, 0x3F02EFA2, 0x3F039C41,
    0x3F04488C, 0x3F04F484, 0x3F05A027, 0x3F064B88, 0x3F06F683, 0x3F07A13C, 0x3F084B90, 0x3F08F5A1,
    0x3F099F4D, 0x3F0A48B6, 0x3F0AF1BB, 0x3F0B9A6B, 0x3F0C42C8, 0x3F0CEAD1, 0x3F0D9286, 0x3F0E39D6,
    0x3F0EE0E3, 0x3F0F878B, 0x3F102DCF, 0x3F10D3D0, 0x3F11796C, 0x3F121EB4, 0x3F12C398, 0x3F136827,
    0x3F140C63, 0x3F14B03A, 0x3F1553BD, 0x3F15F6DC, 0x3F1699A6, 0x3F173C0C, 0x3F17DE0D, 0x3F187FBB,
    0x3F192114, 0x3F19C1F8, 0x3F1A6299, 0x3F1B02C5, 0x3F1BA29C, 0x3F1C420F, 0x3F1CE11E, 0x3F1D7FD8,
    0x3F1E1E1D, 0x3F1EBC0E, 0x3F1F599B, 0x3F1FF6D3, 0x3F209396, 0x3F212FF5, 0x3F21CBFF, 0x3F226794,
    0x3F2302D6, 0x3F239DA1, 0x3F243819, 0x3F24D22D, 0x3F256BCA, 0x3F260503, 0x3F269DE9, 0x3F273659,
    0x3F27CE64, 0x3F28660A, 0x3F28FD3B, 0x3F299418, 0x3F2A2A80, 0x3F2AC083, 0x3F2B5621, 0x3F2BEB4A,
    0x3F2C800F, 0x3F2D146E, 0x3F2DA858, 0x3F2E3BDE, 0x3F2ECEFF, 0x3F2F61AA, 0x3F2FF3E0, 0x3F3085C2,
    0x3F31171E, 0x3F31A815, 0x3F3238A8, 0x3F32C8C5, 0x3F33587D, 0x3F33E7C0, 0x3F34768E, 0x3F3504F7,
    0x3F3592EA, 0x3F362068, 0x3F36AD82, 0x3F373A26, 0x3F37C654, 0x3F38521E, 0x3F38DD61, 0x3F396840,
    0x3F39F2AA, 0x3F3A7C9E, 0x3F3B062D, 0x3F3B8F36, 0x3F3C17DB, 0x3F3CA00A, 0x3F3D27B3, 0x3F3DAEF7,
    0x3F3E35C6, 0x3F3EBC1F, 0x3F3F4203, 0x3F3FC760, 0x3F404C59, 0x3F40D0DD, 0x3F4154DA, 0x3F41D873,
    0x3F425B85, 0x3F42DE22, 0x3F43604A, 0x3F43E1FC, 0x3F446339, 0x3F44E3EF, 0x3F456441, 0x3F45E3FC,
    0x3F466352, 0x3F46E222, 0x3F47607C, 0x3F47DE61, 0x3F485BD1, 0x3F48D8BA, 0x3F49551D, 0x3F49D10B,
    0x3F4A4C83, 0x3F4AC786, 0x3F4B41F2, 0x3F4BBBF9, 0x3F4C357A, 0x3F4CAE75, 0x3F4D26FA, 0x3F4D9F0A,
    0x3F4E1683, 0x3F4E8D97, 0x3F4F0414, 0x3F4F7A1C, 0x3F4FEFAE, 0x3F5064AA, 0x3F50D930, 0x3F514D40,
    0x3F51C0CA, 0x3F5233BE, 0x3F52A64C, 0x3F531844, 0x3F5389C6, 0x3F53FAC2, 0x3F546B38, 0x3F54DB38,
    0x3F554AA1, 0x3F55B995, 0x3F562802, 0x3F5695EA, 0x3F57034B, 0x3F577026, 0x3F57DC7B, 0x3F58485A,
    0x3F58B3A2, 0x3F591E64, 0x3F5988B1, 0x3F59F267, 0x3F5A5BA7, 0x3F5AC450, 0x3F5B2C73, 0x3F5B9421,
    0x3F5BFB37, 0x3F5C61C8, 0x3F5CC7D2, 0x3F5D2D56, 0x3F5D9253, 0x3F5DF6BA, 0x3F5E5AAB, 0x3F5EBE06,
    0x3F5F20DA, 0x3F5F8327, 0x3F5FE4EF, 0x3F604620, 0x3F60A6CA, 0x3F6106EE, 0x3F61668C, 0x3F61C593,
    0x3F622414, 0x3F62820E, 0x3F62DF72, 0x3F633C60, 0x3F6398A6, 0x3F63F477, 0x3F644FB1, 0x3F64AA54,
    0x3F650471, 0x3F655E07, 0x3F65B717, 0x3F660F80, 0x3F666773, 0x3F66BECF, 0x3F671594, 0x3F676BD3,
    0x3F67C18B, 0x3F6816AD, 0x3F686B38, 0x3F68BF3C, 0x3F6912A9, 0x3F696590, 0x3F69B7E1, 0x3F6A09AB,
    0x3F6A5ADE, 0x3F6AAB7A, 0x3F6AFB8F, 0x3F6B4B0E, 0x3F6B99F6, 0x3F6BE857, 0x3F6C3622, 0x3F6C8366,
    0x3F6CD003, 0x3F6D1C19, 0x3F6D67A9, 0x3F6DB292, 0x3F6DFCF4, 0x3F6E46BF, 0x3F6E8FF3, 0x3F6ED8A1,
    0x3F6F20B8, 0x3F6F6838, 0x3F6FAF21, 0x3F6FF573, 0x3F703B3F, 0x3F708063, 0x3F70C500, 0x3F710907,
    0x3F714C77, 0x3F718F60, 0x3F71D1A2, 0x3F72134D, 0x3F725471, 0x3F7294FF, 0x3F72D4E5, 0x3F731444,
    0x3F73530D, 0x3F73913F, 0x3F73CED9, 0x3F740BDD, 0x3F744849, 0x3F74841F, 0x3F74BF5D, 0x3F74FA05,
    0x3F753416, 0x3F756D8F, 0x3F75A672, 0x3F75DECE, 0x3F761672, 0x3F764D90, 0x3F768416, 0x3F76BA06,
    0x3F76EF5F, 0x3F772410, 0x3F77583A, 0x3F778BCE, 0x3F77BEBA, 0x3F77F10F, 0x3F7822CD, 0x3F7853F4,
    0x3F788484, 0x3F78B47C, 0x3F78E3DE, 0x3F791299, 0x3F7940BC, 0x3F796E48, 0x3F799B3D, 0x3F79C79B,
    0x3F79F362, 0x3F7A1E82, 0x3F7A490A, 0x3F7A72FC, 0x3F7A9C56, 0x3F7AC519, 0x3F7AED35, 0x3F7B14BA,
    0x3F7B3BA7, 0x3F7B61FE, 0x3F7B87AD, 0x3F7BACC5, 0x3F7BD146, 0x3F7BF530, 0x3F7C1872, 0x3F7C3B2E,
    0x3F7C5D42, 0x3F7C7EAE, 0x3F7C9F84, 0x3F7CBFC2, 0x3F7CDF6A, 0x3F7CFE7A, 0x3F7D1CE3, 0x3F7D3AB4,
    0x3F7D57DE, 0x3F7D7471, 0x3F7D906D, 0x3F7DABD2, 0x3F7DC68F, 0x3F7DE0B5, 0x3F7DFA33, 0x3F7E132B,
    0x3F7E2B6B, 0x3F7E4324, 0x3F7E5A36, 0x3F7E70B0, 0x3F7E8683, 0x3F7E9BD0, 0x3F7EB064, 0x3F7EC472,
    0x3F7ED7D8, 0x3F7EEA96, 0x3F7EFCCE, 0x3F7F0E5E, 0x3F7F1F47, 0x3F7F2F98, 0x3F7F3F53, 0x3F7F4E66,
    0x3F7F5CE2, 0x3F7F6AC6, 0x3F7F7803, 0x3F7F84A9, 0x3F7F90B8, 0x3F7F9C20, 0x3F7FA6DF, 0x3F7FB107,
    0x3F7FBA99, 0x3F7FC393, 0x3F7FCBE6, 0x3F7FD391, 0x3F7FDAB6, 0x3F7FE122, 0x3F7FE708, 0x3F7FEC46,
    0x3F7FF0DC, 0x3F7FF4ED, 0x3F7FF844, 0x3F7FFB16, 0x3F7FFD3F, 0x3F7FFEC1, 0x3F7FFFAC, 0x3F800000,
};

/* math_triBoxFacePlane: the outcode of the point ($f3, $f4, $f5) against the faces of the box of half sizes
 * ($f0, $f1, $f2): 1 x > hx, 2 x < -hx, 4 y > hy, 8 y < -hy, 0x10 z > hz, 0x20 z < -hz. */
static s32 math_triBoxFacePlane(f32 x, f32 y, f32 z, const f32 *h) {
    s32 v0 = 0;
    if (x > h[0]) v0 |= 1; /* c.ule.s + bc1fl */
    if (x < -h[0]) v0 |= 2;
    if (y > h[1]) v0 |= 4;
    if (y < -h[1]) v0 |= 8;
    if (z > h[2]) v0 |= 0x10;
    if (z < -h[2]) v0 |= 0x20;
    return v0;
}

/* ================================================================== game/Math/TriBoxBevel/triboxbevel.s */

/* math_triBoxBevel2D: the outcode of the point ($f3..$f5) against the box's twelve edge bevel planes. */
static s32 math_triBoxBevel2D(f32 x, f32 y, f32 z, const f32 *h) {
    s32 v0 = 0;
    f32 f6, f7, f8;
    f6 = h[0] + h[1];
    f7 = x + y;
    f8 = x - y;
    if (f7 > f6) v0 |= 1;
    f7 = -f7;
    if (f8 > f6) v0 |= 2;
    f8 = -f8;
    if (f7 > f6) v0 |= 8;
    if (f8 > f6) v0 |= 4;
    f6 = h[0] + h[2];
    f7 = x + z;
    f8 = x - z;
    if (f7 > f6) v0 |= 0x10;
    f7 = -f7;
    if (f8 > f6) v0 |= 0x20;
    f8 = -f8;
    if (f7 > f6) v0 |= 0x80;
    if (f8 > f6) v0 |= 0x40;
    f6 = h[1] + h[2];
    f7 = y + z;
    f8 = y - z;
    if (f7 > f6) v0 |= 0x100;
    f7 = -f7;
    if (f8 > f6) v0 |= 0x200;
    f8 = -f8;
    if (f7 > f6) v0 |= 0x800;
    if (f8 > f6) v0 |= 0x400;
    return v0;
}

/* math_triBoxBevel3D: the outcode of the point ($f3..$f5) against the box's eight corner bevel planes. */
static s32 math_triBoxBevel3D(f32 x, f32 y, f32 z, const f32 *h) {
    s32 v0;
    f32 f6, f7, f8, f9, f10;
    f6 = h[0] + h[1];
    v0 = 0;
    f7 = x + y;
    f6 = f6 + h[2];
    f8 = f7 + z;
    f9 = f7 - z;
    if (f8 > f6) v0 |= 1;
    f7 = x - y;
    if (f9 > f6) v0 |= 2;
    f10 = f7 + z;
    f7 = f7 - z;
    if (f10 > f6) v0 |= 4;
    if (f7 > f6) v0 |= 8;
    f8 = -f8;
    f9 = -f9;
    f10 = -f10;
    f7 = -f7;
    if (f8 > f6) v0 |= 0x80;
    if (f9 > f6) v0 |= 0x40;
    if (f10 > f6) v0 |= 0x20;
    if (f7 > f6) v0 |= 0x10;
    return v0;
}

/* math_triBoxCheckPoint: the point b + (a - b) * t (a in $f6..$f8, b in $f9..$f11, t in $f12): its face outcode
 * masked with $a0 (the face it was put on is masked out). */
static s32 math_triBoxCheckPoint(const f32 *a, const f32 *b, f32 t, s32 mask, const f32 *h) {
    f32 x, y, z;
    x = a[0] - b[0];
    y = a[1] - b[1];
    x = x * t;
    z = a[2] - b[2];
    y = y * t;
    x = x + b[0];
    z = z * t;
    y = y + b[1];
    z = z + b[2];
    return math_triBoxFacePlane(x, y, z, h) & mask;
}

/* math_triBoxCheckLine: the edge from a ($f6..$f8) to b ($f9..$f11), whose ends' outcodes or-ed are in $v1, meets
 * the box when the point where it crosses one of the faces that the outcodes name lies on the box: 0 then, else 1. */
static s32 math_triBoxCheckLine(const f32 *a, const f32 *b, s32 codes, const f32 *h) {
    f32 one = 1.0f, inv, t;
    if (codes & 3) {
        inv = a[0] - b[0];
        inv = one / inv;
        if (codes & 1) {
            t = h[0] - b[0];
            t = t * inv;
            if (math_triBoxCheckPoint(a, b, t, 0x3E, h) == 0) return 0;
        }
        if (codes & 2) { /* .L150AA6B8 */
            t = h[0] + b[0];
            t = -t;
            t = t * inv;
            if (math_triBoxCheckPoint(a, b, t, 0x3D, h) == 0) return 0;
        }
    }
    if (codes & 0xC) { /* .L150AA6D0 */
        inv = a[1] - b[1];
        inv = one / inv;
        if (codes & 4) {
            t = h[1] - b[1];
            t = t * inv;
            if (math_triBoxCheckPoint(a, b, t, 0x3B, h) == 0) return 0;
        }
        if (codes & 8) { /* .L150AA704 */
            t = h[1] + b[1];
            t = -t;
            t = t * inv;
            if (math_triBoxCheckPoint(a, b, t, 0x37, h) == 0) return 0;
        }
    }
    if (codes & 0x30) { /* .L150AA71C */
        inv = a[2] - b[2];
        inv = one / inv;
        if (codes & 0x10) {
            t = h[2] - b[2];
            t = t * inv;
            if (math_triBoxCheckPoint(a, b, t, 0x2F, h) == 0) return 0;
        }
        if (codes & 0x20) { /* .L150AA750 */
            t = h[2] + b[2];
            t = -t;
            t = t * inv;
            if (math_triBoxCheckPoint(a, b, t, 0x1F, h) == 0) return 0;
        }
    }
    return 1; /* .L150AA76C */
}

/* math_triBoxSign3: for the edge from a ($f6..$f8) to b ($f9..$f11), the signs of the three components of
 * (a - b) x (a - p), p the point ($f3..$f5): bit 2 x, bit 1 y, bit 0 z set when negative. A component smaller
 * than thresh ($f12) in size clears its bit from *mask ($t8), shared by the three edges. */
static s32 math_triBoxSign3(f32 px, f32 py, f32 pz, const f32 *a, const f32 *b, f32 thresh, s32 *mask) {
    f32 f6, f7, f8, f9, f10, f11, f13, f14, f15;
    s32 v0;
    f10 = a[1] - b[1];
    f11 = a[2] - b[2];
    f7 = a[1] - py;
    f8 = a[2] - pz;
    f13 = f10 * f8;
    f9 = a[0] - b[0];
    f15 = f11 * f7;
    f6 = a[0] - px;
    f13 = f13 - f15;
    f14 = f9 * f8;
    v0 = (f13 < 0.0f) ? 4 : 0;
    f15 = f11 * f6;
    f14 = f15 - f14;
    f15 = f9 * f7;
    if (f14 < 0.0f) v0 |= 2;
    f8 = f10 * f6;
    f15 = f15 - f8;
    if (f15 < 0.0f) v0 |= 1;
    if (abs_s(f13) < thresh) *mask &= 3;
    if (abs_s(f14) < thresh) *mask &= 5;
    if (abs_s(f15) < thresh) *mask &= 6;
    return v0;
}

/* ================================================================== game/Math/TriBoxPointInTri/triboxpointintri.s */

#define POINT_IN_TRI_MARGIN bits_f(0x3BA3D70A) /* D_8009F6E0: 0.005f */

/* the bounds of one axis of the triangle, widened by the margin: the point outside them is outside */
static s32 triBoxPointOutsideAxis(f32 p, f32 a, f32 b, f32 c) {
    f32 lo = a, hi = a;
    if (b < a) lo = b; /* c.olt.s + bc1tl */
    else hi = b;
    if (c < lo) lo = c;
    else if (c > hi) hi = c; /* c.ule.s + bc1fl */
    lo = lo - POINT_IN_TRI_MARGIN;
    hi = hi + POINT_IN_TRI_MARGIN;
    if (p > hi) return 1; /* c.ule.s + bc1f */
    if (p < lo) return 1;
    return 0;
}

/* math_triBoxPointInTri: 0 when the point ($f3..$f5) lies in the triangle t ($f23..$f31), else 1. */
static s32 math_triBoxPointInTri(f32 px, f32 py, f32 pz, const f32 *t) {
    s32 mask, s0, s1, s2;
    f32 thresh = 1.0f; /* $f12 */
    if (triBoxPointOutsideAxis(px, t[0], t[3], t[6])) return 1;
    if (triBoxPointOutsideAxis(py, t[1], t[4], t[7])) return 1;
    if (triBoxPointOutsideAxis(pz, t[2], t[5], t[8])) return 1;
    mask = 7; /* $t8 */
    s0 = math_triBoxSign3(px, py, pz, &t[0], &t[3], thresh, &mask);
    s1 = math_triBoxSign3(px, py, pz, &t[3], &t[6], thresh, &mask);
    s2 = math_triBoxSign3(px, py, pz, &t[6], &t[0], thresh, &mask);
    s0 &= mask;
    s1 &= mask;
    if (s0 != s1) return 1;
    s2 &= mask;
    if (s1 != s2) return 1;
    return 0;
}

/* ================================================================== game/Math/TriCube/tricube.s */

/* math_storeTriPlane: the plane of the triangle t ($f23..$f31): the normal (v0 - v1) x (v0 - v2) and its dot
 * product with v0, into gTriPlaneNormalX..gTriPlaneDist and plane[0..3] ($f19..$f22). */
static void math_storeTriPlane(const f32 *t, f32 *plane) {
    f32 f3, f4, f5, f6, f7, f8, f9, f10, f19, f20, f21, f22;
    f4 = t[1] - t[4];
    f8 = t[2] - t[8];
    f7 = t[1] - t[7];
    f19 = f4 * f8;
    f5 = t[2] - t[5];
    f3 = t[0] - t[3];
    f9 = f5 * f7;
    f6 = t[0] - t[6];
    f20 = f3 * f8;
    f19 = f19 - f9;
    f9 = f5 * f6;
    f21 = f3 * f7;
    f20 = f9 - f20;
    f9 = f4 * f6;
    f10 = f20 * t[1];
    f21 = f21 - f9;
    f9 = f19 * t[0];
    f22 = f9 + f10;
    f10 = f21 * t[2];
    f22 = f22 + f10;
    gTriPlaneNormalX = f19;
    gTriPlaneNormalY = f20;
    gTriPlaneNormalZ = f21;
    gTriPlaneDist = f22;
    plane[0] = f19;
    plane[1] = f20;
    plane[2] = f21;
    plane[3] = f22;
}

/* One of the four tests of a box diagonal against the triangle's plane (0x150AAC5C..0x150AAD70): the point where
 * the diagonal (sx, sy * ratioY, sz * ratioZ) meets the plane, when it lies within the box's half width, is tested
 * against the triangle. 1 when that point lies in the triangle. */
static s32 triCubeDiagonalHits(f32 f3, const f32 *plane, f32 f16, f32 f17, s32 negY, s32 negZ, const f32 *h, const f32 *t) {
    f32 f4, f5;
    if (f3 == 0.0f) f3 = TRI_EPSILON; /* c.eq.s + bc1tl */
    f3 = plane[3] / f3;
    if (abs_s(f3) > h[0]) return 0; /* c.ule.s + bc1f */
    f4 = f3 * f16;
    if (negY) f4 = -f4;
    f5 = f3 * f17;
    if (negZ) f5 = -f5;
    return math_triBoxPointInTri(f3, f4, f5, t) == 0;
}

/* math_triCubeOverlap: tests the triangle ($f23..$f31: v0, v1, v2) against the box centred on the origin with half
 * sizes ($f0, $f1, $f2): 0 when they overlap, 1 when they are apart. Before every return of 0 the triangle's plane
 * is stored in gTriPlaneNormalX..gTriPlaneDist (math_storeTriPlane); the 1 returns do not store it. The box's
 * height and depth ratios are gTestBoxHeightRatio and gTestBoxDepthRatio. The assembly also leaves the plane, made
 * to face +z, in $f19..$f22 (with $f20/$f21 reloaded from $a0/$a1); its callers read only $v0 and the globals.
 * func_150AAD84 is its shared "return 0" tail. */
s32 math_triCubeOverlap(Tri3f *tri, f32 halfX, f32 halfY, f32 halfZ) {
    const f32 *t = &tri->pts[0].x;
    f32 h[3], plane[4], f16, f17, f3;
    s32 t4, t5, t6, t1;
    h[0] = halfX;
    h[1] = halfY;
    h[2] = halfZ;
    /* a vertex in the box: they overlap */
    t4 = math_triBoxFacePlane(t[0], t[1], t[2], h);
    if (t4 == 0) {
        math_storeTriPlane(t, plane);
        return 0;
    }
    t5 = math_triBoxFacePlane(t[3], t[4], t[5], h);
    if (t5 == 0) {
        math_storeTriPlane(t, plane);
        return 0;
    }
    t6 = math_triBoxFacePlane(t[6], t[7], t[8], h);
    if (t6 == 0) {
        math_storeTriPlane(t, plane);
        return 0;
    }
    /* all three vertices outside the same face, edge or corner plane: apart */
    if (t4 & t5 & t6) return 1;
    t4 |= math_triBoxBevel2D(t[0], t[1], t[2], h) << 8;
    t5 |= math_triBoxBevel2D(t[3], t[4], t[5], h) << 8;
    t6 |= math_triBoxBevel2D(t[6], t[7], t[8], h) << 8;
    if (t4 & t5 & t6) return 1;
    t4 |= math_triBoxBevel3D(t[0], t[1], t[2], h) << 24;
    t5 |= math_triBoxBevel3D(t[3], t[4], t[5], h) << 24;
    t6 |= math_triBoxBevel3D(t[6], t[7], t[8], h) << 24;
    t1 = t4 & t5;
    if (t1 & t6) return 1;
    /* an edge through the box: they overlap */
    if (t1 == 0) {
        if (math_triBoxCheckLine(&t[0], &t[3], t4 | t5, h) == 0) {
            math_storeTriPlane(t, plane);
            return 0;
        }
    }
    if ((t4 & t6) == 0) { /* .L150AAB98 */
        if (math_triBoxCheckLine(&t[0], &t[6], t4 | t6, h) == 0) {
            math_storeTriPlane(t, plane);
            return 0;
        }
    }
    if ((t5 & t6) == 0) { /* .L150AABD8 */
        if (math_triBoxCheckLine(&t[3], &t[6], t5 | t6, h) == 0) {
            math_storeTriPlane(t, plane);
            return 0;
        }
    }
    /* .L150AAC14: a box diagonal through the triangle: they overlap */
    math_storeTriPlane(t, plane);
    if (!(plane[2] >= 0.0f)) { /* c.ult.s */
        plane[0] = -plane[0];
        plane[1] = -plane[1];
        plane[2] = -plane[2];
        plane[3] = -plane[3];
    }
    f16 = gTestBoxHeightRatio;
    f17 = gTestBoxDepthRatio; /* gTestBoxHeightRatio + 4 */
    plane[1] = plane[1] * f16;
    f3 = plane[0] + plane[1];
    plane[2] = plane[2] * f17;
    f3 = f3 + plane[2];
    if (triCubeDiagonalHits(f3, plane, f16, f17, 0, 0, h, t)) return 0;
    f3 = plane[0] + plane[1]; /* .L150AACA4 */
    f3 = f3 - plane[2];
    if (triCubeDiagonalHits(f3, plane, f16, f17, 0, 1, h, t)) return 0;
    f3 = plane[0] - plane[1]; /* .L150AACE8 */
    f3 = f3 + plane[2];
    if (triCubeDiagonalHits(f3, plane, f16, f17, 1, 0, h, t)) return 0;
    f3 = plane[0] - plane[1]; /* .L150AAD2C */
    f3 = f3 - plane[2];
    if (triCubeDiagonalHits(f3, plane, f16, f17, 1, 1, h, t)) return 0;
    return 1; /* .L150AAD70 */
}

/* ================================================================== game/Math/TriBoxOverlap/triboxoverlap.s */

/* math_triBoxOverlap: math_triCubeOverlap's test (its body is a copy of that routine's, instruction for instruction)
 * against the box set up by math_setTestBox: 0 when the triangle overlaps it, else 1. func_150AB1A0 is its shared
 * "return 0" tail. */
s32 math_triBoxOverlap(Tri3f tri) {
    return math_triCubeOverlap(&tri, gTestBoxHalfWidth, gTestBoxHalfHeight, gTestBoxHalfDepth);
}

/* ================================================================== game/Collision/RayWorld/rayworld.s */

/* The registers that collision_castRayWorld shares with its triangle test func_150AD364. */
typedef struct RayWorld {
    f32 ox, oy, oz;    /* $f23..$f25: the ray's origin */
    f32 dx, dy, dz;    /* $f20..$f22: its direction, scaled to length 65536 */
    f32 slope, icept;  /* $f26, $f27: its line in the ground plane (z = slope x + icept, or x = slope z + icept) */
    f32 best;          /* $f28: the distance of the nearest hit so far, or the limit */
    f32 hx, hy, hz;    /* $f29..$f31: the nearest hit */
    MeshTri *hitTri;   /* $s5: its triangle */
    s32 found;         /* $s0: 0 no hit, 1 a hit (func_150AD364), 2 a hit on an object's triangle */
    s32 hitIndex;      /* $s7: its triangle's index */
    u8 *gp;            /* $gp: the gCurMapTris entry of the last triangle tested */
} RayWorld;

/* func_150AD364: intersects the ray with triangle `tri` of the current map, whose vertex words are offsets from
 * vtxBase ($fp; 0 for the static world). A hit nearer than r->best becomes the nearest: 1, else 0. */
static s32 func_150AD364(RayWorld *r, s32 tri, u32 vtxBase) {
    MeshTri *mt = &gCurMapTris[tri];
    const s16 *v;
    const s16 *b;
    f32 x0, y0, z0, x1, y1, z1, x2, y2, z2;
    f32 f0, f1, f2, f12, f13, f14, f15, f16, f17, f18, f19, f20, f26, f27, dist;
    s32 lo, hi, neg;

    r->gp = (u8 *)mt;
    v = (const s16 *)((u32)mt->verts[0] + vtxBase);
    x0 = (f32)v[0];
    y0 = (f32)v[1];
    z0 = (f32)v[2];
    v = (const s16 *)((u32)mt->verts[1] + vtxBase);
    x1 = (f32)v[0];
    y1 = (f32)v[1];
    z1 = (f32)v[2];
    v = (const s16 *)((u32)mt->verts[2] + vtxBase);
    x2 = (f32)v[0];
    y2 = (f32)v[1];
    z2 = (f32)v[2];
    /* the plane: normal (f18, f19, f26), offset f27 */
    f13 = y1 - y0;
    f16 = y2 - y0;
    f17 = z2 - z0;
    f14 = z1 - z0;
    f18 = f13 * f17;
    f15 = x2 - x0;
    f1 = f14 * f16;
    f18 = f18 - f1;
    f19 = f14 * f15;
    f12 = x1 - x0;
    f1 = f12 * f17;
    f19 = f19 - f1;
    f26 = f12 * f16;
    f1 = f13 * f15;
    f26 = f26 - f1;
    f2 = f18 * x0;
    f27 = -f2;
    f2 = f19 * y0;
    f27 = f27 - f2;
    f2 = f26 * z0;
    f27 = f27 - f2;
    f1 = f18 * r->dx;
    f2 = f19 * r->dy;
    f1 = f1 + f2;
    f2 = f26 * r->dz;
    f1 = f1 + f2;
    if (f1 == 0.0f) return 0;
    f2 = f18 * r->ox;
    f2 = -f2;
    f0 = f19 * r->oy;
    f2 = f2 - f0;
    f0 = f26 * r->oz;
    f2 = f2 - f0;
    f2 = f2 - f27;
    f1 = f2 / f1;
    if (f1 < 0.0f) return 0;
    /* the point where the ray meets the plane, within the triangle's bounds widened by 1 */
    b = (const s16 *)gCurMapTriXZBounds + tri * 4; /* minx, minz, maxx, maxz */
    f2 = f1 * r->dx;
    f18 = r->ox + f2;
    f2 = f1 * r->dy;
    f19 = r->oy + f2;
    f2 = f1 * r->dz;
    f26 = r->oz + f2;
    lo = b[0] - 1;
    hi = b[2] + 1;
    if ((f32)lo > f18) return 0; /* c.ule.s + bc1f */
    if ((f32)hi < f18) return 0;
    lo = b[1] - 1;
    hi = b[3] + 1;
    if ((f32)lo > f26) return 0;
    if ((f32)hi < f26) return 0;
    b = (const s16 *)gCurMapTriYBounds + tri * 2; /* min, max */
    lo = b[0] - 1;
    hi = b[1] + 1;
    if ((f32)lo > f19) return 0;
    if ((f32)hi < f19) return 0;
    f1 = f18 - r->ox;
    f27 = f1 * f1;
    f1 = f19 - r->oy;
    f1 = f1 * f1;
    f27 = f27 + f1;
    f1 = f26 - r->oz;
    f1 = f1 * f1;
    f27 = f27 + f1;
    dist = sqrtf(f27);
    if (dist >= r->best) return 0; /* c.ult.s + bc1f */
    /* in the triangle: the edge products in the plane where the normal (of the point and edge 0) is largest */
    f12 = x1 - x0;
    f13 = y1 - y0;
    f14 = z1 - z0;
    f15 = f18 - x0;
    f16 = f19 - y0;
    f17 = f26 - z0;
    f1 = f13 * f17;
    f27 = f14 * f16;
    f1 = f1 - f27;
    f2 = f14 * f15;
    f27 = f12 * f17;
    f2 = f2 - f27;
    f20 = f12 * f16;
    f27 = f13 * f15;
    f20 = f20 - f27;
    if (!(abs_s(f1) > abs_s(f2))) {
        f14 = z2 - z1;
        if (abs_s(f20) > abs_s(f2)) goto xy; /* .L150AD6A8 */
        /* y largest: the edges in x and z */
        f15 = f18 - x1;
        f12 = x2 - x1;
        f17 = f26 - z1;
        f1 = f14 * f15;
        f27 = f12 * f17;
        f1 = f1 - f27;
        f14 = z0 - z2;
        f15 = f18 - x2;
        f12 = x0 - x2;
        f17 = f26 - z2;
        f20 = f14 * f15;
        f27 = f12 * f17;
        f20 = f20 - f27;
        goto signs;
    } else { /* .L150AD658 */
        f13 = y2 - y1;
        if (abs_s(f20) > abs_s(f1)) goto xy;
        /* x largest: the edges in y and z */
        f17 = f26 - z1;
        f14 = z2 - z1;
        f16 = f19 - y1;
        f2 = f13 * f17;
        f27 = f14 * f16;
        f2 = f2 - f27;
        f13 = y0 - y2;
        f17 = f26 - z2;
        f14 = z0 - z2;
        f16 = f19 - y2;
        f20 = f13 * f17;
        f27 = f14 * f16;
        f20 = f20 - f27;
        goto signs;
    }
xy: /* .L150AD6A8: z largest: the edges in x and y */
    f13 = y2 - y1;
    f15 = f18 - x1;
    f12 = x2 - x1;
    f16 = f19 - y1;
    f1 = f12 * f16;
    f27 = f13 * f15;
    f1 = f1 - f27;
    f13 = y0 - y2;
    f15 = f18 - x2;
    f12 = x0 - x2;
    f16 = f19 - y2;
    f2 = f12 * f16;
    f27 = f13 * f15;
    f2 = f2 - f27;
signs: /* func_150AD6E8: all three of one sign */
    neg = 0;
    if (!(f1 >= 0.0f)) neg++; /* c.ult.s */
    if (!(f2 >= 0.0f)) neg++;
    if (!(f20 >= 0.0f)) neg++;
    if (neg != 0 && neg != 3) return 0;
    r->hx = f18;
    r->hy = f19;
    r->hz = f26;
    r->best = dist;
    r->hitTri = mt;
    r->found = 1;
    r->hitIndex = tri;
    return 1;
}

/* The bounding-rectangle test of the triangle loops (0x150ACC24..0x150ACCEC, 0x150AD0C8..0x150AD18C): the side of
 * the ray's line each corner of the triangle's x/z bounds lies on ($t4 counts those not below it, $t5 the corners
 * tried). ind/dep point at the bounds' minimum of the line's free and dependent axes (the maximum is 2 further).
 * 1 when the corners are not all on one side, so the triangle is tested. */
static s32 rayWorld_crossesBounds(const RayWorld *r, const s16 *ind, const s16 *dep) {
    f32 f1, f2, f3, f4, f5;
    s32 t4 = 0, t5 = 0;
    f3 = (f32)ind[0];
    f4 = (f32)dep[0];
    f5 = r->slope * f3;
    f2 = r->icept - f4;
    f2 = f2 + f5;
    if (f2 >= 0.0f) t4++; /* c.ult.s + bc1fl */
    t5++;
    f4 = (f32)dep[2];
    f2 = f5 + r->icept;
    f2 = f2 - f4;
    if (f2 >= 0.0f) t4++;
    t5++;
    if (t4 != 0 && t4 != t5) goto done;
    f3 = (f32)ind[2]; /* .L150ACCA4 */
    f1 = r->icept - f4;
    f5 = r->slope * f3;
    f2 = f5 + f1;
    if (f2 >= 0.0f) t4++;
    t5++;
    if (t4 != 0 && t4 != t5) goto done;
    f4 = (f32)dep[0]; /* .L150ACCD4 */
    f2 = f5 + r->icept;
    f2 = f2 - f4;
    if (f2 >= 0.0f) t4++;
done: /* .L150ACCEC */
    return t4 != 0 && t4 != 4;
}

/* (px, pz) in the zone node's square (the tests of func_150ACB50 and .L150ACE4C) */
static s32 rayWorld_zoneContains(const ZoneNode *n, f32 px, f32 pz) {
    f32 cx = (f32)n->x, cz = (f32)n->z, half = (f32)n->halfSize, e;
    e = cx - half;
    if (e > px) return 0; /* c.ule.s + bc1f */
    e = cx + half;
    if (px > e) return 0;
    e = cz - half;
    if (e > pz) return 0;
    e = cz + half;
    return pz <= e; /* c.ole.s + bc1t */
}

/* func_150ACB50 (skip NULL) and .L150ACE4C: the leaf of the zone tree under n that holds (px, pz), passing over
 * the node `skip`; NULL if none. */
static ZoneNode *rayWorld_findLeaf(ZoneNode *n, const ZoneNode *skip, f32 px, f32 pz) {
    for (;;) {
        if (n != skip && rayWorld_zoneContains(n, px, pz)) {
            if (n->child == 0) return n;
            n = (ZoneNode *)((u8 *)n + n->child);
        } else {
            if (n->next == 0) return NULL;
            n = (ZoneNode *)((u8 *)n + n->next);
        }
    }
}

/* collision_castRayWorld: the nearest hit of the ray from (x, y, z) along (dx, dy, dz) on the static world (map 0),
 * walking the zone tree's leaves along the ray from the one under the origin, then on the triangles of the world
 * objects whose bounding sphere the ray's line crosses (map 2, which stays current). maxDist, when not 0, limits
 * the distance (and the walk). 1 on a hit, with the outputs that are not NULL filled in; 0 for none. */
s32 collision_castRayWorld(f32 x, f32 y, f32 z, f32 dx, f32 dy, f32 dz, void *outTriVerts, CollisionTri *outTri, f32 *hitX,
                  f32 *hitY, f32 *hitZ, f32 *outDist, s32 *outObject, s32 *outSurface, f32 maxDist) {
    RayWorld r;
    ZoneNode *leaf;             /* $s4 */
    const s16 *ind, *dep;       /* $a2, $a3 */
    const u8 *stream;           /* $t1 */
    s32 index, prev;            /* $t2, $t3 */
    s32 dxPos, dzNeg, alongX;   /* $s1, $s2, $s3 */
    s32 object;                 /* $s6 */
    u8 *gp;
    f32 f1, f2, f3, f4, f5, f6, f7, f8, f9;
    s32 i;

    r.ox = x;
    r.oy = y;
    r.oz = z;
    collision_selectMap(0);
    if (f_bits(dx) == 0 && dy == 0.0f && dz == 0.0f) return 0; /* bnez $a3: the raw word of dx */
    f1 = dx * dx;
    r.found = 0;
    f2 = dy * dy;
    f1 = f1 + f2;
    f2 = dz * dz;
    f1 = f1 + f2;
    f2 = 65536.0f;
    f1 = sqrtf(f1);
    f1 = f2 / f1;
    r.dx = dx * f1;
    object = -1;
    r.dy = dy * f1;
    r.dz = dz * f1;
    dxPos = r.dx >= 0.0f; /* c.ult.s */
    dzNeg = !(r.dz >= 0.0f);
    r.hitTri = NULL;
    r.hitIndex = 0;
    r.gp = NULL;
    r.hx = r.hy = r.hz = 0.0f;
    /* the ray's line in the ground plane, along its larger axis */
    f1 = r.ox + r.dx;
    f2 = r.oz + r.dz;
    if (abs_s(r.dx) <= abs_s(r.dz)) { /* .L150ACB04: x = slope z + icept */
        alongX = 0;
        f2 = f2 - r.oz;
        f1 = f1 - r.ox;
        if (f2 == 0.0f) f2 = TRI_EPSILON;
        r.slope = f1 / f2;
        r.icept = r.slope * r.oz;
        r.icept = r.ox - r.icept;
    } else { /* z = slope x + icept */
        alongX = 1;
        f2 = f2 - r.oz;
        f1 = f1 - r.ox;
        if (f1 == 0.0f) f1 = TRI_EPSILON;
        r.slope = f2 / f1;
        r.icept = r.slope * r.ox;
        r.icept = r.oz - r.icept;
    }
    /* func_150ACB28 */
    r.best = maxDist;
    if (r.best == 0.0f) {
        f1 = 65536.0f;
        r.best = f1 * f1;
        r.best = r.best * f1;
    }

    /* the static world: the leaves along the ray */
    leaf = rayWorld_findLeaf((ZoneNode *)gMapQuadTrees[0], NULL, r.ox, r.oz); /* func_150ACB50 */
    prev = 0; /* $t3 is not set before the first leaf, whose list starts with a full index */
    while (leaf != NULL) { /* func_150ACBD8 */
        stream = (const u8 *)leaf + 0xE;
        ind = (const s16 *)gCurMapTriXZBounds + (alongX ? 0 : 1);
        dep = (const s16 *)gCurMapTriXZBounds + (alongX ? 1 : 0);
        for (;;) { /* func_150ACBF8: the leaf's triangles, as index steps */
            index = *stream++;
            if (index == 0) break;
            if (index & 0x80) {
                index = (index & 0x7F) << 8;
                index = index + *stream++;
            } else {
                index = index + prev;
            }
            prev = index;
            if (rayWorld_crossesBounds(&r, ind + index * 4, dep + index * 4)) func_150AD364(&r, index, 0);
        }
        if (r.found != 0) break; /* .L150ACD0C */
        /* the point where the ray leaves the leaf, 10 beyond its side */
        f5 = (f32)leaf->x;
        f6 = (f32)leaf->z;
        f7 = (f32)leaf->halfSize;
        f8 = 10.0f;
        if (r.dx == 0.0f) {
            f3 = r.ox;
            prev = 0;
            if (dzNeg) {
                f4 = f6 - f7;
                f4 = f4 - f8;
            } else { /* .L150ACD60 */
                f4 = f6 + f7;
                f4 = f4 + f8;
            }
        } else if (r.dz == 0.0f) { /* .L150ACD6C */
            f4 = r.oz;
            prev = 1;
            if (dxPos) {
                f3 = f5 + f7;
                f3 = f3 + f8;
            } else { /* .L150ACD8C */
                f3 = f5 - f7;
                f3 = f3 - f8;
            }
        } else { /* .L150ACD98 */
            f3 = dxPos ? f5 + f7 : f5 - f7;
            f9 = f3 - r.ox;
            f9 = f9 / r.dx;
            f4 = f9 * r.dz;
            f4 = f4 + r.oz;
            f1 = f6 - f7;
            if (!(f4 < f1) && (f1 = f6 + f7, f4 <= f1)) {
                prev = 1; /* leaves through its x side */
            } else { /* .L150ACDD0: through its z side */
                prev = 0;
                f4 = dzNeg ? f6 - f7 : f6 + f7;
                f9 = f4 - r.oz;
                f9 = f9 / r.dz;
                f3 = f9 * r.dx;
                f3 = f3 + r.ox;
            }
            f3 = dxPos ? f3 + f8 : f3 - f8; /* .L150ACDF0 */
            f4 = dzNeg ? f4 - f8 : f4 + f8; /* .L150ACDFC */
        }
        /* func_150ACE08: stop beyond the limit, else on to the leaf holding that point */
        if (maxDist != 0.0f) {
            f2 = r.ox - f3;
            f2 = f2 * f2;
            f9 = r.oz - f4;
            f9 = f9 * f9;
            f2 = f2 + f9;
            f2 = sqrtf(f2);
            if (!(f2 < maxDist)) break;
        }
        leaf = rayWorld_findLeaf((ZoneNode *)gMapQuadTrees[0], leaf, f3, f4); /* .L150ACE4C, func_150ACEC4 */
    }

    /* .L150ACECC: the world objects */
    collision_selectMap(2);
    {
        WorldObject *obj = db_Object_array;
        WorldObject *end = (WorldObject *)((u8 *)db_Object_array + gWorldObjectCount * 0xA0);
        u16 *list = gSurfSetA;
        s32 count = 0, objIndex = 0;
        f32 a4, bx, by, bz, f10;
        if (obj != end) {
            /* the ray's line against each object's bounding sphere: a t^2 + b t + c */
            a4 = r.dx * r.dx;
            f1 = r.dy * r.dy;
            a4 = a4 + f1;
            f1 = r.dz * r.dz;
            a4 = a4 + f1;
            a4 = a4 * 4.0f;
            bx = 2.0f * r.dx;
            by = 2.0f * r.dy;
            bz = 2.0f * r.dz;
            do { /* .L150ACF4C */
                s32 rad, radY;
                if (obj->inactive != 0) goto nextObject;
                if ((obj->object_status & 0x60) == 0x20) goto nextObject;
                f1 = (f32)obj->x;
                f2 = (f32)obj->y;
                f3 = (f32)obj->z;
                f1 = r.ox - f1;
                rad = obj->cullRadiusXZ;
                f2 = r.oy - f2;
                radY = obj->cullRadiusY;
                f3 = r.oz - f3;
                if (rad < radY) rad = radY;
                f4 = (f32)rad;
                f4 = f4 * f4;
                f7 = bx * f1;
                f5 = by * f2;
                f7 = f7 + f5;
                f5 = bz * f3;
                f7 = f7 + f5;
                f9 = f1 * f1;
                f2 = f2 * f2;
                f9 = f9 + f2;
                f3 = f3 * f3;
                f9 = f9 + f3;
                f9 = f9 - f4;
                f1 = f7 * f7;
                f9 = f9 * a4;
                f1 = f1 - f9;
                if (f1 < 0.0f) goto nextObject;
                f1 = sqrtf(f1);
                f7 = -f7;
                f2 = f7 + f1;
                if (!(f2 >= 0.0f)) { /* c.ult.s */
                    f10 = f7 - f1;
                    if (f10 < 0.0f) goto nextObject;
                }
                *list++ = objIndex; /* .L150AD030 */
                count++;
            nextObject: /* .L150AD03C */
                obj = (WorldObject *)((u8 *)obj + 0xA0);
                objIndex++;
            } while (obj != end);
        }
        if (count != 0) {
            u16 *p, *pend;
            collision_transformPropTris(count, gSurfSetA, 0);
            p = gSurfSetA;
            pend = gSurfSetA + count;
            ind = (const s16 *)gCurMapTriXZBounds + (alongX ? 0 : 1);
            dep = (const s16 *)gCurMapTriXZBounds + (alongX ? 1 : 0);
            do { /* .L150AD094: each object's triangles */
                u32 base = (u32)gObjectBlocks[*p];
                WorldObject *o = (WorldObject *)((u8 *)db_Object_array + *p * 0xA0);
                u32 t = o->firstTri;
                u32 tend = o->numTris + t;
                do { /* .L150AD0C8 (a do-while, as in the assembly: numTris 0 would run 2^32 times) */
                    if (rayWorld_crossesBounds(&r, ind + t * 4, dep + t * 4)) {
                        if (func_150AD364(&r, t, base)) {
                            object = *p;
                            r.found = 2;
                        }
                    }
                } while (++t != tend); /* .L150AD1B4 */
                p++;
            } while (p != pend);
        }
    }

    /* .L150AD1CC */
    if (r.found == 0) return 0;
    if (outTriVerts != NULL) *(MeshTri **)outTriVerts = r.hitTri;
    if (hitX != NULL) *hitX = r.hx;
    if (hitY != NULL) *hitY = r.hy;
    if (hitZ != NULL) *hitZ = r.hz;
    gp = r.gp;
    if (outTri != NULL && r.hitTri != NULL) { /* the hit triangle's vertices */
        for (i = 0; i < 3; i++) { /* .L150AD220 */
            const s16 *v;
            if (object == -1) {
                v = (const s16 *)r.hitTri->verts[i];
            } else {
                gp = (u8 *)db_Object_array + object * 0xA0;
                v = (const s16 *)((u32)gObjectBlocks[object] + (u32)r.hitTri->verts[i]);
            }
            outTri->v[i].x = v[0]; /* func_150AD264 */
            outTri->v[i].y = v[1];
            outTri->v[i].z = v[2];
        }
    }
    if (outDist != NULL) *outDist = r.best;
    if (outObject != NULL) *outObject = object;
    if (outSurface != NULL) {
        if (r.found == 1) {
            *outSurface = gMeshTriMaterials[r.hitIndex];
        } else {
            /* $gp is the hit object only when outTri was given; otherwise the assembly reads these fields from the
             * gCurMapTris entry of the last triangle tested (all the game's callers that ask for the surface give
             * outTri). */
            WorldObject *o = (WorldObject *)gp;
            if (o->materials != NULL) *outSurface = o->materials[r.hitIndex - o->firstTri];
            else *outSurface = o->floorHitAttrib; /* .L150AD2F0 */
        }
    }
    return 1;
}
