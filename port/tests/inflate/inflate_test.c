/* Test of the inflater's C rewrite (port/hasm/inflate.c) on every compressed asset of the ROM.
 *
 * Each asset the ROM's tables reach (the root table at 0xAB1950 and the tables below it, as port/tools/romasset.py
 * walks them) is unpacked three ways, one after the other in ROM order:
 *   N  the rewrite (port_inflate), with its own work area and fixed tables;
 *   R  the original routines, recompiled by the reference runtime (boot_decompress = func_10006240 ..
 *      boot_initInflateFixedTables = func_1000709C, extracted at build time, never committed), on an emulated
 *      big-endian memory mapped here at the N64 addresses (a word in host order, a byte at address ^ 3);
 *   P  puff (zlib's reference inflater), which the port used before.
 * The output must be the same three times; the work area (kept from one asset to the next, as the game keeps
 * gDecompressWork) and the fixed tables (boot_initInflateFixedTables, once) must hold the same bytes in N and R,
 * N's in N64 byte order. Prints the counts and the furthest work area byte the tables reached.
 *
 *   inflate-test.elf <baserom.us.z64> <conker.us.bin>
 * (conker.us.bin, the N64 build's code image, gives the original's tables at 0x8002C0C0.)
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "recomp.h"
#include "puff.h"

typedef int32_t s32;
typedef uint32_t u32;
typedef uint8_t u8;

void func_10006240(uint8_t *rdram, recomp_context *ctx); /* boot_decompress */
void func_1000709C(uint8_t *rdram, recomp_context *ctx); /* boot_initInflateFixedTables */
s32 port_inflate(const void *src, void *dst, void *work);
void boot_initInflateFixedTables(void);

#define EB(a) (*(u8 *)(uintptr_t)((u32)(a) ^ 3))
enum {
    R_FIXED = 0x8003BE90, R_FIXED_SIZE = 0xA50, /* D_8003BE90 .. gInflateFixedDistTable's end */
    R_TABLES = 0x8002C0C0, R_TABLES_SIZE = 0xF0, /* gInflateMaskBits .. gInflateDistExtraBits */
    R_SP = 0x803F0000,
    R_DST = 0x80400000, R_SRC = 0x80800000, R_MAX = 0x400000,
    R_WORK = 0x80C00000, /* the work area, with room past its 0x2000 bytes */
    N_WORK = 0x80D00000, N_FIXED = 0x80E3BE90, /* the rewrite's (the link puts D_8003BE90 there) */
    WORK_SIZE = 0x2000, WORK_ROOM = 0x10000,
    ROOT = 0xAB1950,
};

static u8 *rom;
static long romSize;
static recomp_context ctx;
static u32 *assets;
static long nAssets, maxAssets;

static u32 be32(const u8 *p) {
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3];
}
static void fail(const char *what, u32 addr) {
    printf("MISMATCH: %s (asset at ROM %#x)\n", what, addr);
    exit(1);
}

/* the tables' entries: (offset from the table, info); info bits 28-30 = 1 is a deflate block, others may be tables */
static u8 *seen; /* per 8 bytes of ROM: the least depth a table there was walked at (0xFF: never) */
static void walk(u32 table, int depth) {
    u32 first, n, i;
    if (table + 8 > (u32)romSize || seen[table >> 3] <= depth) return;
    seen[table >> 3] = (u8)depth;
    first = be32(rom + table);
    if (first < 8 || first > 0x100000 || (first & 7) != 0 || table + first > (u32)romSize) return;
    n = first / 8;
    for (i = 0; i < n; i++) {
        s32 off = (s32)be32(rom + table + 8 * i);
        u32 info = be32(rom + table + 8 * i + 4), addr = table + off;
        if (off <= 0 || addr + 8 > (u32)romSize) continue;
        if ((info & 0x70000000) == 0x10000000) {
            if (nAssets == maxAssets) assets = realloc(assets, (maxAssets = maxAssets * 2 + 1024) * sizeof(u32));
            assets[nAssets++] = addr;
        } else if (depth < 5 && (info & 0x0FFFFFFF) >= 16) {
            walk(addr, depth + 1);
        }
    }
}
static int cmp_u32(const void *a, const void *b) {
    u32 x = *(const u32 *)a, y = *(const u32 *)b;
    return x < y ? -1 : x > y;
}

