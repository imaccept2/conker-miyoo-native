/* C rewrites of the hand-written script interpreter and drawing helpers:
 *   game/Script/ScriptInterp/scriptinterp.s  script_runTask and its native routines (D_800886A4)
 *   game/Script/TaskExit/taskexit.s          script_exitTask
 *   game/Shadow/ShadowFaces/shadowfaces.s    shadow_projectLevelFaces, shadow_projectPropFaces
 *   game/Effects/StarField/starfield.s       effect_drawStarField
 *   game/Effects/ObjectList/quadfxdraw.s     effect_drawQuadFx and its labels
 *   game/Effects/Greyscale/greyscale.s       colourfb_toGreyscale
 *   game/Prop/WaveVertices/wavevertices.s    prop_waveVertices and its four variants
 *   game/Libc/FillBytes/fillbytes.s          libc_fillBytes
 * Each routine follows its assembly operation by operation; see port/hasm/math.c for the rules. Display-list
 * words keep the N64's values (a 64-bit `sd` writes w0 from the high half); vertices are native structures. The
 * assembly writes some of them through an uncached address (| 0x20000000, | 0xA0000000): the C uses the cached one.
 */
#include <ultra64.h>
#include "structs.h"
#include "conker/actor.h"
#include "conker/anim.h"
#include "conker/camera.h"
#include "conker/collision.h"
#include "conker/effect.h"
#include "conker/env.h"
#include "conker/game.h"
#include "conker/gfx.h"
#include "conker/math.h"
#include "conker/particle.h"
#include "conker/script.h"
#include "conker/shadow.h"
#include "conker/sprite.h"
#include "conker/view.h"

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

#include "hasm_fpconv.h" /* cvt_w_s, trunc_w_s: the FPU's conversions, out of range as the reference runtime gives them */

static Gfx *gfx_put(Gfx *g, u32 w0, u32 w1) {
    g->words.w0 = w0;
    g->words.w1 = w1;
    return g + 1;
}
/* sd of a display-list word pair: the N64 stores the high half first */
static void gfx_put64(Gfx *g, u64 v) {
    g->words.w0 = (u32)(v >> 32);
    g->words.w1 = (u32)v;
}

/* ================================================================== game/Script/ScriptInterp/scriptinterp.s
 * A task (IdRecord) is one allocation: the 0x20-byte header (its u16 fields converted to host order by
 * script_loadTask; NextTaskPtr/PrevTaskPtr are written by C), the script code and the data section exactly as
 * loaded from the ROM (big-endian), then the BSS (script_allocTaskBss: zeroed, written by the interpreter and
 * read by C through script_getTaskBss: native).
 *
 * The code is a stream of halfwords. A command halfword: bits 0-5 the opcode, bit 6 "the first immediate operand
 * is a 32-bit one", bits 13-15, 10-12 and 7-9 the kinds of operands 1, 2 and 3; D_80087358[opcode] is the number
 * of operands + 1. Each operand is one halfword (two for a long immediate). Kinds: 0 a word of the current frame
 * of the interpreter's stack (s4 + offset), 1 a word of the BSS (s2 + offset), 2 an address in the data section
 * (s3 + offset; its value is the offset), 3, 4 and 6 an immediate (6 also selects a native call), 5 the result
 * register D_800D3848. Jumps and calls take offsets from the task's start.
 *
 * Byte order: every word or halfword the interpreter reads from or writes to the task's image (from the end of
 * the header to the BSS: the code, the data section, immediates) is big-endian (PORT_BE16 / PORT_BE32, stored
 * back byte-swapped); the interpreter's stack, the BSS and the result register are native.
 */
extern s32 D_800D3844;        /* words pushed since the last call: gScriptCmdWordCount takes it at the next call */
extern s32 D_800D3848;        /* the result register: a native call's or a return command's value */
extern s32 D_800D384C;        /* set to &D_800D3848 whenever the result register is named or written */
extern u8 D_800D3860[0x6000]; /* the interpreter's stack: from D_800D3860 + 0x17FC downwards */

#define SCRIPT_STACK_TOP ((u32)D_800D3860 + 0x17FC)

/* The task's image as loaded from the ROM: [start, start + size) is big-endian. */
typedef struct ScriptImage {
    u32 start;
    u32 size;
} ScriptImage;

static int script_inImage(const ScriptImage *img, u32 addr) { return addr - img->start < img->size; }

/* lhu / lh / lw / sw on the task's memory */
static u32 script_lhu(const ScriptImage *img, u32 addr) {
    if (script_inImage(img, addr)) {
        return PORT_BE16(addr);
    }
    return *(u16 *)addr;
}
static s32 script_lh(const ScriptImage *img, u32 addr) { return (s16)script_lhu(img, addr); }
static s32 script_lw(const ScriptImage *img, u32 addr) {
    if (script_inImage(img, addr)) {
        return (s32)PORT_BE32(addr);
    }
    return *(s32 *)addr;
}
/* lwl + lwr: a 32-bit immediate on a halfword boundary */
static s32 script_lwImm(const ScriptImage *img, u32 addr) {
    return (s32)((script_lhu(img, addr) << 16) | script_lhu(img, addr + 2));
}
static void script_sw(const ScriptImage *img, u32 addr, s32 value) {
    if (script_inImage(img, addr)) {
        *(u32 *)addr = __builtin_bswap32((u32)value);
    } else {
        *(s32 *)addr = value;
    }
}

/* div: quotient (lo) and remainder (hi). A zero divisor does not trap: the VR4300 gives a quotient of -1 (dividend
 * >= 0) or 1 and the dividend as the remainder; 0x80000000 / -1 gives 0x80000000, remainder 0. */
static s32 mips_divLo(s32 a, s32 b) {
    if (b == 0) {
        return a >= 0 ? -1 : 1;
    }
    if (a == (s32)0x80000000 && b == -1) {
        return a;
    }
    return a / b;
}
static s32 mips_divHi(s32 a, s32 b) {
    if (b == 0) {
        return a;
    }
    if (a == (s32)0x80000000 && b == -1) {
        return 0;
    }
    return a % b;
}

/* ------------------------------------------------------------------ the native routines (D_800886A4)
 * Each is called with the interpreter's stack pointer: the pushed words, the last pushed first. */
typedef s32 (*ScriptNative)(s32 *rec);

/* .L150AE140, the tail of func_150AE0F8 / .L150AE108 / .L150AE118 / .L150AE12C: bits 12-15 of the record's
 * first word pick a handler of `table` (0: none, the result is 0), called with the word's other bits as the id. */
static s32 script_dispatch(s32 (**table)(), s32 *rec, s32 withArg) {
    s32 word = rec[0];
    u32 cls = ((u32)word & 0xF000) >> 12;
    if (cls == 0) {
        return 0;
    }
    if (withArg) { /* the query and command tables: (id, arg, cmd) */
        return table[cls - 1](word & 0xFFFF0FFF, rec[1], (ScriptCmd *)rec);
    }
    return table[cls - 1](word & 0xFFFF0FFF, (ScriptCmd *)rec);
}

static s32 script_nativeStart(s32 *rec) { return script_dispatch(gScriptStartHandlers, rec, 0); }     /* func_150AE0F8 */
static s32 script_nativeEnd(s32 *rec) { return script_dispatch(gScriptEndHandlers, rec, 0); }         /* .L150AE108 */
static s32 script_nativeQuery(s32 *rec) { return script_dispatch(gScriptQueryHandlers, rec, 1); }     /* .L150AE118 */
static s32 script_nativeCommand(s32 *rec) { return script_dispatch(gScriptCommandHandlers, rec, 1); } /* .L150AE12C */

