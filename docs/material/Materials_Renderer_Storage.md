# Materials overhaul: the renderer on storage layout 7 (OP4 stage 2)

This stage moves the renderer from storage layout 6 to layout 7 (Materials_Storage_Layout.md). The module's GPU code for
layout 7 came in stage 1 (Materials_Surface_Gpu.md). Here the writers store it and the lighting passes read it.

## 1. Inventory

Writers:

| Writer | File | Layout 7 |
|---|---|---|
| Material evaluation | `Plugins/Materials/shaders/include/materialSurfaceWrite.hlsli` (`MaterialWriteSurfaceSample`) | Simple pixels write the guide targets and `MATERIALS_HEADER_SIMPLE_SLAB`. Complex pixels build a normal form and store it with `MaterialsEncodeSurface`. |
| Terrain region evaluation | `TerrainRegionMaterialEvaluationPasses.h`, through the same writer | Same as above. |
| Contributors (grass, hair) | `Plugins/Materials/shaders/include/materialSurfaceWrite.hlsli` | `MATERIALS_HEADER_SIMPLE_SLAB` or `MATERIALS_HEADER_DOMAIN_PIXEL`. |
| Clear | `ClearVisibilityBufferPass.h` | The header clears to 0 (background). The payload clears are gone. |
| Counter reset | `materialClassify.hlsl` `ClearMaterialCountersCS` | Thread 0 zeroes the record pool cursor. Since OP4 stage 3 the cursor's end value is read back to size the pool ([Materials_Program_Bins.md](Materials_Program_Bins.md)). |

Readers:

| Reader | File | Layout 7 |
|---|---|---|
| Deferred | `shaders/deferred.hlsl` | `FormSurfaceLoad`, a permutation per class (section 3). |
| Stochastic lighting | `shaders/host/stochastic/stochastic_surface.hlsli` | `FormSurfaceLoad`, any class, one permutation. |
| Specular IBL | `shaders/specularIBL.hlsl` | `LightingSurfaceIBL` on a `FormSurface`. |
| Ray-traced reflections | `shaders/Reflections/rayTracedReflections.hlsl` | Domain test on the header (`MaterialsHeaderIsDomain`). |
| Tile classification | `shaders/slabTileClassify.hlsl` | Classes from the header (`MaterialsClassifyHeader`). |
| Fragment loader | `shaders/Include/utilities.hlsli` `GetFragmentInfoCanonicalSurface` | Guide targets only. EON sigma is `Emissive.a`. |
| Captures | `BasicRenderer.cpp` (`surface` raw list), SARP `apps/RendererHost/FrameCapture.cpp` | The payloads are replaced by `RecordOffset`. The pool is a buffer and is not captured. |
| Pick tool | `RendererCLodInspection.cpp` | No longer reads the payloads. Decodes the header as layout 7 since stage 2b. |

Retired: `Payload0`/`Payload1` as cover storage, `SlabFuzz`, `SlabGlint`, `SlabExt`. Stage 2b removed the payload targets
from `SurfaceContract` and from SARP's producer (section 8).

## 2. Storage changes

New surface targets (`SurfaceContract.h`, `BuiltinResources.h.json`):

| Target | Format | Use |
|---|---|---|
| `RecordOffset` | R32_UInt texture | A complex pixel's record offset. Written only for complex pixels. |
| `RecordPool` | uint structured buffer. Stage 2b: `kRecordPoolWordsPerPixel` (24) words per pixel. Stage 3: content-sized, grown from the read-back cursor ([Materials_Program_Bins.md](Materials_Program_Bins.md) section 4) | The per-frame record pool. |
| `RecordCursor` | uint structured buffer, 4 words | The pool's allocation cursor, word 0. |

The module's shaders name the targets by slot (`Materials::Slot::<plane>`, since CS3d; `surfaceTargets.hlsli` lists them;
shader ids and the host's id map went in OP6b.3c). Each evaluation pass maps the slots to its classification's exports
(`Materials::Surface::<plane>` for the primary) with `NameUse`. Header bits and classes moved to `surfaceHeader.hlsli`.

