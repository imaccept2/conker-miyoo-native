/* port/hasm/math.c against the recompiled originals (the .s files of game/Math, libultra/gu/guMtxF2L.s and guMtxIdentF.s; and
 * the C guMtxF2L2 of gu/mtxutil.c, which math.c also defines). All of their data are words (floats, Mtx as 16 words
 * with the N64's values), which both layouts store alike. */
#include <ultra64.h>
#include "conker/math.h"
#include "conker/collision.h"
#include "harness.h"

void math_mtxScale(Mtx *m, f32 x, f32 y, f32 z);
extern u64 gRandomState;
#define REF_RANDOM_STATE 0x800885B0u /* gRandomState in the original's RAM (the rewrite has its own) */

/* float arrays in the arena, registered for the comparison (NaN payloads told apart) on the original's side */
static void fobj(int side, hu32 a, int n) {
    if (side == H_REF) h_obj(a, n * 4, "f");
}
/* a fixed-point conversion (x * 65536 to s32) in range; NaN is not */
static int fix_ok(float v) {
    float t = v * 65536.0f;
    return t >= -2147483648.0f && t < 2147483648.0f;
}
extern float sinf(float), cosf(float);
/* math_mtxRotateRPY's nine entries in fixed-point range? (libultra's sinf/cosf lose their range reduction for
 * huge angles, and give NaN for inf and NaN) */
static int rpy_ok(float x, float y, float z) {
    float d = h_fbits(0x3C8EFA35), c1 = cosf(x * d), s1 = sinf(x * d), c2 = cosf(y * d), s2 = sinf(y * d);
    float c3 = cosf(z * d), s3 = sinf(z * d), e[9];
    int k;
    e[0] = c2 * c3; e[1] = c2 * s3; e[2] = -s2;
    e[3] = s1 * s2 * c3 - c1 * s3; e[4] = s1 * s2 * s3 + c1 * c3; e[5] = s1 * c2;
    e[6] = c1 * s2 * c3 + s1 * s3; e[7] = c1 * s2 * s3 - s1 * c3; e[8] = c1 * c2;
    for (k = 0; k < 9; k++)
        if (!fix_ok(e[k])) return 0;
    return 1;
}
static void wmtxf_copy(hu32 dst, const float *src) {
    s32 i;
    for (i = 0; i < 16; i++) h_wf(dst + i * 4, src[i]);
}
static void rmtxf(hu32 a, float *dst) {
    s32 i;
    for (i = 0; i < 16; i++) dst[i] = h_rf(a + i * 4);
}
static const char *mtxs(const float *m) {
    static char b[4][700];
    static int k;
    char *s = b[k++ & 3];
    s32 i, n = 0;
    for (i = 0; i < 16; i++) n += h_sprintf(s + n, "%s%s", i ? " " : "[", h_fs(m[i]));
    h_sprintf(s + n, "]");
    return s;
}

/* ------------------------------------------------------------------ sin, cos */
static float angle_input(int i) {
    static const hu32 table[] = {0x00000000, 0x80000000, 0x3FC90FDB, 0xBFC90FDB, 0x40490FDB, 0xC0490FDB, 0x40C90FDB,
                                 0x39800000, 0x397FFFFF, 0x3FC00000, 0x3FBFFFFF, 0x4D800000, 0x4D7FFFFF, 0x4E000000,
                                 0x3F800000, 0xBF800000, 0x447A0000, 0x49742400};
    if (i < (int)(sizeof table / sizeof table[0])) return h_fbits(table[i]);
    if (h_chance(20)) return h_f32lo(-4.0f, 4.0f);
    return h_f32(1.0e5f);
}

static void t_sin(int i) {
    float x = angle_input(i), r, n;
    if ((h_bits(x) & 0x7FFFFFFF) >= 0x7F800000 || (h_bits(x) & 0x7F800000) == 0) h_edge();
    h_case("x=%s", h_fs(x));
    h_side(H_REF);
    ref_begin(); ref_af(0, x); ref_call(0x150AD78C); r = ref_f0();
    h_side(H_NEW);
    n = math_sin(x);
    h_cmp_f32("result", r, n);
}

