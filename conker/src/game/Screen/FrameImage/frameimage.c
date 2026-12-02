#include <ultra64.h>
#include "conker/boot.h"
#include "conker/game.h"
#include "conker/heap.h"
#include "conker/level.h"
#include "conker/screen.h"
#include "conker/view.h"


Gfx *screen_drawImage(Gfx *gfx, void *img, s32 arg2, s32 arg3) {
    u32 w;
    u32 x;
    u32 h;
    u32 y;
    u32 dy;
    u32 dx;
    u32 x2;

    dy = dy;
    w = gScreenWidth;
    h = gScreenHeight;

    gDPPipeSync(gfx++);
    gDPSetCombineMode(gfx++, G_CC_DECALRGBA, G_CC_DECALRGBA);
    gDPSetOtherMode(gfx++, 0xCFF, 0xF0A4000);
    gSPLoadGeometryMode(gfx++, 0);
    gSPTexture(gfx++, 0xFFFF, 0xFFFF, 0, G_TX_RENDERTILE, G_ON);
    dy = 16;
    for (y = 0; y < h; y += dy) {
        x = 0;
        dx = 128;
        if (y + dy > h) {
            dy = h - y;
        }
        for (; x < w; x += dx) {
            if (x + dx > w) {
                dx = w - x;
            }
            gDPLoadTextureTile(gfx++, img, G_IM_FMT_RGBA, G_IM_SIZ_16b, w, h, x, y, x + dx - 1, y + dy - 1, 0,
                               0, 0, 0, 0, 0, 0);
            gSPTextureRectangle(gfx++, x << 2, y << 2, (x + dx) << 2, (y + dy) << 2, G_TX_RENDERTILE, x << 5, y << 5,
                                1 << 10, 1 << 10);
            gDPPipeSync(gfx++);
        }
    }
    gDPSetOtherMode(gfx++, 0x80C3F, 0xF0A4000);
    return gfx;
}

#ifdef TARGET_MIYOO
/* The image (gZBuffer, an RDP image) is in the N64's byte order: its 16-bit pixels are swapped to host order for the
 * blur and back after it (game.h, RDP_PIXEL), with the one halfword past the end that the last row reads. */
static void port_swap_halfwords(u16 *p, s32 count) {
    for (; count > 0; count--, p++) {
        *p = __builtin_bswap16(*p);
    }
}
#endif

void screen_blurImage(u16 *arg0) {
    s32 y;
    s32 x;
    u16 *p;
    u16 *row;
    u16 prev;
    u16 cur;
    u16 next;
    u16 r;
    u16 g;
    u16 b;
    s32 w = gScreenWidth;
    s32 h = gScreenHeight;

#ifdef TARGET_MIYOO
    port_swap_halfwords(arg0, w * h + 1);
#endif
    row = arg0;
    for (y = 0; y < h; y++) {
        p = row + 1;
        cur = row[1];
        next = row[2];
        for (x = 1; x < w - 1; x++) {
            prev = cur;
            cur = next;
            next = p[2];
            r = (cur >> 11) & 0x1F;
            r += (prev >> 12) & 0xF;
            r += (next >> 12) & 0xF;
            g = (cur >> 6) & 0x1F;
            g += (prev >> 7) & 0xF;
            g += (next >> 7) & 0xF;
            b = (cur >> 1) & 0x1F;
            b += (prev >> 2) & 0xF;
            b += (next >> 2) & 0xF;
            prev = ((r & 0x3E) << 10) | ((g & 0x3E) << 5) | (b & 0x3E) | 1;
            p[1] = prev;
            p++;
        }
        row += w;
    }
#ifdef TARGET_MIYOO
    port_swap_halfwords(arg0, w * h + 1);
#endif
}

Gfx *screen_drawImageAlpha(Gfx *gfx, u8 *img, s32 arg2, s32 alpha) {
    u32 w;
    u32 y;
    u32 h;
    u8 *p;
    u32 stride;

    w = gScreenWidth;
    h = gScreenHeight;
    p = img;
    stride = w * 8;
    gDPSetPrimColor(gfx++, 0, 0, 255, 255, 255, alpha);
    gDPSetCombineMode(gfx++, G_CC_MODULATEI_PRIM, G_CC_MODULATEI_PRIM);
    gDPSetOtherMode(gfx++, 0xCFF, 0x504340);
    gSPLoadGeometryMode(gfx++, 0);
    gSPTexture(gfx++, 0xFFFF, 0xFFFF, 0, G_TX_RENDERTILE, G_ON);
    for (y = 0; y < h; y += 4) {
        gDPLoadTextureBlock(gfx++, OS_K0_TO_PHYSICAL(p), G_IM_FMT_RGBA, G_IM_SIZ_16b, w, 4, 0, 0, 0, 0, 0, 0, 0);
        gSPTextureRectangle(gfx++, 0, y << 2, (w - arg2) << 2, (y + 4) << 2, G_TX_RENDERTILE, 0, 0, 1 << 10,
                            1 << 10);
        gDPPipeSync(gfx++);
        p += stride;
    }
    return gfx;
}

void screen_setFrameEcho(s32 arg0, s32 arg1) {
    if (level == LEVEL_THE_WINDMILL && gExpansionPak == 0) {
        return;
    }
    if (arg1 == 0) {
        arg0 = 0;
    }
    gScreenCopyAlpha = arg0;
    if (arg0 != 0) {
        gFrameEchoPass = arg1;
    } else {
        gFrameEchoPass = 0;
    }
    if (arg0 == 0) {
        if (gScreenCopy != NULL) {
            heap_setTag((s32 *)(s32)gScreenCopy, 3); // matching: the int round trip keeps the load in v0
            gScreenCopy = NULL;
        }
    }
}

Gfx *screen_drawFrameEcho(Gfx *gfx) {
    s32 alpha;
    u16 *img;

    if ((gScreenCopyAlpha == 0 && level != LEVEL_W1_VOLCANO_RACE && level != LEVEL_WMP_VOLCANO_RACE) || gPaused != 0) {
        return gfx;
    }
    alpha = gScreenCopyAlpha;
    if (gScreenCopyAlpha != 0) {
        gDPPipeSync(gfx++);
        img = gScreenCopy;
        if (img != NULL) {
            gfx = screen_drawImageAlpha(gfx, (u8 *)img, 0, alpha);
        } else {
            gScreenCopy = allocate_memory(gScreenWidth * gScreenHeight * 2, 1, 3, 1);
            if (gScreenCopy == NULL) {
                return gfx;
            }
        }
        gDPSetColorImage(gfx++, G_IM_FMT_RGBA, G_IM_SIZ_16b, gScreenWidth, gScreenCopy);
        gDPSetScissor(gfx++, G_SC_NON_INTERLACE, 0, 0, gScreenWidth, gScreenHeight);
        gfx = screen_drawImage(gfx, gFramebuffers[gDrawBufferIndex], 0, 4);
        gDPSetOtherMode(gfx++, 0x82C3F, 0x552230);
        gSPSetGeometryMode(gfx++, 0x220405);
        gfx = view_setColorImage(gfx);
    }
    return gfx;
}
