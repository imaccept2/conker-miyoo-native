/* C rewrites of the hand-written bone animation routines: game/Anim/BoneMtxState/bonemtxstate.s,
 * game/Anim/BoneMatrices/bonematrices.s and game/Anim/BoneMtxEval/bonemtxeval.s.
 *
 * anim_buildBoneMatrices decodes the current frame of an animation (and the frame or the animation it blends
 * with) into per-channel angles, scales and offsets, builds each bone's local matrix from them and the bone
 * table, then multiplies every local matrix by its parent's. In the assembly it is one routine whose parts jump
 * into each other and pass values in registers; here each part is a static function with real parameters, and
 * the assembly labels are in comments. Floating point follows the assembly operation by operation, in the same
 * order (see port/hasm/math.c); integer arithmetic keeps the 32-bit wrap of the MIPS instructions.
 *
 * Data read in N64 byte order (no loader converts it):
 *   - the bone table (gModelBones[id] = ModelHeader.bones, or AnimInstance.unk3F0), 16-byte entries
 *     {u8 parent matrix, u8 matrix, u8 channel, u8 -, f32 x, y, z}: bytes as bytes, the floats with PORT_BE32;
 *   - the animation header (AnimInstance.header, copied from the ROM by actor_startAnimState): bytes as bytes;
 *     the halfword at 0xA, the value descriptors that follow it and the 64-bit channel mask are big-endian;
 *   - the frame data (AnimInstance.frameBuf, copied from the ROM by actor_loadAnimFrames): bit streams the
 *     assembly reads 8 bytes at a time (ldl/ldr, any alignment), big-endian.
 * Native: AnimInstance's other fields, the command list (GameCommand, built by game/Bone/BoneCommands), the
 * matrices (MtxF) and the scratch buffers this file writes itself.
 */
#include <ultra64.h>
#include "conker/collision.h"
#include "conker/aim.h"

void anim_copyRootMtx(void *dst, MtxF src);

typedef union {
    u32 u; /* first: an initialiser sets the bits (sSine) */
    f32 f;
} FBits;
static f32 bits_f(u32 u) {
    FBits b;
    b.u = u;
    return b.f;
}

#include "hasm_fpconv.h" /* cvt_w_s, floor_w_s: the FPU's conversions, out of range as the reference runtime gives them */

/* the 32-bit shifts of the MIPS (sll on a negative value, sra) */
#define SLL(x, n) ((s32)((u32)(x) << (n)))

/* big-endian reads of the ROM data */
static f32 be_f32(const u8 *p) { return bits_f(PORT_BE32(p)); }
static u32 be_u16(const u8 *p) { return (u16)PORT_BE16(p); }
static s32 be_s16(const u8 *p) { return (s16)PORT_BE16(p); }
/* ldl/ldr: 8 bytes at any alignment */
static u64 be_u64(const u8 *p) {
    return ((u64)p[0] << 56) | ((u64)p[1] << 48) | ((u64)p[2] << 40) | ((u64)p[3] << 32) | ((u64)p[4] << 24) |
           ((u64)p[5] << 16) | ((u64)p[6] << 8) | (u64)p[7];
}

/* ------------------------------------------------------------------ the routines' state */
/* game/Anim/BoneMtxState/bonemtxstate.s .data: every word is 0 at start, so they stay where the linker places them
 * (their N64 addresses, memory that starts zeroed); D_80088554, D_80088558 and gAnimModAngle are in collision.h */
extern u8 *gAnimMtxCursor;     /* 0x80088540: the output matrices (MtxF, 64 bytes each, by matrix index) */
extern u8 **gAnimMtxCursorPtr; /* 0x80088544: the caller's cursor, moved past the matrices written */
extern u8 *D_80088548;         /* the bone table (big-endian) */
extern s16 *D_8008854C;        /* the frame's per-channel offsets (header flag 0x80), or NULL */
extern s32 D_80088550;         /* the channel being decoded, as a byte offset into AnimInstance's pairs (0 or 4) */
extern s32 D_8008855C;         /* D_80088554 of the current frame while the next one is decoded */
extern s32 D_80088560;         /* the header's distance, once the frame is past the last one */
extern s32 D_80088564;         /* blend the current frame with the next one (header flag 0x10, no animation blend) */
extern s16 *D_80088568;        /* where the next channel 0 offsets go */
extern s16 *D_8008856C;        /* the scale values of the decode in progress (for the commands) */
extern s16 *D_80088570;        /* scratch: angles, 3 per channel */
extern s16 *D_80088574;        /* scratch: scales, 3 per channel (0: none) */
extern s16 *D_80088578;        /* scratch: offsets, 3 per channel */
/* game/Anim/BoneMatrices/bonematrices.s .data: 0 at start */
extern s32 D_80088580;         /* the weight of the next frame (0..1024), from the decode */

/* The scratch buffers: on the N64 three areas of 12 bytes per channel below the routine's stack pointer, with
 * 0x100 bytes between them and the stack. Kept in the same order (the angles highest) so a decode that writes
 * past its area does what it did there; the room past the top only keeps such a write inside this buffer. */
#define SCRATCH_AREAS (3 * 12 * 255)
static u8 sScratch[SCRATCH_AREAS + 0x100 + 0xC00] __attribute__((aligned(8)));

/* D_150A9C3C: a quarter sine, T[i] = sin(i * pi / 1024) for i = 0..512. The assembly's table starts at the last word
 * of game/Math/MtxRotScaleF/mtxrotscalef.s (0, a nop) and continues with gQuarterSineTable
 * (game/Math/TriBoxFace/triboxface.s); copied here with the same bits. */
