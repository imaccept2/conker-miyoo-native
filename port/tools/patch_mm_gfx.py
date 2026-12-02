#!/usr/bin/env python3
"""Turn miyoo64's Majora's Mask front end (gfx_pc.c) into the Conker one.

usage: patch_mm_gfx.py <vanilla gfx_pc.c> <generated gfx_pc.c>

The renderer is used as it is; this only redirects the handful of places where it meets the game: the commands
whose encoding or meaning differs in Conker's microcode, the texture loads (N64 byte order, see
gfx2/conker_gfx.inc.c), and the render-target switches. Every edit must match exactly once, so a changed upstream
file fails loudly here instead of building something subtly wrong.
"""
import sys


def main():
    src_path, out_path = sys.argv[1], sys.argv[2]
    s = open(src_path, encoding="utf-8").read()

    def sub(old, new, count=1):
        nonlocal s
        found = s.count(old)
        if found != count:
            sys.exit("patch_mm_gfx: expected %d match(es), found %d, for:\n%s" % (count, found, old))
        s = s.replace(old, new)

    # --- the picture: 288 x 216 (the game's scissor), not 320 x 240
    sub("#define SCREEN_WIDTH 320", "#define SCREEN_WIDTH 288")
    sub("#define SCREEN_HEIGHT 240", "#define SCREEN_HEIGHT 216")

    # --- Conker nests model matrices deeper than Zelda
    sub("float modelview_matrix_stack[11][4][4]", "float modelview_matrix_stack[32][4][4]")
    sub("rsp.modelview_matrix_stack_size < 11", "rsp.modelview_matrix_stack_size < 32")

    # --- prototypes for the hooks used before conker_gfx.inc.c is included
    sub("static bool dropped_frame;\n",
        "static bool dropped_frame;\n\n"
        "/* Conker port (conker_gfx.inc.c) */\n"
        "static const uint8_t *ck_tex_view(const void *addr, uint32_t nbytes);\n"
        "static bool ck_tri_hook(uint8_t i1, uint8_t i2, uint8_t i3);\n"
        "static void ck_reset(void);\n"
        "static int ck_k5 = 255; /* G_SETCONVERT's K5 */\n"
        "#define CK_FMT(f, s) ((uint8_t) ((((rdp.other_mode_h >> G_MDSFT_TEXTLUT) & 3U) != 0 && (s) <= G_IM_SIZ_8b) ? G_IM_FMT_CI : (f)))\n")

    # --- nothing in RDRAM is read-only: every texture is hashed
    sub("    return (c >= _ftext && c < _fbss) || (c >= __assets_start && c < __assets_end);\n",
        "    return false; /* Conker: all texels live in RDRAM */\n")

    # --- texture loads read the N64-order shadow
    sub("    rdp.tlut_last = rdp.texture_to_load.addr;\n",
        "    rdp.tlut_last = ck_tex_view(rdp.texture_to_load.addr, ((high_index & 0x3FF) + 1) * 2);\n")
    sub("            rdp.tlut_bank[bank0 + i] = rdp.texture_to_load.addr + i * 32;\n",
        "            rdp.tlut_bank[bank0 + i] = rdp.tlut_last + i * 32;\n")
    sub("    rdp.loaded_texture[rdp.texture_to_load.tile_number].addr = rdp.texture_to_load.addr;\n",
        "    rdp.loaded_texture[rdp.texture_to_load.tile_number].addr = ck_tex_view(rdp.texture_to_load.addr, size_bytes);\n")
    sub("    rdp.loaded_texture[rdp.texture_to_load.tile_number].addr =\n"
        "        rdp.texture_to_load.addr + gfx_texture_image_offset(uls >> G_TEXTURE_IMAGE_FRAC, ult >> G_TEXTURE_IMAGE_FRAC);\n",
        "    {\n"
        "        const uint32_t first = gfx_texture_image_offset(uls >> G_TEXTURE_IMAGE_FRAC, ult >> G_TEXTURE_IMAGE_FRAC);\n"
        "        const uint32_t last = gfx_texture_image_offset(lrs >> G_TEXTURE_IMAGE_FRAC, lrt >> G_TEXTURE_IMAGE_FRAC);\n"
        "        rdp.loaded_texture[rdp.texture_to_load.tile_number].addr = rdp.texture_to_load.addr == NULL ? NULL :\n"
        "            ck_tex_view(rdp.texture_to_load.addr + first, (last >= first ? last - first : 0) + 4);\n"
        "    }\n")

    # --- Rare stores block-loaded textures with their odd rows already in TMEM's swapped layout and loads them
    # with dxt 0 (no per-row swap on the way in); the sampler's own odd-row swap puts them straight. Reading the
    # texels from memory, the importer has to do that swap (as miyoo64's Diddy Kong Racing renderer does).
    sub("        uint16_t tmem;\n        bool valid;\n    } loaded_texture[GFX_LT_SLOTS];\n",
        "        uint16_t tmem;\n        bool valid;\n"
        "        uint8_t interleaved; // G_LOADBLOCK with dxt 0: odd rows hold their 32-bit words swapped\n"
        "    } loaded_texture[GFX_LT_SLOTS];\n")
    sub("    rdp.loaded_texture[rdp.texture_to_load.tile_number].stride_bytes = 0;\n",
        "    rdp.loaded_texture[rdp.texture_to_load.tile_number].stride_bytes = 0;\n"
        "    rdp.loaded_texture[rdp.texture_to_load.tile_number].interleaved = dxt == 0 && lrs != 0;\n")
    sub("    rdp.loaded_texture[rdp.texture_to_load.tile_number].stride_bytes = gfx_texture_image_offset(0, 1);\n",
        "    rdp.loaded_texture[rdp.texture_to_load.tile_number].stride_bytes = gfx_texture_image_offset(0, 1);\n"
        "    rdp.loaded_texture[rdp.texture_to_load.tile_number].interleaved = 0; /* LoadTile swaps odd lines itself */\n")
    sub("#define TEXEL_ROW(y) (src + (y) * stride)\n",
        "static inline const uint8_t *ck_texel_row(const uint8_t *src, uint32_t stride, uint32_t y, uint8_t siz,\n"
        "                                          uint32_t width, uint8_t interleaved) {\n"
        "    static uint8_t sRow[4096];\n"
        "    const uint8_t *row = src + y * stride;\n"
        "    const uint32_t half = siz == G_IM_SIZ_32b ? 8u : 4u, group = 2u * half;\n"
        "    if (!interleaved || !(y & 1) || (stride & (group - 1u)) != 0) return row;\n"
        "    const uint32_t n = (tex_bytes_per_row(width, siz) + group - 1u) & ~(group - 1u);\n"
        "    if (n > sizeof(sRow) || n > stride) return row;\n"
        "    for (uint32_t i = 0; i < n; i++) sRow[i] = row[i ^ half];\n"
        "    return sRow;\n"
        "}\n"
        "#define TEXEL_ROW(y) ck_texel_row(src, stride, (y), siz, width, rdp.loaded_texture[gfx_tex_slot(tile)].interleaved)\n")

    # --- with the TLUT switched on in the other mode, the RDP sends every 4/8-bit texel through the palette
    # whatever format the tile names. Conker labels most of its palette textures "RGBA 8-bit".
    sub("    uint8_t fmt = rdp.texture_tile.fmt;\n    uint8_t siz = rdp.texture_tile.siz;\n",
        "    uint8_t siz = rdp.texture_tile.siz;\n    uint8_t fmt = CK_FMT(rdp.texture_tile.fmt, siz);\n", count=2)

    # --- the K5 constant (G_SETCONVERT) as a combiner multiplier: Conker's untextured material is
    # (SHADE - ENV) * K5 + PRIM in cycle 2, with K5 = 255
    sub("            case G_CCMUX_PRIM_LOD_FRAC: return rdp.prim_lod_frac;\n            default: return 0;\n",
        "            case G_CCMUX_PRIM_LOD_FRAC: return rdp.prim_lod_frac;\n"
        "            case G_CCMUX_K5: return ck_k5;\n            default: return 0;\n")
    sub("            case G_CCMUX_PRIM_LOD_FRAC: return VC_PLF;\n            default: return VC_ZERO;\n",
        "            case G_CCMUX_PRIM_LOD_FRAC: return VC_PLF;\n"
        "            case G_CCMUX_K5: return ck_k5 >= 128 ? VC_ONE : VC_ZERO;\n            default: return VC_ZERO;\n")
    sub("            case G_SETFOGCOLOR:\n",
        "            case 0xEC: /* G_SETCONVERT: K5 is the low 9 bits */\n"
        "                if (ck_k5 != (int) ((cmd->words.w1 & 0x1FF) > 255 ? 255 : (cmd->words.w1 & 0x1FF))) {\n"
        "                    ck_k5 = (int) ((cmd->words.w1 & 0x1FF) > 255 ? 255 : (cmd->words.w1 & 0x1FF));\n"
        "                    tri_state.valid = false;\n"
        "                }\n"
        "                break;\n"
        "            case G_SETFOGCOLOR:\n")

    # --- triangles: the shadow image and the render tile
    sub("static void gfx_sp_tri1(uint8_t vtx1_idx, uint8_t vtx2_idx, uint8_t vtx3_idx) {\n",
        "static void gfx_sp_tri1(uint8_t vtx1_idx, uint8_t vtx2_idx, uint8_t vtx3_idx) {\n"
        "    if (ck_tri_hook(vtx1_idx, vtx2_idx, vtx3_idx)) return;\n")

    # --- each task starts from the microcode's defaults
    sub("static void gfx_sp_reset() {\n", "static void gfx_sp_reset() {\n    ck_reset();\n")

    # --- the adapter itself, in front of the interpreter loop
    sub("static void gfx_run_dl(Gfx* cmd) {\n",
        "#include \"conker_gfx.inc.c\"\n\nstatic void gfx_run_dl(Gfx* cmd) {\n")

    # --- the interpreter loop
    sub("        switch (opcode) {\n            case G_NOOP:\n",
        "        switch (opcode) {\n"
        "            case 0x10 ... 0x1F: /* Conker: four triangles, 5-bit vertex numbers */\n"
        "                ck_tri4(cmd->words.w0, cmd->words.w1);\n"
        "                break;\n"
        "            case 0xDD: /* Conker reuses G_LOAD_UCODE to switch on its advanced lighting */\n"
        "                ck.advanced_lighting = true;\n"
        "                break;\n"
        "            case G_NOOP:\n")
    sub("        static long sTraceMax SAVESTATE_EXCLUDE = -1;",
        "        if (opcode == (uint8_t) G_SETCOMBINE && fiOrig == NULL && ck_combine_fix(cmd, fiCopy)) { fiOrig = cmd; cmd = fiCopy; }\n"
        "        static long sTraceMax SAVESTATE_EXCLUDE = -1;")
    sub("                if (port_ptr_ok(seg_addr(cmd->words.w1), 8)) gfx_sp_movemem(C0(0, 8), C0(8, 8) * 8, seg_addr(cmd->words.w1));\n",
        "                ck_movemem(cmd->words.w0, cmd->words.w1);\n")
    sub("                gfx_sp_moveword(C0(16, 8), C0(0, 16), cmd->words.w1);\n",
        "                ck_moveword(cmd->words.w0, cmd->words.w1);\n")
    sub("                gfx_sp_texture(C1(16, 16), C1(0, 16), C0(11, 3), C0(8, 3), C0(1, 7));\n",
        "                ck.sp_tile = (uint8_t) C0(8, 3);\n"
        "                gfx_sp_texture(C1(16, 16), C1(0, 16), C0(11, 3), C0(8, 3), C0(1, 7));\n")
    sub("                if (seg_ok(seg_addr(cmd->words.w1), C0(12, 8) * sizeof(Vtx)) == NULL) break;\n",
        "                ck_sp_vertex(C0(12, 8), C0(1, 7) - C0(12, 8), seg_ok(seg_addr(cmd->words.w1), C0(12, 8) * sizeof(Vtx)));\n"
        "                break;\n")
    sub("                gfx_dp_load_block(C1(24, 3), ", "                gfx_dp_load_block(CK_TILE(C1(24, 3)), ")
    sub("                gfx_dp_load_tile(C1(24, 3), ", "                gfx_dp_load_tile(CK_TILE(C1(24, 3)), ")
    sub("                gfx_dp_load_tlut(C1(24, 3), ", "                gfx_dp_load_tlut(CK_TILE(C1(24, 3)), ")
    sub("                gfx_dp_set_tile(C0(21, 3), C0(19, 2), C0(9, 9), C0(0, 9), C1(24, 3), C1(20, 4), C1(18, 2), C1(14, 4), C1(10, 4), C1(8, 2), C1(4, 4), C1(0, 4));\n",
        "                ck_set_tile(cmd->words.w0, cmd->words.w1);\n")
    sub("                gfx_dp_set_tile_size(C1(24, 3), C0(12, 12), C0(0, 12), C1(12, 12), C1(0, 12));\n",
        "                ck_set_tile_size(cmd->words.w0, cmd->words.w1);\n")
    sub("                gfx_dp_set_fill_color(cmd->words.w1);\n",
        "                ck.fill_raw = cmd->words.w1;\n"
        "                gfx_dp_set_fill_color(cmd->words.w1);\n")
    sub("                gfx_dp_texture_rectangle(ulx, uly, lrx, lry, tile, uls, ult, dsdx, dtdy, opcode == G_TEXRECTFLIP);\n",
        "                ck_texture_rectangle(ulx, uly, lrx, lry, tile, uls, ult, dsdx, dtdy, opcode == G_TEXRECTFLIP);\n")
    sub("                gfx_dp_fill_rectangle(C1(12, 12), C1(0, 12), C0(12, 12), C0(0, 12));\n",
        "                ck_fill_rectangle(C1(12, 12), C1(0, 12), C0(12, 12), C0(0, 12));\n")
    sub("                gfx_dp_set_scissor(C1(24, 2), C0(12, 12), C0(0, 12), C1(12, 12), C1(0, 12));\n",
        "                ck_set_scissor(C1(24, 2), C0(12, 12), C0(0, 12), C1(12, 12), C1(0, 12));\n")
    sub("                gfx_dp_set_color_image(C0(21, 3), C0(19, 2), C0(0, 11), seg_addr(cmd->words.w1));\n",
        "                ck_set_color_image(C0(21, 3), C0(19, 2), C0(0, 11), seg_addr(cmd->words.w1));\n")

    open(out_path, "w", encoding="utf-8").write(
        "/* GENERATED by tools/patch_mm_gfx.py from miyoo64's majoras-mask/hh/src/gfx/gfx_pc.c: edit that script. */\n" + s)


if __name__ == "__main__":
    main()
