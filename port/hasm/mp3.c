/* C rewrites of the hand-written MP3 decoder routines (game/Audio/Mp3Decoder/mp3huffman.s, mp3imdctlong.s,
 * mp3imdctshort.s): the bit reader, the two Huffman decoders and the two IMDCTs. The rest of the decoder is the
 * game's C (mp3decoder.c), which calls these.
 *
 * Each routine follows its assembly operation by operation, in the same order (built with -ffp-contract=off, so
 * the single-precision results are bit-identical). The data they read:
 *   - the bit stream (the decoder's mainData and headerBuf) is bytes in N64 order, read as bytes; the
 *     assembly's unaligned big-endian word loads (lwl/lwr) are four byte loads;
 *   - D_800E0E24 (ROM table 23/5) is bytes: [table * 256 + next 8 bits] the value pair (x | y << 4) of a
 *     code of at most 8 bits, at 0x2200 + the same index its length (0: longer, walk the tree);
 *   - D_800E0E20[table] (ROM table 23/4, words; the loader converts them, mp3_initTables relocates them onto
 *     D_800E0E28) points to the table's tree in D_800E0E28 (ROM table 23/6): 4-byte nodes of bytes
 *     { child offset for a 0 bit, for a 1 bit (in nodes), x, y }, x = -1 for an inner node;
 *   - the decoder's arrays (huffVal s16, huffSign u8, xr, out, overlap, window f32) are native.
 * The assembly's private calling conventions (mp3_decodeHuffCode and mp3_getBitsReg take and return the bit
 * reader in $a0/$t0 and the tables in $s0/$s5) become static functions on a small reader structure.
 */
#include <ultra64.h>
#include "conker/mp3.h"

extern void *D_800E0E24; /* game/Audio/Mp3Player/mp3player.c: the 8-bit Huffman lookup (ROM table 23/5) */

typedef union {
    f32 f;
    u32 u;
} FBits;
static f32 bits_f(u32 u) {
    FBits b;
    b.u = u;
    return b.f;
}

/* lwl/lwr pair: the big-endian word at any byte address. */
static u32 load_be32(const u8 *p) {
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | (u32)p[3];
}

/* ------------------------------------------------------------------ mp3huffman.s */
/* The bit reader the routines keep in registers: $a0 the byte pointer (always buf + bit / 8), $t0 the bit
 * position from buf. */
typedef struct {
    const u8 *p; /* $a0 */
    u32 bit;     /* $t0 */
} Mp3Bits;

/* mp3_decodeHuffCode: one code of table `table` ($a2); tree = D_800E0E20[table] ($s0), lookup = D_800E0E24
 * ($s5). Returns $v0 (x) and sets *y ($t1). */
static s32 mp3_decodeHuffCode(Mp3Bits *r, s32 table, const u8 *tree, const u8 *lookup, s32 *y) {
    u32 t1, t2, t3, t4, t5;
    const u8 *t7;
    s32 x;

    t4 = r->bit & 7;
    t3 = 8;
    t5 = r->p[0];
    t2 = r->p[1];
    t1 = t5 << 8;
    t1 = t1 | t2;
    t3 = t3 - t4;
    t1 = t1 >> (t3 & 31);
    t1 = t1 & 0xFF;
    t3 = (u32)table << 8;
    t3 = t3 + t1;
    t2 = lookup[t3 + 0x2200];
    if (t2 != 0) {
        r->bit = r->bit + t2;
        t4 = t4 + t2;
        t4 = t4 >> 3;
        r->p = r->p + t4;
        t2 = lookup[t3];
        *y = t2 >> 4;
        return t2 & 0xF;
    }
    /* .L151F88D4: longer than 8 bits: walk the tree from the root, one bit at a time */
    t7 = tree;
    t1 = r->bit & 7;
    t2 = 0x80;
    t2 = t2 >> t1;
    do { /* .L151F88E8 */
        t4 = t5 & t2;
        if (t4 == 0) {
            t4 = t7[0];
        } else {
            t4 = t7[1];
        }
        /* .L151F88F8 */
        t2 = t2 >> 1;
        t4 = t4 << 2;
        t7 = t7 + t4;
        if (t2 == 0) {
            t2 = 0x80;
            r->p = r->p + 1;
            t5 = r->p[0];
        }
        /* .L151F8914 */
        x = (s8)t7[2];
        r->bit = r->bit + 1;
    } while (x == -1);
    *y = (s8)t7[3];
    return x;
}

/* mp3_getBitsReg: the next n ($s1) bits, n > 0. */
static u32 mp3_getBitsReg(Mp3Bits *r, s32 n) {
    u32 t1, t2;

    t1 = load_be32(r->p);
    t2 = r->bit & 7;
    t2 = t2 + n;
    t2 = t2 >> 3;
    r->p = r->p + t2;
    t2 = r->bit & 7;
    t1 = t1 << t2;
    t2 = 32;
    t2 = t2 - n;
    r->bit = r->bit + n;
    return t1 >> (t2 & 31);
}

/* mp3_getBits: n bits of buf at *bitPos; srlv uses the low five bits of 32 - n, so n = 0 gives the whole
 * (shifted) word, as on the N64. */
s32 mp3_getBits(void *buf, s32 *bitPos, s32 n) {
    u32 t0, t1, t2;
    const u8 *a0;

    t0 = *bitPos;
    t1 = t0 >> 3;
    a0 = (const u8 *)((u32)buf + t1);
    t1 = load_be32(a0);
    t2 = t0 & 7;
    t1 = t1 << t2;
    t2 = 32;
    t2 = t2 - n;
    t0 = t0 + n;
    *bitPos = t0;
    return t1 >> (t2 & 31);
}

/* The sign bit that follows a nonzero value (the inline sequence at 151F8A44 and 151F8AB4): returns 0 or 1. */
static u32 mp3_signBit(Mp3Bits *r) {
    s32 t1;
    u32 t2, t3, t4;

    t1 = (s8)r->p[0];
    t3 = 7;
    t2 = r->bit & 7;
    t4 = t2 + 1;
    t4 = t4 >> 3;
    r->p = r->p + t4;
    t2 = t3 - t2;
    t1 = (u32)t1 >> t2;
    t1 = t1 & 1;
    r->bit = r->bit + 1;
    return t1 != 0 ? 1 : 0;
}

