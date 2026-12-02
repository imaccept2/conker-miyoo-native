/* The conversions under test (port/tests/f2i/build.py compiles this file like game code: the game's flags,
 * through port/tools/f2i_rewrite.py). No headers: the game's flags include -nostdinc. */

unsigned char  cv_u8_f32(float x)  { return x; }
unsigned short cv_u16_f32(float x) { return x; }
unsigned int   cv_u32_f32(float x) { return x; }
signed char    cv_s8_f32(float x)  { return x; }
short          cv_s16_f32(float x) { return x; }
int            cv_s32_f32(float x) { return x; }
unsigned char  cv_u8_f64(double x)  { return x; }
unsigned short cv_u16_f64(double x) { return x; }
unsigned int   cv_u32_f64(double x) { return x; }
signed char    cv_s8_f64(double x)  { return x; }
short          cv_s16_f64(double x) { return x; }
int            cv_s32_f64(double x) { return x; }

/* GCC's fixed-point form: (int)(x * 2^n) is one vcvt.s32.f32 with #n */
#define Q(n, k) int cv_s32_f32_q##n(float x) { return (int)(x * k); }
Q(1, 2.0f) Q(2, 4.0f) Q(5, 32.0f) Q(8, 256.0f) Q(12, 4096.0f) Q(16, 65536.0f) Q(24, 16777216.0f)
Q(31, 2147483648.0f) Q(32, 4294967296.0f)
#undef Q

/* One conversion written as the instruction GCC emits, with r0-r3, ip, lr, the APSR flags and the FPSCR flags
 * set around it. out[]: r0, r1, r2, r3, ip, lr, APSR, FPSCR, the result (s14). */
#define REGS(name, setup, insn)                                                                              \
    void name(unsigned int lo, unsigned int hi, unsigned int nzcv, unsigned int *out) {                       \
        __asm__ volatile("vmov s15, %[lo]\n\tvmov s10, %[lo]\n\tvmov s11, %[hi]\n\t" setup                     \
                         "vmrs r0, fpscr\n\tbic r0, r0, #0xF0000000\n\torr r0, r0, %[n]\n\tvmsr fpscr, r0\n\t"   \
                         "mov r0, #0x10\n\tmov r1, #0x11\n\tmov r2, #0x12\n\tmov r3, #0x13\n\t"                \
                         "mov ip, #0x1C\n\tmov lr, #0x1E\n\tmsr APSR_nzcvq, %[n]\n" insn                        \
                         "\tstr r0, [%[o]]\n\tstr r1, [%[o], #4]\n\tstr r2, [%[o], #8]\n\tstr r3, [%[o], #12]\n\t" \
                         "str ip, [%[o], #16]\n\tstr lr, [%[o], #20]\n\tmrs r0, APSR\n\tstr r0, [%[o], #24]\n\t" \
                         "vmrs r0, fpscr\n\tstr r0, [%[o], #28]\n\tvmov r0, s14\n\tstr r0, [%[o], #32]\n"        \
                         : : [lo] "r"(lo), [hi] "r"(hi), [n] "r"(nzcv), [o] "r"(out)                            \
                         : "r0", "r1", "r2", "r3", "ip", "lr", "s10", "s11", "s14", "s15", "cc", "memory");    \
    }
REGS(rg_s32_f32, "", "\tvcvt.s32.f32\ts14, s15\n")
REGS(rg_u32_f32, "", "\tvcvt.u32.f32\ts14, s15\n")
REGS(rg_s32_f64, "", "\tvcvt.s32.f64\ts14, d5\n")
REGS(rg_u32_f64, "", "\tvcvt.u32.f64\ts14, d5\n")
REGS(rg_s32_f32_q16, "vmov s14, %[lo]\n\t", "\tvcvt.s32.f32\ts14, s14, #16\n")
/* conditional: runs only when Z is clear; s14 keeps 0xDEAD0000 otherwise */
REGS(rg_ne_u32_f32, "movw r0, #0\n\tmovt r0, #0xDEAD\n\tvmov s14, r0\n\t", "\tvcvtne.u32.f32\ts14, s15\n")

