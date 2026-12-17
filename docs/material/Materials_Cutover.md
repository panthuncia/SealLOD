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
| Terrain region evaluation | `TerrainRegionMaterialEvaluationPasses.h`, `terrainMaterial.hlsli` | `TerrainSurface`, its own (stage 13) | `FormSurface` |
| Reyes and voxel CLod evaluation | `clodResolveCommon.hlsli`, `clodResolveVoxel.hlsli` | `MaterialInputs` | `FormSurface` |
| Forward / AVBOIT | `clodHostForwardSurface.hlsli` `LoadAVBOITShadingSample` | `MaterialInputs` from `MaterialInfo[rasterMaterial]` | `SlabSurface` (`slabLighting.hlsli`) |
| RT reflections shade | `rayTracedReflectionShade.hlsl` | all-features resolve, `MaterialInputs` | `SlabSurface` |
| Path tracer closest hit | `pathTracingHit.hlsli` `CLodResolvePathHit`, `pathTrace.lib.hlsl` | all-features `ClodEvaluateMaterial` | `SlabSurface`, `pathTracingBsdf.hlsli` |
| Inline ray alpha tests (6 consumers) | `clodHostRayMaterial.hlsli` `ClodHostRayAlphaTransparent` | `MaterialInfo` (class 1 coverage) | - |
| Raster alpha test and geometry variants | CLod raster bins keyed by `MaterialRasterFlags` (`RasterBucketFlags.h`; corrected 2026-12-11, not compile flags) | `MaterialInfo` | - |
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
| 2 | Content binding | `MaterialManager` lowers every covered description through stage 1 on the acceptance domain, compiles it, dedupes by program hash and binds by material row (not by name). Spans resolve real textures (bindless SRV, sampler, streaming id). Option `BR_MATERIAL_PROGRAMS`, on by default at the gate. | Image check program-on against program-off within tolerance, differences attributed (C3, sRGB decode after filtering). Fixtures and stress timings: evaluation and lighting no worse than the fixed path. Bin count and steps under 64 pixels reported. Warm rerun compiles nothing. | Done 2026-12-09 with 2b-2e and their SARP checks (§5). Fixtures lighting 3-8% slower; SaveLab flat |
| 3 | Program host gaps | Glints (`MATERIALS_HOST_GLINT_WORDS`). GPU record encoder for registered kinds (`mix3_kinds.mtlx`). Per-frame and per-instance dynamic records and `time`/`frame`. Texture streaming feedback per span role (findings item 11). Reyes and voxel evaluation variants honour bindings. Unbind, program reference counts, bin reclamation. Tiles mode 4-closure class. | WARP: kind encoder round trip, dynamic-record fixture. In-app: glint and kinds scenes through programs within tolerance; an animated UV fixture; streaming requests equal program-on and off on a streaming scene; unbind returns the bin. | Done 2026-12-10 (3a-3g below). The Reyes and voxel image checks moved to stage 4. |
| 3a | Unbind and bin reclamation | Program reference counts over instance rows; an unused program retires after a grace period and returns its bin; the registry reuses released program slots; the instance pool reuses freed rows. | Unbind returns the bin (`ProgramLifetime.cs`). | Done 2026-12-09 (§5) |
| 3b | Glints | `MATERIALS_HOST_GLINT_WORDS`. | Glint scene through programs within tolerance. | Done 2026-12-09 (§5) |
| 3c | Kinds encoder | GPU record encoder for registered kinds (`mix3_kinds.mtlx`). | WARP kind encoder round trip; kinds scene within tolerance. | Done 2026-12-09 (§5) |
| 3d | Dynamic records | Per-frame records (`material.*`), `time` and `frame`. | WARP dynamic-record fixture; animated UV fixture. | Done 2026-12-09 (§5) |
| 3d2 | Per-instance records | Per-instance records (`instance.*`): a record per object, found from the pixel's instance. | WARP fixture (already covers the class); an in-app per-object value. | Done 2026-12-10 (§5) |
| 3d3 | Warm programs; terrain region fallback | The preprocessor compiles content programs from the content's descriptions (the archive stays as a fallback). Terrain keeps the main evaluation until the graph with the region passes renders. | SaveLab after deploy and preprocess, no prior launch: 0 program compiles. Region toggle: no black terrain. | Done 2026-12-10 (§5) |
| 3e | Streaming feedback | Footprint per coordinate base; static per-role metadata; BR streaming as the client. | Streaming requests on a streaming scene (demo and SaveLab) match program-off within tolerance; one atomic per base; program-on pass timings not worse. | Done 2026-12-10. Owner decision (§4): one footprint per (instance row, coordinate base), static per-role metadata, the host maps it. |
| 3f | Reyes and voxel | Reyes and voxel evaluation variants honour bindings. | Image check of Reyes and voxel content, on against off. | Done 2026-12-10 (§5). Owner decision (§4): host geometry variants, not material features. The Reyes and voxel image checks moved to stage 4's gate. |
| 3g | Tiles 4-closure class | Tiles mode lights 4-closure pixels fully. | Image check of 4-closure content in tiles mode. | Done 2026-12-10 (§5) |
| 4 | Library coverage | Custom nodes `br_parallax_uv` and `br_object_triplanar` (C9), height from base alpha, vertex alpha, registered kinds through their schemas. Stage 1's gaps go away except terrain. | T1/T2 for the custom nodes against their twins. Image check on parallax and triplanar content. Zero non-terrain materials on the old path in the demo scenes; the SARP SaveLab census is run by the main session. Moved from 3f: Reyes and voxel image checks, on against off, on SaveLab and a configured object-Reyes test scene, with an off-against-off noise baseline and a voxel mask; and why the fixed path drops the synthetic displaced panel with Reyes on. | Split into 4a-4f below |
| 4a | Host inputs for custom nodes | The program host supplies `view` and `view_tangent` (camera position from the frame), and host-named renderer values (parallax on/off, object parallax height scale, height fade distances, object Reyes displacement scale). SlabCore gains a per-sample CPU twin hook for custom nodes, so T1/T2 can check them. | WARP: a probe custom node reads the view vector and the host values; the CPU twin hook evaluates a custom node per sample. | Done 2026-12-10 (§5). `Vworld` and the UV-set frames `Tworld1-3`/`Bworld1-3`, not `view_tangent`; parallax scale and fade only (Reyes scale is 4c). |
| 4b | Parallax | `br_parallax_uv` (C9): module HLSL ported from `parallax.hlsli` (same march, same 16-step cap and screen-length steps, height centred on 0.5, softened view z), CPU twin. `br_openpbr_surface` takes a height slot (map or base alpha) and runs every slot in the height's UV set through the parallaxed coordinate, as the fixed path does. Closes Height for parallax materials. | T1/T2: the node against its twin. Image check on parallax content (a synthetic parallax scene, Bistro if it has any), on against off. | Done 2026-12-10 (§5). Bistro not run. |
| 4c | Displacement | `br_openpbr_surface` exports displacement: `lerp(min, max, h)` along the normal, in object units. CLod's dicing calls the program's displacement slice for bound materials (host side; the fixed row stays for unbound ones), and the Reyes patch fetch follows it. Program metadata names the height slot and its UV set (keeps the host-parallax direction of §4 open; 4b does not export it yet). Closes Height for Reyes materials. | T1: displacement against the fixed formula. Moved from 3f: Reyes image check on against off, on a configured object-Reyes scene; why the fixed path drops the synthetic panel with Reyes on. | Done 2026-12-10 (§5). 4c1: library, metadata, gap closed, test route fixed. 4c2: dicing and fetch through the program, a content-named displacement dispatch built in the background, an asynchronous work graph build, the preprocess warms the dispatch. |
| 4d | Object triplanar | `br_object_triplanar` (§4 "Two paths for library functions", amending C9): a nodedef implemented by a MaterialX nodegraph from stdlib nodes, in brlib (or a Skyrim library if the conventions are Skyrim's), expanded by our loader as stdlib's `NG_triplanarprojection` is. Ports `ObjectSurfaceSampleTriplanar4`: `pow(|n|,4)` weights, per-plane normal decode and swizzle, stochastic tap choice from a position hash (cellnoise). Inputs from the host's standard inputs (object position, normal, frame). Unselected taps must be skipped: check whether codegen emits real branches for selects whose sides sample textures; if not, make it emit lazy branches (generic, in Materials_Codegen.md) or measure and report. No fallback to custom HLSL without the owner. Closes ObjectTriplanar. | T1/T2 against the fixed path's behaviour. Image check on SaveLab trees. Moved from 3f: voxel image check with an off-against-off noise baseline and a voxel mask. | Done 2026-12-10 (§5). brlib_ng.mtlx functions through a generated table; lazy branches (generator 9); cellnoise hash, not bit-exact; SaveLab census, not trees (triplanar content is rocks). Triplanar glints keep `glint_footprint`. |
| 4e | Registered kinds | C++ schema registration beside `ClosureKindModel` registration; `br_openpbr_surface` builds the registered kind's closure with the base's values and the description's record parameters. Closes ExtensionKind. | The kinds scene through content descriptions matches the fixed path. | Done 2026-12-10 (§5). The schema comes from the model's `RecordInputs`; a record the schema cannot state keeps the gap. |
| 4f | Census | Vertex alpha: nothing on the GPU reads it today (only the USD decal cutoff at import), so the host's `color0` alpha stays 1; recorded. AdditionalTextures: no importer fills it; recorded. | Zero non-terrain materials on the old path in the demo scenes; SaveLab census (main session). | Done 2026-12-10 (§5). Demo scenes: 0 rows on the old path. SaveLab: terrain only (1 row). Triplanar density shared (P2). |
| 4g | Glint coordinate | `br_slab` gains `glint_texcoord` (coordinate and footprint for the glint lattice); `br_openpbr_surface` feeds it the base colour's UV set under the UV transform, or triplanar's dominant-axis projection; the program host's glint words use it. Closes `glint_footprint`. | Glint scene with a transformed UV and a non-zero UV set, and triplanar glints, against the fixed path. | Done 2026-12-10 (§5). Generator 11. SaveLab: glint words bit-identical to the fixed path on every glint pixel, triplanar included. |
| DT | Determinism | Make demo and SaveLab runs reproducible: D2 (two lighting states), D3 (launches with no instances), D4 (RVT alias placement failures), SaveLab per-pixel noise (10-15% off against off on triplanar rocks, stage 4d), HDR capture timeouts. | Off against off: demo whole-frame difference at the noise floor of one launch repeated (target under 0.1%), no launch without instances in 10, no failed graph build in 10 RVT launches, no capture timeout in 10; SaveLab off against off per-pixel noise reported with its causes and reduced where it is ours. | Done 2026-12-10 (§5), SaveLab part open. D4 fixed in ORG frame placement (0 failed builds in 60+ launches); D2 and D3 were D4. Capture timeouts were a lost retry in the async state graph (0 in 64 launches, 5 of 12 before under load). `capture.hdr` `at_frame`: parallax 0.004% median, Bistro 0.30%. SaveLab not measured. |
| 5 | Proxy and coalescing | An always-compiled constant-slab proxy program replaces "old variant bin until ready". Coalescing by family (maximal program, 8,192-pixel threshold, layouts nesting). | Cold start: no frame waits on a compile; proxies visible, then replaced. Coalesced against uncoalesced images equal where neutral inputs are exact identities. Bin count before and after on SaveLab-like content. Defect D1 (§7): geometry variants compiled at bind and warmed by the preprocess; the demand word and its readback removed. | Split into 5a-5d below |
| 5a | SaveLab baseline | Deploy and preprocess after DT; SARP's capture path reads an exact frame (`at_frame` or its equivalent); one combined SaveLab check: readiness, compiles, bound rows, programs on against off and off against off at an exact frame, per-pixel noise by cause, evaluation time (P1). | Noise floor measured and stated for later SaveLab gates. | Done 2026-12-10 (§5). SARP `frame.capture` takes `at_frame`; readback captures now take their requests at preparation, which fixed a capture split across two frames. Exact-frame noise: base 0.007%, normal and lit at most 0.36%. Programs on against off: triplanar (hash, 4d) and two-sided back-face normals (open). P1 +0.10-0.18 ms. |
| 5b | Upfront compiles | Rest of D1 (voxel variants at bind; remove `GeometryVariantDemand` and its readback), D6 (the preprocess derives the displacement set from static content: one preprocess suffices), the runtime-compile case of 4f (driftwood programs missed by the preprocess), P3 (host kernel compile time). | Warm SaveLab launch: 0 runtime compiles of any kind, after one preprocess; P3 compile time before and after. || Done 2026-12-10 (§5). Warm SaveLab launches compile 0 shaders, also across a stochastic lighting toggle (a 20 ms rebuild on the build thread, 0 ms waiting for pipelines; was 11.8-13.7 s on the render thread). Variant-selecting settings rebuild the graph; the preprocess warms every switchable deferred variant from a fixed list. D7 fixed in the program resolve; the 5a rock tables were triplanar (a pick report misattribution). One preprocess warms everything: 37 programs, 2 Reyes and 12 voxel variants, both normal decodes. P3: program bins compile without embedded debug info, -35% DXC time. |
| 5c | Proxy program | The always-compiled constant-slab proxy replaces "old variant bin until ready". | Cold start: no frame waits on a compile; proxies visible, then replaced. | Done 2026-12-10 (§5). One built-in program, a constant OpenPBR surface from 7 instance values per material; compiled by the preprocess in its 3 variants. SaveLab: 3,815 rows on the proxy until their programs go live, 0 compiles, proxies visible then replaced. |
| 5d | Coalescing | Coalescing by family (maximal program, 8,192-pixel threshold, layouts nesting); fused triplanar branches across slots (P2). | Coalesced against uncoalesced images equal where neutral inputs are exact identities; bin count before and after on SaveLab-like content; P1 explained or removed. | Done 2026-12-10 (§5). Bistro: coalesced and uncoalesced surfaces equal within launch noise; 6 bins with pixels to 5 at a 20,000-pixel threshold, none at 8,192. SaveLab: 15 programs in 12 families, no member with pixels has a family mate, so no bin goes away. P1: empty steps 0.05 ms, the rest is the programs' per-pixel cost (open, OP6). P2: equal branches fused, 108 to 36 branches for 7 slots. |
| 6 | Forward / AVBOIT | Blended programs' kernels in forward raster pipelines (C6), register output, lit by `FormSurface` lighting; AVBOIT transmittance from the root's U. | T3 transparent fixtures in forward against deferred of the same surface; AVBOIT scenes image check; forward pass timing. | Done 2026-12-10 (§5). Program forward against fixed forward: 0.1% mean; shade pass 0.63 ms against 0.26 ms. |
| 6b | OIT contract | The OIT fragment contract takes per-channel throughput Q and premultiplied radiance; the module derives opacity. Transmission (C, U) is first-class in the library and kept through composition. Mask surfaces that pass their test have C = 1 (§7 C3). Grass passes its real alpha cutoff per instance. The preprocess compiles every reachable forward shading flag set. | Stage 6 fixtures program against fixed (both spheres, sheets); an overlaid blended surface stays transparent (GPU test); SaveLab grass against the fixed grass path; MaterialBaselines' masked card in deferred; AVBOIT pass timing. | Done 2026-12-10 (§5). Program forward against fixed forward: 0.0004% mean, sheets bit-identical; an overlaid blended surface keeps C and U; SaveLab grass within noise; shade 0.375 ms against 0.164 ms. |
| 6c | Forward buckets by geometry and program | Key forward buckets by (geometry flags, program), with the skinned bit from the shared constant. Reyes patch support in the fetch variant. Collapse the three surface paths to the fetch path and delete the interpolant forward path. | Skinned, Reyes and voxel blended content on program buckets; forward images against stage 6b; forward pass timing. | Done 2026-12-10 (§5). Skinned content draws in its own program bucket; its fetch skins since the follow-up (images equal to 6b). AVBOIT has never drawn Reyes patches or voxels, before or after 6c, so those parts are open (§7 A6). |
| 7 | Ray-traced reflections | Hit records go through classification into program bins (ray-cone gradients), store layout 7 in a hit-surface buffer, and are lit by `FormSurface`. | Reflections of the fixture spheres against the old shade within tolerance; reflection pass timings. | Done 2026-12-10 (§5). Program against fixed reflection term: mirror sphere 2.2% mean, 0.39% median per pixel. Shade 3.08 ms against 3.38 ms; the hit chain adds evaluation (0.25 ms) and classification. |
| 8 | Path tracer sampling | Normal-form BSDF evaluation and sampling (C7) in the path tracer, fed from the existing all-features hit converted to a form. | Furnace and reciprocity tests on WARP; path tracer against raster on the fixtures (T3); PT accumulation over two runs. | Done 2026-12-10 (§5). Sampled against quadrature within 0.40 of the bound; pdf integral 0.999 to 1.003; PT against the old PT within 4e-5 of the mean; PathTracePass 10.74 ms against 11.13 ms. |
| 9 | Path tracer programs | Hit group per program, `HitObject::SetShaderTableIndex` after the cluster's program lookup, `MaybeReorderThread` on the program, proxy hit group; state object rebuilt in the background when programs change (findings item 16). | `SetShaderTableIndex` on hardware; all fixtures in PT against raster; PT frame time against stage 8. | Done 2026-12-10 (§5). Program hit groups shade every program pixel on hardware; PT against the stage 8 PT within 1e-5 of the mean; PathTracePass 6.23 ms against 10.74 ms. |
| 10 | Coverage and variant keys from programs | Inline ray alpha tests and raster alpha tests read a per-material coverage row derived from the program (classes 0 and 1; others take the class 1 projection until OP6, counted). Raster and geometry variant keys (UV sets, vertex colour, alpha test, two-sided) from program metadata. Streaming requests from spans. | Shadows, stochastic visibility and RT visibility on alpha-tested content unchanged (image check); no consumer reads `MaterialInfo` for coverage. | Done 2026-12-10 (§5). Alpha tests and CLod raster flags read a coverage row per slot; programs write it (classes 0 and 1 exact, others projected and counted). UV set and vertex colour keys counted, not applied. No span requests: 3e covers streaming. Fixtures within noise in deferred VSM, stochastic and PT. |
| 11 | Contributors | Grass registers a program and calls the kernel with its own fetch (plan §5.3). | Grass images within tolerance; grass pass timing. | Done 2026-12-10 (§5). Grass resolve through the program with its own host; surface targets bit-identical, lit grass within 0.01% of the mean; resolve 0.13 ms either way. |
| 12 | Hair contributor | Hair's surface write through the kernel. | Hair scene within tolerance. Needs the hair session's files (see §4). | Done 2026-12-10 (§5). Hair's resolve writes through a program with its own host; the groom's values are inputs, one program for every groom. Surfaces identical where runs show the same strand; resolve 0.33 ms either way. |
| 13 | Terrain off `MaterialInputs` | C5: a terrain-private surface struct written through the encoder; no `MaterialInputs`. | Terrain region on/off images equal to stage 12; region pass timing. | Done 2026-12-10 (§5). Equal to stage 12 within launch noise; region pass 3.22 to 3.10 ms. |
| 14 | Delete the old path | Delete `materialInputs.hlsli` and `MaterialInputs`, `materialSurfaceWrite.hlsli`, `MaterialInfo`/`OpenPBRMaterialInfo`/`MaterialEvalInfo` rows, `MaterialCompileFlags` and `PSO_*` material defines, templates (`ProgramTemplate`, `slabTemplates.hlsli`, `SlabProgramRegistry`), the SlabGraph lowering, `slabLighting.hlsli`'s `SlabSurface`. Compile-flag slots become program slots. SARP's `AssetBridge` compile-flag evaluation goes in the same commit. | The OP5 gate: T3 all fixtures in all consumers; raster against path tracer; T4 (SARP SaveLab, main session) green with the performance gates; warm load compiles nothing. | Split into 14a-14f below (2026-12-11) |
| 14a | Isolated deletions and counters | Delete `slabTemplates.hlsli` and its test batch, CLod's Reyes atlas debug telemetry (`CLOD_REYES_PATCH_RASTER_ATLAS_DEBUG_TELEMETRY`, which reads BR's `MaterialInfo`), the `BR_MATERIAL_PROGRAMS_SKIP_TRIPLANAR` and `_ALLOW_GAPS` switches. Settle the `extension_kind` and `additional_textures` gaps (0 rows). Count old-path pixels or hits per consumer: main bins, voxel, Reyes, forward, deep visibility, RT, PT. | Build and ctest; counters reported on the demo scenes and SaveLab. | Done 2026-12-11 (§5) |
| 14b | No content row reaches the old path | The proxy takes rows with no description, failed rows and gap rows, geometry variants not yet live, non-static voxels, pending forward buckets, RT hits not yet live, and the PT base table. Reyes displaces only through programs. Deep-visibility transparency is ported to programs through `oit.fragment.v3` (§4). Material debug views are rebuilt from the encoded surface (§4). D12 is fixed first. Off baselines are stored, then `BR_MATERIAL_PROGRAMS=0` goes. | 14a's counters at 0 except terrain, on the demo scenes and SaveLab. | Done 2026-12-11 (§5) |
| 14c | Delete the fixed forward, RT and PT consumers and `SlabSurface` lighting | The fixed branches of `clodHostShade.hlsli` and `clodHostResolve.hlsli`, the RT all-features shade pipeline, `PathTraceGeneralClosestHit` and the general hit in `pathTracingHit.hlsli`, `FillFragmentInfoDirect`. The terrain reflection shade moves to `FormSurface`. `slabLighting.hlsli`'s `BuildSlab*Surface` and the `SlabSurface` lighting overloads. | T3 fixtures in forward, RT and PT against 14b; terrain reflections unchanged. | Done 2026-12-11 (§5) |
| 14d | Delete `MaterialInputs` and the fixed writer | `materialInputs.hlsli`, `materialSurfaceWrite.hlsli`, `materialSurfaceTree.hlsli`, the `MaterialInputs` branches of the CLod resolve and voxel files, the object height atlas in `reyesPatchCommon.hlsli`. First: terrain's write takes its pieces from a module header, `utilities.hlsli` stops including the material evaluation. | Build, ctest, demo scenes and SaveLab images against 14c; terrain unchanged. || Done 2026-12-11 (§5) |
| 14e | Rows and templates | `MaterialEvalInfo` (with `materialTextureResolve.hlsl` and its pass), `OpenPBRMaterialInfo` (the program pixel's coat and fuzz flags come from metadata), the slab row's template fields, `SlabProgramRegistry`, the SlabGraph lowering, the template bits in the compile flags. `MaterialInfo` shrinks to a host row (textures, raster flags, OMM identity; every evaluation field goes, §4); it cannot go, since the program host, CLod's raster and displacement hosts and SARP read it. SlabCore's `ProgramTemplate` goes here too (§4). | Build, ctest, images equal to 14d. || Done 2026-12-11 (§5) |
| 14f | Program slots; `MaterialCompileFlags` goes | The compile-flag slot registry becomes (program, geometry variant) slots plus a terrain key. Mesh and palette records lose the compile-flag ids. `MaterialEvalVariants.h` and the material `PSO_*` defines go (`PSO_TERRAIN` and the CLod geometry defines stay). `DrawWorkloadKey` is keyed by blend, alpha test and phase (recipe cache version bump). The preprocess warms programs and a fixed terrain list. SARP's `AssetBridge` compile-flag evaluation (dead today) goes in the same commit. | The OP5 gate: T3 all fixtures in all consumers; raster against PT; T4 SaveLab green with the performance gates; warm load compiles nothing. || Done 2026-12-11 (§5) |

## 4. Owner decisions (decided 2026-12-09)

- **Hair (stage 12).** Accepted: OP5 may take the hair files (`Plugins/Hair`, `shaders/host/hair/`, the hair scenarios)
  for stage 12 only. Earlier stages leave them alone. Hair writes layout 7 directly and does not use `MaterialInputs`, so
  stages 13 and 14 do not depend on it.
- **Terrain (C5).** Accepted: §2's "terrain's parallel evaluation and overwrite path" moves from OP5 to OP7.
- **Spec-correct differences (C3).** Accepted as the behaviour: glTF normal scale and occlusion strength apply, and the
  old look is not kept.
- **Streaming feedback (stage 3e, decided 2026-12-10).** Supersedes findings item 11's per-role CPU mapping inside the
  library.
  - The library offers only per-coordinate-base footprint feedback: no per-sample or per-texture feedback.
  - Each evaluation writes, once per base, the finest log2 footprint (wave-reduced `InterlockedMin`) to a footprint
    buffer at (instance row, base). The client reads it back or runs its own compute over it.
  - Bases are UV sets and the projection bases a program declares (world or object positions). Dependent reads report
    against the base they derive from, by the gradient rules. A construct with no defined base is marked so in the
    metadata; it does not get per-sample feedback.
  - Static metadata per program, exported CPU-side: per texture slot, its base and a constant log2 scale offset for
    affine coordinates, or unknown with the reason. The client combines footprint and metadata into mip requests.
  - The library owns the write and the buffer layout through a small host contract (binding, row and base indexing,
    encoding). No streaming ids, residency or clamping in Plugins/Materials or SlabCore. Clamping to resident mips
    stays in the host's sample hook, which records no per-sample feedback.
  - BasicRenderer's streaming manager is a client: it consumes the buffer and the metadata.
- **Geometry representations (stage 3f, decided 2026-12-10).** Triangles, Reyes patches and voxels are a BasicRenderer
  and CLod concept.
  - The material library does not know them: no `PSO_CLOD_*`, voxel or Reyes defines, branches or names in
    Plugins/Materials, SlabCore or generated program files.
  - A Reyes or voxel bin is a host geometry variant of a program: the host's fetch code for that representation, compiled
    with the program. It is not a material feature.
  - The library's side of the contract is its stages (surface, coverage, displacement), the inputs a program requires
    (UV sets, tangent frame, position spaces, gradients) and its outputs.
  - Where a representation cannot supply an input (a voxel has no tangent frame or UV gradients), the host gives the
    documented fallback through the sample and requirements interface. If that interface cannot express it, add a
    generic capability (such as "no gradients: use footprint level X"), not a representation-specific one.
  - Reyes displacement is the library's displacement-stage output, called by the host's dicing.
  - The legacy Reyes height-atlas code in `materialInputs.hlsli` belongs to the fixed path and goes with stage 14.
- **Geometry variants compile upfront (decided 2026-12-10).** We never want to hit an on-demand compile.
  - When a material binds to a program, the host finds whether any CLod part using that material has voxel
    representations or Reyes displacement. It compiles those variants then.
  - The preprocess warms them the same way it warms content programs.
  - Stage 3f's on-demand build (classification demand word, readback, build at first sight) is a defect. It goes in
    stage 5 (§7, D1).
- **Two paths for library functions (decided 2026-12-10, amends C9).** Parallax stays a custom HLSL node in the module
  (4b), because MaterialX graphs have no loops. Object triplanar becomes a function written in MaterialX: a
  nodegraph-implemented nodedef built from stdlib nodes (4d). One example of each is kept on purpose, to compare the two
  directions afterwards. Criteria we can measure: generated code size, registers and time per pass (statistical profiler),
  CPU twin effort (hand port against the reference's own evaluation of the graph), and portability (other MaterialX hosts
  run the nodegraph; only ours runs the HLSL).
- **Open direction, not now: parallax as a host technique (2026-12-10).** Parallax may later leave the library. The
  material exposes its height through the displacement stage (4c). The host's march calls that stage at marched
  coordinates and hands the surface evaluation the parallaxed UV for the height's UV set, with passthrough gradients, the
  way Reyes dicing consumes displacement. 4b and 4c must not foreclose it: the height slot and its UV set should be
  discoverable from program metadata.
- **Glint footprint (decided 2026-12-10).** Programs get a proper glint footprint. `br_slab` gains a `glint_texcoord`
  input: the program supplies the glint lattice's coordinate and footprint (any UV set, transformed, or triplanar's
  dominant-axis projection). This removes the `glint_footprint` gap. Stage 4g.
- **Determinism before stage 5 (decided 2026-12-10).** A determinism stage (DT) runs before stage 5, so demo and SaveLab
  runs are reproducible and later image gates are cheap. D5 is fixed whenever it is cheapest, before stage 14.
- **Zorah (decided 2026-12-10).** Its caches are not rebuilt for now. Stages test on the smaller scenes: fixtures,
  gltfext, glint, Bistro, synthetic scenes, and SaveLab for SARP.
- **Stage 14 scope (decided 2026-12-11).**
  - Deep-visibility transparency is ported to programs. It uses the program surface and the `oit.fragment.v3` contract,
    as AVBOIT does (14b).
  - Material debug views are rebuilt from the encoded surface the programs write. One implementation serves programs,
    terrain and contributors. No per-program debug code (14b).
  - `MaterialInfo` shrinks to a host row: textures, raster flags and OMM identity, the fields hosts need. Every
    evaluation field goes (14e).
  - SlabCore's `ProgramTemplate` goes in stage 14, in 14e, with the rows and templates.
  - D12 (§7) is fixed before the 14b gates: readiness covers displacement height textures.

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

### Stage 2: content binding (done 2026-12-09)

What landed:

- `MaterialManager::BindContentProgram`, called from `FlushDirtyMaterial` when a material's data, textures or bindings
  change. It converts the material's description (`Material::GetProgramSource`, kept by `RecordBackend` and patched by
  `SetBaseColor` and the BC5 channel fix-up), compiles it, caches the generated HLSL by program hash, resolves the
  spans' textures and binds by material row. Retiring a material unbinds its row.
- `BrMaterialProgramTable::BindRow`, `UnbindRow` and `GetStats`. A rebind of the same program repacks the row in place
  (`MaterialInstancePool::Replace`). A new program goes live when its bin does; the old binding serves until then.
- Option `BR_MATERIAL_PROGRAMS`, on by default; `0` keeps every material on the fixed path.
- The log line `Material programs (content): N programs, rows live, pending; binds (ms); old path: gaps, glint, failed,
  no description`, written when it changes.
- A material stays on the fixed path when it has no description, when the description has a gap (C4), when it has
  glints (the host has no glint inputs until stage 3), or when its program fails to compile or bind.

Fixes and choices:

- **F90 is derived.** A literal `f90` of exactly (1, 1, 1), `br_slab`'s default, means saturate(50 F0) in the CPU
  reference, in the generated HLSL and in the compiler's simple-pixel test, as storage stores it. `br_slab` is our
  extension node, so MaterialX's own nodes keep their meaning. The brlib README says so.
- **sRGB views.** A texture created with an sRGB format binds with span bit 26 (`MATERIALS_SPAN_SRGB_VIEW`). The
  hardware decodes it before filtering, as the fixed path does, and the program skips its own decode. This is the
  language reference's rule ("an sRGB view; the hardware decodes"). Generator version 3.
- **Texture coordinates.** The host's `texcoord` returned D3D coordinates, so every image read at (u, 1 − v) sampled a
  mirrored texture. It now returns (u, 1 − v) with its v gradients negated (language reference §1.2).
- **Tangent frame.** The host always builds the cotangent frame of UV set 0 from the screen derivatives, as the fixed
  path does, with B along MaterialX's +v. The converter then flips green when the description does not: a glTF map
  reads as stored.
- **BC5 normal maps.** `RefreshTextureBindings` forces two-channel normal maps to reconstructed z. The program source
  now gets the same channels; before, it read the absent blue channel as z = −1.
- **Streamed textures.** The host samples through `MaterialsHostSampleGrad` (resident image, mip clamp) like the
  fixed path.
- **File names.** The generated file's header named the first material that compiled the program, so a later run whose
  first material differed found the file "with other bytes" and refused to bind. The header now names only the
  program. Generator version 4.

Gate results:

- Image check, `MaterialBaselines.cs`, programs on against off, both warm, 2560x1600 (`material_image_compare.py`):

  | Scene | Mode | tile_max | mean_ratio | Verdict | Off against off (noise) |
  |---|---|---|---|---|---|
  | fixtures | deferred_vsm | 0.021 | 1.00015 | pass | 0.022 |
  | fixtures | stochastic | 0.026 | 0.99999 | pass | 0.021 |
  | gltfext | deferred_vsm | 0.030 | 1.00019 | pass | 0.066 |
  | gltfext | stochastic | 0.024 | 0.99997 | pass | 0.034 |
  | glint | deferred_vsm | 0.58 | 1.00006 | sparkle noise | |
  | glint | stochastic | 0.21 | 1.00004 | sparkle noise | |

  Slab headers match pixel for pixel apart from silhouette coverage that also varies between off runs. The glint
  spheres stay on the fixed path; their tile_max is the sparkle, and the tile means agree to 0.3%. No C3 difference
  shows: the scenes' normal scales and occlusion strengths are 1.
- Timings, statistical profiler, GPU ms, 2560x1600, `StorageBench.cs`, two warm launches each (off: experiments 47-48
  and 53-54; on: 55-62):

  | Pass | Fixtures off | Fixtures on | Stress off | Stress on |
  |---|---|---|---|---|
  | Evaluation (deferred) | 0.670-0.672 | 0.601-0.605 | 4.008 | 2.470-2.473 |
  | Evaluation (stochastic) | 0.675-0.677 | 0.616-0.633 | 4.027 | 2.462-2.486 |
  | Deferred (VSM) | 3.791-3.799 | 3.953-3.999 | 9.116 | 8.644-8.789 |
  | Deferred (stochastic) | 0.361 | 0.372-0.375 | 7.802 | 7.781-7.797 |
  | Guide | 0.799 | 0.863-0.868 | 6.453 | 6.476-6.506 |
  | Select | 0.537-0.539 | 0.565-0.573 | 2.979 | 2.929-2.971 |

  Evaluation is 10% faster on the fixtures and 38% faster on the stress panel. Lighting is at parity on the stress
  panel. On the fixtures it is 3-8% slower, in every launch, though the surface targets are the same (every pixel is
  simple in both). Not the record pool: a launch with no records reserved measured the same. Not attributed yet.
- Bins: fixtures 3 programs for 18 rows, gltfext 3 for 10, glint 1 for 2 (3 glint rows on the fixed path), the stress
  panel 1. Content binds take 0.7-1.3 ms each, converting and compiling (18 binds in 13 ms, 2 in 2.6 ms). No bin in these scenes
  has fewer than 64 pixels: each covers whole objects. Per-bin pixel counts are not read back; the SARP census (T4)
  gives the real distribution.
- Warm rerun: 268 shader-store requests, 268 hits, nothing compiled.
- Tests: 32 CPU `Slab*`/`Material*` and 8 `Materials(Codegen|Surface)Gpu` tests pass.

Open:

- Fixtures lighting 3-8% slower with programs on (above).
- The record pool: content programs reserve a high-preset record per pixel because F90 is a material constant, not a
  literal, so `SurfaceShape::maySimple` is false. The fixtures scene grows the pool to 81 MB (fixed path: 9 MB at most).
  A fix: function-body literals of library functions become static (they cannot vary between instances), or the
  converter passes a static F90.
- SARP record flags: program pixels do not set the metallic, coat, fuzz and glint flags (bits 8-12) that the fixed
  writer derives. Nothing in lighting reads them.
- Glints wait for stage 3; gaps for stages 4 and later.

### Stage 2b: record pool, record flags, the fixtures lighting gap (done 2026-12-09)

What landed:

- **Function-body literals are static** (Materials_Compiler.md decision 15). A literal inside a library function's body
  cannot vary between instances, so the compiler classes it static, like a `static` literal. `br_openpbr_surface`'s
  F90 default is such a literal, so content programs now report `maySimple` and reserve no record words. Test
  "function body literals" (`MaterialCompilerTests`): one slot for the argument, a 16-byte block, `maySimple`, the same
  hash for another argument value and for the canonical recompile.
- **Record flags for program pixels.** `materials_program_pixel.hlsli` sets the flags the fixed writer derives:
  bit 8 metallic factor above 0, bit 9 OpenPBR coat weight above 0, bit 10 fuzz weight above 0, bit 12 glints.
  Lighting reads them as `materialFlags` (`GetFragmentInfoCanonicalSurface`). The fixed writer also clears bit 8 where
  a metalness texel is 0; program pixels do not. The identity target now matches programs-off apart from 800 to 1,500
  silhouette pixels, which also vary between off runs.

Gate results:

- Record pool, programs on: fixtures stays at its initial 64 KiB (stage 2: 81 MB). gltfext 9.06 MB, as off. glint
  34 MB (off: 44.6 MB).
- Image check, programs on against a warm off, 2560x1600:

  | Scene | Mode | tile_max | mean_ratio | Verdict |
  |---|---|---|---|---|
  | fixtures | deferred_vsm | 0.020 | 1.00037 | fails only the deferred profile's mean_ratio limit (0.00021); off against off gives 0.00026 |
  | fixtures | stochastic | 0.022 | | pass |
  | gltfext | deferred_vsm | 0.030 | | pass |
  | gltfext | stochastic | 0.018 | | pass |
  | glint | deferred_vsm | 0.23 | | sparkle; tile mean 0.0004 |
  | glint | stochastic | 0.44 | | sparkle; tile mean 0.0005 |

- Timings, statistical profiler, GPU ms, `StorageBench.cs`, warm launches (on: experiments 65-68, 104-109; off: 69-72,
  102-103):

  | Pass | Fixtures off | Fixtures on | Stress off | Stress on |
  |---|---|---|---|---|
  | Evaluation (deferred) | 0.669-0.678 | 0.585-0.591 | 3.945 | 2.457 |
  | Deferred (VSM) | 3.786-3.793 | 3.922-3.973 | 8.804 | 8.651 |
  | Classification | 0.080 | 0.081-0.088 | 0.097-0.100 | 0.097 |
  | Guide | 0.798-0.799 | 0.862-0.892 | 6.427 | 6.530 |
  | Select | 0.538 | 0.570-0.586 | 2.969 | 2.955 |

  Stress lighting is at parity. The fixtures gap remains: deferred 3-5% slower, guide 8-11%.

The fixtures lighting gap, measured:

- **The lighting work is identical.** NVPerf on `DeferredShadingPass`, programs on against off: instructions 3.966e8 in
  both; DRAM throughput x duration and L2 throughput x duration agree within 2% (the same bytes); long-scoreboard
  stalls 0.45 against 0.46 per warp. The inputs it reads agree too: slab headers bit-identical, record-offset target
  all zero in both, about 108k unique record indices in both, identity flags matching (above), normal-roughness tile
  uniformity the same.
- **Not** the record pool (a launch with no records reserved measured the same), bin order (reversing the bins'
  dispatch order moved nothing), motion vectors (zero in both), the VSM passes (raster, culling and opaque raster equal),
  or the graph's structure (same passes and resources).
- **It follows the floor.** Binding a program to only one material: floor alone gives the whole gap (deferred 3.969,
  guide 0.857); the dielectric spheres or the glass alone give none (3.788 and 3.820).
- **It follows queue placement.** The evaluation pass asks for automatic queue assignment. Pinned to the compute queue
  (an experiment, not kept), programs on and off measure the same: deferred 4.288-4.337 against 4.288-4.308. Pinning
  makes every pass after evaluation slower, on and off alike, so it is not a fix.
- Conclusion: the gap is not lighting cost. With the same instructions and bytes, the pass takes longer because of
  what runs beside it on the other queue; with programs on, evaluation ends sooner and the floor's pixels land
  differently, so lighting overlaps more of that work. Per-pass timestamps include that sharing. A frame-level GPU time
  is the measure that would settle whether the frame is slower at all; `StorageBench` records only pass times. Left
  open for the T4 frame-time check.

Open:

- The fixtures gap above, pending a frame-time measure.
- Intermittent bad demand readback: once in about 25 launches with programs on, the record cursor read back
  3,758,096,384 words (0xE0000000). The pool then tried to grow to 16 GB and the next submission failed
  (`ExternalClient submission failed: InvalidArgument`). Three reruns did not reproduce it. Not attributed; the cursor is
  reset in `ClearMaterialCountersCS` and moved in `BlockOffsetsCS` and by the fixed writer's waves.
- Bit 8 for a metalness texture of 0 (above).

### Stage 2 SARP check (2026-12-09)

SARP SaveLab with the deployed host (BR 3c05ee07, SARP 80bd3b2; host 20:54, preprocess 21:09). Five launches, each under
60 s, at the OP4 poses (Materials_Renderer_Storage.md §9): the OP0 pose and the terrain pose (pitch -50), stochastic,
1711x1048. Times are GPU ms from the statistical profiler. Frame time comes from `BASICRENDERER_GPU_TIMELINE_PATH` (every
pass timestamp of 200 to 250 frames, both queues).

**SaveLab content binds to no program.**

- Every launch logs `Material programs (content): 0 programs, 0 rows live`. No `bound to` line appears. 12 rows reach
  `BindContentProgram`, all with gaps (height 11, object_triplanar 11, terrain 1; a row can have two).
- The frame has 908 material tables at the OP0 pose (549 under 64 pixels) and 372 at the terrain pose. All stay on the
  fixed path.
- Cause: SARP admits static materials in batches. `CaptureMaterialUsage` builds the row and
  `ApplyMaterialRowArtifactLocked` (MaterialManager.cpp) writes it. That path never calls `BindContentProgram`. Only
  materials flushed through `FlushDirtyMaterial` (terrain, a few late updates) are offered to programs.
- `LogContentProgramStats` leaves `noDescription` out of its change key. A rise in that count alone is never logged.
- Fix (not made): bind in the row-artifact path too, or bind from the usage capture.
- So the census (programs, pixels per bin, bins under 64 pixels) cannot be taken yet. Bind and compile cost on load is 0.

**Loads.**

| Launch | Programs | Ready (s from launch) | Shader store at start |
|---|---|---|---|
| 1, first after the deploy | on | not within 42 (pipe at 28.9 s) | 4 hits, 207 absorbed (no record), 4 compiled; pipeline builds 12.9 s and 20.8 s |
| 2 | on | 8.1 | 215 hits, 0 compiled |
| 3 | off | 8.0 | 215 hits |
| 4, terrain pose | on | 11.5 | hits |
| 5, terrain pose | off | 7.4 | hits |

The first launch after the deploy re-hashed 207 variants with no record and compiled 4. That is about 30 s of startup
before the first frame. Warm launches compile nothing.

**Images, programs on against off** (lit HDR, mean |d| per pixel, 16x16 tiles):

| Pose | Pair | mean_abs | tile_max | mean_ratio |
|---|---|---|---|---|
| OP0 | on against off | 0.026 | 0.20 | 0.9991 |
| OP0 | on against on (noise) | 0.040 | 0.43 | 1.0039 |
| Terrain, region off | on against off | 0.033 | 0.12 | 0.979 |
| Terrain, region on | on against off | 0.006 | 0.08 | 0.989 |

Every covered pixel has header `0x80011017` (simple slab, layout 7) in both. Headers differ only at silhouettes (1,106
pixels on against off, 2,466 on against on). With nothing bound, these are launch-to-launch differences.

**Timings.**

| Pass | OP4 §9 | Programs on (launches 1, 2) | Programs off (launch 3) |
|---|---|---|---|
| Evaluation | 0.980-1.058 | 1.076-1.135 | 1.109-1.137 |
| Deferred | 0.206-0.215 | 0.207-0.209 | 0.207-0.209 |
| Guide | 0.375-0.391 | 0.374-0.392 | 0.373-0.380 |
| Select | 0.283-0.291 | 0.278-0.287 | 0.281-0.286 |
| Denoise temporal | 0.663-0.675 | 0.563-0.575 (1), 0.658-0.664 (2) | 0.670-0.673 |

| Terrain pose | OP4 §9 | Programs on | Programs off |
|---|---|---|---|
| Evaluation, region off | 1.220 | 1.330-1.347 | 1.344-1.382 |
| Region pass | 3.092-3.113 | 3.121-3.168 | 3.204-3.228 |
| Evaluation, region on | 0.496 | 0.551-0.570 | 0.542-0.568 |
| Deferred, region off | 0.250 | 0.238-0.239 | 0.237-0.238 |

- Programs on and off measure the same, as they must with nothing bound.
- **Evaluation on the fixed path is 8 to 13% above the OP4 run**, programs on and off alike. The region pass is 1 to 4%
  above. Both runs were warm, on the same day, at the same poses. Not attributed: a host built before OP5 would be needed
  for an A/B in one session. Open.
- Denoise temporal moves between launches (0.57 in launch 1, 0.66 in launch 2, same settings). The +0.1 ms that the OP4
  check reported is launch-to-launch variation.

**Frame time** (median over the frames; both queues use one clock):

| Launch | Span, first begin to last end | Busy (union over both queues) | Graphics busy | Compute busy | Begin to begin |
|---|---|---|---|---|---|
| OP0, on (1) | 11.50 | 10.31 | 3.37 | 6.99 | 11.72 |
| OP0, on (2) | 11.41 | 10.21 | 3.42 | 6.83 | 11.61 |
| OP0, off (3) | 11.45 | 10.28 | 3.40 | 6.91 | 11.66 |
| Terrain, on (4) | 11.42 | 10.20 | 3.37 | 6.81 | 11.63 |
| Terrain, off (5) | 11.03 | 9.88 | 3.38 | 6.46 | 11.23 |

- Frame time does not move with programs at the OP0 pose: on 11.41-11.50 against off 11.45.
- Between two launches with identical work (4 and 5, nothing bound) the frame differs by 0.4 ms (3.5%). Frame-level A/Bs
  need several launches.
- The busy union is close to graphics busy plus compute busy: the queues barely overlap in SARP's frame. So queue-overlap
  attribution should be small here. The fixtures gap of stage 2b cannot be checked on SARP until content binds.
- The timeline method is a usable frame-level measure: `BASICRENDERER_GPU_TIMELINE_PATH` and
  `BASICRENDERER_GPU_TIMELINE_FRAMES=first:count`, then the span and busy union per frame. `frametime.py` in the session
  scratchpad does this.

**Record pool.** No launch grew the pool. It stays at its initial 64 KiB, programs on and off. The OP4 check's 172 MB
screen-sized pool is gone.

**Bad demand readback.** Not seen in five launches: no `record pool grown`, no 0xE0000000 demand, no `ExternalClient
submission failed`. Nothing is bound in SARP, so SARP cannot reproduce it until binding works.

### Stage 2c: every admission offers rows to programs; the record cursor (done 2026-12-09)

What landed:

- **One offer for every admission path.** `MaterialManager::ApplyMaterialRowArtifactLocked`, where every row lands (the
  batched usage commit that static import and SARP use, and a flushed material's row reservation), calls
  `OfferRowToContentPrograms`. The offer is a posted mutation: binding compiles, and the apply runs under the registry
  lock. When it runs it skips a row that a newer row, a retirement or a slot reuse has replaced; the newer row makes its
  own offer. `FlushDirtyMaterial` no longer binds directly. The rows carry what the offer needs:
  `MaterialUsageBatchEntry` and `MaterialRowArtifact` gained `programSource` and `name`, filled by
  `CaptureMaterialUsage` and by the flush. `BindContentProgram` takes the name, description and slot instead of the
  `Material`.
- `LogContentProgramStats`' change key includes `noDescription`.
- **The record cursor is zeroed when it is created.** Its life: `ClearMaterialCountersCS` sets word 0 to 0 each frame;
  `BlockOffsetsCS` moves it past the program bins' records and stores the start in word 1; the fixed writer's complex
  waves add to word 0; `RequestDemandReadback` copies word 0 after the next graph that runs. Nothing wrote the buffer
  before the first classification. In the failing launch the pool grew to 16 GB at 33.020 s, while the first frame that
  carried the material passes was still being submitted (it finished at 33.126 s). So the readback had copied an
  unwritten buffer: 0xE0000000 was whatever the new allocation held. The buffer is a persistent host buffer that never
  reallocates, and only one readback is in flight at a time, so no stale slot was involved.
- A CPU check in addition: a demand above 2^30 words (4 GiB), more than any frame asks for, is refused with a logged
  error rather than allocated.

Demo check (fixtures and stress, programs on): 19 rows bind through the new offer path (`4 programs, 19 rows live`),
and the timings match stage 2b. The demo does not use batched admission. Its static models are flushed, and
`StaticImportRuntime`'s material batches come only from an extension (SARP). So the batched commit is reached here only by
code: it calls the same apply, and so the same offer. SARP's SaveLab census is its end-to-end check. No unit test can
reach it: `MaterialManager` needs a device, and the GPU tests do not build one.

Fixed-path evaluation against OP4 (the SARP check's 8-13%): not reproduced in the demo. Programs off, this build:
fixtures 0.674-0.681 ms, stress 3.827-3.864 ms, against stage 2b's 0.673 and 3.944 (Materials_Renderer_Storage.md §8).
The fixed kernel's changes since the OP4 SARP check are a refactor: the target writes and the identity loop moved to
`materialSurfaceIdentity.hlsli` unchanged. Classification gained a program-binding lookup that runs only when rows
are bound (none in SaveLab). The scans gained the record bases, in passes outside the evaluation pass. The terrain
region pass has not changed since the OP4 SARP check, yet it measured 1-4% higher, and identical SARP launches differ by
3.5% in frame time. So the 8-13% is most likely session and scene drift, not code. What the demo cannot show is SaveLab's
bin count (908 tables, 549 under 64 pixels). A same-session SARP A/B against a host built at BR 8909499c would settle it.

Tests: 32 CPU `Slab*`/`Material*` and 8 `Materials(Codegen|Surface)Gpu` tests pass.

### Stage 2c SARP check (2026-12-09)

Host built at BR 62c4ad9c, SARP 0733512, deployed 21:26, preprocessed 21:33. SaveLab, stochastic lighting, no path
tracing, radius 20, 1711x1048. Two poses at the stage 2 position: the OP0 pose (pitch -16.5) and the terrain pose
(pitch -50). Nine launches: three programs on and two off at the OP0 pose, one on and one off at the terrain pose. Each
launch took captures, a profile and a GPU timeline. Timings come from the statistical profiler and the timeline only.

**Programs bind.** The final count is 11 or 12 programs and 5,157-5,161 rows live, 0 pending. The program set varies
between launches: one launch added a twelfth program with a one-row material. Rows per program are close to the same in
every launch. The four largest take 3,250-3,570, 960-1,270, 375-390 and 185-200 rows; the other seven take 1-22 each.
Bin numbers vary between launches; the largest program always lands in bin 2.

**Gaps.** 140-155 rows stay on the old path: height 139-154, object_triplanar 45-50 (rows can have both), terrain 1.
Glint 0, failed 0, no description 0.

**Bind cost and compiles.** The first launch after the preprocess compiled 11 program shaders (11 shader-store misses).
Its binds took 4,353 ms of converting and compiling, `BR.Pipeline.Build` took 6.78 s, and it was ready at 11.9 s. The
second launch compiled 1 (the twelfth program) and the third none. Binds still took 3.4 s in both, because converting
and compiling the descriptions runs on every launch. Ready at 10.5 s and 9.9 s, against 7.3 s and 7.7 s with programs
off. **The preprocess does not warm program shaders**, so the warm-load gate fails on the first launch. And even warm,
programs on is 2-3 s slower to ready.

**Census.** Bin pixels cannot be counted: no row-to-bin map is read back, and content binds do not log their row. Rows
per program are above. Per frame at the OP0 pose: 912-915 material tables, 557 under 64 px (8,300-8,500 px in all).
At the terrain pose: 371-377 tables, 144-147 under 64 px. Terrain is one table: 45% of covered pixels at the OP0 pose,
55% of the frame at the terrain pose. All covered pixels have the simple header 0x80011017. No complex pixels.

**Defect: terrain loses its base colour in three of four programs-on launches.** In c_on1, c_on2 and the terrain-pose
launch, every terrain pixel (family 2) has base colour 0. Off launches have a mean of 0.027 (OP0 pose) and 0.023
(terrain pose). Normals differ too: mean |d| 0.37-0.42 against off, where two off launches differ by 0.155. Object and
LOD families match the off launches exactly. The lit image is 5-11% darker. c_on3 is correct (base 0.0274 against
0.0274). With the terrain region pass on, region-evaluated terrain normals are 43.8% exact, but base colour is still
0.61 of off. Terrain is a gap row, so it should stay on the fixed path. Two leads, neither checked in code:
- `OfferRowToContentPrograms` checks the slot under the registry lock, then binds after releasing it. Retirement frees
  the slot at once but posts its `UnbindRow` later. A row binding can therefore outlive its material if the terrain row
  reuses that slot. Terrain's row number differs in every launch (869, 1367, 1324 bad; 1427 good).
- Program bins come from `AcquireCompileFlagsSlot`, the registry the fixed path also uses. A program bin that aliases
  terrain's fixed-path slot would give the same result.
A readback of terrain's binding words (`m_bindingWords[2*row]`) would tell the two apart.

**Timings, programs on against off (ms, ranges over launches).** OP0 pose: evaluation 1.107-1.165 on, 1.126-1.153 off;
deferred 0.187-0.215 on, 0.207-0.216 off; guide 0.365-0.393 on, 0.373-0.384 off; select 0.269-0.289 on, 0.279-0.283
off. Terrain pose: evaluation with region off 1.314-1.320 on, 1.328-1.350 off; region pass 3.153-3.171 on, 3.184-3.188
off; evaluation with region on 0.548-0.550 on, 0.535-0.574 off. No pass moves beyond launch noise. Launches fall into
two states regardless of programs: trace 0.246 with temporal denoise 0.54, or trace 0.21 with temporal denoise 0.67.
The fixed-path 8-13% seen in the OP4 SARP check does not appear: evaluation is flat on against off.

**Frame time (timeline, median span).** On: 11.32, 11.71, 11.92 ms. Off: 11.42, 11.45 ms. Terrain pose: 11.09 on,
11.06 off. The on mean is 11.65 against 11.44 off, but the on spread covers the off values. Inconclusive within about
2%. Note that the bad launches evaluate terrain wrongly, so their timings are not of correct output.

**Pool and errors.** No `record pool grown` line: the pool stays at 16,384 words (64 KiB). No `record cursor read
back` error, no 0xE0000000, no refused demand, no bind warning in any launch.

### Stage 2d: slot reuse ordered with retirement; binding off the critical path (done 2026-12-09)

**The terrain defect: cause.** In `DecrementMaterialUsageCount`, a material retiring off the acceptance domain returned
its slot to the free list at once. Its retirement was posted to run later: unbind the program row, mark the upload
signature invalid, and journal the zero row. In between, a new owner could take the slot, and its row could land
(`ApplyMaterialRowArtifactLocked` runs from a commit task that does not drain posted mutations). The late retirement then
journalled a zero row over the new owner's row and unbound its program row. A zero row gives base colour 0 and wrong
normals.

This fits the SARP check: terrain went bad only on reused slots (869, 1367, 1324) and stayed good on a fresh one (1427).
Programs make the window wide: with programs on, the acceptance domain spent 3.4 s on binds, so posted retirements
waited longer. The same race exists with programs off, just narrower. Neither lead in the check was the cause. Program bins
use the registry's slots, but slots are never reclaimed and the program key (bit 63) collides with no compile flag.

**The fix.**
- A slot returns to the free list only after its retirement has run (`ReleaseRetiredMaterialSlot`). On the acceptance
  domain this happens right after the inline retirement. Otherwise it happens at the end of the posted retirement.
- A cancelled reservation frees its slot through a posted mutation too. That puts the free after any retirement already
  posted for the material.
- A posted retirement whose slot stayed with a queued admission is skipped if that admission committed meanwhile (the
  material is live in the slot again).
- Because a slot cannot change owner until its retirement has run, an offer's check stays true until the acceptance task
  that made it ends. This closes lead (a) as well.

Not reproduced in the demo: its retirements run on the acceptance domain, where the race cannot occur. No test can reach
it without a device: the slot logic lives in `MaterialManager`.

**Binding off the critical path.** `OfferRowToContentPrograms` posts the offer. The offer queues a job
(`EnqueueContentCompile`). Up to four background workers (`SubmitCpu`, Background lane) convert and compile the job
(`CompileContentProgram`, pure), then post the result. `ApplyContentCompileResult` checks the row again (same material,
same revision, still live; `ContentRowCurrent`), then counts the outcome and binds or unbinds. Only HLSL generation for a
new program and `BindRow` run on the acceptance domain. Until its result is bound, a row renders on its variant's bin.
So the 3.4 s of converting and compiling no longer holds up row admission, and it runs about four times wider. The log's
"ms converting and compiling" is now worker time. No disk cache was added: with binding off the critical path, a cache
would save CPU but not readiness. Revisit if SARP readiness is still behind.

**Warming program shaders.** No change was needed. Program pipelines are recorded in the compile manifest like any
bundle: the deployed manifest holds 12 `MATERIALS_EVALUATE_PROGRAM` lines. Their generated sources persist in the
renderer folder (`generated/MaterialsPrograms`, 12 files). The preprocessor registers the same include prefixes
(`RegisterRendererShaderIncludePrefixes` from `PSOManager::initializeShaderCompiler`), so its replay compiles them. The
stage 2c first launch compiled 11 because that was the first time programs bound in SaveLab: the preprocess before it had
no program lines to replay. From the next preprocess on, a program is compiled at runtime only the first time its content
appears. A program generated for new content, or after a generator version change, still compiles once at runtime.

Demo check: 19 rows live through the worker path, timings as stage 2c. Images, programs on against the warm off captures
(fixtures and gltfext, deferred and stochastic): tile_max 0.013-0.035, mean_ratio 0.9999-1.0003.

### Stage 2d SARP check (2026-12-09)

Host built at BR 7c82bf32, SARP 734f003, deployed 21:50, preprocessed 21:55-21:57. SaveLab, stochastic lighting, no
path tracing, radius 20, 1711x1048, the stage 2c poses. Nine launches: five programs on and two off at the OP0 pose,
one on and one off at the terrain pose. Each took captures, three profiles (four at the terrain pose) and a GPU
timeline.

**Terrain: no longer black, but wrong in four of six programs-on launches.** Base colour 0 is gone. Instead, some
terrain areas show a white, snow-like layer where the off launches show dirt, river bed or grass. Share of terrain
pixels more than 0.1 brighter than the off capture:

| Launch | Brighter > 0.1 | Terrain base mean (on / off) |
|---|---|---|
| d_on1 | 0.33% (a patch near the distant mountains) | 0.0282 / 0.0274 |
| d_on2 | 0.00% | 0.0274 / 0.0274 |
| d_on3 | 3.36% (the river bed) | 0.0356 / 0.0273 |
| d_on4 | 1.61% | 0.0321 / 0.0273 |
| d_on5 | 0.05% | 0.0275 / 0.0273 |
| dt_on (terrain pose) | 34% | 0.118 / 0.0227 |
| d_off1 against d_off2 | 0.00% | 0.0273 / 0.0273 |

No pixel is darker. Object and LOD families match the off launches. In dt_on the error is the same in its first capture
(at 12 s) and its last (at 25 s), so it does not settle. All three off launches are correct. The log does not differ:
one "close-landscape material active" line, the same counts in every launch, and no terrain warning. The look (whole
regions switched to one bright layer) suggests a terrain layer resolving to the wrong texture or material row, rather
than a zero row. Not checked in code.

**Program shaders: the preprocess drops them, the store keeps them.** The preprocess's manifest replay
(`PSOManager::PrecompileRecordedShaderBundles`) dropped 11 `MATERIALS_EVALUATE_PROGRAM` bundles: "Recorded shader
bundle no longer compiles, dropped ... 'MaterialsPrograms/p_....hlsli' file not found". The generated sources are under
the renderer's folder (`<SARP Renderer>/generated/MaterialsPrograms`, 12 files). But `br::shaderstore::SourceRoot()` is
the exe's folder, and the preprocessor runs from `build/ninja-renderer-host/BasicRenderer`, whose
`generated/MaterialsPrograms` holds other programs (the demo's). The one line kept, `p_6aa4e0aae18e2dd1`, exists in
both folders. So stage 2d's statement that the replay compiles program bundles does not hold for SARP. Each launch
records the lines again: the manifest had 1 program line after the preprocess and 12 after these launches.

No launch compiled a program, because the shader store still held the artifacts from the stage 2c launches. Every
launch had 0 compiled and 215-235 hits. That is warm by luck. After a shader edit that changes program dependencies,
the preprocess will not rebuild program shaders, and the first launch will compile them.

**Readiness.** Programs on at the OP0 pose: 7.9, 7.6, 7.4, 7.7, 8.2 s (mean 7.8). Off: 7.5, 7.4 s, and 7.3 and 7.7 s in
stage 2c. The stage 2c gap of 2-3 s is gone; what remains (about 0.3 s) is within noise. The gate passes at this pose.
Terrain pose: 11.5 s on against 8.0 s off, one launch each. Binds finished 2.3 s after the shader store opened, apart from 52
late rows 4 s after that. Readiness waits on placements, not binds, so binds do not explain this outlier. One launch
is not enough to call it.

**Binds.** Worker time "converting and compiling": 3,828-4,232 ms for 5,157-5,158 rows. Wall time from the first to the
last content log line: 1.0-1.7 s at the OP0 pose. Rows render on their variant's bin until bound.

**Programs, rows, gaps.** 10-12 programs (one launch 10, four 11, the terrain launch 12). 5,157-5,158 rows live, 0
pending. Gaps: 152-158 rows (height 151-157, object_triplanar 47-53, terrain 1). Glint 0, failed 0, no description 0.
Per frame: 921 tables, 565 under 64 px at the OP0 pose; 371 and 143 at the terrain pose.

**Per-pass timings (ms, means of three profiles per launch).** OP0 pose, on (five launches) against off (two):
evaluation 1.115-1.207 against 1.117-1.157; deferred 0.206-0.212 against 0.207-0.209; guide 0.371-0.393 against
0.372-0.381; select 0.276-0.294 against 0.282-0.287. Temporal denoise splits launches into the two known states
(0.565 or 0.665) regardless of programs. Terrain pose, on against off: evaluation with region off 1.323-1.374 against
1.335-1.336; region pass 3.097-3.150 against 3.160-3.169; evaluation with region on 0.544-0.558 against 0.569-0.578.
No pass moves beyond launch noise.

**Frame time (timeline, median span).** On: 11.35, 11.49, 11.36, 11.46, 11.35 ms (mean 11.40). Off: 11.31, 11.43 ms
(mean 11.37). Terrain pose: 11.00 on, 11.18 off. Flat within 1%.

**Pool and errors.** No `record pool grown`: the pool stays at 16,384 words. No cursor error, no 0xE0000000, no
refused demand, no "does not bind" or "does not compile" warning, no device removal.

### Stage 2e: terrain pages baked before their layers bound; the preprocess finds program sources (done 2026-12-09)

**The bright terrain: cause.** The bright pixels are the terrain layer fallback colour, not another layer or material
row. In dt_on, the most common base colour among the wrong pixels is (0.451, 0.420, 0.365), which is
`TerrainLayerGPU::fallbackColor` (0.45, 0.42, 0.36). The rest are blends of it with neighbouring layers. Terrain does not
read material rows: its layers are texture descriptors and streaming ids. So the hypothesis (a program repacking a layer's
row) does not apply, and content programs touch no terrain texture.

The mechanism is in the terrain module. `SetActiveTerrain` uploads the layers with no descriptors (the log says
`boundDiffuse=0 immediateDiffuse=0/65`). The terrain state artifact (`TerrainStateArtifacts.cpp`) fills each layer's
descriptor once that texture's binding is published. Until then, a layer renders its fallback colour, a flat normal and no
height. RVT page generation baked such pages as complete: an unbound layer named no texture to the request observer, so the
page recorded no deficit, and `TerrainRvtRefreshStalePagesCS` never re-rendered it. The page kept the fallback colour for
good. That is why the error is blocky (RVT pages), stable over time, and varies by launch (which pages were generated
before which bindings landed). Programs on make the window wider: the acceptance domain and the state graph are busy with
5,000 binds in the first seconds, so the terrain state's binding rebuilds trail page generation. Off runs had the same
race with a narrower window.

**The fix (terrain module).** `TerrainRvtNoteUnboundLayer` (`terrainTextures.hlsli`) runs for each layer the generation
reads (the material loop, both height loops in `terrainCommon.hlsli`). A slot whose descriptor is still
`TERRAIN_INVALID_DESCRIPTOR` while its streaming id names a texture is noted as a deficit: no image, coarsest mip wanted,
so it ranks below real deficits. The refresh pass then re-renders the page once that texture has an image. If the binding
has still not landed, the re-render notes it again. Outside generation the function is empty, since nothing is cached.

Other fixes considered:
- Invalidate the whole RVT on each terrain state revision. Bindings arrive in many revisions during load, so this would
  regenerate everything many times, and it would hurt readiness.
- Resolve unbound layers through the streaming table in the shader. The sampler index is also missing until binding,
  and every sampling site would change. The deficit marks exactly the pages that need it.
Residual risk: a texture whose image is resident but whose binding never lands would be re-rendered every frame it is
seen, within the refresh budget. Nothing produces that state today.

**Program sources for the preprocess.** Generated program files live under the shader source root of the process that
bound them (`<exe folder>/generated/MaterialsPrograms`). The shader store records files inside its source root by
relative path, so the preprocessor (another folder) must have the same files at the same relative path to produce the
same keys. Pointing it at the runtime's folder would not work: that folder is outside its root, so the store would record
the absolute path and the keys would differ from the runtime's. The fix keeps program sources with the manifest:
- `BrMaterialProgramTable::EnsureProgram` also writes each program file to `<cache root>/shaders/MaterialsPrograms`,
  beside `compiled_bundles.txt` (same content-keyed, write-once rules, through a second `MaterialProgramSources`). A
  failure there is a one-time warning; binding does not depend on it.
- `br::assets::PrecompileRecordedShaderArtifacts` first calls `RestoreArchivedMaterialProgramSources`. It copies each
  archived `p_*.hlsli` that is missing from this process's `generated/MaterialsPrograms` (temporary file, then rename).
  A file already present is left alone. Files are named by content, so one with other bytes is only counted in the log.
The preprocessor already uses the runtime's cache root, so it finds the archive with no new setting. The archive fills as
the runtime binds programs. The 12 programs bound before this change are archived on the next launch. So the first
preprocess after redeploying still drops them, and every one after a launch replays them.

Checks: CPU 32/32, GPU 8/8. `TerrainRvt.hlsl` (generation, refresh, resolve) compiles with dxc. Neither fix is exercised
by the demo: it has no streamed terrain and replays nothing. The SARP check is the test.

### Stage 2e SARP check (2026-12-09)

Host built at Terrain a55705e, BR 0ebdd29d, SARP f3aed40, deployed 22:21. Sequence: one programs-on launch to archive
the programs, then `scripts\sarp_mo2_preprocess.cmd` (22:22-22:27), then nine measured launches. Five programs on and
two off at the OP0 pose, one on and one off at the terrain pose. Same settings and poses as stage 2d.

**The archive launch** was the first after the deploy. It compiled 2 shaders and absorbed 42, because 44 had a changed
dependency (terrain shaders). It did not become ready within 42 s: 45,581 placements stayed pending and 5,236 CLod groups
stayed in flight. Only 9 programs were seen and 4 went live before it exited. It archived 9 program files to
`cache/shaders/MaterialsPrograms`. After the preprocess, no launch repeated the stall. I did not investigate it.

**Preprocess.** The 8 archived files that the preprocessor's folder lacked were restored before the replay: they are in
`build/ninja-renderer-host/BasicRenderer/generated/MaterialsPrograms`, dated 22:22. But the log has no "restored N
generated program files" line. 3 program bundles were still dropped ("file not found"): p_2111afa87eb78d0f,
p_46baa28b72baee7d and p_e6d049ca33aeda6d. These were recorded in the manifest by stage 2d launches, but the archive
launch never bound them, so they were not archived. The manifest has 9 program lines after the preprocess. The replay
resolved 433 bundles: 37 compiled, 99 absorbed, 3 failed.

**Terrain is correct in every launch.** Share of terrain pixels more than 0.1 brighter than the off capture: 0.00% in
all five on launches and at the terrain pose (both captures). The off launches against each other and against the
stage 2d off launches: 0.00%. No pixel over base 0.3 anywhere (stage 2d's dt_on had 16%).

**Compiles.** 0 in every measured launch: 208-226 hits, and 16 absorbed in the first one (compiled by the preprocess).
The preprocess warmed the program shaders.

**Readiness.** Measured from the script's start, programs on: 8.1, 9.3, 7.6, 10.0, 7.6 s. Off: 7.3, 7.4 s. Two on
launches (9.3, 10.0) started late: the control pipe first answered at 7.0 and 7.6 s, against 5.3 s in the others. So the
host started late, which is MO2 launch overhead, not programs. From the first pipe answer to ready: on 2.8, 2.3, 2.3,
2.4, 2.3 s (mean 2.4); off 2.0, 2.1 s. Terrain pose: 2.4 s on against 1.9 s off. Programs on costs about 0.3-0.5 s.
That is within the noise of single launches. A wider sample is needed to call it zero.

**Binds.** Worker time 3,669-3,983 ms. Wall time from first to last content log line: 1.2-1.8 s.

**Programs, rows, gaps.** 9-12 programs, 5,156-5,160 rows live, 0 pending. Gaps: 152-157 rows (height 151-156,
object_triplanar 47-52, terrain 1). Glint 0, failed 0, no description 0.

**Per-pass timings (ms, three profiles per launch).** OP0 pose, on against off:
- Evaluation: 1.143-1.191 against 1.118-1.159. The on mean (1.168) is about 3% above the off mean (1.133), at the edge
  of launch noise. Stage 2d showed the same spread.
- Deferred: 0.199-0.216 against 0.207-0.209.
- Guide: 0.367-0.384 against 0.372-0.379.
- Select: 0.276-0.294 against 0.276-0.286.

Temporal denoise again splits launches into the 0.56 and 0.66 states, independent of programs. Terrain pose, on
against off:
- Evaluation with the region pass off: 1.333-1.343 against 1.331-1.375.
- Region pass: 3.209-3.211 against 3.181-3.198.
- Evaluation with the region pass on: 0.568-0.572 against 0.544-0.571.

**Frame time (timeline, median span).** On: 11.42, 11.25, 11.20, 11.40, 11.38 ms (mean 11.33). Off: 11.40, 11.37 ms.
Terrain pose: 11.02 on, 11.03 off. Flat.

**Pool and errors.** No `record pool grown`: the pool stays at 16,384 words. No cursor error, no 0xE0000000, no refused
demand, no "does not bind" or "does not compile" warning, no device removal.

### Stage 3a: unbind, program reference counts, bin reclamation (done 2026-12-09)

Stage 3 is split into 3a-3g (§3). 3a gives programs and bins a lifetime.

**Decisions.**
- A program counts its instance rows. An instance row has three kinds of user: a pending binding, a material row's
  target, and a material row's live binding. Each holds one use. The last use frees the instance row and lowers the
  program's count.
- A program with no instance rows retires after a grace period, counted in commits. The default is 600
  (`BR_MATERIAL_PROGRAM_RETIRE_COMMITS`, at least 8 so the frames in flight are past). Streaming content often comes back
  soon; the grace period keeps its program warm.
- Retirement releases the registry slot (`Release`, then `Reclaim`), zeroes the bin's record words and drops the
  pipeline. The program's file key is forgotten, so a later bind of the same source makes a new program. Its pipeline
  comes from the shader store, so that is cheap.
- `Reclaim` only takes program keys (bit 63). Variant slots keep their old rule: never reclaimed. `Acquire` reuses a
  reclaimed slot before taking a new one. The published active list is rebuilt every commit, so a reused slot cannot
  carry stale classification.
- `MaterialInstancePool::Remove` frees a row. `Add` reuses a free row of the same layout (block bytes and role count)
  in place. Rows of other layouts are not reused; the pool does not compact.
- The demo never retires a material: `Scene::ReleaseModel` releases instances, not materials. `material.unbind {name}`
  (`Renderer::UnbindMaterialPrograms`) unbinds rows the way a retirement does, and stands in for it in tests.
  `material.programs` reports the table's counts.

**Gate.** `Scripting/Scenarios/Materials/ProgramLifetime.cs` with `BR_MATERIAL_PROGRAM_RETIRE_COMMITS=60`: four spheres
bind 3 programs in bins 4-6. Unbinding frees 4 instance rows. The programs retire about 50 frames later and release
bins 4-6. `material.set` binds the rows again: 3 programs in bins 6, 5, 4, the instance pool stays at 4 rows, and no bin
lies past the first placement's. Passed in 3.8 s. Before `Reclaim`, the same scene took bins 7-9.
`MaterialsCodegenGpuTests` checks that a removed instance row comes back in place with identical bytes.

**Preprocess log fixes (from the stage 2e SARP check).**
- The preprocessor runs spdlog at warn, so the restore count never showed. `PrecompileRecordedShaderArtifacts` now
  returns counts (`RecordedShaderArtifacts`), and the SARP preprocessor prints `Describe()` on stdout.
- A manifest line whose generated program source is missing (recorded by an older build, never archived) is now
  classified before compiling. It is counted as "program source not archived" and logged at info, not as a failure.

**Tests.** CPU 32/32, GPU 8/8.

### Stage 3b: glints (done 2026-12-09)

**What changed.**
- The program host defines `MATERIALS_HOST_GLINT_WORDS` (`materials_program_host.hlsli`, `MaterialsProgramGlintWords`).
  It encodes the closure's glint parameters at the pixel's UV set 0 footprint: `SlabEncodeGlint(SlabGlintPrepare(...))`,
  as `materialSurfaceWrite.hlsli` does for the fixed path.
- `MaterialManager` no longer keeps glint materials on the fixed path. The `Glint` outcome and the log's "glint" count are
  gone. The log now reads "old path: gaps N ..., failed N, no description N".
- New gap `glint_footprint` (`DescriptionGraphGap::GlintFootprint`).

**Decisions.**
- The footprint is UV set 0, untransformed, in D3D texture space. The fixed path uses the base colour's UV set and the
  material's UV transform. When those differ from set 0 untransformed, the description keeps the fixed path (the gap).
  So every program glint matches the fixed path's lattice, with no change to the language.
- Moving the footprint into the program (a `glint_texcoord` input on `br_slab`) is left for stage 4 or later. Then the
  gap goes away.

**Gate.** `MaterialBaselines.cs`, glint scene, deferred_vsm and stochastic, two repeats each, programs on against off
(`BR_MATERIAL_PROGRAMS=0`). All 5 rows bind (3 programs, gaps 0).
- Whole image: mean_ratio 0.99993-1.00004. tile_max 0.04-0.75 on against off; 0.19-0.34 off against off and on against on.
  The tile maxima are single sparkles that move between launches.
- Per sphere (box around each sphere), mean luminance on/off ratio: metal 1.00000-1.00007, sparse 1.00003-1.00027, dense
  0.99978-1.00008, coated 0.99911-1.00089. Off against off: 1.00000-1.00048. Sparkle pixels (above 3x the box median)
  agree in count to 0.1% and overlap 98.6-99.9%, as off against off.
- Slab headers: glint spheres carry the same header words on and off. 824-1,623 pixels differ, all on silhouettes.
- Pass: the glints run through programs and match the fixed path within launch noise.

**Tests.** CPU 32/32, GPU 8/8. No new test: the kernel's glint path is the existing slab variant code, and the host hook
is checked in-app.

**SARP.** SaveLab has 0 glint rows, so nothing should change apart from the log line, which no longer has "glint N".

### Stage 3c: the GPU record encoder for registered kinds (done 2026-12-09)

**What changed.**
- A registered kind's HLSL struct now also defines `uint4 EncodeRecord(float4 parameters, uint count)`. It is the twin of
  `ClosureKindModel::EncodeRecord`: the record of the first `count` parameters, bit for bit. The example kind
  (`externalDiffuse.hlsli`) implements it.
- `GenerateRegisteredKindsHlsl` writes the dispatch `SlabExtensionEncodeRecord(kind, parameters, count)`. The materials
  module's stub has it too (it returns zero).
- The program generator emits `kClosureRecordComponents`: per closure slot, how many record floats the kind's schema
  has. Generator version 5.
- The kernel (`materialKernel.hlsli`) encodes each registered closure's record after the pending merges. From the form
  on, `MaterialsClosure.record` holds the record, as the fixed path's slab row does. Storage and lighting are unchanged.

**Decisions.**
- Encode in the kernel, not in the generated surface. The reference lerps a registered kind's record inputs in parameter
  mode and encodes after, so the encode must come after the merges. The generated surface keeps its inputs, so the
  codegen tests still compare inputs.
- The count comes from the program, not the kind: a document declares the kind's record inputs, and `EncodeRecord`
  treats missing ones as defaults (the example kind reads two parameters as a grey tint).

**Gate.**
- WARP, `SlabKindGenericGpuTests`: per registered kind, six parameter sets (0 to 4 parameters, some out of range). The GPU
  record equals `EncodeRecord` bit for bit, and `FromBase` with the GPU's record equals the CPU's (worst 4e-8). Passed.
- In-app, `Scripting/Scenarios/Materials/ProgramKinds.cs` with `kind_programs.mtlx`: the kinds scene, captured twice on the
  fixed path, then with the two EXTERNAL_DIFFUSE spheres bound to programs that describe the same materials. The program
  inputs are out of range on purpose (sigma 1.7, tint 1.3 and 2.0), so they only match when the record is encoded.
  deferred_vsm, `BR_EXAMPLE_MATERIAL_KINDS=1`:
  - bound against fixed: tile_max 0.016, mean_ratio 0.99976; fixed against fixed: tile_max 0.012, mean_ratio 1.00007.
  - Sphere means equal to 4 digits: clay (0.6759, 0.4488, 0.3007), tinted (0.2452, 0.4097, 0.2806).
  - Negative control, the kernel copying the inputs instead: the tinted sphere becomes (0.2452, 0.5328, 0.5618).
  - A green albedo in the program turned the sphere green, so the programs drew those pixels.
- The kinds scene's content materials still take the fixed path (gap `extension_kind`). Converting glTF kind materials to
  programs is stage 4. Until then the scenario binds programs by material name.

**Tests.** CPU 32/32, GPU 9/9 (the codegen and surface tests, and `SlabKindGenericGpuTests`).

**SARP.** No SARP material uses a registered kind. The generator version changed, so every program file gets a new name
and recompiles once. Expect the archive and the preprocess to carry the new files (stage 2e).

### Stage 3d: per-frame dynamic records, time and frame (done 2026-12-09)

**What changed.**
- Dynamic record format (`Materials/MaterialDynamicRecord.h`, `materialDynamicRecord.hlsli`). Row 0 is a presence mask: bit w
  says data word w is set (up to 128 words). Rows 1 on hold the data in the class's constant layout.
  `PackDynamicRecord(layout, values)` builds one.
- The generated program passes the slot's own byte offset to `MaterialsHostLoadDynamicRow` (it passed the row's).
  The host returns false for a slot the record does not set, and the program reads that slot's default. Generator
  version 6.
- `PerFrameCB` has `materialTimeSeconds` (offset 200, a padding word before). It is the sum of the frame times since start,
  kept in double and wrapped at 16384 s. `ResourceManager::HoldMaterialTime` holds it; `Renderer::HoldMaterialTime` exposes it.
- The host (`materials_program_host.hlsli`) answers the `time` and `frame` inputs: `materialTimeSeconds` and `frameIndex`
  (the total frames rendered). The kernel input carries the instance row, so the host finds the sample's record.
- The program table keeps dynamic values per material row (`SetDynamicValue`) and uploads two tables:
  `Materials::Programs::DynamicOffsets` (per instance row, the record's first row, or ~0) and `Materials::Programs::Dynamic`
  (the records). A record is packed in the layout of the program the instance row belongs to.
- `Renderer::SetDynamicMaterialValue(name, slot, value)` and `MaterialManager::SetDynamicMaterialValue` set or clear a value
  for the materials named `name` ("*": all). Demo commands `material.time {seconds | release}` and
  `material.dynamic {name, slot, value | clear}`.

**Decisions.**
- Presence mask, not a full record. A controller sets only the slots it drives; every other slot keeps the program's
  default. The mask covers 128 words (512 bytes of slots); a slot past that always reads its default.
- Values are keyed by material row and slot name, not by program. They follow the row when it rebinds, and a program
  without that slot ignores them.
- The value is four floats. Integer slots take the first one truncated; booleans take first != 0.
- Records are rebuilt whole on each commit that changes. They are small and change only when a controller sets a value.
  A per-frame animation through `material.dynamic` costs one upload per change; animation that needs no CPU should use
  `time`.
- Time wraps at 16384 s, so float keeps about 1 ms of precision. Frame is the existing `frameIndex`.
- Rows that share one instance row (one `material.program` binding of several rows by name) share one record. The first
  row with values wins. Content bindings have an instance row per material row.
- Per-instance records (`instance.*`) are split out to 3d2. They need a record per object, found from the pixel's
  instance (CLod's object id), which is a different table from the per-material one here. Until then the host returns
  false and those slots read their defaults.

**Gate.**
- WARP, `MaterialsCodegenGpuTests`: `mapping_input_classes.mtlx` now has two per-frame slots (`material.uvOffset`,
  `material.uvScale`). The test sets every other slot of each dynamic class and leaves the rest absent; absent words hold a
  poison value (1234.5). GPU equals the CPU reference (surface 2.4e-7). Negative control, the test host ignoring presence:
  both cases fail (blend error 0.71).
- In-app, `Scripting/Scenarios/Materials/ProgramDynamic.cs` with `dynamic_programs.mtlx`, deferred_vsm. Two spheres scroll a
  texture: one by `material.uvOffset`, one by `time` times (1/32, 1/64). Per-sphere mean relative difference:
  - dynamic value (0.25, 0.125) and time held at 8 s, against both bound to the constant (0.25, 0.125): 0.0030 and 0.0034
    (the floor, unchanged, 0.0041). Whole image tile_max 0.016, mean_ratio 0.99992.
  - new value (0.5, 0.375) and time 16 s: 0.68 and 0.61. Both textures moved.
  - time released, two captures 120 frames apart: the time sphere 0.064, the value sphere 0.0031. Only time moved.
- The scenario first waits for the content path's own bindings of the new models. Otherwise they land after its
  `material.program` bindings and replace them.

**Tests.** CPU 32/32, GPU 9/9.

**SARP.** No SARP content uses `material.*`, `time` or `frame`. The generator version changed, so every program file gets
a new name and recompiles once; the archive and the preprocess carry the new files. `PerFrameCB` offset 200 is now used.

### Stage 3a-3d SARP check (2026-12-09)

Host built at BR 07fc55f4, SARP c304e53, deployed 23:35. Sequence: two programs-on archive launches, then
`scripts\sarp_mo2_preprocess.cmd` (23:39-23:44), then seven measured launches. Three programs on and two off at the OP0
pose, one on and one off at the terrain pose. Same settings and poses as stage 2e.

**Archive launches.** Neither was ready within its budget, and each ran 75-80 s, over the 60 s rule. The deploy left
the shader store and the CLod caches cold.
- First launch: the control pipe answered only at 38 s (121-126 shaders compiled at start-up), and only 3 programs
  were seen.
- Second launch: 9 programs, 5,156 rows live. 36,900 placements were still pending at 42 s.

Together they archived 9 new programs under generator version 6, in `cache/shaders/MaterialsPrograms`.

**Preprocess.** "Recorded renderer shader bundles: 433 resolved; 11 generated program sources restored from the
archive; 0 dropped because their program source was not archived (recorded by an older build); 12 dropped because they
no longer compile". The 12 are version-5 programs from earlier launches: "no member named 'kClosureRecordComponents'".
Dropping them is correct; they are the old generator's output. The manifest holds 9 program lines.

**Runtime compiles after the preprocess.** Two launches each compiled one program, both first seen in that launch:
p_86affa9c1f26679f in f_on1 and p_26c5a1dae01a538f in ft_on. The archive launches never bound them, so the preprocess
could not warm them. The other launches compiled 0. f_on1 and ft_on also absorbed 3 and 8 shaders ("dependency
changed", first changed file `shaders/include/structs.hlsli`). So the warm set is what the archive launches happened
to see. One archive launch per deploy does not cover SaveLab's program set, which varies by launch (9-11 programs).

**Retirement and gaps.** No "retired after N commits unused" line in any launch. Every content line reads
"(0 retired)", "0 instance rows free", "failed 0, no description 0". Gaps: 152 rows (height 151, object_triplanar 47,
terrain 1). There is no glint_footprint gap. 9-11 programs, 5,156 rows live, 0 pending.

**Terrain: correct in every launch (0.00% bright).** That holds for f_on1-3 against the off launches, off against off,
off against stage 2e's off, and the terrain pose with the region pass off. Family base means match to 4 digits.

**Defect: the region-pass capture in ft_on has black terrain.** The pass is the setting
`enableTerrainRegionMaterialEvaluation`, off by default.
- All 986,028 terrain pixels have header 0 and no valid record. The lit image is 41% darker (mean_ratio 0.589).
- The capture came 6 s after the toggle. The first region profile ("on") recorded no region pass at all, and the
  second (3.148 ms) did.
- The store's second "after shader compilation" line (8 absorbed, 1 compiled) landed about 0.4 s after the capture.
- So the region pipelines were being rebuilt, and until they were ready terrain was left unevaluated rather than
  falling back to the main evaluation.
- ft_off toggled after the same pipelines were in the store, and its capture is correct.

This looks like a transient while the region pipelines build, not a program defect. But it is a visible 6 s of black
terrain on a toggle, and the preprocess did not leave these pipelines warm.

**Readiness, from the first pipe answer.** On: 7.2, 2.7, 2.7 s; terrain pose 2.3 s. Off: 2.1, 1.8 s; terrain pose
2.0 s. f_on1 was the first launch after the preprocess. It waited about 6 s on 9,784 placements, with binds already
done, so it is not a program cost. Without it, on costs about 0.5 s, as in stage 2e. That is within single-launch noise.

**Binds.** Worker time 3,776-3,949 ms. Wall time from first to last content line: 1.0-1.1 s, and 5.6 s in f_on1, whose
last 18 rows waited on the one program compile.

**Per-pass timings (ms, three profiles per launch).** OP0 pose, on against off:
- Evaluation: 1.087-1.215 against 1.069-1.131.
- Deferred: 0.209-0.232 against 0.210-0.222.
- Guide: 0.371-0.428 against 0.375-0.392.
- Select: 0.284-0.325 against 0.277-0.295.

The high ends come from f_on1's first profile and f_on3's first profile. Temporal denoise is in its two states as
before. Terrain pose, on against off:
- Evaluation with the region pass off: 1.281-1.303 against 1.337-1.352.
- Region pass: 3.148 against 3.101-3.120.
- Evaluation with the region pass on: 0.555-0.563 against 0.564-0.576.

Within noise.

**Frame time (timeline, median span).** On: 13.35 (f_on1), 11.34, 11.52 ms. Off: 11.41, 11.52 ms. Terrain pose: 11.23
on, 11.29 off. f_on1 is an outlier across all its passes: its denoise ran at 0.68-0.72 ms, and it was the first launch
after the preprocess. Without it, the frame time is flat.

**Per-frame tables.** 919 tables, 560 under 64 px at the OP0 pose. All covered pixels have header 0x80011017 except the
ft_on region capture above.

**Pool and errors.** No `record pool grown`: the pool stays at 16,384 words. No cursor error, no 0xE0000000, no refused
demand, no "does not bind" or "does not compile" warning, no device removal.

### Test turnaround (2026-12-10)

The material test set (`ctest -R "^(Slab|Material)" -j16`, 46 tests) took 125 s. Now:

| Run | Before | After |
|---|---|---|
| Warm (nothing changed since the last run) | 125 s | 9.5 s |
| After a shader edit (DXIL cache cold) | 125 s | 26.5 s |
| Fully cold (both caches empty) | 125 s | 100.6 s |
| GPU tests on WARP (`BR_GPU_TESTS_WARP=1`, caches warm) | (all ran on WARP) | 19.5 s |

Where the time went. The slowest tests were not GPU-bound:
- Reference tables. The f64 reference (`SlabReference.cpp`) builds a GGX table per roughness and a FON table per sigma: 1025
  nodes of a 128 x 128 quadrature each. The lighting test alone built 452 GGX and 197 FON tables, about 400 CPU-seconds, on
  all 24 cores already. Threading the case sweeps cannot help that. MaterialDescriptionGraphTests, SlabFitTests and the
  surface tests' CPU halves were the same cost.
- DXC. Some test shaders take 5-19 s to compile, every run.
- WARP. 1-13 s per dispatch.

What changed:
- Reference tables are cached on disk (`%TEMP%/slab_reference_tables`; `SLAB_REFERENCE_CACHE` sets the directory, "off"
  disables it). A file is used only when four of its nodes, recomputed now, equal the stored ones bit for bit. So a change to
  the quadrature, or a different build of it, rewrites the file. The renderer's compiler also builds these tables (the fit
  check's `NormalFormModel`), so binds get the cache too. Shipping hosts do not write to %TEMP%: `Renderer::Initialize` and
  SARP's preprocessor install `slab::SetReferenceTableCacheProvider`, which puts the tables at
  `<cache root>/slab_reference_tables`, beside the shader cache. The order is `SLAB_REFERENCE_CACHE`, then the provider,
  then %TEMP% (tests and tools).
- The GPU test harness (`SlabGpuHarness.h`):
  - caches DXIL (`%TEMP%/br_gpu_tests_dxil`; `BR_GPU_TESTS_DXIL_CACHE`). An entry lists every included file with its
    content hash.
  - runs on the hardware GPU. `BR_GPU_TESTS_WARP=1` runs on WARP, the cross-check. One device per process.
  - lets hardware dispatches from several threads overlap. WARP stays serialized (its JIT crash).
  - passes t0's byte size as a root constant (b0 space9, `tests/data/slab_gpu_test_count.hlsli`). Root SRVs carry no size:
    `GetDimensions` on them returned the size on WARP and 0 on NVIDIA, so seven test shaders ran no cases on hardware.
  - Debug aids: `BR_GPU_TESTS_DEBUG_LAYER=1` (D3D12 debug layer, messages printed), `BR_GPU_TESTS_GUARD=1` (64 KiB of NaN
    after every input, to catch reads past the end), `BR_GPU_TESTS_DXC_ARGS` (extra DXC arguments, such as -Od).
- `slab::ParallelFor` (`SlabCore/ParallelFor.h`): the surface tests' lighting, emission and fit references and the codegen
  test's cases run on all threads. Each case writes its own slot and the results are reduced in index order, so output does
  not depend on the thread count (`BR_TEST_THREADS=1` runs inline).

Tolerances on hardware:
- MaterialsNodeImportGpuTests: 1e-4 absolute plus relative on hardware, 1e-5 on WARP. The RTX 5070's intrinsics reached
  3.34 of 1e-5 (artistic_ior's extinction through log) and 2.42 (fractal2d).
- Every other GPU test passes on both devices with its existing tolerances.

`MaterialsSurfaceGpuTests.fit` first ran on WARP, because 4 of 144 fit plans differed on the hardware GPU. Fixed; see the
next section. Every GPU test now runs on the hardware GPU by default.

### The fit on hardware (2026-12-10)

**Symptom.** On the RTX 5070, 4 of 144 fit plans differed from `ApplyFitPlan`: random 50, 67, 92 and 123, all with folds. The
response differed by 12% (92) and 35% (123). WARP matched the CPU. The renderer runs this code on this GPU.

**Trace.** `surfaceFit.hlsli` has a trace hook, `MATERIALS_FIT_TRACE(value)`, empty by default. With
`MATERIALS_SURFACE_FIT_TRACE=<case index>`, `MaterialsSurfaceGpuTests` prints that case's values; run it once on each device
and diff. Case 123, first fold: the top's weight equals the layer's (0.146484375 / 0.146484375).
- WARP: ft = 1, so the base left beside the coat weighs 0.
- Hardware: ft = 0.99999994, so the base left weighs 8.7e-9.

The merge then gave the folded closure a medium with transmittance of about 6e-8: the coat is opaque, but the base left
beside it is not. In the next fold that closure is the top. Its tau was 2e-8 to 4e-8 instead of 0, so `FoldCover` took the
non-opaque branch, the discontinuity noted in Materials_Surface_Gpu.md §9. That branch drops the top's own diffuse and
roughness. All four cases fail the same way.

**Cause.** GPU division is approximate: D3D allows 2.5 ulp, and on NVIDIA x / x is not always 1. `-Od` gave the same
numbers because the hardware computes the division differently; DXC is not involved.

**Fix.** `MaterialsFitFraction(a, b)` is exactly 1 when a >= b and otherwise saturate(a / b). `FoldCover` uses it for ft. `Fold`
uses it for presence, now the sum of the leaf weights over w, divided once. The CPU (double) already gave exactly 1. The fit
now matches the CPU on both devices: parameters within 9.8e-4, response 9.8e-5. The fit test runs on hardware again.

**Decisions.**
- Fix the exact case, not the branch. The tau <= 0 discontinuity is a model property shared with the CPU. Smoothing it
  changes the CPU reference and every fit, so it stays an open item (Materials_Surface_Gpu.md §9).
- Keep the trace hook. It costs nothing when empty, and it is how this was found.

**SARP.** `surfaceFit.hlsli` is in every material evaluation shader, so they recompile once. Fit results change only where a
top's weight equals its layer's (a top that fully covers its layer); there, the GPU now matches the CPU.

### Stage 3d2: per-instance records (done 2026-12-10)

**What changed.**
- Per-instance records (`instance.*`) are found by (object id, program). The object id is the stable scene id that CLod
  already carries per instance (`ClodFetchStableSceneId`). The program is the instance row's.
- The table is open addressing over uint4 entries (`Materials/MaterialDynamicRecord.h`: `BuildInstanceRecordTable`,
  `FindInstanceRecord`; HLSL `MaterialsFindInstanceRecord`). Entry 0 holds the capacity. Each entry is (id low, id high,
  program, the record's first row). Lookups probe linearly and stop at an empty entry. The table is at most half full.
- The records use the same format as per-frame records, in the program's per-instance layout. They share the
  `Materials::Programs::Dynamic` pool. The table is `Materials::Programs::InstanceRecords`.
- The program table keeps values per object (`SetInstanceValue(objectId, slot, value)`). On upload it packs one record for
  each object and program that has any of the object's slots.
- The host sample carries the program (`MaterialsHostSample.program`, from the instance row).
- API: `Renderer::SetInstanceMaterialValue(ids, slot, value)` and `MaterialManager::SetInstanceMaterialValue`.
  Demo command `material.instance {object | id, slot, value | clear}`. `object` matches `Components::Name` (a script's model
  name); the entity and its rendered descendants take the value. Names resolve in a one-shot scene mutation hook.

**Decisions.**
- Key by object and program, not by object alone. Each program has its own per-instance layout, so one object needs one
  record per program it uses. The host does not know which programs an object uses, so it packs a record for every
  program that has one of the slots. Unused records cost a few rows.
- Values follow the object, not the material. An object keeps its tint when its material rebinds to another program with
  the same slot.
- A hash table, not an array indexed by instance. Stable scene ids are 64-bit and sparse, and only objects with values
  need entries. Objects without values cost one probe that hits an empty entry, or none when the table is empty.
- The id is the stable scene id because the visibility buffer already reaches it. SARP sets the same id per exported
  entity, so it can address objects without names.
- Same value encoding as per-frame values: four floats, integers truncated, booleans != 0.

**Gate.**
- WARP and hardware, `MaterialsCodegenGpuTests`: the test host now finds the per-instance record through the table, among
  27 decoy keys. The decoys are the same object under another program, other objects under the same program, and filler.
  They point at a record of NaN words with every word marked present. 54/54 pass on both devices. Negative control, the
  host probing with program + 1: both `mapping_input_classes.mtlx` cases fail.
- In-app, `Scripting/Scenarios/Materials/ProgramInstance.cs` with `instance_programs.mtlx`, deferred_vsm. Two instances of one
  sphere share one material, bound to `M_inst_tint` (albedo = `instance.tint`, default 0.5). Mean relative difference per
  image half:
  - left (0.9, 0.3, 0.2) and right (0.2, 0.4, 0.9) by value, against the constant twins: left 0.0054, right 0.0048. The
    other half differs by 0.17 and 0.20. The 3d floor noise was 0.0041.
  - left cleared: left against the default constant 0.0051; right unchanged against the first capture 0.0048.
- The scenario passed in 15.3 s.

**Tests.** 47/47 material and Slab tests pass (ctest -j16, 24 s after the shader edits).

**SARP.** No SARP content uses `instance.*` yet. The program evaluation shaders change (a new resource and the lookup), so
they recompile once. The generated program files are unchanged, so program keys and the archive stay valid. A SARP
exporter can set per-object values by stable scene id through `Renderer::SetInstanceMaterialValue`.

### Stage 3d3: the preprocess compiles content programs; terrain region fallback (done 2026-12-10)

**Warm programs: what changed.**
- `br::assets::PrecompileContentMaterialPrograms(descriptions)` (`ShaderArtifactCompilation.h`) runs a content bind's path
  on each description: library function, compile, generate. For each distinct program it writes the file to this
  process's generated folder and to the archive beside the manifest, then compiles the program bin's evaluation shader.
  The shader is the one `RequestBrMaterialEvaluationProgram` builds: the renderer's base defines, then
  `ProgramBinDefines`. The bin key only names the pipeline, so the shader store key is the runtime's.
- The content providers and compile options moved from `MaterialManager.cpp` to `BrMaterialPrograms` (`ContentProgramProviders`,
  `ContentProgramOptions`), so the bind and the preprocess compile the same way. `WriteContentProgramSource` writes a file
  as a binding does.
- SARP's preprocessor calls it after the renderer textures, with `AssetBridge::StaticMaterialProgramSources()`: the program
  source of every static material the recipe bridge made (recipes, merge roots, object LOD4 blocks). Those are the
  runtime's materials, made by the same code (`MaterializeStaticMaterialTextures`, `GetOrCreateStaticMaterial`).
- The archive stays as a fallback: the manifest replay still restores and compiles archived programs.

**Decisions.**
- Compile from the static materials the preprocess already makes, not from a list a launch writes. The gate needs no prior
  launch, and the recipe bridge already materializes every static material the way the runtime does.
- Also try each description with a normal texture with the reconstructed-Z decode. The runtime switches a material to it
  when its normal texture turns out two-channel (`Material.cpp`), which the preprocess cannot see without loading the
  texture. Extra programs cost one compile each; missing one costs a runtime compile.
- Dynamic content (actors, the protocol path) is not covered. It did not show up at SaveLab; the archive covers it.

**Terrain region: cause.** The main evaluation left terrain to the region passes when the setting
`enableTerrainRegionMaterialEvaluation` was on (`update->terrainRegionMaterialEvaluationEnabled`). The setting changes at
once, but the graph with the region passes replaces the running one only when its build attaches. Until then the old graph
had no region passes and the main evaluation skipped terrain: header 0, no record. Cold region pipelines made the window
seconds long. This predates programs.

**Terrain region: fix.** The main Evaluate pass takes the decision from its own graph: `MakeBrMaterialEvaluationOptions`
captures whether the recipe the graph is built from has `TerrainRegionMaterialEvaluationTechnique`. The region technique
and the main evaluation are in the same epoch (Visibility), so both are rebuilt together. Turning the pass off has the
same lag the other way, which already evaluated terrain correctly.

**Gate (SaveLab, host at BR uncommitted on 1618c5f7).**
- Deploy (`build.cmd 16`, 00:42), then `sarp_mo2_preprocess.cmd` (00:43-00:45). Before the preprocess, the archive
  and the manifest's 11 program lines were moved aside, so only the direct path could warm programs (put back after the
  gate).
- Preprocess: "Content material programs: 30150 descriptions tried, 19 programs compiled; 2595 not covered (gaps), 0 did
  not compile, 0 not written, in 26074 ms". The store line: 550 requests, 19 compiled.
- First launch after the preprocess, census pose, stochastic: 9 programs, 5,156 rows live, 0 pending. "Shader store after
  shader compilation: 224 requests: 179 hits, 45 absorbed, 0 compiled". Ready at 9.8 s (pipe 5.8 s); the launch ran 20 s.
  Gaps as before (152 rows: height 151, object_triplanar 47, terrain 1).
- Terrain pose: capture, set the region pass on, capture twice at once, wait 3 s, capture. Build 3 (the recipe
  replacement) attached 565 ms after the set, with 9 frames rendered by the old graph meanwhile. Captures `on0` and `on1`
  came from those frames. Every capture has the same slab headers as the one before the toggle (0 differ), and base colour
  matches (mean ratio 0.9999). Before the fix, those frames had no terrain record.
- The launch with the toggle compiled 1 shader (region path; the warm-up never turns the region pass on).

**Tests.** 48/48 material, Slab and source-audit tests.

**SARP.** `apps/Preprocessor/Main.cpp` (the call), `AssetBridge.h` (`StaticMaterialProgramSources`), `docs/preprocessing.md`.
The preprocess takes about 26 s more (most of it the 19 program shaders, compiled in parallel).

### Stage 3e: streaming feedback per coordinate base (done 2026-12-10)

The owner decision of §4 ("Streaming feedback") sets the scope. Streaming stays a host concern; the library writes one
footprint per coordinate base and exports static metadata. It replaces findings item 11's per-role CPU mapping inside
the library.

**Library (SlabCore).**
- `MaterialFeedback.h/.cpp`: `AnalyzeFeedback(program, link)` walks each texture node's `texcoord` input and carries an
  affine Jacobian with respect to a base seed.
  - Bases: texcoord declarations (vector2: a UV set or a host alias) and positions (`Pworld`, `Pobject`, `Pmodel`;
    vector3). At most `kFeedbackMaxBases` (4) per program.
  - Gradient-free inputs: literals, constants, other externals, texture results, nodes whose gradient rule is zero,
    custom nodes with rule none. A `passthrough` custom node (POM) follows its derivative input, so its dependent reads
    report against the base they derive from, as the gradient rules say.
  - Affine ops: add, subtract, multiply, divide, extract, combine2/3/4, convert, constant, fract, modulo, rotate2d
    (norm-invariant), and the if-nodes with a uniform condition.
  - A role whose coordinate is not affine in one base gets no base, with the reason in `RoleFeedback::reason`.
- The role's offset is log2 of the Jacobian's operator norm. When it reads material constants, `FeedbackOffsets(program,
  instance, plan)` evaluates it per instance; otherwise it is static.
- `GeneratedProgram::feedback` carries the plan. The generator emits `kFeedbackBaseCount` and
  `FeedbackFootprint(s, row, base)`: the base input's log2 footprint (`MaterialsFootprintLog2Uv` for a UV set,
  `MaterialsFootprintLog2Planes` for a position: the finest of the three axis planes). Generator version 6 to 7.

**Host contract (Plugins/Materials).** `shaders/include/materialFootprint.hlsli` documents it.
- The host defines `MATERIALS_HOST_FOOTPRINT_TARGET(input, buffer, instanceRow)`. Without it the kernel writes nothing.
- Word `instanceRow · MATERIALS_FOOTPRINT_BASES + base`, `MATERIALS_FOOTPRINT_BASES = 4`.
- Encoding `(log2 + 32) · 256`, at least 1. `0xFFFFFFFF` is none; the client resets the words.
- `MaterialsEvaluateKernel` reports once per base after the fetch, a wave-reduced `InterlockedMin` per base
  (`materialKernel.hlsli`). Coverage reports nothing.
- **Instance row, not material row** (decided). The kernel has it, the metadata and constants are per instance, and rows
  that share an instance share its textures, so one word serves them all.

**Client (BasicRenderer).**
- `MaterialsHostSampleRole` (`host/materials/materials_program_host.hlsli`) samples the resident image with no feedback.
  Clamping to resident mips stays in that hook. The per-sample atomics are gone from the program host.
- `BrMaterialProgramTable` owns the footprint buffer (`program_res::Footprints`, UAV in the evaluate pass). It reads it
  back every 8 commits, resets it, and maps (instance, base) through each role's base and offset to the span's
  `streamingTextureID`. A role without a base takes the instance's finest base.
- `TextureStreamingManager::ReportTextureFootprints` min-merges those into the policy tick's footprints.

**Gate results.**
- SaveLab (census pose, stochastic, 22 s after ready; request dump `SARP_TEXTURE_STREAMING_REQUESTS_FILE`):
  - Off against off (noise): 18 of 294 and 23 of 300 common textures differ by one or two mips.
  - On against off: 15 of 291 differ (5 finer, 10 coarser); 12 and 20 textures on screen in only one run.
  - The finer bias of the old per-sample path (tree bark, landscape) is gone. On-screen and unconstrained MiB equal.
  - No role without a base in the SaveLab programs. Warm: no shader compiles.
- Demo (Bistro, held view, 60 s; `Zorah`'s scene cache predates the slab layout and does not load):
  - Off against off: 3 of 321 differ (two mips). On against off: 3 of 321 (one mip) and 6 of 321.
  - The same 321 textures on screen, 47 MiB wanted, in all runs.
- Cost: one wave-reduced atomic per base per evaluation, as the fixed path. The SaveLab programs have one base.
- `EvaluateMaterialGroupsPass` (statistical profiler, 3 runs each): on 1.19, 1.19, 1.23 ms; off 1.17, 1.12, 1.16 ms.
  The per-sample build measured on 1.09-1.21, off 1.07-1.13. The on-off gap is unchanged within noise.
  `FeedbackFootprint` reloads the base's UV set; reusing the seed load is a possible saving, not done.

**Traps.**
- The test hosts compile at older shader models without `ResourceDescriptorHeap`, so the write lives in
  `materialKernel.hlsli` behind the host macro, not in `materialFootprint.hlsli`.
- The preprocess compile manifest still names version 6 program files. They fail to compile (no `kFeedbackBaseCount`)
  and are counted as failures. This is harmless; the manifest drops them.

**Files.** SlabCore: `MaterialFeedback.h/.cpp` (new), `MaterialHlsl.h/.cpp`, `tests/MaterialLibraryTests.cpp`
(`TestFeedback`), CMakeLists. Materials: `materialFootprint.hlsli` (new), `materialKernel.hlsli`,
`materialProgram.hlsli`, CMakeLists. BasicRenderer: `materials_program_host.hlsli`, `BrMaterialPrograms.h/.cpp`,
`BrMaterialEvaluation.cpp`, `MaterialManager.cpp`, `TextureStreamingManager.h/.cpp`, `docs/texture-streaming.md`.

### Stage 3f: host geometry variants for Reyes patches and voxels (done 2026-12-10)

The owner decision of §4 ("Geometry representations") sets the frame. A Reyes or voxel bin is a host geometry variant of a
program: BasicRenderer's fetch for that representation, compiled with the same program. Nothing in Plugins/Materials,
SlabCore or the generated program files names a representation.

**Host (BasicRenderer).**
- Program bin keys gain `kMaterialProgramReyesPatchGeometry` (bit 62) and `kMaterialProgramVoxelGeometry` (bit 61).
  `BrMaterialProgramDefines` adds `PSO_CLOD_REYES_PATCH` or `PSO_CLOD_VOXEL` for them.
- `Materials::Programs::Bindings` widens to uint4: (instance row + 1, bin, Reyes patch bin, voxel bin); ~0 = no bin yet.
- Variants are made on demand. `materials_classify.hlsli` lists a bound Reyes or voxel pixel under its program's variant
  bin. Without one it keeps the fixed-path variant's bin and sets a bit in its instance row's word of
  `Materials::Programs::GeometryVariantDemand`. The table reads the words back every 8 commits, acquires the bin, requests
  the pipeline, and names the bin in every binding into the program once it is built and published. Retirement releases it.
- A voxel's material is the side band's palette entry, as `ClodFetchVoxel` resolves it.
- `MaterialsProgramFetch` (`materials_program_pixel.hlsli`):
  - Reyes patch: displaced where CLod's dicing put it. Until stage 4 the dicing displaces by the fixed path's material row,
    so the fetch uses the same code, moved to `include/materials/clodReyesDisplace.hlsli`. From stage 4 the dicing calls the
    program's displacement stage and the fetch follows.
  - Voxel: one UV for every UV set; position derivatives estimated from the UV density.
- Fallbacks go through the existing sample interface (`materials_program_host.hlsli`). No new capability was needed.
  `MaterialsHostInput` reports T and B missing for voxels, and for Reyes patches while CLod's object normal map blend is 0.
  `mx_normalmap` then returns the sample normal, as the fixed path drops normal maps there.
- `material.programs` reports `geometry_variant_bins`.
- The on-demand build is a defect (§4 "Geometry variants compile upfront", §7 D1). Stage 5 replaces it with compiles at
  bind time, warmed by the preprocess.

**Test switches (test only, each logs a warning or is opt-in).**
- `BR_MATERIAL_PROGRAMS_ALLOW_GAPS=height[,object_triplanar]` binds materials with those gaps anyway. Displaced materials
  are Height gaps until stage 4, so this is the only way content Reyes reaches programs now.
- `BR_TEST_REYES_ANY_HEIGHT=1` lets any displacement-enabled material with a height map displace by Reyes, without the
  object height atlas or the opt-in (`SupportsObjectReyesGeometricDisplacement`).
- `BR_DEMO_TERRAIN_RVT=1` adds terrain RVT to the demo recipe. CLod's Reyes passes read its resources, so a demo run with
  Reyes (`clodDisableReyesRasterization` off) fails its graph build without it.

**Gate results.**
- SaveLab (census, stochastic, `ALLOW_GAPS=height,object_triplanar`): 11 programs, 5,307 rows live, gaps only terrain. The
  voxel variant was demanded and went live (bin 26 and 27). Ready in 8-16 s, 0 shader compiles. SaveLab has no Reyes
  pixels (cluster index at or above the patch base: 0).
- Demo, synthetic displaced USD panel (UsdPreviewSurface displacement from a height texture, scale 0.25), Reyes on,
  `BR_TEST_REYES_ANY_HEIGHT=1`: the Reyes patch variant was demanded, built and went live (bin 5) before the capture.
- Not shown yet: an image match on Reyes or voxel pixels. Moved to stage 4's gate (decided 2026-12-10): stage 4 closes
  the height gaps, so SaveLab and a configured object-Reyes scene exercise the variants without test switches.
  - Demo: under the test switch the panel is not drawn at all with Reyes on, programs on or off (`surface.pick`: cleared
    visibility key). Without Reyes it draws. So the fixed path drops it too; the object atlas route needs the object
    Reyes configuration. The on and off images are equal, which proves nothing.
  - SaveLab: the on and off captures differ by more than launch noise, because the gap switch binds many more materials.
    A voxel-only comparison needs a noise baseline and a voxel mask.

**Traps.**
- Demo runs with Reyes and terrain RVT are flaky: graph builds fail now and then on alias placement ("overlapping
  unordered lifetimes"), with programs on or off and also without Reyes. A failed build keeps the old graph, without
  Reyes. HDR captures sometimes time out; retry them.
- `surface` raw captures read nothing in this recipe: their anchor (`DeferredShadingPass`) is not found.
- The demo shaders folder is a symlink. Renaming a resource in shaders breaks a running or stale binary until it is
  rebuilt.

**Files.** BasicRenderer: `materials_classify.hlsli`, `materials_program_host.hlsli`, `materials_program_pixel.hlsli`,
`include/materials/clodReyesDisplace.hlsli` (new), `clodResolveCommon.hlsli`, `BrMaterialPrograms.h/.cpp`,
`BrMaterialEvaluation.cpp`, `MaterialManager.cpp`, `Material.h`, `PipelineRecipe.h/.cpp`, `BasicRenderer.cpp`, docs.

### Stage 3g: tiles mode 4-closure class (done 2026-12-10)

- `slabTileClassify.hlsl` lists 4-closure pixels in the class 5 pixel list in every mode. A tile's complex count excludes
  them, so a tile whose only complex pixels have 4 closures goes to the simple list.
- `deferred.hlsl`: the tile-list shader without a form class skips general pixels with more than 3 closures.
- `DeferredShadingPass` dispatches the class 5 pipeline (variant 6) in every non-grid mode.
- Gate (`ProgramBins.cs`, deferred_vsm, `BR_SLAB_DEFERRED_DISPATCH=1` tiles against `3` pixels):

  | Pixels | Count | Mean abs diff | Ratio |
  |---|---|---|---|
  | 4-closure | 173,138 | 0.63% | 1.0003 |
  | Other | 2,586,542 | 0.56% | 0.9996 |

  Headers equal on 99.96% of pixels.

**Files.** `slabTileClassify.hlsl`, `deferred.hlsl`, `DeferredShadingPass.h`, docs.

### Stage 4a: host inputs for custom nodes (done 2026-12-10)

**SlabCore.**
- `kViewDirectionWorld` (`Vworld`): a generic host provider with MaterialX `viewdirection` semantics. It is the unit vector
  from the camera to the sample, in world space. Requirements view and position.
- A per-sample CPU twin hook: `ReferenceInputs::customTwins` maps a node name, else a definition name, to a
  `CustomNodeTwin`. The twin gets a `CustomNodeCall` (definition, node, input values, the sample and the texel fixture) and
  returns the outputs. It wins over `customOutputs`. A twin that returns nothing or the wrong count is a `ReferenceValue`
  error. The reference passes no gradients.
- A passthrough custom node gets its derivative input as a dual: the HLSL function takes the value, then its d/dx and
  d/dy (language reference §3.8). Generator version 7 to 8.
- Slice analysis seeds a function body per output, not with the union of the call's reads. Before, a surface-only custom
  node in a function with a coverage output was counted in the coverage slice and failed the stage check.

**Host (BasicRenderer).**
- `materials_program_host.hlsli` serves `Vworld` (from the main camera's position), `Tworld1-3`/`Bworld1-3` (the cotangent
  frame of UV sets 1-3, as for set 0), and two BR names: `br.parallax_scale` (object parallax height scale times the fade)
  and `br.parallax_fade` (0 with parallax off or past the fade end, else 1 - smoothstep over the fade range). They are
  registered by `ContentProgramProviders`.
- Not added: a tangent-space view (`view_tangent`). The library builds the frame itself (4b), so one world view vector
  covers it. The object Reyes displacement scale belongs to 4c.

### Stage 4b: parallax (done 2026-12-10)

**Library.**
- Custom node `br_parallax_uv` (`ND_br_parallax_uv`, stage surface, pure, passthrough derivative on `texcoord`, requires
  view). HLSL `BrParallaxUv` in `Plugins/Materials/shaders/include/materialParallax.hlsli`: the march of `parallax.hlsli`
  (16-step cap, screen-length step count, secant refinement), in MaterialX texture space. CPU twin
  `ParallaxUvTwin()`, registered by `AddLibraryCustomTwins`.
- `br_openpbr_surface` version 2 takes `heightTexture`, `heightScale` and two optional input names (scale, steps). The
  march frame is the frame of the normal's UV set, else the height's, carried through the affine UV transform; this is
  the fixed path's cotangent frame of the transformed UVs. Every slot in the height's UV set reads the marched coordinate.
- Coverage: when parallax is on and the material is not opaque, coverage is its own output, built from the unmarched base
  alpha and opacity. The node is surface-only, so the coverage slice cannot read it.

**Converter.** `MaterialDescriptionGraph` fills the height arguments for parallax: base alpha wins (the base colour file,
channel 3), else the height map (channel 0); scale `heightMapScale`, inputs `br.parallax_scale` and `br.parallax_fade`.
The Height gap is now Reyes only (`SupportsObjectReyesGeometricDisplacement`). Steps: `max(ceil(16 fade), 4)`, as the
fixed path.

**Tests.**
- `MaterialLibraryTests`: under a rotating UV transform the twin matches a double port of the fixed path to 2e-5; the
  coordinate moves; coverage reads the unmarched alpha; with scale 0, no height or a zero view the coordinate is unchanged.
- `MaterialDescriptionGraphTests`: parallax closes the gap with the right arguments; base alpha wins; a Reyes description
  stays a Height gap. Corpus: a parallax height map with a rotated transform, and parallax from base alpha, masked.
- `MaterialsCodegenGpuTests` (WARP): both corpus cases against the CPU twin, surface max error 2.4e-6, gradients 6e-8,
  coverage 1.1e-7. 56 of 56 fixtures pass.
- `ctest -R "Material|Slab|Mtlx"`: 46 of 46 pass.

**Gate (demo).** A USD panel with a checker base colour and a height map (`UsdPreviewSurface` displacement, scale 0.08, no
Reyes opt-in, so parallax), raster, stochastic off. HDR, panel rows 900-1599:
- Programs on: "Material programs: Material (p_f2441dbc1641d4a3.hlsli) live in bin 3"; the program calls `BrParallaxUv`.
- Launches fall into two lighting states, with programs on or off (programs off against programs off: 3.58%, 52% of
  pixels over 5%). Comparisons pair launches in the same state.

  | Comparison | Rel abs diff | Ratio | Pixels over 5% |
  |---|---|---|---|
  | Parallax on: programs on against off (state B) | 0.20% | 0.9994 | 0.00% |
  | Parallax on: programs on against off (state A) | 1.18% | 1.0052 | 4.88% |
  | Parallax off: programs on against off (state A, two launches) | 1.10%, 1.42% | 0.9996, 1.0043 | 3.69%, 5.40% |
  | Parallax on against off, programs on | 39.5% | 0.9942 | 37.3% |
  | Parallax on against off, programs off | 39.7% | 0.9999 | 36.9% |

  The state-A residual is the same with parallax off: a few bright blobs, older than this stage.
- Without a base texture nothing reads the marched coordinate and the generator prunes the node.

**Decisions.**
- `kOpenPBRSurfaceVersion` 1 to 2 and generator 8: every content program recompiles once. SARP needs a preprocess run.
- Height from base alpha is a second role on the base colour file (channel 3).
- The reference has no gradients, so the twin uses the 16-step cap; the GPU uses the screen-length step count. On
  the WARP fixtures they agree (errors above).
- No fingerprint list names SlabCore or the converter, so none changed.

**Traps.**
- Demo launches here sometimes draw no panel (CLod RT `instances=0`) or time out the HDR readback; rerun them. Alias
  placement errors appear in most launches.

**Open.** Bistro not checked. Reyes materials keep the Height gap (4c).

**Files.** SlabCore: `MaterialReference.h/.cpp`, `MaterialProviders.h/.cpp`, `MaterialHlsl.h/.cpp`, `MaterialGraph.cpp`,
`MaterialLibrary.h/.cpp`, `tests/MaterialLibraryTests.cpp`. Materials: `shaders/include/materialParallax.hlsli` (new),
`CMakeLists.txt`. BasicRenderer: `materials_program_host.hlsli`, `MaterialDescriptionGraph.h/.cpp`,
`BrMaterialPrograms.cpp`, `tests/MaterialDescriptionGraphTests.cpp`, `tests/MaterialsCodegenGpuTests.cpp`,
`tests/data/MaterialsCodegen/FixtureShaders/fixturePom.hlsli`, docs.

### Stage 4c: displacement (done 2026-12-10)

The stage split in two. 4c1 (this record): the library exports displacement, programs name what it reads, Reyes
materials bind to programs. 4c2 (open): CLod's dicing and the Reyes fetch call the program's displacement. Until 4c2,
both still use the fixed material row, through the same code, so they agree.

**Library.**
- `br_openpbr_surface` version 3 (`kOpenPBRSurfaceVersion` 2 to 3). New arguments: `displacement`, `displacementMin`,
  `displacementMax`, `heightUntransformed`.
- With `displacement` set and a height texture, the function has a `displacement` output:
  `mix(displacement_min, displacement_max, clamp(h, 0, 1))`, along the normal, in object units. `h` is the height
  texture's first channel. Renderer scales (`objectReyesDisplacementScale`, the CLod fade) stay host values.
- `heightUntransformed`: the height reads its UV set as stored, clamped to [0, 1], with no UV transform. This is the
  fixed path's atlas sample (`ObjectReyesSampleAtlasHeightSmooth`). Otherwise the height reads the transformed UV.
- A displaced material has no parallax. The library never names Reyes, voxels or CLod.

**Metadata.** `GeneratedProgram` gains `displacementRoles`, `displacementInputs` and `displacementUvSet`, filled from
the program's displacement slice (Materials_Codegen.md §3). The generated text does not change, so the generator
version stays.

**Converter.** `MaterialDescriptionGraph`: a description that passes `SupportsObjectReyesGeometricDisplacement` gets the
displacement arguments: the height map (channel 0), `geometricDisplacementMin/Max`, and `heightUntransformed` for
`AtlasBakedHeight`. Other height materials keep 4b's parallax. The Height gap is gone (bit 0 is free). The
`BR_MATERIAL_PROGRAMS_ALLOW_GAPS` name `height` no longer exists.

**Test route.** The 3f question, why the fixed path drops the synthetic panel with Reyes on: the default
`objectReyesDisplacementScale` is 500, for Skyrim units. Times the panel's max of 0.25 it moves a metre-sized panel by
125 units. Telemetry: all 24,035,864 micro-triangles clipped (`rasterCull clip`). With the scale at 1, nothing is clipped
and the panel draws. The shortcut was not broken. It did take a different route from content, though (its own UVs,
transformed, with gradients), so it changed: `BR_TEST_REYES_ANY_HEIGHT=1` now makes the USD importer give a displaced
material the real atlas route (`AtlasBakedHeight`, the atlas UV set name, the opt-in;
`USDGeometryConversion.cpp`), and the predicate shortcut in `Material.h` is gone. The texture-collection exclusion for
externally streamed atlases skips the switch's height map, since nothing else streams it.

**Tests.**
- `MaterialLibraryTests` (T1): the reference displacement against the fixed formula, within 1e-9. Five cases
  (untransformed and transformed, min above max), six points each, including UVs outside [0, 1] and heights outside
  [0, 1], so both clamps are hit. Metadata: one role on the height file, `displacementUvSet` 1, input `uv1`. A parallax
  material has no displacement output and empty metadata.
- `MaterialDescriptionGraphTests`: a Reyes description is covered, with an untransformed atlas and a displacement
  output. Gap names: `object_triplanar terrain`. New corpus case: an atlas in UV set 1.
- `MaterialsCodegenGpuTests` (WARP): two new library cases. Displacement error 1.1e-7 (atlas, rotated transform
  ignored) and 6.3e-8 (transformed). 58 of 58 pass.
- `ctest -R "Material|Slab|Mtlx" -j16` (ninja-renderer-host): 47 of 47 pass.

**Gate (demo).** The 3f panel (`UsdPreviewSurface` displacement from a bump texture, min 0, max 0.25), with
`BR_TEST_REYES_ANY_HEIGHT=1`, `BR_DEMO_TERRAIN_RVT=1`, Reyes on, `objectReyesDisplacementScale` 1, raster, stochastic
off. HDR, whole frame (4,096,000 pixels):
- Programs on: "live in bin 4" and "Reyes patch geometry variant live in bin 5". Reyes telemetry: 18 clusters owned,
  311,276 patches, 18,051,132 micro-triangles, 0 clipped. Patch heights span 0 to 64,498 (u16).

  | Comparison | Rel abs diff | Ratio | Pixels over 5% |
  |---|---|---|---|
  | Programs on against programs on (noise) | 0.50% | 1.0001 | 0.03% |
  | Programs off against programs off, scale 0 (noise) | 0.24% | 1.0000 | 0.05% |
  | Reyes on against off, programs on | 22.96% | 0.9822 | 65.98% |
  | Programs on, Reyes off, against programs off, scale 0 | 0.24% | 0.9999 | 0.04% |
  | Programs on against off, scale 1 | 19.92% | 1.0326 | 65.27% |

- Displacement is visible with programs on: the panel shows the bumps.
- The last row is not a program error. With programs off, the panel's height texture never streams in. Patch heights
  are a constant 32,639 (the coarse placeholder), so the panel is flat and raised by 0.125. The fixed path samples the
  atlas only in CLod, which sends no streaming feedback. SARP streams its atlases itself, so only the test switch sees
  this. A program's feedback covers the height role (the clamp makes it take the instance's finest footprint), so with
  programs on the texture streams.
- SaveLab: not run. Its Reyes atlases are all triplanar, so they keep the ObjectTriplanar gap (4d), and 3f saw no Reyes
  pixels there.

**Decisions.**
- 4c1 only. Dicing and fetch stay on the fixed row together, so displacement is computed in one place (the fixed code)
  until 4c2 moves both. The program exports the same formula, checked by T1 and WARP.
- Atlas mode is an argument (`heightUntransformed`), not a Reyes flag, so the library stays generic.
- `kOpenPBRSurfaceVersion` 2 to 3: content programs recompile once; SARP needs a preprocess run.

**Traps.**
- `objectReyesDisplacementScale` defaults to 500 (Skyrim units). BasicRenderer scenes need 1.
- D4 hit about half the launches, sometimes four in a row. Retry, and check the log for "frame graph build N failed".
- Launches sometimes time out the HDR readback, and one setup (programs on, scale 0) did so in eight of nine launches,
  with no program bound and a staged graph that never attached. `enableMaterialTextureStreaming` false with programs on
  did the same; with programs off it bound the height to white (65,535). Not followed up.
- A launcher can still hold the last run's `run.log` when the next starts; use a new output folder per launch.

**Open (4c2), as planned at 4c1.** Done below ("Stage 4c2").
- Dicing through the program: a generated dispatch over live programs with a displacement output, included by
  `clodHostDisplacement.hlsli` through a host define, keyed by content. The Reyes raster, deep-visibility and VSM raster
  passes and the work graph's Reyes node rebuild in the background (`RequestPipeline`); the fixed row serves until all are
  live. The work graph build is synchronous today, which blocks this.
- A per-binding "displacement live" bit, read by the dicer and the fetch alike, so they switch together.
- Magnitude (patch bounds, split) stays from the material row: `max(|min|, |max|)` times the host scales.
- Gradients are zero in the dicer, so level 0, as the fixed atlas path.
- A missing texture: a program span returns 1 where the fixed path's `heightMapIndex == 0` means 0. 4c2 must match.
- Preprocess warming of the dispatch is part of D1.

**Files.** SlabCore: `MaterialLibrary.h/.cpp`, `MaterialHlsl.h/.cpp`, `tests/MaterialLibraryTests.cpp`. BasicRenderer:
`MaterialDescriptionGraph.h/.cpp`, `Store/MaterialManager.cpp`, `Assets/Material.h`,
`Import/USD/USDGeometryConversion.cpp`, `shaders/host/materials/materials_program_pixel.hlsli` (comment),
`tests/MaterialDescriptionGraphTests.cpp`, `tests/MaterialsCodegenGpuTests.cpp`, docs.

### Stage 4d: object triplanar (done 2026-12-10)

Object triplanar is a function written in MaterialX, per §4 "Two paths for library functions". It is not a custom HLSL
node. Materials with object triplanar sampling now bind to programs. The ObjectTriplanar gap is gone (bit 1 is free).

**brlib.** New file `Plugins/Materials/libraries/brlib/brlib_ng.mtlx`: six node definitions, each implemented by a node
graph of stdlib nodes (brlib README "Library functions").
- `br_triplanar_weights`: `pow(|normalize(n)|, 4)`, normalised.
- `br_stochastic_image`: three taps per cell with barycentric weights from `fract(uv)`; offsets from `cellnoise3d`;
  `fract` wraps the coordinate; the gradients are the coordinate's (cellnoise is piecewise constant).
- `br_triplanar_coordinates`: the planes yz, zx, xy times the density, in MaterialX texture space.
- `br_object_triplanar` (color4): defaults `Pobject` and `Nobject`.
- `br_normal_decode`: channels, `*2 - 1` or z rebuilt, normalised, a sign per axis.
- `br_object_triplanar_normal`: per plane decode, axis-sign swizzle, normalise, blend, normalise, object to world.
- Each plane is gated by its weight and each tap by its barycentric weight (`ifgreater`), so unused taps are skipped.

**How C++ calls MaterialX functions (decision for C2/OD14).** A build tool turns the definitions into a checked-in table.
- `ORGMaterialsMtlx` gained `Loader::LoadFunctionBody` and `LoadLibraryFunctions`: a node-graph definition becomes a
  `GraphFunction`. Parameters keep defaults, `uniform` and `defaultgeomprop`.
- `tools/MaterialsLibraryFunctions.cpp` writes `SlabCore/src/MaterialLibraryFunctions.inc` (6 functions, 21 images).
  The ctest `MaterialsLibraryFunctionsCheck` fails when it is stale.
- SlabCore's `LibraryFunction(builder, definition, colour spaces)` rebuilds a function from the table. The renderer does
  not link MaterialX.
- `FunctionParameter::defaultGeomprop`: an unset argument reads the caller's geometric node, as in MaterialX.
- Why: MaterialX resolves the graphs (definitions, defaults, nested graphs, types), so there is no second parser. OP9's
  library functions can take the same path. Rejected: linking MaterialX into SlabCore (OD14); hand-built C++ graphs
  (two sources of truth).
- Documents can use the nodes too. The loader expands them in place. New fixture `object_triplanar.mtlx`.

**Lazy branches (generator 9).** Codegen emitted every conditional as a select, so both sides ran. Now a conditional
is a `[branch] if` when a side alone reads a texture or a custom node, or when the node is marked `branch`
(Materials_Codegen.md §3 "Conditionals"). It is generic: the rule knows nothing about triplanar. `kHlslGeneratorVersion`
8 to 9, so every program file is renamed once. Conditionals with gradients stay selects.

**Library.** `br_openpbr_surface` version 4 (`kOpenPBRSurfaceVersion` 3 to 4). New arguments `objectTriplanar` and
`objectTexelDensity`.
- Under triplanar, every texture slot reads through `br_object_triplanar` (one call per file). UV sets and the UV
  transform do not apply.
- A tangent-space normal map reads through `br_object_triplanar_normal`, with no normal scale, as the fixed path.
- An object-space normal map and a displacement height still read their UV sets. There is no parallax.

**Converter.** `MaterialDescriptionGraph` sets triplanar from `UsesObjectTriplanarStochastic`, with density
`max(objectSurfaceTexelDensity, 1e-6)`.
- It binds the slots the fixed body samples: base colour, opacity (alpha), metalness, roughness, occlusion, emission,
  normal. Coat and fuzz keep their constants; their textures are not bound.
- A tangent-space normal's green sign is the raw `invertNormalGreen`, because each plane decodes as the fixed path does.
- Triplanar with glints keeps the `glint_footprint` gap: the fixed path lays the lattice in the dominant axis's
  projection, and the host lays it in UV set 0.
- Test switch `BR_MATERIAL_PROGRAMS_SKIP_TRIPLANAR=1` keeps triplanar materials on the fixed path.

**Triplanar Reyes materials (decision).** They bind. The atlas wins in the fixed path, so their displacement is 4c1's
atlas output (UV set as stored, clamped); shading is triplanar. Dicing and fetch stay on the fixed row until 4c2, as for
all Reyes materials. The fixed triplanar height (`ReyesSampleObjectSurfaceDisplacementOffset`) cannot be reached by
non-terrain content, so it is not ported.

**Hash: not bit-exact (owner asked to say so).** The fixed path's `ObjectSurfaceHash22` is `frac` arithmetic, which is
chaotic between f32 and f64, so the reference and the GPU could not agree on a cell's offset. `cellnoise3d` is an integer
hash, the same in both. The cells also lie in MaterialX texture space, so the triangle split is mirrored in v. Texel
placement differs from the fixed path; statistics do not (gate below).

**Tests.**
- `MaterialLibraryTests` "triplanar" (T1): the reference against a C++ port of `ObjectSurfaceSampleTriplanar4` and the
  triplanar normal, with cellnoise and MaterialX-space cells. 3 cases (plain; green inverted and negated; z rebuilt) at 25
  positions and normals each, including axis normals where planes have weight 0. Colour and normal within 1e-9. The
  program: equivalent at f64 and binary32, at least 6 `[branch]` blocks, one footprint base `Pobject` at log2(density).
- `MaterialDescriptionGraphTests`: triplanar is covered; no parallax; coat texture unbound; raw green; opacity alpha;
  lazy branches in the HLSL; triplanar glints keep `glint_footprint`. Corpus: triplanar textured, and triplanar with
  Reyes atlas displacement.
- `MaterialsCodegenGpuTests` (WARP): two library cases and the fixture. Worst errors: surface 2.0e-6, gradients 2.6e-7,
  coverage 2.5e-7, occlusion 2.7e-7, displacement 1.1e-7.
- `ctest -R "Material|Slab|Mtlx" -j16` (ninja-renderer-host): 48 of 48 pass.

**Gate (SaveLab).** Host built from BR ad61d23b and SARP 3617679 plus this change; deployed, then preprocessed
04:19-04:23 (exit 0). Redeployed twice after that, for the skip switch and the capture target; neither is in a cache
fingerprint. Census pose, stochastic, statistical profiler.
- Programs on: 15 programs, 3,815-3,818 rows live; gaps only terrain (1 row). With the skip switch: 13-14 programs,
  3,767-3,768 rows. So about 50 rows are triplanar, in one program here (`Material_81c633e80b74#tes-texture-override`,
  2 texture files plus the atlas height). Its feedback: one `Pobject` base; the atlas height takes the instance's finest
  footprint (4c, expected).
- Ready in 7.6-8.9 s in all seven launches. Shader compile tasks: 0 in all.
- Triplanar mask: pixels whose material resolves to sampling mode 2 (picks of the 133 largest of 739 tables): 26,222
  pixels, 2% of the frame. Relative mean abs difference:

  | Pair | Base | Normal | Lit | Lit mean ratio |
  |---|---|---|---|---|
  | Triplanar on against off (run 1) | 15.25% | 21.49% | 19.55% | 0.9992 |
  | Triplanar on against off (run 2) | 14.93% | 20.13% | 19.44% | 1.0035 |
  | Off against off (noise) | 10.08% | 15.85% | 14.63% | 0.9995 |
  | On against on (noise) | 7.14% | 11.87% | 11.44% | 0.9952 |

  In 16-pixel blocks (27 blocks at least 75% triplanar), which removes texel placement: on against off 2.05-2.26% base,
  2.86-2.97% normal, 2.82-3.02% lit; noise 0.79-1.06% base, 1.53-2.05% normal, 1.40-1.41% lit. The excess is the hash
  change. Side by side, the rocks look the same (scratchpad crop).
- Voxels: mask from programs-off captures with `outputType` 70 (`OUTPUT_VOXEL_UV_DENSITY`, blue 1 on the voxel path),
  read through a new capture target, `debug-visualization` (SARP `FrameCapture.cpp`). 511 voxel pixels, the same in
  both mask runs. The voxel geometry variant was live (bin 29). On against off: base 17.5%/24.4%, normal 86%/90%, lit
  71%/68%. Off against off: 27.8%, 94%, 74%. On against on: 23.5%, 93%, 77%. On against off is inside the noise. The
  noise is large because voxel pixels are small and jittered.
- `EvaluateMaterialGroupsPass` (ms, 95% interval): triplanar on 1.143 [1.130, 1.156] and 1.149 [1.141, 1.158]; skip
  switch 1.127 [1.110, 1.144] and 1.150 [1.144, 1.156]; programs off 1.072 [1.054, 1.090] and 1.050 [1.036, 1.063]. On
  against skip is flat at 2% coverage.
- SaveLab has no Reyes pixels at this pose, so triplanar Reyes shading through the patch variant was not seen.

**Comparison: parallax (custom HLSL, 4b) and triplanar (MaterialX graph, 4d).** The criteria §4 asked for.

| Criterion | Parallax (HLSL node) | Triplanar (MaterialX node graph) |
|---|---|---|
| Generated code | 289-line program plus the shared 152-line `materialParallax.hlsli` | Inlined: 1,202 lines for 2 textures (fixture), 1,408 in SaveLab (2 textures and a height), 4,693 for 7 texture slots (WARP case). About 600 lines per texture. |
| Registers | not measured | not measured: no SASS or register report on this machine |
| Time per pass | 4b: flat at its coverage | SaveLab: flat at 2% coverage (above); taps skipped by lazy branches |
| CPU twin | Hand-written twin (`ParallaxUv`, about 60 lines) that must track the HLSL | None: the reference evaluates the graph. The T1 port only checks parity with the fixed path. |
| Portability | Only our host runs it | Any MaterialX host with brlib_ng's definitions; only stdlib nodes. MaterialX `validate()` passes on the fixture. |

The MaterialX path costs code size, which grows with the number of textures, because each call inlines. It saves the
twin and is portable. Loops (parallax) still need HLSL.

**Traps.**
- MaterialX names are unique per scope: a node graph output and a node with the same name fail `validate()` as "Invalid
  port connection" on the consumer, not on the graph.
- Inside `struct Gen` in `MaterialHlsl.cpp`, `Input` names the member function. Write `slab::mg::Input` for the type.
- SlabCore includes the table the tool generates, so a fresh tree needs the table (checked in) before the tool exists.
- Program bins keys (`materialTable` in records) change per launch; mask by picks within one launch, then apply the mask
  by pixel to other launches at the same pose.
- Visibility keys differ between launches (cluster ids), so a mask cannot require equal keys.

**Open.**
- Triplanar glints (`glint_footprint`): the host's glint footprint needs the dominant-axis projection.
- Registers and per-program time are not measured.
- Coalescing (stage 5) will run maximal programs with every triplanar slot (9 taps each, lazily gated) for members that
  bind fewer.
- Lazy branches for conditionals with gradients.
- Triplanar Reyes shading through the patch variant was not seen live (no Reyes pixels in SaveLab).

**Files.** BasicRenderer: `Plugins/Materials/libraries/brlib/brlib_ng.mtlx` (new), `libraries/brlib/README.md`,
`tools/MaterialsLibraryFunctions.cpp` (new), `CMakeLists.txt`, `src/mtlx/MaterialsMtlxLoader.cpp`,
`include/Materials/MaterialsMtlx.h`, `fixtures/mtlx/object_triplanar.mtlx` (new), `fixtures/mtlx/README.md`,
`tests/MaterialCompilerFixtureTests.cpp`, `tests/MaterialsMtlxLoadTests.cpp`; SlabCore `MaterialLibraryFunctions.h/.cpp/.inc`
(new), `MaterialGraph.h/.cpp`, `MaterialHlsl.h/.cpp`, `MaterialDerivatives.cpp`, `MaterialLibrary.h/.cpp`,
`CMakeLists.txt`, `tests/MaterialLibraryTests.cpp`; `MaterialDescriptionGraph.h/.cpp`, `Store/MaterialManager.cpp`,
`tests/MaterialDescriptionGraphTests.cpp`, `tests/MaterialsCodegenGpuTests.cpp`, docs. SARP: `apps/RendererHost/FrameCapture.cpp`.

### Stage 4e: registered kinds (done 2026-12-10)

A description with a registered extension kind now binds to a program. The ExtensionKind gap stays only for a description
the kind's schema cannot state.

**Schema registration.** A kind's node definition is registered with the kind.
- `ClosureKindModel::RecordInputs()` (SlabKinds.h) lists the kind's own parameters: name, components, colour flag and
  default. The defaults should be what `EncodeRecord` assumes for a missing parameter.
- `RegisteredKindSchema(model)` (MaterialGraph.h) builds the schema: node `br_<name in lower case>`, br_slab's base inputs
  (`diffuse_albedo`, `f0`, `f90`, `roughness`, `diffuse_roughness`, `emission`, `normal`, with br_slab's defaults), then the
  record inputs. These are the inputs `FromBase` reads from the base Slab closure.
- `materials::RegisterClosureKind` registers it beside the model. A different schema already registered for the id throws.
- The loader and the registration share `AssignRegisteredKindRoles` (role by name and type, the record numbered in order).
  A document definition must equal a registered one (`SameKindSchema`, defaults included), else `KindSchema` error. The
  loader's old check compared names and base types only.
- `FindKindSchema(ClosureKind)`, `KindRecordComponents` and `KindRecordValues` (parameter k is record component k; missing
  ones take the input's default; extra ones are dropped).
- The example kind declares `sigma` (0.5) and `tint` (colour3, white). `kind_programs.mtlx` now declares the same
  definition (`diffuse_albedo` replaces `albedo`). `mix3_kinds.mtlx` is unchanged: its tests use stand-in kinds without a
  registered schema.

**Library.** `br_openpbr_surface` version 5 (`kOpenPBRSurfaceVersion` 4 to 5). New arguments `kindNode` and
`kindParameters`.
- With `kindNode`, the base is `Closure(kindNode, ...)` instead of br_slab. Each Slab-role input takes the base's value:
  diffuse albedo, F0, F90 (1, so it is derived, saturate(50 F0)), roughness, diffuse roughness, emission, the mapped normal
  (the geometric one when there is no map), and the glint inputs when glints are on.
- Record inputs are function parameters `kind_<input>`, filled from `kindParameters` by `KindRecordValues`. They are
  instance data, so materials of one kind with different parameters share a program.
- Coat and fuzz layer over the kind's closure, as over br_slab. This is what the fixed path does: `MaterialSurfaceTree`
  builds closure 0 as the kind and puts the coat and fuzz above it. Transmission, subsurface and thin film are ignored on
  both paths.

**Converter.** `MaterialDescriptionGraph` fills `kindNode` and `kindParameters` for a registered kind. It keeps the
ExtensionKind gap when:
- the kind has no schema, or the schema lacks one of the Slab roles the base sets (albedo, F0, roughness, diffuse
  roughness, emission, normal);
- glints are on and the schema has no glint inputs (the example kind has none);
- the record differs: `EncodeRecord(KindRecordValues(schema, p)) != EncodeRecord(p)`. Example: EXTERNAL_DIFFUSE with two
  parameters is sigma and a grey tint to `EncodeRecord`, which `sigma` and `tint` with white defaults cannot state.
An unknown kind name is still covered and renders as its base, as the lowering does.

**Decisions.**
- The schema is derived from the model, not hand-written per kind. The base inputs are the same for every registered kind,
  because `FromBase` always starts from a Slab closure. Only the record differs.
- The library sets every Slab-role input the schema has, not only those the kind reads. Storage writes the base's F0, F90,
  roughness and diffuse roughness into the registered closure's words and the guide planes, so dropping them would change
  the guides, not only the kind.
- Record padding is checked by encoding, not by rule. A kind whose `EncodeRecord` treats a missing parameter specially
  stays on the fixed path for those descriptions. This is generic and exact.

**Tests.**
- `MaterialDescriptionGraphTests` (T1): registers the example kind. Six corpus descriptions with EXTERNAL_DIFFUSE (1, 4, 5
  and 0 parameters, out of range values; textured, masked and emissive; under a coat and a fuzz). The reference's closure
  kind, record words and base values equal `LowerMaterialDescription`'s. The record check is new for every corpus closure.
  Gaps: two parameters and a glint keep `extension_kind`; the program has `.kind = 16u` and `kClosureRecordComponents`.
  Negative control: with the converter passing no parameters, "kind clay" fails on its record.
- `MaterialsCodegenGpuTests` (WARP): a stand-in kind with a published schema, two library cases (under a coat, record out of
  range; one record parameter). The GPU's record floats, encoded by the CPU `EncodeRecord`, equal the reference's record.
  Worst surface error 1.3e-6 and 8.0e-7. The GPU encoder itself was checked bit for bit in 3c.
- `MaterialsMtlxLoadTests`: a document definition of a kind gives the schema `RegisteredKindSchema` gives; another default
  is an error; padding of missing record components.
- `ctest -R "Material|Slab|Mtlx" -j16` (ninja-renderer-host): 48 of 48 pass.

**Gate (demo).** `MaterialBaselines.cs`'s kinds row (floor, clay_sphere, kind_clay_sphere, kind_tinted_sphere) with
`BR_EXAMPLE_MATERIAL_KINDS=1`, programs on and off (`BR_MATERIAL_PROGRAMS=0`), two launches each, per mode.
- Programs on: 4 binds, 2 programs (the two kind spheres share one), gaps 0. Before: the kind spheres were `extension_kind`.
- All launches in one lighting state (mean luminance 0.7523 deferred, 0.7546 stochastic). No failed graph builds. The
  spheres drew in every launch.

  | Pair (whole frame) | deferred_vsm tile_max | mean_abs | mean_ratio | stochastic tile_max | mean_abs | mean_ratio |
  |---|---|---|---|---|---|---|
  | off against off (noise) | 0.0106 | 0.0039 | 0.99994 | 0.0142 | 0.0037 | 0.99985 |
  | on 1 against off 1 | 0.0139 | 0.0045 | 1.00012 | 0.0140 | 0.0037 | 0.99989 |
  | on 2 against off 2 | 0.0032 | 0.0010 | 1.00001 | 0.0053 | 0.0017 | 1.00005 |

- Kind sphere pixels (header bit 18, registered, in every launch; 359,000 pixels): relative mean absolute difference, on
  against off 0.18-1.0% (deferred) and 0.19-0.81% (stochastic); off against off 0.86% and 0.80%. Sphere means agree to 3-4
  digits: clay (0.6342, 0.4112, 0.2686) off, (0.6339-0.6342, 0.4110-0.4111, 0.2685-0.2686) on; tinted (0.2539, 0.4218,
  0.2791) both.
- Headers are the fixed path's (`0x80040017` on the kind spheres, the same counts within edge jitter). Base colour,
  specular/occlusion and emissive planes are bit for bit equal on the kind spheres. Normal-roughness differs in every
  launch pair, programs off too (jitter).
- Control: the plain clay_sphere, same base colour, is (0.939, 0.615, 0.411). A program that lost the kind would show that.
- The record pool is a buffer: `capture.hdr` cannot read it ("raw readback has no footprint"), so record words were checked
  by the WARP and T1 tests, and in-app through the lit image.
- `ProgramKinds.cs` (3c) waited for the live row count to grow, which it no longer does: the content rows are already
  bound. It now waits for a new program. Its pairs: tile_max 0.0188 (A/A) and 0.0216 (bound by name).

**SARP.** No SARP material uses a registered kind. The library version changed, so every content program gets a new name.
SARP needs a preprocess run before a warm launch, as after 4b, 4c and 4d. Not run here.

**Traps.**
- The name binding of `ProgramKinds.cs` now replaces a content binding, so row counts do not change.
- A document that declares a registered kind with different defaults (for example the old `kind_programs.mtlx` with
  `albedo`) is now a load error when the module registered the kind.
- `Arg` holds a `string_view`: the record parameters' names must outlive the call (a deque in `BuildOpenPBRSurface`).

**Open.**
- Registered kinds with glint inputs (none exist).
- Descriptions whose record the schema cannot state stay on the fixed path. They go when the fixed path is deleted
  (stage 14), with a kind-specific `RecordInputs` or by giving up exact parity.

**Files.** BasicRenderer: SlabCore `SlabKinds.h`, `MaterialGraph.h/.cpp`, `MaterialLibrary.h/.cpp`; `src/MaterialKinds.cpp`,
`include/Materials/MaterialKinds.h`, `src/mtlx/MaterialsMtlxLoader.cpp`, `tests/MaterialsMtlxLoadTests.cpp`;
`Plugins/ExampleMaterialKinds/src/ExternalDiffuse.cpp`; `MaterialDescriptionGraph.h/.cpp`,
`tests/MaterialDescriptionGraphTests.cpp`, `tests/MaterialsCodegenGpuTests.cpp`, `BasicRenderer/CMakeLists.txt`;
`Scripting/Scenarios/Materials/kind_programs.mtlx`, `ProgramKinds.cs`; docs. SARP: none.

### Stage 4f: census (done 2026-12-10)

What still runs on the fixed path after 4a-4e, and why. Here "fixed path" means the visibility bins: a row that no
program binds keeps its variant's bin. Forward/AVBOIT, reflections, the path tracer and the alpha tests still read the
fixed rows of every material until stages 6-10, by plan.

**Census tools.**
- Each row that stays on the fixed path logs its name and reason once: "Material programs: '<name>' keeps the old path
  (gaps: <names>)", or "(no description)". The summary line ("Material programs (content): ...") still counts rows by
  reason. Compile failures were already logged by name.
- `SARP_SHADER_CACHE_DIAGNOSTICS=1` lines now give the wall time of each store miss ("compiled in N ms").
- The preprocess line "Content material programs: ..." now names the slowest program and its wall time.
- Counts are offers: a row offered twice (a new revision) counts twice. The census scenes offer each row once.

**Demo census.** Scratch scenario `Census4f.cs`: one scene per launch, stochastic lighting, `material.programs` after
`WaitUntilStable` and 120 frames, then a surface capture to check that models draw (D3). No launch below failed a graph
build (D4).

| Scene | Rows | Bound | Programs | Bins | Old path | Covered pixels | Program lines (bytes) |
|---|---|---|---|---|---|---|---|
| fixtures | 18 | 18 | 3 | 3 | 0 | 69.0% | 165-276 (7.4-13.1 KB) |
| gltfext | 10 | 10 | 3 | 3 | 0 | 67.5% | 165-287 (7.4-13.9 KB) |
| glint | 5 | 5 | 3 | 3 | 0 | 65.7% | 165-219 (7.4-10.5 KB) |
| kinds (`BR_EXAMPLE_MATERIAL_KINDS=1`) | 4 | 4 | 2 | 2 | 0 | 65.7% | 165 (7.4 KB) |
| Bistro | 131 | 131 | 7 | 7 | 0 | 99.6% | 244-317 (11.3-15.0 KB) |
| Parallax panel (4b) | 1 | 1 | 1 | 1 | 0 | 71.2% | 243 (11.4 KB), parallax |
| Displaced panel (4c, `BR_TEST_REYES_ANY_HEIGHT=1`) | 1 | 1 | 1 | 1 | 0 | not drawn (traps) | 186 (8.9 KB), displacement |

The gate holds: no non-terrain row stays on the fixed path in the demo scenes. No row failed to compile and none had no
description.

**SaveLab census.** Host built from BR cd0d14f4 and SARP 789bd5e plus this change. Preprocessed 05:08-05:13 (exit 0,
with the triplanar fix), redeployed 05:14 for the preprocess summary line (no program text change). Radius 20,
stochastic, no path tracing. Six launches: two programs on and two off at the census pose, one each at the terrain pose.
Each took a capture, a profile (statistical profiler) and a GPU timeline.

| | Census pose, on | Census pose, off | Terrain pose, on | Terrain pose, off |
|---|---|---|---|---|
| Ready (s) | 11.4, 9.3 | 7.7, 8.0 | 7.6 | 7.5 |
| Shader compile tasks (readiness) | 0, 0 | 0, 0 | 0 | 0 |
| Store compiles | 1 (voxel variant, D1); 1 program + 1 absorbed | 0, 0 | 0 | 0 |
| Rows offered / bound | 3,814 / 3,813; 3,815 / 3,814 | - | 3,815 / 3,814 | - |
| Programs | 13; 15 | - | 14 | - |
| Bins | 13 + 1 voxel variant; 15 + 1 | - | 14 + 1 | - |
| Old path | terrain 1 | all | terrain 1 | all |
| `EvaluateMaterialGroupsPass` (ms) | 1.138, 1.161 | 1.037, 1.047 | 1.363 | 1.236 |
| Frame (timeline, median span, ms) | 11.44, 11.26 | 11.34, 11.15 | 11.09 | 11.09 |
| Material tables in the frame (under 64 px) | 750 (494) | 744 (490) | 354 (138) | 350 (131) |

- The only row on the fixed path is "SARP Terrain Material" (gap `terrain`, C5, OP7). Gaps `glint_footprint`,
  `additional_textures` and `extension_kind` do not occur, and no row failed or lacked a description. The preprocess saw
  the same: 28,590 static descriptions, 0 not covered, 0 failed, 27 programs.
- The program set varies by launch (13-15), as in 2c-4d, because content at the edge of the load varies. Rows offered
  are the same at both poses: the load is by cell, not by view.
- Runtime compile: in one launch two programs appeared that the preprocess did not compile, alpha-tested tree branches
  (`tundradriftwoodbranches01`, one- and two-sided). One compiled in 6.3 s, the other was absorbed (an identical
  artifact). The driftwood content loads in some launches only, programs off too. Its rows render on their variant's bin
  until bound, so readiness does not wait on it. Why the preprocess's static descriptions miss it is not known (open).
- The voxel variant compiled in the first launch after deploy and hit the store after that: D1 (stage 5).
- Readiness with programs on (9.3-11.4 s) is behind off (7.7-8.0 s) at the census pose. The first launch also compiled
  the voxel variant. 4d saw 7.6-8.9 s in all seven launches, and the terrain-pose pair is even. Two launches are not
  enough to call it.

**P1.** Evaluation costs 0.10-0.13 ms more with programs on (9-11%) at both poses. Frame time does not move: 11.26-11.44
on against 11.15-11.34 off at the census pose, 11.09 against 11.09 at the terrain pose. Evaluation runs on the compute
queue beside graphics work, so the extra time is hidden. Still open (§7).

**P2: generated code and compile time.**
- Sizes per scene are in the tables above. SaveLab: 15 programs, 165-955 lines (7.4-40.4 KB), 214 KB in all. Parallax
  programs are 270-331 lines; the triplanar program (2 textures and an atlas height) is 955.
- **Fixed: the triplanar density was a parameter per call.** `Density()` in `MaterialLibrary.cpp` made a new
  `object_texel_density` parameter for every triplanar call. Each became its own instance constant, so the compiler
  could not see that the calls' coordinates (object position times density) are equal. Now one parameter serves every
  call. In the SaveLab triplanar program: 1,408 to 955 lines (65.3 to 40.4 KB), cellnoise calls 36 to 18, constant
  block 80 to 64 bytes. The 9 tap coordinates and hashes are now computed once, before the branches, and shared by both
  files. Texture samples stay lazy (24 `[branch]` blocks, 19 samples, as before). The hashes now run for all 9 taps;
  before, each file ran them only for planes and taps with weight. That is ALU traded for a third less code. Output is
  identical (the same values). Programs with triplanar get new names; SARP needs a preprocess (done here).
- **Left: per-file branches.** Each file still has its own plane and tap branches, with the same conditions (v8, v74,
  v137 and their taps). Fusing sibling branches with equal conditions in the generator would give one branch per tap
  for all files. Not done: it is a generic codegen change (Materials_Codegen.md §3), for stage 5's coalescing, where
  maximal programs carry every triplanar slot.
- **Compile time is the host kernel, not the program.** One program compiled alone at runtime in SaveLab took 6.3 s (a
  296-line program). Fixed-path variants compiled in the same session took 9.2-9.6 s. In the demo, 3 fixtures programs
  took 7.7-8.7 s each and Bistro's 14 evaluation compiles took 9.9-14.2 s, all in parallel (wall times). Program size
  (165-955 lines) is small beside `materialEvaluate.hlsl` and the lighting form it includes. The preprocess compiled
  SaveLab's 27 programs in about 31 s of wall time in parallel (40.0 s with 27 compiles, 9.1 s with 2).

**Vertex alpha (recorded).** Nothing on the GPU reads it. `MaterialGeometry::vertexColor`, the CLod resolve samples and
the forward surface carry `float3`. The program host serves `color0` with alpha 1 (`materials_program_host.hlsli`). The
only reader is the USD importer: `brniflyVertexAlpha` with a masked decal sets a vertex alpha cutoff at extraction
(`USDGeometryConversion.cpp`, `USDGeometryExtractor.cpp`). SARP's grass reads vertex alpha in its own shader
(`SARPGrass.hlsl`), outside material rows (stage 11).

**AdditionalTextures (recorded).** No importer fills `MaterialDescription::additionalTextures`. Its only writers are the
cache readers (`NifLoader.cpp`, `USDMaterialCache.cpp`, which restore what was written) and copies (`Material.cpp`,
`Material.h`). SARP's `AssetBridge` and `MaterialBridge` do not set it. Only tests reach the gap.

**What remains on the fixed path, and who owns it.**

| Reason | Rows in the census | Closes it | Owner |
|---|---|---|---|
| `terrain` | SaveLab: 1 | Terrain as a program | OP7 (C5); stage 13 moves it off `MaterialInputs` |
| `glint_footprint` | 0 | The host's glint footprint in the base colour's UV set under the UV transform, or in the triplanar dominant projection | Closed by stage 4g (`glint_texcoord`) |
| `extension_kind` | 0 | Settled in 14a: an approximation the row binds without (`kind_as_base`), not a gap | Closed by stage 14a |
| `additional_textures` | 0 | Settled in 14a: an approximation (`additional_textures_ignored`), not a gap | Closed by stage 14a |
| Program not yet bound | transient | The proxy program | Stage 5 |
| Runtime compile of content the preprocess missed | 1 program, one launch | Find why the static descriptions miss it | Stage 5 (warming, with D1) |

**Decisions.**
- Stage 4 is closed except 4c2 (closed since, below). The demo gate holds without exceptions.
- The density fix is in stage 4's scope (library coverage), small, and changes no value. The branch fusion is not.
- `kOpenPBRSurfaceVersion` stays at 5: the fix changes graphs, so program names, but no argument.

**Traps.**
- The preprocessor logs at warning level unless verbose, so `SARP_SHADER_CACHE_DIAGNOSTICS` lines and other info lines
  do not reach its log. Only its own printed lines (such as the content programs summary) do.
- The displaced panel did not draw in any of five launches. Without `BR_DEMO_TERRAIN_RVT=1` the graph build fails ("No
  resource provider registered for key: Terrain::RvtInfo"). With it, the HDR readback timed out in both launches with the
  program pending, 4c's trap. The census of its row (bound, no gap) holds; the image does not.
- The first demo launch after other agents' shader edits compiled for 40 s and timed out; rerun once the store is warm.
- Store compile times are wall times under parallel compiles and scene loads. Compare a lone compile, or count them.

**Files.** BasicRenderer: `Plugins/Materials/SlabCore/src/MaterialLibrary.cpp` (shared density),
`src/Integrations/Materials/Store/MaterialManager.cpp` (census lines), `src/Pipeline/PipelineState/PSOManager.cpp`
(diagnostics time), `src/Pipeline/ShaderCompilation/ShaderArtifactCompilation.cpp` and
`include/BasicRenderer/Assets/ShaderArtifactCompilation.h` (slowest program), docs. SARP: `docs/preprocessing.md`.

### Stage 4c2: dicing and fetch through the program (done 2026-12-10)

CLod's Reyes dicing calls the bound program's displacement (`EvaluateDisplacement`) for rows that bind to a program with
a displacement output. The Reyes fetch (`MaterialsProgramFetch`) reads the same per-row entry, so the dicer and the fetch
switch together. Unbound rows keep the fixed row.

**The dispatch.**
- A generated file, `MaterialsPrograms/d_<id>.hlsli`, defines
  `MaterialsDisplacementDispatch(caseId, sample, row, out displacement)`: a switch over the live programs that have a
  displacement output. `<id>` is a 64-bit FNV hash of the file's text, so the name follows the content.
- The case id is the low 32 bits of the program key (nonzero). A program displaces when its metadata names a UV set
  and at least one displacement role. Since OP6.4 the case id comes from the displacement slice's key
  (`GeneratedProgram::displacementKey`, a hash of `EvaluateDisplacement`'s text), so programs with equal slices share one
  case (Materials_Codegen.md §6). The row record's displacement entry is a `uint4`: case, instance row, UV set and the
  binding's displacement bound (W18). The program path's dicing, Reyes candidacy (`ClodHostHasMeaningfulDisplacement`) and
  Reyes fetch read only that entry; `MaterialInfo` is read for displacement only on the fixed (terrain) path.
- The empty set has a file and an id too. A pass always compiles with the define, so there is one variant shape.
- The host passes it to CLod as `MATERIALS_DISPLACEMENT_DISPATCH="MaterialsPrograms/d_<id>.hlsli"`.
  `clodHostDisplacement.hlsli` includes it through `clodProgramDisplacement.hlsli`.
- The dispatch compiles the program host in a point-only mode (`MATERIALS_HOST_POINT_ONLY`). There is no visibility fetch
  or CLod fetch, and a sample is a point: position, normal, the one UV, the instance row. Derivatives are zero, so
  textures sample level 0. Other UV sets, vertex colour and the tangent frame are missing.

**Variants in CLod.** `CLodDisplacementVariants` (CLod) holds the active variant and the target the host offers
(`CLodHostServices::displacementVariant`).
- The Reyes raster, deep-visibility and VSM raster passes declare their pipeline through `CLodDisplacingPipeline`.
  `WorkGraphCullingPass` joins as a participant when its Reyes node is on.
- The first displacing pass takes the host's target at once. Later targets build in the background: pipelines through
  `RequestPipeline`, the work graph through the new `RequestWorkGraph`.
- When every displacing pass is ready, all switch in the same frame. Until then the old variant serves.
- CLod never names materials. The variant is an id and a define list.

**The work graph build is asynchronous.** `IModulePipelineService::RequestWorkGraph` returns a future-like request
(`ModuleWorkGraphRequest`). The default implementation builds synchronously; BasicRenderer's host builds on a worker
(`std::async`). `WorkGraphCullingPass` keeps its graph until the new one is ready. A failed build logs and keeps the old
graph. Built graphs are cached by description, so passes of the same shape share them. A shader reload is asynchronous
too.

**The per-row entry.** `Materials::Programs::Displacement`: one `uint2` per material row, (case, instance row). 0 means
the fixed row. A row is written only when:
- its program has a case,
- its Reyes patch variant is live,
- the case is in the dispatch CLod runs now (the host reads the active id from CLod),
- the test switch is off.

`BR_TEST_REYES_DICE_FIXED=1` keeps every row on the fixed row with programs on.

**Semantics.**
- Value: `EvaluateDisplacement`, `mix(min, max, h)`. Magnitude: the row's host scales,
  `p + n * (value * objectReyesDisplacementScale) * fade`, as the fixed path.
- Patch bounds and splitting stay from the material row (`max(|min|, |max|)` times the host scales).
- A missing texture gives 0: the point host flags a sample of a missing descriptor, and the dispatch then returns 0. This
  matches the fixed path's `heightMapIndex == 0`.
- A row whose `heightMapIndex` is 0 is not displaced, as the fixed path.
- The atlas is read as stored (`heightUntransformed`, 4c1).
- The program's `mix` is `min * (1 - h) + max * h`, the fixed path's `min + range * h`. They are not bit-identical; the
  gate shows them within noise.

**Compile upfront (D1, the Reyes part).**
- At bind: a displacing program's Reyes patch variant is built with the program, not on classification demand.
- Preprocess: `PrecompileContentMaterialPrograms` compiles the Reyes variants of displacing programs and writes the
  dispatch and `displacement_set.txt` to the program archive. It then replays the manifest lines that carry
  `MATERIALS_DISPLACEMENT_DISPATCH`, with the new dispatch substituted (`PSOManager::PrecompileRecordedShaderBundlesWithDefine`).
- Runtime: the first use reads the archive's set and makes the same dispatch, so a warm launch starts on it. No
  background switch happens.

**Tests.** `ctest -C RelWithDebInfo -R "Material|Slab|Mtlx|SARPSourceAudit|PublicHeader" -j16` (ninja-renderer-host):
49 of 49 pass. No WARP dispatch test: the dispatch compiles into CLod's passes, which the WARP harness does not build.
The demo checks it.

**Gate (demo).** The 4c1 panel, `BR_TEST_REYES_ANY_HEIGHT=1`, `BR_DEMO_TERRAIN_RVT=1`, Reyes on,
`objectReyesDisplacementScale` 1, raster, stochastic off. HDR, whole frame. "Fixed" is `BR_TEST_REYES_DICE_FIXED=1`
with programs on.

| Comparison | Rel abs diff | Ratio | Pixels over 5% |
|---|---|---|---|
| Program against program (noise) | 0.44% | 1.0000 | 0.03% |
| Fixed against fixed (noise) | 0.24% | 1.0000 | 0.02% |
| Program against fixed (three pairs) | 0.15-0.45% | 1.0000 | 0.01-0.03% |
| Reyes on against off | 22.88% | 1.0082 | 65.4% |
| VSM Reyes: fixed against fixed (noise) | 0.23% | 0.9999 | 0.01% |
| VSM Reyes: program against fixed (two pairs) | 0.31%, 0.34% | 1.0000 | 0.02% |

- Depth, program against fixed: mean relative difference 7.8e-5; noise pairs 1.6e-4 and 6.4e-4.
- Logs: the empty dispatch is active from the start. The one-program dispatch builds in the background and is active
  in every displacing pass 0.15 s later (warm store). "1 material rows displace through their program" with the
  program path; no such line with the switch.
- VSM: `clodVsmRasterMode` 2 (Reyes) gives 2 displacing pipelines (patch raster and VSM raster). Cold, the VSM variant
  compiled for about 30 s while the old variant served; the switch frame was not slow.
- No hitch: no slow frame (over 16 ms) at the switch. The only slow frames are the capture's graph rebuild, 4 s later, in
  both modes.

**Gate (SaveLab).** `build.cmd 16`, preprocess, a recording launch, preprocess, gate launches.
- First preprocess: 27 programs (1 Reyes variant), dispatch `d_ba5747d770618fcb` over 1 program, 0 pass bundles with it
  (none recorded yet). 508 recorded bundles in 272.9 s: the host shader edits invalidated them.
- Recording launch: the dispatch is active from the start (archive seed); 47 rows displace through the program.
- Second preprocess: 510 bundles resolved in 0.49 s; 1 displacing pass bundle compiled with the dispatch.
- Gate launches: ready at 10.3 s and 8.6 s, 0 shader compile tasks; the store had 220 hits and compiled 0.
- Images at the census pose (mean absolute HDR difference): program against program 0.0272, fixed against fixed 0.0321,
  program against fixed 0.0278 and 0.0307, Reyes on against off 0.0265. On against off is within noise, so this view has
  no measurable Reyes pixels and does not discriminate. The demo is the exact check.

**Decisions.**
- A separate per-row buffer, not a bit in the binding, holds the case and the instance row. The dicer reads it without
  the binding table.
- One switch for all displacing passes: a new variant is active only when every pass has it. The fixed row serves until
  then, so a pass never dices through a dispatch the fetch does not know.
- Point-only host mode, not a second host: the dispatch reuses the program host's interface with fewer includes.
- The library never names CLod. CLod never names materials.
- The 4c1 plan to make the Reyes variant at bind holds. The classification demand bit stays as a fallback.

**Traps.**
- The first launch after a dispatch change records its pass lines. The preprocess compiles them only on its next run:
  deploy, preprocess, launch, preprocess.
- `clodVsmRasterMode` through `settings.set` needs an integer (2 = Reyes). `ctx.Settings.Set` rejects the enum type.
- The default VSM raster mode (Standard) has no Reyes pass, so the demo had 1 displacing pipeline. Pure compute (the
  default) has no work graph participant.
- The work graph's Reyes visibility (`clodWorkGraphReyesVisibility`, culling backend 0, software raster 2) does not
  compile (`workGraphCulling.hlsl`: `splitDiceOutputCounts` index 4 out of bounds; `DecodeSkinnedPosition` called with 7
  arguments, needs 9). This predates 4c2. CLod shaders are unchanged. So the work graph participant is not exercised
  live. With the compute software raster, the work graph backend draws no Reyes: the image matches Reyes off.
- The live-rows count grows as SaveLab streams. The log names it once and on a dispatch change; the stats carry the count
  (`material.programs`: `displacement_live_rows`, `displacement_dispatch`).

**Left for stage 5.**
- D1: voxel variants at bind, and removing `GeometryVariantDemand` and its readback.
- The bind does not check that `displacementUvSet` equals the row's height UV set. They are equal by construction.
- The work graph Reyes visibility compile failure (above).

**Files.** ORGModuleServices: `Modules/ModulePipelineService.h`. ClusterLOD: `CLod/Runtime/CLodDisplacementVariants.h`,
`Reyes/CLodDisplacementVariants.cpp` (new), `CLodHost.h`, `CMakeLists.txt`, `WorkGraphCullingPass.h/.cpp`,
`ReyesPatchRasterizationPass.h/.cpp`, `ReyesDeepVisibilityRasterizationPass.h/.cpp`,
`ReyesVirtualShadowRasterizationPass.h/.cpp`. BasicRenderer: `Modules/BrModuleHost.cpp`,
`Integrations/CLod/BrCLodHost.cpp`, `BrCLodBindings.cpp`, `Materials/Programs/BrMaterialPrograms.h/.cpp`,
`Materials/Evaluation/BrMaterialEvaluation.cpp`, `BasicRenderer.cpp`, `PSOManager.h/.cpp`,
`ShaderArtifactCompilation.cpp` and `include/BasicRenderer/Assets/ShaderArtifactCompilation.h`; shaders
`host/materials/materials_program_host.hlsli`, `materials_program_pixel.hlsli`,
`include/materials/clodProgramDisplacement.hlsli` (new), `clodHostDisplacement.hlsli`, `clodReyesDisplace.hlsli`; docs.

### Stage DT: determinism (done 2026-12-10, SaveLab part open)

**D4, alias placement failures.** Cause: a race between a staged graph build's frame placement and the running graphs'
first preparations. The upscaling pass declares its textures `LegacyInterop` (HDR colour, motion, depth, upscaled HDR,
and with Ray Reconstruction also the RR guides and two surface targets). Each graph notes these during its first
preparation, after the S epoch has already alias-placed them. A staged build's placement then sees them as no longer
placeable, drops them from its entries, and packs other resources into their bytes, while the running graph still
holds them there. `ValidateAliasOrder` throws "overlapping unordered lifetimes", the build is dropped, and BR rolls the
recipe back. The 34078720-byte size is an RGBA16F target at 2560x1600. RVT only changed the timing.

Fix (ORG `FramePlacement.cpp`, `Keeping`): a pin whose resource no entry names is "held". It keeps its bytes for the
whole frame, so nothing is placed over it; a placed resource that collides moves (`KeptMoved` names the held one).
`FramePlacedResidents()` reports `legacyInterop`, and `KeepRunning` passes it as the pin's `held` flag with its name.
`ValidateAliasOrder`'s message now names the passes (slot and debug name) and resources. Test: case 3b in
`FramePlacementTests.cpp` (`OpenRenderGraphPersistentVulkanHostTests.StagedPlacement`).

Before: about half the launches failed a build (9 of 15 old parallax logs). After: 0 failed builds in every batch of
this stage (parallax 10, 8, 14 under CPU load, 10 at a fixed frame; Bistro 8 and 8; displaced panel with
`BR_DEMO_TERRAIN_RVT=1` and Reyes 10).

**D2, two lighting states.** Not a separate defect. State B launches (mean luminance about 0.502) all had "frame graph
build 2 failed" and a rollback to DLSS Ray Reconstruction with stochastic lighting off; state A (0.490) is plain DLSS.
After the D4 fix every launch is in state A (mean 0.48995-0.49001).

**D3, launches with no instances.** `instances=0` appeared only in launches where D4 fired (s3f d_flat, d_rvt; s4 t_on4;
s4c noswitch_on, noswitch_on3): the scene's graph never attached. Not seen since. In every launch since, `surface.pick`
answers and the RVT batch wrote all 16 raw surface files in 10 of 10.

**HDR capture timeouts.** Cause: the material table root never published (`desiredRevision=0`), so
`Renderer::Update` returned early every frame and no readback ran. The table waits for all rows; the only row waited on
two texture bindings; those waited on their texture residency, which was Blocked with its dependency ready. The
residency polls a DirectStorage upload by answering `RetryAfter`. The async state graph's drain handles due retries
before it applies completions, so a retry pushed by a completion in the same drain, or one left when the 2 ms budget
cut the retry loop short, scheduled no drain. With frames stopped, nothing else woke the graph until shutdown. CPU
load made it likely. Fix (ORGModuleServices `StateGraphImplementation.h`): after the completions, the earliest retry
deadline always schedules a drain. Before: 3 of 10 launches (parallax), 2-5 of 12 under CPU load (32 busy processes).
After: 0 of 14 under the same load, and 0 in the 50 launches after it. `AsyncStateGraphTests` pass.

Diagnostics kept: the 5 s stall log now adds the material table's commit state, rows requested, applied and refused,
the last row's blockers, and for a texture binding not yet requested, its residency and processed-texture state
(`MaterialManager::DescribeSnapshotCommit`, `TextureStreamingManager::DescribePipelineTexture`). A table capture
deferred for over a second, a refused row and a refused table root are logged.

**"surface" raw captures with Reyes and RVT.** They work: 16 raw files in each of 10 RVT launches. The
"anchor not found" warnings are readback captures registered `After('EvaluateMaterialGroupsPass')` in host epoch graphs
that do not have that pass (14 per launch); they are ignored, and the captures in the graph that has it run.

**Noise and the capture mode.** Between launches the main difference is the renderer frame the capture lands on. The
jitter phase, `PerFrameCB.frameIndex` and the VSM frame index all follow it; two launches captured at the same renderer
frame differed by 0.004%, at different frames 0.13-0.19%. Jitter off alone did not help (0.13-0.24%). New:
`capture.hdr` `"at_frame"` reads a given renderer frame, and `renderer.deterministic` exposes the profiler's
deterministic mode (frame time zero, jitter off, streaming feedback frozen; leaving it now restores the jitter from
`enableJitter`). docs/determinism.md describes both.

| Scene (raster, DLSS) | Without `at_frame` | With `at_frame` |
|---|---|---|
| Parallax panel, programs off | median 0.18%, max 0.195% (14) | median 0.004%, max 0.032% (10) |
| Bistro | 1.9% (2) | median 0.30%, max 0.36% (8); with `renderer.deterministic` 3.3% (8) |
| Displaced panel, RVT, Reyes | | 9 of 10 at 0.002-0.03%, one at 20% |

The parallax panel meets the gate (under 0.1%). Bistro does not: what is left is temporal history differing with
streaming arrival (foliage, emissive bulbs), inherent to streaming timing. `renderer.deterministic` freezes streaming
wherever it stands, so it made Bistro worse; use it only on settled scenes. The RVT outlier started late (capture
requested at frame 624 against about 337) and made one more frame placement; not root-caused.

**SaveLab.** Not measured: the owner cut the stage's runs. From the demo, the expected main cause is the same frame
index dependence (jitter, noise seeds, VSM). Whether the SARP host's captures can take `at_frame` is not checked.
Measured since in stage 5a.

**Also seen.** Thousands of "DXN GetCompletedValue called with a stale timeline handle" errors in a normal run.
"Replacement lost a required descriptor snapshot" (host epoch 1) in the work-graph backend runs of 4c2. Not chased.

**Files.** OpenRenderGraph: `include/Render/RenderGraph/FramePlacement.h`, `src/Render/RenderGraph/FramePlacement.cpp`,
`src/Render/RenderGraph/RenderGraphPersistentStructural.cpp`, `src/Host/FramePlacement.cpp`,
`src/Render/RenderGraph/PersistentGraph.cpp`, `tests/FramePlacementTests.cpp`. ORGModuleServices:
`include/ORGModuleServices/Async/Detail/StateGraphImplementation.h`. BasicRenderer: `src/BasicRenderer.cpp`
(`at_frame`, `renderer.deterministic`), `src/Runtime/Renderer/RendererSceneIngestion.cpp`,
`src/Runtime/Renderer/RendererFrameUpdate.cpp`, `src/Integrations/Materials/Store/MaterialManager.h/.cpp`,
`src/Assets/Textures/Streaming/TextureStreamingManager.h/.cpp`, `TESTING.md`, `docs/determinism.md` (new), docs.

### Stage 5a: SaveLab baseline (done 2026-12-10)

SaveLab captures can now read an exact renderer frame. With that, launch-to-launch noise at the census pose is small, and
programs on against off shows two real differences: triplanar (known, 4d) and back-face normals on two-sided foliage (new,
open).

**Exact frames in SARP.** SARP's `frame.capture` takes `"at_frame": N`, as `capture.hdr` does. The readbacks are queued
when the renderer's frame count reaches N (SARP `FrameCapture.cpp`, `TickFrameCaptures`, called once per host loop before
`Render`). A request after N fails, and a job whose frame passes before it queues fails. The manifest records `at_frame`
and `issued_frame`. The host also gains `renderer.deterministic`, as the demo has. Documented in SARP
`docs/live_pso_profiling.md`; determinism.md points to it.

**Fixed: one capture could read two frames.** The readback service's copy pass took its requests in `Record`. Recording
runs on the submission thread, a frame behind the render thread, so a request made between frames went to whichever
sites had not yet recorded: some targets from frame N, the rest from N+1. Seen once in 10 exact captures before the fix:
the surfaces of one capture came from another jitter phase than its lit HDR (base colour 13% against the other launch,
lit 0.34%). Now the pass takes its requests in `Prepare` (render thread, one frame at a time), so every site reads the
same frame; requests a frame does not record go back to the site (BR `ReadbackCaptureService.cpp`). This also applies to
the demo's `capture.hdr`. It moved which frame "N" reads by one: captures from before the fix do not pair with captures
after it.

**Runs.** Host from BR cd39f481 and SARP 7993812 plus this change. `build.cmd 16`, then preprocess 13:15-13:17 (exit 0;
dispatch `d_ba5747d770618fcb` as in 4c2, 1 displacing pass bundle compiled, store 0 compiled, so the 4c2 second preprocess
was not needed). Redeployed once for the readback fix (no cache input). Census pose, radius 20, stochastic, 1711x1048.
Ten launches, each under 40 s: programs off 5 (one stalled, below), on 5 (two of them short, for picks). Each full launch
took an unaimed capture, exact captures at frames 700 and 716 (and 800-803 after the fix), then deterministic mode with
captures at 1100 and 1116, then stochastic lighting off with captures at 1600 and 1616, then a profile.

| | Programs off | Programs on |
|---|---|---|
| Ready (s) | 8.2, 8.1, 7.8, 8.9; one launch never (stall) | 7.4, 9.2, 8.5, 8.2, 7.6 |
| Shader compile tasks (readiness) | 0 | 0 |
| Store compiles | 0 (first launch: 2 compiled, 6 absorbed, all deferred variants without stochastic lighting, at the toggle) | 0 |
| Rows offered / live | - | 3,814-3,826 / 3,814-3,817 |
| Programs | - | 15-16 |
| Bins | - | 17-19 (programs, 1-2 Reyes patch variants, 1 voxel variant) |
| Old path | all | terrain 1 |
| `EvaluateMaterialGroupsPass` (ms, statistical profiler) | 1.064, 1.073, 1.041 | 1.177, 1.223, 1.187 |

**Images.** Relative mean absolute difference over pixels both captures cover. "Triplanar" is 4d's mask (26,222 pixels,
picks of s4d_on3 applied by pixel). Same build, same frame unless noted.

| Pair | Base | Normal | Lit HDR | Upscaled | Triplanar lit |
|---|---|---|---|---|---|
| Off against off, frame 716 | 0.007% | 0.358% | 0.337% | 0.170% | 0.07% |
| On against on, frames 700-801 (4 pairs) | 0.007% | 0.103-0.362% | 0.133-0.339% | 0.057-0.211% | 0.02-0.05% |
| Off against off, deterministic | 0.007% | 0.102-0.359% | 0.327-1.35% * | 0.23-3.8% * | 0.04-0.99% * |
| Off against off, deterministic, stochastic off | 0.007% | 0.101-0.358% | 0.262-0.589% * | 0.24-4.3% * | 0.02-0.52% * |
| On against off, 10 pairs at 700-1616 | 0.743-0.746% | 3.50-3.78% | 1.77-2.04% | 0.90-1.30% | 10.3-10.5% |
| Not exact: unaimed captures, other launch | 0.007-16% | 0.36-46% | 9-32% | 0.5-1.3% | |
| Same launch, next frame (800 against 801) | 10.9-14.6% | 33-41% | 20.7-27.5% | 0.17-0.21% | |

\* The larger values pair a capture from before the readback fix with one after it, so they are one frame apart.
Lit mean ratio on against off: 1.0014-1.0029.

**Noise by cause.**
- **The frame (jitter phase).** Without an exact frame, captures differ by the jitter phase: 11-15% base colour and
  33-41% normal between consecutive frames. Unaimed captures that happen to share the phase (frames 48 apart) agree in
  base colour (0.007%). At an exact frame, base colour agrees to 0.007% in every pair.
- **Time within a launch** (same phase, 16 frames apart): base 0.000%, normal 0.04%, lit 2.8%, upscaled 0.25%. In
  deterministic mode lit 1.96%, upscaled 0.12%; with stochastic lighting off too, lit 0.59%, upscaled 0.02-0.05%. So of
  the 2.8%: about 0.85 points follow time and jitter, about 1.4 the stochastic lighting's per-frame seeds, and 0.6 the rest
  (virtual shadow maps' frame index, temporal history).
- **Between launches at an exact frame**, what is left is content and streaming. Stochastic lighting adds 0.06-0.08 points
  of lit (0.337 to 0.262 off; 0.133 to 0.076 on). Deterministic mode does not lower it. The normal noise falls in two
  groups, 0.10% and 0.36%, by launch pair, with base colour equal: content that loads in some launches only (the
  driftwood branches of 4f are the likely case; not confirmed).
- **Wind** is not a cause: `proceduralWindDisplacementScale` is 0 in SaveLab.

**Noise floor for later SaveLab gates.** Exact frame (`at_frame`), same build, census pose, stochastic: base colour
0.007%, normal 0.36%, lit HDR 0.34%, upscaled 0.23%, the triplanar mask 0.08%. Treat a difference above twice these
(base 0.02%, normal and lit 0.7%, upscaled 0.5%) as real. Captures without an exact frame cannot gate pixels. Compare
exact captures only within one build of the readback service (the fix moved the frame by one).

**Programs on against off, explained.**
- Triplanar: 10.3-10.5% lit on 4d's mask, against 0.02-0.08% noise. It is the hash change of 4d (not bit-exact, by
  decision). 4d's mask missed most triplanar pixels: picks show three more large tables are triplanar
  (`Material_81c633e80b74#tes-texture-override` rocks and tundra, `Material_e94f8cca9a7b#tes-texture-override` mountain
  slab), 71,054 pixels in all (5.3% of covered pixels), base 10.2%.
- Outside triplanar, base colour agrees (0.017% against 0.008% noise), except two small tables (3,171 pixels, base 6.4%):
  `Material_22b33b9787de` (field grass on `RockPileM02Tundra`) and `Material_6c981e1ac10c` (mountain slab on `RockM01`),
  sampling mode 0. Not explained (open).
- **Normals on two-sided foliage are opposite.** Outside triplanar, normal-roughness differs by 3.2% (noise 0.11%), and
  roughness, specular-AO and emissive are equal. The difference is 21,012 pixels (1.6%) whose normals point the other way
  (median dot -0.999). Picks: pine branches (`treepineforest05`, `treepineforestsnowl04`), driftwood branches
  (`tundradriftwood01`), a merged mountain cliff part. Most are alpha-tested two-sided materials: one path flips the
  normal on back faces and the other does not. It accounts for most of the lit difference outside triplanar (1.07%
  against 0.15%). Which path is right is not checked (open, D7).

**P1.** `EvaluateMaterialGroupsPass` 1.041-1.073 ms off, 1.177-1.223 ms on (three launches each): +0.10-0.18 ms, 10-17%.
The same as 4d and 4f, somewhat wider. Frame time was not measured here.

**Decisions.**
- Readback requests are taken at preparation, not recording. It is generic: every readback capture site.
- `at_frame` reads the frame prepared after the count reaches N, in SARP as in the demo.

**Traps.**
- The first capture of a launch adds copy sites and rebuilds the frame graph. Take one unaimed capture first.
- `profile.run` in SARP turns deterministic mode on and freezes CLod streaming for good. Take captures before a profile.
- The first `enableStochasticLighting=false` after a deploy compiles deferred variants that the preprocess does not warm,
  and the render thread waits for them (11.8 s and 13.7 s of pass updates). Later launches hit the store.
- One launch of ten never became ready: `pending_static_placements` stayed at 211 for 34 s (the open radius-20 static
  publication stall). Its profile and exact captures were lost. Readiness polling with a deadline catches it.
- The displacing program set varies by launch: one launch had a second displacing program
  (`p_764979d77ef5ed73`, dispatch `772a64ef5eb77cd2` over 2 programs, built in the background in 72 ms from the store).
- The 4d triplanar mask (`s4d/sampling_keys.json`) covers only the tables picked then; build masks from fresh picks.

**Open.**
- D7: opposite back-face normals on two-sided foliage between programs and the fixed path (above).
- Two non-triplanar rock tables differ in base colour by 6.4% (above).
- The two noise groups between launches (0.10% and 0.36% normal) are not tied to content yet.
- Frame time and the terrain pose were not measured (not cheap: both need their own launches).

**Files.** BasicRenderer: `src/Runtime/IO/ReadbackCaptureService.cpp`, `docs/determinism.md`, this document. SARP:
`apps/RendererHost/FrameCapture.h/.cpp`, `apps/RendererHost/Main.cpp`, `docs/live_pso_profiling.md`,
`docs/renderer_control.md`. Scratch tools: `op4v/sarp_val.py` (`capture:<label>@<N>`, `captures:`, `det:`, `store`,
`pickuv:`), `s5a/cmp.py`, `s5a/rest.py`.

### Stage 5b: Upfront compiles (done 2026-12-10)

A warm SaveLab launch now compiles nothing, also when stochastic lighting is toggled off and on, and the toggle no longer
blocks the render thread. Programs on against off differ only on triplanar materials. One preprocess warms everything.

**D7: back faces of two-sided materials.** The fixed path was right. With `VISUTIL_DOUBLE_SIDED_GBUFFER_RESOLVE` it
negates the normal (and the object normal, the coat normal and the material normal) when a two-sided triangle is seen
from behind, so the shading normal faces the viewer. That is what a thin sheet such as a leaf needs. The program resolve
never did. Fix: `MaterialsHostResolveProgramPixel` (`shaders/host/materials/materials_program_pixel.hlsli`) negates
`geo.normalWS` and `geo.normalOS` for a back-facing pixel when the program is two-sided
(`MATERIAL_PROGRAM::kTwoSided`). The tangent frame is built from that normal, so tangent and bitangent follow. Voxels
are left alone: they have no faces. Result at frame 700: pixels with opposite normals outside triplanar went from
21,012 (1.6%) to 397 (0.031%), and the normal difference from 3.2% to 0.45% (noise 0.36%).

**The 5a rock tables were triplanar.** `Material_22b33b9787de` and `Material_6c981e1ac10c` were the pick report's
"draw mesh material" line, which names palette slot 0. The picked pixels used palette slots 3 and 6, which are
`Material_81c633e80b74#tes-texture-override`, a triplanar material. So their 6.4% is 4d's triplanar hash, not a defect.
The pick report now also prints `resolved material:`, the material of the slot the pixel used (`CLodPixelPick.cpp`).
With a triplanar mask built from this stage's picks (13 tables, plus two `RockPileL04` tables the pick budget missed;
82,971 pixels, 6.2%), base colour outside triplanar agrees to 0.009% (noise 0.007%).

**D1: voxel variants at bind.** CLod reports the material rows of static meshes that have voxel pages
(`MeshManager.cpp`, `NoteVoxelMaterialRows`, called from `AddStaticMeshTemplatesBulk`): every palette row of a mesh
with root voxel pages, otherwise the rows whose portal part has voxel pages. The program table
(`NoteBrMaterialVoxelGeometryRows`) builds the voxel variant of a program when such a row binds to it, or when a noted
row is already bound. `GeometryVariantDemand`, its readback and its classification write are gone. A pixel whose
geometry variant is not built takes the material's fixed bin (`MaterialsHostProgramGeometryVariantBin`). The
preprocess compiles the voxel variant of every two-sided program, since it does not see meshes (CLod forks voxels for
double-sided parts only). In the launch, the voxel variant went live at bind, before the first frame was captured.

**D6 and the missed driftwood programs: one cause.** A description with a normal texture compiles to two programs,
depending on the decode. A two-channel texture (BC5, R8G8) gives reconstructed Z; a DXT5 source keeps RGB
(`Material.cpp`). Which one a launch sees depends on which texture it has loaded first. The preprocess saw the
reconstructed one and added only that twin. The driftwood program of 4f (`p_89634e76126d2733` against the preprocess's
`p_57d15186fd52eadc`) and the second displacing program of 5a (`p_764979d77ef5ed73` against `p_05f33a04e379982b`)
differ only by that. Now the preprocess tries both decodes for every description with a normal
(`ShaderArtifactCompilation.cpp`). The displacement set then holds both displacing programs, so one preprocess
writes the dispatch the runtime uses.

**Stochastic toggle.** Cause: `DeferredShadingPass::MakeFrame` asked `PSOManager::GetDeferredPSO` for the pipeline of
the new settings, and that compiled on the render thread (8.3 and 9.4 s per variant in 5a). Owner ruling: no piecemeal
asynchronous replacement; variant-selecting settings go through the graph build. Now:
- The pass declares its variants in `Declare` (`PSOManager::DeferredPipelineDesc`): its shadowing mode and the global
  PSO flags of the build's settings. The build thread waits for them while the old graph renders. `MakeFrame` uses the
  declared variants and the built mode; it never compiles, requests or switches.
- Every setting that feeds the variant rebuilds the graph: stochastic lighting, shadows and clustered lighting through
  recipe replacement, reflections (screen-space and ray-traced) through `RequestGraphRebuild`, and image-based lighting,
  which did not rebuild before (`RendererSettings.cpp`).
- `GetDeferredPSO`, `CreateDeferredPSO` and their cache are gone; nothing else used them.
- The preprocess compiles every switchable variant from a fixed list, not only from the compile manifest
  (`PrecompileRecordedShaderArtifacts`): deferred shading for 8 flag sets x 3 shadowing modes x dispatch variants 0-6
  (168), and CLod's deep visibility resolve for the 8 flag sets. Not listed: CLod AVBOIT shading per host flags (the
  manifest only), and the VSM receiver telemetry variant (an environment switch, set at start).

Still synchronous anywhere in the renderer: `PSOManager::MakeRayTracingPipeline`, and `PipelineState::Bound()` at record
time for a library pipeline that was not declared (A1, §7).

Toggle check after the ruling (redeploy, one preprocess: 571 recorded bundles plus 176 switchable variants, 0 failed;
programs as before). One SaveLab launch, stochastic lighting off and back on:
- Store: 0 compiled (3 absorbed at start, none at the toggles; hits 220 to 224).
- Off: graph build 3 ("pipeline recipe replaced") built in 21.5 ms on the build thread, 0.0 ms waiting for its 20
  pipelines; 0.6 ms of render thread; 3 frames rendered meanwhile. On: build 4 in 20.0 ms, 0.0 ms waiting for 31
  pipelines, 0.3 ms of render thread.
- Slowest pass update in the launch 8.3 ms (`ProceduralWind::ResetTransient`), none at the toggles. Frames: 388 rendered
  in the 4 s after the toggle off, 354 in the 4 s after it on.

**P3: compile time.** DXC on the host kernel (a dumped `materialEvaluate.hlsl`, 13,606 lines preprocessed, run alone):

| Options | Time (s) |
|---|---|
| As shipped in RelWithDebInfo (`-Zi -Zss -Qembed_debug -Qsource_in_debug_module`) | 3.57-3.73 |
| Debug info without source (`-Qsource_in_debug_module` dropped) | 3.58-3.64 |
| No debug info | 2.37-2.40 |
| No debug info, no validation (`-Vd`) | 2.36-2.42 |
| No debug info, `-O1` | 2.20 (changes code; not taken) |

Embedded debug info is a third of each compile. Program bins now compile without it: the host adds
`BR_SHADER_OMIT_DEBUG_INFO` to their defines (`BrMaterialPrograms.cpp`, `HostProgramBinDefines`), and `PSOManager`
drops the debug arguments for any pipeline with that define. The define is in the store key.
`BR_PROGRAM_SHADER_DEBUG_INFO=1` keeps debug info. Every other shader keeps it. Not done: shared precompiled host parts
(HLSL has no precompiled headers; it would need DXIL libraries and linking for every program) and a smaller host
include set (the kernel is what the program needs; programs are 165-955 lines). The preprocess compiled 51 program
shaders in parallel, alongside the replay; the slowest took 9.5 s wall. That is not a lone compile and does not compare
with 4f's 6.3 s.

**Runs.** `build.cmd 16`, one preprocess (exit 0): 56,581 descriptions tried, 37 programs, 2 Reyes variants, 12 voxel
variants, 0 gaps, 0 failed; displacement dispatch `d_772a64ef5eb77cd2` over 2 programs, 1 displacing pass bundle
compiled with it; 520 recorded bundles replayed in 322 s (the shader edits changed most of them). Then three SaveLab
launches, census pose, radius 20, stochastic, 1711x1048. Each took exact captures at frames 700 and 716, then stochastic
lighting off, a capture, and on again.

| | On, launch 1 | Off | On, launch 2 |
|---|---|---|---|
| Ready (s) | 9.8 | 7.5 | 8.1 |
| Shader compile tasks (readiness) | 0 | 0 | 0 |
| Store compiles | 0 (21 absorbed) | 0 | 0 (3 absorbed) |
| Store compiles at the toggle | 0 (8 hits) | 0 | - |
| Slowest graph pass updates | 3.76 ms | 11.89 ms | - |

"Absorbed" is a miss whose preprocessed text matches an artifact the preprocess made: the preprocessor's programs live
under its own `generated` folder, so its keys differ. It costs a preprocess pass on a worker, not a compile.

**Images**, programs on against off, frame 700 (716 the same to 0.03 points):

| | Base | Normal | Lit HDR | Upscaled |
|---|---|---|---|---|
| Whole frame | 0.744% | 0.912% (5a 3.50-3.78%) | 1.21% (5a 1.77-2.04%) | 0.59-0.62% (5a 0.90-1.30%) |
| Triplanar (fresh mask, 6.2%) | 9.3% | 8.9% | 11.6% | 10.1% |
| Outside triplanar | 0.009% | 0.446% | 0.398% | 0.407% |
| Twice the 5a noise floor | 0.02% | 0.7% | 0.7% | 0.5% |

Outside triplanar every target is under twice the noise floor. Without the terrain table: base 0.002%, normal 0.17%,
lit 0.14%.

**Decisions.**
- Two-sided programs flip back-face normals as the fixed path does.
- A setting that selects a pipeline variant rebuilds the graph; the pass declares the variants and its frames only use
  them (owner ruling, no piecemeal asynchronous replacement). General replacement is A1 (§7).
- Program bins compile without embedded debug info by default.

**Traps.**
- The pick report's "draw mesh material" is palette slot 0, not what the pixel used. Read `resolved material:`.
- Table numbers change between launches. Pair tables by picks within one launch.
- `picks:` gets through about 130 of 730 tables in a launch. Triplanar masks from it miss small tables.

**Left.**
- Voxel rows are noted from static mesh templates only. Other meshes with voxels draw them on the fixed path.
- A Reyes variant is made only for displacing programs. A Reyes patch pixel of another program takes the fixed bin.
- CLod AVBOIT shading per host flags is warmed through the compile manifest only.
- The runtime still finds a few absorbed shaders on its first launch after a preprocess (above).

**Files.** BasicRenderer: `shaders/host/materials/materials_program_pixel.hlsli`, `materials_classify.hlsli`;
`src/Diagnostics/Renderer/CLodPixelPick.cpp`; `src/Integrations/CLod/MeshManager.cpp`;
`src/Integrations/Materials/Evaluation/BrMaterialEvaluation.cpp`;
`src/Integrations/Materials/Programs/BrMaterialPrograms.h/.cpp`;
`src/Lighting/Shading/RenderPasses/DeferredShadingPass.h`; `src/Runtime/Settings/RendererSettings.cpp`;
`src/Pipeline/PipelineState/PSOManager.h/.cpp`;
`src/Pipeline/ShaderCompilation/ShaderArtifactCompilation.cpp`; `include/BasicRenderer/Assets/ShaderArtifactCompilation.h`;
`docs/renderer-architecture.md`; this document. ClusterLOD: `include/CLod/CLodMeshAsset.h` (`VoxelPageCount`). SARP:
`docs/preprocessing.md`. Scratch: `s5b_d7.py` (triplanar mask from picks, opposite normals), `p3/time_dxc.py`.

### Stage 5c: the proxy program (done 2026-12-10)

**What changed.**
- `BrMaterialProxyProgram()` (BrMaterialPrograms.cpp) compiles `br_openpbr_surface` once with sentinel values. Its
  constants are base colour, metalness, roughness, diffuse roughness, dielectric F0, metal F0 scale and emission. The
  sentinels map each constant slot to its field. Every value is instance data, so one program serves every material.
- `MakeBrMaterialProxyInstance` fills those values from a material's library arguments. A textured input counts as a
  mid texel (0.5). An emission texture turns emission off. The proxy is opaque and two-sided.
- `MaterialManager::CompileContentProgram` makes the proxy instance with the program. `BindRow` takes it. A row with
  no live binding gets a proxy instance row. When the proxy is built and published, the row goes live on it. When its
  own program goes live, the proxy instance is freed.
- The proxy wants its Reyes patch and voxel variants. Its table entry is made by the first content bind, so a process
  with programs off has no proxy steps.
- The preprocess writes the proxy's file and compiles its three variants (`proxyVariants` in
  `ShaderArtifactCompilation`).
- Test switch: `BR_TEST_PROGRAM_LIVE_DELAY_COMMITS=N` holds each binding N commits after its pipeline is ready.
- Stats: `proxyRows`; the content log says "N rows live (M on the proxy)".

**Gate (SaveLab, census pose, after one deploy and one preprocess).** The preprocess line: "37 programs compiled (2
Reyes variants, 12 voxel variants, 3 proxy variants)". Launch with `BR_TEST_PROGRAM_LIVE_DELAY_COMMITS=600`:
- The proxy and its variants were live 0.6 s after the first binds. 3,815 rows went live on the proxy (3,323 still on
  it at the first log). The programs replaced it once the delay ran out; at the end 0 rows were on the proxy.
- The shader store: 0 compiled, 0 absorbed. No frame waited: `shader_compile_tasks` stayed 0.
- Captures: the first shows objects in flat constant colours (trees, rocks), the terrain unchanged (fixed path). The
  second shows the textured programs. Base colour differs by 146% between them, so proxies are visible.

**Open.** The proxy is much brighter than SaveLab's content. A textured base colour counts as 0.5 grey, and Skyrim's
textures are dark (mean base 0.028 against 0.067 on the proxy). A texture's mean (from its smallest mip) would be closer.
A proxy instance is not repacked when its material's values change while it waits.
Fixed in stage 4g: a textured base colour counts as 0.2 grey (a dark default). A texture's mean needs a readback of
the smallest mip and was not worth it for a few frames. The proxy-phase frame's mean base colour fell from 0.160 to
0.070 (live programs: 0.028).

### Stage 5d: coalescing; fused branches; P1 (done 2026-12-10)

**Coalescing (BrMaterialPrograms.cpp, `Coalesce`).**
- Every 8 commits the table reads the per-bin pixel counts back (`Materials::Evaluation::PixelCounts`, the
  MaterialManager's buffer, `SetPixelCountBuffer`).
- A live content program of a family, with 1 to 8,191 pixels at two readbacks in a row, coalesces into its smallest live
  superset in the family. Smallest: fewest extra optional inputs, then the lowest hash. The parent's geometry variants
  must be live where the child's are. Neither may displace. Larger members are tried first, a parent does not
  coalesce, and a coalesced program is no parent.
- At bind, each content row keeps its family block, family bindings, and their textures resolved by family role. A
  moved row gets an instance of the parent: the family block cut to the parent's block size (the layouts nest), and the
  parent's roles mapped through `familyRole`. Absent textures resolve to no descriptor, which samples white, the
  family's neutral texel.
- The child keeps its instances and its bin, which runs empty. The coalescing stays until the row rebinds: a coalesced
  bin's pixels are not counted apart.
- A row waiting for its program renders through a live family parent before the constant proxy.
- Switches: `BR_MATERIAL_COALESCE_PIXELS` (default 8192; 0 turns it off), `BR_TEST_COALESCE_ALL=1` (every member
  with a parent, whatever its pixels).
- Logs: "N bins with pixels (M program bins, K under 64 pixels); C programs coalesced, R rows moved to a parent", with
  each live program's family, mask and pixels.

**Image check (Bistro, demo, scratch scenario `Coal5d.cs`).** Held view, `renderer.deterministic` on, capture at frame
1800. Bistro has one family with two members: mask 007 (3.9 M pixels) and the string lights, mask 006 (10,902-11,065
pixels). Depth is equal at every pixel between launches.

| Pair | Base colour pixels differing | Normal-roughness | Specular-AO, emissive, slab header |
|---|---|---|---|
| uncoalesced against uncoalesced (noise) | 17 | 1,226 (0.030%) | 0 |
| uncoalesced against all coalesced | 4 | 387 (0.009%) | 0 |
| uncoalesced against threshold 20,000 | 22 | 1,864 (0.046%) | 0 |

The coalesced images are equal within launch noise. The OpenPBR family's absent inputs are all textures with a white
neutral texel, which the parent multiplies in, so they are exact identities.

**Bin count.**
- Bistro: 6 bins with pixels. The threshold-20,000 launch coalesced the string lights after two readbacks: 5 bins.
  At 8,192 nothing coalesces in this view (the string lights have 10,902 pixels).
- SaveLab: 15 programs in 12 families. The one family with 3 members (masks 000, 001, 009) has 0 pixels at the census
  pose. The small programs (2, 19 and 28 pixels) have no family mate. So coalescing removes no bin: 9 bins with pixels
  before and after. Families split on structure (channels, colour spaces, normal decode), as stage 1 found.

**P1 explained.** Statistical profiler, census pose, `EvaluateMaterialGroupsPass`, one launch each:

| Launch | Steps | Bins with pixels | ms |
|---|---|---|---|
| Programs off | 16 (13 after the proxy fix) | | 1.004 |
| Programs on | 34 | 9 | 1.175, 1.172 |
| Programs on, empty steps left out (`BR_TEST_SKIP_EMPTY_BINS=1`, test only) | 9 | 9 | 1.129 |

- Each step binds a pipeline and issues an indirect dispatch, empty or not. 25 empty steps cost 0.046 ms (about 1.8
  µs each). With programs on, the fixed variants' bins stay registered and empty, and each program has empty steps
  for its unused variants and the proxy.
- The other 0.125 ms (12%) is the programs' own evaluation of the same pixels.
- Not removed. Skipping empty bins from the last readback is unsafe (a bin that gains pixels is not evaluated until
  the next readback), so the switch is a test switch. Removing the empty steps needs a GPU-side step list or fewer
  registered bins; the per-pixel cost is OP6 work.

**Fused branches (P2; SlabCore `MaterialHlsl.cpp`, generator 10).** Sibling lazy conditionals in one block with the
same condition, neither reading the other, become one branch. Materials_Codegen.md §3.

| Program | Lines | Branches | DXIL bytes |
|---|---|---|---|
| Triplanar, two textures, before | 907 | 24 | 32,504 |
| after | 835 | 12 | 32,008 |
| Triplanar, seven slots, before | 2,806 | 108 | 85,244 |
| after | 2,374 | 36 | 82,704 |

The SaveLab triplanar program is 883 lines (955 at stage 4f). Left: a lazy side that reaches another lazy conditional
emits that conditional's nodes before the outer branch, so their work is not skipped.

**Tests.** `TestFusedBranches` (MaterialCompilerTests); TestTriplanar requires exactly 12 branches. Material, Slab,
Mtlx, OpenRenderGraph, StateGraph and SARPSourceAudit tests pass (116).

**Traps.**
- `small` and `near` are Windows macros (`rpcndr.h`, `minwindef.h`); do not name variables so.
- A demo capture without `renderer.deterministic` differs in depth at every pixel (jitter), even at one `at_frame`.

**Files.** BasicRenderer: `src/Integrations/Materials/Programs/BrMaterialPrograms.h/.cpp`,
`src/Integrations/Materials/Store/MaterialManager.h/.cpp`, `src/Integrations/Materials/Evaluation/BrMaterialEvaluation.cpp`,
`src/Pipeline/ShaderCompilation/ShaderArtifactCompilation.cpp`, `include/BasicRenderer/Assets/ShaderArtifactCompilation.h`,
`Plugins/Materials/SlabCore` (`MaterialHlsl.h/.cpp`, `MaterialCompilerTests.cpp`, `MaterialLibraryTests.cpp`),
`docs/material/Materials_Codegen.md`, `Materials_Program_Bins.md`, this document. SARP: `docs/preprocessing.md`.
Scratch: `s5d/Coal5d.cs`, `s5d/run.sh`, `s5d/cmp.py`.

### Stage 4g: glint coordinate (done 2026-12-10)

Programs lay the glint lattice where the fixed path does. The `glint_footprint` gap is gone (bit 5 is free).

**Language.** `ND_br_slab` gains `glint_texcoord` (vector2, MaterialX texture space). Unconnected, the host uses UV set 0.
- Its role is `KindInputRole::GlintTexcoord`. The schema has 15 inputs.
- The derivative plan marks a connected `glint_texcoord` as a gradient consumer (`GradientConsumerKind::Glint`). A
  literal is not a consumer.
- Codegen (generator 11): the closure's `glintUv`, `glintGrad` (dx in xy, dy in zw) and the flag
  `MATERIALS_CLOSURE_GLINT_COORD` (materialClosure.hlsli). Parameter-mode blends lerp both and OR the flag.
- `MATERIALS_HOST_GLINT_WORDS(input, c)` now takes the closure. The program host flips v and the gradients' v back to D3D
  space. Without the flag it uses UV set 0, as before.

**Library.** `br_openpbr_surface` feeds `glint_texcoord` when glints are on.
- Not triplanar: the base colour's coordinate (its UV set under the UV transform). An absent base colour reads UV set 0.
- Triplanar: the dominant axis of `|Nobject|`, as `ObjectSurfaceProjection`: yz if x is largest, else zx if
  `|y| >= |z|`, else xy, times the density.

**Converter.** The `GlintFootprint` checks are gone. `BR_MATERIAL_PROGRAMS_ALLOW_GAPS` no longer knows `glint_footprint`.

**Test switch.** `BR_TEST_GLINT_ALL=<density>` (Material.h `CreateShared`) turns glints on for every description that has
none. It affects both paths. The preprocess does not see it, so a launch with it compiles the glint programs at run
time (14 in SaveLab). That is a test exception to "no on-demand compiles".

**Capture.** SARP's frame capture writes the record pool as `record-pool` (uint buffer). Glint words and other record
words can now be compared per pixel. The `records` target is SARP's own surface records, not the pool.

**Demo gate (scratch `Glint4g.cs`).** Floor and two gold spheres with glints, density 2e7, deterministic, capture at
frame 1500. Left: base colour on UV set 1 under `KHR_texture_transform` (offset, rotation, scale), TEXCOORD_1 not equal
to TEXCOORD_0. Right: UV set 0. Lit HDR relative mean difference per sphere:

| Pair | Left | Right |
|---|---|---|
| Programs against the fixed path | 0.290% | 0.287% |
| Fixed path against itself (noise) | 0.443% | 0.484% |
| Control: the stage 5 exe with `ALLOW_GAPS=glint_footprint` (UV set 0 lattice) | 1.016% | 0.475% |

The gate sees the wrong lattice (left, 1.0% against 0.3%), and 4g is within noise.

**SaveLab gate (census pose, stochastic, `BR_TEST_GLINT_ALL=2e7`, capture at frame 1300).**
- Programs went live for all 3,813 rows; terrain stays on the fixed path.
- Glint words from the record pool, single-closure glint pixels: lattice cell and fraction, level, and footprint sigma
  are equal on 100% of 25,915 triplanar pixels and 709,681 other pixels. The words vary (21,176 distinct lattice words
  on the triplanar mask), so this is not a constant.
- Lit HDR on the triplanar mask differs by 10.3%. Without glints it differs by 10.5% (stage 5a). That is the cellnoise
  tap choice of stage 4d, which changes normals; glints are sensitive to the normal.

**Tests.** MaterialDescriptionGraphTests: triplanar glints and a transformed UV set 1 are covered, compile, and emit
non-zero glint gradients. 49 Material, Slab and Mtlx tests pass.

**Proxy brightness (stage 5c open item).** Fixed: see stage 5c.

### Stage 6: forward / AVBOIT (done 2026-12-10)

Blended programs shade in AVBOIT with their own kernel. The fixed forward path stays for what programs do not cover.

**Bucket per program.** A program is forward-eligible if it is blended, has no displacement, and its index + 1 fits in
10 bits.
- Its raster bucket carries the program slot (index + 1) in `MaterialRasterFlags` bits 22-31 (`WithForwardProgram`).
  It is double-sided if the program is two-sided.
- The program table acquires the bucket at the program's first commit and releases it when the program retires.
- The bucket goes live once it is in the published bucket list and its occupancy, capture and shading pipelines are
  ready. Shading compiles per host flag set.
- Live rows get `ForwardBuckets[row] = bucket + 1`. Rows on the proxy stay on the fixed path.
- `ClodHostRasterBucket` takes the forward bucket unless the cluster is a Reyes patch or the base bucket is skinned.

**CLod.** The trait `CLodRasterBucketTraitSurfaceFetch` (bit 4) marks a program bucket.
- AVBOIT kinds compile with `CLOD_AVBOIT_SURFACE_FETCH`. The pixel shaders read the raster pass's compacted cluster
  list (`clodRasterSurfaceFetch.hlsli`). The mesh shader passes the sorted cluster index.
- Every other kind requests its pipeline with the program bits cleared (`rasterBucketGeometryFlags`). Visibility,
  shadow and software pipelines are shared with the base bucket.
- The library sees only flags and defines. It never names programs.

**Shading.** `clodHostProgramSurface.hlsli` runs the fitted kernel (preset 0) and `MaterialsTreeFromForm`.
- `MaterialsForm.occupied` is new. It carries the generated `surface.occupied` (U).
- AVBOIT transmittance is Q = clamp((1 - C) + U, 1e-3, 1). Opacity is 1 - exp(mean ln Q). The tint is Q.
- Lighting is `FormSurfaceFromTree` (general class) through `lightFragmentSurface`. Closure weights already carry C, so
  the shade returns lighting / opacity.
- A simple-class fast path saved 1.6% and matched worse. It was dropped.

**Preprocess.** Blended programs register precompile slots. The preprocess compiles occupancy, capture and shading for
the IBL, clustered and SSR flag sets.

**Demo gate (scratch `S6.cs`).** Deferred, sun only, black environment, no shadows, capture at the deterministic frame
plus 120. Lit HDR relative mean difference:

| Pair | Mean | Pixels over 5% |
|---|---|---|
| Program forward (alpha 1) against the same surface opaque in deferred | 0.57% | 1.82% (0.80% interior) |
| Fixed forward against opaque deferred (reference) | 0.50% | 1.62% (0.60% interior) |
| Program against fixed forward, alpha 1 sphere | 0.115% | |
| Program against fixed forward, alpha 0.5 sphere | 0.069% | |
| AVBOIT sheets scene (furnace, overlapping sheets), program against fixed | 0.101% | 0.82% |

Edges are the forward and deferred difference, the same for both paths.

**Timing (statistical profiler, sheets scene, ms).**

| Pass | Program | Fixed |
|---|---|---|
| Occupancy | 0.028 | 0.0225 |
| Capture | 0.023 | 0.0185 |
| Shade | 0.627 | 0.2615 |

The shade cost is the fetch and kernel, not the lighting.

**Open items.**
- Skinned blended geometry, Reyes patches and voxels use the fixed forward path.
- The kernel runs in all three passes. A coverage-only kernel for occupancy and capture would cut that.
- Forward shade costs about 2.4 times the fixed path.
- An overlay's composed form may lose `occupied`. Not tested.
- Non-AVBOIT pipelines for a new bucket compile when it appears. The pass skips the bucket until they are built.
- SARP was built and deployed, but not run with blended programs.

### Audit fixes before stage 7 (2026-12-10)

Two audits had been red since earlier OP5 stages.
- `RendererBoundaryAudit`: the demo included the private `BrMaterialPrograms.h` for the `material.programs` statistics.
  The statistics are now public: `br::diagnostics::MaterialProgramStats` and `LastMaterialProgramStats()` in
  `include/BasicRenderer/Diagnostics/MaterialProgramStats.h`.
- `RendererBuildInputAudit`: `Assets/MaterialProgramBinding.h` had no smoke unit. It has one now, and so does the new
  header. The smoke unit needs SlabCore, so the renderer links it publicly.

### Stage 7: ray-traced reflections (done 2026-12-10)

Reflection hits go through the materials module's classification and evaluation, like primary pixels. Program hits are
lit from the hit surface by `FormSurface` lighting. The fixed hit shade stays for everything else.

**Passes.** The reflection pass is split.
1. Trace (`Ray Traced Reflections Pass`) writes one 80-byte hit record per pixel
   (`rayTracedReflectionHitRecord.hlsli`): packed cluster, draw record, transform, primitive, face, barycentrics, t,
   cone width, origin, direction and the resolved material row. Without a TLAS it writes "no hit" records.
2. Seven module passes (`ReflectionHit*Pass`) classify and evaluate the hits.
3. Shade (`Ray Traced Reflections Shade Pass`) runs the fixed shade, the terrain shade, then the program shade.

**Classification.** The module takes four new `Options` fields: `resourceName`, `classifyDefines`, `label` and
`appendRecords`.
- `resourceName` maps a module resource name to the host's. The hit chain uses its own pixel counts, offsets, cursors,
  commands, pixel list and surface targets, all named `br.reflection-hits/<name>`.
- `MATERIALS_HOST_RAY_HITS` makes the host's classification read hit records. A hit gets its row's entry in
  `Materials::Programs::RayHitBins`, or the fixed path when it is ~0.
- `appendRecords`: Reset keeps the record cursor, so the hit records follow the primary records in the same pool. The
  record pool, cursor and bin record words are shared.

**Ray hit variant.** Every program, the proxy too, compiles a `PSO_CLOD_RAY_HIT` variant at its first commit. It
uses the program's bin. A row's `RayHitBins` entry is set once that variant is ready. The fetch
(`materials_program_pixel.hlsli`) reads the hit record and resolves the surface with `ClodFetchPathHitSurface`.
Gradients come from the ray cone. Two-sided programs flip the normal on back faces. The view direction is the reversed
ray. The preprocess compiles the variant for every program.

**Lighting.** `rayTracedReflectionProgramShade.hlsl` reads the hit surface (`GetFragmentInfoCanonicalSurface`),
forms the surface (`FormSurfaceLoad`, up to 4 closures) and lights it with `lightFragmentSurface`. The sun's shadow is
a shadow ray, as in the fixed shade. The fixed shade skips hits that have a program bin.

**Demo gate (scratch `S7.cs`).** A mirror sphere (`metal_r05`) on the floor, with the red dielectric, clay and coat
spheres in front. Sun only, black environment, no shadow maps. Captures at the deterministic frame plus 60, with
reflections on and off. The reflection term is on minus off. Pixels brighter than 2 are left out (the sun highlight
moves between captures).

| Region | Program against fixed, mean | Median per pixel | 90th percentile |
|---|---|---|---|
| Mirror sphere | 2.2% | 0.39% | 2.1% |
| Reflections on the front sphere | 3.7% | 0.76% | 2.8% |
| Whole frame | 3.2% | 1.2% | 3.6% |

All 5 rows ran on programs (`ray_hit_live_rows` 5, `ray_hit_programs` 3). The mean region values agree to 0.3%.

**Timing (statistical profiler, ms, after a preprocess).**

| Pass | Program | Fixed (`BR_MATERIAL_PROGRAMS=0`) |
|---|---|---|
| Trace | 2.277 | 2.275 |
| Histogram | 0.432 | 0.771 |
| Pixel list | 0.427 | 0.766 |
| Other classification passes | 0.021 | 0.022 |
| Evaluate | 0.251 | 0.001 |
| Shade | 3.079 | 3.375 |
| Composite | 0.752 | 0.784 |

The classification passes run on the compute queue beside graphics work, so their times include overlap. The old
single reflection pass was not measured: the stage 6 build cannot run against the new shader tree.

**Open items.**
- The hit surface is a second full set of surface planes at render resolution.
- Skinned, Reyes and voxel hits use the fixed shade. So do terrain and rows without a ready ray hit variant.
- The chain runs even with no program rows. Skipping it then would save the histogram and pixel list passes.
- The histogram and pixel list read two words of each 80-byte record. A separate row plane would cut their reads.

### Stage 8: path tracer sampling (done 2026-12-10)

The path tracer evaluates and samples the normal form. It no longer builds the old slab surface.

**Form.** The hit's `MaterialInputs` become a transitional tree through `MaterialSurfaceTree`
(`materialSurfaceTree.hlsli`). The writer uses the same function; it moved out of `materialSurfaceWrite.hlsli`
unchanged. The tree has the base, coat, fuzz and glint. Glints are now in the path tracer. Two-sided back faces flip
the normal; then the normals face the view. `MaterialsLightingPrepare` turns the tree into a lighting surface, with up
to 3 closures (`MATERIALS_FORM_MAX_CLOSURES`). Emission and the denoiser guides come from the tree.

**Sampling (C7, `surfaceSampling.hlsli`).** Each closure has a specular and a diffuse lobe. A lobe's weight is the
luminance of its directional albedo at the view times the closure's chain transmission. The specular transmission is
taken at the mirror direction, the diffuse at the normal. Weights below 2% of the largest are raised to 2%, then
normalized. The sampler picks a lobe, samples it in its closure's frame, and the caller weights by the pdf of the whole
mixture. Evaluation is `MaterialsLightingEvaluate`, the same as raster lighting.

**WARP traps.** These shapes failed on WARP, so the code avoids them:
- A second `MaterialsLightingPrepare` in one shader removes the device.
- Inlining the pdf twice (inside the sampler and after it) returns zeros. The caller takes the pdf once.
- The test has one call site each for evaluation and the pdf.

**Test (`MaterialsSurfaceGpuTests.sampling`, WARP).** 64 surfaces (fixtures, random, coat over mix) at 3 views, 512
samples against 2048 quadrature directions.

| Check | Result | Limit |
|---|---|---|
| Sampled against quadrature, worst of the bound (5 sigma + 1% + 1e-3) | 0.402 | 1 |
| White furnace, largest albedo less 4 sigma | 0.905 | 1.02 |
| Pdf integral | 0.9994 to 1.0032 | 1.02 |
| Directions with f cos > 0 and pdf 0 | 0 | 0 |
| Reciprocity beyond the CPU model | 0.0006 | 0.03 |

The model itself is not reciprocal: 0.36 relative with fuzz, 0.046 without. The GPU matches it.

**Demo gate (scratch `S8.cs` and `MaterialBaselines`).** Floor, red dielectric, two coat spheres, glint coat sphere.
- New PT against old PT, mean ratio: gltfcoat 1.00002, gltfext 1.00001, glint 1.00004, fixtures 0.999998. The largest
  64-pixel tile differs 1.9% to 3.9%; that is noise from different lobe choices.
- Furnace: PT ratios unchanged from the old PT (dielectrics 0.957 to 0.989, metals 0.948 to 0.975; known bias
  BF-11). Deferred 0.997 to 1.003.
- PT against raster (T3): unchanged, for example gltfcoat 1.0198 before and after.
- PT accumulation, second run against first in one launch: about 1e-6.

**Timing (statistical profiler, ms, same executable, shaders swapped).**

| Pass | Form | Old slab surface |
|---|---|---|
| PathTracePass | 10.736 | 11.130 |

**Cache pack.** The preprocess failed with "cannot size world.sarppack.tmp" because drive C: was full. The pack is
about 22 to 24 GB, and the temporary file is sized in full before writing. With space free, the pack built (21718 MiB)
and a rerun updated it in place (23883 MiB). On failure the temporary file is deleted while still open, which leaves a
0-byte file behind.

**Open items.**
- The forward and ray-traced fixed paths still build the old slab surface.
- The tree is transitional; it goes at stage 14.
- `OpenRenderGraphPersistentVulkanHostTests` hung in a full `ctest -j16` run on 2026-12-10. Each process sat idle at
  about 2 s of CPU for 25 minutes. Not investigated; stage 8 does not touch that code. Run ctest with `-E Vulkan` and
  `--timeout 120` until it is fixed.
- Under `-j16`, `BasicRHIPresentationLayerSmoke` and `BasicRHIWin32SharedHeapAliasSmoke` time out at 120 s. Alone they
  pass in 2 s and 4 s.

### Stage 9: path tracer programs (done 2026-12-10)

Each program gets a radiance hit group of its own in the path tracer. Ray generation picks it per hit.

**Closest hit.** A program's closest hit is `pathTrace.lib.hlsl` compiled with `PATH_TRACE_PROGRAM`, the program's bin
defines and `PATH_TRACE_PROGRAM_EXPORT=PathTraceHit_<ns>`. Its hit group is `PathTraceProgram_<ns>`. It evaluates the
fitted kernel at the hit (`pathTracingProgram.hlsli`), turns the form into a tree (`MaterialsTreeFromForm`), and shades
with the same `PathTraceShadeForm` as the fixed closest hit. Two-sided programs flip the normal on back faces.

**Selection.** After `HitObject::TraceRay`, ray generation finds the hit's material row as the fixed closest hit does.
The row's program (`Materials::Programs::Bindings`, then `Rows`) gives a record in the group table
(`PathTrace::ProgramGroups`, root constant 21). `SetShaderTableIndex` takes it when it is not 0. A row whose program has
no hit group yet takes the proxy's, when the row has a proxy instance. Then `MaybeReorderThread` sorts by the new group,
and `Invoke` runs it. Without program groups, root constant 21 is "no descriptor" and the selection is skipped.

**Proxy rows.** Rows keep their proxy instance after their own program goes live. A new table,
`Materials::Programs::ProxyRows`, holds each row's proxy instance + 1. The proxy's closest hit reads it.

**Descriptor slots.** All libraries of one state object must read the same root-constant slots. A program's library is
compiled with the main library's slot list (`ShaderLibraryInfo::fixedSlots`) and its closest hit as the pruner's root. The
main library has a callable that is never exported (`PathTraceProgramSlots`); it puts the names the program hits read
into the main list. A program library that names anything outside the list fails to compile, with the missing names.

**State object.** `PathTracePrograms` compiles each program's library on a shader worker when the program first appears.
The ready ones join the recipe (`RayTracingPipelineRecipe::libraries`), and the state object is built on a worker
(`TryGetRayTracingPipeline`). The last table stays bound until the new one exists. Nothing compiles synchronously. The
readiness cache lives for the process, so a rebuilt graph finds the hit groups ready.

**Preprocess.** `PrecompileContentMaterialPrograms` compiles each program's and the proxy's closest hit against the
default main library (`PrecompilePathTraceProgramLibraries`). SARP: 38 closest hits (37 programs and the proxy), 77 s
with a cold store. The same function copied the program defines with a move before the forward bucket read them (stage
6), so forward precompiles got empty defines; it copies them now.

**Checks.** Two switches:
- `BR_PT_PROGRAM_TINT=1` adds green emission to primary hits in program groups, magenta in the proxy's.
- `BR_TEST_PT_PROXY_ONLY=1` compiles only the proxy's hit group.

**Demo gate (`MaterialBaselines`, ratio of means, worst 64-pixel tile).**
- `SetShaderTableIndex` on hardware (not WARP): with the tint, 2.69 M of 4.10 M pixels in the glint scene turn green
  (every non-sky pixel). With the proxy only, 2.65 M turn magenta and none green.
- Against the stage 8 PT: glint 1.00000 (0.06%), gltfcoat 1.00000 (0.01%), gltfext 1.00000 (0.12%), fixtures sun only
  1.00000 (1.28%).
- Against the fixed PT in the same build (`BR_MATERIAL_PROGRAMS=0`): kinds identical, layered 1.00000 (0.29%).
- PT against raster is unchanged from stage 8: fixtures sun only 0.9839 (0.9837 before), gltfcoat 1.0204 (1.0205),
  gltfext 1.0255 (1.0254), glint 1.1069 (1.1068).
- usdpreview differs on one sphere: program PT against fixed PT 1.0256. It is the specular-workflow sphere (gold
  specular, roughness 0.2). The fixed PT shades it flat grey (about 0.48); the program PT shows the reflected floor and
  highlights. Elsewhere the scene is within 1% of the fixed PT.

**Timing (statistical profiler, ms, `S8.cs`).**

| Pass | Programs | Fixed (`BR_MATERIAL_PROGRAMS=0`) | Stage 8 |
|---|---|---|---|
| PathTracePass | 6.233 | 10.879 | 10.736 |

**Open items.**
- The lens and the pixel watch add defines to the main library. Program hit groups then compile at runtime, against
  that library: the preprocess does not cover them. Stage 10 warms the lens; the pixel watch stays a debug exception.
- A program appearing mid-run rebuilds the state object, and accumulation restarts.
- The first preprocess run after this build failed with "mesh preprocessing artifact failed: bad function call", before
  the program step. The rerun passed. Not investigated.

### Stage 10: coverage and variant keys from programs (done 2026-12-10)

Alpha tests in the CLod raster and in inline rays read a coverage row per material slot. A bound program writes it; other
rows copy the description.

**The row.** `slab::mg::DeriveCoverageRow` (`SlabCore/MaterialCoverage.h`) finds the class 1 form of a program's
coverage: a factor, at most two texture reads (role and channel), one affine map of one UV set, and the cutoff. It probes
the reference interpreter: the factor with every texel 1, each read's channel with a probe texel, the map from where the
samples land, then a check at other coordinates and texels. Classes 0 and 1 give an exact row. Classes 2 and 3, and class 1
shapes outside the form, keep the projection found at the probe point, with `exact` false and the reason. Per-frame values
take their defaults. `MaterialLibraryTests` compares `EvaluateCoverageRow` against the reference coverage at four
coordinates for every fixture (1e-6).

**On the GPU.** `PerMaterialCoverageCB` (80 bytes, `Builtin::PerMaterialCoverageBuffer`) holds the raster flags, the read
count and channels, factor, cutoff, the UV map in `materialUvTransform` form, the OMM identity, the source (description,
program, projection) and two reads (descriptor, sampler, streaming id). It is the sixth versioned table, in lockstep with
the others (`kMaterialCoverageTableVariant`). `clodHostCoverage.hlsli` loads it.
- `ClodHostRayAlphaTransparent` (shadows, stochastic visibility, RT reflections, path tracer any-hit paths) and the raster
  `ClodHostAlphaTest` read only the row. The test-mip requests and the minimum-resident rule are unchanged; they now take
  the row's reads.
- `ClodHostRasterFlags` returns the row's `CLOD_RASTER_FLAG_*`. For a program row: alpha test from the program's
  `alphaMode == Mask`, two-sided from `program.twoSided`, terrain from the material's flags.
- `ClodHostOmmIdentity` returns the row's identity. A program row whose coverage differs from the description's has 0, so
  rays do not use an OMM baked from the description.
- Nothing in these paths reads `MaterialInfo` for coverage. `ClodHostHasMeaningfulDisplacement` still reads it; that is
  displacement, not coverage.

**Binding.** At a content bind, each read's streaming id is matched against the base row's eight texture slots, then the
binding span entries, else the asset's image (white fallback). A read that resolves nowhere makes the row the
description's, counted as unresolved. Unbind, retire and failed binds return the slot to the description row.

**Variant keys.** The raster flags above come from the program. The raster bucket (hardware PSO choice) stays the
material's. UV sets (the slices' `uvN` streams and texcoord requirement) and vertex colour (`color*` or the colour
requirement) are compared with the material's forward keys. Differences are counted and logged ("variant keys differ"),
not applied. Making the bucket and forward keys follow the program waits for OP6.

Since OP6.5 the raster bucket follows the program too. A row whose program's alpha test and two-sidedness give other raster
flags than its material's technique (`BrMaterialProgramKeyFlags`, the technique's rule: alpha test draws double-sided) draws
in the bucket of the program's key (`MaterialManager::UpdateRowRasterKeys`, `BrMaterialProgramTable::SetRowRasterKeys` and
`CommitKeyBuckets`; W21), with every raster's pipeline built first; the preprocess compiles every key's pipelines. Blended,
displacing and class 3 programs keep buckets of their own. The log line counts the rows ("raster keys differing from the
material's (applied)"); SaveLab has none. UV sets and vertex colour are no bucket keys in BasicRenderer: a raster bucket is
`MaterialRasterFlags` (alpha test, two-sided, displacement, skinned, program slot), and the program's fetches (the
evaluation's, AVBOIT's, the coverage raster sample's) take the UV sets and colour the program reads from the geometry.
The demo's `keys` scenario binds a masked two-sided program to an opaque one-sided card seen from behind; it renders as its
twin whose material has those keys (`materials_gate.py` `TWINS`).

**Streaming.** No span-based or per-texture requests were added. The 3e feedback per coordinate base covers what programs
sample. The only coverage-side requests are the existing alpha-test mip requests for rays, which now name the row's reads.

**Lens warm-up.** `lensMode` and `lensFile` are runtime settings, so the polynomial lens (mode 2) is warmed.
`LensManager::PolynomialShaderDefineSets` builds the `LENS_POLYNOMIAL_INCLUDE` define for each listed lens with a fitted
`.brlens`, at the default degree (5, or `SARP_LENS_POLYNOMIAL_DEGREE`). `PrecompilePathTraceProgramLibraries` compiles the
main library for each set and every program hit group against each. Two lenses have fits (`double_gauss_50mm`,
`wide_22mm`), so the preprocess compiles 2 × 38 more closest hits. SaveLab preprocess: 114 path tracer closest hits
(38 before), content programs 177 s; the renderer bundles took 725 s because `structs.hlsli` changed.
The pixel watch (`SARP_RT_PIXEL_WATCH*`) also changes the main library's defines. It is a debug tool and is not warmed:
the one recorded exception to no on-demand compiles.

**Not moved.**
- Scripted binds (`BindMaterialProgram`) keep the description row.
- The offline OMM bake uses the description's coverage until OP6. Rows that differ drop their OMM (above). Since OP6.2
  (Materials_Overhaul_Plan.md §17) the bake classifies against the coverage row itself, so a row keeps micromaps of its own.
- A row whose coverage uses a UV set other than 0 still reads UV 0 on the GPU. It is counted ("UV set other than 0").
  Fixed in OP6.1 (Materials_Overhaul_Plan.md §17): the row carries its UV set and CLod decodes it for every alpha test.
- Surface evaluation (`materialInputs.hlsli`) is not coverage and is not part of this stage.

**Counts.** Fixtures scene: tested rows exact 3, projection 0, differ 0, unresolved 0, UV set 0; keys alpha test 0,
two-sided 0, UV sets 0, vertex colour 0. SaveLab (one PT launch, about 15 s): tested rows
exact 403, projection 0, differ 0, unresolved 0, UV set 0; all keys 0. The PT shader table had 13 program hit groups and no
runtime compiles.
- The first SaveLab run counted 2,091 rows as differing: opaque rows, whose description lists a base colour read and
  cutoff 0 while the program row has none. They test nothing, so the comparison now treats two untested rows as equal; that
  also keeps their OMM identity.

**Demo gate (`MaterialBaselines`, fixtures, sky and sun, includes the masked card; worst 64-pixel tile).**

| Mode | After against before | Before against before (noise) |
|---|---|---|
| deferred, VSM shadows | 0.53%, 0.29% | 0.38% |
| stochastic | 0.48%, 0.51% | 0.33% |
| path traced (accumulation) | 0.00% | |

Shadows, stochastic visibility and RT visibility on the alpha-tested card are unchanged within noise.

**ctest** (`-E "[Hh]air|Vulkan" --timeout 120`): 173 of 174 pass. `SlabComposeGpuTests` fails on the hardware GPU without
the debug layer (device removed, 0x887a0005, at a fence or buffer wait), four runs of four. It passes with
`BR_GPU_TESTS_WARP=1` and with `BR_GPU_TESTS_DEBUG_LAYER=1`. Its inputs did not change in this stage, and it passed in the
stage 9 ctest. No TDR in the event log. Recorded as C2.

**Notes.**
- In `MaterialBaselines`, deferred VSM followed by stochastic in one launch hung about 35 s at the mode switch, also with
  the stage 9 exe. One mode per launch works.
- The first launches after the `structs.hlsli` change recompiled about 300 shaders. Gate numbers come from warm reruns.

### Stage 11: contributors, grass (done 2026-12-10)

Grass's canonical surface resolve calls a program's fitted kernel with grass's own fetch. The fixed resolve stays behind
an `#else`.

**Registration.** `br::render::RegisterContributorProgram` (`BasicRenderer/Assets/ContributorProgram.h`) takes
`OpenPBRSurfaceArguments` and returns the program's key, its compile defines, its constant block (uint32 words padded to
16 bytes) and its texture roles. It compiles with the content providers and options, writes the source like a content
program, and drops `MATERIALS_EVALUATE_PROGRAM`. A proxy or a compile error is returned as an error, not a program.
- SARP's `GetGrassMaterialProgram` (`src/RendererHost/Grass/GrassMaterialProgram.cpp`) registers one surface: base colour
  1 times the texture `sarp.grass.base` and vertex colour, metalness 0, roughness 0.8, F0 0.04, normal texture
  `sarp.grass.normal`, alpha mode Mask with cutoff 0, coverage from base alpha, one-sided. Key `a298916456c3b2ad`.
- It adds `MATERIALS_PROGRAM_HOST_FILE`, the block as a `uint4` list and the two roles to the defines.
  `SARP_GRASS_MATERIAL_PROGRAM=0` in the environment turns it off and the resolve takes the fixed path.

**The host.** `materialProgram.hlsli` includes `MATERIALS_PROGRAM_HOST_FILE` when it is defined, else the renderer's
host. Grass's host is `shaders/RendererHost/Grass/SARPGrassProgramHost.hlsli`.
- The sample holds the position, the authored frame (`SARPGrassCalculateAuthoredTBN`, after the resolve's back-face flip),
  UV, vertex colour, camera position, whether the normal map applies, and the cluster's `SARPGrassMaterial`.
- Constants come from the block in a static array. Span entries carry only the role. There are no dynamic rows.
- The base role samples mip 0 times `baseColorFactor` (the complex texture's lower half, as before). No texture gives
  white. The normal role re-encodes `SARPGrassDecodeNormalSample`, or a flat normal when the map does not apply.
- No footprint feedback and no glints. Grass's textures stream through grass's own path.

**Coverage floor.** A tree with coverage 0 has no closures, so the guide read gave the default closure (albedo 0.8,
roughness 0.5) on 157 grass pixels whose alpha was 0. Grass writes those pixels with opacity 0 and lights them, so lit
grass came out 16.5% brighter. Cutoff 0 alone did not change the program. The host floors base alpha at 1/1024; after
that the surface targets are bit-identical.

**Resolve.** It takes the guide closure's diffuse albedo, normal, roughness and F0, and the tree's coverage, occlusion
and emission, and writes them through `MaterialsWriteSurface` as before. The pass declares the slab tables
(`GgxAlbedo`, `FonAlbedo`, `SpecularMoments`, `FuzzTable`) when the program is on. The preprocess
(`PrecompileGrassShaderArtifacts`) compiles the resolve with the program defines, so the renderer compiles nothing.

**Gate (SARP SaveLab, terrain pose, raster with stochastic lighting, grass on, deterministic mode, frame 450).** 16,752
grass pixels (0.9%).

| Program against fixed | Value |
|---|---|
| base-color-opacity, normal-roughness, specular-ao on grass | identical |
| lit grass, mean ratio | 1.00004 |
| lit grass, mean absolute difference | 0.00009 |
| lit grass, pixels over 5% | 0.13% |
| whole frame, mean ratio | 1.00000 |

**Timing (statistical profiler, `SARPGrass::CanonicalSurfaceResolve`).** Program 0.128, 0.130 and 0.130 ms over three
runs; fixed 0.131 ms. The runs compiled no shaders.

**ctest** (`-E "[Hh]air|Vulkan" --timeout 120`): 173 of 174 pass. `RendererBuildInputAudit` fails only because the new
header and its smoke unit are not yet tracked; it passes once they are committed. `SlabComposeGpuTests` passed (C2).

**Notes.**
- The first preprocess after the build failed with D8. The rerun passed.

### Stage 12: hair contributor (done 2026-12-10)

Hair's surface path writes its pixel through a material program's kernel. The sample's values are the program's inputs, so
one program serves every groom.

**Registration.** `RegisterBrHairShaderInterfaces` (`BrHairShaderInterfaces.cpp`) registers one surface with
`RegisterContributorProgram` and puts its defines on `hair.surface.write`. Only the resolve declares that interface, so only
the resolve gets them. The interface also lists the four slab tables. Key `6361574f0da836e7`.
- The surface: base colour 1 times vertex colour, roughness 1 times role `br.hair.surface` channel 0, occlusion from the same
  role's channel 1, emission 1 times role `br.hair.emission`, F0 0.04, opaque, one-sided.
- `BR_HAIR_MATERIAL_PROGRAM=0` in the environment turns it off. The resolve then writes the sample's values as before.

**The host.** `shaders/host/hair/hairProgramHost.hlsli`, named by `MATERIALS_PROGRAM_HOST_FILE`.
- COLOR0 is the groom's base colour. The surface role returns (roughness, occlusion, 0, 1); the emission role returns the
  emission.
- Nworld is the resolve's shading normal. Tworld is the strand direction made orthogonal to it; Bworld completes the frame.
  Pworld and Vworld come from the hit and the camera. UV 0 is the origin; the roles ignore it.
- Constants come from the block in a static array. No dynamic rows, no footprint feedback, no glints.

**Hair module.** `HairSurfaceSample` (`interfaces/hairSurfaceWrite.hlsli`) gains `position` and `tangent`, and the resolve fills
them. The fallback host ignores them. The probe pass includes the same file without the defines and keeps the old write.

**Not carried.** The program's F0 is the constant 0.04, as the resolve's placeholder. `HairSurfaceSample.specularColor` and
`opacity` are not read on the program path (the resolve sets 0.04 and 1).

**Gate (demo, scratch scenario: two static procedural grooms on two spheres, one with its own colour and roughness; raster
deferred, sun, deterministic mode).** About 294,000 hair pixels. Hair pixels do not repeat between launches: two program runs
differ per pixel as much as program against fixed. So the surfaces are compared where both runs show the same strand at the
same depth (about 80,000 pixels).

| Program against fixed | Value | Program against program |
|---|---|---|
| base-color-opacity, specular-ao, emissive | identical | identical |
| normal-roughness | 3 pixels (0.004%) differ in the normal, roughness identical | identical |
| lit hair, mean ratio (all hair pixels) | 0.99865 | 0.99785 |
| whole frame, mean ratio | 1.00128 | 1.00100 |

**Timing (statistical profiler, `Hair::Resolve`).** Program 0.331 and 0.337 ms; fixed 0.330 ms. The first launch compiled the
two changed hair pipelines; later launches compiled nothing. The demo compiles hair's shaders at run time, as before this stage.

**ctest** (`-E "[Hh]air|Vulkan" --timeout 120 -j8`): 173 of 174 pass. `OpenRenderGraphCopyQueueUploadTests` failed once under
`-j8` and passed alone. The hair tests (`-R "[Hh]air" -E Vulkan`, 25) pass on their own.

**Hair traps.** The gate ran with VSM shadows on, hair among the two shadow casters, and no binding errors (the shadow scope
trap). It does not use the debug overlay (its open crash). The change touches neither the shadow passes nor the overlay.

### Stage 6b: OIT contract (done 2026-12-10)

Fixes audit findings 1, 2, 3 and 9 and the Mask defect (§7 C3, C4, C5).

**OIT contract.** A transparent fragment is two values (`oitFragment.hlsli` header):
- `through`: the per-channel throughput Q, the share of the light behind the fragment that passes straight through.
- `premultipliedRadiance`: the light the fragment sends, already weighted by its coverage.

`OitCaptureExtinction(lowPixel, depth, through, share)` and `OitShadeOutputs(through, premultipliedRadiance, transmittance, ...)`
take them. The module derives the optical depth (-ln Q per channel, `OitOpticalDepth`) and the weights. One fragment alone
composites to its premultiplied radiance plus Q times the background. The divide by opacity, the exp-mean opacity and the two
clamps (1e-3 and 1e-4) are gone. The deep visibility resolve keeps a per-channel throughput front to back.
- The fixed path passes Q = (1 - a) and a L.
- The program path passes Q = (1 - C) + U and the lighting of a form whose closures carry C.

**Transmission in the library.** `MaterialsTree` carries `occupied` (U) beside `coverage` (C). `MaterialsThroughput` gives Q.
`MaterialsComposeOverlay` keeps C and U by slabCompose's rules (§7 C4). Closure weights carry C only in Blend.

**Mask.** A masked surface keeps its coverage as its own output, which the alpha test reads. The surface itself has C = 1
(§7 C3). `kOpenPBRSurfaceVersion` 6, so every content program has a new key.

**Grass.** The library takes the alpha cutoff from an input (`alphaCutoffInput`). Grass names
`instance.sarp_grass_alpha_cutoff`, and its host returns the material's cutoff for that per-instance slot.
`RegisterContributorProgram` now reports the program's per-instance slots (`instanceSlots`). The 1/1024 coverage floor is
gone; the roles return raw alpha.

**Preprocess.** `BrSwitchableHostPipelineFlagSets` lists the 8 IBL, clustered and SSR combinations. The preprocess compiles
the switchable deferred variants and the forward shading pipelines from it. Each forward bucket requests all 8 at its first
commit (§7 C5).

**Gates.**

| Check | Result |
|---|---|
| Stage 6 pair scene, alpha 1 sphere, program against fixed | 0.0004% mean (stage 6: 0.115%), worst pixel 2.5% |
| Same, alpha 0.5 sphere | 0.0003% mean (stage 6: 0.069%), worst pixel 0.6% |
| Sheets scene (AVBOIT, overlapping), program against fixed | bit-identical (stage 6: 0.101%) |
| Overlaid blended surface (`MaterialsSurfaceGpuTests.compose`, 8 cases, Mix and Layer) | C and U match the formulas within 1e-5; no case opaque |
| MaterialBaselines, deferred VSM, worst 64-pixel tile | program against fixed 0.28%; program against program 0.36%; before 6b against fixed 0.35% |
| SaveLab grass (terrain pose, stochastic, frame 1500), program against fixed grass | lit grass ratio of means 1.00022, 1.70% of pixels over 5% |
| Same, program against program (noise) | 1.00025, 1.28% |

- The stage 6 differences were the opacity encoding. Both paths now share it, so only the lighting can differ, and for these
  constant surfaces it matches.
- The masked card's texture alpha is 0 or 1, so the C3 change does not show on it. Grass has partial alpha. On the program
  path its base-color-opacity alpha is now 1 (C = 1); the fixed grass path writes the texel alpha. Lit grass is equal within noise.
- SaveLab grass needs `SARP_DISABLE_GRASS=0`: the scene benchmark script turns grass off by default.

**Timing (statistical profiler, sheets scene, ms).**

| Pass | Program | Fixed |
|---|---|---|
| Occupancy | 0.0215 | 0.0179 |
| Capture | 0.0156 | 0.0130 |
| Shade | 0.375 | 0.164 |

Both paths are faster than in stage 6 (0.627 and 0.262 ms shade). That is mostly session state: the fixed path changed only
in its opacity math. The program shade still costs about 2.3 times the fixed one (§7 A4).

**Preprocess.** Two SaveLab preprocesses after the change exited 0 (no D8).

**ctest** (`-E "[Hh]air|Vulkan" --timeout 120 -j16`): 173 of 174 pass. `BasicTelemetryTests` crashed (0xc0000409) under `-j16`
and passed alone. Before that run, `MaterialsSurfaceGpuTests` record, fit, compose and emission hung the device: their
DXIL cache entry (`%TEMP%\br_gpu_tests_dxil`) held a binary that did not match the test's form layout. With
`BR_GPU_TESTS_DXIL_CACHE=off` they passed, and they still pass with the rebuilt entry. Cause and fix in the follow-up below.

**Follow-up (after the 6b commit).**
- The contract is now `oit.fragment.v3`. `oitFragment.hlsli` defines `OIT_FRAGMENT_VERSION` 3, and a provider must define
  `OIT_FRAGMENT_EXPECTED_VERSION` before including it; a missing or different version stops the compile. CLod's AVBOIT
  shaders and the transparency sample define 3. Old callers also fail on arity (capture took 5 arguments, shade 7).
- CLod's host interface id is now `clod.material.shade.v2`, since its meaning changed (throughput and premultiplied radiance
  instead of opacity, tint and radiance). A host that registers the old id no longer matches.
- The GPU-test DXIL cache (`SlabGpuHarness.h`) stored hashes of the source files read back after the compile. A file saved
  while a test compiled got its new hash stored beside a binary of its old text, and that entry then validated. Entries now
  store hashes of the bytes the compile read (the main file and every include, from DXC's own blobs). Writes were already
  atomic (temporary file and rename), so parallel writers were not the cause. The entry format is `dxil2`, so `dxil1`
  entries are ignored.

**Left for 6c and later.** §3 row 6c: forward buckets keyed by (geometry flags, program), with the skinned bit from the
shared constant; Reyes patches in the fetch variant; the three surface paths collapsed to the fetch path, and the interpolant
forward path deleted. Unscheduled: §7 A2-A5.

### Stage 13: terrain off MaterialInputs (done 2026-12-10)

Terrain keeps its own surface, `TerrainSurface`. No terrain path fills `MaterialInputs` any more.

**The terrain surface (`shaders/Include/materials/`).**
- `terrainMaterial.hlsli`: `BrTerrainMaterial` (the surface and the SARP record's identity), `BrTerrainSurfaceEmpty`,
  `BrTerrainEvaluate`, `BrTerrainSlabBase` and `BrTerrainFillFragment`. `TerrainSurfaceFrom/ToMaterialInputs` and
  `ApplyTerrainMaterial` are gone.
- `terrainSurfaceTree.hlsli` (new): one slab closure with the dominant layer's glint.
- `terrainSurfaceWrite.hlsli` (new): the write. A pixel without a glint writes its guides directly, as the module's writer
  writes a simple pixel. A glint pixel encodes its tree with `MaterialsEncodeTree` in a wave-allocated record.
- Closure 0 uses the OpenPBR defaults (`DefaultOpenPBRMaterialInfo`). Before, terrain's `MaterialInputs` had row index 0, so
  it read OpenPBR and slab row 0: whatever material held that row. No image difference came from this.

**Module (Plugins/Materials).**
- `surfaceRecordAllocation.hlsli` (new): `MaterialSurfaceRecordWords` and `MaterialSurfaceAllocateRecord`, the per-wave record
  allocation, shared by the transitional writer and terrain.
- `materialEvaluation.hlsli`: a host may define `MATERIALS_HOST_SURFACE_WRITE` (a file that implements
  `MaterialsHostWriteSurface`). Then the module calls it instead of `MaterialWriteSurfaceSample`. BR defines it for
  `PSO_TERRAIN`.
- `MakeSlabMaterialBaseFromRow` takes a colour, a metalness and an OpenPBR row.
- `MaterialInputs` lost its 19 `terrainRvt*` fields.

**Consumers.**
- Resolve samples (`clodResolveTypes.hlsli`) carry `terrain` instead of `materialInputs` in `PSO_TERRAIN` variants. Any
  `MaterialInputs` read in a terrain variant fails to compile.
- `ClodEvaluateTerrain` holds the terrain branch of the old `ClodEvaluateMaterial`, including the Reyes RVT normal blend and
  the normal spread. `ClodEvaluateMaterial` no longer handles terrain.
- Debug views: terrain variants show the module's material views from `TerrainSurface`. Other variants show the RVT views of
  an empty surface, as before.
- Path tracer: a terrain hit builds its tree and context from `TerrainSurface` (`PathBsdfMakeContextTerrain`). The pixel
  watch reads the terrain surface.
- Reflections terrain variant: `BrTerrainFillFragment`, then one slab closure and the glint.
- A terrain voxel sample (if any) evaluates the terrain at the voxel. Before, it sampled the terrain row as a plain material.
- `FillFragmentInfoDirect` is split; `FillFragmentInfoFromBase` is the shared part.

**Gate (SaveLab, terrain pose, stochastic, deterministic captures at frames 1500 and 2400 or 2700).** One stage 12 launch and
two stage 13 launches. Terrain is 986,028 of 1,793,128 covered pixels.

| Pair (region off capture) | Normal xyz differ | Over 0.01 | Roughness differ | Base colour differ |
|---|---|---|---|---|
| Stage 12 against stage 13 | 541,870 | 7,957 | 6,974 | 4,753 |
| Stage 13 against stage 13 | 545,955 | 7,906 | 7,073 | 4,819 |

The two stage 13 launches differ as much as stage 12 and stage 13: the difference is launch noise (terrain RVT state). Within
a launch, region off against on differs in about 200 normals, in both builds. Specular-AO differs in 30 pixels, emissive in
none. Lit terrain mean ratio 1.00001 (off) and 0.99999 (on).

**Timing (statistical profiler, ms).**

| Pass | Stage 12 | Stage 13 |
|---|---|---|
| `EvaluateTerrainRegionMaterialGroupsPass` (region on) | 3.215 | 3.102, 3.109 |
| `EvaluateMaterialGroupsPass` (region on) | 0.598 | 0.571, 0.576 |
| `EvaluateMaterialGroupsPass` (region off) | not taken | 1.314 |

The deployed store compiled nothing at launch: the preprocess compiled the 101 changed variants.

**Not checked.** Path tracing and reflections on terrain were compiled (warm store) but not image-compared.

**ctest** (`-E "[Hh]air|Vulkan" --timeout 120 -j8`): 172 of 174. `OpenRenderGraphCopyQueueUploadTests` is the known
flaky one. `SlabComposeGpuTests` fails with device removed (0x887a0005), also with this stage's changes stashed (§7 C7).

### Stage 6c: forward buckets by geometry and program (done 2026-12-10)

**Buckets by geometry key.** A forward-eligible program has up to two buckets: unskinned and skinned. Their flags are
`BrMaterialProgramForwardFlags(twoSided, skinned, slot)`. `Materials::Programs::ForwardBuckets` is now one `uint2` per
material row (unskinned bucket + 1, skinned bucket + 1). `ClodHostRasterBucket` loads both and picks one by the fragment's
own bucket flags, using `BR_MATERIAL_RASTER_FLAGS_SKINNED` (`shaders/Common/defines.h`). A `static_assert` in
`BrCLodRasterBuckets.cpp` keeps it equal to `MaterialRasterFlagsSkinned`.
- The skinned bucket is acquired only once a published bucket is skinned, and kept until the program retires.
- The preprocess compiles both keys for every blended program, since it does not see meshes.
- Program stats gain `forward_buckets` (JSON field of the same name).

**One surface path.** Every AVBOIT raster pipeline now fetches its triangle (`CLOD_AVBOIT_SURFACE_FETCH`). The interpolant
forward path is gone: `clodHostForwardSurface.hlsli`, the forward UV helpers in `utilities.hlsli`, the interpolant mesh
shader vertex, and the forward UV-set and vertex-colour raster flags (bits 4-9 are free now). Rows without a program bucket
use the fixed resolve through the fetch. CLod's trait `CLodRasterBucketTraitSurfaceFetch` is now
`CLodRasterBucketTraitShadingVariant`. The resolve contract is `clod.material.resolve.v3`.

**Root-constant slots.** ORG gives a pipeline a slot for every resource its source can reach, whether a branch is taken or
not. The fixed resolve's runtime Reyes branch therefore pulled the terrain displacement resources into AVBOIT, and its
graph build failed without them. The branch is now compiled only with `PSO_CLOD_REYES_PATCH`.

**Not done: Reyes patches and voxels in AVBOIT.** AVBOIT has no Reyes or voxel raster pass
(`CLodAlphaVariant::AppendSinglePassPasses`). Reyes-owned clusters leave bucket compaction, so blended Reyes patches are
not drawn. The voxel branch is global, so blended voxel clusters are not drawn either. Displaced blended programs are not
forward-eligible. Reyes raster work carries a bucket index that nothing reads, and all Reyes raster shaders are compute.
Both need new raster paths for AVBOIT (§7 A6). This is not a regression: the AVBOIT branch of `AppendSinglePassPasses`
returns before the Reyes pass, and the transparency, Reyes and voxel sources are unchanged since stage 6b (last change
2026-12-07). The interpolant path rasterized the same compacted clusters, so it never drew them either.

**Gates.** Demo scene: floor, a clay sphere, two glass panels, and a blended skinned tiger (alpha 0.5, animation removed).
Sun only, deferred, no shadows. Baseline: a demo build with this stage's files reverted (stage 6b).

| Check | Result |
|---|---|
| Program stats | `forward_programs` 2, `forward_buckets` 4, `forward_live_rows` 3; the tiger's program draws in its skinned bucket |
| Noise: one launch repeated | glass 0.09-0.10% mean; tiger region 0.89% mean, 8.9% of pixels over 5% |
| 6c against 6b, programs on | glass 0.04%; tiger region 3.0% mean, 22.7% of pixels over 5% |
| 6c against 6b, programs off | glass 0.04%; tiger region 3.05% |
| 6c programs on against off (skinned program bucket against fixed fetch) | tiger region 0.71% (noise) |

- These numbers are from before the follow-up below. The tiger difference was a bug, not the fetch itself. The noise row
  is DLSS: with the upscaler and jitter off, one launch repeated is equal to 0.001%.

Forward pass timing, statistical profiler, ms (occupancy / capture / shade):

| Build | Programs on | Programs off |
|---|---|---|
| 6b | 0.0628 / 0.0491 / 1.2565 | 0.0642 / 0.0469 / 1.0085 |
| 6c | 0.0662 / 0.0399 / 1.2022 | 0.1299 / 0.1187 / 1.9120 |

- Programs on is level with 6b.
- Programs off is slower: the fixed fetch runs the full fixed resolve in all three passes. Only proxy, unbound and
  ineligible rows take it with programs on (§7 A3 covers the coverage-only kernel).

**SaveLab (terrain pose).** Deploy and preprocess passed. A path-traced capture shows terrain correct: dirt, grass, the
road and the rock layers, with no black or missing areas. This is also stage 13's first path-traced terrain check. A
stochastic run with ray-traced reflections on and off: equal means (0.04% apart), no NaN or negative pixels, no errors in
the log. The terrain is rough enough that reflections change little. The rest of the difference is stochastic noise
between frames.

**Follow-up (after the 6c commit): the skinned fetch.** The fetch of a skinned AVBOIT bucket read the bind pose. CLod
skins the mesh shader's vertices under `PSO_SKINNED`, but the fetch skins only under `PSO_CLOD_SKINNING`, which AVBOIT
pipelines never set. Barycentrics were solved against the wrong positions: 46% of the tiger's pixels resolved outside
their triangle, against 0.00% on the rigid panels. `PrependAVBOITDefines` now adds `PSO_CLOD_SKINNING` for a skinned
bucket. The preprocess builds its AVBOIT pipelines from the same description, so it compiles the new variants.

Checks, demo scene with the upscaler and jitter off (temporary debug outputs, removed):
- Fetched barycentrics against `SV_Barycentrics`: median difference 0.0001, 99th percentile 0.0013. Outside the triangle:
  0.002% of pixels.
- Texture gradients: the fetch's analytic UV gradients against hardware `ddx`/`ddy` of the fetched UV: median 0 mip apart,
  5th-95th percentile -0.006 to 0.006 mip, 1.2% of pixels over half a mip (silhouettes). Base colour sampled with either:
  0.019% apart. Mip choice was not the cause, before or after the fix.
- Normal spread adds no roughness on the tiger, and the normal with hardware or analytic tangent gradients is the same.

| Images (tiger region) | Mean | Pixels over 5% |
|---|---|---|
| 6b, one launch repeated | 0.001% | 0.00% |
| Fixed 6c, one launch repeated | 0.000% | 0.00% |
| 6b against fixed 6c, programs on | 0.014% | 0.03% |
| 6b against fixed 6c, programs off | 0.015% | 0.03% |
| Fixed 6c, programs on against off | 0.002% | 0.00% |

Forward pass timing with the fix, one session, statistical profiler, ms (occupancy / capture / shade), programs on:

| Build | Time |
|---|---|
| 6c without the fix | 0.0636 / 0.0402 / 1.2165 |
| 6c with the fix | 0.0962 / 0.0659 / 1.4253 |

- The fetch now skins three vertices per pixel in all three passes: +0.21 ms in shade, about +0.06 ms in the other two,
  on a tiger covering about 123,000 pixels. The interpolant path skinned once per vertex. §7 A3 (coverage-only kernel)
  would remove most of the occupancy and capture cost; the shade cost is noted in §7 A4.

### Stage 14a: isolated deletions, counters, D13 (done 2026-12-11)

**Deleted.**
- `slabTemplates.hlsli` and its test batch. `SlabComposeGpuTests` now has one "general" batch: the fixtures plus the
  compiled tiers with at most 8 nodes. `slab_compose_test.hlsl` includes `slabCompose.hlsli`.
- CLod's Reyes atlas debug telemetry: the `CLOD_REYES_PATCH_RASTER_ATLAS_DEBUG_TELEMETRY` blocks in
  `reyesPatchRaster.hlsl`, the 24 `objectReyesAtlasDebug*` counters, BR's `ObjectReyesAtlasTelemetry.h`,
  `MaybeRequestObjectReyesAtlasTelemetry` and its setting, and the `ClodHostDisplacementMaterialInfo` macro.
- The `BR_MATERIAL_PROGRAMS_SKIP_TRIPLANAR` and `BR_MATERIAL_PROGRAMS_ALLOW_GAPS` switches. Any gap now sends a row to
  the old path.

**The two gaps are settled as approximations.** `extension_kind` and `additional_textures` had 0 rows. They are no longer
gaps. A row binds without them, and the description records it in `MaterialDescriptionGraph::approximations`
(`DescriptionGraphApproximation::KindAsBase`, `AdditionalTexturesIgnored`). The manager warns once per row ("binds
without: ...") and adds the counts to the content log. The only gap left is `terrain`. No demo scene or SaveLab row
has either approximation.

**Old-path counters.** `MaterialProgramStats::oldPath` (`MaterialOldPathCounts`) counts the work still on the old path,
per consumer. The program table logs it as "Material programs (old path)" when it changes, at most every 5 s. The demo's
`material.programs` JSON has it as `old_path`.
- Bin pixels (main, voxel, Reyes, terrain): pixels per frame in active non-program bins, from the classification's pixel
  counts.
- Forward, deep visibility, reflection hits, path tracer hits (each with terrain where it applies): fragments or hits
  over the readback window, whose frame count the log gives. The fixed branches count them into
  `Materials::Programs::OldPathCounters` (`shaders/Include/materials/oldPathCounters.hlsli`, one atomic per wave).
- They go with the fixed path in 14b-14d.

**D13 fixed** (§7). When a displacing row binds and when it goes live, the table asks for its displacement slice's
textures at the finest footprint (`ReportDisplacementTextures`). On the displaced panel, the height's mip 0 is resident
0.43 s before the row goes live. Before, it arrived 0.6 s after.

**Counters measured.** Demo: the fixtures (deferred, stochastic, path traced), gltfext, glint, coat and kinds spheres, the
displaced panel through Reyes, AVBOIT and deep visibility. SaveLab: census pose, radius 20.

| Scene and mode | Non-zero counters |
|---|---|
| Demo, raster, AVBOIT | none |
| Demo, raster, deep visibility | deep visibility: about 116,000 fragments per frame (the glass) |
| Demo, raster, RT reflections | none |
| Demo, path traced | path tracer hits, about 1.6 million per frame, until the program hit groups are in the table (12-20 s after launch, longer when `pathTrace.lib.hlsl` changed); 0 after |
| SaveLab, stochastic | terrain bin pixels: about 75,000 per frame; reflection terrain hits: about 150,000 per frame |
| SaveLab, path traced | terrain hits about 350,000 per frame; general hits about 530,000 per frame until the 16 program hit groups are in the table (about 16 s after launch), then 0 |

- What remains for 14b: deep visibility (to programs, §4), and the path tracer before its program hit groups exist (the
  proxy takes the base table). Terrain stays until OP7.
- SaveLab readiness: 8.0 s after the pipe opened (stochastic), as in 5a. Path traced: 13.3 s, waiting on the path tracer's
  program libraries (all store hits, 0 compiled). The general hits above fall in that wait.

**Gate.** `build.cmd 16 all` with deploy, ctest 174 of 174 passed. Preprocess exit 0. Store after it on SaveLab: 0
compiled.

### Stage 14b, part 1: path tracer hit groups at load, deep visibility on programs, D14 (2026-12-11)

**Path tracer program hit groups at load.** On SaveLab the path tracer waited 13-16 s after launch for its program hit
groups, and readiness waited with it. Temporary timers showed where the time went. Each program's closest hit library
came from the store in 10-20 ms. The time went into state objects. Every finished closest hit changed the selection, so
the pass built a new state object for each one: about 0.6-1.5 s each in the driver, in a chain (9 on SaveLab), each
compiling every closest hit again. Two changes:
- `PathTracePrograms::Select` keeps the last settled selection while any closest hit still compiles, or the proxy alone
  before there is one. A state object is built once per settled set. Rows whose program is not in the table shade
  through their proxy row (`PathTraceProgramGroup`).
- `PSOManager::BuildRayTracingPipeline` puts each further library's closest hit and hit group in a ray tracing
  collection. Collections are created in parallel and cached by bytecode and pipeline configuration, so a state object
  that adds a program links the cached ones. BasicRHI now gives collections the pipeline configuration (the device
  refused them without it). An executable state object reads its group handles as its own groups, then each
  collection's. If the group order does not allow that, or the device refuses a collection, the state object is built
  as before.

SaveLab census pose, path traced, time from the pipe opening to ready:

| | First launch after the preprocess | Warm launch |
|---|---|---|
| Before | 13.3 s | 6.0 s |
| After | 5.8 s | 2.5 s |

The proxy table now comes about 1 s after the base table, and the full table 0.5-1 s after that. Until the proxy table
exists, the path tracer still shades through the general hit: 0 to 20,000 hits in one launch's first second.

**Deep visibility on programs** (§4 decision). The capture raster shades each fragment through the host's
`clod.material.shade.v2`, as AVBOIT's shading raster does. The node stores the two oit.fragment.v3 values: the radiance
premultiplied by coverage, and the throughput Q, each as three halves. `CLodDeepVisibilityNode` is now 32 bytes, with
the flag `CLOD_DEEP_VISIBILITY_NODE_SHADED`. The resolve sorts the nodes and composites the stored values.
- A program's forward bucket draws deep visibility with its own kernel: `CLodRasterBucketTraitShadingVariant` now
  applies to deep visibility too. The program table requests the deep visibility pipeline for every host flag set beside
  AVBOIT's, and the preprocess compiles them.
- Reyes patches' nodes are not shaded at capture (their raster is compute). The resolve still shades them through the
  fixed path, and they count as deep visibility in the old-path counters. No demo or SaveLab scene has them.
- Before the port, deep visibility drew program glass grey: the resolve's fixed path read the material inputs of rows
  that live on programs. Now the glass matches AVBOIT (1.1% mean difference over the glass, different frames).
- Demo old-path counter for deep visibility (glass, masked card, spheres): 0. It was 240,000 fragments per frame.
- SaveLab does not use CLod transparency (`clodTransparencyMode` stays Disabled), so it has no deep visibility work.

**D14 fixed** (§7): every frame graph rebuild in deep visibility failed.

**Gate.** `build.cmd 16 all` with deploy, ctest 174 of 174 passed, preprocess exit 0. SaveLab counters after the change:
path traced, general hits 0 once the table is in; stochastic with RT reflections, terrain only (bin pixels about
75,000 per frame, reflection terrain hits about 150,000 per frame).

Not done yet in 14b: the proxy for rows with no description, failed rows and gap rows, geometry variants not yet live,
non-static voxels and pending forward buckets; debug views from the encoded surface; the off baselines and removing
`BR_MATERIAL_PROGRAMS=0`.

### Stage 14b, part 2: the proxy takes every content row, debug views from the surface, the switch goes (done 2026-12-11)

Part 1 is above. This part finishes the row: no content row reaches the old path in any mode. Terrain is the only row
left on it.

**The proxy takes every row without a live program of its own.**
- Rows with no description, failed rows and rows whose binding failed bind to the proxy (`BindRowToProxy`). A row
  offered to programs with no binding yet is bound to the default proxy before its compile is posted
  (`MaterialManager`'s offer mutation), so no row waits on the fixed path while its program compiles. Terrain is the
  exception: its rows keep `UnbindRow` and their own path.
- A row that is live on the proxy and gets a new proxy instance moves to it (`MoveLiveRow`), with no unbound frame.
- The proxy is made at the first commit (`EnsureProxyProgram`), and goes live as soon as it is ready, even with no row
  waiting on it.
- Geometry variants: a row whose program's Reyes or voxel variant is not live yet draws through the proxy's variant
  bins. The proxy registry compiles with `MATERIALS_PROGRAM_PROXY`, and the preprocess warms it. Non-static voxels
  report their rows (`NoteVoxelMaterialRow`, from the mesh manager and residency service), so they get bins too.
- Forward buckets: an unpublished bucket's rows are held (`kForwardBucketHeld`, also before the bucket is first
  published). The program surface and the fixed resolve both discard held rows (`ClodHostForwardHeld`), so a frame
  draws a transparent row late rather than through the fixed path. The first fixtures run showed 109,615 fixed forward
  fragments in the frame before the blended bucket was published; now 0.
- RT reflections: a row with a proxy row and no live ray hit of its own takes the proxy's hit bin.
- Path tracer: the pass holds its output until the proxy table exists (`awaitingProxy`, `tableHasProxy`). A table is
  also not used until its group words upload has landed, two frames after it (`PathTraceState::WordsLanded`); held
  frames do not accumulate. Without that, SaveLab's first proxy table frame sent 1,004,726 hits through the general hit.

**Reyes displaces content only through programs.** The fixed atlas displacement in the Reyes host, the program
pixel's Reyes branch and the CLod resolve now run for terrain only (`ClodHostDisplacesFixed`). Until a row's
displacement is live, its patches are not displaced. The `BR_TEST_REYES_DICE_FIXED` switch is gone.

**Deep visibility has no fixed path.** Part 1 left Reyes patches' nodes to the resolve's fixed path. Deep-visibility
transparency now rasterizes clusters only: the Reyes deep-visibility raster is deleted (`reyesPatchDeepVisibilityRaster.hlsl`,
its root constants and `ReyesDeepVisibilityRasterizationPass`; ClusterLOD), and `DeepVisibilityResolve.hlsl` composites
shaded nodes only. The deep visibility counter is 0 by construction.

**Debug views from the encoded surface.** `MaterialsDebugViewFromSurface` (`materialDebug.hlsli`) decodes the guide
targets in `deferred.hlsl` (`DeferredWriteMaterialDebugView`), one implementation for every program. The views in
`materialInputs.hlsli` and `canonicalSurfaceDebug.hlsli` are gone. Fixtures, new against old, mean |difference|:
normal 0.0004, albedo 0.0002, metallic 0.0003, roughness 0.0002, emissive 0.0001, AO 0.043. AO differs because the old
view read the material's AO input and the new one reads the AO the writer stores.

**Old-path peak.** The table now keeps the fieldwise peak of the old-path counters (`MaterialProgramStats::oldPathPeak`,
the demo's `material.programs` JSON field `old_path_peak`). The first non-terrain old-path work in a session logs once
at warn level ("Material programs (old path): first non-terrain work"). `MaterialBaselines.cs` logs the programs
stats after each mode and takes `SLAB_BASELINE_REFLECTIONS=1` to turn on RT reflections in the raster modes.

**Off baselines, then the switch goes.** Off captures (`BR_MATERIAL_PROGRAMS=0`, pre-14b build) are stored in
`build/material_baselines_off` (SARP tree, 4.2 GB): fixtures (`sky_sun`), gltfext, glint, kinds and gltfcoat, each
deferred VSM, stochastic and path traced (64 spp), two repeats. `BR_MATERIAL_PROGRAMS` is then removed.

**Counters.** Non-terrain old-path peak over each run, every field (bins, voxel, Reyes, forward, deep visibility, RT,
PT):

| Run | Modes | Non-terrain peak | Terrain |
|---|---|---|---|
| Demo fixtures, gltfext, glint, kinds, gltfcoat | deferred VSM, stochastic, path traced (AVBOIT) | 0 | none in these scenes |
| Demo fixtures, deep visibility (`BR_DEMO_CLOD_TRANSPARENCY=0`) + RT reflections | deferred VSM, stochastic | 0 | none |
| SaveLab | stochastic + RT reflections | 0 (no first-work warning) | bin pixels 139,777 then 47,938 per frame; reflection hits about 360,000 per 8 frames |
| SaveLab | path traced | 0: general hits 0 from the first frame | 2.4-3.6 million hits per 7-8 frames |

SaveLab readiness: stochastic 2.1 s after the pipe opened, path traced 1.4 s (first table: 15 hit groups with the
proxy); 0 compiles in either. 18 programs, 4,005 rows live, 1 gap (terrain).

**Images against the off baselines.** `material_image_compare.py`, tile_max on against off / off against off (raster
repeat 2, path traced repeat 1):

| Scene | Deferred VSM | Stochastic | Path traced |
|---|---|---|---|
| fixtures | 0.030 / 0.016 | 0.018 / 0.021 | 0.035 / 0.0018 |
| gltfext | 0.060 / 0.014 | 0.050 / 0.029 | 0.0068 / 0 |
| glint | 0.71 / 0.46 | 0.108 / 0.60 | 0.0071 / 0.0072 |
| kinds | 0.0147 / 0.0119 | 0.0150 / 0.0216 | 0.0002 / 0.0002 |
| gltfcoat | 0.0123 / 0.0110 | 0.0155 / 0.0150 | 0.0024 / 0.0024 |

Mean absolute difference is at the off/off noise everywhere, and luminance ratios within 1e-4. On against off has
always run somewhat above the A/A tolerances (stage 2 measured fixtures deferred 0.021, gltfext 0.030). gltfext's high
tiles are specular highlights (radiance about 7) with equal tile means; glint's are sparkle. The fixtures path traced
tile (y about 688, x 1700-1760, +0.7%) is in the pre-change on capture too. Deferred repeat 1 is an unsettled outlier
(0.147) and is not used.

**Displaced panel: D15** (§7). With program displacement live, the panel showed long rods (3.4% mean against off).
Closed after 14b as not a defect: the check left `objectReyesDisplacementScale` at its default of 500, where 4c2 set 1.
At scale 1 the program path matches the fixed path within noise.

**Gate.** `build.cmd 16 all` with deploy, preprocess exit 0, ctest 174 of 174 passed (`-E "[Hh]air|Vulkan"`, -j16).
`Audit-RendererBoundaries.py` 0 violations; the header inventory is regenerated.

### Stage 14c: the fixed forward, RT and PT consumers and SlabSurface lighting deleted (done 2026-12-11)

After 14b no content row reached these paths, so they are deleted, not ported.

**Forward and deep visibility.** `clodHostShade.hlsli` and `clodHostResolve.hlsli` keep only the program path
(`BR_MATERIALS_FORWARD_PROGRAM`). Every other pipeline that includes them still compiles: a fixed raster bucket's AVBOIT and
deep visibility passes, and the deep visibility resolve. Its resolve evaluates nothing (`ClodHostEvaluateSurface` returns
false; the surface is an empty `ClodNoSurface`), and its shade passes everything and emits nothing. Such a bucket still
holds clusters of rows that are held before their program's bucket is published (14b). Terrain is never forward. The shade
interface no longer lists the old-path counters.

**Ray-traced reflections.** The non-terrain fixed shade pipeline (`CLod.RayTracing.ReflectionShade.PSO`) is gone.
`rayTracedReflectionShade.hlsl` is terrain only (`#error` without `PSO_TERRAIN`). It lights the terrain's tree
(`BrTerrainSurfaceTree`, the tree terrain evaluation stores and the path tracer lights) on the fragment's shading normal as a
`FormSurface` (`FormSurfaceFromTree`, `MATERIALS_FORM_MAX_CLOSURES` 1). Before, it built a one-closure `SlabSurface` and
applied the glint to it; the tree carries the same closure and glint. A content hit with no bin is left unshaded (the
output is cleared by the trace) and still counts as an old-path ray hit.

**Path tracer.** `PathTraceGeneralClosestHit` and its fixed material shade are gone. The general radiance group (instance
contribution 0, the slot `PathTraceProgramGroup` overrides) now runs `PathTraceUnboundClosestHit`, which ends the path and
counts an old-path path hit. `CLodResolvePathHit`, `CLodPathHitFillFragment` and `PathTraceShadeTerrainHit` are terrain only.
`CLodPathHitSurface` loses `materialInputs`, `pathTracingBsdf.hlsli` loses `PathBsdfMaterialTree` and `PathBsdfMakeContext`,
and `pathTracingHit.hlsli` loses the OpenPBR coat and fuzz texture defines.

**SlabSurface lighting.** `slabLighting.hlsli` keeps only what `FormSurface` and the path tracer share:
`SlabLightingFaceView`, `SlabF90FromF0`, `SlabLightingResponse` and the sheen's filtered importance samples
(`SlabSheenPrefilteredRadiance`). Deleted: `BuildSlabLightingSurface`, `BuildSlabMaterialSurface`,
`SlabLightingMaterialFuzz`, `SlabLightingHasCoat`, `SlabLightingApplyGlint`, `SlabLightingFacesLight`,
`SlabLightingTracedClosure`, `EvaluateSlabIBL` and the `SlabSurface` overloads of the light loop's surface interface. The
light loop (`lighting.hlsli`) compiles its surface half under `LIGHTING_FORM_SURFACES` and takes a `FormSurface` only. The
split-sum description moved to `FormSurfaceClosureIBL`. `FillFragmentInfoDirect` (`utilities.hlsli`) is gone; terrain keeps
`FillFragmentInfoFromBase`. The deferred pass's `SLAB_LIGHTING_SINGLE_CLOSURE` had no reader left and is gone.

**Gate (demo fixtures, the 14b build against 14c, same launch settings).** HDR, `material_image_compare.py`; noise is the
same build's other repeat.

| Mode | Repeat 1: mean_abs / tile_max | Repeat 2: mean_abs / tile_max | Noise (14b repeat 1 against 2) | Ratio |
|---|---|---|---|---|
| Deferred VSM, AVBOIT, RT reflections | 0.0039 / 0.017 | 0.0038 / 0.012 | 0.0035 / 0.012 | 1.0000, 0.9999 |
| Stochastic, AVBOIT, RT reflections | 0.0036 / 0.029 | 0.0035 / 0.020 | 0.0036 / 0.017 | 1.0002, 0.9999 |
| Deep visibility, RT reflections | 0.0039 / 0.030 | 0.0038 / 0.013 | (repeats differ by 0.0085 in both builds) | 1.0002, 0.9997 |
| Path traced, 64 spp | 2.1e-6 / 0.0073 | 1.8e-6 / 0.0050 | 2.1e-6 / 0.0073 | 1.0000 |

Every mode's `old_path_peak` stayed empty. 18 rows live, 2 forward, 18 ray hit.

**Terrain (SaveLab census pose, deterministic `frame.capture` with `SARP_FRAME_CAPTURE_LIT`).** One 14b launch, two 14c
launches per mode; whole frame.

| Pair | Stochastic + RT reflections, lit HDR | Upscaled | Path traced, lit HDR | Upscaled |
|---|---|---|---|---|
| 14c against 14b (mean_abs / p99 / ratio) | 0.0176 / 0.443 / 1.0000 | 0.0125 / 0.233 / 0.9993 | 0.331 / 3.91 / 1.0009 | 0.0386 / 0.395 / 1.0004 |
| 14c against 14c (noise) | 0.0178 / 0.446 / 0.9997 | 0.0125 / 0.235 / 1.0003 | 0.335 / 3.96 / 1.0003 | 0.0457 / 0.527 / 1.0006 |

Old-path counters: stochastic, terrain bin pixels 139,777 then 47,938 per frame and terrain reflection hits 449,453 over 9
frames, every content field 0; path traced, general hits 0 and terrain hits 2.4-3.9 million per 7-9 frames. 0 compiled in
all four launches. Path traced readiness was 6.6 s after the pipe on the first launch after the preprocess (the state object
is rebuilt; part 1 measured 5.8 s), 2.1 s for 14b warm. Not checked: terrain reflections in isolation. The frame capture
has no target for the reflection term after its shade, so terrain reflections are compared only as part of the frame, at
noise.

**Build and tests.** `build.cmd 16 all` with deploy; preprocess exit 0. Its one failed compile is the recorded fixed
reflection shade, which the store drops from the manifest ("no longer compiles"). ctest 174 of 174 passed.

### Stage 14d: MaterialInputs and the fixed writer deleted (done 2026-12-11)

After 14c the only reader of `MaterialInputs` was the fixed evaluation writer, whose content bins were dispatched empty
(the 14c demo logged 4-12 "fixed-path variant bins" a frame, SaveLab 7-12). Terrain evaluates its own surface since stage 13.

**Deleted.** Module: `materialInputs.hlsli`, `materialSurfaceWrite.hlsli` (`MaterialWriteSurfaceSample`),
`materialSurfaceTree.hlsli` and `materialGeometry.hlsli` (`materials.geometry.v1`). BasicRenderer:
`host/materials/materials_inputs.hlsli`, `Include/materials/clodMaterialUvs.hlsli` and its forwarder. In the CLod resolve:
`ClodEvaluateMaterial`, `ClodMaterialGeometry` and the non-terrain branches of `clodResolveCommon.hlsli`,
`clodResolveTypes.hlsli` (always `BrTerrainMaterial`), `clodResolveVoxel.hlsli` (`BuildVoxelMaterialInputs`) and
`clodNormalSpreadApply.hlsli`'s `MaterialInputs` overload. `canonicalSurfaceDebug.hlsli` is terrain only. In
`reyesPatchCommon.hlsli` the object height atlas (`OBJECT_SURFACE_SAMPLING_ATLAS_BAKED_HEIGHT`, the UV derivative
estimates, every `ReyesSample*DisplacementOffset` and the object branches of `ReyesApplyGeometricDisplacement3` and
`ReyesEvaluateDisplacedPatchTriangle`); content displaces through its program (4c, 4c2).

**What terrain keeps.** `PSO_TERRAIN`; `clodResolveCommon.hlsli`'s terrain branch (it `#error`s without `PSO_TERRAIN` or
`CLOD_RESOLVE_PATH_HIT`); the host-write pieces, now the module header `materialHostSurfaceWrite.hlsli` (surface targets,
slab table loads, the record pool store, record allocation, surface lighting, identity), which
`materialEvaluation.hlsli` includes before the host's write (`MATERIALS_HOST_SURFACE_WRITE`, BasicRenderer's
`terrainSurfaceWrite.hlsli`). `materialEvaluation.hlsli` is the host-written evaluation only and `#error`s without that
write; `materials_evaluation.hlsli` `#error`s without `PSO_TERRAIN`. The bin key is still the compile-flag slot
(`MaterialCompileTerrain`); 14f replaces it with a terrain key.

**`utilities.hlsli`** no longer includes `materialSurface.hlsli`. It keeps `PerceptualRoughnessToRoughness`;
`FillFragmentInfoFromBase` moved to `terrainMaterial.hlsli` as a terrain-only, opaque-only function.
`materialSurface.hlsli` keeps the IOR helpers, `SlabMaterialBase`, `MakeSlabMaterialBaseFromRow` and
`DefaultOpenPBRMaterialInfo`. Three files that got texture streaming through `materialInputs.hlsli` include
`materialTextureStreaming.hlsli` themselves (`clodHostRayMaterial.hlsli`, `clodRayTracingAlpha.hlsli`,
`terrain_textures.hlsli`), and `canonicalSurfaceDebug.hlsli` includes `materialDebug.hlsli`.

**Dispatch.** `VisitMaterialEvaluationPrograms` visits program bins and terrain's compile-flag bins only, so the
evaluation logs "N program bins, M terrain bins". Static import requests evaluation variants only for terrain flags, and
SARP's preprocessor no longer warms the `MaterialCompileNone` and colour-only content variants.
`PipelineRecipeTests`' selection test now expects that rule.

**Gate (demo fixtures, 14c against 14d, same launch settings).** HDR, `material_image_compare.py`; noise is 14c repeat 1
against repeat 2.

| Mode | Repeat 1: mean_abs / tile_max | Repeat 2: mean_abs / tile_max | Noise | Ratio |
|---|---|---|---|---|
| Deferred VSM, AVBOIT, RT reflections | 0.0038 / 0.012 | 0.0038 / 0.017 | 0.0035 / 0.017 | 1.0001, 0.9999 |
| Stochastic, AVBOIT, RT reflections | 0.0039 / 0.026 | 0.0039 / 0.025 | 0.0036 / 0.044 | 0.9999, 0.9998 |
| Deep visibility, RT reflections | 0.0009 / 0.020 | 0.0007 / 0.032 | (repeats differ by 0.0084) | 0.9999, 1.0000 |
| Path traced, 64 spp | 2.0e-6 / 0.0072 | 1.6e-6 / 0.0022 | 2.1e-6 / 0.0073 | 1.0000 |
| Displaced panel (`objectReyesDisplacementScale` 1) | 0.0065 / 0.026 | | | 0.9999 |

Every mode's `old_path_peak` stayed empty; 18 rows live, 2 forward, 18 ray hit (panel: 1 live). Evaluation steps went from
"6 program bins, 4 fixed-path variant bins" to "6 program bins, 0 terrain bins".

**Terrain (SaveLab census pose, deterministic `frame.capture` with `SARP_FRAME_CAPTURE_LIT`).** One 14d launch per mode
against the 14c baseline launch; the 14c record's noise row applies (stochastic lit 0.0178 / 0.446, path traced lit 0.335
/ 3.96).

| Pair | Stochastic + RT reflections, lit HDR | Upscaled | Path traced, lit HDR | Upscaled |
|---|---|---|---|---|
| 14d against 14c (mean_abs / p99 / ratio) | 0.0177 / 0.443 / 1.0001 | 0.0111 / 0.221 / 0.9999 | 0.330 / 3.91 / 1.0002 | 0.0390 / 0.395 / 0.9995 |

Old-path counters: stochastic, terrain bin pixels 139,777 per frame and terrain reflection hits 25,674 over 4 frames, every
content field 0; path traced, general hits 0 and terrain hits 3.15-3.16 million per 8 frames. Evaluation: 14-21 program
bins and 1 terrain bin (14c: 10-18 program bins and 7-12 fixed-path variant bins). 0 compiled in both launches; readiness
2.2 s (stochastic) and 5.8 s (path traced, first launch after the preprocess) after the pipe.

**Build and tests.** `build.cmd 16 all` with deploy; preprocess exit 0. Its 50 failed compiles are the recorded content
evaluation bundles (`materialEvaluate.hlsl` without `PSO_TERRAIN`), which hit the new `#error` and are dropped from the
manifest ("no longer compiles"). ctest 174 of 174 passed after the selection test update (it failed once before it).

**For 14e/14f: the stub forward pipelines.** The fixed raster buckets' AVBOIT and deep visibility pipelines (the empty
`ClodNoSurface` resolve and shade, 14c) remain. They exist only for rows held before their program's forward bucket is
published (`BrMaterialPrograms.cpp`, the forward hold in `Upload`). Drawing those rows through the proxy's forward bucket
instead does not remove them: nothing guarantees the proxy's bucket is published either, so a held row can still have no
program bucket. Removing the stubs needs the raster passes to skip fixed blend buckets (no pipeline, no draw) while rows
are held, which fits 14f's `DrawWorkloadKey` rework (blend, alpha test and phase).

### Stage 14e: rows and templates (done 2026-12-11)

After 14d nothing evaluated content from the fixed rows: programs read their own records, and terrain reads only the host
fields of `MaterialInfo`. 14e deletes the rows, the template machinery and the lowering that fed them.

**Deleted.** Shaders: `MaterialEvalInfo` and `OpenPBRMaterialInfo` (`structs.hlsli`), `materialTextureResolve.hlsl` with
its root constants and `ResolveMaterialTextureDescriptorsPass`, `Include/materialBindingSpan.hlsli`, the module's
`slabTemplateIds.hlsli`, the eval-descriptor resolve in the texture host and `materials_evaluation.hlsli`'s defaults, and
`MakeSlabMaterialBaseFromRow` / `DefaultOpenPBRMaterialInfo` (terrain uses `MakeSlabMaterialBaseOpenPBRDefaults`). CPU:
`PerMaterialEvalCB`, `PerMaterialOpenPBRCB`, `PerMaterialSlabCB`, `MaterialGpuTypes.h`, `MaterialPrograms.h/.cpp`,
`SlabProgramRegistry.h/.cpp` and its test, `MaterialDescriptionLowering.h/.cpp`, `MaterialSlabRow.h`, `SlabLoweringTests`,
the binding-span allocator, `Materials::Rows`, `ClosureMaterialRowNames`, CLod's `materials.resolve-compact` interface,
`VISUTIL_USE_COMPACT_MATERIAL_EVAL`, the compile flags' template bits (31-33 now free), `PSO_SLAB_TEMPLATE`,
`Material::GetSlabRow`/`SetOpenPBRMaterialDataIndex`/backend stats, the `material.backend` and `slab.report` commands
(`WriteSlabReport`, `SlabReport.cs`) and SARP's `material_backend_*` benchmark output. The store publishes two tables, base
(variant 1) and coverage (variant 6); variants 2-5 are retired.

**`MaterialInfo` is a host row** (80 bytes, `PerMaterialCB` mirrors it): texture flags, height map and UV set, terrain set,
geometric displacement range, OMM identity, source material id, semantic family, surface flags, glint parameters, the
diagnostic reason and the record flags. The CPU keeps the full description as `MaterialData` (`ShaderBuffers.h`), which
`MakePerMaterialCB` packs. The binding entries (coat and fuzz textures) stay on the CPU only: coverage-row texture
resolution, change detection and streaming feedback use them; no GPU table holds them.

**SlabCore.** `ProgramTemplate`, `ClassifyTemplate` and `ProgramInfo::programTemplate` are gone; `AnalyzeProgram` takes no
diagnostics. A compiler tier is acceptable when it fits the closure budget and the albedo error, with no template
requirement, so a `Mix(Layer, Layer)` graph now selects its full tier (the tests check closure counts instead). The storage
header's bits 7-9 are kept and always written 0, so the storage layout does not change.

**Choices.**
- The program pixel's record flags (metal, coat, fuzz, glint: bits 8, 9, 10, 12) come from the host row's `recordFlags`,
  which the store computes from the material's factors (`CaptureMaterialData`), not from program metadata as the row text
  suggested. It is one CPU expression with the same result as the old row fields; moving it to metadata needs no shader
  change.
- Dead, left for later: the texture host's `MaterialsHostEnterMaterialFeedback` and `MaterialsHostRecordMaterialFootprint`
  have no callers, so the per-material footprint feedback the CPU still decodes (`SetMaterialFeedbackTextures`) receives
  nothing from them; programs report footprints per coordinate base (3e).

**Gate (demo, 14d exe against 14e exe, same launch settings).** The 14d runs used a runtime directory whose shaders came from
a worktree at BR 021ee1ef. HDR, `material_image_compare.py`; the 14d record's noise row applies.

| Mode | Capture 1: mean_abs / tile_max / ratio | Capture 2 |
|---|---|---|
| Deferred VSM, AVBOIT, RT reflections | 0.0039 / 0.016 / 1.0001 | 0.0038 / 0.021 / 0.9998 |
| Stochastic, AVBOIT, RT reflections | 0.0038 / 0.018 / 1.0000 | 0.0038 / 0.022 / 1.0000 |
| Deep visibility, RT reflections | 0.0031 / 0.025 / 1.0001 | 0.0029 / 0.018 / 1.0000 |
| Path traced, 64 spp | 1.9e-6 / 0.0066 / 1.0000 | 1.5e-6 / 0.0026 / 1.0000 |
| Displaced panel (`objectReyesDisplacementScale` 1) | 0.0058 / 0.015 / 1.0000 | |

Deep visibility ran with reflections this time (14d's row did not), hence the larger mean. Every mode's `old_path_peak`
stayed empty; 18 rows live, 2 forward, 18 ray hit (panel: 1 live). The first 14e demo launch compiled the demo's shaders
(the preprocess warms SARP's set, not the demo's) and was discarded.

**Terrain (SaveLab census pose, deterministic `frame.capture`, `SARP_FRAME_CAPTURE_LIT`).** One 14d launch per mode (the
deployed 14d host with its `shaders` link pointed at the worktree for the run) against one 14e launch after the preprocess.

| Pair | Stochastic + RT reflections, lit HDR | Upscaled | Path traced, lit HDR | Upscaled |
|---|---|---|---|---|
| 14e against 14d (mean_abs / p99 / ratio) | 0.0182 / 0.453 / 0.9998 | 0.0117 / 0.234 / 1.0013 | 0.330 / 3.90 / 1.0001 | 0.0262 / 0.275 / 0.9999 |

Inside the 14c noise row (stochastic lit 0.0178 / 0.446, path traced lit 0.335 / 3.96). Old-path counters: every content
field 0; terrain bin pixels and terrain hits as in 14d. 0 compiled in both 14e launches. Both hosts log "GetCompletedValue
called with a stale timeline handle" errors (14d too, so not this stage).

**Build and tests.** `build.cmd 16 all` with deploy (one fix: the material readback's table check); preprocess exit 0, NIF
payload and USD manifest caches rebuilt (the converter fingerprint covers `Material.cpp`, `MaterialDescription.h` and
`USDMaterialConversion.cpp`). ctest 172 of 172 passed (174 before; `SlabLoweringTests` and `SlabProgramRegistryTests` are
gone). `renderer-header-inventory.json` regenerated; `generated/BuiltinResources.h` regenerated without
`PerMaterialOpenPBRDataBuffer`.

### Stage 14f: program slots; `MaterialCompileFlags` goes (done 2026-12-11)

After 14e no evaluation read a compile flag: content evaluates in its program's bin and terrain in its own resolve. 14f
deletes the flags and keys every bin by what it evaluates.

**Bins.** `MaterialBinKeys.h` (public, `br::render`) names the keys and `MaterialBinRegistry.h` replaces
`MaterialCompileFlagsSlotRegistry.h`. A program key is bit 63 with the program index, plus a host geometry variant (Reyes
bit 62, voxel bit 61, ray hit bit 60). A terrain key is bit 59, with Reyes. Bits 58 (colour only) and 57 (RVT telemetry) are
evaluation dimensions the renderer adds; they never name a slot. Fixed slots: none 0, terrain 1, terrain Reyes 2, voxel
fallback 3, Reyes fallback 4, programs from 5 (reclaimed and reused as before). Both terrain bins are acquired with the
first terrain material row. The preprocess warms four terrain keys (each with and without colour only). Bins 0, 3 and 4
are never evaluated: a pixel lists there only while its material has no live program, which the old-path counters report.

**Records.** Mesh records (`PerMeshCB`, `PerMeshBuffer`) and CLod palette entries (`CLodMaterialPaletteEntry`, 8 bytes)
are `{materialDataIndex, rasterBucketIndex}`. `ClodHostMaterialBin` reads the material's `MATERIAL_TERRAIN` flag for an
unbound pixel: terrain lists under a terrain bin, anything else under none or the Reyes fallback. The eval-slot plumbing is
gone from `Scene`, `SceneRenderableResidencyService`, scene ingestion, the static import pump, `Mesh` and
`StaticMaterialRequestService`.

**Deleted.** `MaterialEvalVariants.h`, `MaterialCompileFlagsSlotRegistry.h`, `MaterialEvalVariantTests.cpp` (now
`MaterialBinTests.cpp`), the material blocks of `PSOManager::GetShaderDefines` and `GetBlendDesc`, the material `PSO_*`
defines in `pathTracingHit.hlsli`, `canonicalSurfaceDebug.hlsli` and the reflection terrain shade, `Material`'s
compile flags (`SetCompileFlagsID`, `SamplesMultipleUvSets`, `MaterialData.compileFlagsID`), `NifLoader`'s compile flags,
`MaterialCompileFlagsHash`, the forward-lobe raster flags (glint, coat, fuzz, diffuse roughness, emission; bits 4-21 of
`MaterialRasterFlags` are free) with the `CLOD_FORWARD_*` defines, and SARP's `EvaluateStaticMaterialCompileFlagsFromMetadata`
(`AssetBridge`; the row named only that evaluation, so the rest of `AssetBridge` stays). Terrain loses the double-sided
resolve variant, `MATERIAL_EVAL_SINGLE_UV_SET` (no shader read it) and `PSO_CLOD_VERTEX_COLOR` (the page mask covers it).
`PSO_TERRAIN` and the CLod geometry defines stay.

**Workloads.** `DrawWorkloadKey` is `{alphaBlend, alphaTest, renderPhase, clodOnly, skinnedShadowCaster}` (`BlendBits()`
for logs and the recipe). Recipe schema 8 to 9 (`blendBits`). `MaterialRequests` carries `alphaTest`.

**Stub forward buckets.** A raster bucket without a forward program carries the new CLod trait
`CLodRasterBucketTraitNoTransparentSurface` (bit 5). `ClusterRasterizationPass` skips such buckets in AVBOIT occupancy,
AVBOIT, AVBOIT shading and deep visibility: a row held before its program's bucket is published is not drawn transparent
instead of being drawn by a placeholder pipeline. `BrCLodRasterBucketDefines` gives such buckets no forward defines. The
`ClodNoSurface` stub is gone: `clodHostResolve.hlsli` and `clodHostShade.hlsli` require `BR_MATERIALS_FORWARD_PROGRAM`
(`#error`). The deep visibility resolve includes `clodFetch.hlsli` and no longer reads the light grid (it composites nodes
shaded at capture). The preprocess no longer warms fixed transparent raster pipelines.

**Feedback hooks deleted.** `MaterialsHostEnterMaterialFeedback`, `MaterialsHostRecordMaterialFootprint`, the
per-material feedback words and their decode (`SetMaterialFeedbackTextures`, `MaterialFeedbackWord`, `DecodeFootprint`,
`materialReports`) had no caller: streaming is per-UV-set footprint feedback (3e). Texture feedback words stay.

**Gate (demo, `MaterialBaselines.cs`, against the off baselines).** Raster captures without RT reflections (the off set has
none), repeat 2; path traced 64 spp, repeat 1. tile_max 14f against off / off against off:

| Scene | Deferred VSM | Stochastic | Path traced |
|---|---|---|---|
| fixtures | 0.029 / 0.016 | 0.023 / 0.021 | 0.035 / 0.0018 |
| gltfext | 0.074 / 0.014 | 0.041 / 0.029 | 0.0079 / 0 |
| glint | 0.41 / 0.46 | 0.105 / 0.60 | 0.0072 / 0.0072 |
| kinds | 0.0169 / 0.0119 | 0.0200 / 0.0216 | 0.00003 / 0.0002 |
| gltfcoat | 0.0099 / 0.0110 | 0.0198 / 0.0150 | 0.060 / 0.0024 |

Every value is at the 14b row except two, both explained. gltfcoat path traced repeat 1 is one firefly pixel (13.5) in one
tile; repeat 2 is 0.0006. gltfext deferred is the sun glint on the coat over the bumpy base, about 6 pixels at radiance
about 100, 4% apart in both repeats and in stochastic too (14b noted the same highlight). Mean ratios are 0.99986 to 1.0001
in every cell.

Raster against path tracer (T3), mean luminance PT / raster, 14f (off): fixtures 1.08115 (1.08100) deferred, 1.0796
(1.07964) stochastic; gltfext 1.05611 (1.05609), 1.0549 (1.05495); glint 1.1921 (1.19198), 1.18743 (1.18726); kinds 1.05511
(1.0551), 1.05182 (1.05182); gltfcoat 1.04261 (1.04257), 1.04114 (1.04115). Unchanged.

Consumers: AVBOIT forward (fixtures, 2 forward rows) and RT reflections in deferred and stochastic, deep visibility with
reflections, path traced. Every run's `old_path_peak` is empty. Deep visibility in deferred matches AVBOIT (mean_abs 7e-5).
In stochastic it loses its transparent panels: D16, a graph ordering defect not from this stage. Displaced panel
(`objectReyesDisplacementScale` 1): displaced, no rods, 1 row live. The demo still compiles its own programs on first use
(2-4 per scene, 26 for the panel's Reyes set): the preprocess warms SARP's set, not the demo's (as in 14e).

**Terrain and T4 (SaveLab census pose, radius 20, after the preprocess).**
- Stochastic with RT reflections. Ready 2.1 s after the pipe opened. 0 compiled (218 store hits). 14 programs, 3,817 rows,
  1 gap (terrain). Old-path content counters 0, with no first-work warning. Terrain bin pixels 602,579 per frame, and
  reflection terrain hits about 1.19 million per 8 frames.
- Path traced. Ready 6.1 s after the pipe opened. 0 compiled. General hits 0; terrain hits about 2.77 million per 8 frames.
- Timings (statistical profiler). `EvaluateMaterialGroupsPass` 1.064 ms [1.053, 1.074], against 1.004 to 1.22 ms over
  stages 4d to 5d (P1). `PathTracePass` 9.25 ms [9.19, 9.31].
- Terrain bin pixels are larger than 14b-14e's 139,777 because the terrain count now covers all terrain pixels. Program bin
  pixels (736,327) plus terrain (602,579) equal the visibility buffer's covered pixels (1,338,506). The old count summed
  only the active compile-flag slots with the terrain bit, which left out about 460,000 terrain pixels. The image is
  unchanged in kind, and the evaluation time is in range.

The path traced launch re-preprocessed 14 store records whose dependency `materialTextureStreaming.hlsli` changed. It
compiled nothing: all 14 were absorbed as unchanged artifacts. The preprocess's warm-up does not touch those records (the
path tracer's program hit groups), so the first path traced launch after a shader edit pays the preprocessing. This
probably accounts for the longer readiness.

**Build and tests.** `build.cmd 16 all` with deploy (first build clean). Preprocess exit 0: the import converter
fingerprint covers `Material.cpp` and recipe schema 9 rejects old recipes, so the caches rebuilt; the shader store showed 790
compiled, 0 failed. ctest (`-E "[Hh]air|Vulkan"`, -j16, 172 tests): `BasicTelemetryTests` and
`OpenRenderGraphCopyQueueUploadTests` failed under the parallel preprocess load and passed when rerun.
`RendererBuildInputAudit` fails only because the four new files are untracked. `Audit-RendererBoundaries.py` reports 0
violations, and `renderer-header-inventory.json` is regenerated.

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

## 7. Open defects

| # | Defect | Stage | Notes |
|---|---|---|---|
| D1 | Host geometry variants (Reyes patch, voxel) are built on demand: classification sets a demand word, the table reads it back and builds the bin at first sight. A frame can wait on that compile in effect (pixels use the fixed path until it lands). | Fixed in stage 5b (§5) | Voxel variants are made at bind: CLod notes the material rows of static meshes with voxel pages, and the program table builds the variant when such a row binds. The preprocess compiles the voxel variant of every two-sided program. `GeometryVariantDemand` and its readback are gone. Left: rows of non-static meshes are not noted (their voxels take the fixed bin), and a Reyes variant exists only for displacing programs. |
| D2 | Demo launches landed in one of two lighting states (3.58% apart). | Fixed in stage DT (§5) | It was D4: state B launches had failed a graph build and rolled back to DLSS Ray Reconstruction with stochastic lighting off. |
| D3 | Some demo launches drew no model (`instances=0`). | Fixed in stage DT (§5) | It was D4: only launches with a failed graph build showed it; the scene's graph never attached. |
| D4 | Graph builds failed on alias placement ("overlapping unordered lifetimes", size 34078720), about half the launches with `BR_DEMO_TERRAIN_RVT=1`. | Fixed in stage DT (§5) | Cause: a staged build's frame placement packed resources over legacy-interop textures the running graphs still held (noted after the S epoch placed them). ORG `Keeping` now holds such pins' bytes. 0 failed builds in 60+ launches since. |
| D5 | The CLod work graph's Reyes path does not compile: with `clodWorkGraphReyesVisibility` on, `workGraphCulling.hlsl` fails (`splitDiceOutputCounts` index 4 out of bounds; `DecodeSkinnedPosition` called with 7 of 9 arguments). With the compute software raster, the work graph backend draws no Reyes at all. Predates 4c2. | Fixed after stage 6c (2026-12-11) | `WG_ReyesRaster` clamps the stage index to the 4 counters. It reads the cluster's assembly transform index and the mesh metadata, as `reyesPatchRaster.hlsl` does, and passes them to the skinned decodes. The deep-visibility Reyes raster had the same 7-argument calls; it is fixed the same way. It also had a root-constant collision: the node buffer overwrote the transform index slot (12), so the transforms now have their own slot (15). Checked by offline DXC only: the work graph library (Reyes on and off, voxels, VSM) and the deep-visibility raster (tiny-triangle fallback on and off) compile with 0 errors. The old sources reproduce the errors. Not checked live: the work graph backend cannot build a graph at all (D9), and the demo recipe has Reyes off (D10). |
| D6 | A dispatch change is warmed only on the second preprocess: the first launch after the change records the pass lines, and the next preprocess compiles them. Until then the new dispatch compiles in the background (the old one serves). | Fixed in stage 5b (§5) | The second displacing program was the other normal decode of the same description. The preprocess now compiles both decodes, so its displacement set holds both programs and one preprocess writes the dispatch the runtime uses (0 store compiles on the next launches). |
| P1 | Programs-on material evaluation costs more than programs off on SaveLab: `EvaluateMaterialGroupsPass` 1.143 and 1.149 ms on, 1.072 and 1.050 ms off (statistical profiler, stage 4d), +0.07-0.1 ms (6-9%), consistently. Triplanar is not the cause (skip switch 1.127 and 1.150 ms). Stage 4f: 1.138 and 1.161 on, 1.037 and 1.047 off at the census pose; 1.363 on, 1.236 off at the terrain pose (+0.10-0.13 ms, 9-11%). Frame time does not move (timeline median 11.26-11.44 on, 11.15-11.34 off; 11.09 both at the terrain pose): evaluation overlaps graphics work. Stage 5a (census pose, three launches each): 1.041, 1.064, 1.073 off; 1.177, 1.187, 1.223 on (+0.10-0.18 ms, 10-17%). | Closed in OP6.5 (attributed) | Stage 5d: 1.175 ms on, 1.004 off; 34 steps on, 9 with pixels. 25 empty steps cost 0.046 ms (about 1.8 µs each; test switch `BR_TEST_SKIP_EMPTY_BINS`, 1.129 ms). The other 0.125 ms is the programs' own per-pixel cost. Coalescing does not help on SaveLab (no family mates with pixels). Removing the empty steps needs a GPU-side step list or fewer registered bins. OP6.5: an empty bin's step now has a command count of 0 (the evaluation's `ExecuteIndirect` takes its bin's pixel count as the count buffer, capped at one command), so the command processor skips its dispatch; the step's pipeline bind stays. SaveLab, three interleaved pre/post runs (pre without the count buffer): post 1.041, 1.031; 1.081, 1.078; 1.102, 1.072 ms against pre 1.058, 1.077; 1.006, 1.069; 1.075, 1.087 (means 1.068 against 1.062): no gain above the launch spread. A zero-count `ExecuteIndirect` still binds the step's pipeline and constants and reads its count, so most of the 1.8 µs per step stays; 20 to 22 steps, of which about 9 have pixels. `BR_MATERIAL_PROGRAMS` is gone, so there is no programs-off launch to compare; against the last off measurements (1.004 ms stage 5d, 1.037-1.072 at 4d to 5a) programs-on is within or near the off launches' spread. Attributed: about 0.02 ms to the empty steps' binds (a GPU-side step list, which binds only bins with pixels, would remove them), the rest to the programs' own per-pixel cost (5d). |
| P2 | The triplanar graph generates about 600 lines per texture (4,693 lines for 7 slots). | Fixed in stage 5d (§5), one codegen gap left | Stage 4f: the density was a parameter per call, which kept the slots' coordinates apart. Shared now: the SaveLab triplanar program went from 1,408 to 955 lines, cellnoise calls 36 to 18; weights, tap coordinates and hashes are computed once for all slots. Left: each file keeps its own plane and tap branches with equal conditions; fusing them is a generic codegen change for stage 5's maximal programs. Stage 5d fused them (generator 10): 7 slots 108 to 36 branches, 2,806 to 2,374 lines; the SaveLab program 883 lines. Left: a lazy side that reaches another lazy conditional emits its nodes before the outer branch. Compile time is the host kernel's, not the program's: a lone program compile took 6.3 s at runtime; demo and preprocess compiles 7.7-14.2 s wall in parallel. Other programs are 165-331 lines. |
| P3 | A lone program compile takes about 6.3 s at runtime (stage 4f), and the host kernel dominates it, not the program (programs are 165-955 lines). It bounds cold binds and preprocess time. | Partly done in stage 5b (§5) | Embedded debug info was a third of each host kernel compile (DXC alone: 3.57-3.73 s with it, 2.37-2.40 s without). Program bins now compile without it (`BR_SHADER_OMIT_DEBUG_INFO`; `BR_PROGRAM_SHADER_DEBUG_INFO=1` keeps it). Validation costs nothing measurable. Not done: shared precompiled host parts (needs DXIL libraries and linking). OP5c.4 (Materials_Overhaul_Plan.md §17): a lone program bin compiles in 2.8 s without debug info, and DXC's own profile puts 2.5% of it in the frontend, so a smaller include set is not worth doing; the rest is the always-inline inliner (1.6 s, mostly the fitted kernel) and loop unrolling (0.55 s). |
| D7 | Two-sided foliage: programs and the fixed path write opposite normals on back faces. SaveLab census pose (stage 5a): 21,012 pixels (1.6%) with median normal dot -0.999; pine and driftwood branches, a merged cliff part. Roughness, specular-AO and emissive are equal. It is most of the lit difference outside triplanar (1.07% against 0.15% noise). | Fixed in stage 5b (§5) | The fixed path was right: a two-sided back face shades with the normal facing the viewer. The program resolve now flips it too (`materials_program_pixel.hlsli`). Opposite normals outside triplanar: 21,012 pixels to 397. The two rock tables were triplanar: the pick report named palette slot 0, not the slot the pixel used (it now prints `resolved material:`). |
| A1 | General asynchronous pipeline replacement. Today a variant switch either rebuilds the graph (settings, stage 5b) or has its own code. | Future, not scheduled | One mechanism: a variant key per consumer, the old pipeline serves while the new one builds, switching grouped so one frame never mixes old and new. First users: 4c2's `CLodDisplacementVariants` switching, ray-tracing state objects (`MakeRayTracingPipeline`, synchronous), work graphs, and `PipelineState::Bound()` waits for undeclared pipelines. |
| A2 | A forward bucket service separate from the program table. Today the program table acquires, publishes and retires forward buckets. | Future, not scheduled | Noted in stage 6b. |
| A3 | A coverage-only kernel for AVBOIT occupancy and capture. Today all three passes run the full kernel. | Done in OP6.3d (2026-12-12) | Noted in stage 6b. Occupancy and capture need only C and U. OP6.3d: `MaterialsEvaluateThroughputKernel` (C and U of the surface slice, no form, fit or feedback) through CLod's `ClodHostEvaluateThroughput` (clod.material.resolve, an opaque `ClodHostThroughput` and `ClodHostThroughputThrough`). DXIL of the demo's blended programs' capture and occupancy shaders: -72% and -77% for the noise programs, -28% and -29% for the textured one, unchanged for constant programs (DXC had already dropped most of the shading). Measured times (`materials_gate.py cost`, avboit case, the fixture's sheet filling the view): capture 0.040/0.042 ms post against 0.040/0.045 pre, occupancy 0.066/0.066 against 0.064/0.066: no measurable change at this size. Images unchanged (coverage-program-avboit, post against a pre reference: mean 0.22%, launch noise). A first version that made Q in the host, ahead of CLod's early return, slowed capture by 0.003 ms (DXC no longer saw a gray Q stay gray): the host hands back C and U and CLod makes Q after the return. |
| A4 | Profile the program shade pass: it costs about 2.4 times the fixed path (stage 6). | Future, not scheduled | Noted in stage 6b. Stage 6 put the cost in the fetch and kernel, not the lighting. Stage 6c follow-up: a skinned fetch costs +0.21 ms on the tiger, since it skins three vertices per pixel. |
| A5 | Bucket forward programs by program shape, so programs of one shape share a pipeline. | Future, not scheduled | Noted in stage 6b. |
| A6 | AVBOIT draws no Reyes patches and no voxels. Blended Reyes patches leave bucket compaction, and the voxel branch is global, so neither reaches the AVBOIT passes. Displaced blended programs are not forward-eligible. | Future, not scheduled | Found in stage 6c. Not a regression: AVBOIT never drew them, before or after 6c. Needs hardware raster paths for both in `CLodAlphaVariant`; the Reyes raster shaders are all compute. Reyes raster work already carries its bucket index. |
| M1 | The normal-form material model is not reciprocal: swapping the light and view directions changes the result. Measured in stage 8 (`MaterialsSurfaceGpuTests.sampling`, CPU model): 0.36 relative difference with fuzz, 0.046 without. The GPU matches the CPU model (0.0006), so the model itself is the cause. | Fixed 2026-12-15 (OP9.1 the sheen, OP9.3b the GGX compensation) | Path tracer estimates are biased where the asymmetry is large (fuzz layers first). Find which terms break symmetry (fuzz layering and albedo-scaled transmission are the first suspects), then make the reciprocity check a gate with a limit instead of a report. **OP9.1, per term (CPU `NormalFormModel`, the test's measure: max \|f(l, v) - f(v, l)\| / (max f + 0.02)):** layering and covers are reciprocal (a Lambertian under a fuzz, a coat, a veil: 0; transmission enters as tau(l) tau(v)). Two terms are not: the fuzz sheen itself (the LTC lobe R(mu_v) D_v(l) / mu_l, 0.22) and the Slab BSDF's GGX multiple-scattering compensation (Turquin's factor 1 + F0 (1 - E(mu_v)) / E(mu_v), at the view only: 0.0017 for a dielectric, 0.077 for a metal at roughness 0.3, 0.32 at 0.8, 0.56 at 1). **Fixed: the sheen.** The fuzz closure evaluates (f(l, v) + f(v, l)) / 2 (`SlabKinds.cpp` `FuzzClosureKindModel`, `slabClosureFuzz.hlsli`); its albedo is A = (R + X) / 2, X the LTC lobe's albedo with light and view swapped, tabulated in the fuzz table's w (the cosine-weighted averages, equal to R's by reciprocity, moved to one more row; `BuildFuzzTable`, 64 x 32 quadrature per entry at startup, a few ms); the fuzz cover transmits 1 - A, the fit merges fuzz on A(1); sampling stays the LTC of v (unbiased: `SlabKindGenericTests`' albedo check). **Residual: the compensation.** A reciprocal compensation that keeps the furnace (Kulla and Conty's 2017 lobe, (1 - E(l)) (1 - E(v)) / (pi (1 - E_avg)) with the Fresnel average) changes every rough metal's directional albedo, so SaveLab and every metal scene (§11.5 OP9.1's T3 expected neither); a symmetric Turquin (sqrt(c(l) c(v))) breaks the furnace (+32% at a rough metal's grazing view). Owner decision. **The limits:** `SlabKindGenericTests` holds every kind alone and under every cover to 1e-3 (worst 4e-16), and the Slab kind and TEST_VEIL (its BSDF) to the compensation's 0.2 (worst 0.186, the metal example); `MaterialsSurfaceGpuTests.sampling` holds the lighting of surfaces without a metal (F0 at most 0.1; fuzz included) to 0.02 on the device (worst 0.0156, a rough dielectric's compensation, the model's own), and the GPU beyond the model to 0.03 as before (0.0006). **Fixed (OP9.3b): the compensation.** Kulla and Conty's lobe replaces Turquin's factor on the CPU model, the closure HLSL and the reference (plan §17 OP9.3b). `SlabKindGenericTests` holds every kind, Slab and TEST_VEIL included, to 1e-3 (worst 1.65e-15); `MaterialsSurfaceGpuTests.sampling` includes metals and holds the device's lighting to 1e-3 (worst 3.85e-7), the GPU beyond the model to 0.03 (2.04e-7). |
| C1 | A normal run logs thousands of "DXN GetCompletedValue called with a stale timeline handle" errors (seen in stage DT). Not chased. | Later cleanup | The flood hides real errors in the log. Find the caller that keeps a retired timeline handle. |
| C2 | `SlabComposeGpuTests` fails on the hardware GPU without the debug layer: device removed (0x887a0005) at a fence or buffer wait, every run since stage 10's ctest. It passes on WARP and with the debug layer. | Fixed as C7 (2026-12-11) | Checked after stage 10: the test compiles `tests/data/slab_compose_test.hlsl`, which includes only `slabTemplates.hlsli`, `slabTemplateIds.hlsli`, `slabCompose.hlsli`, `slabTables.hlsli` and `slab_gpu_test_count.hlsli`. None includes `structs.hlsli` or another stage 10 file, and none of the test's sources changed since stage 8 (SlabCore only gained `MaterialCoverage.cpp`, which the test does not call). So the stage 9 binary is the same program; it was not rebuilt. Two more hardware runs failed in 0.4 s after the tables step, one with `BR_GPU_TESTS_GUARD=1` (not an input overrun). `SlabGpuTests`, `SlabSurfaceGpuTests` and `SlabKindGenericGpuTests` pass on the same device. `SlabGpuTests` also runs batches on several threads, so concurrency alone does not explain it. It passed in the stage 11 ctest, so it is intermittent. Next: serialize the hardware dispatches once to see whether it passes, then DRED for the faulting batch. |
| C3 | Masked surfaces lost light by their alpha. The library weighted the surface by its coverage for Mask as for Blend, so a pixel that passed the alpha test was dimmed by alpha (grass by its texel alpha; a floor of 1/1024 hid the zero case). | Fixed in stage 6b (§5) | Mask now keeps coverage as its own output, which the alpha test reads, and the surface has C = 1. Only Blend weights closures by C. `kOpenPBRSurfaceVersion` 6. Grass's resolve reads its real cutoff per instance; the floor is gone. |
| C4 | Composition made an overlaid blended surface opaque: `MaterialsComposeOverlay` set coverage to 1 and dropped `occupied` (audit finding 3). | Fixed in stage 6b (§5) | Composition now carries C and U by slabCompose's rules: Mix lerps both; Layer takes C = Ct + Cb (1 - Ct) and U = Ut (1 - Cb) + Ub (1 - Ct) + Ut Ub. `MaterialsSurfaceGpuTests.compose` checks 8 cases. |
| C5 | Forward shading pipelines compiled at first use: a host flag change (IBL, clustered, SSR) requested a new shading pipeline, and the bucket fell back to the fixed path until it was built (audit finding 9). | Fixed in stage 6b (§5) | Each forward bucket requests all 8 shading flag sets at its first commit, from `BrSwitchableHostPipelineFlagSets`. The preprocess compiles the same list. |
| D8 | One preprocess run (after the stage 9 build) failed with "mesh preprocessing artifact failed: bad function call", before the program step. The rerun passed. Not seen in the stage 10 preprocess. Seen again in stage 11: the first preprocess after a shader-changing build, at the mesh artifact wait just after the grass shaders. The rerun passed. Both times it was the first preprocess after a build. | Fixed 2026-12-17 (base fix 2; same cause as D122) | **Fixed (base fix 2, D122):** the empty `std::function` was a producer read from a freed producer table. `PreprocessGraph::Register` adds producers while the graph runs (`apps/Preprocessor/Main.cpp` registers NifPayload, ReyesFinalize and GrassRenderCell after the grass shaders, beside running mesh artifacts), which is where every occurrence sat. Not reproduced in the preprocessor itself; the ORG test reproduces the mechanism. |
| C6 | `BasicTelemetryTests` crashes with 0xc0000409 (fail-fast, for example an invalid parameter or a stack buffer check) under `ctest -j16`: twice in a row (stage 6b and its follow-up). It passed alone. | Open, not investigated | Repeatable under load. First seen in stage 6b; stage 12 ran ctest at -j8 without it. Not touched by the materials stages. |
| C7 | `SlabComposeGpuTests` fails with device removed (0x887a0005) on the hardware GPU, alone or in the suite, at stage 13 and with its changes stashed. The other GPU tests pass. | Fixed after stage 6c (2026-12-11) | Same defect as C2. Not a shader fault. The test runs its 7 batches on 7 threads, and each `RunOnGpu` call made its own compute queue. With three or more queues submitting at once, the device was removed before any submit returned. DRED showed no page fault and no unfinished breadcrumb, and the system log had no driver event. Each batch alone passed, and so did any pair. The debug layer, serialized submits and one shared queue also passed. Never releasing the queues still failed, so queue teardown is not the cause. Likely a driver fault (RTX 5070 Laptop). Fix: `SlabGpuHarness.h` submits every call to one compute queue per process (`TestQueue`); lists still record in parallel. Results: 5 of 5 standalone runs pass, WARP passes, and ctest passes 174 of 174. Before the fix it failed every run. It had passed in the stage 11 and 12 suites. A likely reason is the GPU-test DXIL cache: with every compile cached, all batches reach their submits at the same moment. |
| D9 | The CLod work graph culling backend (`clodCullingBackend` 0) failed the graph build that follows a change to the work graph ("Replacement lost a required descriptor snapshot"), for example turning `clodWorkGraphReyesVisibility` on. | Fixed after stage 6c (2026-12-11) | The work graph's scratch buffer (its backing memory) is a plain buffer with no descriptor views, but the pass declared it with a default UAV view. A recompiled graph sizes a new scratch, and the replacement check found no view for it. The pass now declares the scratch with no view (`WorkGraphCullingPass.cpp`); the graph takes it by address. ORG's error now names the slot, the pass and what is missing. After the fix, with work graph culling, software raster mode 2 and work graph Reyes visibility, all builds attach and the capture succeeds. D5 checked live: the work graph Reyes path builds and runs without errors and matches the compute backend (0.18% mean, the noise level). The displaced panel shows no displacement in either backend, or with programs off, so this check does not prove the Reyes geometry. |
| D10 | Demo with Reyes on and without `BR_DEMO_TERRAIN_RVT=1`: the graph build fails with "No resource provider registered for key: Terrain::RvtInfo". | Fixed after stage 6c (2026-12-11) | The terrain displacement interface (`clod.material.displacement.terrain`) listed the RVT's resources unconditionally. They are now optional (`terrain::SamplingInterfaceResources`), and the samplers name them as optional slots (`terrainRvtCommon.hlsli`, `terrainCommon.hlsli`), so they bind as absent. CLod's interface declarer had no graph to check optional resources against, so it always left them out. ORG's pass builder gains `HasResource`, and the declarer checks the builder's graph when it has no other. Displaced panel with Reyes, RVT off against RVT on: 0.19% mean, 0.01% of pixels over 5%; no failed build. The first RVT-off launch waited 27 s on an on-demand compile of the Reyes variant (the demo is not preprocessed). |
| D11 | The displaced test panel (`displaced_panel.usda`, `BR_TEST_REYES_ANY_HEIGHT=1`) showed no displacement in any configuration after 4c2. | Fixed after stage 6c (2026-12-11) | Not a displacement regression. The switch changes what the USD import resolves (the height map becomes the object Reyes atlas), and the CLod cache stores the resolved materials: a hit never opens the source. A launch without the switch had written the panel's entry, so later launches with it got a material with no height (program `p_dd51…`: no height role, no displacement case, dispatch over 0 programs). A copy of the scene under a new name displaced at once through its program (17% mean against the flat panel, 66% of pixels over 5%; 4c2 measured 22.9% on against off). Fix: the switch is part of the USD cache identities (`TestReyesAnyHeightIdentitySuffix`, `Material.h`; three identities in `USDGeometryExtractor.cpp`). After it, the original path misses once, then displaces: equal to the fresh copy within 0.5%. |
| D12 | A displaced panel diced flat for seconds after its displacement went live, and readiness did not wait for it. | Fixed before 14a (2026-12-11) | Not a missing texture. The height map was resident at its bootstrap mip (1x1 of 256), and the dicer read that average, so the panel moved but stayed flat. Streaming loads finer mips only after a footprint reaches it. Two causes. (1) The program table's first footprint readback after the variant went live waited 4.5 s for its answer: one request at a time, retried only after 240 commits (the after-graph capture of a graph that a rebuild replaced; C9). The demand and pixel count readbacks waited with it. (2) Readiness counted only texture reloads, and nothing is pending between a texture's bootstrap and its first footprint. Fix: the three readbacks are asked again after 16 commits (an answer takes 3 or 4). Readiness counts demand not yet resident (`MaterialTextureStreamingReadinessStats::pendingDemandTextureCount`, added to `pendingTextureReloads`, which the demo sampler, `WaitUntilStable` and SARP's readiness read): live program rows whose streamed textures have had no footprint yet (`BrMaterialProgramTable::AwaitingFootprintRows`), textures a footprint since the last policy tick asks more of, and textures on screen short of their wanted window. Client speed, measured: footprint to request at the next tick (about 0.1 s), resident one tick later (0.25 s); live to resident about 0.6 s in all. Readiness now settles after that: a capture at stable matches one 700 frames later (0.47%, launch noise), where it was 14.6% apart before. The 0.6 s of flat dicing after a program goes live remains, see D13. |
| C8 | `OpenRenderGraphCopyQueueUploadTests` fails intermittently: `WaitTicket(ticket, Submitted)` (`CopyQueueUploadServiceTests.cpp`:119). | Open, not investigated | Seen 2026-12-11: once in a full ctest at -j8 and once in 4 runs alone. It passed in the earlier suites that day. Not touched by the materials stages. |
| C9 | An after-graph readback capture (`ReadbackCaptureService::RequestReadbackCaptureAfterGraph`) asked for just before a graph rebuild can wait seconds for its answer, and then answers with old contents. | Open, not investigated | Seen once in four launches of the displaced panel (D12): the program table's three requests made at model-ready were answered together 4.5 s later, when the next request was. The likely cause is a submission on the client of a graph that the rebuild replaced. Callers that need prompt answers retry; the program table does after 16 commits. CS4: a warning now names every answer slower than 500 ms (W10); in a full default demo set all of them were D130 (behind a capture's file writes), none at a rebuild. |
| D13 | A displaced surface dices from its height's bootstrap mip for about 0.6 s after its program goes live, until the first footprint loads the window. | Fixed in 14a (2026-12-11) | Visible as a pop when displaced content appears. Fix: when a row with displacement binds and when it goes live, the program table reports the textures of its displacement slice's roles at the finest footprint (`BrMaterialProgramTable::ReportDisplacementTextures`). The roles come from the program's static slice metadata, so no texture is special-cased. The readback's footprints take over at the next ticks, and the window comes down after streaming's 5 s downgrade wait. Measured on the displaced panel: the height's mip 0 is resident 0.43 s before the row goes live, where it arrived 0.6 s after before. |
| D14 | Every frame graph rebuild in deep visibility failed: "Publication snapshot shape disagrees with admission" for the head pointer texture in `DeepVisibilityResolvePass`. Mode changes and the first capture both rebuild, so deep visibility could not be switched or captured. | Fixed in 14b (2026-12-11) | It was there before 14b (checked with the port reverted). The pass rebound a recreated head pointer texture in place (`RebindsConcreteResources`), and the texture a graph build makes for itself had no admitted layout. The pass now declares it again, as the capture raster does. |
| D15 | The displaced test panel (`displaced_panel.usda`, `BR_TEST_REYES_ANY_HEIGHT=1`) showed long rods once its program displacement went live: 3.4% mean difference against the off baseline. | Closed, not a defect (2026-12-11) | A test setup error. The 14b check did not set `objectReyesDisplacementScale`, so it ran at the renderer default of 500 (Skyrim units; 4c2's gate set 1). At 500 the panel's [0, 0.25] range lifts it by up to 125 units, out of view. Only corners whose height is 0 (bumps.png has texels at exactly 0) stay on the plane, and they draw as rods between the plane and the lifted surface. The fixed atlas path does the same: a temporary build with the fixed path forced for content showed identical rods (0.16% relative against the program path). The earlier claim that the value is clamped to the range was wrong: `EvaluateDisplacement` returns `mix(min, max, saturate(h))`, and dropping values outside [min, max] changed nothing. At scale 1, whole-frame HDR in 4c2's metrics (relative abs difference, luminance ratio, pixels over 5%): program against program (noise) 0.60%, 0.9999, 0.07%; program against fixed 0.64% and 0.69%, 1.0000, 0.18-0.21%; program against flat (Reyes off) 22.55%, 0.9838, 65.7%. 4c2 measured 22.88% and 65.4% for that last pair. The surface is visibly displaced, with no rods. |
| D16 | Deep visibility in stochastic lighting dropped its transparent surfaces: `CLodAlpha::DeepVisibilityResolvePass` was scheduled before `DeferredShadingPass` in the stochastic graph (one batch with the stochastic passes), and deferred shading then wrote the HDR target over the composite. Deferred VSM ordered deferred shading first and was correct. AVBOIT was correct in both. | Fixed after 14f (2026-12-11) | Not from the cutover. The off baselines cannot date it: all are AVBOIT (`clodTransparencyMode` 1). By code history it predates OP5: the transparent composite insert point and stochastic's `Before("DeferredShadingPass")` placement date from 2026-12-06/07 and are unchanged since. Its only anchors were optional passes (SSR, its composite, the skybox) that some graphs place after deferred shading, and the stochastic graph has none of them. Fix: `BrTransparentCompositeInsertPoint` (`BrOitBindings.cpp`) declares `DeferredShadingPass` as a predecessor (`AlsoAfterIfPresent`), for the deep visibility resolve and the AVBOIT composite alike. Gate (demo fixtures, no reflections): stochastic deep visibility against stochastic AVBOIT, mean_abs 0.0038, tile_max 0.057, ratio 1.0000, with the panels present (0.87 before). Deferred deep visibility against AVBOIT: 0.011 tile_max, ratio 0.99987. AVBOIT against the off baselines is unchanged from 14f: deferred 0.030, stochastic 0.018. The stochastic batch now runs `DeferredShadingPass` before the resolve. ctest 172 of 172. |
| D17 | Demo frames stopped completing after a graph rebuild: once in the OP6b.1 gate (2026-12-11), the first launch after a build, `MaterialBaselines.cs` sheets/furnace/EXACT. Build 1 had waited 12.8 s for 245 pipelines; build 2 (the scene's) attached and the next frame never completed: graphics queue (slot 0) submitted 702, completed 647; compute (slot 1) submitted 740, completed 682; no device removal. The log had no per-queue wait detail, and the process was stopped. | Open, not reproduced | OP6b.1 changed exactly this point, so it was chased: 8 more launches of the post-stage exe (one cold, with the same 12.9 s pipeline wait; each with 6 graph builds) did not hang, and neither did 2 pre-stage launches. A per-build log showed the AVBOIT kept state is one object for the whole launch: the fit state and depth bounds keep the same resources (ids 471, 472) in every build after the first, so nothing is freed or replaced at a rebuild; the pre-stage code also shared them across rebuilds. An earlier demo stall with the same symptom (`WaitForFrame` timing out, frame target 1014, completed 1013) was seen on 2026-12-05 in a ray-traced capture, before OP6b, cause not found. Since this record, `Renderer::WaitForFrame` calls `rhi::dx12::DumpTimelineHistories` on its fifth timeout: every timeline's recent signals and waits, and, with `BASICRHI_DX12_SUBMIT_LOG=1`, each queue's last 64 submissions with the waits not reached marked. Run demo gates with that variable set, so the next stall shows what each queue waits on. |
| D18 | The path tracer's closest hit did not compile for a program with per-instance (`instance.*`) records: `materials_program_host.hlsli` named `ClodFetchStableSceneId` in its per-instance lookup, which `clodFetch.hlsli` compiles only with the vis key entry points (not with `CLOD_RESOLVE_PATH_HIT`). Seen in `ProgramGrowth.cs` (instance.tint), OP6b.2c1 gate: "use of undeclared identifier 'ClodFetchStableSceneId'". | Fixed after OP6b.2c1 (2026-12-11) | **At runtime** the closest hit compiled on a background shader worker when the program appeared (`PathTracePrograms::Select`), failed (warning "has no hit group"; the store then remembers the failure for those sources), and the program never joined the state object: ray generation sent its rows to the proxy's hit group, so path-traced per-instance materials showed the proxy's approximation, without their instance values. **Preprocess:** SARP's content has no per-instance programs, so nothing was dropped there (114 closest hits, 38 programs times 3 path tracer libraries), but a failure would only have been a warning, and an evaluation shader failure was not caught. **Fix:** the host reads the stable scene id from the instance transform row that every fetch fills (vis keys and path hits; the same value as before). The preprocess now counts every derived shader that does not compile (evaluation shader, geometry, ray hit and proxy variants, forward pipelines, path tracer closest hits; `ContentMaterialPrograms::derivedFailures`, logged as errors) and SARP's preprocessor fails on any. The runtime's "has no hit group" is an error. `ProgramInstance.cs` gains `PROGRAM_INSTANCE_MODE=pathtraced` and `ProgramGrowth.cs` `PROGRAM_GROWTH_MODE=pathtraced` with `PROGRAM_GROWTH_CAPTURE`. **Gate:** both pass path traced (64 spp) with no shader failure. ProgramInstance path traced: tints through instance records match the constant programs (left 0 against 1 tile_max 0.035, 4 against 3 0.011; the right half differs only on the right sphere's inner edge, which reflects the left sphere's changed colour, 0.46); sphere chroma path traced (0.376, 0.311, 0.313) and (0.297, 0.322, 0.382) against raster (0.360, 0.315, 0.324) and (0.297, 0.322, 0.381). ProgramGrowth's settled scene: 313 saturated tiles, chroma path traced against raster median 0.011, red-green chroma correlation 0.994. SARP after one preprocess (0 compiled, 0 derived failures, 114 closest hits): 0 shader compiles in two SaveLab launches. |
| D19 | Path traced accumulation mixed samples of a program's old per-instance or dynamic values into the new image: two launches of `ProgramInstance.cs` in path traced mode (64 spp) differed by tile_max 0.16 to 0.26 on the steps that change an instance tint (step 0, before any change, matched exactly). | Fixed in OP6b.2c2 (2026-12-11) | The path tracer restarts accumulation when what its samples see changes (BF-30): a hash of the RT scene, texture residency, environment, lights, the shader table and the published `Materials`, `TextureImages` and `Terrain` fragments. Since OP6b.2b the program table's rows and its instance and dynamic value records are module publications (the `Modules` fragment), which the hash did not include, so a tint posted after a restart was not one: the first samples of the run kept the old tint, as many as the post's latency in frames. Fix: `PathTracePass.h` hashes the `Modules` fragment's revision too. A module post that changes no version posts no root, so the revision moves only with real changes (after c2, footprint resets post none). Gate: two launches of `ProgramInstance.cs` path traced are byte-identical on all five steps; `ProgramGrowth.cs` path traced and `MaterialBaselines.cs` path traced (64 spp, tile_max 0.0026 against the D18 exe) pass. |
| D20 | Intermittent graph errors in the demo's Hair passes, not from materials. (a) `ResizeSurface.cs`, OP6b.5 gate, 1 of 2 post launches (0 of 1 pre): "GraphHost: epoch 1's graph failed to place its transients at its attach (build 2); it runs nothing until it is built again: Alias placement has overlapping unordered lifetimes: offset 136314880 size 17039360 (pass slots 1 ClearVisibilityBufferPass, 93 EvaluateMaterialGroupsPass, 94 Hair::Resolve, 95 Hair::Probe) and offset 136314880 size 17039360 (pass slots 53 CLodOpaque::LinearDepthCopyPass2, 94 Hair::Resolve, 95 Hair::Probe)"; the scenario gets no result. (b) `ProgramDynamic.cs`, OP6b.5 reference run at the OP6b.4 commit, once: "Replacement lost a required descriptor snapshot: slot 3 read by pass 'Hair::Select' (no views); why it was built: pipeline recipe replaced, resolution: setting upscalingMode"; the replacement fails and the old graph renders on, so that launch's captures differ from a clean launch by about 12% mean (the dynamic reference was retaken from a clean launch). | Open: the hair session's or ORG's | Both name Hair passes in a graph the demo builds at start or on a resize; OP6b.5 changes no transient and no Hair pass. Two transients with overlapping lifetimes at one offset is an aliasing placement fault (ORG). The gate harness fails the scenario when either appears, as a new error. |
| D21 | Opacity micromaps are missing for meshes whose runtime material's coverage is not the one the preprocessor bakes for the model: SaveLab r20 path traced, 10 non-merged containers (snow pine logs and stumps, `reachtree02`, two stable wall parts) ask for an identity the bake never wrote (for example `treepineforestlog02snow`'s container: baked `27e79ca2`, asked `0e4dc6a5`). They were not asked for before OP6.2: their coverage has a UV transform, and a transformed coverage had no micromaps at all. Merged containers (`sarp-merged`, 673 of the 683 misses) are the older open item of SARP's docs/path_tracing.md. | Open, found in OP6.2 | Not a wrong answer: a missing file leaves the alpha test to any-hit, as before. Likely the placement's material (a texture set swap or snow variant applied at runtime) is not the model's own material the bake loads. Find what differs (trace one container's material in both) and bake the runtime's material too. |
| D22 | A SaveLab launch whose CLod raster pixel shaders fail to compile never finishes loading, and nothing says so: OP6.3a gate (2026-12-12), pre launch 1. Two pipelines failed at 4 s (`visibilityOutput.hlsl` and `VirtualShadowOutput.hlsl`, "use of undeclared identifier 'ClodHostRasterCoverage'"); static import then stopped at 647 of 44934 placements (import queue 16231, `wait_shader=430`) for 2 h 49 min while frames kept completing (so not D17); readiness stayed false and the harness waited on `profile.run`, which had no timeout. | Cause found (harness); the no-escalation part open | The pre side mixed trees: `materials_gate.py` swapped only `shaders` and `MaterialsShaders` for the pre bundle, so the pre host compiled the stage's new CLod shaders (`CLodShaders`, staged by the build) against HEAD's host headers. The harness now swaps every staged module shader tree (`MODULE_TREES`; `pre-snapshot --git-head` takes each from its own repository's HEAD), bounds every launch to 90 s of wall time (`LAUNCH_TIMEOUT`), stops the launch's processes by pid (exe, and anything whose command line names its pipe, config or script) and fails it with its last log lines. Open: groups waiting on a pipeline that failed to compile wait forever; a failed raster pipeline should fail its groups (or readiness) loudly. Same field as the open radius-20 stall signature (`wait_shader=1`, load-stall notes of 2026-11-03), which may be the same mechanism. |
| D23 | The SARP host crashed (0xC0000005) when asked to shut down during load: OP6.3a harness check (2026-12-12), the pre bundle's host (the OP6.2b commit), a `shutdown` sent over the control pipe 10 s after launch while pipeline builds were in flight (`BR.Pipeline.Build`, `EvaluateMaterialGroupCS` variants). The crash report's stack is unsymbolized (`SARPRendererHost_gatepre` offsets from `sarp_register_render_contributor`; the in-process dumps were 0 bytes). | Open, seen once | Not chased (the gate no longer shuts a launch down before it is ready unless it timed out). A normal SaveLab launch shuts down after its profile; this needs a shutdown before readiness. |
| D24 | The demo with `SARP_RT_PRIMARY=1` (ray traced primary visibility) in `MaterialBaselines.cs`' coverage scene fails its graph builds after the scenario's first setting change: "No resource provider registered for key: Builtin::RayTracing::Tlas" (epoch 1, "pipeline recipe replaced"), and the scenario stops at its mode check. The same with the pre bundle (the OP6.3b commit), so not from OP6.3c. | Open, found 2026-12-12 (OP6.3c1) | Not chased. The gate's `coverage-program-rays` scenario leaves ray traced primary visibility out; CLod's `rayTracedVisibility.hlsl` with the coverage dispatch is checked by an offline compile only. |
| D25 | One demo launch of `coverage-program` (OP6.3c2's build) failed the graph build the coverage dispatch asked for: "host epoch 1's graph: Buffer resource 'Builtin::Material::TextureStreamingFeedbackBuffer' is not materialized". The attached graphs kept rendering without the dispatch, and the scenario ran to the launch's time limit. The harness's retry and the next launch were clean, and the same rebuild ran clean in every OP6.3c1 launch. | Open, seen once (2026-12-12) | Not chased. A rebuild during the scenario's first frames (the program binds) is the trigger. If it recurs, check which pass's graph declares the feedback buffer without its producer in that build. |
| D26 | `material.program` binding a program whose alpha mode differs from the material's keeps the material's raster path and coverage: `programmable_blend.mtlx` (blend) bound to `masked_card.glb` (glTF MASK) drew opaque in the deferred passes, its weight-0 region black, and the path tracer still tested the glTF's checker mask (OP6.3d, 2026-12-12). Bound to the BLEND sheet `glass_red.glb` it draws in AVBOIT as it should. | Open | The alpha mode picks the raster bucket and the coverage row when the material is described; a program bind that changes it should re-describe the row. Only the demo's rebind command reaches this today: content programs keep their material's alpha mode. The gate's `coverage-program-avboit` scenario binds to the BLEND sheet. |
| D27 | The demo's class 3 coverage captures raced the coverage buckets: `coverage-program`'s reference, retaken in OP6.3c2, showed the card's glTF checker (the row test before the program's coverage bucket goes live), so OP6.3d's gate failed it against captures that correctly showed the dissolve (raster mean 5%, depth and slab header differing). `WaitUntilStable` does not wait for the bucket. | Fixed in OP6.3d (2026-12-12) | `material.programs` reports `coverage_live_rows` (`MaterialProgramStats::coverageLiveRows`); `MaterialBaselines.cs` with `SLAB_COVERAGE_LIVE=1` waits after the bind until it is nonzero (7 to 8 frames in the gate's launches), which the gate's class 3 scenarios and its cost step set. The three class 3 references were retaken; a rerun passes (raster mean 0.21-0.26%). |
| D28 | Setting `clodDisableReyesRasterization` while path traced was lost when raster came back: the observer edited the path-traced recipe, raster restored its own recipe from before path tracing, and the setting was put back to that recipe's value. The demo starts path traced, so a scenario that turned Reyes on at the start never had Reyes passes in raster (OP6.4's displacement scenario: no displacing pass, no Reyes resolve bindings). The same defect as BF-5 for `enableShadows`. | Fixed in OP6.4 (2026-12-12) | The observer (`RendererSettings.cpp`) edits the raster recipe waiting for raster to come back while path traced, as `enableShadows` and `enableStochasticLighting` do. |
| D29 | The Reyes visibility buffer is not deterministic between launches of one exe at depth ties: in the `displacement` scenario one pixel per capture keeps a neighbouring micro-triangle's normal (normal-roughness differs at that pixel, depth byte-identical), at a pixel that varies between launches (two post launches of OP6.4's build differed at (1373, 648); against the pre reference at (1374, 496)). | Open, found 2026-12-12 (OP6.4) | Not chased. Likely the dicing order (atomic patch and micro-triangle allocation) feeding the visibility payload's tie-break. The gate tolerates it (W20). |
| D30 | A runtime dispatch change still compiles on demand: a displacing or class 3 program the preprocess did not see (content outside the static scene the preprocess walks, a scripted bind) grows the displacement or coverage dispatch at runtime, and every displacing pass's or ray pass's pipeline compiles with the new dispatch in the background while the old one serves (the rows wait). For SaveLab's content OP6.4 removes it: its two displacing programs have equal slices, so the preprocess's set has one case and the runtime never grows it (post launches: dispatch over 1 program, 0 compiles). The OP6.4 gate's pre launch that compiled `ReyesPatchRasterCS` was the harness's (W12), not this. | Open (2026-12-12, OP6.5) | The dispatch is a switch over the set, so any new case needs new pipelines. A dispatch over every case content can make cannot be enumerated; the way out is a dispatch that does not change with the set (a callable or a work graph node per case, or a fixed table of slots the passes index), or a preprocess that walks every content source the runtime binds. CS3d: after a change to the materials shaders and a demo preprocess (0 gaps), the first `displacement` and `displacement-rays` launches compiled `ReyesPatchRasterCS` and `ReyesPatchVirtualShadowRasterCS` on demand (`no_record`, twice each, about 10 s; run 20261217_084725), and the next launches compiled nothing (run 20261217_091515): the variant is apparently missing from the demo preprocess's known usage, and stays hidden while the shaders do not change (not investigated). |
| D31 | Once in the OP6.5 gate (`displacement-rays`, post) the demo's shutdown logged `DeviceManager Cleanup: 7 live buffers were not destroyed before allocator cleanup`: the CLod page pool's page table and six streaming and pinned slabs were still tracked after the ORG retirement drain. The rerun was clean, and no other launch in OP6 logged it. | Open (2026-12-12, OP6.5) | Shutdown only; the frames rendered and the captures matched. Probably an ordering race between the page pool's release and the device manager's cleanup; nothing in OP6.5 touches the page pool. |
| D32 | With terrain as a program, the terrain pose's material evaluation was slower (LS5 tracks it): SaveLab terrain pose, interleaved launches, `EvaluateMaterialGroupsPass` pre 1.276 ms, post 1.576 ms (+23.6%). | Fixed (2026-12-12, OP7.2) | Cause: the program bin's pixel resolve (`materials_program_pixel.hlsli`) read the pixel's identity record (the stable scene id, the material row's source id, family, flags and diagnostic: about 8 words) before the evaluation and held it across the program's sampling, where the terrain's register peak is; the old terrain resolve read it after its sampling. The resolve now keeps the two indices the record is read from (`MaterialsHostSurfaceIdentity`) and the identity hook reads the record after the surface write: terrain pose 1.558 to 1.305 ms in one step. Measured on the way: compiling the debug views out of the colour variant (`kMaterialProgramHostDebugViews`) about 0.04 ms; one instance slot per terrain value shared by the three nodes (so the shared terrain evaluation's key folds) 1.576 to 1.558 ms. After, pre,post,pre,post: terrain pose pre 1.316, 1.274 ms, post 1.311, 1.315 ms; census pose pre 1.131, 1.144 ms, post 1.143, 1.140 ms; both within the pre launches' spread. |
| D33 | The demo's path traced terrain scenario (`terrain-pt`) died in frame 1 of one launch: `GraphHost: epoch 1's graph failed to place its transients ... Alias placement has overlapping unordered lifetimes ... ClearVisibilityBufferPass`. D4's signature, on OP7.2's code (the launch that took the stage's reference); the retry ran. | Open (OP7.3) | Seen once in about twenty launches of the scenario. Not the terrain's: the pass is the visibility clear. Treat as a gate flake (one retry) until it has a repro. |
| D34 | SARP's `frame.capture` failed on every launch: `the render graph has no resource materials.surface.record-pool`. The record pool became a store family in OP6b.3 and the capture's target list still named it as a graph resource, so no SaveLab gate since then could look at an image, and none reported it. | Fixed (2026-12-14, OP7.3) | `apps/RendererHost/FrameCapture.cpp` leaves out a target the graph does not hold (it still needs the visibility buffer). The pre side's host of OP7.3 could not capture, so that stage has no SaveLab image from before its change (W35). |
| D35 | Demo `terrain-rays` on a cold shader store: one launch (18 compiles) captured a `materials.surface.record-offset` plane that differs from the reference in both steps, with every other surface plane equal; the next launch (0 compiles) matched. | Fixed (OP9.7) | The scenario's wait covers the programs going live, not the reflection hit variants compiled behind them. The preprocess compiles them for SARP, and since OP9.7 the demo's (`BasicRenderer.exe --preprocess`, the gate's `demo-preprocess` step): the demo set runs with 0 compiles. A capture should wait for the compile queue to drain (as SARP's stable does). |
| D36 | The terrain program's Reyes variants take 40-68 s to compile on a cold store (the dicing passes 14 s after OP7.3's change, the evaluation variants the rest), longer than `Terrain.cs` waits for its programs (40 s): demo `terrain-displacement` fails its first launch on a cold store ("the terrain and sphere programs did not go live") and passes the next. | Fixed (OP9.7) | The demo's preprocess compiles them (OP9.7: the terrain programs are in its set; `terrain-displacement` 0 compiled). SARP is unaffected (the preprocess compiles them: 0 compiles in the gate). The time is the terrain node's code in a Reyes variant (three corner evaluations inlined). Worth a look with the terrain's compile time in OP7.4, which adds an overlay source over it. |
| D37 | The gate's demo step did not retry a scenario that failed on a cold shader store when the scenario failed before the renderer logged its store summary: `run_demo` read the compile count only from that line, so it was unknown and the cold retry did not fire. OP7.3's gate failed `dynamic` ("2 pending" after 6.7 s while four program bins compiled after a CLod include changed) and `growth` this way. | Fixed (2026-12-14, OP7.3) | `materials_gate.py` `run_demo` falls back to the count of the launch's "compiled in" lines. Rerun on the final demo exe: `dynamic` and `growth` pass. |
| D38 | SaveLab's program count varies between launches of one build (15, 16 or 18 at the terrain pose, the census pose 15 or 16), on the pre side (OP7.2's exe) as on the post: the materials with an asset texture override (`#tes-texture-override` in the material name) convert to different programs in different launches (in one launch `Material_81c633e80b74#tes-texture-override` is `p_85d008fc4e2dc423`, in another `p_8cbbcd7b57ddf787`, and a third program `p_bb5b028ebe5b8a22` appears in a launch with 18). Rows, objects and picks are unaffected and nothing compiles (the preprocess has every variant). | Open (found 2026-12-14, OP7.3) | Not the stage's: OP7.2's exe does it. Probably which texture an override resolves to depends on load order when the material converts. Chase with the texture override's resolution logged per material. |
| D39 | The gate's demo step still missed a cold launch when the store's summary line came before a later compile: `run_demo` took the summary's count (0) and ignored the "compiled in" lines after it (OP7.4: the path tracer's library rebuilt for the compose variants 17-57 s after the summary, the launch timed out, no retry). | Fixed (2026-12-14, OP7.4) | `run_demo` takes the larger of the summary's count and the launch's "compiled in" lines. |
| D40 | A composed pixel's record overran its 32-record block when the source's normal differed from the program's: `ComposeOverlay` (`SlabFit.cpp`) kept the source's closure bases, which numbered from 0 like the program's, so the overlay plan sized the record without the extra normal the kernel writes for the source's own normal. The kernel wrote one word past the bin's record words, into the next block: garbage 8x4-pixel blocks in raster wherever a pixel composed at a weight between 0 and 1 (the terrain source's band, whose normal is the terrain's). Latent since OP7.1 for the plane source with the sample's normal over a normal-mapped program. | Fixed (2026-12-14, OP7.4) | The source's bases are numbered after the program's, so every overlay plan counts the source normal's basis words (a bound: the encoder writes it only when the normals differ). |
| D41 | The statistical profiler never starts in a scene with `demo.terrain`: its readiness waits on `scene_task_in_flight=1`, which stays set, so `TerrainBlend.cs` with `TB_PROFILE=1` (the gate's `terrain-blend` cost case) times out in every experiment ("timed out waiting for stable readiness", 0 samples). The scenarios' own `WaitUntilStable` does not read that flag and settles. | Fixed (2026-12-14, OP7.5) | Not the terrain: a race in the readiness check. The demo schedules the frame's scene update task in `Update`, and the sampler checks readiness right after `Render`; in a scene whose `Render` takes less CPU time than the task (about 0.05 ms here), the check sees the task the frame has just scheduled, nearly every frame. `scene_task_in_flight` now reports a backlog: the previous frame's task still running when the next frame schedules its own (`Renderer::m_sceneTaskBacklogged`). The readiness log line also reports the last task's queue and run times. `terrain-blend` now settles in about 0.5 s; its first measurement: `EvaluateMaterialGroupsPass` 6.525 ms (none) and 9.745 ms (blend), one post launch. |
| D42 | SaveLab `terrain-pt` judged a post launch's `record-offset` plane beyond the capture rule (76% of pixels differ, reference noise 17%) while its records matched: the plane holds allocation offsets, whose order varies with the record pool's atomics. Seen once in two post launches of OP7.4's gate. | Open (found 2026-12-14, OP7.4) | Judge `record-offset` by the records it points to (the harness already reports "records match"), not by the offsets' share. |
| D43 | `PathTrace` in the demo's `blend` cost case costs 8.46 ms with the terrain source registered (after W45's fix) against 8.13 ms without it (`blend-noterrain`), though since W45's fix the card's compose variant holds `demo.ground` only and the terrain source is in no dispatch the path tracer runs. Not explained: the path tracer library and its hit groups were not compared between the two launches. | Open (found 2026-12-14, OP7.5) | Compare the path tracer's library (hit groups, their defines and register counts) between `blend` and `blend-noterrain`; OP7.6's R3 deletes the compose variants and with them most of the candidates. |
| D44 | SaveLab `terrain-rays` judged both post launches of OP7.5's gate beyond the capture rule on `lit-hdr` (mean_rel 3.2% against the reference's 1.0% noise; `upscaled-hdr` 0.9% against 0.15%) while every surface plane matched the reference. The launches are bimodal: summed absolute lit-HDR difference, pre2 and the reference's two captures lie within 4.3% of each other, while pre1 (OP7.4's host), post1 and post2 each lie about 13.5% from every other capture, the reference included. So a pre launch is as far from the reference as the post ones; the pose's reflections or their temporal state settle in one of two states per launch. | Fixed 2026-12-14 (OP7.6b), remainder in D50 | Found: `frame.capture` with `SARP_FRAME_CAPTURE_LIT` adds copy sites, which rebuilds the graph and restarts the stochastic denoiser's history, so a capture taken at once caught a history of a few frames (D49). The gate now takes a prime capture after the profile and picks, then the judged one at a fixed frame (`SAVELAB_CAPTURE_FRAME` 1500; past it, the next multiple of 500, judged against the frame-to-frame floor 1.5%), the references retaken at that frame; float RGBA targets are judged on RGB only (`CAPTURE_RGB_ONLY`), and `upscaled-hdr` is reported, not judged (D48). Reference noise after the fix (lit-hdr RGB, a against b): terrain 1.83%, terrain-pt 0.37%; terrain-rays stays bimodal (D50). |
| D45 | The SARP preprocess failed once in OP7.5's gate with "mesh preprocessing artifact failed: bad function call" (`apps/Preprocessor/Main.cpp`, a mesh artifact's outcome; an empty `std::function` was called), after the grass and recorded shaders finished; the rerun on the same build passed (241 s, 38 programs, 0 gaps). The same gate's full-build failed twice on a locked output (the scripting DLL's obj, then `MaterialOwnershipGuardTests.exe`: "being used by another process") and passed on the third try with no process of the build tree running. | Fixed 2026-12-17 (base fix 2; same cause as D122) | **Fixed (base fix 2, D122):** the empty `std::function` was a producer read from a freed producer table. `PreprocessGraph::Register` adds producers while the graph runs (`apps/Preprocessor/Main.cpp` registers NifPayload, ReyesFinalize and GrassRenderCell after the grass shaders, beside running mesh artifacts), which is where every occurrence sat. Not reproduced in the preprocessor itself; the ORG test reproduces the mechanism. |
| D46 | `MaterialsSurfaceGpuTests.compose` fails: "the average albedo is above its bound by 0.0627 (over_budget.mtlx M_over_budget fuzz MixOver high w=0.5)" against a 0.02 limit. | Open (found 2026-12-14, OP7.6a) | Not from OP7.6a as far as read: the test's shaders (`tests/data/`'s compose fixtures, `surfaceCompose.hlsli`, `surfaceFit.hlsli`) and SlabCore's fit are unchanged (SlabCore's diff deletes the `kOverlayPlan*` generation only). Rerun on OP7.5's tree to confirm it predates the stage; then find which merge of the over-budget fixture's MixOver plan raises the albedo (a `Merge` bound, the study's "accept compose-after-fit" question). Checked 2026-12-14: the GPU's result equals the CPU's (interior within 0.000284), so the plan's CPU result exceeds the bound; the fixture list (31 fitted programs, the same order), `over_budget.mtlx`, SlabFit, the test's compose code and its overlay sources are unchanged since OP7.4, yet OP7.5's gate recorded 176/176. Not explained; bisect with a HEAD worktree build of `MaterialsSurfaceGpuTests` alone. **Fixed 2026-12-14 (OP7.6b):** an OP7.5 build of the test (OP7.5's test sources in a worktree) fails the same way (0.0627), so OP7.6a did not cause it. The excess is the over_budget fuzz MixOver plan's cover moves (`sink 7,9 sink 7,10` then four merges): Sink and Fold are not average-preserving by design (Materials_Fit.md §6: sink +0.142, folds up to +0.31), and the 0.02 bound was written for merges. The test now holds merge-only plans to 0.02 (worst 5.55e-17) and plans with a cover move to the fit's own bound 0.11 (worst 0.0627; W67). Why OP7.5's gate passed stays unexplained (D51). Owner 2026-12-14: the bound split accepted. |
| D48 | SaveLab's `upscaled-hdr` capture differs between launches of one build at the same frame far beyond its lit image (terrain 5.7%, terrain-pt 15.1%, terrain-rays 18.6% RGB mean difference between the two reference launches): the upscaler's output looks frozen at a per-launch state. | Open (found 2026-12-14, OP7.6b) | Reported, not judged, by the gate (`CAPTURE_REPORTED`). Not investigated (DLSS state is not cheap to read): look at the upscaler's history reset and its jitter phase at the capture frame. |
| D49 | The stochastic denoiser's first frame after a history restart is about 6% dark (lit HDR mean 0.1041 against 0.1109 settled, SaveLab terrain). | Open (found 2026-12-14, OP7.6b) | Not diagnosed (`Plugins/StochasticLighting`, the denoise pass's history weight on a restart). The gate avoids it by capturing late (D44). |
| D50 | SaveLab `terrain-rays` stays bimodal between launches at a fixed frame: lit-hdr RGB 20.1% and normal-roughness 42.9% between the two reference launches, the reflection hit count about 2x apart (939017 against 478515), the visibility target different too. | Open (found 2026-12-14, OP7.6b; D44's remainder) | The RVT's residency (and the terrain's normals and the rays' hits with it) differs per launch. Judge the pose by timing per Mhit and surface planes until the RVT state at capture is pinned (a residency wait before the capture). Late in OP7.6b's session the `terrain` pose showed it too: 2 of 9 post launches (consecutive) had the whole terrain's normal-roughness different (658k pixels above 0.05 against the reference pair's 131k; lit HDR mean 12.6-19.9%), base colour and every object identical, the second of them the first's retry; the next launch was good. Likely terrain texture or RVT normal residency under the session's VRAM pressure (memory: some sessions run slower); not reproduced on demand. |
| D51 | OP7.5's gate recorded `MaterialsSurfaceGpuTests` 176/176, though its build of `.compose` fails D46's bound with unchanged inputs. | Open (found 2026-12-14, OP7.6b) | Unexplained; possibly the run filtered or retried the test. Check the OP7.5 gate's ctest log if kept. |
| D52 | The push's depth resolve, first written in the identity hook as a test of the record's `material.materialFlags` before the record's loads (`materials_program_pixel.hlsli`), cost +20% `EvaluateMaterialGroupsPass` at SaveLab's terrain pose with the push off (1.49-1.55 ms against the stage start's 1.23-1.25; census +10%). | Fixed 2026-12-14 (OP7.6b) | Found by the stage gate; the LinearDepthMap UAV declaration was ruled out (no change), the hook removed measured 1.243 ms. Now `BrResolvePushedDepth` runs after the record write, behind the uniform `ClodFrame().depthOffset > 0` test, reading the row's flags itself: 1.240 ms. The mechanism was not inspected (likely the record's loads hoisted across the evaluation, as D32). |
| D53 | `OpenRenderGraphExternalResourceTests` failed once in the stage gate's ctest under -j16 (8.65 s), and passed alone (0.69 s). | Open (found 2026-12-14, OP7.6b) | A flake under load, like `BasicTelemetryTests`; untouched by the stage. Its output was not kept (ctest's LastTest.log was overwritten). |
| D54 | Demo `displacement`'s deferred_vsm captures differed from the reference (HDR mean 1.96%, base colour differs) in the stage gate's launch, the first after the preprocess (31 compiles); the retry passed (4 compiles, surfaces identical except Reyes ties). | Open (found 2026-12-14, OP7.6b) | Likely terrain RVT or Reyes state captured while pipelines were still compiling. Known flake: one retry. CS1b found the likely cause: D100. |
| D55 | Layout 8 renames `RecordHeader::glint` to `extensions` (bit 19 now means "some closure carries an extension"), and `BasicRenderer/src/Diagnostics/Renderer/CLodPixelPick.cpp:128` still reads `header.glint`: the BasicRenderer library does not compile, so every target that links it (MaterialBinTests, MaterialDescriptionGraphTests, MaterialOwnershipGuardTests, MaterialBindingSpanTests, the GPU tests, the demo and the host) does not build. | Fixed 2026-12-15 (OP8.1, by the step agent: `pick.slabGlint = header.extensions;`) | One line: `pick.slabGlint = header.extensions;` (or a renamed pick field). Outside OP8.1a's scope (Plugins/Materials only), so left for the coordinator or OP8.1b. |
| D56 | The GPU fit's fold (`MaterialsFitFoldCover`, `surfaceFit.hlsli`) made a registered closure kind in a top a Dielectric cover of its interface, while the CPU (`FoldCover`, since OP8.1a) takes the kind's cover role (`MakeClosureCover`): a TEST_VEIL top over a Slab folded to other parameters (0.998 against `ApplyFitPlan`). | Fixed 2026-12-15 (OP8.1b) | Found by `MaterialsSurfaceGpuTests.registered`. Under `SLAB_REGISTERED_CLOSURE_KIND_COUNT > 0` the fold takes `MaterialsLeafCover`'s cover when it is not a Dielectric one; without registered kinds the shader is unchanged. |
| D57 | `RegisteredKindSchema` (`MaterialGraph.cpp`) refused a registered closure kind with more than 4 record floats ("more than 4 record floats"), and the description lowering (`MaterialDescriptionGraph.cpp`) fell back for one, though layout 8 gives a kind a 32-byte record and the program carries 8 record floats (`record`, `record1`): a 32-byte kind could take at most 4 parameters (TEST_VEIL took one, in word 4). Found by EXTERNAL_TWO_TONE (6 floats) registering. | Fixed 2026-12-15 (OP8.1c) | Both compare with the kind's `RecordWords()`. |
| D58 | The Fuzz cover over a white Lambertian base exceeds the furnace: `SlabSurfaceModel::DirectionalAlbedo` is 1.017 at mu_v 1 (SlabKindGenericTests' layered furnace, tolerance 1e-3) for EXTERNAL_TWO_TONE with A = B = 1 (exactly Lambertian, albedo 1) under the FUZZ cover's examples, and 1.013 for a kind whose red albedo is 1 at normal incidence. No built-in example has a diffuse albedo of 1, so the test never met it. | Fixed 2026-12-15 (OP9.1) | The Fuzz cover's interreflection or transfer at a white base; the kind's examples keep channels at 0.95 (W86). **Cause (OP9.1): not the model.** The layered BSDF of a white Lambertian under a white fuzz (roughness 0.3) integrates to 0.99886 at mu_v 1 (quadrature of `SlabSurfaceModel::Evaluate`); 1.017 is `SlabSurfaceModel::DirectionalAlbedo`, a closed form that averages each cover's transfer over a 3 x 3 set of directions per lobe, which misses the Fuzz cover's grazing reflectance. Other point sets (rank-1 lattices) brought the overshoot to 0.0074 but not to 1e-3, and one that fixed the fuzz broke the dielectric cover (17%). The renderer's lighting does not use this closed form (the form path and the split sum have their own transfer). **Fix (test):** the layered furnace judges the BSDF's integral (stratified sampling of the surface's own lobe mixture, 256 x 256 per lobe), worst 0; the closed form is bounded against that integral on its own (0.05; worst 0.041, the Slab metal example under the Fuzz cover at mu_v 1, after OP9.1's reciprocal sheen; W101). W86's white case is back. |
| D59 | The gate harness's pre side (`scripts/materials_gate.py`, `MODULE_TREES`) swapped the module shader trees but not `MaterialsKinds/` (the registered-kinds dispatch stub, staged beside them) or `ExampleKindsShaders/`. With layout 8 the post stub no longer matched the pre shaders, so every pre SaveLab launch and every pre cost launch failed to compile (`SlabExtensionClosureFromBase`, `SlabRegisteredVariantKindModulation` undeclared; run 20261215_021736). Earlier stages never changed the stub, so it went unseen. | Fixed 2026-12-15 (OP8.1) | Both trees are in `MODULE_TREES`; the existing pre bundle was given HEAD's copies by hand (its manifest notes it). The same run also judged SaveLab's slab-header plane against the references word by word: `check_savelab_capture` and the demo's `compare_trees` now accept a plane whose words differ only in the layout version (bits 0-3). |
| D60 | SaveLab logs "Static scene cut has owned groups but no selectable pages" in some launches of either side (run 20261215_030948: census pre2, terrain-rays pre2, terrain post2), and the harness fails a post launch when no pre launch of the same pose logged it. A first-run terrain post launch also captured 55% of base colour off the reference with "Static scene publication remains in flight" logged (run 20261215_021736), and matched on every other launch. Static streaming state, not materials. OP8.2's gate (run 20261215_043104): the cut message in terrain-rays pre1 (judged run-wide, W87), and "Static scene publication remains in flight" in one terrain-rays post launch and no pre launch, which the strict rule (only the cut message is known) fails. | Open (found 2026-12-15, OP8.1 gate) | Not judged as OP8.1's. Since OP8.2 the harness judges it run-wide (W87). |
| D61 | Two models whose materials are equal in content, loaded in the same frame (the providers scenario's first fixtures, mask_sphere and a twin with the same clay material), intermittently log `[error] AsyncStateGraph: artifact ... failed: material-row reservation commit failed`, after "Material row refused (StaleSource)". MaterialManager's first-use reservation path bumps the row's source revision and applies directly, while the older row artifact for the same content reaches its acceptance (`MaterialStateArtifacts.cpp`), which throws on the stale source. Seen in 2 of 3 providers launches (runs 20261215_052914, 20261215_053141), not in kind-mix nor without the example module's fixtures. The rows render correctly; only the error is logged. Pre-existing in the material store, not OP8.3 code. | Fixed (2026-12-15, OP8.4) | The newest source revision wins: `MaterialManager::ApplyMaterialRowArtifact` retires a row artifact whose source revision is older than the one the row already applied (counter `SARP.Material.RowApplySuperseded`, `superseded` in `DescribeSnapshotCommit`), quietly, and dirties the material again (`RedirtyMaterial`), so a flush compares its current content with the applied row and submits a row only where they differ. W96 closed: the twin has the same clay again. |
| D62 | Two demo launches of OP8.3's full smoke (run 20261215_060655) failed at frame 2, right after the first graph attach, in scenarios that do not load the example module: `instance-pt` ("UpscalingPass failed to record: PixelBuffer 'Primary Camera HDR Color Target' is unmaterialized", then a failed prepared submission, a timeline monotonicity violation and a fatal exception) and `terrain-blend-cs` (13708 "DX12 GetCompletedValue called with a stale timeline handle (index=42, gen=1)"). Both passed when run again (run 20261215_062746). Graph host and submission state at startup, not materials. | Open (found 2026-12-15, OP8.3 gate) | Not judged as OP8.3's: intermittent, in launches whose code OP8.3 does not change. Catch it with a repeat loop of `instance-pt` and a DRED capture. |
| D63 | One SaveLab terrain-pose launch of OP8.4's gate (run 20261215_073159, `terrain-post1`, the first post launch of that pose after the preprocess) captured terrain surfaces far from the reference: normal-roughness mean_rel 19.6% (noise 2.3%), lit HDR 12.7% (noise 1.8%), all of it on terrain pixels in the near field (family 2: normals differ by about 0.15 per channel, roughness equal, base colour on 35% of pixels slightly); `EvaluateMaterialGroupsPass` +3.6% in the same launch; 17 programs and 3814 rows against 15 and 3813. The next three launches of the same build matched: terrain pose post (run 20261215_073758: normal-roughness 0.26%, lit 0.38%, timing +1.4%) and the grass pose's pre and post (run 20261215_073629: terrain normal-roughness mean abs(d) 0.003 between them and against the reference). The terrain program's generated text is unchanged but for its names (generator 15), and the program counts vary between launches of either side (the grass pose's pre launch had 20 programs and 3814 rows, with matching terrain). | Fixed 2026-12-15 (found OP8.4; recurred in OP8.5) | Not reproduced. Looks like a terrain evaluation input not settled at the capture (the RVT's normal pages, or a texture's residency) rather than a program change; watch the terrain pose in the next gates. **OP8.5 (run 20261215_082911, pre,post,pre,post on six poses):** two of the four post launches of the terrain-family captured poses were wrong, `terrain-post1` (lit HDR mean_rel 18.6% against noise 1.8%, normal-roughness 28.2% against 2.3%) and `terrain-grass-post2` (lit 23.3% against 0.16%, normal-roughness 50.3% against 0.08%, base colour on 54% of pixels), while `terrain-post2`, `terrain-grass-post1`, all four pre launches and every `terrain-pt` and `terrain-rays` launch matched. Both bad captures differ on about 55% of the frame, all of it terrain (no background pixel at this pose), with roughness equal: terrain normals move to another direction (mean (0.04, 0.64, -0.02) to (0.03, 0.93, -0.12) in one, (-0.68, 0.13, 0.69) in the other), and in `terrain-grass-post2` the base colour reads 0. Every row was live with 0 on the proxy and 0 compiled in each launch, so it is not a binding or compile state. OP8.5's change is inert in SaveLab (SARP makes no scripted bind; no launch logged one), and the pre exe is OP8.4's, so the post-only split (3 bad post launches over OP8.4 and OP8.5, 0 pre) is most likely chance. The pattern (whole terrain surface wrong, base colour black) points at the terrain's RVT pages being read before they are written or after they are recycled at the capture frame. Next: a terrain-pose loop (one build, several launches, captures at 1500 and 3000) with the RVT's page-fill counters logged at the capture, to see whether the bad state settles and what the RVT held. **Root cause (2026-12-15, D63 probe, 18 launches of OP8.5's host on the terrain and terrain-grass poses, 5 bad):** the RVT cached pages baked from texture image table rows the frame's table did not hold yet, and recorded nothing to re-render them. A texture's row reaches the published table only after its queued write, a paced table build and the build's GPU completion (`TextureStreamingManager::FlushPendingTextureImageTableMetadata`); the terrain state binds the layer's descriptors from the texture's published binding on its own schedule. When the RVT's first bake falls between the two, the row reads as zeros (past the table's extent or not yet written): `imageDescriptorIndex` 0 passes the `!= 0xffffffff` test, so the bake samples descriptor 0 (base colour 0, a constant tilted normal), and flags 0 make the sample record no feedback, so the page gets no deficit and `TerrainRvtRefreshStalePagesCS` never re-renders it. A second form (flat normals, base colour right; 2 of the 5) is most likely the same gap on a row without the streaming flag (not captured in a bad launch): it sampled the layer's stand-in descriptor, again without a deficit, and `TerrainHostResidentTopMip` answered "not streamed", which reads as complete. Evidence: a bad launch is bad from its first capture (about frame 500) to frame 3000; bypassing the RVT (`forceDirectTerrainRvtFallback`) in a bad launch renders the reference; flushing every page (a `terrainRvtSourceTexelsPerWorld` change and back) recovers it to 0.4-2.9%; the RVT's page owners (`SARP_FRAME_CAPTURE_RVT`) show the bad pages baked in the terrain's first frames with no deficit at all; a log of the frame's table (temporary) showed the published table unchanged across those frames while the terrain state bound its 90 textures. The table's own comment (`UpdateTextureStreamingMetadata`) already named the effect ("lets RVT generation cache black pages"); queueing every registered texture's row narrowed the gap but cannot close it while the table and the terrain state publish separately. **Fix (BasicRenderer shaders):** `LoadTextureStreamingInfo` reads a row with no mip count and image 0 as having no image (`imageDescriptorIndex` and sampler 0xffffffff), which every reader of the table (materials, CLod raster and ray hits, terrain) then treats as the stand-in case; `SampleStreamingMaterialTexture2DGrad`'s stand-in branch tells `BR_TEXTURE_STREAMING_REQUEST_OBSERVER` the texture has no image (wanted mip 30, resident 31) when the row records no feedback (not streamed, or no row); `TerrainHostResidentTopMip` answers 31 for any row without an image, streamed or not. A page baked from a stand-in now carries a deficit and is re-rendered once the image lands. **Verification:** 12 launches after the fix (6 terrain, 6 terrain-grass, preprocessed) all matched the reference (normal-roughness pixels off 0.01-0.04%, base colour 0 on 0-0.03%), against 5 bad in 18 before it (chance of 0 in 12 at that rate about 2%); their page owners show the mechanism at work (one launch: 1455 pages generated short, 1376 re-rendered, none still waiting at the capture). The gate (run 20261215_093910: full-build, ctest, demo, SaveLab pre,post,pre,post on census, terrain, terrain-grass, terrain-pt and terrain-rays) matched every post capture and timing; its three failures were listed flakes that passed on retry (`BasicTelemetryTests` under -j16, demo `terrain-pt`'s GraphHost submission error, `custom-surface`'s w1 step). With the 12 probe launches, 16 post launches of the two poses since the fix were all right (at the earlier rate, 0 in 16 has a chance under 1%). The gate's terrain-grass pose now has a judged reference set (`reference/current/savelab-terrain-grass-captures` and `-start.json`, copied from `op84_grass`, two good launches that agree to 0.015%). |
| D64 | Demo `coverage-program-rays` failed once in OP8.4's full demo smoke (run 20261215_073912: "no material row tests coverage through its program after 600 frames"): `masked_card`'s content program compile result arrived after the scenario's scripted `material.program` bind, and its `BindRow` (`MaterialManager.cpp`, content program offer) dropped the scripted pending binding through `DropPendingRow`, so bin 8 kept running the content program. The scenario passed in the rerun (run 20261215_080147) and in every earlier gate. | Fixed 2026-12-15 (OP8.5) | A content bind and a scripted bind of one row raced: the later arrival won whatever was asked for last. **Fix (OP8.5):** scripted binds outrank content offers. `BrMaterialProgramTable` keeps the rows a scripted bind holds (`m_scriptedRows`, `IsScriptedRow`), set by `Bind` and cleared only by `UnbindRow` (`material.unbind`, or the material's retirement). `MaterialManager::ApplyContentCompileResult` leaves such a row alone (no `BindRow`, proxy bind, unbind or coverage change; one info line), and `OfferRowToContentPrograms` skips its proxy bind, which would have dropped a pending scripted binding the same way. Scenarios do not wait. No unit test: the table needs the renderer's publication service, and the race is timing-dependent; the demo set (`coverage-program-rays` among it) is the check. Unchanged: unbinding a scripted row leaves it with no program until its material's row is offered again, as before. |
| D65 | Demo `program-kinds`' A/A pair (steps 0 and 1: the same content programs captured twice in one launch) differed by more than the 1% HDR rule in two gate launches of OP8.5 (run 20261215_081129: 1.12%; run 20261215_082550: 1.46%, that launch also carrying 3100 C1 "stale timeline handle" errors), with every surface plane identical. A clean launch of the same post exe outside the harness gave 0.53% (step 2, the bound twins, 0.57%), and one of the pre exe 0.56%. `dynamic` was at 1.009% once in the same run (identical surfaces) and 0.2% on rerun. | Open (found 2026-12-15, OP8.5) | Not OP8.5's: steps 0 and 1 run no scripted bind, so the D64 change cannot reach them. Looks like lit-image launch state at a deterministic frame (shadow or history settling) near the rule's 1% edge. If it recurs, capture the A/A pair's per-tile difference map to see where it sits, and compare with D48/D49's launch noise. |
| D66 | The GPU fit lost every digit of two quadratic roots in float: `MaterialsFitToSlab`'s F0 solve (coefficient k1 a1, about 1e-6, against 1) and `MaterialsFitMatchSpecular`'s F0 where F90 clamps (C, about 3e-4). The textbook form (-qb + sqrt(disc)) / (2 qa) cancels: a Slab-like registered kind with F0 0.94 converted to F0 0.78, F90 1 (the CPU, in double, recovered it exactly). `MaterialsSurfaceGpuTests.registered`'s fit failed by 0.45 in parameters and 0.54 in response once TEST_VEIL had the Slab BSDF (W85). | Fixed 2026-12-15 (found OP9.1) | Latent since the generic `ToSlab` (P5b.5): no earlier test kind reached it (TEST_VEIL was Lambertian; the example kinds' specular is the Slab base's). **Fix:** both roots in the form without cancellation, -2 qc / (qb + sqrt(disc)), on the CPU (`SlabFit.cpp` `QuadraticRoot`) and the GPU (`surfaceFit.hlsli` `MaterialsFitQuadraticRoot`, `...Root3`). The registered fit is back to 0.00168 in parameters and 7e-5 in response, and the pending merges went from 1.1e-5 to 6e-6. |
| D67 | The CPU record encoder (`SlabRecord.cpp` `EncodeSurface`) gave a normal its own basis when its cosine to a basis was below 1 - 1e-12; the GPU encoder (`surfaceRecord.hlsli`) shares a basis within 1 - 1e-6, so a closure normal 0.08 degrees off the guide normal was two bases on the CPU and one on the GPU (header bit 10, one record word). Found by `MaterialsSurfaceGpuTests.registered`'s record part once its random forms changed (W78's third extension kind). | Fixed 2026-12-15 (found OP9.1) | The CPU encoder uses the GPU's 1e-6, which float can tell apart. |
| D68 | The fit's `ToSlab` matched a kind's diffuse at normal incidence only, so a kind whose diffuse falls away from the normal gained energy on average (EXTERNAL_TWO_TONE +0.067 of average albedo); and `MergeClosures` matched the merged Slab to the average albedos of the inputs' `ToSlab`, not of the inputs, so a merge of two such closures kept that gain (+0.067), and any merge of non-Slab kinds carried `ToSlab`'s average error. Found by OP9.1's per-kind checks. | Fixed 2026-12-15 (found OP9.1) | **Fix (CPU and GPU):** `ToSlab`'s diffuse albedo is the lower of the normal-incidence match and the kind's diffuse average (`MatchDiffuse`), so it is never above the kind on average; `MergeSlabParameters` takes the averages to keep from the inputs themselves (`AverageLobes` of the original kinds). `SlabKindGenericTests`: `ToSlab`'s and a merge's average excess are now at most 1e-15 for every kind. Images change where a non-Slab kind is merged or folded (fuzz with a Slab, registered kinds). |
| D69 | `br::textures::LoadTexture`'s ready callback never fires for a pipeline texture that is not a material texture (streaming id 0; seen with `demo.splats`' textures, `isParticipatingMaterialTexture` false). `TextureStreamingManager::LoadPipelineTexture` files the callback under `GetStreamingTextureID()` (0), and `TrackTexture` skips id 0. The likely cause, not confirmed: the residency path that would call `FinishPipelineLoad` works from tracked textures, so nothing finishes id 0. The texture itself loads and publishes its image. | Open (found 2026-12-15, OP9.2) | Not OP9.2's: texture streaming. The demo reads readiness from the texture instead (W107). Fix: key the pending callbacks by the texture (or call back at once for a texture with no streaming id once its image is published), and check whether any caller of `LoadTexture` with a non-material texture waits on the callback. |
| D70 | A program's identity took its provider versions from the source link (`MaterialCompiler.cpp`, `p.providerVersions = f.link.boundVersions`), so a provider whose reads constant folding removed (an `image`'s uv provider under a fold body) stayed in the identity: the canonical form, which has no such provider, hashed differently, and `MaterialCompilerFixtureTests` found the canonical form not a fixpoint (fold.mtlx `M_fold_values`). | Fixed 2026-12-15 (OP9.3) | The identity takes the canonical link's bound versions (`link.boundVersions`), the providers the program reads. Programs whose providers all survive keep their identity. Found by the fixture suite's fixpoint check. |
| D71 | `ModulePublicationTests` (headless state graph and publisher, a worker posting while the main thread commits) failed once in OP9.3's gate ctest under -j16 (run 20261215_142132, 4.7 s, no output captured) and passed alone at once. OP9.3 touches nothing it runs. | Open (found 2026-12-15, OP9.3) | A timing-dependent flake like `BasicTelemetryTests` under -j16. Next time it fails, keep its output (`--output-on-failure`) to see which posting rule broke. Failed again in OP9.5d's gate ctest under -j16 (run 20261216_020700, 2.4 s, no output kept) and passed alone. |
| D72 | The gate's pre bundle mixed shader generations: `pre-snapshot` copies the module trees from the deploy directory and `--git-head` reverts only files that differ between the working tree and HEAD, so after a stage that skipped deploy (OP9.2) the deployed `MaterialsShaders` stayed at OP9.1 while BasicRenderer's host shaders were HEAD's. Every SaveLab pre launch of OP9.3's gate failed to compile `materialEvaluate.hlsl` (`MATERIALS_ROLE_DATA` undeclared; 26 errors, reported as error kinds, not as compiles) and timed `EvaluateMaterialGroupsPass` 30-37% fast (census 0.778 against 1.062 ms post). | Fixed 2026-12-15 (OP9.3) | `scripts/materials_gate.py` `step_pre_snapshot --git-head` now brings every tracked file of each deployed module tree to HEAD. The kept pre bundle's two stale includes (`materialProgram.hlsli`, `materialProviderView.hlsli`) were brought to HEAD by hand, and SaveLab rerun: census 1.096 pre against 1.080 post, terrain 1.228 against 1.228, terrain-grass 1.227 against 1.212. A SaveLab pre launch with shader errors should fail the gate rather than time: built in OP9.3b (a SaveLab or cost launch, either side, whose log has shader compilation errors or whose shader store line counts failed compiles fails and is not timed; `materials_gate.py` `shader_compile_errors`). |
| D73 | The graph form's layer nodes read their layer context (`TerrainLayerContext`, about 40 words: the terrain set and region rows, the basis, the stochastic and parallax switches) from a `static` copy the first node of a sample built and kept for the others (`BrTerrainLayerContextAt`, keyed by position and set; the bake host's `BrTerrainBakeContext` the same). In some programs the copy read back as zeros: in `terrain_examples.mtlx`'s `M_terrain_land_rules` (a parameter fold under two `br_mix`es) and in a one-node probe, every layer saw a region with no layer references, so the fold's default filled the terrain; in `terrain_material.mtlx`'s `M_terrain_land` the same code was right. A debug build of the node showed the context found and `region.layerRefCount` 0; without the cache the same program is right. Likely the DXC or driver trap with large static structs seen before (struct read-ahead aliasing); not narrowed further. | Fixed 2026-12-15 (OP9.4) | The layer nodes build the context per call (`TerrainBuildLayerContext`; a few row loads per layer, counted in LS6). No static struct caches in the terrain nodes. |
| D74 | A warm SaveLab preprocess (`materials_gate.py preprocess`, run 20261215_184258, right after a cold one) failed after 18 s in the static scene recipe plans (12500 of 74010) with `mesh preprocessing artifact failed: bad function call` (an empty `std::function` called). The next run, same exes and inputs, passed (208 s, 39 programs, 0 gaps). | Fixed 2026-12-17 (base fix 2; same cause as D122) | **Fixed (base fix 2, D122):** the empty `std::function` was a producer read from a freed producer table. `PreprocessGraph::Register` adds producers while the graph runs (`apps/Preprocessor/Main.cpp` registers NifPayload, ReyesFinalize and GrassRenderCell after the grass shaders, beside running mesh artifacts), which is where every occurrence sat. Not reproduced in the preprocessor itself; the ORG test reproduces the mechanism. |
| D75 | In the land form, the RVT bake marks more pages as generated short of a source texture and re-renders more of them: at SaveLab's terrain pose, since startup, 1734 short and 1647 refreshed pages against the custom form's 1267 and 1170 (runs 20261215_201432 and 20261215_201507, `SARP_FRAME_CAPTURE_RVT`). Allocated pages 1277 against 1267, page keys identical, 0 pages waiting at the capture in both: the final state converges. | Open (OP9.4, land form only) | Likely the host bake's texture feedback (`g_brTerrainBakeFeedback`, shared by every layer node of the texel) noting textures the custom bake's blend does not reach; not investigated. The custom form's bake is the module's own and unchanged. |
| D76 | OP9.3b's reciprocal compensation costs the `stress` case +4.4% deferred and +3.5% stochastic in `EvaluateMaterialGroups` (§17 OP9.3b; SaveLab flat). | Accepted 2026-12-15 (OP9.3c) | OP9.3c stored the average table in the GGX texels' zw (bit-identical, no separate fetch): -0.2% deferred, -0.8% stochastic over two warm interleaved pairs, inside the launch spread, so reverted (§17 OP9.3c). The cost is the lobe's arithmetic (`SlabMultipleScatteringFresnel`, the shape term, the compensated albedo in the albedo, cover, composer and fit), not the table read. A later pass would start from the kernel's registers and ALU (pass optimization workflow), not the tables. |
| D77 | The demo's `kind-mix deferred_vsm vs pathtraced` check sits at its bound for the `brush` row: 53-54 raster brushed tiles, 80-81% of them brushed in path tracing too, against `BLEND_POLICY_MIN_IOU` 0.8; OP9.5a's gate passed it at 81% (full run) and failed it at 80% (OP9.5a warm rerun, raster 54 tiles), with every other kind-mix row and the scene's material planes unchanged. A one-tile flake, not an OP9.5a change (the scene's materials are `.mtlx`; its glTF floor's surface planes are identical). | Fixed 2026-12-16 (OP9.5b, bound); judged by pixel 2026-12-16 (OP9.8) | Measured from launches already run: raster 51-54 brushed tiles, 80%, 81% (OP9.5a), 84% and 82% (OP9.5b, deferred and stochastic) brushed in path tracing too, a spread of 80-84% with one tile about 2%. The brush row now has its own bound, `KIND_MIX_BRUSH_MIN_INSIDE` 0.75 (`scripts/materials_gate.py`), below the spread; the judged quantity is unchanged. **OP9.8:** judged by pixel (`check_kind_mix`): the share of raster's brushed pixels that path tracing brushes too, bound `KIND_MIX_BRUSH_MIN_PIXELS` 0.80 (replacing `KIND_MIX_BRUSH_MIN_INSIDE`); the tile share is reported beside it, and so are path tracing's share of the band (chance, 8.2%) and the pixels the amplitude 0 step moves (each mode's own noise). A path traced pixel is brushed above `BLEND_POLICY_TILE_CHANGE` (0.1; its amplitude 0 step moves 0-1 pixels), a raster one above `KIND_MIX_BRUSH_RASTER_CHANGE` 0.4 (W154). At 0.1 raster's frame noise is half its brushed pixels (about 10k of 23k) and the share 51-53% (the full gate's first launch failed so). Measured at 0.4 over the two launches per mode OP9.8 ran (runs 20261216_092108, judged again on its kept captures, and 20261216_095633): deferred 87.1% and 90.9%, stochastic 90.7% and 91.2% (about 3.2-3.5k raster pixels, 63k traced); the bound sits 7 points below the lowest. |
| D78 | SaveLab census `EvaluateMaterialGroupsPass` post above pre in both OP9.5b pairs: 1.065 against 1.119 ms (+5.1%, run 20261215_235557) and 1.071 against 1.112 (+3.8%, run 20261215_235721, post first), over the 3% rule. SaveLab registers no Fresnel or Frame kind, so every new shader path is compiled out (`MATERIALS_LIGHTING_TYPED_EXTENSIONS` 0, the fit's bake under `#if`) and the evaluation kernel calls none of the changed functions; counts, programs and picks are equal and 0 compiled. The same pre host measured 1.124 as OP9.5a's post the same day, so day-to-day spread exceeds the difference; the demo's `stress` case, where the kinds are registered, is +2.1%/+2.5%. | Closed 2026-12-16 (OP9.5b): launch spread | The evaluation shader (`materialEvaluate.hlsl` `EvaluateMaterialGroupCS`, SaveLab's defines) of eight census programs (six distinct DXILs) compiled pre (the pre bundle's HEAD trees) and post (the deployed trees): the preprocessed sources differ (post has the new dispatch functions), the DXIL is byte-identical (scratch DXC 1.4.357 from the Vulkan SDK, the descriptor-name macros replaced alike on both sides). The pass runs the same code, so the difference is launch spread. |
| D79 | `build.cmd 16 all` (the gate's `full-build`) does not build `MaterialsSurfaceGpuTests`, as it does not relink `BasicRendererDemo`: OP9.5b's ctest ran a binary from before the SlabCore change, whose generated registered-kinds file lacked the new dispatch, and `MaterialsSurfaceGpuTests.registered` failed to compile its shader; built explicitly, it passes. | Fixed 2026-12-16 (OP9.5b) | The gate's `build` step also builds every test executable ctest runs under its filter (`ctest_targets`: the executables of `ctest --show-only=json-v1` that are build targets, 106 today). |
| D80 | Raster against path traced, the `gltf-extensions` sheen row (`KHR_materials_sheen` colour 0, 1/3, 2/3, 1 at roughness 0.5) is out of the blend tolerance: the spheres' luminance changes against the base, as fractions of the row's largest, are -1.00/-0.28/+0.50 raster against -1.00/-0.41/+0.27 path traced (error 0.23, bound 0.067-0.077; largest change 7.2% against 11.1%). The dielectric specular sweeps lean the same way: `specular` (1, 2/3, 1/3, 0) -0.14/-0.41 against -0.22/-0.51 (error 0.105, bound 0.101, largest 2.4% against 5.8%; within the bound in the first run) and `ior` 0.17/0.50 against 0.22/0.54 (error 0.053, bound 0.068): raster's specular response is weaker and less linear in F0 than path tracing's. Anisotropy and iridescence are out as W127 predicts (image-based light applies no extension). Suspected: raster's image-based terms (the split sum for the base's specular, `SlabSheenPrefilteredRadiance` for the Fuzz closure) or the base's albedo scaling under the sheen. Runs 20261216_003554 (gate) and 20261216_002506/002822. | Fixed 2026-12-16 (OP9.5d) | **Cause:** the prefiltered environment cubemap was `R8G8B8A8_UNorm` (`EnvironmentManager.cpp`, deliberately: "the prefilter writes RGBA8 UNorm, so the values are already in [0, 1]"), so the split sum's specular radiance was clamped at 1 while the SH irradiance (diffuse) kept the full HDR energy; `sky.hdr` holds 52% of its energy in its sun (peak 72559, the upper hemisphere's mean 1.16). Raster's specular IBL was therefore far too weak: environment alone (OP9.5d's `GLTF_EXTENSIONS_LIGHTING=sky`, run 20261216_010600) the `ior` sweep brightened 1.7% raster against 12.7% path traced and the `specular` sweep had the wrong sign (raster brighter as F0 fell); direct light alone (`sun_only`, run 20261216_010423) every row matched (0.02-0.03). **Fix:** the prefiltered cubemap is `R16G16B16A16_Float`; the BC6H cache takes it as it is (BC6H_UF16 keeps the range) under a new name (`<env>_prefiltered_hdr_<res>_bc6h.dds`; the clamped `_prefiltered_<res>_` files are ignored); `blurEnvironment.hlsl` takes a sample count per mip (`EnvironmentFilterPass::PrefilterSampleCount`: 2^24 a face, 64 to 65536 a texel, 1 for the mirror mip) instead of 16, so the sun stays smooth in the rough mips. The sheen row then showed two more defects, D81 and D82; its remaining shape error is W133. After: `ior` 0.020, `specular` 0.015, `sheen` 0.122 (W133's allowance), sky and sun (run 20261216_012749 against 011845). Demo and SaveLab references retaken (OP9.5d). |
| D81 | glTF's sheen dimmed the base as much at any non-zero `sheenColorFactor`: `br_gltf_sheen` layered a whole-surface fuzz of the sheen colour, and the fuzz cover passes 1 - A(mu) whatever its colour, where KHR_materials_sheen scales the base by 1 - max(sheenColor) E. Both modes showed it (the `sheen` sweep at colour 0, 1/3, 2/3, 1: a drop of 16% at 1/3, then flat path traced, run 20261216_010600). | Fixed 2026-12-16 (OP9.5d) | `br_gltf_sheen` weights the fuzz by max(sheen colour) (`br_weight`) with its colour over that, as `br_open_pbr_fuzz` weights by `fuzz_weight`; `MaterialLibraryFunctions.inc` regenerated; the proxy row's description (`GltfShapeArguments`) does the same by the factor. The sweep is monotonic in both modes after it. |
| D82 | Image-based light took a cover's transmission for the diffuse lobe at the closure's normal (`FormSurfaceAlbedoTransfer`): for a fuzz that is 1 - A(1), nearly 1, where light arriving from the whole hemisphere crosses 1 - E_avg, so a sheen brightened what it covers in the environment (environment alone, after D80 and D81: sheen +13.1% raster against +2.7% path traced). | Fixed 2026-12-16 (OP9.5d) | The diffuse lobe takes each cover's cosine-weighted mean transmission, the integral of its kind's `Transmission(mu)` 2 mu by four Gauss-Legendre points, once per surface (`MaterialsLightingCoverMeanTransmission`, `FormSurfaceImageTransfer`), as `SlabSurfaceModel::AlbedoThroughput` averages tau(L) over the lobe on the CPU; the stochastic guide keeps the transmission at the normal (`FormSurfaceAlbedoTransfer`). A first version took sqrt of `MeanRoundTrip`, whose dielectric crossing takes T(1)^2 (twice a refracted diffuse crossing's path): it moved `fold`'s coated `M_fold_exact_budget` raster against path traced from 0.035 to 0.059; the quadrature measured 0.042-0.043 (0.026 before OP9.5d). Environment alone the sheen measured +4.3% against +2.7% (13.1% before); under the sky and sun +4.4% against +3.0%, `clearcoat` 0.017. |
| D83 | Direct light alone (`GLTF_EXTENSIONS_LIGHTING=sun_only`), the `clearcoat` row (roughness 0.1) differs raster against path traced (error 0.42-0.45: -0.76/-1.00/-0.55 against -0.51/-0.86/-1.00), before and after OP9.5d. Under the gate's sky and sun it is inside the bound (0.009-0.018). | Open (OP9.5d); cause found (OP9.6a) | **Cause (OP9.6a, run 20261216_032312, sun only, captures kept):** raster's direct specular lights with the sun as a delta direction, the path tracer with the sun's disc (`pathTracingLights.hlsli`: the directional light's radiance spread over its cone, `lightModel.hlsli`'s default half angle). On a roughness 0.1 coat (alpha 0.01) raster's highlight peaks at 45-185 per pixel against path tracing's 5-12 over a wider spot. Per sphere the energy agrees: the coat's net change over the base is -13.7% raster and -14.0% path traced at weight 1 (highlight +24%/+17%, darkening -38%/-32% of the base); the sweep's tile measure follows the peak, which lands in one or two tiles. Not the coat's response. The fix is a disc-aware specular for directional lights in every raster lighting path (a roughness widening by the sun's solid angle, or a representative point), which changes every sun-lit raster image and the references: a lighting stage, not a materials one. Until then the gate judges this row under `sky_sun` only. |
| D84 | The launch that builds a missing prefiltered cubemap cache (SARP's first launch after OP9.5d renamed it `<name>_prefiltered_hdr_<res>_bc6h.dds`) compiles `shaders/Utilities/bc6h_compress.hlsl:BC6HCompressCS` on first use (miss `no_record`, 766 ms; the preprocess never builds the cache, so its warmup had no record) and, once the one-shot compression job retires, logs `DX12 GetCompletedValue called with a stale timeline handle (index=41, gen=1)` every frame (5364 lines in 8 s) plus two `CreateUnorderedAccessView rejected resource without ALLOW_UNORDERED_ACCESS`. Run 20261216_022147 (SaveLab post, discarded). Launches that load the written cache have neither (run 20261216_022306: 0 compiles, 0 such lines). The path (EnvironmentManager readback, `TextureJobs` BC compression) predates OP9.5d; the old cache had hidden it since it was built. | Fixed (OP9.6a) | Two causes. The compressors were compiled on first use: the preprocess now compiles TextureFactory's block compressors (BC7 mode 6, BC6H) with the switchable variants (`ShaderArtifactCompilation.cpp`, from `br::render::TextureBlockCompressionPipeline`, which the pass declares too), so a store without a recorded run has them. The stale handle: `BC7CompressionReadbackPass::Prepare` made a timeline per batch (and per frame, unused), which died with its job's readback while the runtime still held its handle; the pass now keeps one timeline and signals a new value per batch. Verified by a SaveLab launch with `sky_prefiltered_hdr_2048_bc6h.dds` deleted (run 20261216_033905): the cache rebuilt, 0 compiled, no stale-handle or UAV line. The stale handle is fixed by reading, not by a reproduction: the same launch on the pre-fix host (run 20261216_032036, its store already holding the compressor from OP9.5d) logged none either, so the symptom needs the compile's delay. |
| D85 | In OP9.5d's full demo retake (run 20261216_023110) the raster `gltf-extensions` `sheen` sweep's second step measured 0.12 of its change against path tracing's 0.41 (err 0.295, bound 0.170), where four other launches of the same code, alone or with the scoped set, measured 0.28-0.29 (err 0.123-0.128). The sweep's whole change is +0.044 under `sky_sun`, so 0.17 of it is 0.007 of the tile measure; the other rows of that launch were in bound. | Open (found 2026-12-16, OP9.5d) | If it repeats, keep the launch's captures (`--keep-captures`) and compare the sheen step 2 spheres with a good launch (history or a late-streaming texture in a long full-set run are the guesses). |
| D86 | `record-list` failed once in OP9.5d's full demo retake (run 20261216_023110): `demo.splats: the extensions are not live (BR_DEMO_SPLATS=1)` after 1 frame; it passed at once alone (0 compiled, 13.2 s). OP9.5d touches nothing it runs. | Open (found 2026-12-16, OP9.5d) | A startup ordering flake in `BrDemoSplats` going live; next time, keep its log to see what was not yet registered. |
| D87 | The procedural walker (`MaterialProcedurals.cpp`) gave a `geompropvalue`, `geompropvalueuniform` or `geomcolor` node the working colour space; the MaterialX loader gives it data (or the node's colour space). A `KHR_texture_procedurals` graph reading a colour stream built a different program from the equivalent `.mtlx` document's. | Fixed (OP9.6a) | Found by the network test (`MaterialsMtlxLoadTests` Networks: a UsdPreviewSurface network's identity against its document's). The walker now reads such a node as data, as the loader reads one without a colour space; no fixture reads a colour stream, so no program changed. |
| D88 | The path tracer rendered a UsdPreviewSurface specular-workflow material through the description path near black: in the pre exe's `usd-materials` run (OP9.6b), `preview`'s fourth sphere (diffuse 0.05, specularColor (1, 0.7, 0.3), roughness 0.3) was 0.20 of the base sphere's luminance path traced against 1.46 in raster. | Fixed for networks (OP9.6b) | UsdPreviewSurface content now builds its program from its network (brlib's `br_usd_preview_surface_specular_base`): 1.59 path traced against 1.46 raster (W140). The description path's cause was not looked for; BRNifly content, which keeps the description (W139), writes no specular workflow. |
| D89 | Two one-off raster HDR differences with equal surfaces and 0 compiles in OP9.7's demo runs: `instance` step 0 against the reference (tile_max 0.153, mean 1.54%; run 20261216_064540; other runs 0.009-0.018), and `program-kinds` steps 1 and 2 against step 0 in one launch (tile_max 0.31, mean 1.18%; run 20261216_074342; its other runs and the rerun 0.031-0.036). Each passed on the next launch. | Open (seen once each, OP9.7) | Not reproduced; the surfaces were equal, so the difference is in lighting or timing, not the program. Watch for it in later demo runs. |
| D90 | SaveLab's census program and row counts vary between launches of one build (reference launches 15-18 programs, 3813-3815 rows; objects exact, 16873). Cause, from the per-program registration log OP9.7 added: which materials bind inside the census window. Two post launches of the same build differed by one program, `Material_63bc0ba10694` (`dirtcliffsroots01_n`), bound 2.7 s in by the second launch and not at all by the first; the other 16 programs were equal, in another registration order. It is streaming and residency timing, not the program set: both programs are in the preprocessed set (0 compiled in either launch). | Documented (OP9.7) | Counts are judged as a range (the gate's WARN); making them exact needs the census to wait for every visible material's bind, a SaveLab harness change. |
| D91 | `TerrainProviderLibraryValidate` (MaterialX's `validate()` over `terrain_providers.mtlx`, OP8.2) was never registered: `BasicRenderer/CMakeLists.txt` tested `TARGET MaterialsMtlxValidate`, which the materials module defines after that directory, so ctest never ran it. | Fixed (OP9.7b) | Registered in the root `CMakeLists.txt` after `Plugins/Materials` (with `MaterialsProviderLibrariesCheck`); it passes. |
| D92 | `BasicTelemetryTests` exited 0xc0000409 once in OP9.7b's ctest (-j16, run 20261216_081956); it passed alone straight after. No materials code is in it. | Open (seen once, OP9.7b) | Not reproduced; watch later ctest runs. |
| D93 | `scripts/deploy_demo.ps1` (OP9.7a's preprocess run) produced a deployment that did not preprocess or run: it copied no `MaterialsShaders/`, `MaterialsKinds/`, `ExampleKindsShaders/`, `ExampleProvidersShaders/` or `ExampleContributorShaders/` (the preprocess failed on `MaterialsShaders/include/slabStorage.hlsli`), and its scenarios came from the runtime's staged copy, which the build restages only when the scripting runtime or a listed scenario file changes (`BR_SCRIPTING_SCENARIO_FILES` lists none of `Scenarios/Materials/`), so its `.mtlx` documents lagged the repository. The gate's `demo-preprocess` read the same stale copy (6 documents of 15). | Fixed (OP9.7b) | The deploy copies those folders and the scenarios from `Scripting/Scenarios`; `demo-preprocess` passes the repository's scenarios. A deployment preprocessed cleanly and its `providers` launch compiled 0. The staging rule itself is unchanged (listing the material scenarios is the fix if the runtime copy matters elsewhere). |
| D94 | A program-set archive entry's source graph is the graph of whichever material first registered the program in that run, so two preprocesses of the same content can archive different (equally valid) source graphs for one identity: OP9.7b's SaveLab archive before and after had 39 equal identities, 31 with another material's graph; the demo's 59, 4. | Fixed 2026-12-16 (OP9.8) | `PreprocessMaterialPrograms` (`ShaderArtifactCompilation.cpp`) records every item that gives a program and, after the parallel compile, takes the entry's name, options and source graph from the smallest (by name, then options, then the graph's bytes; graphs are serialized only to break a tie). The archive's format and reading are unchanged (`kProgramSetArchiveVersion` stays 1; `ProgramSetEntry::name` documents the rule). Shown: two preprocesses from the same archive and usage state wrote byte-identical archives, the demo's (64 programs, 336817 B) and SaveLab's (39 programs, 705889 B; warm preprocess 131-132 s against OP9.7b's 122 s). Against OP9.7b's archives the first deterministic write changed the name of 2 demo entries and of 30 SaveLab entries (29 sources), identities equal. Consecutive preprocesses still differ in `generation` and `lastSeen` by design. |
| D95 | OP9.7b's cold-against-warm cache trees (one fresh root, `SARP_CACHE_PACK_KEEP_LOOSE=1`): the warm run removed 14 `clod/merged/*.clodbin`/`.clodmeta` files the cold run wrote and added `textures/processed_header_index.bin`. No OP9.7 code writes either; the recipe packs and Object Reyes payloads that also differed are rewritten by every warm run by design. | Open (seen once, OP9.7b) | Not investigated (merge hierarchy and texture caches, outside the materials work): whether a warm run evicting merged CLod entries the cold run wrote is intended. |
| D96 | `kind-mix-pt`'s `w0 vs none` endpoint failed once on the path traced rule (accumulation tile_max 0.0102 against `pt_tile_max_max` 0.01, mean_rel 0.00000; material planes identical; w1 vs ground 0.0021) in OP9.8's kind-mix rerun (run 20261216_095633); the full gate's launch of the same build gave 0.0065. No OP9.8 change reaches the image (the archive's entry names and the gate's brush row only). | Open (seen once, OP9.8) | A path traced launch's accumulation noise at one tile, at the bound. Watch it: if it recurs, the endpoint's tile_max needs the accumulation's measured spread, not a loosened bound. |
| D97 | The gate's `cost timing avboit` failed on `Shadow:RasterizeClusters1` pre 0.002 post 0.003 ms (OP9.8's full gate, run 20261216_095128), the coverage cases reading 0.003 on both sides. The pre and post shaders are the same files (the pre bundle took 0 files from HEAD and OP9.8 edits no shader), so the DXIL is identical. | Fixed 2026-12-16 (CS1; owner decision) | The cost step applies the 3% rule to passes of 2-3 microseconds, where the profiler's resolution is a third of the value. An absolute floor below which a pass is reported, not judged (as for the other timing checks if they have one), would not change what a real regression shows; it is the owner's call (OP9.8 report). **Closed 2026-12-16 (CS1):** the owner chose an absolute floor: `RULES["timing_floor_ms"]` 0.005 in `scripts/materials_gate.py`; a cost-step pass (`cost timing`, `cost sources`) whose pre and post means are all below it is reported with "(below floor, unjudged)" and passes. |
| D98 | CS1's first demo preprocess with `kHlslGeneratorVersion` 17 could not write 30 program files and SARP's 3 ("exists with other bytes (a generated file is never rewritten)"; hair's program too): `generated/MaterialsPrograms` already held generator 17 files written at 07:24 the same day by an uncommitted build, without CS1's W84 text (run 20261216_111321). The preprocess still passed its exit code; the gate's SARP preprocess step failed on `not written`. | Fixed 2026-12-16 (CS1) | A generated program file is named by program identity and generator version, so two builds that use one version number for different generators collide, and the never-rewrite rule (correctly) refuses. CS1 moved to generator 18, and the gate's `demo-preprocess` step now fails on any program not written or not compiled (it passed with 30). Whoever bumps the generator in a working tree that is then abandoned leaves such files: bump past any version a working tree used, or clear `generated/MaterialsPrograms` of that version. |
| D99 | `kind-mix-stochastic`'s coat-mix row read w05 0.432 (expected 0.5) once, failing its stochastic steps and the stochastic-against-path-traced comparison (CS1's first demo set, run 20261216_123139); the same build's next launch read 0.495 (run 20261216_130148), and the other rows of both launches agree. | Open (seen once, CS1) | Launch state of the stochastic lighting on the coated mix, like D96 for the path tracer. The same build and shaders gave 0.495 on relaunch, so it is not a CS1 change in the material's evaluation. Watch it: if it recurs, measure the row's launch spread. |
| D100 | Demo `displacement`'s USD panels (W138, kept on the description path) build a different program when the importer opens the `.usda` than when the cached assembly loads without opening it: the fresh import's `Material` has no `displayColor` input and reads `coat_checker.png` linear (`p_e4431260bfe8c100`), the cached one multiplies by `displayColor` and decodes sRGB (`p_7e90416a05c26413`, the preprocessed one). `demo-preprocess` does not rewrite these USD manifests, so the first launch after a converter fingerprint move imports fresh, compiles 4 shaders (3 `EvaluateMaterialGroupCS`, `pathTrace.lib`) and differs in base colour; the next launch reads the cache and passes with 0 compiles (CS1b's demo set, run 20261216_135304, `displacement` then `displacement-rays`). This is the likely cause of D54. | Fixed 2026-12-16 (CS2) | Make the fresh and cached description paths agree (the cached one matches the reference), and have `demo-preprocess` write the scenarios' USD manifests. CS1b touches neither path. **Fixed (CS2):** the fresh description path read `sourceColorSpace` absent or `auto` as linear while the cached one used the slot defaults; both now resolve it by UsdPreviewSurface's rule (W145) and the resolved space travels in the manifest (`TextureAndConstant::sourceColorSpace`, version 14). `demo-preprocess` imports the scenarios' USD files (`USDLoader::PreprocessImportUsdFile`), writing their manifests. Two holes in that fix (the manifest key's spelling, the headless extractor's colour space) are D104, fixed in CS2 too. |
| D101 | SaveLab `terrain-pt` post failed its capture once on `motion` (share 0.329% against noise 0.002%, mean_rel 0.618%; normal-roughness mean_rel 0.445% against 0.069%; run 20261216_141926) with 0 compiles and records matching; the same build's launches before and after (runs 20261216_141350, 20261216_142120) passed. PathTracePass in this session's post launches read 11.90, 11.85 and 10.99 ms against the stage start's 10.64/10.75 (03:09 the same day), with no CS1b change on SARP's path traced rows (its content is NIF, on the description path). | Open (the capture flake); the timing part closed (CS2 step 0) | Something in the scene moved during the capture (an actor); watch later terrain-pt captures. The path tracer's launch-to-launch spread is wider than the 3% rule; judge it with interleaved pre,post launches when a stage's caches allow them. **CS2 step 0:** an interleaved `terrain-pt` pre,post,pre,post A/A at CS1b (run 20261216_142541) read PathTracePass 11.03, 10.74 (pre) and 10.63, 10.72 ms (post), 0 compiles: the 11-12 ms was launch spread (the first launch the outlier), not a CS1b regression. |
| D102 | `Materials_Cutover.md` W144 said a network's texcoord sees the importer's (s, 1 - t), so procedurals mirror, and that the flip around `UsdTransform2d` was correct. The host's texcoord is (u, 1 - v) of the stored (s, 1 - t), st itself: procedurals were right, and the flip conjugated `UsdTransform2d` (rotation mirrored, t translation negated) against USD and the description path. `preview_transform_panel` (45 degrees, scale 2, translation (0.1, 0), a checker) could not show it. | Fixed 2026-12-16 (CS2) | Remove the flips (`USDMaterialNetwork.cpp` Transform2d); a test of the read point against USD's formula. |
| D103 | CS2's first SARP `preprocess` (after the slab shader edits, the demo preprocess's 2496 s recompile) failed with `mesh preprocessing artifact failed: bad function call` (`apps/Preprocessor/Main.cpp` WaitAll, no mesh named; log kept at the step agent's scratch `sarp_pre_fail1.log`), right after the grass and recorded shaders; the rerun passed (225 s, 40 programs, 0 failed). | Fixed 2026-12-17 (base fix 2; same cause as D122) | **Fixed (base fix 2, D122):** the empty `std::function` was a producer read from a freed producer table. `PreprocessGraph::Register` adds producers while the graph runs (`apps/Preprocessor/Main.cpp` registers NifPayload, ReyesFinalize and GrassRenderCell after the grass shaders, beside running mesh artifacts), which is where every occurrence sat. Not reproduced in the preprocessor itself; the ORG test reproduces the mechanism. |
| D104 | D100's fix left two holes, found by CS2's demo set (`displacement` failed in base colour on its first launch, passed on the next): `demo-preprocess` wrote the USD manifests under `ImportedAssetLibrary::MakeAssetKey`'s identifier (lower case, slashes) while the demo looks them up by the path as given (`ModelLoader`), so the first launch imported fresh anyway; and the manifest's description comes from `Material::ToCacheDescription` (and, for the headless extractor, `USDMaterialCache::ExtractMaterialDescription`), neither of which set `TextureAndConstant::sourceColorSpace`, so the cached load still decoded a `raw`-authored colour texture as sRGB while the fresh one read it raw (the manifests held 0, `Default`, after `coat_checker.png`). | Fixed 2026-12-16 (CS2) | **Fixed (CS2):** the manifest keys its source in lower case with backslashes (`CanonicalSourceIdentifier`; SARP's keys are `MakeAssetKey`'s, so their manifests do not move), `ToCacheDescription` stores each loaded texture's colour space (its `preferSRGB`), and the extractor resolves it by `UsdTextureReadsSrgb`. Once `demo-preprocess`'s manifests were found, `displacement` read them and did not displace: they were written without `BR_TEST_REYES_ANY_HEIGHT`, which the scenario sets and which changes the resolved material; the manifest path now carries `TestReyesAnyHeightIdentitySuffix()`, as the CLod identities do. The fixture generator (`make_fixtures.py` `write_openpbr_usda`) authored every texture `raw`; it now authors colour inputs `sRGB` (UsdPreviewSurface's practice), which is what the reference shows (it was taken from the cached path). |
| D105 | The USD manifest did not notice an edited source: after `make_fixtures.py` rewrote `displaced_checker_panel.usda`, two launches loaded the old manifest "without opening source" (CS2, runs 20261216_162930 and 20261216_163043). Only a converter fingerprint or version change invalidated it. | Fixed 2026-12-16 (CS2) | **Fixed (CS2):** manifest version 15 stores the source file's last write time (the identifier up to its first `#`; 0, unchecked, when that names no file) and rejects a manifest whose source has changed. |
| D106 | CS2's demo set, the first launches after the 2496 s demo recompile, compiled 16 shaders on first use (miss `no_record`): `EvaluateMaterialGroupCS` 10 and `pathTrace.lib` 6, in `growth` 8, `keys` 3, `program-kinds` 3, `growth-pt` 1 and `providers-pt` 1 (run 20261216_155800). The next launches of the same scenarios compiled none (run 20261216_162327), and the whole demo set after the next two preprocesses compiled none (run 20261216_164532). The cost case `stress` then compiled one `pathTrace.lib` variant on its first launch since the edit (miss `dependency_changed`, `surfaceSampling.hlsli`, 29 s; run 20261216_171807): the same class, a variant the replay did not hold. `demo-preprocess` replays the compile manifest, so these variants were not in it. Two causes. (a) A material program's closest hit is compiled on the path tracer library's descriptor slots, which join its store key (`BR_LIBRARY_FIXED_SLOTS`), but its manifest line held only file, target and defines: the replay compiled a key no launch asks for, and the launch's own went stale with any file it reads. (b) Known usage holds the source graphs older launches recorded, so after `BuildGltfMaterial` changed (CS2's texture transforms) the glTF fixtures' new programs were known to no preprocess until a launch bound them (checked for `growth`'s three sphere programs, first archived by that launch; the other scenarios' misses were not traced one by one). | **Fixed 2026-12-16 (CS2).** (a) Such a line adds the other library's file, target and defines and its own roots (`ShaderLibrarySlots::source`, `PSOManager.cpp`); the replay takes the slots from that library compiled again; closest-hit lines without them are dropped. (b) `demo-preprocess` builds every material of the scenarios' glTF files with the current builder (`br::assets::LowerGltfFileMaterials`; 68 files, 113 materials). Proof (run 20261216_180705): after a token edit to `surfaceSampling.hlsli` the preprocess recompiled (212 misses, all `dependency_changed`; 171 compiled), then seven demo scenarios and the cost cases coverage, avboit and stress compiled 0, then the whole demo set (98 checks, 0 compiled, run 20261216_183619). | None. |
| D107 | Since W126 (CS2), demo `gltf-extensions` against `gltf-extensions-pt` is off on the two typed-extension rows: anisotropy err 0.091 and 0.083 against bound 0.070 and 0.077, iridescence 0.101 and 0.092 against 0.063 and 0.067 (runs 20261216_155800 and 20261216_164532; CS1 measured 0.033 and 0.022). Both modes still pass their own steps (weight 0 equals the base: anisotropy_0 +0.0010 raster, -0.0003 path traced; iridescence_0 -0.0021 and -0.0001), and the sweeps keep their sign and end points; raster darkens more at the middle weights (iridescence fractions -0.28/-0.59 against -0.19/-0.50, anisotropy -0.24 against -0.16). **Which mode moved** (both run on CS1's exe and shaders, run 20261216_173624, then CS2's): iridescence's largest change went 0.047 to 0.045 in raster and 0.061 to 0.039 path traced, anisotropy's 0.040 to 0.030 and 0.058 to 0.025. The path tracer moved most and correctly: W126 gave it the diffuse the film's lost reflection lets through (0.022 per unit weight on every sphere), which raster's image light already had. The modes are closer than before in luminance (worst gap 0.014 to 0.007 and 0.018 to 0.005), but the rows' own changes shrank, so raster's error in the film's image light showed. | **Fixed 2026-12-16 (CS2), in raster's image light.** The thin film's `Bake` matches only the cosine-weighted average of its reflectance; the split sum read it as the albedo at the view (400 nm, ior 1.3, F0 0.04, alpha 0.12: 0.0149 against 0.0266 at mu 0.97, 0.045 against 0.035 at 0.5). `MaterialsLightingImageAlbedo` takes the closure's own single-scattering albedo times the film's factor at the mirror direction (0.0277 and 0.032). Iridescence err 0.101 and 0.092 to 0.038-0.051 over three runs (bound 0.067-0.071, its rule unchanged), under the sky alone 0.155 to 0.050 (run 20261216_175618). Anisotropy is not touched by this: it has an allowance, 0.037 (`GLTF_ROW_ALLOWANCE`), measured as light raster does not have, the floor's bounce on the spheres: the path tracer's own response per light at raster's light levels is 0.037 off its full image (runs 20261216_175618, 175759, 175842). Each light alone agrees (sun 0.031; sky within raster's noise, 0.0012 of luminance). Anisotropy measured 0.074-0.089 over three runs, off without the allowance in two. The rest of the anisotropy's gap is raster's noise and the isotropic prefiltered lobe (W134). | None. |
| D108 | The program-set archive drops a program no launch or content has used for `kProgramSetKeepGenerations` (4) preprocesses, and a generation is any preprocess. CS2 ran five since its last whole demo set, launching a few scenarios between them: 4 programs were dropped (run 20261216_183206). Their compiled shaders stay in the store, so nothing compiled (whole demo set, 0 compiled, run 20261216_183619), but a shader edit before that set would have left those scenarios compiling on first use, as D106. | Fixed 2026-12-16 (CS-P) | **Fixed (CS-P):** a generation is a preprocess of all of the host's content (`MaterialProgramPreprocess::completeContent`; shaders-only runs, partial selections and a demo preprocess without its documents age nothing), and an entry unseen for 4 generations is dropped only if content gave it (`lastContent`) or no runtime has registered it for `kProgramSetKeepUsageDays` (30) days (`ProgramSetEntryExpired`; archive version 3, version 2 still read). |
| D109 | `ModulePublicationTests` fails at times under the gate's parallel ctest (`capacityChanges > 0`: 10 of its 62 frames had the group, no capacity change; runs 20261216_182333 and 20261216_183206) and passes alone and in the next parallel run (20261216_183356): its group posts depend on worker timing. CS2 touches nothing it reads. | Open (CS2) | Wait for the posts the check needs instead of a fixed frame count. |
| D110 | One import converter fingerprint covered the NIF payloads and the USD manifests, so every edit to USD networks or manifests (CS2's among them) rebuilt all 8718 NIF payloads (75 s) and rewrote the cache pack (108 s). | Fixed 2026-12-16 (CS-P) | **Fixed (CS-P):** `kNifConverterFingerprint` and `kUsdConverterFingerprint`. BRNifly hands the importer a USD stage, so the stage conversion is in both lists; the UsdShade reading and the import by path moved to USD-only files (`USDMaterialShaders.cpp`, `USDFileImport.cpp`). The configure step fails for a converter file in no list. 1498 NIFs converted by the old and the new code gave identical CLod files and payloads (D111's padding apart). |
| D111 | NIF payloads of the same NIF differ between runs in three bytes per material: `WriteMaterialDescription` writes `OpenPBRSurface` as raw bytes, and `geometryThinWalled` (a trailing `bool`) is followed by uninitialized padding. Nothing reads them; comparing payloads by hash is useless. | Open (CS-P) | Write the struct's fields, or zero it before filling, with the next NIF converter change (it moves the fingerprint). |
| D112 | SARP's preprocess built all 6320 merged regions on every run (70 s) and wrote the same bytes again, so the cache pack rewrote 2.1 GB (12 s) after a run that changed nothing. | Fixed 2026-12-16 (CS-P) | **Fixed (CS-P):** a manifest of each region's input hash (`apps/Preprocessor/MergeRegionManifest.h`) keeps the regions nothing changed in; the pack step is then 1.4 s. |
| D113 | A document's or script's vector displacement displaced along the normal by its x component, a tangent component: the displacement entry read the slice's first component whatever its type. Found while closing W37. | Fixed 2026-12-16 (CS3) | **Fixed (CS3):** `MaterialsDisplacementAlongNormal` takes a vector displacement's normal (z) component, and `ProgramRuntime::Register` notes that the tangent components are not used. |
| D114 | The shader store's index was not saved during a long preprocess, only at its end: a killed run lost every compile since the last save. From the submodule update (BR d1c2a7b2), which moved the periodic save from the store's own thread to a Background task on the scheduler. A preprocess compiles in a `ParallelFor` that holds every worker in the high-priority arena, so the Background arena gets none until it ends. The compile domain's limit is not involved. | Fixed 2026-12-16 (CS3) | **Fixed (CS3):** `TaskSchedulerManager::ScheduleBlockingIoAfter` runs delayed work on the blocking I/O threads, which need no worker, and the save uses it. `TaskSchedulerManagerTests` runs one under a `ParallelFor` that holds every worker. |
| D115 | From the base (the unification, BR d1c2a7b2; not CS3's): a frame-1 fatal error in the CLod ray tracing pass: `CLodRayTracingScenePassT<2> failed to record: Buffer resource 'CLod RT CLAS scratch' is not materialized`, then `RenderGraph::Execute` throws. The buffer is the aliased, unmaterialized scratch made in `Plugins/ClusterLOD/src/Runtime/VirtualGeometry/RayTracing/CLodRayTracingSystem.cpp:447` (last changed in eadb873, content lifetimes). Seen in 2 of 4 displacement launches in CS3 (run 20261216_235145: the displacement retry and displacement-rays, each straight after a launch that compiled shaders); the next launches of both (20261217_000254) passed. Not seen in runs before the unification (bd683594, 9a733af4). | Fixed 2026-12-17 (base fix) | **Fixed (base fix):** the pass read the build's transients through the objects (`m_buildScratch->GetAPIResource()` and the like) while it records, on ORG's submission thread (`executeOnSubmissionThread`, recorded at execution). An attach that places its transients (`AttachStagedEpochGraphs`/`AttachEpochGraph` -> `PlaceAttachedAliases`, the at-build placement left for its attach) dematerializes and rematerializes them on the owner thread while the replaced graph's execution is still queued (`InstallGraph` allows that): the queued recording found the scratch unmaterialized (this error) or, a little later, the new placement's memory (silent corruption). It broke ORG's pass contract: a recording resolves what it uses through its declaration. The unification made placement at attach happen (the staged sets, the 'Visibility Buffer' refusal). `CLodRayTracingSystem::SceneTransients` now carries the declared tokens of the scene build's transients (build scratch, CLAS arena, OMM scratch, BLAS scratch and result, TLAS scratch and rows) from `DeclareScene*` to `RecordScene*`/`RecordCache`/`RecordBlasCache`/`RecordSceneOmm`, which resolve them (`recording.Resolve`); `CLodRayTracingSceneOmmPass` got bindings for its OMM scratch. Reproduced in ORG: `OpenRenderGraphPersistentVulkanHostTests several sync-submit` (ctest `OpenRenderGraphPersistentVulkanHostTests.SeveralSyncSubmit`) holds the submission thread, queues a run, attaches the graph that moves the shared transient, and checks the queued run's copy reads its binding (the object is placed elsewhere by then: 1 of 1). The app-level race was not forced (a record delay in the pass blocks the render thread before it stages the next build). After the fix displacement and displacement-rays ran clean 3 of 3 each (one displacement launch compiled two shaders, the condition both failures followed). Same hazard, not fixed: `UpscalingPass` reads objects' resources at record (D117). |
| D116 | From the base (the unification, BR d1c2a7b2; not CS3's): in raster, a step that moves objects into place sometimes renders with no sun shadow from them: the shadow (VSM) pages are not invalidated. Surfaces are identical; HDR differs by about 3% mean (tile max 0.67). Fails `usd-materials` 'same vs base' in 3 of 5 runs (20261217_000254, 000803, 001015; passed in 20261216_235145) and, likely the same cause, gltf-extensions 'transmission vs base' (20261217_000439) and its raster-vs-path-traced anisotropy and sheen (000803). Captures kept in 20261217_001015 (`usd-materials_post_captures/deferred_vsm/{base,same}`). `usd-materials` passed at bd683594 (20261216_195402), before the unification. | Fixed 2026-12-17 (base fix) | **Fixed (base fix):** not invalidation: the pages were invalidated and rerendered without the casters. CLod's moved-instance pass marks every caster the host reports in the bitset the shadow culling reads, and a marked caster draws only into the dynamic layer, which lives one frame, while the pages it invalidated are rerendered into the static layer without it. BasicRenderer reports a moved renderable twice (the frame it moves and its convergence frame, `RenderTransformNeedsConvergence`), so the second invalidation rerendered the static pages without the caster and nothing drew it there again. Long-standing; whether a run showed it depended on whether those pages rendered that frame or later (the page render budget, or a graph rebuild: the first row after 'empty' passed in every run, each time with a frame placement rebuild straight after its move), which is why it looked intermittent and new. Not checked how the unification changed those odds. The fix: `clod::CLodInstanceSettled` (CLodInstances.h), the frame after a caster's last change; the pass invalidates the pages under its current bounds and leaves it out of the bitset, so the static layer is rerendered with it. `BrCLodInstanceChanges` reports the convergence frame as settled. Before: usd-materials failed 'same vs base' in 8 of 8 runs of this session (in each, 7 of the 8 rows after 'empty' had no shadow; forcing the bitset to zero passed 3 of 3); after: 6 of 6 runs pass, 48 of 48 rows shadowed, and gltf-extensions 'transmission vs base' passes (6 of 6, all 17 rows shadowed in the 5 kept). |
| D117 | Found in the base fix (D115): `UpscalingPass` is recorded at execution and reads its objects' current resources (`ClearOutput`'s `output.GetAPIResource()`; the service's inputs are the objects too), not its declaration's bindings: the hazard D115 had, for any of them an attach places while a run is queued. Not seen failing. | Fixed 2026-12-17 (CS3b) | **Fixed (CS3b):** `UpscalingPass::Declare` returns its tokens (`UpscalingBindings`: `LegacyInteropUse` for the D3D12 Streamline inputs and output, `ShaderResource`/`UnorderedAccess`/`UnorderedAccessClear` views for FSR3 and Vulkan Streamline, `CopySource`/`CopyDestination` for Vulkan's copy) and `Record` resolves them (`recording.Resolve`/`View`). `UpscalingInputs` holds `UpscalingTexture` {description, resource, view, clearView} (public `UpscalingTypes.h`): the object gives only its size, format and mips. `ClearOutput` takes the resolved backing and its views. `fidelityfx_backend::api::GetResource` takes the resolved backing and the description. A survey of every other pass found no reachable record-time read of a placeable transient (a texture is never placed once declared legacy interop, `NoteLegacyInterop`); FidelityFX SSSR (`ScreenSpaceReflectionsPass`, off by default) still reads its objects, all legacy interop. |
| D118 | Found in the base fix: `coverage-program-avboit` fails against the reference: `raw_materials.surface.record-offset.bin` differs in coverage_sky_sun deferred_vsm 1 and 2 and stochastic 1 (24 of 36 identical; raster tile max 0.0236). 4 of 4 runs (20261217_013950, 020911 and the next, and one of HEAD's build without the base fix's changes), so it is not the base fix's. Not run in any kept run before CS3a's, so not placed. | Closed 2026-12-17 (CS3b, gate) | **Not a defect of the renderer (CS3b):** every differing pixel is a simple pixel (header bit SIMPLE; the slab-header planes are byte-identical to the reference and the scene has no complex pixel). `RecordOffset` is written and read only at complex pixels (`materialSurfaceGuides.hlsli`, `materialOverlayCompose.hlsl`; `formSurface.hlsli`'s decode returns before reading it for a simple header); elsewhere it holds whatever the transient's memory held, since ORG's staged placements an aliased target (packed half values near 0.998). The gate judges `record-offset` only at written complex pixels by the header planes beside it (`record_offset_simple_only`) and lists the rest as allowed. No reference retaken; the scenario passes (run 20261217_024433). |
| D119 | Found in the base fix: `gltf-extensions vs gltf-extensions-pt` 'off: sheen' in 1 of 6 runs after D116's fix (20261217_013950: raster sheen fraction at weight 1 0.09 against path traced 0.41, err 0.327, bound 0.167; the other 5 runs 0.28 to 0.29, err 0.125 to 0.130). Captures were not kept for the failing run; the 5 kept show every row shadowed. Before the fix the same check failed on anisotropy and sheen (20261217_000803, D116). | Fixed 2026-12-17 (CS3c-2) | Base fix 2, from the kept captures (failing 20261217_023831 against passing 023530 and 023653, sheen row): the darkened pixels form 146 screen-aligned 8x8 tiles over 90% dark against both passing runs (22 at 16x16), and every one of them is a tile of complex pixels only (slab header WRITTEN and not SIMPLE). Complex pixels are 15% of written tiles. No other row of the failing run has such tiles. Ruled out: a record pool overflow (the pool grew 3.4 s before the capture in every run; the dark tiles' record offsets interleave with the rest), and a range of the complex tile list in raster order (the dark tiles are 146 of 6349, scattered over ranks 2951 to 6205). The darkening is a per-tile ratio near 0.976, the same in R, G and B. So it is the complex-tile shading of the deferred pass (`deferred.hlsl` DEFERRED_DISPATCH, the slab tile classification's tiles and pixel lists), not a lighting input. Next: capture Builtin::SlabTiles' lists and the per-tile classification in a failing launch (about 1 in 5). CS3c: not the deferred pass. A scratch scenario (the sheen row alone, `deferred_vsm`, one capture at a fixed `at_frame`, 17 launches) read the HDR target after DeferredShadingPass and the upscaled HDR: launches whose deferred output was byte-identical (6 of them) still differed after the upscaler (DLSS, DLAA preset K), in screen-aligned blocks on the sun-shadowed lower half of the spheres, darker in some launches and brighter in others (one with 45 darkened all-complex 8x8 tiles, the D119 pattern). The upscaler's history is the variable: `renderer.deterministic` turns the jitter off but keeps the history of the frames before it, the previous row's included (still camera, zero motion). The all-complex tiles are the spheres' interiors, so the classification correlation was a coincidence of where the spheres are. With the history reset in the same frame of the mode, 4 launches with identical inputs were byte-identical after the upscaler (0 of 6 without). Tried as a fix and reverted: a reset at the deterministic switch, 48 frames before the capture, or at each step's start. Each broke the gate's own `transmission vs base` step (mean_rel 0.030 to 0.032 against 0.01, in 3 of 5 finished runs): after a reset with the jitter off the upscaler does not converge in the 30 to 93 frames the scenario leaves, and a longer wait timed the scenario out (60 s). The fix is a capture policy for the upscaler (owner): capture before the upscaler for raster-against-path-traced judgments, keep the jitter on in the deterministic mode (frame-indexed, so still repeatable), or a reset with a longer accumulation in a split scenario. The kept captures of runs 023530, 023653 and 023831 were pruned by later gate runs (`--keep-runs 40`). **Fixed (CS3c-2, owner option (a)):** the raster-against-path-traced checks judge the raster HDR before the upscaler. BasicRenderer's `capture.hdr` takes a target `hdr_pre_upscale` (HDRColorTarget copied right before `UpscalingPass`: a readback anchor `before:<pass>`, `kReadbackBeforePrefix`; a before-placed copy follows its anchor's frame epoch), which the nine affected scenarios capture beside `hdr`. The gate (`check_split_by_upscaler`) runs each step check twice: the checks within a mode on `hdr.bin` (the upscaler stays covered), the cross checks on `hdr_pre_upscale.bin`; the upscaled cross results are reported as INFO. Evidence (15 launches of gltf-extensions, usd-materials and their -pt twins, runs 20261217_064703 to 072328, kept with `KEEP`): `gltf-extensions vs gltf-extensions-pt` passed 15 of 15 (sheen err 0.103 in every launch, bound 0.28 to 0.30), where the upscaled image would have failed 5 of 15 (sheen err 0.123 to 0.331, bound 0.17); `transmission vs base` passed 15 of 15 (and 3 of 3 more), failed once in the first run 20261217_063102 (upscaled, within raster; 1 of 19). The pre-upscale cross bounds' noise terms are the same rule measured on the image judged, so they grew with its per-frame noise (sheen 0.17 to 0.29, anisotropy 0.11 to 0.27). `usd-materials`' openpbr row failed 15 of 15 before the upscaler (err 0.104 to 0.105 against 0.081): the upscaler clips the sun's highlight on the gold metal (peak 153 before it, 66 after), so its allowance was re-derived to 0.06 (`USD_ROW_ALLOWANCE`). |
| D120 | Found in the base fix: `OpenRenderGraphExternalResourceTests` fails every time since the unification (the gate's ctest in 20261216_225418, 235145, 20261217_001109 and 021458; 3 of 3 alone, about 21.5 s): D3D12 'This API cannot be called on a closed command list', `DeclaredRecordingPass failed to record: invalid vector subscript`, and the exe dies (exit 255, 247 or -1) after the relocation tests' last case ('failed wait, foreign move replaced by a newer one ok'). Not D53's flake (that one passed alone). The Vulkan host tests, which the gate's ctest leaves out, have two more on HEAD's build: `OpenRenderGraphPersistentVulkanHostTests.Relocation` fails every time (10 of 10, about 18.8 s) and `.StagedPlacementKept` sometimes (3 of 10); the same with HEAD's test source. | Fixed 2026-12-17 (base fix 2) | **Fixed (base fix 2):** two causes. (1) A stale test: ExternalResourceTests' exit code is the line of the first failed relocation case (759, which is 247 mod 256), 'a report of a game's blocks, and what it foretold': its Window block is not Released today. CS's 0812173 (2026-12-14) made the block report leave buffers in place unless the mover's shared pool moves buffers (`Mover::SharedBuffersMove`, set by the last `Start`); the case takes its report before it starts the mover with `moveBuffers`. The report was right. The case now starts the mover (off, `moveBuffers`) before the report (`tests/RelocationTests.cpp`). The same case is Vulkan `.Relocation`. The 'closed command list' and 'invalid vector subscript' messages are provoked on purpose (a closed list's Close is rejected; a stale declaration's out_of_range is expected) and fail nothing. D3D12: 5 of 5 runs failed before, 5 of 5 pass after (ctest 195 of 195); Vulkan `.Relocation` 10 of 10 failed before, passes after. (2) A real defect, `.StagedPlacementKept` (line 2766, 'set of every epoch: placed from its layout'): ORG's record of which epoch's graph placed a transient (`g_aliasPlaced`, RenderGraphPersistentStructural.cpp) was keyed by address and outlived its resource. A new transient made at a freed one's address (here a resize replacing the transients) inherited 'placed by another epoch', counted as shared by two epochs ('is used by the graphs of epochs 1 and 0; without a frame placement it gets memory of its own') and was not placed from the layout: memory of its own beside its layout's. A host resizing transients can hit it. Each record now keeps a weak owner and a record whose owner is gone counts as absent (as `g_multiEpoch` already did). 5 of 100 runs failed before (3 of 10 in this row's count); 150 of 150 pass after; Vulkan ctest 63 of 63. |
| D121 | Found in CS3b: demo `instance-pt` failed once with `frame graph build 2 failed ... Replacement lost a required descriptor snapshot: slot 14 read by pass 'LensFlareSourcesPass' (no views)`, rebuilt for `setting upscalingMode, setting pathTracingAccumulate` (run 20261217_024433, the first launch after CS3b's build). 1 of 8 post launches with D117's change, 0 of 4 launches of the pre bundle; not placed. D117 changed how the upscaling pass declares its legacy interop textures (`LegacyInteropUse`, a use with a token, where `LegacyInterop` declared none), the first user of that builder call, so it was a suspect. Cleared by reading, not by a pre reproduction: the failing graph is the path traced one (CLodRayTracing batches in the log), and there `LensFlareSourcesPass` reads only buffers and ray tracing resources (`LensFlarePasses.h`; the depth texture only in raster), none of which the upscaling pass declares; both builder calls also end in the same `addLegacyInterop`. It failed in the second frame after the attach, beside the staged placement replacements (D115, D116's area). In the kept runs: 1 of 39 post launches and 0 of 4 pre launches that rebuilt for those settings. | Open (base; diagnostics added in base fix 2) | Base fix 2, not placed. Ruled out by reading: the slot is almost certainly the sources buffer, `LensFlareSourcesPass`'s only declared view on the path traced graph (`bindings.sources`, 'Lens flare sources', a persistent indexed UAV buffer of GhostFlareManager, not a transient). A recording with no views needs a capture whose `CaptureBindlessViews` found no descriptor slot: rotation, relocation and materialisation all change slots under the backing lock that `Capture` holds, and the setters invalidate the views cache. The other way is a binding made elsewhere (the binding-log replay, deferred sharing, `ClearPassBindings`). The persistent path never fills `diagnosticResourceNames`, so the error named no resource. It now gives the resource id, its backing generation and whether the replaced binding had views (PersistentGraph.cpp), and the direct bind path appends the resource's name (RenderGraphPersistent.cpp). Next: the next occurrence names it. |
| D122 | Found in CS3b's SaveLab launch (run 20261217_044210, `savelab/terrain-grass-post1.renderer.log`): `AsyncStateGraph: artifact 42:0:0 revision=5 generation=51 failed: bad function call`. The material table root then waits on that artifact ("material table root blocker kind=42 ... error='bad function call'"), so `profile.run` did not return within 90 s. It was the fifth launch after a shaders-only preprocess, the first four passed. This is the D8/D45/D74/D103 failure (an empty `std::function` called), seen in the renderer for the first time, not only in the preprocessor. No CS3b change touches the state graph or its artifacts. | Fixed 2026-12-17 (base fix 2) | **Fixed (base fix 2):** artifact kind 42 is `ModulePublication` (BrModulePublicationService). Its producer never calls a `std::function`; the state graph's build did. `StateGraph`'s `FindProducer` (ORGModuleServices `Async/Detail/StateGraphImplementation.h`) returned a raw pointer into the immutable producer table and dropped the table's `shared_ptr` on return. `RegisterProducerNow` replaces that table on every registration, and the replaced one is freed when no reader holds it, so the drain then copied a destroyed registration (`builds.emplace_back(*producer, ...)`): an empty producer ("bad function call"), or, with the memory reused, another kind's producer. A host registers producers while the graph runs: SARP's GrassRuntime and StaticImportRuntime at scene start (the failure was logged as SARP initialised), the preprocessor between its stages (D8, D45, D74, D103). The table now holds each registration by `shared_ptr` and `FindProducer` returns it, so a lookup keeps it alive. Test: ORGModuleServices `tests/StateGraph/StateGraphTests.cpp` races a thread registering producers for other kinds against 20000 builds: before the fix 5 of 5 runs failed (7 to 57 builds with "bad function call" per run, two runs calling the wrong producer); after it 20 of 20 runs passed (400000 builds, 0 failed). Not rerun in SaveLab (seen once in five launches there). |
| D123 | Found in CS3c (W140): on the pre-upscale image `usd-materials` against `usd-materials-pt` measures the `openpbr` row's gold metal 11% brighter in raster than path traced (err 0.103 in each of 6 launches, CS3d runs 20261217_080030 to 081315), where the upscaled image measured 7%. | CS3c | **Not a material defect (CS3d).** Absolute raster/path traced ratios at one exposure (sky pixels 0.998; runs 20261217_081904 sky and sun, 081958 sky, 082047 sun alone, captures kept): the gold metal's upper half is 0.974, 0.972 and 0.963 of path tracing's, its whole sphere 0.81, 0.84 and 0.74; the base row's grey sphere is 0.73-0.75, 0.78-0.80 and 0.46-0.56 whole, 0.87-0.90 on its upper half. Under the sun alone the base sphere's lit cap is 0.98-0.99 of path tracing's and its shadowed side 0 against 0.05-0.10: the floor's bounce light, which raster does not have (no GI; its image-based light is the environment's, W140, D107). The floor itself matches (0.975, 0.96, 0.999). The check normalizes each row by the base row, so the base sphere's missing bounce (it receives more of it than the metal's upper half) reads as a brighter metal. The upscaler hid this: it takes 17% of the metal's light (raster metal/base 1.47 before it, 1.224 after; peak 153 against 63). Nothing to fix in the metal; the `openpbr` allowance stays 0.06, re-derived from these launches (0.103 - 0.05 blend - 0.001 noise = 0.052, plus 0.008 margin) with the reason in `USD_ROW_ALLOWANCE`. Retires with W140's bounce term. |
| D124 | Found in CS3d: a render-thread stall of about 1 s (16 frames of `capture.hdr` converted to RGBA32F on the thread that delivers readbacks; the demo fell to 3.6 frames per second) made the next scene change render without its new casters' sun shadows: `gltf-extensions` and `usd-materials` `base vs transmission/same` failed on `hdr.bin` in every launch (mean_rel about 0.029; the base step's image has no VSM shadows under the spheres; scratch run 20261217_075250, not kept). | Fixed in CS4 (2026-12-17) | Worked around in the capture (the averaging converts and sums on a detached thread, `AccumulateAverage` in `BasicRenderer.cpp`); the base steps then pass in isolated launches. The symptom predates CS3d: CS3c's run 20261217_063102 (one frame, no averaging) failed both scenarios' base steps the same way (mean_rel 0.030 and 0.029), 1 of 19 launches in CS3c; in CS3d, after the move off the render thread, 2 of 23 launches (`gltf-extensions` in the full set 20261217_084725, `usd-materials` in 20261217_093105, mean_rel 0.029 to 0.030), both inside a full demo set, none of 17 isolated launches. The cause in the shadows (VSM page requests or CLod's shadow streaming after a long frame) is not investigated: a hitch of a second in a real scene could leave new casters unshadowed for a frame window. CS3e (read, not run): new casters reach the VSM's cached pages only through the moved-caster window, two frames keyed on transform marks: the add sets `RenderTransformUpdated` (frame N: pages under the previous and current bounds invalidated, the caster drawn into the dynamic layer), and the frame after, `RenderTransformNeedsConvergence` reports it `CLodInstanceSettled` (pages under its current bounds invalidated, the static layer rerendered with it; `BrCLodInstanceChanges.cpp`, `CLodVirtualShadowInvalidateMovedInstancesPass.cpp`). The bounds are read on the GPU from CLod's per-instance tables at those two frames. Nothing invalidates the caster's pages again afterwards, so if its instance data or geometry is not in place in that window (an upload or a load landing late on a stalled or busy machine), the static pages stay cached without it. That fits every occurrence (after a long stall, or late in a full set; never in an isolated launch), but it is not confirmed; no fix made. Next: count the invalidation inputs whose bounds are empty in a failing launch, or invalidate under an instance the first frame its CLod data is drawable (an `added` event from CLod, not the host's transform marks). **CS4: cause found and fixed.** Not load-dependent readiness but a systematic lag: the moved-caster window was keyed on the host's ECS marks, while the GPU reads the instance transforms of the frame's *published* object buffers (`PublishedObjectBufferState`, `kObjectInstanceTransformVariant`), whose write sequence trails the scene sync by about two frames even when idle. Traced (run 20261217_132315, KEEP): at the move frame N the frame bound transform write 6 with 7 written, at the settled frame N+1 still 6 with 8 written, then 7 at N+2 and 8 at N+3. So at N and N+1 both the invalidation and the culling saw the parked transform: the pages under the stage were never invalidated, and the static layer kept them without the caster. Later rows of a scenario passed by luck (the leaving sphere's stale bounds cover the stage). It reproduced deterministically by waiting 40 frames before the first row (run 20261217_124431, KEEP: transmission, volume, dispersion and diffuse_transmission against base at mean_rel 0.029 to 0.030); it hid whenever a graph attach landed in the base step, since a new VSM setup pass instance resets the whole VSM (a scan of the kept runs since CS3d: every failure had no attach in the base step). Experiments that ruled the rest out: no moved-bitset mark (fail), a dummy input when empty (fail), an extra prepare (fail); repeating the settled inputs at N+2 (pass) and nudging the caster a frame or more after the move (pass). Fix (`BrCLodInstanceChanges`, now one object for every build, `Renderer::m_clodInstanceChanges`): each frame, before the frame graph updates, `BeginFrame` takes the write sequence the frame's published instance transforms hold; an object written (moved, or its convergence upload) is reported moved every frame until that sequence covers its last write, then settled once. So the dynamic draw and the invalidation always use the transforms the GPU reads, and a skipped version cannot lose the old bounds (each frame invalidates its own bound previous and current bounds). CLod's contract (`CLodInstances.h`) now says "changed" is as the frame's GPU work sees it; CLod's code is unchanged. Proof: the deterministic repro passes (run 20261217_133146, KEEP), and the full default demo set passes twice (runs 20261217_134755 and 20261217_141404, KEEP; the first had one A/A-noise miss elsewhere, `custom-surface` p99_abs 0.06503 against 0.065). |
| D125 | Found in CS3d: the gate's raster-against-path-traced pass on the image before the upscaler (`check_split_by_upscaler`, D119) passed on only the checks named raster against path traced and dropped the rest, failures included. `check_kind_mix` finds its spheres from the steps' changed tile columns; on one noisy pre-upscale frame every column changed ("found 1 changed column runs [(1, 64)], expected 4 mixed spheres"), so it added no raster-against-path-traced check and `kind-mix`'s raster against path traced was never judged in CS3c (run 20261217_073046 shows only the upscaled INFO rows; reproduced with one frame, run 20261217_092126). | CS3d | **Fixed in CS3d:** with a path traced twin, a pass that judges no raster-against-path-traced check fails (`demo <check> raster vs pathtraced`, naming the dropped failures). The 16-frame mean lets the sphere search work; judging the brush row then needed W165. |
| D126 | Found in CS3d: `gltf-extensions-pt` logs `Failed to set DLSS constants` once per launch, now with the result: `Streamline result 27 (frame index 1, viewport 2)`, `eErrorDuplicatedConstants` (first misread as `eErrorInvalidParameter`; run 20261217_092946). It comes at the second frame after the switch from configuration 1 (Ray Reconstruction) to configuration 2 (DLSS), before the scenario's first step; the configuration sequence is the same as in passing launches. Over every path traced demo launch in the kept gate runs of 2026-12-17: 0 of 77 before CS3d's W11 build, 7 of 33 after (`gltf-extensions-pt` 5 of 7: runs 20261217_084725, 091515, 092655, 092756, 092946, not 093105; `kind-mix-pt` and `usd-materials-pt` once each, run 095700, viewports 9 and 2; the full set 093105 had none in 12). Every step of the scenario passes; the gate fails it on the logged error. | CS3d | **Fixed in CS3e.** Result 27 is `eErrorDuplicatedConstants`, not `eErrorInvalidParameter` (25; `sl_result.h` counts from `eOk` 0 with a comment line in the enum): Streamline refuses a second, different set of constants for a viewport's latest frame index (`ViewportIdFrameData<3, true>`). The frame index was the `UpscalingPass` instance's run count (`++m_runs`), so every graph that replaced a configuration's post epoch started again at 1 on the same viewport. In every path traced launch, build 2 (configuration 2) is followed at once by a `frame placement 1` rebuild of host epochs 1, 3 and 4 (the Visibility Buffer left for its attach). If that replacement attaches after configuration 2's first evaluation has recorded frame index 1 and before its second, the new pass's first run sets frame index 1 again with other constants. Kept runs: before CS3d, 69 of 69 path traced launches recorded configuration 2's first evaluation before build 3 attached (median 124 ms after configuration 2's attach, the attach waiting behind that first evaluation's 80 ms feature allocation); after it, 6 launches attached build 3 first (34 ms) and all 6 failed. One more failure (`kind-mix-pt`, viewport 9, run 095700) came from a later configuration by the same mechanism: build 12 replaced host epoch 3 after configuration 9 had evaluated, and the new pass set frame index 1 again. The capture's averaging does nothing before the scenario's first capture, so it does not explain the shift; which CS3d change moved the attach was not bisected (no CS3c exe remains). A replacement after one frame on any viewport, or a configuration sharing a feature (`m_sharesFeature`), had the same exposure, and a replacement after two or more frames set a stale frame index without an error. Fix: the frame index counts the viewport's evaluations (`UpscalerConfiguration::Feature::streamlineFrameIndex`, under the Streamline lock), monotonic across replacements and shared features; the error, if it comes back, also logs the pass's run (`UpscalingManager.cpp`). After the fix: 0 errors in 37 path traced launches (the full set 20261217_111804's 12; `gltf-extensions-pt` 10 times; `gltf-extensions-pt`, `kind-mix-pt` and `usd-materials-pt` 5 times each, runs 120115 to 120831), against 7 in 69 after CS3d's build without it. None of the 37 attached build 3 first, though, so the race itself was not exercised after the fix (at CS3d's 6 in 69, 37 launches without it happen about 2% of the time), and the pre bundle cannot replay these scenarios (all three are post-only). The fix rests on the mechanism, not on a measured contrast. Separately, the ahead allocation fails with `eErrorInvalidParameter` (25) in most preparations (D127). |
| D127 | Found in CS3e (reading D126's logs): the upscaler's ahead allocation (`UpscalingManager.cpp`, the preparation worker's `slAllocateResources` with stand-in tags and constants) returns 25, `eErrorInvalidParameter`, in 597 of the kept runs' 3192 preparations (2595 allocate); every kept configuration is quality 0, so quality does not separate them. In D126's failing launch both configuration 1 (Ray Reconstruction) and 2 (DLSS) failed it. A failed one leaves the feature to its first evaluation, which allocates on the recording thread (about 80 ms in the path traced demo launches: configuration 2's first evaluation), the stall the ahead allocation exists to avoid. | CS3e | Open, not investigated: which parameter Streamline refuses (the stand-in tags' formats or extents, the options, or the constants' frame token, index `0x80000000 + serial`). Outside materials. **CS4, diagnosed further (not fixed):** it is not a fifth of preparations at random but the first two of every launch. Over the kept runs (3,194 outcomes): serials 1 and 2 fail every time (405 and 394), every later serial succeeds (2,595 of 2,595); by feature, the first preparation of each kind fails and every later one of that kind succeeds (the two can't be told apart: in every launch the first RR and the first DLSS preparation are serials 1 and 2). A failure returns in 1.5 to 4.5 ms, a success allocates in about 50 ms. With Streamline's verbose log (`BASICRHI_STREAMLINE_LOG=1`, run 20261217_141314, KEEP) the failing call logs nothing of its own: configuration 1's shows only the deprecation warning for `slSetTag` and `validateCommonConstants` warnings (`jitterOffset`, `cameraPinholeOffset`, `cameraPos` left invalid), configuration 2's nothing; configuration 3's goes straight to NGX feature creation. The tags, sizes and options are the same in failing and succeeding calls, and configuration 2 (DLSS) can fail after configuration 1 (Ray Reconstruction) has evaluated and allocated (run 20261217_133146: 13:31:51.79 against 51.97), so one feature's first evaluation does not help the other. Likely: Streamline refuses `slAllocateResources` for a feature until that feature has been evaluated once in the process (its first `slEvaluateFeature` sets up state the allocation reads). Next: allocate configuration 2 ahead twice (the second after configuration 1's first evaluation of the same kind) or switch to `slSetTagForFrame` with `eUseResourceTaggingForFrame` and constants on the allocation's own token, and see which call first succeeds. |
| D128 | Found in CS4 (D124): every rebuild of the frame graph epoch that holds the virtual shadow maps resets them. The setup pass keeps the previous clipmaps in its instance (`VirtualShadowMapSetupPass::m_previousClipmapInfosValid`), and a new graph makes a new instance, so the first frame after the attach treats every clipmap as new ("no previous state") and every cached page is rendered again. A launch rebuilds that epoch 6 to 8 times (`gltf-extensions`, run 20261217_133146: a scene change, two upscaler configuration changes, a stale alias placement, two frame placements, two readback capture sites). | CS4 | Open, outside materials (VirtualShadows). A cost per rebuild (a full shadow rerender), and it hid D124: every failing launch had no attach in its base step, and an attach there reset the stale pages away. Fix: keep the clipmap history (and the page table it describes) in the module's persistent state, not the pass instance, so a rebuilt graph continues it; reset only when the clipmap layout changes. |
| D129 | Asked in CS4: is the `frame placement 1` rebuild after a configuration change unnecessary? Not under ORG's design, but it doubles the change's rebuilds. The sequence in every launch (run 20261217_133146, `gltf-extensions`): the configuration change rebuilds epochs 1 to 4 (build 2); ORG proposes a frame placement from the built graphs' summaries (placement 1); one epoch rebuilds for stale alias placements (build 3); then the epochs the proposal changes rebuild to adopt it, all attaching in one frame (build 4, "why: frame placement 1"; `HostFramePlacement.h`: "the application builds the epochs a proposal changes for it (BuildForPlacement), stages them, and attaches them together, which adopts it"). Each rebuild costs 80 to 120 ms on the build thread and, through D128, a shadow reset. | CS4 | Open, outside materials (ORG). Needed while a layout can only come from built graphs: a new resource set has no places until a build has declared it. Avoidable by placing inside the build that changes the resources (propose from the staged graphs' declarations before they compile, so one build both changes and adopts), or by having the proposal keep the places of resources whose keys did not change so that only new ones wait. Not worth it until D128 is fixed: the shadow reset is the larger cost of each rebuild. |
| D130 | Found in CS4 (W10's diagnostic): a `capture.hdr` without `average` converts each frame to RGBA32F and writes its files in the readback callback (`BasicRenderer.cpp` `OnFrameRead`), on the thread that delivers readbacks (the render thread, `ProcessCompleted`): 9 files of 2560x1600 RGBA32F stall it about 0.6 s per capture step, and every readback answered after it waits as long (the 43 slow answers of run 20261217_141404, 551 to 1432 ms, all within 100 ms after such a write). | CS4 | Open, the demo's capture tooling (not a renderer path). The averaged capture was moved off that thread in CS3d (D124's workaround); the single-frame path was not. A stall of half a second before every step also changes what a scenario measures (D124 first showed after such a stall). Fix: convert and write on a detached thread as `AccumulateAverage` does. |
| D47 | With a `Field` source registered, the reflection-hit classification threw "Pipeline initial uses Materials::Evaluation::ComposeCommands but its pass did not declare it" (demo `reflections`, every launch): OP7.6a's classification shaders read the compose buffers behind a root constant, and the hit classification (`Options::compose` off) declares none. | Fixed 2026-12-14 (OP7.6a) | `materialClassify.hlsl` and `composeList.hlsli` read the compose buffers through `OptionalResourceDescriptorIndex`: a classification without `Options::compose` leaves them unbound and never reaches the reads. Found by the stage gate (run 20261214_201739). |

**Workarounds.** Each row is something done to get past an obstacle rather than the design the plan wants, kept so it can
be addressed later. A stage that adds one adds its row in the same commit. Design choices the owner accepted are not listed.

| # | What and where | Why it was needed | Proper fix | Added in |
|---|---|---|---|---|
| W1 | Module publication resolvers bind their fallback before the first publication: `PublishedStateResourceResolver::UseFallbackBeforeFirstPublication`, set on every family by `BrModulePublicationService`. The first publication is then a membership change, like a growth. | SARP builds its first graph before any module post. A declared published resolver with no published state had no member, and a scalar use needs one: the commands' `IndirectArguments` use threw `Resource use is not scalar`. Not the resolver default: for every published resolver, ProceduralWind's view tokens taken from a fallback lost their slot when the published backing replaced it. | Make "no publication yet" a declared state a graph builds against: a default version per family posted at registration (empty, at the growth policy's minimum), or a build that waits for the family's first post. Then remove the flag. | OP6b.3b |
| W2 | `shaders/Include/slab/surfaceContributor.hlsli` forwards to the module's `MaterialsShaders/include/materialSurfaceWrite.hlsli`. Only hair's `hairSurfaceWrite.hlsli` includes it. | OP5c.1 moved the contributor write into the module, but hair's files belong to the hair session. | A hair-session commit includes the module's file and deletes the forwarder. **Closed 2026-12-16 (CS1):** hair's `hairSurfaceWrite.hlsli` includes `MaterialsShaders/include/materialSurfaceWrite.hlsli` directly, and `shaders/Include/slab/surfaceContributor.hlsli` is deleted. | OP5c.1 |
| W3 | `OldPathCounters` (`Builtin::MaterialPrograms::OldPathCounters`, `oldPathCounters.hlsli`, read back by `BrMaterialProgramTable`): counts pixels that still reach a non-program evaluation path. Since OP6b.3c a `gpuModified` host family reset in place after each readback. | A diagnostic for the cutover, kept while non-program paths can still be reached. | **Closed in OP7.3:** the counters, `oldPathCounters.hlsli`, the readback and every call site are deleted with the last paths they counted (the terrain hit shading). | Stage 14a |
| W4 | `RenderGraph::RemoveExtension` keeps the extension's kept state; only `GraphHost::DropKeptState` or the host's end drops it. | BasicRenderer removes and re-adds every extension whenever its extension set changes, so dropping at removal would lose the AVBOIT fit at each change. | BasicRenderer updates its extension set incrementally (unchanged extensions are not removed), and `RemoveExtension` drops the state. | OP6b.1 |
| W5 | No write journal in either publication service (`DefaultModulePublicationService`, `BrModulePublicationService`): writes patch a CPU image per family and every version uploads the whole image. | The simplest correct first version. | A journal of writes per version: a new version copies the previous one on the GPU and uploads only the patched ranges. | OP6b.1 (default), OP6b.2b (BasicRenderer) |
| W6 | The material tables' startup fallbacks (`MaterialManager`: one-element `CreateIndexedStructuredBuffer`s for `PerMaterialCB` and the coverage rows, contents unspecified), bound until the first material state is published. | The tables' resolvers need a resource before any state exists. | As W1: the material state publishes a declared empty first version, and the host-made placeholders go. | Before OP6b; off `DynamicStructuredBuffer` in OP6b.3c |
| W7 | Coverage rows built from a material description (no program) stay on UV set 0; only program rows carry their coverage set (`BuildCoverageRow`). | OP6.1 added the set for programs; the description path was on its way out. | Delete the description path's coverage rows with the description path, or give them the set from the description. **Closed 2026-12-16 (CS2):** `br::render::DescriptionCoverageUvSet`: the base colour texture's UV set, else the opacity texture's; `DescriptionMaterialCoverage` and `MaterialManager`'s `DescriptionCoverageRow` (through the upload signature's `descriptionCoverageUvSet`) carry it, and the micromap key with it. Both reads use the one set (W160). | OP6.1 |
| W8 | Program instance ids are instance-row indices: `ProgramRuntime::AddInstance` returns the row the host stores and the binding table names. | The runtime was lifted out of the host's table, which already keyed instances by row. | **Closed in OP8.4:** `materials::InstanceHandle` (row and generation, `ProgramRuntime.h`): `AddInstance` returns one, every call takes one, and a handle whose row was freed (its generation moved on) is refused by every call (false, `kNoProgram`, an empty result) instead of naming the row another instance took; releasing a live instance with no use still throws (a host's bookkeeping error). `ProgramRuntimeTests` (`TestStaleHandles`) checks the refusal. BasicRenderer stores handles (`BrMaterialPrograms`); instance-row words carry `Row() + 1`. | OP6b.2a |
| W9 | A freed instance row is reused only after a fixed 8 commits (`BrMaterialProgramTable::kInstanceGraceCommits`). | Frames still bind older posts for a few frames, and footprint words for a row are read back a few frames after they are written. | Free a row when the last frame that binds a post naming it completes, from the publication's acknowledgements, instead of a commit count. | OP6b.2b |
| W10 | The program table asks its after-graph readbacks (footprints, record cursor, pixel counts) again after 16 commits without an answer. | C9: a capture asked for just before a rebuild can wait seconds and answer with old contents (D12). | **Kept in CS4, with a diagnostic:** `ReadbackCaptureService` now warns when an after-graph capture is answered more than 500 ms after its request ("... answered N ms after its request (k submission(s); C9)"). In the second full default set (run 20261217_141404, KEEP) 43 answers in 10 of 52 launches took 551 to 1432 ms, every one within 100 ms after a `capture.hdr` write (D130: the delivery thread writes the capture's files in its callback, and the answers behind it wait), each in one submission; none at a rebuild. C9 as D12 saw it (a rebuild just after the request) did not recur, so its cause is still unknown and the retry stays. Fix C9 in `ReadbackCaptureService`, then drop the retry. | Before 14a (D12) |
| W11 | The module's shaders name the primary classification's exports (`Materials::Surface::<plane>`), whichever classification runs them. For the hit classification, `materials::evaluation::Pass::Declare` makes each surface plane it declares under a host name (`br.reflection-hits/*`) also answer to the primary's export name (`NameUse`). | Slot aliases from the module's bindings give the hit planes the name `Materials::RayHits::Surface::<plane>`, which no shader reads, and the shaders have one name per plane. | **Closed in CS3d:** the module's shaders read neutral slots (`Materials::Slot::<plane>`, `surface::SlotName`); every `materials::evaluation::Pass`, the primary's included, declares its own classification's export (`Options::classification`, `surface::ExportName`) and maps it to the slot with `NameUse`. No pass renames a plane to another classification's export, and no slot is an export. The evaluation buffers (`Materials::Evaluation::*`) still took the primary's names under the hit pass's renaming until CS3e, which gave them the same treatment: the module's shaders read `Materials::Slot::Evaluation::<leaf>` (`evaluation::SlotName`), and each pass declares its own classification's export of each buffer (`ClassificationExportName`; `BinRecordWords` is the program storage's one) and maps it to the slot with `NameUse`. BasicRenderer's hit host names are unchanged (`BrRayHitResourceName` maps `Materials::RayHits::Evaluation::<leaf>` to `br.reflection-hits/Materials::Evaluation::<leaf>`). Classification-relative slot names: the module declares its passes' surface slots per classification (a slot name the pass maps to its classification's export), so no pass renames a plane to another classification's export. | OP6b.3c |
| W12 | The gate harness's pre side (SARP `scripts/materials_gate.py`, `PreSide`) renames the deployed and runtime `shaders` and `MaterialsShaders` links and puts junctions to a kept bundle in their place while a pre exe runs, restoring them afterwards (and at the start of every invocation, after a crash). Since OP6.5 it also swaps the deployed program archive's dispatch sets (`displacement_set.txt`, `coverage_set.txt`; `PROGRAM_SETS`) for the ones `pre-snapshot` kept, so a pre host seeds its dispatches from the preprocess of its own code, not the stage's (OP6.4's gate: a pre SaveLab launch grew its displacement dispatch at runtime and compiled `ReyesPatchRasterCS` because the post preprocess's set numbered its cases differently). | The renderer finds its shader trees next to its executable, with no override, so a kept exe of the previous stage would compile the current shaders. | A shader root override (an environment variable or argument read where the renderer and the modules register their shader roots), so a pre exe points at its own trees and nothing is renamed. | OP6b.4 (harness) |
| W13 | The module's helpers that name host resources (`materials::surface::TargetNames`, `WriteInterfaceResources`, `DeclareClosureLighting`) take the host's plane names from a process-wide setter, `materials::surface::SetHostNames`, which `BrModuleHost`'s constructor calls with `BrSurfaceHostName`. | Hair's `RegisterBrHairShaderInterfaces` (another session's file) calls `WriteInterfaceResources()` with no host argument, and the lighting passes call `DeclareClosureLighting` from code that has no module or bindings at hand. | The callers pass the host's naming (or the module's bindings), or the shader interface service maps the module's export names to host names when a pass declares the interface, and the setter goes. **Closed 2026-12-16 (CS1):** `materials::surface::SetHostNames` and its process-wide state are gone. `HostName`, `TargetNames`, `WriteInterfaceResources`, `RecordWriteInterfaceResources` and `RegisterShaderInterfaces` take a `HostNaming` (empty: the export names), and `ClosureLightingUse::naming` carries it into `DeclareClosureLighting`. BasicRenderer's callers pass `br::render::BrSurfaceHostNaming()` (`BrSurfaceNames.h`): `BrModuleHost`, the deferred, specular IBL and stochastic lighting passes, RT reflections and hair's `RegisterBrHairShaderInterfaces`. W11 (classification-relative slot names) is separate and stays open. | OP6b.4; OP6b.5 kept it: the program host interface (`materials.program.host`) gives these call sites no host to ask; they name surface planes, not program storage. |
| W14 | Class 2 content has no mask: no content path bakes coverage masks. The SARP preprocessor's micromap bake prints an `error:` line for class 2 alpha-tested materials and their micromaps classify the class 1 projection; at runtime `MaterialManager::ApplyContentCoverage` logs an error per row and counts it ("class 2 rows with no mask"), and the row runs as the projection. `materials_gate.py` fails the preprocess on a non-zero "2 bakeable" count and a SaveLab launch on a non-zero "class 2 rows with no mask". Masks are baked only for scripted bindings (`material.program`, before the bind, from the textures' CPU twins). | No importer emits class 2: description graphs are class 0 or 1 by construction (SaveLab and the demo scenes count 0 class 2), so a content bake would have no content to run on or test. | The preprocessor evaluates each class 2 content coverage with `slab::mg::BakeCoverageMask` over its decoded textures (`CpuTextureSampler` reads processed caches), writes the mask beside the micromaps keyed by the coverage identity, bakes the micromaps from it, and the renderer loads the mask when it binds the row, failing loudly when it is missing. | OP6.2b |
| W15 | A programmable coverage's raster sample (`CLodShaders/include/clodRasterSample.hlsli`) has no vertex colour and no tangent frame: a coverage slice reading `COLOR0` reads nothing (the input is not offered), and its normal is the geometric one from the sample's position gradients, faced to the main camera (in shadow views too). A row whose coverage buckets' five pipelines (visibility, single-view visibility, VSM; software visibility and VSM) are not all Ready stays in its own bucket under the description's row test, so it draws with the class 1 coverage until then. Rays still test the row (OP6.3c). | The raster clusters carry no colour stream, and a tangent frame per pixel would cost every alpha-tested bucket an interpolant; no class 3 fixture or content reads either. Holding a row back invisible would make an unbound program's card disappear. | Add the colour stream to the sample (`CLOD_RASTER_SAMPLE_COLOR`) and a tangent request when a coverage slice reads them; hold a row until its buckets are Ready if the switch from the row test shows. **Closed 2026-12-17 (CS3b):** `CLOD_RASTER_SAMPLE_COLOR` and `CLOD_RASTER_SAMPLE_NORMAL` (the interpolated, skinned vertex normal turned toward the rasterized side, in shadow views too) in the hardware, software and ray samples; asked for when a coverage slice reads colour, a normal or a tangent frame, so `COLOR0` reads the stream and normal maps get the shading's cotangent frame. The hold until Ready is not built: no fixture shows the switch. Fixture `vertex_stream_coverage.mtlx` on `streams_card.glb` (gate `coverage-streams`, deferred and path traced, and `coverage-streams-sw`) keeps the card's top right quarter in all three samples. Single-stream variants keep the upper half (colour) and the right half (normal), so each stream is read (runs 20261217_042416, 043048 and two scratch runs). | OP6.3b |
| W16 | A ray hit on a programmable coverage (class 3) runs the program only where the pass's pipeline holds the program table's coverage dispatch (`MaterialsPrograms/c_<id>.hlsli`, `MATERIALS_COVERAGE_DISPATCH`; `clodHostRayMaterial.hlsli`). Elsewhere the hit tests the row's class 1 projection: in every ray pass between a bind that grows the dispatch and the graph build that redeclares the pass (`RendererFrameUpdate.cpp` asks for one). The path tracer's part (its any-hit shaders and inline shadow rays) closed in OP6.3c2: its library takes the dispatch too. The hit's raster sample has the cone's gradients (UV footprint along both axes, triangle edges scaled to the cone's width), and its normal is the interpolated vertex normal turned toward the side the ray hit (W15, closed in CS3b). | A rebuild is the only point a pass's pipeline changes. | A ray pass could build the next dispatch's pipeline in the background and switch when ready, as CLod's displacement variants do. | OP6.3c1 |
| W17 | The path tracer tests class 3 coverage in its generic any-hit shaders (`PathTraceRadianceAnyHit`, `PathTraceShadowAnyHit`) through the coverage dispatch's switch, not in an any-hit per coverage program. | A hit group is chosen per TLAS instance (CLod's `rayTracingSceneBuild.hlsl`: 0 general, 2 terrain), and an instance's clusters can hold several material rows, so a per-program any-hit is exact only for single-material instances and needs a per-instance contribution CLod would take from the host. The shadow rays are inline anyway (0.6 ms cheaper than any-hit through the table), so they need the switch whatever the radiance rays do. | Per-program any-hit groups for single-material instances, through a host hit group offset per instance, if content brings several class 3 programs and the switch shows up. OP6.3d measured it not mattering now: the coverage card filling the view, `PathTracePass` 6.49-6.57 ms with the class 3 program through the switch against 7.21-7.27 ms with the class 2 program's mask (the dissolve clears more of the card than the mask, so class 3 is cheaper here, not dearer); the switch holds one case, and SaveLab has no class 3 rows (imported content is classes 0 to 2). | OP6.3c2 |
| W18 | A program has no displacement bound of its own. The host supplies it per binding: `MaterialProgramBinding::displacementBound`, which `MaterialManager` takes from the library's `DisplacementBound` (max(\|min\|, \|max\|) of `br_openpbr_surface`'s displacement range) and the demo's `material.program` from its `displacement_bound` argument (default 0). The row record's displacement entry carries it (`.w`), and it sizes the Reyes bounds and decides Reyes candidacy (`ClodHostHasMeaningfulDisplacement`: bound > 1e-5). | The bound is a property of the displacement slice's range, but programs carry no range metadata; the converter knows it, so the binding carries it. A program bound through `material.program` without the argument displaces with bound 0 and is no Reyes candidate. The demo cannot take it as content does (OP6.5): a MaterialX document's displacement is any graph port (`displacement` or `displacement_vector` on `br_material`), with no range like `br_openpbr_surface`'s, so only a bound derived from the slice serves it. | The compiler derives a bound from the slice (the output's range, or a conservative bound from its nodes) and stores it in the program's metadata. **Closed 2026-12-16 (CS1):** the bound is derived from the program's displacement slice per instance: `slab::mg::DisplacementBound(program, instance)` (`MaterialProgram.h/.cpp`) evaluates the instantiated slice by interval arithmetic (constants, conversions, arithmetic, `min`/`max`, `absval`, `clamp`, `mix`, `remap`, `smoothstep`, the `if*` ops as a hull; anything else, a texture sample included, is unbounded until clamped; a vector's length), and `ProgramRuntime::DisplacementBound(handle)` keeps it per instance (`NoteInstance`, `CopyInstance`). `MaterialProgramBinding::displacementBound`, the library's `DisplacementBound(OpenPBRSurfaceArguments)`, `MaterialManager`'s bound lines and the demo's `material.program` `displacement_bound` argument are gone; `BrMaterialPrograms` writes the runtime's bound (0, no Reyes candidate, where the slice has none, with a `Register` warning). Content and terrain give the same bound as before (the library's formula is what the interval gives for their `mix`/`clamp` slices); the demo's scripted displacement binds, bound 0 before, now get theirs. Tests: `ProgramRuntimeTests` (instance bound, no bound without displacement, per-instance values, an unclamped image unbounded). | OP6.4 |
| W19 | `MaterialBaselines.cs`' displacement layout sets `clodDisableReyesRasterization` false again in each raster mode, after the mode's switch back from path tracing has settled. | The pre bundle (OP6.3d) has D28: the layout's setting, made while the demo starts path traced, was lost when raster came back. With D28's fix the second write is a no-op. | Dropped in OP6.5: the pre bundle has D28's fix. | OP6.4 |
| W20 | `materials_gate.py` judges its Reyes scenarios (`REYES_TIES`: `displacement`, `displacement-rays`) with `reyes_tie_pixels_max` = 8: a surface plane may differ in up to 8 pixels where the frame's depth is byte-identical. | D29: Reyes micro-triangles meeting at equal depth tie in the visibility buffer, and which one a pixel keeps varies between launches of one exe (one pixel per capture in OP6.4's launches). | Make the Reyes visibility tie-break deterministic (D29), then drop the rule. | OP6.4 |
| W21 | A program's raster key (OP6.5) moves a row's clusters through the row record's `forwardBuckets`, the entry forward and coverage buckets use (`BrMaterialProgramTable::CommitKeyBuckets`, `SetRowRasterKeys`; `clodHostMaterial.hlsli` `ClodHostRasterBucket`): the mesh's own record keeps the material's bucket, and Reyes patches keep it. The key applies to rows whose program neither blends, displaces nor has programmable coverage, and whose material neither blends nor displaces. | The record's bucket is interned per drawing mesh and material when the mesh registers (`ComposeRuntimeRasterFlags`), before a program binds, and a row's program can change after. A blended material draws in the transparent phases, which the bucket does not choose (D26). | The record's bucket composed from the bound program's key when the program binds (re-interning the mesh records of the row), so no remap entry is needed; with D26, the phases too. | OP6.5 |
| W22 | Composition is process-wide (OP7.1): when the process has registered overlay sources, every program bin, ray-hit variant and path tracer program compiles with `MATERIALS_KERNEL_COMPOSE`, the overlay dispatch (`MATERIALS_OVERLAY_DISPATCH`, `MaterialsPrograms/o_<id>.hlsli`) and the capacity of the largest overlay plan (`AppendOverlayDefines` in `BrMaterialPrograms.cpp`); a pixel of an instance that has not opted in reads its row's overlay record, finds none and keeps the program's form. The plan's per-row compose variant, built when a row with opted-in instances binds, is not built. | One set of pipelines per program, whatever instances opt in later: a per-row variant would compile when an instance opts in at run time (an on-demand compile) or need the preprocess to know the opt-ins. The cost is one record lookup per pixel of every program in a process with sources, and the larger kernel. SARP registers no source, so its programs, defines and preprocess are unchanged. | A compose variant per bin, keyed by whether any instance of the bin's rows opts in, preprocessed from the opt-ins the content declares (OP7.4's terrain sources and SARP's blending list, when OD31 opens it). Measure first: the demo cost case `blend` reports the composed pixels' cost. | OP7.1. **Closed in OP7.4:** only rows with an opted-in instance compose, through their program's compose variant (`slab::mg::ComposeProgram`, `BrMaterialProgramTable::EnsureComposeVariant`/`RetargetRow`); every other program compiles without the compose step. Demo cost, post: `blend-off` (a source registered, nothing opted in) `EvaluateMaterialGroups` 0.739/0.740 ms against `blend-nosource` 0.752/0.746 ms, `PathTrace` 7.50/7.58 against 7.50/7.55 (equal); pre (OP7.3, process-wide compose) 1.13/1.11 ms and 8.23/8.13 ms. SaveLab registers the terrain source and opts nothing in: census `EvaluateMaterialGroupsPass` pre 1.063/1.079, post 1.112/1.104 ms (+2.3%, under the rule); terrain pose within the pre spread. |
| W23 | The overlay source registry is process-wide and sealed at the first program compile (`RegisterMaterialOverlaySource` refuses once `MaterialOverlaySources` has been read): the sources' shapes are compile options of every program (program identity) and the dispatch file is generated once. A host registers its sources at startup (the demo: `demo.ground`, before the example kinds). | As W13: there is no renderer-scoped registry yet, and a source added later would change every program's identity and need every pipeline rebuilt. | A registry per renderer (with the kind registry, W13), and program identity keyed by the source set, so a later source rebuilds through the preprocess. | OP7.1. **Closed in OP7.4:** `RegisterMaterialOverlaySource` registers at any time (the set is copied on write with a revision; the dispatch is rewritten per revision), and a program's identity no longer depends on the source set: content and scripted programs compile without overlays; only compose variants carry the plans. The registry is still process-wide (W45 for what that costs). |
| W24 | Forward and AVBOIT shading, coverage buckets and contributor programs do not compose (`ForwardDefinesFromBin`, `CoverageDefinesFromBin` and `RegisterContributorProgram` strip the overlay defines): an opted-in instance drawn in a transparent phase, or its coverage, shows the program alone. | The blend sources of OP7 (terrain, decals) apply to opaque surfaces; composing a transparent surface over a field source has no use yet and would add the overlay dispatch to every forward pipeline. | Compose in the forward kernels when a transparent program opts in (a defined use first). | OP7.1 |
| W25 | Contributors (grass, hair) do not compose: their programs are registered without the overlay defines, and the grass inline block has no overlay record. | Contributors evaluate through their own storage (inline blocks, the hair session's files); a grass blade into terrain is a contributor-side policy, not an overlay. | Overlay records for contributors when a contributor needs a source (grass into terrain, OP9). | OP7.1 |
| W26 | Terrain programs and providers are registered by BasicRenderer's terrain integration, not by the terrain module (OD29): the module ships its graph document and provider HLSL, the host injects them into the Materials runtime. | ORG-TerrainRVT must not link `ORGMaterials` (no module-to-module dependency on BasicRenderer's in-tree plugin). | OP8's provider API: a module declares its providers and documents through ORG and the Materials module picks them up. | OP7.2 **Closed in OP8.2:** ORG-TerrainRVT ships `terrain_providers.mtlx` (its three nodes as `nodedef`s with `brhlsl` implementations over `terrain_material_nodes.hlsli`, `brresources terrain.sampling`); BasicRenderer only passes its path and shader root to `materials::RegisterProviderLibrary` (`RegisterBrTerrainProviders`) and maps `terrain.sampling` to the module's sampling resources. `ContentProgramProviders` is the `Providers()` snapshot; its terrain block is gone. The terrain graph stays C++ (W90). |
| W27 | `OverlayDomain::Screen` sources can be registered and are dispatched under `MATERIALS_OVERLAY_SCREEN`, but no kernel defines it until OP7.5's accumulation pass; a registered Screen source composes nowhere. | The domain belongs to the registry's shape (OP7.1); its producer is OP7.5. | OP7.5 defines `MATERIALS_OVERLAY_SCREEN` in the primary-visibility kernels that read the accumulation. | OP7.1. **OP7.5 (R0):** decals do not use a `Screen` source: the screen overlay composes through the compose pass after evaluation (`Stage::Compose`), so `MATERIALS_OVERLAY_SCREEN` stays undefined and a registered `Screen` source still composes nowhere. Open: OP7.6 removes the domain or routes it through the compose pass. **Closed in OP7.6a by removal:** `OverlayDomain` and `OverlaySourceDesc::domain` are deleted with the screen overlay path (Materials_Decal_Review.md); every overlay source is a world-position source composed by the compose pass. |
| W28 | A custom surface node's declared shape (`SurfaceShape`) may only be one Slab closure, with or without a glint (OP7.2); any other shape is refused with a diagnostic and the material renders as its proxy. | The compiler, the fit's reference and the generated binding treat a node's surface as one leaf, as they do a field surface; terrain, the first user, needs exactly that. Several closures need the leaf to become a Mix cluster in the shape count, the reference and the binding. | Shapes of several closures (a Mix of declared closures, then covers) when a user needs one. | OP7.2 |
| W29 | The RVT bake calls the `terrain.surface` provider's function (in a `Field` context, no RVT read) instead of compiling the terrain program's surface slice. | The terrain program is the node and a `blend_height`: its surface slice is the provider's function, so the images are the same, and compiling programs into the terrain module's bake pipeline would need a bake pipeline per terrain program from the host. | Compile the terrain program into the bake when the terrain graph is more than the node (OP9's `land` function). | OP7.2. **Closed for the graph form in OP9.4:** with `BR_TERRAIN_FORM=land` the RVT bake (`TerrainRvtGenerateMaterialPagesPass`) compiles the land program's surface slice inline (the terrain module's host bake, `terrain::Options::rvtBake`; BasicRenderer's `shaders/host/terrain/terrain_rvt_bake.hlsli`, a `Field`-like host with the texel's world position and gradients, no RVT read) for the bake row (terrain set 0, the geometric displacement's sample flags). The custom-node form keeps the module's own bake, which is the provider's evaluation, as before. |
| W30 | `materials_gate.py` `check_blend` judges the raster `custom-surface` scenario's `w1` against `ground` (the Mix at weight 1 against the custom node alone) with the deferred profile's tile terms (`tile_mean`, `tile_p95`, `tile_max`) widened by that launch's history noise, measured as `w0` against `none` (equal surfaces). The blend scenarios keep the profile (only `mean_ratio` widened, as before). | The steps rebind the sphere between programs, and the raster HDR of two steps differs by their temporal history across the frame, not by the surface: in OP7.2's runs `w0` against `none` measured tile_max 0.032-0.042 with byte-identical surface planes, over the profile's 0.033, while `w1` against `ground` had identical surface planes and tile_mean 0.0011 (profile 0.00083). Path traced, the same pair is within 1e-4. | Captures whose history does not depend on the steps before (a history reset per capture, or the deterministic capture settling the history), then drop the widening. | OP7.2 |
| W31 | The terrain program's binding asks for three host behaviours no content program has (`MaterialProgramBinding::reyesGeometry`, `hostRayHits`, `hostEvaluationDebug`; `MaterialManager.cpp` sets them for the terrain graph): its Reyes geometry variant is made though it has no displacement slice, and the Reyes fetch (`materials_program_pixel.hlsli`) displaces a patch whose row has no program displacement through the fixed terrain displacement, which reads the material row (`MaterialInfo`: `geometricDisplacementEnabled`, `heightUvSetIndex`); its rows get no ray hit bin, so reflection hits keep the terrain hit shading (`TERRAIN_SECONDARY_HITS`) and the path tracer its terrain hit groups, though the ray hit variant is built; and its bins take the evaluation's debug dimensions (`kMaterialProgramHostDebugViews`, `kMaterialProgramHostRvtTelemetry`), whose defines only the terrain node reads. | OP7.2 makes terrain a program for primary visibility only (OD28); displacement, ray hits and the path tracer move in OP7.3, and the debug views are BasicRenderer's terrain and RVT views, which no program language expresses. | **Narrowed in OP7.3:** `reyesGeometry` and `hostRayHits` are gone (terrain displaces through its program's displacement slice and its ray hits take the program's bins; the fixed terrain displacement, the terrain hit shading and the path tracer's terrain hit groups are deleted). `hostEvaluationDebug` stays: the debug dimension becomes OP0's debug program variant (taps) when programs get one. | OP7.2 |
| W32 | `materials_gate.py` `NO_PRE`: the demo's terrain scenarios (`terrain`, `terrain-rays`, `terrain-pt`, `terrain-displacement`) are skipped on the pre side and judged post against the reference only. | The fixture (`demo.terrain`, `Terrain.cs`) was added in OP7.3, so that stage's pre exe has no such command. | Empty `NO_PRE` in OP7.4: its pre bundle has the fixture. | OP7.3 |
| W33 | A displacement slice that reads no UV set publishes UV set 0 in the row record's displacement entry (`BrMaterialPrograms.cpp`), and `materials::DisplacementCase` accepts a slice reading zero or one set. | The terrain's displacement reads a world position, no UV; CLod's Reyes patches carry one UV set per displacing material and dice in it. | Let a displacing material declare that it needs no UV set, so the patch carries none (a CLod interface change: the patch UV becomes optional). | OP7.3 |
| W34 | The gate judges the terrain fixture with rules of its own (`materials_gate.py` `HIGHLIGHT`, `SURFACES_REPORTED`): lit captures by the mean relative difference with each pixel clamped to 8x the frame's mean (limit 2%), the path traced capture by the share of tiles beyond the tile rule (limit 0.1%), and `terrain-displacement`'s surface planes and identity words are reported, not judged. | The fixture's polished sphere mirrors the sun into a few pixels of several thousand times the frame's mean, which move between launches of one build and swamp a mean; and the displaced terrain's heights come from whichever RVT height pages are resident at the captured frame, which differs between launches (two launches of one exe differ in depth and normal). | Give the fixture a deterministic capture: a sun the sphere does not mirror into the camera (or a rougher sphere), and a displacement capture that waits for the height pages of its footprint (the RVT has no "settled" signal a scenario can wait on). Then drop both sets. | OP7.3 |
| W35 | SaveLab image checks (`materials_gate.py` `check_savelab_capture`, poses `terrain`, `terrain-pt`, `terrain-rays`): a post launch's `frame.capture` is compared, target by target, with the reference's first capture and may differ by 1.5x what the reference's two captures differ by (floors 0.2% of pixels, 1% mean). An 8-bit target (base colour, specular-ao) is judged by its mean difference only, its share of differing pixels reported: texture and RVT residency move 1-7% of its pixels by a step or two between launches of one build (OP7.3: base colour mean difference 0.04-0.05% of its level). A pre launch whose host cannot capture (D34's error) warns instead of failing. In OP7.3 the reference captures are the stage's own post launches (the gate run's two post launches, copied to `reference/current/savelab-<pose>-captures/a` and `b`): its SaveLab images are checked for agreement between launches and by eye, not against the stage's start. (`--update-captures` also writes a pose's counts and pass timings, `savelab-<pose>-start.json`, which stand in for pre launches in a run that has none.) | D34: no host before OP7.3 could capture, so there is no SaveLab image from before the change. | From OP7.4 the pre bundle captures: take `--sides pre,pre --update-captures` at the stage's start, then judge post against it; the rule's factor should become a measured noise table like the demo's `RULES`. **Accepted by the owner 2026-12-14:** 8-bit targets (base colour, specular-ao) are judged by their mean difference (plan §13). OP7.4 took its references at its start from the pre bundle, as above. | OP7.3 |
| W36 | The program host keeps a "point patch" in statics (`materials_program_host.hlsli`: three corner positions, their stable derivatives, the corner being evaluated), set by the displacing passes around a patch's three corner evaluations (`ClodProgramBeginPatch`/`PatchCorner`/`EndPatch`); the terrain height node reads it and samples the three corners together at corner 0. | A patch's three heights must come from one RVT level or the patch cracks; a program's displacement slice is evaluated a point at a time and the language has no notion of the neighbours of a point. | A footprint for point evaluation in the slice contract (a displacement slice receives its patch, or a level of detail chosen by the caller), so a custom node needs no side channel. | OP7.3 |
| W37 | The displacement entry's UV set word carries a scale kind in bit 31 (`kMaterialDisplacementTerrainScale`, `CLOD_PROGRAM_DISPLACEMENT_TERRAIN_SCALE`, from `MaterialProgramBinding::displacementScale`): object scale for content, none for terrain (its range is in world units). | The fixed terrain displacement applied no object scale and content displacement does; the entry had no free word. | Fold the scale into the program: the slice returns world units, and the host's object scale becomes an instance value the content graph multiplies by. CS1 left it open (owner question): the exit puts the object and terrain scales (settings, 500 and 8) into the graphs, so library graphs (`br_openpbr_surface`, `terrain_material.mtlx`) change, bounds are recomputed when a setting changes, and the sliders reach the programs as a per-frame or per-instance value. **Closed 2026-12-16 (CS3), option (a):** the slice returns the final offset; the object and terrain scales are host values the graphs read (`br.displacement_scale`, `terrain.displacement_scale`: per-frame reads in `materials_program_host.hlsli`), the entry's scale kind is gone, and the host states each scale's range for the bound (`ProgramRuntime::SetHostValueRanges`, recomputed when the setting changes). A document or script that reads neither is no longer scaled. | OP7.3 |
| W38 | BasicRenderer's `clod.material.displacement` interface carries the terrain module's sampling resources (`terrain::SamplingInterfaceResources`), so every pass that displaces declares them, in a scene with terrain or not; CLod's separate terrain displacement interface is gone. | One displacement dispatch serves every displacing program and terrain is one of them, so the interface cannot know which rows a pass will meet. | Per-program resource declarations: a pass declares what the programs live in its dispatch read (OP8's open extension has to solve this for contributed nodes anyway). | OP7.3 **Closed in OP8.2:** a program records its providers' resource sets (`GeneratedProgram::resources`); evaluation, hit evaluation, compose, displacement (`clod.material.displacement`) and the path tracer declare the sets of the programs written (`BrProviderResources`, from `ProgramSourceStore::Resources()`), so a scene with no terrain program declares no terrain resource. The set is the run's union, not per dispatch (W89). |
| W39 | CLod's pixel watch pick record still names a host notion: `CLodRtPickedHit::materialDataIndex` and `paletteMaterialData` (`CLodRayTracing.h`) report the first host word of a palette entry as a "material data row". The palette entry itself is opaque (`CLodMaterialPaletteEntry::hostWords`). | The pick's consumers (SARP's surface pick, the log line) read those fields by name; renaming them is a SARP-side change outside the stage. | **Closed in CS4:** `CLodRtPickedHit` names the words for what they are to CLod: `hostWord` (the word the host's hit shader recorded for the material it resolved) and `paletteHostWords` (the first host word of each of the draw's first palette entries); `CLOD_RT_WATCH_PICKED_PALETTE`'s comment likewise. The host names them: `RendererCLodInspection.cpp` copies `hostWord` into its own pick record's `materialDataIndex` (the material row `pathTrace.lib.hlsl` records). Nothing in SARP read either field. Rename them to the host words they are and let the host name them in its own log line. | OP7.3 |
| W40 | `materials_gate.py` judges the SaveLab `terrain-rays` pose's reflection passes by their sum (`SAVELAB_POSES` `sums`: `ReflectionHitEvaluatePass` + `Ray Traced Reflections Pass`, one timing line "sum reflections"); each part only warns on its own. It also profiles `ReflectionHitHistogramPass` as a measure of the launch's reflection workload. | OP7.3 moved terrain hit shading from the reflections pass (`rayTracedReflectionShade.hlsl`, deleted) into the hit evaluation, so each pass's pre and post time measure different work (hit evaluation pre 0.57-0.75 ms, post 0.69-1.49 ms). And the workload itself varies between launches of one build on both sides: two pre launches counted 2.17M and 3.42M terrain reflection hits over 8 frames (the old-path counter, deleted in this stage), and the histogram pass ran 0.258-0.378 ms. | A hit count per launch (the hit classification's bins with pixels, logged as the primary bins are), so a pass can be judged per hit; or a pose whose reflections do not depend on RVT residency. **Accepted by the owner 2026-12-14** (plan §13): judged by the sum, with a hit count per launch. **Done in OP7.4:** `BrMaterialProgramTable` reads back the hit classification's per-bin counts with the pixel counts and logs "Material programs: reflection hits: N bins with hits, M hits" when the bins change or the total moves by more than 1%; the harness records each launch's last line (`reflection_hits`) and, when every launch of the pose has one, judges `sum reflections per Mhit` as well as the sum. A pre host from before OP7.4 logs none, so OP7.4's own gate judges the sum alone. | OP7.3 |
| W41 | Compose variants compile when a program's first row opts in at run time: the demo's scripted opt-ins (`material.overlay`) compile the variant's program bins (`EvaluateMaterialGroupCS`, 14-21 s each with the terrain source) and a new path tracer library (17-57 s per program set) on a cold store. The preprocess compiles no compose variant: it knows no opt-in (OD31: SARP has none). The demo's blend scenarios pass on a warm store and retry once on a cold one. | Opt-ins are run-time state: a variant can only be compiled up front where the content declares which programs blend into which source. | Opt-ins declared with the content (a material or object class that blends into a source, CS's classification), compiled by the preprocess; and the path tracer's hit groups compiled per program, so a new program does not rebuild the whole library. | OP7.4 **Closed in OP7.6a (R3):** compose variants are deleted; opting in writes the row record's compose word and the overlay record, compiling nothing. A registered source compiles the compose pass's field pipelines once (W66 for the demo). |
| W42 | `check_blend` widens the raster tile terms by the launch's history noise (`w0` against `none`) for every blend scenario, not only `custom-surface` (W30). | Since OP7.4 an opted-in row moves to its program's compose variant, so every scenario's steps rebind the sphere between programs, and the raster history moves the tiles as W30 measured (`blend` `w1` against `ground`: tile_max 0.054 over the profile's 0.033 with byte-identical surface planes). | As W30. | OP7.4 |
| W43 | The terrain blend fixture runs raster and path traced in separate launches (`terrain-blend`/`terrain-blend-pt`, `terrain-blend-cs`/`terrain-blend-cs-pt`), judged together by `check_terrain_blend`. | Both modes in one launch exceeded the 60 s launch rule while the compose variants compiled (W41). | One launch once W41's variants are preprocessed. | OP7.4 **Closed in OP7.6a:** `terrain-blend` and `terrain-blend-cs` run raster and path traced in one launch (`TB_MODES` `deferred_vsm,pathtraced`); the `-pt` scenarios are gone. |
| W44 | The terrain source's base surface is a height lattice the host gives per region (`TerrainRegionDesc::surfaceHeightStart`, packed before the region's weights; `TerrainRegionInfo::surfaceHeightWord`, `TerrainSampleSurfaceHeight`). `demo.terrain` supplies it; SARP's regions supply none, so the source composes nothing over SARP terrain. | The terrain module keeps no base heights on the GPU: its geometry is CLod's meshes, and the RVT holds layer heights, not the surface's. | The terrain module keeps its base heightfield (SARP's LAND heights) as a sampling resource, from the same data its meshes are built from, when OD31 opens SARP blending. | OP7.4 |
| W45 | Every compose variant's overlay dispatch holds every registered source (`AppendOverlayDefines`: the demo's `demo.ground` and `terrain`), so each variant compiles the terrain's evaluation whatever its rows opt into, and a source registered after a variant compiled reaches it only through a new variant. | One dispatch file per source set; a dispatch per (program, opted sources) multiplies variants. | A variant keyed by the sources its rows opt into, its dispatch holding those alone. Measured in OP7.4's gate: the demo's `blend` cost case (the card composing over `demo.ground` at w = 0.5) runs `EvaluateMaterialGroups` 2.20-2.25 ms with the terrain source registered and 1.29 ms without it (`blend-noterrain`), against 0.74 ms not composing; `PathTrace` 8.57-8.64 against 8.10-8.40 ms. OP7.3's process-wide compose measured 1.43-1.47 ms, so a composing pixel is dearer than before while the terrain source is registered. | OP7.4. **Closed in OP7.5** (accepted by the owner 2026-12-14): a row's compose variant is keyed by the sources its instances opt into (`OverlaySourceSubset`, `RowComposeKey`, `EnsureComposeVariant(base, key)`), its dispatch holding those alone. Demo cost, post, `blend` after the fix: `EvaluateMaterialGroups` 1.281 ms deferred and 1.284 ms stochastic (before 2.181 and 2.197; `blend-noterrain` 1.283 and 1.297); `PathTrace` 8.462 ms against 8.132 without the terrain source (D43). The variants themselves go in OP7.6 (R3). **OP7.6a:** the variants are deleted (R3); the compose pass runs each source's plans by its id, so a source's code runs only for pixels whose object opted into it. |
| W46 | The terrain source samples the terrain's surface where the mesh hides it, through the RVT's resident pages: those pages get no feedback (the terrain there is occluded), so a composed pixel reads the coarsest resident level and, path traced, shows its texels as blocks on a wide band. | The RVT's feedback comes from the terrain's own visible pixels; the source runs in the mesh's program. | The source's samples write RVT feedback (or take the direct evaluation where the RVT is coarser than the pixel's footprint). | OP7.4 |
| W47 | `check_terrain_blend` compares raster with path tracing by where raster composes (the tiles whose base colour the step moves, `TERRAIN_BLEND_SURFACE_CHANGE` 0.03) against where the traced image changes, not image against image. | Raster has no indirect light: the spheres' parts in their own shadow are black in raster and lit by the terrain's bounce in path tracing, so the same composition changes different tiles' luminance (image against image IoU 0.73-0.75; raster surface against traced image 0.83-0.86). | A raster mode with indirect light in the fixture (stochastic with GI), or a path traced surface capture (the hit's base colour) to compare like with like. | OP7.4 |
| W48 | The compose pass (`Stage::Compose`, `materialOverlayCompose.hlsl`) scans the whole render extent in 8x8 groups while a decal exists, not a list of the pixels the overlay covers. | The overlay target is the only record of which pixels a decal covers; a classification list needs the accumulation to append to one. | OP7.6's R2: a classification list of the pixels to compose (screen overlay and `Field` sources), the pass dispatched indirectly over it. | OP7.5 **OP7.6a:** the decal part closes by removal (the screen overlay is deleted, Materials_Decal_Review.md); for overlay sources the classification lists the opted-in rows' pixels (`composeList.hlsli`) and the compose passes are dispatched indirectly over the lists: closed. |
| W49 | Each decal accumulates through its own full-screen dispatch (`MaterialOverlayLayersPass`, one dispatch per layer over the render extent, after a clear). | Decals are few in the fixture and SARP has none until OP9 (OD32); a dispatch per layer keeps the accumulation order (a later layer composes over an earlier one) without a sort. | Tile-binned layers: each layer's box projected to screen tiles, one dispatch over the tiles any layer touches. | OP7.5 **Closed in OP7.6a by removal:** the owner accepted Materials_Decal_Review.md (2026-12-14) and the screen overlay path (accumulation pass, overlay target, `SetMaterialOverlayLayer`, `material.decal`, the C# binding, the `decals` fixture) is deleted; decals become geometry (a later stage, plan §11.2). |
| W50 | A decal program's layer pipeline (`OverlayPipelineDesc`, `AccumulateOverlayCS` with the program's defines) compiles when the decal is first set, and the decal's program is registered as a content program, so it also gets a program bin, a ray-hit variant and a path tracer hit group it never uses. The overlay's own pipelines (the clear and the compose pass) are preprocessed. | Decal programs are scripted at run time in the demo; no content declares them. | Decal programs declared with the content (OP9's decal import), their layer pipelines preprocessed, and a decal-only registration that builds no bin or hit group. | OP7.5 **Closed in OP7.6a by removal:** the owner accepted Materials_Decal_Review.md (2026-12-14) and the screen overlay path (accumulation pass, overlay target, `SetMaterialOverlayLayer`, `material.decal`, the C# binding, the `decals` fixture) is deleted; decals become geometry (a later stage, plan §11.2). |
| W51 | Reyes patches, voxels and SARP grass receive no decal (the host's `MaterialsHostResolveLayerPixel` skips them), and domain pixels (a contributor's own BSDF: hair) are not composed. Rays and the path tracer do not show decals. | A layer's program evaluates at the pixel through the host's fetch, which needs the program's Reyes and voxel geometry variants that layers do not compile; grass is an external visibility key. Decals are primary visibility only (OD32). | Layer variants for Reyes and voxel geometry; grass through its contributor's fetch. | OP7.5 **OP7.6a:** the decal part closes by removal (Materials_Decal_Review.md). The same limit for overlay sources (Reyes patches, voxels, SARP grass and ray hits do not compose) is W60 and W63. |
| W52 | The compose pass refits only stored shapes it has a plan for: per live program, the plans for its high-preset stored shape under MixOver and LayerOver (`ProgramComposePlans`, found by the shape's key). A pixel whose stored shape has no plan composes only when the composed form is within the high budget as it is; otherwise it keeps its surface and shows no decal (a pixel stored as its simple projection, a program whose closures a weight pruned, a shape whose plan needs more than 3 sinks). | Plans are built on the CPU from the programs' fits, as data; a GPU planner for arbitrary shapes is the fit's search, which the kernels do not run. | Plans per stored shape the fit can produce (each pruning of a program's shape), or the GPU fit's merge order generalised so a plan is not needed. | OP7.5 **OP7.6a:** moves with the compose pass to overlay sources (the terrain's): a stored shape without a plan for the source keeps its surface. |
| W53 | The compose plan table (`Materials::Programs::ComposePlans`) is built and published with every program storage publication, with or without a decal: `PlanOverlayFit` runs per program at registration (two operators), and the buffer holds the table (4 words, 4 per plan and the op words). | The plans are program storage like the bins' record words; building them only while a decal exists would rebuild the storage on the first decal. | **Closed (OP7.6a; confirmed in CS4):** the table is built per registered compose source (`ProgramRuntime::MakeComposePlans` over `SetComposeSources`' list), so with no source `PlanOverlayFit` never runs at registration and the table holds only its header; a source's arrival refits every live program once (`SetComposeSources`). That is the on-demand build the fix asked for; nothing is left to change. Plans built on demand with the first composing source, or cached with the program's fit. | OP7.5 **OP7.6a:** moves with the compose pass: the table holds each program's plans per registered source (`ProgramRuntime::SetComposeSources`), none without a source. |
| W54 | The render graph is rebuilt when the first decal is set and when the last one is cleared (the overlay target and its two passes exist only while a decal does, `BrMaterialOverlayLayersPresent`), and a set layer is published with the program storage a few commits later. | Pay-for-use: with no decal no pass or target exists, so a frame without decals is the pre-OP7.5 graph. | Passes that skip when no layer is published, with the target kept once created. | OP7.5 **Closed in OP7.6a by removal:** the owner accepted Materials_Decal_Review.md (2026-12-14) and the screen overlay path (accumulation pass, overlay target, `SetMaterialOverlayLayer`, `material.decal`, the C# binding, the `decals` fixture) is deleted; decals become geometry (a later stage, plan §11.2). |
| W55 | Decals in C# go through the demo command (`ctx.Materials.Decal` wraps `material.decal`), not an ABI entry. | The scripting API's other material calls are commands too; a decal ABI waits for SARP's decals (OP9). | A renderer ABI entry with the decal API when SARP captures decals. | OP7.5 **Closed in OP7.6a by removal:** the owner accepted Materials_Decal_Review.md (2026-12-14) and the screen overlay path (accumulation pass, overlay target, `SetMaterialOverlayLayer`, `material.decal`, the C# binding, the `decals` fixture) is deleted; decals become geometry (a later stage, plan §11.2). |
| W56 | A composed pixel keeps the stored surface's folded emission times (1 - w) under both operators: the decal slab is taken as opaque, so a LayerOver decal hides the emission beneath it like a MixOver one. | Storage folds emission at the root (N8); the stored surface no longer says which closure emitted, so the cover's transmission cannot be applied to it. | Emission kept per closure in the record (a layout change), attenuated by the cover's transmittance. | OP7.5 **OP7.6a:** moves with the compose pass to overlay sources: a composed pixel keeps the stored emission times (1 - w) under both operators. |
| W57 | The compose pass costs 1.44 ms (deferred; 1.45 stochastic) where the decal covers the whole view (the `decals` cost case: the coverage card close up, a 2 m box around it), about twice `EvaluateMaterialGroupsPass` (0.74 ms) on the same pixels. A pixel needing no plan composes on the canonical tree in registers (`MaterialsComposeTree`); a pixel whose shape needs a plan runs the form path (`MaterialsComposeOverlay`, `MaterialsFitApplyOp` with node ids from the table, so its arrays are in local memory), which shares the shader and so sets its register count. The first version composed every pixel on the form: 11.5 ms. | One shader for both paths keeps the pass a single dispatch until OP7.6 gives it a pixel list. | OP7.6's R2: the classification lists the planned pixels apart, and the form path runs in its own dispatch over them. | OP7.5 **OP7.6a:** moves with the compose pass to overlay sources: the form path is its own dispatch over the form list (`Stage::ComposeForm`, `ComposeFormCS`); the decal case is deleted. Terrain-blend numbers in §17's OP7.6a row (W61). |
| W58 | A decal's layer pass costs 2.0 ms (`MaterialOverlayLayersPass`, the `decals` cost case) over a view-filling box: it resolves every pixel of the extent through the host's fetch and runs the decal program's fitted kernel, then reduces the result to its guide closure, against 0.74 ms for the whole scene's evaluation. | As W49: one full-screen dispatch per layer, which tests the box only after the fetch. | The box tested before the fetch (depth and the view ray only), the layers tile-binned (W49), and a throughput-only kernel when the decal's program is one slab. | OP7.5 **Closed in OP7.6a by removal:** the owner accepted Materials_Decal_Review.md (2026-12-14) and the screen overlay path (accumulation pass, overlay target, `SetMaterialOverlayLayer`, `material.decal`, the C# binding, the `decals` fixture) is deleted; decals become geometry (a later stage, plan §11.2). |
| W59 | The path tracer composes no overlay source after OP7.6 (R3 deleted the kernel compose it ran): an opted-in object path traced shows its own surface. The demo's `blend-pt`, `blend-cs-pt` and `terrain-blend`'s path traced steps are judged equal to their none step. | The owner's answer 5 to the blend study: rays are raster's for now, the path tracer's continuation ray (R5) comes later. Composing on the hit's tree in shared code is the study's R3 note, and would need the source's plans at every hit group. | R5's path traced continuation: the hit composes its object's `Field` source through the compose pass's shared code (`MaterialsComposeTree`, the plans as data). | OP7.6a |
| W60 | Reflection hits do not compose: the hit classification builds no compose list (`Options::compose` false for it), so a reflected opted-in object shows its own surface. | The compose pass reads the primary surface targets and the overlay target; the hit records have no pixel lists of their own for it yet, and answer 5 keeps rays raster's for now. | The hit classification lists its composing hits and the compose pass runs over the hit records as over the primary ones (the study's R2 "reflection hits through it"). | OP7.6a |
| W61 | The terrain blend's over-budget pixels (`M_blend_layered`) compose in the form pass (`ComposeFormCS`, `Stage::ComposeForm`), which costs about twice the register pass and compiles in about 42 s on a cold store. | A stored tree of 3 closures plus the source's leaves no room in registers; the form pass recomputes the source and refits with the plan from local memory. | A merge in registers within the Merge bounds (compose-after-fit, the study's question 3) so over-budget pixels need no form pass; or the form pass's arrays sized per plan. Numbers: §17's OP7.6a row. | OP7.6a  Gate 2026-12-14 (OP7.6a): terrain-blend Compose 1.24 ms + ComposeForm 1.47 ms (+2.65 ms over none, against +3.2 in-kernel); the view-filling plane blend `blend` costs +1.93 ms (deferred) and +2.00 ms (stochastic) in the pass against +0.58 ms in-kernel at OP7.5. |
| W62 | While any `Field` source is registered (SaveLab: the terrain's), the classification writes compose lists (2 regions of width x height words, about 17 MB at 1080p) and the compose passes exist, though no row opts in; the field pipelines compile with the program host. | Opt-in is a row record word, read by the classification at run time, so the passes and lists exist for any row that may opt in without a graph rebuild or compile. | Lists sized from the opted rows' pixel counts (the classification's readback), and the passes skipped (an empty indirect dispatch costs little) or left out until the first opt-in. | OP7.6a |
| W63 | Field composition covers primary triangle pixels only: the host's classification marks Reyes patches, voxels and ray hits as not composing (`MaterialsHostClassifyPixel`'s compose out), so those of an opted-in object show its own surface. | The compose hook (`MaterialsHostComposeQuery`) fetches the pixel's surface through the program host's fetch of the triangle path; the Reyes and voxel fetches are not in the field pipelines. | The field pipelines compiled with the host's Reyes and voxel fetch variants, keyed as the bins' geometry variants. | OP7.6a |
| W64 | Opt-in is off by default for the terrain source: nothing composes unless an object is opted in (`Renderer::SetInstanceMaterialOverlay`). | The owner's question 2 of the blend study (opt-in or opt-out) is open; CS's default is opt-out. | R5 flips the default if the owner picks CS's look (per-object opt-out data). OP7.6b kept opt-in (W74). | OP7.6a |
| W65 | The gate's terrain blend scenarios (`terrain-blend`, `terrain-blend-animated`, `terrain-blend-cs`) are post-only, judged by `check_terrain_blend` alone, and their OP7.5 references no longer apply. | The pre side (OP7.5) composes `blend.height` (answer 4 dropped it) and composes path traced (W59), so its images and the old references differ from OP7.6 by design. | Back on both sides with new references once OP7.6's bundle is the pre side. | OP7.6a |
| W66 | A host registering a `Field` source at run time (the demo's scripted `demo.ground`, the terrain source in a demo scene) rebuilds the graph and compiles the compose pass's field pipelines on first use if the store lacks them (`ComposeFieldCS` about 17 s, `ComposeFormCS` about 42 s cold). SARP's preprocess compiles them (`ShaderArtifactCompilation.cpp` registers the terrain source first). | The demo had no preprocess; its sources are scripted. **Closed (OP9.7):** the demo's preprocess replays its compile manifest (the compose pipelines a launch compiled) and compiles its program set, so a launch compiles nothing. | Sources declared with the content or the host's startup, their pipelines compiled up front (the demo's warm-up). | OP7.6a |
| W67 | `MaterialsSurfaceGpuTests.compose` holds plans with a cover move (Sink, Fold) to the fit's bound 0.11 instead of the merges' 0.02 (D46). | Sink keeps every absolute weight and dilutes the top's presence (Materials_Fit.md §4), so its plans gain average albedo by design (over_budget's MixOver +0.0627). | An energy-correct sink (renormalise the sunk closure's weight), then one bound. **Owner 2026-12-14:** the 0.11 bound accepted now (D46); the energy-correct sink waits for fit work. **OP9.1: not built; the residual stays recorded.** The compose test holds cover-move plans to 0.11 (worst still 0.0627, over_budget's fuzz MixOver at w 0.5; directional 0.075). Renormalising the sunk closure's weight alone cannot keep the energy: the sunk leaf s (weight w_s, albedo a_s) goes under a top of presence f_T = w_T / w_L, which the sink dilutes to w_T / (w_L + w_s), so the region's energy moves by f_T w_s w_L / (w_L + w_s) [A_B (1 - rho) - a_s (1 - rho_s)] (rho the top's through-and-back factor tau^2 g). An energy-correct sink keeps the top's presence (its weight raised to f_T (w_L + w_s)) and gives s the albedo a_s' = (a_s - f_T a_T) / ((1 - f_T) + f_T tau^2 g), clamped at 0 (where a_s < f_T a_T, a residual); CPU and GPU (`SlabFit.cpp` `Sink`, `surfaceFit.hlsli` `MaterialsFitSink`). It darkens a sunk overlay's own albedo, which is an owner question. **OP9.3: attempted, not landed; the 0.11 bound stays.** Two forms were built in `SlabFit.cpp`, `SlabFit.h` and `surfaceFit.hlsli` and reverted. (1) The design above (keep the top's presence, give s the compensating albedo) is not exact at the endpoint w = 1: `SlabFitTests`' overlay plan `MixOver(Layer(coat, dielectric), soil)` (sink 2,4; merge 1,2) jumps there, since the raised top presence does not vanish as the sunk leaf's weight goes to 0. (2) A continuous form (dilute the presence as now, and compensate the base gain on the sunk leaf) keeps the endpoints but does not lower `compose`'s cover-move excess (0.0654 against 0.0546-0.0627 before) and moves an interior plan (glTF `MixOver` medium at w 0.9999) by one closure. The patch is kept outside the tree for the next attempt (SARP `build/materials_gate/op93_w67_sink_attempt.patch`). An energy-correct sink needs the merge and the sink planned together (the top's presence and the base's albedo solved jointly), not a sink-local renormalisation. | OP7.6b |
| W68 | A composed complex pixel takes a new record from the pool's tail; its stored record is not reused. Record words with the plane blend (`blend`) opted: OP7.5 in-kernel +1.52M words over none (about 5.8 MB), OP7.6 +2.82M (about 10.8 MB); the pool grows to 146 MB for 102 MB of demand at the cost view. | The compose pass appends after the evaluation's records (`surfaceRecordAllocation.hlsli`). | Reuse the stored record when the composed tree fits it. | OP7.6b |
| W69 | The view-filling compose (`blend`, 2.05M composed pixels) costs 1.85 ms, about 0.9 ns a pixel; the terrain blend about 15.9 ns a composed pixel (157k pixels, 138k complex), half of it the form pass. Split by early-return probes (deferred, `blend`): list, object, record, query and weight 0.18 ms; the source's surface 0.13 ms; decode, compose, encode and store 1.54 ms (dead-code elimination hides the split inside it). | No contained fix found: the cost is the tree arithmetic and the stores, not the fetch. | Store only what changed (simple results without a record write), or compose-after-fit (fewer closures to encode). | OP7.6b |
| W70 | The terrain's depth push applies in every visibility view a depth-offset bucket draws (CLod's `PSO_DEPTH_OFFSET`), and only the primary view's linear depth is resolved back; the projected and device depth stay pushed (TAA and the upscaler's depth, AVBOIT's opaque test, hair). | CLod's raster knows no primary view; the resolve runs in BR's evaluation (`BrResolvePushedDepth`). | The offset gated per view (a view flag in `ClodViewRasterInfo`), and the projected depth resolved with the linear. | OP7.6b |
| W71 | Readers of the visibility key's depth before the evaluation see pushed terrain: VSM page marking, the classification and compose's near limit, ray-traced shadows' and reflections' origins (they read the key). The depth pyramid's phase 2 (after the evaluation) sees the resolved depth, phase 1 the pushed. | The linear depth map is resolved in the evaluation, after CLod's last copy (D-less ordering: the classification runs before `LinearDepthCopyPass2`). | Resolve in CLod's depth copy through a host hook, before the pyramid and page marking. | OP7.6b |
| W72 | The depth push is one setting (`clodRasterDepthOffset`, its near depth `clodRasterDepthOffsetNear`, default 1024; env `SARP_CLOD_RASTER_DEPTH_OFFSET`), read when a terrain row is made (`Material::SetTerrainSetIndex` sets `MaterialRasterFlagsDepthOffset` and `MATERIAL_DEPTH_OFFSET`): rows made while it is 0 are never pushed. Reyes patches, voxels and traced visibility are not pushed. | A raster bucket is keyed when the row is made; a per-source push needs a bucket per source. | The push as the terrain source's parameter, its rows rebucketed when it changes. **Owner 2026-12-14:** accepted; one global setting, off by default, until a host needs it, then the terrain source's parameter. The SaveLab push stays off; `terrain-push` is a measurement-only pose. | OP7.6b |
| W73 | `terrain-blend-cs` sets the push before `demo.terrain` and turns it off for its none and above steps (offset 0). Its first launch compiles the depth-offset bucket's raster pipelines (2 on a cold store); SaveLab's `terrain-push` pose (`SARP_CLOD_RASTER_DEPTH_OFFSET=16`) compiles the same 2, since the preprocess runs without the push. | W72; the demo has no preprocess (W66); the preprocess does not know the push. | W72's per-source push, with the preprocess warming the pushed buckets of rows that use it. | OP7.6b |
| W74 | The per-object opt-out default (the owner's answer 2, CS's default) is not built: opt-in stays the default. | Item C's costs: a listed pixel costs about 0.12 ns in the classification and the compose's front half even where nothing composes, about 0.3-0.5 ms at SaveLab's resolution if most object pixels list, near the 3% rule before any composing; owner question. | A source-level default binding (every object composes unless its record opts out), its list limited to pixels within the near limit. **Owner 2026-12-14:** accepted; opt-in stays now, opt-out comes after a classification that lists only pixels within the near limit. | OP7.6b |
| W75 | The path tracer shows neither look: it composes nothing (W59) and traces primary rays itself, so the push changes nothing there (`terrain-blend-cs` pathtraced steps equal none). | Raster only (owner's answer 5). | The continuation ray (R5's later part). | OP7.6b |
| W76 | R4's additions cost the composing passes where something composes: the query's view direction (`materials_compose.hlsli`, a normalize per pixel), the source's normal out of every distance function, the policy distance and the lit-at test. Demo cost (pre against post, statistical profiler): `blend` Compose 1.862 to 1.983 ms deferred (+6.5%); `terrain-blend` ComposeForm 1.305 to 1.478 ms (+13%), Compose 1.248 to 1.225. With nothing composed (`blend-off`, SaveLab) nothing changed. | Information-only cost cases; the 3% rule applies where nothing opts in. | Fill the view direction only for `view_depth` records (the host's query hook sees the record), and look at the form pass's register use with the source's normal live. | OP7.6b |
| W77 | `slab::RegisterExtensionKind` (and `materials::RegisterExtensionKind`) throws `std::invalid_argument` ("no lighting dispatch for this interface yet") for a Fresnel or Frame extension. | Lighting dispatches only Distribution extensions: the generated dispatch is the variant one (W83), with nothing that applies a Fresnel or a frame. | A dispatch per interface in the generated kinds file and the lighting that calls it (Fresnel in the specular term, Frame before the closure's local frame), then accept them. | OP8.1a. **Closed in OP9.5b:** the generated kinds file dispatches each interface (`SlabExtensionKindFresnelFactor`, `SlabExtensionKindTangentFrame`, `SlabExtensionKindFrameModulation`, `SlabExtensionKindBake`, `SlabExtensionKindInterface`); `surfaceLighting.hlsli` applies them in every lighting path when a Fresnel or Frame kind is registered (W126, W127); the CPU twin is `SlabSurfaceModel::Evaluate`; the fit bakes them (`Bake`); `RegisterExtensionKind` accepts them. |
| W78 | The fit merges two closures' extension lists two ways: the shape (`UnionExtensionKinds`, what plans read) keeps the first closure's kinds then the second's missing ones, up to two; the values (`MergeExtensions`) keep a shared kind with the first's payload and area-weighted strength, and with more than two distinct kinds drop the lightest (by weighted strength). With three distinct kinds in a merge the shape and the values can name different survivors. | Plans read only the shape, and the shape has no strengths; the value rule is the decided one. | The plan records which kind it drops (a `DropExtension` before the merge), so shape and values agree. The GPU fit must follow the CPU rules bit for bit. **Closed 2026-12-15 (OP9.1):** `DropExtension`'s `second` is the slot it drops (`ExtensionKindList::RemoveAt`; the byte cap's drop names the last slot, as before). `PlanFit` and `PlanOverlayFit` emit, before a `Merge` whose `UnionExtensionKinds` would pass `kMaxExtensionsPerClosure`, a `DropExtension` of each of the second closure's kinds the union does not keep (highest slot first), so `MergeExtensions` never chooses by weight in a plan; the GPU's `MaterialsFitApplyOp` drops the named slot (slot 1's kind, strength and words move down when slot 0 goes). `SlabFitTests` checks a three-kind merge (the drop precedes the merge and the result keeps the first's kinds); `MaterialsSurfaceGpuTests.registered`'s random forms now carry EXAMPLE_BRUSH beside the glint and TEST_RIPPLE, and 24 of its plans drop a kind before a merge, the GPU's merged kinds equal to the plan's. Programs without such a merge generate the same text. | OP8.1a |
| W79 | The HLSL generator refuses a program with an extension node (`MaterialHlsl.cpp`, `BuildTree`: an error diagnostic naming OP8.1b), so a material with a registered extension compiles (program, record shape, fit) but does not emit. | Registered extensions' HLSL (the evaluation of `Encode`, the record writer's table) is OP8.1b's. | **Closed in OP8.1b:** `MaterialHlsl.cpp` emits extension nodes (generator 13): each closure under the node gets the kind in its `extensions` word and the parameters in `extensionParameters`, the program file `<ns>_EXTENSIONS` and `kClosureExtensionComponents`, and the kernel encodes them with the kind's HLSL `Encode` (`SlabRegisteredExtensionKindEncode`) into the form's extension slots; the record writer writes the table (`surfaceRecord.hlsli`). OP8.1b emits extension nodes: the kind's HLSL `Encode` of the parameters on each closure under the node, the record table as section 4.4 of the storage layout. | OP8.1a |
| W80 | `ClosureKindModel::MakeCover` takes a `CoverSource` (the closure, its Slab base, and `T(1)`) with coverage, weight and parent, not the closure alone as decided. | A `SurfaceClosure` carries no medium: the default (dielectric) cover needs the base's F0, F90 and roughness and the medium's `T(1)`, which only the normal-form parameters have. | A `SurfaceClosure` that carries its medium's `T(1)` (a payload slot of the Slab kind), then `MakeCover(closure, coverage, weight, parent)`. **Closed 2026-12-16 (CS1):** `SurfaceClosure` carries `transmittance` (its medium's `T(1)`, set by the surface for a closure in a top) and `ClosureKindModel::MakeCover(const SurfaceClosure&, coverage, weight, parent)` takes the closure alone; `CoverSource` is gone. The default (dielectric) cover reads the closure as Slab (`SlabClosureParameters`) and its `transmittance`; `MakeClosureCover` asks a kind only when its cover role is its own, else the Slab kind's default on the base closure. HLSL: `SlabRegisteredClosureKindMakeCover(kind, closure, transmittance, coverage, weight, parent, out cover)`; TEST_VEIL and the generic CPU and GPU tests follow. | OP8.1a |
| W81 | `ComposeKeyOf` (`Plugins/Materials/src/ComposePlans.cpp`) returns no key for a record with the extension table (a registered extension, or two on a closure), so such a program gets no compose plan; the key's per-closure bit stays layout 7's glint. | The compose key's GPU twin is OP8.1b's. | **Closed in OP8.1b:** `ComposeKey::table` is the record's table word (0 without one), a table entry's fifth word (`kComposeEntryWords` 5), and `materialOverlayCompose.hlsl` matches it against `MaterialsTreeExtensionTable`; the budget counts the table word and each extension's units. No GPU test composes a pixel with the table yet (the compose part skips registered fixtures). A key that carries each closure's extension kinds (the table word), with its GPU twin. | OP8.1a |
| W82 | A registered cover kind is evaluated in the CPU reference (`CoverModel`, `SlabCompose.cpp`) with `KindReferenceTables()`: `BuildSlabTables()` run once at first use, not the baked tables. | SlabCore does not link `SlabTablesBaked`, and built-in covers need no tables there. | Pass the tables down from the caller (the composer and the normal form already take a `SlabTables`), and drop the lazy build. **Closed 2026-12-15 (OP9.1):** SlabCore compiles the baked tables (`src/SlabTablesBaked.cpp`, `.inc`; the `SlabTablesBaked` library is gone and no target links it) and its CPU reference reads `BakedSlabTables()`, the tables the renderer uploads, wherever it evaluates a kind (`SlabCompose.cpp`, `SlabNormalForm.cpp`); `KindReferenceTables` and the lazy `BuildSlabTables()` are gone. The tables are not passed down from callers: `NormalFormModel` and the composer take none, and one table set exists (a caller with other tables would see the kinds read the baked ones). | OP8.1a |
| W83 | The generated kinds HLSL is unchanged (`SlabSurfaceTests` `KindsHlslCurrent`): registered extensions dispatch through `SlabRegisteredVariantKind*`, their ids as variant ids, and `SlabExtensionEncodeRecord` keeps 4-word records. | The HLSL interfaces and their generated dispatch are OP8.1b's; the CPU side changed in place without touching shader text. | **Closed in OP8.1b:** the generated files dispatch extensions (`ISlabDistributionExtension`; `SlabExtensionKindModulation`, `PayloadOf`, `Units`; `SlabRegisteredExtensionKind{Modulation,PayloadOf,Encode,Units}`), 8-word records (`SlabRegisteredClosureKindEncodeRecord`, `FromBase` with `record0`, `record1`) and the cover role (`SlabRegisteredClosureKindMakeCover`), after a limits part (`SLAB_REGISTERED_RECORD_WORDS`, `SLAB_EXTENSION_SLOTS`, `SLAB_EXTENSION_SLOT_UNITS`). Distribution is still the only interface (W77). OP8.1b renames the dispatch to extensions (per interface, W77), and the record encoder to `RecordWords()` words. | OP8.1a |
| W84 | A program's coverage statistics (`MaterialHlsl.cpp`, `o.coverage` and `o.occupied` from `Statistics`) take a leaf's transmittance from `MaterialsLeafTransmittance`, not the kind-aware `MaterialsKindLeafTransmittance`: a registered closure kind whose cover role is its own (not Dielectric) counts as its medium's `T(1)`, not its cover's `tau(1)`. The CPU twin does the same, so the two agree. | `MaterialsKindLeafTransmittance` is in `surfaceKinds.hlsli` (it needs `slabSurface.hlsli` and the registered dispatch), which a program's compile does not include; including it would change every program's text and compile cost for a case no content has. | Give the program a kind-aware leaf transmittance that needs only the registered dispatch's cover role, and change the CPU twin with it (`SlabNormalForm.cpp` `Statistics`, which uses `LeafTransmittance` the same way), so the two stay equal. **Closed 2026-12-16 (CS1):** the generated kinds file's limits define `SLAB_REGISTERED_COVER_CLOSURE_KIND_COUNT` (closure kinds with a cover model; the placeholder 0). A program's statistics read `MaterialsKindLeafTransmittance`: with the count 0 it is `MaterialsLeafTransmittance` (`materialClosure.hlsli`), so no program's text or compile changes where no kind registers a cover; above 0 `materialProgram.hlsli` includes `surfaceKinds.hlsli` and the kind-aware form. The CPU twin was already kind-aware (`LeafTransmittance` through `MakeClosureCover`). `kHlslGeneratorVersion` 18 (17 skipped, D98). | OP8.1b |
| W85 | `NormalFormModel` and the composer hand a registered closure kind the fuzz table alone (`FuzzTables()`, `KindTables()` in `SlabNormalForm.cpp`, `SlabCompose.cpp`): a kind that reads the GGX tables reads a null table there (an access violation in `NormalFormModel`'s constructor). The test kind TEST_VEIL (`Plugins/ExampleMaterialKinds/tests/TestKinds.h`) is Lambertian so `MaterialsSurfaceGpuTests.registered` can judge its lighting and fit against `NormalFormModel`. | SlabCore does not link `SlabTablesBaked`; the limit predates OP8 (P5b.5 deviations), and OP8.1b's tests met it. | Pass the caller's `SlabTables` down (with W82), then give TEST_VEIL a Slab-like BSDF again. **Closed 2026-12-15 (OP9.1):** with W82 every kind reads the full tables; TEST_VEIL's BSDF is the Slab kind's on its base (CPU `TestKinds.h`, HLSL `testVeil.hlsli`, the veil T kept in the payload's unused slot 11 / `p2.w`). It exposed D66 in the GPU fit. | OP8.1b |
| W86 | EXTERNAL_TWO_TONE's example closures (`Plugins/ExampleMaterialKinds/src/ExampleKinds.cpp`) keep every channel at or below 0.95 (the white example is 0.95, not 1). | Under the Fuzz cover a white Lambertian base exceeds the layered furnace by 1.7% (D58), which the generic test would report as this kind's. | Fix D58, then give the examples a white (A = B = 1) case again. **Closed 2026-12-15 (OP9.1):** with D58 the examples have a white case (A = B = 1) and a saturated one ((1, 0.5, 0) to (0, 0.5, 1)); the layered furnace holds them at 1 or below under every cover. | OP8.1c |
| W87 | `materials_gate.py` judges D60's static-streaming error ("Static scene cut has owned groups but no selectable pages", `RUN_WIDE_KNOWN_ERRORS`) run-wide: a post launch's occurrence no pre launch of its pose logged is excused when a pre launch of any pose in the run logged the same normalised message and the post side's rate (launches logging it over launches) is at most 2x the pre side's; post-only or a higher rate fails. Every occurrence is reported on a `savelab errors D60` line. Since OP8.3 D60's other message, "Static scene publication remains in flight", is judged by the same rule (`RUN_WIDE_KNOWN_ERRORS` "D60 publication": a pre launch of the run logged it, post rate at most 2x pre's); the launch's captures, counts and picks are judged by their own checks, so a capture mismatch still fails. Every other error keeps the per-pose rule. | Owner instruction 2026-12-15: D60 is static streaming state, not materials, and appears in some launches of either side, so a per-pose rule fails stages on chance. | Fix D60, then drop the rule (empty `RUN_WIDE_KNOWN_ERRORS`). | OP8.2, OP8.3 |
| W88 | A provider library is read by the Materials module's own XML subset reader (`ProviderLibrary.cpp`): the elements and attributes the contract names, others ignored, no MaterialX inheritance, `nodegraph` implementations or includes. MaterialX validates the terrain library in a test (`TerrainProviderLibraryValidate`, `MaterialsMtlxValidate`). | OD14: the renderer and the module library never link MaterialX, and the host registers libraries at run time. | Accepted unless a library needs MaterialX features: then the preprocess reads it with MaterialX and archives the registrations. **Not taken in OP9.7:** moving the reader onto MaterialX makes MaterialX a link dependency of `ORGMaterials` itself, which today builds without it (`ORGMaterialsMtlx` is optional; the demo has a no-MaterialX build, and the Community Shaders fork links `ORGMaterials`). An owner decision: MaterialX required by the runtime module, or the reader in `ORGMaterialsMtlx` with the subset reader kept for builds without it. **Closed (OP9.7b, by the owner's decision: MaterialX not required, one reader):** only MaterialX reads a library's XML. The module interprets a document's elements (`LibraryElement`, `BuildProviderLibrary`) and reads no XML; `ORGMaterialsMtlx` reads the document (`materials::mtlx::ReadLibraryDocument`, not upgraded, XIncludes read). Offline, the tool `MaterialsProviderLibraries` writes the elements beside the document as `<library>.mtlx.bin` (`SerializeLibraryDocument`, magic `BRPL`, `kSerializedLibraryVersion` 1, with the document's hash), checked in and staged with it (terrain, example providers); at run time `LoadProviderLibrary` reads that form, or the document through MaterialX where the host installed the reader (`InstallLibraryDocumentReader`; BasicRenderer with MaterialX: `EnsureBrProviderLibraryReader`). `MaterialsProviderLibrariesCheck` fails while a serialized form is stale and checks that both forms give the same library; `ORGMaterials` still builds without MaterialX (the configure check). The demo splats' inline library is built as elements in code. The subset reader is gone; W152 and W153 record what MaterialX's reading changed. | OP8.2 |
| W89 | The provider resources a pass declares are the union over the programs the run has written (`ProgramSourceStore::Resources()`, seeded from the preprocess's `resource_set.txt`), monotonic, not the programs live in the pass's dispatch this frame. A growth (a newly written program with a new set) raises the requested revision; the frame update rebuilds the graph once (`RendererFrameUpdate`, "material provider resources") and refreshes CLod's displacement interface; programs and displacement dispatches whose sets the attached graph lacks are held (`Program::held`, `BrDisplacementVariant`) until it is attached. A program written before CLod's first interface registration is covered only through the archive seed. | Declarations are graph structure: a per-frame live set would rebuild the graph as rows come and go. The union changes once per new set. | Declare per dispatch from the live rows once ORG can rebind a pass's optional resources without a rebuild. | OP8.2 |
| W90 | The terrain program's graph is still built in C++ by BasicRenderer (`BuildTerrainMaterialGraph`, `TerrainSurfaceNodeDef`/`TerrainValueNodeDef` in `MaterialDescriptionGraph.cpp`), not loaded from a document the module ships; `MaterialDescriptionGraphTests` checks its node definitions equal the library's. | OP8.2 moves the providers; the graph takes the terrain description's arguments (layer counts, sets) per program, which a static document does not express yet. | A parameterised graph document in the terrain module, loaded through ORGMaterialsMtlx at preprocess. | OP8.2. **Closed in OP9.4:** the terrain module ships the material as a document (`Plugins/Terrain/shaders/terrain_material.mtlx`, both forms, with `terrain_land.mtlx`); BasicRenderer loads it through `ORGMaterialsMtlx` (`BrTerrain.cpp` `BrTerrainMaterialGraph`) and sets the row's constants by name (`BuildTerrainMaterialGraph`, `SetGraphConstant`). `TerrainSurfaceNodeDef`/`TerrainValueNodeDef` are gone; `MaterialDescriptionGraphTests` compiles both forms and the examples from the document. |
| W91 | The coverage dispatch's ray hits (`MATERIALS_COVERAGE_DISPATCH`, any-hit tests of class 3 coverage) declare no provider resources: a coverage program whose providers read a resource set would read undeclared slots in a hit. | No current coverage program binds a provider with resources (terrain has no coverage program). | Declare the union on the hit-test passes as on evaluation, when OP8.3's example module gives a coverage program a resource view. **Closed 2026-12-15 (OP9.2):** while a coverage dispatch exists (`BrMaterialCoverageDispatchTarget()`), CLod's ray hits declare the provider resource union (`BrCLodHost.cpp` `declareRayHits`, `DeclareBrProviderResources`), and so does the raster interface `clod.material.raster` (`BrCLodBindings.cpp` `RegisterBrCLodRasterInterface`). The frame update refreshes the interface when the coverage dispatch changes and when the union grows (`RendererFrameUpdate.cpp`). Proven by `record-list-coverage` and `record-list-coverage-rays`: a coverage program reads `demo.splats`, and the card keeps its west half in the main view, in the virtual shadow map's shadow and in the ray-traced shadow (floor shadow tiles IoU 0.97). The declarations are the whole union (W105). | OP8.2 |
| W92 | CLod's named attribute sets keep the UV-set names in its API and cache (`UvSetData`, `uvSets`, `uvBits`, `CLodPageDecoder` "UV set"): a set gains `components` (1 or 2) and `weight` (its simplification weight, 0: the default), and the component count goes in `uvBits` bits 16+ only when it is not 2, so every cache written before reads the same. | A rename touches every CLod consumer and the converter fingerprint's files, which turns every warm run cold, for names only. | Rename to attribute sets with the next change that bumps the CLod cache layout anyway. | OP8.3 |
| W93 | The glTF importer reads a named attribute (an accessor whose name starts with `_`, the glTF custom-attribute rule; `_example.mask` is the stream `example.mask`) of 1 or 2 float components, and only on a primitive that also has `TEXCOORD_0` (`GlTFGeometryExtractor.cpp`). USD (OP9.6b): a float primvar a material network reads (`geompropvalue`, `UsdPrimvarReader_float`) is a one-component set, not flipped, after the texture sets and `st` (`USDGeometryExtractor.cpp`, `BuildMaterialUvSetDescriptors`); a two-component read of a texture set is that set's `texcoord` (`BindNetworkUvSets`). NIF imports no named streams. | The named sets follow UV set 0 in CLod's set list, which the clustering treats as the primary set. | Allow a named set without UV set 0 once CLod's set list does not assume set 0 is the texture set; (USD primvars: done in OP9.6b.) | OP8.3 |
| W94 | A resource view's addressing is generated for `world-planar` and `uv` only (`MaterialHlsl.cpp` `ViewRead`, `materialProviderView.hlsli`); `screen` and `instance` parse (`ParseViewAddressing`) and the generator reports an error for a program reading such a view. | No provider of those addressings exists; their coordinates (the pixel, the instance row) differ per host and are not host inputs yet. | Generate them with the first provider that needs one. | OP8.3 |
| W95 | Only the demo registers the example module (`BR_DEMO_EXAMPLE_PROVIDERS` `startup` or `late`, `src/Integrations/ExampleProviders`): two recipe extensions, the wetness pass in the visibility epoch and the exports (no pass) in every frame graph (`kNoFrameEpoch`, which `PipelineRecipe::AddExtension` now accepts), both kept in path-traced recipes (`KeepExtensionWhenPathTraced`; `MakePathTracedRecipe` drops every other extension, as before). SARP does not link the module. | The module is a fixture proving the provider shapes in-tree; a module whose exports another epoch reads has no single-extension form (an extension's passes and resources share its epochs). | An ORG extension option for resources visible to later epochs' graphs, if a second module needs it. | OP8.3 |
| W96 | `mask_sphere_twin.glb` (`make_fixtures.py`) has a material that differs from `mask_sphere.glb`'s by a hair (base colour 0.8, 0.5, 0.31), not the same clay. | Two equal-content materials loaded together hit D61, whose logged error fails the demo. | **Closed in OP8.4:** D61 is fixed; `make_fixtures.py` emits the twin with the same clay material again. | OP8.3 |
| W97 | Hair registers its contributor program through BasicRenderer's compatibility entry, `br::render::RegisterContributorProgram(const OpenPBRSurfaceArguments&)` (`include/BasicRenderer/Assets/ContributorProgram.h`), which builds the OpenPBR graph and forwards to the module's `materials::RegisterContributorProgram` with BasicRenderer's host (`GetContributorProgramHost`: the content providers, compile options, source store and host defines). Grass (SARP) and the example contributor call the module API directly. | Hair's files belong to the hair session (`src/Integrations/Hair`, `Plugins/Hair`), so OP8.4 does not edit its call. The entry keeps hair's program key, defines and surface unchanged. | The hair session moves its call to `materials::RegisterContributorProgram(graph, *host.providers, host.options)` (as `GrassMaterialProgram.cpp` does), then the OpenPBR overload goes and `ContributorProgram.h` keeps only the host. OP8.5 wrote the exact edits in Materials_Session_Handoff.md §7: the call in `BrHairShaderInterfaces.cpp`, `hairSurfaceWrite.hlsli` including the module's `materialSurfaceWrite.hlsli` directly, then (materials side) the overload and the `Include/slab/surfaceContributor.hlsli` forwarder deleted. Still open at OP8's close. **Closed 2026-12-16 (CS1):** `BrHairShaderInterfaces.cpp` registers through `materials::RegisterContributorProgram(BuildOpenPBRSurface(HairArguments()), *host.providers, host.options)` with `GetContributorProgramHost()`, as grass does; the OpenPBR overload `br::render::RegisterContributorProgram` and its definition are gone (`ContributorProgram.h` keeps the host). | OP8.4 |
| W98 | The provider defaults debug view (`MATERIALS_DEBUG_VIEW_PROVIDER_DEFAULTS`, BasicRenderer output type 80) is shown by program bins only, in their debug variant (`kMaterialProgramHostDebugViews`, which a program noting its defaults now takes like terrain: `GeneratedProgram::notesDefaults`). Ray hits, the path tracer, forward/AVBOIT buckets and contributors compile the notes out (the macro is empty there). A program noting its defaults also gets the terrain's RVT telemetry dimension (harmless defines, three debug variants per geometry in the preprocess). Unbound geometry streams (`geomprop`, `BindingState::Deferred`) and host values are not noted. | The view is a debug aid for OP8.3's missing cases; the bins are where primary-visibility pixels are evaluated, and the debug dimension already existed there. Noting unbound streams would give every content program reading a vertex attribute debug variants. | Becomes OP0's debug program variant (taps) when programs get one (W31), which can carry the notes to every host. | OP8.4 |
| W99 | The example contributor (`Plugins/ExampleContributor`) is raster only: its pass writes the surface of primary-visibility pixels (ray-sphere per pixel against the scene depth), its extension is not kept in path-traced recipes and it has no ray hits, so `contributor-coat` runs deferred and stochastic, not path traced. Only the demo registers it (`BR_DEMO_EXAMPLE_CONTRIBUTOR=1`). | A contributor's surfaces are its own geometry's; giving the example ray hits would mean a hit group of its own, which the module API does not need to prove the record write. | A contributor with ray hits (hair's strands, when traced) proves the record write in a hit; the example gets one if the module API grows a hit-side write. | OP8.4 |
| W100 | `SlabSurfaceTests`' fuzz lobe check (the lobe's integral against its albedo) allows max(1% of the albedo, 6e-4) instead of 1% with a floor of 1e-2 of albedo. | The reciprocal sheen's albedo A (M1) is linear between the fuzz table's 32 mu nodes, while the lobe's reverse half reads R and the LTC at any mu_l: 5.2e-4 at fuzz roughness 0.2, mu 0.25 (A 0.038, falling steeply), 1.4% of it. | A finer mu axis for A (a table of its own), or A at the lookup's mu from the lobes the lookup reads. | OP9.1 |
| W101 | `SlabKindGenericTests` bounds `SlabSurfaceModel::DirectionalAlbedo`'s closed form against the layered BSDF's integral at 0.05 (worst 0.041). | The closed form averages a cover's transfer over nine directions per lobe, which the Fuzz cover's grazing reflectance defeats (D58); nothing in the renderer reads it. | A transfer the closed form resolves (more directions, or the cover's own average transfer). | OP9.1 |
| W102 | The per-kind fit checks on the GPU are `MaterialsSurfaceGpuTests.registered`'s fit part (random forms holding every registered kind, `ToSlab`, merges and folds against `ApplyFitPlan`), not `SlabKindGenericGpuTests`, which §11.5 named. | `SlabKindGenericGpuTests`' shader holds the kinds' own HLSL, not the fit's (`surfaceFit.hlsli` needs the form types); the registered fit part already runs the GPU fit per kind against the CPU's. | **Closed in CS4 by naming the test that does it:** §11.5 now names `MaterialsSurfaceGpuTests.registered`'s fit part as the per-kind GPU fit check. A second copy in `SlabKindGenericGpuTests` would compile the fit (`surfaceFit.hlsli` and the form types) into a shader that holds only the kinds' own HLSL, for a check that already runs per registered kind against the CPU's `ApplyFitPlan`. A fit entry in `SlabKindGenericGpuTests` (each kind's `ToSlab` and a two-sibling merge on WARP against the CPU checks). | OP9.1 |
| W103 | One texture handle type exists, the 2D handle (`filename` values: a record field, a node argument, `image`'s `file` from a list read). Records hold `float`, `integer`, `vector2`-`vector4`, `color3`, `color4` and `filename` fields (`ParseRecordSchema`). Handles from data are 2D textures sampled with the sample's own gradients. | §3.1 asks for a type per dimension. Every fixture and the land function (OP9.4) sample 2D textures; MaterialX's `filename` has no dimension, so a 3D or cube handle needs a brlib type of its own. | A brlib handle type per dimension (3D, cube, array) when a material samples one through data. **Closed 2026-12-17 (CS3c):** brlib typedefs `brtexture2darray`, `brtexture3d` and `brtexturecube`, record fields of those types (four words, like `filename`), `br_list_get_<type>` for each, and the sample nodes `br_image2darray(file, layer, default, texcoord)`, `br_image3d(file, default, texcoord: vector3)` and `br_imagecube(file, default, direction)` for `float` to `vector4` (ops `BrImage2dArray`, `BrImage3d`, `BrImageCube`, appended to the `Op` enum; the nodedefs appended to `brlib_defs.mtlx`, so no earlier definition index moves). The module samples them in HLSL (`materialTextureDims.hlsli`, `SampleGrad` with the coordinate's gradients through the descriptor heaps); a host without heaps defines `MATERIALS_HOST_TEXTURE_DIMS` (the codegen test does). They are handles from data only: a literal value binds nothing. No streaming feedback for them (resident textures). Fixture `texture_handles.mtlx` (MaterialsCodegenGpuTests, against the reference; a mutated twin fails each of the three). `filename` stays the 2D handle. Language reference §3.8. | OP9.2 |
| W104 | The generated code opens a record list once per read (`MaterialHlsl.cpp` `ListOpen`: each `br_list_count`/`br_list_get_*` emits its own `MaterialsListOpen`, which loads the state rows and the cell's header), and relies on DXC to merge the repeated loads. The demo's list material has 7 opens per element; LS3's measurement is +0.077 ms (+9.7%) on `EvaluateMaterialGroups` deferred against constant handles. | It keeps every read independent of slice splitting and of the order the generator visits nodes; one open per (provider, coordinate) is a common-subexpression pass over list reads that no fixture needed. | Open each list once per program body and coordinate (a `MaterialsList` shared by its reads), with `fold` (OP9.3) or when a profile shows the repeated opens. **Closed 2026-12-15 (OP9.3):** the generator opens a list once per function body and coordinate and its reads share the open (`MaterialHlsl.cpp`); generator version 16. Programs without list reads generate the same text. | OP9.2 |
| W105 | While a coverage dispatch exists, CLod's raster interface and its ray hits declare the whole provider resource union (W89's), not the sets the coverage programs read. A change to the dispatch, or growth of the union, rebuilds the graph once (`RefreshBrCLodRasterInterface`). With no coverage dispatch nothing changes: SaveLab's coverage set is empty. | Declarations are graph structure (W89's reason); the union is the set the evaluation passes already declare. | Declare per dispatch from its programs' sets, with W89's exit. | OP9.2 |
| W106 | `demo.splats`' textures are pipeline textures, not material textures (`isParticipatingMaterialTexture` false, `BrDemoSplats.cpp`): they have streaming id 0, so no scenario streams a texture reached through a handle from data. The per-texture feedback for data handles (`materials_program_host.hlsli` `MaterialsHostSampleRole`, the `MATERIALS_ROLE_DATA` branch: `RecordTextureStreamingFeedback` with the handle's streaming id) compiles in the full host and is exercised only with id 0, which records nothing. The point-only and raster-sample hosts (displacement points, coverage) record none, as the kernel's footprints for role textures are not reported there either. | A material texture is owned by the material texture registry and its streaming; the demo's list is host data with no material. Its textures load whole. | A host list whose records hold streamed material textures (the land function, OP9.4, or SARP's in OP10), with a scenario that checks their residency moves with the feedback. | OP9.2 |
| W107 | `BrDemoSplats` reads its textures' readiness from the textures (`ReadyImage`: a published image), not from `br::textures::LoadTexture`'s callback, which never fires for them (D69). | D69 is outside OP9.2's scope (texture streaming); the demo needs readiness only to report it (`demo.splats` returns `uploaded_textures_ready`). | Use the callback once D69 is fixed. | OP9.2 |
| W108 | `MaterialsCodegenGpuTests` serves record lists from a bound buffer (`g_lists`, t9; the test host defines `MATERIALS_HOST_LIST_LOADS`) and compiles resource views out (`MATERIALS_HOST_NO_VIEWS`), because its WARP shaders are `cs_6_2` with no `ResourceDescriptorHeap`. The default heap loads (`MaterialsHostListRow`'s `NonUniformResourceIndex` on the export, the state through the heap) run only in the demo scenarios (`record-list`, `record-list-pt`, `record-list-coverage`, `-rays`). | The test's shader model; the accessor logic (missing cases, cell lookup, field rows, handles) is the same code either way. | **Closed in CS4:** the codegen test compiles at `cs_6_6` and serves the lists through a descriptor heap as the renderer does (`SlabGpuHarness.h` `RunOnGpu`'s `heapBuffers`: structured `uint4` SRVs at heap indices 0 and 1, a 1.1 root signature with `CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED`; the state at 0, the export at 1). The module's loads (`MaterialsHostListRow` with `NonUniformResourceIndex`, the state through the heap) now run in the test, and both defines are gone from `materialProviderView.hlsli` and the test host. 86 of 86 cases pass on the hardware GPU and on WARP (uncached DXIL), the record-list cases included. t9 stays bound to an unused 16-byte buffer because `tests/data/materials_codegen_test.hlsl` (its comment still names `g_lists`) is a line-ending-only file this stage does not touch. Run the codegen test at SM 6.6 on WARP, then drop both defines. | OP9.2 |
| W109 | `MaterialsCodegenGpuTests`' host (`tests/data/materials_codegen_test.hlsl`) bound the fuzz table under every `SLAB_TABLE_*` name, so a program that runs the fit in program (the parameter fold's merge) read the wrong GGX, FON and average tables and disagreed with the CPU twin. | The test host had never run a fit; only the fuzz table had a reader. | **Closed 2026-12-15 (OP9.3):** the test binds the baked GGX, FON and average tables at t10-t12 (`BakedSlabTables()`) and the host names each. | OP9.3 |
| W110 | A call argument is read conservatively by the coverage slice: a surface argument passed to a function body that never reads it still makes the caller's inputs (the root base's `Nworld`) live in the coverage slice, so the program and its canonical form differ (two `Nworld` externals) and identity is not a fixpoint. | Slice analysis treats a call as reading all its arguments; it does not look into the callee's reads. | Workaround (OP9.3): the MaterialX loader drops a fold's `default` argument when the body does not read it (`MaterialsMtlxLoader.cpp` `BodyReads`). Exit: the slice analysis reads through calls (an argument is live only if the callee's slice reads it), then the loader's special case goes. **Closed 2026-12-16 (CS1):** slice analysis reads through calls (`MaterialGraph.cpp`): a `Call` or `Fold` argument input takes only the callee parameter's slice mask and coverage read (`ParameterReads`, collected from the body's `Parameter` nodes), `Call` leaves the conservative coverage rule (external and custom nodes keep it), and `AnalyzeSlices` iterates until the parameter reads are stable. The loader's `BodyReads` and the dropping of an unread fold `default` are gone (`MaterialsMtlxLoader.cpp`). | OP9.3 |
| W111 | Two GPU-against-CPU bounds are loosened for the Kulla-Conty compensation lobe: `SlabSurfaceGpuTests` evaluate 1e-5 to 5e-5 (measured 1.83e-5, a smooth metal at a grazing view) and `SlabComposeGpuTests` BSDF 1.5e-2 to 4e-2 (measured 0.021, varnished metal at 80/80 degrees). | The lobe divides (1 - E(l)) (1 - E(v)) by 1 - E_avg; at low roughness all three are small differences read from tables, so the f32 table interpolation (64 mu nodes, linear) is a larger share of the result than it was of Turquin's factor. The GPU tables store each node's exact complement only through (1 - a) - b at the node; between nodes it is interpolated. | Workaround (OP9.3b): the two bounds raised, with comments at each. Exit: a 1 - E table on a grazing-dense mu axis (and a finer roughness axis near 0) baked by SlabCore's table build, then the old bounds. | OP9.3b |
| W112 | The graph form (`M_terrain_land`) has no terrain or RVT debug views: they are written by the custom node (`BrTerrainNodeSurface`'s `BrTerrainWriteSurfaceDebugPixel`, under the host's debug hook), which the graph form does not run. CLod's normal spread and the Reyes RVT normal blend are applied per layer and to the RVT's values before the merge (`BrTerrainLandAdjust`), which is close to, not equal to, the custom node's adjustment of the blended surface. | The debug views need the whole terrain surface in one place, which only the custom node has. | A debug hook on programs (the materials debug views over the generated surface), with W31. | OP9.4 |
| W113 | The RVT's host bake compiles the land program for one row: terrain set 0 and the geometric displacement's sample flags, inline in the bake pipeline (`BrTerrainRvtBake`). BasicRenderer has one active terrain set, so this is every row it has. | The bake pipeline is the terrain module's and compiles once per graph build; a block per set would need the bake to read rows from the material table by set. | Read the set's row from the program table in the bake (a host input) when a host has several sets. | OP9.4 |
| W114 | The graph form's glint coordinate (`terrain_glint_texcoord`) and its footprint come from the world position's gradients through the graph (the closure's glint coordinate and its gradients as the generated program passes them), not the custom node's tangent-plane footprint (`TerrainSetSurfaceGlint`): the glints' filter width differs slightly at grazing angles. | The graph cannot reach the tangent-plane gradients the custom node computes from the camera. | A host input for the tangent-plane gradients, or accept it. | OP9.4 |
| W115 | The terrain's overlay source (`terrain-blend*`, `terrain_overlay_source.hlsli`) composes the module's evaluation (`TerrainEvaluateSurface`) in both forms: meshes blended into a land-form terrain take the custom form's surface. | The overlay source is a provider function, not a program; its surface is the custom form's by construction. The two agree within the demo's RULES (OP9.4's `terrain-blend*` in the land form). | Compose an overlay source from a program's surface slice when one is registered (OP7's source API). | OP9.4 |
| W116 | The land form's RVT bake variant (`TerrainRvt.hlsl:TerrainRvtGeneratePagesCS` with `TERRAIN_RVT_HOST_BAKE` and the program's inline block) is compiled when a land-form graph is first built, not by the preprocessor; the compile manifest replays it afterwards. | The variant depends on the run's form (`BR_TERRAIN_FORM`), which the preprocessor does not choose. | **Closed in CS4:** the preprocess compiles the land form's bake variant whatever form the recorded runs used. `PreprocessMaterialPrograms` takes the land bake (`BrTerrainLandRvtBake`, made once, the program `BrTerrainRvtBake` returns under the land form) and compiles every recorded page generation pipeline (`TerrainRvt.hlsl:TerrainRvtGeneratePagesCS`, the custom form's) again with `TERRAIN_RVT_HOST_BAKE` and the bake's defines after its own, as `Terrain.cpp`'s `DeclareBake` appends them (`PSOManager::PrecompileRecordedShaderBundlesWithTrailingDefines`; the summary line reports "terrain RVT land bake: N bundles compiled (M as recorded)"). Proof: the bake program had changed since the only recorded land launch (key 70a157770d3eba92, not recorded; "1 bundles compiled (0 as recorded)"), and the first land-form launch after the preprocess compiled nothing (`terrain-displacement --terrain-form land`, run 20261217_141236, KEEP: "the RVT bakes the land form's program 70a157770d3eba92", 0 compiled). Preprocess the bake variant of both forms when the form becomes a setting the preprocessor sees. | OP9.4 |
| W117 | MaterialX's PugiXML is compiled with its namespace renamed (`cmake/MaterialX.cmake`: `pugi=MaterialX_pugi` on `MaterialXFormat`): the renderer library links `ORGMaterialsMtlx` since OP9.4, and a binary that also links vcpkg's pugixml (assimp's; `CLodCacheTool`, the host) had duplicate `pugi::` symbols. | MaterialX compiles its own PugiXML release into `MaterialXFormat` and uses it only inside `XmlIo.cpp`. | Build MaterialX against the vcpkg PugiXML when their releases agree. | OP9.4 |
| W118 | The terrain form is chosen by an environment variable read once by BasicRenderer (`BR_TERRAIN_FORM`: custom, the default, or land; `BR_TERRAIN_HOST_BAKE=0` keeps the module's bake under the land form), not a renderer setting or a terrain module option. | The module ships both documents and loads neither (Q1); choosing one is the host's. A setting would need the terrain programs rebound and the RVT rebuilt on change. | **Kept in CS4:** no user needs a run-time switch yet, and with W116 closed the environment choice no longer costs a compile at the first land-form launch. The fix stands as written. A renderer setting that rebinds the terrain rows and rebuilds the graph, when a user needs to switch at run time. | OP9.4 |
| W119 | The terrain module's `TerrainEvaluateSurface` (`terrainCommon.hlsli`, the custom-node form and the module's own bake) keeps its own body, a copy of the code `TerrainTrySampleRvtSurface`, `TerrainBuildLayerContext` and `TerrainSampleLayer` factor out for the graph form's layer nodes; the two are kept in step by hand. | Built on the helpers, `EvaluateMaterialGroupsPass` at SaveLab's terrain pose went from 1.23 to 1.47 ms (+19%; census +12%, terrain-grass +17%), with the generated program text unchanged; with the single body back, 1.258 ms against pre 1.232 (OP9.4, runs 20261215_192401 and the A/B after it). DXC's code for the layer loop over the context struct (about 40 words, passed by value) is the likely cause; it was not taken further. | **Kept in CS4:** not attempted. Closing it needs the helpers to compile as well as the single body (or the context passed as scalars) and a SaveLab A/B of `EvaluateMaterialGroupsPass` at the terrain pose within the 3% rule; the stage's budget went to D124. The duplication is still two copies kept in step by hand. One body, once the helpers compile as well (or the context is passed as scalars). The graph form's layer nodes pay the same code (LS6's numbers include it). | OP9.4 |
| W120 | The land form's RVT bake (`terrain_rvt_bake.hlsli` `TerrainHostBakeSurface`) stores albedo and metallic recovered from the merged slab's diffuse albedo and F0 by their luminances (`D = A (1 - m)`, `F0 = lerp(0.04, A, m)`); where F0's luminance comes out at or below 0.04 the metallic is 0. Small metallics on dark layers are lost: SaveLab's terrain pose has the record's metallic-workflow identity flag (bit 8) clear on about half of its terrain pixels in the land form, set in the custom form. | The RVT's layout is the module's (albedo, normal, roughness, metallic, occlusion); the slab has no metallic. | Store the slab's F0 (or a metallic the fold carries as a parameter) in the RVT, if the land form's bake is kept. | OP9.4 |
| W121 | A graph-sourced glTF material's row (flags, technique, the fixed texture slots the ray tracing alpha test and the opacity micromap bake read, `MaterialData`) is still made from a `MaterialDescription`: `Material::CreateFromGraphSource` builds one from the glTF arguments (`GltfRowDescription`, `Material.cpp`), mapped as the importer mapped them before OP9.5; only the content program comes from the source (`MaterialGraphSource`, `BuildMaterialGraphSourceGraph`). | The row and its consumers (technique, OMM identity, streaming slots) read descriptions; deriving them from a program is beyond OP9.5. | Rows from the program and its source: the row's flags from the compiled material (alpha mode, two-sided), the streamed slots from the source's textures; then `GltfRowDescription` goes. OP10 (not taken in OP9.7: the program-set archive does not derive rows, and rows from the compiled material are SARP's row work in OP10 as well). **Closed 2026-12-16 (CS1b):** SlabCore `MaterialRow.h` derives the row from the graph the program compiles from (`DeriveMaterialRowTraits`: alpha mode, sides, displacement, images) and the program's coverage row (`CoverageRowMicromapEligible`); `Material::CreateFromGraphSource` packs them for every graph source (glTF, network, document): blend draws in the OIT pass, mask is alpha tested, the graph's sides are the raster key, the images are the streaming set (`ForEachReferencedTexture`); no fixed slots, no description coverage (the row tests nothing and has no micromap until the program binds its coverage row). `GltfRowDescription` is gone; BasicRenderer's sides rule (a base colour texture with alpha) is applied to the glTF source first. Left: W156. |
| W122 | The loader's UsdPreviewSurface is still built by the loader's own small graph (`StandIn::Base`/`Coat`, `MaterialsMtlxLoader.cpp`) and `kStandInCoatThickness`, not by brlib functions; `open_pbr_surface`, `standard_surface` and `gltf_pbr` call brlib's (OP9.5). | OP9.6 owns USD. | A `ND_br_usd_preview_surface` function in `brlib_ng.mtlx` (OP9.6). **Closed (OP9.6a):** `br_usd_preview_surface_base`, `_specular_base` and `_clearcoat`; the loader and the network walker call them through `MaterialSurfaceShaders` (SlabCore). |
| W123 | A glTF material's registered-kind base (`BR_materials_kind`) is built in C++ inside `br_gltf_material` (`Body::BuildGltf` with the kind schema's node, as `br_openpbr_surface`'s KindBase), not by a brlib function. | A kind's schema node is only known at run time (a module registers it), and a brlib function names a fixed node. | A brlib function per registered kind, generated with the kinds file, or a function taking the kind as a structure argument. **Closed 2026-12-16 (CS3):** brlib `br_gltf_base_inputs` (diffuse albedo, F0, emission); `br_gltf_pbr_base` and the registered kind's base both take it. |
| W124 | One `KHR_texture_transform` per glTF material, the first texture slot's (`ReadMaterialUvTransform`, a warning when slots differ), as before OP9.5. | The proxy row and `br_openpbr_surface` carry one affine map. | A transform per `TextureSlot` in `GltfMaterialArguments` (the graph can take one per image read; the row keeps one). **Closed 2026-12-16 (CS2):** Each `TextureSlot` carries its own `KHR_texture_transform` (`GltfTextureTransform`; `GltfMaterialArguments::textureTransform` removed, `kGltfMaterialVersion` 4, scene cache material version 8); `BuildGltfMaterial` groups the present slots by transform and emits one affine per group (`uv_affine_*`, `uv<k>_affine_*`). The proxy row keeps one (the first group's, W158). MaterialLibraryTests `gltf per-slot transforms`. |
| W125 | `ANISOTROPY`'s tangent direction is stored in its extension payload (world space, a 32-bit octahedral code), not in the record's basis table as §11.5 OP9.5 planned. | The extension unit had room and the basis table holds normals only; a tangent there needs a layout change. | The basis table carries a tangent (with the normal's sharing) when a second Frame kind or shared tangents need it. | OP9.5b |
| W126 | A Fresnel or Frame extension's factor multiplies the closure's whole specular response, including the Kulla-Conty multiple-scattering lobe and the layered transfer, and its albedo and sampler stay the closure's (path tracing samples the isotropic lobe and weights by the factor). | The extension interfaces are factors on the specular, as Distribution's is; the closure's tables know no film or anisotropy. | The factor on the single-scattering lobe only, with the multiple-scattering term from the modified albedo, and anisotropic sampling for Frame kinds. **Closed 2026-12-16 (CS2):** A typed Slab closure's specular is split (`SlabEvaluateSpecularSingle`, `SlabEvaluateSpecularMultiple`; `SlabClosureSlabEvaluateExtended`, `MaterialsLightingClosureExtended`, SlabCore `SlabSurface::Evaluate`): the factor multiplies the single-scattering lobe of the unbaked closure; the Kulla-Conty lobe and the diffuse complement come from the baked closure (`BakedClosure`: thin film's averaged F0, anisotropy's RMS alpha), and lobe selection and pdf use it too. White furnace at anisotropy 0.9: |E - 1| 0.057 (0.286 before); film over a white dielectric: largest E 1.021 (1.034 before) (SlabRecordTests). Sampling stays isotropic (W157). | OP9.5b |
| W127 | Image-based lighting (`FormSurfaceClosureIBL`) applies no closure extension of any interface: thin film and anisotropy show in direct light only. | IBL reads prefiltered maps by the closure's own F0 and roughness. | IBL takes each extension's `Bake` (F0, F90, roughness), as the fit does. | OP9.5b. **Closed in OP9.5d:** `FormSurfaceClosureIBL` lights each closure as `MaterialsLightingImageClosure` returns it, a Slab closure with each Fresnel and Frame extension baked in by its kind's `Bake` (in list order), so the split sum takes the film's average F and the anisotropic lobe's RMS roughness for its albedo and prefiltered lookup (W134). Compiled out without registered Fresnel or Frame kinds (SARP). The path tracer has no split sum (it samples the environment). `iridescence` 0.034-0.039 and `anisotropy` 0.036-0.059 (bound 0.074-0.076) after. |
| W128 | Only the demo registers the glTF extension kinds (`materials::RegisterGltfExtensionKinds`, `BR_DEMO_GLTF_EXTENSION_KINDS=0` turns it off); SARP does not, so SaveLab is unchanged and a glTF with iridescence or anisotropy loads its base with a warning there. | A host opts in to extension kinds (they cost every lighting shader the typed dispatch). | SARP registers them when it imports glTF content that uses them. | OP9.5b |
| W129 | The anisotropy direction ignores `KHR_texture_transform`'s rotation (the one transform per material of W124 rotates the texture read, not the tangent frame), and the thin film's factor is evaluated at l . h with the closure's F0 as the base's Fresnel. | One transform per material (W124); the film's base IOR is the closure's F0. | Per-slot transforms (W124's exit), rotating the direction with the transform. **Closed 2026-12-16 (CS2):** Per-slot transforms (W124): the anisotropy angle is `anisotropyRotation` less the anisotropy texture's own rotation, so the direction turns with the texture (MaterialLibraryTests `gltf per-slot transforms`). The thin film's l . h and base F0 half stays (W157). | OP9.5b |
| W130 | `KHR_texture_procedurals` graphs take only primitive and provider nodes (`MaterialProcedurals.cpp`): an image or texture node, a `brlib` function or a nested nodegraph refuses the graph, and the importer warns and keeps the slot's fallback texture. | An image node's `file` input names a glTF texture by index, which the walker does not map to a texture handle; brlib functions need the library's call form. | Map an image node's `file` input to the glTF texture (its handle in the graph, as OP9.2's handles) and call brlib nodes through the library. **Closed 2026-12-16 (CS3):** image files by texture index, and the library table's value functions (brlib's and the MaterialX stdlib definitions implemented by node graphs), in procedurals and USD networks. | OP9.5c |
| W131 | The `gltf-extensions` checks judge tiles, not pixels: a weight-0 sphere by its mean luminance within 1% and its 16-pixel tiles' mean absolute difference within 2%; raster against path traced by each sphere's change against the base row's, with each mode's noise (the spread of the rows that render as the base) added to the blend tolerance, a sweep row's changes taken against its own weight-0 sphere, and the texture rows (unlit, texture transform, procedurals) by their ratios over the row's mean; the spheres from raster's depth; path traced `emissive_strength` at weight 0 recorded, not judged. | Raster's stochastic lighting differs per pixel between two steps of one launch where nothing changed (1.7% per pixel on a sphere, 0.25% per tile, a 0.1-0.2% offset per step); the row's emitters light its weight-0 sphere in path tracing (+1.1%); a texture row's change against the lit base holds each mode's lighting of the base (raster's spheres are 17% darker than path traced's). | Deterministic stochastic lighting between steps (the DT row's SaveLab part); a scene per emissive sphere. | OP9.5c Re-measured in OP9.5d with D80 fixed: the base row's spheres are 26-28% darker raster than path traced under the sky and sun (0.70 before), and the sphere with no specular (`specular` at 0) as dark (0.735), so the gap is the indirect light raster has none of (the floor's bounce; direct light alone raster is 0.46-0.55 of path traced), not the environment's terms. |
| W132 | A `KHR_texture_procedurals` graph's values are program structure: two materials whose graphs differ in a value are two programs (the material's factors stay values), and the proxy row (`GltfProxyArguments`) drops a procedural slot to its factor. | The walker emits the graph's values as literals of the material's body; the proxy has no texture for it. | Promote graph values to parameters (as the factors are), and bake a procedural slot for the proxy. **Closed 2026-12-16 (CS3):** a graph's float, vector and colour values and files are the function's arguments (`ProceduralValueSink`); the proxy takes the evaluated material's mean (`GltfProxyArguments`). | OP9.5c |
| W133 | The `gltf-extensions` sheen row's raster against path traced bound has an allowance of 0.10 on top of the blend bound (`GLTF_ROW_ALLOWANCE`). | The sheen's split sum (8 filtered importance samples of the prefiltered environment) is an approximation `TestIblSplitSum` records (sheens alone 21% off under a sun lobe, 7% under a gradient); its sweep measured 0.116-0.122 under the sky and sun, direct light alone 0.061, inside the blend bound. The magnitudes: +4.5% raster against +3.0% path traced at colour 1. | A sheen IBL nearer the integral (more taps, or a fitted table of its environment response). | OP9.5d |
| W134 | Image-based light applies a Frame extension through its `Bake` (anisotropy: alpha toward the RMS of the two), not the anisotropic lobe's stretched reflection: under the environment alone the `anisotropy` sweep changes 0.7% raster against 3.6% path traced (under the sky and sun, the gate's lighting, 0.036, inside the bound). Since CS3d, on the pre-upscale image averaged over 16 frames, `gltf-extensions`' anisotropy row measures err 0.129 or 0.143 (raster's third sphere -0.29 to -0.30 against -0.16; 6 launches, runs 20261217_080030 to 081315): its allowance is 0.07 (`GLTF_ROW_ALLOWANCE`, was 0.037), bound about 0.155. | The split sum has one prefiltered lookup per closure; `Bake` is the extension interface every lighting path shares. | A bent reflection for Frame extensions (an interface member giving the lookup direction), or a per-kind IBL term. | OP9.5d |
| W135 | The proxy row's glTF sheen (`GltfShapeArguments`, the row's internal description, W121) weighs the fuzz by max(`sheenColorFactor`), not per texel as `br_gltf_sheen` does (max(factor x texel)); with a sheen colour texture the proxy's base scaling differs from the program's, and `MaterialLibraryTests` compares that fuzz by its weighted colour, the sheen's colour, which agrees. | An OpenPBR description has a one-channel fuzz weight texture; the maximum over a colour texture's channels is not a slot. | The row from the material's source (W121). | OP9.5d **Closed 2026-12-16 (CS1b):** the row is no longer a description (W121), so it carries no sheen; what remains is the proxy's, which reads no texture by design (`ProxyProgram.h`) and is drawn only while the program is not ready. |
| W136 | `fold`'s `M_fold_argmax` raster against path traced tolerance is 0.07, not the blend tolerance 0.05 (`FOLD_TOLERANCE`). | Its floor glints, and image-based light keeps a Distribution extension's smooth lobe: with the environment's sun kept (D80) its reflection on the floor is smooth in raster and sparkles in path tracing (tiles +-0.1 to 0.3 of the ratio there; elsewhere within 0.03). Measured 0.056-0.057 (0.047 before D80). The check judges which record's tint the fold picks per region, which that highlight does not change. | A glint term in image-based light (a Distribution extension's environment response). | OP9.5d |
| W137 | Material networks (`BuildSurfaceNetwork`, OP9.6) map `open_pbr_surface`, `gltf_pbr` and `UsdPreviewSurface` as the surface shader, not `standard_surface` (refused with this row's name). | The walker reads unset shader inputs from SlabCore's table of MaterialX's definitions (`SurfaceShaderInputDefs`), and standard_surface's has not been written: no USD content in the plan uses it. | Add its table (checked by the Networks defaults test) when a USD network needs it. **Closed 2026-12-16 (CS2):** `kStandardSurfaceInputs` (1.0.1) and `kStandardSurface100Inputs` (`ND_standard_surface_surfaceshader_100`: base 0.8, base_color 1) in `MaterialSurfaceShaders.cpp`; `SurfaceShaderInputDefs` / `FindSurfaceShaderInput` take the node definition; the walker's refusal is gone. MaterialsMtlxLoadTests `Networks`: both versions' defaults against MaterialX, and a coat-and-sheen network against its document. | OP9.6a |
| W138 | A USD material with a displacement keeps the description path (`ReadMaterialNetwork` refuses it with this row's name): UsdPreviewSurface's `displacement` connected or nonzero, or a connected displacement output. | Displacement (object Reyes, the displaced CLod build) is driven by the description's height map and scale, which a network's program does not state. | Build displacement from a network's displacement shader once programs carry displacement for imported content. | OP9.6b |
| W139 | Every USD material under a prim with BRNifly's metadata (a `customData` key starting `brnifly:`, as SARP's NIF stages carry) keeps the description path. | Those descriptions carry Skyrim's shader flags, decals, parallax and object Reyes, which no library function states; their UsdPreviewSurface networks would drop them. | OP10 (Skyrim content through the library). | OP9.6b |
| W140 | The `usd-materials` raster against path traced check takes a per-row allowance on top of the blend bound (`USD_ROW_ALLOWANCE` in `scripts/materials_gate.py`): `preview` 0.04, `openpbr` 0.03, `network` 0.05. Since CS3c, on the pre-upscale image, `openpbr` 0.06: its gold metal reads 11% bright against the base row because raster's base sphere has no floor bounce (D123, CS3d; err 0.103 against bound 0.111 in 6 of 6 launches). | Measured (OP9.6b, run 20261216_041957): raster lights a coat 8-10% below path tracing (D83's cause), a gold metal 7% and the specular workflow 9%, and `network`'s two-tile checker 9% (its lower half is lit by the floor's bounce in path tracing alone; its 4- and 8-tile spheres are within 0.04). The `openpbr` row measures the same on the description path in the pre exe (per-sphere ratios equal to 0.01, err 0.069), so the gap is the lighting's, not the import's. Errors 0.076-0.080 (`preview`, its specular-workflow sphere; three launches), 0.069-0.070 and 0.081 against bounds 0.091, 0.081 and 0.101. | Retire with D83 and a bounce term in raster, or judge per sphere against a lighting-only twin. | OP9.6b |
| W141 | A USD network or document material's row (flags, technique, the proxy's arguments, the fixed slots the ray tracing alpha test and the opacity micromap bake read) is the importer's description of the same material, as W121's glTF row is. For a network in the `mtlx` context or a document the description is what `ParseMaterialGraph` reads from the universal surface, often nothing: the default row (white base colour) for the proxy while the program compiles. | The row consumers read descriptions; the program is built from the source (`Material::CreateFromGraphSource`). | W121's exit: the row from the program. | OP9.6b **Closed 2026-12-16 (CS1b)** with W121: a network's or document's row comes from its graph (a document's `alpha_mode` and `two_sided` now reach the row; a network or document that does not build gives an opaque row). The importer's description still gives the gprim's sides, the proxy's arguments and the record flags (W156). |
| W142 | A network's normal map is read as authored: a two-channel normal texture is not reconstructed (`Material::SetNormal`'s reconstruction edits a glTF source only). | A network states its own normal decode (`normalmap`'s inputs); the description path's reconstruction rule has no node. | A reconstruct node, or a two-channel rule in the image's colour handling, when content needs it. **Closed 2026-12-16 (CS2):** A network's UsdUVTexture whose file is two-channel unsigned (BC5, R8G8; `br::import::ReadImageHeader`) gets blue = 0.5 + 0.5 sqrt(max(1 - x^2 - y^2, 0)) from red and green before scale and bias (`USDMaterialNetwork.cpp` TextureTail). MaterialDescriptionGraphTests `usd networks` (`/W/Rg`). Signed and grey-alpha files are read as authored (W159). | OP9.6b |
| W143 | A MaterialX document named by a shader's `sourceAsset` reads no named streams: its `geompropvalue` nodes take their defaults. Only a network's primvar reads become streams (W93). | The importer collects stream names from the network before the document is loaded (the document loads when its program is built). | Collect a document's `geompropvalue` names at import (load it there). **Closed 2026-12-16 (CS2):** `slab::mg::MaterialRowTraits::streams` (geompropvalue literals); `br::materials::MaterialDocumentStreams` loads the document at import; `ProcessMaterial` and the geometry extractor's stream list take a document's streams as a network's. MaterialDescriptionGraphTests `usd networks`: the `sourceAsset` document reads `mask`. | OP9.6b |
| W144 | A network's `texcoord` and a primvar read of `st` see the importer's coordinates, (s, 1 - t) (`USDGeometryExtractor`), so a procedural on texture coordinates is mirrored in v against a USD renderer's; images read as the description path reads them. `UsdTransform2d` is conjugated by the flip (correct). | Every USD texture read is built on the flipped set, and an image node samples it directly. | Store st unflipped and flip in the image node, when a procedural's orientation matters. **Closed 2026-12-16 (CS2):** The row's premise was wrong (D102): a network's texcoord is st already, the host's (u, 1 - v) of the stored (s, 1 - t), so procedurals are not mirrored. The real defect was the flip around `UsdTransform2d`, which conjugated it (rotation mirrored, t translation negated); removed (`USDMaterialNetwork.cpp` Transform2d, USD manifest version 14). MaterialDescriptionGraphTests `usd networks` checks the read point against USD's formula at 30 degrees, scale 2, translation (0.1, 0.2). | OP9.6b |
| W145 | UsdUVTexture's `sourceColorSpace` `auto` reads sRGB when the shader prim has an `rgb` output, raw otherwise. | USD's rule (the file's own tag, else 8-bit as sRGB) needs the image's header at import; the output rule matches the fixtures and the description path. | Read the file's colour space when the importer opens it. **Closed 2026-12-16 (CS2):** `USDLoader::UsdTextureReadsSrgb`: sRGB, raw, else UsdPreviewSurface's auto rule from the file's header (`src/Assets/Import/ImageHeader.cpp`: PNG sRGB/iCCP/gAMA, JPEG, TGA, BMP, DDS, EXR, HDR; 8-bit with 3 or 4 channels is sRGB), used by networks and the description path alike; the resolved space is stored per binding (`TextureAndConstant::sourceColorSpace`, USD manifest version 14) so a cached load decodes as a fresh one (D100). An unreadable header keeps the rgb-output rule (W161). | OP9.6b |
| W146 | The demo's preprocess (`BasicRenderer.exe --preprocess`) takes scene content (the glTF and USD fixtures) from known usage, not by importing the scenes: a launch records each program it registers, with its source graph, as a usage file (`MaterialsPrograms/usage/u_<identity>.bin`), and the next preprocess compiles them. A scene no launch of this build has loaded compiles its changed programs at its first launch. The `.mtlx` documents (`--preprocess-documents`) are read directly. | Importing a scene offline means the importer without a device (textures, the scene cache's descriptions to graphs); known usage covers the gate's scenes after one launch, and a program the store already holds compiles nothing. | The preprocess reads the scene caches' material sources (glTF scene cache v7, USD manifest v13) and lowers them as SARP's does its payloads. Accepted by the owner for now (OP9.7b, 2026-12-16): open. | OP9.7 |
| W147 | The demo registers the example providers' shader prefix and the example surface contributor's shaders in every launch and in its preprocess, and their libraries and pass only when switched on (`BR_DEMO_EXAMPLE_PROVIDERS`, `BR_DEMO_EXAMPLE_CONTRIBUTOR`). A shader's store key covers the whole prefix table, so before this a launch with either switch re-keyed every shader, and one preprocess could not serve both. The change re-keyed every demo shader once. | One prefix table for every demo configuration. | The store key covers only the prefixes a shader's includes resolve through (ORG `ShaderStore`). Deferred by the owner as ORG work (OP9.7b, 2026-12-16): open. | OP9.7 |
| W148 | A known program is compiled against each registry the preprocess is given until one reproduces its identity: the demo gives three (with the demo splats and the example providers, the base, with the splats). The archive records the provider libraries (`name@version`) but does not check them. | A runtime that registered fewer libraries linked fewer names; the identity is the check. | Provider-library identity in the program's identity, and the archive keyed by it. **Closed 2026-12-16 (CS1):** a program records its link (`Program::unboundProviders`, from the link's unbound names, beside `providerVersions`), and an archive entry carries it (`bound` name/version pairs, `unbound` names; `kProgramSetArchiveVersion` 2). `ProgramSetLinkMatches(entry, registry)` picks the preprocess registry whose libraries hold every bound provider at its version and none of the unbound names, so no registry is compiled against until one matches (`ShaderArtifactCompilation.cpp`; the first registry where none matches). The program's identity is unchanged: the link is implied by it, the entry records it. | OP9.7 |
| W149 | The archive's provider resource union names every set the preprocess's registries read; a launch seeds only the sets its registered providers name (`ProgramSourceStore::SetResourceFilter`, `ProviderRegistryNamesResourceSet`), and the preprocess compiles the path tracer's closest hits once per registry's union, each program only where its sets all are (the demo: two libraries, without and with the splats). Found by the first demo run after the preprocess: `fold-pt` (splats on) grew the union and compiled every closest hit again (47 `pathTrace.lib.hlsl` compiles, one 38 s, timing the scenario out). | The slot file the closest hits include lists the union, so a launch's union is part of every hit's key. | Closest hits independent of the union (the slot scan in the library only), or per-set slot files. CS1 left it open: the closest hits compile with the main library's slot list (`CompileProgramLibrary(..., main.slotNames)`, `MATERIALS_PROVIDER_RESOURCE_SLOTS`), so a per-hit slot table in the path tracer's state (`PathTracePrograms`, `MakePathTraceState`) is renderer work outside CS1's format and API scope. CS3d proposed a per-hit-group slot table in `PathTracePrograms`/`MakePathTraceState`, replacing the closest hits' provider-resource slot union. **Closed in CS3e (owner's choice of A):** the path tracer's library names every registered provider interface's resources that the launch's provider registry names, sorted, all as optional slots (`BrProviderResourceSlotSets`, `SlotSetsLocked` in `BrProviderResources.cpp`), not the requested union, so a program bound mid-run changes no closest hit's slot list or store key; passes still declare only the union, and a program is live only once its sets are declared (`BrProviderResourcesLive`, unchanged). The preprocess compiles each registry combination's list (`ShaderArtifactCompilation.cpp`). The log line `passes declare provider resource sets ...` names the library's slot file, which stays the same across a union growth. Rejected B: a true per-hit-group table (the RHI has no local root signatures) needs a buffer of union positions the host uploads per selection, each closest hit filling its slots at entry through a 64-way switch over the root constants after repeating ray generation's row-to-program lookup, a new `ShaderLibraryInfo` indirect replacement map and a root constant: per-hit cost at terrain hits and a lasting API, for the same result. **Slot budget:** descriptor indices are 64 root constants; the library reads 35 names of its own plus the distinct provider resources it names: 61 with terrain's two sets (24 resources; the library already reads the two `demo.splats` exports), 64 of 64 with `example.wetness` (3) as well. No headroom for the demo with the example providers: one more provider resource and the library does not compile. `RegisterBrProviderResourceInterface` logs an error naming each interface and its count past the budget (`kBrProviderResourceSlotBudget`, 64 - 35), and the library's compile fails naming the count. A host that registers more provider resources than that needs B's table (or fewer root-constant names in the library). | OP9.7 |
| W150 | Known usage is recorded by BasicRenderer's content bind (`EnsureProgram`); a program registered another way (the hair module's slab program) records none. Its variants reach the preprocess only through the compile manifest, by generated file name, and the name covers `kHlslGeneratorVersion`: after a generator bump the first launch compiles them (OP9.7's bump test: `HairResolveCS`, one compile in `baselines`). | Usage needs the program's source graph, which only the host's bind has; the hair module's files are outside OP9.7. | Usage recorded by `ProgramRuntime::Register` from a source the registering host gives, for every host. **Closed 2026-12-16 (CS1):** `ProgramSource` carries the source `graph`, `options` and `hostDebug`; `ProgramRuntime::Register` records usage (`ProgramSourceStore::RecordUsage`, with the link) for a newly registered program whose source names its graph, for any host. `BrMaterialPrograms::EnsureProgram` passes them and records nothing itself. A contributor program (hair) is still not recorded: W155. | OP9.7 |
| W151 | `ProviderLibraryTests` and `MaterialFoldTests` are built only with MaterialX (they link `ORGMaterialsMtlx`): their libraries are document text, which only MaterialX reads since W88 closed. A build without MaterialX tests the serialized form through `ExampleProvidersTests` (the example library's `.mtlx.bin`) only. | The module reads no XML; text libraries need MaterialX. | The tests build their libraries as elements (`LibraryElement`) or read checked-in serialized forms, so they run in every build. **Closed 2026-12-16 (CS3):** the tests read their own text notation (`tests/TestLibraryText.h`) and run in every build; with MaterialX they check that it reads the same elements. | OP9.7 |
| W152 | A provider library's diagnostics name the document but no line: MaterialX keeps no source lines (the subset reader gave `file:line:`). A document MaterialX cannot read reports MaterialX's parse message. | W88: MaterialX reads the document. | Element paths in the messages (`nodedef ND_x/input p`) from the element tree. **Closed 2026-12-16 (CS3):** messages name the element by its path (`nodedef ND_x/input p`). | OP9.7 |
| W153 | MaterialX drops an element whose name repeats a sibling's without a diagnostic, so a library with two definitions of one name now keeps the first instead of failing with `ProviderDuplicate` (still reported for elements a host builds in code). | MaterialX's reading rule (`elementFromXml` skips duplicates). | `MaterialsProviderLibraries` (offline) scans the document for repeated sibling names and fails, or runs MaterialX's `validate()` on provider libraries as `TerrainProviderLibraryValidate` does for the terrain's. **Closed 2026-12-16 (CS2):** `materials::mtlx::ReadLibraryDocument` and `ReadLibraryDocumentString` scan the text first and refuse a name repeated among one element's children (LoadFailed, naming both), so `MaterialsProviderLibraries` and every MaterialX read of a library fail instead of keeping the first. ProviderLibraryTests `malformed`. | OP9.7 |
| W154 | `check_kind_mix`'s brush row counts a raster pixel brushed only when the pixel step moves its luminance by more than 0.4 of its own (`KIND_MIX_BRUSH_RASTER_CHANGE`), path tracing's at 0.1. | Raster's frame noise (history and the stochastic lights) moves about 10k pixels of the band at amplitude 0 (where the image must equal none) at 0.1, 400-600 at 0.4; path tracing's moves 0-1. The share plateaus at 0.4-0.5 (87-92%). | A raster A/A pair (or the amplitude 0 step) subtracted per pixel, or a raster without frame noise for captures. | OP9.8 |
| W155 | A contributor program (`materials::RegisterContributorProgram`: hair's slab program, grass, the example contributor) records no known usage, so after a generator bump its variants reach the preprocess only through the compile manifest, which names the old generated file: the first launch after the bump compiles them (hair's `HairResolveCS`). | A contributor's source graph is built by the contributor, and the manifest replay runs before the program preprocess, with no map from an old program file name to its successor. | Contributor programs record usage as `Register` does for content (the graph, options and key), or the manifest replay maps a program file to the current generator's name. | CS1 **Closed 2026-12-16 (CS1b):** both. `ContributorOptions::usageOptions` (BasicRenderer's host: `content`) and `usageName` make `RegisterContributorProgram` record the graph through `ProgramSourceStore::MakeUsage`, the entry `Register` records; and `PreprocessMaterialPrograms` compiles every recorded bundle that included a known program's old file again with its new file and namespace (`PSOManager::PrecompileRecordedShaderBundlesRenamingDefines`; counted as `known programs renamed` and `recorded bundles compiled with their new files`). Hair, grass, the example contributor and the terrain RVT bake name their usage. Not tried across a real generator bump (that preprocess is cold). |
| W156 | A USD network's or document's row takes three things from the importer's description (`MaterialGraphSource::row`), not from its graph: the gprim's sides (USD's `doubleSided` and the name heuristic, a mesh property OR-ed into the graph's), the proxy's arguments (`ApplySourceRow`, often the default white for an `mtlx` network or a document), and the record flags (metallic, coat, fuzz and glint bits a program's pixel stores, `GraphRecordFlags`; no shading reads them). The USD manifest stores that description beside the source (`ToCacheDescription` of a graph-sourced material now returns it as given). | Sides are the mesh's in USD, and the proxy's arguments are a fixed shape a graph does not state; neither is derivable from the program without evaluating it. | The sides as a field of the source (a manifest version bump), proxy arguments from evaluating the program's surface at a mid point (or no proxy for graph sources), record flags from the program's surface shape. **CS2:** left open; the next CS stage takes it (not OP10). No image depends on it today. **Closed 2026-12-16 (CS3):** `MaterialGraphSource::twoSided` (manifest version 16), proxy arguments and record flags from the evaluated surface (`EvaluateProxyArguments`); the description only names the material. | CS1b |
| W157 | Path tracing samples an anisotropic (Frame) lobe with the isotropic GGX of its RMS alpha (`MaterialsSamplingClosure`, `SlabSurface::Sample`): unbiased (the evaluation is the anisotropic lobe), its variance grows with the anisotropy. The thin film's factor is still taken at l . h with the closure's F0 as the base's Fresnel, and its diffuse complement comes from the baked (averaged) F0, not the per-direction film albedo (W126's film bound 3%, not 1%). | The extension interfaces give a factor and a bake, not a sampler; W126 needed only the energy split. | An anisotropic VNDF sampler for Frame kinds (an interface entry), and the film's albedo table. | CS2 |
| W158 | Per-slot `KHR_texture_transform` (W124) reaches the graph only: the proxy row (`GltfProxyArguments`, `MaterialData`'s UV transform), the description coverage row and the micromap bake carry the first transform group's (base colour's when present). | `br_openpbr_surface` and `MaterialData` carry one affine map. | Coverage rows from the program (they are, for a program-bound row); drop the proxy's transform with the description path. | CS2 |
| W159 | A network's two-channel normal reconstruction (W142) covers unsigned two-channel files only (DDS BC5, R8G8 UNORM): signed ones (BC5_SNORM) and grey-alpha PNGs read as authored. | The header names the format; signed data and grey-alpha need other decodes, and no content uses them. | Their decodes when content needs them. | CS2 |
| W160 | A description's coverage reads base colour alpha and opacity on one UV set (`DescriptionCoverageUvSet`: base colour's, else opacity's); a description whose two textures name different sets reads opacity on the base colour's. | `PerMaterialCoverageCB` carries one UV set for its reads. | A set per read, or the program's row (which carries each read's). | CS2 |
| W161 | `UsdTextureReadsSrgb`'s `auto` falls back to the texture's `rgb` output (the rule before W145) when the image header is not read: KTX2, a DDS FourCC float, an unresolved path. | `ImageHeader.cpp` reads PNG, JPEG, TGA, BMP, DDS, EXR and HDR. | Read the remaining formats' headers. | CS2 |
| W162 | The repeated-name check (W153) scans the document's text with its own small tokenizer (comments, processing instructions, quoted attributes), not an XML parser: CDATA and entity-encoded names are not understood. | MaterialX drops the duplicate before its tree can be inspected; its parser (pugixml) is not exported. | MaterialX reporting duplicates, or a parser the module links. | CS2 |
| W163 | A shaders-only preprocess checks the list of mod folders and the load order, not the files inside the folders: a mesh or texture edited in place goes unnoticed, and the next launch imports it and compiles any new program. | Checking every file costs what the full run's resolve does, and the mode is for shader work. | A change journal of the mod folders, if content and shader edits ever mix. | CS-P |
| W164 | The gate's demo step skips the `pre` side of `terrain` (`materials_gate.py` `NO_PRE`): a pre bundle built before CS3c-2 refuses the `hdr_pre_upscale` capture target its scenario now asks for. | CS3c-2 added the target; the pre snapshot was taken from HEAD before it. | **Closed in CS3d:** `NO_PRE` is empty; the pre snapshot (run 20261217_074532) was taken after CS3c-2. Empty `NO_PRE` at the next pre snapshot after CS3c-2's commit. | CS3c |
| W165 | `kind-mix`'s brush row, raster against path traced, judges raster's brushed pixels on 3 x 3 means of its HDR before the upscaler (`KIND_MIX_BRUSH_PRE_UPSCALE_BOX` in `scripts/materials_gate.py`). `check_kind_mix` judges raster's steps (the Mix weights' fractions, the brush) on that image in both passes, not on `hdr.bin`; the endpoints' reference comparisons (`compare_trees`) still read `hdr.bin`. | The 16-frame mean keeps the shadows' per-pixel noise in dark pixels: the amplitude 0 step moved 5386 pixels past the brush limit, so 8445 "brushed" pixels were mostly noise and 46.7% of them path tracing's (bound 80%; run 20261217_092242). With the means: 57 pixels moved at amplitude 0, 2985 brushed (upscaled image 3202 to 3439), 93.8% path tracing's. On `hdr.bin` the amplitude 0 change is the upscaler's history: 0.43% to 0.62% over 7 launches against a 0.5% limit (failed 3); before the upscaler 0.10%; `coat-mix` w0 on `hdr.bin` -0.058 to +0.017 and w1 1.001 to 1.034 over 8 launches (limit 0.05; failed 1), before the upscaler 0.006 and 1.001. A departure from D119's split (within a mode on `hdr.bin`) for this check alone. | A raster image without the shadows' per-frame noise (a deterministic rotation per capture), or path tracing's mask judged at the same filter. | CS3d |