static const FBits sSine[513] = {
    0x00000000, 0x3B491080, 0x3BC91080, 0x3C16CC60, 0x3C491080, 0x3C7B506E, 0x3C96CA47, 0x3CAFEA3E,
    0x3CC90A35, 0x3CE22A2C, 0x3CFB4A23, 0x3D0A3401, 0x3D16C2F0, 0x3D2351DF, 0x3D2FDFC2, 0x3D3C6DA4,
    0x3D48FB87, 0x3D55885D, 0x3D621427, 0x3D6E9FF1, 0x3D7B2BBB, 0x3D83DB3C, 0x3D8A2014, 0x3D9064ED,
    0x3D96A93F, 0x3D9CED0B, 0x3DA33051, 0x3DA97397, 0x3DAFB656, 0x3DB5F916, 0x3DBC3AC9, 0x3DC27BF6,
    0x3DC8BD23, 0x3DCEFDCA, 0x3DD53DEA, 0x3DDB7CFE, 0x3DE1BC12, 0x3DE7FAA0, 0x3DEE38A8, 0x3DF475A3,
    0x3DFAB29E, 0x3E007747, 0x3E0394FB, 0x3E06B26C, 0x3E09CF9A, 0x3E0CEC42, 0x3E1008A7, 0x3E1324C8,
    0x3E164064, 0x3E195BFF, 0x3E1C76D1, 0x3E1F9160, 0x3E22ABAC, 0x3E25C572, 0x3E28DEF4, 0x3E2BF7F0,
    0x3E2F10AA, 0x3E3228DD, 0x3E354089, 0x3E3857F3, 0x3E3B6ED6, 0x3E3E8534, 0x3E419B4E, 0x3E44B09F,
    0x3E47C5AC, 0x3E4ADA34, 0x3E4DEE78, 0x3E5101F3, 0x3E5414E8, 0x3E57279A, 0x3E5A3982, 0x3E5D4B27,
    0x3E605C03, 0x3E636C9C, 0x3E667C6C, 0x3E698BB5, 0x3E6C9A78, 0x3E6FA8B5, 0x3E72B66B, 0x3E75C359,
    0x3E78CFC0, 0x3E7BDBA1, 0x3E7EE6FB, 0x3E80F8C6, 0x3E827DCC, 0x3E84026D, 0x3E8586CB, 0x3E870AE5,
    0x3E888E9B, 0x3E8A11ED, 0x3E8B94FB, 0x3E8D17C6, 0x3E8E9A2C, 0x3E901C2E, 0x3E919DED, 0x3E931F25,
    0x3E94A03C, 0x3E9620CD, 0x3E97A11B, 0x3E992104, 0x3E9AA088, 0x3E9C1FA7, 0x3E9D9E84, 0x3E9F1CDA,
    0x3EA09AED, 0x3EA2187A, 0x3EA395C4, 0x3EA512A9, 0x3EA68F08, 0x3EA80B24, 0x3EA986BA, 0x3EAB020C,
    0x3EAC7CD9, 0x3EADF740, 0x3EAF7143, 0x3EB0EAC0, 0x3EB263FA, 0x3EB3DCAD, 0x3EB554FC, 0x3EB6CCC4,
    0x3EB84428, 0x3EB9BB28, 0x3EBB31A1, 0x3EBCA7B5, 0x3EBE1D43, 0x3EBF926C, 0x3EC10710, 0x3EC27B4E,
    0x3EC3EF07, 0x3EC5625A, 0x3EC6D528, 0x3EC8476F, 0x3EC9B952, 0x3ECB2AAE, 0x3ECC9B84, 0x3ECE0BF6,
    0x3ECF7BC0, 0x3ED0EB25, 0x3ED25A04, 0x3ED3C85C, 0x3ED53650, 0x3ED6A39C, 0x3ED81062, 0x3ED97CC4,
    0x3EDAE87D, 0x3EDC53B1, 0x3EDDBE7F, 0x3EDF28A6, 0x3EE09247, 0x3EE1FB61, 0x3EE363F5, 0x3EE4CC03,
    0x3EE6336A, 0x3EE79A6B, 0x3EE900C5, 0x3EEA6677, 0x3EEBCBC5, 0x3EED306A, 0x3EEE948A, 0x3EEFF801,
    0x3EF15AF3, 0x3EF2BD3C, 0x3EF41F00, 0x3EF5803D, 0x3EF6E0D2, 0x3EF840C0, 0x3EF9A027, 0x3EFAFF09,
    0x3EFC5D20, 0x3EFDBAB2, 0x3EFF17BE, 0x3F003A00, 0x3F00E7DE, 0x3F019579, 0x3F0242AF, 0x3F02EFA2,
    0x3F039C41, 0x3F04488C, 0x3F04F484, 0x3F05A027, 0x3F064B88, 0x3F06F683, 0x3F07A13C, 0x3F084B90,
    0x3F08F5A1, 0x3F099F4D, 0x3F0A48B6, 0x3F0AF1BB, 0x3F0B9A6B, 0x3F0C42C8, 0x3F0CEAD1, 0x3F0D9286,
    0x3F0E39D6, 0x3F0EE0E3, 0x3F0F878B, 0x3F102DCF, 0x3F10D3D0, 0x3F11796C, 0x3F121EB4, 0x3F12C398,
    0x3F136827, 0x3F140C63, 0x3F14B03A, 0x3F1553BD, 0x3F15F6DC, 0x3F1699A6, 0x3F173C0C, 0x3F17DE0D,
    0x3F187FBB, 0x3F192114, 0x3F19C1F8, 0x3F1A6299, 0x3F1B02C5, 0x3F1BA29C, 0x3F1C420F, 0x3F1CE11E,
    0x3F1D7FD8, 0x3F1E1E1D, 0x3F1EBC0E, 0x3F1F599B, 0x3F1FF6D3, 0x3F209396, 0x3F212FF5, 0x3F21CBFF,
    0x3F226794, 0x3F2302D6, 0x3F239DA1, 0x3F243819, 0x3F24D22D, 0x3F256BCA, 0x3F260503, 0x3F269DE9,
    0x3F273659, 0x3F27CE64, 0x3F28660A, 0x3F28FD3B, 0x3F299418, 0x3F2A2A80, 0x3F2AC083, 0x3F2B5621,
    0x3F2BEB4A, 0x3F2C800F, 0x3F2D146E, 0x3F2DA858, 0x3F2E3BDE, 0x3F2ECEFF, 0x3F2F61AA, 0x3F2FF3E0,
    0x3F3085C2, 0x3F31171E, 0x3F31A815, 0x3F3238A8, 0x3F32C8C5, 0x3F33587D, 0x3F33E7C0, 0x3F34768E,
    0x3F3504F7, 0x3F3592EA, 0x3F362068, 0x3F36AD82, 0x3F373A26, 0x3F37C654, 0x3F38521E, 0x3F38DD61,
    0x3F396840, 0x3F39F2AA, 0x3F3A7C9E, 0x3F3B062D, 0x3F3B8F36, 0x3F3C17DB, 0x3F3CA00A, 0x3F3D27B3,
    0x3F3DAEF7, 0x3F3E35C6, 0x3F3EBC1F, 0x3F3F4203, 0x3F3FC760, 0x3F404C59, 0x3F40D0DD, 0x3F4154DA,
    0x3F41D873, 0x3F425B85, 0x3F42DE22, 0x3F43604A, 0x3F43E1FC, 0x3F446339, 0x3F44E3EF, 0x3F456441,
    0x3F45E3FC, 0x3F466352, 0x3F46E222, 0x3F47607C, 0x3F47DE61, 0x3F485BD1, 0x3F48D8BA, 0x3F49551D,
    0x3F49D10B, 0x3F4A4C83, 0x3F4AC786, 0x3F4B41F2, 0x3F4BBBF9, 0x3F4C357A, 0x3F4CAE75, 0x3F4D26FA,
    0x3F4D9F0A, 0x3F4E1683, 0x3F4E8D97, 0x3F4F0414, 0x3F4F7A1C, 0x3F4FEFAE, 0x3F5064AA, 0x3F50D930,
    0x3F514D40, 0x3F51C0CA, 0x3F5233BE, 0x3F52A64C, 0x3F531844, 0x3F5389C6, 0x3F53FAC2, 0x3F546B38,
    0x3F54DB38, 0x3F554AA1, 0x3F55B995, 0x3F562802, 0x3F5695EA, 0x3F57034B, 0x3F577026, 0x3F57DC7B,
    0x3F58485A, 0x3F58B3A2, 0x3F591E64, 0x3F5988B1, 0x3F59F267, 0x3F5A5BA7, 0x3F5AC450, 0x3F5B2C73,
    0x3F5B9421, 0x3F5BFB37, 0x3F5C61C8, 0x3F5CC7D2, 0x3F5D2D56, 0x3F5D9253, 0x3F5DF6BA, 0x3F5E5AAB,
    0x3F5EBE06, 0x3F5F20DA, 0x3F5F8327, 0x3F5FE4EF, 0x3F604620, 0x3F60A6CA, 0x3F6106EE, 0x3F61668C,
    0x3F61C593, 0x3F622414, 0x3F62820E, 0x3F62DF72, 0x3F633C60, 0x3F6398A6, 0x3F63F477, 0x3F644FB1,
    0x3F64AA54, 0x3F650471, 0x3F655E07, 0x3F65B717, 0x3F660F80, 0x3F666773, 0x3F66BECF, 0x3F671594,
    0x3F676BD3, 0x3F67C18B, 0x3F6816AD, 0x3F686B38, 0x3F68BF3C, 0x3F6912A9, 0x3F696590, 0x3F69B7E1,
    0x3F6A09AB, 0x3F6A5ADE, 0x3F6AAB7A, 0x3F6AFB8F, 0x3F6B4B0E, 0x3F6B99F6, 0x3F6BE857, 0x3F6C3622,
    0x3F6C8366, 0x3F6CD003, 0x3F6D1C19, 0x3F6D67A9, 0x3F6DB292, 0x3F6DFCF4, 0x3F6E46BF, 0x3F6E8FF3,
    0x3F6ED8A1, 0x3F6F20B8, 0x3F6F6838, 0x3F6FAF21, 0x3F6FF573, 0x3F703B3F, 0x3F708063, 0x3F70C500,
    0x3F710907, 0x3F714C77, 0x3F718F60, 0x3F71D1A2, 0x3F72134D, 0x3F725471, 0x3F7294FF, 0x3F72D4E5,
    0x3F731444, 0x3F73530D, 0x3F73913F, 0x3F73CED9, 0x3F740BDD, 0x3F744849, 0x3F74841F, 0x3F74BF5D,
    0x3F74FA05, 0x3F753416, 0x3F756D8F, 0x3F75A672, 0x3F75DECE, 0x3F761672, 0x3F764D90, 0x3F768416,
    0x3F76BA06, 0x3F76EF5F, 0x3F772410, 0x3F77583A, 0x3F778BCE, 0x3F77BEBA, 0x3F77F10F, 0x3F7822CD,
    0x3F7853F4, 0x3F788484, 0x3F78B47C, 0x3F78E3DE, 0x3F791299, 0x3F7940BC, 0x3F796E48, 0x3F799B3D,
    0x3F79C79B, 0x3F79F362, 0x3F7A1E82, 0x3F7A490A, 0x3F7A72FC, 0x3F7A9C56, 0x3F7AC519, 0x3F7AED35,
    0x3F7B14BA, 0x3F7B3BA7, 0x3F7B61FE, 0x3F7B87AD, 0x3F7BACC5, 0x3F7BD146, 0x3F7BF530, 0x3F7C1872,
    0x3F7C3B2E, 0x3F7C5D42, 0x3F7C7EAE, 0x3F7C9F84, 0x3F7CBFC2, 0x3F7CDF6A, 0x3F7CFE7A, 0x3F7D1CE3,
    0x3F7D3AB4, 0x3F7D57DE, 0x3F7D7471, 0x3F7D906D, 0x3F7DABD2, 0x3F7DC68F, 0x3F7DE0B5, 0x3F7DFA33,
    0x3F7E132B, 0x3F7E2B6B, 0x3F7E4324, 0x3F7E5A36, 0x3F7E70B0, 0x3F7E8683, 0x3F7E9BD0, 0x3F7EB064,
    0x3F7EC472, 0x3F7ED7D8, 0x3F7EEA96, 0x3F7EFCCE, 0x3F7F0E5E, 0x3F7F1F47, 0x3F7F2F98, 0x3F7F3F53,
    0x3F7F4E66, 0x3F7F5CE2, 0x3F7F6AC6, 0x3F7F7803, 0x3F7F84A9, 0x3F7F90B8, 0x3F7F9C20, 0x3F7FA6DF,
    0x3F7FB107, 0x3F7FBA99, 0x3F7FC393, 0x3F7FCBE6, 0x3F7FD391, 0x3F7FDAB6, 0x3F7FE122, 0x3F7FE708,
    0x3F7FEC46, 0x3F7FF0DC, 0x3F7FF4ED, 0x3F7FF844, 0x3F7FFB16, 0x3F7FFD3F, 0x3F7FFEC1, 0x3F7FFFAC,
    0x3F800000,
};
#define SIN_T(byteOffset) (sSine[(byteOffset) >> 2].f)

