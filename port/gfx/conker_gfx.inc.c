/* conker_gfx.inc.c -- Conker's Bad Fur Day on the miyoo64 renderer (native port).
 *
 * Included into the generated gfx_pc.c (port/tools/patch_mm_gfx.py puts the #include in front of gfx_run_dl), so
 * it sees that file's static state. Brought over from the earlier experiment (miyoo-port/port/gfx2), where the
 * game's memory was emulated; here the game is native code and its memory keeps the N64's addresses
 * (0x80000000..0x80800000, port/platform/host_main.c). Display lists and matrices are words with the N64's
 * values, vertices, viewports and lights are native structures, and textures are bytes in N64 order. Conker's
 * microcode is Rare's F3DEX2 variant ("CBFD"); this file handles what differs:
 *
 *   vertices    copied into the renderer's Vtx structures; Conker's own lighting and texture generation are
 *               computed here into the colours and texture coordinates, and the renderer loads them unlit;
 *   textures    read where they are (ck_tex_view): their bytes are already in the N64's order;
 *   commands    the microcode's own ones (four-triangle command, lights, normals, coordinate modifiers);
 *   targets     the game draws 288x216 pixels starting 2 pixels into a 292-wide image, clears depth by filling
 *               the depth image, and draws character shadows into a small 8-bit image it then uses as a texture.
 */
#include <sys/mman.h>

#define CK_RDRAM 0x80000000u
#define CK_RDRAM_SIZE 0x800000u
#define CK_X_OFF 8 /* the picture starts 2 pixels into the colour image (10.2 fixed point) */
#define N64B(p, k) (*(const uint8_t *)((uintptr_t)(p) + (k)))

enum { CK_TARGET_MAIN, CK_TARGET_DEPTH, CK_TARGET_AUX8, CK_TARGET_OTHER };

static struct {
    /* lighting */
    struct { float r, g, b, dir[3], pos[3], ca; } lights[13];
    float lookat[2][3];
    uint32_t light_count;
    float coord_mod[16];
    const uint8_t *normal_base;
    bool advanced_lighting;
    /* tile descriptors as the game set them: the renderer draws with its tile 0, the game may name another */
    uint32_t tile_w0[8], tile_w1[8], size_w0[8], size_w1[8];
    uint8_t tile_set, size_set, render_tile, sp_tile;
    /* render targets */
    int target;
    uint32_t aux_addr, aux_width;
    uint32_t fill_raw;       /* the fill colour word as the game gave it */
    uint32_t drawn_lo, drawn_hi; /* RDRAM offsets of the images this frame drew into (never trusted as unchanged) */
    int16_t vp[8];           /* the viewport as the game gave it */
    int32_t sc[4];           /* the scissor as the game gave it (10.2) */
    uint32_t screen[4];      /* colour images the game has shown (osViSwapBuffer) */
    int n_screen;
    /* the RDP's images in RAM (ck_ram_*, below) */
    uint32_t ci_siz;             /* the colour image's pixel size */
    uint32_t main_addr, main_width; /* the shown colour image the renderer's picture is drawn for */
    uint32_t z_width;            /* the depth image's width (the colour image's when it was the depth image) */
    bool main_dirty, z_dirty;    /* drawn into since last written into RAM */
    uint16_t z_clear;            /* the depth image's fill value, as the game filled it */
    int16_t z_vs, z_vt;          /* the viewport's z scale and offset at the last depth-writing triangle */
    unsigned long n_wb_main, n_wb_z, n_ram_px; /* rows written back, pixels drawn into RAM images */
    /* counters for the debug line */
    unsigned long n_vtx, n_lit, n_tri, n_aux_tri, n_tex_bytes, n_tile_switch;
} ck;

/* The runtime tells the renderer which images reach the screen (port/gfx/conker_port.c). */
void gfx_conker_note_screen(uint32_t addr) {
    addr = CK_RDRAM | (addr & (CK_RDRAM_SIZE - 1));
    for (int i = 0; i < ck.n_screen; i++) if (ck.screen[i] == addr) return;
    if (ck.n_screen < 4) ck.screen[ck.n_screen++] = addr;
}

/* ---------------------------------------------------------------- the RDP's images in RAM */
/* On the N64 the colour and depth images are RAM, and the game reads them back: textures loaded from the frame being
 * drawn or the last one shown (the tint, the frame echo, the pause blur), copies of depth rows into small images
 * (camera occlusion; the visibility probes, never queued), and the CPU's depth samples after each task (glows, lens
 * flares). This renderer draws the screen and its depth into its own 320x240 buffers, so they are written into RAM
 * here in the N64's format (RGBA5551 and the RDP's compressed depth, big-endian halfwords, 288x216 from column 2):
 *   - the rows a texture load reads, just before it (ck_ram_sync; the buffers stay the renderer's);
 *   - all of an image before a draw into RAM covers it (the pause blur draws a frame into the depth image);
 *   - all of both at the end of each task (gfx_conker_task_end: the game samples depth on the task's done message,
 *     and reads the frame it showed in the next task).
 * Only an image drawn into since it was last written goes back. Draws into other 16-bit images (the frame echo's
 * copy, the depth row copy, the pause blur's copy into the depth image) go straight into RAM: texture and fill
 * rectangles (ck_ram_texrect, ck_ram_fill). CONKER_RAM_IMAGES=0: none of this (as the reference runtime). */
#define CK_IMG_H SCREEN_HEIGHT /* the images' rows */
#define CK_VIEW_X 2            /* the picture's first column in the image */

/* CONKER_RAM_IMAGES: 1 (default) everything; 0 nothing; "colour" everything but the depth image (no depth written,
 * no copies from it): the game logic that reads depth (the camera's occlusion scan) then sees what the reference
 * runtime gives it, which the replays were recorded against. */
/* conker_port.c: a texture rectangle into an image other than the screen is done (the render thread's partial wait) */
void port_ram_drawn(void) __attribute__((weak));
static int ck_ram_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("CONKER_RAM_IMAGES");
        on = e == NULL ? 1 : e[0] == '0' ? 0 : e[0] == 'c' ? 2 : 1;
    }
    return on;
}
static bool ck_ram_depth_on(void) { return ck_ram_on() == 1; }
extern uint32_t *gfx_soft_settled_targets(uint16_t **zb, int *w, int *h);

/* N64 pixel -> renderer pixel: the pixel centre through the picture's scale (the 3D's and the 2D's mapping) */
static struct { int w, h; uint16_t bx[SCREEN_WIDTH], by[SCREEN_HEIGHT]; } ck_map;
static void ck_map_for(int w, int h) {
    if (ck_map.w == w && ck_map.h == h) return;
    ck_map.w = w; ck_map.h = h;
    for (int i = 0; i < SCREEN_WIDTH; i++) ck_map.bx[i] = (uint16_t) (((2 * i + 1) * w) / (2 * SCREEN_WIDTH));
    for (int i = 0; i < SCREEN_HEIGHT; i++) ck_map.by[i] = (uint16_t) (((2 * i + 1) * h) / (2 * SCREEN_HEIGHT));
}

/* The RDP's stored depth: the 18-bit depth (15.3) as a 3-bit exponent and an 11-bit mantissa, then 2 bits of dz (0
 * here); the game decodes it with gZDecodeTable (game/Camera/ZRowCopy/zrowcopy.c). */
