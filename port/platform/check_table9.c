/* A check of the table-9 conversions (port/platform/conv_game.c), run with PORT_CHECK_TABLE9=1 at the first model
 * load (port_conv_model: the heap, the cartridge and the textures are up). It loads every file that each loader of
 * table 9 can load (effect model slots, particle models, code-entry keys, dynmodels, anchor sets), the way that
 * loader does, converts it, and checks it against a second, unconverted load of the same file:
 *   - its own walk of the data (not the converter's): the header, the display lists from the entries the game
 *     reads (every command a known opcode, ending inside the file; vertices, sub-lists, normals and matrices by
 *     offset inside the file, vertices from segment 1 inside the vertex set the game binds there; triangle indices
 *     below 64), the vertices, and nothing else but zero padding;
 *   - field by field: header entries are the addresses and sizes rom_relocateTable makes of them, display-list and
 *     matrix words the N64's values, vertices' six 16-bit fields the N64's values and their colour bytes as they
 *     are, normals and padding untouched; anchor sets (effect_acquireAnchorSet, the game's own loader) their bone
 *     and padding bytes untouched and their floats the N64's values.
 * With PORT_CHECK_T9REF=<dir>, a file <dir>/<id>.bin (made by port/tools/t9ref.py from a reference RAM dump: a
 * 16-byte header {'T9RF', id, N64 address, size}, little-endian, then the bytes as the reference game held them) is
 * compared too, field by field, leaving out what the game changes after loading (texture addresses, the vertex and
 * normal offsets it makes addresses, vertex colours); addresses are compared as offsets from the file's start.
 * Then the game's own loaders run (swarm_load*, particle_loadModel, hud_initCodeEntry) and their lists are read as
 * the renderer would (check_game_loaders). Then the run stops (exit status 1 if anything failed). */
#include "port.h"
#include "structs.h"

extern void *rom_loadPathTable(u32 *size, s32 count, s32 *countOut, s32 depth, ...);
extern void *rom_loadPath(u32 *size, s32 depth, ...);
extern void heap_free(void *ptr);
extern void effect_acquireAnchorSet(s32 index);
extern struct BoneAnchor *gAnchorSets[20];
extern u16 gAnchorCounts[20];
extern const s32 D_800A3880[233];
void port_conv_attach_model(void *file, u32 size, s32 entries, s32 table);
void port_conv_swarm_model(void *file, u32 size, s32 entries);
void port_conv_hud_key(void *file, u32 size);

enum { K_FREE, K_HDR, K_RAW, K_VTX, K_GFX, K_NORM, K_MTX };
static const char *const kname[] = { "padding", "header", "raw header", "vertex", "list", "normals", "matrix" };
#define MAXB 0x4000 /* the largest of these files is 0x2058 bytes */

static u8 kind[MAXB / 4];
static u8 *nat;        /* the file as loaded and converted */
static const u8 *src;  /* the same file as loaded, unconverted */
static u32 fsize, hdr, seg1;
static const char *what;
static s32 fid;
static int ferr, nerr, nfiles, nref;
static u32 counts[7];

#define BAD(...) do { if (ferr++ < 6) { host_log("[t9] %s %03X: ", what, (int)fid); host_log(__VA_ARGS__); host_log("\n"); } } while (0)

static void mark(u32 off, u32 bytes, int k) {
    u32 o;
    if (off + bytes > fsize || off + bytes < off) { BAD("%s %X+%X outside the file (%X)", kname[k], off, bytes, fsize); return; }
    for (o = off & ~3u; o < off + bytes; o += 4) {
        if (kind[o / 4] != K_FREE && kind[o / 4] != k) BAD("word %X is %s and %s", o, kname[kind[o / 4]], kname[k]);
        kind[o / 4] = k;
    }
}

static int known_op(u32 op) {
    return (op >= 0x01 && op <= 0x07) || (op >= 0x10 && op <= 0x1F) || (op >= 0xD7 && op <= 0xDF) ||
           (op >= 0xE2 && op <= 0xE7) || (op >= 0xED && op <= 0xFD);
}

