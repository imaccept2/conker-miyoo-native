/* Memory dumps and a write watch, for finding where the port first departs from the reference runtime
 * (tools/miyoo/diverge.sh, port/tools/mem_diverge.py). Host side: glibc headers, no game types.
 *
 *   PORT_RAMDUMP=a,b,..       at those graphics frames write PORT_OUT/ram_NNNNN.bin: memory from 0x80000000 to the
 *                             end of the program's data, as it is (native byte order): the game's 4 MB, then the
 *                             program's .rodata/.data/.bss from 0x80400000 (holes between segments as zeros).
 *   PORT_WATCH=addr[,from[,to]]  log every write to the 4-byte word at addr (a game RAM address, or a native
 *                             data address) from graphics frame `from` (default 1) until frame `to` (default
 *                             from + 1): "[watch] frame F write ADDR: OLD -> NEW pc PC lr LR" (port-where.sh).
 *
 * Both run at port_memdump_frame(frame), called where the reference runtime takes RT_RAMDUMP: a graphics task
 * handed to the RSP, after the frame count goes up, before the frame is drawn (reference rt/rt_dev.c).
 *
 * The watch write-protects the word's page (both views of game RAM). A write faults (SIGSEGV): the handler notes
 * pc and lr, unprotects the page and puts an undefined instruction after the store; the store runs, the trap
 * (SIGILL) restores the instruction, logs the write if it touched the word, and protects the page again. Under
 * qemu-user (the test runner) this works as on hardware: qemu keeps guest page protections and translates the
 * patched code again. A store inside a Thumb IT block may skip the trap; the page is then protected again at the
 * next fault on it or at the next frame. */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>
#include <elf.h>
#include <execinfo.h>
#include <link.h>
#include "host.h"

extern char __port_data_start[], __port_data_end[];

#define RAM_BASE 0x80000000u
#define RAM_SIZE 0x400000u
#define K1_DELTA 0x20000000u /* the uncached view of the same memory */

/* ------------------------------------------------------------------ dumps */
static void write_dump(long frame) {
    char path[512];
    const char *dir = host_getenv("PORT_OUT") ? host_getenv("PORT_OUT") : "/tmp";
    unsigned long end = (unsigned long)__port_data_end, base = (unsigned long)__port_data_start;
    snprintf(path, sizeof path, "%s/ram_%05ld.bin", dir, frame);
    FILE *f = fopen(path, "wb");
    if (!f) { host_log("[port] cannot write %s\n", path); return; }
    fwrite((void *)RAM_BASE, 1, RAM_SIZE, f);
    /* the program's data: its loadable segments from 0x80400000, zeros where nothing is mapped */
    const ElfW(Phdr) *ph = (const ElfW(Phdr) *)getauxval(AT_PHDR);
    unsigned long n = getauxval(AT_PHNUM), at = base;
    static const char zeros[4096];
    while (at < end) {
        unsigned long next = end, seg_end = 0;
        for (unsigned long i = 0; i < n; i++) {
            if (ph[i].p_type != PT_LOAD) continue;
            unsigned long s = ph[i].p_vaddr, e = s + ph[i].p_memsz;
            if (s <= at && at < e) { seg_end = e; break; }
            if (s > at && s < next) next = s;
        }
        if (seg_end) {
            if (seg_end > end) seg_end = end;
            fwrite((void *)at, 1, seg_end - at, f);
            at = seg_end;
        } else {
            for (; at < next; at += next - at < sizeof zeros ? next - at : sizeof zeros)
                fwrite(zeros, 1, next - at < sizeof zeros ? next - at : sizeof zeros, f);
        }
    }
    fclose(f);
    host_log("[port] memory at frame %ld -> %s (%lu bytes)\n", frame, path, end - RAM_BASE);
}

