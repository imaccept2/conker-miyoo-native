/* Conker port: the per-game settings the miyoo64 kit's platform files read. */
#ifndef HH_GAME_H
#define HH_GAME_H
#define HH_GAME_ID "conker"
#define HH_GAME_TITLE "CONKER'S BAD FUR DAY"
#define HH_ENV(name) "CONKER_" name
#define HH_SS_MAGIC 0x434B5353u
/* The game's state lives in the emulated RDRAM, outside every renderer variable: nothing here is tagged. */
#define HH_SS_INCLUDE_LIST 1
#define HH_GS_BSS
#define HH_GS_DATA
#endif
