/* Bit-exact test of the MP3 decoder's C rewrite (port/hasm/mp3.c) against the original routines.
 *
 * The original routines come from the reference runtime: its recompiled C of the game's code (MIPS translated
 * to C on an emulated big-endian memory), extracted at build time (tools/miyoo/mp3-test.sh) and never
 * committed. Its memory is mapped here at the N64 addresses (0x80000000, words in host order, a byte at
 * address ^ 3, a halfword at address ^ 2, as the recompiler's macros read it).
 *
 * The game's decoder (game/Audio/Mp3Decoder/mp3decoder.c) is linked twice:
 *   N  calls the rewrite directly, as the port does;
 *   R  (its symbols renamed R_*) calls the shims below, which copy the routine's inputs into the emulated
 *      memory, run the recompiled original there and copy its results back. Each shim also runs the rewrite
 *      on the same inputs first and compares every result (return value, bit position, every value, sign,
 *      and float written, bit for bit).
 * Both decode the same streams from the ROM frame by frame; after each frame the test compares the frame's
 * output samples and the whole decoder state (0x8480 bytes, all but the function pointers).
 *
 *   mp3-test.elf <baserom.us.z64> <conker.us.bin> <max frames per stream, 0 = all> <track id>...
 * (conker.us.bin, the N64 build's code image, gives the original's float constants at their addresses.)
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "recomp.h"

typedef int32_t s32;
typedef uint32_t u32;
typedef int16_t s16;
typedef uint16_t u16;
typedef uint8_t u8;
typedef float f32;

/* ---- the recompiled originals (ref_mp3.c) */
void func_151F8960(uint8_t *rdram, recomp_context *ctx); /* mp3_getBits */
void func_151F8994(uint8_t *rdram, recomp_context *ctx); /* mp3_decodeBigValues */
void func_151F8B4C(uint8_t *rdram, recomp_context *ctx); /* mp3_decodeCount1 */
void func_151F8CF0(uint8_t *rdram, recomp_context *ctx); /* mp3_imdctLong */
void func_151F9BF0(uint8_t *rdram, recomp_context *ctx); /* mp3_imdctShort */

/* ---- the rewrite (port/hasm/mp3.c) */
s32 mp3_getBits(void *buf, s32 *bitPos, s32 n);
s32 mp3_decodeBigValues(void *buf, s32 *bitPos, s32 table, s32 line, s32 linbits, s32 end, s16 **val, u8 **sign);
s32 mp3_decodeCount1(void *buf, s32 *bitPos, s32 table, s32 line, s32 end, s16 **val, u8 **sign);
void mp3_imdctLong(f32 *xr, s32 sb, f32 *out, f32 *overlap, f32 *window);
void mp3_imdctShort(f32 *xr, s32 sb, f32 *out, f32 *overlap);

/* ---- the game's decoder, twice */
typedef s32 (*Mp3ReadFn)(s32 handle, void *dst, s32 size, s32 seekPos);
s32 mp3_initTables(void);
void *mp3_open(s32 handle, Mp3ReadFn read, s32 arg2);
s32 mp3_decodeFrame(void *decoder, u8 **outBlock, s32 *outChannels);
s32 R_mp3_initTables(void);
void *R_mp3_open(s32 handle, Mp3ReadFn read, s32 arg2);
s32 R_mp3_decodeFrame(void *decoder, u8 **outBlock, s32 *outChannels);
extern f32 *gMp3Pow43Buffer, *R_gMp3Pow43Buffer;
#define DECODER_SIZE 0x8480
#define DECODER_FNPTRS 0x8478 /* decodeFrame, readSideInfo: differ between N and R */
#define BLOCK_SIZE 0x488      /* one channel's output: 4 header halfwords and 18 x 32 samples */

/* ---- the data mp3player.c defines in the game */
s32 *D_800E0E20, *R_D_800E0E20; /* table 23/4: the tree offsets, converted to host order as the loader does */
void *D_800E0E24;                /* table 23/5: the 8-bit lookup */
void *D_800E0E28, *R_D_800E0E28; /* table 23/6: the trees */
u8 D_800E0D80[0xA0] __attribute__((aligned(8))); /* StreamVoice: the decoder sets its state at the end */
#define PLAYER_STATE (*(s32 *)(D_800E0D80 + 0x84)) /* StreamVoice.unk84 */

