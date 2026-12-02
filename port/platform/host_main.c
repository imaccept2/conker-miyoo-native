/* Host side of the platform layer: the program's entry point, the memory map, the ROM, coroutines, logging,
 * files and the crash handler. Compiled against glibc; the game's types are not visible here (host.h).
 *
 * Memory map (port/platform/README.md). The game keeps its N64 addresses:
 *   0x80000000..0x80400000  the N64's 4 MB: low-memory values, the fixed regions, the heap (0x800E9D10..)
 *                           and the game's variables at their N64 addresses (data and bss of init and game)
 *   0x80400000..data end    the program's .rodata/.data/.bss (the linker script puts them there)
 *   0xA0000000..0xA0400000  the first 4 MB again (the N64's uncached view, KSEG1)
 *   0xA4000000..0xA4900000  zero pages where the N64's hardware registers are, so a stray read gives 0
 * The 4 MB at 0x80000000 and at 0xA0000000 are one shared-memory object mapped twice, so a store through one
 * view is seen through the other, as on the N64 (the game writes some display lists through the uncached view).
 * The code sits just below, at 0x7F000000.
 *
 * Usage: conker-port [rom] [VIs to run]   (the ROM: host_rom.c; environment switches: port/platform/README.md)
 */
#include "../gfx/vanilla/miyoo_clock.h" /* the CPU clock: built with the renderer (port/tools/gfx_build.py) */
#include <execinfo.h>
#include <sys/resource.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#include "host.h"

extern char __port_data_start[], __port_data_end[], etext[];
/* the game's variables at their N64 addresses (the linker script's .port_n64.* sections) */
extern char __port_n64_init_data_start[], __port_n64_init_data_end[], __port_n64_init_data_bss_start[],
    __port_n64_init_data_bss_end[], __port_n64_game_data_start[], __port_n64_game_data_end[],
    __port_n64_game_data_bss_start[], __port_n64_game_data_bss_end[];

const unsigned char *host_rom;
unsigned host_rom_size;

/* ------------------------------------------------------------------ logging */
void host_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}

int host_snprintf(char *buf, unsigned size, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return n;
}

static int in_fatal;
void host_fatal(const char *fmt, ...) {
    static char msg[1024];
    va_list ap;
    if (in_fatal++) {
        static const char again[] = "\n[port] a second fault while reporting the first one\n";
        write(2, again, sizeof again - 1);
        _exit(4);
    }
    va_start(ap, fmt);
    int n = vsnprintf(msg, sizeof msg - 2, fmt, ap);
    va_end(ap);
    if (n < 0) n = 0;
    if (n > (int)sizeof msg - 2) n = sizeof msg - 2;
    msg[n++] = '\n';
    write(2, "\n[port] FATAL: ", 15);
    write(2, msg, n);
    host_screen_emergency(); /* play mode: the framebuffer's mode and page back first (host_play.c) */
    miyoo_clock_restore_now(); /* the CPU clock as found (port/gfx/vanilla/miyoo_clock.c; no-op if never set) */
    port_dump_state();
    fflush(stderr);
    _exit(3);
}

/* The call chain as raw addresses (resolve them with tools/miyoo/port-where.sh). */
void host_backtrace(void) {
    void *bt[32];
    int n = backtrace(bt, 32);
    fprintf(stderr, "[port] call chain:");
    for (int i = 0; i < n; i++) fprintf(stderr, " %p", bt[i]);
    fprintf(stderr, "\n");
}

void host_exit(int code) {
    host_screen_close();
    miyoo_clock_restore();
    fflush(stdout);
    fflush(stderr);
    _exit(code);
}

const char *host_getenv(const char *name) { return getenv(name); }

long host_env_long(const char *name, long fallback) {
    const char *v = getenv(name);
    return v && *v ? strtol(v, NULL, 0) : fallback;
}

int host_env_list_has(const char *name, long n) {
    const char *v = getenv(name);
    while (v && *v) {
        char *end;
        long a = strtol(v, &end, 0), b = a;
        if (*end == '-') b = strtol(end + 1, &end, 0);
        if (n >= a && n <= b) return 1;
        v = strchr(end, ',');
        if (v) v++;
    }
    return 0;
}

double host_cpu_seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

/* ------------------------------------------------------------------ crashes */
static void raw_hex(const char *label, unsigned long v) {
    char b[32];
    int n = 0;
    while (*label) b[n++] = *label++;
    for (int i = 7; i >= 0; i--) b[n++] = "0123456789abcdef"[(v >> (i * 4)) & 15];
    b[n++] = ' ';
    write(2, b, n);
}

/* The threads' stacks (host_ctx_create), for the fault report's stack scan. */
static struct { char *lo, *hi; } stacks[64];
static int n_stacks;

