# Materials overhaul: the renderer on storage layout 7 (OP4 stage 2)

This stage moves the renderer from storage layout 6 to layout 7 (Materials_Storage_Layout.md). The module's GPU code for
layout 7 came in stage 1 (Materials_Surface_Gpu.md). Here the writers store it and the lighting passes read it.

## 1. Inventory

Writers:

| Writer | File | Layout 7 |
|---|---|---|
| Material evaluation | `Plugins/Materials/shaders/include/materialSurfaceWrite.hlsli` (`MaterialWriteSurfaceSample`) | Simple pixels write the guide targets and `MATERIALS_HEADER_SIMPLE_SLAB`. Complex pixels build a normal form and store it with `MaterialsEncodeSurface`. |
| Terrain region evaluation | `TerrainRegionMaterialEvaluationPasses.h`, through the same writer | Same as above. |
| Contributors (grass, hair) | `shaders/Include/slab/surfaceContributor.hlsli` | `MATERIALS_HEADER_SIMPLE_SLAB` or `MATERIALS_HEADER_DOMAIN_PIXEL`. |
| Clear | `ClearVisibilityBufferPass.h` | The header clears to 0 (background). The payload clears are gone. |
| Counter reset | `materialClassify.hlsl` `ClearMaterialCountersCS` | Thread 0 zeroes the record pool cursor. |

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
| Pick tool | `RendererCLodInspection.cpp` | No longer reads the payloads. It still decodes the header as layout 6 (open item). |

Retired: `Payload0`/`Payload1` as cover storage, `SlabFuzz`, `SlabGlint`, `SlabExt`. The payload targets still exist with no
uses. Their removal is left to the stage that drops them from `SurfaceContract`.

## 2. Storage changes

New surface targets (`SurfaceContract.h`, `BuiltinResources.h.json`):

| Target | Format | Use |
|---|---|---|
| `RecordOffset` | R32_UInt texture | A complex pixel's record offset. Written only for complex pixels. |
| `RecordPool` | uint structured buffer, `kRecordPoolWordsPerPixel` (16) words per pixel | The per-frame record pool. |
| `RecordCursor` | uint structured buffer, 4 words | The pool's allocation cursor, word 0. |

Shader ids for the targets are in `Plugins/Materials/shaders/include/surfaceTargets.hlsli`. Header bits and classes moved
to `surfaceHeader.hlsli`. The host maps ids in `shaders/host/materials/materials_surface.hlsli`.

**Allocation.** One atomic per wave, not the plan's per-bin prefix sum. The wave's complex lanes share a record size R:
the largest of their word bounds (`MaterialSurfaceRecordBound`). The wave takes `ceil(k/32)` blocks of 32 records. A wave
whose records do not fit stores its complex pixels as their simple projection. Per-bin prefix sums need a compile-time R,
which comes with compiled programs (stage 3).

**Cursor reset.** `ClearMaterialCountersCS` zeroes it. The reset pass now always dispatches at least one group. The
reset names the cursor through `MaterialsHostSurfaceRecordCursor`, not `MaterialsHostSurfaceTarget`. The pipeline's slot
scan follows calls, and the switch in `MaterialsHostSurfaceTarget` names every target.

**Emission.** The writer folds emission at the view (N8) only when the pixel has emission. The evaluation passes declare
the closure tables for it.

**The transitional form.** Base, then a coat (a medium slab, T = sqrt(coat_color)), then a fuzz layer, as
`Layer(Weight(fuzz), Layer(Weight(coat), base))`. Glints and registered kinds are on closure 0.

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
| 3 | small pixel list | small |
| 4 | screen grid | simple |
| 5 | general pixel list | general |

The tile args hold 14 uints: small pixels at word 6, general pixels at word 10 (byte 40). The pixel list is twice
`GeneralPixelListBase(tiles)`: the small list, then the general list.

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
- Split stochastic lighting by class (a simple permutation and a complex one). Section 5 measures the gain.
- The general class's lighting and the encoder: dynamic indexing into local memory.
- A pixel of coat, fuzz and glint needs 19 words; the pool holds 16 per pixel. A screen of them stores the simple
  projection. Size the pool from the census, or give glints their own words.
- The pick tool still decodes the header as layout 6.
- The payload targets have no uses and can be removed from `SurfaceContract`.
- Terrain region evaluation is slow (4.5 ms in the SaveLab terrain view, before this stage). The run hung after toggling
  it off again.

## 7. Where stage 3 starts

- Every writer stores layout 7, and every reader reads it through `FormSurface`.
- Records are allocated per wave with one atomic. Compiled programs give a compile-time R, which allows per-bin prefix sums.
- The closure cap is 3 (section 3). A compiled program with 4 closures needs a 4-closure general permutation.
