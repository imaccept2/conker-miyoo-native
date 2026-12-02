/* Byte-order conversion of the game's resources (the ROM's structures are big-endian), one routine per resource
 * type, called by the game's loaders (under TARGET_MIYOO) right after a resource is loaded and before anything
 * reads it. Each routine names the multi-byte fields of the structure from its definition in conker/include;
 * bytes are left alone. Display lists are converted word by word (their values stay the N64's); vertices field by
 * field; textures stay as they are (bytes in N64 order, which the renderer reads). */
#include "port.h"
#include "structs.h"

static void sw16_at(void *base, u32 off) { port_swap16((u8 *)base + off, 2); }
static void sw32_at(void *base, u32 off) { port_swap32((u8 *)base + off, 4); }

/* ------------------------------------------------------------------ level settings (table 21) */
static void conv_level_header(LevelHeader *h) {
    static const u8 halves[] = { 0x00, 0x02, 0x16, 0x18, 0x1A, 0x1C, 0x1E,
                                 0x2C, 0x2E, 0x30, 0x32, 0x34, 0x36, /* music */
                                 0x3A, 0x3C, 0x3E, 0x40 };
    u32 i;
    for (i = 0; i < sizeof halves; i++) sw16_at(h, halves[i]);
}

/* collision_loadMapSettings (game/Collision/QuadTree): the header and its task id list. */
void port_conv_level_settings(void *asset, s32 count) {
    LevelSettingsAsset *res = (LevelSettingsAsset *)asset;
    if (count == 0 || res->header == NULL) return;
    conv_level_header(res->header);
    if (res->idList != NULL) port_swap16(res->idList, res->header->unk12 * 2);
}

/* ------------------------------------------------------------------ shared pieces */
/* Vertices: three s16 positions, the u16 flag, two s16 texture coordinates, four colour or normal bytes. */
void port_conv_vertices(void *v, u32 count) {
    u8 *p = (u8 *)v;
    u32 i;
    for (i = 0; i < count; i++, p += 16) port_swap16(p, 12);
}

/* Display lists: words keep the N64's values. */
void port_conv_gfx(void *dl, u32 bytes) { port_swap32(dl, bytes & ~3u); }

/* ------------------------------------------------------------------ level models (table 4) */
/* A level model asset (ModelAsset): a header of ten words (offsets from the asset's start), the vertices up to the
 * display list, then the display lists, the per-triangle materials (words) and the vertex-colour groups. Each
 * region runs to the next one the header names, or to the asset's end.
 * The vertex-colour groups' arrays (VtxColorGroup: colors, Color24 bytes; vertexIndices, u16) lie between the end
 * of the display list and the group list, and no header field names them: each array's start ends a region too,
 * or the display list's word swap runs over them (the bytes scrambled, the indices swapped again as halves).
 * The group list (`ranges`) is read big-endian here, so this runs before it is converted. */
static u32 next_region(const u8 *base, const u32 *offs, int n, u32 ranges, u32 from, u32 end) {
    int i;
    u32 best = end, c, v;
    for (i = 0; i < n; i++)
        if (offs[i] > from && offs[i] < best) best = offs[i];
    if (ranges != 0) {
        const u32 *g;
        for (g = (const u32 *)(base + ranges); (c = port_bswap32(g[0])) != 0; g += 3) {
            v = port_bswap32(g[1]);
            if (c > from && c < best) best = c;
            if (v > from && v < best) best = v;
        }
    }
    return best;
}

static void conv_model_body(u8 *base, u32 size, u32 dl, u32 unk8, u32 mat, u32 ranges) {
    u32 offs[4], i;
    offs[0] = dl;
    offs[1] = unk8;
    offs[2] = mat;
    offs[3] = ranges;
    if (dl == 0 || dl > size) host_fatal("model asset %p: display list at %X of %X", (void *)base, dl, size);
    port_conv_vertices(base + 0x28, (dl - 0x28) / 16);
    port_conv_gfx(base + dl, next_region(base, offs, 4, ranges, dl, size) - dl);
    if (mat != 0) port_swap32(base + mat, next_region(base, offs, 4, ranges, mat, size) - mat);
    if (ranges != 0) {
        VtxColorGroup *g = (VtxColorGroup *)(base + ranges);
        for (i = 0;; i++) {
            port_swap32(&g[i], sizeof g[i]);
            if (g[i].colors == NULL) break;
        }
        for (i = 0; g[i].colors != NULL; i++) port_swap16(base + (u32)g[i].vertexIndices, g[i].count * 2);
    }
}