static void on_fault(int sig, siginfo_t *si, void *ctx) {
    const ucontext_t *c = (const ucontext_t *)ctx;
    /* the raw values first, without stdio: they survive even if formatting fails */
    raw_hex("\n[port] signal ", (unsigned long)sig);
    raw_hex("addr ", (unsigned long)si->si_addr);
#if defined(__arm__)
    raw_hex("pc ", (unsigned long)c->uc_mcontext.arm_pc);
    raw_hex("lr ", (unsigned long)c->uc_mcontext.arm_lr);
    raw_hex("sp ", (unsigned long)c->uc_mcontext.arm_sp);
    write(2, "\n", 1);
    /* the words above sp, up to the top of its thread's stack, that point into the code: the callers when pc has
     * left the code (a call through a bad pointer) and the unwinder cannot follow (tools/miyoo/port-where.sh);
     * PORT_STACK_WORDS=1 also prints the first 32 words */
    {
        extern char __executable_start[];
        const unsigned long *sp = (const unsigned long *)c->uc_mcontext.arm_sp;
        int found = 0;
        write(2, "[port] code addresses on the stack:", 35);
        const unsigned long *top = sp;
        for (int k = 0; k < n_stacks; k++) /* the thread stack holding sp */
            if ((const char *)sp >= stacks[k].lo && (const char *)sp < stacks[k].hi) top = (const unsigned long *)stacks[k].hi;
        if (getenv("PORT_STACK_WORDS"))
            for (int i = 0; sp + i < top && i < 32; i++) raw_hex(" ", sp[i]);
        for (int i = 0; sp + i < top && found < 16; i++) {
            if (sp[i] >= (unsigned long)__executable_start && sp[i] < (unsigned long)etext) {
                raw_hex(" ", sp[i]);
                found++;
            }
        }
        write(2, "\n", 1);
    }
    host_fatal("signal %d at address %p: pc %08lx lr %08lx sp %08lx r0 %08lx r1 %08lx r2 %08lx r3 %08lx", sig, si->si_addr,
               (unsigned long)c->uc_mcontext.arm_pc, (unsigned long)c->uc_mcontext.arm_lr,
               (unsigned long)c->uc_mcontext.arm_sp, (unsigned long)c->uc_mcontext.arm_r0,
               (unsigned long)c->uc_mcontext.arm_r1, (unsigned long)c->uc_mcontext.arm_r2,
               (unsigned long)c->uc_mcontext.arm_r3);
#else
    (void)c;
    host_fatal("signal %d at address %p", sig, si->si_addr);
#endif
}

static void on_alarm(int sig, siginfo_t *si, void *ctx) {
    const ucontext_t *c = (const ucontext_t *)ctx;
    (void)sig; (void)si;
    host_backtrace(); /* the callers of a loop that never ends (unwinding through the signal frame) */
#if defined(__arm__)
    host_fatal("time limit (PORT_MAX_SECONDS) reached: pc %08lx lr %08lx", (unsigned long)c->uc_mcontext.arm_pc,
               (unsigned long)c->uc_mcontext.arm_lr);
#else
    (void)c;
    host_fatal("time limit (PORT_MAX_SECONDS) reached");
#endif
}

static void install_handlers(void) {
    struct rlimit no_core = { 0, 0 };
    setrlimit(RLIMIT_CORE, &no_core); /* qemu would otherwise write gigabytes of core for the mapped regions */
    static char altstack[256 * 1024];
    stack_t ss = { .ss_sp = altstack, .ss_size = sizeof altstack };
    sigaltstack(&ss, NULL);
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_fault;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGFPE, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);
    sigaction(SIGABRT, &sa, NULL);
    if (getenv("PORT_MAX_SECONDS")) {
        struct sigaction al;
        memset(&al, 0, sizeof al);
        al.sa_sigaction = on_alarm;
        al.sa_flags = SA_SIGINFO | SA_ONSTACK;
        sigaction(SIGALRM, &al, NULL);
        alarm((unsigned)atoi(getenv("PORT_MAX_SECONDS")));
    }
}

/* ------------------------------------------------------------------ memory */
#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif
#define RAM_BASE 0x80000000u
#define K1_BASE 0xA0000000u

