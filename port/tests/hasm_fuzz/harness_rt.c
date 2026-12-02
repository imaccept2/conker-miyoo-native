/* The differential test's runtime: N64 RAM at its addresses, the game's code and data from the N64 build's code image
 * (conker/build/conker.us.bin, git-ignored, made from the user's ROM), the recompiled originals' registers, cases,
 * comparisons and the report. Built as a host file (glibc headers) with the reference runtime's rt/recomp.h.
 *
 *   hasm-fuzz.elf <conker.us.bin> [family]
 *   HASM_FUZZ_CASES=n (3000)  HASM_FUZZ_SEED=n  HASM_FUZZ_ONLY=f1,f2  HASM_FUZZ_FULL=n (cases per function whose
 *   whole RAM is compared, 32)  HASM_FUZZ_VERBOSE=1 (every failing case)
 */
#define _GNU_SOURCE
#include <fenv.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
#include "recomp.h"
#include "harness.h"

#define RAM_SIZE 0x800000u
#define CMP_SIZE 0x400000u           /* the game's RAM: compared in full-check cases */
#define REF_STACK_LO 0x803F0000u     /* the original's stack (excluded from comparisons) */
#define REF_SP 0x803FF000u
#define RW(a) (*(uint32_t *)(uintptr_t)(uint32_t)(a))

extern const struct { unsigned vram; recomp_func_t *fn; const char *name; } ref_fns[];
extern const int ref_nfns;

/* ------------------------------------------------------------------ memory */
static void map_at(uint32_t addr, size_t size, int fd) {
    void *want = (void *)(uintptr_t)addr;
    void *p = mmap(want, size, PROT_READ | PROT_WRITE, (fd >= 0 ? MAP_SHARED : MAP_PRIVATE | MAP_ANONYMOUS) | MAP_FIXED,
                   fd, 0);
    if (p != want) { fprintf(stderr, "cannot map %zx bytes at %08X\n", size, addr); exit(2); }
}

static void put_words(uint32_t dst, const uint8_t *src, size_t n) {
    for (size_t i = 0; i + 4 <= n; i += 4)
        RW(dst + i) = ((uint32_t)src[i] << 24) | (src[i + 1] << 16) | (src[i + 2] << 8) | src[i + 3];
}

static uint8_t *pristine;   /* the RAM after loading */

static void mem_init(const char *bin_path) {
    int fd = (int)syscall(SYS_memfd_create, "rdram", 0);
    if (fd < 0 || ftruncate(fd, RAM_SIZE) != 0) { fprintf(stderr, "no memory for the N64 RAM\n"); exit(2); }
    map_at(0x80000000u, RAM_SIZE, fd);  /* KSEG0 */
    map_at(0xA0000000u, RAM_SIZE, fd);  /* KSEG1: the same memory */
    map_at(0x10000000u, RAM_SIZE, fd);  /* the TLB view .init runs in */
    map_at(0x15000000u, 0x200000, -1);  /* .game code pages (tables live in them) */
    FILE *f = fopen(bin_path, "rb");
    if (!f) { fprintf(stderr, "cannot open %s\n", bin_path); exit(2); }
    static uint8_t bin[0x260000];
    size_t n = fread(bin, 1, sizeof bin, f);
    fclose(f);
    if (n != 0x25A5D8) { fprintf(stderr, "%s: %zu bytes, expected the N64 build's code image (0x25A5D8)\n", bin_path, n); exit(2); }
    /* the sections as the reference runtime has them once the game has booted (conker/build/conker.us.elf) */
    put_words(0x80001000u, bin + 0x1000, 0x280D0);    /* .init */
    put_words(0x800290D0u, bin + 0x290D0, 0x43E0);    /* .init_data */
    put_words(0x15000000u, bin + 0x2D4B0, 0x1FA130);  /* .game */
    put_words(0x80082B20u, bin + 0x2275E0, 0x2E2A0);  /* .game_data */
    pristine = malloc(CMP_SIZE);
    memcpy(pristine, (void *)(uintptr_t)0x80000000u, CMP_SIZE);
}

