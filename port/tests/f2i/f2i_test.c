/* tools/miyoo/f2i-test.sh [F2I_CASES=n]: the port's float-to-integer conversions (port/tests/f2i/f2i_cases.c, built
 * like game code) against IDO 5.3's code for each conversion run with the reference runtime's own instruction
 * macros (recomp.h from ~/.cache/conker-ref, mounted read only), bit for bit, over edge and random inputs; and the
 * integer-to-float direction and the variable shifts (sllv/srav/srlv and ll.c's 64-bit ones) the same way. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "recomp.h"

/* IDO 5.3 -O2 -g3 -mips2 (-O1, -O3 and -g run the same steps), written as the recompiler writes it. */
typedef union { float fl; double d; uint32_t u32l; uint64_t u64; } freg;

/* (u32)x, f32: cfc1/ctc1 round-to-zero, cvt.w.s, the FCSR flag test (0x78), the 2^31 retry, -1 for negatives */
static uint32_t ido_u32_f32(float f12) {
    gpr t6, v0, at;
    freg f4;
    t6 = get_cop1_cs();
    v0 = 1;
    set_cop1_cs(v0);
    at = 0x4F000000;
    f4.u32l = CVT_W_S(f12);
    v0 = get_cop1_cs();
    v0 = v0 & 0x78;
    if (v0 == 0) {
        v0 = (int32_t)f4.u32l;
        if ((int32_t)v0 < 0) goto L_neg;
        goto L_end;
    }
    f4.u32l = at;
    v0 = 1;
    f4.fl = f12 - f4.fl;
    set_cop1_cs(v0);
    f4.u32l = CVT_W_S(f4.fl);
    v0 = get_cop1_cs();
    v0 = v0 & 0x78;
    if (v0 != 0) goto L_neg;
    v0 = (int32_t)f4.u32l;
    at = 0x80000000;
    v0 = v0 | at;
    goto L_end;
L_neg:
    v0 = (gpr)-1;
L_end:
    set_cop1_cs(t6);
    return (uint32_t)v0;
}

/* (u32)x, f64: the same with cvt.w.d and sub.d of 2^31 (at = 0x41E00000 in $f5, 0 in $f4) */
static uint32_t ido_u32_f64(double f12) {
    gpr t6, v0, at;
    freg f4;
    int32_t w;
    t6 = get_cop1_cs();
    v0 = 1;
    set_cop1_cs(v0);
    at = 0x41E00000;
    w = CVT_W_D(f12);
    v0 = get_cop1_cs();
    v0 = v0 & 0x78;
    if (v0 == 0) {
        v0 = w;
        if ((int32_t)v0 < 0) goto L_neg;
        goto L_end;
    }
    f4.u64 = (uint64_t)(uint32_t)at << 32;
    v0 = 1;
    f4.d = f12 - f4.d;
    set_cop1_cs(v0);
    w = CVT_W_D(f4.d);
    v0 = get_cop1_cs();
    v0 = v0 & 0x78;
    if (v0 != 0) goto L_neg;
    v0 = w;
    at = 0x80000000;
    v0 = v0 | at;
    goto L_end;
L_neg:
    v0 = (gpr)-1;
L_end:
    set_cop1_cs(t6);
    return (uint32_t)v0;
}

/* signed: trunc.w.s / trunc.w.d, mfc1, then sll/sra 24 or 16 for s8 and s16; unsigned narrow: andi 0xFF/0xFFFF */
static int32_t ido_s32_f32(float x) { return (int32_t)TRUNC_W_S(x); }
static int32_t ido_s32_f64(double x) { return (int32_t)TRUNC_W_D(x); }
static int32_t sx(int32_t v, int b) { return (int32_t)((uint32_t)v << (32 - b)) >> (32 - b); }

/* fixed point: lui/mtc1 2^n, mul.s, trunc.w.s */
static int32_t ido_s32_f32_q(float x, int n) {
    freg k;
    k.u32l = (uint32_t)(127 + n) << 23;
    return (int32_t)TRUNC_W_S(MUL_S(x, k.fl));
}