/* ---- the reference's memory */
#define EW(a) (*(int32_t *)(uintptr_t)(u32)(a))
#define EH(a) (*(int16_t *)(uintptr_t)((u32)(a) ^ 2))
#define EB(a) (*(u8 *)(uintptr_t)((u32)(a) ^ 3))
enum {
    E_CONST = 0x800B0C50,    /* the IMDCTs' float constants, 0x800B0C50..0x800B0DB8 */
    E_CONST_BIN = 0x255710,  /* their offset in conker.us.bin */
    E_CONST_SIZE = 0x16C,
    E_PTRS = 0x80200000,     /* D_800E0E20's table */
    E_LOOKUP = 0x80210000,   /* D_800E0E24's */
    E_TREES = 0x80220000,    /* D_800E0E28's */
    E_BUF = 0x80300000,      /* the bit stream */
    E_BUF_SIZE = 0x2010,
    E_VAL = 0x80310000,
    E_SIGN = 0x80320000,
    E_ARGS = 0x80330000,     /* bitPos, *val, *sign */
    E_XR = 0x80340040, E_OUT = 0x80340140, E_OVL = 0x80340240, E_WIN = 0x80340340,
    E_SP = 0x803FFF00,
};
#define MAXV 600
#define CANARY 0x7FBADBADu
static recomp_context ctx;

static long nCalls[5], nFrames, nSamples, nStateBytes;
static long tableUse[34], linbitsCalls; /* coverage: Huffman tables used, big_values calls with linbits */
static const char *routine[5] = { "mp3_getBits", "mp3_decodeBigValues", "mp3_decodeCount1", "mp3_imdctLong",
                                  "mp3_imdctShort" };

static void fail(const char *what) {
    printf("MISMATCH: %s\n", what);
    exit(1);
}
static u32 be32(const u8 *p) { return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3]; }
static void call(void (*f)(uint8_t *, recomp_context *)) {
    ctx.r29 = (gpr)(int32_t)E_SP;
    ctx.r31 = 0;
    f(NULL, &ctx);
    if ((u32)ctx.r29 != E_SP)
        fail("stack pointer not restored");
}
static gpr R(s32 v) { return (gpr)(int64_t)v; }
static void bytes_in(u32 a, const u8 *p, u32 n) {
    for (u32 k = 0; k < n; k++) EB(a + k) = p[k];
}
static void floats_in(u32 a, const f32 *p, u32 n) {
    for (u32 k = 0; k < 8; k++) EW(a - 32 + 4 * k) = CANARY, EW(a + 4 * n + 4 * k) = CANARY;
    memcpy((void *)(uintptr_t)a, p, 4 * n);
}
static void floats_out(u32 a, f32 *p, u32 n, const char *what) {
    for (u32 k = 0; k < 8; k++)
        if ((u32)EW(a - 32 + 4 * k) != CANARY || (u32)EW(a + 4 * n + 4 * k) != CANARY)
            fail(what);
    memcpy(p, (const void *)(uintptr_t)a, 4 * n);
}

/* ---- the shims the R decoder calls */
s32 R_mp3_getBits(void *buf, s32 *bitPos, s32 n) {
    u32 o = (u32)*bitPos >> 3;
    s32 mineBit = *bitPos, mine, ref;

    nCalls[0]++;
    mine = mp3_getBits(buf, &mineBit, n);
    if (o + 4 > E_BUF_SIZE)
        fail("mp3_getBits: position outside the test buffer");
    bytes_in(E_BUF + o, (const u8 *)buf + o, 4);
    EW(E_ARGS) = *bitPos;
    ctx.r4 = R(E_BUF), ctx.r5 = R(E_ARGS), ctx.r6 = R(n);
    call(func_151F8960);
    ref = (s32)ctx.r2;
    *bitPos = EW(E_ARGS);
    if (mine != ref || mineBit != *bitPos)
        fail("mp3_getBits");
    return ref;
}

/* The Huffman decoders: the rewrite first, on the decoder's own arrays (what it writes is kept and the arrays
 * put back), then the original; the original's results are the ones the R decoder goes on with. */
