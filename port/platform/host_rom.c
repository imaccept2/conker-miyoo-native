/* The ROM at start-up (host side, glibc): find it, put it in the N64's byte order in memory, check that it is the
 * US ROM. has the behaviour and the messages.
 *
 * Where: the path given on the command line; else the first ROM file (.z64, .v64, .n64, any case; by name) whose
 * header is Conker's, in the program's own folder, then in /mnt/SDCARD/Roms/N64/ (where the Miyoo keeps N64 ROMs).
 * Byte orders: .z64 is the N64's (big-endian words), .v64 swaps the bytes of each 16-bit half, .n64 stores each
 * word little-endian. The first word (0x80371240 in the N64's order) tells which, whatever the file is called.
 * A .z64 is mapped read-only and paged in from the card as the game reads it; the other two are mapped
 * copy-on-write and reordered in place, which costs 64 MB of memory. The check is the SHA-1 of the reordered
 * image, which must be the US ROM's (the decompilation builds this exact ROM; any other would crash).
 * No US ROM: the reason and where the ROM goes are logged and, in play mode, shown on the screen until a button
 * is pressed or 10 s pass (port/kit/miyoo_menu.c, miyoo_message_show); then the program exits with status 1. */
#include <dirent.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "host.h"

#define ROM_SIZE 0x4000000u
static const char us_sha1[] = "4cbadd3c4e0729dec46af64ad018050eada4f47a";
static const char *const search_dirs_after_app[] = {"/mnt/SDCARD/Roms/N64"};
static char bad_rom[640]; /* the last Conker ROM whose SHA-1 was not the US ROM's: its line for the screen */

/* ------------------------------------------------------------------ SHA-1 (FIPS 180-1) */
typedef struct {
    uint32_t h[5];
} Sha1;

static uint32_t rol(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }

static void sha1_block(Sha1 *s, const unsigned char *p) {
    uint32_t w[80], a, b, c, d, e, t;
    int i;
    for (i = 0; i < 16; i++) w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4];
    for (i = 0; i < 80; i++) {
        if (i < 20) t = ((b & c) | (~b & d)) + 0x5A827999u;
        else if (i < 40) t = (b ^ c ^ d) + 0x6ED9EBA1u;
        else if (i < 60) t = ((b & c) | (b & d) | (c & d)) + 0x8F1BBCDCu;
        else t = (b ^ c ^ d) + 0xCA62C1D6u;
        t += rol(a, 5) + e + w[i];
        e = d, d = c, c = rol(b, 30), b = a, a = t;
    }
    s->h[0] += a, s->h[1] += b, s->h[2] += c, s->h[3] += d, s->h[4] += e;
}

/* The SHA-1 of size bytes (a multiple of 64, as a ROM is) as 40 hex digits. */
static void sha1_hex(const unsigned char *data, unsigned size, char out[41]) {
    Sha1 s = {{0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u}};
    unsigned char last[64] = {0x80};
    uint64_t bits = (uint64_t)size * 8;
    unsigned i;
    for (i = 0; i + 64 <= size; i += 64) sha1_block(&s, data + i);
    for (i = 0; i < 8; i++) last[56 + i] = (unsigned char)(bits >> (56 - 8 * i));
    sha1_block(&s, last);
    for (i = 0; i < 5; i++) snprintf(out + 8 * i, 9, "%08x", (unsigned)s.h[i]);
}

/* ------------------------------------------------------------------ byte order */
enum { ORDER_Z64, ORDER_V64, ORDER_N64, ORDER_NONE };
static const char *const order_names[] = {".z64 (big-endian)", ".v64 (16-bit byte-swapped)", ".n64 (little-endian)"};

static int byte_order(const unsigned char *b) {
    if (b[0] == 0x80 && b[1] == 0x37 && b[2] == 0x12 && b[3] == 0x40) return ORDER_Z64;
    if (b[0] == 0x37 && b[1] == 0x80 && b[2] == 0x40 && b[3] == 0x12) return ORDER_V64;
    if (b[0] == 0x40 && b[1] == 0x12 && b[2] == 0x37 && b[3] == 0x80) return ORDER_N64;
    return ORDER_NONE;
}

static void reorder(unsigned char *p, unsigned size, int order) {
    uint32_t *w = (uint32_t *)p;
    unsigned i;
    if (order == ORDER_V64)
        for (i = 0; i < size / 4; i++) w[i] = ((w[i] & 0x00FF00FFu) << 8) | ((w[i] >> 8) & 0x00FF00FFu);
    else if (order == ORDER_N64)
        for (i = 0; i < size / 4; i++) w[i] = __builtin_bswap32(w[i]);
}

/* ------------------------------------------------------------------ candidates */
/* The header in the N64's order (0x40 bytes) of a file that is 64 MB in one of the three orders; 0 if not. */
static int read_header(const char *path, unsigned char hdr[64], int *order) {
    struct stat st;
    int fd = open(path, O_RDONLY);
    int ok = fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size == (off_t)ROM_SIZE &&
             read(fd, hdr, 64) == 64;
    if (fd >= 0) close(fd);
    if (!ok || (*order = byte_order(hdr)) == ORDER_NONE) return 0;
    reorder(hdr, 64, *order);
    return 1;
}

static int is_conker(const unsigned char *hdr) { return memcmp(hdr + 0x20, "CONKER BFD", 10) == 0; }

static int has_rom_extension(const char *name) {
    const char *dot = strrchr(name, '.');
    return dot && (!strcasecmp(dot, ".z64") || !strcasecmp(dot, ".v64") || !strcasecmp(dot, ".n64"));
}