/* integer to float (only vcvt.f32.u32 is rewritten; the other forms already match) */
float  ci_f32_u32(unsigned int x)   { return x; }
float  ci_f32_u16(unsigned short x) { return x; }
float  ci_f32_u8(unsigned char x)   { return x; }
float  ci_f32_s32(int x)            { return x; }
float  ci_f32_s16(short x)          { return x; }
double ci_f64_u32(unsigned int x)   { return x; }
double ci_f64_u16(unsigned short x) { return x; }
double ci_f64_s32(int x)            { return x; }
/* GCC's fixed-point forms (vcvt.f32.[su]32 #n): a division or a multiplication by a power of two */
float  ci_f32_u32_d16(unsigned int x) { return x / 65536.0f; }
float  ci_f32_s32_d16(int x)          { return x / 65536.0f; }
float  ci_f32_u32_m8(unsigned int x)  { return x * (1.0f / 256.0f); }
float  ci_f32_s32_m8(int x)           { return x * (1.0f / 256.0f); }
REGS(rg_f32_u32, "", "\tvcvt.f32.u32\ts14, s15\n")
REGS(rg_ne_f32_u32, "movw r0, #0\n\tmovt r0, #0xDEAD\n\tvmov s14, r0\n\t", "\tvcvtne.f32.u32\ts14, s15\n")

/* variable shifts (port/tools/f2i_rewrite.py rewrite_shifts): MIPS uses the count's low 5 bits (6 for 64-bit) */
int sh_sll(int x, int n) { return x << n; }
int sh_sra(int x, int n) { return x >> n; }
unsigned int sh_srl(unsigned int x, int n) { return x >> n; }
int sh_orr(int a, int x, int n) { return a | (x << n); }
int sh_add(int a, unsigned int x, int n) { return a + (x >> n); }
int sh_sub(int a, int x, int n) { return a - (x >> n); }
int sh_mvn(int x, int n) { return ~(x << n); }
int sh_bic(int a, int n) { return a & ~(1 << n); }
int sh_tst(int a, int n) { return (a & (1 << n)) != 0; }
int sh_cmp(int a, int x, int n) { return a < (x << n); }
int sh_sel(int a, int x, int n) { return a > 0 ? a | (x << n) : a; }
long long sh_dsll(long long x, int n) { return x << n; }
long long sh_dsra(long long x, int n) { return x >> n; }
unsigned long long sh_dsrl(unsigned long long x, int n) { return x >> n; }
/* registers and flags around a rewritten shift: out[] r0, r1, r2, r3, ip, lr, APSR */
#define SHREGS(name, insn)                                                                                    \
    void name(unsigned int x, unsigned int n, unsigned int nzcv, unsigned int *out) {                         \
        __asm__ volatile("mov r1, %[x]\n\tmov r2, %[n]\n\tmov r0, #0x10\n\tmov r3, #0x13\n\tmov ip, #0x1C\n\t"   \
                         "mov lr, #0x1E\n\tmsr APSR_nzcvq, %[f]\n" insn                                          \
                         "\tstr r0, [%[o]]\n\tstr r1, [%[o], #4]\n\tstr r2, [%[o], #8]\n\tstr r3, [%[o], #12]\n\t" \
                         "str ip, [%[o], #16]\n\tstr lr, [%[o], #20]\n\tmrs r0, APSR\n\tstr r0, [%[o], #24]\n"   \
                         : : [x] "r"(x), [n] "r"(n), [f] "r"(nzcv), [o] "r"(out)                                \
                         : "r0", "r1", "r2", "r3", "ip", "lr", "cc", "memory");                                 \
    }
SHREGS(rs_lsl, "\tlsl\tr1, r1, r2\n")
SHREGS(rs_cmp, "\tcmp\tr1, r1, lsl r2\n")
SHREGS(rs_orrne, "\torrne\tr0, r1, r3, asr r2\n")