static s16 saveV[MAXV], mineV[MAXV];
static u8 saveS[MAXV], mineS[MAXV];
static s32 huff_ref(int which, void *buf, s32 *bitPos, s32 table, s32 line, s32 linbits, s32 end, s16 **val, u8 **sign) {
    s16 *v0 = *val, *mv = *val;
    u8 *g0 = *sign, *ms = *sign;
    s32 mBit = *bitPos, mRet, ret, nv, ns, rv, rs, k;

    nCalls[which]++;
    if (table >= 0 && table < 34) tableUse[table]++;
    linbitsCalls += linbits != 0;
    memcpy(saveV, v0, sizeof(saveV));
    memcpy(saveS, g0, sizeof(saveS));
    if (which == 1)
        mRet = mp3_decodeBigValues(buf, &mBit, table, line, linbits, end, &mv, &ms);
    else
        mRet = mp3_decodeCount1(buf, &mBit, table, line, end, &mv, &ms);
    nv = mv - v0;
    ns = ms - g0;
    if (nv < 0 || nv > MAXV || ns < 0 || ns > MAXV)
        fail(routine[which]);
    memcpy(mineV, v0, nv * 2);
    memcpy(mineS, g0, ns);
    memcpy(v0, saveV, sizeof(saveV));
    memcpy(g0, saveS, sizeof(saveS));

    bytes_in(E_BUF, buf, E_BUF_SIZE);
    for (k = 0; k < MAXV; k++) EH(E_VAL + 2 * k) = 0x5A5A, EB(E_SIGN + k) = 0xA5;
    EW(E_ARGS) = *bitPos;
    EW(E_ARGS + 4) = E_VAL;
    EW(E_ARGS + 8) = E_SIGN;
    ctx.r4 = R(E_BUF), ctx.r5 = R(E_ARGS), ctx.r6 = R(table), ctx.r7 = R(line);
    if (which == 1) {
        EW(E_SP + 0x10) = linbits, EW(E_SP + 0x14) = end, EW(E_SP + 0x18) = E_ARGS + 4, EW(E_SP + 0x1C) = E_ARGS + 8;
        call(func_151F8994);
    } else {
        EW(E_SP + 0x10) = end, EW(E_SP + 0x14) = E_ARGS + 4, EW(E_SP + 0x18) = E_ARGS + 8;
        call(func_151F8B4C);
    }
    ret = (s32)ctx.r2;
    rv = (EW(E_ARGS + 4) - (s32)E_VAL) / 2;
    rs = EW(E_ARGS + 8) - (s32)E_SIGN;
    if (rv < 0 || rv > MAXV || rs < 0 || rs > MAXV)
        fail("the original's pointers");
    for (k = 0; k < rv; k++) v0[k] = EH(E_VAL + 2 * k);
    for (k = 0; k < rs; k++) g0[k] = EB(E_SIGN + k);
    for (k = rv; k < MAXV; k++)
        if ((u16)EH(E_VAL + 2 * k) != 0x5A5A) fail("the original wrote values past its pointer");
    for (k = rs; k < MAXV; k++)
        if (EB(E_SIGN + k) != 0xA5) fail("the original wrote signs past its pointer");
    *bitPos = EW(E_ARGS);
    *val = v0 + rv;
    *sign = g0 + rs;
    if (mRet != ret || mBit != *bitPos || nv != rv || ns != rs || memcmp(mineV, v0, nv * 2) != 0 ||
        memcmp(mineS, g0, ns) != 0) {
        printf("table %d line %d end %d: ret %d/%d bit %d/%d values %d/%d signs %d/%d\n", table, line, end, mRet,
               ret, mBit, *bitPos, nv, rv, ns, rs);
        fail(routine[which]);
    }
    return ret;
}
s32 R_mp3_decodeBigValues(void *buf, s32 *bitPos, s32 table, s32 line, s32 linbits, s32 end, s16 **val, u8 **sign) {
    return huff_ref(1, buf, bitPos, table, line, linbits, end, val, sign);
}
s32 R_mp3_decodeCount1(void *buf, s32 *bitPos, s32 table, s32 line, s32 end, s16 **val, u8 **sign) {
    return huff_ref(2, buf, bitPos, table, line, 0, end, val, sign);
}