static void t_cos(int i) {
    float x = angle_input(i), r, n;
    if ((h_bits(x) & 0x7FFFFFFF) >= 0x7F800000 || (h_bits(x) & 0x7F800000) == 0) h_edge();
    h_case("x=%s", h_fs(x));
    h_side(H_REF);
    ref_begin(); ref_af(0, x); ref_call(0x150AD780); r = ref_f0();
    h_side(H_NEW);
    n = math_cos(x);
    h_cmp_f32("result", r, n);
}

/* ------------------------------------------------------------------ random */
static hu64 state_input(int i) {
    static const hu64 table[] = {0xAB8D9F7781280783ull, 0, 1, 0xFFFFFFFFFFFFFFFFull, 0x8000000000000000ull,
                                 0x00000000FFFFFFFFull, 0xFFFFFFFF00000000ull};
    if (i < (int)(sizeof table / sizeof table[0])) return table[i];
    return h_rand64();
}
static void set_ref_state(hu64 s) {
    h_w32(REF_RANDOM_STATE, (hu32)(s >> 32));
    h_w32(REF_RANDOM_STATE + 4, (hu32)s);
}
static hu64 ref_state(void) { return ((hu64)h_r32(REF_RANDOM_STATE) << 32) | h_r32(REF_RANDOM_STATE + 4); }

/* three calls in a row from one state: the results and the state after each */
static void t_random(int i) {
    hu64 s = state_input(i), rs[3], ns[3];
    hu32 r[3], n[3];
    int k;
    h_case("state=0x%016llX", s);
    h_side(H_REF);
    h_ignore(REF_RANDOM_STATE, 8);
    set_ref_state(s);
    for (k = 0; k < 3; k++) {
        ref_begin(); ref_call(0x150ADA20); r[k] = ref_v0();
        if (ref_r(2) != (hu64)(long long)(hs32)r[k]) h_note("$v0 not sign-extended: 0x%016llX", ref_r(2));
        rs[k] = ref_state();
    }
    h_side(H_NEW);
    gRandomState = s;
    for (k = 0; k < 3; k++) { n[k] = math_random(); ns[k] = gRandomState; }
    for (k = 0; k < 3; k++) { h_cmp_u32("result", r[k], n[k]); h_cmp_u64("state", rs[k], ns[k]); }
}

static void t_randomU8(int i) {
    hu64 s = state_input(i), rs, ns;
    hu32 r, n;
    h_case("state=0x%016llX", s);
    h_side(H_REF);
    h_ignore(REF_RANDOM_STATE, 8);
    set_ref_state(s);
    ref_begin(); ref_call(0x150ADA20); r = ref_v0(); /* the u8 view's callers use the whole $v0 (collision.h) */
    rs = ref_state();
    h_side(H_NEW);
    gRandomState = s;
    n = math_randomU8();
    ns = gRandomState;
    h_cmp_u32("result", r, (hu32)n);
    h_cmp_u64("state", rs, ns);
}

static void t_randomFloat(int i) {
    hu64 s = state_input(i), rs, ns;
    float r, n;
    h_case("state=0x%016llX", s);
    h_side(H_REF);
    h_ignore(REF_RANDOM_STATE, 8);
    set_ref_state(s);
    ref_begin(); ref_call(0x150ADA68); r = ref_f0();
    rs = ref_state();
    h_side(H_NEW);
    gRandomState = s;
    n = math_randomFloat();
    ns = gRandomState;
    h_cmp_f32("result", r, n);
    h_cmp_u64("state", rs, ns);
}