/* walks a display list of the unconverted copy */
static void walk(u32 off, int depth) {
    for (;; off += 8) {
        u32 w0, w1, op, seg, a, n;
        if (off + 8 > fsize) { BAD("list runs out of the file at %X", off); return; }
        w0 = port_be32(src + off);
        w1 = port_be32(src + off + 4);
        op = w0 >> 24;
        seg = w1 >> 24;
        a = w1 & 0xFFFFFF;
        mark(off, 8, K_GFX);
        if (!known_op(op)) BAD("opcode %02X at %X", op, off);
        if (op == 0x01) {
            n = (w0 >> 12) & 0xFF;
            if (n == 0 || ((w0 & 0xFF) >> 1) < n || ((w0 & 0xFF) >> 1) > 64) BAD("G_VTX %08X at %X", w0, off);
            if (seg == 0) {
                if (a < hdr || a + n * 16 > hdr + seg1 || ((a - hdr) & 15)) BAD("vertices %X+%X at %X", a, n * 16, off);
            } else if (seg == 1) {
                if (a + n * 16 > seg1 || (a & 15)) BAD("segment-1 vertices %X+%X of %X at %X", a, n * 16, seg1, off);
            } else {
                BAD("vertices from segment %X at %X", seg, off);
            }
        }
        if (op == 0x05 || op == 0x06 || op == 0x07) {
            if (((w0 >> 16) & 0xFF) >= 128 || ((w0 >> 8) & 0xFF) >= 128 || (w0 & 0xFF) >= 128) BAD("triangle %08X at %X", w0, off);
            if (op != 0x05 && (((w1 >> 16) & 0xFF) >= 128 || ((w1 >> 8) & 0xFF) >= 128 || (w1 & 0xFF) >= 128))
                BAD("triangle %08X %08X at %X", w0, w1, off);
        }
        if (op == 0xDC && seg == 0) {
            if ((w0 & 0xFF) == 0x0E) mark(a, ((w0 >> 19) & 0x1F) * 8 + 8, K_NORM);
            else BAD("G_MOVEMEM %08X by offset at %X", w0, off);
        }
        if (op == 0xDA && seg == 0 && a != 0) mark(a, 64, K_MTX);
        if (op == 0xFD && (w1 & 0x0F000000) == 0 && (w1 & 0x3FFFFF) >= 971 * 8) BAD("texture %08X at %X", w1, off);
        if (op == 0xDE) {
            if (seg == 0) {
                if (depth < 8) walk(a, depth + 1);
                else BAD("lists nested too deep at %X", off);
            } else if (seg != 8) {
                BAD("list from segment %X at %X", seg, off);
            }
            if (((w0 >> 16) & 0xFF) == 1) return;
        }
        if (op == 0xDF) return;
    }
}

static u32 entry_off(u32 i) { return port_be32(src + i * 8); }
static u32 entry_size(u32 i) { return port_be32(src + i * 8 + 4) & 0x0FFFFFFF; }

/* header entries [0, conv) converted by rom_relocateTable, [conv, total) left as loaded */
static void check_header(u32 conv, u32 total) {
    u32 i;
    mark(0, conv * 8, K_HDR);
    if (total > conv) mark(conv * 8, (total - conv) * 8, K_RAW);
    for (i = 0; i < conv; i++) {
        s32 off = (s32)entry_off(i);
        u32 info = entry_size(i);
        u32 want = (off == -1 || info == 0) ? 0 : (u32)nat + off;
        if (((u32 *)nat)[2 * i] != want || ((u32 *)nat)[2 * i + 1] != info)
            BAD("entry %d is %08X/%X, not %08X/%X", (int)i, ((u32 *)nat)[2 * i], ((u32 *)nat)[2 * i + 1], want, info);
    }
}

/* field by field: the converted file against `ref` (big-endian; refbase its address there, 0 for the unconverted
 * copy); returns the number of fields that differ */