static uint16_t ck_z_compress(uint32_t z) {
    static const uint32_t base[8] = { 0, 0x20000, 0x30000, 0x38000, 0x3C000, 0x3E000, 0x3F000, 0x3F800 };
    static const uint8_t shift[8] = { 6, 5, 4, 3, 2, 1, 0, 0 };
    if (z > 0x3FFFF) z = 0x3FFFF;
    int e = 7;
    while (e > 0 && z < base[e]) e--;
    uint32_t m = (z - base[e]) >> shift[e];
    if (m > 0x7FF) m = 0x7FF;
    return (uint16_t) ((e << 13) | (m << 2));
}
/* The renderer's depth (clamp(z/w * 0.5 + 0.5, 0, 1) * 65535 with the full range, else of z/w) -> the RDP's, in N64
 * byte order: the RSP's screen z is (z/w * vscale + vtrans) * 32 (as the game's view_projectPoint), the RDP keeps it
 * as 15.3. 65535 (nothing drawn there since the clear) is the game's own fill value. */
static uint16_t ck_zlut[65536];
static struct { int16_t vs, vt; uint16_t clear; bool full, ok; } ck_zlut_key;
static void ck_zlut_for(int16_t vs, int16_t vt, uint16_t clear) {
    const bool full = gfx_depth_full_range();
    if (ck_zlut_key.ok && ck_zlut_key.vs == vs && ck_zlut_key.vt == vt && ck_zlut_key.clear == clear && ck_zlut_key.full == full) return;
    ck_zlut_key.vs = vs; ck_zlut_key.vt = vt; ck_zlut_key.clear = clear; ck_zlut_key.full = full; ck_zlut_key.ok = true;
    for (uint32_t d = 0; d < 65535; d++) {
        const float z01 = (float) d / 65535.0f, zndc = full ? z01 * 2.0f - 1.0f : z01;
        const float z = (zndc * (float) vs + (float) vt) * 256.0f;
        ck_zlut[d] = __builtin_bswap16(ck_z_compress(z <= 0.0f ? 0u : z >= 262143.0f ? 0x3FFFFu : (uint32_t) z));
    }
    ck_zlut[65535] = __builtin_bswap16(clear);
}

uint64_t gCkRamUs; /* time spent writing images back (conker_port.c's report) */
static bool ck_ram_span_ok(uint32_t addr, uint32_t bytes) {
    return addr >= CK_RDRAM && addr < CK_RDRAM + CK_RDRAM_SIZE && bytes <= CK_RDRAM + CK_RDRAM_SIZE - addr;
}
/* The write-backs' rows on both cores (renderer speed): the second core (miyoo_worker) takes the lower half,
 * this thread the upper; each row is written by one core from what the renderer settled, so the same bytes. */
#if defined(MIYOO)
extern int miyoo_worker_ready(void);
extern void miyoo_worker_run(void (*fn)(void *), void *arg);
extern void miyoo_worker_wait(void);
#endif
typedef struct { const void *src; int w; uint32_t stride, y0, y1; uint16_t *base; } CkWbJob;
static void ck_wb_main_rows(const CkWbJob *j) {
    const uint32_t *const fb = (const uint32_t *) j->src;
    for (uint32_t y = j->y0; y < j->y1; y++) {
        const uint32_t *src = fb + (size_t) ck_map.by[y] * (size_t) j->w;
        uint16_t *dst = j->base + y * j->stride + CK_VIEW_X;
        for (int i = 0; i < SCREEN_WIDTH; i++) {
            const uint32_t p = src[ck_map.bx[i]];
            dst[i] = __builtin_bswap16((uint16_t) (((p >> 8) & 0xF800) | ((p >> 5) & 0x07C0) | ((p >> 2) & 0x003E) | 1));
        }
        /* The columns outside the picture (0, 1, 290, 291) take its edge pixels: the game never draws them, and the
         * pause blur (screen_blurImage) mixes column 1 into column 2 (left over heap bytes there, 0x0100 on the first
         * play's pause: a faint green line at the left). */
        for (int i = 1; i <= CK_VIEW_X; i++) dst[-i] = dst[0];
        for (uint32_t i = CK_VIEW_X + SCREEN_WIDTH; i < j->stride; i++) dst[i - CK_VIEW_X] = dst[SCREEN_WIDTH - 1];
    }
}
static void ck_wb_depth_rows(const CkWbJob *j) {
    const uint16_t *const zb = (const uint16_t *) j->src;
    for (uint32_t y = j->y0; y < j->y1; y++) {
        const uint16_t *src = zb + (size_t) ck_map.by[y] * (size_t) j->w;
        uint16_t *dst = j->base + y * j->stride + CK_VIEW_X;
        for (int i = 0; i < SCREEN_WIDTH; i++) dst[i] = ck_zlut[src[ck_map.bx[i]]];
    }
}
static void ck_wb_main_job(void *a) { ck_wb_main_rows((const CkWbJob *) a); }
static void ck_wb_depth_job(void *a) { ck_wb_depth_rows((const CkWbJob *) a); }
static void ck_wb_split(CkWbJob j, void (*rows)(const CkWbJob *), void (*job)(void *)) {
#if defined(MIYOO)
    if (j.y1 - j.y0 >= 32 && miyoo_worker_ready()) {
        miyoo_worker_wait(); /* (idle: the renderer drained its rows before settling) */
        CkWbJob lo = j;
        lo.y0 = j.y0 + (j.y1 - j.y0) / 2; j.y1 = lo.y0;
        miyoo_worker_run(job, &lo);
        rows(&j);
        miyoo_worker_wait();
        return;
    }
#endif
    (void) job;
    rows(&j);
}
/* Rows y0..y1-1 of the renderer's picture into the shown image in RAM. */
static void ck_wb_main(uint32_t y0, uint32_t y1) {
    const uint32_t stride = ck.main_width;
    if (y1 > CK_IMG_H) y1 = CK_IMG_H;
    if (y0 >= y1 || stride < CK_VIEW_X + SCREEN_WIDTH || !ck_ram_span_ok(ck.main_addr, stride * CK_IMG_H * 2)) return;
    gfx_flush();
    uint16_t *zb; int w, h;
    const uint32_t *fb = gfx_soft_settled_targets(&zb, &w, &h);
    if (fb == NULL) return;
    ck_map_for(w, h);
    const uint32_t t0 = port_time_us();
    ck_wb_split((CkWbJob) { fb, w, stride, y0, y1, (uint16_t *) (uintptr_t) ck.main_addr }, ck_wb_main_rows, ck_wb_main_job);
    ck.n_wb_main += y1 - y0;
    gCkRamUs += port_time_us() - t0;
}
/* Rows y0..y1-1 of the renderer's depth into the depth image in RAM. */
static void ck_wb_depth(uint32_t y0, uint32_t y1) {
    const uint32_t zaddr = (uint32_t) (uintptr_t) rdp.z_buf_address, stride = ck.z_width ? ck.z_width : ck.main_width;
    if (y1 > CK_IMG_H) y1 = CK_IMG_H;
    if (!ck_ram_depth_on() || y0 >= y1 || stride < CK_VIEW_X + SCREEN_WIDTH || !ck_ram_span_ok(zaddr, stride * CK_IMG_H * 2)) return;
    gfx_flush();
    uint16_t *zb; int w, h;
    if (gfx_soft_settled_targets(&zb, &w, &h) == NULL) return;
    ck_map_for(w, h);
    const uint32_t t0 = port_time_us();
    ck_zlut_for(ck.z_vs, ck.z_vt, ck.z_clear);
    ck_wb_split((CkWbJob) { zb, w, stride, y0, y1, (uint16_t *) (uintptr_t) zaddr }, ck_wb_depth_rows, ck_wb_depth_job);
    ck.n_wb_z += y1 - y0;
    gCkRamUs += port_time_us() - t0;
}
/* [a, a + n) against an image of `stride` pixels at `base`: the rows it touches, false if none */
static bool ck_rows_of(uint32_t a, uint32_t n, uint32_t base, uint32_t stride, uint32_t *y0, uint32_t *y1) {
    const uint32_t row = stride * 2, end = base + row * CK_IMG_H;
    if (stride == 0 || n == 0 || a >= end || a + n <= base) return false;
    const uint32_t lo = a > base ? a - base : 0, hi = (a + n < end ? a + n : end) - base;
    *y0 = lo / row; *y1 = (hi + row - 1) / row;
    return true;
}
static uint32_t ck_z_stride(void) { return ck.z_width ? ck.z_width : ck.main_width; }
/* Before the RDP reads [a, a + n) (a texture load): what the renderer drew there since it was last written. */
static void ck_ram_sync(uint32_t a, uint32_t n) {
    uint32_t y0, y1;
    a = CK_RDRAM | (a & (CK_RDRAM_SIZE - 1));
    if (ck.main_dirty && ck_rows_of(a, n, ck.main_addr, ck.main_width, &y0, &y1)) ck_wb_main(y0, y1);
    if (ck.z_dirty && rdp.z_buf_address != NULL && ck_rows_of(a, n, (uint32_t) (uintptr_t) rdp.z_buf_address, ck_z_stride(), &y0, &y1))
        ck_wb_depth(y0, y1);
}
/* Before a draw into RAM at the colour image: an image of the renderer's there is written first, all of it, and
 * from then on RAM holds it (the pause blur draws over the depth image). */