static void map_memory(void) {
    unsigned long data_start = (unsigned long)__port_data_start;
    const unsigned long size = 0x400000; /* the N64's 4 MB: low memory, the fixed regions, the heap */
    if (data_start != 0x80400000u) host_fatal("the program's data starts at %08lx, not 0x80400000", data_start);
    if ((unsigned long)etext >= RAM_BASE) host_fatal("the program's code reaches the N64's RAM (%p)", (void *)etext);

    int fd = (int)syscall(SYS_memfd_create, "conker-ram", 0);
    if (fd < 0) {
        char path[] = "/tmp/conker_ram_XXXXXX";
        fd = mkstemp(path);
        if (fd >= 0) unlink(path);
    }
    if (fd < 0 || ftruncate(fd, (off_t)size) != 0) host_fatal("no shared memory for the game's RAM");
    /* The game's variables are linked at their N64 addresses (port/tools/build_port.py: n64_layout), so the
     * program's loader has put their initial values inside this range: they are kept aside and put back. */
    struct { char *lo, *hi; } keep[] = {
        {__port_n64_init_data_start, __port_n64_init_data_end}, {__port_n64_init_data_bss_start, __port_n64_init_data_bss_end},
        {__port_n64_game_data_start, __port_n64_game_data_end}, {__port_n64_game_data_bss_start, __port_n64_game_data_bss_end}};
    size_t kept = 0, at = 0;
    for (unsigned i = 0; i < sizeof keep / sizeof keep[0]; i++) {
        if ((unsigned long)keep[i].lo < RAM_BASE || (unsigned long)keep[i].hi > RAM_BASE + size || keep[i].hi < keep[i].lo)
            host_fatal("the game's variables are outside its RAM (%p..%p)", (void *)keep[i].lo, (void *)keep[i].hi);
        kept += (size_t)(keep[i].hi - keep[i].lo);
    }
    char *saved = malloc(kept ? kept : 1);
    if (!saved) host_fatal("no memory for the game's initial variables");
    for (unsigned i = 0; i < sizeof keep / sizeof keep[0]; i++) {
        memcpy(saved + at, keep[i].lo, (size_t)(keep[i].hi - keep[i].lo));
        at += (size_t)(keep[i].hi - keep[i].lo);
    }
    /* MAP_FIXED: apart from those variables the range lies between the program's code and its data, which the
     * linker script keeps free (qemu reserves such holes inaccessible; the kernel leaves them unmapped). */
    void *ram = mmap((void *)RAM_BASE, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0);
    if (ram != (void *)RAM_BASE) host_fatal("cannot map the game's RAM at %08x", RAM_BASE);
    for (unsigned i = 0, at = 0; i < sizeof keep / sizeof keep[0]; i++) {
        memcpy(keep[i].lo, saved + at, (size_t)(keep[i].hi - keep[i].lo));
        at += (size_t)(keep[i].hi - keep[i].lo);
    }
    free(saved);
    void *k1 = mmap((void *)K1_BASE, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED_NOREPLACE, fd, 0);
    if (k1 != (void *)K1_BASE) host_fatal("cannot map the uncached view at %08x", K1_BASE);
    void *io = mmap((void *)0xA4000000u, 0x900000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (io != (void *)0xA4000000u) host_fatal("cannot map the hardware-register pages");
}

/* ------------------------------------------------------------------ coroutines */
typedef struct {
    ucontext_t uc;
} HostCtx;
static HostCtx main_ctx;

void *host_ctx_main(void) { return &main_ctx; }

/* The game threads' stacks at fixed addresses, top-down from just below the code (0x7F000000). The game keeps
 * pointers to its stack variables in its RAM (gMessages, gSchedClients, message buffers, heap objects), and where
 * mmap(NULL) puts a stack depends on the kernel's randomized mmap base (ASLR: the Miyoo's randomize_va_space is 1) and
 * on every mapping made before it, so RAM dumps and the heap hash differed from run to run on the device
 *. At fixed addresses they are the same in every run, on the device and under qemu.
 * MAP_FIXED_NOREPLACE is only a hint before Linux 4.17 (the Miyoo has 4.9), so the address is checked; a stack that
 * cannot have its address goes where mmap puts it. */
#define STACK_AREA_TOP 0x7F000000u
#define STACK_AREA_BOTTOM 0x78000000u
static unsigned long stack_next = STACK_AREA_TOP;
static void *stack_map(unsigned size) {
    if (stack_next - STACK_AREA_BOTTOM >= size) {
        void *want = (void *)(stack_next - size);
        void *p = mmap(want, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        if (p == want) {
            stack_next -= size;
            return p;
        }
        if (p != MAP_FAILED) munmap(p, size);
    }
    return mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
}

void *host_ctx_create(void (*entry)(void), unsigned stack_size) {
    HostCtx *c = calloc(1, sizeof *c);
    void *stack = stack_map(stack_size);
    if (!c || stack == MAP_FAILED) host_fatal("no memory for a thread");
    if (n_stacks < 64) {
        stacks[n_stacks].lo = stack;
        stacks[n_stacks++].hi = (char *)stack + stack_size;
    }
    getcontext(&c->uc);
    c->uc.uc_stack.ss_sp = stack;
    c->uc.uc_stack.ss_size = stack_size;
    c->uc.uc_link = NULL;
    makecontext(&c->uc, entry, 0);
    return c;
}

void host_ctx_switch(void *save_into, void *resume) {
    swapcontext(&((HostCtx *)save_into)->uc, &((HostCtx *)resume)->uc);
}

/* ------------------------------------------------------------------ files */
int host_write_file(const char *path, const void *data, unsigned size) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    int ok = fwrite(data, 1, size, f) == size;
    return (fclose(f) == 0 && ok) ? 0 : -1;
}

/* Writes path.tmp, then renames it over path (the old file stays whole until the new one is complete). */
int host_replace_file(const char *path, const void *data, unsigned size) {
    char tmp[1024];
    if (snprintf(tmp, sizeof tmp, "%s.tmp", path) >= (int)sizeof tmp) return -1;
    if (host_write_file(tmp, data, size) != 0) return -1;
    return rename(tmp, path) == 0 ? 0 : -1;
}

int host_read_file(const char *path, void *data, unsigned size) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    int n = (int)fread(data, 1, size, f);
    fclose(f);
    return n;
}