/* The handlers for a bone's remap value k: gAnimModAngle + 8 * k in the assembly is {handler, call it}, the words
 * after D_80088580 (bonematrices.s .data). Values 1 to 5 have a handler that is called; the game's remap lists
 * (game/Bone/BoneRemap) use no other. */
static void (*const sBoneHandlers[6])(void) = {
    NULL, func_15036CE8, aim_updateByType, func_1503A60C, func_1503A678, func_1503A7F0,
};

/* ------------------------------------------------------------------ game/Anim/BoneMtxState/bonemtxstate.s */
/* anim_copyRootMtx: the transform as the only matrix (entered from anim_buildBoneMatrices with no animation) */
void anim_copyRootMtx(void *dst, MtxF src) {
    u32 *d = (u32 *)dst;
    const u32 *s = (const u32 *)src;
    s32 i;
    for (i = 0; i < 16; i++) d[i] = s[i]; /* ld/sd, 8 bytes at a time */
    *gAnimMtxCursorPtr = (u8 *)dst + 0x40;
}

/* ------------------------------------------------------------------ game/Anim/BoneMtxEval: the frame decoder */
typedef struct {
    s16 *rot;   /* $t5: where the angles go; past them on return */
    s16 *scale; /* $t1: where the scales go; past them on return */
    f32 x, y, z; /* $f22, $f23, $f24: the root translation */
} FrameOut;

/* The bits of value `bits` wide at the top of the two 64-bit windows (dsrlv by 64 - bits). */
#define TOP(win, bits) ((s32)((win) >> (64 - (bits))))

/* func_150A8A18 (with func_150A8A00 .. func_150A8EC0): decodes one frame of channel chOff (0 or 4) of anim into
 * out->rot and out->scale, interpolating between the frame at `frame` and the one nextOff bytes further, then applies
 * the command list. Register arguments: $t0 = chOff, $t4 = frame, $s4 = nextOff, $a3 = header, $f4 = pos. */