/* func_150AE194: a random number below rec[0] (divu; a zero divisor leaves the dividend in hi) */
static s32 script_nativeRandom(s32 *rec) {
    u32 n = (u32)rec[0];
    u32 r = math_random();
    if (n == 0) {
        return (s32)r;
    }
    return (s32)(r % n);
}

/* func_150AE1B0 */
static s32 script_nativeFrameSteps(s32 *rec) { return gFrameSteps; }

/* func_150AE1F4: a count-up timer step */
static s32 script_nativeCountUp(s32 *rec) {
    s32 t2 = rec[0];
    s32 t3 = t2 + gFrameSteps;
    if (t2 < 0 && t3 >= 0) {
        return 0;
    }
    if (t2 == 0) {
        return 1;
    }
    return t3;
}

/* func_150AE234: a count-down timer step */
static s32 script_nativeCountDown(s32 *rec) {
    s32 t2 = rec[0];
    s32 t3 = t2 - gFrameSteps;
    if (t2 >= 2 && t3 < 2) {
        return 1;
    }
    if (t2 == 1) {
        return 0;
    }
    return t3;
}

/* func_150AE1C0: 16.16 product (dmult, dsrlv 16; the caller keeps the low word) */
static s32 script_nativeFixedMul(s32 *rec) { return (s32)(u32)((u64)((s64)rec[0] * (s64)rec[1]) >> 16); }

/* func_150AE1DC: 16.16 quotient (dsll 16, ddiv; a zero divisor gives -1, or 1 for a negative dividend) */
static s32 script_nativeFixedDiv(s32 *rec) {
    s64 a = (s64)rec[0] * 65536;
    s64 b = rec[1];
    if (b == 0) {
        return a >= 0 ? -1 : 1;
    }
    return (s32)(a / b);
}

static s32 script_nativeAlwaysTrue0(s32 *rec) { return script_alwaysTrue0((s32)(u32)rec); }
static s32 script_nativeAlwaysTrue1(s32 *rec) { return script_alwaysTrue1((s32)(u32)rec); }
static s32 script_nativeAlwaysTrue2(s32 *rec) { return script_alwaysTrue2((s32)(u32)rec); }
static s32 script_nativeAlwaysTrue13(s32 *rec) { return script_alwaysTrue13((s32)(u32)rec); }

/* D_800886A4 (entry 14 is 0) */
static ScriptNative const sScriptNatives[15] = {
    script_nativeAlwaysTrue0, script_nativeAlwaysTrue1, script_nativeAlwaysTrue2, script_nativeStart,
    script_nativeEnd,         script_nativeQuery,       script_nativeCommand,     script_nativeRandom,
    script_nativeFrameSteps,  script_nativeCountUp,     script_nativeCountDown,   script_nativeFixedMul,
    script_nativeFixedDiv,    script_nativeAlwaysTrue13, NULL,
};

