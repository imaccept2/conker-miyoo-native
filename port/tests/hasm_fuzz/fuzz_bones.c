/* port/hasm/bones.c against the recompiled originals. anim_copyRootMtx is driven with synthetic matrices;
 * anim_buildBoneMatrices decodes a real animation (header, bit-stream frames, bone table, AnimInstance) and needs
 * a recorded state (functions.md). gAnimMtxCursorPtr is linked at its N64 address here: both sides share it. */
#include <ultra64.h>
#include "conker/collision.h"
#include "harness.h"

void anim_copyRootMtx(void *dst, MtxF src);
extern u8 **gAnimMtxCursorPtr;

static void t_copyRootMtx(int i) {
    float m[16];
    int k, j;
    for (k = 0; k < 16; k++) m[k] = h_f32(1.0e4f);
    h_case("src=[%s %s %s ... %s]", h_fs(m[0]), h_fs(m[1]), h_fs(m[2]), h_fs(m[15]));
    for (k = 0; k < 2; k++) {
        hu32 src, dst, cursor;
        h_side(k);
        src = h_alloc(64, 8);
        dst = h_alloc(64, 8);
        cursor = h_alloc(4, 4);
        if (k == H_REF) {
            h_obj(src, 64, "f");
            h_obj(dst, 64, "f");
            h_obj(h_addr(&gAnimMtxCursorPtr), 4, "p");
        }
        for (j = 0; j < 16; j++) h_wf(src + 4 * j, m[j]);
        h_w32(h_addr(&gAnimMtxCursorPtr), cursor);
        if (k == H_REF) { ref_begin(); ref_a(0, dst); ref_a(1, src); ref_call(0x150A81A0); }
        else anim_copyRootMtx(h_ptr(dst), h_ptr(src));
    }
}

void fuzz_family(void) {
    h_run("anim_copyRootMtx", t_copyRootMtx);
}