static void bone_decodeFrame(FrameOut *out, s32 chOff, u8 *frame, s32 nextOff, u8 *header, AnimInstance *anim, f32 pos,
                             s16 *cmd, s32 scaleArg) {
    s16 *t5 = out->rot, *t1 = out->scale;
    s16 *rotBase;      /* $t0 after the entry */
    u8 *t3, *t4, *s4;  /* descriptors; this frame's bits; the next frame's bits */
    u64 s3, s7;        /* the bit windows of the two frames */
    s32 t6, t9, s0, s1, s2, s5, t7, t8;
    f32 f4 = pos, f5, f6, f8, f22, f23, f24, f25;

    D_80088550 = chOff;
    D_8008856C = t1;
    t4 = frame;
    if (t4 == NULL) {
        t4 = (u8 *)D_80088570;
    }
    /* .L150A8A38 */
    rotBase = t5;
    t3 = header + 0xA;
    t6 = header[1];
    s4 = (u8 *)((u32)t4 + (u32)nextOff);
    s1 = D_80088550;
    f24 = anim->numFrames[s1 >> 2];
    f6 = 1.0f;
    f8 = f24 - f6;
    if (!(f8 <= f4)) { /* c.ole.s $f8, $f4 */
        t9 = header[8];
        t9 = t9 + 1;
        f6 = (f32)t9;
        f22 = f8 / f6;
        f22 = (f32)floor_w_s(f22);
        f22 = f22 * f6;
        if (!(f4 < f22)) {
            f4 = f4 - f22;
            f6 = f8 - f22;
        }
        /* .L150A8AC0 */
        f4 = f4 / f6;
    }
    /* .L150A8AC4 */
    f6 = (f32)floor_w_s(f4);
    f8 = f4 - f6;
    f5 = 1024.0f;
    f4 = f8 * f5;
    t9 = cvt_w_s(f4);
    if (header[7] & 0x10) {
        /* func_150A8A00: no interpolation; the weight is kept for the blend with the next frame */
        D_80088580 = t9;
        s4 = t4;
        t9 = 0;
    }

    /* func_150A8B00 */
    s1 = header[7];
    t3 += (u32)(s1 & 0x40) >> 5;
    t3 += (u32)(s1 & 0x20) >> 4;
    s1 = s1 & 0x80;
    if (s1 != 0) {
        /* per-channel offsets: 3 halfwords for each channel whose mask bit is set, zeros for the others */
        u8 *w = (u8 *)D_80088568; /* $t7 */
        u8 *end, *stop;
        u64 mask, a, b;
        s32 s6, n4;
        s1 = (s32)w;
        s6 = t6 - 1;
        n4 = s6 << 2;
        end = w + n4;
        n4 = (u32)n4 >> 1;
        end = end + n4;
        mask = be_u64(t3);
        s6 = s6 + 15;
        s6 = (u32)s6 >> 4;
        s6 = s6 << 1;
        t3 += s6;
        do {
            /* .L150A8B60 */
            if ((s64)mask < 0) {
                stop = w + 6;
                a = be_u64(t4);
                b = be_u64(s4);
                t4 += 6;
                s4 += 6;
                do {
                    /* .L150A8B84 */
                    s32 v0 = (s32)((s64)a >> 48), v1 = (s32)((s64)b >> 48);
                    v1 = v1 - v0;
                    v1 = v1 * t9;
                    v1 = v1 >> 10;
                    v1 = v1 + v0;
                    *(s16 *)w = (s16)v1;
                    a <<= 16;
                    b <<= 16;
                    w += 2;
                } while (stop != w);
                mask <<= 1;
            } else {
                /* .L150A8BD4: sdl/sdr of zero, 8 bytes */
                s32 i;
                for (i = 0; i < 8; i++) w[i] = 0;
                w += 6;
                mask <<= 1;
            }
        } while (end != w);
        /* func_150A8BEC */
        if (D_80088550 == 0) {
            D_80088568 = (s16 *)w;
        }
    }
    /* .L150A8C04 */
    D_8008854C = (s16 *)s1;
    t6 = t6 - 1;
    t7 = t6 << 1;
    t6 = t6 + t7;
    s3 = be_u64(t4);
    s7 = be_u64(s4);
    s2 = 0;

    /* the root translation: x */
    s1 = header[6];
    s0 = (u32)s1 >> 4;
    t7 = SLL((s8)header[0], 12);
    if (s0 != 0) {
        s2 = s2 + s0;
        s5 = TOP(s3, s0);
        t8 = TOP(s7, s0);
        t8 = t8 - s5;
        t8 = t8 * t9;
        s5 = SLL(s5, 10);
        s5 = s5 + t8;
        s5 = s5 >> 5;
        t7 = t7 + s5;
        s3 <<= s0;
        s7 <<= s0;
    }
    /* .L150A8C84: y */
    f22 = (f32)t7;
    s0 = s1 & 0xF;
    t7 = SLL((s8)header[2], 12);
    if (s0 != 0) {
        s2 = s2 + s0;
        s5 = TOP(s3, s0);
        t8 = TOP(s7, s0);
        t8 = t8 - s5;
        t8 = t8 * t9;
        s5 = SLL(s5, 10);
        s5 = s5 + t8;
        s5 = s5 >> 5;
        t7 = t7 + s5;
        s3 <<= s0;
        s7 <<= s0;
    }
    /* .L150A8CE0 */
    s1 = SLL(scaleArg, 12);
    t7 = t7 + s1;
    f23 = (f32)t7;
    /* z, or with header flag 0x40 the distance moved (D_80088554, D_80088558) and z = 0 */
    s1 = header[7];
    s0 = s1 & 0xF;
    t7 = SLL((s8)header[4], 12);
    if (s0 != 0) {
        s2 = s2 + s0;
        s5 = TOP(s3, s0);
        t8 = TOP(s7, s0);
        t8 = t8 - s5;
        if (!(header[7] & 0x40)) {
            t8 = t8 * t9;
            s5 = SLL(s5, 10);
            s5 = s5 + t8;
            s5 = s5 >> 5;
            t7 = t7 + s5;
        } else {
            /* .L150A8D74 */
            t7 = 0;
            if (D_80088550 == 0) {
                s1 = be_s16(header + 0xA);
                D_80088558 = s1;
                f24 = anim->numFrames[D_80088550 >> 2];
                f25 = 1.0f;
                f24 = f24 - f25;
                f25 = anim->frame[D_80088550 >> 2];
                if (f24 < f25) {
                    /* .L150A8D5C */
                    s1 = be_s16(header + 0xA);
                    D_80088560 = s1;
                    t8 = s1 - s5;
                }
                /* func_150A8DC4 */
                t8 = t8 * t9;
                s5 = SLL(s5, 10);
                s5 = s5 + t8;
                D_80088554 = s5;
            }
        }
        /* func_150A8DE4 */
        s3 <<= s0;
        s7 <<= s0;
    }
    /* .L150A8DEC */
    f24 = (f32)t7;
    t7 = 0xFFF0;

    /* the values: 3 per channel after the root; descriptor = base (bits 4..15) | width (bits 0..3); bit 4 of the
     * base: a scale value follows */
    do {
        /* .L150A8DFC */
        s0 = be_u16(t3);
        s1 = s0 & 0xF;
        s0 = s0 & t7;
        if (s1 != 0) {
            s2 = s2 + s1;
            if (!(s2 < 0x41)) {
                s32 bytes;
                s2 = s2 - s1;
                bytes = (u32)s2 >> 3;
                t4 += bytes;
                s4 += bytes;
                s2 = s2 & 7;
                s3 = be_u64(t4);
                s7 = be_u64(s4);
                s3 <<= s2;
                s7 <<= s2;
                s2 = s2 + s1;
            }
            /* .L150A8E50 */
            s5 = TOP(s3, s1);
            t8 = TOP(s7, s1);
            t8 = t8 - s5;
            t8 = SLL(t8, 21) >> 21;
            t8 = t8 * t9;
            t8 = t8 >> 10;
            s5 = s5 + t8;
            s5 = SLL(s5, 5);
            s0 = s0 + s5;
            s3 <<= s1;
            s7 <<= s1;
        }
        /* .L150A8E90 */
        *t5 = (s16)s0;
        s0 = s0 & 0x10;
        if (s0 == 0) {
            *t1 = (s16)s0;
            t1++;
            t5++;
            t3 += 2;
            t6 = t6 - 1;
            continue;
        }
        /* .L150A8F4C: the scale value */
        s0 = be_u16(t3 + 2);
        t3 += 4;
        t5++;
        s1 = s0 & 0xF;
        s0 = s0 & t7;
        if (s1 != 0) {
            s2 = s2 + s1;
            if (!(s2 < 0x41)) {
                s32 bytes;
                s2 = s2 - s1;
                bytes = (u32)s2 >> 3;
                t4 += bytes;
                s4 += bytes;
                s2 = s2 & 7;
                s3 = be_u64(t4);
                s7 = be_u64(s4);
                s3 <<= s2;
                s7 <<= s2;
                s2 = s2 + s1;
            }
            /* .L150A8FA8 */
            s5 = TOP(s3, s1);
            t8 = TOP(s7, s1);
            t8 = t8 - s5;
            t8 = t8 * t9;
            s5 = SLL(s5, 7);
            t8 = t8 >> 3;
            s5 = s5 + t8;
            s5 = s5 >> 2;
            s0 = s0 + s5;
            s3 <<= s1;
            s7 <<= s1;
        }
        /* .L150A8FE4 */
        *t1 = (s16)s0;
        t1++;
        t6 = t6 - 1;
    } while (t6 != 0);

    /* func_150A8EBC, func_150A8EC0: the commands; an opcode below 0x800 adds to the angle at that byte offset, one
     * above scales the scale value at (opcode & 0x7FF) (0 counts as 0x4000, 1.0), 0x1000 ends the list */
    for (;;) {
        u32 op = (u16)cmd[0];
        s16 *p;
        if (op == 0x1000) {
            break;
        }
        if ((s32)op < 0x800) {
            p = (s16 *)((u8 *)rotBase + op);
            s5 = *p;
            t8 = cmd[1];
            s5 = s5 + t8;
            *p = (s16)s5;
            cmd += 2;
            continue;
        }
        /* .L150A8F04 */
        p = (s16 *)((u8 *)D_8008856C + (op & 0x7FF));
        s5 = *p;
        if (s5 == 0) {
            s5 = 0x4000;
        }
        t8 = cmd[1];
        s5 = s5 * t8;
        s5 = (u32)s5 >> 14;
        *p = (s16)s5;
        cmd += 2;
    }
    out->rot = t5;
    out->scale = t1;
    out->x = f22;
    out->y = f23;
    out->z = f24;
}