void port_conv_level_model(void *asset, u32 size) {
    ModelAsset *m = (ModelAsset *)asset;
    port_swap32(m, 0x28);
    conv_model_body((u8 *)asset, size, (u32)m->displayList, (u32)m->unk8, (u32)m->materials, (u32)m->rangeList);
}

/* An object model (table 3): the same asset, loaded by rom_loadPathTable, which has already converted its header
 * (pairs of offset and size) and made the offsets addresses. */
void port_conv_object_model(void *asset, u32 size) {
    ModelAsset *m = (ModelAsset *)asset;
    u32 base = (u32)asset;
#define OFF(p) ((p) ? (u32)(p) - base : 0)
    conv_model_body((u8 *)asset, size, OFF((u32)m->displayList), OFF((u32)m->unk8), OFF((u32)m->materials), OFF((u32)m->rangeList));
#undef OFF
}

/* ------------------------------------------------------------------ converting a block once
 * Inside one loaded block, pieces can be reached more than once (two display-list tables naming the same list, a
 * list that is the tail of another): a bitmap of converted words keeps each word converted once. */
static u8 *once_map;
static u32 once_words;
static u8 *once_base;

static void once_begin(void *base, u32 size) {
    extern void *port_host_buffer2(unsigned size);
    once_base = (u8 *)base;
    once_words = (size + 3) / 4;
    once_map = (u8 *)port_host_buffer2((once_words + 7) / 8);
    __builtin_memset(once_map, 0, (once_words + 7) / 8);
}

static int once_inside(const void *p, u32 bytes) {
    return (const u8 *)p >= once_base && (const u8 *)p + bytes <= once_base + once_words * 4;
}

static int once_claim(const void *p) { /* 1 the first time for this word */
    u32 w = (u32)((const u8 *)p - once_base) / 4, bit = 1u << (w & 7);
    if (once_map[w >> 3] & bit) return 0;
    once_map[w >> 3] |= bit;
    return 1;
}

static void once_swap32(void *p, u32 bytes) {
    u32 i;
    for (i = 0; i < bytes; i += 4)
        if (once_claim((u8 *)p + i)) port_swap32((u8 *)p + i, 4);
}

static void once_claim_bytes(void *p, u32 bytes) {
    u32 i;
    for (i = 0; i < bytes; i += 4)
        if (once_inside((u8 *)p + i, 4)) once_claim((u8 *)p + i);
}

/* A display list inside the block, and the matrices and lists it names by offset (top byte 0). G_MOVEMEM index 14
 * (G_MV_MATRIX in the SDK) loads the base of Conker's normals array: two signed bytes per vertex, which the renderer
 * reads as bytes, so that data is left as it is. */
static void once_gfx(u32 off, int depth) {
    u32 *cmd = (u32 *)(once_base + off);
    while (once_inside(cmd, 8)) {
        u32 w0, w1, op;
        once_swap32(cmd, 8);
        w0 = cmd[0];
        w1 = cmd[1];
        op = w0 >> 24;
        if (op == 0xDF) break; /* G_ENDDL */
        if (op == 0xDA && (w1 & 0xFF000000) == 0 && w1 != 0 && depth >= 0) { /* G_MTX by offset */
            if (once_inside(once_base + w1, 64)) once_swap32(once_base + w1, 64);
        }
        if (op == 0xDC && (w0 & 0xFF) == 0x0E /* G_MOVEMEM, normals */ && (w1 & 0xFF000000) == 0 && w1 != 0)
            once_claim_bytes(once_base + w1, ((w0 >> 19) & 0x1F) * 8 + 8);
        if (op == 0xDE && (w1 & 0xFF000000) == 0 && depth < 8) { /* G_DL by offset */
            once_gfx(w1, depth + 1);
            if ((w0 >> 16 & 0xFF) == 1) break; /* a branch: the list ends here */
        }
        cmd += 2;
    }
}

