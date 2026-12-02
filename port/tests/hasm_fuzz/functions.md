# Hand-written routines: C rewrite against the recompiled original

`tools/miyoo/hasm-fuzz.sh <family>` builds one 32-bit ARM program per family (the port's compiler and flags for
the rewrite, port/hasm/*.c; the reference runtime's recompiled original, cut out of ~/.cache/conker-ref at build
time) and runs it on the ARM test runner. Each case gives both the same inputs (the original's in N64 layout, the
rewrite's native), runs both, and compares the results and every byte either wrote (the 256 KB arena of inputs
and outputs, the globals the test names, and for the first 32 cases of each function all of the N64 RAM outside
the original's stack). Floats are compared by bits. Families: math, collision, bones, cull, effects, script.

Code with no public entry is reached two ways (build.py): `expose` compiles a header of this folder at the end of a
rewrite file, in its translation unit and with its flags, whose wrappers give the tests the file's static functions
(expose_script_fx.h, expose_collision_query.h); `labels` includes every recompiled function of an address range, the
labels an original enters with `jr` (a return address or a frame slot set by hand), which the reference calls
indirectly. A label inside a routine is tested through the routine's entry; the last section lists where each routine
that the replays never reach is tested.

Input classes: **normal** (finite values in the range callers use), **edge** (denormals, -0, huge, inf, NaN),
**outside** (inputs outside the routine's domain: a fixed-point conversion out of range). "NaN payload" means both
sides gave a NaN and only the NaN's bits differ.

Results: 3000 cases per function, seed 0x5EEDC0DE12345678; the run's full output is kept by the maintainer.

**The reference's NaN compares.** The recompiler turns `c.ult.s` and `c.ule.s` into `<` and `<=`, which are false
when an operand is NaN; on the N64 they are true ("unordered or less"). So with NaN inputs the reference can leave a
test where the N64 (and the rewrite, which keeps the MIPS meaning) goes on. `HASM_FUZZ_MIPS_COMPARE=1` builds the
reference with the MIPS meaning: every NaN difference in a returned value below then disappears
(view_testCylinderInView and view_getQuadViewDepth pass; math_triCubeOverlap and math_triBoxOverlap keep only NaN
payloads in the plane globals; collision_findLedge keeps only a NaN's sign in gLedgeHeight1/2, note 10;
effect_drawStarField passes; gfx_copyDlCulled's one NaN-sign case stays, note 8).

## math (port/hasm/math.c)

| Function | Original | Result | Notes |
|---|---|---|---|
| math_sin | 0x150AD78C sincos.s | PASS | inputs include the range-reduction thresholds |
| math_cos | 0x150AD780 sincos.s | PASS | |
| math_random | 0x150ADA20 rand64.s | PASS | three calls from one state; results and state |
| math_randomU8 | 0x150ADA20 (same) | PASS | the whole $v0; note 1 |
| math_randomFloat | 0x150ADA68 | PASS | |
| math_seedRandom | 0x150ADACC | PASS | |
| math_distance3D | 0x150AD9A0 | PASS | includes INT_MIN (the trapping `sub` wraps in both) |
| math_distance2D | 0x150AD960 | PASS | |
| math_cross3 | 0x150AD8B0 | PASS | out aliasing a or b |
| math_dot3 | 0x150AD900 | PASS | |
| math_length3 | 0x150AD930 | PASS | |
| math_transformPoint | 0x150A7960 | FAIL, edge only, NaN payload | note 2 |
| math_transformPointW | 0x150A7A00 | FAIL, edge only, NaN payload | note 2 |
| math_mtxMulF | 0x150A7A48 | FAIL, edge only, NaN payload | note 2; out aliasing a or b, a = b |
| math_mtxScaleF | 0x150A7CB0 | PASS | |
| math_mtxTranslateF | 0x150A7DA0 | PASS | |
| math_mtxRotateRPYF | 0x150A8050 | PASS | |
| math_mtxRotScaleF | 0x150A9B0C | PASS | |
| math_mtxIdentity | 0x150A7B80 | PASS | |
| math_mtxScale | 0x150A7C10 | PASS | note 3 |
| math_mtxTranslate | 0x150A7D00 | PASS | note 3 |
| math_mtxFToLInPlace | 0x150A9984 | PASS | note 3; count 1..4 (note 4) |
| guMtxF2L | 0x150A7790 guMtxF2L.s | PASS | note 3 |
| guMtxF2L2 | 0x151EFD00 (C: gu/mtxutil.c) | PASS | note 5 |
| guMtxIdentF | 0x150A7BC0 | PASS | |
| math_mtxRotateRPY | 0x150A7DF0 | PASS | note 3 (libultra's sinf/cosf on huge angles, NaN, inf) |

1. On the N64 the C callers compiled with the `u8` view use the whole `$v0`: IDO does not narrow a callee's
   result (game/Anim/IdleAnim/idleanim.c, `math_randomU8() % numChoices`, is a `divu` on the full register; rain.c's
   `% 500` a signed `div`; objscript.c's `fangle = math_randomU8()` an `sh` of 16 bits). Under TARGET_MIYOO the
   function returns those 32 bits as an s32 (conker/collision.h), which reproduces every one of the 74 call sites
   in 14 files; bonepointfx.c's `randomInt`, a u8 local the N64 keeps unnarrowed in a register, is an s32 there.
   The test compares the whole register.
2. Two NaN operands of an add or multiply: ARM keeps the first operand's NaN; GCC swaps the operands of some
   commutative operations, so the payload differs. Normal inputs pass.
3. A value whose fixed-point conversion (x * 65536 to s32) overflows, or NaN: the reference runtime gives
   0x7FFFFFFF (its chosen VR4300 answer), where ARM saturates (0x80000000 below, 0 for NaN). Every port/hasm file
   converts through port/include/hasm_fpconv.h (cvt_w_s, trunc_w_s, floor_w_s), which gives the reference's answer; these
   cases now pass.
4. The original is a do-while: count 0 converts 2^32 matrices (crash); the rewrite does nothing. Both callers check
   count != 0, so it is not tested.
5. The original guMtxF2L2 is ultralib's C guMtxF2L (gu/mtxutil.c built under that name): FTOFIX32 is a C cast,
   which IDO compiles as `trunc.w.s`, so it truncates; the hand-written guMtxF2L rounds (`cvt.w.s`). The rewrite
   rounded in both and differed in the low bit of most fractions; guMtxF2L2 now truncates (trunc_w_s).

## collision (collision.c, collision_query.c, collision_rays.c, collision_walls.c)

| Function | Original | Result | Notes |
|---|---|---|---|
| collision_setCurMap | 0x150A49F4 proptris.s | PASS | |
| math_triCubeOverlap | 0x150AAA20 tricube.s | FAIL, edge only (NaN) | private convention: triangle in $f23..$f31, half sizes in $f0..$f2; note 6 |
| math_triBoxOverlap | 0x150AAD98 triboxoverlap.s | FAIL, edge only (NaN) | Tri3f by value ($a0..$a3, stack); note 6 |
| collision_getTriHeightAt | 0x150A3FC4 groundquery.s | PASS | triVerts and tri forms, packed Vec3s, zero vertices |
| D_150A4AF4 | 0x150A4AF4 proptris.s | PASS | collision_gatherGroundTris (0x150A3A70) with gMeshBuilt 0: .L150A4A94 and its loop D_150A4AF4 test every triangle of the current map (0..64 of them, a quarter of the cases with every one over the point: the 40-candidate limit), into the shared tail; writes gGroundCandidates |
| collision_gatherGroundTris | 0x150A3A70 | needs state (the quadtree walk) | the current map's zone tree (gCurMapQuadTree) and its leaf streams, D_800D3584; with gMeshBuilt 0 it is the D_150A4AF4 case |
| collision_gatherPropGroundTris | 0x150A43E0 | needs state | db_Object_array, gObjectBlocks (transformed prop vertices), the map's triangle tables |
| collision_gatherActorGroundTris | 0x150A4FA0 | needs state | the actors' hit meshes (gModelTris, gModelTriCounts), gCurrentActorSlot |
| collision_transformPropTris | 0x150A44F0 | needs state | db_Object_array, the map's tables, gObjectBlocks, gObjectBlockDelays, gObjectIdentityMtxs, gDrawBufferIndex; the heap (allocate_memory, heap_free) |
| collision_updateActorHitMesh | 0x150A4B04 | needs state | an Actor and its model (gModelVtxRuns, gModelVtxRunCounts, gModelVertexCounts, gModelTris); the heap |
| func_150A6538 | 0x150A6538 propquery.s | PASS | no caller; static in collision_query.c (expose). A synthetic db_Object_array of 0..40 WorldObjects (position, status, radii, inactive), any group, any far corner; gSurfSetA/B and the group count. Note 9 |
| collision_findPropsInBox, collision_findPropsAt, collision_findPropsBelow | 0x150A6568, 0x150A6500, 0x150A64C8 | not on their own | the func_150A6538 case runs collision_findPropsInBox on both sides; the other two are wrappers like it |
| func_150A6760 | 0x150A6760 | needs state | gViewCameraZones, gCurMapQuadTree, the zone code tree (gBitmapCodeTree, D_800BE5D0/4) |
| collision_castRayWorld | 0x150AC9C0 rayworld.s | needs state | the map and its zone tree, gMeshTriMaterials, db_Object_array, gObjectBlocks; calls collision_selectMap, collision_transformPropTris |
| collision_findLedge | 0x150AC3E4 wallcollide.s | FAIL, edge only (NaN) | a synthetic map (0 or 1): with its ledge test func_150AC480 and the labels func_150AC5FC, func_150AC694, func_150AC738, func_150AC964, the tree walk and the triangle stream; note 10 |
| collision_resolveMapWalls | 0x150AB1F0 wallcollide.s | needs state | the findLedge case's map would do for maps 0 and 1; props (map 2) and the actors' hit meshes (map 3), gWorldObjectContacts, collision_transformPropTris |

6. A NaN in the triangle: the original answers 1 (apart), the rewrite 0 (overlap) and stores the plane; first
   failing input (math_triCubeOverlap, case 123): v0 = v1 = (9.86e-32, 245.559692, NaN 7FC12345), v2 = (-0.856970429,
   0.954688549, 1e38), half sizes 1.14322674 171.358749 31.5435581, ratios 149.890427 27.5916901. This is the
   reference's NaN compare (above): with HASM_FUZZ_MIPS_COMPARE=1 only NaN payloads in gTriPlane* differ. The
   map's triangles come from s16 vertices, so only a NaN actor position would reach this. Normal inputs pass.
9. The reference has no function at 0x150A6538: nothing calls it, so the recompiler left it inside collision_findPropsAt's
   function. The original's side runs the routine's body instead: collision_findPropsInBox (0x150A6568) with $a0..$a3 as
   they came, -10000 and 20000 at $sp + 0x18 and 0x1C (which func_150A6538 stores in its 0x20-byte frame) and, at
   $sp + 0x10 and 0x14, the two words it never sets (the rewrite takes them as ix and iz).
10. The map: a zone tree of a root and two leaves (the second one away from the actor, so the walk goes past it), its
   stream of byte deltas and halfword indices (some repeated: tested once), 1..40 triangles (two thirds floors about 64
   above the actor, flat or sloped, a tenth with an edge along x or z or a short one, or degenerate), their bounds and
   materials (most with the 0x0E000000 mask); the actor in movement_obj[0..24] (type 0 or 44, whose sizes are fixed),
   moving up in some cases (no test). actor_computeSize, math_atan2 and math_acosLookup are the game's C on both sides;
   math_setTestBox is copied into the test, because tribox.c defines the test box globals, which stay at their N64
   addresses here. The rewrite finds a ledge in 616 of the 3000 cases (every test of func_150AC480 passed, the store
   of func_150AC964). 10 edge cases fail: a NaN target y, where the reference's compares (c.ult) give up and the
   rewrite stores a ledge; with HASM_FUZZ_MIPS_COMPARE=1 only the sign of the NaN in gLedgeHeight1/2 differs (NaN
   payload, note 2). Normal inputs pass.

## bones (bones.c)

| Function | Original | Result | Notes |
|---|---|---|---|
| anim_copyRootMtx | 0x150A81A0 bonemtxstate.s | PASS | and the cursor store through gAnimMtxCursorPtr |
| anim_buildBoneMatrices | 0x150A81D0 bonematrices.s | needs state | an AnimInstance with a ROM animation (header, the bit-stream frames in frameBuf), the model's bone table (big-endian), the command list; its remap handlers call game code (func_15036CE8, aim_updateByType, ...) |

## cull (cull.c)

| Function | Original | Result | Notes |
|---|---|---|---|
| view_getQuadViewDepth | 0x150A6210 quadinview.s | FAIL, edge and outside only (NaN) | note 7 |
| view_testCylinderInView | 0x150A6360 cylinderinview.s | FAIL, edge only (NaN) | note 7 |
| gfx_copyDlCulled | 0x150A50C0 culldl.s | FAIL, 1 edge case (NaN sign) | random lists of G_VTX (1..32), G_TRI1, G_LOADBLOCK and other commands, both vertex address forms; note 8. Its labels run in every case: func_150A5174 (the command loop), func_150A515C (a G_TRI1 kept), func_150A5198 (the copy) and func_150A52F4 (cullleveldl.s, the end of a G_VTX's vertex classification, cull_classifyVertices) |
| gfx_copyLevelDlCulled | 0x150A5378 cullleveldl.s | needs state | the level's display lists and zone tree (gCurMapQuadTree, gCurMapTris), gShadowFaceFlags, D_8009F690, the view globals |
| func_150183D0 | 0x150183D0 codetree.s | needs state | a zone bitmap from the level and the heap (allocate_memory) for the tree; writes gBitmapCodeTree, D_800BE5D0/4 |

7. A NaN in the view matrix or the extents: the original leaves at a side-plane test (`c.ule.s` + `bc1f`, which
   the reference makes `<=`), the rewrite goes on as the N64 would. view_getQuadViewDepth case 106 (m[1][0] =
   NaN 7FC12345): original 0, rewrite 186; view_testCylinderInView case 68: original -861, rewrite 0. The 142
   outside cases of view_getQuadViewDepth are the same compare: a NaN view x or y, where the reference returns 0 and
   the rewrite converts the depth (0x7FFFFFFF, the reference's own answer for it; before hasm_fpconv.h the ARM conversion
   gave 0 and hid it). With HASM_FUZZ_MIPS_COMPARE=1 both pass. Normal inputs pass.
8. View matrix entries m[1][0] = -NaN (FFC00000) and m[3][0] = +NaN (7FC00000): gCullVtxFlags byte 0 of every
   vertex (the sign of view x) is 1 in the original, 0 in the rewrite: two NaNs meet in an add and the operand
   order picks the sign (note 2). Case 2221; the triangles kept are the same.

## effects (script_fx.c)

The wave routines get 1..48 vertices (a tenth of the cases up to 600), s16 positions near the limits (the sum wraps),
dst = src in a tenth, weights of 0, -0 and below 0 (modes with a weight stop advancing after one), amplitudes up to
3e9 (the conversion out of range), any phase (also above 12 bits) and speed, the mode-1 colours in the parameters or
apart. Vertices, parameters, phases and angles are written in each side's layout; gCosTable is the N64's.

| Function | Original | Result | Notes |
|---|---|---|---|
| prop_waveVerticesWeighted | 0x150A6FA0 wavevertices.s | PASS | with its labels func_150A7068, func_150A7080 |
| prop_waveVertices | 0x150A70C0 | PASS | func_150A717C |
| prop_waveVerticesMode1 | 0x150A71C8 | PASS | func_150A72B4 |
| prop_waveVerticesMode1Weighted | 0x150A7360 | PASS | func_150A745C, func_150A74CC |
| prop_waveVerticesMode2Weighted | 0x150A751C | PASS | the cosine subroutine func_150A76F0 and the labels it returns to, D_150A75BC, D_150A75F0, D_150A760C, D_150A7624, D_150A763C, D_150A7654; func_150A769C |
| libc_fillBytes | 0x150A7770 fillbytes.s | PASS | 1..6000 bytes at any alignment, any value word; note 11 |
| colourfb_toGreyscale | 0x150B1DB0 greyscale.s | PASS | start 8-aligned (ld/sd), any end (a partial last step writes past it), end at or before start (one step) |
| effect_drawStarField | 0x150FB4C0 starfield.s | FAIL, edge only (NaN) | note 12 |

11. A count of 0 runs on through memory in the wave routines and libc_fillBytes (do-while loops); the wave routines'
   callers (game/Prop/WaveDeformer) pass an object's vertex count. Not tested.
12. The 0x1F40 stars at gSkyData: up to 600 of them set (60% near the view's forward axis), the others at 0, which
   w = 0 leaves out; a projection made of a camera rotation (x and y columns scaled, w the forward axis), one of two
   views, gfx 16- or 8-aligned (the G_NOOP before and after). The rewrite drew 502,558 stars in the 3000 cases. The
   94 failing edge cases have a NaN or infinity in a star's coordinate, the matrix's x or y column or the view: the
   reference's c.ult (x and y against the view's width and height) leaves the star out where the rewrite and the
   N64 draw it; with HASM_FUZZ_MIPS_COMPARE=1 all pass. The w column stays finite: a NaN w would let every star at
   0 through on the rewrite's side and not on the reference's, more than the arena holds.

## script (script_fx.c)

The interpreter's native routines (D_800886A4) take the interpreter's stack pointer ($a0: the pushed words, the last
pushed first) and return a word, which the interpreter stores (sw: the low word is compared). The rewrite's are static:
the test calls them through its table sScriptNatives (expose_script_fx.h), and the original's address is read from
D_800886A4 in the N64 RAM, so the two tables are checked against each other. Inputs: words mostly small, some around
the timers' thresholds and the zero divisor (-3..3), full-range and limit values (edge); gFrameSteps (a byte) 0..4 or
any; for the random one the state (the original's at 0x800885B0, the rewrite's in math.c) and the state after.

| Function | Original | Result | Notes |
|---|---|---|---|
| func_150AE194 | 0x150AE194 scriptinterp.s | PASS | D_800886A4[7]: math_random() % rec[0] (divu; 0 gives the dividend) |
| func_150AE1B0 | 0x150AE1B0 | PASS | [8]: gFrameSteps (lbu) |
| func_150AE1F4 | 0x150AE1F4 | PASS | [9]: the count-up timer step (the replays reach it) |
| func_150AE234 | 0x150AE234 | PASS | [10]: the count-down timer step (the replays reach it) |
| func_150AE1C0 | 0x150AE1C0 | PASS | [11]: 16.16 product (dmult, dsrlv 16) |
| func_150AE1DC | 0x150AE1DC | PASS | [12]: 16.16 quotient (dsll 16, ddiv; a zero divisor) |

## The routines the replays never reach

The 40 of ("Rewritten but not reached"), and where each is tested:

| Family | Routines | Tested by |
|---|---|---|
| Collision | D_150A4AF4 | D_150A4AF4 (collision_gatherGroundTris with gMeshBuilt 0): PASS |
| | func_150A6538 | func_150A6538: PASS |
| | func_150AC480, func_150AC5FC, func_150AC694, func_150AC738, func_150AC964 | collision_findLedge: normal inputs PASS (note 10) |
| Maths | math_mtxScale, math_seedRandom | their own cases: PASS |
| Display-list culling | gfx_copyDlCulled, func_150A515C, func_150A5174, func_150A5198, func_150A52F4 | gfx_copyDlCulled (the labels inside it): 1 NaN-sign edge case (note 8) |
| Effects | prop_waveVerticesWeighted, func_150A7068, func_150A7080, prop_waveVertices, func_150A717C, prop_waveVerticesMode1, func_150A72B4, prop_waveVerticesMode1Weighted, func_150A745C, func_150A74CC, prop_waveVerticesMode2Weighted, D_150A75BC, D_150A75F0, D_150A760C, D_150A7624, D_150A763C, D_150A7654, func_150A769C, func_150A76F0 | the five wave routines (labels inside them): PASS |
| | libc_fillBytes, colourfb_toGreyscale | their own cases: PASS |
| | effect_drawStarField | its own cases: normal inputs PASS (note 12) |
| Script | func_150AE194, func_150AE1B0, func_150AE1C0, func_150AE1DC | their own cases: PASS |

## What the state-dependent ones need

All of them read the level (map triangles, zone tree, object array) or an actor's model and animation. Two ways:
- **A recorded call**: hook the routine in the reference runtime at a frame of a level (the intro reaches the
  first level), save its arguments and the RAM it reads (RT_RAMDUMP gives all of it), and replay that call into the
  original and the rewrite. The rewrite needs the same state in native layout: the port's own loaders
  (port/platform/conv_game.c) convert the map, model and object data, so the practical form is the port's RAM at
  the same frame (or the conversion applied to the reference dump).
- **A replay**: run both runtimes to the same frame (they already match frame for frame through the intro) and
  compare each call's outputs as they happen.