/* The IMDCTs: both update xr in place and write out and overlap (18 floats each). */
static void imdct_ref(int which, f32 *xr, s32 sb, f32 *out, f32 *overlap, f32 *window) {
    f32 sx[18], so[18], sv[18], mx[18], mo[18], mv[18], w[36];

    nCalls[which]++;
    memcpy(sx, xr, 72), memcpy(so, out, 72), memcpy(sv, overlap, 72);
    if (which == 3)
        mp3_imdctLong(xr, sb, out, overlap, window);
    else
        mp3_imdctShort(xr, sb, out, overlap);
    memcpy(mx, xr, 72), memcpy(mo, out, 72), memcpy(mv, overlap, 72);
    memcpy(xr, sx, 72), memcpy(out, so, 72), memcpy(overlap, sv, 72);

    floats_in(E_XR, xr, 18), floats_in(E_OUT, out, 18), floats_in(E_OVL, overlap, 18);
    ctx.r4 = R(E_XR), ctx.r5 = R(sb), ctx.r6 = R(E_OUT), ctx.r7 = R(E_OVL);
    if (which == 3) {
        floats_in(E_WIN, window, 36);
        EW(E_SP + 0x10) = E_WIN;
        call(func_151F8CF0);
        floats_out(E_WIN, w, 36, "mp3_imdctLong: window area");
        if (memcmp(w, window, sizeof(w)) != 0) fail("mp3_imdctLong wrote its window");
    } else {
        call(func_151F9BF0);
    }
    floats_out(E_XR, xr, 18, "xr area"), floats_out(E_OUT, out, 18, "out area");
    floats_out(E_OVL, overlap, 18, "overlap area");
    if (memcmp(mx, xr, 72) != 0 || memcmp(mo, out, 72) != 0 || memcmp(mv, overlap, 72) != 0) {
        printf("subband %d\n", sb);
        fail(routine[which]);
    }
}
void R_mp3_imdctLong(f32 *xr, s32 sb, f32 *out, f32 *overlap, f32 *window) { imdct_ref(3, xr, sb, out, overlap, window); }
void R_mp3_imdctShort(f32 *xr, s32 sb, f32 *out, f32 *overlap) { imdct_ref(4, xr, sb, out, overlap, NULL); }

/* ---- the ROM */
static u8 *rom;
static long romSize;
#define ROOT 0xAB1950 /* the asset table (port/tools/romasset.py) */
static const u8 *asset(int i, int j, s32 *size) {
    u32 t = ROOT, info = 0;
    int path[2] = { i, j };
    for (int d = 0; d < 2; d++) { /* entries are (offset from the table, info), big-endian */
        u32 e = t + path[d] * 8;
        t = t + (s32)be32(rom + e);
        info = be32(rom + e + 4);
    }
    if ((info & 0x70000000) != 0) {
        printf("asset %d/%d is compressed\n", i, j);
        exit(2);
    }
    *size = info & 0x0FFFFFFF;
    if (t + *size > (u32)romSize) {
        printf("asset %d/%d outside the ROM\n", i, j);
        exit(2);
    }
    return rom + t;
}
static void *copy_of(const u8 *p, s32 n) {
    void *q = malloc(n + 16);
    memcpy(q, p, n);
    memset((u8 *)q + n, 0, 16);
    return q;
}

typedef struct {
    const u8 *data;
    s32 size, pos;
} Stream;
static Stream streams[2];
static s32 read_stream(s32 handle, void *dst, s32 len, s32 offset) { /* as mp3_readStream */
    Stream *s = &streams[handle];
    if (offset != -1) s->pos = offset;
    if (s->pos + len > s->size) len = s->size - s->pos;
    if (len <= 0) return 0;
    memcpy(dst, s->data + s->pos, len);
    s->pos += len;
    return len;
}

static void compare_state(const u8 *n, const u8 *r, const char *when) {
    for (s32 k = 4; k < DECODER_FNPTRS; k++)
        if (n[k] != r[k]) {
            printf("decoder state differs at +0x%X %s\n", k, when);
            fail("decoder state");
        }
    nStateBytes += DECODER_FNPTRS - 4;
}