static int by_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* The ROM files of a folder, sorted by name (readdir's order is the card's, not a stable one). */
static int list_roms(const char *dir, char ***out) {
    DIR *d = opendir(dir);
    struct dirent *e;
    char **names = NULL;
    int n = 0, cap = 0;
    if (!d) return 0;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.' || !has_rom_extension(e->d_name)) continue;
        if (n == cap) names = realloc(names, (cap = cap ? cap * 2 : 16) * sizeof *names);
        names[n] = malloc(strlen(dir) + strlen(e->d_name) + 2);
        sprintf(names[n++], "%s/%s", dir, e->d_name);
    }
    closedir(d);
    if (n) qsort(names, (size_t)n, sizeof *names, by_name);
    *out = names;
    return n;
}

/* Maps the ROM at path in the N64's byte order and checks its SHA-1. Returns NULL (with the reason logged) if it
 * is not the US ROM. */
static const unsigned char *open_checked(const char *path, int order) {
    int fd = open(path, O_RDONLY);
    unsigned char *p;
    char sha[41];
    double t0 = host_cpu_seconds();
    if (fd < 0) return NULL;
    p = mmap(NULL, ROM_SIZE, order == ORDER_Z64 ? PROT_READ : PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
    close(fd);
    if (p == MAP_FAILED) {
        host_log("[rom] %s: cannot map it (%s)\n", path, order == ORDER_Z64 ? "read error" : "not enough memory for a .v64/.n64; a .z64 needs none");
        return NULL;
    }
    reorder(p, ROM_SIZE, order);
    if (host_env_long("PORT_ROM_NOCHECK", 0)) return p; /* test only: skip the SHA-1 (about 1 s of CPU on the device) */
    sha1_hex(p, ROM_SIZE, sha);
    if (strcmp(sha, us_sha1) != 0) {
        host_log("[rom] %s: SHA-1 %s is not the US ROM's (%s). This port runs only the US release of Conker's Bad "
                 "Fur Day (NTSC, NFUE), unmodified; a European, a modified or a damaged ROM does not work.\n",
                 path, sha, us_sha1);
        snprintf(bad_rom, sizeof bad_rom, "%s: SHA-1 %s is not the US ROM's.", path, sha);
        munmap(p, ROM_SIZE);
        return NULL;
    }
    host_log("[rom] %s: %s, the US ROM (SHA-1 checked in %.2f s CPU)\n", path, order_names[order], host_cpu_seconds() - t0);
    return p;
}

/* The log gets the reason and where the ROM goes (plus the command line's way); the screen, in play mode, the same
 * text with the file that was checked and its SHA-1 when one was, until a button is pressed or 10 s pass. */
static void no_rom(const char *why) {
    char app[512], put[640], screen[1400];
    snprintf(put, sizeof put, "Put the US ROM of Conker's Bad Fur Day (64 MB, .z64, .v64 or .n64, SHA-1 %s) in %s or in "
             "/mnt/SDCARD/Roms/N64/", us_sha1, host_app_dir(app, sizeof app) ? app : "the program's folder");
    host_log("[rom] %s\n[rom] %s, or give its path: conker-port <rom> [VIs].\n", why, put);
    snprintf(screen, sizeof screen, "%s\n\n%s%s%s.", why, bad_rom, bad_rom[0] ? "\n\n" : "", put);
    miyoo_message_show(screen, 10);
    host_exit(1);
}

/* The program's folder (of /proc/self/exe); NULL if unknown. */
const char *host_app_dir(char *buf, unsigned size) {
    ssize_t n = readlink("/proc/self/exe", buf, size - 1);
    char *slash;
    if (n <= 0) return NULL;
    buf[n] = 0;
    slash = strrchr(buf, '/');
    if (!slash) return NULL;
    if (slash == buf) slash[1] = 0; /* the root folder */
    else *slash = 0;
    return buf;
}

const unsigned char *host_open_rom(const char *arg, unsigned *size) {
    unsigned char hdr[64];
    const unsigned char *rom;
    char app[512], **names;
    const char *dirs[1 + sizeof search_dirs_after_app / sizeof search_dirs_after_app[0]];
    int order, n_dirs = 0, n_conker = 0, d, i, n;
    *size = ROM_SIZE;
    if (arg) {
        struct stat st;
        if (stat(arg, &st) != 0) no_rom("The ROM given on the command line is not there.");
        if (!read_header(arg, hdr, &order)) {
            host_log("[rom] %s: not a 64 MB N64 ROM in a known byte order (size %lld, first bytes %02x %02x %02x %02x)\n", arg,
                     (long long)st.st_size, hdr[0], hdr[1], hdr[2], hdr[3]);
            no_rom("The file given is not a ROM.");
        }
        if ((rom = open_checked(arg, order)) == NULL) no_rom("The file given is not the US ROM.");
        return rom;
    }
    if (host_app_dir(app, sizeof app)) dirs[n_dirs++] = app;
    for (i = 0; i < (int)(sizeof search_dirs_after_app / sizeof search_dirs_after_app[0]); i++) dirs[n_dirs++] = search_dirs_after_app[i];
    for (d = 0; d < n_dirs; d++) {
        names = NULL;
        n = list_roms(dirs[d], &names);
        rom = NULL;
        for (i = 0; i < n; i++) {
            if (rom == NULL && read_header(names[i], hdr, &order) && is_conker(hdr)) {
                n_conker++;
                rom = open_checked(names[i], order);
            }
            free(names[i]);
        }
        free(names);
        if (rom) return rom;
    }
    no_rom(n_conker ? "No Conker ROM found here is the US ROM." : "No Conker ROM found.");
    return NULL;
}
