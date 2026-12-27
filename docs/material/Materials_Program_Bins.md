# Program bins (OP4 stage 3)

Compiled material programs run in BasicRenderer. A program from SlabCore's `MaterialCompiler` (OP2) is generated as HLSL
(OP3, [Materials_Codegen.md](Materials_Codegen.md)), written under `MaterialsPrograms/`, and evaluated in its own
visibility-buffer bin. Its pixels store layout 7 records ([Materials_Renderer_Storage.md](Materials_Renderer_Storage.md)),
allocated per bin by a prefix sum, in a pool sized by the content. Lighting holds up to 4 closures.

Status and results are in [Materials_Overhaul_Plan.md](Materials_Overhaul_Plan.md) §17, row "OP4 stage 3".

## 1. Program bins

A program bin is a slot of the MaterialManager's bin registry (`MaterialBinRegistry.h`) under a program key:
`kMaterialProgramBinFlag` (bit 63) with the program's index in the program table in the low bits
(`include/BasicRenderer/Pipeline/MaterialBinKeys.h`). The slot is published with the other slots
(`PublishedMaterialState`). The module's classification therefore sizes, scans and lists program bins like any other bin.
The only other bins are fixed and never evaluated: none (0) and the voxel and Reyes fallbacks (1, 2). Since OP7.2 terrain
is a program like any other (its terrain bins and their fixed evaluation went), so every evaluated bin is a program's.

- **Defines.** The Evaluate pass builds a program bin with the base defines plus
  `org::materials::evaluation::ProgramBinDefines` (`MATERIALS_EVALUATE_PROGRAM`, `MATERIAL_PROGRAM_FILE`, `MATERIAL_PROGRAM`,
  `MATERIALS_KERNEL_FIT`). `BrMaterialEvaluationProgramDefines` picks them by key.
- **Terrain (OP7.2).** Every terrain row binds the one terrain program (`BuildTerrainMaterialGraph`, its custom nodes in
  `shaders/host/terrain/terrain_material_nodes.hlsli`); its terrain set, sample flags and displacement range are instance
  values. Since OP9.4 the program is the terrain module's document (`terrain_material.mtlx`) in the run's form
  (`BR_TERRAIN_FORM`: `M_terrain`, the custom node, or `M_terrain_land`, the layers folded over `terrain.layers`); the
  preprocessor compiles both. Since OP7.3 it is a program in every pass: ray hits (reflections and the path tracer) take its ray hit bin, and
  a displacing terrain row displaces through the program's displacement slice (`terrain.height` scaled into the row's
  range), whose bound is the program's, derived from the slice per instance (`ProgramRuntime::DisplacementBound`, CS1),
  and whose scale kind comes from the binding (`displacementScale`). One host behaviour is left on its binding (Materials_Cutover.md W31): the evaluation's debug
  dimensions (`hostEvaluationDebug`): under a debug output type its bins evaluate with
  `kMaterialProgramHostDebugViews` (bit 59, `BR_MATERIALS_HOST_DEBUG_VIEWS`: the terrain and RVT debug views), and under the
  RVT telemetry switch with `kMaterialProgramHostRvtTelemetry` (bit 58, `TERRAIN_RVT_TELEMETRY`). The preprocess compiles the
  terrain program whether or not it saw a terrain, with its Reyes and debug view variants. (The terrain region evaluation
  path was deleted in OP7.2, OD30.)
- **Classification.** A pixel reaches a program bin only through a binding: each material table row's record
  (`Builtin::MaterialPrograms::RowRecords`, `BrLoadMaterialRowRecord`) holds
  `(instance row + 1, bin, Reyes bin, voxel bin)` (0 = not bound; ~0 = no bin for that
  geometry yet). `materials_classify.hlsli` reads it for rows below `UintRootConstant18`, the bound row count. Unbound rows
  classify as before.