static void ck_ram_claim(void) {
    uint32_t y0, y1;
    const uint32_t a = ck.aux_addr, n = ck.aux_width * 2 * CK_IMG_H;
    if (ck.main_dirty && ck_rows_of(a, n, ck.main_addr, ck.main_width, &y0, &y1)) { ck_wb_main(0, CK_IMG_H); ck.main_dirty = false; }
    if (ck.z_dirty && rdp.z_buf_address != NULL && ck_rows_of(a, n, (uint32_t) (uintptr_t) rdp.z_buf_address, ck_z_stride(), &y0, &y1)) {
        ck_wb_depth(0, CK_IMG_H);
        ck.z_dirty = false;
    }
}
/* The end of a task (conker_port.c, after the frame is finished): everything drawn goes into RAM. */
void gfx_conker_task_end(void) {
    if (!ck_ram_on()) return;
    if (ck.main_dirty) ck_wb_main(0, CK_IMG_H);
    if (ck.z_dirty) ck_wb_depth(0, CK_IMG_H);
    ck.main_dirty = ck.z_dirty = false;
    if (gfx_debug_frame || getenv("CONKER_GFX_STATS") != NULL)
        port_log_always("conker gfx: RAM images: %lu picture rows, %lu depth rows written back, %lu pixels drawn into RAM\n",
                        ck.n_wb_main, ck.n_wb_z, ck.n_ram_px);
    ck.n_wb_main = ck.n_wb_z = ck.n_ram_px = 0;
}

static void ck_render_tile(uint8_t t);
/* A texture rectangle into a 16-bit image in RAM: copy mode, or one cycle with the texel as it is (the game's copies
 * use G_CC_DECALRGBA, no blending), point sampled, clamped to the tile; under an alpha compare, texels with a clear
 * alpha bit are skipped. The texels are read where the load found them (TMEM is not kept). */
static void ck_ram_texrect(int32_t ulx, int32_t uly, int32_t lrx, int32_t lry, uint8_t tile, int16_t uls, int16_t ult,
                           int16_t dsdx, int16_t dtdy, bool flip) {
    const uint32_t width = ck.aux_width, base = ck.aux_addr;
    if (ck.ci_siz != G_IM_SIZ_16b || width == 0 || width > 1024) return;
    ck_render_tile(tile);
    const int slot = gfx_tex_slot(0);
    const uint8_t *src = rdp.loaded_texture[slot].addr;
    if (src == NULL || (uintptr_t) src < PORT_REAL_PTR_MIN || rdp.texture_tile.siz != G_IM_SIZ_16b) return;
    uint32_t zy0, zy1;
    if (!ck_ram_depth_on() && rdp.z_buf_address != NULL &&
        ck_rows_of((uint32_t) (uintptr_t) src, 2, (uint32_t) (uintptr_t) rdp.z_buf_address, ck_z_stride(), &zy0, &zy1))
        return; /* "colour": copies of the depth image are dropped, as the reference runtime drops them */
    uint32_t stride = rdp.loaded_texture[slot].stride_bytes;
    if (stride == 0) stride = rdp.texture_tile.line_size_bytes;
    const bool interleaved = rdp.loaded_texture[slot].interleaved != 0;
    const uint32_t cyc = (rdp.other_mode_h >> G_MDSFT_CYCLETYPE) & 3;
    if (cyc > 2) return; /* fill mode draws no texture */
    const bool copy = cyc == 2, acmp = (rdp.other_mode_l & 3) != 0;
    int x0 = ulx >> 2, y0 = uly >> 2;
    int x1 = copy ? (lrx >> 2) + 1 : (lrx + 3) >> 2, y1 = copy ? (lry >> 2) + 1 : (lry + 3) >> 2; /* copy: inclusive */
    const int ox = x0, oy = y0;
    if (x0 < ck.sc[0] >> 2) x0 = ck.sc[0] >> 2;
    if (y0 < ck.sc[1] >> 2) y0 = ck.sc[1] >> 2;
    if (x1 > ck.sc[2] >> 2) x1 = ck.sc[2] >> 2;
    if (y1 > ck.sc[3] >> 2) y1 = ck.sc[3] >> 2;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (int) width) x1 = (int) width;
    if (x1 <= x0 || y1 <= y0 || !ck_ram_span_ok(base + ((uint32_t) y0 * width + (uint32_t) x0) * 2, ((uint32_t) (y1 - y0) * width) * 2)) return;
    const int32_t step_s = copy ? dsdx / 4 : dsdx, step_t = dtdy; /* texels / 1024 a pixel */
    const int tw = ((rdp.texture_tile.lrs - rdp.texture_tile.uls) >> 2) + 1, th = ((rdp.texture_tile.lrt - rdp.texture_tile.ult) >> 2) + 1;
    const int ts0 = rdp.texture_tile.uls >> 2, tt0 = rdp.texture_tile.ult >> 2;
    for (int y = y0; y < y1; y++) {
        uint8_t *d = (uint8_t *) (uintptr_t) (base + ((uint32_t) y * width) * 2);
        for (int x = x0; x < x1; x++) {
            const int32_t s = ((int32_t) uls << 5) + (flip ? (y - oy) : (x - ox)) * step_s;
            const int32_t t = ((int32_t) ult << 5) + (flip ? (x - ox) : (y - oy)) * step_t;
            int si = (s >> 10) - ts0, ti = (t >> 10) - tt0;
            si = si < 0 ? 0 : si >= tw ? tw - 1 : si;
            ti = ti < 0 ? 0 : ti >= th ? th - 1 : ti;
            uint32_t off = (uint32_t) ti * stride + (uint32_t) si * 2;
            if (interleaved && (ti & 1)) off ^= 4;
            const uint8_t *tx = src + off;
            if ((uintptr_t) tx + 2 > CK_RDRAM + CK_RDRAM_SIZE) continue;
            if (acmp && !(tx[1] & 1)) continue;
            d[x * 2] = tx[0]; d[x * 2 + 1] = tx[1];
        }
    }
    ck.n_ram_px += (unsigned long) (x1 - x0) * (unsigned long) (y1 - y0);
}
/* A fill rectangle into a 16-bit image in RAM (fill mode: both edges inclusive, the fill word's halves in turn). */
static void ck_ram_fill(int32_t ulx, int32_t uly, int32_t lrx, int32_t lry) {
    const uint32_t width = ck.aux_width, base = ck.aux_addr;
    if (ck.ci_siz != G_IM_SIZ_16b || width == 0 || width > 1024 || ((rdp.other_mode_h >> G_MDSFT_CYCLETYPE) & 3) != 3) return;
    int x0 = ulx >> 2, y0 = uly >> 2, x1 = (lrx >> 2) + 1, y1 = (lry >> 2) + 1;
    if (x0 < ck.sc[0] >> 2) x0 = ck.sc[0] >> 2;
    if (y0 < ck.sc[1] >> 2) y0 = ck.sc[1] >> 2;
    if (x1 > ck.sc[2] >> 2) x1 = ck.sc[2] >> 2;
    if (y1 > ck.sc[3] >> 2) y1 = ck.sc[3] >> 2;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (int) width) x1 = (int) width;
    if (x1 <= x0 || y1 <= y0 || !ck_ram_span_ok(base + ((uint32_t) y0 * width + (uint32_t) x0) * 2, ((uint32_t) (y1 - y0) * width) * 2)) return;
    for (int y = y0; y < y1; y++) {
        uint8_t *d = (uint8_t *) (uintptr_t) (base + ((uint32_t) y * width) * 2);
        for (int x = x0; x < x1; x++) {
            const uint16_t v = (uint16_t) ((x & 1) ? ck.fill_raw : ck.fill_raw >> 16);
            d[x * 2] = (uint8_t) (v >> 8); d[x * 2 + 1] = (uint8_t) v;
        }
    }
    ck.n_ram_px += (unsigned long) (x1 - x0) * (unsigned long) (y1 - y0);
}