**Allocation.** One atomic per wave, not the plan's per-bin prefix sum. The wave's complex lanes share a record size R:
the largest of their word bounds (`MaterialSurfaceRecordBound`). The wave takes `ceil(k/32)` blocks of 32 records. A wave
whose records do not fit stores its complex pixels as their simple projection. Per-bin prefix sums need a compile-time R,
which comes with compiled programs (stage 3).

**Cursor reset.** `ClearMaterialCountersCS` zeroes it. The reset pass now always dispatches at least one group. Since
OP6b.3c the module's shaders name the cursor and each plane by name, which the graph aliases to the host's names; since
CS3d the name is the slot (`ResourceDescriptorIndex(Materials::Slot::RecordCursor)`), which each pass maps to its export.

**Emission.** The writer folds emission at the view (N8) only when the pixel has emission. The evaluation passes declare
the closure tables for it.

**The transitional form.** Base, then a coat (a medium slab, T = sqrt(coat_color)), then a fuzz layer, as
`Layer(Weight(fuzz), Layer(Weight(coat), base))`. Glints and registered kinds are on closure 0.

**Layout 9 (OP10.4, 2026-12-18).** The header's bit 24 (`MATERIALS_HEADER_INTERIOR`, `surfaceHeader.hlsli`) marks a pixel
some of whose closures carry an Interior extension; the writer (`surfaceRecord.hlsli` `MaterialsEncodeSurface`) sets it
from the extension table, compiled only when some registered extension kind is an Interior one (the built-in `INTERIOR` is
registered in every host). Classification and lighting ignore the bit, and the record pool's sizes do not change: an
interior is one 16-byte extension unit, as every registered extension is today, so a pixel without one stores the same
words (only the version nibble moves to 9). Lighting skips Interior extensions (`surfaceLighting.hlsli`'s extension
bitmask leaves them out), so a pixel with one lights as without it. The interior passes (OP10.5, OP10.6) will read it.

**Layout 10 (OP10.6, 2026-12-18).** Header bit 25 (`MATERIALS_HEADER_SUBSURFACE`) marks a pixel with a `SUBSURFACE`
extension, set by the same writer when the kind is registered (built in, every host). Nothing reads it yet: raster shades the
local fallback from the base colour, and the path tracer finds the extension in the closure's list. The screen-space and
ray-traced subsurface passes (OP10.7, OP10.8) are its readers. Pool sizes do not change.

## 3. Lighting classes and permutations

`shaders/Include/slab/formSurface.hlsli` defines `FormSurface`. `FormSurfaceLoad` takes the header and the fragment:

- simple: one Slab closure from the guide targets, lit by `MaterialsLightingSimple`;
- small and general: the record decoded (`MaterialsDecodeSurface`), each closure's normal turned toward the view, then
  `MaterialsLightingPrepare`. Lights use `MaterialsLightingEvaluate`.

`lighting.hlsli` is generic over the surface type. With `LIGHTING_FORM_SURFACES` it uses `FormSurface`. The light loop calls
`LightingSurfaceFacesLight`, `LightingSurfaceEvaluate`, `LightingSurfaceIBL` and `LightingSurfaceEmission`.

`FORM_SURFACE_CLASS` picks the class at compile time: 2 simple, 3 small (2 closures), 4 general. Undefined means any
class, with a runtime branch.

Deferred dispatches (`DeferredShadingPass.h`, `SlabTileClassificationPasses.h`):

| Variant | Dispatch | Class |
|---|---|---|
| 0 | screen grid | any |
| 1 | complex tiles | any |
| 2 | simple tiles | simple |
| 3 | small pixel list | small, no closure extension: compiled without the extension code (D176) |
| 4 | screen grid | simple |
| 5 | general pixel list | general, 3 closures, no closure extension |
| 6 | general4 pixel list | general, 4 closures, no closure extension |
| 7 | single pixel list | small or general, 1 closure with extensions (the general surface sized for one closure; D133) |
| 8 | small extended pixel list | small, 2 closures with extensions |
| 9 | general extended pixel list | general, 3 closures with extensions |
| 10 | general4 extended pixel list | general, 4 closures with extensions |

