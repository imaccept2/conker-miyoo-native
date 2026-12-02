/* Level tables of ROM table 3/0xC (the per-level files) that the game reads as native structures: each routine
 * swaps the multi-byte fields of one table, named from the structure's definition in conker/include, right after
 * the game loads it (the call sites are under TARGET_MIYOO). */
#include "port.h"
#include "structs.h"

/* ------------------------------------------------------------------ spawn points (3/0xC/level/6) */
/* SpawnPoint (structs.h), 0x18 bytes each: s16 pos[3], two bytes, Vec3f cameraEye, four bytes. Loaded by
 * player_loadSpawnPoints (game/Player/SpawnLoad/spawnload.c); its fallback table is built natively. */
void port_conv_spawn_points(void *table, u32 bytes) {
    u8 *p = (u8 *)table;
    u32 n;
    if (p == NULL) return;
    for (n = 0; n + sizeof(SpawnPoint) <= bytes; n += sizeof(SpawnPoint), p += sizeof(SpawnPoint)) {
        port_swap16(p + 0x00, 6);  /* pos */
        port_swap32(p + 0x08, 12); /* cameraEye */
    }
}

/* ------------------------------------------------------------------ aim points (3/0xC/level/3) */
/* AimPointDef (structs.h), 0x18 bytes each: six f32. Loaded by aim_loadPoints (game/Aim/AimPoints/aimpoints.c). */
void port_conv_aim_points(void *table, u32 bytes) {
    if (table != NULL) port_swap32(table, bytes / sizeof(AimPointDef) * sizeof(AimPointDef));
}

/* ------------------------------------------------------------------ link groups (3/0xC/level/4) */
/* ObjGroup (structs.h), 0x18 bytes each: s16, u16, s32, u16 members[8]. Loaded by player_loadLinkGroups
 * (game/Player/StatsInit/statsinit.c). */
void port_conv_link_groups(void *table, u32 bytes) {
    u8 *p = (u8 *)table;
    u32 n;
    if (p == NULL) return;
    for (n = 0; n + sizeof(ObjGroup) <= bytes; n += sizeof(ObjGroup), p += sizeof(ObjGroup)) {
        port_swap16(p + 0x00, 4);  /* unk0, count */
        port_swap32(p + 0x04, 4);  /* unk4 */
        port_swap16(p + 0x08, 16); /* members */
    }
}

/* ------------------------------------------------------------------ trigger zones (3/0xC/level/5) */
/* TriggerZone (structs.h), 0x34 bytes each: six s16, two f32, four bytes, three u32 (the game reads them as words),
 * four f32. Loaded by zone_loadObjects (game/Zone/ZoneBounds/zonebounds.c). */
void port_conv_trigger_zones(void *table, u32 bytes) {
    u8 *p = (u8 *)table;
    u32 n;
    if (p == NULL) return;
    for (n = 0; n + sizeof(TriggerZone) <= bytes; n += sizeof(TriggerZone), p += sizeof(TriggerZone)) {
        port_swap16(p + 0x00, 12); /* x, y, z, xSize, ySize, zSize */
        port_swap32(p + 0x0C, 8);  /* pitch, yaw */
        port_swap32(p + 0x18, 28); /* data1..3, sinPitch, cosPitch, sinYaw, cosYaw */
    }
}

/* ------------------------------------------------------------------ camera poses (3/0xC/level/8) */
/* CamPose (structs.h), 0x18 bytes each: s16 x, y, z, six bytes (not read), three f32. Loaded by camera_initViews
 * (game/Camera/CameraViews/cameraviews.c). */
void port_conv_camera_poses(void *table, u32 bytes) {
    u8 *p = (u8 *)table;
    u32 n;
    if (p == NULL) return;
    for (n = 0; n + sizeof(CamPose) <= bytes; n += sizeof(CamPose), p += sizeof(CamPose)) {
        port_swap16(p + 0x00, 6);  /* x, y, z */
        port_swap32(p + 0x0C, 12); /* unkC, unk10, unk14 */
    }
}

