/* Force-included into every game file of the port build (port/tools/build_port.py, -include): what the
 * TARGET_MIYOO branches in the game's source call. The N64 build never sees this file. */
#ifndef PORT_GAME_H
#define PORT_GAME_H
unsigned int port_rom_word(unsigned int romAddr);          /* a big-endian word of the cartridge */
void port_rom_copy(void *dst, unsigned int romAddr, unsigned int size);
#define PORT_BE32(p) __builtin_bswap32(*(const unsigned int *)(p)) /* a big-endian word in memory */
#define PORT_BE16(p) __builtin_bswap16(*(const unsigned short *)(p))
void port_swap_words(void *p, int words);                   /* big-endian words to host order, in place (any alignment) */
void port_swap16(void *p, unsigned int bytes);              /* big-endian halfwords to host order, in place (aligned) */
/* The byte at a 32-bit word's own address on the N64: its most significant byte, the last one on this host. What
 * IDO code that hands a word on as a byte pointer ((u8 *)&word) reads and writes. */
#define PORT_WORD_HI_BYTE(p) ((unsigned char *)(p) + 3)
/* `((math_random() & 1) ? s : 0) | ((math_random() & 1) ? t : 0)` with the draws in IDO's order: the right-hand one
 * (t) first. C leaves the order open and GCC draws left to right, which swaps the two flip flags
 * (port/tools/rand_order.py). Expanded where math_random is declared. */
#define PORT_RAND_FLIPS_RL(s, t) \
    ({ unsigned int port_flip_t_ = (math_random() & 1) ? (t) : 0; ((math_random() & 1) ? (s) : 0) | port_flip_t_; })
/* port/platform/conv_audio.c */
void port_conv_bankfile(void *file);
void port_conv_bank_block(void *buffer, int mode);
void port_conv_seqfile(void *file);
void port_conv_cseq_header(void *seq);
int port_spin_wait_pass(int count, int bound);
void port_song_started(int player);
void port_song_stopped(int player);
int port_song_state(int player, int state);
/* port/platform/conv_game.c: one routine per resource type */
void port_conv_level_settings(void *asset, int count);
/* IDO's float-to-unsigned conversion. Every float-to-integer conversion in game C is now IDO-exact at build level
 * (port/tools/f2i_rewrite.py: -1 and below give 0xFFFFFFFF, so a u8 gets 0xFF; 2^31 and up, below -2^31 and NaN give
 * 0x7FFFFFFF, as the reference runs IDO's code), so this is the plain conversion; kept for its caller. */
static inline unsigned int port_ido_f2u(float x) {
    return x;
}
/* A shift by a variable count as MIPS sllv does it: only the low 5 bits of the count are used (on ARM a count of
 * 32 or more gives 0). */
#define PORT_SLLV(x, n) ((x) << ((n) & 31))
/* The bits of a float as an integer: what a
 * handler that declares an integer where its caller passes a float receives on the N64 (MIPS o32 passes the
 * arguments after a first integer one by position, a float as its bits). */
static inline int port_f32_bits(float f) {
    union { float f; int i; } u;
    u.f = f;
    return u.i;
}
#endif
