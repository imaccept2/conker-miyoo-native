/* C rewrites of the hand-written maths routines (game/Math/*.s, libultra/gu/guMtxF2L.s).
 *
 * Each routine follows its assembly operation by operation, in the same order, so the single-precision results
 * are bit-identical (built with -ffp-contract=off; the ARM VFP rounds to nearest like the N64's FPU). Where the
 * assembly stores halfwords into a fixed-point matrix (Mtx), the C stores the words those halfwords make: Mtx
 * is kept as 16 words with the numeric values the N64's big-endian words have, which is how the renderer and
 * the game's C read it.
 */
#include <ultra64.h>
#include "conker/math.h"
#include "conker/collision.h" /* math_distance3D, math_random*: declared there */
#include "hasm_fpconv.h" /* cvt_w_s, trunc_w_s: the FPU's conversions, out of range as the reference runtime gives them */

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

/* ------------------------------------------------------------------ game/Math/SinCos/sincos.s */
#define SIN_C1 bits_f(0x362EDEF8)
#define SIN_C2 bits_f(0xB94FB7FF)
#define SIN_C3 bits_f(0x3C08876A)
#define SIN_C4 bits_f(0xBE2AAAA6)

f32 math_sin(f32 x) {
    s32 t = ((s32)f_bits(x) >> 22) & 0x1FF;
    f32 x2, p, n_f;
    s32 n;
    if (t < 0xFF) {
        if (t < 0xE6) return x;
        x2 = x * x;
        p = SIN_C1 * x2;
        p = SIN_C2 + p;
        p = p * x2;
        p = SIN_C3 + p;
        p = p * x2;
        p = SIN_C4 + p;
        p = p * (x2 * x);
        return p + x;
    }
    if (t >= 0x136) return 0.0f;
    n_f = bits_f(0x3EA2F983) * x; /* 1/pi */
    n = cvt_w_s(n_f);
    n_f = (f32)n;
    x = x - bits_f(0x40490FDB) * n_f; /* pi, high part */
    x = x - bits_f(0x330885A3) * n_f; /* pi, low part */
    x2 = x * x;
    p = SIN_C1 * x2;
    p = SIN_C2 + p;
    p = p * x2;
    p = SIN_C3 + p;
    p = p * x2;
    p = SIN_C4 + p;
    p = p * x2;
    p = p * x;
    p = p + x;
    if (n & 1) p = -p;
    return p;
}

f32 math_cos(f32 x) { return math_sin(x + bits_f(0x3FC90FDB)); }

/* ------------------------------------------------------------------ game/Math/Rand64/rand64.s */
u64 gRandomState = 0xAB8D9F7781280783ull;

static u64 random_step(void) {
    u64 a0 = gRandomState;
    u64 a2 = (a0 << 63) >> 31;
    u64 a1 = (a0 << 31) >> 32;
    a2 |= a1;
    a2 ^= (a0 << 44) >> 32;
    a0 = ((a2 >> 20) & 0xFFF) ^ a2;
    gRandomState = a0;
    return a0;
}

u32 math_random(void) { return (u32)random_step(); }
/* The u8 view of math_random (conker/collision.h): the whole $v0, which the N64's callers use unnarrowed. */
s32 math_randomU8(void) { return (s32)(u32)random_step(); }

f32 math_randomFloat(void) {
    s32 v = (s32)(u32)random_step() & 0xFFFF;
    return (f32)v * bits_f(0x37800080);
}

void math_seedRandom(s32 seed) { gRandomState = (u64)((s64)seed + 1); }

/* math_distance3D: an integer approximation of a vector's length from its three components. */
s32 math_distance3D(s32 dx, s32 dy, s32 dz) {
    s32 a = (dx ^ (dx >> 31)) - (dx >> 31);
    s32 b = (dy ^ (dy >> 31)) - (dy >> 31);
    s32 c = (dz ^ (dz >> 31)) - (dz >> 31);
    s32 t;
    if (a < b) { t = a; a = b; b = t; }
    if (a < c) { t = a; a = c; c = t; }
    if (b < c) { t = b; b = c; c = t; }
    return (s32)(((u32)b * 11u) >> 5) + (s32)(((u32)c >> 2) + (u32)a);
}