static void t_seedRandom(int i) {
    hs32 seed = i == 0 ? 0x7FFFFFFF : i == 1 ? (hs32)0x80000000 : i == 2 ? -1 : h_s32(1 << 30);
    hu64 rs, ns;
    h_case("seed=%d", seed);
    h_side(H_REF);
    h_ignore(REF_RANDOM_STATE, 8);
    set_ref_state(0x1234567887654321ull);
    ref_begin(); ref_a(0, (hu32)seed); ref_call(0x150ADACC);
    rs = ref_state();
    h_side(H_NEW);
    gRandomState = 0x1234567887654321ull;
    math_seedRandom(seed);
    ns = gRandomState;
    h_cmp_u64("state", rs, ns);
}

/* ------------------------------------------------------------------ integer distances */
static void t_distance3D(int i) {
    hs32 a = h_s32(1 << 20), b = h_s32(1 << 20), c = h_s32(1 << 20);
    hu32 r, n;
    h_case("dx=%d dy=%d dz=%d", a, b, c);
    h_side(H_REF);
    ref_begin(); ref_a(0, a); ref_a(1, b); ref_a(2, c); ref_call(0x150AD9A0); r = ref_v0();
    h_side(H_NEW);
    n = (hu32)math_distance3D(a, b, c);
    h_cmp_u32("result", r, n);
}

static void t_distance2D(int i) {
    hs32 a = h_s32(1 << 20), b = h_s32(1 << 20), c = h_s32(1 << 20), d = h_s32(1 << 20);
    hu32 r, n;
    h_case("x1=%d y1=%d x2=%d y2=%d", a, b, c, d);
    h_side(H_REF);
    ref_begin(); ref_a(0, a); ref_a(1, b); ref_a(2, c); ref_a(3, d); ref_call(0x150AD960); r = ref_v0();
    h_side(H_NEW);
    n = (hu32)math_distance2D(a, b, c, d);
    h_cmp_u32("result", r, n);
}

/* ------------------------------------------------------------------ vectors */
static void wvec(hu32 a, const float *v) { h_wf(a, v[0]); h_wf(a + 4, v[1]); h_wf(a + 8, v[2]); }

static void t_cross3(int i) {
    float a[3], b[3];
    int k, alias = h_rand() % 4; /* 0: separate, 1: out = a, 2: out = b, 3: a = b */
    hu32 pa, pb, po;
    for (k = 0; k < 3; k++) { a[k] = h_f32(1000.0f); b[k] = h_f32(1000.0f); }
    h_case("a=[%s %s %s] b=[%s %s %s] alias=%d", h_fs(a[0]), h_fs(a[1]), h_fs(a[2]), h_fs(b[0]), h_fs(b[1]), h_fs(b[2]), alias);
    for (k = 0; k < 2; k++) {
        h_side(k);
        pa = h_alloc(12, 4); pb = alias == 3 ? pa : h_alloc(12, 4);
        po = alias == 1 ? pa : alias == 2 ? pb : h_alloc(12, 4);
        fobj(k, pa, 3);
        if (alias != 3) fobj(k, pb, 3);
        if (alias == 0) fobj(k, po, 3);
        wvec(pa, a);
        if (alias != 3) wvec(pb, b);
        if (k == H_REF) { ref_begin(); ref_a(0, pa); ref_a(1, pb); ref_a(2, po); ref_call(0x150AD8B0); }
        else math_cross3(h_ptr(pa), h_ptr(pb), h_ptr(po));
    }
}

static void t_dot3(int i) {
    float a[3], b[3], r = 0, n = 0;
    int k;
    for (k = 0; k < 3; k++) { a[k] = h_f32(1000.0f); b[k] = h_f32(1000.0f); }
    h_case("a=[%s %s %s] b=[%s %s %s]", h_fs(a[0]), h_fs(a[1]), h_fs(a[2]), h_fs(b[0]), h_fs(b[1]), h_fs(b[2]));
    for (k = 0; k < 2; k++) {
        hu32 pa, pb;
        h_side(k);
        pa = h_alloc(12, 4); pb = h_alloc(12, 4);
        wvec(pa, a); wvec(pb, b);
        if (k == H_REF) { ref_begin(); ref_a(0, pa); ref_a(1, pb); ref_call(0x150AD900); r = ref_f0(); }
        else n = math_dot3(h_ptr(pa), h_ptr(pb));
    }
    h_cmp_f32("result", r, n);
}