/* ------------------------------------------------------------------ game/Anim/BoneMatrices: the blended bones */
typedef struct {
    f32 f6, f7, f8, f9, f10, f11, f12, f13, f18, f19;
} HalfAngles;

/* The cosine and sine of half of a 16-bit angle (bits 6..14 index the quarter sine, bit 15 adds a quarter turn):
 * the three pieces of func_150A8918 / func_150A8954 / func_150A8990. */
static void bone_halfCosSin(s32 t7, f32 *c, f32 *s) {
    const f32 f30 = 0.0f;
    u32 t2 = (u32)t7 >> 6;
    u32 s3;
    t2 = t2 << 2;
    s3 = t2 & 0x7FC;
    if (t7 >= 0) {
        *s = SIN_T(s3);
        *c = SIN_T(0x800 - s3);
    } else {
        /* .L150A8944 */
        f32 f0 = SIN_T(s3);
        *s = SIN_T(0x800 - s3);
        *c = f30 - f0;
    }
}

/* func_150A8918 (through func_150A89DC): the products of the half-angle cosines and sines of the three angles at
 * `angles`, which the caller combines into a quaternion. $f0/$f1, $f2/$f3, $f18/$f19 are cos/sin of x, y, z. */
static void bone_halfAngles(const s16 *angles, HalfAngles *q) {
    f32 f0, f1, f2, f3;
    bone_halfCosSin(angles[0], &f0, &f1);
    /* func_150A8954 */
    bone_halfCosSin(angles[1], &f2, &f3);
    /* func_150A8990 */
    q->f6 = f0 * f2;
    q->f7 = f0 * f3;
    q->f8 = f1 * f2;
    q->f9 = f1 * f3;
    bone_halfCosSin(angles[2], &q->f18, &q->f19);
    /* func_150A89DC */
    q->f10 = q->f6 * q->f18;
    q->f11 = q->f9 * q->f19;
    q->f12 = q->f8 * q->f18;
    q->f13 = q->f7 * q->f19;
}

/* func_150A8414 (through func_150A8808): the local matrices when the frame blends with a second one (the next frame,
 * or the previous animation): scales and offsets are blended as integers, the rotations as quaternions (the second
 * negated when they point apart), normalised into the matrix. rotB, scaleB: the second decode's values; header: the
 * second decode's header; rootA: the first decode's root translation; root: the second's in, the blend out. */