/* ------------------------------------------------------------------ cylinder sets (3/0xC/level/9) */
/* BoundCylinderSet (structs.h, 8 bytes: the file offset of its cylinders, u16 count, u16 id), ended by offset 0;
 * then the BoundCylinder arrays (five 16-bit fields each). Loaded by collision_loadCylinderSets
 * (game/Collision/CylinderSets/cylindersets.c), which then makes the offsets addresses. */
void port_conv_cylinder_sets(void *table, u32 bytes) {
    u8 *p = (u8 *)table;
    u32 n, off, count;
    if (p == NULL) return;
    for (n = 0; n + sizeof(BoundCylinderSet) <= bytes; n += sizeof(BoundCylinderSet)) {
        port_swap32(p + n, 4);
        port_swap16(p + n + 4, 4);
        if (*(u32 *)(p + n) == 0) break;
    }
    for (n = 0; n + sizeof(BoundCylinderSet) <= bytes && (off = *(u32 *)(p + n)) != 0; n += sizeof(BoundCylinderSet)) {
        count = *(u16 *)(p + n + 4);
        if (off + count * sizeof(BoundCylinder) > bytes) host_fatal("cylinder set %u outside its table", n / 8);
        port_swap16(p + off, count * sizeof(BoundCylinder));
    }
}

/* ------------------------------------------------------------------ particle slot resources (3/0xC/level/10) */
/* ParticleResource (structs.h): u16 id, u16 flags. Loaded into gParticleSlotResources by light_initParticleSlots
 * (game_38050.c). */
void port_conv_particle_resources(void *table, u32 bytes) {
    if (table != NULL) port_swap16(table, bytes & ~1u);
}

/* ------------------------------------------------------------------ spawn paths (2/0x10/level) */
/* `entries` PathTableEntry {s32 offset, s32 count} (game/Level/SpawnTable/spawntable.c), one per level spawn record,
 * then the paths they name: `count` PathPoint (structs.h: four 16-bit fields) at `offset` from the table. Loaded by
 * level_allocSpawnPaths; records may share a path, which is converted once. */
void port_conv_spawn_paths(void *table, u32 bytes, u32 entries) {
    s32 *e = (s32 *)table;
    u32 i, k;
    if (e == NULL) return;
    if (entries * 8 > bytes) entries = bytes / 8; /* the game would read past the table: not converted */
    port_swap32(e, entries * 8);
    for (i = 0; i < entries; i++) {
        if (e[2 * i] == 0) continue;
        for (k = 0; k < i && e[2 * k] != e[2 * i]; k++) {
        }
        if (k < i) continue;
        if ((u32)e[2 * i] + (u32)e[2 * i + 1] * sizeof(PathPoint) > bytes)
            host_fatal("spawn path %u outside its table %p", i, table);
        port_swap16((u8 *)table + e[2 * i], e[2 * i + 1] * sizeof(PathPoint));
    }
}

/* ------------------------------------------------------------------ spawn records (ROM D_1A33F0.., 2/0xE/level) */
/* SpawnRecord (structs.h), 0x30 bytes each: the base records read from the ROM, then the level's own. Converted by
 * level_loadSpawnTable (game/Level/SpawnTable/spawntable.c) once both are loaded. */
void port_conv_spawn_records(void *table, u32 bytes) {
    static const u8 halves[] = { 0x00, 0x06, 0x08, 0x0A, 0x14, 0x2A, 0x2C }; /* flags, x, y, z, unk14, unk2A, unk2C */
    static const u8 words[] = { 0x18, 0x20, 0x24 };                         /* objFlags, xz_scale, y_scale */
    u8 *p = (u8 *)table;
    u32 n, i;
    if (p == NULL) return;
    for (n = 0; n + sizeof(SpawnRecord) <= bytes; n += sizeof(SpawnRecord), p += sizeof(SpawnRecord)) {
        for (i = 0; i < sizeof halves; i++) port_swap16(p + halves[i], 2);
        for (i = 0; i < sizeof words; i++) port_swap32(p + words[i], 4);
    }
}