/* ------------------------------------------------------------------ models (table 1, model_load) */
/* The ModelHeader's seven sections (already pointers and sizes: rom_relocateTable converted that table), then the
 * vertices up to the first section, the display lists and the matrices they name. The bone table is read only by
 * the bone code (port/hasm), which reads it big-endian; section unk20 holds the normals (bytes). */
void port_conv_model(void *header, u32 size) {
    u32 *h = (u32 *)header;  /* {address, size} x 7 */
    u8 *base = (u8 *)header;
    u32 vtx_end, i;
    if (host_getenv("PORT_CHECK_TABLE9")) { /* port/platform/check_table9.c: the heap, the cartridge, the textures are up */
        extern void port_check_table9(void);
        port_check_table9();
    }
    once_begin(header, size);
    if (host_getenv("PORT_TRACE_MODEL")) {
        host_log("[model] %p size %X sections:", header, size);
        for (i = 0; i < 14; i += 2) host_log(" %X/%X", h[i] ? h[i] - (u32)base : 0, h[i + 1]);
        host_log("\n");
    }
    for (i = 0; i < 14; i++) once_claim(&h[i]);
    vtx_end = h[0] ? h[0] : h[2];
    if (h[0]) once_swap32((void *)h[0], h[1]);                 /* vertex indices: words */
    if (h[6]) {                                                 /* textures: ObjTexture */
        for (i = 0; i + 12 <= h[7]; i += 12) {
            once_swap32((u8 *)h[6] + i, 8);
            port_swap16((u8 *)h[6] + i + 8, 4);
            once_claim((u8 *)h[6] + i + 8);
        }
    }
    if (h[2]) {                                                 /* display-list tables: offsets, then the lists */
        once_swap32((void *)h[2], h[3]);
        for (i = 0; i < h[3] / 4; i++)
            if (((u32 *)h[2])[i] && (((u32 *)h[2])[i] & 0x0F000000) == 0) once_gfx(((u32 *)h[2])[i], 0);
    }
    if (h[10]) {
        once_swap32((void *)h[10], h[11]);
        for (i = 0; i < h[11] / 4; i++)
            if (((u32 *)h[10])[i] && (((u32 *)h[10])[i] & 0x0F000000) == 0) once_gfx(((u32 *)h[10])[i], 0);
    }
    /* the vertices: the 16-byte units between the header and the first section that no display list or matrix
     * took (the game counts its display lists, which sit at the end of that area, as vertices too) */
    for (i = 0x38; i + 16 <= vtx_end - (u32)base; i += 16) {
        u32 w = i / 4;
        if (once_map[w >> 3] & (0xFu << (w & 7))) continue; /* (units are 4-word aligned: one nibble) */
        port_conv_vertices(base + i, 1);
        once_claim(base + i);
        once_claim(base + i + 4);
        once_claim(base + i + 8);
        once_claim(base + i + 12);
    }
}

/* ------------------------------------------------------------------ attachment models (table 9) */
/* A RomTableEntry table of `entries` {address, size} pairs (rom_relocateTable converted it and made the offsets
 * addresses), the vertices, then the sections the table names. Two layouts, one per loader:
 *   - attach_loadModel (game/Attach/Attachment), table != 0: AttachModelHeader's three entries: the display-list
 *     table (offsets from the file's start, which the game then makes addresses) and its lists; the bone table that
 *     AnimInstance.unk3F0 points to (read in N64 byte order by port/hasm/bones.c: left alone); the normals;
 *   - attach_loadModelDl (game/Attach/AttachModel), table == 0: entry 0 is one display list.
 * The lists load vertices from segment 1 (the vertices after the header: attach_initModel) or by offset, and the
 * normals with G_MOVEMEM index 14 by offset: bytes, left alone. The vertices are the 16-byte units between the
 * header and the first section. */