static void bone_blendLocal(u8 *header, s16 *rotB, s16 *scaleB, s32 t6, const f32 *rootA, f32 *root, s32 numParts) {
    const f32 f30 = 0.0f;
    s16 *s5 = D_80088574; /* the first decode's scales */
    u8 *t0 = D_80088548;  /* the bone table */
    s16 *t5 = D_80088570; /* the first decode's angles */
    s16 *s7 = scaleB;
    s16 *t4 = rotB;
    s16 *s4, *t8, *t9;
    s32 t1, t2, t7;
    f32 f0, f1, f2, f3, f4, f5, f6, f7, f8, f9, f10, f11, f12, f13, f14, f15, f16, f17, f19, f20, f21;
    f32 f25, f26, f27, f28, f29, f31;
    f32 f22 = root[0], f23 = root[1], f24 = root[2];
    HalfAngles q;

    t1 = header[7] & 0x20;
    if (t1 != 0) {
        t1 = t4[1];
    }
    gAnimModAngle = t1;
    t1 = numParts;
    f20 = (f32)t6;
    f21 = 1024.0f;
    f28 = f20 / f21; /* the second's weight */
    f31 = 1.0f;
    f29 = 2.0f;
    f27 = f31 - f28; /* the first's */
    f13 = rootA[0] - f22;
    f14 = rootA[1] - f23;
    f15 = rootA[2] - f24;
    f13 = f13 * f27;
    f14 = f14 * f27;
    f15 = f15 * f27;

    /* .L150A84DC: the scales, into the first decode's (0 is 1.0 when the other one has a scale) */
    s4 = s7 + numParts * 3;
    do {
        u32 b = (u16)*s7++, a;
        if (b == 0) {
            a = (u16)*s5++;
            if (a == 0) {
                continue;
            }
            /* .L150A8504 */
            b = 0x4000;
        } else {
            /* .L150A850C */
            a = (u16)*s5++;
            if (a == 0) {
                a = 0x4000;
            }
        }
        /* func_150A851C */
        t2 = (s32)b - (s32)a;
        t2 = t2 * t6;
        t2 = t2 >> 10;
        t2 = t2 + (s32)a;
        s5[-1] = (s16)t2;
    } while (s4 != s7);

    /* func_150A8538: the offsets, into D_80088578 */
    s5 = D_80088578;
    t8 = s5;
    t9 = t8 + numParts * 3;
    s7 = D_80088568;
    if (s5 == s7) {
        /* only the second decode has offsets (at D_80088578), or neither */
        s7 = D_8008854C;
        if (s7 == NULL) {
            goto L8628;
        }
        do {
            /* .L150A856C */
            t2 = *t8;
            t2 = t2 * t6;
            t2 = t2 >> 10;
            *t8 = (s16)t2;
            t8++;
        } while (t9 != t8);
    } else {
        /* .L150A859C */
        s7 = D_8008854C;
        if (s7 == NULL) {
            do {
                /* .L150A85AC: only the first */
                t7 = *t8;
                t2 = -t7;
                t2 = t2 * t6;
                t2 = t2 >> 10;
                t2 = t2 + t7;
                *t8 = (s16)t2;
                t8++;
            } while (t9 != t8);
        } else {
            do {
                /* .L150A85E4: both */
                t2 = *s7;
                t7 = *s5;
                t2 = t2 - t7;
                t2 = t2 * t6;
                t2 = t2 >> 10;
                t2 = t2 + t7;
                *t8 = (s16)t2;
                s5++;
                s7++;
                t8++;
            } while (t9 != t8);
        }
    }
    /* func_150A8620 */
    s7 = D_80088578;
L8628:
    s5 = D_80088574;
    f22 = f13 + f22;
    f23 = f14 + f23;
    f24 = f15 + f24;
    root[0] = f22;
    root[1] = f23;
    root[2] = f24;

    do {
        /* .L150A863C */
        f32 *m;
        u16 *sc;
        s32 s1 = t0[2] * 6; /* the channel's byte offset */
        sc = (u16 *)((u8 *)s5 + s1);
        bone_halfAngles((s16 *)((u8 *)t5 + s1), &q);
        f14 = q.f7 * q.f18;
        f20 = q.f10 + q.f11;
        f15 = q.f8 * q.f19;
        f21 = q.f12 - q.f13;
        f16 = q.f6 * q.f19;
        f25 = f14 + f15;
        f17 = q.f9 * q.f18;
        f26 = f16 - f17;
        bone_halfAngles((s16 *)((u8 *)t4 + s1), &q);
        f14 = q.f7 * q.f18;
        f4 = q.f10 + q.f11;
        f15 = q.f8 * q.f19;
        f5 = q.f12 - q.f13;
        f16 = q.f6 * q.f19;
        f6 = f14 + f15;
        f17 = q.f9 * q.f18;
        f7 = f16 - f17;
        f10 = f20 * f4;
        f11 = f21 * f5;
        f12 = f25 * f6;
        f10 = f10 + f11;
        f13 = f26 * f7;
        f10 = f10 + f12;
        f20 = f20 * f27;
        f10 = f10 + f13;
        f21 = f21 * f27;
        f25 = f25 * f27;
        if (f10 < f30) {
            f4 = f30 - f4;
            f5 = f30 - f5;
            f6 = f30 - f6;
            f7 = f30 - f7;
        }
        /* .L150A86EC */
        f26 = f26 * f27;
        f4 = f4 * f28;
        f5 = f5 * f28;
        f10 = f20 + f4;
        f6 = f6 * f28;
        f11 = f21 + f5;
        f7 = f7 * f28;
        f12 = f25 + f6;
        f0 = f10 * f10;
        f13 = f26 + f7;
        f1 = f11 * f11;
        f2 = f12 * f12;
        f0 = f0 + f1;
        f1 = f13 * f13;
        f0 = f0 + f2;
        f0 = f0 + f1;
        f4 = f29 / f0;
        f0 = f11 * f4;
        f1 = f12 * f4;
        f2 = f13 * f4;
        m = (f32 *)(gAnimMtxCursor + (t0[1] << 6));
        f3 = f10 * f0;
        f4 = f10 * f1;
        f5 = f10 * f2;
        f6 = f11 * f0;
        f7 = f11 * f1;
        f8 = f11 * f2;
        f20 = f7 + f5;
        f17 = f13 * f2;
        f21 = f8 - f4;
        f15 = f12 * f1;
        f25 = f8 + f4;
        f16 = f12 * f2;
        f19 = f15 + f17;
        f19 = f31 - f19;
        f26 = f16 - f3;
        f10 = f6 + f15;
        f10 = f31 - f10;
        f4 = f16 + f3;
        f2 = f7 - f5;
        f3 = f6 + f17;
        f3 = f31 - f3;
        f1 = bits_f(0x38800000); /* 1/16384 */
        /* each row times its scale / 0x4000 when the scale is not 0 (.L150A887C, .L150A88B0, .L150A88E4) */
        if (sc[0] != 0) {
            f0 = (f32)(s32)sc[0];
            f0 = f0 * f1;
            f19 = f19 * f0;
            f20 = f20 * f0;
            f21 = f21 * f0;
        }
        m[0] = f19;
        m[1] = f20;
        m[2] = f21;
        /* .L150A87E8 */
        if (sc[1] != 0) {
            f0 = (f32)(s32)sc[1];
            f0 = f0 * f1;
            f2 = f2 * f0;
            f3 = f3 * f0;
            f4 = f4 * f0;
        }
        m[4] = f2;
        m[5] = f3;
        m[6] = f4;
        /* .L150A87FC */
        if (sc[2] != 0) {
            f0 = (f32)(s32)sc[2];
            f0 = f0 * f1;
            f25 = f25 * f0;
            f26 = f26 * f0;
            f10 = f10 * f0;
        }
        m[8] = f25;
        m[9] = f26;
        m[10] = f10;
        /* func_150A8808: the bone's position, plus the offsets / 16 */
        f2 = be_f32(t0 + 4);
        f3 = be_f32(t0 + 8);
        f4 = be_f32(t0 + 12);
        t0 += 16;
        if (s7 != NULL) {
            s16 *off = (s16 *)((u8 *)s7 + s1);
            f1 = bits_f(0x3D800000); /* 0.0625 */
            f25 = (f32)off[0];
            f25 = f25 * f1;
            f2 = f2 + f25;
            f25 = (f32)off[1];
            f25 = f25 * f1;
            f3 = f3 + f25;
            f25 = (f32)off[2];
            f25 = f25 * f1;
            f4 = f4 + f25;
        }
        /* .L150A8860 */
        m[12] = f2;
        m[13] = f3;
        m[14] = f4;
        t1 = t1 - 1;
    } while (t1 != 0);
}

/* ------------------------------------------------------------------ game/Anim/BoneMtxEval: the unblended bones */
/* The cosine and sine of a 16-bit angle: bits 14..15 pick the quarter, bits 5..13 index the quarter sine (the
 * three pieces func_150A9114, func_150A9198, func_150A9218). */
static void bone_cosSin(u32 h, f32 *c, f32 *s) {
    const f32 f30 = 0.0f;
    u32 t2 = h >> 5;
    u32 t7 = t2 & 0x600;
    u32 t4 = (t2 << 2) & 0x7FC;
    if (t7 == 0x600) {
        /* .L150A9164 */
        *c = SIN_T(t4);
        *s = f30 - SIN_T(0x800 - t4);
    } else if (t7 == 0x400) {
        /* .L150A9180 */
        f32 f1 = SIN_T(t4), f0 = SIN_T(0x800 - t4);
        *s = f30 - f1;
        *c = f30 - f0;
    } else if (t7 == 0x200) {
        /* .L150A9150 */
        f32 f0 = SIN_T(t4);
        *s = SIN_T(0x800 - t4);
        *c = f30 - f0;
    } else {
        *s = SIN_T(t4);
        *c = SIN_T(0x800 - t4);
    }
}