/* integer to float. u32 (u8 and u16 after andi): mtc1, cvt.s.w, bgez, add.s 2^32 (lui at, 0x4F80); to f64 cvt.d.w
 * and add.d 2^32 (0x41F00000 in $f7). s32 (s16 after sll/sra): cvt.s.w or cvt.d.w alone. */
static float ido_f32_u32(uint32_t a0) {
    freg f4, f6;
    float f0;
    f4.u32l = a0;
    f0 = CVT_S_W(f4.u32l);
    if ((int32_t)a0 >= 0) return f0;
    f6.u32l = 0x4F800000;
    f0 = f0 + f6.fl;
    return f0;
}
static double ido_f64_u32(uint32_t a0) {
    freg f6;
    double f0 = CVT_D_W(a0);
    if ((int32_t)a0 >= 0) return f0;
    f6.u64 = 0x41F00000ull << 32;
    f0 = f0 + f6.d;
    return f0;
}

float ci_f32_u32(unsigned), ci_f32_u16(unsigned short), ci_f32_u8(unsigned char), ci_f32_s32(int), ci_f32_s16(short);
double ci_f64_u32(unsigned), ci_f64_u16(unsigned short), ci_f64_s32(int);
float ci_f32_u32_d16(unsigned), ci_f32_s32_d16(int), ci_f32_u32_m8(unsigned), ci_f32_s32_m8(int);
void rg_f32_u32(unsigned, unsigned, unsigned, unsigned *), rg_ne_f32_u32(unsigned, unsigned, unsigned, unsigned *);
enum { I_F32_U32, I_F32_U16, I_F32_U8, I_F32_S32, I_F32_S16, I_F64_U32, I_F64_U16, I_F64_S32, I_U32_D16, I_S32_D16,
       I_U32_M8, I_S32_M8, NI };
static const char *IN[NI] = {"f32 from u32", "f32 from u16", "f32 from u8", "f32 from s32", "f32 from s16",
                             "f64 from u32", "f64 from u16", "f64 from s32", "f32 from u32 / 2^16",
                             "f32 from s32 / 2^16", "f32 from u32 * 2^-8", "f32 from s32 * 2^-8"};
static long ifails[NI], itested;
static char ifirst[NI][160];

/* variable shifts as the recompiler writes sllv, srav, srlv and (ll.c, -mips3) dsllv, dsrav, dsrlv */
static int32_t r_sllv(gpr x, gpr n) { return S32(x << (n & 31)); }
static int32_t r_srav(gpr x, gpr n) { return S32(SIGNED((gpr)(int64_t)(int32_t)x) >> (n & 31)); }
static int32_t r_srlv(gpr x, gpr n) { return S32(U32(x) >> (n & 31)); }
static int64_t r_dsllv(gpr x, gpr n) { return (int64_t)(x << (n & 63)); }
static int64_t r_dsrav(gpr x, gpr n) { return SIGNED(x) >> (n & 63); }
static uint64_t r_dsrlv(gpr x, gpr n) { return x >> (n & 63); }
int sh_sll(int, int), sh_sra(int, int), sh_orr(int, int, int), sh_add(int, unsigned, int), sh_sub(int, int, int),
    sh_mvn(int, int), sh_bic(int, int), sh_tst(int, int), sh_cmp(int, int, int), sh_sel(int, int, int);
unsigned sh_srl(unsigned, int);
long long sh_dsll(long long, int), sh_dsra(long long, int);
unsigned long long sh_dsrl(unsigned long long, int);
void rs_lsl(unsigned, unsigned, unsigned, unsigned *), rs_cmp(unsigned, unsigned, unsigned, unsigned *),
     rs_orrne(unsigned, unsigned, unsigned, unsigned *);
