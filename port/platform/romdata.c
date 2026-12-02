/* Data that is still taken from the ROM (asm data in the N64 build). The program holds none of it:
 * port/tools/build_port.py reserves room of the right size, and port_load_game_data (below) copies the bytes
 * from the player's own ROM at start-up, in N64 byte order. Each table the game reads as numbers is then
 * converted once at boot, before any game code runs. */
#include "port.h"

void port_swap32(void *p, u32 bytes) {
    u32 *w = (u32 *)p;
    u32 i;
    for (i = 0; i < bytes / 4; i++) w[i] = __builtin_bswap32(w[i]);
}

void port_swap_words(void *p, int words) {
    u8 *b = (u8 *)p;
    int i;
    for (i = 0; i < words; i++, b += 4) {
        u8 t0 = b[0], t1 = b[1];
        b[0] = b[3];
        b[1] = b[2];
        b[2] = t1;
        b[3] = t0;
    }
}

void port_swap16(void *p, u32 bytes) {
    u16 *h = (u16 *)p;
    u32 i;
    for (i = 0; i < bytes / 2; i++) h[i] = __builtin_bswap16(h[i]);
}

/* The tables still taken from the ROM: room for them is reserved in the program (port/tools/build_port.py writes
 * port_romdata_table), their bytes come from the user's ROM here, before any game code runs. */
typedef struct {
    u8 *dst;
    u32 kind; /* 0: the init data, stored as is; 1: inside the compressed game data; 2: the debugger, stored as is */
    u32 offset, size;
} RomDataEntry;
extern const RomDataEntry port_romdata_table[];
extern u8 game_us_rzip_ROM_START[], debugger_us_ROM_START[];
extern void *port_host_buffer(unsigned size);
extern s32 port_inflate(const void *src, void *dst, void *work); /* port/hasm/inflate.c */
static u8 unpack_work[0x2000]; /* the inflater's tables for the port's own unpacking (gDecompressWork's size) */

static u8 *game_data; /* the decompressed game data segment (as boot_mainThread would have it) */
static void load_game_data(void) {
    u32 base = (u32)game_us_rzip_ROM_START, at = base + port_rom_word(base);
    u32 header = port_rom_word(at), size = header & 0x7FFFFFFF;
    int out;
    game_data = (u8 *)port_host_buffer(size + 16);
    out = port_inflate(host_rom + at, game_data, unpack_work);
    if (out != (int)size) host_fatal("could not unpack the game data (%d of %u bytes)", out, size);
}

static void fill_rom_tables(void) {
    const RomDataEntry *e;
    for (e = port_romdata_table; e->dst != NULL; e++) {
        switch (e->kind) {
            case 0: port_rom_copy(e->dst, e->offset, e->size); break;
            case 1:
                if (game_data == NULL) load_game_data();
                __builtin_memcpy(e->dst, game_data + e->offset, e->size);
                break;
            default: port_rom_copy(e->dst, (u32)debugger_us_ROM_START + e->offset, e->size); break;
        }
    }
}

extern const u32 port_romdata_swap16[];

/* The game's data at its N64 addresses (port/tools/build_port.py: n64_layout). boot_mainThread clears the memory
 * above the init data, as on the N64, where it then unpacks the game data segment to 0x80082B20; natively
 * port_load_game_data puts back the initial values instead, as they are once the ROM tables are in. */
extern u8 __port_n64_game_data_start[], __port_n64_game_data_end[];
static u8 *game_data_image;

static void keep_game_data(void) {
    u32 size = (u32)(__port_n64_game_data_end - __port_n64_game_data_start);
    game_data_image = (u8 *)host_alloc(size);
    __builtin_memcpy(game_data_image, __port_n64_game_data_start, size);
}

void port_load_game_data(void) {
    if (game_data_image == NULL) host_fatal("port_load_game_data before the ROM tables are in");
    __builtin_memcpy(__port_n64_game_data_start, game_data_image,
                     (u32)(__port_n64_game_data_end - __port_n64_game_data_start));
}

/* boot_mainThread unpacks the game data segment with gDecompressWork as the inflater's work area. Natively the data
 * is linked in (port_load_game_data), but the game reads that area later (gShadowFaceFlags, levelmodels.c), so the
 * segment is unpacked once more here, into a host buffer, for the tables it leaves there. */
void port_unpack_game_data_tables(const void *compressed, void *work) {
    const u8 *c = (const u8 *)compressed;
    u32 size = (((u32)c[0] << 24) | ((u32)c[1] << 16) | ((u32)c[2] << 8) | c[3]) & 0x7FFFFFFF;
    int out = port_inflate(compressed, port_host_buffer(size + 16), work);
    if (out != (int)size) host_fatal("could not unpack the game data again (%d of %u bytes)", out, size);
}

void port_convert_rom_data(void) {
    const u32 *e;
    fill_rom_tables();
    for (e = port_romdata_swap16; e[0] != 0; e += 2) port_swap16((void *)e[0], e[1]);
    /* libm's quiet NaN, which the game's sinf/cosf return for an infinite argument: hasm-owned data at its N64
     * address (the linker places it there), from the init data */
    *(u32 *)0x8002C920 = port_rom_word(0x2C920); /* __libm_qnan_f */
    keep_game_data();
}