/* ------------------------------------------------------------------ game/Math/Distance2D/distance2d.s */
s32 math_distance2D(s32 x1, s32 y1, s32 x2, s32 y2) {
    s32 dx = x2 - x1, dy = y2 - y1;
    if (dx < 0) dx = -dx;
    if (dy < 0) dy = -dy;
    return (dx + dy) - ((dy < dx ? dy : dx) >> 1);
}

/* ------------------------------------------------------------------ vectors */
void math_cross3(f32 *a, f32 *b, f32 *out) {
    f32 a0 = a[0], a1 = a[1], a2 = a[2], b0 = b[0], b1 = b[1], b2 = b[2];
    f32 z = a0 * b1 - a1 * b0;
    f32 x = a1 * b2 - a2 * b1;
    f32 y = a2 * b0 - a0 * b2;
    out[2] = z;
    out[0] = x;
    out[1] = y;
}

f32 math_dot3(f32 *a, f32 *b) {
    f32 r = a[0] * b[0];
    r = r + a[1] * b[1];
    return r + a[2] * b[2];
}

extern float sqrtf(float);
f32 math_length3(f32 *v) {
    f32 x = v[0] * v[0], y = v[1] * v[1], z = v[2] * v[2];
    return sqrtf((x + y) + z);
}

/* ------------------------------------------------------------------ points through matrices */
void math_transformPoint(MtxF m, f32 x, f32 y, f32 z, f32 *ox, f32 *oy, f32 *oz) {
    f32 rx = (m[0][0] * x + m[1][0] * y) + (m[2][0] * z + m[3][0]);
    f32 ry = (m[0][1] * x + m[1][1] * y) + (m[2][1] * z + m[3][1]);
    f32 rz = (m[0][2] * x + m[1][2] * y) + (m[2][2] * z + m[3][2]);
    *ox = rx;
    *oy = ry;
    *oz = rz;
}

void math_transformPointW(MtxF m, f32 x, f32 y, f32 z, f32 *ox, f32 *oy, f32 *oz, f32 *ow) {
    math_transformPoint(m, x, y, z, ox, oy, oz);
    *ow = (m[0][3] * x + m[1][3] * y) + (m[2][3] * z + m[3][3]);
}

/* ------------------------------------------------------------------ float matrices */
void math_mtxMulF(MtxF a, MtxF b, MtxF out) {
    f32 b0 = b[0][0], b1 = b[0][1], b2 = b[0][2], b3 = b[0][3];
    f32 b4 = b[1][0], b5 = b[1][1], b6 = b[1][2], b7 = b[1][3];
    f32 b8 = b[2][0], b9 = b[2][1], b10 = b[2][2], b11 = b[2][3];
    f32 b12 = b[3][0], b13 = b[3][1], b14 = b[3][2], b15 = b[3][3];
    s32 i;
    for (i = 0; i < 4; i++) {
        f32 r0 = a[i][0], r1 = a[i][1], r2 = a[i][2], r3 = a[i][3];
        f32 o0 = r0 * b0, o1 = r0 * b1, o2 = r0 * b2, o3 = r0 * b3;
        o0 = o0 + r1 * b4;
        o1 = o1 + r1 * b5;
        o0 = o0 + r2 * b8;
        o1 = o1 + r2 * b9;
        o0 = o0 + r3 * b12;
        o1 = o1 + r3 * b13;
        o2 = o2 + r1 * b6;
        o3 = o3 + r1 * b7;
        o2 = o2 + r2 * b10;
        o3 = o3 + r2 * b11;
        o2 = o2 + r3 * b14;
        o3 = o3 + r3 * b15;
        out[i][0] = o0;
        out[i][1] = o1;
        out[i][2] = o2;
        out[i][3] = o3;
    }
}

void math_mtxScaleF(MtxF m, f32 x, f32 y, f32 z) {
    m[0][0] = x; m[0][1] = 0; m[0][2] = 0; m[0][3] = 0;
    m[1][0] = 0; m[1][1] = y; m[1][2] = 0; m[1][3] = 0;
    m[2][0] = 0; m[2][1] = 0; m[2][2] = z; m[2][3] = 0;
    m[3][0] = 0; m[3][1] = 0; m[3][2] = 0; m[3][3] = 1.0f;
}

