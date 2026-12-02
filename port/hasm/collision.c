/* C rewrites of the hand-written collision routines (game/Collision), as the game reaches them. Each follows
 * its assembly's operations in order; see port/hasm/math.c for the rules. */
#include <ultra64.h>
#include "conker/collision.h"

/* game/Collision/PropTris/proptris.s: make map `map` the one the ground and wall queries use. */
void collision_setCurMap(s32 map) {
    gCurMapTris = (MeshTri *)gMapTriTables[map];
    gCurMapTriXZBounds = (struct XZRange *)gMapTriXZBounds[map];
    gCurMapTriYBounds = (struct YRange *)gMapTriYBounds[map];
    gCurMapQuadTree = (ZoneNode *)gMapQuadTrees[map];
    gCurMapTriCount = gMapTriCounts[map];
    gCurMap = map;
}