/* The body of script_runTask, label by label (the jump tables become switches; the registers keep their names). */
static void script_interpret(IdRecord *node, s32 mode) {
    ScriptImage img;
    u32 s0 = (u32)node;              /* the task */
    u32 s1;                          /* the script position */
    u32 s2 = s0 + node->BssOffset;   /* the BSS */
    u32 s3 = s0 + node->DataOffset;  /* the data section */
    u32 s4, s5;                      /* frame and stack pointers (the interpreter's stack) */
    u32 s6 = 0;                      /* the long-immediate flag of the command */
    u32 t7, op, t8;                  /* the command halfword, its opcode, D_80087358[opcode] */
    u32 a1;                          /* the first operand's kind */
    u32 a2 = 0, a3 = 0, t0 = 0;      /* the operands' addresses */
    s32 t2 = 0, t3 = 0, t4 = 0;      /* the operands' values */

    img.start = s0 + 0x20;
    img.size = (u32)node->BssOffset - 0x20;
    s5 = SCRIPT_STACK_TOP;
    s4 = s5;
    a1 = (u32)mode << 2;
    gScriptCmdWordCount = 0;
    D_800D3844 = 0;
    switch (mode) { /* jtbl_800885C0 */
        case TASK_ENTRY_START: s1 = s0 + 0x20; break;              /* .L150ADB90 */
        case TASK_ENTRY_INIT: s1 = s0 + node->InitOffset; break;   /* .L150ADB98 */
        case TASK_ENTRY_RUN: s1 = s0 + node->RunOffset; break;     /* .L150ADBA4 */
        case TASK_ENTRY_PURGE: s1 = s0 + node->PurgeOffset; break; /* .L150ADBB0 */
        case TASK_ENTRY_DONE: s1 = s0 + node->DoneOffset; break;   /* .L150ADBBC */
        default: __builtin_trap();                                 /* past the jump table */
    }

fetch: /* .L150ADBC4 */
    t7 = script_lhu(&img, s1);
    s1 += 2;
    op = t7 & 0x3F;
    if (op == 0 || op > 30) {
        __builtin_trap(); /* D_80088628 has 31 entries and entry 0 is 0: the N64 jumps to address 0 or into data */
    }
    t8 = D_80087358[op];
    if (t8 == 1) {
        goto dispatch;
    }
    a1 = (t7 & 0xE000) >> 13;
    s6 = (t7 & 0x40) >> 6;
    t2 = 6; /* the srlv shift count: what operand 1 of kind 5 leaves in t2 */
    switch (a1) { /* jtbl_800885D4 */
        case 0: goto op1Frame;
        case 1: goto op1Bss;
        case 2: goto op1Data;
        case 5: goto op1Result;
        case 7: goto op2Frame; /* past the table: jtbl_800885F0[0] */
        default: goto op1Imm;  /* 3, 4, 6 */
    }
op1Imm: /* .L150ADC2C */
    a2 = s1;
    if (s6 == 0) {
        s1 += 2;
        t2 = script_lh(&img, a2);
    } else {
        t2 = script_lwImm(&img, a2);
        s1 += 4;
        s6 = 0;
    }
    goto op1Done;
op1Result: /* .L150ADC58 */
    a2 = (u32)&D_800D3848;
    s1 += 2;
    D_800D384C = (s32)a2;
    goto op1Done;
op1Frame: /* .L150ADC74 */
    t2 = script_lh(&img, s1);
    s1 += 2;
    a2 = s4 + (u32)t2;
    t2 = script_lw(&img, a2);
    goto op1Done;
op1Bss: /* .L150ADC88 */
    t2 = script_lh(&img, s1);
    s1 += 2;
    a2 = s2 + (u32)t2;
    t2 = script_lw(&img, a2);
    goto op1Done;
op1Data: /* .L150ADC9C */
    t2 = script_lh(&img, s1);
    s1 += 2;
    a2 = s3 + (u32)t2;
op1Done: /* .L150ADCA8 */
    if (t8 == 2) {
        goto dispatch;
    }
    t4 = 8;
    switch ((t7 & 0x1C00) >> 10) { /* jtbl_800885F0 */
        case 0: goto op2Frame;
        case 1: goto op2Bss;
        case 2: goto op2Data;
        case 5: goto op2Result;
        case 7: goto op3Frame; /* past the table: jtbl_8008860C[0] */
        default: goto op2Imm;
    }
op2Imm: /* .L150ADCD8 */
    a3 = s1;
    if (s6 == 0) {
        s1 += 2;
        t3 = script_lh(&img, a3);
    } else {
        t3 = script_lwImm(&img, a3);
        s1 += 4;
        s6 = 0;
    }
    goto op2Done;
op2Result: /* .L150ADD04 */
    a3 = (u32)&D_800D3848;
    s1 += 2;
    D_800D384C = (s32)a3;
    t3 = D_800D3848;
    goto op2Done;
op2Frame: /* .L150ADD24 */
    t3 = script_lh(&img, s1);
    s1 += 2;
    a3 = s4 + (u32)t3;
    t3 = script_lw(&img, a3);
    goto op2Done;
op2Bss: /* .L150ADD38 */
    t3 = script_lh(&img, s1);
    s1 += 2;
    a3 = s2 + (u32)t3;
    t3 = script_lw(&img, a3);
    goto op2Done;
op2Data: /* .L150ADD4C */
    t3 = script_lh(&img, s1);
    s1 += 2;
    a3 = s3 + (u32)t3;
op2Done: /* .L150ADD58 */
    if (t8 == 3) {
        goto dispatch;
    }
    t4 = 5;
    switch ((t7 & 0x380) >> 7) { /* jtbl_8008860C */
        case 0: goto op3Frame;
        case 1: goto op3Bss;
        case 2: goto op3Data;
        case 5: goto op3Result;
        case 7: __builtin_trap(); /* past the table: D_80088628[0], 0 */
        default: goto op3Imm;
    }
op3Imm: /* .L150ADD88 */
    t0 = s1;
    if (s6 == 0) {
        s1 += 2;
        t4 = script_lh(&img, t0);
    } else {
        t4 = script_lwImm(&img, t0);
        s1 += 4;
        s6 = 0;
    }
    goto dispatch;
op3Result: /* .L150ADDB4 */
    t0 = (u32)&D_800D3848;
    s1 += 2;
    D_800D384C = (s32)t0;
    t4 = D_800D3848;
    goto dispatch;
op3Frame: /* .L150ADDD4 */
    t4 = script_lh(&img, s1);
    s1 += 2;
    t0 = s4 + (u32)t4;
    t4 = script_lw(&img, t0);
    goto dispatch;
op3Bss: /* .L150ADDE8 */
    t4 = script_lh(&img, s1);
    s1 += 2;
    t0 = s2 + (u32)t4;
    t4 = script_lw(&img, t0);
    goto dispatch;
op3Data: /* .L150ADDFC: the assembly reads no offset for this kind: t4 is still 5 */
    s1 += 2;
    t0 = s3 + (u32)t4;
dispatch: /* .L150ADE04 / .L150ADE08: D_80088628[op] (the next halfword, loaded into a0 here, is not used) */
    switch (op) {
        case 1: /* .L150ADE24 */
            t3 = t3 + t4;
            script_sw(&img, a2, t3);
            goto fetch;
        case 2: /* .L150ADE30 */
            t3 = t3 - t4;
            script_sw(&img, a2, t3);
            goto fetch;
        case 3: /* .L150ADE3C */
            t3 = t3 * t4;
            script_sw(&img, a2, t3);
            goto fetch;
        case 4: /* .L150ADE4C */
            t3 = mips_divLo(t3, t4);
            script_sw(&img, a2, t3);
            goto fetch;
        case 5: /* .L150ADE5C */
            t3 = mips_divHi(t3, t4);
            script_sw(&img, a2, t3);
            goto fetch;
        case 6: /* .L150ADE6C */
            t3 = -t3;
            script_sw(&img, a2, t3);
            goto fetch;
        case 7: /* .L150ADE78 */
            t3 = t3 == 0;
            script_sw(&img, a2, t3);
            goto fetch;
        case 8: /* .L150ADE88 */
            t3 = ~t3;
            script_sw(&img, a2, t3);
            goto fetch;
        case 9: /* .L150ADE94 */
            t3 = t3 & t4;
            script_sw(&img, a2, t3);
            goto fetch;
        case 10: /* .L150ADEA0 */
            t3 = t3 | t4;
            script_sw(&img, a2, t3);
            goto fetch;
        case 11: /* .L150ADEAC */
            t3 = t3 ^ t4;
            script_sw(&img, a2, t3);
            goto fetch;
        case 12: /* .L150ADEB8 */
            t3 = (s32)((u32)t3 << (t4 & 31));
            script_sw(&img, a2, t3);
            goto fetch;
        case 13: /* .L150ADEC4 */
            t3 = t3 >> (t4 & 31);
            script_sw(&img, a2, t3);
            goto fetch;
        case 14: /* .L150ADEF4 */
            script_sw(&img, a2, t3);
            goto fetch;
        case 15: /* .L150ADEFC */
            s1 = (u32)t2 + s0;
            goto fetch;
        case 16: /* .L150ADF08 */
            if (t2 == 0) {
                s1 = (u32)t3 + s0;
            }
            goto fetch;
        case 17: /* .L150ADF1C */
            if (t2 != 0) {
                s1 = (u32)t3 + s0;
            }
            goto fetch;
        case 18: /* .L150ADF30 */
            t3 = t3 < t4;
            script_sw(&img, a2, t3);
            goto fetch;
        case 19: /* .L150ADF3C */
            t3 = t4 < t3;
            script_sw(&img, a2, t3);
            goto fetch;
        case 20: /* .L150ADF48 */
            t3 = (t4 < t3) ^ 1;
            script_sw(&img, a2, t3);
            goto fetch;
        case 21: /* .L150ADF58 */
            t3 = (t3 < t4) ^ 1;
            script_sw(&img, a2, t3);
            goto fetch;
        case 22: /* .L150ADF68 */
            t3 = (t3 ^ t4) == 0;
            script_sw(&img, a2, t3);
            goto fetch;
        case 23: /* .L150ADF78 */
            t3 = (t3 ^ t4) != 0;
            script_sw(&img, a2, t3);
            goto fetch;
        case 24: /* .L150ADF88: push (a data-section operand pushes its address) */
            s5 -= 4;
            D_800D3844 = D_800D3844 + 1;
            *(s32 *)s5 = a1 == 2 ? (s32)a2 : t2;
            goto fetch;
        case 25: /* .L150ADFBC: call */
            gScriptCmdWordCount = D_800D3844;
            if (a1 != 6) { /* .L150AE028: the script subroutine at offset t2; the return position is pushed */
                s5 -= 4;
                *(u32 *)s5 = s1;
                D_800D3844 = 0;
                s1 = (u32)t2 + s0;
                goto fetch;
            }
            if ((u32)t2 >= 15 || sScriptNatives[t2] == NULL) {
                __builtin_trap(); /* past D_800886A4, or its last entry, 0 */
            }
            D_800D3844 = 0;
            D_800D3848 = sScriptNatives[t2]((s32 *)s5);
            D_800D384C = (s32)(u32)&D_800D3848;
            goto fetch;
        case 26: /* .L150AE054: return a value */
            D_800D3848 = t2;
            D_800D384C = (s32)(u32)&D_800D3848;
            /* falls through */
        case 28: /* .L150AE070: return */
            s5 = s4;
            s4 = *(u32 *)s5;
            s5 += 4;
            s1 = *(u32 *)s5;
            s5 += 4;
            gScriptCmdWordCount = 0;
            D_800D3844 = 0;
            if ((s32)s5 < (s32)SCRIPT_STACK_TOP) {
                goto fetch;
            }
            return; /* .L150AE0AC */
        case 27: /* .L150AE040: open a frame of t2 bytes */
            s5 -= 4;
            *(u32 *)s5 = s4;
            s4 = s5;
            s5 = s5 - (u32)t2;
            goto fetch;
        case 29: /* .L150ADED0: operand 1 = operand 2's word [operand 3] */
            t4 = (s32)((u32)t4 << 2);
            a3 = a3 + (u32)t4;
            t2 = script_lw(&img, a3);
            script_sw(&img, a2, t2);
            goto fetch;
        case 30: /* .L150ADEE4: operand 2's word [operand 3] = operand 1 */
            t4 = (s32)((u32)t4 << 2);
            a3 = a3 + (u32)t4;
            script_sw(&img, a3, t2);
            goto fetch;
    }
}

