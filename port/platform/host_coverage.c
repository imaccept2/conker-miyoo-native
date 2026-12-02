/* Coverage of the C rewrites of the hand-written assembly (port/hasm/*.c), built only with PORT_COVERAGE=1
 * (tools/miyoo/port-build.sh; build_port.py leaves this file out of normal builds). The rewrites are then
 * compiled with -finstrument-functions: every function entry calls __cyg_profile_func_enter with the function's
 * address, counted here in a fixed open-addressing table (atomic, so any thread may call it). The counts are
 * written at program exit to $PORT_OUT/hasm-coverage.txt ("address count" per line); port/tools/hasm_coverage.py
 * maps them to the rewritten routines and their families.
 * The program ends with _exit (host_exit, host_fatal, also from the time-limit signal), so the link wraps _exit
 * (-Wl,--wrap=_exit); the dump uses only open/write and is safe in a signal handler. */
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define NO_INSTR __attribute__((no_instrument_function))
#define COV_SLOTS 8192 /* a power of two, far more than the rewrites' functions */

static uintptr_t cov_key[COV_SLOTS];
static uint32_t cov_count[COV_SLOTS];
static uint32_t cov_lost;
static int cov_dumped;

NO_INSTR void __cyg_profile_func_enter(void *fn, void *site) {
    uintptr_t k = (uintptr_t)fn;
    uint32_t i = ((uint32_t)k >> 2) * 2654435761u >> 19; /* top 13 bits */
    uint32_t n;
    (void)site;
    for (n = 0; n < COV_SLOTS; n++, i = (i + 1) & (COV_SLOTS - 1)) {
        uintptr_t cur = __atomic_load_n(&cov_key[i], __ATOMIC_RELAXED);
        if (cur == 0) {
            uintptr_t expect = 0;
            if (__atomic_compare_exchange_n(&cov_key[i], &expect, k, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
                cur = k;
            else
                cur = expect;
        }
        if (cur == k) {
            __atomic_fetch_add(&cov_count[i], 1, __ATOMIC_RELAXED);
            return;
        }
    }
    __atomic_fetch_add(&cov_lost, 1, __ATOMIC_RELAXED);
}

NO_INSTR void __cyg_profile_func_exit(void *fn, void *site) {
    (void)fn;
    (void)site;
}

static NO_INSTR char *put_hex(char *p, uint32_t v) {
    int s;
    for (s = 28; s >= 0; s -= 4) *p++ = "0123456789abcdef"[(v >> s) & 15];
    return p;
}

static NO_INSTR char *put_dec(char *p, uint32_t v) {
    char tmp[12];
    int n = 0;
    do tmp[n++] = (char)('0' + v % 10); while (v /= 10);
    while (n) *p++ = tmp[--n];
    return p;
}

static NO_INSTR void cov_dump(void) {
    char path[512], line[40];
    const char *dir = getenv("PORT_OUT");
    size_t len;
    int fd, i;
    if (__atomic_exchange_n(&cov_dumped, 1, __ATOMIC_ACQ_REL)) return;
    if (!dir || !*dir) dir = "port/build/out";
    len = strlen(dir);
    if (len > sizeof path - 32) return;
    memcpy(path, dir, len);
    memcpy(path + len, "/hasm-coverage.txt", sizeof "/hasm-coverage.txt");
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return;
    for (i = 0; i < COV_SLOTS; i++) {
        uintptr_t k = __atomic_load_n(&cov_key[i], __ATOMIC_RELAXED);
        char *p = line;
        if (!k) continue;
        p = put_hex(p, (uint32_t)k);
        *p++ = ' ';
        p = put_dec(p, __atomic_load_n(&cov_count[i], __ATOMIC_RELAXED));
        *p++ = '\n';
        if (write(fd, line, (size_t)(p - line)) < 0) break;
    }
    if (cov_lost) {
        char *p = line;
        memcpy(p, "lost ", 5);
        p = put_dec(p + 5, cov_lost);
        *p++ = '\n';
        if (write(fd, line, (size_t)(p - line)) < 0) {}
    }
    close(fd);
}

extern void __real__exit(int code) __attribute__((noreturn));

NO_INSTR void __wrap__exit(int code) {
    cov_dump();
    __real__exit(code);
}

static NO_INSTR __attribute__((constructor)) void cov_init(void) {
    atexit(cov_dump); /* a return from main: exit may reach _exit without the wrapper */
}