/* ------------------------------------------------------------------ the write watch */
typedef struct {
    unsigned addr, page[2], npages, pagesize;
    int armed;
    unsigned pending;                  /* address of the patched instruction, 0 if none */
    unsigned saved, saved_size;        /* the instruction it held, its size (2 or 4) */
    unsigned old_value, fault_pc, fault_lr, fault_addr;
    unsigned writes, logged;
    long frame;
    struct sigaction old_segv, old_ill;
} Watch;
static Watch *W; /* in its own page, so the handler never writes to the page it watches */
static long watch_from = -1, watch_to = -1;

static void raw_out(const char *s) { write(2, s, strlen(s)); }
static void raw_hex(unsigned v) {
    char b[9];
    for (int i = 7; i >= 0; i--) b[7 - i] = "0123456789abcdef"[(v >> (i * 4)) & 15];
    b[8] = ' ';
    write(2, b, 9);
}
static void raw_dec(long v) {
    char b[24];
    int n = sizeof b;
    b[--n] = ' ';
    do b[--n] = '0' + v % 10; while ((v /= 10) && n > 0);
    write(2, b + n, sizeof b - n);
}

static void protect(int on) {
    for (unsigned i = 0; i < W->npages; i++)
        mprotect((void *)W->page[i], W->pagesize, on ? PROT_READ : PROT_READ | PROT_WRITE);
}
static int on_watched_page(unsigned a) {
    for (unsigned i = 0; i < W->npages; i++)
        if (a - W->page[i] < W->pagesize) return 1;
    return 0;
}
static void code_writable(unsigned pc) {
    unsigned p = pc & ~(W->pagesize - 1);
    mprotect((void *)p, W->pagesize * 2, PROT_READ | PROT_WRITE | PROT_EXEC);
}
static void unpatch(void) {
    if (!W->pending) return;
    if (W->saved_size == 2) *(volatile unsigned short *)W->pending = (unsigned short)W->saved;
    else *(volatile unsigned *)W->pending = W->saved;
    __builtin___clear_cache((char *)W->pending, (char *)W->pending + 4);
    W->pending = 0;
}
static void chain(struct sigaction *old, int sig, siginfo_t *si, void *ctx) {
    if (old->sa_flags & SA_SIGINFO) {
        if (old->sa_sigaction) old->sa_sigaction(sig, si, ctx);
    } else if (old->sa_handler != SIG_IGN && old->sa_handler != SIG_DFL && old->sa_handler) {
        old->sa_handler(sig);
    } else {
        signal(sig, SIG_DFL);
        raise(sig);
    }
}

static void on_segv(int sig, siginfo_t *si, void *ctx) {
    ucontext_t *c = (ucontext_t *)ctx;
    unsigned a = (unsigned)(unsigned long)si->si_addr;
    if (!W || !W->armed || !on_watched_page(a)) { chain(&W->old_segv, sig, si, ctx); return; }
#if defined(__arm__)
    unsigned pc = c->uc_mcontext.arm_pc, thumb = (c->uc_mcontext.arm_cpsr >> 5) & 1;
    unpatch(); /* an earlier trap that did not fire (a store in a Thumb IT block) */
    W->fault_pc = pc;
    W->fault_lr = c->uc_mcontext.arm_lr;
    W->fault_addr = a;
    W->old_value = *(volatile unsigned *)W->addr;
    protect(0);
    /* trap on the instruction after the store */
    unsigned next = pc + 4;
    if (thumb) {
        unsigned short h = *(unsigned short *)pc;
        next = pc + (((h >> 11) >= 0x1D) ? 4 : 2);
    }
    code_writable(next);
    if (thumb) {
        W->saved = *(unsigned short *)next;
        W->saved_size = 2;
        *(volatile unsigned short *)next = 0xDE00; /* udf #0 (Thumb) */
    } else {
        W->saved = *(unsigned *)next;
        W->saved_size = 4;
        *(volatile unsigned *)next = 0xE7F000F0; /* udf #0 (ARM) */
    }
    __builtin___clear_cache((char *)next, (char *)next + 4);
    W->pending = next;
#else
    (void)c;
    protect(0);
#endif
}