/* .L150A9000 (through func_150A92A8): the local matrices from one decode, the rotation from the three angles
 * (x, then z, then y in the code), each row times its scale / 0x4000 when the scale is not 0. */
static void bone_plainLocal(AnimInstance *anim, s32 numParts) {
    const f32 f30 = 0.0f;
    u8 *t0 = D_80088548;
    s16 *a2 = D_80088570;
    u8 *a3, *s5;
    s16 *t8, *s0;
    s32 t1;
    f32 f0, f1, f2, f3, f4, f5, f6, f7, f8, f9, f10, f12, f13, f14, f15, f16, f17, f18, f19, f20, f21;

    t1 = anim->header[0][7];
    t1 = t1 & 0x20;
    if (t1 != 0) {
        t1 = a2[1];
    }
    /* .L150A9024 */
    gAnimModAngle = t1;
    a3 = gAnimMtxCursor;
    s5 = t0 + (numParts << 4);
    f21 = bits_f(0x38800000); /* 1/16384 */
    t8 = D_80088574;
    s0 = D_8008854C;
    do {
        /* .L150A9074 */
        f32 *a0 = (f32 *)(a3 + (t0[1] << 6));
        s32 ch = t0[2] * 6;
        u16 *s7 = (u16 *)((u8 *)t8 + ch);
        u16 *rot;
        if (s0 != NULL) {
            s16 *t2 = (s16 *)((u8 *)s0 + ch);
            f32 f5 = bits_f(0x3D800000); /* 0.0625 */
            f0 = be_f32(t0 + 4);
            f1 = (f32)t2[0];
            f1 = f1 * f5;
            f0 = f0 + f1;
            a0[12] = f0;
            f0 = be_f32(t0 + 8);
            f1 = (f32)t2[1];
            f1 = f1 * f5;
            f0 = f0 + f1;
            a0[13] = f0;
            f0 = be_f32(t0 + 12);
            f1 = (f32)t2[2];
            f1 = f1 * f5;
            f0 = f0 + f1;
            a0[14] = f0;
        } else {
            /* .L150A90FC: the words copied */
            a0[12] = be_f32(t0 + 4);
            a0[13] = be_f32(t0 + 8);
            a0[14] = be_f32(t0 + 12);
        }
        /* func_150A9114 */
        rot = (u16 *)((u8 *)a2 + ch);
        bone_cosSin(rot[0], &f0, &f1);
        /* func_150A9198 */
        bone_cosSin(rot[2], &f4, &f5);
        /* func_150A9218 */
        f6 = f1 * f5;
        f7 = f0 * f5;
        f8 = f1 * f4;
        f9 = f0 * f4;
        bone_cosSin(rot[1], &f2, &f3);
        /* func_150A92A8 */
        f12 = f2 * f4;
        f13 = f2 * f5;
        f14 = f30 - f3;
        if (s7[0] != 0) {
            /* .L150A9338 */
            f10 = (f32)(s32)s7[0];
            f10 = f10 * f21;
            f12 = f12 * f10;
            f13 = f13 * f10;
            f14 = f14 * f10;
        }
        a0[0] = f12;
        a0[1] = f13;
        a0[2] = f14;
        /* .L150A92CC */
        f15 = f8 * f3;
        f15 = f15 - f7;
        f16 = f6 * f3;
        f16 = f16 + f9;
        f17 = f1 * f2;
        if (s7[1] != 0) {
            /* .L150A937C */
            f10 = (f32)(s32)s7[1];
            f10 = f10 * f21;
            f15 = f15 * f10;
            f16 = f16 * f10;
            f17 = f17 * f10;
        }
        a0[4] = f15;
        a0[5] = f16;
        a0[6] = f17;
        /* .L150A92F8 */
        f18 = f9 * f3;
        f18 = f18 + f6;
        f19 = f7 * f3;
        f19 = f19 - f8;
        f20 = f0 * f2;
        if (s7[2] != 0) {
            /* .L150A93C4 */
            f10 = (f32)(s32)s7[2];
            f10 = f10 * f21;
            f18 = f18 * f10;
            f19 = f19 * f10;
            f20 = f20 * f10;
        }
        a0[8] = f18;
        a0[9] = f19;
        a0[10] = f20;
        t0 += 16;
    } while (t0 != s5);
}

/* ------------------------------------------------------------------ game/Anim/BoneMtxEval: the hierarchy */
/* func_150A9400 (through func_150A96DC and .L150A9750): each bone's world matrix = its local matrix times its
 * parent's world matrix (the transform, moved by the root translation / 1024, for the first bone), in place; then the
 * bone's remap handler, if any. Moves the caller's cursor past the numParts matrices. */