void port_conv_attach_model(void *file, u32 size, s32 entries, s32 table) {
    u32 *h = (u32 *)file; /* {address, size} x entries */
    u8 *base = (u8 *)file;
    u32 first = size, i, off;
    if (file == NULL || entries <= 0) return;
    once_begin(file, size);
    for (i = 0; i < (u32)entries * 2; i++) once_claim(&h[i]);
    for (i = 0; i < (u32)entries; i++)
        if (h[2 * i] && h[2 * i + 1] && h[2 * i] - (u32)base < first) first = h[2 * i] - (u32)base;
    if (host_getenv("PORT_TRACE_MODEL")) {
        host_log("[attach] %p size %X %s entries:", file, size, table ? "table" : "list");
        for (i = 0; i < (u32)entries; i++) host_log(" %X/%X", h[2 * i] ? h[2 * i] - (u32)base : 0, h[2 * i + 1]);
        host_log("\n");
    }
    if (h[0] && table) {
        if (!once_inside((void *)h[0], h[1])) host_fatal("attachment model %p: table outside the file", file);
        once_swap32((void *)h[0], h[1]);
        for (i = 0; i < h[1] / 4; i++) {
            off = ((u32 *)h[0])[i];
            if (off && (off & 0xFF000000) == 0) once_gfx(off, 0);
        }
        if (entries > 1 && h[2]) once_claim_bytes((void *)h[2], h[3]); /* the bone table */
        if (entries > 2 && h[4]) once_claim_bytes((void *)h[4], h[5]); /* the normals */
    } else if (h[0]) {
        once_gfx(h[0] - (u32)base, 0);
    }
    for (i = (u32)entries * 8; i + 16 <= first; i += 16) {
        u32 w = i / 4, k, taken = 0;
        for (k = w; k < w + 4; k++) taken |= once_map[k >> 3] & (1u << (k & 7));
        if (!taken) port_conv_vertices(base + i, 1);
    }
}

/* Other table-9 files in attach_loadModelDl's layout (a ModelAsset header whose entry 0 is one display list; the
 * vertices after the header, by offset or from segment 1; the normals after the list): particle_loadModel
 * (game/Particle/ModelParticle) and effect_newDynModel (game/Effects/DynModel) call port_conv_attach_model(.., 0).
 * hud_initCodeEntry (game/Hud/HudOverlay) loads its code-entry keys with a table count of 1: entry 0 is converted
 * and an address, the other entries (all empty) stay as loaded, as on the N64; the header runs to the entry with
 * bit 31 of its info set. */
void port_conv_hud_key(void *file, u32 size) {
    u32 n = 1;
    if (file == NULL) return;
    while ((n + 1) * 8 <= size && !(port_be32((u8 *)file + n * 8 + 4) & 0x80000000)) n++;
    port_conv_attach_model(file, size, n + 1, 0);
}

/* ------------------------------------------------------------------ effect model slots (table 9, models 173 and up) */
/* swarm_loadModel and its variants (game/Swarm/ModelSlots): the ModelResource table ({address, size} x 4, converted by
 * rom_relocateTable): two vertex sets (unk0, unk8: the frames the game moves; the lists take them from segment 1),
 * the second display list (unk10, the textures) and the display list (unk18). Missing entries are NULL. */
void port_conv_swarm_model(void *file, u32 size, s32 entries) {
    u32 *h = (u32 *)file;
    u32 i, k;
    if (file == NULL || entries <= 0) return;
    once_begin(file, size);
    for (i = 0; i < (u32)entries * 2; i++) once_claim(&h[i]);
    for (i = 2; i < 4 && i < (u32)entries; i++)
        if (h[2 * i]) once_gfx(h[2 * i] - (u32)file, 0);
    for (i = 0; i < 2 && i < (u32)entries; i++) {
        if (h[2 * i] == 0) continue;
        if (!once_inside((void *)h[2 * i], h[2 * i + 1])) host_fatal("effect model %p: vertices outside the file", file);
        for (k = 0; k + 16 <= h[2 * i + 1]; k += 16) {
            u8 *v = (u8 *)h[2 * i] + k;
            if (!once_claim(v)) continue; /* (a unit's first word stands for the unit) */
            once_claim(v + 4);
            once_claim(v + 8);
            once_claim(v + 12);
            port_conv_vertices(v, 1);
        }
    }
}

/* ------------------------------------------------------------------ anchor sets (table 9, effect_acquireAnchorSet) */
/* game/Effects/BoneFollower: BoneAnchor records (game/Particle/AnchorEmitter): a bone index byte, three bytes of
 * padding, then the offset in bone space (three floats); the count is the size / 16. */
