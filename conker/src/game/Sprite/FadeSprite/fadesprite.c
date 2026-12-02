#include <ultra64.h>
#include "conker/sprite.h"
#include "conker/texture.h"

/* Shows a sprite that fades in over `fadeIn` frames, holds for `hold` frames and
 * fades out over `fadeOut` frames. */
void sprite_showFadeSprite(s32 fadeIn, s32 hold, s32 fadeOut) {
    Sprite2DParams desc;
    s32 total;

    desc.texture = &D_800917EC;
    desc.behavior = 10;
    desc.width = 64;
    desc.height = 32;
    desc.scaleX = 0x18FC;
    desc.scaleY = 0x1A12;
    desc.renderMode = 7;
    total = fadeIn + hold + fadeOut;
    desc.flags = 0;
    desc.data.fade.fadeInHold = (fadeIn << 16) | hold;
    desc.data.fade.fadeOutTotal = (fadeOut << 16) | total;
    desc.data.fade.unk10 = 10000;
    desc.timer = total;
    desc.frameSpeed = 0;
    desc.sOffset = 0;
    desc.extraWidth = 0;
    desc.frameCount = 1;
    desc.red = 0xFF;
    desc.green = 0xFF;
    desc.blue = 0xFF;
    desc.unk37 = 0x11;
    desc.alpha = 0;
    desc.frame = 0;
    desc.x = 228.0f;
    desc.y = 252.59259033203125f;
#ifdef TARGET_MIYOO
    /* desc.cycleType is never set; sprite_newSprite2D copies it and sprite_drawSprite2D tests it for 2 (two-cycle).
     * On the N64 it is 92($sp) of this 96-byte frame, the caller's sp - 4. The only caller, cutscene_handleEvent1
     * (seqevents.c, event 0x5C), calls cutscene_findEvent just before; its prologue saves s1 at 12($sp) of a 16-byte
     * frame, the same word, and the caller holds `total` (a cutscene frame count) in s1 there. The byte is that
     * word's top byte: 0 (one-cycle). */
    desc.cycleType = 0;
#endif
    sprite_newSprite2DDefault(&desc);
}