enum { H_SLL, H_SRA, H_SRL, H_ORR, H_ADD, H_SUB, H_MVN, H_BIC, H_TST, H_CMP, H_SEL, H_DSLL, H_DSRA, H_DSRL, NH };
static const char *HN[NH] = {"x << n", "x >> n (s32)", "x >> n (u32)", "a | x << n", "a + (x >> n)", "a - (x >> n)",
                             "~(x << n)", "a & ~(1 << n)", "a & (1 << n) != 0", "a < x << n", "a > 0 ? a | x << n : a",
                             "x << n (s64)", "x >> n (s64)", "x >> n (u64)"};
static long hfails[NH], htested;
static char hfirst[NH][160];

static void test_shift(uint32_t a, uint32_t x, uint64_t xx, uint32_t n) {
    uint64_t got[NH] = {(uint32_t)sh_sll(x, n), (uint32_t)sh_sra(x, n), sh_srl(x, n), (uint32_t)sh_orr(a, x, n),
                        (uint32_t)sh_add(a, x, n), (uint32_t)sh_sub(a, x, n), (uint32_t)sh_mvn(x, n),
                        (uint32_t)sh_bic(a, n), (uint32_t)sh_tst(a, n), (uint32_t)sh_cmp(a, x, n),
                        (uint32_t)sh_sel(a, x, n), (uint64_t)sh_dsll(xx, n), (uint64_t)sh_dsra(xx, n),
                        sh_dsrl(xx, n)};
    uint64_t want[NH] = {(uint32_t)r_sllv(x, n), (uint32_t)r_srav(x, n), (uint32_t)r_srlv(x, n),
                         a | (uint32_t)r_sllv(x, n), a + (uint32_t)r_srlv(x, n), a - (uint32_t)r_srav(x, n),
                         ~(uint32_t)r_sllv(x, n), a & ~(uint32_t)r_sllv(1, n), (a & (uint32_t)r_sllv(1, n)) != 0,
                         (int32_t)a < r_sllv(x, n), (int32_t)a > 0 ? a | (uint32_t)r_sllv(x, n) : a,
                         (uint64_t)r_dsllv(xx, (int32_t)n), (uint64_t)r_dsrav(xx, (int32_t)n),
                         r_dsrlv(xx, (int32_t)n)};
    int k;
    for (k = 0; k < NH; k++)
        if (got[k] != want[k] && hfails[k]++ == 0)
            snprintf(hfirst[k], 160, "%s (a 0x%x x 0x%llx n %u): port 0x%llx, reference 0x%llx", HN[k], a,
                     (unsigned long long)(k >= H_DSLL ? xx : x), n, (unsigned long long)got[k],
                     (unsigned long long)want[k]);
    htested++;
}

static long test_shift_regs(void) {
    long bad = 0;
    uint32_t n, f, o[7], x = 0x9234567B;
    for (n = 0; n < 256; n += 7)
        for (f = 0; f < 16; f++) {
            uint32_t nzcv = f << 28, k = n & 31, b = x << k, r = x - b;
            uint32_t cmpf = (r >> 31) << 31 | (r == 0) << 30 | (x >= b) << 29 | (((x ^ b) & (x ^ r)) >> 31) << 28;
            uint32_t want[3][7] = {{0x10, x << k, n, 0x13, 0x1C, 0x1E, nzcv},
                                   {0x10, x, n, 0x13, 0x1C, 0x1E, cmpf},
                                   {(nzcv >> 30) & 1 ? 0x10 : x | (0x13 >> k), x, n, 0x13, 0x1C, 0x1E, nzcv}};
            void (*fn[3])(unsigned, unsigned, unsigned, unsigned *) = {rs_lsl, rs_cmp, rs_orrne};
            int t, i;
            for (t = 0; t < 3; t++) {
                fn[t](x, n, nzcv, o);
                o[6] &= 0xF0000000;
                for (i = 0; i < 7; i++)
                    if (o[i] != want[t][i]) {
                        if (bad++ < 4)
                            printf("FAIL shift regs form %d n=%u nzcv=%x: word %d is %08x, want %08x\n", t, n, f, i,
                                   o[i], want[t][i]);
                        break;
                    }
            }
        }
    return bad;
}