static void t_length3(int i) {
    float a[3], r = 0, n = 0;
    int k;
    for (k = 0; k < 3; k++) a[k] = h_f32(1.0e4f);
    h_case("v=[%s %s %s]", h_fs(a[0]), h_fs(a[1]), h_fs(a[2]));
    for (k = 0; k < 2; k++) {
        hu32 pa;
        h_side(k);
        pa = h_alloc(12, 4);
        wvec(pa, a);
        if (k == H_REF) { ref_begin(); ref_a(0, pa); ref_call(0x150AD930); r = ref_f0(); }
        else n = math_length3(h_ptr(pa));
    }
    h_cmp_f32("result", r, n);
}

/* ------------------------------------------------------------------ points through matrices */
static void transform_case(int with_w) {
    float m[16], x = h_f32(1.0e4f), y = h_f32(1.0e4f), z = h_f32(1.0e4f);
    int k;
    for (k = 0; k < 16; k++) m[k] = h_f32(k >= 12 ? 1.0e4f : 2.0f);
    h_case("m=%s x=%s y=%s z=%s", mtxs(m), h_fs(x), h_fs(y), h_fs(z));
    for (k = 0; k < 2; k++) {
        hu32 pm, po;
        h_side(k);
        pm = h_alloc(64, 8); po = h_alloc(16, 4);
        fobj(k, pm, 16); fobj(k, po, 4);
        wmtxf_copy(pm, m);
        if (k == H_REF) {
            ref_begin(); ref_a(0, pm); ref_ai(1, x); ref_ai(2, y); ref_ai(3, z);
            ref_stack(16, po); ref_stack(20, po + 4); ref_stack(24, po + 8); ref_stack(28, po + 12);
            ref_call(with_w ? 0x150A7A00 : 0x150A7960);
        } else if (with_w) {
            math_transformPointW(h_ptr(pm), x, y, z, h_ptr(po), h_ptr(po + 4), h_ptr(po + 8), h_ptr(po + 12));
        } else {
            math_transformPoint(h_ptr(pm), x, y, z, h_ptr(po), h_ptr(po + 4), h_ptr(po + 8));
        }
    }
}
static void t_transformPoint(int i) { transform_case(0); }
static void t_transformPointW(int i) { transform_case(1); }

/* ------------------------------------------------------------------ float matrices */
static void t_mtxMulF(int i) {
    float a[16], b[16];
    int k, alias = h_rand() % 8; /* 0..4: separate, 5: out = a, 6: out = b, 7: a = b */
    for (k = 0; k < 16; k++) { a[k] = h_f32(k >= 12 ? 1.0e4f : 2.0f); b[k] = h_f32(k >= 12 ? 1.0e4f : 2.0f); }
    h_case("a=%s b=%s alias=%d", mtxs(a), mtxs(b), alias);
    for (k = 0; k < 2; k++) {
        hu32 pa, pb, po;
        h_side(k);
        pa = h_alloc(64, 8); pb = alias == 7 ? pa : h_alloc(64, 8);
        po = alias == 5 ? pa : alias == 6 ? pb : h_alloc(64, 8);
        fobj(k, pa, 16);
        if (alias != 7) fobj(k, pb, 16);
        if (alias < 5 || alias == 7) fobj(k, po, 16);
        wmtxf_copy(pa, a);
        if (alias != 7) wmtxf_copy(pb, b);
        if (k == H_REF) { ref_begin(); ref_a(0, pa); ref_a(1, pb); ref_a(2, po); ref_call(0x150A7A48); }
        else math_mtxMulF(h_ptr(pa), h_ptr(pb), h_ptr(po));
    }
}