/* mp3_decodeBigValues: the big_values pairs of one region, lines `line` to `end`. */
s32 mp3_decodeBigValues(void *buf, s32 *bitPos, s32 table, s32 line, s32 linbits, s32 end, s16 **val, u8 **sign) {
    Mp3Bits r;
    const u8 *tree;   /* $s0 */
    const u8 *lookup; /* $s5 */
    s16 *s3;
    u8 *s4;
    s32 v0, s6, s7;

    r.bit = *bitPos;
    tree = (const u8 *)(u32)D_800E0E20[table];
    lookup = (const u8 *)D_800E0E24;
    s3 = *val;
    s4 = *sign;
    r.p = (const u8 *)((u32)buf + (r.bit >> 3));
    if (end - line > 0) {
        do { /* .L151F8A14 */
            v0 = mp3_decodeHuffCode(&r, table, tree, lookup, &s6);
            if (linbits != 0 && v0 == 15) {
                v0 = mp3_getBitsReg(&r, linbits);
                v0 = v0 + 15;
            }
            /* .L151F8A3C */
            if (v0 == 0) {
                s4[0] = 0;
            } else {
                s4[0] = mp3_signBit(&r);
            }
            /* .L151F8A7C */
            s7 = v0;
            if (linbits != 0 && s6 == 15) {
                v0 = mp3_getBitsReg(&r, linbits);
                s6 = v0 + 15;
                v0 = s7;
            }
            /* .L151F8AA0 */
            s3[0] = v0;
            s3[1] = s6;
            s3 = s3 + 2;
            if (s6 == 0) {
                s4[1] = 0;
            } else {
                s4[1] = mp3_signBit(&r);
            }
            /* .L151F8AEC */
            line = line + 2;
            s4 = s4 + 2;
        } while (end - line > 0);
    }
    /* .L151F8AFC */
    *bitPos = r.bit;
    *val = s3;
    *sign = s4;
    return line;
}

/* mp3_decodeCount1: the count1 quadruples (table 32 or 33) until bit `end` or line 576. */
s32 mp3_decodeCount1(void *buf, s32 *bitPos, s32 table, s32 line, s32 end, s16 **val, u8 **sign) {
    Mp3Bits r;
    const u8 *tree;   /* $s0 */
    const u8 *lookup; /* $s5 */
    s16 *s3;
    u8 *s4;
    u32 v0, t1, t3, t4, t5, t6;
    s32 s1, unusedY;

    r.bit = *bitPos;
    tree = (const u8 *)(u32)D_800E0E20[table];
    lookup = (const u8 *)D_800E0E24;
    s3 = *val;
    s4 = *sign;
    r.p = (const u8 *)((u32)buf + (r.bit >> 3));
    if (end - (s32)r.bit > 0 && line - 0x240 < 0) {
        do { /* .L151F8BD4 */
            v0 = mp3_decodeHuffCode(&r, table, tree, lookup, &unusedY);
            t3 = v0 >> 3;
            t3 = t3 & 1;
            t4 = v0 >> 2;
            t4 = t4 & 1;
            t5 = v0 >> 1;
            t5 = t5 & 1;
            t6 = v0 & 1;
            s3[0] = t3;
            s3[1] = t4;
            s3[2] = t5;
            s3[3] = t6;
            s1 = 4;
            v0 = mp3_getBitsReg(&r, s1); /* four bits: the most sign bits a quadruple can have */
            s1 = 3;
            s4[0] = v0;
            t1 = v0 >> (s1 & 31);
            if (t3 != 0) {
                t3 = t3 & t1;
                s1 = s1 - 1;
            }
            /* .L151F8C28 */
            s4[0] = t3;
            if (t4 != 0) {
                t1 = v0 >> (s1 & 31);
                t4 = t4 & t1;
                s1 = s1 - 1;
            }
            /* .L151F8C3C */
            s4[1] = t4;
            if (t5 != 0) {
                t1 = v0 >> (s1 & 31);
                t5 = t5 & t1;
                s1 = s1 - 1;
            }
            /* .L151F8C50 */
            s4[2] = t5;
            if (t6 != 0) {
                t1 = v0 >> (s1 & 31);
                t6 = t6 & t1;
                s1 = s1 - 1;
            }
            /* .L151F8C64 */
            s4[3] = t6;
            s1 = s1 + 1; /* the bits read but not used: give them back */
            t1 = (r.bit & 7) - s1;
            r.bit = r.bit - s1;
            if ((s32)t1 < 0) {
                r.p = r.p - 1;
            }
            /* .L151F8C80 */
            s3 = s3 + 4;
            s4 = s4 + 4;
            line = line + 4;
        } while (line - 0x240 < 0 && end - (s32)r.bit > 0);
    }
    /* .L151F8CA0 */
    *bitPos = r.bit;
    *val = s3;
    *sign = s4;
    return line;
}

/* ------------------------------------------------------------------ mp3imdctlong.s */
/* The IMDCTs are translated one statement per instruction: fN is the register $fN, t0.. the integer registers
 * (here always pointers to floats, so a byte offset of 4k is index k), sp the routine's stack frame; the .L
 * labels are the assembly's. Their float constants (the .rodata of the .s files) keep their names. */