- **Host geometry variants (OP5 stage 3f).** Geometry representations (triangles, Reyes patches, voxels) belong to
  BasicRenderer and CLod. The material library, SlabCore and generated program files never name them. A host geometry
  variant is the host's fetch code for one representation compiled with the same program. A bound material's Reyes
  patches and voxels list under its program's Reyes patch or voxel variant bin: the program's key with
  `kMaterialProgramReyesPatchGeometry` (bit 62) or `kMaterialProgramVoxelGeometry` (bit 61). The host compiles it with
  `PSO_CLOD_REYES_PATCH` or `PSO_CLOD_VOXEL`; these defines reach only host code. Since stage 4c2 a displacing program's
  Reyes variant is made at bind, and the preprocess compiles it. Since stage 5b the voxel variant is made at bind too, for
  a program bound to a material row whose CLod geometry has voxels; the preprocess compiles the voxel variant of every
  two-sided program; since stage 14b the voxel rows of scene mesh instances are noted too. A Reyes or voxel pixel of a
  bound material whose program has no such bin yet lists under the proxy's variant bin, which reads the row's proxy
  instance (`MATERIALS_PROGRAM_PROXY`, the row record's `proxyRow`).
  Once built and published, every binding into the program names it.
  The voxel's material is the side band's palette entry, as `ClodFetchVoxel` resolves it.
- **Evaluation.** `materialProgramEvaluation.hlsli` (module) evaluates the program and runs the kernel's fit, compose and
  encode. BasicRenderer's host is `shaders/host/materials/materials_program_host.hlsli` (the sample: CLod's visibility fetch
  with world derivatives) and `materials_program_pixel.hlsli` (the binding, the instance row, the identity).
- **Going live.** A binding goes live only once its program's pipeline is built and its bin is published. Until then a
  content row renders through a live family parent if one exists (stage 5d), else through the proxy program (stage 5c).
  The proxy is one built-in program that writes a constant surface from a small instance per material: base colour,
  metalness, roughness, F0 and emission, with a texture counted as a mid texel. It is compiled at startup and warmed by
  the preprocess, with its Reyes patch and voxel variants; since stage 14b its table entry is made at the first commit.
  A row already live on another program keeps it. Since stage 14b a row with no program of its own (no description, a
  failed compile or bind) renders through the proxy for good (`BindRowToProxy`; no description: default arguments), a
  row whose program's ray hit variant is not built yet takes the proxy's in reflections, and a blended row whose
  program's forward bucket is not live is held in that bucket (drawn by no one) until it is. Terrain rows bind the terrain
  program as any other row (since OP7.2; until then they kept the fixed evaluation).
- **Coalescing.** Every 8 commits the table reads the per-bin pixel counts back. A live family member with 1 to 8,191
  pixels at two readbacks in a row moves its live rows to its smallest live superset in the family
  (`BR_MATERIAL_COALESCE_PIXELS`, 0 turns it off). Each moved row gets an instance of the parent, built from its family
  block and bindings. See [Materials_Cutover.md](Materials_Cutover.md) stage 5d.

### The program table and its host file

