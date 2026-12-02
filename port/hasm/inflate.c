/* C rewrite of Rare's inflater (init/Boot/Inflate/decompress.s .. inflatetables.s): gzip 1.2's inflate.c, written by
 * hand in assembly, with its Huffman tables built into a work area the caller passes (gDecompressWork for the
 * game's loaders). The output is plain deflate; what this rewrite keeps is the work area: every table entry is
 * written where and when the assembly writes it, in N64 byte order (e, b, then n big-endian), and nothing else
 * there is touched. Part of that area is also the shadow's face flags (gShadowFaceFlags, levelmodels.c), which the
 * game reads after a decompression has overwritten them.
 *
 * The assembly's register state becomes the Inflate structure: the input ($s7), the bit buffer ($gp) and its bit
 * count ($fp), the output base ($f16), position ($f17) and limit ($f18), the work area ($s6) and its next free
 * entry ($f19). Differences from gzip that are kept: the table-size search lacks gzip's later `if (j < z)` guard
 * (so the first table of a code is sometimes twice as large, and its upper half partly unwritten); an entry for a
 * code without a value (e = 99) keeps the n of the entry made before it, which for the first one is the bit buffer;
 * literals are not checked against the limit, copies and stored blocks are; a fixed block ignores errors; the
 * code-length code's own build result is not checked. The assembly's stack frame is not reproduced (its arrays are
 * locals here; no array element is read before this call writes it).
 */
#include <ultra64.h>
#include "conker/boot.h"

typedef struct {
    const u8 *in; /* $s7 */
    u32 bb;       /* $gp: the bit buffer */
    s32 bk;       /* $fp: the bits in it */
    u8 *out;      /* $f16: the output */
    s32 outPos;   /* $f17 */
    s32 limit;    /* $f18: copies and stored blocks must end below out + limit */
    u8 *work;     /* $s6: the tables, 4-byte entries */
    s32 hufts;    /* $f19: the next free entry of the work area */
} Inflate;

/* the tables in inflateblock.s's .rodata */
static const u16 gInflateMaskBits[17] = {0x0000, 0x0001, 0x0003, 0x0007, 0x000F, 0x001F, 0x003F, 0x007F, 0x00FF,
                                         0x01FF, 0x03FF, 0x07FF, 0x0FFF, 0x1FFF, 0x3FFF, 0x7FFF, 0xFFFF};
static const u16 gInflateCopyLengths[31] = {3,  4,  5,  6,  7,  8,  9,  10,  11,  13,  15,  17,  19,  23, 27, 31,
                                            35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258, 0,  0};
static const u16 gInflateCopyDists[30] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,    49,    65,    97,   129,
                                          193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const u8 gInflateCodeLengthOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
static const u8 gInflateLengthExtraBits[31] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
                                               3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0, 99, 99};