void *h_ptr(hu32 addr) { return (void *)(uintptr_t)addr; }
hu32 h_addr(const void *p) { return (hu32)(uintptr_t)p; }
void h_w32(hu32 addr, hu32 v) { RW(addr) = v; }
void h_wf(hu32 addr, float v) { memcpy(h_ptr(addr), &v, 4); }
hu32 h_r32(hu32 addr) { return RW(addr); }
float h_rf(hu32 addr) { float f; memcpy(&f, h_ptr(addr), 4); return f; }
void h_w16n(hu32 addr, unsigned short v, int side) { *(uint16_t *)h_ptr(side == H_REF ? addr ^ 2 : addr) = v; }
void h_w8n(hu32 addr, unsigned char v, int side) { *(uint8_t *)h_ptr(side == H_REF ? addr ^ 3 : addr) = v; }

/* the byte map of one word: native byte p is the original's byte map[p] */
static int word_map(const char **lp, const char *layout, hu32 *field_left, char *kind, int map[4]) {
    int p = 0;
    while (p < 4) {
        if (*field_left == 0) {
            const char *l = *lp;
            if (!*l) l = layout;
            *kind = *l++;
            *field_left = 1;
            if (*l >= '0' && *l <= '9') { *field_left = (hu32)strtoul(l, (char **)&l, 10); }
            *lp = l;
        }
        int s = *kind == 'w' || *kind == 'f' || *kind == 'p' ? 4 : *kind == 'h' ? 2 : *kind == 'b' ? 1 : *kind == 'd' ? 8 : 0;
        if (s == 0 || p % (s > 4 ? 4 : s)) { fprintf(stderr, "bad layout '%s'\n", layout); exit(2); }
        if (s == 8) { /* a doubleword: the original keeps the high word first; native is little-endian */
            if (p) { fprintf(stderr, "bad layout '%s'\n", layout); exit(2); }
            for (int k = 0; k < 4; k++) map[k] = 4 + k; /* this word takes the other's bytes: handled by the caller */
            (*field_left)--;
            return 8;
        }
        for (int k = 0; k < s; k++) map[p + k] = s == 4 ? p + k : ((p ^ (4 - s)) + k);
        p += s;
        (*field_left)--;
    }
    return 4;
}

static void convert(uint8_t *buf, hu32 size, const char *layout, int to_ref) {
    const char *l = layout;
    hu32 left = 0;
    char kind = 0;
    for (hu32 off = 0; off + 4 <= size;) {
        int map[4];
        int n = word_map(&l, layout, &left, &kind, map);
        if (n == 8) {
            uint8_t t[4];
            memcpy(t, buf + off, 4); memcpy(buf + off, buf + off + 4, 4); memcpy(buf + off + 4, t, 4);
            off += 8;
            continue;
        }
        uint8_t in[4], out[4];
        memcpy(in, buf + off, 4);
        for (int p = 0; p < 4; p++) {
            if (to_ref) out[map[p]] = in[p];
            else out[p] = in[map[p]];
        }
        memcpy(buf + off, out, 4);
        off += 4;
    }
}

void h_to_ref(hu32 addr, hu32 size, const char *layout) { convert(h_ptr(addr), size, layout, 1); }

/* ------------------------------------------------------------------ the recompiled original */
static recomp_context rctx;

void ref_begin(void) {
    memset(&rctx, 0, sizeof rctx);
    rctx.mips3_float_mode = 1;
    rctx.f_odd = &rctx.f1.u32l;
    rctx.status_reg = 0x24000000u;
    rctx.r29 = (gpr)(int32_t)REF_SP;
    rctx.r31 = (gpr)(int32_t)0x80000180u;
}
void ref_a(int i, hu32 v) { (&rctx.r4)[i] = (gpr)(int32_t)v; }
void ref_af(int i, float v) { if (i == 0) rctx.f12.fl = v; else rctx.f14.fl = v; }
void ref_ai(int i, float v) { hu32 u; memcpy(&u, &v, 4); ref_a(i, u); }
void ref_f(int reg, float v) { memcpy(&(&rctx.f0)[reg].u32l, &v, 4); }
void ref_stack(int off, hu32 v) { RW(REF_SP + off) = v; }
void ref_stackf(int off, float v) { hu32 u; memcpy(&u, &v, 4); ref_stack(off, u); }
hu32 ref_v0(void) { return (hu32)rctx.r2; }
hu64 ref_r(int reg) { return (&rctx.r0)[reg]; }
float ref_f0(void) { return rctx.f0.fl; }

