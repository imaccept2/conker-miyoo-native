/* The float-to-integer conversions of the hand-written routines (port/hasm), shared by every rewrite.
 *
 * In range they are the FPU's: cvt.w.s rounds in the current mode (the game keeps round to nearest, ties to even),
 * trunc.w.s truncates, floor.w.s rounds down. Out of range or NaN the VR4300 raises an unimplemented-operation
 * exception; the reference runtime gives 0x7FFFFFFF there for cvt.w.s and trunc.w.s (its chosen VR4300 answer,
 * rt/recomp.h), where an ARM conversion saturates (0x80000000 below, 0 for NaN). floor.w.s the reference converts
 * with a plain C cast, so on its ARM host it saturates: floor_w_s does the same, written out so that it does not
 * rest on an undefined C conversion.
 */
#ifndef PORT_HASM_FPCONV_H
#define PORT_HASM_FPCONV_H

extern float rintf(float);
extern float floorf(float);

/* the s32 range: -2^31 <= x < 2^31 (false for NaN) */
static inline int fpconv_in_range(f32 x) { return x >= -2147483648.0f && x < 2147483648.0f; }

/* cvt.w.s */
static inline s32 cvt_w_s(f32 x) { return fpconv_in_range(x) ? (s32)rintf(x) : 0x7FFFFFFF; }

/* trunc.w.s */
static inline s32 trunc_w_s(f32 x) { return fpconv_in_range(x) ? (s32)x : 0x7FFFFFFF; }

/* floor.w.s */
static inline s32 floor_w_s(f32 x) {
    f32 f = floorf(x);
    if (fpconv_in_range(f)) return (s32)f;
    if (f != f) return 0;
    return f < 0.0f ? (s32)0x80000000 : 0x7FFFFFFF;
}

#endif