int main(int argc, char **argv) {
    FILE *f;
    u8 *bin;
    long binSize;
    s32 size, k, maxFrames;
    const u8 *p;

    if (argc < 5) {
        printf("usage: %s rom.z64 conker.us.bin maxframes id...\n", argv[0]);
        return 2;
    }
    f = fopen(argv[1], "rb");
    if (!f) return 2;
    fseek(f, 0, SEEK_END), romSize = ftell(f), fseek(f, 0, SEEK_SET);
    rom = malloc(romSize);
    if (fread(rom, 1, romSize, f) != (size_t)romSize) return 2;
    fclose(f);
    f = fopen(argv[2], "rb");
    if (!f) return 2;
    fseek(f, 0, SEEK_END), binSize = ftell(f), fseek(f, 0, SEEK_SET);
    bin = malloc(binSize);
    if (fread(bin, 1, binSize, f) != (size_t)binSize) return 2;
    fclose(f);
    maxFrames = atoi(argv[3]);

    if (mmap((void *)0x80000000, 0x800000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) !=
        (void *)0x80000000) {
        printf("cannot map the reference's memory at 0x80000000\n");
        return 2;
    }
    ctx.mips3_float_mode = 1;
    for (k = 0; k < E_CONST_SIZE; k += 4) EW(E_CONST + k) = be32(bin + E_CONST_BIN + k);

    /* the tables, as mp3_playStream loads them (and the port's loader converts 23/4 to host order) */
    p = asset(23, 4, &size);
    D_800E0E20 = malloc(size), R_D_800E0E20 = malloc(size);
    for (k = 0; k < size / 4; k++) D_800E0E20[k] = R_D_800E0E20[k] = be32(p + 4 * k);
    for (k = 0; k < size / 4; k++) EW(E_PTRS + 4 * k) = be32(p + 4 * k) + (k >= 1 && k < 34 ? E_TREES : 0);
    p = asset(23, 5, &size);
    D_800E0E24 = copy_of(p, size);
    bytes_in(E_LOOKUP, p, size);
    p = asset(23, 6, &size);
    D_800E0E28 = copy_of(p, size), R_D_800E0E28 = copy_of(p, size);
    bytes_in(E_TREES, p, size);
    EW(0x800E0E20) = E_PTRS;
    EW(0x800E0E24) = E_LOOKUP;
    gMp3Pow43Buffer = malloc(0x8000), R_gMp3Pow43Buffer = malloc(0x8000);
    if (mp3_initTables() != 1 || R_mp3_initTables() != 1) fail("mp3_initTables");

    for (int a = 4; a < argc; a++) {
        int id = atoi(argv[a]);
        long frames = 0, samples = 0;
        u8 *dn, *dr;
        p = asset(22, id, &size);
        streams[0].data = streams[1].data = p;
        streams[0].size = streams[1].size = size;
        streams[0].pos = streams[1].pos = 0;
        dn = mp3_open(0, read_stream, size);
        dr = R_mp3_open(1, read_stream, size);
        if (!dn || !dr) {
            printf("track %d: no frame\n", id);
            return 1;
        }
        compare_state(dn, dr, "after mp3_open");
        while (maxFrames == 0 || frames < maxFrames) {
            u8 *bn = NULL, *br = NULL;
            s32 cn = 0, cr = 0, rn, rr, en, er;
            /* 0 means no output this time (the reservoir still filling); the end of the stream is the player
             * state 3 that mp3_decodeFrame sets */
            PLAYER_STATE = 1;
            rn = mp3_decodeFrame(dn, &bn, &cn);
            en = PLAYER_STATE == 3;
            PLAYER_STATE = 1;
            rr = R_mp3_decodeFrame(dr, &br, &cr);
            er = PLAYER_STATE == 3;
            if (rn != rr || en != er || cn != cr || (bn ? bn - dn : -1) != (br ? br - dr : -1))
                fail("mp3_decodeFrame result");
            if (en) break;
            compare_state(dn, dr, "after a frame");
            frames++;
            if (rn != 0) {
                if (memcmp(bn, br, cn * BLOCK_SIZE) != 0) fail("output samples");
                samples += cn * (BLOCK_SIZE / 2);
            }
        }
        printf("track %3d: %5ld frames, %7ld output halfwords identical (%d bytes)\n", id, frames, samples, size);
        nFrames += frames, nSamples += samples;
    }
    printf("calls compared:");
    for (k = 0; k < 5; k++) printf(" %s %ld", routine[k], nCalls[k]);
    printf("\nHuffman tables used:");
    for (k = 0; k < 34; k++)
        if (tableUse[k]) printf(" %d", k);
    printf(" (%ld big_values calls with linbits)", linbitsCalls);
    printf("\nPASS: %ld frames, %ld output halfwords, %ld state bytes compared\n", nFrames, nSamples, nStateBytes);
    return 0;
}