static int compare(const u8 *ref, u32 refbase, int report) {
    u32 o, k, diff = 0;
#define DIFF(...) do { diff++; if (report && diff < 6) host_log(__VA_ARGS__); } while (0)
    for (o = 0; o + 4 <= fsize; o += 4) {
        int kd = kind[o / 4];
        u32 nv = *(u32 *)(nat + o), rv = port_be32(ref + o), sv = port_be32(src + o), w0;
        if (kd == K_HDR) { /* (against the unconverted copy: check_header) */
            if (refbase && ((o & 4) ? nv != rv : (nv ? nv - (u32)nat : 0) != (rv ? rv - refbase : 0)))
                DIFF("[t9]   header word %X: %08X here, %08X there\n", o, nv, rv);
            continue;
        }
        if (kd == K_GFX || kd == K_MTX) {
            if (kd == K_GFX && (o & 4) && refbase) { /* what the game changes after loading */
                w0 = port_be32(ref + o - 4);
                if ((w0 >> 24) == 0xFD && (sv & 0x0F000000) == 0) continue; /* a texture id made an address */
                if (((w0 >> 24) == 0x01 || ((w0 >> 24) == 0xDC && (w0 & 0xFF) == 0x0E)) && (sv >> 24) == 0 &&
                    (rv >> 24) == 0x80 && rv - refbase == nv)
                    continue; /* an offset made an address */
            }
            if (nv != rv) DIFF("[t9]   %s word %X: %08X here, %08X there\n", kname[kd], o, nv, rv);
            continue;
        }
        if (kd == K_VTX) { /* a whole vertex (vertex areas are whole vertices) */
            for (k = 0; k < 12; k += 2)
                if (*(u16 *)(nat + o + k) != port_be16(ref + o + k)) break;
            if (k < 12 || (!refbase && *(u32 *)(nat + o + 12) != *(const u32 *)(ref + o + 12)))
                DIFF("[t9]   vertex %X: field %d differs\n", o, (int)k / 2);
            o += 12;
            continue;
        }
        if (nv != *(const u32 *)(ref + o)) /* bytes: normals, padding, header entries left as loaded */
            DIFF("[t9]   %s %X: %08X here, %08X there\n", kname[kd], o, port_bswap32(nv), rv);
    }
#undef DIFF
    return (int)diff;
}

static u8 refbuf[MAXB + 16];

static void compare_ref(void) {
    char path[256];
    const char *dir = host_getenv("PORT_CHECK_T9REF");
    int n, diff;
    if (!dir) return;
    host_snprintf(path, sizeof path, "%s/%03X.bin", dir, (int)fid);
    n = host_read_file(path, refbuf, sizeof refbuf);
    if (n < 16) return;
    if (*(u32 *)refbuf != 0x46523954 || *(u32 *)(refbuf + 4) != (u32)fid || *(u32 *)(refbuf + 12) != fsize) {
        BAD("reference %s does not match (size %X)", path, *(u32 *)(refbuf + 12));
        return;
    }
    nref++;
    host_log("[t9] %s %03X: against the reference's copy at %08X\n", what, (int)fid, *(u32 *)(refbuf + 8));
    diff = compare(refbuf + 16, *(u32 *)(refbuf + 8), 1);
    host_log("[t9]   %d fields differ from the reference\n", diff);
}

static int begin(const char *w, s32 id, void *data, u32 size) {
    u32 size2 = 0;
    what = w;
    fid = id;
    ferr = 0;
    nat = (u8 *)data;
    fsize = size;
    src = NULL;
    if (data == NULL || size == 0) { BAD("did not load"); return 0; }
    if (size > MAXB) { BAD("size %X too big for the check", size); return 0; }
    src = (const u8 *)rom_loadPath(&size2, 2, 9, id);
    if (src == NULL || size2 != size) { BAD("second load: %X bytes, not %X", size2, size); return 0; }
    __builtin_memset(kind, 0, sizeof kind);
    nfiles++;
    return 1;
}

static void end(void) {
    u32 o;
    if (src != NULL) {
        for (o = 0; o + 4 <= fsize; o += 4) {
            counts[kind[o / 4]]++;
            if (kind[o / 4] == K_FREE && *(const u32 *)(src + o) != 0) { BAD("word %X (%08X) belongs to nothing", o, port_be32(src + o)); break; }
        }
        if (compare(src, 0, ferr < 6)) BAD("converted fields differ from the N64's values");
        compare_ref();
        heap_free((void *)src);
    }
    if (nat != NULL) heap_free(nat);
    if (ferr) nerr++;
}