/* script_runTask: runs entry `mode` of the task's script. The assembly saves its $sp in gScriptSavedSp so that
 * script_exitTask can return from it out of nested C calls; here gScriptSavedSp holds the address of the jump
 * buffer. The previous value is put back on return (the assembly leaves its own $sp there): a nested run (a
 * handler that loads a task) then leaves the outer run's exit point in place, not a dead frame. */
void script_runTask(IdRecord *node, s32 mode) {
    void *exitPoint[5];
    s32 volatile outer = gScriptSavedSp;

    gScriptSavedSp = (s32)(u32)exitPoint;
    if (__builtin_setjmp(exitPoint) == 0) {
        script_interpret(node, mode);
    }
    gScriptSavedSp = outer;
}

/* ------------------------------------------------------------------ game/Script/TaskExit/taskexit.s */
/* script_exitTask: abandons the running script (jumps to script_runTask's epilogue). With no script running the
 * assembly sets $sp to 0 and crashes. */
void script_exitTask(void) {
    void **exitPoint = (void **)(u32)gScriptSavedSp;

    gScriptSavedSp = 0;
    if (exitPoint == NULL) {
        __builtin_trap();
    }
    __builtin_longjmp(exitPoint, 1);
}

/* ================================================================== game/Shadow/ShadowFaces/shadowfaces.s */
extern s32 gShadowAreaMinX; /* game/Shadow/RealTimeShadow/realtimeshadow.c */
extern s32 gShadowAreaMaxX;
extern s32 gShadowAreaMinZ;
extern s32 gShadowAreaMaxZ;
extern s32 D_800DF0E4; /* the number of props in the list shadow_projectPropFaces reads */

/* What both routines load at entry: the light matrix (12 elements, $f20-$f31), the projection scales ($f16,
 * $f17) and the far and near planes ($f18, $f19). */
typedef struct ShadowProj {
    f32 m0, m1, m2, m4, m5, m6, m8, m9, m10, m12, m13, m14;
    f32 scaleX, scaleY;
    f32 farZ, nearZ;
} ShadowProj;

/* shadow_clipCodeVertex's results: $f13-$f15 and $t3 */
typedef struct ShadowClip {
    f32 x, y, z;
    s32 code;
} ShadowClip;

static void shadow_loadProj(ShadowProj *p, const f32 *mtx) {
    p->scaleX = gShadowProjScaleX;
    p->scaleY = gShadowProjScaleY; /* gShadowProjScaleX + 4 */
    p->farZ = D_800D368C;
    p->nearZ = D_800D3688;
    p->m0 = mtx[0];
    p->m1 = mtx[1];
    p->m2 = mtx[2];
    p->m4 = mtx[4];
    p->m5 = mtx[5];
    p->m6 = mtx[6];
    p->m8 = mtx[8];
    p->m9 = mtx[9];
    p->m10 = mtx[10];
    p->m12 = mtx[12];
    p->m13 = mtx[13];
    p->m14 = mtx[14];
}

/* shadow_clipCodeVertex: the light-space position of the vertex at v (three s16) and its clip code (0x10 near,
 * 0x20 far, 2/8 outside x, 4/1 outside y); the code is also and-ed into *all ($s2). */
static void shadow_clipCodeVertex(const ShadowProj *p, const s16 *v, ShadowClip *out, s32 *all) {
    f32 f1 = (f32)v[0];
    f32 f2 = (f32)v[1];
    f32 f3, f0, f10, f11, f13, f14, f15;
    s32 code;
    s32 c;
    f14 = f1 * p->m2;
    f11 = f1 * p->m0;
    f14 = f14 + p->m14;
    f13 = f2 * p->m6;
    f3 = (f32)v[2];
    f0 = f2 * p->m4;
    f14 = f14 + f13;
    f13 = f3 * p->m10;
    f11 = f11 + p->m12;
    f15 = f14 + f13;
    f10 = f3 * p->m8;
    if (f15 <= p->nearZ) {
        code = 0x10;
    } else if (p->farZ <= f15) {
        code = 0x20;
    } else {
        code = 0;
    }
    /* .L150A61A4 */
    f0 = f11 + f0;
    f14 = f1 * p->m1;
    f13 = f0 + f10;
    f11 = f2 * p->m5;
    c = (s32)f_bits(f13); /* the sign before scaling */
    f14 = f14 + p->m13;
    f13 = f13 * p->scaleX;
    f14 = f14 + f11;
    f10 = f3 * p->m9;
    f0 = __builtin_fabsf(f13);
    f14 = f14 + f10;
    f3 = -f15;
    f14 = f14 * p->scaleY;
    f11 = __builtin_fabsf(f14);
    if (!(f0 <= f3)) {
        code |= c < 0 ? 2 : 8;
    }
    /* .L150A61F4 */
    c = (s32)f_bits(f14);
    if (!(f11 <= f3)) {
        code |= c < 0 ? 4 : 1;
    }
    /* .L150A6208 */
    *all &= code;
    out->x = f13;
    out->y = f14;
    out->z = f15;
    out->code = code;
}

/* The face part of .L150A5CC0 / func_150A5FA4: the triangle's vertices (offsets from `base` for props) are
 * clipped; a plane all three are outside of, or a back face, rejects it; otherwise its three ShadowVtx are written
 * at out. Returns 1 when written. */
static s32 shadow_projectTri(const ShadowProj *p, MeshTri *tri, u32 base, ShadowVtx *out) {
    ShadowClip c0, c1, c2;
    s32 all = 0xFF;
    u32 v0 = (u32)tri->verts[0] + base;
    u32 v1 = (u32)tri->verts[1] + base;
    u32 v2 = (u32)tri->verts[2] + base;
    f32 f0, f1, f2, f3;

    shadow_clipCodeVertex(p, (const s16 *)v0, &c0, &all);
    shadow_clipCodeVertex(p, (const s16 *)v1, &c1, &all);
    shadow_clipCodeVertex(p, (const s16 *)v2, &c2, &all);
    if (all != 0) {
        return 0;
    }
    f0 = c0.x - c1.x;
    f1 = c0.x - c2.x;
    f2 = c0.y - c1.y;
    f3 = c0.y - c2.y;
    f2 = f1 * f2;
    f3 = f3 * f0;
    if (f3 <= f2) {
        return 0;
    }
    out[0].x = c0.x;
    out[0].y = c0.y;
    out[0].z = c0.z;
    out[0].model = (s16 *)v0;
    out[0].unk10 = c0.code;
    out[1].x = c1.x;
    out[1].y = c1.y;
    out[1].z = c1.z;
    out[1].model = (s16 *)v1;
    out[1].unk10 = c1.code;
    out[2].x = c2.x;
    out[2].y = c2.y;
    out[2].z = c2.z;
    out[2].model = (s16 *)v2;
    out[2].unk10 = c2.code;
    return 1;
}

/* The x/z bounds test of a face: gCurMapTriXZBounds entries are {minx, minz, maxx, maxz}. */
static s32 shadow_boundsOverlap(const s16 *b, s32 minX, s32 minZ, s32 maxX, s32 maxZ) {
    if (maxX < b[0]) {
        return 0;
    }
    if (maxZ < b[1]) {
        return 0;
    }
    if (b[2] < minX) {
        return 0;
    }
    if (b[3] < minZ) {
        return 0;
    }
    return 1;
}

/* shadow_projectLevelFaces: projects every face of the bitmap tris[] (up to gShadowFaceBitsEnd) that overlaps the
 * shadow area into out[] (up to end). Returns the end of what was written; a face that fills the buffer is
 * written but not counted. */