void math_mtxTranslateF(MtxF m, f32 x, f32 y, f32 z) {
    m[0][0] = 1.0f; m[0][1] = 0; m[0][2] = 0; m[0][3] = 0;
    m[1][0] = 0; m[1][1] = 1.0f; m[1][2] = 0; m[1][3] = 0;
    m[2][0] = 0; m[2][1] = 0; m[2][2] = 1.0f; m[2][3] = 0;
    m[3][0] = x; m[3][1] = y; m[3][2] = z; m[3][3] = 1.0f;
}

#define DEG_TO_RAD bits_f(0x3C8EFA35) /* gRotateRPYFDegToRad, gRotScaleFDegToRad: 0.017453292f */
f32 gRotateRPYFDegToRad = 0.017453292f;

void math_mtxRotateRPYF(MtxF m, f32 rx, f32 ry, f32 rz) {
    f32 ax = rx * DEG_TO_RAD, ay, az;
    f32 c1, s1, c2, s2, c3, s3, s1s2, c1s2;
    c1 = math_cos(ax);
    s1 = math_sin(ax);
    ay = ry * DEG_TO_RAD;
    c2 = math_cos(ay);
    s2 = math_sin(ay);
    az = rz * DEG_TO_RAD;
    c3 = math_cos(az);
    s3 = math_sin(az);
    m[0][0] = c2 * c3;
    m[0][2] = -s2;
    m[0][1] = c2 * s3;
    s1s2 = s1 * s2;
    m[0][3] = 0;
    m[1][3] = 0;
    m[2][3] = 0;
    m[1][0] = s1s2 * c3 - c1 * s3;
    m[1][1] = s1s2 * s3 + c1 * c3;
    m[1][2] = s1 * c2;
    c1s2 = c1 * s2;
    m[3][0] = 0;
    m[3][1] = 0;
    m[3][2] = 0;
    m[2][0] = c1s2 * c3 + s1 * s3;
    m[2][1] = c1s2 * s3 - s1 * c3;
    m[2][2] = c1 * c2;
    m[3][3] = 1.0f;
}

void math_mtxRotScaleF(MtxF m, f32 rx, f32 ry, f32 rz, f32 sx, f32 sy, f32 sz) {
    f32 a, c1, s1, ns1, c2, s2, ns2, c3, s3, ns3;
    f32 f10, f12, f9, f11, f2, f5, f14, f15, f16, f17;
    a = rx * DEG_TO_RAD;
    c1 = math_cos(a);
    s1 = math_sin(a);
    ns1 = -s1;
    a = ry * DEG_TO_RAD;
    c2 = math_cos(a);
    s2 = math_sin(a);
    a = rz * DEG_TO_RAD;
    ns2 = -s2;
    c3 = math_cos(a);
    s3 = math_sin(a);
    f10 = c1 * c3;
    f12 = ns1 * c3;
    ns3 = -s3;
    f9 = c1 * ns3;
    f11 = ns1 * ns3;
    f2 = c3 * c2;
    f5 = c3 * ns2;
    f14 = f9 * c2 + s1 * s2;
    f15 = f9 * ns2 + s1 * c2;
    f16 = f11 * c2 + c1 * s2;
    f17 = f11 * ns2 + c1 * c2;
    m[0][0] = f2 * sx;
    m[0][1] = s3 * sx;
    m[0][2] = f5 * sx;
    m[1][0] = f14 * sy;
    m[1][1] = f10 * sy;
    m[1][2] = f15 * sy;
    m[2][0] = f16 * sz;
    m[2][1] = f12 * sz;
    m[2][2] = f17 * sz;
}

/* ------------------------------------------------------------------ fixed-point matrices (Mtx as 16 words) */
static u32 *mtx_words(Mtx *m) { return (u32 *)m; }

void math_mtxIdentity(Mtx *m) {
    u32 *w = mtx_words(m);
    s32 i;
    for (i = 0; i < 16; i++) w[i] = 0;
    w[0] = 0x10000;
    w[2] = 1;
    w[5] = 0x10000;
    w[7] = 1;
}