static void bone_concat(MtxF transform, u8 *remap, s32 numParts, f32 f22, f32 f23, f32 f24) {
    u8 *v0 = remap, *s1 = v0;
    f32 *v1 = &transform[0][0];
    u8 *s5 = gAnimMtxCursor;
    u8 *s0 = D_80088548;
    f32 *s7;
    s32 s2, s3, s4, s6;
    f32 f0, f1, f2, f3, f4, f5, f6, f7, f8, f9, f10, f11, f12, f13, f14, f15, f16, f17, f18, f19, f20, f21;
    f32 f25, f26, f27, f28, f29, f30;

    f0 = v1[0];
    f1 = v1[1];
    f2 = v1[2];
    f3 = v1[4];
    f12 = bits_f(0x3A800000); /* 1/1024 */
    f4 = v1[5];
    f22 = f22 * f12;
    f5 = v1[6];
    f6 = v1[8];
    f23 = f23 * f12;
    f7 = v1[9];
    f8 = v1[10];
    f24 = f24 * f12;
    f9 = v1[12];
    f12 = f22 * f0;
    f10 = v1[13];
    f15 = f23 * f3;
    f11 = v1[14];
    f12 = f12 + f15;
    s6 = s0[1];
    f15 = f24 * f6;
    s2 = numParts;
    *gAnimMtxCursorPtr = s5 + (s2 << 6);
    s7 = (f32 *)(s5 + (s6 << 6));
    f13 = f22 * f1;
    f12 = f12 + f15;
    f15 = f23 * f4;
    f9 = f9 + f12;
    f13 = f13 + f15;
    f15 = f24 * f7;
    f21 = s7[0];
    f14 = f22 * f2;
    f13 = f13 + f15;
    f15 = f23 * f5;
    f14 = f14 + f15;
    f15 = f24 * f8;
    f10 = f10 + f13;
    f14 = f14 + f15;
    f11 = f11 + f14;
    for (;;) {
        /* func_150A956C: the product, written over the local matrix */
        f22 = s7[1];
        f24 = f21 * f0;
        f30 = s7[2];
        f26 = f21 * f1;
        f28 = s7[4];
        f25 = f22 * f3;
        f29 = s7[5];
        f27 = f22 * f4;
        f12 = f24 + f25;
        f24 = f30 * f6;
        f25 = f30 * f7;
        f12 = f12 + f24;
        f24 = f21 * f2;
        s7[0] = f12;
        f13 = f25 + f26;
        f25 = f22 * f5;
        f13 = f13 + f27;
        f14 = f24 + f25;
        f25 = f30 * f8;
        f14 = f14 + f25;
        s7[1] = f13;
        f24 = f28 * f0;
        f30 = s7[6];
        f26 = f28 * f1;
        f21 = s7[8];
        f25 = f29 * f3;
        f22 = s7[9];
        f27 = f29 * f4;
        f15 = f24 + f25;
        f24 = f30 * f6;
        s7[2] = f14;
        f25 = f30 * f7;
        f15 = f15 + f24;
        f24 = f28 * f2;
        s7[4] = f15;
        f16 = f25 + f26;
        f25 = f29 * f5;
        f16 = f16 + f27;
        f17 = f24 + f25;
        f25 = f30 * f8;
        f17 = f17 + f25;
        s7[5] = f16;
        f24 = f21 * f0;
        f30 = s7[10];
        f26 = f21 * f1;
        f28 = s7[12];
        f25 = f22 * f3;
        f29 = s7[13];
        f27 = f22 * f4;
        f18 = f24 + f25;
        f24 = f30 * f6;
        s7[6] = f17;
        f25 = f30 * f7;
        f18 = f18 + f24;
        f24 = f21 * f2;
        f19 = f25 + f26;
        f25 = f22 * f5;
        f19 = f19 + f27;
        s7[8] = f18;
        f20 = f24 + f25;
        f25 = f30 * f8;
        f20 = f20 + f25;
        s7[9] = f19;
        f24 = f28 * f0;
        f30 = s7[14];
        f26 = f28 * f1;
        f24 = f24 + f9;
        f25 = f29 * f3;
        f26 = f26 + f10;
        f27 = f29 * f4;
        f21 = f24 + f25;
        f22 = f26 + f27;
        f24 = f30 * f6;
        s7[10] = f20;
        f25 = f30 * f7;
        f21 = f21 + f24;
        f24 = f28 * f2;
        s7[12] = f21;
        f22 = f22 + f25;
        f24 = f24 + f11;
        f25 = f29 * f5;
        s7[13] = f22;
        f23 = f24 + f25;
        f25 = f30 * f8;
        f23 = f23 + f25;
        s7[14] = f23;
        s2 = s2 - 1;
        if (v0 != NULL) {
            s3 = *s1; /* the first bone takes remap[0], the others remap[their matrix] */
            if (s3 != 0) {
                /* .L150A9750: the handler, with every register saved around the call */
                if (s3 < 6 && sBoneHandlers[s3] != NULL) {
                    sBoneHandlers[s3]();
                }
            }
        }
        /* func_150A96DC */
        s6 = -1;
        if (s2 == 0) {
            break;
        }
        s0 += 16;
        /* func_150A94DC */
        s3 = s0[1];
        s7 = (f32 *)(s5 + (s3 << 6));
        s1 = v0 + s3;
        s4 = s0[0];
        if (s4 == s6) {
            /* .L150A9538: the parent is the matrix just made (never taken: $s6 is -1 here) */
            s6 = s3;
            f0 = f12;
            f1 = f13;
            f2 = f14;
            f3 = f15;
            f4 = f16;
            f5 = f17;
            f6 = f18;
            f7 = f19;
            f8 = f20;
            f9 = f21;
            f10 = f22;
            f21 = s7[0];
            f11 = f23;
        } else {
            f32 *p = (f32 *)(s5 + (s4 << 6));
            s6 = s3;
            f21 = s7[0];
            f0 = p[0];
            f1 = p[1];
            f2 = p[2];
            f3 = p[4];
            f4 = p[5];
            f5 = p[6];
            f6 = p[8];
            f7 = p[9];
            f8 = p[10];
            f9 = p[12];
            f10 = p[13];
            f11 = p[14];
        }
    }
}

/* ------------------------------------------------------------------ game/Anim/BoneMatrices/bonematrices.s */
/* anim_buildBoneMatrices: numParts float matrices at *cursor for anim's current frame (the transform alone when anim
 * is NULL); arg3 is the bone table, arg5 the command list, remap the per-matrix handler numbers (or NULL); scale << 12
 * is added to the root's y, which is in 1/1024 units. Leaves gAnimModAngle, D_80088554 and D_80088558 for the caller. */
void anim_buildBoneMatrices(void *cursor, MtxF transform, AnimInstance *anim, s32 arg3, s32 numParts, s16 *arg5, u8 *remap,
                            s32 scale) {
    u8 *top;
    s32 t3, t6;
    FrameOut d;
    f32 rootA[3], root[3];
    s16 *rotB, *scaleB;
    u8 *headerB;

    gAnimMtxCursorPtr = (u8 **)cursor;
    gAnimMtxCursor = *(u8 **)cursor;
    D_80088558 = 0;
    D_80088564 = 0;
    D_80088560 = 0;
    if (anim == NULL) {
        anim_copyRootMtx(gAnimMtxCursor, transform);
        return;
    }
    if (anim->unk3C <= 0) {
        D_80088564 = anim->header[0][7] & 0x10;
    }
    /* .L150A8220: the scratch areas, 12 bytes per channel each */
    t3 = anim->header[0][1] * 12;
    top = sScratch + SCRATCH_AREAS; /* the N64's sp - 0x100 */
    D_80088570 = (s16 *)(top - t3);
    D_80088574 = (s16 *)(top - t3 * 2);
    D_80088578 = (s16 *)(top - t3 * 3);
    D_80088568 = D_80088578;
    D_80088548 = (u8 *)arg3;
    d.rot = D_80088570;
    d.scale = D_80088574;
    bone_decodeFrame(&d, 0, anim->frameBuf[0], (u8)anim->nextFrameOffset[0], anim->header[0], anim, anim->frame[0],
                     arg5, scale);
    if (D_80088564 != 0) {
        /* blend with the next frame: decode it after this one, without interpolation */
        s32 s5;
        D_8008855C = D_80088554;
        rootA[0] = d.x;
        rootA[1] = d.y;
        rootA[2] = d.z;
        rotB = d.rot;
        scaleB = d.scale;
        headerB = anim->header[0];
        bone_decodeFrame(&d, 0, (u8 *)((u32)anim->frameBuf[0] + (u8)anim->nextFrameOffset[0]), 0, headerB, anim,
                         anim->frame[0], arg5, scale);
        t6 = D_80088580;
        if (D_80088558 != 0) {
            s5 = D_8008855C;
            if (D_80088560 == 0) {
                s32 t0;
                s5 = D_80088554;
                t0 = D_8008855C;
                s5 = s5 - t0;
                s5 = s5 * t6;
                s5 = s5 >> 10;
                s5 = s5 + t0;
            }
            /* .L150A83BC */
            D_80088554 = s5;
        }
    } else {
        /* .L150A83CC */
        if (anim->unk3C <= 0) {
            bone_plainLocal(anim, numParts);
            bone_concat(transform, remap, numParts, d.x, d.y, d.z);
            return;
        }
        /* blend with the previous animation (channel 1), by unk3C / 1024 */
        rootA[0] = d.x;
        rootA[1] = d.y;
        rootA[2] = d.z;
        rotB = d.rot;
        scaleB = d.scale;
        headerB = anim->header[1];
        bone_decodeFrame(&d, 4, anim->frameBuf[1], (u8)anim->nextFrameOffset[1], headerB, anim, anim->frame[1], arg5,
                         scale);
        t6 = anim->unk3C;
    }
    /* func_150A8414 */
    root[0] = d.x;
    root[1] = d.y;
    root[2] = d.z;
    bone_blendLocal(headerB, rotB, scaleB, t6, rootA, root, numParts);
    bone_concat(transform, remap, numParts, root[0], root[1], root[2]);
}