unsigned char  cv_u8_f32(float);  unsigned short cv_u16_f32(float);  unsigned int cv_u32_f32(float);
signed char    cv_s8_f32(float);  short          cv_s16_f32(float);  int          cv_s32_f32(float);
unsigned char  cv_u8_f64(double); unsigned short cv_u16_f64(double); unsigned int cv_u32_f64(double);
signed char    cv_s8_f64(double); short          cv_s16_f64(double); int          cv_s32_f64(double);
int cv_s32_f32_q1(float), cv_s32_f32_q2(float), cv_s32_f32_q5(float), cv_s32_f32_q8(float), cv_s32_f32_q12(float),
    cv_s32_f32_q16(float), cv_s32_f32_q24(float), cv_s32_f32_q31(float), cv_s32_f32_q32(float);
void rg_s32_f32(unsigned, unsigned, unsigned, unsigned *), rg_u32_f32(unsigned, unsigned, unsigned, unsigned *),
     rg_s32_f64(unsigned, unsigned, unsigned, unsigned *), rg_u32_f64(unsigned, unsigned, unsigned, unsigned *),
     rg_s32_f32_q16(unsigned, unsigned, unsigned, unsigned *), rg_ne_u32_f32(unsigned, unsigned, unsigned, unsigned *);

static const struct { const char *name; int (*port)(float); int n; } QS[] = {
    {"s32.f32 #1", cv_s32_f32_q1, 1}, {"s32.f32 #2", cv_s32_f32_q2, 2}, {"s32.f32 #5", cv_s32_f32_q5, 5},
    {"s32.f32 #8", cv_s32_f32_q8, 8}, {"s32.f32 #12", cv_s32_f32_q12, 12}, {"s32.f32 #16", cv_s32_f32_q16, 16},
    {"s32.f32 #24", cv_s32_f32_q24, 24}, {"s32.f32 #31", cv_s32_f32_q31, 31}, {"s32.f32 #32", cv_s32_f32_q32, 32},
};
#define NQ ((int)(sizeof QS / sizeof QS[0]))
enum { U8, U16, U32, S8, S16, S32, NK };
static const char *KN[NK] = {"u8", "u16", "u32", "s8", "s16", "s32"};
static long fails[2][NK], qfails[NQ], tested[2];
static char first[2][NK][160], qfirst[NQ][160];

static uint64_t rs = 0x9E3779B97F4A7C15ull;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }
static float bf(uint32_t b) { freg r; r.u32l = b; return r.fl; }
static double bd(uint64_t b) { freg r; r.u64 = b; return r.d; }
static uint32_t fb(float f) { freg r; r.fl = f; return r.u32l; }
static uint64_t db(double d) { freg r; r.d = d; return r.u64; }

static void note(long *f, char *msg, const char *what, uint64_t in, uint32_t got, uint32_t want) {
    if ((*f)++ == 0)
        snprintf(msg, 160, "%s(0x%llx): port 0x%08x, reference 0x%08x", what, (unsigned long long)in, got, want);
}

static void test_f32(uint32_t b) {
    float x = bf(b);
    uint32_t u = ido_u32_f32(x);
    int32_t s = ido_s32_f32(x);
    uint32_t got[NK] = {cv_u8_f32(x), cv_u16_f32(x), cv_u32_f32(x), (uint32_t)(int32_t)cv_s8_f32(x),
                        (uint32_t)(int32_t)cv_s16_f32(x), (uint32_t)cv_s32_f32(x)};
    uint32_t want[NK] = {u & 0xFF, u & 0xFFFF, u, (uint32_t)sx(s, 8), (uint32_t)sx(s, 16), (uint32_t)s};
    int k;
    for (k = 0; k < NK; k++)
        if (got[k] != want[k]) note(&fails[0][k], first[0][k], KN[k], b, got[k], want[k]);
    for (k = 0; k < NQ; k++) {
        uint32_t g = (uint32_t)QS[k].port(x), w = (uint32_t)ido_s32_f32_q(x, QS[k].n);
        if (g != w) note(&qfails[k], qfirst[k], QS[k].name, b, g, w);
    }
    tested[0]++;
}