ShadowVtx *shadow_projectLevelFaces(u32 *tris, ShadowVtx *out, f32 *mtx, ShadowVtx *end) {
    ShadowProj p;
    u32 *bitsEnd = gShadowFaceBitsEnd;
    const s16 *bounds = (const s16 *)gCurMapTriXZBounds;
    s32 minX = gShadowAreaMinX;
    s32 minZ = gShadowAreaMinZ;
    s32 maxX = gShadowAreaMaxX;
    s32 maxZ = gShadowAreaMaxZ;
    MeshTri *faceTris = gShadowFaceTris;
    s32 face = 0; /* $t6 */
    u32 word, bit;

    shadow_loadProj(&p, mtx);
    for (;;) {
        /* func_150A5C88 */
        if (tris == bitsEnd) {
            return out; /* .L150A5DCC */
        }
        word = *tris++;
        if (word == 0) {
            face += 0x20;
            continue;
        }
        bit = word & 1;
        for (;;) {
            /* .L150A5CA0 */
            word >>= 1;
            if (bit != 0) { /* .L150A5CC0 */
                if (shadow_boundsOverlap(bounds + face * 4, minX, minZ, maxX, maxZ) &&
                    shadow_projectTri(&p, &faceTris[face], 0, out)) {
                    ShadowVtx *next = out + 3;
                    if (!((s32)(u32)next < (s32)(u32)end)) {
                        return out;
                    }
                    out = next;
                }
            }
            /* .L150A5CA8 */
            bit = word & 1;
            if (word == 0) {
                break;
            }
            face++;
        }
        face = (face + 0x20) & 0xFFE0;
    }
}

/* shadow_projectPropFaces: the same for the collision triangles of the D_800DF0E4 props listed in props[] (their
 * vertex offsets are from the prop's block, gObjectBlocks). */
ShadowVtx *shadow_projectPropFaces(u16 *props, ShadowVtx *out, f32 *mtx, ShadowVtx *end) {
    ShadowProj p;
    MeshTri *faceTris = gShadowFaceTris;
    u16 *propsEnd = (u16 *)((u32)props + ((u32)D_800DF0E4 << 1));
    void **blocks = gObjectBlocks;
    const s16 *bounds = (const s16 *)gCurMapTriXZBounds;
    s32 minX = gShadowAreaMinX;
    s32 minZ = gShadowAreaMinZ;
    s32 maxX = gShadowAreaMaxX;
    s32 maxZ = gShadowAreaMaxZ;

    shadow_loadProj(&p, mtx);
    do { /* .L150A5F48 */
        u32 idx = *props++;
        u32 base = (u32)blocks[idx]; /* $gp */
        WorldObject *obj = &db_Object_array[idx];
        s32 tri = obj->firstTri;
        s32 triEnd = obj->numTris + tri;
        do { /* .L150A5F80, func_150A5FA4 */
            if (shadow_boundsOverlap(bounds + tri * 4, minX, minZ, maxX, maxZ) &&
                shadow_projectTri(&p, &faceTris[tri], base, out)) {
                ShadowVtx *next = out + 3;
                if (!((s32)(u32)next < (s32)(u32)end)) {
                    return out; /* func_150A60C4 */
                }
                out = next;
            }
            /* func_150A5F88 */
            tri++;
        } while (tri != triEnd);
    } while (props != propsEnd);
    return out; /* func_150A60C4 */
}

/* ================================================================== game/Effects/StarField/starfield.s */
/* game/Env/Sky/sky.c's Star: a point on a sphere of radius 256 as the high halves of f32s (native halfwords) */
typedef struct StarRec {
    u16 x;
    u16 y;
    u16 z;
    u8 colour;
    u8 brightness;
} StarRec;

#define STAR_COUNT 0x1F40

/* effect_drawStarField: each star in front of the camera (w above 203) and on the view is drawn as four 1x1 fill
 * rectangles whose primitive alphas split its brightness bilinearly. */
Gfx *effect_drawStarField(Gfx *gfx, MtxF viewMtx) {
    const f32 *m = (const f32 *)viewMtx; /* $f0-$f15 */
    StarRec *star = (StarRec *)gSkyData;
    StarRec *starEnd = star + STAR_COUNT;
    RenderView *view = &gViews[gCurrentView];
    f32 f16 = view->halfWidth;
    f32 f17 = view->halfHeight;
    f32 f19 = view->width;
    f32 f20 = view->height;
    f32 f21 = view->left + f16;
    f32 f22 = view->top + f17;
    f32 f18 = 0.0f;
    f32 f31 = bits_f(0x434B0000); /* 203 */
    /* G_SETPRIMCOLOR with the colour of each kind (colour 3 and up: white) */
    u64 fp = 0xFA000000FFFFFF00ull;
    u64 gp = 0xFA000000DAFBDC00ull;
    u64 a2 = 0xFA000000CDD3FF00ull;
    u64 a3 = 0xFA000000FFCDCD00ull;
    u64 v0 = 0x0000400000004000ull; /* one pixel right, both corners */
    u64 v1 = 0x0000000400000004ull; /* one pixel down */

    if ((u32)gfx & 8) {
        gfx_put64(gfx, 0);
        gfx++;
    }
    for (; star != starEnd; star++) {
        /* .L150FB664 */
        f32 f25 = bits_f((u32)star->x << 16);
        f32 f26 = bits_f((u32)star->y << 16);
        f32 f27 = bits_f((u32)star->z << 16);
        f32 f23, f24, f28, f29, f30;
        s32 t4, t5, t6, t7;
        u64 t8, t2;

        f30 = m[3] * f25;
        f23 = m[7] * f26;
        f30 = f30 + f23;
        f23 = m[11] * f27;
        f30 = f30 + f23;
        if (f30 <= f31) {
            continue;
        }
        f28 = m[0] * f25;
        f23 = m[4] * f26;
        f28 = f28 + f23;
        f23 = m[8] * f27;
        f28 = f28 + f23;
        f24 = 1.0f;
        f28 = f28 * f16;
        f24 = f24 / f30;
        f28 = f28 * f24;
        f28 = f28 + f21;
        if (f28 < f18) {
            continue;
        }
        if (f28 >= f19) { /* c.ult.s, bc1f */
            continue;
        }
        f29 = m[1] * f25;
        f23 = m[5] * f26;
        f29 = f29 + f23;
        f23 = m[9] * f27;
        f29 = f29 + f23;
        f29 = f29 * f17;
        f29 = f29 * f24;
        f29 = f22 - f29;
        if (f29 < f18) {
            continue;
        }
        if (f29 >= f20) {
            continue;
        }
        t4 = trunc_w_s(f28);
        t5 = trunc_w_s(f29);
        f25 = (f32)t4;
        f26 = (f32)t5;
        f25 = f28 - f25;
        f23 = 1.0f;
        f26 = f29 - f26;
        f28 = f23 - f25;
        f29 = f23 - f26;
        t6 = t4 + 1;
        t7 = t5 + 1;
        f27 = (f32)(s32)star->brightness;
        if (star->colour == 0) {
            t8 = a3;
        } else if (star->colour == 1) {
            t8 = a2;
        } else if (star->colour == 2) {
            t8 = gp;
        } else {
            t8 = fp;
        }
        /* .L150FB788 */
        f24 = f27 * f29;
        f23 = f24 * f28;
        gfx_put64(&gfx[0], t8 | (u64)(s64)cvt_w_s(f23));
        t2 = (u64)(u32)(0xF6000000u + ((u32)t6 << 14) + ((u32)t7 << 2)) << 32; /* G_FILLRECT */
        t2 = t2 | (u64)(s64)(s32)(((u32)t4 << 14) + ((u32)t5 << 2));
        gfx_put64(&gfx[1], t2);
        f23 = f24 * f25;
        gfx_put64(&gfx[2], t8 | (u64)(s64)cvt_w_s(f23));
        t2 = t2 + v0;
        gfx_put64(&gfx[3], t2);
        f24 = f27 * f26;
        f23 = f24 * f25;
        gfx_put64(&gfx[4], t8 | (u64)(s64)cvt_w_s(f23));
        t2 = t2 + v1;
        gfx_put64(&gfx[5], t2);
        f23 = f24 * f28;
        gfx_put64(&gfx[6], t8 | (u64)(s64)cvt_w_s(f23));
        t2 = t2 - v0;
        gfx_put64(&gfx[7], t2);
        gfx += 8;
    }
    if ((u32)gfx & 8) {
        gfx_put64(gfx, 0);
        gfx++;
    }
    return gfx;
}

