# Materials overhaul OP5: the cutover, in stages

OP5 of [Materials_Overhaul_Plan.md](Materials_Overhaul_Plan.md) (§11 row OP5, §2 "Deleted", §14, §17). OP4 left compiled
programs running in their own visibility-buffer bins, bound by name through a demo command
([Materials_Program_Bins.md](Materials_Program_Bins.md)). Everything else still renders through the old evaluation:
`materialInputs.hlsli` fills a `MaterialInputs` from `MaterialInfo` rows, and the transitional writer
(`materialSurfaceWrite.hlsli`) stores it as layout 7. Forward/AVBOIT, ray-traced reflections and the path tracer light the
old `SlabSurface` (`slabLighting.hlsli`) built from `MaterialInputs`.

OP5 moves every consumer onto programs and then deletes the old path. Each stage below can be finished, tested and
committed alone. Between stages the renderer works: content renders through the old path, the program path, or both,
until stage 14 deletes the old one.

Status per stage is the last column. The plan's §17 row "OP5 (cutover)" says which stage is done.

## 1. What uses the old evaluation today

| Consumer | Entry | Reads | Lights with |
|---|---|---|---|
| Visibility bins (deferred, stochastic, IBL) | `materialEvaluation.hlsli` → `MaterialWriteSurfaceSample` | `MaterialInputs` per compile-flag variant | `FormSurface` (layout 7) |
| Terrain region evaluation | `TerrainRegionMaterialEvaluationPasses.h`, `terrainMaterial.hlsli` | `MaterialInputs` via `TerrainSurfaceToMaterialInputs` | `FormSurface` |
| Reyes and voxel CLod evaluation | `clodResolveCommon.hlsli`, `clodResolveVoxel.hlsli` | `MaterialInputs` | `FormSurface` |
| Forward / AVBOIT | `clodHostForwardSurface.hlsli` `LoadAVBOITShadingSample` | `MaterialInputs` from `MaterialInfo[rasterMaterial]` | `SlabSurface` (`slabLighting.hlsli`) |
| RT reflections shade | `rayTracedReflectionShade.hlsl` | all-features resolve, `MaterialInputs` | `SlabSurface` |
| Path tracer closest hit | `pathTracingHit.hlsli` `CLodResolvePathHit`, `pathTrace.lib.hlsl` | all-features `ClodEvaluateMaterial` | `SlabSurface`, `pathTracingBsdf.hlsli` |
| Inline ray alpha tests (6 consumers) | `clodHostRayMaterial.hlsli` `ClodHostRayAlphaTransparent` | `MaterialInfo` (class 1 coverage) | - |
| Raster alpha test and geometry variants | CLod raster bins keyed by `MaterialCompileFlags` | `MaterialInfo` | - |
| Contributors | grass and hair through `surfaceContributor.hlsli` | their own data | `FormSurface` |