static void test_i2f(uint32_t x) {
    uint64_t got[NI] = {fb(ci_f32_u32(x)), fb(ci_f32_u16((unsigned short)x)), fb(ci_f32_u8((unsigned char)x)),
                        fb(ci_f32_s32((int)x)), fb(ci_f32_s16((short)x)), db(ci_f64_u32(x)),
                        db(ci_f64_u16((unsigned short)x)), db(ci_f64_s32((int)x)), fb(ci_f32_u32_d16(x)),
                        fb(ci_f32_s32_d16((int)x)), fb(ci_f32_u32_m8(x)), fb(ci_f32_s32_m8((int)x))};
    uint64_t want[NI] = {fb(ido_f32_u32(x)), fb(ido_f32_u32(x & 0xFFFF)), fb(ido_f32_u32(x & 0xFF)),
                         fb(CVT_S_W(x)), fb(CVT_S_W((uint32_t)sx((int32_t)x, 16))), db(ido_f64_u32(x)),
                         db(ido_f64_u32(x & 0xFFFF)), db(CVT_D_W(x)), fb(DIV_S(ido_f32_u32(x), 65536.0f)),
                         fb(DIV_S(CVT_S_W(x), 65536.0f)), fb(MUL_S(ido_f32_u32(x), 1.0f / 256.0f)),
                         fb(MUL_S(CVT_S_W(x), 1.0f / 256.0f))};
    int k;
    for (k = 0; k < NI; k++)
        if (got[k] != want[k] && ifails[k]++ == 0)
            snprintf(ifirst[k], 160, "%s(0x%08x): port 0x%llx, reference 0x%llx", IN[k], x,
                     (unsigned long long)got[k], (unsigned long long)want[k]);
    itested++;
}

static void test_f64(uint64_t b) {
    double x = bd(b);
    uint32_t u = ido_u32_f64(x);
    int32_t s = ido_s32_f64(x);
    uint32_t got[NK] = {cv_u8_f64(x), cv_u16_f64(x), cv_u32_f64(x), (uint32_t)(int32_t)cv_s8_f64(x),
                        (uint32_t)(int32_t)cv_s16_f64(x), (uint32_t)cv_s32_f64(x)};
    uint32_t want[NK] = {u & 0xFF, u & 0xFFFF, u, (uint32_t)sx(s, 8), (uint32_t)sx(s, 16), (uint32_t)s};
    int k;
    for (k = 0; k < NK; k++)
        if (got[k] != want[k]) note(&fails[1][k], first[1][k], KN[k], b, got[k], want[k]);
    tested[1]++;
}

