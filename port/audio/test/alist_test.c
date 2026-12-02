/* The fast paths of port/audio/rsp_hle/alist.c (ALIST_FAST: NEON and dual 16-bit multiply-adds) against the original
 * loops: port/audio/test/alist-test.sh builds this program twice, with and without -DALIST_NO_FAST, runs both on the
 * same pseudo-random commands and compares what they print: a hash of every output (the 4 KB buffer, the state written
 * to RAM, the filter table) after each call, one line per command kind. Inputs lean on the edge values (-32768,
 * 32767, 0, -1), overlapping and wrapping buffer ranges, and all the parameters the naudio list can pass. */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "rsp_hle/alist.h"
#include "rsp_hle/hle_internal.h"

void mp3_task(struct hle_t* hle, unsigned int index, uint32_t address);

static struct hle_t hle;
static unsigned char dram[0x1000000];

void HleWarnMessage(void *u, const char *m, ...) { (void)u; (void)m; }
void HleVerboseMessage(void *u, const char *m, ...) { (void)u; (void)m; }
void HleErrorMessage(void *u, const char *m, ...) { (void)u; (void)m; }
double *alist_prof;
unsigned long alist_prof_n[16];
double alist_prof_clock(void) { return 0; }

static uint32_t seed = 0x12345678u;
static uint32_t rnd(void) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; }
static int16_t rnd16(void) {
    static const int16_t edge[] = {-32768, 32767, -1, 0, 1, -32767, 16384, -16384};
    return (rnd() & 7) == 0 ? edge[rnd() & 7] : (int16_t)rnd();
}
static void fill16(void *p, unsigned bytes) {
    unsigned i;
    for (i = 0; i + 2 <= bytes; i += 2) { int16_t v = rnd16(); memcpy((uint8_t *)p + i, &v, 2); }
}
static uint64_t hash(uint64_t h, const void *p, unsigned n) {
    unsigned i;
    for (i = 0; i < n; i++) h = (h ^ ((const uint8_t *)p)[i]) * 1099511628211ull;
    return h;
}
/* a buffer offset: mostly inside the 4 KB with room, sometimes near the end (the wrap cases), even unless odd ok */
static unsigned off(unsigned room, int odd) {
    unsigned o = (rnd() & 3) == 0 ? 0x1000 - (rnd() % (room + 64)) : rnd() % (0x1000 - room);
    if (o > 0xfff) o = 0xfff;
    return odd ? o : o & ~1u;
}
static uint32_t ram_addr(void) { return 0x100000u + (rnd() & 0xfff8u); }