/* A texture load: the texels are read where they are (the game's memory holds them in N64 byte order), after what
 * the renderer drew there has been written into RAM. */
static const uint8_t *ck_tex_view(const void *addr, uint32_t nbytes) {
    ck.n_tex_bytes += nbytes;
    if ((ck.main_dirty || ck.z_dirty) && addr != NULL && ck_ram_on()) ck_ram_sync((uint32_t) (uintptr_t) addr, nbytes);
    return (const uint8_t *) addr;
}

/* ---------------------------------------------------------------- tiles */
#define CK_TILE(t) ((uint8_t) (((t) - ck.render_tile) & 7))

static void ck_apply_tile(int t) {
    const uint32_t w0 = ck.tile_w0[t], w1 = ck.tile_w1[t];
#define T0(pos, width) ((w0 >> (pos)) & ((1U << (width)) - 1))
#define T1(pos, width) ((w1 >> (pos)) & ((1U << (width)) - 1))
    gfx_dp_set_tile(T0(21, 3), T0(19, 2), T0(9, 9), T0(0, 9), CK_TILE(t), T1(20, 4), T1(18, 2), T1(14, 4), T1(10, 4),
                    T1(8, 2), T1(4, 4), T1(0, 4));
}
static void ck_apply_tile_size(int t) {
    const uint32_t w0 = ck.size_w0[t], w1 = ck.size_w1[t];
    gfx_dp_set_tile_size(CK_TILE(t), T0(12, 12), T0(0, 12), T1(12, 12), T1(0, 12));
#undef T0
#undef T1
}
static void ck_set_tile(uint32_t w0, uint32_t w1) {
    const int t = (w1 >> 24) & 7;
    ck.tile_w0[t] = w0; ck.tile_w1[t] = w1; ck.tile_set |= 1u << t;
    ck_apply_tile(t);
}
static void ck_set_tile_size(uint32_t w0, uint32_t w1) {
    const int t = (w1 >> 24) & 7;
    ck.size_w0[t] = w0; ck.size_w1[t] = w1; ck.size_set |= 1u << t;
    ck_apply_tile_size(t);
}
/* The tile the next draw reads as TEXEL0 (the one after it is TEXEL1): the renderer's tile 0. */
static void ck_render_tile(uint8_t t) {
    t &= 7;
    if (t == ck.render_tile) return;
    gfx_flush();
    ck.render_tile = t;
    ck.n_tile_switch++;
    for (int i = 0; i < 8; i++) {
        if (ck.tile_set & (1u << i)) ck_apply_tile(i);
        if (ck.size_set & (1u << i)) ck_apply_tile_size(i);
    }
    rdp.textures_changed[0] = rdp.textures_changed[1] = true;
    tri_state.valid = false;
}

/* ---------------------------------------------------------------- vertices and lighting */
static inline float ck_clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