void port_conv_anchor_set(void *set, u32 size) {
    u32 i;
    if (set == NULL) return;
    for (i = 0; i + 16 <= size; i += 16) port_swap32((u8 *)set + i + 4, 12);
}

/* ------------------------------------------------------------------ path graph (2/25, path_load) */
/* PathGraph (game/Path/PathGraph/pathgraph.c): s16 count, s16 unk2, then count PathNodes (conker/include/structs.h,
 * 0x10 bytes: s16 x, y, z, then bytes). Loaded fresh for each level; converted once after the load. */
void port_conv_path_graph(void *graph) {
    u8 *p = (u8 *)graph;
    s32 i, count;
    if (graph == NULL) return;
    port_swap16(p, 4);
    count = *(s16 *)p;
    for (i = 0; i < count; i++) port_swap16(p + 4 + i * 0x10, 6);
}

/* ------------------------------------------------------------------ vertex morph keyframes (4/0x13/group/part/frame) */
/* One part's positions at one keyframe: s16 x, y, z per vertex. Loaded (and freed again when unused) by
 * anim_morphVertices (game/Anim/VertexMorph/vertexmorph.c), which converts each load once. */
void port_conv_morph_positions(void *positions, u32 bytes) {
    if (positions != NULL) port_swap16(positions, bytes & ~1u);
}

/* ------------------------------------------------------------------ animation tables (table 15) */
/* AnimHeader (conker/include/structs.h): {scripts, hits, reactions, reactionsSize}, offsets from the header; then
 * the ActorAnim entries ({u16 id; u16 state; s32 offset}, id 999 ends; state is the gAnimStateProcs index that
 * actor_startAnimState reads as entry[1]: left unconverted, state 0x25 read as 0x2500 and called a data address).
 * Each nonzero ActorAnim offset (from the first ActorAnim) is the animation's TimedEvent list
 * (game/Event/TimedEvent/timedevent.c: f32 time, three bytes, u8 id, s32 parameter), ended by time 999;
 * animations share lists, so each event is converted once.
 * scripts: ScriptEntry list (game/Script/ObjScript/objscript.c): {s32 offset from the first ActorAnim; u8 id; three
 *   pad bytes}, ended by offset 0. Only the offset is a word; the id is the byte at +4 (swapping the whole second
 *   word moved it to +7, so script_getScript matched no id and hung in the original's endless loop). The scripts
 *   themselves are ObjScriptCmd bytes.
 * reactions: reactionsSize bytes of Game83300AnimEntry (game/Actor/ActorMotion/actormotion.c, 0x18 bytes): u8 kind,
 *   3 pad, s32 sound, u8 unk8, pad, three {u16 anim; u8 speed; u8 flags}, 2 pad.
 * hits: HitReaction (conker/include/structs.h, 0x28 bytes), indexed by doing_hit - 1 with no count: the entries run
 *   to the next section of the table (in all of the ROM's tables with hits they end there, a whole number of
 *   entries). s32 sound at 4, s16 at 0xC, f32 at 0x14, 0x18, 0x1C, u16 flags at 0x24; the rest are bytes. */
static void conv_hit_reactions(u8 *p, u32 bytes) {
    for (; bytes >= 0x28; bytes -= 0x28, p += 0x28) {
        port_swap32(p + 0x04, 4);
        port_swap16(p + 0x0C, 2);
        port_swap32(p + 0x14, 12);
        port_swap16(p + 0x24, 2);
    }
}

static void conv_reactions(u8 *p, u32 bytes) {
    for (; bytes >= 0x18; bytes -= 0x18, p += 0x18) {
        port_swap32(p + 0x04, 4);
        port_swap16(p + 0x0A, 2);
        port_swap16(p + 0x0E, 2);
        port_swap16(p + 0x12, 2);
    }
}

/* Moves *end down to the start of a section that follows the hits. */
static void hits_bound(const u32 *h, u32 start, u32 *end) {
    if (h[1] != 0 && start > h[1] && start < *end) *end = start;
}