/* fix: 1 the three values are converted to fixed point, 2 they are angles (sines and cosines converted) */
static void xyz_mtx_case(hu32 vram, void (*fnf)(MtxF, f32, f32, f32), void (*fnl)(Mtx *, f32, f32, f32), float scale,
                         int fix) {
    float x = h_f32(scale), y = h_f32(scale), z = h_f32(scale);
    int k;
    h_case("x=%s y=%s z=%s", h_fs(x), h_fs(y), h_fs(z));
    if (fix == 1 && !(fix_ok(x) && fix_ok(y) && fix_ok(z))) h_outside();
    if (fix == 2 && !rpy_ok(x, y, z)) h_outside();
    for (k = 0; k < 2; k++) {
        hu32 pm;
        h_side(k);
        pm = h_alloc(64, 8);
        if (fnf) fobj(k, pm, 16);
        if (k == H_REF) { ref_begin(); ref_a(0, pm); ref_ai(1, x); ref_ai(2, y); ref_ai(3, z); ref_call(vram); }
        else if (fnf) fnf(h_ptr(pm), x, y, z);
        else fnl(h_ptr(pm), x, y, z);
    }
}
static void t_mtxScaleF(int i) { xyz_mtx_case(0x150A7CB0, math_mtxScaleF, 0, 1.0e4f, 0); }
static void t_mtxTranslateF(int i) { xyz_mtx_case(0x150A7DA0, math_mtxTranslateF, 0, 1.0e4f, 0); }
static void t_mtxRotateRPYF(int i) { xyz_mtx_case(0x150A8050, math_mtxRotateRPYF, 0, 720.0f, 0); }
static void t_mtxScale(int i) { xyz_mtx_case(0x150A7C10, 0, math_mtxScale, 32767.0f, 1); }
static void t_mtxTranslate(int i) { xyz_mtx_case(0x150A7D00, 0, math_mtxTranslate, 32767.0f, 1); }
static void t_mtxRotateRPY(int i) { xyz_mtx_case(0x150A7DF0, 0, math_mtxRotateRPY, 720.0f, 2); }

static void t_mtxRotScaleF(int i) {
    float rx = h_f32(720.0f), ry = h_f32(720.0f), rz = h_f32(720.0f);
    float sx = h_f32(100.0f), sy = h_f32(100.0f), sz = h_f32(100.0f);
    int k;
    h_case("r=%s %s %s s=%s %s %s", h_fs(rx), h_fs(ry), h_fs(rz), h_fs(sx), h_fs(sy), h_fs(sz));
    for (k = 0; k < 2; k++) {
        hu32 pm;
        h_side(k);
        pm = h_alloc(64, 8);
        fobj(k, pm, 16);
        if (k == H_REF) {
            ref_begin(); ref_a(0, pm); ref_ai(1, rx); ref_ai(2, ry); ref_ai(3, rz);
            ref_stackf(16, sx); ref_stackf(20, sy); ref_stackf(24, sz);
            ref_call(0x150A9B0C);
        } else {
            math_mtxRotScaleF(h_ptr(pm), rx, ry, rz, sx, sy, sz);
        }
    }
}

static void t_mtxIdentity(int i) {
    int k;
    h_case("(no input)");
    for (k = 0; k < 2; k++) {
        hu32 pm;
        h_side(k);
        pm = h_alloc(64, 8);
        if (k == H_REF) { ref_begin(); ref_a(0, pm); ref_call(0x150A7B80); }
        else math_mtxIdentity(h_ptr(pm));
    }
}

static void t_guMtxIdentF(int i) {
    int k;
    h_case("(no input)");
    for (k = 0; k < 2; k++) {
        hu32 pm;
        h_side(k);
        pm = h_alloc(64, 8);
        fobj(k, pm, 16);
        if (k == H_REF) { ref_begin(); ref_a(0, pm); ref_call(0x150A7BC0); }
        else guMtxIdentF(h_ptr(pm));
    }
}

