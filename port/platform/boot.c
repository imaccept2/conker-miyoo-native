/* Native boot, and the boot pieces that are hand-written assembly on the N64 (init/Boot): the TLB and paging
 * set-up (nothing to do: the game's code is linked into the program), the decompressor (zlib), the debug traps.
 *
 * The N64 boots through the IPL (it loads the first megabyte and jumps to boot_romEntry), boot_romEntry (clears
 * the .bss, maps the code segment) and boot_entry (init/Boot/BootMain). Natively the program's loader has done
 * the first two; port_boot_main puts the values the IPL leaves in low memory, converts the data that still comes
 * from the ROM, and runs the game's own boot_entry, which starts the idle thread and through it the game.
 */
#include "port.h"
#include "conker/boot.h"

s32 gDebugStatusCode;

void port_boot_main(void) {
    /* what the N64's boot ROM leaves in low memory */
    *(u32 *)0x80000300 = OS_TV_NTSC;  /* osTvType */
    *(u32 *)0x80000308 = 0xB0000000;  /* osRomBase */
    *(u32 *)0x8000030C = 0;           /* osResetType: cold */
    *(u32 *)0x80000310 = 6105;        /* osCicId: the idle thread starts the game only on a CIC-6105 */
    *(u32 *)0x80000318 = 0x400000;    /* osMemSize: 4 MB (the game never uses the Expansion Pak) */
    port_convert_rom_data();
    boot_entry();
    host_fatal("boot_entry returned");
}

/* ------------------------------------------------------------------ TLB and paging: nothing to do */
void boot_invalidateTlbEntries(s32 first, s32 last) { (void)first; (void)last; }
/* init/Boot/Paging/pagesetup.s and pagebitmap.s, without the TLB: the page pool and its bitmap are still allocated,
 * exactly as on the N64, so the heap matches the original block for block (natively the pool stays unused). The
 * variables live at their N64 addresses (the linker places them there). */
extern u32 gPageFreeBitmapEnd;
extern s16 gPagePoolCount;
void *heap_alloc(s32 size, s32 tag, s32 align, s32 fromEnd, s32 mode);
void *allocate_memory(s32 size, s32 tag, s32 align, s32 mode);

void boot_initPaging(s32 count) {
    s32 previous = gPagePoolCount;
    void *pool;
    s32 n;
    *(s16 *)0x8003BE80 = 0x1FC;
    *(s16 *)0x8003BE82 = 0x3FF;
    for (;;) {
        gPagePoolCount = (s16)count;
        pool = heap_alloc(count << 12, 0xFF, 4, 1, 2);
        if (pool != NULL) break;
        count = previous;
    }
    gPagePool = (s32)((u32)pool & 0x0FFFFFFF);
    n = (gPagePoolCount + 7) >> 3;
    gPageFreeBitmap = (s32)allocate_memory(n, 0xFF, 0, 0);
    gPageFreeBitmapEnd = gPageFreeBitmap + n - 1;
}

void boot_resetPageBitmap(void) {
    u8 *p = (u8 *)gPageFreeBitmap, *end = (u8 *)gPageFreeBitmapEnd;
    s32 rest;
    for (;;) {
        *p = 0xFF;
        if (p == end) break;
        p++;
    }
    rest = gPagePoolCount & 7;
    if (rest != 0) *end = (u8)((2 << (rest - 1)) - 1);
}
/* boot_decompress, boot_inflateStream and boot_initInflateFixedTables: port/hasm/inflate.c */

/* ------------------------------------------------------------------ traps */
void boot_debugTrap(void) { host_log("[port] boot_debugTrap (status %08X)\n", (u32)gDebugStatusCode); }
void debug_fatalTrap(void) {
    host_backtrace();
    host_fatal("the game stopped itself: debug_fatalTrap, status code %08X", (u32)gDebugStatusCode);
}

/* PORT_ZERO_ALLOC=1, test-only: heap_alloc (init/Heap/Allocator) zero-fills each block's payload before the game
 * gets it, so bytes the game never writes hold 0 instead of each runtime's leftovers (the reference runtime's
 * RT_ZERO_ALLOC, tools/miyoo/ref-patches/rt-zeroalloc.patch; tools/miyoo/diverge.sh DIVERGE_ZERO=1). Off, nothing
 * changes. */
void port_heap_zero_fill(void *payload, u32 size) {
    static int zero = -1;
    if (zero < 0) zero = host_getenv("PORT_ZERO_ALLOC") != NULL;
    if (zero) __builtin_memset(payload, 0, size);
}

/* PORT_TRACE_ALLOC=1: every heap allocation with its size and caller (the game's allocator, init/Heap). */
void *heap_alloc(s32 size, s32 tag, s32 align, s32 fromEnd, s32 mode);
void *allocate_memory(s32 size, s32 tag, s32 align, s32 mode) {
    static int trace = -1;
    void *p;
    if (trace < 0) trace = host_getenv("PORT_TRACE_ALLOC") != NULL;
    p = heap_alloc(size, tag, align, 0, mode);
    if (trace) host_log("[alloc] %08X bytes tag %d align %d mode %d -> %p (from %p)\n", (u32)size, (int)tag, (int)align,
                        (int)mode, p, __builtin_return_address(0));
    return p;
}