/* registers and flags around one rewritten instruction, every NZCV combination */
static long test_regs(void) {
    static const float xs[] = {1.5f, -1.5f, -0.5f, 3e9f, -3e9f, 5e9f, 65535.9f, -2147483648.0f};
    long bad = 0;
    int i, f, z;
    for (i = 0; i < (int)(sizeof xs / sizeof xs[0]); i++)
        for (f = 0; f < 16; f++) {
            uint32_t nzcv = (uint32_t)f << 28, o[9], want, t;
            uint64_t d = db((double)xs[i]);
            uint32_t ix = fb(xs[i]) ^ 0x80000081u;  /* an integer for the int -> float forms (sign bit flipped) */
            struct { const char *name; void (*fn)(unsigned, unsigned, unsigned, unsigned *); uint32_t lo, hi, want; } c[8] = {
                {"s32.f32", rg_s32_f32, fb(xs[i]), 0, (uint32_t)ido_s32_f32(xs[i])},
                {"u32.f32", rg_u32_f32, fb(xs[i]), 0, ido_u32_f32(xs[i])},
                {"s32.f64", rg_s32_f64, (uint32_t)d, (uint32_t)(d >> 32), (uint32_t)ido_s32_f64((double)xs[i])},
                {"u32.f64", rg_u32_f64, (uint32_t)d, (uint32_t)(d >> 32), ido_u32_f64((double)xs[i])},
                {"s32.f32 #16", rg_s32_f32_q16, fb(xs[i]), 0, (uint32_t)ido_s32_f32_q(xs[i], 16)},
                {"vcvtne u32.f32", rg_ne_u32_f32, fb(xs[i]), 0, 0},
                {"f32.u32", rg_f32_u32, ix, 0, fb(ido_f32_u32(ix))},
                {"vcvtne f32.u32", rg_ne_f32_u32, ix, 0, 0},
            };
            z = (nzcv >> 30) & 1;
            c[5].want = z ? 0xDEAD0000u : ido_u32_f32(xs[i]);
            c[7].want = z ? 0xDEAD0000u : fb(ido_f32_u32(ix));
            for (t = 0; t < 8; t++) {
                c[t].fn(c[t].lo, c[t].hi, nzcv, o);
                want = c[t].want;
                if (o[0] != 0x10 || o[1] != 0x11 || o[2] != 0x12 || o[3] != 0x13 || o[4] != 0x1C || o[5] != 0x1E ||
                    (o[6] & 0xF0000000) != nzcv || (o[7] & 0xF0000000) != nzcv || o[8] != want) {
                    if (bad++ < 4)
                        printf("FAIL regs %s x=%g nzcv=%x: r0-r3 %x %x %x %x ip %x lr %x apsr %08x fpscr %08x res %08x"
                               " (want %08x)\n", c[t].name, xs[i], f, o[0], o[1], o[2], o[3], o[4], o[5], o[6], o[7],
                               o[8], want);
                }
            }
        }
    return bad;
}