void port_conv_anim_table(void *data, u32 size) {
    u32 *h = (u32 *)data;
    u8 *anims = (u8 *)data + 16, *an, *ev;
    u32 hitsEnd = size;
    port_swap32(h, 16);
    if (h[0]) {
        u32 *e = (u32 *)((u8 *)data + h[0]);
        hits_bound(h, h[0], &hitsEnd);
        for (;; e += 2) {
            port_swap32(e, 4); /* the offset; the id byte and its padding stay as they are */
            if (e[0] == 0) break;
            hits_bound(h, 16 + e[0], &hitsEnd);
        }
    }
    if (h[2]) {
        if (h[2] + h[3] > size) host_fatal("animation reactions outside the table %p", data);
        conv_reactions((u8 *)data + h[2], h[3]);
        hits_bound(h, h[2], &hitsEnd);
    }
    if (h[1]) {
        if (h[1] >= hitsEnd) host_fatal("animation hits outside the table %p", data);
        conv_hit_reactions((u8 *)data + h[1], hitsEnd - h[1]);
    }
    for (an = anims;; an += 8) {
        port_swap16(an, 4); /* id and state */
        port_swap32(an + 4, 4);
        if (*(u16 *)an == 999) break;
    }
    once_begin(data, size);
    for (an = anims; *(u16 *)an != 999; an += 8) {
        if (*(s32 *)(an + 4) == 0) continue;
        for (ev = anims + *(s32 *)(an + 4);; ev += 12) {
            if (!once_inside(ev, 12)) host_fatal("animation events %p outside the table %p", (void *)ev, data);
            if (once_claim(ev)) {
                port_swap32(ev, 4);
                port_swap32(ev + 8, 4);
            }
            if (*(f32 *)ev == 999.0f) break;
        }
    }
}

/* ------------------------------------------------------------------ tasks (table 20, script_loadTask) */
/* The IdRecord header's twelve 16-bit fields. The script code and data after it stay big-endian: the interpreter
 * (port/hasm) reads them as the N64 does, 16 or 32 bits at a time. */
void port_conv_task(void *task) { port_swap16(task, 0x18); }

/* ------------------------------------------------------------------ object placements (tables 0xB and 3/0xC) */
/* ObjectSpawn (conker/include/conker/level.h), 0x44 bytes each. */
void port_conv_object_spawns(void *list, u32 bytes) {
    static const u8 halves[] = { 0x00, 0x02, 0x04, 0x06, 0x08, 0x0A, 0x2E, 0x30, 0x3E, 0x40 };
    static const u8 words[] = { 0x0C, 0x10, 0x14, 0x18, 0x20, 0x24, 0x28, 0x38 };
    u8 *p = (u8 *)list;
    u32 n, i;
    if (list == NULL) return;
    for (n = 0; n + 0x44 <= bytes; n += 0x44, p += 0x44) {
        for (i = 0; i < sizeof halves; i++) sw16_at(p, halves[i]);
        for (i = 0; i < sizeof words; i++) sw32_at(p, words[i]);
    }
}

/* ------------------------------------------------------------------ model definitions (table 17, model_loadDef) */
/* A relocated two-entry table ({data, size}: rom_relocateTable made the offsets addresses); entry 0 is the ModelDef
 * (conker/include/structs.h, 0x40 bytes); entry 1, which the game does not read, is left alone. */
void port_conv_model_def(void *table) {
    static const u8 halves[] = { 0x00, 0x02, 0x06, 0x0E, 0x10, 0x14, 0x1A, 0x1C, 0x1E, 0x20, 0x22, 0x24, 0x2A, 0x3E };
    u32 *e = (u32 *)table;
    u8 *p;
    u32 i;
    if (table == NULL || e[0] == 0) return;
    if (e[1] < 0x40) host_fatal("model definition %p: %X bytes, not 0x40", (void *)e[0], e[1]);
    p = (u8 *)e[0];
    for (i = 0; i < sizeof halves; i++) sw16_at(p, halves[i]);
    sw32_at(p, 0x34);
}