static recomp_func_t *find_fn(uint32_t vram) {
    for (int i = 0; i < ref_nfns; i++)
        if (ref_fns[i].vram == vram) return ref_fns[i].fn;
    return NULL;
}

void ref_call(hu32 vram) {
    recomp_func_t *fn = find_fn(vram);
    if (!fn) h_unexpected("reference function missing from the build");
    fn(NULL, &rctx);
    fesetround(FE_TONEAREST);
}

/* what the generated code expects of a runtime */
static int32_t section_addresses_storage[16];
int32_t *section_addresses = section_addresses_storage;
recomp_func_t *get_function(int32_t vram) {
    recomp_func_t *fn = find_fn((uint32_t)vram);
    if (!fn) { static char m[64]; snprintf(m, sizeof m, "indirect call to %08X", (uint32_t)vram); h_unexpected(m); }
    return fn;
}
void switch_error(const char *func, uint32_t vram, uint32_t jtbl) { h_unexpected("switch_error"); }
void do_break(uint32_t vram) { h_unexpected("break"); }
void cop0_status_write(recomp_context *ctx, gpr value) { ctx->status_reg = (uint32_t)value; }
gpr cop0_status_read(recomp_context *ctx) { return (gpr)(int32_t)ctx->status_reg; }
void recomp_syscall_handler(uint8_t *rdram, recomp_context *ctx, int32_t instruction_vram) { h_unexpected("syscall"); }
void pause_self(uint8_t *rdram) { h_unexpected("pause_self"); }