/* swarm_loadModel, swarm_loadModelWithAltVerts, swarm_loadModelWithExtra: files 0xAD..0xB7 (slots 0..10) */
static void check_swarm(s32 id) {
    u32 size, i, e;
    s32 entries;
    void *res = rom_loadPathTable(&size, 0, &entries, 2, 9, id);
    if (res != NULL) port_conv_swarm_model(res, size, entries);
    if (!begin("swarm", id, res, size)) { end(); return; }
    e = (u32)entries;
    hdr = e * 8;
    if (e != 4) BAD("%d entries", (int)e);
    check_header(e, e);
    seg1 = 0;
    for (i = 0; i < 2 && i < e; i++) { /* the lists are drawn with either set as segment 1 */
        if (entry_size(i) == 0) continue;
        mark(entry_off(i), entry_size(i), K_VTX);
        if ((entry_size(i) & 15) || ((entry_off(i) - hdr) & 15)) BAD("vertex set %d at %X+%X", (int)i, entry_off(i), entry_size(i));
        if (seg1 == 0 || entry_size(i) < seg1) seg1 = entry_size(i);
    }
    for (i = 2; i < 4 && i < e; i++)
        if (entry_size(i)) walk(entry_off(i), 0);
    end();
}

/* the ModelAsset layout (port_conv_attach_model with table 0): entry 0 is the list; vertices [header, list) */
static void check_dl_model(const char *w, s32 id, void *res, u32 size, u32 conv) {
    u32 i, e;
    if (!begin(w, id, res, size)) { end(); return; }
    for (e = 1; e * 8 + 8 <= size && !(port_be32(src + e * 8 - 4) & 0x80000000); e++) {
    }
    hdr = e * 8;
    check_header(conv, e);
    for (i = 1; i < e; i++)
        if (entry_size(i)) BAD("entry %d is not empty", (int)i);
    if (entry_off(0) < hdr || entry_off(0) >= size || entry_size(0) == 0) { BAD("list at %X", entry_off(0)); end(); return; }
    seg1 = entry_off(0) - hdr;
    if (seg1 & 15) BAD("vertices %X+%X", hdr, seg1);
    mark(hdr, seg1, K_VTX); /* the lists take them by offset or (dynmodel's copies) from segment 1 */
    walk(entry_off(0), 0);
    end();
}

static void check_particle(s32 id) {
    u32 size;
    s32 entries;
    void *res = rom_loadPathTable(&size, 0, &entries, 2, 9, id);
    if (res != NULL) port_conv_attach_model(res, size, entries, 0);
    check_dl_model("particle", id, res, size, (u32)entries);
}

static void check_dyn(s32 id) {
    u32 size;
    s32 entries;
    void *res = rom_loadPathTable(&size, 0, &entries, 2, 9, id);
    if (res != NULL) port_conv_attach_model(res, size, entries, 0);
    check_dl_model("dynmodel", id, res, size, (u32)entries);
}

static void check_hud(s32 id) {
    u32 size;
    void *res = rom_loadPathTable(&size, 1, 0, 2, 9, id);
    port_conv_hud_key(res, size);
    check_dl_model("hud key", id, res, size, 1);
}

/* effect_acquireAnchorSet, the game's loader (its ids: gAnchorResourceIds) */
static const u16 anchor_ids[20] = {
    0x1B0, 0x1B2, 0x1B3, 0x1B4, 0x1B5, 0x1B6, 0x1B7, 0x1B8, 0x1B9, 0x1BA,
    0x1BB, 0x1BC, 0x1BE, 0x1BD, 0x1C0, 0x1C1, 0x1C2, 0x1C3, 0x1C4, 0x1B1,
};