/* ------------------------------------------------------------------ cutscenes (table 6, cutscene_loadFile) */
/* A SeqFileEntry table ({data, size}: rom_relocateTable converted it and made the offsets addresses) whose entry 0
 * is the SeqFileHeader (four u16 counts: tracks, channel lists, event lists, text lists), followed by the entries
 * cutscene_start reads (game/Cutscene/Sequence/sequence.c): numTracks path-key lists (SeqPathKey: four 16-bit
 * fields); numTracks entries whose first starts the SeqTrackInfo array the game indexes by track (u16 type, two
 * bytes, s16 yOffset, s16 unk6); numChannelLists channel-key lists (SeqChannelKey: f32 value, two bytes, s16 time);
 * numEventLists event lists (SeqEvent: two bytes, s16 value, two bytes, s16 unk6); numUnkLists text lists (bytes,
 * left alone). Every element is 8 bytes; the bitmap keeps an element two entries share converted once. */
static void conv_seq_list(void *data, u32 count, const u8 *halves, u32 nhalves, int word0) {
    u8 *p = (u8 *)data;
    u32 n, i;
    if (p == NULL) return;
    for (n = 0; n < count; n++, p += 8) {
        if (!once_inside(p, 8)) host_fatal("cutscene list element %p outside its file", (void *)p);
        if (!once_claim(p)) continue;
        if (word0) port_swap32(p, 4);
        for (i = 0; i < nhalves; i++) sw16_at(p, halves[i]);
    }
}

void port_conv_cutscene(void *file, u32 size) {
    static const u8 key_halves[] = { 0, 2, 4, 6 }; /* SeqPathKey */
    static const u8 info_halves[] = { 0, 4, 6 };   /* SeqTrackInfo */
    static const u8 chan_halves[] = { 6 };         /* SeqChannelKey, after its f32 */
    static const u8 event_halves[] = { 2, 6 };     /* SeqEvent */
    u32 *e = (u32 *)file;                          /* SeqFileEntry: {data, size} */
    u16 *hdr;
    u32 tracks, chans, events, k, i;
    if (file == NULL || e[0] == 0) return;
    once_begin(file, size);
    hdr = (u16 *)e[0];
    if (!once_inside(hdr, 8)) host_fatal("cutscene header %p outside its file", (void *)hdr);
    once_claim(hdr);
    once_claim(hdr + 2);
    port_swap16(hdr, 8);
    tracks = hdr[0];
    chans = hdr[1];
    events = hdr[2];
    k = 1;
    for (i = 0; i < tracks; i++, k++) conv_seq_list((void *)e[2 * k], e[2 * k + 1] >> 3, key_halves, 4, 0);
    conv_seq_list((void *)e[2 * k], tracks, info_halves, 3, 0);
    k += tracks;
    for (i = 0; i < chans; i++, k++) conv_seq_list((void *)e[2 * k], e[2 * k + 1] >> 3, chan_halves, 1, 1);
    for (i = 0; i < events; i++, k++) conv_seq_list((void *)e[2 * k], e[2 * k + 1] >> 3, event_halves, 2, 0);
}

/* ------------------------------------------------------------------ resource tables (table 8/0, script_loadResourceTable) */
/* A relocated table ({data, size}: rom_relocateTable converted it and made the offsets addresses) whose entries 1..
 * are LoadedResource blocks (game/Script/EffectCmd/effectcmd.c): a fixup list of {s32 offset, u32 flags} pairs
 * (bit 31 of flags ends it, bits 0-27 are the byte size of the list at offset), then those lists, all s16 (unk0 and
 * the dependencies). Entry 0, which the game overwrites with the count, is left alone. */
void port_conv_resource_table(void *table, s32 count) {
    u32 *e = (u32 *)table;
    u8 *b;
    u32 size, p, last, off, bytes;
    s32 i;
    if (table == NULL) return;
    for (i = 1; i < count; i++) {
        b = (u8 *)e[2 * i];
        size = e[2 * i + 1];
        if (b == NULL) continue;
        p = 0;
        do {
            if (p + 8 > size) host_fatal("resource block %p: fixup list past its %X bytes", (void *)b, size);
            last = b[p + 4] & 0x80; /* bit 31 of the big-endian flags word */
            port_swap32(b + p, 8);
            off = *(u32 *)(b + p);
            bytes = *(u32 *)(b + p + 4) & 0x0FFFFFFF;
            if (off + bytes > size || ((off | bytes) & 1))
                host_fatal("resource block %p: list %X+%X outside its %X bytes", (void *)b, off, bytes, size);
            port_swap16(b + off, bytes);
            p += 8;
        } while (!last);
    }
}