static void call(void (*f)(uint8_t *, recomp_context *)) {
    ctx.r29 = (gpr)(int32_t)R_SP;
    ctx.r31 = 0;
    ctx.r28 = 0; /* $gp, which boot_initInflateFixedTables's tables never take (the rewrite assumes 0) */
    f(NULL, &ctx);
    if ((u32)ctx.r29 != R_SP) fail("stack pointer not restored", 0);
}

int main(int argc, char **argv) {
    FILE *f;
    u8 *bin, *pdst, *ndst, *nwork = (u8 *)N_WORK;
    long binSize, i, k, nPuffFail = 0, nSame = 0, total = 0, reach = 0, n1172 = 0;
    if (argc < 3) return 2;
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
    if (mmap((void *)0x80000000, 0x1000000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) !=
        (void *)0x80000000) {
        printf("cannot map the memory at 0x80000000\n");
        return 2;
    }
    ctx.mips3_float_mode = 1;
    for (k = 0; k < R_TABLES_SIZE; k++) EB(R_TABLES + k) = bin[0x2C0C0 + k];
    pdst = malloc(R_MAX), ndst = malloc(R_MAX);

    /* the fixed block's tables, once, as boot_mainThread builds them */
    call(func_1000709C);
    boot_initInflateFixedTables();
    for (k = 0; k < R_FIXED_SIZE; k++)
        if (EB(R_FIXED + k) != ((u8 *)N_FIXED)[k]) fail("the fixed tables", 0);

    seen = malloc(romSize / 8 + 1);
    memset(seen, 0xFF, romSize / 8 + 1);
    walk(ROOT, 0);
    qsort(assets, nAssets, sizeof(u32), cmp_u32);
    for (i = 0; i < nAssets; i++) {
        u32 addr = assets[i], header = be32(rom + addr), skip = (header >> 16) == 0x1172 ? 2 : 4;
        unsigned long plen = R_MAX, slen;
        s32 nout, rout;
        if (i > 0 && addr == assets[i - 1]) continue;
        if (skip == 2) n1172++;
        slen = romSize - addr - skip;
        if (puff(pdst, &plen, rom + addr + skip, &slen) != 0 || (skip == 4 && plen != (header & 0x7FFFFFFF))) {
            nPuffFail++; /* not a block (a table entry the walk misread) or not one puff takes */
            continue;
        }
        /* N */
        nout = port_inflate(rom + addr, ndst, nwork);
        /* R: the block copied into its memory; boot_decompress(src, dst, work) */
        for (k = 0; k < (long)(slen + skip + 16) && addr + k < (u32)romSize; k++) EB(R_SRC + k) = rom[addr + k];
        ctx.r4 = (gpr)(int32_t)R_SRC, ctx.r5 = (gpr)(int32_t)R_DST, ctx.r6 = (gpr)(int32_t)R_WORK;
        call(func_10006240);
        rout = (s32)ctx.r2;
        if (nout != (s32)plen) fail("the rewrite's size differs from puff's", addr);
        if (rout != nout) fail("the rewrite's size differs from the original's", addr);
        if (memcmp(ndst, pdst, plen) != 0) fail("the rewrite's output differs from puff's", addr);
        for (k = 0; k < (long)plen; k++)
            if (EB(R_DST + k) != ndst[k]) fail("the rewrite's output differs from the original's", addr);
        for (k = 0; k < WORK_ROOM; k++)
            if (EB(R_WORK + k) != nwork[k]) {
                printf("work area byte +%#lx: original %02X, rewrite %02X\n", k, EB(R_WORK + k), nwork[k]);
                fail("the work area differs", addr);
            }
        for (k = WORK_ROOM - 1; k > reach; k--)
            if (nwork[k] != 0) break;
        if (k > reach) reach = k;
        nSame++;
        total += plen;
    }
    printf("%ld table entries marked compressed, %ld deflate blocks (%ld with the 0x1172 header), %ld bytes: output and work "
           "area identical (N, R; output also P)\n", nAssets, nSame, n1172, total);
    printf("%ld entries skipped (puff rejects them: not deflate blocks)\n", nPuffFail);
    printf("the tables reached work area byte +%#lx (the area is %#x bytes)\n", reach, WORK_SIZE);
    printf("%s\n", reach < WORK_SIZE ? "PASS" : "FAIL: the tables run past the work area");
    return reach < WORK_SIZE ? 0 : 1;
}