static void on_ill(int sig, siginfo_t *si, void *ctx) {
    ucontext_t *c = (ucontext_t *)ctx;
#if defined(__arm__)
    unsigned pc = c->uc_mcontext.arm_pc;
    if (!W || !W->pending || pc != W->pending) { chain(&W->old_ill, sig, si, ctx); return; }
    unpatch();
    unsigned now = *(volatile unsigned *)W->addr;
    W->writes++;
    if (W->fault_addr - W->addr < 4 || now != W->old_value) {
        if (W->logged++ < 200) {
            raw_out("[watch] frame ");
            raw_dec(W->frame);
            raw_out("write ");
            raw_hex(W->addr);
            raw_hex(W->old_value);
            raw_out("-> ");
            raw_hex(now);
            raw_out("pc ");
            raw_hex(W->fault_pc);
            raw_out("lr ");
            raw_hex(W->fault_lr);
            raw_out("at ");
            raw_hex(W->fault_addr);
            raw_out("\n");
            /* the callers (unwinding through the signal frame; the store's own frame onwards) */
            void *bt[16];
            int n = backtrace(bt, 16), i = 0;
            while (i < n && (unsigned)(unsigned long)bt[i] - W->fault_pc > 8) i++;
            raw_out("[watch]   callers ");
            for (i = i < n ? i + 1 : 0; i < n; i++) raw_hex((unsigned)(unsigned long)bt[i]);
            raw_out("\n");
        }
    }
    if (W->armed) protect(1);
#else
    (void)c; (void)sig; (void)si;
#endif
}

static void watch_setup(void) {
    const char *v = host_getenv("PORT_WATCH");
    if (!v || !*v) return;
    char *end;
    unsigned addr = (unsigned)strtoul(v, &end, 16) & ~3u;
    watch_from = *end == ',' ? strtol(end + 1, &end, 0) : 1;
    watch_to = *end == ',' ? strtol(end + 1, &end, 0) : watch_from + 1;
    W = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (W == MAP_FAILED) host_fatal("PORT_WATCH: no memory");
    memset(W, 0, sizeof *W);
    W->addr = addr;
    W->pagesize = (unsigned)sysconf(_SC_PAGESIZE);
    W->page[W->npages++] = addr & ~(W->pagesize - 1);
    if (addr - RAM_BASE < RAM_SIZE) W->page[W->npages++] = (addr + K1_DELTA) & ~(W->pagesize - 1);
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
    sa.sa_sigaction = on_segv;
    sigaction(SIGSEGV, &sa, &W->old_segv);
    sa.sa_sigaction = on_ill;
    sigaction(SIGILL, &sa, &W->old_ill);
    host_log("[watch] %08x from frame %ld to %ld (page %08x, %u bytes)\n", addr, watch_from, watch_to, W->page[0],
             W->pagesize);
}

static void watch_frame(long frame) {
    if (!W) return;
    W->frame = frame;
    if (W->pending) { /* a trap that did not fire */
        unpatch();
        if (W->armed) protect(1);
    }
    if (frame == watch_from) {
        W->armed = 1;
        protect(1);
        host_log("[watch] frame %ld: watching %08x = %08x\n", frame, W->addr, *(unsigned *)W->addr);
    } else if (frame == watch_to && W->armed) {
        W->armed = 0;
        protect(0);
        host_log("[watch] frame %ld: stopped, %u writes to its page, %u logged; %08x = %08x\n", frame,
                 W->writes, W->logged, W->addr, *(unsigned *)W->addr);
    }
}

/* ------------------------------------------------------------------ the hook (os_dev.c, osSpTaskStartGo) */
void port_memdump_frame(long frame) {
    static int init;
    if (!init) {
        init = 1;
        watch_setup();
    }
    watch_frame(frame);
    if (host_env_list_has("PORT_RAMDUMP", frame)) write_dump(frame);
}