/* ================================================================== game/Effects/ObjectList/quadfxdraw.s */
extern u8 gShadowTexBuffer[0x1040]; /* game/Shadow/RealTimeShadow/realtimeshadow.c */

/* The assembly reads the word at &camera_global_Cameras + view * 0x9A0 + 0x5F0 (Camera.SpecialFlags), as if the
 * variable were the array of cameras; it is a pointer to them (at 0x800DBFF0), so on the N64 the word read is
 * another variable's: 0x800DC5E0 (gParticleModelUseCounts[188..189]), 0x800DCF80 (gObjectLists[0][76]),
 * 0x800DD920 (gSpriteTypeFrames[298]) and 0x800DE2C0 (gShadowTexBuffer[0x278..0x27B]) for views 0-3. Returns bit 0
 * of that N64 word, the bit the assembly tests. */
static s32 quadfx_strayCameraFlag(s32 view) {
    switch (view) {
        case 0: return gParticleModelUseCounts[189] & 1;
        case 1: return (s32)((u32)gObjectLists[0][76] & 1);
        case 2: return gSpriteTypeFrames[298] & 1;
        case 3: return gShadowTexBuffer[0x27B] & 1;
    }
    return 0;
}

static void quadfx_putVertex(Vtx *v, s32 x, s32 y, s32 z) {
    v->v.ob[0] = (s16)x;
    v->v.ob[1] = (s16)y;
    v->v.ob[2] = (s16)z;
    v->v.flag = 0;
}

/* effect_drawQuadFx: a camera-facing quad (half size unk92 x unk94), rotated by unk9C and heading, written into
 * this frame's four vertices, with the texture, combine mode, primitive alpha and render mode it needs (each only
 * when it differs from the cached one). */
Gfx *effect_drawQuadFx(Gfx *gfx, QuadFx *fx, s16 viewIndex) {
    QuadFxData *d = &fx->data; /* $s1 */
    u32 t7 = d->flags;
    s32 s2; /* 1: no texture was loaded here (a pipe sync goes before the next mode change) */
    u32 s3, s4;
    f32 f20 = 0.0f, f21 = 0.0f, f22 = 0.0f, f23 = 0.0f;
    f32 f0, f1, f2, f3, f4, f5, f6, f7, f8, f9, f10, f11, f12, f13, f14, f15;
    s32 i0, i1, i2, i3, i4, i5, i6, i7, i8, i9, i10, i11;
    s32 t4, t5, t6;
    u64 t2;
    Vtx *vtx;

    if ((t7 & 0x8000) && quadfx_strayCameraFlag(viewIndex) != 0) {
        return gfx; /* .L150A6F60 */
    }
    { /* .L150A68C4 */
        TextureDesc *desc = gEffectAnimTextures[d->animIndex];
        u32 frame = (u32)(s32)d->frame >> 8; /* lh, srl */
        s32 tex = (s32)desc->addr;
        if (!(tex < 0x10000000)) { /* slt: a signed test, unlike sprite_setSharedTexture's */
            tex = ((s32 *)(u32)tex)[frame];
            frame = 0;
        }
        /* .L150A6908: gCachedTexture and gCachedTextureFrame are words; the assembly reads and writes their first
         * halfword, the high half of the N64's word */
        if (tex == (s16)((u32)gCachedTexture >> 16) && (s32)frame == (s16)((u32)gCachedTextureFrame >> 16)) {
            s2 = 1;
        } else { /* .L150A6928 */
            gCachedTexture = (s32)(((u32)(u16)tex << 16) | ((u32)gCachedTexture & 0xFFFF));
            s2 = 0;
            gCachedTextureFrame = (s32)(((u32)(u16)frame << 16) | ((u32)gCachedTextureFrame & 0xFFFF));
            /* the ninth argument is the stack word the assembly never writes: its own saved $s0, which is the
             * object (effect_drawObjectGroup keeps the node it draws in $s0) */
            gfx = sprite_loadDescFrame(gfx, desc, d->frame, NULL, 0, 0, 0, 2, (s32)(u32)fx);
        }
    }
    /* .L150A696C */
    s3 = (u32)(u16)d->unk9C >> 8;
    s4 = (u32)d->heading >> 8;
    if (s3 != 0) {
        f20 = math_sinBinAngle(s3);
        f21 = math_cosBinAngle(s3);
    }
    /* .L150A6998 */
    if (s4 != 0) {
        f22 = math_sinBinAngle(s4);
        f23 = math_cosBinAngle(s4);
    }
    /* .L150A69B8 */
    f12 = (f32)d->unk92;
    f14 = gMainCameraAngleSinCos[0];
    f13 = gMainCameraAngleSinCos[1];
    f0 = f12 * f13;
    f9 = f0;
    f3 = -f0;
    f6 = -f0;
    f5 = f12 * f14;
    f8 = f5;
    f2 = -f5;
    f11 = -f5;
    t7 = d->flags;
    f12 = (f32)d->unk94;
    if (t7 & 0x200) {
        f13 = 2.0f;
        f1 = 0.0f;
        f7 = f12 * f13;
        f4 = 0.0f;
        f10 = f7;
    } else if (t7 & 0x4000) { /* .L150A6A28 */
        f13 = -2.0f;
        f7 = 0.0f;
        f1 = f12 * f13;
        f10 = 0.0f;
        f4 = f1;
    } else { /* .L150A6A4C */
        f1 = -f12;
        f7 = f12;
        f10 = f12;
        f4 = f1;
    }
    /* effect_drawQuadFxVertices: the corners are (f0, f1, f2) (f3, f4, f5) (f6, f7, f8) (f9, f10, f11) */
    if (s3 != 0) { /* about x by unk9C */
        f12 = f1 * f21;
        f13 = f2 * f20;
        f2 = f2 * f21;
        f12 = f12 + f13;
        f1 = f1 * f20;
        f14 = f4 * f21;
        f2 = f2 - f1;
        f15 = f5 * f20;
        f1 = f12;
        f5 = f5 * f21;
        f14 = f14 + f15;
        f4 = f4 * f20;
        f12 = f7 * f21;
        f5 = f5 - f4;
        f13 = f8 * f20;
        f4 = f14;
        f8 = f8 * f21;
        f12 = f12 + f13;
        f7 = f7 * f20;
        f14 = f10 * f21;
        f8 = f8 - f7;
        f15 = f11 * f20;
        f7 = f12;
        f11 = f11 * f21;
        f14 = f14 + f15;
        f10 = f10 * f20;
        f11 = f11 - f10;
        f10 = f14;
    }
    /* .L150A6AE8 */
    if (s4 != 0) { /* about z by heading */
        f12 = f1 * f23;
        f13 = f0 * f22;
        f0 = f0 * f23;
        f12 = f12 + f13;
        f1 = f1 * f22;
        f14 = f4 * f23;
        f0 = f0 - f1;
        f15 = f3 * f22;
        f1 = f12;
        f3 = f3 * f23;
        f14 = f14 + f15;
        f4 = f4 * f22;
        f12 = f7 * f23;
        f3 = f3 - f4;
        f13 = f6 * f22;
        f4 = f14;
        f6 = f6 * f23;
        f12 = f12 + f13;
        f7 = f7 * f22;
        f14 = f10 * f23;
        f6 = f6 - f7;
        f15 = f9 * f22;
        f7 = f12;
        f9 = f9 * f23;
        f14 = f14 + f15;
        f10 = f10 * f22;
        f9 = f9 - f10;
        f10 = f14;
    }
    /* .L150A6B74 */
    t4 = d->x;
    t5 = d->y;
    t6 = d->z;
    vtx = &d->vtx[(s8)gDrawBufferIndex * 4]; /* the assembly writes them through the uncached address */
    i0 = cvt_w_s(f0);
    i1 = cvt_w_s(f1);
    i2 = cvt_w_s(f2);
    i3 = cvt_w_s(f3);
    i4 = cvt_w_s(f4);
    i5 = cvt_w_s(f5);
    i6 = cvt_w_s(f6);
    i7 = cvt_w_s(f7);
    i8 = cvt_w_s(f8);
    i9 = cvt_w_s(f9);
    i10 = cvt_w_s(f10);
    i11 = cvt_w_s(f11);
    quadfx_putVertex(&vtx[0], i0 + t4, i1 + t5, i2 + t6);
    quadfx_putVertex(&vtx[1], i3 + t4, i4 + t5, i5 + t6);
    quadfx_putVertex(&vtx[2], i6 + t4, i7 + t5, i8 + t6);
    quadfx_putVertex(&vtx[3], i9 + t4, i10 + t5, i11 + t6);
    /* what $t2 holds now (andi 0xFFFF, dsll32): the combine key below keeps it when no combine flag is set */
    t2 = (u64)(u16)(i10 + t5) << 32;
    if (t7 & 0x8) {
        t2 = 1;
    } else if (t7 & 0x10) {
        t2 = 2;
    } else if (t7 & 0x400) {
        t2 = 4;
    } else if (t7 & 0x1000) {
        t2 = 5;
    } else if (t7 & 0x2000) {
        t2 = 6;
    }
    /* .L150A6CE4: a 64-bit compare */
    if ((u64)(s64)gCachedCombineKey != t2) {
        gCachedCombineKey = (s16)(u16)t2;
        if (s2 != 0) {
            gfx = gfx_put(gfx, 0xE7000000, 0); /* gDPPipeSync */
        }
        s2 = 0;
        /* .L150A6D14: G_SETCOMBINE */
        if (t2 == 1) {
            gfx = gfx_put(gfx, 0xFC121824, 0xFF33FFFF);
        } else if (t2 == 2) { /* .L150A6D44 */
            gfx = gfx_put(gfx, 0xFCFFFFFF, 0xFFFCF279);
        } else if (t2 == 4) { /* .L150A6D74 */
            gfx = gfx_put(gfx, 0xFC123224, 0xFF67FFFF);
        } else if (t2 == 5) { /* .L150A6DA4 */
            gfx = gfx_put(gfx, 0xFCFFB3FF, 0xFF667F3F);
        } else if (t2 == 6) { /* .L150A6DD4 */
            gfx = gfx_put(gfx, 0xEF182C0F, 0x0C184B50);
            gfx = gfx_put(gfx, 0xFC1235FF, 0xFFFFFE38);
        } else { /* .L150A6E20 */
            gfx = gfx_put(gfx, 0xFCFF99FF, 0xFF327F3F);
        }
    }
    /* effect_drawQuadFxRenderMode */
    if (t7 & 0x800) {
        u32 alpha = d->unkA4;
        if ((s32)gCachedPrimA != (s32)alpha) {
            gCachedPrimA = (s16)alpha;
            gfx = gfx_put(gfx, 0xFA000000, alpha);
        }
    }
    { /* .L150A6E78 */
        u32 tlut = (u32)gSpriteTlutMode;
        s32 key;
        if (t7 & 0x20) {
            key = 1;
        } else if (t7 & 0x2000) {
            key = 3;
        } else {
            key = 2;
        }
        /* .L150A6E9C */
        if (gCachedRenderModeKey != key) {
            gCachedRenderModeKey = (s16)key;
            if (key != 3) {
                if (s2 != 0) {
                    gfx = gfx_put(gfx, 0xE7000000, 0); /* gDPPipeSync */
                }
                /* .L150A6ED8: G_SETOTHERMODE_H/L */
                if (key == 1) {
                    gfx = gfx_put(gfx, 0xEF082C0F | tlut, 0x0F0A3238);
                } else { /* .L150A6F0C */
                    gfx = gfx_put(gfx, 0xEF082C0F | tlut, 0x00504B50);
                }
            }
        }
    }
    /* effect_drawQuadFxTriangles */
    gfx = gfx_put(gfx, 0x01004008, (u32)vtx); /* G_VTX: four vertices */
    gfx = gfx_put(gfx, 0x05000402, 0);        /* G_TRI1 */
    gfx = gfx_put(gfx, 0x05000604, 0);
    return gfx;
}