/* ------------------------------------------------------------------ float to fixed point */
static void f2l_case(hu32 vram, void (*f)(float (*)[4], Mtx *)) {
    float m[16];
    int k;
    for (k = 0; k < 16; k++) m[k] = h_f32(32767.0f);
    h_case("mf=%s", mtxs(m));
    for (k = 0; k < 16; k++)
        if (!fix_ok(m[k])) h_outside();
    for (k = 0; k < 2; k++) {
        hu32 pf, pl;
        h_side(k);
        pf = h_alloc(64, 8); pl = h_alloc(64, 8);
        fobj(k, pf, 16);
        wmtxf_copy(pf, m);
        if (k == H_REF) { ref_begin(); ref_a(0, pf); ref_a(1, pl); ref_call(vram); }
        else f(h_ptr(pf), h_ptr(pl));
    }
}
static void t_guMtxF2L(int i) { f2l_case(0x150A7790, guMtxF2L); }
static void t_guMtxF2L2(int i) { f2l_case(0x151EFD00, guMtxF2L2); }

static void t_mtxFToLInPlace(int i) {
    /* count >= 1: the original is a do-while loop (count 0 would convert 2^32 matrices); both callers check it */
    s32 count = 1 + (s32)(h_rand() % 4), k, j;
    float m[4][16];
    for (j = 0; j < 4; j++)
        for (k = 0; k < 16; k++) m[j][k] = h_f32(32767.0f);
    h_case("count=%d mf=%s %s %s %s", count, count > 0 ? mtxs(m[0]) : "", count > 1 ? mtxs(m[1]) : "",
           count > 2 ? mtxs(m[2]) : "", count > 3 ? mtxs(m[3]) : "");
    for (j = 0; j < count; j++)
        for (k = 0; k < 15; k++)
            if ((k & 3) != 3 && !fix_ok(m[j][k])) h_outside(); /* the last column is not converted */
    for (k = 0; k < 2; k++) {
        hu32 p;
        h_side(k);
        p = h_alloc(64 * 4, 8);
        for (j = 0; j < 4; j++) wmtxf_copy(p + j * 64, m[j]);
        if (k == H_REF) { ref_begin(); ref_a(0, p); ref_a(1, (hu32)count); ref_call(0x150A9984); }
        else math_mtxFToLInPlace(h_ptr(p), count);
    }
}

void fuzz_family(void) {
    h_run("math_sin", t_sin);
    h_run("math_cos", t_cos);
    h_run("math_random", t_random);
    h_run("math_randomU8", t_randomU8);
    h_run("math_randomFloat", t_randomFloat);
    h_run("math_seedRandom", t_seedRandom);
    h_run("math_distance3D", t_distance3D);
    h_run("math_distance2D", t_distance2D);
    h_run("math_cross3", t_cross3);
    h_run("math_dot3", t_dot3);
    h_run("math_length3", t_length3);
    h_run("math_transformPoint", t_transformPoint);
    h_run("math_transformPointW", t_transformPointW);
    h_run("math_mtxMulF", t_mtxMulF);
    h_run("math_mtxScaleF", t_mtxScaleF);
    h_run("math_mtxTranslateF", t_mtxTranslateF);
    h_run("math_mtxRotateRPYF", t_mtxRotateRPYF);
    h_run("math_mtxRotScaleF", t_mtxRotScaleF);
    h_run("math_mtxIdentity", t_mtxIdentity);
    h_run("math_mtxScale", t_mtxScale);
    h_run("math_mtxTranslate", t_mtxTranslate);
    h_run("math_mtxFToLInPlace", t_mtxFToLInPlace);
    h_run("guMtxF2L", t_guMtxF2L);
    h_run("guMtxF2L2", t_guMtxF2L2);
    h_run("guMtxIdentF", t_guMtxIdentF);
    h_run("math_mtxRotateRPY", t_mtxRotateRPY);
}
