/* IDO's float-to-integer conversions, as the reference runtime executes them: the helpers that
 * port/tools/f2i_rewrite.py calls in place of GCC's saturating vcvt (its docstring has the semantics and the
 * call site). Each gets GCC's result in r0 and the input's bits in r1 (f32) or r1:r2 (f64, low word first),
 * and returns the reference's result in r0. GCC's result is right in range, so a helper only replaces the
 * out-of-range ones. It may change r1 and r2 (the call site saves them) and nothing else: every other
 * register, the APSR flags (restored with msr) and the FPSCR (no VFP instruction here) are kept.
 * __port_ido_fix_f32_u32 is the other direction: the same registers, with the integer in r1 and GCC's float in r0.
 * Checked bit for bit by port/tests/f2i/f2i_test.c. */

__asm__(
    "\t.pushsection .text, \"ax\", %progbits\n"
    "\t.arm\n"
    "\t.syntax unified\n"

    /* s32 from f32, GCC's (int)(x * 2^n) for n = 0..32 (n = 0: the plain conversion). The reference gives
     * 0x7FFFFFFF for NaN and for x * 2^n outside [-2^31, 2^31). GCC already gives 0x7FFFFFFF above the range;
     * below it gives 0x80000000, which is right only for x * 2^n = -2^31 exactly (|x| bits << 1 =
     * (158 - n) << 24); NaN gives 0. */
    "\t.macro port_fix_s32_f32 n\n"
    "\t.global __port_ido_fix_s32_f32_q\\n\n"
    "\t.type __port_ido_fix_s32_f32_q\\n, %function\n"
    "__port_ido_fix_s32_f32_q\\n:\n"
    "\tmrs r2, APSR\n"
    "\tlsl r1, r1, #1\n"                      /* |x| bits << 1 */
    "\tcmp r0, #0x80000000\n"
    "\tbeq 1f\n"
    "\tcmp r1, #0xFF000000\n"                 /* NaN: above the infinity */
    "\tmvnhi r0, #0x80000000\n"
    "\tmsr APSR_nzcvqg, r2\n"
    "\tbx lr\n"
    "1:\tcmp r1, #((158 - \\n) << 24)\n"     /* exactly -2^31 after scaling: GCC's result stays */
    "\tmvnne r0, #0x80000000\n"
    "\tmsr APSR_nzcvqg, r2\n"
    "\tbx lr\n"
    "\t.size __port_ido_fix_s32_f32_q\\n, . - __port_ido_fix_s32_f32_q\\n\n"
    "\t.endm\n"
    "\t.irp n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32\n"
    "\tport_fix_s32_f32 \\n\n"
    "\t.endr\n"

    /* u32 from f32: x in (-1, 2^31) gives trunc(x) (GCC's result), [-2^31, -1] gives 0xFFFFFFFF, the rest
     * (x >= 2^31, x < -2^31, the infinities, NaN) 0x7FFFFFFF. */
    "\t.global __port_ido_fix_u32_f32\n"
    "\t.type __port_ido_fix_u32_f32, %function\n"
    "__port_ido_fix_u32_f32:\n"
    "\tmrs r2, APSR\n"
    "\tcmp r1, #0x4F000000\n"
    "\tblo 9f\n"                              /* +0 <= x < 2^31 */
    "\tcmp r1, #0x80000000\n"
    "\tblo 7f\n"                              /* x >= 2^31, +inf, +NaN */
    "\tlsl r1, r1, #1\n"                      /* negative: |x| bits << 1 */
    "\tcmp r1, #0x7F000000\n"
    "\tblo 9f\n"                              /* -1 < x <= -0: GCC's 0 */
    "\tcmp r1, #0x9E000000\n"
    "\tmvnls r0, #0\n"                        /* -2^31 <= x <= -1 */
    "\tbls 9f\n"
    "7:\tmvn r0, #0x80000000\n"
    "9:\tmsr APSR_nzcvqg, r2\n"
    "\tbx lr\n"
    "\t.size __port_ido_fix_u32_f32, . - __port_ido_fix_u32_f32\n"

    /* s32 from f64: x in [-2^31, 2^31) gives trunc(x), the rest 0x7FFFFFFF. GCC gives 0x80000000 for
     * x in (-2^31 - 1, -2^31] and below (right only for -2^31: hi 0xC1E00000, lo 0) and 0 for NaN. */
    "\t.global __port_ido_fix_s32_f64\n"
    "\t.type __port_ido_fix_s32_f64, %function\n"
    "__port_ido_fix_s32_f64:\n"
    "\tpush {r3}\n"
    "\tmrs r3, APSR\n"
    "\tcmp r0, #0x80000000\n"
    "\tbeq 1f\n"
    "\tcmp r0, #0\n"
    "\tbne 9f\n"
    "\tlsl r2, r2, #1\n"                      /* zero: NaN if |x| > inf */
    "\tcmp r1, #0\n"
    "\torrne r2, r2, #1\n"                    /* the low word's bits in bit 0 */
    "\tcmn r2, #0x00200000\n"                 /* carry: r2 >= 0xFFE00000; hi: above the infinity */
    "\tmvnhi r0, #0x80000000\n"
    "\tb 9f\n"
    "1:\teor r2, r2, #0xC1000000\n"
    "\teor r2, r2, #0x00E00000\n"
    "\torrs r2, r2, r1\n"                     /* zero only for exactly -2^31 */
    "\tmvnne r0, #0x80000000\n"
    "9:\tmsr APSR_nzcvqg, r3\n"
    "\tpop {r3}\n"
    "\tbx lr\n"
    "\t.size __port_ido_fix_s32_f64, . - __port_ido_fix_s32_f64\n"

    /* u32 from f64: x in (-1, 2^31) gives trunc(x) (GCC's result), [-2147483648.5, -1] gives 0xFFFFFFFF
     * (the reference's cvt.w.d range starts at -2147483648.5), the rest 0x7FFFFFFF. */
    "\t.global __port_ido_fix_u32_f64\n"
    "\t.type __port_ido_fix_u32_f64, %function\n"
    "__port_ido_fix_u32_f64:\n"
    "\tpush {r3, r4}\n"
    "\tmrs r3, APSR\n"
    "\tcmp r2, #0\n"
    "\tblt 2f\n"
    "\tmovw r4, #0\n"
    "\tmovt r4, #0x41E0\n"
    "\tcmp r2, r4\n"
    "\tmvnhs r0, #0x80000000\n"               /* x >= 2^31, +inf, +NaN */
    "\tb 9f\n"
    "2:\tmovw r4, #0\n"
    "\tmovt r4, #0xBFF0\n"
    "\tcmp r2, r4\n"
    "\tblo 9f\n"                              /* -1 < x <= -0: GCC's 0 */
    "\tmovw r4, #0\n"
    "\tmovt r4, #0xC1E0\n"
    "\tcmp r2, r4\n"
    "\tcmpeq r1, #0x00100000\n"               /* (hi, lo) against -2147483648.5 */
    "\tmvnls r0, #0\n"
    "\tmvnhi r0, #0x80000000\n"               /* below it, -inf, -NaN */
    "9:\tmsr APSR_nzcvqg, r3\n"
    "\tpop {r3, r4}\n"
    "\tbx lr\n"
    "\t.size __port_ido_fix_u32_f64, . - __port_ido_fix_u32_f64\n"

    /* f32 from u32 (vcvt.f32.u32, r2 = its fixed-point n, 0 for the plain form): IDO's cvt.s.w, then add.s 2^32
     * when the sign bit is set, both rounding to nearest; GCC's single rounding is right below 2^31. The scale
     * 2^-n is exact (the value is at least 2^31 * 2^-32), so it is taken off the exponent. */
    "\t.global __port_ido_fix_f32_u32\n"
    "\t.type __port_ido_fix_f32_u32, %function\n"
    "__port_ido_fix_f32_u32:\n"
    "\tpush {r3}\n"
    "\tmrs r3, APSR\n"
    "\tcmp r1, #0\n"
    "\tbge 9f\n"
    "\tvpush {d0}\n"
    "\tvmov s0, r1\n"
    "\tvcvt.f32.s32 s0, s0\n"               /* cvt.s.w: x - 2^32, rounded */
    "\tmovw r0, #0\n"
    "\tmovt r0, #0x4F80\n"
    "\tvmov s1, r0\n"
    "\tvadd.f32 s0, s0, s1\n"               /* add.s 2^32, rounded again */
    "\tvmov r0, s0\n"
    "\tvpop {d0}\n"
    "\tsub r0, r0, r2, lsl #23\n"
    "9:\tmsr APSR_nzcvqg, r3\n"
    "\tpop {r3}\n"
    "\tbx lr\n"
    "\t.size __port_ido_fix_f32_u32, . - __port_ido_fix_f32_u32\n"
    "\t.popsection\n"
);