/* ================================================================== game/Effects/Greyscale/greyscale.s */
/* colourfb_toGreyscale: every 16-bit pixel (RGBA5551, native halfwords) of [start, end), eight per step, gets its
 * green in red and blue (gGreyscaleKeepMask 0x07C1 keeps green and alpha, gGreyscaleGreenMask 0x07C0). */
void colourfb_toGreyscale(void *start, void *end) {
    u16 *p = (u16 *)start;
    do {
        s32 i;
        for (i = 0; i < 8; i++) {
            u32 px = p[i];
            u32 keep = px & 0x07C1;
            u32 green = px & 0x07C0;
            p[i] = (u16)((green >> 5) | (keep | (green << 5)));
        }
        p += 8;
    } while ((s32)(u32)p < (s32)(u32)end);
}

/* ================================================================== game/Prop/WaveVertices/wavevertices.s */
/* The cosine of byte angle a (0..255) from the quarter-wave table: func_150A76F0, inlined in the other routines. */
static f32 wave_cos(u32 a) {
    if ((s32)a < 0x41) {
        return gCosTable[a];
    }
    if ((s32)a < 0x81) {
        return -gCosTable[0x80 - a];
    }
    if ((s32)a < 0xC1) {
        return -gCosTable[a - 0x80];
    }
    return gCosTable[0x100 - a];
}

/* The phase advance at the end of every routine. */
static void wave_advance(WaveParams *params, u32 phase) { params->phase = (u16)(((s32)params->speed + (s32)phase) & 0xFFF); }

/* prop_waveVerticesWeighted: y of each vertex = src's + cos(phase byte - phase / 16) * weight (0 if weight <= 0). */
void prop_waveVerticesWeighted(Vtx *dst, u16 count, WaveParams *params, s8 *phase, f32 *weight, Vtx *src) {
    u32 t5 = params->phase;
    s32 t3 = (s32)t5 >> 4;
    Vtx *end = dst + count;
    u8 *ph = (u8 *)phase;
    f32 f6 = 0.0f;
    do {
        /* .L150A6FE4 */
        u32 t4 = *ph;
        f32 f4 = *weight;
        s32 t6;
        t4 = (u32)((s32)t4 - t3) & 0xFF;
        if (f6 < f4) {
            f32 f8 = wave_cos(t4);
            f32 f10 = f8 * f4; /* func_150A7068 */
            t6 = cvt_w_s(f10);
        } else {
            t6 = 0; /* .L150A707C */
        }
        /* func_150A7080 */
        dst->v.ob[1] = (s16)(src->v.ob[1] + t6);
        weight++;
        ph++;
        dst++;
        src++;
    } while (dst != end);
    wave_advance(params, t5);
}

