# Strand hair

`Plugins/Hair/` is a proof of concept for strand hair: grooms made of individual curves, a level of detail that removes
strands and vertices continuously, and a guide set sized for simulation that follows the view. It is a plugin beside
`Plugins/ProceduralWind/` and is expected to be reworked. Everything is in namespace `org::hair`.

The full development record (step-by-step measurements) is in git history before this rewrite: `git show 234ca86b:docs/hair.md`.

Two libraries:

- `HairCore`: offline half, static, no device or renderer dependency. Imports a groom, builds the GPU arrays, reads and
  writes `.groom`. `HairCoreTests` checks it (one executable, no framework).
- `HairModule`: renderer half ([Runtime](#runtime)), an ORG module: it reaches its host only through OpenRenderGraph and
  ORGModuleServices (`org::modules` services, shader interfaces, `ModuleBindings`) and the scene through `IHairSceneSource`.
  `Plugins/Hair/` is self-contained (the ORG-Hair submodule); BasicRenderer's binding of it (scene source, binding
  table, shadow caster adapter) is `BrHairIntegration` in [`BasicRenderer/src/Integrations/Hair/`](../BasicRenderer/src/Integrations/Hair), with its interface HLSL in [`BasicRenderer/shaders/host/hair/`](../BasicRenderer/shaders/host/hair), which
  the demo links as `BasicRenderer::HairPlugin`. `HairModuleBoundaryAudit` fails if the module includes a host header, names
  a `Builtin::` resource or links a host library. Loads grooms, attaches them to scene entities, uploads them, and every
  frame: selects LOD per cluster for the main view, simulates guides (when `hair.sim` is on) for grooms the view shows,
  evaluates the selected strands into a pool, rasterizes them into a hair visibility target and brings that into the
  frame by one of two paths. `BasicRendererDemo` registers it; SARP's renderer host does not.

**Two render paths, `hair.render {path}`:**

- **Surface path** (default): hair is an opaque surface with a placeholder material. [The resolve](#the-resolve) writes
  surface record, depth and motion vector for every hair pixel, so deferred shading, shadow receiving and the upscaler
  treat it as geometry. A strand thinner than a pixel is written into a one-pixel footprint with probability equal to its
  coverage ([The rasterizer](#the-rasterizer)); the upscaler integrates it. Hair casts no shadow on this path.
- **Layered path**: keeps a pixel's three nearest strands plus the summed coverage of all, lights every drawn strand
  vertex with hair's own light loop and Marschner-style BSDF, and blends the layers over the lit frame
  ([The layered path](#the-layered-path)). Nothing is accepted at random; hair is not in the frame's surface data; only
  pixels hair mostly covers take its depth and motion vector. Hair shadows itself and multiply scatters through a
  per-groom density volume ([The density volume](#the-density-volume)), and is drawn into the sun's virtual shadow map
  ([Shadow casting](#shadow-casting)). Spot/point lights get no shadow from hair.

Strands follow their roots rigidly unless simulation is on (`hair.sim {enabled}`, off by default): guides are simulated
on the GPU, collide with spheres, capsules and mesh fields, and the other strands follow them. The count of guides
simulated follows on-screen size; a groom no view shows is not simulated ([Simulation LOD](#simulation-lod)).

POC limits: a whole groom is held in memory and on the GPU; no paging, streaming or culling hierarchy; hair does not
collide with hair (the [collective grid](#collective-grid-s5) only damps).

**Document map.** [Architecture and pipeline](#architecture-and-pipeline), [Data model and the `.groom` file](#data-model-and-the-groom-file),
[Commands and settings reference](#commands-and-settings-reference), [Rendering](#rendering), [Simulation](#simulation),
[Tools and validation](#tools-and-validation), [Testing methodology and traps](#testing-methodology-and-traps),
[Rejected approaches](#rejected-approaches), [Open issues](#open-issues), [Current experiments](#current-experiments),
[Units and axes](#units-and-axes), [Build and test](#build-and-test).

## Architecture and pipeline

```
procedural generator ─┐
Cem Yuksel .hair ─────┼─> GroomSource ──BuildGroom──> BuiltGroom ──SaveGroomFile──> .groom
Alembic groom ────────┘        (+ optional ScalpMesh)            <──LoadGroomFile──
```

`GroomSource` ([`GroomSource.h`](../Plugins/Hair/include/ORGHair/GroomSource.h)): polylines root to tip
(`strandPointOffsets`, `positions`, `widths` = diameters), optional per-point `colors`, optional per-strand `guideFlags`,
`groupIds`, `rootUVs`, `closestGuides`, `closestGuideWeights` (empty or one per strand), and an optional rig
([Ties, bundles and braids](#ties-bundles-and-braids-s7)). `ValidateGroomSource` checks sizes, at least 2 points per
strand, closest-guide indices are strand indices or -1.

### Importers

| Source | Entry point | Notes |
|---|---|---|
| Procedural | `GenerateGroomOnSphereCap`, `GenerateGroomOnTriangles` (`ProceduralGroom.h`) | Test fixtures: straight/wavy/curly along the normal, plus `ponytail` and `braid` styles with rigs. `droop` > 0 (default 0) pulls growth toward `droopDirection` so strands hang, kept outside the sphere (1-5% of radius above it) and outside `obstacles` (capsules/spheres); waves/curls carry their frame along a drooping strand. `exit_degrees` < 90 + `comb` lays strands along the surface. Strand `i` depends only on `(seed, i)`. Fills no optional array. `ProceduralGroomProblem` names settings no groom can be made from (a braid needs `braid_length` and `braid_period` above 0, a `tuft_length` shorter than the braid, at most 32 ties); `hair.load` fails with its text. |
| Cem Yuksel `.hair` | `LoadHairFile` (`HairFileReader.h`) | Positions/thickness kept in file units and axes; per-point colour kept, transparency dropped. Strict: zero-segment strand or non-finite value rejects the file. Models are not in the repo. |
| Alembic | `LoadAlembicGroom` (`AlembicGroomReader.h`) | UE groom schema, below. |

**Alembic.** Reads every `ICurves` at its first sample, applies parent transforms, appends in traversal order. Cubic /
variable-order curves use the control vertices as the polyline (basis not evaluated). Widths from `groom_width`, else the
schema's width, else 1 cm; converted to metres, not scaled by parent transforms. Per-strand attributes `groom_guide`,
`groom_group_id`, `groom_root_uv`, `groom_closest_guides`, `groom_guide_weights` come from the curves object or the
nearest parent transform; one value per object, per curve or per point (told apart by count; any integer type, 32/64-bit
floats, scalar/array/indexed geom param); a count that fits none is an error naming object and attribute. Closest guides
are kept only with `groom_guide_weights`; values are `groom_id` if the file has it, else curve indices; unresolved -> -1.
Attributes authored by some objects only: others get 0. Curves with < 2 points are skipped (`skippedStrandCount`). Not
read: `groom_color`, later samples, periodicity, basis; `groom_version_*` reported only. Errors: missing file, not an
Ogawa archive (built without HDF5), no curves, malformed attributes. Alembic/Imath come from vcpkg, linked by `HairCore`
(private) and tests; listed in both BasicRenderer's and SARP's `vcpkg.json` (`renderer-host` feature).

### Builder

`BuildGroom(GroomSource, optional ScalpMesh, GroomBuildSettings) -> BuiltGroom` ([`GroomBuilder.h`](../Plugins/Hair/include/ORGHair/GroomBuilder.h),
[`GroomBuilder.cpp`](../Plugins/Hair/src/GroomBuilder.cpp)); deterministic. Stages:

1. **Check inputs** (`ValidateGroomSource`, >= 1 strand, finite values, settings in range, well-formed scalp).
2. **Rank** (`RankStrands`): greedy farthest-point ordering of roots so any prefix covers roots evenly; `guideFlags` strands first.
3. **Cluster**: split in half along the widest axis of a 6-D feature (root position, tip-minus-root times `clusterShapeWeight` 0.5) until <= `HAIR_MAX_STRANDS_PER_CLUSTER` (64); clusters of 32-64 for larger grooms. Strands rank-sorted within a cluster.
4. **Guide-capable set and levels**: first `maxGuideCount` ranks (default 4096). Level `j` ends at rank `guideLevelBase * 4^j` (base 64): 64, 192, 768, 3072 guides. Of a free tie's strands (S7) only the flagged ones are guides, or without flags the first 32 by rank; they take the first ranks, and the tie's other strands follow them. They are all in level 0 on top of its 64, so every level's end moves by their count and loose hair has guides of its own at every level.
5. **Guide bindings**: level 0 has no parents; others bind to up to 3 nearest roots of the level directly below, inverse-distance weights.
6. **Per cluster**: vertex level `k` = largest any strand needs (one segment per `maxSegmentAngleRadians` 0.35 of turning, never more than the source has), clamped to `[minVertexLevel 3, maxVertexLevel 5]` (format allows `HAIR_MAX_VERTEX_LEVEL` 10); resample every strand to `2^k+1` points by arc length (`ResampleStrand`, root and tip the source's); strand record (point offset, rank, widest diameter, cluster, guides; a guide-capable strand binds itself weight 1; others use authored closest guides if all are guide-capable with finite non-negative weights, else the 3 nearest guide-capable roots); root binding (with scalp: nearest triangle, barycentrics, 4 largest skin influences, normal and tangent; without: joint 0 weight 1 and a frame from the strand's root direction); bounds (box and sphere of resampled centrelines, width excluded) and 16-bit-per-axis quantization; aggregate.
7. **Guides' own geometry and binding by shape** (defaults): each guide is its source strand smoothed and resampled (`guideSegmentsPerTurn` 6, `guideMinSegments` 8, `guideSmoothing` 4 Laplacian passes; 0 segments per turn = the guide is its strand bit for bit), stored in `guideRestPoints`/`guidePointCounts`; `guideSelectShapeWeight` 0 = guides are the first ranks by roots alone (above 0 and with no flagged guides: farthest-point sampling in (root, weight x shape)); `guideBindShape` 1 = render strands bind to the 3 guides nearest in (root, shape) space. Render strands skin to guides with their own geometry (`HAIR_SIM_FLAG_OWN_GUIDES`), so no drawn strand counts as a guide in metrics. Details: [Guide geometry and shape binding](#guide-geometry-and-shape-binding).
8. **Rod rest state, variation, rig** are applied at build/load ([The rod solver](#the-rod-solver), [Variation](#variation-s6), [Ties, bundles and braids](#ties-bundles-and-braids-s7)).

Source colours, group ids and root UVs are not carried into the built groom.

### Runtime

| Piece | File | Role |
|---|---|---|
| `HairRuntime` | `HairRuntime.h`, `src/HairRuntime.cpp` | Owns assets, instances, GPU buffers; one per application, shared by all frame graphs. `UpdateFrame` (called from the root-check pass's `Update`) is the plugin's per-frame CPU work. |
| `HairExtension` | `HairExtension.h` | `org::IRenderGraphExtension` adding the hair passes; also a writer of the virtual shadow map (`vsm::IWriter`, through `BrHairExtension`). |
| `RegisterHairCommands` | `HairCommands.h` | Control commands for the control pipe and C# scenarios. |

```cpp
const auto hairRuntime = std::make_shared<org::hair::HairRuntime>();
recipe.AddExtension("Hair", [hairRuntime] { return std::make_unique<org::hair::HairExtension>(hairRuntime); },
    br::render::kVisibilityEpoch);
renderer.Initialize(hwnd, width, height, std::move(recipe));
hairRuntime->Initialize(renderer);                      // the scene hook
org::hair::RegisterHairCommands(commands, hairRuntime);
// ... hairRuntime->Shutdown() before renderer.Cleanup().
```

**Raster only.** The path-traced recipe drops every recipe extension (`MakePathTracedRecipe`): in path-tracing mode the hair
passes do not exist and `hair.stats` `frames` stands still. Path tracing is the default where supported: start with
`SARP_RT_PATH_TRACING=0` or turn `enablePathTracing` off.

### Attachment

An instance is one asset on one scene entity; the groom's rest space is the entity's mesh space. `hair.attach` leaves it
`pending`; the next scene update finds the entity (itself if it has meshes, else its first child that has; a model's root
names its first part) and the instance becomes `attached` or `failed` with a reason. An entity the renderer does not draw
this frame is skipped.

| Mode | When | A root follows |
|---|---|---|
| `rigid` | no `bone`, entity has no skeleton or groom has no skin bindings | the entity's model matrix |
| `bone` | `bone` names a skeleton joint (glTF importer names bones `<node name>#node_<index>`; the node name alone is accepted) | that joint's skin matrix, then the model matrix |
| `per_root` | no `bone`, skinned entity, groom built with a scalp mesh | blend of the root's four joints (`HairRootBinding`), then the model matrix |

Renderer `Mesh` keeps no CPU vertices/skin weights after upload. A model whose file was named with `hair.mesh_proxy` before
loading keeps a decimated collision proxy with skin weights (`Extensions/MeshCollisionProxy.h`); `hair.load {scalp: {source,...}}`
builds the groom with it as `ScalpMesh`, fits the groom and binds roots to joints, and the instance attaches `per_root`. A
`.groom` built offline needs its scalp at its build.

### GPU data

The runtime makes the pooled buffers when the first groom loads, at fixed sizes (`HairCapacities` in `HairRuntime.h`; about
792 MB with the grid, air and contact buffers, `hair.stats` `memory` has the current figure) and never resizes them. A groom that
does not fit the asset buffers, or an instance past the instance rows, is refused with an error naming row count and
capacity. Run-time-shared buffers can run short without refusal: `Hair.VisibleClusters` and the pool buffers (dropped
clusters counted), `Hair.GuidePoints` (instance starves, follows rigidly, counted), `Hair.VolumeVoxels` (volumes coarsen).
`hair.stats` `memory.buffers` reports every buffer's capacity, use and high-water mark.

| Buffer | Row | Capacity | Written |
|---|---|---|---|
| `Hair.Clusters`, `Hair.ClusterAggregates` | cluster header, aggregate | 16,384 | per asset |
| `Hair.Strands`, `Hair.RootBindings` | strand record, root binding | 262,144 | per asset |
| `Hair.GuideBindings`, `Hair.GuideStrandIndices` | | 65,536 | per asset |
| `Hair.Points` | `HairPackedPoint` | 8,388,608 | per asset |
| `Hair.GuidePointRanges` | `HairGuidePointRange` | 65,536 | per asset |
| `Hair.GuideRodRest`, `Hair.GuideRestPoints` | rod rest, guides' own rest points | 1,048,576 | per asset |
| `Hair.Instances` | `HairInstanceGPU` (**256 B**, `static_assert` in `HairRuntimeGPUTypes.h`) | 1,024 | when a row changes |
| `Hair.FrameState`, `Hair.SimFrame` | `HairFrameGPU` (192 B), `HairSimFrameGPU` (208 B) | 1 | every frame |
| `Hair.Counters` | `uint` | see `HairRuntimeGPUTypes.h` | reset by upload each frame; written by passes |
| `Hair.VisibleClusters` | `HairVisibleCluster` (48 B) | 65,535 | select |
| `Hair.PoolVertices`, `Hair.PoolSegmentIds`, `Hair.PoolColors`, `Hair.ShadeList` | | 4,194,304 each | evaluate / rasterizer marks + shade / shade-list |
| `Hair.RasterItems`, `Hair.PoolLate`, `Hair.RasterArgs`, `Hair.ClusterState` | culled rasterizer | 8,388,608 / 4,194,304 / 4 / 1,048,576 | classify, select |
| `Hair.Volumes`, `Hair.VolumeVoxels`, `Hair.ScatterTables` | `HairVolumeGPU` (80 B), `uint`, `HairScatterRow` | 1,024; 2,097,152; 16/instance | voxelize; material change |
| `Hair.ShadowClusters`, `Hair.ShadowClusterMasks`, `Hair.ShadowPoolVertices`, `Hair.ShadowPoolSegmentIds` | shadow view's list and pool | 65,535; 1,048,576 | shadow select/evaluate |
| `Hair.GuidePoints` | `HairGuidePoint` (80 B) | 1,048,576 | simulate, guide-level; lent to simulated instances |
| `Hair.GuideFrames` | `float4` x2 per guide row | 2 per row | simulate, guide-level (rod/cosserat) |
| `Hair.SimScratch` | `float4`; `HAIR_ROD_SCRATCH_STRIDE` (13, 208 B; rows 9-11 the guarded substep's kept state, 12 a field's second face) per lent row | `simScratchRows` 327,680 (65 MB) | **lent per frame** to the guides the simulate pass covers; indexed through `HairRodScratchSlot`, may move every frame |
| `Hair.SimGroups` | `HairSimGroup` (16 B) | 131,072 | per frame |
| `Hair.SplitThreads`, `Hair.SplitThreads3`, `Hair.SplitGroups`, `Hair.SplitRounds`, `Hair.SplitArgs0/1`, `Hair.SplitLists` | S15a's split kernels: a guide's thread state (51 `uint` and two `float3`), a group's record (`HAIR_SPLIT_RECORD_WORDS(64)`), parts read back, the rounds' arguments and group lists | `splitGuides` 65,536 (30 MB) | dispatch `split` |
| `Hair.SceneColliders`, `Hair.ColliderStates`, `Hair.ColliderLists` | `HairSceneColliderGPU` (64 B), `HairColliderStateGPU` (192 B), `uint` | `sceneColliders` 4,096; 32 per instance | CPU when they change; `Hair::Colliders` every frame; CPU per instance ([Colliders](#colliders), S11d) |
| `Hair.SimMetrics` | `uint` | `HAIR_SIM_METRIC_COUNT` (158) per instance | simulate, guide-level, evaluate, contacts |
| `Hair.SimPrevious` | `float4x4` | 1 per instance + `colliderEntities` 1,024 (entities colliders follow) | every simulated frame |
| `Hair.RootCheckList`, `Hair.RootCheck` | | 4,096 | self-check |
| `Hair.Probe` | `uint` | 1,310,792 | probe |
| `Hair.MeshColliders`, `Hair.MeshVertices`, `Hair.MeshTriangles`, `Hair.MeshSkinned`, `Hair.MeshFields`, `Hair.MeshScratchA/B` | mesh fields (shared per entity, S11d) | 64 fields, 65,536 vertices, 131,072 triangles, 8,388,608 field cells (64 MB), 1,048,576 scratch cells | per field |
| `Hair.Contacts`, `Hair.ContactLoad`, `Hair.ContactHeads`, `Hair.ContactNodes`, `Hair.GuideContactRadii` | guide contacts (S10b): 4 slots of 32 B and 32 B of loads a contact row (`contactRows` 327,680, a 4,096-guide groom of 65-point guides; held per near instance), hash heads (`contactBuckets` 262,144), nodes (`contactNodes` 1,048,576 of 16 B), lock radius a guide | 70 MB (42 slots, 10.5 loads, 16.8 nodes, 1 heads) | contact pass |
| `Hair.SimGrid`, `Hair.GridState`, `Hair.GridAir`, `Hair.AirWork`, `Hair.GuideDebug`, `Hair.GuideMetric` | collective grid (`gridCells` 1,048,576 cells, 20 B per cell, lent per frame; first `airCells` 393,216 cells hold field grids), air field, guide view | | |

Textures at render resolution (recreated on resize): `Hair.Visibility` (`R32G32_UInt`), `Hair.Coverage` (`R32_UInt`); layered
path adds `Hair.Layer1`, `Hair.Layer2`, `Hair.CompositeInfo` (`R8G8_UNorm`), `Hair.ReactiveMask` (`R8_UNorm`) and the culled
rasterizer's `Hair.CoverageFar`, `Hair.Occlusion` (`R32G32_UInt`), `Hair.SplitGuess`, `Hair.OcclusionCoarse`,
`Hair.OcclusionHint`, `Hair.TileFlags` (the last three one texel per 8x8 pixels). `hair.stats` `targets` lists them.

- Assets sit back to back; indices inside an asset stay groom-relative; shaders add the instance's bases.
- `HairInstanceGPU` holds bases/counts, three references into renderer buffers (its entity's row of `Builtin::PerObjectBuffer`, its skinning slot `SkinningInstanceInfo`, the attach bone), materials (surface and layered), first guide row (`HAIR_INVALID_INDEX` while none), collider list (S11d), sim flags (`HAIR_SIM_FLAG_ENABLED`, `_RESET`, `_KEEP_SHAPE`, `_UNSEEN`, `_ROD`, `_OWN_GUIDES`, ...), simulation level, tier, scratch base, `pgiTierWeight`, drag/air fields. Every shader reads "is it simulated" from its row. **An instance owns nothing but that row**; no buffer holds root frames; guide state is borrowed.
- All uploads go through the root-check pass's `Update` (`RenderGraphPass::UploadBufferData`) on the render thread; nothing uses a deferred resize. `UpdateFrame` uploads LOD controls, zeroes counters, lends/takes back guide rows, builds `HairFramePlan` (`renderPath`, simulation plan, volumes, shadows) which every pass records from.
- `FindSceneEntityRenderState` (`Extensions/SceneEntityRenderState.h`) gives an entity's per-object row and skinning slot. The per-object buffer is versioned and a frame can bind a version a few frames behind the scene: passes use the published version (`PublishedObjectBufferState`) and skip an instance whose row that version lacks. The frame copies the rows of the objects that moved since over that version (`MovedObjectUploadPass`), so code that reads the version's CPU image must look in `UpdateContext::movedObjectRows` first.

### Guide rows

`HairGuidePoint` (80 B) is the one per-instance thing of any size. It is lent from `Hair.GuidePoints` as a contiguous range per
instance (as many rows as the groom's guide points; every guide of a simulated instance has live rows). Lending is CPU, once
a frame (`PlanSimLevels`, `AcquireGuideRows` in `HairRuntime.cpp`):

- **Take** in the frame an instance starts being simulated (in view, or to settle unseen). The first simulated frame writes every row.
- **Hold** while simulated, and after it stops for being out of view (the kept shape lets it resume seamlessly).
- **Give back, nothing lost**: it stops with nothing to keep (level 0 blended back, sim off, reset while stopped, `hair.clear`), or holds a kept shape but is too small on screen to be simulated.
- **Evict (shape lost)**: an instance in view needs rows and none are free or the budget is reached: rows are taken from instances no view shows, smallest on screen first (by coverage; "oldest first" thrashes). `guide_keep_seconds` > 0 also evicts a kept shape not simulated for that long. An evicted instance starts from its rigid pose when next seen.
- **Never between instances in view**: ones that asked last are **starved** (follow roots rigidly, retry every frame, counted).
- **Settling unseen takes free rows only.** Lowering the budget takes rows back at once in the same order.
- Allocator: first fit over a sorted free list, merged on free, ranges never move; fragmentation can starve an in-view instance with enough rows free in total.
- GPU checks: simulate/guide-level passes stamp row 1 of every guide written with instance and frame (`HAIR_GUIDE_STAMP`); `stale_guides_drawn` (evaluate) and `stale_guides` (simulate metrics) must be 0.

| `hair.sim` field | Default | Meaning |
|---|---|---|
| `guide_point_budget` | 0 | Most rows lent at once; 0 = buffer capacity. |
| `guide_keep_seconds` | 0 | > 0: a kept shape is given up after this many simulated seconds without simulation; 0: kept until rows are needed. |

`hair.stats` reports the lending under `memory.guide_state`. Capacity is a `HairCapacities` constructor argument; never grown at
run time (growing would need a new buffer and copy on the upload path and re-declaring every pass; not built).

### Passes

| Pass | Where | Shader |
|---|---|---|
| `Hair::Select` | before `CLodOpaque::HierarchicalCullingPass1` | `HairSelectCS` in `hairSelectEvaluate.hlsl` |
| `Hair::RootCheck` | after Select | `hairRootCheck.hlsl`; records only in a frame the self-check samples (CPU `UpdateFrame` runs here) |
| `Hair::Colliders` | after RootCheck | `hairColliders.hlsl`: the scene's colliders' world states this frame (S11d, [Colliders](#colliders)) |
| `Hair::MeshField` | after Colliders, before Grid | `hairMeshField.hlsl`; only with mesh colliders ([Mesh collision](#mesh-collision-s8a)) |
| `Hair::Grid` | after MeshField | `hairGrid.hlsl` (collective grid, shielding transmittance), `hairAir.hlsl` (the local air field's passes run inside it) |
| `Hair::Simulate` | after Grid | `hairSimulate.hlsl` (`HairSimulateRodCS`, `HairSimulateCosseratCS`, current) |
| `Hair::GuideLevels` | after Simulate | `hairGuideLevels.hlsl` |
| `Hair::Evaluate` | after GuideLevels | `HairEvaluateCS`, or `HairEvaluatePgiCS` (S14b: a frame that guides strands or simulates nothing), in `hairSelectEvaluate.hlsl` |
| `Hair::Voxelize` | after Evaluate, before `CLodOpaque::HierarchicalCullingPass1` | `HairVolumeClearCS`, `HairVoxelizeCS` in `hairVolume.hlsl`; layered, when a frame has volumes |
| `Hair::ShadowSelect`, `ShadowEvaluate`, `ShadowRaster` | in the virtual shadow map's chain (it gathers its writers' raster passes before `Vsm::FinalizeFallbackPagesPass`, the `vsm.raster.end` anchor); only in a graph with a VSM | `HairShadowSelectCS`, `HairEvaluateCS`, `HairShadowRasterCS` in `hairShadow.hlsl`; layered with `hair.shadows` on |
| `Hair::Classify` | after `MaterialHistogramPass`, before `Hair::Raster` | `HairClassifyCS`, `HairRasterArgsCS`, `HairOcclusionInitCS` in `hairRasterCulled.hlsl`; only when the culled rasterizer draws |
| `Hair::Raster` | after `MaterialHistogramPass`, before `EvaluateMaterialGroupsPass` | `hairRaster.hlsl`, or `HairRasterItemsCS`, `HairOcclusionUpdateCS`, `HairOcclusionHintCS`, `HairRasterLateCS` (culled) |
| `Hair::Resolve` | after `EvaluateMaterialGroupsPass` and `CLodOpaque::LinearDepthCopyPass2`, before `DepthPyramid::Phase2` | `HairResolveCS` in `hairResolve.hlsl`; surface path only |
| `Hair::Probe` | after Resolve | `HairProbeCS`; surface path |
| `Hair::ShadeList` | after Raster, before `EvaluateMaterialGroupsPass` | `hairShadeList.hlsl`; layered |
| `Hair::Shade`, `Hair::Composite` | Shading epoch, after `DeferredShadingPass` and the reflection passes; Shade before Composite | `hairShade.hlsl`, `hairComposite.hlsl`; layered |
| `Hair::CompositeProbe` | after Composite | `HairProbeCS`; layered |
| `Hair::DebugOverlay` | Overlay epoch, after `TonemappingPass` | `hairDebugOverlay.hlsl` |

Registration order in `HairExtension.cpp`, all before culling: `Hair::Select`, `Hair::RootCheck`, `Hair::Colliders`, `Hair::MeshField`, `Hair::Grid`,
`Hair::Simulate`, `Hair::GuideLevels`, `Hair::Evaluate`.

Ordering rationale (load-bearing):

- Select through Evaluate need only transforms and the main camera, so they run before culling; Evaluate is last, drawing from the guide state the two sim passes leave.
- **Queues (S14a).** Every hair pass is an `ExternalPassDesc::Compute` pass: it runs on the renderer's compute queue, in line with the frame's other compute passes, so the culling waits behind Select..Voxelize. `hair.sim {async}` (`ORGHAIR_ASYNC=1`; takes effect at the next graph build) pins Select..Voxelize to the extension's own compute queue `Hair.Async` (made in `HairExtension::Initialize`, ManualOnly; `ExternalPassDesc::OnQueue`) and replaces their hard `Before(culling)` anchor with `After("CLod::StreamingBeginFramePass")` + `Before("Hair::Classify")`: the graph's cross-queue wait sits before the rasterizer's first pass (and the shadow passes that read guide state). Off by default: with three grooms the sim's groups still fill the register file ([S14a results](#s14a-results), [S14b results](#s14b-results)).
- The rasterizer depth-tests against the opaque visibility buffer: it is placed after `MaterialHistogramPass` (the first pass that reads the finished buffer), which is after every pass that writes it whatever the CLod configuration. It runs before `EvaluateMaterialGroupsPass` because the resolve follows that and reads the target.
- The resolve overwrites what material evaluation and `CLodOpaque::LinearDepthCopyPass2` wrote at hair pixels, so it follows both and runs before the renderer's `DepthPyramid::Phase2` (Plugins/DepthPyramid) builds the depth mips, therefore before everything that reads depth (VSM page marking, AO, light culling, deferred shading, upscaler). A CLod configuration without the second depth copy has no such anchor.
- The layered passes need the lit frame (deferred pass also draws the sky) with reflections, the light buffers and VSM pages, and must run before the Post epoch's motion-vector dilation and upscaler. Their order against the renderer's other transparents is not pinned.
- The three shadow passes are placed by the shadow map (`vsm::IWriter::GatherRaster`, `GatherVirtualShadowRasterPasses` under the older names); their order against Simulate/GuideLevels is not pinned (`shadow_stale_guides_drawn` counts violations).
- Both paths' passes exist in every graph; which record is decided per frame (`HairFramePlan::renderPath`), so `hair.render` switches path without a graph rebuild. Each pass declares the plugin's buffers when they appear (first groom) and again when the visibility target is replaced; until then it records nothing.

### Root frames

A root's frame is position, normal, tangent in **world space**, for this frame and the previous frame's matrices:

```
position = restPosition * skin * model          (row vectors)
normal   = normalize(restNormal * skin3x3 * model3x3), tangent likewise
```

`skin` is identity in `rigid`. Skeleton LOD remaps (procedural wind's transient palettes) are not followed. A non-uniform
scale skews normals. **No buffer holds root frames**: every pass computes them with `HairMakeRootFramePair`
([`hairRootFrame.hlsli`](../Plugins/Hair/shaders/hairRootFrame.hlsli)) from the root binding, the entity's per-object row and
bone palettes (select: a cluster's first strand; evaluate: each drawn strand; simulate/guide-level: each guide). Cheaper than
the stamped buffer it replaced. The simulation's passes take the previous model from `HairSimPreviousModel` (the model the frame before bound).

## Data model and the `.groom` file

### Data model

A `BuiltGroom` is the arrays of [`HairGPUTypes.h`](../Plugins/Hair/include/ORGHair/HairGPUTypes.h), in groom rest space; indices are groom-relative.

| Array | Element | Indexed by |
|---|---|---|
| `clusters` | `HairClusterHeader` (80 B) | cluster |
| `aggregates` | `HairClusterAggregate` (208 B) | cluster |
| `strands` | `HairStrandRecord` (48 B) | built strand (cluster by cluster, rank-sorted inside) |
| `rootBindings` | `HairRootBinding` (80 B) | built strand |
| `guideBindings` | `HairGuideBinding` (32 B) | rank, guide-capable set only |
| `guideStrandIndices` | `uint32` | rank -> index into `strands` |
| `guideLevelOffsets` | `uint32` | level `j` owns ranks `[offsets[j], offsets[j+1])` (one more entry than levels) |
| `points` | `HairPackedPoint` (8 B) | `HairStrandRecord::pointOffset` |
| `guideRodRest` | `HairGuideRodRest` (32 B) | one per point of every guide, rank order |
| `guideRestPoints`, `guidePointCounts` | `Float3`, count | guides' own geometry |
| `ties`, `guideConstraints`, `bundles` | `HairTie` (48 B), `HairGuideConstraint` (32 B, by rank; empty without a rig), `HairBundle` (16 B) | rig |

- **Rank** is the global progressive order; rank 0 is kept longest. It drives strand LOD and the guide set.
- **Cluster**: `strandOffset`/`strandCount` a contiguous rank-sorted run; `vertexLevel` `k` gives every strand `2^k+1` points (`HairStrandPointCount`); `randomOffset` is the per-cluster stagger of the LOD rule; `parentIndex` reserved, always `HAIR_INVALID_INDEX`.
- **Guide indices everywhere are ranks**, not strand indices (`guideIndices` in a strand record, `parentIndices` in a guide binding, the index into `guideBindings`). Guides are ordinary render strands, so a guide and its parents can have different point counts: interpolate between them by curve parameter, never by point index. A guide of level `k` is simulated while its instance's simulation level >= `k + randomOffset`, else it follows its parents.
- Unused guide/parent slots hold `HAIR_INVALID_INDEX`, weight 0. `HairRootBinding` holds rest position, 4 joints + weights, rest normal and tangent, scalp triangle + barycentrics (`triangleIndex` = `HAIR_INVALID_INDEX` without a scalp).
- **Aggregate**: `HAIR_AGGREGATE_CONTROL_POINT_COUNT` (4) control points root to tip: mean of the cluster's strands and the PCA ellipse of offsets (axes scaled to 2 sigma); `density` = strand count / mean ellipse area.
- **Packed points**: `position = quantizationOrigin + quantizationScale * (x,y,z)` (16 bit each), `diameter = strand width * w / 65535`. Decode with `DecodeHairPointPosition`/`DecodeHairPointWidth` in `GroomBuilder.h`.
- `GuideRestPoints` / `GuideRestRows` in `GroomBuilder.h` are the one place the CPU reads a guide's rest. `HairGuideRodRest` also carries the varied per-guide `friction`/`mass` factors (0 means 1, so older data reads as unvaried) and the local-stiffening factor `stiffness` (0 means 1). The porous air field also stores each guide's fibre alignment in these rows ([Anisotropic porous coupling](#anisotropic-porous-coupling-m3)).

A generated 50,000-strand curly groom builds to 1,024 clusters and 4,096 guides in 4 levels.

### The `.groom` file

[`GroomFile.h`](../Plugins/Hair/include/ORGHair/GroomFile.h): little-endian, 320-byte `GroomFileHeader` then the raw arrays, uncompressed.

| Header field | Meaning |
|---|---|
| `magic` | `BRGROOM\0` |
| `schemaVersion` | `kGroomSchemaVersion` = **6** (2 guide rest; 3 rod rest; 4 physical material, no guide rest; 5 guides' own rest points + counts; 6 rig: ties, guide constraints, bundles) |
| `headerBytes` | 320 |
| `fileBytes` | whole-file size |
| `boundsMin/Max` | groom bounds |
| `arrays[14]` | `{uint64 byteOffset; uint32 count; uint32 stride}` in `GroomFileArray` order: Clusters, Aggregates, Strands, RootBindings, GuideBindings, GuideStrandIndices, GuideLevelOffsets, Points, GuideRodRest, GuideRestPoints, GuidePointCounts, Ties, GuideConstraints, Bundles |
| `material` | `GroomPhysicalMaterial`, 12 floats, SI ([The physical material](#the-physical-material)); out of range -> refused |

**Versioning rule:** bump `kGroomSchemaVersion` with any change to the header, the array list, or a struct in `HairGPUTypes.h`.
The loader accepts only the current version, no migration. Runtime-only structs in `HairRuntimeGPUTypes.h` are not in the file.

`LoadGroomFile` rejects wrong magic/version/header size, size != `fileBytes`, stride != struct size, arrays outside the file,
then anything `ValidateBuiltGroom` rejects (array sizes disagree, clusters not partitioning strands, strands past points,
guides outside the guide-capable set, parents outside the level below). A failed load leaves the groom empty. Save, load,
save is byte identical.

### LOD invariants

`HairLodStrandCount` ([`HairLod.h`](../Plugins/Hair/include/ORGHair/HairLod.h)): at detail level `l` in (0,1] a cluster of `N`
strands with offset `d` draws `ceil(l*(N+d))` clamped to `[1,N]`, the first that many of the cluster. Rules a view needs
(detail from strand spacing, boundary strand weight, width scale, vertex level and geomorph) are in
[`HairLodShared.h`](../Plugins/Hair/include/ORGHair/HairLodShared.h), compiled as C++ and HLSL (the select shader includes the
same file). Tests: `GroomBuilderTests.cpp` (`CheckBuiltGroom` on every built groom), `AlembicGroomTests.cpp`.

Invariants that other code relies on:

- Rank is a permutation. Any rank prefix of `m` strands covers the roots (no root further than 1.25 x `sqrt(rootArea/m)` from a kept root; not promised when the source flags guides). Flagged source guides take the lowest ranks.
- Clusters partition the strands, 1-64 each, rank-sorted. Every strand of a cluster has `2^k+1` points, `k` within the settings' range, packed back to back.
- Drawn strand count never falls as `l` rises, is >= 1, is all strands at `l=1`; strands at lower `l` are a subset (always the cluster's lowest ranks). Whole strands plus the boundary strand's weight never fall or jump; weight in (0,1], 1 at `l=1`. Drawn vertex level <= stored level; drawn level minus geomorph = fractional level.
- Guide levels end at `guideLevelBase * 4^j`; every parent is in the level directly below; weights sum to 1. A guide-capable strand binds only to itself; other strands bind to guide-capable guides, weights sum to 1; authored closest guides kept exactly when all are guide-capable.
- Cluster box/sphere/groom bounds contain every decoded point; a decoded point is within half a quantization step of the resampled point.
- Vertex LOD (drop `2^k+1` to `2^(k-1)+1` points with a geomorph) is runtime work; the GPU rules are checked by scenarios, not by `HairCoreTests`.

## Commands and settings reference

There are no renderer settings for hair; everything is a command. A failed command answers `"ok": false` with a reason.
Feature controls sit with their feature: render and LOD tables in [Rendering](#rendering), `hair.sim` tables in
[Simulation](#simulation), `hair.medium` tables in the media sections. This section lists the commands and gives one
summary of the later simulation features.

### Commands

| Command | Fields | Reply / notes |
|---|---|---|
| `hair.load` | `path` (`.groom`, `.hair`, `.abc`) or `procedural` `{style (straight/wavy/curly/ponytail/braid), strands, seed, points, length, radius, center, axis, cap_angle_degrees, root_width, tip_width, wave_amplitude, wave_count, droop, down, exit_degrees, comb, obstacles}`. `.hair`/`.abc`: `unit_scale`, `up_axis` (`y`/`z`), `offset`, `yaw_degrees`. Non-`.groom`: builder `max_guides`, `max_vertex_level`, `min_vertex_level`, `guide_segments_per_turn` (6), `guide_min_segments` (8), `guide_smoothing` (4), `guide_select_shape` (0), `guide_bind_shape` (1). Any source: `physical` ([The physical material](#the-physical-material)), `rod_stiffen` (+`rod_stiffen_scale`, metres per groom unit, 1), `rod_inverse {colliders, scale, margin, contact_distance, max_shift, max_twist, iterations, stiffen_to_bounds, stability, mesh}`, `rod_rest: "walk"` (plain sag-free walk instead of the default inverse), `solver` (S17b: `rod` (default) or `fast`, what its instances take when attached; [Choosing a solver per groom](#choosing-a-solver-per-groom-s17b)). Non-`.groom`: `variation` (true = preset, or `{preset, seed, radius, modulus, friction, curl_amplitude, curl_phase, correlation_length, clump_share, bound}`; none by default), `rig` (a string or an object, [ties](#ties-bundles-and-braids-s7)), `scalp {source, center, shell, fit, bind}` (collision proxy as scalp mesh). | `asset`, `physical`, `stiffening`, `rod_inverse` stats, `exposure` (the groom's measured drag exposure: mean, silhouette and fibre-count percentiles, samples, seconds), `variation` (+`checksum`). `.groom` loads as is; everything else is built in memory on the calling thread, nothing cached on disk. |
| `hair.attach` | `asset`, `entity` (scene entity `Components::Name`), optional `bone`; surface material `color` (linear, default `[0.09,0.05,0.03]`), `roughness` (0.6); layered material `preset`, `melanin`, `redness`, `hair_color`, `sigma_a`, `beta_m`, `beta_n`, `alpha_degrees`, `eta`, `melanin_variation`, `roughness_variation`; `solver` (S17b, `rod`/`fast`; default its groom's) | `instance`, `solver` |
| `hair.material` | `instance` + any `hair.attach` material field, `physical` fields, `solver` (S17b); only those given change | `instance`, `material`, `physical`, `solver` |
| `hair.clear` | | Drops every instance and asset (the only way to free them). |
| `hair.selfcheck` | `enabled` (true), `roots` per instance (8) | [Self-check](#self-check) |
| `hair.lod` | [Selection](#selection) | every value |
| `hair.render` | [The layered path](#the-layered-path), [The culled rasterizer](#the-culled-rasterizer) | every value |
| `hair.volume` | [The density volume](#the-density-volume) | values + last frame's volumes |
| `hair.shadows` | [Shadow casting](#shadow-casting) | values + last frame's casting |
| `hair.debug` | `view` ([Debug view](#debug-view)); with `guides`: `metric` (`speed`/`strain`/`contact`/`substeps`/`file`), `scale`, `metric_file`/`column`/`asset` ([Guide view](#guide-view)) | `view` |
| `hair.capture` | `path` (`.bmp`) | `state: pending`; poll `hair.stats` `capture.state` |
| `hair.probe` | `path` (binary) | `state: pending` ([Probing and dumping](#probing-and-dumping)) |
| `hair.sim` | [Simulation controls](#simulation-controls) and the feature tables; `reset: true` | all controls, counters, per-instance metrics |
| `hair.simlevel` | `instance`, `level` | forces one instance's simulation level (negative = back to the rule). Testing. |
| `hair.colliders` | `instance`, `colliders` (with its mesh colliders at most 32) of `{center, radius}` or `{a, b, radius}` in the entity's mesh space (and attach bone); `{..., body: true}` in the mesh space of `body_entity` (follows it); S11d: `{..., entity, bone}` in that entity's (and joint's) mesh space | count, `body_entity`, `list` (its list's length last frame); empty list removes |
| `hair.mesh_proxy` | `source` (part of a model file path), `triangles` (4,096; 0 stops asking) | Models imported afterwards from a matching file keep a collision proxy |
| `hair.mesh_collider` | `instance`, `entity` (empty removes all), `voxel` (0.004 m), `max_resolution` (160), `margin` (0.02 m), `close` (0.008 m, S10c), `solve` (true; false = measure only), `always_build` (false), `add` (S11d: keep its other mesh colliders); `status: entity` asks without changing | status (`state`, `proxy_triangles`, `boundary_edges`, `skinned`, `voxel`, `resolution`, `builds`, `cells`, `users`, `row`); see [Mesh collision](#mesh-collision-s8a) |
| `hair.scene_colliders` | S11d: `colliders` (replaces the scene's) of `{entity, bone, center \| a, b, radius}` or `{entity, field: {voxel, max_resolution, margin, close, solve}}`; none: status | `scene_colliders`, `rows`, `entities`, `fields`, `dropped`, `lists`, `list_fields` ([Colliders](#colliders)) |
| `hair.cover` | S11e: `instance`, `entity` (the covering collider: the entry of the instance's list on it, a field first), `center`, `radii` or `radius`, `axis` (`[0,1,0]`), `rim`, `top`, `margin` (0.002), `shell` (0), `reach` (1), `blend_seconds` (0.4), `release_seconds` (0.5), `cull` (true), in that entity's mesh space; `{instance, release: true}`; `{instance}` alone: status | `phase` (`none`/`equip`/`held`/`release`), `share`, `slot`, `pin_rows` ([Covering hair](#covering-hair-helmets-hats-s11e)) |
| `hair.medium` | `preset` (`air`/`water`; also selects physical drag), `density`, `viscosity`, `buoyancy` (true), `added_mass` (false), `drag` (`rate` default / `physical`), `shielding` (true), `shield_scale` (1), `drag_in_solve` (true), `exposure` (`"groom"`: each guide's measured, default; or a share 0-1, [Exposure](#physical-drag-and-media-m0)), airflow fields ([Local airflow](#local-airflow-m2)) | medium, drag model, derived rates |
| `hair.tie` | `instance`, `tie`, `release` (per-instance mask, `HairRuntime::SetTieReleased`) | rig control |
| `hair.trace` | `mode` `guide` (+`instance`, `rank`), `auto` (+`speed` 0.05 m/s), `strain` (+`speed` as a strain), `off` | layout; follows a guide's substeps into `Hair.SimTrace`; read with `hair.dump {buffer: "sim_trace"}` |
| `hair.dump` | `buffer` (`pool_vertices`, `visible_clusters`, `guide_points`, `instances`, `clusters`, `strands`, `guide_bindings`, `sim_trace`, `collider_states`, `scene_colliders`, `mesh_colliders`, `mesh_vertices`, `mesh_triangles`, `mesh_skinned`, `mesh_fields`, `sim_grid`, `grid_state`), `path`, optional `rows` | file = 8-byte frame number + rows |
| `hair.stats` | `continuous` (read back every frame) | [Statistics and counters](#statistics-and-counters) |

**Placing a file groom.** A groom's rest space is its entity's mesh space, so the entity's scale applies; pass `unit_scale`
divided by the entity's scale and an `offset` that brings the head's centre to the mesh's. `.hair`/`.abc` are converted with
`unit_scale` and, for `up_axis: z`, rotated `(x,y,z)->(x,z,-y)`, then `offset` is added. `.abc` defaults 0.01 and `y`; `.hair`
defaults 0.003 and `z` (head of Cem Yuksel's `wStraight`/`wCurly` is then 18 cm across). `wStraight` = 50,000 strands of 25
points; `wCurly` = 50,000 of 57-73 points (the builder's 33-point cap makes its curls polygonal up close).

### Simulation features at a glance

Defaults as read from `HairRuntime.h`. Each has its own section under [Simulation](#simulation) with the full control table.

| Feature | Key controls and defaults | Notes |
|---|---|---|
| [Collective grid](#collective-grid-s5) | `grid` true, `grid_pic` 0.3, `grid_pressure` 0, `grid_voxel` 0.02 m, `grid_max_resolution` 32 (the cap sets the cell: 2.7-4.6 cm) | Damps and keeps guides together; no hair-hair collision, no volume. |
| [Variation](#variation-s6) | `hair.load {variation}`; off | Per-guide stiffness/friction/mass, curl, clumping; deterministic per seed. |
| [Ties, bundles, braids](#ties-bundles-and-braids-s7) | `hair.load {rig}`, `hair.tie {release}` | Rod solver; fast: pins and locked ties (S17c). Opt-in per groom. |
| [Mesh collision](#mesh-collision-s8a) | `hair.mesh_proxy`, `hair.mesh_collider`; opt-in per instance; `rod_field_faces` true (S10e) | Signed distance field of a skinned collision proxy; valleys take two contact faces. |
| [Covering hair](#covering-hair-helmets-hats-s11e) | `hair.cover`; opt-in per instance | Helmets and hats: hair under the cover pinned, pressed into the cavity, hidden; rod and (S17c) fast solvers. |
| Segment contact | `hair.sim {rod_segment_contact}` false (S12c) | [The rod solver](#the-rod-solver): thin capsules kept out of segments, not only points. |
| [Guided interpolation](#render-strands-by-guided-interpolation-s8b) | `pgi` true, `pgi_fast` true | Acts only on near-tier instances with a mesh collider. |
| [Crowd tiers and sleep](#crowd-tiers-and-memory-s9) | `tiers` true, `sleep_speed` 0.002, `sleep_seconds` 0.5 | Near: rod + grid + pgi; mid: small grid; far: no grid. |
| Guarded substep | `hair.sim {rod_guarded}` true (S10b) | [The rod solver](#the-rod-solver): forecast, extra stretch passes, retry; holds length under any load; bounded work (S10e). |
| [Guide contacts](#guide-contacts-s10b) | `hair.sim {guide_contacts}` false | Near tier, rod solver. Frictional guide-to-guide contacts; opt-in (carries little weight, makes hair linger, 4-30 ms a groom). |
| [Physical drag](#physical-drag-and-media-m0) | `hair.medium {drag}` `rate` (default), `exposure` `"groom"` | Physical drag is opt-in: hair blows further than with the rate model. |
| [Shielding](#volumetric-wind-and-shielding-m1) | `shielding` true, `drag_in_solve` true | Only with physical drag. |
| [Local airflow](#local-airflow-m2) | `airflow` false | Near-tier fluid grid. |
| [Porous coupling](#anisotropic-porous-coupling-m3) | `air_porous` true, `air_sponge` 20 | With airflow. Exposed-curl stretch in gusts needs `rod_guarded`. |

### Statistics and counters

`hair.stats` fields: `assets`, `instances`, `attached_instances`, `active_instances` (dispatched last frame),
`failed_instances`; `strands`, `points`, `rows` (used vs capacity), `instance_strands`; `buffers_created`, `buffer_bytes`;
`memory` (`buffers` per buffer: `row_bytes`, capacity/use/high-water; `capacity_bytes`, `used_bytes`, `high_water_bytes` (sum
of each high-water mark, an upper bound), `guide_state`); upload totals; `frames`, `evaluate_dispatches`; `gpu_counter` (GPU's
own evaluate-dispatch count vs CPU's); `gpu_frame`; `gpu_history` (last 32 frames with `continuous`); `volume`, `shadows`,
`lod`, `render`, `debug_view`, `visibility_target`, `targets`, `capture`, `probe`, `dumps`; `raster_active`
(`direct`/`culled`), `raster_width_pixels`; `sim`; `self_check`; `instance_list` (entity, bone, state, mode, materials, error,
`strands`, `guide_rows`, `guide_row_base` (-1 if none)). A frame's counters arrive a few frames late.

`memory.guide_state`: `capacity_rows`, `budget_rows`, `row_bytes` (80), `rows_in_use`/`rows_active`/`rows_kept`,
`high_water_rows`, `largest_free_rows`, `holders`/`active_holders`/`kept_holders`, `allocations`, `releases`, `evictions`
(`_for_rows`, `_by_age`), `allocation_failures`, `starved_instances`, `unsettled_instances`.

`gpu_frame` counters (zeroed by an upload at frame start, read back after; while LOD is frozen they are the frozen
selection's): select `clusters_tested`/`clusters_visible`/`instances_visible`/`strands_selected`/`segments_selected`/
`pool_vertices`/`visible_clusters`/`overflow_clusters`/`selected`, `pool_demand` (rows asked at full detail)/`pool_budget` (detail scale taken to fit; 1 = fitted); checks that must be 0: `stale_guides_drawn`,
`unseen_strands_drawn`, `shadow_stale_guides_drawn`; raster `pixels_covered`, `coverage_sum` (sum of true projected area,
1/32 pixel stochastic rounding), `segments_drawn`, `pixels_written`, `pixels_occluded`, `segments_capped`, `pixels_resolved`,
`layer_rejected`, `coverage_skipped`; composite `layer_pixels` (1/2/3 layers), `remainder_pixels`, `remainder_alpha`,
`alpha_sum`, `depth_pixels`; `shade_list`, `shaded_vertices`; volume `volume_segments`, `volume_deposits`, `volume_outside`,
`volume_vertices`, `volume_marches`, `volume_steps`; culled `chunks`, `raster_items`, `chunks_late`, `chunks_late_drawn`,
`raster_items_overflow`, `pixels_tested`, `coverage_adds`, `hidden_writes`, `pixels_saturated`, `late_pixels_written`,
`hair_tiles`, `clusters_unseen`, `clusters_reduced`, `wave_iterations`; shade lookups `shadow_lookups`, `shadow_coarser`,
`shadow_missing`, `shadow_cleared`; shadow view `shadow_clusters_tested`, `shadow_clusters`, `shadow_strands`,
`shadow_segments`, `shadow_pool_vertices`, `shadow_overflow_clusters`, `shadow_unseen_strands`, `shadow_segments_drawn`,
`shadow_texels_covered`, `shadow_texels_written`, `shadow_segments_capped`, `shadow_clipmap_mask`, `shadow_pages_admitted`,
`shadow_pages_invalidated`. Simulation metrics are listed under [Simulation controls](#simulation-controls).

### Debug view

`hair.debug {view}` turns on `Hair::DebugOverlay` (full-screen over the presentation colour, colouring every pixel holding a hair segment).

| `view` | Colour |
|---|---|
| `cluster`, `strand` | one colour per cluster / strand |
| `detail` | cluster's `l` red 0 -> green 1 |
| `rank` | white = kept longest, blue = dropped first |
| `vertex_level` | one colour per drawn level, darker nearing the level below; odd segments dimmed |
| `coverage` | summed coverage over the whole frame (accumulated while shown) |
| `layers` | layered: black none, blue 1, green 2, yellow 3, red three + remainder |
| `alpha`, `reactive` | layered: hair alpha / reactive mask as grey |
| `lobe_r`, `lobe_tt`, `lobe_trt`, `environment`, `direct`, `scatter_global`, `scatter_local` | layered, drawn by the shade pass (the lit hair changes): one lobe / the environment term / lights through all lobes / forward-scattered light / backscatter lobe |
| `density` | max projection of the density volumes (white at 2 fibres a voxel length), blue where a ray meets the scalp shell |
| `transmittance`, `fibre_count`, `vertex_density` | layered: `T_f` per vertex; fibres between vertex and first light (red 5, yellow 11, white 16); density in the vertex's voxel |
| `guides` | the guides alone, optionally coloured by a metric ([Guide view](#guide-view)) |
| `off` | nothing |

`hair.capture {path}` writes a presented frame (overlay and menu included) to a 32-bit `.bmp` by reading back the
presentation colour, so it works with the display asleep or session locked. Hold the view still and poll `capture.state`
(`pending`/`written`/`failed`).

### Probing and dumping

`hair.probe` runs `Hair::Probe` one frame after the resolve: for one pixel in four each way holding hair it copies key depth,
linear depth, projected depth, device depth, motion vector, stored normal length and roughness behind a header with the
frame's view/unjittered projection and the previous frame's. `HairRuntimeGPUTypes.h` has the layout (`HAIR_PROBE_*`);
`hair.stats` `probe.state` and `probe.width`. On the layered path `Hair::CompositeProbe` runs after the composite at pixels
holding a nearest layer; the row ends with the hair alpha and whether the pixel took hair's depth/motion (1/0) in place of
normal length and roughness; its linear/device depth are what is behind the hair.

`hair.dump {buffer, path, rows}` writes a buffer as the next frame leaves it: 8-byte frame number then rows. A guide's rows
start at the `guide_row_base` `hair.stats` gives while it holds any. Requests made before a frame are all read back after
that frame (with a `hair.probe` made then), so a script can compare a frame's motion vectors with the pool they came from, or
one frame's pool with the next. `hair.stats` `dumps` counts `pending`/`written`/`failed`. Each dump copies the whole buffer back.

## Rendering

Per frame: [selection](#selection) picks clusters and detail, [evaluation](#evaluation-and-the-strand-pool) writes the strand
pool, the [rasterizer](#the-rasterizer) writes the visibility target, then the [resolve](#the-resolve) (surface path) or the
[layered path](#the-layered-path) (shade, composite) puts hair into the frame.

### Selection

`Hair::Select`: one dispatch per active instance, one thread per cluster, main view only. A cluster:

1. **Follows its first strand's root** (cluster bounds are rest space; exact for `rigid`/`bone`, approximate for `per_root`), entity uniform scale applied.
2. **Frustum test** as a sphere vs six view-space planes; radius grown 25% (`HAIR_CULL_RADIUS_MARGIN`) for simulation and +1 cm (`HAIR_CULL_WIDTH_MARGIN`). No occlusion test.
3. **Detail** `l = clamp((spacingPixels / errorPixels)^detailExponent, minDetail, 1)` (`HairLodDetailLevelPower`); spacing = `1/sqrt(density)` from the aggregate (or bounds), projected by view depth at the near side of the bounds with `projection[1][1]*0.5*renderHeight`.
4. **Strand count** from `l`, plus the boundary strand's weight (`HairLodBoundaryWeight`). With the culled rasterizer, `l` is multiplied by the cluster's detail scale ([Hidden clusters](#hidden-clusters)), floored at `min_detail`.
5. **Vertex level**: fractional `f = log2(lengthPixels/segmentPixels)` clamped to `[0,k]` (aggregate centreline length, so curls drop levels early); drawn level `ceil(f)`, geomorph `ceil(f)-f`.
6. **Pool budget** (S17a): the pass runs twice over the instances, with a UAV barrier between. The counting dispatches (`HAIR_SELECT_COUNT`) do steps 1-5 and only add up the pool rows the clusters ask for (`HAIR_COUNTER_POOL_DEMAND`) and two strands' rows each (`HAIR_COUNTER_POOL_SLACK`, what rounding can add). When the demand passes the pool, the selecting dispatches multiply every cluster's `l` (and `widthDetail`) by `(capacity - slack) / demand`: fewer, wider strands, coverage kept by the width scale, and the frame always fits (`pool_demand`, `pool_budget`).
7. **Appended** to the visible-cluster list and strand pool by atomic counters. A passing cluster sets its instance's visible bit. When the pool (guide view only, since the budget) or list is full that cluster and every later one is dropped (`overflow_clusters`). The append order is whichever atomic comes first, so a drop is not the same cluster from frame to frame.

A `HairVisibleCluster` row: instance, cluster, drawn strand count, pool range, `l`, boundary weight, vertex level, geomorph, cluster-state row, `widthDetail`.

| `hair.lod` field | Default | Meaning |
|---|---|---|
| `error_pixels` | 1 | A cluster draws every strand while strands are at least this far apart on screen. |
| `max_width_scale` | 64 | Most a strand is widened (64 = most strands a cluster has). |
| `min_detail` | 0.02 | Lowest `l`. |
| `force_detail` | 0 | > 0: every cluster takes this `l`. Testing. |
| `segment_pixels` | 4 | Target on-screen length of a drawn segment. |
| `freeze` | false | Keep the last selection while the camera moves (select pass does not run; kept strands are still evaluated/rasterized). |
| `detail_exponent` | 1 | 1 to 3, power on the spacing rule; coverage compensation needs `max_width_scale` to allow it. |
| `coverage` | `white` | `off` (write every footprint pixel, opaque) / `white` / `interleaved` (stochastic acceptance; `true`/`false` = `white`/`off`). |
| `coverage_accumulate` | false | Add every segment's coverage into `Hair.Coverage` (always on in the layered path). |

### Evaluation and the strand pool

`Hair::Evaluate`: one group per visible cluster, one thread per drawn strand (dispatch covers every cluster of the active
instances; extras return). Two kernels from one text (S14b): `HairEvaluateCS` leaves guided interpolation out (125 registers against 240,
twice the groups an SM); `HairEvaluatePgiCS` has it, taken in a frame where an instance's `pgiTierWeight` is above 0
(`HairFramePlan::evaluatePgi`) and in a frame that simulates nothing (the rigid path's strided reads run 30% slower at the plain kernel's
occupancy). Writes `2^level+1` `HairPoolVertex` rows (world position and width, this frame and previous
frame's root frame). Pool layout: a visible cluster owns `strandCount*(2^level+1)` consecutive rows from `poolVertexBase`;
strand `s`, vertex `j` = row `poolVertexBase + s*(2^level+1) + j`. `Hair.PoolSegmentIds` parallels it (a row starting a
segment holds its id, a strand's last vertex holds `HAIR_INVALID_INDEX`). Rewritten every frame.

**Without simulation**: a point keeps its offset from the strand root expressed in the root frame: `current root +
R*(point - rest root)*scale` (`scale` = entity uniform scale from the model matrix). Drawn vertex `j` = stored point
`j << (k-level)`; odd vertices geomorph to the midpoint of neighbours. Width = stored diameter x width scale (and x boundary
weight for the last strand). With coverage on, the scale is `min(N / clamp(l*(N+d),1,N), wMax)` (`HairLodCoverageWidthScale`:
drawn widths sum to the cluster's own); with `coverage off`, `min(1/l, wMax)` (`HairLodWidthScale`). Previous position = this
frame's selection at last frame's root.

**With simulation** (instance `HAIR_SIM_FLAG_ENABLED`): a guide draws its own state (vertex `j` = guide point `j<<(k-level)`;
solver's if simulated, guide-level pass's if not; evaluate does not distinguish). Every other strand skins to its up to 3
guides (`guideIndices`, `guideWeights`) by linear hair skinning with rotation, at curve parameter `u`:

```
rigid = the point following its own root rigidly
for each guide g: G = g's simulated curve at u, Gr = g's rigid curve at u
                  R = smallest rotation from Gr's tangent to G's tangent
                  p_g = G + R*(rigid - Gr)
position = sum(weight_g * p_g) / sum(weight_g)
```

Guides are sampled by curve parameter (positions linear between points, tangents from central differences). A guide's rigid
curve is stored beside its simulated one (`HairGuidePoint::rigid`). Under the rod solver the rotation is the guide's material
frame at `u` (twist included) with the offset taken back to the groom's rest orientation through the strand's root frame
(`hairGuideSkin.hlsli`). A drawn strand's first vertex is put exactly on its root frame (error measured first:
`guide_root_error`, `strand_root_error`). Previous positions come from the guides' `previousPosition`/`previousRigid` so
motion vectors include simulated motion. [Guided interpolation](#render-strands-by-guided-interpolation-s8b) is the other
render-strand mode. Limits: the smallest-rotation form carries no twist; cluster bounds are rest pose +25%, so hair
simulated further is culled early at the view edge.

### The hair visibility target

`Hair.Visibility`: `R32G32_UInt` at render resolution, one `uint64` per pixel, cleared to all ones each frame by
`Hair::Raster`, written with `InterlockedMin` so the nearest segment wins.

| Bits | Field |
|---|---|
| 63..33 | depth `asuint(linear view depth) >> 1` (`PackVisKey` in `visibilityPacking.hlsli`, directly comparable with the opaque visibility buffer) |
| 32 | unused, 0 |
| 31..16 | visible-cluster index (row of `Hair.VisibleClusters`; list capped at 65,535 so no real id is `HAIR_INVALID_INDEX`) |
| 15..10 | strand index within the cluster (0 = lowest rank) |
| 9..0 | segment index from the root at the cluster's drawn vertex level |

Bits 31..0 are the segment id. Constants in `HairRuntimeGPUTypes.h`, packing in `hairCommon.hlsli`. A reader finds the strand
through the visible cluster (instance, cluster, `strandOffset` + strand index); visible-cluster indices are good for one frame
only. On the layered path this is the nearest of three layers; `Hair.Layer1`/`Layer2` hold the second and third nearest keys
(all ones where none), so debug views and probes work on both paths.

### The rasterizer

`Hair::Raster`: one thread per pool row; a row starting a segment draws it.

- Both ends projected with the main camera view-projection (the one opaque geometry used; assumed perspective, clip `w` = linear depth); behind near plane dropped, crossing clipped.
- **Footprint**: screen-space trapezoid with round ends; a pixel is in when its centre is within the half-width of the centreline, half-width interpolated and >= half a pixel, so no strand is ever missed. Walked along the longer screen axis; at most 4,096 pixels a segment (`HAIR_RASTER_MAX_PIXELS_PER_SEGMENT`, counted `segments_capped`).
- Pixel depth (perspective-correct) vs the opaque visibility depth; at or behind is rejected (`pixels_occluded`).
- **Coverage** = `min(width / max(width, 1 px), 1)` with the pool's width (LOD scale and boundary fade included), so coverage summed over a footprint is the strand's true projected area.
- **Stochastic acceptance** (`coverage` `white`/`interleaved`, surface path): pixel written only when a per-pixel, per-strand, per-frame random number < coverage, so the upscaler integrates the true weight; the nearest *accepted* segment wins (equals front-to-back compositing in expectation). Zero-width strands never write. `white` hashes (PCG) pixel/strand/frame; `interleaved` is interleaved gradient noise shifted per frame plus a strand hash; indistinguishable after the upscaler.
- **Joints**: with coverage on, segments meet end to end and only the strand's own ends are round (avoids counting coverage twice at joints); `coverage off` uses round joints and writes every footprint pixel.
- A pixel in which nothing is accepted holds no key; the resolve leaves it and it keeps the surface/depth/motion behind.

**Layered path** (never random, joints always end to end):

- **Three layers** by a chain of `InterlockedMin` (each step keeps the smaller and passes the other on), so after the pass the three layers hold the pixel's three smallest keys, order-independent.
- **Early reject** against the third layer by a plain load (it only falls during the pass: stale reads only fail to reject), `layer_rejected`.
- **Coverage always added** into `Hair.Coverage`, rejected or not; a strand covering its pixel whole (coverage 1) adds 16 pixels' worth (`opaque_coverage`, on): the pixel is opaque from it on. `coverage_saturation` > 0 stops adds at that many pixels' worth (`coverage_skipped`).
- **Marks**: a segment offering a key to any layer marks its two `Hair.PoolColors` rows with the frame number; only marked vertices are lit.

The simple form is the **direct rasterizer**: no tiles, no binning, no anti-aliasing of strands wider than a pixel (hard edges). The surface path always uses it.

### The culled rasterizer

[`hairRasterCulled.hlsl`](../Plugins/Hair/shaders/hairRasterCulled.hlsl): same footprints pixel for pixel, but skips hair that
hair hides. Used by the layered path when `raster` is `culled`, or `auto` and a groom in view has strands >=
`auto_width_pixels` (0.75) wide at its middle; `direct` never. (The direct rasterizer visited 35 footprint pixels per hair
pixel on a close `wStraight`.)

**Hidden depth** `Hair.Occlusion` per pixel, starting each frame as the opaque depth (`HairOcclusionInitCS`) and lowered by hair: (a) a strand covering the pixel whole (`occlude_opaque`) lowers it to its depth and marks the pixel saturated, adding no coverage; (b) **saturated coverage** (`occlude_saturated`): each pixel has a *split depth* guess carried from the previous frame (`Hair.SplitGuess`); coverage is summed apart in front (`Hair.Coverage`) and behind (`Hair.CoverageFar`); when the front sum reaches `saturation` (10 pixels' worth) the hidden depth falls to the split depth (hair behind adds to an already `1-exp(-7)`+ remainder). The guess moves toward the nearest depth that saturates (`HairOcclusionUpdateCS`). A wrong guess costs time, not the image. A footprint pixel at or behind the hidden depth is skipped; hidden depth only falls and is read by plain load (stale reads draw extra, never skip wrongly). The composite cannot tell the difference to within `exp(-(saturation-3))`.

**Chunks and tiles**: segments are cut into 8-pixel chunks along the major axis aligned to 8x8 tiles (`HAIR_RASTER_TILE_SIZE`); one thread draws one chunk; `Hair.OcclusionCoarse` holds each tile's largest hidden depth; a chunk behind it in every tile it touches is hidden.

**Two passes with the previous frame as a guess only**: (1) `HairClassifyCS` (one thread per pool row) sorts chunks: first pass gets chunks probably in front (`first_pass`: `previous` = chunks tile depths of recent frames (`Hair.OcclusionHint`) do not hide, of clusters that drew a pixel in the last two frames; `prefix` = first eighth of each cluster's drawn strands; `both`; `all` = everything, no late pass) into `Hair.RasterItems`; the rest are bits in the row's late mask (`Hair.PoolLate`). (2) `HairRasterItemsCS` by indirect dispatch (`HairRasterArgsCS`). (3) `HairOcclusionUpdateCS` per tile, then `HairOcclusionHintCS` folds into the guess (rises at once, falls keeping `hint_decay` of the difference a frame). (4) `HairRasterLateCS` per pool row with a late mask tests each late chunk against **this frame's** exact tile depths and draws it if not hidden. Nothing waits a frame to be seen (`late_pixels_written`). If the item list is full the rest go to the late pass (`raster_items_overflow`). The guess spans frames because camera jitter makes a tile's hidden depth differ frame to frame.

#### Hidden clusters

`Hair.ClusterState` (per cluster of every instance; `HairInstanceGPU::clusterSeenBase`): the frame a cluster last drew a pixel in front of the hidden depth, and its **detail scale** which the select pass moves a step a frame toward a target (1 if it drew in the last two frames, else `hidden_detail`) and multiplies `l` by. A hidden cluster keeps a quarter of its strands in the pool **at their true width at that level** (`widthDetail`; drawn fat they poked through and flickered), and the voxelizer scales what it deposits (`densityScale`) so density stays the whole cluster's. A cluster entering view is drawn with its kept strands and has all of them 4 frames later. The scale is held for the first 3 frames after the culled rasterizer takes over; it is not applied in direct frames.

| `hair.render` field | Default | Meaning |
|---|---|---|
| `raster` | `auto` | `direct`, `culled` or `auto` (lets go a tenth below the threshold). `ORGHAIR_RASTER` sets the start value. |
| `auto_width_pixels` | 0.75 | Widest strand on screen (at the middle of the groom bounds) from which `auto` culls. |
| `first_pass` | `previous` | `previous`, `prefix`, `both`, `all`. |
| `opaque_coverage` | true | Whole-pixel strand saturates coverage (both rasterizers); off: adds 1 and disables `occlude_opaque`. |
| `occlude_opaque` | true | Whole-pixel strand hides hair behind it. |
| `occlude_saturated`, `saturation` | true, 10 | |
| `hidden_detail` | 0.25 | Share of strands a hidden cluster keeps in the pool (1 = all). |
| `detail_rate_up`, `detail_rate_down` | 0.25, 0.02 | Detail-scale movement per frame. |
| `hint_decay` | 0.8 | Share of the difference kept a frame by the first-pass guess; 0 = last frame only. |
| `raster_profile` | false | Count wave loop iterations (`wave_iterations`). |
| `late_pass` | true | false (measurement only): late pass draws nothing, hair is missing. |

Not built: a guess surviving camera jitter, a segment-count limit per tile, 32-bit layer keys, baked occlusion, tile-sorted first pass, use of hidden depths by the shadow view.

### The coverage target

`Hair.Coverage` (`R32_UInt`, render size) with `coverage_accumulate` on (or in the layered path, always): `InterlockedAdd` of
coverage of every in-front footprint pixel, written or not, in units of 1/65536 (`HAIR_COVERAGE_UNIT`), cleared every frame
(Indiana Jones additive coverage). The culled rasterizer splits it into `Hair.Coverage` (in front of the split depth) and
`Hair.CoverageFar`; the composite adds them. Counters `pixels_covered`, `coverage_sum` do not need the target. The joint rule
is end to end in both coverage modes.

### The resolve

`Hair::Resolve` (surface path): one thread per pixel of the visibility target. Hair needs no extension point because every
target is a named renderer resource a plugin pass can declare for UAV. From the key it finds the visible
cluster/strand/segment, projects as the rasterizer did, takes the pixel centre's nearest point on the segment
(perspective-correct parameter) and gets world position, previous position, width, tangent.

| Target | Written |
|---|---|
| `Builtin::Surface::BaseColorOpacity` | instance base colour, opacity 1 |
| `Builtin::Surface::NormalRoughness` | shading normal (direction to the camera with the along-strand part removed, so a strand lights as a cylinder) and roughness |
| `Builtin::Surface::SpecularAo` | F0 0.04, AO 1 |
| `Builtin::Surface::Emissive` | 0 |
| `Builtin::Surface::Motion` | current minus previous NDC position, both unjittered |
| `Builtin::Surface::Identity`, `Records`, `SlabHeader` | through the material system's `materials.surface.write` (`MaterialsWriteSurface`, `MaterialsShaders/include/materialSurfaceWrite.hlsli`, which `hairSurfaceWrite.hlsli` includes), material path (the placeholder is one slab; slab plan P5b.3): record at the pixel's index, family `SARP_SURFACE_HAIR`, payload profile 0, the slab flag, no material row (`SARP_SURFACE_NO_MATERIAL_TABLE`), slab header Single (one closure, tier 0) |
| `Builtin::PrimaryCamera::LinearDepthMap` mip 0 | linear view depth (other mips built after) |
| `Builtin::PrimaryCamera::ProjectedDepthTexture`, `Builtin::Surface::DeviceDepth` | `-M22 + M32/depth` of the unjittered projection |

Not written: `Payload0/1` (profile 0 reads zero), `Builtin::PrimaryCamera::DepthTexture` (hardware depth, compute cannot
write it; SSR, specular IBL, RT reflections and debug spheres see the surface behind hair), the opaque visibility buffer (RT
shadows/reflections, CLod inspection see behind hair), `Builtin::DebugVisualization`. Material is a placeholder dielectric. A
hair BSDF would need its own payload profile or target. Motion vectors use the evaluate pass's previous positions with the
camera's current/previous view and unjittered projection (`ComputeClodMotionVectorFromPrevWorld`), so LOD changes do not
appear as motion. Hair receives shadows (VSM marks pages from the resolve's depth) and casts none on this path.
`pixels_resolved` = `Hair.Counters` row 16.

### The layered path

`hair.render {path:"layered"}` turns the resolve off and: the rasterizer keeps three layers and always accumulates coverage,
`Hair::Shade` lights every drawn vertex, `Hair::Composite` blends the layers over the lit frame. Scheme from *Strand Hair in
Indiana Jones and the Great Circle* (SIGGRAPH 2025); differences noted below.

**Shading per strand vertex** (`Hair::Shade`, `hairShade.hlsl`) writes lit colours to `Hair.PoolColors` (three halves in a
`uint2`; frame number in the fourth half is the mark) for the rows the rasterizer marked. `Hair::ShadeList` (one thread per
pool row, one atomic per wave) gathers marked rows into `Hair.ShadeList`; the shade dispatch covers the most rows the pool can
use and groups past the GPU-known list length return (no indirect dispatch). The list is also where density-volume marches start.

- The shading point is the vertex on the centreline; one colour across the strand width; shadow edges resolve along a strand only at `segment_pixels` spacing; the tangent is between the two neighbours.
- **Hair's own light loop** (`HairShadeCS`) built from `EvaluateLightAtPoint`, `LightIncidentRadiance` (`lightModel.hlsli`), `EvaluateLightOcclusion` (`lighting.hlsli`) (the renderer's `EvaluateDirectLightingSurface` returns nothing for a light behind the surface; a fibre has no behind).
- **Response** `HairEvaluateBsdf(tangent, view, light, material, path, lobeMask)` ([`hairBsdf.hlsli`](../Plugins/Hair/shaders/hairBsdf.hlsli)): radiance toward the viewer per unit irradiance on a plane facing the light (cosine included). `path` (`HairLightPath`) = fibres in the way (marched in the density volume) plus the scatter table. **This is how hair shadows itself**; an instance without a volume is lit by every light in full.
- **Lights** `lights`: `list` (default, every active light with a range test) or `grid` (the light grid's forward run, [lighting.md](lighting.md#the-light-grid); exists only in a recipe with `ClusterLodAlphaTechnique`; without clustered lighting there is no grid and `list` is used; in the demo it leaves hair in front of sky/floor unlit in tile-sized blocks). `list` is right everywhere.
- **Shadows**: looked up at the vertex with the "normal" set to the light direction (receiver offset moves the lookup a few shadow texels toward the light). The VSM only holds pages pixels of the frame depth asked for, and hair is not in that depth: a vertex whose page nothing asked for reads up to 2 coarser clipmaps (`shadow_coarser`), then is lit (`shadow_missing`); also lit when it reads an undrawn texel (`shadow_cleared`). Errors are always toward light, never a false shadow. In stochastic lighting mode there is no shadow map entry for a non-surface receiver: hair is lit unshadowed.
- **Environment** ([The environment](#the-environment)) is added only in a frame with image-based lighting, times `ambient`.

**The composite** (`hairComposite.hlsl`, one thread per pixel). For each layer, nearest first, `HairReconstructHit`
(`hairHit.hlsli`, shared with the resolve) finds the hit; coverage `c` from segment and width (the rasterizer's arithmetic),
colour `L` from the segment's two vertex colours:

```
front:      colour = sum_i T_i * c_i * L_i,   T_i = prod_{j<i}(1 - c_j)
remainder:  r = coverage target - (c_1 + c_2 + c_3)       (only where all three layers are held)
            a = T_3 * (1 - exp(-r));  colour += a * (sum w_i L_i) / (sum w_i),   w_i = c_i * 0.25^(3-i)
alpha = 1 - T_3 + a;   scene colour = colour + scene colour * (1 - alpha)
```

Three layers are blended exactly (<= 3 strands: no approximation); a layer behind a whole-pixel strand is not looked up; in
culled frames a pixel whose hidden depth hair lowered has its remainder taken as saturated. The remainder weights come from
the Indiana Jones deck; **differs from the deck**: the deck converts the whole sum with a fitted quadratic and subtracts the
front three's, here only the unaccounted coverage is converted (`exp`), so the front is exact; one coverage-1 strand beyond
the third layer is under-counted (63% instead of 100%). Blended premultiplied over `Builtin::Color::HDRColorTarget`, after the
opaque frame is lit.

**Depth and motion**: a pixel whose hair alpha >= `depth_alpha` (0.5) takes the nearest layer's `Builtin::Surface::Motion` and
`Builtin::PrimaryCamera::ProjectedDepthTexture` (read by motion-vector dilation, upscaler, lens passes); below it keeps what is
behind. The linear depth map and `DeviceDepth` are **not** written (earlier readers have already run; the next frame's history
would otherwise cull/reproject against half-covered hair).

**Reactive mask** `Hair.ReactiveMask`: `reactive_strength` x the share of the pixel that does not move as its vector says x
motion difference (reaching 1 at `reactive_pixels`). Handed to the upscaler through
the host's upscaler hints (`org::modules::IUpscalerHintsService`, which BasicRenderer serves with its private `br::render::SetUpscalerReactiveMask`):
DLSS SR bias-current-colour hint / FSR reactive mask; null removes it; DLSS-RR and no upscaling ignore it. The runtime sets it
while layered with `reactive` true and clears it otherwise.

| `hair.render` field | Default | Meaning |
|---|---|---|
| `path` | `surface` | `surface` or `layered`. |
| `depth_alpha` | 0.5 | Alpha from which a pixel takes hair's depth and motion vector. |
| `coverage_saturation` | 0 | > 0: coverage adds stop at this many pixels' worth. |
| `reactive` | true | Give the upscaler the reactive mask. |
| `reactive_strength`, `reactive_pixels` | 1, 1 | |
| `ambient` | 1 | Environment-term scale. |
| `lights` | `list` | `list` or `grid`. |
| rasterizer fields | | [The culled rasterizer](#the-culled-rasterizer). |

**What the rest of the frame sees**: hair is in no surface target, linear depth or opaque visibility buffer, so VSM page
marking, AO (hair gets none and casts none on the scalp), the light grid's depth bounds, deferred shading, stochastic
lighting, SSR/RT reflections (hair is in no reflection and reflects only the diffuse environment) and specular IBL work on the
scene without hair. Bloom and the tonemapper see it as scene colour; the upscaler, dilation and lens passes see its depth and
motion where taken.

Not there: shadows from spot/point lights, anti-aliasing of strands wider than a pixel, sorting against the renderer's other
transparents, more than one motion vector a pixel.

### The density volume

On the layered path every groom a view shows gets, every frame, a voxel box of hair density (`hair.volume`); the shade pass
marches it from every lit vertex toward each light and four environment directions. Nothing outlives its frame.

**Which grooms and how fine** (`PlanVolumes`, CPU): an instance gets a volume when `OnScreenExtent` > 0. The box is the rest bounds grown by `margin` (a tenth of the longest side) in the space the roots follow (entity or attach bone; `per_root` follows its entity). Voxels are cubes: `voxel_pixels` (8) on screen at the groom's distance, no smaller than gives `max_resolution` (96) along the longest side. **Budget**: `Hair.VolumeVoxels` (2,097,152 x 4 B) is handed out in instance order anew each frame; `voxel_budget` (0 = buffer) caps the total; over it every volume is enlarged by one factor (bisection; `coarsening`), never coarser than 2 voxels long; if still over, smallest-on-screen instances get none (`dropped_volumes`) and are lit without a volume. An instance whose matrices the CPU lacks gets none (`unknown_instances`).

**A voxel** is one `uint` (`HairVolumeGPU`): bits 30..0 = fibre density (sum of length x diameter over the voxel volume, units 1/4096 per metre; a ray crosses density x sine of its angle, a march uses mean sine pi/4 `HAIR_VOLUME_ISOTROPIC_SINE`, no directions kept); bit 31 = scalp.

**Filling** (`Hair::Voxelize`, `hairVolume.hlsl`, after evaluate): clear, then one thread per pool row; a segment-starting row deposits length x diameter at one point per voxel of its length (4 max). From the **pool, not from what was rasterized** (the groom's interior is in its volume however little is seen); the same density at every LOD (pool widths carry the coverage-correct scale; hidden clusters scale deposits by `densityScale`); spread over 8 voxels (`splat trilinear`; `nearest` = an eighth of the atomics); shares rounded stochastically by a number fixed per pool row so there is no flicker; hair outside the box is not in it (`volume_outside`).

**Scalp**: a strand's first segment marks the voxels under its root (`scalp_depth` 3 voxels, starting 2 voxels along the strand direction into the head) as scalp; a march reading it ends with nothing arriving. Where no hair grows there is no shell.

**Marching** (`HairMarchVolume` in [`hairVolume.hlsli`](../Plugins/Hair/shaders/hairVolume.hlsli)): from `bias` (1) voxels along the ray to where it leaves the box (or reaches a spot/point light), `steps` (8) samples toward a light, `environment_steps` (4) toward an environment direction; sample `i` of `n` at fraction `((i+offset)/n)^2` (short steps near the vertex); the first two samples trilinear, the rest one voxel; `offset` is the vertex's own number (`jitter vertex`) or per frame (`jitter frame`). The bias skips the voxel(s) where deposits spread beside the vertex. A layer thinner than a voxel is one density to every vertex in it. Arithmetic is [`HairVolumeShared.h`](../Plugins/Hair/include/ORGHair/HairVolumeShared.h), shared with `HairCoreTests`.

| `hair.volume` field | Default | Meaning |
|---|---|---|
| `enabled` | true | Off: no volume, hair lit as before it existed. |
| `dual_scattering` | true | Off: fibres in the way only shadow. |
| `voxel_pixels` | 8 | Voxel side on screen at the groom's distance. |
| `max_resolution` | 96 | Most voxels along the longest side. |
| `voxel_budget` | 0 | Most voxels over all volumes; 0 = 2,097,152. |
| `steps`, `environment_steps` | 8, 4 | |
| `bias` | 1 | Voxels skipped at a march's start. |
| `density_factor` | 0.7 | Zinke's `d_f` = `d_b`. |
| `margin` | 0.1 | Box growth as a share of the longest side. |
| `scalp_depth` | 3 | Voxels of scalp shell under every root; 0 = none. |
| `splat` | `trilinear` | or `nearest`. |
| `jitter` | `vertex` | or `frame`. |

Reply also has `volumes`, `voxels`, `voxel_bytes`, `capacity_voxels`, `budget_voxels`, `high_water_voxels`, `coarsening`,
`largest_resolution`, `smallest_voxel`, `largest_voxel`, `dropped_volumes`, `unknown_instances` (also in `hair.stats`
`volume`, with each instance's `volume_resolution`, `volume_voxel_size`). Not built: directions in the volume, a volume lookup
from opaque surfaces (hair's shadow on the head), the volume as simulation input (Voxelize runs after Simulate).

### Shadow casting

On the layered path hair is drawn into the sun's [virtual shadow map](lighting.md) (`hair.shadows`, on by default); it shadows
ground, head and everything taking the sun's shadow through the deferred path. `HairExtension` is a writer of the virtual shadow map
([`VSM/VsmWriter.h`](../Plugins/VirtualShadows/include/VSM/VsmWriter.h): `BrHairExtension` implements `vsm::IWriter`,
as SARP grass does) and gathers three passes that run after the shadow map decides which pages take depth and before any
lookup. All in [`hairShadow.hlsl`](../Plugins/Hair/shaders/hairShadow.hlsl); no core file was changed. On the surface path
hair casts no shadow. The provider reaches the sun's 22 orthographic clipmaps only (pages of 128 texels, existing where a
main-view pixel asked); spot/point faces are not offered.

- **Which hair** (`Hair::ShadowSelect`): one dispatch per instance, one thread per cluster, independent of the main view. A cluster is kept when its sphere, seen from the sun, lies over a page some clipmap draws this frame (so a groom behind the camera whose shadow falls in view is kept; one whose shadow falls on nothing in view is kept only for its own head's pages). **Detail from the shadow texel**: `l = clamp((spacingTexels/(errorPixels*detailScale))^detailExponent, minDetail, 1)` with the finest clipmap's texel; `detail_scale` 2. **Vertex level from the texel alone** `f = log2(lengthTexels/segmentPixels)` without `detail_scale` (a bent strand with fewer vertices runs along chords inside its shape; fewer strands cost nothing of the kind). One level for every clipmap a cluster is drawn into (the finest's).
- **Own list and pool**: `Hair.ShadowClusters` + `Hair.ShadowClusterMasks`, `Hair.ShadowPoolVertices`/`SegmentIds` (a quarter the main pool, 1,048,576 rows; 38 MB with list); not shared with the main view's (different selection). Overflow dropped and counted (`shadow_overflow_clusters`); unlike the main pool it has no budget ([S17a](#s17a-results)), so a full shadow pool drops different clusters each frame.
- **Evaluation** (`Hair::ShadowEvaluate`): `HairEvaluateCS` with `HAIR_EVALUATE_SHADOW`, from the same guide rows of the same frame. **A groom out of view casts the shadow of its rigid pose** (unseen instances are not simulated; the shadow takes the simulated shape in the frame the camera turns to it); counted `shadow_unseen_strands`.
- **Raster** (`Hair::ShadowRaster`, `HairShadowRasterCS`): one thread per pool row; a segment is drawn into every clipmap its cluster was kept for as a strip >= 1 texel, segments end to end; stops if the strip touches no page taking depth this frame; depth is linear along the light via `VsmWriterWriteDepthAtVirtualTexel` (atomic min, marks the page as holding content); capped at 1,024 texels in a clipmap (`shadow_segments_capped`).
- **Coverage**: a texel is written with probability = the strand's coverage of it (true width over strip width); the lookup's rays and the upscaler average that into partial shadow. `temporal` (default; hash of texel, strand, clipmap, frame: smooth in a still view), `fixed` (no crawl but texel-sized blocks several pixels wide), `opaque` (every texel written).
- **Layers, caching, invalidation**: hair is a deformable caster (`vsm::CasterMobility::SkinnedOrDeformable`). In dynamic clipmaps (the ones receivers read within the radius asked for) it writes the dynamic layer redrawn every frame; in the others it writes cached pages when drawn (stale until redrawn). `BrHairExtension::RequestedDynamicRadius` asks for `dynamic_radius` (16 m) while hair casts. `HairRuntime::PlanShadows` (CPU, per frame) enqueues invalidation bounds (sphere before and after) for a groom whose matrix changed, that is simulated (counts as moving), that starts or stops casting, and for every groom when a draw-affecting control changes; a standing groom enqueues nothing. The queue only applies deformable bounds to non-dynamic clipmaps.
- **Hair's own shading: no double shadow.** The volume already shadows hair with hair; with hair in the map a vertex with a volume asks two narrower questions (`hairShade.hlsl`): (1) what is in the way **outside** the groom's box (the soft `EvaluateLightOcclusion`, started where the ray to the sun leaves the box); (2) what **opaque** thing is inside the box (the head), via `CLodVirtualShadowLookupDirectionalOcclusion` given the shadow map's **cached pages** (rigid casters, no hair in dynamic clipmaps): an occluder nearer the sun than the vertex by more than `receiver_bias` + 2 texels and within the box shadows it fully. Consequences: the second answer is one texel (hard); **a skinned head shadows its own hair only through the volume's scalp shell**; in non-dynamic clipmaps the cached pages hold hair and the second question is not asked. A vertex without a volume is looked up as before and is shadowed by its own groom's hair in the map. Rejected: leaving one texel in sixteen free of hair for hair receivers (holes in the ground shadow).
- **Resolution**: near the camera a receiver reads about the fifth clipmap (~2 cm texel); lookups start two texels off the surface, so the shadow on the ground is a 2 cm silhouette and **hair within about 4 cm of the head casts nothing on it**. Lowering the VSM LOD bias (`clodDirectionalVirtualShadowAutoLodBias` off, `clodDirectionalVirtualShadowLodBias` 2) gives sub-2 mm texels and the head shadow appears.

| `hair.shadows` field | Default | Meaning |
|---|---|---|
| `enabled` | true | Off: hair in no shadow map, passes record nothing. |
| `detail_scale` | 2 | A shadow texel counts as this many pixels in the strand-count rule. |
| `force_detail` | 0 | > 0: every cluster takes this `l` in the shadow view (vertex level stays the texel's). Testing. |
| `coverage` | `temporal` | `temporal`, `fixed`, `opaque`. |
| `receiver_bias` | 0.005 | Metres on top of two texels for the opaque in-box occluder test; 1 effectively disables it. |
| `dynamic_radius` | 16 | Metres from the camera within which hair asks for dynamic redraw. |

Reply also: `active`, `instances`, `moved_instances`, `invalidations`, `total_invalidations`, `dropped_invalidations`,
`sun_clipmaps`, `dynamic_clipmaps`; GPU counts in `gpu_frame`.

**Spot and point lights** get no hair shadow; a provider drawing into local faces would need from the core: the faces in the
build context (live count, slices, light, near/far, cube, dynamic, perspective view), a depth write that writes **every mip
the caster covers** ([lighting.md](lighting.md#pages)), active-block lists for the faces' slices, and invalidation bounds
reaching faces. An alternative: a full-screen pass marching each groom's volume from opaque pixels to each local light (needs a
per-light occlusion input to the deferred loop, `DirectLightingOptions::sunOcclusion` is sun-only). Neither is built. Not
built also: LOD per clipmap, shadows of simulated hair for out-of-view grooms, hair shadow on the surface path, transmitted
colour (a shadow is grey).

### The hair shading model

Layered-path fibre response: the real-time form of Marschner et al.: **R** (white primary highlight), **TT** (coloured,
forward, glows against the light) and **TRT** (strongly coloured secondary highlight), each M (longitudinal) x D (azimuthal) x
A (Fresnel and absorption). One text for shader and CPU: [`HairBsdfShared.h`](../Plugins/Hair/include/ORGHair/HairBsdfShared.h)
compiles as HLSL and C++; `hairBsdf.hlsli` includes it and adds material and entry point; `HairBsdfTests.cpp` checks the same
file (no GPU self-check). `HairSampleBsdf`/`HairPdfBsdf` are declared with no bodies (for a path tracer).

**Conventions**: `tangent` root to tip; `view`, `light` point away from the shading point; inclination = angle above the plane
normal to the fibre toward the tip (`sin(theta) = dot(tangent, dir)`); `phi` the azimuth between the two. `HairBsdfEvaluate`
returns radiance toward the viewer per unit irradiance on a plane facing the light (pbrt's `f` x `|cos theta_i|`); callers
multiply by incident radiance, no cosine. Far-field (integrated over fibre width): one colour across a strand.

| Part | Form | Source |
|---|---|---|
| M, every lobe | Gaussian in `sin(theta_i)+sin(theta_o)` about the lobe's shift, normalized over `sin(theta_i)` | Karis 2016 |
| M width | std `0.726b + 0.812b^2 + 3.7b^20` (R, `b = beta_m`), half for TT, twice for TRT | pbrt |
| M shift | `-sin(2 alpha)` R, `sin(alpha)` TT, `sin(4 alpha)` TRT | pbrt / Karis |
| scaled for the view | each lobe divided by the share of its Gaussian on real directions (<= 10x) | ours (keeps energy at grazing views) |
| D, R | `cos(phi/2)/4`; A: Schlick at half angle, `F0 = ((1-eta)/(1+eta))^2` | Karis |
| D, TT | logistic about `pi`, scale `sqrt(0.35^2 + s^2)`, `s = sqrt(pi/8)(0.265b + 1.194b^2 + 5.372b^22)` (`b = beta_n`) | Karis + pbrt |
| A, TT | `(1-f)^2 T`, path through the middle (`h=0`), `T = exp(-sigma_a 2/cos theta_t)`, `f` Fresnel averaged over the width in closed form | Frostbite / Karis; averaging ours |
| D, TRT | von Mises `0.75 exp(kappa(cos phi - 1))`, `kappa = 17 clamp(1.5(1-beta_n), 0.15, 1)` | Karis / Frostbite |
| A, TRT | `(1-f)^2 f T^2` at `h = sqrt(3)/2` with `eta' = sqrt(eta^2 - sin^2 theta_d)/cos theta_d` | Karis / Frostbite / pbrt |

Karis's base-colour-power absorption and fitted TT offset are not used: absorption is physical so the material is Chiang's.
Karis's multiple-scattering term (an "artistic hack") is unused; the model is Zinke et al. 2008 dual scattering over a density
volume. Check results (`HairBsdfTests`): white furnace at most 1.002, at least 0.757 (the orders after TRT are absent, pbrt
gives them 0.6% at 0 degrees and 5% at 70); within 5% of pbrt lobe by lobe up to 40 degrees except brown TT (-20% at 0) and R
at 40 (-11%); at 70 degrees R is 37% under, TT 13% over, TRT 30% under; reciprocity holds before the view scaling and is
deliberately broken by it.

#### Material parameters

Chiang's parameters, the same as pbrt's `HairBxDF`, per instance (`HairInstanceGPU`), set by `hair.attach`/`hair.material`.

| Field | Default | Meaning |
|---|---|---|
| `sigma_a` `[r,g,b]` | `[0.838, 1.394, 2.74]` (brown) | Absorption per fibre diameter. |
| `beta_m` | 0.3 | Longitudinal roughness, 0-1 (0.05 minimum in the shader: hair is lit at vertices). |
| `beta_n` | 0.3 | Azimuthal roughness, 0-1. |
| `alpha_degrees` | 2 | Cuticle tilt. |
| `eta` | 1.55 | Index of refraction. |
| `melanin_variation`, `roughness_variation` | 0.15, 0.1 | Per-strand: `sigma_a` x `1 + mv*r`, `beta_m` x `1 + rv*r'`, `r,r'` in [-1,1) from a hash of cluster and place, stable across frames and LOD. |

pbrt's offset `h` has no counterpart (integrated over). R's cone is turned toward the root, so on draped hair the white
highlight sits toward the tips from the coloured one; a path tracer must give its `HairBxDF` the curve direction that turns R
the same way. `sigma_a` is given directly or by (last given wins): `preset` (`black`, `brown`, `blond`, `red`, `grey`, `white`
= melanin/redness 8/0, 2/0, 0.15/0, 0.6/0.9, 0.03/0, 0/0); `melanin` + `redness` (`eumelanin (0.419,0.697,1.37)` x
`melanin(1-redness)` + `pheomelanin (0.187,0.4,1.05)` x `melanin*redness`); `hair_color` (Chiang's reflectance fit with
`beta_n`; darker than the colour without multiple scattering).

#### Multiple scattering

[`HairScatterShared.h`](../Plugins/Hair/include/ORGHair/HairScatterShared.h): Zinke et al. dual scattering, shared with tests.
With expected fibre count `n` from the march: direct share `exp(-n)` lights the fibre through its own lobes; `T_f - exp(-n)`
with `T_f = exp(-n(1-a_f))` arrives forward scattered (widened lobes, azimuth averaged over the half circle facing the light,
times `density_factor`); the **local** backscatter lobe (`f_back`, `A_b`, shift `Delta_b`, variance `sigma_b^2`) is lit by
direct + forward light. **Scatter table**: `HairScatterMakeRow` sums the scattering function itself on the CPU, 16 rows per
instance (0-85 degrees inclination), `Hair.ScatterTables`, rebuilt when the material changes (cached by material; a strand's
own absorption/roughness offsets are not in it). Departures from the paper: real-valued Poisson fibre count, Gaussians in
`sin(theta_i)+sin(theta_o)` with integrals preserved, `N^G` by closed forms/4 samples, backscatter `(1+cos phi)/(2 pi)`,
inclination at the shading point for all fibres, no `pi` on `f_back` under scattered light. Not from the paper: the scalp
shell, the bias, isotropic sine.

#### The environment

`HairBsdfEnvironmentSample` gives four directions and weights; the radiance is the renderer's second-order SH of the
environment (cosine-convolved; the 8-bit prefiltered map clips the sky and is not used). Each lobe is left on the cone the
fibre mirrors the view into (R and TRT on the viewer's side, R and TT on the far side). **With a volume** each direction is
marched (`environment_steps`) and takes `HairBsdfEnvironmentWeightDual` for the fibres that way (direct + forward scattered +
backscatter share). **Without one** (`hair.volume {enabled:false}` or over budget): TT is left out and R is scaled by
`saturate(dot(light, view) + 1)`.

#### What the tests establish

`HairScatterTests.cpp` (on the shader texts): the scatter table within 0.74% (attenuations), 0.47% (spreads), 0.002 (shifts)
of a fine double-precision integral; dual scattering never negative/non-finite, direct part bit-identical to the single fibre
with no fibres in the way, more fibres never more light, backscatter energy `d_b A_b` within 3%; a known-density slab built
and marched on the CPU recovers 99.2% of the density, counts 1.53-1.60 fibres vs 1.571 for 4-64 steps, and **1.57 for the
same slab with a fifth of the strands five times as wide** (density invariance under LOD); the bias removes what is within a
voxel (0.087 -> 0.007 fibres from a lit face at 1 voxel). `HairBsdfTests.cpp`: never negative/non-finite over 200,000 random
inputs; absorption monotonic in melanin; mappings are pbrt's.

### Shaders

In [`Plugins/Hair/shaders/`](../Plugins/Hair/shaders); BasicRenderer's build stages them (`hair_stage_module_shaders`) into `HairShaders/` in the renderer's runtime
root, with `HairGPUTypes.h`, `HairRuntimeGPUTypes.h`, `HairLodShared.h`, `HairBsdfShared.h`, `HairScatterShared.h`,
`HairVolumeShared.h` (and the later `*Shared.h`) in `HairShaders/Hair/`; compiled at run time. BasicRenderer's implementations of the interfaces are in its `shaders/host/hair/` (the `"HairHost/"` prefix). Include by path from the
runtime root (`"HairShaders/hairStructs.hlsli"`); the main file is compiled from memory so has no folder. `hairStructs.hlsli`
includes the type headers; `hairCommon.hlsli` has shared helpers (main camera, root following, point decoding, visibility key,
`HairGuideIsSimulated`, blending); `hairGuideSkin.hlsli` how a point follows a guide; `hairHit.hlsli` re-finds a pixel's point
from a key (resolve, composite); `hairShading.hlsli` marks and vertex-colour packing; `hairBsdf.hlsli`,
`hairVolume.hlsl`/`.hlsli`, `hairShadow.hlsl` (includes the VSM's writer contract `VsmShaders/vsmWriter.hlsli`),
`hairShade.hlsl` (includes `lighting.hlsli`), `hairRasterCulled.hlsl`, and the simulation files
`hairSimulate.hlsl`, `hairRod.hlsli`, `hairCosserat.hlsli`, `hairGrid.hlsl/.hlsli`, `hairDrag.hlsli`, `hairAir.hlsl/.hlsli`,
`hairMeshField.hlsl/.hlsli`. `scripts/deploy_demo.ps1` copies the folder. After shader edits run the preprocessor/warm the
shader store before timing.

### Costs and memory

Figures are from the development machine (GeForce RTX 5070 Laptop GPU, 12 GB), `BasicRendererDemo` in raster mode, 2560x1600
render and output (DLSS at native) unless a row says DLSS Quality (1707x1067 render, same output). Times are GPU milliseconds
from the statistical profiler at a 3% half-width ([Timing and profiling](#timing-and-profiling)). The one-off measurement
scripts are not in the tree; the scenarios under `Scripting/Scenarios/hair/` are. The cost tables are the layered path.

Layered path, volume on, two shadowed directional lights, shadow casting on, default material, simulation off, jitter off (the
profiler's default, see the traps). "Hair passes" sums every hair pass including shadow passes. A frame with no hair is about
13 ms (deferred shading is 6.4 of it).

| Case | Raster (classify + raster) | Voxelize | Shade | Composite | Hair passes | Frame |
|---|---:|---:|---:|---:|---:|---:|
| Sparse procedural groom (30,000 strands), 0.8 m | 1.4 (direct) | 0.55 | 1.7 | 0.28 | 4.3 | 17.4 |
| Same, 3.2 m | 0.4 | 0.46 | 1.1 | 0.06 | 2.4 | 14.8 |
| Same, 25.6 m / 100 m | 0.13 | 0.05 | 0.07 | 0.05 | 0.36 / 0.29 | 13.2 / 13.0 |
| `wStraight` (50,000), 0.4 m, filling the view | 1.86 (culled) | 0.34 | 0.32 | 0.85 | 3.4 | |
| Same, jitter on | 3.63 | | | | 5.7 | |
| Same, DLSS Quality, jitter off / on | 0.95 / 1.91 | | | | 2.1 / 3.5 | |
| `wCurly` (50,000), 0.4 m, jitter off / on | 1.51 / 2.87 | | | | 3.2 / 5.5 | |
| `wStraight` / `wCurly`, 0.8 m | 2.8 / 2.8 (direct) | | | | 4.3 / 5.6 | |
| `wStraight`, 3.2 m / 25.6 m / 100 m | 0.55 / 0.19 / 0.16 | | | | 1.6 / 0.46 / 0.29 | |
| Fine dense groom (120,000 strands of 88 to 66 um), 0.4 m | 9.2 (either rasterizer) | 2.0 | 3.5 | 0.5 | 15 to 17 | |
| Same, DLSS Quality / at 1.6 m | 5.7 / 1.8 | 2.0 / 1.2 | 3.0 / 2.5 | | 11 / 5.8 | |
| Crowd (100 grooms, 1,004,000 strands), near camera | 1.1 | 1.1 | 3.2 | 0.14 | 6.1 | 17.4 |
| Crowd, far camera (52 m) / facing away | 0.25 / 0.2 | 0.08 / 0 | 0.45 / 0.09 | 0.06 | 1.1 / 0.42 | 14.8 / 11.6 |

Shadow casting passes (`ShadowSelect`, `ShadowEvaluate`, `ShadowRaster`) add 0.07 for one groom, 0.44 for the crowd near, 0.24
far, 0.1 facing away. The shadow map's own passes are 0.3 still and 0.85 with a simulated or swaying head.

Simulation on top (crowd, 1,024-guide grooms, hair total in ms, surface-path numbers, before the crowd tiers):

| View | Simulated | Rigid |
|---|---:|---:|
| Near camera (26 of 70 in view simulated) | 3.5 | 1.2 |
| Middle of the crowd, still / turning 6 degrees a frame | 2.8 / 4.1 | 0.75 |
| Fly-through, 4 grooms in view / none in view | 1.4 / 0.22 | |
| Far camera | 0.48 | 0.47 |
| Near, builder-default 4,096 guides (17 to 21 grooms fit; others starve) | 5.8 | 1.23 |

- `Hair::Simulate` has a floor of about 0.6 ms (0.2 for short guides) as soon as one 33-point groom is simulated: one thread's serial loop over a strand. 4,096 33-point guides cost about 1.15 ms.
- `Hair::GuideLevels` costs about 0.04 ms per thousand evaluated guides; with many grooms simulated it is the largest crowd pass. Simulate and guide levels are one dispatch (per level) over all instances; `Hair::Select` is still per instance (0.03 ms for 100 dispatches).
- Floors with nothing on screen: about 0.2 ms rigid (select, rasterizer clear and dispatch, resolve or composite). Read times under about 0.1 ms as "small", not as that figure: a small pass's time depends on what runs beside it.

| Pass | Cost follows |
|---|---|
| `Hair::Select` | Every cluster of every attached groom. |
| `Hair::Evaluate` | Drawn vertices (strand pool): 0.5 ms per 2.4 million rigid, 1.2 to 1.6 interpolated from guides. |
| Raster, direct | Footprint pixels written (about 0.06 to 0.07 ms per million, 0.1 floor); 12 ms for `wStraight` filling the view. |
| Raster, culled | Pixels still looked at: 5 per hair pixel jitter off, 19 jitter on, against about 114 direct. |
| Shade | Lit vertices, 1.7 to 2.0 ns each (0.4 before any light, 0.65 to 0.77 per light with its shadow lookup). The lobes are a few percent. |
| Voxelize / march | Selected segments 0.5 to 0.9 ns; march 1.0 to 1.4 ns per lit vertex for six marches. Coarse volumes cost more to fill (atomic contention). |
| Shadow passes | Shadow pages drawn under hair, not hair in view. |
| Composite | 0.05 floor, 0.13 for the crowd, 1.0 for 1.9 million hair pixels. |

Strands drawn fall about as 1/distance, hair pixels as distance squared: a far groom is tens of strands per pixel. Past about
25 m a groom is at its floors (0.15 to 0.3 ms) and is no longer simulated. Simulation cost by solver and groom is under
[The rod solver](#cost-and-accuracy-references); crowd simulation cost under [Crowd tiers](#crowd-tiers-and-memory-s9).

**Memory.** Layered path targets 184 MB at 2560x1600 (made on first use), visibility and coverage targets 47 MB. Buffers are
fixed capacities: memory in use follows the view, memory held does not. Guide rows are lent on demand (2.6 MB for a
1,024-guide 33-point groom, 10.3 MB at 4,096); kept shapes fill the buffer wherever more grooms are near than it holds. Groom
assets are loaded whole. The visible-cluster index is 16 bits: 63 full-size (1,024-cluster) grooms in view.

### Known limits and artifacts

Image quality:

- **Less fine contrast than the surface path** on the layered path (10% to 40% still, more on sparse hair in motion), and soft in motion: a pixel part hair, part background has one motion vector, so the upscaler reprojects one part wrongly. Sharpening after a stop takes several frames.
- **Fine self-shadowing is absent**: voxels are 4 to 5 mm at best and the nearest voxel is skipped; locks shadow, strands do not. Where light grazes a layer the outermost hair reads the hair beside it. The volume has no directions (fibre counts for light across the hair are about 10% low; light along straight hair is overshadowed).
- **Colour and brightness unvalidated**: red does not read as red, black is dark charcoal, the environment term (four directions, four samples) is about as bright as the sun's lobes, and the `beta_m` 0.3 default is a guess (0.2 or less is glossier). A path-traced reference would settle these.
- **Backlit curls show bright specks** (per-vertex shading of strands turning faster than 33 points follow); backlit `wStraight` blond has lengthwise streaks. Whether specks twinkle in motion was not checked.
- **The head's shadow on hair is stepped** (shadow-map texels, about 2 cm in the demo's configuration).
- **Hair casts no shadow on the head by default** (the receiver's lookup starts two texels off the skin). With texels under 2 mm (automatic bias off, bias 2) it does, at a cost that follows texels filled (1.1 million a frame; 12 million at bias 1). A tuft or one strand casts nothing visible. Beyond the dynamic clipmaps sparse hair's shadow is blocky (cached pages hold one frozen dither pattern). A skinned head shares the dynamic layer with hair and is not seen by its own hair's shadow lookup (a rigid head was tested; a skinned one was not).
- **Ambient occlusion and specular environment do not see hair on the layered path**; hair is in no reflection on either path; hair has no order against other transparents (graph order only).
- **Lights**: `lights` `grid` lights hair only where a froxel also holds an opaque pixel near its depth in recipes with no `ClusterLodAlphaTechnique` forward runs; `list` (default) lights everywhere. A shadow lookup with no page tries coarser clipmaps then returns lit: hair far from any surface the camera sees would be lit where it should be shadowed (`shadow_coarser`, `shadow_missing`, `shadow_cleared` were 0 in all measured views).
- **Surface-path coverage** is a slow grain in translucent parts when still (noise 3 to 9 times the opaque form's) and a streaky veil under fast camera motion; the layered path exists to remove it. `coverage` `off` stays for content needing the steadier image.
- **The vertex LOD loses area on curls** (drawn along chords): 2 to 3 levels brighter, 7% to 10% less area at 12.8 to 25.6 m. The strand LOD alone holds area and brightness. Nothing compensates yet.
- **`detail_exponent` default is 1**; 1.5 with `max_width_scale` 64 (now the default) was proposed: 9% less crowd hair time, 29% to 63% fewer strands, within noise on stills, untested in motion.
- **Reveal**: a cluster that was hidden returns with a quarter of its strands for about four frames (`hidden_detail` 1 avoids it).
- **Groom authoring**: the old test grooms (80 to 20 um strands, 8,000 to 12,000 per head in the crowd) are faint hazes with true coverage; production grooms are 5 to 10 times more strands.

Cost, capacity and behaviour:

- **The culled rasterizer misses its target in use**: 3.6 ms for `wStraight` filling the view with jitter on (1.86 off), about 2.1 ms over the 1.5 ms target. It only helps strands about a pixel wide on screen (`auto_width_pixels` 0.75). **Real-width hair (a third of a pixel) costs 15 to 17 ms at 0.4 m with either rasterizer**: about 29 strands' coverage per hair pixel and nothing hides anything. Fewer, wider strands is the lever (`force_detail` 0.35 gives 5.6 ms but visibly coarser); the select pass's rule looks at strand spacing, not depth, so cannot do it today. The Indiana Jones renderer trades count for thickness with budgets (2,000 segments a tile, 2 million a frame); not built.
- **The direct rasterizer's coverage add** is made for every footprint pixel in front of the opaque surface (65 million atomics for `wStraight` filling the view); the culled rasterizer's marked pixel removes 35 per hair pixel to 0.5.
- **Shade does not compact marked vertices**: the shade list saves 31% to 34% but marked rows are scattered.
- **Simulation visibility is the frustum's** (no occlusion test): a groom behind a wall is simulated and holds rows. A fast turn costs more (quarter-second grace after leaving, up to a second to climb to its level on entry). A groom whose head turned far while unseen starts from a wrong shape; an entering groom has lost its motion.
- **Row starvation**: grooms in view beyond the guide buffer follow rigidly (`starved`); turning over capacity is churn (hair settles in view; 1,804 ranges reclaimed over one 6-degree-a-frame station).
- **Changing render resolution with hair loaded on the layered path** (`upscaler.set` with a new quality) stops the demo: `HairRasterPass failed to record: Recording attempted to resolve an undeclared resource`. Set the quality before loading a groom.
- **Not looked into**: a floor turned and turned back leaves spheres shadowless (shadow map's); `enablePunctualLighting` off does not change the shade pass's time (graph not rebuilt); `hair_sim_lod.cs` fails "dollying away, the level never rises" about 1 run in 10 (the check now names the two samples).

## Simulation

`Hair::Simulate` dispatches [`hairSimulate.hlsl`](../Plugins/Hair/shaders/hairSimulate.hlsl) once a frame over every simulated
instance. Under the rod solver by default (S12d, `dispatch` `team`) a group's 128 threads work on its guides' points together
([The team kernel](#the-team-kernel-s12d)); otherwise one thread per guide, serial loop over its points. Thread groups are rows of `Hair.SimGroups` (`HairSimGroup`:
instance + 64 guides by rank), written by the CPU each frame, so the dispatch covers only guide levels that can hold a
simulated guide. Under the rod and (S17c) fast solvers each thread first takes the rest test (S11c, `HairRestGuide` in
[`hairSimulateShared.hlsli`](../Plugins/Hair/shaders/hairSimulateShared.hlsli)): a guide asleep that certainly stays asleep gets
there what the frame would do to it (rigid poses, frames carried, stamp, quiet steps, metrics) and stops. Off by default; `hair.sim {enabled:false}` gives the rigid evaluation back exactly. The sections below cover
the common machinery, the three solvers, the level-of-detail rules, the opt-in and default subsystems, and the media.

### Simulation machinery

**State.** `HairGuidePoint` in world space (so root motion gives inertia): position, start of last substep and its length
(velocity = difference over it), simulated position at the end of the previous frame, the rigid pose under this and the
previous root frame. A guide starts on its rigid pose at rest when its instance is first simulated, on `reset`, when sim is
turned on, and when its root moved > `teleport_distance` in a frame. An instance simulated before but not in the frame before
resumes from the shape its rows hold, at rest.

**Time.** Fixed step `step_seconds` (1/60) of `substeps` (2 since S19e, 4 before; `HairSimSettings`, `ORGHAIR_SUBSTEPS`); an accumulator yields whole steps; at most
`max_steps` (4) a frame, the excess is dropped and counted (`dropped_seconds`, `capped_frames`). Deterministic with the
scenario fixed time step. A guide takes extra substeps (up to 64, `HAIR_SIM_MAX_SUBSTEPS`) when its root, fastest point or an end
of one of its colliders (S11b: those its broad phase keeps) would cover > 8 mm in one (`HAIR_SIM_SUBSTEP_TRAVEL`). A frame with no step still moves root and colliders
(kinematic points go to the root frame, colliders applied, stretch solved, velocity kept). S18a (`relative_substeps`, default on): the
travel is the less of that world travel and the travel relative to the instance's rigid pose path (`HairRodPoseCarry` from the frame's
start pose to its end): the pins ride that path exactly, so the root's travel drops out; the fastest point's velocity less the path's
velocity at that point; `HairBroadMask`'s kept colliders' travel less the path's motion at their capsule ends or mesh-field box corners
(`HairColliderRelativeTravel`, plus a field's own deformation). Relative travel alone was worse (below). Turns take 23-30% fewer substeps and
drops 7-31%; the CPU reference (`HairRodCpu.h` `Frame`) still counts world travel. `fast_substeps` (option) gives the fast solver its own base
count. Metric `substep_sum` (substeps summed over the guides in frames that step) measures the work ([S18a results](#s18a-results)).
S19e: with a base of 2 the travel rule is unchanged (8 mm a substep, at most 64), so a guide that travels more than 16 mm in a frame takes
what it took at a base of 4 and only slow or still guides take fewer; the theta step and the rod's twist predictor follow each substep's
own length (a guide raised to 4 or more substeps by travel runs plain backward Euler, as at 4). The rod's guard splits each base substep
into 32 ticks and gives a frame `HAIR_ROD_GUARD_HALVING_BUDGET` (32) halvings a base substep, so at 2 its shortest part is 1/3,840 s and
its budget 64 halvings a frame (128 at 4); `guard_capped` was 0 in every Tier R stress case ([S19e results](#s19e-results-stage-12-summary)).

**Solvers** (`hair.sim {solver}`; changing it restarts every guide; `ORGHAIR_SOLVER` sets the start value):

- `rod` (default): Kirchhoff rod, material frame per segment, bend/stretch/twist in one banded direct solve with unilateral contact, [The rod solver](#the-rod-solver).
- `fast` (`current` before S17c, still accepted): XPBD, a direct bend solve (S17d2), anchored shape pull, exact stretch solve, the groom's material; the cheap tier (0.2-0.5x rod's `Hair::Simulate` in motion; curls stretch under hard motion, hair sags off its groomed shape). Also per groom (S17b, `hair.load`/`hair.attach`/`hair.material {solver}`). [The fast solver](#the-fast-solver).
- `cosserat`: Stable Cosserat Rods prototype, [The Cosserat solver](#the-cosserat-solver).
- Deleted: the `sagfree` solver, Gauss-Newton bend rows, `rod_exact_bend`, `rod_fold`, `rod_admit`, `rod_pose_path`, `rod_smooth_path`, `rod_stretch_bound` toggles and selective refinement (their behaviours are now always on or gone).

#### Colliders

**Scene colliders (S11d).** Every collider is stored once, in world space, whatever the instances it touches. The CPU writes a row
of `Hair.SceneColliders` (`HairSceneColliderGPU`, 64 B) for each: a capsule (a sphere is a zero-length capsule) in its entity's mesh
space, or a mesh field ([Mesh collision](#mesh-collision-s8a)), following that entity's transform and optionally one joint of its
pose. `Hair::Colliders` (`hairColliders.hlsl`, before `Hair::MeshField`) turns each row into a `Hair.ColliderStates` row
(`HairColliderStateGPU`, 192 B): its transform's pose at the frame's start (the model the simulation bound the frame before, from
`Hair.SimPrevious`'s collider-entity rows, the S10e/S11a rule; the publication's previous model in the first frame a list names the entity again) and end, the capsule's ends at both, flags moved (its transform changed
at all, or its field was skinned anew), posed (it turned or scaled), its travel, how far its origin went, and its swept box (both
ends or a field's box corners at both poses, grown by the radius and the pose path's bulge).

Each instance has a list (`Hair.ColliderLists`, at most `HAIR_MAX_COLLIDERS_PER_INSTANCE` = 32, `HairInstanceGPU::colliderListBase`),
planned on the CPU each frame (`State::PlanColliders`): its own colliders (`hair.colliders`), its mesh fields (`hair.mesh_collider`),
then the scene's (`hair.scene_colliders`) whose box, swept over this and the last frame, comes within the instance's reach (the
groom's bounds' middle through its transform or attach joint, grown by `Asset::gridRadius`, which no strand leaves, and 2 cm; 0.5 m
more for per-root skinning). Entries past 32 are dropped and counted (`hair.scene_colliders` `dropped`). An entry on the instance's
own entity is flagged own: it starts the frame at the guide's root shift and is never placed by the teleport rule, as the instance's
colliders always were; any other collider whose origin goes further than 0.512 m in a frame (`HAIR_SIM_COLLIDER_TELEPORT`) is placed,
not swept. Every collider takes the pose path (its transform's `HairRodPoseLerp` at the substep's share) when it turns, and the
chord otherwise; friction takes the material point's motion from its own poses.

The simulate pass's thread group (one instance's guides) copies the list's states into groupshared memory first
(`HairLoadGroupColliders`; S11d measured this against reading the buffer in the loops, [S11d results](#s11d-results)); every collider
loop reads them by list slot through the guide's mask, with no per-thread copies. A point inside `radius + collision_margin` (2 mm) is
put on the surface; under `fast` it loses its groom's `kinetic_friction` share of its relative sliding speed, under `rod` it gets Coulomb friction against
the collider's material point. The two kinematic points are not collided; hair does not collide with hair (except through the opt-in
[guide contacts](#guide-contacts-s10b)). Admission codes are 8 bits a contact (list slot; 254 a field's second face, 255 none).
Evaluated (non-simulated) guides and interpolated strands are not collided; the evaluate pass's clearance metric and guided
interpolation's penalty, the grid's shielding march and the air field's bodies read the same list.

**Broad phase (S11b).** Once a frame each guide keeps a bitmask of the list's colliders that could touch it: those whose swept box
comes within the guide's box (its points' starts and rigid ends) grown by twice its fastest point's travel, the velocity change air and
gravity can give over the frame, the head turn's bulge, the margin and 1 cm (`HAIR_SIM_BROAD_SLACK`), then grown again by the kept
colliders' travel and retested (an own collider's box grown by the root shift). Every collider loop (projections, contact normals,
admission, friction, tunnel count, guard futility and squeeze, covered guides, field faces) iterates only the mask, in slot order; the
substep count, the guard's part travel and sleep take only the kept colliders' travel, a kept collider's turn or placement wakes the
guide, and a collider elsewhere costs one box test a frame. The mask is taken once, for a guide that may be awake or whose colliders
moved (S11d: one call site). The clearance metric still measures every collider. `hair.sim {broad_check}` (`ORGHAIR_BROAD_CHECK`,
measurement) also tests the left-out colliders wherever contacts are tested and counts what they would have touched (`broad_misses`,
must be 0, logged as an error; `broad_closest`); metrics `broad_colliders_mean`, `substep_histogram` (guides by substeps asked: 4, 8,
16, 32, 64). S12b: inside a guide's loops a point outside a kept collider's swept box (grown by the margin, the contact band and the
slack) skips that collider's gap in the collision passes, contact normals, admission, field faces and a capsule's projection
(`HairColliderFar`; the same results, as no test there acts on a gap that large).
**Covered guides (S11a).** A rod guide whose point 1 ends the frame more than 2 mm inside a collider (`HAIR_ROD_COVER_INSIDE`: a prop resting in the scalp, a content or animation error) holds the run of its points from 2 that lie inside that collider or within 1 mm of its surface (`HAIR_ROD_COVER_BAND`) where they are on the root's frame: they are pins for the frame (`rig.pins`, so the solve, stretch passes and collisions treat them as S7 pins do), carried with the head's pose (`HairCoverEnd`), never projected out, so no push-out becomes velocity and the guide sleeps. The rest of the guide is simulated. Decided every frame, so the run is free again, from where it was held, once the collider leaves point 1. Metric `covered_guides`. A cover's pins ([Covering hair](#covering-hair-helmets-hats-s11e)) end the run as a rig's do.

#### Simulation controls

`hair.sim`, defaults (the rod's, grid, tier and pgi fields are in their sections):

| Field | Default | Meaning |
|---|---|---|
| `enabled` | false | Simulate guides and evaluate other strands from them. |
| `gravity` | `[0,-9.81,0]` | m/s^2 |
| `damping`, `bend_compliance`, `friction` | 3, 1e-5, 0.3 | Retired in S17c (accepted, no effect): the fast solver takes its groom's material. |
| `shape_compliance` | 0.01 | s^2 at the tip, `fast`; 0 = hold rigid pose. |
| `stretch_compliance` | 0 | `fast`, per unit mass and constraint. |
| `step_seconds`, `substeps`, `max_steps` | 1/60, 2, 4 | S19e: `substeps` 2 (was 4) for both solvers; 4 is the higher-quality setting: the reference S19a's criteria are measured against (2 meets them all: S19b, S19b2), at 1.5-1.8x 2's cost in gusts. `ORGHAIR_SUBSTEPS`. ([S19e results](#s19e-results-stage-12-summary)) |
| `fast_substeps` | 0 | S18a: the fast solver's base substeps a step (0: `substeps`, 2 since S19e). Measured before S19e as an option: 2 cuts fast's wind-only cost 30-35% and passes the stress suite, but its release drift p95 is 4x (0.34-0.38 mm against 0.08-0.09, limit 0.5); 1 fails it (1.3-1.5 mm). S18c, with the stretch fold: drift 0.32-0.36 mm, gusts -27-32% (-34-41% with `fast_stretch_passes` 1). S19b: with the large-step fixes, drift p95 2 um and damping and wind as at 4 substeps, gusts -31-33%. `ORGHAIR_FAST_SUBSTEPS`. ([S18a results](#s18a-results), [S18c results](#s18c-results), [S19b results](#s19b-results)) |
| `fast_stretch_passes` | 3 | S18c: the fast solver's collide + stretch passes after its direct solve (at most 3; an instance on the fallback sweep keeps 3). 1 is an option: gusts 13-15% cheaper, the stress suite within launch noise, but on the CPU a strand resting over a capsule never settles (20-35 mm/s at rest against 0.01); 0 is 20% cheaper and leaves curls awake at rest. `ORGHAIR_FAST_STRETCH_PASSES`. S19c: with `fast_contact_solve` one pass settles the CPU drape (0.02 mm/s), but costs about what 3 passes do and fails the GPU wind and artefact criteria. ([S18c results](#s18c-results), [S19c results](#s19c-results)) |
| `fast_contact_solve` | false | S19c, option: contacts held along their normal in the fast solver's direct solve, released and solved again when pulled off ([The fast solver](#the-fast-solver)). CPU drape settles at 1 stretch pass and at 2 substeps; GPU: gust fastest-point spikes (wavy 2.73 -> 5.9-6.3 m/s), curly hard-shake frame stretch 2-3%; Simulate +5-17% in gusts at 3 passes. `ORGHAIR_FAST_CONTACT_SOLVE`. ([S19c results](#s19c-results)) |
| `fast_inertial`, `fast_pull_in_solve`, `fast_theta` | true, true, true | S19b: the fast solver's large-step corrections ([The fast solver](#the-fast-solver)). `ORGHAIR_FAST_INERTIAL`, `ORGHAIR_FAST_PULL_SOLVE`, `ORGHAIR_FAST_THETA`. |
| `relative_substeps` | true | S18a: substeps from the less of world travel and travel relative to the instance's rigid pose path (above); false: world travel alone. Turns 23-30% and drops 7-31% fewer substeps, quality within launch noise, shakes and wind unchanged. `ORGHAIR_RELATIVE_SUBSTEPS`. |
| `wind`, `gust_amplitude`, `gust_frequency` | `[0,0,0]`, 0.5, 0.7 | m/s; share of speed the wind varies by; Hz. |
| `wind_source`, `procedural_wind_speed` | `procedural`, 10 | `procedural`: ProceduralWind's field where in graph and blowing, else `wind`; `hair`: `wind` always. m/s at field strength 1. |
| `collision_margin` | 0.002 | Metres. |
| `teleport_distance` | 1 | Metres a root may move in a frame before its guide restarts. |
| `dispatch` | `team` | S12d: `team` ([The team kernel](#the-team-kernel-s12d)); S15a: `split` ([The split kernels](#the-split-kernels-s15a)); S11c: `inline` (one thread a guide, rest test first) or `ranks` (every guide through the solver's frame, as before S11c; comparisons). `ORGHAIR_DISPATCH`. |
| `split_rounds`, `split_adaptive` | 32, true | S15a: the most rounds of part kernels the CPU records, and whether it records one more than the most parts a guide took in the last 8 frames read back instead. `ORGHAIR_SPLIT_ROUNDS`, `ORGHAIR_SPLIT_ADAPTIVE`. |
| `async` | false | S14a: the passes before culling on the plugin's own compute queue ([Passes](#passes)); applied at the next graph build. `ORGHAIR_ASYNC`. |
| `team_cooperative` | 16 | S12d, the team kernel's option (its section; S18e removed `team_sort` and `team_costly`). |
| `team_order` | `auto` | S16c: each instance's guides sorted into the team (and split) kernel's groups by last frame's work ([The team kernel](#the-team-kernel-s12d)); `on`/true, `off`/false, or S16d's `auto`: sorted in a frame whose simulate dispatch has more groups than `team_resident_groups`. `ORGHAIR_TEAM_ORDER` (0, 1, auto). |
| `team_resident_groups` | 0 | S16d: the team kernel's groups the GPU holds at once, for `auto`; 0 = from the device (2 an SM; SMs = D3D12 `TotalLaneCount` / 128; 64 if unknown). `hair.sim` reports `team_ordered`, `simulate_groups`, `team_resident_groups_used`. `ORGHAIR_TEAM_RESIDENT_GROUPS`. |
| `frame_seconds` | 0 | > 0: every frame simulates this much time (needed for the statistical profiler, whose frames have dt 0). |
| `follow_publication` | false | Simulate the scene's updates' time, not frames' ([below](#frames-that-do-not-follow-one-another)). |
| `lod_full_coverage`, `lod_level0_coverage`, `lod_off_coverage` | 1, 0.125, 0.03 | Coverages at which every guide / level 0 alone / nothing is simulated. |
| `lod_rate` | 2 | Levels per simulated second `sFrac` may move. |
| `lod_force_level` | -1 | >= 0: every instance takes this level at once (8 = every guide). Testing. |
| `lod_point_budget` | 0 | > 0: most guide points simulated over all instances. |
| `promote_seconds`, `demote_seconds` | 0.25, 0.25 | Blend durations. |
| `lod_view_grace_seconds` | 0.25 | How long an unseen instance is still simulated. |
| `lod_settle_seconds` | 1.5 | Unseen settling time from the rigid pose; 0 = never started out of view. |
| `guide_point_budget`, `guide_keep_seconds` | 0, 0 | [Guide rows](#guide-rows). |
| `reset` | | true: every guide to its rigid pose, zero counters. |
| `solver`, `rod_*`, `cosserat_*`, `inertia_scale`, `max_speed` | | [The rod solver](#the-rod-solver), [The Cosserat solver](#the-cosserat-solver). |

**Metrics** (per instance, last readback; each call asks for the next; `hair.stats {continuous:true}` reads every frame).
Stretch/speed/deviation/collider distance cover simulated points of guides except each guide's first two. Key fields: `frame`,
`steps`; `guides`, `reset_guides`, `resumed_guides`, `stale_guides` (must be 0), `holds_rows`, `starved`; `stretch_max/mean`,
`stretched_guides` (>2%), `strain_p50/p95/p99`, `strain_segments`, `compression_max` (histogram
`HAIR_SIM_METRIC_STRAIN_HISTOGRAM`: 40 bins x sqrt2 from 1e-6); `root_shift`; `speed_max/mean`; `deviation_mean`;
`collider_distance`; `strand_collider_distance`, `strand_inside_vertices/strands` (what the solver's collision leaves
visible); `guide_roots`, `guide_root_error`, `strand_roots`, `strand_root_error`; `sim_level`, `target_level`, `coverage`;
`in_view`, `view_extent`; `level_guides`, `simulated_points`, `evaluated_guides`; `blending_guides`, `promoted_guides`,
`demoted_guides`; `substeps_max`, `substep_sum` (S18a: substeps summed over the guides in frames that step), `tunnels` (with `count_tunnels`); `transition_motion`, `steady_motion` (a jump at a state
change = first far above second); `nonfinite_resets` (a guide whose state goes non-finite is put back on its rest pose and
counted); rod: `contact_releases`, `contact_resolves`, `contact_admissions`, `solve_penetration`, `twist_iterations`,
`twist_residual`, `stretch_raised`, `stretch_shortened`, `stretch_discarded`, `friction_slides`, `stretch_releases`,
`friction_overshoots`; `guard_substeps`, `guard_splits`, `guard_retries`, `guard_extra_passes`, `guard_capped` (the guarded substep's parts, forecast halvings, parts taken back, extra stretch passes, parts accepted at one tick above the tolerance; with it `substeps_max` is the most parts a guide took); `wave_parts` (S10g: per wave, the parts its slowest guide attempted, summed: a wave runs at its slowest guide), `active_guides` (S11c: guides the rest test left to the solver's frame), `guard_futile` (guides whose frame ended futile); `work_max`, `work_sum` (S12b: a rod guide's serial work in a frame, largest over the instance's guides and summed: parts attempted, solves, stretch passes, the bound's strain sweeps, frames steps, frames-energy sweeps, sweeps over its points, those times its points); the grid, tier, sleep, pgi, tie and air metrics are named in their sections. `hair.sim` also returns
`steps`, `simulated_seconds`, `dropped_seconds`, `capped_frames`, `last_frame_steps`, `publication_repeats`, `publication_skips`.

#### The team kernel (S12d)

`hair.sim {dispatch: "team"}` (the default since S12d; `ORGHAIR_DISPATCH`) runs the rod solver's frame with the lanes of a thread
group working together on the points of the group's guides: entry `HairSimulateRodTeamCS`
([`hairSimulateTeam.hlsli`](../Plugins/Hair/shaders/hairSimulateTeam.hlsli)), 128 threads (`HAIR_TEAM_THREADS`) a `HairSimGroup` row
(64 guides). Thread k < 64 is guide k's: it takes the frame's start and end exactly as `HairSimulate` (the same text,
[`hairSimulateBegin.hlsli`](../Plugins/Hair/shaders/hairSimulateBegin.hlsli) / [`hairSimulateEnd.hlsli`](../Plugins/Hair/shaders/hairSimulateEnd.hlsli),
rest test included) and keeps its guide's state between them in thread statics.

- **Parts in step.** The group runs the guides' parts (dyadic guarded parts or plain substeps) together: each guide's thread decides
  its part; a guide with fewer parts leaves the part's list. Every per-point phase is a task list over the part's guides' points,
  spread over all 128 threads between group barriers: kept state, kinematic points and pins, the integration (each thread a run of
  consecutive points from a guide's tip, so a point's parent is its own thread's next task, one barrier: S13c), the guard's forecast and restore, shape pull and projection, frames carried,
  the collision passes and the strain measures (guard, bound, substep end).
- **The serial sweeps.** A part with at most `team_cooperative` (16) of the group's guides takes them cooperatively too:
  - the banded solve: each point's contact, rows and blocks on its lane, its parent's and grandparent's by `WaveReadLaneAt` (S13b: the
    solving guides' points 2 .. n - 1 laid end to end, 30 own lanes a wave and two of overlap, so several short guides share a wave,
    `HairTeamSolveTask`); on the guide's thread only the block Cholesky elimination (`HairFactorRow4`) and the multipliers' recurrence
    (`HairBackRow4`, a point's block to its grandchild read as that point's stored far block, transposed: S13b, before a round of its
    own), each point's inputs loaded a point ahead; each point's move, release decisions and admissions on its lane again; re-solves as before;
  - the stretch passes: each constraint's terms (normals, off-diagonal, residual, coupling to the next) on its lane, the two scalar
    recurrences on the guide's thread, the moves (and the bound's trial shares) on the lanes;
  - the frames' update: frames carried and each joint's terms (twist load, coupling, residual) on the lanes, the two scalar
    recurrences on the thread, the turns applied on the lanes, the line search's energy terms on the lanes summed in order on the thread.
  A part with more guides keeps these on each guide's thread, as `HairSimulate` does: with 64 busy guides the lanes have work anyway,
  and the cooperative rounds, barriers and recomputed rows cost more than they hide ([S12d results](#s12d-results)), except the solve of
  a part whose longest guide has at least `HAIR_TEAM_SOLVE_LONG` (12) points (`curly`, `wcurly`), which is cooperative whatever its
  guides (S13c: its serial chain is long and contact-heavy; [S13c results](#s13c-results)).
- **In-wave stretch and frames (S13b, `team_parallel`, off).** When a guide fits a wave (at most 34 points), a stretch pass and a frames step
  are each one round a wave of guides, in every part whatever its guides, with no recurrence on a guide's thread: the wave's lanes lie
  over whole guides (`HairTeamWaveTask`: n - 2 lanes a guide, as many guides a wave as fit), each lane one constraint's (frame's) terms,
  the tridiagonal solved across the guide's lanes by parallel cyclic reduction in registers (`HairTeamCyclicSolve`, `WaveReadLaneAt`,
  log2(n) doublings; a system's end rows have no coupling out, so the guides of a wave stay apart), then each point's move (each frame's
  turn) on its lane; the guide's largest strain or turn from its lanes (`HairTeamWaveMax`) decides the bound and the line search.
- **No new memory.** The solve's per-point blocks go where `HairSimulate` keeps its factors (scratch rows 0-4, the diagonal in the
  point row; the far block's row 2 is zero and is dropped into rows 6-8, free in what the kernel covers); the guide's root frames
  (for the rigid poses the solve puts back) in its kinematic points' unused scratch rows.
- **Registers and latency (S13a).** What the parts do not read stays out of the threads' registers: the guide state only the frame's
  end reads is parked in kinematic-point scratch rows no pass writes (`HairTeamPark`: point 1's rows 0, 1 and 5, both points' row 12),
  the root rotations beside the root frames (`HairTeamStoreFollow`, the rows' fourth components); the instance's, frame's and air's rows
  are read again where a phase uses them, and what group memory holds (pins, masks, root shift, margin, friction, material) from it;
  the frame start's paths the kernel never takes (trace, physical drag, guide contacts) are compiled out of its copy
  (`HAIR_SIM_UNLESS_TEAM`). The guide thread's serial solve keeps each point's diagonal factor in its scratch rows 6-8
  (`HairRodSolve`'s `diagonalRows`), so it writes no point in the forward sweep and never overwrites or puts back the rigid poses. Serial
  sweeps read a step's inputs a step ahead (stretch passes; both of the solve's sweeps with their frames (S13c), the frames' update and
  its energy, shared with `HairSimulateRodCS`), in plain vectors (S13b: a struct-typed carry can be aliased by DXC, [Traps](#traps)); the cooperative block
  recurrences read a point ahead, the scalar ones `HAIR_TEAM_BATCH` (8) points at a time. The driver allocates 255 registers, the
  kernel's need (DXIL peak 328-341) being above it; see "Registers and occupancy (S16a)" in [The team kernel](#the-team-kernel-s12d) for how the driver
  sizes an allocation.
- **Registers and occupancy (S16a).** The driver picks a kernel's occupancy from its group memory and then fills the register file:
  with *G* bytes of group memory a group it aims at floor(48 KiB / *G*) groups an SM and gives each thread up to 64 Ki / (groups x
  threads) registers, using them (loads issued early, loops unrolled) even where the code needs far fewer. Measured (128 threads, the
  split passes phase, DXIL peak 120): up to 12.0 KiB 126 registers (4 groups), 12.5-16 KiB 160 (3), 17 KiB and more 248 (2); adding 4 KiB
  of unused group memory moves it from 160 to 248. Code that needs more than the budget gets more and fewer groups (the frame start:
  240 at 10.9 KiB). The team kernel (31 KiB, need above 255) and every split kernel (15-23 KiB) sit at 2 groups for this reason, not for
  their code. Lower allocations were measured slower for these kernels ([S16a results](#s16a-results)): the serial sweeps gain more from
  registers than from resident groups, so group memory is left as it is.
- **The grid gather over the lanes (S16b).** The frame start's grid gather (`HairGridGather`, O(n^2) a guide: each point's own amounts from
  every point of its guide) was ~85% of the frame start on the guide threads. `HairTeamPreGather` runs it before `HairTeamBegin` for the guides
  simulated and awake in the frame before: every point's grid place, velocity and mass units into its scratch rows 2-4 (free until the
  first solve), a barrier, then each point from 2 its own amounts, PIC and pressure terms from its guide's rows, its change and the two
  lengths the metrics sum into rows 0-1; `hairSimulateBegin.hlsli` applies them on the guide's thread (`t_preGathered`) where it would have
  gathered, summing in point order. The amounts are integers, so the order changes nothing (exact: [S16b results](#s16b-results)). A guide
  waking, promoted or reset that frame gathers on its thread as before; the split kernels' `BeginStart` takes the same pre-gather. Since
  S18d the simulate pass's gather dispatch does this work before the kernel ([Collective grid (S5)](#collective-grid-s5)) and
  `HairTeamPreGather` only marks the guides it covered (`t_preGathered`); the split kernels still gather in `BeginStart`.
- **Guide order (S16c; `team_order` `auto` since S16d).** A group runs at its slowest guide, so `team_order` sorts each instance's guides into its groups by
  expected cost ([`hairSimulateOrder.hlsli`](../Plugins/Hair/shaders/hairSimulateOrder.hlsli)): at its frame's end each guide's thread stores its
  serial work (points x (8 solves + stretch passes + frames steps + bound trials + 2 a part); 0 for a guide that took no frame) in `Hair.SimOrder`
  (two words a guide row, 8 MB), and before the next frame's kernel `HairSimulateSortCS` (one 256-thread group an instance, behind a barrier,
  ~18 us) sorts the instance's guides by it, costliest first, into the slots of its groups: a stable counting sort on quarter-octave
  buckets (WaveMatch places a guide after the earlier guides of its bucket), so the order is deterministic. Slot k of a group then takes guide
  `HairTeamRank` instead of `firstRank + k` (frame start, pre-gather and end); one instance a group, and everything by rank (ranges, guide
  levels, covers, the grid's splat and gather, metrics) is unchanged. Exact (integer metrics identical; only the cooperative-or-serial choice
  of a guide's part moves, so speeds agree to 1e-5). It pays only when the dispatch has more groups than the GPU holds at once (S16c results):
  sorted, the groups of cheap guides end early, but the costliest group holds 64 heavy guides, whose parts stay many-guide (serial sweeps,
  full task lists) to the end, so a single groom's kernel is 2-18% longer; smaller groups for the costliest guides (S16d) cut that to 0-6% but
  not away. So `auto` (S16d, the default) sorts a frame only when its simulate dispatch has more groups than the GPU holds at once
  (`DeviceTeamResidentGroups`: 2 an SM, from the kernel's 128 threads at 255 registers against an SM's 64 Ki, times the SMs, D3D12's
  `TotalLaneCount` / 128; 72 on the 36-SM GB206), decided on the CPU per frame (`HairFramePlan::teamOrder`). Costs are stored only in sorted
  frames, so the first sorted frame after unsorted ones sorts by older costs (still exact). `rod_frames_settle` and `rod_stretch_skip` (on) apply
  only in sorted frames. Rigs never take the team kernel; the split kernels take the order too.
- **Not covered** (the frame takes `HairSimulateRodCS`, the CPU decides per frame, `HairFramePlan::team`): traces, rigs (ties),
  `rod_stick`, `rod_friction_solve`, `rod_segment_contact`, the physical drag, guide contacts; the far tier and the other solvers
  keep their kernels.
- **Same arithmetic, near-identical results.** Every point's expressions are `HairSimulate`'s; only the order across points and
  where a value is stored change. DXC's fast-math contraction differs between the two kernels, so results agree to rounding
  (deterministic cases: speeds and deviations to 1e-5 relative; frame-end strains at the 1e-5 level differ by up to 3x), not
  bitwise.
- **Options.** `team_cooperative` (0-64; 0 = never cooperative, 64 = always), `team_parallel` (S13b, a mask, 0: 1
  the in-wave stretch passes, 2 the in-wave frames step; slower with many guides, [S13b results](#s13b-results)).
  `ORGHAIR_TEAM_COOPERATIVE`, `ORGHAIR_TEAM_PARALLEL`. S12d's `team_sort` (a part's collision work sorted into costly and cheap
  points; neutral) and `team_costly` (mixed) were removed in S18e: the sort's 8 KiB of group memory (`gsT_Order`) cost the default
  2-6% in gusts ([S18e results](#s18e-results-stage-11-summary)).

#### The split kernels (S15a)

`hair.sim {dispatch: "split"}` (`ORGHAIR_DISPATCH=split`) runs the team kernel's frame as a chain of kernels, so that each phase has its own
register allocation and the GPU drains between them. It covers what the team kernel covers (the CPU falls back to it, or to the inline
kernel, as `team` does), takes the same groups (128 threads, 64 guides) and the same text: the part loop's phases are generated from
`HairSimulateTeam`'s loop ([`hairSimulateSplit.hlsli`](../Plugins/Hair/shaders/hairSimulateSplit.hlsli), `hair_tools/hairS15a/gen_split.py`;
change the team loop and regenerate), compiled with `HAIR_SIM_SPLIT` (`team_order` applies).

- **Kernels** ([`hairSimulateSplitKernels.hlsli`](../Plugins/Hair/shaders/hairSimulateSplitKernels.hlsli)), each behind a UAV barrier:
  `Clear` (the rounds' arguments), `BeginStart` (the frame start, `HairTeamBegin`, then every guide's first part's start: kept state,
  kinematic points and pins, integration, forecast and restore, shape pull and projection, frames carried), then rounds of `Solve` (the
  cooperative banded solve, for a part of few guides or long ones), `SolveSerial` (the serial solve, 64 threads a group) and `Tail` (the
  collision and stretch passes, the bound and the guard's extra passes, the substep-end strain, guard retry, frames update, then the
  next part's start), then `Finish` (the parts left after the rounds, the four phases in a loop) and `End` (`HairTeamEnd`).
- **State in memory.** The team kernel's thread statics are macros on `Hair.SplitThreads` (field by field, a field's rows together;
  `hairSimulateSplitState.hlsli`), so the team text reads and writes memory; threads past a group's 64 guides use a trash row. The
  group's per-guide group memory and its group-wide words (head poses, the part's list) are a record of `Hair.SplitGroups` loaded as each
  kernel starts and stored as it ends; colliders are loaded again (`HairLoadGroupColliders`). 30 MB at `HairCapacities::splitGuides`
  (65,536 guides); a frame with more takes the team kernel.
- **Variable part counts.** A group that starts a part appends itself to the round's lists (`Hair.SplitLists`, its tail and its
  solve's kind) and to the round's indirect arguments (`Hair.SplitArgs0`/`1` by parity: the CPU turns one to arguments while the other
  is written), so each round dispatches only the groups with a part. The CPU records `split_rounds` rounds at most, adaptively one more
  than the most parts a guide took in recent frames (`Hair.SplitRounds`, read back every frame); what is left takes `Finish` (255
  registers, the team kernel's loop). `hair.sim` reports `split_parts_seen`, `split_rounds_recorded`, `split_finish_groups`.
- **Registers.** Each part kernel holds 21-23 KiB of group memory (the record's per-guide fields and the colliders), so the driver gives
  it 2 groups an SM and 232-248 registers ([Registers and occupancy (S16a)](#the-team-kernel-s12d)). S16a moved the frame's fields
  (and the part's pose, root and drag) into the record in memory to reach 3 and 4 groups an SM (`Tail` 248 -> 160 -> 128 registers):
  exact, but slower in every state ([S16a results](#s16a-results)), so the kernels keep S15a's layout.

#### Frames that do not follow one another

A root frame pair is the entity's row of the per-object buffer the frame binds (model and previous model, one published scene
version). The renderer's frame takes whichever publication is ready (`CommitPublishedRendererState` in
`Runtime/Renderer/RendererFrameUpdate.cpp`); built on a worker, a late publication makes the frame bind the previous version
again (a *repeat*) and the next bind one two updates on (a *skip*). So the publication's previous model is often not where
the entity was last frame. Since S10e the simulation's previous pose is always the model the frame before bound
(`Hair.SimPrevious`, `HairSimPreviousModel`; `TrackPublication` in `HairRuntime.cpp`), for every attach mode, for the body
entity and (S11a) for a mesh field on any other entity (`Hair.SimPrevious`'s third part), so pins, goal, colliders and the mesh field start each frame where the hair was left (`root_shift` is 0). Before, only
`rigid` instances under `follow_publication` had it; the others (the bust's per-root grooms, every groom with it off) started
from the publication's previous model, corrected in translation only, a frame's turn away from the hair: that put guide points
17-27 mm inside a turning mesh field ([S10e results](#s10e-results)). `follow_publication` (off) now only changes time: a
repeat simulates none, a skip two frames. Bone palettes are not part of the publication: the skeleton manager uploads a
skinned entity's palette in every rendered frame's animation stage into one of two slots and names the other as previous (a
skeleton not uploaded in a frame gets previous = current, `SkeletonManager::BeginFrame`), so the previous palette is always
the one bound the frame before, for `bone` and `per_root` roots, bone-attached colliders and the skinned mesh field (whose
two slots are its last two builds). S10f measured it: `root_shift` 0 on the skinned bust (`bust_turn.glb`, `bone` attach)
through 24 repeats and 12 skips. Run-to-run variation of publication-driven cases is expected.

### The rod solver

`hair.sim {solver: "rod"}` is the default (`ORGHAIR_SOLVER`, `ORGHAIR_ROD_BEND_COMPLIANCE`, `ORGHAIR_ROD_SHAPE_COMPLIANCE` set
start values); `fast` stays as the cheap tier, `cosserat` as an option. A guide is a Kirchhoff rod (inextensible,
unshearable Cosserat): points plus a unit quaternion per segment (`Hair.GuideFrames`: two `float4` per row, this and the
previous frame's, groom rest space to world; the segment starting at the row's point; last row none). Rest frames are the
groomed strand's Bishop frames. Entry `HairSimulateRodCS` ([`hairRod.hlsli`](../Plugins/Hair/shaders/hairRod.hlsli)); row,
frame, contact and block arithmetic is one text for the shader and CPU tests
([`HairRodShared.h`](../Plugins/Hair/include/ORGHair/HairRodShared.h), [`HairBendRowShared.h`](../Plugins/Hair/include/ORGHair/HairBendRowShared.h),
CPU substep `tests/HairRodCpu.h`).

#### Model

- **Position-based, a guide's points on its thread** (or, S12d's team kernel, on its group's threads with the recurrences on the guide's). Each guide point is a unit mass standing for `m = rho A L`. A substep is: integrate (gravity, drag, `max_speed` clamp relative to root motion, `inertia_scale`), shape pull, collider projection, one banded solve (bend, twist, stretch and contacts as rows), the frames' twist step, three stretch passes, collision cleanup and friction. The default is 4 substeps of the 1/60 s frame (1/240 s); the count rises adaptively with root, collider and fastest-point travel (8 mm a substep, up to 64).
- **Material frames per segment.** Carried onto their segments' integrated direction before the rows are built (`HairRodTransportFrame`, time-parallel transport so the twist rows' holonomy is exact), then updated by up to 4 Newton steps a substep (`HAIR_ROD_TWIST_ITERATIONS`), stopping at 1e-4 rad (each step carries every frame once and keeps it for its sweep from the root, S12b). Since S10c every step takes the bend's exact curvature, floored at 0.01 of Gauss-Newton's (`HAIR_ROD_TWIST_CURVATURE_FLOOR`; before: Gauss-Newton until the turns were under 0.15 rad, then exact floored at 0.1), and a step that turns a frame by more than 0.1 rad and raises the frames' energy is halved up to 4 times (`HAIR_ROD_FRAMES_SEARCH_*`, `HairRodFramesEnergy` / CPU `FramesEnergy`). The Gauss-Newton curvature is wrong away from the goal when the bend residual is not small: at `b_t` 1 its steps oscillated between frames 3.9 rad apart or crept.
- **The banded 4-row solve.** Block pentadiagonal 4x4, block Cholesky. Per point `i>=2`: two bend rows, one twist row (discrete holonomy, Bergou et al. 2008), one stretch row. The matrix is `J J^T + alpha / h^2` (Gauss-Newton Hessian, exact force), a linearly implicit Euler step. The solve damps like backward Euler (`omega h / 2`; a 2 Hz strand at 4 substeps loses 15-18% amplitude a cycle with no drag).
- **Bend: arc energy.** `HairMakeRodRows` = `HairMakeBendRowFold` rows. The rows measure the turn, `r = l theta q^`, so the energy is `EI theta^2 / (2 l)` at any turn and the rows are its exact gradient (the older `|s| sin(theta)` rows had equal minima at the goal and at a reversed segment: folded guides sat in the second minimum and kept moving). The twist row's guard is small and consistent: weight `w = min(1, (1 + cos phi) / 0.005)` (`HAIR_ROD_FOLD_GUARD_SMALL`), on every joint, so a strand folded back over its root by strong wind does not tear.
- **Bend compliance from the material length.** `HairRodBendComplianceOf`: `alpha = alpha_ref (l / l_ref)^2 (L / l_ref)^2`, `l` the joint's chord, `L` the guide's mean rest chord (`HairRodParameters::materialLength`; CPU `Strand::materialLength`), `l_ref` 1 cm. With `l = L` it is the old `l^4`. Twist compliance is `rho A L^2 / GJ`. This removed the hairpin blow-ups (a 0.34 mm chord in a curl resampled at equal arc length had joints 10^4 times stiffer than its neighbours').
- **Large-step accuracy (S19b).** Three corrections, so that 2 substeps (h = 1/120 s) rests and swings like 4 ([S19b results](#s19b-results)):
  - *Arc rest shift* (`HairRodRestShift`, always). The arc bend rows measure the turn `l theta`, `theta = atan(|s| / l)`, but the walk's
    rest shift `s = alpha mu` was applied as a straight move, so the rows asked a smaller turn than the rest state needs. The shift is now
    `l tan(t)` for `t = |s| / l` (series to `t^7`), the quarter-segment cap applied to `t`. Before, the rod rested 0.5-0.7 mm (CPU, curly)
    below its groom at any h; the pull's lift (next) cancelled it at 4 substeps by coincidence.
  - *Pull in the solve* (`rod_pull_in_solve`, default true, `ORGHAIR_ROD_PULL_SOLVE`). The shape pull projects before the solve (operator
    splitting) and took a share `h^2 / (kappa u^2)` of gravity off it: the hair rested higher by an amount growing as h^2 (S19a's upward
    drift). The projection stays, and each point's inverse mass in the solve becomes `c / (1 + c)`, `c = kappa u^2 / (theta h)^2` (times the
    drag weight with `drag_in_solve`), so the solve sees the pull's stiffness. Written in the AIR scratch row's `.w` high half
    (`HairRodPullWeighted`), read by `HairRodSolveWeight`, and every stretch pass's back substitution takes it too; inline, team and
    split kernels; only with `rod_shape_compliance` > 0. The team and split kernels work it out where they use it (`HairTeamWeight`: the
    pull's formula from the part's substep and the point's place) and keep a copy in row 8's `w` for the guide thread's `HairRodSolve`
    (`g_HairWeightRow`): their solves take the rows the AIR row shares (the guide thread's diagonal factor rows 6-8, only `xy` of 8; the
    cooperative solve's far block rows 6-8 whole). A weight kept in a scratch row there was overwritten between sweeps: 110 ms frames,
    then NaN in motion.
  - *Theta step* (`rod_theta`, default true since S19b2, `ORGHAIR_ROD_THETA`): the fast solver's (below; shared `HairThetaOf`,
    the third block of `Hair.GuideFrames`; its `x + h v` in a fourth block, `HAIR_THETA_INERTIAL_ROW`, as the guarded part's start holds
    scratch rows 9-11). Acts only above 1/240 s substeps (`HairFramePlan::rodTheta`), so 4 substeps a 1/60 s step are unchanged. S19b ran
    it in the inline kernel only; S19b2 runs it in the inline, team and split kernels (`HairRodThetaStart` / `HairRodThetaEnd` in
    `hairRod.hlsli`; the team and split kernels' phase "7t" after the frames' update, flag `HAIR_TEAM_THETA`). A frame of no step
    (`stepCount` 0) takes none (`g_HairTeamTheta` needs `advance`): an end without its start read a stale theta row and blew the team
    kernel up in motion. A guarded part taken back keeps the theta rows its attempt wrote (the next substep then starts from the attempt's
    acceleration, or from `-a`) and the twist rates it started with. A first version was off in guarded frames, which with `rod_guarded` on is
    every stepping frame: it never ran. CPU `RodSettings::theta`, `rodcpu::ThetaStart`/`ThetaEnd`.
  - *Frames' twist predictor* (S19b2, with the theta step; `HairRodFramePredictOf`, `HAIR_ROD_FRAME_PREDICT` 0.5). The solve holds the
    frames fixed and their update then turns them quasi-statically, so a soft twist/rolling mode relaxes a fixed share a substep: its
    time constant grows with h. At 2 substeps a curl rolling back after a head turn took twice as long, and the rest test froze it
    0.2 mm short (S19b's criterion 2 failure); the same lag cost curly 10-13% of its wind response at each halving of h. Each frame
    k >= 1, carried onto its segment, is also turned about it by `beta` times its last substep's twist rate times h, `beta` =
    0.5 (h / h_ref - 1) clamped to [0, 0.5]: 0 at 4 substeps, 0.5 at 2. The rate is the frame's transport-relative twist over the
    substep (`HairRodFrameTwist`) over h, kept in the inertial row's `w` (needs the guarded part's start frame, the third keep row:
    without `rod_guarded` it is 0). CPU `RodSettings::framePredict`, `Strand::frameTurn`.
- **Bounded stretch.** The exact tridiagonal stretch solve, three passes. Each pass computes its whole correction first; if it would raise the guide's largest |strain| from above 0.1% (`HAIR_ROD_STRETCH_BOUND_ABOVE`) it takes 1/2, 1/4 ... 1/256 of it (`HAIR_ROD_STRETCH_BOUND_HALVINGS` 8), the first that does not raise it, or none. A pass that starts below 0.1% moves points directly. Metrics `stretch_raised`, `stretch_shortened`, `stretch_discarded`. Price: at 12-16 substeps it raises substep peaks the unbounded passes would have recovered (0.04% to 3.95% on a clean curl).
- **Rigid pose path.** The followed transform and the body's are poses (`HairRodPose`), interpolated per substep (`HairRodPoseLerp`). The pins (points 0 and 1), the shape pull's goal, the collider axis ends and the material points for friction all take the substep's pose, not a frame-start-to-end chord (the chord cut 5-18 mm inside the head on a 45-90 degree turn per frame). A frame whose 3x3 does not change keeps the chord (bit-identical). The pins land exactly on their root frame at the last substep (`hair_stress.cs` finds guide rows by it).
- **Contact: unilateral, with admission.** Contacts: colliders are projected; the push-out starts the point's normal reaction (kept in `guideBlend`); a point within 10 microns of surface+margin is in contact (up to two colliders, an orthonormal span `HairRodContactSpan`). The active set sits inside the banded solve: a contact point meets the rows through `W = I - e0e0^T - e1e1^T`; solve, and if any contact normal would pull, take the moves back, mark those normals released (a register bitmask, at most 63 free points a guide) and solve again, up to 3 solves a substep (`HAIR_ROD_CONTACT_SOLVES`). **Admission:** a point that started the solve off every contact band and that the solve moves into a collider has it admitted: the solve is taken again with the collider's normal and gap, `g + n . dx >= 0`, so the band keeps its width. Metrics `contact_admissions`, `solve_penetration`.
- **Tunnelling.** Collider travel enters the substep count; a point is not passed through by a collider of radius above 16 mm up to 64 substeps (30 m/s at 60 Hz). Not covered: segments (only points are tested: a 4 mm capsule passes between the points of 33-point guides; `rod_segment_contact` below), a point that speeds up within the frame, interpolated strands. `hair.sim {count_tunnels}` -> `tunnels`, and (S12c) `segment_inside`/`segment_depth` (segments inside a capsule at the frame's end).
- **Substep count (S18a).** Base 4 a step (`substeps`), more from travel ([Simulation machinery](#simulation-machinery)). At 2
  (`hair.sim {substeps: 2}`, also the fast solver's unless `fast_substeps` is set) the rod's wind-only cost falls 33-42% and the stress
  suite's work a third, every check passing, but release drift p95 rises 0.08-0.09 to 0.23-0.46 mm and wavy shakes deviate 20-35% more:
  not a default. `relative_substeps` (default since S18a) is shared ([S18a results](#s18a-results)). S19b2: with S19b's fixes and
  `rod_theta` (now in every kernel, with the frames' twist predictor) 2 substeps meet S19a's criteria 1-7 at -35 to -43% in gusts
  ([S19b2 results](#s19b2-results)). **S19e: 2 is the default**; `substeps: 4` stays as the higher-quality setting ([S19e results](#s19e-results-stage-12-summary)).
- **No group-memory chain (S18b).** The fast kernel's (below) does not carry over: the team kernel held 31 KiB of group memory
  (per-guide state, the collider list and `gsT_Order`, 8 KiB, which only the `team_sort` option used; removed in S18e, 22.6 KiB now) and needs more than 255
  registers, so a curly group's positions alone (17 KiB) do not fit; its serial solve reads mostly the banded factors and frames from
  `Hair.SimScratch` and `Hair.GuideFrames` (several float4 a point), not positions. The inline kernel (5.9 KiB) could take the same
  chain, but its rod functions (`hairRod.hlsli`) take the device rows throughout; it runs only what the team kernel does not
  ([S18b results](#s18b-results)).
- **Its three stretch passes stay (S18c).** The banded solve already has a stretch row a segment, so at rest and on release the passes
  change nothing measurable; what they hold is length in fast motion, where the solve's linearised row leaves the most. CPU reference
  without the guard (`RodSettings::stretchPasses`, a study field; `HAIR_FAST_STUDY=7`), 4 substeps, 3 / 1 / 0 passes: peak strain in
  the hard shake 49 / 81 / 98% straight and 102 / 174 / 496% on the Yuksel curls (the guard's extra passes and halving answer that on
  the GPU), in the drop 0.03 / 1.0 / 3.4% on curls; rest, release drift and settling the same. They cost about 6% of the CPU substep (857
  / 825 / 803 ns a point), the solve the rest: cutting them saves little and takes away what the guard builds on
  ([S18c results](#s18c-results)).
- **Segment contact (`rod_segment_contact`, S12c, option, off; `ORGHAIR_ROD_SEGMENT_CONTACT`).** Before the solve, a segment that passes into a capsule while both its points are outside it (`HairRodSegmentContacts`) is pushed out to the radius and margin along the side it was on at the substep's start, by its points' least-squares shares ((1 - s) and s; point 1 and pins take none, and a contact within a quarter of a kinematic end is left); each moved point takes that side as a contact plane in the solve (the field faces' `HAIR_ROD_FACE_ADMITTED` slot), so the solve does not move it back in and lets it go where it pulls. Capsules only (fields: S8b's position-level version on the ear was worse). `rod_segment_contact_post` (off) pushes again after the last stretch pass: nothing ends a frame inside, but peaks rise (7-16 m/s, 1.1%). Metric `segment_contacts`. [S12c results](#s12c-results).
- **Collide and stretch** three times (exact stretch solve, bounded correction), then collide once more.
- **Friction.**
  - **Default:** Coulomb friction in positions (Macklin 2014), bounded by the substep's accumulated normal reaction, relative to the collider's material point (`HairColliderSurfaceStep`), applied after the solve and before the stretch passes (after them it stretched guides 55%). A point takes friction only with a normal reaction (no 0.5 mm band; the old band was an energy source).
  - **`rod_stick` (option, off):** static friction inside the solve. A point on a collider after the projection starts the solve held where the collider's material point took it (`W = 0`) and slides only when holding needs more than `mu_s` times its normal reaction. A held point the solve would pull off is first let slide with its normal kept; only a sliding point is let go of.
  - **`rod_friction_solve` (option, off, requires `rod_stick`):** one stick/slide decision in the solve instead of two disagreeing tests. Stretch rows between two points the solve cannot move are left out (`HAIR_ROD_ANCHOR_COMPLIANCE` 1e20) and their residual is a demand on the held ends; a held point outside its cone slides with kinetic friction as an impulse of the solve, turned to oppose its slide; a point already beyond the cone is not held at all; held points are anchors (inverse mass 0) of the stretch passes. Metrics `friction_slides`, `stretch_releases`, `friction_overshoots`. Costs nothing (fewer solves).
- **Twist.** `GJ / EI = 2 G / E * N^(b_t - b)`, default `b_t` 0 meaning `b` (1.4839). Twist is quasistatic, solved after positions.
- **Non-finite guard.** A guide whose state stops being finite is put back at rest on its rest pose and counted (`nonfinite_resets`; CPU `FrameResult::nonfiniteReset`). The fast solver's guides too.
- **Guarded substep (`rod_guarded`, S10a; the default since S10b).** The user's CPU prototype (`tools/HairLoadProbe.cpp`) ported. A frame's base substeps are 32 ticks each; a guide takes dyadic parts of them. *Forecast*: after the integration, a free point whose move differs from its parent's (point 2's parent is the kinematic point 1) by more than half their rest edge takes the part back and halves it, down to 4 ticks (8 parts a base substep). *Extra stretch passes*: after the usual three, while the largest strain is above 0.25%, up to six more (a collision and a pass each), stopping after one that gains less than 1%. *Retry*: a part that still ends above 0.25% is taken back whole (positions, velocities, normal reactions, frames, kept in `Hair.SimScratch` rows 9-11) and halved, down to one tick; at one tick it is accepted and counted (`guard_capped`). After a part the next is the largest dyadic part aligned where it ends. *Limits (S10e)*: a frame stops halving once a part that ended above the tolerance had started with point 1 (kinematic) more than 2 mm (plus the colliders' travel over the part) inside a collider's surface (`HairRodGuardStartedInside`, `HAIR_ROD_GUARD_INSIDE`: no shorter step frees a root held inside a collider), and after 32 halvings per asked substep (`HAIR_ROD_GUARD_HALVING_BUDGET`; 1,000 g on curls takes up to about 80 in a frame); a guide stopped that way leaves its fastest point out of its next frame's substep count (`HAIR_GUIDE_STATE_FRUSTRATED`). Since S11a a part is also futile when any free point started it within 0.5 mm (plus the part's collider travel) of two colliders whose normals there oppose (cosine below 0: squeezed between the scalp and a prop or a helmet's shell; `HairRodGuardStartedSqueezed`, `HAIR_ROD_GUARD_SQUEEZE_*`, metric `guard_squeezed`), and a futile frame takes no more extra stretch passes A wave runs at its slowest guide, so without them a collider dropped over a dense groom's scalp halved every frame to one tick (0.3-1 s frames, a device hang). The CPU reference has the same limits since S10f (`GuardStartedInside`, `Strand::frustrated`, `FrameResult::guardFutile`; S11a's `GuardStartedSqueezed`, `FrameResult::guardSqueezed`). Constants `HAIR_ROD_GUARD_*` and the forecast/next-part rules are in `HairRodShared.h`; the shader loop in `hairSimulate.hlsl` (`HairRodGuardSave`/`Restore`/`ForecastSplits`/`Strain` in `hairRod.hlsli`); the CPU reference is `rodcpu::Frame` with `RodSettings::guarded` (`SubstepIntegrate` + `SubstepConstrain` split so the forecast sits between them), which reproduces the prototype to every printed digit. A wave holding a free tie is never guarded (its members must take the same substeps). Off, the loop is the plain one (`wstraight` `wind_steady` 43.2450 mm / 0.1156%, as before). Collider and surface motion per part are divided by the part's share of the frame (`HairColliderSurfaceStep` etc. take a float divisor). Results: [S10a results](#s10a-results).
- **Interpolation carries twist**: with `HAIR_SIM_FLAG_ROD` render strands turn with the guides' frames; non-simulated guides take their parents' frames per segment (`hairGuideLevels.hlsl`).

#### The physical material

`GroomPhysicalMaterial` (48 bytes, `HairRod.h`, in the `.groom` header; per groom, not per guide; `hair.load {physical}` and per
instance `hair.material {physical}`; values clamped, out-of-range file refused). A guide stands for `fibre_count` fibres: mass
N x a fibre's, bend stiffness `N^b` x a fibre's. Replies add `linear_density`, `bend_stiffness`, `rod_bend_compliance`,
`rod_twist_ratio`.

| `physical` field | Default | Meaning |
|---|---|---|
| `fibre_radius` | 40e-6 m | |
| `fibre_density` | 1300 kg/m^3 | |
| `youngs_modulus` | 3.5e9 Pa | |
| `shear_ratio` | 0.35 | `G/E`; `GJ/EI` = twice it |
| `fibre_count` | 100 | `N` |
| `bonding_exponent` | 1.4839 | `b` in [1,2]; gives the original rod's 1e-6 s^2 |
| `twist_bonding_exponent` | 0 | `b_t`: 0 = `b`, else [1,2]. `b_t = 1` converges since S10c's frames step but is not the default ([S10d results](#s10d-results)). |
| `static_friction`, `kinetic_friction` | 0.4, 0.3 | Coulomb coefficients vs colliders (recalled, not measured) |
| `drag` | 3 | 1/s, rate drag model |

| Quantity | Formula |
|---|---|
| bend compliance at `l` = 1 cm | `N^(1-b) * 4 rho / (E r^2) * 1e-8` s^2 (fibre: 9.29e-6; default material: 1.00e-6) |
| a joint's bend energy | `EI turn^2 / (2 l)`; the solve's is `m C^2 / (2 alpha)`, so `alpha = rho A l^4 / EI` (with `l -> L` per the material-length rule) |
| twist | row compliance `alpha_b / ratio`, `GJ = ratio * EI`; `GJ / EI = 2 G / E` (round isotropic fibre = 1/(1+nu)) |
| stretch | `HAIR_ROD_STRETCH_COMPLIANCE` 1e-9 s^2 plus the exact solve: inextensible (physical `rho l^2 / E` is 4e-14) |
| loads | a load per unit mass `a` is force `m a`; a torque `tau` is `tau / m` in the twist step's units |
| reference fibre | `EI` 7.04e-9 N m^2, `GJ` 5.03e-9, `rho A` 6.53e-6 kg/m; default `b` 1.4839 is a single fibre of 122 um radius (3x a real one) |

Fibre-equivalent radius for a guide's compliance: `b` 1 = 40 um, 1.25 = 71, 1.4839 = 122, 1.75 = 225, 2 = 400 um;
self-supporting upright length `(7.84 EI / q)^(1/3)` = 9.5, 14, 20, 30, 44 cm.

#### The rest state

- **Default: the inverse without colliders, stiffened to its bounds, applied at load to every groom** (`HairRuntime.cpp` sets `stiffenToBounds` on for it, although `RodInverseSettings` itself defaults it to false; `rod_stiffen_scale` is metres a groom-space unit). `hair.load {rod_rest: "walk"}` keeps the plain walk for comparison; `rod_inverse {...}` (with colliders, `stability`, `mesh`) is the load-time tool.
- **The walk** (`HairRod.h`, stored as `HairGuideRodRest`, 32 B/point: bend/stretch/twist multipliers per unit gravity plus `stiffness`, `friction`, `mass`): at the groomed shape frames are identity in groom space, the strand is statically determinate and walked from the tip; at run time rest offsets, rest lengths (`HAIR_ROD_STRETCH_COMPLIANCE` 1e-9) and rest twists are shifted by the compliances times the multipliers, so the groomed shape is the fixed point; scales with gravity. Caps: a move <= quarter segment, rest twist <= 0.25 rad (where a cap binds the strand sags as far as the cap leaves). It asks rest moves past the caps for 11-82% of guides; the cap holds them and the guide sags by what it leaves. That, not missing support, was the shoulder groom's 10 mm median and 31 cm worst release drift.
- **Inverse** (`SolveRodRestInverse`, `HairRod.h`, `src/HairRodInverse.cpp`): unknowns are the walk's multipliers plus a reaction per point within 3 mm of a collider (normal >= 0, tangential within `mu_s n`). A root-held strand is statically determinate, so the walk balances any reactions exactly; what is minimized over the reactions is their regularizer (rest change per segment, twist in radians, length change). Bounds and the cone are penalties raised in 3 stages (1e2, 1e4, 1e8), Gauss-Newton with exact Jacobians and a back-tracking line search. (Minimizing force residual plus regularizer together leapt outside the cone; eliminating the balance fixed it.)
- **`stiffen_to_bounds`**: a point whose rest move would pass its bound has its rows' compliance divided by `asked / bound` (x1.02) and is solved again (up to 3 passes). It is what fixes release drift (shoulder median 10.9 -> 1.4 mm, `wstraight` p95 23 -> 1.4 mm). The inverse with colliders alone changes nothing measurable (contacts carry 0.04-8% of the weight).
- `rod_stiffen` (> 0: safety factor, local stiffening by the column criterion, `HairGuideRodRest::stiffness`) stiffens bend/twist of rows whose rest move is capped. Too weak to bind at the default `b` (0 of 29,768 rows on `combed`); the field stays (0 means 1).
- `RodStabilityCheck` (`rod_inverse {stability}`: CPU step-map check at load, doubles the rows of the joints that bent most up to x16) is a diagnostic only: it tightened CPU drift but made `combed` linger after every perturbation on the GPU.
- Load cost: inverse 0.01-0.04 s a groom; the stability check 3-8 s.
- **The shape pull is on** (`rod_shape_compliance` 0.005 s^2 at the tip): no force at the groomed shape, brings hair back to style after motion; hair standing up from the top of the scalp is held by bend alone otherwise.

| `hair.sim` rod field | Default | Meaning |
|---|---|---|
| `solver` | `rod` | `rod`, `fast` (alias `current`), `cosserat` |
| `rod_bend_compliance` | 0 | > 0: every groom's bend compliance at 1 cm (s^2) replaces its material's, for sweeps. |
| `rod_shape_compliance` | 0.005 | s^2 at tip; 0 = no pull (a larger value is weaker). |
| `inertia_scale`, `max_speed` | 1, 20 | Share of root acceleration felt; m/s clamp relative to root motion (0 = none). |
| `rod_stick` | false | Static friction inside the solve. `ORGHAIR_ROD_STICK`. With the pull on it can keep draped hair moving. |
| `rod_sag_free` | true | false (tests): rod without its sag-free rest state. |
| `rod_friction_solve` | false | With `rod_stick`: friction through the solve and stretch passes. `ORGHAIR_ROD_FRICTION_SOLVE`. With the pull on, `rod_stick` + `rod_friction_solve` was the best configuration measured, and it stays an option. |
| `count_tunnels` | false | Count points a collider passes through (metric `tunnels`; costs a point x collider test per substep). |
| `rod_guarded` | true | The guarded substep (above). `ORGHAIR_ROD_GUARDED`. Default since S10b (orchestrator's decision after S10a). |
| `rod_field_faces` | true | S10e: a mesh field valley's second face as a second contact normal ([Mesh collision](#mesh-collision-s8a)). `ORGHAIR_ROD_FIELD_FACES`. |
| `rod_frame_velocity` | true | S12a: a guide nearly still over the frame (largest point move under 5 sleep speeds) whose last substep is 4x faster and above the sleep speed ends the frame with its motion over the frame as its velocity (`HAIR_ROD_FRAME_VELOCITY_*`, metric `frame_velocity_guides`): substep-scale contact cycles stop keeping guides awake ([S12a results](#s12a-results)). `ORGHAIR_ROD_FRAME_VELOCITY`. |
| `rod_goal_outside` | false | S12a: the shape pull's goal put out of the guide's colliders it lies in (`HAIR_ROD_GOAL_SWEEPS`; CPU `RodSettings::pullGoalOutside`). Mixed on the GPU, an option. `ORGHAIR_ROD_GOAL_OUTSIDE`. |
| `rod_pull_in_solve` | true | S19b: the shape pull's stiffness in the solve's inverse masses (above). `ORGHAIR_ROD_PULL_SOLVE`. |
| `rod_theta` | true | S19b: the theta step above 1/240 s substeps (no change at 4 substeps a 1/60 s step). S19b2: in every rod kernel, with the frames' twist predictor; default. `ORGHAIR_ROD_THETA`. ([S19b2 results](#s19b2-results)) |
| `rod_frames_settle`, `rod_stretch_skip` | true, true | S16b-S16d, team and split kernels, in frames with sorted guides only (`team_order`; S16d): end the frames' update after a step that turned no frame more than 3e-3 rad (`HAIR_ROD_TWIST_SETTLE`); leave out a stretch pass after the first while the guide's largest strain after its last pass is at most 2e-5 (`HAIR_ROD_STRETCH_SKIP`) and no collision pass moved it since. Result-changing at that level ([S16c results](#s16c-results)). `ORGHAIR_ROD_FRAMES_SETTLE`, `ORGHAIR_ROD_STRETCH_SKIP`. |

`hair.sim` refuses the old `rod_twist_ratio`.

#### Cost and accuracy references

Today's `Hair::Simulate` per groom (rest / shake / gust, rod against `fast`): [S17c results](#s17c-results); the stage 3 figures
(guides as built, before resampling and stages 6-9) are in git history. Per-point memory: `Hair.GuideFrames` 64 MB,
`Hair.GuideRodRest` 32 MB (32 B a guide point), `Hair.SimScratch` lent per frame ([Crowd tiers](#crowd-tiers-and-memory-s9)).
Resampled guides are 3-7x cheaper on curls and waves ([Guide geometry](#guide-geometry-and-shape-binding)).

Physics suite (`hair_physics.cs`, GPU, pull off; theory = 1): static deflection 0.938 / 0.989 / 1.015 / 1.023 at 8 / 16 / 32 /
64 segments, f1 1.008 to 0.999, damping ratio 0.031, objectivity 1-7 um. CPU: tip load 0.82 / 0.91 / 0.95 / 0.98, torsion
0.875 -> 0.98 (the clamp segment is the discretization error). With the pull 0.005 on a real fibre the strand deflects only
27-30% of theory. Since S17d the scenario's guides are its strands (`guide_segments_per_turn` 0): from S4f's resampling until then every
resolution simulated the same 8-segment guide (S17c's "3.4x at every resolution" was that guide). It checks fast against rod at 8
segments (static mean deviation, 0.8-2.5x) and logs the finer ratios.

#### Physics and why

- **Sag from elasticity.** A cantilever of length `L` under its own weight deflects `w L^4 / 8 EI` (tip load `F L^3 / 3 EI`); `rod` and, since S17d2, `fast` are resolution-invariant (the `l^4` normalization; [The fast solver](#the-fast-solver)).
- **Buckling limit, why rising strands cannot stand.** The strand beyond a joint with weight `W` centred a height `h` above it leans on the joint like an upright column, which buckles under its own weight at `EI = 0.51 W h^2` (`q L^3 / 7.84`), under a tip load at `0.41 W h^2`. A rising section longer than the self-supporting length (20 cm at the default material; 9.5 cm for a real fibre) is an unstable equilibrium: the inverse can make the groomed shape an equilibrium, but not a stable one. `wcurly`'s front/crown guides (longest, median 418 mm, curls that rise over the forehead) buckle forward and drop 47-62 mm in 5-10 frames from rest. Resampling them to a few long segments removes it; the pull at 0.005 is too weak to hold them.
- **The anchored shape pull is what makes the rod "low motion".** It holds rising strands up and brings hair back after motion, and also costs motion (wavy/curly 30-80% of `fast`'s). It stays at 0.005. A pull that does not fight motion needs support from elsewhere (hair against hair).
- **Bonding exponent `b`.** A guide of `N` fibres has bend stiffness `N^b` times a fibre's: `b` 1 = loose fibres, 2 = fully bonded. Default 1.4839 reproduces the original rod (`9.29e-6 * 100^-0.4839 = 1.00e-6`). Higher `b` buys release drift but at 4 substeps gives a jitter that grows with stiffness (73 mm/s at 1.75, 140-330 at 2): a time-step artefact of bending modes outrunning 1/240 s against contacts. `b` 1 cannot hold `combed` (12 mm median drift).
- **`b_t = 1` (twist bonding exponent) is not the default.** Physically a bundle's loose fibres twist each on their own (`GJ / EI` 0.075). The frames step converges there since S10c, but on the GPU it moved the shoulder groom's lingering from `turn` to `shake_hard` and gave `wcurly` 7-8 floating end states and twice the largest release drift. S10d: the cap does not bind in the end; stiffening to bounds meets it by stiffening those joints (rows x24 instead of x14); raising the cap is worse (CPU `wcurly`: end drift p95 1.7 / 2.7 / 5.3 / 16.6 mm at `b_t` default / 1 / 1 with 0.5 rad / 1 with 1 rad), so large prestress twists are less stable, not a fix. The parameter stays a material field.
- **Pull-off (no shape pull) is not the default.** The release problem is solved by the inverse. On today's defaults at 4 substeps (resampled guides, grid, tiers) the acceptance grooms and `wcurly` with the pull off settle in 27 of 28 case runs (the shoulder groom's `turn` lingers), and all 28 with `rod_stick` + `rod_friction_solve`; no guide ends floating or penetrating and release drift p95 is under 2 mm ([S10a results](#s10a-results)). What still needs the pull: hair standing off the head (the radial stress grooms fall over without it) and the shoulder groom's rounding-sensitive limit cycle; static support from hair on hair is S10b's. Defaults stay pull on.
- **Why friction through the solve is an option.** With the pull on, `rod_stick` + friction through the solve was the best configuration measured (0 of 39 lingering, shoulder drape settling at 19 mm/s against the default's 103), but the combed groom with the pull off at 4 substeps does not settle (chains of held points with elastic demand 1-10 mm a substep against a cone of 0.1-0.2 mm decide stick/slide point by point and oscillate).

Tests: `HairRodTests.cpp` (rest state, CPU substep; `HAIR_ROD_SHAKE`, `HAIR_ROD_ONLY`, `HAIR_ROD_GROOM=sim`, `HAIR_ROD_REST_WALK=1`),
`HairRodPhysicsTests.cpp` (`HAIR_ROD_PHYSICS_ONLY=1`), `HairRodContactTests.cpp` (`HAIR_ROD_CONTACT_ONLY=1`,
`HAIR_ROD_BODY_ONLY=1`), `HairRodRestTests.cpp` (`HAIR_ROD_REST_ONLY=1`), `HairRodLingerTests.cpp`, `HairRodStretchTests.cpp`,
`HairCosseratTests.cpp`.

### The fast solver

`hair.sim {solver:"fast"}` (every instance) or per groom (S17b, below); `current`, its name before S17c, is still accepted (also by
`ORGHAIR_SOLVER`; `tier_far_current` for `tier_far_fast`). One substep for a guide of `n` points (S17d, S17d2): points 0 and 1 and pinned
points kinematic on the pose path; the rod's integration (S17f, below); shape pull toward
the rigid pose with compliance `shape_compliance*u^2`; the bend constraints, and since S18c each segment's length, solved exactly (below); `fast_stretch_passes` (3) times
collide then exact stretch (Thomas algorithm over the chain, pins as anchors); the length pass; collide once more, with Coulomb friction;
the length clamp. XPBD small-step form: no stored multipliers, one thread a guide (`HairSimulateCS`). The bend rows' rest offsets carry a
sag-free rest state fitted at load (S17e, below), so the groomed shape is the substep's fixed point under gravity. CPU reference: `include/ORGHair/HairFastCpu.h` (`fastcpu::Substep`, capsule colliders, the shared
arithmetic of `HairRodShared.h`'s `HairFast*`); tests `tests/HairFastTests.cpp`.

- **Substep count (S18a).** The rod's base count (`substeps`, 2 since S19e) unless `fast_substeps` (0) gives fast its own; travel adds
  more as for the rod (`relative_substeps`, shared). S18a measured 2 as the candidate (wind-only cost -30-35%, stress suite work -36%, all checks pass, release drift p95
  4x); 1 fails release drift ([S18a results](#s18a-results)). S19b's fixes made 2 meet S19a's criteria; S19e made it the default
  ([S19e results](#s19e-results-stage-12-summary)).
- **Large-step accuracy (S19b, defaults).** Three changes that keep 2 substeps at 4's rest shape and damping ([S19b results](#s19b-results));
  at 4 substeps and more the theta step is the backward Euler step as before:
  - *Inertial rows* (`fast_inertial`, `ORGHAIR_FAST_INERTIAL`). The bend rows' Jacobian was taken at the integrated positions. At rest
    those have moved by `h^2 g` from the kinematic and pinned points, so the rows next to them (which carry the sag-free prestress) were
    turned wrongly, an error growing as h^2: S18a's release drift. The rows are built at the inertial prediction `lin = x + h v` (before
    gravity, drag and the speed clamp; kept in scratch row `HAIR_SIM_SCRATCH_INERTIAL`, 9), and the constraint
    expanded `C(lin) + J (x - lin)` (`HairFastLinear`; CPU `FastBendDirect` with `lin`).
  - *Pull in the solve* (`fast_pull_in_solve`, `ORGHAIR_FAST_PULL_SOLVE`): as the rod's (above); each point's inverse mass `c / (1 + c)`
    (`HairFastPullWeight`), fractional weights in both sweeps.
  - *Theta step* (`fast_theta`, `ORGHAIR_FAST_THETA`). Backward Euler's numerical damping grows with h (S19a: after-motion e-folding 10-25%
    shorter at 2 substeps). Above 1/240 s the step mixes in the trapezoidal rule: `theta = 0.5 + 0.5 (1/240) / h` (`HairThetaOf`; 0.75 at
    2 substeps, 1 at 4). The prediction is `x_pred = lin + h^2 theta ((1 - theta) f + a)`: `a` the point's external acceleration this
    substep, everything the integration added to `lin` (gravity, drag, the speed clamp); `f` the constraint acceleration carried from
    the previous substep (`-a`, the rest balance, when none). `x_pred` waits in the point's theta row until the substep's end. The solve and the pull use `theta h` (`inverseStepSquared`; the rod's
    `substepSeconds` stays h); at the end `f = (x' - x_pred) / (theta h)^2` and the previous position moves by `(x' - lin)(1 - theta) /
    theta`, so the velocity is the theta blend. `f` is kept in a third block of `Hair.GuideFrames` rows (`HairSimFrameGPU::thetaRow`, 2x
    the capacity; `w` `HairThetaStamp`, the instance and a count of the frames that take a step, valid when from this step or the one before
    and finite: a count of rendered frames made every step start from `-a` above 60 fps; a prediction is marked so that no step reads it as `f`), and the rod's `x + h v` in a fourth:
    +32 B a guide point, +32 MB at 1,048,576 rows. A frame-start reset (`f = -g`, no storage) failed the gust criterion (0.90x /
    1.10x). The drag must count as external: taken as part of the inertia (a first version), a strand held still by steady wind is not a fixed point (the end step gives it back
    `(1 - theta) / theta` of the drag's velocity change each substep) and fluttered at 28-30 mm/s forever where 4 substeps come to rest. CPU `fastcpu::SubstepStart`/`SubstepEnd`.
- **Bend: a direct solve (S17d2).** Point `i`'s constraint is `C = x[i] - x[i-1] - R*(rest[i]-rest[i-1])`, `R` the smallest rotation
  carrying the parent's rest direction to its current one (`HairFastBendRow`; its turn `M = (o.d I - d o^T) / l`, `HairFastTurnMatrix`).
  All of a guide's are solved together once a substep, multipliers from zero: `(J W J^T + alpha/h^2) lambda = -C` is block pentadiagonal
  (3x3 blocks, rows `i` and `i-2` share point `i-2`), factored root to tip in the rod's block Cholesky form (`HairFastFactor`) and
  substituted back tip to root, where each point moves by `W J^T lambda` (Deul et al. 2018's direct solver on a chain, positions only, no
  twist). Both substitutions are in the same Cholesky form (S17h: `u_i = Q_i (b_i - C1 u_(i-1) - C2 u_(i-2))` root to tip,
  `lambda_i = Q_i^T (u_i - C1_(i+1)^T lambda_(i+1) - w_i Q_i M_(i+2)^T lambda_(i+2))` back, `Q = R^-1` lower triangular; S17d2's LDL^T
  substitutions needed the `L = C Q` and `D^-1 = Q^T Q` products). The factors go in four of the point's `Hair.SimScratch` rows (`C1` and
  `Q`; `C2_(i+2) = w_i M_(i+2) Q_i^T` is not stored, `M` is worked out again from the points the back sweep has not moved yet), the forward solution in the point's `scratch0`,
  `scratch1` and `guideBlend` (0 again before the collisions). The fast solver's instances take those rows from the top of the scratch
  down, the rod's from the bottom up (`hair.sim` `fast_scratch_rows`, `fast_scratch_starved`); an instance without them takes S17d's
  symmetric Gauss-Seidel sweep (`HairFastBend`, root to tip and back) at `HAIR_FAST_SWEEP_FACTOR` (2), the material's stiffness only on
  long segments. A locked tie's clamp takes the rows' pushes on its points (`clampReaction`).
- **Stretch folded into the bend solve (S18c, default).** Each row also holds its segment's length: with `t` the segment's direction
  before the solve, the row's constraint is `C + t (t.o - L)` (`HairFastFoldConstraint`; `o` the segment, `L` its rest length), its turn
  `(I - t t^T) M` (`HairFastFoldTurn`, `HairFastFoldTurnTVec`) and its compliance anisotropic, `alpha_b (I - t t^T) + alpha_s t t^T`
  (`HairFastFactor`'s `axis` and `axisCompliance`; `alpha_s` = `HAIR_FAST_STRETCH_COMPLIANCE` 1e-9 s^2 over h^2): the true length gradient
  along `t`, the bend row across it, so to second order the bend energy is unchanged (deflection 1.000-1.013 of the rod's at 8-64 segments,
  as before). The along part is a difference of large terms in float: a limp row loses it (a 9-point strand at bend compliance 1e3 went
  NaN), so the bend compliance over h^2 is capped at `HAIR_FAST_FOLD_BEND_MAX` (1e5, `HairFastFoldBendCompliance`), in the solve and the rest
  offset alike (1e3 moved the Yuksel models' rest 5.6 mm; 1e6 still failed). The sag-free fit folds the same way (`FastRestSettings::folded`:
  the walk takes `M^T (I - t t^T) mu`, a row's stored bend is `(I - t t^T) mu` with `t` the groomed direction), so the groomed shape stays the
  fixed point. The back sweep carries each point's direction from the point above it before moving it (`farAxis`, `nextUnmoved`). The
  collide + stretch passes after the solve are `hair.sim fast_stretch_passes` (default 3, `ORGHAIR_FAST_STRETCH_PASSES`; at most 3; an
  instance on the fallback sweep keeps 3). Fewer is an option, not the default: a contact resting on a collider then sits in a limit
  cycle ([S18c results](#s18c-results)); the contacts in the solve below remove that cycle on the CPU but add GPU artefacts.
- **Contacts in the solve (S19c, option, off).** `hair.sim fast_contact_solve` (`ORGHAIR_FAST_CONTACT_SOLVE`,
  `HAIR_SIM_TEST_FAST_CONTACT_SOLVE`). A point within `HAIR_ROD_CONTACT_BAND` of a collider's margin after the pull (the first such
  collider, as the collision takes it; `HairFastContactNormal`) takes no move along that contact's normal in the direct solve: its inverse
  mass is `w (I - n n^T)`. The blocks gain rank-one terms (`HairFastFactorContact` in `HairRodShared.h`; with `a = (I + M) n_p`,
  `b = M n_g`, `c = (I + M_p) n_g`: `A_ii -= w n n^T + w_p a a^T + w_g b b^T`, `A_i,i-1 += w_p a n_p^T + w_g b c^T`,
  `A_i,i-2 -= w_g b n_g^T`); the back sweep weights the `C2` term and the moves with the same projection (`HairFastContactWeighted`).
  A contact whose free move along its normal points away (the solve pulls it off) is let go of and the solve taken once more from the
  same start, as the rod's releases; the second round keeps the first's factors and forward solution below the first released point
  (rows depend on their point's, parent's and grandparent's contacts; `z.z` also in factor row 3's `w`). Only guides with a contact
  write the normals and starts (scratch rows `HAIR_SIM_SCRATCH_CONTACT` 4 and `_START` 5) and take the contact factor; the rest run
  the plain solve. A held contact's friction is bounded by the projections' reaction alone (counting the solve's push too, as the
  rod's default does, raised CPU curly one-pass shake penetration 0.17 -> 1.21 mm). `hair.sim` `contact_admissions`,
  `contact_releases`, `contact_resolves` count the contacts held, released and the second solves. CPU: `FastSettings::contactSolve`
  (`contactRelease` false: held for the whole solve, a study). It settles the CPU drape at one stretch pass and at 2 substeps, and is
  quality-neutral in the CPU's motions, but on the GPU stress suite holding contacts gives fastest-point spikes in wind and shakes
  (criteria 5 and 7 fail), cause open ([S19c results](#s19c-results)).
- **Sag-free rest state (S17e).** `SolveFastRest` (`HairRod.h`, `src/HairFastRest.cpp`) walks each guide from the tip with the fast
  rows' own gradient (I at the point, -(I + M) at the parent, M at the grandparent): `mu_j = -g + (I + M_{j+1})^T mu_{j+1} - M_{j+2}^T
  mu_{j+2}`, and moves each rest offset by `alpha_i mu_i` (its compliance without h^2); M turns the moved offset, so the walk repeats until
  the moves settle (1-3 walks). Its fixed point is exact for any dynamic stiffness; a strand held at its root is statically determinate,
  pins need nothing (guides with pins are solved from their last pin, `GuideRestStart`), and colliders are not used (as the rod's default).
  Rows asked to move more than `HAIR_FAST_MAX_REST_SHIFT` (0.25) of their segment are stiffened until they fit (x ratio x 1.02, three
  passes: the rod's `stiffen_to_bounds`), from the material's built stiffness (S6's variation), not the rod's rows: unbounded prestress
  is unstable (Yuksel models ask 151x and 419x a segment at stiffness 1 and drift 76-92 mm), the rod's stiffening with the cap leaves
  0.4-0.6 mm on straight guides and 10-12 mm on the Yuksel models, and the rod's own multipliers (no memory) leave curly 8 mm. Stored by
  guide row in the second half of `Hair.GuideRestPoints` (`HairSimFrameGPU::fastRestRows`, the retired `damping` slot; all 48 root
  constants are taken): float4 multipliers per unit build gravity in groom space and the row's stiffness, 16 B a guide point (+16 MB at
  the default 1,048,576 rows). The shader turns the move into the world with the root frame (`HairFastRestOffset`, `HairFastRestShift`;
  gravity over the build gravity, capped at 0.25 of the segment) in the direct solve's two sweeps and the fallback sweep. Fitted at load
  by `ApplyFastRest` (`GroomBuilder.h`): 2.4-2.9 us a guide on the CPU (about 12 ms for 4,096 guides), so not kept in the `.groom`;
  `hair.load` replies `fast_rest`. `hair.sim {fast_sag_free: false}` (test) restores S17d2's rest (rigid offsets, the rod rows' stiffness).
- **Integration and air (S17f).** The rod's integration block (`hairSimulate.hlsl` step 2r) runs for the fast solver too: drag toward the
  air across and along the strand (the rate's along at half), the `max_speed` clamp relative to the root's motion, `inertia_scale`, or the
  physical drag (M0) with exposure; shielding (M1) and the near tier's local air field with porous coupling (M2/M3) through the frame-start
  air rows (`HAIR_ROD_SCRATCH_AIR`, `_POROUS`) of the instance's scratch lend, whose bend factors take only its first four rows (no extra
  memory; an instance starved of rows takes the free air). The drag in the solve's mass stays the rod's (weights 1 on fast): S17i ported it
  (bend solve, stretch passes, pull) and it changed no settling on either solver, at +5-7% in physical-air gusts ([S17i results](#s17i-results)). An instance on
  fast by its own choice gets a local field (`airWanted`); the far tier's fallback does not. CPU: `fastcpu::Substep` calls
  `rodcpu::SubstepIntegrate`.
- **Material (S17c, calibrated S17d2).** The groom's `GroomPhysicalMaterial`, as the rod takes it. Point `i`'s bend compliance is
  `HAIR_FAST_BEND_FACTOR * HairRodBendComplianceOf(alpha_1cm, l_i, L) / s_i / h^2`: `alpha_1cm` the material's at 1 cm (or `hair.sim
  rod_bend_compliance`), `l_i` the rest chord to its parent, `L` the guide's mean rest chord, `s_i` the point's stiffness row. **Factor 1**:
  the direct solve's static deflection and first frequency are the rod's at every resolution (CPU: 1.000 of the rod's at 4-64 segments of
  the physics fibre, 1.001-1.011 for the default material; GPU 0.98-1.00), so the model is the rod's bend without twist. S17d's sweep
  needed factor 2 and its convergence floor set the stiffness on fine segments (1.7 / 15 / 51 / 47x the rod's deflection at 8 / 16 / 32 / 64
  segments): [S17d2 results](#s17d2-results). Drag: the material's (above). The guide's mass row (variation) acts through the
  grid. `hair.sim damping`, `bend_compliance` and `friction` are retired (accepted, no effect).
- **Friction (S17d).** Coulomb's, `HairRodFrictionMove` as the rod's, in the last collision of the substep (after the length pass,
  before the clamp): against the collider's material point, bounded by the substep's normal reaction (every push out of a collider,
  kept in the point's `guideBlend`, zeroed by the integration: no extra memory). CPU slope test: slip begins at 21.8 degrees
  (`atan(mu_s)` 21.80) for a 3- and a 9-point strand; a strand draped over a capsule holds (0.3 mm in 0.5 s, 1.6 mm/s) and comes off
  when its root is lifted clear. In the first collision (as the rod's) a few guides of a groom on the head never slept on the GPU (2-20
  of 4,096: Simulate at rest 0.21-0.31 ms against 0.04-0.06; all asleep with friction off or last): rejected.
- **Length pass and clamp (S17d).** Follow the leader (Mueller et al. 2012; `HairFastLengthPass`, `HairFastLeaderMove`) after the
  stretch passes, before the last collision: root to tip each free point put back at its rest length from its parent along their
  segment; the parent's velocity takes `HAIR_FAST_LEADER_DAMPING` (0.9) of the move back (Mueller's DFTL correction:
  `solverPrevious += 0.9 * move`; 0 gave the curly shake 1.5x the motion, 0.5 1.3x, 1.0 as 0.9). After the last collision the same pass
  with `HAIR_FAST_LENGTH_TOLERANCE` (1%) clamps only segments its push-outs and friction took more than 1% off their rest length
  (without it 1.7-5% peaks on the GPU suite), so no segment ends a substep stretched or shortened past 1%. The full pass after the last collision ends
  at exactly 0 but pulls resting points into the margin each substep (7-10 mm/s at rest; a covered groom never slept): rejected.
  Three stretch passes, not the design's two: with two, what they leave of the sweep's stretch on curls at rest is a steady length
  correction a substep, and its velocity correction a steady 4 mm/s (CPU curly guides 4.15 against 1.06 mm/s; the GPU curly groom
  never slept and its rest cost 1.30 ms against 0.11).
- **Frame velocity (S17d).** S12a's `rod_frame_velocity` low-pass applies to the fast solver too (substep-scale contact cycles stop
  keeping a guide awake; with friction in the first collision it took the combed groom's awake guides after the helmet's release from
  15 to 6, not to 0: friction's place did that).
- **Rigs and covers (S17c, S17g).** Every rig ([Ties, bundles and braids](#ties-bundles-and-braids-s7)), S11a's covered guides and S11e's
  covers as the rod takes them. A pinned point (pins, ties on the transform, covers) is carried on its pose path and is kinematic in the
  integration, the pull, the bend solve (inverse mass 0), the collisions and the stretch passes (an anchor). A tie's clamp takes the
  substep's bend and stretch pushes on its points (`clampReaction`): a locked tie's `tie_load_share`, and a sliding tie's 1D Coulomb slide
  after the length clamp (`HairTieSlide`, the rod's law and S17i's give-back; only in the fast kernel, `HAIR_SIM_FAST_KERNEL`). Free ties: the rod's
  `HairProjectFreeTies` before each stretch pass, the wave's members taking its most substeps. Bundles: the rows' bundle stiffness
  (in the rest fit's stiffness) and the margin plus the rod's radius, unchanged. No rig falls back to the rod; the far tier still
  keeps rigs out (`TierFor`).
- **Rest test (S17c).** The fast kernel's threads take S11c's inline rest test (`hair.sim dispatch` other than `ranks`), in its own
  dispatch and the far tier's; it needs no scratch rows and carries frames only for an instance whose rows keep them.
- **Lanes a guide (S17h).** The kernel gives each guide `fast_lanes` consecutive lanes of a wave (1, 2, 4, 8 or 16; `hair.sim
  {fast_lanes}`, `ORGHAIR_FAST_LANES`; 0 = auto, the default): the dispatch has that many groups a `HairSimGroup` row (root constant 34's
  bits 8-11), each group `64 / lanes` of the row's guides. A guide's lanes run its serial work alike (bend solve, stretch passes, length
  pass and clamp, free ties, frame start and end: the same values, their writes agree) and share its per-point loops: the grid gather,
  the integration (each lane a run of consecutive points from the tip, the run's lowest parent read before any lane moves a point), the
  shape pull and every collision pass (`HAIR_SIM_LANE_FIRST`/`_STRIDE`, a device memory barrier after each); the guide's first lane
  counts its metrics, lane sums in lane order (`HairLaneSum`). Exact: 1 and 4 lanes give bitwise the same frames. Auto takes the lanes the
  fullest fast row leaves idle (64 / its guides, up to 16; free ties take fewer, below): a 32-guide ponytail 2, a 4,096-guide groom 1 (2 lanes
  there measured within noise: the per-guide serial chain, not the per-point loops, sets the pass; [S17h results](#s17h-results)).
  `hair.sim` replies `fast_lanes_used`. Asked or auto, the far dispatch takes no more lanes than leave each free tie's member guides in one
  wave (32 / lanes guides; the ties project through wave sums): a braid's 3 rods 8, a free-tied ponytail's 32 guides 1. Only guides of
  more than 33 points still raise it (`HAIR_FAST_CHAIN_POINTS`), in either dispatch: a free tie of more than 16 such guides is then split.
- **Positions in group memory (S18b).** The kernel loads its guides' positions into group memory (`gs_FastChain`,
  `HAIR_FAST_CHAIN_ROWS` = 2,112 float3, 25,344 B; with the collider list 31,236 B of D3D12's 32 KiB) before the substeps and writes
  them back after them, so the serial sweeps (bend solve, stretch passes, length pass and clamp, free ties) and the per-point loops read
  and write positions there (`HAIR_POS(i)`; a whole row read in the substeps takes its position from there, `HAIR_CHAIN_LOAD`/`_STORE`;
  the trace's readers flush first). Guide `g` of the group's `64 / lanes` has point `i` at row `g + i * (64 / lanes)`, so a guide fits
  `HAIR_FAST_CHAIN_POINTS` points: 33 at 1 lane (the builder's cap at `maxVertexLevel` 5), 66 at 2 (more than any guide). The CPU keeps
  each asset's longest guide (`Asset::longestGuide`) and gives both fast dispatches at least the lanes their longest guide needs
  (`HairFramePlan::mainLanesLog2` for the frame solver's, also `fast_lanes_used` then; the far tier's raises `fastLanesLog2`); a guide that
  does not fit leaves (`hairSimulateBegin.hlsli`; cannot happen with the CPU's lanes). The lanes' barrier is `AllMemoryBarrier`. The
  integration's run takes the lane below's tip with `WaveReadLaneAt`, not from group memory: read there, the compiler moved the read to
  its use, after the other lane had moved the point (2 lanes ran nondeterministically; the device rows' loads were never merged). The
  stretch passes and the bend back substitution carry the rigid pose from the point before instead of loading it twice (fast kernel only:
  the rod kernels' DXIL is unchanged). Exact: frames bitwise the same at 1 and 2 lanes; gusts 2-7% cheaper ([S18b results](#s18b-results)).

| Feature | `fast` (S17d2) | Gap to `rod` |
|---|---|---|
| Colliders, scene colliders, mesh fields, broad phase, teleport, placement | Shared: list, mask, substeps from travel; points projected each pass; Coulomb friction (S17d) | No contact in a solve or admission, no field second face, no segment contact, no guard |
| Pins, ties, bundles (S7), covers (S11e), covered guides (S11a) | All (S17c, S17g) | Free-tie overshoot 1.2x the rod's (GPU); woven bundles (the braid) far livelier without twist |
| Grid PIC / pressure (S5) | Shared gather: the pass's gather dispatch (S18d), else over the guide's lanes (S17h); `hair.sim solver fast` puts every instance near with a full grid | - |
| Material, drag, wind, air | The groom's (above); the rod's integration and air rows (S17f) | Bend the material's at any resolution (S17d2); no twist; no drag in the solve's mass (no effect measured, S17i) |
| Rest state, stretch | Sag-free rest fit at load (S17e: release drift p95 0.08-0.09 mm); length in the bend solve (S18c), exact stretch passes and the length pass (S17d) | No twist prestress; stiffening is fast's own |
| Sleep, tiers, LOD, evaluate, dispatch | Shared sleep, rest test, frame velocity (S12a, since S17d), guide levels; frames carried when the frame's solver keeps them; `fast_lanes` lanes a guide (S17h) | No team, split or sort; rod-only metrics (guard, work, substep strain) stay 0 |

#### Choosing a solver per groom (S17b)

`hair.load {solver}` sets what a groom's instances take when attached, `hair.attach {solver}` and `hair.material {instance, solver}`
set one instance's (`HairInstanceInfo::solver`, kept with the instance; `rod` by default; `rod` means the frame's solver,
`hair.sim solver`). An instance on `fast` is simulated by `HairSimulateCS` in the same frame as the others: its groups follow the frame
solver's in `Hair.SimGroups` and take the second dispatch, the far tier's (`HAIR_SIM_FLAG_FAST_TIER`), so its frames are carried and
the rod flag stays (evaluate, guide levels and PGI read live frames; going back to `rod` restarts the frames parallel transported,
`HAIR_SIM_FLAG_TIER_ENTER`). Tiers work as for rod instances (near: full grid and, since S17f, the local air field; mid: coarse grid; far:
none). `hair.sim solver fast` still puts every instance on it (frames not kept, tiers off). A rig on the fast solver
leaves the team kernel to the frame's other instances (a rigged rod instance sends the frame to the inline kernel). Metric `solver`
(what simulated it); `hair.stats` instance list `solver` (what it asks for).

#### Upgrade design (S17b)

Goal: the operations of the rod solver at a fraction of its cost. **Cost target: at most 1/3 of `rod`'s `Hair::Simulate` per groom
in motion at the same substeps and grid, and no more than `rod` at rest.**

- **Trade-offs:** no twist dynamics; contacts by projection (jitter in field valleys, strands inside more often); more motion than `rod`.
- **Steps** S17c-S17i, all done: each step's results section below ([S17c results](#s17c-results) on).

### The Cosserat solver

`hair.sim {solver:"cosserat"}` (prototype): Stable Cosserat Rods (Hsu et al. SIGGRAPH 2025), arithmetic in
`HairCosseratShared.h`/`hairCosserat.hlsli` (`HairSimulateCosseratCS`), derived from the authors' MIT CPU reference (not their
GPL GPU code). Shares time step, root points, integration, colliders, material, `Hair.GuideFrames`, metrics with the rod.
Gauss-Seidel sweeps (positions then closed-form quaternions), with a sag-free rest state computed per frame. Twist uses the
same stiffness as bend (`GJ = EI`). Uses the rod's scratch stride; velocity history restarts when rows move
(`HAIR_SIM_FLAG_SCRATCH_MOVED`). It holds style better (0.01-0.25 mm) and moves curly hair more (46-92% vs 26-71%), but fine
strands get no bend stiffness (Gauss-Seidel on a 4th-order operator converges like n^4; past about 16 segments a 10 cm fibre
creeps limp even after 38,400 sweeps), it needs 16 substeps x 4 sweeps (curly jitters at rest at 8), stretches 10-1000x more
(p95), and costs 1.5-2.5x `rod` on straight/wavy and 3-5x on curly. At `rod`'s cost curly does not come to rest. It stays
selectable; the comparison grid was not finished.

| `hair.sim` field | Default | Meaning |
|---|---|---|
| `cosserat_iterations` | 4 | sweeps a substep |
| `cosserat_stretch_ratio` | 0.25 | `k_ss` over `4 k_bt / l^2` |
| `cosserat_stretch_passes` | 1 | exact stretch solves after the sweeps (0-3) |
| `cosserat_sag_free` | true | |
| `cosserat_shape_compliance` | 0.005 | |
| `cosserat_fused` | false | one fused sweep |

Environment: `ORGHAIR_COSSERAT_ITERATIONS`, `_STRETCH_RATIO`, `_STRETCH_PASSES`, `_SAG_FREE`, `_SHAPE_COMPLIANCE`, `_FUSED`. The
rod's contact and twist metrics stay 0 under it.

### Simulation LOD

How many guides an instance simulates follows its on-screen size; unseen instances are not simulated. Levels are those of the
builder (64, 192, 768, 3,072); runtime takes up to `HAIR_MAX_GUIDE_LEVELS` (8).

**Simulation level** `sFrac` (`HairInstanceGPU::simLevel`, 0 to the level count): above 0 level 0 is simulated; a guide of
level `k>=1` is simulated when `sFrac >= k + randomOffset` (guides come and go one at a time); at the level count every
guide; at 0 none (rigid). `HairGuideIsSimulated` in `hairCommon.hlsli` is the one place that applies the rule.

**Choosing it** (`PlanSimLevels`, CPU, once a frame) from *coverage* = bounds radius (half the rest-box diagonal x entity
scale) / distance to main camera x `projection[1][1]` (1 = bounds fill the view height). Coverage `lod_full_coverage` (1)+ ->
level count; `lod_level0_coverage` (0.125) -> 1; `lod_off_coverage` (0.03) and below -> 0; between, linear in log coverage
(about one level per halving of on-screen size). Rate-limited to `lod_rate` levels/s; `sFrac` moves only once its target is >
0.02 away and goes all the way; an unsimulated instance starts only when coverage asks >= 0.25. Starting is at the target
level on the rigid pose at rest. Stopping: at 0 it stays simulated for `demote_seconds` + two steps while level 0 blends to
rigid. `lod_force_level` / `hair.simlevel` apply at once, in or out of view. `lod_point_budget`: when over, every level is
multiplied by one factor (bisection over each groom's sorted table), never below level 0. Coverage uses the entity matrix from
the per-object buffer (and attach bone matrix); without CPU rows the instance simulates every guide.

#### Following the view

`OnScreenExtent` (`HairRuntime.cpp`) answers whether the main view needs an instance's hair and how much: the groom bounding
sphere vs the six planes (the select pass grows a cluster by 25%; this sphere by 50%). One view only (a second would be a
second `HairView`); hair is in no reflection and the shadow view does not count. `unseen_strands_drawn` (evaluate) must be 0.

- **Partly in view**: level is the one the coverage gives while the visible part is >= the rest bounds' coverage, else the level of the visible part's size, never below level 0 while any part is in view and coverage asks level 1+. `per_root` grooms have no CPU bounds and always count as in view.
- **Leaving**: still simulated `lod_view_grace_seconds`, level 0 target, then stops as is (no blend to rigid, nothing drawn, rows keep the shape).
- **Entering**: starts in the frame its sphere touches the view, before evaluate, from the kept shape (`HAIR_SIM_FLAG_KEEP_SHAPE`): guides the solver owned restart at rest at their kept offsets from rigid; level at the stop level or target if lower. Offsets are kept in world space, not turned with the head. A groom whose rows were taken enters from rigid.
- **Settling unseen**: an instance with no kept shape that would be simulated in view starts out of view at level 0 and stops after `lod_settle_seconds`; takes free rows only. An instance that starts in view from rigid is seen settling.

#### Which guides the passes cover

Only instances simulated this frame; `Hair.SimGroups` rows hold (instance, 64 guides). **The guide-level pass**
(`Hair::GuideLevels`, `hairGuideLevels.hlsl`) runs per guide level coarsest first with a barrier each, covers every guide of
every simulated instance and evaluates the ones the solver does not own from their parents (position = sum of weights of `P +
R*(rigid - Pr)`), where **`R` comes from the parent's chord (root to sampled point), not its tangent** (`HairSkinToGuideChord`;
with tangents guides evaluated through three levels thrashed: 350 mm vs 14 mm motion). Level 0 has no parents -> rigid pose.
Rows of an evaluated guide hold what a simulated guide's do, so every guide of a simulated instance has live rows. Render
strands keep the tangent form (about 1 cm from their guides). **The simulate pass** covers levels 0 to `floor(h)`, `h` the
highest `sFrac` in the last `demote_seconds`; in a frame an instance starts, resumes from a kept shape or resets it covers
every guide.

**Promotion/demotion blends**: guide state in its first row (`HAIR_GUIDE_STATE_*`, `guideBlend`). Promoted guides start from
their evaluated state and the blend share falls 1 -> 0 along a smoothstep over `promote_seconds`; demoted guides are simulated
`demote_seconds` more, moved toward evaluated by a smoothstep share per frame (`HairGuideBlendPull`, previous position moved
with the point so no velocity is added); a reversal just ends or turns the blend round; a reset or teleport ends it.

**Limits**: the simulate pass has a time floor (each guide's serial chain: dispatch takes about as long as its slowest guide, so
dropping levels saves less than the guides dropped; S11c measured that this latency sets the cost of a few awake guides, which
S12d's team kernel shortens: [S12d results](#s12d-results)); the guide-level pass follows simulated grooms, not drawn
strands; visibility is the frustum's (a groom behind a wall is simulated); evaluated guides are not collided (a promoted guide
comes out of a collider over its blend); a forced level 0 with the groom large on screen settles visibly over
`demote_seconds`; one level per instance, main view only. Dispatching these passes per instance was far more expensive than
one dispatch for all instances.

### Collective grid (S5)

On by default (`grid` true, `grid_pic` 0.3, `grid_pressure` 0). Both solvers (fast since S17b, through the same gather). One world-aligned grid per simulated instance:
guides splat mass and momentum into it, then gather a PIC correction toward the *other* guides' velocity and optionally a
compression-only pressure. Without it the guides never see each other. Code: `HairGridShared.h` (arithmetic, C++ and HLSL),
`hairGrid.hlsl` (`HairGridClearCS`, `HairGridSplatCS`, `HairGridMeasureCS`), the gather at the start of `HairSimulate` (S16b: over the team kernel's
lanes, `HairTeamPreGather`; S18d: its own dispatch, `HairSimulateGatherCS`, below), pass
`Hair::Grid` (`HairGridPass` in `HairExtension.cpp`), `GuideFibreLengths` in `GroomBuilder.h`.

- **Grid**: cube about the groom's bounds centre, origin on whole voxels (it translates with the character, does not turn with the head). Half side = `Asset::gridRadius` (largest root distance plus strand length, at entity scale) plus one cell. Voxel `grid_voxel`, coarsened to stay within `grid_max_resolution` cells a side.
- **Size in practice (S19d).** The side cap, not `grid_voxel`, sets the cell on every groom measured: the cube spans the groom's whole reach
  (about 0.85 m for the 9 cm head's grooms, 1.43 m for wCurly), which needs more than 32 cells at 2 cm, so the cell is side / 31:
  2.66-2.71 cm (straight, wavy, curly, combed), 4.60 cm (wCurly). `grid_voxel` binds only for a groom whose cube is under 0.62 m. Per tier:
  near `grid_max_resolution` (32), mid at most `tier_mid_grid_resolution` (16: 5.5-9.5 cm cells), far none; a near instance with the
  local air field takes `air_resolution` (32) over a cube grown by `air_margin`. No per-solver setting: fast and rod use the same grid.
  32 is the cheapest side measured (coarser cells cost more in the splat's atomics, finer ones in cells cleared and measured) and sits in
  the middle of the quality range; it stays the default ([S19d results](#s19d-results)).
- **Point update** (`HairGridPicTerm`, `HairGridPressureTerm`), with `M` a cell's mass and `Mo`, `Po` its mass and momentum less the point's own guide's: `dv = s sum_c w_c (Po - Mo u) / M - a dt sum_c grad w_c p_c Mo / M`, `p_c = max(M_c / M0 - 1, 0)`. `s` is `grid_pic` per 1/60 s, `M0` is `grid_threshold` times the densest cell of the instance's rest frame (first grid frame after reset), `a` is `grid_pressure`. The change goes into the velocity the integration takes; kinematic points 0 and 1 splat but are not changed. Velocities are relative to the entity's translation. No static load: PIC exchanges momentum only, pressure acts only above the rest density.
- **Data**: `Hair.SimGrid`, `HAIR_GRID_CHANNELS` (13 since S19e, 14 before) int32 per cell, cell-major, index `((z n + y) n + x)` from `HairInstanceGPU::gridCellBase`: mass 0, momentum 1-3, orientation `Q` 4-9, fluid velocity 10-12. The fibre volume (`HAIR_GRID_FIBRE_VOLUME`) is the mass channel: with one material a point's fibre volume in its units is its mass's own number, and S19e stopped adding it a second time (one of the splat's five atomic adds a corner); a material that changes mass and not volume (wet hair) would need the channel back. `Hair.GridState` per instance (`HairGridStateGPU`, 64 B). `HairCapacities::gridCells` 1,048,576 cells lent per frame, with a stable allocation for field grids; a 32^3 grid is 655 KB at the original 5-channel layout. An instance past the pool has no grid (`grid_starved`). The render density volumes are separate (per view, pixel-sized, stochastic); only the corner weight is shared.
- `ResampleGuide` takes the points nearest equal arc lengths of the smoothed strand for a curl and of the source for a straighter strand (never points on chords: chords lie inside the surface the strand was laid on).
- **Gather dispatch (S18d, default).** The gather is the first dispatch of `Hair::Simulate` (`HairSimulateGatherCS` in `hairSimulate.hlsl`), one
  thread a guide point: group `(r, y)` takes point `y + 2` of each guide of `HairSimGroup` row `r`, over the rows of both simulate dispatches
  (`HairFramePlan::gatherPoints`, the longest guide of their instances, less 2 groups a row). Each thread works out its point's own-guide
  amounts in its eight cells from every point of its guide, then its PIC and pressure terms (`HairGridGather`'s arithmetic), and writes the
  change and `|pic|` to the point's scratch row 0 and `|push|` to row 1, for the guides `HairGridPreGathers` (`hairSimulateShared.hlsli`) names:
  simulated and awake in the frame before, an instance with scratch rows and this frame's grid. A UAV barrier, then every solver's frame
  start (fast, rod team, rod inline, Cosserat; root constant 4, `HAIR_SIM_PREGATHERED`) applies them where it would gather, summing the
  lengths in `HairGridGather`'s order (the fast kernel's lanes, then `HairLaneSum`); the team kernel's `HairTeamPreGather` then only marks
  its guides. A guide waking, promoted or reset, or of an instance without scratch rows, gathers on its thread as before; the split kernels
  keep their in-kernel pre-gather (no dispatch then). The same integer amounts and float terms: fast bitwise, rod within its launch-to-launch
  noise ([S18d results](#s18d-results)).
  `hair.sim {grid_gather_dispatch: false}` (`ORGHAIR_GRID_GATHER_DISPATCH=0`) is the old path, for A/B. On a guide's thread the gather was
  O(n^2) a guide in kernels that hold about a wave a scheduler (S17h: 19-32% of the fast kernel); spread over the points it is a short,
  well-occupied dispatch.
- **Rest skip (S19e, `grid_rest_skip`, default).** The grid pass (clear, splat, measure) leaves out an instance none of whose guides was
  awake in the frame before. The simulate pass's frame end (`hairSimulateEnd.hlsli`) stamps the frame number for a guide that ends it
  awake, the guide-level pass for every guide it evaluates or blends; the stamps are one word an instance after the instances' metric rows
  of `Hair.SimMetrics` (`HAIR_SIM_SLEEP_STAMP`, from `HairSimFrameGPU::sleepStampRow`, which the metrics upload does not cover). The grid
  kernels return at once for an instance whose stamp is older than the frame before (`HairGridResting` in `hairGrid.hlsl`), so its grid
  state keeps an older frame and the simulate pass finds no grid for it this frame. Kept: reset and rest-measuring frames, and an instance
  whose air reads the grid (shielding, a local air field). A guide that wakes in a skipped frame gathers nothing for that one frame: the
  grid it would have read holds the sleeping guides' rows (velocities under the sleep speed), so the PIC term toward them is about 0, and
  the next frame splats again. Its grid metrics read 0 in skipped frames. `ORGHAIR_GRID_REST_SKIP=0` turns it off. Rest cost and checks in
  [S19e results](#s19e-results-stage-12-summary).
- **What it does (S19d, both solvers):** damping of the motion after a shake or gust (without it the speed's e-folding time is 15-43%
  longer and settling 0.15-0.5 s later), guides kept together (neighbour spacing in a hard shake 1.27-2.12x the groomed one with the
  grid, 1.54-3.15x without), and on fast no fastest-point spikes in a gust (curly 5.4x, wavy 2.0x the peak without it). It does not hold
  volume: pressure is off, and the groom's spread about its centre (RMS radius) moves by at most 10% either way without it.
- **Result**: settle after a hard shake or head turn is 10-40% shorter with PIC 0.3 (20-50% with 0.7); energy falls to 1% 30-50% sooner; no case starts lingering; rest windows are quieter.

| `hair.sim` field | Default | Meaning |
|---|---|---|
| `grid` | true | Collective grid on. |
| `grid_pic` | 0.3 | PIC share per 1/60 s. 0.7 damps more but moved contact hair more. |
| `grid_pressure` | 0 | Compression-only pressure, m/s^2. Option only. |
| `grid_threshold` | 1.25 | Pressure threshold over the rest frame's densest cell. |
| `grid_voxel`, `grid_max_resolution` | 0.02 m, 32 | Cell size and side cap. |
| `grid_rest_skip` | true | S19e: no grid pass for an instance none of whose guides was awake in the frame before (above). `ORGHAIR_GRID_REST_SKIP`. |
| `grid_gather_dispatch` | true | S18d: the frame start's gather in its own dispatch, one thread a point (`ORGHAIR_GRID_GATHER_DISPATCH`); false: on the guides' threads. Same result (fast bitwise). |
| `grid_pic_skip_held` | false | S10d: points a collider pushed on in the last substep (normal reaction in `guideBlend`) take no PIC change. Option; S10e's repeats do not support it as a default ([S10e results](#s10e-results)). |

### Variation (S6)

Off by default (`hair.load {variation: true}` is the preset). Rod solver. Seeded, spatially correlated variation of the guides'
material and of the strands' curl, made once at build and before the rest state, so neighbours differ without per-frame noise.
Code: `GroomVariation.h`/`.cpp`, `GroomBuildSettings::variation` (`GroomVariationSettings`), `VariationOfGuide`,
`ApplyGuideMaterialVariation`, `VaryGroomCurl`, `VaryStrandCurl`.

- **Latent**: per varied quantity a standard normal `z` per strand = `sqrt(clump_share)` times a field over the roots plus `sqrt(1 - clump_share)` times the strand's own draw, bounded to `+-bound` (2.5). The field is 64 random Fourier features of a squared-exponential covariance of length `correlation_length` (3 cm), normalized to mean 0 and variance 1 over the groom. Positive quantities use the bounded lognormal `exp(sigma z - sigma^2 / 2)`. Draws are a hash of (seed, quantity, source strand): independent of order and threads.
- **Material per guide**, in the rows the rod already reads: a radius factor `fr` and modulus factor `fm` multiply the rows' stiffness by `fr^2 fm` (`HairGuideRodRest::stiffness`; `G/E` fixed so the twist ratio holds); one friction factor on `mu_s` and `mu_k` (`friction`); mass `fr^2` (`mass`, which also feeds the grid's mass). These were struct padding (zero means 1): no `.groom` schema change.
- **Curl per strand**, applied in the source before anything is built: the offset from the strand's centre line (the strand averaged over one curl period of arc) is scaled by an amplitude factor and turned by `curl_phase * z` radians, from nothing at the root over the first period. Strands curling under half a period are untouched.
- **Controls**: `hair.load {variation: true | {seed, ...}}`, `HairGroomCheck --variation 1` / `--var-*`. Preset spreads: stiffness log-sd 0.22 from radius 0.2 and modulus, friction 0.15, `correlation_length` 3 cm, clump share 0.7. Deterministic for a seed on CPU and GPU (checksum in `hair.load`'s reply). PIC pulls neighbours that differ on purpose back together; use a lower share there.
- **Result**: render strands barely change (mean grey difference 1.4 levels on `wcurly`); settled states do not differ more than without it. With the pull on, every groom returns to one state, varied or not; Yuksel grooms with the pull off return to one state within a millimetre either way (head and static friction hold them). Variation alone gives no history; history needs contact and friction.

### Ties, bundles and braids (S7)

Opt-in, only when a groom carries a rig. Rod and fast solvers (fast since S17c-S17g: [The fast solver](#the-fast-solver)); `cosserat` ignores the rig. `.groom` schema 6. Hairstyles
held by ties, pins and bundles, as local mechanical constraints on guides.

- **The rig** (`GroomSource.h`): `GroomTie` (ring at `center`, `axis`, inner `radius`, `mode` locked or sliding, `attach` transform or free, `static_friction`, `kinetic_friction`, `grip` N per member guide; members are strands or bundles at an arc length); `GroomPin` (arc-length range `[from, to]` held to the transform, `to` < 0 up to the strand's tie, `tie` index or -1); `GroomBundle` (centre rod root first, `radius`, `fibre_count`, `bonding_exponent`; members carry `strandBundles`, `strandBundleArcLengths`, `strandBundleOffsets`). Sidecar `<file>.rig.json` next to any `.hair` or `.abc` (`GroomRig.h`, `ReadGroomRig`, `LoadGroomRigFile`); `hair.load {rig}` gives one inline. A tie's `strands` is `"through"` or an index list. Malformed rigs are refused with the reason.
- **Builder**: binding by rig (`RigKey`): a strand binds only to guides of its own bundle or tie; a bundle member binds to its rod alone with weight 1 and follows the rod's material frames. `BuildRigGuide` resamples with a point exactly at the tie and at pin ends (`ResampleWithKnots`). `HairGuideConstraint` per guide: pin mask, tie points, tie parameter, bundle radius. The rest state is solved only after the last pinned point (`GuideRestStart`). Bundle rows take stiffness `N_b^(b_b-1) / N^(b-1)` (5.9 for 3,000 fibres at 1.5) and the fibre count's mass for the grid.
- **Constraint formulation** (chosen on the CPU, `HairTieTests.cpp`, 200-strand ponytail, `shake_hard`):

| Free tie variant | Containment past radius | Strain max |
|---|---:|---:|
| Projected every substep before each stretch pass (chosen) | 5.07 mm | 0.67% |
| Same plus once after the last pass | 0 mm | 16% |
| Tie points as stretch-pass anchors | 0 mm | 86% |
| Lagged a frame | 14.2 mm | 10.7% |
| None | 65 mm | 0.06% |

- Pins and a locked tie on the transform are kinematic points set on each substep's rigid pose, inside the banded solve (`W = 0`). Pinned frames are held (without it a tail drifted 19 mm at rest, 0.28 mm held). A tie carries the load summed over its clamp (`ClampReaction`).
- Free ties: `HairProjectFreeTies` (`hairSimulate.hlsl`), four Jacobi rounds keeping members within the radius of their centroid, net impulse zero, wave intrinsics (no barrier): the member guides share a wave, so the builder puts them in one block of 32 ranks and refuses a tie with more flagged ones. A tie that does not fit starts the next block; loose guides fill the gap, then more strands of the ties before it, and with neither the ties share the block with fewer guides; the wave's guides take the max substeps. Sliding: tie point pinned at a slot moved along the axis by `s` (kept in the guide's row 0 `scratch0`); past `mu_s` times the grip the slot moves by what is left after `mu_k` over the mass past the tie (Coulomb, one dimension). The slot moves the clamp, not material: the segment before the tie point is stretched by the slide (between two kinematic points while tied). Release: `hair.tie {instance, tie, release}` (`HairInstanceGPU::tieReleased`). **Give-back (S17i):** a released sliding tie whose point has slid keeps the tie's pins while its tie point goes back along the axis at `HAIR_TIE_GIVE_BACK_SPEED` (0.5 m/s, `HairTieGiveBack` in `HairRodShared.h`); the pins drop once the slide is 0 (at most one segment: 4-5 frames). Both solvers; the frame start reloads the guide's rig as tied (`tieGiving`, not in the team kernel, which takes no ties). A rig's instances are never far-tier; rig guides sleep by wave.
- **Metrics** `tie_containment`, `tie_load_share` (measured in frames a tied guide takes substeps; a sleeping rig keeps the last measured share, S12a; the weight is scaled by theta^2 where the theta step acts, S19e), `tie_slide`. Scenario `hair_ties.cs` (`HAIR_TIES_GROOM`: `ponytail`, `ponytail_free`, `ponytail_slide`, `braid`).
- **Result**: locked tie at rest: drift 0.28 mm, the tie carries 0.987-0.992 of the tail's weight, zero containment error in `shake_hard`. Free tie: 4.1 mm past a 12 mm radius under `shake_hard`. Sliding tie (grip 0.02 N, `mu_s` 0.4): 0 mm at 1 g, 29.6 mm at 6 g; released it falls as a locked tie does (1.22 m/s; locked 1.19). Let go at once it gave the stretched length back within a substep: 4.4 m/s in S7, 18.8 m/s on today's rod (the guarded substep halves the part and the stretch passes close the gap in it; `rod_guarded false` 3.6 m/s), 5.6 on fast ([S17i results](#s17i-results)).

### Mesh collision (S8a)

Opt-in per instance (`hair.mesh_collider`); needs a collision proxy requested before the model loads. Capsules remain the
default collider. Guides collide with a character's own mesh through a signed distance field of a decimated, skinned copy of
it, as one more collider beside capsules and spheres.

- **Proxy** kept at import by the renderer (`Extensions/MeshCollisionProxy.h`, see `docs/renderer-architecture.md` "Mesh collision proxies"). Requested by source file before load (`hair.mesh_proxy {source, triangles}`), found per entity afterwards. Welded and decimated with `meshopt_simplify` (4,096 triangles), keeps four strongest skin influences per vertex. Off unless asked.
- **One field per entity and settings (S11d)**, shared by every instance and scene collider that names it (`hair.mesh_collider {add}` gives an instance several; `users` in its status), in its entity's mesh space: the entity's proxies merged, box of cells around the proxy bounds (clipped to the reach of the grooms that own it when all of them are on its entity and no scene collider names it; made again when that changes) and grown by `margin`, at `voxel` (4 mm), coarser above `max_resolution` (160) a side or 1 M cells. Rigid entities: built once; skinned: rebuilt in each frame whose pose changed while a user is simulated, with two slots lerped by substep share. A field no one names is freed.
- **Build on the GPU** (`Hair::MeshField`, `hairMeshField.hlsl`, before grid and simulate): skin the proxy, splat each triangle into cells within 2 voxels (atomic min of distance and triangle id), jump flood (JFA+1), then **sign by winding number along z** (per-column triangle crossings). Shared arithmetic `HairMeshFieldShared.h`; CPU builder `HairMeshField.cpp` (tests, rest-state inverse, groom fit). The winding number replaced the nearest-feature pseudonormal sign, which failed for unions of closed parts. Open meshes whose holes face along z are signed wrong in those columns.
- **Gap closing (S10c)** (`close`, 8 mm): after the sign, the field is closed (a morphological closing: dilated by the radius, then eroded) so grooves narrower than twice the radius are solid and have one outward gradient. Seeds are cells at least the radius out with a neighbour under it; each stands for the dilated boundary's point (its centre less its unit central-difference gradient times its distance past the radius); a second jump flood (`HairMeshCloseSeedCS`, `HairMeshCloseJumpCS`) gives every cell under the radius its nearest such point, and the cell takes the smooth minimum of `d` and `radius - reach + voxel` over half a voxel (`HAIR_MESH_CLOSE_BLEND`; S10d, a plain minimum left a crease where the fillet met the face; `HairMeshCloseResolveCS`, then `HairMeshCloseApplyCS`, so every resolve reads the unclosed field; `HairMeshClosedDistance`). The voxel's tolerance absorbs the reach's curvature error (regular surfaces change by under 0.375 voxel; a plane not at all). CPU `CloseMeshField`. A guide segment cannot resolve a narrower groove with point contacts: on the bust the gap behind the ear is 3 mm at its base and about 10 mm at its top, and guides straddling it (one point in the groove, the next outside, opposite normals) jittered in a frame-periodic cycle.
- **In the solver** the field is one entry of the instance's collider list ([Colliders](#colliders)). `HairColliderGap` gives gap, normal and surface point for either kind (up to three Newton steps along the gradient). Friction surface motion: `HairColliderSurfaceStep` (rigid) plus `HairColliderDeformStep` (skinning, by barycentrics). Tunnelling guard `HairFieldPathCrossed` in the rod's first projection.
- **Valleys: two faces (S10e, `rod_field_faces`, default on).** The field is one collider, so contact admission never admitted its second face: a point on one face of a valley (the ear's front, the collar) that the solve moved along it into the other went face to face in alternate substeps (normals 47-80 degrees apart). Now, in the admission pass, a point on the field whose solved position lies inside the field under a face more than 10 degrees from the one it lies on (`HAIR_ROD_FACE_COSINE`; S10e had 30, which left a 29-degree valley by the bust's ear half admitted: [S10f results](#s10f-results)) has that face admitted as its second contact normal: the plane through where the solve took it, kept in `Hair.SimScratch` row 12 (stride 13) and the admission code slot `HAIR_ROD_FACE_ADMITTED` (`hairRod.hlsli`). The point then moves only along the crease. A body or another entity's field whose origin moves more than 0.512 m in a frame (64 substeps of 8 mm) is placed, not swept (`HAIR_SIM_COLLIDER_TELEPORT`). Every field takes its previous pose from `Hair.SimPrevious` (S11a; S11d: the collider pass's start pose).
- Grooms built at load can be fitted to a scalp mesh (`hair.load {scalp: {source, center, shell, fit, bind}}`, `FitGroomToScalp`), and `bind` gives per-root joint attachment. `hair.load {rod_inverse: {mesh: true}}` adds the mesh to the rest-state inverse (the stability check does not see it). `hair.load {yaw_degrees}` turns a file groom about +Y.

| Control | Default | Meaning |
|---|---|---|
| `hair.mesh_proxy {source, triangles}` | 4,096 triangles | Keep a proxy for meshes from files whose path contains `source` (0 stops). Before model load. |
| `hair.mesh_collider {instance, entity, voxel, max_resolution, margin, close, solve, always_build}` | 0.004 m, 160, 0.02 m, 0.008 m, true, false | Collider from `entity`'s proxies. `close`: gap closing radius (0 off, below 0 one voxel). `solve: false` measures only. `instance` alone returns status. |
| `hair.load {scalp: {...}}` | fit, bind true | Fit to scalp mesh, bind roots to joints. `shell` in groom units. |
| `hair.load {rod_inverse: {mesh: true}}` | false | Scalp mesh among the inverse's colliders. |
| `hair.dump {buffer}` | | Adds `mesh_colliders`, `mesh_vertices`, `mesh_triangles`, `mesh_skinned`, `mesh_fields`. |

- **Result**: what a viewer sees go through the bust falls 2-8x with the mesh on grooms reaching the shoulders; the deepest drawn vertex is shallower in 17 of 19 cases. Procedural grooms start 3-9x calmer than on the sphere (`combed` 0.108, `shoulder` 0.055 m/s). Build 3.51 ms at 4.7 mm, 1.83 ms at 6 mm, 0.98 ms at 8 mm (about 4.7 ns a cell, mostly the flood); a query costs about four capsules (simulate pass -22% to +15%). Field error at 4 mm: mean 0.039 mm, max 1.47 mm (ears, collar); it resolves parts about two cells thick. Memory (S11d) 64 MB of field cells pooled: about five skinned 4 mm busts or sixteen at 6 mm. Use 4 mm for a rigid entity, 6 mm for a skinned one rebuilt each frame.

### Covering hair (helmets, hats) (S11e)

Opt-in per instance (`hair.cover`), rod solver only. A helmet or hat is a collider of the instance's list (normally its mesh field, on
its own entity, `hair.mesh_collider {add}`); the cover names it by entity and gives a region in its mesh space: a plane `rim` along
`axis` from `center` (with `top`, a band), and the cavity, an ellipsoid of semi-axes `radii` under the shell's inner surface.
Contact alone does not hold hair under a shell: it slides, a tight fit squeezes it between scalp and shell and never sleeps, and curls
taller than the gap are crushed at the cost of a hundred milliseconds a frame ([S11e results](#s11e-results)). The cover pins it.

- **Equip** (`blend_seconds`, 0.4 s of simulated time, smoothstep): each frame each guide adds to its pin mask (`Hair.CoverPins`, a
  `uint2` per guide by rank, over S7's pins and S11a's covered points) its run of points from 2, where the collider ends the frame: the
  first point in the capture region (above the rim, under `top`, within the cavity grown by `reach`, 1 m: everything above the rim; or in
  the band under the rim as deep as `shell` within the shell's outer surface, the lip) or on the shell (S12c: above the rim, outside the
  cavity, within twice the shell's thickness of it), the points after it that are either, and the points before it back to point 2 while
  they are above the rim within that reach (S12c, `HairCoverRunTakes`/`HairCoverUnder`): no free section is left between two kinematic
  ends, and no free point beyond the shell neighbours a pinned one under it. Pinned points are kinematic (`rig.pins`: no integration, pull,
  contact or solve; frames held). They go with the head and move their share of the blend's rest into the cavity less `margin`, along
  their ray from `center` (`HairCoverSquash`; a ray's points all go to one place, so no per-point store is needed). The covering
  collider is placed, not swept, through the equip: a helmet put on at once lands on the hair it pins instead of sweeping through it.
  A frame that resets the guides starts the equip again; an entity that jumps further than `teleport_distance` under a held cover has its
  hair captured and squashed again in the next frame, with no blend. (Skinned roots that jump alone are not seen.)
- **Held**: the mask is fixed; pinned points ride the covering collider's pose path. A guide pinned whole takes one substep and sleeps
  at once; the free tails start under the rim with their groomed goal and collide with the shell. Equip and release frames send every
  guide to the solver's frame (the rest test and sleep count them as disturbances).
- **Release** (`hair.cover {release}`, `release_seconds` 0.5): pinned points go from where they are, carried by the head, to their rigid
  pose; then the mask is dropped. S12c: while the covering collider is listed, a way back that ends above the lip band's foot outside
  the cavity (the shell still on, or not yet lifted off) stops at the cavity less `margin` (`HairCoverSquash`), so a release under a
  helmet still worn leaves that hair free inside it, in contact (before: it went through the shell). A collider gone from the list (its
  entity removed) starts the release, unclamped.
- **Render** (`hairSelectEvaluate.hlsl`, `HairCoverStrand`): a drawn strand's run of vertices (the guides' rule, from vertex 0) is squashed
  as the guides are (by the equip's share; the motion vectors keep the strand's own motion), and with `cull` a segment whose two ends
  are above the rim inside the shell's outer surface (`radii` + `shell`) is not drawn (its segment id is invalid for every raster,
  shadow and volume pass). Guided interpolation's penalty still applies before.
- Metrics `cover_guides`, `cover_points` (simulate), `cover_culled`, `cover_clamped`, `cover_poking` (evaluate: segments hidden,
  vertices squashed, of those the ones that were outside the shell above the rim). Pin rows: `HairCapacities::coverGuides` (65,536
  guides, 0.5 MB).
- **Look parameters**: `margin` (how far inside the inner surface pinned hair sits: 2 mm), `reach`, the lip band (`shell`) and
  the release time decide how flattened the hair is and where the free hair leaves the rim. A band cover (`top`, `reach` = `shell`)
  pins the band and, since S12c, the hair between the root and the band and what the shell overlaps; only crown hair that stays in the
  cavity without reaching the band is free (the user's call: a hat's crown hair passing through the band no longer moves under it). Points the groom holds kinematic (points 0
  and 1, on the root frame) cannot be moved: a shell tighter than the groom's root layer keeps them inside it (hidden by the cull).
- Rod and (S17c) fast solvers. Not covered: the cosserat solver; a hood that slides on the head (a band region with `top` and contact for the rest is
  the mechanism, not measured); a cover on a joint of another skeleton is followed as its collider is.

### Render strands by guided interpolation (S8b)

`hair.sim {pgi}` is on by default but active only for near-tier instances that have a mesh collider (`pgiTierWeight`); all
others stay frame skinned. `pgi_fast` on by default. Rod solver only. Near render strands are rebuilt from their roots, one
segment at a time (Hsu, Wang, Pan, Gao, Yuksel and Wu 2024, physically guided hair interpolation) instead of frame skinning,
with a penalty keeping them out of colliders.

- Per segment `i` the evaluate pass finds the frame `Q_i` balancing a bend toward a preferred frame `P` against a normalized force `s` on the far end; end at `x_i + l_i Q_i t_i`. Local solve (their Eq. 15-17, Theorem 4.1 for any rest direction): `q` proportional to `(lambda I + 2M) P`, `lambda = 2|s| + 4`. `HairPgiSolveSegment` in `HairInterpShared.h` (shader and CPU). No per-strand memory: the rest Darboux vectors are the identity in the rod's frames; the rest shape lives in the strand's stored points.
- The guides give their joint turns `R_k = Q_k Q_{k-1}*`, interpolated by curve parameter and the strand's three weights; `P = R Q_{i-1}`. Drift toward frame skinning by force `s = pgi_drift ((x_skinned,i+1 - x_i) / l_i - P t_i)`.
- Near clusters only: within `pgi_near_levels` of the stored level; one level further, fade to skinning. Shadows stay skinned. Guides, non-rod instances, and tied or bundled strands stay skinned.
- `pgi_fast` (`HAIR_PGI_FLAG_FAST` in `hairSelectEvaluate.hlsl`): one sweep (this frame's); previous position is the frame-skinned previous position plus the guided offset now. The frame-skinned strand is evaluated every `HAIR_PGI_SAMPLE_POINTS` (4) stored points and its offset interpolated in between.

| `hair.sim` field | Default | Meaning |
|---|---|---|
| `pgi` | true (acts only near tier with mesh collider) | Guided interpolation. `ORGHAIR_PGI` sets at start. |
| `pgi_drift` | 0.05 | Share toward the frame-skinned strand. |
| `pgi_penalty` | 1 | Penalty gain (0: none). |
| `pgi_margin` | 0.0005 m | Offset from collider surfaces. |
| `pgi_near_levels` | 1 | Vertex levels counted near. |
| `pgi_transfer` | `joints` | `frames`: turn of interpolated frames instead. |
| `pgi_alternate` | false | Measurement: guided in odd frames only. |
| `pgi_fast` | true | One sweep plus sampled skinned base (`ORGHAIR_PGI_FAST`). |
| `pgi_tier_seconds` | 0.25 | Fade in and out of the near tier. |

Metrics: `strand_inside_depth_mean`, `pgi_strands`, `pgi_penalties`, `pgi_offset_mean`/`_max`, `vertex_motion_mean`/`_max`,
`length_error_mean`/`_max`. `hair_stress.cs` reports `render_skinned` and `render_guided` per case.

- **Result**: with a mesh collider guided strands are inside 3.5-15x less often, about half as deep; the skinned bust's head turn through long hair goes from 6.4% of strands inside to 0.05%. With capsule colliders on the bust nothing changes (the penalty is only as good as its collider). Arc length is kept exactly (skinning stretches single strands up to 13-43% in the worst frame); curl amplitude within 1-2%; interpolation error down 2-31%; no jitter at rest. Cost of `Hair::Evaluate` against skinning: two sweeps 2.3-2.5x; `pgi_fast` 1.6-1.9x on `wstraight`, 1.46-1.52x `wcurly`, 1.22x untiered crowd, 1.10x tiered. `pgi_fast` quality is close (`wstraight` inside 0.53% vs 0.47%).

### Crowd tiers and memory (S9)

Tiers and sleep on by default. Three crowd tiers by on-screen size, rod scratch lent per frame, per-guide sleep, halved guide
pools. Code: `TierFor` and the tier loop at the end of `PlanSimLevels` in `HairRuntime.cpp`; `UpdateFrame` for scratch; sleep
in `hairSimulate.hlsl` and `hairGuideLevels.hlsl`.

- **Tiers** use the simulation LOD's coverage: far below 0.125, near at 0.25 and above (`sFrac` 2), mid between, and far beyond `tier_far_distance` if set. A boundary is crossed only once coverage is 15% past it and the instance has stayed 0.5 s; a new instance takes its tier at once. **Near**: rod, full grid, guided interpolation (if `pgi` and a mesh collider), air field; `pgiTierWeight` ramps over `pgi_tier_seconds`. **Mid**: rod, grid at most `tier_mid_grid_resolution` (16) cells a side, frame skinning. **Far**: rod, no grid. Rigged instances are never far.
- The far tier is not the fast solver: carrying frames across solvers kicked the hair (26-28 mm vertex move at the switch vs 8 mm around it). Kept as `tier_far_fast` (alias `tier_far_current`) and as the fallback when scratch runs out.
- **Scratch lent per frame**: only rod and cosserat get `Hair.SimScratch` rows (a prefix of the simulated guide rows), from a pool `HairCapacities::simScratchRows` (327,680 rows since S10c: a groom at the builder's limits, 4,096 guides of 65 points, needs 266,240 and fell to the far tier at 262,144). Row place changes each frame (`HairInstanceGPU::simScratchBase`, `HairRodScratchSlot`); cosserat history restarts when rows moved.
- **Sleep**: a guide counts quiet steps in `guideState` bits 16-23 (fastest point under `sleep_speed`, grid change under it, root frame, colliders, mesh field and poses still, no control change `HAIR_SIM_SLEEP_WAKE_ALL`, no gust `HAIR_SIM_SLEEP_GUSTY`). After `sleep_seconds` it sleeps (`HAIR_GUIDE_STATE_ASLEEP`): no substeps, velocity zero. Wakes in the first frame anything moves it, and (S10f) in the frame its instance's colliders or body entity are replaced, its mesh field is first built, or a body or field is placed by the teleport rule (before, a still collider put over sleeping hair left it asleep inside). Only the colliders the guide's broad phase keeps count (S11b: a collider moving elsewhere no longer wakes the groom), and their travel only when their transform (or root shift) changed at all (S11a, `HairTransformMoved`: before, a still mesh field's box corners read 6e-8 m of round-off travel every frame and no mesh-collider guide ever slept); any real motion, however slow, still wakes and sweeps. Decided on the GPU in-frame (CPU readback is frames late). A guide asleep that nothing disturbs stays asleep through the rest test (S11c), which reaches the same decision without the solver's frame (a guide within 1% of the speed thresholds, or whose root moved, takes the frame; S11d: a collider that moved, turned or was placed sends it to the frame only when its swept box comes within the guide's box grown as the broad phase grows it at the sleep speed, so guides away from a moving prop stay on the rest path). Evaluated guides sleep when all parents do; rig guides sleep by wave, and (S17h) stay on the rest path only all together (before, a rig never took it: its sleeping guides paid the frame start's O(n^2) grid gather every frame, ~2 ms for the braid). A tier change does not wake a guide. S12a (`rod_frame_velocity`): a guide in a substep-scale cycle (fast at the last substep, nearly still between frame ends) ends its frames with its velocity over the frame, so it and its grid neighbours can count quiet steps.

| `hair.sim` field | Default | Meaning |
|---|---|---|
| `tiers` | true | Crowd tiers (`ORGHAIR_TIERS=0`: all near). |
| `tier_near_coverage`, `tier_far_coverage` | 0.25, 0.125 | Boundaries. |
| `tier_far_distance` | 0 | Above 0: far beyond this many metres too. |
| `tier_hysteresis`, `tier_min_seconds` | 0.15, 0.5 | Share past boundary and dwell time. |
| `tier_mid_grid_resolution` | 16 | Mid tier grid side cap. |
| `tier_far_fast` | false | Far tier on the fast solver (kicks hair on leaving). |
| `sleep_speed`, `sleep_seconds` | 0.002 m/s, 0.5 | Quiet threshold and duration; 0 off (`ORGHAIR_SLEEP=0`). |

Reported: `tier_instances`, `tier_changes`, `scratch_rows`, `scratch_starved`, per instance `tier`, `scratch_rows`,
`sleeping_guides`, `woken_guides`, `sleeping_evaluated`. Scenario `hair_tiers.cs` (`HAIR_TIERS_OUT`, `_TIERS`, `_SLEEP`,
`_GRID`, `_FAR_CURRENT`, `_MEDIUM`).

- **Result** (crowd of 100 grooms, 1,024 guides, 43 simulated, near, solo): `Hair::Grid` + `Hair::Simulate` + `Hair::GuideLevels` 2.38 to 1.75 ms with tiers (26 simulated 1.69 to 1.29 ms); a still crowd 0.23 ms asleep (1.68 with sleep off); grid 0.66 to 0.08 ms; target was at or under the old fast solver's 2.5 ms. Pooled memory 974 to 666 MB before the air buffers (`Hair.SimScratch` 224 to 28 MB, `Hair.GuidePoints` 160 to 80, `Hair.GuideFrames` 64 to 32). No tier change or wake shows a pop (first moves 6.07 and 4.03 mm with or without sleep).

### Guide contacts (S10b)

Opt-in (`hair.sim {guide_contacts}`, `ORGHAIR_GUIDE_CONTACTS`), near-tier instances of the rod solver only. Sparse
frictional contacts between the segments of different guides, meant to let hair rest on hair. Code: `HairContactShared.h`
(arithmetic for C++ and HLSL), `hairContact.hlsl` (pass `Hair::Contacts`, `HairContactPass` in `HairExtension.cpp`, between
`Hair::Grid` and `Hair::Simulate`), the loads' use in `hairSimulate.hlsl`, the CPU reference `HairContactCpu.h`
(`ContactWorld::Step`), `GuideContactRadii` in `GroomBuilder.h`, tests `HairContactTests.cpp`, whole-groom CPU runs
`HairGroomCheck --contacts`.

- **Lock radius.** `GuideContactRadii`: the root mean square, by binding weight, of the distance from each bound strand's
  point at a quarter, a half and three quarters of its arc to the guide's point at the same share (median 5.5 mm on
  `combed`, 11 mm on 65-point `wcurly`). Two segments touch within the sum of their radii; a pair groomed closer is held at
  its groomed distance, and a pair groomed within a quarter of it is one lock (no contact). Fewer simulated guides stand for
  wider locks: the radius grows with the square root of the guides each simulated guide stands for.
- **Mass (LOD-invariant).** A point's mass is the fibre it stands for (`GuideFibreLengths`, the grid's), in mean guide
  points, times the groom's guides over the simulated ones, so the simulated guides carry the whole groom's weight at any
  level. Evaluated (non-simulated) guides have no contacts: they follow their parents, and their mass is in that factor.
- **Finding pairs.** Each frame the pass lists every simulated segment (from point 1 on) in each cell of a world hash
  (`contact_cell` 3 cm, the grid's frame, `contactBuckets` 262,144 buckets) its box touches, the box grown by the lock radius,
  a quarter of the contact distance (`HAIR_CONTACT_FIND_SHARE`) and the points' travel in the frame. A segment walks its cells'
  lists for higher-ranked guides' segments (the lower rank owns a pair; tested in the first cell both boxes share) that will
  come within the contact distance in the frame. **Bounds**: 27 cells a segment (a larger box is listed in its middle cell
  and looks for nothing: `contact_listings_dropped`), 64 nodes visited a cell list (`contact_visits_cut`), 1,048,576 nodes a
  frame, 4 slots an owner segment (`HAIR_CONTACT_SLOTS`; the nearest new candidates win, a held contact is never pushed out:
  `contact_slots_full`).
- **Contact response.** A contact is a pair of segment parameters, a normal (the side it was found on, kept while less than
  a contact distance through; further it is let go: the segments passed through), a normal force, a tangential force and a
  static anchor (both segments' material points). Its force is constant over the frame that follows and equal and opposite
  on the two guides (impulses in fixed point, `Hair.ContactLoad`), so momentum is conserved exactly. Each frame it changes by
  one projected Jacobi step on the relative velocity at the frame's start (Moreau's velocity-level contact, warm started):
  the approach is taken out (inelastic) and a gap may close only as far as it is open; never a pull. Friction holds the
  anchor (relative tangential velocity out, a fifth of the anchor's slip a frame) within `mu_s` times the normal force (the
  material's, as against colliders), else slides at `mu_k` and moves the anchor. A penetration is pushed back a fifth a frame
  by moves that keep the velocity (split impulses: position and previous position move together, capped at 1 mm a point a
  frame), not by the force (Baumgarte's bias put energy back in). A contact is let go once its gap opens past half its
  distance with no force. Pairs meeting faster than 0.5 m/s (`HAIR_CONTACT_SPEED_LIMIT`) take nothing that frame: the
  frame-late force cannot stop an impact.
- **Integration: once a frame, between dispatches.** The simulate pass is one thread per guide; a contact couples threads
  of different waves, groups and dispatch rows, so it cannot be synchronized inside the pass as S7's free ties are (wave
  intrinsics within one wave each substep). The dispatch boundary is the synchronization: the contact pass solves every
  contact once from the state the last frame left, and the simulate pass takes the result as a known load in every substep
  (and every guarded part) of the frame. On the CPU the once-a-frame pass settles the probe's crossing on its share with no
  overshoot, where once a substep with the same rule overshot 59% and had not settled after 10 s.
- **Mass splitting by bending reach.** A Jacobi step sized for one point's mass was a tenth of what a 16 cm guide's crossing
  needed (the beam's inertia over a frame is a few points'; the guides fell through each other). A point's inverse mass is
  `n / (m R)`: `R` = `(EI / rho A)^(1/4) sqrt(T)` over its segment length (`HairContactReach`, a bending wave's reach in the
  frame, at least the point), `n` the contacts on the points within that reach. Twice the reach rang for over 10 s; half of
  it never closed the crossing's penetration.
- **Sleep, tiers, LOD.** A sleeping guide takes neither force nor move (it holds still, as a support; its partner's impulse
  still applies, so momentum goes into it). Contact rows are held per instance from frame to frame (a block of
  `contactRows`); new rows or a reset start empty. Mid and far tiers have none.

| `hair.sim` field | Default | Meaning |
|---|---|---|
| `guide_contacts` | false | Guide-to-guide contacts on near-tier rod instances. |
| `contact_radius` | 1 | Factor on the lock radius. |
| `contact_cell` | 0.03 m | The hash's cell size. |

Metrics (per instance, a frame): `contacts`, `contacts_loaded`, `contacts_sliding`, `contacts_created`, `contacts_released`,
`contact_listings_dropped`, `contact_visits_cut`, `contact_slots_full`, `contact_candidates`, `contact_lift_share` (the
contacts' vertical forces over the simulated guides' weight); `hair.sim` reports `contact_instances`, `contact_rows`,
`contact_starved`. `hair_stress.cs` keeps them per case (`contacts_release`, `contact_lift_release`, `contacts_end`, ...).
Result: [S10b results](#s10b-results) (off by default: on the test grooms contacts carry little weight, make hair linger and cost 4-30 ms a groom).

### Media: drag, shielding, airflow

Hair moves through a medium (`hair.medium`, per scene). The default drag is still the per-groom `rate` model; the four stages
below add physical drag, then shielding, a local air field, and anisotropic porous coupling. Physical drag is selected by
`hair.medium {preset}` or `drag: "physical"`; the later features act only with it.

#### Physical drag and media (M0)

Drag from the fluid and the fibre's geometry instead of a per-groom rate, with buoyancy, air and water presets, and hair
reading ProceduralWind's field where that plugin runs.

- **Force across the fibre** (`HairDragShared.h`, one text for HLSL and C++): `F = 1/2 rho_f d C_D(Re) |w| w`, `Re = rho_f |w| d / mu`. Lamb's (1911) Oseen solution `C_D = 8 pi / (Re (2.002 - ln Re))` up to Re 0.5; White's fit `C_D = 1 + 10 Re^(-2/3)` from Re 2; smoothstep in `ln Re` between. In `F = a w + b |w| w` form: Lamb range `a = 4 pi mu / (2.002 - ln Re)`, `b = 0`; White range `a = 5 mu Re^(1/3)`, `b = rho_f d / 2`. Below Re 1e-3 the rate is held. Along the fibre: half the linear part, no form drag.
- **Invariant by construction**: a guide of `fibre_count` fibres has mass N times a fibre's and drag area N times, so drag per unit mass is one fibre's (`DragCoefficientsOf` in `HairRod.h`).
- **Exact integration** (`HairDragRelaxedStep` in `hairDrag.hlsli` and `HairRodCpu.h`): at step 2r (using the strand direction where the substep starts) the velocity relative to the air is split across and along, each relaxed under buoyant weight `(1 - rho_f / rho_h) g` by the exact solution of `dw/dt = a - k w`: `w e^(-kh) + a h (1 - e^(-kh)) / (kh)`. Stable for any substep. Added mass optional across only.
- **Medium** per scene (`hair.medium`, `HairSimSettings::medium`): air 1.2 kg/m^3, 1.8e-5 Pa s; water 998, 1e-3.
- **One wind for foliage and hair**: `shaders/include/dynamicWindShared.hlsli` has `DynamicWindSampleRenderer` and `DynamicWindGust`; `Extensions/DynamicWindField.h` names the resources. `Hair::Simulate` finds the frame state by name; air velocity = field exposure x strength x `procedural_wind_speed` (10 m/s at strength 1) x gust, when `wind_source` is `procedural` and strength > 0, else `hair.sim wind`. The hair plugin links nothing of ProceduralWind. Demo: `BR_DEMO_PROCEDURAL_WIND="strength,gust,x,y"`. Scenario `hair_wind_share.cs`.

| Control | Default | Meaning |
|---|---|---|
| `hair.medium` `preset` | air | `air` or `water`; also selects `drag: physical`. |
| `hair.medium` `density`, `viscosity` | air's | kg/m^3, Pa s. |
| `hair.medium` `buoyancy`, `added_mass` | true, false | Fluid's weight off gravity; added mass across the strand. |
| `hair.medium` `drag` | `rate` | `physical` or `rate` (groom's `drag`, 1/s, half along, no buoyancy). |
| `hair.sim` `wind_source` | `procedural` | ProceduralWind's field if in graph and blowing, else `wind`; `hair`: always `wind`. |
| `hair.sim` `procedural_wind_speed` | 10 | m/s at field strength 1 and exposure 1. |
| `hair.medium` `exposure` | `"groom"` | Drag exposure: each guide's measured one (below), or a share 0-1 everywhere (1: M0-M3's isolated fibres). Acts only with the physical drag. |

- **Exposure** (S10a; `hair.medium {exposure}`, `HairDragCoefficients::exposure`, `HairInstanceGPU::dragExposure`): the drag's resistance as a parameter of its own. A guide stands for a lock of N fibres; fibres in line shadow each other, so the lock takes less than N isolated fibres' drag. The exposure scales the drag **rates** only (guide integration, the field's exchange, the shielding march's sink); the fibre's mass and solid volume that the air passes infer from `dragViscousRate` and `dragReynoldsPerSpeed` stay the fibre's own (substituting a compact lock's coefficients there would have inflated them 100x and 200x). `GroomDragExposure` (`GroomBuilder.h`, at load, threaded) measures it from the groom's own fibre spacing, the method of `tools/hair_exposure_probe.py`: at a quarter, half and three quarters of every fourth drawn strand, a disk across the strand of the lock's envelope radius (`r sqrt(2N)`, 0.566 mm at the default material) collects the drawn fibres crossing it within 37 degrees, each strand once; seen broadside in two directions, the union of their projected widths over the sum of the widths (the silhouette) is the share of frontal area the air meets. A guide's exposure is the binding-weighted mean of its strands' samples; it depends on the drawn strands only (identical at 4,096 and 1,024 guides). With `"groom"` each guide point takes its guide's (the high f16 half of `Hair.GuideRodRest`'s `mass`, beside M3's alignment, `HAIR_SIM_AIR_GUIDE_EXPOSURE`), the porous field's orientation splat is weighted by it (a face's exposure is the tensor's trace over its fibre volume), and the instance row holds the groom's mean for the march and far tier. Measured: `wcurly` mean 0.83 (silhouette p10/p50/p90 0.56/0.87/1.00, fibres in the disk p50 4, p90 15, max 132; the user's source-strand count was 5/17), `wstraight` 0.85, `combed` 0.89, `shoulder` 0.93, the suite's procedural grooms 0.97-0.99 (sparse). Load time 0.04-0.14 s for the procedural grooms, 0.42-0.45 s for the 50,000-strand Yuksel grooms (threaded).
- **Result**: CPU terminal velocities match theory to 5 digits at any substep (air 0.45049 / 0.85744 m/s; water 3.7893 / 6.3538 mm/s); drag per unit mass equal for 1, 100, 10,000 fibres a guide. Physical air alone settles hair 2-3x sooner and lags the head further, but follows wind 3-4x further and curly guides stretch up to 473% in strong winds (the rate: under 0.4%), hence not the default. Default `wstraight` turn: rate drag 52.9 mm peak / 1.40 s settle vs physical air 61.3 mm / 0.38 s.

#### Volumetric wind and shielding (M1)

On with the physical drag (`hair.medium {shielding: true}`). The air reaches a guide point through the hair and body in front of
it: the grid's fibres take the air's momentum, body colliders stop it, and air left inside the groom moves with the hair.
Drag also enters the rod solve's mass. (Derived independently; Unity's demoteam hair is under a licence not used here.)

- **Air at a point** (`hairSimulate.hlsl`, frame start, scratch row `HAIR_ROD_SCRATCH_AIR`): `u = v + T (u_free - v)`, `v` the hair's mean velocity about the point (grid momentum over mass, own guide included), `T` the gathered transmittance. Relative wind `u - v = T (u_free - v)`; inside dense hair `T` is near 0 so drag is stationary-air resistance. Same formula for wind and still air.
- **Transmittance** (`Hair::Grid` fourth dispatch, `HairGridAirCS` in `hairGrid.hlsl`; `Hair.GridAir`, one float a cell): march upstream from each cell's face one voxel a step through the air's 1-D momentum balance `dU/ds = -sigma U`, `sigma = L (d/2) C_D(Re) = 2 phi C_D / (pi d)` (`L` fibre length per m^3 from the grid's fibre volume channel, `phi = L pi r^2`). Artist scale `shield_scale`. Integrated in two halves exact for the linearized loss (`HairAirAttenuated`; within 6% of fine RK where constant `sigma` was 77% off). A cell holds `HairAirCellSpeed`: the speed at which its fibres would take exactly the momentum flux the air loses. The gather takes the RMS of the corners' `T`. Solid occlusion: capsules (through the attach bone) and the mesh field (`HairMeshFieldDistance`) stop air within half a voxel of a surface.
- **Far tier** has no grid: `v` is the entity velocity and `T` one scalar per asset, `HairInstanceGPU::airFarTransmittance` (RMS of `T` last measured on any gridded instance of the asset, `HAIR_SIM_METRIC_AIR_SQUARES_SUM`).
- **Drag in the solve's mass** (`drag_in_solve`): backward Euler `(M + h C)(x - y~)/h^2 = F`, point inverse mass `w = 1 / (1 + a + h k)` (`HairDragSolveWeight`) used in the banded rod solve, both stretch-pass paths and the shape pull. Isotropic; the rate model's arithmetic is untouched (`g_HairDragInSolve` false: weights exactly 1). Cosserat and (S17f) fast get the shielded air but not the weights. S17i: the weights are 0.97 at rest and 0.88 at 1 m/s (exposure 1) and are not what settles the rod in shielded air (off: the same settle times and leftover speeds).

| `hair.medium` field | Default | Meaning |
|---|---|---|
| `shielding` | true | With physical drag: air through the grid's fibres and the body. |
| `shield_scale` | 1 | Scale on optical depth (0: none). |
| `drag_in_solve` | true | Drag in the rod solve's mass. |

Per-instance metrics: `air_points`, `air_transmittance_mean`, `air_transmittance_rms`, `air_far_transmittance`,
`air_leeward_points`, `air_leeward_mean`, `air_windward_mean`, `air_inner_points`, `air_inner_force_mean`,
`air_outer_force_mean`, `air_lost_newtons`, `air_taken_newtons`.

- **Result**: curly strain in steady wind and short gust back to the rate's level (0.01%, from 135-140%); strong gust `wcurly` 473 to 102%, suite curly 113 to 60%; straight and wavy under 1.4%. Transmittance mean about 0.07-0.18; outer points take 5-15x the drag of inner ones; downwind of the head `T` is half to a third of the windward side's. Air pass about 0.3 ms in wind (none at rest in still air). Momentum balance `air_taken / air_lost` 0.64-1.11. A shielded groom settles slower (1.2-2.0 s) than the rate (1.0-1.4): air inside moves with it, only the outer layer meets still air; bulk damping about 0.25 /s.

#### Local airflow (M2)

Opt-in (`hair.medium {airflow: true}` with the physical drag); near tier only. A persistent, incompressible disturbance
velocity field about the character, in its collective grid. It flows round head and body and exchanges momentum with the hair
both ways (entrainment, air that keeps moving after the hair stops).

- **Layout**: lives in the grid's fluid channels (`HAIR_GRID_FLUID` 11). Grid cube larger by `air_margin` (25%), at most `air_resolution` (32) cells a side (`wcurly`: 5.8 cm cells). Staggered (MAC) grid: velocity components on lower faces; the outermost layer is the far field (`HairAirFarCell`, `HairAirFarFace` in `HairAirShared.h`: free air, pressure 0). Stable grid allocation for every grid (`RowAllocator` `gridBlocksAir` / `gridBlocksRest`, `ReleaseGridBlock`): the first `HairCapacities::airCells` (393,216) cells serve possible field grids, with `Hair.AirWork` (12.6 MB); the clear pass keeps the fluid channels.
- **State**: the field holds the disturbance `u'` of the free air `U` (the air is `U + u'`); both advect with the whole velocity. (Storing the whole velocity stalled a switched-on wind; a "step ago" free air failed since `hair.sim` wind has no history.)
- **Solver** once a frame, seven passes in `Hair::Grid` (`hairAir.hlsl`): `HairAirAdvectCS` (semi-Lagrangian, midpoint backtrace, also the shift by whole cells via `airOrigin`); `HairAirVorticityCS`; `HairAirForcesCS` (body velocity on solid faces, vorticity confinement `epsilon h (N x omega)`); `HairAirPressureCS` (red-black Gauss-Seidel on `phi = p dt / rho`, `air_pressure_iterations` times two sweeps, over-relaxation 1.7, warm-started); `HairAirProjectCS`; `HairAirExchangeCS`; `HairAirMeasureCS`.
- **Exchange with hair** per face (`HairAirExchangeShare`): `u' = u - s (u - v)`, `s = r a / (1 + a (1 + r))`, `a = dt rate`, `r = m_h / m_f`, `m_f = rho voxel^3`. Implicit, stable for any rate, momentum conserving. Done last (before projection it made the hair take 1.46x what the air lost). Guides read `u'` (transmittance 0); M1's march remains for the mid tier, blending, and the far scalar.
- **Blending and sleep**: `airFieldWeight` ramps over `air_fade_seconds`; gather `air = (1 - w)(v + T (U - v)) + w u'`. A guide is not quiet while any point sees air faster than `air_sleep_speed`; air passes skip an instance whose field is quiet (`HairGridStateGPU::airQuiet`, `hairSpeedMax`) with still hair and no free wind.

| `hair.medium` field | Default | Meaning |
|---|---|---|
| `airflow` | false | Local field for near-tier instances. |
| `air_resolution` | 32 | Max cells a side (4 to 64). |
| `air_margin` | 0.25 | Grid growth over the groom's. |
| `air_interval` | 1 | Step every N grid frames (1 to 8). |
| `air_hero_coverage`, `air_hero_resolution` | 0 (off), 64 | Hero threshold and resolution. |
| `air_vorticity` | 0.3 | Confinement epsilon. |
| `air_pressure_iterations`, `air_over_relaxation` | 20, 1.7 | Pressure solve. |
| `air_sleep_speed` | 0.02 m/s | Still-air threshold. |
| `air_fade_seconds` | 0.25 | Fade at tier changes. |

Metrics per instance: `air_field_weight`, `air_field_steps`, `air_field_cells`, `air_field_solid`, `air_divergence_rms`,
`air_divergence_max`, `air_divergence_before_rms`, `air_divergence_final_rms`, `air_energy`, `air_speed_max`, `air_wake_cells`,
`air_wake_speed`, `air_field_points`, `air_relative_max`; `air_field_instances`. `hair.dump` takes `sim_grid`, `grid_state`.
`HAIR_STRESS_AIR_DUMP=1` and `hairM2\air_slice.py` draw slices.

- **Result**: every head motion settles sooner than shielded air and than the rate (`wstraight` 0.95-1.07 s vs shielding's 1.92-2.03 and the rate's 1.10-1.40; suite 0.45-0.73 s). Entrained air supplies the collective damping shielding lacked (air takes 4-6x the shielding's momentum). Exposed-curl gust strain: `wcurly` 101.9% to 1.26%; suite curly 59.8% to 4.30% on one guide (rate 0.32%). Resolution and rate: 64 cells damp less and cost 3-6x (3 ms); stepping every other frame keeps motion within 4% at half the cost. Cost at 32 cells: `Hair::Grid` +0.12-0.70 ms over the shielding march; crowd two near fields 0.33-0.98 ms; 47 dispatches over 32,768 cells. Memory: pooled 722 MB; `HairInstanceGPU` 240 B, `HairGridStateGPU` 64 B, `Hair.SimGrid` 20 to 56 MB.

#### Anisotropic porous coupling (M3)

On within the local field (`air_porous` true, `air_sponge` 20); the field itself is opt-in, and the default drag is still
`rate`. Hair in a cell becomes a porous medium of oriented fibres. The grid holds the orientation tensor `Q`; the field's
exchange uses the resistance tensor `D = k_perp (I - Q) + k_par Q` with coefficients from fibre volume fraction, viscosity and
relative speed; guides that read the field take the same law per fibre.

- **Orientation tensor** (`HairGridSplatCS`, channels `HAIR_GRID_ORIENTATION` 5-10): splat `V t t^T` beside mass for instances with a field and porous coupling (six more atomics a corner). A guide is a smoothed centre line, not its fibres: each guide row carries its fibres' alignment `a` (mean `cos^2` between the bound strands and their interpolated guide direction, `GuideFibreAlignments` in `GroomBuilder.h`, stored in `Hair.GuideRodRest`'s unused `mass`), splatting `a t t^T + (1 - a)/2 (I - t t^T)` (`HairAirFibreTensor`).
- **Correlation** (Stylianopoulos et al. 2008 with Drummond-Tahir and Sangani-Acrivos array coefficients): along `F/(mu U) = 4 pi / (-ln phi - 1.476 + 2 phi - 0.5 phi^2)`, across `8 pi / (-ln phi - 1.476 + 2 phi - 1.774 phi^2 + 4.078 phi^3)`. A fibre's linear drag is the larger of these and M0's; Forchheimer form drag added across; `phi -> 0` is M0's law exactly. `phi` from the grid's fibre volume, clamped to 0.3 (`HairDragRateAcrossIn`, `HairDragRateAlongIn` in `HairDragShared.h`).
- **Tensor exchange** (`HairAirExchangeCS`, `HairAirExchangeTensor`): per face, hair is the two cells' aggregate (`Q` over trace). With `A = dt D`, `r = m_h / m_f`: `J / m_f = S w`, `S = r A (I + (1 + r) A)^-1`, hair share `H = S / r` (3x3 adjugate inverse, symmetric). Momentum conserving to 1e-5. Rates are taken at the relative velocity the hair will see (`HAIR_AIR_EXCHANGE_PASSES` 3 fixed-point passes); taking them before the exchange over-estimated the rate up to 5x.
- **Sponge on inflow** (`HairAirSpongeFactor`, `air_sponge` 20 /s): a through-flow with `phi = 0` on every side never decays. In the three solved layers next to the far field, where air flows in, the disturbance decays at `air_sponge ((4 - layer)/3)^2`. Outflow (wake) is left alone.

| `hair.medium` field | Default | Meaning |
|---|---|---|
| `air_porous` | true | Orientation splat, tensor exchange, array drag on guides. |
| `air_sponge` | 20 | 1/s at the outermost solved layer (0: none). |

Metric `air_taken_steps_newtons`; `hair_stress.cs` reports `air.taken_steps_newtons_mean`, `air.lost_field_newtons_mean` and
`end_states.moved_guides`.

- **Result**: `Q` is LOD-invariant (within 3% between 4,096 and 1,024 guides at 6 cm); with the alignment curly hair's `Q` is within 11% of its strands' (0.60 to 0.36 vs 0.39 `tr(Q^2)`); wavy is over-corrected (0.49 vs 0.59). The field's floating guides and rest windows are gone (`wavy` rest 4.6-5.3 to 0.1 mm/s). Settling 0.35-1.20 s on the suite vs the rate's 0.57-1.93. Hair blows 2-31% further than the isotropic field, 8-28% on Yuksel grooms and 70-200% on the suite's procedural grooms versus the rate. Momentum balance in wind 0.73-1.28 (0.55-0.69 with rates before the exchange). Cost: `Hair::Grid` +0.06-0.22 ms per near character, `Hair::Simulate` unchanged, crowd unchanged; `Hair.SimScratch` 36 MB (48 MB since S10a's stride 12).
- The strong-load stretch on exposed curls blocks physical air as the default; see [Exposed curl loads](#current-experiments).

## Tools and validation

### `HairGroomCheck`

`Plugins/Hair/tools/HairGroomCheck.cpp`, target `HairGroomCheck` (links `HairCore` only). Builds a groom exactly as `hair.load` does (production readers for `.hair`, Alembic, `.groom`; or `hair_stress.cs`'s `straight`, `wavy`, `curly`, `combed`, `shoulder`, `wstraight`, `wcurly` with the fit and head), `BuildGroom` with the builder settings given, then the runtime's default rest state. Each guide goes on the stress head at its home pose (head, neck; `--body 1` adds shoulders and torso) through the CPU rod substep (`HairRodCpu.h`, the shader's text) on all cores, with the shader's substep count: released at rest (`--rest`, 2 s), shaken as `shake_hard` (`--shake 40,3,2.25`), at rest again (`--after`). A sample of render strands (`--samples`, 512) is simulated as if each were a guide and compared each motion frame with what the evaluate pass gives it from its guides (`HairSkinToGuideFrames`): the interpolation error.

```
HairGroomCheck --groom wcurly --hair-dir <folder with wCurly.hair> --out check --tag wc
HairGroomCheck --groom wcurly --hair-dir ... --auto 1 --max-error-mm 10 --out auto --tag wcurly
```

Per guide: geometry (length, shortest/median/longest segment, segments under 0.5 mm, hairpins = joints turning over 120 degrees, free points starting inside a collider and how deep, point 1's gap); rest state (force/torque residual, largest rest move, bounds active, stiffening factors); run (fastest point at rest and when/where, strain, drift from the groomed shape, the same under the shake and after, guard resets, substeps, cost units); for guides over `--burst` (0.1 m/s) a re-release without colliders / at 16 substeps / both giving `cause` = contact, step, contact_or_step or rest_state; the interpolation error of the strands it drives. Per region (crown, front/back/left/right, upper/lower) and per groom: the same summarized plus a cost estimate.

Outputs in `--out`: `<tag>.json`, `<tag>_guides.csv` (one row a guide, `rank` first; what `hair.debug` loads), `<tag>_guides.ply` (guides as polylines coloured by `--ply-metric`, red at the 95th percentile). Diagnostics: `--trace <rank>` (a line a frame), `--trace-frames a,b` (every phase of every substep), `--scan 4,8,16` (each guide's fewest stable substeps), `--limit`, `--inverse-colliders 1`. Builder options: `--max-guides`, `--max-vertex-level`, `--guide-segments-per-turn`, `--guide-min-segments`, `--guide-smoothing`, `--guide-select-shape`, `--guide-bind-shape`. A full `wcurly` check (4,096 guides of 65 points, 512 samples, 8 s) takes about 60 s on 24 threads; resampled 15 s. A tool run is the quickest first test for any groom.

### Guide view

`hair.debug {view: "guides", metric, scale}`: the select pass keeps each cluster's guide strands only (the lowest ranks; `HairFrameGPU::guideView`), at any LOD; the overlay runs blue at 0 through green and yellow to red at `scale` (white above twice it). Live metrics (`Hair.GuideDebug`, written at frame end while on): `speed`, `strain`, `contact`, `substeps`. From a file: `hair.debug {view: "guides", metric_file: "<tag>_guides.csv", column: "rest_speed_max", asset: 0, scale: 0.5}` (`Hair.GuideMetric`, `metric: "file"`). Strands are drawn at real width; `hair.lod {coverage: "off"}` makes thin guides visible. `hair_stress.cs`: `HAIR_STRESS_GUIDE_VIEW=speed`, `HAIR_STRESS_GUIDE_FILE=<csv>|<column>|<scale>`.

### Guide geometry and shape binding

`GroomBuildSettings`, `hair.load` fields, `HAIR_STRESS_BUILD`:

- **`guide_segments_per_turn`** (6) with `guide_min_segments` (8), at most 64 (`HAIR_MAX_GUIDE_SEGMENTS`): every guide is its source strand smoothed (`guide_smoothing`, 4 Laplacian passes, root/first point/tip held) and resampled at equal arc length to this many segments a curl turn (`ResampleGuide` in `GroomBuilder.cpp`). `wcurly` guides go from 65 points of 3.6 mm (shortest chord 0.34 mm, 300 guides with hairpins) to 9-20 points (median 12) of 21 mm (24 guides with hairpins). 0 = guides are the strand bit for bit. Resampling is also the cost change (3-7x cheaper on curls and waves).
- **`guide_bind_shape`** (1; `guideBindShapeWeight`): a render strand binds to the three guides nearest in (root, weight x shape: its points at 1/4, 1/2, 3/4 and tip less the root), among the guides within 3x its third-nearest root's distance, inverse-distance weights. Keeps a strand to its own clump and curl phase. Cuts every groom's 95th-percentile interpolation error 40-70% for no run-time cost.
- **`guide_select_shape`** (off): farthest-point guide selection in the same space. Better only with binding (3.5 vs 3.7 mm) but adds contact bursts (4 -> 17); an option only.
- `wcurly` on the CPU, alone each: as is 266,240 points, 420 guides burst at rest, interpolation 6.7 / 13.4 mm (median / p95); resampled 8 a turn 72,886 points, 4 burst, 4.8 / 10.1; plus binding 3.7 / 7.8.
- **Auto-tune** (`--auto 1 --max-error-mm 10 [--budget-ms 0]`): candidates = groom at strand resolution, same with binding by shape, resampled at 6, 8, 12 segments a turn (min 8 or 16) all bound by shape, then the cheapest within the error with half and a quarter of the guides. Trials use a short protocol. A candidate is stable when no guide is reset and no more guides burst or linger than at the groom's own resolution. Of stable candidates within error and budget the least-error one is run in full. Writes `<tag>_autotune.json` and `<tag>_auto*`; 2-6 min a groom on 24 threads. Results: `wcurly` 6 a turn min 8 -> 51,814 guide points, 14.27 -> 1.94 ms rest; `wstraight` 2,048 guides, 0.74 ms; wavy 12 a turn -> 1.65 ms; `combed` / `shoulder` chose binding only (resampling adds contact bursts). GPU confirmation of tuned vs defaults (28 case runs): lingering 6 -> 1; `wcurly` strain max 518% -> 1.5%; `wcurly` 2 s after start 0.19 -> 0.0006 m/s.
- **Cost model**: a guide costs `points x substeps x a` ns plus `b` ns each times the share of substeps in which some guide of its 32-guide wave solves again; fitted at rest `a` 8.8 ns, `b` 7.3 ns (`kCostA`, `kCostB`; `HAIR_CHECK_NS_A`/`_B` override). Predicted vs measured rest ms: straight 1.43/1.82, wavy 5.22/4.94, curly 9.61/9.68, `wcurly` 14.26/14.27; within 7-23% at tuned settings. Short guides are underestimated (no per-guide term); the shake estimate is a lower bound (`wcurly` 15.3 predicted vs 30.5 ms).

### Traces and the CPU replay

- `hair.trace {mode: "guide", instance, rank}` / `{mode: "auto", speed}` (first guide whose fastest point ends a frame faster than `speed`) / `{mode: "strain", speed}` (first guide whose largest strain ends a frame above) / `{mode: "off"}` (dump before it: off empties the header). Writes `Hair.SimTrace` (16 MB; 3,970 substeps of a 33-point guide); dump with `hair.dump {buffer: "sim_trace", rows}`. A trace carries its own meta (`HAIR_SIM_TRACE_META`, 224 rows after the header: material, settings, gravity, substep, root orientation, colliders, per point rest, `HairGuideRodRest` row and rigid position; header word 7 = header row count, its high 16 bits the rows a point since S10a: 14, before 12) plus per-pass positions, normal reaction, a contact row, and (S10a) row 12 the air the integration took with the drag rate across, row 13 the drag's change of velocity with the relative air speed. A part the guarded substep takes back is overwritten by the next. `cap_trace.py` (S10a tools) tabulates air speed, drag acceleration, impulse and strain per frame.
- `hair_stress.cs`: `HAIR_STRESS_TRACE=<m/s>` arms it after settling; `HAIR_STRESS_TRACE_STRAIN=<strain>` as each case's motion starts; `HAIR_STRESS_TRACE_SHOULDER=walk`; `HAIR_STRESS_TRACE_GUIDE=<rank>` that guide from each motion's start (the same gust phase in every run; `_guide_` files). Writes `<out>_trace_<groom>_<case>.bin`; with `HAIR_STRESS_REPEAT` each repeat's rest window too (`_rep<n>.bin`, S10f).
- **Replay**: `HAIR_ROD_REPLAY=<trace>` with `HAIR_ROD_PHYSICS_ONLY=1` starts the CPU rod substep from the traced state; follows the GPU to 1e-7 m after one substep and 1e-6 to 1.8e-4 m after 64, then runs 4 s. A meta trace needs no groom, in world coordinates, with the trace's own substep (row 0's `w`); older traces are rebuilt from the groom (`HAIR_ROD_REPLAY_GROOM` procedural or `wstraight` / `wcurly`, `HAIR_ROD_REPLAY_HAIR_DIR`, `_YAW`, `_PULL`, `_FROM`). Use meta traces: the stock replay of older traces put the head at the wrong place, assumed 1/240 s and miscounted samples at other substep counts. `HAIR_ROD_REPLAY_GUARD=1` (S10f) replays a guarded trace frame by frame (still root and capsules; not mesh fields, which the CPU lacks): each frame from the state the frame before ended in, against the GPU's parts (count, lengths in ticks, ended above the tolerance).
- Variant env vars: `HAIR_ROD_REPLAY_STICK`, `_TWIST_SCALE`, `_EXACT`, `_SUBSTEPS`, `_DRAG`, `_SOLVE_TWIST`, `_TWIST_ITERATIONS`, `_TWIST_TOLERANCE`, `_HOLD`, `_VARIANTS`, `_BOUND`, `_CHORD`, `_TURN=<degrees>,<seconds>,<stride>`, `_FRAMES`, `_PHASES=<n>`, `_FROM_REST`, `_SHAKE`, `_FOLD_PARTS`. Test-only: `HAIR_ROD_TEST_PULL`, `HAIR_ROD_TEST_PULL_SOLVE`, `HAIR_ROD_TEST_OLD_STICK`, `HAIR_ROD_REST_WALK`, `HAIR_SIM_TEST_FRICTION_SOLVE`. Test selectors: `HAIR_ROD_PHYSICS_ONLY`, `HAIR_ROD_BODY_ONLY`, `HAIR_ROD_REST_ONLY`, `HAIR_ROD_S4C_ONLY`, `HAIR_ROD_S4D_ONLY`, `HAIR_ROD_S4E_ONLY`, `HAIR_COS_ONLY`, `HAIR_COS_SUITE`. `HairCoreTests` runs them all (`ctest -R HairCore -j16`, one process per group).

### Self-check

`hair.selfcheck` (off by default): every fourth frame it lists a few roots per instance (`Hair.RootCheckList`, up to 4,096), the root-check pass writes their frames into `Hair.RootCheck` with the shared function, and the CPU compares with its own arithmetic (root bindings, per-object row of the bound version, skin matrices current and previous). Logs `Hair self-check: frame ...`, reports worst position/direction difference, root motion between frames, and instances it could not compare.

### Scenarios

C# scenarios in [`Scripting/Scenarios/hair/`](../Scripting/Scenarios/hair) (in their own folder because scripting tests run every scenario beside the examples on a fake host that has no hair commands): `hair_single.cs` (attachment end to end; self-check within 0.1 mm), `hair_lod_sweep.cs` (24,000-strand groom dolly 2-80 m; strand count monotonic, no capped segments or overflow, culled vs direct rasterizers agree to 0.5% on the layered path; `HAIR_SWEEP_SIMULATE=1` runs it simulated), `hair_sim.cs` (simulation, collision, interpolation, reset, wind; `HAIR_SIM_WSTRAIGHT` names `wStraight.hair`), `hair_sim_lod.cs` (simulation LOD, blends, budget, fidelity; needs the fixed 1/60 s frame; writes ~60 captures of 16 MB and up to 400 MB of dumps), `hair_crowd.cs` (N x N heads, `HAIR_CROWD_N` 10, `HAIR_CROWD_SPACING`, `HAIR_CROWD_SIMULATE=0`), `hair_stress.cs` (stress cases, [below](#the-stress-suite); many `HAIR_STRESS_*` environment variables; quality not checked, writes files), `hair_tiers.cs`, `hair_ties.cs`, `hair_wind_share.cs`, `hair_physics.cs`, and the interactive `hair_demo.cs` ([below](#interactive-demo)). Environment: `HAIR_PATH=layered` runs any scenario on the layered path; `HAIR_COVERAGE=off` runs with the opaque rasterizer (with coverage on, pixel-counter comparisons use 2% tolerances); captures go to `HAIR_CAPTURE_DIR` or `hair_captures` in the system temp directory.

```powershell
BasicRenderer.exe --script scenarios\hair\hair_sim.cs --script-exit --script-fixed-dt 0.0166667
```

### Interactive demo

`Scripting/Scenarios/hair/hair_demo.cs` is an interactive scene for trying the hair by hand. It draws its own menu with
the scripting system's menus ([scripting.md](scripting.md#menus)) and runs until stopped (F5 reloads it after an edit; Esc
quits the demo):

```powershell
$env:SARP_RT_PATH_TRACING = "0"                       # raster: hair does not draw in the path tracer
$env:HAIR_DEMO_HAIR_DIR = "<folder with wStraight.hair and wCurly.hair>"   # optional (or type it in the menu)
BasicRenderer.exe --script scenarios\hair\hair_demo.cs
```

It starts with a straight groom on a sphere head. The "Hair demo" window (right side) has:

- **Grooms**: groom (`straight`, `wavy`, `curly`, `combed`, `shoulder` as in the stress suite; `wstraight`, `wcurly` from
  the hair folder), head (`sphere head`: the stress suite's 9 cm head with its neck capsule; `bust`: `bust.glb`, the groom
  fitted to its scalp, capsules inside it), position, strand count and width scale of new procedural grooms, **Place**.
  Each placed groom has a row: select it to edit its head's position, yaw and pitch, or **Remove** it. The runtime only
  drops every groom at once (`hair.clear`), so removing one, and **Rebuild all**, rebuild the others.
- **Motion**: the stress suite's profiles (shake, shake hard, turn 180, sharp left/right, look, walk, nudge, bob, drop),
  relative to where the head is, on the selected head or all heads, once or looped; **Stop**, **Home** (yaw and pitch 0),
  **Reset simulation** (`hair.sim {reset}`). Wind presets (still, steady 6 m/s, gusting 12 m/s, and timed puff, gust and
  gale) and sliders for speed, direction, gust share and rate.
- **Collider props**: spheres and capsules (drawn as a chain of balls; at most three: a bust takes four of a groom's eight
  collider slots) and one **mesh cube** (`cube.glb` with a collision proxy) that becomes every groom's mesh collider
  (`hair.mesh_collider`). The first sphere or capsule added (or the one picked with **Per substep**) is a `body` collider
  following its entity (`hair.colliders {body_entity}`), so its motion is seen per substep; the others are rewritten into
  each head's mesh space whenever they or the head move (seen per frame). Switching the body prop once hung the GPU (fixed
  in S10e: [S10e results](#s10e-results)).
- **Simulation**: simulate, shape pull (`rod_shape_compliance`; off = 0), physical air (`hair.medium {drag}`), guide
  contacts, `rod_guarded`, collective grid, static friction (`rod_stick`), substeps, and the guide debug view (speed,
  strain, contact).
- **Metrics**: GPU time of the `Hair::` passes and of `Hair::Simulate` (the demo's `passes.timing` command: the render
  graph's moving averages, as the Pass Timings window shows), plots of that time and of the fastest guide, and per groom
  the fastest and mean guide speed, strain p95, stretch, guides asleep, tier and coverage. A groom whose fastest guide is
  above 5 cm/s 3 s after the last motion, drag or wind is marked LINGERING (a prop left inside the hair also trips it).

Mouse and keys (the fly camera keeps the left button and WASD):

| Input | Does |
|---|---|
| right-click | selects the head or prop under the cursor (heads are picked by a 12 cm ball) |
| right-drag | moves it in the plane through the grab point facing the camera; the wheel while dragging moves that plane nearer or farther |
| ctrl + right-drag | turns it (yaw with x, pitch with y); not shift, which moves the fly camera down |
| arrows, PgUp / PgDn | move the selection across and along the view, and up and down, at 0.5 m/s |
| Q / E | yaw the selection at 90 degrees/s |
| 1 to 9, 0 | run motion profile 1-9 on the selection; 0 stops every motion |

`HAIR_DEMO_TOUR=<folder>` runs a scripted pass through every feature beside the menu (three heads including a bust and a
file groom, shake and a sharp turn on all heads, a head moved by hand, a sphere, a capsule and the cube swept through the
hair, the body prop switched to the capsule as it is dropped onto the bust's scalp while every head shakes hard (checks:
every groom finite, worst `Hair::Simulate` under 100 ms and frame under 0.5 s), a gust, the pull off with physical air and
the speed view, a removal), with `hair.capture` images (which include the menus) in that folder and metrics in the log;
`HAIR_DEMO_TOUR_EXIT=1` ends the scenario after it, `HAIR_DEMO_DIAG=1` logs each groom's guard and substep metrics there.

## Testing methodology and traps

### Timing and profiling

- **Valid timing**: display awake at 60 Hz and the session unlocked (display sleep caps the demo near 45 Hz and unattended runs hit the runner's 900 s limit; keep it awake); present uncapped with `allowTearing` (vsync is the default); camera held still or at a steady turn rate. The profiler's frames use a time step of 0: the simulation steps by `frame_seconds` (1/60, four substeps) and only head sway (2 cm each side every two seconds) moves.
- **Profiler**: `profile.run` over each hair pass's render-graph GPU timestamp, one sample a frame, 52 to 60 samples, stop at a 95% confidence half-width of 3% of the mean. In scripted runs `stable_frames` reads 1 (a scene task is always in flight). Profile a reference pass beside it (`DeferredShadingPass` was 5.74 to 5.84 ms in every near-camera crowd run) to confirm the GPU was not throttled.
- **Jitter trap (large)**: a profile run turns the camera's sub-pixel jitter off for the rest of the session (`Renderer::SetDeterministicSamplingMode`) while `enableJitter` still reads true. Harmless to the direct rasterizer and to passes with no frame dependence, but the culled rasterizer's tile guess is the union of seen depths over the jitter cycle (8 phases at 2560x1600), so with jitter on it does twice the work. For in-use numbers turn the setting off and on again just after the profile run starts. Report both.
- **Single readings drift**: the composite read 0.39 or 0.85 ms between rows of one session with the same hair on screen (unexplained); one `wStraight` frame read 21.6 ms. Rerun an outlier before believing it.
- **Counters**: `hair.stats` readbacks over 32 consecutive frames (jitter and random pattern change every frame). Under coverage `pixels_resolved` is expected visible area and `coverage_sum` the true projected area. Layered `segments_drawn` and `pixels_written` depend on thread order (2.0 to 2.9 million in consecutive frames): compare blended pixels instead.
- **Overlapping instances**: three demo instances at once run out of VRAM (4.1 GB each on a 12 GB card). At most two for correctness runs, cost and wall-clock-sensitive runs solo; discard overlapping results.

### Image checks, fixtures and scenario runs

- **Image comparisons**: mean absolute difference of 8-bit luma of presented frames after the upscaler, over a square around the groom (floor and sky included, so hair-only differences are larger); always take "same image twice" as the noise floor. Metrics: temporal noise (per-pixel std of luma over 8 captures 3 frames apart), fine contrast (std of a Laplacian, still and with the head swaying), a camera slide (0.6 m a second past the groom then a stop; two frames after the stop against converged), and the dolly (a capture every second step, four frames after the camera moves, pairs over 1.25x the median of six neighbours; bounds whole-image flicker, not a strand). Leave the demo menu panels out of near-view squares (their numbers change every frame). Captures: wait four to eight frames after a camera move; hold the head and simulation still while a simulated groom is written out.
- **Lighting for shading captures**: the demo's sun (`light1`, intensity 10, 29 degrees up) is the only light a scenario cannot turn off, and exposure is fixed for it: a stronger light blows the white floor out and black hair reads mid grey. Move the camera round the head and keep a white floor in every capture.
- **Fixtures**: `hair_crowd.cs`'s crowd (100 grooms of four assets, 1,004,000 strands, 1,024 guides each; cameras: near 2 m in front looking down the grid, far 52 m, facing away behind the last row; fly-through stops z = 2.0 to -25.5; the middle z = -11.25 for turning); `hair_lod_sweep.cs`'s groom and dolly path; Cem Yuksel's `wStraight` and `wCurly` on an 18 cm head; the distance series' procedural groom (30,000 strands of 88 to 44 um, 4,096 guides, 11 cm head); the fine dense groom (120,000 strands of 88 to 66 um) for real-hair width. Give the crowd strands four times wider so it reads as hair with coverage on.
- **Scenario runs**: `hair_single.cs`, `hair_lod_sweep.cs` (rigid and simulated), `hair_sim.cs`, `hair_sim_lod.cs`, `hair_crowd.cs` (simulated and not): seven runs, all must pass on the surface path, with `HAIR_COVERAGE=off`, and with `HAIR_PATH=layered`. `auto` picks the direct rasterizer for every scenario groom, so `ORGHAIR_RASTER=culled` forces the culled one for a run; then five `hair_lod_sweep.cs` checks and one `hair_sim.cs` check fail by design (culling changes strand counts).
- **Invariant counters** that must be 0 every frame: `stale_guides_drawn`, `stale_guides`, `unseen_strands_drawn`, `shadow_stale_guides_drawn`, `overflow_clusters`, `raster_items_overflow`, `volume_outside`, `shadow_overflow_clusters`. There is no counter for hair that should have been drawn and was not; the reveal check (culled against reference, hair alpha summed over 320 frames under cuts, orbits, turns, pans, simulated swing) is the measure, and the two runs' poses differ, so run the reference against itself too.
- **Debug layer**: a control-pipe session with the D3D12 debug layer driving every control and debug view; its messages are the same fourteen ids as a session with no hair (575, 579, 989, 1477, 1508, 1047, 580, 576, 572, 274, 1281, 577, 570, 32); none may name a hair resource. Error 1047 (packed buffers) stops a scenario that moves the camera within a few frames: change the field of view with `camera.set` instead. The drive has not been run since the guide-view and rest-point buffers (`Hair.GuideRestPoints`, `Hair.GuideDebug`, `Hair.GuideMetric`) and the select pass's `Hair.Strands` binding were added: do it before shipping.

### The stress suite

`hair_stress.cs`. Head: demo sphere at radius 9 cm plus a neck capsule (radius 5 cm, 8-29 cm below the head's centre). Three radial grooms of 20,000 strands (25 cm), 4,096 guides: `straight`, `wavy` (6 mm amplitude, 5 waves), `curly` (5 mm radius, 8 turns, 65 points). Acceptance grooms (run only when named): `combed` (lies on the head, 15 degree exit), `shoulder` (40 cm, 20 degrees; laid over the body via `ProceduralGroomSettings::obstacles`), `wstraight` and `wcurly` (Cem Yuksel's models from `HAIR_STRESS_HAIR_DIR`). `HAIR_STRESS_GROOMS` selects, `HAIR_STRESS_BODY=1` adds the body (`body_entity`). All guides simulated (`lod_force_level` 8), `follow_publication` on, runs reset-settle-motion-settle. Motions are frame-keyed at 1/60 s:

| case | motion |
|---|---|
| `shake_mid` / `shake_hard` | yaw +-20 deg at 2 Hz / +-40 deg at 3 Hz, 2.25 cycles, stopping at the end of a swing |
| `wind_steady` / `wind_gust` | 6 m/s / 12 m/s +-60% at 1 Hz, 4 s, then still air (drag toward air velocity, not relative-wind force) |
| `drop` | 0.30 s free fall, stopped at 6 g in 0.05 s |
| `turn` | 180 degrees in 0.4 s, cosine profile |
| named only | `walk`, `look`, `sharp_left/right` (90 deg in 0.15 s), `body_turn`, `shrug`, `puff` (3 m/s for 0.1 s), `nudge` (6 deg yaw in 0.2 s), `bob` (1 cm in 0.15 s), `rest` (S19c: nothing moves; the released groom must sleep on its colliders, `rest_sleeping_share` >= 99%; run it on `combed`, `shoulder`); S10a's mechanical tests `gale` (uniform 19 m/s for 12 frames; run with `HAIR_STRESS_MEDIUM` physical air) and `g1000` (prescribed 1,000 g along +z for 12 frames through gravity; run with the pull, drag and sag-free rest off), each reporting `straightness_before`/`_loaded` (chord over arc from point 1) and `arc_ratio_loaded_max` |

Environment: `HAIR_STRESS_FRAME_RATE` (rendered frames a simulated second, 60; 120 or 144 leaves frames with no step between those with one, which 60 never does), `HAIR_STRESS_START` (two seconds from the groomed shape only), `HAIR_STRESS_SETTLE_LIMIT`, `HAIR_STRESS_SETTLE=mean`, `HAIR_STRESS_PHYSICAL`, `HAIR_STRESS_STIFFEN`, `HAIR_STRESS_EXIT`, `HAIR_STRESS_INVERSE`, `HAIR_STRESS_STABILITY`, `HAIR_STRESS_BUILD`, `HAIR_STRESS_DRAPE=1`, `HAIR_STRESS_LIFT=1` (S10d: body grooms' `drape_lift`, the share of shoulder points more than 1 cm off the shoulder in dumps at the motion's end and 0.1/0.25/0.5 s after), `HAIR_STRESS_LEAN=1`, `HAIR_STRESS_HEAD_FIT=s4a`, `HAIR_STRESS_EYE_DISTANCE`, `HAIR_STRESS_WIDTH_SCALE`, `HAIR_SOLVER`.

| Metric | Definition |
|---|---|
| settle time | from motion end to the first 30 steps with guides' mean point speed under 3 mm/s; then wait for 120 steps with no point over 50 mm/s (`settled_fastest`); the rest window is measured after that |
| **lingering** | a case run whose fastest guide point in the rest window is over 50 mm/s |
| stretch / strain | `abs(L / L0 - 1)` over simulated segments; `strain_max`, `strain_p95_peak`, `strain_p99_peak` (bin edges a factor sqrt 2 apart; under `rod` p95 floors at 5.7e-6, so the tail is the max), `compression_max` |
| **substep-peak strain** | `substep_strain_max`: largest strain at the end of every substep, after the last projection. Frame-end strain misses blow-ups the stretch passes recover within the frame, so use this one |
| style loss / change | mean guide distance from the groomed shape once settled / per guide point, how far its offset from the rigid pose moved across a case (head's turn removed) |
| **release drift** | median / p95 / max distance of guide points from the groomed shape once settled after a reset (`release_drift`, `drift_after`); the static-support measure |
| deviation / mean speed | peak over frames of mean distance from the rigid pose / of the guides' mean point speed |
| **end states** | every guide that moved (offset from the rigid pose changed by over 5 mm) classified: resting on a surface (a free point within 1 mm of collider + margin), hanging (no point higher than root + 5 mm), floating (held up by stiffness alone), penetrating (a free point over 1 mm inside) |
| strand clearance / penetration | of drawn strands: `strand_collider_distance`, `strand_inside_vertices`, `penetration_depth_max_m`, `penetration_share_of_case`, `inside_strand_fraction_*`. Interpolated strands are not collided, so this is what shows |
| kept on shoulders | points of the whole groom on the shoulders within 1 cm of where they lay |
| cost | `Hair::Simulate`, `Hair::GuideLevels`, `Hair::Evaluate` GPU time under the statistical profiler, display awake, `allowTearing` on |

**The pull-off gate.** With the shape pull off, hair that comes to rest somewhere new is intended, so the distance-from-groom
checks of the pull-on world do not apply. Pull-off runs are judged on: (1) settling: the fastest guide point under 50 mm/s in
the rest window after each case; (2) no energy gain on fixed, undriven guides (`HairRodRestTests.cpp` energy fixture: kinetic
+ gravitational + elastic never above its start); (3) a supported final state: moved guides classified by end state, counts
reported; (4) slip consistent with friction: slope onset at `atan(mu_s)` = 21.80 degrees (`HairRodContactTests.cpp`), GPU walk
slip against the fine-resolution CPU drape; (5) release drift after load; (6) sharp turns take drapes off when hard enough.
Walk retention and perturbation displacement are reported with end-state classes, not pass/fail; `hair_stress.cs`'s walk/shrug
drape checks are log lines when the pull is off (`ORGHAIR_ROD_SHAPE_COMPLIANCE` 0) and checks with it on.

### Reproducibility

- On a moving entity about a third of frames bind the previous per-object version again (repeat) or skip one, differently every run. `follow_publication` simulates no time for a repeat and two frames' time for a skip; the run-to-run spread of peaks does not shrink with it.
- **Reproducible**: everything in the wind cases (head still: identical every run), settle times (+-0.1 s), style loss (+-0.01 mm), style change, mean speed / deviation peaks (+-5-10%), jitter at rest.
- **Not reproducible**: single-segment peaks (stretch max +-10-60% in moving cases), peak count of drawn vertices inside a collider (+-10-45%), and anything head-driven near the 50 mm/s threshold (`curly` `shake_hard` at 61-64 mm/s; the shoulder groom's `shake_hard`). Compare over several runs, only for differences beyond the spread. Lingering rates are small-sample (the straight `shake_hard` rate measured 3/14, 1/14, 0/14, 1/42, 1/30 across versions): use 14-30 runs of that case.

### Traps

- **Stale shader staging.** The runtime's `HairShaders/` copy is refreshed only when a shader source changes. An experimental shader that halved the pull stayed staged and made every "0.005" run an effective 0.0025. A run that straddles a shader re-stage is invalid. Check what is staged.
- **Shader includes.** A shared header included straight from `hairSimulate.hlsl` cannot find its own includes at run time though `check_shaders.sh` (with `-I .`) compiles it; include shared headers through a file in `HairShaders/` (after `hairRod.hlsli`).
- **Rounding-sensitive CPU drape checks.** Rewriting the stretch solve's update as `x + (a - b)` instead of `x + a - b` flipped a quarter-turn outcome; the weighted stretch variant keeps the old arithmetic where the weight is 1, and options are kept bit-identical to defaults. Mirrored drapes give exactly mirrored results.
- **Publication noise.** Do not read a head-driven near-threshold difference as an effect; check that the new code actually acted on that case.
- **Start-of-run contact settling.** The fastest point at step 2-3 of every start on `combed` / `shoulder` / `wcurly` is hair laid at the head's surface less the margin settling (sphere head vs real scalp); it is not the solver.
- **Sphere head fit.** `ModelFit` fits a sphere to Yuksel roots; roots lie 75-90 mm from its centre. The refit (largest sphere every point 1 is outside of, less 0.1 mm: `wcurly` 75.77 mm, `wstraight` 76.55 mm) is the default; it costs 70-85% of the free points the head carries within 2 mm (`HAIR_STRESS_HEAD_FIT=s4a` for the old one). A point-1 inside the collider forces stretch (a chord 8 mm inside needs 151% strain on a 3.17 mm edge).
- **`hair_sim.cs`, `hair_sim_lod.cs`.** `hair_sim_lod`'s "dollying away, the level never rises" is a known ~1-in-10 flake; rerun before calling it a regression. Since the rest state is an equilibrium, mean speed is under the settle threshold from frame 1 while a few guides still swing: use the fastest point.
- **Struct-typed carries (S13b).** DXC can make a copy of a struct local an alias of its source: a sweep that copies the struct it read a
  step ahead and then reads the next point into it gets the next point's value in the copy. It depends on the rest of the kernel (any
  unrelated change can expose it) and shows as guides that never come to rest. Carry what a sweep reads ahead in plain vectors
  (`HairRodRestA`/`B`/`Of` in `hairRod.hlsli`); check a suspect build's DXIL (`-Zi`) for the loop's phi of the carried value.
- **Block LDL^T in float (S17d2).** The fast solver's banded bend solve, factored as `D_i = A_ii - L D L^T` terms with a 3x3 inverse
  that assumed `D` symmetric, matched the rod to 32 segments and blew up past ~48 (10 cm fibre; in double it matched to 64): the rounding's
  asymmetry was fed back row to row. The Cholesky form (`S = A_ii - C C^T`, exactly symmetric in floating point; the rod's
  `HairFactorRow4`) is stable. Comparing factors with a double reference misleads (they diverge either way past ~40 rows): run the solve.
- **`[unroll(N)]` caps a loop (S14b).** DXC compiles `[unroll(2)] for (v = 0; v <= n; ++v)` as two iterations, whatever `n`: a "15x faster"
  evaluate loop wrote two vertices a strand. Unroll by hand (or `[unroll]` on a constant trip count).
- **The driver specializes on root constants (S15b).** A probe or variant gated on a root constant is compiled for that value: a body behind
  a constant 0 is allocated 16 registers. Gate measurement code on a value read from memory.
- **`globallycoherent` and functions (S15b).** DXC drops `globallycoherent` from a resource a function returns (`ResourceProperties`
  without bit 14 in the DXIL); keep coherent handles in statics or locals. Check a work graph library's handles in its DXIL.
- **Group memory sets the register budget (S16a).** A probe that drops or adds group memory measures another budget (4 KiB of unused group
  memory took a kernel from 160 to 248 registers): compare allocations at the same group memory ([Registers and occupancy (S16a)](#the-team-kernel-s12d)).
- **Struct operators (S16a).** `operator[]` on an HLSL struct compiles with `dxc.exe` but fails in the renderer's shader build ("does not
  provide a subscript operator"); use function-like macros.
- **One body, several kernels (S17f).** `HairSimulateCS`, `HairSimulateRodCS` and `HairSimulateCosseratCS` compile one function with the solver
  a literal; code for one solver, dead in the others, still reshaped the rod kernel's control flow (S17e's three fast-only locals declared
  before their branches: 41 instructions fewer in `HairSimulateRodCS`; `framed || (fast && x)` in the frame start: 3; S17g: a second write of
  the loop-carried `slide` in a fast-only branch, and moving the rod's slide arithmetic into a function, each permuted its phis; S17i: a new
  `HairRigGuide` field, unused there, permuted the split kernels'). Declare fast-only
  values inside fast-only branches, or behind `HAIR_SIM_FAST_KERNEL` (the fast pipeline's define), and compare the rod kernels' DXIL against
  the last step's: team and split byte for byte, the inline kernel up to value renaming and phi order (`hair_tools\hairS17f\wl.py`).
- **Inverse and stability tests.** Minimizing force residual plus regularizer together overshoots the cone (eliminate the balance); a stability check asking for no bursts rejects everything (compare with the groom's own resolution); a 2 s after-window counts slow decay as lingering.

## Rejected approaches

### Rendering approaches

- **Width compensation with the opaque one-pixel rasterizer**: inert by construction (every strand already under the floor). **Strand count following area (distance squared)**: 3% to 11% of hair pixels lost, 4 to 12 levels change, times barely move. **Halving the vertex level with `detail_scale` in shadows**: 20% less shadow under drooping grooms.
- **`coverage_saturation` in the direct rasterizer**: sparse hair and the crowd 10% to 25% slower; replaced by the hidden-depth test. **Coverage target on the surface path by default**: +5.5 ms for `wStraight` filling the view.
- **Per-guide "in use" marking** (saves 0.08 ms; crowd grooms use 92% to 100% of evaluated guides). **A per-frame root-frame buffer and a root-binding pass**: working a root's frame out where it is read is cheaper. **Evicting the oldest kept shape first**: thrashes in a turn (6.4 against 4.5 ms).
- **Culled first-pass guesses under jitter** (last frame's depths alone, 4-pixel tiles, per-segment stamps over 24 frames, rank prefix, prefix plus last frame): none faster than the tile guess. **Hidden clusters drawn wider to carry coverage**: they poke through, are seen, drawn thin, hidden again.
- **`splat` `nearest` in the volume**: 4x cheaper to fill but marches twice as noisy. **Karis's multiple-scattering term**: unused in favour of dual scattering. **Leaving one texel in sixteen free of hair for hair receivers** in the shadow map: holes in the ground shadow.

### Rod solver

| Approach | Reason |
|---|---|
| `sagfree` solver (dense 3x3 sag-free shift, no stiffness), also with softer bend | held shape at rest but blew up under motion (up to 830% stretch on curls), hair like a helmet, 49 of 54 case runs lingered; rising strands' rest equilibrium unstable. Deleted |
| `fast` (then `current`) as default | curls stretch to 227-433%, 6-29 mm sag, no stiffness of its own; kept as cheap tier |
| bilateral contact lock | held tips on the head against the strand's pull; replaced by unilateral contact |
| friction as a 0.5 mm band (30% of tangential velocity) | moved no position, held nothing on a turning head, the band is an energy source; replaced by Coulomb friction. Static friction after the stretch passes stretched guides 55%: apply it before |
| Gauss-Newton `\|s\| sin(theta)` bend rows; `1 - cos(theta)` and Bergou's `2 tan(theta/2)` energies | pumped energy on coarse radial guides, equal minimum at a reversed segment / degenerate rows or 1.6-8x the arc's energy. The arc energy was chosen |
| exact-curvature Newton steps from the start; trust region 0.2 rad | sent strands 3 cm far to another stationary point / did not converge. Gauss-Newton first, exact below 0.15 rad |
| removing the twist fold guard; holding the fold-aware rows' azimuthal part near a reversal | tore wind-folded strands / did not help curls |
| shape pull confined to the first half or 30% of each guide; pull weakened by point speed | free tips land elsewhere, no return to style / takes the pull from the thrown guides and stretches segments |
| pull 0.0025 / 0.0035 / 0.01 as default; friction band 2 mm; twist 10x stiffer; softer bend 3e-6 | less motion / one curly gust lingers / each worse or mixed on the straight hard shake. 0.005 kept |
| pull off for hair that stands off the head | radial grooms fall over (straight style loss 46 mm); contact and friction hold only hair lying on a surface |
| `rod_stick` with the pull on (without friction through the solve) | held points fight the pull (8 of 12 shoulder cases linger) |
| frames' step with more iterations, carried frames, friction keeping no outward velocity | did not stop the limit cycles |
| held points with no inverse mass in the stretch passes (back substitution without the shared point's weight) | exploded the shoulder groom (11 m/s); only a proper anchored back-substitution works |
| releasing a held point the solve would pull off instead of letting it slide first; taking back a contact let-go | held points hopped by about `g h` (40 mm/s) / no effect |
| `b_t` 1 as default; `b` 1.75-2 for support | floating `wcurly` guides, release drift max 5.7 to 13 mm (S10c; before it the frames step did not converge) / jitter growing with stiffness (73-330 mm/s), less motion |
| local stiffening by the column criterion; stability check's stiffening; inverse with colliders as contacts alone | never binds at default `b` / `combed` lingers on the GPU / nothing measurable (contacts carry 0.04-8% of the weight) |
| lower exit angle (5 degrees) | helps `shoulder`, worsens `combed` |
| `cosserat` as default; over-relaxation of its sweeps | see [The Cosserat solver](#the-cosserat-solver) / negative damping, unstable |
| selective refinement of substeps; refining the next frames from substep-peak strain | lowered strain, not lingering; 180,000 added guide substeps a case / reacts a frame late |
| smoothed (Hermite) body translation; adaptive substeps from bending rate or the shortest segment | changed nothing beyond run spread / the explosion is a small within-frame cycle, not predictive |
| `guide_select_shape` by default; stability tolerances asking for no bursts | adds contact bursts / rejected every candidate |
| 12-16 fixed substeps instead of the bound | GPU `wcurly` still blows up (44-49 m/s), cost doubles |
| `rod_pull_in_solve` (CPU only) | nothing measurable on drapes with the pull 0.005; not ported |

### Subsystems and media

- **Grid**: sorted splat; Taubin smoothing in resampling (more curl turns, worse interpolation); pressure as default (nothing to act on); filling the grid at frame end (rows moved between steps).
- **Variation**: defaulting it on (no visible or physical gain); applying factors after the rest state was solved (3.67 mm of motion in three frames versus 0.28 mm).
- **Ties**: lagged ring; AVBD (the cost is guide-to-guide communication, not stiffness); stretch-pass anchors for tie points (86% strain).
- **Mesh collision**: angle-weighted pseudonormal sign (wrong on unions); colliding segment middles in every collide pass (826 tunnels, strain 27%); compression-only pressure on the bust (nothing to compress).
- **Guided interpolation**: force transfer from guide turns; drift 0 or 10% (0.05 best); gain-2 single solve; interpolating along the chord for the fast base (cuts into the body by the sagitta); segment contact for the ear trap (7 of 8 bust cases no longer settled, one blew up); a sweep at drawn resolution (shape changes with level).
- **Tiers**: far tier on the fast solver by default (kick on leaving); merged dispatch with a branch per group (no faster).
- **Media**: physical drag as default (curly winds); per-fibre Stokes alone (needs both Re ranges); Unity's `rho^(2/3)` optical depth (no derivation); cell value at the centre and mean of corner `T` (RMS keeps quadratic drag's force); storing the whole air velocity (stall); exchange before projection; collocated grid (checkerboard); MacCormack/BFECC, multigrid, lattice Boltzmann (not needed); Smagorinsky viscosity and a sponge on every boundary face (through-flow persisted / raised wake speed); comparing against each strand's own guide tangent for alignment (double counts spread).

## Open issues

### Rendering issues

See [Known limits and artifacts](#known-limits-and-artifacts) for image quality, cost and capacity. Outstanding there: contrast and softness on the layered path, no fine self-shadowing, unvalidated colour, hair-on-head shadow resolution, no spot/point shadows, the culled rasterizer's cost on real-width hair (15 to 17 ms at 0.4 m), vertex-LOD area loss on curls, resolution changes with hair loaded, and the reveal artifact. The shadow pool and the visible-cluster list drop clusters by an atomic race when full (the main pool has a budget since [S17a](#s17a-results)). Shadow-casting extensions (local lights, out-of-view simulated shape) and a path-traced colour reference are unbuilt.

### Rod solver and curls

1. **Curl stretch under load.** Fixed by `rod_guarded` (S10a; the default since S10b): every substep ends within 0.25% under the gust, the gale, 1,000 g and pull-off shaking, at +4-11% `Hair::Simulate` in ordinary motion and +50-56% in strong physical-air gusts on curls. The plain substeps (`rod_guarded` false) reach 20-139% on exposed curls (physical air, pull off) and 0.3-1.7% with the defaults. The shoulder groom's `turn` lingering remains with it; it is not a limit cycle ([S10c results](#s10c-results)).
2. **Wind-fold at 4 substeps.** The arc energy is 2.5x stiffer than the old at 90 degrees on short-compliance segments; the material-length compliance fixed `wcurly`, but curly guides at their own resolution remain step-size limited (16 substeps clean).
3. **`wcurly` at rest.** A few long front/crown guides buckle forward at the start; resampling takes it to 4 guides and 0.0006 m/s after two seconds; at the strands' own resolution the unstable equilibrium remains (S10c: physical for the material, the same at 33 and 65 points; the resampled default holds because coarse rows are stiffened up to x14). Pull-off `wcurly` on today's resampled guides settles (0 of 7 lingering, release drift p95 1.7 mm); its plain substeps reach 66.8% strain under the hard shake (0.11% guarded).
4. **`b_t` 1**: the frames step converges (S10c); the 0.25 rad twist cap is met by stiffening, and a larger cap is less stable (S10d). Not the default.
5. **Cost.** The pass runs at its slowest guide's serial frame ([S12b results](#s12b-results)): in motion 15-22 parts a frame for every guide (fastest-point travel). S12d's team kernel spreads the per-point work over a group's threads (one awake contact guide ~0.5 ms, contact-heavy cases 1.4-3x faster, motion 2-25%); S13a took 8-9% off all-awake gusts by reading the serial sweeps' inputs ahead; registers are still at the cap but are not what limits it: each guide's serial chain of dependent reads is ([S13a results](#s13a-results)). Levers: fewer parts in shakes (a look/accuracy decision), a parallel block-tridiagonal scheme (not exact), more lanes a guide (needs <= 128 registers).
6. **Unexplained**: GPU static deflection 3-4% above the CPU's (frequency agrees); the `hair_sim_lod` flake rate; the free-strand lingering under the pull (1 in 40 straight `shake_hard` before the fold-aware bend, 0 of 30 after).

### Static support and pull-off

1. **Scalp-chain friction.** S4e: `rod_friction_solve` fixed few-contact churn but not chains of held points (`combed` at 4 substeps, 13 of 13 lingering with the pull off). S10c: on the CPU (single guides, no grid) 33-point `combed` with stick and friction through the solve now settles at 4 and 8 substeps (0 of 4,096 guides after 6 s), but on the GPU the same groom still lingers in 3 of 3 cases (52-178 mm/s). S10d saw the large ones go with the grid off or `grid_pic_skip_held` (41-58 mm/s, one run each); S10e's repeats (3 each) did not reproduce the large ones with the grid on: every run sits at 42-62 mm/s (5 of 9 just over the threshold), and skipping held points only makes `walk` worse (66-164 mm/s): slow free tips at the threshold, not PIC. The cone sweeps were not built. Proposal: decide the chain's stick/slide together (Jacobi/Gauss-Seidel sweeps of cone projections inside one solve, Daviet's per-contact impulses), or slide only the points furthest outside their cones per solve. With the pull on, `rod_stick` + friction through the solve is the best configuration measured (0 of 39 lingering) and awaits a decision plus a second run and the default suite.
2. **Pull-off dynamics.** S4b's 2.7 Hz shoulder limit cycle is gone (S10c: its trace settles on today's CPU code, with the old frames step too). What lingers now on the shoulder groom (`turn`, sometimes `shake_hard` and the sharp turns, pull on or off) is an avalanche: single guides held off their goal by static friction (with the pull pressing them into the shoulder, or gravity) are released one by one, each slides for about 0.5 s; S10d: the grid is not the carrier (lingering runs: default 6 of 29, PIC bounded by `mu_s g` 4 of 10, held points skipped 6 of 26, grid off 1 of 13: weak at best); some runs stay lingering through consecutive repeats. Not fixed. A sharp 90-degree turn lifts 96-100% of the drape's shoulder points over 1 cm (median 9-14 cm) and it lands back, which `drape_lift` now measures ([S10d results](#s10d-results)). Hair-against-hair support was the intended fix; S10b's frame-late guide contacts do not give it ([S10b results](#s10b-results)) and the grid gives none.
3. **Walk's drape slip** was mostly stick/slide churn (918 of 992 kept with friction through the solve at 4 substeps).
4. `RodStabilityCheck` stays a diagnostic; its tolerances were not matched to the GPU's 50 mm/s threshold.
5. **Guide contacts (S10b, off).** Plentiful (3.5-4.5 a segment), carry 0.2-0.4% of the weight at release, do not change the
   65-point `wcurly` release drift (250 mm p95: buckling), and make every groom linger (frame-late forces in a dense network).
   Candidates: contact rows inside the banded solve (implicit, the partner a moving surface whose impulse is exchanged a frame
   late), a lock radius that leaves groomed neighbours out, or a continuum (MPM) if dense support is needed. The 65-point
   `wcurly` at 4,096 guides (266,240 guide points) got no rod scratch rows and ran on the far tier's current solver;
   S10c raised `simScratchRows` to 327,680 and it now runs the rod (same 250 mm p95 drift as 3,072 guides).

### Contacts and colliders

- **Ear trap.** Point contact cannot hold a segment straddling a part thinner than the segment. S10c's gap closing (8 mm, the default for mesh colliders) fills the groove behind the bust's ear; the ear-front and collar cycles between two faces of a field valley are removed by S10e's second-face contact (`rod_field_faces`), and the 17-55% substep strains of mesh cases by S10e's previous-pose fix (they came from the field starting each repeated or skipped frame a frame's turn away from the hair). S10f: `combed` `shake_hard`'s 85 mm/s was a 29-degree valley half admitted, fixed by admitting faces from 10 degrees; `wstraight` `shake_hard` on the bust lingered in about a third of runs (65-160 mm/s, a cycle of contact admission at point 2 by the closed field); since S12a's frame velocity 0 of 8 rest windows ([S12a results](#s12a-results)). Hair laid at the scalp (`combed`, `shoulder`, 4 `wcurly` guides) settles at 0.4-0.5 m/s in its first frames because the sphere head is not the scalp. S12c's segment contact is for capsules only; the field would need it (or thicker ears in the proxy); interpolated strands go through the head and body (a third of shoulder strands inside a collider in motion, 12-23% at rest, 50 mm deep) unless the mesh collider and guided interpolation are on.
- **Colliders at scale.** S11b's per-guide broad phase and S11d's scene colliders ([S11d results](#s11d-results)) leave: 2 normals a point; 32 colliders a list (more are dropped and counted); scene colliders on another entity's joint are always listed (the CPU does not pose them); no coarser fields for mid and far tiers (a field is shared by whichever tiers name it); a few awake guides still cost about the latency of the slowest (one guide under a sphere on `combed` ~1 ms; S11c showed packing them does not help), so what is left is the per-guide cost of a guarded contact frame; helmets and hats are covered by `hair.cover` (S11e); a helmet used as a plain collider still slides and crushes tall hair. The demo's props are still rewritten into the head's mesh space each frame (`hair.colliders`); as `hair.scene_colliders` on their entities they would take the pose path.
- **Covers.** A covered shake still costs more than the bare groom (`curly` 4.7-5.7 against 4.1 ms, `combed` 2.2-2.5 against 1.8)
  with no more serial work in its slowest guide (S12c's work counters); field contacts of the free points near the rim are the suspect,
  not profiled; the groom's kinematic points under a tight shell stay inside it (and the squash stretches the segment from
  point 1 to the first pin up to 13%, hidden); render strands are squashed by vertex, not skinned to the pinned offsets; lifting a tight
  shell off hair in contact (no cover, or after a release under it) still spikes (140 parts, 12% for a frame as its rim passes the roots).
- **Segment contact.** `rod_segment_contact` (S12c) keeps thin capsules out of segments (to under 1 mm at frame ends) but is an option: the default suite has no capsule thin enough to need it. Not built for mesh fields (the ear's straddling segments).
- Guides end up to 2.4 mm inside the mesh in four cases (stretch passes and guard put-backs not re-collided in the same substep). Open meshes along z are signed wrong; proxy skin ignores skeleton LOD; a skinned field's deformation is not in the air bodies' velocity. Short radial grooms are no better than capsules with the mesh, so it cannot yet be the default.

### Subsystems

- **Grid**: no static support or volume by design (pressure never acted); `combed` `wind_gust` rest speed rose 3 to 22 mm/s with the grid (under threshold, not traced); `shoulder` lingers with and without it.
- **Variation**: per-region settings need region ids; drag and render widths are not varied; unstable rising curls could use a stability check after the inverse.
- **Ties**: free ties larger than one wave (more than 32 flagged guides) are refused (need a per-substep dispatch or warm-started multipliers); the free tie's 2-7 mm leak; a slide stretches the segment before the tie point while tied (material does not move through the ring; released, S17i gives it back); tied grooms with guides in several levels not measured; not built: bun, elastic bands, unbraiding, ties on other bones, rigs for `cosserat`.
- **Guided interpolation**: guide joint turns once per guide joint (largest remaining cost); tied and bundled strands stay skinned; the shadow view draws skinned strands (about 1 mm offset); the penalty should use the mesh collider whenever there is one, even when capsules simulate.
- **Tiers**: `Hair::GuideLevels` follows simulated grooms, not tiers (0.62 ms on the 43; a far groom evaluates all 1,024 guides); the simulate floor is set by the rod's slowest groups; the fast solver as a tier needs a state transfer; a sleeping groom's grid pass is skipped since S19e (`grid_rest_skip`); tier boundaries untuned on real characters.
- **Media**: fast settles later than rod in shielded air (2.0-2.7 s against 0.7-2.05, leftover up to 9.4 mm/s on hair lying on the head):
  not the drag in the solve's mass, not bending's damping (S17i); contacts (projection against the rod's contact rows) are the next suspect. The strong-load stretch on exposed curls is fixed by `rod_guarded` (S10a: suite curly gust 20.07% to 0.22% at substep ends, `wcurly` 21.9% to 0.10%); physical air as the near-tier default is proposed, not applied (a look change: hair blows 5-24% further than the rate on Yuksel grooms, 1.7-2.4x on the procedural ones; `Hair::Grid` +0.4-0.9 ms and `Hair::Simulate` up to 2.1x the rate's in strong gusts on curls); exposure is per guide (S10a) but sub-cell shielding beyond a lock is not modelled; rest windows up to 2.6 mm/s after gusts (rate 0); per-point momentum feedback to the air (hair takes 0.66-1.4x); sub-cell shielding; wavy `Q` second moment; the mid-tier march ignores orientation; sponge rate unswept; multigrid for 64 cells and a CPU skip of a sleeping field's 47 dispatches; `procedural_wind_speed` is a guess and wind direction untested on the GPU; the rest state is for air's weight, not water's; the medium is per scene.

### Simulation cost (Stage 12 leads)

Where Stage 12 ([S19e results](#s19e-results-stage-12-summary)) stopped. Defaults: `substeps` 2 for both solvers, `fast_stretch_passes`
3, `fast_contact_solve` off, grid on with the rest skip, mid tier 16.

1. **Fast's one-frame gust spike at 2 substeps** (S19e; closed by [S19f](#s19f-results)): not a bug. It is one wavy tip whipping in
   the gust (a real flutter, at 2, 4 and 8 substeps alike), and the 4-substep reference reads it low: against 8 substeps 2 reads
   1.03x / 1.08x (wavy / curly) and 4 reads 0.83x / 0.94x. With one-frame excursions filtered out, 2 against 4 is 1.00 / 0.99.
   Criterion 5 now reads the filtered fastest point. A related flaw, measured and left: a theta substep after a guide's raised
   backward-Euler frame finds its theta row stale and takes f = -a (0.1-4 mm prediction shift); fixing it did not change the whip.
2. **The contact-solve wind spike** (S19c; `fast_contact_solve`). Holding contacts in the fast solve gives fastest-point spikes in wind
   and hard shakes (wavy gust 2.16x); the zeroed-normal control shows it is the holding itself. Next: a guide trace of wavy wind_gust
   frames 263-264 (the first spike), and a CPU harness with many resting contacts under wind (hair laid on a sphere, a gust into it).
   This would make `fast_stretch_passes: 1` safe (gusts -16 to -17%).
3. **The rod's launch nondeterminism.** Two launches of the same build differ at rel 1e-6 to 3e-4 (medians) with integer metrics equal
   (S18d), so rod changes are judged against launch ranges. The source was not looked for (fast is bitwise).
4. **4 substeps is not converged.** Curly differs from 8 (S10a's wind fold, S19a), so the 4-substep reference that S19a's criteria use
   is itself step-size limited on curls.
5. **The guard retry's theta force fallback.** A guarded part taken back keeps the theta rows its attempt wrote, so the retry starts
   from the attempt's acceleration, or from `-a` when there is none (S19b2). Neither how often a retry takes the fallback nor what it
   does to curly shakes at 2 substeps was measured (`guard_capped` is 0 in every Tier R stress case).
6. **Fast's CPU drape at 3 passes and 2 substeps** is 6.86 mm/s (over criterion 8's 5 mm/s, which binds only one pass); every GPU rest
   case sleeps (S19c).
7. `hair_physics.cs` still defaults to 4 substeps (`HAIR_PHYSICS_SUBSTEPS`); Tier R ran it at 2. The tie load-share metric was fixed for
   the theta step in S19e. Further levers, each measured: a coarse grid for near fast instances (not tried); the fast kernel's +0.01 ms
   at rest from its 31 KiB of group memory.

## Current experiments

### Exposed curl loads and static support — CPU experiments

These are the user's CPU experiments that S10a took up; [S10a results](#s10a-results) has what came of them on the GPU.

#### How much air force belongs on a guide?

At 19 m/s broadside, the M0 law and the default air give the following initial forces. The axial estimate is the maximum root strain if the total force on 25 cm were carried as tension, before any dynamic amplification. The relaxation time is to 90% of the flow speed for a freely translating cylinder held broadside, integrating the speed-dependent rate. A clamped strand has different dynamics.

| Cross-section | Re | Drag coefficient | Drag per length (N/m) | Acceleration (g) | Root axial strain | Time to 90% |
|---|---:|---:|---:|---:|---:|---:|
| One 40 µm diameter fibre | 50.7 | 1.73 | 0.0150 | 936 | 0.085% | 10.7 ms |
| Default fibre, 40 µm **radius** | 101.3 | 1.46 | 0.0253 | 395 | 0.036% | 28.1 ms |
| Impermeable envelope of 100 default fibres, 50% solid | 1433 | 1.08 | 0.2643 per lock | 41 | 0.0038% | 370 ms |

The last row is a compact-lock comparator. The ratio of projected widths to 100 independent fibres is 0.141. Including the diameter dependence of drag gives a force ratio of 0.104. Permeable groups can transmit flow through their interior. Bonding controls bending stiffness and leaves the spatial packing undetermined. [Nicolle and Eames, flow through a circular array of cylinders](https://www.cambridge.org/core/journals/journal-of-fluid-mechanics/article/abs/numerical-study-of-flow-through-and-around-a-circular-array-of-cylinders/F2344482D6ECB00B4487E9BF36A3AA0F)

On the actual Yuksel `wCurly.hair` at the stress scenario's scale, 384 fibre-centred cuts sampled along the strands contained 1 / 5 / 17 aligned source fibres at p10 / median / p90 inside the proposed 0.566 mm lock radius (maximum 91). The union of projected fibre widths over the sum of the widths was 0.52 / 0.83 / 1.00 in two broadside views per cut. These sample authored curves at rest, with each distinct strand counted once and a tangent cosine cutoff of 0.8. Interior and exterior cuts are pooled. These geometry measurements leave unresolved physical fibres and permeability unknown.

For an exposure experiment, preserve the single-fibre coefficients for dilute hair. For authored locks, store effective drag separately from true mass, fibre diameter and solid volume. In `hairAir.hlsl`, `kilogramsPerUnit` is inferred from `dragViscousRate` and `fractionPerUnit` from `dragReynoldsPerSpeed`. Substituting the envelope coefficients there would multiply inferred mass by 100 and solid volume by 200 in this example. Apply the same resistance to guide integration, the MAC momentum exchange and the mid-tier attenuation, and audit momentum from actual impulses. The coarse grid can average away a surface gradient. Measure local relative airspeed and impulse on the offending guides at two voxel sizes, with time-aligned gust phases, before assigning the outer curls a shielding factor.

#### Holding length independently of drag

The GPU already couples two bend rows, one stretch row and one twist row per joint. Physical drag enters the solve and stretch passes as a scalar point mobility. The three subsequent passes relinearize length. In the saved M3 gust runs, procedural curly shortened six passes and discarded zero. Its peak strain was 4.84% at frame ends and 20.07% at substep ends. Yuksel curly shortened one pass and discarded zero, and reached 21.93% by either measure. The automatic strain trace starts on the following frame. A trace that recovers to zero cannot identify which operation left the original residual. Capture the triggering substep, particularly just before and after final collision projection.

`HairLoadProbe` (`Plugins/Hair/tools/HairLoadProbe.cpp`) uses the real CPU rod and the builder's guide resampler on eight evenly spaced source-strand IDs per groom. Its open tails have fixed roots and no colliders. A 12-frame square pulse starts after three quiet frames, with 15 frames of recovery. The fluid cases retain the default shape pull and sag-free rest forces. The 1,000 g case instead applies a prescribed uniform acceleration along world X to every free point with drag, pull, gravity compensation and damping disabled. The air and water pulses are uniform 19 m/s and 1.5 m/s flows. These isolate exposed strands from the field, the production travel-based scheduler and the head-motion scenarios.

| Load, worst absolute strain over all substep ends | Four steps | Four + free-tail sweep | Forecast + passes + retry | Mean accepted steps/frame with retry |
|---|---:|---:|---:|---:|
| Procedural curly, air | 192.88% | 0.057% | 0.232% | 7.20 |
| Yuksel curly, air | 100.79% | 0.185% | 0.060% | 5.50 |
| Procedural curly, water | 26.23% | 0.249% | 0.247% | 4.80 |
| Yuksel curly, water | 1.46% | 0.142% | 0.143% | 4.20 |
| Procedural curly, prescribed 1,000 g | 30,513% | 0.190% | 0.249% | 15.27 |
| Yuksel curly, prescribed 1,000 g | 10,001% | 0.190% | 0.250% | 12.15 |

- Additional tridiagonal passes alone (up to six after the usual three, stopping at 0.25% residual or less than 1% progress) still left 59.87% / 33.05% peak strain in exposed air. Even replacing the fibres with the compact-lock comparator left 13.94% / 1.53% on the ordinary four-step solve.
- One root-to-tip sweep when the residual exceeded 0.25% enforced length at roughly baseline CPU cost. It moves children relative to already corrected parents. The direction bias matters. During the air pulse its RMS tip error against 128 steps was 22.8 / 14.3 mm, versus 8.3 / 8.2 mm for the guarded integrator. Restrict this experiment to genuinely free tails. A sweep can move a contact, violate a tie or transfer velocity on release. [Müller, Kim and Chentanez, inextensible hair and fur](https://doi.org/10.2312/PE/VRIPHYS/VRIPHYS12/039-044)
- The guarded integrator forecasts neighbour-relative free displacement over half a rest edge, including the clamp. It uses dyadic steps, repeats productive stretch passes, and restores the whole pre-step state and bisects if end-of-step strain still exceeds 0.25%. Forecasting goes to 32 steps/frame and a failed trial can go to 128. At the cap, the measured residual is reported. Under 1,000 g the mean end-to-end chord divided by current free arc rose from 0.771 to 0.996 and 0.872 to 0.999. Every sampled guide passed the 1% strain and straightening checks. Air and water cost 1.08–1.81× baseline on this CPU run. (S10a: the GPU port and its costs are in [S10a results](#s10a-results).) [Macklin et al., Small Steps in Physics Simulation](https://mmacklin.com/smallsteps.pdf)
- Passing length alone leaves motion error. Under 1,000 g the guarded tip differed from the 128-step run by 69 / 96 mm RMS during loading. Even 64 vs 128 steps differed by 38 / 45 mm. The undamped release is particularly phase-sensitive. Retain the prescribed-load test as a mechanical gate. Use two successive timestep refinements and a tip trajectory tolerance on ordinary wind and head motion before selecting runtime settings.

#### Can neighbours carry static load?

`hair_support_probe.py` (`Plugins/Hair/tools/hair_support_probe.py`) solves a reduced static crossing of two 16 cm cantilevers with equal distributed weight, a 6:1 stiffness ratio, 4 mm effective contact diameter and 0.5 mm initial clearance. Both roots carry reactions. One unilateral contact, coupled through both beams' bending compliance, transfers 41.83% of the upper guide's weight to the lower one. Upper-guide sag at the crossing falls from 8.02 to 2.72 mm and the surface gap closes. The normal reactions cancel exactly and the force vanishes for separated beams and for a common free fall. With local Coulomb friction, opposite lateral pulses leave relative offsets of −0.97 and +0.97 mm after unloading. This is a demonstration of support and history dependence at one crossing. Groom-wide coverage, contact search, and frame-to-frame handoff are outside this fixture.

The comparison uses the vertical component of the [collective grid](#collective-grid-s5)'s trilinear pressure gather with self-guide exclusion. A per-cell rest threshold with a 5% floor and pressure gain of 10 g per unit overpressure can reduce sag, but can push both guides up together. At 20 mm voxels, translating the same resting pair 5 mm without changing its separation produced a net push of 7% or 353% of one guide's weight, depending on grid phase. One 10 mm case only continued to one quarter gravity. This result applies to the release-density substitution in the existing gather. It leaves conservative continuum stress formulations open.

Start the groom prototype with sparse **unilateral segment contacts**. Use the grid for broad-phase discovery, calibrate envelope radii from bound strands, and couple equal and opposite impulses at the closest segment parameters. Retain the tangential contact history while normal load persists, release when a gap opens and discover new neighbours after a comb or shake. Fit initial prestress with these reactions to avoid supporting the same weight twice. Record upward load received, the equal load passed downward and the path to roots or body, alongside release drift, slip, contact count, LOD sensitivity and GPU time. If the required contact count grows beyond the near-tier budget, compare a dense contact solver or a continuum with frictional material state. [Daviet, GPU rod assemblies with Coulomb friction](https://research.nvidia.com/labs/prl/publication/daviet23/) [Jiang et al., anisotropic elastoplasticity for hair frictional contact](https://doi.org/10.1145/3072959.3073623)

#### Reproducing the probes

From SARP's root in the build developer shell, with NumPy and SciPy for the Python probes, run the following. The model path is optional for both exposure and rod probes. It selects the original uncompressed Yuksel file.

```powershell
cmake --build build/ninja-renderer-host --config RelWithDebInfo --target HairLoadProbe
# Set this to the extracted model's path, or omit the argument for procedural-only runs.
$curlyModel = 'C:/hair-models/wCurly.hair'
./build/ninja-renderer-host/BasicRenderer/Plugins/Hair/RelWithDebInfo/HairLoadProbe.exe $curlyModel
python BasicRenderer/Plugins/Hair/tools/hair_exposure_probe.py $curlyModel
python BasicRenderer/Plugins/Hair/tools/hair_support_probe.py
```

### S10a results

Tools and raw results: `C:\Users\matth\.claude\plans\hair_tools\hairS10a` (`progress.txt` indexes them; `s10_table.py`, `cap_trace.py`, `s4e_table.py`, `cost_s10.sh`, `probe_s10a.csv`). One run per configuration unless stated.

**Pull-off gate on today's defaults** (4 substeps, resampled shape-bound guides, grid, tiers, body; cases `shake_hard`, `turn`, `wind_gust`, `walk`, `sharp_left`, `sharp_right`, `nudge`; 28 case runs a configuration):

| configuration | lingering | rest max mm/s | substep strain max | release drift median / p95 / max mm | end states floating / penetrating | drape kept walk / sharp turns |
|---|---|---|---|---|---|---|
| pull off | 1 of 28 (`shoulder` `turn`, 327 mm/s) | 29 (`combed` gust) | 66.8% (`wcurly` shake) | 0.02-0.33 / 0.45-1.74 / 7.8-21 | 0 / 0 | 629 of 633 / 623 |
| pull off, `rod_stick` + `rod_friction_solve` | 0 of 28 | 31 (`shoulder` gust) | 2.7% | same | 0 / 0 | 631 of 638 / 626-631 |
| pull off, `rod_guarded` (`shoulder`, `wcurly` x `shake_hard`, `turn`, `sharp_right`; 6 case runs) | 1 of 6 (`shoulder` `shake_hard`, 69 mm/s) | 69 | 0.24% | same | 0 / 0 | |

What still needs the pull: hair standing off the head (the radial stress grooms, not in this gate, fall over), the shoulder groom's limit cycle without static friction in the solve, and (fixed by the guard) curl transients. Drapes do not come off in a 90-degree turn in 0.15 s with either friction.

**Guarded substep, mechanical tests** (substep-end strain; arc = guide arc over its rest arc as the load ends; straightness = chord over arc from point 1):

| test | plain | guarded | notes |
|---|---:|---:|---|
| CPU probe, procedural curly, 19 m/s air | 192.9% | 0.232% | `guarded_frame` (the shared CPU reference) equals the prototype's every printed digit on all eight rows |
| CPU probe, `wcurly`, 19 m/s air / 1,000 g | 100.8% / 10,001% | 0.060% / 0.250% | 5.5 / 12.2 parts a frame |
| `HairCoreTests`, 4 curly guides, gale / 1,000 g | 141.9% / 26,869% | 0.232% / 0.249% | all straighten under 1,000 g |
| GPU `gale`, curly / `wcurly` (physical air) | 103.3% / 139.4%, arc 1.085 / 1.152 | 0.25% / 0.12%, arc 1.0006 / 1.00002 | |
| GPU `g1000`, curly / `wcurly` | 9,802% / 4,836%, not finite | 0.81% / 0.25%, arc 1.0011 / 1.0007 | straightness 0.79 to 0.99 / 0.87 to 0.999; curly: 2 parts at one tick, up to 83 parts a frame |

**Guarded substep, ordinary cases** (default configuration: pull on, rate drag). Winds: identical to plain to 0.1 mm (the forecast never splits a steady load). Head motion: deviation peaks within the run-to-run spread (two plain and two guarded suite runs: e.g. `wavy` `drop` 52/27 mm plain, 34/54 guarded; settle times equal). Largest substep strain 0.3-1.7% plain, 0.25% guarded. The shoulder groom lingered in 3 of 16 plain and 7 of 16 guarded `shake_hard`/`turn` runs with no splits or extra passes and 0-7 retries per case (see Open issues). Physical air (M3 configuration): `wcurly` gust 21.9% to 0.08%, suite curly gust 20.07% to 0.22%, everything else unchanged.

**Cost** (`Hair::Simulate`, solo): guarded against plain +0-11% with the rate drag; with physical air + field + exposure up to +56% on curly gusts
(6.83 -> 10.66 ms). `Hair::Grid` with the physical air field 0.51-1.14 ms against the rate's 0.06-0.20. `Hair.SimScratch` 36 to 48 MB (stride 12).

**The capture** (`wcurly` `wind_gust`, physical air + field, guide 2649 traced from the motion's start in both runs, `cap_trace.py`): at the gust's onset frame the guide's points see 12.2 m/s of air relative to them at 32 field cells and 15.6 m/s at 64, drag accelerations up to 85 and 111 g, a frame impulse of 0.63 and 0.71 mN s, and 4 plain substeps end at 15.3% and 17.1% strain; from the next frame (11-12 travel substeps) about 50 g and no strain. Over the 4 s the impulse is 52.3 and 51.9 mN s. The finer field lets more air reach the exposed curl at onset and the steady impulse does not change: the coarse grid does not overestimate the force, the onset air is the free gust on an exposed point, and the failure is the 4-substep solve under a step load of about 100 g. The whole groom reached 39.7% (32 cells) and 94.7% (64).

**Exposure** (measured, `"groom"`): `wcurly` 0.83, `wstraight` 0.85, `combed` 0.89, `shoulder` 0.93, suite grooms 0.97-0.99. With the guard on, physical air with exposure against without (M3 configuration): wind deviation 2-4% lower (`wstraight` steady 55.2 to 53.7 mm, gust 84.9 to 82.9; `wcurly` 34.3 to 33.2), `wcurly` style loss 0.37 to 0.31 mm and release drift p95 1.21 to 0.97 mm; strain, settle and rest unchanged.

**Physical air re-measured** (physical drag + local field + porous coupling + exposure + guard, against the rate default; deviation mm / settle s):

| groom | case | rate | M3 (S9 code) | M3 + exposure + guard |
|---|---|---|---|---|
| `wstraight` | `wind_steady` / `wind_gust` | 43.2 / 78.5 | 55.2 / 84.9 | 53.7 / 82.9 |
| `wstraight` | `turn` / `stop` | 52.9, 1.40 s / 39.3, 1.33 s | 57.1, 1.07 / 50.8, 0.98 | 58.1, 1.05 / 39.3, 0.97 |
| `wcurly` | `wind_steady` / `wind_gust` | 31.6 / 53.4 | 34.3 / 57.9 (21.9% strain) | 33.2 / 58.3 (0.10%) |
| `wcurly` | `turn` / `stop` | 59.1, 1.05 / 32.5, 0.98 | 65.7, 0.87 / 41.4, 0.83 | 54.1, 0.87 / 41.5, 0.80 |
| suite curly | `wind_gust` | 55.4, 0.32% strain | 107.6, 4.84% (20.07% substep) | 107.5, 0.19% (0.22%) |
| suite | winds | 28-69 | 82-118 | 82-118 |

Against "no worse than the rate" on the suite: strain now equal or better (0.22% against the rate's 0.32% on the curly gust), settling faster (0.47-1.18 s against 0.57-1.93), no floating or penetrating end states; rest windows up to 2.6 mm/s (rate 0); hair blows further (look change: Yuksel grooms 5-24% further, the procedural suite 1.7-2.4x); cost above. Proposed for near tiers, not applied.

**Defaults.** Applied: `hair.medium {exposure: "groom"}` (acts only with the physical drag, which stays opt-in; the default look is unchanged). Proposed: `rod_guarded` on by default (ordinary cases flat, length held everywhere, +4-11% `Hair::Simulate` in motion and nothing at rest; applied in S10b) and physical air with the field, exposure and the guard for near tiers (a look change). Default arithmetic is unchanged (`wstraight` `wind_steady` 43.2450 mm / 0.1156% as M3).

### S10b results

Tools, raw results and the full table: `hair_tools/hairS10b` (`s10b_table_g2.md`). One run per configuration; pull-off runs
with the body, 8 s settle limit.

- **`rod_guarded` on by default** (item 0): full regression green, default suite no lingering, substep strain at most 0.25%;
  `Hair::Simulate` nothing at rest, -6% to +14% in motion.
- **Guide contacts** reproduce the user's two-guide crossing on the production rod (44.4% of the upper guide's weight passed
  down, probe 41.8%; equal and opposite impulses). On whole grooms (pull off) they are plentiful (3.5-4.5 a segment at release)
  but carry 0.16-0.43% of the weight at release (5% on the 65-point `wcurly`, whose 250 mm drift is buckling and unchanged),
  make every groom linger after motion (283-6,146 mm/s pull off, 585-4,642 pull on), leave 31-848 guides "floating" on hair,
  and cost 4-30 ms a groom (`Hair::Contacts`; `Hair::Simulate` 3-11x at rest, contacts keep guides awake).
- **Decision: guide contacts stay optional and off.** Missing: an implicit contact inside the banded solve, a lock radius that
  makes contacts sparse (crossings and layers, not groomed neighbours), and a case where support is actually short. An MPM-style
  frictional continuum on the S5 grid (Jiang et al. 2017) would carry dense contact without pair lists (about 1-3 ms a near groom)
  but must synchronize every substep across guides, losing the per-guide adaptive and guarded substeps. Not built.

### S10c results

Tools and raw results: `C:\Users\matth\.claude\plans\hair_tools\hairS10c` (`progress.txt` indexes them; `tr_turn.py`, `tr_kick.py`,
`tr_integ.py`, `ear_line.py`, `s8_field_check.py`, CPU outputs in `cpu\`). One GPU run per configuration.

**Frames step (item 1).** Diagnosis on the CPU (`HairRodFramesTests.cpp`, `HAIR_ROD_S10C_ONLY=1`): at `GJ / EI` 0.0754 (`b_t` 1)
the Gauss-Newton-first steps oscillated on straight guides between frames 3.9 rad apart (energy 20.0 / 22.4 alternating) or crept;
the Gauss-Newton curvature is wrong where the bend residual is not small. Exact curvature from the first step, floored at 0.01 of
Gauss-Newton's, fixes it; the line search (above 0.1 rad) never had to halve in the shakes and stays as a guard.

| frames step, `shake_hard` probes | within 1e-4 rad after 4 steps (straight / wavy / curly) | largest turn after 8 steps | contact suite: substeps over tolerance; pulled guide's slope left |
|---|---|---|---|
| before, default `GJ/EI` 0.7 | 96.2 / 100 / 100% | 4e-6 rad | 1.38%; 3.5e-3 |
| before, 0.0754 | 87.9 / 99.9 / 100% | 4.1 rad | 3.96% (fails); 0.27 (fails) |
| S10c, 0.7 | 97.5 / 100 / 100% | 4e-6 | 0.65%; 4.1e-4 |
| S10c, 0.0754 | 96.2 / 100 / 100% | 0.30 | 1.29%; 2.9e-3 |

Median Newton steps a substep 3 to 2. On the GPU the acceptance grooms (`combed`, `shoulder`, `wstraight`, `wcurly` x
`wind_gust`, `shake_hard`, `turn`, body) match S10b's within run spread (winds identical). `b_t` 1 on the GPU: the shoulder
groom's `turn` settled (2.5 mm/s) but its `shake_hard` lingered (1.5 m/s), and `wcurly` got 7-8 floating end states and a
release drift max of 13 mm (5.7 default) in every case: the rest twist cap (0.25 rad) binds at a ten times softer twist. Not the
default. Two CPU checks still fail at `b_t` 1: the walk-based test rest state (same cap) and a straight strand's minimizer check
(the frames migrate toward a minimum radians away; energy falls monotonically).

**Shoulder lingering (item 2).** The S4b 2.7 Hz limit cycle settles on today's CPU code (also with the old frames step): removed by
S4c-S10b. Today's `turn` lingering is a fastest point spiking to 1.1-1.4 m/s for about 7 s, a different guide each burst (a guide
held 127 mm off its goal on the shoulder by friction against the pull, released, slides back in 0.5 s; it settles alone on the
CPU). The grid was suspected; S10d found it is not the carrier.

**Ear trap (item 3).** The traced `wcurly` guide straddled the groove behind the bust's ear (opposite normals; 3 mm wide at the
base, 10 mm at the top); closing by 8 mm (`close`, the default) fills it. Ear-front cycles and mesh strains remained (S10d, S10e).
**Scalp chains (item 4).** CPU `HairGroomCheck`, 33-point `combed`, pull off, stick + friction through the solve: 0 of 4,096 guides
linger after 6 s at 4 and 8 substeps; GPU 3 of 3 cases (52-178 mm/s; see S10d, S10e). **Sharp-turn drapes (item 5).** A 90-degree
turn in 0.15 s (3.3 g radial, 4.2 g tangential at 12 cm against `mu g` 0.4 g) throws shoulder points 6-130 mm out; they land back
within millimetres after 2 s (CPU and a GPU trace): the end-state count is the wrong measure (S10d's `drape_lift`). **65-point
`wcurly` drift (item 6).** CPU, pull off, 3 s: p95 281 mm at 65 points, 331 at 33, 2.3 resampled: the rising front guides buckle,
physical for the material; the resampled default holds by stiffening to bounds. **Scratch (item 7).** `simScratchRows` 262,144 to
327,680 (+12 MB) so 4,096 guides of 65 points get rod rows.

**Cost and regression.** `Hair::Simulate` flat within run spread against S10b (curly 0.65 / 5.45 / 5.14 ms rest / shake / gust);
full regression green; default suite without lingering, substep strain at most 0.25%.

### S10d results

Tools and raw results: `C:\Users\matth\.claude\plans\hair_tools\hairS10d` (`progress.txt`; `repsum.py` counts lingering over
`HAIR_STRESS_REPEAT` repeats, `ear.py` prints a trace's contacts substep by substep, `crease.py` samples S10c's field dumps,
`st2.py` strain by stage, `cpu\gstat.py`). Body on; lingering = rest fastest point over 50 mm/s.

**Grid PIC (item 1).** Built `hair.sim {grid_pic_bound}` (PIC change at most `k mu_s |g|` a frame; removed again) and
`grid_pic_skip_held` (kept, off). Shoulder groom `turn` + `shake_hard`, 5-8 repeats: lingering runs default 5 of 26 (settle 1.7 s),
grid off 1 of 10 (settle 2.4-2.6 s), PIC bounded 4 of 10 (PIC mean peak 0.52 to 0.13 m/s: it acts), held points skipped 6 of 26.
The grid is not the shoulder's carrier. 33-point `combed` scalp chains (pull off, stick + friction through the solve; one run
each, `shake_hard` / `turn` / `walk`): grid on 178 / 52 / 158 mm/s, off 50 / 53 / 48, bounded 73 / 45 / 154, skip held 41 / 45 /
58 (S10e's repeats did not confirm the gap).

**Mesh strain (item 2) and ear-front cycle (item 3).** A traced part bisected to one tick started with points 17-27 mm inside the
field after a 60 mm root shift; traced `wcurly` guides repeated a period-two cycle between two faces of a field valley 57-80
degrees apart. The smooth closing (kept; a plane is unchanged, regular surfaces move at most 0.375 voxel) and a probe-based crease
contact (`rod_field_crease`, reverted) did not stop the cycle. Both causes were found and fixed in S10e ([S10e results](#s10e-results)).

**Sharp-turn drape lift (item 4).** `HAIR_STRESS_LIFT=1` -> `drape_lift`. Shoulder groom, pull on, `sharp_left` / `sharp_right`: 98 /
96% of the shoulder points lift over 1 cm, median 91 / 93 mm, most 131 / 145 mm (end 382-394 of 619 kept, lingering); pull off 100%,
median 107 / 137 mm, most 262 / 291 mm (end 623-624 of 635 kept, settled). The drape does come off in a sharp turn.

**Rest twist cap (item 5).** CPU `HairGroomCheck --twist-bonding --max-twist` (`wcurly`, body, pull 0.005), end drift p95 / max:
default `b_t` 1.7 / 5.7 mm; `b_t` 1 with the 0.25 rad cap 2.7 / 36 (rows stiffened up to x24), 0.5 rad 5.3 / 36, 1 rad 16.6 / 174
(bursting 4, 4, 7, 14 guides). Larger rest twists are less stable: the cap stays and `b_t` 1 stays off.

**Cost and tests.** `Hair::Simulate` (statistical profiler, solo, no body; rest / shake loop / gust loop, ms): curly 0.64 / 5.31 / 5.11,
`combed` 0.13 / 2.13 / 1.79, `wstraight` 0.14 / 1.89 / 1.44, `wcurly` 0.44 / 3.76 / 2.69 (S10c 0.65 / 5.45 / 5.14, 0.13 / 2.05 / 1.83,
0.14 / 2.09 / 1.48, 0.45 / 4.00 / 2.73): flat. No default arithmetic changed (the closing is on the opt-in mesh path), so the full
regression was not run: the `hair_stress` default suite (18 cases, 0 lingering, substep strain at most 0.25%) and `hair_sim` are
green; HairCoreTests pass.

### S10e results

Tools, raw results: `hair_tools/hairS10e` (`progress.txt`, `cs.py`, `demo_tour.ps1`). Lingering: rest over 50 mm/s; one run unless noted.

**Mesh-field penetration (item 1).** The bust grooms attach per root (scalp `bind`), and `TrackPublication` gave
`Hair.SimPrevious` only to `rigid` instances under `follow_publication`. On every repeated or skipped publication (about a third
of frames in motion) such a frame started its pins, goal, colliders and mesh field from the publication's previous model:
translation was corrected per guide (`rootShift`, up to 60 mm) but not the turn, so the field started a frame's turn away from
the hair and points began guarded parts 17-27 mm inside it. Fixed: the previous pose is the model the frame before bound, for
every attach mode and the body, with or without `follow_publication` ([Frames that do not follow one another](#frames-that-do-not-follow-one-another)).
Bust, mesh collider (S10d / S10e):

| case | substep strain max | parts capped | retries | `root_shift` max | penetrating end states | rest mm/s |
|---|---|---|---|---|---|---|
| `combed` `shake_hard`, pull on | 28.5-35.5% / 0.25% | 595-2,662 / 0 | 6,711-19,468 / 62-294 | 34-60 / 0 mm | 22-53 / 9-32 | 133-271 / item 2 |
| `combed` `turn`, pull on | 35.9% / 0.25% | 440 / 0 | 7,665 / 54-72 | 40 / 0 mm | 48 / 29-38 | 245 / 5-50 |
| `wcurly` `turn`, pull off | 40.3% / 0.25% | 1,221 / 0 | 4,031 / 37-266 | 40 / 0 mm | 12 / 0 | 614 (4 of 4 runs lingered since S10c) / 1-4 (0 of 6) |

The pull-off `wcurly` ear-front cycle went with it (0 of 10 runs, `turn` and `shake_hard`, lingering).

**Two-face contact (item 2).** Traces still showed points alternating between two faces of a valley (`combed` point 4, 47
degrees; `wstraight` point 3, 73 degrees). Built `rod_field_faces` (on by default; S10f lowered its angle to 10 degrees). Mesh
cases lingering 2 of 8 off, 2 of 21 on; `combed` `shake_hard` 101-190 off, 5-85 on (rest mm/s).

**`grid_pic_skip_held` (item 3)** stays off: 33-point `combed`, pull off, stick + friction through the solve, 3 repeats a case:
rest mean 51 mm/s off, 66 on (`walk` 164 / 66 / 89 on); default suite 0 of 36 lingering either way. S10d's grid gap did not reproduce.

**Device hang (item 4).** Reproduced with the demo's tour: three grooms (the 4,096-guide 65-point curly on the bust), every
head shaking hard, the body prop switched to a capsule dropped onto the bust's scalp: frames of 1.6 and 8.2 s, then
`DXGI_ERROR_DEVICE_HUNG`. Cause: the guarded substep, not an index or buffer error. With roots inside a collider no part meets
the strain tolerance, so parts were halved to one tick in every frame (up to 320 parts for a guide); the pushed points' speed
raised the substep count to 64; frames that slow take four steps; and a wave runs at its slowest guide. (A newly named body
also swept from wherever it was before.) Fixed by the guard's limits ([The rod solver](#the-rod-solver): no halving once point 1
started inside a collider, 32 halvings a substep at most, the stopped guide's next frame without its fastest point) and by
placing, not sweeping, a body or another entity's field that jumps over 0.512 m. Same tour, worst `Hair::Simulate` (moving
average) / worst frame: 926 ms / 1.2 s with the teleport rule and a budget alone, 59-85 ms / 200-212 ms with the limits (frames
about 60 ms while the capsule stays on the scalp); the tour now checks it (under 100 ms / 0.5 s). The limits keep S10a's load
results: 1,000 g `curly` / `wcurly` 0.81 / 0.25% (S10a 0.81 / 0.25; a budget of 8 a substep and stopping at the first cap gave
4,888% and NaN), gale 0.25 / 0.10% (0.25 / 0.12). The demo's props now offer **Per substep** (switch the body).

**Cost and tests.** `Hair::Simulate` (statistical profiler, solo, no body; rest / shake loop / gust loop, ms): curly 0.64 / 5.46 /
5.36, `combed` 0.13 / 2.01 / 1.86, `wstraight` 0.14 / 1.89 / 1.51, `wcurly` 0.44 / 3.69 / 2.77 (S10d 0.64 / 5.31 / 5.11, 0.13 /
2.13 / 1.79, 0.14 / 1.89 / 1.44, 0.44 / 3.76 / 2.69): flat. `Hair.SimScratch` +5 MB. Full regression green (10 scenarios, 0 failed
checks); default suite 0 of 36 lingering, substep strain at most 0.25%; HairCoreTests and the Script tests pass.

### S10f results

Tools, raw results: `hair_tools/hairS10f` (`progress.txt`; `tr_cycle.py` tabulates a trace's contacts per substep,
`guard_inside.cs` makes the guard trace, `q_w.ps1` the repeat queues). Bust, mesh collider, pull on; lingering is rest over
50 mm/s; `HAIR_STRESS_REPEAT=4` gives four rest windows a launch, each traced (`_rep<n>.bin`).

**`combed` `shake_hard` at 85 mm/s (item 1).** Fresh runs settle (13-40 mm/s, 0 of 6); with repeats 5 of 12 rest windows lingered
in 2 of 3 launches, every one the same guide (3438) at exactly 85 mm/s. Its trace is a period-7-substep limit cycle with no frame
input: point 4 sits in a valley of the closed field by the ear whose faces are 28.8 degrees apart, pressed in by the shape pull
(0.5 mm a substep). S10e's second-face admission needed 30 degrees, so the sampled normals admitted the face in some substeps
only; every seventh substep the projection took the other face and kicked the point 0.2 mm (85-90 mm/s on its neighbours).
Points 3 and 5 are free, the guard never splits, grid and friction play no part. **Fix:** `HAIR_ROD_FACE_COSINE` 0.866 -> 0.985
(10 degrees). After: 0 of 12 (repeats; 2-40 mm/s). The mesh suite (`combed`, `shoulder`, `wstraight`, `wcurly` x `shake_hard`,
`turn`) and pull-off `wcurly` (`turn`, `shake_hard`: 1 mm/s) stay at substep strain 0.25% with nothing capped.
`wstraight` `shake_hard` lingers either way (30 degrees: 4 of 12, 65-73 mm/s; 10 degrees: 4 of 9, 69-158 mm/s): a near-root
point whose groomed pose lies inside the closed field is pushed 1.2 mm a substep into it by the pull, against normals 24 degrees
apart (a period-2 cycle; with the face admitted every other substep the amplitude doubles), and another guide sits in a narrow
groove (normals 120 degrees apart). Open: the pull's goal should not lie inside the collider (or the closing should not cover
the scalp's roots).

**Skeleton previous palette (item 2): not a bug.** Bone palettes are not in the per-object publication: the skeleton manager
uploads each skinned entity's palette in every rendered frame (two slots, previous = the other; `BeginFrame` sets previous =
current for a skeleton not uploaded), so the previous palette is the one the frame before bound; the skinned field's two slots
are its last two builds. Measured on `bust_turn.glb` (`bone` attach, clip turning the head, entity shaken): `root_shift` 0.0 mm
in every frame through 24 repeats and 12 skips. Nothing changed. Seen on the way: on that bust `shake_hard` caps 135 parts at
3.82% substep strain (bone-attached roots against a skinned field; not traced) and its rest windows mean nothing (the clip
keeps turning).

**CPU guard parity (item 3).** `HairRodCpu.h` has the GPU's limits: `GuardStartedInside` (point 1 more than 2 mm plus the
colliders' travel share inside a capsule at a part that ended above the tolerance: no more halving that frame), the budget, and
`Strand::frustrated` (the next frame's count without the fastest point). Test `TestGuardedRootInside` (`HairRodStretchTests.cpp`):
point 1 12 mm inside a ball: futile at once, 4 parts, 3 capped, 0 halvings, 4 substeps the frame after; 1 mm inside: halved as
before (19 halvings), never futile. GPU trace (`guard_inside.cs`, a sphere over the scalp, point 1 28 mm inside) replayed frame
by frame (`HAIR_ROD_REPLAY_GUARD=1`): 40 of 40 frames agree (4 parts, all above the tolerance; CPU futile, frustrated, 0
halvings); with point 1 outside, 28 of 28 frames agree with ends within 1e-6 m.

**Sleep did not wake for a new collider (found on the way).** The first guard trace was empty: guides asleep (S9) stayed asleep
under a sphere placed over the scalp by `hair.colliders` (0 parts in 40 frames). Now the frame an instance's colliders or body
entity change, its mesh field's first build, and a teleported body or field wake them (16,000 parts a frame in the same run).
The demo tour (body switched onto the bust) still passes: worst `Hair::Simulate` 68 ms, worst frame 204 ms.

**Cost and tests.** `Hair::Simulate` (statistical profiler, solo; rest / shake loop / gust loop, ms): curly 0.65 / 5.73 / 5.35,
`combed` 0.13 / 2.33 / 1.86, `wstraight` 0.14 / 1.98 / 1.51, `wcurly` 0.44 / 3.99 / 2.79 (S10e 0.64 / 5.46 / 5.36, 0.13 / 2.01 /
1.86, 0.14 / 1.89 / 1.51, 0.44 / 3.69 / 2.77): rest and gusts flat; shake loops +3-16% with no change on their path (capsules,
awake), within the shake loop's run spread. Default arithmetic unchanged off mesh colliders, so no full regression. HairCoreTests and
the Script tests pass.

### Cost overview (S10g)

`Hair::Simulate` ms rest / shake / gust then (S10g, 4,096 guides; later tables supersede them): `curly` 0.65 / 6.15 / 5.56, bust mesh `curly`
4.62 / 6.88 / 6.26, physical air `curly` 0.86 / 4.31 / 10.36; rigs ponytail 0.20 / 3.66, braid 2.00 / 5.09; crowd of 100 (26 simulated) 1.33
swaying. Its collider findings led to S11a-S11d; the study is `hair_tools/hairS10g/s10g_report.md`.

### S11a results

Tools, raw results: `hair_tools/hairS11a` (`progress.txt`; `cost_driver.py` + `variants_s11a.json`, `s10g_helmet.cs` with a creep phase, `transients.py`). Solo, statistical profiler, 4,096 guides, `Hair::Simulate` ms; "before" is S10g's run of the same launch.

| Case | before | after | state after |
|---|---:|---:|---|
| bust mesh rest: `curly` / `combed` / `wstraight` / `wcurly` | 4.62 / 2.28 / 1.81 / 4.70 | 0.58 / 0.13 / 0.91 / 1.85 | all asleep / all / 4,095 / 4,094 |
| `curly`, sphere 18 mm into the scalp (appears at once) | 15.2 (0 asleep, 228 futile) | 0.55 | 318 covered, 0 futile, all asleep within 0.6 s; removed: 0.12 m/s peak, asleep again within 0.6 s |
| `combed`, the same sphere | 3.19 (700-900 asleep) | 1.14 | 95 covered at first; 4,084 asleep, 12 rim guides in a steady 29 mm/s cycle (not futile) |
| `curly`, sphere resting on the hair 11 mm above the scalp | 4.38 (103 awake) | 4.23 (98 awake) | unchanged (item 5); `rod_stick` + `rod_friction_solve`: 14.8 ms, 208 awake, up to 0.4 m/s: worse |
| helmet loose rest / shake | 2.41 / 4.08 | 0.91 / 3.78 | 4,092 asleep; shake slide under the shell 3.8 mm mean (8.9) |
| helmet tight: put on / rest / shake | up to 9.0 / 2.64 / 8.75 | up to 5.7 / 1.10 / 4.45 | 4,062 asleep at rest; shake 17-64 guides squeezed-futile, 92-106 covered |

- **Phantom travel (item 1).** Not a matrix difference: the two corner expressions differ (the root shift is added to one), and the compiler's contractions left 6e-8 m between them for equal transforms. Travel is now taken only from a collider whose transform or shift changed at all (`HairTransformMoved`), so any real motion, however slow, still counts: a helmet crept up 0.02 mm a frame woke all 4,096 sleeping guides within the readback's lag. The one or two guides the bust's field keeps awake (`wstraight`, `wcurly`) cost a wave each.
- **Other entities' fields (item 2).** Code read: such a field's `previousRow` was invalid, so it took the publication's previous model. Now a third part of `Hair.SimPrevious` holds the model the frame before bound. `hair.sim` reports `field_previous_mismatches` / `field_previous_shift_max`: on the helmet the publication's previous pose differed from the bound one in nearly every moving frame (482 frames through the lowering and the creep, 612 by the end of the tight shake; 466 repeats, 256 skips), up to 38.6 mm apart.
- **Squeezed points (item 3).** In the default and bust states sampled, `guard_squeezed`, `guard_futile` and `covered_guides` stayed 0. CPU test (`TestGuardedRootInside`): a point squeezed 3 mm by two balls is futile at once (first frame 4 parts, 2 capped, 0 halvings, 0 extra passes); with 3 mm of room never. Skipping extra passes once futile takes the root-inside test's first frame from 3 capped parts to 4.
- **Covered guides (item 4).** A cover threshold of 0 (any depth) instead of 2 mm was tried: `combed`'s rim still kept 10 guides cycling, so 2 mm stays.
- **Cost (default suite, capsules; rest / shake loop / gust loop):** `curly` 0.55 / 5.81 / 5.25, `combed` 0.12 / 2.27 / 1.83, `wstraight` 0.13 / 2.03 / 1.50, `wcurly` 0.40 / 3.98 / 2.80 (S10g 0.65 / 6.15 / 5.56, 0.13 / 2.14 / 1.89, 0.14 / 2.19 / 1.54, 0.45 / 4.05 / 2.82): flat. Bust shake and gust loops read 3.2-9.4 ms with none of the new paths active (run spread).
- **Tests.** Full regression 10/10 green (default suite 0 of 18 lingering, substep strain at most 0.25%); bust mesh suite 0 of 8 lingering (one run); demo tour passes (worst `Hair::Simulate` 50 ms); HairCoreTests and the Script tests pass. No default changed; the fixes are corrections.

### S11b results

Per-guide collider broad phase ([Colliders](#colliders)). Tools, raw results: `hair_tools/hairS11b`. `curly`, `Hair::Simulate` ms
before / after: shake with 6 far spheres off the axis (travelling) 14.09 / 5.71, gust with 6 far spheres 7.19 / 5.40, rest with 6 far
spheres 0.57 / 0.66; touching spheres unchanged (11-17 ms in shake). Travelling spheres no longer give every guide their 31-38 parts a
frame. `broad_check` found 0 missed contacts over the default states, collider variants, helmet, regression, mesh suite and tour (closest
left-out surface 10.0 mm, the slack). Its cost (rest +0.1 ms, shake +5-8%) was code generation of the mask calls; S11c removed the rest
part (inline rest test) and S11d the motion part (no per-thread collider arrays). Regression 10/10.

### S11c results

The step asked for an active-guide list dispatched indirectly; it was built, measured and **removed** (never faster: the pass is bound by
its slowest guide with all 128 waves resident, and packing makes awake guides diverge against each other; 2 touching spheres 0.12 + 3.33
against inline 2.86 ms, crowd swaying 1.37 against 0.89). What stays is its rest test, run inline (`HairRestGuide`,
[`hairSimulateShared.hlsli`](../Plugins/Hair/shaders/hairSimulateShared.hlsli); `hair.sim {dispatch: "inline"}`, the default; `"ranks"`
for A/B): a guide asleep that certainly stays asleep (same flags and controls, every transform it follows bitwise still, rows at rest,
fastest point and grid change under 99% of `sleep_speed`, `HAIR_REST_MARGIN`) gets what the frame would write and stops; a still guide's
grid gather is O(n) (`HairGridGatherStill`). Rigs, traces, the guide view, physical air rows, procedural wind and resets take the frame.
Metric `active_guides`. Rest (`inline` / `ranks`): `curly` 0.123 / 0.658, `combed` 0.050 / 0.143, `wstraight` 0.047 / 0.152, `wcurly`
0.076 / 0.456; motion within the shake loops' spread. A few awake guides cost the latency of the slowest one (~0.9 ms per awake contact
guide). Correct by construction (the test writes only what the frame would for a guide the frame leaves asleep); regression 10/10, the
physics suite identical in both dispatches. `hair_ties.cs`'s locked `ponytail` failed its tie-load check with sleep on (a measurement gap, fixed in S12a).

### S11d results

Scene colliders ([Colliders](#colliders)), 32 per instance, shared mesh fields, several bodies and fields per instance, rest test by
collider. Tools, raw results: `hair_tools/hairS11d` (`progress.txt`, `cost_queue.sh`, `make_variants.py`, `s11d_scene.cs`,
`sumcost.py`, `results/cost_*.json`). Solo, statistical profiler, 4,096 guides, `Hair::Simulate` ms; S11c is its build and shaders,
and the S11a shader on it, launched in the same session.

| Case (rest / shake loop / gust loop) | S11a shader | S11c | S11d |
|---|---|---|---|
| `curly` | 0.59 / 5.70 / 4.65 | 0.13 / 5.76 / 5.62 | 0.12-0.13 / 4.45-4.96 / 3.95-4.22 |
| `combed`, `wstraight`, `wcurly` | | 0.048 / 2.28 / 1.90, 0.046 / 1.96 / 1.59, 0.075 / 4.38 / 3.02 | 0.049 / 1.81 / 1.34, 0.047 / 1.74 / 1.14, 0.076 / 3.44 / 2.24 |
| `curly` + 6 spheres among the curls (8 colliders) | | 3.26 / 15.66 / 7.99 | 2.40-2.75 / 11.70-12.48 / 5.11-5.63 |
| `curly` + 14 / 30 such spheres | (8 at most) | | rest 3.50-4.24 / 4.01-5.65, shake 16.3-17.2 (14) |
| `curly` shake, 6 / 14 / 30 far spheres on the yaw axis; travelling | | 5.74; 6.02 (6) | listed (no CPU cull): 4.45 / 4.16 / 4.69; 4.79 / 4.99 / 5.73; culled: 4.48-4.66 |
| bust mesh + PGI: `curly`, `combed`, `wstraight`, `wcurly` | | 0.14 / 8.28 / 6.57, 0.05 / 3.85 / 3.15, 0.94 / 3.57 / 4.02, 1.80 / 8.39 / 4.54 | 0.15 / 6.83 / 5.69, 0.05 / 3.11 / 2.05, 0.75 / 2.88 / 2.86, 1.48 / 6.26 / 3.64 |
| helmet over `combed`: none, loose, tight (rest / shake) | | 0.045 / 2.60, 0.94 / 4.42, 1.19 / 4.61 | 0.048 / 1.80, 0.72 / 3.24, 0.89 / 3.99 |
| crowd near (26 of 100 simulated): swaying / still | | 0.905 / 0.041 | 0.695 / 0.042 |

- **Motion code generation (S11b's cost).** Gone: the S11a shader's `curly` gust read 4.65 against S11c's 5.62, S11d 3.95-4.22. What
  did it: no per-thread collider arrays (S11c's kernel had 72 local arrays of eight floats, the motions split per component, and 22
  of three for the frames; S11d has none), collider loads from groupshared by slot inside the loops, the pose path evaluated where a
  collider is read (no per-substep update loop), and one `HairBroadMask` call site. `Hair::Evaluate` +3% with the head and neck
  (0.91 against 0.89); it reads the list's colliders per vertex for the clearance metric, so it grows with listed colliders (2.03 ms
  with 32 listed far spheres before the CPU cull, which now leaves them out).
- **Groupshared or buffer.** The same kernel reading each collider from `Hair.ColliderStates` through the list in every loop (no
  groupshared motions) measured `curly` 0.13 / 4.96 / 4.22, 8 touching 2.54 / 12.40 / 5.58, travelling 4.57; groupshared 0.12 / 4.75
  / 3.95, 2.40 / 12.48 / 5.11, 4.79 (one launch each): within run spread, groupshared slightly ahead in gusts. Kept: groupshared
  (5.8 KB a group).
- **Rest test by collider (item 4)** (`s11d_scene.cs`: two `curly` grooms 0.8 m apart, both asleep at 0.196 ms): a 4.5 cm scene sphere
  circling among A's curls: B stays asleep (4,096 of 4,096, 0 to the solver), A keeps 2,017 asleep (2,091 to the solver), 4.07 ms; the
  sphere circling below both (in neither list): 0.196 ms, all asleep. Two shoulder spheres on two body entities shrugging: 1,146 of A's
  guides awake, 2.9 ms. Before, any moved collider sent every guide of the instance to the solver.
- **Shared fields.** Two grooms on one head with the same field settings share one field (`users` 2): built every frame
  (`always_build`) `Hair::MeshField` 1.08 ms; with different settings (two fields) 2.11 ms and 1.26 MB more cells (a 4 mm field of the
  9 cm head is 166,375 cells, 1.33 MB; a skinned 4 mm bust 13 MB). Pooled capacity 822.7 -> 871.4 MB: `Hair.MeshFields` 16 -> 64 MB,
  the collider buffers 0.25 -> 1.25 MB, `Hair.SimPrevious` 0.19 -> 0.13 MB.
- **Several fields per instance**: a groom's own head field and a helmet's (`add`) both listed and collided (`list_fields` 2). With the
  loose helmet lowered to 5 cm above its seat over `curly` (which stands 17 cm off the head), the crushed curls cost 104 ms a frame
  (3,200 guides active, 128 parts): squeezed hair, S11e's case.
- **Broad phase in change frames.** `broad_check` on the scaling variants found misses (117 to 21,877 contacts, up to 51 mm) only in
  the frames a variant replaced the colliders: a sphere put into the hair pushes points out by its depth, into a neighbour the guide
  had not kept. Since, a frame whose list changed (and a guide keeping a collider placed by the teleport rule) takes every collider
  (`HAIR_SIM_FLAG_COLLIDERS_PLACED`); re-run: 0 misses. Own colliders whose swept box stays outside the reach are left out on the CPU.
- **Helmet behaviour.** Equip, rest and the tight helmet's classification are as S11c's (13,536 / 1,131 / 145 at rest). Two runs of the
  first build put 45 and 88 guide points outside the loose helmet's shell mid-shake (up to 19 mm; S11c 1-3); the final build 1 (1.6
  mm), so not resolved whether that was run spread.
- **Tests.** Full regression 10/10 green with `broad_check` (default suite 0 of 18 lingering, substep strain at most 0.25%, 0 misses),
  bust mesh suite 0 of 8 lingering (34-35 checks), demo tour 6/6, `s11d_scene.cs` 6 checks, `hair_ties.cs` as S11c (locked `ponytail`
  load share fails, pre-existing). HairCoreTests and the Script tests pass.

### S11e results

Covering hair ([Covering hair](#covering-hair-helmets-hats-s11e)). Tools, raw results: `hair_tools/hairS11e` (`progress.txt`,
`s11e_cover.cs`: S10g's helmet over `combed`, `curly`, `wcurly`, contact only then covered; `cost_queue_e.sh`, `covlog.py`,
`results/cost_*.json`). Solo, statistical profiler, 4,096 guides, `Hair::Simulate` ms (rest / shake loop); contact only is the same
launch before `hair.cover`.

| Case | contact only | covered |
|---|---|---|
| `combed`, no helmet | 0.046 / 1.82 (default table) | |
| `combed`, loose helmet (15 mm) | 0.73 (4 awake) / 3.54 | 0.051 (all asleep) / 2.23 |
| `combed`, tight helmet (7.7 mm) put on at once | 0.90 (34 awake) / 4.14 | 0.78 (1 awake) / 2.53 |
| `curly`, loose helmet seated (curls 17 cm tall) | **93.4** (all awake, 128 parts) / 84.5 | 0.13 (all asleep) / 5.92 |
| `curly`, helmet 5 cm above its seat (S11d's case) | 8.4 settled, 56-98 while lowered / | 2.07 (2 awake) / 9.57 |
| `wcurly`, loose helmet | 3.39 (47 awake) / 9.23 | 1.10 (2 awake) / 4.68 |

- **Transitions** (every frame read back; peak speed, substeps, substep strain, Simulate): `combed` tight put on at once, contact only
  113 m/s, 69, 7.3%, 5.4 ms; covered 0.61 m/s, 9, 0.39%, 1.6 ms. Its cause: the helmet entity reaches its seat a few frames after its
  field is listed (publication lag), so the field swept 25 cm down through the hair in one frame (also S10g's "instant equip"); the
  cover places its collider through the equip and captures where it lands. Loose equip (helmet lowered, then covered): `combed` 0.15
  m/s, 4, 0.09%; `curly` 0.70 m/s, 11, 0.25%; `wcurly` 1.25 m/s, 6, 0.23%. Release with the helmet lifted over 0.5 s: 0.64 / 2.55 /
  0.61 m/s, at most 9 substeps, 0.24% strain; every groom back on its groomed pose (mean offset 0.04-0.07 mm).
- **Points in the shell** (guide dumps, the cap's cone): tight `combed` contact 1,131 in the shell's material (deepest 5.3 mm), 146
  outside (6 mm); covered 1,105 and 24 (4 mm, under shake). The 1,105 are the groom's kinematic points 0 and 1 (on their rigid pose):
  the tight shell cuts the groom's root layer, which no simulation can move (hidden by the cull); `wcurly` likewise has 410. Loose
  `curly` contact 28 points outside (59 mm, crushed curls through the shell); covered 0.
- **Slide under the shell in a shake** (cavity points' mean offset from their groomed pose, rest -> shake; a pinned point keeps its
  squash offset): `combed` loose contact 0.22 -> 5.22 mm, covered 0.25 -> 0.25; tight contact 0.89 -> 4.75, covered 0.98 -> 0.98;
  `wcurly` 2.51 -> 5.59, covered 3.88 -> 3.88.
- **Render** (evaluate's metrics, covered and held): `curly` 4.5e5 segments hidden, 1,663 vertices squashed that were outside the shell;
  `Hair::Evaluate` +0.08 ms (`curly`) to +0.28 ms (`wcurly`) over contact only (the helmet's field already turns guided interpolation
  on: 0.81 -> 1.50 ms on `curly`). Captures: `results/caps` (`r4_*`, `r4band_*`, `tour_helmet_*`).
- **Hat band** (`top` 4 cm over the rim): its release spiked and it failed on the tight helmet; fixed in [S12c](#s12c-results).

### S12a results

Contact settling. Tools, raw results: `hair_tools/hairS12a` (`progress.txt`; `probe.py` drives `hair_stress.cs`'s cost mode in a
correctness slot over the control pipe: colliders, guide dumps, traces; `p1_sphere.py`, `p2_rest.py`, `p3_ab.py` in-session A/B of
the two `hair.sim` toggles; `q_b.ps1`, `q_c.ps1`, `q_v.ps1` slot queues; `cost_queue_s12.sh`; `tr_pt.py` a point's move by stage).

- **Item 0.** The full regression on S11e's code (`HairInstanceGPU` 320 B) was green 10/10 with `broad_check` (default suite 0 of 18
  lingering, substep strain at most 0.25%, 0 misses). Nothing to fix.
- **Mechanisms (traces + CPU replay).** Sphere resting on `curly`: the near-root points' groomed pose lies 9-23 mm inside the sphere
  and point 1 1.3 mm inside (under the 2 mm cover threshold); the pull pressed them 3.3 mm a substep into it, the push-out's reaction
  (up to 0.16 m a substep) fed friction, and the guide crept at 6-17 mm/s with kicks (CPU replay 0.21 m/s; settles without friction,
  at half the pull, or without the pull). `combed` scalp-sphere rim: point 2 wedged between scalp and sphere, point 3 in a period-2
  cycle (+-0.1 mm a substep, 29 mm/s at the substep, 0 between frame ends). Taking the pull's goal out of the colliders
  (`rod_goal_outside`) settles the traced guides on the CPU, but on the GPU only moves which guides cycle: a new 0.40 m/s period-2
  cycle of contact admission at a strongly bent root (CPU: settles at 8 substeps or with twist 100x weaker). Replays of traces from
  one regime under another mostly settle (selection bias): judge such variants on the whole groom. Bust `wstraight` `shake_hard`: a
  4-frame cycle of admission at point 2 by the closed field, 0.16 m/s at the substep, 0-5 mm/s between frame ends.
- **Fix (default, `rod_frame_velocity`).** These cycles are substep-scale: the drawn frame-end state barely moves, but the last
  substep's velocity (what sleep, the grid's PIC and the next frame read) is large, so the guide and its grid neighbours never count
  quiet steps. A guide whose points moved less than 5 sleep speeds over the frame while its last substep was 4x faster (and above
  the sleep speed) ends the frame with its motion over the frame as its velocity: a low-pass on the velocity of hair at rest; smooth
  motion is untouched (its last-substep speed is its frame speed). Metric `frame_velocity_guides`.
- **Option (`rod_goal_outside`, off).** The pull's goal is put out of the guide's colliders it lies in (`HAIR_ROD_GOAL_SWEEPS` 3, CPU
  `GoalOutside`). With the frame velocity, one in-session A/B: `curly` sphere 88 -> 4 awake, `combed` scalp sphere 6 -> 11 awake (a
  visible 28 mm/s mover), bust `wstraight` `shake_hard` 0 of 4 lingering either way. Mixed: not the default.

In-session A/B, awake guides after reset and settling (`p3_ab.py`; frame speed = largest point move over a frame):

| Case | before | `rod_frame_velocity` | + `rod_goal_outside` |
|---|---|---|---|
| `curly`, sphere resting on the hair | 100-156 (movers 11-20 mm/s at the frame) | 88-144 | 4 (one 7 mm/s) |
| `combed`, sphere 18 mm in the scalp | 12 (29 mm/s at the substep, 0-6 at the frame) | 5-6 | 11 |
| bust rest `wstraight` / `wcurly` | 1 / 2 | 0 / 0 | 0 / 0 |
| bust `wstraight` `shake_hard` rest windows lingering | 4 of 4 (0.16 m/s; S10f 4 of 9-12) | 0 of 8 (2.3-7.7 mm/s) | 0 of 4 |

- **Item 4** (bone-attached `bust_turn` `combed` `shake_hard`): 3 parts capped at 4.57% substep strain (S10f 135 at 3.82%). The strain
  trace caught the guide after the capped part (a guarded part taken back is overwritten), so the part itself is not traced; no defect
  found. Its rest windows still mean nothing (the clip keeps turning).
- **Item 5** (`hair_ties.cs` locked `ponytail`): the load share was measured only in frames a tied guide takes substeps, and a rig asleep
  reported 0. It now keeps the last measured share: 0.987, all 10 checks pass with sleep on.
- **Tests.** Full regression 10/10 with `broad_check` (default suite 0 of 18 lingering, substep strain at most 0.25%), bust mesh suite 0
  of 8 lingering, nothing capped, `s11d_scene.cs` 6 checks, `s11e_cover.cs`, demo tour 8 checks (worst `Hair::Simulate` 36 ms, frame
  148 ms), no error lines; HairCoreTests and the Script tests pass.
- **Cost** (solo, statistical profiler, `Hair::Simulate` ms; rest / shake loop / gust loop): default table `curly` 0.128 / 4.64 / 4.04,
  `combed` 0.049 / 1.79 / 1.34, `wstraight` 0.047 / 1.74 / 1.15, `wcurly` 0.075 / 3.52 / 2.27 (S11e 0.120 / 4.67 / 4.01, 0.046 / 1.82 /
  1.34, 0.045 / 1.54 / 1.13, 0.070 / 3.32 / 2.24): flat. Bust rest `curly` / `combed` / `wstraight` / `wcurly` 0.137 / 0.052 / 0.756 (1
  guide awake at 1.4 mm/s) / 0.086. Sphere resting on `curly` 2.70 (116 awake; S11a 4.23, 98 awake), scalp sphere `combed` 0.68 (6 awake;
  S11a 1.14, 12). Tight helmet over `combed`: contact only 0.89 (22 awake), covered 0.051 (all asleep; S11e 0.78, 1 awake).

### S12b results

Per-guide latency. Tools, raw results: `hair_tools/hairS12b` (`progress.txt`; `gt_driver.py` GPU Trace with the real-time shader
profiler through Nsight Graphics' `ngfx-mcp` (stdio, `ngfx_mcp.py`), `gt_lines.py` + `gt_regions.py` stage shares from per-line
samples, `hair_nvperf.json` + `cost_driver.py` (`COST_SAMPLING`) NVPerf stalls, `workstats.py`, `exact.sh` + `cmpframes.py`
exactness A/B, `cost_queue.sh` with frozen shader snapshots).

- **What the pass waits on.** All 128 waves of a 4,096-guide groom are resident at once, one warp per SM sub-partition: nothing
  hides latency, so the pass is the slowest wave's serial instruction stream. NVPerf (few awake guides): issue 21%, fixed-latency
  dependencies 32%, instruction-cache misses 20%, memory 16%; all awake: long scoreboard 42-48% (registers at the 255 limit: spills
  to local memory; the kernel is ~120k SASS instructions). Shares of `HairSimulateRodCS` samples (curly / combed shake): banded solves
  32 / 38% (rows and contacts worked out again in the back sweep, rigid poses restored, admission gaps), frames step 17 / 24-28%
  (each frame carried three times a step), collision passes 12 / 9%, prologue 12% (curly's O(n^2) grid gather 7-15%), stretch
  passes 8 / 6%.
- **Work (new metrics `work_max`/`work_sum`).** Shake loops: every guide 15-22 parts a frame (fastest-point travel), ~24 sweeps a
  part (1 solve, 3 stretch passes + 4 collisions, 2 frames steps, guard sweeps); gusts 4 parts. The slowest guide takes up to 3 solves
  a part (contact re-solves) where the mean takes 1.
- **Changes (all exact; A/B identical in every per-step metric on head-still wind cases, capsules and the bust field, and the physics
  suite):** frames step carries each frame once and keeps it for the root sweep; `HairColliderFar` box rejection in the contact loops;
  the grid gather visits only points in neighbouring cells (packed cell keys); rest-direction fallbacks of normalizations evaluated
  only for zero-length segments (`HairSfNormalizeOrTurned`, `HairSafeNormalizeOrRest`).
- **Tried, removed:** the solve's factor in two more scratch rows (stride 13 -> 15, +10.5 MB) so the root follows die after the
  prologue: exact, no measurable gain.

`Hair::Simulate` ms, solo, statistical profiler (before / after, one launch each; shake loops vary 5-15% run to run):

| Case | before | after |
|---|---|---|
| `curly` rest / shake / gust | 0.125 / 5.15 / 4.04 | 0.120 / 3.98-4.28 / 3.93-3.96 |
| `combed` | 0.047 / 1.95 / 1.37 | 0.046 / 1.70-1.85 / 1.35 |
| `wstraight` | 0.045 / 1.70 / 1.15 | 0.044 / 1.47-1.50 / 1.11 |
| `wcurly` | 0.071 / 3.13 / 2.27 | 0.070 / 2.89-3.05 / 2.14 |
| bust mesh shake / gust: `curly`, `combed`, `wstraight`, `wcurly` | 6.45 / 5.20, 2.97 / 2.11, 3.26 / 2.78, 6.43 / 3.68 | 5.74-6.22 / 5.10-5.20, 2.93-3.33 / 2.12-2.56, 3.01-3.05 / 1.94-2.72, 6.73 / 3.66 |
| `curly` sphere resting on hair (132 awake); `combed` scalp sphere (6); bust `wstraight` rest (1) | 2.69; 0.68; 0.76 | 2.41; 0.68; 0.76 |
| `curly` 6 touching spheres shake | 12.48 | 9.65-9.98 |
| `combed` helmet tight contact rest; covered shake; loose covered shake | 0.89; 2.60; 2.44 | 0.84; 2.45-2.50; 2.15-2.27 |
| crowd near swaying | 0.718 | 0.717-0.724 |

Motion with contacts gains 5-23%; a guide's latency at rest is unchanged (one awake contact guide ~0.6 ms). From ~1 ms a hero groom
in motion: 1.5-4x (S12d's team kernel followed).

### S12c results

Covers and thin colliders. Tools, raw results: `hair_tools/hairS12c` (`progress.txt`; `s12c_cover.cs` = `s11e_cover.cs` plus a release with
the helmet still worn (`S12C_WORN`) and a hold before the release; `p_band.py` probe sessions (held states classified by
`coverdiag.py`), `p_trace.py` + `tr_cover.py` traces of a cover's guides; `s12c_thin.cs` the thin-capsule sweep; `cost_queue_c.sh`,
`tools/stage_base.sh` (S12b's shaders for A/B)). `combed` under S10g's helmet unless named; peaks over the phase: substeps (parts) /
fastest point m/s / substep strain.

- **Band cover on a tight shell (mechanism).** Two ways a band's pins left a free section between kinematic ends on opposite sides of
  the shell. (1) A guide's first run was the band only: crown points pushed out through the tight shell by contact stayed free next to
  a band point squashed into the cavity (segment through the shell: 4.9% strain, 128 parts in every frame, one guide awake). (2) The
  crown section between the root and the band's pins stayed free while the equip or the release moved the pins (trace: 0.7-1.1% on
  that section, 128 parts a frame through the release). Fix: the run starts at the first point captured or on the shell (above the
  rim, outside the cavity), continues over both, and reaches back to point 2 under the cover (`HairCoverRunTakes`, `HairCoverOnShell`,
  `HairCoverUnder`); the evaluate pass squashes the same run. A whole cover (reach 1 m) gives the same runs as before.
- **Release with the shell still on (mechanism).** Pins went to their rigid pose through the shell. Fix: while the covering collider
  is listed, a release target above the lip band's foot outside the cavity is squashed into it (`HairCoverPinEnd`); at the end those
  points are free inside, in contact. The lip band had to be included: a lip pin released to its rigid pose at the shell's edge was
  freed inside the field (9.3 m/s, 6% at the drop).

Peaks per phase (parts / fastest m/s / substep strain); before = S12b's shaders in the same build and scenario:

| Case | before | S12c |
|---|---|---|
| band, tight: equip / shake | 128 / 17.6 / 8.3%; 267 / 6.3 / 5.6% | 9 / 0.61 / 0.39%; 25 / 5.9 / 0.25% |
| band, tight: held rest | 1 guide awake, 128 parts, 4.9% | all asleep |
| band, tight: release worn / lifted after it | 128 / 20.7 / 41%; 136 / 11.8 / 37% | 7 / 0.86 / 0.25%; 6 / 0.93 / 0.19% |
| band, loose: equip / shake / release worn | 4 / 0.11 / 0.02%; 27 / 6.3 / 0.25%; 128 / 16.9 / 3.6% | 4 / 0.13 / 0.02%; 20 / 5.7 / 0.04%; 4 / 0.74 / 0.10% |
| band, loose: release lifted (S11e) | 133 / 0.91 / 1.1% | 5 / 0.47 / 0.05% |
| whole cover, tight: release worn / lifted after it | 46 / 20.7 / 12%; 144 / 14.2 / 35% | 7 / 0.86 / 0.25%; 5 / 0.93 / 0.19% |

- **Points through the shell** (guide rows in the cap's cone, helmet on): whole cover, tight, after a worn release: before 601-607 rows
  outside the shell (up to 38 mm: released through it), now 12-14 (2.4 mm); band, loose: 6 (1.9 mm) before, none now. The 1,105 rows in
  the tight shell's material are the groom's kinematic points 0-1 throughout. Released after lifting: on the groomed pose (0.06-0.07
  mm). Equip and shake of a whole cover are unchanged (tight: 9 / 0.61 / 0.39%, 25 / 5.5 / 0.23%). Captures `results/caps` (`d1_*`
  before, `d6_*`, `d7_*` after).
- **Covered shake cost.** Pinned guides always took the stretch passes' weighted path (an extra sweep to apply and a strain sweep a
  pass, though the bound cannot act below 0.1%: `bound` work 13.8 sweeps a guide a frame on the covered shake) and every solve worked
  out each pinned point's contacts (field queries inside the shell) only to drop them. Both are gone, with the same arithmetic: pinned
  guides take the direct path when the pass starts under the bound's threshold, and the solve skips a pinned point's contacts. `curly`
  covered shake, three solo launches each: before 5.96 / 5.04 / 6.90 ms, after 5.73 / 4.67 / 5.04 (the first change alone 5.19);
  `combed` loose / tight covered shake 2.48 / 2.34 before, 2.21-2.33 / 2.36-2.49 after (within the run-to-run spread). Still above the
  bare groom (`curly` 4.09, `combed` 1.82) with equal or less serial work in the slowest guide (parts, sweeps): what remains is per
  sweep, likely the shell's field queries for free points near the rim (not profiled; S12d's lanes would hide it).
- **Cost** (solo, `Hair::Simulate`): default table flat against S12b; band cover held: loose shake 2.96 -> 2.59 ms, tight 29.4 -> 2.84.
- **Segment contact (`rod_segment_contact`, option).** `s12c_thin.cs`: `combed` with 17-point (15.6 mm segments) or 33-point guides, a
  horizontal 8 cm capsule swept in 0.6 s through the hanging front of the hair to 7 cm from the head's axis, held 0.5 s, swept back.
  Segment-frames inside the capsule at frame ends / deepest / fastest point / substep strain / `Hair::Simulate` mean (frame timer):

| guides, radius | off | on | on, with the post push |
|---|---|---|---|
| 17 points, 4 mm | 2,072 / 4.0 mm / 2.0 m/s / 0.24% / 0.85 ms | 233 / 0.88 mm / 1.8 / 0.21% / 0.93 | 0 / 0 / 7.3 / 1.1% / 1.23 |
| 17 points, 8 mm | 6,646 / 8.0 / 1.8 / 0.25% / 0.95 | 614 / 0.73 / 2.1 / 0.25% / 0.95 | 0 / 0 / 16.4 / 1.1% / 1.33 |
| 33 points, 4 mm | 2,539 / 4.0 / 1.7 / 0.25% / 0.88 | 231 / 0.78 / 1.6 / 0.18% / 0.93 | |
| 33 points, 8 mm | 5,540 / 8.0 / 1.8 / 0.33% / 0.93 | 493 / 0.59 / 1.6 / 0.23% / 0.94 | |

  No point tunnels in any (the capsule goes between points). The first build (margin as the trigger, no guards) blew up (460-640 m/s):
  root segments in the head sphere were pushed by depth / s from their kinematic end. With it on: default stress suite 0 of 18
  lingering, substep strain at most 0.25%, 41 checks; bust mesh suite 0 of 8 (fields are not tested by it). Cost on the default table, same
  launch, solo: shake loops `curly` +0.4%, `combed` -4%, `wstraight` +10%, `wcurly` +11%; gusts within 3% (a segment test per capsule a
  substep; shakes vary 5-15% run to run).
  Not the default: the default suite has no capsule thin enough to need it.
- **Tests.** Full regression, bust mesh suite, scene, cover, ties and tour pass (`hair_ties.cs` is not deterministic run to run).

### S12d results

The team kernel ([The team kernel](#the-team-kernel-s12d)). Tools, raw results: `hair_tools/hairS12d` (`progress.txt`; `exact2.sh` +
`cmpdrift.py` inline/team drift on the deterministic cases, `quick.sh`, `cost_queue_d.sh` / `cost_thr.sh` / `cost_rule.sh` in-launch
A/B of `dispatch` and the team options (`make_team_variants.py`), `sumteam.py`, NVPerf `hair_nvperf.json` with local-memory counters).

- **Stages, measured in one launch against the inline kernel.** (1) Per-point phases on the group's threads, sweeps on the guide's
  thread: shakes -5..-12%, resting sphere 2.43 -> 2.05 ms, 6 touching spheres 10.9 -> 9.0. (2, 3) The stretch passes, the frames' update
  and the banded solve cooperative too: resting sphere 0.93, scalp sphere 0.47, touching 6.2, but every all-awake case +5..+33%
  (two lanes a guide: the recomputed rows, rounds and barriers cost more than they hide). So the sweeps are cooperative only in a part
  with at most `team_cooperative` guides (sweep 0/8/16/64: 8 and 16 best in motion, 16 the default; 64 best when every guide is in
  contact). (4) `team_sort` (costly/cheap bins): within 2% either way, off. `team_costly`: mixed (+30% on `combed` shake, -25% on touching),
  off.
- **Equality.** The physics suite's printed results are identical; the deterministic wind cases (capsules, bust field) agree to
  1e-5 relative in speed and deviation over the gust, integer metrics (substeps, guard parts) identical; frame-end strains at the
  1e-5 level differ by up to 3x (rounding of rigid poses the solve puts back). DXC's fast-math contraction differs between kernels, so
  bitwise equality is not reachable by restructuring alone; the inline kernel's DXIL is unchanged by the shared-text split.
- **Stalls, tried** (NVPerf): barrier 0.5 of active warps (lanes waiting on the guide threads' recurrences). Solve inputs a point ahead (a
  struct a point; S13b: DXC aliasing) and 256 threads a group were 30-100x / as slow, removed.

`Hair::Simulate` ms, solo, statistical profiler, inline / team in the same launch:

| Case | inline | team |
|---|---|---|
| `curly` rest / shake / gust | 0.120 / 4.19 / 4.00 | 0.132 / 4.02 / 3.83 |
| `combed` | 0.046 / 1.82 / 1.37 | 0.051 / 1.70 / 1.35 |
| `wstraight` | 0.045 / 1.69 / 1.12 | 0.050 / 1.58 / 1.16 |
| `wcurly` | 0.070 / 3.26 / 2.17 | 0.080 / 3.08 / 2.13 |
| bust mesh shake / gust: `curly`, `combed`, `wstraight`, `wcurly` | 6.08 / 5.73, 3.07 / 2.10, 2.82 / 1.84, 7.42 / 3.70 | 6.15 / 5.17, 2.73 / 1.85, 2.68 / 1.80, 5.54 / 3.46 |
| one awake contact guide: bust `wstraight` rest; `combed` scalp sphere (6 awake) | 0.78; 0.69 | 0.48; 0.49 |
| `curly` sphere resting on hair; 6 touching spheres shake | 2.41; 10.39 | 1.14; 8.44 (6.5-6.7 with `team_cooperative` 64) |
| `combed` helmet: tight contact rest (21 awake); loose contact shake; covered shake loose / tight | 0.85; 3.39; 2.21 / 2.52 | 0.47; 2.67; 2.01 / 2.27 |
| `curly` loose helmet in the hair (~4,000 contact guides) rest / shake; covered shake | 124 / 90; 5.29 | 40 / 32; 4.64 |
| crowd near swaying; still | 0.745; 0.042 | 0.764; 0.045 |

### S13a results

Register pressure in the rod kernels. Tools, raw results: `hair_tools/hairS13a` (`progress.txt`; `live.py`: liveness of a kernel's DXIL
(`dxc -Zi`): peak live 32-bit values, by source line, and the live set at the peaks grouped by defining line and variable;
`regions.py`; `lines_sum.py` / `spillest.py` over a GPU Trace's per-line samples; `q_var.sh`, `cmpv.py`, `ex_queue.sh`).

- **Where the registers go** (DXIL liveness; the driver caps at 255). Team kernel: peak 462 live values, in the guide thread's serial
  `HairRodSolve` (its block elimination: ~226 values of rows, neighbours' rows and contacts, factors and blocks) on top of ~240 carried
  across the whole part loop: the frame start's results only the frame's end reads (~50), the instance's, frame's and air's rows (~55),
  both root frames (38), loop counters and part state (~80). The inline kernel: 491 (solve ~200, carried ~290). The Trace (curly shake,
  all awake): 39% of samples at barriers (the two lane waves idle while guide threads sweep), long scoreboard 27% (45% of the rest), about
  half of it on lines with no memory access (spill reloads), the rest on the serial sweeps' reads (frames' update 83% long scoreboard,
  stretch passes 77%, solve 65%).
- **Changes** (team kernel; [The team kernel](#the-team-kernel-s12d) "Registers and latency"): carried state 240 -> 79 (parking, rows
  read again, group memory, compiled-out paths); peak 462 -> 328 (the solve's diagonal rows); serial sweeps read a step ahead; the
  cooperative recurrences batched. Kernel size unchanged (79k DXIL lines).
- **What paid and what did not.** Cutting the carried state alone (240 -> 83) changed nothing measurable, and the always-cooperative kernel
  compiled without the serial paths (peak 218) was no faster than the same paths chosen at run time: the compiler spills the cold
  values cheaply, and the kernel is bound by the serial sweeps' read latency, not by registers. The diagonal rows (fewer writes and no
  rigid poses put back) gave 2-3%, the reads a step ahead and the batches most of the rest. Registers stay at the cap: 4 lanes a guide
  needs <= 128 (two 256-thread groups an SM to keep 64 groups resident on 36 SMs), far below even the cooperative-only kernel.
- **Not kept / equality.** The solve's back-sweep read-ahead and the frames carried in the forward sweep broke the solver (DXC aliasing, S13b;
  S13c kept both in vector form); 256 threads a group fit one group an SM. Near-identical: integer metrics and physics identical, speeds 1e-5
  to 1e-6, frame-end micro-strains apart (the rigid poses stay as the frame start computed them; contraction moves with the code).

`Hair::Simulate` ms, team (inline in brackets), solo, statistical profiler; before = S12d (two launches), after = S13a (two):

| Case | before | after |
|---|---|---|
| `curly` rest / shake / gust | 0.132 / 3.83-4.18 / 3.79-3.81 | 0.129-0.131 / 3.50-3.78 / 3.47-3.49 |
| `combed` | 0.051 / 1.61-1.76 / 1.35 | 0.049-0.052 / 1.61-1.64 / 1.24-1.25 |
| `wstraight` | 0.050 / 1.47-1.57 / 1.16 | 0.048-0.049 / 1.40-1.54 / 1.06-1.07 |
| `wcurly` | 0.080 / 3.09-3.28 / 2.13 | 0.079-0.082 / 2.54-2.89 / 1.96 |
| gusts, inline kernel (`curly`, `combed`, `wstraight`, `wcurly`) | (3.96-4.08, 1.38, 1.12, 2.16) | (3.74-3.83, 1.32-1.34, 1.07-1.08, 2.07) |
| `curly` sphere resting on hair; `combed` scalp sphere | 1.13; 0.485 | 0.97-1.05; 0.49 |
| `curly` 6 touching spheres shake | 7.80-9.02 | 7.50-7.69 |
| bust mesh shake / gust: `curly`, `combed`, `wstraight`, `wcurly` (one launch each) | 5.64 / 4.88, 2.58 / 1.87, 2.94 / 1.78, 5.77 / 3.45 | 5.63 / 4.55, 2.38 / 1.75, 2.64 / 2.77*, 5.43 / 3.21 |
| `curly` covered shake (loose); helmet in the hair (~4,000 contact guides) rest | 4.26; 29.2 | 4.22; 28.9 |
| crowd near swaying; still | 0.763; 0.045 | 0.702; 0.043 |

NVPerf (team, `curly` gust; before / after): registers 256 / 256, local-memory load sectors 1.49M / 0.41M, store 0.61M / 0.10M.

### S13b results

Parallel schemes for the serial sweeps. Tools, raw results: `hair_tools/hairS13b` (`progress.txt`; `make_par_variants.py` + `cost_queue_p.sh`
/ `final_queue.sh` in-launch A/B of `team_parallel` / `team_cooperative`, `sumpar.py`, `sumfinal.py`; `quickcaps.sh`, `bisect.sh` + `mkvar.py`
(variant kernels from regions), `dx/lines.py` (DXIL instruction counts by source line from `-Zi` dumps); `exact2.sh` + `cmpdrift.py`).

- **What was tried.** (1) *Two ends at once* (twisted factorization) of the banded solve and both tridiagonals, on the guide's thread and a
  partner thread; (2) *in-wave cyclic reduction* of the two scalar tridiagonals, guides packed whole into waves (`team_parallel`); (3) exact
  changes to the cooperative solve (several short guides' points a wave, `HairTeamSolveTask`; the multipliers' recurrence reading the
  grandchild's stored far block).
- **Why the parallel schemes do not pay here.** The guides are short (resampled: `combed`/`wstraight` 9 points, `wcurly` 13-14, `curly` 22),
  and each recurrence step waits on a read and a few flops. Two ends halve a 7-20 step chain but add a barrier or two, the separator's two
  block rows and a second set of reads: `team_parallel` all three (cooperative parts) measured gusts 1.00, all-cooperative +4-8% over the same
  without it, bust `wstraight` one awake guide +7%, `combed` scalp sphere +25%; deleted. The in-wave reduction removes the recurrence, but with
  every guide awake the guides' rows take several rounds a wave (each a memory round trip plus log2(n) shuffle steps) where the guide threads
  run 32 guides' recurrences in lockstep: all-awake gusts +2-14%, few-awake -3..-7% (resting sphere, one awake guide) within state noise
  (the scalp sphere's run took 12 solves a part against 8). Kept as an option, off.
- **The "broken solver" of S13a and S12d, found.** Combining the three parts of (1) made the *unchanged* serial path (team kernel,
  `team_cooperative` 0) leave guides moving at the settle (`speed_max` 28 m/s, identical across builds); any two parts alone were fine,
  group-memory layout and kernel size were not it. The DXIL of the broken build has no loop phi for `HairRodSolve`'s struct-typed read-ahead
  `rodRestAhead`: `const HairGuideRodRest rodRest = rodRestAhead;` followed by `rodRestAhead = rests[...]` became an alias, so point i took
  point i + 1's rest row (bend shift, stiffness, twist). DXC turns the struct copy into a use of its source; whether it does depends on the
  rest of the kernel. The same pattern was in the frames' energy (`rodRestNext`), the frames' update (`restRowAfter`), the serial stretch
  pass (`HairGuidePoint lower = upper` with `upper` then reloaded) and this step's first block read-aheads: all now carry plain vectors
  (`HairRodRestA`/`B`/`Of`), exact. S13a's two "driver" forms and S12d's struct prefetch are this ([Traps](#traps)).
- **Equality.** Final against S13a (deterministic cases, team default): integer metrics identical, speeds and deviations 1e-5 to 1e-7
  relative, physics suite identical. `team_parallel` 3 (in-wave both): integer metrics identical, speeds 1e-5..1e-6, strains at the 1e-6
  level within 1-2%.

Cost (solo, `Hair::Simulate`, S13a's shaders against S13b's in alternate launches): within noise in every state; `team_parallel` 3 slower
with every guide awake (`curly` gust 3.46-3.50 -> 3.71, `wcurly` 1.99 -> 2.27), faster only with few awake (resting sphere 1.00 -> 0.94).

GPU Trace (`curly` shake, all awake, the default path; `lines_sum2.py`): barrier waits 38.3% -> 38.0% of samples (`HairTeamAny` alone 22-23%),
long scoreboard 21.7% -> 20.4%: the all-awake path is unchanged. Of the rest: `HairRodSolve` 4.2% (long scoreboard 50%) plus its row and
quaternion arithmetic (~8%), the serial stretch pass 3.5%, `HairColliderFar` 4.0%, the grid gather 2.2%, the frames' update 1.8% and its
rest-row stiffness reads 1.1% (95% long scoreboard).

Toward ~1 ms per hero groom in motion (gusts 1.1-4.6x that): with every guide awake the time is the serial sweeps' read latency and the
group's barriers between per-point phases (38%), not the recurrences.

### S13c results

Remaining hot spots of the team kernel. Tools, raw results: `hair_tools/hairS13c` (`progress.txt`; `q1.sh`..`q6.sh` queues of variant
snapshots in alternate solo launches, `sumq.py`; `team_regions.py` GPU Trace by phase of the part loop; `gt_run.sh`; `exq.sh` exactness
against S13b's final).

- **Where the time is** (GPU Trace, `curly` shake, all awake): 37.5% of samples at barriers, but 23% at `HairTeamAny` and 12% at the part's
  end and the frame start's barrier are the two lane waves idle while the guide threads run the serial sweeps (prologue, solve, stretch
  passes, frames' update): about 70% of the kernel's time is those sweeps' wall time, the per-point phases about 30%. Fewer or fused barriers
  between per-point phases cannot move much: the integration's one barrier a round of 128 tasks became one barrier (each thread a run of
  consecutive points from a guide's tip, its parent its own next task), measured within noise.
- **Read-aheads** (all exact in value; vector carries, [Traps](#traps)): the solve's back sweep a point ahead and both sweeps' frames carried
  (S13a's two broken forms, now working), gusts 0-2% faster; the stretch passes' and the frames' sweep from the root reading 8 points' inputs
  at once: neutral and +2-4% (more live registers, rest +8%), dropped. The sweeps are bound by their arithmetic chains as much as by reads.
- **Kept: a long guide's solve on the lanes** (`HAIR_TEAM_SOLVE_LONG`, 12 points): with any number of guides the part's points work out
  their contacts, rows and blocks on all 128 lanes and the guide threads keep only the block eliminations. The stretch passes and the frames'
  update on the lanes stayed slower with many guides (+3-23%), and short guides (`combed`, `wstraight`, 9 points) keep the serial solve
  (+4-10% on the lanes).
- **Not done: warm-started contact sets.** Re-solves are 0-13% of solves in the hero cases (`curly` gust 3%, bust `wstraight` shake 13%), 40%
  only with the helmet buried in the hair; starting from the last part's released set changes which contacts hold (a released normal is
  never taken back within a substep) for little.
- **Equality.** Final against S13b's (deterministic cases): integer metrics identical (substeps, guard parts, resolves, admissions, sleep),
  physics suite identical, speeds and deviations 1e-5 to 1e-7 relative (the cooperative solve sums a point's blocks in another order).

`Hair::Simulate` ms, solo, statistical profiler, S13b's shaders against the final in alternate launches (2-5 launches a case; shakes are
publication-driven: a launch's frames do 1.2M to 30M point sweeps, so single shake readings move +-10% and are not attributable):

| Case | S13b | S13c |
|---|---|---|
| `curly` rest / shake / gust | 0.128-0.129 / 3.30-3.70 / 3.46-3.60 | 0.128-0.132 / 3.62-3.93 / 3.30-3.33 |
| `combed`, `wstraight`, `wcurly` gust | 1.26, 1.08, 1.97 | 1.25, 1.07, 1.96 |
| `curly` 6 touching spheres shake | 7.50-8.27 | 5.03-5.80 |
| `curly` sphere resting on hair; `combed` scalp sphere | 0.99-1.02; 0.386-0.388 | 1.02; 0.386 |
| bust mesh gust: `curly`, `combed`, `wstraight`, `wcurly` | 4.49-4.61, 1.82, 1.69-2.56*, 3.20-3.23 | 4.12-4.27, 1.79, 1.98*, 2.87-2.88 |
| bust mesh shake: `curly`, `wcurly` | 5.33-6.04, 5.38-5.58 | 5.14-6.36, 4.16-4.27 |
| bust `wstraight` rest (one awake guide) | 0.434-0.439 | 0.436-0.441 |
| `curly` covered shake; helmet in the hair shake | 4.14-4.30; 25.6-30.5 | 3.83-3.91; 26.0-28.5 |
| crowd near swaying; still | 0.708; 0.044 | 0.702; 0.044 |

\* The bust `wstraight` gust's publication flake (S13a, S13b).

GPU Trace (`curly` gust, all awake; S13b's shaders against the final): kernel samples -4.6%; barrier waits 43.2% -> 29.2% of samples
(`HairTeamAny` 28.6% -> 5.1%: the lanes now work through the solve), long scoreboard 20.1% -> 29.0% (the cooperative solve's scratch rows);
the frame start (rest test, grid gather; on the guide threads) is 19% of samples and the largest serial piece left after the solve.

Toward ~1 ms per hero groom in motion (gusts, every guide awake): `curly` 3.3 ms, `combed` 1.25, `wstraight` 1.07, `wcurly` 1.96 (bust
mesh 1.8-4.3). The serial sweeps' wall time is the kernel; what is left is algorithmic: fewer parts in shakes (the 8 mm part rule, the
user's call), fewer twist iterations or stretch passes (accuracy), or a different split of the serial chains.

### S14a results

Hair in a raster frame, and the async compute prototype. Tools, raw results: `hair_tools/hairS14a` (`progress.txt`; scenario
[`hair/hair_zorah.cs`](../Scripting/Scenarios/hair/hair_zorah.cs); `cost_zorah.py` one solo launch through the states with the GPU timeline CSV
(`BASICRENDERER_GPU_TIMELINE_PATH`) and an in-launch `async` off/on A/B; `tl.py`, `sumab.py` frame spans and pass placement from it;
`gt_zorah.py` GPU Trace; `zorah_nvperf.json`).

- **Scenario.** Zorah (`SARP_TEXTURE_FEEDBACK_FORCE_MIP=4`, `clodLodErrorPixels` 3, scene sun only, path tracing off), an eye-level view in
  the garden court, sphere heads 1.8 m ahead with `curly`, `wcurly`, `combed` (or `curly` alone), every guide simulated, hair_stress's
  controls; states `nohair`, `static` (sim off), `rest`, `shake` (+-40 degrees, 3 Hz), `gust` (12 m/s +-60%). 8.0 GB VRAM without hair,
  8.8-8.9 GB with (default `HairCapacities`, 872 MB pooled); no feature had to be turned off. The frame is 19 ms without hair (above the
  8-16 ms aim; deferred shading alone 6.6 ms), so no heavier preset was run.
- **The frame is one dependency chain.** GPU-timestamp spans: graphics busy 7.5 ms, compute 11.0, both at once 0.4. Every hair pass already
  runs on the compute queue (`ExternalPassDesc::Compute`), so "moving the sim to async compute" is not a queue change: in line, the culling
  waits behind Select..Evaluate, and before the first pass that reads the hair (Hair::Classify, 4.8 ms into the frame without hair) the
  only other work is CLod culling (0.8 ms, compute) and the cluster rasterizers that wait for it.
- **Sim and Evaluate fill the register file.** NVPerf (3 grooms, gust): Simulate 6.2 ms, SM active 93%, warps 16% of peak, issue 15%;
  Evaluate of simulated grooms 3.2 ms, warps 15%, issue 39%; Grid 0.4 ms, issue 3%. GPU Trace: during Simulate the compute register file is
  100% allocated (65,536 of 65,536 registers a SM: 2 groups of 128 threads at 256 registers) with 39 of 48 warp slots empty; Evaluate
  85-93% (about 4 groups of 64 threads, ~230 registers). Nothing else can be resident while they run, whatever the queue.
- **Async prototype** (`hair.sim {async}`, [Passes](#passes)): the culling starts at 0.2 ms instead of after Evaluate but stretches until the
  hair group ends (`gust` 0.8 -> 10.0 ms). No queue priority below NORMAL in D3D12; HIGH for the renderer's queues changed nothing (no preemption).

Frame span (first to last GPU timestamp, mean of 160-260 frames, +-0.01-0.05 ms; shake +-0.3-0.65), `async` off / on in the same launch,
and the hair's cost over `nohair`:

| State | 3 grooms off | on | cost off / on | 1 groom (`curly`) off | on | cost off / on |
|---|---|---|---|---|---|---|
| nohair | 19.01 | 19.02 | | 19.27 | 19.19 | |
| static | 21.26 | 21.41 | 2.25 / 2.39 | 19.90 | 19.94 | 0.62 / 0.75 |
| rest | 24.43 | 24.10 | 5.42 / 5.08 | 21.72 | 21.22 | 2.44 / 2.03 |
| shake | 30.64 | 32.03 | 11.6 / 13.0 | 24.95 | 25.71 | 5.68 / 6.52 |
| gust | 29.99 | 29.91 | 11.0 / 10.9 | 24.24 | 23.81 | 4.97 / 4.61 |

A second launch (renderer queues HIGH) gave the same; `Hair::Simulate` is 2-5% slower async and shake worse async in every launch.

**Conclusion** (revised by [S14b](#s14b-results)): the sim's and Evaluate's groups held the register file; the window before Hair::Classify is
short (~5 ms without hair), so moving Hair::Raster later or evaluating fewer strands is the other lever.

### S14b results

Register allocation of the hair kernels, and what crosses an occupancy step. Tools, raw results: `hair_tools/hairS14b` (`progress.txt`;
`gt_regs.py`: registers a thread from a GPU Trace's register-allocation and active-group metrics over a pass's marker; `gt_queues.py`:
the dispatches on every queue during a pass; `gt_stalls.py`; `cost_zorah.py` with `COST_MODES`, `summodes.py`; `dump_check.py`/`dump_cmp.py`).

- **No per-line register data** from Nsight's MCP server (samples and DXIL only; the Graphics Debugger capture exits): the allocation is GPU
  Trace's `tpc__sm_rf_registers_allocated` over `tpc__ctas_active`, the live ranges DXIL's (`live.py`).
- **Evaluate.** One kernel held both paths at 240 registers (3.4 groups an SM); its peak was guided interpolation's field queries (DXIL 265
  against 191 without). Split by a compile-time flag ([Evaluation and the strand pool](#evaluation-and-the-strand-pool)): `HairEvaluateCS`
  **125 registers** (6.2-7.5 groups an SM), `HairEvaluatePgiCS` 237. Same text, exact. The rigid path (no simulation) ran 0.35 -> 0.46 ms
  (`curly`) at the new occupancy (a groupshared pad that lowers occupancy restored it; the simulated path lost 5-10% with the pad), so a
  frame that simulates nothing takes the guided kernel; a frame mixing simulated and rigid instances keeps the rigid ones' cost.
- **Simulate (team kernel), probed** (kernels with phases compiled out, allocation measured; not kept): 255 as is; without the serial solve
  255; without any solve, serial stretch or frames 254; frame start and end only 249; frame start alone 248; it without the grid gather 256,
  without the broad phase 240, without the rest test 256, without all three and covers 168. No phase sets the allocation (S16a: the probes kept the kernel's 31 KiB of group memory, which sets a 2-group budget): every phase,
  the prologue included, sits at the cap, so crossing 168 means splitting the frame into many small kernels with the part loop's state in
  memory (15-22 parts a frame in shakes); [S15a](#s15a-results) did it per phase: each kernel is still at 208-256. The inline kernel (64 threads per 64 guides) is 244 registers.
- **Why async still waits.** With three grooms the inline kernel's groups (3.8 an SM) hold 85% of the register file and the culling's first
  indirect dispatch runs 11.5 ms beside it: the footprint is groups x threads x registers.
- **Leads.** The grid gather is 85% of the frame start's time (1.6 -> 0.26 ms traced without it); the rigid evaluate path's strided writes.

`Hair::Evaluate` ms, solo, statistical profiler, the S14a kernel against the split in the same launch (gusts; rest the same):

| Groom | S14a kernel | `HairEvaluateCS` |
|---|---|---|
| `curly`, `combed`, `wstraight`, `wcurly` | 0.935, 0.132, 0.326, 1.838 | 0.903, 0.127, 0.308, 1.794 |
| bust mesh (guided, `HairEvaluatePgiCS` both): `curly`, `wstraight` | 1.181, 0.691 | 1.181, 0.693 |

Zorah, final build, 3 grooms (span ms, async off / on): rest 24.23 / 23.66, shake 30.59 / 30.16, gust 29.79 / 29.32 (S14a: 24.43 / 24.10,
30.64 / 32.03, 29.99 / 29.91). Async now gains in every simulated state, -0.3 to -0.6 ms, shakes included (S14a: +0.8 to +1.4):
Evaluate in async with the S14a kernel stretched to 4.75 ms in shakes, the split kernel 3.42.

### S15a results

The split kernels ([The split kernels (S15a)](#the-split-kernels-s15a)). Tools, raw results: `hair_tools/hairS15a` (`gen_split.py` makes
`hairSimulateSplit.hlsli` from the team loop; `gt_actions.py` + `sumact.py` registers a dispatch; `cost_zorah.py` with `COST_MODES`).
Exact against the team kernel (integer metrics identical, `curly` bitwise, physics identical). Registers (allocated, `curly` gust):
`BeginStart` 248, `Solve` 232, `Tail` 248, `Finish` ~255, `End` 115, so 1.5-1.7 groups an SM as the team kernel (S16a: set by group
memory). Dropped: four part kernels a round over every group (+8-20%), 64 threads a group (one a guide), 512 threads. Kept: three fused part
kernels, GPU-built group lists and indirect arguments, adaptive rounds (rest +0.01-0.02 ms). It does not beat `team` in Zorah: with three
grooms each kernel runs ~2.7 waves of 72 resident groups and drains (`Hair::Simulate` 7.43 against 6.07 ms, gust, async off); async gains
more for it (-0.7..-1.1 ms against -0.5), not enough. Default stays `team`.

### S15b results

The split kernels' frame as a D3D12 work graph (deleted in S16a with its core extension point): exact, 1.5-2x the team kernel, all of it the
`globallycoherent` UAVs a part's records need (`curly` gust 3.32 team / 3.60 split /
6.32 graph ms); the driver specializes on root-constant values ([Traps](#traps)). Tools: `hair_tools/hairS15b`.

### S16a results

The work graph deleted; why the hair kernels are allocated far above their DXIL peak; an attempt to lower the split kernels'
allocation. Tools, raw results: `hair_tools/hairS16a` (`progress.txt`; `probe/`: probe shaders `src/hairRegProbeReal.hlsl` and
`src/hairRegProbe.hlsl`, lists `p1.txt`-`p8.txt`, `dxil_peaks2.sh`; `gt_probe.sh` (one GPU Trace of a probe list, allocation per dispatch);
`lds.py` (a kernel's group memory from its DXIL); `tools/dxil_all.sh`; `gd_sass.py`).

- **Deletion** of the graph path and its core extension point (kernels' DXIL byte-identical). **No SASS** from the elevated Nsight run
  (Graphics Capture exits during device setup; GPU Trace's MCP data has no SASS): the cause was found by probes gated on memory.
- **Cause: group memory sets the budget.** With *G* bytes of group memory the driver aims at floor(48 KiB / *G*) groups an SM and fills the
  register file at that occupancy. The split passes phase (DXIL peak 120) at 128 threads: 9.9-12.0 KiB 126 registers, 12.5-16 KiB 160,
  17 KiB 248, step for step; 13.6 KiB plus 4 KiB of unused group memory 160 -> 248. Code needing more than the budget gets more (the
  frame start at 10.9 KiB: 240). Simple kernels need little and stay there (accumulators 76 at 32 KiB). Every hair phase was measured
  inside its kernel's 15-31 KiB, hence S15b's "40-120 above DXIL".
- **What fills the budget**: independent straight-line loads are all issued first (40 unrolled record-word copies 48 registers / DXIL 6, in a
  loop 16); the mesh field's unrolled corner samples and Newton steps (collisions 160, without field code 136); the collider copy (70 / 53).
- **Lowering the split kernels' allocation** (kept only as a measurement): the frame's fields, then the part's pose, root and drag, read
  from the group's record in memory through function-like macros (`gsT_Base(slot)`; the team kernel's DXIL unchanged), the solve kernels
  without the collision counters, in-wave passes compiled out: group memory `Tail` 21.1 -> 10.9 KiB, allocation `Tail` 248 -> 128,
  `BeginStart` 248 -> 240 (its need), `End` 112 -> 67. Exact (integer metrics identical, speeds 1e-5, physics identical), but slower
  in Zorah at every budget, with the team kernel in the same launch as the reference (`Hair::Simulate` ms, 3 grooms, async off, gust):

| Split kernels | registers (`Tail`) | split | team | split - team |
|---|---|---|---|---|
| S15a layout (kept; final run) | 248 | 7.67 | 6.40 | +1.27 |
| record for the part's fields only, 16.7 KiB | 248 | 7.29 | 6.16 | +1.13 |
| hot fields in group memory, 14.7 KiB | 160 | 7.69 | 6.10 | +1.59 |
| base, count, pins, mask in group memory, 12.1 KiB | 128 | 8.25 | 6.30 | +1.95 |
| all in the record, 10.9 KiB | 128 | 8.20 | 6.31 | +1.89 |

  The same registers give the same time whether fields are in group memory or the record (rows 1-2, 4-5); fewer registers are slower even
  with 4 groups an SM resident (192 groups: 1.3 waves instead of 2.7). Shakes and async on the same order. So the driver's choice of
  registers over residency is the faster one for these kernels (serial sweeps on guide threads), and the rewrite was reverted.
- **Team and inline kernels.** Nothing to apply: the team kernel needs more than 255 (DXIL 328-341, 31 KiB group memory), so no group
  memory cut changes its 2 groups; the inline kernel (5.9 KiB, 244) is bound by its code. Unchanged.

Final build (the deletion only; kernels as S15a), Zorah frame span ms (mean of 160-260 frames), `async` off / on, team and split in one
launch (`cost_zorah.py`, `COST_MODES`); in brackets `Hair::Simulate` with async off:

| State | 3 grooms team | 3 grooms split | 1 groom team | 1 groom split |
|---|---|---|---|---|
| rest | 24.53 / 24.03 (0.70) | 24.59 / 24.48 (0.81) | 22.02 / 21.68 (0.70) | 22.14 / 21.57 (0.79) |
| shake | 30.97 / 30.66 (6.65) | 32.10 / 31.82 (7.69) | 25.37 / 25.23 (3.49) | 25.82 / 26.02 (3.99) |
| gust | 30.07 / 30.00 (6.40) | 31.22 / 30.36 (7.67) | 24.71 / 24.41 (3.32) | 24.89 / 24.78 (3.70) |

Solo `Hair::Simulate` ms, team / split (gust): `curly` 3.40 / 3.74, `combed` 1.26 / 1.27, `wstraight` 1.07 / 1.17, `wcurly` 1.97 / 2.01;
rest +0.01-0.02 ms split. Split is slower than team in every simulated state, async off or on; `team` stays the default.

Tests (final build, `broad_check` on; `team` async off, `split` async off, `team` async on): full regression 10/10 each (`hair_sim_lod`'s "dollying away, the level never rises" failed in both two-slot `team` runs and passed on its solo rerun, the known flake), physics, bust mesh suite 35 checks, `s11d_scene.cs` 6, `s11e_cover.cs`, `hair_ties.cs` 3 x 10, demo tour 8; HairCore, Script and OpenRenderGraph persistent tests pass. Exactness of the measured rewrite (against `team`): integer metrics identical, physics identical.

### S16b results

The serial chain of the team kernel: a work model of each guide's parts, then what shortens it. Tools, raw results: `hair_tools/hairS16b`
(`progress.txt`; `work.py`, `crit.py`, `halves.py`, `turns.py` over per-part records of a measurement build (each guide's thread wrote, per part,
its solves, re-solves, stretch passes, bound trials, frames steps, line-search sweeps, the frames steps' turns and the passes' strains into
`Hair.SimTrace`; removed); `subreg.py`, `toplines.py` over GPU Traces; `ab.py` in-launch A/B tables; `q1.sh`-`q4.sh`).

- **Work model.** Per part every guide takes one solve, three serial stretch passes (two sweeps each), two frames steps (two sweeps each) and
  four collision passes on the lanes; shakes take 7-16 parts a frame, gusts 4. A group runs its parts in step, so its time is the sum over its
  parts of the slowest guide's chain, and the kernel the slowest group's; but that is within 0-10% of the single slowest guide's chain in
  every case (groups of 32 would gain nothing). What the slowest guide adds is extra work, not more parts: per part it takes 1.5-2.2 solves
  (mean 1.00-1.05: contact re-solves), 2-3.9 frames steps (mean 2-2.7) and 0.4-1.3 bound trials (mean 0.01-0.1). GPU Trace (`curly` /
  `wcurly` gust, `combed` shake): frame start 19 / 22 / 6% (the grid gather most of it), solve 37-45% (`curly`: rows on the lanes 11%,
  block elimination 10%, back sweep 4%, moves 9%), collision and stretch passes 12-16%, frames 6-9%, the part-end strain measure 5-6%, the
  per-point phases ~14%. A solve costs about eight stretch passes or frames steps, so the slowest guide's re-solves are the largest term
  left (6-9% of a gust each).
- **Kept (exact): the grid gather over the lanes** ([The team kernel](#the-team-kernel-s12d)). Against the team kernel before (deterministic
  cases): integer metrics identical, `curly` bitwise, speeds 1e-5, physics suite identical. In-launch A/B (`Hair::Simulate`, without / with):
  `wcurly` gust 2.01 / 1.84 ms, bust `curly` shake 5.77 / 5.23, bust `combed` shake 3.14 / 2.81, bust `wstraight` one awake guide 0.45 / 0.41,
  others within noise; rest +3-4 us (the eligibility reads and two barriers).
- **Kept (exact, flat): the frames' root sweep reads each rest row's stiffness a step ahead as the raw value** (`HairRodStiffness`'s
  0-means-1 where it is used); its load had been the kernel's most stalled line.
- **Measured, kept off (result-changing; options since S16c, `rod_frames_settle`, `rod_stretch_skip`):** ending the frames' update after a step under 3e-3 rad (Newton's next step was at most 2e-4 rad,
  under 2.5e-5 on `curly`/`combed`), and leaving out a stretch pass after the first while the guide's strain after its last pass was under
  2e-5 (rounding level: passes 2 and 3 start at p50 2e-6-7e-6) and no collision moved it. Mean work fell 40-60% (stretch passes 3 -> 1.1, frames
  steps 2 -> 1-1.7 a part), but the slowest guide's chain only 5-20% and `Hair::Simulate` 3-6% in gusts and touching spheres, within noise in
  shakes: the slowest guides are the contact and large-turn guides neither rule applies to. The per-guide early-outs this model favours
  are those on the slowest guide.
- **Left in the chain:** re-solves (a released or admitted contact re-solves the whole guide; reusing the unchanged prefix of the factor
  needs the moves applied only after the release decision and two more scratch rows), the solve's rows and contacts worked out again in its
  back sweep (13 rows a point to keep them), the 8 mm part rule (shakes; the user's call).

`Hair::Simulate` ms, solo, statistical profiler, S16a's shaders against S16b's in alternate launches (two each for the default set, one for the
rest; split in S16b's launches). Shakes move 5-15% from launch to launch (frames with and without a step); the in-launch A/B above is the
finer measure:

| Case | S16a | S16b | split (S16b) |
|---|---|---|---|
| `curly` rest / shake / gust | 0.129-0.131 / 3.61-3.68 / 3.31 | 0.133 / 3.79-4.07 / 3.31-3.35 | 0.140 / 4.33 / 3.67 |
| `combed` | 0.049 / 1.43-1.60 / 1.24-1.25 | 0.052-0.053 / 1.40-1.61 / 1.26-1.27 | 0.071 / 1.90 / 1.26 |
| `wstraight` | 0.048 / 1.24-1.32 / 1.05-1.06 | 0.051-0.052 / 1.45-1.52 / 1.06-1.07 | 0.069 / 1.81 / 1.16 |
| `wcurly` | 0.079-0.080 / 2.25-2.50 / 1.95 | 0.083 / 2.31-2.70 / 1.79-1.80 | 0.095 / 2.76 / 1.90 |
| bust mesh shake / gust: `curly`, `combed`, `wstraight`, `wcurly` (one launch) | 5.57 / 4.10, 2.71 / 1.99, 2.52 / 2.05, 4.56 / 2.88 | 5.46 / 4.18, 2.61 / 1.74, 2.56 / 2.09, 4.16 / 2.66 | |
| `curly` sphere resting on hair; `combed` scalp sphere; bust `wstraight` rest (one awake) | 1.04; 0.386; 0.436 | 0.77; 0.358; 0.413 | |
| `curly` 6 touching spheres shake | 5.65 | 5.68 | |
| `combed` helmet: tight contact rest; contact shake loose / tight; covered shake loose / tight | 0.436; 2.87 / 3.13; 1.77 / 2.01 | 0.406; 2.80 / 2.77; 1.87 / 1.90 | |
| crowd near swaying | 0.705 | 0.699 | |

Zorah (3 grooms, span ms, `async` off / on; `Hair::Simulate` async off in brackets): S16a's shaders / S16b's, team: rest 25.03 / 23.91 (0.72) against 24.34 / 23.99 (0.50), shake 30.80 / 30.71 (6.34)
against 30.91 / 30.37 (6.33), gust 30.19 / 29.59 (6.35) against 29.92 / 29.22 (6.11); S16b split: rest 24.32 / 24.03 (0.59), shake 31.88 / 31.77
(7.49), gust 31.29 / 30.27 (7.37). `team` stays the default.

Validation (Tier E, exact changes): the final tree against S16a's (deterministic cases) has integer metrics identical, `curly` bitwise,
speeds 1e-6 to 1e-5 (largest 1e-4), physics suite identical, team and split. The regression, bust mesh suite, scene, cover, ties and tour
also ran (team and split, async off) and pass but for `hair_sim_lod`'s known "dollying away" flake under two slots.

### S16c results

Guides sorted into the team kernel's groups by expected cost ([The team kernel](#the-team-kernel-s12d), `team_order`), longest-first group
order, and S16b's two early-outs as options. Tools, raw results: `hair_tools/hairS16c` (`progress.txt`; `pred.py` + `predsum.py` predictor
study over per-guide work records of a measurement build, `sched.py` group start/end logs, `gt_occ.py` resident groups over time from a GPU
Trace, `cost_zorah.py` with `COST_MODES`, `summodes.py`, `s9_crowd.py`, `exact2.sh` + `cmpdrift.py`).

- **Predictor.** Frame N's work against N+1's, per guide (Spearman): gusts 0.88-1.0, shakes 0.33-0.76 (frames alternate part counts; every
  guide shares the root's motion, max/mean work 1.2-1.4, so there is little to sort). Sorting by a key shrinks the sum over groups of each
  group's slowest guide (the multi-wave cost) in gusts to 0.87 (`curly`), 0.74 (`combed`), 0.75 (`wcurly`) of rank order with the serial-chain
  key (8 a solve, 1 a pass, frames step or bound trial, 2 a part, times points; oracle 0.83 / 0.69 / 0.75), against 0.94 / 0.73 / 0.77 with
  sweeps x points; shakes 0.89-0.97.
- **How groups are scheduled** (start and end logged): the first 72 to start are ids 0-71, then roughly id order; longest-first group order
  gained nothing over the sort alone and was deleted.
- **Occupancy over time** (GPU Trace, `Hair::Simulate` in 16-24 slices, gust, async off). One groom (64 groups, all resident): rank order 8.8
  ms, 89% of the register file to 62% of the pass, then 78%, the last sixteenth 49%; sorted 9.6-9.9 ms, full to 60%, then 78, 61, 28 and 3% over
  the last fifth: cheap groups do leave early, but the group of the 64 costliest guides runs longer (its parts stay many-guide: serial sweeps
  and full task lists to the end, where in rank order a heavy guide finishes its parts alone and cooperatively). Three grooms (2.7 waves):
  100% to ~80% of the pass in every mode; the pass 16.9-17.1 ms rank order, 15.9-17.0 sorted.
- **Options** (`rod_frames_settle`, `rod_stretch_skip`, S16b's code): with the sort a further -0.3 ms in the three-groom gust and -7% in the
  crowd; quality as S16b measured (the step after a settled one at most 2e-4 rad; skipped passes start at strain p50 2e-6-7e-6).

Zorah frame span ms, `async` off / on (`Hair::Simulate` async off / on), in-launch modes (rank order, sorted, sorted with both options):

| State | 3 grooms rank order | sorted | sorted + options | 1 groom (`curly`) rank order | sorted | sorted + options |
|---|---|---|---|---|---|---|
| rest | 24.09 / 23.94 | 23.90 / 23.94 | 24.34 / 23.89 | 21.67 / 21.22 | 21.69 / 21.20 | 21.64 / 21.22 |
| shake (+-0.5) | 31.01 / 30.43 (6.39) | 30.73 / 30.36 (6.12) | 30.67 / 30.35 (6.09) | 25.19 / 24.78 (3.28) | 25.29 / 24.83 (3.40) | 25.23 / 24.89 (3.46) |
| gust | 29.85 / 29.61 (6.09 / 6.22) | 29.49 / 29.14 (5.72 / 5.89) | 29.15 / 28.87 (5.41 / 5.58) | 24.30 / 23.88 (3.19 / 3.33) | 24.58 / 24.01 (3.33 / 3.54) | 24.53 / 23.83 (3.18 / 3.38) |

Rest `Hair::Simulate` moves 0.25-0.9 ms from mode to mode in every launch (noise), and modes that cannot differ (no hair) differ by up to 0.3 ms
span. Crowd near (26 instances, 2,006 guides, one wave), `Hair::Simulate`: 0.700 rank order, 0.681 sorted, 0.636 with the options. Solo single
groom (in-launch, rank order / sorted): rest +18 us (the sort pass), gusts `curly` 3.34 / 3.55, `combed` 1.27 / 1.36, `wstraight` 1.08 / 1.13,
`wcurly` 1.81 / 2.14 ms. The sort pays only when the groups outnumber what the GPU holds (three grooms -0.4 / -0.5 ms, crowd -3%) and costs a
single hero groom 0.1-0.3 ms of frame even with async (S16d made it automatic).

Validation. Tier E for the sort (integer metrics identical, speeds and deviations 1e-6..1e-5, physics identical; split with the order bitwise
to team with it); Tier S for each option (physics 24/24, stress 41/41).

### S16d results

Smaller groups for the sorted costliest guides, then the sort made automatic and S16b's two early-outs on by default. Tools, raw results:
`hair_tools/hairS16d` (`progress.txt`; `mkheavy.py` variant files, `q1.sh`-`q4.sh`, `regress.ps1` now splits `-Only a,b` given through `-File`).

- **Heavy groups (measured, deleted).** The CPU laid each sorted instance's first slots (its costliest guides) out in groups of 8, 16 or 32
  (64, 128, 256 or 512 slots) through `HairSimGroup.count`, no shader change. Exact (integer metrics identical, speeds 1e-6..1e-5, team and
  split). Solo gusts, `Hair::Simulate` ms, rank order / sorted / best heavy layout (in-launch): `curly` 3.33 / 3.77 / 3.41 (32 x 128; 3.44
  vs 3.46 rank order at 32 x 512 in a second launch), `combed` 1.27 / 1.40 / 1.18, `wstraight` 1.08 / 1.12 / 1.00, `wcurly` 1.80 / 2.12 /
  1.88 (1.83 / 1.91-1.96 in the second launch): the single-groom loss falls from 4-18% to 0-6% but `wcurly` stays 4-6% slower in every layout.
  GPU Trace (Zorah `curly` gust, 20 slices): rank order 9.2 ms, sorted 9.6, 16 x 128 9.6: the 70 groups fill the SMs (97%) early, the tail is
  unchanged. Three grooms (192 groups): no gain over the plain sort (gust 29.26-29.33 against 29.40). Crowd near (52 groups): 0.78-0.79 ms
  against 0.69 (the extra groups pass the 72 resident). Shakes within their 5-15% noise.
- **Automatic sort.** `team_order` `auto` (default): sorted in a frame whose simulate dispatch has more groups than the GPU holds at once,
  2 an SM times the SMs from D3D12's `TotalLaneCount` / 128 (72 here, logged), else rank order (S16c's measurements: sorted wins only
  past that). `rod_frames_settle` and `rod_stretch_skip` default on and act only in sorted frames (per frame on the CPU; one dispatch),
  so a single groom's or the crowd's results are those of S16c's defaults.

Old defaults (rank order, no early-outs) against new, in-launch, `Hair::Simulate` ms (Zorah: frame span ms, `Hair::Simulate` in brackets):

| Case | old | new |
|---|---|---|
| default table gust `curly`, `combed`, `wstraight`, `wcurly` | 3.37, 1.27, 1.08, 1.82 | 3.39, 1.27, 1.08, 1.82 (same path) |
| bust mesh gust, same grooms | 4.13, 1.79, 1.93, 2.68 | 4.10, 1.77, 1.94, 2.68 |
| `curly` resting sphere; `combed` scalp sphere; 6 touching spheres shake | 0.733; 0.413; 5.14 | 0.737; 0.354; 5.51 (shake noise) |
| crowd near swaying / still (52 groups, unsorted) | 0.709 / 0.050 | 0.707 / 0.050 |
| Zorah 1 groom gust, async off / on (64 groups) | 24.79 (3.20) / 24.36 | 24.81 (3.20) / 24.41 |
| Zorah 3 grooms gust, async off / on (192 groups, sorted) | 30.49 (6.36) / 30.12 (6.90) | 30.09 (6.11) / 29.74 (6.30) |

Rests and shakes move within noise; the crowd keeps rank order (S16c's -3% sorted is given up by the rule).

Validation. Tier E for the heavy layouts and for `auto` on one groom (unsorted: integer metrics identical, `curly` bitwise). Tier S for the
options as they now run (forced sorting, `team_order` 1): physics 24/24, stress 41/41, bust mesh suite 35 checks.
Tier R on the final defaults (async off): regression 10/10, bust mesh suite, scene, cover, ties 3 x 10, tour 8; no error lines.

### S17a results

**Symptom** (user): in `hair_zorah.cs`'s three-groom view (curly, wcurly, combed at 1.8 m, 2560x1600), parts of the hair vanished
for a frame or more; where they vanished the black sphere head showed through ("went black").

**Cause: the strand pool overflowed, and which clusters were dropped changed every frame.** The view asks for 4.52 million pool
rows (curly 20,000 strands and wcurly 50,000 at 65 rows, combed at 33) against 4,194,304. `Hair::Select` is one dispatch per
instance with no barrier between them, and a cluster takes its rows by atomic add, so the clusters past the capacity were
whichever lost the race that frame: 103-260 of 2,048 clusters dropped every frame, `clusters_visible` 1,604-1,945,
`pixels_resolved` 99k-109k with the camera and hair still. Mostly the combed groom (dispatched last), sometimes wcurly; at times
almost all of combed went in one frame. Ruled out by the same measurements: it shows with simulation off (static), async on and
off, team, inline and unsorted dispatch alike, so not simulation, the queue or the S14b/S16 kernels; no NaN (no black hair pixel
in any capture); `segment_pixels` 8 (2.67M rows, fits) removed it with nothing else changed.

**Fix** (selection, [Selection](#selection) step 6): counting dispatches before the selecting ones add up the rows asked for;
when that passes the pool every cluster's detail is scaled by one factor so the frame fits whole (`pool_demand`, `pool_budget`).
Zorah three grooms: budget 0.884, 4.08M rows, all 2,048 clusters every frame, `overflow_clusters` 0, `pixels_resolved`
108.5k-109.1k still (100k-115k shaking); consecutive captures differ only by noise (largest per-head mean difference 1.5
against 2.6-6.8 with up to 3,089 changed pixels before). Cost (one solo launch, async off/on, ms frame): static 21.57/21.61,
rest 24.57/24.11, shake 30.83/30.53, gust 29.53/29.18, against S16d's 21.70/21.98, 24.68/24.43, 31.38/31.36, 30.30/29.96;
`Hair::Select` +0.01 ms. Grooms that fit are unchanged (`hair_single`, `hair_lod_sweep` both ways, `hair_crowd`: same
selection, pass). Not budgeted, still drop by the race when full: the visible-cluster list (65,535) and the shadow view's
pool (1,048,576 rows, [Shadow casting](#shadow-casting)). Tools: `hair_tools/hairS17a` (`live.py`, `capdiff.py`).

### S17b results

**Audit** of `current` (the fast solver before S17c): 0.21-0.48x rod in motion, more than rod at rest (no rest test); sag p95 5-29 mm
(rod <= 0.6), stretch peaks 10-40%, motion 0.7-2.7x rod's, settles in 1.4-2.1 s, strands inside the head; `hair.sim solver current`
turned tiers off (full grids everywhere).

**Per-groom selection** ([Choosing a solver per groom](#choosing-a-solver-per-groom-s17b)): CPU only; rod-only scenes exact; the
per-groom instance bitwise equal to `hair.sim solver current`. Tools: `hair_tools/hairS17b`.

### S17c results

Rename (`current` accepted), the groom's material, pins, locked ties, covers, covered guides, rest test: fast at rest 0.62 -> 0.11 ms (curly),
every guide on the rest path; helmet on fast 0.43-0.51 ms against rod's 1.3-2.3. Tier E exact. Tools: `hair_tools/hairS17c`.

### S17d results

Symmetric bend sweep, three stretch passes, length pass, Coulomb friction, 1% clamp, frame velocity, CPU reference (superseded in part by
S17d2-S17f; costs in their tables). Stretch peaks 26% (curly drop) -> 1.00% everywhere; motion 0.74-1.14x S17c's; in motion 0.31-0.55x rod.
Locked ponytail 14/14, helmet and mixed scene pass; Tier E exact. Tools: `hair_tools/hairS17d`.

### S17d2 results

The fast solver's bend solved exactly ([The fast solver](#the-fast-solver)). Candidates on the CPU reference (`HAIR_FAST_STUDY=3`; 10 cm
cantilever, static deflection over the rod's at 4 / 8 / 16 / 32 / 64 segments, physics fibre; CPU ns a point a substep for the bend):

| bend | deflection / rod | first frequency / rod | CPU ns |
|---|---|---|---|
| S17d's symmetric sweep (factor 2) | 1.03 / 1.71 / 15 / 51 / 47 (creeping at 32+) | 0.99 / 0.76 / 0.25 / no ring | 96 |
| 2, 4, 8, 16 sweeps | floor halves per doubling, overshoots coarse guides (16 sweeps: 0.06 at 4, 1.0 at 16, 51 at 64) | 16 sweeps 3.9x at 4 | 190-1,500 |
| Chebyshev (Wang 2015), rho 0.9 / 0.99 / 0.999, 4 or 16 sweeps | 0.9: as more sweeps; 0.99+: unstable (negative, creeping) | 0.99 x16: 11x at 4 | 1,500 (x16) |
| long-range constraints to ancestors 2, 4 .. 32 | 0.42 / 0.21 / 0.20 / 0.36 / 0.99 (adds stiffness) | 1.0-2.2x | 480 |
| **direct (factor 1)** | **1.000 at every resolution** (default material 1.001-1.011) | **1.000** | **83** |

The direct solve is the rod's bend without twist (deflection and frequency to three decimals). A plain block LDL^T in float blew up past ~48 segments: the Cholesky form fixed it (Traps). GPU deflection fast / rod 0.98-1.00 at 8-64 segments (S17d 2.2-84); curly release drift p95 26.9 -> 15.0 mm, settle curly 1.2-1.5 s. Cheaper substitutions in Cholesky form are S17h's. Tools: `hair_tools/hairS17d2`.

### S17e results

The fast solver's sag-free rest state ([The fast solver](#the-fast-solver)). CPU study (`HAIR_FAST_STUDY=4`, `HAIR_FAST_STUDY_HAIR_DIR` for
the Yuksel models): release drift p95 with the fit 0.07-0.18 mm on the six stress grooms (17-56 mm without), pull on or off; the choices
against it are in the bullet. GPU, default stress suite on fast (78/78), release drift p95 straight / wavy / curly 16.4 / 16.0 / 15.0 ->
**0.079 / 0.080 / 0.086 mm** (rod 0.1, max 0.3); motion 0.90-1.46x S17d2's (now from the groomed shape), 0.95-2.64x rod's; settle
1.2-2.05 s (rod 0.5-1.97); every case settled. Locked ponytail on fast `tie_load_share` 0.80 -> 0.997 (1.000 pull off); `hair_ties.cs`
and the mixed scene now hold fast to the rod's 0.15. Physics suite 28/28 (fast / rod deflection 0.98 / 1.00 / 1.00 / 1.00: the fit
stiffens the cantilever as the rod's inverse does); helmet on fast passes; mixed per-groom scene 13/13. Tier E: rod-only scenes'
integer metrics identical (float medians within 6e-4).

**The shape pull stays at 0.01 for fast** (0.05 and off move more, settle later and leave motion; `HAIR_STRESS_FAST_PULL` sets it). Tools: `hair_tools/hairS17e`.

### S17f results

The rod's integration and air for the fast solver ([The fast solver](#the-fast-solver)). **Rod DXIL:** S17e had changed the inline rod
kernel (41 instructions of control flow, no arithmetic; Traps); fixed. Team and split kernels byte-identical to S17d2, inline equal up to
renaming and phi order (`wl.py`). S17e's float drift (up to 6e-4) is run noise: pairs with unchanged rod code drift as much, curly is bitwise.
CPU: gust on a cantilever fast / rod peak 1.001 (rate), 1.027 (physical air); release drift unchanged (`HAIR_FAST_STUDY=4`). GPU:

| suite on fast (checks) | fast / rod motion | settle s, fast (rod) | notes |
|---|---|---|---|
| default, rate drag (78/78) | 0.95-2.64 (vs S17e's fast 0.86-1.20; gusts 0.95-0.99) | 1.2-2.05 (0.5-1.97) | release drift p95 0.079 / 0.080 / 0.087 mm |
| shielded air `{"preset":"air"}` (82/82) | 0.93-1.50 | 2.0-2.7 suite, 1.25-1.62 `wcurly` (0.7-2.05) | after-motion speeds up to 9.4 mm/s (rod 4.9); not the drag in the solve's mass (S17i) |
| air + local field (67/67) | 0.95-1.50 (mostly 1.06-1.23) | 0.68-1.20 (0.45-1.18) | release drift 0.3-0.9 mm for both solvers (the field's air) |

Stretch peaks stay at fast's 1% clamp; curl strain p99 <= 1%. Mixed per-groom scene 13/13 still and with the field (B reads it: 1,757
field points; gust deviation fast / rod 0.44x rate, 0.65x field air); `hair_sim.cs` on fast 54/54; physics 28/28. Scenario fixes:
`hair_sim.cs` expects fast to hold its shape (S17e); `hair_stress.cs`'s fast release-drift bound applies only without a medium.
Costs: [S17h results](#s17h-results). Tools: `hair_tools/hairS17f`.

### S17g results

Free and sliding ties and bundles on the fast solver ([The fast solver](#the-fast-solver)); no rig falls back to the rod. **Rod DXIL**
(team, inline, split) byte-identical to S17f's; Tier E H1 against S17f's G1: integer metrics identical, curly bitwise. CPU (`TestTies`,
HairTieTests' scenes, both solvers in one harness):

| | rod | fast |
|---|---|---|
| locked ponytail at rest: load share, drift p95 | 0.992, 0.25 mm | 0.999, 0.033 mm |
| free-tie ponytail, `shake_hard` containment (no tie) | 5.11 mm (65) | 7.52 mm (103) |
| sliding tie (holds 8 mN): slide at 0 / 3 / 12 mN in 1 s | 0 / 0 / 8.03 mm | 0 / 0 / 7.44 mm |
| braid containment; drift p95 at rest | <= 0.03 mm; 0.009 mm | <= 0.03 mm; 0.005 mm |
| bundle rod (x5.90) cantilever deflection over the plain fibre's | 0.1715 | 0.1715 |

Free ties take the rod's placement (before each stretch pass): once more before the length pass 6.73 mm (not worth a projection), at the
substep's end 0 mm but 20% strain. **The sag-free fit needs nothing for ties**: groomed tie points meet their ties at rest (drift above).
**Braid:** fast's woven bundles swing on after a shake (peak 0.63 m/s against the rod's 0.012; 21 mm/s 2 s on): the rod's braid is held
by the weave's twist coupling (at x0.1 twist stiffness the rod's braid goes unstable): the no-twist trade-off. GPU `hair_ties.cs`:

| groom, `shake` | fast containment, strain | rod |
|---|---|---|
| ponytail_free | 5.20 mm, 1.00% | 4.21 mm, 0.76% |
| braid / braid_nocross | 1.21 / 1.22 mm, 1.00% | 0 mm, 0% |
| ponytail (locked), load share | 0.997 | 0.987-0.992 |

Sliding: light / heavy slide 0 / 39.3 mm (rod 29.6); its release is S17i's. Mixed scene with C on a free tie (containment 5.0 mm) and a sliding tie: pass. Physics
24/24, stress on fast 78/78. Cost: ponytails 0.34-0.38x rod in the shake; braid 1.03x in the shake and 1.37x at rest (2.09 / 2.86 ms, all asleep: S17h's results). Tools: `hair_tools/hairS17g`.

### S17h results

The fast solver's cost ([The fast solver](#the-fast-solver)). **Profile** (GPU Trace of the fast kernel, curly, samples by region): gust:
the frame start's grid gather 32%, collisions and stretch passes 25%, bend solve 16%, integration 8%, length pass and clamp 6%, shape pull
3%; shake: gather 19%, collisions and stretch 30%, bend 18%, integration 7%. Long-scoreboard stalls 48-52%: one thread a guide and about one
wave an SM sub-partition, so the pass is a guide's serial chain. Braid (3 long rods): at rest 95% was the grid gather of its *sleeping*
guides (S11c's rest test left rigs out, so they took the frame start every frame); in the shake free ties 24%, collisions and stretch 15%,
gather 15%. Changes (solo `Hair::Simulate` ms; exactness class):

| change | class | measured |
|---|---|---|
| Rigs take the rest test, a wave's guides only all together (both solvers) | exact (the frame's decision) | braid rest 2.09 / 2.86 -> 0.15 / 0.13 (rod / fast), ponytail 0.21 -> 0.06 |
| Grid gather: a still guide skips its own amounts (HairGridGatherStill's argument), `own` indexed by constant (was local memory) | exact (integer sums) | air+field rest curly 0.78 / 0.86 -> 0.34 / 0.29, others 0.17 -> 0.12-0.13 (both solvers); motion within noise |
| Bend substitutions in Cholesky form | near-exact (rounding; CPU deflection 1.000 at 4-64 segments) | CPU bend 76.7 -> 74.5 ns a point; GPU within noise |
| Lanes a guide (`fast_lanes`) | exact (1 and 4 lanes bitwise) | braid shake 5.00 -> 4.01 (16 lanes), ponytail 1.02 -> 0.96 (2); 4,096-guide grooms with 2: curly 2.45 / 2.45 shake, 1.79 / 1.79 gust, wcurly 1.10 / 1.22 shake: no gain, so auto gives only idle lanes |

Rod Tier E (rod DXIL changed only by the exact gather and rest-test code): integer metrics identical to S17g, curly bitwise, physics
identical. **Cost now** (rod / fast, ratio; fast at the auto lanes):

| groom | rest | shake loop | gust loop | air+field rest | air+field shake | air+field gust |
|---|---|---|---|---|---|---|
| curly | 0.134 / 0.108 | 3.53 / 2.45 (0.69) | 3.31 / 1.79 (0.54) | 0.344 / 0.291 | 3.22 / 1.99 (0.62) | 7.73 / 3.33 (0.43) |
| combed | 0.053 / 0.040 | 1.50 / 0.49 (0.33) | 1.26 / 0.53 (0.42) | 0.130 / 0.128 | 1.30 / 0.51 (0.39) | 1.62 / 0.62 (0.38) |
| wstraight | 0.053 / 0.038 | 1.44 / 0.53 (0.37) | 1.07 / 0.53 (0.49) | 0.122 / 0.121 | 1.12 / 0.48 (0.43) | 1.21 / 0.61 (0.50) |
| wcurly | 0.083 / 0.059 | 2.41 / 1.10 (0.46) | 1.80 / 1.15 (0.64) | 0.211 / 0.214 | 2.63 / 1.04 (0.40) | 3.60 / 1.34 (0.37) |
| ponytail (locked) | 0.063 / 0.056 | 2.27 / 0.96 (0.42) | | | | |
| ponytail_free | 0.039 / 0.036 | 1.54 / 0.60 (0.39) | | | | |
| braid | 0.152 / 0.130 | 4.04 / 4.01 (0.99) | | | | |

At rest fast is at or under rod everywhere (the field's 10-17% excess is gone). **The 1/3 target is met only on combed shakes**; curls and
the braid stay at 0.43-0.69x and 0.99x: what is left is each guide's serial chain (bend recurrence, three Thomas stretch passes, two
follow-the-leader passes, free ties), which neither more lanes nor fewer per-point loads shortened.

**Far tier** (S9 method; crowd of 100, 26 simulated, near view, 23 far-tier instances; `hair.sim tier_far_fast`): swaying `Hair::Simulate`
0.701 (rod far) / 0.670 (fast far), still 0.050 / 0.051; pops at the tier changes (`hair_tiers.cs` transition motion near-mid-far-mid-near)
rod 1.1 / 0 / 3.0 / 3.7 mm, fast far 1.0 / 0 / 2.2 / 3.0 mm (S9's 26-28 mm kick on leaving is gone). **Decision: the far tier stays the rod
without grid** (4% of a crowd's Simulate does not pay for a far tier that moves differently: no twist, more swing); rigs stay out of it (no cost
case left: a sleeping braid is 0.15 ms). Validation: physics 28/28, stress on fast 78/78, ties (fast ponytail, ponytail_free, braid; rod braid),
crowd, tiers, cover on fast pass; HairCoreTests. Tools: `hair_tools/hairS17h` (`fsum.py` per-region trace summary, `q_cost.sh`,
`q_crowd.sh`, `variants_fl.json`).

### S17i results

**Rod regression** (`ponytail_slide` release 4.4 m/s in S7, 18.8 in S17g). S7-S16 are six commits of several steps each, so the bisect toggled
today's post-S7 defaults on the GPU: `rod_guarded` false 3.56 m/s, `rod_frame_velocity` false 19.1. Cause: S10a's guarded substep (default
since S10b): released, the slid segment (2.2%) ends the part above 0.25%, the part is halved, and the stretch passes close the 30 mm gap
within the shorter part (18.8, 15.8, 14.1 m/s over three frames, near the 20 m/s `max_speed` clamp; inferred, not traced).

**Give-back** ([Ties](#ties-bundles-and-braids-s7)). CPU (`HAIR_FAST_STUDY=6`: 6 g slide, released with the pull off, fastest tied point over
0.5 s): at once rod 11.7, fast 13.3 m/s; given back at 0.25 / 0.5 / 1 / 2 / 4 m/s rod 1.83 / 1.86 / 1.98 / 2.33 / 4.47, fast 1.85 / 1.88 /
2.00 / 2.41 / 4.64; unslid 1.97 / 1.99. Rejected: shifting the pinned run before the tie point instead (it jumps at the release; a tie point at
point 2 has no run). GPU `hair_ties.cs` (bound 5 m/s again):

| `ponytail_slide` | rod S17g / S17i | fast S17g / S17i |
|---|---|---|
| light / heavy slide (mm) | 0 / 29.6, unchanged | 0 / 39.3, unchanged |
| release speed (m/s), strain | 18.8, 2.17% / **1.22**, 0% | 5.6, 1.0% / **1.09**, 1.0% |

Locked releases 1.19 (rod) and 1.05 (fast); the rod's slide goes 30.4, 22.1, 13.8, 5.4, 0 mm over 4 frames. DXIL: team and split
byte-identical; the inline rod and fast kernels change only by the give-back (a `HairRigGuide` field permuted the split kernels' phis).

**Drag in the solve's mass on fast: ported, measured, left out.** In the bend solve's weights, stretch passes and pull (as the rod's) it
changed nothing on the target: shielded air (straight/wavy/curly/`wcurly`, 5 cases) settle 2.0-2.7 s and leftover up to 9.4 mm/s with or
without it (drift p95 0.2 -> 0.1 mm, motion +0-4%; air + field settle +0.02-0.1 s), at +5-7% of `Hair::Simulate` in physical-air gusts
(+3-9% shakes). The rod with `drag_in_solve` false settles exactly as with it (0.68-2.03 s, leftover <= 4.4 mm/s): the weights (0.97 at
rest, 0.88 at 1 m/s) are not the rod's advantage, and bending's own damping is equal (CPU free oscillation without drag, 8-32 segments:
both 1.84 Hz, 0.55 of the amplitude after 2 s). Removed; open under [Subsystems](#subsystems). Fast / rod in shielded air: shakes 0.35-0.51,
gusts 0.25-0.44, rest at or under rod.

Validation: Tier F `hair_ties.cs` both solvers (4 grooms), mixed scene with a sliding tie 12/12; Tier S fast (physics 28/28, stress 78/78,
still-head cases identical to S17f's; `HairCoreTests`); media fast (shielded, air + field) and rod (shielded: still-head cases identical to
S17f's). Tools: `hair_tools/hairS17i`.

### S18a results

Substep count (Stage 11, after the TressFX comparison). Tools and raw results: `hair_tools\hairS18a` (`q_cost.sh`/`costsum.py`
cost sets, `val.sh`/`qcmp2.py`/`worksum.py` stress quality and work, `repsum.py` repeats, `physsum.py`). New metric `substep_sum`
(`HAIR_SIM_METRIC_SUBSTEP_SUM`, frames that step only); `hair_stress.cs` writes `work_motion`/`work_stress` (frames, substep sum,
wave parts) a case.

**Cost** (Simulate ms, statistical profiler, solo; c0b = before, c7 = after with the final defaults; gusts and rest do not move the
head, so relative travel cannot change them; `shake_loop`'s profiled frames step unevenly between launches, +-10% on the same code):

| groom, state | rod before -> after | fast before -> after | fast/rod after | substeps a step, guide mean / wave max mean (rod; fast) |
|---|---|---|---|---|
| combed rest | 0.055 -> 0.056 | 0.046 -> 0.042 | 0.76 | asleep |
| combed shake | 1.509 -> 1.600 | 0.542 -> 0.552 | 0.35 | 8.7/11.8 -> 7.6/9.8; 5.3/6.8 -> 5.6/6.8 |
| combed gust | 1.254 -> 1.260 | 0.552 -> 0.534 | 0.42 | 4/4 |
| curly rest | 0.134 -> 0.134 | 0.106 -> 0.106 | 0.79 | 4/4 |
| curly shake | 3.693 -> 3.529 | 2.457 -> 2.422 | 0.69 | 10.7/13.8 -> 8.4/10.4; 12.4/17.8 -> 8.6/12.8 |
| curly gust | 3.342 -> 3.312 | 1.789 -> 1.800 | 0.54 | 4/4 |
| wcurly rest | 0.090 -> 0.086 | 0.063 -> 0.063 | 0.73 | 4/4 |
| wcurly shake | 2.133 -> 2.433 | 1.078 -> 1.058 | 0.43 | 8.1/10.6 -> 6.9/9.0; 6.6/9.7 -> 6.4/8.8 |
| wcurly gust | 1.808 -> 1.800 | 1.148 -> 1.150 | 0.64 | 4/4 |

The deterministic measure is the stress suite's work (substeps summed over guides a frame, three launches each): with
`relative_substeps` turns take 23-30% fewer substeps (rod curly 16,154 -> 11,487 a frame, fast 16,806 -> 12,181), drops 7-31%,
shakes and wind 0.97-1.01x. The cost set's `shake_loop` oscillates the head, so the hair lags it and relative travel rarely beats
world travel there; the gain is in rigid motion (turning, walking, falling).

**Relative travel** (`relative_substeps`). Alone (counting only travel relative to the pose path) it was worse: every shake cost more
(rod curly 3.69 -> 4.62 ms, fast wcurly 1.08 -> 1.46, wave max substeps up), shake_hard work +8-38%; dropped. The less of world and
relative travel: 18 stress cases a solver pass every check (90 rod, 126 fast); motion deviation, strand vertices inside, penetration,
stretch and settle within launch noise over three launches of drop and turn a groom (moving-head cases are not launch-deterministic:
the same build's deviation peak ranges 27-58 mm on rod curly drop); physics (8-64 segments) rod frequency 1.083/1.002/1.000/0.999 x
theory and damping 0.033/0.030/0.031/0.031 as before, fast static deflection 0.98-1.00x the rod's. Default.

**Fewer base substeps.** Fast at 2 (`fast_substeps: 2`): gusts 30-35% cheaper (curly 1.79 -> 1.29 ms, combed 0.55 -> 0.36, wcurly
1.15 -> 0.86), stress work 0.64x, every check passes, settling 0.3 s sooner, but release drift p95 0.08-0.09 -> 0.34-0.38 mm (limit
0.5) and turn/drop collision mixed: an option. Fast at 1: gusts 37-50% cheaper but release drift 1.3-1.5 mm fails every groom:
not offered (the field takes it). Rod at 2 (`substeps: 2`): gusts 33-42% cheaper (curly 3.34 -> 2.09, combed 1.25 -> 0.73), stress
work 0.67x, checks pass, frequency unchanged, but release drift 0.23-0.46 mm, curly after-speed 0.3-0.6 mm/s and wavy shakes
deviating 20-35% more: not a default. Both options together with relative travel (c6): fast gusts 0.36/1.28/0.84 ms (combed/curly/
wcurly), rod as with relative alone.

**Open.** Release drift rising at fewer substeps is not from the sag-free rest fit (exact for any step); likely the per-substep
stretch/length passes converging less at a larger h. The CPU reference keeps world travel.

### S18b results

The fast kernel's positions in group memory ([The fast solver](#the-fast-solver)). Tools and raw results: `hair_tools\hairS18b`
(`q_cost.sh`/`costsum.py` cost sets; `exact_s18b.sh` two slots, `exact1_s18b.sh` one slot, `det_s18b.sh` the same staging twice at
once; `cmpdrift.py` stress frames, `cmptrace.py` physics traces without frame stamps, `cmpties.py`; `base_src` the shaders before).

**Cost** (Simulate ms, statistical profiler, solo, the same build: the shaders before -> after; the rod's DXIL is unchanged, so its
column is launch noise; `shake_loop` +-10% on the same code):

| groom, state | rod (unchanged) | fast before -> after | fast/rod after |
|---|---|---|---|
| combed rest | 0.059 / 0.058 | 0.047 -> 0.044 | 0.76 |
| combed shake | 1.570 / 1.424 | 0.577 -> 0.593 | 0.42 |
| combed gust | 1.272 / 1.257 | 0.537 -> 0.511 | 0.41 |
| curly rest | 0.135 / 0.134 | 0.106 -> 0.114 | 0.85 |
| curly shake | 3.541 / 3.693 | 2.358 -> 2.352 | 0.65 |
| curly gust | 3.307 / 3.310 | 1.794 -> 1.671 | 0.51 |
| wcurly rest | 0.086 / 0.086 | 0.066 -> 0.077 | 0.90 |
| wcurly shake | 2.281 / 2.347 | 1.249 -> 1.229 | 0.53 |
| wcurly gust | 1.793 / 1.800 | 1.152 -> 1.127 | 0.63 |

Gusts (4 substeps, the cleanest signal) are 2-7% cheaper, steady over three after-sets (curly 1.697 / 1.677 / 1.671 against 1.79-1.80
before, combed 0.51-0.514 against 0.53-0.55); shakes within noise; awake rest about 0.01 ms dearer (the load and write-back a frame).
Less than the 48-52% long-scoreboard share promised: what the sweeps still read from device memory is most of a point's row (rigid
pose, the bend's factors in `Hair.SimScratch` and its forward solution, the stretch passes' pivots), 30.5 KiB of group memory gives the
kernel the driver's largest register budget and a group or two an SM (S16a's rule; not measured here), and gusts spend about a third in the frame start's
grid gather (S17h), which the chain does not touch. The rigid-pose carries (stretch passes, bend back substitution) were measured
with the chain (c2) within noise of it alone (c1) and kept: they are exact and remove loads.

**Exactness** (Tier E, the same build, the shaders before and after): bitwise the same stress frames (wind gust, fast: curly,
combed, wcurly on capsules; combed, wstraight on the bust mesh), physics traces (fast at 8, 16, 32, 64 segments: 64 is 65 points,
2 lanes) and the ties scenario's checks (braid at 16 lanes, ponytail_free; its frames differ launch to launch on the same shaders:
moving head). The first version was not exact at 2 lanes: wcurly (33 points, 2 lanes while the chain held 32 a lane) ran
nondeterministically, its rest never slept; the integration read the lane below's tip from group memory and the compiler moved that
read past the other lane's write (now `WaveReadLaneAt`). Rows went from 2,080 to 2,112 so that the builder's 33-point guides run at
one lane. HairCoreTests 23/23.

**Rod.** Nothing applied ([The rod solver](#the-rod-solver)): the team kernel's group memory is full and its serial solve reads the
banded factors and frames, not positions; the inline kernel runs only what the team kernel leaves out.

**Traps.** Runs with GPU memory pressure (another demo, `DLSS skipped ... GPU memory pressure` in the log) changed curly's wind gust
frames on the same shaders (rel 1e-3 to 1e-1 in the motion and after phases, integer metrics the same) and slowed physics launches past
90 s: exactness runs one slot at a time when another demo runs. A full disk stopped a physics launch (exit 1, `There is not enough
space on the disk`). wcurly's rest sleeps in some launches and not in others, on the same build (S18a's table has it awake).

### S18c results

Stretch folded into the fast solver's direct bend solve ([The fast solver](#the-fast-solver)); the rod's stretch passes examined
([The rod solver](#the-rod-solver)). Tools and raw results: `hair_tools\hairS18c` (`q_cost.sh`/`costsum.py` cost sets, `val.sh` +
`qcmp2.py` the stress suite against S18a's `r2`/`ra`/`rb`/`f2`, `base_src` the code before; the CPU study is `HAIR_FAST_STUDY=7` in
`tests/HairFastTests.cpp`, `rod_s4.txt`/`rod_s2.txt` and `study7_s4.txt`/`study7_s2.txt` its output).

**Default: the fold, three passes kept.** The fold is quality-neutral and costs nothing measurable; it takes most of the length work
from the length pass (CPU shake, largest length-pass move: curly 52 -> 24 mm, Yuksel straight 22 -> 1 mm, Yuksel curly 217 -> 149 mm;
at 2 substeps curly 43 -> 9 mm) and the bend calibration stays (deflection 1.000-1.008 of the rod's at 8-64 segments). Fewer passes
are an option (`fast_stretch_passes`), not the default, because of resting contacts (below).

**Cost** (Simulate ms, statistical profiler, solo, 4,096 guides; before = S18b's exe and shaders, after = this build; `shake_loop`
+-10% launch to launch on the same code; fast/rod from the after set):

| groom, state | rod before -> after | fast before -> after (3 passes) | fast, 1 pass | fast, 0 passes | fast/rod after |
|---|---|---|---|---|---|
| combed rest | 0.055 -> 0.058 | 0.044 -> 0.045 | 0.045 | 0.048 | 0.78 |
| combed shake | 1.601 -> 1.679 | 0.527 -> 0.562 | 0.496 | 0.401 | 0.33 |
| combed gust | 1.258 -> 1.267 | 0.504 -> 0.506 | 0.429 | 0.396 | 0.40 |
| curly rest | 0.134 -> 0.137 | 0.112 -> 0.114 | 0.114 | 0.114 | 0.83 |
| curly shake | 3.497 -> 3.829 | 2.274 -> 2.415 | 1.818 | 1.627 | 0.63 |
| curly gust | 3.345 -> 3.313 | 1.678 -> 1.665 | 1.451 | 1.347 | 0.50 |
| wcurly rest | 0.086 -> 0.087 | 0.072 -> 0.073 | 0.073 | 0.309 (awake) | 0.84 |
| wcurly shake | 2.375 -> 2.342 | 1.103 -> 1.099 | 0.997 | 0.952 | 0.47 |
| wcurly gust | 1.804 -> 1.803 | 1.116 -> 1.122 | 0.971 | 0.896 | 0.62 |

The rod's code is unchanged (its column is launch noise). Fast with three passes is flat against S18b. Each pass costs about 7% of
a fast gust: one pass is 13-15% cheaper (combed 0.504 -> 0.429, curly 1.678 -> 1.451, wcurly 1.116 -> 0.971), none 20-21%.
With `fast_substeps: 2` (a later set, the default repeated beside it: gusts 0.512 / 1.671 / 1.124): gusts 0.346 / 1.204 / 0.823
(-27-32%), and with one pass as well 0.304 / 1.074 / 0.745 (-34-41%); shakes within noise (their substeps come from travel).

**Quality, the default** (Tier S: stress fast, 18 cases, 126 checks, all passed; physics fast at 8-64 segments passed; HairCoreTests
23/23): against S18a's baseline the peak motion deviation ratio is 0.53-1.29 (mean 0.93), inside its own launch-to-launch range
(0.41-1.27 over three launches of drop/turn and two of the shakes); wind cases 0.98-0.99; settle times within 0.1 s; release
drift p95 0.07-0.08 mm (0.08-0.09 before). CPU (16 guides each of 5 grooms, 4 substeps): rest speeds, release drift (p95 0.076 /
0.083 / 0.047 / 0.054 / 0.171 mm against S18b's 0.080 / 0.089 / 0.046 / 0.045 / 0.173), shake and drop settle the same; the drape
holds (0.01 mm/s).

**One pass (option).** GPU stress suite: all checks pass, motion ratios 0.73-1.52 against the default (launch noise), wind cases
1.00, release drift unchanged, rest asleep (rest costs as the default's). CPU: rest, release and motion as the default; curly shake
penetration 0.29 mm against 0.15 (limit 0.5); but a strand draped over a capsule never settles: its contact points cycle with a
period of 5 substeps at 20-35 mm/s (limit 5; 0.01 with three passes). Traced: each substep the solve, which knows no contacts,
moves the two contact points 0.7-1.3 mm into the capsule to release the bend the contact holds; the first collision pushes them out
(2.9% strain on the segment before), one stretch pass takes them 52 um back in, the length pass moves the tail 80-140 um, and the
last collision and friction take the contact back; with three passes the collide/stretch iteration settles. It is not the fold's:
S18b's solve with one pass cycles too (27 mm/s), with two it holds; the fold with two cycles (25). Friction in the first collision
brings it to 3 mm/s but doubles straight shake penetration (0.41 mm). The GPU's frame-velocity low-pass may hide it (nothing in the
stress suite rests on a collider); kept off. No pass: curls never sleep (wcurly rest 0.31 ms against 0.07; CPU rest 0.14-0.21 mm/s,
shake penetration 0.9-1.2 mm).

**Precision.** The fold's along term is a difference of large terms: a limp row (bend compliance 1e3, 5.8e7 over h^2) loses it in
float (the 9-point slope test went NaN). Capping the bend compliance over h^2 at 1e5 in both the solve and the rest offset fixes it
with no change elsewhere (1e3 moved the Yuksel models' rest 5.6 mm; 1e6 still NaN).

**Substeps 2.** Re-measured with the fold (GPU stress, `fast_substeps: 2`, 18 cases, all checks pass): release drift p95 0.32-0.36 mm
(S18a's 0.34-0.38; limit 0.5), settling 0.1-0.4 s sooner, motion within noise of S18a's `f2`; with one pass as well, the same drift
(0.32-0.36). The drift is not stretch's: on the CPU it is 4x at 2 substeps with or without the fold, with one or three passes or a second
relinearised solve, with the head, the pull or damping off (curly p95 0.089 -> 0.368 mm). Traced from the groomed shape, the first
substep's bend solve ends 13.7 um from it at 4 substeps and 62.7 um at 2 (curly; gravity's step 170 / 681 um): the solve's
per-substep equilibrium, roughly h^2-h^3, from linearising at the predicted positions. The rod shares it (CPU, 2 substeps: release
p95 0.24 / 0.48 / 0.13 / 0.17 / 0.41 mm against 0.09 / 0.09 / 0.02 / 0.11 / 0.28 at 4). So `fast_substeps: 2` stays an option. At 2
substeps a 64-segment cantilever's deflection is off with the fold and one pass (4.96 of the rod's against S18b's 1.68; the gravity
step is 44% of a 1.56 mm segment); two solves fix it (1.01).

**Rod.** Its passes stay ([The rod solver](#the-rod-solver)): the banded solve's stretch row holds length at rest and on release, the
passes hold it in fast motion (CPU without the guard, curls' drop 0.03 / 1.0 / 3.4% peak strain at 3 / 1 / 0 passes, the hard shake
2-5x more), and they are about 6% of the CPU substep. Folding them into the solve as for fast would need the solve's stretch row to
take the contacts and the guard's extra passes, which are passes.

**Traps.** Another session's demos (MM5, MM6, MM9) contended: GPU memory pressure (`VRAM 4197 of 3435 MiB`, DLSS skipped) made
launches run past 60 s, and the runtime shader tree and the engine changed under the runs twice (an old exe against the new
`MaterialsShaders`, then `Materials::Rows::BindingSpans` undeclared): reinstall the current build and rerun only the missing cases
(`val.sh` now skips cases with a result and waits up to 15 min for no foreign demo).

### S18d results

The frame start's grid gather in its own dispatch ([Collective grid (S5)](#collective-grid-s5), "Gather dispatch"). Tools and raw
results: `hair_tools\hairS18d` (`q_cost2.sh`/`costsum.py` cost sets, `exact_s18d.sh` + `cmp_e.sh` the exactness sets, `base_src` the
code before, `c1_src`/`c2_src` the dropped variants).

**Default: the gather dispatch.** It is the same arithmetic on other threads: fast is bitwise, the rod within its own launch noise
(below). Before and after are the same build and shaders with `grid_gather_dispatch` false / true, so nothing else moves.

**Cost** (Simulate ms, statistical profiler, solo, 4,096 guides; `shake_loop` +-10% launch to launch; fast/rod from the after set):

| groom, state | rod before -> after | fast before -> after | fast/rod after |
|---|---|---|---|
| combed rest | 0.056 -> 0.059 | 0.044 -> 0.052 | 0.89 |
| combed shake | 1.368 -> 1.500 | 0.617 -> 0.539 | 0.36 |
| combed gust | 1.259 -> 1.203 | 0.505 -> 0.459 | 0.38 |
| curly rest | 0.144 -> 0.141 | 0.112 -> 0.128 | 0.91 |
| curly shake | 3.957 -> 3.404 | 2.178 -> 2.007 | 0.59 |
| curly gust | 3.414 -> 3.063 | 1.667 -> 1.322 | 0.43 |
| wcurly rest | 0.115 -> 0.091 | 0.071 -> 0.081 | 0.88 |
| wcurly shake | 2.534 -> 2.400 | 1.104 -> 0.983 | 0.41 |
| wcurly gust | 1.830 -> 1.640 | 1.123 -> 0.816 | 0.50 |

Gusts: fast -9 / -21 / -27% (combed / curly / wcurly), rod -4 / -10 / -10%; shakes mostly lower, inside their noise. The S18c exe
on its own shaders, measured the same morning, matches the before column (gusts rod 1.257 / 3.345 / 1.830, fast 0.511 / 1.665 /
1.120). Rest pays the extra dispatch and barrier, about +0.01 ms for fast (the guides asleep, the dispatch's groups exit at once).

**Exactness** (one slot, one launch at a time; `exact_s18d.sh`, off `e0` against on `e1`): fast is bitwise in the wind gust on
capsules (curly, combed, wcurly) and on the bust mesh (combed), all phases, and in `hair_physics` at 8, 32 and 64 segments (0
differing trace values). The rod's integer metrics are identical and its floats differ at rel 1e-6 to 3e-4 (medians), the
largest on values near zero; physics traces differ only in denormal stamps. A second launch with the dispatch on (`e1b`) differs
from `e1` by as much (mesh combed `after` speed_mean rel med 3.2e-4 against `e0`'s 4.6e-4; combed `settle` max 0.5 both): the rod
is not bitwise launch to launch, and the dispatch's change is inside that. `hair_ties` ponytail_free is not launch-deterministic
(S18b) and was not used. HairCoreTests 23/23.

**Tried and dropped.** (c1) A mask of the guide's own cells (which of its 27 neighbour cells it touches) to skip points far from
the point being gathered: in SIMT a lane's skip only pays when the whole wave skips; fast gusts flat, rod -2-4%. (c2) Reusing
own amounts for points sharing the same base cell: flat. Probes that drop the own-guide subtraction or the gather change the
motion (PIC then damps differently: more substeps, other sleep times), so they cannot split the cost (`probe_noown`, `probe_nogather`).

**Traps.** Building BasicRendererDemo restages the engine shaders, so an older exe fails against them (`MATERIAL_SURFACE_TARGET_SLAB_EXT`):
before and after must be one exe with a switch. A killed queue script's child (`q_cost.sh`) kept running and staged the before
shaders under the after set ("missing entry point" for `HairSimulateGatherCS`): kill every `q_*`/`cost_driver` process. Another
session's demos (`BasicRenderer_k11*`, `_mm0`) contended three cells and once restaged `deferred.hlsl` mid-run; `q_cost2.sh` waits
for a quiet GPU before each launch, and contended cells were rerun.

### S18e results (Stage 11 summary)

The stage's wrap-up: the leftovers from S18b and S18d, the rod's share, a rigid-motion cost state, the stage-end Tier R, and the
summary below. Tools and raw results: `hair_tools\hairS18e` (`q_one.sh` one cost launch, `q_main.sh`/`q2.sh`/`q3.sh` the queues,
`s18e_sum.py` the summary, `bad.py`/`q_rerun.sh` contended cells, `busy.sh`, `probe_noorder` the shader-only probe, `tierr.sh` Tier R).

**Rigid-motion cost state.** `hair_stress.cs` cost mode takes `HAIR_STRESS_COST_STATES` (comma-separated; default `rest,shake_loop,
gust_loop`) and a fourth state, `run_loop`: head and body run along -x at 3 m/s (cosine ramp over 0.5 s) in still air, the camera
following. World travel is 50 mm a frame, so world-travel substeps ask 7 or more; the hair streams back steadily, so travel relative to
the pose path asks about the base 4. It runs in its own launch (the groom resets when it comes home). shake_loop, gust_loop and rest
could not show `relative_substeps` (S18a); run_loop does.

**Leftovers.**
- Skipping the S18d gather dispatch when no guide is awake: not done. The CPU has no per-frame sleep counts (the metrics are read back
  only on request: `hair.sim`, continuous counters, the broad check), and a GPU-side skip (an indirect dispatch from an awake flag the
  last frame's kernels write) needs its own argument pass and barrier, about what it would save (+0.01 ms at rest).
- Skipping S18b's chain load and write-back for guides without substeps: already so since S18b (both are behind `substepCount != 0`).
  The fast kernel's +0.01 ms at awake rest is its 31 KiB of group memory (fewer groups resident for the rest test), not the copies.
- `gsT_Order` (8 KiB of the team kernel's group memory) was used only by `team_sort` (off, neutral since S12d), and `team_costly` only
  inside that sort. A shader-only probe with it shrunk, then the build with both options removed, against the default in the same
  session: rod gusts combed 1.209 / 1.215 -> 1.188 / 1.188 / 1.196, curly 3.134 / 3.052 -> 2.888 / 2.899 / 2.887, wcurly 1.656 / 1.656 ->
  1.593 / 1.601 / 1.570 ms (-2 / -6 / -5%, every repeat); run_loop within its launch noise (+-10%). The kernel's group memory is now
  22.6 KiB. Same result by construction (the sort only reordered work, and was off). Removed: `team_sort`, `team_costly`,
  `ORGHAIR_TEAM_SORT`, `ORGHAIR_TEAM_COSTLY`, `HairTeamSortedTask` and the sort block (team and split kernels).

**What Stage 11 gave the rod**: `relative_substeps` (S18a; run_loop below: -40 to -45%), the gather dispatch (S18d; gusts -4 to -10%)
and the freed group memory (above; gusts -2 to -6%). S18b's chain and S18c's fold did not carry over (team kernel full; its stretch
passes hold length in fast motion). No new solver work was started.

**Cost, Stage 10 -> Stage 11** (`Hair::Simulate` ms, statistical profiler, solo, 4,096 guides; Stage 10 = S18a's `c0b` set, the S17i
build, recorded numbers: that exe cannot run against today's engine shaders; Stage 11 = this build. run_loop did not exist at Stage 10:
its "before" is this build with `relative_substeps` and `grid_gather_dispatch` off (S18b's chain and S18c's fold, fast only and worth
0-7%, cannot be switched off). Another session's demos ran throughout: contended cells were rerun, up to three launches a cell; `!`
marks a value only measured contended. `[n]` the substeps a guide takes in a stepping frame. run_loop varies more launch to launch
(the stream's flutter): ranges given.)

| groom, state | rod Stage 10 -> 11 | fast Stage 10 -> 11 | fast/rod 10 -> 11 |
|---|---|---|---|
| combed rest | 0.055 -> 0.058 | 0.046 -> 0.052 | 0.84 -> 0.90 |
| combed shake_loop | 1.509 -> 1.44 | 0.542 -> 0.51 | 0.36 -> 0.35 |
| combed gust_loop | 1.254 -> 1.196 (-5%) | 0.552 -> 0.462 (-16%) | 0.44 -> 0.39 |
| combed run_loop | 2.22-2.31 [16-20] -> 1.30-1.36 [6-12] (-42%) | 0.83-0.93 [14-16] -> 0.49-0.54 [7-8] (-42%) | 0.40 -> 0.39 |
| curly rest | 0.134 -> 0.143 | 0.106 -> 0.125 | 0.79 -> 0.87 |
| curly shake_loop | 3.693 -> 3.33 (-10%) | 2.457 -> 2.01 (-18%) | 0.67 -> 0.60 |
| curly gust_loop | 3.342 -> 2.887 (-14%) | 1.789 -> 1.31 (-27%) | 0.54 -> 0.45 |
| curly run_loop | 5.40-5.63 [12-13] -> 2.86-3.12 [6-7] (-45%) | 2.46-2.85 [13-17] -> 1.26-1.43 [6-7] (-49%) | 0.46 -> 0.45 |
| wcurly rest | 0.090 -> 0.087 | 0.063 -> 0.078 | 0.70 -> 0.90 |
| wcurly shake_loop | 2.133 -> 2.18 | 1.078 -> 0.99-1.07 | 0.51 -> 0.47 |
| wcurly gust_loop | 1.808 -> 1.570 (-13%) | 1.148 -> 0.84! (-27%; S18d 0.816) | 0.63 -> 0.53 |
| wcurly run_loop | 3.11-3.31 [12-14] -> 1.59-1.87 [7] (-46%) | 1.54-1.75 [13-15] -> 0.75-0.90 [5-8] (-51%) | 0.53 -> 0.48 |

Gusts: rod -5 to -14%, fast -16 to -27%. run_loop: both solvers -42 to -51%, the substeps a guide takes 12-20 -> 5-8
(`relative_substeps`; the gather dispatch adds little there). Shakes within their +-10% noise, curly lower. Rest: fast +0.006-0.019 ms
(S18b's group memory, S18d's dispatch), rod flat. fast/rod in motion now 0.35-0.53 (the 1/3 target is met by combed only).

**Off-by-default options** (this build or the fast solver's unchanged code; the quality costs are S18a's and S18c's measurements):

| option | gust_loop combed / curly / wcurly | run_loop | quality cost |
|---|---|---|---|
| `fast_substeps: 2` | 0.462 -> 0.298 / 1.31 -> 0.845 / 0.84 -> 0.528 (-35 to -37%) | -14 to -32% | release drift p95 0.32-0.36 mm (default 0.07-0.08, limit 0.5); all stress checks pass |
| `fast_stretch_passes: 1` | 0.387 / 1.118 / 0.697 (-16 to -17%) | -18 to -29% | a strand draped over a capsule never settles on the CPU (20-35 mm/s contact cycle); GPU suite passes |
| `fast_stretch_passes: 0` | 0.353 / 1.007 / 0.610 (-23 to -27%) | -30 to -35% | curls never sleep (wcurly rest 0.31 against 0.07 ms); CPU shake penetration 0.9-1.2 mm |
| rod `substeps: 2` | 1.196 -> 0.683 / 2.887 -> 1.776 / 1.570 -> 1.081 (-31 to -43%) | -7 to -40% | release drift p95 0.23-0.46 mm, wavy shakes deviate 20-35% more, curly after-speed 0.3-0.6 mm/s |

(The rod row's option launches ran before `team_sort`'s removal; against the default of that build they are -34 to -47%.)

**Tier R** (final defaults, team dispatch, async off, broad check): pass bar one engine failure. Passed: regress `reg_single`, `reg_sim`, `reg_crowd`, `reg_crowd_nosim`, `reg_tiers`, `reg_sim_lod` (101 checks); physics 8/16/32/64; rod stress (straight/wavy/curly x shake_mid+hard, wind steady+gust, drop+turn); mesh stress (combed, shoulder, wstraight, wcurly x shake_hard+turn); ties (ponytail, braid, ponytail_free); `s11d_scene`; `s11e_cover` (combed). Failed: `reg_sweep_off`, `reg_sweep_on` and the demo tour, all at the moment `hair.debug` turns a view on: `HairDebugOverlayPass failed to record: Pipeline initial uses Builtin::PerFrameBuffer but its pass did not declare it` (hair.view's host implementation reads the per-frame buffer the overlay pass does not declare), a fatal exception. Not Stage 11: the overlay pass and its shaders are untouched by the stage, which changed only the simulation; it comes from the 2026-12-07 module-interface work or the engine's uncommitted changes, and fails every launch that turns the debug view on. The tour ran every state up to the debug step without a fault. 60 s rule: `reg_sim_lod` (96 s), `s11d_scene` and `s11e_cover` have no knob to split them and ran whole.

**Open leads** (in [Open issues](#simulation-cost-stage-12-leads)).

### S19a results

What Stage 11's lossy options cost in practice, and the acceptance criteria for S19b-S19e. No solver change. Tools and raw results:
`hair_tools\hairS19a`.
- Runners: `one.sh` (one launch; waits for a quiet GPU and sets runs under GPU memory pressure aside in `contended\`), `q1.sh`/`q2.sh`.
- Analysis: `ts.py` (two runs' frame series), `drift.py`, `dumps.py` (kept guide dumps in mm and pixels), `imgcmp.py` (captures
  without the demo's panels), `trk.py` (rod guide traces).
- Runs: `R_*` (release, 10 s idle, captures at 0.4 / 1.4 / 3 m), `A_*` (four turns), `W_*` (wavy shakes, two launches a setting).
- The analysis also re-reads S18a's `w`/`wa`/`wb`/`r2`/`rod2`/`f2` and S18c's `c3`/`c3s2`.

New scenario controls in `hair_stress.cs` (measurement only, off unless set):
- `HAIR_STRESS_IDLE` and `HAIR_STRESS_IDLE_EVERY`: a long idle after the release, with dumps and captures.
- `HAIR_STRESS_CAPTURE_FRAMES`: captures at chosen motion frames.
- `HAIR_STRESS_KEEP_DUMPS`: keeps the settled guide dumps.
- `release_drift` now also reports `mean_m`, `offset_mean_m` and `down_mean_m`.
- `repeats` now carry their own `release_drift` and an image of each settled state.

**Pixel scale.** The stress camera has a 50 degree vertical field of view. A strand is 80 um wide at the root and 40 um at the tip.

| eye distance | mm a pixel, 1080 lines (1600) | strand width, px | 0.08 mm | 0.35 mm | 0.46 mm |
|---|---|---|---|---|---|
| 0.4 m (close-up) | 0.345 (0.233) | 0.23 / 0.12 | 0.23 px | 1.0 px | 1.3 px |
| 1.4 m (conversation, the suite's camera) | 1.21 (0.82) | 0.07 / 0.03 | 0.07 | 0.29 | 0.38 |
| 3 m (gameplay) | 2.59 (1.75) | 0.03 / 0.02 | 0.03 | 0.14 | 0.18 |

The column headings 0.08, 0.35 and 0.46 mm are the release drift p95 at 4 substeps, fast at 2 and rod curly at 2.

**Release drift in practice** (curly and wavy, still head, `nudge` case):

| setting | release drift p50 / p95 / max, um | mean vertical offset, um | 2 against 4 substeps (image plane p95) |
|---|---|---|---|
| fast, 4 substeps | curly 65 / 79 / 90, wavy 59 / 76 / 97 | +46, +34 | |
| fast, 2 substeps | curly 272 / 362 / 399, wavy 221 / 315 / 392 | +193, +133 | curly 0.26 mm (0.76 px at 0.4 m, 1080 lines), wavy 0.22 mm (0.63 px) |
| rod, 4 substeps | curly 60 / 87 / 112, wavy 23 / 77 / 273 | +42, -20 | |
| rod, 2 substeps | curly 292 / 457 / 591, wavy 146 / 232 / 327 | +237, +99 | curly 0.39 mm (1.12 px), wavy 0.27 mm (0.79 px) |

- **Direction.** The drift is a lift, not a sag: about 80% of it is vertical and it points up. At 2 substeps the hair rests 0.1-0.24 mm
  higher than groomed, a little fuller than the groom. Against the groom's own scale that is 2-5% of the wave amplitude (6 mm) and of
  the curl radius (5 mm).
- **Accumulation.** None. The drift after a motion equals the release drift in every S18a/S18c case.
  - Over four 180 degree turns without a reset, the p95 stays at its first value: fast 2 substeps curly 362 -> 357 / 356 / 357 / 356 um,
    rod 2 substeps wavy 232 -> 237 / 237 / 237 / 237 um.
  - Rod curly at 2 substeps rises once (457 -> 486 um) and then holds.
  - From one cycle to the next the guide points move 0.3-6 um on mean, which is the 4-substep run's own 1-21 um.
- **Creep at rest.** None. The guides sleep, and over a 10 s idle their points moved exactly 0 (all four settings).
- **Visibility.**
  - Image noise first: captures of the identical sleeping state differ by stochastic coverage and lighting alone, mean |d| 1.5 at 0.4 m,
    0.22 at 1.4 m and 0.09 at 3 m.
  - At 1.4 m and 3 m, the 2- against 4-substep rest images differ by exactly that much (mean |d| 0.22 / 0.08): the drift is below render
    noise.
  - At 0.4 m they differ by mean |d| 3.8, with 4.3% of pixels over 16 levels (noise: 0.12%). Side by side the crops cannot be told
    apart; the amplified difference is a sub-pixel to one-pixel shift of individual strands.
  - Simulated/rigid changes blend over 0.25 s (`promote_seconds`/`demote_seconds`), so the offset never pops.
- **Summary.** At 2 substeps the release drift is a fixed, slightly lifted rest shape, decided at the release. It is visible only in a
  close-up A/B flip, and does not creep, flicker or build up.

**The wavy shake deviation, and what the deviation metric measures.** `deviation_peak_m` is the peak over frames of the guides' mean
distance from their rigid pose: how far the hair swings, not how far its path is from the 4-substep run. Its ratio between runs is a
ratio of swing amplitudes. The moving-head cases are not launch-deterministic, so on its own it is not a quality measure:
- Rod at 4 substeps, three launches of the same build: drop/turn ratios 0.60-2.21, peaks 27-58 mm on curly drop.
- S18a's "wavy shakes 20-35% more" compared `rod2` with a relative-travel-off baseline in one launch each. With today's defaults and
  two launches a setting (`W_*`), rod wavy shake peaks are 47 / 50 mm (shake_mid) and 90 / 96 mm (shake_hard) at 4 substeps, against
  41 / 43 and 87 / 92 mm at 2 substeps. It does not reproduce.
- During the motion, 2 substeps cannot be told from launch noise:
  - Frame-series correlation: 0.56-0.74 between settings against 0.66-0.74 between launches (shake_mid), 0.94-0.98 against 0.96-0.98
    (shake_hard).
  - Images at the same motion frames (10-60): between settings mean |d| 0.29-0.96, between launches 0.30-0.96 (rod) and 0.26-1.25
    (fast).
  - Traced rod guide: no kinks. The largest turn over rest is 21.8-23.3 against 20.4-22.6 degrees. Frame-to-frame joint turns are
    no larger and the 5-frame high-frequency residual is lower: 4.4-4.5 against 5.0-5.1 mm (mid), 11.2-11.3 against 12.2-13.0 mm (hard).
  - Strain, substep strain, penetration and inside vertices stay within their launch ranges.
- **What does change is damping**, measured as the e-folding time of the guides' mean speed in the 1.5 s after the motion (launch
  noise +-0.03-0.05 s):
  - Rod, 2 substeps: 0.35-0.36 -> 0.18-0.21 s (today's wavy shakes), 0.28-0.37 -> 0.21-0.28 s (S18a straight/wavy, all cases). Curly
    went the other way in S18a (0.10-0.14 -> 0.09-0.20 s).
  - Fast, 2 substeps: 0.42-0.45 -> 0.32-0.35 s (today), and 10-25% shorter in all S18a/S18c cases.
  - Wind gusts, which repeat exactly from launch to launch: peak speed rod 0.75-0.84x, fast 0.92-0.99x (S18c) / 0.85-1.00x (S18a).
  - Settling is correspondingly sooner (rod wavy shakes 0.38-0.48 -> 0.02-0.18 s).
  - Rod at 2 substeps therefore loses its after-swing about twice as fast: a plausible but heavier, overdamped look, with no artefact.
    The numerical damping of the implicit step at h = 1/120 s is a material change, not a different trajectory.

**Acceptance criteria for S19b-S19e** (an option becomes a default only when it meets all of them; also in the brief's step log):
1. **Release drift** (stress grooms straight/wavy/curly, still head): p95 <= 0.15 mm and max <= 0.30 mm. Against the 4-substep rest
   shape, image-plane p95 <= 0.17 mm (0.5 px at 0.4 m on 1080 lines). With captures at 0.4 m, the mean |d| between settings must be
   <= 1.5x the render noise of one setting.
2. **No accumulation.** Over four repeated turns without a reset, the drift p95 stays within its first settled value + 0.03 mm, and the
   mean move between cycles is <= 10 um.
3. **Rest.** The guides sleep, and nothing moves at idle (`idle` moved_max 0) within the 4-substep settle time + 0.2 s.
4. **Damping.** The after-motion speed e-folding time is within +-15% of the 4-substep run, as a median over each groom's shake, drop,
   turn and wind cases, and within +-25% in every case.
5. **Wind response** (deterministic). Wind gust and steady peak speed and deviation within +-10% of the 4-substep run.
6. **Motion amplitude.** `deviation_peak_m` is judged only as the median of at least two launches, and must lie inside the 4-substep
   setting's launch range (+-30%). A single launch's ratio is not a regression.
7. **Artefacts.**
   - The stress suite's checks pass (NaN, invariants, stretch and substep strain, settle, tunnels), and penetration depth and inside
     vertices stay within the 4-substep launch range.
   - Captures at the same motion frames differ between settings by no more than 1.2x their difference between launches.
   - For the rod, traced turns and high-frequency residual are no larger than at 4 substeps.
8. For `fast_stretch_passes: 1` (S19c), additionally:
   - the CPU drape over a capsule settles (contact speed < 5 mm/s);
   - a GPU rest-on-collider case settles;
   - shake penetration <= 0.5 mm.

**Where the options stand.** None passes all of the criteria.

| option | release drift (1) | accumulation, rest (2, 3) | damping (4) | wind (5) | motion, artefacts (6, 7) |
|---|---|---|---|---|---|
| `fast_substeps: 2` | fails (p95 0.32-0.36 mm) | pass | fails (-10 to -25%) | passes in S18c, 0.85x worst in S18a | pass |
| rod `substeps: 2` | fails (0.23-0.46 mm) | pass | fails (-20 to -50% straight/wavy) | fails (0.75-0.84x) | pass |
| `fast_stretch_passes: 1` | not measured here: S18c's GPU stress suite passes; criterion 8 (the CPU drape) fails | | | | |

On real-world impact alone, the release drift would be acceptable beyond about 1 m: it is below render noise there, it is static, it
does not build up, and it is about one pixel in a close-up flip. The damping is the change a player would see.

**For S19b.** Fix the large-h step for both drift and damping, and measure both:
- The drift's sign (up) means the large-h solve ends stiffer than the rest fit expects.
- The added numerical damping probably comes from the same linearised implicit step.
- The criteria above use `ts.py`'s e-folding time and peak-speed ratios (wind is deterministic) and `dumps.py rest` on kept dumps.
- The fast solver's guide traces do not use the rod's layout, so `trk.py` reads rod traces only.

**Traps.**
- Another session's demos (up to three at 3-6 GB each) stopped the first launch: 750 ms GPU waits, then the 60 s exit. Four further
  launches ran under GPU memory pressure. They were set aside and rerun on a quiet GPU.
- One capture of a still scene is not a reference: stochastic coverage and lighting change it frame to frame.

### S19b results

The large-step error of both solvers, against S19a's criteria at 2 substeps. Tools and raw results: `hair_tools\hairS19b`.
- Runners: `q1.sh`/`q2.sh` (one slot: two concurrent demos ran at 8-10 fps on this GPU and hit the 60 s exit), `q_cost.sh`/`q_one.sh`.
- Analysis: `crit.py <solver> <setting>` (criteria 1-7 against the 4-substep run), `old4.py` (a run set against an older build's).
- CPU study: `HAIR_FAST_STUDY=8` in `HairFastTests.cpp` (parts A, C, D, E; `HAIR_S19B_PART`, `HAIR_FAST_STUDY_VARIANT`).

**Causes.**
1. **Fast: the rows' Jacobian at the integrated positions.** At rest the free points move by `h^2 g` while the kinematic and pinned
   points do not, so the rows next to them, which carry the sag-free prestress, were turned by an error growing as h^2.
   - Fix: `fast_inertial`, rows at `x + h v`.
2. **Both: the pull outside the solve.** The pull's projection took a share `h^2 / (kappa u^2)` of gravity off the solve, which lifted
   the hair as h^2. This was S19a's upward drift.
   - Fix: `fast_pull_in_solve` and `rod_pull_in_solve`, the pull's stiffness as each point's inverse mass.
3. **Rod: the rest shift was a chord, the bend rows measure an arc.** This left a sag of 0.5-0.7 mm (CPU, curly) at every h. At
   4 substeps the pull's lift cancelled it by coincidence, which is why the rod looked right there.
   - Fix: `HairRodRestShift`, `l tan(t)`.
4. **Both: damping.** The step is backward Euler, whose numerical damping `omega h / 2` doubles from 4 to 2 substeps.
   - Fix: `fast_theta` and `rod_theta`, theta 0.75 at 2 substeps; 1, unchanged, at 4.

Traps found on the way, all fixed (the solver sections have the details):
- The drag must count as external acceleration in the theta step. Otherwise a strand held by steady wind fluttered at 28-30 mm/s
  forever.
- The team and split kernels' solves take the scratch rows that hold the weight.
- A first `rod_theta` never ran on the GPU: it was off in guarded frames, which is every frame.

**Release drift** (still head; p95 / max um, stress cases' worst and the `nudge` run; S19a's numbers before):

| setting | before | after | 2 against 4, image-plane p95 |
|---|---|---|---|
| fast, 4 substeps | 74-79 / 97 | 4-5 / 15 | |
| fast, 2 substeps | 315-362 / 399 | 1-2 / 6 | 0.003 mm (was 0.22-0.26) |
| rod, 4 substeps | 77-87 / 273 | 4-7 / 22 | |
| rod, 2 substeps | 229-457 / 591 | 5-14 / 33 | 0.004-0.011 mm (was 0.27-0.39) |
| rod, 2 substeps, `rod_theta` | | 4-8 / 19 | 0.002-0.004 mm |

- The vertical mean offset is now -2 to +2 um. It was +34 to +237 um.
- At 0.4 m, 2- against 4-substep rest captures differ by mean |d| 1.37-1.40, which is 0.91-0.93x the render noise (S19a: 2.5x).

**Criteria at 2 substeps** (one launch a setting, two more for 6 and 7; "before" is S19a's table):

| criterion | `fast_substeps: 2` before -> after | rod `substeps: 2` before -> after | rod `substeps: 2` + `rod_theta` |
|---|---|---|---|
| 1 release drift | fails (0.32-0.36 mm) -> **pass** (2 um) | fails (0.23-0.46) -> **pass** (14 um) | **pass** (8 um) |
| 2 accumulation | pass -> pass (wavy 2 -> 28 um after the first turn, as 4's 5 -> 29; one curly cycle 12 um, mean 7, 4's 1) | pass -> **fails on curly**: 14 -> 209-215 um after the first turn (4: 4 -> 44-56), then flat | as without (8 -> 210-224); wavy passes |
| 3 rest | pass -> pass (asleep, idle 0, settle within 0.02 s) | pass -> pass (settles 0.3 s sooner) | pass |
| 4 damping (groom medians) | fails (-10 to -25%) -> **pass** (1.00 / 1.01 / 1.00; cases 0.99-1.06) | fails -> fails (straight 0.80, wavy 0.75, curly 1.23) | straight 1.00, wavy 0.96 pass; **curly 1.15** (cases 0.73-1.43) |
| 5 wind | borderline -> **pass** (speed 0.99-1.00, deviation 1.00) | fails -> fails (speed 0.91-0.94, curly 0.79-0.83) | straight/wavy 0.99 pass; **curly** steady speed 0.85, deviation 0.88 |
| 6 motion amplitude | pass -> pass (wavy shake medians 67.6 / 106.2 mm in 4's 55-67 / 92-102 mm) | pass -> pass | pass (46 / 94 mm in 45-52 / 103-108) |
| 7 artefacts | pass -> pass (checks 0 failed; motion captures 0.98x launch noise) | pass -> pass (1.07x) | pass (1.06x) |

Notes:
- **Curly rod.** At 4 substeps its after-motion speed decays in 0.11-0.17 s, the launch noise is +-0.03-0.05 s, and the
  peak-speed ratio in wind is a single point's. The +-25% case bound is about that noise.
  - Its after-turn rest is the open rod issue at 2 substeps. After the first turn the guides settle 0.07 mm (median) from their
    first rest, in no common direction. S19a saw the same: 457 -> 486 um.
  - At 4 substeps it is 0.014 mm. That is no accumulation (flat over four turns), but it is a style change larger than 4's.
- **Inside vertices** vary 8x between launches of one setting (wavy shake_hard at 4 substeps: 521-4,369). Fast 2 curly
  shake_hard's 27,713 against 3,557 is one launch.
- **CPU (16 guides, study D, decay s for shake / drop / gust):**
  - fast 2: 0.407 / 0.457 / 0.503 against 4's 0.382 / 0.458 / 0.505.
  - rod 2 + `rod_theta`: straight 0.349 / 0.378 / 0.427 against 0.346 / 0.379 / 0.429.

**4 substeps** changed (the defaults are on):
- Release drift is 10-20x smaller.
- Decay and wind against S18e's `fin` (rod) and S18c's `c3` (fast): the same within launch noise (rod 0.32-0.38 -> 0.30-0.37 s
  straight, wind mean speed and deviation 1.00).
- Tier S passed on both solvers:
  - physics suite 8/16/32/64 (`ph_n4_*`)
  - stress_fast and stress_rod at 4 substeps (`st_n4_*`), 0 failed checks
  - 2 substeps (`st_n2_*`, `st_n2t_*`), 0 failed checks
- CPU `HairCoreTests` 23/23.

**Cost** (`Hair::Simulate` ms, statistical profiler, solo, 4,096 guides; two launches a 4-substep cell; "off" = `ORGHAIR_FAST_INERTIAL`,
`_FAST_PULL_SOLVE`, `_FAST_THETA`, `_ROD_PULL_SOLVE` = 0):

| groom, state | fast, 4: options off -> on | fast, 2: S18e `ofs2` -> on | rod, 4: options off -> on | rod, 2: S18e `ors2` -> on | rod, 2 + `rod_theta` |
|---|---|---|---|---|---|
| combed gust_loop | 0.476-0.480 -> 0.497 (+4%) | 0.298 -> 0.345 | 1.200-1.211 -> 1.225-1.240 (+2%) | 0.683 -> 0.690 | 0.802 |
| curly gust_loop | 1.375-1.392 -> 1.459-1.471 (+6%) | 0.845 -> 0.990 | 2.891-2.912 -> 2.947-3.039 (+3%) | 1.776 -> 1.762 | 2.474 |
| wcurly gust_loop | 0.873 -> 0.902-0.903 (+3%) | 0.528 -> 0.603 | 1.589 -> 1.613-1.644 (+3%) | 1.081 -> 1.079 | 1.517 |
| combed run_loop | 0.480-0.483 -> 0.528-0.550 | 0.435 | 1.201-1.265 -> 1.322-1.367 | 0.938 | 0.947 |
| curly run_loop | 1.249-1.314 -> 1.358-1.456 | 1.193 | 2.541-2.685 -> 2.744-2.821 | 2.230 | 2.649 |
| wcurly run_loop | 0.885 -> 0.916-0.942 | 0.781 | 1.525 -> 1.641-1.800 | 1.338 | 2.277 |
| rest (all grooms) | 0.050-0.129, flat | | 0.056-0.140, flat | | |

Notes:
- The "off" cells are this session's, so they include its drift: fast gust off 0.476 / 1.38 / 0.873 against S18e's 0.462 / 1.31 /
  0.84, +3-5%. The 2-substep "before" cells are S18e's (not re-run, by the minimum-launch rule), so read them with that drift.
- run_loop varies +-10% from launch to launch (S18e).
- **Defaults at 4 substeps:** fast gusts +3-6%, rod +2-3%, inside run_loop's noise.
  - The fast cost is the inertial rows (scratch row 9 written and read) and the expansion term. The theta step does not act at
    4 substeps.
- **`fast_substeps: 2` saves -31 to -33%** in gusts against the 4-substep default (S18e: -35 to -37%, before the fixes) and -10 to
  -21% in run_loop.
  - Against S18e's 2-substep cells (a session apart) it is +14-17%.
- **Rod `substeps: 2` saves -34 to -44%** in gusts, the same as S18e's. Its fixes are in the team kernel at no cost.
- **`rod_theta` at 2 substeps runs the inline kernel:** +16 / +40 / +41% over the team kernel's 2 substeps.
  - Gusts are then only -35 / -17 / -7% against 4 substeps.
  - wcurly run_loop is +27-39% over 4 substeps.

**Defaults and options.**
- **Defaults** (accuracy, no meaningful cost):
  - `fast_inertial`, `fast_pull_in_solve`, `fast_theta`, `rod_pull_in_solve`
  - the arc rest shift (always)
- **Option:** `rod_theta`. It meets criteria 4 and 5 on straight and wavy, but only in the inline kernel. That kernel takes most of
  2 substeps' saving on curls.
  - For S19e: port it to the team and split kernels. Its storage, the `Hair.GuideFrames` blocks, needs no scratch row.
- `fast_substeps` and rod `substeps` stay 4; S19e decides.

**For S19c.**
- The fast solver's 2-substep step is now 4's in every criterion. `fast_stretch_passes: 1` can be judged at 2 substeps against
  the same criteria.
- The direct solve's weights (the pull) are where contact weights would go: a weight of 0 along the contact normal is the same
  arithmetic.
- `Hair.GuideFrames` now has four blocks, +32 MB at 1,048,576 rows.

### S19b2 results

The rod's theta step in the team and split kernels, and rod curly's remaining 2-substep errors. Tools and raw results:
`hair_tools\hairS19b2`.
- Runners: `q.sh` (exactness at 4 substeps, criteria at 2, cost), `q2.sh` (split smoke), `qd.sh` (one diagnosis launch).
- Analysis: S19b's `crit.py rod 2p` (against S19b's rod 4 results, copied in), `costsum.py`.
- CPU study: `HAIR_FAST_STUDY=8 HAIR_S19B_PART=F` in `HairFastTests.cpp` (a 180-degree head turn after release, rest offsets in
  the head frame; `HAIR_S19B2_TWEAKS`, `HAIR_S19B2_SUBSTEPS`, `HAIR_S19B2_TRACE`, `HAIR_S19B2_SHAPE`, `HAIR_S19B2_CONTINUE`).

**Cause of curly's errors (CPU, deterministic).** Both are real 2-substep errors with one cause, not launch noise. The positions solve holds
the frames fixed and the frames' update then turns them quasi-statically. This staggered coupling relaxes a soft twist/rolling mode
by a fixed share a substep (an e-folding of about 85 substeps), so its time constant is proportional to h.
- After a head turn, the curl rolled back twice as slowly at 2 substeps. The GPU's sleep (2 mm/s) froze it 0.2 mm short: criterion 2's
  209-224 um.
- The same lag took 10-13% off curly's wind response at each halving of h: criterion 5's 0.85 / 0.88.
- Tried on the CPU (`f_tweaks1.txt`, `f_tweaks2.txt`): twist iterations 1 / 16, stretch passes 1 / 6, the pull off or scaled, no line
  search, no drag, the twist stiffness scaled (`tw0`, `tw4`, `tws<x>`). None removed it; the twist stiffness scans are what tied it to
  the frames' coupling.
- Fix: the frames' twist predictor (above, "Large-step accuracy").
  - CPU curly, after the turn, moved over 3 s: 218 um before, 2.2 um after (4 substeps: 2.4).
  - Gust peak speed / deviation: 199.7 / 16.99 before, 218.2 / 19.42 after (4 substeps: 222.6 / 19.54).
  - Decay unchanged, straight and wavy within 1-3%.
  - A share of 0.8 overshot with the transport-relative rate (curly gust 1.12x, decay 1.5x); 0.5 matches.
- 4 substeps are not converged either (curly 4 against 8 differs), but stay the reference.
- At 1 substep the theta step alone is unstable on the CPU's curly (no guard). Out of scope.

**GPU port.**
- The theta step's start and end, and the predictor, are in the team and split kernels.
- `HairFramePlan::team` no longer excludes `rodTheta`.
- Trap: a frame of no step (`stepCount` 0) ran the team kernel's theta end with no start. It read a stale theta row (an acceleration taken
  as a position), and the team kernel blew up in every head motion (NaN; up to 73 substeps). Wind passed, which hid it.
  - The inline kernel was right: its `thetaActive` needs `advance`.
  - Found in diagnosis launches: inline passed; team without the predictor, team without the guard, and team without the velocity
    correction all failed; team without the prediction passed.
  - Fix: `g_HairTeamTheta` needs `advance`.
- Retried part: f still falls back to `-a` (no free storage). The twist rates survive the take-back.

**Exactness at 4 substeps** (defaults; `rod_theta` does not act there, `HairFramePlan::rodTheta` false). Rod curly stress, all three pairs,
against S19b's `st_n4`:
- wind cases and every settle phase bitwise; ints identical
- shake/drop/turn motion phases differ rel median 2-25%, which is the launch noise of two same-setting runs (`W_rod4a` against `W_rod4b`:
  8-36%)
- CPU `HairCoreTests` 23/23

**Criteria at 2 substeps** (rod, `rod_theta` with the predictor, team kernel; one launch a setting, two more for 6 and 7):

| criterion | rod 2 + `rod_theta` (S19b, inline) | rod 2 + `rod_theta` + predictor (S19b2, team) |
|---|---|---|
| 1 release drift | pass (8 / 19 um; image plane 0.002-0.004 mm) | **pass** (7 / 36 um; image plane 0.003-0.005 mm; 0.4 m captures 0.93x noise) |
| 2 accumulation | **fails on curly**: 8 -> 224 / 223 / 210 um (4: 4 -> 44 / 56 / 49) | **pass**: curly 7 -> 51 / 53 / 54, cycles 2.5-3.1 um (4: 9-19); wavy 5 -> 24-25 |
| 3 rest | pass | **pass** (asleep, idle 0, settle within 0.02 s of 4) |
| 4 damping (groom medians) | straight 1.00, wavy 0.96, **curly 1.15** (cases 0.73-1.43) | **pass**: 1.00 / 1.00 / 0.97, cases 0.87-1.14 |
| 5 wind | straight/wavy 0.99; **curly** steady speed 0.85, deviation 0.88 | **pass**: speed 0.97-1.00, deviation 0.99-1.00 (curly steady 0.968 / 0.994) |
| 6 motion amplitude | pass | **pass** (wavy shake medians 46.6 / 99.6 mm in 4's 44.6-51.8 / 103.2-108.0, +-30%) |
| 7 artefacts | pass (1.06x) | **pass**: checks 0 failed, motion captures 1.08x launch noise |

Notes:
- Curly's penetration peak is 29.1 mm against 25.0 in the single reference launch. Its inside vertices are 5,994 against 12,430, which
  vary 8x between launches (S19b).
- **Split kernel** (`ORGHAIR_DISPATCH=split`, curly, three pairs): wind identical to team, motion within launch noise, 0 checks failed.
- The default's wiring was checked with `ORGHAIR_ROD_THETA` unset (curly wind, matches `n2p`).

**Cost** (`Hair::Simulate` ms, statistical profiler, solo, 4,096 guides; 4 and the S19b 2-substep cells are S19b's, not re-run):

| groom, state | rod 4 (two launches) | rod 2 (S19b) | rod 2 + `rod_theta`, inline (S19b) | rod 2 + `rod_theta` + predictor, team | against 4 |
|---|---|---|---|---|---|
| combed gust_loop | 1.225-1.240 | 0.690 | 0.802 | 0.703 | -43% |
| curly gust_loop | 2.947-3.039 | 1.762 | 2.474 | 1.914 | -35 to -37% |
| wcurly gust_loop | 1.613-1.644 | 1.079 | 1.517 | 1.053 | -35 to -36% |
| combed run_loop | 1.322-1.367 | 0.938 | 0.947 | 1.144 | -13 to -16% |
| curly run_loop | 2.744-2.821 | 2.230 | 2.649 | 2.496 | -9 to -12% |
| wcurly run_loop | 1.641-1.800 | 1.338 | 2.277 | 1.378 | -16 to -23% |

- The theta step in the team kernel costs +2 / +9 / -2% in gusts over plain 2 substeps: launch noise on combed and wcurly, and curly's
  extra rows (the inertial row read and written, phase 7t). S19b's inline +16 / +40 / +41% is gone.
- run_loop varies +-10% a launch, and its substep count with it (combed 6.3 a step here, 4.9 in S19b's r2).

**Defaults and options.**
- **Default:** `rod_theta` true, with the frames' twist predictor. It does not act at 4 substeps (`HairFramePlan::rodTheta`: substeps
  longer than 1/240 s), so the default arithmetic is unchanged.
- `substeps` stays 4; S19e decides.

**For S19c.**
- Rod and fast at 2 substeps now both meet criteria 1-7. S19c's options can be judged at 2 against the same criteria.
- The twist predictor's rate needs the guarded part's start frame. Without `rod_guarded` it is 0: the S19b behaviour (rest shift and wind
  lag on curls).
- The team and split kernels' phase 7t is one more group barrier and task loop a part, run only in frames where the theta step acts.

### S19c results

Contacts inside the fast solver's direct solve (`fast_contact_solve`, [The fast solver](#the-fast-solver)), to make one stretch pass
(and perhaps 0) safe. Tools and raw results: `hair_tools\hairS19c`.
- Runners: `one.sh` (one launch, quiet-GPU wait), `val.sh` (stress suite), `q_crit.sh` (cost at 2 substeps, criteria runs), `q_one.sh`
  with `variants_contact.json` (cost: defaults, contact, contact + 1 pass in one launch).
- Analysis: `crit.py fast 4c1` (S19b's, against S19b's 4-substep runs copied in), `rest.py` (the rest case), `gs.py` (gust peaks),
  `cs.py` (cost and contact counts).
- CPU study: `HAIR_FAST_STUDY=9` (`study*.txt`, `drape*.txt`, `gust_*.txt`).

**Outcome.** The option stays off and `fast_stretch_passes` stays 3. On the CPU, contacts in the solve settle the drape at one pass and
at 2 substeps and leave every motion metric unchanged. On the GPU stress suite, holding contacts in the solve gives fastest-point spikes
in wind and hard shakes (criteria 5 and 7 fail), whose cause is not found. And it costs about what the two saved passes save.

**CPU** (16 guides a groom; drape: fastest point at rest over a capsule, mm/s, limit 5; shake: deepest a point ends a substep inside, mm,
straight / wavy / curly, limit 0.5):

| variant | drape 4 / 2 substeps | shake penetration 4 substeps | shake penetration 2 substeps |
|---|---|---|---|
| 3 passes (default) | 0.02 / **6.86** | 0.18 / 0.11 / 0.17 | 0.37 / 0.37 / 0.39 |
| 3 passes + contact | 0.02 / 0.01 | 0.18 / 0.11 / 0.16 | 0.37 / 0.37 / 0.37 |
| 1 pass | **20.4 / 29.8** | 0.19 / 0.48 / 0.16 | **0.67 / 0.95** / 0.20 |
| 1 pass + contact | 0.02 / 0.01 | 0.19 / 0.48 / 0.17 | **0.67 / 0.95** / 0.26 |
| 0 passes + contact | 0.59 / 3.12 | **0.77 / 1.74 / 3.62** | **0.76 / 2.85 / 2.39** |

- With contacts the drape's lift-off still works (lifted 12 cm: 76-78 mm off the capsule, as without).
- Rest speeds, release p95, decay, peak mean speed, deviation and strain: contact equals no contact to 0.1-1% in every groom and setting.
- 3 passes at 2 substeps fails the CPU drape (6.86 mm/s): relevant to S19e's `fast_substeps: 2`.
- Tried and dropped (CPU):
  - Contacts held for the whole solve, no release: shake penetration up (wavy 0.58 at 4 substeps, straight 3.17 at 2); drape 4.07 at 2.
  - Release in place (a pulled-off point takes its whole move, no second solve): drape 1,000-41,000 mm/s.
  - Release lagged to the next substep (no second solve): drape 101-139 mm/s at 2 substeps (flip-flop).
  - Contact memory (a point the last solve pulled off is not held): drape at 0 passes 4.11 mm/s (against 0.59); in motion second
    solves only 5-10% fewer.
  - A length clamp after the solve (with or without contacts): penetration about 0, but peak strain 1.4-11.6% at 1 pass against
    1.00% (17% at 0 passes).
  - The solve's push on held contacts in the friction bound: curly one-pass shake penetration 0.17 -> 1.21 mm.
  - Every release's pull is real (over 10 um): a release threshold would not cut the second solves.

**GPU rest-on-collider case** (`rest`, new, combed / shoulder / curly, 4 launches): every guide asleep at the rest window's end in
contact + 1 pass and plain 1 pass at 4 substeps, plain 1 pass at 2, contact + 0 passes at 4. The GPU grooms do not show the CPU drape's
limit cycle (pull, sleep and the head's shape hold them). Plain 1 pass leaves shoulder's end stretch at 1.0% (contact 0.45%).

**Criteria for contact + 1 pass at 4 substeps** (`4c1`; stress suite, R, A, W: 16 launches):

| criterion | result |
|---|---|
| 1 release drift | pass: p95 4-5 um, max 8-12; image plane p95 0.001 mm (0.4 m captures not run) |
| 2 accumulation | pass: curly 4 -> 22 / 22 / 22 um, cycles 0.8-3.7; wavy 5 -> 28 / 28 / 27, cycles 2.4-7.4 |
| 3 rest | pass: idle moved 0, asleep, settle within 0.11 s of 4's |
| 4 damping | pass: medians 1.00 / 1.01 / 1.00, cases 0.94-1.06 |
| 5 wind | **fails**: wavy wind_gust fastest point 2.16x (2.73 -> 5.91 m/s; deviation 1.008); all other ratios 1.000-1.007 |
| 6 motion amplitude | pass: wavy shake medians 65.4 / 93.8 mm in 55.4-66.7 / 91.9-101.6 |
| 7 artefacts | **fails**: curly shake_hard ends a frame 1.98% stretched (the 1% check); render-strand penetration 42-48 -> 57-65 mm (wind_gust; deterministic, S18c's plain 1 pass 42-48); W motion captures 1.00x launch noise |
| 8 one pass | pass: CPU drape 0.02 mm/s, GPU rest case asleep, CPU shake penetration 0.19 / 0.48 / 0.17 mm |

**GPU diagnosis** (wavy `wind_gust`, deterministic; fastest point peak, defaults 2.73 m/s; 7 launches):
- contact + 1 pass 5.89; contact + 3 passes 6.29; held without release 5.69; held only when less than 1 mm inside 5.87; 95% of the normal
  mobility taken out (better conditioned) 5.94; one lane a guide 5.89 (curly shake_hard there 12.6 m/s against 7.66, frame stretch 2.92%).
- The same code with the normals zeroed: 2.74, no spike. So it is holding the contacts itself, not the release, the second solve,
  the reuse of the first round's rows, the lanes or the plumbing.
- The CPU does not reproduce it: a 12 m/s gust with the neck capsule gives 2.67 m/s with and without contacts, but its guides rarely
  touch a collider (about 80 held solves a run; the GPU's combed gust holds about 2,000 points a frame).
- The math was checked against `J W J^T` with `W = w (I - n n^T)` block by block (diagonal, parent, grandparent, both sweeps).

**Cost** (`Hair::Simulate` ms, gust_loop, 4,096 guides; the three cells of a row from one launch; S19b's defaults 0.497 / 1.459-1.471 /
0.902-0.903 at 4 substeps, 0.345 / 0.990 / 0.603 at 2):

| groom | 4 substeps: defaults / contact / contact + 1 pass | 2 substeps: defaults / contact / contact + 1 pass |
|---|---|---|
| combed | 0.480 / 0.563 (+17%) / 0.483 (+1%) | 0.324 / 0.377 (+16%) / 0.334 (+3%) |
| curly | 1.417 / 1.625 (+15%) / 1.412 (0%) | 0.952 / 1.088 (+14%) / 0.988 (+4%) |
| wcurly | 0.864 / 0.930 (+8%) / 0.782 (-9%) | 0.577 / 0.607 (+5%) / 0.543 (-6%) |

- run_loop at 4 substeps: combed 0.582 / 0.636 (+9%; an earlier launch 0.552 / 0.547), wcurly 0.863 / 0.912 / 0.774.
- Plain 1 pass saves 16-17% (S18c, S18e); the contacts take that back on combed and curly.
- Contacts a frame (gusts, 4 substeps): combed about 2,000 points held (0.4% of point-substeps) and 680 second solves; curly 950 and
  300; wcurly 14 and 6. Wcurly's +8% with almost no contacts was the detection and the rows (every point wrote two rows a substep); reusing the
  first round's rows in the second saved under 1%. The final version writes rows only for guides with a contact; it was not costed
  (the option fails 5 and 7 anyway).

**Defaults and exactness.** No default changes. With the option off the solve's arithmetic is the S19b solve (the round loop breaks
after one round, the contact branches are not taken). Curly wind pair against S19b's `n4`: settle, penetration and inside counts
identical, floats differ from the seventh digit (11-14 fields; compiler or engine changes since), 0 checks failed. CPU `HairCoreTests`
23/23 (the drape now also checks one pass + contacts at 4 and 2 substeps; the slope checks the slip onset with contacts).

**For S19d / S19e.**
- Keep `fast_stretch_passes` 3 and `fast_contact_solve` off. Plain 1 pass still fails criterion 8 (CPU drape 20-30 mm/s), and 1 pass at
  2 substeps fails the CPU shake penetration with or without contacts.
- `fast_substeps: 2`: S19b's criteria 1-7 hold. The CPU drape at 3 passes is 6.86 mm/s (over the 5 that criterion 8 sets for one pass),
  but the GPU rest case at 2 substeps sleeps on every groom. Not a blocker for S19e; contacts would fix the CPU case but not as they stand.
- Open: what holding contacts does on the GPU. Next steps would be a guide trace of wavy wind_gust frames 263-264 (the first spike),
  and a CPU harness with many resting contacts under wind (hair laid on a sphere, gust into it).

### S19d results

Grid size for both solvers: cost and quality across cell sizes, and the defaults ([Collective grid (S5)](#collective-grid-s5)). Tools
and raw results: `hair_tools\hairS19d`.
- Runners: `q_cost.sh` (cost set; `mkvar.py` writes the variants: `nN` = `grid_max_resolution` N with `grid_voxel` 1 mm, so N cells span
  the same cube; `off` = `grid` false; `tiny` = `grid_pic` 1e-4, which runs the gather with the motion of no grid; `s2:` = 2 substeps),
  `q_one.sh` + `cost_driver.py` (up to 6 profiles a launch, grid metrics added), `q_qual.sh` + `one.sh` (one launch a solver, substep
  count, setting and groom: shake_mid, shake_hard, wind_steady, wind_gust with motion dumps and captures).
- Analysis: `costgrid.py`, `qa.py` (decay, wind, deviation, settle, artefacts, `vol.py`'s volume in motion), `vol.py`, `noise.py`
  (against S19c's / S19b2's earlier launches of the defaults), `imgs.py`.
- New scenario option: `hair_stress.cs` `HAIR_STRESS_DUMP_FRAMES` (guide dumps at motion frames, not waited for).

**Outcome.** No default changes. `grid_max_resolution` 32 is the cheapest side in every case measured and sits between the finer grid
(less damping, guides drift further apart) and the coarser one (10-17% more damping, which also changes motion). `grid_voxel` 0.02
never binds on these grooms: the cap sets the cell (2.7 cm on the head grooms, 4.6 cm on wCurly). The mid tier's 16 is not cheaper than
32 at 1,024 or 4,096 guides either, but is kept (see below). The grid off saves 10-25% in gusts and 68-76% at rest, and loses real quality.

**Cost** (`Hair::Grid` + `Hair::Simulate` ms, 4,096 guides; one launch a row, so a row's cells compare directly; cells in cm):

| groom, state, solver | 64 (half the cell) | **32 (default)** | 24 | 16 (mid tier) | 8 | off |
|---|---|---|---|---|---|---|
| combed gust fast (1.3 / 2.7 / 3.6 / 5.5) | 0.167+0.489 | **0.104+0.481** | 0.109+0.482 | 0.111+0.482 | - | 0+0.454 (-23%) |
| combed gust rod | - | **0.107+1.226** | 0.109+1.229 | 0.113+1.223 | - | 0+1.197 (-10%) |
| curly gust fast (1.3 / 2.7 / 3.7 / 5.6 / 12.0) | 0.269+1.392 | **0.188+1.399** | 0.213+1.414 | 0.209+1.437 | 0.387+1.457 | 0+1.474 (-7%) |
| curly gust rod | - | **0.185+2.998** | 0.208+2.978 | 0.205+2.993 | - | 0+2.830 (-11%) |
| wcurly gust fast (2.3 / 4.6 / 6.2 / 9.5) | 0.205+0.848 | **0.176+0.864** | 0.202+0.869 | 0.197+0.876 | - | 0+0.782 (-25%) |
| wcurly gust rod | - | **0.174+1.636** | 0.206+1.639 | 0.207+1.645 | - | 0+1.554 (-14%) |
| combed rest rod | 0.165+0.064 | **0.097+0.059** | 0.103+0.057 | 0.114+0.055 | 0.221+0.054 | 0+0.047 (-70%) |
| curly rest rod | 0.260+0.152 | **0.187+0.140** | 0.208+0.135 | 0.211+0.127 | 0.339+0.119 | 0+0.106 (-68%) |
| wcurly rest rod | 0.208+0.093 | **0.185+0.083** | 0.209+0.082 | 0.221+0.078 | 0.221+0.076 | 0+0.064 (-76%) |
| curly gust fast, 2 substeps | 0.268+0.981 | **0.189+0.970** | 0.211+0.956 | 0.207+0.987 | - | 0+1.193 |
| curly gust rod, 2 substeps | 0.270+1.902 | **0.190+1.911** | 0.207+1.911 | 0.206+1.914 | - | 0+1.779 |
| wcurly gust fast, 2 substeps | 0.202+0.564 | **0.175+0.568** | 0.200+0.584 | 0.197+0.587 | - | 0+0.497 |
| wcurly gust rod, 2 substeps | 0.205+1.031 | **0.174+1.054** | 0.210+1.063 | 0.206+1.070 | - | 0+0.973 |

- Where the grid's cost is. The splat (`Hair::Grid`: clear, splat, measure) is 0.10-0.19 ms at 32 and the same in motion and at rest:
  every guide splats each frame, asleep or not. At rest it is 60-75% of the simulation's cost. Coarser cells cost more (more points
  add into each cell's atomics at once: 8 cells 0.22-0.39 ms); finer cells cost more too (64^3 = 262k cells cleared and measured,
  +0.03-0.09 ms). The gather dispatch (`tiny` - `off`, same motion) is +0.03-0.08 ms on fast and +0.03-0.16 ms on rod in gusts. With the
  grid, the PIC also saves solver work where the motion has spikes (curly fast gust: Simulate 1.40 against 1.51 at `tiny`; without it a
  guide takes up to 9 substeps against 4).
- The grid's cost does not scale with substeps (it runs once a frame), so at 2 substeps it is a larger share: 16-26% of fast's and
  9-14% of the rod's Grid + Simulate in gusts.
- run_loop (wcurly, one launch a solver) was too noisy to rank sizes (Simulate +-0.10-0.35 ms); the splat there is 0.105-0.115 ms at 32
  and 0.12-0.17 at the others.
- Mid-tier guide counts (curly fast gust, `lod_force_level` 3: 1,024 simulated guides): 32 0.181 ms, 16 0.206. The splat's cost
  hardly depends on the simulated count: evaluated guides splat too.

**Quality** (4 substeps, one launch a setting and groom; ratio = the setting / the default 32; noise = this step's defaults against an
earlier launch of the same defaults):

| solver, groom | after-motion decay (shake_mid, shake_hard, wind_steady, wind_gust) | wind_gust fastest point / deviation | neighbour spacing shake_hard (groomed = 1) | settle s (shake_mid) |
|---|---|---|---|---|
| fast wavy: off / 16 / 64 | 1.20-1.22 / 0.87-0.88 / 1.02-1.07 | 2.02, 1.02 / 0.85, 0.99 / 1.11, 1.01 | 3.10 / 1.36 / 1.85 (32: 1.73) | 2.72 / 1.95 / 2.57 (32: 2.35) |
| fast curly: off / 16 / 64 | 1.24-1.28 / 0.89-0.90 / 1.00-1.01 | **5.39**, 1.00 / 0.97, 0.99 / 1.10, 1.01 | 3.15 / 2.16 / 2.55 (32: 2.12) | 2.28 / 1.57 / 1.87 (32: 1.82) |
| rod wavy: off / 16 / 64 | 1.17-1.21 / 0.83-0.89 / 1.03-1.05 | 1.06, 1.03 / 0.95, 0.99 / 0.99, 1.01 | 1.54 / 1.29 / 1.59 (32: 1.27) | 2.08 / 1.45 / 1.90 (32: 1.88) |
| rod curly: off / 16 / 64 | 1.15-1.43 / 0.93-1.11 / 1.01-1.12 | 1.01, 1.01 / 0.98, 0.99 / 1.01, 1.00 | 1.54 / 1.28 / 1.36 (32: 1.32) | 0.82 / 0.63 / 0.65 (32: 0.67) |
| launch noise (32 vs 32) | fast 0.98-1.03, rod 0.97-1.03 | fastest point 0.85-1.14, deviation 0.98-1.02 | - | within 0.05 (gust 0.15) |

- Without the grid both solvers damp 15-43% less, settle 0.15-0.5 s later, and their guides spread apart in motion (neighbour spacing
  in shakes up to 3.1x the groomed one on fast, against 1.7-2.1x with it). On fast a gust gives fastest-point spikes far outside
  launch noise (curly 5.4x, wavy 2.0x; the S18c/S19c spike measure); render-strand penetration in shake_hard goes to 22-24 mm on fast (11-14 with
  it; rod 11-16 against 10-11). The rod holds its guides together better without the grid (its twist and in-solve contacts), so its spacing changes less.
- 16 (twice the cell) damps 10-17% more (beyond noise; within S19a criterion 4's 15% median; rod curly's 0.13 s decays mixed, 0.93-1.11),
  settles 0.04-0.43 s sooner and keeps
  guides closer; wind response within noise. Different but plausible: more of a "one mass" look.
- 64 (half the cell) is within noise of 32 except slightly less damping (1-12%) and guides further apart in hard shakes (1.36-2.55
  against 1.27-2.12).
- Volume (300 motion dumps): the groom's RMS radius about the groomed shape's centre is 0.90-1.29x the groomed one, occupied 1 cm cells
  0.82-2.26x, at every setting. Case means differ by setting within 5%, except fast without the grid in hard shakes (4-10% wider). No
  pressure: the grid does not hold volume. Interpenetration proxy (neighbour pairs closer than a quarter of their groomed distance): at
  most 0.05% of pairs, at every setting.
- Captures (box-filtered mean |d| against the default; launch noise between two launches of the default: shakes 0.17-0.72): shakes at
  every setting within launch noise; wind (deterministic) off 0.12-0.23, 16 and 64 0.08-0.17.
- 2 substeps (curly, def and off a solver): the grid does the same as at 4: off decays 1.16-1.36x, fast's gust spike 4.2x, spacing in
  shake_hard 2.92 against 2.18 (fast) and 1.94 against 1.26 (rod). The default at 2 is within noise of 32 at 4 (decay, wind 1.00, spacing).
- All 20 valid quality launches passed their stress checks.

**Defaults.**
- Near tier: `grid_max_resolution` 32 and `grid_voxel` 0.02 stay. 32 is the cost minimum on every groom and state, and in the middle of
  the quality range. A finer grid costs more and only weakens what the grid does; a coarser one costs more and damps more.
- Mid tier: `tier_mid_grid_resolution` 16 stays. At 1,024 and 4,096 guides 32 is 0.02-0.04 ms cheaper and would remove a 10-17%
  damping step at the near/mid boundary. But a crowd's mid instances (fewer splatting points) pay 32's fixed per-cell cost about
  0.01 ms each. That was not measured on `hair_crowd.cs` / `hair_tiers.cs`, so it is a candidate, not a change.
- `grid` off stays an option only (cheapest, but it fails S19a criteria 4 and 5 and lets fast spike in gusts).
- Per solver: no difference in what is best; one setting serves both.

**For S19e.**
- The grid is a fixed per-frame cost: at 2 substeps it is 16-26% of fast's gust cost and 60-75% of the rest cost.
- The rest share is the next saving. Skip the splat (and the gather dispatch) for an instance whose guides all slept the last frame
  (the sleep counts are in `Hair.SimMetrics` on the GPU, bound in the grid pass). A guide waking in that frame would see no grid for
  one frame.
- The splat's atomics are the other lead: the fibre-volume channel repeats the mass amount when there is no orientation tensor.
- If mid-tier 32 is wanted: one `hair_crowd.cs` cost run at 16 and 32, then Tier F (`hair_crowd.cs` + `hair_tiers.cs`).
- Launches: 43 (17 cost, 26 quality; 6 quality launches lost, because the `qual` folder was missing and a stopped queue's children kept
  running).

### S19e results (Stage 12 summary)

The stage's wrap-up: the defaults that now meet S19a's criteria, S19d's two grid leads and the mid-tier question, the stage-end Tier R,
and the summary. Tools and raw results: `hair_tools\hairS19e` (`q_cost.sh` the final cost set, `fin_sum.py` its summary, `q_crowd.sh` +
`s9_crowd.py` the crowd run, `tierr.sh` Tier R in one slot, `cmpkey.py` stress cases against an earlier 2-substep run, `q_noskip.sh`).

**Defaults flipped.**
- `substeps` 2 (was 4) for both solvers (`HairSimSettings::substeps`, `ORGHAIR_SUBSTEPS`); `fast_substeps` stays 0 (follows `substeps`).
  Fast at 2 met criteria 1-7 in S19b, the rod at 2 with the theta step and the frames' twist predictor in S19b2. `substeps: 4` is the
  higher-quality setting.
- The scenarios that pinned 4 now pin 2: `hair_stress.cs` (`HAIR_STRESS_SUBSTEPS` default), `hair_sim.cs`, `hair_sim_lod.cs`,
  `hair_ties.cs`, `hair_zorah.cs`, the demo's restore after its pull-off step (`hair_demo.cs`), and the tool copies of `s11d_scene.cs` and
  `s11e_cover.cs`. `hair_physics.cs` keeps its own `HAIR_PHYSICS_SUBSTEPS` (4); Tier R ran it at 2.
- What else assumed 4, checked:
  - the adaptive count: the 8 mm travel rule and the 64 cap are absolute, so a guide that travels over 16 mm a frame takes what it took
    at 4; `relative_substeps` unchanged; the theta step and the twist predictor follow each substep's own length (`HairThetaOf`,
    `HairRodFramePredictOf`), so a guide raised to 4 or more runs backward Euler as before; `HairFramePlan::rodTheta` reads the base.
  - the sag-free rest fit: the fast rest offset takes the capped compliance at the frame's own h (`HairFastFoldBendCompliance`), the rod's
    rest state has no h; nothing to change (S19b measured drift at 2).
  - the theta reference (`HAIR_THETA_REFERENCE_SECONDS` 1/240) is a per-substep length, not a count: unchanged.
  - the guard: ticks and halving budget are per base substep, so at 2 the shortest part is 1/3,840 s and the budget 64 halvings a frame
    (`guard_capped` 0 in every Tier R stress case).
  - `RodStabilitySettings::substepSeconds` (opt-in load-time stability check) stays 1/240 (CPU tests calibrated there; `hair_stress.cs`
    passes its own from `HAIR_STRESS_SUBSTEPS`).
  - CPU tests use their own settings (HairCore 23/23).
- Not flipped: `fast_stretch_passes` 3, `fast_contact_solve` off (S19c: criteria 5 and 7 fail, the contacts cost back the pass saving).

**Grid leads (S19d's).**
- **Rest skip** (`grid_rest_skip`, default; [Collective grid](#collective-grid)): exact for an instance that stays asleep (it reads no
  grid), and a guide that wakes reads no grid for that one frame. Combed rod rest on the same build: `Hair::Grid` 0.083 -> 0.009 ms,
  `Hair::Simulate` 0.057 -> 0.047. The crowd at rest (`s9_crowd.py` still, 43 instances): Grid 0.010 ms, Simulate 0.036 (S17h 0.093 /
  0.050). Off against on (fast wavy + curly wind pair, deterministic): every stress metric equal, wind_gust fastest point 3.334 / 2.748
  m/s both. Kept on: rod Tier R matches S19b2's 2-substep runs (wind equal, motion within launch noise, release drift identical).
- **Fibre-volume atomic removed.** Without an orientation tensor the fibre volume was the mass amount added a second time; the channel
  is now the mass channel (`HAIR_GRID_FIBRE_VOLUME` = `HAIR_GRID_MASS`, 13 channels). Exact (the same integer sums). Gust `Hair::Grid`
  against S19d: combed 0.104 -> 0.080 (-23%), curly 0.188 -> 0.162 (-13%), wcurly 0.176 -> 0.144 (-17%). `HairGridTests` drops the CPU
  splat's second add with it.
- **Mid tier at 32: not taken.** One `s9_crowd.py` run (1 mid instance in view): `Hair::Grid` 0.081 at 16, 0.092 at 32. 16 stays, so no
  Tier F was needed.

**Cost, Stage 11 -> Stage 12** (`Hair::Simulate` ms, statistical profiler, solo, 4,096 guides, the final defaults. Stage 11 = S18e's
table. Stage 12 = this build's final set (`q_cost.sh`, 6 launches), except run_loop: S19b's `f2` (fast at 2) and S19b2's `r2p` (rod at 2)
before S19c-S19e, whose changes act only at rest (skip) and in the grid (atomic); their Grid there is before the atomic removal.)

| groom, state | rod 11 -> 12 | fast 11 -> 12 | fast/rod 11 -> 12 |
|---|---|---|---|
| combed rest | 0.058 -> 0.048 | 0.052 -> 0.039 | 0.90 -> 0.81 |
| combed shake_loop | 1.44 -> 1.563 | 0.51 -> 0.467 | 0.35 -> 0.30 |
| combed gust_loop | 1.196 -> 0.700 (-41%) | 0.462 -> 0.326 (-29%) | 0.39 -> 0.47 |
| combed run_loop | 1.30-1.36 -> 1.144 (-12 to -16%) | 0.49-0.54 -> 0.435 (-11 to -19%) | 0.39 -> 0.38 |
| curly rest | 0.143 -> 0.095 | 0.125 -> 0.076 | 0.87 -> 0.80 |
| curly shake_loop | 3.33 -> 2.909 (-13%) | 2.01 -> 2.239 (+11%) | 0.60 -> 0.77 |
| curly gust_loop | 2.887 -> 1.859 (-36%) | 1.31 -> 0.964 (-26%) | 0.45 -> 0.52 |
| curly run_loop | 2.86-3.12 -> 2.496 (-13 to -20%) | 1.26-1.43 -> 1.193 (-5 to -17%) | 0.45 -> 0.48 |
| wcurly rest | 0.087 -> 0.074 | 0.078 -> 0.053 | 0.90 -> 0.72 |
| wcurly shake_loop | 2.18 -> 2.224 | 0.99-1.07 -> 1.083 | 0.47 -> 0.49 |
| wcurly gust_loop | 1.570 -> 1.045 (-33%) | 0.84 -> 0.564 (-33%) | 0.53 -> 0.54 |
| wcurly run_loop | 1.59-1.87 -> 1.378 (-13 to -26%) | 0.75-0.90 -> 0.781 (+4 to -13%) | 0.48 -> 0.57 |

`Hair::Grid` ms (Stage 11: S19b's `n4`, the same grid code as S18e; Stage 12: rod / fast of the final set):

| groom | gust_loop 11 -> 12 | rest 11 -> 12 | shake_loop 12 |
|---|---|---|---|
| combed | 0.103-0.106 -> 0.082 / 0.080 | 0.095-0.098 -> 0.009 / 0.008 | 0.055 / 0.043 |
| curly | 0.182-0.188 -> 0.162 / 0.163 | 0.187-0.191 -> 0.008 / 0.008 | 0.086 / 0.095 |
| wcurly | 0.171-0.174 -> 0.149 / 0.144 | 0.185-0.186 -> 0.008 / 0.008 | 0.093 / 0.097 |

- Gusts, Grid + Simulate: rod -40 / -34 / -32%, fast -28 / -25 / -30% (2 substeps; the atomic).
- Rest, Grid + Simulate: rod -63 / -69 / -70%, fast -69 / -73 / -77% (the skip).
- run_loop: -5 to -26% (the base of 2, for guides whose travel relative to the pose path asks fewer).
- Shakes: within their +-10% noise but fast curly (+11%). Probably travel, not the base, sets a shake's
  count, so 2 saves little there (substep counts not compared).
- fast/rod in motion is now 0.30-0.57; gusts 0.47-0.54 (the rod gained more from 2 substeps).

**Options left, and their trades** (the defaults above; quality costs from S18a, S18c, S19b, S19c, S19d):

| option | cost | quality |
|---|---|---|
| `substeps: 4` | gusts rod +54 to +77%, fast +51 to +60% (S19b's 4-substep runs against this set) | the reference S19a's criteria measure against: release drift, damping and wind at 4; curly still differs from 8 (not converged) |
| `fast_stretch_passes: 1` | gusts -16 to -17% (S18c, S18e) | fails criterion 8: CPU drape 20.4 / 29.8 mm/s at 4 / 2 substeps, shake penetration 0.67 / 0.95 mm at 2 (S19c) |
| `fast_stretch_passes: 0` | gusts -23 to -27% | curls never sleep (wcurly rest 0.31 against 0.07 ms); shake penetration 0.9-1.2 mm |
| `fast_contact_solve` | +14 to +16% alone; with 1 pass about equal to the default | fails criteria 5 (wavy gust fastest point 2.16x) and 7 (curly shake_hard 1.98% frame stretch) (S19c) |
| `grid` off | gusts -7 to -33% (curly fast at 2 +3%); at rest now only about 0.008 ms | fails criteria 4 and 5: decay 1.16-1.36x, fast gust spikes 2-5.4x (S19d) |
| `tier_mid_grid_resolution: 32` | +0.011 ms a mid instance | removes a 10-17% damping step at the near/mid boundary (S19d) |

**Tier R** (final defaults, 2 substeps, team dispatch, async off, broad check). Passed:
- regress `reg_single`, `reg_sim`, `reg_crowd`, `reg_crowd_nosim`, `reg_tiers`, and `reg_sim_lod` (101 checks, 93 s whole);
- physics 8/16/32/64 (`HAIR_PHYSICS_SUBSTEPS=2`): static deviation 0.999-1.016x 4's, rod frequency and damping ratio within about 1%;
- rod and fast stress suites (9 launches each, 0 checks failed; `guard_capped` 0 everywhere);
- mesh stress (combed, shoulder, wstraight, wcurly);
- ties braid, ponytail_free, and ponytail after the metric fix below;
- `s11d_scene` (6 checks) and `s11e_cover` (combed: no point in the shell's material but kinematic roots on their rigid pose, as before).

Known failure, unchanged: `reg_sweep_off`, `reg_sweep_on` and the demo tour fail the moment `hair.debug` turns a view on
(`HairDebugOverlayPass` ... `Builtin::PerFrameBuffer`; see [S18e](#s18e-results-stage-11-summary)). The tour ran every state up to
wind_gust first.

- **Tie load-share metric under the theta step.** ponytail at first read a share of 0.562 (S18e 0.987). The clamp's reaction comes from a
  solve at theta h, so it carries theta^2 of the h^2 weight the metric divided by: 0.5625 at 2 substeps. `hairSimulateEnd.hlsli` now
  scales the weight by theta^2 where the theta step acts (rod: `rod_theta`; fast with a scratch row: `fast_theta`). Re-run: 0.999. A
  metric fix only; the tie's motion is unchanged.
- **Against earlier 2-substep runs.** Rod (`cmpkey.py` against S19b2's `n2p`): wind cases equal, motion within launch noise, release drift
  identical. Fast (against S19b's `n2`): wind mean speed, deviation and steady peaks equal to 4-7 digits. But the wind_gust fastest point
  is 3.334 against 2.721 m/s (wavy) and 2.748 against 2.360 (curly), each from one frame and one point (wavy frame 1005, step 311;
  curly frame 979, step 312). The next highest frames match S19b (2.82 / 2.72; 2.36 / 2.36). The frames already differ from the first
  settle frame, with the skip on or off, so this is a numeric change since S19b (S19c's solve code, or engine and compiler changes), not
  this step's.
- **Criterion 5 on this build** (one launch of fast at 4 substeps, the same pair): wind_gust fastest point 2.713 / 2.373 m/s, so 2
  substeps reads 1.23x / 1.16x on that one metric (limit +-10%). Deviation 1.001 / 1.001, mean-speed peak 0.994 / 0.998, steady
  1.00 / 0.99. 2 stays the default as the brief set: a one-frame, one-point excursion. It is an open lead, not cleared.
  ([S19f](#s19f-results) cleared it: a real tip whip that 4 substeps under-reads; 8 substeps reads 3.253 / 2.534.)

**Launches:** 51.
- Cost: 6, plus 1 trial (combed rod; it gave the skip's rest number).
- Crowd: 1 (its last two profiles timed out).
- Tier R: 40 (7 regress, 4 physics, 9 + 9 stress, 4 mesh, 3 ties, tour, scene, cover, `reg_sim_lod`).
- Follow-ups: 3 (skip off, the ponytail re-run, fast at 4).

**Open leads** (in [Open issues](#simulation-cost-stage-12-leads)).

### S19f results

Follow-up to S19e's open lead 1: fast's wind_gust fastest point at 2 substeps read 1.23x (wavy) and 1.16x (curly) the 4-substep run's,
from one point in one frame. Tools and raw results: `hair_tools\hairS19f` (`fdiff.py`/`fmag.py` frame series aligned by phase, `env.py`
one-frame excess against the neighbours, `spike.py` the fastest point in a guide dump, `trc.py`/`trc2.py`/`tipser.py` a fast guide trace
by substep and by frame, `stale.py` the theta fallback's size, `c5.py` criterion 5 against several runs, `crit.py` with the filtered
fastest point, `dropped\thetakeep.patch`).

**The spike is one tip whipping in the gust.** Guide dumps around the spike frame (wavy, motion frame 213 of 240, the gust rising
towards 19 m/s) name it: guide 2655's tip (point 8 of 9), 165 mm from the head, no contact, no stretch (strain under 1e-4), the only
guide of 4,096 whose travel rule raised its substeps (3, 5, 3, 7, 3, 2 over six frames: the rule follows its tip's speed). Its trace
shows the wavy tip's curl snapping under the wind load: the bend angle at point 7 flips 43 -> 21 degrees in one substep, and the tip
then flutters for about 0.3 s at 30-40 Hz with per-substep bend changes up to 36 degrees. The metric reads the fastest point's last
substep, so it samples this flutter once a frame.

**It is not a 2-substep artefact.** The same guide flutters at every step size (one launch each, `HAIR_STRESS_TRACE_GUIDE=2655`):

| substeps | guide's tip: max frame-end speed / max substep speed (m/s) | frames with bend-solve moves > 3 mm | groom's fastest point wavy / curly (m/s) |
|---|---|---|---|
| 2 | 3.33 / 3.33 | 103 of 260 | 3.334 / 2.748 |
| 4 | 2.53 / 2.91 | 78 | 2.713 / 2.373 |
| 8 | 3.25 / 3.62 | 0 (moves halve with h) | 3.253 / 2.534 |

The 4-substep run is the low one: its backward-Euler damping (theta 1) takes more out of a 30-40 Hz tip mode than the theta step at
2 does or than 8 substeps' shorter steps do. Against 8 substeps:

| run | fastest point | one-frame filtered | deviation peak | mean-speed peak |
|---|---|---|---|---|
| wavy 2 (S19e) | 1.025 | 0.954 | 0.982 | 0.973 |
| wavy 4 | 0.834 | 0.953 | 0.981 | 0.979 |
| curly 2 (S19e) | 1.084 | 0.932 | 0.979 | 0.967 |
| curly 4 | 0.936 | 0.941 | 0.978 | 0.969 |

(One-frame filtered: each frame's fastest point capped at the larger of its two neighbours'. `c5.py`.)

**Why S19b's 2-substep run showed less.** The whip happens in every run at the same gust moment (motion frames 211-214): S19b's 2-substep
run read 2.34 (wavy) and 2.08 (curly) there, the 4-substep runs 1.79-1.92 and 1.69-1.70. Its height in a given run is chaotic. This
build differs from S19b's at rounding level from the first settle frame (stretch 2.86e-6 against 2.83e-6 on 28 mm segments, tens of
nanometres, at both 2 and 4 substeps; S19c's exactness check had already seen floats move from the seventh digit with its option off),
and that is enough to move the one-frame maximum by 15-25% while the mean speed, deviation and every other wind metric agree to 4-7
digits. The code paths named as suspects were read with their options off: S19c's contact rows, lane sums and second round do nothing
(the round loop leaves after its first pass, the plain factor and solve are unchanged), S19b2's frame predictor and `HairRodCarryFrames`
arguments are rod-only, the grid skip and the 13-channel grid are exact (S19e), the sleep stamp row reads nothing the solver uses, and
the tie metric's theta^2 is a metric. The exact instruction that moved the rounding was not looked for: any such change moves the peak.
Across all runs the frame-to-frame spikiness is the same at 2 and 4 (frames over 1.15x their neighbours' median: wavy 36-38 at 2,
30-39 at 4; curly 32-34 and 25-30), and the envelope peaks match (wavy 2.543 / 2.534, curly 1.936 / 1.963).

**The theta row after a raised frame (measured, dropped).** Tracing the guide found one real flaw: the theta step writes its rows only
in theta substeps, so when the travel rule raises a guide to 4 or more substeps (theta 1) and the next frame drops back to 2 or 3, its
row is two frames old and the prediction takes f = -a ("as at rest"). On the whipping tip that shifts the first substep's prediction
by 0.1-0.6 mm at theta 0.875 and up to 2-4 mm at 0.75 (`stale.py`). A fix (fast kernel only; rod kernels byte-identical): a
backward-Euler substep of a guide whose base substep takes the theta step keeps the prediction and the constraint acceleration in its
row. One launch: the whip unchanged (tip 3.28 against 3.33 m/s, 96 against 103 flutter frames; wavy 3.282, curly 2.360). No measured
gain, a default arithmetic change at 2 substeps that would need Tier S, so it was dropped (`dropped\thetakeep.patch`). The rod's theta
step (`HairRodThetaStart`) has the same fallback.

**Criterion 5.** S19a's intent is the wind response; the raw fastest point is a one-frame, one-tip extreme that moves 15-25% under
rounding changes and that the 4-substep reference under-reads. From S19f the criterion reads the one-frame filtered fastest point
(`crit.py` prints both): 2 against 4 is 1.001 (wavy) and 0.991 (curly), deviation 1.001 / 1.001, steady 1.00 / 0.99 (S19e). Fast at 2
substeps meets criterion 5; nothing changes in the solver.

Tools also changed: `hair_stress.cs` reads a fast guide trace's full length (the fast solver writes no meta rows, so `Trace()` took the
old 2 / 8 row layout and cut the trace short) and reports each repeat's speed peaks (`speed_max_peak_mps`, `speed_mean_peak_mps`,
`speed_max_series`). A repeat of a wind case starts its gust from still air without the first run's settle under wind, so curly's
repeat is not a like-for-like sample (mean-speed peak 1.14 against 0.62).

**Launches:** 6 (dumps around the spike with one repeat; the guide trace, cut short by the scenario; the trace at 2 and at 4; the
theta-row fix; 8 substeps).

## Units and axes

- **Units.** `GroomSource`, `ScalpMesh`, `BuiltGroom` and `.groom` files are in metres; widths are diameters. `LoadAlembicGroom` multiplies positions and widths by `AlembicGroomImportSettings::unitScale` (default 0.01, the UE groom schema is in centimetres). `LoadHairFile` does not convert (`hair.load` does, see [Commands](#commands)); the procedural generator works in whatever units its settings are given (defaults metres).
- **Axes.** The renderer is right-handed with +Y up and -Z forward. Its USD importer rotates Z-up stages onto +Y up; its Assimp importer applies no axis conversion. Alembic has no up-axis metadata, so `AlembicGroomImportSettings::upAxis`: `GroomUpAxis::Y` (default) keeps positions, `::Z` applies the USD importer's rotation `(x, y, z) -> (x, z, -y)`. Neither option mirrors.
- **Scalp mesh.** A triangle list with counter-clockwise front faces, in the same space and units as the groom.

## Build and test

`HairCore`, `HairCoreTests` and `HairModule` are in [`Plugins/Hair/CMakeLists.txt`](../Plugins/Hair/CMakeLists.txt) with explicit source lists: add new files there by hand, and new shaders or shared headers to the staging lists below them. That file also builds the module on its own (as the root of the ORGHair repository, with OpenRenderGraph and ORGModuleServices from `external/` or `ORGHAIR_*_DIR`) and defines `hair_stage_module_shaders(<target> <dir>)`, which hosts call to stage the shaders. `HairModule` links ORG and OMS only; BasicRenderer's `BrHairIntegration` ([`BasicRenderer/src/Integrations/Hair/CMakeLists.txt`](../BasicRenderer/src/Integrations/Hair/CMakeLists.txt)) links the renderer. From a SARP checkout, in a Visual Studio developer environment (the Ninja presets need it):

```powershell
cmake --build build\ninja-renderer-host --config RelWithDebInfo --target HairCoreTests HairModule BasicRendererDemo
ctest -C RelWithDebInfo --test-dir build\ninja-renderer-host -R HairCore --output-on-failure
```

Build these targets on their own: SARP's default targets link and deploy the renderer host (see SARP's `AGENTS.md`). The plugin has no CPU tests; its check is the [scenarios](#scenarios), run in a copy of the demo in the runtime root (`build\<preset>\BasicRenderer`). Run at most two demo instances at once for correctness runs (4.1 GB of GPU memory each); the D3D12 debug layer's error 1047 stops scenarios in the first frames ([debug layer](#image-checks-fixtures-and-scenario-runs)).

`HairCoreTests` is one executable with its own checks and no test framework: `HairCoreTests.cpp` (`main`, generator, `.hair`, `GroomSource`), `GroomBuilderTests.cpp` (builder, LOD, `.groom`), `AlembicGroomTests.cpp` (writes its own archives with `OCurves`), `HairBsdfTests.cpp` (~5 s), `HairScatterTests.cpp` (multiple scattering, density-volume arithmetic), `HairRodTests.cpp` (rest state and CPU substep in `HairRodCpu.h`, which the other rod tests share), `HairRodPhysicsTests.cpp` (derivative checks, single-strand physics suite, trace replay), `HairRodContactTests.cpp` (unilateral contact, friction, twist equilibrium), `HairRodRestTests.cpp` (energy conservation of the elastic forces, rest-state inverse, stability check), `HairRodLingerTests.cpp`, `HairRodStretchTests.cpp`, `HairCosseratTests.cpp`, `HairFastTests.cpp` (the fast solver on its CPU reference `HairFastCpu.h`: deflection and frequency against the rod at 4-64 segments, stretch bound, rest, slope, drape, rest fit, wind, S17g's ties and bundles against the rod in one harness and S17i's sliding release; `HAIR_FAST_ONLY=1`; `HAIR_FAST_STUDY=1` prints S17d's calibration and variant studies, `=3` S17d2's resolution study, `=4` S17e's rest fit, `=5` S17g's tie study, `=6` S17i's release study, `=9` S19c's contact study: drape, rest, release, shake/drop/gust a variant of passes and contacts, `HAIR_FAST_STUDY_SUBSTEPS`, `HAIR_FAST_STUDY_VARIANT`, `HAIR_FAST_STUDY_GROOM`, `HAIR_S19C_DRAPE_ONLY`, `HAIR_S19C_NO_MOTION`, `HAIR_S19C_WIND`/`_GUST`/`_NECK` for a stronger gust), `HairGridTests.cpp`, `HairVariationTests.cpp`, `HairTieTests.cpp`, `HairMeshFieldTests.cpp`, `HairInterpTests.cpp`, `HairDragTests.cpp` (drag, shielding, air exchange, array drag, S10a's exposure), `HairContactTests.cpp` (S10b's guide contacts: the two-guide crossing, friction history, energy, `HAIR_CONTACT_ONLY=1`), and S10a's guarded substep in `HairRodStretchTests.cpp` (`HAIR_ROD_S4D_ONLY=1`: the gale and 1,000 g on four curly guides). Each rod, grid, variation, tie, mesh-field, interpolation and drag test file has an `*_ONLY=1` environment switch to run alone (`HAIR_ROD_PHYSICS_ONLY`, `HAIR_ROD_CONTACT_ONLY`, `HAIR_ROD_REST_ONLY`, `HAIR_GRID_ONLY`, `HAIR_VARIATION_ONLY`, `HAIR_TIE_ONLY`, `HAIR_MESH_FIELD_ONLY`, `HAIR_INTERP_ONLY`, `HAIR_DRAG_ONLY`; `*_VERBOSE=1` where present). ctest registers one test per group (`HairCoreTests.<group>`, `HairCoreTests --group <group>`; `--list` names them), each its own process, so `ctest -j` runs them in parallel (about 45 s at `-j16`, bounded by `Fast` and `Tie`, against about 170 s in one process); `HairCoreTests.List` fails when a group is added to `kGroups` in `HairCoreTests.cpp` but not to `HAIR_CORE_TEST_GROUPS` in the CMake file, or the reverse. Tools in `Plugins/Hair/tools/`: [`HairGroomCheck`](#hairgroomcheck), `HairLoadProbe`, `hair_exposure_probe.py`, `hair_support_probe.py`. Temporary files go to the system temp directory.