static void check_anchors(s32 index) {
    u32 size, o, k;
    u8 *set;
    effect_acquireAnchorSet(index);
    set = (u8 *)gAnchorSets[index];
    size = gAnchorCounts[index] * 16u;
    if (begin("anchors", anchor_ids[index], set, size)) {
        for (o = 0; o < size; o += 16) {
            if (set[o] >= 64 || set[o + 1] || set[o + 2] || set[o + 3] || *(u32 *)(set + o) != *(const u32 *)(src + o))
                BAD("anchor %X: bone %d, padding %02X%02X%02X", o, set[o], set[o + 1], set[o + 2], set[o + 3]);
            for (k = 4; k < 16; k += 4) {
                f32 f = *(f32 *)(set + o + k);
                if (*(u32 *)(set + o + k) != port_be32(src + o + k)) BAD("anchor %X: word %d not the N64's value", o, (int)k);
                if (!(f > -5000.0f && f < 5000.0f)) BAD("anchor %X: offset %d out of range", o, (int)k);
            }
        }
        counts[K_RAW] += size / 4;
        heap_free((void *)src);
    }
    if (ferr) nerr++; /* (the game's set stays loaded) */
}

/* ---- the game's own loaders (their TARGET_MIYOO lines), then texture_resolveDl and the game's relocation on the
 * converted lists: each list read natively (known opcodes up to G_ENDDL; vertices and normals by address inside the
 * vertex area / the file; textures resolved to addresses) */
extern struct { Gfx *dl; s32 *data; s16 *usedTextures; } *gCodeEntryKeys; /* conker/hud.h: Struct151EDF4C */
extern EffectModelSlot gEffectModelSlots[11];
extern s8 gEffectModelSlotStates[11];
extern Gfx *gEffectModelSecondDls[11];
extern s16 *gParticleModelTextures[233];
extern s32 particle_loadModel(s32 model, ParticleNode *node, void *particle);
extern void hud_initCodeEntry(void);
extern void swarm_loadModel(s32 slot);
extern void swarm_loadModelWithAltVerts(s32 slot);
extern void swarm_loadModelWithExtra(s32 slot, s32 extraSlot);
extern void swarm_loadModelPair(s32 slot);
extern void swarm_freeModel(s32 slot);
extern void texture_releaseList(s16 *list);

/* vertices by address in [vlo, vhi) (0, 0: from segment 1), normals in [vlo, fend) */
static void walk_native(const Gfx *dl, u32 vlo, u32 vhi, u32 fend, int hud) {
    u32 i;
    for (i = 0; i < 4096; i++) {
        u32 w0 = dl[i].words.w0, w1 = dl[i].words.w1, op = w0 >> 24, n = (w0 >> 12) & 0xFF;
        if (!known_op(op)) { BAD("list %p: opcode %02X at %d", (const void *)dl, op, (int)i); return; }
        if (op == 0x01 && vhi == 0 && (w1 >> 24) != 1) BAD("list %p: vertices %08X", (const void *)dl, w1);
        if (op == 0x01 && vhi != 0 && (w1 < vlo || w1 + n * 16 > vhi)) BAD("list %p: vertices %08X+%X outside %08X..%08X", (const void *)dl, w1, n * 16, vlo, vhi);
        if (op == 0x01 && hud) {
            const Vtx *v = (const Vtx *)w1;
            if (v[0].v.cn[0] || v[0].v.cn[3] != 0xFF || v[1].v.cn[2] || v[1].v.cn[3] != 0xFF) BAD("key %p: colours", (const void *)dl);
        }
        if (op == 0xDC && (w0 & 0xFF) == 0x0E && (w1 >> 24) != 1 && (w1 < vlo || w1 >= fend)) BAD("list %p: normals %08X", (const void *)dl, w1);
        if (op == 0xFD && ((w1 >> 24) == 0 || w1 >= 0x80400000)) BAD("list %p: texture %08X", (const void *)dl, w1);
        if (op == 0xFC && hud && (w0 != 0xFC127E05 || w1 != 0xFFFFF3F8)) BAD("key %p: combiner", (const void *)dl);
        if (op == 0xDF) return;
    }
    BAD("list %p: no G_ENDDL", (const void *)dl);
}

static int inside(const void *p, const void *file, u32 size) {
    return p != NULL && (const u8 *)p >= (const u8 *)file && (const u8 *)p < (const u8 *)file + size;
}