void math_mtxScale(Mtx *m, f32 x, f32 y, f32 z) {
    u32 *w = mtx_words(m);
    u32 xv = (u32)trunc_w_s(x * 65536.0f), yv = (u32)trunc_w_s(y * 65536.0f), zv = (u32)trunc_w_s(z * 65536.0f);
    s32 i;
    for (i = 0; i < 16; i++) w[i] = 0;
    w[0] = xv & 0xFFFF0000;
    w[2] = yv >> 16;
    w[5] = zv & 0xFFFF0000;
    w[7] = 1;
    w[8] = xv << 16;
    w[10] = yv & 0xFFFF;
    w[13] = zv << 16;
}

void math_mtxTranslate(Mtx *m, f32 x, f32 y, f32 z) {
    u32 *w = mtx_words(m);
    u32 xv = (u32)trunc_w_s(x * 65536.0f), yv = (u32)trunc_w_s(y * 65536.0f), zv = (u32)trunc_w_s(z * 65536.0f);
    s32 i;
    for (i = 0; i < 16; i++) w[i] = 0;
    w[0] = 0x10000;
    w[2] = 1;
    w[5] = 0x10000;
    w[6] = (xv & 0xFFFF0000) | (yv >> 16);
    w[7] = (zv & 0xFFFF0000) | 1;
    w[14] = (xv << 16) | (yv & 0xFFFF);
    w[15] = zv << 16;
}

/* count float matrices converted in place to fixed point; the last column is taken as (0, 0, 0, 1) */
void math_mtxFToLInPlace(void *mtx, s32 count) {
    f32 *f = (f32 *)mtx;
    while (count-- > 0) {
        u32 *w = (u32 *)f;
        u32 e00 = (u32)cvt_w_s(f[0] * 65536.0f), e01 = (u32)cvt_w_s(f[1] * 65536.0f), e02 = (u32)cvt_w_s(f[2] * 65536.0f);
        u32 e10 = (u32)cvt_w_s(f[4] * 65536.0f), e11 = (u32)cvt_w_s(f[5] * 65536.0f), e12 = (u32)cvt_w_s(f[6] * 65536.0f);
        u32 e20 = (u32)cvt_w_s(f[8] * 65536.0f), e21 = (u32)cvt_w_s(f[9] * 65536.0f), e22 = (u32)cvt_w_s(f[10] * 65536.0f);
        u32 e30 = (u32)cvt_w_s(f[12] * 65536.0f), e31 = (u32)cvt_w_s(f[13] * 65536.0f), e32 = (u32)cvt_w_s(f[14] * 65536.0f);
        w[0] = (e00 & 0xFFFF0000) | (e01 >> 16);
        w[1] = e02 & 0xFFFF0000;
        w[2] = (e10 & 0xFFFF0000) | (e11 >> 16);
        w[3] = e12 & 0xFFFF0000;
        w[4] = (e20 & 0xFFFF0000) | (e21 >> 16);
        w[5] = e22 & 0xFFFF0000;
        w[6] = (e30 & 0xFFFF0000) | (e31 >> 16);
        w[7] = (e32 & 0xFFFF0000) + 1;
        w[8] = (e00 << 16) | (e01 & 0xFFFF);
        w[9] = e02 << 16;
        w[10] = (e10 << 16) | (e11 & 0xFFFF);
        w[11] = e12 << 16;
        w[12] = (e20 << 16) | (e21 & 0xFFFF);
        w[13] = e22 << 16;
        w[14] = (e30 << 16) | (e31 & 0xFFFF);
        w[15] = e32 << 16;
        f += 16;
    }
}

/* The fixed-point matrix of a float matrix: each value * 65536 converted by `conv` (cvt_w_s or trunc_w_s), the high
 * halves in words 0..7 and the low halves in words 8..15. */
static void mtx_f2l(float mf[4][4], Mtx *m, s32 (*conv)(f32)) {
    u32 *ai = (u32 *)m, *af = ai + 8;
    s32 i, j;
    for (i = 0; i < 4; i++) {
        for (j = 0; j < 2; j++) {
            u32 e1 = (u32)conv(mf[i][j * 2] * 65536.0f);
            u32 e2 = (u32)conv(mf[i][j * 2 + 1] * 65536.0f);
            *ai++ = (e1 & 0xFFFF0000) | (e2 >> 16);
            *af++ = (e1 << 16) | (e2 & 0xFFFF);
        }
    }
}