/* prop_waveVertices: the same with the amplitude for every vertex. */
void prop_waveVertices(Vtx *dst, u16 count, WaveParams *params, s8 *phase, Vtx *src) {
    f32 f19 = params->amplitude;
    u32 t5 = params->phase;
    s32 t3 = (s32)t5 >> 4;
    Vtx *end = dst + count;
    u8 *ph = (u8 *)phase;
    do {
        /* .L150A7104 */
        u32 t4 = (u32)((s32)*ph - t3) & 0xFF;
        f32 f8 = wave_cos(t4);
        f32 f10 = f8 * f19; /* func_150A717C */
        s32 t6 = cvt_w_s(f10);
        ph++;
        dst->v.ob[1] = (s16)(src->v.ob[1] + t6);
        dst++;
        src++;
    } while (dst != end);
    wave_advance(params, t5);
}

/* prop_waveVerticesMode1: as prop_waveVertices, and each colour channel k = unk[2k] + (cos * 1024 * unk[2k+1]) >> 10. */
void prop_waveVerticesMode1(Vtx *dst, u16 count, WaveParams *params, u8 *unk, s8 *phase, Vtx *src) {
    s32 s0 = unk[0], s1 = unk[1], s2 = unk[2], s3 = unk[3], s4 = unk[4], s5 = unk[5];
    f32 f19 = params->amplitude;
    u32 t5 = params->phase;
    s32 t3 = (s32)t5 >> 4;
    Vtx *end = dst + count;
    u8 *ph = (u8 *)phase;
    f32 f16 = bits_f(0x44800000); /* 1024 */
    do {
        /* .L150A723C */
        u32 t4 = (u32)((s32)*ph - t3) & 0xFF;
        f32 f8 = wave_cos(t4);
        f32 f10, f18;
        s32 t6, t7;
        /* func_150A72B4 */
        f10 = f8 * f19;
        t6 = cvt_w_s(f10);
        f18 = f8 * f16;
        t7 = cvt_w_s(f18);
        ph++;
        dst->v.cn[0] = (u8)(((t7 * s1) >> 10) + s0);
        dst->v.cn[1] = (u8)(((t7 * s3) >> 10) + s2);
        dst->v.cn[2] = (u8)(((t7 * s5) >> 10) + s4);
        dst->v.ob[1] = (s16)(src->v.ob[1] + t6);
        dst++;
        src++;
    } while (dst != end);
    wave_advance(params, t5);
}

/* prop_waveVerticesMode1Weighted: as mode 1 with a weight per vertex. A vertex whose weight is <= 0 gets the base
 * colours and no offset, and the weight and phase pointers do not advance (so every later vertex does the same). */
void prop_waveVerticesMode1Weighted(Vtx *dst, u16 count, WaveParams *params, u8 *unk, s8 *phase, f32 *weight,
                                    Vtx *src) {
    s32 s0 = unk[0], s1 = unk[1], s2 = unk[2], s3 = unk[3], s4 = unk[4], s5 = unk[5];
    u32 t5 = params->phase;
    s32 t3 = (s32)t5 >> 4;
    Vtx *end = dst + count;
    u8 *ph = (u8 *)phase;
    f32 f6 = 0.0f;
    f32 f16 = bits_f(0x44800000); /* 1024 */
    do {
        /* .L150A73D8 */
        u32 t4 = *ph;
        f32 f4 = *weight;
        s32 t6;
        t4 = (u32)((s32)t4 - t3) & 0xFF;
        if (f6 < f4) {
            f32 f8 = wave_cos(t4);
            f32 f10, f18;
            s32 t7;
            /* func_150A745C */
            f10 = f8 * f4;
            t6 = cvt_w_s(f10);
            f18 = f8 * f16;
            t7 = cvt_w_s(f18);
            weight++;
            ph++;
            dst->v.cn[0] = (u8)(((t7 * s1) >> 10) + s0);
            dst->v.cn[1] = (u8)(((t7 * s3) >> 10) + s2);
            dst->v.cn[2] = (u8)(((t7 * s5) >> 10) + s4);
        } else { /* .L150A74BC */
            dst->v.cn[0] = (u8)s0;
            t6 = 0;
            dst->v.cn[1] = (u8)s2;
            dst->v.cn[2] = (u8)s4;
        }
        /* func_150A74CC */
        dst->v.ob[1] = (s16)(src->v.ob[1] + t6);
        dst++;
        src++;
    } while (dst != end);
    wave_advance(params, t5);
}

/* prop_waveVerticesMode2Weighted: as prop_waveVerticesWeighted, and the vertex normal (cn) tilted by the wave's
 * slope in the direction of angle[] (127 * (sin(b) cos(a), cos(b), sin(b) sin(a)) in byte angles). A vertex whose
 * weight is <= 0 gets the normal (0, 127, 0), and the weight and phase pointers do not advance. */
void prop_waveVerticesMode2Weighted(Vtx *dst, u16 count, WaveParams *params, u8 *angle, s8 *phase, f32 *weight,
                                    Vtx *src) {
    u32 t5 = params->phase;
    s32 t3 = (s32)t5 >> 4;
    Vtx *end = dst + count;
    u8 *ph = (u8 *)phase;
    f32 f6 = 0.0f;
    f32 f0 = bits_f(0x42FE0000); /* 127 */
    f32 f1 = bits_f(0x42800000); /* 64 */
    s32 s5 = -0x40;
    do {
        /* .L150A7598 */
        u32 t4 = *ph;
        f32 f4 = *weight;
        s32 t6;
        t4 = (u32)((s32)t4 - t3);
        if (f6 < f4) {
            f32 f8, f10, f7, f9, f3, f5;
            s32 n0, n1, n2;
            t4 &= 0xFF; /* func_150A76F0 */
            f8 = wave_cos(t4);
            /* D_150A75BC (the assembly also rounds f8 * 1024 here; mode 2 does not use it) */
            f10 = f8 * f4;
            t6 = cvt_w_s(f10);
            weight++;
            ph++;
            t4 = t4 + (u32)s5;
            t4 &= 0xFF;
            f8 = wave_cos(t4);
            /* D_150A75F0 */
            f8 = f8 * f1;
            t4 = (u32)cvt_w_s(f8);
            t4 &= 0xFF;
            f8 = wave_cos(t4);
            /* D_150A760C */
            f7 = f8 * f0;
            t4 = t4 + (u32)s5;
            t4 &= 0xFF;
            f8 = wave_cos(t4);
            /* D_150A7624 */
            f9 = f8 * f0;
            t4 = *angle;
            t4 &= 0xFF;
            f8 = wave_cos(t4);
            /* D_150A763C */
            f3 = f8;
            t4 = t4 + (u32)s5;
            t4 &= 0xFF;
            f8 = wave_cos(t4);
            /* D_150A7654 */
            f5 = f9 * f8;
            f9 = f9 * f3;
            n0 = cvt_w_s(f5);
            n1 = cvt_w_s(f7);
            n2 = cvt_w_s(f9);
            dst->v.cn[0] = (u8)n0;
            dst->v.cn[1] = (u8)n1;
            dst->v.cn[2] = (u8)n2;
        } else { /* .L150A768C */
            dst->v.cn[0] = 0;
            t6 = 0;
            dst->v.cn[1] = 0x7F;
            dst->v.cn[2] = 0;
        }
        /* func_150A769C */
        dst->v.ob[1] = (s16)(src->v.ob[1] + t6);
        dst++;
        angle++;
        src++;
    } while (dst != end);
    wave_advance(params, t5);
}

/* ================================================================== game/Libc/FillBytes/fillbytes.s */
/* libc_fillBytes: `count` bytes of `value` at dst (at least one: a count of 0 runs on through memory). No header
 * declares it. */
void libc_fillBytes(u8 *dst, s32 value, s32 count) {
    *dst = (u8)value;
    for (;;) {
        count--;
        dst++;
        if (count == 0) {
            break;
        }
        *dst = (u8)value;
    }
}
