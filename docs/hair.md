# Strand hair

`Plugins/Hair/` is a proof of concept for strand hair: grooms made of individual curves, with a level of detail that
removes strands and vertices continuously and a guide set sized for simulation that follows the view. It is a plugin
beside `Plugins/ProceduralWind/` and is expected to be reworked several times.

Two libraries exist:

- `HairCore`, the offline half: a static library with no device and no renderer dependency. It imports a groom,
  builds the arrays the GPU consumes, and reads and writes them as a `.groom` file. `HairCoreTests` checks it.
- `HairPlugin`, the renderer half ([Runtime](#runtime)): it loads grooms, attaches them to scene entities and uploads
  them. Every frame it selects a level of detail per cluster for the main view, simulates as many of the guides as the
  view asks for when [simulation](#simulation) is on (and none of a groom the view does not show), evaluates the selected
  strands into a pool, rasterizes them into a hair visibility target, and brings that target into the frame by one of
  two paths. The demo (`BasicRendererDemo`) registers it; SARP's renderer host does not.

**Two paths bring hair into the frame, chosen with `hair.render`.** On the layered path hair shadows itself and casts
the sun's shadow on everything else; on the surface path it casts none.

- **The surface path** (the default) draws hair as an ordinary opaque surface with a placeholder material. The
  [resolve](#the-resolve) gives every hair pixel a surface record, depth and a motion vector, so deferred shading lights
  it, shadows fall on it and the upscaler follows it. A strand thinner than a pixel is drawn into a one-pixel footprint
  and written there with the probability of its coverage ([The rasterizer](#the-rasterizer)), so that over the frames
  the upscaler integrates it has its true weight; a pixel still holds one opaque sample, hair or not.
- **The layered path** keeps a pixel's three nearest strands and the summed coverage of all of them, lights every drawn
  strand vertex with a light loop of hair's own, and blends the layers over the lit frame
  ([The layered path](#the-layered-path)). Nothing is accepted at random, hair is not in the frame's surface data, and
  only the pixels hair mostly covers take its depth and motion vector. A fibre's response to light is hair's own
  ([The hair shading model](#the-hair-shading-model)): the R, TT and TRT lobes of the real-time Marschner model, with a
  material per groom. Hair shadows itself there, and light scattered from fibre to fibre is accounted for, through a
  volume of hair density per groom that is rebuilt every frame ([The density volume](#the-density-volume),
  [Multiple scattering](#multiple-scattering)). [Layered path measurements](#layered-path-measurements) has what the
  path buys and costs against the surface path, [Hair shading measurements](#hair-shading-measurements) what the model
  looks like and costs, and [Self-shadowing measurements](#self-shadowing-measurements) the same for the volume. On
  this path hair is also drawn into the sun's virtual shadow map, with its coverage dithered
  ([Shadow casting](#shadow-casting), [Cast shadow measurements](#cast-shadow-measurements)); spot and point lights get
  no shadow from hair.

Strands follow their roots rigidly unless simulation is turned on (`hair.sim`):
then the groom's guides are simulated on the GPU, collide with spheres and capsules, and the other strands follow them.
How many guides are simulated follows how large the groom is on screen, and a groom the view does not show is not
simulated ([Simulation LOD](#simulation-lod)).

POC limits that shape the code: a whole groom is held in memory and on the GPU, there is no paging, streaming or
culling hierarchy, and little is tuned for speed: the layered path's rasterizer is, for hair that hides hair
([The culled rasterizer](#the-culled-rasterizer), [Rasterizer cost measurements](#rasterizer-cost-measurements)).

## Pipeline

```
procedural generator ─┐
Cem Yuksel .hair ─────┼─> GroomSource ──BuildGroom──> BuiltGroom ──SaveGroomFile──> .groom
Alembic groom ────────┘        (+ optional ScalpMesh)            <──LoadGroomFile──
```

[`GroomSource`](../Plugins/Hair/include/Hair/GroomSource.h) is the importer-neutral groom: polylines ordered root to
tip (`strandPointOffsets`, `positions`, `widths` as diameters), optional per-point `colors`, and optional per-strand
`guideFlags`, `groupIds`, `rootUVs`, `closestGuides` and `closestGuideWeights`. An optional array is either empty or
has one entry per strand. `ValidateGroomSource` checks the sizes, that every strand has at least two points, and that
closest-guide indices are strand indices or -1.

### Importers

| Source | Entry point | Notes |
|---|---|---|
| Procedural | `GenerateGroomOnSphereCap`, `GenerateGroomOnTriangles` in [`ProceduralGroom.h`](../Plugins/Hair/include/Hair/ProceduralGroom.h) | Test fixtures: straight, wavy or curly strands growing along the surface normal. With `droop` above 0 (the default is 0) the growth direction is pulled toward `droopDirection` step by step, so strands hang; a drooping strand is kept outside the sphere, 1% to 5% of its radius above it, or on the outer side of its root's face. Strand `i` depends only on `(seed, i)`. Fills no optional array. |
| Cem Yuksel `.hair` | `LoadHairFile` in [`HairFileReader.h`](../Plugins/Hair/include/Hair/HairFileReader.h) | Positions and thickness are kept in the file's own units and axes: nothing converts them. Per-point colour is kept, transparency is dropped. Strict: a strand with zero segments or a non-finite value rejects the file. The models are free for research use and are not in the repository. |
| Alembic | `LoadAlembicGroom` in [`AlembicGroomReader.h`](../Plugins/Hair/include/Hair/AlembicGroomReader.h) | The UE groom schema, below. |

### Alembic grooms

`LoadAlembicGroom` walks the archive, reads every `ICurves` object at its first sample, applies its parent
transforms, and appends the curves in traversal order into one `GroomSource`.

- **Curve types.** Linear curves are read as they are. For cubic and variable-order curves the stored control
  vertices are used as the polyline; the basis is not evaluated.
- **Widths** come from `groom_width`, else the curves schema's own width property, else the schema's 1 cm fallback.
  Widths are converted to metres but not scaled by the parent transforms.
- **Per-strand attributes:** `groom_guide`, `groom_group_id`, `groom_root_uv`, `groom_closest_guides` and
  `groom_guide_weights`. An attribute is found on the curves object (arbitrary geom params, then user properties) or
  on the nearest parent transform that has it. It may hold one value for the object, one per curve or one per point,
  told apart by the value count; any integer type and 32- or 64-bit floats are accepted, as a scalar property, an array, or an indexed
  geom param. A count that fits none of the three is an error that names the object and the attribute.
- **Closest guides** are kept only when `groom_guide_weights` is present too. Their values are `groom_id` values when
  the file has `groom_id`, otherwise curve indices in archive order; the importer turns both into strand indices of
  the `GroomSource`, and a reference to a curve that is not in it becomes -1.
- **Missing attributes.** An optional array stays empty when no curves object authors its attribute. When some
  objects do and others do not, the others get 0 (not a guide, group 0, UV 0, no closest guides).
- **Skipped curves.** A curve with fewer than two points is left out and counted in
  `AlembicGroomImportInfo::skippedStrandCount`.
- **Not read:** `groom_color`, any sample after the first, curve periodicity and basis.
  `groom_version_major` / `groom_version_minor` are reported in `AlembicGroomImportInfo` and not otherwise checked.
- **Errors:** a missing file (`cannot open file`), a file that is not an Ogawa archive, an archive with no curves, an
  archive whose curves all have fewer than two points, and malformed attributes. The library is built without HDF5,
  so pre-Ogawa Alembic files are not readable.

Alembic and its Imath come from vcpkg and are linked by `HairCore` (privately) and its tests only. When
BasicRenderer is built inside SARP the manifest in effect is SARP's, so the dependency is listed in both
[`vcpkg.json`](../vcpkg.json) and SARP's `vcpkg.json` (`renderer-host` feature).

### Builder

`BuildGroom` in [`GroomBuilder.h`](../Plugins/Hair/include/Hair/GroomBuilder.h) turns a `GroomSource`, an optional
`ScalpMesh` and `GroomBuildSettings` into a `BuiltGroom`. It is deterministic. The stages, in order
([`GroomBuilder.cpp`](../Plugins/Hair/src/GroomBuilder.cpp)):

1. **Check inputs:** `ValidateGroomSource`, at least one strand, finite positions and widths, settings in range, a
   well-formed scalp mesh.
2. **Rank.** A greedy farthest-point ordering of the root positions (`RankStrands`): each next strand is the one
   farthest from every strand already ordered, so any prefix of the ranking covers the roots evenly. Strands with
   `guideFlags` set are ordered first, among themselves by the same rule.
3. **Cluster.** Strands are split in half along the widest axis of a six-dimensional feature (root position, and tip
   minus root scaled by `clusterShapeWeight`, default 0.5) until every part has at most
   `HAIR_MAX_STRANDS_PER_CLUSTER` (64) strands. A groom with more than 64 strands therefore gets clusters of 32 to
   64. Each cluster's strands are then sorted by rank.
4. **Guide-capable set and levels.** The first `maxGuideCount` ranks (default 4096, clamped to the strand count).
   Level `j` ends at rank `guideLevelBase * 4^j` (base 64), so the default levels hold 64, 192, 768 and 3072 guides.
5. **Guide bindings.** Level 0 guides have no parents. Every other guide binds to the (up to) three nearest roots of
   the level directly below, with normalized inverse-distance weights.
6. **Per cluster:**
   - **Vertex level** `k`: the largest any of its strands asks for (one segment per `maxSegmentAngleRadians`, default
     0.35, of total turning, and never more segments than the source strand has), clamped to
     `[minVertexLevel, maxVertexLevel]` (defaults 3 and 5; the format allows up to `HAIR_MAX_VERTEX_LEVEL`, 10).
   - **Resample** every strand to `2^k + 1` points evenly spaced by arc length (`ResampleStrand`); root and tip are
     the source's.
   - **Strand record:** point offset, rank, width (the widest diameter along the strand), cluster index, and guides.
     A guide-capable strand binds to itself with weight 1. Any other strand uses its authored closest guides when all
     of them are guide-capable and the weights are finite, non-negative and not all zero; otherwise it binds to the
     three nearest guide-capable roots by inverse distance. Weights are normalized to sum to 1.
   - **Root binding.** With a scalp mesh: the nearest triangle (a linear scan with a bounding-sphere reject), its
     barycentrics, the four largest barycentric-weighted skin influences, and the triangle's normal and tangent.
     Without one: joint 0 with weight 1 and a frame around the direction the strand leaves its root.
   - **Bounds and quantization:** the box and sphere around the resampled centrelines (strand width is not
     included), and each point packed into 16 bits per axis across that box.
   - **Aggregate:** see below.

Source colours, group ids and root UVs are not carried into the built groom.

## Data model

A `BuiltGroom` is exactly the arrays in [`HairGPUTypes.h`](../Plugins/Hair/include/Hair/HairGPUTypes.h), in groom
rest space. All indices are groom-relative.

| Array | Element (bytes) | Indexed by |
|---|---|---|
| `clusters` | `HairClusterHeader` (80) | cluster |
| `aggregates` | `HairClusterAggregate` (208) | cluster |
| `strands` | `HairStrandRecord` (48) | built strand: cluster by cluster, sorted by rank inside each cluster |
| `rootBindings` | `HairRootBinding` (80) | built strand |
| `guideBindings` | `HairGuideBinding` (32) | rank, for the guide-capable set only |
| `guideStrandIndices` | `uint32` | rank -> index into `strands` |
| `guideLevelOffsets` | `uint32` | level; level `j` owns ranks `[offsets[j], offsets[j + 1])`, so there is one more entry than levels |
| `points` | `HairPackedPoint` (8) | `HairStrandRecord::pointOffset` |

- **Rank** is the global progressive order from builder stage 2; rank 0 is kept longest. It drives both strand LOD
  and the guide set.
- **Cluster.** `strandOffset` / `strandCount` name a contiguous, rank-sorted run of `strands`. `vertexLevel` is `k`:
  every strand of the cluster has `2^k + 1` points (`HairStrandPointCount`), stored back to back. `randomOffset` is
  the per-cluster stagger of the LOD rule. `parentIndex` is reserved for a culling hierarchy and is always
  `HAIR_INVALID_INDEX`.
- **Guide-capable set and levels.** Guide indices everywhere are ranks, not strand indices: `guideIndices` in a
  strand record, `parentIndices` in a guide binding, and the index into `guideBindings` itself. Guides are ordinary
  render strands, so a guide and its parents can have different point counts (they take their clusters' vertex
  levels); anything interpolating between them has to sample by curve parameter, not by point index.
  `HairGuideBinding`'s level, parents and `randomOffset` are what [simulation LOD](#simulation-lod) runs on: a guide
  of level `k` is simulated while its instance's simulation level is at least `k + randomOffset`, and follows its
  parents otherwise.
- **Bindings.** Unused guide or parent slots hold `HAIR_INVALID_INDEX` with weight 0. `HairRootBinding` carries the
  rest position, four joints and weights, a rest normal and tangent, and the scalp triangle with barycentrics
  (`triangleIndex` is `HAIR_INVALID_INDEX` without a scalp mesh).
- **Aggregate.** `HAIR_AGGREGATE_CONTROL_POINT_COUNT` (4) control points from root to tip. Each has the mean of the
  cluster's strands at that curve parameter and the PCA ellipse of their offsets across the centreline, as two axis
  vectors scaled to two standard deviations. `density` is the strand count over the mean ellipse area.
- **Packed points.** `position = quantizationOrigin + quantizationScale * (x, y, z)` with 16-bit `x`, `y`, `z`, and
  `diameter = strand width * w / 65535` with a 16-bit `w`. Decode with `DecodeHairPointPosition` and
  `DecodeHairPointWidth` in `GroomBuilder.h`.

For scale, a generated 50,000-strand curly groom with default settings builds to 1,024 clusters, 1,650,000 points
(every cluster at vertex level 5), 4,096 guides in four levels, and a 20,042,564-byte file. `HairCoreTests` prints
this summary on every run.

## The `.groom` file

[`GroomFile.h`](../Plugins/Hair/include/Hair/GroomFile.h): one little-endian file, a 320-byte `GroomFileHeader`
followed by the raw arrays, uncompressed.

| Header field | Type | Meaning |
|---|---|---|
| `magic` | `char[8]` | `BRGROOM\0` |
| `schemaVersion` | `uint32` | `kGroomSchemaVersion`, currently 6 (2: the guide rest array; 3: the guide rod rest array; 4: the physical material, and no guide rest array; 5: the guides' own rest points; 6: the rig: ties, guide constraints and bundles, [Ties, bundles and braids (S7)](#ties-bundles-and-braids-s7)) |
| `headerBytes` | `uint32` | 320 |
| `fileBytes` | `uint64` | size of the whole file |
| `boundsMin`, `boundsMax` | 3 floats each | groom bounds |
| `arrays[14]` | `{ uint64 byteOffset; uint32 count; uint32 stride; }` | one per array |
| `material` | `GroomPhysicalMaterial`, 12 floats | the guides' physical material in SI ([The rod solver](#the-rod-solver)); a file whose material is out of range is refused |

The arrays are written in `GroomFileArray` order: clusters, aggregates, strands, root bindings, guide bindings, guide
strand indices, guide level offsets, points, guide rod rest (`HairGuideRodRest`, 32 bytes: one row per point of every
guide, guides in rank order; the sag-free rest state of [The rod solver](#the-rod-solver), which the builder solves for
every groom, built at load or saved; since step S6 also each guide's varied material, its `friction` and `mass` factors in
what was padding, 0 meaning 1, so older files read as unvaried: [Variation (S6)](#variation-s6)), guide rest points and
guide point counts (step S4f), and since step S7 the rig: ties (`HairTie`), guide constraints (`HairGuideConstraint`, by
rank; empty without a rig) and bundles (`HairBundle`) ([Ties, bundles and braids (S7)](#ties-bundles-and-braids-s7)).

**Versioning rule:** bump `kGroomSchemaVersion` with any change to `GroomFileHeader`, to the array list, or to a
struct in `HairGPUTypes.h`. The loader accepts only the current version; there is no migration. The runtime-only
structs in `HairRuntimeGPUTypes.h` are not in the file and need no bump.

`LoadGroomFile` rejects a wrong magic, version or header size, a file whose size differs from `fileBytes`, an array
whose stride is not the reader's struct size or that lies outside the file, and then anything `ValidateBuiltGroom`
rejects (array sizes that disagree, clusters that do not partition the strands, strands that run past the points,
guides outside the guide-capable set, parents outside the level below). A failed load leaves the groom empty.

## LOD invariants

The selection rule is `HairLodStrandCount` in [`HairLod.h`](../Plugins/Hair/include/Hair/HairLod.h): at detail level
`l` in (0, 1] a cluster of `N` strands with offset `d` draws `ceil(l * (N + d))` strands, clamped to `[1, N]`, and
they are the first that many of the cluster. The rule itself, and the others a view needs (the detail level from strand
spacing, the boundary strand's weight, the width scale, the vertex level and its geomorph), are in
[`HairLodShared.h`](../Plugins/Hair/include/Hair/HairLodShared.h), which compiles as C++ and as HLSL: the select shader
includes the same file, so the two cannot drift. [Selection](#selection) says how the runtime uses them.

The tests are in [`GroomBuilderTests.cpp`](../Plugins/Hair/tests/GroomBuilderTests.cpp) unless noted;
`CheckBuiltGroom` runs on every groom built there.

| Invariant | Proved by |
|---|---|
| Rank is a permutation of the strands. | `CheckBuiltGroom` |
| Any rank prefix covers the roots: for a prefix of `m` strands (16, 64, 256, 1024, 4096, while the groom has at least twice as many), no root is further than `kPrefixCoverageFactor` (1.25) times `sqrt(rootArea / m)` from a kept root. Promised only when the source flags no guides. | `CheckBuiltGroom`, from `TestBuildAllStyles` |
| Flagged source guides take the lowest ranks. | `CheckBuiltGroom`; `TestAuthoredGuides`; `TestImportedGroomBuilds` in [`AlembicGroomTests.cpp`](../Plugins/Hair/tests/AlembicGroomTests.cpp) |
| Clusters partition the strands, hold 1 to 64 each, and are sorted by rank. | `CheckBuiltGroom`, `ValidateBuiltGroom` |
| The drawn strand count never falls as `l` rises, per cluster and in total, is at least 1, and is all strands at `l = 1`. | `TestLodHelper`, `CheckBuiltGroom` |
| The power form of the detail level (`HairLodDetailLevelPower`) is the spacing rule at exponent 1, never above it at a higher exponent, never below the floor, and still 1 from the same spacing up. | `TestSharedLodRules` |
| The shared rule (`HairLodStrandCountShared`) is `HairLodStrandCount` and is the formula above. Whole strands plus the boundary strand's weight never fall and never jump as `l` rises; the weight is in (0, 1] and is 1 at `l = 1`. The drawn vertex level is at most the stored one, and the drawn level less the geomorph is the fractional level. | `TestSharedLodRules` |
| The strands drawn at a lower `l` are a subset of those at a higher `l`, and are always the cluster's lowest ranks. | `CheckBuiltGroom` (rank-sorted clusters plus the prefix rule) |
| Every strand of a cluster has `2^k + 1` points with `k` inside the settings' range, packed back to back. | `CheckBuiltGroom` |
| Guide levels end at `guideLevelBase * 4^j`; every parent is in the level directly below; level 0 has none; parent weights sum to 1. | `CheckBuiltGroom`; `ValidateBuiltGroom` enforces the level rule on load (`TestGroomFileRejections`) |
| Every strand's guides are in the guide-capable set and its weights sum to 1; a guide-capable strand binds only to itself. | `CheckBuiltGroom` |
| Authored closest guides are kept exactly when all of a strand's guides are guide-capable, with normalized weights. | `TestAuthoredGuides`; `TestImportedGroomBuilds` for a groom that came through Alembic |
| Cluster box, cluster sphere and groom bounds contain every decoded point. | `CheckBuiltGroom` |
| A decoded point is within half a quantization step per axis of the resampled point. Built strands stay within a stated distance of the source: 0.01 mm for straight strands, 2 mm for the coarse curved fixtures, 0.5 mm for densely sampled ones. | `CheckBuiltGroom`, `TestResampleConverges` |
| Building is deterministic, and save, load, save reproduces the file byte for byte. | `TestBuildAllStyles`, `CheckRoundTrip` |

Vertex LOD (dropping from `2^k + 1` to `2^(k-1) + 1` points with a geomorph) is runtime work on this data
([Evaluation](#evaluation-and-the-strand-pool)): the built data guarantees the point count that makes it possible. The
runtime rules are checked on the GPU by the [scenario](#checking-it), not by `HairCoreTests`.

## Runtime

`HairPlugin` is three pieces, all in namespace `br::hair`:

| Piece | File | Role |
|---|---|---|
| `HairRuntime` | [`HairRuntime.h`](../Plugins/Hair/include/Hair/HairRuntime.h) | Owns the groom assets, the instances and the GPU buffers. One per application, shared by every frame graph. |
| `HairExtension` | [`HairExtension.h`](../Plugins/Hair/include/Hair/HairExtension.h) | The `org::IRenderGraphExtension` that adds the hair passes to a frame graph ([Passes](#passes)). |
| `RegisterHairCommands` | [`HairCommands.h`](../Plugins/Hair/include/Hair/HairCommands.h) | The control commands, for the control pipe and C# scenarios. |

A host creates the runtime, adds the extension to its recipe in the Visibility epoch, and registers the commands. The
demo does this in `BasicRenderer.cpp`:

```cpp
const auto hairRuntime = std::make_shared<br::hair::HairRuntime>();
recipe.AddExtension("Hair", [hairRuntime] { return std::make_unique<br::hair::HairExtension>(hairRuntime); },
    br::render::kVisibilityEpoch);
renderer.Initialize(hwnd, width, height, std::move(recipe));
hairRuntime->Initialize(renderer);                      // the scene hook
br::hair::RegisterHairCommands(commands, hairRuntime);
// ... and hairRuntime->Shutdown() before renderer.Cleanup().
```

**Raster only.** The path-traced recipe drops every recipe extension (`MakePathTracedRecipe`), so in path tracing
mode the hair passes do not exist and `hair.stats` shows `frames` standing still. Path tracing is the default where
the device supports it: start with `SARP_RT_PATH_TRACING=0`, or turn the `enablePathTracing` setting off.

### Commands

A failed command answers `"ok": false` with the reason. There are no hair settings: the renderer has no public way
for a plugin to register one, so the LOD controls are a command too.

| Command | Fields | Reply |
|---|---|---|
| `hair.load` | `path` (a `.groom`, `.hair` or `.abc` file), or `procedural`: `{style, strands, seed, points, length, radius, center, axis, cap_angle_degrees, root_width, tip_width, wave_amplitude, wave_count, droop, down, exit_degrees, comb}`. For `.hair` and `.abc`: `unit_scale`, `up_axis` (`"y"` or `"z"`), `offset` (`[x, y, z]`). For everything but a `.groom`: `max_guides`, `max_vertex_level`, `min_vertex_level` (the builder's `maxGuideCount`, `maxVertexLevel` and `minVertexLevel`; equal levels give every strand `2^level + 1` points). Since step S4f also `guide_segments_per_turn`, `guide_min_segments`, `guide_smoothing`, `guide_select_shape`, `guide_bind_shape` (the guides' own geometry and the guide set and binding by shape; defaults since step S5 6, 8, 4, 0, 1; [Groom validation and dense-groom preprocessing (S4f)](#groom-validation-and-dense-groom-preprocessing-s4f)). For any source: `physical`, the guides' physical material (`{fibre_radius, fibre_density, youngs_modulus, shear_ratio, fibre_count, bonding_exponent, twist_bonding_exponent, static_friction, kinetic_friction, drag}`, SI; the defaults with the fields given; see [The rod solver](#the-rod-solver)). For any source: `rod_stiffen` (above 0: local stiffening's safety factor, step S4a) with `rod_stiffen_scale` (metres a groom-space unit, 1 by default). For any source: `rod_inverse` (step S4b: the rest-state inverse after `rod_stiffen`), `{colliders: [{a, b, radius} or {center, radius}] in groom space, scale, margin, contact_distance, max_shift, max_twist, iterations, stiffen_to_bounds, stability: true or {substep_seconds, release_seconds, perturb_seconds, kick, drift_tolerance, speed_tolerance, rounds, max_factor, stick}}`; without it (since step S4e) the inverse runs without colliders and stiffened to its bounds, with `rod_stiffen_scale` as its scale, and `rod_rest: "walk"` keeps the plain sag-free walk ([Rest-state inverse and pull-off gate (S4b)](#rest-state-inverse-and-pull-off-gate-s4b)). For everything but a `.groom` (step S6): `variation`, `true` for the preset or `{preset, seed, radius, modulus, friction, curl_amplitude, curl_phase, correlation_length, clump_share, bound}` (sigmas of the logarithms, the phase in radians, the length in metres through `rod_stiffen_scale`; none by default; [Variation (S6)](#variation-s6)). Since step S8a: `scalp` (`{source, center, shell, fit, bind}`: a loaded model's collision proxy as the groom's scalp mesh, the groom fitted to it and its roots bound to its joints), `rod_inverse {mesh: true}` (that mesh among the inverse's colliders), and for `.hair` and `.abc` `yaw_degrees` ([Mesh collision (S8a)](#mesh-collision-s8a)). | `asset`, `physical` (the asset's material and what the rod derives from it), `stiffening` (`rows`, `stiffened_rows`, `largest`), with `rod_inverse` its statistics (`rod_inverse`: residuals, bounded guides, contact points and weight share, stiffened rows, release drifts on the CPU, seconds), `variation` (the settings, the guides' stiffness, friction and mass factors as loaded, and the groom's `checksum`) |
| `hair.attach` | `asset`, `entity` (a scene entity's name), optional `bone`, and the material: `color` (`[r, g, b]`, linear) and `roughness` for the surface path; for the layered path `preset`, `melanin`, `redness`, `hair_color`, `sigma_a`, `beta_m`, `beta_n`, `alpha_degrees`, `eta`, `melanin_variation`, `roughness_variation` ([Material parameters](#material-parameters)) | `instance` |
| `hair.material` | `instance`, and any of `hair.attach`'s material fields, and `physical` with any of `hair.load`'s physical fields: only those given change | `instance`, `material`, `physical` |
| `hair.clear` | | Drops every instance and asset. |
| `hair.selfcheck` | `enabled` (default true), `roots` per instance (default 8) | `enabled` |
| `hair.lod` | Any of `error_pixels`, `max_width_scale`, `min_detail`, `force_detail`, `segment_pixels`, `freeze`, `detail_exponent`, `coverage` (`off`, `white` or `interleaved`; `true` and `false` are `white` and `off`), `coverage_accumulate` | Every value. See [Selection](#selection) and [The rasterizer](#the-rasterizer). |
| `hair.render` | Any of `path` (`surface` or `layered`), `depth_alpha`, `coverage_saturation`, `reactive`, `reactive_strength`, `reactive_pixels`, `ambient`, `lights` (`list` or `grid`), and the layered path's rasterizer: `raster` (`auto`, `direct` or `culled`), `auto_width_pixels`, `first_pass` (`previous`, `prefix`, `both` or `all`), `opaque_coverage`, `occlude_opaque`, `occlude_saturated`, `saturation`, `hidden_detail`, `detail_rate_up`, `detail_rate_down`, `hint_decay`, `raster_profile`, `late_pass` | Every value. See [The layered path](#the-layered-path) and [The culled rasterizer](#the-culled-rasterizer). |
| `hair.volume` | Any of `enabled`, `dual_scattering`, `voxel_pixels`, `max_resolution`, `voxel_budget`, `steps`, `environment_steps`, `bias`, `density_factor`, `margin`, `scalp_depth`, `splat` (`trilinear` or `nearest`), `jitter` (`vertex` or `frame`) | Every value, and the last frame's volumes. See [The density volume](#the-density-volume). |
| `hair.shadows` | Any of `enabled`, `detail_scale`, `force_detail`, `coverage` (`temporal`, `fixed` or `opaque`), `receiver_bias`, `dynamic_radius` | Every value, and the last frame's shadow casting on the CPU. See [Shadow casting](#shadow-casting). |
| `hair.debug` | `view`: `off`, `cluster`, `detail`, `strand`, `rank`, `vertex_level`, `coverage`, `layers`, `alpha`, `reactive`, `lobe_r`, `lobe_tt`, `lobe_trt`, `environment`, `direct`, `density`, `transmittance`, `fibre_count`, `scatter_global`, `scatter_local`, `vertex_density` or `guides` (step S4f: the guides alone; `metric` `speed`, `strain`, `contact`, `substeps` or `file`, `scale`, and `metric_file` / `column` / `asset` to load a column of `HairGroomCheck`'s per-guide file) | `view`; with `guides` its `metric`, `scale`, `metric_file`. See [Debug view](#debug-view) and [The guide view](#the-guide-view). |
| `hair.capture` | `path` (a `.bmp` file to write) | `state`: `pending`. `hair.stats` reports when it is written. |
| `hair.probe` | `path` (a binary file to write) | `state`: `pending`. See [Probing the targets](#probing-the-targets). |
| `hair.sim` | Any of `enabled`, `gravity` (`[x, y, z]`), `damping`, `shape_compliance`, `bend_compliance`, `stretch_compliance`, `step_seconds`, `substeps`, `max_steps`, `wind` (`[x, y, z]`), `gust_amplitude`, `gust_frequency`, `wind_source` (`procedural`, the default, or `hair`), `procedural_wind_speed`, `medium` (an object of `hair.medium`'s fields), `friction`, `collision_margin`, `teleport_distance`, `frame_seconds`, `follow_publication`, `lod_full_coverage`, `lod_level0_coverage`, `lod_off_coverage`, `lod_rate`, `lod_force_level`, `lod_point_budget`, `promote_seconds`, `demote_seconds`, `lod_view_grace_seconds`, `lod_settle_seconds`, `guide_point_budget`, `guide_keep_seconds`, and the rod's `solver`, `rod_bend_compliance`, `rod_shape_compliance`, `inertia_scale`, `max_speed` ([The rod solver](#the-rod-solver)); `reset: true` | Every control, the step counters and each instance's last metrics. See [Simulation](#simulation), [Simulation LOD](#simulation-lod) and [Guide rows](#guide-rows). |
| `hair.simlevel` | `instance`, `level` | `instance`, `level`. Forces one instance's simulation level; a negative level gives it back to `hair.sim`'s rule. For testing. |
| `hair.colliders` | `instance`, `colliders`: up to 8 of `{center, radius}` (a sphere) or `{a, b, radius}` (a capsule), in the entity's mesh space; `{..., body: true}` in the mesh space of `body_entity` (a scene entity by name), which it then follows | `instance`, `colliders` (the count), `body_entity`. An empty list removes them. |
| `hair.mesh_proxy` | `source` (a part of a model file's path), `triangles` (default 4,096; 0 stops asking) | `source`, `triangles`. Meshes imported from then on from a matching file keep a collision proxy (step S8a). |
| `hair.mesh_collider` | `instance`, and `entity` (empty: removes it), `voxel` (m, 0.004), `max_resolution` (160), `margin` (m, 0.02), `solve` (true; false: measured only) | The collider's status. See [Mesh collision (S8a)](#mesh-collision-s8a). |
| `hair.dump` | `buffer` (`pool_vertices`, `visible_clusters`, `guide_points`, `instances`, `clusters`, `strands`, `guide_bindings`, `sim_trace`, and since step S8a `mesh_colliders`, `mesh_vertices`, `mesh_triangles`, `mesh_skinned`, `mesh_fields`), `path`, optional `rows` | `state`: `pending`. See [Dumping buffers](#dumping-buffers). |
| `hair.medium` | `preset` (`air` or `water`; a preset also selects the physical drag), `density` (kg/m^3), `viscosity` (Pa s), `buoyancy`, `added_mass`, `drag` (`rate`, the default, or `physical`) | The medium, the drag model and what the drag gives the default fibre in it (rates across and along, the terminal velocity falling broadside). Every instance moves through it. See [Physical drag and media (M0)](#physical-drag-and-media-m0). |
| `hair.trace` | `mode`: `guide` with `instance` (its row: its place in `hair.stats`' `instance_list`) and `rank`, `auto` with `speed` (m/s, default 0.05), or `off` | `mode` and the trace's layout. Follows one guide's every substep into `Hair.SimTrace`; read it with `hair.dump {buffer: "sim_trace"}`. See "The simulation trace" in [Physics reference (S0)](#physics-reference-s0). |
| `hair.stats` | `continuous` (optional): read the GPU counters and the simulation's metrics back every frame | See [Checking it](#checking-it). |

- **Sources.** A `.groom` is loaded as it is. Everything else is built in memory with `BuildGroom` and default
  settings (but for `max_guides` and `max_vertex_level`, when given), with no scalp mesh, on the calling thread:
  nothing is cached on disk.
- **Procedural** is `GenerateGroomOnSphereCap`. `style` is `straight`, `wavy` or `curly`; the other fields default to
  `ProceduralGroomSettings`' values (metres, a 10 cm sphere at the origin, the upper hemisphere, no droop). `droop`
  around 3 to 6 makes strands hang toward `down` (default `[0, -1, 0]`). A drooping strand's waves or curls turn with it as it droops (their frame is
  carried along the strand): with the frame left at the root, a tight curl on long hanging hair collapsed into cusps
  with segments a hundredth of the others' length where the curl's plane came to hold the strand's direction (fixed in
  step B1; drooping wavy and curly grooms made before it are not the same shape). `exit_degrees` (default 90: along
  the normal) is the angle a strand leaves the surface at; lower, it starts toward `comb` (default `[0, -1, 0]`) laid
  onto the surface at its root, and with `droop` it lies on the sphere near the root and follows it: combed hair
  ([Physics reference (S0)](#physics-reference-s0), "Plausible grooms"). `obstacles` (capsules `{a, b, radius}` or
  spheres `{center, radius}`, in the groom's space) are bodies a drooping strand stays outside of besides the sphere: it
  lies on them a little above their surface and goes on along them, so a groom long enough to reach the shoulders is
  groomed lying on them and not through them ([Body contact (S3)](#body-contact-s3)).
- **`.hair` and `.abc`** are converted to metres with `unit_scale` and, when `up_axis` is `z`, rotated onto +Y up,
  `(x, y, z) -> (x, z, -y)`; `offset` (metres) is then added to every position. `.abc` defaults to 0.01 and `y`, the
  UE groom schema's centimetres. `.hair` defaults to `z` and 0.003: the files name no unit, and at that scale the head
  under Cem Yuksel's `wStraight` and `wCurly` is 18 cm across (their roots lie on a sphere of radius 30 file units
  around (-11.3, 0, 29.5), the face along +x).
- **Reference models.** `wStraight.hair` (50,000 strands of 25 points) builds to 608,992 points and `wCurly.hair`
  (50,000 strands of 57 to 73 points) to 1,650,000, each in 1,024 clusters. The builder's default of at most 33 points
  a strand is fewer than `wCurly`'s curls have, and up close they are visibly polygonal.
- **Placing a file groom.** A groom's rest space is its entity's mesh space, so the entity's scale applies to it, and
  the file's origin is rarely where the entity's is: pass `unit_scale` divided by the entity's scale, and an `offset`
  that brings the head's centre to the mesh's.
- **Material.** Each path has its own. `color` and `roughness` are the surface path's placeholder
  ([the resolve](#the-resolve)): by default a dark brown, `[0.09, 0.05, 0.03]`, at roughness 0.6. The layered path takes
  the fibre's scattering parameters ([Material parameters](#material-parameters)): by default brown hair. `hair.material`
  changes an instance's material afterwards. A `.hair` file's colours are not used.
- **Assets and instances are not freed one at a time.** They accumulate until `hair.clear`. What an instance costs
  beyond its 144-byte row is guide state, which it borrows while it is simulated ([Guide rows](#guide-rows)).

### Attachment

An instance is one asset on one scene entity. A groom's rest space is the entity's mesh space: a root at rest
position `p` is drawn where the mesh's vertex at `p` would be.

`hair.attach` names the entity by its `Components::Name`. The instance starts `pending`; the next scene update finds
the entity (the entity itself when it has meshes, otherwise its first child that has: a model's root names its first
part) and the instance becomes `attached`, or `failed` with the reason (`hair.stats` lists both). It then follows
that entity in one of three modes:

| Mode | When | A root follows |
|---|---|---|
| `rigid` | No `bone`, and the entity has no skeleton or the groom has no skin bindings. | The entity's model matrix. |
| `bone` | `bone` names a joint of the entity's skeleton. | That joint's skin matrix, then the model matrix. The glTF importer names a bone `<node name>#node_<index>`; the node name alone is accepted. |
| `per_root` | No `bone`, the entity is skinned and the groom was built with a scalp mesh. | The blend of the root's own four joints and weights (`HairRootBinding`), then the model matrix. |

An instance whose entity the renderer does not draw (not loaded yet, destroyed) is skipped that frame.

**A scalp mesh at load (step S8a).** A renderer `Mesh` keeps no CPU vertices or skin weights after upload (the importers
pass `MeshCpuDataPolicy::ReleaseAfterUpload`). Until step S8a a groom built at load could therefore only attach rigidly or
to one bone. Now a model whose file was named with `hair.mesh_proxy` before it was loaded keeps a decimated **collision
proxy** with its skin weights (`Extensions/MeshCollisionProxy.h`), and `hair.load {scalp: {source, ...}}` builds the groom
with it as its `ScalpMesh`: every root takes the joints and weights of the mesh under it, and the instance attaches
`per_root` on a skinned entity of that model ([Mesh collision (S8a)](#mesh-collision-s8a)). A `.groom` file built offline
still needs its scalp at its build.

### GPU data

The runtime makes thirty-six pooled buffers when the first groom is loaded, at fixed sizes (`HairCapacities`, 568 MB
at the defaults when this was written; 974 MB after the stage 3 buffers, 666 MB after step S9's
[sizing](#crowd-tiers-and-memory-s9)), and never resizes them. A groom that does not fit the asset buffers, or an instance past the
instance rows, is refused with an error that names the row count and the capacity. Three kinds of buffer are shared
out at run time and can run short without anything being refused: `Hair.VisibleClusters` and the two pool buffers hold
one frame's selection and are filled on the GPU (what does not fit is dropped for the frame and counted,
[Selection](#selection)), and `Hair.GuidePoints` is lent to the instances that are simulated (an instance that gets
none follows its roots rigidly and is counted, [Guide rows](#guide-rows)). `Hair.VolumeVoxels` is shared out anew every
frame among the grooms a view shows (when they do not go round, every volume is made coarser,
[The density volume](#the-density-volume)).

| Buffer | Row | Default rows | Written |
|---|---|---|---|
| `Hair.Clusters`, `Hair.ClusterAggregates` | `HairClusterHeader`, `HairClusterAggregate` | 16,384 | once per asset |
| `Hair.Strands`, `Hair.RootBindings` | `HairStrandRecord`, `HairRootBinding` | 262,144 | once per asset |
| `Hair.GuideBindings`, `Hair.GuideStrandIndices` | `HairGuideBinding`, `uint` | 65,536 | once per asset |
| `Hair.Points` | `HairPackedPoint` | 8,388,608 | once per asset |
| `Hair.Instances` | `HairInstanceGPU` | 1,024 | when an instance's row changes |
| `Hair.FrameState` | `HairFrameGPU` | 1 | every frame with an active instance |
| `Hair.Counters` | `uint` | 84 | by the select, evaluate, raster, shade-list, resolve, shade and composite passes and the three shadow passes; reset by an upload every frame |
| `Hair.VisibleClusters` | `HairVisibleCluster` (48 B) | 65,535 | by the select pass |
| `Hair.PoolVertices` | `HairPoolVertex` | 4,194,304 | by the evaluate pass |
| `Hair.PoolSegmentIds` | `uint` | 4,194,304 | by the evaluate pass |
| `Hair.PoolColors` | `uint2` (three half floats) | 4,194,304 | on the layered path: the rasterizer marks the rows to light, the shade pass writes their lit colours |
| `Hair.ShadeList` | `uint` | 4,194,304 | on the layered path, by the shade-list pass: the pool rows the rasterizer marked this frame |
| `Hair.Probe` | `uint` | 1,310,792 | by the probe pass, in a frame `hair.probe` asked for |
| `Hair.RasterItems` | `uint` | 8,388,608 | by the [culled rasterizer](#the-culled-rasterizer)'s classify pass: the chunks its first pass draws |
| `Hair.PoolLate` | `uint` | 4,194,304 | by the same pass: each pool row's chunks left for the late pass |
| `Hair.RasterArgs` | `uint` | 4 | by the same pass: the first pass's dispatch size |
| `Hair.ClusterState` | `uint` | 1,048,576 (4 per cluster of every instance, 262,144 clusters) | by the culled rasterizer and the select pass: when each cluster last drew a pixel, and its detail scale |
| `Hair.Volumes` | `HairVolumeGPU` | 1,024 | on the layered path with the density volume on: every frame the volumes change, a row per instance row |
| `Hair.VolumeVoxels` | `uint` | 2,097,152 | by the voxelize pass: the voxels of the frame's volumes |
| `Hair.ScatterTables` | `HairScatterRow` | 16,384 (16 per instance) | when an instance's material changes |
| `Hair.ShadowClusters`, `Hair.ShadowClusterMasks` | `HairVisibleCluster`, `uint` | 65,535 | by the shadow select pass, in a frame that draws hair into the shadow map: the clusters the shadow view keeps and the clipmaps each is drawn into |
| `Hair.ShadowPoolVertices`, `Hair.ShadowPoolSegmentIds` | `HairPoolVertex`, `uint` | 1,048,576 | by the shadow evaluate pass: the shadow view's strands |
| `Hair.GuidePointRanges` | `HairGuidePointRange` | 65,536 | once per asset |
| `Hair.GuidePoints` | `HairGuidePoint` | 1,048,576 (2,097,152 before step S9) | by the simulate and guide-level passes: the rows of the instances that are simulated |
| `Hair.SimGroups` | `HairSimGroup` | 131,072 | every frame an instance is simulated: the thread groups of the simulate and guide-level passes |
| `Hair.Colliders` | `HairColliderGPU` | 8,192 (8 per instance) | when an instance's colliders change (`frame`: the instance's transform or its body entity's) |
| `Hair.SimFrame` | `HairSimFrameGPU` | 1 | every frame |
| `Hair.SimMetrics` | `uint` | 86,016 (84 per instance) | by the simulate, guide-level and evaluate passes; reset by an upload every frame the simulation is on |
| `Hair.SimPrevious` | `float4x4` | 2,048 (two per instance: its entity's, then from row 1,024 its body entity's) | every frame the simulation is on: the solver's previous model under `follow_publication`, zeros otherwise |
| `Hair.GuideRodRest` | `HairGuideRodRest` | 1,048,576 | once per asset: the rod solver's rest state |
| `Hair.SimScratch` | `float4` | 1,835,008 (seven per row of `HairCapacities::simScratchRows`, 262,144) | by the simulate pass, within its dispatch: the rod (and cosserat) solver's factors, and the move that holds a point by static friction; lent per frame to the guides the pass covers (step S9, [Crowd tiers and memory (S9)](#crowd-tiers-and-memory-s9)) |
| `Hair.GuideFrames` | `float4` | 4,194,304 (two per guide row) | by the simulate and guide-level passes under the rod solver: material frames, this frame's and the previous |
| `Hair.RootCheckList`, `Hair.RootCheck` | `HairRootCheckSample`, `HairRootFramePair` | 4,096 | the self-check's: an upload and the root-check pass, in a frame that samples |
| `Hair.MeshColliders` | `HairMeshColliderGPU` (80 B) | 1,024 (one per instance row) | step S8a: when an instance's mesh collider's row changes (its field's slots, its entity's row) |
| `Hair.MeshVertices`, `Hair.MeshTriangles` | `HairMeshVertexGPU` (48 B), `HairMeshTriangleGPU` (16 B) | 65,536 and 131,072 | once per mesh collider: its proxy |
| `Hair.MeshSkinned` | `float4` | 131,072 (two slots of the vertex rows) | by the mesh field pass: the proxy skinned |
| `Hair.MeshFields` | `uint2` | 2,097,152 | by the mesh field pass: the fields' cells (two slots for a skinned collider) |
| `Hair.MeshScratchA`, `Hair.MeshScratchB` | `uint` | 1,048,576 | by the mesh field pass, within one build: seeds, the jump flood's ids, the winding counts |

There are also two textures, made at the render resolution of the first frame and made again when that changes:
`Hair.Visibility`, the [hair visibility target](#the-hair-visibility-target), and `Hair.Coverage`, the
[coverage target](#the-coverage-target). The [layered path](#the-layered-path) adds four of the same size the first
time it is turned on, and keeps them: `Hair.Layer1` and `Hair.Layer2` (a pixel's second and third layers, in the
visibility target's format), `Hair.CompositeInfo` (`R8G8_UNorm`: the composited hair alpha and a few bits about the
pixel) and `Hair.ReactiveMask` (`R8_UNorm`: what the upscaler is given). At 2560x1600 the first two are 31.3 and 15.6 MB
and the layered path's four 74.2 MB (31.3, 31.3, 7.8 and 3.9). With them come the
[culled rasterizer](#the-culled-rasterizer)'s six, 63 MB more: `Hair.CoverageFar` (`R32_UInt`, 15.6 MB), `Hair.Occlusion`
(`R32G32_UInt`, 31.3 MB), `Hair.SplitGuess` (`R32_UInt`, 15.6 MB), and `Hair.OcclusionCoarse`, `Hair.OcclusionHint` and
`Hair.TileFlags` (`R32_UInt`, a texel per 8x8 pixels, 0.25 MB each). `hair.stats` lists them (`targets`).

Where the 568 MB are: guide state 160 MB, the strand pool 128 MB, its segment ids 16 MB, its colours 32 MB and the
shade list 16 MB, the culled rasterizer's item list 32 MB, late masks 16 MB and cluster state 4 MB, the groom points 64 MB, the shadow view's pool, ids and list 38 MB, strands and root bindings 32 MB,
the density volumes' voxels 8 MB, and 1 MB to 5 MB each for the rest. `hair.stats` reports every buffer's capacity,
what is in use and the most that was ([Checking it](#checking-it)).

- Assets sit back to back in the groom buffers. Indices inside an asset stay groom-relative (`strandOffset`,
  `pointOffset`, guide strand indices): a shader adds the instance's bases.
- [`HairInstanceGPU`](../Plugins/Hair/include/Hair/HairRuntimeGPUTypes.h) holds an instance's bases and counts and
  three references into the renderer's own buffers:
  its entity's row of `Builtin::PerObjectBuffer` (model and previous model matrix), its skinning instance slot
  (`SkinningInstanceInfo`, which locates the current and previous bone palettes in `BoneTransforms`) and the attach
  bone. The entity's transform is not copied: the shader reads the row the entity's mesh is drawn with. It also holds
  the instance's materials (the surface path's base colour and roughness, the layered path's fibre parameters and
  per-strand variation: [Material parameters](#material-parameters)), its first row of guide state
  (`HAIR_INVALID_INDEX` while it holds none), its colliders' rows,
  the simulation flags (`HAIR_SIM_FLAG_ENABLED`, `HAIR_SIM_FLAG_RESET`, `HAIR_SIM_FLAG_KEEP_SHAPE`,
  `HAIR_SIM_FLAG_UNSEEN`) and its simulation level: every shader reads whether the instance is simulated from its row.
- **An instance owns nothing but that row.** No buffer holds root frames: every pass works out the ones it needs
  ([Root frames](#root-frames)). Guide state is borrowed ([Guide rows](#guide-rows)).
- A guide keeps its cluster's stored vertex level, so guides differ in point count; `Hair.GuidePointRanges` gives each
  guide's first row and point count, by rank, relative to its instance's first row. A guide's first row also holds its
  simulation LOD state (`guideState`, `guideBlend`), and its second the stamp of the frame its rows were last written
  in and the instance they were written for (`HAIR_GUIDE_STAMP`).
- All uploads go through one hair pass's own upload on the render thread
  (`RenderGraphPass::UploadBufferData`), in the root-check pass's `Update`. Nothing uses a deferred resize: no buffer
  is ever resized or made again (the two textures are, with the render resolution). That `Update`
  (`HairRuntime::UpdateFrame`) is the plugin's CPU work for the frame: it also uploads the LOD controls
  (`HairFrameGPU`), zeroes the frame's counters, lends and takes back guide rows and decides the frame's plan
  (`HairFramePlan`), which every hair pass records from.
- `FindSceneEntityRenderState` ([`Extensions/SceneEntityRenderState.h`](../BasicRenderer/include/BasicRenderer/Extensions/SceneEntityRenderState.h))
  is the renderer extension point this needed: it gives a scene entity's per-object row and skinning slot. The
  per-object buffer is versioned, and a frame can bind a version a few frames behind the scene, so the pass takes the
  frame's published version (`PublishedObjectBufferState`) and skips an instance whose row that version does not
  have yet.

### Guide rows

Guide state (`HairGuidePoint`, 80 bytes a guide point) is the one per-instance thing of any size: 2.6 MB for a groom of
1,024 guides at 33 points, 10.3 MB for one of 4,096. It is lent out of `Hair.GuidePoints`, a contiguous range per
instance, as many rows as its groom has guide points (every guide of a simulated instance has live rows, whichever of
them the solver owns: [Simulation LOD](#simulation-lod)). The lending is the CPU's, once a frame, with the simulation's
planning (`PlanSimLevels`, `AcquireGuideRows` in [`HairRuntime.cpp`](../Plugins/Hair/src/HairRuntime.cpp)):

- **Taking.** An instance takes rows in the frame it starts being simulated, in view or to settle unseen. Its first
  simulated frame writes every row (it starts from its rigid pose), so what the rows held before does not matter.
- **Holding.** It holds them while it is simulated, and after it stops for being out of view: the rows are then the
  shape it kept, which is what lets it go on seamlessly when a view shows it again
  ([Following the view](#following-the-view)).
- **Giving back, nothing lost.** At once when it stops with nothing to keep: its level went to 0 and it blended back
  onto its rigid pose, the simulation was turned off, a reset while it was stopped, `hair.clear`. And when it holds a
  kept shape but is now too small on screen to be simulated at all (its coverage asks for less than the level a groom
  starts at): it would be drawn rigid if a view turned to it.
- **Taken back, something lost (an eviction).** When an instance *in view* needs rows and none are free, or the budget
  is reached, rows are taken from the instances no view shows, the smallest on screen first (by coverage: the size it
  would have in view), whether it keeps a shape or is being simulated out of view (settling unseen, or in the quarter
  second after leaving). With `guide_keep_seconds` above 0, a kept shape is also taken back once its instance has not
  been simulated for that long. An evicted instance is not settled unseen again; it starts from its rigid pose when a
  view next shows it, and is seen settling.
- **Never between instances in view.** An instance in view keeps its rows. When the instances in view need more rows
  than there are, the ones that asked last get none (within a frame the largest on screen ask first): they are
  **starved**, follow their roots rigidly exactly as with the simulation off, ask again every frame, and start from
  their rigid pose when rows come free. Nothing reads rows it was not lent.
- **Settling unseen takes free rows only.** A groom that would settle out of view does not evict anything; without
  free rows it is left unsettled and starts from its rigid pose if a view turns to it.
- **Lowering the budget** below what is lent out takes rows back at once in the same order, and after the instances
  out of view from the smallest in view, which then starve.

| `hair.sim` field | Default | Meaning |
|---|---|---|
| `guide_point_budget` | 0 | The most rows lent out at once. 0: the buffer's capacity. |
| `guide_keep_seconds` | 0 | Above 0: a kept shape is given up after this many simulated seconds without its instance being simulated. 0: it is kept until an instance in view needs the rows. |

**Why kept shapes are not given up by age unless asked.** The buffer has a fixed size, so rows given back return no
memory to anyone; they only make the next entry of that groom a visible settle from its rigid pose. Kept until the
rows are needed, shapes are a cache that fills the buffer. The age limit is for a camera that travels through more
grooms than the buffer holds: it frees the shapes left behind for grooms ahead to settle in unseen
([On-demand memory measurements](#on-demand-memory-measurements) has both).

**Why the smallest and not the oldest.** Taking the shape simulated longest ago was built first. With more grooms near
enough to simulate than the buffer holds, a camera turning in place comes to them in turn, and the one simulated longest
ago is the one it shows next: every entry was a start from the rigid pose, each of those is simulated for
`lod_settle_seconds` whether or not it is still in view, and those starts evicted each other (measured below: 73
grooms simulated for 21 in view, 1,468 evictions in a few seconds). By size, the same turn keeps the shapes of the
large grooms and trades rows among the smallest.

**The allocator** is first fit over a sorted list of free ranges, merged when ranges are freed. Ranges never move. A
request can therefore fail with enough rows free in total but in pieces; it then evicts as if there were not enough,
and an instance in view can starve on fragmentation alone. Grooms come in a few sizes (one per asset), so freed ranges
are mostly reused whole.

**Checked on the GPU.** The simulate and guide-level passes stamp row 1 of every guide they write with the instance
and the frame (`HAIR_GUIDE_STAMP`). The evaluate pass counts the drawn strands of simulated instances that read a guide
whose stamp is not this frame's and this instance's, or whose instance has no rows (`stale_guides_drawn`). The
simulate and guide-level passes count the guides that go on from the state their rows hold (every guide but one that
starts or is reset) and do not find there the stamp of this instance and the frame before (`stale_guides` in the
simulation's metrics). Both are 0 unless the lending and the passes disagree: rows read after they were given to
another groom, rows never written, a guide skipped by both passes, an instance that changed rows without starting
again. A pass does nothing with an instance flagged simulated that has no rows.

`hair.stats` reports the lending under `memory.guide_state` ([Checking it](#checking-it)).

**What the capacity admits.** (Step S9 halved the capacity to 1,048,576 rows: [Crowd tiers and memory (S9)](#crowd-tiers-and-memory-s9).)
2,097,152 rows are 62 grooms of 1,024 guides at 33 points, or 15 of the builder's
default 4,096 guides, simulated or kept at once. `HairCapacities` is a constructor argument; the buffer is not grown at
run time. Growing it would mean a new buffer and a copy of the live rows on the render thread's upload path, with every
pass declaring again, as the visibility target is replaced; it was not built.

### Passes

| Pass | Where | Shader |
|---|---|---|
| `Hair::Select` | Before `CLodOpaque::HierarchicalCullingPass1` | `HairSelectCS` in [`hairSelectEvaluate.hlsl`](../Plugins/Hair/shaders/hairSelectEvaluate.hlsl) |
| `Hair::RootCheck` | After it | [`hairRootCheck.hlsl`](../Plugins/Hair/shaders/hairRootCheck.hlsl); it records only in a frame the self-check samples |
| `Hair::Simulate` | After it | [`hairSimulate.hlsl`](../Plugins/Hair/shaders/hairSimulate.hlsl) |
| `Hair::GuideLevels` | After it | [`hairGuideLevels.hlsl`](../Plugins/Hair/shaders/hairGuideLevels.hlsl) |
| `Hair::Evaluate` | After it | `HairEvaluateCS` in `hairSelectEvaluate.hlsl` |
| `Hair::Voxelize` | After `Hair::Evaluate`, before `CLodOpaque::HierarchicalCullingPass1` | `HairVolumeClearCS` and `HairVoxelizeCS` in [`hairVolume.hlsl`](../Plugins/Hair/shaders/hairVolume.hlsl); the layered path only, in a frame that has density volumes |
| `Hair::ShadowSelect`, `Hair::ShadowEvaluate`, `Hair::ShadowRaster` | In the shadow map's chain, where it gathers its caster providers' raster passes (before its `VirtualShadowFinalizeFallbackPagesPass`); only in a graph with a virtual shadow map | `HairShadowSelectCS` and `HairShadowRasterCS` in [`hairShadow.hlsl`](../Plugins/Hair/shaders/hairShadow.hlsl), `HairEvaluateCS` between them; the layered path only, with `hair.shadows` on |
| `Hair::Classify` | After `MaterialHistogramPass`, before `Hair::Raster` | `HairClassifyCS`, `HairRasterArgsCS` and `HairOcclusionInitCS` in [`hairRasterCulled.hlsl`](../Plugins/Hair/shaders/hairRasterCulled.hlsl); only in a frame the [culled rasterizer](#the-culled-rasterizer) draws |
| `Hair::Raster` | After `MaterialHistogramPass`, before `EvaluateMaterialGroupsPass` | [`hairRaster.hlsl`](../Plugins/Hair/shaders/hairRaster.hlsl), or in a frame the culled rasterizer draws `HairRasterItemsCS`, `HairOcclusionUpdateCS`, `HairOcclusionHintCS` and `HairRasterLateCS` in `hairRasterCulled.hlsl` |
| `Hair::Resolve` | After `EvaluateMaterialGroupsPass` and `CLodOpaque::LinearDepthCopyPass2`, before `CLodOpaque::LinearDepthDownsamplePass2` | `HairResolveCS` in [`hairResolve.hlsl`](../Plugins/Hair/shaders/hairResolve.hlsl); the surface path only |
| `Hair::Probe` | After `Hair::Resolve` | `HairProbeCS`, same file; the surface path only |
| `Hair::ShadeList` | After `Hair::Raster`, before `EvaluateMaterialGroupsPass` | [`hairShadeList.hlsl`](../Plugins/Hair/shaders/hairShadeList.hlsl); the layered path only |
| `Hair::Shade` | Shading epoch, after `DeferredShadingPass` and the reflection passes, before `Hair::Composite` | [`hairShade.hlsl`](../Plugins/Hair/shaders/hairShade.hlsl); the layered path only |
| `Hair::Composite` | Shading epoch, after `DeferredShadingPass` and the reflection passes | [`hairComposite.hlsl`](../Plugins/Hair/shaders/hairComposite.hlsl); the layered path only |
| `Hair::CompositeProbe` | After `Hair::Composite` | `HairProbeCS`; the layered path only |
| `Hair::DebugOverlay` | Overlay epoch, after `TonemappingPass`, before the present pass | [`hairDebugOverlay.hlsl`](../Plugins/Hair/shaders/hairDebugOverlay.hlsl) |

- The first five need the entities' transforms and the main view's camera and nothing of the frame's opaque geometry,
  so they run before culling. Evaluation is last of them: it draws the strands selection chose from the guide state the
  two simulation passes leave. `Hair::RootCheck` is where the plugin's CPU work for the frame runs
  ([GPU data](#gpu-data)); on the GPU it does something only for the [self-check](#checking-it).
- The rasterizer tests against the opaque visibility buffer, so it runs once that is complete. Every pass that writes
  the buffer is placed before `MaterialHistogramPass`, the first pass that reads the finished buffer. "After
  `MaterialHistogramPass`" is therefore after all of them, whatever the CLod configuration, without naming them.
- It runs before `EvaluateMaterialGroupsPass` because the resolve follows that pass and reads the target.
- The resolve overwrites what two renderer passes wrote at hair pixels, so it follows both: material evaluation (the
  canonical surface) and the frame's last depth copy (`CLodOpaque::LinearDepthCopyPass2`, which derives the depth
  targets from the opaque visibility buffer). It runs before `CLodOpaque::LinearDepthDownsamplePass2` builds the linear
  depth's mips from mip 0, and that puts it before everything that reads the frame's depth: virtual shadow page
  marking, ambient occlusion, light culling, deferred shading and the upscaler. A CLod configuration without the second
  depth copy does not have these anchors, and the resolve's place among the depth passes is then not pinned.
- The overlay is a debug view, so it is forwarded to the Overlay epoch (`ExternalPassDesc::Epoch`), as procedural
  wind's skeleton view is.
- The layered path's passes are forwarded to the Shading epoch. They need the lit opaque frame (the deferred pass also
  draws the sky) with its reflections added, the light buffers and the virtual shadow map's pages, and they must run
  before the Post epoch's motion vector dilation and upscaler, which read what the composite writes. The anchors are
  `DeferredShadingPass` and, when the reflection settings are on, the screen-space or ray traced reflection passes and
  their composite. The renderer's own transparents name `SkyboxPass` and the screen-space reflection passes as theirs
  (`MakeTransparentCompositeInsertPoint` in `CLodAlphaVariant.cpp`); the first no longer exists, and the demo's recipe
  has neither. The order of the hair composite against those other transparents is not pinned.
- Both paths' passes are in every graph. Which of them record is decided per frame from the plan
  (`HairFramePlan::renderPath`), so `hair.render` switches path without a graph rebuild.
- The three shadow passes are not placed by the extension: the shadow map asks its caster providers for them
  (`IVirtualShadowCasterProvider::GatherVirtualShadowRasterPasses`) and chains them after its own page management
  ([Shadow casting](#shadow-casting)). They read the guide state the simulation passes left and write nothing the
  main view's passes read. Their place against `Hair::Simulate` and `Hair::GuideLevels` is not pinned by a
  constraint; `shadow_stale_guides_drawn` counts a shadow strand that read guide rows not written in its frame.

Each pass declares the plugin's buffers, which appear with the first groom, and declares again when the visibility
target is replaced. Until then it records nothing.

### Root frames

A root's frame is its position, normal and tangent **in world space**, for this frame and for the previous frame's
matrices (the previous bone palette and the previous model matrix):

```
position = restPosition * skin * model          (row vectors, as the renderer skins a vertex)
normal   = normalize(restNormal * skin3x3 * model3x3), tangent likewise
```

`skin` is the identity in `rigid` mode. Skeleton LOD remaps (procedural wind's transient palettes) are not followed.
Normals use the matrices' upper 3x3 as they are, so a non-uniform scale skews them.

**No buffer holds root frames.** Every pass that needs one works it out, with the one function in
[`hairRootFrame.hlsli`](../Plugins/Hair/shaders/hairRootFrame.hlsli) (`HairMakeRootFramePair`): the select pass for a
cluster's first strand, the evaluate pass for each strand it draws, the simulate and guide-level passes for each guide
they write. Its inputs are the root's binding (`HairRootBinding`), the entity's row of the per-object buffer and, for a
skinned instance, the bone palettes: all the frame's own. So a root's frame is always this frame's and belongs to a root
the frame uses, by construction, and an instance needs no storage for it.

It used to be a pass and a buffer. First one dispatch per instance over every root, into a row per strand of every
instance (0.67 ms and 92 MB for the crowd's million roots, wherever the camera looked); then two dispatches over the
drawn strands and the simulated instances' guides, into the same rows, with each row stamped with its frame and the
readers counting stale ones. Working the frame out where it is read costs less than writing and reading the row
([On-demand memory measurements](#on-demand-memory-measurements)).

### Selection

`Hair::Select` dispatches once per active instance, one thread per cluster, for the main view only. A cluster:

1. **Follows its first strand's root.** Cluster bounds are in rest space. They are moved as the cluster's strands are
   ([Evaluation](#evaluation-and-the-strand-pool)), using the root frame of the cluster's first strand and the entity's
   uniform scale. That is exact while every root of the instance moves with one matrix (`rigid` and `bone`); with a
   skin binding per root it is approximate.
2. **Is frustum-tested** as a sphere against the camera's six view-space planes, like CLod's culling. Bounds cover
   strand centrelines at rest, so the radius is grown by 25% for strands that will move under simulation
   (`HAIR_CULL_RADIUS_MARGIN`) and by 1 cm for strand width (`HAIR_CULL_WIDTH_MARGIN`). There is no occlusion test.
3. **Gets its detail level** `l = clamp((spacingPixels / errorPixels) ^ detailExponent, minDetail, 1)`
   (`HairLodDetailLevelPower`; with the exponent at 1 it is `HairLodDetailLevel`). The spacing
   is `1 / sqrt(density)` from the cluster's aggregate (strands per cross-section area), or from the bounds when the
   aggregate has no area. It is projected as CLod projects geometric error: by view depth, not distance, at the near
   side of the bounds, with the same pixels-per-unit factor (`projection[1][1] * 0.5 * renderHeight`).
4. **Gets its drawn strand count** from `l` by the rule above, and the weight of its last drawn strand
   (`HairLodBoundaryWeight`): the fraction of a strand that `l * (N + d)` has over the strands before it.
   On the layered path, in a frame the [culled rasterizer](#the-culled-rasterizer) draws, `l` is then multiplied by the
   cluster's **detail scale** ([Hidden clusters](#hidden-clusters)), and kept at `min_detail` or above.
5. **Gets its drawn vertex level.** The fractional level is `f = log2(lengthPixels / segmentPixels)`, clamped to
   `[0, k]`, where the length is that of the aggregate's centreline. The drawn level is `ceil(f)` and the geomorph is
   `ceil(f) - f`. The centreline of a curly cluster is shorter than its strands, so curls drop levels earlier than their
   arc length would.
6. **Is appended** to the visible-cluster list and takes its range of the strand pool, both with an atomic counter.

A cluster that passes the frustum test also sets its instance's bit in the counter buffer, which is where
`instances_visible` comes from.

A `HairVisibleCluster` row holds the instance, the cluster, the drawn strand count, the pool range, `l`, the boundary
weight, the vertex level and the geomorph, and the cluster's row of the cluster state with whether it drew a pixel
lately ([Hidden clusters](#hidden-clusters)). Neither allocator gives anything back: when the pool or the list is full,
that cluster and every later one of the frame is dropped and counted in `overflow_clusters`.

The controls (`hair.lod`), with their defaults:

| Field | Default | Meaning |
|---|---|---|
| `error_pixels` | 1 | A cluster draws every strand while its strands are at least this far apart on screen. |
| `max_width_scale` | 64 | `wMax`: the most a drawn strand is widened. 64 is the most strands a cluster has, so a cluster down to its last strand still carries all its coverage. It was 8 before coverage, when the width did not show. |
| `min_detail` | 0.02 | The lowest `l`. |
| `force_detail` | 0 | Above 0, every cluster takes this `l`. For testing. |
| `segment_pixels` | 4 | The length on screen a drawn segment aims for. |
| `freeze` | false | Keep the last selection while the camera moves. The select pass does not run; the kept strands are still evaluated and rasterized from the current camera. A change in the active instances selects once more. |
| `detail_exponent` | 1 | The power the spacing rule is raised to, 1 to 3. At 1 the drawn strands fall as one over the distance; at 2 as its square, like the area the groom covers on screen. The kept strands' width scale makes up the coverage, so `max_width_scale` has to allow it. |
| `coverage` | `white` | How the rasterizer treats a strand thinner than its footprint: `off` writes every footprint pixel (a strand is at least a pixel wide and opaque, as before coverage existed); `white` and `interleaved` write a pixel with the probability of the strand's coverage there, and differ in the random pattern. See [The rasterizer](#the-rasterizer). |
| `coverage_accumulate` | false | Add every segment's coverage into the [coverage target](#the-coverage-target). |

### Evaluation and the strand pool

`Hair::Evaluate` runs one thread group per visible cluster, one thread per drawn strand. The CPU does not know how
many clusters are visible, so the dispatch covers every cluster of the active instances and the extra groups return at
once. A thread writes its strand's `2^level + 1` drawn vertices as `HairPoolVertex` rows: position and width, in world
space, for this frame's root frame and for the previous frame's.

Without simulation:

- **Rigid following.** A rest-space point keeps its offset from the strand's root, expressed in the root's frame
  (tangent, bitangent, normal): `current root position + R * (point - rest root position) * scale`. `R` takes the rest
  frame in `HairRootBinding` to the [root's frame](#root-frames); `scale` is the entity's uniform scale, taken from the
  model matrix because root frames are unit vectors. The previous position uses the previous root frame and the
  previous model matrix.
- **Vertex LOD.** Drawn vertex `j` is stored point `j << (k - level)`. Odd vertices are the ones the level below
  drops: they move to the midpoint of their two neighbours by the geomorph, and are gone when the level steps down.
- **Width.** The stored diameter times the width scale, and for the cluster's last drawn strand also times the
  boundary weight, so a strand grows from nothing as `l` rises. With coverage on the scale is the exact one,
  `min(N / clamp(l * (N + d), 1, N), wMax)` (`HairLodCoverageWidthScale`): the cluster's strands over the strands'
  worth it draws, so the drawn widths always sum to the cluster's own, down to its last strand. With `coverage` `off`
  it is `min(1 / l, wMax)` as before (`HairLodWidthScale`), which is the same thing but for the offset `d` and for a
  cluster already down to one strand; under the one-pixel floor neither showed.
- **Previous frame.** The previous position is this frame's selection at last frame's root. A strand that was not
  drawn last frame, or was drawn at another level, still gets one.

With simulation (the instance's `HAIR_SIM_FLAG_ENABLED`), positions come from the guides instead; widths, the drawn
level and the pool layout are the same:

- **A guide** is drawn from its own state: drawn vertex `j` is guide point `j << (k - level)`. The state is the
  solver's for a guide that is simulated and the guide-level pass's for one that is not
  ([Simulation LOD](#simulation-lod)); the evaluate pass does not tell them apart.
- **Every other strand** is skinned to its (up to) three guides, `HairStrandRecord::guideIndices` and `guideWeights`
  (linear hair skinning with a rotation). For a stored point at curve parameter `u = index / 2^k`:

  ```
  rigid    = the point following its own root rigidly (as above)
  for each guide g:  G = g's simulated curve at u,  Gr = g's rigid curve at u
                     R = the smallest rotation from Gr's tangent at u to G's tangent at u
                     p_g = G + R * (rigid - Gr)
  position = sum of weight_g * p_g, over the sum of the weights
  ```

  A guide is sampled **by curve parameter**, not by point index, because guides differ in point count: positions are
  interpolated between the two guide points around `u`, and the tangent between the central differences at those two
  points, so the rotation is continuous along the strand. A guide's rigid curve is its rest curve through its own root
  frame, which the simulate pass stores beside the simulated one (`HairGuidePoint::rigid`). While a guide is on its
  rigid pose the strand is exactly on its own.
- **Roots.** A drawn strand's first vertex is put exactly on its root frame's position, guide or not. How far the
  evaluation had left it from there is measured first (`guide_root_error`, `strand_root_error` in the simulation's
  metrics): it is the quantization of the stored root point, micrometres. Its previous position stays the evaluated
  one.
- **Vertex LOD.** The geomorph moves an odd vertex to the midpoint of its two neighbours' evaluated positions, so at 1
  it is on the segment the level below draws.
- **Previous frame.** The same evaluation with the guides' simulated and rigid positions of the previous frame
  (`previousPosition`, `previousRigid`) and the strand's previous root frame. So the previous position of a pool row is
  where that vertex was a frame ago, simulated motion included, and the resolve's motion vectors follow the hair.
- **Which guides.** Every guide of a simulated instance has live state, so a strand's guides always count. Which of
  them the solver owns is decided in one place, `HairGuideIsSimulated` in
  [`hairCommon.hlsli`](../Plugins/Hair/shaders/hairCommon.hlsli), and concerns the simulate and guide-level passes only.
- **Under the rod solver** the rotation is the guide's material frame at `u` instead (its twist included), with the
  offset taken back to the groom's rest orientation through the strand's root frame ([The rod solver](#the-rod-solver)).
- **Limits.** With the current solver the rotation is the smallest one between two tangents, so it carries no twist: a
  strand whose guide hangs the opposite way from its rest direction keeps its offset turned about an arbitrary axis. Cluster bounds are still the
  rest pose's, grown by 25% ([Selection](#selection)): hair that the simulation moves further is culled early at the
  edge of the view.

**Pool layout.** A visible cluster owns `strandCount * (2^level + 1)` consecutive rows from `poolVertexBase`; strand
`s`, vertex `j` is row `poolVertexBase + s * (2^level + 1) + j`. `Hair.PoolSegmentIds` is parallel to it: a row that
starts a segment holds the segment's id (below), and a strand's last vertex holds `HAIR_INVALID_INDEX`. The pool has
a fixed capacity (4,194,304 vertices) and an overflow counter, and is rewritten every frame.

### Simulation

`Hair::Simulate` dispatches [`hairSimulate.hlsl`](../Plugins/Hair/shaders/hairSimulate.hlsl) once a frame, over every
simulated instance: one thread per guide, with a serial loop over the guide's points. The dispatch's thread groups are
rows of `Hair.SimGroups` (`HairSimGroup`: an instance and 64 of its guides, by rank), which the CPU writes each frame,
so the dispatch covers only the guide levels that can hold a simulated guide ([Simulation LOD](#simulation-lod)). A
thread whose guide the instance's simulation level does not ask for returns at once; what follows is about the guides
that are simulated. The simulation is off by default, and `hair.sim {enabled: false}` gives back the rigid evaluation
exactly.

**State.** `HairGuidePoint`, in rows the instance borrows while it is simulated ([Guide rows](#guide-rows)), in world
space, so that root motion gives the hair inertia: the point's position, where
the last substep started and how long that substep was (velocity is the difference over it), the simulated position at
the end of the previous frame, and the point's rigid pose under this frame's root frame and under the previous
frame's. A guide starts on its rigid pose, at rest, when its instance is first simulated, on `hair.sim {reset: true}`
or when the simulation is turned on, and when its root moved further than `teleport_distance` in one frame. An instance
that was simulated before and not in the frame before (no view showed it, or its entity was not drawn) starts again
from the shape its rows still hold, at rest ([Simulation LOD](#simulation-lod), "Following the view").

**Time.** A fixed step (`step_seconds`, 1/60 s) of `substeps` substeps (4). The frame's time goes into an accumulator
and whole steps come out of it; a frame takes at most `max_steps` (4), and the time a longer frame had beyond that is
dropped and counted (`dropped_seconds`, `capped_frames`), so a long frame costs a bounded amount and the hair moves in
slow motion. With the scenario system's fixed time step the run is deterministic. The steps of a frame and every
control are in `Hair.SimFrame`, so the recorded dispatch does not change with them.

- **More substeps where things move far.** A guide divides the frame's simulated time into more, shorter substeps than
  asked for when its root, its fastest point at its current speed, or any of its colliders (the furthest either end of
  the capsule's axis goes) would otherwise cover more than 8 mm in one (`HAIR_SIM_SUBSTEP_TRAVEL`), up to 64
  (`HAIR_SIM_MAX_SUBSTEPS`); the colliders' travel is step S3's ([Body contact (S3)](#body-contact-s3) has what it
  guarantees). A root or a collider that crosses a segment's length
  in one substep tears at the strand; this is what keeps a jump of the entity from doing so. Each guide decides for
  itself, so only the guides that need them pay for them.
- **A frame that takes no step** (its time has not filled one) still moves the root and the colliders. The hair then
  goes with its root as it is: every point moves as the root does, and one substep of no length follows that puts the
  kinematic points on the root frame, takes the other points out of the colliders and solves stretch. What that moves
  keeps its velocity.

**Solvers.** Everything in this section is shared by the solvers; what a substep does is each solver's own.
`hair.sim {solver}` picks one, and changing it starts every guide again:

- `rod` (the default since step B4 of stage 2): a Kirchhoff rod with a material frame per segment, bend, stretch and
  twist in one banded direct solve with unilateral contact and Coulomb friction inside it, a sag-free rest state solved
  at build time, and a physical material per groom ([The rod solver](#the-rod-solver)).
- `current`: XPBD with one bend sweep, the anchored shape pull and an exact stretch solve, the cheap tier: about a third
  of the rod's cost a guide point, but curls stretch under hard motion and hair sags off its groomed shape
  ([The current solver](#the-current-solver)).
- `cosserat` (step S2's prototype): Stable Cosserat Rods, Gauss-Seidel sweeps of a per-point Newton step and a
  closed-form quaternion per segment, with its own sag-free rest state ([The Cosserat solver](#the-cosserat-solver)).

Stage 2's third solver, `sagfree` (a sag-free rest state with bend and stretch in one banded solve, whose wavy and curly
guides blew up under motion), was deleted in step S1. "Solver comparison (B4)" has the three side by side as they were.

**Colliders.** Up to 8 per instance (`hair.colliders`): capsules, a sphere being a capsule of no length, given in the
rest space of the instance's entity (its mesh space, the groom's). They follow the entity's transform, and the
instance's attach bone when it has one (not each root's joints in `per_root` mode). A collider marked `body` is in the
mesh space of the instance's body entity (`hair.colliders {body_entity}`) and follows that entity's transform, with its
previous one from `Hair.SimPrevious` under `follow_publication`: shoulders that stay where they are while the head
turns on them (step S3). A collider is tested at the pose it
has at each substep, between the previous frame's and this frame's, which is the sweep; the substeps are short enough
that it moves at most 8 mm in one unless the frame would need more than 64 of them. A point inside
`radius + collision_margin` (2 mm) is put on that surface along the collider's normal; under `current` it loses
`friction` (0.3) of its sliding speed relative to the collider, under `rod` it takes Coulomb friction against the
collider's material point ([The rod solver](#the-rod-solver)). The two kinematic points are not collided. Hair does not
collide with hair. Since step S8a an instance may also have one **mesh collider** (`hair.mesh_collider`): a signed distance
field of a scene entity's collision proxy in that entity's mesh space, which takes the collider slot after the capsules and
goes through the same contact, admission and friction code ([Mesh collision (S8a)](#mesh-collision-s8a)).

**Controls** (`hair.sim`), with their defaults:

| Field | Default | Meaning |
|---|---|---|
| `enabled` | false | Simulate the guides and evaluate the other strands from them. |
| `gravity` | `[0, -9.81, 0]` | m/s^2. |
| `damping` | 3 | 1/s: how fast a point's velocity goes to the air's (`current`'s; the rod's is its material's `drag`). |
| `shape_compliance` | 0.01 | s^2, at the tip. 0 holds the rigid pose. |
| `bend_compliance` | 1e-5 | s^2. With 0 a tightly curled strand on a weak shape pull may never come to rest. |
| `stretch_compliance` | 0 | s^2. |
| `step_seconds`, `substeps`, `max_steps` | 1/60, 4, 4 | The fixed step, its substeps, and the most steps a frame takes. |
| `wind`, `gust_amplitude`, `gust_frequency` | `[0, 0, 0]`, 0.5, 0.7 | m/s; the share of its speed the wind varies by; Hz. |
| `friction`, `collision_margin` | 0.3, 0.002 | See colliders (`friction` is `current`'s). |
| `teleport_distance` | 1 | Metres a root may move in a frame before its guide starts again from the rigid pose. |
| `frame_seconds` | 0 | Above 0: every frame simulates this much time, whatever the frame's own time step. For measuring: the statistical profiler's frames have a time step of 0, in which the simulation would take no step. |
| `follow_publication` | false | Simulate the scene's updates and not the frames: a frame that binds the per-object version of the frame before again simulates no time, and one that skips a version two frames' time. See "Frames that do not follow one another" below. |
| `lod_full_coverage`, `lod_level0_coverage`, `lod_off_coverage` | 1, 0.125, 0.03 | The coverages at which every guide, level 0 alone and nothing is simulated. See [Simulation LOD](#simulation-lod). |
| `lod_rate` | 2 | Levels per simulated second: the most the simulation level moves toward what the coverage asks for. |
| `lod_force_level` | -1 | 0 and above: every instance takes this simulation level at once (8 is every guide of any groom). For testing. |
| `lod_point_budget` | 0 | Above 0: the most guide points simulated over all instances. |
| `promote_seconds`, `demote_seconds` | 0.25, 0.25 | How long a promoted guide is blended from, and a demoted one back onto, what its parents give it. 0: at once. |
| `lod_view_grace_seconds` | 0.25 | How long an instance that no view shows any more is still simulated. |
| `lod_settle_seconds` | 1.5 | How long an instance that starts from its rigid pose is simulated whether or not a view shows it. 0: an instance out of view is never started. |
| `guide_point_budget`, `guide_keep_seconds` | 0, 0 | The most guide rows lent out at once (0: the buffer), and how long a kept shape is held (0: until the rows are needed). See [Guide rows](#guide-rows). |
| `reset` | | `true` puts every guide back on its rigid pose and zeroes the step counters. |

Compliances are per unit mass and per constraint, so the same values are stiffer on a groom with longer segments; they
are not normalized by segment length. Lengths are metres whatever the entity's scale.

**Metrics.** The simulate pass measures each instance's guides at the end of every frame, and the evaluate pass the
roots it draws, into `Hair.SimMetrics`. `hair.sim` and `hair.stats` (`sim`) return the last readback of each instance,
and each call asks for the next; with `hair.stats {continuous: true}` every frame is read back. Stretch, speed,
deviation and collider distance are over the simulated points of the guides, that is every point but each guide's first
two.

| Field | Meaning |
|---|---|
| `frame`, `steps` | The frame the metrics are of, and the steps taken up to and including it. |
| `guides`, `reset_guides` | Guides simulated (those being demoted included), and those put back on the rigid pose in that frame. `guides` is 0 for an instance that is not simulated. |
| `resumed_guides` | Guides that started in that frame from the shape their instance was left in when it stopped for being out of view. |
| `stale_guides` | Guides that went on from rows not written for this instance in the frame before. 0 unless the lending of guide rows and the passes disagree ([Guide rows](#guide-rows)). |
| `holds_rows`, `starved` | Whether the instance held guide rows in that frame (simulated, or keeping a shape), and whether it is in view and to be simulated but got none: it then follows its roots rigidly. |
| `stretch_max`, `stretch_mean`, `stretched_guides` | `abs(length / rest length - 1)` of a guide segment: the largest, the mean over guides of each guide's mean, and the guides with a segment over 2%. |
| `strain_p50`, `strain_p95`, `strain_p99`, `strain_segments`, `compression_max` | Strain `(L - L0) / L0` of every simulated guide segment of the frame: percentiles of its size from a histogram (`HAIR_SIM_METRIC_STRAIN_HISTOGRAM`, 40 bins a factor sqrt 2 wide from 1e-6; a percentile is the upper edge of its bin, at most `stretch_max`), the segments counted, and the largest compression `(L0 - L) / L0`. |
| `root_shift` | Metres: the furthest a guide's root was, when the frame began, from the frame's previous root frame. See below. |
| `speed_max`, `speed_mean` | m/s: the fastest point, and the mean over guides of each guide's mean point speed. |
| `deviation_mean` | Metres from the rigid pose, the mean over guides of each guide's mean. |
| `collider_distance` | The smallest signed distance from a point to a collider's surface, metres; absent without colliders. At rest on a collider it is the margin. |
| `strand_collider_distance`, `strand_inside_vertices`, `strand_inside_strands` | The same for the vertices the main view draws (guides and interpolated strands, from a strand's third stored point on), measured by the evaluate pass against the colliders at the frame's pose, how many of those vertices are inside a collider, and how many drawn strands have one (over `guide_roots` + `strand_roots`, the share of strands that penetrate). Interpolated strands are not collided, so these are what the solver's collision leaves visible. Absent without colliders. |
| `guide_roots`, `guide_root_error` | Drawn strands that are guides, simulated or not, and how far the evaluation left any of their first vertices from its root frame before it was put there. |
| `strand_roots`, `strand_root_error` | The same for drawn strands interpolated from guides. |
| `sim_level`, `target_level`, `coverage` | The instance's simulation level in that frame, what it is moving toward, and the coverage that was computed from (0 when the entity's matrix was not on the CPU). |
| `in_view`, `view_extent` | Whether the main view shows any part of the groom's bounds, and the size on screen of the part it shows, in the coverage's units (1e9 when the camera is inside the bounds). |
| `level_guides`, `simulated_points` | Guides simulated, by level, and the points they have. |
| `evaluated_guides` | Guides not simulated: evaluated from their parents. With `guides` it is every guide of the groom. |
| `blending_guides`, `promoted_guides`, `demoted_guides` | Simulated guides in a promotion or demotion blend; guides that became simulated in that frame; guides whose demotion ended in it. |
| `substeps_max`, `tunnels` | The most substeps a guide took in the frame, and with `count_tunnels` the point substeps in which a collider passed through a guide point (the rod solver's; [Body contact (S3)](#body-contact-s3)). |
| `transition_motion`, `steady_motion` | Metres. A guide's motion is the furthest any of its points moved in the frame relative to its root's own move. The largest over the guides that changed state in that frame or the one before or are in a blend, and the largest over all the others. A jump at a state change would show as the first far above the second. |

`hair.sim` also returns `steps`, `simulated_seconds`, `dropped_seconds`, `capped_frames`, `last_frame_steps`, and
`publication_repeats` and `publication_skips` (below).

**Frames that do not follow one another.** A root frame pair is the entity's row of the per-object buffer the frame
binds: its model matrix and its previous one, from one published version of the scene. Measured on a moving entity, the
previous root frame is often not where the root was in the frame before: in about a third of the frames it is one or
two frames' travel of the entity away. The cause is the renderer's, and is in how a frame picks its version: the
frame takes whichever publication of the scene is ready when it starts (`CommitPublishedRendererState` in
`Runtime/Renderer/RendererFrameUpdate.cpp`, through `RendererStatePublisher::Commit`), and the publication is built on
a worker. When it is late the frame binds the version of the frame before again (a *repeat*: the entity stands still
for a frame); the frame after then binds one two scene updates on (a *skip*: it covers two frames' travel). The
previous model in a row is the model of the scene update before that version's (`RendererSceneSync.cpp`), so in a
repeat it is not what the frame before drew. Which frames repeat differs from run to run, and the entity's own mesh is
drawn with the same rows. By default the simulation does not take the previous root frame's word for it: a guide's
kinematic points start each frame from where the last one left them, and the shape pull's goal and the colliders'
previous pose are moved by the same difference (`rootShift` in the shader, `root_shift` in the metrics). That
correction is a translation only, so when the entity turns it leaves the goal and the colliders a frame's rotation
off, and the time steps still come one per frame: a repeat is a frame in which the root stops, and the skip after it a
frame in which it moves twice as fast. The previous positions the evaluate pass writes are the guides' own, so hair's
motion vectors are of the motion that was drawn.

`follow_publication` (off by default) makes the simulation follow the scene's updates instead. The runtime compares
each simulated rigid instance's row with the one the frame before bound: a moving entity whose model is the one bound
before is a repeat, one whose previous model is not is a skip (`TrackPublication` in `HairRuntime.cpp`; `hair.sim`
counts both, `publication_repeats` and `publication_skips`, with the option on or off). With the option on, a repeat
simulates no time and a skip two frames' time, and the simulate and guide-level passes take the model the frame before
bound as their previous root frame (`Hair.SimPrevious`, `HairSimPreviousModel` in `hairRootFrame.hlsli`), so the root
frame pair is always last frame's drawn pose and this frame's, `root_shift` stays 0, and the hair stays with the drawn
head. What is left is that a skip's two steps take the root along a straight line between the two poses. It applies to
`rigid` instances only (a bone's previous palette comes from the renderer as before). [Stress baseline](#stress-baseline)
measures what it changes and what run-to-run variation remains.

**Not built:** hair against hair, interpolating the simulated state between steps for
frames shorter than a step. Twist, material frames and the physical material are the rod solver's
([The rod solver](#the-rod-solver)).

#### The rod solver

`hair.sim {solver: "rod"}`, the default solver (`BR_HAIR_SOLVER` in the environment starts the runtime with another;
`BR_HAIR_ROD_BEND_COMPLIANCE` and `BR_HAIR_ROD_SHAPE_COMPLIANCE` set its two `hair.sim` controls the same way). A guide is
a Kirchhoff rod, an inextensible, unshearable Cosserat rod: points as before, and a material frame per segment, so that
bend and twist are measured between neighbouring frames. It has a sag-free rest state of its own, unilateral contact with
Coulomb friction inside its solve, a groom's physical material in SI units, and the render strands turn with the guides'
frames, twist included. It shares with `current` the time step and substeps, the kinematic root points, the colliders,
teleports, the metrics, guide rows, simulation LOD and view-following. Its entry point is `HairSimulateRodCS`
([`hairRod.hlsli`](../Plugins/Hair/shaders/hairRod.hlsli)); the rows, frames, contact and block arithmetic are one text
for the shader and the CPU tests ([`HairRodShared.h`](../Plugins/Hair/include/Hair/HairRodShared.h), with the bend rows
in [`HairBendRowShared.h`](../Plugins/Hair/include/Hair/HairBendRowShared.h)). Step S1 of the simulation rework changed
its contact, friction, twist and material ("Rod corrections (S1)" has why and what it measured); step S3 put static
friction inside its solve as an option, `rod_stick`, off by default ("Body contact (S3)"); step S4a ran it with the pull
off and added a twist bonding exponent and local stiffening as options ("Pull-off dynamics and support options (S4a)"); step S4b added exact bend rows and a rest-state inverse (`hair.load {rod_inverse}`) as options ("Rest-state inverse and pull-off gate (S4b)"); step S4c added contact admission and the arc (fold-aware) bend energy, step S4d the rigid pose path and the bounded stretch correction. **Since step S4e these are the only paths** ("Friction through the solve (S4e)"): the bend rows are the arc rows, the exact gradient of the arc energy (`HairMakeBendRowFold`; the Gauss-Newton `|s| sin(theta)` rows, their exact form and the 0.25 twist guard are gone), contact admission is always on, the pins, shape goal and colliders follow the rigid pose interpolated within each frame, every stretch pass is bounded, and every groom's rest state is the inverse without colliders stiffened to its bounds (`hair.load {rod_rest: "walk"}` keeps the plain sag-free walk for comparisons). Step S4e added friction through the solve and its stretch passes as an option, `rod_friction_solve` (with `rod_stick`).

**Why this form.** Stage 2's sag-free solver (deleted in step S1) showed two things: a direct solve over the whole
strand is what holds a groomed shape (Gauss-Seidel sweeps of the bend constraint could not), and a bend goal turned from
the rest direction in the root's frame stops being a good linearization once a curl is pulled out of shape. Kugelstadt
and Schoemer 2016 ("Position and Orientation Based Cosserat Rods") give each segment a quaternion and measure bend and
twist with the Darboux vector of neighbouring quaternions (their eq. 29: Omega = 2/l Im(q-bar_{i-1/2} q_{i+1/2}),
components 1 and 2 the bend, 3 the twist), solved by Gauss-Seidel PBD; Deul et al. 2018 solve such a rod directly. A rod
with a quaternion per segment and stretch-shear constraints doubles the unknowns and gives 6x6 blocks, and hair is
inextensible and does not shear. So this is the Kirchhoff form of the same model, as in Bergou et al. 2008 ("Discrete
Elastic Rods"): frames adapted to their segments (the frame's third axis is the segment's direction), a frame's only
freedom is its turn about its segment, and that turn is quasistatic (their section 5: twist waves are much faster than
bending waves, so the frames are taken at the minimum of the elastic energy at every instant). Read for this step:
Kugelstadt and Schoemer 2016 (sections 3 to 6) and Bergou et al. 2008 (sections 4 to 6); Deul et al. 2018 was not read,
only cited for the direct solve; the constrained directions of the contact are Baraff and Witkin 1998's and the
position-based friction Macklin et al. 2014's ("Unified particle physics", section 6.1), both recalled and not checked.

**State.** `Hair.GuideFrames`: two `float4` a guide row, the quaternion of the segment that starts at the row's point
(groom rest space to world), this frame's and the frame before's (for the evaluate pass's previous positions); the last
point's row holds none. The rest frames are the groomed strand's Bishop frames (parallel transported from the root, no
twist), so a frame at the groomed shape is the root's rotation. A guide that starts, or is promoted, takes frames
parallel transported along where its points are.

**One substep**, after the integration (drag from the relative wind at the material's `drag` across the strand and half
that along it, gravity, the velocity clamp `max_speed` relative to the root's motion, `inertia_scale`) and the optional
shape pull:

1. **Contacts.** The colliders are projected; how far each point was pushed out starts its normal reaction for the
   substep (kept in the point's `guideBlend`). A point within 10 microns of a collider's surface plus the margin is in
   contact with it; a point may touch two colliders (the first two; a third is left to the projections). **With
   `rod_stick`** (step S3; off by default) a point in contact is then held by static friction: its slide over the substep
   against the collider's material point under it is taken back (the move is kept in its sixth `Hair.SimScratch` row),
   so it starts the solve where the surface has carried it.
2. **The frames carried** onto their segments as the points now are (time-parallel transport; the root's frame is the
   root's orientation turned onto the first segment), so that the twist rows' holonomy below is exact.
3. **One solve for bend, stretch and twist.** Every point `i >= 2` has four rows over itself, its parent and its
   grandparent: the two rows of its bend constraint, `x_i - x_{i-1} - Q_{i-2} (rest offset + sag-free shift)` across the
   goal (the rest offset carried by the parent segment's frame, linearized about that frame's direction); the stretch
   row of segment `(i-1, i)`; and the twist row of joint `i-1`. With the frames carried by time-parallel transport while
   the points move, a joint's twist still changes with the points, through the discrete holonomy (Bergou et al. 2008,
   section 6, eq. 9: `kb / (2 |e_{k-1}|)` at the point before, `-kb / (2 |e_k|)` at the point after, `kb` the joint's
   curvature binormal). That row is how the twist energy pushes on the points: without it any finite twist stiffness
   fed the strands energy (curls blew up at rest). It is multiplied by the segment's rest length, so all four rows are
   lengths. Rows of points up to two apart share points, so the system is block pentadiagonal with 4x4 blocks, factored
   by block Cholesky from the root and solved from the tip. **Contact is unilateral:** a point in contact meets the rows
   through `W = I - e0 e0^T - e1 e1^T` instead of the identity, `e0, e1` an orthonormal span of its contact normals, so
   the solve cannot move it into its colliders; **a held point (`rod_stick`) meets them through `W = 0`**, so the solve does not move it
   at all and the strand's elasticity is solved with it in place. A held point slides (its held move given back, `W` the
   span's again, kinetic friction after the solve) when holding it would take more than `static_friction` times its
   normal reaction: the move holding took back and the solve's move along the surface, against the projection's and the
   solve's normal reaction; and a held point the solve would pull off its surface is first let slide, not released, since
   held in every direction its reaction says nothing about leaving the surface. The force that holds it is the part of its move the filter took out,
   which as a sum of the normals must have no negative coefficient: a normal the solve would pull the point away from
   (more than 0.1 micron) is let go of, the solve's moves are taken back, and the strand is solved again without it (or,
   for a held point that slides, with it sliding), at most three solves a substep (`HAIR_ROD_CONTACT_SOLVES`; the last
   keeps what it has). What the filter took out of a point's move into the surface is added to its normal reaction.
4. **Collide and stretch**, three times (`current`'s exact stretch solve), then collide once more. The first collision
   after the solve applies **Coulomb friction** (for a held point a no-op: it has not slid) against the collider's
   material point under the point (the colliders'
   transform this frame against the frame before, so a turning head or a moving shoulder carries what lies on it):
   a slide over the substep within `static_friction` times the normal reaction so far is taken back whole, a longer one
   is shortened by `kinetic_friction` times it; both are lengths per unit mass, in the same units. It comes before the
   stretch solves, which share what it moves with the point's neighbours (after them, the head's 1.2 m/s at the scalp in
   the hard shake stretched straight guides 55% on the CPU). The last collision keeps no velocity into a surface.
5. **The frames.** Each frame is carried to its segment's new direction, then the frames' turns about their segments
   are solved for with the points held: Newton steps of the energy over the turns (each joint's twist, and the bend of
   the point whose goal each frame carries), each a tridiagonal system eliminated from the tip and solved from the root,
   repeated until no frame turns more than 1e-4 radians, at most four (`HAIR_ROD_TWIST_ITERATIONS`,
   `HAIR_ROD_TWIST_TOLERANCE`). The first steps take the bend's Gauss-Newton curvature and, once the turns are under
   0.15 radians, the exact one (`HAIR_ROD_TWIST_EXACT_BELOW`, `HairRodBendTwistLoad`). The root's frame is the root's
   rotation, turned onto the first segment.

**Material and compliances.** Each groom has a physical material in SI (`GroomPhysicalMaterial` in
[`HairRod.h`](../Plugins/Hair/include/Hair/HairRod.h)), kept in its `.groom` file, set by `hair.load {physical}` and per
instance by `hair.material {physical}`. A guide stands for `fibre_count` fibres: its mass is `N` times a fibre's, its
bend stiffness `N^b` times a fibre's, `b` the bonding exponent between 1 (loose fibres bending each on its own) and 2 (a
bonded bundle): the authored styling stiffness. Twist goes as bend does. Every guide point is a unit mass standing for
`rho A l` (`l` its segment's rest length) and a bend row measures length, so a joint's bend energy `EI turn^2 / (2 l)` is
the solve's `C^2 / (2 alpha)` for `alpha = rho A l^4 / EI`: a bend row's compliance is the material's compliance at 1 cm
segments (`HAIR_ROD_REFERENCE_LENGTH`) times `(l / 1 cm)^4`,

`rod bend compliance (1 cm) = N rho pi r^2 / (N^b E pi r^4 / 4) * 1e-8 m^4 = N^(1 - b) * 4 rho / (E r^2) * 1e-8`,

and a twist row's is the bend row's over `GJ / EI = 2 G / E` (a round fibre) and `l^2`. Without the `l^4` the curly groom
(half the straight groom's segment length) was sixteen times softer at the same setting and its sag-free rest state
unstable. The defaults are the stage 2 rod's (a compliance of 1e-6 s^2 and `GJ / EI` 0.7): a keratin fibre, 100 fibres a
guide, bonded with `b` 1.4839.

| `physical` field | Default | Meaning |
|---|---|---|
| `fibre_radius` | 40e-6 | m |
| `fibre_density` | 1300 | kg/m^3 |
| `youngs_modulus` | 3.5e9 | Pa |
| `shear_ratio` | 0.35 | `G / E` (0.35: a Poisson ratio of 3/7); `GJ / EI` is twice it |
| `fibre_count` | 100 | `N`, fibres a guide stands for (at least 1) |
| `bonding_exponent` | 1.4839 | `b` in [1, 2]: bend stiffness `N^b` times a fibre's. 1.4839 gives the stage 2 rod's 1e-6 s^2 |
| `twist_bonding_exponent` | 0 | `b_t`, 0 or in [1, 2]: twist stiffness `N^b_t` times a fibre's, so `GJ / EI = 2 G / E * N^(b_t - b)`; 0 means `b` (step S4a: 1, loose fibres each twisting on their own, is what let pull-off drapes settle) |
| `static_friction`, `kinetic_friction` | 0.4, 0.3 | Coulomb's coefficients against the colliders (kinetic at most static; recalled for hair on skin, not measured) |
| `drag` | 3 | 1/s: how fast a point's velocity goes to the air's under the rate drag model, the default (`current` takes `hair.sim`'s `damping`); the physical drag model takes the medium and the fibre's radius and density instead ([Physical drag and media (M0)](#physical-drag-and-media-m0)) |

Replies also give `linear_density` (kg/m, `N rho pi r^2`), `bend_stiffness` (N m^2, `N^b E pi r^4 / 4`), and the derived
`rod_bend_compliance` and `rod_twist_ratio`. A built groom takes the defaults unless `hair.load` gives `physical`; a
`.groom` file keeps its own unless `hair.load` gives `physical` (then the defaults with the fields given). Values are
clamped into range, a `.groom` file whose material is out of range is refused.

**Rest state.** The builder solves the rod's own ([`HairRod.h`](../Plugins/Hair/include/Hair/HairRod.h)) and the `.groom`
file keeps it (`HairGuideRodRest`, 32 bytes a guide point; its `stiffness`, 0 meaning 1, is local stiffening's factor on
the bend and twist stiffness of the point's rows, written at load by `hair.load {rod_stiffen}`: "Pull-off dynamics and
support options (S4a)"; it also holds the inverse's stiffening to its bounds and, since step S6, the guide's varied material,
which can be below 1: "Variation (S6)"). At the groomed shape every frame is the identity in groom
space and every twist 0, and the strand is statically determinate, walked from the tip: at point `j` the twist multiplier
of joint `j-1` is the one of joint `j` plus the bend torque on frame `j-1` (from point `j+1`'s bend rows: frame `j-1` must
be at rest), and then an orthonormal 3x3 system gives point `j`'s bend multipliers and its segment's tension from its
weight and every other row's force on it, the twist rows' included. At run time the rest state moves each rest offset by
the bend compliance times `bend`, shortens each rest length by the stretch rows' compliance (`HAIR_ROD_STRETCH_COMPLIANCE`,
1e-9 s^2) times `tension`, and sets each joint's rest twist to the twist compliance times `twist`: the groomed shape is
then the solve's fixed point and the frames' step's minimum, whatever the material (the multipliers are per unit
gravity, the compliance is applied at run time). All three scale with gravity's magnitude. Two caps: a move is held to a
quarter of its segment's length and a rest twist to 0.25 radians. On soft, long-segmented strands the statics ask for
more (`hair_sim.cs`'s 0.9 m strands of 2.8 cm segments: seven segment lengths), the prestressed rest shape is then far
from stable, and the strands thrashed at rest; where a cap binds, the groomed shape is not quite the equilibrium and the
strand sags as far as the cap leaves. The stress grooms' largest moves are 13 to 16% of a segment and their twists under
0.08 radians: no cap binds there.

**The shape pull is on** (`rod_shape_compliance`, 0.005 s^2 at the tip: twice as stiff as `current`'s pull). The sag-free
rest state is an equilibrium at any bend stiffness, but a stable one only with bend far stiffer than hair's: strands that
rise from the top of the scalp are held up by bend alone (nothing here supports hair on hair), and at a stiffness that
moves like hair a strand pushed over stays over. The pull has no force at the groomed shape, so it changes nothing at
rest, and it is what brings the hair back to its style after motion, as `current`'s does. "Solver comparison (B4)" has
how the stage 2 default was chosen; "Rod corrections (S1)" has how far it can be lowered now.

**Interpolation carries twist.** Under the rod solver (`HAIR_SIM_FLAG_ROD` on the instance) a render strand's point is
its guide's point at the same curve parameter plus the point's rigid offset from it, taken back to the groom's rest
orientation through the strand's own root frame and turned by the guide's material frame there (each point takes the
mean of its two segments' frames, interpolated between points). The smallest rotation of the tangent that `current`
uses carries no twist, so the curls of render strands did not turn with a guide that twisted. A guide that is not
simulated takes, for each of its segments, its parents' frames at the same parameter (`hairGuideLevels.hlsl`), so
strands skinned to it turn with them too. In `per_root` attachment the offset goes back through the strand's root frame,
not the guide's; with one matrix for every root the two are the same.

| `hair.sim` field | Default | Meaning |
|---|---|---|
| `solver` | `rod` | `rod`, `current` or `cosserat`. Changing it starts every guide again. `BR_HAIR_SOLVER` in the environment sets the starting one. |
| `rod_bend_compliance` | 0 | Above 0: every groom's bend compliance at 1 cm segments (s^2) in place of its material's, for sweeps. |
| `rod_shape_compliance` | 0.005 | s^2 at the tip, as `shape_compliance`; 0: no pull. |
| `inertia_scale`, `max_speed` | 1, 20 | Share of the root's acceleration the strands feel; m/s a point's speed relative to its root's motion is clamped to (0: none). |
| `rod_stick` | false | Static friction inside the solve as well as after it ([Body contact (S3)](#body-contact-s3): what lets a drape come to rest with the shape pull off; with the pull on it keeps draped hair moving). `BR_HAIR_ROD_STICK` sets it at start. |
| `rod_sag_free` | true | For tests: false runs the rod without its sag-free rest state (the groomed shape is the rest shape and gravity bends it). |
| `rod_friction_solve` | false | Step S4e, with `rod_stick`: friction through the solve and the stretch passes, one decision a contact (a held point outside its friction cone slides with kinetic friction as an impulse of the solve; a point already sliding faster than its cone at the substep's start is not held; held points are anchors of the stretch passes and let go when the passes take them out of the cone; a stretch row between two points the solve cannot move is left out, its residual a demand on their holding). [Friction through the solve (S4e)](#friction-through-the-solve-s4e). `BR_HAIR_ROD_FRICTION_SOLVE` sets it at start. |
| `grid` | true | Step S5: the collective grid, a world-aligned grid per simulated instance that every guide splats into at a frame's start and the simulate pass gathers from before its substeps ([Collective grid (S5)](#collective-grid-s5)). Off: nothing of it runs. |
| `grid_pic` | 0.3 | Share a 1/60 s that a guide point's velocity takes toward the other guides' in its cells (PIC; a rate, so the same at any frame length). With `grid_pressure` 0 too the grid is filled and measured only. |
| `grid_pressure`, `grid_threshold` | 0, 1.25 | Compression-only pressure: m/s^2 at an overpressure of 1 a cell, above `grid_threshold` times the densest cell of the instance's rest frame. |
| `grid_voxel`, `grid_max_resolution` | 0.02, 32 | Cell size (m), larger where the groom would need more cells a side than the maximum. Metrics `grid_resolution`, `grid_voxel`, `grid_cells`, `grid_dense_cells`, `grid_mass_max`, `grid_mass`, `grid_rest_mass_max` (kg), `grid_points`, `grid_pic_mean`, `grid_pressure_mean` (m/s); status `grid_cells_used`, `grid_starved`. |
| `count_tunnels` | false | For measuring: count the points a collider passes through (metric `tunnels`; a test of every point against every collider each substep). |

`hair.sim`'s `damping` and `friction` are `current`'s; the rod's are its material's. The old `rod_twist_ratio` is the
material's `shear_ratio` now, and `hair.sim` refuses it.

The metrics have four rows of the rod's own: `contact_releases` (contact normals the solve let go of over the frame's
guides and substeps), `contact_resolves` (solves taken again after a release), `twist_iterations` (the frames' Newton
steps) and `twist_residual` (the largest turn a substep's last step still made, radians).

**Memory.** `Hair.GuideFrames` 64 MB (two `float4` per guide row at 2,097,152 rows), `Hair.GuideRodRest` 32 MB (at the
guide-rest capacity of 1,048,576 rows), and `Hair.SimScratch` 224 MB (seven `float4` a guide row: the factors `L(i, i-1)`
and the forward solution, whose row is then the move and reaction a solve gave the point, the move that holds the
point by static friction, and since step S4e its holding or kinetic friction impulse; the lower triangle of `L_ii` is in
the guide row's own spare fields). All three are allocated
whatever the solver.

[`HairRodTests.cpp`](../Plugins/Hair/tests/HairRodTests.cpp) runs the same substep on the CPU ([`HairRodCpu.h`](../Plugins/Hair/tests/HairRodCpu.h)): the rest state leaves
under 0.01 m/s^2 of force and no torque at the groomed shape, two seconds at rest from it stay within 0.2 mm, the
frames stay unit and on their segments, the twist row agrees with finite differences of the twist, the frames' step is
the energy's minimum, and the hard shake stays under 1% stretch. `HAIR_ROD_SHAKE=0|1|2` with `HAIR_ROD_ONLY=1` runs the
rest, shake or gust reproduction alone, and `HAIR_ROD_GROOM=sim` runs `hair_sim.cs`'s groom; `HAIR_ROD_BILATERAL`,
`HAIR_ROD_MU_STATIC`, `HAIR_ROD_MU_KINETIC`, `HAIR_ROD_NO_CARRY` and `HAIR_ROD_TWIST_STEPS` change the contact, friction
and frames for it. [`HairRodContactTests.cpp`](../Plugins/Hair/tests/HairRodContactTests.cpp) tests the contact, friction
and twist equilibrium ("Rod corrections (S1)"; `HAIR_ROD_CONTACT_ONLY=1` runs it alone), and since step S3 the body,
drape, tunnelling and crease tests ("Body contact (S3)"; with `HAIR_ROD_BODY_ONLY=1` only those).

#### The current solver

`hair.sim {solver: "current"}` (`BR_HAIR_SOLVER=current` in the environment starts the runtime with it). It was the
only solver until stage 2 and is kept as the cheap tier ([Solver comparison (B4)](#solver-comparison-b4)).

**One substep**, for a guide of `n` points:

1. **Root.** Points 0 and 1 are kinematic: they sit on the rigid pose, which fixes the root's position and the
   direction the strand leaves it. Across the frame's substeps they go from where the last frame left them to this
   frame's root frame.
2. **Integrate** the other points (position Verlet): drag toward the air's velocity at rate `damping`, then gravity.
   The air's velocity is `wind` with its speed varied by `gust_amplitude` at `gust_frequency`, along and across the
   wind; with no wind the drag is plain damping.
3. **Shape.** Each point is pulled toward its rigid pose with compliance `shape_compliance * u^2`, `u` running from 0 at
   the root to 1 at the tip. This is what keeps the style: which way a strand leaves the head and falls. A free tip
   settles up to `9.81 * shape_compliance` metres from its rigid pose under gravity.
4. **Bend,** from the root to the tip. Point `i` belongs at `x[i-1] + R * (rest[i] - rest[i-1])`, `R` being the smallest
   rotation from the rigid direction of segment `(i-2, i-1)` to its current direction: the rest curvature, carried in
   the root's frame. The correction is shared by the three points by the constraint's gradient (for a straight rest
   shape, the usual `(1, -2, 1)`). One sweep makes this stiff against kinks and weak against long bends, which the shape
   pull covers.
5. **Collide, then stretch,** three times (`HAIR_STRETCH_PASSES`). Stretch is a distance constraint between neighbours
   with `stretch_compliance` (0). A strand's stretch constraints form a chain, so the linear system for their
   multipliers is tridiagonal, and it is solved exactly (Thomas algorithm) in one pass up and one down the strand.
6. **Collide** once more, with friction, so a substep ends with no point inside a collider.

**XPBD or PBD.** The constraints are XPBD in its small-step form (Macklin et al. 2019): one solve per substep, so the
multipliers start at zero and none are stored, and a compliance means the same at any substep count. With the default
stretch compliance of 0 the stretch constraint is PBD's. What matters more is how it is solved. A sweep of pairwise
projections along a hanging strand leaves each segment stretched in proportion to the points below it (about 2 cm on a
32-segment strand at 4 substeps), and more sweeps help slowly; the direct solve leaves about 1e-3 of a segment's length
after one pass and 1e-5 after two, each at the cost of two sweeps.

Three forms of the bend constraint were tried first and are not what is there. Moving only the child (follow the
leader) whipped strands apart within a second. Sharing the correction between the child and its parent alone looked
right but kept some strands moving for ever at some settings: it leaves a torque with no reaction. Distance constraints
two and three segments apart were stable and left strands crumpled after fast motion.

#### The Cosserat solver

`hair.sim {solver: "cosserat"}` (`BR_HAIR_SOLVER=cosserat` in the environment starts the runtime with it), added in step
S2 of the simulation rework as a prototype beside `rod`: Stable Cosserat Rods (Hsu, Wang, Wu and Yuksel, SIGGRAPH 2025).
Its arithmetic is [`HairCosseratShared.h`](../Plugins/Hair/include/Hair/HairCosseratShared.h), one text for the shader
([`hairCosserat.hlsli`](../Plugins/Hair/shaders/hairCosserat.hlsli), entry point `HairSimulateCosseratCS`) and the CPU
tests ([`HairCosseratCpu.h`](../Plugins/Hair/tests/HairCosseratCpu.h)); the closed-form orientation update and the
position step are derived from the authors' MIT-licensed CPU reference (github.com/jerry060599/StableCosseratRods,
`KittenEngine/Cosserat/sim/lambda.cpp`, `vbd.cpp`, `iterate.cpp`; the notice is in the header). Their GPU code (YarnBall,
GPL-3.0) was not used. It shares with `rod` the time step and substeps, the kinematic root points, the integration (drag
from the relative wind, gravity, the velocity clamp, inertia scaling), the colliders, the groom's physical material,
`Hair.GuideFrames` (so render strands and simulation LOD turn with its frames exactly as with the rod's,
`HAIR_SIM_FLAG_ROD`) and the metrics. "Cosserat prototype measurements (S2)" has what it measured against `rod`.

**The model.** Points `x_i` and a unit quaternion `q_k` per segment, kept as the rod's frames are (groom rest space to
world), so segment `k`'s director is `q_k e_k q_k^-1` with `e_k` the segment's groom-space rest direction (the paper's
`d3`) and the rest Darboux quaternion `conj(q_k) q_{k+1}` of every joint is the identity: the groom's curvature is in the
`e_k`. Per unit linear density of the guide (the `N` fibres it stands for), with `l` rest lengths:

- mass `0.5 l` of each segment at either end (lumped, the paper's);
- stretch and shear `E_ss = k_ss / 2 |(x_{k+1} - x_k) / l_k - q_k e_k q_k^-1|^2`, `k_ss = k~_ss l_k`;
- bend and twist `E_bt = k_bt / 2 |conj(q_k) q_{k+1} - phi q0_k|^2` over all four components, `phi` the sign of the
  closer of `+-q0_k`, `k_bt = 4 k~_bt / l_joint` (`l_joint` the mean of the joint's segments). For a small turn `theta`
  this is `k~_bt theta^2 / (2 l_joint)`, the discrete elastic rod's bend energy, so `k~_bt = EI / (rho A)`:
  `1e-8 / rod_bend_compliance` from the groom's material (or `hair.sim`'s override). **Twist takes the same scalar:** the
  paper's model has one stiffness for bend and twist (its anisotropic form is listed as future work, and the closed form
  needs it isotropic), so `GJ = EI` here, not the material's `2 G / E` times it (0.7 by default): the torsion test reads
  0.7 of theory times the clamp's share.
- `k~_ss` is not the material's `EA`: with it the orientation step could not move the points at all in a few sweeps (it
  turns a frame by `k_bt / (k_bt + 2 k_ss)` of the way from its segment toward its neighbours, about 1e-4 for a real
  fibre). It is `cosserat_stretch_ratio` times `4 k~_bt / l^2` at each segment's own length, so that share is the same at
  any resolution; inextensibility comes from the exact stretch solve after the sweeps.

**One substep**, after the rod's integration and the optional shape pull (both of which set each point's inertial target
`y`):

1. **The start.** The sweeps start from `y` less the share of gravity's step that the point's own acceleration along
   gravity did not show over the last substep (Chen et al. 2024's adaptive start, as the reference's `startIterate`): a
   point at rest on its supports starts where it is. Without it a strand at rest sags by what a few sweeps cannot lift
   back each substep (4 to 15 mm on the stress grooms at rest).
2. **`cosserat_iterations` sweeps**, each of positions then orientations, one thread per guide, so Gauss-Seidel along
   the strand (the paper's GPU code is Jacobi with the two in separate passes; with a thread per guide Gauss-Seidel is
   free and propagates further):
   - **positions** (root to tip, the next sweep tip to root): each free point's local Newton step on its inertia `m / h^2`
     and its two segments' stretch and shear, a diagonal Hessian (`vbd.cpp`'s); then out of the colliders. The local
     problem's Hessian is a multiple of the identity, so its minimizer outside a collider is the free minimizer projected
     onto the surface: contact is unilateral by construction (a point the step takes out of a surface just leaves), and how
     far the projection moved it is the normal force over the stiffness, which bounds Coulomb friction against the
     collider's material point in the same units (the rod's `HairRodFrictionMove` and `HairColliderSurfaceStep`).
   - **orientations** (root to tip): each free segment's quaternion in closed form, the quasistatic minimizer of its
     stretch-and-shear and its two joints' energies with the points held: `q = normalize(v b e + lambda b)`, `v = -2 k_ss /
     l (x_{k+1} - x_k)`, `b` the joints' pulls `k_bt phi q_{k-1} q0_{k-1} + k_bt phi q_{k+1} conj(q0_k)`, `e` the director,
     `lambda = |v| |e| + |b|` (the paper's eq. 18 and its approximation, eq. 22). Segment 0's frame is the root's.
3. **`cosserat_stretch_passes` collide-and-stretch passes** (the rod's and `current`'s exact stretch solve), then the last
   collision, which keeps no velocity into a surface.

**Rest state.** The groom gives the rest Darboux quaternions (identity, as above). With `cosserat_sag_free` (on) the
solver works out, every frame from the groom's points, a sag-free rest state in its own parameters, walked from the tip:
each segment's director is prestressed to `e_k - sigma_k`, `sigma_k = T_k / k~_ss` with `T_k` the build gravity
(`kRodBuildGravity` along the groom's -Y, times gravity's magnitude) times the mass the segment holds up, so each point's
stretch forces carry its weight at the groomed shape; and each joint's rest quaternion is turned so that every frame's
torques balance there (`k_bt,k-1 a_{k-1} = k_bt,k a_k - 2 k~_ss,k l_k (e_k x sigma_k)`, `a` a rest quaternion's vector
part; `HairCosseratRestSigma`, `HairCosseratRestMoment`). A prestress is capped at a quarter of its director and a rest
turn at 0.25 radians, as the rod's. The paper has no sag-free initialization (its future work); this one is exact at the
groomed shape (`HairCosseratTests.cpp`: what is left is float rounding of the two opposing stretch forces at each point,
under 0.25% of gravity). The same anchored shape pull as the rod's is optional (`cosserat_shape_compliance`).

| `hair.sim` field | Default | Meaning |
|---|---|---|
| `cosserat_iterations` | 4 | Sweeps (positions, then orientations) a substep. |
| `cosserat_stretch_ratio` | 0.25 | `k~_ss` over `4 k~_bt / l^2`. |
| `cosserat_stretch_passes` | 1 | Exact stretch solves after the sweeps, each after a collision (0 to 3). |
| `cosserat_sag_free` | true | The sag-free rest state; false: plain directors and identity rest joints. |
| `cosserat_shape_compliance` | 0.005 | s^2 at the tip, as `rod_shape_compliance`; 0: no pull. |
| `cosserat_fused` | false | One sweep an iteration over both, each point's step followed by the orientation of the segment it closes. |

`substeps` (`hair.sim`'s, 4) matter more to it than to `rod`: see the measurements. `BR_HAIR_COSSERAT_ITERATIONS`,
`_STRETCH_RATIO`, `_STRETCH_PASSES`, `_SAG_FREE`, `_SHAPE_COMPLIANCE` and `_FUSED` in the environment set them at start.
The rod's contact and twist metrics stay 0 under it.

**Memory.** Per guide row: `Hair.GuideFrames`' two `float4` (32 bytes, the rod's buffer) and four of `Hair.SimScratch`'s
five `float4` (64 bytes: the segment's prestressed director and rest length, the joint's rest quaternion, the point's
inertial target, its last velocity), 96 bytes in all against the rod's 112 (32 of frames, 80 of factor scratch) plus the
rod's 32 bytes a groom point of `Hair.GuideRodRest`, which `cosserat` does not read. No factor scratch: half of what it
uses is its rest state, which could be kept per groom point (as `Hair.GuideRodRest` is) instead of per guide row.

### Simulation LOD

How many guides an instance simulates follows how large its groom is on screen, and an instance the view does not
show is not simulated at all ([Following the view](#following-the-view)). The guide-capable set is in levels
(64, 192, 768 and 3,072 guides with the builder's defaults), and every guide above level 0 has up to three parents in
the level below, with weights (`HairGuideBinding`). The runtime takes up to `HAIR_MAX_GUIDE_LEVELS` (8) levels.

**The simulation level.** Each instance has a fractional simulation level, `sFrac` (`HairInstanceGPU::simLevel`),
between 0 and its groom's level count:

- above 0, its level 0 guides are simulated;
- a guide of level `k >= 1` is simulated when `sFrac >= k + randomOffset`, its own offset in [0, 1), so guides come and
  go one at a time as `sFrac` moves, not a level at a time;
- at the level count every guide is. At 0 none is: the instance is not simulated, and its strands follow their roots
  rigidly, exactly as with the simulation off.

So between 0 and 1 only level 0 is simulated, and nothing changes until `sFrac` reaches 0.
`HairGuideIsSimulated` in [`hairCommon.hlsli`](../Plugins/Hair/shaders/hairCommon.hlsli) is the one place that applies
the rule.

**Choosing it** is the CPU's work, once a frame (`PlanSimLevels` in
[`HairRuntime.cpp`](../Plugins/Hair/src/HairRuntime.cpp)), from the instance's *coverage*: the radius of the groom's
rest bounds (half the diagonal of its box, times the entity's scale) over its distance from the main camera, times
`projection[1][1]`. That is the diameter of the bounds on screen over the height of the view, so a groom whose bounds
fill the view from top to bottom has coverage 1. The scenario's groom, a 0.5 m sphere with 0.9 m of hanging hair, has
coverage 0.72 from 4.2 m with a 50 degree field of view.

| Coverage | `sFrac` |
|---|---|
| `lod_full_coverage` (1) and above | the level count: every guide |
| `lod_level0_coverage` (0.125) | 1: level 0 alone |
| `lod_off_coverage` (0.03) and below | 0: nothing |

In between `sFrac` is linear in the logarithm of the coverage. With four levels and the defaults that is one level for
each halving of the groom's size on screen: a level holds four times the guides of the one below, so the simulated
guides per screen area stay roughly the same.

That is for a groom wholly in view. One partly outside it takes the level of the part that is inside, and one wholly
outside is not simulated ([Following the view](#following-the-view)).

- **Rate.** `sFrac` moves toward what the coverage asks for by at most `lod_rate` (2) levels per simulated second.
- **Staying put.** `sFrac` sets off only once its target is more than 0.02 levels away, and then goes all the way; an
  instance that is not simulated starts only when its coverage asks for a level of 0.25 or more. A groom at a steady
  distance therefore does not flicker between states.
- **Starting.** An instance starts at its target level at once, with every guide on its rigid pose and at rest in
  world space, which is where its strands were. Its guides do not take up the entity's velocity. (An instance that
  stopped for being out of view starts differently: see below.)
- **Stopping.** Once `sFrac` is 0 the instance stays simulated for `demote_seconds` and two more steps, while its
  level 0 guides blend back onto the rigid pose (below), and then stops.
- **Forced levels.** `lod_force_level`, and `hair.simlevel` for one instance, apply at once, with no rate limit, and
  wherever the instance is: a forced level is simulated out of view too.
- **Budget.** With `lod_point_budget` above 0, when the levels asked for would simulate more guide points than that
  over all instances, every instance's level is multiplied by one factor, found by bisection over each groom's sorted
  table of the level every guide is simulated from. A level is never scaled below level 0 alone, so the budget does not
  turn an instance off and cannot be met where the level 0 guides alone pass it.
- The coverage uses the entity's matrix from the per-object buffer the frame binds, and the attach bone's skin matrix
  for an instance on a bone. Without that buffer's rows on the CPU the instance simulates every guide.

#### Following the view

`PlanSimLevels` asks one function, `OnScreenExtent` in [`HairRuntime.cpp`](../Plugins/Hair/src/HairRuntime.cpp), whether
a view needs an instance's hair and how much of it: the size on screen, over the view's height, of the part of the
groom's bounding sphere that is inside the view (the sphere's coverage times the smaller of the shares of its width and
of its height that are on screen). 0 means no view shows any of it. There is one view, the main camera: hair is in no
reflection, and the shadow view does not count (a groom only its shadow shows is not simulated and casts the shadow of
its rigid pose: [Shadow casting](#shadow-casting)). A second view would be a second `HairView` in the frame's inputs and the larger of the
two answers; nothing else knows how many views there are.

- **The test** is the select pass's, on the CPU, in the same frame: the sphere against the main camera's six view-space
  planes. The sphere is centred on the middle of the groom's rest bounds, through the entity's matrix (and the attach
  bone's), and holds every cluster's bounding sphere. The select pass grows a cluster's sphere by 25%; this one is
  grown by 50%, so an instance counts as in view a little before any strand of it can be drawn, and a frame's
  difference between the CPU's camera or bones and the GPU's does not matter. The evaluate pass counts the strands it
  draws of instances the CPU found out of view (`unseen_strands_drawn`): it has to be 0.
- **Partly in view.** The level is the one the coverage gives while the visible part is at least as large as the rest
  bounds' own coverage, and the level of the visible part's size below that, but never less than level 0 alone while
  any part is in view and the coverage asks for level 1 or more. So a groom that slides out of the view loses levels as
  it goes, guide by guide with the usual blends, and one that slides in gains them. It makes no difference which part
  is in view: a head on screen with its hair off it and hair on screen with its head off it are both the sphere of the
  whole groom, partly in view.
- **Leaving.** An instance wholly out of view is still simulated for `lod_view_grace_seconds` (0.25), with level 0
  alone as its target, and then stops as it is: it is not blended back to the rigid pose, nothing is drawn of it, and
  its guide rows keep the shape it had. The grace is what keeps a groom at the edge of the view from stopping and
  starting; a groom that comes back within it was never interrupted. It keeps those rows until an instance in view
  needs them ([Guide rows](#guide-rows)); a groom whose rows were taken has no kept shape, and enters as one that was
  never simulated but is not settled unseen first.
- **Entering.** An instance that stopped that way starts again in the frame its sphere touches the view, before the
  frame's strands are evaluated, from the shape it kept (`HAIR_SIM_FLAG_KEEP_SHAPE`): every guide the solver owned when
  it stopped, and that the level still asks for, starts at rest with each point at the offset from its rigid pose that
  it had; the others are evaluated from those. It starts at the level it stopped at (or its target, if lower), and the
  level then rises at `lod_rate` with ordinary promotions. So a camera that turns to a groom, however fast, finds it in
  the shape it last had, hanging and not on its rigid pose, and nothing is drawn of it before that frame. What is lost
  is its motion: it starts at rest. The offsets are kept in world space and not turned with the head, so a head that
  turned a long way while out of view starts from a shape that is wrong by that turn, and settles from there.
- **Settling unseen.** An instance with no kept shape, which would be simulated if it were in view, is started out of
  view too, at level 0 alone, and stops like any other once it has had `lod_settle_seconds` (1.5) of simulation since
  it started from its rigid pose. Otherwise a groom that came near behind the camera, or was there when the simulation
  was turned on, would be seen settling from its rigid pose when the camera turned to it. This is the one case in which
  hair nobody sees is simulated: for a second and a half, once, at 64 guides a groom. With `lod_settle_seconds` 0 it is
  not, and such a groom is seen settling. Settling unseen takes free guide rows only: when there are none the groom
  is left as it is.
- An instance that starts in view with no kept shape (a groom attached in view, the simulation turned on, a reset)
  starts from its rigid pose and is seen settling, as before.
- A groom whose roots follow their own joints (`per_root`) has no bounds on the CPU and always counts as in view.

`hair.sim`'s metrics give each instance's `in_view` and `view_extent`, and `resumed_guides` in the frame it starts from
a kept shape.

**Guides the solver does not own.** `Hair::GuideLevels`
([`hairGuideLevels.hlsl`](../Plugins/Hair/shaders/hairGuideLevels.hlsl)) runs after the simulate pass: one dispatch per
guide level, coarsest first, over that level's guides of every simulated instance (rows of `Hair.SimGroups`, like the
simulate pass), with a barrier after each, because a level reads the rows of the level below and writes its own in the
same buffer. A guide that is not simulated is evaluated from its parents. For
a point at curve parameter `u`:

```
rigid    = the point following its own root rigidly
for each parent p:  P = p's curve at u,  Pr = p's rigid curve at u
                    R = the smallest rotation from the chord (Pr - p's rigid root) to the chord (P - p's root)
                    q_p = P + R * (rigid - Pr)
position = sum of weight_p * q_p, over the sum of the weights
```

A level 0 guide has no parents and goes to its rigid pose. The rows of such a guide hold what a simulated guide's do:
the position, the position at the end of the previous frame (so motion vectors follow it like any guide), the rigid
pose, and a velocity, the point's motion over the frame's simulated time, in the solver's own fields. Every guide of a
simulated instance therefore has live rows; deeper levels and the evaluate pass read them without asking who wrote them.

This is the rule render strands follow their guides by, with one difference: the rotation comes from the parent's
chord, from its root to the sampled point, and not from its tangent there
(`HairSkinToGuideChord` in [`hairGuideSkin.hlsli`](../Plugins/Hair/shaders/hairGuideSkin.hlsli)). With the tangent,
guides evaluated through three levels thrashed. The largest motion of any guide in a frame, relative to its root, with
the head swaying 5 cm:

| | every guide simulated | level 3 | level 2 | level 1 (64 guides simulated) |
|---|---|---|---|---|
| wavy groom, tangent | 11.6 mm | 23.1 mm | 128.7 mm | 350.9 mm |
| wavy groom, chord | 11.8 mm | 9.8 mm | 13.1 mm | 13.6 mm |
| straight groom, tangent | 8.5 mm | 11.9 mm | 25.5 mm | 29.7 mm |
| straight groom, chord | 11.4 mm | 8.7 mm | 8.9 mm | 9.9 mm |

A guide can be 20 cm from its parent, and what it gets is the next level's parent. The likely cause is that the
tangent's rotation carries no twist: along a wavy parent it swings from side to side with the waves, which over such an
offset puts waves of its own into the child, whose tangents then turn further than the parent's did. The chord is an
integral of the curve and not a derivative, so an error in a parent does not grow in its children. Render strands keep
the tangent: they are about a centimetre from their guides and one step from them.

**Promotion and demotion.** A guide's state is in the first of its rows: whether the solver owns it, whether it is in a
blend, and how far into it (`HAIR_GUIDE_STATE_*`, `guideBlend`). The simulate pass keeps it; the guide-level pass does
the blending, after the frame's steps, by moving a blending guide's simulated state toward its evaluated state by a
share of the distance between them (`HairGuideBlendPull`). It moves the solver's previous position with the point, so
the pull adds no velocity.

- **Promotion.** A guide the level newly asks for is simulated from its rows as they are: its evaluated position and
  velocity. The solver at once enforces what an interpolated shape does not satisfy (rest lengths, the colliders) and
  the strand starts toward a shape of its own, so a guide that is only seeded moves abruptly in its first frames. The
  blend holds it: in its first frame the guide is put back exactly on its evaluated state (a share of 1), and the share
  falls to 0 along a smoothstep over `promote_seconds`.
- **Demotion.** A guide the level no longer asks for is simulated for `demote_seconds` more. Each frame it is moved by
  the share of the remaining distance that a smoothstep covers in that frame, and by all of it in the last, after which
  it is no longer simulated. Were neither state moving, it would follow the smoothstep from one to the other.
- **Turning round.** A demotion on a guide the level asks for again just ends, and the guide goes on from where the
  blend had brought it. A promotion on a guide the level drops becomes a demotion from its start.
- **Level 0** is demoted to the rigid pose, when `sFrac` reaches 0; it is promoted by the instance starting.
- A reset or a teleport puts a guide on its rigid pose and ends its blend.

What the blends buy, measured with the level sweeping between 2 and 3.5 at 1/150 of a level a frame under the sway (the
largest motion in a frame of a guide that changes state, and the mean over the frames of that largest, against the same
for the other guides):

| | changing guides | other guides |
|---|---|---|
| promotions, 0.25 s blend | 25.8 mm (mean 6.9 mm) | 36.8 mm (mean 8.6 mm) |
| promotions, no blend | 59.2 mm (mean 9.5 mm) | 33.8 mm (mean 10.5 mm) |
| demotions, 0.25 s blend | 11.9 mm (mean 4.8 mm) | 12.6 mm (mean 4.8 mm) |
| demotions, no blend | 65.6 mm (mean 10.9 mm) | 31.5 mm (mean 5.9 mm) |

**Which guides the passes cover.** Only instances that are simulated this frame: one that no view shows is in none
of the lists. The guide-level pass covers every guide of a simulated instance: a thread whose
guide is simulated and in no blend returns after reading three rows. The simulate pass covers an instance's guide
levels 0 to `floor(h)`, where `h` is the highest `sFrac` the instance has had in the last `demote_seconds` (and a few
steps): a guide of level `k` is simulated from `sFrac = k + randomOffset`, and one the level has stopped asking for is
still simulated for `demote_seconds`. In the frame an instance starts, starts again from a kept shape or is reset it
covers every guide, because that frame writes every guide's state. Inside the covered levels a thread whose guide is not simulated returns after reading
four rows (the instance, the guide's binding, its point range, its first point).

Both passes used to be dispatched per instance (the guide-level pass per instance and level, with a barrier each). With
a hundred grooms that cost far more than the work: [POC measurements](#poc-measurements) has the numbers before and
after.

**Limits.**

- **The simulate pass's time has a floor.** A guide is one thread running a long serial loop, so the dispatch takes
  about as long as its slowest thread group however few groups have work. Reducing the level therefore reduces the
  pass's time by less than the guides it drops. The pass is one dispatch for every instance, so the floor is paid once
  a frame and not once per groom ([POC measurements](#poc-measurements)).
- **The guide-level pass follows the simulated grooms, not the drawn strands.** It evaluates every guide of every
  simulated instance that the solver does not own. Simulated instances are the ones in view, and measured, the strands
  drawn of a simulated groom wholly in view depend on every one of its guides, or all but a few in a thousand, while
  its guides are a seventh of its strands or fewer ([View-following measurements](#view-following-measurements)), so
  marking the guides in use would save little. It would save about half on a groom that is half out of view, and on a
  groom with as many guides as strands, in proportion to the strands the LOD drops.
- **Visibility is the frustum's.** A groom behind a wall, or behind other grooms, is in view and is simulated.
- Evaluated guides are not collided: a guide between parents on either side of a collider can pass through it. A
  promoted guide comes out of it over its blend.
- When `sFrac` reaches 0 with the groom still large on screen (a forced level), the hair moves from its simulated shape
  to the rigid one in `demote_seconds`: a quick, visible settle, with no jump. At the default off coverage the groom is
  a few dozen pixels tall.
- Parents are strictly in the level below, with inverse-distance weights, and the chord's rotation carries no twist.
- One level per instance, from the main view only (`OnScreenExtent` is where another view would be asked).

### The hair visibility target

`Hair.Visibility` is an `R32G32_UInt` texture at the render resolution, read and written as one `uint64_t` per pixel,
exactly as the opaque visibility buffer is. `Hair::Raster` clears it to all ones ("no hair") every frame and writes it
with `InterlockedMin`, so the nearest segment wins.

| Bits | Field |
|---|---|
| 63..33 | Depth: `asuint(linear view depth) >> 1`, the depth field of the opaque visibility buffer (`PackVisKey` in `visibilityPacking.hlsli`), so the two compare directly. |
| 32 | Unused, 0. |
| 31..16 | Visible-cluster index: the row of `Hair.VisibleClusters`. |
| 15..10 | Strand index within the cluster; 0 is its lowest rank. |
| 9..0 | Segment index along the strand, from the root, at the cluster's drawn vertex level. |

Bits 31..0 are the segment id. The list holds at most 65,535 clusters, one fewer than its field could name, so no real
id is `HAIR_INVALID_INDEX`. The constants are in
[`HairRuntimeGPUTypes.h`](../Plugins/Hair/include/Hair/HairRuntimeGPUTypes.h) and the packing in
[`hairCommon.hlsli`](../Plugins/Hair/shaders/hairCommon.hlsli). A reader finds the strand through the visible cluster:
its instance, its cluster, then the cluster's `strandOffset` plus the strand index. Visible-cluster indices are only
good for the frame that wrote them.

On the [layered path](#the-layered-path) the target is the nearest of a pixel's three layers: `Hair.Layer1` and
`Hair.Layer2` hold the same kind of key for its second and third nearest segments, all ones where there is none. So
everything that reads the nearest key (the debug views, the probe) works on both paths.

### The rasterizer

`Hair::Raster` runs one thread per pool row. A row that starts a segment draws it:

- Both ends are projected with the main camera's view-projection, the one the opaque geometry was rasterized with. A
  segment behind the near plane is dropped; one that crosses it is clipped.
- The segment's *footprint* is a screen-space trapezoid with round ends: a pixel is in it when its centre is within the
  segment's half-width of the nearest point on the centreline. The half-width is interpolated between the two ends and
  is at least half a pixel, so the footprint of every strand is at least one pixel wide and has no gaps: no strand is
  missed, however thin.
- Pixels are walked along the segment's longer screen axis, and in each column only those near the centreline are
  tested. A segment tests at most 4,096 pixels (`HAIR_RASTER_MAX_PIXELS_PER_SEGMENT`); one that needs more is cut short
  and counted in `segments_capped`.
- A footprint pixel's depth (perspective-correct along the segment) is compared with the opaque visibility buffer's
  depth field at that pixel. Hair at or behind the opaque surface is rejected and counted in `pixels_occluded`.
- **Coverage.** The share of a footprint pixel the strand covers is its true width there (the pool's width: the LOD's
  width scale and the boundary strand's fade included) over the footprint's: `min(width / max(width, 1 px), 1)`. A
  footprint's pixel count follows its area, so the coverage summed over the footprint is the strand's true projected
  area, whatever its direction on screen. A strand a pixel wide or more has coverage 1 and hard edges, as before.
- **Stochastic acceptance** (`coverage` `white` or `interleaved`). The pixel is written only when a random number in
  [0, 1) is below the coverage. The number is per pixel, per strand and per frame: it changes every frame, so the
  temporal upscaler averages the outcomes into the strand's true weight, and it is independent between the strands over
  one pixel, so several thin strands combine as independent occluders. The nearest *accepted* segment wins, so a pixel
  shows strand `k` with probability `c_k` times the product of `1 - c_j` over the strands in front of it, which is what
  compositing them front to back would give, and what is behind sparse hair (other hair, the scalp, the background)
  shows through in the frames no strand is accepted. A strand of zero width (the boundary strand at the start of its
  fade) is never written. `white` hashes the pixel, the strand and the frame (PCG). `interleaved` is interleaved
  gradient noise over the pixels, shifted each frame, plus a hash of the strand, so the accepted pixels along one strand
  are evenly spaced; measured, the two are not told apart after the upscaler
  ([Partial coverage measurements](#partial-coverage-measurements)).
- **Joints.** With coverage on, a strand's segments meet end to end: a pixel past one of a segment's ends belongs to the
  neighbouring segment, and only the strand's own two ends are round. The round joints of the opaque form put the pixels
  around every vertex in two footprints, which would count their coverage twice (about a fifth more for a segment four
  pixels long). At a bend the two footprints overlap on the inside and leave a wedge on the outside, of equal areas to
  first order. With `coverage` `off` the joints are round, exactly as before, and every footprint pixel in front of the
  opaque surface is written.

A pixel in which no strand is accepted holds no key: the resolve leaves it alone, and it keeps the surface, depth and
motion vector of whatever opaque surface is behind the hair.

**On the layered path** nothing is accepted at random, whatever `coverage` says, and the joints are always end to end:

- **Three layers.** Every owned footprint pixel in front of the opaque surface, of a strand with any width, offers its
  key to the pixel's layers by a chain of `InterlockedMin`. The write to the first layer returns what the layer held;
  the larger of that and the key goes on to the second layer, and the larger of those to the third. Each step keeps the
  smaller value and passes the other on, so whatever the order the threads run in, the three layers end holding the
  pixel's three smallest keys, nearest first.
- **Early reject against the third layer.** Before the chain the key is compared with the third layer by a plain load,
  as Indiana Jones does. That layer only falls during the pass, so a key not below the value read can never be one of
  the pixel's three nearest: a stale read can only fail to reject, which costs the three atomics it would have saved,
  and never rejects a key that belongs. In a dense groom most footprint pixels are behind three strands already and
  stop here (`layer_rejected`).
- **Coverage is always added**, rejected or not, into the [coverage target](#the-coverage-target): the composite needs
  the sum over every strand. A strand that covers its pixel whole (coverage 1) adds 16 pixels' worth, not 1
  (`opaque_coverage`, on): nothing shows through it, so the pixel is opaque from it on wherever among the pixel's
  strands it lies, and the composite's remainder says so. Before, such a strand behind the third layer counted as
  `1 - exp(-1)`, 63% opaque. With `coverage_saturation` above 0 a pixel whose sum has reached that many pixels' worth
  takes no more (`coverage_skipped`): the same kind of plain load, of a value that only rises.
- **Marks for the shade pass.** A segment that offers a key to any pixel's layers marks its two rows of
  `Hair.PoolColors` with the frame's number. Only such a segment can be in a layer when the pass ends (a key that ends
  in a layer was below the third layer when it was compared), so the shade pass lights the marked vertices and no
  others. `Hair::ShadeList` then gathers the marked rows into `Hair.ShadeList`
  ([The layered path](#the-layered-path)).

This is the simple form, the **direct rasterizer**: no tiles, no binning, and no anti-aliasing of the edges of a strand
wider than a pixel. Every strand of the pool is drawn, hidden or not. The main view is assumed to be a perspective view
(clip `w` is the linear depth). The surface path always uses it; the layered path uses it or the culled rasterizer.

### The culled rasterizer

The direct rasterizer's cost follows every strand of the pool, and in a close groom nearly all of them are behind
other hair: with `wStraight` filling the view it visits 35 footprint pixels for each pixel that shows hair.
[`hairRasterCulled.hlsl`](../Plugins/Hair/shaders/hairRasterCulled.hlsl) fills the same targets from the same
footprints, pixel for pixel, and skips hair that hair hides. It draws the layered path when `hair.render` `raster` is
`culled`, or `auto` (the default) and a groom in view has strands at least `auto_width_pixels` (0.75) wide on screen at
its middle; `direct` never uses it. [Rasterizer cost measurements](#rasterizer-cost-measurements) has what it buys,
where it loses and why the rule is the strand width.

**The hidden depth.** `Hair.Occlusion` holds, for every pixel, the depth from which hair adds nothing to the pixel. It
starts each frame as the opaque surface's depth (`HairOcclusionInitCS`), and hair lowers it during the pass in two
ways:

- **A strand that covers its pixel whole** (coverage 1: a strand a pixel wide or more) lets nothing through. The hidden
  depth falls to its depth (`occlude_opaque`). It adds nothing to the coverage sums: the pixel is marked saturated, and
  the composite takes the remainder of a marked pixel as fully opaque. In the layers it takes its own place only; what
  it pushes out of a layer is behind it and is dropped.
- **Saturated coverage** (`occlude_saturated`). Every pixel has a *split depth*, a guess carried from the frame before
  (`Hair.SplitGuess`). Coverage is summed apart in front of it (`Hair.Coverage`) and behind it (`Hair.CoverageFar`).
  When the sum in front reaches `saturation` (10 pixels' worth) the hair in front of the split depth alone hides what
  is behind it, to within `exp(-(saturation - 3))` of the pixel, whatever is behind: the hidden depth falls to the
  split depth, and the pixel is marked saturated. The guess moves from frame to frame toward the nearest depth that
  saturates (`HairOcclusionUpdateCS`: nearer while the sum in front is over twice the saturation, further while it is
  under it and the whole sum is not). A wrong guess costs time and not the image: too near and the pixel does not
  saturate, too far and less is skipped.

A footprint pixel at or behind the hidden depth is skipped: no coverage add, no layer write. The hidden depth only
falls during a pass and is read by a plain load, so a stale read draws a pixel it could have skipped, and never skips
one it should have drawn.

**Why the composite cannot tell.** A strand that covers the pixel whole is either in the pixel's three layers, and then
the layers are opaque with it and nothing behind is blended, or behind them, and then the remainder is opaque (the
coverage rule of [The rasterizer](#the-rasterizer), which the direct rasterizer applies too). Hair behind such a strand
adds nothing in either case. Hair behind a saturated split depth adds to a remainder that is already `1 - exp(-7)` or
more. So the two rasterizers give the composite the same pixel, to that tolerance; the layers a pixel holds behind an
opaque one can differ and are not looked at.

**Chunks and tiles.** A segment is cut into chunks of 8 pixels along its major axis, aligned to screen tiles of 8x8
pixels (`HAIR_RASTER_TILE_SIZE`). A chunk is the unit of work: one thread draws one chunk, so the lanes of a wave have
work of the same length (0.64 to 0.80 of the lanes are busy in the measured views), and a hidden chunk costs one test
and none of its pixels. `Hair.OcclusionCoarse` holds the largest hidden depth of each tile; a chunk whose nearest
point is behind that in every tile it touches is hidden. Within a column of a chunk only the pixels whose centre can be
inside the footprint are looked at (the centreline's place in the column, plus or minus the half-width times
`sqrt(1 + slope^2)`): about one pixel looked at for each pixel of the footprint, where the direct rasterizer's wider
column bound looks at three.

**Two passes, and the frame before as a guess only.**

1. `HairClassifyCS` (pass `Hair::Classify`), one thread per pool row, sorts the row's chunks. The **first pass** gets
   those that are probably in front (`first_pass`): `previous`, the default, takes the chunks that the tile depths of
   the last frames do not hide (`Hair.OcclusionHint`, below), of clusters that drew a pixel in the last two frames;
   `prefix` takes the first eighth of each cluster's drawn strands, which the rank order spreads evenly over the
   cluster; `both` either; `all` every chunk, with no late pass. The chunks go into `Hair.RasterItems` (a pool row and a
   chunk number in a `uint`), a wave taking its rows of the list with one atomic; the others are a bit each in the row's
   late mask (`Hair.PoolLate`; a segment longer than 31 chunks shares the last bit among the rest, which then go
   together).
2. `HairRasterItemsCS`, one thread per item, by an indirect dispatch of the list's length (`HairRasterArgsCS`).
3. `HairOcclusionUpdateCS`, one thread group per tile, takes the largest hidden depth of the tile's pixels as the
   first pass left them. A tile no chunk touched hides nothing. `HairOcclusionHintCS` then folds it into the guess for
   the next frames: a tile's guess rises at once to a larger depth and comes back down to a smaller one keeping
   `hint_decay` (0.8) of the difference a frame, so it is the largest tile depth of the last dozen frames or so.
4. `HairRasterLateCS`, one thread per pool row with a late mask, tests each late chunk against **this frame's** tile
   depths and draws it if it is not hidden.

**Why the guess spans frames.** The camera is jittered by a fraction of a pixel every frame for the upscaler, and each
jitter looks through different gaps between strands, so a tile's largest hidden depth is not the same from one frame
to the next even in a still view. With the last frame's depths alone as the guess, the first pass leaves pixels without
the strand that hides them, such a tile then hides nothing, and the late pass walks every late chunk over it. With the
span the first pass is larger and the late pass nearly idle; the time is the same either way
([Rasterizer cost measurements](#rasterizer-cost-measurements)), and about twice what a camera without jitter costs.

Nothing waits a frame to be seen. What the first pass leaves out is tested against the hidden depths of the frame
being drawn, which are exact, so hair that comes into view (a camera cut, a head turn, hair swinging open, a groom
entering) is drawn in the frame it does; `late_pixels_written` counts it. A bad guess makes the first pass draw too
little and the late pass, which is the slower one for the same work (its threads have segments of different lengths),
draw the rest. When the item list is full the chunks that do not fit are left to the late pass
(`raster_items_overflow`).

**Marks.** A segment that writes a layer marks its two pool rows for the shade pass, as in the direct rasterizer. Far
fewer segments do: a hidden strand is never lit.

#### Hidden clusters

The select pass needs to know which clusters the camera does not see: they still have to be in the pool, because the
[density volume](#the-density-volume) is filled from it, but not with every strand. `Hair.ClusterState` keeps two
things per cluster of every instance (`HairInstanceGPU::clusterSeenBase` is an instance's first cluster):

- the frame it last drew a footprint pixel in front of the hidden depth (the rasterizer's stamp);
- its **detail scale**, which the select pass moves a step a frame toward a target and multiplies the cluster's detail
  level `l` by: 1 for a cluster that drew a pixel in the last two frames, and `hidden_detail` (0.25) for one that drew
  none, behind the head or under hair that hides it.

A hidden cluster at a quarter of its detail keeps a quarter of its strands in the pool, **at the width they have at
the cluster's own level** (`HairVisibleCluster::widthDetail`): they are the first strands of the ones it would draw in
view, not fewer and wider ones. A hidden cluster drawn fat would poke through the hair that hides it, be seen, be drawn
thin again and hide again; that was built first and measured (below). What the voxelizer deposits for each kept
strand is scaled up instead (`densityScale`, the ratio of the two levels' width scales), so the density in the volume
is the whole cluster's. Evaluation, classification, the late pass's tests and voxelization all cost a hidden cluster's
kept strands only.

The scale rises by `detail_rate_up` (0.25) a frame and falls by `detail_rate_down` (0.02), and strands come and go by
the boundary strand's fade, as with any change of `l`. A cluster that comes into view is drawn in that frame with the
strands it kept, at their true width, and has all of them four frames later: for those frames it is thinner than it
should be, by up to three quarters of its strands. The scale is held for the first three frames after the culled
rasterizer takes over from the direct one, whose frames leave no stamps. In frames the direct rasterizer draws the
scale is not applied.

| `hair.render` field | Default | Meaning |
|---|---|---|
| `raster` | `auto` | `direct`, `culled`, or `auto`: the culled rasterizer in a frame where a groom in view has strands at least `auto_width_pixels` wide, the direct one otherwise (it lets go a tenth below). `BR_HAIR_RASTER=direct` or `culled` in the environment sets the start value. |
| `auto_width_pixels` | 0.75 | The strand width on screen (the groom's widest strand, at the distance of the middle of its bounds) from which `auto` takes the culled rasterizer. |
| `first_pass` | `previous` | Which chunks the first pass draws: `previous`, `prefix`, `both`, or `all` (no late pass). |
| `opaque_coverage` | true | A strand that covers its pixel whole saturates the pixel's coverage. Both rasterizers. Off: it adds 1, as before, and `occlude_opaque` is off with it. |
| `occlude_opaque` | true | Such a strand hides the hair behind it. |
| `occlude_saturated`, `saturation` | true, 10 | A pixel whose coverage in front of its split depth reaches `saturation` pixels' worth hides the hair behind that depth. |
| `hidden_detail` | 0.25 | The share of its strands a cluster keeps in the pool while no pixel shows it. 1: all. |
| `detail_rate_up`, `detail_rate_down` | 0.25, 0.02 | How far the scale moves in a frame. |
| `hint_decay` | 0.8 | How long the first pass's guess remembers a tile's larger hidden depths: the share of the difference kept a frame. 0: the last frame's depths alone. |
| `raster_profile` | false | Count the loop iterations of the two passes' waves (`wave_iterations`). |
| `late_pass` | true | False, for measurement only: the late pass draws nothing, and hair the first pass left out is missing. |

**Not built:** a guess that survives the camera's jitter (one per jitter phase, or a first pass ordered front to back); a limit on the segments drawn in a frame or over a screen tile; 32-bit layer keys; occlusion baked into
the groom; a sort of the first pass's chunks by tile, or batching of pixel writes across a wave; any use of the hidden
depths by the shadow view, which has its own selection.



### The coverage target

`Hair.Coverage` is an `R32_UInt` texture the size of the visibility target. With `coverage_accumulate` on, the
rasterizer adds (`InterlockedAdd`) the coverage of every footprint pixel that is in front of the opaque surface, written
or not, in units of 1/65536 (`HAIR_COVERAGE_UNIT`): the summed coverage of the hair over each pixel, overlaps counted,
in the manner of the additive coverage layer of *Indiana Jones and the Great Circle*. It is cleared every frame. On
the surface path nothing shades from it: it is for the `coverage` [debug view](#debug-view) and for measurement, and is
off unless asked for. On the [layered path](#the-layered-path) it is always accumulated, and the composite takes from it
the coverage of the hair beyond a pixel's three layers. The culled rasterizer sums coverage in two targets, this one
for the hair in front of a pixel's split depth and `Hair.CoverageFar` for the rest, and the composite adds them. The
counters `pixels_covered` and `coverage_sum` ([Checking it](#checking-it)) are the same sum over the frame and do not
need the target. With `coverage` `off` the sum still uses the end-to-end joint rule, so the two modes report the same
coverage.

### The resolve

`Hair::Resolve` runs one thread per pixel of the hair visibility target. The rasterizer already rejected hair behind
the opaque surface, so every pixel that holds a key is resolved. Hair needs no extension point for this: every target
below is a named renderer resource (`Builtin::Surface::*`, `Builtin::PrimaryCamera::*`) that a plugin pass can declare
for unordered access, as SARP's grass does for the canonical surface.

**The hit.** The key names a visible cluster, a strand and a segment, and so two rows of the strand pool. The shader
projects them as the rasterizer did, takes the pixel centre's nearest point on the segment, and converts that screen
parameter to a perspective-correct one. From it come the world position on the centreline, the previous frame's
position, the width, and the tangent (the segment's direction, toward the tip).

**What a hair pixel gets.** This is the full set a pixel needs for the passes after material evaluation to treat it as
an opaque surface in the demo's raster pipeline:

| Target | Written | Read by |
|---|---|---|
| `Builtin::Surface::BaseColorOpacity` | the instance's base colour, opacity 1 | deferred shading, stochastic lighting |
| `Builtin::Surface::NormalRoughness` | the shading normal and the instance's roughness | deferred shading, ambient occlusion, stochastic lighting, reflections |
| `Builtin::Surface::SpecularAo` | F0 0.04, occlusion 1 | deferred shading, stochastic lighting |
| `Builtin::Surface::Emissive` | 0 | deferred shading |
| `Builtin::Surface::Motion` | current minus previous position in NDC, both projected without jitter | the upscaler, motion vector dilation, stochastic lighting's reprojection, screen-space reflections |
| `Builtin::Surface::Identity`, `Builtin::Surface::Records` | one record at the pixel's own index: semantic family 0, payload profile 0, no flags, OpenPBR table row 0 | deferred shading |
| `Builtin::PrimaryCamera::LinearDepthMap`, mip 0 | the key's depth (linear view depth) | virtual shadow page marking, ambient occlusion, light culling, deferred shading (position and the sky test); its other mips are made from it afterwards |
| `Builtin::PrimaryCamera::ProjectedDepthTexture` | `-M22 + M32 / depth` of the unjittered projection | the upscaler, motion vector dilation, the lens passes |
| `Builtin::Surface::DeviceDepth` | the same value | nothing in the renderer today |

Not written:

- `Builtin::Surface::Payload0` and `Payload1` (coat and fuzz): payload profile 0 tells readers to take them as zero.
- `Builtin::PrimaryCamera::DepthTexture`, the hardware depth buffer. A compute pass cannot write it. Screen-space
  reflections, the specular IBL pass, ray traced reflections and the debug spheres read it, and see the surface behind
  the hair.
- The opaque visibility buffer. Passes that decode it directly (ray traced shadows and reflections, CLod inspection)
  see the surface behind the hair.
- `Builtin::DebugVisualization`: the renderer's own debug outputs (`outputType`) show the surface behind the hair.

**Material.** A placeholder: the instance's base colour and roughness (`hair.attach`) as a dielectric with F0 0.04,
lit by the existing surface model. The shading normal is the direction to the camera with its part along the strand
removed, so a strand is lit as the side of a cylinder facing the viewer and its brightness follows the angle between
the light and the strand. Across a strand more than a pixel wide the normal turns from one edge to the other, which
shows the strand as round. The tangent is computed and is not stored: the canonical surface holds one normal, a
roughness and a specular colour, and its two payloads belong to the coat and fuzz lobes. A hair BSDF needs a place for
it (a payload profile of its own, or its own target).

**Motion vectors.** The evaluate pass writes each pool vertex's position under the previous frame's root frame and
previous model matrix; the resolve interpolates both positions at the hit and projects them with the camera's current
and previous view and unjittered projection, the convention of the renderer's own surfaces
(`ComputeClodMotionVectorFromPrevWorld`). They cover the entity's motion, the skeleton's and the camera's. The previous
position is this frame's selection at last frame's root, so a level-of-detail change does not appear as motion.

**Shadows.** Hair receives shadows: the virtual shadow map marks pages from the linear depth the resolve wrote, and
deferred shading looks them up at the hair pixel's position. On this path hair casts none
([Shadow casting](#shadow-casting) is the layered path's).

**Cost.** `Hair.Counters` row 16 counts the pixels resolved in a frame (`pixels_resolved`).

### The layered path

`hair.render {path: "layered"}` turns the resolve off and three things on: the rasterizer keeps
[three layers](#the-rasterizer) a pixel and always accumulates the [coverage target](#the-coverage-target),
`Hair::Shade` lights every drawn strand vertex, and `Hair::Composite` blends the layers over the lit frame. The scheme
is that of *Strand Hair in Indiana Jones and the Great Circle* (SIGGRAPH 2025, Advances in Real-Time Rendering); where
this differs from it, it says so.

**Shading, per strand vertex.** `Hair::Shade` writes a lit colour into `Hair.PoolColors`, parallel to the pool (three
half floats in a `uint2`), for the rows the rasterizer marked this frame: the vertices of every segment that reached
some pixel's layers ([The rasterizer](#the-rasterizer)). The mark is the frame's number in the row's fourth half, which
a colour leaves zero. Vertices of segments behind the opaque surface or behind three strands everywhere are not lit; the
marked ones are, whether or not their segment is still in a layer at the end.

- **The shade list.** The marked rows are scattered through the pool, under half of it in the views measured, and a
  pass that walks the pool and skips the others runs most of its thread waves with idle lanes. `Hair::ShadeList` runs
  one thread per pool row right after the rasterizer and appends the marked rows to `Hair.ShadeList` (one atomic a
  wave; the order is the pool's within a wave); `Hair::Shade` then runs one thread per row of the list. The GPU alone
  knows the list's length (`shade_list` in the counters), so the shade pass's dispatch covers the most rows the frame's
  pool can use and the groups past the end of the list return at once: there is no indirect dispatch. The list is the
  frame's set of lit vertices, and the rows the density volume's marches start from.

- **The shading point is the vertex, on the strand's centreline.** A strand has one colour across its width. A strand
  many pixels wide is therefore not shaded as round (the surface path turns its normal across the strand), and a
  shadow's edge is resolved along a strand only, at the spacing of its vertices: `segment_pixels` on screen, 4 pixels by
  default. The tangent is the direction between the vertex's two neighbours on its strand.
- **The light loop is hair's own** (`HairShadeCS`), built from the renderer's lower-level pieces: `EvaluateLightAtPoint`
  and `LightIncidentRadiance` (`lightModel.hlsli`) for what a light delivers, and `EvaluateLightOcclusion`
  (`lighting.hlsli`) for its shadow. The renderer's loop (`EvaluateDirectLighting`) is the surface model's and returns
  nothing for a light behind the surface; a fibre has no behind.
- **The response is one function,** `HairEvaluateBsdf(tangent, view, light, material, path, lobeMask)` in
  [`hairBsdf.hlsli`](../Plugins/Hair/shaders/hairBsdf.hlsli): the radiance toward the viewer per unit of irradiance
  arriving from the light on a plane facing it, so the cosine is included
  ([The hair shading model](#the-hair-shading-model)). `path` (`HairLightPath`) is what the hair between the light and
  the vertex, and around the vertex, does to it: the number of fibres in the way, which the vertex counts by marching
  its groom's [density volume](#the-density-volume) toward the light, and the groom's scatter table
  ([Multiple scattering](#multiple-scattering)). **This is how hair shadows itself.** An instance without a volume
  (`hair.volume {enabled: false}`, or no voxels left for it) is lit by every light in full, as before the volume
  existed: the far side of its groom is as bright as the near side.
- **The material** is the vertex's strand's: its instance's, with the strand's own offsets of absorption and roughness
  ([Material parameters](#material-parameters)).
- **Which lights** (`lights`). `list`, the default, walks every active light and tests its range. `grid` reads the
  vertex's froxel in the [light grid](lighting.md#the-light-grid), its forward run, which exists only in a recipe with
  `ClusterLodAlphaTechnique`. The demo's recipe has none: there the forward run is the opaque run, a froxel in front of
  the nearest opaque surface holds no light at all, the sun included, and `grid` leaves hair in front of the sky or the
  floor unlit in tile-sized blocks (measured below). `list` is right in every recipe and costs a range test per light
  per vertex. A vertex off screen or behind an opaque surface also has no froxel of its own, which `list` does not care
  about.
- **Shadows** are looked up at the vertex with the "normal" the lookup wants set to the direction of the light, so its
  receiver offset moves the lookup a few shadow texels toward the light. Hair receives the sun's
  [virtual shadow map](lighting.md) and spot and point lights' faces. **The shadow map only holds the pages that pixels
  of the frame's depth buffer asked for, and on this path hair is not in that buffer** when pages are marked. A vertex
  whose page nothing asked for is looked up in up to two coarser clipmaps (`shadow_coarser`); with no page there either
  it is lit (`shadow_missing`), as is one that reads a texel nothing was drawn into (`shadow_cleared`). The error is
  therefore always toward light, never a false shadow. Pages are marked through buffers private to the shadow map's
  passes, so hair cannot ask for its own without a core change; the counters bound it instead
  ([Layered path measurements](#layered-path-measurements): no vertex in any measured view found no page). The lookup's
  soft-shadow rays are randomized per pixel and frame; a vertex uses the pixel it projects to.
- **The environment** is the same response integrated against the renderer's image-based light, by four directions
  ([The environment](#the-environment)), each occluded by a march of the density volume that way, times `ambient`. It
  is added only in a frame that has image-based lighting.
- In stochastic lighting mode there is no shadow map and no entry for a receiver that is not a surface: hair is lit by
  every light, unshadowed.

**The composite.** `Hair::Composite` runs one thread per pixel. For each layer a pixel holds, nearest first, it finds
the hit again (`HairReconstructHit` in [`hairHit.hlsli`](../Plugins/Hair/shaders/hairHit.hlsli), shared with the
resolve), takes the layer's coverage `c` from its segment and width with the rasterizer's own arithmetic (the true
width over the footprint's, at least a pixel), and its colour `L` from the two vertex colours of the segment,
interpolated at the hit. Then:

```
front:      colour = sum over layers of T * c_i * L_i,   T = product of (1 - c_j) over the layers in front
remainder:  r = coverage target - (c_1 + c_2 + c_3)                      (only where all three layers are held)
            a = T_3 * (1 - exp(-r))                                      T_3: what the three layers let through
            colour += a * (sum of w_i * L_i) / (sum of w_i),   w_i = c_i * 0.25 ^ (3 - i)
alpha = 1 - T_3 + a;   scene colour = colour + scene colour * (1 - alpha)
```

- The three layers are blended exactly, so a pixel under three strands or fewer has no remainder and no approximation.
  A layer behind one that covers the pixel whole is not looked up: nothing of it shows.
- In a frame the culled rasterizer drew, a pixel whose hidden depth hair lowered is opaque from that depth on, and its
  remainder is taken as saturated whatever the sums hold: the hair skipped behind that depth is not in them.
- **The remainder** is the hair beyond the third layer, of which only the summed coverage is known. It is lit as a
  weighted average of the three samples that favours the farther ones, with the weights of the Indiana Jones deck
  (slide "Coverage reconstruction", read from the rendered slide: `w_i = C_i * 0.25^(3 - i)`).
- **Where this differs from the deck:** the deck converts the whole sum to a total coverage with a fitted quadratic
  (`x - 0.5 x saturate(0.5 x)`, chosen because it looks more voluminous than the better fit) and subtracts the front
  three's. Here the sum is converted only for what the three layers do not account for, as thin occluders overlapping at
  random (`exp`), so that the front is exact and the two agree where there is no fourth strand. One strand of coverage 1
  beyond the third layer is under-counted by this (63% where it is 100%).
- Hair is blended premultiplied over `Builtin::Color::HDRColorTarget`, after the opaque frame is lit, and so over the
  sky and over anything in front of which the rasterizer's opaque depth test let it through.

**Depth and motion.** A pixel whose hair alpha is at least `depth_alpha` (0.5) takes hair's, in the forms the passes
after the composite read: `Builtin::Surface::Motion` (current minus previous position in NDC without jitter, as the
resolve writes it) and `Builtin::PrimaryCamera::ProjectedDepthTexture`, both from the pixel's **nearest** layer, as
Unreal's default takes them. Below the threshold the pixel keeps the motion vector and depth of what is behind the
hair. The readers are motion vector dilation, the upscaler and the lens passes. The linear depth map is not written:
everything that read it ran before the composite, and what reads it afterwards is the next frame's history, which would
then cull and reproject against hair that only half covers its pixels. `Builtin::Surface::DeviceDepth` is not written
either.

**The reactive mask.** One motion vector cannot describe a pixel that is part hair and part background when the two
move differently. `Hair.ReactiveMask` says where: `reactive_strength` times the share of the pixel that does not move as
its motion vector says (the background's share where the pixel took hair's vector, hair's share where it did not),
times how far apart the two motions are, reaching 1 at `reactive_pixels`. Still hair over a still background is not
reactive at all. The upscaler gets it through an extension point this step added to the renderer,
[`Extensions/UpscalerReactiveMask.h`](../BasicRenderer/include/BasicRenderer/Extensions/UpscalerReactiveMask.h):
`br::render::SetUpscalerReactiveMask(texture)` names a render-resolution single-channel texture that the upscaling pass
then declares and hands to DLSS Super Resolution as its bias-current-colour hint and to FSR as its reactive mask; null
(the default) takes it away, and DLSS Ray Reconstruction and no upscaling ignore it. The runtime sets it while the
layered path is on with `reactive` true and clears it otherwise.

| `hair.render` field | Default | Meaning |
|---|---|---|
| `path` | `surface` | `surface`: the resolve. `layered`: this section. |
| `depth_alpha` | 0.5 | The hair alpha from which a pixel takes hair's depth and motion vector. |
| `coverage_saturation` | 0 | Above 0: the coverage target stops taking adds at this many pixels' worth. The alpha it then gives is 1 to within `exp(-(saturation - 3))`. 0: never. |
| `reactive` | true | Give the upscaler the reactive mask. |
| `reactive_strength`, `reactive_pixels` | 1, 1 | The mask's scale, and the motion difference in pixels at which it is reached. |
| `ambient` | 1 | Scale of the environment term. |
| `lights` | `list` | `list`: every active light. `grid`: the light grid's forward runs (a recipe with CLod alpha only). |
| `raster` and the rasterizer's other controls | `auto` | Which rasterizer draws the path, and how: [The culled rasterizer](#the-culled-rasterizer). |

**What the rest of the frame sees.** Hair is in none of the surface targets, the linear depth or the opaque visibility
buffer, so everything before the composite works on the scene without hair: virtual shadow page marking, ambient
occlusion (hair gets none and casts none on the scalp), the light grid's depth bounds, deferred shading, stochastic
lighting, screen-space and ray traced reflections (hair is in no reflection, and reflects nothing but the diffuse
environment), and the specular image-based light. After it, bloom and the tonemapper see hair as part of the scene
colour, and the upscaler, motion vector dilation and the lens passes see its depth and motion where it took them.
[Layered path measurements](#layered-path-measurements) has captures and numbers.

**Not there yet:** shadows cast by hair from spot and point lights, and on the head it grows on at the shadow map's
default resolution ([Shadow casting](#shadow-casting)), any
anti-aliasing of a strand wider than a pixel (it has hard edges, as on the surface path), sorting against the
renderer's other transparents, and more than one motion vector a pixel.

### The density volume

On the layered path every groom a view shows gets, every frame, a box of voxels holding how much hair is where
(`hair.volume`). The shade pass marches it from every lit vertex toward every light and toward the environment's
directions and counts the fibres in the way; what that count does to the light is
[Multiple scattering](#multiple-scattering). Nothing of a volume outlives its frame.

**Which grooms, and how fine** (`PlanVolumes` in [`HairRuntime.cpp`](../Plugins/Hair/src/HairRuntime.cpp), on the CPU,
once a frame). An instance gets a volume when a view shows any of its groom: the test the simulation uses
(`OnScreenExtent`, [Following the view](#following-the-view)). Its box is the groom's rest bounds grown on every side
by `margin` (a tenth of their longest side), in the space the roots follow: the entity's, or the attach bone's, so the
grid moves with the head and hair at rest stays in the same voxels. A groom whose roots follow their own joints
(`per_root`) is taken to follow its entity. The voxels are cubes. Their side is `voxel_pixels` (8) on screen at the
groom's distance, but no smaller than gives `max_resolution` (96) voxels along the box's longest side: a groom far away
has few, large voxels, and one that fills the view stops at 96.

**The budget.** The volumes' voxels are consecutive ranges of one buffer, `Hair.VolumeVoxels` (2,097,152 voxels of 4
bytes), handed out in instance order from its start, anew every frame. `voxel_budget` (0: the buffer) is the most all
of them may take. Over it, every volume's voxels are enlarged by one factor, found by bisection, until they fit
(`coarsening` in `hair.volume`'s reply); a volume is never coarser than 2 voxels along its longest side, and if those do
not fit either, the instances smallest on screen get no volume (`dropped_volumes`) and are lit as without one, by every light in full.
An instance whose entity's matrices the CPU does not have that frame gets none either (`unknown_instances`). There is
no sharing of one volume between far grooms: a far groom's own volume is a few dozen voxels.

**What a voxel holds** (`HairVolumeGPU` in
[`HairRuntimeGPUTypes.h`](../Plugins/Hair/include/Hair/HairRuntimeGPUTypes.h)): one `uint`.

- Bits 30..0, the fibre density: the summed length times diameter of the segments in the voxel over the voxel's volume
  (the projected area of fibre per volume, 1/m), in units of 1/4096 per metre. A ray crosses, per metre, that density
  times the sine of its angle to the fibres; the volume keeps no directions, and a march uses the mean of that sine over
  directions, pi / 4 (`HAIR_VOLUME_ISOTROPIC_SINE`).
- Bit 31, the scalp: see below.

**Filling it.** `Hair::Voxelize` ([`hairVolume.hlsl`](../Plugins/Hair/shaders/hairVolume.hlsl)) runs after evaluation:
it zeroes the voxels in use and then runs one thread per row of the strand pool, like the rasterizer. A row that starts
a segment deposits the segment's length times its diameter at one point per voxel of its length (four at most).

- **From the pool, not from what was rasterized.** The pool holds every strand selection kept for the frame, whether
  the rasterizer then finds it in front of other hair or not, at the frame's level of detail and where the simulation
  left it. A groom's interior is in its volume however little of it is seen.
- **The same density at every level of detail.** A diameter is the pool's, which carries the LOD's width scale: the
  strands a cluster draws have the summed width of all its strands (`HairLodCoverageWidthScale`,
  [Evaluation](#evaluation-and-the-strand-pool)), so length times diameter summed over the drawn strands is that of the
  whole groom, and the boundary strand's deposit fades in with its width.
- **Spread over eight voxels.** A deposit is shared by the eight voxels around it by its distance to their centres
  (`splat` `trilinear`), so the density is smooth across voxels and hair that moves through the grid changes it
  gradually. `nearest` gives it all to one voxel, at an eighth of the atomic adds.
- **Whole units.** A share is rounded down or up at random in proportion to its fraction, by a number that is the same
  every frame for the same pool row, so the sum over a voxel's many segments is right and does not flicker.
- Hair outside the box is not in the volume (`volume_outside` counts its segments).

**The scalp.** The volume holds hair only, and what hair grows on is opaque: light from the far side of a head does
not reach the hair on the near side. For the sun the shadow map says so; for the environment's directions and for
lights without a shadow map nothing did. So a strand's first segment marks the voxels under its root as scalp
(`scalp_depth`, 3 voxels, starting 2 voxels along the strand's own direction into the head): a shell under the skin
wherever hair grows, and a march that reads it ends there with nothing arriving. It starts 2 voxels down so that no
voxel a strand vertex can be in is marked. Where no hair grows (a face, a bald patch) there is no shell.

**Marching it** (`HairMarchVolume` in [`hairVolume.hlsli`](../Plugins/Hair/shaders/hairVolume.hlsli)). From the vertex
toward the light, from `bias` (1) voxels along the ray to where the ray leaves the box (or reaches a spot or point
light), in `steps` (8) samples toward a light and `environment_steps` (4) toward an environment direction. Sample `i`
of `n` is at the fraction `((i + offset) / n)^2` of that distance and stands for the stretch between the squares
around it: short steps at the vertex, where the hair that shadows it most is, long ones toward the far side. The
first two samples are interpolated between the eight voxels around them; the others read one voxel. `offset` is the
vertex's own number in [0, 1), the same in every frame and at every level of detail that draws the vertex (`jitter`
`vertex`; `frame` changes it every frame), and each march of a vertex takes a different one.

- **Why the bias.** The deposits are spread over a voxel either side of the hair, so a vertex on the lit face of a
  groom reads hair between itself and the light that is really beside and behind it. Skipping the first voxel of the
  ray takes most of that away, and with it whatever really is within a voxel of the vertex.
- **What a voxel cannot hold.** A layer of hair thinner than a voxel is one density to every vertex in it: the
  outermost fibre and the innermost get the same count. The measurements
  ([Self-shadowing measurements](#self-shadowing-measurements)) say what that costs.

The arithmetic of deposits and marches is [`HairVolumeShared.h`](../Plugins/Hair/include/Hair/HairVolumeShared.h),
one text for the shaders and for `HairCoreTests`, which builds and marches a slab of known density with it.

| `hair.volume` field | Default | Meaning |
|---|---|---|
| `enabled` | true | Off: no volume is built, and hair is lit exactly as before the volume existed. |
| `dual_scattering` | true | Off: the fibres in the way only shadow (the light that met none arrives, nothing else). |
| `voxel_pixels` | 8 | The side of a voxel on screen at the groom's distance. |
| `max_resolution` | 96 | The most voxels along a volume's longest side. |
| `voxel_budget` | 0 | The most voxels over all volumes; 0: the buffer's 2,097,152. |
| `steps`, `environment_steps` | 8, 4 | Samples of a march toward a light, and toward an environment direction. |
| `bias` | 1 | Voxels a march skips at its start. |
| `density_factor` | 0.7 | Zinke et al.'s `d_f` and `d_b` ([Multiple scattering](#multiple-scattering)). |
| `margin` | 0.1 | The box's growth beyond the groom's rest bounds, as a share of their longest side. |
| `scalp_depth` | 3 | Voxels of scalp shell under every root; 0: none. |
| `splat` | `trilinear` | How a deposit is shared between voxels. |
| `jitter` | `vertex` | Whether a march's offset is the vertex's own always, or new every frame. |

The reply also has the last frame's `volumes`, `voxels`, `voxel_bytes`, `capacity_voxels`, `budget_voxels`,
`high_water_voxels`, `coarsening`, `largest_resolution`, `smallest_voxel`, `largest_voxel` (metres), `dropped_volumes`
and `unknown_instances`; `hair.stats` has them under `volume`, and each instance's `volume_resolution` and
`volume_voxel_size`.

**Not built:** directions in the volume (a mean tangent or an orientation moment, for an extinction that depends on
the angle between the ray and the fibres); a lookup of the volume from opaque surfaces (hair's shadow on the head);
the volume as input to the simulation (hair against hair): `Hair::Voxelize` runs after `Hair::Simulate`, so a solver
would read the previous frame's volume or the pass would have to move.

### Shadow casting

On the layered path hair is drawn into the sun's [virtual shadow map](lighting.md) (`hair.shadows`, on by default), so
it shadows the ground, the head it grows on and everything else that takes the sun's shadow through the deferred path.
`HairExtension` is a caster provider of the shadow map
([`Extensions/VirtualShadowCasterProvider.h`](../BasicRenderer/include/BasicRenderer/Extensions/VirtualShadowCasterProvider.h),
as SARP's grass is): a graph that has a shadow map gathers three passes from it, which run once the shadow map has
decided which pages take depth this frame and before anything looks a shadow up. Everything is in
[`hairShadow.hlsl`](../Plugins/Hair/shaders/hairShadow.hlsl). No core file was changed for it. On the surface path hair
casts no shadow.

**What the provider reaches.** The sun's clipmaps only: 22 orthographic views around the camera, each twice as coarse
as the one before, in pages of 128 texels that exist only where a pixel of the main view asked for one. A page holds
one depth a texel. Spot and point lights' faces are not offered to a provider (below).

**Which hair** (`Hair::ShadowSelect`, `HairShadowSelectCS`). One dispatch per active instance, one thread per cluster,
like the main view's select pass, and independent of it: whether the main view shows a cluster plays no part. A cluster
is kept when its bounding sphere, seen from the sun, lies over a page that some clipmap draws this frame (the shadow
map's active-block lists, as grass culls). That is what "its shadow can reach the view" comes to: the shadow map only has
pages under receivers the main view shows, so a groom behind the camera whose shadow falls in front of it is kept, and a
groom in view whose shadow falls on nothing in view is kept only for the pages of its own head. Pages are coarse (128
texels: metres across near the camera), so "over a drawn page" is generous.

- **Detail from the shadow texel.** The main view's rule with the shadow texel in the pixel's place:
  `l = clamp((spacingTexels / (errorPixels * detailScale)) ^ detailExponent, minDetail, 1)`, the texel being the finest
  one among the clipmaps the cluster was kept for. `detail_scale` (2) counts a shadow texel as that many: the shadow
  view draws the strands the main view would at twice the distance. Width compensation is the main view's
  (`HairLodCoverageWidthScale`), so a cluster drawn with fewer strands covers the same share of texels.
- **Vertex level from the texel alone.** `f = log2(lengthTexels / segmentPixels)`, without `detail_scale`: a strand
  that bends, drawn with fewer vertices, runs along its chords inside the shape it has, and its shadow is smaller
  ([Cast shadow measurements](#cast-shadow-measurements): a fifth less on the floor at half the vertices). Fewer strands
  cost nothing of the kind.
- **One level for every clipmap** a cluster is drawn into, the finest one's. A coarser clipmap gets more strands than it
  needs; their widths still sum to the cluster's.

**A list and a pool of its own.** The kept clusters go to `Hair.ShadowClusters` (rows of `HairVisibleCluster`, with the
clipmaps each is drawn into in `Hair.ShadowClusterMasks`) and take ranges of `Hair.ShadowPoolVertices`, a second pool a
quarter the size of the main view's (1,048,576 rows; 38 MB with its segment ids and the list). The main view's pool is
not reused: its strands are chosen for the screen (more of them, at a finer vertex level, and none for a cluster outside
the frustum), and reading a prefix of them would have tied the two selections together. What the second pool costs is
its memory and a second evaluation of the strands the shadow view keeps: 3,553 of a 50,000-strand groom near the camera.
A cluster that does not fit either is dropped for the frame and counted (`shadow_overflow_clusters`).

**Evaluation** (`Hair::ShadowEvaluate`). The evaluate pass's own shader, `HairEvaluateCS`, run over the shadow list
into the shadow pool (`HAIR_EVALUATE_SHADOW`): the strands are where the main view's are, simulated when their instance
is, from the same guide rows of the same frame. An instance no view shows is not simulated
([Following the view](#following-the-view)) and the shadow view does not change that: **a groom out of view casts the
shadow of its rigid pose**, whether or not it keeps a simulated shape. When the camera turns to it, its simulation
starts again (from the kept shape, if it has one) and the shadow takes the simulated shape in that frame; with the
default pull toward the rest pose the two differ by the hair's sag, millimetres to a centimetre or two. Such strands are
counted (`shadow_unseen_strands`), and the main view's check on them (`unseen_strands_drawn`) stays its own.

**The rasterizer** (`Hair::ShadowRaster`, `HairShadowRasterCS`). One thread per row of the shadow pool; a row that
starts a segment draws it into every clipmap its cluster was kept for. Both ends are projected with the clipmap's view,
and the segment is walked as in the main view: a strip at least one texel wide, the strand's segments meeting end to
end. A segment whose strip touches no page that takes depth this frame stops there. Depth is the linear depth along the
light, written with the caster helper's encoding and atomic minimum (`VirtualShadowCasterWriteDepthAtVirtualTexel`),
which also marks the page as holding content.

**Coverage.** A page holds one depth a texel and hair is not opaque to light, so a texel of the strip is written with
the probability of the strand's coverage of it: its true width (the pool's, with the level of detail's scale) over the
strip's. Strands over a texel are independent, so the share of texels left open under a layer of hair is the share of
light it lets through, and the shadow lookup's rays and the upscaler average that into a partial shadow.

- `temporal` (the default): the random number is of the texel, the strand, the clipmap and the frame. Where hair is
  redrawn every frame the pattern is new every frame, and what the receiver shows is the upscaler's average: smooth in
  a still view (measured below).
- `fixed`: of the texel, the strand and the clipmap. Nothing crawls, and a sparse layer is a field of texel-sized
  blocks, each several pixels across: shadow texels are larger than pixels (below).
- `opaque`: every texel of the strip is written. A strand then shadows as if a texel wide, however thin it is.

**Layers, caching and invalidation.** Hair is a deformable caster (`VirtualShadowCasterMobility::SkinnedOrDeformable`).
The shadow map keeps two layers. In the clipmaps it classes as dynamic (those within the largest radius any caster
asks for; 12 of the 22 in the demo) a deformable caster writes the dynamic layer, which every frame starts as a copy of
the cached depth of the rigid casters and is drawn again: there hair's shadow is this frame's, by construction, and
`temporal` has a new pattern each frame. In the other clipmaps hair writes the cached pages themselves, when the shadow
map draws them; a cached page holds the pattern of the frame it was drawn in, whichever the mode, and a stale shadow
until it is drawn again.

- `HairExtension::GetRequestedDynamicShadowRadius` asks for `dynamic_radius` (16 m) while hair casts shadows. The demo's
  own radius (procedural wind's reach) is larger, so there the request changes nothing.
- `HairRuntime` (`PlanShadows`, once a frame on the CPU) enqueues bounds on the shadow map's invalidation queue for a
  groom whose matrix differs from the last frame's, that is simulated, that starts or stops casting (attached, cleared,
  the feature or the path switched), and for every groom when a control that changes what is drawn changes: its bounding
  sphere where it was and where it is. A groom that stands still enqueues nothing. The queue only applies a deformable
  caster's bounds to the clipmaps that are not dynamic, so near the camera they cost nothing. A simulated groom counts
  as moving in every frame, whether its hair moves or not: the CPU does not know.

**Hair's own shading: no double shadow.** The [density volume](#the-density-volume) already shadows hair with hair, and
the shade pass multiplies that with the shadow map's answer. With hair in the map a vertex would be shadowed by its own
groom twice, so a vertex that has a volume asks the map two narrower questions (`hairShade.hlsl`):

- *What is in the way outside my groom's box?* The same lookup as before (`EvaluateLightOcclusion`, soft), started at
  the point where the ray to the sun leaves the volume's box. A clipmap is orthographic, so that moves the receiver
  along the light and changes nothing else: every occluder outside the box shadows as it did, another groom's hair
  included, and nothing inside the box is seen.
- *What opaque thing is in the way inside the box?* The head, above all. The renderer's single-texel lookup
  (`CLodVirtualShadowLookupDirectionalOcclusion`) is given the shadow map's **cached pages** in place of the frame's:
  in a dynamic clipmap those hold the rigid casters and no hair. An occluder there, nearer the sun than the vertex by
  more than `receiver_bias` plus two texels and no farther than the box's edge, shadows the vertex fully. The cached
  pages have no name a pass can declare; the extension hands the shade pass the texture the provider interface gave it.

What this leaves: the second answer is one texel's, hard where the first is soft; it does not know casters that are
themselves drawn into the dynamic layer, so **a skinned head shadows its own hair only through the volume's scalp
shell**, which a march can step over; in a clipmap that is not dynamic the cached pages hold hair too and the second
question is not asked. A vertex without a volume (the volume off, or out of budget) is looked up as before, and is then
shadowed by the hair in the map, its own groom's included. A third way was built first and removed: leaving one texel in
sixteen free of hair for hair receivers to read. At the shadow map's resolution those texels are plain holes in the
shadow on the ground.

**What the shadow map's resolution allows.** In the demo's configuration a receiver near the camera reads the fifth
clipmap or a coarser one, whose texel is about 2 cm, a dozen screen pixels at 2.5 m; and a receiver's lookup starts
two texels off its surface. So a groom's shadow on the ground is its silhouette resolved to 2 cm, and **hair within
about 4 cm of the head casts nothing on it**: the scalp under hair is as lit as without this. With the shadow map's
level-of-detail bias lowered until a texel is under 2 mm (`clodDirectionalVirtualShadowAutoLodBias` off,
`clodDirectionalVirtualShadowLodBias` 2), the shadow appears on the head; the measurements have both.

| `hair.shadows` field | Default | Meaning |
|---|---|---|
| `enabled` | true | Off: hair is in no shadow map, the three passes record nothing, and hair is lit exactly as before. |
| `detail_scale` | 2 | A shadow texel counts as this many when the shadow view picks a cluster's strand count. |
| `force_detail` | 0 | Above 0: every cluster takes this `l` in the shadow view (its vertex level stays the texel's). For testing. |
| `coverage` | `temporal` | `temporal`, `fixed` or `opaque`: above. |
| `receiver_bias` | 0.005 | Metres, on top of two texels, by which an opaque occluder inside a groom's box must be nearer the sun than a hair vertex to shadow it. 1 turns that read off in effect. |
| `dynamic_radius` | 16 | The distance from the camera within which hair asks the shadow map to redraw deformable casters every frame. |

The reply also has the last frame's `active` (hair was drawn into the shadow map), `instances`, `moved_instances`,
`invalidations` (bounds enqueued), `total_invalidations`, `dropped_invalidations` (the queue was full), and the shadow
map's own `sun_clipmaps` and `dynamic_clipmaps`. The GPU's counts are in `gpu_frame` ([Checking it](#checking-it)).

**Spot and point lights.** Hair casts no shadow from them, and the provider interface cannot give it one: it hands a
provider the sun's clipmaps and a depth write for them. A provider that drew into local faces would need, from the
core: the faces themselves in the build context (how many are live, each face's slices, its light, its near and far
plane, whether it is a cube face, whether it is dynamic, and its perspective view, which the compact shadow camera
buffer a provider gets today does not hold); a depth write for a face that maps the face's coordinates into each mip's
rectangle on its canvas and writes **every mip the caster covers**, which is the rule every raster path of the faces
keeps ([lighting.md](lighting.md#pages)) and what the software rasterizer does there (it divides by w, interpolates
1/depth and walks the mips); active-block lists that cover the faces' slices; and invalidation bounds that reach faces
(the queue's mask names the sun's clipmaps). The density volume could stand in for those lights on opaque receivers
instead: a full-screen pass that marches each groom's volume from the opaque pixel toward each local light in range and
keeps a transmittance per pixel and light. The volume has what that needs; the deferred pass does not: its light loop
takes occlusion known beforehand for the sun alone (`DirectLightingOptions::sunOcclusion`), so the core would have to
take a per-light occlusion term from an extension. Neither was built.

**Not built:** a level of detail per clipmap; shadows of simulated hair for grooms out of view; the shadow of hair on
the surface path; transmitted colour (a shadow is grey, whatever the hair's).

### The hair shading model

A fibre's response to light on the layered path is the real-time form of Marschner et al.'s model: three lobes, **R**
(reflected off the cuticle: white, the primary highlight), **TT** (through the fibre: coloured, forward, what makes hair
glow against the light) and **TRT** (through, reflected inside and out again: more strongly coloured, the secondary
highlight), each the product of a longitudinal function M of the two inclinations to the fibre, a distribution D around
the fibre and an attenuation A (Fresnel and absorption). The surface path does not use it.

**One text for the shader and the CPU.** The scattering function is
[`HairBsdfShared.h`](../Plugins/Hair/include/Hair/HairBsdfShared.h), written like `HairLodShared.h` to compile as HLSL and
as C++: [`hairBsdf.hlsli`](../Plugins/Hair/shaders/hairBsdf.hlsli) includes it for the shade pass and adds a strand's
material and the entry point, and `HairCoreTests` compiles the same file and checks it
([`HairBsdfTests.cpp`](../Plugins/Hair/tests/HairBsdfTests.cpp)). So the shader and the reference cannot differ, and there
is no GPU self-check for it. `hairBsdf.hlsli` also declares `HairSampleBsdf` and `HairPdfBsdf` for a path tracer; they
have no bodies.

**Conventions.** `tangent` runs from root to tip; `view` and `light` point away from the shading point; the inclination
of a direction is its angle above the plane normal to the fibre, toward the tip (`sin(theta) = dot(tangent, direction)`);
`phi` is the angle between the two directions around the fibre. `HairBsdfEvaluate` returns the radiance toward the
viewer per unit of irradiance from the light on a plane facing the light: the sum of M A D over the lobes, which is
pbrt's `f` times `|cos(theta_i)|`. A caller multiplies by the light's incident radiance and no cosine. The model is
far-field (integrated across the fibre's width): one colour across a strand.

**Where each part comes from.** "Karis" is *Physically Based Hair Shading in Unreal* (SIGGRAPH 2016 course), "Frostbite"
*Strand-based Hair Rendering in Frostbite* (SIGGRAPH 2019), "pbrt" pbrt-v4's `HairBxDF` (Chiang et al. 2016's model);
slide numbers are the PDFs' pages. "Ours" is neither's.

| Part | Form | Source |
|---|---|---|
| M, every lobe | A Gaussian in `sin(theta_i) + sin(theta_o)` about the lobe's shift, normalized over `sin(theta_i)` | Karis, slide 18 |
| ... its width | Standard deviation `0.726 b + 0.812 b^2 + 3.7 b^20` for R (`b` = `beta_m`), half of it for TT, twice for TRT | pbrt (`v`, `v / 4`, `4 v` as variances); Karis slide 44 has the same ratios |
| ... its shift | `-sin(2 alpha)` for R, `sin(alpha)` for TT, `sin(4 alpha)` for TRT | pbrt's multiples of the tilt; Karis slide 44's multiples and signs (`-2 Shift`, `Shift`, `4 Shift`) |
| ... scaled for the view | Each lobe divided by the share of its Gaussian that lies on real directions (`sin(theta_i)` in [-1, 1]) for the view, at most ten times | Ours. Without it a view along the fibre loses the part of the lobe past grazing: R kept a third of pbrt's energy at 70 degrees |
| D, R | `cos(phi / 2) / 4` | Karis, slide 20 |
| A, R | Schlick's Fresnel at half the angle between the directions, `F0 = ((1 - eta) / (1 + eta))^2` | Karis, slide 20 |
| D, TT | A logistic about `phi = pi`, normalized over the circle (pbrt's `TrimmedLogistic`), of scale `sqrt(0.35^2 + s^2)` with `s` Chiang's `sqrt(pi / 8) (0.265 b + 1.194 b^2 + 5.372 b^22)` (`b` = `beta_n`) | Karis slide 29 for 0.35, the smooth fibre; pbrt for `s`; combining them is ours (Frostbite uses a fitted table that is not published) |
| A, TT | `(1 - f)^2 T`, with `T = exp(-sigma_a 2 / cos(theta_t))`, the path through the middle of the fibre, and `f` Schlick's Fresnel averaged over the fibre's width in closed form | Karis slide 23 for the form; Frostbite slide 17 for the path at `h = 0`; pbrt for `T`; the averaged Fresnel is ours (at `h = 0` the lobe returns up to 10% more than the fibre receives) |
| D, TRT | `0.75 exp(kappa (cos(phi) - 1))` normalized as a von Mises lobe, `kappa = 17 clamp(1.5 (1 - beta_n), 0.15, 1)` | Karis slide 32 (`exp(17 cos(phi) - 16.78)`, three quarters of a logistic of scale 0.15); Frostbite slide 21 for the widening with `beta_n`; keeping its integral at three quarters is ours (Frostbite's form goes to zero as `beta_n` nears 1) |
| A, TRT | `(1 - f)^2 f T^2` at `h = sqrt(3) / 2`, with `T = exp(-sigma_a 2 cos(gamma_t) / cos(theta_t))`, `sin(gamma_t) = h / eta'`, `eta' = sqrt(eta^2 - sin^2(theta_d)) / cos(theta_d)` | Karis slides 23, 26 and 32; Frostbite slide 21; pbrt for `T` |

`theta_d` is half the difference of the two inclinations and `theta_t` its refraction into the fibre. Karis's own
absorption terms (his base colour raised to a power, slides 28 and 32) and his fitted offset for TT (slide 25) are not
used: absorption is the physical one, so that the material is Chiang's.

**Checked against the sources.** The constants this step was handed as recalled, against Karis's slides read as
rendered pages:

| Constant | Found | Used |
|---|---|---|
| Roughness per lobe: `Roughness^2`, half, twice | Slide 44 | The ratios, on Chiang's mapping of `beta_m` |
| Shift per lobe: `-2 Shift`, `Shift`, `4 Shift` | Slide 44 | Yes, with `Shift = sin(alpha)` |
| `Shift` = 0.035 | Not on any slide. It is `sin(2 degrees)` (0.0349), and 2 degrees is the tilt pbrt's text calls typical | As the default tilt, 2 degrees |
| `F0` = 0.046 | The number is not on a slide; the formula is (slide 20) and gives 0.0465 at `eta` 1.55 | The formula |
| `eta' ~ 1.19 / cos(theta_d) + 0.36 cos(theta_d)` | Slide 26, for `eta` 1.55, "error < 0.68%". Checked: 0.675% at most up to 85 degrees | The exact form, since `eta` is a parameter |
| `h_TT ~ (1 + a (0.6 - 0.8 cos(phi))) cos(phi / 2)` | Slide 25 | No (Frostbite's `h = 0`) |
| `D_TT ~ exp(-3.65 cos(phi) - 3.98)` | Slide 29, a logistic of scale 0.35 about `pi`. Checked: within 0.017 of it (peak 0.71) | The logistic itself, widened by `beta_n` |
| `D_TRT ~ exp(17 cos(phi) - 16.78)` | Slide 32, three quarters of a logistic of scale 0.15. Checked: integral 0.763; ours is within 0.022 of it (peak 1.25) at `beta_n` 0 | Yes, as the concentration 17 and the integral 0.75 |
| `T_TRT = C^(0.8 / cos(theta_d))`, `T_TT = C^(sqrt(1 - h^2 a^2) / (2 cos(theta_d)))` | Slides 32 and 28 | No |
| Environment: the lobes with `R` scaled by `saturate(dot(light, view) + 1)`, TT removed | Slide 48 | Yes ([The environment](#the-environment)) |

Not read: Unreal's shader source (it is not public; its per-lobe scale factors are therefore not used), and Marschner
et al. 2003 (the conventions are taken from Karis's and pbrt's). pbrt's formulas are from its source
(`bxdfs.h`, `bxdfs.cpp`, `util/math.h`, `util/scattering.h`); of its book chapter the first half was read.

#### Material parameters

The parameters are Chiang's, one for one what pbrt's `HairBxDF` takes, so a path tracer can use the same material.
They are per instance (`HairInstanceGPU`), set by `hair.attach` and `hair.material`.

| Field | Default | `HairBxDF` | Meaning |
|---|---|---|---|
| `sigma_a` (`[r, g, b]`) | brown, `[0.838, 1.394, 2.74]` | `sigma_a` | Absorption coefficient of the fibre's interior per colour channel, per fibre diameter. |
| `beta_m` | 0.3 | `beta_m` | Longitudinal roughness, 0 to 1 (0.05 at least in the shader: hair is lit at strand vertices). |
| `beta_n` | 0.3 | `beta_n` | Azimuthal roughness, 0 to 1. |
| `alpha_degrees` | 2 | `alpha` | The cuticle scales' tilt. |
| `eta` | 1.55 | `eta` | Index of refraction. |

pbrt's sixth argument, `h`, the offset across the fibre, has no counterpart: this model is integrated over it. The
tangent here runs from root to tip and R's cone of directions is turned toward the root (on hair draped over a head the
white highlight then sits toward the tips from the coloured one, as in the captures); a path tracer must give its
`HairBxDF` the curve direction that turns R the same way.

`sigma_a` can be given directly, or as one of (the last one given wins):

- `preset`: `black`, `brown`, `blond`, `red`, `grey` or `white`, an amount of melanin and its redness: 8 and 0, 2 and 0,
  0.15 and 0, 0.6 and 0.9, 0.03 and 0, 0 and 0. Black and brown are the absorptions pbrt's text shows for black and brown
  hair (figure 9.47), blond its 0.143 rounded; red, grey and white were chosen by eye.
- `melanin` and `redness`: `sigma_a = eumelanin (0.419, 0.697, 1.37) + pheomelanin (0.187, 0.4, 1.05)`, Chiang's
  coefficients (pbrt's `SigmaAFromConcentration`), with `eumelanin = melanin (1 - redness)` and
  `pheomelanin = melanin redness`. The split by `redness` is ours; the two concentrations are pbrt's.
- `hair_color` (`[r, g, b]`): the colour a head of such hair shows after multiple scattering, by Chiang's fit (pbrt's
  `SigmaAFromReflectance`): `sigma_a = (ln(c) / (5.969 - 0.215 b + 2.532 b^2 - 10.73 b^3 + 5.574 b^4 + 0.245 b^5))^2`
  with `b` = `beta_n`. Without multiple scattering, which this step does not have, hair shaded with it is darker than
  the colour.

`melanin_variation` (0.15) and `roughness_variation` (0.1) make strands differ: a strand's absorption is `sigma_a`
times `1 + melanin_variation r` and its `beta_m` is `beta_m` times `1 + roughness_variation r'`, with `r` and `r'` in
[-1, 1) from a hash of the strand's cluster and its place in it, the same in every frame and at every level of detail.

#### Multiple scattering

Light reaches a fibre through other fibres, and leaves a groom after bouncing between them: that is what makes light
hair light. [`HairScatterShared.h`](../Plugins/Hair/include/Hair/HairScatterShared.h), one text for the shader and the
tests like the scattering function, is the dual scattering approximation of Zinke, Yuksel, Weber and Keyser (*Dual
Scattering Approximation for Fast Multiple Scattering in Hair*, SIGGRAPH 2008; "Zinke" below). `HairEvaluateBsdf`
calls it with the fibre count the vertex's march found.

- **Global.** Of a light's radiance, the share `exp(-n)` reaches the fibre having met none of the `n` fibres expected
  in the way (*direct*), and lights it through its own three lobes. The share `T_f - exp(-n)`, with
  `T_f = exp(-n (1 - a_f))`, arrives scattered forward by every fibre it met, coloured by them (`a_f` is the fibre's
  average forward attenuation, per colour channel), spread around the fibre over the half circle facing the light and
  along the fibre by a variance `sigma_f^2` that grows with the fibres met. It lights the fibre through the same lobes,
  each longitudinal function widened by that variance and each azimuthal distribution averaged over that half circle
  (Zinke's `N^G`), times the density factor `d_f`.
- **Local.** The fibres around the shading point scatter light back toward the viewer. That is one more lobe of the
  response (Zinke's `f_back`), of attenuation `A_b`, shift `Delta_b` and variance `sigma_b^2` computed from the fibre's
  average forward and backward attenuations, shifts and spreads (Zinke's equations 14, 16 and 17), broad around the
  fibre, times `d_b`. It is lit by the direct and the forward scattered light both.
- **The scatter table.** `a_f`, `a_b`, the shifts and the variances depend on the material and on the light's
  inclination to the fibre. `HairScatterMakeRow` computes them on the CPU by summing the scattering function itself
  over the outgoing directions of the half away from the light and of the half toward it (Zinke's equations 6 and 12);
  16 rows per instance (`Hair.ScatterTables`), for inclinations of 0 to 85 degrees, made when the instance's material
  changes (2,000 to 9,000 evaluations a row, tables cached by material) and interpolated by the shader. The table is of
  the instance's material: a strand's own offsets of absorption and roughness are not in it.

Where it departs from the paper:

| | The paper | Here | Why |
|---|---|---|---|
| Fibres in the way | An integer count; lit either directly (none) or by forward scattered light | The expected count `n`, a real number, with the fibres met Poisson distributed about it: direct share `exp(-n)`, `T_f = exp(-n (1 - a_f))`, and `n a_f / (1 - exp(-n a_f))` scattering events on average for the scattered share | The count comes from a density, and the paper's two cases are the limits |
| Units | Gaussians in the half angle, Marschner's normalization (`2 / pi`, `cos^2`) | Gaussians in `sin(theta_i) + sin(theta_o)`, every lobe keeping its integral: the backscattering lobe integrates to `d_b A_b`; shifts and variances measured in that variable from the lobes | The scattering function's own units ([Conventions](#the-hair-shading-model)) |
| The `pi` on `f_back` under scattered light (Figure 5) | There | Not carried over | It belongs to the normalization of the paper's `N^G` table |
| `N^G` | A precomputed table; equation 25 as printed does not say over which half circle | Each distribution averaged over the half circle centred on the light: closed forms for TT and TRT, four samples for R with its Fresnel term | No table to store or filter |
| Variance of a half | The average of the lobes' variances | The variance of the light the half receives, which also holds the spread of the lobes' means and what the end of the range cuts off | It is what the brute-force sum gives |
| Backscattering lobe around the fibre | Constant over the half circle facing the light | `(1 + cos(phi)) / (2 pi)` | The same without an edge |
| A wide backscattering lobe | | Scaled back to its integral where part of its Gaussian lies past the fibre's axis, as the fibre's own lobes are | Otherwise light hair loses a fifth of it |
| Density factors | `d_f` = `d_b` = 0.7, "between 0.6 and 0.8" | The same, `density_factor` | |
| Fibres along the path | The inclination at each fibre met | The light's inclination at the shading point for all of them | The volume keeps no directions |

Not from the paper at all: the scalp shell, the bias, and the isotropic sine of [the density volume](#the-density-volume).

#### The environment

`HairBsdfEnvironmentSample` gives four directions and a weight for each; the shade pass sums weight times the
environment's radiance along the direction. The radiance is the renderer's second-order spherical harmonics of the
environment, which are kept convolved with a cosine lobe: the irradiance of a surface facing the direction over pi, a
wide blur of the environment (the prefiltered environment map is 8 bits and clips the sky, and is not used).

Because that radiance varies slowly, the longitudinal functions integrate out, and each lobe is left on the cone of
directions the fibre mirrors the view into: R as `cos(phi / 2) / 4` times its Fresnel term around that cone, by one
direction for each quarter of the circle (at the quarter's centre of `cos(phi / 2)`, weighted by the quarter's
integral), and TRT's three quarters of its attenuation on the two directions nearer the viewer.

**With a density volume** each of the four directions is marched like a light (`environment_steps` samples) and takes
the weight `HairBsdfEnvironmentWeightDual` gives it for the fibres that way: the lobes' weights above, times the light
that arrives (direct and forward scattered, as for a light; nothing is widened, the environment being smooth already),
plus the backscattering lobe's share of that quarter of the circle. Karis's two stand-ins for occlusion (slide 48) are
gone there: R is whole, and TT is in, half of its attenuation on each of the two directions on the far side of the
fibre. What they stood for is now the fibre count that way and the [scalp shell](#the-density-volume): behind a fibre
on a head is the head.

**Without one** (`hair.volume {enabled: false}`, an instance over the budget) nothing occludes the environment, and
the two stand-ins are still what the weights are: TT is left out (it is the environment straight behind the fibre,
which on a head is the head), and R is scaled by `saturate(dot(light, view) + 1)`, which fades the light from behind
the fibre.

Four directions were kept: they are what the lobes' quadrature around the fibre needs (two for R and TRT on the
viewer's side, two for R and TT on the far side), and their marches are half the length of a light's.

#### What the tests establish

[`HairScatterTests.cpp`](../Plugins/Hair/tests/HairScatterTests.cpp), on the texts the shaders compile
(`HairScatterShared.h`, `HairVolumeShared.h`; the numbers are the tests' own output):

- **The scatter table against the integral.** The table's rows, read as the shader reads them at 0, 30 and 60 degrees,
  against the same sum done finely in double precision (1,200 by 96 directions), for white, blond, brown and black
  hair and for smoother and rougher blond and brown: attenuations within 0.74% (0.49% up to 30 degrees), spreads
  within 0.47%, shifts within 0.002. Across the fibre the green channel's `a_f` is 0.873 for white hair, 0.714 for
  blond, 0.084 for brown and 0.033 for black, and `a_b` 0.109, 0.089, 0.035 and 0.033; the backscattering lobe's `A_b`
  is 0.422, 0.096 and under 0.001 for brown and black. (A first table, each lobe integrated around the fibre on its own
  cone with the lobe's own shift and width, was within 1% at 0 degrees and 16% to 53% off at 60, where the lobes are
  cut off by the fibre's axis; the table is the brute-force sum for that reason.)
- **Dual scattering:** never negative or not finite over 60,000 random materials, directions, fibre counts and part
  masks; with no fibre in the way the direct part is the single fibre's response bit for bit; the parts add up; more
  fibres in the way never means more light; the backscattering lobe's energy is `d_b A_b` to 3%. Energy toward a view
  across the fibre, summed over light directions, green: white hair 0.98 from its own lobes plus 0.28 backscattered
  in the open, 0.91 in all behind one fibre, 0.51 behind four, 0.09 behind sixteen; blond 0.87, 0.55, 0.19, 0.005;
  brown 0.12, 0.05, 0.003; black 0.066, 0.025, 0.001. Behind four fibres black hair has 2% of its light in the open and
  blond 22%.
- **The density volume, a slab of known density** (4,000 parallel fibres of 80 micrometres in a 2 cm slab, 5 mm
  voxels), built and marched on the CPU with the shaders' arithmetic: the voxels hold 99.2% of length times diameter
  over a voxel's volume (the rest is rounding and the box's ends); a march across the slab counts 1.53, 1.60, 1.59 and
  1.58 fibres with 4, 8, 16 and 64 steps where the density says 1.571, at 24 degrees 1.74 where it says 1.72, and
  **1.57 for the same slab drawn with a fifth of the strands, each five times as wide**. Between rays and offsets the
  count varies by 0.57 (one standard deviation) at 8 steps and 0.30 at 16 for this slab, which the march meets far from
  its start, where its steps are as long as the slab is thick. From the slab's lit face toward the light, where there
  is no hair, a march reads 0.087 fibres without bias, 0.022 at half a voxel and 0.007 at one; from the middle of the
  slab, where 0.785 are in the way, 0.79, 0.60 and 0.39: the bias takes away what is within a voxel.

`HairBsdfTests.cpp`, on the shader's own text (the numbers are the tests' own output):

- **Never negative, never not finite:** 200,000 random materials, tangents and direction pairs, each lobe mask.
- **White furnace** (no absorption, integrated over every incident direction): R + TT + TRT is at most 1.002 and at
  least 0.757 over `beta_m` and `beta_n` in {0.1, 0.3, 0.6, 0.9} and view inclinations of 0 to 85 degrees; the test
  allows 1.01. At the defaults it is 0.982 looking across the fibre, 0.936 at 60 degrees and 0.757 at 85. The shortfall
  is the orders after TRT, which the model does not have (pbrt gives them 0.6% at 0 degrees and 5% at 70), and the
  lobes' approximations at grazing views.
- **Reciprocity.** Before the lobes are scaled for the view the response is exactly the same with the two directions
  swapped (so the BSDF itself, the response over `cos(theta_i)`, differs by the ratio of the two cosines, as pbrt's
  does). The scaling for the view breaks that: of random pairs of directions with a response above 0.001, 57% differ by
  more than 5% when swapped, and the worst by the scaling's limit of ten times. The pairs are uniform in
  `sin(theta)`, so most have one direction near the fibre's axis. At the default roughness the scale for a view
  across the fibre, and at 30, 45, 60 and 75 degrees from that, is 1.00, 1.08, 1.29, 1.70 and 2.22 for R, 1.00, 1.00,
  1.01, 1.14 and 1.47 for TT, and 1.10, 1.17, 1.30, 1.47 and 1.62 for TRT.
- **Absorption is monotonic in melanin:** in 20,000 random configurations no channel of the response rises with more
  melanin, and the albedo falls: at the defaults and 30 degrees, (0.983, 0.983, 0.983) with none, (0.865, 0.796, 0.653)
  for blond, (0.222, 0.120, 0.077) for brown, (0.075, 0.074, 0.074) for black, which is R alone.
- **The mappings** are pbrt's expressions, and the black and brown presets its figure's absorptions.
- **Against pbrt.** `HairBxDF::f` was transcribed into the test (with what it calls), in double precision, and averaged
  over the offset across the fibre. Each lobe's energy, ours / pbrt's, green channel, defaults:

  | Hair | View inclination | R | TT | TRT | pbrt's later orders |
  |---|---|---|---|---|---|
  | white | 0 | 0.066 / 0.069 | 0.864 / 0.866 | 0.052 / 0.056 | 0.006 |
  | white | 40 | 0.085 / 0.095 | 0.829 / 0.822 | 0.067 / 0.069 | 0.011 |
  | white | 70 | 0.172 / 0.271 | 0.619 / 0.546 | 0.090 / 0.131 | 0.053 |
  | blond | 0 | 0.066 / 0.069 | 0.701 / 0.713 | 0.037 / 0.039 | 0.004 |
  | blond | 40 | 0.085 / 0.095 | 0.659 / 0.661 | 0.045 / 0.045 | 0.006 |
  | blond | 70 | 0.172 / 0.271 | 0.479 / 0.421 | 0.057 / 0.078 | 0.022 |
  | brown | 0 | 0.066 / 0.069 | 0.053 / 0.066 | 0.000 / 0.000 | 0.000 |
  | brown | 40 | 0.085 / 0.095 | 0.039 / 0.045 | 0.000 / 0.000 | 0.000 |
  | brown | 70 | 0.172 / 0.271 | 0.020 / 0.017 | 0.000 / 0.000 | 0.000 |

  Within 5% of pbrt lobe by lobe up to 40 degrees but for brown's TT (20% under at 0: the path through the middle is
  the longest) and R at 40 (11% under). At 70 degrees R is 37% under (Schlick's Fresnel against the exact one, and
  what the Gaussian still loses), TT 13% over and TRT 30% under. Only energies are compared, not the lobes' shapes.
- **The environment's four directions** against the integral they stand for, for environments that vary as
  second-order harmonics do: 7.8% off on average over 24 random cases, 31% at worst, 22% at worst under a uniform sky
  (views near the fibre's axis, where the Fresnel term changes fastest around the cone).

### Probing the targets

`hair.probe` runs `Hair::Probe` for one frame, after the resolve. For one pixel in four each way that holds hair it
copies what the frame's targets hold there into `Hair.Probe`: the key's depth, the linear depth, the projected depth,
the surface device depth, the motion vector, the length of the stored normal and the roughness, behind a header with
the frame's view and unjittered projection matrices and the previous frame's. The runtime reads the buffer back after
the frame and writes it to the file as it is; `HairRuntimeGPUTypes.h` gives the layout (`HAIR_PROBE_*`), and
`hair.stats` reports `probe.state` and, as `probe.width`, the rows written. A script that knows how the scene moved can
then check the motion vectors and the depths ([Checking it](#checking-it)).

On the layered path the probe is `Hair::CompositeProbe`, after the composite, at the pixels that hold a nearest layer.
The same row then ends with the composited hair alpha and whether the pixel took hair's depth and motion vector (1 or
0), in place of the normal's length and the roughness; the linear depth and surface device depth it copies are those of
what is behind the hair.

### Dumping buffers

`hair.dump` writes one of the plugin's buffers as the next frame leaves it to a binary file: the frame number (8
bytes), then the buffer's rows, or its first `rows`. `pool_vertices` is the strand pool (`HairPoolVertex`),
`visible_clusters` the frame's selection (`HairVisibleCluster`) and `guide_points` the guide state (`HairGuidePoint`):
the whole buffer, in which an instance's rows start at the `guide_row_base` that `hair.stats` gives for it while it
holds any ([Guide rows](#guide-rows)).
Requests made before a frame are all read back after that same frame, with a `hair.probe` made then too, so a script
can compare a frame's motion vectors with the pool they were made from, and one frame's pool with the next
([Checking it](#checking-it)). `hair.stats` counts the files (`dumps`: `pending`, `written`, `failed`). Each dump copies
the whole buffer back.

### Debug view

`hair.debug` turns on `Hair::DebugOverlay`, a full-screen pass over the presentation colour that colours every pixel
holding a hair segment and leaves the rest of the frame as it is. It draws over the lit hair.

| `view` | Colour |
|---|---|
| `cluster` | One colour per cluster. |
| `detail` | The cluster's `l`: red at 0, green at 1. |
| `strand` | One colour per strand. |
| `rank` | The strand's rank in its groom: white is kept longest, blue is dropped first. |
| `vertex_level` | One colour per drawn vertex level, darker as the geomorph nears the level below; odd segments are dimmed. |
| `coverage` | The [coverage target](#the-coverage-target) over the whole frame: black where there is no hair, a grey level equal to the summed coverage up to 1, then from yellow (1) to red (64) by its doublings. The target is accumulated while this view is shown, whatever `coverage_accumulate` says. |
| `layers` | The layered path's, over the whole frame: the layers a pixel holds. Black none, blue one, green two, yellow three, red three with coverage beyond them (a remainder). Black on the surface path. |
| `alpha` | The layered path's, over the whole frame: the composited hair alpha as a grey level. Black on the surface path. |
| `reactive` | The layered path's, over the whole frame: the reactive mask the composite wrote for the upscaler, as a grey level. Black on the surface path. |
| `lobe_r`, `lobe_tt`, `lobe_trt` | The layered path's: hair lit by the lights through that lobe of its response alone, without the environment. These five are drawn by the shade pass, not over the frame: the hair in the frame is what changes. |
| `environment` | The layered path's: hair lit by the environment term alone. |
| `direct` | The layered path's: hair lit by the lights through all three lobes, without the environment. |
| `density` | Over the whole frame: the density volumes as a maximum projection, the densest voxel along each pixel's ray as the fibres a ray crosses in one voxel's length there (white at 2), over a dim grey where the ray is inside a volume's box; blue where the ray meets the scalp shell. |
| `transmittance` | The layered path's, drawn by the shade pass like the five above: what reaches each vertex of the first light through the hair (`T_f`, per colour channel; with `dual_scattering` off the direct share). The shadow map is not in it. |
| `fibre_count` | The fibres between each vertex and the first light: black none, through red (5) and yellow (11) to white at 16. |
| `scatter_global`, `scatter_local` | Hair lit by the lights through the forward scattered light alone, and through the backscattering lobe alone. |
| `vertex_density` | The volume's density in each vertex's own voxel (white at 2 fibres a voxel's length); blue in a scalp voxel. |
| `off` | The pass records nothing. |

`hair.capture` writes a presented frame (with the overlay, when one is on, and the menu) to a 32-bit `.bmp`. It reads the frame's
presentation colour texture back, so it needs no visible window and works with the display asleep or the session
locked, where a screen capture is black. The file is written a few frames later: hold the view still, and poll
`capture.state` in `hair.stats` (`pending`, `written` or `failed`).

### Shaders

The shaders are in [`Plugins/Hair/shaders/`](../Plugins/Hair/shaders). The build stages them into `HairShaders/` in
the renderer's runtime root (beside `shaders/`), with `HairGPUTypes.h`, `HairRuntimeGPUTypes.h`, `HairLodShared.h`,
`HairBsdfShared.h`, `HairScatterShared.h` and `HairVolumeShared.h` in `HairShaders/Hair/`; they are compiled at run time like the renderer's. `hairStructs.hlsli` includes the three headers,
and `hairCommon.hlsli` adds what the simulate, guide-level, select, evaluate, raster, resolve and debug shaders share (the
main camera, root following, point decoding, the visibility key, which guides are simulated and how they blend), and
`hairGuideSkin.hlsli` how a point follows a guide, for the evaluate and guide-level shaders. `hairHit.hlsli` finds a
pixel's point on its strand again from a key, for the resolve and the composite, and `hairShading.hlsli` holds the
marks and the packing of a vertex colour, for the rasterizer, the shade passes and the composite. `hairBsdf.hlsli` is
the fibre's response to light for the shade pass: it includes `Hair/HairBsdfShared.h`, the scattering function itself,
which `HairCoreTests` compiles as C++ ([The hair shading model](#the-hair-shading-model)), and
`Hair/HairScatterShared.h`, multiple scattering, shared the same way. `hairRasterCulled.hlsl` is the layered path's [culled rasterizer](#the-culled-rasterizer). `hairVolume.hlsl` clears and fills the density
volumes and `hairVolume.hlsli` reads and marches them, for the shade pass and the density view, both on
`Hair/HairVolumeShared.h`. `hairShadow.hlsl` is the shadow view's selection and its rasterizer into the virtual shadow
map's pages; it includes the renderer's `clodVirtualShadowClipmap.hlsli` and `virtualShadowCaster.hlsli`. `hairShade.hlsl` includes the renderer's `lighting.hlsli`.
A shader includes it by its path from the runtime root (`"HairShaders/hairStructs.hlsli"`): the main file is
compiled from memory, so it has no folder of its own to search. `scripts/deploy_demo.ps1` copies the folder.

`HairGPUTypes.h` compiles under DXC as it was written: the schema version is unchanged.

### Checking it

`hair.stats` reports:

| Field | Meaning |
|---|---|
| `assets`, `instances`, `attached_instances`, `active_instances`, `failed_instances` | Counts. An active instance was dispatched in the last frame. |
| `strands`, `points`, `rows` | Rows used and their capacities, of the asset buffers, the instance rows and the guide state lent out. `instance_strands` is the strands summed over instances. |
| `buffers_created`, `buffer_bytes` | The pooled buffers and their size. |
| `memory` | `buffers`: for every pooled buffer its `row_bytes`, and capacity, use now and high-water mark in rows and bytes. `capacity_bytes`, `used_bytes` and `high_water_bytes` are the sums (the last is the sum of each buffer's own high-water mark: an upper bound on the most in use at once). For the buffers a frame fills on the GPU (the visible-cluster list and the strand pool) use is that of the newest frame read back, and the high-water mark is over the frames read back: every frame with `continuous` on. `guide_state`: the lending of guide rows, below. |
| `asset_bytes_uploaded`, `instance_bytes_uploaded`, `bytes_uploaded`, `pending_upload_assets` | Upload totals. |
| `frames`, `evaluate_dispatches` | Frames the plugin was updated in, and the evaluate dispatches those frames asked for. |
| `gpu_counter` | The last readback of the GPU's own count of evaluate dispatches, with the CPU count and frame number of the frame it was read after. Each call asks for the next readback, so two calls a few frames apart see a fresh one. |
| `gpu_frame` | The same readback's per-frame counters, below. |
| `gpu_history` | With `continuous` on: the counters of the last 32 frames read back, oldest first. A frame's counters arrive a few frames after it, so a caller that polls once a frame sees every frame. |
| `volume` | What `hair.volume` returns: the density volume controls and the last frame's volumes ([The density volume](#the-density-volume)). |
| `shadows` | What `hair.shadows` returns: the shadow casting controls and the last frame's shadow casting on the CPU ([Shadow casting](#shadow-casting)). |
| `lod`, `render`, `debug_view`, `visibility_target`, `targets`, `capture`, `probe`, `dumps` | The LOD controls, the rendering controls (`hair.render`), the debug view, the target's size, every texture the plugin holds with its bytes, the last `hair.capture`, the last `hair.probe` and the `hair.dump` counts. |
| `raster_active`, `raster_width_pixels` | Which rasterizer drew the last frame's layered path (`direct` or `culled`), and the strand width on screen the `auto` rule saw: the widest strand of a groom in view, at the distance of the middle of its bounds. |
| `sim` | What `hair.sim` returns: the controls, the step counters and each instance's metrics ([Simulation](#simulation)). |
| `self_check` | The self-check's last result and its worst since it was enabled. |
| `instance_list` | Each instance's entity, bone, state, mode, materials (`color` and `roughness`; `material`, the layered path's) and error, its `strands`, the guide rows it needs to be simulated (`guide_rows`) and its first row while it holds any (`guide_row_base`, -1 otherwise). |

`memory.guide_state` ([Guide rows](#guide-rows)):

| Field | Meaning |
|---|---|
| `capacity_rows`, `budget_rows`, `row_bytes` | The buffer, the most that may be lent out (`guide_point_budget`, or the capacity), and 80. |
| `rows_in_use`, `rows_active`, `rows_kept` | Rows lent out now; those of instances simulated in the last frame; the rest, which are kept shapes. |
| `high_water_rows`, `largest_free_rows` | The most rows lent out at once since the buffers were made, and the largest range a request could take now. |
| `holders`, `active_holders`, `kept_holders` | Instances holding rows, simulated in the last frame, and keeping a shape. |
| `allocations`, `releases` | Ranges lent, and ranges given back with nothing lost. |
| `evictions`, `evictions_for_rows`, `evictions_by_age` | Ranges taken back with a kept shape or a running simulation lost: all of them, those taken for an instance in view or a lowered budget, and those taken by `guide_keep_seconds`. |
| `allocation_failures`, `starved_instances` | Times an instance in view could not get rows (counted once each time it starts to starve), and the instances starved now: in view, to be simulated, following rigidly. |
| `unsettled_instances` | Instances out of view that would settle unseen and found no free rows. |

`gpu_frame` and each row of `gpu_history`:

| Field | Meaning |
|---|---|
| `frame`, `camera_position`, `selected` | The frame, its main camera position, and whether it ran the select pass (false: frozen). |
| `stale_guides_drawn`, `unseen_strands_drawn` | Drawn strands of a simulated instance that read guide rows not written in that frame for that instance ([Guide rows](#guide-rows)), and drawn strands of instances that are not simulated because the CPU found them in no view. Both are 0 unless the CPU and the passes disagree. |
| `clusters_tested`, `clusters_visible` | Clusters the select pass looked at and kept. |
| `instances_visible` | Instances with at least one cluster inside the frustum. |
| `strands_selected`, `segments_selected` | Drawn strands and segments of the kept clusters. |
| `pool_vertices`, `visible_clusters` | Rows used and capacity of the strand pool and the visible-cluster list. |
| `overflow_clusters` | Visible clusters dropped because the pool or the list was full. |
| `pixels_covered` | Footprint pixels in front of the opaque surface, counted once for each segment over them (with coverage, by the end-to-end joint rule). With `coverage` `off` every one of them is written. |
| `coverage_sum` | The coverage of those pixels, summed: the hair's true projected area in pixels, overlaps counted. Each segment's share is rounded to 1/32 of a pixel, up or down at random in proportion. |
| `segments_drawn` | Segments that wrote at least one pixel. |
| `pixels_written` | Visibility writes. A pixel under several segments counts once for each. With coverage on these are the accepted writes, and their mean over frames is `coverage_sum`. |
| `pixels_occluded` | Covered pixels rejected by the opaque depth. |
| `segments_capped` | Segments cut short at the per-segment pixel limit. |
| `pixels_resolved` | Hair pixels the resolve wrote into the surface targets: at most `pixels_written`. On the layered path, the pixels the composite blended hair into. |
| `layer_rejected` | Layered path, raster: footprint pixels behind their pixel's third layer, which skipped the layer writes. `pixels_written` counts the others. |
| `coverage_skipped` | Layered path, raster: footprint pixels whose coverage add was skipped at `coverage_saturation`. |
| `layer_pixels` | Layered path, composite: pixels holding exactly one, two and three layers. |
| `remainder_pixels`, `remainder_alpha` | Layered path, composite: three-layer pixels with coverage beyond the third layer, and what the remainder term added to the hair alpha, summed over pixels. |
| `alpha_sum`, `depth_pixels` | Layered path, composite: the hair alpha summed over pixels (the hair's visible area in pixels), and the pixels that took hair's depth and motion vector. |
| `shade_list` | Layered path, shade list: pool vertices the rasterizer marked, gathered for the shade pass. |
| `shaded_vertices` | Layered path, shade: pool vertices lit: the list's rows. The two are equal unless a listed row is not the frame's. |
| `volume_segments`, `volume_deposits`, `volume_outside` | Layered path, voxelize: pool segments deposited into a density volume, the voxel adds they made, and the segments of an instance with a volume whose middle is outside its box. |
| `volume_vertices`, `volume_marches`, `volume_steps` | Layered path, shade: lit vertices whose instance has a volume, the marches made from them (one per light in range and not fully shadowed by the shadow map, and one per environment direction), and the samples of those marches. |
| `chunks`, `raster_items`, `chunks_late`, `chunks_late_drawn`, `raster_items_overflow` | Culled rasterizer: chunks of the frame's on-screen segments; those the first pass drew; those left for the late pass; those of them the late pass found not hidden, and drew; and chunks sent to the late pass because the item list was full (they are still drawn). |
| `pixels_tested`, `coverage_adds`, `hidden_writes`, `pixels_saturated`, `late_pixels_written` | Culled rasterizer: pixels the two passes looked at; coverage adds; hidden depths lowered by a strand that covers its pixel whole; pixels whose near coverage reached the saturation; and layer writes of the late pass, which is the hair the first pass's choice missed and the frame still drew. `pixels_occluded` then counts the footprint pixels behind the hidden depth, the opaque surface's or hair's. |
| `hair_tiles`, `clusters_unseen`, `clusters_reduced`, `wave_iterations` | Culled rasterizer: tiles a chunk touched; kept clusters that drew no pixel in the last frames; kept clusters drawn at a detail scale under 1; and, with `raster_profile`, the lane-iterations the passes' waves ran, idle lanes included (`pixels_tested` over it is the lane occupancy). |
| `shadow_lookups`, `shadow_coarser`, `shadow_missing`, `shadow_cleared` | Layered path, shade: the sun's shadow map lookups, and those that read a coarser clipmap than the vertex asks for, found no page (lit), or read a texel nothing was drawn into (lit). They are of the light the renderer's shadow map debug views show, the sun unless another is picked. |

| `shadow_clusters_tested`, `shadow_clusters` | Shadow select: clusters looked at, and kept for lying over a shadow page drawn this frame ([Shadow casting](#shadow-casting)). |
| `shadow_strands`, `shadow_segments`, `shadow_pool_vertices` | The kept clusters' drawn strands and segments, and the rows of the shadow pool they use. |
| `shadow_overflow_clusters` | Kept clusters dropped because the shadow pool or the shadow list was full. |
| `shadow_unseen_strands` | Shadow evaluate: strands of instances no view shows, drawn into the shadow map on their rigid pose. |
| `shadow_stale_guides_drawn` | As `stale_guides_drawn`, for the shadow view's strands: 0 likewise. |
| `shadow_segments_drawn`, `shadow_texels_covered`, `shadow_texels_written`, `shadow_segments_capped` | Shadow raster: (segment, clipmap) pairs that wrote a texel; strip texels on pages that take depth this frame, counted for each segment; those accepted and written; and segments cut short at 1,024 texels in a clipmap. |
| `shadow_clipmap_mask` | The clipmaps any kept cluster is drawn into, a bit each. |
| `shadow_pages_admitted`, `shadow_pages_invalidated` | The shadow map's own counts, copied while hair casts: cached pages it draws this frame, and page table entries invalidated by bounds (hair's and any other provider's). |

While the LOD is frozen the selection counters are those of the frozen selection. The counters are zeroed by an upload
at the start of the frame and read back after it.

The **self-check** (`hair.selfcheck`, off by default) checks [root frames](#root-frames) against the CPU. Every fourth
frame it lists a few roots per instance, spread across each groom and drawn or not (`Hair.RootCheckList`), and the
root-check pass writes their frames into `Hair.RootCheck` with the function every hair pass uses; the CPU reads that
back and compares it with the same arithmetic of its own. The CPU's inputs are the root bindings, the entity's row
of the per-object buffer version the frame bound, and the skin matrices of the entity's pose (inverse bind times
pose, this frame's and the previous frame's). It logs each comparison (`Hair self-check: frame ...`) and reports the
largest position and direction differences, how far the roots moved between the two frames, and how many instances
it could not compare (the frame's per-object rows were not on the CPU, or the list was full: it holds 4,096 roots).

[`Scripting/Scenarios/hair/hair_single.cs`](../Scripting/Scenarios/hair/hair_single.cs) is the end-to-end check of
attachment: a
drooping procedural groom on a moving sphere and a tuft on the swinging `tip` joint of `assets/skinned_bar.glb`, both
drawn lit. It passes when both grooms are uploaded, the GPU ran exactly one evaluate dispatch per frame over 65
frames, no instance holds guide rows (nothing is simulated), the
self-check agrees within 0.1 mm over at least ten checks, current and previous frames, with both instances moving, the
resolve wrote hair pixels (no more than the rasterizer's visibility writes), and a capture of the frame was written.
On the development machine the differences are about 2e-7. Captures go to `HAIR_CAPTURE_DIR`, or to `hair_captures` in
the system's temporary directory. The hair scenarios are in a folder of their own because the
scripting tests run every scenario beside the examples on a fake host, which has no hair commands.

[`Scripting/Scenarios/hair/hair_lod_sweep.cs`](../Scripting/Scenarios/hair/hair_lod_sweep.cs) checks selection,
evaluation, the rasterizer and the resolve. A 24,000-strand groom (512 clusters) sits on a sphere, drawn lit, and the
camera dollies straight back from 2 m to 80 m in 421 frames, the distance growing by the same ratio each frame. The scenario
reads every frame's counters and records each as a check named `sample ...` in the result document, which has no other
place for data. It passes when:

- every strand is drawn at the near end and under a quarter at the far end, the drawn strand count never rises along
  the way, and adjacent frames differ by at most 3 strands per cluster (compared between frames that saw the same
  number of clusters, since a cluster entering the frustum adds its strands);
- hair is rasterized and resolved in every dolly frame, no segment is capped, and the pool never overflows;
- a frozen LOD keeps the far selection at a near camera, and `force_detail` 0.25 draws a quarter of each cluster;
- on the layered path, with each of its two rasterizers forced in turn at one camera, the culled one is given the
  strands the direct one is and brings hair into the same pixels to 0.5% (two checks the surface path does not make);
- with the groom behind the camera no cluster is selected and nothing is written or resolved;
- with a cube between the camera and the groom the clusters are still selected, no pixel is written or resolved, and
  the covered pixels are counted as occluded;
- captures of the lit groom at 2 m, 12 m and 80 m and of the `detail` debug view were written.

On the development machine at 2560x1600: 24,000 strands and 384,000 segments at 2 m, 4,726 strands and 9,452 segments
at 80 m, at most 0.35 strands per cluster between adjacent frames, 408,000 pool vertices at most.

With `HAIR_SWEEP_SIMULATE=1` in the environment the same sweep runs with the groom simulated, at the simulation level
its coverage gives it along the dolly, and passes the same checks: the selection, the pool and the rasterizer do not
depend on where the strands are.

[`Scripting/Scenarios/hair/hair_sim.cs`](../Scripting/Scenarios/hair/hair_sim.cs) checks the simulation, collision and
interpolation. A drooping, wavy groom of 20,000 strands (4,096 guides, 135,168 guide points) sits on a sphere of radius
0.5 m with a sphere collider of the same size. The simulation level is forced to every guide (`lod_force_level` 8): the
scenario is about the solver. It reads the simulation's metrics of every frame and passes when:

- *At rest:* every guide starts on its rigid pose and is not reset again; the hair settles (the guides' mean speed stays
  under 3 mm/s for 30 frames) off its rigid pose; no guide segment is ever more than 2% off its rest length; no
  simulated guide point is ever inside the collider; evaluated roots are within 0.1 mm of their root frames before they
  are put on them; with a fixed 1/60 s frame the simulation takes one step a frame.
- *Swing:* the entity moves 0.35 m to each side twice (a sine of period 1.2 s) and stops where it began. The hair leaves
  its settled shape, is still moving after the entity has stopped, and settles into the same shape. No point enters the
  collider. While the entity moves no guide segment is more than 10% off its rest length, at most a hundredth of the
  guides have one over 2%, in at most a tenth of the frames, and the guides' mean stretch error stays under 1%; settled
  again, none is over 2%.
- *Reset and wind:* `reset` puts every guide back and the hair settles exactly as it did at first. A wind of
  (5, 0, 1.5) m/s moves it and gusts keep it moving; with the wind off it settles into the same shape. Collision as at
  rest, and stretch with the swing's bounds: the gusts can take a guide or two past 2% for a frame (since step B1's
  generator fix changed the groom's shape; [Stress baseline](#stress-baseline)).
- *Off again:* with the simulation off the rasterizer's counters are the rigid groom's from before it was turned on.
  The camera is jittered for the upscaler, so they are compared as the sorted counters of 32 consecutive frames. Strands
  and segments must be equal, and pixel counts equal to one part in 10,000: a rigid groom whose entity has been moved
  and put back draws a few pixels in five million differently from then on, with no simulation at all (the entity's row
  is not bit for bit what it was). That showed once the scenario ran at 60 frames a second and more.
- *A reference model,* when `HAIR_SIM_WSTRAIGHT` names Cem Yuksel's `wStraight.hair` (skipped otherwise): on a head
  sphere with a sphere and a neck capsule as colliders it settles, with stretch and collision as at rest.
- Captures of the rigid groom, the settled one, mid-swing, settled again, under wind, rigid again and the reference
  model were written.

[`Scripting/Scenarios/hair/hair_sim_lod.cs`](../Scripting/Scenarios/hair/hair_sim_lod.cs) checks simulation LOD, on
the same groom, with the head swaying 5 cm to each side every two seconds so that the hair is never still. It needs
the fixed 1/60 s frame. It reads the metrics of every frame and passes when:

- *Forced level, slowly:* from every guide (level 4) down to 0 in 600 frames and back. Every guide is simulated at the
  top; between 1 and 0 only the 64 of level 0; at 0 none, and the instance is not simulated. The simulated count never
  moves against the sweep and changes by at most 48 guides a frame, never a level at once. Then across a twentieth of
  level 3 in 300 frames: guides are demoted at most three in a frame, and one at a time in at least 40 frames.
- *Automatic level:* the camera dollies from 2 m, where the groom's coverage is 1.5 and every guide is simulated, to
  120 m, where it is 0.025 and nothing is, and back. The level never rises on the way out and never falls on the way
  back, does not move while the camera stands still half way, and every guide is simulated again at the end.
- *Forced level, fast:* a triangle between 0.5 and 4 every 24 frames, so that blends turn round before they end;
  every guide and level 0 alone by turns, six frames each; through 0 and back in 40 frames; off and on, half a second
  each. Afterwards every guide is simulated, none is in a blend and none is stretched.
- *Budget:* with `lod_point_budget` 40,000 at the highest level, between 36,000 and 40,000 guide points are simulated.
- *Jumps.* In every phase: the largest `transition_motion` of any frame is at most 1.5 times the largest
  `steady_motion` of the phase plus 0.5 mm (2.5 times in the fast sweeps); no simulated segment is more than 10% off its rest length; no simulated
  point is inside the collider; every guide is either simulated or evaluated.
- *The same guide in neighbouring frames.* `hair.dump` writes the guide state of 36 consecutive frames of a slow sweep
  and 30 of the fast one. For every guide and frame the scenario takes how much further the guide moved (relative to
  its root) than in the frame before and the frame after, whichever is more. The largest such excess among guides in
  the frame they become or stop being simulated, and among guides in a blend, is at most 1.5 times the largest among
  all other guides plus 0.5 mm (2.5 times in the fast sweep).
- *Fidelity.* Two such grooms on two heads that swing together (0.25 m to each side, twice), the first with every guide
  simulated and the second forced to level 4, 3, 2 and 1 in turn (`hair.simlevel`), each from a reset. Their guide
  state is dumped at ten frames, and each guide point's offset from its rigid pose compared between the two. At the
  same level they are under 0.05 mm apart at the median and 1 mm at the 95th percentile; at every reduced level the difference is smaller than the hair's
  own displacement from its settled shape, and it grows as the level falls.

[`Scripting/Scenarios/hair/hair_crowd.cs`](../Scripting/Scenarios/hair/hair_crowd.cs) is the many-groom scenario: an
N x N grid of 11 cm heads 2.5 m apart (`HAIR_CROWD_N`, default 10, and `HAIR_CROWD_SPACING`), each with one of four
procedural grooms of 8,000 to 12,000 strands and 1,024 guides (a straight, two wavy and a curly one; 1,004,000 strands
over a hundred heads), simulated at the level their size on screen gives them unless `HAIR_CROWD_SIMULATE=0`. The camera
stands 2 m in front of the first row looking down the grid, flies down the aisle between the two middle columns to
behind the last row, looks away from the grid, and then looks back at the whole grid from 30 m in front of it. Every
frame's counters are recorded as checks named `sample ...`: instances and clusters in view, drawn strands and segments,
strand pool use, pixels written and resolved, and the simulation's instances, guides, guide points and the spread of
`sFrac` over the instances. It passes when every head takes a groom and all are dispatched, grooms are drawn from the
front with fewer strands than the scene has, nothing is selected or drawn facing away, and facing away no groom is
simulated and no guide rows are in active use, every groom is in view from the
far camera with under half the scene's strands drawn, none simulated and none holding guide rows, the strand pool and
the visible-cluster list never overflow, every groom a view showed got the guide rows it asked for, and in no frame is
a strand drawn from guide rows that were not written in that frame for its groom, or from a groom left unsimulated for
being out of view. It writes three captures (near, middle of the fly-through, far).

[`Scripting/Scenarios/hair/hair_stress.cs`](../Scripting/Scenarios/hair/hair_stress.cs) runs the simulation's stress
cases (a head shaken and stopped, sustained and gusting wind, a drop, a fast turn) on a straight, a wavy and a curly
groom and writes what it measures to files ([Stress baseline](#stress-baseline) has the cases, the metrics and the
numbers). It checks only that nothing broke: every metric stays finite, the hair settles within 20 s after each case,
no guide goes on from stale rows and no groom starves, no drawn strand reads stale guide rows or belongs to a groom
left unsimulated, and no frame hits the step cap. Quality is not checked.

```powershell
BasicRenderer.exe --script scenarios\hair\hair_single.cs --script-exit --script-fixed-dt 0.0166667
BasicRenderer.exe --script scenarios\hair\hair_lod_sweep.cs --script-exit --script-fixed-dt 0.0166667
BasicRenderer.exe --script scenarios\hair\hair_sim.cs --script-exit --script-fixed-dt 0.0166667
BasicRenderer.exe --script scenarios\hair\hair_sim_lod.cs --script-exit --script-fixed-dt 0.0166667
BasicRenderer.exe --script scenarios\hair\hair_crowd.cs --script-exit --script-fixed-dt 0.0166667
BasicRenderer.exe --script scenarios\hair\hair_stress.cs --script-exit --script-fixed-dt 0.0166667
```

`hair_sim_lod.cs` writes about 60 captures of 16 MB and, for a while, up to 400 MB of dumps.

The simulation follows the view, and `hair_sim.cs` and `hair_sim_lod.cs` are about the solver and the levels: both
check that their grooms were in view in every frame whose metrics they read.

Every hair scenario passes `HAIR_PATH`, when it is set in the environment, to `hair.render` as `path`:
`HAIR_PATH=layered` runs it on the layered path. No check differs between the paths but the two `hair_lod_sweep.cs`
makes of the layered path's rasterizers: `pixels_resolved` is the pixels
hair was brought into the frame in on either, and where a scenario compares pixel counters with a tolerance, the
tolerance is the one `HAIR_COVERAGE` picks.

Every hair scenario passes `HAIR_COVERAGE`, when it is set in the environment, to `hair.lod` as `coverage`:
`HAIR_COVERAGE=off` runs it with the opaque rasterizer. With coverage on, `hair_sim.cs` compares the rigid groom's pixel
counters before and after the simulation to 2% and not to one part in 10,000: the written pixels are then random draws.

**Measured for simulation LOD** (development machine, 2560x1600, fixed 1/60 s frames, default controls, the run at
about 7 frames a second with the display asleep; the scripts that probed the motion vectors and compared the blends and
the two rotations are not in the tree):

- *Guides against level, forced.* Level 4: 4,096 simulated (64, 192, 768, 3,072 by level). 3.68: 3,451. 3.35: 2,471.
  3.01: 1,428. 2.68: 864. 2.34: 612. 2.01: 338. 1.67: 225. 1.34: 162. 1.01: 85. 1 and below: 64. 0: none. (Falling
  at 1/150 of a level a frame; the counts include the guides still in their demotion, a quarter of a second's worth.) At 1/150 of a level a frame the count changes by 9.9 guides a frame on average
  and 35 at most; across a twentieth of level 3 in 300 frames, 134 guides are demoted, one in 86 frames, two in 21 and
  three in 2.
- *Guides against distance, automatic.* Coverage 1.50 at 2 m: level 4, every guide. 0.78: level 3.64, 3,595 guides.
  0.55: 3.15, 2,130. 0.39: 2.66, 915. 0.28: 2.16, 542. 0.20: 1.67, 236. 0.14: 1.18, 149. 0.10: 0.85, 64. 0.036: 0.13,
  64. 0.026: off. Coming back, simulation starts again at coverage 0.043 (level 0.25).
- *Jumps, from the metrics.* The largest motion in a frame of a guide that changes state or is in a blend, against
  the largest of any other guide in the same phase: slow sweep down 12.8 mm against 13.6 mm; slow sweep up 27.8 mm
  against 40.2 mm; very slow sweep 10.1 mm against 11.5 mm; dolly away 12.6 mm against 14.2 mm; dolly back 22.1 mm
  against 33.6 mm. Frame by frame the first is 0.75 to 0.97 of the second at the median. With every guide simulated
  and none changing, the largest is 11 mm: the sway, and the entity's jumps ([Simulation](#simulation)).
- *Jumps under the fast sweeps.* 35.1 mm against 18.7 mm, 1.9 times (1.7 to 2.1 times over three runs): every guide is in a blend at once, and a blend
  carries a guide across the gap between its simulated and evaluated shapes in a quarter of a second. The scenario
  allows 2.5 times there and 1.5 elsewhere. Without blends a slow sweep already gives 2.1 times (table above).
- *The same guide in neighbouring frames.* How much further a guide moved in a frame than in the frame before and the
  frame after, at most: in a slow sweep, 3.5 mm for guides in the frame they become or stop being simulated (107
  guide-frames), 5.3 mm for guides in a blend (1,599), 6.8 mm for all others (133,462). In the fast sweep, 4.8 mm
  (8,163), 6.5 mm (40,112) and 6.5 mm (62,317). The means are 0.4 to 0.6 mm in every group.
- *Stretch.* No simulated segment is more than 1.2% off its rest length in the slow sweeps and the dolly, 1.6% in the
  fast sweeps.
- *Budget.* 40,000 points at level 4: the level goes to 3.05 and 39,996 guide points (1,212 guides) are simulated.
- *Fidelity,* over nine frames of the swing, in which the fully simulated groom's guide points are 24 to 28 mm from
  their settled place on average. Level 3 (1,024 guides simulated): the reduced groom's guide points are 3.6 mm from
  the full one's on average, 2.5 mm at the median, 11.3 mm at the 95th percentile. Level 2 (256): 5.0, 3.8 and
  12.8 mm. Level 1 (64): 6.6, 4.8 and 18.0 mm. Settled, before the swing: 1.8, 2.6 and 3.5 mm on average. Two grooms
  both at level 4: 0.004 mm at the median and 0.24 mm at the 95th percentile, but 0.10 mm on average and 109 mm at
  most: a few guides in contact with the collider part ways between two grooms 2.6 m apart. The largest differences
  at the reduced levels (190 to 250 mm) are of that kind too.
- *Motion vectors,* as for the simulation above (strand pools of two consecutive frames and a probe of the second,
  LOD frozen, the head swinging 0.35 m), with the level dropping from 4 to 2 and coming back (3,840 guides demoted and
  promoted together), at eight moments: the first frames of the demotion, the middle of its blend, its last frame, the
  frame after, a few frames later, and the first, middle and last frames of the promotion. In all eight the second
  frame's previous positions are the first frame's positions to 1.3e-7 m on average and 9.3e-6 m at most, and the
  stored motion vectors are within 0.08 pixels of the pool's on average (0.33 at the 99th percentile, 1.5 at most) for
  motions of up to 17 pixels on average. The same eight pairs with the level left at 4: 0.10, 0.37 and 2.8.
- *Cost,* from the pass timing panel, as an indication only (the run was at 7 frames a second and readings move by a
  tenth of a millisecond or two between sessions; the passes were then dispatched per instance, and
  [POC measurements](#poc-measurements) has profiled times). `Hair::Simulate` and `Hair::GuideLevels`: every guide simulated,
  1.19 ms and under 0.1 ms; level 2.5 (650 guides simulated), 0.68 and 0.23 ms; level 1 (64 guides), 0.62 and
  0.34 ms; off by distance, both under 0.05 ms. A groom of 64 strands, all of them level 0 guides with nothing to
  skip: 0.70 ms. One of 1,024 strands, all guides: 1.15 ms. So the simulate pass does not get cheaper in proportion to
  the guides it skips: its time is about that of one thread group's serial loop (see the limits of
  [Simulation LOD](#simulation-lod)). Two grooms, one at level 4 and one at level 1: 2.02 and 0.35 ms.
- *Captures.* Twelve captures four frames apart in the slow sweep, between levels 3.04 and 2.75, and twelve in the fast
  sweep: the fringe of the hair sways with the head from one to the next, and no strand or clump stands apart from its
  neighbours in any of them; the mean difference between consecutive captures over the hair is 2.9 to 5.6 of 255
  levels in both sets, with no capture standing out. Captures four frames apart cannot show a one-frame pop; the
  metrics above are the evidence for those.

**Measured for the simulation** (development machine, 2560x1600, fixed 1/60 s frames unless said, default controls;
the scripts that dumped and probed the pool and captured the swing are not in the tree):

- *`hair_sim.cs`, the procedural groom.* At rest it settles in 1.75 simulated seconds, 16.3 mm off its rigid pose on
  average. Settled, the largest stretch error of any guide segment is 1.6e-5 of its rest length and the mean 2.2e-6;
  while settling the largest is 0.5%. The nearest any simulated point comes to the collider is 1.999 mm: the 2 mm
  margin. Evaluated roots are at most 9.3e-6 m (guides) and 9.1e-6 m (interpolated strands) from their root frames
  before they are put on them. After the swing it settles in about 2.9 s, and after the wind in 2.8 s, both to within
  0.01 mm of the first settled shape; under the wind the largest stretch error is 0.3%.
- *The same run, twice.* Everything but the swing is the same number for number: the settle times, the stretch errors,
  the deviations, the collider distance, the rigid counters, the reference model. The swing is not, because the entity
  itself does not move the same way twice: in about 115 to 125 of the swing's 350 frames the frame did not follow the
  one before (as if a scene version were drawn twice, or one or two skipped, see [Simulation](#simulation)), so the root stood
  still and then covered up to 60 to 90 mm in one frame, at different frames in each run. The hair is off its settled
  shape by 65 to 87 mm at most, on average over the guides, depending on the run.
- *Stretch while the entity swings.* Over three runs, 1 to 7 of those 350 frames have a guide with a segment more than
  2% off its rest length: 1 to 6 of the 4,096 guides, the worst segment 2.1% to 3.9% off for that frame, all of them
  within three frames of a jump of the entity. The mean stretch error over the guides stays under 1e-5. That is with
  the extra substeps a jump gets; with the 4 a frame asks for, the same jumps left 35 to 150 guides stretched by 13% to
  27%, because a collider that covers two or three frames' travel in a few substeps pushes the points it reaches out
  after the last stretch solve of each, and that push is the error (a substep ends with a collision so that no point is
  left inside).
- *In real time,* on a machine whose frames alternated between about 15 ms and 250 ms: of 51 s of frame time 13.5 s was
  simulated and 37.5 s dropped, in 195 frames that hit the step cap; frames shorter than a step took none. The swing
  then moves the entity by wall time, up to 675 mm between two frames. The scenario's checks all pass: the largest
  stretch error during the swing is 6.6% (2 guides, in 5 of 132 frames), no point is inside the collider at the end of
  any frame, and the hair settles to the same shape after the swing, the reset and the wind.
- *`wStraight.hair`* (50,000 strands) settles in 1.1 simulated seconds, 3.6 mm off its rigid pose, with a largest
  stretch error of 2.6e-5 and no point inside its two colliders (0.3 mm at the nearest while settling, 2.06 mm settled).
- *Previous positions.* The strand pool of two consecutive frames mid-swing, with the LOD frozen (`hair.dump`): the
  second frame's previous positions are the first frame's positions to 1.1e-7 m on average and 9.3e-6 m at most (the
  roots, which are put on their root frames after evaluation), while the vertices moved 32 mm on average between the
  frames and up to 73 mm.
- *Motion vectors.* `hair.probe` in the second of those frames, against the motion of each probed pixel's point on its
  segment computed from that frame's pool: 22,368 pixels, motion 13.4 pixels on average and up to 27, error 0.018
  pixels on average, 0.16 at the 99th percentile and 1.1 at most. The check places the pixel on its segment with the
  unjittered projection, the resolve with the jittered one, and segments here differ in motion from end to end by
  several pixels; the target's 16-bit floats keep about 0.01 pixels at these magnitudes.
- *Under the upscaler* (DLSS at native resolution). Captures every tenth frame through a swing, and 2 and 25 frames
  after the entity stops, show no trail and no second copy of the hair. Strands inside the hair are softer in some of
  the moving frames: the contrast of fine detail there (the standard deviation of a Laplacian over a 300 pixel square)
  is 16.1 at rest, between 11.7 and 23.1 in the seven swing captures, 14.2 two frames after the stop and 15.6 after 25.
- *Cost,* from the demo's pass timing panel, as an indication only: `Hair::Simulate` 1.5 ms for the procedural groom
  at rest (4,096 guides of 33 points, one step of 4 substeps a frame) and 2.2 ms through the swing, where guides take
  extra substeps; 0.44 ms for `wStraight`. `Hair::Evaluate` 0.35 ms with the simulation on against 0.22 ms off (20,000
  strands), 0.24 ms for `wStraight`.

**Measured for the resolve** (development machine, DLSS with render and output resolution both 2560x1600; the scripts
that did it are not in the tree):

- *Motion vectors.* `hair.probe` in a fixed-step run, compared with the motion the scene's known movement gives each
  probed pixel at its depth. A groom moving (0.01, 0.0025, 0.005) m a frame under a still camera: 30,228 pixels,
  expected motion 4.0 to 5.6 pixels, error 0.0015 pixels on average and 0.005 at most. A still groom under a camera
  sliding 0.01 m a frame and turning: 56,283 pixels, expected motion 3.2 to 6.9 pixels, error 0.0025 on average and
  0.0054 at most. The target is `R16G16_Float`, whose 11 bits put a 5 pixel motion within about 0.005. In both, the
  linear depth target equalled the key's depth at every probed pixel, and the projected and device depths matched
  `-M22 + M32 / depth` to 6e-9.
- *After camera motion.* A capture two frames after that camera stops against one 120 frames later, at the same pose:
  in the band of thin strand tips the mean difference is 4.7 of 255 levels, against 0.4 between two converged
  captures; on a cube and the floor beside it, 0.4 against 0.3. In the images the strands are a little softer two
  frames after the stop and sharpen; there is no displaced copy or trail.
- *Continuity along the dolly.* `hair_lod_sweep.cs`'s path, a capture at every second step (210 pairs), with the LOD
  live (24,000 strands falling to 4,726) and frozen at the near end (24,000 throughout). The mean difference between
  consecutive captures falls from 3.1 levels at 2 m to 0.01 at 80 m in both runs. No pair stands out from the six
  around it by more than 1.49 times with the LOD live, 1.27 times frozen; 8 pairs exceed 1.25 times live (between 20
  and 44 m, and at 80 m, where the groom covers a few thousand pixels or fewer), 1 frozen.

With the D3D12 debug layer on (`BASICRENDERER_VULKAN_VALIDATION=1` in a RelWithDebInfo build) a scenario cannot run
to its end in this tree: the layer reports error 1047 for the renderer's packed small buffers within the first
frames, hair or not, and any validation error stops a scenario. Drive the commands over the control pipe to check
hair under the layer.

## POC measurements

Measured on 2026-11-27 for the proof of concept's gate: does the cost of hair follow the hair on screen, and are the
LOD transitions continuous. The scripts that drove the runs are not in the tree.

**Conditions.** The development machine (GeForce RTX 5070 Laptop GPU, 12 GB), `BasicRendererDemo` in raster mode with
its default features, DLSS with render and output resolution both 2560x1600, the display awake at 60 Hz and the session
unlocked. The demo presents with vsync by default; for timing it ran uncapped (`allowTearing`), at 12 to 25 ms a
frame: 11.8 ms with no hair, 13.9 ms with the crowd rigid and 18.1 ms with it simulated.

**Method.** Times are from the statistical profiler ([TESTING.md](../TESTING.md)): `profile.run` over the render graph's
GPU timestamp of each hair pass, one sample a frame, 52 to 60 samples per experiment, stopped at a 95% confidence
half-width of 3% of the mean. Each experiment holds the camera still. Counters are `hair.stats` readbacks of a frame of
the same view.

- The profiler runs its frames with a time step of 0, in which the simulation would take no step, so `hair.sim`'s
  `frame_seconds` was 1/60: one step of four substeps a frame. Heads sway 2 cm to each side every two seconds while
  simulated.
- The profiler waits for frames with no scene task in flight before it samples. In a scripted run nearly every frame
  has one, so its `stable_frames` was 1.
- `DeferredShadingPass`, profiled beside the hair passes, read 5.74 to 5.84 ms in every experiment from the crowd's near
  camera, whatever the hair cost: the GPU was not throttled within the session.
- **A small pass's time depends on what runs beside it.** `Hair::RootBinding` does the same work for one groom at any
  distance and read from 0.03 to 0.13 ms; `Hair::Select` read 0.010 or 0.022 ms for the same clusters. Read times under
  about 0.1 ms as "small", not as that figure.

### Many grooms and the per-instance dispatches

[`hair_crowd.cs`](../Scripting/Scenarios/hair/hair_crowd.cs)'s crowd: 100 grooms of four assets, 1,004,000 strands.
As first built, the simulate pass was dispatched once per simulated instance and the guide-level pass once per
simulated instance and guide level, each behind a barrier. With 48 to 60 instances simulated that was 12 ms of hair, 8
to 10 ms of it in the guide-level pass's 144 to 180 small dispatches. Both passes are now one dispatch (one per level
for the guide levels) over every instance ([Simulation](#simulation)). Times in ms:

| Camera | Simulation | Dispatches | In view | Strands drawn | Hair pixels | Simulated | Root binding | Simulate | Guide levels | Select | Evaluate | Raster | Resolve | Hair total |
|---|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| near: 2 m in front, looking down the grid | off | either | 70 | 293,838 | 259,244 | 0 | 0.67 | 0.00 | 0.00 | 0.03 | 0.52 | 0.56 | 0.13 | **1.90** |
| near: 2 m in front, looking down the grid | on | per instance | 70 | 293,838 | 251,585 | 48 | 0.67 | 1.21 | 8.38 | 0.04 | 1.24 | 0.58 | 0.13 | **12.24** |
| near: 2 m in front, looking down the grid | on | merged | 70 | 293,838 | 251,623 | 48 | 0.67 | 0.94 | 1.77 | 0.04 | 1.22 | 0.56 | 0.13 | **5.33** |
| behind the last row, facing away | off | either | 0 | 0 | 0 | 0 | 0.68 | 0.00 | 0.00 | 0.03 | 0.02 | 0.09 | 0.05 | **0.86** |
| behind the last row, facing away | on | per instance | 0 | 0 | 0 | 60 | 0.67 | 1.28 | 10.47 | 0.03 | 0.02 | 0.09 | 0.05 | **12.61** |
| behind the last row, facing away | on | merged | 0 | 0 | 0 | 60 | 0.67 | 0.94 | 2.21 | 0.03 | 0.02 | 0.09 | 0.05 | **4.01** |
| 52 m in front, the whole grid small | off | either | 100 | 99,004 | 7,149 | 0 | 0.67 | 0.00 | 0.00 | 0.03 | 0.17 | 0.12 | 0.05 | **1.04** |
| 52 m in front, the whole grid small | on | per instance | 100 | 99,004 | 7,174 | 0 | 0.67 | 0.00 | 0.00 | 0.03 | 0.17 | 0.12 | 0.05 | **1.06** |
| 52 m in front, the whole grid small | on | merged | 100 | 99,004 | 7,149 | 0 | 0.67 | 0.00 | 0.00 | 0.04 | 0.18 | 0.12 | 0.05 | **1.06** |

The same crowd with nothing on screen cost 12.6 ms and costs 4.0 ms; from the far camera the simulation is off by
distance, and the two forms are the same. The root-binding and select passes are still dispatched per instance:
`Hair::Select` is 0.03 ms for 100 dispatches, and `Hair::RootBinding`'s 0.67 ms is its work, a million roots.

### Cost against distance, one groom

One groom, alone in view, the camera looking at it from each distance. A procedural groom of 30,000 wavy strands of 33
points with 4,096 guides on an 11 cm head (about 20 cm of hair), and `wStraight` (50,000 strands) on its 8 cm head.
"Pixels written" counts every visibility write, so a pixel under 40 strands counts 40 times; "hair pixels" are the pixels
the resolve wrote. Times in ms.

Procedural groom, rigid:

| Distance | Strands | Segments | Pixels written | Hair pixels | Root binding | Simulate | Guide levels | Select | Evaluate | Raster | Resolve | Hair total |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 0.4 m | 30,000 | 960,000 | 15,768,925 | 1,875,181 | 0.06 | 0.00 | 0.00 | 0.01 | 0.40 | 1.25 | 0.67 | **2.38** |
| 0.8 m | 30,000 | 960,000 | 9,054,521 | 498,823 | 0.06 | 0.00 | 0.00 | 0.01 | 0.40 | 0.61 | 0.20 | **1.28** |
| 1.6 m | 30,000 | 960,000 | 4,802,250 | 122,347 | 0.08 | 0.00 | 0.00 | 0.01 | 0.40 | 0.29 | 0.07 | **0.85** |
| 3.2 m | 29,550 | 945,600 | 2,654,618 | 30,922 | 0.10 | 0.00 | 0.00 | 0.01 | 0.38 | 0.22 | 0.05 | **0.75** |
| 6.4 m | 18,763 | 300,208 | 844,957 | 7,807 | 0.10 | 0.00 | 0.00 | 0.01 | 0.10 | 0.11 | 0.05 | **0.37** |
| 12.8 m | 9,712 | 77,696 | 214,811 | 1,977 | 0.11 | 0.00 | 0.00 | 0.01 | 0.03 | 0.07 | 0.05 | **0.27** |
| 25.6 m | 4,979 | 19,916 | 51,803 | 495 | 0.10 | 0.00 | 0.00 | 0.01 | 0.02 | 0.05 | 0.05 | **0.23** |
| 51.2 m | 2,616 | 5,232 | 11,249 | 126 | 0.11 | 0.00 | 0.00 | 0.01 | 0.01 | 0.05 | 0.05 | **0.23** |
| 100 m | 1,442 | 1,442 | 2,811 | 35 | 0.12 | 0.00 | 0.00 | 0.01 | 0.01 | 0.05 | 0.05 | **0.23** |

Procedural groom, simulated at the level its coverage gives it:

| Distance | Strands | Segments | Pixels written | Hair pixels | Guides simulated | Root binding | Simulate | Guide levels | Select | Evaluate | Raster | Resolve | Hair total |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 0.4 m | 30,000 | 960,000 | 16,446,513 | 1,843,036 | 4,096 | 0.03 | 1.15 | 0.01 | 0.02 | 0.53 | 1.32 | 0.66 | **3.72** |
| 0.8 m | 30,000 | 960,000 | 9,046,457 | 463,277 | 3,335 | 0.03 | 0.92 | 0.08 | 0.02 | 0.52 | 0.62 | 0.19 | **2.38** |
| 1.6 m | 30,000 | 960,000 | 4,796,493 | 115,317 | 833 | 0.03 | 0.65 | 0.24 | 0.02 | 0.52 | 0.30 | 0.07 | **1.83** |
| 3.2 m | 29,550 | 945,600 | 2,648,083 | 29,645 | 218 | 0.03 | 0.61 | 0.33 | 0.02 | 0.72 | 0.22 | 0.05 | **1.98** |
| 6.4 m | 18,763 | 300,208 | 843,179 | 7,667 | 64 | 0.03 | 0.60 | 0.36 | 0.02 | 0.28 | 0.12 | 0.05 | **1.45** |
| 12.8 m | 9,712 | 77,696 | 213,598 | 1,944 | 64 | 0.03 | 0.60 | 0.36 | 0.02 | 0.11 | 0.07 | 0.05 | **1.25** |
| 25.6 m | 4,979 | 19,916 | 51,302 | 499 | 0 | 0.03 | 0.00 | 0.00 | 0.02 | 0.02 | 0.05 | 0.05 | **0.17** |
| 51.2 m | 2,616 | 5,232 | 11,488 | 124 | 0 | 0.03 | 0.00 | 0.00 | 0.02 | 0.01 | 0.05 | 0.05 | **0.16** |
| 100 m | 1,442 | 1,442 | 2,659 | 35 | 0 | 0.03 | 0.00 | 0.00 | 0.02 | 0.01 | 0.05 | 0.05 | **0.16** |

`wStraight`, rigid:

| Distance | Strands | Segments | Pixels written | Hair pixels | Root binding | Simulate | Guide levels | Select | Evaluate | Raster | Resolve | Hair total |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 0.4 m | 50,000 | 558,992 | 65,757,845 | 1,861,212 | 0.08 | 0.00 | 0.00 | 0.01 | 0.16 | 4.75 | 0.53 | **5.52** |
| 0.8 m | 50,000 | 558,992 | 23,091,030 | 403,120 | 0.08 | 0.00 | 0.00 | 0.01 | 0.16 | 1.43 | 0.14 | **1.83** |
| 1.6 m | 50,000 | 558,992 | 11,706,595 | 95,851 | 0.12 | 0.00 | 0.00 | 0.01 | 0.16 | 0.63 | 0.06 | **0.98** |
| 3.2 m | 47,878 | 536,504 | 5,813,442 | 23,771 | 0.13 | 0.00 | 0.00 | 0.01 | 0.16 | 0.31 | 0.05 | **0.66** |
| 6.4 m | 26,663 | 301,784 | 1,743,699 | 5,950 | 0.12 | 0.00 | 0.00 | 0.01 | 0.09 | 0.15 | 0.05 | **0.41** |
| 12.8 m | 13,672 | 130,880 | 480,574 | 1,518 | 0.13 | 0.00 | 0.00 | 0.01 | 0.03 | 0.09 | 0.05 | **0.30** |
| 25.6 m | 7,160 | 45,548 | 132,326 | 386 | 0.13 | 0.00 | 0.00 | 0.01 | 0.02 | 0.06 | 0.05 | **0.27** |
| 51.2 m | 3,844 | 12,200 | 34,534 | 100 | 0.13 | 0.00 | 0.00 | 0.01 | 0.02 | 0.05 | 0.05 | **0.25** |
| 100 m | 2,183 | 3,556 | 9,860 | 27 | 0.12 | 0.00 | 0.00 | 0.01 | 0.01 | 0.04 | 0.05 | **0.24** |

`wStraight`, simulated:

| Distance | Strands | Segments | Pixels written | Hair pixels | Guides simulated | Root binding | Simulate | Guide levels | Select | Evaluate | Raster | Resolve | Hair total |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 0.4 m | 50,000 | 558,992 | 65,697,337 | 1,811,352 | 4,096 | 0.04 | 0.39 | 0.01 | 0.02 | 0.26 | 4.76 | 0.53 | **6.01** |
| 0.8 m | 50,000 | 558,992 | 23,220,306 | 401,521 | 2,405 | 0.04 | 0.31 | 0.06 | 0.02 | 0.26 | 1.46 | 0.14 | **2.29** |
| 1.6 m | 50,000 | 558,992 | 11,770,578 | 95,836 | 601 | 0.04 | 0.23 | 0.11 | 0.02 | 0.26 | 0.63 | 0.06 | **1.36** |
| 3.2 m | 47,878 | 536,504 | 5,839,215 | 23,570 | 161 | 0.04 | 0.21 | 0.15 | 0.02 | 0.26 | 0.31 | 0.05 | **1.05** |
| 6.4 m | 26,663 | 301,784 | 1,751,298 | 5,905 | 64 | 0.04 | 0.22 | 0.16 | 0.02 | 0.24 | 0.15 | 0.05 | **0.88** |
| 12.8 m | 13,672 | 130,880 | 482,669 | 1,503 | 64 | 0.04 | 0.22 | 0.16 | 0.02 | 0.20 | 0.08 | 0.05 | **0.77** |
| 25.6 m | 7,160 | 45,548 | 131,752 | 382 | 0 | 0.05 | 0.00 | 0.00 | 0.02 | 0.02 | 0.06 | 0.05 | **0.21** |
| 51.2 m | 3,844 | 12,200 | 34,198 | 99 | 0 | 0.04 | 0.00 | 0.00 | 0.02 | 0.02 | 0.05 | 0.05 | **0.18** |
| 100 m | 2,183 | 3,556 | 9,550 | 28 | 0 | 0.04 | 0.00 | 0.00 | 0.02 | 0.01 | 0.04 | 0.05 | **0.17** |

- **Strands fall as one over the distance; pixels fall as its square.** From 6.4 m to 100 m the procedural groom's
  hair pixels fall 220 times (7,807 to 35) and its strands 13 times (18,763 to 1,442). The detail level is the strand
  spacing in pixels, a length, and the area the groom covers shrinks with its square. So a far groom is drawn with 40
  strands for each of its pixels, and `wStraight` at 100 m with 81.
- **The rasterizer's cost is the pixels written, not the pixels that show.** Each strand is at least a pixel wide and
  every strand of the groom's depth is written: 8 writes per hair pixel for the procedural groom filling the view, 86 at
  3.2 m, and 35 and 245 for `wStraight`. Filling the view, `wStraight` writes 65.7 million pixels for 1.9 million that
  show, in 4.7 ms. There is no occlusion among strands and no early out.
- **At a distance the cost is the passes' floors.** Below about 500 hair pixels the total stops at 0.16 to 0.27 ms:
  the resolve visits every pixel of the target (0.05 ms), the rasterizer clears the target and dispatches over every
  point of the groom (0.05 ms), and root binding writes every root (0.03 to 0.13 ms as read).
- **Simulation.** Every guide simulated costs `Hair::Simulate` 1.15 ms for the procedural groom (4,096 guides of 33
  points) and 0.39 ms for `wStraight` (4,096 guides of 9 to 17 points). At 64 guides it is still 0.60 and 0.22 ms: the
  pass's floor, a thread's serial loop over a strand. The guide-level pass rises as the solver's share falls, to 0.36
  and 0.16 ms for 4,032 evaluated guides. Between 12.8 and 25.6 m the groom's coverage passes 0.03, it stops being simulated, and
  both are nothing.

**What a rule that followed area would draw.** The same procedural groom with the detail level forced to the square of
the level the rule gave (`force_detail`; the floor of 0.02 holds it at 1,024 strands from 25.6 m). The difference is the
mean absolute difference of 8-bit luma between captures of the two, per hair pixel; "same image twice" is two captures of
the rule as built.

| Distance | Rule | Strands | Segments | Pixels written | Hair pixels | Evaluate + Raster | Difference from the rule as built | Same image twice |
|---:|---|---:|---:|---:|---:|---:|---:|---:|
| 6.4 m | as built | 18,763 | 300,208 | 845,057 | 7,793 | 0.211 |  |  |
| 6.4 m | squared | 12,115 | 193,840 | 540,261 | 7,588 | 0.152 | 4.1 | 0.2 |
| 12.8 m | as built | 9,712 | 77,696 | 215,070 | 1,975 | 0.094 |  |  |
| 12.8 m | squared | 3,584 | 28,672 | 78,552 | 1,860 | 0.072 | 6.6 | 0.5 |
| 25.6 m | as built | 4,979 | 19,916 | 51,742 | 496 | 0.067 |  |  |
| 25.6 m | squared | 1,024 | 4,096 | 10,607 | 457 | 0.058 | 11.6 | 1.2 |
| 51.2 m | as built | 2,616 | 5,232 | 11,560 | 126 | 0.057 |  |  |
| 51.2 m | squared | 1,024 | 2,048 | 4,618 | 115 | 0.057 | 9.8 | 3.1 |
| 100 m | as built | 1,442 | 1,442 | 2,663 | 35 | 0.055 |  |  |
| 100 m | squared | 1,024 | 1,024 | 1,960 | 31 | 0.055 | 33.7 | 13.5 |

Squared, the groom draws a third to a fifth of the strands between 12.8 and 25.6 m, loses 3% to 11% of its hair pixels,
and a hair pixel changes by 4 to 12 levels of 255 out to 51 m (at 100 m the groom is 35 pixels and two captures of the
same thing differ by 13). That is not nothing, and nothing makes up for the lost coverage (see
[Continuity](#continuity)). The times barely move because one far groom is already at the floors. What it would buy is in the strand pool
and in every later pass that walks the drawn strands. The same lever on the crowd, from its near camera, through
`error_pixels` (the spacing at which strands start to be dropped):

| `error_pixels` | Strands drawn | Pool vertices | Pixels written | Hair pixels | Evaluate | Raster |
|---:|---:|---:|---:|---:|---:|---:|
| 1 | 293,838 | 2,382,030 | 7,525,697 | 259,128 | 0.54 | 0.56 |
| 2 | 165,512 | 1,477,736 | 5,349,263 | 257,268 | 0.37 | 0.40 |
| 4 | 91,326 | 872,042 | 3,334,025 | 249,883 | 0.27 | 0.28 |

### Cost against groom count

Grids of 1, 4, 16, 36, 64 and 100 grooms: the rows of the crowd nearest the camera, from the near camera (2 m in front
of the first row, looking down the grid; some of the nearest row is outside the view). Times in ms. Rigid:

| Grooms | In view | Strands drawn | Pool vertices | Pixels written | Hair pixels | Root binding | Simulate | Guide levels | Select | Evaluate | Raster | Resolve | Hair total |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 1 | 1 | 12,000 | 114,392 | 1,430,638 | 84,154 | 0.02 | 0.00 | 0.00 | 0.02 | 0.04 | 0.12 | 0.06 | **0.26** |
| 4 | 4 | 43,390 | 643,294 | 3,680,605 | 195,213 | 0.04 | 0.00 | 0.00 | 0.02 | 0.18 | 0.25 | 0.10 | **0.59** |
| 16 | 12 | 97,416 | 1,189,148 | 5,184,918 | 227,944 | 0.12 | 0.00 | 0.00 | 0.02 | 0.30 | 0.38 | 0.11 | **0.93** |
| 36 | 26 | 160,775 | 1,653,053 | 6,197,691 | 241,443 | 0.24 | 0.00 | 0.00 | 0.03 | 0.37 | 0.44 | 0.12 | **1.20** |
| 64 | 46 | 230,589 | 2,097,397 | 7,105,843 | 255,071 | 0.43 | 0.00 | 0.00 | 0.03 | 0.45 | 0.52 | 0.12 | **1.54** |
| 100 | 70 | 293,838 | 2,382,030 | 7,526,542 | 259,058 | 0.67 | 0.00 | 0.00 | 0.03 | 0.52 | 0.55 | 0.13 | **1.91** |

Simulated at the level each groom's coverage gives it ("total, per-instance dispatches" is the same grid as first
built):

| Grooms | In view | Simulated | Guides simulated | Guides evaluated | Root binding | Simulate | Guide levels | Select | Evaluate | Raster | Resolve | Hair total | Total, per-instance dispatches |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 1 | 1 | 1 | 223 | 801 | 0.02 | 0.18 | 0.08 | 0.02 | 0.07 | 0.12 | 0.06 | **0.54** | 0.56 |
| 4 | 4 | 4 | 597 | 3,499 | 0.04 | 0.59 | 0.21 | 0.02 | 0.30 | 0.26 | 0.10 | **1.52** | 1.90 |
| 16 | 12 | 16 | 1,395 | 14,989 | 0.12 | 0.62 | 0.65 | 0.03 | 0.66 | 0.38 | 0.11 | **2.57** | 5.05 |
| 36 | 26 | 32 | 2,420 | 30,348 | 0.25 | 0.92 | 1.21 | 0.03 | 1.03 | 0.46 | 0.12 | **4.01** | 8.66 |
| 64 | 46 | 42 | 3,059 | 39,949 | 0.43 | 0.88 | 1.61 | 0.03 | 1.15 | 0.52 | 0.12 | **4.75** | 10.84 |
| 100 | 70 | 48 | 3,443 | 45,709 | 0.67 | 0.94 | 1.77 | 0.04 | 1.24 | 0.55 | 0.13 | **5.34** | 12.26 |

The fly-through of `hair_crowd.cs` as nine cameras along its path, each held still and profiled (the grid's rows are at
z = 0 to -22.5; the camera looks along -z). One camera's profile with the simulation on did not complete.

| Camera z | In view | Strands drawn | Pool vertices | Hair pixels | Simulated grooms | Guides simulated | Guides evaluated | Hair total, simulation off | Root binding | Simulate | Guide levels | Select | Evaluate | Raster | Resolve | Hair total |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 2.0 | 70 | 293,850 | 2,382,242 | 245,981 | 63 | 4,406 | 60,106 | 1.91 | 0.67 | 1.49 | 2.72 | 0.04 | 1.64 | 0.55 | 0.12 | **7.24** |
| -1.4 | 56 | 249,521 | 2,157,003 | 116,890 | 71 | 5,653 | 67,051 | 1.71 | 0.67 | 1.56 | 3.02 | 0.04 | 1.52 | 0.44 | 0.09 | **7.33** |
| -4.9 | 44 | 225,710 | 2,447,266 | 163,255 | 74 | 6,275 | 69,501 | 1.88 | 0.67 | 1.70 | 3.13 | 0.04 | 1.46 | 0.48 | 0.10 | **7.59** |
| -8.3 | 30 | 180,632 | 1,859,328 | 198,621 | 88 | 6,964 | 83,148 | 1.68 | 0.67 | 2.04 | 3.75 | 0.04 | 1.19 | 0.44 | 0.10 | **8.24** |
| -11.8 | 18 | 117,208 | 1,406,416 | 100,262 | 97 | 7,535 | 91,793 | 1.48 | 0.67 | 1.90 | 4.16 | 0.04 | 1.00 | 0.34 | 0.08 | **8.19** |
| -15.2 | 10 | 74,485 | 1,324,849 | 139,496 | 99 | 7,864 | 93,512 | 1.50 | 0.67 | 2.10 | 4.27 | 0.04 | 0.83 | 0.33 | 0.08 | **8.32** |
| -18.6 | 4 | 29,400 | 440,600 | 31,684 | 97 | 7,405 | 91,923 | 1.04 | not measured | not measured | not measured | not measured | not measured | not measured | not measured | not measured |
| -22.1 | 0 | 0 | 0 | 0 | 84 | 6,645 | 79,371 | 0.85 | 0.67 | 1.66 | 3.64 | 0.04 | 0.02 | 0.09 | 0.05 | **6.16** |
| -25.5 | 0 | 0 | 0 | 0 | 72 | 4,800 | 68,928 | 0.85 | 0.67 | 1.26 | 3.15 | 0.04 | 0.02 | 0.09 | 0.05 | **5.27** |

**Does each pass's cost follow the hair on screen?**

| Pass | Follows on-screen hair? | What its cost follows, as measured |
|---|---|---|
| `Hair::RootBinding` | No | The roots of every attached groom, in view or not: 0.67 ms for 1,004,000 roots, the same facing away from all of them. |
| `Hair::Simulate` | No | The grooms near the camera in any direction (the simulation level is from distance alone) and, weakly, their simulated guide points. A floor of about 0.6 ms as soon as one groom is simulated, then 0.94 ms for 3,446 guides (90,000 points) over 48 grooms and 2.10 ms for 7,864 guides (215,000 points) over 99. |
| `Hair::GuideLevels` | No | Every guide of every simulated groom, simulated or not, drawn or not: about 0.04 ms per thousand guides evaluated (1.77 ms for 45,700, 4.27 ms for 93,500). It is the largest hair pass in the crowd. |
| `Hair::Select` | No, and it does not matter | Every cluster of every attached groom: 0.03 ms for 22,528. |
| `Hair::Evaluate` | Yes, through the LOD | The drawn vertices (the strand pool): 0.52 ms for 2.38 million rigid vertices, 1.2 to 1.6 ms for the same when interpolated from guides. Nothing when nothing is in view (0.02 ms). The drawn vertices follow the view, but fall with distance more slowly than the pixels do. |
| `Hair::Raster` | Partly | The pixels written, about 0.06 to 0.07 ms per million, over a floor of 0.09 ms in the crowd (the clear, and a dispatch over every point of every groom up to the pool's size). Pixels written are 29 times the hair pixels from the crowd's near camera and 36 times from the far one. |
| `Hair::Resolve` | Yes | Hair pixels, about 0.3 ms per million, over a floor of 0.05 ms for visiting every pixel. |

So: with the crowd rigid, hair costs 0.85 ms with nothing in view and 1.9 ms with 70 grooms and 259,000 hair pixels in
view; nearly half of the 1.9 ms is root binding and floors that do not depend on the view. With the crowd simulated the
cost does not follow the screen at all: flying into the grid it rises from 7.2 to 8.3 ms while the grooms in view fall
from 70 to 10, because more grooms are within the simulation's distance, and it is 5.3 to 6.2 ms with the whole grid
behind the camera. Only the far camera, where every groom is beyond the simulation's distance, is cheap: 1.06 ms for
100 grooms in 7,100 pixels, of which 0.67 ms is root binding.

### Memory

The pooled buffers are 673 MB at `HairCapacities`' defaults, which were raised for this crowd: root frames from
262,144 to 1,048,576 rows, guide points from 1,048,576 to 4,194,304 and the strand pool from 2,097,152 to 4,194,304
(at the old size the pool overflowed from the crowd's near camera). Use, for the crowd:

| | Rows used | Bytes |
|---|---:|---:|
| Assets, shared: four grooms (clusters, aggregates, strands, root bindings, guides, points) | 40,000 strands, 1,038,392 points | 13.2 MB |
| ... a straight groom of 12,000 strands (9 or 17 points a strand) | 114,392 points | 2.5 MB |
| ... a wavy groom of 10,000 strands (33 points) | 330,000 points | 3.9 MB |
| ... the curly groom of 8,000 strands (33 points) | 264,000 points | 3.1 MB |
| Root frames, per instance: 96 B a strand | 1,004,000 of 1,048,576 | 91.9 MB |
| Guide state, per instance: 80 B a guide point | 2,754,576 of 4,194,304 | 210.2 MB |
| ... an instance of a 33-point groom with 1,024 guides | 33,792 | 2.6 MB |
| ... an instance of the straight groom | 8,807 | 0.7 MB |
| Strand pool, per frame: 36 B a drawn vertex | up to 2,678,493 of 4,194,304 along the fly-through | 92 MB used of 144 MB |
| Visible clusters, per frame | up to 15,872 of 65,535 | 0.5 MB of 2 MB |
| Hair visibility target (not in the 673 MB) | 2560x1600 | 31 MB |

- **An instance's own state is 23 times its share of the asset data.** 302 MB of root frames and guide state for 100
  instances, against 13 MB for the four grooms they share. Both are held for every instance whether it is in view,
  simulated or neither.
- **The crowd's grooms have 1,024 guides because of this.** With the builder's default of 4,096 guides a 33-point groom
  needs 10.3 MB of guide state per instance, 1.03 GB for a hundred.
- **The visible-cluster index is 16 bits.** The crowd's grooms have 128 or 256 clusters; a 50,000-strand groom has
  1,024, so the list holds 63 such grooms in view.

### Continuity

The dolly of the resolve's measurements, again: `hair_lod_sweep.cs`'s groom and path, a capture at every second step,
four frames after the camera moves, and the mean absolute difference of 8-bit luma between consecutive captures over
the frame without the menus. "Frozen" keeps the selection of the near end. With the simulation on the groom is simulated
at the level its coverage gives it; frozen, that level is held too. A pair is "over 1.25x" when its difference is more
than 1.25 times the median of the six pairs around it. The last column is the difference between two captures from the
same camera, four frames apart, at six distances from 20 m on.

| LOD | Simulation | Strands, 2 m to 80 m | Mean difference 2-8 m | 8-20 m | 20-44 m | 44-80 m | Pairs over 1.25x | Largest ratio | Same camera twice, 20-80 m |
|---|---|---|---:|---:|---:|---:|---:|---:|---:|
| live | off | 24,000 to 4,726 | 1.3373 | 0.0821 | 0.0149 | 0.0081 | 6 | 1.48 | 0.0036 to 0.0077 |
| live, again | off | 24,000 to 4,726 | 1.3364 | 0.0820 | 0.0149 | 0.0081 | 3 | 1.38 | 0.0051 to 0.0076 |
| frozen | off | 24,000 to 24,000 | 1.3374 | 0.0888 | 0.0163 | 0.0083 | 10 | 1.46 | 0.0039 to 0.0065 |
| live, vertex LOD off | off | 24,000 to 4,726 | 1.3370 | 0.0890 | 0.0162 | 0.0083 | 4 | 1.31 | 0.0045 to 0.0087 |
| live, every strand drawn | off | 24,000 to 24,000 | 1.3361 | 0.0821 | 0.0149 | 0.0079 | 8 | 1.64 | 0.0033 to 0.0067 |
| live | on | 24,000 to 4,726 | 1.4080 | 0.0853 | 0.0150 | 0.0081 | 8 | 1.40 | 0.0031 to 0.0054 |
| frozen, simulation level held | on | 24,000 to 24,000 | 1.4173 | 0.0923 | 0.0162 | 0.0084 | 3 | 1.41 | 0.0023 to 0.0092 |

- **The earlier finding was noise.** It was 8 pairs over 1.25x with the LOD live against 1 frozen, between 20 and 44 m.
  Here the frozen run has more such pairs than either live run, two runs of the same thing have 6 and 3, and only 2 of
  those are the same pairs. From 20 m on a pair's difference is 0.008 to 0.016 levels and two captures of a still view
  differ by 0.003 to 0.009, so a ratio of 1.25 is inside the noise. Per pair the selection drops 80 to 320 strands
  there and moves a dozen clusters a vertex level; the ratio has no correlation with either (between -0.05 and 0.10 in
  every run).
- **Neither LOD changes the differences.** Live and frozen agree to 9% in every band. With the vertex LOD off the 8 to
  20 m band reads as the frozen run does (0.089 against 0.082), and with every strand drawn as the live one: what
  difference there is comes from the vertex LOD, and it lowers it.
- **With the simulation on** the picture is the same from 8 m. Nearer, both runs are 5% higher than without it, and
  two captures of a still view differ by 1.6 levels at 2 m against 0.13: the hair was still settling when the dolly
  began.
- **What this metric cannot see.** At 80 m the groom is 364 pixels of four million, so a strand that pops changes the
  mean by less than the noise. The numbers above bound flicker of the whole image, not of a strand.

**Width does nothing at a distance.** The count is made continuous by fading the boundary strand's width, and dropped
strands are made up for by widening the kept ones. Both act on a strand's width, and the rasterizer draws every strand
at least a pixel wide. Hair pixels of the dolly's groom (the mean of 32 frames) with `max_width_scale` 8 and 1, with
every strand drawn, and the same for a groom of strands four times as wide:

| Distance | Strands drawn | Hair pixels, `max_width_scale` 8 | `max_width_scale` 1 | Every strand drawn | 4x wider strands: scale 8 | scale 1 | every strand |
|---:|---:|---:|---:|---:|---:|---:|---:|
| 2 m | 24,000 | 593,412 | 593,412 | 593,412 | 602,869 | 602,869 | 602,869 |
| 4 m | 24,000 | 139,111 | 139,111 | 139,111 | 139,111 | 139,111 | 139,111 |
| 8 m | 24,000 | 34,083 | 34,083 | 34,083 | 34,083 | 34,083 | 34,083 |
| 12 m | 24,000 | 15,127 | 15,127 | 15,127 | 15,127 | 15,127 | 15,127 |
| 16 m | 22,437 | 8,519 | 8,519 | 8,522 | 8,519 | 8,519 | 8,522 |
| 24 m | 15,231 | 3,796 | 3,796 | 3,818 | 3,796 | 3,796 | 3,818 |
| 32 m | 11,472 | 2,151 | 2,151 | 2,169 | 2,151 | 2,151 | 2,169 |
| 48 m | 7,722 | 972 | 972 | 984 | 972 | 972 | 984 |
| 80 m | 4,726 | 364 | 364 | 369 | 364 | 364 | 369 |

The compensation changes no pixel at any distance, and a strand four times as wide changes none from 4 m. The rule
starts dropping strands when they are closer together than a pixel, and a strand is thinner than the gap to its
neighbour, so by then every strand is already under the one-pixel floor: with this rasterizer the width compensation
and the boundary strand's fade are inert by construction, at every distance, for the default `error_pixels` and for
any value below the ratio of a groom's strand spacing to its strand width (about ten here). A strand leaves
at its full one pixel of width in one frame. It does not show in the numbers because its pixels are still covered by its
neighbours (the LOD's hair pixels are within 1.4% of the full groom's at every distance), and because the upscaler
averages what is left. This is a property of the scheme without coverage, not of its parameters: fading needs a
partial-coverage visibility sample.

### Curls under reduction

`wCurly` (50,000 strands of 57 to 73 points, built at 33) on its head. Differences are mean absolute differences of
8-bit luma over the square around the groom, against the full groom (every strand, no vertex LOD) from the same camera.

Forced detail levels at 0.8 m, where the groom is 355,000 pixels:

| Forced `l` | Strands | Segments | Pixels written | Hair pixels | Difference from the full groom | Same image twice | Mean brightness |
|---:|---:|---:|---:|---:|---:|---:|---:|
| full (no vertex LOD) | 50,000 | 1,600,000 | 29,187,031 | 355,543 | | 0.81 | 164.2 |
| 1 | 50,000 | 1,600,000 | 29,187,474 | 355,615 | 0.86 | 0.39 | 164.1 |
| 0.5 | 25,600 | 819,200 | 20,843,619 | 352,690 | 5.74 | 0.75 | 163.4 |
| 0.25 | 13,312 | 425,984 | 21,969,066 | 354,466 | 11.56 | 0.61 | 159.1 |
| 0.125 | 7,168 | 229,376 | 24,228,233 | 358,116 | 13.44 | 0.93 | 158.8 |
| 0.06 | 3,072 | 98,304 | 11,594,605 | 347,750 | 14.63 | 0.63 | 159.7 |
| 0.03 | 2,048 | 65,536 | 5,621,526 | 328,190 | 15.84 | 0.71 | 161.9 |

And at 3.2 m (21,000 pixels):

| Forced `l` | Strands | Segments | Pixels written | Hair pixels | Difference from the full groom | Same image twice | Mean brightness |
|---:|---:|---:|---:|---:|---:|---:|---:|
| full (no vertex LOD) | 50,000 | 1,600,000 | 7,919,368 | 21,365 | | 0.25 | 204.1 |
| 1 | 50,000 | 1,595,296 | 7,886,031 | 21,333 | 0.57 | 0.27 | 204.1 |
| 0.5 | 25,600 | 816,800 | 4,035,884 | 20,988 | 2.84 | 0.29 | 204.9 |
| 0.25 | 13,312 | 424,736 | 2,100,054 | 20,626 | 4.90 | 0.29 | 205.9 |
| 0.125 | 7,168 | 228,704 | 1,489,170 | 20,418 | 6.55 | 0.34 | 206.4 |
| 0.06 | 3,072 | 98,016 | 652,929 | 19,755 | 8.73 | 0.34 | 207.8 |
| 0.03 | 2,048 | 65,344 | 382,295 | 18,924 | 10.68 | 0.33 | 209.4 |

The automatic rule against the full groom. "Strand LOD alone" and "vertex LOD alone" turn the other one off.

| Distance | Share of strands drawn | Segments, full | Segments, automatic | Hair pixels, full | Hair pixels, automatic | Difference | Strand LOD alone | Vertex LOD alone | Same image twice | Brightness, full | Brightness, automatic |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 0.8 m | 1.00 | 1,600,000 | 1,600,000 | 355,575 | 355,662 | 0.79 | 0.86 | 0.98 | 0.88 | 164.2 | 164.2 |
| 1.6 m | 1.00 | 1,600,000 | 1,600,000 | 85,429 | 85,465 | 0.49 | 0.52 | 0.49 | 0.32 | 195.0 | 195.0 |
| 3.2 m | 0.99 | 1,600,000 | 1,581,824 | 21,331 | 21,332 | 0.74 | 0.58 | 0.74 | 0.33 | 204.0 | 204.1 |
| 6.4 m | 0.71 | 1,600,000 | 821,936 | 5,423 | 5,363 | 2.82 | 1.73 | 2.35 | 0.38 | 205.1 | 205.9 |
| 12.8 m | 0.36 | 1,600,000 | 204,836 | 1,400 | 1,328 | 5.43 | 3.30 | 4.40 | 0.43 | 206.8 | 210.7 |
| 25.6 m | 0.18 | 1,600,000 | 52,202 | 369 | 337 | 7.17 | 4.02 | 5.83 | 0.59 | 207.4 | 213.7 |
| 51.2 m | 0.10 | 1,591,376 | 13,730 | 103 | 90 | 3.03 | 1.51 | 2.60 | 0.23 | 238.4 | 241.2 |

What the captures show:

- *Forced, close.* At `l` 0.5 the groom still reads as fine hair. At 0.25 the strands are four times as wide and it
  reads as straw: the fine fibre texture is gone, the bends of the 33-point strands show as corners, and fly-away
  strands become wires. At 0.06 and 0.03 it is a head of thick noodles with visibly polygonal bends and gaps opening in
  the fringe. The outline of the mass and its volume hold throughout (hair pixels fall 2% at 0.06 and 8% at 0.03) and
  the mean brightness moves by 3%. So what goes first, close, is the strand's own look (fineness, then the smoothness
  of its curve), not the shape of the hairstyle. The automatic rule never picks these levels this close.
- *Forced, 3.2 m.* Down to 0.25 the groom is hard to tell from the full one. At 0.06 and 0.03 it turns stringy:
  separate thick strands with light between them, the dark shading inside the mass washes out, and the lower edge
  recedes (hair pixels down 8% and 11%).
- *Automatic.* Side by side the automatic and full grooms are hard to tell apart at 6.4 m and 12.8 m. The automatic
  one is a little lighter and flatter (brightness 205.9 against 205.1 at 6.4 m, 210.7 against 206.8 at 12.8 m, 213.7
  against 207.4 at 25.6 m) and its fringe a little thinner (hair pixels down 1%, 5% and 9%). Curl shape is not what
  degrades: where the rule reduces the groom, curls are smaller than a pixel. Brightness and contrast go first, then the
  silhouette.
- **The vertex LOD changes the image more than the strand LOD** at every distance where either does anything (4.4
  against 3.3 at 12.8 m, 5.8 against 4.0 at 25.6 m), for a similar saving in segments. It takes its level from the
  cluster's centreline, which is shorter than a curly strand, so curls lose vertices early and are drawn along their
  chords.

**The 33-point cap.** `wCurly` built with `max_vertex_level` 5 (the default), 6 and 7, viewed from 0.22 m (the hair
fills the view) and from 0.8 m. The builder gives a cluster no more segments than its source strands have, so level 7
adds little to level 6. Times in ms.

| `max_vertex_level` | Points a strand | Asset points | Asset size | Guide state per instance | Evaluate, close | Raster, close | Hair total, close | Hair total, 0.8 m |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 5 | 33 | 1,650,000 | 19.1 MB | 10.3 MB | 0.60 | 8.16 | 9.43 | 2.35 |
| 6 | up to 65 | 3,250,000 | 31.4 MB | 20.3 MB | 1.38 | 8.28 | 10.35 | 3.23 |
| 7 | up to 129 | 3,824,976 | 35.7 MB | 24.0 MB | 1.64 | 8.39 | 10.72 | 3.51 |

From 0.22 m the 33-point strands show corners at their tighter bends, on a minority of strands; at 65 points they are
smooth. The difference is small in the captures: `wCurly`'s curls are loose. The cost is in memory and evaluation, not
in the rasterizer: twice the asset's points (12 MB more), twice the guide state of every instance (10 MB more each),
and 0.8 ms more in `Hair::Evaluate` whenever the groom is near, because the vertex LOD only sheds the extra points
with distance.

### Weak points

As measured for the proof of concept, before partial coverage. Point 4 is partly answered on the layered path, whose
rasterizer stops at a pixel's third layer ([Layered path measurements](#layered-path-measurements)). Points 3 and 5 are what
[Partial coverage measurements](#partial-coverage-measurements) is about: 5 no longer holds with coverage on, and 3 can
now be traded against with `detail_exponent`. Point 1, and the root binding of point 2, are what
[View-following measurements](#view-following-measurements) is about: the simulation and root binding now follow the
view. The memory of point 2 is what [On-demand memory measurements](#on-demand-memory-measurements) is about: it is
no longer held per instance. In order of what they cost the claims under test:

1. **The simulation's cost follows the grooms nearby, not the hair on screen** (the fly-through, and 4.0 ms facing
   away). The simulation level is from distance alone, and the guide-level pass evaluates every guide of every simulated
   groom whether a drawn strand uses it or not.
2. **Per-instance state is held for every instance.** 96 B a strand of root frames and 80 B a guide point, in view or
   not: 302 MB for the crowd, 1.1 GB at the builder's default guide count. Root binding writes every root every frame
   for the same reason.
3. **The detail level falls with distance, and coverage with its square.** A far groom is drawn at tens of strands per
   pixel; from the far camera the crowd draws 99,000 strands into 7,100 pixels.
4. **The rasterizer pays for depth.** 29 to 245 writes per hair pixel. Nothing rejects a strand behind other strands.
5. **Width compensation and the boundary strand's fade are inert** with a one-pixel-minimum rasterizer and no coverage.
6. **The vertex LOD is cruder than the strand LOD on curls**, as the known gap in [Selection](#selection) predicted.
7. **The simulate pass has a floor of about 0.6 ms** (0.2 ms for short guides) however few guides are simulated.
8. **Fixed limits.** The strand pool overflowed at its first size with 100 small grooms; the visible-cluster index
   holds 63 full-size grooms.

### Limitations

- One machine, one session, about 60 frames per figure. Times under about 0.1 ms are not resolved (see the method).
- The CPU side of the plugin was not measured; the frame times above are for context.
- The profiler's frames have a time step of 0: the simulation was stepped by `frame_seconds`, and the heads' sway is the
  only motion.
- The crowd's grooms are small (8,000 to 12,000 strands, 1,024 guides) on heads without bodies, on an empty floor:
  nothing occludes hair but heads. Production grooms are five to ten times the strands.
- Image differences are of presented 8-bit frames after the upscaler, over regions that are mostly background; they
  compare runs, and are not a perceptual measure.
- Hair is still an opaque placeholder surface with no shadow of its own; none of the passes that would follow
  (shadows, a hair BSDF, layered visibility) is in these costs.

## Partial coverage measurements

Measured on 2026-11-27 for the first step after the proof of concept: analytic coverage in the rasterizer, used by
stochastic acceptance into the one visibility layer ([The rasterizer](#the-rasterizer)), a coverage target, and a
steeper detail rule. Same machine, conditions and method as [POC measurements](#poc-measurements): raster mode, DLSS
at 2560x1600 in and out, the display awake, uncapped, times from the statistical profiler at a 3% half-width. "Off" is
`coverage` `off`, which is the rasterizer of the proof of concept; "on" is `white` unless said. Counters are means over
32 consecutive frames (the camera's jitter and the random pattern both change every frame). Image differences are mean
absolute differences of 8-bit luma of presented frames, after the upscaler. The scripts are not in the tree.

**What the counters mean here.** `pixels_resolved` is the hair pixels a frame shows: with coverage off, every pixel
under any footprint; with it on, the pixels in which some strand was accepted, so its mean over frames is the hair's
expected visible area. `coverage_sum` is the strands' true projected area with overlaps counted, an optical depth
summed over the screen, and does not depend on the mode.

### The test grooms are thin

The first thing true coverage shows is what the grooms are. The proof of concept's dolly groom (24,000 strands of 80
to 20 micrometres on a head a metre across) has 126,000 pixels of true strand area over the 593,000 pixels its
one-pixel strands fill at 2 m: with coverage on it is a faint haze over a bare sphere. That is what such a groom is,
and the one-pixel floor was drawing it five times too dense. The measurements below therefore use grooms with enough
hair: the same groom with strands of 0.4 to 0.2 mm ("thin": 63% of the opaque pixels show hair at 2 m) and 1.6 to
0.8 mm ("thick": 97%), the distance series' groom (30,000 strands of 88 to 44 micrometres on an 11 cm head, about 20 cm
long: 74% at 0.8 m, 69% at 3.2 m, with the scalp showing through the crown where the hair lies one layer deep), and
`wCurly` (50,000 strands: all of them at 0.8 m, 95% at 3.2 m). The crowd's grooms (8,000 to 12,000 such strands a head) are
sparse too: from the crowd's near camera 119,000 pixels show hair against 259,000 opaque, and from the far one 2,600
against 7,100. A groom authored against the opaque form needs more or wider strands to look the same with coverage.

### The mechanisms are live

The proof of concept's width test ([Continuity](#continuity)), which showed no pixel changing with the width scale or
with a strand four times as wide. The thin groom; "hair pixels" is `pixels_resolved`, "area" is `coverage_sum`. These
runs predate the exact width scale (below), so the compensated area is about 1% over the full groom's.

| Distance | Strands drawn | Hair pixels, off (any width scale) | On, `max_width_scale` 8 | On, 1 | On, every strand drawn | Area, scale 8 | Area, scale 1 | Area, every strand |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 2 m | 24,000 | 593,412 | 374,948 | 374,910 | 374,985 | 772,405 | 772,407 | 772,405 |
| 8 m | 24,000 | 34,083 | 19,326 | 19,366 | 19,367 | 41,490 | 41,489 | 41,492 |
| 16 m | 22,437 | 8,519 | 4,735 | 4,564 | 4,705 | 10,039 | 9,266 | 9,959 |
| 24 m | 15,231 | 3,796 | 2,127 | 1,660 | 2,111 | 4,459 | 2,763 | 4,414 |
| 32 m | 11,472 | 2,151 | 1,210 | 789 | 1,194 | 2,545 | 1,180 | 2,517 |
| 48 m | 7,722 | 972 | 549 | 267 | 541 | 1,151 | 355 | 1,138 |
| 80 m | 4,726 | 364 | 204 | 68 | 202 | 428 | 79 | 422 |

- **Width compensation now does what it was for.** At 80 m a fifth of the strands are drawn. Without widening they
  show a third of the hair pixels of the full groom (68 against 202); widened, the same (204). Off, the three columns
  are one number at every distance, as the proof of concept found.
- **Strand width shows.** The thick groom shows 29,509 hair pixels at 8 m and 310 at 80 m against the thin one's 19,326
  and 204; off, both are 34,083 and 364.
- **The opaque form over-covers.** Its hair pixels are 1.6 to 1.8 times what the thin groom's true coverage shows, at
  every distance, and 5.6 times for the proof of concept's own strand widths.
- `white` and `interleaved` gave the same means to within their frame-to-frame spread in every cell (not shown).
- Accepted writes (`pixels_written`) equal `coverage_sum` to 0.1% in every cell: the acceptance is unbiased. From 8 m on they
  are a twenty-fifth to a fiftieth of the opaque form's writes (20,100 against 430 at 80 m).
- With coverage off the counters are those of the proof of concept's tables to the pixel (593,412, 34,083, 3,796, 364).

### One strand leaving

What the frame-mean metric of [Continuity](#continuity) could not see. A sparse groom (1,000 straight strands 0.28
pixels wide at the root, well apart on screen), the camera still, and the forced detail level swept from 0.9 to 0.5 in
160 steps, so that about two and a half strands of the groom leave per step, one cluster at a time. Each step waits 8
frames and captures; the change from the step before is taken per 8x8 pixel block (a strand is local), clear of the
menus. "Static" is the same state captured twice.

| | Off | On |
|---|---:|---:|
| Strands drawn | 914 to 512 | 914 to 512 |
| Footprint pixels (what the opaque form shows) | 119,726 to 67,558 | (not shown as such) |
| True area, `coverage_sum` | 34,582 to 34,962 | 34,587 to 34,975 |
| Largest block change in a step: median, 90th percentile, largest of the sweep | 15.2, 18.8, 21.8 | 2.3, 4.4, 4.4 |
| Largest block change, static | 3.3 (4.5 at most) | 2.3 (4.4 at most) |
| Blocks changing by more than 4 levels in a step, mean | 20.7 | 0.13 |

With coverage off every step has a block that changes by 15 levels of 255 (a strand goes at its full one pixel in one
frame, as the proof of concept said it must), and the groom loses 44% of its drawn pixels over the sweep while its
true area is constant. With coverage on the largest change of any block in a step is the noise of a still image: the
leaving strand fades by width, the kept ones widen, and neither can be found in the frames.

### The detail rule

With coverage real, the kept strands' width has to carry the dropped strands' coverage, and two things were in the
way.

- **`max_width_scale` 8 was the limiter, for the spacing rule too.** Beyond the distance where a cluster draws under an
  eighth of its strands the widening stopped: at 51 m the distance series' groom kept 61% of its area with the strand
  LOD alone (188 pixels of 307), and with `detail_exponent` 2 it kept 67% at 12.8 m and 21% at 25.6 m, visibly thinning
  to the scalp. The default is now 64, the most strands a cluster holds.
- **`1 / l` is not exactly the compensation.** It ignores the cluster's offset in the count (1% too wide on average)
  and grows without bound once a cluster is down to its one strand (7% too much area at 25.6 m and 30% at 51 m under
  exponent 2). The scale is now the cluster's strands over the strands' worth it draws
  ([Evaluation](#evaluation-and-the-strand-pool)).

With both, the strand LOD keeps the groom's area at every exponent tried: 4,688, 4,691, 4,699 and 4,686 pixels at
12.8 m for exponents 1, 1.5, 2 and 3 against 4,694 for every strand, and within 0.3% at every other distance, for both
grooms.

Each setting against the full groom (every strand, no vertex LOD) from the same camera, coverage on in both, as
[Curls under reduction](#curls-under-reduction) did; each image is the mean of 8 captures. "Strand LOD alone" turns the
vertex LOD off. `max_width_scale` 64 throughout.

The distance series' procedural groom:

| Distance | Same image twice | Exponent | Strands | Segments | Footprint pixels | Hair pixels | Area | Difference | Strand LOD alone: difference |
|---:|---:|---|---:|---:|---:|---:|---:|---:|---:|
| 6.4 m | 1.42 | full | 30,000 | 960,000 | 1,073,942 | 5,334 | 18,646 | | |
| | | 1 | 18,763 | 300,208 | 668,877 | 5,324 | 18,405 | 1.74 | 1.67 |
| | | 1.5 | 15,085 | 241,360 | 540,287 | 5,320 | 18,408 | 1.84 | 1.83 |
| | | 2 | 12,336 | 197,376 | 444,369 | 5,320 | 18,389 | 2.00 | 2.01 |
| | | 3 | 8,687 | 138,992 | 316,912 | 5,339 | 18,381 | 2.46 | 2.39 |
| 12.8 m | 1.36 | full | 30,000 | 960,000 | 543,714 | 1,344 | 4,694 | | |
| | | 1 | 9,712 | 77,696 | 171,908 | 1,330 | 4,523 | 1.95 | 1.67 |
| | | 1.5 | 5,765 | 46,120 | 102,683 | 1,334 | 4,525 | 2.16 | 1.77 |
| | | 2 | 3,563 | 28,504 | 64,125 | 1,327 | 4,531 | 2.45 | 2.12 |
| | | 3 | 1,769 | 14,152 | 32,435 | 1,338 | 4,516 | 3.70 | 3.36 |
| 25.6 m | 1.37 | full | 30,000 | 960,000 | 278,467 | 343 | 1,194 | | |
| | | 1 | 4,979 | 19,916 | 42,187 | 328 | 1,077 | 3.06 | 1.53 |
| | | 1.5 | 2,201 | 8,804 | 18,707 | 329 | 1,079 | 3.17 | 1.87 |
| | | 2 | 1,252 | 5,008 | 10,710 | 333 | 1,074 | 3.64 | 2.18 |
| | | 3 | 1,060 | 4,240 | 9,024 | 331 | 1,074 | 3.76 | 2.28 |
| 51.2 m | 0.66 | full | 30,000 | 960,000 | 144,420 | 90 | 307 | | |
| | | 1 | 2,616 | 5,232 | 9,879 | 77 | 245 | 4.01 | 0.69 |
| | | 1.5 | 1,124 | 2,248 | 4,298 | 79 | 244 | 3.90 | 0.79 |
| | | 2 | 1,035 | 2,070 | 4,014 | 78 | 244 | 4.05 | 0.83 |
| | | 3 | 1,024 | 2,048 | 3,982 | 78 | 244 | 4.03 | 0.83 |

`wCurly`:

| Distance | Same image twice | Exponent | Strands | Segments | Footprint pixels | Hair pixels | Area | Difference | Strand LOD alone: difference | Brightness | Brightness, strand LOD alone |
|---:|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 6.4 m | 0.73 | full | 50,000 | 1,600,000 | 3,368,679 | 5,008 | 273,077 | | | 209.1 | |
| | | 1 | 35,336 | 821,936 | 2,298,236 | 4,979 | 265,020 | 1.58 | 0.97 | 209.7 | 209.1 |
| | | 1.5 | 30,014 | 693,688 | 1,946,795 | 4,972 | 265,071 | 1.66 | 1.12 | 209.7 | 209.1 |
| | | 2 | 25,799 | 592,368 | 1,668,540 | 4,964 | 265,016 | 1.82 | 1.28 | 209.9 | 209.2 |
| | | 3 | 19,704 | 446,568 | 1,269,027 | 4,986 | 265,098 | 2.11 | 1.66 | 209.7 | 209.0 |
| 12.8 m | 0.73 | full | 50,000 | 1,600,000 | 1,695,811 | 1,262 | 68,457 | | | 211.7 | |
| | | 1 | 17,843 | 204,836 | 560,951 | 1,233 | 63,928 | 3.32 | 1.11 | 213.8 | 211.9 |
| | | 1.5 | 10,886 | 124,048 | 340,968 | 1,238 | 63,943 | 3.37 | 1.37 | 213.7 | 211.6 |
| | | 2 | 6,780 | 76,648 | 211,528 | 1,241 | 63,929 | 3.60 | 1.88 | 213.7 | 211.6 |
| | | 3 | 2,914 | 32,552 | 101,567 | 1,252 | 64,306 | 5.14 | 4.50 | 212.9 | 211.1 |
| 25.6 m | 0.79 | full | 50,000 | 1,600,000 | 863,450 | 326 | 17,394 | | | 214.0 | |
| | | 1 | 9,123 | 52,202 | 141,345 | 310 | 15,710 | 4.24 | 1.15 | 217.0 | 214.0 |
| | | 1.5 | 4,125 | 23,416 | 63,689 | 313 | 15,717 | 4.25 | 1.68 | 216.7 | 213.8 |
| | | 2 | 2,062 | 11,674 | 31,827 | 312 | 15,725 | 5.20 | 2.92 | 216.9 | 214.3 |
| | | 3 | 1,040 | 6,018 | 16,156 | 312 | 15,713 | 5.74 | 3.92 | 216.7 | 214.4 |
| 51.2 m | 0.31 | full | 50,000 | 1,591,376 | 443,598 | 87 | 4,464 | | | 241.1 | |
| | | 1 | 4,805 | 13,730 | 36,065 | 82 | 3,788 | 1.90 | 0.41 | 242.7 | 241.1 |
| | | 1.5 | 1,771 | 5,031 | 13,276 | 82 | 3,788 | 1.97 | 0.72 | 242.8 | 241.2 |
| | | 2 | 1,030 | 2,981 | 7,744 | 82 | 3,787 | 1.99 | 0.89 | 242.7 | 241.3 |
| | | 3 | 1,024 | 2,969 | 7,709 | 82 | 3,788 | 1.94 | 0.90 | 242.7 | 241.2 |

At 3.2 m every exponent draws 98% of the strands or more and every difference is the noise.

- **Curls, strand LOD alone: the drift is gone.** The proof of concept measured the strand LOD alone at 3.30 levels from
  the full groom at 12.8 m and 4.02 at 25.6 m, with the groom brighter and its fringe thinner (hair pixels down 5% and
  9% with both LODs). With coverage it is 1.11 and 1.15 against 0.73 and 0.79 for the same image twice, the brightness
  is the full groom's to 0.2 levels (211.9 against 211.7, 214.0 against 214.0), and the hair pixels are the full
  groom's (1,263 and 327 against 1,262 and 326).
- **What drift remains is the vertex LOD's.** With it on the groom is 2 to 3 levels brighter at 12.8 and 25.6 m, loses
  7% and 10% of its area and 2% and 5% of its hair pixels, and differs by 3.3 and 4.2 levels, at every exponent. The
  drawn level comes from the cluster's centreline ([Selection](#selection)), and curls drawn along their chords are
  shorter strands: less area. The straight-ish procedural groom loses 4% at 12.8 m, 10% at 25.6 m and 20% at 51 m the
  same way. Coverage made this measurable; nothing compensates for it yet (the width could carry the lost length).
- **How far the exponent can go.** Against the spacing rule, with the strand LOD alone: 1.5 adds 0.1 to 0.5 levels
  (0.10 and 0.34 on the procedural groom at 12.8 and 25.6 m, 0.26 and 0.53 on `wCurly`) for 39% to 56% fewer strands
  there; 2 adds 0.45 to 1.8 for 62% to 77% fewer; 3 adds 0.75 to 3.4 and its fewer, wider strands read as grain (the
  temporal noise falls as the image coarsens). The same image twice differs by 0.7 to 1.4. With the vertex LOD on, its
  own difference hides most of this. From 51 m every exponent is at one strand a cluster (1,024) and they are the same.
- **Proposed default: 1.5, with `max_width_scale` 64.** The shipped default of `detail_exponent` is still 1: the
  evidence for 1.5 is that its cost is under the noise of the measurement on still images, which is not yet evidence
  about motion, and what it buys in time is small (below). `max_width_scale` did change, because 8 loses coverage
  under the rule as it was.

### Cost

`Hair::Raster` in ms, one groom by distance (the proof of concept's series), and the crowd. "Target" adds
`coverage_accumulate`. Written pixels are the visibility writes.

| | Off | On | On + target | Off + target | Written, off | Written, on |
|---|---:|---:|---:|---:|---:|---:|
| Procedural, 0.4 m | 1.30 | 1.00 | 1.62 | 2.07 | 15,773,294 | 5,212,475 |
| Procedural, 0.8 m | 0.71 | 0.52 | 0.69 | | 9,054,521 | 1,275,080 |
| Procedural, 1.6 m | 0.35 | 0.32 | 0.36 | | 4,802,250 | 302,913 |
| Procedural, 3.2 m | 0.26 | 0.23 | 0.25 | 0.33 | 2,654,618 | 74,130 |
| Procedural, 6.4 m | 0.14 | 0.13 | 0.13 | | 844,957 | 18,490 |
| Procedural, 25.6 m | 0.08 | 0.07 | 0.07 | | 51,803 | 1,023 |
| Procedural, 100 m | 0.07 | 0.07 | 0.07 | | 2,811 | 19 |
| `wStraight`, 0.4 m | 4.92 | 4.90 | 10.37 | 10.41 | 65,784,446 | 65,133,147 |
| `wStraight`, 0.8 m | 1.46 | 1.24 | 2.09 | | 23,094,581 | 15,039,867 |
| `wStraight`, 1.6 m | 0.62 | 0.60 | 0.71 | | 11,709,798 | 3,676,148 |
| `wStraight`, 3.2 m | 0.35 | 0.34 | 0.37 | 0.52 | 5,812,555 | 915,165 |
| `wStraight`, 6.4 m | 0.18 | 0.16 | 0.17 | | 1,742,928 | 229,677 |
| `wStraight`, 25.6 m | 0.09 | 0.08 | 0.09 | | 132,133 | 13,779 |
| `wStraight`, 100 m | 0.07 | 0.07 | 0.07 | | 9,800 | 280 |
| Crowd, near camera | 0.65 | 0.58 | 0.63 | 0.81 | 7,527,778 | 229,094 |
| Crowd, far camera | 0.16 | 0.15 | 0.15 | 0.16 | 259,802 | 2,846 |

- **Coverage itself costs nothing and saves a little.** The pass's time is the footprint pixels it tests and the
  atomics it issues; an unaccepted pixel skips its `InterlockedMin`. On is 0 to 27% cheaper than off, most where
  strands are thin on screen. The random number and the coverage arithmetic are not visible in the times.
  `interleaved` reads as `white` (1.63 against 1.62 and 0.25 against 0.25 with the target, 0.62 against 0.63 in the
  crowd).
- **The coverage target is not a small fraction, so it is off by default.** It is a second atomic for every footprint
  pixel in front of the opaque surface: +5.5 ms (2.1 times) with `wStraight` filling the view, +0.6 ms (1.6 times) for
  the procedural groom there, +7% to +70% between 0.8 and 3.2 m, nothing measurable far away. The `coverage` debug
  view turns it on while it is shown. A composite that needs it would have to pay this or bound the overdraw first
  (weak point 4).
- `Hair::Evaluate` does not change. `Hair::Resolve` read 0.73 against 0.68 ms for the procedural groom at 0.4 m, with a
  fifth fewer hair pixels; why was not looked into. Elsewhere it is within 0.02 ms.

The crowd under the detail rule, coverage on with the target (hair total is all seven passes, simulation off; root
binding is 0.67 ms of it):

| Camera | Exponent, `max_width_scale` | Strands drawn | Footprint pixels | Hair pixels | Evaluate | Raster | Hair total |
|---|---|---:|---:|---:|---:|---:|---:|
| near | off, 8 (the proof of concept) | 293,838 | 7,527,778 | 259,244 | 0.53 | 0.65 | 2.01 |
| near | 1, 8 | 293,838 | 6,474,283 | 119,480 | 0.53 | 0.63 | 2.00 |
| near | 1.5, 64 | 209,733 | 5,618,669 | 119,623 | 0.45 | 0.54 | 1.83 |
| near | 2, 64 | 160,720 | 5,073,905 | 119,711 | 0.40 | 0.49 | 1.73 |
| far | off, 8 (the proof of concept) | 99,004 | 259,802 | 7,149 | 0.19 | 0.16 | 1.10 |
| far | 1, 8 | 99,004 | 236,325 | 2,002 | 0.19 | 0.15 | 1.10 |
| far | 1.5, 64 | 36,623 | 86,256 | 2,603 | 0.17 | 0.13 | 1.05 |
| far | 2, 64 | 24,245 | 58,828 | 2,654 | 0.16 | 0.13 | 1.04 |

With the proposed default the crowd's hair is 1.83 ms from the near camera and 1.05 ms from the far one, 9% and 5%
under the rule as it is, for 29% and 63% fewer strands. The far camera's hair pixels rise from 2,002
to 2,603 because `max_width_scale` 8 was losing coverage there. Time is the smaller part of what the exponent buys:
the floors (root binding, the clear, the dispatch over the pool) do not move. The strand pool does.

### Temporal quality

A pixel is hair in some frames and background in others, and the upscaler has to make a steady blend of it. Each
figure is over the square around the groom. "Temporal noise" is the per-pixel standard deviation of luma over 8
captures 3 frames apart with everything still, averaged over the square; "fine contrast" is the standard deviation of
a Laplacian (what [Checking it](#checking-it) used for softness), still and with the head swaying 2 cm to each side
every two seconds.

| Groom, distance | Hair pixels, off | On | Temporal noise, off | On | 99th percentile pixel, off | On | Fine contrast still, off | On | Swaying, off | On |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Procedural, 0.8 m | 498,837 | 369,394 | 0.83 | 1.58 | 27.7 | 10.0 | 47.5 | 42.3 | 40.9 | 40.0 |
| Procedural, 3.2 m | 30,911 | 21,419 | 0.13 | 1.22 | 1.0 | 7.2 | 22.6 | 15.0 | 14.7 | 12.8 |
| Procedural, 12.8 m | 1,976 | 1,326 | 0.13 | 1.20 | 1.2 | 6.8 | 28.9 | 21.3 | 23.4 | 18.9 |
| `wCurly`, 0.8 m | 354,002 | 356,996 | 0.90 | 1.00 | 32.4 | 22.2 | 46.4 | 44.1 | 40.3 | 39.5 |
| `wCurly`, 3.2 m | 21,225 | 20,211 | 0.17 | 0.54 | 1.1 | 4.1 | 26.4 | 13.6 | 19.8 | 11.6 |
| `wCurly`, 12.8 m | 1,327 | 1,233 | 0.19 | 0.54 | 1.2 | 4.1 | 31.0 | 22.1 | 26.5 | 20.9 |

- **Still camera: a residue the upscaler does not remove.** In the middle and far views a still frame is three times
  noisier with coverage on for the dense groom and nine times for the sparse one, where most pixels are a blend: about
  half a level and one level of 255 on average, 4 to 7 at the worst hundredth of the pixels. In the captures it reads
  as a fine, slow grain in the translucent parts (the fringe, and the scalp seen through thin hair), not as flicker of
  the outline. Close up, where strands are a pixel wide or more, it is the opaque form's own (1.0 against 0.9), and the
  worst pixels are calmer than the opaque form's crawling strand edges (22 against 32).
- **What it looks like.** `wCurly` at 3.2 m: off is hard-edged, with wiry fly-aways a full pixel wide and a ragged,
  stair-stepped outline; on is soft, the fly-aways are faint, and the outline feathers out as hair does. Half the fine
  contrast is gone (13.6 against 26.4): most of that was aliasing, some of it is strand detail that one sample a pixel
  cannot hold. At 12.8 m off is a blocky blob and on a smooth one of the same shape. Close up (0.8 m) the two differ
  only at the fringe, where single strands go from solid lines to thinner, lighter ones. Dense hair does not let the
  background through: where the full groom's strands stack up the first accepted strand is nearly always a strand.
- **Moving.** With the head swaying, fine contrast with coverage on falls by 5% to 15% from still, against 13% to 35%
  for the opaque form: the softened image has less to lose. No trail or second copy in the captures looked at. A camera sliding
  0.6 m a second past a sparse groom 2 to 3.5 m away is the worst case found: the translucent fringe turns into
  a streaky, grainy veil while the camera moves (one frame's accepted pixels, smeared, where the opaque form shows
  separate strands), and what is behind it shows through unevenly. It settles when the camera stops. Two frames after the
  stop the hair region is 5.5 levels from the converged image (3.3 for the opaque form), and two converged captures
  30 frames apart differ by 2.1 against 0.4.
- **Motion vectors.** `hair.probe` agrees as before with coverage on: for the moving groom 22,196 probed pixels,
  expected motion 3.5 to 5.6 pixels, error 0.0016 pixels on average and 0.0052 at most; for the moving camera 43,462
  pixels, 3.2 to 6.9 pixels, error 0.0023 and 0.0054. A pixel in which no strand was accepted has no hair in it that
  frame: it holds the motion vector, depth and surface of the opaque surface behind, so in a blended pixel the upscaler
  sees two motions and two depths alternate. That is where the residue and the veil under camera motion come from,
  and no choice of random pattern changes it.
- **`white` against `interleaved`.** Not told apart: temporal noise 0.60 against 0.60 and 0.49 against 0.49 on a
  procedural groom at 12 and 48 m, 0.63 against 0.63 and 0.59 against 0.60 on `wCurly`, and the images are alike.

### The dolly

The dolly of [Continuity](#continuity) again (a capture at every second step, four frames after the camera moves), on
the thin groom, with the selection live and frozen at the near end, and live with coverage off for reference.

| LOD | Coverage | Strands, 2 m to 80 m | Mean difference 2-8 m | 8-20 m | 20-44 m | 44-80 m | Pairs over 1.25x | Largest ratio | Same camera twice: 2 m, 10 m, 21 m, 80 m |
|---|---|---|---:|---:|---:|---:|---:|---:|---|
| live | on | 24,000 to 4,726 | 0.8983 | 0.0644 | 0.0145 | 0.0081 | 2 | 1.50 | 0.525, 0.034, 0.011, 0.007 |
| frozen | on | 24,000 to 24,000 | 0.8982 | 0.0648 | 0.0145 | 0.0080 | 5 | 1.39 | 0.515, 0.034, 0.009, 0.003 |
| live | off | 24,000 to 4,726 | 1.3365 | 0.0821 | 0.0146 | 0.0082 | 6 | 1.56 | 0.110, 0.016, 0.006, 0.006 |

- **Live and frozen agree to 1% in every band** with coverage on (they agreed to 9% without), and the frozen run again
  has more outlying pairs than the live one. No outlying pair is shared between the two, and the ratio has no
  correlation with the strands dropped or the clusters changing vertex level (-0.01 and -0.05). As before, the
  outliers are all beyond 34 m, where a pair's difference is about a hundredth of a level and so is a still pair's.
- **The still-camera residue shows here too:** two captures of one view differ by 0.52 levels at 2 m with coverage on
  against 0.11 off, by 0.034 against 0.016 at 10 m, and by the same from about 28 m, where the groom is too small to
  move the frame's mean.
- This metric still bounds the whole image and not a strand; [One strand leaving](#one-strand-leaving) is the measure
  of that.

### What this says about the design

Stochastic coverage into the one layer is good enough to build on for the level of detail, which is what it was for:
the count and width mechanisms now act, a strand leaves without a trace, the strand LOD holds coverage, brightness and
outline to the noise, and it costs nothing in the rasterizer. As the final image it is a trade and not a clear win.
Dense hair looks better at every distance beyond arm's length (anti-aliased, with a true fringe). Sparse or
translucent hair carries a grain when still and turns to a noisy veil under fast camera motion, because one opaque sample a pixel
cannot hold a blend and the upscaler is given alternating depths and motions. That part is what the layered target
with a hair composite would fix (hair blended over a stable opaque frame, with its own motion), and it is the reason to
build it; the coverage arithmetic, the joint rule, the exact width scale and the coverage target carry over to it
unchanged. Until then `coverage` `off` remains for content that needs the steadier image.

Not addressed here: the vertex LOD's loss of area on curled strands, a strand wider than a pixel still has hard edges,
hair still casts no shadow (thinner hair over an unshadowed scalp reads lighter than it should), and the grooms and
scenarios were authored against the opaque form.

**Scenarios.** All five pass with coverage on (the default) and with `HAIR_COVERAGE=off`, which every hair scenario
reads and passes to `hair.lod`. With it off, the selection counters of every sampled frame are those of the runs before
coverage. One check changed: `hair_sim.cs` compares the rigid groom's rasterizer counters before and after the
simulation to one part in 10,000, and with coverage on the written and resolved pixels are random draws that differ by
a few parts in a thousand between frames of one view, so there it allows 2%.

## View-following measurements

Measured on 2026-11-27 for the second step after the proof of concept: the simulation, the guide-level pass and root
binding follow the view. Same machine, conditions and method as [POC measurements](#poc-measurements): raster mode,
DLSS at 2560x1600 in and out, the display awake, uncapped, times from the statistical profiler at a 3% half-width with
the camera held still (or turning at a steady rate, where said), `frame_seconds` 1/60, heads swaying 2 cm while
simulated. "Before" is the tree as [Partial coverage measurements](#partial-coverage-measurements) left it, measured
again in the same session; coverage is on (`white`) in both. The scripts are not in the tree.

**What changed.** Three things, which show in separate columns below:

1. *Root binding* runs after selection and writes the roots of the drawn strands and of simulated instances' guides
   (the root-binding pass, since removed: [Root frames](#root-frames)), not every root of every instance. It is one dispatch (two with
   simulation) whatever the number of grooms. The select pass works out its one root per cluster itself.
2. *Simulation* is for instances a view shows ([Following the view](#following-the-view)): the CPU tests each
   instance's bounds against the main camera's frustum every frame. An instance out of view stops after a quarter of a
   second with its shape kept, and goes on from it in the frame it comes back.
3. *The guide-level pass* was not changed: it covers the simulated instances, and those are now the ones in view. The
   guides in use were measured and marking them was not built (below).

### The crowd, before and after

[`hair_crowd.cs`](../Scripting/Scenarios/hair/hair_crowd.cs)'s crowd, 100 grooms and 1,004,000 strands, from the three
cameras of [Many grooms](#many-grooms-and-the-per-instance-dispatches). Times in ms.

| Camera | Simulation | | In view | Strands drawn | Roots bound | Simulated grooms | Guides simulated | Guides evaluated | Root binding | Simulate | Guide levels | Select | Evaluate | Raster | Resolve | Hair total |
|---|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| near: 2 m in front, looking down the grid | off | before | 70 | 293,838 | 1,004,000 | 0 | 0 | 0 | 0.67 | 0.00 | 0.00 | 0.03 | 0.53 | 0.58 | 0.13 | **1.94** |
| near: 2 m in front, looking down the grid | off | after | 70 | 293,838 | 293,838 | 0 | 0 | 0 | 0.13 | 0.00 | 0.00 | 0.03 | 0.53 | 0.58 | 0.13 | **1.40** |
| near: 2 m in front, looking down the grid | on | before | 70 | 293,838 | 1,004,000 | 48 | 3,446 | 45,706 | 0.67 | 0.93 | 1.78 | 0.04 | 1.25 | 0.59 | 0.13 | **5.39** |
| near: 2 m in front, looking down the grid | on | after | 70 | 293,838 | 320,462 | 26 | 2,006 | 24,618 | 0.16 | 0.63 | 0.96 | 0.03 | 1.26 | 0.59 | 0.13 | **3.76** |
| behind the last row, facing away | off | before | 0 | 0 | 1,004,000 | 0 | 0 | 0 | 0.67 | 0.00 | 0.00 | 0.03 | 0.02 | 0.11 | 0.05 | **0.87** |
| behind the last row, facing away | off | after | 0 | 0 | 0 | 0 | 0 | 0 | 0.02 | 0.00 | 0.00 | 0.03 | 0.02 | 0.11 | 0.05 | **0.22** |
| behind the last row, facing away | on | before | 0 | 0 | 1,004,000 | 60 | 4,032 | 57,408 | 0.67 | 0.94 | 2.22 | 0.04 | 0.02 | 0.11 | 0.05 | **4.04** |
| behind the last row, facing away | on | after | 0 | 0 | 0 | 0 | 0 | 0 | 0.02 | 0.00 | 0.00 | 0.03 | 0.02 | 0.11 | 0.05 | **0.22** |
| 52 m in front, the whole grid small | off | before | 100 | 99,004 | 1,004,000 | 0 | 0 | 0 | 0.67 | 0.00 | 0.00 | 0.03 | 0.18 | 0.15 | 0.05 | **1.08** |
| 52 m in front, the whole grid small | off | after | 100 | 99,004 | 99,004 | 0 | 0 | 0 | 0.06 | 0.00 | 0.00 | 0.03 | 0.17 | 0.15 | 0.05 | **0.47** |
| 52 m in front, the whole grid small | on | before | 100 | 99,004 | 1,004,000 | 0 | 0 | 0 | 0.67 | 0.00 | 0.00 | 0.04 | 0.18 | 0.16 | 0.05 | **1.10** |
| 52 m in front, the whole grid small | on | after | 100 | 99,004 | 99,004 | 0 | 0 | 0 | 0.07 | 0.00 | 0.00 | 0.03 | 0.18 | 0.15 | 0.05 | **0.48** |

- **With the whole crowd behind the camera, hair costs 0.22 ms, simulated or not** (it was 4.04 ms simulated and
  0.87 ms rigid). The simulate and guide-level passes record nothing. Root binding is 0.02 ms: one dispatch over the
  22,528 clusters the frame could show, each thread group of which returns at once. What is left is the floors of
  [Cost against distance](#cost-against-distance-one-groom): the select pass's 100 dispatches (0.03 ms), the
  rasterizer's clear and its dispatch (0.11 ms) and the resolve's pass over every pixel (0.05 ms).
- **Root binding follows the drawn strands:** about 0.4 ms per million roots written, over 0.02 ms. 0.13 ms for the
  near camera's 293,838 strands and 0.06 ms for the far camera's 99,004, against 0.67 ms for every root. From the far
  camera, where it was two thirds of hair's cost, hair goes from 1.08 to 0.47 ms. Skipping only the instances out of
  view would have left the far camera where it was (every groom is in view there) and the near one at about 0.47 ms
  (70 of 100 grooms in view): binding the drawn roots is what bought most of it.
- **From the near camera the simulated crowd costs 3.76 ms, from 5.39 ms.** 22 of the 48 grooms that were simulated
  were beside the camera and out of its view. The simulate pass is at its floor (0.63 ms; below), the guide-level pass
  halves with the grooms, and evaluation, the rasterizer and the resolve are unchanged, as they should be.

### The fly-through

The nine cameras of the proof of concept's fly-through (z from 2.0 to -25.5 down the aisle, looking along -z), each
held still. The claim to check was that the simulated crowd's cost falls as grooms leave the view; before, it rose.

| Camera z | In view | Strands drawn | Hair pixels | Simulated grooms, before | after | Guides simulated, before | after | Guides evaluated, before | after | Hair total, simulation off, before | after | Root binding, before | after | Simulate, before | after | Guide levels, before | after | Hair total, before | after |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 2.0 | 70 | 293,850 | 113,619 | 48 | 26 | 3,445 | 2,006 | 45,707 | 24,618 | 1.97 | 1.43 | 0.68 | 0.16 | 0.94 | 0.63 | 1.78 | 0.96 | **5.39** | **3.74** |
| -1.4 | 56 | 249,521 | 47,006 | 62 | 25 | 5,080 | 1,675 | 58,408 | 23,925 | 1.74 | 1.18 | 0.67 | 0.14 | 1.31 | 0.63 | 2.24 | 0.95 | **6.02** | **3.52** |
| -4.9 | 44 | 226,294 | 68,145 | 73 | 23 | 6,204 | 1,720 | 68,548 | 21,832 | 1.92 | 1.36 | 0.67 | 0.14 | 1.66 | 0.62 | 2.64 | 0.85 | **7.03** | **3.70** |
| -8.3 | 30 | 181,032 | 89,335 | 88 | 24 | 6,963 | 1,883 | 83,149 | 22,693 | 1.73 | 1.15 | 0.67 | 0.13 | 1.77 | 0.71 | 3.24 | 0.85 | **7.44** | **3.47** |
| -11.8 | 18 | 117,283 | 40,716 | 97 | 18 | 7,527 | 1,268 | 91,801 | 17,164 | 1.49 | 0.91 | 0.67 | 0.10 | 1.71 | 0.63 | 3.54 | 0.74 | **7.33** | **2.88** |
| -15.2 | 10 | 74,481 | 59,926 | 99 | 10 | 7,852 | 939 | 93,524 | 9,301 | 1.56 | 0.93 | 0.67 | 0.07 | 1.81 | 0.61 | 3.60 | 0.42 | **7.31** | **2.32** |
| -18.6 | 4 | 29,408 | 14,767 | 97 | 4 | 7,405 | 395 | 91,923 | 3,701 | 1.08 | 0.44 | 0.67 | 0.04 | 1.82 | 0.59 | 3.54 | 0.21 | **6.57** | **1.37** |
| -22.1 | 0 | 0 | 0 | 84 | 0 | 6,646 | 0 | 79,370 | 0 | 0.88 | 0.22 | 0.67 | 0.02 | 1.46 | 0.00 | 3.08 | 0.00 | **5.43** | **0.22** |
| -25.5 | 0 | 0 | 0 | 72 | 0 | 4,801 | 0 | 68,927 | 0 | 0.88 | 0.22 | 0.67 | 0.02 | 1.19 | 0.00 | 2.66 | 0.00 | **4.74** | **0.22** |

Before, hair went from 5.4 to 7.4 ms while the grooms in view went from 70 to 10, and was still 4.7 ms with none in
view. Now it goes from 3.7 to 2.3 ms over the same cameras, 1.4 ms with four grooms in view and 0.22 ms with none. The
simulated grooms are the ones in view that are near enough (26 of 70 at the first camera; from z = -11.8 every groom
in view is). The simulate pass does not fall with them: it is 0.6 to 0.7 ms from 26 grooms down to 4, its floor.

### Turning in place

The camera in the middle of the crowd (z = -11.25), still and then turning about the vertical at a steady rate. The
profiler's samples are spread over the turn; the counts are the range over six readings along it.

| Camera | Simulation | | In view | Simulated grooms | Guides simulated | Guides evaluated | Root binding | Simulate | Guide levels | Evaluate | Hair total |
|---|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| still | on | before | 18 to 19 | 97 | 7,415 | 91,913 | 0.66 | 2.04 | 4.11 | 0.91 | **8.14** |
| still | on | after | 18 to 19 | 21 | 1,403 | 20,101 | 0.10 | 0.63 | 0.82 | 0.91 | **2.89** |
| still | off | before | 19 | 0 | 0 | 0 | 0.66 | 0.00 | 0.00 | 0.33 | **1.43** |
| still | off | after | 19 | 0 | 0 | 0 | 0.08 | 0.00 | 0.00 | 0.33 | **0.83** |
| turning 0.5 degrees a frame | on | before | 19 to 23 | 97 | 7,415 | 91,913 | 0.66 | 2.04 | 4.11 | 1.10 | **8.47** |
| turning 0.5 degrees a frame | on | after | 19 to 23 | 21 to 23 | 1,625 to 1,781 | 19,879 to 21,884 | 0.11 | 0.77 | 0.86 | 1.12 | **3.42** |
| 2 degrees a frame | on | before | 20 to 22 | 97 | 7,415 | 91,913 | 0.66 | 2.05 | 4.12 | 1.16 | **8.51** |
| 2 degrees a frame | on | after | 19 to 23 | 26 to 30 | 1,931 to 2,281 | 24,692 to 28,439 | 0.12 | 0.91 | 1.09 | 1.09 | **3.74** |
| 2 degrees a frame | off | before | 19 to 24 | 0 | 0 | 0 | 0.66 | 0.00 | 0.00 | 0.42 | **1.63** |
| 2 degrees a frame | off | after | 19 to 24 | 0 | 0 | 0 | 0.09 | 0.00 | 0.00 | 0.41 | **1.02** |
| 6 degrees a frame | on | before | 19 to 23 | 97 | 7,415 | 91,913 | 0.66 | 2.04 | 4.12 | 1.15 | **8.50** |
| 6 degrees a frame | on | after | 20 to 23 | 42 to 43 | 2,919 to 3,037 | 40,089 to 41,085 | 0.12 | 1.13 | 1.61 | 1.11 | **4.51** |

Before, 97 grooms were simulated wherever the camera looked: 8.1 to 8.5 ms. Now a still camera simulates the 21 it
sees, 2.9 ms. Turning costs more the faster it is: a groom stays simulated for a quarter of a second after it leaves
the view (`lod_view_grace_seconds`), and one that enters starts at the level it stopped at and takes up to a second
to climb to its own, during which its other guides are evaluated. At 6 degrees a frame (a full turn a second at 60
frames a second) 42 grooms are simulated for 20 to 23 in view, and hair is 4.5 ms: still about half of what it was.

### Entering and leaving the view

A scripted run at a fixed 1/60 s frame, with the crowd's grooms given strands four times as wide (0.35 to 0.18 mm, so
that they read as hair with coverage on) and the camera 0.9 m in front of one head, facing away from it, between two
rows. After six seconds: a turn of 180 degrees in six frames (30 degrees a frame) and back, the same in one frame (a
cut) and back, the same at 3 degrees a frame and back, two full turns at 2 degrees a frame and three at 6. Then, for
comparison, the first turn again with `lod_settle_seconds` 0 after a reset, so that the grooms behind the camera have
no kept shape and start from their rigid pose when the camera reaches them. Every frame's counters and every
instance's metrics were recorded: 2,772 frames.

- **The CPU's view test and the GPU's selection agree.** In no frame was a strand drawn of a groom the CPU had left
  unsimulated for being out of view (`unseen_strands_drawn`), in no frame was a strand drawn or a guide simulated or
  evaluated with a root frame not written that frame (`stale_roots_drawn`, `stale_roots`). That includes the cut and
  the turns at 30 degrees a frame.
- **Every groom that entered did so from its kept shape, in the frame it entered.** 44 grooms started over the six
  frames of the first turn and 19 in the one frame of the cut; none from its rigid pose, though none of them had been
  in view before (they had settled unseen in the first second and a half). In the comparison run the same 44 started
  from the rigid pose.
- **No settle.** For the 19 grooms that came into view and stayed there, the mean distance of a groom's guides from
  their rigid pose, which is 0 on the rigid pose and 13 to 19 mm settled:

  | | At entry | 1.5 s later | Largest change in the first second | Its range over the next 2 s | Peak of the guides' mean speed, first half second | Next 2 s |
  |---|---:|---:|---:|---:|---:|---:|
  | kept shape, turn at 30 degrees a frame | 17.06 mm | 17.11 mm | 0.32 mm (0.54 at most) | 0.22 mm (0.65) | 21 mm/s (88) | 104 mm/s (113) |
  | kept shape, cut | 17.10 mm | 17.13 mm | 0.23 mm (0.51) | 0.20 mm (0.35) | 83 mm/s (92) | 108 mm/s (118) |
  | kept shape, turn at 3 degrees a frame | 17.14 mm | 17.13 mm | 0.29 mm (0.72) | 0.14 mm (0.24) | 95 mm/s (128) | 95 mm/s (99) |
  | rigid pose (the comparison) | 0.00 mm | 17.01 mm | 22.72 mm (25.08) | 2.62 mm (2.74) | 278 mm/s (296) | 87 mm/s (89) |

  (Medians over the grooms, the largest in brackets.) A groom that enters with its kept shape is within a third of a
  millimetre of where it will be, and what it does in its first second is what it does in any other: the sway. From
  the rigid pose it travels 23 mm in that second, at three times the speed of the sway.
- **No jump.** The discontinuity measure of [Simulation LOD](#simulation-lod): the furthest any guide of a groom moves
  in one frame, relative to its root, in the groom's first half second in view against the two seconds after. Kept
  shape: 1.2 mm against 4.4 mm at the median over the grooms for the turn at 30 degrees a frame (24.0 against 29.9 mm
  for the worst groom), 3.7 against 5.4 mm for the cut (14.7 against 16.6), 5.1 against 4.0 mm at 3 degrees a frame
  (15.7 against 16.4), 4.0 against 4.2 mm turning at 6 degrees a frame (12.4 against 16.7). From the rigid pose: 10.4
  against 5.3 mm (31.4 against 32.0). The first frame itself has no motion to measure, because nothing of the groom
  was drawn in the frame before.
- **The nearest groom** (0.9 m away, its bounds three quarters of the view's height) entered the first time at level
  1, because unseen it had settled with level 0 alone, and reached its own level, 2.7, in 0.9 s by ordinary promotions:
  for that long its other guides follow the 64 of level 0, which is the look of a lower simulation level and not a
  pop. When the camera turned away it stayed simulated for a quarter of a second, in which its level fell by half a
  level, and on the cut it entered at 2.2 with 434 guides going on from their own kept shape.
- **The captures** (the frame before the turn, each of its six frames, each of the next twelve, and three later ones;
  the simulation and the heads held still while each was written). With the kept shape the near groom is, in its
  first whole frame on screen, a head of hair hanging straight down at the sides with a ragged fringe below, and it is
  that in every later capture: the outline does not move from one to the next, and the sway shows only in the last
  ones. From the rigid pose its first frame is visibly wider at the bottom, the sides standing off the head as the
  groom was generated; over the next dozen frames they draw in, and at a third and two thirds of a second they have
  swung out again past where they end up: the settle, seen. In both runs the first frame after the turn is grainy
  along one side of the groom for that frame, which is the upscaler without history after a turn of 30 degrees and not
  the hair.

What remains visible: a groom that starts in view with no kept shape (attached in view, the simulation turned on, a
reset) settles in view as before; a groom whose head turned far while it was out of view starts from a shape that is
wrong by that turn; and a groom that enters has lost its motion, which with these gentle sways cannot be seen and
under a wind would show as hair that takes a moment to start moving.

### Guides in use

Point 2 of this step: how many of the guides the guide-level pass evaluates does a drawn strand depend on, directly or
through a guide evaluated from it? From a frame's selection and the groom data (`hair.dump`), with the automatic levels.
One groom alone in view at a distance, the same half out of the side of the view, and the crowd. "Share of its roots"
is drawn strands over the strands of the grooms that draw any: what root binding now writes over what an
instance-level skip would.

| Groom, view | Strands drawn | Share of its roots | Simulation level | Guides the solver owns | Guides evaluated | Evaluated guides a drawn strand depends on | Share of all guides in use |
|---|---:|---:|---:|---:|---:|---:|---:|
| crowd groom (10,000 strands, 1,024 guides), 0.8 m | 10,000 | 100% | 2.84 | 902 | 122 | 122 (100.0%) | 100.0% |
| crowd groom (10,000 strands, 1,024 guides), 1.6 m | 10,000 | 100% | 2.18 | 393 | 631 | 631 (100.0%) | 100.0% |
| crowd groom (10,000 strands, 1,024 guides), 3.2 m | 10,000 | 100% | 1.51 | 180 | 844 | 844 (100.0%) | 100.0% |
| crowd groom (10,000 strands, 1,024 guides), 6.4 m | 8,688 | 87% | 0.88 | 64 | 960 | 960 (100.0%) | 100.0% |
| crowd groom (10,000 strands, 1,024 guides), 12.8 m | 4,870 | 49% | 0.40 | 64 | 960 | 960 (100.0%) | 100.0% |
| crowd groom (10,000 strands, 1,024 guides), 25.6 m | 2,524 | 25% | off | | | | |
| crowd groom (10,000 strands, 1,024 guides), 0.8 m, half out of view | 3,986 | 40% | 1.82 | 227 | 797 | 379 (47.6%) | 49.2% |
| crowd groom (10,000 strands, 1,024 guides), 3.2 m, half out of view | 4,612 | 46% | 1.00 | 64 | 960 | 529 (55.1%) | 56.3% |
| 30,000 strands, 4,096 guides, 0.8 m | 30,000 | 100% | 3.75 | 3,335 | 761 | 761 (100.0%) | 100.0% |
| 30,000 strands, 4,096 guides, 1.6 m | 30,000 | 100% | 2.75 | 833 | 3,263 | 3,263 (100.0%) | 100.0% |
| 30,000 strands, 4,096 guides, 3.2 m | 29,550 | 98% | 1.75 | 218 | 3,878 | 3,878 (100.0%) | 100.0% |
| 30,000 strands, 4,096 guides, 6.4 m | 18,763 | 63% | 0.88 | 64 | 4,032 | 4,032 (100.0%) | 100.0% |
| 30,000 strands, 4,096 guides, 12.8 m | 9,712 | 32% | 0.39 | 64 | 4,032 | 4,032 (100.0%) | 100.0% |
| 30,000 strands, 4,096 guides, 25.6 m | 4,979 | 17% | off | | | | |
| 30,000 strands, 4,096 guides, 0.8 m, half out of view | 11,310 | 38% | 2.30 | 495 | 3,601 | 1,570 (43.6%) | 44.7% |
| 30,000 strands, 4,096 guides, 3.2 m, half out of view | 13,418 | 45% | 1.00 | 64 | 4,032 | 2,117 (52.5%) | 52.9% |
| 4,000 strands, 4,000 guides, 0.8 m | 4,000 | 100% | 3.74 | 3,246 | 754 | 754 (100.0%) | 100.0% |
| 4,000 strands, 4,000 guides, 1.6 m | 4,000 | 100% | 2.74 | 833 | 3,167 | 3,167 (100.0%) | 100.0% |
| 4,000 strands, 4,000 guides, 3.2 m | 4,000 | 100% | 1.74 | 218 | 3,782 | 3,782 (100.0%) | 100.0% |
| 4,000 strands, 4,000 guides, 6.4 m | 3,939 | 98% | 0.87 | 64 | 3,936 | 3,875 (98.5%) | 98.5% |
| 4,000 strands, 4,000 guides, 12.8 m | 2,527 | 63% | 0.39 | 64 | 3,936 | 2,463 (62.6%) | 63.2% |
| 4,000 strands, 4,000 guides, 25.6 m | 1,340 | 34% | off | | | | |
| 4,000 strands, 4,000 guides, 0.8 m, half out of view | 2,189 | 55% | 2.48 | 631 | 3,369 | 1,867 (55.4%) | 56.2% |
| 4,000 strands, 4,000 guides, 3.2 m, half out of view | 1,813 | 45% | 1.00 | 64 | 3,936 | 1,833 (46.6%) | 46.9% |
| crowd near | 293,838 | 42% | up to 1.80 | 2,006 | 24,618 | 22,698 (92.2%) | 92.3% |
| crowd far | 99,004 | 10% | off | | | | |
| crowd fly z=-4.9 | 226,509 | 51% | up to 1.60 | 1,720 | 21,832 | 21,805 (99.9%) | 99.9% |
| crowd fly z=-11.75 | 117,206 | 67% | up to 1.33 | 1,266 | 17,166 | 16,337 (95.2%) | 95.3% |
| crowd fly z=-18.6 | 29,439 | 67% | up to 1.25 | 391 | 3,705 | 2,585 (69.8%) | 70.4% |

- **A groom wholly in view uses every guide wherever it is simulated**, while its guides are a small share of its
  strands (a tenth for the crowd's grooms, a seventh for the 30,000-strand one). Guides are the lowest ranks, the
  strand LOD drops the highest, and a groom stops being simulated (coverage 0.03, between 18 and 25.6 m here) long
  before the LOD is down to its guides. Marking would save nothing there.
- **It would save on a groom with as many guides as strands:** the guides the LOD does not draw, from 2% at 6.4 m to
  53% at 18 m, all in the range where only level 0 is simulated. That is about 0.08 ms for 2,000 guides, on a kind of
  groom nothing here uses.
- **It would save about half on a groom half out of view.** The level is already lower there (the visible part's),
  and it is the solver's guides that the level drops, not the evaluated ones.
- **In the crowd** the evaluated guides in use are 92% from the near camera, 99.9% and 95% along the fly-through, and
  70% where four grooms straddle the edge of the view. On the near camera's 0.96 ms that would be 0.08 ms.

So per-guide marking was not built: the per-instance gate is what there was to gain. The same numbers are the case
for binding only the drawn roots: the drawn strands are 42% to 67% of the roots of the grooms in view from the crowd's
cameras, and 10% from the far one.

### What each pass's cost follows now

| Pass | Follows on-screen hair? | What its cost follows, as measured |
|---|---|---|
| `Hair::RootBinding` | Yes | The roots written: the drawn strands, plus every guide of the simulated grooms. About 0.4 ms per million, over 0.02 ms for a dispatch as wide as the clusters that could be visible. |
| `Hair::Simulate` | Yes, over a floor | The grooms in view that are near enough, and for a quarter of a second those that just left it. 0.6 to 0.7 ms from 4 simulated grooms to 26, 1.1 ms for 42 (turning fast): the floor of one thread's serial loop, as before. Nothing when no simulated groom is in view. |
| `Hair::GuideLevels` | Mostly | Every guide of those grooms that the solver does not own: about 0.04 ms per thousand (0.96 ms for 24,618, 0.21 ms for 3,701). A groom partly in view has all its guides evaluated. |
| `Hair::Select` | No, and it does not matter | Every cluster of every attached groom: 0.03 ms for 22,528, in 100 dispatches. |
| `Hair::Evaluate`, `Hair::Raster`, `Hair::Resolve` | As before | Unchanged by this step. |

What does not follow the view:

- **The simulate pass's floor**, 0.6 ms as soon as one groom with 33-point guides is simulated.
- **Visibility is the frustum's.** A groom behind a wall, or one of the crowd wholly behind others, is simulated and
  its roots are bound. There is no occlusion test in selection either.
- **The quarter second after leaving, and the climb after entering**, which is what a fast turn costs (above).
- **Settling unseen:** a groom that comes near out of view is simulated at level 0 alone for a second and a half,
  once. In the run above, turning the simulation on in the middle of the crowd simulated 95 grooms at first and the
  20 in view (and near enough) from a second and a half on.
- **The floors of the passes that draw**: 0.2 ms with no hair in view at all, and the select pass over every cluster.
- **Memory.** Root frame rows and guide state rows are still held for every instance (302 MB for the crowd). A groom
  out of view now needs neither its root frames nor, but for the shape it keeps, its guide state.

(Both were done next: [On-demand memory measurements](#on-demand-memory-measurements).) For whoever allocates those on demand: root frames are written afresh every frame for exactly the roots the frame
uses, so nothing in them needs keeping, and the three readers (simulate, guide levels, evaluate) could as well work a
root's frame out as the select pass now does. Guide state is live only while an instance is simulated; the one thing
kept across a stop is the shape (`simStateValid` on the CPU, `HAIR_SIM_FLAG_KEEP_SHAPE` on the GPU). Freeing an
instance's rows means clearing that flag, and the instance then starts from its rigid pose, or settles unseen again if
it is near.

**Scenarios.** All five pass with coverage on and with `HAIR_COVERAGE=off`. Four checks changed with this step:

- `hair_single.cs` expected two root-binding dispatches a frame (one per instance) and now expects one, and checks
  that a root frame is written for every drawn strand and for no other, none of them stale.
- `hair_single.cs` forces every strand to be drawn while the self-check runs: the check samples roots across each
  groom, and root frames now exist for drawn strands only. The self-check itself skips a sampled root that was not
  written.
- `hair_crowd.cs` also checks that facing away no root frame is written and no groom is simulated, and that in no
  frame is a strand drawn with a stale root frame or from a groom left unsimulated for being out of view.
- `hair_sim.cs` and `hair_sim_lod.cs` also check that their grooms were in view in every frame whose metrics they
  read. They were, in every phase, so both exercise the solver and the levels as before.

`hair_sim_lod.cs` failed once in ten runs on "dollying away, the level never rises"; the other nine passed, and the
cause was not found (on that dolly the level comes from the coverage alone, as before this step). The check now names
the two samples when it fails.

## On-demand memory measurements

Measured on 2026-11-27 for the third step after the proof of concept: per-instance hair memory follows what is in use.
Same machine, conditions and method as [View-following measurements](#view-following-measurements): raster mode, DLSS
at 2560x1600 in and out, the display awake, uncapped, times from the statistical profiler at a 3% half-width with the
camera held still (or turning at a steady rate, where said), `frame_seconds` 1/60, heads swaying 2 cm while simulated,
coverage on (`white`). "Before" is the tree as that section left it, measured again in the same session. The scripts
are not in the tree.

**What changed.**

1. *No root-frame buffer and no root-binding pass.* Every pass works out the root frames it needs
   ([Root frames](#root-frames)). `Hair.RootFrames` (1,048,576 rows, 96 MB, a row per strand of every instance) is gone.
2. *Guide state is lent* to the instances that are simulated or keep a shape, out of one buffer, and taken back by
   stated rules ([Guide rows](#guide-rows)). An instance used to own rows for every guide point from `hair.attach` on,
   and an instance that did not fit was refused.
3. *Capacities.* `Hair.GuidePoints` went from 4,194,304 rows to 2,097,152. The pooled buffers are 417.1 MB, from
   672.7 MB: 96 MB of root frames and 160 MB of guide state less, 0.4 MB of self-check buffers more.

### Memory against the view

[`hair_crowd.cs`](../Scripting/Scenarios/hair/hair_crowd.cs)'s crowd, 100 grooms of 1,024 guides, 1,004,000 strands.
Before, the per-instance state was 302.1 MB wherever the camera was and whether or not anything was simulated (91.9 MB
of root frames, 210.2 MB of guide state). Now it is the guide rows lent out, in MB:

| Camera | Simulation | Before | Now in use | of which simulated now | of which kept shapes | Grooms holding rows (simulated + kept) |
|---|---|---:|---:|---:|---:|---:|
| near: 2 m in front, looking down the grid | off | 302.1 | 0.0 | 0.0 | 0.0 | 0 |
| near: 2 m in front, looking down the grid | on | 302.1 | 99.9 | 52.4 | 47.6 | 26 + 22 |
| behind the last row, facing away | off | 302.1 | 0.0 | 0.0 | 0.0 | 0 |
| behind the last row, facing away | on | 302.1 | 88.1 | 0.0 | 88.1 | 0 + 42 |
| 52 m in front, the whole grid small | either | 302.1 | 0.0 | 0.0 | 0.0 | 0 |

Along the fly-through (the nine cameras of the earlier sections, each held still, simulation on), and turning in place
in the middle of the crowd (z = -11.25; ranges over six readings along the turn):

| Camera | In view | Simulated grooms | Guide rows simulated now (MB) | In use (MB) | Grooms holding rows (simulated + kept) | Unsettled |
|---|---:|---:|---:|---:|---:|---:|
| fly-through, z = 2.0 | 70 | 26 | 52.4 | 99.9 | 26 + 22 | 0 |
| z = -1.4 | 56 | 25 | 51.6 | 128.7 | 25 + 37 | 0 |
| z = -4.9 | 44 | 23 | 46.5 | 149.7 | 23 + 50 | 0 |
| z = -8.3 | 30 | 24 | 47.2 | 157.4 | 24 + 52 | 5 |
| z = -11.8 | 18 | 18 | 40.9 | 158.2 | 18 + 59 | 8 |
| z = -15.2 | 10 | 10 | 22.1 | 158.2 | 10 + 67 | 7 |
| z = -18.6 | 4 | 4 | 6.6 | 154.1 | 4 + 70 | 0 |
| z = -22.1 | 0 | 0 | 0.0 | 115.0 | 0 + 56 | 0 |
| z = -25.5 | 0 | 0 | 0.0 | 88.1 | 0 + 42 | 0 |
| in the middle, still | 18 to 19 | 22 | 47.6 | 158.9 | 78 | 17 |
| turning 0.5 degrees a frame | 20 to 24 | 21 to 24 | 43.1 to 48.3 | 156.7 to 158.2 | 75 to 77 | 0 to 4 |
| turning 2 degrees a frame | 19 to 24 | 26 to 30 | 56.8 to 63.8 | 156.7 to 158.2 | 75 to 77 | 0 |
| turning 6 degrees a frame | 21 to 22 | 37 to 40 | 79.6 to 83.0 | 156.7 to 158.2 | 75 to 77 | 0 |

With the simulation off no rows are lent at any camera. "Unsettled" is the grooms out of view that would settle unseen
and found no free rows.

- **The rows of grooms simulated now follow the view**: 52 MB for the 26 simulated from the near camera, 7 MB for four,
  nothing with none in view or none near enough, 83 MB turning at a full turn a second (40 simulated: the ones in view,
  the ones in their quarter second of grace, and the ones still climbing).
- **The rest of what is in use is kept shapes**, and that follows the grooms *near enough to simulate*, seen or not:
  88 MB facing away from the grid with 42 grooms near enough behind the camera, nothing from 52 m where none is. That
  is what [Following the view](#following-the-view) asks for, so that a turn finds settled hair, and it is the larger
  share: the kept shapes fill the buffer wherever more grooms are near than it holds. In the middle of the crowd 95
  grooms are near enough and the buffer holds 78 of them (159 MB of 160): 17 of the smallest are left unsettled, and
  enter from their rigid pose.
- **Capacity against the working set.** The most rows simulated at once over all of this is 1,087,416 (83 MB); the
  buffer is 1.9 times that. At the old size (320 MB) every groom's rows fitted, so every groom near enough kept a
  shape everywhere in this crowd; at this one the crowd's middle is over capacity by the 17. Halving it again
  (1,048,576 rows) would leave the fastest turn 4% short of rows for the grooms in view.
- **The other buffers** as the crowd used them at most, of their capacity: the strand pool 74.9 of 128 MB and its
  segment ids 9.4 of 16; the groom points 7.9 of 64; strands and root bindings 4.9 of 32; visible clusters 0.7 of 2;
  the rest 0.2 MB or less each, of 15 MB in all, 5 of it the probe buffer. `hair.stats` gives these per buffer.

**The same crowd built with the builder's default 4,096 guides.** A 33-point groom then needs 135,168 guide rows
(10.3 MB) and the straight one 38,992 (3.0 MB); the hundred would need 848 MB of guide state at once.
Before this step `hair.attach` would have refused the crowd after 37 grooms or so, at 320 MB. Now all 100 attach, and the buffer
admits the grooms it has rows for:

| Camera | In view | Simulated grooms | Starved (in view, rigid) | Guide rows in use (MB) | Grooms holding rows (simulated + kept) | Hair total (ms) |
|---|---:|---:|---:|---:|---:|---:|
| near, simulation off | 70 | 0 | 0 | 0.0 | 0 | 1.23 |
| near | 70 | 21 | 5 | 157.9 | 21 + 0 | 5.78 |
| facing away | 0 | 0 | 0 | 154.9 | 0 + 20 | 0.21 |
| far | 100 | 0 | 0 | 0.0 | 0 | 0.39 |
| fly-through, z = -4.9 | 44 | 20 | 3 | 157.9 | 20 + 1 | 5.75 |
| z = -11.8 | 18 | 16 | 2 | 143.0 | 16 + 0 | 4.87 |
| z = -15.2 | 10 | 10 | 0 | 146.0 | 10 + 7 | 3.70 |
| z = -18.6 | 4 | 4 | 0 | 146.0 | 4 + 13 | 1.75 |
| in the middle, still | 18 to 19 | 18 | 3 | 148.9 | 18 + 0 | 4.81 |
| turning 2 degrees a frame | 19 to 22 | 17 to 19 | 1 to 4 | 148.9 to 154.9 | 18 to 20 | 5.49 |
| turning 6 degrees a frame | 21 to 22 | 17 to 20 | 1 to 4 | 146.0 to 154.9 | 17 to 20 | 5.47 |

- **The buffer holds 17 to 21 such grooms**, and in this crowd more than that are in view and near enough from the
  first seven fly-through cameras and in the middle: 1 to 5 grooms, the smallest on screen that asked, follow rigidly,
  and are counted. From z = -15.2 on every groom in view is simulated and what is left holds kept shapes. The
  invariant counters were 0 at every station.
- **Turning over capacity is churn**: by the end of the 6-degrees-a-frame station 1,804 ranges had been taken back and
  874 times a groom had started to starve. Every groom that enters takes the rows of one that left, starts from its
  rigid pose, and no shape is ever kept. It is bounded (17 to 20 simulated, as when still) and nothing breaks, but
  the hair that is simulated is settling most of the time.
- **Hair costs 5.8 ms from the near camera, against 3.5 ms with 1,024 guides**, for about the same simulated guides
  (2,028 against 2,006): the guide-level pass evaluates 84,000 guides instead of 24,600. Those evaluated guides are
  also what the rows are spent on: 98% of the rows lent hold guides the solver does not own.

### Root frames worked out where they are read

The cost of the choice, against the root-binding pass of the step before. Only the four passes that touch root frames
are shown; the others did not change. Times in ms.

| Camera | Simulation | Roots the frame uses | Root binding, before | Evaluate, before | now | Simulate, before | now | Guide levels, before | now | The four, before | now |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| near | off | 293,838 | 0.13 | 0.52 | 0.48 | | | | | 0.65 | 0.48 |
| near | on | 320,462 | 0.16 | 1.25 | 1.19 | 0.63 | 0.63 | 0.96 | 0.92 | 3.00 | 2.75 |
| facing away | either | 0 | 0.02 | 0.02 | 0.02 | | | | | 0.04 | 0.02 |
| far | off | 99,004 | 0.06 | 0.17 | 0.15 | | | | | 0.23 | 0.15 |
| fly-through, z = -4.9 | on | 250,323 | 0.14 | 1.43 | 1.38 | 0.62 | 0.62 | 0.85 | 0.81 | 3.04 | 2.82 |
| fly-through, z = -11.8 | on | 135,640 | 0.10 | 0.94 | 0.92 | 0.63 | 0.63 | 0.74 | 0.72 | 2.41 | 2.26 |
| fly-through, z = -18.6 | on | 33,629 | 0.05 | 0.24 | 0.23 | 0.59 | 0.60 | 0.21 | 0.21 | 1.08 | 1.04 |

- **Working a root's frame out costs less than reading its row.** The pass is gone (0.02 to 0.16 ms), and each of its
  three readers got faster or stayed where it was: a rigid or bone-attached root's frame is two matrix products of
  data the thread already has, against a 96-byte row from a buffer of a million. The crowd's hair is 3.49 ms from the
  near camera with the simulation on, from 3.75 ms, and 1.22 ms with it off, from 1.39 ms.
- So the per-frame buffer sized by the roots used, the other candidate, was not built: it could only add a pass and a
  read back.
- **Not measured: roots that follow their own joints** (`per_root`). There a root's frame is a blend of up to four
  bone matrices, twice (this frame's and the previous), in each reader, where the pass did it once. No groom here
  binds that way ([Attachment](#attachment) says why).

**The invariant checks' cost.** The first build checked, in the guide-level pass, that each parent of an evaluated
guide carried this frame's stamp: three more row reads a guide. That alone cost 0.14 ms from the near camera
(`Hair::GuideLevels` 1.06 ms with it, 0.92 without, 0.96 before this step). It was replaced by the check on a guide's
own rows, which the two passes read anyway; the evaluate pass's check of the guides a drawn strand reads is in the
figures above.

### Turning in place: time

| Camera | Simulation | | In view | Simulated grooms | Root binding | Simulate | Guide levels | Evaluate | Hair total |
|---|---|---|---:|---:|---:|---:|---:|---:|---:|
| still | on | before | 19 | 22 | 0.10 | 0.63 | 0.87 | 0.90 | **2.94** |
| still | on | now | 18 to 19 | 22 | none | 0.63 | 0.84 | 0.88 | **2.78** |
| still | off | before | 19 | 0 | 0.08 | 0.00 | 0.00 | 0.32 | **0.83** |
| still | off | now | 19 | 0 | none | 0.00 | 0.00 | 0.33 | **0.75** |
| turning 0.5 degrees a frame | on | before | 19 to 23 | 22 to 24 | 0.11 | 0.77 | 0.86 | 1.08 | **3.39** |
| turning 0.5 degrees a frame | on | now | 20 to 24 | 21 to 24 | none | 0.85 | 0.80 | 1.01 | **3.21** |
| 2 degrees a frame | on | before | 19 to 23 | 26 to 29 | 0.11 | 0.92 | 1.07 | 1.09 | **3.75** |
| 2 degrees a frame | on | now | 19 to 24 | 26 to 30 | none | 1.00 | 1.00 | 1.07 | **3.62** |
| 6 degrees a frame | on | before | 21 to 22 | 42 to 44 | 0.12 | 1.12 | 1.61 | 1.11 | **4.50** |
| 6 degrees a frame | on | now | 21 to 22 | 37 to 40 | none | 1.05 | 1.40 | 1.07 | **4.05** |

The middle of the crowd is where the buffer is full, so this is the lending under pressure: over the three turning
stations 23, 95 and 417 ranges were taken back for grooms entering the view (up to the last reading of each station;
at 6 degrees a frame about one a frame), all from the smallest grooms out of view,
and no groom in view went without rows. At 6 degrees a frame fewer grooms are simulated than before (37 to 40 against
42 to 44): a small groom that has just left the view is the first to lose its rows, and with them its quarter second
of grace.

**Taking the oldest shape first thrashed here.** That was the first build's rule, measured in the same way: turning
at 2 degrees a frame 47 to 48 grooms were simulated (26 to 29 before this step) and hair cost 4.84 ms (3.75); at 6
degrees a frame 73 to 74 grooms (42 to 44), 6.43 ms (4.50), with 1,468 evictions by the end of that station.
[Guide rows](#guide-rows) says why: in a turn the oldest shape is the next groom the camera comes to.

### Rows taken back, and what an entry then looks like

The scripted turn test of [Entering and leaving the view](#entering-and-leaving-the-view), again: the crowd with
strands four times as wide, the camera in its middle 0.9 m from one head, a fixed 1/60 s frame, turns of 180 degrees in
six frames and back, every frame's counters, every instance's metrics and the lending of guide rows recorded (3,272
frames). Four regimes in turn:

| Regime | Budget (rows) | Rows in use (MB) | Grooms holding rows | Entries from a kept shape / from the rigid pose, per turn | Evictions in the turn | Starved in view |
|---|---:|---:|---:|---:|---:|---:|
| defaults (the buffer, full) | 2,097,152 | 157 to 159 | 76 to 78 | 35 / 11 | 9 | 0 |
| budget just above the grooms in view | 571,696 | 41 to 43 | 20 to 21 | 0 / 44 | 36 | 0 to 1 |
| `guide_keep_seconds` 2, after 4 s | 2,097,152 | 41 at the start of the turn | 20 | 0 / 44 | 0 (75 by age before it) | 0 |
| budget far below the grooms in view | 250,000 | 18 | 10 | 0 / 23 | 18 | 8 to 11 |

- **The invariants stayed 0 in all 3,272 frames**: no drawn strand read guide rows that were not written that frame
  for its groom (`stale_guides_drawn`), no guide went on from rows that were not its own of the frame before
  (`stale_guides`), no strand was drawn of a groom left out for being out of view (`unseen_strands_drawn`).
- **Rows are reused.** Of 656 ranges lent in the run, 555 lay over rows another groom had held before. The most rows
  ever lent at once was 2,087,712 of 2,097,152.
- **A groom that kept its shape enters as before this step; one that lost it settles in view.** For the grooms that
  came into view and stayed, the mean distance of a groom's guides from their rigid pose (medians over the grooms, the
  largest in brackets):

  | Entry | Grooms | At entry | 1.5 s later | Largest change in the first second | Its range over the next 2 s | Largest motion of a guide in a frame, first half second | Next 2 s | Peak of the guides' mean speed, first half second | Next 2 s |
  |---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
  | kept shape (defaults) | 15 | 17.06 mm | 17.11 mm | 0.35 mm (0.58) | 0.24 mm (0.69) | 1.7 mm (26.1) | 5.4 mm (30.0) | 32 mm/s (87) | 107 mm/s (120) |
  | rigid: never settled, the buffer was full (defaults) | 4 | 0.00 mm | 18.13 mm | 23.90 mm (25.08) | 2.74 mm (2.82) | 10.5 mm (11.2) | 11.6 mm (17.7) | 286 mm/s (294) | 112 mm/s (120) |
  | rigid: evicted by the budget | 19 | 0.00 mm | 16.98 mm | 22.72 mm (25.08) | 2.64 mm (2.85) | 9.8 mm (32.0) | 6.3 mm (29.1) | 278 mm/s (296) | 108 mm/s (117) |
  | rigid: evicted by age | 19 | 0.00 mm | 16.98 mm | 22.67 mm (25.14) | 2.60 mm (2.70) | 12.3 mm (22.6) | 5.9 mm (29.3) | 289 mm/s (318) | 99 mm/s (100) |

  An evicted groom's entry is the step before's "rigid pose" comparison to the millimetre: it travels 23 mm in its
  first second, at three times the speed of the sway, where a kept shape moves a third of a millimetre. Eviction costs
  exactly the seamless entry, for that groom, once.
- **At the defaults the entries from the rigid pose are the smallest grooms.** The four that stayed in view had a
  coverage of 0.05 (the groom's bounds are 80 pixels tall, and its settle a few pixels); the nearest groom,
  coverage 0.75, entered from its kept shape. Before this step all 44 entered from kept shapes, with a buffer twice
  the size.
- **The captures** of the turn under the small budget (the frame the turn ends and the twelve after it, the nearest
  groom): in its first frame the hair stands off the head as the groom was generated, wide at the bottom; over the
  next dozen frames it draws in. With the kept shape the same frames show the outline it has in every later one.

### More grooms in view than rows

With a budget of 250,000 rows (the last regime above) 19 to 22 grooms in view ask to be simulated and 10 get rows.

- The 10 are the largest on screen at the moment the rows were handed out; the others follow their roots rigidly,
  `starved` in their metrics, 8 to 11 of them at any time (`starved_instances`), and ask again every frame.
  `allocation_failures` counted 10 when the budget was set, 21 more over a turn of 180 degrees and 78 over half a
  spin: one each time a groom starts to starve.
- Turning, a groom that enters takes the rows of one that left (18 evictions in six frames) or starves; a groom in
  view never loses its rows to another. Spinning at 2 degrees a frame 10 to 13 are simulated and 6 to 15 starved.
- The counters stay 0 throughout: a starved groom is drawn exactly as with the simulation off, and reads no guide row.
- With the budget lifted every starved groom has rows within a frame and starts from its rigid pose, in view.
- The same happens at the buffer's own size with no budget: every guide of every groom forced (`lod_force_level` 8)
  asks for 2,754,576 rows of 2,097,152; in the debug-layer session 79 grooms were simulated and 21 starved.

### What still does not follow the view

| | Size | Why |
|---|---:|---|
| The buffers themselves | 417 MB | Fixed capacities, never resized: memory in use follows the view, memory held does not. |
| Kept shapes | up to the guide buffer, 160 MB | Held for every groom near enough to simulate, seen or not, until the rows are needed. By design ([Guide rows](#guide-rows)); `guide_keep_seconds` trades them for visible settles. |
| A simulated groom's whole guide set | 2.6 MB a groom of 1,024 guides, 10.3 MB of 4,096 | Rows are lent per instance, for every guide. A groom at level 1 simulates 64 guides and holds rows for all of them: the others' rows are evaluated state, rewritten every frame, kept for motion vectors and for promotion. |
| Grooms hidden behind something | theirs | Visibility is the frustum's: an occluded groom is simulated and holds rows. |
| The strand pool | 144 MB with its segment ids | Sized for the most a frame draws (75 MB used by this crowd at most). |
| Groom assets | 13 MB for the crowd's four, in 102 MB of asset buffers | Loaded whole and kept; no streaming. |
| The visibility and coverage targets | 31 MB and 16 MB at 2560x1600 | At the render resolution whether or not hair is on screen. |
| The probe buffer | 5 MB | For `hair.probe`, allocated with the rest. |

### Checks

**A bug the counters found.** In the debug-layer session, lowering the budget below the rows of the grooms in view
gave `stale_guides_drawn` 97 in one frame. A groom in view lost its rows to the budget and was lent other rows in the
same frame; it had been simulated the frame before, so it was not started again, and went on from rows that held
another groom's state. New rows now always start the instance again. The session was run again and stayed at 0.

**Scenarios.** All five (seven runs: the sweep and the crowd with the simulation on and off) pass with coverage on and
with `HAIR_COVERAGE=off`. Checks that changed with this step:

- `hair_single.cs`: the dispatch it counts on the GPU is the evaluate pass's (there is no root-binding pass). The
  checks that a root frame is written for every drawn strand and no other, none stale, are gone with the buffer; in
  their place, strands are drawn, no drawn strand read guide rows it was not lent, and with the simulation off no
  instance holds guide rows. It no longer forces every strand to be drawn for the self-check, which now asks for its
  own roots.
- `hair_crowd.cs`: "no root frame is written facing away" became "no guide rows are in active use facing away", and
  the stale-root check became the stale-guide one. "Root frames were written for at least the drawn strands" is gone.
  Added: from the far camera no groom holds guide rows; every groom in view got the rows it asked for (no failure, none
  starved); rows were lent only while simulating and within the buffer; no guide went on from rows that were not its
  own. The scene's strand count is read from `instance_strands`.
- `hair_sim.cs` and `hair_sim_lod.cs`: added, no guide went on from rows that were not its own of the frame before,
  and the groom never went without rows. Both read a groom's guide row count from `instance_list`.
- `hair_sim_lod.cs` reads each groom's first guide row from `hair.stats` before it parses a dump of the guide state
  (an instance's rows used to start where the one before ended), and requires the rows not to move during a swing.
- `hair_lod_sweep.cs`: unchanged.

`hair_sim_lod.cs`'s intermittent failure of the step before ("dollying away, the level never rises", 1 run in 10) did
not recur in 5 runs here, so there is still no sample pair to show.

**Debug layer.** A control-pipe session under the D3D12 debug layer: the crowd simulated; most of it put out of view
and back by narrowing the field of view (`camera.set`), six times in quick succession; budgets of 700,000 and 250,000
rows with the view changed under each; six far grooms forced on and off; the budget lifted; an age limit of 0.5 s;
the self-check (100 instances, 800 roots, positions equal, directions to 7e-8); dumps; a frozen LOD; a reset; every
guide of every groom forced; the simulation off; `hair.clear`. 288 ranges lent, 147 given back, 141 taken back, 67
failures; the invariant counters 0 throughout. The validation messages are those of a run with no hair (the same
ids), and none names a hair resource. The stage script that moves the camera is stopped by the layer's error 1047
within a few frames (the renderer's packed buffers, as before), which is why the view was changed by field of view.

## Layered path measurements

Measured on 2026-11-27 for the first step of the second stage: the [layered path](#the-layered-path) (three layers and
the summed coverage a pixel, a lit colour per strand vertex, a composite over the lit frame with hair's depth, motion
and a reactive mask) against the surface path with stochastic coverage, which is the "on" of
[Partial coverage measurements](#partial-coverage-measurements). Same machine, conditions and method as
[POC measurements](#poc-measurements): raster mode, DLSS at 2560x1600 in and out, the display awake, uncapped, times
from the statistical profiler at a 3% half-width. Counters are means over 32 consecutive frames. Image differences are
of 8-bit luma of presented frames, after the upscaler. The grooms are those of the partial coverage measurements: the
distance series' procedural groom (30,000 strands of 88 to 44 micrometres: the sparse one), `wCurly` and `wStraight`
(50,000 strands each: the dense ones), the thin dolly groom, and the crowd. The scripts are not in the tree.

**One thing found about the earlier measurements.** The near view's square (0.8 m) reaches under the demo's menu
panels, whose numbers change every frame. Their pixels were in the temporal noise and fine contrast of
[Partial coverage measurements](#partial-coverage-measurements) for that distance: with them in, this session's near
view reads a 99th percentile of 17 to 28 levels whatever the path, and without them 3 to 7 on the surface path. Here
those pixels are left out, so the near row is not comparable with that table's; the middle and far rows, clear of the
menu, are, and the surface path is measured again in the same session throughout.

### Does it remove the grain and the veil

Yes to both.

| Groom, distance | Temporal noise: surface | Layered | Layered, no mask | 99th percentile pixel: surface | Layered | Layered, no mask | Fine contrast still: surface | Layered | Swaying: surface | Layered | Layered, no mask |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Procedural, 0.8 m | 1.28 | 0.09 | 0.09 | 7.2 | 0.6 | 0.6 | 18.7 | 12.9 | 11.5 | 6.5 | 5.9 |
| Procedural, 3.2 m | 1.22 | 0.07 | 0.06 | 7.2 | 0.4 | 0.4 | 14.9 | 8.7 | 12.4 | 6.9 | 7.0 |
| Procedural, 12.8 m | 1.19 | 0.08 | 0.06 | 6.5 | 0.5 | 0.4 | 21.3 | 18.0 | 19.0 | 16.7 | 17.0 |
| `wCurly`, 0.8 m | 0.42 | 0.07 | 0.06 | 3.2 | 0.5 | 0.5 | 22.9 | 18.4 | 10.9 | 9.9 | 10.8 |
| `wCurly`, 3.2 m | 0.54 | 0.06 | 0.05 | 4.2 | 0.4 | 0.4 | 13.5 | 12.1 | 11.8 | 10.0 | 10.3 |
| `wCurly`, 12.8 m | 0.54 | 0.11 | 0.07 | 3.9 | 0.7 | 0.5 | 22.3 | 19.4 | 20.8 | 18.3 | 18.4 |

"Temporal noise" is the per-pixel standard deviation of luma over 8 captures 3 frames apart with everything still,
averaged over the square around the groom; "fine contrast" is the standard deviation of a Laplacian, still and with the
head swaying 2 cm to each side every two seconds. "No mask" is the layered path with `reactive` off.

- **Still camera: the grain is gone.** The layered path's temporal noise is 0.06 to 0.11 levels in every view, a
  fifteenth of the surface path's on the sparse groom and a fifth to a ninth on the dense one, with the worst hundredth
  of the pixels at half a level where they were at 3 to 7. That is below the opaque form's own (0.13 to 0.19 in the middle and
  far views of the earlier table): nothing in a hair pixel changes from frame to frame but the camera's jitter. In the
  captures the translucent parts (the fringe, the scalp through thin hair) are smooth where the surface path's are
  dotted, and single strands of the fringe are continuous thin lines where they were rows of dots.
- **Camera motion: the veil is gone.** The slide of the earlier measurement (0.6 m a second past the sparse groom, then
  a stop). While the camera moves, the surface path's fringe is the streaky, grainy veil described there; the layered
  path's is soft strands over an undisturbed background, in the captures looked at. Two frames
  after the stop the hair region is 2.95 levels from the converged image against 6.77 for the surface path,
  and two converged captures 30 frames apart differ by 0.13 against 2.63.
- **What it costs in the image: less fine contrast, most of all on sparse hair in motion.** Still, the sparse groom's
  fine contrast is 15% to 42% under the surface path's and the dense one's 10% to 20%; with the head swaying, 43% under
  at 0.8 and 3.2 m for the sparse groom and 9% to 15% for the dense one. Part of what is lost is the surface path's
  grain, which is fine contrast too; part is real: a strand a third of a pixel wide is blended at a third of its
  contrast where the surface path draws it in full in a third of the frames. Over the lower part of the groom in the
  frame captured during the slide the fine contrast is 12.8 against 17.9, and two frames after the stop
  12.0 against a converged 18.1: the hair sharpens over the following frames, as on the surface path
  (18.6 against 23.9). A pixel that is part hair, part background has one motion vector, and whichever it
  is, the upscaler reprojects the other part wrongly.
- **The reactive mask** is small and local (with the head swaying: 12% of the square's pixels above 0.1, none above
  0.5, mean 0.04). With DLSS it makes the moving hair sharper during the slide (fine contrast 12.8 with it,
  9.8 without) and costs a little after the stop (2.95 levels from converged with it, 2.86 without).
  With the head swaying, and with everything still (where it is all zero), it measures the same on and off. It is on by
  default. Whether DLSS takes the hint was checked by forcing the mask to 1 on every hair pixel: DLSS's still image does not change at all (temporal noise 0.059 with, 0.061 without, twice over), so it does not simply drop its history where it is told to, while FSR's does (1.6 against 0.14). What DLSS does with the hint is its own; the difference under camera motion above held in two runs (11.8 against 9.5 in the other).
- **No trail, second copy, halo or popping** was seen in the captures looked at: hair over the white floor and over the
  sky has no dark or bright rim, and the swaying captures show no strand standing apart from its neighbours. This is
  from looking at stills; nothing measures popping where two strands swap layers, and with three layers a pixel under
  many strands changes its three with every small move (the remainder term is what keeps that from showing: below).

### One strand leaving, and the dolly

The two continuity measurements of [Partial coverage measurements](#partial-coverage-measurements), on the layered
path.

- **One strand leaving** (1,000 strands 0.28 pixels wide, the forced detail level swept from 0.9 to 0.5 in 160 steps, the
  change of each 8x8 block from the step before). Layered: the largest block change in a step is 1.3 levels at the
  median, 4.4 at the 90th percentile and 5.2 at most, against 1.2 (2.2 at most) for the same state captured twice;
  0.36 blocks a step change by more than 4 levels. The surface path in the same session: 2.3, 4.4 and 4.5, against 2.1
  (4.4 at most), and 0.18 blocks. The true area stays 34,246 to 34,614 pixels over the sweep. A leaving strand cannot
  be found on either; the layered path's steps are quieter because its still image is.
- **The dolly** (the thin groom, 2 m to 80 m, a capture at every second step), live and frozen:

| LOD | Path | Strands, 2 m to 80 m | Mean difference 2-8 m | 8-20 m | 20-44 m | 44-80 m | Pairs over 1.25x | Largest ratio | Same camera twice: 2 m, 10 m, 21 m, 80 m |
|---|---|---|---:|---:|---:|---:|---:|---:|---|
| live | layered | 24,000 to 4,726 | 0.8007 | 0.0546 | 0.0130 | 0.0076 | 11 | 1.61 | 0.055, 0.015, 0.005, 0.006 |
| frozen | layered | 24,000 to 24,000 | 0.8007 | 0.0558 | 0.0136 | 0.0079 | 5 | 1.50 | 0.043, 0.013, 0.006, 0.006 |
| live | surface, coverage on (the earlier table) | 24,000 to 4,726 | 0.8983 | 0.0644 | 0.0145 | 0.0081 | 2 | 1.50 | 0.525, 0.034, 0.011, 0.007 |

  Live and frozen agree to 2% in the first two bands and 4% beyond, and no outlying pair is shared between them. The
  outliers are all beyond 24 m, where a pair differs by about a hundredth of a level, and have no correlation with the
  strands dropped or the clusters changing vertex level (0.04 and -0.05). There are more of them than on the surface
  path because the level they stand out from is lower: two captures of one view differ by 0.055 levels at 2 m where
  the surface path's differ by 0.525.

### Motion vectors

`hair.probe` on the layered path (`Hair::CompositeProbe`), as before: a groom moving (0.01, 0.0025, 0.005) m a frame
under a still camera, and a still groom under a camera sliding 0.01 m a frame and turning.

| | Probed hair pixels | Took hair's depth and motion | Expected motion, pixels | Error at those: mean, 99th percentile, largest | The others: stored motion against hair's |
|---|---:|---:|---|---|---|
| Moving groom | 30,228 | 23,563 | 4.1 to 5.6 | 0.0023, 0.0054, 0.0059 | 6,665 pixels, 4.9 pixels from hair's on average | |
| Moving camera | 56,239 | 46,827 | 3.2 to 6.9 | 0.0025, 0.0050, 0.0055 | 9,412 pixels, 4.4 pixels from hair's on average (8.8 at most) | |

At the pixels that took them, the motion vector is the nearest layer's to the precision of the target, and the
projected depth is `-M22 + M32 / depth` of the nearest key's depth to 6e-9. The pixels below the threshold hold the
motion vector and depth of what is behind the hair: with the groom moving that is a still floor, 5 pixels a frame away
from the hair's own motion, and it is those pixels the reactive mask is for. No pixel with an alpha under 0.498 took
hair's (the alpha is read back from an 8-bit target).

### Layers

| View | Hair pixels | One layer | Two | Three | Three with a remainder | Hair alpha, summed | Of it from the remainder | Pixels taking hair's depth |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| Procedural, 0.8 m | 498,778 | 6.9% | 4.9% | 88.2% | 84.0% | 365,140 | 49% | 78.7% |
| Procedural, 3.2 m | 30,901 | 4.3% | 2.6% | 93.0% | 91.1% | 21,366 | 86% | 75.3% |
| Procedural, 12.8 m | 1,974 | 4.0% | 2.3% | 93.7% | 91.6% | 1,324 | 90% | 73.5% |
| `wCurly`, 0.8 m | 351,439 | 3.6% | 2.2% | 94.2% | 92.4% | 346,667 | 2% | 100.0% |
| `wCurly`, 3.2 m | 21,192 | 2.9% | 1.6% | 95.6% | 94.6% | 19,948 | 56% | 94.3% |
| `wCurly`, 12.8 m | 1,329 | 2.8% | 1.4% | 95.8% | 94.8% | 1,233 | 68% | 92.9% |
| Crowd, near camera | 259,121 | 6.0% | 4.2% | 89.7% | 86.1% | 118,939 | 75% | 40.9% |
| Crowd, far camera | 7,142 | 5.6% | 4.4% | 89.9% | 86.1% | 2,607 | 89% | 30.6% |
| Crowd, column view | 353,588 | 9.6% | 7.9% | 82.5% | 75.0% | 163,983 | 57% | 41.9% |
| Crowd, side view | 378,558 | 10.9% | 9.4% | 79.7% | 70.8% | 174,221 | 54% | 41.1% |

- **Nearly every hair pixel holds three layers and more hair behind them.** The grooms are thin strands many deep: at
  12.8 m the sparse groom puts 87 footprints over each of its pixels. One or two layers are the outline and the tips.
- **What the remainder contributes follows how wide the strands are on screen.** Close to `wCurly`, whose strands are a
  pixel wide or more, the three layers are opaque and the remainder is 2% of the hair's alpha. Where strands are a
  fraction of a pixel wide it is half of it (the sparse groom at 0.8 m) to nine tenths (at 12.8 m, and the crowd from
  far): there the three nearest strands are a sample of the hair's colour, and its opacity comes from the coverage sum.
  Without the term the same views are see-through: the sparse groom keeps half of its alpha at 0.8 m (186,228 of 365,140) and 14% at 3.2 m (2,918 of 21,366), and `wCurly` 44% at 3.2 m (8,799 of 20,069): a faint haze over a bare head.
- **The summed alpha agrees with the surface path's expected area.** The sparse groom at 0.8 m: 365,107 against a mean
  of 369,400 pixels resolved with stochastic coverage; `wCurly` at 12.8 m: 1,233 against 1,232. Front-to-back blending
  of what random acceptance draws from is what the exponential models.
- **Depth.** With the threshold at 0.5, three quarters of the sparse groom's hair pixels take hair's depth and motion,
  over nine tenths of the dense one's, and 31% to 42% of the crowd's thin hair.

### Cost

`ms` per pass, the surface path (stochastic coverage, no coverage target) against the layered path. "Hair passes" is
every hair pass's time summed (simulation off). The deferred pass is listed because the surface path's hair is lit in
it and the layered path's is not.

| View | Surface: raster | Resolve | Deferred | Hair passes | Frame | Layered: raster | Shade | Composite | Deferred | Hair passes | Frame | Vertices lit, of drawn |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Procedural, 0.4 m | 0.99 | 0.73 | 9.81 | 2.08 | 18.6 | 3.37 | 1.38 | 1.00 | 7.89 | 6.12 | 20.7 | 454,796 of 990,000 |
| Procedural, 0.8 m | 0.52 | 0.23 | 7.49 | 1.11 | 14.9 | 1.43 | 1.31 | 0.27 | 6.85 | 3.38 | 16.5 | 440,447 of 990,000 |
| Procedural, 1.6 m | 0.32 | 0.09 | 6.77 | 0.79 | 14.1 | 0.66 | 1.17 | 0.10 | 6.62 | 2.31 | 15.1 | 353,063 of 990,000 |
| Procedural, 3.2 m | 0.23 | 0.05 | 6.62 | 0.65 | 13.5 | 0.38 | 1.09 | 0.06 | 6.29 | 1.91 | 14.4 | 339,257 of 975,150 |
| Procedural, 6.4 m | 0.12 | 0.05 | 6.45 | 0.30 | 13.0 | 0.21 | 0.39 | 0.06 | 6.43 | 0.78 | 13.3 | 107,978 of 318,971 |
| Procedural, 25.6 m | 0.07 | 0.05 | 6.70 | 0.16 | 13.0 | 0.13 | 0.08 | 0.05 | 6.68 | 0.30 | 13.1 | 13,745 of 24,895 |
| Procedural, 100.0 m | 0.07 | 0.05 | 6.62 | 0.15 | 12.9 | 0.13 | 0.04 | 0.05 | 6.65 | 0.25 | 13.1 | 1,722 of 2,884 |
| `wStraight`, 0.4 m | 4.54 | 0.53 | 9.01 | 5.25 | 20.9 | 12.34 | 0.68 | 0.38 | 6.87 | 13.60 | 27.0 | 279,742 of 608,992 |
| `wStraight`, 0.8 m | 1.19 | 0.15 | 6.67 | 1.53 | 14.4 | 2.75 | 0.64 | 0.12 | 6.36 | 3.70 | 16.4 | 226,411 of 608,992 |
| `wStraight`, 1.6 m | 0.60 | 0.06 | 6.42 | 0.86 | 13.4 | 1.12 | 0.58 | 0.07 | 6.38 | 1.96 | 14.5 | 222,068 of 608,992 |
| `wStraight`, 3.2 m | 0.34 | 0.05 | 6.37 | 0.58 | 13.1 | 0.50 | 0.50 | 0.06 | 6.36 | 1.25 | 13.8 | 130,262 of 584,382 |
| `wStraight`, 6.4 m | 0.16 | 0.05 | 6.37 | 0.32 | 12.8 | 0.25 | 0.36 | 0.05 | 6.37 | 0.76 | 13.3 | 73,134 of 328,447 |
| `wStraight`, 25.6 m | 0.08 | 0.05 | 6.72 | 0.17 | 13.1 | 0.15 | 0.11 | 0.05 | 6.76 | 0.36 | 13.3 | 22,992 of 52,708 |
| `wStraight`, 100.0 m | 0.06 | 0.05 | 6.67 | 0.15 | 13.0 | 0.13 | 0.04 | 0.05 | 6.66 | 0.25 | 13.0 | 3,344 of 5,739 |
| Crowd, near camera | 0.59 | 0.13 | 5.55 | 1.27 | 12.8 | 1.04 | 2.83 | 0.13 | 5.42 | 4.56 | 16.1 | 1,085,337 of 2,382,030 |
| Crowd, far camera | 0.15 | 0.05 | 7.42 | 0.39 | 14.3 | 0.22 | 0.46 | 0.06 | 7.38 | 0.92 | 14.6 | 122,561 of 245,212 |

- **A frame costs 0.2 to 6 ms more.** Far away the difference is 0.2 to 0.3 ms (the composite's full-screen floor,
  0.05 ms, the rasterizer's two more clears and the shade pass). With a groom filling the view it is 2.1 ms for the
  sparse one and 6.1 ms for `wStraight`, nearly all of it the rasterizer; for the crowd from the near camera 3.2 ms,
  most of it shading. Those are after what the deferred pass gives back, 0.1 to 2 ms: it no longer lights hair pixels.
- **The composite is cheap:** 0.05 ms with no hair on screen, 0.13 ms for the crowd, 1.0 ms with 1.9 million hair
  pixels.
- **Shading is the largest pass wherever hair is not filling the view,** and it does not follow the hair on screen: it
  follows the vertices of the segments that reached a layer anywhere, 2.4 to 3 ns each (1.4 ms for the sparse groom's
  455,000, 2.8 ms for the crowd's 1.1 million), each with the sun's soft shadow lookup. The rasterizer's marks cut the
  lit vertices to under half of the drawn ones, but the pass's time by a quarter only (the sparse groom at 0.8 m: 1.79 ms
  for all 990,000, 1.31 ms for 440,000; the crowd: 3.93 ms for 2.38 million, 2.83 ms for 1.09 million): the marked rows
  are scattered through the pool, so most thread waves still run with some lanes idle. Compacting the marked rows into
  a list before shading is what would make the time follow them; it was not built.

**The rasterizer, and where the coverage target stands.** The earlier measurement had the coverage target at 2.1 times
the rasterizer's cost with `wStraight` filling the view. The layered path needs that target always, and three layers:

| View | Surface | Surface + coverage target | Layered | Layered, saturation 8 | Layered, no early reject | Footprint pixels | Rejected at the third layer | Adds skipped at saturation 8 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| Procedural, 0.4 m | 0.99 | 1.56 | 3.37 | 3.73 | 4.29 | 15,358,581 | 6,408,454 (42%) | 760,766 (5%) |
| Procedural, 0.8 m | 0.52 | 0.66 | 1.43 | 1.71 | 1.81 | 8,522,732 | 4,975,414 (58%) | 370,958 (4%) |
| Procedural, 3.2 m | 0.23 | 0.25 | 0.38 | 0.47 |  | 2,097,334 | 1,543,399 (74%) | 91,782 (4%) |
| `wStraight`, 0.4 m | 4.54 | 9.72 | 12.34 | 9.58 | 25.77 | 65,138,015 | 47,638,102 (73%) | 51,341,451 (79%) |
| `wStraight`, 0.8 m | 1.19 | 2.00 | 2.75 | 2.72 | 4.67 | 22,745,668 | 17,914,402 (79%) | 18,222,130 (80%) |
| `wStraight`, 3.2 m | 0.34 | 0.39 | 0.50 | 0.51 |  | 5,474,388 | 4,965,617 (91%) | 4,403,586 (80%) |
| Crowd, near camera | 0.59 | 0.65 | 1.04 | 1.20 |  | 6,474,283 | 4,025,400 (62%) | 27 (0%) |
| Crowd, far camera | 0.15 | 0.15 | 0.22 | 0.22 |  | 236,325 | 127,366 (54%) | 0 (0%) |

- **The layered rasterizer is 2.7 times the surface path's on that view** (12.3 ms against 4.5), and 3.4 times with
  the sparse groom filling the view (3.4 against 1.0). Per footprint pixel it reads the opaque depth and the third
  layer, adds to the coverage target, and for the pixels the early reject lets through runs up to three atomic
  minimums, where the surface path reads the opaque depth and runs one.
- **The early reject does its part:** 42% to 91% of the footprint pixels stop at the third layer, the more the denser
  the hair. Without it the pass is 25.8 ms against 12.3 on that view and 4.7 against 2.8 at 0.8 m, and 4.3 against 3.4 with the sparse groom filling the view: it halves the dense close-up, which is what the Indiana Jones deck reports for it (up to 50%).
- **The coverage add is what is left, and nothing here removes it.** Every footprint pixel in front of the opaque
  surface still adds, hidden or not, and on the dense close-up that is 65 million atomics a frame: the 5.2 ms it
  measured on the surface path is in the layered path's time too. `coverage_saturation` 8 stops the adds of a pixel that
  already holds 8 pixels' worth: it takes `wStraight` at 0.4 m from 12.3 to 9.6 ms (2.1 times the surface path's, where
  the earlier measurement stood), does nothing at 0.8 m, and costs the sparse groom and the crowd 10% to 25% more, for a
  load of the target that seldom finds it saturated. It is off by default. The pass is bound by its scattered memory
  traffic: a plain load of the coverage texel costs about what the add it replaces does.

**Memory.** The pooled buffers are 449 MB (417 before): `Hair.PoolColors` adds 32 MB, 8 bytes a pool row. The layered
path's four textures are 74 MB at 2560x1600 (two layers of 31 MB, 8 MB of composite information and 4 MB of reactive
mask), made the first time the path is used, beside the 47 MB of the visibility and coverage targets that both paths
have.

### The two caveats

- **Lights.** The demo's recipe has no `ClusterLodAlphaTechnique`, so its light grid has no forward runs. With
  `lights` `grid` the sparse groom at 0.8 m is lit only where a froxel also holds an opaque pixel at about the hair's
  depth: over the head it is lit, and its sides and fringe, in front of the sky and the floor, are unlit in blocks the
  size of a grid tile. `list`, the default, lights it everywhere. No core change was
  made: the smallest correct lookup is the active light list. Its cost is a range test per light per vertex, with two
  lights in these scenes; a scene with many lights in a recipe that builds the forward runs would want `grid`.
- **Shadow pages.** A lookup that finds no page tries two coarser clipmaps and then returns lit; it never returns a
  shadow that is not there. In every view measured here, including hair over the sky and the crowd from every camera,
  no lookup of the sun's shadow read a coarser clipmap, found no page or read an undrawn texel (`shadow_coarser`,
  `shadow_missing`, `shadow_cleared` all 0, of 42,000 to 1.1 million lookups a frame). Hair on a head is within a page
  of the head's own pixels, and the floor's. Hair far from any opaque surface the camera sees (a long strand held out
  against the sky, a groom with no head in view) would be lit where it should be shadowed; the counters will say when.

### The rest of the frame

The crowd from just in front of its first row, looking down a column: hair in front of other heads, behind a head and
in front of the sky. One setting at a time is turned off and on, and the change of the image taken over
the pixels that hold hair and over the rest:

| Setting | Surface path: hair pixels | The rest | Layered path: hair pixels | The rest |
|---|---:|---:|---:|---:|
| Ambient occlusion (`enableGTAO`) | 5.75 | 0.05 | 0.34 | 0.04 | |
| Screen-space reflections (`enableScreenSpaceReflections`) | 4.98 | 0.07 | 0.38 | 0.05 | |
| Bloom (`enableBloom`) | 7.76 | 9.92 | 5.90 | 9.93 | |

- **Ambient occlusion and reflections do not see hair on the layered path.** On the surface path both change hair
  pixels by 5 to 6 levels: hair is in the depth and normal targets, takes ambient occlusion and the specular
  image-based light, and occludes the scalp. On the layered path they change hair pixels by a third of a level, which
  is the scalp and floor showing through. Hair there has no ambient occlusion and no specular environment, and the
  scalp under it has none from the hair. This is part of why the layered groom looks flatter and lighter.
- **Screen-space reflections** read the hardware depth and the surface targets, so hair is in no reflection on either
  path. Turning them on rebuilds the Shading epoch's graph alone; hair is still composited after it.
- **Bloom, exposure and tonemapping** run after the composite and treat hair as part of the scene colour on both.
- **Depth readers after the composite** (motion vector dilation, the upscaler, the lens focus and flare passes) see
  hair where it took the depth, and what is behind it elsewhere. There is no depth of field pass in the raster
  pipeline.
- **Other transparents.** The demo's recipe has none. Where a recipe has CLod alpha, its composite and hair's are both
  blended over the scene colour with no order between them and no depth test against each other: hair is drawn over
  glass that is in front of it, or under it, by graph order. Not addressed.
- **FSR** takes the reactive mask too (`upscalingMode` FSR3 ran with it); its image was not measured.

### What it looks like, and what is still wrong

Captures of both paths, the procedural groom and `wCurly` at 0.8, 3.2 and 12.8 m:

- **Fringe and outline.** The layered path's are smooth at every distance. Close up a strand of the fringe is a thin
  continuous line where the surface path draws dots along it; in the middle view the surface path's fringe is visibly
  grainy and the layered path's is a soft gradient; far away both are a blob, the layered one without the speckle.
- **Shading.** The layered groom is flatter. Its brightness over the square is within 2% of the surface path's, but
  its response is the placeholder, lit from every side: there is no self-shadowing, so the side of a groom away from
  the sun and the hair deep inside it are as bright as the outside, and there is no ambient occlusion. `wCurly`'s
  clumps still read, from the strands' directions, but with less depth than on the surface path, where shadows and
  occlusion fall on the hair as on a surface. These are the next two steps' (the shading model, since built:
  [Hair shading measurements](#hair-shading-measurements); the density volume).
- **Still wrong, in order of what it costs the image:** no self-shadowing or multiple scattering; hair casts no shadow;
  softness in motion from one motion vector a pixel; a strand wider than a pixel has hard edges and one colour across
  it; no ambient occlusion or specular environment; no order against other transparents; hair is in no reflection.
- **Still wrong, in cost:** the coverage add in the rasterizer, and shading that follows marked vertices without
  compaction.

### Scenarios and checks

**Scenarios.** All five pass on the surface path, with the counters of the runs before this step, and all five pass
with `HAIR_PATH=layered`. One check changed for the layered path, in `hair_sim.cs`: the comparison of the rigid groom's
rasterizer counters before and after the simulation. On the layered path it leaves out `segments_drawn` and
`pixels_written` (a write that finds three nearer strands in its pixel is skipped, and how many find them depends on
the order the rasterizer's threads ran in: 2.0 to 2.9 million in consecutive frames of one view) and compares the
pixels hair is blended into, which are the same from frame to frame, to one part in 10,000 as with coverage off.
`HairCoreTests` passes.

**Invariants.** `stale_guides_drawn`, `unseen_strands_drawn` and `stale_guides` are 0 in every frame of every scenario
on both paths.

**Debug layer.** A control-pipe session with the D3D12 debug layer on, on the crowd: the layered path, the reactive mask off and on, both light lookups, the coverage saturation, the depth threshold at 0.9, back to the surface path and to the layered one, a probe, every debug view, a capture, then the simulation. The layer's messages are those of a session with no hair (the same fourteen message ids), and none names a hair resource. The stage script is stopped by the layer's error 1047 within a few frames (the renderer's packed buffers, as before).

## Hair shading measurements

Measured on 2026-11-27 for the second step of the second stage: [the hair shading model](#the-hair-shading-model) and
the shade list on the [layered path](#the-layered-path). Same machine, conditions and method as
[Layered path measurements](#layered-path-measurements): raster mode, DLSS at 2560x1600 in and out, the display awake,
uncapped, times from the statistical profiler at a 3% half-width, image differences of 8-bit luma of presented frames.
The scripts and captures are not in the tree.

### What it looks like

Captures of three grooms in the black, brown, blond and red presets, at 1 m and 3 m, with the light in front of the
camera's subject, to its side and behind it, and of each part of the response alone. The grooms: the procedural
drooping groom, made denser and thicker than the distance series' so that it is not a haze (50,000 strands of 176 to
88 micrometres), and Cem Yuksel's `wStraight` and `wCurly`. Defaults otherwise (`beta_m` 0.3, `beta_n` 0.3, tilt 2
degrees).

**The light is the demo's own sun** (`light1`, intensity 10, 29 degrees above the horizon), and the camera goes round the
head instead of the light. A scenario cannot turn that light off, and the frame's exposure is fixed and suits it: with a
scenario light bright enough to dominate it (30, 60), a white floor is far past white and black hair is mid grey in the
capture, which says nothing about the model. A white floor is in every capture as the reference. The sky's
image-based light is on.

- **Black stays dark but is not black.** It is an even charcoal (about a quarter of the white floor's 8-bit level) from
  every side, with a soft silver sheen where the fibres mirror the sun. All of it is R: a fibre's 6.6% reflection, on
  every fibre of the groom at full strength, since nothing shadows anything, plus the environment's R, which is about
  as bright as the sun's in these views (the `environment` view alone is a flat mid-dark grey over the whole groom,
  crown to tips, inside and out). Real black hair is darker between its highlights; the missing self-shadowing and the
  unoccluded environment are both the density volume's.
- **Brown** is the same charcoal with a warm cast: its colour comes from TRT alone (TT is under 7% at this absorption),
  and TRT is a dark red-brown that the white R and the environment's grey sit on top of.
- **Blond is too dark and too grey:** a khaki beige at about two fifths of the floor's level. Its TRT is a pale tan and its TT
  only shows against the light. The brightness and saturation of light hair in life are light scattered from fibre to
  fibre, which this step does not have. The red preset reads as a dull tan for the same reason, not as red.
- **Against the light the rim glows, coloured.** Where the sun comes through hair toward the camera (the crown and the
  outline) brown glows orange-red, blond white-yellow and red gold; black gets only a thin silver rim. That is TT, and it
  is the right behaviour in kind. In amount it is too much: there is no transmittance, so light comes through the whole
  thickness of the groom unattenuated, and `wCurly`'s sunlit top seen from behind is blown out to white for blond
  (it reaches 255). The rest of a backlit groom is dark, in the head's shadow and off the TT lobe.
- **A primary and a secondary highlight exist, and at the default roughness they do not separate.** At `beta_m` 0.3 the
  lobes are 17 degrees wide (R) and 33 (TRT) against shifts of 4 and 8: `wStraight` shows one broad sheen. At
  `beta_m` 0.15 it shows a white band (R) and, toward the roots from it, a coloured one (TRT, red-brown on brown, tan on
  blond); raising the tilt from 2 to 5 degrees moves them further apart, the white one toward the tips. The `lobe_r` and
  `lobe_trt` views show each band alone.
- **Per-strand variation** at its defaults (15% in absorption, 10% in roughness) is barely visible: in a close view of
  the procedural groom the varied and uniform captures differ by a faint streakiness in brown and not at all in blond.
- **The middle distance looks like the close one,** for all three grooms and all colours: the level of detail does not
  change the shading's overall level or colour.
- **Curls.** `wCurly` reads as curls from the strands' directions alone. Where it is backlit, single vertices in the
  shadowed part catch the TT lobe and show as bright specks, a few pixels each, in blond and red: per-vertex shading of
  a strand whose direction turns faster than its vertices follow (the builder's 33 points a strand on curls of 57 to
  73). No facets are visible along highlights at the default roughness, on curls or straight hair.
- **Also seen, not this step's:** on a backlit groom the edge of the head's shadow on the hair is stepped in blocks (the
  shadow map's texels at the page the lookup finds; the counters report no coarser or missing page), most visible in the
  single-lobe views.

### Cost

`ms` per pass on the layered path, in the stage and views of [Layered path measurements](#layered-path-measurements)
(two shadowed directional lights, default material). "Lit" is the shade list's rows in the frame the counters were read
from; it varies by a tenth or more between frames of one view, because which segments reach a layer depends on the
order the rasterizer's threads run in.

| View | Raster | Shade list | Shade | Composite | Hair passes | Lit, of drawn vertices | Shade in the earlier step |
|---|---:|---:|---:|---:|---:|---:|---:|
| Procedural, 0.4 m | 3.34 | 0.030 | 0.90 | 1.00 | 5.68 | 477,468 of 990,000 | 1.38 |
| Procedural, 0.8 m | 1.45 | 0.029 | 0.93 | 0.28 | 3.10 | 491,240 of 990,000 | 1.31 |
| Procedural, 1.6 m | 0.67 | 0.027 | 0.78 | 0.08 | 1.95 | 407,283 of 990,000 | 1.17 |
| Procedural, 3.2 m | 0.38 | 0.026 | 0.65 | 0.06 | 1.51 | 352,540 of 975,150 | 1.09 |
| Procedural, 6.4 m | 0.21 | 0.019 | 0.26 | 0.05 | 0.67 | 120,732 of 318,971 | 0.39 |
| Procedural, 25.6 m | 0.13 | 0.016 | 0.07 | 0.05 | 0.31 | 13,434 of 24,895 | 0.08 |
| Procedural, 100.0 m | 0.13 | 0.015 | 0.04 | 0.05 | 0.27 | 1,680 of 2,884 | 0.04 |
| `wStraight`, 0.4 m | 12.39 | 0.020 | 0.53 | 0.79 | 13.91 | 263,329 of 608,992 | 0.68 |
| `wStraight`, 0.8 m | 2.99 | 0.018 | 0.47 | 0.22 | 3.87 | 274,963 of 608,992 | 0.64 |
| `wStraight`, 1.6 m | 1.14 | 0.016 | 0.35 | 0.07 | 1.76 | 182,519 of 608,992 | 0.58 |
| `wStraight`, 3.2 m | 0.50 | 0.015 | 0.30 | 0.06 | 1.06 | 180,606 of 584,382 | 0.50 |
| `wStraight`, 6.4 m | 0.25 | 0.014 | 0.21 | 0.05 | 0.63 | 80,776 of 328,447 | 0.36 |
| `wStraight`, 25.6 m | 0.15 | 0.012 | 0.08 | 0.05 | 0.34 | 27,463 of 52,708 | 0.11 |
| `wStraight`, 100.0 m | 0.13 | 0.010 | 0.03 | 0.05 | 0.26 | 3,345 of 5,739 | 0.04 |
| Crowd, near camera | 1.03 | 0.084 | 2.04 | 0.14 | 3.80 | 1,067,855 of 2,382,030 | 2.83 |
| Crowd, far camera | 0.22 | 0.062 | 0.33 | 0.06 | 0.86 | 123,017 of 245,212 | 0.46 |

- **The shade pass is 22% to 42% cheaper than in the earlier step, with the new response in it.** Its time now follows
  the lit vertices: 1.7 to 2.0 ns each wherever there are more than a hundred thousand (0.93 ms for 491,000, 2.04 ms
  for 1.07 million), which is what the earlier step paid per vertex when it lit the whole pool (1.79 ms for 990,000).
- **What the list buys, same session, same response.** With the shade pass put back to walking the pool and testing the
  marks: 1.34 ms against 0.93 for the procedural groom at 0.8 m, 0.70 against 0.47 for `wStraight`, 2.95 against 2.04
  for the crowd: 31% to 34% off the pass, 28% to 31% after the list's own pass (`wStraight`'s two runs lit 275,000 and
  191,000 vertices in the frames read, so its figure is the least certain).
- **The shade-list pass** costs 0.03 ms for a pool of 990,000 rows and 0.08 ms for the crowd's 2.4 million; 0.01 to
  0.02 ms at the least. Both it and the shade pass dispatch over the most rows the frame's pool can use, which the CPU
  bounds from above, and for the crowd seen from afar that bound is what the list pass's 0.06 ms is.
- **The response itself is a few percent of the pass.** At the three near views, lit through one lobe alone the pass
  costs within 5% of all three (procedural groom: 0.90 R, 0.91 TT, 0.88 TRT, 0.93 all with the environment). The
  environment's four directions cost 0.02 to 0.06 ms (0.91 against 0.93, 0.42 against 0.47, 1.98 against 2.04 with and
  without). With the lights' lobes off and the environment alone the pass is 0.17, 0.09 and 0.42 ms: what a vertex
  costs before any light, 0.35 to 0.42 ns.
- **A light costs 0.65 to 0.77 ns a vertex,** shadow lookup included: the two shadowed lights are 0.74 ms of the procedural
  groom's 0.93, 0.33 of `wStraight`'s 0.47 and 1.56 of the crowd's 2.04. It is the light's evaluation and its soft
  shadow lookup, not the response, that the pass spends its time on. (Turning `enablePunctualLighting` off did not
  change the pass's time: its declaration reads the setting when the graph is built and the change did not rebuild it.
  Not looked into.)
- **Memory.** `Hair.ShadeList` adds 16 MB (4 bytes a pool row): 465 MB of pooled buffers. An instance's row grew from 96
  to 128 bytes.

### Temporal check

The earlier step's two measures on the layered path, with the default material and with the one whose highlights are
sharpest (the blond preset at `beta_m` 0.15):

| Groom, distance | Temporal noise: default | Blond, smooth | 99th percentile pixel: default | Blond, smooth | Fine contrast still: default | Blond, smooth | Swaying: default | Blond, smooth |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| Procedural, 0.8 m | 0.085 | 0.126 | 0.59 | 0.66 | 14.1 | 19.5 | 7.8 | 10.9 |
| Procedural, 3.2 m | 0.063 | 0.115 | 0.43 | 0.65 | 9.3 | 16.4 | 7.4 | 11.2 |
| Procedural, 12.8 m | 0.068 | 0.101 | 0.46 | 0.47 | 19.5 | 19.8 | 18.2 | 18.4 |
| `wCurly`, 0.8 m | 0.075 | 0.108 | 0.76 | 0.80 | 24.0 | 30.5 | 11.8 | 15.5 |
| `wCurly`, 3.2 m | 0.057 | 0.088 | 0.46 | 0.59 | 14.1 | 18.9 | 11.8 | 15.6 |
| `wCurly`, 12.8 m | 0.069 | 0.103 | 0.56 | 0.55 | 25.3 | 26.3 | 24.2 | 25.0 |

- **Still, highlights do not shimmer.** The default material's temporal noise is 0.06 to 0.09 levels, where the
  placeholder's was 0.06 to 0.11, and the smooth blond's is 0.09 to 0.13 with the worst hundredth of the pixels under
  one level. (The surface path's was 0.4 to 1.3.) The image has more fine contrast than with the placeholder (14.1
  against 12.9 for the sparse groom at 0.8 m, 24.0 against 18.4 for `wCurly`), more still with the smooth material.
- **The camera slide** (0.6 m a second past the sparse groom, then a stop), default material: two frames after the stop
  the hair is 3.35 levels from the converged image (2.95 with the placeholder), two converged captures 30 frames apart
  differ by 0.14 (0.13), and the fine contrast is 11.1 while moving and 11.7 just after the stop against 19.4 converged
  (12.8, 12.0 and 18.1). The same softness in motion as before, from the one motion vector a pixel; nothing new.
- Not measured: a highlight sliding along curls while the light or the head turns. The stills show specks on backlit
  curls ([above](#what-it-looks-like)); whether they twinkle in motion was not looked at.

### What the density volume changes

Everything wrong in the captures but the highlights' separation is the absence of the next step: transmittance toward
each light (backlit hair no longer lit through its whole thickness, the far side of a groom darker than the near
side), occlusion of the environment (TT back in the environment term, the two stand-ins gone, dark hair darker), and
the scattering between fibres that gives light hair its brightness and colour. `HairEvaluateBsdf` takes the
transmittance already; the fibre count along the light's path and the widened lobes of dual scattering are not
parameters yet.

### Scenarios and checks

**Scenarios.** All five (seven runs with their variants) pass on the surface path and with `HAIR_PATH=layered`. No
check was changed. `HairCoreTests` passes with the scattering function's tests.

**Invariants.** `stale_guides_drawn`, `unseen_strands_drawn` and `stale_guides` are 0 in every frame of every scenario on
both paths and in the measurement runs; `shade_list` equals `shaded_vertices` in every frame read; no shadow lookup
found no page or a coarser one.

**Debug layer.** The earlier step's control-pipe session on the crowd with the D3D12 debug layer on, plus
`hair.material` on five instances (a preset, melanin and redness, a colour, an absorption, the other parameters) and
every new debug view: the layer's messages are the same fourteen ids as in that session, and none names a hair resource.

## Self-shadowing measurements

Measured on 2026-11-27 for the third step of the second stage: [the density volume](#the-density-volume) and
[multiple scattering](#multiple-scattering) on the layered path, against the same path without them
(`hair.volume {enabled: false}`, which is the earlier step exactly). Same machine, conditions and method as
[Hair shading measurements](#hair-shading-measurements): raster mode, DLSS at 2560x1600 in and out, the display awake,
uncapped, times from the statistical profiler at a 3% half-width, image differences of 8-bit luma of presented frames
over the square around the groom (floor and sky included, so differences of the hair itself are larger than the
numbers). The light is the demo's sun and its sky. The scripts and captures are not in the tree.

### What it looks like

The earlier step's cases again, each captured without and with the volume: the procedural drooping groom (50,000
strands of 176 to 88 micrometres), `wStraight` and `wCurly`; black, brown, blond and red; the sun in front, to the side
and behind; 1 m and 3 m.

- **Hair has its colour.** Brown reads brown and blond blond from every side, where both were charcoal and khaki: the
  backscattering lobe is most of what light hair shows when lit from the front (the `scatter_local` view alone is a
  saturated tan for blond and black for brown and black hair), and the forward scattered light is little of any view.
  The square's mean brightness rises by 4 to 14 levels for blond and falls by 2 to 6 for black.
- **Lit from behind, light hair is no longer blown out.** The crown of `wCurly` and of the procedural groom, white at
  255 before, is a bright rim; blond and red keep their colour in it. Brown's orange glow through the whole crown is
  gone: brown lets a twelfth through a fibre.
- **Depth.** `wCurly`'s clumps separate, with dark between them; the side of a groom away from the sun is darker than
  the side toward it.
- **Black is darker, and still not black.** A dark charcoal with a broad sheen, 2 to 6 levels under the earlier step's
  over the square. What is left is the fibre's own R lobe on the hair the light reaches first, at the default
  roughness a wide sheen, and the sky's R. Tripling the melanin changes nothing visible.
- **The middle distance looks like the close one** for all three grooms.
- **Still wrong.** (1) Seen against the sun, the side of light hair facing the camera is nearly as bright as lit from
  the front: almost all of it is the environment term (the `environment` view), whose sky this stage has about as
  bright as the sun's own lobes, with only four directions and four samples each of occlusion. Whether that is right
  needs a reference. (2) The head's shadow on backlit hair is the shadow map's, stepped as before, and now more
  visible, a dark shape with an edge on bright hair. (3) Backlit `wStraight` in blond shows lengthwise streaks, strands
  of different brightness side by side. (4) Fine self-shadowing is absent: a voxel is 4 to 5 mm at best here, and what
  is nearer than a voxel is skipped. Strands do not shadow their neighbours, locks do. (5) The outermost hair is
  shadowed by the hair under it where light grazes a groom (below). (6) Hair still casts no shadow on the head.

### Level of detail

The same groom at forced detail 1, 0.5, 0.25 and 0.1 (50,000, 25,600, 13,312 and 5,120 strands) from 1 m, with the
volume on and off: the mean of the square, and of the `transmittance` view, which is the volume's own answer without
the response.

| Case | Transmittance view, detail 1 to 0.1 | Image mean, volume on: change at 0.1 | Volume off: change at 0.1 | RMS difference from detail 1 at 0.1: on | Off |
|---|---|---:|---:|---:|---:|
| Procedural, sun in front, blond | 194.2, 193.4, 192.7, 192.7 | -3.0 | -2.5 | 15.0 | 17.0 |
| Procedural, sun in front, black | 191.7, 189.6, 188.2, 187.7 | -4.6 | -3.4 | 21.5 | 20.2 |
| Procedural, sun behind, blond | 146.5, 146.5, 145.1, 142.5 | -1.9 | -4.0 | 15.5 | 25.1 |
| Procedural, sun behind, black | 139.7, 139.4, 138.0, 135.3 | -5.1 | -4.3 | 24.1 | 23.8 |
| `wStraight`, sun in front, blond | 185.6, 185.4, 185.5, 185.8 | -0.7 | -1.4 | 10.5 | 11.7 |
| `wStraight`, sun in front, black | 179.9, 178.9, 178.8, 180.1 | -1.7 | -1.8 | 15.1 | 14.2 |
| `wStraight`, sun behind, blond | 137.5, 137.2, 136.8, 136.7 | +0.6 | -0.4 | 11.6 | 13.1 |
| `wStraight`, sun behind, black | 133.2, 133.0, 132.7, 132.6 | -0.2 | -0.3 | 13.7 | 13.2 |

**Self-shadowing does not change with the strands drawn beyond 3% of the transmittance view's mean** (0.1% to 0.6% for
`wStraight`, 0.8% to 3.1% for the procedural groom, at a tenth of the strands), and the image changes with the level
of detail as much with the volume as without it: the differences are the level of detail's own (fewer, wider strands).
The voxelize pass deposits half as much work at half the strands (20.8, 10.7, 5.5 and 2.1 million voxel adds) into the
same density.

### Resolution, steps and bias

The procedural groom from 1 m, with the voxels as fine as `max_resolution` allows. Differences are from a reference of
144 voxels (3.7 mm) and 32 and 16 steps.

| Voxels along the longest side | 16 | 32 | 48 | 64 | 96 | 128 |
|---|---:|---:|---:|---:|---:|---:|
| Voxel, mm | 33.2 | 16.6 | 11.1 | 8.3 | 5.5 | 4.2 |
| Voxels | 2,704 | 21,632 | 73,008 | 173,056 | 569,184 | 1,357,952 |
| RMS difference, black, sun in front | 1.2 | 1.1 | 1.0 | 0.8 | 0.7 | 0.7 |
| ... blond, sun in front | 2.8 | 2.8 | 2.4 | 2.0 | 1.5 | 1.3 |
| ... blond, sun behind | 10.6 | 8.1 | 7.0 | 6.1 | 5.2 | 4.9 |
| Mean brightness, blond, sun in front | 172.8 | 172.7 | 172.6 | 172.4 | 172.2 | 171.9 |
| `Hair::Voxelize`, ms | 1.45 | 0.96 | 0.65 | 0.57 | 0.82 | 0.93 |
| `Hair::Shade`, ms | 1.74 | 1.84 | 1.88 | 1.90 | 1.98 | 2.05 |

| Steps (light, environment) | 4, 2 | 6, 3 | 8, 4 | 8, 2 | 12, 4 | 16, 8 | 32, 16 |
|---|---:|---:|---:|---:|---:|---:|---:|
| RMS difference, blond, sun in front (96 voxels) | 2.0 | 1.7 | 1.5 | 2.0 | 1.6 | 1.2 | 1.1 |
| ... blond, sun behind | 8.8 | 6.6 | 5.3 | 8.6 | 5.3 | 3.1 | 1.8 |
| `Hair::Shade`, ms (1.13 with the volume off) | 1.85 | 1.93 | 2.04 | 1.97 | 2.11 | 2.45 | 3.29 |

- **The brightness of a groom hardly moves with the resolution** (a level over a factor of eight in voxel size), which
  is what keeps a groom the same as it recedes and its voxels grow. The image converges slowly and evenly: there is no
  resolution below which it breaks, and none here at which it has converged. The default, 96, is where the voxel is 5
  mm (the size the dual scattering paper used); 64 costs a quarter of a millisecond less in the voxelize pass and
  0.5 to 0.9 levels more difference.
- **A coarse volume costs more to fill, not less:** with 16 voxels a side every strand's deposits land in the same few
  voxels and the atomic adds contend (1.45 ms against 0.57 at 64). Far grooms have coarse volumes and few strands.
- **Steps matter where the light comes through hair far from the vertex** (the sun behind): the difference halves from
  8 and 4 steps to 16 and 8, for 0.4 ms. The environment's steps count as much as the lights' there. At the default
  the march is 0.9 ms of the shade pass for 600,000 lit vertices, most of it not the steps: 4 and 2 steps still cost
  0.72 ms (the two interpolated samples of every march, the table, the second evaluation of the lobes).
- **Bias** (96 voxels, RMS difference from the reference, which has the default bias of 1): 0 voxels 5.5 (black, sun in
  front) and 7.4 (blond), darker by 3 to 4 levels; 0.5: 3.2 and 4.3; 1.5: 0.9 and 2.6; 2: 1.5 and 4.0, lighter. Before
  the bias and the interpolated samples existed, at 48 voxels (11 mm), the `fibre_count` view had 4 to 5 fibres between
  the sun and the outermost hair of the groom's lit side, in arches that followed the voxels: the groom is a layer 5 mm
  thick, thinner than a voxel, and every vertex in it read the layer's own hair as in its way.
- **What is still there of that:** where light grazes a layer (the sun on the top of a head), a ray leaves the layer
  slowly, a voxel along the ray is less than a voxel away from the layer, and the outermost hair reads the hair beside
  it. This is the artifact the Indiana Jones deck shows for density volumes and gives as the reason some grooms needed
  256 voxels a side.
- **Deposits to the nearest voxel** (`splat` `nearest`): 0.20 ms against 0.82 in the voxelize pass, 2.6 million adds
  against 20.8 million, and 0.7 to 2.4 levels from the reference where the default is 0.6 to 1.1. Not the default:
  the slab test has its marches twice as noisy.
- **Directions in the volume were not built,** and nothing here measures what they would buy. The isotropic sine is
  0.785; the sun in these captures is at about 60 degrees to hanging hair (0.87), so its fibre counts are about a
  tenth low. A light along the hair (above a head of straight hair) would be overshadowed several times over.
- **Without the scalp shell** the images are as far from the reference as with it in the front views (0.6 to 1.6
  levels against 0.6 to 1.1) and a little further in the blond backlit one (5.7 against 4.7): in these views, where the
  shadow map has the head for the sun, the shell changes little. It was not measured under a light with no shadow map.

### Motion

- **Still.** The temporal noise of the earlier steps' measure (per-pixel standard deviation of luma over 8 captures 3
  frames apart) with the volume on is that without it: 0.087 against 0.085 (sparse procedural groom, 0.8 m), 0.057
  against 0.060 (3.2 m), 0.066 against 0.064 (12.8 m), 0.069 against 0.065, 0.050 against 0.057 and 0.057 against
  0.069 for `wCurly`. A march's offset is the vertex's own and the deposits' rounding the pool row's own, so a still
  groom's volume and marches are the same every frame. With `jitter` `frame` the noise is 0.08 to 0.15 (blond: 0.125
  against 0.095 at 0.8 m, 0.146 against 0.083 for `wCurly`): the upscaler does not average it away, and it is not the
  default.
- **A simulated groom swaying** (every guide simulated, the head moving 2 cm to each side every two seconds, 20
  captures 6 frames apart): the square's mean brightness varies over the captures by 0.09 to 0.16 levels with the
  volume and 0.11 to 0.17 without, and consecutive captures differ by 5.1 to 7.7 levels with it and 5.9 to 8.6
  without. The `transmittance` view's mean varies by 0.05 levels with the sun in front and 0.2 with it behind. No
  flicker, swimming or lag was seen in the captures or shows in these numbers: the grid moves with the head, and the
  volume is built from the positions the frame draws. No segment was outside its volume's box.
- **The camera slide** (0.6 m a second past the sparse groom, then a stop): two frames after the stop the hair is 3.45
  levels from the converged image with the volume and 3.26 without, two converged captures 30 frames apart differ by
  0.15 and 0.16, and the fine contrast while moving is 13.2 and 11.2. A volume's resolution follows the camera's
  distance and changes by a voxel at a time as it moves; nothing of that showed.
- Not measured: a groom crossing the distance at which its volume changes resolution, frame by frame; hair that the
  simulation throws outside the box (the box is the rest bounds and a tenth).

### Cost and memory

`ms` per pass on the layered path, in the stage and views of the earlier steps (two shadowed directional lights,
default material, the sparse procedural groom of the distance series), without and with the volume.

| View | Shade, off | Hair passes, off | Voxelize | Shade | Hair passes | Frame, off | Frame | Lit vertices | Segments deposited | March samples | Volumes | Voxels | Voxel side, mm |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|
| Procedural, 0.4 m | 0.94 | 5.77 | 0.55 | 1.64 | 7.02 | 20.2 | 21.5 | 464,859 | 960,000 | 14,576,587 | 1 | 645,504 | 5 |
| Procedural, 0.8 m | 0.96 | 3.15 | 0.55 | 1.68 | 4.33 | 16.2 | 17.4 | 511,568 | 960,000 | 16,007,745 | 1 | 645,504 | 5 |
| Procedural, 1.6 m | 0.81 | 2.03 | 0.28 | 1.35 | 2.83 | 14.5 | 15.3 | 389,368 | 960,000 | 12,279,048 | 1 | 206,976 | 7 |
| Procedural, 3.2 m | 0.66 | 1.56 | 0.46 | 1.07 | 2.43 | 14.0 | 14.8 | 312,376 | 945,600 | 9,874,797 | 1 | 25,872 | 15 |
| Procedural, 6.4 m | 0.26 | 0.67 | 0.17 | 0.40 | 0.97 | 13.2 | 13.5 | 113,982 | 300,208 | 3,583,829 | 1 | 3,332 | 30 |
| Procedural, 25.6 m | 0.07 | 0.30 | 0.05 | 0.07 | 0.36 | 13.2 | 13.2 | 13,094 | 19,916 | 103,005 | 1 | 80 | 120 |
| Procedural, 100.0 m | 0.04 | 0.27 | 0.02 | 0.04 | 0.29 | 13.1 | 13.0 | 1,766 | 1,442 | 26,660 | 1 | 8 | 469 |
| `wStraight`, 0.4 m | 0.49 | 13.67 | 0.60 | 0.87 | 14.85 | 27.1 | 28.1 | 304,337 | 558,992 | 9,113,561 | 1 | 547,200 | 4 |
| `wStraight`, 0.8 m | 0.43 | 3.74 | 0.84 | 0.76 | 6.07 | 16.3 | 17.1 | 275,195 | 558,992 | 8,159,648 | 1 | 547,200 | 4 |
| `wStraight`, 1.6 m | 0.36 | 1.77 | 0.58 | 0.60 | 2.58 | 14.3 | 15.1 | 261,234 | 558,992 | 7,363,192 | 1 | 110,880 | 7 |
| `wStraight`, 3.2 m | 0.30 | 1.07 | 0.42 | 0.49 | 1.67 | 13.5 | 14.1 | 145,944 | 536,504 | 3,830,788 | 1 | 14,168 | 15 |
| `wStraight`, 6.4 m | 0.22 | 0.64 | 0.28 | 0.30 | 1.00 | 21.6 | 13.5 | 123,332 | 301,784 | 2,996,763 | 1 | 1,848 | 30 |
| `wStraight`, 25.6 m | 0.08 | 0.34 | 0.10 | 0.10 | 0.46 | 13.2 | 13.3 | 24,845 | 45,548 | 606,173 | 1 | 36 | 120 |
| `wStraight`, 100.0 m | 0.03 | 0.26 | 0.01 | 0.04 | 0.28 | 13.0 | 13.2 | 3,435 | 3,556 | 68,604 | 1 | 8 | 469 |
| Crowd, near camera | 2.06 | 3.83 | 1.14 | 3.18 | 6.09 | 15.2 | 17.4 | 1,071,262 | 2,088,192 | 25,212,926 | 73 | 175,014 | 11 to 126 |
| Crowd, far camera | 0.33 | 0.86 | 0.08 | 0.45 | 1.06 | 14.6 | 14.8 | 122,748 | 146,208 | 2,450,351 | 100 | 808 | 250 to 357 |
| Crowd, facing away | 0.09 | 0.42 | 0.00 | 0.09 | 0.42 | 11.5 | 11.6 | 0 | 0 | 0 | 0 | 0 | |

(`wStraight` at 0.8 m with the volume has its rasterizer at 4.06 ms in this run against 2.99 without, and at 6.4 m the
frame without it reads 21.6 ms: single readings, not looked into; the rasterizer does nothing different.)

- **The volume costs a hero groom 1.2 ms** (0.55 to fill, 0.7 in the shade pass) and **the crowd from its near camera
  2.3 ms** (1.14 and 1.12), on frames of 16 and 15 ms. Far away it is 0.02 to 0.1 ms, and **facing away from the
  crowd nothing**: no instance is in view, no volume is planned, and the voxelize pass records nothing.
- **Filling follows the pool's segments,** 0.5 to 0.9 ns each, the more the coarser the volume against the strands
  (contention, above): 0.55 ms for 960,000 at 5 mm, 0.46 ms for 946,000 at 15 mm. Every selected segment deposits,
  seen or not. **Marching follows the lit vertices:** 1.0 to 1.4 ns a vertex for six marches (two lights and four
  environment directions), about 0.045 ns a sample.
- **Memory.** The voxel buffer is 8.4 MB (2,097,152 voxels of 4 bytes), the volume rows 80 KB and the scatter tables
  1.5 MB: 475 MB of pooled buffers. In use: 2.6 MB for the hero groom at 96 voxels, 0.7 MB for the crowd's 73 volumes
  from the near camera, 3 KB for all hundred from the far camera, none facing away.
- **A budget the volumes do not fit** (the crowd from its near camera, 175,014 voxels wanted): at 20,000 voxels every
  voxel is 2.1 times larger (23 to 264 mm) and the passes cost 1.00 and 3.00 ms; at 2,000, 5.1 times larger, 0.56 and
  2.96 ms; at 150, where the coarsest volumes of all 73 do not fit, the 18 largest on screen keep volumes of 8 voxels
  and 55 are lit without one.

### The two defaults the earlier step left open

- **Longitudinal roughness.** `wStraight` in brown and blond at `beta_m` 0.3, 0.25, 0.2 and 0.15, with scattering:
  0.3 and 0.25 are told apart only side by side, a broad sheen over the whole head; at 0.2 a highlight band is there,
  and at 0.15 it is distinct and the hair reads as glossy. The default was left at 0.3: nothing here says which is
  right, only that 0.25 would change little and 0.2 or less is a different, shinier hair. A reference is what would
  settle it.
- **Melanin.** Black at 4, 8 and 16 is the same image: what black hair shows is not its interior. Brown at 1, 2 and 3
  goes from mid brown to near black, with 2 a dark brown. Blond at 0.08, 0.15 and 0.3 goes from ash to beige to dark
  blond; 0.15 is a pale, slightly grey blond. Red (0.6, redness 0.9) is a golden light brown and at 1.0 nearer auburn:
  it does not read as red. No preset was changed.

### What was approximated, and what a reference would settle

- Read: Zinke et al. 2008 in full (sections 3 and 4, equations 16, 17, 23 to 25 and the pseudo code of figure 5 from
  rendered pages); Karis's multiple scattering slide (39: a wrapped diffuse term tinted by `(C / luma)^(1 - shadow)`
  times the square root of the colour, an "artistic hack" by its own notes) and its notes on shadows; Tafuri's
  slides 24 to 27 (dual scattering with fibre counts from four deep opacity map layers and an attenuation table; no
  equations are given); the Indiana Jones deck's slides 47 to 60 and 67 to 70. Not read: Unreal's shader source,
  pbrt's chapter beyond what the earlier step read.
- From Zinke: the split into direct, forward scattered and backscattered light, the average attenuations and how
  they are measured, the backscattering lobe's attenuation, shift and spread, the widening of the lobes, the density
  factors. From the Indiana Jones deck: that a density volume gives soft, low-frequency self-shadowing with
  self-occlusion artifacts, which is what was found. Nothing of Karis's term is used.
- Approximated, in order of what is likely to matter: one density with no directions; every fibre on the path taken
  to lie as the shading point's does; a voxel of 4 mm and more, with the nearest voxel skipped; expected fibre counts
  with Poisson statistics in place of the paper's counts; the environment by four directions; the scalp as a shell of
  voxels; the table for the instance's material and not the strand's; the backscattering lobe's shape around the
  fibre.
- A path-traced reference of the same grooms and materials would settle: whether light hair is as bright and as
  saturated as it should be (the density factor 0.7 is the paper's, for its hair models); how dark the side of a groom
  away from the light should be, under the sun and under the sky; whether black hair's residual grey is right; and the
  roughness default.

### Scenarios and checks

**Scenarios.** All five (seven runs with their variants) pass with `HAIR_PATH=layered`, where the volume is on by
default, and on the surface path, where nothing of it runs; no check was changed. One surface run of
`hair_sim_lod.cs` failed "dollying away, the level never rises" and passed when run again: the failure the
view-following step recorded at one run in ten. `HairCoreTests` passes with the new tests, in about seven seconds.

**Invariants.** `stale_guides_drawn`, `unseen_strands_drawn` and `stale_guides` are 0 in every frame of every scenario
on both paths and in the measurement runs; no shadow lookup found no page or a coarser one; no segment was outside its
volume's box (`volume_outside`).

**Debug layer.** The earlier steps' control-pipe session on the crowd with the D3D12 debug layer on, plus
`hair.volume` through its controls (off and on, dual scattering off, nearest deposits, budgets of 2,000 and 150
voxels, no scalp, per-frame jitter, 16 voxels with 16 and 8 steps) and the six new debug views: the layer's message
ids are a subset of the earlier session's, and none names a hair resource.

## Cast shadow measurements

Measured 2026-11-28 for step A4 of stage 2 ([Shadow casting](#shadow-casting)), on the development machine at
2560x1600, DLSS at native resolution, the layered path with the density volume on, the display awake and `allowTearing`
on; times from the statistical profiler. The stage is a floor, heads of 11 cm radius 1.6 m above it and the demo's sun,
29 degrees up; a second sun height (69 degrees) is the same stage built tilted by 40 degrees, because a scenario cannot
move the demo's sun. Grooms: *dense* (the procedural drooping groom, 50,000 strands of 0.18 to 0.09 mm), *sparse* (the
same with 2,500 strands), `wCurly` (50,000 strands) and a *tuft* (40 strands). The scripts are not in the tree.

**The shadow map sets the scale of everything below.** In the demo's configuration (directional LOD bias 1.2 plus the
automatic bias of its page budget) receivers within a few metres of the camera read the fifth clipmap, and the shadow
view's own counts put its texel at about 2 cm: a dozen screen pixels at 2.5 m. 12 of the 22 clipmaps are dynamic, with
or without hair's request.

### What it looks like

- **On the ground, dense hair.** The dense groom and `wCurly` cast their whole silhouette where the head alone cast a
  small disc: as dark as the head's own shadow, with the same soft edge, and no dither noise, blocks or holes in a still
  view. Under the low sun and the high one alike. Believable against the hair's density: light does not get through
  these grooms.
- **On the ground, sparse hair.** The 2,500-strand groom adds a faint, smooth veil around the head's shadow, darkest
  where the strands hang close together: the floor under it is darker by 1.1 of 255 on average over the frame's centre,
  against 2.9 for a 12,000-strand groom and 3.2 for `wCurly` (the head's own shadow is 26 of 255 darker than the lit
  floor: the demo's ambient light is strong). Partial, as it should be, and without visible grain in a still view.
- **The tuft and a single strand: nothing.** 40 strands write 1 or 2 texels a frame. A strand 0.18 mm wide covers a
  hundredth of a 2 cm texel, and the real shadow of such a strand 1.6 m above the ground is as faint (the sun's disc
  spreads it over 15 mm). The map cannot show a thin strand's shadow close to its receiver either: see the head.
- **On the head, as configured: nothing.** With a light-coloured head, the skin not covered by hair has the same
  luma with casting off and on to 0.1 of 255 (sparse: 199.6 and 199.5; `wCurly`: 183.2 and 183.3), and to 0.3 with
  `opaque` coverage (199.2). The receiver's lookup starts two texels (4 cm) off the skin and the hair is nearer than that. No acne and no
  detached shadow, because there is no shadow.
- **On the head, with texels under 2 mm** (automatic bias off, bias 2: 1.7 mm). Under the sparse groom the skin is
  darker by 4 of 255 on average, smoothly and most where the hair is densest, with `temporal` coverage; with `fixed`
  it is a field of dark blocks, each a texel, three to five pixels across. Under `wCurly`'s fringe a shadow band lies
  on the forehead, attached to the hairline with no gap and no acne on the lit skin, its edge stepped in texels. At
  bias 3 the skin is 1.5 darker, at bias 1 (finer still) 5.3. `wCurly` then draws 33,500 strands and 718,000 segments
  into the shadow map and writes 1.1 million texels a frame at bias 2 (12 million at bias 1): the shadow view's cost
  follows the texels it is asked to fill.
- **Crawl under a still groom.** The luma of the pixels that are not hair (skin and floor) in six captures: its
  standard deviation over time, averaged over those pixels, is 0.2 to 0.5 of 255 with casting off, 0.3 to 0.7 with
  `temporal` and 0.2 to 0.8 with `fixed`, at every resolution tried. The 99th percentile over pixels is 0.9 to 1.5 off;
  under the sparse groom at the finer resolutions it is 2.3 to 4.4 with `temporal` and 1.6 to 2.3 with `fixed`; under
  `wCurly` at the default resolution it is 6.1 and 5.6, with either pattern: there the edge of the groom's shadow on the
  floor shimmers. So the pattern crawls a little where the shadow is partial and fine, below what a still capture shows;
  captures are several frames apart and say nothing about single-frame flicker.

### Level of detail

The darkening of the floor (mean over the frame's centre, of 255; two captures with casting off differ by 0.007):

| Shadow detail | sparse, 2,500 strands | 12,000 strands | `wCurly` |
|---|---|---|---|
| forced 1 (drawn strands 14,500 / 14,500 / 50,000) | 1.152 | 2.894 | 3.135 |
| forced 0.5 | 1.148 | 2.907 | 3.166 |
| forced 0.25 | 1.126 | 2.919 | 3.142 |
| forced 0.1 | 1.183 | 2.946 | 3.161 |
| automatic, `detail_scale` 2 (1,623 / 1,623 / 4,058) | 1.149 | 2.949 | 3.156 |
| automatic, `detail_scale` 1 | 1.145 | 2.963 | 3.146 |
| automatic, `detail_scale` 4 | 1.204 | 3.041 | 3.206 |
| automatic, `detail_scale` 0.25 | 1.139 | 2.875 | 3.149 |

(The two procedural grooms were in view together: their strand counts are the sum.) The automatic level is within 2%
of full detail, and a tenth of the strands within 3%; the texels written a frame are the same at every level (885 to
901, and 10,500 for `wCurly`). The darkening rises a little as strands get fewer and wider, as it must: wide strands
overlap less. With the vertex level also halved by `detail_scale`, as first built, the automatic level gave 20% less
shadow under the drooping grooms (0.92 against 1.17, 2.40 against 2.93): strands drawn along two chords cover less
ground. That is why the vertex level ignores `detail_scale`.

### Hair's own shading

Hair pixels (alpha above a half) of a close view, casting on against off, in levels of 255; "noise" is off against off:

| Groom, view | noise: mean, 99th | on: mean, 99th, over 8 | on without the cached-page read: mean, 99th, over 8 |
|---|---|---|---|
| dense, lit side | 0.16, 1.0 | 0.10, 0.7, 0 | 0.14, 1.0, 0 |
| dense, shadowed side | 0.16, 1.0 | 0.20, 1.3, 0.004% | 0.64, 7.7, 0.9% |
| dense, across the light | 0.17, 1.0 | 0.12, 1.0, 0 | 0.13, 1.0, 0 |
| `wCurly`, lit side | 0.21, 1.7 | 0.13, 1.0, 0 | 0.21, 2.0, 0.07% |
| `wCurly`, shadowed side | 0.20, 1.7 | 0.26, 3.0, 0.07% | 0.87, 10.7, 2.0% |
| `wCurly`, across the light | 0.18, 1.7 | 0.18, 2.0, 0.008% | 0.45, 7.0, 0.7% |

Hair's shading does not change with casting on, to within the captures' noise but for a few pixels in a thousand on the
side away from the sun. Without the read of the cached pages the head's shadow on the hair behind it leaks: that is the
last column. The heads here are rigid; a skinned head was not tested, and by the design would be the last column.

### Motion and off-screen casters

- **A swaying, simulated groom** (the head moving 5 cm to each side, every guide simulated): the shadow follows in every
  capture of a strip taken through the sway, with no second copy and no patch left behind; `shadow_stale_guides_drawn`
  and the main view's two checks are 0. The shadow map's passes cost 0.26 ms with the head still and 0.85 to 0.87 ms
  with it swaying, the same with casting off and on: what is redrawn is the head's own pages, 5 a frame. Hair adds
  0.11 to 0.12 ms of its own passes.
- **The same with no dynamic clipmaps** (`clodSkinnedShadowDynamicClipmapCountOverride` 0: hair's shadow is then in
  cached pages and lives by invalidation). With the head **still** and the groom simulated, the shadow map redraws 4
  pages a frame and its passes go from 0.26 to 0.85 ms: a simulated groom is invalidated every frame whether its hair
  moves or not. Swaying: 5 pages, 0.86 ms. That is what invalidation costs when hair is beyond the dynamic clipmaps;
  within them it costs nothing.
- **The crowd swaying** (100 heads, rigid grooms): the shadow map redraws 67 pages a frame from the near camera and 17
  from the far one, and its passes cost 0.96 and 0.68 ms against 0.32 still, the same with casting off and on: the
  heads' own movement. Hair enqueues 200 bounds in a frame the heads moved, none of which reach a dynamic clipmap.
- **A groom out of view whose shadow is in view** (the camera over its shadow on the floor, the head behind it,
  simulation on): 3,553 strands are drawn into the shadow map and none into the frame, all of them on the rigid pose
  (`shadow_unseen_strands` 3,553), and the main view's checks stay 0. Turning the camera to the head, the floor's mean
  difference from its final state is 0.57 of 255 in the first capture, 0.32 sixteen frames later and 0.28 to 0.31
  from then on (two captures of a simulated groom at rest differ by about that much): the shadow settles from the
  rigid shape to the simulated one within a quarter of a second, by a few millimetres with the default stiffness.
- **A floor turned and turned back** (the stage tilted by 40 degrees and returned) leaves the spheres without any
  shadow, with hair's casting off as well as on. It is the shadow map's, and not looked into; the stage is built
  tilted instead.

### Cost and memory

GPU time in ms. "Shade" is the shade pass with casting off and on (the two lookups in place of one); the shadow map's
own passes (culling, rasterization, clear, compose, mark, invalidate) are 0.31 to 0.33 ms in every row but the swaying
ones above, off and on.

| View | `ShadowSelect` | `ShadowEvaluate` | `ShadowRaster` | Sum | Shade | Clusters kept | Strands (of the main view's) | Segments | Texels written |
|---|---|---|---|---|---|---|---|---|---|
| dense groom, 0.8 m | 0.026 | 0.021 | 0.021 | 0.07 | 2.27 to 2.31 | 1,024 of 1,024 | 3,553 (50,000) | 14,180 | 3,164 |
| dense groom, 3.2 m | 0.025 | 0.021 | 0.020 | 0.07 | 1.42 to 1.50 | 1,024 | 3,553 (48,509) | 14,180 | 3,155 |
| dense groom, 25.6 m | 0.025 | 0.017 | 0.018 | 0.06 | 0.11 to 0.11 | 1,024 | 2,174 (7,684) | 4,340 | 1,092 |
| `wStraight`, 0.8 m | 0.026 | 0.021 | 0.015 | 0.06 | 0.72 to 0.70 | 1,024 | 3,269 (50,000) | 16,774 | 10,605 |
| `wStraight`, 25.6 m | 0.026 | 0.017 | 0.022 | 0.07 | 0.11 to 0.11 | 1,024 | 2,029 (7,160) | 5,125 | 3,808 |
| crowd, near | 0.031 | 0.187 | 0.220 | 0.44 | 3.34 to 3.43 | 22,528 of 22,528 | 87,624 (293,838) | 244,977 | 25,395 |
| crowd, far | 0.031 | 0.147 | 0.057 | 0.24 | 0.46 to 0.48 | 22,528 | 30,932 (99,004) | 30,932 | 3,234 |
| crowd, facing away | 0.028 | 0.044 | 0.019 | 0.09 | 0.10 | 1,834 | 8,514 (0) | 26,038 | 1,168 |
| crowd, facing away, shadows in view | 0.028 | 0.057 | 0.029 | 0.11 | 0.10 | 3,626 | 16,696 (0) | 51,412 | 3,629 |
| crowd, near, simulated and swaying | 0.031 | 0.421 | 0.225 | 0.68 | 3.28 to 3.40 | 22,528 | 87,624 (293,838) | 244,977 | 25,545 |

- **What it scales with.** `ShadowSelect` with the clusters of the active instances (one thread each, a constant here);
  `ShadowEvaluate` with the strands kept, more when they are skinned to guides; `ShadowRaster` with the kept segments
  times the clipmaps each is drawn into, and with the texels they cover. All three follow the shadow pages the frame
  draws under hair, not the hair in view: facing away from the crowd costs 0.09 ms for the 8 grooms in a hundred whose
  shadows share a drawn page with something in view, and 0.11 ms with the last row's shadows in view.
- **Not zero when nothing is in view** because a page is metres across: clusters over a drawn page are kept whether
  or not the texels they shadow are seen.
- **The shade pass** gains up to about 0.1 ms near (the single-texel read of the cached pages per lit vertex: -0.02
  to 0.12 ms over the rows above, with a confidence half-width of 0.03) and nothing measurable far.
- **Memory.** Four buffers, 38.3 MB: the shadow pool 32.0 MB and its segment ids 4.0 MB, the shadow cluster list 2.0 MB
  and its masks 0.25 MB. The pooled total is 513 MB. The crowd near the camera uses 332,600 of the pool's 1,048,576
  rows. The list was 16,384 rows at first and the crowd overflowed it (22,528 clusters): it now has the main list's
  65,535.

### What a dithered single depth can and cannot hold

- It **can** hold the shadow of hair that is dense along the light: enough strands over every texel that none stays
  open, which is every groom here but the sparse one. The result is the silhouette's shadow at the shadow map's own
  resolution and softness, the same at every level of detail (the table above).
- It **can** hold a partial shadow *in aggregate*: the share of texels left open equals the light a thin layer lets
  through, and the upscaler averages a pattern that changes every frame (1.1 of 255 under the sparse groom, smooth in a
  still view; a little crawl, measured above). It needs the pages redrawn every frame, which the dynamic clipmaps
  give; a cached page holds one frozen pattern, which at these texel sizes is a field of blocks (the `fixed` capture).
  Beyond the dynamic clipmaps sparse hair's shadow is therefore blocky; nothing redraws it there, and it was not
  measured at such a distance.
- It **cannot** hold anything finer than a texel: no strand's own shadow, no strand-on-skin contact shadow (a texel is
  2 cm here and the lookup starts two texels off the surface: nothing within 4 cm), no soft gradation across a
  hairline other than through the dither.
- It **cannot** say what is behind hair: one depth is the nearest caster's. That is why hair's own shading reads the
  cached pages for the head, and why a skinned head, which shares the dynamic layer with hair, is not seen by its own
  hair.
- It **cannot** carry colour or the light hair scatters forward: the shadow of blond hair is as grey as that of black
  hair with the same strands.

### Scenarios and checks

- All seven scenario runs (`hair_single.cs`, `hair_lod_sweep.cs` rigid and simulated, `hair_sim.cs` with `wStraight`,
  `hair_sim_lod.cs`, `hair_crowd.cs` simulated and not) pass on the layered path with shadow casting on (its default)
  and on the surface path, where hair casts nothing; no check was changed. The `hair_sim_lod.cs` dolly failure seen
  once in ten runs earlier did not recur in these two runs. `HairCoreTests` passes.
- In every measured view `stale_guides_drawn`, `unseen_strands_drawn`, `shadow_stale_guides_drawn` and
  `shadow_overflow_clusters` are 0. The shadow pool does overflow when asked for more than it holds: the crowd's
  million strands at `force_detail` 1 drop 16,749 of 22,528 clusters, counted.
- A session under the D3D12 debug layer, driven over the control pipe (the crowd, swaying, every `hair.shadows` control
  in turn, the shadow map without dynamic clipmaps, then simulated): no validation message names hair.

## Rasterizer cost measurements

Measured on 2026-11-28 for the fifth step of the second stage: [the culled rasterizer](#the-culled-rasterizer) and
[hidden clusters](#hidden-clusters), against the direct rasterizer on the layered path. Same machine, conditions and
method as [Layered path measurements](#layered-path-measurements): raster mode, the display awake, uncapped, times
from the statistical profiler at a 3% half-width, counters as means over 32 consecutive frames, image differences of
8-bit luma of presented frames. Render resolution is 2560x1600 (DLSS with render equal to output) unless a row says
DLSS Quality, which renders 1707x1067 for the same output. `wStraight` and `wCurly` are Cem Yuksel's models (50,000
strands each) on an 18 cm head; "0.4 m" is the camera's distance from the head's middle, at which the groom fills the
view. The scripts are not in the tree.

**What the step was asked for.** About 1.5 ms of rasterizer with `wStraight` filling the view at 2560x1600, about 1 ms
at a normal upscaled resolution, and 2 to 3 ms for all of hair's rendering in such a close-up; before it the
rasterizer took 12.3 ms there.

**What it reached.** "Rasterizer" is `Hair::Classify` plus `Hair::Raster`; "all six" adds voxelize, shade list, shade
and composite.

| `wStraight` at 0.4 m | Direct rasterizer (before) | Culled, jitter on (in use) | Culled, jitter off | Target |
|---|---:|---:|---:|---:|
| Rasterizer, 2560x1600 | 12.06 | 3.63 | 1.86 | about 1.5 |
| Rasterizer, DLSS Quality (1707x1067) | 4.89 | 1.91 | 0.95 | about 1 |
| All six, 2560x1600 | 14.39 | 5.74 | 3.42 | 2 to 3 |
| All six, DLSS Quality | 6.85 | 3.48 | 2.07 | 2 to 3 |

**The targets are not met in use.** With the camera's jitter on, which is how every frame is drawn, the rasterizer is
3.3 times faster than it was and 2.1 ms over its target at 2560x1600. The figures that do meet or approach
the targets are those with the jitter off, which is what the profiler measures unless told otherwise (next section),
and they hold only for a still camera with no upscaler jitter. Both sets hold only for hair whose strands are about a
pixel wide on screen, which is what these two models are at this distance (0.3 mm strands, four times a real hair's);
for hair of real width the step bought nothing ([Fine hair](#fine-hair)).

### The camera's jitter, and what the profiler measures

A profile run puts the renderer in its deterministic sampling mode, which turns the camera's sub-pixel jitter off
(`Renderer::SetDeterministicSamplingMode`) and leaves it off for the rest of the session, while the `enableJitter`
setting still reads true. **Every profiled time in this document before this section was measured without jitter.**
That did not matter to passes whose work does not depend on the frame before. It matters to the culled rasterizer,
whose first pass is chosen from the frames before: with jitter each frame samples the hair at different sub-pixel
places and sees through different gaps between strands. The rows marked "jitter on" turn the setting off and on again
just after a profile run starts, which puts the jitter back for the run.

| View | Direct: raster, all six | Culled, jitter on: classify + raster, all six | Culled, jitter off: classify + raster, all six | First-pass chunks, millions: on, off | Footprint pixels past the depths, millions: direct, on, off | Late chunks drawn a frame: on, off | Strands in the pool: on, off |
|---|---:|---:|---:|---:|---:|---:|---:|
| `wStraight`, 0.4 m | 12.06, 14.39 | 3.63, 5.74 | 1.86, 3.42 | 2.94, 0.74 | 65.1, 7.5, 4.5 | 148,764, 31 | 46,644, 28,933 |
| `wStraight`, 0.6 m | 4.05, 5.88 | 3.07, 4.87 | 1.63, 3.06 | 3.42, 1.23 | 30.5, 9.9, 5.3 | 55,786, 1,318 | 50,000, 43,540 |
| `wStraight`, 0.8 m | 2.79, 4.25 | 2.89, 4.35 | 2.02, 3.24 | 3.21, 1.69 | 22.7, 15.7, 9.9 | 6,950, 2,754 | 50,000, 49,802 |
| `wCurly`, 0.4 m | 9.95, 13.07 | 2.87, 5.46 | 1.51, 3.19 | 2.38, 0.59 | 69.5, 4.9, 3.3 | 125,248, 60 | 46,484, 31,478 |
| `wCurly`, 0.6 m | 3.80, 6.76 | 3.39, 6.25 | 1.77, 4.00 | 4.17, 1.32 | 34.0, 11.1, 5.2 | 54,228, 3,515 | 49,998, 47,139 |
| `wCurly`, 0.8 m | 2.57, 5.28 | 3.01, 5.69 | 1.81, 4.10 | 4.37, 1.73 | 25.4, 16.0, 8.0 | 12,637, 7,688 | 50,000, 49,729 |
| Fine dense groom, 0.4 m | 9.22, 15.46 | 10.81, 16.83 | 10.62, 16.61 | 9.90, 9.54 | 61.6, 52.9, 51.4 | 1,341,586, 1,062,197 | 105,305, 105,194 |
| DLSS Quality: `wStraight`, 0.4 m | 4.89, 6.85 | 1.91, 3.48 | 0.95, 2.07 | 2.25, 0.57 | 32.0, 4.5, 2.2 | 101,566, 98 | 46,898, 30,959 |
| DLSS Quality: `wCurly`, 0.4 m | 4.06, 7.22 | 1.94, 4.57 | 1.16, 3.22 | 2.05, 0.70 | 34.4, 3.5, 2.1 | 90,065, 8,558 | 49,136, 42,382 |

- **The direct rasterizer does not care**; the culled one does twice the work with the jitter on: three to four times
  the chunks in its first pass, and 1.6 times the footprint pixels past the hidden depths.
- Why: a tile's guess is the largest hidden depth of its 64 pixels over the last frames, and one pixel that looks
  through a gap to a deep strand, in one jitter of the cycle, sets it. Without jitter the same gaps are there every
  frame and the guess settles on them; with it the guess is their union over the cycle.
- Three other guesses were built and measured under jitter on `wStraight` at 0.4 m, and none was faster: the last
  frame's tile depths alone (`hint_decay` 0: the first pass shrinks to 2.1 million chunks and the late pass draws 1.5
  million, 3.2 ms); tiles of 4 pixels (half the pixels walked, twice the chunks to sort, 3.5 ms and 0.65 ms of
  classifying); and a stamp per segment, set by the rasterizer or by the composite for the segments a pixel shows,
  with the first pass drawing those stamped in the last 24 frames (2.4 to 2.6 million chunks, 3.4 to 3.5 ms). The
  segments shown over a jitter cycle are about three times those one frame shows, and the first pass draws them in no
  order, so most of them pass the hidden depth before the strand that hides them is drawn. The segment stamps were
  taken out again.
- What would help, not built: a guess per jitter phase for a still camera (the cycle is 8 phases at this resolution
  and repeats exactly), and a first pass in two steps, the strands shown last frame and then the rest.

### What each change bought

`wStraight` and `wCurly` at 0.4 m, 2560x1600, **jitter off**, one control changed at a time from the top down, on the
build before the last change to the guess (which costs these rows about 0.1 ms). "Reference" is the culled rasterizer
with nothing culled and every strand kept, which is what the image comparisons are against. Times in ms; "per hair
pixel" is over the pixels that end up showing hair (1.86 million for `wStraight`, 1.21 million for `wCurly`).

| `wStraight` | Classify | Raster | Voxelize | Shade | Composite | All six | Looked at / hair px | Pass the depths | Coverage adds | Image: mean, worst block |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|
| Reference: chunks, nothing culled | 0.29 | 11.73 | 0.60 | 0.79 | 0.88 | 14.30 | 40.5 | 35.0 | 35.0 | itself again: 0.007, 2.5 |
| Direct rasterizer | 0.00 | 11.37 | 0.60 | 0.76 | 0.84 | 13.60 | about 114 | 35.0 | 35.0 | 0.008, 2.5 |
| + a strand that covers its pixel hides (one pass) | 0.28 | 4.30 | 0.60 | 0.68 | 0.88 | 6.75 | 40.5 | 5.2 | 1.0 | 0.009, 2.5 |
| + saturated coverage hides (one pass) | 0.28 | 4.37 | 0.60 | 0.67 | 0.88 | 6.82 | 40.5 | 5.0 | 0.9 | 0.009, 2.5 |
| Two passes, first: a rank prefix | 0.24 | 4.52 | 0.60 | 0.66 | 0.88 | 6.91 | 25.8 | 4.5 | 0.8 | 0.009, 2.5 |
| Two passes, first: what the frame before saw | 0.26 | 1.70 | 0.60 | 0.32 | 0.85 | 3.75 | 5.1 | 2.4 | 0.5 | 0.009, 2.5 |
| Two passes, first: both | 0.27 | 2.39 | 0.60 | 0.42 | 0.86 | 4.56 | 10.1 | 3.3 | 0.6 | 0.009, 2.5 |
| ... the frame before, without the saturation rule | 0.25 | 1.64 | 0.60 | 0.32 | 0.85 | 3.68 | 5.1 | 2.4 | 0.5 | 0.009, 2.5 |
| + hidden clusters at a quarter (the default) | 0.21 | 1.64 | 0.34 | 0.32 | 0.85 | 3.37 | 5.1 | 2.4 | 0.5 | 0.009, 2.5 |

| `wCurly` | Classify | Raster | Voxelize | Shade | Composite | All six | Looked at / hair px | Pass the depths | Coverage adds | Image: mean, worst block |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|
| Reference: chunks, nothing culled | 0.37 | 10.40 | 1.13 | 1.51 | 0.62 | 14.08 | 68.4 | 57.4 | 57.4 | itself again: 0.023, 3.1 |
| Direct rasterizer | 0.00 | 10.07 | 1.13 | 1.62 | 0.61 | 13.48 | over 100 | 57.4 | 57.4 | 0.026, 3.3 |
| + a strand that covers its pixel hides (one pass) | 0.38 | 3.49 | 1.13 | 1.23 | 0.63 | 6.90 | 68.3 | 5.8 | 1.1 | 0.028, 4.0 |
| + saturated coverage hides (one pass) | 0.38 | 3.54 | 1.13 | 1.26 | 0.63 | 6.99 | 68.3 | 5.7 | 1.0 | 0.029, 4.1 |
| Two passes, first: a rank prefix | 0.32 | 3.04 | 1.13 | 1.19 | 0.63 | 6.36 | 33.1 | 4.8 | 0.9 | 0.031, 4.2 |
| Two passes, first: what the frame before saw | 0.34 | 1.33 | 1.14 | 0.60 | 0.62 | 4.07 | 6.1 | 2.7 | 0.5 | 0.032, 4.1 |
| Two passes, first: both | 0.35 | 1.84 | 1.13 | 0.81 | 0.62 | 4.80 | 14.8 | 3.9 | 0.7 | 0.032, 4.3 |
| ... the frame before, without the saturation rule | 0.34 | 1.33 | 1.14 | 0.61 | 0.61 | 4.07 | 6.1 | 2.8 | 0.5 | 0.033, 4.3 |
| + hidden clusters at a quarter (the default) | 0.27 | 1.25 | 0.72 | 0.60 | 0.61 | 3.49 | 6.1 | 2.8 | 0.5 | 0.033, 4.4 |

- **Chunks alone buy nothing.** One thread a chunk with every chunk drawn costs what one thread a segment did: the time
  is in the pixels, not in idle lanes. Lane occupancy is 0.66 (`wStraight`) and 0.59 (`wCurly`) with every chunk
  drawn, and 0.80 and 0.64 in the first pass of the last rows. The Indiana Jones rasterizer reports 0.45 rising to 0.80
  with its pixel request stacks, for a factor of two; here the lanes were not the limit, and the stacks were not built.
- **A strand that hides what is behind it is the largest single step**: 11.7 to 4.3 ms in one pass, with the order the
  threads happen to run in. The pixels looked at are the same 40 a hair pixel, but 5 of them pass the hidden depth
  where 35 did, and the coverage adds fall from 35 a hair pixel to 1: a strand that covers its pixel whole marks it and
  adds nothing.
- **Drawing what the frames before saw first is the second**: 4.3 to 1.7 ms. The pixels looked at fall from 40 a hair
  pixel to 5, because a chunk the tile depths hide is not walked at all, and those that pass the hidden depth from 5 to
  2.4. The rank prefix as the first pass does much less (4.5 ms, 26 pixels looked at): an eighth of the strands leaves
  holes that the late pass, the slower of the two, then fills. Both together are worse than the frames before alone
  (2.4 ms): the prefix adds chunks the frames before knew to be hidden. **With jitter on this second step is worth
  less**: the final rasterizer is at 3.6 ms (`wStraight`) and 2.9 ms (`wCurly`), not 1.9 and 1.5.
- **The saturation rule does nothing for these two** (their strands are opaque one by one) and costs 0.05 ms. It is
  what culls where strands are just under a pixel wide.
- **Hidden clusters** take three quarters of the strands of 591 of `wStraight`'s 1,024 clusters and 517 of `wCurly`'s
  out of the pool (50,000 strands to 28,800 and 31,500): 0.26 and 0.41 ms less voxelizing, 0.05 and 0.07 ms less
  classifying, and evaluation falls with it (0.17 to 0.09 ms, 0.60 to 0.33). With jitter on fewer clusters stay
  hidden (about 300 of `wStraight`'s, 45,000 strands): a cluster counts as seen when any pixel of it passes the hidden
  depth, and under jitter more are drawn before what hides them.
- **The shade list follows the rasterizer**: 245,000 lit vertices to 80,000 (`wStraight`), 0.79 to 0.32 ms of shading,
  because a hidden strand no longer marks its vertices.
- **The image does not change**, to within what two captures of the reference differ by: a mean of 0.007 to 0.03
  levels, a 99.9th percentile of 1 to 5 and a worst 16x16 block of 2.5 to 4.5 in every row, the reference's own
  repeat included (the columns drift upward together over the run).

**Coverage only where it is used** (the third required item) is the marked pixel: a strand that covers its pixel whole
adds nothing, and the composite reads the mark. Adds fall from 35 a hair pixel to 0.5. A1's `coverage_saturation` lost
10% to 25% on sparse hair because it paid a load of the coverage texel on every footprint pixel to save an add on few;
here the test is the load of the hidden depth, which replaces the load of the opaque depth the rasterizer made anyway.
For strands thinner than a pixel the adds are all still made: every one of them is used (below).

### Where the final rasterizer's time is

`wStraight` at 0.4 m, 2560x1600, per pixel that shows hair:

| | Direct | Culled, jitter off | Culled, jitter on |
|---|---:|---:|---:|
| Footprint pixels looked at | about 114 | 5.1 | 19.4 |
| ... that pass the opaque and hidden depths | 35.0 | 2.4 | 4.0 |
| Coverage adds | 35.0 | 0.5 | |
| Layer writes (a pixel under several strands counts for each) | 7.9 to 9.5 | 2.4 | |
| Chunks drawn by the first pass, millions (of 4.6 to 7.2 in the frame) | | 0.74 | 2.94 |
| Late chunks found not hidden, and drawn | | under 10,000 | 148,764 |

- The first pass draws 2.4 strands a hair pixel where 1 would do, and 4 with jitter: it draws every chunk in front of
  the *largest* hidden depth of an 8x8 tile, in no order, so the strands between the nearest and the farthest surface
  of a tile all pass until the nearest has been drawn. With 16-pixel tiles it was 2.8 and 0.15 ms more (jitter off).
- The late pass's tests of 3.9 million hidden chunks cost 0.03 to 0.1 ms (measured by turning it off), and the classify
  pass 0.21 to 0.27 ms: time spent on hair that is not drawn.
- The rest is the first pass's memory traffic: a load of the hidden depth for every pixel looked at, and for those that
  pass an atomic minimum on it, a load of the third layer and one to three atomic minimums on the layers; then the
  per-frame clears of five full-screen targets and the two passes over the hair's tiles.
- **The composite's time has two values** between rows of one session, 0.39 and 0.85 ms at 2560x1600 with the same
  hair on screen, on both rasterizers; which one a row gets was not explained. Totals carry whichever the row had.

### Where it is used, and where it loses

The culled rasterizer is the faster of the two only where hair hides hair strand by strand. Forced on everywhere
against the direct one (jitter off, on an earlier build of this step, as an indication):

| View | Direct: raster | All six | Culled, forced: classify + raster | All six | | Strands in the pool | Footprint pixels past the depths, millions |
|---|---:|---:|---:|---:|---|---:|---:|
| `wStraight`, 0.4 m | 12.76 | 14.63 | 1.82 | 2.94 | | 50,000, 29,279 | 65.1, 4.5 |
| 0.8 m | 2.87 | 4.36 | 2.97 | 4.45 | | 50,000, 50,000 | 22.7, 16.1 |
| 3.2 m | 0.52 | 1.46 | 0.79 | 1.69 | | 47,878, 47,878 | 5.5, 4.0 |
| 25.6 m | 0.19 | 0.46 | 0.32 | 0.61 | | 7,160, 7,160 | 0.1, 0.1 |
| `wCurly`, 0.4 m | 10.93 | 14.19 | 1.51 | 3.20 | | 50,000, 31,875 | 69.5, 3.3 |
| 0.8 m | 2.83 | 5.80 | 3.27 | 6.17 | | 50,000, 50,000 | 25.4, 17.6 |
| Sparse procedural groom, 0.4 m | 3.47 | 6.70 | 3.78 | 6.78 | | 30,000, 26,817 | 15.4, 15.4 |
| 0.8 m | 1.48 | 3.88 | 1.83 | 4.24 | | 30,000, 28,082 | 8.5, 8.5 |
| 3.2 m | 0.42 | 2.04 | 0.73 | 2.30 | | 29,550, 28,335 | 2.1, 2.1 |
| 100 m | 0.17 | 0.31 | 0.30 | 0.44 | | 1,442, 1,412 | 0.0, 0.0 |
| Fine dense groom, 0.4 m | 9.60 | 15.89 | 9.77 | 15.65 | | 120,000, 104,791 | 61.6, 46.5 |
| 1.6 m | 1.85 | 5.83 | 2.62 | 6.22 | | 120,000, 111,265 | 17.0, 13.2 |
| Crowd, near camera | 1.05 | 5.87 | 1.75 | 6.11 | | 293,838, 267,265 | 6.5, 6.5 |
| Crowd, far camera | 0.26 | 0.95 | 0.46 | 1.17 | | 99,004, 90,161 | 0.2, 0.2 |
| Crowd, facing away | 0.20 | 0.42 | 0.36 | 0.58 | | 0, 0 | 0.0, 0.0 |

So `raster` `auto` picks by the strand width on screen: the culled rasterizer from `auto_width_pixels` (the groom's
widest strand, at the distance of the middle of its bounds), the direct one below. Around the threshold, with jitter
on: at 0.85 pixels (0.6 m) the culled rasterizer is ahead (`wStraight` 3.07 ms against 4.05, `wCurly` 3.39 against 3.80), and at 0.64 pixels (0.8 m) it is behind (2.89 against 2.79, 3.01 against 2.57), so the default is 0.75. Without jitter it is ahead at both. The rows are in the table above.

With `auto`, every view outside the close-ups costs what it did (jitter off; the direct rasterizer's time does not
depend on it):

| View | Direct: raster | All six | `auto`: classify + raster | All six | Rasterizer | Strands in the pool | Footprint pixels past the depths, millions |
|---|---:|---:|---:|---:|---|---:|---:|
| Sparse procedural groom, 0.4 m | 3.41 | 6.70 | 3.46 | 6.74 | direct | 30,000, 30,000 | 15.4, 15.4 |
| 0.8 m | 1.44 | 4.09 | 1.44 | 4.01 | direct | 30,000, 30,000 | 8.5, 8.5 |
| 1.6 m | 0.69 | 2.46 | 0.70 | 2.54 | direct | 30,000, 30,000 | 4.2, 4.2 |
| 3.2 m | 0.43 | 2.15 | 0.43 | 2.11 | direct | 29,550, 29,550 | 2.1, 2.1 |
| 6.4 m | 0.24 | 0.90 | 0.24 | 0.92 | direct | 18,763, 18,763 | 0.7, 0.7 |
| 25.6 m | 0.17 | 0.38 | 0.16 | 0.37 | direct | 4,979, 4,979 | 0.0, 0.0 |
| 100 m | 0.16 | 0.30 | 0.16 | 0.30 | direct | 1,442, 1,442 | 0.0, 0.0 |
| `wStraight`, 0.4 m | 11.74 | 13.57 | 1.82 | 2.89 | culled | 50,000, 28,823 | 65.1, 4.5 |
| 0.8 m | 2.89 | 4.46 | 2.89 | 4.46 | direct | 50,000, 50,000 | 22.7, 22.7 |
| 1.6 m | 1.14 | 2.46 | 1.15 | 2.50 | direct | 50,000, 50,000 | 11.4, 11.4 |
| 3.2 m | 0.55 | 1.54 | 0.55 | 1.59 | direct | 47,878, 47,878 | 5.5, 5.5 |
| 6.4 m | 0.28 | 0.96 | 0.28 | 0.96 | direct | 26,663, 26,663 | 1.6, 1.6 |
| 25.6 m | 0.19 | 0.46 | 0.19 | 0.46 | direct | 7,160, 7,160 | 0.1, 0.1 |
| 100 m | 0.17 | 0.30 | 0.16 | 0.29 | direct | 2,183, 2,183 | 0.0, 0.0 |
| `wCurly`, 0.4 m | 10.59 | 13.79 | 1.53 | 3.18 | culled | 50,000, 31,114 | 69.5, 3.4 |
| 0.8 m | 2.75 | 5.57 | 2.78 | 5.68 | direct | 50,000, 50,000 | 25.4, 25.4 |
| Crowd, near camera | 1.07 | 5.95 | 1.07 | 5.96 | direct | 293,838, 293,838 | 6.5, 6.5 |
| Crowd, far camera | 0.25 | 0.94 | 0.25 | 0.94 | direct | 99,004, 99,004 | 0.2, 0.2 |
| Crowd, facing away | 0.20 | 0.40 | 0.19 | 0.40 | direct | 0, 0 | 0.0, 0.0 |
| DLSS Quality: `wStraight`, 0.4 m | 4.60 | 6.45 | 0.93 | 2.05 | culled | 50,000, 30,687 | 32.0, 2.2 |
| DLSS Quality: `wCurly`, 0.4 m | 4.20 | 7.54 | 0.98 | 2.65 | culled | 50,000, 35,975 | 34.4, 1.9 |
| DLSS Quality: `wCurly`, 0.8 m | 1.65 | 4.02 | 1.65 | 4.03 | direct | 50,000, 50,000 | 17.0, 17.0 |
| DLSS Quality: fine dense groom, 0.4 m | 5.65 | 10.99 | 5.53 | 10.82 | direct | 120,000, 120,000 | 41.1, 41.1 |
| DLSS Quality: fine dense groom, 1.6 m | 1.28 | 5.38 | 1.28 | 5.51 | direct | 118,233, 118,233 | 11.3, 11.3 |
| DLSS Quality: crowd, near camera | 0.57 | 3.52 | 0.57 | 3.54 | direct | 209,775, 209,775 | 3.5, 3.5 |
| DLSS Quality: crowd, far camera | 0.15 | 0.65 | 0.15 | 0.65 | direct | 69,500, 69,500 | 0.1, 0.1 |
| DLSS Quality: crowd, facing away | 0.11 | 0.30 | 0.12 | 0.30 | direct | 0, 0 | 0.0, 0.0 |
| DLSS Quality: crowd, fly-through | 0.44 | 2.95 | 0.45 | 3.00 | direct | 77,791, 77,550 | 1.6, 1.6 |

### Fine hair

The two reference models have strands of 0.3 mm. A groom of 120,000 strands of 88 to 66 micrometres, about a real
head's, at the same 0.4 m has strands a third of a pixel wide, and **costs 15 to 17 ms, with either rasterizer**:

| Fine dense groom | Evaluate | Voxelize | Raster | Shade | Composite | Hair pixels | Footprint pixels past the depths | Lit vertices |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| 0.4 m, 2560x1600 | 1.55 | 1.98 | 9.19 | 3.53 | 0.54 | 2,091,715 | 61,563,592 | 1,016,514 |
| 1.6 m, 2560x1600 | 1.58 | 1.22 | 1.84 | 2.52 | 0.09 | 130,136 | 17,020,621 | 749,741 |
| 0.4 m, DLSS Quality | 1.31 | 2.02 | 5.65 | 2.99 | 0.23 | 945,364 | 41,071,265 | 864,128 |

- No strand covers a pixel, so none hides anything by itself, and a pixel's opacity is the sum of some thirty strands'
  coverage: 61.6 million footprint pixels pass the opaque depth for 2.09 million hair pixels, 29 each, at a coverage of
  a third. The saturation rule can stop at 10 pixels' worth, which is itself 30 strands. With the culled rasterizer
  forced, 47 million still pass and the time is the same.
- What brings the cost down is fewer, wider strands: with the detail level forced (`hair.lod` `force_detail`), which
  widens the kept strands by the same factor, the same view costs 13.6 ms at 0.7, 10.3 at 0.5 and 5.6 at 0.35 (jitter
  off), where strands reach a pixel and the culled rasterizer takes hold (rasterizer 2.3 ms, 6.1 million footprint
  pixels in place of 52 million). It also changes the picture: at 0.35 the strands are visibly coarser, at 0.5 a
  little. This is what the Indiana Jones renderer's budgets do (2,000 segments a 64x64 tile, 2 million a frame, strand
  count traded for thickness), and it is the change this step did not build.
- The select pass's detail rule cannot do it as it is: it looks at how far apart a cluster's strands are across the
  view, 3.4 pixels here, and not at how many lie behind one another.

### Reveal cases

The frames before are only a guess at what to draw first; what the first pass leaves out is tested against the frame's
own hidden depths. The check is what the composite shows, under motions that make the guess as wrong as it can be,
with the culled rasterizer (hidden clusters on) against the reference (nothing culled, every strand): the hair alpha
summed over the frame, the pixels holding hair and the pixels taking hair's depth, as means over 320 frames. These
runs are not profiled, so the jitter is on.

| Groom | Motion | Hair alpha, culled over reference | Hair pixels | Depth pixels | Late layer writes a frame: mean, most | Footprint pixels past the depths: culled, reference | Strands in the pool, culled |
|---|---|---:|---:|---:|---:|---:|---:|
| `wStraight`, 0.6 m | Still | 1.00000 | 1.00000 | 1.00000 | 1,160, 2,383 | 10.7 M, 30.5 M | 50,000 |
| `wStraight`, 0.6 m | A cut every frame | 1.00000 | 1.00000 | 1.00000 | 4,523, 21,294 | 13.4 M, 29.9 M | 50,000 |
| `wStraight`, 0.6 m | A cut every 3 frames | 1.00000 | 1.00000 | 1.00000 | 9,490, 100,191 | 14.0 M, 29.9 M | 49,998 |
| `wStraight`, 0.6 m | Orbit, 6 degrees a frame | 1.00891 | 1.00885 | 1.00885 | 6,210, 46,148 | 14.9 M, 31.2 M | 49,999 |
| `wStraight`, 0.6 m | Orbit, 20 degrees a frame | 0.99582 | 0.99584 | 0.99584 | 2,540, 16,502 | 15.7 M, 31.4 M | 50,000 |
| `wStraight`, 0.6 m | Head turning 60 degrees each way, 40 frames a cycle | 0.99940 | 0.99943 | 0.99943 | 17,333, 442,754 | 15.6 M, 31.3 M | 49,997 |
| `wStraight`, 0.6 m | Camera panning the groom out of view and back, 30 frames a cycle | 0.99256 | 0.99256 | 0.99255 | 69,542, 640,430 | 5.6 M, 23.1 M | 47,654 |
| `wStraight`, 0.6 m | Simulated, head swinging 12 cm each way | 0.99988 | 0.99988 | 0.99988 | 2,153, 14,073 | 14.0 M, 30.7 M | 50,000 |
| `wCurly`, 0.5 m | Still | 1.00000 | 1.00000 | 1.00000 | 1,300, 2,012 | 3.4 M, 44.8 M | 45,130 |
| `wCurly`, 0.5 m | A cut every frame | 1.00000 | 1.00000 | 1.00000 | 5,343, 42,214 | 6.5 M, 37.5 M | 49,441 |
| `wCurly`, 0.5 m | A cut every 3 frames | 1.00051 | 1.00051 | 1.00050 | 34,225, 510,112 | 6.5 M, 37.5 M | 49,500 |
| `wCurly`, 0.5 m | Orbit, 6 degrees a frame | 1.03716 | 1.03698 | 1.03698 | 17,392, 68,807 | 6.9 M, 41.2 M | 49,512 |
| `wCurly`, 0.5 m | Orbit, 20 degrees a frame | 0.99692 | 0.99695 | 0.99695 | 37,802, 144,756 | 7.3 M, 42.3 M | 49,928 |
| `wCurly`, 0.5 m | Head turning 60 degrees each way, 40 frames a cycle | 1.00209 | 1.00209 | 1.00209 | 40,233, 1,031,833 | 6.6 M, 42.7 M | 49,476 |
| `wCurly`, 0.5 m | Camera panning the groom out of view and back, 30 frames a cycle | 0.98418 | 0.98418 | 0.98418 | 17,025, 296,937 | 3.6 M, 35.8 M | 35,642 |
| `wCurly`, 0.5 m | Simulated, head swinging 12 cm each way | 1.00268 | 1.00275 | 1.00275 | 16,225, 110,424 | 4.5 M, 45.3 M | 42,867 |

- **A cut every frame** (the camera alternating between the front and a view from 140 degrees round) **gives the same
  sums to five figures**, as the still view does. The frames are the same two in both runs, so this row is a
  comparison of like with like; so is `cut every 3 frames` but for which of the two views the sample holds more of.
- The orbit, turn, pan and swing rows compare two runs whose frames are not the same poses; the reference against itself, run the same way on `wStraight`, gives 1.009 (orbit at 6 degrees), 0.998 (at 20), 1.0003 (turn), 0.993 (pan) and 0.999 (swing), so `wStraight`'s rows say only that the two agree to what two such runs differ by. The reference was not run against itself on `wCurly`, whose orbit row is 3.7% off (3.3% on an earlier build of this step): the samples are 320 frames of a 60-frame orbit, and where in the orbit a run's sample starts is not controlled.
- `late layer writes` is the hair the guess missed and the frame drew.
- **What a reveal does cost is strands, for four frames.** A cluster that was hidden comes back with the quarter of its
  strands it kept, at their true width, and has them all four frames later. In the cut rows the sums are equal because
  under jitter nearly every cluster of these grooms counts as seen within a frame or two (the strand column); a cluster that has been hidden
  for a while (the far side of a head, turned to face the camera) is thinner than it should be for those frames. With
  `hidden_detail` 1 nothing is. The first form of this drew the kept strands wider, to carry the cluster's coverage;
  they poked through the hair in front, were seen, were drawn thin, and were hidden again, round and round (`wCurly`:
  1,740 late layer writes a frame and 46,755 strands in a still view without jitter, against 0 and 31,500).
- In the captures taken in motion (`hairA5\reveal_r1`, `hairA5\reveal_r2`, `hairA5\reveal_r3` in the session's scratch
  folder) no frame of the culled rasterizer shows a hole or a missing lock.

### Temporal quality, level of detail and self-shadowing

The earlier steps' measures, on the layered path with the direct rasterizer and with the culled one forced
(`BR_HAIR_RASTER`), in separate runs, on the build before the last change to the guess. Their grooms have strands a
fraction of a pixel wide, where `auto` picks the direct rasterizer; forcing the culled one is the harder test. The
captures are of jittered frames.

| Measure | Direct | Culled, forced |
|---|---|---|
| Still noise (per-pixel standard deviation of luma over 8 captures), sparse procedural groom at 0.8, 3.2 and 12.8 m | 0.088, 0.058, 0.066 | 0.087, 0.056, 0.067 |
| ... `wCurly` | 0.083, 0.052, 0.059 | 0.076, 0.049, 0.072 |
| Fine contrast (standard deviation of a Laplacian), still: sparse groom | 14.1, 9.0, 20.1 | 14.1, 8.9, 20.1 |
| ... `wCurly` | 25.6, 13.6, 26.4 | 25.4, 13.5, 26.7 |
| Fine contrast with the head swaying 2 cm: sparse groom | 7.0, 7.4, 19.1 | 7.6, 7.0, 18.9 |
| ... `wCurly` | 12.1, 11.7, 25.2 | 13.8, 11.8, 25.1 |
| Camera slide past the sparse groom: two frames after the stop against the converged image, levels | 3.42 | 3.29 |
| ... two converged images 30 frames apart | 0.68 | 0.71 |
| ... fine contrast just stopped, converged | 13.5, 18.3 | 12.8, 18.6 |
| One strand leaving (detail swept 0.9 to 0.5): largest 8x8 block change a step, median and 90th percentile | 13.0, 50.8 | 12.3, 50.2 |
| ... the same state captured twice | 26.6 | 26.7 |
| ... true area over the sweep, pixels | 34,224 to 34,609 | 34,227 to 34,612 |
| Dolly 2 m to 80 m, live LOD: mean difference between consecutive captures, culled over direct | | 1.02 |
| Self-shadowing against forced detail (`wStraight`, sun behind, blond; mean luma at detail 1, 0.5, 0.25, 0.1) | 154.28, 154.05, 153.89, 154.81 | 154.28, 154.07, 153.90, 154.80 |
| ... the transmittance view's mean at those | 137.05, 136.81, 136.45, 136.28 | 137.02, 136.79, 136.46, 136.28 |

- Nothing separates the two columns. The still noise is that of [Layered path measurements](#layered-path-measurements)
  (0.06 to 0.11 there).
- The one-strand measure is not what it was in that section (1.3 at the median, 1.2 for the same state twice): the hair
  now casts a shadow whose coverage is dithered anew each frame ([Shadow casting](#shadow-casting)), and the blocks
  under it change by tens of levels between any two captures. A leaving strand could not be found in it on either
  rasterizer; the measure would have to mask the shadow to be useful again.
- The dolly's culled run starts with 22,085 of the 24,000 strands: the clusters on the far side of the head are hidden
  and keep a quarter of theirs.
- The forced-detail rows bypass the hidden clusters' scale (a forced level is taken as it is). What hidden clusters do
  to the density is measured apart:

| View, culled rasterizer, jitter off | Strands in the pool: hidden clusters at a quarter, all | Voxel deposits | Transmittance view, mean | ... mean difference from all | The same with all, captured again |
|---|---:|---:|---:|---:|---:|
| `wStraight`, 0.4 m | 35,837, 50,000 | 12.2 M, 16.7 M | 197.54, 197.61 | 0.144 | 0.150 |
| `wStraight`, 0.6 m, from 120 degrees round | 42,083, 50,000 | 14.2 M, 16.7 M | 188.92, 188.95 | 0.108 | 0.120 |
| `wCurly`, 0.4 m | 31,469, 50,000 | 19.7 M, 31.2 M | 207.40, 207.40 | 0.150 | 0.158 |

  A third of the strands out of the pool leaves what a lit vertex sees of the volume where it was: the kept strands
  deposit for the others. With jitter on the same three views keep 47,100, 50,000 and 46,600 strands, and differ less.

### Memory

The culled rasterizer adds four buffers, 52 MB (`Hair.RasterItems` 32, `Hair.PoolLate` 16, `Hair.ClusterState` 4), and
six textures, 63 MB at 2560x1600; the two cluster lists' rows grew from 32 to 48 bytes (2 MB). Pooled buffers are
568 MB (513 before), and the layered path's targets 184 MB (121 before).

### Scenarios and checks

**Builds and tests.** `HairPlugin`, `HairCoreTests` and `BasicRendererDemo` build; `HairCoreTests` passes.

**Scenarios.** All five (seven runs) pass on the surface path and with `HAIR_PATH=layered`, on the final build.
`hair_lod_sweep.cs` gained two checks on the layered path (464 where there were 462): with each rasterizer forced in turn
at one camera, the culled one is given the strands the direct one is, and brings hair into the same pixels to 0.5%. They
are there because `auto` picks the direct rasterizer for every scenario's groom (strands a fraction of a pixel wide), so
that without them no scenario would run the culled one. No existing check was changed.

With the culled rasterizer forced for a whole run (`BR_HAIR_RASTER=culled`) `hair_single.cs`, `hair_sim_lod.cs` and
both crowd runs pass, and two scenarios fail checks that assume what it changes on purpose. `hair_lod_sweep.cs`, five:
every strand drawn at the near end, the count never rising along the dolly, the frozen selection, the occluded groom
still selected with the same strands (hidden clusters keep a quarter of their strands, so the count follows what is
seen), and the covered pixels behind the wall counted as rejected by the opaque depth (their chunks are skipped whole
and no pixel is counted). `hair_sim.cs`, one: the rigid groom's strand count before and after the simulation (18,724
and 18,805, for the same reason).

**Invariants.** `stale_guides_drawn`, `unseen_strands_drawn`, `overflow_clusters` and `raster_items_overflow` are 0 in
every frame of the reveal runs and of the scenarios. There is no counter for hair that should have been drawn and was
not: by construction a chunk is drawn by the first pass or tested by the late pass against the frame's own hidden
depths, and the reveal table's equal sums under a cut every frame are the measurement of it.

**Debug layer.** A control-pipe session with the D3D12 debug layer on, on the crowd with the culled rasterizer forced:
every `first_pass`, the two occlusion rules off and on, `saturation` 6, `opaque_coverage` off, `hidden_detail` 1 and
0.25, `raster_profile`, the late pass off, `direct`, `auto` with the threshold at 0 and at its default, then the
earlier steps' session (materials, the volume's controls, shadows, every debug view, a capture, the simulation) with
the culled rasterizer left forced. Hair is in the same pixels to 0.1% across all of them (259,000 to 259,150). The
layer's messages are those of the earlier steps' sessions (ids 575, 579, 989, 1477, 1508, 1047, 580, 576, 572, 274,
1281, 577, 570, 32) and none names a hair resource. The stage script is stopped by the layer within a few frames, as
before, so the camera could not be moved to a groom of wide strands: the session ran the culled rasterizer on the
crowd only.

**Found and not fixed.** Changing the render resolution with hair loaded on the layered path (`upscaler.set` with a
new quality) stops the demo: `HairRasterPass failed to record: Recording attempted to resolve an undeclared resource`.
It did so before this step's changes (the first baseline run hit it). The measurements at DLSS Quality set the quality
before loading the groom. The profiler's deterministic mode leaving the jitter off is described above.

**Captures.** In the session's scratch folder `hairA5`: `pairs\sheet_pairs.png` (the reference, the culled rasterizer
and their difference times 16 for three views; the pairs cannot be told apart, and the difference is a faint dotted
outline of the silhouette, as between two captures of the reference), `reveal_r3\sheet_r3_culled.png` (the culled
rasterizer in each of the eight motions; the hair is whole in all of them), `detail_t1\sheet.png` (the fine groom at
forced detail 1, 0.5, 0.35 and 0.15).

## Stress baseline

Measured 2026-11-28 (step B1 of stage 2), on the development machine, on the solver as it is before the solver rework
(XPBD with the exact stretch solve, one bend sweep and the shape pull, [Simulation](#simulation)). This is the
reference the reworked solvers are compared with. Nothing here is a quality threshold.

### The scenario

[`hair_stress.cs`](../Scripting/Scenarios/hair/hair_stress.cs). The head is the demo's sphere scaled to a radius of
9 cm, with a neck capsule (radius 5 cm, from 8 to 29 cm below the head's centre); both are colliders. Three grooms of
20,000 strands, shoulder length (25 cm, each strand shortened by up to 20%), 80 microns wide at the root and 40 at the
tip, rooted on the upper half of the head and hanging under the generator's droop (6):

| groom | style | points a strand | guide points (4,096 guides) |
|---|---|---|---|
| straight | straight | 33 | 38,448 (the builder gives straight clusters a lower vertex level: 9.4 a guide) |
| wavy | waves of 6 mm amplitude, five along the strand (a 5 cm wavelength) | 33 | 135,168 |
| curly | curls of 5 mm radius, eight turns along the strand (3 cm pitch) | 65 (vertex level 6) | 266,240 |

Step S0 added two physically plausible grooms, `combed` and `shoulder`, and body colliders; they run only when
`HAIR_STRESS_GROOMS` names them (or `HAIR_STRESS_BODY=1`), so this baseline is unchanged ("Plausible grooms" in
[Physics reference (S0)](#physics-reference-s0)). Every guide is simulated (`lod_force_level` 8), with the simulation's
defaults otherwise, `frame_seconds` 1/60 and `follow_publication` on (below). Each case starts from a reset, settles, runs its motion and settles again. Motions are
keyed to the scenario's frame count at 1/60 s a frame, so they are the same whatever the frame rate:

| case | motion |
|---|---|
| `shake_mid` | yaw +-20 degrees at 2 Hz for 2.25 cycles, stopping at the end of a swing (angular velocity 0, acceleration at its peak): peak 4.4 rad/s and 55 rad/s^2, 0.39 m/s and 5.0 m/s^2 at the scalp |
| `shake_hard` | yaw +-40 degrees at 3 Hz the same way: peak 13.2 rad/s and 248 rad/s^2, 1.18 m/s and 22 m/s^2 at the scalp |
| `wind_steady` | 6 m/s across the head for 4 s, no gusts, then still air |
| `wind_gust` | 12 m/s across the head for 4 s, gusting by +-60% at 1 Hz (4.8 to 19.2 m/s), then still air |
| `drop` | free fall from rest for 0.30 s (0.44 m, to 2.94 m/s), stopped at a constant 58.9 m/s^2 (6 g) in 0.05 s, held |
| `turn` | yaw through 180 degrees in 0.4 s on a cosine profile (peak 12.3 rad/s, 96.9 rad/s^2), held |

The wind is the simulation's drag toward the air's velocity (`damping` 3/s), not a force from relative wind.

### Metrics

Over the case (from the motion's first step to the step the hair was settled at) unless it says otherwise. Per frame
they come from `Hair.SimMetrics` ([Simulation](#simulation)); the files have every frame.

| metric | definition |
|---|---|
| settle time | From the motion's end to the first step of a run of 30 steps in which the guides' mean point speed stays under 3 mm/s. |
| stretch max, stretch mean | `abs(length / rest length - 1)` of a guide segment: the largest in any frame, and the largest over frames of the mean over guides of each guide's mean. Guides over 2%: the most guides in a frame with a segment past 2%. |
| mean speed, deviation | The motion proxy: the peak over frames of the guides' mean point speed, and of their mean distance from the rigid pose. |
| style loss | The guides' mean distance from the groomed shape (the rigid pose where the head is) once settled after the case. With the shape pull it is the same before and after every case: straight 6.26 mm, wavy 17.39 mm, curly 29.0 mm. It is the sag the groomed shape is not the equilibrium of. |
| style change | From `guide_points` dumps of the settled states before and after the case: how far each guide point's offset from its rigid pose moved, with the head's turn taken out; mean and largest over the guide points. Hair that settles back into its shape gives 0. |
| guide clearance | The smallest signed distance from a simulated guide point to a collider. 2.00 mm (the margin) in every case, run and groom: the solver ends every substep with the guides outside. |
| strand clearance, vertices inside | The same for the vertices the main view draws, guides and interpolated strands, from a strand's third point on (`strand_collider_distance`, `strand_inside_vertices`, measured by the evaluate pass): the smallest, and the most vertices inside a collider in a frame. Interpolated strands are not collided, so this is the penetration that shows. |
| strain (step S0) | `(L - L0) / L0` over every simulated guide segment of a frame: `strain_max` (the largest size, the same as stretch max), `strain_p95_peak` and `strain_p99_peak` (the largest over the case's frames of each frame's percentile; `strain_p95_mean` the mean of it), `compression_max`. Percentiles are bin edges a factor sqrt 2 apart. |
| penetration (step S0) | Of the drawn strands: `penetration_depth_max_m` (how deep the deepest drawn vertex is, the strand clearance's negative), `penetration_seconds` and `penetration_share_of_case` (how long, and what share of the case's frames, any drawn vertex is inside a collider), `inside_strand_fraction_peak` and `_mean` (the share of drawn strands with a vertex inside, largest and mean over the frames). The rest windows have `penetration_depth_max_m` and `inside_strand_fraction_mean` too. The vertex counts are kept. |
| rest: fastest point, largest motion | Jitter at rest: over the 60 frames after the settle, the fastest guide point, and the largest motion of a guide in a frame relative to its root (`steady_motion`). |
| settle by the fastest point (step S2) | After the settle above, the scenario waits (within the same 20 s from the motion's end) for a run of 120 steps in which no guide point is faster than 50 mm/s, and takes the rest window (`after`, style loss, the fastest point at rest) after that one: `settled_fastest`, `settle_seconds_fastest`. A long groom still swinging down slowly passes the mean criterion with a few guides moving (S1's `shoulder` "lingering"); this one waits it out, and a case that never meets it is reported, not failed. The 60 frames after the mean settle are kept as `after_mean_settle`, the window earlier steps measured. `HAIR_STRESS_SETTLE=mean` gives the old behaviour exactly. A case run *lingers* when its fastest point in its rest window is over 50 mm/s. |
| cost | `Hair::Simulate`, `Hair::GuideLevels` and `Hair::Evaluate` GPU time under the statistical profiler, the display awake and `allowTearing` on. |

### Reproducibility, and the frames that do not follow one another

On a moving entity about a third of the frames bind the per-object version of the frame before again, or skip one,
differently in every run ("Frames that do not follow one another" in [Simulation](#simulation)): in the moving cases
here 27 to 34 repeats and 15 to 19 skips in `shake_mid`, 19 to 26 and 9 to 15 in `shake_hard`, about 10 and 6 in
`drop` and `turn`. The cause is in the renderer: a frame takes whichever publication of the scene is ready
(`CommitPublishedRendererState`, `RendererFrameUpdate.cpp`), and the per-object buffer's publication is built on a
worker. It is not fixed here; a fix would be the renderer's (a frame that waits for the scene update it renders, or a
deterministic mode for scenarios). What the plugin does about it is `follow_publication` (off by default; this scenario
turns it on): a repeat simulates no time, a skip two frames' time, and the solver's previous root frame is the pose the
frame before drew.

On the straight groom (which the generator fix below did not change), two or three runs each, mean +- half the range
over the runs:

| | `follow_publication` off | on, with the renderer's previous model | on (as built) |
|---|---|---|---|
| `drop` deviation (peak), mm | 60.8 +-1.6 | 29.9 +-4.8 | 34.7 +-7.0 |
| `drop` stretch max, % | 18.9 +-1.7 | 10.5 +-7.6 | 8.2 +-5.3 |
| `shake_hard` mean speed (peak), m/s | 3.07 +-0.06 | 2.25 +-0.07 | 2.39 +-0.24 |
| `shake_hard` deviation (peak), mm | 102.9 +-1.2 | 97.7 +-3.5 | 86.5 +-6.4 |
| frames beginning with a root off its previous root frame (`shake_hard`) | 33 | 33 | 0 |
| settle time (`turn`), s | 2.84 | 2.83 | 2.84 |

With the option off a repeat is a frame in which the head stops and the skip after it a frame in which it moves twice
as fast, and the hair takes the kick: peaks are up to twice as high, and that is an artefact. With it on they are
lower, and the root frame pair always joins the last pose drawn to this one (the second and third columns differ by
that: the translation-only `root_shift` correction leaves the goal and the colliders a frame's rotation off). The
run-to-run spread of the peaks is not smaller with it on, and often larger: a frame that takes two steps measures only
the second, so which step a peak is read at depends on the run, and a skip's two steps take the root along a straight
line between the poses. So:

- **Reproducible to a few percent or better:** everything in the wind cases (the head does not move: identical in
  every run), settle times (+-0.1 s), style loss (+-0.01 mm), style change, the mean speed and deviation peaks (+-5 to
  10%), and the jitter at rest.
- **Not reproducible:** the peaks of single segments (stretch max, +-10 to 60% in the moving cases) and the peak count
  of drawn vertices inside a collider (+-10 to 45%). Compare those over several runs, and only for differences larger
  than the spread.

### Results

Three runs (`stress_default_base_r1..3`), mean +- half the range over the runs (no +- where the runs agree).

**straight**

| | `shake_mid` | `shake_hard` | `wind_steady` | `wind_gust` | `drop` | `turn` |
|---|---|---|---|---|---|---|
| settle time, s | 2.67 ±0.02 | 2.69 ±0.09 | 2.37 | 2.57 | 2.44 ±0.09 | 2.84 ±0.01 |
| stretch max, % | 0.00551 ±0.00514 | 1.04 ±0.601 | 2.83 | 7.41 | 8.23 ±5.28 | 0.559 ±0.327 |
| stretch mean (peak), % | 0.00022 | 0.00023 | 0.00027 | 0.00033 | 0.0055 ±0.0061 | 0.00022 |
| guides over 2% (peak) | 0 | 0 | 1 | 1 | 2 ±2 | 0 |
| mean speed (peak), m/s | 1.34 ±0.03 | 2.39 ±0.24 | 0.51 | 1.06 | 3.57 ±0.64 | 2.95 ±0.33 |
| deviation (peak), mm | 69 ±6 | 86 ±6 | 58 | 99 | 35 ±7 | 75 ±6 |
| style change, mean, mm | 0.012 | 0.010 ±0.001 | 0.012 | 0.012 | 0.011 ±0.004 | 0.006 |
| style change, max, mm | 0.46 ±0.02 | 0.55 ±0.02 | 0.57 | 0.51 | 0.63 ±0.09 | 0.43 ±0.03 |
| strand clearance (min), mm | -67 ±3 | -71 ±4 | -86 | -89 | -79 ±7 | -87 ±1 |
| strand vertices inside (peak) | 303 ±8 | 2119 ±946 | 1624 | 3224 | 3085 ±496 | 7138 ±1618 |
| rest: fastest point, mm/s | 5.0 ±0.1 | 5.0 ±0.3 | 7.7 | 7.6 | 10.2 ±2.8 | 4.7 ±0.1 |
| rest: largest motion a frame, mm | 0.08 | 0.08 | 0.13 | 0.13 | 0.17 ±0.04 | 0.08 |

**wavy**

| | `shake_mid` | `shake_hard` | `wind_steady` | `wind_gust` | `drop` | `turn` |
|---|---|---|---|---|---|---|
| settle time, s | 2.40 ±0.11 | 2.66 ±0.01 | 2.43 | 2.43 | 2.41 ±0.10 | 2.82 ±0.02 |
| stretch max, % | 0.118 ±0.0839 | 9.22 ±1.16 | 1.61 | 84.6 | 16.4 ±5.46 | 1.25 ±0.15 |
| stretch mean (peak), % | 0.0009 | 0.0069 ±0.0042 | 0.00078 | 0.21 | 0.026 ±0.032 | 0.0019 ±0.00079 |
| guides over 2% (peak) | 0 | 27 ±11 | 0 | 1050 | 152 ±126 | 0 |
| mean speed (peak), m/s | 1.17 ±0.03 | 2.87 ±0.08 | 0.57 | 1.23 | 3.81 ±0.28 | 2.26 ±0.07 |
| deviation (peak), mm | 62 ±2 | 118 ±5 | 67 | 109 | 81 ±15 | 82 ±1 |
| style change, mean, mm | 0.014 ±0.002 | 0.013 ±0.002 | 0.011 | 0.017 | 0.010 ±0.001 | 0.014 ±0.001 |
| style change, max, mm | 0.16 ±0.02 | 0.20 | 0.18 | 0.19 | 0.19 ±0.01 | 0.17 ±0.01 |
| strand clearance (min), mm | -83 ±7 | -84 ±3 | -87 | -87 | -81 ±4 | -83 ±1 |
| strand vertices inside (peak) | 648 ±70 | 23567 ±5942 | 11647 | 23321 | 35700 ±11942 | 53818 ±6084 |
| rest: fastest point, mm/s | 9.4 ±1.9 | 6.9 ±1.4 | 7.2 | 10.7 | 7.7 ±0.9 | 5.5 ±0.2 |
| rest: largest motion a frame, mm | 0.16 ±0.03 | 0.12 ±0.02 | 0.12 | 0.18 | 0.13 ±0.01 | 0.09 |

**curly**

| | `shake_mid` | `shake_hard` | `wind_steady` | `wind_gust` | `drop` | `turn` |
|---|---|---|---|---|---|---|
| settle time, s | 2.80 ±0.10 | 2.93 ±0.06 | 2.70 | 2.68 | 2.48 ±0.10 | 2.96 ±0.01 |
| stretch max, % | 11.4 ±9.01 | 227 ±22.4 | 4.46 | 433 | 53.9 ±27.6 | 6.1 ±1.33 |
| stretch mean (peak), % | 0.079 ±0.035 | 1.6 ±0.13 | 0.002 | 2.9 | 0.08 ±0.085 | 0.081 ±0.0093 |
| guides over 2% (peak) | 340 ±231 | 3153 ±385 | 3 | 3897 | 472 ±508 | 540 ±107 |
| mean speed (peak), m/s | 1.12 ±0.06 | 2.46 ±0.40 | 0.61 | 0.86 | 3.41 ±0.28 | 2.28 ±0.10 |
| deviation (peak), mm | 71 ±2 | 122 ±11 | 75 | 126 | 75 ±7 | 85 ±1 |
| style change, mean, mm | 0.018 ±0.006 | 0.020 ±0.002 | 0.014 | 0.024 | 0.023 ±0.007 | 0.024 |
| style change, max, mm | 0.20 ±0.03 | 0.21 ±0.02 | 0.17 | 0.17 | 0.24 ±0.08 | 0.20 |
| strand clearance (min), mm | -80 ±3 | -81 ±2 | -88 | -88 | -83 ±1 | -83 ±4 |
| strand vertices inside (peak) | 887 ±78 | 10599 ±4630 | 22817 | 36083 | 17759 ±1235 | 99487 ±6503 |
| rest: fastest point, mm/s | 5.7 ±0.8 | 6.0 ±0.4 | 5.3 | 8.7 | 8.4 ±2.0 | 5.9 ±0.2 |
| rest: largest motion a frame, mm | 0.10 ±0.01 | 0.10 ±0.01 | 0.09 | 0.15 | 0.14 ±0.03 | 0.10 |

Cost, one groom filling about a third of a 2560x1600 view on the surface path, every guide simulated, 1/60 s a frame,
one profiler run each (ms):

| groom | state | `Hair::Simulate` | `Hair::GuideLevels` | `Hair::Evaluate` |
|---|---|---|---|---|
| straight | rest | 0.33 | 0.01 | 0.12 |
| straight | `shake_hard`'s shake without its stop | 0.46 | 0.01 | 0.13 |
| straight | `wind_gust`'s wind | 0.34 | 0.01 | 0.13 |
| wavy | rest | 1.09 | 0.01 | 0.37 |
| wavy | shake | 2.11 | 0.01 | 0.37 |
| wavy | gusts | 1.15 | 0.01 | 0.37 |
| curly | rest | 2.22 | 0.01 | 0.83 |
| curly | shake | 5.18 | 0.01 | 0.83 |
| curly | gusts | 2.54 | 0.01 | 0.84 |

At rest the simulate pass costs 8 to 9 ns per guide point; under the hard shake guides take more substeps
(`HAIR_SIM_SUBSTEP_TRAVEL`), 1.4 to 2.3 times the time. In the shake about a third of the frames are repeats, which
take no step, and the skips two: the time is a frame's, averaged.

### What the baseline shows

- **Inextensibility fails on curls under hard motion.** Straight hair stays within 1% of its rest lengths except in
  the drop's landing (8%, two guides) and under wind (2.8 and 7.4%, one guide); wavy hair reaches 9% in the hard shake
  and 85% (1,050 guides over 2%) in the gusts; curly hair 227% in the hard shake and 433% in the gusts, with three
  quarters to all of its guides over 2% and a mean of 1.6 to 2.9%. The stretch solve is exact for the chain linearized
  once a pass, and three passes do not converge where a curl turns sharply in a substep; the bend and the colliders then
  pull against it.
- **The style is held, not kept.** Every groom settles back into the same shape after every case (style change 0.01 to
  0.02 mm on average, under 0.7 mm at any point), in 2.4 to 3.0 s: that is the shape pull. The settled shape is 6.3,
  17.4 and 29.0 mm on average from the groomed one, the sag the shape pull allows, larger for the grooms with more points
  a guide (the pull is per point with the same compliance).
- **Interpolated strands go through the head.** Guides keep their 2 mm margin in every frame, but drawn strands
  interpolated between guides on either side of the head cut through it: at rest 18.6 mm deep for the straight groom
  and 35.5 mm for the curly one (the wavy one stays 2.6 mm outside), and 67 to 89 mm deep during every case, with up to
  7,000 (straight), 54,000 (wavy) and 99,000 (curly) drawn vertices inside a collider in the turn. The deepest values
  are most of the way across the head: this is the interpolation, not the solver.
- **At rest it is calm.** The fastest guide point moves 5 to 11 mm/s after settling, and no guide moves more than
  0.2 mm in a frame relative to its root.
- **The motion dies out quickly.** Hair is still within 3 s of any case, the hard shake and the gusts included.
  `damping` 3/s is drag toward still air at every point; the drop's free fall (hair streams up relative to the head)
  and the gusts depend on it.

**A generator fix found here.** The procedural generator kept a strand's wave frame at its root while the strand drooped,
so where the strand came to lie in the curl's plane the curl collapsed into cusps, with segments a hundredth of the
others' length: about half of the curly groom's strands and 2% of the wavy one's. Those segments put the curly groom's
stretch past 140% when settled (1,700% while settling) and its fastest point at 46 mm/s after settling. The frame is now carried along the strand
([Commands](#commands), `droop`), and `HairCoreTests` checks that no segment of a drooping curl is under a fifth of its
strand's mean. Drooping wavy and curly grooms of the other scenarios changed shape with it.

### Running it per solver

The runner is in the B1 scratch folder (`hairB1`; a copy is kept beside the plan in `hair_tools\hairB1`). With the demo
copy built (`tools\rebuild.sh <tag>` builds `HairPlugin`, `HairCoreTests` and `BasicRendererDemo` and copies the demo to
`BasicRenderer_hair.exe`):

```powershell
# Metrics: three runs of every case for one solver. HAIR_SOLVER goes to hair.sim {solver}, and the scenario fails
# unless the reply names it. -Solver "" runs the runtime's default and labels the files "default".
.\stress.ps1 -Solver <name> -Runs 3 -Tag <tag>
# Cost: the profiler over the three grooms at rest, shaking and in gusts (start awake.py first).
python stress_cost.py <tag> <name>
# The side-by-side table, one label per solver.
python stress_table.py results\table_<tag> current=results\stress_default_base_r*.json <name>=results\stress_<name>_<tag>_r*.json `
    cost:current=results\cost_default_base.json cost:<name>=results\cost_<name>_<tag>.json
```

`stress.ps1` also takes `-Grooms`, `-Cases`, `-Follow 0`, `-HairPath layered` and `-Capture` (captures before, during and
after each case). Each run writes `stress_<solver>_<tag>_r<n>.json` (a row per case), `_frames.csv` (every frame's metrics
by groom, case and phase), the scenario's result document and its log.

## Sag-free solver measurements

**The `sagfree` solver was deleted in step S1 of the simulation rework** (the user's decision); this section is kept as
the record of what it did (its code is in BasicRenderer `312a1293`).

Measured 2026-11-28 (step B2 of stage 2) with [`hair_stress.cs`](../Scripting/Scenarios/hair/hair_stress.cs) and the
runner of [Running it per solver](#running-it-per-solver), against [Stress baseline](#stress-baseline) (`current`, three
runs). The solver is stage 2's sag-free solver, at its defaults (bend compliance 1e-7 s^2) unless a
row says otherwise. **Its wavy and curly guides blow up under motion**: the numbers below show how, and are not a
quality comparison.

### At rest: the groomed shape holds

Mean distance of the guides from the groomed shape once settled, before any case (the baseline's "style loss"):

| groom | `current` (shape pull) | `sagfree` |
|---|---|---|
| straight | 6.26 mm | 0.000 to 0.001 mm |
| wavy | 17.39 mm | 0.017 to 0.02 mm |
| curly | 29.0 mm | 0.20 mm |

No shape pull is involved. On the CPU (HairCoreTests, 64 guides a groom, the head as a sphere collider), two seconds
at rest from the groomed shape stay 0.04, 0.015 and 0.18 mm from it; with the plain rest state (no sag-free shift)
they sag 11.7, 7.9 and 14.0 mm; with the head tilted 30 degrees from the build orientation, 16, 11 and 11 mm.

Interpolated strands no longer go through the head at rest: the drawn vertices' clearance at rest is +23 mm on the
straight groom (baseline -18.6 mm), because the guides no longer sag onto the head. In motion the wavy and curly
grooms still put 3,600 to 26,000 drawn vertices inside a collider (baseline 10,000 to 99,000), and the straight one up
to 148 (baseline 300 to 7,100); the interpolation is unchanged, this follows from how far the guides move.

### In motion

Three runs each (`stress_sagfree_b2_r1..3`, build before the move guard), means; `current` from the baseline:

| groom, case | stretch max % (current / sagfree) | guides over 2% | deviation peak mm | settle s |
|---|---|---|---|---|
| straight `shake_hard` | 1.0 / 0.02 | 0 / 0 | 86 / 7.3 | 2.69 / 0.41 |
| straight `wind_gust` | 7.4 / 264 | 1 / 1 | 99 / 1.5 | 2.57 / 0.17 |
| straight `turn` | 0.56 / 0.002 | 0 / 0 | 75 / 10 | 2.84 / 0.32 |
| wavy `shake_hard` | 9.2 / 618 | 27 / 134 | 118 / 91 | 2.66 / 3.13 |
| wavy `wind_gust` | 85 / 558 | 1,050 / 49 | 109 / 77 | 2.43 / 2.77 |
| curly `shake_hard` | 227 / 820 | 3,153 / 2,242 | 122 / 131 | 2.93 / 3.07 |
| curly `wind_gust` | 433 / 665 | 3,897 / 584 | 126 / 87 | 2.68 / 2.53 |

After the move guard (one run, `results_g3`): wavy 382 / 311% and curly 758 / 810% in the hard shake / gusts, with 50
to 878 guides over 2%. The settled state after a case is still near the groomed one on average (wavy 0.04 mm, curly
0.5 to 3 mm) but a few guides keep moving: the fastest point at rest after a case is 1 to 9 m/s (baseline 5 to 11
mm/s). Curly `drop` did not settle within 20 s in two of three runs. Straight hair is stable and nearly rigid.

**Why** (reproduced on the CPU with HairCoreTests' `HAIR_SAGFREE_SHAKE` reproduction, which puts the CPU version
through the same yaw and gusts): the double-precision dense solve blows up the same way, so it is not the float
factorization; scaling the solve's moves down makes it worse; smaller substeps (1 ms) do not stop it; neither does
leaving out the twist term of the gradient. Without the head collider the wavy guides stay under 4% stretch, so for them
the collider's projection after the combined solve is the cause; the curly guides blow up without it too, starting
where segments have turned 75 to 85 degrees from their rest direction while the curl is pulled out of shape.

### Stiffness against motion (straight and wavy, one run each)

| bend compliance s^2 | straight: at rest mm | `shake_hard` deviation peak mm | `wind_gust` deviation peak mm | wavy: at rest mm |
|---|---|---|---|---|
| `current` (baseline) | 6.26 | 86 | 99 | 17.4 |
| 1e-7 (default) | 0.000 | 7.3 | 1.5 | 0.02 |
| 3e-7 | 0.001 | 18.4 | 4.5 | 0.24 |
| 1e-6 | 0.005 | 41.7 | 13.7 | 10.3 |

Softer bend moves more, but even at 1e-6, where the wavy groom no longer holds its shape at rest (10 mm, its
equilibrium is unstable: strands rising from the scalp buckle) and straight guides start to tear in the gusts (54%,
two guides), straight hair moves half as far as with `current` in the hard shake and a seventh as far in the gusts.
No stable setting gives motion close to the baseline's; the default stays 1e-7. Hair this stiff reads as a helmet: a
sag-free state that is also free to move needs something other than bend to hold the hair up (Hsu et al. 2023 solve
the equilibrium with the hair-hair grid in it), or rest states whose stability does not need stiff strands.

### Cost

`Hair::Simulate` under the statistical profiler, display awake, `allowTearing` on, every guide simulated, 1/60 s a
frame, one profiler run each (`cost_sagfree_g3.json`; `current` from the baseline), ms:

| groom | rest (current / sagfree) | shake | gusts |
|---|---|---|---|
| straight (38,448 guide points) | 0.33 / 0.56 | 0.46 / 0.66 | 0.34 / 0.58 |
| wavy (135,168) | 1.09 / 2.00 | 2.11 / 3.39 | 1.15 / 2.14 |
| curly (266,240) | 2.22 / 3.25 | 5.18 / 7.63 | 2.54 / 5.52 |

At rest about 12 to 15 ns a guide point against 8 to 9; under motion the blown-up guides take the most substeps, so
those figures overstate what a working solver would cost. `Hair::GuideLevels` and `Hair::Evaluate` are unchanged.
Memory: `Hair.GuideRest` 16 MB and `Hair.SimScratch` 64 MB at the default capacities.

### Scenarios and checks

- `HairCoreTests` passes, with the sag-free tests (rest-state residual under 0.005 m/s^2, bend rows against finite
  differences, banded against dense solve, two seconds at rest within 0.5 mm).
- `hair_stress.cs` under `sagfree`: its sanity checks pass in one run of three and in every one-run subset; in the two
  others, curly `drop` does not settle within 20 s. Under the default solver it passes (regression run).
- The regression script with the default solver passes every scenario (`hair_single`, both sweeps, `hair_sim`,
  `hair_sim_lod`, both crowds, `hair_stress`); invariant counters 0. Run while the display slept, the slower scenarios
  hit the runner's 900 s limit: keep the display awake for it (`awake.py`).
- `hair_sim.cs` under `sagfree` fails 5 checks: gravity no longer moves the hair off its rigid pose (expected: that
  check is written for a solver that sags), and some guides pass 10% stretch in the swing and in the wind (the blow-up).
  `hair_sim_lod.cs` under `sagfree` fails its stretch checks in every sweep the same way.

## Rod solver measurements

Measured 2026-11-28 (step B3 of stage 2) with [`hair_stress.cs`](../Scripting/Scenarios/hair/hair_stress.cs) and the
runner of [Running it per solver](#running-it-per-solver): the rod solver ([The rod solver](#the-rod-solver)) at its
defaults (`rod_bend_compliance` 1e-6, `rod_twist_ratio` 0.7, `rod_shape_compliance` 0.005), three runs
(`stress_rod_b3f_r1..3`), against [Stress baseline](#stress-baseline) (`current`, three runs) and
[Sag-free solver measurements](#sag-free-solver-measurements) (`sagfree`, three runs of its last build). Every run of
every case passes the scenario's sanity checks; invariant counters 0.

**Correction (step B4).** The runs this section labels `rod_shape_compliance` 0.005 (`stress_rod_b3f`, and the captures)
ran with a pull of half that: an experimental shader that halved the pull was still staged in the runtime's
`HairShaders/` when they were taken (the staging step copies only when a shader source changes, and none had), so
0.005 here is 0.0025 in effect and 0.0075 is 0.00375. Rerunning 0.0025 reproduces this section's figures exactly (the
wind cases are deterministic: 25.6, 17.8 and 11.8 mm). The rows for 0 and 0.01 were taken before that shader and stand.
"Solver comparison (B4)" has the default as built.

### Against the targets

| target | result |
|---|---|
| no blow-ups: stretch max under about 5% on every groom and case | met but for the straight groom's hard shake, 5.7% +-1.3 (three guides over 2%, in the swing). Everything else 2.6% or less; curly 0.5% or less (`current` 227% and 433%, `sagfree` up to 830%) |
| rest speeds near the baseline's mm/s | met: the fastest guide point after a case 1 to 33 mm/s (baseline 5 to 11, `sagfree` up to 4.8 m/s) |
| style loss after settling under about 2 mm | met: 0.39 mm straight, 0.08 mm wavy, 0.09 to 0.64 mm curly (baseline 6.3, 17.4, 29.0) |
| deviation peaks under shake and wind 50 to 120% of `current`'s | **missed for most cases**: straight 44 to 126%, wavy 27 to 66%, curly 16 to 50%. The cause is the stabilizing shape pull (below) |

### Results

Means of three runs (+- half the range where the runs differ by more than the last digit), `current` / `rod`:

| groom, case | stretch max % | deviation peak mm | settle s | style loss mm | rest fastest point mm/s | drawn vertices inside a collider (peak) |
|---|---|---|---|---|---|---|
| straight `shake_mid` | 0.006 / 0.002 | 69 / 32 | 2.67 / 1.62 | 6.26 / 0.39 | 5.0 / 2.2 | 303 / 0 |
| straight `shake_hard` | 1.0 / 5.7 +-1.3 | 87 / 109 | 2.69 / 2.07 | 6.26 / 0.39 | 5.0 / 2.6 | 2,119 / 2,209 |
| straight `wind_steady` | 2.8 / 0.002 | 58 / 26 | 2.37 / 1.53 | 6.26 / 0.39 | 7.7 / 2.4 | 1,624 / 103 |
| straight `wind_gust` | 7.4 / 0.37 | 99 / 46 | 2.57 / 1.67 | 6.26 / 0.39 | 7.6 / 3.5 | 3,224 / 1,270 |
| straight `drop` | 8.2 / 1.3 | 35 / 32 | 2.44 / 1.58 | 6.26 / 0.39 | 10.2 / 15.8 | 3,085 / 1,742 |
| straight `turn` | 0.56 / 0.21 | 75 / 53 | 2.84 / 2.05 | 6.26 / 0.39 | 4.7 / 2.4 | 7,138 / 1,437 |
| wavy `shake_mid` | 0.12 / 0.003 | 62 / 21 | 2.40 / 1.39 | 17.4 / 0.08 | 9.4 / 4.2 | 648 / 2 |
| wavy `shake_hard` | 9.2 / 1.1 | 118 / 78 | 2.66 / 1.84 | 17.4 / 0.08 | 6.9 / 5.7 | 23,567 / 5,730 |
| wavy `wind_steady` | 1.6 / 0.11 | 67 / 18 | 2.43 / 1.25 | 17.4 / 0.08 | 7.2 / 5.2 | 11,647 / 112 |
| wavy `wind_gust` | 85 / 2.6 | 109 / 34 | 2.43 / 1.35 | 17.4 / 0.08 | 10.7 / 6.7 | 23,321 / 2,037 |
| wavy `drop` | 16 / 1.1 | 81 / 25 | 2.41 / 1.36 | 17.4 / 0.08 | 7.7 / 25.3 | 35,700 / 3,273 |
| wavy `turn` | 1.3 / 0.37 | 82 / 42 | 2.82 / 1.76 | 17.4 / 0.08 | 5.5 / 4.8 | 53,818 / 1,301 |
| curly `shake_mid` | 11 / 0.004 | 71 / 16 | 2.80 / 0.34 | 29.0 / 0.27 | 5.7 / 4.9 | 887 / 0 |
| curly `shake_hard` | 227 / 0.005 | 122 / 61 | 2.93 / 0.49 | 29.0 / 0.25 | 6.0 / 7.7 | 10,599 / 25 |
| curly `wind_steady` | 4.5 / 0.004 | 75 / 12 | 2.70 / 0.32 | 29.0 / 0.10 | 5.3 / 1.4 | 22,817 / 7 |
| curly `wind_gust` | 433 / 0.47 | 126 / 31 | 2.68 / 0.37 | 29.0 / 0.11 | 8.7 / 2.3 | 36,083 / 1,788 |
| curly `drop` | 54 / 0.004 | 75 / 21 | 2.48 / 0.36 | 29.0 / 0.09 | 8.4 / 0.9 | 17,759 / 2 |
| curly `turn` | 6.1 / 0.005 | 85 / 31 | 2.96 / 1.06 | 29.0 / 0.64 | 5.9 / 32.5 | 99,487 / 138 |

- **Inextensibility holds**, curls included: the curly groom's largest stretch in any case is 0.5% and no guide passes
  2%; the baseline's curls reached 227% in the hard shake and 433% in the gusts.
- **The groomed shape holds** before and after every case (style change: no guide point settles more than 1.3 mm from
  where it settled before the case, but in the curly turn, 9.5 mm: the 180 degree turn leaves a few curls a little
  turned).
- **Interpolated strands mostly stay out of the head.** At rest the drawn vertices are 23, 13 and 9 mm outside the
  colliders (baseline -19, +3 and -36 mm: guides that sag onto the head pulled their neighbours through it); in motion
  the vertices inside fall by 4 to several thousand times on wavy and curly hair. The interpolation itself is unchanged in where it
  puts strands between guides, so this follows from the guides not sagging and moving less.
- **Settling** takes 1.3 to 2.1 s (curly 0.3 to 1.1 s), against 2.4 to 3.0 s.
- `hair_sim.cs` and `hair_sim_lod.cs` pass under `rod` (67 and 101 checks), the gravity check included: their groom's
  0.9 m strands of 2.8 cm segments ask for rest moves past the cap ([The rod solver](#the-rod-solver), "Rest state"), so
  that groom still sags (16 mm on the CPU) and the check that gravity moves the hair holds for a genuine reason.

### Motion against the stabilizer

The stabilizing shape pull is what keeps rising strands up and brings hair back after motion; it is also what makes
the rod move less than `current`. Straight groom `shake_hard` and curly `wind_gust` (the cases where guides kept moving),
and the motion (deviation peak, as a share of `current`'s, range over the six cases), three runs each unless noted:

| `rod_shape_compliance` | straight `shake_hard`: rest fastest point, style change max | curly `wind_gust`: rest fastest point | straight / wavy / curly deviation, % of `current` |
|---|---|---|---|
| 0 (no pull, one run) | 1.7 m/s, 373 mm; style loss up to 44 mm after the gusts | 0.68 m/s | 99 to 296 / 69 to 134 / 54 to 110 |
| 0.01 (`current`'s) | 0.76 m/s +-0.58, 172 mm | 0.65 m/s | 106 to 132 / 58 to 99 / 41 to 67 |
| 0.0075 | 0.27 m/s +-0.37, 71 mm | 0.007 m/s | 61 to 112 / 37 to 71 / 21 to 57 |
| 0.005 (default) | 2.6 mm/s, 0.02 mm | 2.3 mm/s | 44 to 126 / 27 to 66 / 16 to 50 |

With the pull off nothing tears, but strands that rise from the scalp fall over and stay over, and some keep moving. At
0.01 and 0.0075 a few straight guides are still thrown over the crown in the hard shake and keep moving against the head
for seconds after the motion (in two of three runs at 0.01, one of three at 0.0075). At 0.005 none does, in any case or
run. Other attempts at those guides, one to three runs each of the straight hard shake: a friction band of 2 mm (worse:
one run did not settle within 20 s), a twist ten times stiffer (mixed), and a softer bend of 3e-6 with the 0.005 pull to
win the motion back (style loss 2 to 4 mm, and the curly gusts' moving guides came back).

The curly groom moves least for a second reason: at the same `rod_bend_compliance` its half-length segments are 16
times stiffer per joint (the `l^4` rule), as the same fibre should be; `current` gives it the straight groom's
stiffness per joint and lets its curls stretch (227% in the hard shake), which inflates its deviation.

**Proposal for B4:** the motion target and the stabilizer pull against each other. Options: accept less motion (the
default here); take the pull at 0.01 and accept a few guides that keep moving after a violent shake; or replace the
anchored pull by something that holds rising strands up without pulling the whole strand back (hair against hair
through the density volume, as Hsu et al. 2023 solve the rest state with the grid; or a pull on the first part of each
strand only).

### Cost

`Hair::Simulate` under the statistical profiler, display awake, `allowTearing` on, every guide simulated, 1/60 s a
frame, one profiler run each (`results/cost_rod_b3.json` in the B3 scratch folder; `current` and `sagfree` from their
measurements), ms (+- the profiler's interval where it is not small):

| groom | rest (current / sagfree / rod) | shake | gusts |
|---|---|---|---|
| straight (38,448 guide points) | 0.33 / 0.56 / 0.87 | 0.46 / 0.66 / 1.52 +-0.24 | 0.34 / 0.58 / 0.84 |
| wavy (135,168) | 1.09 / 2.00 / 2.51 | 2.11 / 3.39 / 5.05 +-0.84 | 1.15 / 2.14 / 2.52 |
| curly (266,240) | 2.22 / 3.25 / 6.32 +-0.53 | 5.18 / 7.63 / 7.02 +-1.17 | 2.54 / 5.52 / 5.82 |

At rest the rod solver costs 19 to 24 ns a guide point, against 8 to 9 for `current` and 12 to 15 for `sagfree`: the
4x4 blocks, the twist rows' frame arithmetic, the frames' step and three collide-and-stretch passes. Under the shake the
guides take more substeps, as with the other solvers. `Hair::GuideLevels` and `Hair::Evaluate` are unchanged within
the noise (the evaluate pass reads two frames more per guide sample under `rod`). Nothing was optimized.

### Memory

`Hair.GuideFrames` 64 MB, `Hair.GuideRodRest` 32 MB, `Hair.SimScratch` 64 to 160 MB: 192 MB more pooled memory,
allocated whatever the solver. The `.groom` file grows by 32 bytes a guide point (the curly stress groom's 266,240 guide
points: 8.5 MB).

### Captures

Curly groom, `shake_hard`, settled before / mid-shake / settled after, under `current`, `sagfree` and `rod`, camera at
0.9 m and strands 2.5 times as wide (`HAIR_STRESS_EYE_DISTANCE`, `HAIR_STRESS_WIDTH_SCALE`): in the B3 scratch folder,
`captures_g4` (`curly_shake_sheet.png`, one row per solver). Before the shake `current`'s curls hang lower (its 29 mm
of sag); mid-shake `current`'s and `sagfree`'s hair flies out from the head and `sagfree`'s frizzes (its blown-up
guides), `rod`'s swings as a mass, less far.

### Scenarios and checks

- `HairCoreTests` passes, with the rod's tests ([`HairRodTests.cpp`](../Plugins/Hair/tests/HairRodTests.cpp)): the rest
  state leaves 0.0031, 0.0021 and 0.0088 m/s^2 of force and no torque at the groomed shape (straight, wavy, curly);
  two seconds at rest stay 0.07 to 0.10 mm from the groomed shape (0.06 to 0.11 mm/s); frames stay unit and on their
  segments to 3e-7; the twist row agrees with finite differences of the twist to 0.07% of its largest entry; the
  twist step leaves 0.03 to 1.3% of the energy gradient over the frames' turns; the hard shake stays under 3.6%
  stretch on the CPU.
- `hair_stress.cs` under `rod`: all checks pass in all three runs.
- `hair_sim.cs` and `hair_sim_lod.cs` under `rod`: pass.
- The regression with the default solver passes every scenario (`hair_single`, both sweeps, `hair_sim`, `hair_sim_lod`,
  both crowds, `hair_stress`).

## Solver comparison (B4)

Measured 2026-11-28 (step B4 of stage 2). The three solvers on [`hair_stress.cs`](../Scripting/Scenarios/hair/hair_stress.cs)
with the runner of [Running it per solver](#running-it-per-solver), three runs each: `current` from
[Stress baseline](#stress-baseline) (`stress_default_base`), `sagfree` from
[Sag-free solver measurements](#sag-free-solver-measurements) (`stress_sagfree_b2`), `rod` at its defaults as built now
(`stress_default_b4`: the runtime's default solver, `rod_shape_compliance` 0.005). Raw results are in the B4 scratch
folder (`hairB4`, durable copy `hair_tools\hairB4`); `results\table_b4.md` there has every metric by groom, case and
solver.

**Decision: `rod` is the default solver** (`HairSimSettings::solver`, `hair.sim {solver}`). `current` stays selectable
as the cheap tier; `sagfree` stays selectable as built until it is decided whether to delete it.

### The three side by side

Per groom over its six cases (ranges are over the cases, values are means over the runs; "lingering" counts case runs
whose fastest guide point is still above 50 mm/s in the 60 frames after settling):

| | `current` | `sagfree` | `rod` |
|---|---|---|---|
| `Hair::Simulate` a guide point, at rest | 8 to 9 ns | 12 to 15 ns | 19 to 23 ns |
| `Hair::Simulate`, curly groom (266,240 guide points): rest / hard shake | 2.22 / 5.18 ms | 3.25 / 7.63 ms | 6.01 / 7.43 ms |
| `Hair::Simulate`, straight (38,448) and wavy (135,168), at rest | 0.33, 1.09 ms | 0.56, 2.00 ms | 0.86, 2.53 ms |
| stretch max, worst case: straight / wavy / curly | 8.2 / 85 / 433% | 264 / 618 / 820% | 5.5 / 2.6 / 2.7% |
| style loss (mean distance from the groomed shape once settled): straight / wavy / curly | 6.3 / 17.4 / 29.0 mm | 0.00 / 0.02 / 0.20 mm before any motion, up to 13 mm after (blown-up guides) | 0.6 to 1.3 / 0.10 / 0.1 to 0.8 mm |
| deviation peak, % of `current`'s: straight / wavy / curly | 100 | 1 to 13 / 56 to 99 / 65 to 123 (the blow-ups) | 74 to 117 / 35 to 70 / 26 to 61 |
| settle time: straight / wavy / curly | 2.4 to 2.8 / 2.4 to 2.8 / 2.5 to 3.0 s | 0.1 to 0.4 / 2.6 to 3.2 / 2.4 s to never | 2.0 to 2.5 / 1.8 to 2.2 / 0.4 to 1.2 s |
| lingering case runs | 0 of 54 | 49 of 54 (fastest point at rest 0.05 to 9 m/s) | 1 of 54: one straight hard shake (below) |
| drawn vertices inside a collider, worst case peak: straight / wavy / curly | 7,138 / 53,818 / 99,487 | 148 / 14,756 / 26,254 | 7,560 / 7,572 / 5,476 |
| drawn strands' clearance at rest: straight / wavy / curly | -18.6 / +2.6 / -36 mm | +23 / -72 to +8 / -28 mm | +23 / +12.8 / +8.7 mm (straight -19 after its lingering run) |
| memory a guide row (while an instance holds rows) | 80 B (`Hair.GuidePoints`) | 80 B, and 32 B of scratch | 80 B, 32 B of frames and 80 B of scratch |
| memory a guide point of an asset | none | 16 B (`Hair.GuideRest`) | 32 B (`Hair.GuideRodRest`) |

Every solver's buffers are allocated whatever the solver: `Hair.GuideFrames` 64 MB, `Hair.GuideRodRest` 32 MB,
`Hair.GuideRest` 16 MB and `Hair.SimScratch` 160 MB at the default capacities. Costs are one profiler run each, display
awake, `allowTearing` on, every guide simulated, 1/60 s a frame (`results\cost_default_b4.json`; `current` and `sagfree`
from their sections).

**Why `rod`.** It is the only solver that keeps hair inextensible in every case (curls under 3% where `current`
stretches them to 433%), holds the groomed shape (style loss under 1.3 mm against 6 to 29 mm), comes to rest sooner,
and keeps drawn strands out of the head at rest. `sagfree` holds the shape at rest, but its wavy and curly guides blow up
under motion and its straight hair barely moves. What `rod` costs is two to three times `current`'s simulate time a guide
point, and less motion on wavy and curly hair than `current` gives (whose curls move partly by stretching, and whose
stiffness per joint does not follow segment length).

### Recovering motion under `rod`

The stabilizing pull (`rod_shape_compliance`) is what keeps rising strands up and brings them back after motion, and
also what costs the motion. Tried on the whole suite, one run each unless noted (deviation peaks as % of `current`'s):

| pull | straight / wavy / curly deviation | lingering case runs | style change, largest |
|---|---|---|---|
| 0.0025 (what step B3's measurements ran at: see its correction note) | 40 to 111 / 27 to 61 / 16 to 41 | 0 of 18; the straight hard shake alone 0 of 8 more | under 10 mm |
| **0.005 (the default)**, four runs | 74 to 131 / 30 to 83 / 22 to 63 | 1 of 72; the straight hard shake 1 of 14 (8 of them that case alone) | 234 mm in that run, under 6 mm otherwise |
| 0.0035, the straight hard shake alone | | 0 of 8 | |
| 0.0075, three runs | 94 to 121 / 39 to 81 / 27 to 58 | 0 of 54 | 33 to 42 mm: a few guides of the straight drop and the curly turn settle elsewhere |
| 0.01 (step B3) | 106 to 132 / 58 to 99 / 41 to 67 | the straight hard shake 2 of 3 | up to 260 mm |
| full on the first half of each guide, falling to none at the tip (0.005; 0.0025) | 85 to 198 / 32 to 110 / 42 to 60; 88 to 129 / 30 to 74 / 23 to 55 | 4 and 4 of 18 | 250 to 260 mm: free tips settle in new places |
| full on the first 30% (0.005; 0.0025) | 104 to 174 / 64 to 108 / 28 to 77; 94 to 124 / 39 to 73 / 36 to 61 | 5 and 5 of 18 | 270 to 280 mm |
| weakened by a point's speed against its rigid pose, halved at 0.3 m/s (0.005) | 111 to 176 / 74 to 119 / 36 to 96 | 2 of 18 | 239 mm; stretch up to 10.5% |
| the same, halved at 0.5 m/s (0.0025) | 76 to 134 / 40 to 76 / 19 to 61 | 0 of 18 | 11 mm; wavy stretch 18% |
| the same, halved at 1 m/s (0.0025), or at 0.5 m/s with 0.0035 | 48 to 123 / 31 to 74 / 16 to 73; 85 to 131 / 34 to 102 / 24 to 78 | 1 and 2 of 18 | 202 and 228 mm |

Confining the pull to the root part lets tips swing, and also lets them land somewhere else: the hair does not come back
to its style. Weakening it with speed gives motion close to `current`'s, but takes the pull away from exactly the guides
that were thrown over the crown and keep moving, and lets segments stretch. Neither is built (the experiment's controls
were removed). The default stays 0.005: the most motion with lingering guides rare (one straight hard shake in 14) and
no guide settling elsewhere otherwise. Wavy and curly hair still move 30 to 80% as far as with `current`.

### Simulation LOD and kept shapes under `rod`

`hair_sim_lod.cs` (101 checks: levels rising and falling with distance, promotion and demotion blends, guides evaluated
from parents, kept shapes on leaving and entering the view) passes under `rod`, as do `hair_sim.cs`, `hair_crowd.cs`
(simulated and not), both `hair_lod_sweep.cs` runs and `hair_stress.cs`. One thing was wrong and is fixed: in a promotion
or demotion blend `Hair::GuideLevels` pulled a guide's points toward the evaluated state but left its material frames as
the solver had left them, so for the blend's duration the frames no longer lay along the guide's segments, and render
strands skinned to it were turned by the difference. The pass now moves each frame of a blending rod guide toward the
evaluated guide's frame (its parents' there; the root's orientation for a guide of level 0, whose evaluated state is the
rigid pose) by the blend's share, and carries it onto its segment's new direction (`hairGuideLevels.hlsl`). Only this
frame's frames: the previous ones are what the frame before drew. No metric measures render strands during a blend, so
the fix is checked by the scenarios passing, not by a number.

### The crowd

`hair_crowd.cs`'s 100 grooms, simulated, swaying, the near view, one profiler run each (`b4_crowd_c1.json`,
`b4_crowd_c2.json`), ms:

| simulated | `current`: Simulate / GuideLevels | `rod`: Simulate / GuideLevels | `rod` over `current`, both passes |
|---|---|---|---|
| 26 instances, 2,006 guides, 49,982 points, 24,618 guides evaluated | 0.65 / 1.06 | 1.55 / 1.36 | +1.2 |
| 43 instances, 3,094 guides, 79,902 points, 40,938 guides evaluated | 0.93 / 1.56 | 2.25 / 2.59 | +2.3 |

(The harness's first crowd of a session simulated 26 instances and its second 43, whatever the solver, so the rows pair
like with like.) The simulate pass costs 2.4 times `current`'s (28 to 31 ns a simulated point against 12 to 13); the
guide-level pass 1.3 to 1.7 times, from writing two material frames a segment of every evaluated guide, each the mean of
three parents' frames. Facing away nothing is simulated under either (0.16 ms of hair in all). Invariant counters 0.
Nothing was optimized.

### Captures

Step B3's `captures_g4` (`curly_shake_sheet.png` in the B3 scratch folder: the curly groom, hard shake, settled before /
mid-shake / settled after, one row per solver) were taken with the pull at an effective 0.0025, so `rod`'s row moves a
little less than the default does now. They show `current`'s curls hanging lower (its 29 mm of sag), `current` and
`sagfree` flying out from the head with `sagfree` frizzing (its blown-up guides), and `rod` swinging as a mass, less far.

### Open

- **Lingering guides at the default pull:** one straight hard shake in 14 ends with a few guides thrown over the crown
  still moving against the head (0.6 m/s); pulls of 0.0025 and 0.0035 had none in 8 runs each, with less motion. The
  cause is not found (it does not reproduce on the CPU). A pull that does not fight motion needs something else to hold
  rising strands up (hair against hair through the density volume; Hsu et al. 2023 solve the rest state with the grid).
  Step S0 found it: the solve's bilateral contact holds the tips of guides thrown over the crown on the head while the
  strand pulls them off ("The guides that keep moving" in [Physics reference (S0)](#physics-reference-s0)); the CPU
  reproduces it from a traced state. Step S1 made the contact unilateral with Coulomb friction: 0 of 14 runs linger
  ([Rod corrections (S1)](#rod-corrections-s1)).
- **Motion on wavy and curly hair** is 30 to 80% of `current`'s: part of it the `l^4` stiffness per joint, which is
  physical, part the pull.
- **Cost:** two to three times `current`'s a guide point, and a costlier guide-level pass. Nothing has been optimized.
- **`sagfree`'s fate:** deleted in step S1 (the user's decision), with its entry point, controls, the `.groom` file's
  `GuideRest` array (schema 4) and 16 MB of pooled memory; the bend rows `rod` uses moved to `HairBendRowShared.h`.

### Scenarios and checks

- `HairCoreTests` passes.
- The regression script with `rod` as the default passes every hair scenario in one run (`hair_single` 23 checks, both
  `hair_lod_sweep` runs 462 each, `hair_sim` 67, `hair_sim_lod` 101, `hair_crowd` 500 and 495, `hair_stress` 41), and
  `hair_stress.cs` in three more runs; invariant counters 0. No check was changed. `hair_sim`, `hair_sim_lod` and the
  simulated crowd also pass with `BR_HAIR_SOLVER=current` (the variable now takes `current` too).

## Physics reference (S0)

Measured 2026-11-28 (step S0 of the simulation rework). A double-precision reference of the `rod` solver's energy with
finite-difference checks of every analytic row its solve uses, a single-strand physics suite in physical units on the
CPU and the GPU for `rod` and `current`, a per-substep trace of one guide and what it showed about the guides that keep
moving after violent motion, physically plausible test grooms with body colliders, and strain and penetration metrics.
Nothing in the solvers was changed: this is the reference the rework is measured against. Raw results and the tools are
in the S0 scratch folder (`hairS0`, durable copy `hair_tools\hairS0`).

### From a fibre to the solver's compliances

Every guide point is a unit mass standing for `m = rho A l` (`l` its segment's rest length), and a bend row measures
length: the component of `x_i - x_p - goal` across the goal, `l` times the joint's turn for a small turn. A joint's
bend energy in a discrete elastic rod is `EI turn^2 / (2 l)` (curvature `turn / l` over a Voronoi length `l`), and the
solve's is `m C^2 / (2 alpha)`, so

- **bend:** `alpha = rho A l^4 / EI`. `rod_bend_compliance` is `alpha` at `l` = 1 cm (`HAIR_ROD_REFERENCE_LENGTH`), so
  `rod_bend_compliance = (rho A / EI) * 1e-8 m^4 = 4 rho / (E r^2) * 1e-8` for a round fibre of radius `r`;
- **twist:** a twist row is the joint's twist times `l`, with compliance `alpha_b / rod_twist_ratio`, which gives
  `GJ = rod_twist_ratio * EI`; for a round isotropic fibre `GJ / EI = 2G / E = 1 / (1 + nu)`;
- **stretch:** `HAIR_ROD_STRETCH_COMPLIANCE` (1e-9 s^2) and the exact stretch solve after it: inextensible (the
  physical value, `rho l^2 / E`, is 4e-14 s^2 at 1 cm);
- **loads:** a load per unit mass `a` on a point is the force `m a`; a torque `tau` on a frame is `tau / m` in the twist
  step's units;
- **`current`'s** bend constraint has the same form (the point's offset from its goal) without the `l^4` scaling: its
  `bend_compliance` for the same fibre is `rho A l^4 / EI` at its own `l`. Its `shape_compliance` 0 holds the rigid pose
  (it is not "off"; a large value is).

For the reference material, E 3.5 GPa, r 40 um, rho 1300 kg/m^3, nu 0.4: `EI` 7.04e-9 N m^2, `GJ` 5.03e-9 N m^2,
`rho A` 6.53e-6 kg/m, **`rod_bend_compliance` 9.29e-6 s^2, `rod_twist_ratio` 0.714**. The default 1e-6 is a fibre of
the same modulus and density 122 um in radius (244 um across), three times a real one; the default ratio 0.7 is nu 0.43.

### Derivative checks

[`HairRodPhysicsTests.cpp`](../Plugins/Hair/tests/HairRodPhysicsTests.cpp) writes the rod's frames, twist and constraint
values again in double precision, independently of [`HairRodShared.h`](../Plugins/Hair/include/Hair/HairRodShared.h), and
compares every analytic row `HairMakeRodRows` gives (at the point, its parent and its grandparent) with central
differences of those values, over steps from 1e-2 to 1e-9 of a segment, at a joint of 0.5, 45, 90, 135, 150, 170 and 178
degrees (rest joint 20 degrees, segment 1% longer than at rest, a sag-free shift and a rest twist), with the frames
adapted to their segments and with them 1 and 6 degrees off. Errors are over the row's largest entry (rows are
dimensionless), at the best step.

| row | result |
|---|---|
| bend (two rows) | Exact derivatives of the value across a fixed pair of directions: 7e-8 to 1.6e-7, every joint, frames adapted or off. The rows leave out that the across pair turns with the goal (Gauss-Newton): against the full derivative they differ by 0.3 to 2% near straight and up to 0.96 of the row folded back, in proportion to how far the point is from its goal. |
| stretch | Exact: 2e-8 to 1.3e-7 everywhere. |
| twist (with the holonomy) | Exact where the frames are adapted: 2e-7 to 4e-7 up to 135 degrees (2.3e-5 nearly straight, where the row is 0.004). Past the fold guard (`HAIR_ROD_FOLD_GUARD`, about 139 degrees) it is held by design: 0.8 of the row at 150 degrees, 15 at 170, 380 at 178. **Not adapted, it is wrong by about half the frames' offset angle:** 0.009 to 0.014 absolute at 1 degree, 0.05 to 0.085 at 6 (1 to 2% of a curved joint's row at 1 degree, 4 to 13% at 6, and two to twelve times the row of a nearly straight joint). |
| twist step: bend load | `HairRodBendTwistLoad`'s force is minus the bend energy's slope in the frame's turn to 1e-6 or better at every joint. Its stiffness is Gauss-Newton: 11.1 against a true curvature of 0.002 with the segment 20 degrees off its goal, and positive where the true curvature is negative; so the step is safe but short, and one Newton step does not reach the twist's minimum. |
| twist step: frames | A joint's twist turns by +1 with the frame after it and -1 with the frame before it (1e-6), as the tridiagonal step assumes; the float `HairRodTwistAngle` agrees with the double one to 5e-6 rad. |
| whole strand | The analytic energy gradient (rows times values over compliances, summed) of a 12-point wavy strand pulled out of shape, frames 0.4 mm off, against finite differences of the double energy: 7e-6 of its largest component with the across pair held, 1.3e-4 with it turning. |

**No row has a derivative bug.** The inexact parts are the Gauss-Newton bend rows and twist stiffness (by design), the
fold guard (by design), and **the twist row's frames**: the rows are built at a substep's start from the frames the last
substep left, which are adapted to the segments as they were then, not as the integration has moved them. A segment
turns by its ends' relative speed over its length each substep: a 3 cm segment at 1 m/s relative turns about 8 degrees,
so under hard motion the twist row's holonomy is off by 0.05 to 0.07 (5% or more of the row). Carrying each frame to
its segment's integrated direction (`HairRodTransportFrame`) before the rows are built would make it exact; that is
S1's to decide.

### The physics suite

A straight 10 cm strand of the reference fibre clamped at the root (the two kinematic points), at 8, 16, 32 and 64
segments, no gravity (so no sag-free rest state), 4 substeps of 1/240 s, drag 3/s unless said: static tip deflection
under a tip force and under a uniform load (each 1 mm in theory: `F L^3 / 3EI`, `q rho A L^4 / 8EI`), the first mode
after releasing the uniform load with no drag (`1.8751^2 sqrt(EI / rho A L^4) / 2 pi`, 1.836 Hz) and its damping ratio,
pure torsion under a torque on the tip frame (`tau L / GJ`, 0.1 rad), and objectivity: the tip-loaded strand at rest,
then points, frames, root and load moved by one rigid motion (70 degrees about a skew axis and 22 cm), the drift over
2 s. On the CPU (`HairRodCpu.h`'s rod substep, the shader's text, and a port of `current`'s), shares of theory:

| solver | segments | tip load | uniform load | f1 | damping ratio | torsion | objectivity drift |
|---|---|---|---|---|---|---|---|
| `rod`, pull off | 8 / 16 / 32 / 64 | 0.820 / 0.908 / 0.954 / 0.977 | 0.902 / 0.955 / 0.978 / 0.989 | 1.008 / 1.001 / 1.000 / 0.999 | 0.024 | 0.875 / 0.938 / 0.969 / 0.984 | 1e-7 m |
| `rod`, pull 0.005 (the default) | 8 / 16 / 32 / 64 | 0.27 / 0.29 / 0.30 / 0.30 | 0.27 to 0.28 | 1.81 / 1.86 / 1.89 / 1.90 | 0.044 to 0.046 | as pull off | 2e-7 m |
| `rod`, all defaults (bend 1e-6, ratio 0.7, pull 0.005), against the 122 um fibre | 8 / 16 / 32 / 64 | 0.66 / 0.72 / 0.75 / 0.77 | 0.72 / 0.74 / 0.75 / 0.76 | 1.12 / 1.12 / 1.13 / 1.13 | 0.082 | 0.89 to 1.00 | 3e-7 m |
| `current`, pull off | 8 / 16 / 32 / 64 | 2.1 / 24 / 53 / 54 | 2.1 / 24 / 51 / 46 | 0.65 / 0.18 / none / none | 0.016 / overdamped | none | not settled (0.8 to 7 mm drift with no motion either) |
| `current`, pull 0.01 (the default) | 8 / 16 / 32 / 64 | 0.64 / 1.42 / 3.0 / 5.5 | 0.58 / 0.79 / 0.84 / 0.86 | 1.22 / 1.04 / 0.96 / 0.92 | 0.020 to 0.029 | none | 1e-6 to 1e-5 m |

On the GPU ([`hair_physics.cs`](../Scripting/Scenarios/hair/hair_physics.cs): 64 horizontal strands on a sphere, guide 0
followed by the trace; the load is wind across the strands at drag 10/s, then wind and drag off; the strand is 88.5 mm,
the generator's length variation, and theory is for that length; objectivity is the guides' mean distance from their
rigid pose after the head turned 90 degrees in 3 s and held 4 s, no load, drag 3/s):

| solver | segments | uniform load | f1 (2.347 Hz in theory) | damping ratio | after the slow turn |
|---|---|---|---|---|---|
| `rod`, pull off | 8 / 16 / 32 / 64 | 0.938 / 0.989 / 1.015 / 1.022 | 1.008 / 1.000 / 0.999 / 0.999 | 0.031 | 7 / 1.7 / 1.2 / 1.1 um |
| `current`, pull off (`shape_compliance` 1e9) | 8 / 16 / 32 / 64 | 3.5 / 35 / 58 / 49 | 0.51 / none / none / none | 0.016 | 0.03 / 0.10 mm, then 27 / 30 mm (never recovered from the load) |

What this says:

- **`rod`'s elasticity is right and resolution-invariant.** With the pull off it converges to the cantilever's theory as
  segments get shorter, the first mode is within 0.8% at 8 segments and 0.1% from 16, and the same strand rings at the
  same frequency at every resolution: the `l^4` normalization is right. Its errors are the discretization's: the first
  segment is the clamp (the torsion's `(N - 1) / N` exactly, and part of the deflection's 1.5/N), and every point carries
  a full segment's mass, the tip too. It is objective to 1e-7 m. The GPU agrees with the CPU on the frequency to 0.1%;
  its static deflection is 3 to 4% above the CPU's at the same resolution (cause not found; the frequency says the
  stiffness is the same, so it would be the load).
- **The position solve damps.** With no drag a free strand rings with a damping ratio of 0.024 at 1.84 Hz and 0.031 at
  2.35 Hz: `omega h / 2`, backward Euler's, at any resolution. At 4 substeps a 2 Hz strand loses 15 to 18% of its
  amplitude a cycle with no drag at all.
- **The shape pull dominates a real fibre.** At 0.005 a 10 cm strand of real hair deflects 27 to 30% as far as its
  elasticity says, and rings 1.8 to 1.9 times too fast; with the default (three times too stiff) bend it still takes a
  quarter off. Physical support has to come from somewhere other than the pull (the plan's S4).
- **`current` has no stiffness of its own.** One bend sweep is far softer than its compliance says and gets softer with
  resolution: 2 times the theory's deflection at 8 segments, 24 to 58 at 16 and more, and no ringing at all past 8
  segments. What holds `current`'s hair is its pull.

Run it with `HAIR_ROD_PHYSICS_ONLY=1 HairCoreTests` (about a second); it is part of `HairCoreTests`. The GPU suite is
`hair_physics.cs` and `hair_physics.py <out>.json` in the step's tools.

### The simulation trace

`hair.trace` follows one guide through every substep into `Hair.SimTrace` (16 MB, `HAIR_SIM_TRACE_*` in
`HairRuntimeGPUTypes.h`): `{mode: "guide", instance, rank}` a named guide from the next frame, `{mode: "auto", speed}` the
first guide whose fastest point ends a frame faster than `speed`, `{mode: "off"}` stops (and empties the header, so dump
before it). For each substep and point: the position after the integration and the pull, after the colliders'
projection, after the solve and at the end; the velocity's start at the end (`solverPrevious`); the gap to the nearest
collider; the rod solve's contact normal and the normal part of the move it gave the point before the contact filter
took it out; the solve's four multipliers; the material frame. 3,970 substeps of a 33-point guide fit. `hair.dump
{buffer: "sim_trace", rows}` writes it (16-byte rows; the header's two rows say the point count and the substeps
written). `hair_stress.cs` arms it after every case has settled with `HAIR_STRESS_TRACE=<m/s>` and writes
`<out>_trace_<groom>_<case>.bin`; `trace.py` and `linger_analyse.py` in the step's tools read and analyse it.
`HAIR_ROD_REPLAY=<trace>` with `HAIR_ROD_PHYSICS_ONLY=1` (and `HAIR_ROD_REPLAY_GROOM`, `_YAW`, `_PULL`, `_FROM`) starts the
CPU's rod substep from a traced state: it follows the GPU to 1e-7 m after one substep and 1e-6 to 1.6e-5 m after 64, and
then runs 4 s with the contacts held in the solve and with them only projected after it. Tracing costs nothing when off
(one branch on a constant).

### The guides that keep moving

`hair_stress.cs`, straight groom, `shake_hard`, the trace armed at 0.05 m/s after the settle:

| pull | runs | lingering (fastest point above 50 mm/s in the 60 frames after settling) |
|---|---|---|
| 0.01 | 6 | 5 (0.43 to 3.8 m/s; style change 226 to 264 mm) |
| 0.005 (the default) | 14 | 3 (0.65 to 3.9 m/s; style change 213 to 238 mm); a fourth run threw guides over the crown that came to rest at 47 mm/s. Step B4 counted 1 in 14 of this case: the rate is somewhere around 1 in 7 to 1 in 14. |

Eight guides were captured, five at 0.01 and three at 0.005 (`linger_l1`, `linger_l2`; `linger_analyse.py` prints what
follows for each). Seven are the same picture:

- a 9-point guide (a straight cluster's vertex level 3: 3 cm segments) thrown over the crown in the shake: its root 36
  to 63 degrees from the crown, its tip nearer the crown than its root (16 to 39 degrees), lying on the head;
- the tip's two points are held by the contact lock in every substep (100% of substeps, the head only: the neck, and "only
  the first collider counts", never come into it);
- **the solve wants to lift them off and the lock does not let it**: the normal part of the move the solve gives those
  points is outward in 74 to 100% of the point-substeps, 0.34 to 1.0 mm a substep, about 0.1 to 0.25 m/s of outward
  velocity taken away every substep: the bilateral contact holds the tip down against the strand's bend and pull;
- the guide moves on a cycle of 0.4 to 2.8 Hz at 0.1 to 0.8 m/s, and its kinetic plus gravitational energy is the same at
  the start and the end of 5 s: per substep the integration and the pull put 0.036 J/kg in (straight r1), the solve takes
  0.027 out, the projection 0.005 and the friction 0.004. Something keeps feeding the cycle what the drag takes out.
- **Replayed on the CPU** from the traced state (the same substep, following the GPU to 1e-6 m): with the contacts held in
  the solve the guide keeps moving at 0.2 to 0.8 m/s for 4 s with the same points held; with them only projected after
  the solve, the same state comes to rest (fastest point 2.5 to 18 mm/s in the last second) with no point left on the
  head; so does a stiffer pull (0.0025) with the lock in place, which keeps the tip off the head.

Other changes to the replay leave those seven moving as fast: the frames carried to their segments before the rows are
built (the twist row's finding above), eight twist steps a substep instead of one, the friction step keeping no outward
velocity, or a twist 100 times weaker.

**The bilateral lock in `HairRodContactNormal` is confirmed as the cause** of those seven: each lingering guide is held on
the head by it while the solve pulls the other way, and taking the lock away (projection only) or keeping the tip off the
head (a stiffer pull) lets the same state settle. Unilateral contact (S1) is the fix; it is not made here. The guides are
the straight groom's coarsest (9 points), whose 3 cm segments are the stiffest per joint and lie on the head at their
tips only.

**The eighth is something else** (0.005, run 3; the trace took the first guide over 0.05 m/s, a slow one, while the run's
fastest point was 3.9 m/s): its last point lies on the head and slides 18 mm back and forth round it at 0.05 to 0.1 m/s,
one point held, the solve wanting it off (0.36 mm a substep), and its energy is as constant. Replayed, it keeps moving
with the lock taken away, with no outward velocity kept, with the frames carried, with eight twist steps; it comes to
rest with a twist 100 times weaker, or with the pull at 0.0025. So a second, slower source of energy involves the twist
coupling of a strand lying on the head. S1 should keep this trace (`linger_l2\stress_default_l2_r3_trace_straight_shake_hard.bin`)
as a test case after the contact is made unilateral.

### Plausible grooms

`hair_stress.cs` has two grooms that do not stand off the head, run only when `HAIR_STRESS_GROOMS` names them:
`combed` (straight, 25 cm, 20,000 strands of 33 points, leaving the scalp at 15 degrees toward the back and down,
`comb` `[0, -0.4, 1]`, and lying on the head under the generator's droop) and `shoulder` (the same at 40 cm and 20 degrees,
with the body). The body (`HAIR_STRESS_BODY=1` adds it to any groom) is two capsules on the head's entity: shoulders
across, 34 cm wide, radius 5 cm, their top 21 cm under the head's centre, and a torso of radius 13 cm from 36 to 66 cm
under it; they turn and fall with the head. The generator knows only the head, so the shoulder groom's groomed shape goes
through the shoulders and its first settle lays the guides onto them. One run of every case each (`grooms\`), the trace
armed:

| | `combed`, `rod` | `combed`, `current` | `shoulder`, `rod` | `shoulder`, `current` |
|---|---|---|---|---|
| settle time | 1.6 to 2.4 s | 2.1 to 2.7 s | 1.5 to 2.2 s | 1.9 to 2.6 s |
| deviation peak | 10 to 76 mm | 23 to 80 mm | 18 to 103 mm | 15 to 103 mm |
| style loss / style change, largest | 0.3 mm / 4 to 28 mm | 2.7 mm / 0.5 to 2.0 mm | 4.6 to 8.1 mm / 82 to 168 mm | 5.0 to 11.5 mm / 0.2 to 251 mm |
| strain, largest / p95 peak | 0.02 to 0.21% / 8e-6 to 1.8e-4 | 0.15 to 5.9% / 2.6e-4 to 1.4e-3 | 0.34 to 8% / 4e-6 to 6e-6 | 1.7 to 3.9% / 4e-6 to 6.4e-5 |
| penetration in motion: depth, time, strands | 10 to 54 mm, 2 to 6 s, 1 to 22% | 32 to 89 mm, 2.5 to 6.3 s, 4 to 21% | 50 to 80 mm, 1.9 to 5.9 s, 19 to 40% | 50 to 95 mm, 2.4 to 6.1 s, 16 to 37% |
| at rest after: depth, strands | 1 to 17 mm, 0.5 to 0.8% | 20 mm, 1.6% | 50 mm, 14 to 23% (12% before) | 47 to 64 mm, 10 to 14% |
| lingering (above 50 mm/s after settling) | none (13 mm/s at most) | none | **4 of 6 cases** (0.2 to 2.1 m/s) | none |

- **Combed hair is the well-behaved case**: supported by the scalp near the root, it settles in 2 s with no lingering,
  sags 0.3 mm from its groomed shape (style change 4 to 28 mm: guides lying on the head settle a little away from where
  they were, as hair would), and drawn strands are 1 to 17 mm into the head on under 1% of strands at rest. `current` sags 2.7 mm and leaves 20 mm.
- **Under `rod` hair draped on the shoulders keeps moving**: in four of the six cases guides of 9 points lie over the
  shoulder capsule with two points held by the contact lock and the point between them free, at 0.7 to 0.8 m/s with
  constant energy, as on the crown; here the solve's normal move at the held points is mostly inward (the lock is
  holding them on, 38 to 45% of the time it wants them off). Not replayed (the CPU reference has the head and neck only);
  S1's unilateral contact should be checked on it. `current` has none.
- **Interpolated strands go through the body**: a third of the shoulder groom's drawn strands are inside a collider in
  motion and 12 to 23% at rest, 50 mm deep: what S8's render-strand repair is for.

### Strain and penetration metrics

`hair.sim`'s metrics have strain percentiles (`strain_p50`, `strain_p95`, `strain_p99` from a 40-bin histogram of every
simulated segment, a factor sqrt 2 a bin; `compression_max`) and the drawn strands that penetrate
(`strand_inside_strands`); `hair_stress.cs` reports strain as `(L - L0) / L0` with its p95 and maximum and penetration
as depth, duration and the share of strands ([Stress baseline](#stress-baseline), "Metrics"), and keeps the old counts.
Under `rod` the p95 is the bin edge 5.7e-6 in every case of the straight groom (the stretch solve's floor at rest), so
the tail is the maximum: straight `shake_hard` 0.5 to 14% in the S0 runs.

### Cost

The simulate pass gained the strain histogram (an 8-bit count per bin in registers, 40 atomics at most a guide) and the
trace's test; with tracing off nothing else runs. `stress_cost.py` (profiler, display awake, `allowTearing`, every guide
simulated, `rod`), against step B4's run (`cost_default_b4.json`), ms of `Hair::Simulate`:

| groom | rest (B4 / S0) | shake (B4 / S0) | gusts (B4 / S0) |
|---|---|---|---|
| straight | 0.861 / 0.821 | 1.51 / 1.41 (+-0.2) | 0.862 / 0.836 |
| wavy | 2.527 / 2.498 | 4.71 / 4.42 (+-0.6) | 2.541 / 2.512 |
| curly | 6.005 / 5.940 | 7.43 / 6.55 (+-1.0) | 5.974 / 5.955 |

No cost: the S0 run is 1 to 5% faster at rest (run to run; the shake's spread is larger than any difference).
`Hair::GuideLevels` and `Hair::Evaluate` (which counts penetrating strands now) are unchanged within 0.01 ms. Pooled
memory grows by `Hair.SimTrace`, 16 MB.

### Scenarios and checks

- `HairCoreTests` passes, the new checks with it (every bend and stretch row, and the twist row where it is meant to be
  exact, within 1e-3 of its finite difference; the physics suite finite). No check was changed; `HairRodTests.cpp`'s CPU
  substep moved to `HairRodCpu.h` unchanged (its printed numbers are the same), with test-only loads and diagnostic flags
  whose defaults are the shader's.
- The regression with `rod` as the default passes every hair scenario in one run (`hair_single` 23 checks, both
  `hair_lod_sweep` runs 462 each, `hair_sim` 67, `hair_sim_lod` 101, `hair_crowd` 500 and 495, `hair_stress` 41);
  invariant counters 0 (`stale_guides`, `starved_rows`, `stale_guides_drawn`, `unseen_strands_drawn`, `capped_frames`).
  `hair_stress.cs` with traces passed in 20 more runs of the straight `shake_hard`, and on the plausible grooms under both
  solvers; `hair_physics.cs` passes (24 checks).
- Not done: the debug-layer drive (no pass or binding changed but the simulate pass's one new UAV).

## Rod corrections (S1)

Measured 2026-11-28 (step S1 of the simulation rework). The rod solver's contact made unilateral with Coulomb friction,
its twist brought to torque equilibrium, a physical material per groom, and stage 2's `sagfree` solver deleted.
[The rod solver](#the-rod-solver) describes the result; this section has the choices and the measurements. Raw results
and the tools are in the S1 scratch folder (`hairS1`, durable copy `hair_tools\hairS1`).

### What changed and why this form

- **Unilateral contact by an active set inside the banded solve.** The solve already held a point in contact through
  `W = I - n n^T`; what it lacked was letting go. The sign of the reaction is free to read at each point during the
  back sweep (the part of its move the filter removed), so the smallest change was: solve, and if any normal would pull,
  take the moves back, mark those normals released and solve again (at most three solves; the last keeps what it has).
  A projected Gauss-Seidel or a complementarity solve over the contacts would have needed multipliers kept between
  sweeps; the banded factorization is rebuilt in one pass anyway. Two colliders at a point give an orthonormal span
  (`HairRodContactSpan`), and their reactions are split back onto the two normals to decide which to release. A point's
  released normals are a bitmask in registers (a guide has at most 63 free points). Contact and its normals are measured
  against the colliders at the substep's end pose, where the projection put the point.
- **Coulomb friction in positions** (Macklin et al. 2014), bounded by the normal reaction accumulated over the substep
  (projection depths and what the solve's filter took out, both lengths per unit mass, so `mu` times it is in the same
  units as the slide), relative to the collider's material point (the colliders' rigid motion from the frame before,
  `HairColliderSurfaceStep`). Stage 2's friction took 30% of a point's sliding velocity a substep within 0.5 mm of a
  surface, whether or not it touched it, and moved no position: a point on a slope crept, and nothing held hair on a
  turning head. Applied after the stretch solves, static friction on the hard shake's moving scalp stretched straight
  guides 55% on the CPU; before them, 0.06%.
- **Frames carried before the rows** (S0's holonomy finding), and **the frames' update iterated**: up to four Newton
  steps a substep, stopping when no frame turns more than 1e-4 rad. One step was not enough, and stage 2's Gauss-Newton
  curvature of the bend's twist load converges only linearly (on the straight groom's hard shake the largest turn after
  eight steps was still 1.3e-2 rad in the worst sampled substep). The exact curvature (`HairRodBendTwistLoad`) converges
  in two or three steps near the minimum but sent strands pulled far out of shape (a curly guide pulled 3 cm) to another
  stationary point: so the steps are Gauss-Newton until the turns are under 0.15 rad and exact after (the exact one
  floored at a tenth of Gauss-Newton's). A trust region of 0.2 rad a step on exact steps from the start was tried and did
  not converge on that strand; dropped.
- **Physical material** (`GroomPhysicalMaterial`, in the `.groom` header, schema 4): radius, density, Young's modulus,
  `G / E`, fibre count `N`, bonding exponent `b`, Coulomb coefficients and drag. The bend compliance at 1 cm is
  `N^(1-b) 4 rho / (E r^2) 1e-8` (S0's mapping with the guide's mass and stiffness), `GJ / EI = 2 G / E`. Defaults
  reproduce stage 2's rod: a 40 um keratin fibre (3.5 GPa, 1300 kg/m^3, `G / E` 0.35, a Poisson ratio of 3/7), `N` 100,
  `b` 1.4839 (`9.29e-6 * 100^-0.4839 = 1.00e-6` s^2), `GJ / EI` 0.7. Per groom, not per guide: the builder has no
  per-strand attribute to carry it. `hair.sim {rod_bend_compliance}` stays as an override (0 by default) for sweeps;
  `rod_twist_ratio` is gone.
- **`sagfree` deleted**: its entry point, controls, `HairSagFree.h/.cpp`, `hairSagFree.hlsli`, `HairSagFreeTests.cpp`, the
  `.groom` file's `GuideRest` array and `Hair.GuideRest` (16 MB). The bend rows the rod uses moved to
  `HairBendRowShared.h` (the 3x3 block solver went with `sagfree`).

### Tests

[`HairRodContactTests.cpp`](../Plugins/Hair/tests/HairRodContactTests.cpp), on the CPU substep (the shader's text):

| test | result |
|---|---|
| release: a stiff 10 cm strand bent 6 mm down onto a sphere under its tip, no gravity | the first solve wants the tip 0.43 mm outward and lets go; after 0.1 s the tip is 9.4 mm off the sphere. With stage 2's bilateral contact: 0.006 mm (held) |
| release: a 15 cm strand resting across a capsule under gravity, its root lifted 5 cm | comes off: its lowest point 21.8 mm above the capsule after 1 s (bilateral the same here: the stretch passes lift it too) |
| slope: a free point across a slope (a 2 m sphere), from rest, 0.5 s, `mu_s` 0.4 (tan theta = mu_s at 21.80 degrees) | under 5e-7 m of slide up to 21.3 degrees; slides 11.5 mm from 21.8 degrees on (kinetic, `mu_k` 0.3); 18 mm without friction |
| moving capsule: a strand sliding 0.3 m/s across a capsule's top, drag off, the capsule and root at rest or moving at 0.72 m/s | the two agree relative to the capsule to 5.5e-7 m after 0.5 s; energy relative to the capsule falls monotonically and stays below the frictionless run's |
| twist: hair_stress.cs's hard shake on 32 guides of each stress groom | Newton steps to reach 1e-4 rad: median 3, 99th percentile 6 (straight) and 3 (wavy, curly); the four allowed leave a larger turn in 1.4% of substeps |
| twist: a wavy guide pulled out of shape, its tip frame turned 0.3 rad | the energy's slope over the frames' turns is 9.6e-2 of its starting value after one step, 1.1e-3 after the default steps |

`HairRodPhysicsTests.cpp` also checks the exact curvature against finite differences wherever it is above its floor.

### The guides that kept moving

The eight S0 traces replayed on the CPU (`HAIR_ROD_REPLAY`, with variants added for stage 2's solver and its friction
modelled on the CPU, `RodSettings::legacyFriction`; `replay\replay_l1.txt`, `replay_l2.txt`):

| variant | the seven contact-lock traces, fastest point in the last second | S0's eighth (guide 3059) |
|---|---|---|
| as built | 2.5 to 11 mm/s | 4.6 mm/s |
| stage 2 (bilateral, frames not carried, one Gauss-Newton step, its friction) | 0.20 to 0.86 m/s | 0.10 m/s |
| stage 2 with unilateral contact only | 2.5 to 18 mm/s | 0.10 m/s |
| stage 2 with Coulomb friction only | 0 to 12 mm/s (three held still on the head by static friction) | 0 |
| stage 2 with frames carried and twist to equilibrium | 0.28 to 0.86 m/s | 0.10 m/s |
| stage 2, its friction without its 0.5 mm band / without its tangential part / no friction | | 4.9 mm/s each |
| stage 2, its friction keeping inward velocity | | 0.10 m/s |

- The seven are the contact lock (S0's finding); unilateral contact alone, or Coulomb friction alone, lets each settle.
- **The eighth's energy source is stage 2's friction band**: the share of tangential velocity taken off a point that is
  within 0.5 mm of the head but not in contact (no normal force, so physically no friction), with its position left
  where the velocity took it. Without the band, without the tangential part, or with no friction at all, the same
  state settles; the twist changes (carrying, equilibrium) do not matter to it. How that damping feeds the cycle (the
  solve's position moves, taken as velocity at the next substep, against a point whose own inertia the damping removes)
  is a hypothesis, not shown. Coulomb friction has no band: a point takes friction only with a normal reaction.

### Lingering and the stress suite

`hair_stress.cs`, the default solver (runner as before; trace armed at 0.05 m/s where named):

| run | lingering case runs (fastest point above 50 mm/s in the 60 frames after settling) |
|---|---|
| straight `shake_hard`, 14 runs, pull 0.005 (default) | **0 of 14** (S0: 3 of 14; rest speeds 3.5 to 11 mm/s, style change 0.1 mm, stretch max 0.2 to 4.1%) |
| straight `shake_hard`, 14 runs, pull 0.01 | **0 of 14** (S0: 5 of 6) |
| the whole suite, 3 runs | 0 of 54 (stage 2 rod in B4: 1 of 54) |
| `combed` with the body, every case, 2 runs | `wind_gust` at 53 mm/s in both runs (the same state; S0 ran it without the body: none), the others 4 to 10 mm/s |
| `shoulder` with the body, every case, 2 runs | 10 of 12 (S0: 4 of 6) |

The shoulder groom is not the contact lock: the two guides traced (picked at 0.05 and 0.4 m/s) touch no collider in the
trace, and their energy falls to nothing within 5 s; the groom's 40 cm, 9-point guides already move at 0.9 m/s before
its cases start (its groomed shape goes through the shoulder capsule, and the first settle lays them over it), and the
scenario's "settled" comes before they stop. A longer settle, or a settle test on the fastest point and not the mean,
would tell slow settling from lingering; not changed here.

The suite against `current` (B1's baseline) and stage 2's rod (B4), means of three runs each (`results\table_s1.md`):
the rod as corrected is the B4 rod within the run-to-run spread on every case but these: straight `shake_hard`
stretch max 0.9% (B4 5.5%), its style change 0.07 mm (B4 78 mm: B4's lingering run) and rest speed 6 mm/s (B4 0.21);
curly `wind_gust` stretch max 3.6% (B4 2.7%) and straight `wind_steady` 0.43% (0.002%). Deviation peaks, style loss
(0.64 / 0.10 / 0.3 to 0.8 mm), settle times and clearances are unchanged.

The GPU physics suite (`hair_physics.cs`, now loading the reference fibre through `hair.load {physical}` with `N` 1 and
`b` 1) gives S0's numbers to the digit: static deflection 0.938 / 0.989 / 1.015 / 1.026 of theory, f1 1.008 to 0.999,
zeta 0.031, objectivity 0.6 to 7 um. The CPU suite is S0's too (the contact and friction do not touch a free strand).

### How far the pull can be lowered

The pull's compliance swept, one run of every case of the stress suite and of the plausible grooms with the body
(`results_pull\`; 0.005 is the three runs above). A larger compliance is a weaker pull; 0 is none. Motion is the
deviation peak against `current`'s over the cases:

| compliance | straight / wavy / curly: lingering, style loss max, motion % of `current` | worst style change | `combed` / `shoulder`: lingering, style loss max |
|---|---|---|---|
| 0.001 (stiffer) | 0 / 0 / 1 of 6; 0.20 / 0.09 / 0.45 mm; 15-66 / 12-27 / 8-26 | 13 mm; curly stretch 27% | 0 / 3 of 6; 0.18 / 2.9 mm |
| 0.0025 (stiffer) | 0 / 0 / 0; 0.39 / 0.08 / 0.65 mm; 38-125 / 27-58 / 16-60 | 12 mm | 0 / 3; 0.24 / 5.2 mm |
| **0.005 (default)** | 0 / 0 / 0 of 18; 0.64 / 0.10 / 0.78 mm; 62-128 / 33-86 / 24-62 | 5 mm | 2 / 10 of 12; 0.31 / 7.7 mm |
| 0.01 | 0 / 0 / 1 of 6; 1.0 / 0.17 / 0.90 mm; 91-130 / 36-91 / 39-72 | 112 mm (a straight `drop` guide settles elsewhere) | 0 / 4; 0.41 / 10 mm |
| 0.02 | 1 / 0 / 3; 3.0 / 0.27 / 1.1 mm; 109-185 / 62-109 / 45-87 | 187 mm | 0 / 2; 0.51 / 14 mm |
| 0.05 | 4 / 0 / 4; 13 / 0.42 / 2.6 mm; 111-164 / 74-117 / 53-103 | 340 mm | 2 / 5; 3.1 / 18 mm |
| 0 (none) | 4 / 4 / 6; 46 / 3.0 / 6.5 mm; 102-195 / 64-134 / 48-117 | 376 mm; curly stretch 142% | 1 / 6; 0.92 / 27 mm |

**The default stays 0.005.** 0.01 passes the straight hard shake 14 of 14 and keeps style loss under 2 mm on the stress
grooms, and gives straight hair `current`'s motion (91 to 130%), but one curly `wind_gust` lingered (88 mm/s) and a
straight `drop` guide settled 112 mm from its style; 0.02 and above lose style and linger. With the pull off the radial
stress grooms still fall over (straight style loss 46 mm), as S0 found: unilateral contact and friction hold hair that
lies on the head (`combed` keeps 0.9 mm of style with no pull) but not hair that stands off it, which is S4's question.

### Cost

`stress_cost.py` (profiler, display awake, `allowTearing`, every guide simulated), `Hair::Simulate` in ms against S0's
run (`results\cost_default_s1.json`, S0's `cost_default_s0.json`):

| groom (guide points) | rest (S0 / S1) | shake (S0 / S1) | gusts (S0 / S1) |
|---|---|---|---|
| straight (38,448) | 0.821 / 0.948 | 1.41 / 2.33 (+-0.4) | 0.836 / 1.32 |
| wavy (135,168) | 2.50 / 2.76 | 4.42 / 6.19 (+-0.9) | 2.51 / 3.96 |
| curly (266,240) | 5.94 / 6.66 | 6.55 / 9.51 (+-1.7) | 5.96 / 9.63 |

At rest 11 to 15% more (the frames carried, the twist's second step, the contact span); in motion 40 to 65% more: the
solves taken again after a release and up to four twist steps, both only where something moves. `Hair::GuideLevels` is
unchanged. Rest is 20 to 25 ns a guide point, motion 29 to 61. Not optimized; the cheap levers, if wanted, are fewer
twist steps (the second is most of the gain: the tail past it is 1 to 4% of substeps) and one re-solve instead of two.

### Scenarios and checks

- `HairCoreTests` passes, with the new contact, friction and twist tests and the schema 4 round trip (a non-default
  material saved and loaded, an out-of-range one refused).
- The regression with `rod` as the default passes every hair scenario (`hair_single` 23 checks, both `hair_lod_sweep`
  runs 464 and 462, `hair_sim` 67, `hair_sim_lod` 101, `hair_crowd` 500 and 495, `hair_stress` 41), and `hair_stress.cs`
  in three more runs and every sweep run; invariant counters 0 (`stale_guides`, `starved_rows`, `stale_guides_drawn`,
  `unseen_strands_drawn`); `hair_physics.cs` passes (24 checks).
- Not done: the debug-layer drive (no pass or binding was added; the simulate pass lost one SRV).

## Cosserat prototype measurements (S2, stopped)

Measured 2026-11-28 (step S2 of the simulation rework): the `cosserat` solver ([The Cosserat solver](#the-cosserat-solver))
against `rod` as corrected in S1. **The comparison was stopped part-way by the user's decision: `rod` stays the default and
is carried forward; `cosserat` stays in the tree as a selectable option.** What follows is only what had been measured by
then; the substeps x sweeps grid was not finished (4 and 8 substeps with 2 and 8 sweeps, and 16 x 2, were not run, nor
the GPU physics suite, the rest-state variants on the GPU or the plausible grooms under `cosserat`). Raw results and the
tools are in the S2 scratch folder (`hairS2`, durable copy `hair_tools\hairS2`; `results\table_s2.md`).

### Choices made

- **Gauss-Seidel, not Jacobi.** One thread per guide makes a serial sweep along the strand free.
- **One stiffness for bend and twist** (the paper's): `GJ = EI`, so torsion reads 0.714 of theory for the reference fibre.
- **The stretch stiffness is a ratio to the bend's** (`cosserat_stretch_ratio`, default 0.25), not `EA`, plus one exact
  stretch solve after the sweeps. With `EA` the bend cannot move the points in a few sweeps. Ratio 1 leaves curly guides
  jittering at rest (36 mm/s on the CPU at 16 substeps). Ratio 4 is stable, but resolves bend worst.
- **The adaptive start** (Chen et al. 2024) is needed. Without it a strand at rest sags 4 to 15 mm, because a few sweeps
  cannot lift back each substep's gravity step.
- **Sag-free rest state in its own parameters** (prestressed directors and turned rest joints, walked from the tip,
  worked out each frame). It is exact at the groomed shape up to float rounding (under 0.25% of gravity left).
- **Over-relaxation (SOR) of the sweeps was tried and is unstable** (negative damping); it was removed.

### CPU: physics suite, contact, traces

The physics suite ([Physics reference (S0)](#physics-reference-s0); `HAIR_COS_SUITE=1`), the reference fibre with the
pull off. Shares of theory are for tip load, f1 and torsion; zeta is the damping ratio of the free ring.

| solver, substeps a 1/60 s frame x sweeps | 8 segments | 16 | 32 | 64 |
|---|---|---|---|---|
| `rod`, 4 | tip 0.82, f1 1.01, zeta 0.024, torsion 0.875 | 0.91, 1.00 | 0.95, 1.00 | 0.98, 1.00 |
| `cosserat`, 4 x 4 (defaults) | 0.94, 1.06, zeta 0.13, torsion 0.625 | 5.5, 0.49 | 51, 0.13 | 76, none |
| `cosserat`, 16 x 4 (ratio 0.25, 1 pass) | 0.86, 1.09, zeta 0.021 | 1.00, 1.03 | 5.8, 0.49 | 51, 0.13 |
| `cosserat`, 16 x 4 at ratio 1 | 0.83, 1.12 | 1.7, 0.84 | 20, 0.26 | 68, none |
| `cosserat`, 16 x 4 at ratio 4 | 0.89, 1.10 | 5.2, 0.44 | 48, none | 74, none |

- **Fine strands get no bend stiffness.** Gauss-Seidel on bending (a fourth-order operator) converges like n^4 sweeps,
  and the frames are quasistatic, with no inertia to regularize them. So past about 16 segments a 10 cm reference fibre
  creeps limp under a tip load: even 10 s of settling (38,400 sweeps) does not reach equilibrium.
- **It is right only where the sweeps converge:** coarse strands, many substeps. The fused variant (one sweep over both)
  gives the same numbers.
- The uniform-load column is not meaningful under the adaptive start: it starts each substep without the load.
- The torsion column is GJ = EI's.

Further CPU results:

- **Contact tests** (`HairRodContactTests.cpp`, rerun under `cosserat`; each 1/240 s substep is 4 cosserat substeps):
  - Release: the bent strand springs 8.5 mm off the sphere in 0.1 s; the lifted strand comes 24 mm off the capsule.
  - Slope: slip begins at 21.3 degrees (theory 21.8).
  - Moving capsule: a capsule at rest and one moving give the same relative motion to 1.6e-6 m. With the solver's
    elastic energy counted, energy never rises and stays below the frictionless run's.
- **S0's eight lingering traces** replayed under 16 x 4: all settle (fastest point 5 to 16 mm/s in the last second;
  `rod` 2.5 to 36).
- **Stress grooms on the CPU** (64 guides each), 16 x 4: at rest 0.01 mm from the groomed shape (`rod` 0.1). Under the
  hard shake, stretch 0.5 / 1.5 / 2.5% (straight, wavy, curly) and deviation like `rod`'s.
- **At 8 substeps the curly groom jitters at rest** (70 to 190 mm/s) in every variant tried; 16 substeps is stable.

### GPU: stress suite and cost

`hair_stress.cs` (new settle, below), `rod` 3 runs, `cosserat` (ratio 0.25, 1 stretch pass, sag-free, pull 0.005).
Lingering means the fastest point is over 50 mm/s in the rest window. Motion is the deviation peak as a share of
`current`'s B1 baseline.

| variant | groom | lingering | strain max %, worst | strain p95 peak | style loss mm | motion % of `current` | settle s |
|---|---|---|---|---|---|---|---|
| `rod` (3 runs) | straight / wavy / curly | 0 / 0 / 0 of 18 | 1.95 / 3.88 / 3.60 | 8e-6 / 1.6e-5 / 2.3e-5 | 0.63 / 0.10 / 0.19 | 70-131 / 34-86 / 26-71 | 2.28 / 1.94 / 0.59 |
| `cosserat` 16 x 4 (3 runs) | straight / wavy / curly | 0 / 0 / 0 of 18 | 19.3 / 3.5 / 4.0 | 1.8e-4 / 2.9e-3 / 2.3e-2 | 0.25 / 0.01 / 0.05 | 68-179 / 34-79 / 46-92 | 3.05 / 1.29 / 1.46 |
| `cosserat` 16 x 4 fused (2 runs) | straight / wavy / curly | 0 / 0 / 0 of 12 | 9.4 / 4.2 / 9.0 | 1.3e-4 / 8.2e-3 / 3.3e-2 | 0.25 / 0.01 / 0.05 | 76-165 / 35-86 / 46-97 | 3.04 / 1.36 / 1.45 |
| `cosserat` 16 x 8 (1 run + 1 cut short) | straight / wavy / curly | 0 / 0 / 0 | 28.9 / 7.6 / 4.6 | 1.3e-4 / 1.6e-2 / 1.2e-2 | 0.25 / 0.01 / 0.04 | 71-143 / 45-85 / 45-98 | 3.23 / 1.97 / 1.33 |
| `cosserat` 8 x 4 (1 run) | straight / wavy / curly | 0 / 0 / **6 of 6** | 4.2 / 5.9 / 40 | 3.6e-4 / 1.6e-2 / 9.3e-2 | 0.24 / 0.03 / 2.2 | 63-138 / 50-83 / 49-91 | 2.39 / 1.16 / never (curly) |

`hair_stress.cs` passes all 3 runs under `cosserat` 16 x 4. The 8 x 4 run fails: no curly case settles within 20 s,
because of the rest jitter the CPU showed.

`cosserat` holds the style better than `rod` (0.01 to 0.25 mm) and moves curly hair more (46-92% of `current` against
26-71%). It stretches more, though: its p95 strain is 10 to 1000 times `rod`'s, and its peaks are larger.

`Hair::Simulate`, statistical profiler, display awake, `allowTearing`, every guide simulated. Times in ms, rest / shake /
gusts:

| variant | straight (38,448 points) | wavy (135,168) | curly (266,240) |
|---|---|---|---|
| `rod` (S2's session; S1's figures to within run-to-run) | 0.91 / 2.40 / 1.33 | 2.78 / 6.26 / 4.05 | 6.45 / 9.93 / 9.27 |
| `cosserat` 16 x 4 | 2.02 / 1.61 / 2.06 | 6.48 / 5.15 / 6.43 | 32.7 / 25.4 / 32.7 |
| `cosserat` 16 x 4 fused | 2.37 / 1.95 / 2.39 | 7.61 / 6.40 / 7.59 | 24.7 / 20.6 / 24.7 |
| `cosserat` 8 x 4 | 1.06 / 1.02 / 1.08 | 3.37 / 2.87 / 3.36 | 16.5 / 16.1 / 16.5 (jittering: adaptive substeps) |

- Cost goes with substeps x sweeps. A sweep costs about what one of `rod`'s passes over the strand costs: each is a
  serial loop, and the passes are latency-bound with one thread per guide.
- Curly costs about 2.3 times more per point than straight. Its guide state (47 MB) no longer fits in L2.
- Carrying neighbours in registers (sliding windows, as the rod's passes do) changed nothing.
- **At the setting that is stable on every groom (16 x 4), `cosserat` costs 1.5 to 2.5 times `rod` on straight and wavy
  hair and 3 to 5 times on curly.** At `rod`'s cost (8 x 4) curly hair does not come to rest.

### Settle by the fastest point (scenario fix)

`hair_stress.cs` now takes its rest window after a second settle: no point faster than 50 mm/s for 120 steps (`Metrics`).
B1's window is kept as `after_mean_settle`. Under `rod` the two give the same lingering count (0 of 54, both windows).
The rest-window speeds are lower in the new window (fastest point 0.2 to 3.5 mm/s, against 1 to 32 mm/s after the mean
settle). The `shoulder` groom was not rerun.

### Scenarios and checks

- `HairCoreTests` passes, with the new checks: `HairCosseratTests.cpp` (`HAIR_COS_ONLY=1`), the cosserat rows of the
  physics suite, and the contact tests rerun under `cosserat`.
- The regression with `rod` the default passes every hair scenario (`hair_single` 23, both `hair_lod_sweep` 462,
  `hair_sim` 67, `hair_sim_lod` 101, `hair_crowd` 500 and 495, `hair_stress` 41), with the new settle.
- `hair_stress.cs` passes 3 runs under `cosserat` 16 x 4.
- Invariant counters are 0 in every run.
- Not done: the debug-layer drive (one new entry point, no new binding).

## Body contact (S3)

Measured 2026-11-28 (step S3 of the simulation rework, on the `rod` solver). A body that hair can lie on (the shoulder
groom groomed over the body, and a body that the head turns on), collider travel in the substep count and a count of
the points a collider passes through, static friction inside the rod's solve as an option, and tests of hair lying on a
shoulder on the CPU and the GPU. [The rod solver](#the-rod-solver) describes the result; this section has the choices
and the measurements. Raw results and the tools are in the S3 scratch folder (`hairS3`, durable copy `hair_tools\hairS3`).

### What changed and why this form

- **A body of its own.** `hair.colliders {body_entity}` names a scene entity; a collider marked `body` is given in that
  entity's mesh space and follows its transform (`HairColliderGPU::frame`, `HairInstanceGPU::bodyObjectIndex`), with its
  previous pose as the frame before bound it under `follow_publication` (the second half of `Hair.SimPrevious`, tracked by
  `TrackPublication` beside the instance's own row). Friction takes the material point under a point from its collider's
  own transform (a `HairColliderFrame` pair). This is the smallest change that lets a head turn on a body: an instance's
  colliders follow at most two transforms. Colliders on a skeleton's bones are S8's.
- **`hair_stress.cs`'s body is an entity,** `stress-body` (the demo's sphere, 12 cm, inside the torso), that goes where
  the head goes and does not turn with it: in the six default cases it stays where it is except in `drop`, where it falls
  with the head (before, the shoulders and torso turned and fell with the head). New cases, run only when named: `walk`
  (in place, as a steady speed changes nothing: a 2 Hz surge of 0.15 m/s, a 2 cm bob at 2 Hz, a 2 cm sway at 1 Hz),
  `look` (the head turns 60 degrees on the body in 1 s and back), `sharp_left` / `sharp_right` (head and body turn 90
  degrees in 0.15 s), `body_turn` (180 degrees in 0.4 s) and `shrug` (the body rises 5 cm and comes back in 0.2 s, the head
  still). The default grooms carry no body, so their runs are B1's.
- **The shoulder groom is groomed on the body.** `ProceduralGroomSettings::obstacles` (`hair.load` procedural
  `obstacles`): capsules a drooping strand stays outside of, as it stays outside the head. A strand pushed out of one
  lies 1 to 5% of its radius above it, and its direction loses its part into the obstacle there, so it goes on along the
  surface at its full segment length (it drapes over a shoulder instead of piling up on it). The sphere's handling is
  untouched and a groom without obstacles takes the same random draws, so every other groom is the same. `hair_stress.cs`
  gives the body grooms the neck, shoulders and torso. 752 to 775 of the shoulder groom's guide points then lie on the
  shoulders (within 1 mm of the capsule) at rest, and before any motion the drawn strands are at most 8 to 9 mm into a
  collider on 3% of strands (S0: 50 mm on 12%).
- **Collider travel in the substep count**: the furthest either end of any collider's axis goes over the frame, beside
  the root's and the fastest point's travel, each kept under `HAIR_SIM_SUBSTEP_TRAVEL` (8 mm) a substep. A capsule is the
  points within its radius of its axis, so no part of it goes further than its ends.
- **A count of pass-throughs** (`hair.sim {count_tunnels}`, metric `tunnels`, and `substeps_max`): at the rod's first
  projection of each substep, which takes the colliders from their last substep's pose to this one's, a point that began
  outside a collider (relative to it) and would be put out on the far side of its axis, along a path through its inner
  half (`HairTunnelled`; the same test in `HairRodCpu.h`). A point that slides round a surface by more than about 120
  degrees in one substep would count; nothing here does. `hair_stress.cs` turns it on for every case.
- **Static friction inside the solve, as an option** (`hair.sim {rod_stick}`, off by default; below for why it exists
  and why it is off).

### What is guaranteed against passing through

A capsule that moves less than its radius (plus the margin) relative to a point in one substep cannot put the point out
on its far side: the point's offset from the axis keeps its sign along the first normal. With the substeps above, the
colliders and the fastest point each move at most 8 mm a substep, so **a point is not passed through by a collider of
radius above 16 mm, up to 64 substeps a frame** (a collider faster than 64 x 8 mm a frame, 31 m/s at 60 Hz, gets
proportionally longer substeps: the bound then holds for radii above its travel a substep). Not guaranteed:

- **segments.** Only points are tested. A collider can pass between two neighbouring points of a strand when the segment
  is longer than about twice its radius less its travel a substep; the stress grooms' longest segments (5 cm, the
  shoulder groom's coarse guides) are shorter than any collider's diameter here (10 cm and up), but a finger-sized
  collider against long segments is not covered.
- **the fastest point's speed is the frame's start**, not where a substep finds it; a point that speeds up within a frame
  can cover more than 8 mm a substep.
- **interpolated strands** are not collided at all (S8).

The CPU test (`TestTunnelling`): a capsule of radius 5 cm sweeping 60 cm through a hanging 30 cm strand, frames of 1/60 s.

| speed | travel a frame | 1 cm segments: passed through, colliders' travel counted / not (before S3) | 3 cm segments |
|---|---|---|---|
| 1, 3, 10 m/s | 17, 50, 167 mm | 0 / 0 | 0 / 0 |
| 20 m/s | 333 mm | 0 / 4 | 0 / 0 |
| 30 m/s | 500 mm | 0 / 4 | 0 / 0 |
| 60 m/s | 1 m (64 substeps: 16 mm each) | 0 / 2 | 0 / 3 |

Before S3 the strand at rest gave four substeps for the frame the capsule arrived in (the root stood still and no point
moved yet), 83 mm a substep at 20 m/s; once hit, the points' speed raised the count (that is why it is 0 at 10 m/s). A
whole-body turn of 180 degrees in 0.4 s with hair hung over the shoulder and 40 cm hanging down the back: 0. On the GPU
every case of every groom run in this step counted 0 (`tunnels` in the results); the most substeps a guide took was 42
(the shoulder groom's `shake_hard`, from its points' speed).

### Persistent contact: the test, and what it found

The brief: does step S1's friction (positions corrected after the solve, against the collider's material point over the
substep) hold hair on a moving shoulder, or does friction need contact state that survives between substeps? Tested on
the CPU (`HairRodCpu.h`'s substep, frames of 1/60 s as the shader takes them, `Frame`) with the default material, **the
shape pull off and the plain rest state** (no sag-free shift), so that what holds hair on a shoulder is the shoulder and
its friction and not the strand's memory of its groomed shape: that is the configuration S4 aims at.

**Step S1's friction does not let a drape come to rest.** A 39-point strand (1 cm segments) from the side of the head over
the top of the shoulder and 15 cm down the front (`OverShoulder`): its fastest point is still at 0.51 m/s after 3 s at
rest and 0.50 m/s after 6, with only 2 points on the shoulder. It is not a slide: the energy each phase of the substep
changes (`DrapeProbe`, kinetic and gravitational, on the mean over 9 s) shows the solve giving back 0.091 J/kg a substep
and the friction taking 0.035 out, against 0.047 the integration's step and 0.003 the projection's: a net gain of
about 4e-4 J/kg a substep. Friction after the solve takes back the tangential part of the solve's own move at points held
on the surface, so the next solve finds the strand strained again: the splitting feeds elasticity into the motion. It
comes to rest without friction, at 16 substeps a frame (0.4 to 1.5 mm/s), with its bound the projections' reaction only
(10 to 60 mm/s left), or with the contact bilateral (3 to 5 mm/s). The lingering guides S0 and S1 found came from contact
too; this one is friction's.

**Static friction inside the solve fixes it** (`rod_stick`): a point on a collider after the substep's projection starts
the solve held where the collider's material point under it has taken it (its slide over the substep taken back, `W = 0`
in the solve), and slides (`W` the contact span's again, the held move given back, kinetic friction after the solve)
only when holding it would take more than `mu_s` times its normal reaction. That is an anchor to a collider-local point
for every substep the point stays held, which is all the persistence the test asked for: no state is kept between
substeps but where the point is. One detail mattered: a held point the solve would pull off the surface is first let
slide, its normal kept, and only a sliding point is let go of; held in every direction, the solve's reaction on it says
nothing about whether it leaves, and releasing it then made the points at the edge of the contact hop by about g h a
substep (40 mm/s). With it the same drape is at 4.9 mm/s after 3 s at rest, 0.6 to 1.7 mm/s after 4 to 9 s.

The drape tests (`TestBodyDrape`, all with static friction in the solve), each from 3 s at rest, then the motion and 2 s
held; a run "stays" when three quarters of the points that lay on the shoulder (within 3 mm of it) still do within 1 cm
of where they lay, and "dislodges" when under half do, they moved 2 cm on the mean, or the tip went over to the other side:

| motion | hung over the shoulder, front (back mirrored) | lying along the top of the shoulder, 6 degrees across it |
|---|---|---|
| 3 s more at rest | stays (drift 0.1 mm) | stays (0.4 mm); without friction it slides 48 mm off at rest |
| walking 5 s (in place) | stays (0.7 mm; behind 3.0 mm) | dislodged across the slope toward the front (27 mm), stays toward the back (1.5 mm) |
| the head turns 60 degrees and back | stays (3.4 mm; 4.7 mm) | dislodged (42 to 52 mm): its root drags it |
| sharp turns of 15, 30, 60 degrees either way, shrugs of 2, 5, 10 cm | stays (0.5 to 6 mm) | dislodged, but by 30 and 60 degrees one way |
| sharp turn 90 degrees | **dislodged one way (+90 for the front drape, -90 for the back), stays the other** | dislodged either way (it goes the same way, 2 to 3 cm, whichever way the turn went) |
| head toss, 8 cm back or forward and up 3 cm in 0.12 s | dislodged by the toss back (front drape; the back drape by the toss forward) | dislodged |

So hair hung over a shoulder stays through walking, looking round and anything short of a sharp quarter turn, and the
quarter turn (or a toss) that takes the front drape off is the reverse of the one that takes the back drape off; hair
lying loosely along the top of a shoulder is held there by friction at rest and comes off at the least push, as it would.
The friction never added energy against the surface: over 156,000 applications in these runs the largest growth of a
point's slide relative to the collider's material point was 0 and no friction move had a part along the slide
(`FrictionAudit`); the moving-capsule test (constant velocity) still passes. The slope test's slip onset is 21.8 degrees
(`atan(mu_s)` = 21.80).

**Why it is off by default.** With the default shape pull (0.005) the held points fight the pull, which moves them
toward the groomed shape before the projection and which holding takes back: on the GPU, `hair_stress.cs`'s shoulder
groom with the body, every case and the body cases once each (`drape\stress_default_cmp_*`), left a guide above 50 mm/s
after settling in **8 of 12 cases with static friction in the solve (up to 1.5 m/s) and 2 of 12 without** (0.20 and 0.06
m/s). Four of the eight traced and replayed on the CPU (`HAIR_ROD_REPLAY`, now with the body and the obstacle groom)
follow the GPU to 3e-6 to 6e-6 m over 64 substeps; three keep moving at 22 to 79 mm/s with static friction in the solve
and come to rest (under 1 mm/s) with step S1's friction, with the pull off, or without friction (the fourth settles
under both). So the two frictions fail in opposite configurations: step S1's
with the pull off on hair hung over a body, static friction in the solve with the pull on. The default stays step S1's
while the pull is on; S4, which takes the pull off, should turn `rod_stick` on and find the stick-and-pull interaction
moot, or settle it (proposal below).

### Two contacts at once

A strand lying along the crease where the neck meets the shoulders (two capsules of radius 5 cm on perpendicular axes:
every point has both normals, 90 degrees apart, in its span), 2 s under gravity, with and without static friction in the
solve (`TestCrease`): finite, no point deeper than 4e-9 m into either collider, all 9 free points on both surfaces at the
end, fastest point 0.11 and 0.52 mm/s.

### On the GPU: the stress suite, lingering and the body grooms

`hair_stress.cs` with the default solver (`rod`, step S1's friction, the pull at 0.005), `count_tunnels` on
(`results\stress_default_s3_r*`, `s3_summary.py` against step S2's three `rod` runs):

- **The suite passes 3 runs**: every case settles, no NaN, invariant counters 0 (`stale_guides`, `starved_rows`,
  `stale_guides_drawn`, `unseen_strands_drawn`, `capped_frames`), **0 of 54 case runs lingering**, and **0 points passed
  through** in every case. The wind cases are S2's to the digit (they are deterministic: the solve is the same arithmetic
  for a guide off the colliders), style loss is unchanged (0.63 / 0.10 / 0.10 to 0.18 mm), and the peaks (strain max,
  deviation peak) are within S2's run-to-run spread. The most substeps a guide took: 16 to 34 for the shakes, turns and
  drop, 4 to 10 in wind.
- **Lingering, 14 runs of straight `shake_hard`: 1 of 14** (`linger_s3l\`; rest speed 0.58 m/s, the other 13 at 0.5 to
  0.9 mm/s), and 0 in 28 more (`linger_s3m\`): **1 of 42**. The lingering run's traced guide (9 points, thrown over the
  crown, style change 213 mm) touches no collider. Replayed on the CPU it keeps moving at 0.58 m/s with
  step S1's friction, with static friction in the solve, with bilateral contact or no friction at all; it comes to rest
  with the twist 100 times weaker (6 mm/s), with the pull at 0.0025 (0.6 mm/s) or with no pull (3 mm/s). It is the
  rod's free strand under the pull and its twist coupling, the second source S0 found and S1 did not see in its 14 runs;
  nothing in this step changes a strand off the colliders. So the exit check's 0 of 14 is not met by the first 14; the
  rate is about 1 in 40, where S0 measured 3 of 14 (with the contact lock) and S1 0 of 14.
- **The regression** (`regress_s3.out`) passes every hair scenario: `hair_single` 23 checks, both `hair_lod_sweep` runs
  462, `hair_sim` 67, `hair_sim_lod` 101, `hair_crowd` 500 and 495, `hair_stress` 41.

The plausible grooms with the body (`combed` with `HAIR_STRESS_BODY=1`, and `shoulder`), every case and the body cases,
the drape checks on (`HAIR_STRESS_DRAPE=1`), two runs (`grooms\stress_default_g3_r*`):

| | `combed` with the body | `shoulder` |
|---|---|---|
| lingering (above 50 mm/s in the rest window) | 1 of 24 (`shrug`, 58 mm/s) | 7 of 24: `look` 2 of 2 (1.2 m/s), `shake_hard` 2 of 2 (to 1.9 m/s), `turn` 1 of 2 (1.5 m/s), `sharp_left` and `sharp_right` 1 of 2 each (61 to 65 mm/s) |
| guide points on the shoulders kept within 1 cm (body cases) | `walk` 97%, `shrug` 98%, `look` 51%, sharp turns 65 and 80%, `body_turn` 93% | `walk` 98%, `shrug` 100%, `look` 63%, sharp turns 67 and 68%, `body_turn` 77% |
| style loss, strain max | 0.19 to 0.31 mm, up to 2.5% | 2.3 to 5.8 mm, up to 3.1% |
| points passed through, most substeps | 0; 25 (`shake_hard`) | 0; 42 (`shake_hard`) |
| drawn strands into a collider, at rest before the cases / after them | 0.6 mm on 0.1% / up to 26 mm on 1% | 8 to 9 mm on 3% (S0: 50 mm on 12%) / up to 50 mm on up to 15% |

- **The drape checks pass** in both runs: hair on the shoulders stays where it lay through `walk` and `shrug` (97 to 100%
  of the points kept), and a sharp turn takes a third of it off (65 to 80% kept). Looking round drags the hair on the
  shoulders with its roots (51 to 63% kept), as it should; that case is reported, not checked.
- **The shoulder groom still lingers**, under either friction: step S2's head-attached body made it 10 of 12 (a scenario
  artifact then: the groom went through the shoulders); laid over the body it is 2 to 7 of 24 a run set with step S1's
  friction (the comparison above: 2 of 12; here 7 of 24), 8 of 12 with static friction in the solve (and in its one run
  here `combed` rests at 36 to 49 mm/s after every case and `shoulder` lingers in 5 of 7 cases). A traced one (`shoulder`
  `shake_hard`, 1.2 m/s on the GPU: a 9-point guide with one point on a collider, `drape\stress_default_trace_s1_*`)
  replays on the CPU to 5e-6 m over 64 substeps and keeps moving at 0.24 m/s with step S1's friction; it comes to rest without
  friction (0.4 mm/s) or without the pull (0.9 mm/s), and not with the twist weaker: friction and the pull again, here
  step S1's friction. With the pull off (S4's aim) both kinds of traced guide settle.

The GPU physics suite (`hair_physics.cs`, `phys\phys_s3.json`) passes its 24 checks with S1's numbers: static deflection
0.938 / 0.989 / 1.015 / 1.023 of theory at 8 / 16 / 32 / 64 segments, f1 1.008 to 0.999, zeta 0.031, objectivity 1.6 to
6 um.

### Cost

`stress_cost.py` (statistical profiler, display awake, `allowTearing`, every guide simulated, no colliders but the head
and neck), `Hair::Simulate` in ms, against step S2's `rod` run (`results\cost_default_s3.json`, `cost_default_s3stick.json`,
S2's `cost_rod_rod_s2.json`):

| groom (guide points) | rest (S2 / S3 / S3 with `rod_stick`) | shake (same) | gusts (same) |
|---|---|---|---|
| straight (38,448) | 0.905 / 0.958 / 0.982 | 2.40 / 2.35 / 2.55 (+-0.3 to 0.5) | 1.33 / 1.42 / 1.77 |
| wavy (135,168) | 2.78 / 2.89 / 3.11 | 6.26 / 6.41 / 6.94 (+-1.1) | 4.05 / 4.29 / 4.83 |
| curly (266,240) | 6.45 / 6.98 / 8.84 | 9.93 / 9.37 / 11.02 (+-1.5 to 1.8) | 9.27 / 9.83 / 12.30 |

- **The default path costs 4 to 8% more at rest and 5 to 7% more in gusts** (the shake is within its spread): the
  colliders' travel, the second collider transform the friction picks from (two `HairColliderFrame`s in registers), and
  the hold factor the banded solve multiplies every block by. None of it is a measurement's: `count_tunnels` is off.
  `Hair::Evaluate` is 0.11 ms slower for curly hair (0.80 to 0.91; the second transform in the strand clearance metric's
  colliders), `Hair::GuideLevels` unchanged.
- **Static friction in the solve costs 2 to 27% more on top** (curly rest 6.98 to 8.84 ms): a point on the scalp is held,
  and a held point that the solve would move along or off the surface takes a solve again.
- Memory: `Hair.SimScratch` 160 to 192 MB (the held move, a sixth `float4` a guide row, allocated whatever the solver),
  `Hair.SimPrevious` 64 to 128 KB, `Hair.SimMetrics` 320 to 336 KB, `HairInstanceGPU` 144 to 160 bytes.

### Scenarios and checks

- `HairCoreTests` passes, with the new tests in `HairRodContactTests.cpp` (`HAIR_ROD_BODY_ONLY=1`): the drapes (hung over
  the shoulder front and back, lying along its top), step S1's friction alone on the hung drape (reported), the friction
  audit, the tunnelling sweep and the whole-body turn, and the crease with and without static friction in the solve.
  The CPU reference's default friction is the runtime's (`RodSettings::stickInSolve` false); the drape tests turn it on,
  with the pull off and the plain rest state. `HAIR_ROD_DRAPE_PROBE=1` runs the drape diagnostic alone, and the trace
  replay (`HAIR_ROD_REPLAY`) now builds the body grooms over the body, keeps the body still while the head turns, and has
  a variant for step S1's friction.
- The regression with `rod` as the default passes every hair scenario; `hair_stress.cs` passes 3 runs; invariant counters
  are 0; tunnelling counted 0 everywhere on the GPU.
- `hair_stress.cs` (`HAIR_STRESS_DRAPE=1`): the drape over the shoulders stays (three quarters of the guide points on the
  shoulders kept within 1 cm) through `walk` and `shrug`, and a sharp turn takes some off. Both runs of both body
  grooms pass them, and so did the runs with static friction in the solve.
- Not done: the debug-layer drive (no pass or binding added; the simulate pass reads one more per-object row and a second
  half of `Hair.SimPrevious`); cutting step S1's motion cost (re-solves, twist steps), which the step allowed and did not
  need.

### Proposals

- **Static friction with the pull.** Holding a point undoes the shape pull's move along the surface every substep (the
  pull is applied as a position correction before the projection). With the pull off (S4) `rod_stick` is the friction to
  use; if a pull stays, apply it inside the solve (a row toward the rigid pose) or leave its move out of what holding
  takes back, and measure again.
- **Segment contact** for colliders thinner than twice a segment (fingers, a collar edge), when there are any: a closest
  point between the segment and the capsule's axis, not only the points.
- **The free-strand lingering** under the pull: the traced guide above (`linger_s3l\stress_default_s3l_r13_trace_*.bin`)
  reproduces on the CPU and is the case to keep for S4, which takes the pull away.

## Pull-off dynamics and support options (S4a)

Measured 2026-11-29 (step S4a of the simulation rework, on the `rod` solver): the rod run with the anchored shape pull off
(`rod_shape_compliance` 0, which skips the pull's loop entirely; it is not a stiff pull) and static friction in the solve
(`rod_stick`), on the stress suite and on three grooms that lie on the head and body, what keeps such hair moving, and
what each way of holding hair up buys and costs. Nothing default changed. Raw results and the tools are in the S4a
scratch folder (`hairS4a`, durable copy `hair_tools\hairS4a`).

### What changed and why this form

- **Acceptance grooms.** `hair_stress.cs` gains Cem Yuksel's `wStraight` and `wCurly` (`wstraight`, `wcurly`, run only
  when named, from `HAIR_STRESS_HAIR_DIR`; the models are not in the repository). `fit_head.py` (step tools) fits a sphere
  to each model's roots by least squares and gives the unit scale and offset that put its centre on the head's at a 9 cm
  scalp; the head collider is the 10th percentile of the roots' distances less 2 mm (7.9 / 7.8 cm: 0.3 / 0.14% of the
  non-root points start inside it), the neck 4.5 cm (the hair at the nape hangs 5.1 cm from the head's axis), the face is
  the file's +x (the lowest roots, the nape, are at -x), so the head entity is yawed 90 degrees, and the shoulders and torso
  sit 5 cm lower than the procedural body's, under the hair's lowest point (24 / 25 cm under the head's centre). The
  radial stress grooms stay as B1's suite; the acceptance grooms for "pull off" are `combed` and `shoulder` (both with the
  body) and `wstraight` with the body; `wcurly` is fitted and selectable but was not run in this step.
- **Perturbation cases** (`puff`: 3 m/s for 0.1 s; `nudge`: a 6 degree yaw and back in 0.2 s, which twists every root;
  `bob`: 1 cm up and back in 0.15 s), and per case **release drift**: the median, 95th percentile and largest distance of
  the guide points from the groomed shape in the settled state after a reset (`release_drift`, and `drift_after`).
- **Support options as inputs**: `HAIR_STRESS_PHYSICAL` (a `hair.load physical` object, for the bonding exponent `b`),
  `HAIR_STRESS_STIFFEN` (local stiffening, below) and `HAIR_STRESS_EXIT` (the exit angle of the procedural grooms that lie
  on the head).
- **Local stiffening** (`hair.load {rod_stiffen, rod_stiffen_scale}`, `RodStiffening` in `HairRod.h`,
  `ApplyRodStiffening` in `GroomBuilder.h`): a factor per guide row on its bend and twist stiffness, kept in
  `HairGuideRodRest::stiffness` (the old `pad0`; 0, as the builder writes it, is 1, so `.groom` files need no new schema).
  The criterion is a column's: where the strand beyond a joint has its weight `W` centred a height `h` above the joint,
  that part leans on the joint like an upright column, which buckles under its own weight at `EI = 0.51 W h^2` (`q L^3 /
  7.84` with `h = L / 2`) and under a tip load at `0.41 W h^2`; the factor is `max(1, safety * 0.5 W h^2 / EI)` with the
  guide's `W` and `EI`, each segment's mass at its middle. Applied at load to the asset's material, in metres through
  `rod_stiffen_scale` (the entity's scale is not known at load). It is S4a's simple stand-in for S4b's stability check.
- **A twist bonding exponent** (`GroomPhysicalMaterial::twistBondingExponent`, `hair.load physical`
  `twist_bonding_exponent`; the old `pad0`; 0, the default, means `b`): a guide's twist stiffness goes with `N^b_t` times
  a fibre's, so `GJ / EI = 2 G / E * N^(b_t - b)`. Physically a bundle of loose fibres twisted about its axis twists each
  fibre on its own (`b_t` = 1) even where friction between them bonds their bending; numerically it is what removed the
  pull-off oscillations (below).

### What keeps hair moving with the pull off

The pull off and `rod_stick` on, everything else the default (`base\`, one run each; lingering is the fastest point above
50 mm/s in the rest window):

| groom | lingering case runs | release drift median / p95 / max |
|---|---|---|
| straight / wavy / curly (no body) | 8 of 18 | (radial grooms fall over: style change up to 330 to 376 mm) |
| `combed` with the body | 6 of 12 | 0.1 / 2.7 / 16 mm |
| `shoulder` | 12 of 12 | 10.4 / 40.7 / 328 mm |

The traces (`HAIR_STRESS_TRACE`, `linger_analyse.py`) and their CPU replays (`HAIR_ROD_REPLAY`, now with
`HAIR_ROD_REPLAY_STICK=1` for static friction in the solve and `HAIR_ROD_REPLAY_TWIST_SCALE` for a factor on `GJ / EI`;
the CPU follows the GPU to 1e-7 to 8e-5 m over 64 substeps) show four different things:

1. **Slow falls, not lingering.** The straight `wind_gust` and curly cases' traced guides touch nothing and lose their
   energy over the trace (kinetic 1.4 to 1e-7 J/kg): radial strands that fell over still swinging down when the window
   opened.
2. **A two-substep oscillation through contact and twist.** `combed` `turn` and `body_turn`: the first free point of a
   guide (point 2, on the scalp) alternates between two positions 1.2 mm apart every substep (a 120 Hz peak, kinetic
   energy exactly constant, 0.29 m/s); in one substep the solve lifts it off the scalp (its contact released), in the next
   the free solve takes it back into the scalp and the projection stops it. The same pattern holds `wavy` `wind_gust`
   (1 m/s) and the `shoulder` guides (0.06 to 0.56 m/s). On the CPU it comes to rest with bilateral contact, or with the
   twist stiffness lower (`GJ / EI` x 0.3: 0.9 mm/s; x 0.1: 0.7), and does not with: friction off, step S1's friction,
   eight twist steps to 1e-6 rad, frames not carried, a release tolerance up to 50 um, or a contact let go of being taken
   back when the next solve would move the point into the surface (tried and removed). The twist is quasistatic and
   solved after the positions; at `GJ / EI` 0.7 the twist coupling of the first joints is stiff enough against their bend
   that the split between the two solves, with the contact switching, has a two-substep cycle. With `GJ / EI` x 0.107
   (a twist bonding exponent of 1) every traced `combed` and `shoulder` guide but one kind settles to 0.1 to 4 mm/s.
3. **Hops at g h** (`combed`'s 40 to 58 mm/s, 41 mm/s being gravity's speed over a 1/240 s substep): a point held by
   static friction is moved off its surface by the stretch passes after the solve, is free (out of the contact band) in
   the next substep, falls back and is held again. Giving held points no inverse mass in the stretch passes removes it on
   the CPU (`HAIR_ROD_REPLAY_HOLD=1`: 38.6 to 0.0 mm/s on three traces), but on the GPU it made the `shoulder` groom
   explode (11 m/s) and `combed` linger in 3 of 14 cases, and it broke two CPU drape checks (the front drape dislodged
   by walking; the quarter turns no longer asymmetric): a segment between two held points can then not be brought back
   to its length, and the banded solve's stretch row between them has no movable point. Reverted; it stays a replay
   variant. Under 50 mm/s these hops do not count as lingering, and the stick-off runs have none.
4. **A two-substep cycle at the neck under `wstraight`** (67.7 mm/s in every case, the stick on or off, `b_t` 1 or not; a
   guide point at the nape on the 4.5 cm neck in contact every other substep): gone at 8 substeps a step (`wstraight`
   lingers in 1 of 11 cases there, the others at 9 to 16 mm/s). With the default pull it does not occur (0 of 11). The
   same kind of steady jitter appears in every case and before any motion when the guides are stiffer (73 mm/s at `b`
   1.75, 140 to 330 mm/s at 2, 4 substeps): it is a time-step artefact that grows with stiffness. Not replayed (the CPU
   replay builds only the procedural grooms).

The free-strand mode S3 traced under the pull (`linger_s3l` r13: 0.58 m/s on the CPU) comes to rest with the pull off
(2.9 mm/s); with no pull there is nothing left of it.

### Support options compared

The acceptance grooms (`combed` and `shoulder` with the body, `wstraight` with the body), the pull off unless said, one
run each, 11 cases (the six of B1, `walk`, `sharp_right`, `puff`, `nudge`, `bob`; the first three rows have 14, with
`look`, `sharp_left` and `shrug`). Lingering: case runs whose fastest point is above 50 mm/s in the rest window. Release
drift: the guide points' distance from the groomed shape once settled after a reset. Perturbations: the largest style
change any guide point took from `puff`, `nudge` and `bob`, and how many of them left it lingering. Motion: deviation peak
over `current`'s on the six B1 cases, mean (range). `options_table.md` in the step's tools has every row; `stick` is
`rod_stick`, `b_t` the twist bonding exponent.

| configuration | `combed`: lingering, drift med / p95 / max mm, perturbation | `shoulder` | `wstraight` | motion % of `current` | GJ / EI |
|---|---|---|---|---|---|
| the default (pull 0.005, no stick) | 1 of 11; 0.0 / 1.2 / 9.8; 27 mm, 0 | 2 of 11; 1.9 / 6.6 / 17; 39 mm, 0 | 0 of 11; 0.0 / 3.2 / 8.0; 0.4 mm, 0 | 83 to 96 | 0.70 |
| `current` | 0 of 11; 2.3 / 7.5 / 37 | 0 of 11; 3.4 / 13 / 43 | 0 of 11; 3.3 / 12 / 25 | 100 | |
| (b) contact and friction only at the S1 default material (stick) | 5 of 14; 0.1 / 2.7 / 16; 42 mm, 1 | 14 of 14; 10 / 41 / 328 | 12 of 14; 0.0 / 22 / 58 | 134 to 226 | 0.70 |
| (b) + `b_t` 1 (stick) | 1 of 14; 0.1 / 2.6 / 16; 42 mm, 0 | 3 of 14; 11 / 42 / 313 | 11 of 14 (68 mm/s jitter); 0.0 / 23 / 60 | 136 to 228 | 0.075 |
| (b) + `b_t` 1, no stick | 1 of 11 | 6 of 11 | 10 of 11 (jitter) | 145 to 199 | 0.075 |
| (b) + `b_t` 1 (stick), 8 substeps | 2 of 11; 0.1 / 2.5 / 22; 40 mm, 0 | 4 of 11; 11 / 42 / 313 | **1 of 11**; 0.0 / 23 / 59; 2.7 mm, 0 | 146 to 231 | 0.075 |
| (a) `b` 1 (loose real fibres, 40 um; `b_t` 1) | 11 of 11; 12 / 50 / 235 | 3 of 11; 32 / 93 / 325 | 1 of 11; 4.0 / 57 / 140 | 177 to 219 | 0.70 |
| (a) `b` 1.75 (225 um equivalent) | 11 of 11 (73 mm/s jitter); 0.0 / 2.0 / 10 | 4 of 11; 0.4 / 6.8 / 178 | 11 of 11 (123 mm/s jitter); 0.0 / 6.1 / 26 | 104 to 173 | 0.022 |
| (a) `b` 2 (bonded, 400 um) | 11 of 11 (330 mm/s jitter); 0.0 / 2.1 / 12 | 11 of 11; 0.0 / 2.0 / 38 | 11 of 11 (140 mm/s); 0.0 / 6.9 / 86 | 83 to 158 | 0.007 |
| (c) local stiffening, safety 1 at the default `b` | no row needs it: the same as (b) + `b_t` 1 (1 of 11; 4 of 11; 8 of 11) | | | | 0.075 |
| (d) exit 5 degrees (procedural grooms) | 5 of 11; 0.1 / 2.5 / 14 | 2 of 11; 7.2 / 27 / 295 | (a file: unchanged) | 147 to 210 | 0.075 |

| (c) local stiffening at `b` 1, safety 1 / 4 | 11 of 11 either way (1 row of 29,768 stiffened at 4) | 4 / 3 of 11 (1 / 2 rows of 34,400, at most x1.3 / x5.3) | 1 of 11 (no row) | 171 to 224 | 0.70 |

What each buys and costs:

- **(b) Contact and friction alone** hold hair that lies on the scalp: `combed` releases with a median drift of 0.1 mm
  (p95 2.6 mm), as with the pull, and `wstraight` 0.0 mm median (p95 23 mm: the guides that hang free over the ears and
  nape swing down a little). They do not hold what lies on nothing: the `shoulder` groom's guides that leave the scalp at
  20 degrees and reach the shoulders release by 11 mm median, 42 mm p95 and 31 cm at most (a guide that falls off its
  shoulder). The cost: the oscillations above, which `b_t` 1 and 8 substeps take most of; motion is 1.4 to 2.3 times
  `current`'s (the pull is what made the rod "low motion" in B3/B4).
- **(a) Bonding (`b`)** buys release drift: at `b` 1.75 `shoulder` drifts 0.4 / 6.8 mm and at 2 by 0.0 / 2.0 mm, the
  pull's range. It costs motion (83 to 158% of `current` at 2 against 146 to 231% at the default) and, at 4 substeps, a
  steady jitter that grows with the stiffness (73 mm/s at 1.75, 140 to 330 mm/s at 2, in every case and before any
  motion): a stiffer guide's bending modes outrun 1/240 s substeps against the contacts. `b` 1 (each fibre bending on its
  own, the physical value for 100 unbonded fibres) cannot hold `combed` (12 mm median drift, 23 cm at most). In fibre
  terms (a single fibre of the same density and modulus with the guide's compliance): `b` 1 is 40 um, 1.25 is 71 um,
  1.4839 (the default) 122 um, 1.75 225 um, 2 400 um; the self-supporting upright length `(7.84 EI / q)^(1/3)` is 9.5,
  14, 20, 30 and 44 cm.
- **(c) Local stiffening** by the column criterion finds nothing to stiffen at the default material on these grooms (0 of
  29,768 rows of `combed` at safety 1): with 100 fibres bonded at 1.48 every rising section is already shorter than its
  20 cm self-supporting length. On the real fibre (`b` 1) it stiffens one or two rows of a groom at safety 4: these grooms droop from the root, so the
  strand beyond a joint hangs (its weight's centre below the joint) almost everywhere, and what they do at `b` 1 (slide
  and sag over the scalp's curve: 12 mm median release drift on `combed`) is not a column buckling. A criterion for that
  has to come from the strand's stiffness against its supports (S4b's stability check), not from its height.
- **(d) A lower exit angle** (5 degrees for `combed` and `shoulder`) lays more of the hair on the scalp: `shoulder`'s
  release drift falls from 11 / 42 to 7.2 / 27 mm, lingering from 4 to 2 of 11; `combed` gets worse (5 of 11, against
  1): it is already lying, and more contact means more of the contact oscillation.
- **(e) Combinations.** Measured: `b_t` 1 with stick and 8 substeps (the best overall), and `b_t` 1 with each of the
  others above. Not measured as combinations: `b` 1.75 or 2 at 8 or more substeps (the jitter is a time-step artefact
  and would need checking at the substeps that remove it) and exit 5 with `b` 1.75.

### The exit check

**No pull-off configuration passes.** The best, the pull off with `rod_stick`, `b_t` 1 and 8 substeps, lingers in 2 of 11
`combed` cases (`drop`, `turn`: 0.13 m/s), 4 of 11 `shoulder` cases (`turn` 0.83 m/s, `shake_mid`, `shake_hard`, `bob`:
0.06 to 0.13 m/s) and 1 of 11 `wstraight` (`wind_gust`, 0.62 m/s), where the default lingers in 1, 2 and 0. Its release
drift meets the plan's 1 to 2 mm median on `combed` and `wstraight` (0.1 and 0.0 mm) and not on `shoulder` (11 mm), and its
motion is well above `current`'s. The causes found are the two-substep contact and twist cycle (most of it removed by
`b_t` 1, the rest by more substeps, at twice the cost), the hops of held points (under the threshold), and for `shoulder`
a groom whose groomed shape is not supported by what it lies on (a guide falls 31 cm at release). The defaults are
unchanged.

### The stress suite, regression and cost

- **The radial stress grooms with the pull off** (`rod_stick`, `b_t` 1, 4 substeps, one run, `suite\`): 11 of 18 case runs
  linger (every curly case at 0.29 to 1.3 m/s; straight and wavy winds and drop). With nothing to hold them the radial
  strands fall over the head and keep falling and sliding; they are not acceptance grooms for "pull off", as the plan says.
- **The regression with the defaults** passes every hair scenario (`hair_single` 23 checks, both `hair_lod_sweep` runs
  462, `hair_sim` 67, `hair_sim_lod` 101, `hair_crowd` 500 and 495, `hair_stress` 41). Nothing default changed: a
  `HairGuideRodRest::stiffness` of 0 is 1 and a twist bonding exponent of 0 is `b`.
- **Cost** (`stress_cost.py`, profiler, display awake, every guide simulated), `Hair::Simulate` ms, the default against
  the pull off with `rod_stick` and `b_t` 1 at 4 substeps: straight 1.01 / 1.01 at rest, 2.25 / 2.40 shaking (+-0.3),
  1.45 / 1.99 in gusts; wavy 2.94 / 4.04, 6.46 / 6.09 (+-0.8), 4.38 / 5.04; curly 7.24 / 11.12, 10.4 / 10.7 (+-1.7),
  10.3 / 12.4. The pull's loop is gone; what costs is static friction in the solve on hair that has fallen onto the head
  (held points that slide take solves again). 8 substeps double the substep work. The default's curly rest is S3's within
  4% (6.98).

### Scenarios and checks

- `HairCoreTests` passes, with `TestStiffening` in `HairRodTests.cpp` (a hanging strand needs no stiffening; an upright
  25 cm single fibre needs `q L^3 / 8 EI` = 15.74 at its foot, matched exactly; the safety factor scales it; `b_t` changes
  `GJ / EI` by `N^(b_t - b)`; 0 is kept as "same as `b`"). The CPU drape checks of step S3 pass as they did (they are
  sensitive to rounding: rewriting the stretch solve's update as `x + (a - b)` instead of `x + a - b` flipped a quarter-turn
  outcome, so its weighted variant keeps the old arithmetic where the weight is 1).
- The regression with the defaults passes every hair scenario (above).
- `hair_stress.cs` passes its checks in every run of this step (every case settles, no NaN, invariant counters 0).
- Runs in this step overlapped for a while (three demo instances at once ran out of VRAM; the orchestrator stopped them):
  every result from overlapping runs was discarded and rerun one demo at a time (`run.ps1` now waits for a lock and for
  no demo process before it launches one).
- Not done: the debug-layer drive (no pass or binding changed; one shader function reads a field that was padding).

### For S4b

- **The inverse has two jobs this step separates.** Release drift is the static problem: `shoulder` needs a rest state
  its supports can hold (a guide falls 31 cm at release, p95 42 mm), and bonding `b` 1.75 to 2 or a lower exit angle
  buys most of it. Lingering is the dynamic one, and it is mostly not about support: it is the two-substep contact/twist
  cycle, which grows with stiffness at a fixed substep. A stiffer rest state (bonding, or local stiffening that actually
  binds, e.g. at `b` 1) needs the substeps to go with it; S4b's stability check should be of the discrete substep (the
  linearized step map), not only of the continuous Hessian.
- **Twist.** `b_t` 1 (`GJ / EI` 0.075 at the defaults) is what made pull-off drapes settle; keep the twist bonding
  exponent as a material parameter of the inverse and of S6's variation.
- **The column criterion is too weak to bind** at the default bonding: if S4b wants local stiffening it has to come from
  the inverse's stability check (Hsu's), not from this criterion.
- **What still lingers at the best configuration** (8 substeps, `rod_stick`, `b_t` 1; traced in `tr8\`): every traced guide
  is a 9-point guide (a coarse cluster's vertex level 3, 3 to 5 cm segments) with its energy constant over 10 s: `combed`
  `drop` and `turn` at 0.07 to 0.19 m/s in 5 to 6.5 Hz cycles of a few millimetres at the tip, `shoulder` `turn` at 0.48 m/s,
  13 Hz, its point 2 in contact 97% of the substeps, and `wstraight` `wind_gust` a guide touching nothing that swings 14 cm
  at 1 Hz and gains energy (108.8 to 110.9 J/kg kinetic plus gravitational over the trace): the coarse guides' rows are the
  stiffest per joint and their Gauss-Newton bend rows the furthest from conservative (S0's derivative checks), so the
  sag-free rest state's prestress feeds them once they are away from the groomed shape. S4b's inverse should be checked on
  the coarse guides first, and the bend rows' missing goal-turn derivative (S0) is the candidate to make exact.
- **Traces to keep:** `combed` `turn` under the pull off at 4 substeps (`base\..._trace_combed_turn.bin`: the 0.29 m/s
  two-substep cycle at point 2, settles on the CPU with `b_t` 1), the four in `tr8\`, and the S3 free strand (settles with
  the pull off).
- **The CPU replay builds only procedural grooms**; replaying `wstraight` needs the `.hair` loader and the fit in
  `HairRodPhysicsTests.cpp`'s replay.

## Rest-state inverse and pull-off gate (S4b)

Measured 2026-11-29 (step S4b of the simulation rework, on the `rod` solver): the rod's bend forces made the exact gradient
of its bend energy (an option), a regularized rest-state inverse with the colliders' reactions as unknowns, a stability
check of the discrete substep with local stiffening, and the gate S4 measured with the shape pull off. Nothing default
changed. Raw results and the tools are in the S4b scratch folder (`hairS4b`, durable copy `hair_tools\hairS4b`).

### What changed and why this form

- **Exact bend rows** (`hair.sim {rod_exact_bend}`, `BR_HAIR_ROD_EXACT_BEND`, `HAIR_SIM_TEST_EXACT_BEND`; off by default).
  S0 found the bend rows differentiate the two values across a fixed pair of directions and leave out that the pair turns
  with the goal. Written out, the value `b . (s - o)` (s the point's segment, o the goal) has the extra term
  `(s . o^ - |o|) (-b . do^)` from the pair's turn, and the pair's turn about `o^` itself cancels between the two rows in
  the energy's gradient; since `do^ = do / |o|`, the exact gradient is the Gauss-Newton row with its goal part (at the
  grandparent, and its share at the parent) scaled by `(o^ . s) / |o|`: one multiply a row (`HairMakeBendRowExact` in
  `HairBendRowShared.h`, `HairMakeRodRowsExact`). That is the smallest change that makes every elastic force of the solve
  the gradient of one energy (the twist row and the frames' twist step were already exact); a Bergou/Korner curvature in
  material frames would have changed the energy itself, the sag-free rest state and every row. The solve's matrix stays
  `J J^T + alpha / h^2` (Gauss-Newton in the Hessian, exact in the force), so it is still a linearly implicit Euler step.
- **The CPU substep moved into the library** (`include/Hair/HairRodCpu.h`; `tests/HairRodCpu.h` forwards to it) so that
  the stability check can run it at load. `g_frictionAudit` is per thread.
- **The rest-state inverse** (`SolveRodRestInverse` in `HairRod.h`, `src/HairRodInverse.cpp`; `ApplyRodInverse` in
  `GroomBuilder.h`; `hair.load {rod_inverse}`). In the rod's native rest parameters (the `RodRest` multipliers per unit
  gravity the walk gives, of which the runtime's rest moves, rest-length changes and rest twists are compliance times; no
  `.groom` schema change). Unknowns: those multipliers and, for every guide point within `contact_distance` (3 mm) of a
  collider's surface plus the margin, a reaction: normal `n >= 0`, tangential within `mu_s n`. A strand held at its root
  is statically determinate for any loads, so the walk balances it exactly for any reactions and its multipliers are
  linear in them: Takahashi and Batty's force residual (theirs weighted by `M^-1`; here every point is a unit mass
  standing for `rho A l`, so the residual is the force per unit mass) is zero by construction, and what is minimized over
  the reactions is their regularizer: the rest change from the plain rest state, each joint's rest move over its segment
  and rest twist in radians, each rest length's change over its length. Bounds (`max_shift` 0.25 of a segment,
  `max_twist` 0.25 rad: the runtime's caps) and the friction cone are penalties, raised in three stages (1e2, 1e4, 1e8);
  Gauss-Newton with the exact Jacobians of every residual (the multipliers are linear in the reactions; the bounds' and
  the cone's violations are linearized where violated), a back-tracking line search, at most 30 steps a stage. The
  reactions are then put inside the cone, the multipliers that balance them taken from the walk, and rest moves still
  past a bound held at it as the runtime holds them: what that leaves unbalanced is the residual reported. A first
  version minimized the force residual plus a weighted regularizer over multipliers and reactions together, as the
  paper does; with the regularizer's weight small enough not to trade away balance (1e-6), the directions that move load
  between rows and contacts had curvatures 1e-13 of the balance's, and the unconstrained Gauss-Newton steps leapt far
  outside the cone (every first step rejected by the line search). Eliminating the balance removed that.
- **Stiffening to the bounds** (`rod_inverse {stiffen_to_bounds}`): where the inverse asks for a rest move or twist past
  its bound, the rest state is not an equilibrium and the guide sags as far as the cap leaves. A point's rows divide their
  compliance by its stiffness factor and the rest move is compliance times multiplier, so a factor of `asked / bound`
  (times 1.02) brings it within the bound with the same multipliers: the inverse is solved again with those factors.
- **The stability check** (`RodStabilityCheck`, `rod_inverse {stability}`): per guide on the CPU, the production substep
  (`HAIR_STRESS_SUBSTEPS`'s), the pull off, `rod_stick` and `rod_exact_bend` as the run has them, the groom's material and
  the colliders: released from the groomed shape at rest for 0.75 s, then kicked (5 cm/s at the tip across the strand,
  less toward the root) for 0.75 s. Stable when the largest point's distance from the groomed shape stays under 2 mm after
  each phase and the fastest point ends under 20 mm/s. Otherwise the rows of the joints that bent most (at least half the
  worst joint's change of bend) are doubled in stiffness (Hsu et al. 2023's local stiffening), at most 4 rounds and a
  factor of 16; the best try is kept and, if still outside the tolerances, its drift recorded (the relaxed target). It is
  the discrete step map at the production substep, contacts and friction included, not the continuous Hessian (S4a's
  finding that the jitter is a time-step artefact that grows with stiffness).
- `hair_stress.cs`: `HAIR_STRESS_INVERSE` (1 or a JSON object of `rod_inverse` fields) runs the inverse at load with the
  scenario's colliders in the groom's space at the home pose (head, neck and, with the body, the shoulders and torso taken
  from the body entity's space); `HAIR_STRESS_STABILITY` adds the check.

### Conservative elastic forces: what they change

[`HairRodRestTests.cpp`](../Plugins/Hair/tests/HairRodRestTests.cpp) (`HAIR_ROD_REST_ONLY=1`): a free guide (no drag, no
contact, no pull, the sag-free rest state on) turned 50 degrees out of its rest shape about its root and let go, 10 s at
1/240 s, 8 guides a groom; the energy (kinetic, gravitational, and each row's value squared over twice its compliance,
per unit mass of a point), its largest rise over where it started as a share of the energy the release had to give:

| guides | Gauss-Newton rows | exact rows |
|---|---|---|
| `combed`, 9 points (3 cm segments); with `b_t` 1 | 0.0000; 0.0000 | 0.0000; 0.0000 |
| `combed`, 33 points | 0.0000 | 0.0000 |
| radial (exit 90 degrees), 9 points | **3.20** (the energy rose to four times its start) | 0.0000 |
| radial, 33 points | 0.0000 | 0.0000 |

At the end every exact run has lost 99.4 to 100% of the released energy (backward Euler's damping, `omega h / 2`, S0).
S0's whole-strand gradient check now also passes with the turning pair: the exact rows are the energy's gradient to
7.1e-6 of its largest component (Gauss-Newton rows: 1.3e-4), and the Gauss-Newton rows remain the held-pair derivative to
7.1e-6. So S0's suspicion holds where it was aimed: **on coarse guides pulled far from the goal the Gauss-Newton force
field pumps energy**, and the exact rows remove that.

It is not what keeps the S4a traces moving. The four `tr8` traces (`combed` `drop` and `turn`, `shoulder` `turn`;
`wstraight` cannot be replayed) replayed on the CPU at their run's settings (pull off, `rod_stick`, `b_t` 1, 8 substeps;
`HAIR_ROD_REPLAY_EXACT`, `HAIR_ROD_REPLAY_SUBSTEPS`, `replay.ps1`), fastest point in the last second:

| trace | Gauss-Newton | exact rows | other variants (exact rows) |
|---|---|---|---|
| `combed` `turn` (9 points, point 2 on the scalp) | 0.086 m/s | 0.12 m/s | twist's push left out of the position solve (`HAIR_ROD_REPLAY_SOLVE_TWIST=0`, the frames' update kept): 1.0 mm/s |
| `shoulder` `turn` (9 points, point 3 on the head) | 0.66 m/s | 0.65 m/s | drag 0 / 10 per s: 0.63 / 0.63; 16 substeps: 0.82; twist step to 1e-7 rad: 0.65; twist's push out of the solve: 0.72; GJ / EI x0.3: 0.35; **twist x0.01: 0.2 mm/s; pull 0.0025: 3.3 mm/s** |

The `shoulder` cycle is a limit cycle (2.7 Hz, the same numbers to four digits every period) that survives drag of 10/s
and 16 substeps: something puts energy into it at a rate the drag cannot match, and it needs the twist coupling and a
point on a collider. With the bend forces now exactly conservative and the free strand bounded, the candidates left
are the twist's coupling through the contact (projection, and the frames re-solved after positions that contact moved)
and the fold guard of the twist row; this step did not find which. On the GPU the exact rows change the suite within
its run-to-run spread (below).

### The inverse and the stability check: what they find

On the CPU (`HairRodRestTests.cpp`): without colliders the inverse is the walk (prestress within 1.4e-6 of it, residual
9e-4 m/s^2, which is the float rows' own); on the combed groom on the head 26 of 224 (9-point) and 167 of 992 (33-point)
guide points may lean on the scalp, and they take 1 to 4% of the weight, the rows' bend prestress falling to 0.94 / 0.99
of the walk's; a level 25 cm single fibre asks rest moves of 4.2 segments, is held at the bound and left 27.5 m/s^2
unbalanced, and stiffened by the factors the inverse asks (up to 17, a 165 um fibre's stiffness) it balances within its
bounds (residual 0). A 15 cm strand of 100 loose fibres rising at 60 degrees drifts 270 mm released; the stability check
stiffens 12 rows up to x8 in 7 rounds and holds it to 0.27 / 1.29 mm (release / kicked).

At load on the GPU's grooms (`hair.load` replies, 4,096 guides each; the default material with `b_t` 1):

| groom | guides past a bound (walk) | weight on the colliders | prestress of the walk's | stiffened to the bounds: rows, largest factor (fibre equivalent) | inverse time |
|---|---|---|---|---|---|
| `combed` | 449 | 5.6% | 0.89 | 652 of 29,768 rows, x3.8 (240 um) | 0.02 to 0.04 s |
| `shoulder` | **3,339** (rest moves asked up to 1.95 segments) | 7.7 to 8.0% | 0.86 | 5,487 of 34,400, x13.9 (455 um) | 0.02 to 0.04 s |
| `wstraight` | 877 | 0.04% | 1.00 | 1,650 of 41,616, x9.3 (372 um) | 0.006 s |
| `wcurly` | (13 left after) | 0.8% | 1.00 | 25,231 of 258,048, x29.4 (660 um) | 0.04 s |

The fibre equivalent is a single fibre of the same density and modulus with the guide's stiffened compliance (the
default guide is 122 um: `122 um * sqrt(factor)`). The **finding that matters most**: the sag-free rest state was not an
equilibrium for most of the shoulder groom's guides (and a tenth to a fifth of the others'). The walk asked rest moves
past the runtime's cap of a quarter segment, the cap held them, and the guide sagged by what the cap left: that, not
the contacts, is the shoulder groom's 10 mm median and 31 cm worst release drift. Contact carries little because little
of these groomed shapes lies within 3 mm of a collider (the generator keeps strands 1 to 5% of a radius off the head).

The stability check (combed / shoulder / wstraight, with the inverse stiffened to the bounds, 4 rounds, factor up to 16,
8 substeps): 410 / 1,055 / 46 guides still outside the tolerances after it; it stiffened 2,465 / 11,714 / 2,281 rows of
29,768 / 34,400 / 41,616 (8 / 34 / 5%; guides 22 / 95 / 22%), most x2 to x16 (up to a 490 um fibre equivalent). CPU
release drift after it, per guide's largest point: median 0.22 / 0.48 / 0.01 mm, p95 2.7 / 13.7 / 0.8 mm. Cost 3.8 /
7.8 / 2.9 s per groom on 24 threads (the inverse itself 0.02 s).

### The configurations on the GPU

Acceptance grooms with the body, 11 cases (the six of B1, `walk`, `sharp_right`, `puff`, `nudge`, `bob`), one run each
(`m3\`, `table_q1.md`); all with the pull off, `rod_stick` and `b_t` 1; `x` exact bend rows, `I` the inverse, `b`
stiffened to the bounds, `S` the stability check:

| configuration | `combed`: lingering; release drift med / p95 / max mm | `shoulder` | `wstraight` | motion % of `current` |
|---|---|---|---|---|
| S4a's best (8 substeps), rerun | 4 of 11; 0.1 / 2.5 / 22 | 2; 10.9 / 42 / 313 | 1; 0.0 / 23 / 59 | 134 to 207 |
| `x`, 8 substeps | 2 (plus `drop` never settled); 0.1 / 2.5 / 23 | 6; 10.5 / 40 / 313 | 2; 0.0 / 21 / 56 | 140 to 209 |
| `x`, 4 substeps | 2; 0.1 / 2.5 / 15 | 4; 10.4 / 40 / 312 | 9 (the neck jitter); 0.0 / 22 / 57 | 147 to 212 |
| `xI`, 8 | 3; 0.1 / 3.3 / 20 | 4; 10.4 / 45 / 313 | 3; 0.0 / 21 / 56 | 152 to 198 |
| **`xIb`, 8** | 2; 0.1 / 3.0 / 20 | 6; **1.4 / 20 / 112** | 2; 0.0 / **1.4** / 22 | 137 to 224 |
| `xIbS`, 8 | 8 (all three perturbations); 0.1 / 1.8 / 10 | 5; 0.4 / 14 / 90 | 2; 0.0 / 0.8 / 22 | 143 to 180 |
| `current` (S4a) | 0; 2.3 / 7.5 / 37 | 0; 3.4 / 13 / 43 | 0; 3.3 / 12 / 25 | 100 |

- **Exact rows** change the suite within its run-to-run spread (lingering 7 against 10 of 33; S4a's same configuration
  had 7): the GPU's lingering is not the bend rows' pumping.
- **The inverse alone** changes nothing measurable (contacts carry 0.04 to 8% of the weight).
- **Stiffening to the bounds** is what fixes release drift: `shoulder` 10.9 to 1.4 mm median, 42 to 20 mm p95, 313 to
  112 mm worst; `wstraight` p95 23 to 1.4 mm.
- **The stability check's stiffening** takes release drift a little further (`shoulder` 0.4 / 14 / 90) but makes `combed`
  linger after every small perturbation (stiffer coarse guides, the S4a jitter): its tolerances hold on the CPU at 2 mm
  but the GPU's rest window counts 50 mm/s. Not worth it as built.

### The gate

Three runs of the best configuration, `xIb` (the pull off, `rod_stick`, `b_t` 1, 8 substeps, exact bend rows, the inverse
stiffened to its bounds), on the acceptance grooms with the body, 12 cases (the 11 above and `shrug`) and the drape checks;
`wcurly` and the radial stress grooms once (`m3\stress_default_B8xIb_g*`, `_gc`, `_rad`):

| target | `combed` | `shoulder` | `wstraight` | verdict |
|---|---|---|---|---|
| release drift median 1 to 2 mm (p95 / max) | 0.14 mm (2.9 / 20) | 1.36 mm (20.6 / 112) | 0.01 mm (1.4 / 22) | **pass** on the median (identical in all three runs); the shoulder groom's tail is not |
| perturbations settle (`puff`, `nudge`, `bob`: lingering, style change max) | 0 of 9; 14 to 42 mm | 4 of 9 (40 to 89 mm/s); **280 mm** (a puff of 3 m/s for 0.1 s takes a guide off a shoulder) | 0 of 9; 2 mm | **fail** (`shoulder`) |
| stress cases: no lingering (fastest point over 50 mm/s in the rest window) | 8 of 36 (0.5 to 2.4 m/s after `shake_hard`, `drop`, `turn`, `sharp_right`) | 18 of 36 (0.05 to 1.6 m/s) | 7 of 36 (`shake_hard`, `wind_gust` 1.1 m/s) | **fail** (`current`: 0; the pull's default: 1 / 2 / 0 of 11 in S4a) |
| drape stays (`walk`, `shrug` keep 75% of the shoulder points) | 63 to 66% / 63 to 69% | 66 to 67% / 78% | (no hair on the shoulders) | **fail** (`walk`); S3 with the pull: 97 to 98% |
| drape dislodges (sharp turn) | 37 to 39% kept | 58 to 59% kept | | pass |
| motion at least `current`'s (deviation peak over the B1 cases) | 176% (77 to 317) | 192% (67 to 303) | 137% (78 to 196) | pass on the mean, not every case |
| `wcurly` (65-point guides, curls on a head) | | | 12 of 12 lingering, strain up to 610%, release drift p95 171 mm | **fail**: the pull-off rod does not hold a curly groom |
| radial stress grooms (expected to fall) | straight 3, wavy 1, curly 6 of 6 lingering; style change up to 345 mm; curly strain 15% | | | fall over, as expected |

Cost (`stress_cost.py`, statistical profiler, display awake, every guide simulated, radial grooms), `Hair::Simulate` ms,
the defaults against `xIb`: straight 1.04 / 2.06 at rest, 2.41 / 3.15 shaking, 1.49 / 3.96 in gusts; wavy 3.10 / 8.23,
7.23 / 7.46, 4.61 / 10.36; curly 7.72 / 21.28, 11.63 / 17.52, 10.92 / 22.94 (`results\cost_default_s4b.json`,
`cost_default_s4bG.json`). Twice the substeps and static friction on hair that has fallen onto the head: 1.3 to 2.8 times
the default. The inverse costs 0.01 to 0.04 s a groom at load, the stability check 3 to 8 s.

The regression with the defaults (`regress_s4b.out`): every hair scenario passes but one `hair_sim_lod` run ("dollying
away, the level never rises", R2's known 1-in-10 failure); it passed twice more on rerun (101 checks each). Nothing default changed: `rod_exact_bend` is off,
the inverse runs only when `hair.load` asks, and a `.groom` file's rest state is the walk's.

### Can the pull go?

**No, not yet.** What S4b settles: the release problem is solved (the static half of S4a's split): with the inverse
stiffened to its bounds every acceptance groom releases with a median drift under 1.5 mm, and the shoulder groom's
fall of 31 cm is gone (112 mm at worst). It was the walk's rest moves held at the runtime's cap, not missing support.
What it does not settle: the dynamic half. After violent motion, with no pull, coarse guides land in states they keep
cycling in (8 to 18 of 36 case runs; `current` 0), a puff of wind knocks a guide off a shoulder for good, a walk moves a
third of the hair lying on the shoulders, and curly hair does not hold at all. The exact bend rows remove a real energy
source (the Gauss-Newton rows quadrupled a coarse radial guide's energy on the CPU) but not the one these traces show:
a limit cycle that needs the twist coupling and a point on a collider and survives drag of 10/s and 16 substeps.

Recommended, as proposals (defaults unchanged):

1. **Keep the pull as the default.** Take `rod_exact_bend` on with it (a correctness fix, no measured cost: one multiply a
   row; it must pass the default suite first, which this step did not run with it on).
2. **Use the inverse with `stiffen_to_bounds` wherever the sag-free rest state is used**, pull or not: it makes the rest
   state an equilibrium where the cap now breaks it (11 to 82% of guides). It is cheap (0.04 s a groom) and needs only
   the colliders at load. Make it the builder's default once the default suite has been run with it.
3. **Next for the pull-off path**: find the twist and contact limit cycle (the `shoulder` `turn` trace in `hairS4a\tr8`
   reproduces it on the CPU in a second; candidates: the frames re-solved after contact moved the points, and the twist
   row's fold guard), then the stability check's stiffening against the GPU's own lingering speed, and curly guides.

### Scenarios and checks

- `HairCoreTests` passes (ctest `-R HairCore`), with `HairRodRestTests.cpp`: the energy test (exact rows never above
  their start, 1% of the released energy allowed), S0's whole-strand gradient check of the exact rows against the turning
  pair, the inverse's residual without colliders, with the head (contacts used, rest moves no larger than the walk's) and
  at its bounds (held, residual reported, and balanced once stiffened by the factors it asks), and the stability check
  (a hanging strand stable and unstiffened; a rising soft strand unstable, then held by stiffening). No earlier check
  changed; the CPU substep's default is the Gauss-Newton rows, so its printed numbers are the same.
- The regression with the defaults passes (above). `hair_stress.cs` gains `HAIR_STRESS_INVERSE` / `HAIR_STRESS_STABILITY`,
  and its drape checks are now per groom (before, a groom that does not reach the shoulders, run last, left NaN in them).
- Not done: the debug-layer drive (no pass or binding changed; one shader field); the default suite with
  `rod_exact_bend` on; the stability check's tolerances matched to the GPU's lingering threshold.
- Traces and replays: `replay_tr8.txt`, `replay.ps1` (`HAIR_ROD_REPLAY_EXACT`, `_SUBSTEPS`, `_DRAG`, `_SOLVE_TWIST`,
  `_TWIST_ITERATIONS`, `_TWIST_TOLERANCE`).
### Follow-up investigation of the lingering guides

**Two different changes stopped two different cycles in CPU replay.** Reducing the twist row's fold guard suppressed
the folded shoulder cycle and the free `wstraight` swing. Admitting a contact first crossed by the rod solve suppressed
the nape jitter at four substeps. Each surviving cycle serves as a control for the other experiment. These are
single-guide results from archived GPU states. The whole-groom GPU gate and timings above still apply.

#### Where the guides fold

For each recorded substep of S4a's `tr8` captures, take the projected positions, immediately before the banded solve
(trace slot 1). Normalize adjacent segments and compute their dot product. The guard in
[`HairMakeRodTwistRow`](../Plugins/Hair/include/Hair/HairRodShared.h) is active when that dot is below −0.75
(138.6 degrees). **Every capture spent every recorded substep past the guard at the joint between segments 0 and 1.**
All other joints stayed below that angle. The archived pull-on straight hard shake also folded for its whole capture,
but at the joint between segments 3 and 4.

| GPU capture | Substeps | Angle between the first two segments | Substeps ending with any free point on a collider |
|---|---:|---:|---:|
| combed drop, guide 2493 | 2,432 | 164.5–173.2° | 462 |
| combed turn, guide 2047 | 2,432 | 170.3–174.9° | 397 |
| shoulder turn, guide 2087 | 2,432 | 167.4–172.5° | 2,432 |
| wstraight wind gust, guide 1651 | 2,424 | 151.6–174.2° | 0 |

At the shoulder fold the position gradient of twist is only 3.4–9.6% of the unguarded value, while the frame
solve still sees the full twist residual. That ratio is `(1 + dot) / 0.25`. Increasing the number of frame iterations
cannot repair this mismatch. A rise in kinetic plus gravitational energy alone does not establish an increase in total
energy because the sag-free elastic prestress can do work.

**Guard ablation.** In a temporary CPU build, change only `HAIR_ROD_FOLD_GUARD` from 0.25 to 0.005. For the eight-substep
comparisons use exact bend rows, `rod_stick`, zero pull, the walk rest state of the captures, and twist ratio scaled by
0.107. Replay four seconds and measure peak point speed over the final second using `round(1 / h)` samples. Ranges
are from trace offsets 0, 300, 900 and 1500 for the eight-substep turn and gust captures, and 0, 300 and 900 for
the shorter four-substep captures. These are different starting phases of the same guide.

| CPU replay | Original guard, mm/s | Smaller guard, mm/s |
|---|---:|---:|
| shoulder turn, eight substeps | 653.9 | 0.8–21.8 |
| combed turn, eight substeps | 120.1–120.4 | 2.2–2.3 |
| wstraight wind gust, eight substeps | 664.0–664.1 | 2.7–5.8 |
| S4a combed turn, four substeps, original bend rows and twist ratio | 294.9 | 0.1 |
| S3 straight hard shake, four substeps, default pull, original rows and friction | 583.8–586.0 | 3.8–6.2 |

The guard alone can leave a quiet strand pointing backwards. The two bend residuals in
[`HairMakeBendRowExact`](../Plugins/Hair/include/Hair/HairBendRowShared.h) measure the segment across its goal direction.
At fixed segment length the energy is proportional to `sin²(angle to goal)`, with equal minima at 0 and 180 degrees.
The stretch row sees the same length in both poses. At trace offset zero, the dot of the outgoing segment with its
prestressed goal was −0.963 on shoulder, −0.923 on combed turn and −0.912 on wstraight. All three remained negative
in the last second with the smaller guard.

A second CPU trial changed only the first movable joint's bend energy to
`restLength² × (1 − dot(unitSegment, unitGoal)) / bendCompliance`, with the smaller guard. The parent frame is
kinematic there. The two transverse unit-segment components scaled by
`restLength × sqrt(2 / (1 + dot))` give the corresponding two residuals. Differentiating the scale as well as the
components matters. From offset zero, all three returned to the forward hemisphere. Their final-second goal dots
were about +0.75, +0.95 and +1.00, and peak speeds were 15.0, 3.7 and 11.5 mm/s respectively. With the original
guard, the same bend change alone left the shoulder at 373 mm/s. This two-component representation itself needs
special treatment at an exact reversal.

The next rod experiment should preserve the small-angle stiffness while charging energy for a reversed segment,
including at interior joints. A material-frame curvature energy and a step-length limit before adjacent tangents reach
antiparallel are one route. Derive the position rows, frame torque and inverse rest parameters from the same energy.
Try a coupled position/frame correction if the residual still grows after contact. Simply removing the guard previously
tore strongly wind-folded strands. Test entry into a fold from a good state as well as escape from an already folded
trace. [Bergou et al., *Discrete Elastic Rods*, especially §§4–6](https://www.cs.jhu.edu/~misha/Fall09/Bergou08.pdf)

#### A contact the solve creates

The four-substep `wstraight look` capture (guide 612, 17 points) never reaches the guard. At substep 700 the
post-solve stages leave point 4 about 20 µm off the neck. At 701 it starts the banded solve outside the 10 µm contact
band. The solve moves it about 284 µm inward along the neck normal, then collision and stretch give back about
245 µm. The fastest point is its neighbour. The current active-set loop can release contacts present at assembly,
but a free point crossing a new surface during the solve goes through this cleanup path.

A diagnostic saved the predicted strand just before `ContactSolve`, tried the solve, and checked for a point that
started outside the band and ended inside a collider. On a hit it restored the predictor, brought that point to
the nearest surface, carried the frames, and redid the solve once with the new normal. From offsets 0, 300 and 900,
**68.2 mm/s fell below 0.05 mm/s** at the same four substeps. Reducing the fold guard alone gave 68.2 mm/s.
The contact retry alone left the folded shoulder replay at 653.9 mm/s.

For the shader, add violated normals to the existing bounded active-set loop. Keep the predictor and linearize the
gap as `g + n·dx >= 0` so that the distance to the surface is accounted for when a new row enters. Keep impulses per
collider and measure residual penetration and added solves per guide. The diagnostic only tested an endpoint and one
stationary neck capsule. Moving surfaces, a two-collider crease and exhaustion of the retry budget need their own tests.

#### Friction, style and acceptance

- **Friction and the stretch pass.** Step 3's pull moves the predictor, `rod_stick` may undo that move, and step 5
  can apply static friction again after a point has been classified as sliding. It uses the first surface normal with
  the accumulated scalar reaction. Put the existing quadratic shape spring in the same constrained step as stretch and
  contact. Its stiffness adds a per-point diagonal and its moving goal contributes to the right-hand side, preserving
  the band's width. Use the normal impulse for that surface to bound its tangential impulse. Keep slide, stick and
  separation consistent through length correction. When two held points make a length row infeasible, test whether a
  tangential hold must release at the friction limit, and permit a compliant stretch residual if the anchors still
  conflict. A small pivot cannot make an immovable row feasible. Validate the static slope angle, the moving-shoulder
  walk and the directional quarter-turn release under both pull settings. [Daviet et al., frictional contact in hair](https://gdaviet.fr/files/hairContactSiggraphAsia2011.pdf)
- **Curly hair.** In the archived `B8xIb_gc` hard shake, peak strain was 609.8%, peak frame p99 was 0.8192%,
  and the guide substep count reached 64. On the puff the peak was 188.8%, with one stretched guide at peak and a
  frame p99 peak of 0.0045%. In a rest-geometry check of the imported wcurly groom, 61 of 4,096 kinematic
  point-1 positions lay inside the expanded head or neck, but in every case the penetration was less than the length
  to point 2. These geometries do not force positive stretch by that simple lower bound. Capture the **maximum-strain
  edge**, its rest length, per-pass lengths, contact IDs and impulses. The fastest-point trigger can pick a different
  guide. Treat the separate 171 mm p95 release drift as a support problem to test after isolating the strain spike.
  For regions relying on neighbouring locks, test a sparse set of inter-guide supports against walking, release on a
  sharp turn and retained curl. [Derouet-Jourdan et al., inverse hair modeling with frictional contact](https://elan.inrialpes.fr/people/bertails/Papiers/inverseDynamicHairModeling.html)
- **Replay and cost.** The temporary replay used the production hair reader and builder with `hair_stress.cs`'s
  fitted axes, scale, offset, colliders and 90° base yaw for wstraight. With the captured rows, largest point error
  after 64 substeps was 77 µm on the wind gust and 1.4 µm on the nape. The stock replay assumes a head centre of
  (0, 1.6, 0), which puts the combed drop's root 515 mm away. Reconstruct the settled translation and verify both
  kinematic points before comparing variants. The stock replay also labels a fixed 240 samples as a second, which
  covers only half a second at eight substeps. For repeatable regression, save the loaded guide's rest rows, material,
  contact transforms and actual timestep with each trace. Keep the S4b GPU gate, including the 75% walk-retention
  target and sharp-turn dislodging. Compare four-substep cost, added solves, fraction of guides needing refinement
  and total elastic plus kinetic plus gravitational energy on fixed, undriven fixtures. A GPU local/global solver
  coupling DER and Coulomb friction is a published comparison if per-guide retries become expensive.
  [Daviet, *Interactive Hair Simulation on the GPU using ADMM*](https://research.nvidia.com/labs/prl/publication/daviet23/)

For a first GPU comparison, keep the production pull and material as the control, test contact admission by itself
on the four-substep nape, then test fold handling on both the default hard shake and the pull-off turn. Run the
six-second passive drape and the original strong-wind tearing case before the full S4b gate. Keep the cheap inverse
stiffening to its bounds as a separate static-support comparison. Its shoulder release median of 1.4 mm is worth
preserving. Extra load-time stiffening and eight substeps for every guide would obscure the cost and effect of
the two dynamic changes. Report ranges across runs and mirrored drapes for the quarter-turn test, which is sensitive
to rounding.

## Lingering fixes (S4c)

Measured 2026-11-29 (step S4c of the simulation rework, on the `rod` solver): the two causes the follow-up investigation
found, each fixed as an option, the trace and replay made trustworthy for it, and the gate S4 configuration measured with
and without them at 8 and at 4 substeps. Nothing default changed. Raw results and the tools are in the S4c scratch folder
(`hairS4c`, durable copy `hair_tools\hairS4c`).

### What changed and why this form

- **The trace carries its guide** (`HAIR_SIM_TRACE_META`, `HAIR_SIM_TRACE_HEADER_ROWS` 226, `HAIR_SIM_TRACE_POINT_ROWS` 12 in
  [`HairRuntimeGPUTypes.h`](../Plugins/Hair/include/Hair/HairRuntimeGPUTypes.h)). As a trace starts, the simulate pass
  writes 224 meta rows after the header: the material and settings the guide ran with (bend compliance, `GJ / EI`, force
  scale, entity scale, margin, `mu_s`, `mu_k`, drag, pull, test flags, gravity, the substep), the root's orientation, the
  colliders in the world, and per point its groom-space rest point, its `HairGuideRodRest` row (bend, tension, twist,
  stiffness) and its rigid position. Header word 7 holds the header's row count (0 in older traces, which keep their 2
  header rows and 8 rows a point). A point's new rows are its positions after each of the three stretch passes (with its
  normal reaction so far) and its contact row (the last solve's reaction, held / slid / admitted, the substep's solves and
  admissions). `hair.trace {mode: "strain"}` takes the first guide whose largest segment strain ends a frame above `speed`
  (a strain), and `hair_stress.cs`'s `HAIR_STRESS_TRACE_STRAIN` arms it as each case's motion starts.
- **The replay** (`HAIR_ROD_REPLAY` in [`HairRodPhysicsTests.cpp`](../Plugins/Hair/tests/HairRodPhysicsTests.cpp)) takes a
  meta trace as it is, in world coordinates, and needs no groom. An older trace is rebuilt from its groom as before, and
  now also from Cem Yuksel's files (`HAIR_ROD_REPLAY_GROOM` `wstraight`, `wcurly`, `HAIR_ROD_REPLAY_HAIR_DIR`: the
  production reader and builder with `hair_stress.cs`'s fit, colliders, 4.5 cm neck and body 5 cm lower); its root's yaw is
  fitted to both kinematic points and the head's translation taken from point 0 (the stock replay put the head at
  (0, 1.6, 0), 515 mm from where the combed drop left it), and the body follows the head's translation. Either way the
  substep is the trace's own (row 0's `w`; the stock replay assumed 1/240 s), the last-second measures cover `round(1/h)`
  substeps (the stock replay's 240 were half a second at 8 substeps), and `HAIR_ROD_REPLAY_VARIANTS` picks the variants
  (22 to 24 switch this step's options). Against the GPU after 64 substeps: 1.3e-5 m on a meta trace (`wstraight` nape),
  2.2e-5 m on the `tr8` gust, 1.6 to 1.8e-4 m on the `tr8` combed traces (exact `b_t` 1, `GJ / EI` 0.0752), 4e-6 m on the
  rebuilt `wstraight` look; both kinematic points within 1.2e-7 m of the reconstructed root.
- **Contact admission** (`hair.sim {rod_admit}`, `BR_HAIR_ROD_ADMIT`, `HAIR_SIM_TEST_ADMIT`; off by default). In the solve's
  back sweep, a point that started the solve off every collider's contact band (and has no contact let go of, and is not
  held) and that the solve's move takes more than the band into a collider has that collider admitted: the solve is taken
  again (within the existing budget of 3) with the collider's normal `n` as a contact of the point and its gap `g` kept,
  `n . dx = -g` (the linearized `g + n . dx >= 0`, active): the point goes to the surface and no further, and it is let go
  of like any contact when the solve would pull on it (the release test and the normal reaction are measured on the
  solve's move less the prescribed one). The prescribed move `p` (`HairRodAdmittedMove`; with two admitted normals, the
  smallest move meeting both) enters the banded system's right side as `-J p` and the point's move as `W J^T lambda + p`, so
  the band keeps its width. A point's admitted colliders (at most two, after the ones it lies on) are kept for the substep
  in the `w` of its `HAIR_ROD_SCRATCH_HELD` row, which only a held point used before; that row is now written every
  substep. The diagnostic of the investigation brought the point to the surface and solved again; this keeps the
  predictor and puts the gap in the row, so a released admission leaves the point where its prediction was.
  Metrics `contact_admissions` and `solve_penetration` (the deepest a point ends a substep's last solve inside a collider,
  measured in the first projection after it, with or without admission).
- **Fold-aware bend** (`hair.sim {rod_fold}`, `BR_HAIR_ROD_FOLD`, `HAIR_SIM_TEST_FOLD`; off by default). The bend rows
  measured the segment `s` across its goal, `|s| sin(theta)`: their energy has equal minima at the goal and at a segment
  turned right back, which is where every lingering `tr8` guide sat. `HairMakeBendRowFold`
  ([`HairBendRowShared.h`](../Plugins/Hair/include/Hair/HairBendRowShared.h)) measures the turn itself,
  `r = l theta q^` (`q` the segment across the goal, `theta = atan2(|q|, o^ . s)`, `l` the rest length), as two rows across
  the goal, `rho b_k . (s - o^ f)` with `rho = l theta / |q|`. Its energy `l^2 theta^2 / (2 alpha)` is a circular arc's,
  `EI theta^2 / (2 l)`, at any turn: the same as before for small turns (the walk's rows at the groomed shape are
  identical, so the sag-free rest state and the inverse are unchanged), the largest at a reversal, and pushing a reversed
  segment forward with the full force `l^2 theta / alpha` (the old rows push with none). With `o^ f` in the value and the
  pair `b_k` held, the rows' derivative through the goal is the energy's exact gradient (the pair's own turn cancels
  between the two rows), so these rows are exact whatever `rod_exact_bend` says. Candidates considered: `1 - cos(theta)`
  (the investigation's trial) charges a reversal but its two rows degenerate there (their radial derivative goes to zero
  with the gradient while the azimuthal one diverges, and a Gauss-Newton step at 170 degrees is `-2 tan(theta / 2)`, 23
  rad); Bergou's `2 tan(theta / 2)` charges it without bound and is a conformal chart, but is 1.6 times the arc's energy at
  90 degrees and 8 times at 150, and would release thousands of J/kg unfolding the traced guides; a step-length limit is
  not an energy and would not make the rows, frames and inverse agree. The arc is the physical one and its Gauss-Newton
  step in the turn is exact (`r` is linear in `theta`); its only cost is that the azimuthal rows near a reversal are stiff
  in the Gauss-Newton matrix (`theta / sin theta`), which resists going round the reversal but not out of it. The frames'
  solve takes the same energy's slope and curvature (`HairRodBendTwistLoadFold`).
  The twist row's guard becomes small and consistent (`HAIR_ROD_FOLD_GUARD_SMALL` 0.005 and `HairRodFoldWeight` in
  [`HairRodShared.h`](../Plugins/Hair/include/Hair/HairRodShared.h)): a weight `w = min(1, (1 + cos phi) / 0.005)` on the
  joint's twist energy, so the row and its value are `sqrt(w)` times the unguarded ones and the frames' solve sees
  `w / alpha_t`; `sqrt(w) kb` stays bounded (by `2 sqrt(2 / 0.005)`) as a joint folds, and the frames no longer see the
  full twist where the rows see a twentieth of it. The derivative of `w` itself is left out of the rows (it is zero below
  174 degrees). Every joint gets this, not only the first movable one.
- **Bit-identical defaults.** Without the options the CPU and the shader do the same arithmetic as before (the frames'
  update keeps dividing by the twist compliance where the fold-aware form multiplies by the weighted coupling: the S3 drape
  checks are sensitive enough to the rounding to fail otherwise). `HAIR_ROD_TEST_ADMIT=1` and `HAIR_ROD_TEST_FOLD=1` turn
  the options on for every CPU rod test (`g_defaultAdmit`, `g_defaultFold` in
  [`HairRodCpu.h`](../Plugins/Hair/include/Hair/HairRodCpu.h)); `HAIR_ROD_TEST_PULL` puts the pull on the drape tests.

### The pull-off gate's criteria (user decision, 2026-11-29)

The checks on distance from the groom (the walk and shrug keeping 75% of the shoulder points within 1 cm of where they
lay, a perturbation's style change) were set when the shape pull was on. With the pull off, hair that moves and comes to
rest somewhere new after a motion is the intended behaviour, not a failure. From now on pull-off runs are judged on:

- **Settling:** the fastest guide point under 50 mm/s in the rest window after each case.
- **No energy gain** on fixed, undriven guides (`HairRodRestTests.cpp`'s energy fixture: kinetic plus gravitational plus
  elastic never above its start).
- **A supported final state:** every guide that moved (a point's offset from the rigid pose changed by more than 5 mm,
  the head's turn taken out) classified by its end state (`hair_stress.cs`'s `end_states`): resting on a surface (a free
  point within 1 mm of a collider's surface plus the margin), hanging below its support (no point higher than its root
  plus 5 mm), floating (held up by its own stiffness alone), or penetrating (a free point more than 1 mm inside), with the
  counts reported.
- **Slip consistent with friction:** the slope's onset at `atan(mu_s)` (`HairRodContactTests.cpp`) and the GPU's walk slip
  against the fine-resolution CPU drape reference.
- **Release drift after load.**
- **Sharp turns take drapes off** when hard enough.

Walk retention and perturbation displacement are reported as measurements with their end-state classes, not as pass or
fail; `hair_stress.cs`'s walk and shrug drape checks are log lines when the pull is off (`BR_HAIR_ROD_SHAPE_COMPLIANCE`
0), and checks still with the pull on.

### On the CPU: the traces, contact admission and folds

CPU replays of the GPU traces (`rp.ps1` in the step's tools), fastest point over the last of 4 s, the run's settings
(the `tr8` traces: pull off, `rod_stick`, `b_t` 1, 8 substeps, exact bend rows; the S4a combed turn and the nape: 4
substeps, Gauss-Newton rows; the S3 hard shake: the default pull, no stick, 4 substeps), offsets 0, 300 and 900 where
given as a range; the last columns are the most reversed segment's cosine to its goal over the last second:

| trace | as built, mm/s | contact admission | fold-aware bend | both | goal cosine as built / fold-aware |
|---|---:|---:|---:|---:|---|
| `shoulder` `turn` (`tr8`, guide 2087) | 653.9 | 653.9 | 8.8 | 9.2 | -0.970 / +0.871 |
| `combed` `drop` (`tr8`, head 515 mm down) | 246.6 | 246.6 | 3.0 | 3.0 | -0.973 / +0.963 |
| `combed` `turn` (`tr8`) | 120.4 | 120.4 | 3.7 | 3.7 | -0.943 / +0.954 |
| `wstraight` `wind_gust` (`tr8`, a free guide) | 663.9 | 663.9 | 11.8 | 11.8 | -0.989 / +0.999 |
| `combed` `turn`, 4 substeps (S4a `base`) | 294.9 | 294.9 | 0.1 to 1.4 | 0.1 | -0.994 / +0.968 |
| `wstraight` `look`, 4 substeps (nape, guide 612) | 68.2 | **0.1** (1 admission in 4 s) | 68.1 | 0.1 | +0.997 / +0.997 |
| S3 straight `shake_hard`, the default pull (r13) | 574.3 to 580.9 | the same | **2.3 to 2.4** | 2.3 to 2.4 | -0.998 / +0.983 |
| S4c `default` straight `shake_hard` (the 1 of 30 below, r14) | 797.1 | 797.1 | 2.2 | 2.2 | -0.998 / +0.976 |
| S4c `B4a` `wstraight` `wind_gust` (what admission left, below) | 220.6 | | 12.1 | | -0.997 / +1.000 |

The two causes are separate, as the investigation found: every folded trace comes forward with the fold-aware bend and
is untouched by admission, and the nape cycle stops with admission alone and is untouched by the bend. Folded guides with
the old rows sit at the energy's second minimum; with the arc energy they turn forward in under a second and settle at
mm/s. On the nape, one admission (the solve that crossed the neck taken again with it) ends a 68 mm/s two-substep cycle.
Admission also takes out what the solve pushes into colliders when nothing else changes: the fold-aware shoulder replay's
solve penetration 693 to 42 um, the combed ones 0.5 to 1 mm to 0.

`HairRodLingerTests.cpp` (`HAIR_ROD_S4C_ONLY=1`):

| test | without | with |
|---|---|---|
| admission: a strand whose bend pulls it onto a sphere 0.2 mm under it, 1 s, no gravity: solve penetration, admissions, solves a substep | 627.5 um | 0.0 um, 13, 1.054 |
| the same sphere moving along the strand at 5 cm/s | 2,284 um | 4.5 um, 161, 1.667 |
| a crease of two capsules under the strand | 566 um | 0.0 um, 16, 1.067 |
| a capsule along the whole strand, solve budget 1 / 2 / 3 | 1,349 um each | 1,349 (identical: no next solve) / 14 / 0.0 um |
| after the projections, every case | 0 | 0 |
| fold escape: a 9-point guide (3 cm segments) folded at its first free joint by 120 / 150 / 165 / 170 / 175 degrees, no gravity, cosine to the goal after 2 s | -1.000 every one (the old energy takes it into the reversal) | +1.000 every one |
| fold entry: 24 radial straight guides in `wind_gust` on the CPU (12 m/s +-60%, 4 s, then 3 s still), 9 points, pull off: most folded joint, guides ending with a reversed segment, largest strain | 156 deg, 8 of 24, 0.03% | 89 deg, 0, 0.02% |
| the same, 33 points, pull off | 133 deg, 1 of 24, 0.45% | 35 deg, 0, 0.35% |
| the same with the default pull, 9 / 33 points | 78 / 34 deg, 0, 0.01 / 0.28% | 68 / 21 deg, 0, 0.01 / 0.25% |

The finite-difference checks (`FoldDerivativeChecks` in `HairRodPhysicsTests.cpp`, double reference): the fold-aware bend
rows are the exact derivative of their values at every joint from 0.5 to 178 degrees, frames adapted or 6 degrees off
(1e-7 to 1.4e-6 of the largest entry); the twist row with the small guard is exact where it does not bind (under 170
degrees, adapted frames: 2e-7 to 8e-7) and off by 2% at 178 degrees (the weight's own derivative, left out); the frames'
load is the arc energy's slope to 1e-7 and its exact curvature its second derivative where above the floor. The
whole-strand energy gradient: 7.1e-6 of its largest component (Gauss-Newton rows 1.3e-4, exact rows 7.1e-6). The energy
fixture (`HairRodRestTests.cpp`, free guides pulled 50 degrees out, no drag, no contact, no pull): the fold-aware rows never
rise above their start (0.0000 of the released energy on every guide set, where the Gauss-Newton rows rise to 3.56 times
it on the 9-point radial guides) and lose 99.4 to 100% of it by the end, as the exact rows do.

**The strong-wind case that motivated the guard** (B3: strands whose first segments the wind folded back over their root
tore without it) does not tear with the small, consistent guard: the CPU gusts above (strain at most 0.45%) and the GPU's
`wind_gust` and `wind_steady` on the radial straight and wavy grooms (below: strain at most 2.3%).

The existing CPU tests with the options on (`HAIR_ROD_TEST_ADMIT`, `HAIR_ROD_TEST_FOLD`): the physics suite, the rest-state
inverse and stability tests and the S1 release, slope (slip begins at 21.8 / 21.3 degrees, as without) and crease tests
pass. Two kinds of check do not:
- **The directional quarter-turn release of the drape hung over the shoulder** (S3: a sharp 90 degree turn takes it off one
  way and not the other). Mirrored drapes give exactly mirrored results in every configuration; what changes is where the
  release happens. Hung in front (the behind drape is the mirror), sharp turns of +60 / -60 / +90 / -90 degrees in 0.15 s:
  without the options stays / stays / dislodged / stays; with admission dislodged / stays / stays / stays; with the
  fold-aware bend dislodged / stays / stays / stays; with both it stays through all four. With the pull on (0.005) it stays
  through all of them in every configuration. A point the turn drives into the shoulder is a contact of the solve, held
  by friction, instead of being pushed out by the projection after it: the drape is held harder. The rest, the walk, the
  head turn and the shrugs keep it in every configuration (walk 9 of 9 / 10 of 10 points kept, also with 3 cm segments).
- With the fold-aware bend, the moving-capsule test's comparison with the frictionless run (`below`: it compares kinetic
  plus gravitational energy of two different trajectories and leaves the elastic energy out; a soft strand sliding over
  the capsule bends more than 90 degrees, where the two bend energies differ most). Its other checks (energy never rising,
  relative positions the same at rest and moving) pass.

### On the GPU: each change on its own, then the gate

One demo at a time, `m4.ps1` in the step's tools; lingering is the fastest point above 50 mm/s in the rest window.

| experiment | without | with |
|---|---|---|
| contact admission alone, `wstraight` with the body, the pull off, `rod_stick`, `b_t` 1, **4 substeps**, 12 cases | 11 of 12 lingering (the 68 mm/s nape cycle in every case but `puff`); solve penetration up to 3.4 mm | **1 of 12** (`wind_gust`: a folded free guide, 220.6 mm/s, which the fold-aware bend takes to 12.1 mm/s in its CPU replay); the other cases 3 to 17 mm/s; 1.1 mm; 92,000 admissions a case (0.7% of guide substeps) |
| fold-aware bend, the **default pull**, straight `shake_hard`, 30 runs | 1 of 30 (754 mm/s; its replay 797 mm/s, 2.2 with the fold-aware bend); strain up to 8.7% | **0 of 30**; strain up to 4.3% |
| the gate configuration (`B8xIb`), `shoulder` `turn`, 3 runs: as it is / fold-aware / admission / both | 3 of 3 (732 mm/s) | fold-aware 0 of 3 (31 mm/s), admission 3 of 3 (663), both 0 of 3 (33); release drift median 1.36 to 0.50 mm with the fold-aware bend |
| strong wind on the radial grooms, one run: the default and the pull off (`rod_stick`, `b_t` 1, 4 substeps), `wind_steady` and `wind_gust` | default straight / wavy gust strain 0.83 / 1.83%; pull off straight gust lingering at 1,568 mm/s, wavy gust strain 7.5% | fold-aware: 0.78 / 1.82%; pull off 5.6 mm/s, wavy 2.3%; **no tearing** anywhere |
| the default suite (radial grooms, B1's six cases), 3 runs: the defaults / both options | straight 1 of 18 lingering (`shake_hard`, 696 mm/s); strain max curly 3.6%, wavy 5.4% | 0 of 18 on every groom; strain max curly 1.7%, wavy 3.0% |

**The gate configuration** (`xIb`: the pull off, `rod_stick`, `b_t` 1, exact bend rows, the inverse stiffened to its bounds),
the acceptance grooms with the body, 12 cases and the drape cases; `B8xIb` is S4b's three runs (the code path without the
options is the same arithmetic), `af` both of this step's options; motion against a fresh `current` run of the same cases
(`gate_table.md` in the step's tools has every column):

| configuration | `combed`: lingering; rest speed max | `shoulder` | `wstraight` | release drift median mm (combed / shoulder / wstraight) | motion % of `current` (mean) | strain max % |
|---|---|---|---|---|---|---|
| 8 substeps, S4b (`B8xIb`, 3 runs) | 8 of 36; 2,367 mm/s | 18 of 36; 1,569 | 7 of 36; 1,091 | 0.14 / 1.36 / 0.01 | 156 / 214 / 148 | 1.7 / 1.2 / 1.6 |
| **8 substeps, both options** (`B8xIbaf`, 3 runs) | **1 of 36** (`turn`); 70 | **1 of 36** (`bob`); 82 | **0 of 36**; 7 | 0.05 / 0.50 / 0.00 | 160 / 269 / 147 | 0.5 / 1.1 / 2.1 |
| 4 substeps (`B4xIb`, 2 runs) | 19 of 24; 786 | 10 of 24; 805 | 20 of 24; 722 | 0.13 / 1.35 / 0.01 | 143 / 239 / 146 | 3.7 / 1.3 / 4.9 |
| 4 substeps, both options (`B4xIbaf`, 3 runs) | 31 of 36; **59** | 6 of 36; 124 | **0 of 36**; 14 | 0.06 / 0.50 / 0.00 | 151 / 213 / 138 | 1.5 / 1.1 / 2.7 |
| `current` (1 run) | 0 of 12; 1.1 | 0 of 12; 2.6 | 0 of 12; 1.2 | 2.30 / 3.41 / 3.34 | 100 | 21 / 8.5 / 18 |

- **At 8 substeps the options take the gate's lingering from 33 of 108 case runs to 2.** The two left settle in their CPU
  replays within the 4 s (11.5 and 1.7 mm/s): the `combed` `turn` guide takes the solve budget of 3 every substep, eight
  points on the scalp holding and sliding in turn (960 slides in a quarter second); without static friction in the solve
  it is at 1.5 mm/s.
- **At 4 substeps `wstraight` and `shoulder` are settled or nearly (0 and 6 of 36) but `combed` is not (31 of 36), at 50 to 59
  mm/s** where it was 786 without the options. Its traces show free points kicked at the substeps where the solve was taken
  again (a held point elsewhere on the guide sliding or let go of: `hops.py` in the tools), every second or two, and the
  tips swinging; their CPU replays settle to 0.2 mm/s without static friction in the solve and to 1.0 to 1.2 mm/s at 8
  substeps. So **8 substeps are still needed with `rod_stick`** on the combed groom, for the stick's hold and slide, not for
  the folds or the nape any more; 4 substeps without `rod_stick` are measured below.
- Release drift is better with the fold-aware bend (the shoulder groom's median 1.36 to 0.50 mm): the old rows let some
  guides settle reversed at their first joint even after release.
- Motion stays above `current`'s; strain stays at 0.5 to 2.7% where `current` reaches 8.5 to 21%.
- Measured, not judged (the criteria above): the walk keeps 52 to 66% of the points on the shoulders within 1 cm of where
  they lay (S4b 63 to 67%), the shrug 63 to 77%, the sharp turn 39 to 60% (the drapes come off); `shoulder`'s `puff` moves a
  guide by 283 mm (S4b 280).

**By the pull-off criteria** (one run each of the gate's 12 cases, `_es`; end states of the guides that moved more than 5
mm: resting on a surface / hanging below the root / floating / penetrating):

| configuration | settled (case runs; combed / shoulder / wstraight) | end states of moved guides, combed | shoulder | wstraight |
|---|---|---|---|---|
| 8 substeps (`B8xIb`) | 10 / 9 / 10 of 12 | 2,445: 2,145 / 233 / 67 / 0 | 10,450: 8,962 / 1,403 / 85 / 0 | 590: 99 / 325 / 166 / 0 |
| 8 substeps, both options (`B8xIbaf`) | 11 / 12 / 12 of 12 (`combed` `sharp_right` at 180 mm/s) | 1,883: 1,798 / 85 / 0 / 0 | 9,524: 9,034 / 467 / 23 / 0 | 0 moved |
| 4 substeps, both options (`B4xIbaf`, run 3) | (31 of 36 combed above 50 mm/s) | 1,891: 1,801 / 90 / 0 / 0 | 9,296: 8,841 / 428 / 27 / 0 | 0 moved |
| `current` | 12 / 12 / 12 of 12 | 229: 196 / 33 / 0 / 0 | 3,840: 3,041 / 756 / 43 / 0 | 0 moved |

No moved guide ends penetrating in any configuration; with the options fewer end floating.
Energy: the fixture above (no rise on any guide set). Slip: the slope onset at 21.8 degrees without the options and with admission, 21.3 with the
fold-aware bend (the tested step is 0.5 degree; atan(mu_s) is 21.8). Release drift: medians 0.05 / 0.50 / 0.00 mm with both options. Sharp turns take 40 to 60% of the
shoulder drapes off.

**Static friction in the solve at 4 substeps.** `rod_stick` off (step S1's friction after the solve only) with both options,
the gate's 12 cases: one run each: at 4 substeps (`B4xIbafN`) `combed` 1, `shoulder`
3 (`bob`, `shake_hard`, `turn`, up to 796 mm/s: the shoulder drape that step S1's friction never settles, S3) and `wstraight` 0
of 12 lingering, against 31 / 6 / 0 of 36 with `rod_stick`; at 8 substeps (`B8xIbafN`) 2 / 1 / 0 of 12. Static friction in
the solve is what keeps the combed groom moving at 4 substeps, and what the shoulder groom needs to settle at all.

### Walking: why the GPU's drapes move and the CPU's do not

The CPU drapes keep every point on the shoulder through the walk (1 cm and 3 cm segments, with and without the options);
the GPU keeps 52 to 66%. A traced guide of each body groom on the shoulders through the walk (`HAIR_STRESS_TRACE_SHOULDER=walk`,
`walk_trace.py`): the `shoulder` groom's guide 136 (17 points; points 12 to 14 on the shoulder) and the `combed` groom's 298
(points 15 and 16). Its points on the shoulder end a substep off the contact band (10 um) in 28 to 88% of the substeps,
by 70 to 460 um (median; p90 0.9 to 4.5 mm), and a point held at a substep's start slides in 55 to 71% of the substeps it
is held; the stretch passes lift a held point by at most 0.11 mm and by more than 10 um in only 1 to 3% of the substeps.
So it is not the `g h` hops of held points, nor a contact error (no penetration, the same with admission). The cause
it points to: the body's colliders go from one frame's pose to the next on a straight line, so their velocity changes in
steps at every 1/60 s frame (the walk's 2 cm bob at 2 Hz, 3.2 m/s^2, is a step of 0.05 m/s a frame); after a step down the
hair resting on the shoulder needs 2 to 3 substeps of gravity to catch up, about 0.1 mm off it, and without contact it
has no friction for those substeps and slides. The CPU drape hangs most of its length below the shoulder and wraps over
it with 9 to 10 points on it, which pulls it onto the surface harder than the GPU guides' two or three. Nothing was
changed for it (the criteria accept hair that slides); a collider path that is smooth across frames (the frame's
velocity at its ends) would be the thing to try if the slide is not wanted.

### Curly hair: what the strain spikes are

`wcurly` (65-point guides, segments of 0.3 to 3.8 mm, rest joints of about 110 degrees), one run of `shake_hard`, `puff`,
`turn`, `wind_gust` with the strain trace (`HAIR_STRESS_TRACE_STRAIN=1.0`, `strain_trace.py`): every case lingers with or
without the options; strain up to 1,099% without, **6,995% with** (rest speed 61 m/s). The traces show two different things:

- **The stretch passes do not converge on a folded curl** (without the options: `shake_hard`, guide 3629, a free guide at
  5 m/s): the most strained edge is +68% after the integration, +79% after the solve, and +294%, +74%, +309% after the three
  exact stretch passes. On a zigzag of nearly antiparallel 3 mm segments the stretch solve's tridiagonal system is close to
  singular (`2 - 2 cos(pi / (n + 1))` for a fully folded chain) and its linearized step overshoots.
- **A root inside the head collider** (`turn`, guide 1674): kinematic point 1 sits 7.6 mm inside the head's surface plus the
  margin (the fitted collider is the 10th percentile of the roots' distances less 2 mm, so a tenth of the roots are
  inside it), and every substep's last projection puts point 2 back on the surface, 3.2 mm segments stretched by 160 to
  200%; the guide never settles (3 solves every substep).
- **The fold-aware bend makes the curls unstable at 8 substeps.** On the CPU (the traced guide 3279 released from rest and
  shaken as `shake_hard` shakes, `HAIR_ROD_REPLAY_FROM_REST`, `HAIR_ROD_REPLAY_SHAKE`): the old rows 0.0% strain, the
  fold-aware rows 2,027 to 3,620% (with or without admission, static friction or exact rows); the twist row's small guard
  alone 0.0% (`HAIR_ROD_REPLAY_FOLD_PARTS`); at 16 and 32 substeps the fold-aware rows give 0.0%. So it is a step-size
  limit: the arc energy is stiffer than the old one at large turns (2.5 times at 90 degrees) on segments whose bend
  compliance is `(l / 1 cm)^4` small. Holding the rows' azimuthal part near a reversal did not help (tried and removed).
- Release drift p95 170 mm either way: the support problem the investigation named, not touched here.

None of these was fixed in this step. Proposals: a fitted head collider inside every root (the 1st percentile, or the
roots projected onto it at load); a step limit or a few Gauss-Seidel sweeps in the exact stretch solve where adjacent
segments are nearly antiparallel; and the fold-aware bend only where the substep is short enough for the segment (or
16 substeps for curls).

### Cost

`Hair::Simulate`, statistical profiler, every guide of the radial grooms simulated (`stress_cost.py`, the display kept awake; a first
pair of the defaults' and the options' runs without the keep-awake gave the same numbers within 0.4 ms), ms, rest / shaking / gusts:

| configuration | straight | wavy | curly |
|---|---|---|---|
| the defaults | 1.15 / 2.80 / 1.73 | 3.43 / 7.35 / 5.26 | 8.33 / 12.04 / 12.22 |
| the defaults with both options | 1.18 / 3.04 / 1.88 | 3.54 / 8.59 / 5.70 | 8.69 / 11.88 / 13.19 |
| 8 substeps, the gate (`B8xIb`) | 2.37 / 3.53 / 4.38 | 9.33 / 8.27 / 11.87 | 24.6 / 19.5 / 26.6 |
| 8 substeps, both options (`B8xIbaf`) | 2.48 / 3.61 / 4.25 | 9.32 / 10.07 / 13.00 | 26.6 / 21.5 / 29.4 |
| 4 substeps, both options (`B4xIbaf`) | 1.28 / 2.84 / 2.12 | 4.75 / 7.79 / 6.63 | 13.5 / 30.8 / 15.3 |

Both options together add 2 to 4% at rest and 0 to 11% in motion at a fixed substep (the admissions' extra solves: 0.7% of guide substeps on
`wstraight`, and the fold-aware rows' three turn gradients a point). Halving the substeps halves the cost where it settles
(straight, wavy); the radial curly groom at 4 substeps with the pull off shakes at 30.8 ms, more substeps taken adaptively.

### Scenarios and checks

- `HairCoreTests` passes (ctest `-R HairCore`), with `HairRodLingerTests.cpp` (`HAIR_ROD_S4C_ONLY=1`), the fold-aware rows in
  `FoldDerivativeChecks` and the whole-strand gradient check, and the fold-aware rows in the energy fixture. With
  `HAIR_ROD_TEST_ADMIT=1` / `HAIR_ROD_TEST_FOLD=1` the existing tests pass but for the quarter-turn checks and, with the
  fold-aware bend, the moving-capsule comparison (above).
- The regression with the defaults passes every hair scenario (`regress_s4c.out`: `hair_single` 23 checks, both
  `hair_lod_sweep` runs 462, `hair_sim` 67, `hair_sim_lod` 101, `hair_crowd` 500 and 495, `hair_stress` 41). With both
  options (`BR_HAIR_ROD_ADMIT=1`, `BR_HAIR_ROD_FOLD=1`, `regress_s4caf.out`) every scenario passes but one `hair_sim_lod`
  run ("dollying away, the level never rises", R2's known 1-in-10 failure); rerun three more times with the options it failed once more and passed twice (2 of 4 with the
  options; with the defaults 3 of 3 passed in this step, and S4b's one failure had the same signature, `sFrac` 1.639,
  coverage 0.1947). That check may be more likely to fail with the options; it is the evaluated-guide level logic, which
  neither option touches, so the cause is not known.
- `hair_stress.cs`: `end_states` per case, `HAIR_STRESS_TRACE_STRAIN`, `HAIR_STRESS_TRACE_SHOULDER`, the walk and shrug drape
  checks as log lines with the pull off; `contact_admissions`, `contact_resolves`, `solve_penetration_max` per case.
- Not done: the debug-layer drive (no pass or binding changed; the trace buffer's layout and a scratch row's use did).

### What is still open, and proposals

1. **Defaults unchanged.** Proposed, with the evidence above: **`rod_fold` on with the default pull** (straight
   `shake_hard` 1 in 30 lingering to 0 in 30, the default suite 1 in 18 to 0 in 18, strain lower everywhere, the regression
   green, `Hair::Simulate` +2 to +4% at rest and within the spread shaking) except that **`wcurly` needs 16 substeps with it**; and **`rod_admit` on** (the nape cycle
   gone at 4 substeps, solve penetration down by a factor of 3 to 30, cost within noise), with the quarter-turn drape test's
   outcome moving (the drape is held harder) as its visible change.
2. **The pull-off gate at 8 substeps now settles** (3 of 144 case runs above 50 mm/s against 33 of 108), its moved guides
   rest or hang (0 penetrating, 23 of about 11,000 floating), release drift medians 0.05 / 0.50 / 0.00 mm. At 4 substeps the
   combed groom does not settle with `rod_stick`: the stick's hold and slide churn (proposal: suggestion 3 of the
   investigation, below).
3. **Suggestion 3 was not built.** After admission and the fold-aware bend the gate's lingering at 8 substeps is gone,
   and what is left is the stick's hold and slide at 4 substeps and the walk's slide. The walk's slide is the frame-wise
   collider path (not a solver defect); the 4-substep churn is what putting the pull, stick, slide and stretch into one
   consistent step would address (slides kick free points of the same guide, every solve taken again). Proposal: build it
   when 4 substeps are wanted for the pull-off path, with the stick-off measurement above as its baseline.
4. Curly hair (above): the stretch solve on folded curls, the roots inside the head collider, the fold-aware bend's step
   limit, and support (release drift p95 170 mm).
5. The drape's 90-degree release with both options: held through every sharp turn on the CPU (a point the turn drives
   into the shoulder is a contact of the solve and friction holds it). On the GPU the sharp turn still takes 40 to 60% of
   the shoulder drapes off.

### S4c review and next experiments

Admission is the stronger candidate for independent promotion. Its affine gap condition fits the banded solve, the
nape ablation isolates its effect, and the one-, two- and three-solve tests expose its budget limit. Fold handling
recovers both the direction and the settling speed of the folded guides. Keep the two options independently selectable.
For the three main grooms the comparable eight-substep runs improved from 33/108 lingering to 2/108 (3/144 including
the fourth run). Zero penetrating end states counts **moved guides at the end of the case**, with a 1 mm threshold.
Intermediate solve penetration, kinematic pins, and interpolated render strands need their own measurements.

#### Curly strain and prescribed root motion

The archived turn on wcurly guide 1674 separates a collider-fit error from a motion error. In frame 3992, kinematic
point 1 is 2.04 mm inside the expanded head at **both** ends of the frame. Its 3.17 mm edge to point 2 can reach
the surface from that depth. Between those endpoints, 45° apart about the head centre, the shader linearly interpolates
the point's world position. The midpoint of the chord is 7.97 mm inside. Nonpenetration then requires at least
`7.97 / 3.17 − 1` ≈ **151% tensile strain**, even with an exact constraint solver. More substeps sample the same chord.
My earlier rest-geometry check measured the endpoints and missed this transient.

Interpolate the rigid head pose and transform both kinematic points from their local positions at each substep.
Sample the same pose for the collider geometry, material-point displacement for friction and root-driven goals.
Do this for head and body in their own frames, including skipped pose publications. Preserve elapsed simulation time
and zero-time repeats. Verify that a pin's distance to a co-rotating sphere and the length between pins stay constant
through 45° and 90° sweeps. Then measure the distribution of pinned-point depths at the fitted home pose. Fit the
collider or a root-region collision allowance to that distribution and recheck support elsewhere on the scalp.

I reproduced the stretch corrections independently using the recorded post-solve positions, rest lengths and the
Jacobian of the length constraints. For guide 3629 at substep 170, the three reconstructed point sets agreed with
the archived GPU sets within 0.4 µm. The chain's maximum absolute engineering strain was 515% before the passes,
then 325%, 174%, 309%. Halving only the last correction gave 141%. The reported +294%, +74%, +309% track one edge
and can tell a different story from the maximum over the guide.

A temporary CPU replay kept the tridiagonal solve and tried step lengths 1, ½, ¼, … down to 1/256 whenever the
pre-pass maximum absolute strain exceeded 0.1% and the proposed correction increased it. If none improved or
matched the initial maximum, it discarded that pass. From the recorded guides' rest shapes, using the replay's
40°, 3 Hz, 2.25-cycle shake and adaptive substep count, these are peak absolute strains **during the shake**:

| Guide and minimum substeps per frame | Original, frame ends | Bounded correction, frame ends | Original, substep ends | Bounded correction, substep ends |
|---|---:|---:|---:|---:|
| 3279, fold and admission, 8 | 2,027% | 0.016% | 2,747% | 14.32% |
| 3279, fold and admission, 12 | 0.013% | 0.013% | 0.040% | 3.93% |
| 3629, original rows, 8 | 130.6% | 8.24% | 148.9% | 27.67% |

The bounded run on 3279 at eight stayed at eight substeps. The original run reached 49 after the instability began.
At four, even the bounded version reached 2,081% at substep ends. The twelve-substep control also shows that a
locally improving correction can worsen the trajectory's peak. Use this backtracking as a CPU comparison. For a GPU
prototype, keep the common full-step path and test a bounded retry or additional local substeps when a large strain
residual stops decreasing. Compare against unmodified twelve- and sixteen-substep controls. For a per-guide minimum,
start with local bend compliance including the inverse's stiffness factor, then calibrate against residuals and the
actual error from the bend goal. A rest curl at 110° can have zero bend error. Profile the imported wcurly groom
separately from the radial curly groom in the cost table.

#### Walking and static friction

I replayed the initial states of the two archived shoulder walk traces, on the same 5 s walk plus its 0.5 s fade
and 1 s at rest. Head and body have the same translation in this case. One trial linearly interpolated the regular
60 Hz samples, the other evaluated the scenario's exact sinusoid at every substep. With both options and eight
substeps, the share of point-substeps in the 10 µm shoulder band went from 53.4% to 54.9% on shoulder guide 136
and 48.6% to 49.4% on combed guide 298. Shoulder points 12–14 ended 11.0, 11.2 and 11.7 mm from their starts
with linear interpolation, and 8.0, 12.7 and 16.6 mm away with the sinusoid. These are two guides under regular
publication. The exact path changes slip in both directions. It does not establish smoother translation as the cure
for the GPU walk. A recorded publication schedule, substep body poses and matching surface velocities would make a
stronger A/B. Keep the user's pull-off criteria and report body-relative slip and support.

For stick churn, a temporary CPU variant skipped repeat friction on points still held and applied only kinetic
friction in cleanup on points originally held but released. The four-substep combed walk replay's last-second peak
went from 31.5 to 29.6 mm/s (stick disabled: 0.2). Doubling the contact-solve budget from three to six alone gave
31.5. On the eight-substep combed turn, the cleanup change gave 11.5 to 0.6 mm/s, still using three solves per
substep. The four-substep case is the one to develop against. Retain each collider's normal and tangential impulse,
carry its stick/slide decision through length correction, and release a tangential hold when its required impulse
exceeds the Coulomb bound. Develop with the pull off so the drape itself supplies the support, then include the
shape spring's diagonal stiffness and moving goal in the same solve. Test passive draping, slope onset and a mirrored
angle–duration release sweep. The GPU groom and the CPU single drape have different wrap and load.
[Daviet's GPU rod/contact solver and stick–slip validation](https://research.nvidia.com/labs/prl/publication/daviet23/)

#### Defaults and S5

The default `HairCoreTests` passed on rerun. The admission-only contact suite failed its directional quarter-turn
checks. With both options the suite also failed the moving-capsule comparison and the hung drape's passive drift
check (1.56 mm over the next 3 s at rest against the 1 mm tolerance). The front-hanging drape kept all ten points
in the walking check yet reported a fastest point of 391 mm/s after the hold. Track both slip and settling independently.
Use full energy and external work for the moving-capsule test. Repeat the simulation-LOD scenario and run the
debug-layer trace drive before promotion. For fold, also add an exactly antiparallel joint and a prestressed equilibrium test.
The twist weight's positional derivative is omitted when the guard is active. The arc bend rows multiply a floored
ratio by the transverse component, so exactly collinear, reversed input can still return two zero residuals. And for
a shift that makes the angle to the rest goal nonzero, the old and new angular forces differ even at the groomed
pose. Measure the full static residual after the inverse. The improved release medians remain valid.

Keep an eight-substep pull-off reference while developing the four-substep contact path. Start S5's grid on stable
guides once single-guide strain and contact work are bounded. Compare grid off/on for inter-guide velocity dispersion,
volume recovery, curl shape and frame cost. An isolated guide and a uniformly translating group are useful controls
for artificial drag. The outstanding 170 mm wcurly p95 release drift is a separate support test, since velocity
damping supplies no static force at rest.
[McAdams et al., *Detail Preserving Continuum Simulation of Straight Hair*](https://mass.math.ucdavis.edu/~jteran/papers/MWSST09.pdf)

The new comparisons above are temporary CPU experiments and analysis of existing GPU traces. No new whole-groom
GPU timing or acceptance run was taken for these variants.

## Curly stretch and root motion (S4d)

Measured 2026-11-29 (step S4d of the simulation rework, on the `rod` solver), from the S4c review above: telemetry for the
strain inside a frame, a bounded stretch correction and selective refinement for curls, the rigid pose interpolated within
a frame instead of each pinned point's chord, a refit of the Yuksel models' head collider, and a test of smoothing the
body's path within a frame on the walk. Every new option is off by default; without them the arithmetic is the same as
before. Raw results and the tools are in the S4d scratch folder (`hairS4d`, durable copy `hair_tools\hairS4d`).

### What changed and why this form

- **Substep-peak strain** (`HAIR_SIM_METRIC_SUBSTEP_STRAIN_MAX`, `hair.sim` metrics `substep_strain_max`; `hair_stress.cs`'s
  `substep_strain_max` per case beside `strain_max`). The rod's simulate pass measures the largest |strain| of a guide's
  segments at the end of every substep (after the last projection), not only at the frame's end. On the CPU,
  `SubstepStats::peakStrain`, `FrameResult::peakStrain` / `endStrain` in [`HairRodCpu.h`](../Plugins/Hair/include/Hair/HairRodCpu.h).
- **Bounded stretch correction** (`hair.sim {rod_stretch_bound}`, `BR_HAIR_ROD_STRETCH_BOUND`, `HAIR_SIM_TEST_STRETCH_BOUND`).
  The exact tridiagonal stretch solve stays; with the option each of its three passes works out its whole correction first
  (kept in the first `float4` of each point's rod scratch, free after the solve), and when that correction would raise the
  guide's largest |strain| from above `HAIR_ROD_STRETCH_BOUND_ABOVE` (0.1%), takes 1/2, 1/4, ... of it down to 1/256, the first
  that does not raise it, or none (`HAIR_ROD_STRETCH_BOUND_HALVINGS` 8 in [`HairRodShared.h`](../Plugins/Hair/include/Hair/HairRodShared.h)).
  This is backtracking by halving, not a line search: it asks only that a pass not make the largest strain worse, as the
  review's CPU trial did. Metrics `stretch_raised`, `stretch_shortened`, `stretch_discarded`. On the CPU, `StretchSolve`'s
  `bound`.
- **Selective refinement** (`hair.sim {rod_refine_substeps, rod_refine_strain}`, `BR_HAIR_ROD_REFINE_SUBSTEPS`,
  `_STRAIN`; `HairSimFrameGPU::refineSubsteps`, `refineStrain`, default 0 = off and 0.1%). The criterion: a stretch pass
  whose full correction raises the guide's largest strain from above `rod_refine_strain` (the bound's test; with the bound
  on, the passes it shortens). From that substep the rest of the frame is taken at a whole multiple of the asked substeps
  (`HairRodRefineFactor`: at 8 asked, 12 or 16 both give 16; at 4, 12 gives 12 and 16 gives 16), so every substep stays the
  same share of the frame and the switch needs no other change; the guide starts the next `HAIR_ROD_REFINE_HOLD_FRAMES` (30)
  frames refined (row 0's `scratch0`). A first criterion, the frame's substep-peak strain refining the next frames, was
  tried on the CPU and dropped (below: it reacts a frame after the blow-up). Metrics `refined_guides`, `added_substeps`.
- **The rigid pose within a frame** (`hair.sim {rod_pose_path}`, `BR_HAIR_ROD_POSE_PATH`, `HAIR_SIM_TEST_POSE_PATH`). Before,
  every point the root's frame places went from its frame-start position to its frame-end one on a straight line,
  `lerp(previousPosition, rigid, frameShare)`; under a turn that chord cuts inside the head. Now the transform the hair
  follows (the entity's, or its attach bone's) and the body's are each a pose (`HairRodPose`: rotation, uniform scale,
  translation; `HairPoseOf` in `hairSimulate.hlsl` from the frame's two model matrices, the previous one with the root
  shift), interpolated per substep (`HairRodPoseLerp`: normalized lerp of the rotation the short way, the frames' own
  `substepRoot` rule, lerp of translation and scale), and every consumer takes it:
  - the pins (points 0 and 1): each frame-start position carried by the pose from the frame's start to the substep's, the
    frame-end one likewise from its end, blended by the substep's share (`HairRodPosePoint`: under a rigid attachment the
    two are the same point; under skinning that also deforms, the blend goes from one to the other);
  - the shape pull's goal, the same way from `previousRigid + rootShift` and `rigid`;
  - the colliders: each axis end placed by its frame's pose at the substep (kept as both ends of `HairColliderMotion`, so
    every reader's `lerp(a0, a1, frameShare)` returns it exactly; the tunnel count takes the last substep's pose);
  - the colliders' material points for friction and static friction (`HairColliderSurfaceStep`): the substep's motion
    of the pose (`HairRodPoseCarry` from this substep's pose back to the last one's), not the frame's linear change over the
    substep count.
  Unchanged, with the reason: the velocity clamp is relative to the root's actual step (point 0's move in the substep), so
  it follows the new path by itself; the inertia scaling (`carried`) is zero at the default `inertia_scale` 1 and keeps the
  linear share; the material frames' root rotation (`substepRoot`) was already the interpolated pose; the wind's time and the
  frame's end state (`rigid`, `previousRigid`) are as before. A frame whose transform does not turn (its 3x3 part unchanged)
  keeps the chord and the old arithmetic, so non-rotating motion is bit-identical; skipped publications are one frame of
  twice the time between the two poses, repeats a frame of none (as before). The CPU reference already interpolated the
  root's pose in `Frame`; `RodSettings::chordPath` reproduces the shader's old chord there, for comparisons.
- **Smoothed translation** (`hair.sim {rod_smooth_path}`, with `rod_pose_path` and `follow_publication`; the walk test only).
  The translation within a frame becomes a cubic Hermite whose velocity at the start is the last frame's chord velocity
  and at the end this frame's (`HairRodSmoothTranslation`): the velocity is continuous across frames where the linear path
  steps. The pose before the frame's start comes from two new rows a groom of `Hair.SimPrevious` (`HairInstanceGPU::pathPreviousRow`:
  the entity's and the body's model before the frame's previous one, with the simulated seconds between them in `[0][3]`),
  which `TrackPublication` keeps from the actual publication schedule (the last frame each entity moved in, and how long
  that frame simulated). The material points move along the same path, so the contact's surface velocity matches it.
- **The head collider of the Yuksel models** (`hair_stress.cs`'s `ModelFit`, `fit_pins.py` in the step's tools): see below.
- Tests: [`HairRodStretchTests.cpp`](../Plugins/Hair/tests/HairRodStretchTests.cpp) (`HAIR_ROD_S4D_ONLY=1`). Replay:
  `HAIR_ROD_REPLAY_BOUND`, `_REFINE` (substeps a 1/60 s), `_REFINE_STRAIN`, `_REFINE_MODE`, `_CHORD`, `_TURN=<degrees>,<seconds>,<stride>`
  (hair_stress.cs's turn in frames of `stride` / 60 s: a publication that delivers every stride-th pose), `_FRAMES` (a line a
  frame), `_PHASES=<n>` (the largest strain after each phase of the first n substeps).

### Curly stretch on the CPU: where the strain comes from, the bound and refinement

The three `wcurly` guides the S4c traces hold (3279 and 1330 from the gate configuration with admission and the fold-aware
bend, 3629 without), each released from rest on its groomed shape and shaken as the review did (40 degrees, 3 Hz, 2.25
cycles, `HAIR_ROD_REPLAY_SHAKE`, adaptive substeps on top of the minimum), the largest |strain| over the shake at the frames'
ends and at the substeps' ends (`cpu_matrix.ps1` in the step's tools; refinement to 12 or 16 is the in-frame criterion above):

| guide | minimum substeps | as built: frame ends / substep ends | bounded | refinement alone (to 12 / 16) | bounded and refinement (to 12 / 16) |
|---|---:|---|---|---|---|
| 3279 | 4 | 2,141% / 4,374% | 781% / 2,157% | 3,485% / 5,776%; 1,888% / 4,912% | 0.014% / 39.4%; 0.012% / 39.4% |
| 3279 | 8 | 2,027% / 2,747% | **0.010% / 14.3%** | 2,606% / 4,789% (both 16) | 0.011% / 14.3% |
| 3279 | 12 | **0.013% / 0.040%** | 0.012% / 3.95% | | |
| 3279 | 16 | 0.016% / 0.022% | 0.011% / 1.04% | | |
| 3629 | 4 | 9.0% / 41% | 4.9% / 41% | 0.006% / 41% | 0.003% / 41% |
| 3629 | 8 | 131% / 149% | 7.5% / 21% | 51% / 54% | 0.050% / 21% |
| 3629 | 12 | 0.007% / 0.007% | 0.003% / 0.004% | | |
| 1330 | 4 | 1,617% / 1,852% (64 substeps, 73 m/s after) | 80% / 119% | 1,860% / 1,860%; 1,540% / 1,549% | 0.005% / 87%; 80% / 99% |
| 1330 | 8 | 2,006% / 2,134% (106 m/s after) | 64% / 186% | 1,595% (both) | 0.026% / 52% |
| 1330 | 12 | 0.008% / 0.009% | 0.004% / 0.005% | | |

This reproduces the review's rows (3279 at 8: 2,027 / 2,747% as built, 0.010 / 14.3% bounded, against 0.016 / 14.32%; at 12
the original's better substep peak, 0.040% against 3.95%) and extends them:

- **Every blow-up starts in the shake's first frame**, from rest (`HAIR_ROD_REPLAY_FRAMES`, `_PHASES`): on 3279 at 8 substeps
  the first substep's first stretch pass takes the guide's largest strain from 20% to 149%, the next substep's integration
  carries that correction's velocity to 131%, and by the frame's end it is 2,027%. The segment is always the same one:
  guide 3279's segments are 3.48, 3.76, **0.34**, 3.69 mm from the root (the builder resamples at equal arc length; a chord
  of 0.34 mm out of 3.7 mm of arc is a hairpin in the source curl), and the passes' corrections of the long segments beside it
  run across it. At 12 substeps the same pass takes 8.6% to 41% and the next two bring it back to 0.04%. The CPU test
  reproduces this in isolation: a curl folded into hairpins (3.5 mm segments joined by 0.34 mm ones), the long segments 10 /
  20 / 40% long, has its largest strain raised by the first full pass to 84 / 225 / 526%, ends three passes at 1.8 / 39 /
  173%; bounded, 7.3 / 14.4 / 31.8%.
- **The bound stops the blow-ups at 4 and 8 substeps but costs accuracy where the passes would have recovered:** a pass that
  overshoots and is then corrected by the next is cut short, so at 12 and 16 substeps the bounded substep peak is higher
  (3.95 and 1.04% against 0.040 and 0.022% on 3279) and the frame-end strain is the same. The review's reading is right.
- **Refinement alone does not help**, with either criterion: by the time a substep's strain or a raising pass shows the
  problem, the curl has already been thrown (the first frame's first substeps), and more, shorter substeps from there do not
  bring it back (1330 stays at 64 substeps and 70 to 100 m/s). The first criterion tried, the frame's substep-peak strain
  refining the next frames, was worse (it reacts a frame later); it is kept on the CPU only as `refineMode` 1.
- **Bounded and refined together are the best at 4 and 8 substeps** (frame-end strain 0.003 to 0.05%, settled), with
  substep peaks of 14 to 87% left in the first frame. Fixed 12 or 16 substeps without the bound remain the cleanest single
  guides (substep peaks under 0.05%).
- After the shake the guides settle (0.4 to 6 mm/s over the last second of 4 s) in every configuration that did not blow up,
  except 3629 bounded and refined at 8 (246 mm/s, its fastest point swinging; bounded alone 1.0 mm/s).

### Curly stretch on the GPU

Imported `wcurly` with the body, the gate configuration (`B8xIbaf`: the pull off, `rod_stick`, `b_t` 1, exact rows, the
inverse stiffened to its bounds, admission, the fold-aware bend), the cases `shake_hard`, `puff`, `turn` and `wind_gust`,
one run each, S4a's head fit (this matrix ran before the refit below); strain at frame ends / at substep ends, the
fastest point in the rest window, stretch passes the bound shortened (per case run), refinement's added substeps (per
case run); every row lingers on all four cases (`wcurly_matrix.md` in the step's tools):

| substeps | configuration | strain max %: frame ends / substep ends | rest speed max m/s | passes shortened | substeps added | substeps max |
|---:|---|---|---:|---:|---:|---:|
| 4 | as built | 8,050 / 8,050 | 81.5 | | | 64 |
| 4 | bounded | 3,110 / 3,260 | 1.38 | 10,180 | | 64 |
| 4 | refined to 12 / 16 | 4,540 / 6,390; 4,640 / 5,090 | 82.3; 83.6 | | 104,966; 192,790 | 64 |
| 4 | bounded and refined to 12 / 16 | 1,590 / 2,300; 277 / 2,140 | 1.74; 1.60 | 2,969; 1,235 | 190,971; 180,658 | 64 |
| 8 | as built | 5,990 / 9,790 | 66.5 | | | 64 |
| 8 | bounded | 915 / 5,390 | 0.97 | 1,381 | | 64 |
| 8 | refined to 16 | 3,340 / 5,090 | 61.9 | | 5,236 | 64 |
| 8 | bounded and refined to 16 | 151 / 2,300 | 0.98 | 1,317 | 27,145 | 54 |
| 12 | as built | 4,170 / 4,170 | 49.4 | | | 64 |
| 12 | bounded | 2,240 / 2,240 | 1.14 | 217 | | 64 |
| 16 | as built | 4,290 / 4,290 | 43.7 | | | 64 |
| 16 | bounded | 71 / 1,250 | 1.13 | 230 | | 32 |

- **On the GPU 12 and 16 substeps do not clean up the curls.** The CPU's single guides were clean at 12; the GPU groom (4,096
  guides) has guides that blow up in `shake_hard` and `turn` at every substep count without the bound (44 to 82 m/s).
- **The bound takes out every blow-up at every substep count**: the fastest point after the motion goes from 44-82 m/s to
  1.0-1.4 m/s, the frame-end strain is lower everywhere, by 2 to 60 times; the substep peaks stay in the thousands of percent
  for a few guides at 4 to 12 substeps.
- **Refinement alone does nothing on the GPU either**, and its test fires constantly once a guide has blown up (millions of
  raised passes a case). Bounded and refined lowers the frame-end strain further (4 substeps: 3,110 to 277%; 8: 915 to 151%)
  but leaves the rest speed and the substep peaks where the bound alone leaves them, for 180,000 to 190,000 added guide
  substeps a case at 4 and 27,000 at 8. Refinement is not proposed.
- **The remaining `wcurly` lingering is not stretch, and not motion.** With the bound, `puff`, `nudge`, `shrug`, `wind_*` end
  with strain at 0.3 to 3% and the fastest point at 0.75 to 1.0 m/s, and the groom never comes to rest before any case
  starts either: after its release at load the fastest point is at 1.5 m/s (mean 0.4 mm/s, so a handful of guides), the
  same with and without the new options and with either head fit (0.8 to 1.1 m/s with S4a's), and with the default pull at
  13.8 m/s. So it is the release of `wcurly`'s rest state: a few guides do not come to rest on their own, which guides and
  why was not found in this step (no trace was taken of them); it belongs with S5's static-support experiment.

### The rigid pose within a frame

**The review's mechanism is confirmed.** On the CPU (`HairRodStretchTests.cpp`): pins on a head that turns 45 or 90 degrees in
one frame while it moves 2 cm, a sphere about a centre 1 cm off the turn's axis turning with it: on the pose path a pin's
gap to the sphere and the distance between the two pins change by at most 4.5e-8 and 2.2e-8 m over the frame's substeps; on
the chord the gap changes by 4.8 mm (45 degrees) and 17.9 mm (90), the pins' distance by 0.23 and 0.86 mm, whatever the
substep count. Without a turn the pose path is the chord to 1.2e-7 m.

Guide 1674 (S4c's `turn` trace, its meta), released from rest and turned as `hair_stress.cs`'s `turn` turns (180 degrees in
0.4 s) with S4a's head fit, 8 substeps a 1/60 s (`HAIR_ROD_REPLAY_TURN`, `cpu_1674_turn.txt`):

| publication | path | strain max: frame ends / substep ends | pins' deepest inside the head plus margin | fastest point 2 s later |
|---|---|---|---:|---:|
| every 4th pose (about 47 degrees a frame at the turn's fastest) | chord (the shader before) | 17.5% / 241.6% | 10.15 mm | 1,162 mm/s |
| every 4th pose | pose path | 0.31% / 0.59% | 4.41 mm | 9.5 mm/s |
| every pose (12 degrees a frame) | chord | 0.63% / 4.28% | 4.81 mm | 3.8 mm/s |
| every pose | pose path | 0.59% / 0.64% | 4.41 mm | 9.0 mm/s |

The 4.41 mm that is left is the head fit (this guide's root starts inside the collider), which the refit below removes.

**On the GPU, the defaults with the pose path** (the default pull, `rod`, 4 substeps): the regression passes every hair
scenario with and without it (`regress_s4d.out`, `regress_s4dP.out`: `hair_single` 23, both `hair_lod_sweep` 462, `hair_sim`
67, `hair_sim_lod` 101, `hair_crowd` 500 and 495, `hair_stress` 41), and the default suite (radial grooms, B1's six cases,
3 runs each) is unchanged where it does not turn and better where it does:

| radial groom, 18 case runs | lingering | strain max %: frame ends / substep ends, defaults | with the pose path |
|---|---|---|---|
| straight | 0 / 0 | 6.17 / 9.42 | 7.16 / 9.90 |
| wavy | 0 / 0 | 8.0 / 8.0 | 4.86 / 5.18 |
| curly | 0 / 0 | 3.6 / **15.8** | 3.6 / **4.4** |

(straight's frame-end maximum is one `shake_hard` frame either way; the spread between runs is larger than the change.)
The acceptance grooms with the default pull, one run each: lingering combed 0 / 0, shoulder 3 / 3 (the shoulder drape's
`shake_hard` and `sharp_right` with both, `turn` without and `walk` with: 1.4 to 1.8 m/s), wstraight 0 / 0; end states within
two guides of each other. Imported `wcurly` with the default pull lingers in every case with and without (it never settles at rest
either, 13.8 m/s, below).

### Refitting the Yuksel models' head

`fit_pins.py` (in the step's tools) places each model as `hair_stress.cs` does, resamples every strand as `ResampleStrand`
does (65 points for `wcurly`, 33 for `wstraight`), and measures its two pinned points against the head sphere plus the 2 mm
margin, at the home pose. The roots lie 75 to 90 mm from the fitted centre (median 90): a sphere is a poor scalp.

| model, head radius | roots (point 0) inside | points 1 inside (deepest) | free points inside | free points within 2 mm outside (supported) |
|---|---:|---:|---:|---:|
| `wcurly`, S4a's 77.98 mm (0.4332 mesh) | 4,999 of 50,000 | **819** (2.10 mm) | 1,806 | 3,500 |
| `wcurly`, refit 75.77 mm (0.4210) | 2,391 | **0** | 593 | 1,044 |
| `wcurly`, every pin outside, 73.29 mm | 0 | 0 | 124 | 354 |
| `wstraight`, S4a's 79.29 mm (0.4405) | 4,998 | **622** (2.64 mm) | 2,268 | 6,875 |
| `wstraight`, refit 76.55 mm (0.4253) | 2,529 | **0** | 163 | 1,023 |
| `wstraight`, every pin outside, 72.89 mm | 0 | 0 | 1 | 24 |

The refit (now `hair_stress.cs`'s default; `HAIR_STRESS_HEAD_FIT=s4a` gives the old one) is the largest sphere every point 1
is outside of, less 0.1 mm: point 0 is never projected (both ends of segment 0 are pinned), so only point 1 can force a
conflict, and with it outside point 2 can always reach the surface. The roots that stay inside are those of drawn strands
only. The cost is support: the scalp under the hair is 2.2 to 2.7 mm further in, and the free points the head carries (within
2 mm of it) fall by 70 to 85%; making every pin outside would take 5 to 6 mm off and almost all of the support. A head
mesh (S8) is the real fix. With the refit, `wcurly` still never settles at rest (1.5 m/s, as with the old fit's 0.8 to 1.1),
so the roots inside the head were not its lingering's cause.

### On the GPU: the gate configuration and the default pull with the new options

The refit head (above) in every run below. "New" is the pose path and the bounded stretch together (refinement left out:
above). Lingering is the fastest point above 50 mm/s in the rest window; end states of the guides that moved more than
5 mm: resting / hanging / floating / penetrating (`item5_table.md` and `gate_table.md` in the step's tools):

| configuration, grooms | case runs lingering | rest speed max mm/s | strain max %: frame ends / substep ends | moved guides' end states | release drift median mm |
|---|---|---|---|---|---|
| gate, `combed` / `shoulder` / `wstraight`, 12 cases and the drape, 2 runs | 1 / 4 / 0 of 24 (`sharp_right`; `bob`, `shrug` twice, `turn`) | 677 / 641 / 11 | 0.48 / 1.54 / 2.09; substep 0.70 / 1.70 / 2.26 | 3,738: 3,562 / 176 / 0 / 0; 18,808: 17,822 / 936 / 50 / 0; none moved | 0.05 / 0.50 / 0.00 |
| gate + new, the same | **0 / 0 / 0 of 24** | 40 / 40 / 4.7 | 0.52 / 0.51 / 2.09; substep 1.55 / 2.08 / 2.26 | 3,896: 3,717 / 179 / 0 / 0; 18,731: 17,762 / 920 / 49 / 0; none | 0.05 / 0.50 / 0.00 |
| default pull, the same, 1 run | 0 / 3 / 0 of 12 | 9 / 1,434 / 0.9 | 1.48 / 2.46 / 3.62 | 176; 2,924 (26 floating); none | 0.02 / 1.85 / 0.02 |
| default pull + pose path | 0 / 3 / 0 of 12 | 9 / 1,771 / 0.9 | 1.48 / 2.31 / 4.53 | 178; 2,924 (26 floating); none | the same |
| gate, `wcurly`, 12 cases | 12 of 12 | 71,337 | 6,730 / 11,500 | 12,747: 5,679 / 2,548 / 4,520 / 0 | 0.07 |
| gate + new, `wcurly` | 12 of 12 | **1,000** | **419 / 896** | 12,183: 5,580 / 2,246 / 4,357 / 0 | 0.06 |
| default pull, `wcurly` / + pose path | 12 / 12 of 12 | 18,533 / 20,272 | 15,500 either | 999 / 991 | 0.07 |
| gate, radial grooms (straight / wavy / curly), B1's 6 cases | 0 / 1 / 4 of 6 | 8 / 53 / 97 | 0.46 / 4.0 / 0.69; substep 0.63 / 4.2 / 6.0 | floating 117 / 536 / 8,906 | |
| gate + new, radial grooms | 0 / 2 / 5 of 6 | 9 / 77 / 212 | 0.16 / 3.8 / 0.23; substep 0.77 / 5.0 / 9.6 | floating 118 / 517 / 8,897 | |

- **The acceptance grooms settle in every case run with the new options** (0 of 72, the fastest rest point 40 mm/s) against 5
  of 72 for the gate as it was (the run that straddled a shader re-stage, `_g`, 4 of 72, is not used). Of the reference's
  lingering runs only `turn` and `sharp_right` turn the head; on the others (`bob`, `shrug`, and `_g`'s `drop`, `nudge`) the
  new options do the same arithmetic as without (the head does not turn and the bound never acted on these grooms: no pass
  raised the strain), so those differences are the run-to-run spread of the publication schedule, and the evidence for the
  pose path here is the turning cases only. No moved guide ends penetrating; end states and release drift are unchanged.
- **The default pull with the pose path** is the defaults' behaviour: the same lingering (the `shoulder` drape, as S4c), the
  same end states, the default suite above. It is not worse anywhere measured; the `curly` substep peak is 3.6 times
  lower.
- **`wcurly`**: the new options take out the blow-ups (71 m/s and 6,730% to 1.0 m/s and 419%) but not the lingering, which
  is the rest-state release noted above (1.5 m/s before any case with the gate configuration, 13.8 m/s with the default pull).
- **The radial grooms with the pull off** are S4c's unsupported grooms (most moved curly guides end floating): neither better
  nor worse with the new options within one run each (curly 4 to 5 of 6, wavy 1 to 2); the bound did not act on them.
- Measured, not judged: the walk keeps 55 to 66% of the shoulder points, the shrug 60 to 77%, the sharp turn 37 to 65%, with
  and without (S4c: 52 to 66 / 63 to 77 / 39 to 60%).

### Walking with a smoother body path (a test)

The gate configuration on the two body grooms, the `walk` case, with the shoulder trace (`HAIR_STRESS_TRACE_SHOULDER=walk`:
the guide with the most points on the shoulders, `walk_band.py` in the step's tools) and the end states, under the actual
publication schedule (`follow_publication`: about 150 repeats and 90 skips in each walk): as built (3 runs), with the pose
path (3 runs; a walk does not turn, so its path is the same chord and this is a repeat of the first), and with the
smoothed translation (2 runs: the body's and the head's velocity continuous across frames, the material points moving with
them). Shoulder band: the share of point-substeps of the traced guide's shoulder points in the 10 um contact band; slip:
their net displacement relative to the body over the walk; kept: the points of the whole groom on the shoulders within 1 cm
of where they lay:

| configuration | `shoulder` guide 136: band / net slip mm | `combed` guide 298: band / net slip mm | kept on the shoulders, `shoulder` / `combed` | moved guides' end states |
|---|---|---|---|---|
| as built | 45.6 to 54.8% / 25 to 31 | 37.5 to 37.9% / 14 to 45 | 622 to 634 of 943 / 27 to 34 of 62 | all resting or hanging, 2 floating |
| pose path (the same path) | 42.9 to 56.8% / 27 to 30 | 38.6 to 54.8% / 18 to 26 | 618 to 622 / 28 to 38 | the same |
| smoothed translation | 48.8 to 51.8% / 25 to 27 | 38.0 to 39.4% / 4.5 to 22 | 620 to 622 / 32 to 37 | the same, none penetrating |

Smoothing the body's path within the frame changes none of these beyond the spread between runs of the same
configuration, as the review's CPU trial found (53.4 to 54.9% and 48.6 to 49.4%). The walk's slide is not the frame-wise
velocity steps of the colliders, or not only them; the S4c reading that it was is not supported. The guide traced on the
`shoulder` groom is held at 58 to 64% of the substeps and slides at 55 to 63% (it is held at a substep's start and slides in
its solve), which points at S4e's stick and slide, not the path. `rod_smooth_path` stays a test option.

(A first set of smoothed runs was invalid and is not in the table: the pose path left the pins a rounding off their root
frame at the frame's end, and `hair_stress.cs` finds a guide's rows by its pins sitting exactly on it. The pose path now puts
them on it exactly at the last substep, as the chord did.)

### Cost

`Hair::Simulate`, statistical profiler, every guide simulated, the display kept awake, one launch a configuration with the
three radial grooms and imported `wcurly` (`stress_cost.py`; the body colliders on for all four, so the radial figures are
not comparable with S4c's table, which had no body), ms, rest / shaking / gusts:

| configuration | straight | wavy | curly | `wcurly` (imported) |
|---|---|---|---|---|
| the defaults | 1.64 / 3.25 / 1.89 | 4.41 / 8.30 / 5.64 | 8.76 / 12.81 / 12.46 | 24.6 / 27.7 / 25.8 |
| the defaults with the pose path | 1.64 / 3.47 / 1.89 | 4.41 / 8.24 / 5.63 | 8.74 / 13.35 / 12.54 | 24.1 / 30.0 / 27.0 |
| the gate (`B8xIbaf`) | 4.23 / 4.01 / 4.55 | 10.92 / 11.41 / 13.59 | 27.5 / 22.2 / 30.1 | **129.2 / 68.4 / 125.2** |
| the gate with the pose path and the bound | 4.41 / 4.87 / 4.81 | 11.72 / 12.31 / 14.43 | 30.0 / 24.6 / 33.1 | **31.0 / 31.0 / 31.1** |

- The pose path costs nothing measurable at rest or in gusts (it does nothing there) and 0 to 8% shaking.
- The bound with the pose path costs 4 to 12% with the pull off at 8 substeps (21% on straight shaking): the bound's two
  strain sweeps a stretch pass, whether or not it acts, and the pose path's share while the head turns.
- **Imported `wcurly` at the gate configuration costs 125 to 129 ms**, not the radial curly groom's 27 to 30: its blown-up guides
  run at 64 substeps. With the bound it is 31 ms (and the defaults 24.6 to 27.7 ms, the pull's blow-ups at rest included).
- The substep-peak strain metric is computed in every rod frame (one sweep a substep). It was not timed on its own (no
  build without it); against S4c's table it cannot be separated from the body colliders added here.

### Scenarios and checks

- `HairCoreTests` passes (ctest `-R HairCore`, `ctest_final.txt`), with `HairRodStretchTests.cpp` (`HAIR_ROD_S4D_ONLY=1`).
- The regression with the defaults passes every hair scenario (`regress_s4d.out`, above), and with the pose path
  (`regress_s4dP.out`); `hair_sim_lod` passed in all three runs taken (no failure of R2's flake was seen; the five-run flake
  rates were not taken: no default arithmetic changed, and the runs were dropped for time).
- `hair_stress.cs`: `substep_strain_max`, `stretch_raised`, `stretch_shortened`, `stretch_discarded`, `refined_guide_frames`,
  `added_substeps` per case; the Yuksel models' refit head (`HAIR_STRESS_HEAD_FIT=s4a` for S4a's).
- A trap fixed in this step: a shader's include of a shared header straight from `hairSimulate.hlsl` (compiled from memory)
  cannot find that header's own includes at run time, though `check_shaders.sh` (with `-I .`) compiles it; include shared
  headers through a file in `HairShaders/` (here, after `hairRod.hlsli`).
- Not done: the debug-layer drive (no pass or binding changed; `Hair.SimPrevious` grew to four rows an instance).

### What is still open, and proposals

1. **Defaults unchanged.** Proposed: **`rod_pose_path` on** (a correctness fix: the same arithmetic without a turn, the
   regression and the default suite green, curly substep peaks 3.6 times lower, no cost at rest, 0 to 8% shaking) and
   **`rod_stretch_bound` on wherever the pull is off or curls are simulated** (it takes out every curl blow-up seen at 4 to 16
   substeps and cuts imported `wcurly`'s cost by 4 times; it costs 4 to 12% (21% on one case) and, at 12 and 16 substeps, raises substep peaks
   that the unbounded passes would have recovered). Refinement and the smoothed path stay test options.
2. **`wcurly` does not settle at rest** (a few guides, 1.5 m/s with the pull off, 13.8 m/s with the default pull, before any
   motion, with either head fit). Next: trace the fastest guide at rest (`hair.trace` auto mode at load) and replay it; with
   the default pull it is the pull fighting something (S4c's fold step limit at 8 substeps is the first suspect).
3. The bound leaves the first frames' substep peaks (14 to 2,000%) where a hairpin's short segment is crossed by its
   neighbours' corrections. A stretch solve that knows the hairpin (a Gauss-Seidel sweep or a step limit where adjacent
   segments are nearly antiparallel, as S4c proposed) or resampling the source curls without sub-millimetre chords at build
   would address the cause; neither was tried.
4. The refit head loses 70 to 85% of the support near the scalp; a head mesh (S8) is the fix.
5. For S4e: the walk's slide is not the frame-wise velocity steps; the traced shoulder guide is held and then slides in its
   solve in most substeps (58 to 64% held, 55 to 63% sliding): that is the stick and slide churn S4e is to replace.
6. For S5: the gate's remaining lingering after this step is none on the acceptance grooms (0 of 72); release drift medians
   0.05 / 0.50 / 0.00 mm unchanged; `wcurly`'s rest release (2 above) is the static-support experiment's first case.

## Friction through the solve (S4e)

Measured 2026-11-29 (step S4e of the simulation rework, on the `rod` solver): first several demo instances at once for
correctness runs, then the user's direction to take the best-quality defaults and delete the paths that were simply worse
(item 0b), then friction carried through the rod's solve and its stretch passes as an option. Raw results and the tools are
in the S4e scratch folder (`hairS4e`, durable copy `hair_tools\hairS4e`).

### Several demo instances at once

The runner (`run.ps1` in the step's tools; `stress2.ps1` and `m4.ps1` take `-Slot`) has slots. `-Slot 0`, the default, is a
**solo** run: it takes `demo.lock` in the scratchpad, then waits until no slot is held and no `BasicRenderer*.exe` is alive.
`-Slot k` (1 to 3) takes `demo_slot<k>.lock`, waiting while another run holds it or a solo run holds `demo.lock`, and runs its
own copy of the demo, `BasicRenderer_hair_s<k>.exe` (copied from `BasicRenderer_hair.exe` when that is newer), waiting for
that copy only. Results, logs and the per-run `.cmd` are per run name, and `--script-fixed-dt` fixes each instance's frame
time. `vram.ps1` samples the card's use and each instance's dedicated memory every 2 s; `mi_compare.py` compares two runs case
by case.

The same configuration (the defaults, the acceptance grooms with the body, `wind_steady`, `wind_gust`, `puff`, `shake_hard`)
run solo, then twice at once, then solo again (`mi\`):

| | solo 1 | solo 2 | pair A | pair B |
|---|---|---|---|---|
| wall seconds | 139 | 133 | 216 | 236 |
| air-driven cases (9 groom-case runs): fastest rest point, strain max | the same to three figures in all four runs | | | |
| `shake_hard` (3 grooms), fields differing from solo 1 | | 40 to 57 of 99 | 42 to 58 | 42 to 52 |

- **Two instances give the solo results.** The air-driven cases agree to three figures between all four runs; what differs
  (a rest window one or two frames longer, contact re-solve counts within 1%) differs as much between the two solo runs. The
  head-driven `shake_hard` differs between the two solo runs as much as between solo and pair: it follows the publication
  schedule (`follow_publication`), which is not deterministic run to run (B1). So "the same counts" holds for what is
  deterministic solo; the publication-driven cases are within their solo spread.
- **GPU memory: 4.1 GB a demo instance** (the renderer's frame graph, 2.5 to 2.9 GB placed, the CLod frontiers and the hair
  buffers), 5.5 GB on the card with one, 9.5 GB with two, of 12.2 GB. Two at once gain about 1.2 times the throughput of two
  in a row (they share the GPU).
- **Three do not fit.** `HAIR_STRESS_LEAN=1` (new: shadows, GTAO, bloom, SSR, IBL, texture streaming and occlusion culling
  off through settings) leaves an instance at 4,150 MB: the memory is allocated whatever those features do. Three at once
  reached 11.6 GB of 12.2 and Windows began taking dedicated memory from the instances (3.1 to 3.5 GB each); the third was
  stopped. Cutting it would need a renderer setting for its frame-graph and CLod capacities, a core change outside this step.
- **Rule:** at most two instances for correctness runs; cost and anything sensitive to wall-clock time solo.

### New defaults, and the paths deleted (item 0b, user direction 2026-11-29)

"Take the best-quality defaults now, and remove old paths that are simply worse and offer little or no performance
advantage." What the rod now always does, and what went:

- **The arc bend rows are the only bend rows** (`HairMakeRodRows` is `HairMakeBendRowFold`'s rows with the small twist guard).
  Deleted: the Gauss-Newton `|s| sin(theta)` rows and their exact form (`HairMakeBendRowExact`, `HairMakeBendRowFrom`,
  `HairMakeRodRowsExact`, `hair.sim rod_exact_bend`, `HAIR_SIM_TEST_EXACT_BEND`), the 0.25 twist guard (`HAIR_ROD_FOLD_GUARD`), the
  frames' load of the old energy, `rod_fold` and `HAIR_SIM_TEST_FOLD`. The arc rows are the exact gradient of their energy, so
  they subsume `rod_exact_bend`. The rest walk (`SolveRodRest`) and the inverse take the same rows (at the groomed shape they
  are the old rows to rounding).
- **Contact admission always** (`rod_admit`, `HAIR_SIM_TEST_ADMIT` gone).
- **The rigid pose path always**, for every solver (`rod_pose_path`, `HAIR_SIM_TEST_POSE_PATH` and the chord branch gone; a frame
  that does not turn still takes the chord, which is the same path).
- **The smoothed path deleted** (`rod_smooth_path`, `HairRodSmoothTranslation`, `HairInstanceGPU::pathPreviousRow` (now a pad),
  `Hair.SimPrevious`'s two path rows an instance, and their bookkeeping in `TrackPublication`): it had no effect (S4d).
- **The bounded stretch correction always** (`rod_stretch_bound`, `HAIR_SIM_TEST_STRETCH_BOUND` gone). The question was whether to
  bound only below 12 substeps, where the CPU's single guides were clean without it. On the GPU groom the bound took out every
  blow-up at 12 and 16 substeps too (`wcurly`: 49 and 44 m/s to 1.1 m/s; strain 4,290% to 71% at 16), and the default pull runs at
  4 substeps; a raised substep peak on a clean guide (0.04% to 3.95% on 3279 at 12) is the price. CPU: `RodSettings::stretchBound`
  defaults true, false only for comparisons.
- **The default rest state is the inverse without colliders, stiffened to its bounds**, applied at load to every groom
  (`HairRuntime`'s load; `rod_stiffen_scale` is its metres a groom-space unit): the walk, its rest moves held at their bounds and
  the rows stiffened until they fit, since the capped walk is not an equilibrium. `hair.load {rod_rest: "walk"}` keeps the plain
  walk for comparisons; `rod_inverse` (with colliders) works as before. The CPU tests of the rest state use it too
  (`HairRodTests.cpp`'s `GuidesOf`; `HAIR_ROD_REST_WALK=1` for the walk): curly hair two seconds at rest 0.12 mm and 2.8 mm/s.
- **Selective refinement deleted** (below: one combined `wcurly` run; it lowers strain, not lingering).
- **`b_t` 1 was not made the default.** At `GJ / EI` 0.075 the frames' Newton steps stop converging on a strand pulled out of
  shape: the twist step's energy slope after eight steps is 74% / 1.0% / 96% of its start on the straight / wavy / curly test
  guides (1.4% / 0.1% / 0.008% at the default `b_t`), and the contact suite's twist-convergence checks fail. The frames' solve needs
  work (a damped or line-searched step) before the softer twist can be the default. `b_t` stays 0 (= `b`).
- Left as they were: `rod_stick` (below), the shape pull, the `cosserat` and `current` solvers, and `RodStabilityCheck` (off, a
  load-time tool; it is worth keeping only as a diagnostic: the inverse's stiffening to bounds is what the default uses).

**Tests that pinned the old behaviour, and why they changed** (all in `tests/`):
- `HairRodPhysicsTests.cpp`: step S0's finite-difference checks of the Gauss-Newton rows and their frame load removed (the
  rows are gone; `FoldDerivativeChecks` checks the solve's rows); the whole-strand gradient check runs on the arc rows only; the
  replay's variants 20, 22 to 24 (the deleted options) are skipped and it reads `HAIR_SIM_TEST_FRICTION_SOLVE` from a trace.
- `HairRodRestTests.cpp`: the energy fixture runs the arc rows only.
- `HairRodLingerTests.cpp`: admission's reference without it is the same run with one solve a substep (admission has no next
  solve); the fold tests check the arc energy's result (the old energy's comparison went with it).
- `HairRodTests.cpp`: the twist minimizer's energy is the arc energy with the fold weight; the walk's linear balance at the
  groomed shape is checked to 2e-3 g, not 1e-3 g (curly hair's 13% rest moves: 1.3e-3 g; the run at rest is the real check).
- `HairRodStretchTests.cpp`: the smoothed path's test removed.
- `HairRodContactTests.cpp`: the drapes run with friction through the solve (below; `HAIR_ROD_TEST_OLD_STICK=1` for S3's
  static friction); the quarter-turn checks gave way to the mirrored sweep (`TestReleaseSweep`; the mirror check stays); the
  moving capsule's energy includes the elastic energy and its "below the frictionless run" comparison is reported, not checked
  (two different trajectories); the crease's "on both surfaces" is not checked with static friction; the along-shoulder strand
  without friction must lie 5 mm from the friction-held one, not 1 cm (its patch ends now slip where their elastic demand is
  beyond the cone, which S3's re-stick held).

### Friction through the solve: the mechanism

On the CPU replays of S4c's four-substep `combed` traces (30 traces, the gate with admission and the fold-aware bend; all
replay the GPU to 1.6e-6 m over 64 substeps) every one lingers at 29 to 31 mm/s with `rod_stick`, 1.43 solves a substep and
about 410 slides in 4 s, and settles at 0.2 mm/s with S1's friction. The traced guide has one point on the scalp, point 2,
next to the kinematic root. Three things were wrong, each found in the replay:

1. **Two friction tests that disagree.** The solve lets a held point slide when the impulse that holds it (the slide its
   holding took back, and the rows' push along the surface) is beyond `mu_s` times its normal impulse. After that solve the
   cleanup's Coulomb friction (`HairRodFrictionMove`) tests the point's realized slide, a displacement, against the same bound;
   next to a stiff root the displacement is tiny, so the cleanup stuck it back. Every substep: hold, slide, re-solve, re-stick.
   The rest of the guide was solved for a slide that did not happen, and the stretch passes then kicked point 3 (the 31 mm/s).
2. **Rows that cannot be satisfied.** A stretch row between two points the solve cannot move (point 1 and a held point 2, or
   two held points side by side) has no solution but its residual, and its multiplier (the residual over a compliance of 1e-9)
   is millimetres of "reaction": on the strand lying along the shoulder, demands of 1 to 50 mm a substep against a cone of
   0.07 mm. That is why held points "slid" nearly every substep in S4c's and S4d's traces (held 58 to 64% of substeps and sliding
   55 to 63% in the walk): the slide decision read a number with no physical meaning. (Bend and twist rows over fixed points
   keep their finite compliance: their multipliers are elastic forces. Leaving them out too made the kinetic friction push
   points the way they slid.)
3. **The stretch passes moved held points** (and S4a's attempt to hold them there blew up: its back substitution left out the
   shared point's weight, so a row between two anchors, solved with a pivot of 1e-6, threw its neighbour).

**What `rod_friction_solve` does** (`RodSettings::frictionSolve` in [`HairRodCpu.h`](../Plugins/Hair/include/Hair/HairRodCpu.h),
`HairRodSolve` and `HairRodUndoSolve` in [`hairRod.hlsli`](../Plugins/Hair/shaders/hairRod.hlsli), steps 4r to 6 of
`hairSimulate.hlsl`; with `rod_stick`):
- a stretch row between two points the solve cannot move is left out (`HAIR_ROD_ANCHOR_COMPLIANCE`, 1e20), and its residual
  is a demand on the held ends instead (each the share it would take if free: all of it against point 1, half between two
  held points), added to their holding impulse;
- a held point outside its cone slides from the next solve with kinetic friction as an impulse of that solve, `mu_k` times its
  normal impulse along its holding impulse (prescribed like an admitted contact's move: the band keeps its width), and is not
  given friction again after the solve (the cleanup skips the points the solve held or let slide);
- where the solve's move with that impulse takes the sliding point back past where it was held, along the friction, the slide
  went the other way: friction is turned to oppose it (stopping it at its hold, at most reversing the impulse). Over the CPU
  tests no friction impulse did positive work on the slide from the hold (the largest, 1e-10 m^2 per unit mass, is rounding);
- a point whose slide over the substep is already beyond the cone of the projection's normal impulse is not held at all: it
  slides from the first solve with kinetic friction against its slide (without this, guides lying on the scalp with many points
  held and slid every substep; below);
- held points are anchors of the stretch passes (inverse mass 0, the tridiagonal's back substitution with the shared point's
  weight); a pass whose push on an anchor (with the anchor rows' demand) takes its holding out of the cone lets it slide from
  the next pass.
The per-contact state is a point's held move (scratch row 5, kept and marked when given back) and its holding or kinetic
impulse with its normal impulse (a seventh scratch `float4`, `HAIR_ROD_SCRATCH_FRICTION`: `Hair.SimScratch` 192 to 224 MB).
Metrics `friction_slides`, `stretch_releases`, `friction_overshoots`. Both contact normals share one tangent plane and one bound
(`mu` times their summed normal impulse); with one `mu` for every collider that is the same cone as one per collider.

**`rod_pull_in_solve`** (CPU only, `RodSettings::pullInSolve`): the shape pull's spring as the point's mass in the solve and the
stretch passes, `c / (1 + c)` inverse mass, its predictor pulled as before, friction impulses per unit mass. On the drapes with
the pull at 0.005 it changes nothing measurable (passive drift 0.00 mm either way, below), so it was not ported.

### On the CPU: the checks

`HairRodContactTests.cpp`'s step S4e tests (`RunHairRodFrictionTests`, `HAIR_ROD_S4E_ONLY=1`; `HAIR_ROD_S4E_OLD=1` adds S3's static
friction for comparison), the drapes hung over the shoulder (1 cm segments, the pull off, 4 substeps), with the new defaults:

| check | S3's static friction in the solve | friction through the solve |
|---|---|---|
| slope slip onset (`atan(mu_s)` = 21.80 degrees) | 21.8 | 21.8 |
| six-second passive drape after 3 s settled: largest drift, fastest at the end | 1.96 mm, 0.43 mm/s | **0.00 mm, 0.00 mm/s** |
| the same with the default pull (0.005) | 0.49 mm, 2.82 mm/s | 0.00 mm, 0.01 mm/s |
| S4c's flagged drape: drift over 3 s at rest; fastest point after the walk's hold | 1.56 mm; 391 mm/s | 0.64 mm; 0.2 mm/s (contact suite) |
| mirrored release sweep, 30 to 150 degrees in 0.1 to 0.4 s either way: front runs dislodged; pairs not mirrored | 7 of 40; 0 of 20 | 1 of 40; 0 of 20 |
| friction's work on a slide from its hold (`FrictionAudit`) | | at most 5e-11 m^2 per unit mass (rounding), 228,430 impulses |

- **The release sweep is mirrored exactly** in both (the drape behind under +angle is the front one under -angle, point for
  point). With S3's friction which turns dislodge is irregular (60 degrees in 0.1 s takes the drape off, 120 does not, 90 in 0.4 s
  does): those releases were the hold-and-slide churn. With friction through the solve the drapes stay through nearly every sharp
  turn (one release in 40: 150 degrees in 0.1 s); hung over a shoulder from the head, they are held by friction against the
  shoulder at every turn tried. The quarter-turn's one-way release that S3 checked does not happen any more: its cause was the churn.
- The 6-degree drape along the top of the shoulder now settles 2 to 7 mm from where it lies without friction (S3: 48 mm): its ends
  carry an elastic demand beyond the cone and slip, which S3's re-stick held. Reported, not checked.
- `HAIR_ROD_TEST_PULL_SOLVE=1` (the pull in the solve) changes none of these.

### On the GPU

The acceptance grooms with the body, 13 cases (the gate's 12 and `sharp_left`), the drape checks and the shoulder trace, one run
each, two at a time (`q_e2.ps1`; tables by `s4e_table.py`, `before_tables.md` for the earlier runs). "Gate": the pull off, `rod_stick`,
`b_t` 1, the inverse with colliders stiffened to its bounds; with the new defaults, so S4d's pose path and bound are in every row.
Lingering: the fastest point above 50 mm/s in the rest window; kept: points on the shoulders within 1 cm of where they lay.

| configuration | `combed`: lingering, rest max mm/s | `shoulder` | `wstraight` | solves again a case (combed / shoulder) | `shoulder` kept: walk / sharp L / sharp R | moved: rest / hang / float / pen (shoulder) |
|---|---|---|---|---|---|---|
| default pull (new defaults) | 0 of 13, 5.4 | 1 of 13 (`turn`), 103 | 0, 0.6 | 0.37M / 0.81M | 841 / 611 / 600 of 847 | 2,820 / 0 / 0 / 0 |
| S4d: default pull (old defaults, 12 cases) | 0 of 12, 9.1 | 3 of 12, 1,434 | 0, 0.9 | 0.51M / 0.50M | 742 / - / 494 of 752 | 2,706 / 192 / 26 / 0 |
| gate, 4 substeps (`G4`) | 11 of 13, 57 | 2 of 13 (sharp turns), 81 | 0, 3.6 | 4.99M / 2.72M | 559 / 505 / 543 of 938 | 9,934 / 433 / 28 / 0 |
| **gate, 4 substeps, friction through the solve** (`G4F`) | **13 of 13, 121** | **0 of 13, 38** | 0, 3.0 | **2.15M / 0.97M** | **918 / 747 / 742 of 992** | 4,239 / 452 / 32 / 0 |
| gate, 8 substeps (`G8`) | 0 of 13, 31 | 1 of 13 (`bob`), 60 | 0, 4.7 | 2.64M / 4.63M | 618 / 535 / 566 of 945 | 9,845 / 444 / 25 / 0 |
| gate, 8 substeps, friction through the solve (`G8F`) | 0 of 13, 14 | 4 of 13 (`bob`, `nudge`, `puff`, `shrug`), 211 | 0, 4.8 | 0.86M / 1.52M | 941 / 763 / 748 of 993 | 4,583 / 467 / 27 / 0 |
| S4c: gate, 4 substeps with admission and fold (`B4xIbaf`, 3 runs) | 31 of 36, 59 | 6 of 36, 124 | 0 of 36, 14 | 5.2M / 2.7M | 549 / - / 532 of 940 | 8,841 / 428 / 27 / 0 |
| default pull with `rod_stick` and friction through the solve (`DF`) | 0 of 13, 28 | 0 of 13, 19 | 0, 0.6 | 0.37M / 0.63M | 841 / 753 / 730 of 856 | 2,333 / 4 / 0 / 0 |

No moved guide ends penetrating in any configuration; release drift medians are unchanged (0.02 to 0.06 / 0.50 / 0.00 mm).

- **On the shoulder groom friction through the solve does what it was built for**: at 4 substeps it settles every case (0 of 13,
  38 mm/s, where the gate had 2 of 13 and S4c 6 of 36), takes a third of the solves, and keeps the drape on the shoulders through
  the walk (918 of 992 points, against 559 of 938): the walk's slide S4c and S4d traced was the hold-and-slide churn, and it is gone.
  The sharp turns take a quarter of the drape off (747 and 742 kept), so `hair_stress.cs`'s drape check "a sharp turn takes hair
  off" fails at 8 substeps (77 and 75% kept against its 75%); with the pull off that is a measurement.
- **On the combed groom it is worse at 4 substeps**: 13 of 13 at up to 121 mm/s, where the gate had 11 of 13 at 57. The traced
  guides (215 and 696 in `traces\g4f_combed_walk_*.bin`; the replay follows the GPU to 3e-5 m over 64 substeps) lie on the scalp
  with seven to ten points on it, and keep moving with friction through the solve and settle with S3's friction (3 to 4 mm/s, though
  at three solves every substep). Split by part: the solve's kinetic impulse alone lingers (1.2 m/s), the stretch anchors alone settle
  (0.0 mm/s) and so do the stretch anchors with the kinematic slide, but that combination makes the drapes fall off (538 mm/s, 15 of
  40 sweep runs dislodged). The cause: a chain of held points on the curved scalp carries elastic demands of 1 to 10 mm a substep (a
  stiff rod bent against its rest shape), far beyond `mu_s` times the normal impulse (0.1 to 0.2 mm), so most of the chain slides
  every substep with a kinetic impulse decided from a solve in which all its neighbours were held: the decisions are made point by
  point from one solve each, and on a chain they oscillate. At 8 substeps the same guides settle (14 mm/s).
- **Four substeps against eight**: with friction through the solve the shoulder groom no longer needs eight; the combed groom does
  (0 of 13 at 8, 13 of 13 at 4), and with S3's friction it needs eight too (11 of 13 at 4). So 8 substeps are still needed for hair
  lying on the scalp with `rod_stick`.
- **With the default pull**, `rod_stick` with friction through the solve (`DF`) settles all three grooms (0 of 39; the shoulder
  groom's rest max 19 mm/s against the default's 103), holds the drapes harder through sharp turns (the drape check fails: 85 to 91%
  kept), and costs the same solves as the default. It is the clearest win measured here, on these grooms in one run.

**Refinement deleted.** `wcurly`, the gate at 8 substeps with the bound, with and without refinement to 16 (`G8_wc`, `G8R_wc`):
lingering 13 of 13 either way at 1.0 m/s, frame-end strain 1,190 to 161% and substep peaks 1,310 to 339% for 166,000 added guide
substeps: it lowers curls' strain but neither their lingering nor their rest speed, as S4d found, so it went (`rod_refine_substeps`,
`rod_refine_strain`, `HairRodRefineFactor`, `HAIR_ROD_REFINE_HOLD_FRAMES`, the metrics `refined_guides` and `added_substeps`; the
frame struct's two fields are pads).

**`wcurly` with the default pull fails**: 13 of 13 lingering at up to 79 m/s and a non-finite metric in `drop` ("every metric stays
finite" fails), where S4d had 12 of 12 at 18.5 m/s and finite. The arc bend energy has a step-size limit on `wcurly`'s 0.3 to 3.8 mm
curled segments (S4c: unstable at 8 substeps, stable at 16), and the default pull runs at 4: this is the deleted path mattering.
`wcurly` never settled with the default pull before either (13.8 m/s at rest, S4d), so no usable state was lost, but a NaN is new.

**The default suite and the regression with the new defaults** (pull on, 4 substeps): the radial grooms' B1 cases, 0 of 18 lingering
(S4d 0 of 54), strain max at frame ends / substep ends straight 0.79 / 2.03%, wavy 2.48 / 2.95%, curly 1.67 / 3.42% (S4d: 6.17 / 9.42,
8.0 / 8.0, 3.6 / 15.8%), release drift medians 0.02 / 0.08 / 0.10 mm. The regression (`regress_s4e.out`, `regress_s4e2.out`):
`hair_single` 23, both `hair_lod_sweep` 462, `hair_sim_lod` 101, `hair_crowd` 500 and 495, `hair_stress` 41 pass. `hair_sim` fails
two checks: "gravity moved the hair off its rigid pose" (0.19 mm: the rest state is now an equilibrium; the check now asks the rod to
hold the groomed shape within 2 mm and `current` to sag, and passes), and "it settles as it did at first" after a reset, 0.309 against
0.190 mm off the rigid pose (tolerance 0.1 mm; reproducible to the digit, so the reset does not return some state; not found).

### Cost

`Hair::Simulate`, statistical profiler, every guide simulated, body colliders on, the display kept awake, one solo launch a
configuration (`stress_cost.py`), ms, rest / shaking / gusts:

| configuration | straight | wavy | curly | `wcurly` |
|---|---|---|---|---|
| S4d's defaults | 1.64 / 3.25 / 1.89 | 4.41 / 8.30 / 5.64 | 8.76 / 12.81 / 12.46 | 24.6 / 27.7 / 25.8 |
| the new defaults | 1.98 / 3.95 / 2.18 | 5.23 / 10.67 / 6.54 | 12.43 / 16.80 / 15.78 | 25.3 / 38.6 / 34.6 |
| gate, 4 substeps (`G4`) | 2.22 / 3.75 / 2.43 | 5.95 / 8.87 / 7.54 | 15.75 / 16.55 / 18.44 | 17.2 / 34.6 / 20.3 |
| gate, 4 substeps, friction through the solve | 1.92 / 3.82 / 2.28 | 5.35 / 9.38 / 7.31 | 14.90 / 16.43 / 17.72 | 16.7 / 34.0 / 18.5 |

- **The new defaults cost 15 to 42% more** (curly rest 8.8 to 12.4 ms): the bounded stretch correction's two strain sweeps a pass on
  every substep, the arc rows (three turn gradients a point), admission's extra solves and the stiffened rest rows. S4c and S4d
  measured the pieces at 2 to 4% and 4 to 12% each, on different configurations; together they are more.
- Friction through the solve costs nothing: 2 to 10% less than the gate without it (fewer solves).
- Memory: `Hair.SimScratch` 192 to 224 MB.

### Scenarios and checks

- `HairCoreTests` passes (ctest `-R HairCore`, `ctest_final.txt`), with the S4e tests (`HAIR_ROD_S4E_ONLY=1`). With
  `HAIR_ROD_TEST_OLD_STICK=1` the drapes' rest and walk checks fail (S3's static friction with the new defaults: the 1.56 mm drift
  and 391 mm/s S4c flagged).
- The regression as above (one `hair_sim` check open). `hair_stress.cs`: `friction_slides`, `stretch_releases`,
  `friction_overshoots` per case; `HAIR_STRESS_LEAN`.
- Not done: the debug-layer drive (the simulate pass's scratch grew to seven rows a point; no pass or binding changed).

### What is still open, and proposals

1. **Friction through the solve stays an option** (`rod_friction_solve`, with `rod_stick`). It fixes the hold-and-slide churn of a
   few contacts (S4c's combed traces, the drapes, the shoulder groom and its walk, at a third of the solves) and does not yet fix
   chains of contacts with large elastic demand (the combed groom at 4 substeps). Proposal: decide the chain's stick and slide
   together, a few Jacobi or Gauss-Seidel sweeps over the held points' cone projections inside one solve (Daviet's per-contact
   impulses with the band kept), or slide at most the points furthest outside their cones per solve; the replay traces above are
   the cases to develop against.
2. **With the pull on, `rod_stick` plus friction through the solve is the best configuration measured** (0 of 39 lingering, the
   shoulder drape settling at 19 mm/s against the default's 103 mm/s). Proposed for the user's decision after a second run and the
   default suite with it.
3. **`wcurly` with the default pull now produces a NaN** (arc rows at 4 substeps on curled sub-millimetre segments). Proposal: the
   arc rows' step limit (a turn cap per substep, or more substeps for segments under a length) or resampling the curls at build.
4. The new defaults cost 15 to 42% at the default pull; the bound's sweeps are the first place to look.
5. `b_t` 1 needs a damped frames' step before it can be the default.
6. `hair_sim.cs`'s "settles as it did at first" after a reset (0.12 mm apart).
7. For S5: the stable reference is still 8 substeps for hair on the scalp; `wcurly`'s rest release is unchanged.

## Groom validation and dense-groom preprocessing (S4f)

Measured 2026-11-30 (step S4f of the simulation rework, on the `rod` solver): first the three regressions S4e's defaults left
(item 0), then a CPU tool that builds a groom as the runtime does and checks every guide before the GPU sees it, a guide view,
the guides' own geometry and binding by shape, and auto-tuning of those builder settings on the CPU with one GPU confirmation
a groom. Raw results and the tools are in the S4f scratch folder (`hairS4f`, durable copy `hair_tools\hairS4f`). Runs were kept
as short as the question allowed (user direction): the start alone (`HAIR_STRESS_START`, two seconds), four cases instead of
thirteen, `HAIR_STRESS_SETTLE_LIMIT`, and the CPU tool wherever it answered the question.

### Item 0: what S4e's defaults broke, and the fixes

**`wcurly`'s non-finite `drop` and its 79 m/s.** The CPU tool (below) found the guides that blow up at the default pull and 4
substeps: 18 of 4,096 at rest or under the shake (`--scan 4,6,8,12,16,24`: 12 need 6 substeps, a few 8 to 24). Traced
substep by substep (`--trace 3279 --trace-frames 26,31`), guide 3279 is the hairpin S4d named: segments of 3.48, 3.76, **0.34**,
3.69 mm from the root. Each substep gravity's drop `g h^2` (0.17 mm at 4 substeps) stretches the segment beside the pinned root
by 4%; the solve restores it by moving point 2, which turns the 0.34 mm chord by about 30 degrees in one linearized step; the
solve leaves 0.5 to 4.7% strain on the chord, the stretch passes take it out, and that becomes velocity: a cycle that grows
slowly for half a second and then explodes within two frames (0.3 to 21 m/s). The cause is the bend compliance: it was
`alpha (l / 1 cm)^4` of each joint's own chord `l`, so the 0.34 mm chord's joints were ten thousand times stiffer than their
neighbours'. But the curl was resampled at equal arc length: that chord stands for 3.7 mm of fibre, as every segment of the
guide does, and its point for the same mass.

- **Fix: bend compliance from the material length** (`HairRodBendComplianceOf` in
  [`HairRodShared.h`](../Plugins/Hair/include/Hair/HairRodShared.h)). With unit point masses standing for `rho A L` (`L` the fibre a
  segment holds) and rows measuring the chord `l` times the turn, a joint's energy `EI turn^2 / (2 L)` gives
  `alpha = alpha_ref (l / l_ref)^2 (L / l_ref)^2`; `L` is the guide's mean rest chord (CPU `Strand::materialLength`, set every
  substep; the inverse; the shader's `HairRodParameters::materialLength`, summed from the rest points at a frame's start). With
  `l = L` it is the old `l^4`, so a strand of equal segments is unchanged; the twist compliance from it is `rho A L^2 / GJ`, the
  material's. On the CPU (`wc_mat`): the fastest point at rest 35.2 to 0.80 m/s (all that is left is the buckling below),
  lingering after the shake 11 to 5 guides, the shake's largest strain 2,108% to 273%. One guide (344: rest joints of 166 and
  174 degrees) still went non-finite after the shake.
- **And a guard:** a guide whose state stops being finite is put back on its rest pose, at rest, and counted
  (`HAIR_SIM_METRIC_NONFINITE_RESETS`, `hair.sim` metrics `nonfinite_resets`, `hair_stress.cs` `nonfinite_resets`; the CPU's
  `Frame` does the same). One guide's failure no longer spreads into a frame's metrics.
- Tried and removed: adaptive substeps from the joints' bending rate (`HairRodJointTurn`, a turn cap of 0.25 rad a substep): the
  explosion comes from a small cycle within a frame, so the rate shows nothing until it is too late (3279: 21 m/s either way);
  and a static minimum of substeps from the shortest segment: not predictive (guides with 0.35 mm chords were calm at 4).
- On the GPU (`wcurly`, the default pull, 13 cases, one run): no non-finite metric (S4e: `drop`), strain max 3,512% to 540%,
  substep peaks 9,026% to 1,167%; every case still ends with one or two guides at 0.32 m/s (the buckling front, below).

**`hair_sim.cs`'s "settles as it did at first".** The reset returns every state: logged frame by frame, the run after the
reset is the first run to the last digit (steps 1 to 12). The check compared two different moments. Since S4e the rest
state is an equilibrium, so the guides' mean speed is under the settle threshold from the first frame while a few guides
still swing (0.25 to 0.35 m/s at step 14): the first settle fired at step 30, 0.19 mm off the rigid pose; after the reset
the window began with three frames from before it, whose step count (597) the restarted count had to pass, so it fired ten
seconds later, settled, at 0.31 mm. Fixed in the scenario: `Settle` leaves out the samples before a reset and also asks the
fastest point to be under 50 mm/s (`FastSettleSpeed`, as `hair_stress.cs` does). Both settles now end at the settled
state.

**Cost.** The bounded stretch correction could act only on a pass that starts above `HAIR_ROD_STRETCH_BOUND_ABOVE`; every other
pass took its whole correction through the scratch rows and a strain sweep. Such a pass now moves the points directly in its
back substitution (the same arithmetic; friction through the solve keeps the weighted path). With the material length (which
took `wcurly`'s blow-ups out), `Hair::Simulate`, statistical profiler, solo, body colliders on, ms rest / shaking / gusts:

| | straight | wavy | curly | `wcurly` |
|---|---|---|---|---|
| S4d's defaults | 1.64 / 3.25 / 1.89 | 4.41 / 8.30 / 5.64 | 8.76 / 12.81 / 12.46 | 24.6 / 27.7 / 25.8 |
| S4e's defaults | 1.98 / 3.95 / 2.18 | 5.23 / 10.67 / 6.54 | 12.43 / 16.80 / 15.78 | 25.3 / 38.6 / 34.6 |
| now | 1.82 / 3.92 / 2.12 | 4.94 / 10.18 / 7.63 | 9.68 / 15.85 / 14.79 | 14.27 / 30.47 / 18.35 |

What is left over S4d (+10 to 12% at rest, +20 to 24% shaking on the radial grooms) is the price of S4e's quality defaults:
the arc rows' turn gradients, contact admission's extra solves, the stiffened rest rows' twist iterations (1.7 to 1.9 Newton
steps a substep on the CPU) and the bound in motion.

**Checks.** The default suite (B1's six cases on the radial grooms, one run): strains as S4e (largest 2.1%, substep 4.0%), no
non-finite; `curly` `shake_hard` ended at 64 mm/s (S4e 5 mm/s), a publication-driven case near the threshold. `hair_sim.cs`
passes.

**Regression** (`regress_f3.out`, with the CPU tool running beside it): `hair_single` 23, both `hair_lod_sweep` 462,
`hair_sim_lod` 101, `hair_crowd` 500 and 495, `hair_stress` 41 pass; `hair_sim` failed "every guide starts on its rest pose"
(0 of 4,096: the first frame's metrics row was not read back while the CPU was loaded) and passed every check when rerun
alone (`reg_sim_f5`).

### The validation tool (`HairGroomCheck`)

[`tools/HairGroomCheck.cpp`](../Plugins/Hair/tools/HairGroomCheck.cpp), target `HairGroomCheck` (links `HairCore` only). It builds
a groom exactly as `hair.load` does: the production readers (`.hair`, Alembic, `.groom`) or `hair_stress.cs`'s grooms
(`straight`, `wavy`, `curly`, `combed`, `shoulder`, and `wstraight` / `wcurly` with its fit and head), `BuildGroom` with the
builder settings asked, then the runtime's default rest state (the inverse stiffened to its bounds). Every guide goes on
`hair_stress.cs`'s head at its home pose (head sphere, neck, and with `--body 1` the shoulders and torso) and through the CPU rod
substep (`HairRodCpu.h`, the shader's text) on all cores, frame by frame with the shader's substep count: released at rest
(`--rest`, 2 s), shaken as `shake_hard` shakes (`--shake 40,3,2.25`), at rest again (`--after`). A sample of render strands
(`--samples`, 512) goes through the same protocol as if each were a guide (its own geometry and rest state), and is compared at
every frame of the motion with what the evaluate pass gives it from its guides (`HairSkinToGuideFrames` on the CPU): the
interpolation error. Per guide it reports:

- geometry: length, segment lengths (shortest, median, longest), segments under 0.5 mm, joints turning more than 120 degrees
  (hairpins), turning, free points starting inside a collider and how deep, point 1's gap;
- the rest state: its force and torque residual, largest rest move, bounds active, stiffening factors;
- the run: the fastest point at rest (and when and where), strain, drift from the groomed shape, the same under the shake and
  after it, guard resets, substeps taken and the cost units;
- for a guide whose fastest point at rest passes `--burst` (0.1 m/s), the release again without colliders, at 16 substeps and
  both: `cause` contact, step, contact_or_step, or rest_state (neither helps);
- the interpolation error of the strands it drives.

Per region (crown; front, back, left, right, upper and lower, around the face direction) and for the groom: the same,
summarized, plus a cost estimate. Outputs in `--out`: `<tag>.json`, `<tag>_guides.csv` (one row a guide, `rank` first: what
`hair.debug` loads) and `<tag>_guides.ply` (the guides at rest as polylines coloured by `--ply-metric`, red at its 95th
percentile; MeshLab shows the edges). Diagnostics: `--trace <rank>` (a line a frame), `--trace-frames a,b` (every phase of
every substep in those frames: largest strain and where, most folded joint), `--scan 4,8,16` (each guide's fewest stable
substeps), `--limit`. Builder options: `--max-guides`, `--max-vertex-level`, `--guide-segments-per-turn`,
`--guide-min-segments`, `--guide-smoothing`, `--guide-select-shape`, `--guide-bind-shape`. A full `wcurly` check (4,096 guides
of 65 points, 512 samples, 8 s of protocol) takes about 60 s on 24 threads; resampled guides 15 s.

```
HairGroomCheck --groom wcurly --hair-dir <folder with wCurly.hair> --out check --tag wc
HairGroomCheck --groom wcurly --hair-dir ... --auto 1 --max-error-mm 10 --out auto --tag wcurly
```

**Cost estimate.** A guide costs its points times its substeps (a frame's mean) at `a` ns each, plus `b` ns each times the share
of substeps in which some guide of its wave of 32 (rank order, as the dispatch groups them) solves again: the wave waits for it.
Fitted to `Hair::Simulate` at rest on four grooms (the table above): `a` 8.8 ns, `b` 7.3 ns (`kCostA`, `kCostB`;
`HAIR_CHECK_NS_A` / `_B` override). Predicted against measured, ms: straight 1.43 / 1.82, wavy 5.22 / 4.94, curly 9.61 / 9.68,
`wcurly` 14.26 / 14.27. Short guides are underestimated (straight: 9 points a guide, a fixed per-guide cost the model leaves
out); a three-term fit with a per guide-substep term gets straight to 1.60 but was not kept (four grooms, three parameters).

### The guide view

`hair.debug {view: "guides", metric, scale}`: the select pass keeps each cluster's guide strands only (a cluster's strands are in
rank order and the guides are the lowest ranks; `HairFrameGPU::guideView`), every one of them whatever the LOD, and the overlay
colours them blue at 0 through green and yellow to red at `scale` (white above twice it). Live metrics (`Hair.GuideDebug`, a
`float4` a guide the simulate pass writes at a frame's end while the view is on): `speed` (the fastest point, m/s), `strain`
(the largest at a substep's end), `contact` (points the last substep's contacts pushed), `substeps`. From a file:
`hair.debug {view: "guides", metric_file: "<tag>_guides.csv", column: "rest_speed_max", asset: 0, scale: 0.5}` loads one column
of the tool's per-guide file into `Hair.GuideMetric` (`metric: "file"`). Strands are drawn at their real width: with thin hair,
`hair.lod {coverage: "off"}` makes the guides easier to see. `hair_stress.cs`: `HAIR_STRESS_GUIDE_VIEW=speed` adds the view to the
start captures, `HAIR_STRESS_GUIDE_FILE=<csv>|<column>|<scale>` a file metric.

### Why `wcurly` bursts at start

The tool's release of every `wcurly` guide at the default pull (`check\wc_mat2`, after the material-length fix): 420 of 4,096
guides pass 0.1 m/s at rest, and they are not scattered: 329 of the 453 guides at the front and top of the head
(`front_upper`) and 83 of 143 below them, against 0 to 6 elsewhere. They are the longest guides (median 418 mm, against
265 mm for the rest), curls that rise over the crown and forehead before they fall; their rest state needed stiffening to its
bounds (factors 1.7 to 3.2, rest moves at the 0.25 bound). Each starts at rest, its speed grows over 5 to 10 frames to 0.7 to
0.8 m/s at its middle points (30 to 40 of 65), it drops by 47 to 62 mm and stays there (0.01 m/s after two seconds). Without
colliders they burst the same; at 16 substeps they burst harder (1.1 to 1.3 m/s). That is an **unstable equilibrium**: the
inverse makes the groomed shape an equilibrium, but a rising section this long cannot be a stable one (the physics report's
buckling limit, "What the research and the audit established"), and the pull (0.005) is too weak to hold it. The burst the
user saw is these guides buckling forward and down, the top of the groom pushed up as they fold. Other suspects were measured
and are minor: points inside colliders (12 guides, the 4 that burst after the fix all of this kind, 0.4 m/s at step 2:
hair laid at the head's surface less the margin settling), and the hairpins, which caused the blow-ups of item 0, not the
burst. On the GPU (`HAIR_STRESS_START`, two seconds from the groomed shape): the fastest point 0.80 m/s at step 10, still
0.19 m/s after two seconds, as the CPU had it (0.80 at frame 8).

**What removes it is the guides' geometry**, not the rest state: with each guide resampled to a few segments a curl turn
(below), the front guides no longer buckle (bursting 420 to 4 on the CPU, all contact; GPU fastest 0.42 m/s at step 2 and
0.0006 m/s after two seconds). A guide of 8 to 19 segments of about 21 mm, smoothed, holds the front's rise that 64 segments
of 4 mm do not: its arc bend energy over a turn is spread over fewer, longer joints, and the inverse's rest moves fit their
bounds with less stiffening. The render strands keep the curls (they are offsets of their own rest shape, turned by the
guides' frames). Captures of the same camera before and after, two thirds of a second in, the groom and the guide view by the
live speed and by the tool's predicted `rest_speed_max`: `cap\wcurly_before_after_sheet.png` in the step's tools (before: the
crown raised, its guides red in both views; after: flat, all blue).

### The guides' own geometry and binding by shape

Builder settings (`GroomBuildSettings`, `hair.load` fields, `hair_stress.cs`'s `HAIR_STRESS_BUILD`, the tool's options):

- **`guide_segments_per_turn`** (0 off; **6 by default since step S5**, with `guide_min_segments` 8): every guide is its source strand smoothed (`guide_smoothing`, 4 Laplacian
  passes, the root, its first point and the tip held) and resampled at equal arc length to this many segments a curl turn
  (turns counted on the smoothed strand), at least `guide_min_segments` (16 in this step, 8 since S5) and at most 64 (`HAIR_MAX_GUIDE_SEGMENTS`).
  `ResampleGuide` in [`GroomBuilder.cpp`](../Plugins/Hair/src/GroomBuilder.cpp). This is the guide point count adapted to the
  curl, and the minimum segment length tied to the curl wavelength: `wcurly`'s guides go from 65 points of 3.6 mm (shortest
  chord 0.34 mm, 300 guides with joints turning more than 120 degrees) to 9 to 20 points (median 12), segments of 21 mm median (shortest chord
  2.2 mm, 24 guides with such joints).
- **`guide_bind_shape`** (0 off; **1 by default since step S5**): a render strand binds to the three guides nearest it in (root, this weight times
  shape: its points at a quarter, half, three quarters and the tip of its length, less its root) among the guides within three
  times its third-nearest root's distance, with inverse-distance weights: a strand keeps to the guides of its clump and curl
  rather than averaging across a parting or a curl's phase. This is the grouping: dense, coherent regions bind to few guides
  alike; divergent ones pick the guides that move like them.
- **`guide_select_shape`** (0 off): the guide set chosen by farthest-point sampling in the same (root, shape) space, denser where
  nearby strands differ; flagged and ranked first, so the levels work as before. On `wcurly` (8 segments a turn) it made the
  interpolation worse alone (median 4.8 to 5.2 mm) and better only with binding by shape (3.5 against 3.7 mm with binding
  alone), and it added contact bursts (4 to 17): kept as an option, not proposed.
- `max_guides` as before, chosen per groom by the tuning.

The format: a `BuiltGroom` carries every guide's rest points and point count (`guideRestPoints`, `guidePointCounts`; rows
parallel to `guideRodRest`); without the settings they are the guide's strand as decoded, bit for bit. `.groom` schema 5
(header 272 bytes). The runtime uploads them to `Hair.GuideRestPoints` (16 bytes a row), and the rod, the cosserat solver and
the guide-level pass read a guide's rest from there; a groom whose guides have their own geometry sets
`HAIR_SIM_FLAG_OWN_GUIDES`, and the evaluate pass then skins a guide's own strand to its guide by curve parameter like any other
strand. `GuideRestPoints` and `GuideRestRows` in [`GroomBuilder.h`](../Plugins/Hair/include/Hair/GroomBuilder.h) are the one
place the CPU reads a guide's rest points.

Each change measured alone on the CPU, `wcurly` (full protocol, 512 samples; interpolation error in motion, median / 95th
percentile of the sampled strands' mean error over the shake, mm):

| change | guide points | bursting at rest | lingering after the shake | non-finite | interpolation | predicted ms rest / shake |
|---|---:|---:|---:|---:|---|---|
| as it is (65 points) | 266,240 | 420 | 4 | 1 | 6.7 / 13.4 | 13.7 / 15.3 |
| resampled, 8 a turn | 72,886 | 4 | 0 | 0 | 4.8 / 10.1 | 3.1 / 3.5 |
| and binding by shape | 72,886 | 4 | 0 | 0 | 3.7 / 7.8 | 3.1 / 3.5 |
| and the guide set by shape | 72,886 | 17 | 0 | 0 | 3.5 / 6.8 | 3.1 / 3.5 |

The sampled strands' reference is the strand simulated as a guide would be with the same settings (its own resampled
geometry and rest state), skinned to itself: the interpolation error is what binding to other guides loses, not the
difference between resolutions (a first version compared with the strands simulated at 65 points, which buckle where the
resampled guides do not, and reported 23 mm at rest).

**Per-region rest or support parameters.** The one support need the tool shows is the hair laid at the scalp on `combed` and
`shoulder` (186 and 240 guides bursting at 0.4 to 0.5 m/s, all contact: points at the head's surface less the margin settling).
The inverse with the head's colliders as contacts (`--inverse-colliders 1`, hair.load's `rod_inverse` with `hair_stress.cs`'s
colliders) does not help (323 and 371, more of them rest-state); resampling adds some (337 and 268). Nothing was built for it:
it is the sphere head's fit, which a head mesh replaces (S8).

### Auto-tuning on the CPU

`HairGroomCheck --auto 1 --max-error-mm 10 [--budget-ms 0]`: candidates are the groom at its strands' resolution, the same with
binding by shape, and resampled guides at 6, 8 and 12 segments a turn with at least 8 or 16, all bound by shape; then the
cheapest of those within the error with half and a quarter of the guides. Trials take a shorter protocol (1.5 s at rest, the
shake, 4 s after, 256 samples). A candidate is stable when no guide is reset and no more guides burst or linger than at the
groom's own resolution (a release burst is the groom's rest state, not these settings; a first version asked for none and
rejected everything, and one with a 2 s after-window counted slow decay as lingering). Of the stable candidates within the
error and the budget (by default the groom's own predicted cost) the one with the least error is chosen, and run through the
full protocol. Writes `<tag>_autotune.json` and the chosen run's files as `<tag>_auto`. Each groom took 2 to 6 minutes on 24
threads.

| groom | chosen | guide points | bursting / lingering (CPU) | interpolation median / p95 mm | predicted ms rest | measured ms rest / shake / gust |
|---|---|---|---|---|---|---|
| `wcurly` | 6 a turn, at least 8, bound | 266,240 to 51,814 | 419 / 4 to 4 / 0 | 6.5 / 12.1 to 3.7 / 7.4 | 13.7 to 2.07 | 14.27 / 30.47 / 18.35 to **1.94 / 5.11 / 2.06** |
| `wstraight` | 6 a turn, at least 8, bound, 2,048 guides | 49,808 to 18,432 | 5 / 0 to 2 / 0 | 3.5 / 9.7 to 2.6 / 5.0 | 1.92 to 0.69 | to 0.74 / 1.84 / 0.84 |
| `combed` | bound (resampling adds contact bursts) | 37,960 | 186 / 0 | 6.0 / 11.9 to 2.1 / 4.3 | 2.23 | unchanged |
| `shoulder` | bound (likewise) | 42,592 | 240 / 1 | 8.3 / 20.7 to 3.3 / 8.5 | 2.65 | unchanged |
| straight (radial) | 6 a turn, at least 8, bound | 38,448 to 36,864 | 0 / 0 | 6.9 / 13.9 to 2.8 / 5.8 | 1.43 to 1.37 | 1.82 / 3.92 / 2.12 to 1.12 / 2.33 / 1.31 |
| wavy (radial) | 12 a turn, at least 8, bound | 135,168 to 49,869 | 0 / 0 | 10.9 / 17.2 to 3.3 / 5.4 | 5.24 to 1.88 | 4.94 / 10.18 / 7.63 to 1.65 / 3.50 / 2.14 |
| curly (radial) | 6 a turn, at least 8, bound | 266,240 to 91,535 | 0 / 0 | 5.7 / 13.3 to 3.3 / 6.5 | 9.60 to 3.37 | 9.68 / 15.85 / 14.79 to 3.15 / 5.31 / 3.97 |

Predicted against measured at rest with the chosen settings: straight 1.37 / 1.12, wavy 1.89 / 1.65, curly 3.39 / 3.15,
`wstraight` 0.69 / 0.74, `wcurly` 2.08 / 1.94 ms (within 7 to 23%). Binding by shape is the one change that helps every groom
(the 95th percentile error falls by 40 to 70%); resampling is the cost change, 3 to 7 times cheaper on curls and waves at the
same or lower error; fewer guides was chosen once (`wstraight`), where its error did not rise.

**GPU confirmation**, one short run a configuration (`q_f4.ps1`: every groom with the body, the start and `shake_hard`, `turn`,
`wind_gust`, `drop`, settles capped at 6 s; `conf\` in the step's tools):

| | defaults | tuned |
|---|---|---|
| case runs lingering (the fastest point above 50 mm/s in the rest window) | 6 of 28: `wcurly` 4 of 4 (0.32 m/s), curly `shake_hard` 61 mm/s, `shoulder` `wind_gust` 287 mm/s | 1 of 28: `shoulder` `wind_gust` 287 mm/s (its settings unchanged but the binding) |
| strain max (frame ends / substep ends) | 518% / 899% (`wcurly`) | 1.5% / 4.6% |
| non-finite, guard resets | 0, 0 | 0, 0 |
| start, fastest point: `wcurly` / `wstraight` / straight / wavy / curly / combed / shoulder, m/s | 0.80 / 0.34 / 0.39 / 0.16 / 0.10 / 0.54 / 0.46 | 0.42 / 0.19 / 0.39 / 0.23 / 0.19 / 0.54 / 0.46 |
| `wcurly` 2 s after the start | 0.19 m/s | 0.0006 m/s |
| motion: deviation peak, curly `shake_hard` / wavy / straight | 48 / 87 / 113 mm | 96 / 107 / 92 mm |

Every start's fastest point but `wcurly`'s comes at step 2 or 3: the contact settling above, unchanged by the settings. The
resampled radial grooms move more under the shake (the guides are not stiffer, the strands' interpolation follows them more
closely). End states: no guide reset, no non-finite metric. Render-strand quality in the captures: the render strands keep their
curls (the groom image in the sheet above).

### Proposed defaults

- **Binding by shape on** (`guide_bind_shape` 1): every groom's interpolation error falls by 40 to 70% for nothing at run time.
- **Resampled guides on**, 6 segments a curl turn, at least 8 (`guide_segments_per_turn` 6, `guide_min_segments` 8), except where
  the tool shows more contact bursts (the grooms laid on the scalp, which the tool flags): `wcurly`'s burst and lingering gone,
  Simulate 3 to 7 times cheaper on curls and waves. Making it the builder's default changes every groom's guides (and the
  tests' grooms, whose helpers already read `GuideRestPoints`); left off in this step for the user's decision.
- The material-length bend compliance and the guard are in (correctness fixes); the guide set by shape stays an option.

### Scenarios and checks

- `HairCoreTests` passes (ctest `-R HairCore`, `ctest_f3.txt`), with `TestGuideGeometryAndShape` in `GroomBuilderTests.cpp`
  (without the setting a guide is its strand bit for bit; with it fewer points, root and tip the source's, counts in range,
  bindings normalized, the `.groom` round trip) and the file-format tests for schema 5. The CPU rod tests' groom helpers read
  `GuideRestPoints`.
- `hair_stress.cs`: `HAIR_STRESS_BUILD`, `HAIR_STRESS_START` (with `HAIR_STRESS_GUIDE_VIEW`, `HAIR_STRESS_GUIDE_FILE`),
  `HAIR_STRESS_SETTLE_LIMIT`, `nonfinite_resets`; `hair_sim.cs`'s settle (above).
- Not done: the debug-layer drive (new buffers `Hair.GuideRestPoints`, `Hair.GuideDebug`, `Hair.GuideMetric`; the select pass
  binds `Hair.Strands`).

### What is still open

1. **For S5:** the guides do not touch each other; resampled `wcurly` is stable alone, so S5's grid starts from settled guides.
   The resampled radial grooms move more under the shake (deviation peaks up to twice): the grid's collective damping is the
   place for it, not a stiffer guide.
2. **For S8:** hair laid at the scalp (`combed`, `shoulder`, and 4 `wcurly` guides) settles at 0.4 to 0.5 m/s in its first
   frames because the sphere head is not the scalp the hair was laid on (12 `wcurly` guides start inside it); the inverse with
   the head's colliders does not fix it. A head mesh does. The tool's contact cause and `inside_points` columns find these
   guides.
3. The cost model leaves out a per-guide cost (straight's 9-point guides are underestimated by 21% at their own resolution) and
   was fitted on four grooms at rest; shaking is predicted from the same constants (`wcurly` 15.3 against 30.5 ms measured at its
   own resolution: under the shake the substeps the guides take are not the CPU's), so the shake estimate is a lower bound.
4. `curly` `shake_hard` lingering at 61 to 64 mm/s at its own resolution (two runs, publication-driven, near the threshold); not
   with the tuned settings.
5. The remaining cost over S4d at the strands' resolution (+10 to 24%) is S4e's quality; the substep-end strain sweep
   (`substep_strain_max`, one a substep) is a metric only and could be folded into the last collision.

## Collective grid (S5)

Measured 2026-11-30 (step S5 of the simulation rework, on the `rod` solver): first S4f's builder defaults made the defaults
and the contact bursts their resampling added on the grooms laid on the head (item 0), then a grid per groom through which
the guides, which never touched each other, exchange velocity and push out of dense cells. Raw results and the tools are in
the S5 scratch folder (`hairS5`, durable copy `hair_tools\hairS5`). Runs were short (the start and four cases, settles
capped at 6 s, one run a configuration, two instances at once for correctness, cost solo).

### Item 0: the builder's defaults, and the bursts resampling added

`GroomBuildSettings` now defaults to `guideSegmentsPerTurn` 6, `guideMinSegments` 8 and `guideBindShapeWeight` 1
(`guide_select_shape` stays 0). The CPU rod tests and the builder test that pin a guide to its strand set the old values
explicitly (their grooms and thresholds were written for guides at the strands' resolution).

**Why resampling added bursts on `combed` and `shoulder`.** `HairGroomCheck` (short protocol, `cmp_geo.py` over the per-guide
files): every guide that bursts at release starts with free points inside the head or shoulders, and resampling raised the
guides starting inside from 376 to 556 on `combed` (deepest 1.15 to 1.75 mm) and the depth on `shoulder` from 1.6 to 3.3 mm.
Two causes, both in `ResampleGuide`: the Laplacian smoothing shrinks a strand laid on a convex surface into it, and the
resampling put points on the source's chords, which lie inside the surface the strand was laid on.

Tried: a non-shrinking (Taubin) smoothing fixes the laid hair but counts more curl turns (curly guide points 91,535 to
131,216) and gives curls worse interpolation (`wcurly` median 3.75 to 4.68 mm: the Laplacian draws a curl's guide toward its
centre line, which is what the render strands want); Taubin positions with the Laplacian's turn count, 3.75 to 4.44 mm.
**Kept:** a guide takes the points nearest equal arc lengths of the smoothed strand for a curl (one turn or more) and of the
source for a strand that turns less, never points on chords; a source with no more segments than asked for is its own guide.

| CPU, full protocol, new defaults | bursting at rest | before (own resolution / S4f resampled) | guide points | interpolation median |
|---|---:|---|---:|---|
| `combed` (body) | 178 | 186 / 337 | 36,864 | 2.05 mm |
| `shoulder` (body) | 156 | 240 / 268 | 36,864 | 3.23 mm |
| `wcurly` | 4 | 419 / 4 | 51,814 (S4f tuned: the same) | 3.75 mm (3.7) |
| curly | 0 | 0 / 0 | 91,535 (the same) | 3.35 mm (3.3) |

The bursts left on the laid grooms are contact settling at step 2 (the sphere head is not the scalp they were laid on: S8),
unchanged on the GPU (start: `combed` 0.54, `shoulder` 0.47 m/s at step 2, as S4f's).

**GPU, the defaults** (`conf\stress_default_i0_*`, one run): the radial grooms through B1's six cases 0 of 18 lingering,
strain at most 0.47%; the acceptance grooms (body) through the start and four cases: `combed`, `wstraight`, `wcurly` 0 of 12,
`shoulder` 3 of 4 (shake_hard 0.69, wind_gust 1.65, turn 0.08 m/s; S4f's defaults 1 of 4, wind_gust 0.29 m/s). The CPU tool
finds `shoulder`'s lingering the same at its own resolution and resampled (152 and 159 guides after the shake), so this is
the shoulder groom's known run-to-run lingering (S3: 7 of 24), not the resampling; it is open (below).

### What the grid is

`hair.sim {grid, grid_pic, grid_pressure, grid_threshold, grid_voxel, grid_max_resolution}`; `HairGridShared.h` (the
arithmetic, C++ and HLSL), `hairGrid.hlsli` / `hairGrid.hlsl` (`HairGridClearCS`, `HairGridSplatCS`, `HairGridMeasureCS`),
the gather at the start of `HairSimulate` in `hairSimulate.hlsl`, pass `Hair::Grid` (`HairGridPass` in `HairExtension.cpp`),
`GuideFibreLengths` in `GroomBuilder.h`.

- **One grid per simulated instance**, a world-aligned cube about the groom's bounds centre through the entity's transform,
  its origin on whole voxels: it translates with the character and does not turn with the head. Half its side is the radius
  no strand can leave (each strand's root distance from the centre plus its length, `Asset::gridRadius`), at the entity's
  scale, plus one cell for the origin's snap. Voxel `grid_voxel` (2 cm), made larger where the groom would need more than
  `grid_max_resolution` (32) a side: the stress grooms reach the 32-cell cap, with voxels a little over 2 cm.
- **Mass from fibres and arc length.** Every render strand's length is shared among the guides it binds to by its weights,
  and each guide spreads its share over its points by the arc about them (`GuideFibreLengths`, uploaded as
  `Hair.GuideRestPoints`' w). The groom's total is the length of all its drawn strands whatever its guide count (CPU: 2,261 m
  with 4,096 and with 1,024 guides), and **every guide splats, simulated or evaluated**, so the simulation LOD does not change
  the mass either. A render strand stands for one fibre: mass is fibre length times the material's `rho pi r^2`.
- **When.** At a frame's start, before `Hair::Simulate`, from the rows the frame before left (`Hair::Grid`: clear, splat over
  the guide levels' thread groups, measure), and the simulate pass gathers from it before its substeps: once a frame, in every
  frame that takes a step, with shares of the simulated time since it last acted. Splat and gather read the same rows in the
  same frame. (A first version filled the grid at a frame's end and read it in the next; with frames that take no step, which
  `follow_publication` makes and a renderer faster than the fixed step makes all the time, the rows moved in between.)
- **Kernel:** trilinear, splat and gather (`HairVolumeCornerWeight`, the render volume's). **Atomics**, int32 fixed point: a
  mass unit is 1/1024 of the groom's mean guide point (`HairInstanceGPU::gridMassScale`), momentum in mass units at 1 cm/s,
  velocities clamped to 20 m/s. A sorted splat was not needed: the splat costs below.
- **What a point gets** (`HairGridPicTerm`, `HairGridPressureTerm`): with `M` a cell's mass, and `Mo`, `Po` its mass and
  momentum less the point's own guide's (worked out again from the same rows, as the same integers),
  `dv = s sum_c w_c (Po - Mo u) / M - a dt sum_c grad w_c p_c Mo / M`, `p_c = max(M_c / M0 - 1, 0)`. The first term is PIC
  toward the other guides' velocity, in proportion to how much of the cell is theirs: `s` is `grid_pic` a 1/60 s (0.3), as a
  rate. The second is a compression-only pressure (Petrovic et al.'s density gradient, local, no solve): `M0` is
  `grid_threshold` (1.25) times the densest cell of the instance's rest frame (the first grid frame after a reset), `a` is
  `grid_pressure` (m/s^2). The change goes into the velocity the integration takes (`solverPrevious`); the kinematic points 0
  and 1 splat but are not changed. Velocities are absolute less one reference velocity for the instance (its entity's
  translation, only to keep the numbers small): the exchange acts on differences only.
- **The grid carries no static load**: PIC exchanges momentum, and the pressure acts only above the rest frame's densest cell.

#### Data layout for stage 4

`Hair.SimGrid`: cells of `HAIR_GRID_CHANNELS` int32, cell-major (`cell * HAIR_GRID_CHANNELS + channel`), a grid's cells
`((z * n + y) * n + x)` from `HairInstanceGPU::gridCellBase`. Channels now: mass (0), momentum xyz (1-3), fibre volume (4, in
mass units over the fibre density: the mass's number for one material, kept apart for wet hair). Stage 4 appends the
orientation tensor Q (six, splatted like the mass: `xx, yy, zz, xy, xz, yz`) at 5 and a fluid velocity (three, written by its
own passes) at 11 by raising `HAIR_GRID_CHANNELS` to 14; nothing else moves. `Hair.GridState` per instance (`HairGridStateGPU`):
origin, frame seconds, frame, cell base, resolution, rest maximum. Because the origin is on whole voxels, a persistent field
(M2's air) shifts by whole cells when the character moves. Two things stage 4 must change: cells are lent anew every frame (a
persistent field needs a stable allocation), and M3's two-way coupling needs the grid's mass in kilograms
(`HairSimMetrics::gridKilogramsPerUnit` is the conversion).

**The render density volumes** (`HairVolumeSettings`) are per view, sized in pixels (8 px voxels), filled from the render
strands' pool with the LOD's width, isotropic, without velocity, and rebuilt for lighting. Shared: the trilinear corner weight
(`HairVolumeCornerWeight`, included). Not shared: the volume's box, budget and stochastic rounding (the grid needs exact sums
so a guide's own share can be taken out). M1's transmittance march could read either; the grid's fibre volume is the
LOD-invariant one for aerodynamics, the render volume the view's.

#### Memory and the crowd

20 bytes a cell; `HairCapacities::gridCells` 1,048,576 (20 MB) lent each frame to the simulated instances in turn; an instance
past them has no grid that frame (`hair.sim` `grid_starved`). A 32^3 grid is 655 KB, a 16^3 one 82 KB; `Hair.GridState` 32 B
an instance.

### Controls

- **Off against measured-only:** with `grid` on and both coefficients 0, `wind_gust` and `wind_steady` (deterministic) match
  the run before the grid existed to the digit (`G0` against `i0`).
- **A guide alone** (CPU, `HairGridTests.cpp`, the shared arithmetic and the shader's loop): 0 m/s exactly, at PIC share 1 and
  pressure over its own curl's density; with another guide 10 cm away, 0.
- **A group moving as one** (CPU): 16 guides at 1.34 m/s, largest PIC change 1.1e-3 m/s at share 1 (fixed point); one of them
  reversed is pulled toward the others. On the GPU at rest the mean change is 5e-8 m/s. In the `drop` case's free fall the grid
  does act (mean 0.02 to 0.07 m/s a frame): the hair is not moving as one there (drag toward still air against kinematic roots).
- **Momentum** (CPU, two guides of mass 1 and 3 in the same cells): the exchange's net momentum is 7e-6 of what it moves.
- **Guide count** (CPU, an 8,000-strand curly groom): total mass the same with 4,096 and 1,024 guides and at the strands'
  resolution; cell masses at 2 cm differ by 22% (L1 over the total) between 4,096 and 1,024 guides and by 19% between resampled
  guides and the strands' resolution (the mass sits on fewer, smoother curves). LOD on the GPU: the crowd's instances (below).

### Results (one run a configuration; G0 the grid measured only)

Configurations: G1 PIC 0.3; G2 PIC 0.7 (Huang et al. 2023's FLIP 0.3); G3 PIC 0.3 and pressure 10 m/s^2. Settle: by the mean
speed / by the fastest point, s; energy: the time the squared mean point speed takes to fall to 1% of its value at the motion's
end; deviation: the peak of the guides' mean distance from their rigid pose.

| groom, case | settle G0 / G1 / G2 (s, mean) | energy to 1% G0 / G1 / G2 (s) | deviation peak G0 / G1 / G2 (mm) |
|---|---|---|---|
| curly shake_hard | 0.90 / 0.87 / 0.77 | 0.23 / 0.23 / 0.15 | 91 / 76 / 90 |
| curly turn | 1.00 / 0.82 / 0.82 | 0.33 / 0.32 / 0.25 | 57 / 54 / 56 |
| wavy shake_hard | 2.35 / 2.15 / 1.82 | 0.42 / 0.28 / 0.25 | 93 / 94 / 82 |
| straight shake_hard | 2.47 / 2.40 / 1.98 | 0.43 / 0.40 / 0.27 | 97 / 107 / 95 |
| straight turn | 2.57 / 2.25 / 2.23 | 0.67 / 0.55 / 0.38 | 81 / 61 / 77 |
| `wcurly` shake_hard | 2.20 / 1.35 / 1.13 | 0.57 / 0.40 / 0.25 | 90 / 72 / 76 |
| `wcurly` turn | 2.28 / 1.35 / 1.12 | 0.72 / 0.45 / 0.35 | 50 / 57 / 54 |
| `wstraight` shake_hard | 2.38 / 1.75 / 1.55 | 0.60 / 0.45 / 0.28 | 78 / 74 / 77 |
| `combed` shake_hard | 2.52 / 2.00 / 1.68 | 0.60 / 0.30 / 0.28 | 98 / 80 / 86 |
| `shoulder` shake_hard | 2.43 / 1.72 / 1.55 | 0.47 / 0.32 / 0.30 | 138 / 110 / 101 |

| | G0 | G1 | G2 | G3 |
|---|---|---|---|---|
| lingering (fastest point over 50 mm/s at rest), 28 case runs | 3 (`shoulder`) | 2 (`shoulder`) | 2 (`shoulder`) | 1 (`shoulder`) |
| rest window, fastest point, radial grooms and `wcurly`/`wstraight` | 0.1 to 1.4 mm/s | 0.1 to 0.8 | 0.0 to 0.2 | 0.1 to 0.7 |
| `combed` `wind_gust` rest, fastest point | 3.0 mm/s | 21.9 | 33.9 | 21.9 |
| occupied cells before / after the case | unchanged (within 2%) in every configuration | | | |

- **Collective damping: yes.** The settle after a hard shake or a head turn is 10 to 40% shorter with PIC 0.3 and 20 to 50%
  with 0.7, the energy falls to 1% 30 to 50% sooner on the Yuksel and laid grooms, and the rest window is quieter, without any
  case starting to linger.
- **The resampled grooms' extra motion under shake** (S4f: curly deviation peak 48 to 96 mm): G1 brings curly to 76 mm,
  `wcurly` 90 to 72; G2 does less there (90, 76). The deviation peak is mostly the hair swinging with the head, which the grid
  does not and should not remove; what it removes is the guides moving apart.
- **Volume: not measurable this way.** The occupied cells (2.7 cm) do not change with any configuration: with the pull on the
  curls keep their shape, and the volume retention the plan names needs the pull off, where the release drift (S4f, 170 mm
  on curls) is a static-support question this grid does not answer. The pressure (G3) acted on a few cells in the hard cases
  (mean 0.2 to 1 mm/s a point) and changed nothing measurable.
- **Contact hair:** `combed`'s `wind_gust` rest rose from 3 to 22 to 34 mm/s (under the threshold, and not in its other
  cases); `shoulder` lingers with and without the grid. Not traced.

### Cost

Statistical profiler, solo, body colliders on, every guide simulated, ms (`stress_cost.py`, `results\cost_default_s5off/s5on2.json`):

| groom | `Hair::Simulate` rest, off / on | `Hair::Grid` rest | grid total at rest | `Hair::Simulate` shake, off / on |
|---|---|---|---|---|
| straight | 1.106 / 1.122 | 0.089 | +0.11 | 2.25 / 1.96 |
| wavy | 1.113 / 1.144 | 0.094 | +0.13 | 2.47 / 1.85 |
| curly | 3.190 / 3.531 | 0.228 | +0.57 | 5.43 / 4.69 |
| `wcurly` | 1.927 / 2.148 | 0.186 | +0.41 | 5.03 / 3.47 |

- Grid off costs what S4f's tuned settings did (straight 1.12, curly 3.15, `wcurly` 1.94): the gather's code costs nothing
  unused. On, the gather (a guide's own amounts, quadratic in its points: curly's 22-point guides pay most) adds 0.02 to 0.34
  ms, the grid pass 0.09 to 0.26 ms (its clear, splat and measure together; the crowd below shows the splat dominates).
- **Under the shake the simulate pass is cheaper with the grid** (by 13 to 31%): the damped guides' fastest points take fewer
  adaptive substeps.
- **The crowd** (`s5_crowd.py`, 100 grooms of 1,024 guides, 26 simulated near, solo): hair passes 3.05 ms off, 3.53 ms on
  (`Hair::Grid` 0.42, Simulate +0.07), 3.47 ms with 16-cell grids (`Hair::Grid` 0.38: the splat over all 26,600 guides, not
  the cells, is the cost); 712,173 cells lent (106,496 at 16), none starved; facing away 0. **LOD invariance on the GPU:** each
  asset's grid mass is the same to five digits on every instance whatever its simulation level (0.27 to 1.8: e.g. 0.013925 kg).

### Proposed default

**`grid` on, `grid_pic` 0.3, `grid_pressure` 0** (made the default): the damping is clearly better on every groom and costs
little; 0.7 damps more but moved contact hair more (`combed` gust) and its motion gain was smaller. The pressure stays an
option until a pull-off volume test can show it.

### Scenarios and checks

- `HairCoreTests` passes, with `HairGridTests.cpp` (`HAIR_GRID_ONLY=1`).
- The regression with the grid on by default (`regress_s5.out`, `regress_s5b.out`; two instances): `hair_single` 23,
  both `hair_lod_sweep` 462, `hair_crowd` 500 and 495, `hair_stress` 41, `hair_sim` 67, `hair_sim_lod` 101 pass. Two checks
  were written for guides at their strands' resolution and failed with step S5's builder defaults, not the grid: `hair_sim`'s
  "guides are drawn" (guides with their own geometry draw their strands skinned like any other, `HAIR_SIM_FLAG_OWN_GUIDES`, so
  no drawn strand counts as a guide) and `hair_sim_lod`'s fixed 40,000-point budget (4,096 guides now have 36,864 points, so
  it never bound); the budget is now 60% of the groom's points.
- `hair_stress.cs`: `HAIR_STRESS_GRID` (hair.sim fields), each case's `grid` block, and grid columns in the frames file.
- Not done: the debug-layer drive (new buffers `Hair.SimGrid`, `Hair.GridState`; the simulate pass binds both).

### What is still open, and proposals for S6

1. **Static support and volume** (pull off): the grid gives none by design. S6's variation and the support work need a
   pull-off volume measure (occupied cells or the radius of gyration at rest after release); the pressure is the piece to test
   there, with a threshold from the rest frame per cell rather than the densest cell.
2. **Contact hair and the grid**: `combed`'s gust rest speed; trace one guide with `hair.trace` with the grid on and off.
   `shoulder`'s lingering (with and without the grid) is the S3/S4e question.
3. **Crowd tiers (S9)**: lower resolution for level-0-only instances, or no grid for them; a stable allocation once stage 4
   keeps fields across frames.
4. **For S6:** variation will make neighbouring guides move differently on purpose; measure the grid with it on, since PIC
   pulls them back together (a lower share where variation is wanted).

## Variation (S6)

Measured 2026-11-30 (step S6 of the simulation rework, on the `rod` solver, with S5's grid on unless said): seeded, spatially
correlated variation of the guides' material and of the strands' curl, made once at build and before the rest state, so that
neighbouring guides differ as real fibres do without any per-frame noise. Raw results and the tools are in the S6 scratch folder
(`hairS6`, durable copy `hair_tools\hairS6`). Runs were short (the start and three cases, settles capped at 6 s, one run a
configuration, two instances at once for correctness, look and cost solo).

### What is varied, and where it lives

[`GroomVariation.h`](../Plugins/Hair/include/Hair/GroomVariation.h) / [`GroomVariation.cpp`](../Plugins/Hair/src/GroomVariation.cpp);
`GroomBuildSettings::variation` (`GroomVariationSettings`), `hair.load {variation}`.

- **The latent.** Each varied quantity has a standard normal `z` per strand: `sqrt(clump_share)` times a field over the roots
  plus `sqrt(1 - clump_share)` times the strand's own draw, bounded to `+-bound` (2.5). The field is 64 random Fourier features
  of a squared-exponential covariance of length `correlation_length` (3 cm by default: neighbours within it vary together, a
  clump), normalized to mean 0 and variance 1 over the groom's guides (material) or strands (curl): a head is only a few
  correlation lengths across, so one draw's mean over it was 0.5 standard deviations off and would have moved the groom's mean
  material. A positive quantity takes the bounded lognormal factor `exp(sigma z - sigma^2 / 2)`. Every draw is a hash of (seed,
  quantity, source strand), so the result does not depend on order or threads (`GroomVariationField`).
- **Material, per guide** (`VariationOfGuide`, `ApplyGuideMaterialVariation`), in the rows the rod already reads: every guide
  point is a unit mass standing for `rho A l`, so a guide's bend and twist compliance goes with `rho A / EI = 4 rho / (E r^2)`. A
  radius factor `fr` and a modulus factor `fm` therefore multiply the rows' stiffness by `fr^2 fm`
  (`HairGuideRodRest::stiffness`, which also holds local stiffening and the inverse's stiffening to its bounds, multiplied);
  `G / E` is fixed, so the twist ratio is unchanged. Friction: one factor on `mu_s` and `mu_k` (so `mu_k <= mu_s` holds), in
  `HairGuideRodRest::friction`; the simulate pass multiplies the instance's coefficients by its guide's first row's (the CPU
  substep by `Strand::frictionFactor`). Mass: `fr^2` in `HairGuideRodRest::mass`, which `GuideFibreLengths` multiplies into the
  mass the guide brings to the collective grid (S5). The two new fields were the struct's padding, zero, and zero means 1, so
  `.groom` files need no new schema; memory per guide point is unchanged (32 bytes).
- **Curl, per strand** (`VaryGroomCurl`, `VaryStrandCurl`), in the source before anything is built from it, so render strands,
  guides (S4f's resampling) and the binding by shape all see the varied shape. A strand's centre line is the strand averaged over
  one curl period of arc (shrunk at the ends, so root and tip are their own centre); the period is counted as the angle the offset
  from the centre line sweeps about it (2 pi a period for a helix and for a wave, whose offset crosses the line twice), twice, from
  a first guess by the tangent's turning (which undercounts a helix by the sine of its pitch angle: on S6's test helix the window
  was 40% too long and the amplitude came out 1.24 for 1.2). The offset from the centre line is scaled by the amplitude factor and
  turned about the line by the phase (`curl_phase` times `z`, radians), from nothing at the root over the first period (the exit
  direction stays). Strands that curl or wave less than half a period are left as they are: straight and drooping hair has no
  curl to vary.
- **Before the rest state.** The material is in the rows when the runtime solves the rest state (the inverse, stiffened to its
  bounds), and the inverse and the CPU substep now take a stiffness factor below 1 (both had floored it at 1, the shader had
  not). So each varied guide's rest offsets are its own compliance times the (statically determinate) multipliers: its groomed
  shape is its equilibrium.
- **Not varied:** drag (the scope names four quantities; drag per unit mass would go with `1/r` or `1/r^2` and is a candidate),
  render widths (the visible width is the groom's), the bonding exponent (the modulus does the same to the compliance), and
  regions: one correlation length per groom.

### Controls (CPU, `HairVariationTests.cpp`)

`HAIR_VARIATION_ONLY=1` runs them alone.

- **Off is off:** a build with no variation (a seed alone) has the same checksum as the plain build.
- **Seeds:** the same seed twice gives the same checksum; seed 2 a different one.
- **Spread and correlation** (4,000 roots of the curly groom): the latent's mean 0.005, standard deviation 0.98; the
  correlation of pairs closer than half the length 0.57 (the clump share is 0.7), of pairs further than three lengths -0.10.
  Over 1,024 guides the log of the stiffness factor has a standard deviation of 0.220 (asked `sqrt(4 sigma_r^2 + sigma_m^2)` =
  0.224), friction 0.147 (asked 0.15).
- **Curl:** a helix (radius 5 mm, 8 turns) varied by amplitude 1.2 has radius 1.209 times its own at mid-length, and a phase of
  0.6 radians lies within 0.18 mm of the helix shifted by 0.6; amplitude 1 and phase 0 leave it within 1e-6 m; the root and its
  exit stay; a drooping straight strand is not changed.
- **Equilibrium:** a curly groom with the radius varied by 0.2, released with the pull off and no colliders, moves at most
  0.28 mm in three frames, as the unvaried groom does (0.24 mm); the same stiffness factors put on after the rest state was
  solved move it 3.67 mm.

**Repeatability, CPU and runtime.** `HairGroomCheck --variation 1` prints the checksum of the groom as the runtime loads it, and
`hair.load`'s reply has the same: `wcurly` `4bb1e0543fdf2f1f`, `wstraight` `94b0cacc881a94fc` (unvaried `6b78ed56ba1d1cbb`,
`dfb5b7cb8d9f163d`; seed 2 `02e97ee781369fa1`). On the GPU (`wcurly`, `wind_steady`, the pull on, steps aligned): the same seed
in two runs differs by at most 6e-8 m in the mean deviation and 5e-7 m/s in the mean speed (rounding); seed 2 by 4e-4 m and
6e-3 m/s.

### Results

Grooms `curly` (radial), `wcurly` and `wstraight` with the body; cases `shake_hard`, `turn`, `wind_gust` (`drop` left out: its
return to the start is a 44 cm lift, a different motion); each motion three times without a reset
(`HAIR_STRESS_REPEAT=3`); one run a configuration; V0 no variation, V1 the preset (seed 1). The spread is how far each settled
state's guide points are from the first settled state's (offsets from the rigid pose, mean over the points, the larger of
repeats 2 and 3; the largest point's in brackets).

**With the shape pull (the default, 0.005):**

| groom, case | spread V0 / V1, grid on (mm) | spread V0 / V1, grid off (mm) | settle V0 / V1, grid on (s, mean) | strain max V0 / V1 |
|---|---|---|---|---|
| curly shake_hard | 0.013 (52) / 0.012 (44) | 0.013 (49) / 0.004 (16) | 0.85 / 0.87 | 0.31 / 0.13% |
| curly turn | 0.006 (37) / 0.007 (40) | 0.002 (22) / 0.008 (42) | 0.87 / 0.85 | 0.25 / 0.14% |
| curly wind_gust | 0.001 (4) / 0.003 (42) | 0.010 (47) / 0.007 (46) | 0.70 / 0.70 | 0.44 / 0.39% |
| `wcurly` shake_hard / turn / gust | 0.000 (0.3) / 0.000 (0.2) | 0.001 (0.4) / 0.001 (0.3) | 1.33 / 1.37 | 0.16 / 0.06% |
| `wstraight` shake_hard / turn / gust | 0.000 (0.1) / 0.000 (0.1) | 0.001 (0.1) / 0.001 (0.2) | 1.72 / 1.87 | 0.24 / 0.30% |

The pull returns every groom to one state, varied or not: the Yuksel grooms to within a third of a millimetre at the worst
point, the radial curly groom with a few guides (tens of millimetres) landing on another side of a neighbour in either
configuration. Nothing lingered (0 of 27 settled windows in each configuration), no end state penetrates. **The grid and the
variation:** the grid's mean velocity change per point is the same within 10% with and without variation (`wcurly` shake
0.053 / 0.052 m/s, curly 0.041 / 0.048): 10% radius variation does not make neighbours disagree enough for PIC to fight it,
and turning the grid off changes the spread no more than run-to-run. The curly groom's fastest point takes longer to settle
with variation (0.75 to 1.53 s after the shake, 0.75 to 2.12 s after the turn, grid on): its softest guides swing longer.

**With the pull off** (`BR_HAIR_ROD_SHAPE_COMPLIANCE=0`, `rod_stick`, 8 substeps; `shake_hard` and `turn`; the pull-off
criteria):

| groom, case | spread V0 / V1, repeats 2 and 3 (mm) | largest point V0 / V1 (mm) | end states V0 / V1: moved, resting, floating | cells / gyration after V0 / V1 |
|---|---|---|---|---|
| curly shake_hard | 0.136, 0.142 / 0.115, 0.154 | 291 / 235 | 29, 10, 18 / 31, 9, 21 | 0.981 / 0.9990 ; 0.979 / 0.9987 |
| curly turn | 0.085, 0.112 / 0.114, 0.148 | 230 / 271 | 22, 1, 21 / 26, 2, 24 | 0.981 / 0.9989 ; 0.976 / 0.9987 |
| `wcurly` shake_hard | 0.003, 0.003 / 0.003, 0.004 | 0.7 / 1.3 | 0 / 0 | 0.990 / 0.9993 ; 0.992 / 0.9993 |
| `wcurly` turn | 0.002, 0.003 / 0.003, 0.003 | 0.5 / 0.4 | 1, 1, 0 / 0 | 0.993 / 0.9993 ; 0.994 / 0.9993 |
| `wstraight` shake_hard / turn | 0.001 / 0.001 | 0.3 / 0.7 | 0 / 0 | 0.991-0.993 / 0.9999 both |

- **Spread.** The radial curly groom settles into nearby states that differ (0.1 to 0.15 mm mean, a few guides 20 to 30 cm, the
  floating ones of this non-physical groom flipping over), and about as much without variation as with it (turn +30%, shake
  the same). The Yuksel grooms, lying on the head, come back to one state within a millimetre either way: what holds them is
  the head and static friction, not their material. **Variation at the roadmap's spreads does not by itself give history:**
  each guide still has one equilibrium near its groomed shape, now its own one. History comes from contact and friction
  (S7's and S8's ties and body), with variation deciding which neighbour goes where.
- **Start.** `wcurly` 0.770 to 0.755 m/s, `wstraight` 0.551 to 0.625 m/s at step 2 (contact settling at the sphere head, as
  S4f); the radial curly groom 0.098 to 0.292 m/s and still 73 mm/s two seconds in (11.6 without variation): its softest guides
  (stiffness factor down to 0.54) are less stable on a rising, unsupported curl, which the rest state makes an equilibrium but
  not a stable one (S4f's buckling). With the pull on, curly starts at 0.207 against 0.184 m/s and is still within 2.4 mm/s.
- Lingering 1 of 3 on curly `shake_hard` in both; no penetrating end state.

**Look** (solo, `HAIR_STRESS_LEAN` off, two seconds after the start, the camera 0.7 m from the head's axis):
`look\wcurly_variation_sheet.png` and `look\wstraight_variation_sheet.png` in the step's tools (left no variation, middle the
preset, right the guides coloured by their stiffness factor, blue at a half, red at twice: the correlated clumps).
The render strands barely change: the mean grey difference is 1.4 levels on `wcurly` (0.6% of the pixels by more than 20)
and 0.2 on `wstraight`; close up (`look\wcurly_zoom.png`) individual curls at the tips differ, nothing reads as more natural.

### The volume measure, and the compression-only pressure

Every case now reports `volume_before` and `volume_after` (`Volume` in `hair_stress.cs`): in the settled guide dump, the 1 cm
cells the guide segments touch, the guides' radius of gyration about the head's centre and their mean height, each against the
rigid pose (the groomed shape) in the same dump, and the share of guide points that changed 1 cm shell about the head's
centre. With the pull off, releasing the groom keeps 99.2 to 99.6% of the cells and 99.93% or more of the gyration; after the
shake or the turn 97.6 to 99.4% of the cells (the radial curly groom least). S5's pressure at 10 m/s^2 (threshold 1.25 times
the rest frame's densest cell) changes none of it to three digits: its mean velocity change is 1e-5 to 7e-4 m/s a point. The
hair does not compress below the rest frame's density under release or these motions; it sags and spreads where it is not
supported, which a compression-only pressure does not resist. The pressure stays an option; a test of it needs a case that
compresses hair (a groom pressed against the body or a hat, S8).

### Cost

Statistical profiler, solo, body colliders on, every guide simulated, `Hair::Simulate` ms at rest / shaking / gusts
(`results\cost_default_s6V0.json`, `_s6V1.json`):

| groom | no variation | the preset |
|---|---|---|
| curly | 3.45 / 4.52 / 4.26 | 3.60 / 4.99 / 4.43 |
| `wcurly` | 2.13 / 3.37 / 2.31 | 2.20 / 2.95 / 2.37 |

The per-frame work is the same (one more row read a guide); the varied curls resample to slightly fewer guide points (curly
91,534 to 90,887, `wcurly` 51,814 to 51,695). At rest the varied grooms cost 3 to 4% more (0.07 to 0.15 ms: softer guides take
more of the adaptive and Newton steps); under motion one run either way (+10% curly shake, -12% `wcurly` shake). Build (CPU
tool): `wcurly` 0.3 to 1.8 s, `wstraight` 0.2 to 0.6 s, on one thread (every strand's centre line three times, and 64 features
a draw); threading it over strands is straightforward if it matters.

### Proposed default

**Off.** At the roadmap's spreads the variation does not look better (the render strands hardly change), does not make the
settled states differ more with or without the pull (contact and friction decide that), costs 3 to 4% at rest and 1.5 s more
to build `wcurly`, and makes the
radial curly groom's start worse with the pull off. It stays an option: `hair.load {variation: true}` (the preset) or its
fields, and `HairGroomCheck --variation 1`, deterministic for a seed on the CPU and the GPU.

### Scenarios and checks

- `HairCoreTests` passes (`ctest -R HairCore`), with `HairVariationTests.cpp` (above).
- `hair_stress.cs`: `HAIR_STRESS_VARIATION`, `HAIR_STRESS_REPEAT` (each case's `repeats`), `volume_before` and `volume_after` on
  every case. The default suite and `hair_sim.cs` pass (the default arithmetic is unchanged: the friction factor is 1, the
  stiffness rows are what they were).
- `HairGroomCheck`: `--variation`, `--var-*`, the checksum and the factors in its summary, and per-guide columns `var_stiffness`,
  `var_stiffness_rel` (for the guide view: 0 at half, 0.5 at 1, 1 at twice), `var_friction`, `var_mass`.

### What is still open, for S7

1. **History needs contact.** With the pull off the Yuksel grooms come back to one state whatever their material: they rest
   on the head held by static friction. Ties, bundles and the body mesh (S7, S8) are where settled states can differ; variation
   is ready to decide which neighbour goes where once they exist.
2. **Per-region settings.** One correlation length and one set of spreads per groom. Regions (a fringe stiffer, the nape
   curlier) need region ids in the source; the field takes a length per quantity easily.
3. **Drag** is not varied (per unit mass it goes with `1/r` to `1/r^2`); the render widths are not either. Both are one line
   each in `VariationOfGuide` and the builder.
4. **Unstable rising curls** (the radial curly groom, pull off): the softest varied guides make S4f's buckling worse at the
   start. A stability check after the inverse (S4b's `RodStabilityCheck`, off by default) would stiffen them; or the bound on the
   stiffness factor could depend on how far a guide rises above its root.
5. **Pressure** needs a compressing case (hair pressed by the body or a hat, S8) before it can be judged.

## Ties, bundles and braids (S7)

Built and measured 2026-11-30 (step S7 of the simulation rework, on the `rod` solver with the default pull and S5's grid):
hairstyles held by ties, pins and bundles, as local mechanical constraints on the guides (the roadmap's item 5), not as a
second groom target. Raw results and the tools are in the S7 scratch folder (`hairS7`, durable copy `hair_tools\hairS7`).
Runs were short (one groom a launch, 1.5 s phases, two instances at once for correctness, cost solo).

### The rig

[`GroomSource.h`](../Plugins/Hair/include/Hair/GroomSource.h) holds the rig an importer or a generator gives the builder:

- **Ties** (`GroomTie`): a ring at `center` with an `axis` (the direction the tied hair leaves it) and an inner `radius`,
  `mode` locked or sliding, `attach` to the groom's transform (the head or bone the groom follows) or free (moving with its
  members), Coulomb's `static_friction` and `kinetic_friction` of the ring on the hair, and `grip`, the normal force it presses
  each member guide with (newtons). Members are strands (`strandTies`, with the arc length where each crosses the ring,
  `strandTieArcLengths`) or bundles at an arc length along their rods (`GroomTie::bundles`). A strand passes through one tie, a
  rod through any number.
- **Pins** (`GroomPin`): an arc-length range `[from, to]` of strands held to the transform; `to` below 0 means up to the strand's
  tie, `tie` the members of one tie (released with it) or -1 every strand.
- **Bundles** (`GroomBundle`): a centre rod (`rod`, root first: where the members join it), a `radius`, the fibres it holds
  (`fibre_count`) and their `bonding_exponent`; members carry the bundle (`strandBundles`), the arc length at which they join it
  (`strandBundleArcLengths`, their parameter) and their offset in the rod's frame there (`strandBundleOffsets`).

**The sidecar.** Any `.hair` or `.abc` groom file may have a JSON rig next to it, `<file>.rig.json` (`GroomRig.h`,
`ReadGroomRig`, `LoadGroomRigFile`; `hair.load {rig}` gives one inline, as an object or its text, for any source but a
`.groom` file, which keeps the rig it was built with). Positions and lengths are in the groom's space as the builder gets it
(after the file's `unit_scale`, axis turn and `offset`):

```json
{
  "ties": [ { "center": [0.0, 0.03, 0.10], "axis": [0.0, -0.29, 0.96], "radius": 0.012,
              "mode": "locked", "attach": "transform", "static_friction": 0.4, "kinetic_friction": 0.3, "grip": 0.02,
              "strands": "through",
              "bundles": [ { "bundle": 0, "arc_length": 0.12 } ] } ],
  "pins": [ { "tie": 0, "from": 0.0, "to": -1 } ],
  "bundles": [ { "rod": [[0, -0.01, 0.1], [0, -0.05, 0.105], [0, -0.09, 0.11]], "radius": 0.007,
                 "fibre_count": 3000, "bonding_exponent": 1.5, "guide_strand": -1, "strands": [12, 13, 14] } ]
}
```

A tie's `strands` is `"through"` (every strand whose polyline crosses the ring's plane within its radius, at its first such
crossing) or a list of strand indices (each at its crossing of the plane, else its point nearest the centre). A bundle's
`strands` is a list; each joins the rod at its point nearest the rod's root. Every field but the positions has the default shown
in `GroomSource.h`. A malformed rig is refused with the reason (`hair.load` fails).

**Generators.** `GeneratePonytail` and `GenerateBraid` in [`ProceduralGroom.h`](../Plugins/Hair/include/Hair/ProceduralGroom.h)
(`hair.load {procedural: {style: "ponytail" | "braid", ...}}`, fields `tie_direction`, `tie_distance`, `tie_radius`,
`tail_direction`, `tail_spread`, `tie_mode`, `tie_attach`, `tie_grip`, `tie_static_friction`, `tie_kinetic_friction`,
`pin_scalp`, `scalp_points`, `guides`, and for the braid `bundle_radius`, `braid_period`, `braid_length`, `tuft_length`,
`bundle_fibres`, `bundle_bonding`, `cross_ties`). The ponytail lays each strand over the scalp from a root on the cap to the
ring (along the great circle toward the tie, 3% of the radius above the sphere, rising to the ring in its last part), through
the ring at an offset in its disc, and lets it droop and fan out from there; the first `guides` strands are flagged as guides,
and the hair before the tie is pinned unless `pin_scalp` is false. The braid gathers three bundles at a tie at the nape, weaves
their centre rods (bundle `b` at phase `2 pi b / 3`: a figure of eight, 1.6 bundle radii across and 0.8 through at twice the
rate, drawn together at the end), ties the rods together every third of a period (free ties) and at the end, and lays each
member around its rod at a fixed offset in the rod's rotation-minimizing frame, ending in the tuft.

### What the builder does with it

`BuildGroom` ([`GroomBuilder.cpp`](../Plugins/Hair/src/GroomBuilder.cpp)) changes only where a strand is not free from its root:

- **Guides.** A bundle's guide is one member (`guide_strand`, else its first), flagged; with bundles the guides are the flagged
  strands only (a member that is not the bundle's guide must not be simulated on its own). Otherwise the guide set is as before
  (flagged strands rank first).
- **Binding by rig.** A strand binds only to guides of its own key (its bundle, else its tie, else none: `RigKey`), and a guide's
  parents in the level below likewise where that level has any: no render strand blends hair inside a tie with hair outside
  it. A bundle member binds to its rod alone, with weight 1, and follows it around the rod's material frames (the rod
  skinning, which carries twist): members are evaluated around the rod frame.
- **Guide geometry** (`BuildRigGuide`). A tied guide is its strand resampled with a point exactly at the tie and at each pin's
  ends (`ResampleWithKnots`: equal arc lengths within each piece, pieces taking segments by length); the free part keeps the
  segment count S4f's resampling gives the guide, the pinned part gets its share on top. A bundle's guide is its rod with a
  point at each tie along it.
- **Constraints** (`HairGuideConstraint`, by rank, `.groom` array `GuideConstraints`): the pinned points (a mask, bit `i - 2` as
  the rod's own masks), the points held by ties (the k-th by tie `tie + k`: a rod's ties are consecutive), the guide's tie
  parameter (where its tie point is, as a share of its points; 0 for a rod, whose root is where its members join it) and a
  bundle's radius. A tie on the transform pins its tie point.
- **Render strands.** `HairStrandRecord::tieParameter` (where the strand meets its tie or bundle, a share of its arc length) and
  `bundle`, in what were its pads. The evaluate pass samples each guide at the strand's parameter mapped piecewise, `[0, t_r]`
  onto `[0, t_g]` and the rest onto the rest, so the strand's tie crossing meets its guide's (a member's part before the rod maps
  onto the rod's root and follows it rigidly).
- **Rest state.** The rod's rest state is solved for the part of a guide after its last pinned point (`GuideRestStart`: that
  point and the one before are the part's kinematic root); the pinned rows hold nothing. The inverse takes the whole guide's
  mean chord for its bend compliance (`RodInverseSettings::materialLength`), as the solver has it.
- **Bundles' material.** A rod's rows take the bundle's stiffness over the groom's, `N_b^(b_b - 1) / N^(b - 1)` (bend and twist
  stiffness over mass; 5.9 for the braid's 3,000 fibres bonded at 1.5), and its fibre count's mass for the grid.
- **Ties and bundles** as built: `HairTie` (48 B; the grip stored over the guides' linear density, so the shader divides by a
  segment's length for an acceleration) and `HairBundle` (16 B).
- **Validation** (`ValidateBuiltGroom`): constraint rows for every guide or none, masks inside the guides, tie ranges in range,
  at most 32 ties (`HAIR_MAX_TIES`: a release mask per instance), and **a free tie's members in one block of 32 ranks** (one wave
  of the simulate pass; below).

`.groom` schema 6 (header 320 bytes): the three arrays and the strand record's two fields. Clustering, ranking, bounds and LOD
are unchanged: clusters still group by root and tip, which keeps a tail's strands together; bounds cover every point; the LOD
drops strands by rank within clusters, and a tied strand's guides are what keep it tied.

### The constraint formulation, and why

The roadmap's warning holds: a tie couples guides, so it is not a row of one guide's banded solve. Three formulations were
measured on the CPU first (`HairTieTests.cpp`, the rod's CPU substep split in three, `SubstepSolve`, `SubstepStretchPass`,
`SubstepFinish`, so that a tie can act between the strands' parts), on a ponytail of 200 strands, every one a guide, 9 cm head,
`shake_hard`:

| free tie (ring moves with its members) | containment past the radius | strain max | tips from the coupled run |
|---|---|---|---|
| projected in every substep, before each stretch pass (chosen) | 5.07 mm | 0.67% | - |
| the same and once more after the last pass | 0 mm | 16% | - |
| the same with the tie points anchors of the stretch passes | 0 mm | 86% | - |
| lagged a frame (the ring from the frame's start, moved on at its velocity) | 14.2 mm | 10.7% | 18.5 mm |
| none (the strands alone) | 65 mm | 0.06% | 19.8 mm |

So: **a tie on the transform is a pin, inside the banded solve; a free tie is a Jacobi projection in every substep.**

- **Pins** (and a locked tie on the transform) are kinematic points: each substep puts them on the substep's rigid pose (the
  pose path, as the shape pull's goal), the integration, the pull, the projections and the collisions leave them, and in the
  solve they meet the rows through `W = 0` (the held point's path of S3/S4e, with no contact). Rows over pinned points only are
  left out (an anchor's compliance), the stretch passes take them as anchors (the bounded, weighted path), and a frame whose
  segment lies between pins is held as the root's is. Two of these were found on the CPU: without holding the pinned frames the
  pinned run was a chain of torsion springs and the tail's rest twist turned it (19 mm of drift at rest, 0.28 mm held; the guides
  without the tie 0.38 mm); and a pin's reaction is a couple, so the load a tie carries is the sum over its clamp (the tie point,
  the pinned run before it and the kinematic points it reaches: `ClampReaction`, the shader's `clampFirst..clampLast`).
- **Free ties** (`HairProjectFreeTies` in [`hairSimulate.hlsl`](../Plugins/Hair/shaders/hairSimulate.hlsl)): before each stretch
  pass, each tie's member points are kept within its radius of their centroid, the corrections' mean taken off (the ring has no
  mass: the projection makes no net impulse), four Jacobi rounds. Its members share a wave (the builder keeps them in one block
  of 32 ranks), so the sums are wave intrinsics and need no barrier; the guides of such a wave all take its most substeps
  (`WaveActiveMax`), the only change to a guide's own schedule. A tie with more than 32 simulated members would need the lagged
  ring (worse on both counts above) or a per-substep dispatch: not built.
- **AVBD** (augmented Lagrangian) was not built: on the GPU the coupling's cost is the communication between guides, not the
  constraint's stiffness, and the projection above is already exact at its point. Its warm-started multipliers would be the way to
  make the free tie hard inside the solve (the 5 mm the passes leave); see "What is still open".
- **Sliding** (a tie on the transform, `mode` sliding): the tie point is pinned at its slot moved along the ring's axis by a slide
  `s` (kept between frames in its guide's row 0, `scratch0`). After each solve the clamp's reaction along the axis is the pull
  through the ring; past `mu_s` times the grip (an acceleration: grip over the linear density over the segment's length, times
  `h^2`) the slot moves by what is left after `mu_k` times it over the mass of the guide past the tie: Coulomb's law in one
  dimension, S4e's static and kinetic friction along the strand. At most a segment either way. The slide moves the clamp, not
  material: the segment between the pins stretches by it (it is not measured as strain), and released it snaps back.
- **Bundles** are guides like any other, at a collision margin of `collision_margin + radius` (the rod collides as a thick rod);
  ties along them are free ties. The braid's three rods are one wave.
- **Release** (`hair.tie {instance, tie, release}`, `HairRuntime::SetTieReleased`): a per-instance mask
  (`HairInstanceGPU::tieReleased`); a released tie's members lose their pins and its projection, and the guide is an ordinary
  guide from its root from the next frame.

Everything is the rod solver's: the `current` and `cosserat` solvers ignore the rig (their guides are free).

### CPU tests (`HairTieTests.cpp`, `HAIR_TIE_ONLY=1`, `HAIR_TIE_VERBOSE=1` prints the numbers)

Ponytail of 200 strands (every one a guide), head 9 cm, a neck capsule, 8 substeps a frame, the pull 0.005 unless said:

| test | result |
|---|---|
| builder: every guide through its tie at a knot, pins up to it, rest state from it | all 600 / 600 guides; crossing inside the ring (0.00 mm); `.groom` round trip, checksum equal |
| sidecar: the same tie read back as `"through"` | 600 of 600 strands, arc lengths within 0.000 mm; malformed rigs refused |
| braid build | 3 guides (the rods, 65 points), 16 ties, members bound to their rod alone, rod stiffness 5.9 |
| locked tie at rest, 1.5 s | drift 0.28 mm; the tie carries **0.992** of the tail's weight |
| locked tie, `shake_hard`, a 90 degree turn | containment 0 (pinned); strain max 0.00% / 0.00% |
| tie removed at rest, pull off / on | the tie's points fall 35.7 mm / 8.7 mm in 2 s; strain max 0.01%; end speed 0.07 / 0.009 m/s |
| sliding tie (grip 0.02 N a guide, `mu_s` 0.4: holds 8 mN; the tail weighs about 2 mN) | a pull at the tip of 0 / 3 / 12 mN: slides 0.000 / 0.000 / 8.0 mm in 1 s |
| free tie formulations | the table above |
| braid on `shake_hard` | the rods' points past a tie's radius: 0.00 mm with the ties, 0.53 mm without (stiff rods); strain 0.00% |

### On the GPU (`hair_ties.cs`)

[`hair_ties.cs`](../Scripting/Scenarios/hair/hair_ties.cs): one rigged procedural groom on `hair_stress.cs`'s head (the sphere
scaled to 9 cm, the neck capsule), every guide simulated, `frame_seconds` 1/60, through rest (1.5 s from the groomed shape),
`shake_hard` and 1.5 s still, a 90 degree turn in 0.5 s and 1.5 s held, for the sliding tie a pull along the ring's axis
(gravity turned onto it: 1 g, then 6 g, 1 s each, before the shake), and the release (every tie released, the pull turned off,
2 s). `HAIR_TIES_GROOM`: `ponytail` (8,000 strands, 32 guides, locked tie on the head, scalp pinned), `ponytail_free` (the free
tie, no pins), `ponytail_slide`, `braid` (3,000 strands, 3 rods, 15 free ties). Per-frame metrics in `<HAIR_TIES_OUT>_frames.csv`;
`hair.sim`'s new metrics `tie_containment` (the largest distance a free tie's member ended a substep past its radius, m),
`tie_load_share` (the clamps' vertical reaction over the weight of the guide points past them, the frame's last substep) and
`tie_slide` (m). Runner `ties.ps1` in the step's tools.

| groom | rest | `shake_hard` | turn | heavy pull | release | checks |
|---|---|---|---|---|---|---|
| ponytail (locked) | load share **0.987**, fastest 0.005 m/s | fastest 8.5 m/s, strain 0.00%, containment 0 | 1.25 m/s | - | 1.19 m/s, strain 0.04%, still swinging (0.19 m/s) after 2 s | 10 / 10 |
| ponytail_free | 0.005 m/s | containment **4.1 mm** past 12 mm, strain 0.35% | containment 0.02 mm | - | 0.02 m/s | 10 / 10 |
| ponytail_slide | load share 0.987 | after the pulls: 14.9 m/s, the slide to its limit (32.4 mm), strain 0.59% | 1.62 m/s | 1 g: **0 mm**; 6 g: **29.6 mm** | 4.4 m/s, strain 2.2% (the slid length snaps back) | 12 / 12 |
| braid | 0.001 m/s | 2.4 m/s, containment 0.00 mm | 0.49 m/s | - | no motion (stiff rods at rest) | 10 / 10 |

No guide was reset, no metric went non-finite, no stale guide rows. The tie's containment on the transform is exact (a pin);
the free tie's 4 mm is the stretch passes after its last projection, as on the CPU. A first sliding run moved the slot by the
whole excess impulse (a single point's mass): `shake_hard`'s swing slid it a segment in a few substeps and yanked the tail to
54 m/s; dividing by the tail's points gives the run in the table. Shaken before the pulls (an earlier run) the slot slid 6.5 mm and the
fastest point reached 7.5 m/s: the swing pulls harder than the grip, as a loose band would let it.

**Captures** (from behind and to the side; rest, mid-shake, end of shake, mid-turn, mid-release, end of release), in the step's
tools: `ties\ponytail_sheet.png` and `ties\braid_sheet.png`. The braid keeps its weave through the shake and the turn.

### Cost

Solo, the statistical profiler, `Hair::Simulate`, ms (`ties_cost.py`; every guide simulated; rest and a looping `shake_hard`):

| groom | guide points | rest | shake |
|---|---:|---:|---:|
| ponytail, locked tie, scalp pinned | 401 | 1.154 | 3.119 |
| the same strands untied (32 guides) | 288 | 0.559 | 1.597 |
| ponytail, free tie | 288 | 0.587 | 1.623 |
| braid (3 rods, 15 cross ties and the end tie) | 195 | 5.129 | 4.403 |
| braid, the end tie only | 195 | 4.547 | 3.713 |
| the braid's strands untied (3 guides) | 62 | 1.077 | 2.879 |

These grooms are one or two thread groups: the pass takes as long as its longest guide, not its total work. The free tie costs
5% (the wave sums); pinning the scalp costs the pinned points (39% more, still solved, at `W = 0`) and the weighted stretch
path; the braid's cost is its 65-point rods (a rod's resolution is the generator's: 64 segments for 30 cm; 32 would halve it) and
its 15 cross ties 0.6 to 1.0 ms.

### Scenarios and checks

- `HairCoreTests` passes (`ctest -R HairCore`), with `HairTieTests.cpp`; the CPU substep's split and pins change nothing without
  a rig (the rod tests' numbers are unchanged).
- `hair_ties.cs` for the four grooms (above). `hair_sim.cs` (67 / 67) and `hair_stress.cs`'s default suite (41 / 41) pass.
- Default arithmetic is unchanged without a rig (every new branch is off: no pins, no free tie member, the remap the identity),
  so the full regression was not run.
- LOD and view-following: the tied grooms have one guide level (32 guides, or the 3 rods), so the simulation LOD is on or off; a
  tied render strand dropped by LOD loses nothing (its guides keep the tie). Not measured: a tied groom with guides in several
  levels (a level above 0 is evaluated from its parents of the same tie, which do not hold its pins).
- The grid (S5) counts each guide's points once (pins included: their mass is real hair), so tied hair is not counted twice.

### What is still open

1. **Free ties larger than a wave.** A tie with more than 32 simulated members (a full-density ponytail with thousands of
   guides) needs another formulation: the lagged ring is worse on both counts (table above); a dispatch per substep, or
   AVBD-style warm-started multipliers inside each guide's solve, are the candidates. The builder refuses such a groom.
2. **The free tie inside the solve.** The 4 to 5 mm a free tie's members leave its radius under `shake_hard` is what the stretch
   passes do after the projection; a stiff attachment row in the solve (the S4e weights) would remove it.
3. **Sliding moves the clamp, not material.** The tail's rest length is not lengthened by the slide; the pre-tie part keeps its
   shape; released, the slid length snaps back (4.2 m/s). Material flow through the ring (a moving crossing coordinate) and a
   grip from the radial reaction (the hair pressed against the ring) are not built.
4. **Pinned points are still solved** (at `W = 0`): starting the solve at a guide's rest start would make a pinned scalp free.
5. **For S8:** the scalp part of a ponytail lies on the sphere at 3% of its radius; a head mesh will want the generator to lay
   it on the mesh. Render strands of the pinned part follow their guides rigidly; physically guided interpolation (S8) applies
   to the tail only.
6. **For S9:** ties tie guides of one level; a crowd tier that drops guide levels must keep each tie's members (the roadmap:
   "preserve an accessory's kinematic constraint even at low LOD"); the braid's rods are latency-bound (one wave), so many
   braided characters batch well but one costs its rods' length.
7. **Not built:** a bun, elastic bands (a radius DOF), crossing order and unbraiding (the braid is three stiff rods held
   together, its weave in their rest shapes), ties attached to a bone other than the groom's, the `current` and `cosserat`
   solvers' rigs, a free tie's orientation (its members are kept near their centroid, not at fixed offsets).

## Mesh collision (S8a)

Built and measured 2026-11-30 (step S8a of the simulation rework, on the `rod` solver with the default pull and S5's grid):
guides collide with a character's own mesh, through a signed distance field of a decimated, skinned copy of it, beside the
capsules and spheres. Raw results and the tools are in the S8a scratch folder (`hairS8a`, durable copy `hair_tools\hairS8a`).
Runs were short (one or two grooms a launch, two instances at once for correctness, cost solo).

### What changed and why this form

- **A collision proxy kept at import, by the renderer (the one core change).** A mesh keeps no CPU geometry after upload,
  so the copy has to be taken while the importer still has it: [`Extensions/MeshCollisionProxy.h`](../BasicRenderer/include/BasicRenderer/Extensions/MeshCollisionProxy.h)
  (`docs/renderer-architecture.md`, "Mesh collision proxies"). A plugin asks for it **by source file, before the model is
  loaded** (`hair.mesh_proxy {source, triangles}`), because the mesh exists before any entity and is shared by every entity
  made from it; it finds it **per entity** afterwards, through the entity's meshes. The proxy is welded, decimated with
  `meshopt_simplify` (4,096 triangles by default) and keeps each vertex's four strongest skin influences. Off by default:
  without a request nothing is read or kept. On a CLod cache hit the source is read for the proxy alone and dropped, so the
  mesh is built exactly as a hit builds it.
- **One field per instance, in its entity's mesh space.** `hair.mesh_collider {instance, entity, voxel, max_resolution,
  margin, solve}` gives an instance a mesh collider: the proxies of that entity's meshes merged into one mesh, its field a box
  of cells around the proxy's bounds clipped to the groom's reach (S5's `gridRadius` about the groom's middle, when the
  collider's entity is the instance's own and so shares the groom's space), grown by the margin (2 cm), at `voxel` metres (4 mm)
  at the entity's scale, coarser where a side would need more than `max_resolution` cells (160) or the box more cells than the build's scratch (1 M). In mesh space the entity's own
  rigid motion is the simulate pass's pose path, exactly as for capsules (each substep's interpolated pose; S4d), so a field
  is built **once** for a rigid entity and again only for a skinned one whose pose changed in a frame its instance is
  simulated. A skinned collider has two field slots: the frame before's stays, and a query lerps the two by the substep's
  frame share. That is the sweep for the skin's own motion (a head joint turning within the entity); fast whole-character
  motion is the pose path's and needs nothing from the field.
- **Built on the GPU** (`Hair::MeshField`, [`hairMeshField.hlsl`](../Plugins/Hair/shaders/hairMeshField.hlsl), before the grid
  and simulate passes): the proxy skinned by the entity's bone palette, every triangle splatted into the cells within 2 voxels
  of it (an atomic minimum of distance and triangle: those cells get their nearest triangle exactly), a jump flood of triangle
  ids over the rest (JFA+1: steps from the box's largest power of two down to 1, then 1 again), the **winding number along z**
  (each triangle's crossings with the columns of cell centres, summed up each column), and each cell's distance to its
  triangle, negative where its winding is above 0. The arithmetic is one text for C++ and HLSL,
  [`HairMeshFieldShared.h`](../Plugins/Hair/include/Hair/HairMeshFieldShared.h); [`HairMeshField.cpp`](../Plugins/Hair/src/HairMeshField.cpp)
  builds the same field on the CPU (the tests, the rest-state inverse, the groom fit).
- **The sign is the winding number, not the nearest feature's normal.** The first build signed each cell by the angle-weighted
  pseudonormal of its nearest feature (Baerentzen and Aanaes 2005), which is exact for one closed surface. The test bust is a
  union of closed parts (body, two ears, a collar), and a point inside the chest that is nearer to the collar ring's surface
  than to the chest's took the collar's "outside": cells 6.6 mm apart read +24.7 and -20.4 mm, and guides fell through
  (below). The winding number is right for any union of closed, consistently wound parts, overlapping or not. **Open
  meshes:** a column through a hole takes the winding of the part it misses; everywhere else the sign is right. The bust's
  torso is cut by a horizontal plane, which no column (along z) passes through, so its field is right everywhere; a mesh open
  where z-rays pass (a garment's sleeve end facing forward) would need its holes closed or another axis.
- **Queries** ([`hairMeshField.hlsli`](../Plugins/Hair/shaders/hairMeshField.hlsli)): the trilinear distance and its trilinear
  gradient, in mesh units, scaled by the entity's scale; outside the box, far (no contact). The contact normal is the gradient.
- **In the solver, the field is one more collider** ([`hairSimulate.hlsl`](../Plugins/Hair/shaders/hairSimulate.hlsl)): it takes
  the instance's collider slot after its capsules (`HairColliderMotion::kind`, so an instance keeps at most 7 capsules beside
  it), and one function, `HairColliderGap`, gives every caller the gap, the normal and the surface point for either kind: the
  rod's projections, contact normals, contact admission, the static hold, the collide passes, the trace and the metrics
  (S1's unilateral contact, S4c's admission and S4e's friction run unchanged on it). A field's surface point is found by up to three Newton
  steps along the gradient (a trilinear field's gradient is shorter than 1 in creases and by thin parts, where one step of the gap
  left points 2 mm inside); a point more than 1 mm out takes one step. **Friction's surface motion** is the field frame's rigid
  motion over the substep (`HairColliderSurfaceStep`, the pose path's) plus, for a skinned collider, the motion of the material
  point on the nearest cell's triangle between the two builds (`HairColliderDeformStep`, by barycentrics). The substeps count
  the field's travel: the furthest a corner of its box moves rigidly and the furthest a proxy vertex moved by skinning.
- **Tunnelling.** Capsules keep their previous-pose sweep (S3). For a field, a guard in the rod's first projection
  (`HairFieldPathCrossed`): when a point's substep path from where it started to where the integration took it has both ends
  outside but a point at a quarter, half or three quarters inside the mesh itself (not only its margin: a point sliding over a
  convex surface cuts its chord into the margin), or its ends lie on opposite sides of a sheet thinner than a voxel, it is put
  back at the last sample outside before the projection. `count_tunnels` counts the guard's catches as `tunnels`.
- **Metrics measure against the mesh.** The evaluate pass's strand clearance (`strand_collider_distance`,
  `strand_inside_vertices`, `strand_inside_strands`) is against the mesh collider alone when an instance has one; with
  `solve: false` the mesh collider is measured but not collided with, so capsules can be compared against the mesh they stand
  for on the same scene. The evaluate pass reads the field at the frame's pose (`HairMeshFieldDistance`): what S8b's
  interpolation needs is readable there.
- **Grooms built at load are fitted to a scalp mesh** (`hair.load {scalp: {source, center, shell, fit, bind}}`, the proxy of a
  model already loaded): `FitGroomToScalp` moves each root onto the mesh along the ray from `center` (the outermost surface within
  `shell` of the farthest root: over an ear, not under it), lays the strand's points within `shell` of where the roots lay on a
  smoothed copy of that surface (a box blur over about 8 degrees, so an ear's outline does not kink the hair), blending into the
  root's move further out, and pushes every point out of the whole mesh along a CPU field's gradient to a clearance (2% of the
  root's distance). With `bind` the groom is built with the mesh as its `ScalpMesh`, so every root takes the mesh's joints and
  weights: **per-root attachment for grooms built at load** (the gap noted under Attachment), on any skinned model whose source
  was asked for. `hair.load {yaw_degrees}` turns a file groom about +Y (a model facing +x onto a mesh facing -z).
- **The rest-state inverse sees the mesh** as it sees capsules: `hair.load {rod_inverse: {mesh: true}}` adds the scalp mesh's
  field (built on the CPU at rest in groom space, 6 mm cells) to its colliders; `ContactAt` takes its gradient as the contact
  normal. The stability check does not see it (its CPU substep has capsules only).

### The test bust

No skinned head-and-shoulders model was in the tree, so `make_assets.py` makes one (`bust()`; `bust.glb` and `bust_turn.glb` in
`Scripting/Scenarios/assets`, 300 KB each), in the stress scenarios' head units (the sphere's: the entity is scaled by 0.18):

- **The body**: one surface of stacked elliptical rings from the crown through the head (9.4 cm from the centre to the crown,
  10.8 cm to the chin, 8.3 cm to each side, 9 cm to the brow and 9.4 cm to the back: near the 0.5 sphere the procedural grooms
  grow on and the 8.8 cm sphere the Yuksel models' roots lie on, so that a fitted groom moves less than a centimetre; the
  first version's 10.4 cm crown moved the Yuksel roots up to 2.2 cm and kinked them), a 5.4 cm neck, shoulders 36 cm across
  and a torso cut open 61 cm under the head's centre (a horizontal cut: the open-mesh case).
- **Two ears**: closed flaps 5.4 mm thick and 6 cm tall, about 3 mm off the head's sides, tilted out at the top: the groove behind
  an ear is narrower than two collision margins (hair cannot rest in it).
- **A collar**: a closed ring of 1.1 cm tube sunk into the neck 16 cm under the head's centre, standing 7.7 mm out of it (a thin ridge;
  a first collar 1.5 cm off the neck left a passage hair could not rest in: "Thin parts" below).
- **Skin**: joints chest, neck and head; the head part follows the head, the neck blends from the chest to the head, the
  shoulders, torso and collar follow the chest. `bust_turn.glb` adds a looping 4 s clip that turns the neck joint 60 degrees
  either way (the head with it, the neck's skin twisting).

8,256 triangles; the proxy keeps 4,096 (`meshopt_simplify`), with the torso's 64 open edges.
`hair_stress.cs` runs on it with `HAIR_STRESS_MESH` (`mesh`: the mesh collider alone; `capsules`: four capsules fitted inside it,
head, neck, shoulders and torso, with the mesh collider measuring only), `HAIR_STRESS_BUST=turn` (the clip; case `animate`
watches it), `HAIR_STRESS_VOXEL`, `HAIR_STRESS_FIELD_MAX` and `HAIR_STRESS_PROXY_TRIANGLES`, and the diagnostics
`HAIR_STRESS_FIELD_DUMP`, `HAIR_STRESS_START_DUMP` and `HAIR_STRESS_TRACE_START`. On the bust every groom is fitted to the scalp
(`hair.load scalp`), the procedural ones generated over the bust's capsules (their obstacles), the Yuksel ones turned to face it
(`yaw_degrees` 90), and there is no body entity: the bust's body moves with its head.

### Results: the start, penetration and settling (one run a configuration)

`hair_stress.cs`, the default solver and controls, 4 substeps, one run each; "mesh" the bust with its mesh collider alone,
"capsules" the same bust and grooms with four capsules fitted inside it (the mesh collider measuring only), "sphere" the
existing scenario (the 9 cm sphere, the neck capsule and, for `shoulder` and the Yuksel grooms, the body capsules). Penetration is
the evaluate pass's strand clearance against what the instance measures: the mesh in "mesh" and "capsules" (so those two
compare what a viewer sees on the bust), the sphere and capsules themselves in "sphere" (not comparable with the other two).
Raw files: `hairS8a\results\qh` (`s8_table.py`).

**The start** (the fastest guide point over the first 2 s from the groomed shape, m/s; every groom at rest by 2 s):

| groom | sphere | bust, capsules | bust, mesh |
|---|---|---|---|
| `combed` | 0.299 | 0.567 | **0.108** |
| `shoulder` | 0.469 | 1.008 | **0.055** |
| `wstraight` | 0.400 | 0.980 | 2.497 |
| `wcurly` | 0.375 | 0.341 | **0.126** |

On the mesh the procedural grooms start 3 to 9 times calmer than on the sphere: hair laid on the scalp is laid on a surface that
is there, where the sphere's 4 to 8 mm misfit (and the capsules' 1 to 2 cm) made it fall or be pushed. `wstraight`'s 2.5 m/s is
a few guides at the nape lying across the collar ridge, which slide off it in the first frames (it is at rest by 2 s).
Getting here took three fixes found by dumping the start (`HAIR_STRESS_START_DUMP`): the procedural grooms were generated
through the bust's shoulders (3.6 and 6.6 m/s; they now take the bust's capsules as obstacles and the fit pushes every point
and segment out of the mesh), the Yuksel grooms were moved up to 2.2 cm by a too tall head (6.5 m/s; the head was reshaped), and
hair hung through a first collar's 1 cm gap from the neck (below, "Thin parts").

**Penetration and settling** (inside strands: the largest share of drawn strands with a vertex inside, in a case; depth: the
deepest drawn vertex, mm; settle: seconds by the fastest point, "no" not within 6 s with the rest window's fastest point, m/s):

| groom, case | capsules: inside / depth / settle | mesh: inside / depth / settle | mesh: guide clearance mm, tunnels caught |
|---|---|---|---|
| `combed` shake_hard | 21.6% / 34.7 / 1.68 | **5.1%** / 26.0 / no, 0.112 | -0.73, 176 |
| `combed` turn | 57.5% / 32.7 / 1.68 | **23.7%** / 16.2 / 2.02 (rest 0.28) | -1.23, 67 |
| `combed` drop | 28.8% / 24.7 / 1.18 | **3.8%** / 19.2 / 1.15 (rest 0.43) | 1.73, 40 |
| `shoulder` shake_hard | 58.4% / 93.8 / no, 0.60 | **18.8%** / 26.9 / 1.75 | 1.85, 1 |
| `shoulder` turn | 93.3% / 76.1 / no, 1.20 | **31.5%** / 23.4 / 1.73 | 1.86, 3 |
| `shoulder` drop | 83.6% / 75.4 / 1.27 (rest 0.38) | **10.2%** / 17.6 / 0.93 | 2.00, 7 |
| `wstraight` shake_hard | 63.2% / 27.1 / 1.42 | **8.0%** / 11.1 / no, 0.205 | 0.35, 144 |
| `wstraight` turn | 92.6% / 37.9 / 2.30 | **46.2%** / 16.4 / no, 0.067 | 0.99, 37 |
| `wcurly` shake_hard | 21.0% / 40.6 / 1.10 | **8.7%** / 59.8 / no, 0.159 | 0.19, 87 |
| `wcurly` turn | 56.2% / 41.1 / 1.12 | **23.0%** / 22.1 / 1.10 | 1.92, 19 |
| `straight` shake_hard | 2.8% / 11.1 / 1.82 | 10.7% / 7.4 / 1.82 | 0.43, 24 |
| `straight` turn | 16.0% / 27.1 / 1.92 | **14.1%** / 11.5 / no, 0.197 | -2.39, 1 |
| `straight` drop | 10.4% / 20.0 / 1.82 | **2.0%** / 11.6 / 1.63 | 2.00, 0 |
| `wavy` shake_hard | 12.9% / 19.8 / 1.67 | 19.2% / 15.0 / 1.68 | 0.25, 57 |
| `wavy` turn | 30.1% / 24.4 / 1.80 | **11.7%** / 12.7 / 1.67 | -0.85, 0 |
| `wavy` drop | 5.0% / 21.7 / 1.57 | 6.1% / 18.8 / 1.32 | 0.53, 0 |
| `curly` shake_hard | 0.06% / 7.6 / 0.75 | 0.06% / 7.0 / 0.73 | 2.00, 0 |
| `curly` turn | 1.5% / 20.4 / 1.75 | 1.6% / 12.4 / 0.72 | 2.00, 0 |
| `curly` drop | 0.4% / 7.8 / 0.55 | 14.6% / 16.9 / 0.67 | 1.29, 4 |

- **What a viewer sees go through the bust** falls 2 to 8 times with the mesh on every groom that lies on it or reaches the
  shoulders (combed, shoulder, the Yuksel models), and the deepest drawn vertex is shallower in 17 of 19 cases. Capsules inside a
  real shape leave the hair a centimetre or two inside it wherever the shape bulges past them (the crown, the back of the head,
  the shoulders' slope), and the long grooms lie through the shoulders (84 to 93% of strands). The short radial grooms
  (`straight`, `wavy`, `curly`) touch little but the head and are about even; `curly`'s drop and `wavy`'s shake are worse on the
  mesh (interpolated curls between guides that do collide; S8b's interpolation is the fix for drawn strands).
- **Settling is worse on the mesh**: 5 of 19 cases do not settle within 6 s and two more settle with a guide still moving in the
  rest window (capsules: 2 and 1; the sphere: the `shoulder` groom's known lingering, S1), and the guides end a frame up to
  2.4 mm inside the surface in 4 cases (capsules never). Every lingering
  guide traced (`HAIR_STRESS_TRACE`, `tr_where.py`) is at an **ear**: a segment straddling the ear's front edge, one point outside
  it and the next in the 3 mm groove behind it, the two contact normals opposite, oscillating at 0.02 to 0.15 m/s. Point contact
  cannot hold a segment off a part thinner than the segment is long. Colliding segment middles as well (moving a segment out as a
  whole in every collide pass) was tried and made it worse (combed and shoulder no longer settled, 826 tunnels caught, strain
  27%) and was taken out; what it needs is segment contact inside the solve (open, below).
- **Tunnels caught** are the guard's catches (a path through the mesh put back where it entered), almost all at the ears and the
  collar ridge; on the sphere and capsules the previous-pose sweep catches none at these speeds (S3).

### Thin parts: the ears and the collar

- **The field resolves a part about two cells thick.** On the CPU (`HairMeshFieldTests.cpp`, a 5 mm flap): the inside reads
  -2.5 mm at 2 mm cells, -0.5 mm at 4 mm and +0.5 mm (no inside) at 6 mm; the gradient on either side always points away from it.
  With the 2 mm margin a part thinner than that still pushes points out to the side they are on; what it cannot do is stop a path
  through it, which is the guard's job, or hold a segment that straddles it (above).
- **A passage narrower than two margins and two cells is closed.** The first collar stood 1.5 cm off the neck: hair hanging
  through the 1 cm gap was in contact with both sides at once and never came to rest (2 to 3 m/s, traced), and a field of 4.6 mm
  cells saw neither surface where it is. The collar is now a ridge sunk into the neck (7.7 mm proud). The ears stand 3 mm off the
  head: that groove is closed to hair, and the lingering above is hair caught across an ear's edge.
- **Grooms are fitted through thin parts with a fine field.** The fit's push-out uses cells of a tenth of the shell (2.7 mm on
  the bust) and moves a segment whose middle is inside out as a whole; at a fifth (5.4 mm) the old collar's 9 mm tube was not
  seen and the Yuksel grooms started threaded through it.

### A head turn through long hair (the skinned bust)

`HAIR_STRESS_BUST=turn`: `bust_turn.glb`, whose clip turns the head 60 degrees either way every 4 s; the grooms on the head joint
(`bone: head`), the field built again every frame from the bone palette (two slots, blended by the substeps), the capsules of the
neck and the body following the entity and those of the head the joint. Case `animate` (4 s; the clip never stops, so its settle
checks fail by design):

| groom | capsules: inside strands / depth mm | mesh: inside strands / depth mm | mesh: guide clearance mm, tunnels caught |
|---|---|---|---|
| `shoulder` | 38.1% / 48.6 | **9.0%** / 26.7 | 2.00, 0 |
| `wstraight` | 23.4% / 22.3 | **6.1%** / 13.4 | 0.94, 23 |

The neck's skin twists between the chest and the head, which no capsule follows; the mesh collider does, and the hair turning
across the shoulders stays on them.

### Compression-only pressure (S5) in a compressed case

S6 found nothing compressed for the pressure to act on. On the bust the `shoulder` groom falls onto the shoulders in `drop`
(stopped at 6 g) and is dragged across them in `animate`: the densest grid cell rises to 1.16 times the rest frame's in the drop
and 1.03 times in the turn, under the 1.25 threshold, so `grid_pressure` 10 m/s^2 never acts; at a threshold of 1.05 it acts on 4
to 6 cells with a mean change of 1 to 2 mm/s, and the settled volume (S6's measure) is unchanged to 0.1%. Hair that falls on a
shoulder spreads over it rather than piles up; a case that compresses hair needs something to press it (a hand, a hat, a
pillow), which this scenario does not have.

### Field accuracy, memory and cost against resolution

**Accuracy** on the bust (GPU fields dumped at load, `hair.dump mesh_fields`, against the exact signed distance at 1,700 random
points within 1 cm of the surface; `s8_field_check.py`), and on the CPU for a head with an ear (`HairMeshFieldTests.cpp`,
`HAIR_MESH_FIELD_VERBOSE=1`):

| voxel | bust cells | bust error: mean / p95 / max mm | head+ear (CPU): mean / max mm, CPU build ms | sign errors |
|---|---|---|---|---|
| 2 mm | (over the scratch) | | 0.019 / 0.81, 3,530 | 0 |
| 3 mm | | | 0.037 / 1.00, 1,130 | 0 |
| 4 mm | 100 x 157 x 62 (0.97 M) | 0.039 / 0.122 / 1.47 | 0.061 / 1.88, 498 | 0 |
| 6 mm | 67 x 105 x 42 (0.30 M) | 0.075 / 0.212 / 2.35 | 0.107 / 1.66, 163 | 0 |
| 8 mm | 50 x 79 x 31 (0.12 M) | 0.121 / 0.327 / 3.72 | 0.263 / 4.36, 79 | 0 |

The largest errors are at the ears and the collar ridge (parts two cells thick). Every cell's distance is exact to its triangle
(the splat's band exactly, the flood's few misses far from the surface: 0 to 10 of 400 sampled cells, none within the band).

**Memory** (pooled, at the defaults): field cells 2,097,152 x 8 B (16 MB), the build's scratch 2 x 1,048,576 x 4 B (8 MB),
proxy vertices 65,536 x 48 B and two skinned slots of 16 B, triangles 131,072 x 16 B, the rows 1,024 x 80 B: 33 MB in all. The bust
at 4 mm takes 0.97 M cells (7.8 MB; twice that when skinned); the default box is capped at 160 cells a side and at the scratch
(1 M cells), coarsening the voxel to fit.

**Cost** (statistical profiler, solo, display awake, `stress_cost.py`; 2560 x 1600, every guide simulated, ms):

| groom, state | `Hair::Simulate` bust, capsules | bust, mesh | turning bust, capsules | turning bust, mesh (4.7 / 6 / 8 mm) |
|---|---|---|---|---|
| `straight` rest | 1.49 | 1.16 | | |
| `straight` shake | 2.37 | 2.41 | | |
| `straight` gusts | 1.74 | 1.81 | | |
| `shoulder` rest | 1.62 | 1.86 | 1.88 | 2.10 / 1.88 / 1.84 |
| `shoulder` shake | 4.12 | 3.41 | 3.25 | 3.49 / 3.74 / 3.67 |
| `shoulder` gusts | 2.05 | 2.11 | 2.03 | 2.03 / 2.26 / 2.22 |

- **The query costs about what four capsules do**: the simulate pass with the mesh is within -22 to +15% of the capsules' (one
  field query, eight cell reads and up to three Newton steps when a point is in contact, against four capsule tests), the
  differences mostly the substeps each collider's travel asks for.
- **The build**: `Hair::MeshField` for the `shoulder` groom's box on the bust, in every frame (`always_build`; the profiler's frames
  do not advance the clip, so the per-pose rebuild does not fire under it): **3.51 ms at 4.7 mm (0.74 M cells), 1.83 ms at 6 mm
  (0.30 M), 0.98 ms at 8 mm (0.12 M)**, about 4.7 ns a cell, mostly the jump flood (nine passes of 27 triangle distances a
  cell). A rigid entity's field is built once; a skinned one in each simulated frame its pose changed. The flood over every cell is
  the obvious saving (most cells are within a few centimetres of the surface, and none needs more than its band beyond the hair's
  reach), not taken in this step.
- The turning bust's frame is 4 ms longer than the rigid bust's with capsules too: the skinned mesh itself.

### Controls

| Field | Default | Meaning |
|---|---|---|
| `hair.mesh_proxy {source, triangles}` | 4,096 triangles | Meshes imported from now on from a file whose path contains `source` keep a collision proxy (0 stops asking). Before the model is loaded. |
| `hair.mesh_collider {instance, entity, voxel, max_resolution, margin, solve, always_build}` | 0.004 m, 160, 0.02 m, true, false | The instance's mesh collider: `entity`'s proxies (empty: none). `solve: false` measures it (the strand clearance) without colliding; `always_build` builds the field in every simulated frame (for measuring the build). With `instance` alone: its status (`state` pending/ready/failed, `proxy_triangles`, `source_triangles`, `boundary_edges`, `skinned`, `voxel` as built, `resolution`, `builds`, `cells`). |
| `hair.load {scalp: {source, center, shell, fit, bind}}` | fit, bind true | Fit the groom to a scalp mesh and bind its roots to its joints (above). `shell` in groom units (the bust's 0.15: 2.7 cm). |
| `hair.load {rod_inverse: {mesh: true}}` | false | The scalp mesh among the rest-state inverse's colliders. |
| `hair.load {yaw_degrees}` | 0 | A file groom turned about +Y after its offset. |
| `hair.dump {buffer}` | | Adds `mesh_colliders`, `mesh_vertices`, `mesh_triangles`, `mesh_skinned`, `mesh_fields`. |

### Proposed default

**Mesh colliders stay opt-in, per instance** (they need a proxy asked for before the model is loaded, and a character), and are
the better choice for long hair that reaches a body: on the bust they cut what goes visibly through it 2 to 8 times and start
grooms laid on the scalp 3 to 9 times calmer than the sphere. The voxel default stays 4 mm, built once for a rigid entity (its
near-surface error is a fiftieth of the margin, and it still sees the ears); a skinned character rebuilt every frame should take
6 mm (1.8 ms against 3.5 ms a frame, twice the error, the ears no longer seen as solid) until the build is cheaper. Capsules stay the default collider and the control. Before mesh colliders could be
the default for every groom the ear trap (segments across a thin edge) must be fixed: on short radial grooms the mesh is no
better than capsules and settles worse.

### Scenarios and checks

- `HairCoreTests` (ctest `HairCore`): passes, with `HairMeshFieldTests.cpp` (`HAIR_MESH_FIELD_ONLY=1`): the exact distance and
  the field's sign on a sphere, an open dome (points under its opening outside, inside under its crown, the gradient outward), a
  union of two overlapping spheres (a point inside the large one nearer to the small one's surface is inside: the case the
  pseudonormal sign got wrong), a thin flap at three voxels, the accuracy table, and a groom fitted to a scalp (roots on it, every
  other point outside it, every position finite).
- The renderer's public-header compile test (`tests/PublicHeaders/Extensions_MeshCollisionProxy.cpp`) builds with the library.
- GPU: the field dump against the exact distance (0 sign errors, cells exact to their triangle) before the runs; `hair_stress.cs`
  on the bust (mesh, capsules) and the sphere as above, every run passing its checks but the `animate` case's settle (by design).
- Regression: ﻿the default scenarios (the capsule path now goes through `HairColliderGap`, and the simulate shader is larger): `hair_single`,
  `hair_lod_sweep` off and on, `hair_sim` (67/67), `hair_crowd` with and without simulation, `hair_ties` ponytail and
  `hair_stress` (41/41) pass; `hair_sim_lod` failed once on "dollying away, the level never rises" (R2's known 1-in-10 flake) and
  passed on the rerun. Against step S7's `hair_stress` run the deterministic wind cases match (peak speeds and deviations to the
  digit; the largest stretch differs in the third digit, the compiler's arithmetic in the rewritten collider calls); the moving
  cases are within the run-to-run spread "Frames that do not follow one another" documents, except `straight` drop's peak speed
  (7.1 m/s against 3.8 and 4.1 in S7 and S6), whose drop rides on publication jumps that already moved it 100-fold in stretch
  between S6 and S7.

### What is still open, and what S8b needs

- **Segments across thin parts** (the ears): point contact holds a point off a part, not a segment. A segment term in the
  solve (its closest point to the field's zero set as a contact row), or ears modelled thicker in the proxy, are the candidates;
  moving segment middles out after the solve was tried and rejected.
- **Guides end frames up to 2.4 mm inside** in four cases: the projection is exact to the trilinear field (Newton steps), but the
  stretch passes after it and the guard's put-backs are not re-collided in the same substep.
- **Open meshes** whose holes face along z are signed wrong in the columns through the holes (closing them, or a second axis
  voted with the first, would do).
- **One mesh collider per instance**, in one entity's space; a character made of several entities (a separate head) needs
  several, which the collider slots allow but the runtime does not yet make.
- **The proxy's skin is the source's four strongest influences**; the build does not follow a renderer's skeleton LOD or
  procedural wind palettes (as the root frames do not).
- **For S8b:** the evaluate pass already binds the field (`Hair.MeshColliders`, `Hair.MeshFields`; root constants 20 and 21) and
  calls `HairMeshFieldDistance` at the frame's pose, with the gradient; a render strand's points can be pushed out or turned by it
  there. It will also want the skinned proxy (`Hair.MeshSkinned`, for the surface's motion under a strand) and probably the field
  of the frame before (the second slot) for previous positions. Interpolated strands are where most of the remaining penetration
  is (the guides themselves keep the margin in most cases).
- **Per-root scalp binding is reached for grooms built at load** (`scalp.bind`); a `.groom` file built offline still needs the
  scalp at its build.

## Render strands by guided interpolation (S8b)

Built and measured 2026-11-30 (step S8b of the simulation rework, on the `rod` solver with the default pull and S5's grid):
render strands of near clusters can be rebuilt from their roots by physically guided interpolation (Hsu, Wang, Pan, Gao,
Yuksel and Wu 2024, "Real-Time Physically Guided Hair Interpolation") instead of frame skinning, with a penalty that keeps
them out of the colliders. `hair.sim {pgi}`, off by default. Raw results and the tools are in the S8b scratch folder
(`hairS8b`, durable copy `hair_tools\hairS8b`). Runs were short (one or two grooms a launch, two instances at once for
correctness, cost solo); frame skinning and guided interpolation were compared **on the same motion in the same run**
(`hair.sim {pgi_alternate}`: the guides' simulation does not depend on how render strands are drawn, so odd frames are guided
and even frames skinned, and every measure is taken over each kind of frame).

### What changed and why this form

- **One sweep from the root, a segment at a time (their Algorithm 1).** For segment `i` of a render strand the evaluate pass
  finds the frame `Q_i` (a unit quaternion from the groom's rest space to the world, the rod's kind of frame) that balances a
  bend toward a preferred frame `P` against a normalized force `s` on the segment's far end, and puts its far end at
  `x_i + l_i Q_i t_i` (`l_i`, `t_i` its rest length and direction). The local solve is their Eq. 15-17 with Theorem 4.1 written
  for any rest direction `t` (not only a frame axis): maximize `4 P.q + s.(q t q*)`; the second term is `q^T M q` with
  `M q = -s q t`, `(2M)^2 = 4|s|^2 I`, so `q` is proportional to `(lambda I + 2M) P`, with their over-estimated multiplier
  `lambda = 2|s| + 4` (always the maximum; it under-turns a large force slightly). The bend weight 4 makes a small force across
  the segment turn it by `|s|` radians. One function, `HairPgiSolveSegment` in
  [`HairInterpShared.h`](../Plugins/Hair/include/Hair/HairInterpShared.h), shared by the shader and the CPU.
- **No extra memory: the rest Darboux vectors are the identity in the rod's frames.** They measure bend and twist as
  `q_i* q_{i+1}` against its rest value with `q` the material frames; with `Q_i = q_i q0_i*` that difference has the norm of
  `Q_i* Q_{i+1} - 1`, so every rest Darboux vector is the identity and the strand's rest shape (its curl) lives in its rest
  directions, which its stored points already give. Nothing is built or kept per render strand.
- **What the guides give: their joints' turns, not a force.** A Kirchhoff rod has no shear strain, so there is no `f_ss` to
  interpolate. The guides' joint turns `R_k = Q_k Q_{k-1}*` (world rotation vectors) are interpolated by curve parameter along
  each guide and by weight over the strand's three guides, and turn the frame before into the preferred frame
  (`P = R Q_{i-1}`). Two other transfers were measured on the CPU and not kept: the force that, acting on the guide's own
  segment in this solve, gives the guide's turn, applied to the strand's own segment (`HairPgiForceFromTurn`; equal or slightly
  worse), and the turn of the guides' interpolated frames between segment middles (`hair.sim {pgi_transfer: "frames"}`, kept as
  an option; no better on the CPU, 1.5-2 times the slow-motion vertex motion of skinning on the GPU, see below).
- **Drift toward frame skinning by force, 5% (their Eq. 22-23).** `s = 0.05 ((x_skinned,i+1 - x_i) / l_i - P t_i)`: each
  segment leans 5% of the way toward where frame skinning puts its end. 0 was best on two of five grooms and worst on the
  procedural curls; 10% worse everywhere.
- **The penalty as a force on the segment (their Eq. 19-20), solved again.** Where the end is within the margin (0.5 mm) of
  the mesh collider's surface (the capsules' without a mesh collider the simulation collides with), the force gains
  `(margin - gap) / l` along the normal and the segment is solved again, at most twice (`HAIR_PGI_PENALTY_SOLVES`), gain 1. A
  single solve at gain 2 left nothing inside but turned the joint at the contact more sharply than projecting the points
  would (0.35 rad against 0.29 in `HairInterpTests.cpp`'s plane test); gain 1 twice leaves 0.1 mm and 0.28 rad, and the length is
  kept either way. The normal is the field's **central difference a voxel apart** (`HairStrandFieldNormal`): the trilinear
  field's own gradient jumps at voxel faces, and with it a strand resting against the mesh turned a segment one way or the
  other from frame to frame and moved everything beyond by up to a centimetre at rest.
- **At the stored resolution, both frames.** The sweep runs over the strand's stored points whatever level is drawn (the drawn
  vertices are every `2^(k - level)`-th), so its shape does not change with the vertex level, and the geomorph moves the odd
  drawn vertices toward their neighbours' midpoints after it. The previous frame's sweep runs beside it with the guides'
  previous frames, the previous root frame, the colliders at their previous pose and a skinned field's previous slot, so a
  pool row's previous position is where the last frame put that vertex and motion vectors follow the guided strand. Both start
  on their root frames (starting the previous one at the skinned evaluation's previous root left a constant micrometre in every
  vertex's frame-to-frame motion).
- **Near clusters only, faded.** A cluster drawn within `pgi_near_levels` (1) vertex levels of its stored level is guided; one
  level further its strands are blended back to frame skinning by the fractional level (the select pass's), and below that they
  are skinned and cost nothing more. The shadow view keeps frame skinning (its levels are coarse; a guided strand's shadow is
  then off by its offset, a millimetre on average).
- **What stays skinned.** Guides (their own state), strands of an instance not on the rod solver (no frames), and in a rigged
  instance (S7) strands tied or in a bundle: one sweep from the root cannot also pass through a tie, and frame skinning's tie
  remap takes them through it and keeps a bundle's members on their rod. S4f's guides with their own geometry are only a guide
  shape: the turns are sampled by curve parameter, so a guide of 9 or of 60 points gives the same field.

### Penetration against frame skinning (GPU, `hair_stress.cs`, one run a configuration, both kinds of frame in it)

Drawn vertices of interpolated strands, from a strand's third stored point, against the mesh (on the bust, whatever collides)
or the capsules (on the sphere head), over the case's motion and settle (`render_skinned`, `render_guided` in each case's
results; inside share: the drawn strands with a vertex inside, mean over the frames and the worst frame; depth: mean over the
vertices inside, and the deepest).

| head, groom, case | inside share mean, skinned / guided | worst frame | depth mean mm | deepest mm |
|---|---|---|---|---|
| bust mesh, `wstraight` shake_hard (3 runs) | 1.2-2.0% / 0.34-0.43% | 6.3-14.8% / 1.7-3.0% | 0.7 / 0.5 | 11-12 / 5-9 |
| bust mesh, `wstraight` turn (2 runs) | 1.7-2.7% / 0.47-0.57% | 25-33% / 5.7-11.6% | 1.1-1.3 / 0.6 | 17 / 9-11 |
| bust mesh, `wcurly` shake_hard (4 runs) | 1.2-1.6% / 0.08-0.20% | 6.2-9.5% / 0.5-2.0% | 1.1-2.7 / 0.5-2.9 | 26-74 / 7-50 |
| bust mesh, `wcurly` turn (2 runs) | 1.4-1.7% / 0.10-0.19% | 21-34% / 1.4-4.6% | 1.4-1.5 / 0.6 | 20-22 / 6-8 |
| bust mesh, `combed` shake_hard / turn | 0.78 / 0.21%, 1.31 / 0.36% | 6.1 / 1.2%, 22 / 7.6% | 0.9 / 0.4 | 14 / 5, 16 / 13 |
| bust mesh, `straight` shake_hard / turn | 0.017 / 0.004%, 0.22 / 0.05% | 0.6 / 0.3%, 10.5 / 1.4% | 0.8 / 0.6, 2.1 / 1.0 | 7 / 3, 11 / 9 |
| turning bust (skinned field), `shoulder` animate | 6.4% / 0.05% | 9.0 / 0.12% | 1.7 / 0.4 | 27 / 2 |
| turning bust, `wstraight` animate | 3.6% / 0.72% | 6.1 / 1.2% | 1.5 / 0.8 | 13 / 8 |
| bust, capsules colliding, `wstraight` shake_hard / turn | 6.9 / 6.5%, 10.6 / 10.5% | 58 / 53%, 86 / 91% | 3.3 / 3.4, 5.1 / 5.1 | 30 / 26, 36 / 34 |
| bust, capsules colliding, `wcurly` shake_hard / turn | 2.9 / 2.8%, 3.4 / 3.3% | 18 / 18%, 59 / 61% | 2.5 / 2.4, 3.9 / 4.0 | 33 / 27, 40 / 30 |
| sphere head, `straight` / `combed` shake_hard | 0.13 / 0%, 0.09 / 0% | 11 / 0%, 0.7 / 0% | 1.8 / -, 0.8 / - | 12 / 0, 21 / 0 |
| sphere head, `curly` shake_hard | 0 / 0% | | | |

- **With the mesh collider the guided strands are inside 3.5 to 15 times less often (mean share), about half as deep on
  average, and the deepest points rise in every row but one `wcurly` run**; the skinned bust's head turn through long hair goes from 6.4% of the strands to 0.05%.
  What is left is mostly where the guides themselves are inside (the deepest guided points sit where a guide's own segment
  crossed the ear or the collar at that frame: 50 mm in one `wcurly` shake against 74 mm skinned) and at the ears, which the
  penalty cannot reach from a segment whose start is already past them.
- **With capsules colliding on the bust nothing changes**: the penalty pushes out of the capsules the simulation uses, and the
  measure is against the mesh, which the capsules do not cover (ears, collar, the shoulders' shape). The penalty is only as good
  as the collider it is given.
- **On the sphere head** (capsules collide and are measured) the guided strands are never inside; frame skinning was inside
  0.1% of the time, up to 21 mm deep on `combed`.

### Shape (CPU, `HairGroomCheck`, 256 sampled strands, shake_hard; GPU length)

The CPU tool simulates each sampled render strand as if it were a guide of its own (its own geometry and rest state) and
compares, at every frame of the shake, where frame skinning and guided interpolation put it (`--pgi-*`, the json's `pgi` block;
the final settings, `cpu\final_*.txt`). Error: mean distance from that reference, median and 95th percentile over the samples.
Length: `|length / rest length - 1|`. Curl amplitude: the points' RMS distance from their moving average over one rest curl
turn, over the reference's (median, 5th and 95th percentile). **Caveat:** the reference is itself the strand frame skinned to
its own simulated (resampled) guide, so the joint-turn error and the curl amplitude against it lean toward skinning; length is
not biased.

| groom | error mm, skinned / guided | length error p50 / p95, skinned | guided | curl amplitude, skinned / guided | joint turn error deg | inside share, deepest mm |
|---|---|---|---|---|---|---|
| `straight` | 2.93 / 2.01 (p95 5.1 / 4.3) | 1.04% / 2.07% | 0 | 1.00 / 1.00 | 0.88 / 0.80 | 0.29% / 0.01%, 5.6 / 1.0 |
| `curly` | 3.24 / 2.92 (6.2 / 5.6) | 0.71% / 1.45% | 0 | 1.00 [1.00, 1.01] / 1.00 [1.00, 1.01] | 0.56 / 0.72 | 0.02% / 0.03%, 4.6 / 1.2 |
| `combed` | 1.99 / 1.50 (4.2 / 3.3) | 0.64% / 1.73% | 0 | 1.00 / 1.00 | 0.50 / 0.49 | 0.87% / 0, 11.5 / 0 |
| `wstraight` | 2.98 / 2.71 (6.1 / 5.1) | 0.64% / 1.35% | 0 | 1.00 [0.96, 1.05] / 1.00 [0.96, 1.04] | 0.82 / 1.28 | 0.20% / 0.04%, 8.7 / 0.7 |
| `wcurly` | 3.92 / 3.83 (7.0 / 6.7) | 0.65% / 1.46% | 0 | 1.00 [0.98, 1.03] / 1.01 [0.99, 1.04] | 0.81 / 1.08 | 1.22% / 0.18%, 8.7 / 1.3 |

- **Arc length is kept exactly** (by construction); frame skinning stretches and shortens strands by 0.6-1.0% on average under a
  hard shake, 1.4-2.1% at the 95th percentile, and on the GPU **up to 13-43% on single strands** in the worst frame (`length_error_max`;
  the guided strands' worst is 0.6-1.3%, the geomorph between levels).
- **The interpolation error falls** on every groom (by 31% on `straight`, 25% `combed`, 10% `curly` and `wstraight`, 2% `wcurly`):
  less than skinning's stretch alone would suggest, because the guides of a strand disagree and no interpolation knows which
  is right.
- **Curls are kept**: the curl amplitude stays within 1-2% of the reference in both, with guided slightly fuller on `wcurly`
  (curls are not drawn out by a stretched skin). Joint turns differ from the (skinned) reference a little more on the Yuksel
  grooms (1.1-1.3 against 0.8 degrees).

### Temporal stability

Frame-to-frame motion of the drawn vertices of interpolated strands at rest (each vertex's move against its previous-frame
evaluation, the pool's motion vector; mean over strands of their vertices' mean, and the largest), in the settled windows of
`nudge` (a 6-degree twitch, then 20 s to settle) on the bust and the sphere:

| head, groom | mean, skinned / guided | largest, skinned / guided |
|---|---|---|
| bust mesh, `wstraight` | 0.078 / 0.026 um | 0.047 / 0.094 mm |
| bust mesh, `wcurly` | 0.045 / 0.041 um | 0.016 / 0.009 mm |
| sphere, `curly` | 0.028 / 0.040 um | 0.003 / 0.001 mm |

- **No popping or jitter at rest.** Two defects were found and fixed on the way: the trilinear gradient's jumps at voxel faces
  (a strand against the mesh moved up to 1 cm between frames; now 0.1 mm) and a previous sweep started off the root frame (a
  constant 0.5 um floor).
- **While hair is still moving slowly** (the guides' fastest point at 0.05-0.4 m/s after a shake), the guided strands' largest
  vertex move is 0.2-1.4 times skinning's with the joint transfer (1.5-2 times with the frame transfer, one run each): a turn
  at a joint moves everything beyond it, so a guide's local kink at the ears (S8a's trap) reaches further along a guided
  strand than along a skinned one. With a penalty gain of 2 and one solve it was 3 times; gain 1 solved twice took that away.

### Cost

Statistical profiler, solo, 2560 x 1600, display awake, every guide simulated (`cost_s8b.sh`: `stress_cost.py` with
`BR_HAIR_PGI` 0 and 1 on the bust with its mesh collider; `s8b_crowd.py` toggling `hair.sim pgi` on the crowd); ms.

| | `Hair::Evaluate` skinned | guided | ratio |
|---|---|---|---|
| `wstraight` (50,000 strands) rest / shake / gusts | 0.54 / 0.53 / 0.52 | 1.37 / 1.36 / 1.32 | 2.5x |
| `wcurly` (50,000 strands, 1.65 M points) rest / shake / gusts | 1.83 / 1.83 / 1.81 | 4.25 / 4.40 / 4.13 | 2.3-2.4x |
| crowd near (79,000 of 158,000 drawn interpolated strands guided) | 1.71 | 2.84 | 1.66x |
| crowd facing away | 0.04 | 0.04 | 1x |

- **Ours is 130-150% over frame skinning, not Hsu et al.'s 22%** (0.35 ms for 107k strands on a 4090). Where it goes: the drift
  target is the skinned position at **every stored point** (a whole frame skinning again, for the 5%), the sweep runs **twice**
  (this frame's and the previous frame's, for exact motion vectors; their LHS gives no motion vectors), each joint turn reads two
  frames of each of three guides for both slots, and a strand drawn below its stored level is still swept at its stored
  resolution. Their interpolation splits off a per-guide force kernel and a single pass per strand. Not optimized in this step.
- Whole frame: `wstraight` 13.3 to 14.3 ms, `wcurly` 17.9 to 20.4 ms; the crowd near 16.6 to 18.1 ms.

### Memory

**None per render strand**: the rest Darboux vectors are the identity in the rod's frames (above) and the rest directions come
from the stored points. `HairFrameGPU` grew from 176 to 192 bytes and the simulation metrics by nine rows an instance (36 bytes).
No buffer was added. The CPU tool keeps three polylines a sample.

### The ear trap (timeboxed, not solved)

A segment contact for segments whose two points the field pushes opposite ways (one in front of the ear, one in the groove
behind it): the deepest of three samples along the segment moved out of the mesh along the field's normal there, by moving both
points with the weights that move that point the whole way (the second point alone next to the root), once before the solve and
in the last collide pass (`hair.sim rod_segment_contact`, tried in `results\qc`). **Worse, and taken out:** seven of eight cases on
the bust did not settle within 6 s (against four of eight without it, among them `combed` and `straight` turn, which settle
without it), the rest speed rose to 0.4-1.1 m/s, and `wcurly` shake_hard blew up (a non-finite guide, a peak of 2,617 m/s,
strain 23,500%). Moving a segment's points along one normal fights the point projections and the stretch passes that follow,
which push them back along their own; at a thin part the normal at the middle is as ambiguous as at the ends. With S8a's
segment-middle collision in every pass, the second simple position-level form rejected. What is left: a contact row for the
segment's closest point inside the banded solve (S8a's proposal), or ears made thicker in the proxy than in the mesh drawn.

### Controls

| Field | Default | Meaning |
|---|---|---|
| `hair.sim {pgi}` | false | Render strands of near clusters by guided interpolation (rod solver only). `BR_HAIR_PGI=1` sets it at start. |
| `pgi_drift` | 0.05 | The drift correction's share toward the frame-skinned strand. |
| `pgi_penalty` | 1 | The penalty's gain (0: none); solved again up to twice. |
| `pgi_margin` | 0.0005 | Metres off the colliders' surfaces the penalty keeps a strand. |
| `pgi_near_levels` | 1 | Clusters drawn within this many vertex levels of their stored level are guided; one level further they fade to skinning. |
| `pgi_transfer` | `joints` | `frames`: the turn of the guides' interpolated frames between segment middles instead. |
| `pgi_alternate` | false | Measurement: guided in odd frames only (one run compares both on the same motion). |

Metrics (`hair.sim` rows, main view, interpolated strands): `strand_inside_depth_mean`, `pgi_strands`, `pgi_penalties`,
`pgi_offset_mean`/`_max` (guided against skinned), `vertex_motion_mean`/`_max`, `length_error_mean`/`_max`.
`hair_stress.cs` reports `render_skinned` and `render_guided` in each case, and with `HAIR_STRESS_PGI_CAPTURE=1` captures the
settled hair both ways from the view and from a close-up (`HAIR_STRESS_CLOSE`).

### Captures

`hair_tools\hairS8b\cap\`: `stress_<wcurly|wstraight>_nudge_2_after_<skinned|guided>.png` (the side view) and
`..._3_close_<skinned|guided>.png` (where the hair meets the back of the neck and the right shoulder), the bust with its mesh
collider, settled, the same camera, solo, `HAIR_STRESS_LEAN` off (`_full` at 2560 x 1600, the others at half size). At rest the
difference is small (strand ends lying on the shoulder lie closer to it, none through it); the gains above are in motion.

### Proposed default

**Off by default, for now; on with a mesh collider when the evaluate pass can afford it.** Guided interpolation is clearly
better on what it was asked to fix: with the mesh collider 3.5-15 times fewer strands through the body, half as deep, the skinned
head turn through long hair from 6.4% to 0.05%, arc length kept where skinning stretches single strands by up to 40%, no jitter
at rest, curls kept. But the cost is 2.3-2.5 times the evaluate pass on a dense groom (+0.8 to +2.4 ms) and 1.66 times on the
crowd near (+1.1 ms), against 1.22 in the paper, and with capsules (today's default collider) the penetration it removes is small
or, on the bust, none. Turning it on should come with a mesh collider, and after the cost work below (S9).

### Scenarios and checks

- `HairCoreTests` (ctest `HairCore`): passes (120 s), with `HairInterpTests.cpp` (`HAIR_INTERP_ONLY=1`, `HAIR_INTERP_VERBOSE=1`):
  rotation vectors round trip, the local solve's response (no force: the preferred frame; along the segment: no turn; small
  across: `d x s`), the force transfer's inverse within 2e-4 rad, a strand rebuilt from its own guide's turns to 1e-5 m and a
  fine strand on a coarse guide keeping its length, and a strand bent through a plane held out of it to 0.1 mm with its length
  kept and no joint sharper than projecting the points.
- GPU: `hair_stress.cs` on the bust (mesh, capsules, the turning bust) and the sphere as above, every run passing its checks but
  the `animate` case's settle (by design) and the segment-contact experiment's `wcurly` (reverted).
- Regression (defaults unchanged: with `pgi` off the evaluate pass writes the same positions; the metrics moved into one
  function): `hair_single`, `hair_lod_sweep` simulated, `hair_sim` (67/67), `hair_sim_lod` (101/101), `hair_crowd` pass. With
  `BR_HAIR_PGI=1`: `hair_lod_sweep` simulated, `hair_sim` and `hair_crowd` pass; `hair_sim_lod` fails one check twice, "the
  difference grows as the level falls" (level 2 2.75 / 2.28 mm against level 1 2.43 / 2.21 mm, default run 2.25 / 2.48). That
  check compares guide dumps, which guided interpolation does not touch; the scenario does not fix `frame_seconds`, so the
  slower evaluate pass changes how the guides step, and levels 1 and 2 are within a tenth of a millimetre of each other.

### What is still open, for S9

- **Cost.** The drift target at every stored point (a coarser target, or the skinned position of the drawn vertices only), one
  sweep with the previous positions from last frame's pool (needs a per-strand history across LOD changes), and guide turns
  computed once per guide joint (a small per-guide pass) are the candidates; Hsu et al.'s 22% is the mark.
- **Tied strands and bundle members stay skinned**; a sweep that meets a tie (two-point boundary) is not built.
- **The shadow view draws skinned strands**; a guided strand's shadow is off by its offset (1 mm mean, up to 3-15 cm on single
  strands in hard motion).
- **The ear trap** (above), and what it does to guided strands near the ears in slow motion.
- **Capsule colliders give the penalty little** on a real body: the penalty should use the mesh collider whenever there is one,
  even when the simulation collides with capsules (one line; not done because S8a's capsules-on-bust is a comparison mode).

## Crowd tiers and memory (S9)

Built and measured 2026-11-30 (step S9 of the simulation rework). A simulated groom is now in one of three crowd tiers by its
size on screen, the rod solver's scratch is lent per frame to the guides being simulated, guides at rest sleep, and guided
interpolation (S8b) costs less. Raw results and the tools are in the S9 scratch folder (`hairS9`, durable copy
`hair_tools\hairS9`): `s9_crowd.py` (the crowd under the profiler, with every buffer's memory), `stress_cost.py` (the bust
grooms), `s9_tiers.py` (pops from `hair_tiers.cs`'s per-frame CSV). Cost runs solo; correctness runs two at a time.

### What changed and why this form

- **Measured first.** The crowd (`hair_crowd.cs`'s 100 grooms of 1,024 guides, swaying) at the defaults before this step: the
  harness's first crowd simulates 26 instances, its second 43 (the 17 more are instances with `sFrac` under 0.25 that keep
  going once started: the far ones). Of the 43, 40 had `sFrac` at or under 1, level 0 alone. `Hair::Grid` +
  `Hair::Simulate` + `Hair::GuideLevels` was 1.69 ms (26) and 2.38 ms (43), already under the plan's 2.5 ms (the `current`
  solver's 43, step B4), with the current solver on the same 43 at 1.51 ms. The grid was the part that did not follow the
  groom's size (0.42 / 0.66 ms: every guide of every simulated instance splats). Pooled memory was 974 MB, 488 MB of it guide
  state and the rod's buffers: `Hair.SimScratch` 224 MB (seven `float4` for every guide row, held or not, whatever the
  solver), `Hair.GuidePoints` 160 MB, `Hair.GuideFrames` 64 MB, `Hair.GuideRodRest` 32 MB, `Hair.GuideRestPoints` 16 MB, while
  a frame simulated 18,054 to 27,846 guide points and the guide rows in use were 442,368 (203,000 of them kept shapes).
- **Three tiers by coverage, with hysteresis** (`TierFor` and the tier loop at the end of `PlanSimLevels` in
  [`HairRuntime.cpp`](../Plugins/Hair/src/HairRuntime.cpp)). The boundaries are the simulation LOD's own: far below coverage
  0.125 (`lod_level0_coverage`: level 0 alone), near at 0.25 (`sFrac` 2) and above, mid between; and far beyond
  `tier_far_distance` metres when that is set. An instance crosses a boundary only once its coverage is 15% past it and it has
  been in its tier for 0.5 s; one that starts takes its tier at once. The tiers leave room for stage 4's medium tiers (far M0,
  mid M0 + M1, near M2-M3).
  - **Near:** the frame's solver (rod), the grid, guided interpolation when `pgi` is on. Guided interpolation follows the tier
    through `HairInstanceGPU::pgiTierWeight`, ramped over `pgi_tier_seconds` (0.25 s), so strands fade between frame skinning
    and guided interpolation instead of jumping.
  - **Mid:** the rod with a grid of at most `tier_mid_grid_resolution` (16) cells a side, frame skinning.
  - **Far:** the rod without a grid (S5's open item: level 0 instances get no grid). A rig's instances are never far.
- **Why the far tier is not the current solver.** It was built that way first (`HAIR_SIM_FLAG_CURRENT_TIER`: the current
  solver's entry point in a second dispatch, carrying the material frames onto its segments every frame so that the
  guide-level and evaluate passes see live frames in every tier and the drawing method never changes). Leaving the far tier
  then kicked the hair: the largest vertex move in the frame the rod took over was 26-28 mm against 8 mm in the frames either
  side with the head swaying, and 12 mm against 3.4 with it still. Resetting the frames on entry (`HAIR_SIM_FLAG_TIER_ENTER`)
  and turning the grid off changed nothing (26 mm); the far tier on the rod removed it (below). The two solvers' states do not
  map onto each other, and a blend between them was not built. What the current solver saves is small here: the simulate pass
  is held by its slowest thread groups (the rod's near instances), so the far tier on the current solver took it from 1.07 to
  0.87 ms on the 43, and one merged dispatch with a branch per group did no better (0.785 against 0.789 ms on the 26; taken
  out). It stays as `hair.sim {tier_far_current: true}` and as what an instance gets in a frame the scratch does not go round
  for it.
- **Scratch lent per frame** (`UpdateFrame`): only the rod and cosserat solvers' instances get `Hair.SimScratch` rows, as many
  as the guides the simulate pass covers that frame (a prefix of the guide rows: levels 0 to the highest asked for lately),
  from a pool of `HairCapacities::simScratchRows` (262,144 rows of 112 bytes, 28 MB). The rod's scratch lives within one
  dispatch, so a row's place may change every frame (`HairInstanceGPU::simScratchBase`; the shaders index it through
  `HairRodScratchSlot`). The cosserat solver's velocity history in it starts again when its rows moved
  (`HAIR_SIM_FLAG_SCRATCH_MOVED`); it now uses the rod's stride. The crowd lends 6,912 to 29,952 rows a frame (0.8-3.4 MB).
- **Guide rows halved** (`HairCapacities::guidePoints` 2,097,152 to 1,048,576 rows): the crowd's high water was 442,368 with
  every kept shape; 1,048,576 rows hold the 43 simulated crowd grooms 2.4 times over with their kept shapes, or seven
  builder-default grooms of 4,096 guides at 33 points. `Hair.GuideFrames` follows them. The asset buffers
  (`Hair.GuideRodRest`, `Hair.GuideRestPoints`, 48 MB) were left: a groom that does not fit them is refused, and the stress
  scenarios load several.
- **Sleep, per guide, on the GPU** (`hairSimulate.hlsl` before the frames' carry, `hairGuideLevels.hlsl` after the parents).
  A simulated guide counts quiet steps in `guideState` (bits 16-23): its fastest point under `sleep_speed` (2 mm/s) and the
  grid's change for it under the same, with nothing that would move it: its root's frame (current and previous equal, no root
  shift), its colliders, its mesh field and the head's and body's poses still, no promotion or demotion, no change to any
  `hair.sim` control this frame (`HAIR_SIM_SLEEP_WAKE_ALL`), no gust on a wind (`HAIR_SIM_SLEEP_GUSTY`). After `sleep_seconds`
  (0.5 s) of quiet steps it sleeps (`HAIR_GUIDE_STATE_ASLEEP`): it takes no substeps, its velocity is zeroed, and its rows hold
  no motion (the loop that starts every frame already makes the previous position the position and copies the frames). It
  wakes in the first frame anything would move it, with that frame's root motion, from exactly where it was. An evaluated guide
  whose parents are all asleep (a level 0 guide: whose root is still) sleeps too, and one that slept in the frame before as
  well only takes the frame's stamp. A rig's guides sleep by wave (a free tie's members share one), so a tie's members wake
  together. Sleep is decided on the GPU in the frame itself, not from the CPU's readback, which is frames late: a guide never
  takes a frame of root motion asleep. A tier change does not wake a guide.
- **Guided interpolation's cost** (`pgi_fast`, on; `HAIR_PGI_FLAG_FAST` in `hairSelectEvaluate.hlsl`). One sweep, this
  frame's: a vertex's previous position is the frame-skinned strand's previous position moved by the guided strand's offset
  from it now (the offset's change over one frame is taken as none). The frame-skinned strand (the drift's target and that
  base) is evaluated every `HAIR_PGI_SAMPLE_POINTS` (4) stored points, or at the drawn vertices when they are further apart,
  and its offset from the rigid strand is interpolated in between and put back on the rigid strand. Interpolating positions
  along the chord was tried first and was wrong: the chord of four 1.5 cm segments of hair lying on the bust's shoulders cuts
  into the body by its sagitta, and `wstraight`'s guided strands were inside 2.7% of the time (against 1.4% skinned and 0.5%
  with S8b's sweeps) with a 4 mm mean offset. Not built: the guide joints' turns once per guide joint (a buffer of 16 MB and a
  write in two passes), and a sweep at the drawn resolution (it changes the shape with the level, which S8b's stored resolution
  was chosen to avoid).
- **`hair_sim_lod` with PGI on.** The suspicion was half right. The scenario let the simulation take the wall clock's time a
  frame (`frame_seconds` 0), so a slow frame took two steps and a fast one none; it now fixes `frame_seconds` at 1/60. With that
  the swing still differs between runs, by the frames whose published transform repeats or skips one ("Frames that do not
  follow one another"): level 1's mean was 2.39, 2.61 and 3.11 mm in three runs, guided interpolation on or off (it does not
  touch the guides the check compares), and neighbouring levels came within 0.02 mm of each other. The check now asks for the
  order across two levels (level 3 below level 1) and between neighbours within a tenth.

### Memory

Pooled buffers 974 MB to 666 MB (`hair.stats` `memory`): `Hair.SimScratch` 224 to 28 MB, `Hair.GuidePoints` 160 to 80 MB,
`Hair.GuideFrames` 64 to 32 MB. `HairInstanceGPU` grew from 192 to 208 bytes (scratch base, tier, the guided-interpolation
weight, a pad).

| per crowd groom (1,024 guides of 9 points: 9,216 guide rows) | before | after |
|---|---|---|
| guide state + frames, while simulated or kept | 0.74 + 0.29 MB | the same |
| solver scratch | 1.03 MB reserved for every row held, simulated or kept | lent for the frame: 64 KB at level 0 (576 rows), 1.03 MB with every guide |
| grid | 655 KB (32 cells a side) whatever its size | near 655 KB, mid 82 KB (16 a side), far none |

The crowd at its 43: 27,852 simulated guide points; scratch 29,952 rows (3.4 MB) a frame; grid cells 69,632 (1.4 MB) against
1,027,839 (20.6 MB, the whole pool) without tiers.

### Cost

Statistical profiler, solo, 2560 x 1600, display awake (`s9_crowd_final.out`); ms; "sim" is `Hair::Grid` +
`Hair::Simulate` + `Hair::GuideLevels`. Near: the crowd from its front (every head in view at its LOD), swaying 2 cm; far: from
52 m up; away: facing away.

| crowd | `Hair::Grid` | `Hair::Simulate` | `Hair::GuideLevels` | sim | `Hair::Evaluate` |
|---|---|---|---|---|---|
| before S9, 26 simulated, near | 0.419 | 0.817 | 0.458 | 1.69 | 1.72 |
| tiers (2 near, 1 mid, 23 far), 26, near | 0.071 | 0.806 | 0.415 | **1.29** | 1.73 |
| before S9, 43 simulated, near | 0.656 | 1.029 | 0.697 | 2.38 | 2.26 |
| tiers off, 43, near (same session) | 0.646 | 1.074 | 0.630 | 2.35 | 2.29 |
| tiers (2 near, 1 mid, 40 far), 43, near | 0.081 | 1.042 | 0.624 | **1.75** | 2.29 |
| current solver, no tiers, 43, near | 0.655 | 0.326 | 0.437 | 1.42 | 2.46 |
| tiers, 43, near, still, asleep (3,095 guides and 40,937 evaluated) | 0.080 | 0.116 | 0.034 | **0.23** | 2.25 |
| tiers, 43, near, still, sleep off | 0.080 | 0.970 | 0.627 | 1.68 | 2.26 |
| far (no groom simulated: coverage under `lod_off_coverage`) | 0 | 0 | 0 | 0 | 0.30 |
| facing away | 0 | 0 | 0 | 0 | 0.04 |

- **The target is met**: the 43-instance crowd's simulation 2.38 to 1.75 ms (plan: at or under the old `current` solver's
  2.5 ms), the 26-instance one 1.69 to 1.29 ms; a still crowd costs 0.23 ms. The gain is the grid (0.66 to 0.08 ms) and sleep;
  the simulate pass is held by the rod's slowest groups, not by the number of guides.
- With the far tier on the current solver (`tier_far_current`) the 43 came to 1.55 ms (`Hair::Simulate` 0.87), at the price
  of the kick described above.
- `Hair::GuideLevels` follows the simulated grooms, not their tier: it evaluates every guide of every simulated instance (40,937
  on the 43), and is the second part of the swaying crowd's simulation after the simulate pass.

**Guided interpolation** (`Hair::Evaluate`, ms; the bust with its mesh collider, every guide simulated, `stress_cost.py`; the
crowd near without tiers, 43 instances, every interpolated strand of a near cluster guided):

| | frame skinning | S8b (two sweeps) | `pgi_fast` | fast / skinned |
|---|---|---|---|---|
| `wstraight` rest / shake / gusts | 0.52 / 0.54 / 0.53 | 1.27 / 1.49 / 1.46 | 1.02 / 0.87 / 0.86 | 1.6-1.9x (S8b 2.4-2.8x) |
| `wcurly` rest / shake / gusts | 1.87 / 1.87 / 1.82 | 4.70 / 4.89 / 4.58 | 2.76 / 2.83 / 2.66 | 1.46-1.52x (S8b 2.5x) |
| crowd, 43, near | 2.29 | 3.77 | 2.81 | 1.22x (S8b 1.64x) |
| crowd with tiers (only the near tier guided) | 2.29 | | 2.52 | 1.10x |

Quality of `pgi_fast` against S8b's two sweeps (one run each, bust with its mesh collider, shake_hard, both kinds of frame in
each run as in S8b; `results\qpgi`): drawn strands inside the mesh, mean share, skinned / guided: `wstraight` 1.9% / 0.53%
(S8b 1.7% / 0.47%), `wcurly` 1.6% / 0.17% (1.2% / 0.14%), `wstraight` turn 2.6% / 0.70%; deepest guided point 10.6 / 9.1 mm
(S8b 9.8 / 5.3); arc length still exact (0.000-0.001%); offset from skinning 1.25 / 0.72 mm mean (S8b 0.63 / 0.52); at rest the
guided vertices move no more than the skinned ones (`wstraight` largest 1.44 / 1.42 mm, `wcurly` 0.415 / 0.414 mm; S8b's second
sweep had 2.9 and 1.1 mm).

### Pops at tier changes and on waking

`hair_tiers.cs` (one crowd groom, 11 cm head): (a) settle still near the camera, (b) start swaying, (c) dolly from 1.5 m to 8 m
and back swaying (near, mid, far and back), (d) the same still. Largest move of a drawn vertex in a frame (the evaluate pass's
`vertex_motion_max`) in the three frames from a tier change, against the most in the five frames either side; and the same
scenario with tiers and sleep off (`HAIR_TIERS_TIERS=0 HAIR_TIERS_SLEEP=0`) for the motion itself.

| change | swaying: at the change / either side | still |
|---|---|---|
| near to mid (3.3 m, coverage 0.21) | 2.5 / 9.9 mm | 0.002 / 0.002 mm (asleep) |
| mid to far (6.6 m, 0.106) | 6.2 / 19.3 mm | 0.002 / 0.002 |
| far to mid (4.7 m, 0.144) | 2.7 / 5.3 mm | 0.002 / 0.002 |
| mid to near (2.3 m, 0.288) | 5.8 / 22.6 mm | 0.002 / 0.002 |
| far to mid, far tier on the current solver (`tier_far_current`) | 26-28 / 8 mm | 12 / 3.4 mm |

- **No tier change shows**: each change's frames move less than the frames around them (the swing's own motion, 5-23 mm a
  frame at the tips, with the publication jumps' spikes). Still, the hair sleeps through every change.
- **Waking**: settled and still, all 445 simulated guides and 960 evaluated ones asleep, the largest vertex move 0.0019 mm a
  frame (the same with sleep off: the rod's rest is that still). In the frames the head starts to sway the first moves are
  6.07 and 4.03 mm with sleep and 6.07 and 4.03 mm without it: no pop.

### Controls

| `hair.sim` field | Default | Meaning |
|---|---|---|
| `tiers` | true | The crowd tiers (`BR_HAIR_TIERS=0` at start: every instance near). |
| `tier_near_coverage`, `tier_far_coverage` | 0.25, 0.125 | The boundaries, in coverage (the simulation LOD's). |
| `tier_far_distance` | 0 | Above 0: far beyond this many metres too. |
| `tier_hysteresis`, `tier_min_seconds` | 0.15, 0.5 | How far past a boundary (a share) and how long in its tier before an instance changes tier. |
| `tier_mid_grid_resolution` | 16 | The mid tier's grid, cells a side at most. |
| `pgi_tier_seconds` | 0.25 | Guided interpolation's fade in and out of the near tier. |
| `tier_far_current` | false | The far tier on the current solver (carrying the frames; kicks the hair on leaving it). |
| `sleep_speed`, `sleep_seconds` | 0.002, 0.5 | A guide's fastest point under this (m/s) for this long with nothing moving it sleeps; 0: none (`BR_HAIR_SLEEP=0`). |
| `pgi_fast` | true | One sweep and the frame-skinned strand sampled every 4 points (`BR_HAIR_PGI_FAST`); false: S8b's two sweeps. |

`hair.sim` reports `tier_instances` (near, mid, far this frame), `tier_changes`, `scratch_rows`, `scratch_starved`, and per
instance `tier`, `scratch_rows`, `sleeping_guides`, `woken_guides`, `sleeping_evaluated` (metrics rows 115-117,
`HAIR_SIM_METRIC_COUNT` 118). `HairCapacities::simScratchRows` sizes the scratch.

### Proposed default

- **Tiers and sleep on** (made the default; the regression passes with them).
- **Guided interpolation for the near tier, with a mesh collider: proposed, not made the default.** With `pgi_fast` it costs
  1.46-1.52x frame skinning on `wcurly`, 1.6-1.9x on `wstraight` (whose strands are cheap to skin), 1.22x on the untiered crowd
  and 1.10x on the tiered one, with S8b's penetration gains kept (3-9 times fewer strands through the bust) and no extra motion
  at rest. That is inside the 1.3-1.5x mark on the dense groom and the crowd and just outside it on `wstraight`. The proposal:
  `pgi` on where an instance has a mesh collider and is in the near tier; capsules give it little (S8b).

### Scenarios and checks

- `HairCoreTests` (ctest `HairCore`): passes (118 s).
- Regression with the new defaults (`regress_s9.out`, two slots): `hair_single` 23, `hair_lod_sweep` off and simulated 462 each,
  `hair_sim` 67, `hair_sim_lod` 101, `hair_crowd` 499 and 495 (not simulated), `hair_stress` 41, `hair_tiers` 3: all pass, no
  error lines. The crowd's invariants (`stale_guides`, `stale_guides_drawn`, `unseen_strands_drawn`) are 0 in every
  configuration measured, with sleep and with tiers changing.
- `hair_sim_lod` with `BR_HAIR_PGI=1`: one of two runs failed the old order check by 0.015 mm before the check was changed
  (above); the other passed.
- New scenario `hair/hair_tiers.cs` (`HAIR_TIERS_OUT`, `HAIR_TIERS_TIERS`, `_SLEEP`, `_GRID`, `_FAR_CURRENT`).
- Not done: the debug-layer drive.

### What is still open, for stage 4

- **`Hair::GuideLevels` does not follow the tiers**: a far groom evaluates all 1,024 guides from its 64 every frame (0.62 ms on
  the 43). Render strands of a far groom bound to level 0 only, or a guide-level pass that stops at the levels the drawn
  strands use, would take most of it.
- **The simulate pass's floor**: the rod's slowest groups set the pass's time. Fewer substeps for the far tier, per instance,
  were not tried.
- **The current solver as a tier** needs a state transfer to the rod (a blend over a fraction of a second, or settling the rod
  onto the current shape) before it can be used; it saves 0.2 ms on the 43.
- **Guided interpolation**: the joint turns once per guide joint (the remaining large term), and tied and bundled strands.
- **Sleep and the grid**: the grid is still filled for sleeping grooms (0.08 ms on the still crowd). Stage 4's air (M2) needs a
  wake condition for the air's motion around a sleeping groom.
- The tier boundaries are the LOD's and were not tuned on real characters; per-tier budgets for stage 4 are to be set there
  (far M0, mid M0 + M1, near M2-M3).

## Physical drag and media (M0)

Built and measured 2026-11-30 (stage 4, step M0 of the medium-aware simulation; the user's writeup's sections 3.1, 5 and 7).
Hair's drag can now come from the fluid it moves through and the fibre's geometry instead of a rate per groom, with buoyancy,
air and water presets, and hair reads the ProceduralWind plugin's wind where that plugin runs. **The default drag is still the
rate** (below: on independent fibres the physical drag stretches curly guides in strong wind). Raw results and the tools are
in the M0 scratch folder (`hairM0`, durable copy `hair_tools\hairM0`): `m0_table.py` (the tables below from `hair_stress.cs`
results), `cost_m0.sh` (the solo profile), `q_wind.ps1` (the wind-sharing runs), `results\cpu_drag_final.txt` (the CPU tables).

### Item 0: guided interpolation by default where there is a mesh collider

The orchestrator's decision after S9: `hair.sim {pgi}` is now on by default, and its weight (`pgiTierWeight`, the tier loop in
`PlanSimLevels`) goes to 1 only for a near-tier instance that has a mesh collider (`hair.mesh_collider`); every other instance
stays frame skinned. Only `hair_stress.cs` with `HAIR_STRESS_MESH` uses a mesh collider. Checked: `wstraight` `turn` on the bust
draws all 50,000 strands guided in every frame (`pgi_strands`), with at most 1.2% of strands inside the mesh (0.6% on average
over the case), and the capsule runs below draw none guided. The bust `turn` keeps one guide over 50 mm/s in the rest window
(201-205 mm/s) with the old drag and the physical one alike: S8a's ear trap, not this step.

### What changed and why this form

- **The force on a fibre** ([`HairDragShared.h`](../Plugins/Hair/include/Hair/HairDragShared.h), one text for HLSL and C++).
  Across the fibre, a cylinder's drag per length `F = 1/2 rho_f d C_D(Re) |w| w`, `w` the velocity relative to the fluid and
  `Re = rho_f |w| d / mu`: **Lamb's (1911) Oseen solution** `C_D = 8 pi / (Re (2.002 - ln Re))` up to Re 0.5 (checked against
  its statement as `16 pi / (Re (1 - 2 gamma - 2 ln(Re / 8)))`, experimentally accurate to about Re 1), **White's fit to the
  measured curve** (*Viscous Fluid Flow*) `C_D = 1 + 10 Re^(-2/3)` from Re 2 (recalled, not checked against the book: it gives
  3.15 at Re 10 and 1.46 at Re 100, the standard curve's values), and a smoothstep in `ln Re` between them (no jump: neighbouring
  samples 0.8% apart in Re differ by at most 0.8%). In the writeup's form `F = a w + b |w| w` that is `a = 4 pi mu / (2.002 -
  ln Re)`, `b = 0` in Lamb's range and `a = 5 mu Re^(1/3)`, `b = rho_f d / 2` in White's: the coefficients are chosen by the
  Reynolds number. Below Re 1e-3 the rate is held (the two-dimensional Stokes paradox; a finite fibre's slender-body drag gives
  the same 1.4 mu). Along the fibre: half the linear part at the along speed's Reynolds number and no form drag (Gray and
  Hancock's slender-body ratio, and the cross-flow principle). Hair in air at 0.1 to 20 m/s is at Re 0.5 to 100, so both terms
  matter, as the writeup says.
- **Per fibre, so invariant by construction.** A guide stands for `fibre_count` fibres: its mass is N times a fibre's and,
  with the fibres taken as independent cylinders, its drag area N times one fibre's, so the drag per unit mass is one fibre's
  whatever N, the guide count or the simulation level (`DragCoefficientsOf` in [`HairRod.h`](../Plugins/Hair/include/Hair/HairRod.h):
  `mu / lambda`, `rho_f d / mu`, `rho_f / rho_h`, the added mass ratio; `lambda = rho_h pi r^2`). That independence is also
  the model's limit: it has no shielding, so a groom feels what a single hair feels, which is stage 4 M1's to change.
- **Integrated exactly, so stable at any substep.** At step 2r each point's velocity relative to the air is split across and
  along the strand, and each part is relaxed under the buoyant weight `(1 - rho_f / rho_h) g` by the exact solution of
  `dw/dt = a - k w` over the substep, `k` the rate at the substep's start speed: `w e^(-kh) + a h (1 - e^(-kh)) / (kh)`
  (`HairDragRelaxedStep`, in [`hairDrag.hlsli`](../Plugins/Hair/shaders/hairDrag.hlsli) and `HairRodCpu.h`). It cannot
  overshoot whatever `kh`, and a point at its terminal velocity stays there exactly. Gravity's part of the move is in the
  result, so the integration no longer adds `g h^2` after it. **Added mass** (`hair.medium {added_mass}`, off): a cylinder's
  `rho_f pi r^2` across it (coefficient 1, potential flow) divides what acts across; the solve's own inertia does not see it.
- **A fix on the way:** step 2r took a point's direction from its parent as just moved, so point 2 took the kinematic point 1
  where the substep puts it, which tilted the drag's axes by the substep's travel over a segment (a falling strand's terminal
  velocity came out 6% high on the CPU). Both drag models now take the strand's direction where the substep starts. It changes
  the default arithmetic (the regression below was run for it).
- **The medium is per scene** (`hair.medium`, `HairSimSettings::medium`; every instance's coefficients from its material and
  it; air 1.2 kg/m^3 and 1.8e-5 Pa s, water 998 and 1e-3). The rate (`GroomPhysicalMaterial::drag`) stays as the drag model
  `rate` (`HairSimFrameGPU::dragModel`), the default; a preset selects the physical drag. The current solver (the far tier's
  fallback) keeps `hair.sim`'s `damping`.
- **One wind for foliage and hair, with no dependency between the plugins.** The renderer already had a consumer-neutral
  view of ProceduralWind's field (`shaders/include/dynamicWindShared.hlsli`: the frame state's layout and the field's sampling);
  this step adds to it the sampling in renderer space (`DynamicWindSampleRenderer`) and the gust every consumer multiplies by
  (`DynamicWindGust`, two sines on the wind's clock with a per-consumer phase: ProceduralWind's transient path now calls it,
  the same arithmetic as before), and a core header with the resources' names (`Extensions/DynamicWindField.h`;
  ProceduralWind's `DynamicWindGPU.h` takes its names from it). `Hair::Simulate` looks the frame state up by name in its graph
  when it is declared (`RequestResourcePtr`, allowing failure) and declares it and the two field slices when they are there;
  the shader then takes the air's velocity as the field's exposure vector times its strength times `hair.sim
  procedural_wind_speed` (m/s at strength 1; 10 by default, so SARP's 0.35 is a 3.5 m/s breeze) times `DynamicWindGust` at the
  wind's own clock, whenever `wind_source` is `procedural` (the default) and the plugin's strength is above 0, and `hair.sim
  wind` otherwise. A guide does not sleep while it reads the field. The hair plugin links nothing of ProceduralWind's. The older
  bone path (`SimulateWindBonesCS`) has its own gust and was left alone.
- **To test it in the demo** (which does not have ProceduralWind), `BR_DEMO_PROCEDURAL_WIND="strength,gust,x,y"` adds the
  plugin with that state (Skyrim-space direction; with no world cache its field is that direction everywhere).

### CPU tests against theory (`HairDragTests.cpp`, `HAIR_DRAG_ONLY=1`, `HAIR_DRAG_VERBOSE=1` prints these)

Default fibre (radius 40 um, 1300 kg/m^3), default rod (1e-6 s^2 at 1 cm; shape pull 0.005 where it says), 1/240 s substeps.

| Test | Theory | Code |
|---|---|---|
| Terminal velocity of a point, air, broadside / end-on | 0.45049 / 0.85744 m/s (Re 2.4 / 4.6) | the same to 5 digits at h = 1/240, 1/60 and 1/15 s |
| Terminal velocity of a point, water (buoyant), broadside / end-on | 3.7893 / 6.3538 mm/s | the same to 5 digits at every h |
| A free 10 cm strand falling broadside (the root speed at which it stays straight) | air 0.45049, water 0.0037893 m/s | 0.45058 (+0.02%), 0.0037893 |
| Static deflection of a 10 cm cantilever in a steady wind across it, simulated over theory (`q L^4 / 8 EI`), 8 / 16 / 32 segments | 1 | 0.05 m/s (Re 0.27): 0.88 / 0.93 / 0.96; 0.5 m/s (Re 2.7): 0.86 / 0.91 / 0.93; 1.5 m/s (Re 8): 0.83 / 0.88 / 0.91 (as S0's uniform load, converging) |
| Drag per unit mass for 1, 100 and 10,000 fibres a guide | equal | equal (exactly) |
| Head turn (25 cm strand hanging 9 cm from the axis, 90 degrees in 0.15 s, 4 s), with the pull: tip's peak distance from its rigid pose / settle (tip under 5 mm/s for 0.25 s) | | rate 108 mm / 2.53 s; air 101 mm / 0.90 s; water 130 mm / 2.73 s; water with added mass 130 mm / 2.67 s |
| The same, pull off | | rate 161 mm / 3.17 s; air 160 mm / 1.18 s; water 159 mm, not settled in 4 s: it floats up 96 mm (the rest state is groomed for air's weight) |
| Stability, water: 1 substep of 1/60 s and of 1/15 s | finite, settles | finite, settles (0.9 s, 0.33 s), peak 107 and 46 mm |

**What the stability test found:** in water the result depends on the substep, far more than in air. The tip's largest
difference from the 16-substep run is 7 mm in air at 4 substeps (the rate: 23 mm) and 75 mm in water, and 16 against 64
substeps in water still differ by 31 mm. The drag is exact for what it sees, but the constraints' moves (the pull, bending,
stretch) are made after it with unit mass: in water `kh` is 2.5 at 1/240 s, the drag takes nearly all of the velocity the
constraints gave in the substep before, and a strand creeps back toward its shape at a rate that goes with the substep
(`h / c`) instead of the overdamped rate `1 / (c k)`. Added mass changes nothing for the same reason (a fibre's drag time in
water is 2 ms). Drag in the solve's mass (`M + h C` in the banded solve and the stretch passes, as `rod_pull_in_solve`'s
weights do on the CPU) is what would make water converge; not built.

### On the GPU: the writeup's benchmarks (one run a configuration)

`hair_stress.cs` (`HAIR_STRESS_MEDIUM`, a `hair.medium` object; new cases `stop`: moving away from the camera at 1.2 m/s and
stopped in 0.08 s, 1.5 g; `gust_short`: 8 m/s across for 0.3 s), capsules, the rod's defaults, settle limit 8 s. Cells:
deviation peak mm / settle by the fastest point s / rest window's fastest point mm/s / strain max % / stretched guides at most /
style loss mm. No case lingered (over 50 mm/s) and no end state is floating or penetrating in any run. The old drag is the
rate with the tangent fix.

| groom | case | old drag (rate 3/s) | physical, air | physical, water |
|---|---|---|---|---|
| wstraight | turn (180 deg in 0.4 s) | 52.9 / 1.40 / 0.0 / 0.16 / 0 / 0.02 | 61.3 / 0.38 / 0.0 / 0.05 / 0 / 0.03 | 104.2 / 1.85 / 4.9 / 0.18 / 0 / 1.87 |
| wstraight | stop | 39.3 / 1.33 / 0.0 / 0.26 / 0 / 0.02 | 67.7 / 0.42 / 0.0 / 0.10 / 0 / 0.03 | 140.3 / 2.13 / 4.8 / 0.50 / 0 / 2.01 |
| wstraight | gust_short | 55.6 / 1.10 / 0.0 / 0.12 / 0 / 0.02 | 157.6 / 0.47 / 0.0 / 2.81 / 2 / 0.03 | (a current: strain 56%) |
| wstraight | wind_steady (6 m/s) | 43.2 / 1.23 / 0.0 / 0.12 / 0 / 0.02 | 144.7 / 0.47 / 0.0 / 0.14 / 0 / 0.03 | (45%) |
| wstraight | wind_gust (12 m/s +-60%) | 78.5 / 1.40 / 0.0 / 0.20 / 0 / 0.02 | 164.6 / 0.47 / 0.0 / **9.55** / 50 / 0.03 | (273%) |
| wcurly | turn | 59.1 / 1.05 / 0.0 / 0.25 / 0 / 0.05 | 81.7 / 0.45 / 0.0 / 0.01 / 0 / 0.04 | 121.9 / 4.97 / 2.9 / **62.7** / 8 / 5.69 |
| wcurly | stop | 32.5 / 0.98 / 0.0 / 0.07 / 0 / 0.05 | 65.8 / 0.42 / 0.0 / 0.23 / 0 / 0.04 | 142.2 / 2.08 / 4.4 / **50.7** / 9 / 5.80 |
| wcurly | gust_short | 40.4 / 0.87 / 0.0 / 0.01 / 0 / 0.05 | 106.7 / 0.82 / 0.0 / **134.7** / 136 / 0.06 | (530%) |
| wcurly | wind_steady | 31.6 / 0.88 / 0.0 / 0.01 / 0 / 0.05 | 98.0 / 0.72 / 0.0 / **139.5** / 14 / 0.06 | (344%) |
| wcurly | wind_gust | 53.4 / 0.98 / 0.0 / 0.02 / 0 / 0.05 | 112.7 / 0.62 / 0.0 / **473.0** / 672 / 0.04 | (799%) |

The stress suite's own wind cases on its procedural grooms (rate, then physical air; same cells without the style loss):

| groom | wind_steady | wind_gust |
|---|---|---|
| straight | 39.8 / 1.37 / 0.0 / 0.00 / 0; 127.6 / 0.68 / 0.0 / 0.08 / 0 | 69.4 / 1.67 / 0.0 / 0.08 / 0; 142.7 / 0.82 / 0.0 / 1.76 / 0 |
| wavy | 38.9 / 1.35 / 0.0 / 0.00 / 0; 128.8 / 0.55 / 0.0 / 0.09 / 0 | 68.8 / 1.53 / 0.0 / 0.07 / 0; 146.6 / 1.27 / 15.2 / 2.53 / 6 |
| curly | 27.7 / 0.57 / 0.0 / 0.05 / 0; 120.5 / 0.95 / 0.0 / 0.17 / 0 | 55.4 / 0.60 / 0.0 / 0.32 / 0; 147.6 / 0.95 / 0.0 / **112.7** / 3,313 |

The water rows are "a dense groom submerged": the head turning and the character stopping under water (the wind cases in
water are currents of 6 to 19 m/s and say nothing useful; their strain is in brackets). In water hair settles in 2 to 5 s,
keeps creeping at 3 to 5 mm/s in the rest window as it floats (buoyancy takes 77% of its weight; the rest state is groomed for
air), and its style moves 2 to 6 mm.

**How the motion changed with physical air** (nothing else retuned): hair settles 2 to 3 times sooner after every motion
(0.4-0.8 s against 0.9-1.7 s), lags the head further in a turn or a stop (deviation +16 to +100%), and follows wind far more
(3 to 4 times the deviation): at 6 m/s the drag on a single fibre is 54 times its weight and at 19 m/s 400 times, and without
shielding every guide feels that. Curly guides cannot hold such loads in the rod as it is: a few to a few thousand of them
stretch (up to 473%) in the strong winds, which the rate never did; straight hair stretches 2 to 10% in the gusts. Head motion
in still air is fine (strain at most 0.23%).

### One wind for foliage and hair (`hair_wind_share.cs`)

A wavy groom (10,000 strands) on an 11 cm head, physical air, the guides' mean deviation from their rigid pose: at rest, with
`wind_source` `procedural`, and with `hair.sim`'s wind set to the field's speed with no gust. With
`BR_DEMO_PROCEDURAL_WIND=0.6,0.5,0,1` (6 m/s along renderer -z): rest 0.01 mm, the field 44.35 mm (spread 6.04 mm over 6 s,
36 to 53 mm with the gust), `hair.sim`'s steady 6 m/s 42.87 mm (spread 0). Without the plugin the `procedural` source is
`hair.sim`'s still air (0.01 mm). Both runs pass with no error lines. The groom is radially symmetric, so the run checks the
field's speed and gust, not its direction.

### Cost (solo profile, `stress_cost.py`, every guide simulated, 1/60 s)

`Hair::Simulate`, rate against physical air: `wstraight` rest 0.136 / 0.136 ms, shaking 1.777 / 1.809, in the gust 1.359 /
1.358; `wcurly` rest 0.431 / 0.432, shaking 3.775 / 3.534, in the gust 2.549 / 2.561. No measurable cost (the shaking rows
differ by the motion).

### Controls

| Control | Default | Meaning |
|---|---|---|
| `hair.medium` `preset` | air | `air` (1.2 kg/m^3, 1.8e-5 Pa s) or `water` (998, 1e-3); also selects `drag: physical`. |
| `hair.medium` `density`, `viscosity` | air's | kg/m^3, Pa s. |
| `hair.medium` `buoyancy`, `added_mass` | true, false | The fluid's weight of the fibre's volume off gravity; a cylinder's added mass across the strand. |
| `hair.medium` `drag` | `rate` | `physical` (this section) or `rate` (the groom's `drag`, 1/s, half of it along, no buoyancy). |
| `hair.sim` `wind_source` | `procedural` | `procedural`: ProceduralWind's field where it is in the graph and blowing, else `wind`; `hair`: `wind` always. |
| `hair.sim` `procedural_wind_speed` | 10 | m/s of air at the field's strength 1 and exposure 1. |

GPU data: `HairInstanceGPU` 208 to 224 bytes (`dragBuoyancy`, `dragViscousRate`, `dragReynoldsPerSpeed`, `dragAddedMass`),
`HairSimFrameGPU` 160 to 176 (`dragModel`, `windSource`, `proceduralWindSpeed`); the simulate pass's root constant 30 is the
wind frame state's descriptor (`HAIR_INVALID_INDEX` without it).

### Proposed default

**The rate stays the default; the physical drag is `hair.medium`'s.** Physical air is better on settling and costs nothing,
but it is worse on the suite's winds (curly guides stretched 113 to 473%, where the rate stays under 0.4%), and the rule was
"no worse on the suite". The cause is the model's missing shielding, not the drag law: proposed for M1 to make the physical
drag the default once the volumetric transmittance scales the wind and the drag inside the groom, and to rerun this table
then. The rate model is kept for that comparison.

### Scenarios and checks

- `HairCoreTests` (ctest `HairCore`): passes (116 s), with the drag tests and the tangent fix.
- Regression with the new defaults (`regress_m0.out`, two slots): `hair_single` 23, `hair_lod_sweep` off and simulated 462 each, `hair_sim` 67, `hair_tiers` 3,
  `hair_sim_lod` 101, `hair_crowd` 500 and 495 (not simulated), `hair_stress` 41: all pass, no error lines.
- `hair_stress.cs` runs above: every check passes; new `HAIR_STRESS_MEDIUM` and cases `stop`, `gust_short`.
- New scenario `hair/hair_wind_share.cs` (`HAIR_WIND_OUT`): passes with and without the plugin.
- ProceduralWind's shader with the shared gust compiles (`SimulateWindInstancesCS`, `SimulateWindBonesCS`); its foliage path
  was not run (the demo has no trees with wind profiles), and SARP's host was not built (agents may not build it).
- Not done: the debug-layer drive.

### What is still open, for M1

- **Shielding** is what the physical drag needs before it can be the default: the transmittance through S5's grid's fibre
  volume should scale the relative wind (and the drag in still air) inside the groom.
- **Drag in the solve's mass** for water (`M + h C` per point, anisotropic, in the banded solve and the stretch passes): until
  then water results depend on the substep and curls stretch 50-63% under water.
- **Strong loads on curls:** guides stretched under the physical drag's winds although the substep count follows their speed;
  the bounded stretch correction gave up rather than hold them.
- The medium is per scene, not per instance (a per-instance override would be one more field on the instance's row).
- The ProceduralWind field's speed scale (`procedural_wind_speed`) is a guess: its strength is a forcing scale for trees.
  Direction was not checked on the GPU (symmetric groom), only the speed and the gust.
- The rest state is solved for air's weight; a groom that lives under water would want its rest state for the buoyant weight.

## Volumetric wind and shielding (M1)

Built and measured 2026-11-30 (stage 4, step M1 of the medium-aware simulation; the user's writeup's sections 1.1, 4.3 and 7).
With the physical drag (`hair.medium`), the air now reaches a guide point through the hair and the body in front of it: the
collective grid's fibres take the air's momentum as it crosses them, the body's colliders stop it, and the air left inside the
groom moves with the hair. The drag is also in the rod solve's mass, so water no longer depends on the substep. **The default
drag is still the rate** (below: curly guides still stretch in the strongest gust). Raw results and the tools are in the M1
scratch folder (`hairM1`, durable copy `hair_tools\hairM1`): `m0_table.py` (the tables), `q_g1_jobs.txt` (the runs),
`cost_m1.sh` (the solo profiles), `results\` (the tables and cost files), `air_scheme.py` (the march's integration, against a
fine reference).

**Licence.** Unity's `com.unity.demoteam.hair` is under the Unity Companion License (use in Unity-dependent projects only), so
nothing was taken from it. Its wind kernels (`HairSimComputeVolume.compute`: `KVolumeWind`, `WindTransmittanceSegment`,
`WindTransmittanceBackground`) were read for reference only. Its transmittance is `exp(-k * sum rho^(2/3) ds)` with an artist's
`k`, solids at transmittance 0, and a background march along the cell's velocity. The form below is derived independently.

### What changed and why this form

- **The air a point sees** (`hairSimulate.hlsl`, at the frame's start, kept in the point's eighth scratch row
  `HAIR_ROD_SCRATCH_AIR`): `u = v + T (u_free - v)`. `u_free` is the free air (`hair.sim` wind or the ProceduralWind field), `v`
  is the hair's mean velocity about the point (the grid's momentum over its mass, trilinear, the point's own guide included), and
  `T` is the transmittance gathered from the grid's cells. The relative wind a point sees, `u - v = T (u_free - v)`, is the free
  relative wind scaled by `T`, as the plan asks. Inside dense hair `T` is near 0, so the trapped air moves with the hair and drag
  acts only against a point's motion relative to its neighbours: **stationary-air resistance**. The same formula covers wind and
  still air. In still air the relative flow is the hair's own motion, `-v`, and the march below goes along `v`, so the hair at
  the front of a moving groom meets the air. Unity's separate background term is not needed.
- **The transmittance** (pass `Hair::Grid`'s fourth dispatch, `HairGridAirCS` in `hairGrid.hlsl`; one more float a cell,
  `Hair.GridAir`). For each cell, the relative flow at its centre is `u_free - v_cell`. The march goes upstream from the cell's
  face, one voxel a step, to the grid's edge, and integrates the **air's one-dimensional momentum balance** through the fibres:
  `rho_f U dU/ds = -L mu F(Re) U`. Here `L` is the fibre length per cubic metre (the grid's fibre-volume channel: a unit is
  `1 / gridMassScale` metres of fibre, times the entity's scale, over `voxel^3`) and `F` is the same cross factor the fibres'
  drag uses (`HairDragCrossFactor`), so **the air loses what the fibres take**. In optical-depth form this is
  `dU/ds = -sigma U` with **`sigma = L (d / 2) C_D(Re)`**: the fibres' frontal area per cubic metre times half their drag
  coefficient. That is the physical calibration of `k`, from the fibre volume fraction `phi = L pi r^2` and the diameter:
  `sigma = 2 phi C_D / (pi d)`. `hair.medium shield_scale` (1) is the artist's scale on it.
  - Unity's `rho^(2/3)` is not used: it has no derivation, and for randomly placed fibres the optical depth is linear in the
    frontal area per volume (Beer-Lambert). The orientation factor is taken as 1 (wind across the hair); M3's orientation tensor
    supplies the real one.
  - Numbers for the default 80 um fibre (`HairDragTests.cpp`): at `phi` 0.5%, `sigma` is 247 / 122 / 72 per metre at 0.5 / 2 /
    8 m/s (`C_D` 6.2 / 3.1 / 1.8). The test grooms are about 2% in their bulk (wcurly holds 0.093 kg of fibre), so the air
    stops within a few millimetres of the windward surface.
  - **Integration** (`HairAirAttenuated`): each step is two halves, each exact for the loss linearized about the half's start
    speed, `dU/ds = -(A + B U)`. At low speed the loss is nearly constant, so the air stops within a finite depth. Holding
    `sigma` over a 2 cm step was up to 77% off against a fine Runge-Kutta reference; this scheme is within 6%.
  - **What a cell holds** (`HairAirCellSpeed`): the speed at which the cell's fibres, all moving at it, would take exactly the
    momentum flux the air loses crossing them, `sink F(U_eff) U_eff = (U_in^2 - U_out^2) / 2d`. It is not the value at the
    centre: with the air stopped a few millimetres into the hair, every cell with hair in it read nearly 0, and the points took
    a third of what the air lost (first GPU try: wcurly in the steady wind, 0.38 N taken of 1.16 N lost). It is not the path's
    mean speed either, because quadratic drag undercounts it.
  - **The gather** takes the root mean square of the corners' `T`, not their mean. In the form-drag range a point's drag goes
    as `T^2`, and the mean lost up to half the force where neighbouring cells differ.
  - **Solid occlusion:** each step evaluates the instance's capsules (head and body, at the frame's pose, through the attach
    bone when there is one) and the mesh collider's field (`HairMeshFieldDistance` in its entity's mesh space). A step within
    half a voxel of a surface lets through the share outside it, so the air behind the head is stopped.
- **The momentum balance is measured** (metrics `air_lost_newtons`, `air_taken_newtons`): what the air loses crossing the cells
  (the air pass) against what the guide points take along the relative flow (the simulate pass). It is 0.64 to 1.11 over the
  wind cases below (wstraight 0.99, wcurly in the steady wind 0.74). The momentum the air loses is therefore what the hair
  receives, within the grid's resolution, not an independent per-fibre drag on every fibre. M0's unshielded drag put 10 or more
  times the momentum flux of the wind into the groom.
- **Tiers and sleep.** The near and mid tiers have grids (mid at 16 cells a side) and are shielded by them. **The far tier has
  no grid.** Its points take `v` as the entity's velocity and `T` as one scalar per asset, `HairInstanceGPU::airFarTransmittance`.
  That scalar is the root mean square of `T` over the guide points, last measured on any gridded instance of the asset (metric
  `HAIR_SIM_METRIC_AIR_SQUARES_SUM`, read back by `HairRuntime`), and 1 before any. The root mean square keeps the groom's total
  force where the drag is quadratic. A crowd's far grooms are thus shielded like their near copies at no cost. Sleep is
  unchanged: a gust on a wind (`HAIR_SIM_SLEEP_GUSTY`) and the ProceduralWind field already keep guides awake, and in a steady
  wind a guide that has come to rest sleeps, because nothing that sets its `T` moves while every guide about it is still.
- **Drag in the solve's mass** (`hair.medium drag_in_solve`, on; with the physical drag only). Backward Euler with the drag in
  the step is `(M + h C)(x - y~) / h^2 = F(x)`, where `y~` is the drag-relaxed target M0 already computes. So every constraint
  correction sees each point's inverse mass as `w = 1 / (1 + a + h k)`, where `k` is the drag rate across at the substep's
  start speed and `a` is the added-mass ratio (`HairDragSolveWeight`). `w` is used in:
  - the banded rod solve (`contact.keep *= w`, the normal reaction times `w`);
  - both stretch-pass paths (the pivots and the back substitution);
  - the shape pull (compliance over `w`).

  One weight per point, isotropic. The solve's bend rows act across the strand, and the stretch rows are stiff, so only the
  weights' ratios matter there. An anisotropic `W` in the banded solve's outer products is not built. The rate model's
  arithmetic is untouched (`g_HairDragInSolve` false: every weight is exactly 1). The rate run of `wstraight` in the steady wind
  is deterministic and matches M0's to about 1e-6 relative: deviation peak 43.245047 against 43.245107 mm. That is the
  recompiled shader's rounding, not a change of arithmetic. The cosserat solver gets the shielded air but not the weights.
- Data: `HairSimFrameGPU` 176 to 192 bytes (`airFlags`, `airShieldScale`, `airKinematicViscosity`, `airDensity`);
  `HairInstanceGPU` keeps 224 (`airFarTransmittance` in the former pad); `Hair.SimScratch` 7 to 8 float4 a row (128 B; the pool
  28 to 32 MB); `Hair.GridAir` 4 MB; metrics 118 to 127 (`HAIR_SIM_METRIC_COUNT` 128). **The grid's int channel layout is
  unchanged** (5 now; Q at 5 and a fluid velocity at 11 when M2/M3 raise it). M1's air is a float per cell in a parallel
  buffer, because it is written by its own pass, not splatted.

### CPU tests (`HairDragTests.cpp`, `HAIR_DRAG_ONLY=1 HAIR_DRAG_VERBOSE=1`)

| Test | Result |
|---|---|
| Head turn (M0's), largest tip difference from the 64-substep run, drag in the mass off / on | air: 4 substeps 9.1 / 5.3 mm, 16 substeps 2.0 / 1.3 mm; **water: 98.8 / 3.3 mm and 31.1 / 6.6 mm**; water with added mass 79.3 / 11.0 and 20.6 / 7.3 mm |
| The same, the rate model | bit for bit the same with the option on and off |
| Air through a uniform slab (0.1 to 2% fibre, 0.5 to 8 m/s, 1 / 2 / 4 cm) against a fine Runge-Kutta integration | within 7% of `T` (0.014 where `T` < 0.2); e.g. 0.5%, 8 m/s: 0.436 / 0.116 / 0 against 0.437 / 0.126 / 0 |
| `sigma` against `L (d/2) C_D` | equal (1e-3) |
| A cell's speed: its fibres' drag at it over the momentum flux the air loses (0.05 to 2%, 0.3 to 20 m/s) | 1.000 to 1.002 |

With the drag in the mass, water's head turn no longer settles in 2.7 s. The strand creeps back at the overdamped rate,
`1 / (c k)`, and floats (rest 63 to 74 mm at every substep count). The 4-substep "settle" M0 measured was the artifact.

### On the GPU: M0's table again (one run a configuration)

`hair_stress.cs`, capsules, the rod's defaults, settle limit 8 s, `HAIR_STRESS_MEDIUM {"preset": "air"}` (shielding and drag in
the mass on). The rate and unshielded air columns are M0's runs (the rate's arithmetic is unchanged). Cells: deviation peak mm /
settle by the fastest point s / rest window's fastest point mm/s / strain max % / stretched guides at most / style loss mm. No
case lingered, and no end state is floating or penetrating.

| groom | case | rate (M0) | physical air (M0) | **physical air, shielded** |
|---|---|---|---|---|
| wstraight | turn | 52.9 / 1.40 / 0.0 / 0.16 / 0 / 0.02 | 61.3 / 0.38 / 0.0 / 0.05 / 0 / 0.03 | 68.6 / 2.03 / 2.3 / 0.18 / 0 / 0.03 |
| wstraight | stop | 39.3 / 1.33 / 0.0 / 0.26 / 0 / 0.02 | 67.7 / 0.42 / 0.0 / 0.10 / 0 / 0.03 | 43.4 / 1.92 / 1.9 / 0.29 / 0 / 0.03 |
| wstraight | gust_short | 55.6 / 1.10 / 0.0 / 0.12 / 0 / 0.02 | 157.6 / 0.47 / 0.0 / 2.81 / 2 / 0.03 | 55.9 / 1.97 / 1.7 / 0.06 / 0 / 0.03 |
| wstraight | wind_steady | 43.2 / 1.23 / 0.0 / 0.12 / 0 / 0.02 | 144.7 / 0.47 / 0.0 / 0.14 / 0 / 0.03 | 41.1 / 1.95 / 1.6 / 0.03 / 0 / 0.03 |
| wstraight | wind_gust | 78.5 / 1.40 / 0.0 / 0.20 / 0 / 0.02 | 164.6 / 0.47 / 0.0 / 9.55 / 50 / 0.03 | 78.7 / 1.98 / 2.0 / 0.08 / 0 / 0.02 |
| wcurly | turn | 59.1 / 1.05 / 0.0 / 0.25 / 0 / 0.05 | 81.7 / 0.45 / 0.0 / 0.01 / 0 / 0.04 | 73.5 / 1.40 / 0.0 / 0.72 / 0 / 0.09 |
| wcurly | stop | 32.5 / 0.98 / 0.0 / 0.07 / 0 / 0.05 | 65.8 / 0.42 / 0.0 / 0.23 / 0 / 0.04 | 41.9 / 1.20 / 0.0 / 0.09 / 0 / 0.09 |
| wcurly | gust_short | 40.4 / 0.87 / 0.0 / 0.01 / 0 / 0.05 | 106.7 / 0.82 / 0.0 / **134.7** / 136 / 0.06 | 25.9 / 0.93 / 0.0 / 0.01 / 0 / 0.09 |
| wcurly | wind_steady | 31.6 / 0.88 / 0.0 / 0.01 / 0 / 0.05 | 98.0 / 0.72 / 0.0 / **139.5** / 14 / 0.06 | 18.6 / 0.92 / 0.0 / 0.01 / 0 / 0.09 |
| wcurly | wind_gust | 53.4 / 0.98 / 0.0 / 0.02 / 0 / 0.05 | 112.7 / 0.62 / 0.0 / **473.0** / 672 / 0.04 | 36.9 / 1.08 / 0.0 / **101.9** / 41 / 0.09 |

The stress suite's own wind cases (rate; unshielded air; shielded air):

| groom | wind_steady | wind_gust |
|---|---|---|
| straight | 39.8 / 1.37 / 0.0 / 0.00 / 0; 127.6 / 0.68 / 0.0 / 0.08 / 0; 64.8 / 1.92 / 4.1 / 0.02 / 0 | 69.4 / 1.67 / 0.0 / 0.08 / 0; 142.7 / 0.82 / 0.0 / 1.76 / 0; 93.0 / 1.92 / 4.3 / 1.38 / 0 |
| wavy | 38.9 / 1.35 / 0.0 / 0.00 / 0; 128.8 / 0.55 / 0.0 / 0.09 / 0; 63.5 / 1.75 / 2.9 / 0.07 / 0 | 68.8 / 1.53 / 0.0 / 0.07 / 0; 146.6 / 1.27 / 15.2 / 2.53 / 6; 92.6 / 1.75 / 3.0 / 0.80 / 0 |
| curly | 27.7 / 0.57 / 0.0 / 0.05 / 0; 120.5 / 0.95 / 0.0 / 0.17 / 0; 50.2 / 0.70 / 0.0 / 0.22 / 0 | 55.4 / 0.60 / 0.0 / 0.32 / 0; 147.6 / 0.95 / 0.0 / **112.7** / 3,313; 92.1 / 0.95 / 0.0 / **59.8** / 821 |

The whole default suite (3 grooms, 6 cases), shielded against the rate (M0's regression run): every case passes with no
lingering. Deviations are within -23% to +54% of the rate's. Settles are 0.0 to 0.4 s longer. The rest window's fastest point is
2.5 to 4.8 mm/s on straight and wavy hair, against 0.0: this is the bulk sway still decaying, which reaches 0 later; it is not a
gain. The curly gust above is the one strain failure (`results\table_suiteall.md`).

- **Strain under wind:** with shielding, curly strain is back at the rate's level in the steady wind and the short gust (0.01%
  where unshielded air gave 135 to 140%), and much lower in the strong gust (wcurly 473 to 102%, the suite's curly 113 to 60%).
  That is not under 1 to 2%. In the 12 m/s plus or minus 60% gust, the outer points take 410 to 640 m/s^2 (40 to 65 times
  gravity: an exposed fibre's real drag at 19 m/s), and the curled guides on the windward surface cannot hold that load.
  Straight and wavy hair stay at 1.4% and under.
- **Drag in the mass in air** changes little: wcurly without it (`shnoins`) 17.6 / 35.7 / 24.5 mm deviation and 0.01 / 115.8 /
  0.01% strain (steady / gust / short), against 18.6 / 36.9 / 25.9 and 0.01 / 101.9 / 0.01 with it. Shielding is what fixed the
  winds.
- **Motion:** in wind, the shielded groom moves about as the rate makes it (wstraight within 5%; wcurly 40% less, because its
  curls are denser), and a third to a quarter as much as unshielded air. **It settles slower than both**: 1.2 to 2.0 s against
  the rate's 1.0 to 1.4 and unshielded air's 0.4 to 0.5. This is the physics of the model: a swinging groom carries its air with
  it, and only its outer layer meets still air. In the turn, the air loses 0.009 to 0.019 N, which is a bluff body's drag at
  that speed, about 0.25 /s of damping on the bulk swing. M0's faster settling came from counting every fibre as exposed, which
  over-damps the bulk 25 or more times. What damps the bulk now is the grid's PIC (internal) and the rod.

**Inner against outer, and behind the head** (means over each case's motion):

| case | transmittance, mean (windward / downwind of the groom's centre) | points the air reaches with < half its relative velocity | drag on inner / outer points, m/s^2 |
|---|---|---|---|
| wstraight wind_steady (6 m/s) | 0.078 (0.160 / 0.076) | 98% | 12 / 126 |
| wstraight wind_gust | 0.078 (0.157 / 0.089) | 99% | 37 / 412 |
| wcurly wind_steady | 0.075 (0.152 / 0.071) | 98% | 13 / 160 |
| wcurly wind_gust | 0.070 (0.156 / 0.071) | 99% | 36 / 510 |
| straight (suite) wind_steady | 0.176 (0.293 / 0.152) | 89% | 27 / 143 |
| curly (suite) wind_gust | 0.158 (0.361 / 0.115) | 92% | 87 / 641 |
| wstraight turn (still air) | 0.055 | 96% | 0.6 / 4.1 |
| wcurly turn (still air) | 0.043 | 97% | 1.4 / 6.7 |

Outer points take 5 to 15 times the drag of inner ones. Downwind of the head, the transmittance is half to a third of the
windward side's.

### Water and the substep (`HAIR_STRESS_MEDIUM {"preset": "water"}`, turn and stop)

| groom, case | M0 (no drag in the mass), 4 substeps | no drag in the mass, 16 | **drag in the mass, 4** | **drag in the mass, 16** |
|---|---|---|---|---|
| wstraight turn | 104.2 / 1.85 / 4.9 / 0.18 | 125.5 / 1.92 / 17.2 / 0.14 | 155.0 / 4.48 / 15.2 / 0.42 | 155.1 / 4.08 / 18.5 / 0.43 |
| wstraight stop | 140.3 / 2.13 / 4.8 / 0.50 | 138.1 / 2.98 / 13.8 / 0.15 | 167.7 / - / 44.1 / 0.49 | 163.0 / - / 50.8 / 0.08 |
| wcurly turn | 121.9 / 4.97 / 2.9 / **62.7** | 131.7 / 3.05 / 14.1 / 0.06 | 147.2 / 5.83 / 33.7 / **87.8** | 144.1 / 5.43 / 35.2 / 0.26 |
| wcurly stop | 142.2 / 2.08 / 4.4 / **50.7** | 125.6 / 3.43 / 15.5 / 0.20 | 159.3 / - / 39.1 / **32.2** | 162.1 / - / 30.9 / 0.24 |

(deviation peak mm / settle s / rest window's fastest point mm/s / strain %; "-": not settled in 8 s.)

- **The substep dependence is gone from the motion**: 4 and 16 substeps agree to within 3% on every peak, and the settle and
  rest speeds are alike. Without the drag in the mass, 4 against 16 substeps differ by 17 to 21% on the peaks. Water now creeps
  and floats instead of "settling". The end states show it: 158 to 1,275 guides moved and up to 236 floating. The rest state is
  groomed for air's weight, and buoyancy takes 77% of it (M0's open item). One run (wstraight stop, 16 substeps) ends its rest
  window at 50.8 mm/s, the scenario's lingering mark: this is that slow float, not a cycle.
- **Curls under water at 4 substeps still stretch** (88% and 32%; 0.24 to 0.26% at 16). The drag in the mass does not cure
  this. The water case needs 16 substeps, or the strong-load stretch work below.

### Cost (solo profile, `stress_cost.py` and `s9_crowd.py`, every guide simulated, 1/60 s)

`Hair::Grid` and `Hair::Simulate`, ms, the rate against shielded physical air, in the same session
(`results\cost_default_m1_rate/shield.json`):

| groom | rest | shaking | in the gust |
|---|---|---|---|
| wstraight `Hair::Grid` | 0.107 / 0.114 | 0.054 / 0.110 | 0.110 / **0.398** |
| wstraight `Hair::Simulate` | 0.140 / 0.159 | 1.797 / 1.674 | 1.399 / 1.627 |
| wcurly `Hair::Grid` | 0.187 / 0.199 | 0.104 / 0.138 | 0.185 / **0.489** |
| wcurly `Hair::Simulate` | 0.441 / 0.479 | 3.854 / 3.460 | 2.597 / 2.983 |

- The air pass costs what its marches cost. At rest in still air no cell has a relative flow, so it costs nothing measurable.
  In a wind every cell marches about 30 steps across a 32-cell grid: 0.29 to 0.30 ms. The simulate pass adds the gather
  (0.02 to 0.04 ms at rest). In the gust it rises by 0.23 to 0.39 ms, since the points move differently. Shaking, it is
  cheaper (fewer adaptive substeps on calmer guides).
- **The crowd** (`s9_crowd.py`, 100 grooms, 26 simulated near with tiers: 2 near, 1 mid, 23 far; swaying, still air): `Hair::Grid`
  0.072 to 0.304 ms, `Hair::Simulate` 0.773 to 0.861 (0.830 with physical air unshielded), the simulation (grid, simulate,
  guide levels) **1.25 to 1.57 ms**. Facing away, 0. The far tier pays only its scalar.
- M0's cost table compared the rate with the rate: `cost_m0.sh` set `HAIR_STRESS_MEDIUM`, but `stress_cost.py` did not pass it
  to the demo. It does now. M0's "no measurable cost" for physical air is therefore unmeasured; the crowd's 0.830 against 0.773
  ms (the drag correlation's arithmetic, without shielding) is the measurement.

### Controls

| Control | Default | Meaning |
|---|---|---|
| `hair.medium` `shielding` | true | With the physical drag: the air through the grid's fibres and the body (`HairGridAirCS`), the air inside moving with the hair. |
| `hair.medium` `shield_scale` | 1 | The artist's scale on the fibres' optical depth (0: no shielding). |
| `hair.medium` `drag_in_solve` | true | With the physical drag: the drag in the rod solve's mass (`HairDragSolveWeight`). |

`hair.sim` metrics per instance: `air_points`, `air_transmittance_mean`, `air_transmittance_rms`, `air_far_transmittance`,
`air_leeward_points`, `air_leeward_mean`, `air_windward_mean`, `air_inner_points`, `air_inner_force_mean`,
`air_outer_force_mean`, `air_lost_newtons`, `air_taken_newtons`. `hair_stress.cs` reports them per case (`air`).

### Proposed default

**The rate stays the default.** Physical air with shielding is consistent with the drag law and the momentum the wind carries.
It cuts the stretch of curly hair in wind by 5 to 14 times (to the rate's in the steady wind and the short gust). It costs
0.3 ms a groom in wind (the air pass) and 0.3 ms on the 26-instance crowd. It is not "no worse than the rate on the suite": the curly gust still stretches guides 60 to 102% where the rate
keeps them under 0.4%, every motion settles slower (0.0 to 0.6 s), and the rest window keeps 2 to 5 mm/s on the radial grooms.
The physical model is `hair.medium {preset: "air"}`. Making it the default needs (1) curls that hold the gust's load on their
exposed layer (the stretch item below), and (2) a decision on bulk damping. Physically, air barely damps a swinging groom; the
rate's 3/s is mostly an internal-friction stand-in. The plan's "faster settling of physical air" came from the unshielded
model's overcounting and does not survive shielding.

### Scenarios and checks

- `HairCoreTests` (ctest `HairCore`): passes, with M1's drag-in-mass, slab, and cell-speed tests.
- `hair_stress.cs` runs above: every check passes (`q_g1.out`). New per-case `air` block.
- The regression on the final build (`regress_m1.out`, two slots; the scratch stride, frame row and metrics changed for every run): `hair_single` 23, `hair_lod_sweep` off and simulated 462 each, `hair_sim` 67, `hair_tiers` 3, `hair_sim_lod` 101, `hair_crowd` 499 and 495 (not simulated), `hair_stress` 41: all pass, no error lines.
- Not done: the debug-layer drive; the mesh bust with shielding (the field occlusion is the same code path as the colliders'
  `HairColliderGap` field branch, but untested on the GPU); a crowd in wind.

### What is still open, for M2

- **Strong loads on curls**: wcurly and curly guides still stretch 60 to 100% in the 12 m/s plus or minus 60% gust, on the
  exposed layer (the rod's stretch passes give up under 40 to 65 g). This now limits physical air, not the drag law.
- **Bulk damping**: with shielding, the air damps a moving groom as a bluff body (about 0.25 /s). Settling relies on the grid's
  PIC and the rod. An internal-friction model, or a PIC tied to the fibre volume fraction, would replace the rate's role.
- **Resolution**: the air stops within millimetres while cells are 2 to 4 cm. The cell's momentum-conserving speed and the RMS
  gather keep the totals (taken / lost 0.64 to 1.11), but not the fine profile. M2's finer grids, or a sub-cell depth, would.
- **No flow round the groom**: the march is one-dimensional along the free flow. Air that goes around the head, wakes, and
  entrainment after motion stops are M2's. Downwind of the head, `T` is only what the head's colliders and the hair in front
  leave.
- **Anisotropy**: the optical depth ignores the fibres' orientation (wind along the hair is taken as across). That is M3's
  orientation tensor. The drag in the mass is isotropic (the across rate).
- Water: the rest state for buoyant weight (M0's item) now shows as a steady float; curls under water need 16 substeps.
- The rate model's shader was recompiled, so its results differ from M0's in the last digits (about 1e-6), while staying
  deterministic.

## Local airflow (M2)

Built and measured 2026-11-30 (stage 4, step M2 of the medium-aware simulation; the user's writeup's sections 1.2, 3.3, 4.1 to
4.3, 6 and 7). With the physical drag and `hair.medium {airflow: true}`, a near-tier character now has a persistent,
incompressible air velocity field about it. The field is in its collective grid, moves with it, flows round its head and
body, and exchanges momentum with its hair both ways: hair moving through still air entrains it, and the air keeps moving
after the hair stops. **The default drag is still the rate** (below). Raw results and the tools are in the M2 scratch folder
(`hairM2`, durable copy `hair_tools\hairM2`): `q_g1_jobs.txt` (the runs), `m0_table.py` and `fieldsum.py` (the tables),
`results\` (tables and cost files), `cost_m2.sh` (the solo profiles), `q_tiers.ps1` (the tier runs), `air_slice.py` and `viz\`
(the field drawn).

### What changed and why this form

- **The grid is the collective grid.** The field lives in S5's grid of the instance, in the fluid channels the stage 4 layout
  reserved (`HairGridShared.h`: `HAIR_GRID_CHANNELS` 5 to 14, the orientation tensor Q reserved at 5 for M3 and not written,
  the fluid at `HAIR_GRID_FLUID` 11). The grid is world-aligned and its origin is on whole voxels, so it translates with the
  character and does not turn with the head. For an instance with a field the cube is larger by `air_margin` (25%), for the air
  about the hair, and has at most `air_resolution` (32) cells a side. `wcurly` then has 5.8 cm cells, against 4.6 cm without the
  margin. The S5 grid's PIC and the M1 march use the same, larger cells for
  such an instance.
- **A stable allocation** (S5's open item, for every grid): an instance holds its block of cells from frame to frame
  (`RowAllocator` `gridBlocksAir` / `gridBlocksRest` in `HairRuntime.cpp`, `ReleaseGridBlock`) while its grid keeps its size.
  Grids that may hold a field take theirs from the first `HairCapacities::airCells` (393,216) cells, which the air passes'
  working rows cover (`Hair.AirWork`, two `float4` a cell, 12.6 MB). Others take the rest first. The clear pass leaves the
  fluid channels alone (`HAIR_GRID_CLEARED_CHANNELS`). A block that changes size, or an instance that loses its grid, starts
  the field again. With the default (no airflow) this changes where a grid's cells are, not what is in them: M1's
  `wstraight` `wind_steady` with shielding reproduces M1's run to the digit (deviation peak 41.1 mm, strain 0.03%).
- **A staggered (MAC) grid.** Each cell holds the velocity's x, y and z components on its lower x, y and z faces. The
  projection then leaves a divergence of zero up to the pressure solve's tolerance. A collocated grid (the classic real-time
  form) keeps a mismatch between its gradient and its divergence and a checkerboard mode. The storage is the same three
  floats a cell. The outermost layer of cells is the far field: its faces hold the free air, and its pressure is 0, so air
  comes in and goes out freely on every side (`HairAirFarCell`, `HairAirFarFace` in `HairAirShared.h`).
- **The field holds the disturbance of the free air.** The air is `U + u'`. `U` is the free air (`hair.sim` wind or the
  ProceduralWind field), and `u'` is what the channels hold. The free air is the far field's flow, which its own pressure
  drives, and the disturbance obeys the same equations, advected by the whole velocity. So the wind reaches the inside of the
  grid at once and leaves it at once, and no history of the free air is kept. Found in the first runs: storing the whole
  velocity, a wind switched on stalled inside the grid. The open sides (pressure 0 on both) cannot hold the pressure
  difference that would drive it in: the hair saw 0.08 m/s of a 6 m/s wind and the field held 107 J. A disturbance
  advected against the free air "a step ago" failed for the opposite reason: `hair.sim` wind has no history.
- **The solver, once a frame** (`shaders/hairAir.hlsl`; seven passes inside `Hair::Grid`, after the grid's splat and measure,
  over the air cell groups, with a barrier between them):
  1. `HairAirAdvectCS`: semi-Lagrangian advection of the disturbance, a midpoint (second-order) backtrace through the whole
     air as the last step left it. The field is read at the origin it was written at (`HairGridStateGPU::airOrigin`) and
     written at the grid's origin now, so the advection is also the field's shift by whole cells when the grid translates.
     The result goes to `Hair.AirWork`.
  2. `HairAirVorticityCS`: the vorticity at each cell's centre, and whether the centre is inside a body (the instance's
     capsules at the frame's pose, through the attach bone, and its mesh collider's field, as M1's march finds them).
  3. `HairAirForcesCS`: on a face next to a body, the body's own velocity there (its rigid motion over the frame), so no air
     goes through it. Elsewhere, vorticity confinement (Fedkiw, Stam and Jensen 2001), `epsilon h (N x omega)`, with
     `air_vorticity` epsilon 0.3.
  4. `HairAirPressureCS`, `air_pressure_iterations` (20) times two: red-black Gauss-Seidel sweeps of `phi = p dt / rho`, with
     over-relaxation 1.7, warm-started from the step before while the grid has not moved. The far field is `phi = 0`, and a
     body is no flow (its face is left as it is).
  5. `HairAirProjectCS`: `u -= grad phi` on every solved face, with a copy in `Hair.AirWork`.
  6. `HairAirExchangeCS`: the exchange with the hair (below), last.
  7. `HairAirMeasureCS`: the divergence left after the projection and after the exchange, the energy, the largest
     disturbance, the wake, and the field's new origin.

  The default is semi-Lagrangian with a midpoint backtrace, without MacCormack or BFECC (see the results for what the
  numerical diffusion leaves). Red-black Gauss-Seidel was enough (below); multigrid was not built. Lattice Boltzmann was not
  evaluated: the semi-Lagrangian solver did not disappoint on the measures.
- **The exchange with the hair** (writeup section 4.2; `HairAirExchangeShare` in `HairAirShared.h`). For each solved face,
  the hair is the two cells either side: `m_h` is half their mass in kilograms, `v` their momentum over their mass (as M1's
  hair velocity), and the air's mass `m_f = rho voxel^3`. The drag per unit hair mass is a fibre's across at the relative
  speed, `rate` (M0's law, orientation factor 1: M3's tensor supplies the real one). Then
  `u' = u - s (u - v)` with `s = r a / (1 + a (1 + r))`, `a = dt rate` and `r = m_h / m_f`. This is the writeup's
  `J = dt k (u - v) / (1 + dt k (1/m_f + 1/m_h))` with `k = m_h rate`: implicit, stable for any `k`, momentum-conserving
  (`m_f (u - u') = m_h (v' - v)`), and with much hair in a cell both go to the mass-weighted mean, so the air moves with the
  hair. It is the same as backward Euler in the relative velocity, `J = dt k (u' - v')`. The guides read `u'`, the air after
  the exchange, and each point's own implicit drag toward it takes `J / m_h` (exactly for one point at the cell's mean
  velocity; per point and with the exact exponential, approximately). **The exchange is last** because the first build
  exchanged before the projection: the pressure then pushed back into the groom air the exchange had slowed, and the hair
  took 1.46 times what the air lost (`wcurly` in the steady wind). Its divergence is the next step's projection's to remove.
- **No transmittance on top of the field.** Inside an instance that reads the field, the guides take `u'` as the air at
  their fibres, with no transmittance (the simulate pass's row: velocity `u'`, transmittance 0). The exchange has already
  taken from the air what the hair takes, so multiplying it by M1's `T` would count the shielding twice. M1's march stays as
  the air of the mid tier, of the blend while the field fades in or out, and of the far tier's scalar. `HairGridAirCS`
  skips an instance whose guides read only the field. What the field does not have is M1's sub-cell profile: within a 3 to
  6 cm cell every fibre sees the same air.
- **Two-way.** The hair moves the air through the exchange: hair moving through still air entrains it, and the
  entrained air keeps moving after the hair stops, until it leaves the grid or the exchange gives it back.
- **Blending, tiers and sleep.** The field is the near tier's (`AirFieldWanted`). Each instance's `airFieldWeight` ramps
  toward 1 in the near tier and toward 0 outside it over `air_fade_seconds` (0.25 s); one that starts takes it at once. An
  instance keeps its field, at the field's grid size, while its weight is above 0. The simulate pass's gather blends exactly,
  `air = (1 - w)(v + T (U - v)) + w u'`, kept as the same row (velocity, transmittance), so the substeps' arithmetic did not
  change. Sleep: a guide does not count a step as quiet while any of its points sees air faster than `air_sleep_speed`
  (2 cm/s) relative to it. The air passes do nothing for an instance whose last step left the field quiet (no disturbance
  over that speed; `HairGridStateGPU::airQuiet`, set by the splat pass) when its hair is still (the grid's measure pass now
  takes the fastest hair velocity, `hairSpeedMax`) and no free air blows. Every pass decides alike from the same rows.
- **Update rate.** The field steps every `air_interval` grid frames over the seconds since it last stepped (1 by default;
  `air_hero_coverage` above 0 marks an instance covering at least that much of the view as a hero, which steps every frame
  at `air_hero_resolution`). In between it holds, and the guides read it where it was written.
- **Data.** `HairInstanceGPU` 224 to 240 bytes (`airFieldWeight`, `airFieldSeconds`, `airFieldFlags`); `HairSimFrameGPU` 192 to
  208 (`airVorticity`, `airPressureIterations`, `airOverRelaxation`, `airSleepSpeed`); `HairGridStateGPU` 32 to 64
  (`airOrigin`, `airQuiet`, `hairSpeedMax`, `airDisturbanceMax`); metrics 128 to 140 (`HAIR_SIM_METRIC_COUNT` 141);
  `Hair.SimGrid` 20 to 56 MB; `Hair.AirWork` 12.6 MB.

### CPU tests (`HairDragTests.cpp`, `HAIR_DRAG_ONLY=1`)

`HairAirExchangeShare` and `HairAirExchangeHairShare`, for mass ratios `m_h / m_f` 0.001 to 1,000 and `dt rate` 1e-4 to
1e4: the air loses what the hair gains (1e-5), with no overshoot. The relative velocity after the step is exactly
`1 / (1 + a (1 + r))` of what it was. With `a` at 1e4 the air goes to the mass-weighted mean, within 1e-3. Split into 1,000
steps, it decays as the coupled pair's exact solution, `exp(-a (1 + r))`, within 0.01. The far field's faces are checked as
well. The field's solver itself has no CPU twin; its divergence and energy are measured on the GPU (below).

### On the GPU: M1's table again (one run a configuration)

`hair_stress.cs`, capsules, the rod's defaults, settle limit 8 s, `HAIR_STRESS_MEDIUM {"preset": "air", "airflow": true}`
(shielding and the drag in the mass on, as in M1). The rate column is M0's run, and the shielded column is M1's; neither's
arithmetic changed. Cells: deviation peak mm / settle by the fastest point s / rest window's fastest point mm/s / strain max %
/ stretched guides at most / end states moved, floating, penetrating / style loss mm. No case lingered.

| groom | case | rate (M0) | physical air, shielded (M1) | **physical air, local air field (M2)** |
|---|---|---|---|---|
| wstraight | turn | 52.9 / 1.40 / 0.0 / 0.16 / 0 / 0,0,0 / 0.02 | 68.6 / 2.03 / 2.3 / 0.18 / 0 / 0,0,0 / 0.03 | 56.4 / **1.03** / 0.1 / 0.10 / 0 / 0,0,0 / 0.03 |
| wstraight | stop | 39.3 / 1.33 / 0.0 / 0.26 / 0 / 0,0,0 / 0.02 | 43.4 / 1.92 / 1.9 / 0.29 / 0 / 0,0,0 / 0.03 | 50.1 / **0.95** / 0.4 / 0.27 / 0 / 0,0,0 / 0.04 |
| wstraight | gust_short | 55.6 / 1.10 / 0.0 / 0.12 / 0 / 0,0,0 / 0.02 | 55.9 / 1.97 / 1.7 / 0.06 / 0 / 0,0,0 / 0.03 | 59.5 / **1.07** / 0.0 / 0.13 / 0 / 0,0,0 / 0.03 |
| wstraight | wind_steady | 43.2 / 1.23 / 0.0 / 0.12 / 0 / 0,0,0 / 0.02 | 41.1 / 1.95 / 1.6 / 0.03 / 0 / 0,0,0 / 0.03 | 45.2 / **1.03** / 0.0 / 0.15 / 0 / 0,0,0 / 0.04 |
| wstraight | wind_gust | 78.5 / 1.40 / 0.0 / 0.20 / 0 / 0,0,0 / 0.02 | 78.7 / 1.98 / 2.0 / 0.08 / 0 / 0,0,0 / 0.02 | 70.6 / **1.05** / 3.3 / 0.23 / 0 / 0,0,0 / 0.04 |
| wcurly | turn | 59.1 / 1.05 / 0.0 / 0.25 / 0 / 0,0,0 / 0.05 | 73.5 / 1.40 / 0.0 / 0.72 / 0 / 0,0,0 / 0.09 | 64.6 / **0.97** / 0.1 / 0.02 / 0 / 0,0,0 / 0.11 |
| wcurly | stop | 32.5 / 0.98 / 0.0 / 0.07 / 0 / 0,0,0 / 0.05 | 41.9 / 1.20 / 0.0 / 0.09 / 0 / 0,0,0 / 0.09 | 41.9 / **0.82** / 0.3 / 0.07 / 0 / 0,0,0 / 0.11 |
| wcurly | gust_short | 40.4 / 0.87 / 0.0 / 0.01 / 0 / 0,0,0 / 0.05 | 25.9 / 0.93 / 0.0 / 0.01 / 0 / 0,0,0 / 0.09 | 29.8 / 0.92 / 0.2 / 0.02 / 0 / 0,0,0 / 0.13 |
| wcurly | wind_steady | 31.6 / 0.88 / 0.0 / 0.01 / 0 / 0,0,0 / 0.05 | 18.6 / 0.92 / 0.0 / 0.01 / 0 / 0,0,0 / 0.09 | 26.1 / 1.02 / 0.2 / 0.01 / 0 / 0,0,0 / 0.14 |
| wcurly | wind_gust | 53.4 / 0.98 / 0.0 / 0.02 / 0 / 0,0,0 / 0.05 | 36.9 / 1.08 / 0.0 / **101.9** / 41 / 0,0,0 / 0.09 | 49.5 / 0.97 / 0.2 / **1.26** / 0 / 0,0,0 / 0.12 |

The writeup's benchmarks are these cases: the sudden head rotation in still air (`turn`), the moving character stopping
abruptly (`stop`), the short crosswind gust (`gust_short`), the airflow behind the head (the winds, and the wake below), and
entrainment after the motion stops (`stop`, `turn`, and the energy below).

The stress suite's default cases on its procedural grooms (rate: M1's regression run; shielded: M1's; field: this step's;
`results\table_m2suite.md`):

| groom | case | rate | shielded (M1) | **field (M2)** |
|---|---|---|---|---|
| straight | shake_mid / shake_hard | 46.1 / 1.58; 98.0 / 1.82 | 44.6 / 1.98; 96.1 / 1.73 (rest 4.6 mm/s) | 42.5 / **0.67**; 96.3 / **0.73** |
| straight | drop / turn | 22.3 / 1.60; 84.6 / 1.93 | 48.6 / 1.68; 75.6 / 2.02 | 34.2 / **0.50**; 79.6 / **0.73** |
| straight | wind_steady / wind_gust | 39.8 / 1.37; 69.4 / 1.67 (0.08%) | 64.8 / 1.92; 93.0 / 1.92 (1.39%) | 88.0 / 0.87; 115.0 / 0.80 (0.02%) |
| wavy | shake_mid / shake_hard | 37.2 / 1.40; 82.6 / 1.62 | 40.5 / 1.83; 97.0 / 1.70 | 44.8 / **0.65**; 94.7 / **0.70** |
| wavy | drop / turn | 52.3 / 1.50; 75.3 / 1.77 | 54.4 / 1.57; 55.3 / 1.85 | 40.9 / **0.52** (1 guide floating); 79.2 / **0.68** (rest 4.6 mm/s) |
| wavy | wind_steady / wind_gust | 38.9 / 1.35; 68.8 / 1.53 (0.07%) | 63.5 / 1.75; 92.6 / 1.75 (0.80%) | 85.8 / 0.97; 113.0 / 0.88 (0.06%, rest 5.3 mm/s, 1 guide floating) |
| curly | shake_mid / shake_hard | 33.3 / 0.63; 80.0 / 0.77 | 23.8 / 0.67; 74.1 / 0.73 | 36.5 / **0.45**; 85.8 / **0.50** |
| curly | drop / turn | 24.5 / 0.57; 40.4 / 0.72 | 24.6 / 0.58; 74.2 / 0.73 | 26.0 / 0.67; 62.8 / **0.53** |
| curly | wind_steady / wind_gust | 27.7 / 0.57; 55.4 / 0.60 (**0.32%**) | 50.2 / 0.70; 92.1 / 0.95 (**59.8%**, 821 guides) | 70.3 / 1.07; 96.6 / 1.18 (**4.30%**, 1 guide) |

(deviation peak mm / settle s; strain in brackets where it is over 0.05%; the rest windows are under 2 mm/s unless given.)

- **Settling: the entrained air damps the bulk.** Every head motion settles sooner with the field than with M1's shielded air
  and than with the rate: `wstraight` 0.95 to 1.07 s against M1's 1.92 to 2.03 and the rate's 1.10 to 1.40; the suite's
  shakes, drops and turns 0.45 to 0.73 s against 1.58 to 2.02 (straight, wavy) and 0.63 to 0.77 (curly). The rest windows
  are quiet again (M1's 1.6 to 4.8 mm/s on the radial grooms is gone, except the wavy turn and gust at 4.6 and 5.3 mm/s). The
  reason is the open question M1 left: shielded air damped a swinging groom only as a bluff body, because the air inside it
  was taken to move with the hair and nothing outside it moved. With a field, the hair sets the air about it moving, the
  air carries that momentum out of the groom (and the exchange then drags against hair that moves differently from it), and
  the air the hair entrained pushes it on after the head stops, then passes it and leaves. In still-air motion the air takes
  4 to 6 times M1's momentum from the hair (`air_lost` in the turn 0.049 to 0.081 N against 0.009 to 0.019 N). **So yes:
  entrained air gives the collective damping that shielded air lacked.**
- **Strain in the gusts:** the exposed curls no longer fail: `wcurly` in the 12 m/s plus or minus 60% gust 1.26% (M1 101.9%),
  the suite's curly 4.30% on one guide (M1 59.8% on 821). Without the sub-cell march the windward fibres no longer take the
  whole momentum flux of the gust on a few millimetres; the air slows over the first cell and goes round the groom.
- **Motion in wind:** larger than M1's and the rate's on the procedural grooms (straight in the steady wind 88 mm against 65
  and 40), and about the rate's on the Yuksel grooms (`wstraight` 45 against 43, `wcurly` 26 against 32). The flow round
  the groom accelerates air over the outer layer, which M1's one-dimensional march could not have.
- **Against the rate on the suite** it is not "no worse": the curly gust's 4.30% against 0.32%, two cases with one guide
  floating at the end (wavy drop and gust), and the wavy turn and gust rest windows.

### The field's own measures

From the air passes' metrics (`air_field` in each case's results; means over the stepped frames unless given):

| case | divergence after the projection, rms / largest (mm/s, as `|div| voxel`) | before / after the exchange, rms (mm/s) | energy peak / at the motion's end / rest (J) | to a tenth after the motion (s) | wake: speed along the free air over its speed |
|---|---|---|---|---|---|
| wstraight wind_steady | 0.24 / 59 | 46 / 26 | 1.87 / 1.38 / 0.002 | 0.67 | 0.04 |
| wstraight wind_gust | 2.65 / 141 | 79 / 41 | 8.80 / 4.76 / 0.024 | 0.43 | 0.12 |
| wstraight turn | 0.14 / 16 | 2.8 / 1.5 | 0.045 / 0.045 / 0.009 | over 8 | - |
| wstraight stop | 0.16 / 20 | 4.2 / 2.2 | 0.104 / 0.069 / 0.003 | 0.80 | - |
| wcurly wind_steady | 0.07 / 29 | 33 / 17 | 2.14 / 1.58 / 0.006 | 0.50 | 0.02 |
| wcurly wind_gust | 0.98 / 71 | 60 / 31 | 9.42 / 5.40 / 0.009 | 0.35 | 0.07 |
| wcurly turn | 0.13 / 24 | 2.2 / 1.3 | 0.050 / 0.050 / 0.004 | 1.95 | - |
| wcurly stop | 0.06 / 7 | 2.9 / 1.2 | 0.089 / 0.070 / 0.004 | 1.00 | - |

- **Divergence:** twenty red-black sweeps with over-relaxation 1.7, warm-started, take the divergence the advection and the
  forces leave (2 to 80 mm/s rms, as a speed) to 0.06 to 2.7 mm/s rms. The largest left in a cell is 7 to 141 mm/s, in the
  first frames of a gust next to the head. The exchange, last, leaves 1 to 41 mm/s, which the next step removes. Iterations
  did not need multigrid at 32 cells (but see the cost at 64).
- **Energy over time** (`_frames.csv` `air_energy`): in still air, a head turn puts 0.05 J into the air about the groom. It
  stays there through the turn and decays over 1 to 2 s after (`wcurly` to a tenth in 1.95 s, `wstraight` not to a tenth in
  8 s: it keeps a slow 0.01 J eddy that the far field takes away slowly). That is the entrained air. After the stop, it
  falls to a tenth in 0.8 to 1.0 s. After a wind, the disturbance (the wake and the flow round the head) leaves with the
  free air in 0.35 to 0.67 s.
- **The wake:** one to three head radii downwind of the head and within a head radius of its axis, the air moves at 2 to 4%
  of the free air in steady wind (12% and 7% in the gusts): the head and the groom behind it shelter a dead-air column that
  reaches the grid's downwind side (`viz\..._wind_steady_motion_slices.png`). The numerical diffusion of semi-Lagrangian
  advection at 6 cm cells leaves no shedding to see: the column is steady.
- **Momentum balance** (as M1's `air_lost` / `air_taken`, along the free air relative to the hair): what the hair took over
  what the field's exchange took from the air is 0.73 / 0.79 (`wstraight` steady and gust), 0.66 / 0.78 (`wcurly`), and
  1.3 / 1.4 in still-air turns, against M1's 0.64 to 1.11. The two differ because the hair's own drag works per point, with
  the exact exponential, at each point's velocity through the substeps, while the exchange uses the cells' mean hair
  velocity once a frame; exchanging before the projection had been worse (1.46 in the steady wind).
- **Vorticity confinement** (epsilon 0.3) changes nothing measurable here: `wcurly` in the steady wind with it off moves
  26.4 against 26.1 mm, with the wake at 0.017 against 0.020 of the free air. It is kept for finer grids, where eddies can
  form.

### Resolution and update rate (`wcurly`, turn / stop / steady wind)

| | deviation mm | settle s | the hair's take over the air's loss | `Hair::Grid` rest / shaking / gust, ms |
|---|---|---|---|---|
| 32 cells, every frame | 64.6 / 41.9 / 26.1 | 0.97 / 0.82 / 1.02 | 1.37 / 0.95 / 0.66 | 0.307 / 0.474 / 0.895 |
| 64 cells, every frame | 58.7 / 39.3 / 25.5 | 1.32 / 1.13 / 1.07 | 1.25 / 0.92 / 0.62 | 3.024 / 1.530 / 2.943 |
| 32 cells, every other frame | 61.8 / 40.5 / 25.6 | 0.88 / 0.80 / 1.03 | 4.2 / 3.9 / 1.96 | 0.602 / 0.293 / 0.619 |

- **64 cells** (2.9 cm against 5.8 cm) damp less: the settles are 0.05 to 0.35 s longer, between the rate's and M1's (turn
  1.32 s against the rate's 1.05 and M1's 1.40). Finer cells hold less hair each, so the air in a cell moves less with the hair. It costs
  3 to 6 times as much. Not worth it on these grooms.
- **Every other frame** keeps the motion within 4% and the settles, at about half the cost while moving. But the hair then
  takes 2 to 4 times what the air gives up: the field is stepped with twice the seconds while the hair reads it every
  frame. This is fine for near (not hero) characters, as the plan suggested, with the balance as its price.

### Tiers, fading and sleep (`hair_tiers.cs` with `HAIR_TIERS_MEDIUM {"preset": "air", "airflow": true}`)

New field `HAIR_TIERS_MEDIUM` (a `hair.medium` object). With tiers and sleep on, against both off (`tiers_m2on.csv`,
`tiers_m2off.csv`, `s9_tiers.py`):

- **Sleep:** settled near the camera, the field quiet and all 445 simulated guides asleep, the largest vertex move 0.0019 mm
  a frame, as in S9. The air passes then do nothing.
- **Waking:** the first moves when the head starts to sway are 5.9 and 3.6 mm (S9 without the field: 6.1 and 4.0): no pop.
- **Tier changes, swaying** (the field fades out when the groom goes near to mid and in when it comes back): the largest move
  in the three frames of each change against the most in the frames either side is 7.9 against 12.7 mm (near to mid), 5.3
  against 19.6, 5.1 against 8.5, and 10.3 against 10.7 mm (mid to near). No change shows. Still, the dolly's changes move
  0.002 to 0.016 mm (the fade wakes a few guides).

### Cost (solo profile, `stress_cost.py` and `s9_crowd.py`, every guide simulated, 1/60 s)

`Hair::Grid` (which now records the air passes), ms, M1's shielded air against the field (`results\cost_m2_table.txt`; one
session):

| groom | rest | shaking | in the gust |
|---|---|---|---|
| wstraight, M1 / field | 0.115 / 0.824 | 0.107 / 0.445 | 0.519 / 0.799 |
| wcurly, M1 / field | 0.186 / 0.307 | 0.168 / 0.474 | 0.584 / 0.895 |
| wcurly, field at 64 cells | 3.024 | 1.530 | 2.943 |
| wcurly, field every other frame | 0.602 | 0.293 | 0.619 |

- At 32 cells a character's field costs 0.12 to 0.70 ms more than M1's march (0.3 to 0.9 ms for `Hair::Grid` in all). The
  field is 47 dispatches over 32,768 cells (the pressure solve's 40 sweeps are most of them). `Hair::Simulate` is unchanged
  or cheaper (`wcurly` shaking 3.60 to 3.01 ms: the damped guides take fewer adaptive substeps). The rest figures are not
  asleep (the cost harness forces every guide to simulate at its level) and vary from session to session (`wstraight` at
  rest above its shaking figure); take the moving ones.
- At 64 cells it is 3 ms: there the sweeps do dominate, and multigrid would be the next step if close-ups were wanted.
- **The crowd** (`s9_crowd.py`, 100 grooms, 26 simulated: 2 near, 1 mid, 23 far; swaying, still air): `Hair::Grid` 0.329 to
  0.984 ms for the two near fields, hair passes 3.99 to 4.65 ms. `Hair::Simulate` 0.866 to 0.873.
- Memory: `Hair.SimGrid` 20 to 56 MB (14 channels), `Hair.AirWork` 12.6 MB; pooled 722 MB (`s9_crowd`).

### Controls

| `hair.medium` field | Default | Meaning |
|---|---|---|
| `airflow` | false | With the physical drag: a local air field for the near tier's instances. |
| `air_resolution` | 32 | Cells a side at most of a field's grid (4 to 64). |
| `air_margin` | 0.25 | How much larger a field's grid is than the groom's own (a share). |
| `air_interval` | 1 | A near instance's field steps every this many grid frames (1 to 8). |
| `air_hero_coverage`, `air_hero_resolution` | 0 (off), 64 | An instance covering at least this much of the view steps every frame at that resolution. |
| `air_vorticity` | 0.3 | Vorticity confinement's epsilon (of the voxel). |
| `air_pressure_iterations`, `air_over_relaxation` | 20, 1.7 | Red-black Gauss-Seidel iterations (two sweeps each) and their over-relaxation. |
| `air_sleep_speed` | 0.02 | m/s: air slower than this counts as still (the field's sleep; a guide's sleep). |
| `air_fade_seconds` | 0.25 | The guides' fade into and out of the field at a tier change. |

`hair.sim` metrics per instance: `air_field_weight`, `air_field_steps`, `air_field_cells`, `air_field_solid`,
`air_divergence_rms`, `air_divergence_max`, `air_divergence_before_rms`, `air_divergence_final_rms`, `air_energy`,
`air_speed_max`, `air_wake_cells`, `air_wake_speed`, `air_field_points`, `air_relative_max`; `hair.sim`'s
`air_field_instances`. `hair_stress.cs` reports them per case (`air_field`) and in the frames file. `hair.dump` takes
`sim_grid` and `grid_state`.

### Visualising the field

`hair_stress.cs` with `HAIR_STRESS_AIR_DUMP=1` dumps the grid's cells, the grid states and the instance rows at three
quarters of each case's motion and a quarter of a second after it. `hairM2\air_slice.py <stem> --scale 2` draws two slices
through the grid's centre (from above and from the front). The colour is the disturbance of the free air, the arrows are
its in-plane velocity, grey cells hold hair, and the far-field layer is black. The drawings of this step's runs are in
`hairM2\viz\`: the wake column behind the head in the winds, the air turning with the head, and the air still moving on
ahead of the groom a quarter of a second after the stop.

### Proposed default

**The rate stays the default, and the field is `hair.medium {preset: "air", airflow: true}`.** Physical air with the field is
the best-damped configuration measured so far: it settles faster than the rate on every head motion, with quiet rest
windows. It fixes M1's curly gust (102% to 1.3%; the suite's curly 60% to 4.3%), and it costs 0.1 to 0.7 ms a near
character (0.65 ms on the crowd's two). It is still not "no worse than the rate on the suite": the curly gust stretches one
guide 4.3% (the rate 0.32%), two cases end with a guide floating (wavy drop and gust), and the wavy turn and gust rest
windows keep 4.6 to 5.3 mm/s. It also changes the look in wind (straight and wavy hair blow 30 to 60% further than with the
rate). Physical air plus the field is the candidate default once the curly gust strain and the floating guides are
understood; the user should judge the motion in wind.

### Scenarios and checks

- `HairCoreTests` (ctest `HairCore`): passes (116.8 s), with the exchange tests.
- `hair_stress.cs` runs above: every check passes (`q_g1.out`). New per-case `air_field` block, frames-file columns, and
  `HAIR_STRESS_AIR_DUMP`.
- `hair_tiers.cs` with the field: passes (above); new `HAIR_TIERS_MEDIUM`.
- M1's arithmetic is unchanged by the stable allocation and the 14 channels: `wstraight` `wind_steady` with shielding
  reproduces M1's numbers (41.1 mm, 0.03%).
- The regression on the final build (`regress_m2.out`, two slots; the stable grid allocation, the 14 channels and the metrics are new for every run): `hair_single` 23, `hair_lod_sweep` off and simulated 462 each, `hair_sim` 67, `hair_tiers` 3, `hair_sim_lod` 101, `hair_crowd` 498 and 495 (not simulated), `hair_stress` 41: all pass, no error lines. The default arithmetic did not change (airflow is off).
- Not done: the debug-layer drive; the mesh bust with the field (the field's bodies use the same `HairMeshFieldDistance`
  as M1's march); water with the field.

### What is still open, for M3

- **Anisotropy.** The exchange uses a fibre's drag across, isotropic. M3's orientation tensor (channels 5 to 10, reserved)
  goes into `HairAirExchangeCS` as `D = k_perp (I - Q) + k_par Q` per face, with the same implicit form along its principal
  directions. The face's hair is already the two cells' aggregate, so Q splats beside the mass.
- **Sub-cell shielding.** Within a 3 to 6 cm cell every fibre sees the same air. M1's momentum-conserving cell speed is not
  used with the field. Combining them would count the shielding twice unless the march ran on the field's own relative
  velocity and only redistributed within a cell.
- **Momentum balance per point.** The hair takes 0.66 to 1.4 times what the exchange removes (2 to 4 times at every other
  frame). Splatting each point's actual drag impulse back into the cells (the air losing exactly what the points took, as a
  correction in the next step) would close it.
- **The remaining failures against the rate:** the curly gust's 4.3% guide and the floating end states.
- **Multigrid** for 64-cell close-ups (3 ms), and a CPU skip of a sleeping field's dispatches (47 dispatches that each do
  nothing still cost their launch).
- The far tier's scalar (`airFarTransmittance`) now also takes the field instances' share of the free relative flow; it was
  not checked separately.
- A skinned mesh field's own deformation is not in the bodies' velocity (only its entity's rigid motion).

## Anisotropic porous coupling (M3)

Built and measured 2026-11-30 (stage 4, step M3 of the medium-aware simulation; the user's writeup's sections 1.4, 1.5, 3.2,
3.3 and 4.2). With the physical drag and the local air field (`hair.medium {preset: "air", airflow: true}`), the hair in a cell
is now a porous medium of oriented fibres. The grid holds its orientation tensor. The field's exchange takes the resistance
tensor `D = k_perp (I - Q) + k_par Q`, with coefficients from the fibre volume fraction, the viscosity and the relative speed.
The guides that read the field take the same law per fibre, so the air loses what the hair takes. Two defects of M2 were
found and fixed on the way: the exchange's rates were taken at the wrong speed, and a flow through the grid never stopped.
**The default drag is still the rate** (below). Raw results and the tools are in the M3 scratch folder (`hairM3`, durable
copy `hair_tools\hairM3`): `q_g1_jobs.txt` to `q_g6_jobs.txt` (the runs), `m0_table.py` and `m3_balance.py` (the tables),
`air_locate.py` (where a field's disturbance is), `results\` (tables, cost and the final runs' results), `cost_m3.sh`.

### What changed and why this form

- **The orientation tensor** (`HairGridSplatCS` in `hairGrid.hlsl`, channels `HAIR_GRID_ORIENTATION` 5 to 10). An instance
  with a field and the porous coupling splats `sum V t t^T` beside its mass, in the same fibre volume units and with the same
  trilinear weights (six more atomics a corner; other instances do not). `t` is a guide point's direction from the point
  before it (point 0's toward point 1), as the simulate pass takes it. **A guide is not its fibres**, though. Resampled guides
  are smoothed centre lines (S5): a curl's guide follows the curl's axis, while its fibres wind round it. Each guide row
  therefore carries its fibres' alignment `a`, the mean `cos^2` between the drawn strands bound to it and their interpolated
  guide direction at the same curve parameter (`GuideFibreAlignments` in `GroomBuilder.h`, weighted like
  `GuideFibreLengths`). It splats `a t t^T + (1 - a) / 2 (I - t t^T)` (`HairAirFibreTensor`): fibres spread evenly round
  `t`. On the GPU the value rides in `Hair.GuideRodRest`'s `mass`, which no shader read (the mass factor is already in
  `Hair.GuideRestPoints`' w). It is uploaded at load and needs no schema change. Comparing against each strand's own guide
  tangent instead of the interpolated one counted the spread between guides twice.
- **The correlation.** Stylianopoulos et al. (2008, *Permeability calculations in three-dimensional isotropic and oriented
  fiber networks*, Phys. Fluids 20, 123601; checked against its text) compute the network's drag tensor as
  `D = (1/V) sum R^T C R`, the sum over fibres of each fibre's principal drag coefficients turned to its direction. With the
  periodic square array's coefficients per length (Drummond and Tahir 1984; Sangani and Acrivos 1982):
  - along a fibre, `F / (mu U) = 4 pi / (-ln phi - 1.476 + 2 phi - 0.5 phi^2)`;
  - across it, `8 pi / (-ln phi - 1.476 + 2 phi - 1.774 phi^2 + 4.078 phi^3)`.

  This predicts their directly computed permeability of isotropic and oriented networks from 0.3 to 15%. An isolated fibre's
  drag, M0's, overpredicts permeability 2 to 8 times. A fibre of direction `t` has the tensor
  `C_perp (I - t t^T) + C_par t t^T`, so the volume sum is **exactly the writeup's `k_perp (I - Q) + k_par Q`**. These are
  Stokes-flow (Darcy) values. The fibre's linear drag is the larger of them and M0's linear part at the Reynolds number
  (`HairDragRateAcrossIn`, `HairDragRateAlongIn` in `HairDragShared.h`). Neighbours screen a fibre's disturbance within
  their spacing, an isolated fibre's at the Oseen length, and the shorter one sets the log term. White's form drag
  (Forchheimer's quadratic term) is added across as in M0, and nothing along. At `phi -> 0` this is M0's law exactly
  (checked). The ratio along over across is 1/2 in the dilute limit, M0's slender-body ratio. At 0.3 m/s the default fibre's
  rates across are 18.6 /s isolated, 20.1 at 0.5%, 30.0 at 2% and 70.4 at 10%. `phi` comes from the grid's fibre volume (a
  unit is `1 / gridMassScale` metres of fibre of diameter `(rho_f d / mu) nu`), clamped to 0.3, where the expansions stop
  holding.
- **The tensor solve on the MAC grid** (`HairAirExchangeCS`, `HairAirExchangeTensor` in `HairAirShared.h`). The tensor lives at
  cell centres and the velocity on faces, so each face does the work. A face's hair is its two cells' aggregate, as in M2:
  their summed mass and momentum, and now their summed `V t t^T` over their summed `V` (`HairAirOrientation`: over the
  trace, so `tr Q = 1` whatever the rounding) and their mean `phi`. The face's air is the full relative velocity `w`
  interpolated there (its own component and the other two). With `A = dt D` per unit hair mass and `r = m_h / m_f`, the
  implicit step `J = m_h A (w - J (1/m_f + 1/m_h))` solves to `J / m_f = S w`, where
  `S = r A (I + (1 + r) A)^-1` and the hair's share is `H = S / r`. The face keeps the row of `S` for its own component.
  `A` and the inverse are functions of one tensor and commute, so `S` is symmetric (a 3x3 adjugate inverse, no
  eigendecomposition). Along each of `Q`'s principal directions it is M2's scalar exchange with that direction's rate.
  Every face reads the air and hair from before the exchange, so the faces together take the same implicit step a 3x3 solve
  at the cell centres would. The step stays momentum-conserving (`m_f S w = m_h H w`, to 1e-5 on the CPU) and stable for any
  rate.
- **Rates at the relative velocity the hair will see** (`HAIR_AIR_EXCHANGE_PASSES`, 3). M2 took the rate at the relative speed
  before the exchange. Inside a dense cell the air slows 2 to 5 times in one step, and form drag goes with the speed. The
  exchange therefore took a rate up to 5 times the one the hair's own drag then used toward the slowed air: in the wind cases
  the hair took 0.55 to 0.69 of what the air lost. Now the rates are taken at the air after the step against the hair as it
  was, which is what the guides read. This is backward Euler in the drag law too, found by three fixed-point passes (within
  3% of converged on the CPU, `tools\fixpoint.py`). The balance in wind rises to 0.73 to 1.28 (below).
- **The guides' drag** (`HairDragRelaxedStepIn` in `hairDrag.hlsli`). A guide point that reads the field takes the fibre array's
  drag at the fraction about it. `phi` is gathered once a frame, trilinear, times the field's fade weight, so it fades in and
  out with the field. It is kept in a ninth scratch row, `HAIR_ROD_SCRATCH_POROUS`, with the direction of the free relative
  flow for the measure. The along and across split is the point's own tangent, as in M0. The cell's `D` is the volume mean
  of these per-fibre tensors (`HairAirDragTensor`; checked on the CPU), so the hair side is the same tensor. The drag in the
  solve's mass takes the new rate.
- **A sponge on inflow** (`HairAirSpongeFactor`, `hair.medium air_sponge` 20 /s). This is M2's floating guides and rest
  speeds (traced below). With `phi = 0` on every side, a flow through the grid, in at one side and out at another, is
  divergence-free and needs no pressure. No pressure can stop it, since both of its ends are at 0, and semi-Lagrangian
  advection carries it along itself without loss. It never stops. In the three solved layers next to the far field,
  wherever the whole air flows into the grid, the disturbance now decays at `air_sponge ((4 - layer) / 3)^2`: air arriving
  from far away is the free air. Air flowing out, a wake leaving, is left alone. A sponge on every boundary face also killed
  the through-flow, but it imposed the free air where the wake leaves and raised the wake's speed from M2's 0.04 / 0.12 to
  0.07 / 0.16 of the free air (`wstraight` steady and gust). The inflow sponge gives 0.042 / 0.130.
- **Measured, not built:** an eddy viscosity (Smagorinsky, `C` 0.17, with `|omega|` for the strain rate) did not stop the
  through-flow (0.023 against 0.03 J left; the column's shear of about 7 /s gives `nu_t` 2e-4, a 46 s decay). It was
  removed. Vorticity confinement off changed nothing either (0.032 J).
- **Data.** `HairSimFrameGPU` keeps 208 bytes (`airPad2` became `airSponge`); `HAIR_SIM_AIR_POROUS` (airFlags bit 1);
  `Hair.SimScratch` 8 to 9 float4 a row (`HAIR_ROD_SCRATCH_STRIDE`, `kSimScratchStride`; the pool 32 to 36 MB); metric
  `HAIR_SIM_METRIC_AIR_TAKEN_STEPS` (141, `HAIR_SIM_METRIC_COUNT` 142). `hair.medium {air_porous, air_sponge}`; with both
  off (`air_porous: false, air_sponge: 0`) M2's field is reproduced to the digit (`wstraight` `wind_steady` 45.2 mm,
  settle 1.03 s, strain 0.15%, as M2's run).

### LOD invariance of Q (CPU, `HairGridTests.cpp` `TestOrientationInvariance`)

An 8,000-strand groom of each style built with 4,096 and 1,024 guides, `Q`'s sums splatted from the guides and, as the
reference, from the drawn strands themselves (each segment at its middle). Cells: the sum over cells of the Frobenius
difference of the `V t t^T` sums over the total volume. `tr(Q^2)` volume-weighted: 1 aligned, 1/3 isotropic.

| groom, cells | `tr(Q^2)`: strands / guides / guides with alignment | against the strands: guides / with alignment | 4,096 against 1,024 guides (with alignment) |
|---|---|---|---|
| straight, 6 cm | 0.82 / 0.80 / 0.77 | 11.4% / 10.6% | 1.6% |
| wavy, 6 cm | 0.59 / 0.72 / 0.49 | 16.0% / 14.6% | 2.4% |
| curly, 6 cm | 0.39 / 0.60 / 0.36 | 28.5% / 11.3% | 2.7% |
| straight / wavy / curly, 2 cm | 0.94 / 0.66 / 0.44 strands; with alignment 0.86 / 0.54 / 0.39 | 22.0 / 24.4 / 33.1% guides; 21.4 / 21.5 / 15.4% with | 8.9 / 9.5 / 6.5% |

`Q` is LOD-invariant as the mass is: within 3% between guide counts at the field's cells, because it is weighted by the same
fibre volume. **Against the fibres, the guides alone make curls look aligned** (0.60 against 0.39). With the alignment, curly
hair's `Q` is within 11% of its strands', about as close as the mass itself is (S5: 19 to 22% at 2 cm). Wavy hair is
over-corrected (0.49 against 0.59): its fibres spread in a plane, not evenly round the guide. The test checks that the
alignment always brings the guides closer to the strands, and at 6 cm within 5% between guide counts and within 16% of the
strands. On the GPU every guide splats, simulated or evaluated, so the simulation level does not change `Q` either.

### CPU tests (`HairDragTests.cpp`, `HAIR_DRAG_ONLY=1`, `HAIR_DRAG_VERBOSE=1` prints the numbers)

- Array factors against the expansions in doubles (1e-4). Along over across: 0.500 at 0.1%, 0.492 at 30%.
- With `phi` 0, the rates are M0's bit for bit. With fibres about, they are never below M0's.
- The tensor exchange, for alignments 1, 0.7 and 1/3, rates 1e-3 to 30, mass ratios 0.01 to 100:
  - along the fibres and across them, it is the scalar exchange with that direction's rate (1e-4);
  - the air's loss is `r` times the hair's gain, component by component, for any relative velocity (1e-5);
  - the relative velocity left satisfies backward Euler.
- The cell's tensor is the volume mean of its fibres' (1e-5).
- **Streaming straight hair** (all fibres along the flow; the cell's hair over its air `phi rho_h / rho_f`; one 1/60 s step).
  The air keeps 1.2 to 1.9 times as much of its relative velocity flowing along the fibres as across them:

| `phi` | 1 m/s along / across / M2 | 6 m/s | 12 m/s |
|---|---|---|---|
| 0.1% | 0.85 / 0.75 / 0.73 | 0.79 / 0.64 / 0.61 | 0.76 / 0.60 / 0.57 |
| 0.5% | 0.56 / 0.42 / 0.35 | 0.46 / 0.30 / 0.24 | 0.42 / 0.27 / 0.21 |
| 2% | 0.20 / 0.13 / 0.12 | 0.20 / 0.12 / 0.07 | 0.18 / 0.11 / 0.06 |

### On the GPU: M2's table again (one run a configuration)

`hair_stress.cs`, capsules, the rod's defaults, settle limit 8 s, `HAIR_STRESS_MEDIUM {"preset": "air", "airflow": true}`
(M3's defaults: porous coupling and sponge on). The rate, M1 and M2 columns are their steps' runs; their arithmetic did not
change. Cells: deviation peak mm / settle by the fastest point s / rest window's fastest point mm/s / strain max % /
stretched guides at most / end states moved, floating, penetrating / style loss mm. No case lingered.

| groom | case | rate (M0) | shielded (M1) | field (M2) | **porous (M3)** |
|---|---|---|---|---|---|
| wstraight | wind_steady | 43.2 / 1.23 / 0.0 / 0.12 / 0 / 0,0,0 / 0.02 | 41.1 / 1.95 / 1.6 / 0.03 / 0 / 0,0,0 / 0.03 | 45.2 / 1.03 / 0.0 / 0.15 / 0 / 0,0,0 / 0.04 | 55.2 / 1.07 / 0.0 / 0.15 / 0 / 0,0,0 / 0.11 |
| wstraight | wind_gust | 78.5 / 1.40 / 0.0 / 0.20 / 0 / 0,0,0 / 0.02 | 78.7 / 1.98 / 2.0 / 0.08 / 0 / 0,0,0 / 0.02 | 70.6 / 1.05 / 3.3 / 0.23 / 0 / 0,0,0 / 0.04 | 84.9 / 1.07 / 1.1 / 0.23 / 0 / 0,0,0 / 0.11 |
| wstraight | turn | 52.9 / 1.40 / 0.0 / 0.16 / 0 / 0,0,0 / 0.02 | 68.6 / 2.03 / 2.3 / 0.18 / 0 / 0,0,0 / 0.03 | 56.4 / 1.03 / 0.1 / 0.10 / 0 / 0,0,0 / 0.03 | 57.1 / 1.07 / 0.0 / 0.10 / 0 / 0,0,0 / 0.09 |
| wstraight | stop | 39.3 / 1.33 / 0.0 / 0.26 / 0 / 0,0,0 / 0.02 | 43.4 / 1.92 / 1.9 / 0.29 / 0 / 0,0,0 / 0.03 | 50.1 / 0.95 / 0.4 / 0.27 / 0 / 0,0,0 / 0.04 | 50.8 / 0.98 / 0.6 / 0.25 / 0 / 0,0,0 / 0.10 |
| wstraight | gust_short | 55.6 / 1.10 / 0.0 / 0.12 / 0 / 0,0,0 / 0.02 | 55.9 / 1.97 / 1.7 / 0.06 / 0 / 0,0,0 / 0.03 | 59.5 / 1.07 / 0.0 / 0.13 / 0 / 0,0,0 / 0.03 | 71.8 / 1.08 / 0.0 / 0.14 / 0 / 0,0,0 / 0.11 |
| wcurly | wind_steady | 31.6 / 0.88 / 0.0 / 0.01 / 0 / 0,0,0 / 0.05 | 18.6 / 0.92 / 0.0 / 0.01 / 0 / 0,0,0 / 0.09 | 26.1 / 1.02 / 0.2 / 0.01 / 0 / 0,0,0 / 0.14 | 34.3 / 1.00 / 0.4 / 0.02 / 0 / 0,0,0 / 0.37 |
| wcurly | wind_gust | 53.4 / 0.98 / 0.0 / 0.02 / 0 / 0,0,0 / 0.05 | 36.9 / 1.08 / 0.0 / **101.9** / 41 / 0,0,0 / 0.09 | 49.5 / 0.97 / 0.2 / 1.26 / 0 / 0,0,0 / 0.12 | 57.9 / 0.95 / 0.4 / **21.9** / 6 / 0,0,0 / 0.34 |
| wcurly | turn | 59.1 / 1.05 / 0.0 / 0.25 / 0 / 0,0,0 / 0.05 | 73.5 / 1.40 / 0.0 / 0.72 / 0 / 0,0,0 / 0.09 | 64.6 / 0.97 / 0.1 / 0.02 / 0 / 0,0,0 / 0.11 | 65.7 / 0.87 / 0.1 / 0.02 / 0 / 0,0,0 / 0.34 |
| wcurly | stop | 32.5 / 0.98 / 0.0 / 0.07 / 0 / 0,0,0 / 0.05 | 41.9 / 1.20 / 0.0 / 0.09 / 0 / 0,0,0 / 0.09 | 41.9 / 0.82 / 0.3 / 0.07 / 0 / 0,0,0 / 0.11 | 41.4 / 0.83 / 0.6 / 0.17 / 0 / 0,0,0 / 0.32 |
| wcurly | gust_short | 40.4 / 0.87 / 0.0 / 0.01 / 0 / 0,0,0 / 0.05 | 25.9 / 0.93 / 0.0 / 0.01 / 0 / 0,0,0 / 0.09 | 29.8 / 0.92 / 0.2 / 0.02 / 0 / 0,0,0 / 0.13 | 40.4 / 0.87 / 0.5 / 0.04 / 0 / 0,0,0 / 0.37 |

The stress suite's default cases (rate: M1's regression run; `results\table_m3suite.md` has every cell):

| groom | case | rate | shielded (M1) | field (M2) | **porous (M3)** |
|---|---|---|---|---|---|
| straight | shake_mid / shake_hard | 46.1 / 1.58; 98.0 / 1.82 | 44.6 / 1.98; 96.1 / 1.73 (rest 4.6 mm/s) | 42.5 / 0.67; 96.3 / 0.73 | 40.7 / 0.65; 91.4 / 0.70 |
| straight | drop / turn | 22.3 / 1.60; 84.6 / 1.93 | 48.6 / 1.68; 75.6 / 2.02 | 34.2 / 0.50; 79.6 / 0.73 | 51.6 / 0.48; 72.9 / 0.72 |
| straight | wind_steady / wind_gust | 39.8 / 1.37; 69.4 / 1.67 (0.08%) | 64.8 / 1.92; 93.0 / 1.92 (1.39%) | 88.0 / 0.87; 115.0 / 0.80 | 93.8 / 0.87; 117.1 / 0.88 (rest 3.3 mm/s) |
| wavy | shake_mid / shake_hard | 37.2 / 1.40; 82.6 / 1.62 | 40.5 / 1.83; 97.0 / 1.70 | 44.8 / 0.65; 94.7 / 0.70 | 43.4 / 0.53; 94.4 / 0.57 |
| wavy | drop / turn | 52.3 / 1.50; 75.3 / 1.77 | 54.4 / 1.57; 55.3 / 1.85 | 40.9 / 0.52 (1 floating); 79.2 / 0.68 (rest 4.6) | 60.1 / 0.52; 78.8 / 0.72 |
| wavy | wind_steady / wind_gust | 38.9 / 1.35; 68.8 / 1.53 (0.07%) | 63.5 / 1.75; 92.6 / 1.75 (0.80%) | 85.8 / 0.97; 113.0 / 0.88 (rest 5.3, 1 floating) | 94.1 / 0.87; 117.6 / 0.95 (0.12%, rest 2.5) |
| curly | shake_mid / shake_hard | 33.3 / 0.63; 80.0 / 0.77 | 23.8 / 0.67; 74.1 / 0.73 | 36.5 / 0.45; 85.8 / 0.50 | 40.3 / 0.35; 89.0 / 0.48 |
| curly | drop / turn | 24.5 / 0.57; 40.4 / 0.72 | 24.6 / 0.58; 74.2 / 0.73 | 26.0 / 0.67; 62.8 / 0.53 | 39.1 / 0.62; 83.4 / 0.55 |
| curly | wind_steady / wind_gust | 27.7 / 0.57; 55.4 / 0.60 (**0.32%**) | 50.2 / 0.70; 92.1 / 0.95 (**59.8%**, 821 guides) | 70.3 / 1.07; 96.6 / 1.18 (**4.30%**, 1 guide) | 82.1 / 1.00; 107.6 / 1.20 (**4.84%**, 2 guides) |

(deviation peak mm / settle s; strain in brackets where it is over 0.05%; the rest windows are under 1 mm/s unless given.)

- **M2's floating end states and rest windows are gone**: no case of either table ends with a guide floating or penetrating.
  The rest windows are 0.0 to 0.8 mm/s except the straight and wavy gusts (3.3 and 2.5 mm/s; M2's wavy gust 5.3, wavy
  turn 4.6, now 0.1). Settling stays the fastest measured: 0.35 to 1.20 s on the suite against the rate's 0.57 to 1.93.
- **Strain in the strongest gust is not fixed** (traced below): curly 4.84% on 2 guides, `wcurly` 21.9% on up to 6.
- **Motion:** in wind the hair moves 2 to 31% further than with M2's field: more air reaches it (the exchange no longer
  overstates the rate). Against the rate, the Yuksel grooms blow 8 to 28% further and the suite's procedural grooms 70 to
  200% further (straight in the steady wind 94 against 40 mm). The drops
  deviate more (straight 52 against M2's 34 mm): the array drag couples the hair more tightly to the air it entrained in the
  fall. The style loss doubles to 0.1 to 0.4 mm; nothing moves a guide over 5 mm.

**Straight hair streaming in wind.** The share of the free relative air that reaches the guide points (`air.transmittance_mean`
with the field) is the measure. In the suite's steady wind it rises from M2's 0.29 to 0.36 on straight hair (+23%), 0.29 to
0.35 on wavy (+21%) and 0.28 to 0.33 on curly (+21%). In the gust it rises 0.27 to 0.37 (+35%) on straight against 0.24 to
0.30 (+25%) on curly. On the Yuksel grooms: `wstraight` 0.179 to 0.189 in the steady wind, `wcurly` 0.150 to 0.176. Hair that
lies along the flow lets more of it through, and aligned hair more than curled.

### The momentum balance

What the hair takes over what the field's exchange takes from the air, along the free relative flow (`m3_balance.py`). M1
and M2's `air_taken` is a snapshot at the frame's start: each point's mass times the across rate on its whole relative
velocity at its last velocity. It is not what the substeps' drag did, and it overstates the take 1.2 to 3.4 times where the
point's velocity changes over the frame. M3 adds `air_taken_steps`, the drag's actual change of each point's velocity over
the substeps (the move less the old one and gravity's part) times its mass, along its free relative flow, over the frame's
seconds.

| | M2 (snapshot) | M3, snapshot | **M3, over the substeps** |
|---|---|---|---|
| `wstraight` steady / gust | 0.73 / 0.79 | 1.26 / 1.71 | **0.88 / 0.81** |
| `wcurly` steady / gust | 0.66 / 0.78 | 1.29 / 1.89 | **0.74 / 0.73** |
| suite winds (straight, wavy, curly) | 1.20 to 1.49 | 2.1 to 3.4 | **0.96 to 1.28** |
| still-air turns, `wstraight` / `wcurly` | 1.31 / 1.38 | 1.56 / 1.82 | **1.43 / 1.59** |
| suite shakes, drops, turns | (not measured) | 1.5 to 2.7 | **1.20 to 1.51** |
| stops, `wstraight` / `wcurly` | 1.30 / 0.94 | 1.58 / 1.17 | **0.29 / 0.71** |

- **In wind** the hair takes 0.73 to 1.28 of what the air loses. Taking the rates at the speed before the exchange, as M2
  did, left it at 0.55 to 0.69 on the Yuksel grooms (`m3a`, the same build otherwise). The same tensor on both sides closes
  the part of the gap the drag law made.
- **What is left is the coupling's other assumption.** The exchange solves the two-body step: the hair yields to the air, by
  `H w`. Hair driven by its root (a turn, a shake) or held by its own stiffness (in steady wind) does not yield, so it takes
  `k (u' - v)` rather than `k (u' - v')` (1.2 to 1.6 in motion). In stops the hair decelerates with the head while the air
  goes on, and the measure's direction, set at each frame's start, sees little of that (0.29 to 0.71). Closing it fully needs
  the hair's actual impulse fed back to the air (M2's per-point proposal, for M4).

### The M2 failures, traced

- **The floating end states and the rest windows** (wavy `drop` and `wind_gust`; wavy `turn` and `wind_gust`). The scenario now
  lists the moved guides (`end_states.moved_guides`: rank, kind, worst point, shift, height over the root, gap). Both
  floating states were guide 4057: 9 points on the crown, standing 12 cm up, its tip pushed 5 to 8.6 mm down. Sleep was the
  first suspect: overdamped creep falling under `sleep_speed` while still displaced. With sleep off (`m2sl`) it floated
  just the same, so sleep is not the cause. The field after the gust was: 3.6 s later it still held 0.03 J, with 17,000 of
  27,000 cells over 0.1 m/s, nearly all without hair. Its fastest part was a vertical column at 0.79 m/s, with 0.13 m^3/s
  entering the grid's top side and leaving its bottom. At the crown it blew down at 0.20 to 0.24 m/s (`air_locate.py` on
  `HAIR_STRESS_AIR_DUMP`'s new `rest` dump). That is the through-flow the sponge now removes: 0.0007 J left, the fastest
  disturbance 0.155 m/s and none at the hair, no guide moved over 5 mm. It also explains M2's `wstraight` turn eddy that
  "did not fall to a tenth in 8 s": it now does in 0.92 s.
- **Curly strain in the 12 m/s +-60% gust.** The suite's curly is at 4.84% on 2 guides (M2 4.30% on 1); `wcurly` at 21.9% on
  6 (M2 1.26%). A strain trace (`HAIR_STRESS_TRACE_STRAIN 0.02`) of the suite's curly with M2's field showed the same event
  at 33% on 32 guides in one frame. That run's case list was shorter, so the gust's phase at its onset differed (the
  scenario's clock). The strain comes in the gust's first frames, or (`wcurly`) frames 11 to 20, on guides at 1 to 3 m/s.
  It falls back within 3 frames, and the traced guide's stretch passes ended every substep at 0%. The cause is load: the
  outer curls in sparse cells, where the exchange barely slows the air (`r` small), take the gust's peak of up to 19 m/s,
  hundreds of g on a fibre. The rod's stretch passes cannot hold that for a frame (M1's open item). The rate never loads a
  fibre so. Anisotropy does not change it. The implicit rates make it worse on `wcurly` (4.7% with the rates taken before the
  exchange), because more air reaches the outer curls. **Not fixed.**

### Tiers (`hair_tiers.cs`, `HAIR_TIERS_MEDIUM {"preset": "air", "airflow": true}`, `tiers_m3on/off.csv`)

With tiers and sleep on, against both off (`s9_tiers.py`):

- **Sleep:** settled near the camera, the field quiet and all 445 simulated guides asleep, the largest vertex move 0.0019 mm a
  frame, as in M2.
- **Waking:** the first moves when the head starts to sway are 5.95 and 3.55 mm (M2 5.9 and 3.6): no pop.
- **Tier changes, swaying:** the largest move in the three frames of each change against the most in the frames either side.
  Near to mid 2.3 against 9.5 mm, far to mid 2.5 against 5.6, mid to near 8.7 against 17.5. Mid to far is 28.8 against 21.1
  mm (the run without tiers: 21.1 in the same frames; M2's run 5.3 against 19.6). No M3 code runs at mid to far: the field is
  the near tier's and had faded out 200 frames before. That change is S9's far-tier hand-over at a different phase of the
  sway; it was not rerun. Still, the dolly's changes move 0.002 to 0.017 mm.

### Cost (solo profile, `cost_m3.sh`: `stress_cost.py` and `s9_crowd.py`, every guide simulated, 1/60 s)

`Hair::Grid` (the splat and the air passes) and `Hair::Simulate`, ms, M2's field (`air_porous` false, `air_sponge` 0) against M3's,
one session (`results\cost_default_m3_m2.json`, `_m3.json`):

| groom | rest | shaking | in the gust |
|---|---|---|---|
| wstraight `Hair::Grid`, M2 / M3 | 0.824 / 0.954 | 0.381 / 0.441 | 0.802 / 0.930 |
| wstraight `Hair::Simulate` | 0.172 / 0.175 | 1.301 / 1.250 | 1.450 / 1.481 |
| wcurly `Hair::Grid` | 0.313 / 0.513 | 0.447 / 0.564 | 0.898 / 1.118 |
| wcurly `Hair::Simulate` | 0.539 / 0.543 | 2.727 / 2.587 | 2.937 / 2.994 |

- M3 adds 0.06 to 0.22 ms to `Hair::Grid` a near character: the orientation splat (six more atomics a corner) and the
  exchange's three passes of a 3x3 solve a face. The sponge is a few cells' test. `Hair::Simulate` is unchanged within the
  noise (the `phi` gather and the ninth scratch row).
- **The crowd** (`s9_crowd.py`, 100 grooms, 26 simulated: 2 near with fields, 1 mid, 23 far; swaying, still air): hair passes
  4.611 ms (M2) against 4.616 (M3), `Hair::Grid` 0.976 / 0.971, `Hair::Simulate` 0.848 / 0.857: no measurable difference.
- Memory: `Hair.SimScratch` 32 to 36 MB; pooled 722 to 726 MB (`s9_crowd`).

### Controls

| `hair.medium` field | Default | Meaning |
|---|---|---|
| `air_porous` | true | With the local air field: the orientation tensor's splat, the resistance tensor in the exchange (rates at the relative velocity after it), and the fibre array's drag on the guides that read the field. Off: M2's isotropic exchange, rates before it, M0's drag. |
| `air_sponge` | 20 | 1/s: the sponge's rate at the outermost solved layer, where air flows into the grid (0: none, as M2). |

`hair.sim` metric per instance: `air_taken_steps_newtons`. `hair_stress.cs` reports it per case (`air.taken_steps_newtons_mean`,
`air.lost_field_newtons_mean`; frames column `air_taken_steps`), lists the moved guides in `end_states.moved_guides`, and
dumps the field at the rest window's end as well (`HAIR_STRESS_AIR_DUMP`).

### Proposed default

**The rate stays the default; the porous field is `hair.medium {preset: "air", airflow: true}`.** M3 removes M2's floating end
states and most of its rest-window motion, and keeps the fastest settling measured. It brings the momentum balance in wind to
0.73 to 1.28 and is consistent with a published permeability correlation. It still fails "no worse than the rate on the suite"
in two places:
- **strain in the 12 m/s +-60% gust on curls**: 4.84% (suite curly, 2 guides) and 21.9% (`wcurly`, 6 guides), against the
  rate's 0.32% and 0.02%;
- **rest windows of 2.5 to 3.3 mm/s** after the suite's straight and wavy gusts, against the rate's 0.0. This is under the
  50 mm/s lingering mark, but it is not zero.

It also blows hair further than the rate: 8 to 28% on the Yuksel grooms, 70 to 200% on the suite's procedural grooms (2 to 31%
further than M2's field). That look is for the user to judge. Making it the default needs the strong-load stretch work on exposed curls first.

### Scenarios and checks

- `HairCoreTests` (ctest `HairCore`): passes (163.9 s), with the array drag, tensor exchange, streaming and `Q` invariance tests.
- `hair_stress.cs` runs above: every check passes (`q_g*.out`), no error lines.
- `hair_tiers.cs` with the field: passes on and off (3 checks each), no error lines.
- The default arithmetic is unchanged: the rate model never runs the exchange or splats `Q`; the scratch stride is layout; the
  alignment rides in a field no shader read. Checked: `wstraight` `wind_steady` with the defaults gives a deviation peak of 43.245036 mm and strain 0.1156% (M0 43.245107, M1 43.245047; 0.1159%): the recompiled shader's rounding, as M1 found. The full
  regression was not rerun (the step's rule: only when default arithmetic changes).
- Not done: the debug-layer drive; the mesh bust with the field; water with the field.

### What is still open, for M4

- **Strong loads on exposed curls** (above): the stretch passes under hundreds of g, or a gust front that does not arrive as a
  step. This is what stops physical air from being the default.
- **Momentum balance per point:** feed the hair's actual drag impulse back to the air (`air_taken_steps` already measures
  it per guide) to close the 1.2 to 1.6 in driven motion and the stops.
- **Wavy `Q`**: the alignment assumes fibres spread evenly round the guide. A planar wave is over-corrected (`tr(Q^2)` 0.49
  against its strands' 0.59). A second moment in the wave's plane would cost one more value a row.
- **M1's march** (the mid tier) still takes the fibres as across the flow, with no orientation and no array drag. The cell's
  `Q` is splatted only for field instances.
- The sponge's rate (20 /s, three layers) was chosen, not swept. Fields of 64 cells have the same three layers, so their
  sponge is thinner relative to the grid.
- From M2: multigrid for 64-cell fields, a CPU skip of a sleeping field's dispatches, and a skinned mesh's own deformation in
  the bodies' velocity.

## Units and axes

- **Units.** `GroomSource`, `ScalpMesh`, `BuiltGroom` and `.groom` files are in metres. Importers convert:
  `LoadAlembicGroom` multiplies positions and widths by `AlembicGroomImportSettings::unitScale`, default 0.01 because
  the UE groom schema is in centimetres. `LoadHairFile` does not convert (the runtime's `hair.load` does, see
  [Commands](#commands)), and the procedural generator works in whatever units its settings are given (the defaults
  are metres).
- **Axes.** The renderer is right-handed with +Y up and -Z forward. Its USD importer rotates Z-up stages onto +Y up;
  its Assimp importer applies no axis conversion. Alembic has no up-axis metadata, so `LoadAlembicGroom` takes
  `AlembicGroomImportSettings::upAxis`: `GroomUpAxis::Y` (the default) keeps positions, `GroomUpAxis::Z` applies the
  USD importer's rotation, `(x, y, z) -> (x, z, -y)`. Neither option mirrors, so handedness is unchanged.
- **Scalp mesh.** A triangle list with counter-clockwise front faces, in the same space and units as the groom.
- **Widths** are diameters.

## Build and test

`HairCore`, `HairCoreTests` and `HairPlugin` are defined in
[`Plugins/Hair/CMakeLists.txt`](../Plugins/Hair/CMakeLists.txt) with explicit source lists; add new files there by
hand, and new shaders or shared headers to the staging lists below them. `HairPlugin` links the renderer and uses its
public headers only. From a SARP checkout, in a Visual Studio developer environment (the Ninja presets need it):

```powershell
cmake --build build\ninja-renderer-host --config RelWithDebInfo --target HairCoreTests HairPlugin BasicRendererDemo
ctest -C RelWithDebInfo --test-dir build\ninja-renderer-host -R HairCore --output-on-failure
```

Build these targets on their own: SARP's default targets link and deploy the renderer host (see SARP's `AGENTS.md`).
The plugin has no CPU tests; its check is the [scenario](#checking-it), run in a copy of the demo in the runtime
root (`build\<preset>\BasicRenderer`).

`HairCoreTests` is one executable with its own checks and no test framework:
[`HairCoreTests.cpp`](../Plugins/Hair/tests/HairCoreTests.cpp) holds `main` and the generator, `.hair` and
`GroomSource` tests, `GroomBuilderTests.cpp` the builder, LOD and `.groom` tests, `AlembicGroomTests.cpp` the
importer tests, which write their own archives with `OCurves`, and `HairBsdfTests.cpp` the tests of the scattering
function ([The hair shading model](#the-hair-shading-model)), which take about five seconds, and
`HairScatterTests.cpp` those of multiple scattering and the density volume's arithmetic, `HairRodTests.cpp` the rod
solver's rest state and CPU substep (the substep is in `HairRodCpu.h`, which the rod's other tests share),
`HairRodPhysicsTests.cpp` the rod's derivative checks, the single-strand physics suite and the trace replay
([Physics reference (S0)](#physics-reference-s0); `HAIR_ROD_PHYSICS_ONLY=1` runs it alone), and
`HairRodContactTests.cpp` its unilateral contact, friction and twist equilibrium ([Rod corrections (S1)](#rod-corrections-s1);
`HAIR_ROD_CONTACT_ONLY=1`), and `HairRodRestTests.cpp` the energy conservation of the elastic forces, the rest-state inverse and the stability check ([Rest-state inverse and pull-off gate (S4b)](#rest-state-inverse-and-pull-off-gate-s4b); `HAIR_ROD_REST_ONLY=1`). Temporary files go to
the system temp directory.