int main(void) {
    enum { N = 6000 };
    static const char *name[] = {"clear", "move", "mix", "envmix", "resample", "adpcm", "polef", "mp3"};
    uint64_t h[8];
    int i, k;
    hle.dram = dram;
    for (k = 0; k < 8; k++) h[k] = 1469598103934665603ull;
    fill16(dram + 0x100000, 0x11000);
    for (i = 0; i < N; i++) {
        for (k = 0; k < 8; k++) {
            uint32_t a = ram_addr();
            fill16(hle.alist_buffer, sizeof hle.alist_buffer);
            fill16(dram + a, 0x60);
            switch (k) {
            case 0: { unsigned d = off(0x400, 1), n = rnd() % 0x400; alist_clear(&hle, (uint16_t)(d + (rnd() & 1) * 0x1000), n); break; }
            case 1: {
                unsigned n = (rnd() % 0x200) & ~3u, i0 = off(n, 1), o = (rnd() & 1) ? off(n, 1) : (i0 + rnd() % 64 - 32) & 0xfff;
                alist_move(&hle, (uint16_t)o, (uint16_t)i0, (uint16_t)n);
                break;
            }
            case 2: {
                unsigned n = 2 * (rnd() % 0x180), i0 = off(n, 0), o = (rnd() & 3) ? off(n, 0) : (rnd() & 1) ? i0 : (i0 + 2 * (rnd() % 16)) & 0xffe;
                if (i0 + n > 0x1000 || o + n > 0x1000) n = 0; /* the original reads past the buffer otherwise */
                alist_mix(&hle, (uint16_t)o, (uint16_t)i0, (uint16_t)n, rnd16());
                break;
            }
            case 3: {
                int16_t vol[2] = {rnd16(), rnd16()}, target[2] = {rnd16(), rnd16()};
                int32_t rate[2] = {(int32_t)rnd() >> (rnd() % 24), (int32_t)rnd() >> (rnd() % 24)};
                static const unsigned naudio[5] = {0x9d0, 0xb40, 0xcb0, 0xe20, 0x4f0}; /* dry, wet, input */
                unsigned n = 2 * (rnd() % 0x100), d[5], j;
                for (j = 0; j < 5; j++) d[j] = (rnd() & 7) ? naudio[j] : off(n, 0);
                for (j = 0; j < 5; j++) if (d[j] + n > 0x1000) d[j] = 0x1000 - n;
                if (rnd() & 1) { /* sometimes ramps in the saved state that end inside the run */
                    int32_t st = (int32_t)rnd() >> 12;
                    memcpy(dram + a + 16, &st, 4);
                }
                for (j = 0; j < 2; j++) /* steady volumes: a rate or saved step of 0 */
                    if (rnd() & 1) { const int32_t zero = 0; rate[j] = (int32_t)(rnd() & 7) - 7 * (rnd() & 1); memcpy(dram + a + 16 + 4 * j, &zero, 4); }
                alist_envmix_lin(&hle, rnd() & 1, d[0], d[1], d[2], d[3], d[4], (uint16_t)n, rnd16(), rnd16(), vol,
                                 target, rate, a);
                break;
            }
            case 4: {
                unsigned n = 2 * (rnd() % 0x100), pitch = (rnd() & 0xffff) << 1, i0 = off(0x400, 0), o = (rnd() & 3) ? off(n, 0) : (i0 + 2 * (rnd() % 32)) & 0xffe;
                if (rnd() & 1) pitch = (rnd() & 1) ? 0x10000 : (rnd() & 0x1ffff);
                if (rnd() & 1) { uint16_t pa = rnd(); memcpy(dram + a + 8, &pa, 2); }
                alist_resample(&hle, rnd() & 1, false, (uint16_t)o, (uint16_t)(i0 + 8), (uint16_t)n, pitch, a);
                break;
            }
            case 5: {
                static int16_t book[16 * 16 + 16];
                unsigned n = 32 * (rnd() % 12), i0 = off(9 * 12, 1), o = (rnd() & 3) ? off(32 * 13, 0) : (i0 + 2 * (rnd() % 32)) & 0xffe;
                fill16(book, sizeof book);
                alist_adpcm(&hle, rnd() & 1, rnd() & 1, false, (uint16_t)o, (uint16_t)i0, (uint16_t)n, book,
                            ram_addr(), a);
                break;
            }
            case 6: {
                static int16_t table[16];
                unsigned n = 16 * (1 + rnd() % 40), i0 = off(n, 0), o = (rnd() & 1) ? i0 : off(n, 0);
                if (o + n > 0x1000) o = 0x1000 - n;
                fill16(table, sizeof table);
                alist_polef(&hle, rnd() & 1, (uint16_t)o, (uint16_t)i0, (uint16_t)n, (uint16_t)rnd(), table, a);
                h[k] = hash(h[k], table, sizeof table);
                break;
            }
            case 7:
                if (i % 4) continue; /* a quarter as many: each is 18 synthesis steps */
                fill16(dram + a, 0x490);
                fill16(hle.mp3_buffer, sizeof hle.mp3_buffer);
                mp3_task(&hle, (rnd() & 0xf) << 1, a);
                h[k] = hash(h[k], hle.mp3_buffer, sizeof hle.mp3_buffer);
                h[k] = hash(h[k], dram + a, 0x490);
                break;
            }
            h[k] = hash(h[k], hle.alist_buffer, sizeof hle.alist_buffer);
            h[k] = hash(h[k], dram + a, 0x60);
        }
    }
    for (k = 0; k < 8; k++) printf("%-8s %016llx\n", name[k], (unsigned long long)h[k]);
    return 0;
}