/* The game's private copy is not hand-written: it is ultralib's C guMtxF2L (gu/mtxutil.c built under this name),
 * whose FTOFIX32 is a C cast, which IDO compiles as trunc.w.s. It is defined here (the game's C copy is made weak)
 * so that out-of-range values give what the reference runtime gives. */
void guMtxF2L2(float mf[4][4], Mtx *m) { mtx_f2l(mf, m, trunc_w_s); }

/* libultra/gu/guMtxIdentF.s */
void guMtxIdentF(float mf[4][4]) {
    s32 i, j;
    for (i = 0; i < 4; i++)
        for (j = 0; j < 4; j++) mf[i][j] = i == j ? 1.0f : 0.0f;
}

/* libultra/gu/guMtxF2L.s (the system library's copy, hand-written; cvt.w.s rounds to nearest) */
void guMtxF2L(float mf[4][4], Mtx *m) { mtx_f2l(mf, m, cvt_w_s); }

/* game/Math/MtxRotateRPY/mtxrotaterpy.s: the rotation of math_mtxRotateRPYF (with libultra's cosf/sinf), stored
 * as a fixed-point matrix (truncated); the last row and column are (0, 0, 0, 1). */
extern float cosf(float), sinf(float);
void math_mtxRotateRPY(Mtx *mtx, f32 rx, f32 ry, f32 rz) {
    u32 *w = mtx_words(mtx);
    f32 a, c1, s1, c2, s2, c3, s3, s1s2, c1s2;
    f32 m00, m01, m02, m10, m11, m12, m20, m21, m22;
    u32 e00, e01, e02, e10, e11, e12, e20, e21, e22;
    a = rx * DEG_TO_RAD;
    c1 = cosf(a);
    s1 = sinf(a);
    a = ry * DEG_TO_RAD;
    c2 = cosf(a);
    s2 = sinf(a);
    a = rz * DEG_TO_RAD;
    c3 = cosf(a);
    s3 = sinf(a);
    m00 = c2 * c3;
    m02 = -s2;
    m01 = c2 * s3;
    s1s2 = s1 * s2;
    m10 = s1s2 * c3 - c1 * s3;
    m11 = s1s2 * s3 + c1 * c3;
    m12 = s1 * c2;
    c1s2 = c1 * s2;
    m20 = c1s2 * c3 + s1 * s3;
    m21 = c1s2 * s3 - s1 * c3;
    m22 = c1 * c2;
    e00 = (u32)trunc_w_s(m00 * 65536.0f); e01 = (u32)trunc_w_s(m01 * 65536.0f); e02 = (u32)trunc_w_s(m02 * 65536.0f);
    e10 = (u32)trunc_w_s(m10 * 65536.0f); e11 = (u32)trunc_w_s(m11 * 65536.0f); e12 = (u32)trunc_w_s(m12 * 65536.0f);
    e20 = (u32)trunc_w_s(m20 * 65536.0f); e21 = (u32)trunc_w_s(m21 * 65536.0f); e22 = (u32)trunc_w_s(m22 * 65536.0f);
    w[0] = (e00 & 0xFFFF0000) | (e01 >> 16);
    w[1] = e02 & 0xFFFF0000;
    w[2] = (e10 & 0xFFFF0000) | (e11 >> 16);
    w[3] = e12 & 0xFFFF0000;
    w[4] = (e20 & 0xFFFF0000) | (e21 >> 16);
    w[5] = e22 & 0xFFFF0000;
    w[6] = 0;
    w[7] = 1;
    w[8] = (e00 << 16) | (e01 & 0xFFFF);
    w[9] = e02 << 16;
    w[10] = (e10 << 16) | (e11 & 0xFFFF);
    w[11] = e12 << 16;
    w[12] = (e20 << 16) | (e21 & 0xFFFF);
    w[13] = e22 << 16;
    w[14] = 0;
    w[15] = 0;
}