int main(void) {
    static const double anchors[] = {
        0, 0.5, 1, 1.5, 2, 127, 128, 255, 256, 32767, 32768, 65535, 65536, 8388608, 16777216,
        2147483520.0, 2147483647.0, 2147483647.5, 2147483648.0, 2147483648.5, 2147483649.0, 4294967295.0,
        4294967296.0, 4294967297.0, 1e10, 1e20, 3.4028234663852886e38, 1.1754943508222875e-38, 1e-45};
    long cases = getenv("F2I_CASES") ? atol(getenv("F2I_CASES")) : 4000000;
    long i, total = 0, regs;
    int a, s, k, q, d;
    /* edge inputs: each anchor and its negative, 64 ulps either way, scaled by 2^-n for the fixed-point forms */
    for (a = 0; a < (int)(sizeof anchors / sizeof anchors[0]); a++)
        for (s = 0; s < 2; s++)
            for (q = 0; q <= 32; q++) {
                double v = (s ? -anchors[a] : anchors[a]) * ldexp(1.0, -q);
                uint32_t fbits = fb((float)v);
                uint64_t dbits = db(v);
                for (d = -64; d <= 64; d++) {
                    test_f32(fbits + d);
                    if (q == 0) {
                        test_f64(dbits + d);
                        test_f64(db(v + d * 0.25));
                        test_f64(db((double)bf(fbits + d)));
                    }
                }
            }
    {
        static const uint32_t sp32[] = {0x7F800000, 0xFF800000, 0x7FC00000, 0xFFC00000, 0x7F800001, 0xFF800001,
                                        0x7FFFFFFF, 0xFFFFFFFF, 0x00000001, 0x80000001, 0x007FFFFF, 0x807FFFFF};
        static const uint64_t sp64[] = {0x7FF0000000000000ull, 0xFFF0000000000000ull, 0x7FF8000000000000ull,
                                        0xFFF8000000000000ull, 0x7FF0000000000001ull, 0xFFF0000000000001ull,
                                        0x7FF0000100000000ull, 0x7FFFFFFFFFFFFFFFull, 0xFFFFFFFFFFFFFFFFull,
                                        0x0000000000000001ull, 0x8000000000000001ull, 0xC1E0000000100000ull,
                                        0xC1E0000000100001ull, 0xC1E00000000FFFFFull, 0xC1E0000000000001ull};
        for (i = 0; i < (long)(sizeof sp32 / sizeof sp32[0]); i++) test_f32(sp32[i]);
        for (i = 0; i < (long)(sizeof sp64 / sizeof sp64[0]); i++) test_f64(sp64[i]);
    }
    /* random inputs: any bit pattern, and values spread over +-2^34 */
    for (i = 0; i < cases; i++) {
        uint64_t r = rnd();
        double v = ldexp((double)(int64_t)rnd(), -29 - (int)(r & 31));
        test_f32((uint32_t)r);
        test_f32(fb((float)v));
        test_f64(rnd());
        test_f64(db(v));
    }
    for (d = 0; d < 2; d++)
        for (k = 0; k < NK; k++) {
            printf("%s %s.f%s: %ld of %ld differ%s%s\n", fails[d][k] ? "FAIL" : "PASS", KN[k], d ? "64" : "32",
                   fails[d][k], tested[d], fails[d][k] ? "; first " : "", first[d][k]);
            total += fails[d][k];
        }
    for (k = 0; k < NQ; k++) {
        printf("%s %s: %ld of %ld differ%s%s\n", qfails[k] ? "FAIL" : "PASS", QS[k].name, qfails[k], tested[0],
               qfails[k] ? "; first " : "", qfirst[k]);
        total += qfails[k];
    }
    /* integer to float: the rounding ties above 2^31 and 2^24, the ends of each type, then any 32-bit value */
    for (i = 0; i < 4096; i++)
        for (d = -3; d <= 3; d++) {
            test_i2f(0x80000000u + (uint32_t)i * 256 + 128 + d);
            test_i2f(0xFFFFFFFFu - (uint32_t)i * 256 - 128 + d);
            test_i2f(0x01000000u + (uint32_t)i * 2 + 1 + d);
            test_i2f((uint32_t)i + d);
            test_i2f(0x7FFFFFFFu - (uint32_t)i + d);
            test_i2f(0x80000000u + (uint32_t)i + d);
            test_i2f(0xFFFF8000u + (uint32_t)i + d);
        }
    for (i = 0; i < cases; i++) test_i2f((uint32_t)rnd());
    for (k = 0; k < NI; k++) {
        printf("%s %s: %ld of %ld differ%s%s\n", ifails[k] ? "FAIL" : "PASS", IN[k], ifails[k], itested,
               ifails[k] ? "; first " : "", ifirst[k]);
        total += ifails[k];
    }
    /* variable shifts: every count 0..255 and some beyond, random operands */
    for (i = 0; i < cases / 200 + 64; i++) {
        uint32_t a = (uint32_t)rnd(), x = (uint32_t)rnd(), n;
        uint64_t xx = rnd();
        if (i < 64) a = (uint32_t)i - 32, x = 1u << (i & 31) | (i & 32 ? 0x80000000u : 0), xx = x | (uint64_t)a << 32;
        for (n = 0; n < 256; n++) test_shift(a, x, xx, n);
        for (n = 0; n < 8; n++) test_shift(a, x, xx, (uint32_t)rnd());
    }
    for (k = 0; k < NH; k++) {
        printf("%s %s: %ld of %ld differ%s%s\n", hfails[k] ? "FAIL" : "PASS", HN[k], hfails[k], htested,
               hfails[k] ? "; first " : "", hfirst[k]);
        total += hfails[k];
    }
    regs = test_shift_regs();
    printf("%s registers and flags around rewritten shifts (3 forms x 37 counts x 16 NZCV): %ld bad\n",
           regs ? "FAIL" : "PASS", regs);
    total += regs;
    regs = test_regs();
    printf("%s registers and flags around the rewritten instruction (8 forms x 8 inputs x 16 NZCV): %ld bad\n",
           regs ? "FAIL" : "PASS", regs);
    printf(total || regs ? "F2I TEST FAILED\n" : "F2I TEST OK\n");
    return total || regs ? 1 : 0;
}