Importers (glTF, USD, NIF, SARP's `AssetBridge` and `MaterialBridge`) all produce a `MaterialDescription`, which
`Material` turns into `MaterialInfo`, `OpenPBRMaterialInfo`, `MaterialEvalInfo`, a slab row and `MaterialCompileFlags`.
`MaterialDescriptionLowering.cpp` also lowers it to a `SlabGraph` for the template registry and reports.

## 2. Decisions

| # | Decision | Why |
|---|---|---|
| C1 | Content reaches programs through one library function, `br_openpbr_surface` (SlabCore `MaterialLibrary.h`), called with the description's values. BasicRenderer's converter (`MaterialDescriptionGraph.cpp`) fills its arguments. | OD10: `MaterialDescription` becomes an argument struct. One function makes every description a member of one coalescing family. |
| C2 | The library function is C++ (the builder API), not a MaterialX document. | The renderer and SARP's preprocessor do not link MaterialX (OD14). OP9's MaterialX-authored library functions can call the same builder. |
| C3 | The function follows the specifications where the old GPU path did not: glTF's normal `scale` and occlusion `strength` apply. | Principle 5 (no backwards compatibility). The difference shows only where scale or strength is not 1 and is attributed in stage 2's image check. |
| C4 | A description the function does not cover yet keeps the old path, with a named reason. Stage 4 removes the reasons. | Keeps content rendering between stages without an adapter. |
| C5 | Terrain stays on its own evaluation until OP7 ("terrain as a program"). Stage 13 moves it off `MaterialInputs` onto a terrain-private struct that writes through the layout-7 encoder. | Terrain as a program needs field contexts, layer-weight views and texture arrays by layer, which are OP7's. Moves §2's "terrain's parallel evaluation" row from OP5 to OP7. |
| C6 | Forward/AVBOIT runs each blended program's kernel in its own raster pipeline, keyed by program. | Plan §5.3. Blended materials are few, so the pipeline count stays small. |
| C7 | The path tracer samples the normal form: pick a closure by its directional albedo times its chain transmission, sample its lobe, weight by the whole form's pdf. | The form has any number of closures; the old sampler knew base, coat and fuzz only. |
| C8 | Programs become the default for the visibility bins at stage 2's gate, before forward, reflections and the path tracer move. | The bins are most pixels and already run programs. Other consumers keep the old evaluation until their stage. |
| C9 | Parallax and object-space stochastic triplanar sampling become custom nodes with HLSL in the module and CPU twins. | Parallax is iterative (no loops in graphs, language reference §3). Both need the host's view vector or object frame. |

## 3. Stages

Gates use the plan's tiers (§10). "Image check" means the material baseline scenes
(`Scripting/Scenarios/Materials/MaterialBaselines.cs`: fixtures, gltfext, glint, kinds) compared with
`material_image_compare.py` against captures of the stage before. Timings come from the statistical profiler.

| # | Stage | Work | Gate | Status |
|---|---|---|---|---|
| 1 | Library function | `br_openpbr_surface` and its family spec in SlabCore; `MaterialDescriptionGraph` in BasicRenderer: description → graph, with gaps for what the function does not cover (height, object triplanar, registered kinds, terrain, extra texture roles). Vertex colour as stream `color0` (default white), glints as `br_slab`'s glint inputs, UV transforms as affine coordinates in MaterialX space. No render change. | T1: the function's closures, weights, coverage, emission and occlusion equal the old lowering's (`LowerMaterialDescription`) over an importer-shaped corpus; UV transform, normal decode and channel swizzles against the GPU formulas; family members coalesce; every corpus program generates HLSL; program count reported. | Done 2026-12-09 |
| 2 | Content binding | `MaterialManager` lowers every covered description through stage 1 on the acceptance domain, compiles it, dedupes by program hash and binds by material row (not by name). Spans resolve real textures (bindless SRV, sampler, streaming id). Option `BR_MATERIAL_PROGRAMS`, on by default at the gate. | Image check program-on against program-off within tolerance, differences attributed (C3, sRGB decode after filtering). Fixtures and stress timings: evaluation and lighting no worse than the fixed path. Bin count and steps under 64 pixels reported. Warm rerun compiles nothing. | |
| 3 | Program host gaps | Glints (`MATERIALS_HOST_GLINT_WORDS`). GPU record encoder for registered kinds (`mix3_kinds.mtlx`). Per-frame and per-instance dynamic records and `time`/`frame`. Texture streaming feedback per span role (findings item 11). Reyes and voxel evaluation variants honour bindings. Unbind, program reference counts, bin reclamation. Tiles mode 4-closure class. | WARP: kind encoder round trip, dynamic-record fixture. In-app: glint and kinds scenes through programs within tolerance; an animated UV fixture; streaming requests equal program-on and off on a streaming scene; unbind returns the bin. | |
| 4 | Library coverage | Custom nodes `br_parallax_uv` and `br_object_triplanar` (C9), height from base alpha, vertex alpha, registered kinds through their schemas. Stage 1's gaps go away except terrain. | T1/T2 for the custom nodes against their twins. Image check on parallax and triplanar content. Zero non-terrain materials on the old path in the demo scenes; the SARP SaveLab census is run by the main session. | |
| 5 | Proxy and coalescing | An always-compiled constant-slab proxy program replaces "old variant bin until ready". Coalescing by family (maximal program, 8,192-pixel threshold, layouts nesting). | Cold start: no frame waits on a compile; proxies visible, then replaced. Coalesced against uncoalesced images equal where neutral inputs are exact identities. Bin count before and after on SaveLab-like content. | |
| 6 | Forward / AVBOIT | Blended programs' kernels in forward raster pipelines (C6), register output, lit by `FormSurface` lighting; AVBOIT transmittance from the root's U. | T3 transparent fixtures in forward against deferred of the same surface; AVBOIT scenes image check; forward pass timing. | |
| 7 | Ray-traced reflections | Hit records go through classification into program bins (ray-cone gradients), store layout 7 in a hit-surface buffer, and are lit by `FormSurface`. | Reflections of the fixture spheres against the old shade within tolerance; reflection pass timings. | |
| 8 | Path tracer sampling | Normal-form BSDF evaluation and sampling (C7) in the path tracer, fed from the existing all-features hit converted to a form. | Furnace and reciprocity tests on WARP; path tracer against raster on the fixtures (T3); PT accumulation over two runs. | |
| 9 | Path tracer programs | Hit group per program, `HitObject::SetShaderTableIndex` after the cluster's program lookup, `MaybeReorderThread` on the program, proxy hit group; state object rebuilt in the background when programs change (findings item 16). | `SetShaderTableIndex` on hardware; all fixtures in PT against raster; PT frame time against stage 8. | |
| 10 | Coverage and variant keys from programs | Inline ray alpha tests and raster alpha tests read a per-material coverage row derived from the program (classes 0 and 1; others take the class 1 projection until OP6, counted). Raster and geometry variant keys (UV sets, vertex colour, alpha test, two-sided) from program metadata. Streaming requests from spans. | Shadows, stochastic visibility and RT visibility on alpha-tested content unchanged (image check); no consumer reads `MaterialInfo` for coverage. | |
| 11 | Contributors | Grass registers a program and calls the kernel with its own fetch (plan §5.3). | Grass images within tolerance; grass pass timing. | |
| 12 | Hair contributor | Hair's surface write through the kernel. | Hair scene within tolerance. Needs the hair session's files (see §4). | |
| 13 | Terrain off `MaterialInputs` | C5: a terrain-private surface struct written through the encoder; no `MaterialInputs`. | Terrain region on/off images equal to stage 12; region pass timing. | |
| 14 | Delete the old path | Delete `materialInputs.hlsli` and `MaterialInputs`, `materialSurfaceWrite.hlsli`, `MaterialInfo`/`OpenPBRMaterialInfo`/`MaterialEvalInfo` rows, `MaterialCompileFlags` and `PSO_*` material defines, templates (`ProgramTemplate`, `slabTemplates.hlsli`, `SlabProgramRegistry`), the SlabGraph lowering, `slabLighting.hlsli`'s `SlabSurface`. Compile-flag slots become program slots. SARP's `AssetBridge` compile-flag evaluation goes in the same commit. | The OP5 gate: T3 all fixtures in all consumers; raster against path tracer; T4 (SARP SaveLab, main session) green with the performance gates; warm load compiles nothing. | |

## 4. For the owner

- **Hair (stage 12).** Hair's surface writer is in `Plugins/Hair` and `shaders/host/hair/`, which the concurrent hair
  session owns. Stage 12 waits until that session can take the change or hands the files over. Stages 13 and 14 can run
  before it only if hair keeps its own writer through the deletion (it writes layout 7 directly and does not use
  `MaterialInputs`, so it can).
- **Terrain (C5)** changes the plan: §2's "terrain's parallel evaluation and overwrite path" is deleted in OP7, not OP5.
- **Spec-correct differences (C3).** glTF assets with normal scale or occlusion strength other than 1 change look at
  stage 2.

## 5. Stage records

### Stage 1: the library function (done 2026-12-09)

What landed:

- `SlabCore/MaterialLibrary.h`, `src/MaterialLibrary.cpp`: `br_openpbr_surface` (version 1), built with the builder
  as a graph function and called once with the material's values. `OpenPBRSurfaceFamily()` is its family spec: eleven
  optional texture slots (base colour, metalness, roughness, emission, opacity, three coat, three fuzz).
- `src/Integrations/Materials/MaterialDescriptionGraph.h/.cpp` (BasicRenderer): `BuildMaterialDescriptionGraph` reads
  a description the way `LowerMaterialDescription` does and fills the function's arguments. It returns the graph, the
  arguments, a file-to-asset map and gap bits (`DescriptionGraphGap`).
- Two compiler fixes in `MaterialCompiler.cpp`, found by the family test (see §6).
- Tests: `MaterialLibraryTests` (SlabCore) and `MaterialDescriptionGraphTests` (BasicRenderer).
- Nothing renders differently. No consumer calls the converter yet; stage 2 does.

Gate results (CPU only, no timings):

- `MaterialLibraryTests`: 10 structural variants compile, pass `CheckEquivalence` (exact and at block precision) and
  generate HLSL. Optional textures coalesce in one family; the full member is the maximal program. Masked base-colour
  alpha under a rotated UV transform is coverage class 1. UV transform, normal decode (seven cases) and occlusion
  strength match formulas written in the test.
- `MaterialDescriptionGraphTests`: an importer-shaped corpus of 10 descriptions and 150 seeded random ones. Each
  converts, compiles, passes `CheckEquivalence`, generates HLSL, and its reference normal form equals the old
  lowering's closure by closure (parameters, weights with coverage, crossings, splits) to 1e-7. Corpus: 10 materials,
  9 programs, 9 families. Sweep: 148 programs, 146 families (random channels and colour spaces make most of them
  distinct structures); coverage classes 71 opaque, 59 class 1, 20 class 2.
- All 32 CPU `Slab*`/`Material*` tests and the 9 `Materials(Codegen|Surface)` GPU tests pass.

## 6. Stage 1 detail

Decisions taken in stage 1:

- **Absent slots read a canonical binding.** An absent texture reads UV set 0 with the glTF packing (metalness blue,
  roughness green, sheen roughness alpha, other scalars red; colour slots sRGB). Channels and colour space are
  structure, so a member whose bound slots differ from that is its own family. glTF content lands in one family.
- **Coat transmittance uses `power(x, 0.5)`.** The standard library has no colour `sqrt`. Equal for x ≥ 0.
- **Fuzz colour is clamped** after the texel multiply, as the lowering does.
- **F90 is left unconnected**, so the simple pixel stays available; storage then stores saturate(50 F0), the lowering's
  rule.

Differences from the old path, on purpose:

| What | Old | New | Why |
|---|---|---|---|
| Normal scale | ignored on the GPU | glTF `scale` scales x and y | C3 |
| Occlusion strength | the texel on the GPU (strength ignored); texel × strength in the lowering | 1 + strength (texel − 1) | C3, glTF's definition |
| Base-colour alpha for coverage | the lowering read the slot's first channel when the slot names channels (USD, `MaterialBridge`: {0, 1, 2, 3}) | the texel's alpha (channel 3, or the slot's fourth) | the GPU path read alpha; the lowering's rule was a bug |
| Vertex colour | multiplied on the GPU, absent from the lowering | stream `color0`, default white | matches the GPU path |

Compiler fixes:

- The maximal program's `presentMask` listed every input the spec names. A function variant that leaves some out (no
  coat) then had a maximal program unequal to its full member. It now lists the inputs the function has.
- A placeholder texture's neutral flag was part of the node structure. The maximal program's node order, and so its role
  numbering, then depended on which textures the member that built it bound, and members got different family ids. The
  flag is now binding data only.

Gaps (C4): height map or height from base alpha, object triplanar, a registered extension kind, SARP terrain, and
additional texture roles. An unknown extension kind is covered: it renders as its base, as the lowering does. Vertex
alpha is listed for stage 4, but nothing reads `brniflyVertexAlpha` today.

Open for stage 2:

- **F90 in the reference.** `br_slab`'s default F90 is 1, and the reference uses it; storage derives saturate(50 F0)
  for an unconnected F90. They differ only where F0 < 0.02 (for example specular weight 0). Either the reference
  derives it too or the default changes. `MaterialDescriptionGraphTests` compares the derived value.
- **Emission select.** The converter picks the legacy emissive or OpenPBR's luminance once per material, as the lowering
  does. The old GPU path decided per pixel. Attribute in the image check.
- **sRGB decode after filtering.** The program decodes the filtered texel; the old path's sRGB views decode before.
- **Tangent frame.** A mesh without tangents gives the program no `Tworld`; the host needs a cotangent-frame fallback
  before normal-mapped content without tangents can move.
- **Texture identity.** Files are named by asset path, else source path, else `asset:<address>`. Stage 2 binds by
  material row through the `textures` map.
