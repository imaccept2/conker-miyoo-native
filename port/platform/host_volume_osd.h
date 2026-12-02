/* Our own volume indicator (host_volume_osd.c): drawn into the shown page by the present thread. */
#ifndef HOST_VOLUME_OSD_H
#define HOST_VOLUME_OSD_H
#include <stdint.h>

/* host_input.c: a volume key event (KEY_VOLUMEUP/KEY_VOLUMEDOWN; value 0 up, 1 down, 2 autorepeat). menu_down:
 * MENU is held (keymon changes the brightness then, not the volume: no bar). Any thread; never blocks. */
void host_volume_key(int code, int value, int menu_down);

/* host_play.c blit_page: draws the bar into a finished 640x480 page (32-bit pixels, line bytes apart, turned 180
 * degrees as the page is) while it is due; returns at once when it is not. game_frame: 0 for the menu's pictures
 * (the menu redraws only on its keys, so a bar there could stay up stale; keymon's own bar is steady while
 * nothing flips). Present thread only. */
void host_volume_draw(uint8_t *page, int line, int game_frame);

#endif