/* A direction into model space: the modelview's rotation transposed, then normalised. */
static void ck_to_model(float out[3], const float dir[3]) {
    const float (*m)[4] = rsp.modelview_matrix_stack[rsp.modelview_matrix_stack_size - 1];
    for (int j = 0; j < 3; j++) out[j] = m[j][0] * dir[0] + m[j][1] * dir[1] + m[j][2] * dir[2];
    const float len = sqrtf(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
    if (len > 0.0f) { out[0] /= len; out[1] /= len; out[2] /= len; } else { out[0] = out[1] = out[2] = 0.0f; }
}

/* Conker's vertices on both cores (the pipelined renderer): ck_sp_vertex sets up (the light directions into
 * model space, the point lights' arrays, gfx_sp_vertex_v2's set-up), then each vertex is lit (ck_light_range: the old
 * loop's text for one vertex) and transformed (v2_range) by whichever core takes it (miyoo_worker_share). A vertex
 * reads its own input and the fixed set-up and writes only its own tmp entry and LoadedVertex: no bit depends on the
 * core. */
typedef struct {
    Vtx *tmp;
    size_t dest;
    uint32_t gm;
    bool lighting, texgen, adv, pos_nd, v2on;
    int num_lights, npl;
    float light_dirs[12][3], lookat_x[3], lookat_y[3];
    const float *mod;
    const float (*mp)[4];
    float plx[12], ply[12], plz[12], pdx[12], pdy[12], pdz[12];
    VtxV2 v2;
} CkVtx;
#define CK_LIT_CHUNK 4 /* lit vertices a take */

static void ck_light_range(const CkVtx *c, size_t i0, size_t i1) {
    Vtx *const tmp = c->tmp;
    const size_t dest = c->dest;
    const uint32_t gm = c->gm;
    const bool texgen = c->texgen, adv = c->adv;
    const int num_lights = c->num_lights;
    const float (*const light_dirs)[3] = c->light_dirs, *const lookat_x = c->lookat_x, *const lookat_y = c->lookat_y;
    const float *const mod = c->mod;
    const float (*const mp)[4] = c->mp;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    const int npl = c->npl;
    const bool pos_nd = c->pos_nd;
    const float *const plx = c->plx, *const ply = c->ply, *const plz = c->plz, *const pdx = c->pdx, *const pdy = c->pdy,
                *const pdz = c->pdz;
#endif
    for (size_t i = i0; i < i1; i++) {
        Vtx_t *v = &tmp[i].v;
        float normal[3] = { 0.0f, 0.0f, 0.0f };
        if (adv) {
            normal[0] = (int8_t) N64B(ck.normal_base, (dest + i) * 2 + 0) / 127.0f;
            normal[1] = (int8_t) N64B(ck.normal_base, (dest + i) * 2 + 1) / 127.0f;
            normal[2] = (int8_t) (v->flag & 0xFF) / 127.0f;
        }
        if (texgen) {
            float tn[3] = { normal[0], normal[1], normal[2] };
            if (!ck.advanced_lighting) {
                tn[0] = (int8_t) v->cn[0] / 127.0f; tn[1] = (int8_t) v->cn[1] / 127.0f; tn[2] = (int8_t) v->cn[2] / 127.0f;
            }
            float s = ck_clampf(tn[0] * lookat_x[0] + tn[1] * lookat_x[1] + tn[2] * lookat_x[2], -1.0f, 1.0f);
            float t = ck_clampf(tn[0] * lookat_y[0] + tn[1] * lookat_y[1] + tn[2] * lookat_y[2], -1.0f, 1.0f);
            if (gm & G_TEXTURE_GEN_LINEAR) { s = acosf(-s) * 325.94932f; t = acosf(-t) * 325.94932f; }
            else { s = (s + 1.0f) * 512.0f; t = (t + 1.0f) * 512.0f; }
            v->tc[0] = (short) ck_clampf(s * 32.0f, -32768.0f, 32767.0f);
            v->tc[1] = (short) ck_clampf(t * 32.0f, -32768.0f, 32767.0f);
        }
        if ((int16_t) v->flag >= 0) {
            float r = ck.lights[num_lights].r, g = ck.lights[num_lights].g, b = ck.lights[num_lights].b;
            int l = num_lights - 1;
            if (ck.advanced_lighting && l >= 0) {
                float in = normal[0] * light_dirs[l][0] + normal[1] * light_dirs[l][1] + normal[2] * light_dirs[l][2];
                if (in > 1.0f) in = 1.0f;
                if (in > 0.0f) { r += ck.lights[l].r * in; g += ck.lights[l].g * in; b += ck.lights[l].b * in; }
            }
            if (num_lights >= 2) {
                const float ox = v->ob[0], oy = v->ob[1], oz = v->ob[2];
                const float x = ox * mp[0][0] + oy * mp[1][0] + oz * mp[2][0] + mp[3][0];
                const float y = ox * mp[0][1] + oy * mp[1][1] + oz * mp[2][1] + mp[3][1];
                const float z = ox * mp[0][2] + oy * mp[1][2] + oz * mp[2][2] + mp[3][2];
                const float px = (x + mod[8]) * mod[12], py = (y + mod[9]) * mod[13], pz = (z + mod[10]) * mod[14];
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
                float lenv[12], ndv[12];
                const float32x4_t vpx = vdupq_n_f32(px), vpy = vdupq_n_f32(py), vpz = vdupq_n_f32(pz);
                for (int k = 0; k < npl; k += 4) {
                    const float32x4_t vx = vsubq_f32(vpx, vld1q_f32(plx + k)), vy = vsubq_f32(vpy, vld1q_f32(ply + k)),
                                      vz = vsubq_f32(vpz, vld1q_f32(plz + k));
                    float32x4_t d2 = vmulq_f32(vx, vx);
                    d2 = vmlaq_f32(d2, vy, vy);
                    d2 = vmlaq_f32(d2, vz, vz);
                    vst1q_f32(lenv + k, vmulq_n_f32(vmulq_n_f32(d2, 2.0f), 1.0f / 65536.0f));
                    if (pos_nd) {
                        float32x4_t nd = vmulq_n_f32(vld1q_f32(pdx + k), normal[0]);
                        nd = vmlaq_n_f32(nd, vld1q_f32(pdy + k), normal[1]);
                        nd = vmlaq_n_f32(nd, vld1q_f32(pdz + k), normal[2]);
                        vst1q_f32(ndv + k, nd);
                    }
                }
                for (int k = 0; k < npl; k++) {
                    l = num_lights - 2 - k;
                    const float len = lenv[k];
                    const float ca = ck.lights[l].ca;
                    float in = len > 0.0f ? ((ca >= len && ca <= 3.40282347e38f) ? 1.0f : (ca / len > 1.0f ? 1.0f : ca / len)) : 1.0f;
                    if (pos_nd) { const float nd = ndv[k]; in *= nd > 1.0f ? 1.0f : nd; }
                    if (in > 0.0f) { r += ck.lights[l].r * in; g += ck.lights[l].g * in; b += ck.lights[l].b * in; }
                }
#else
                for (l = num_lights - 2; l >= 0; l--) {
                    const float vx = px - ck.lights[l].pos[0], vy = py - ck.lights[l].pos[1], vz = pz - ck.lights[l].pos[2];
                    const float len = 2.0f * (vx * vx + vy * vy + vz * vz) / 65536.0f;
                    /* ca / len clamped to 1. When ca >= len (ca finite), the quotient rounds to 1.0 or above and
                     * clamps to 1.0: the division is skipped, the same value (renderer speed). */
                    const float ca = ck.lights[l].ca;
                    float in = len > 0.0f ? ((ca >= len && ca <= 3.40282347e38f) ? 1.0f : (ca / len > 1.0f ? 1.0f : ca / len)) : 1.0f;
                    if (ck.advanced_lighting && (gm & G_LIGHTING_POSITIONAL)) {
                        const float nd = normal[0] * light_dirs[l][0] + normal[1] * light_dirs[l][1] + normal[2] * light_dirs[l][2];
                        in *= nd > 1.0f ? 1.0f : nd;
                    }
                    if (in > 0.0f) { r += ck.lights[l].r * in; g += ck.lights[l].g * in; b += ck.lights[l].b * in; }
                }
#endif
            }
            v->cn[0] = (uint8_t) ((r > 1.0f ? 1.0f : r) * v->cn[0]);
            v->cn[1] = (uint8_t) ((g > 1.0f ? 1.0f : g) * v->cn[1]);
            v->cn[2] = (uint8_t) ((b > 1.0f ? 1.0f : b) * v->cn[2]);
        }
    }
}

static void ck_vtx_job(void *ctx, int a, int b) {
    const CkVtx *c = (const CkVtx *) ctx;
    if (c->lighting) ck_light_range(c, (size_t) a, (size_t) b);
    if (c->v2on) v2_range(&c->v2, (size_t) a, (size_t) b);
}

static void ck_sp_vertex(size_t n, size_t dest, const void *src) {
    static Vtx tmp[MAX_VERTICES] __attribute__((aligned(16)));
    if (src == NULL || dest >= MAX_VERTICES || n == 0) return;
    if (n > MAX_VERTICES - dest) n = MAX_VERTICES - dest;
    const uint32_t gm = rsp.geometry_mode;
    const bool lighting = (gm & G_LIGHTING) != 0;
    const bool texgen = lighting && (gm & G_TEXTURE_GEN) != 0;
    ck.n_vtx += n;
    memcpy(tmp, src, n * sizeof(Vtx)); /* native structures: the game builds them, converters convert the ROM's */
    CkVtx c;
    c.tmp = tmp; c.dest = dest; c.gm = gm; c.lighting = lighting; c.texgen = texgen;

    if (lighting) {
        /* Conker's lighting: ambient, one directional light (advanced mode only), then point lights that fall off
         * with distance; the sum scales the vertex colour. Normals sit in their own array (two bytes a vertex,
         * the third in the vertex's flag). */
        const int num_lights = (int) (ck.light_count > 12 ? 12 : ck.light_count);
        float (*const light_dirs)[3] = c.light_dirs, *const lookat_x = c.lookat_x, *const lookat_y = c.lookat_y;
        c.num_lights = num_lights;
        for (int l = 0; l < num_lights; l++) ck_to_model(light_dirs[l], ck.lights[l].dir);
        if (texgen) { ck_to_model(lookat_x, ck.lookat[0]); ck_to_model(lookat_y, ck.lookat[1]); }
        c.mod = ck.coord_mod;
        c.mp = rsp.MP_matrix;
        c.adv = ck.advanced_lighting && ck.normal_base != NULL;
        ck.n_lit += n;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
        /* The point lights' distances and direction terms four lights at a time (renderer speed): the lights
         * in the loop's order (num_lights - 2 down to 0), each lane the scalar text's operations in its order
         * ((vx * vx + vy * vy) + vz * vz, then * 2 and / 65536 as * 2^-16, exact; the direction dot the same way),
         * NEON's multiply-accumulate rounds the product before the sum (not fused) and flushes denormals as the VFP
         * does here (FZ); NaN payloads (NEON's default NaN) reach no result: every NaN fails the compares below. The
         * divisions, clamps and the colour sums stay scalar, in the loop's order. */
        const int npl = num_lights >= 2 ? num_lights - 1 : 0;
        c.npl = npl;
        c.pos_nd = ck.advanced_lighting && (gm & G_LIGHTING_POSITIONAL);
        float *const plx = c.plx, *const ply = c.ply, *const plz = c.plz, *const pdx = c.pdx, *const pdy = c.pdy, *const pdz = c.pdz;
        for (int k = 0; k < 12; k++) {
            const int l = num_lights - 2 - k;
            const bool on = k < npl;
            plx[k] = on ? ck.lights[l].pos[0] : 0.0f; ply[k] = on ? ck.lights[l].pos[1] : 0.0f; plz[k] = on ? ck.lights[l].pos[2] : 0.0f;
            pdx[k] = on ? light_dirs[l][0] : 0.0f; pdy[k] = on ? light_dirs[l][1] : 0.0f; pdz[k] = on ? light_dirs[l][2] : 0.0f;
        }
#endif
    }

    /* the renderer loads them as plain coloured vertices; each vertex lit and transformed on either core */
    rsp.geometry_mode = gm & ~(uint32_t) (G_LIGHTING | G_TEXTURE_GEN | G_TEXTURE_GEN_LINEAR);
    const bool fast = gfx_vtxfast_on();
    size_t n2 = n;
    c.v2on = fast && v2_setup(&c.v2, &n2, dest, tmp); /* (n2 == n: n is already clamped the same way) */
#if defined(MIYOO)
    if (!(c.v2on && c.v2.dbg)) miyoo_worker_share(ck_vtx_job, &c, (int) n, lighting ? CK_LIT_CHUNK : V2_CHUNK);
    else
#endif
        ck_vtx_job(&c, 0, (int) n);
    if (!fast) gfx_sp_vertex(n, dest, tmp);
    rsp.geometry_mode = gm;
}

static void ck_tri4(uint32_t w0, uint32_t w1) {
#define F(w, shift, bits) (((w) >> (shift)) & ((1U << (bits)) - 1))
    const uint8_t v[12] = { F(w0, 23, 5), F(w0, 18, 5), (uint8_t) ((F(w0, 15, 3) << 2) | F(w1, 30, 2)),
                            F(w0, 10, 5), F(w0, 5, 5), F(w0, 0, 5),
                            F(w1, 25, 5), F(w1, 20, 5), F(w1, 15, 5),
                            F(w1, 10, 5), F(w1, 5, 5), F(w1, 0, 5) };
#undef F
    for (int t = 0; t < 4; t++) {
        const uint8_t a = v[t * 3], b = v[t * 3 + 1], c = v[t * 3 + 2];
        if (a != b && b != c && a != c) gfx_sp_tri1(a, b, c); /* unused slots repeat an index */
    }
}

/* ---------------------------------------------------------------- combiner */
/* Conker's textured surfaces are mip-mapped: cycle 1 blends TEXEL0 (the level in use) towards TEXEL1 (the next,
 * smaller one) by the LOD fraction. This renderer draws from the largest level only, as the console does up close:
 * the fraction is 0 and (A - B) * LOD + D is D. Returns true with the rewritten command in out. */
static bool ck_combine_fix(const Gfx *cmd, Gfx *out) {
    uint32_t w0 = cmd->words.w0, w1 = cmd->words.w1;
    bool changed = false;
    if (((w0 >> 15) & 31) == G_CCMUX_LOD_FRACTION) {          /* cycle 1 rgb: a b c -> 0 */
        w0 = (w0 & ~((15u << 20) | (31u << 15))) | (15u << 20) | (31u << 15);
        w1 = (w1 & ~(15u << 28)) | (15u << 28);
        changed = true;
    }
    if (((w0 >> 9) & 7) == G_ACMUX_LOD_FRACTION) {            /* cycle 1 alpha */
        w0 = (w0 & ~((7u << 12) | (7u << 9))) | (7u << 12) | (7u << 9);
        w1 = (w1 & ~(7u << 12)) | (7u << 12);
        changed = true;
    }
    if ((w0 & 31) == G_CCMUX_LOD_FRACTION) {                   /* cycle 2 rgb */
        w0 = (w0 & ~((15u << 5) | 31u)) | (15u << 5) | 31u;
        w1 = (w1 & ~(15u << 24)) | (15u << 24);
        changed = true;
    }
    if (((w1 >> 18) & 7) == G_ACMUX_LOD_FRACTION) {           /* cycle 2 alpha */
        w1 = (w1 & ~((7u << 21) | (7u << 18) | (7u << 3))) | (7u << 21) | (7u << 18) | (7u << 3);
        changed = true;
    }
    if (!changed) return false;
    out->words.w0 = w0; out->words.w1 = w1;
    return true;
}

/* ---------------------------------------------------------------- move word / move mem */
static void ck_apply_viewport(void) {
    Vp_t vp;
    for (int i = 0; i < 4; i++) { vp.vscale[i] = ck.vp[i]; vp.vtrans[i] = ck.vp[4 + i]; }
    vp.vtrans[0] -= CK_X_OFF;
    gfx_calc_and_set_viewport(&vp);
}

static void ck_movemem(uint32_t w0, uint32_t w1) {
    const uint32_t index = w0 & 0xFF, offset = (w0 >> 5) & 0x3FFF;
    const void *data = seg_addr(w1);
    if (data == NULL || (uintptr_t) data < PORT_REAL_PTR_MIN) return;
    switch (index) {
        case G_MV_VIEWPORT:
            for (int i = 0; i < 8; i++) ck.vp[i] = ((const int16_t *) data)[i];
            if (ck.target == CK_TARGET_MAIN || ck.target == CK_TARGET_DEPTH) ck_apply_viewport();
            break;
        case G_MV_LIGHT: {
            uint32_t n = offset / 48;
            float dx = (int8_t) N64B(data, 8), dy = (int8_t) N64B(data, 9), dz = (int8_t) N64B(data, 10);
            const float len = sqrtf(dx * dx + dy * dy + dz * dz);
            if (len > 0.0f) { dx /= len; dy /= len; dz /= len; }
            if (n < 2) {
                ck.lookat[n][0] = dx; ck.lookat[n][1] = dy; ck.lookat[n][2] = dz;
            } else if (n - 2 < 13) {
                n -= 2;
                ck.lights[n].r = N64B(data, 0) / 255.0f;
                ck.lights[n].g = N64B(data, 1) / 255.0f;
                ck.lights[n].b = N64B(data, 2) / 255.0f;
                ck.lights[n].dir[0] = dx; ck.lights[n].dir[1] = dy; ck.lights[n].dir[2] = dz;
                ck.lights[n].pos[0] = ((const int16_t *) data)[16];
                ck.lights[n].pos[1] = ((const int16_t *) data)[17];
                ck.lights[n].pos[2] = ((const int16_t *) data)[18];
                ck.lights[n].ca = N64B(data, 12) / 16.0f;
            }
            break;
        }
        case 14: /* the base of the normals array */
            ck.normal_base = (const uint8_t *) data;
            break;
    }
}

static void ck_moveword(uint32_t w0, uint32_t w1) {
    const uint32_t index = (w0 >> 16) & 0xFF, offset = w0 & 0xFFFF;
    switch (index) {
        case G_MW_NUMLIGHT:
            ck.light_count = w1 / 48;
            break;
        case 0x10: { /* coordinate modifiers used by the point lights */
            if (w0 & 8) break;
            const uint32_t idx = (w0 >> 1) & 3, pos = w0 & 0x30;
            float *mod = ck.coord_mod;
            if (pos == 0x00) { mod[0 + idx] = (int16_t) (w1 >> 16); mod[1 + idx] = (int16_t) w1; }
            else if (pos == 0x10) {
                mod[4 + idx] = (float) (w1 >> 16) / 65536.0f; mod[5 + idx] = (float) (w1 & 0xFFFF) / 65536.0f;
                mod[12 + idx] = mod[0 + idx] + mod[4 + idx]; mod[13 + idx] = mod[1 + idx] + mod[5 + idx];
            } else if (pos == 0x20) { mod[8 + idx] = (int16_t) (w1 >> 16); mod[9 + idx] = (int16_t) w1; }
            break;
        }
        default:
            gfx_sp_moveword((uint8_t) index, (uint16_t) offset, w1);
            break;
    }
}

/* ---------------------------------------------------------------- render targets */
static inline uint8_t *ck_aux_px(int x, int y) {
    return (uint8_t *) (uintptr_t) (ck.aux_addr + (uint32_t) y * ck.aux_width + (uint32_t) x);
}
static inline bool ck_aux_ok(int x0, int y0, int x1, int y1) { /* inside RDRAM */
    const uint32_t lo = ck.aux_addr + (uint32_t) y0 * ck.aux_width + (uint32_t) x0;
    const uint32_t hi = ck.aux_addr + (uint32_t) y1 * ck.aux_width + (uint32_t) x1;
    return x0 >= 0 && y0 >= 0 && lo >= CK_RDRAM && hi < CK_RDRAM + CK_RDRAM_SIZE && hi >= lo;
}

static void ck_set_color_image(uint32_t fmt, uint32_t siz, uint32_t width, void *address) {
    const uint32_t addr = (uint32_t) (uintptr_t) address;
    int target = CK_TARGET_OTHER;
    bool shown = ck.n_screen == 0;
    for (int i = 0; i < ck.n_screen; i++) shown |= ck.screen[i] == addr;
    if (address != NULL && address == rdp.z_buf_address) target = CK_TARGET_DEPTH;
    else if (siz == G_IM_SIZ_16b && shown) target = CK_TARGET_MAIN;
    else if (siz == G_IM_SIZ_8b && addr >= CK_RDRAM && addr < CK_RDRAM + CK_RDRAM_SIZE) target = CK_TARGET_AUX8;
    if (target != ck.target) {
        gfx_flush();
        if (gfx_debug_frame) port_log("  conker: colour image %08X fmt %u siz %u width %u -> target %d\n", addr, fmt, siz, width + 1, target);
        const bool was_screen = ck.target == CK_TARGET_MAIN || ck.target == CK_TARGET_DEPTH;
        const bool is_screen = target == CK_TARGET_MAIN || target == CK_TARGET_DEPTH;
        ck.target = target;
        if (is_screen && !was_screen) { /* back from an offscreen image: the screen's own viewport and scissor */
            ck_apply_viewport();
            gfx_dp_set_scissor(0, ck.sc[0] > CK_X_OFF ? ck.sc[0] - CK_X_OFF : 0, ck.sc[1],
                               ck.sc[2] > CK_X_OFF ? ck.sc[2] - CK_X_OFF : 0, ck.sc[3]);
        }
    }
    ck.aux_addr = addr; ck.aux_width = width + 1; ck.ci_siz = siz;
    if (target == CK_TARGET_DEPTH) ck.z_width = width + 1;
    if (target == CK_TARGET_MAIN && (addr != ck.main_addr || width + 1 != ck.main_width)) {
        /* the renderer keeps one picture: the image it was drawn for gets it first */
        if (ck.main_dirty && ck_ram_on()) ck_wb_main(0, CK_IMG_H);
        ck.main_dirty = false;
        ck.main_addr = addr; ck.main_width = width + 1;
    }
    if (target == CK_TARGET_AUX8) { /* up to 128 rows of it will be written */
        const uint32_t lo = addr & (CK_RDRAM_SIZE - 1), hi = lo + (width + 1) * 128;
        if (ck.drawn_hi == 0 || lo < ck.drawn_lo) ck.drawn_lo = lo;
        if (hi > ck.drawn_hi) ck.drawn_hi = hi;
    }
    /* the renderer's own notion: only "is the colour image the depth image" matters to it */
    gfx_dp_set_color_image(fmt, siz, width, target == CK_TARGET_DEPTH ? address : NULL);
}

static void ck_set_scissor(uint32_t mode, uint32_t ulx, uint32_t uly, uint32_t lrx, uint32_t lry) {
    ck.sc[0] = (int32_t) ulx; ck.sc[1] = (int32_t) uly; ck.sc[2] = (int32_t) lrx; ck.sc[3] = (int32_t) lry;
    if (ck.target == CK_TARGET_AUX8 || ck.target == CK_TARGET_OTHER) return;
    gfx_dp_set_scissor(mode, ulx > CK_X_OFF ? ulx - CK_X_OFF : 0, uly, lrx > CK_X_OFF ? lrx - CK_X_OFF : 0, lry);
}

static void ck_fill_rectangle(int32_t ulx, int32_t uly, int32_t lrx, int32_t lry) {
    if (ck.target == CK_TARGET_AUX8) {
        /* fill mode: both edges inclusive; an 8-bit image takes the fill colour's four bytes in turn */
        int x0 = ulx >> 2, y0 = uly >> 2, x1 = lrx >> 2, y1 = lry >> 2;
        if (x1 >= (int) ck.aux_width) x1 = (int) ck.aux_width - 1;
        if (!ck_aux_ok(x0, y0, x1, y1)) return;
        for (int y = y0; y <= y1; y++)
            for (int x = x0; x <= x1; x++) *ck_aux_px(x, y) = (uint8_t) (ck.fill_raw >> (24 - 8 * (x & 3)));
        return;
    }
    if (ck.target == CK_TARGET_OTHER) {
        if (ck_ram_on()) { ck_ram_claim(); ck_ram_fill(ulx, uly, lrx, lry); }
        return;
    }
    if (ck.target == CK_TARGET_MAIN) {
        ulx = ulx > CK_X_OFF ? ulx - CK_X_OFF : 0;
        lrx = lrx > CK_X_OFF ? lrx - CK_X_OFF : 0;
        ck.main_dirty = true;
    } else { /* a fill of the depth image: the renderer clears its depth; RAM gets the fill value there */
        ck.z_dirty = true;
        ck.z_clear = (uint16_t) ck.fill_raw;
    }
    gfx_dp_fill_rectangle(ulx, uly, lrx, lry);
}

/* A texture rectangle into the 8-bit image whose texture is that same image, half a texel off, filtered: the
 * shadow's blur. The RDP reads the copy it loaded into TMEM, so the source is a snapshot. */
static void ck_aux_texrect(int32_t ulx, int32_t uly, int32_t lrx, int32_t lry, int16_t uls, int16_t ult) {
    static uint8_t snap[128 * 128];
    const int w = (int) ck.aux_width;
    int x0 = ulx >> 2, y0 = uly >> 2, x1 = lrx >> 2, y1 = lry >> 2; /* lower-right edge exclusive */
    if (w > 128 || x1 > w) x1 = w > 128 ? 0 : w;
    if (y1 > 128) y1 = 128;
    if (x1 <= x0 || y1 <= y0 || !ck_aux_ok(x0, y0, w - 1, y1)) return;
    const int rows = y1 + 1 <= 128 ? y1 + 1 : 128;
    for (int y = 0; y < rows; y++)
        for (int x = 0; x < w; x++) snap[y * 128 + x] = *ck_aux_px(x, y);
    const int fs = (uls >> 5) - x0, ft = (ult >> 5) - y0;       /* whole texels the rectangle is shifted by */
    const bool half_s = (uls & 31) != 0, half_t = (ult & 31) != 0; /* a fraction: the filter blends two texels */
    for (int y = y0; y < y1; y++) {
        for (int x = x0; x < x1; x++) {
            int sx = x + fs, sy = y + ft;
            if (sx < 0) sx = 0; if (sy < 0) sy = 0;
            const int sx1 = half_s && sx + 1 < w ? sx + 1 : sx, sy1 = half_t && sy + 1 < rows ? sy + 1 : sy;
            if (sx >= w || sy >= rows) continue;
            *ck_aux_px(x, y) = (uint8_t) ((snap[sy * 128 + sx] + snap[sy * 128 + sx1] + snap[sy1 * 128 + sx] +
                                           snap[sy1 * 128 + sx1] + 2) >> 2);
        }
    }
}

static void ck_texture_rectangle(int32_t ulx, int32_t uly, int32_t lrx, int32_t lry, uint8_t tile, int16_t uls,
                                 int16_t ult, int16_t dsdx, int16_t dtdy, bool flip) {
    if (ck.target == CK_TARGET_AUX8) {
        const uint32_t src = (uint32_t) (uintptr_t) rdp.texture_to_load.addr;
        if (src == ck.aux_addr && !flip && dsdx == 0x400 && dtdy == 0x400) ck_aux_texrect(ulx, uly, lrx, lry, uls, ult);
        if (port_ram_drawn) port_ram_drawn();
        return;
    }
    if (ck.target != CK_TARGET_MAIN) { /* the depth image as a colour image, or an image this renderer does not keep */
        if (ck_ram_on()) { ck_ram_claim(); ck_ram_texrect(ulx, uly, lrx, lry, tile, uls, ult, dsdx, dtdy, flip); }
        if (port_ram_drawn) port_ram_drawn();
        return;
    }
    ck.main_dirty = true;
    ck_render_tile(tile);
    ulx -= CK_X_OFF; lrx -= CK_X_OFF;
    if (ulx < 0 && lrx > 0 && ck.main_width && rdp.texture_to_load.width == ck.main_width) {
        /* A texture as wide as the screen images (one of them: the pause image, the frame echo) drawn from x 0, left of
         * the picture (image columns 0 and 1):
         * clipped here as the RDP's scissor clips it, the texture following (S10.5 texels per U10.2 step: dsdx / 128,
         * copy mode a quarter of it), so texel 2 lands on the picture's first column. Unclipped, the renderer drew
         * texels 0 and 1 there: columns the game never draws (a flat line at the left of the pause screen). */
        const int step = (rdp.other_mode_h & (3U << G_MDSFT_CYCLETYPE)) == G_CYC_COPY && !flip ? dsdx >> 2 : (flip ? dtdy : dsdx);
        if (flip) ult = (int16_t) (ult + (-ulx) * step / 128);
        else uls = (int16_t) (uls + (-ulx) * step / 128);
        ulx = 0;
    }
    gfx_dp_texture_rectangle(ulx, uly, lrx, lry, 0, uls, ult, dsdx, dtdy, flip);
}

/* A triangle into the 8-bit image: flat, in the colour the blender ends with. The game draws the character's
 * silhouette this way (forced blend to the fog colour) for its shadow. No near clipping: the shadow camera frames
 * the whole model. */
static void ck_aux_tri(const struct LoadedVertex *a, const struct LoadedVertex *b, const struct LoadedVertex *c) {
    if (a->_w <= 0.0f || b->_w <= 0.0f || c->_w <= 0.0f) return;
    const float sx = ck.vp[0] / 4.0f, sy = ck.vp[1] / 4.0f, tx = ck.vp[4] / 4.0f, ty = ck.vp[5] / 4.0f;
    const struct LoadedVertex *v[3] = { a, b, c };
    float x[3], y[3];
    for (int i = 0; i < 3; i++) {
        const float inv = 1.0f / v[i]->_w;
        x[i] = tx + v[i]->_x * inv * sx;
        y[i] = ty - v[i]->_y * inv * sy;
    }
    float area = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
    if (area == 0.0f) return;
    int minx = (int) floorf(fminf(x[0], fminf(x[1], x[2]))), maxx = (int) ceilf(fmaxf(x[0], fmaxf(x[1], x[2])));
    int miny = (int) floorf(fminf(y[0], fminf(y[1], y[2]))), maxy = (int) ceilf(fmaxf(y[0], fmaxf(y[1], y[2])));
    const int cx0 = ck.sc[0] >> 2, cy0 = ck.sc[1] >> 2, cx1 = ck.sc[2] >> 2, cy1 = ck.sc[3] >> 2; /* scissor */
    if (minx < cx0) minx = cx0; if (miny < cy0) miny = cy0;
    if (maxx > cx1 - 1) maxx = cx1 - 1; if (maxy > cy1 - 1) maxy = cy1 - 1;
    if (maxx >= (int) ck.aux_width) maxx = (int) ck.aux_width - 1;
    if (minx > maxx || miny > maxy || !ck_aux_ok(minx, miny, maxx, maxy)) return;
    const float s = area < 0.0f ? -1.0f : 1.0f;
    const uint8_t value = rdp.fog_color.r;
    for (int py = miny; py <= maxy; py++) {
        for (int px = minx; px <= maxx; px++) {
            const float fx = px + 0.5f, fy = py + 0.5f;
            const float e0 = ((x[1] - x[0]) * (fy - y[0]) - (y[1] - y[0]) * (fx - x[0])) * s;
            const float e1 = ((x[2] - x[1]) * (fy - y[1]) - (y[2] - y[1]) * (fx - x[1])) * s;
            const float e2 = ((x[0] - x[2]) * (fy - y[2]) - (y[0] - y[2]) * (fx - x[2])) * s;
            if (e0 >= 0.0f && e1 >= 0.0f && e2 >= 0.0f) *ck_aux_px(px, py) = value;
        }
    }
}

/* Called first thing by gfx_sp_tri1: true when the triangle was dealt with here. */
static bool ck_tri_hook(uint8_t i1, uint8_t i2, uint8_t i3) {
    if (ck.target == CK_TARGET_MAIN) {
        if (ck.render_tile != ck.sp_tile) ck_render_tile(ck.sp_tile);
        ck.n_tri++;
        ck.main_dirty = true;
        if ((rdp.other_mode_l & Z_UPD) && (rsp.geometry_mode & G_ZBUFFER) && rdp.z_buf_address != NULL) {
            ck.z_dirty = true;
            ck.z_vs = ck.vp[2]; ck.z_vt = ck.vp[6];
        }
        return false;
    }
    if (ck.target == CK_TARGET_AUX8 && i1 < MAX_VERTICES && i2 < MAX_VERTICES && i3 < MAX_VERTICES) {
        ck.n_aux_tri++;
        ck_aux_tri(&rsp.loaded_vertices[i1], &rsp.loaded_vertices[i2], &rsp.loaded_vertices[i3]);
    }
    return true;
}

/* Each task starts from the microcode's defaults. */
static void ck_reset(void) {
    ck.advanced_lighting = false;
    ck.drawn_lo = ck.drawn_hi = 0;
    ck.light_count = 0;
    ck.normal_base = NULL;
    ck.target = CK_TARGET_MAIN;
    ck.sp_tile = 0;
    ck.tile_set = ck.size_set = 0;
    ck.render_tile = 0;
    if (gfx_debug_frame || getenv("CONKER_GFX_STATS") != NULL)
        port_log_always("conker gfx: last task %lu vertices (%lu lit), %lu triangles, %lu shadow triangles, %lu texture bytes, %lu tile switches\n",
                        ck.n_vtx, ck.n_lit, ck.n_tri, ck.n_aux_tri, ck.n_tex_bytes, ck.n_tile_switch);
    ck.n_vtx = ck.n_lit = ck.n_tri = ck.n_aux_tri = ck.n_tex_bytes = ck.n_tile_switch = 0;
}