/* ------------------------------------------------------------------ entry */
extern void port_run(long vi_limit); /* port/platform/os_sched.c */
extern void port_memdump_frame(long frame); /* port/platform/memdump.c */

/* conker-port [rom] [VIs to run]: an argument of digits only is the VI count (default 600; 0 runs until the game
 * stops). Without a ROM path the ROM is searched for (host_rom.c). */
static int all_digits(const char *s) {
    if (!*s) return 0;
    for (; *s; s++)
        if (*s < '0' || *s > '9') return 0;
    return 1;
}

int main(int argc, char **argv) {
    const char *rom = NULL;
    long vis = 600;
    int i;
    host_fpu_set_ftz(); /* before any thread or context exists: they all start with this FPSCR (host_fpu.c) */
    if (argc == 2 && strcmp(argv[1], "--clock-restore") == 0) /* launch.sh, after the program: one that was killed */
        return miyoo_clock_restore_file();
    for (i = 1; i < argc; i++) {
        if (all_digits(argv[i])) vis = atol(argv[i]);
        else if (!rom && argv[i][0] != '-') rom = argv[i];
        else {
            fprintf(stderr, "usage: %s [rom.z64|.v64|.n64] [VIs to run]\n", argv[0]);
            return 2;
        }
    }
    host_log_open(); /* PORT_LOG=<file> (host_play.c) */
    setvbuf(stderr, NULL, _IOLBF, 0);
    install_handlers();
    { /* the CPU clock: PORT_CPU_MHZ (launch.sh: the file cpu-mhz), else 1200 in play mode;
       * headless runs only with PORT_CPU_MHZ; only on a Miyoo; put back at every exit. PORT_CPU_MHZ=auto: the clock
       * follows the frames between PORT_CPU_MIN and PORT_CPU_MAX (play mode's watch; headless it stays at its start) */
        const char *mhz = getenv("PORT_CPU_MHZ");
        if (mhz && strcmp(mhz, "auto") == 0)
            miyoo_clock_auto((int)host_env_long("PORT_CPU_MIN", 0), (int)host_env_long("PORT_CPU_MAX", 0));
        else if (mhz && *mhz) miyoo_clock_set(atoi(mhz), "PORT_CPU_MHZ");
        else if (host_env_long("PORT_PLAY", 0) > 0) miyoo_clock_set(1200, "play mode's default");
    }
    if (getenv("PORT_TRACE_BOOT")) fprintf(stderr, "[port] mapping memory\n");
    map_memory();
    if (getenv("PORT_TRACE_BOOT")) fprintf(stderr, "[port] memory mapped\n");
    port_memdump_frame(0); /* PORT_WATCH from frame 0: from here (memdump.c) */
    host_rom = host_open_rom(rom, &host_rom_size);
    port_run(vis);
    return 0;
}

void *host_alloc(unsigned size) {
    void *p = malloc(size ? size : 1);
    if (!p) host_fatal("no memory for %u bytes", size);
    return p;
}

/* A scratch buffer of at least size bytes, reused (the decompressor's input copy). */
void *port_host_buffer(unsigned size) {
    static void *buf;
    static unsigned have;
    if (size > have) {
        free(buf);
        buf = malloc(size);
        have = size;
        if (!buf) host_fatal("no memory for a %u-byte buffer", size);
    }
    return buf;
}

/* A second scratch buffer (the converters' bitmaps). */
void *port_host_buffer2(unsigned size) {
    static void *buf;
    static unsigned have;
    if (size > have) {
        free(buf);
        buf = malloc(size);
        have = size;
        if (!buf) host_fatal("no memory for a %u-byte buffer", size);
    }
    return buf;
}
