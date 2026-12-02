/* The N64's float settings on the ARM.
 *
 * libultra runs the N64's FPU with denormal results flushed to zero; the ARM's FPSCR comes up with them kept. The
 * port sets FPSCR.FZ (bit 24) first thing in main(), before any thread or context exists, and leaves every other
 * bit as it is (rounding stays round-to-nearest). Each thread has its own FPSCR: a pthread starts with a copy of
 * its creator's (the kernel, and qemu-arm, copy the VFP state on clone), and a ucontext coroutine with the one
 * getcontext() captured, which glibc's ARM swapcontext saves and restores. So every thread entry calls
 * host_fpu_check() with its name: a thread that somehow started without FZ stops the program at once.
 *
 * New threads (audio, more renderer workers): call host_fpu_check("<name>") first thing at the thread's entry. */
#include <stdio.h>
#include <stdlib.h>

#include "host.h"

#define FPSCR_FZ (1u << 24)

static unsigned read_fpscr(void) {
    unsigned v;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(v));
    return v;
}

void host_fpu_set_ftz(void) {
    unsigned v = read_fpscr();
    __asm__ volatile("vmsr fpscr, %0" : : "r"(v | FPSCR_FZ) : "memory");
    host_fpu_check("main");
}

void host_fpu_check(const char *thread) {
    unsigned v = read_fpscr();
    if (!(v & FPSCR_FZ)) {
        fprintf(stderr, "[fpu] flush-to-zero is off in thread %s (FPSCR %08x)\n", thread, v);
        abort();
    }
}