`BrMaterialProgramTable` drives the program runtime (the instance rows, the constant pool and the binding spans) and owns
the per material row records (`Builtin::MaterialPrograms::RowRecords`: binding, proxy row, ray-hit bin, displacement,
forward buckets) and the bucket flags. Since OP6b.3 the module publishes the storage (`Materials::Programs::Rows`,
`Constants`, `Spans`, the bins' record words `BinRecordWords`, and the rest of `org::materials::ProgramBuffer`) with the table's
families in one group, and makes the record pool and its cursor (`Materials::Surface::RecordPool`, `RecordCursor`).

Generated files go to `<shader source root>/generated/MaterialsPrograms/`. `BrModuleShaderRoots.cpp` registers that folder
as the `MaterialsPrograms/` include prefix at startup, empty or not, so the prefix table is fixed.

Textures: a fixture document names placeholder files. A span whose descriptor has `MATERIALS_PROGRAM_PROCEDURAL_TEXTURE`
set samples the codegen tests' procedural texel by file id, so in-app fixtures match the CPU reference. Other spans are
bindless SRVs.

Glints (`MATERIALS_PROGRAM_GLINTS`, OP5 stage 4g; the module encodes since OP6b.5): a closure with
`MATERIALS_CLOSURE_GLINT_COORD` lays the glint lattice at its `glintUv`, with `glintGrad` as the footprint. The kernel flips v
back to D3D texture space. orgmlib's
`orgm_openpbr_surface` feeds `glint_texcoord` the base colour's UV set under the UV transform, or object triplanar's
dominant-axis projection, as the fixed path does. Without the flag the lattice lies at the host's `MaterialsHostDefaultGlintUv`
(BasicRenderer's: UV set 0).

Forward (OP5 stage 6): the table also owns the row records' forward buckets (per row, raster bucket + 1, or 0) and `BucketFlags` (the
published bucket flags). Each blended program gets its own raster bucket, with its slot in raster flag bits 22-31.
Its AVBOIT pipelines compile the program with `BR_MATERIALS_FORWARD_PROGRAM` (`clodHostProgramSurface.hlsli`). The shading
raster runs the fitted kernel; occupancy and capture run the throughput-only kernel (`MaterialsEvaluateThroughputKernel`,
through CLod's `ClodHostEvaluateThroughput`; OP6.3d), which gives the shading raster's Q. A row goes forward once its bucket is published
and its three AVBOIT pipelines are ready. See
[Materials_Cutover.md](Materials_Cutover.md) stage 6.

Programmable coverage (OP6.3b): a masked program whose coverage is class 3 (programmable) gets
coverage buckets the same way, one per geometry key, flagged `MaterialRasterFlagsCoverageProgram` with its slot. The buckets
compile the program with `BR_MATERIALS_COVERAGE_PROGRAM` (`clodHostRasterMaterial.hlsli`): the rasterizers' coverage hooks run
its coverage slice (`MaterialsEvaluateCoverageKernel`) on CLod's raster sample, through the program host's raster mode
(`MATERIALS_HOST_RASTER_SAMPLE`), and `CLOD_HOST_RASTER_SAMPLE_REQUIREMENTS` asks the sample for what the slice reads
(`BrCoverageRasterSampleRequirements`). A row moves into them, through the same row record entry, once its five pipelines
(hardware visibility, single and multi view, and VSM; software visibility and VSM) are ready; until then it keeps the
description's row test. The preprocessor compiles them for content programs
(`PrecompileContentMaterialPrograms`). Coverage buckets have no transparent surface: AVBOIT and deep visibility skip them.

Rays through programmable coverage (OP6.3c): an inline ray query cannot run a program of its own, so the passes that trace
CLod's BVH compile the coverage dispatch (`MATERIALS_COVERAGE_DISPATCH`, `MaterialsPrograms/c_<id>.hlsli`, written by the
module's `ProgramSourceStore`): one switch over every class 3 coverage case the process has bound. Each case is the low 32
bits of its program's key. A bound row's record carries its case and the raster sample fields its coverage reads
(`BrMaterialRowRecord::coverage`), and the hit's hook (`clodHostRayMaterial.hlsli`) runs the case on the raster sample CLod
builds at the hit (`clodRayTracingHits.hlsli`: position, instance and UV sets with ray cone gradients). CLod takes the defines
and the reads through two host services (`CLodHostServices::rayHitDefines`, `declareRayHits`), and BasicRenderer's passes
through `CLodRtHitDefines`: ray traced shadows, reflections, the lens flare's sources, stochastic lighting's trace and
reference, CLod's ray traced visibility, and the path tracer's library (its any-hit shaders and inline shadow rays, OP6.3c2;
its program closest hits compile without it). A new dispatch rebuilds the graph. With no case there is no dispatch, and those
pipelines are unchanged. The preprocessor writes the content's dispatch and compiles every recorded ray tracing pipeline
again with it (`PrecompileRecordedShaderBundlesWithLeadingDefines`). Class 3 rows have no opacity micromaps
(`MaterialCoverageOmmIdentity`), so every candidate hit runs the test. A pass whose pipeline predates the dispatch tests the
row until the rebuild (Materials_Cutover.md W16); the path tracer runs the switch in its generic any-hit, not an any-hit per
program (W17).

Ray-traced reflections (OP5 stage 7): every program, the proxy too, also compiles a ray hit variant
(`PSO_CLOD_RAY_HIT`). It reads the hit record instead of the visibility buffer and uses the same bin. The table owns
the row records' ray-hit bin (per material row, the program's bin, or ~0). A row's entry is set once its program's ray hit variant is
ready. Reflection hits classify against it into their own bins, and the hit chain appends its records after the
primary chain's in the same pool. See [Materials_Cutover.md](Materials_Cutover.md) stage 7. Since stage 14c the shade pass
has no fixed material shade: terrain hits get the terrain shade (its tree lit as a `FormSurface`), program hits the program
shade, and a content hit with no bin is left unshaded. Likewise the path tracer's general hit group ends the path for a row
with neither a program group nor the proxy's, and a fixed raster bucket's forward passes evaluate no surface.

Registered kinds (OP5 stage 4e): a description with a registered extension kind binds when the kind's schema can state it
(Materials_Cutover.md §5 stage 4e). Its program writes closure 0 as the kind, with the base's Slab values and the record the
kernel encodes from the description's parameters (`SlabRegisteredClosureKindEncodeRecord`). The header and the guide planes are the
fixed path's. A description the schema cannot state keeps the fixed path (gap `extension_kind`).

Object triplanar (OP5 stage 4d): such materials bind like any other. Their programs read `Pobject` and `Nobject` with
gradients and the object-to-world matrix, all standard host inputs, and report one footprint on the `Pobject` base. The
taps are lazy branches (Materials_Codegen.md §3), so a pixel reads only the taps it uses.

Time and frame: `time` is `PerFrameBuffer.materialTimeSeconds` (seconds since start, wrapped at 16384 s, holdable with
`material.time`); `frame` is `frameIndex`. Per-frame records (`material.*`): the program table keeps values per material row
and uploads a record per instance row (`Materials::Programs::DynamicOffsets`, `Materials::Programs::Dynamic`; a presence
mask, then the data). A slot no value sets reads the program's default. The demo sets values with `material.dynamic`
(Materials_Cutover.md stage 3d). Per-instance records (`instance.*`): the program table keeps values per object (stable scene
id) and packs a record per object and program into the same pool. The host finds it through
`Materials::Programs::InstanceRecords`, a hash table keyed by (stable scene id, program). The demo sets values with
`material.instance` (stage 3d2).

View and parallax inputs (Materials_Cutover.md stages 4a-4b): `Vworld` is the unit vector from the viewer to the
sample, in world space (MaterialX `viewdirection`): from the main camera at a pixel, the ray's direction where a ray hit is
shaded (the path tracer's hits, ray traced reflections). Coverage tests at a ray keep the main camera's. `Tworld1-3`/`Bworld1-3` are the cotangent frames of UV sets 1-3, like
`Tworld`/`Bworld` for set 0, and missing where the tangent frame is. Two BR-named inputs serve parallax:
`br.parallax_scale` is `objectParallaxHeightScale` times the fade, and `br.parallax_fade` is 0 with
`enableParallaxOcclusionMapping` off or past the height fade end, else 1 - smoothstep over the fade range. The library takes
their names as arguments (`OpenPBRSurfaceArguments::parallaxScaleInput`, `parallaxStepsInput`).

Warm start: a preprocess compiles content programs from the content's descriptions
(`br::assets::PrecompileContentMaterialPrograms`, stage 3d3), so a launch binds them without compiling.

Reyes and voxel samples (`materials_program_pixel.hlsli`, `MaterialsProgramFetch`). The library's side of the contract is
its stages (surface, coverage, displacement), the inputs a program requires (UV sets, tangent frame, position spaces,
gradients) and its outputs. Where a representation cannot supply an input, the host gives the fallback through the sample
interface (`MaterialsHostInput` reports the input missing, or the host fills it). No representation-specific capability
was needed:
- A Reyes patch is displaced where CLod's dicing put it. Since stage 4c2 the dicing calls the program's displacement
  (`EvaluateDisplacement`) for a row whose row record's `displacement` (case, instance row) is set; since
  stage 14b any other content row is not displaced (the fixed material row displaces terrain only). The fetch reads the
  same entry and displaces the same way (`MaterialsProgramDisplacePatch`; terrain through
  `include/materials/clodReyesDisplace.hlsli`), so the two never disagree. The dicer reaches programs through a generated dispatch, `MaterialsPrograms/d_<content hash>.hlsli`, a switch
  over the live displacing programs, compiled into CLod's Reyes passes through `MATERIALS_DISPLACEMENT_DISPATCH` and the
  host's point-only mode (`MATERIALS_HOST_POINT_ONLY`). A new dispatch builds in the background in every displacing pass;
  the entries name a program only once its case is in the dispatch CLod runs (Materials_Cutover.md stage 4c2). It shades with the displaced micro-triangle's normal while
  CLod's object normal map blend is below 1, and offers the tangent frame (normal maps) only while the blend is above 0.
  The variant resolve blends the two normals in between; the program applies the normal map whole.
- A voxel reads its one UV for every UV set and offers no tangent frame, as the variant resolve (no normal maps).
  `mx_normalmap` then returns the sample normal. Its
  position derivatives are estimated from its UV density, for coordinate bases that read positions.

Not provided yet: field surfaces.

### Loading a fixture in-app

The demo's `material.program` command (`src/BasicRenderer.cpp`) takes `material`, `file`, `name`, `expect` and
`expect_grid`. It loads a MaterialX document, compiles the named material with the baked tables, generates its HLSL and
calls `Renderer::BindMaterialProgram`. With `expect`, it also writes the CPU reference: the stored surface (header, base
colour, roughness, F0) over a grid of texture coordinates, through the same fit, plan and encoder.

MaterialX is linked into the demo executable only (`BASICRENDERER_WITH_MATERIALX`; `BASICRENDERER_DEMO_HAS_MTLX`). The
renderer library does not link it, following OD14: MaterialX is an import-side dependency. The public binding type is
`include/BasicRenderer/Assets/MaterialProgramBinding.h`.

## 2. BRSL pruner fix

The shader slot pruner (ORGModuleServices `ShaderSlots`) keyed calls by their full text. A namespace-qualified call such as
`mp_x::EvaluateSurface` did not match its definition, so the generated program's functions were pruned. The fix strips
the qualification (`UnqualifiedCallName`) at all three call sites. `ShaderPreprocessTests` has a test for it.

`kSlotScanVersion` went from 2 to 3. This invalidates every cached scan in the shader store, so the first run after the
update recompiles all shaders. The store also remembers failed builds by their sources; the version bump clears those.

## 3. Record allocation

A program pixel's record is allocated by a per-bin prefix sum, not per wave:

- **Words per bin.** A bin of `n` pixels takes `ceil(n / 32)` blocks of 32 records of `BinRecordWords[bin]` words. That is
  the program's record at its quality tier (`GeneratedProgram::recordBytes / 4`, counted on the generated form). Records come in blocks of 32: record `i` starts at
  `base + (i & ~31) * R + (i & 31)`, and word `k` is 32 words further per `k` (layout 7).
- **Scan.** `BlockScanCS` and `BlockOffsetsCS` scan the pixel counts and then the record words, in the same dispatches.
  The second level moves the record cursor once: word 0 by the total, word 1 = the start.
- **Pixel.** A program pixel's base is `cursor[1] + RecordBases[bin]`. Its record index is its position in the bin's list.
  If the bin does not fit in the pool, the pixel stores its simple projection.
- **Other writers.** Pixels that allocate per wave (the transitional writer for non-program complex pixels) take the
  words after the bins'.

## 4. Record pool

The pool was screen-sized: 24 words per pixel, 172 MB at 1711x1048, even when nothing used it (SaveLab). It is now sized by
the content:

- It is persistent. It starts at `kRecordPoolInitialWords` (16384 words, 64 KiB; `SurfaceContract.h`).
- After the graph, every 8 commits, the table reads back the cursor (`RequestReadbackCaptureAfterGraph`). Word 0 is the
  words the frame asked for, fitted or not.
- When the demand exceeds the capacity, the pool grows to `RecordPoolWordsFor(demand)`, half again the demand.
- Until it grows, pixels that do not fit store their simple projection. With a 60 Hz commit rate the first frames of a new
  complex scene look simple for about 8 frames.
- Simple pixels never touch the pool. A simple-only scene keeps 64 KiB.

Fix found on the way: the readback service sized buffers through `org::Buffer` only. `DynamicStructuredBuffer` is an
`org::BufferBase`, so its captures were dropped silently. `ReadbackCaptureService.cpp` now takes any `BufferBase`.

Open: the pool is grow-only. A large complex scene keeps its memory after it leaves (the stress scene grows it to 305 MB
at 2560x1600, still below the old 393 MB). A shrink after a run of small demands would return it.

## 5. Four closures

Layout 7 stores up to 4 closures. Stage 2 lit 3. Compiled programs make 4-closure pixels (for example
`over_budget.mtlx` after its fit). A 4-closure surface costs registers in every pass that holds one, so only 4-closure
pixels pay for it:

| Pass | 4-closure pixels | Others |
|---|---|---|
| Deferred | Class 5 (`DEFERRED_FORM_CLASS 5`, variant 6): its own pixel list (`SLAB_LIST_GENERAL4`, `slabPixelLists.hlsli`), arguments 14-17; with closure extensions, class 9, variant 10 (`SLAB_LIST_GENERAL4_EXTENDED`), arguments 34-37 | Classes as in stage 2 |
| Specular IBL | Draw class 5, only while a pixel can have 4 closures (`BrMaxStoredClosures`, root constant `MiscSpecularIblFourClosureDraw`) | Classes 2 and 4 |
| Stochastic selection | Classes 5 and 6 (without and with closure extensions; `StochasticHostSurfaceClass`), sized for 4 | 3 closures: the same classes; others classes 1 to 4 |
| Stochastic guide | Class 1, by the simple projection | The same |

Stochastic selection's class 2 holds one closure without extensions, 3 and 4 hold 2 closures, and 5 and 6 take 3 and 4 (D176). The wide
dispatches run only while such pixels can exist: a live program's closures plus those a compose source can add on top, or a
contributor that asked for the interface to store records (`BrMaxStoredClosures`).

Why the guide takes a projection and selection does not: selection's surface is the estimate's (`f V / p`), so a projection there
changes the result. The guide only guides. Shading divides by the guide and the denoiser multiplies it back, so the guide's
surface changes only the noise, as long as it is positive wherever the pixel's light is (the projection has no transmission, so a
transmitting pixel's guide adds a term for the light from behind). Measured: with the projection in selection, the 4-closure sphere was 5% brighter in
stochastic than in deferred. With the wide class, they match within 0.02%. Since 2026-12-24 the guide takes every pixel by its
one-slab projection (`Options::simpleSurfaceGuides`; measurements in Materials_Budget_Study.md section 2).

Why not raise the complex classes to 4: on the stress scene (full-screen complex pixels) that doubled the guide
(6.85 → 13.78 ms), made selection 1.6x slower (3.11 → 4.95 ms) and specular IBL 1.7x slower (6.11 → 10.12 ms).

Tiles mode (`BR_SLAB_DEFERRED_DISPATCH=1`, OP5 stage 3g) lights 4-closure pixels fully too. `slabTileClassify.hlsl`
lists them in the class 5 pixel list in every mode. A tile's complex count excludes them, so a tile whose only complex
pixels have 4 closures goes to the simple list. The tile shaders skip general pixels with more than 3 closures, and
`DeferredShadingPass` dispatches the class 5 pipeline (variant 6) in every non-grid mode. Measured on `ProgramBins.cs`
(deferred_vsm): tiles against pixels, 173,138 4-closure pixels differ by 0.63% mean absolute (ratio 1.0003); other pixels
0.56% (ratio 0.9996); headers equal on 99.96% of pixels.

## 6. Validation

`Scripting/Scenarios/Materials/ProgramBins.cs` binds four fixtures to four spheres:

| Sphere | Document | Closures after the fit |
|---|---|---|
| `dielectric_r40` | `std_standard_surface.mtlx` | 3 |
| `metal_r40` | `layer_over_mix.mtlx` | 3 |
| `clay_sphere` | `over_budget.mtlx` | 4 |
| `dielectric_r60` | `std_open_pbr_surface.mtlx` | 3, one extra basis (the coat's geometric normal) |

`mix3_kinds.mtlx` was not used: it needs a registered kind and has no surface output.

The scenario writes each binding's CPU reference (`<sphere>.expect.csv`), then captures the surface and lit targets in
deferred and stochastic. Environment variables are listed in the script. `scripts/program_bins_check.py` checks a capture:

- per sphere (connected complex region), the nearest CPU sample's distance in base colour, roughness and F0 (p99 within
  0.03);
- the stored header against that sample's (version, closures, covers, kinds);
- no two complex pixels share a record offset;
- no NaN, Inf or negative lit values, and the deferred and stochastic mean luminance per sphere.

Results (2560x1600, 721k program pixels, 173k of them 4-closure):

| Check | Result |
|---|---|
| Guide distance | p50 0.0039, p99 0.0039-0.0118, max 0.0157 (one 8-bit step) |
| Header equal | 100% of pixels, all four spheres |
| Record offsets | 721,326 unique |
| Lit stochastic / deferred | 0.9998-0.9999, except `dielectric_r60` 1.049 |

`dielectric_r60` is the only sphere with a normal map. Its perturbed normals receive sun light past the geometric
terminator, where VSM (deferred) and the stochastic estimator's shadow rays disagree. With shadows off
(`PROGRAM_BINS_SHADOWS=0`) all four spheres match to 1.0000. It is a shadowing difference, not a material one.

## 7. Performance

Statistical profiler, GPU ms, 2560x1600, `StorageBench.cs` (stage 2b's bench). Simple pixels (fixtures) are at or below
stage 2b. Complex pixels (stress) are too.

| Pass | Fixtures 2b | Fixtures 3 | Stress 2b | Stress 3 |
|---|---|---|---|---|
| Evaluation | 0.673 | 0.673 | 3.944 | 3.817 |
| Deferred (VSM) | 3.866 | 3.793 | 8.963 | 8.839 |
| Deferred (stochastic) | 0.357 | 0.360 | 7.976 | 7.798 |
| Guide | 0.802 | 0.806 | 6.604 | 6.452 |
| Select | 0.546 | 0.540 | 3.102 | 2.972 |
| Shade | 0.182 | 0.169 | | 0.160 |

Program bins, `ProgramBins.cs` with SSR on (the spheres cover 18% of the screen), against the same scene unbound (glTF
materials, simple pixels):

| Pass | Unbound | Bound |
|---|---|---|
| Evaluation | 0.62 | 1.69-1.83 |
| Deferred (VSM) | 3.26 | 5.33 |
| Deferred (stochastic) | 0.31 | 1.60 |
| Specular IBL | 0.31 | 2.32-2.39 |
| Guide | 0.78 | 1.70 |
| Select | 0.54 | 1.31 |

The stage 2b runtime could not start after the shader store change, so the stage 2b columns are stage 2b's record (same
bench, same machine), not a fresh run.

## 8. Open

- The pool is grow-only (section 4).
- Per-instance records and field surfaces are not provided to programs (section 1).
- Since stage 4c, Reyes-displaced materials bind to programs (no Height gap). Test switches for a demo Reyes run:
  `BR_TEST_REYES_ANY_HEIGHT=1` makes the USD importer take a displaced material's own height map as its object Reyes
  atlas (the real atlas route, without the bake); `BR_DEMO_TERRAIN_RVT=1` adds terrain RVT, which CLod's Reyes passes
  need; turn `clodDisableReyesRasterization` off; set `objectReyesDisplacementScale` to 1 (its default, 500, is for
  Skyrim units).
- The legacy Reyes height-atlas code in `materialInputs.hlsli` belongs to the fixed path. It goes with stage 14.
- Bindings by material name serve the demo's command. Content binds by material row since OP5 stage 2
  (`BrMaterialProgramTable::BindRow`, `MaterialManager::BindContentProgram`; Materials_Cutover.md §5). A rebind of the
  same program repacks the row in place; a different program goes live when its bin does, and the old binding serves
  until then. `UnbindRow` clears the row's binding when the material retires.
- A program with no instance rows retires after a grace period (600 commits, `BR_MATERIAL_PROGRAM_RETIRE_COMMITS`) and
  returns its bin; the registry reuses the slot for the next program (Materials_Cutover.md §5, stage 3a).
- A content program reserves no record words when it is `maySimple`. Literals inside a library function's body are
  static (Materials_Compiler.md decision 15), so `orgm_openpbr_surface`'s F90 default no longer blocks that, and the
  fixtures scene keeps the pool at 64 KiB (Materials_Cutover.md §5, stage 2b).

## 9. Environment switches on the material path

Read through `Runtime/Settings/RendererSettingsHelpers.h` (`ReadTruthyEnvironmentFlag`: on for `1` or any value starting with
`1`, `true`, `yes`, `on`; `ReadFalsyEnvironmentFlag`: off for `0` or any value starting with `0`, `false`, `no`, `off`; any case;
`ReadEnvironmentUnsigned`, `ReadEnvironmentString`), once per process unless noted.

| Switch | Effect |
|---|---|
| `BR_PROGRAM_SHADER_DEBUG_INFO=1` | Program bins keep embedded debug info (stage 5b; off, they compile without it). |
| `BR_MATERIAL_PROGRAM_RETIRE_COMMITS=<n>` | Commits an idle program waits before it retires (default 600, at least 8). |
| `BR_MATERIAL_PROGRAM_TABLE_MIN_CAPACITY=<n>` | Every published materials family starts at this capacity (a growth test; 0 or unset: its own). |
| `BR_MATERIAL_COALESCE_PIXELS=<n>` | Coalescing's pixel threshold (default 8192; 0 turns coalescing off). |
| `BR_MATERIAL_QUALITY=high\|medium\|low` | The quality tier of materials that name none (Materials_Fit.md section 8; default high). |
| `BR_MATERIAL_BIND_FAMILY_MAXIMAL=0` | Turns the maximal-program bind policy off: every material binds its own program. |
| `BR_MATERIAL_PROGRAM_BIND_LOG=1` | One log line per content bind (D38). |
| `SARP_MATERIAL_TEXTURE_TRACE_FILTER=<text>` | Traces material textures whose identifier contains the text (any case). |
| `SARP_HEIGHT_ATLAS_STREAMING=0` | Turns height atlas streaming off for material uploads (on by default). |
| `SARP_SKYRIM_SOFT_LIGHT_TRANSMISSION=1` | The `skyrimSoftLightTransmission` setting's default (Q8); a process without settings reads it directly. |
| `BR_PT_SUBSURFACE_FALLBACK=1`, `BR_PT_SUBSURFACE_WALK=1` | The `pathTracingSubsurfaceMode` setting's default (0 the hybrid estimator, 1 its local fallback, 2 the full random walk; the fallback wins when both are set). |
| `BR_PT_PROGRAM_TINT=1` | Path traced primary hits glow green (magenta through the proxy): the programs' hit groups ran. |
| `ORGCLOD_RT_PIXEL_WATCH=<luminance>` | Compiles the path tracer's pixel watch in (above 0) and logs suspicious pixels and hits. Was `SARP_RT_PIXEL_WATCH`. |
| `BR_RT_PIXEL_WATCH_PICK=u,v;u,v` | Pixels whose primary hits the watch records (up to four). Was `SARP_RT_PIXEL_WATCH_PICK`. |
| `ORGCLOD_RT_PIXEL_WATCH_CSV=<path>` | With the watch on, also writes its records to a CSV (CLod's `CLodRayTracingSystem`). Was `SARP_RT_PIXEL_WATCH_CSV`. |
| `BR_TEST_SKIP_EMPTY_BINS=1` | Test: skips the evaluation steps of bins empty at the last readback (unsafe; measures empty steps). |
| `BR_TEST_NO_RUNTIME_GATES=1` | Test (D193 (b)): programs generated at runtime have no runtime gates. |
| `BR_TEST_SKYRIM_SOURCE_OFF=1`, `BR_TEST_SKYRIM_SHADER_OFF=1`, `BR_TEST_SKYRIM_4B_OFF=1`, `BR_TEST_SKYRIM_5A_OFF=1`, `BR_TEST_SKYRIM_5B_OFF=1`, `BR_TEST_SKYRIM_PBR_FULL=1` | Tests (OP11): A/Bs of the Skyrim library's stages on one build (`MaterialDescriptionGraph.cpp`, `Material.cpp`). |

Retired 2026-12-20, used by no gate profile, scenario or script: `BR_TEST_PT_PROXY_ONLY`, `BR_TEST_PROGRAM_LIVE_DELAY_COMMITS`,
`BR_TEST_COALESCE_ALL`.