#define D_800B0C50 bits_f(0x3FF08FB2) /* 1.879385233 */
#define D_800B0C54 bits_f(0x3FC41B7D) /* 1.532088876 */
#define D_800B0C58 bits_f(0x3EB1D0D4) /* 0.3472963572 */
#define D_800B0C5C bits_f(0xBEB1D0D4) /* -0.3472963572 */
#define D_800B0C60 bits_f(0xBFF08FB2) /* -1.879385233 */
#define D_800B0C64 bits_f(0x3FC41B7D) /* 1.532088876 */
#define D_800B0C68 bits_f(0xBFC41B7D) /* -1.532088876 */
#define D_800B0C6C bits_f(0x3EB1D0D4) /* 0.3472963572 */
#define D_800B0C70 bits_f(0xBFF08FB2) /* -1.879385233 */
#define D_800B0C74 bits_f(0x3FDDB3D7) /* 1.732050776 */
#define D_800B0C78 bits_f(0x3FFC1C5C) /* 1.969615459 */
#define D_800B0C7C bits_f(0x3FA48DBB) /* 1.285575271 */
#define D_800B0C80 bits_f(0x3F2F1D44) /* 0.684040308 */
#define D_800B0C84 bits_f(0x3FA48DBB) /* 1.285575271 */
#define D_800B0C88 bits_f(0xBF2F1D44) /* -0.684040308 */
#define D_800B0C8C bits_f(0x3FFC1C5C) /* 1.969615459 */
#define D_800B0C90 bits_f(0x3F2F1D44) /* 0.684040308 */
#define D_800B0C94 bits_f(0x3FFC1C5C) /* 1.969615459 */
#define D_800B0C98 bits_f(0xBFA48DBB) /* -1.285575271 */
#define D_800B0C9C bits_f(0x3FDDB3D7) /* 1.732050776 */
#define D_800B0CA0 bits_f(0x3FF08FB2) /* 1.879385233 */
#define D_800B0CA4 bits_f(0x3FC41B7D) /* 1.532088876 */
#define D_800B0CA8 bits_f(0x3EB1D0D4) /* 0.3472963572 */
#define D_800B0CAC bits_f(0xBEB1D0D4) /* -0.3472963572 */
#define D_800B0CB0 bits_f(0xBFF08FB2) /* -1.879385233 */
#define D_800B0CB4 bits_f(0x3FC41B7D) /* 1.532088876 */
#define D_800B0CB8 bits_f(0xBFC41B7D) /* -1.532088876 */
#define D_800B0CBC bits_f(0x3EB1D0D4) /* 0.3472963572 */
#define D_800B0CC0 bits_f(0xBFF08FB2) /* -1.879385233 */
#define D_800B0CC4 bits_f(0x3FDDB3D7) /* 1.732050776 */
#define D_800B0CC8 bits_f(0x3FFC1C5C) /* 1.969615459 */
#define D_800B0CCC bits_f(0x3FA48DBB) /* 1.285575271 */
#define D_800B0CD0 bits_f(0x3F2F1D44) /* 0.684040308 */
#define D_800B0CD4 bits_f(0x3FA48DBB) /* 1.285575271 */
#define D_800B0CD8 bits_f(0xBF2F1D44) /* -0.684040308 */
#define D_800B0CDC bits_f(0x3FFC1C5C) /* 1.969615459 */
#define D_800B0CE0 bits_f(0x3F2F1D44) /* 0.684040308 */
#define D_800B0CE4 bits_f(0x3FFC1C5C) /* 1.969615459 */
#define D_800B0CE8 bits_f(0xBFA48DBB) /* -1.285575271 */
#define D_800B0CEC bits_f(0x3FDDB3D7) /* 1.732050776 */
#define D_800B0CF0 bits_f(0x3F007D2B) /* 0.5019099116 */
#define D_800B0CF4 bits_f(0xBE801F38) /* -0.2502381802 */
#define D_800B0CF8 bits_f(0xC0B76799) /* -5.731396198 */
#define D_800B0CFC bits_f(0x3F0483EE) /* 0.5176380873 */
#define D_800B0D00 bits_f(0xBE811AC1) /* -0.2521572411 */
#define D_800B0D04 bits_f(0xBFF5295A) /* -1.91532445 */
#define D_800B0D08 bits_f(0x3F0D3B7D) /* 0.5516889691 */
#define D_800B0D0C bits_f(0xBE831B97) /* -0.2560698688 */
#define D_800B0D10 bits_f(0xBF93D8E5) /* -1.155056596 */
#define D_800B0D14 bits_f(0x3F1C4257) /* 0.6103872657 */
#define D_800B0D18 bits_f(0xBE863634) /* -0.262132287 */
#define D_800B0D1C bits_f(0xBF54D526) /* -0.831377387 */
#define D_800B0D20 bits_f(0x3F5F2944) /* 0.8717234135 */
#define D_800B0D24 bits_f(0xBE904E0D) /* -0.2818454802 */
#define D_800B0D28 bits_f(0xBF0A9A83) /* -0.5414201617 */
#define D_800B0D2C bits_f(0x3F976FD9) /* 1.18310082 */
#define D_800B0D30 bits_f(0xBE97C4A9) /* -0.2964222729 */
#define D_800B0D34 bits_f(0xBEEE3A75) /* -0.4652897418 */
#define D_800B0D38 bits_f(0x3FF746EA) /* 1.931851625 */
#define D_800B0D3C bits_f(0xBEA15729) /* -0.3151181042 */
#define D_800B0D40 bits_f(0xBED24353) /* -0.410669893 */
#define D_800B0D44 bits_f(0x40B79454) /* 5.736856461 */
#define D_800B0D48 bits_f(0xBEAD9C9B) /* -0.3390854299 */
#define D_800B0D4C bits_f(0xBEBD76C6) /* -0.3700467944 */
#define D_800B0D50 bits_f(0x3F3504F3) /* 0.7071067691 */
#define D_800B0D54 bits_f(0xBF0A8BD4) /* -0.5411961079 */
#define D_800B0D58 bits_f(0xBFA73D75) /* -1.30656302 */

/* mp3_imdctLong: the 18-point IMDCT of one subband's lines xr (updated in place by the first butterflies),
 * windowed by `window` (the block type's 36 floats) and overlap-added: out = first half + overlap, overlap =
 * second half; odd subbands take the other sign pattern. */