/* ------------------------------------------------------------------ inputs */
static uint64_t rng;
hu64 h_rand64(void) { /* splitmix64 */
    uint64_t z = (rng += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
hu32 h_rand(void) { return (hu32)(h_rand64() >> 32); }
int h_chance(int percent) { return (int)(h_rand() % 100) < percent; }
float h_fbits(hu32 u) { float f; memcpy(&f, &u, 4); return f; }
hu32 h_bits(float f) { hu32 u; memcpy(&u, &f, 4); return u; }
float h_f32lo(float lo, float hi) { return lo + (hi - lo) * (float)((h_rand() >> 8) * (1.0 / 16777216.0)); }

static const hu32 edge_bits[] = {
    0x00000001, 0x80000001, 0x007FFFFF, 0x807FFFFF, 0x00400000, 0x00800000, 0x80800000, /* denormals, FLT_MIN */
    0x7F7FFFFF, 0xFF7FFFFF, 0x7F800000, 0xFF800000,                                     /* FLT_MAX, inf */
    0x7FC00000, 0xFFC00000, 0x7F800001, 0x7FBFFFFF, 0x7FC12345, 0xFFF00001,             /* NaNs */
    0x47000000, 0xC7000000, 0x46FFFFFE, 0xC7000001, 0x47800000, 0x4F000000, 0xCF000000, /* 32768, 65536, 2^31 */
    0x4EFFFFFF, 0x5F000000, 0x501502F9, 0x7E967699, 0x2EDBE6FF, 0x0C000000,             /* 2^63, 1e10, 1e38, tiny */
};

float h_f32e(void) {
    h_edge();
    int r = (int)(h_rand() % 100);
    if (r < 50) return h_fbits(edge_bits[h_rand() % (sizeof edge_bits / sizeof edge_bits[0])]);
    if (r < 75) return h_fbits(h_rand());
    /* huge or tiny, finite */
    hu32 e = h_chance(70) ? 0x8C + h_rand() % (0xFE - 0x8C + 1) : 1 + h_rand() % 0x60;
    return h_fbits((h_rand() & 0x807FFFFFu) | (e << 23));
}

float h_f32n(float scale) {
    int r = (int)(h_rand() % 100);
    float s = (h_rand() & 1) ? -1.0f : 1.0f;
    if (r < 8) return s * 0.0f;
    if (r < 45) return h_f32lo(-scale, scale);
    if (r < 75) return h_f32lo(-1.0f, 1.0f);
    /* log-uniform magnitude from 2^-24 to scale */
    double lo = -24.0, hi = __builtin_log2(scale > 2 ? scale : 2);
    double m = __builtin_exp2(lo + (hi - lo) * ((h_rand() >> 8) * (1.0 / 16777216.0)));
    if (m > scale) m = scale;
    return s * (float)m;
}

/* a case is an edge case with probability 35% (decided when it starts); then each value is an edge value with
 * probability 30%: the normal cases stay clean however many values a case has */
static int edge_mode;
float h_f32(float scale) { return edge_mode && h_chance(30) ? h_f32e() : h_f32n(scale); }

hs32 h_s32(hs32 scale) {
    int r = (int)(h_rand() % 100);
    if (!edge_mode || r < 70) {
        if (r % 7 == 0) return (hs32)(h_rand() % 33) - 16;
        return (hs32)((int64_t)(h_rand64() % ((uint64_t)scale * 2 + 1)) - scale);
    }
    h_edge();
    static const hs32 lim[] = {(hs32)0x80000000, 0x7FFFFFFF, (hs32)0x80000001, 0x7FFFFFFE, 0x40000000, (hs32)0xC0000000,
                               0x3FFFFFFF, 0x10000, -0x10000, 0xFFFF, -0x8000};
    if (r < 88) return lim[h_rand() % (sizeof lim / sizeof lim[0])];
    return (hs32)h_rand();
}

const char *h_fs(float f) {
    static char ring[32][40];
    static int k;
    char *b = ring[k++ & 31];
    snprintf(b, 40, "%.9g(%08X)", f, h_bits(f));
    return b;
}

int h_printf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vprintf(fmt, ap);
    va_end(ap);
    return n;
}

int h_sprintf(char *buf, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsprintf(buf, fmt, ap);
    va_end(ap);
    return n;
}

/* ------------------------------------------------------------------ cases */
typedef struct { hu32 addr, size; char layout[48]; uint8_t *saved; } Obj;
static Obj objs[64];
static int nobjs;
static struct { hu32 addr, size; } ign[32];
static int nign;
static uint8_t *snap_arena, *snap_ram, *objpool;
static hu32 objpool_used;
static int cur_side, case_full, case_edge, case_outside, case_failed, case_real, case_nan, case_index, in_case, case_new;
static hu32 alloc_ptr;
static char case_desc[1024], case_msgs[2048];
static sigjmp_buf case_jb;
static const char *unexpected_name;

static int n_cases = 3000, n_full = 32, verbose;
static const char *only;
static uint64_t seed0 = 0x5EEDC0DE12345678ull;

/* case classes: 0 normal, 1 edge (denormal, huge, inf, NaN), 2 outside the routine's domain (h_outside) */
static const char *const class_name[3] = {"normal", "edge", "outside"};
typedef struct {
    const char *name;
    int cases[3], fail[3], nan_only[3], crashed;
    char first[3][3200];
    int first_real[3];
    char notes[1024];
    char error[256];
} Func;
static Func fn;
static int n_pass, n_fail, n_err;

int h_cases(void) { return n_cases; }
void h_edge(void) { case_edge = 1; }
void h_outside(void) { case_outside = 1; }
int h_case_failed(void) { return case_failed; }

void h_note(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char line[512];
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (!strstr(fn.notes, line) && strlen(fn.notes) + strlen(line) + 8 < sizeof fn.notes) {
        strcat(fn.notes, "  note: ");
        strcat(fn.notes, line);
        strcat(fn.notes, "\n");
    }
}

static void fail_msg(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char line[512];
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    case_failed = 1;
    if (strlen(case_msgs) + strlen(line) + 12 < sizeof case_msgs) {
        strcat(case_msgs, "      ");
        strcat(case_msgs, line);
        strcat(case_msgs, "\n");
    }
}

void h_case(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(case_desc, sizeof case_desc, fmt, ap);
    va_end(ap);
}

hu32 h_alloc(hu32 size, hu32 align) {
    if (align < 4) align = 4;
    alloc_ptr = (alloc_ptr + align - 1) & ~(align - 1);
    hu32 a = alloc_ptr;
    alloc_ptr += size;
    if (alloc_ptr > H_ARENA + H_ARENA_SIZE) { fprintf(stderr, "arena full\n"); exit(2); }
    return a;
}

static int in_arena(hu32 a) { return a >= H_ARENA && a < H_ARENA + H_ARENA_SIZE; }

void h_obj(hu32 addr, hu32 size, const char *layout) {
    if (cur_side != H_REF) { fprintf(stderr, "h_obj after the original's side\n"); exit(2); }
    if (nobjs == 64) { fprintf(stderr, "too many objects\n"); exit(2); }
    Obj *o = &objs[nobjs++];
    o->addr = addr;
    o->size = size;
    snprintf(o->layout, sizeof o->layout, "%s", layout);
    o->saved = NULL;
    /* an object outside the arena starts from its initial value on the original's side too (the rewrite's side is
     * reset in h_side): register it before writing inputs into it */
    if (!in_arena(addr) && addr >= 0x80000000u && addr + size <= 0x80000000u + CMP_SIZE)
        memcpy(h_ptr(addr), pristine + (addr - 0x80000000u), size);
}

void h_ignore(hu32 addr, hu32 size) {
    if (nign < 32) { ign[nign].addr = addr; ign[nign].size = size; nign++; }
}

static void side_start(void) {
    if (case_full) memcpy((void *)(uintptr_t)0x80000000u, pristine, CMP_SIZE);
    memset(h_ptr(H_ARENA), 0xA5, H_ARENA_SIZE);
    alloc_ptr = H_ARENA;
}

void h_side(int side) {
    if (side == H_REF) {
        nobjs = 0;
        nign = 0;
        objpool_used = 0;
        cur_side = H_REF;
        side_start();
        return;
    }
    /* the original is done: keep what it left, then give the rewrite the same start */
    memcpy(snap_arena, h_ptr(H_ARENA), H_ARENA_SIZE);
    if (case_full) memcpy(snap_ram, (void *)(uintptr_t)0x80000000u, CMP_SIZE);
    for (int i = 0; i < nobjs; i++) {
        Obj *o = &objs[i];
        if (in_arena(o->addr)) continue;
        o->saved = objpool + objpool_used;
        objpool_used += (o->size + 15) & ~15u;
        memcpy(o->saved, h_ptr(o->addr), o->size);
        if (!case_full && o->addr >= 0x80000000u && o->addr + o->size <= 0x80000000u + CMP_SIZE)
            memcpy(h_ptr(o->addr), pristine + (o->addr - 0x80000000u), o->size);
    }
    cur_side = H_NEW;
    case_new = 1;
    side_start();
}

static int is_nan(hu32 u) { return (u & 0x7F800000u) == 0x7F800000u && (u & 0x007FFFFFu); }
void h_cmp_u32(const char *what, hu32 ref, hu32 nat) {
    if (ref == nat) return;
    case_real++;
    fail_msg("%s: original 0x%08X (%d), rewrite 0x%08X (%d)", what, ref, (int)ref, nat, (int)nat);
}
void h_cmp_f32(const char *what, float ref, float nat) {
    if (h_bits(ref) == h_bits(nat)) return;
    int nan = is_nan(h_bits(ref)) && is_nan(h_bits(nat));
    if (nan) case_nan++; else case_real++;
    fail_msg("%s: original %s, rewrite %s%s", what, h_fs(ref), h_fs(nat), nan ? " (NaN payload)" : "");
}
void h_cmp_u64(const char *what, hu64 ref, hu64 nat) {
    if (ref == nat) return;
    case_real++;
    fail_msg("%s: original 0x%016llX, rewrite 0x%016llX", what, ref, nat);
}

/* the kind of the field at an address ('f' float word, ...; 0 outside every object) */
static char kind_at(hu32 a) {
    for (int i = 0; i < nobjs; i++) {
        Obj *o = &objs[i];
        if (a < o->addr || a >= o->addr + o->size) continue;
        const char *l = o->layout;
        hu32 left = 0;
        char kind = 0;
        int map[4];
        for (hu32 off = 0; off <= a - o->addr;) off += word_map(&l, o->layout, &left, &kind, map);
        return kind;
    }
    return 0;
}

static const char *obj_of(hu32 a) {
    static char b[64];
    for (int i = 0; i < nobjs; i++)
        if (a >= objs[i].addr && a < objs[i].addr + objs[i].size) {
            snprintf(b, sizeof b, " (object %d +0x%X)", i, a - objs[i].addr);
            return b;
        }
    return in_arena(a) ? " (arena, no object)" : "";
}

static int ignored(hu32 a) {
    for (int i = 0; i < nign; i++)
        if (a >= ign[i].addr && a < ign[i].addr + ign[i].size) return 1;
    return 0;
}

/* compare the original's bytes (already native layout) with the rewrite's, word by word */
static int diff_region(const uint8_t *ref, hu32 base, hu32 size, int shown) {
    const uint8_t *nat = h_ptr(base);
    for (hu32 off = 0; off < size; off += 4) {
        if (!memcmp(ref + off, nat + off, 4) || ignored(base + off)) continue;
        hu32 r, n;
        memcpy(&r, ref + off, 4);
        memcpy(&n, nat + off, 4);
        int nan = is_nan(r) && is_nan(n) && kind_at(base + off) == 'f';
        if (nan) case_nan++; else case_real++;
        if (shown < 4) {
            fail_msg("mem %08X%s: original %08X, rewrite %08X%s", base + off, obj_of(base + off), r, n,
                     nan ? " (NaN payload)" : "");
        } else if (shown == 4) {
            fail_msg("...");
        }
        shown++;
    }
    return shown;
}

static void record(void) {
    int c = case_outside ? 2 : case_edge ? 1 : 0;
    fn.cases[c]++;
    if (!case_failed) return;
    fn.fail[c]++;
    int real = case_real > 0;
    if (!real) fn.nan_only[c]++;
    /* the first failing input of each class; a real difference is shown before one only in NaN payloads */
    if (!fn.first[c][0] || verbose || (real && !fn.first_real[c])) {
        char buf[3200];
        snprintf(buf, sizeof buf, "    first failing %s input%s (case %d): %s\n%s", class_name[c],
                 real ? "" : " (NaN payloads only)", case_index, case_desc, case_msgs);
        if (verbose) fputs(buf, stdout);
        if (!fn.first[c][0] || (real && !fn.first_real[c])) {
            snprintf(fn.first[c], sizeof fn.first[0], "%s", buf);
            fn.first_real[c] = real;
        }
    }
}

static void h_case_end(void) {
    /* the original's copy, turned into native layout */
    for (int i = 0; i < nobjs; i++) {
        Obj *o = &objs[i];
        if (in_arena(o->addr)) {
            if (o->addr + o->size > H_ARENA + H_ARENA_SIZE) { fprintf(stderr, "object leaves the arena\n"); exit(2); }
            convert(snap_arena + (o->addr - H_ARENA), o->size, o->layout, 0);
        } else {
            convert(o->saved, o->size, o->layout, 0);
            if (case_full && o->addr >= 0x80000000u && o->addr + o->size <= 0x80000000u + CMP_SIZE)
                memcpy(snap_ram + (o->addr - 0x80000000u), o->saved, o->size);
        }
    }
    int shown = diff_region(snap_arena, H_ARENA, H_ARENA_SIZE, 0);
    if (case_full) {
        /* all the RAM but the arena and the original's stack */
        shown = diff_region(snap_ram, 0x80000000u, H_ARENA - 0x80000000u, shown);
        shown = diff_region(snap_ram + (H_ARENA + H_ARENA_SIZE - 0x80000000u), H_ARENA + H_ARENA_SIZE,
                            REF_STACK_LO - (H_ARENA + H_ARENA_SIZE), shown);
    } else {
        for (int i = 0; i < nobjs; i++)
            if (!in_arena(objs[i].addr)) shown = diff_region(objs[i].saved, objs[i].addr, objs[i].size, shown);
    }
    record();
    in_case = 0;
}

void h_unexpected(const char *name) {
    if (!in_case) { fprintf(stderr, "stand-in %s called outside a case\n", name); exit(3); }
    unexpected_name = name;
    siglongjmp(case_jb, 100);
}

static void on_signal(int sig, siginfo_t *si, void *uc) {
    if (!in_case) { fprintf(stderr, "signal %d outside a case\n", sig); _exit(3); }
    static char m[96];
    snprintf(m, sizeof m, "signal %d at %p on the %s side", sig, si->si_addr, cur_side == H_REF ? "original" : "rewrite");
    unexpected_name = m;
    siglongjmp(case_jb, sig);
}

static uint64_t name_hash(const char *s) {
    uint64_t h = 1469598103934665603ull;
    while (*s) h = (h ^ (uint8_t)*s++) * 1099511628211ull;
    return h;
}

static int selected(const char *name) {
    if (!only || !*only) return 1;
    size_t n = strlen(name);
    for (const char *p = only; (p = strstr(p, name)); p += n)
        if ((p == only || p[-1] == ',') && (p[n] == 0 || p[n] == ',')) return 1;
    return 0;
}

void h_run(const char *name, void (*case_fn)(int i)) {
    if (!selected(name)) return;
    memset(&fn, 0, sizeof fn);
    fn.name = name;
    rng = seed0 ^ name_hash(name);
    for (volatile int i = 0; i < n_cases; i++) {
        case_index = i;
        case_full = i < n_full;
        case_edge = 0;
        case_outside = 0;
        edge_mode = h_chance(35);
        case_failed = 0;
        case_real = 0;
        case_nan = 0;
        case_msgs[0] = 0;
        case_desc[0] = 0;
        cur_side = H_REF;
        nobjs = 0;
        nign = 0;
        case_new = 0;
        in_case = 1;
        int r = sigsetjmp(case_jb, 1);
        if (r) {
            fesetround(FE_TONEAREST);
            in_case = 0;
            if (r == 100) { /* a stand-in: the function needs more than this program has */
                snprintf(fn.error, sizeof fn.error, "calls %s (side: %s) in case %d: %.120s", unexpected_name,
                         cur_side == H_REF ? "original" : "rewrite", i, case_desc);
                break;
            }
            fn.crashed++;
            case_real++;
            fail_msg("crash: %s", unexpected_name);
            record();
            if (fn.crashed >= 20) { snprintf(fn.error, sizeof fn.error, "20 crashes; last: %.200s", unexpected_name); break; }
            continue;
        }
        case_fn(i);
        if (case_new) h_case_end();
        in_case = 0;
    }
    char line[12000];
    if (fn.error[0]) {
        n_err++;
        snprintf(line, sizeof line, "ERROR %-32s %s\n", name, fn.error);
    } else {
        int fails = fn.fail[0] + fn.fail[1] + fn.fail[2], total = fn.cases[0] + fn.cases[1] + fn.cases[2], n = 0;
        n += snprintf(line + n, sizeof line - n, "%s  %-32s ", fails ? "FAIL" : "PASS", name);
        if (fails) n += snprintf(line + n, sizeof line - n, "%d of %d cases failed:", fails, total);
        else n += snprintf(line + n, sizeof line - n, "%d cases:", total);
        for (int c = 0; c < 3; c++) {
            if (!fn.cases[c]) continue;
            n += snprintf(line + n, sizeof line - n, " %s %d", class_name[c], fn.cases[c]);
            if (fn.fail[c]) n += snprintf(line + n, sizeof line - n, " (%d failed%s)", fn.fail[c],
                                          fn.nan_only[c] == fn.fail[c] ? ", NaN payloads only" :
                                          fn.nan_only[c] ? ", some NaN payloads only" : "");
        }
        n += snprintf(line + n, sizeof line - n, "%s\n", fn.crashed ? ", with crashes" : "");
        for (int c = 0; c < 3; c++) n += snprintf(line + n, sizeof line - n, "%s", fn.first[c]);
        if (fails) n_fail++; else n_pass++;
    }
    fputs(line, stdout);
    if (fn.notes[0]) fputs(fn.notes, stdout);
    fflush(stdout);
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: %s <conker.us.bin> [family]\n", argv[0]); return 2; }
    if (getenv("HASM_FUZZ_CASES")) n_cases = atoi(getenv("HASM_FUZZ_CASES"));
    if (getenv("HASM_FUZZ_FULL")) n_full = atoi(getenv("HASM_FUZZ_FULL"));
    if (getenv("HASM_FUZZ_SEED")) seed0 = strtoull(getenv("HASM_FUZZ_SEED"), NULL, 0);
    if (getenv("HASM_FUZZ_VERBOSE")) verbose = 1;
    only = getenv("HASM_FUZZ_ONLY");
    mem_init(argv[1]);
    snap_arena = malloc(H_ARENA_SIZE);
    snap_ram = malloc(CMP_SIZE);
    objpool = malloc(1 << 20);
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_signal;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGFPE, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);
    fesetround(FE_TONEAREST);
    printf("hasm-fuzz %s: %d cases per function, seed 0x%llX\n", argc > 2 ? argv[2] : "", n_cases,
           (unsigned long long)seed0);
    fuzz_family();
    printf("%s: %d PASS, %d FAIL, %d ERROR\n", argc > 2 ? argv[2] : "result", n_pass, n_fail, n_err);
    return n_fail || n_err ? 1 : 0;
}
