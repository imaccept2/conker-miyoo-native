/* The differential test's interface for the per-family test files (compiled with the game's flags and headers, so
 * this header uses no host headers). harness_rt.c implements it.
 *
 * Each test is a case function, run h_cases() times by h_run(name, fn) with the case's index. One case:
 *   h_case("x=%s", h_fs(x));       describe the input (printf-style)
 *   h_side(H_REF);                 the N64 memory reset for the original: arena filled with 0xA5, h_alloc reset
 *     ... write the inputs in the original's layout (N64 words as host words: h_w32/h_wf), set registers ...
 *     ref_begin(); ref_a(0, p); ref_call(0x150A7B80);
 *   h_side(H_NEW);                 the same for the rewrite (the arena again 0xA5, h_alloc gives the same addresses)
 *     ... write the inputs in native layout, call the rewrite ...
 *   h_cmp_u32("ret", ref, new);    compare results (floats by bits: h_cmp_f32)
 * When the case function returns, the harness compares the arena (every byte either side wrote) and, for the first
 * cases of each function, all the N64 RAM outside it, and tallies the case (a case that never reached
 * h_side(H_NEW) is not counted). A crash on either side fails the case; a call to a stand-in (a routine this
 * program does not have) stops the function with ERROR.
 * The arena and the RAM are compared after the original's copy is turned into native layout object by object
 * (h_obj): words are the same in both layouts, halfwords and bytes of a word sit at (offset ^ 2) and (offset ^ 3)
 * in the original's memory.
 */
#ifndef HASM_FUZZ_HARNESS_H
#define HASM_FUZZ_HARNESS_H

typedef unsigned int hu32;
typedef int hs32;
typedef unsigned long long hu64;

#define H_ARENA 0x80300000u    /* inputs and outputs of the cases (N64 RAM the game's heap uses; empty here) */
#define H_ARENA_SIZE 0x40000u
#define H_REF 0
#define H_NEW 1

/* ---- functions and cases */
void h_run(const char *name, void (*case_fn)(int i)); /* run a function's cases (unless HASM_FUZZ_ONLY skips it) */
int h_cases(void);                                /* the number of cases to run per function */
void h_case(const char *fmt, ...);                /* start a case; the arguments describe its input */
void h_edge(void);                                /* this case's input is an edge case (denormal, huge, inf, NaN) */
void h_outside(void);                             /* ... outside the routine's domain (e.g. a fixed-point conversion
                                                     out of range): reported as a class of its own */
void h_side(int side);
int h_case_failed(void);
void h_note(const char *fmt, ...);                /* a line printed once with the function's result */

/* ---- comparisons (fail the case on difference) */
void h_cmp_u32(const char *what, hu32 ref, hu32 nat);
void h_cmp_f32(const char *what, float ref, float nat);
void h_cmp_u64(const char *what, hu64 ref, hu64 nat);
void h_obj(hu32 addr, hu32 size, const char *layout); /* an object in N64 RAM; layout: 'w' word, 'f' float, 'p'
                                                   pointer (4 bytes), 'h' 2, 'b' 1, 'd' 8 bytes, each optionally
                                                   followed by a count ("f3h2b4"), repeated to fill size. A difference
                                                   between two NaNs in an 'f' field counts as "NaN payload only".
                                                   Call it on the original's side, before writing inputs into the
                                                   object: one outside the arena is reset to its initial value */
void h_ignore(hu32 addr, hu32 size);               /* not compared this case (checked by the test itself) */

/* ---- N64 RAM (both sides see the same addresses) */
void *h_ptr(hu32 addr);
hu32 h_addr(const void *p);
hu32 h_alloc(hu32 size, hu32 align);              /* a block of the arena (the same address on both sides) */
void h_w32(hu32 addr, hu32 v);                     /* a word, the same in both layouts */
void h_wf(hu32 addr, float v);
hu32 h_r32(hu32 addr);
float h_rf(hu32 addr);
void h_w16n(hu32 addr, unsigned short v, int side); /* a halfword in the given side's layout */
void h_w8n(hu32 addr, unsigned char v, int side);
void h_to_ref(hu32 addr, hu32 size, const char *layout); /* native layout -> the original's, in place (an involution) */

/* ---- the recompiled original */
void ref_begin(void);                              /* fresh registers; $sp in the reference stack */
void ref_a(int i, hu32 v);                         /* $a0..$a3 (sign-extended like the N64's registers) */
void ref_af(int i, float v);                       /* $f12, $f14 */
void ref_ai(int i, float v);                       /* a float in $a<i> (o32: floats after an integer argument) */
void ref_f(int reg, float v);                      /* any FPR (single; odd ones are separate registers, FR=1) */
void ref_stack(int off, hu32 v);                   /* the word at $sp + off (off >= 16: arguments 5 and on) */
void ref_stackf(int off, float v);
void ref_call(hu32 vram);
hu32 ref_v0(void);
hu64 ref_r(int reg);                                /* any GPR, 64 bits */
float ref_f0(void);

/* ---- inputs */
hu32 h_rand(void);
hu64 h_rand64(void);
int h_chance(int percent);
float h_f32(float scale);                          /* a float: mostly |x| <= scale or 0; some edge values (h_edge) */
float h_f32n(float scale);                         /* never an edge value */
float h_f32e(void);                                /* always an edge value (marks the case) */
float h_f32lo(float lo, float hi);                 /* uniform in [lo, hi] */
hs32 h_s32(hs32 scale);                            /* mostly |v| <= scale; some full-range and limit values (h_edge) */
float h_fbits(hu32 u);
hu32 h_bits(float f);
const char *h_fs(float f);                         /* "1.5(3FC00000)": a float for a description (ring of buffers) */

/* ---- output */
int h_printf(const char *fmt, ...);
int h_sprintf(char *buf, const char *fmt, ...);
void h_unexpected(const char *name);               /* a stand-in was called: aborts the case */

/* each family's test file defines this: runs all its functions */
void fuzz_family(void);

#endif