void mp3_imdctLong(f32 *xr, s32 sb, f32 *out, f32 *overlap, f32 *window) {
    f32 sp[0x90 / 4]; /* the routine's stack frame */
    f32 *t0, *t1, *t2, *t3;
    f32 f0, f2, f4, f6, f8, f10, f16;

    t0 = sp;
    t1 = t0 + 18;
    f4 = xr[15];
    f6 = xr[16];
    f4 = f4 + f6;
    f8 = xr[17];
    f6 = f6 + f8;
    xr[16] = f4;
    xr[17] = f6;
    f4 = xr[13];
    f6 = xr[14];
    f4 = f4 + f6;
    f8 = xr[15];
    f6 = f6 + f8;
    xr[14] = f4;
    xr[15] = f6;
    f4 = xr[11];
    f6 = xr[12];
    f4 = f4 + f6;
    f8 = xr[13];
    f6 = f6 + f8;
    xr[12] = f4;
    xr[13] = f6;
    f4 = xr[9];
    f6 = xr[10];
    f4 = f4 + f6;
    f8 = xr[11];
    f6 = f6 + f8;
    xr[10] = f4;
    xr[11] = f6;
    f4 = xr[7];
    f6 = xr[8];
    f4 = f4 + f6;
    f8 = xr[9];
    f6 = f6 + f8;
    xr[8] = f4;
    xr[9] = f6;
    f4 = xr[5];
    f6 = xr[6];
    f4 = f4 + f6;
    f8 = xr[7];
    f6 = f6 + f8;
    xr[6] = f4;
    xr[7] = f6;
    f4 = xr[3];
    f6 = xr[4];
    f4 = f4 + f6;
    f8 = xr[5];
    f6 = f6 + f8;
    xr[4] = f4;
    xr[5] = f6;
    f4 = xr[1];
    f6 = xr[2];
    f4 = f4 + f6;
    f8 = xr[3];
    f6 = f6 + f8;
    xr[2] = f4;
    xr[3] = f6;
    f4 = xr[0];
    f6 = xr[1];
    f4 = f4 + f6;
    xr[1] = f4;
    f4 = xr[13];
    f6 = xr[15];
    f4 = f4 + f6;
    f8 = xr[17];
    f6 = f6 + f8;
    xr[15] = f4;
    xr[17] = f6;
    f4 = xr[9];
    f6 = xr[11];
    f4 = f4 + f6;
    f8 = xr[13];
    f6 = f6 + f8;
    xr[11] = f4;
    xr[13] = f6;
    f4 = xr[5];
    f6 = xr[7];
    f4 = f4 + f6;
    f8 = xr[9];
    f6 = f6 + f8;
    xr[7] = f4;
    xr[9] = f6;
    f4 = xr[1];
    f6 = xr[3];
    f4 = f4 + f6;
    f8 = xr[5];
    f6 = f6 + f8;
    xr[3] = f4;
    xr[5] = f6;
    f4 = xr[0];
    f6 = xr[12];
    f2 = f4 + f4;
    f0 = f2 + f6;
    f4 = xr[4];
    f6 = D_800B0C50;
    f4 = f4 * f6;
    f8 = xr[8];
    f10 = D_800B0C54;
    f16 = xr[16];
    f8 = f8 * f10;
    f6 = D_800B0C58;
    f16 = f16 * f6;
    f4 = f4 + f8;
    f4 = f4 + f16;
    f4 = f4 + f0;
    t0[0] = f4;
    f4 = xr[4];
    f6 = D_800B0C5C;
    f4 = f4 * f6;
    f8 = xr[8];
    f10 = D_800B0C60;
    f16 = xr[16];
    f8 = f8 * f10;
    f6 = D_800B0C64;
    f16 = f16 * f6;
    f4 = f4 + f8;
    f4 = f4 + f16;
    f4 = f4 + f0;
    t0[2] = f4;
    f4 = xr[4];
    f6 = D_800B0C68;
    f4 = f4 * f6;
    f8 = xr[8];
    f10 = D_800B0C6C;
    f16 = xr[16];
    f8 = f8 * f10;
    f6 = D_800B0C70;
    f16 = f16 * f6;
    f4 = f4 + f8;
    f4 = f4 + f16;
    f4 = f4 + f0;
    t0[3] = f4;
    f4 = xr[4];
    f2 = f2 + f4;
    f6 = xr[8];
    f8 = xr[12];
    f10 = xr[16];
    f2 = f2 - f6;
    f16 = xr[0];
    f2 = f2 - f8;
    f2 = f2 - f8;
    f2 = f2 - f10;
    t0[1] = f2;
    f2 = f16 - f4;
    f2 = f2 + f6;
    f2 = f2 - f8;
    f2 = f2 + f10;
    t0[4] = f2;
    f0 = xr[6];
    f4 = D_800B0C74;
    f0 = f0 * f4;
    f4 = xr[2];
    f6 = D_800B0C78;
    f4 = f4 * f6;
    f8 = xr[10];
    f10 = D_800B0C7C;
    f16 = xr[14];
    f8 = f8 * f10;
    f6 = D_800B0C80;
    f16 = f16 * f6;
    f4 = f4 + f8;
    f4 = f4 + f16;
    f4 = f4 + f0;
    t0[5] = f4;
    f0 = -f0;
    f4 = xr[2];
    f6 = D_800B0C84;
    f4 = f4 * f6;
    f8 = xr[10];
    f10 = D_800B0C88;
    f16 = xr[14];
    f8 = f8 * f10;
    f6 = D_800B0C8C;
    f16 = f16 * f6;
    f4 = f4 + f8;
    f4 = f4 + f16;
    f4 = f4 + f0;
    t0[6] = f4;
    f4 = xr[2];
    f6 = D_800B0C90;
    f4 = f4 * f6;
    f8 = xr[10];
    f10 = D_800B0C94;
    f16 = xr[14];
    f8 = f8 * f10;
    f6 = D_800B0C98;
    f16 = f16 * f6;
    f4 = f4 + f8;
    f4 = f4 + f16;
    f4 = f4 + f0;
    t0[7] = f4;
    f4 = xr[2];
    f6 = xr[10];
    f4 = f4 - f6;
    f8 = xr[14];
    f10 = D_800B0C9C;
    f4 = f4 - f8;
    f4 = f4 * f10;
    t0[8] = f4;
    f4 = xr[1];
    f6 = xr[13];
    f2 = f4 + f4;
    f0 = f2 + f6;
    f4 = xr[5];
    f6 = D_800B0CA0;
    f4 = f4 * f6;
    f8 = xr[9];
    f10 = D_800B0CA4;
    f16 = xr[17];
    f8 = f8 * f10;
    f6 = D_800B0CA8;
    f16 = f16 * f6;
    f4 = f4 + f8;
    f4 = f4 + f16;
    f4 = f4 + f0;
    t0[9] = f4;
    f4 = xr[5];
    f6 = D_800B0CAC;
    f4 = f4 * f6;
    f8 = xr[9];
    f10 = D_800B0CB0;
    f16 = xr[17];
    f8 = f8 * f10;
    f6 = D_800B0CB4;
    f16 = f16 * f6;
    f4 = f4 + f8;
    f4 = f4 + f16;
    f4 = f4 + f0;
    t0[11] = f4;
    f4 = xr[5];
    f6 = D_800B0CB8;
    f4 = f4 * f6;
    f8 = xr[9];
    f10 = D_800B0CBC;
    f16 = xr[17];
    f8 = f8 * f10;
    f6 = D_800B0CC0;
    f16 = f16 * f6;
    f4 = f4 + f8;
    f4 = f4 + f16;
    f4 = f4 + f0;
    t0[12] = f4;
    f4 = xr[5];
    f2 = f2 + f4;
    f6 = xr[9];
    f8 = xr[13];
    f10 = xr[17];
    f2 = f2 - f6;
    f16 = xr[1];
    f2 = f2 - f8;
    f2 = f2 - f8;
    f2 = f2 - f10;
    t0[10] = f2;
    f2 = f16 - f4;
    f2 = f2 + f6;
    f2 = f2 - f8;
    f2 = f2 + f10;
    t0[13] = f2;
    f0 = xr[7];
    f4 = D_800B0CC4;
    f0 = f0 * f4;
    f4 = xr[3];
    f6 = D_800B0CC8;
    f4 = f4 * f6;
    f8 = xr[11];
    f10 = D_800B0CCC;
    f16 = xr[15];
    f8 = f8 * f10;
    f6 = D_800B0CD0;
    f16 = f16 * f6;
    f4 = f4 + f8;
    f4 = f4 + f16;
    f4 = f4 + f0;
    t0[14] = f4;
    f0 = -f0;
    f4 = xr[3];
    f6 = D_800B0CD4;
    f4 = f4 * f6;
    f8 = xr[11];
    f10 = D_800B0CD8;
    f16 = xr[15];
    f8 = f8 * f10;
    f6 = D_800B0CDC;
    f16 = f16 * f6;
    f4 = f4 + f8;
    f4 = f4 + f16;
    f4 = f4 + f0;
    t0[15] = f4;
    f4 = xr[3];
    f6 = D_800B0CE0;
    f4 = f4 * f6;
    f8 = xr[11];
    f10 = D_800B0CE4;
    f16 = xr[15];
    f8 = f8 * f10;
    f6 = D_800B0CE8;
    f16 = f16 * f6;
    f4 = f4 + f8;
    f4 = f4 + f16;
    f4 = f4 + f0;
    t0[16] = f4;
    f4 = xr[3];
    f6 = xr[11];
    f4 = f4 - f6;
    f8 = xr[15];
    f10 = D_800B0CEC;
    f4 = f4 - f8;
    f4 = f4 * f10;
    t0[17] = f4;
    f4 = t0[0];
    f6 = t0[5];
    f4 = f4 + f6;
    f8 = t0[9];
    f10 = t0[14];
    f16 = D_800B0CF0;
    f8 = f8 + f10;
    f8 = f8 * f16;
    f6 = D_800B0CF4;
    f10 = f4 + f8;
    f10 = f10 * f6;
    f16 = D_800B0CF8;
    f4 = f4 - f8;
    f4 = f4 * f16;
    t1[0] = f10;
    t1[17] = f4;
    f4 = t0[1];
    f6 = t0[8];
    f4 = f4 + f6;
    f8 = t0[10];
    f10 = t0[17];
    f16 = D_800B0CFC;
    f8 = f8 + f10;
    f8 = f8 * f16;
    f6 = D_800B0D00;
    f10 = f4 + f8;
    f10 = f10 * f6;
    f16 = D_800B0D04;
    f4 = f4 - f8;
    f4 = f4 * f16;
    t1[1] = f10;
    t1[16] = f4;
    f4 = t0[2];
    f6 = t0[6];
    f4 = f4 + f6;
    f8 = t0[11];
    f10 = t0[15];
    f16 = D_800B0D08;
    f8 = f8 + f10;
    f8 = f8 * f16;
    f6 = D_800B0D0C;
    f10 = f4 + f8;
    f10 = f10 * f6;
    f16 = D_800B0D10;
    f4 = f4 - f8;
    f4 = f4 * f16;
    t1[2] = f10;
    t1[15] = f4;
    f4 = t0[3];
    f6 = t0[7];
    f4 = f4 + f6;
    f8 = t0[12];
    f10 = t0[16];
    f16 = D_800B0D14;
    f8 = f8 + f10;
    f8 = f8 * f16;
    f6 = D_800B0D18;
    f10 = f4 + f8;
    f10 = f10 * f6;
    f16 = D_800B0D1C;
    f4 = f4 - f8;
    f4 = f4 * f16;
    t1[3] = f10;
    t1[14] = f4;
    f4 = t0[3];
    f6 = t0[7];
    f4 = f4 - f6;
    f8 = t0[12];
    f10 = t0[16];
    f16 = D_800B0D20;
    f8 = f8 - f10;
    f8 = f8 * f16;
    f6 = D_800B0D24;
    f10 = f4 + f8;
    f10 = f10 * f6;
    f16 = D_800B0D28;
    f4 = f4 - f8;
    f4 = f4 * f16;
    t1[5] = f10;
    t1[12] = f4;
    f4 = t0[2];
    f6 = t0[6];
    f4 = f4 - f6;
    f8 = t0[11];
    f10 = t0[15];
    f16 = D_800B0D2C;
    f8 = f8 - f10;
    f8 = f8 * f16;
    f6 = D_800B0D30;
    f10 = f4 + f8;
    f10 = f10 * f6;
    f16 = D_800B0D34;
    f4 = f4 - f8;
    f4 = f4 * f16;
    t1[6] = f10;
    t1[11] = f4;
    f4 = t0[1];
    f6 = t0[8];
    f4 = f4 - f6;
    f8 = t0[10];
    f10 = t0[17];
    f16 = D_800B0D38;
    f8 = f8 - f10;
    f8 = f8 * f16;
    f6 = D_800B0D3C;
    f10 = f4 + f8;
    f10 = f10 * f6;
    f16 = D_800B0D40;
    f4 = f4 - f8;
    f4 = f4 * f16;
    t1[7] = f10;
    t1[10] = f4;
    f4 = t0[0];
    f6 = t0[5];
    f4 = f4 - f6;
    f8 = t0[9];
    f10 = t0[14];
    f16 = D_800B0D44;
    f8 = f8 - f10;
    f8 = f8 * f16;
    f6 = D_800B0D48;
    f10 = f4 + f8;
    f10 = f10 * f6;
    f16 = D_800B0D4C;
    f4 = f4 - f8;
    f4 = f4 * f16;
    t1[8] = f10;
    t1[9] = f4;
    f4 = t0[13];
    f6 = D_800B0D50;
    f4 = f4 * f6;
    f8 = t0[4];
    f10 = D_800B0D54;
    f16 = D_800B0D58;
    f6 = f8 + f4;
    f6 = f6 * f10;
    f4 = f8 - f4;
    f4 = f4 * f16;
    t1[4] = f6;
    t1[13] = f4;
    t0 = t1;
    t1 = /* lw 0xA0($sp) */ window;
    t2 = out;
    t3 = overlap;
    sb = sb & 0x1;
    if (sb != 0) {
        f4 = t0[9];
        f4 = -f4;
        f6 = t1[0];
        f4 = f4 * f6;
        f8 = t3[0];
        f4 = f4 + f8;
        t2[0] = f4;
        f6 = t0[10];
        f8 = t1[1];
        f8 = f6 * f8;
        f10 = t3[1];
        f10 = f8 - f10;
        t2[1] = f10;
        f4 = t0[11];
        f4 = -f4;
        f6 = t1[2];
        f4 = f4 * f6;
        f8 = t3[2];
        f4 = f4 + f8;
        t2[2] = f4;
        f6 = t0[12];
        f8 = t1[3];
        f8 = f6 * f8;
        f10 = t3[3];
        f10 = f8 - f10;
        t2[3] = f10;
        f4 = t0[13];
        f4 = -f4;
        f6 = t1[4];
        f4 = f4 * f6;
        f8 = t3[4];
        f4 = f4 + f8;
        t2[4] = f4;
        f6 = t0[14];
        f8 = t1[5];
        f8 = f6 * f8;
        f10 = t3[5];
        f10 = f8 - f10;
        t2[5] = f10;
        f4 = t0[15];
        f4 = -f4;
        f6 = t1[6];
        f4 = f4 * f6;
        f8 = t3[6];
        f4 = f4 + f8;
        t2[6] = f4;
        f6 = t0[16];
        f8 = t1[7];
        f8 = f6 * f8;
        f10 = t3[7];
        f10 = f8 - f10;
        t2[7] = f10;
        f4 = t0[17];
        f4 = -f4;
        f6 = t1[8];
        f4 = f4 * f6;
        f8 = t3[8];
        f4 = f4 + f8;
        t2[8] = f4;
        f6 = t0[17];
        f6 = -f6;
        f8 = t1[9];
        f8 = f6 * f8;
        f10 = t3[9];
        f10 = f8 - f10;
        t2[9] = f10;
        f4 = t0[16];
        f6 = t1[10];
        f4 = f4 * f6;
        f8 = t3[10];
        f4 = f4 + f8;
        t2[10] = f4;
        f6 = t0[15];
        f6 = -f6;
        f8 = t1[11];
        f8 = f6 * f8;
        f10 = t3[11];
        f10 = f8 - f10;
        t2[11] = f10;
        f4 = t0[14];
        f6 = t1[12];
        f4 = f4 * f6;
        f8 = t3[12];
        f4 = f4 + f8;
        t2[12] = f4;
        f6 = t0[13];
        f6 = -f6;
        f8 = t1[13];
        f8 = f6 * f8;
        f10 = t3[13];
        f10 = f8 - f10;
        t2[13] = f10;
        f4 = t0[12];
        f6 = t1[14];
        f4 = f4 * f6;
        f8 = t3[14];
        f4 = f4 + f8;
        t2[14] = f4;
        f6 = t0[11];
        f6 = -f6;
        f8 = t1[15];
        f8 = f6 * f8;
        f10 = t3[15];
        f10 = f8 - f10;
        t2[15] = f10;
        f4 = t0[10];
        f6 = t1[16];
        f4 = f4 * f6;
        f8 = t3[16];
        f4 = f4 + f8;
        t2[16] = f4;
        f6 = t0[9];
        f6 = -f6;
        f8 = t1[17];
        f8 = f6 * f8;
        f10 = t3[17];
        f10 = f8 - f10;
        t2[17] = f10;
    } else { /* .L151F9858 */
        f4 = t0[9];
        f4 = -f4;
        f6 = t1[0];
        f4 = f4 * f6;
        f8 = t3[0];
        f4 = f4 + f8;
        t2[0] = f4;
        f6 = t0[10];
        f6 = -f6;
        f8 = t1[1];
        f8 = f6 * f8;
        f10 = t3[1];
        f10 = f8 + f10;
        t2[1] = f10;
        f4 = t0[11];
        f4 = -f4;
        f6 = t1[2];
        f4 = f4 * f6;
        f8 = t3[2];
        f4 = f4 + f8;
        t2[2] = f4;
        f6 = t0[12];
        f6 = -f6;
        f8 = t1[3];
        f8 = f6 * f8;
        f10 = t3[3];
        f10 = f8 + f10;
        t2[3] = f10;
        f4 = t0[13];
        f4 = -f4;
        f6 = t1[4];
        f4 = f4 * f6;
        f8 = t3[4];
        f4 = f4 + f8;
        t2[4] = f4;
        f6 = t0[14];
        f6 = -f6;
        f8 = t1[5];
        f8 = f6 * f8;
        f10 = t3[5];
        f10 = f8 + f10;
        t2[5] = f10;
        f4 = t0[15];
        f4 = -f4;
        f6 = t1[6];
        f4 = f4 * f6;
        f8 = t3[6];
        f4 = f4 + f8;
        t2[6] = f4;
        f6 = t0[16];
        f6 = -f6;
        f8 = t1[7];
        f8 = f6 * f8;
        f10 = t3[7];
        f10 = f8 + f10;
        t2[7] = f10;
        f4 = t0[17];
        f4 = -f4;
        f6 = t1[8];
        f4 = f4 * f6;
        f8 = t3[8];
        f4 = f4 + f8;
        t2[8] = f4;
        f6 = t0[17];
        f8 = t1[9];
        f8 = f6 * f8;
        f10 = t3[9];
        f10 = f8 + f10;
        t2[9] = f10;
        f4 = t0[16];
        f6 = t1[10];
        f4 = f4 * f6;
        f8 = t3[10];
        f4 = f4 + f8;
        t2[10] = f4;
        f6 = t0[15];
        f8 = t1[11];
        f8 = f6 * f8;
        f10 = t3[11];
        f10 = f8 + f10;
        t2[11] = f10;
        f4 = t0[14];
        f6 = t1[12];
        f4 = f4 * f6;
        f8 = t3[12];
        f4 = f4 + f8;
        t2[12] = f4;
        f6 = t0[13];
        f8 = t1[13];
        f8 = f6 * f8;
        f10 = t3[13];
        f10 = f8 + f10;
        t2[13] = f10;
        f4 = t0[12];
        f6 = t1[14];
        f4 = f4 * f6;
        f8 = t3[14];
        f4 = f4 + f8;
        t2[14] = f4;
        f6 = t0[11];
        f8 = t1[15];
        f8 = f6 * f8;
        f10 = t3[15];
        f10 = f8 + f10;
        t2[15] = f10;
        f4 = t0[10];
        f6 = t1[16];
        f4 = f4 * f6;
        f8 = t3[16];
        f4 = f4 + f8;
        t2[16] = f4;
        f6 = t0[9];
        f8 = t1[17];
        f8 = f6 * f8;
        f10 = t3[17];
        f10 = f8 + f10;
        t2[17] = f10;
    }
    /* .L151F9A74 */
    f4 = t0[8];
    f6 = t1[18];
    f4 = f4 * f6;
    f8 = t0[7];
    f10 = t1[19];
    f8 = f8 * f10;
    t3[0] = f4;
    t3[1] = f8;
    f4 = t0[6];
    f6 = t1[20];
    f4 = f4 * f6;
    f8 = t0[5];
    f10 = t1[21];
    f8 = f8 * f10;
    t3[2] = f4;
    t3[3] = f8;
    f4 = t0[4];
    f6 = t1[22];
    f4 = f4 * f6;
    f8 = t0[3];
    f10 = t1[23];
    f8 = f8 * f10;
    t3[4] = f4;
    t3[5] = f8;
    f4 = t0[2];
    f6 = t1[24];
    f4 = f4 * f6;
    f8 = t0[1];
    f10 = t1[25];
    f8 = f8 * f10;
    t3[6] = f4;
    t3[7] = f8;
    f4 = t0[0];
    f6 = t1[26];
    f4 = f4 * f6;
    f8 = t0[0];
    f10 = t1[27];
    f8 = f8 * f10;
    t3[8] = f4;
    t3[9] = f8;
    f4 = t0[1];
    f6 = t1[28];
    f4 = f4 * f6;
    f8 = t0[2];
    f10 = t1[29];
    f8 = f8 * f10;
    t3[10] = f4;
    t3[11] = f8;
    f4 = t0[3];
    f6 = t1[30];
    f4 = f4 * f6;
    f8 = t0[4];
    f10 = t1[31];
    f8 = f8 * f10;
    t3[12] = f4;
    t3[13] = f8;
    f4 = t0[5];
    f6 = t1[32];
    f4 = f4 * f6;
    f8 = t0[6];
    f10 = t1[33];
    f8 = f8 * f10;
    t3[14] = f4;
    t3[15] = f8;
    f4 = t0[7];
    f6 = t1[34];
    f4 = f4 * f6;
    f8 = t0[8];
    f10 = t1[35];
    f8 = f8 * f10;
    t3[16] = f4;
    t3[17] = f8;
}