static void check_game_loaders(void) {
    s32 i;
    what = "game loader";
    /* swarm: the calls swarm_spawnEffect makes */
    swarm_loadModelWithAltVerts(0);
    for (i = 2; i <= 6; i++) swarm_loadModel(i);
    swarm_loadModelWithExtra(7, 10);
    swarm_loadModelPair(8);
    for (i = 0; i < 11; i++) {
        EffectModelSlot *s = &gEffectModelSlots[i];
        u32 *h = (u32 *)s->resource;
        fid = 0xAD + i;
        ferr = 0;
        if (h == NULL) { BAD("slot %d not loaded", (int)i); nerr++; continue; }
        if (s->unk4 != (Vtx *)h[0] || s->unk8 != (Vtx *)h[2]) BAD("slot %d: vertices %p %p", (int)i, (void *)s->unk4, (void *)s->unk8);
        if (s->displayList == NULL) BAD("slot %d: no list", (int)i);
        else walk_native(s->displayList, 0, 0, 0, 0);
        if (i != 1 && i != 10 && gEffectModelSecondDls[i] != NULL) {
            if (!inside(gEffectModelSecondDls[i], h, MAXB)) BAD("slot %d: second list %p", (int)i, (void *)gEffectModelSecondDls[i]);
            walk_native(gEffectModelSecondDls[i], 0, 0, 0, 0);
        }
        if (ferr) nerr++;
    }
    for (i = 0; i < 11; i++) gEffectModelSlotStates[i] = -2;
    for (i = 0; i < 11; i++) swarm_freeModel(i);
    /* particle models: particle_loadModel (also texture_resolveDl and effect_relocateDisplayList) */
    for (i = 0; i < 233; i++) {
        ParticleNode node;
        u32 *h;
        __builtin_memset(&node, 0, sizeof node);
        fid = D_800A3880[i];
        ferr = 0;
        if (!particle_loadModel(i, &node, NULL)) { BAD("model %d did not load", (int)i); nerr++; continue; }
        h = (u32 *)node.resource;
        walk_native((const Gfx *)h[0], (u32)h + 0x28, h[0], (u32)h + MAXB, 0); /* (the vertices end at the list) */
        texture_releaseList(gParticleModelTextures[i]);
        gParticleModelTextures[i] = NULL;
        heap_free(node.resource);
        if (ferr) nerr++;
    }
    /* hud_initCodeEntry: the 30 keys, relocated and patched by the game */
    hud_initCodeEntry();
    for (i = 0; i < 30; i++) {
        u32 *h = (u32 *)gCodeEntryKeys[i].data;
        fid = 0x1C5 + i;
        ferr = 0;
        if (h == NULL || gCodeEntryKeys[i].dl != (Gfx *)h[0]) { BAD("key %d", (int)i); nerr++; continue; }
        walk_native(gCodeEntryKeys[i].dl, (u32)h + 0x28, h[0], h[0], 1);
        if (ferr) nerr++;
    }
    host_log("[t9] game loaders: 11 effect model slots, 233 particle models, 30 code-entry keys loaded and walked\n");
}

void port_check_table9(void) {
    s32 i, j, n = 0;
    s32 seen[233];
    host_log("[t9] checking the table-9 conversions\n");
    for (i = 0xAD; i <= 0xB7; i++) check_swarm(i);
    for (i = 0; i < 233; i++) {
        for (j = 0; j < n && seen[j] != D_800A3880[i]; j++) {
        }
        if (j == n) {
            seen[n++] = D_800A3880[i];
            check_particle(D_800A3880[i]);
        }
    }
    for (i = 0x1C5; i <= 0x1E2; i++) check_hud(i);
    for (i = 0x1AB; i <= 0x1AF; i++) check_dyn(i);
    for (i = 0; i < 20; i++) check_anchors(i);
    check_game_loaders();
    host_log("[t9] %d files (%d particle models), %d with errors; %d compared with the reference\n", nfiles, (int)n, nerr, nref);
    host_log("[t9] words: %u header, %u raw header or anchor set, %u vertex, %u list, %u normals, %u matrix, %u padding\n",
             counts[K_HDR], counts[K_RAW], counts[K_VTX], counts[K_GFX], counts[K_NORM], counts[K_MTX], counts[K_FREE]);
    host_exit(nerr ? 1 : 0);
}