The tile args hold 42 uints: pixel list i's at word 6 + 4i, in `slabTileClassify.hlsl`'s order (`SLAB_LIST_*`: small, general,
general4, single, subsurface, small extended, general extended, general4 extended). A list's groups are split over X and Y, since
at 3840 x 2160 one list can need 129,600 and D3D12 allows 65,535 a dimension. The pixel list buffer (`slabPixelLists.hlsli`, which
both sides use) is a header of 16 words with the lists' lengths, then five times `GeneralPixelListBase(tiles)`: the small, general,
general4, single and subsurface lists. A consumer checks its position against the length. The small, general and general4 extended
lists share the small, general4 and single lists' regions and run down from their ends, since a pixel is on one of the two. The
header's extensions bit
(`MATERIALS_HEADER_EXTENSIONS`, glints included) decides: a pixel of one closure with an extension goes to the single list
whatever its class (sized for 3 closures, such a pixel cost 3.4x in stochastic mode's deferred shading: D133), and one of
two, three or four closures with extensions to the small, general or general4 extended list. The other lists' shaders have no
extension code (Materials_Budget_Study.md section 2).

**Closure cap.** The general class and the any-class surface hold 3 closures, not the format's 4. The transitional writer
stores at most 3. A pixel with more closures than the surface holds is lit by its simple projection. The writer's form
is also sized for 3. Section 5 has the measurements behind this. Stage 3 adds a 4-closure permutation.

**Image-based light.** A split sum per closure: the closure's directional albedo times its transfer. The transfer is the
lighting terms with each present cover's τ taken at one direction: the reflection for the specular lobe, the closure's
normal for the diffuse lobe. Base closures bend their irradiance toward the bent normal. The traced reflection sample
stands for the top-interface closure (`FormSurfaceTracedClosure`).

**Stochastic.** The importance proxy is `FormSurfaceMakeGuide`, per closure. `StochasticHostSurfaceWithNormal` sets every
closure and cover normal. The prepared terms keep their view-side values, an approximation the guide tolerates.

## 4. Known differences from layout 6

- Coat darkening is 1. Layout 6 darkened the base under a coat. The normal form has no such factor.
- The sheen and coat lighting is the normal form's chain-state lighting, not layout 6's cover approximation.
- IBL transfer uses one direction per lobe (section 3).

## 5. Results

Runs: demo `StorageBench` (fixtures: six dielectric spheres; stress: a full-screen coat and fuzz panel), 2560x1600, the
statistical profiler, 30 to 40 samples. Times in ms. Baseline is the HEAD exe (layout 6) in the same session.

**Images.** The material baseline scenes against layout-6 captures (`material_image_compare.py`, first capture):

| Scene | Mode | mean_abs | tile_mean | tile_max | mean_ratio | Verdict |
|---|---|---|---|---|---|---|
| fixtures | deferred | 0.0037 | 0.0005 | 0.019 | 0.9999 | within tolerance |
| fixtures | stochastic | 0.0038 | 0.0006 | 0.055 | 0.9999 | within tolerance |
| kinds | deferred | 0.0046 | 0.0008 | 0.013 | 0.9998 | within tolerance |
| kinds | stochastic | 0.0046 | 0.0008 | 0.019 | 1.0001 | within tolerance |
| gltfext | deferred | 0.0057 | 0.0032 | 0.203 | 1.0007 | coat and sheen spheres differ |
| gltfext | stochastic | 0.0057 | 0.0032 | 0.199 | 1.0007 | the same |
| glint | deferred | 0.0032 | 0.0010 | 0.822 | 1.0001 | sparkles move; coated sphere +0.5% |
| glint | stochastic | 0.0043 | 0.0012 | 0.104 | 1.0003 | the same |

In gltfext the coated bumpy sphere is 2 to 6% brighter (coat darkening). The sheen sphere is 5 to 9% brighter. Against a
128-spp path-traced render of the same scene, the sheen sphere moves toward the reference (one cell: -27% to -22%).

**Simple pixels (fixtures).**

| Pass | Layout 6 | Layout 7 |
|---|---|---|
| deferred (deferred_vsm) | 4.036 | 3.859, 4.021 |
| material evaluation | 0.672 | 0.681 |
| tile classification | 0.073 | 0.079 |
| stochastic guide | 1.390 | 1.419 |
| stochastic select | 0.907 | 0.994 |
| stochastic shade | 0.178 | 0.196 |
| deferred (stochastic mode) | 0.504 | 0.366 |
| guide + select + shade + deferred (stochastic) | 2.979 | 2.975 |

The stochastic passes pay for the complex branch's registers (one permutation for all classes). The deferred pass in
stochastic mode gains from the simple permutation. The sum is unchanged.

**General pixels (stress, coat and fuzz on every pixel).**

| Pass | Layout 6 | Layout 7 |
|---|---|---|
| material evaluation | 1.773 | 9.859 |
| deferred (deferred_vsm) | 18.578 | 24.426 |
| deferred (stochastic mode) | 13.492 | 22.849 |
| stochastic guide | 2.597 | 21.664 |
| stochastic select | 5.539 | 6.334 |
| stochastic shade | 0.200 | 0.233 |

**What the closure cap bought.** Before it, with 4-closure surfaces: fixtures guide 3.453 and select 1.309; stress
evaluation 14.585, deferred 35.733 and guide 35.210. Two diagnostic builds of the stochastic host:

| Stochastic host | fixtures guide | fixtures select | stress guide |
|---|---|---|---|
| any class, 4 closures | 3.453 | 1.309 | 35.210 |
| any class, 3 closures | 1.456 | 0.964 | 21.047 |
| simple only (complex pixels as their projection) | 0.546 | 0.489 | 0.592 |

A simple-only stochastic host runs simple pixels in 40% of layout 6's time. Splitting stochastic lighting by class is
worth that.

**Registers.** There is no SASS capture on this machine, so register counts per class were not measured. The tables above
are the proxy: the any-class permutation's cost on simple pixels is register pressure (the simple-only build shows it).
Stage 1 measured DXIL instructions per class (Materials_Surface_Gpu.md §6).

**Where the general cost is.** The module's general lighting is about 9k DXIL instructions per light against 446 for a
simple pixel. Its loops index form arrays dynamically, which puts them in local memory. The encoder walks the tree the
same way, which is the evaluation cost.

**Bytes.** A simple pixel writes the same targets as layout 6. The retired planes were 56 B per pixel (payloads 16, fuzz
8, glint 16, extension 16). Layout 7 adds `RecordOffset` (4 B per pixel, written by complex pixels) and the pool (64 B per
pixel allocated, touched by complex pixels only). Record sizes: coat 11 words, fuzz 9, glint 9, registered kind 9, coat
and fuzz 15, coat, fuzz and glint 19.

**SARP.** Not measured. Any change to the writer re-keys every material evaluation shader. SARP's terrain Reyes material
evaluation takes about 100 s to compile, at HEAD as well (offline: 102 s at HEAD, 105 s now). A 60 s run never finishes
it, so the static import queue never drains. The sampling runs need `sarp_mo2_preprocess` (it replays the compile
manifest) first.

## 6. Open items

- SARP SaveLab census and terrain runs: after a preprocess.
- Terrain region evaluation is slow (4.5 ms in the SaveLab terrain view, before this stage). The run hung after toggling
  it off again.
- Stage 2b leaves complex-pixel evaluation at 2.2x and the guide at 2.6x layout 6 (section 8).

Closed by stage 2b (section 8): the class split, dynamic indexing, the pool size, the pick tool and the payload targets.

## 7. Where stage 3 starts

- Every writer stores layout 7, and every reader reads it through `FormSurface`.
- Records are allocated per wave with one atomic. Compiled programs give a compile-time R, which allows per-bin prefix sums.
- The closure cap is 3 (section 3). A compiled program with 4 closures needs a 4-closure general permutation.

## 8. Stage 2b: performance

**Lighting and encoder in registers.** The general lighting now works on the canonical tree (`MaterialsTree`), not the
form:

- `MaterialsTreeFromForm` finds ancestors by pointer doubling over constant node indices. Its split pass is branch-free
  bitmask work.
- `MaterialsFormFromTree` writes node arrays by select.
- `MaterialsTreeEmissionAt` loops over term slots like `MaterialsLightingPrepare`.
- `FormSurface` decodes the tree (`MaterialsDecodeTree`) and lights it directly. `FormSurfaceTracedClosure` and
  `FormSurfaceTransfer` are gone.
- The writer builds the tree directly (`MaterialSurfaceTree`: fuzz, coat, base in preorder). It never builds a form.

DXC trap: in `MaterialsEncodeTree`'s guide loop, a closure struct copy plus `continue` inside `[unroll]` left the loop
rolled in material evaluation, though not in the WARP test. Rolled, the struct went to local memory. The loop now
selects and reads fields in place. `?:` cannot select structs; use `if`.

Allocas in the DXIL (`BR_SHADER_DUMP_DIR`, then recompiled offline):

| Shader | Stage 2 | Stage 2b |
|---|---|---|
| material evaluation | 9 to 10 | 0 to 1 (the module's `[8 x i32]` cache-slot table, older than layout 7) |
| deferred, each class | general: yes | 0 |
| stochastic guide, simple and complex | yes | 0 |
| stochastic select | yes | 1 (the module's `[4 x float]` weights, older than layout 7) |

**Class split.** Stochastic select runs once per surface class (`STOCHASTIC_SURFACE_CLASS`): 1 simple (the
`FORM_SURFACE_CLASS` 2 surface), 2 up to 2 closures, 3 the same with closure extensions, 4 up to 4 closures, 5 the same with
extensions; the last two only while such pixels can exist. It splits per pixel, so the result equals one dispatch. The guide
runs class 1 alone for every pixel: a layered pixel is guided by the one-slab projection in the guide targets, which changes
only the noise. The paired ratio needs the exact guide, so with it the guide runs per class too, split per 8x8 group. `BR_STOCHASTIC_SURFACE_CLASSES=0` turns it off (`StochasticLighting::Options::surfaceClasses`).
Specular IBL draws twice the same way (`SPECULAR_IBL_CLASS` 2 and 4); each draw discards the other class's pixels and
the blend adds. DXIL size: guide 6.2k (simple) against 39k (complex) instructions, select 12k against 69k.

**Pool.** `kRecordPoolWordsPerPixel` is 24 (OD5's high budget, 96 B). Coat, fuzz, glint and a registered kind need 22.
The writer reserves the exact size (`MaterialSurfaceRecordWords`). The coat's extra basis counts only when the normals
differ by more than the encoder's test plus a margin. A screen of coat, fuzz and glint now stores its records.

**Cleanups.** The pick tool decodes layout 7 (`CLodPixelPick`): cover count, extra bases, lighting class, kinds and cover
flags. `Payload0`/`Payload1` are gone from `SurfaceContract`, the built-in resources, the PSO aliases and SARP's
producer (`ProducerCore.cpp`). SARP's public `RenderModuleAPI.h` keeps the macros, marked retired.

**Results.** Same bench as section 5. Layout 6, stage 2 and stage 2b ran in one session; stage 2b is the warm rerun.

| Pass | Layout 6 | Stage 2 | Stage 2b | 2b, split off |
|---|---|---|---|---|
| fixtures: deferred (deferred_vsm) | 4.131 | 3.828 | 3.866 | 3.788 |
| fixtures: evaluation | 0.683 | 0.677 | 0.673 | 0.674 |
| fixtures: deferred (stochastic) | 0.500 | 0.358 | 0.357 | 0.357 |
| fixtures: guide | 1.389 | 1.421 | 0.802 | 1.147 |
| fixtures: select | 0.894 | 0.979 | 0.546 | 0.811 |
| fixtures: shade | 0.167 | 0.179 | 0.182 | 0.184 |
| stress: evaluation | 1.765 | 9.710 | 3.944 | 3.826 |
| stress: deferred (deferred_vsm) | 18.356 | 24.109 | 8.963 | 8.846 |
| stress: deferred (stochastic) | 13.314 | 22.959 | 7.976 | 7.995 |
| stress: guide | 2.527 | 21.721 | 6.604 | 6.430 |
| stress: select | 5.505 | 6.127 | 3.102 | 3.106 |
| stress: shade | 0.172 | 0.187 | 0.206 | 0.216 |

Simple pixels: every pass is at or below layout 6. Guide plus select is 1.35 ms against 2.28. Complex pixels: deferred
and select are about half of layout 6. Evaluation plus all lighting passes: deferred_vsm 12.9 ms against 20.1, stochastic
21.9 against 23.3. The split costs nothing on a screen of complex pixels.

Two passes stay above 1.3x on complex pixels:

- Evaluation, 2.2x (+2.2 ms). Layout 6 wrote 24 B of planes per coat and fuzz pixel. Layout 7 writes a 15-word record
  (60 B), `RecordOffset` and a per-wave pool atomic. The encoder also computes the per-closure guide values that layout 6
  never stored. The extra bytes are about 0.4 ms at this resolution; the rest is the encoder's arithmetic.
- Guide, 2.6x (+4.1 ms). It lights three closures with chain-state transmission per light. Layout 6 lit one cover
  approximation (section 4).

Both are the cost of the normal form's lighting, not of local memory.

**Images.** The material baseline scenes against the stage 2 captures (`demo_s2`): means within 0.1%. The largest tile
differences are VSM penumbra noise, the same as between two stage 2 captures. The glint scene's deferred view differs by
mean_abs 0.008 (sparkles).

## 9. SARP validation

Stages 2 and 2b on SARP SaveLab, 2026-12-09, with the deployed host (built 16:16, preprocessed 16:28). Ten launches,
each under 60 s. Times are GPU ms from the statistical profiler (25 to 30 samples per row).

### Method

- Scene: MO2 profile `SaveLab`, radius 20, fov 70, 1711x1048, grass off. Two poses, both at
  `--pos -17514.22,8938.78,3701.70 --yaw 82.319`:
  - **OP0 pose**: pitch -16.536 (the census pose; mountains over a valley floor).
  - **Terrain pose**: pitch -50. Terrain is 54.9% of the frame. No sky.
- Modes: stochastic (`SARP_STOCHASTIC_LIGHTING=1`, `SARP_RT_PATH_TRACING=0`), raster deferred and the path tracer.
- Driver: `sarp_val.py` on `scripts/sarp_control.py`, with `scripts\sarp_mo2_scene_benchmark.cmd`. It waits for
  `static_index_ready` 1 and zero pending placements, CLod requests, shader compile tasks and snapshots for 2 s. Then it
  runs a step list: `frame.capture` (with `SARP_FRAME_CAPTURE_LIT=1`), `profile.run`, `settings.set`.
- Captures are checked by `analyze.py`: header values and layout version, lighting classes by pixel count, terrain share
  (family 2 in the identity record's word 5), record offsets of complex pixels, and NaN, Inf, negative, black and
  outlier 16x16 tiles in the lit HDR target.
- The scripts are in the session scratchpad (`op4v\`). They are temporary.

### Traps

- **Raster without stochastic lighting removes the device** (DXGI_ERROR_DEVICE_HUNG a few seconds after the first frame).
  This is the known VSM culling hang, older than this work. Raster deferred was measured by starting stochastic, then
  setting `enableShadows` false and then `enableStochasticLighting` false over the control pipe.
- **The profiler stalls when a configured pass leaves the graph.** The pass's statistics stay registered with an old
  sample serial. Every later sample then fails the serial check and is dropped silently. A run never ends. This happens
  after turning off stochastic lighting with the stochastic passes configured, and after turning off
  `enableTerrainRegionMaterialEvaluation` with its pass configured. Frames keep coming (64 per second after the region
  toggle), so the renderer does not hang. This explains the earlier report that the run "hung" after toggling the region
  pass off. Configure only passes that exist after every toggle in the launch.
- The first launch after the preprocess was not ready within 42 s (pipe after 20 s, 23,580 placements still pending, 930
  throttled assets, shader compile tasks 0 at every poll). Its shader store absorbed 82 variants (dependency check from
  `materialClassify.hlsl`) and compiled 4 inside an 8.2 s pipeline build. Every later launch was ready at 7 to 12 s.

### Warm loads

| Launch | Mode | Ready (s from launch) | Shader compile tasks seen | Store at start |
|---|---|---|---|---|
| 1 (first after preprocess) | stochastic | not within 42 | 0 | 60 hits, 82 absorbed, 4 compiled |
| 2 | stochastic | 12.4 | 0 | 202 hits |
| 3 | raster deferred | device removed (VSM hang) | 0 | |
| 4-6 | stochastic, then toggles | 8.0, 7.1, 7.4 | 0 | 202 hits |
| 7 | path tracer | 7.3 | 1 | 109 hits, 12 absorbed |
| 8 | stochastic, terrain pose | 7.2 | 0 | 202 hits |
| 9 | stochastic | 7.4 | 0 | 202 hits |
| 10 | stochastic, `BR_STOCHASTIC_SURFACE_CLASSES=0` | 11.8 | 0 | 2 absorbed |

The terrain Reyes evaluation variant that took about 100 s to compile in stage 2 is a store hit now. No shader compile
blocks readiness. Toggles compile what the preprocess does not warm: turning shadows off compiled 3 variants and stalled
the frame 11.7 s in `DeferredShadingPass` the first time (a store hit afterwards). The region pass's variants were
absorbed from the store with no stall.

### Surface storage

| Capture | Covered px | Headers | Classes | Terrain of covered | Complex px |
|---|---|---|---|---|---|
| OP0 pose, stochastic | 1,336,452 (74.5%) | one: `0x80011017` | simple 100% | 47.5% | 0 |
| OP0 pose, raster deferred | 1,336,985 (74.6%) | one: `0x80011017` | simple 100% | 47.5% | 0 |
| Terrain pose, region pass off | 1,793,128 (100%) | one: `0x80011017` | simple 100% | 54.9% | 0 |
| Terrain pose, region pass on | 1,793,128 (100%) | one: `0x80011017` | simple 100% | 54.9% | 0 |

- `0x80011017` is `MATERIALS_HEADER_SIMPLE_SLAB`: layout 7, one closure, simple, slab, written. No header of another
  layout, no covered pixel with header 0 and no uncovered pixel with a header.
- The terrain region writer stores the same header as the main bins.
- SaveLab has no small or general pixels, so `RecordOffset` and the pool are not written. The pool cursor is not captured,
  so overflow is not visible. With no complex pixels it is zero by construction.
- Bytes written per covered pixel: the guide targets, motion, identity and header, 40 B, plus the 32 B identity records
  (0.070 unique per covered pixel, about 2.2 B). About 42 B in all (OP0: 43.8 B, with 0.119 records per covered pixel).
  Record bytes per covered pixel: 0.
- **Pool memory.** The pool is sized for the screen, not the content: 24 words per pixel, 172 MB at 1711x1048
  (393 MB at 2560x1600). SaveLab touches none of it. OD4 meant the pool to follow the screen's content; a budget from the
  previous frame's cursor, or a smaller default, would return this memory. Resolved in OP4 stage 3: the pool follows the
  read-back cursor and starts at 64 KiB ([Materials_Program_Bins.md](Materials_Program_Bins.md) section 4).
- The OP0 census reported 31% coverage at this pose and missing near terrain. Every capture today covers 74.5%, with near
  terrain present.

### Images

- No NaN, Inf or negative values in the lit HDR or upscaled targets. No all-black or outlier 16x16 tiles. 196 to 785 black
  covered pixels per capture; layout 6 captures from the stage 2 run have 463 to 1,261.
- Stochastic against the path tracer at the OP0 pose, mean luma: sky rows 1.000, middle rows 1.016, lower rows 1.098, the
  whole frame 1.020. The path tracer's geometry differs (some mountain meshes and rocks are not the same), so a per-pixel
  comparison means little. The lower band includes those meshes.
- Terrain pose, region pass on against off: terrain pixels are 14% brighter in the lit target with the region pass;
  other pixels 1.7%. Base colour agrees (mean difference under 0.006). Per-pixel normals differ a lot (mean |d| about 0.3
  per channel against 0.08 elsewhere) though their means agree: the terrain's high-frequency normal detail is sampled
  differently by the two paths. No layout 6 capture with the region pass exists, so whether this is new is open.

### Timings at the OP0 pose (stochastic)

| Pass | OP0 baseline (2026-12-08) | Layout 6, stage 2 session (4 runs) | Layout 7, stage 2b (launches 2, 6, 9) | Stage 2b, split off (launch 10) |
|---|---|---|---|---|
| BuildPixelList | 0.051-0.057 | 0.049-0.050 | 0.055-0.063 | 0.055 |
| EvaluateMaterialGroups | 1.021-1.040 | 0.982-1.002 | 0.980-1.058 | 1.007-1.011 |
| SlabTileClassify | about 0.04 | 0.033-0.036 | 0.036-0.040 | 0.039-0.040 |
| DeferredShading | 0.278-0.279 | 0.267-0.275 | 0.206-0.215 | 0.214-0.215 |
| Stochastic guide | 0.66-0.67 | 0.655-0.662 | 0.375-0.391 | 0.557-0.562 |
| Stochastic select | 0.43-0.45 | 0.446-0.461 | 0.283-0.291 | 0.399-0.402 |
| Stochastic trace | 0.27 | 0.243-0.255 | 0.256-0.261 | 0.250-0.252 |
| Stochastic shade | 0.08 | 0.085-0.093 | 0.086-0.091 | 0.091-0.092 |
| Denoise temporal | 0.542 | 0.557-0.585 | 0.663-0.675 | 0.669-0.672 |
| Denoise spatial | 0.375 | 0.381-0.392 | 0.389-0.431 | 0.422-0.426 |

- **Gate met.** Evaluation is within the launch-to-launch drift (launch 9: 0.980-1.001; launch 2: 1.035-1.058).
  Deferred is 22% faster (the simple permutation). Guide and select are 41% and 37% faster (the class split; without it,
  15% and 12% faster). Guide, select, deferred and the denoisers together: 1.99 ms against 2.36 for layout 6.
- **Denoise temporal is 0.1 ms (17%) above the layout 6 runs.** The denoiser and its inputs did not change in stages 2
  and 2b, and turning the class split off does not move it. The scene at the pose has more statics resident than in
  the stage 2 session's captures (620k object pixels against 323k), which may account for it. Not attributed to
  materials; open.
- Raster deferred (shadows off; no earlier baseline): evaluation 1.034-1.057, deferred 0.334-0.341, tile classification
  0.041-0.042. The path tracer: `PathTracePass` 11.38.

### Terrain baseline for OP7 (terrain pose, stochastic)

The region pass is off by default in SARP. It is turned on with `enableTerrainRegionMaterialEvaluation` (no compile
stall). One launch: off, then on twice.

| Pass | Region pass off | Region pass on (two runs) |
|---|---|---|
| EvaluateTerrainRegionMaterialGroups | - | 3.113 / 3.092 |
| EvaluateMaterialGroups | 1.220 | 0.496 / 0.496 |
| Region + main evaluation | 1.220 | 3.609 / 3.588 |
| BuildPixelList | 0.071 | 0.069 / 0.065 |
| SlabTileClassify | 0.039 | 0.038 / 0.038 |
| DeferredShading | 0.250 | 0.250 / 0.248 |
| Stochastic guide / select | 0.465 / 0.366 | 0.456 / 0.360, 0.456 / 0.357 |
| Stochastic trace / shade | 0.308 / 0.112 | 0.301 / 0.115, 0.300 / 0.112 |
| Denoise temporal / spatial | 0.859 / 0.594 | 0.854 / 0.590, 0.851 / 0.594 |

- 985,000 terrain pixels. In the main bins they cost about 0.72 ms (0.73 ns per pixel). The region pass costs 3.1 ms
  (3.1 ns per pixel), 4.3 times as much.
- The 4.5 ms reported before was a layout 6 run at the same pose whose capture had 1.49 million terrain pixels (83%; fewer
  statics resident). That is 3.0 ns per pixel: the region pass's cost per pixel did not change with layout 7.
- This is the "Blended-terrain scene" stand-in of Materials_Overhaul_Storage.md §3: terrain above 50% of the frame and the
  region pass non-zero. OP7's budget compares against the "on" column.