/* ------------------------------------------------------------------ mp3imdctshort.s */
#define D_800B0D5C bits_f(0x3F5DB3D7) /* 0.8660253882 */
#define D_800B0D60 bits_f(0x3F5DB3D7) /* 0.8660253882 */
#define D_800B0D64 bits_f(0x3FF746EA) /* 1.931851625 */
#define D_800B0D68 bits_f(0x3F3504F3) /* 0.7071067691 */
#define D_800B0D6C bits_f(0x3F0483EE) /* 0.5176380873 */
#define D_800B0D70 bits_f(0x3F011AC1) /* 0.5043144822 */
#define D_800B0D74 bits_f(0x3F0A8BD4) /* 0.5411961079 */
#define D_800B0D78 bits_f(0x3F215729) /* 0.6302362084 */
#define D_800B0D7C bits_f(0x3F524353) /* 0.8213397861 */
#define D_800B0D80 bits_f(0x3FA73D75) /* 1.30656302 */
#define D_800B0D84 bits_f(0x4075295A) /* 3.830648899 */
#define D_800B0D88 bits_f(0xBF4B1934) /* -0.7933533192 */
#define D_800B0D8C bits_f(0xBF1BD7CA) /* -0.6087614298 */
#define D_800B0D90 bits_f(0xBF6C835E) /* -0.9238795042 */
#define D_800B0D94 bits_f(0xBEC3EF15) /* -0.3826834261 */
#define D_800B0D98 bits_f(0xBF7DCF55) /* -0.9914448857 */
#define D_800B0D9C bits_f(0xBE05A8A8) /* -0.130526185 */
#define D_800B0DA0 bits_f(0x3EC3EF15) /* 0.3826834261 */
#define D_800B0DA4 bits_f(0x3F1BD7CA) /* 0.6087614298 */
#define D_800B0DA8 bits_f(0xBF4B1934) /* -0.7933533192 */
#define D_800B0DAC bits_f(0xBF6C835E) /* -0.9238795042 */
#define D_800B0DB0 bits_f(0xBF7DCF55) /* -0.9914448857 */
#define D_800B0DB4 bits_f(0x3E05A8A8) /* 0.130526185 */