static const u8 gInflateDistExtraBits[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
                                             7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

/* inflatefixed.s's .bss, at their N64 addresses (the linker places them): the fixed block's tables, built at boot */
extern u8 D_8003BE90[], gInflateFixedLitTable[], gInflateFixedDistTable[];

/* mask_bits[e]; a valid stream never asks for more than 16 bits (past that the assembly reads the next table) */
static u32 mask(s32 e) {
    return gInflateMaskBits[(u32)e > 16 ? 16 : e];
}

static void need(Inflate *z, s32 n) { /* NEEDBITS: lbu, sllv, or, addiu 8 */
    while (z->bk < n) {
        z->bb |= (u32)*z->in++ << (z->bk & 31);
        z->bk += 8;
    }
}
static void dump(Inflate *z, s32 n) { /* DUMPBITS: srlv, subu */
    z->bb >>= n & 31;
    z->bk -= n;
}

static u32 ent_n(const u8 *t) {
    return ((u32)t[2] << 8) | t[3];
}
static void put16(u8 *p, u32 v) { /* sh */
    p[0] = (u8)(v >> 8);
    p[1] = (u8)v;
}

/* boot_huftBuild: b, the code lengths of n codes; values below s are simple (literals, end of block), the others
 * take their base and extra bits from d and e; *t gets the index of the first table, *m the lookup bits (in and
 * out). Returns 0, or 1 for n == 0 or an incomplete code (the tables are built either way). */
static s32 huftBuild(Inflate *z, const s32 *b, s32 n, s32 s, const u16 *d, const u8 *e, u16 *t, s32 *m) {
    s32 c[17]; /* sp+0x00: codes per length */
    u8 *u[16]; /* sp+0x44: the table at each level */
    s32 v[288]; /* sp+0x84: the values in order of length */
    s32 x[17]; /* sp+0x504: offsets into v, then the code at each level */
    u8 *W = z->work;
    u8 *link = NULL; /* t8: where the next table's index goes (NULL: *t) */
    u8 *q = NULL; /* t6 */
    u32 rn = z->bb; /* gp: r.v.n */
    s32 re = 0, rb = 0; /* s4, s5 */
    s32 hufts = z->hufts; /* s3 */
    s32 a, f, g, h, i, j, k, l, w, y, zz, pi, jj;
    if (n == 0) return 1; /* .L10006DE8 */
    for (i = 0; i < 17; i++) c[i] = 0;
    for (i = 0; i < n; i++) c[b[i]]++; /* .L100069C8 */
    l = *m;
    if (c[0] == n) { /* .L10006DF0 */
        *t = 0;
        *m = 0;
        return 0;
    }
    for (j = 1; j <= 16; j++) /* .L10006A04 */
        if (c[j] != 0) break;
    k = j;
    if (l < j) l = j;
    for (i = 16; i != 0; i--) /* .L10006A30 */
        if (c[i] != 0) break;
    g = i;
    if (i < l) l = i;
    *m = l;
    y = 1 << (j & 31);
    while (j < i) { /* .L10006A78 */
        y -= c[j];
        j++;
        y <<= 1;
    }
    a = c[i]; /* .L10006A94 */
    c[i] = y;
    y -= a;
    x[1] = 0;
    jj = 0;
    for (i--, pi = 1; i != 0; i--, pi++) { /* .L10006ABC */
        jj += c[pi];
        x[pi + 1] = jj;
    }
    for (i = 0; i < n; i++) /* .L10006AEC */
        if ((jj = b[i]) != 0) v[x[jj]++] = i;
    x[0] = 0;
    i = 0;
    pi = 0;
    h = -1;
    w = -l;
    u[0] = NULL;
    zz = 0;
    for (; k <= g; k++) { /* func_10006D74 */
        a = c[k];
        if (a == 0) continue;
        a--;
        for (;;) {
            while (k > w + l) { /* func_10006C40 */
                w += l;
                h++;
                zz = g - w; /* .L10006B48 */
                if (l < zz) zz = l;
                j = k - w;
                f = 1 << (j & 31);
                if (a + 1 < f) {
                    s32 xp = k;
                    f -= a + 1;
                    j++; /* no `if (j < z)` before it, unlike gzip */
                    if (j < zz) {
                        for (;;) { /* .L10006B98 */
                            s32 cx = c[++xp];
                            f <<= 1;
                            if (!(cx < f)) break;
                            j++;
                            f -= cx;
                            if (!(j < zz)) break;
                        }
                    }
                }
                zz = 1 << (j & 31); /* .L10006BBC */
                q = W + hufts * 4;
                if (link == NULL) *t = (u16)(hufts + 1);
                else put16(link, hufts + 1);
                link = q + 2;
                put16(link, 0);
                q += 4;
                u[h] = q;
                if (h != 0) {
                    u8 *p;
                    x[h] = i;
                    rb = l;
                    re = j + 16;
                    rn = hufts + 1;
                    p = u[h - 1] + ((u32)i >> ((w - l) & 31)) * 4;
                    p[0] = (u8)re;
                    p[1] = (u8)rb;
                    put16(p + 2, rn);
                }
                hufts += zz + 1; /* .L10006C34 */
            }
            rb = k - w;
            if (pi >= n) {
                re = 99; /* rn: the previous entry's */
            } else if (v[pi] < s) { /* .L10006C70 */
                rn = v[pi];
                re = v[pi] < 256 ? 16 : 15;
                pi++;
            } else { /* .L10006C9C */
                rn = d[v[pi] - s];
                re = e[v[pi] - s];
                pi++;
            }
            f = 1 << ((k - w) & 31); /* func_10006CBC */
            for (jj = (s32)((u32)i >> (w & 31)); jj < zz; jj += f) { /* .L10006D00 */
                u8 *p = q + jj * 4;
                p[0] = (u8)re;
                p[1] = (u8)rb;
                put16(p + 2, rn);
            }
            jj = 1 << ((k - 1) & 31); /* .L10006D10 */
            while (i & jj) {
                i ^= jj;
                jj = (s32)((u32)jj >> 1);
            }
            i ^= jj;
            while ((i & ((1 << (w & 31)) - 1)) != x[h]) { /* func_10006D48 */
                h--;
                w -= l;
            }
            if (a == 0) break;
            a--;
        }
    }
    z->hufts = hufts; /* .L10006D98 */
    return y != 0 && g != 1;
}

/* boot_inflateCodes: decodes a block's codes with the literal/length table tl and the distance table td (lookup
 * bits bl and bd); subtables are found through the work area. 0 at the end of the block, 1 on an error. */
static s32 inflateCodes(Inflate *z, const u8 *tl, const u8 *td, s32 bl, s32 bd) {
    u8 *slide = z->out;
    s32 lim = z->limit, w = z->outPos;
    u32 ml = mask(bl), md = mask(bd);
    const u8 *t;
    s32 e, n, d;
    for (;;) {
        need(z, bl); /* func_10006E2C */
        t = tl + (z->bb & ml) * 4;
        e = t[0];
        while (e > 16) { /* .L10006E74 */
            if (e == 99) return 1;
            e -= 16;
            dump(z, t[1]);
            need(z, e);
            t = z->work + ((mask(e) & z->bb) + ent_n(t)) * 4;
            e = t[0];
        }
        dump(z, t[1]); /* .L10006ED8 */
        if (e == 16) {
            slide[w++] = (u8)ent_n(t);
            continue;
        }
        if (e == 15) { /* .L10007088 */
            z->outPos = w;
            return 0;
        }
        need(z, e); /* .L10006F14 */
        n = ent_n(t) + (mask(e) & z->bb);
        dump(z, e);
        need(z, bd);
        t = td + (z->bb & md) * 4; /* .L10006F70 */
        e = t[0];
        while (e > 16) { /* .L10006F8C */
            if (e == 99) return 1;
            e -= 16;
            dump(z, t[1]);
            need(z, e);
            t = z->work + ((mask(e) & z->bb) + ent_n(t)) * 4;
            e = t[0];
        }
        dump(z, t[1]); /* .L10006FFC */
        need(z, e);
        d = w - (s32)(mask(e) & z->bb) - (s32)ent_n(t);
        dump(z, e);
        if (!(w + n < lim)) return 1;
        {
            u8 *src = slide + d, *dst = slide + w;
            u8 *end;
            w += n;
            end = slide + w;
            do { /* .L1000706C */
                *dst++ = *src++;
            } while (dst != end);
        }
    }
}

/* boot_inflateStored */
static s32 inflateStored(Inflate *z) {
    s32 w = z->outPos, n;
    u8 *p;
    dump(z, z->bk & 7);
    need(z, 16);
    n = z->bb & 0xFFFF;
    dump(z, 16);
    need(z, 16);
    if (n != (s32)(~z->bb & 0xFFFF)) return 1;
    dump(z, 16);
    if (!(w + n < z->limit)) return 1;
    p = z->out + w;
    w += n;
    while (n-- != 0) { /* .L100068D4 */
        need(z, 8);
        *p++ = (u8)z->bb;
        dump(z, 8);
    }
    z->outPos = w;
    return 0;
}

/* boot_inflateFixed: the tables boot_initInflateFixedTables built (their subtables are found from D_8003BE90);
 * returns 0 whatever boot_inflateCodes gives */
static s32 inflateFixed(Inflate *z) {
    u8 *work = z->work;
    z->work = D_8003BE90;
    inflateCodes(z, gInflateFixedLitTable, gInflateFixedDistTable, 7, 5);
    z->work = work;
    return 0;
}

/* boot_inflateDynamic */
static s32 inflateDynamic(Inflate *z) {
    s32 ll[286 + 30]; /* sp+0x548 */
    u16 tl, td; /* sp+0xA38, sp+0xA3A */
    s32 bl, bd; /* sp+0xA3C, sp+0xA40 */
    s32 nl, nd, nb, n, i, j, l, idx;
    u32 m;
    const u8 *t;
    need(z, 14);
    nl = (z->bb & 0x1F) + 257;
    nd = ((z->bb & 0x3E0) >> 5) + 1;
    nb = ((z->bb & 0x3C00) >> 10) + 4;
    dump(z, 14);
    if (!(nl < 287) || !(nd < 31)) return 1;
    j = 0;
    do { /* .L10006498 */
        need(z, 3);
        ll[gInflateCodeLengthOrder[j]] = z->bb & 7;
        dump(z, 3);
        j++;
    } while (j < nb);
    for (; j < 19; j++) ll[gInflateCodeLengthOrder[j]] = 0; /* .L100064F8 */
    bl = 7;
    huftBuild(z, ll, 19, 19, NULL, NULL, &tl, &bl); /* its result is not checked */
    m = mask(bl);
    n = nl + nd;
    i = 0;
    l = 0;
    while (i < n) { /* .L10006580 */
        need(z, bl);
        idx = (z->bb & m) + tl;
        t = z->work + idx * 4;
        dump(z, t[1]);
        j = ent_n(t);
        if (j < 16) {
            ll[i++] = j;
            l = j;
        } else if (j == 16) { /* .L100065F8 */
            need(z, 2);
            j = (z->bb & 3) + 3;
            dump(z, 2);
            if (n < i + j) return 1;
            do ll[i++] = l;
            while (--j != 0);
        } else if (j == 17) { /* .L10006670 */
            need(z, 3);
            j = (z->bb & 7) + 3;
            dump(z, 3);
            if (n < i + j) return 1;
            do ll[i++] = 0;
            while (--j != 0);
            l = 0;
        } else { /* .L100066E8 */
            need(z, 7);
            j = (z->bb & 0x7F) + 11;
            dump(z, 7);
            if (n < i + j) return 1;
            do ll[i++] = 0;
            while (--j != 0);
            l = 0;
        }
    }
    bl = 9; /* .L1000675C */
    if (huftBuild(z, ll, nl, 257, gInflateCopyLengths, gInflateLengthExtraBits, &tl, &bl) != 0) return 1;
    bd = 6;
    if (huftBuild(z, ll + nl, nd, 0, gInflateCopyDists, gInflateDistExtraBits, &td, &bd) != 0) return 1;
    if (inflateCodes(z, z->work + tl * 4, z->work + td * 4, bl, bd) != 0) return 1;
    return 0;
}

/* boot_inflateBlock: *last gets the block's last-block bit */
static s32 inflateBlock(Inflate *z, s32 *last) {
    s32 type;
    need(z, 3);
    *last = z->bb & 1;
    type = (z->bb >> 1) & 3;
    dump(z, 3);
    if (type == 2) return inflateDynamic(z);
    if (type == 0) return inflateStored(z);
    if (type == 1) return inflateFixed(z);
    return 2;
}

/* boot_inflate */
static s32 inflate(Inflate *z) {
    s32 last;
    z->bb = 0;
    z->bk = 0;
    do {
        s32 r;
        z->hufts = 0; /* each block's tables start at the work area's first entry */
        r = inflateBlock(z, &last);
        if (r != 0) return r;
    } while (last == 0);
    return 0;
}

static s32 inflate_stream(const u8 *src, u8 *dst, u8 *work, s32 limit) {
    Inflate z;
    z.in = src + 2;
    if ((((u32)src[0] << 8) | src[1]) != 0x1172) z.in += 2; /* a 4-byte header (the size), or the halfword 0x1172 */
    z.out = dst;
    z.outPos = 0;
    z.limit = limit;
    z.work = work;
    if (inflate(&z) != 0) return 0;
    return z.outPos;
}

/* boot_inflateStream: unpacks src to dst with the tables in work; returns the unpacked size, 0 on an error. A copy
 * or stored block must end below the source (when it is after dst) and the work area (when it is at or after dst) */
s32 boot_inflateStream(void *src, void *dst, void *work) {
    s32 limit = 0x70000000, t;
    t = (s32)(u32)src - (s32)(u32)dst;
    if (t > 0) limit = t;
    t = (s32)(u32)work - (s32)(u32)dst;
    if (t >= 0 && t < limit) limit = t;
    return inflate_stream((const u8 *)src, (u8 *)dst, (u8 *)work, limit);
}

/* boot_decompress. PORT_TIME_LOAD=1 (port/platform/os_dev.c) adds up its CPU time and output for the load report. */
extern double host_cpu_seconds(void);
extern int gPortTimeLoad;
double gPortInflateSeconds;
u32 gPortInflateStreams, gPortInflateBytes;
s32 boot_decompress(void *src, void *dst, void *work) {
    double t0;
    s32 n;
    if (!gPortTimeLoad) return boot_inflateStream(src, dst, work);
    t0 = host_cpu_seconds();
    n = boot_inflateStream(src, dst, work);
    gPortInflateSeconds += host_cpu_seconds() - t0;
    gPortInflateStreams++;
    gPortInflateBytes += n > 0 ? (u32)n : 0;
    return n;
}

/* For the port's own unpacking (the game data at startup, port/platform/romdata.c) and tests: as
 * boot_inflateStream, without the limit (the source and the output are host buffers) */
s32 port_inflate(const void *src, void *dst, void *work) {
    return inflate_stream((const u8 *)src, (u8 *)dst, (u8 *)work, 0x70000000);
}

/* boot_initInflateFixedTables: the fixed block's tables, from D_8003BE90 (the literal table's first entry is
 * gInflateFixedLitTable, the distance table's gInflateFixedDistTable) */
void boot_initInflateFixedTables(void) {
    Inflate z;
    s32 ll[288]; /* sp+0x548 */
    u16 t;
    s32 m, i;
    z.work = D_8003BE90;
    z.hufts = 0;
    z.bb = 0; /* the boot code's $gp: no entry takes it (every code of these tables has a value) */
    for (i = 0; i < 144; i++) ll[i] = 8;
    for (; i < 256; i++) ll[i] = 9;
    for (; i < 280; i++) ll[i] = 7;
    for (; i < 288; i++) ll[i] = 8;
    m = 7;
    huftBuild(&z, ll, 288, 257, gInflateCopyLengths, gInflateLengthExtraBits, &t, &m);
    for (i = 0; i < 30; i++) ll[i] = 5;
    m = 5;
    huftBuild(&z, ll, 30, 0, gInflateCopyDists, gInflateDistExtraBits, &t, &m);
}