/* mp3_imdctShort: the three 6-point IMDCTs of a short block's windows (xr updated in place), overlapped into a
 * cleared 36-float buffer on the stack, whose first half plus overlap goes to out (odd subbands: every second
 * value negated) and whose second half becomes the new overlap. */
void mp3_imdctShort(f32 *xr, s32 sb, f32 *out, f32 *overlap) {
    f32 sp[0xD0 / 4]; /* the routine's stack frame */
    f32 *t0, *t1, *t2, *t3, *t4, *t6;
    s32 t5;
    f32 f0, f4, f6, f8, f10, f16, f18;

    t0 = sp;
    t1 = t0 + 52;
    do { /* .L151F9BFC */
        t0[0] = 0.0f; /* sw $zero */
        t0[1] = 0.0f; /* sw $zero */
        t0[2] = 0.0f; /* sw $zero */
        t0[3] = 0.0f; /* sw $zero */
        t0 += 4;
    } while (t0 != t1);
    t2 = xr;
    t3 = sp;
    t4 = t3 + 16;
    t6 = t4;
    t5 = 3;
    do { /* .L151F9C2C */
        f4 = t2[5];
        f6 = t2[4];
        f4 = f4 + f6;
        f8 = t2[4];
        f10 = t2[3];
        f8 = f8 + f10;
        t2[5] = f4;
        t2[4] = f8;
        f4 = t2[3];
        f6 = t2[2];
        f4 = f4 + f6;
        f8 = t2[2];
        f10 = t2[1];
        f8 = f8 + f10;
        t2[3] = f4;
        t2[2] = f8;
        f4 = t2[1];
        f6 = t2[0];
        f4 = f4 + f6;
        f8 = t2[5];
        f10 = t2[3];
        f8 = f8 + f10;
        t2[1] = f4;
        t2[5] = f8;
        f4 = t2[3];
        f6 = t2[1];
        f4 = f4 + f6;
        t2[3] = f4;
        f4 = t2[2];
        f6 = D_800B0D5C;
        f6 = f4 * f6;
        f8 = t2[4];
        f10 = bits_f(0x3F000000);
        f16 = t2[0];
        f10 = f8 * f10;
        f18 = f16 + f10;
        f0 = f16 - f8;
        t3[1] = f0;
        f0 = f18 + f6;
        t3[0] = f0;
        f0 = f18 - f6;
        t3[2] = f0;
        f4 = t2[3];
        f6 = D_800B0D60;
        f6 = f4 * f6;
        f8 = t2[5];
        f10 = bits_f(0x3F000000);
        f16 = t2[1];
        f10 = f8 * f10;
        f18 = f16 + f10;
        f0 = f16 - f8;
        t3[4] = f0;
        f0 = f18 + f6;
        t3[5] = f0;
        f0 = f18 - f6;
        t3[3] = f0;
        f4 = t3[3];
        f6 = D_800B0D64;
        f4 = f4 * f6;
        f8 = t3[4];
        f10 = D_800B0D68;
        f8 = f8 * f10;
        t3[3] = f4;
        t3[4] = f8;
        f4 = t3[5];
        f6 = D_800B0D6C;
        f4 = f4 * f6;
        t3[5] = f4;
        f4 = t3[0];
        f6 = t3[5];
        f8 = f4 + f6;
        t3[0] = f8;
        f10 = f4 - f6;
        t3[5] = f10;
        f4 = t3[1];
        f6 = t3[4];
        f8 = f4 + f6;
        t3[1] = f8;
        f8 = f4 - f6;
        t3[4] = f8;
        f4 = t3[2];
        f6 = t3[3];
        f8 = f4 + f6;
        t3[2] = f8;
        f8 = f4 - f6;
        t3[3] = f8;
        f4 = t3[0];
        f6 = D_800B0D70;
        f4 = f4 * f6;
        f8 = t3[1];
        f10 = D_800B0D74;
        f8 = f8 * f10;
        t3[0] = f4;
        t3[1] = f8;
        f4 = t3[2];
        f6 = D_800B0D78;
        f4 = f4 * f6;
        f8 = t3[3];
        f10 = D_800B0D7C;
        f8 = f8 * f10;
        t3[2] = f4;
        t3[3] = f8;
        f4 = t3[4];
        f6 = D_800B0D80;
        f4 = f4 * f6;
        f8 = t3[5];
        f10 = D_800B0D84;
        f8 = f8 * f10;
        t3[4] = f4;
        t3[5] = f8;
        f4 = t3[0];
        f6 = D_800B0D88;
        f4 = f4 * f6;
        f8 = t3[0];
        f10 = D_800B0D8C;
        f8 = f8 * f10;
        t3[8] = f4;
        t3[9] = f8;
        f4 = t3[1];
        f6 = D_800B0D90;
        f4 = f4 * f6;
        f8 = t3[1];
        f10 = D_800B0D94;
        f8 = f8 * f10;
        t3[7] = f4;
        t3[10] = f8;
        f4 = t3[2];
        f6 = D_800B0D98;
        f4 = f4 * f6;
        f8 = t3[2];
        f10 = D_800B0D9C;
        f8 = f8 * f10;
        t3[6] = f4;
        t3[11] = f8;
        f4 = t3[3];
        f6 = bits_f(0x3F800000);
        f4 = f4 * f6;
        f8 = t3[4];
        f10 = D_800B0DA0;
        f8 = f8 * f10;
        t3[0] = f4;
        t3[1] = f8;
        f4 = t3[5];
        f6 = D_800B0DA4;
        f4 = f4 * f6;
        f8 = t3[5];
        f10 = D_800B0DA8;
        f8 = f8 * f10;
        t3[2] = f4;
        t3[3] = f8;
        f4 = t3[4];
        f6 = D_800B0DAC;
        f4 = f4 * f6;
        f8 = t3[0];
        f10 = D_800B0DB0;
        f8 = f8 * f10;
        t3[4] = f4;
        t3[5] = f8;
        f4 = t3[0];
        f6 = D_800B0DB4;
        f4 = f4 * f6;
        t3[0] = f4;
        f4 = t4[6];
        f6 = t3[0];
        f4 = f4 + f6;
        f8 = t4[7];
        f10 = t3[1];
        f8 = f8 + f10;
        t4[6] = f4;
        t4[7] = f8;
        f4 = t4[8];
        f6 = t3[2];
        f4 = f4 + f6;
        f8 = t4[9];
        f10 = t3[3];
        f8 = f8 + f10;
        t4[8] = f4;
        t4[9] = f8;
        f4 = t4[10];
        f6 = t3[4];
        f4 = f4 + f6;
        f8 = t4[11];
        f10 = t3[5];
        f8 = f8 + f10;
        t4[10] = f4;
        t4[11] = f8;
        f4 = t4[12];
        f6 = t3[6];
        f4 = f4 + f6;
        f8 = t4[13];
        f10 = t3[7];
        f8 = f8 + f10;
        t4[12] = f4;
        t4[13] = f8;
        f4 = t4[14];
        f6 = t3[8];
        f4 = f4 + f6;
        f8 = t4[15];
        f10 = t3[9];
        f8 = f8 + f10;
        t4[14] = f4;
        t4[15] = f8;
        f4 = t4[16];
        f6 = t3[10];
        f4 = f4 + f6;
        f8 = t4[17];
        f10 = t3[11];
        f8 = f8 + f10;
        t4[16] = f4;
        t4[17] = f8;
        t2 += 6;
        t4 += 6;
        t5 -= 1;
    } while (t5 != 0);
    t0 = out;
    t1 = overlap;
    t4 = t6;
    sb = sb & 0x1;
    if (sb != 0) {
        t5 = 9;
        do { /* .L151FA080 */
            f4 = t4[0];
            f6 = t1[0];
            f6 = f4 + f6;
            f8 = t4[1];
            f8 = -f8;
            f10 = t1[1];
            f10 = f8 - f10;
            t0[0] = f6;
            t0[1] = f10;
            t0 += 2;
            t1 += 2;
            t4 += 2;
            t5 -= 1;
        } while (t5 != 0);
    } else { /* .L151FA0C4 */
        t5 = 18;
        do { /* .L151FA0C8 */
            f4 = t4[0];
            f6 = t1[0];
            f4 = f4 + f6;
            t0[0] = f4;
            t0 += 1;
            t1 += 1;
            t4 += 1;
            t5 -= 1;
        } while (t5 != 0);
    }
    /* .L151FA0F0 */
    t1 = overlap;
    t4 = t6 + 18;
    t5 = 18;
    do { /* .L151FA0FC */
        f4 = t4[0];
        t1[0] = f4;
        t1 += 1;
        t4 += 1;
        t5 -= 1;
    } while (t5 != 0);
}
