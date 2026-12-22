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

**Renamed 2026-12-21 (AP1):** the library's MaterialX prefix `br_`/`br*` is `orgm_`/`orgm*` (`brlib` is `orgmlib`), with no read
alias. The stages and rows below keep the names they were written with.

**Renamed 2026-12-22:** the C++ namespace `slab` is `org::materials::slab`, the glTF extensions `BR_materials_glint`, `_kind` and
`_subsurface` are `ORG_materials_*`, the inputs `br.parallax_*` and `br.displacement_scale` and the program `br.proxy` are `orgm.*`, and
`BR_TEST_THREADS` is `ORGM_TEST_THREADS`. No aliases.

**Moved 2026-12-21 (AP2):** the C++ API is `org::materials` (`materials` before), `org::materials::graph` (`slab::mg` before) and
`org::materials::skyrim`, included as `<ORGMaterials/...>` (`Materials/`, `SlabCore/` and `MaterialsSkyrim/` before), with internal
headers in `detail/`; `slab` stays the closure-model language's namespace. The stages and
rows below keep the old names.

**Split 2026-12-21 (AP3):** the module is two libraries, `ORGMaterials::Core` (SlabCore, the program runtime and everything else
without OpenRenderGraph) and `ORGMaterials::Org` (the module object, the passes, the surface contract, closure lighting, contributor
programs); the targets `SlabCore` and `ORGMaterials::Materials` are gone. Kinds register under their module's name, against the id table
`slab::kKindIdReservations`; `slab::ParallelFor` takes a host's executor. The root constants headers
declare `org::materials::evaluation` (D215, fixed). No generated text or serialized data changed.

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
| Inline ray alpha tests (6 consumers) | `clodHostRayMaterial.hlsli` `ClodHostRayThrough` (alpha test, and since D166/D168 the translucency of blended and transmitting rows) | `MaterialInfo` (class 1 coverage) | - |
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
| DT | Determinism | Make demo and SaveLab runs reproducible: two lighting states, launches with no instances, RVT alias placement failures, SaveLab per-pixel noise (10-15% off against off on triplanar rocks, stage 4d), HDR capture timeouts. | Off against off: demo whole-frame difference at the noise floor of one launch repeated (target under 0.1%), no launch without instances in 10, no failed graph build in 10 RVT launches, no capture timeout in 10; SaveLab off against off per-pixel noise reported with its causes and reduced where it is ours. | Done 2026-12-10 (§5), SaveLab part open. Alias placement failures fixed in ORG frame placement (0 failed builds in 60+ launches); the two lighting states and the launches with no instances were launches whose graph build had failed. Capture timeouts were a lost retry in the async state graph (0 in 64 launches, 5 of 12 before under load). `capture.hdr` `at_frame`: parallax 0.004% median, Bistro 0.30%. SaveLab not measured. |
| 5 | Proxy and coalescing | An always-compiled constant-slab proxy program replaces "old variant bin until ready". Coalescing by family (maximal program, 8,192-pixel threshold, layouts nesting). | Cold start: no frame waits on a compile; proxies visible, then replaced. Coalesced against uncoalesced images equal where neutral inputs are exact identities. Bin count before and after on SaveLab-like content. Geometry variants compiled at bind and warmed by the preprocess; the demand word and its readback removed. | Split into 5a-5d below |
| 5a | SaveLab baseline | Deploy and preprocess after DT; SARP's capture path reads an exact frame (`at_frame` or its equivalent); one combined SaveLab check: readiness, compiles, bound rows, programs on against off and off against off at an exact frame, per-pixel noise by cause, evaluation time (programs on against off). | Noise floor measured and stated for later SaveLab gates. | Done 2026-12-10 (§5). SARP `frame.capture` takes `at_frame`; readback captures now take their requests at preparation, which fixed a capture split across two frames. Exact-frame noise: base 0.007%, normal and lit at most 0.36%. Programs on against off: triplanar (hash, 4d) and two-sided back-face normals (open). Evaluation with programs on +0.10-0.18 ms. |
| 5b | Upfront compiles | Rest of the on-demand geometry variants (voxel variants at bind; remove `GeometryVariantDemand` and its readback), warming a dispatch change in one preprocess (the preprocess derives the displacement set from static content: one preprocess suffices), the runtime-compile case of 4f (driftwood programs missed by the preprocess), P3 (host kernel compile time). | Warm SaveLab launch: 0 runtime compiles of any kind, after one preprocess; P3 compile time before and after. || Done 2026-12-10 (§5). Warm SaveLab launches compile 0 shaders, also across a stochastic lighting toggle (a 20 ms rebuild on the build thread, 0 ms waiting for pipelines; was 11.8-13.7 s on the render thread). Variant-selecting settings rebuild the graph; the preprocess warms every switchable deferred variant from a fixed list. Two-sided foliage back-face normals fixed in the program resolve; the 5a rock tables were triplanar (a pick report misattribution). One preprocess warms everything: 37 programs, 2 Reyes and 12 voxel variants, both normal decodes. P3: program bins compile without embedded debug info, -35% DXC time. |
| 5c | Proxy program | The always-compiled constant-slab proxy replaces "old variant bin until ready". | Cold start: no frame waits on a compile; proxies visible, then replaced. | Done 2026-12-10 (§5). One built-in program, a constant OpenPBR surface from 7 instance values per material; compiled by the preprocess in its 3 variants. SaveLab: 3,815 rows on the proxy until their programs go live, 0 compiles, proxies visible then replaced. |
| 5d | Coalescing | Coalescing by family (maximal program, 8,192-pixel threshold, layouts nesting); fused triplanar branches across slots (P2). | Coalesced against uncoalesced images equal where neutral inputs are exact identities; bin count before and after on SaveLab-like content; the programs-on evaluation cost explained or removed. | Done 2026-12-10 (§5). Bistro: coalesced and uncoalesced surfaces equal within launch noise; 6 bins with pixels to 5 at a 20,000-pixel threshold, none at 8,192. SaveLab: 15 programs in 12 families, no member with pixels has a family mate, so no bin goes away. Programs-on evaluation cost: empty steps 0.05 ms, the rest is the programs' per-pixel cost (open, OP6). P2: equal branches fused, 108 to 36 branches for 7 slots. |
| 6 | Forward / AVBOIT | Blended programs' kernels in forward raster pipelines (C6), register output, lit by `FormSurface` lighting; AVBOIT transmittance from the root's U. | T3 transparent fixtures in forward against deferred of the same surface; AVBOIT scenes image check; forward pass timing. | Done 2026-12-10 (§5). Program forward against fixed forward: 0.1% mean; shade pass 0.63 ms against 0.26 ms. |
| 6b | OIT contract | The OIT fragment contract takes per-channel throughput Q and premultiplied radiance; the module derives opacity. Transmission (C, U) is first-class in the library and kept through composition. Mask surfaces that pass their test have C = 1, so alpha does not dim them. Grass passes its real alpha cutoff per instance. The preprocess compiles every reachable forward shading flag set. | Stage 6 fixtures program against fixed (both spheres, sheets); an overlaid blended surface stays transparent (GPU test); SaveLab grass against the fixed grass path; MaterialBaselines' masked card in deferred; AVBOIT pass timing. | Done 2026-12-10 (§5). Program forward against fixed forward: 0.0004% mean, sheets bit-identical; an overlaid blended surface keeps C and U; SaveLab grass within noise; shade 0.375 ms against 0.164 ms. |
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
| 14b | No content row reaches the old path | The proxy takes rows with no description, failed rows and gap rows, geometry variants not yet live, non-static voxels, pending forward buckets, RT hits not yet live, and the PT base table. Reyes displaces only through programs. Deep-visibility transparency is ported to programs through `oit.fragment.v3` (§4). Material debug views are rebuilt from the encoded surface (§4). Readiness first covers displacement height textures. Off baselines are stored, then `BR_MATERIAL_PROGRAMS=0` goes. | 14a's counters at 0 except terrain, on the demo scenes and SaveLab. | Done 2026-12-11 (§5) |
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
    stage 5.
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
  runs are reproducible and later image gates are cheap. The CLod work graph's Reyes path compile failure is fixed
  whenever it is cheapest, before stage 14.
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
  - Before the 14b gates, readiness covers displacement height textures.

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
- The on-demand build is a defect (§4 "Geometry variants compile upfront"). Stage 5 replaces it with compiles at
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
- Graph builds failing on alias placement (fixed in stage DT) hit about half the launches, sometimes
  four in a row. Retry, and check the log for "frame graph build N failed".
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
- Preprocess warming of the dispatch goes with the upfront geometry-variant compiles (stage 5).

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
`WaitUntilStable` and 120 frames, then a surface capture to check that models draw (some launches drew none).
No launch below failed a graph build.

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
| Store compiles | 1 (voxel variant, built on demand); 1 program + 1 absorbed | 0, 0 | 0 | 0 |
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
- The voxel variant compiled in the first launch after deploy and hit the store after that (the on-demand
  variant build, fixed in stage 5).
- Readiness with programs on (9.3-11.4 s) is behind off (7.7-8.0 s) at the census pose. The first launch also compiled
  the voxel variant. 4d saw 7.6-8.9 s in all seven launches, and the terrain-pose pair is even. Two launches are not
  enough to call it.

**Evaluation cost.** Evaluation costs 0.10-0.13 ms more with programs on (9-11%) at both poses. Frame time does not
move: 11.26-11.44 on against 11.15-11.34 off at the census pose, 11.09 against 11.09 at the terrain pose. Evaluation
runs on the compute queue beside graphics work, so the extra time is hidden. Explained in stage 5d.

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
| Runtime compile of content the preprocess missed | 1 program, one launch | Find why the static descriptions miss it | Stage 5 (warming, with the geometry variants) |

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
  binding's displacement bound (a program has none of its own). The program path's dicing, Reyes candidacy
  (`ClodHostHasMeaningfulDisplacement`) and Reyes fetch read only that entry; `MaterialInfo` is read for displacement only on the fixed (terrain) path.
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

**Compile upfront (geometry variants, the Reyes part).**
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
- Voxel variants at bind, and removing `GeometryVariantDemand` and its readback.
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

**Alias placement failures.** Cause: a race between a staged graph build's frame placement and the running graphs'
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

**Two lighting states.** Not a separate defect. State B launches (mean luminance about 0.502) all had "frame graph
build 2 failed" and a rollback to DLSS Ray Reconstruction with stochastic lighting off; state A (0.490) is plain DLSS.
After the alias placement fix every launch is in state A (mean 0.48995-0.49001).

**Launches with no instances.** `instances=0` appeared only in launches with a failed build (s3f d_flat, d_rvt; s4 t_on4;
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
  against 0.15%). Which path is right is not checked (open; settled in 5b below).

**Evaluation cost.** `EvaluateMaterialGroupsPass` 1.041-1.073 ms off, 1.177-1.223 ms on (three launches each):
+0.10-0.18 ms, 10-17%. The same as 4d and 4f, somewhat wider. Frame time was not measured here.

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
- Opposite back-face normals on two-sided foliage between programs and the fixed path (above).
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

**Back faces of two-sided materials.** The fixed path was right. With `VISUTIL_DOUBLE_SIDED_GBUFFER_RESOLVE` it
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

**Voxel variants at bind.** CLod reports the material rows of static meshes that have voxel pages
(`MeshManager.cpp`, `NoteVoxelMaterialRows`, called from `AddStaticMeshTemplatesBulk`): every palette row of a mesh
with root voxel pages, otherwise the rows whose portal part has voxel pages. The program table
(`NoteBrMaterialVoxelGeometryRows`) builds the voxel variant of a program when such a row binds to it, or when a noted
row is already bound. `GeometryVariantDemand`, its readback and its classification write are gone. A pixel whose
geometry variant is not built takes the material's fixed bin (`MaterialsHostProgramGeometryVariantBin`). The
preprocess compiles the voxel variant of every two-sided program, since it does not see meshes (CLod forks voxels for
double-sided parts only). In the launch, the voxel variant went live at bind, before the first frame was captured.

**A dispatch change warmed only on the second preprocess, and the missed driftwood programs: one cause.** A
description with a normal texture compiles to two programs, depending on the decode. A two-channel texture (BC5,
R8G8) gives reconstructed Z; a DXT5 source keeps RGB (`Material.cpp`). Which one a launch sees depends on which
texture it has loaded first. The preprocess saw the reconstructed one and added only that twin. The driftwood program
of 4f (`p_89634e76126d2733` against the preprocess's `p_57d15186fd52eadc`) and the second displacing program of 5a
(`p_764979d77ef5ed73` against `p_05f33a04e379982b`) differ only by that. Now the preprocess tries both decodes for
every description with a normal (`ShaderArtifactCompilation.cpp`). The displacement set then holds both displacing programs, so one preprocess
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

### Stage 5d: coalescing; fused branches; evaluation cost (done 2026-12-10)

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

**Programs-on evaluation cost explained.** Statistical profiler, census pose, `EvaluateMaterialGroupsPass`, one launch each:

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
The pixel watch (`BR_RT_PIXEL_WATCH*`) also changes the main library's defines. It is a debug tool and is not warmed:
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
stage 9 ctest. No TDR in the event log. Fixed after stage 6c.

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
header and its smoke unit are not yet tracked; it passes once they are committed. `SlabComposeGpuTests` passed.

**Notes.**
- The first preprocess after the build failed with "mesh preprocessing artifact failed: bad function call" (a producer
  read from a freed producer table, fixed 2026-12-17). The rerun passed.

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

Fixes audit findings 1, 2, 3 and 9 and the Mask defect (masked surfaces dimmed by their alpha).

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
`MaterialsComposeOverlay` keeps C and U by slabCompose's rules, so an overlaid blended surface stays transparent.
Closure weights carry C only in Blend.

**Mask.** A masked surface keeps its coverage as its own output, which the alpha test reads. The surface itself has C = 1,
so a pixel that passed the test is not dimmed by alpha. `kOpenPBRSurfaceVersion` 6, so every content program has a new key.

**Grass.** The library takes the alpha cutoff from an input (`alphaCutoffInput`). Grass names
`instance.sarp_grass_alpha_cutoff`, and its host returns the material's cutoff for that per-instance slot.
`RegisterContributorProgram` now reports the program's per-instance slots (`instanceSlots`). The 1/1024 coverage floor is
gone; the roles return raw alpha.

**Preprocess.** `BrSwitchableHostPipelineFlagSets` lists the 8 IBL, clustered and SSR combinations. The preprocess compiles
the switchable deferred variants and the forward shading pipelines from it. Each forward bucket requests all 8 at its first
commit, so a host flag change no longer compiles a pipeline at first use.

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
- The masked card's texture alpha is 0 or 1, so the Mask change does not show on it. Grass has partial alpha. On the program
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

**Preprocess.** Two SaveLab preprocesses after the change exited 0.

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
flaky one. `SlabComposeGpuTests` fails with device removed (0x887a0005), also with this stage's changes stashed
(fixed after stage 6c).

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
  ineligible rows take it with programs on (a coverage-only kernel came in OP6.3d).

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
  on a tiger covering about 123,000 pixels. The interpolant path skinned once per vertex. A coverage-only kernel (OP6.3d)
  would remove most of the occupancy and capture cost; the shade cost is noted in §7 A4.

### Stage 14a: isolated deletions, counters, displacement pop (done 2026-12-11)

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

**Displacement pop fixed.** A displaced surface diced from its height's bootstrap mip for about 0.6 s after its program
went live. When a displacing row binds and when it goes live, the table asks for its displacement slice's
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

### Stage 14b, part 1: path tracer hit groups at load, deep visibility on programs, deep visibility rebuilds (2026-12-11)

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

**Deep visibility rebuilds fixed.** Every frame graph rebuild in deep visibility had failed.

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

**Displaced panel.** With program displacement live, the panel showed long rods (3.4% mean against off).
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
In stochastic it loses its transparent panels: a graph ordering defect not from this stage (fixed after 14f).
Displaced panel (`objectReyesDisplacementScale` 1): displaced, no rods, 1 row live. The demo still compiles its own
programs on first use (2-4 per scene, 26 for the panel's Reyes set): the preprocess warms SARP's set, not the demo's (as in 14e).

**Terrain and T4 (SaveLab census pose, radius 20, after the preprocess).**
- Stochastic with RT reflections. Ready 2.1 s after the pipe opened. 0 compiled (218 store hits). 14 programs, 3,817 rows,
  1 gap (terrain). Old-path content counters 0, with no first-work warning. Terrain bin pixels 602,579 per frame, and
  reflection terrain hits about 1.19 million per 8 frames.
- Path traced. Ready 6.1 s after the pipe opened. 0 compiled. General hits 0; terrain hits about 2.77 million per 8 frames.
- Timings (statistical profiler). `EvaluateMaterialGroupsPass` 1.064 ms [1.053, 1.074], against 1.004 to 1.22 ms over
  stages 4d to 5d. `PathTracePass` 9.25 ms [9.19, 9.31].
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

Rows leave this table once fixed or closed (CS5 removed every fixed and closed row); an ID is never reused. **Next free numbers: D219 and W308.**

| # | Defect | Stage | Notes |
|---|---|---|---|
| P2 | The triplanar graph generates about 600 lines per texture (4,693 lines for 7 slots). | Fixed in stage 5d (§5), one codegen gap left | Stage 4f: the density was a parameter per call, which kept the slots' coordinates apart. Shared now: the SaveLab triplanar program went from 1,408 to 955 lines, cellnoise calls 36 to 18; weights, tap coordinates and hashes are computed once for all slots. Left: each file keeps its own plane and tap branches with equal conditions; fusing them is a generic codegen change for stage 5's maximal programs. Stage 5d fused them (generator 10): 7 slots 108 to 36 branches, 2,806 to 2,374 lines; the SaveLab program 883 lines. Left: a lazy side that reaches another lazy conditional emits its nodes before the outer branch. Compile time is the host kernel's, not the program's: a lone program compile took 6.3 s at runtime; demo and preprocess compiles 7.7-14.2 s wall in parallel. Other programs are 165-331 lines. |
| P3 | A lone program compile takes about 6.3 s at runtime (stage 4f), and the host kernel dominates it, not the program (programs are 165-955 lines). It bounds cold binds and preprocess time. | Partly done in stage 5b (§5) | Embedded debug info was a third of each host kernel compile (DXC alone: 3.57-3.73 s with it, 2.37-2.40 s without). Program bins now compile without it (`BR_SHADER_OMIT_DEBUG_INFO`; `BR_PROGRAM_SHADER_DEBUG_INFO=1` keeps it). Validation costs nothing measurable. Not done: shared precompiled host parts (needs DXIL libraries and linking). OP5c.4 (Materials_Overhaul_Plan.md §17): a lone program bin compiles in 2.8 s without debug info, and DXC's own profile puts 2.5% of it in the frontend, so a smaller include set is not worth doing; the rest is the always-inline inliner (1.6 s, mostly the fitted kernel) and loop unrolling (0.55 s). |
| A1 | General asynchronous pipeline replacement. Today a variant switch either rebuilds the graph (settings, stage 5b) or has its own code. | Future, not scheduled | One mechanism: a variant key per consumer, the old pipeline serves while the new one builds, switching grouped so one frame never mixes old and new. First users: 4c2's `CLodDisplacementVariants` switching, ray-tracing state objects (`MakeRayTracingPipeline`, synchronous), work graphs, and `PipelineState::Bound()` waits for undeclared pipelines. |
| A2 | A forward bucket service separate from the program table. Today the program table acquires, publishes and retires forward buckets. | Future, not scheduled | Noted in stage 6b. |
| A4 | Profile the program shade pass: it costs about 2.4 times the fixed path (stage 6). | Future, not scheduled | Noted in stage 6b. Stage 6 put the cost in the fetch and kernel, not the lighting. Stage 6c follow-up: a skinned fetch costs +0.21 ms on the tiger, since it skins three vertices per pixel. |
| A5 | Bucket forward programs by program shape, so programs of one shape share a pipeline. | Future, not scheduled | Noted in stage 6b. |
| A6 | AVBOIT draws no Reyes patches and no voxels. Blended Reyes patches leave bucket compaction, and the voxel branch is global, so neither reaches the AVBOIT passes. Displaced blended programs are not forward-eligible. | Future, not scheduled | Found in stage 6c. Not a regression: AVBOIT never drew them, before or after 6c. Needs hardware raster paths for both in `CLodAlphaVariant`; the Reyes raster shaders are all compute. Reyes raster work already carries its bucket index. |
| C1 | A normal run logs thousands of "DXN GetCompletedValue called with a stale timeline handle" errors (seen in stage DT). Not chased. | Later cleanup | The flood hides real errors in the log. Find the caller that keeps a retired timeline handle. |
| C6 | `BasicTelemetryTests` crashes with 0xc0000409 (fail-fast, for example an invalid parameter or a stack buffer check) under `ctest -j16`: twice in a row (stage 6b and its follow-up). It passed alone. | Open, not investigated | Repeatable under load. First seen in stage 6b; stage 12 ran ctest at -j8 without it. Not touched by the materials stages. |
| C8 | `OpenRenderGraphCopyQueueUploadTests` fails intermittently: `WaitTicket(ticket, Submitted)` (`CopyQueueUploadServiceTests.cpp`:119). | Open, not investigated | Seen 2026-12-11: once in a full ctest at -j8 and once in 4 runs alone. It passed in the earlier suites that day. Not touched by the materials stages. |
| C9 | An after-graph readback capture (`ReadbackCaptureService::RequestReadbackCaptureAfterGraph`) asked for just before a graph rebuild can wait seconds for its answer, and then answers with old contents. | Open, not investigated | Seen once in four launches of the displaced panel: the program table's three requests made at model-ready were answered together 4.5 s later, when the next request was. The likely cause is a submission on the client of a graph that the rebuild replaced. Callers that need prompt answers retry; the program table does after 16 commits. CS4: a warning now names every answer slower than 500 ms (W10); in a full default demo set all of them were behind a capture's file writes (a `capture.hdr` without `average` copied and wrote its planes on the render thread, which delivers readbacks), none at a rebuild. CS5 moved that work off the render thread; its full default set had one launch with slow answers (519 ms, behind a 443 ms submission; W10). |
| D17 | Demo frames stopped completing after a graph rebuild: once in the OP6b.1 gate (2026-12-11), the first launch after a build, `MaterialBaselines.cs` sheets/furnace/EXACT. Build 1 had waited 12.8 s for 245 pipelines; build 2 (the scene's) attached and the next frame never completed: graphics queue (slot 0) submitted 702, completed 647; compute (slot 1) submitted 740, completed 682; no device removal. The log had no per-queue wait detail, and the process was stopped. | Open, not reproduced | OP6b.1 changed exactly this point, so it was chased: 8 more launches of the post-stage exe (one cold, with the same 12.9 s pipeline wait; each with 6 graph builds) did not hang, and neither did 2 pre-stage launches. A per-build log showed the AVBOIT kept state is one object for the whole launch: the fit state and depth bounds keep the same resources (ids 471, 472) in every build after the first, so nothing is freed or replaced at a rebuild; the pre-stage code also shared them across rebuilds. An earlier demo stall with the same symptom (`WaitForFrame` timing out, frame target 1014, completed 1013) was seen on 2026-12-05 in a ray-traced capture, before OP6b, cause not found. Since this record, `Renderer::WaitForFrame` calls `rhi::dx12::DumpTimelineHistories` on its fifth timeout: every timeline's recent signals and waits, and, with `BASICRHI_DX12_SUBMIT_LOG=1`, each queue's last 64 submissions with the waits not reached marked. Run demo gates with that variable set, so the next stall shows what each queue waits on. |
| D20 | Intermittent graph errors in the demo's Hair passes, not from materials. (a) `ResizeSurface.cs`, OP6b.5 gate, 1 of 2 post launches (0 of 1 pre): "GraphHost: epoch 1's graph failed to place its transients at its attach (build 2); it runs nothing until it is built again: Alias placement has overlapping unordered lifetimes: offset 136314880 size 17039360 (pass slots 1 ClearVisibilityBufferPass, 93 EvaluateMaterialGroupsPass, 94 Hair::Resolve, 95 Hair::Probe) and offset 136314880 size 17039360 (pass slots 53 CLodOpaque::LinearDepthCopyPass2, 94 Hair::Resolve, 95 Hair::Probe)"; the scenario gets no result. (b) `ProgramDynamic.cs`, OP6b.5 reference run at the OP6b.4 commit, once: "Replacement lost a required descriptor snapshot: slot 3 read by pass 'Hair::Select' (no views); why it was built: pipeline recipe replaced, resolution: setting upscalingMode"; the replacement fails and the old graph renders on, so that launch's captures differ from a clean launch by about 12% mean (the dynamic reference was retaken from a clean launch). | Open: the hair session's or ORG's | Both name Hair passes in a graph the demo builds at start or on a resize; OP6b.5 changes no transient and no Hair pass. Two transients with overlapping lifetimes at one offset is an aliasing placement fault (ORG). The gate harness fails the scenario when either appears, as a new error. |
| D21 | Opacity micromaps are missing for meshes whose runtime material's coverage is not the one the preprocessor bakes for the model: SaveLab r20 path traced, 10 non-merged containers (snow pine logs and stumps, `reachtree02`, two stable wall parts) ask for an identity the bake never wrote (for example `treepineforestlog02snow`'s container: baked `27e79ca2`, asked `0e4dc6a5`). They were not asked for before OP6.2: their coverage has a UV transform, and a transformed coverage had no micromaps at all. Merged containers (`sarp-merged`, 673 of the 683 misses) are the older open item of SARP's docs/path_tracing.md. | Open, found in OP6.2 | Not a wrong answer: a missing file leaves the alpha test to any-hit, as before. Likely the placement's material (a texture set swap or snow variant applied at runtime) is not the model's own material the bake loads. Find what differs (trace one container's material in both) and bake the runtime's material too. |
| D22 | A SaveLab launch whose CLod raster pixel shaders fail to compile never finishes loading, and nothing says so: OP6.3a gate (2026-12-12), pre launch 1. Two pipelines failed at 4 s (`visibilityOutput.hlsl` and `VirtualShadowOutput.hlsl`, "use of undeclared identifier 'ClodHostRasterCoverage'"); static import then stopped at 647 of 44934 placements (import queue 16231, `wait_shader=430`) for 2 h 49 min while frames kept completing (so not D17); readiness stayed false and the harness waited on `profile.run`, which had no timeout. | Cause found (harness); the no-escalation part open | The pre side mixed trees: `materials_gate.py` swapped only `shaders` and `MaterialsShaders` for the pre bundle, so the pre host compiled the stage's new CLod shaders (`CLodShaders`, staged by the build) against HEAD's host headers. The harness now swaps every staged module shader tree (`MODULE_TREES`; `pre-snapshot --git-head` takes each from its own repository's HEAD), bounds every launch to 90 s of wall time (`LAUNCH_TIMEOUT`), stops the launch's processes by pid (exe, and anything whose command line names its pipe, config or script) and fails it with its last log lines. Open: groups waiting on a pipeline that failed to compile wait forever; a failed raster pipeline should fail its groups (or readiness) loudly. Same field as the open radius-20 stall signature (`wait_shader=1`, load-stall notes of 2026-11-03), which may be the same mechanism. |
| D23 | The SARP host crashed (0xC0000005) when asked to shut down during load: OP6.3a harness check (2026-12-12), the pre bundle's host (the OP6.2b commit), a `shutdown` sent over the control pipe 10 s after launch while pipeline builds were in flight (`BR.Pipeline.Build`, `EvaluateMaterialGroupCS` variants). The crash report's stack is unsymbolized (`SARPRendererHost_gatepre` offsets from `sarp_register_render_contributor`; the in-process dumps were 0 bytes). | Open, seen once | Not chased (the gate no longer shuts a launch down before it is ready unless it timed out). A normal SaveLab launch shuts down after its profile; this needs a shutdown before readiness. |
| D24 | The demo with `SARP_RT_PRIMARY=1` (ray traced primary visibility) in `MaterialBaselines.cs`' coverage scene fails its graph builds after the scenario's first setting change: "No resource provider registered for key: Builtin::RayTracing::Tlas" (epoch 1, "pipeline recipe replaced"), and the scenario stops at its mode check. The same with the pre bundle (the OP6.3b commit), so not from OP6.3c. | Open, found 2026-12-12 (OP6.3c1) | Not chased. The gate's `coverage-program-rays` scenario leaves ray traced primary visibility out; CLod's `rayTracedVisibility.hlsl` with the coverage dispatch is checked by an offline compile only. |
| D25 | One demo launch of `coverage-program` (OP6.3c2's build) failed the graph build the coverage dispatch asked for: "host epoch 1's graph: Buffer resource 'Builtin::Material::TextureStreamingFeedbackBuffer' is not materialized". The attached graphs kept rendering without the dispatch, and the scenario ran to the launch's time limit. The harness's retry and the next launch were clean, and the same rebuild ran clean in every OP6.3c1 launch. | Open, seen once (2026-12-12) | Not chased. A rebuild during the scenario's first frames (the program binds) is the trigger. If it recurs, check which pass's graph declares the feedback buffer without its producer in that build. |
| D26 | `material.program` binding a program whose alpha mode differs from the material's keeps the material's raster path and coverage: `programmable_blend.mtlx` (blend) bound to `masked_card.glb` (glTF MASK) drew opaque in the deferred passes, its weight-0 region black, and the path tracer still tested the glTF's checker mask (OP6.3d, 2026-12-12). Bound to the BLEND sheet `glass_red.glb` it draws in AVBOIT as it should. | Open | The alpha mode picks the raster bucket and the coverage row when the material is described; a program bind that changes it should re-describe the row. Only the demo's rebind command reaches this today: content programs keep their material's alpha mode. The gate's `coverage-program-avboit` scenario binds to the BLEND sheet. |
| D29 | The Reyes visibility buffer is not deterministic between launches of one exe at depth ties: in the `displacement` scenario one pixel per capture keeps a neighbouring micro-triangle's normal (normal-roughness differs at that pixel, depth byte-identical), at a pixel that varies between launches (two post launches of OP6.4's build differed at (1373, 648); against the pre reference at (1374, 496)). | Open, found 2026-12-12 (OP6.4) | Not chased. Likely the dicing order (atomic patch and micro-triangle allocation) feeding the visibility payload's tie-break. The gate tolerates it (W20). |
| D30 | A runtime dispatch change still compiles on demand: a displacing or class 3 program the preprocess did not see (content outside the static scene the preprocess walks, a scripted bind) grows the displacement or coverage dispatch at runtime, and every displacing pass's or ray pass's pipeline compiles with the new dispatch in the background while the old one serves (the rows wait). For SaveLab's content OP6.4 removes it: its two displacing programs have equal slices, so the preprocess's set has one case and the runtime never grows it (post launches: dispatch over 1 program, 0 compiles). The OP6.4 gate's pre launch that compiled `ReyesPatchRasterCS` was the harness's (W12), not this. | Open (2026-12-12, OP6.5) | The dispatch is a switch over the set, so any new case needs new pipelines. A dispatch over every case content can make cannot be enumerated; the way out is a dispatch that does not change with the set (a callable or a work graph node per case, or a fixed table of slots the passes index), or a preprocess that walks every content source the runtime binds. CS3d: after a change to the materials shaders and a demo preprocess (0 gaps), the first `displacement` and `displacement-rays` launches compiled `ReyesPatchRasterCS` and `ReyesPatchVirtualShadowRasterCS` on demand (`no_record`, twice each, about 10 s; run 20261217_084725), and the next launches compiled nothing (run 20261217_091515): the variant is apparently missing from the demo preprocess's known usage, and stays hidden while the shaders do not change (not investigated). |
| D31 | Once in the OP6.5 gate (`displacement-rays`, post) the demo's shutdown logged `DeviceManager Cleanup: 7 live buffers were not destroyed before allocator cleanup`: the CLod page pool's page table and six streaming and pinned slabs were still tracked after the ORG retirement drain. The rerun was clean, and no other launch in OP6 logged it. | Open (2026-12-12, OP6.5) | Shutdown only; the frames rendered and the captures matched. Probably an ordering race between the page pool's release and the device manager's cleanup; nothing in OP6.5 touches the page pool. |
| D33 | The demo's path traced terrain scenario (`terrain-pt`) died in frame 1 of one launch: `GraphHost: epoch 1's graph failed to place its transients ... Alias placement has overlapping unordered lifetimes ... ClearVisibilityBufferPass`. The signature of the alias placement failures fixed in stage DT, on OP7.2's code (the launch that took the stage's reference); the retry ran. | Open (OP7.3) | Seen once in about twenty launches of the scenario. Not the terrain's: the pass is the visibility clear. Treat as a gate flake (one retry) until it has a repro. |
| D42 | SaveLab `terrain-pt` judged a post launch's `record-offset` plane beyond the capture rule (76% of pixels differ, reference noise 17%) while its records matched: the plane holds allocation offsets, whose order varies with the record pool's atomics. Seen once in two post launches of OP7.4's gate. | Open (found 2026-12-14, OP7.4) | Judge `record-offset` by the records it points to (the harness already reports "records match"), not by the offsets' share. |
| D43 | `PathTrace` in the demo's `blend` cost case costs 8.46 ms with the terrain source registered against 8.13 ms without it (`blend-noterrain`), though compose variants are keyed by the sources their rows opt into, so the card's compose variant holds `demo.ground` only and the terrain source is in no dispatch the path tracer runs. Not explained: the path tracer library and its hit groups were not compared between the two launches. | Open (found 2026-12-14, OP7.5) | Compare the path tracer's library (hit groups, their defines and register counts) between `blend` and `blend-noterrain`; OP7.6's R3 deletes the compose variants and with them most of the candidates. |
| D48 | SaveLab's `upscaled-hdr` capture differs between launches of one build at the same frame far beyond its lit image (terrain 5.7%, terrain-pt 15.1%, terrain-rays 18.6% RGB mean difference between the two reference launches): the upscaler's output looks frozen at a per-launch state. | Open (found 2026-12-14, OP7.6b) | Reported, not judged, by the gate (`CAPTURE_REPORTED`). Not investigated (DLSS state is not cheap to read): look at the upscaler's history reset and its jitter phase at the capture frame. |
| D49 | The stochastic denoiser's first frame after a history restart is about 6% dark (lit HDR mean 0.1041 against 0.1109 settled, SaveLab terrain). | Open (found 2026-12-14, OP7.6b) | Not diagnosed (`Plugins/StochasticLighting`, the denoise pass's history weight on a restart). The gate avoids it by capturing late. |
| D50 | SaveLab `terrain-rays` stays bimodal between launches at a fixed frame: lit-hdr RGB 20.1% and normal-roughness 42.9% between the two reference launches, the reflection hit count about 2x apart (939017 against 478515), the visibility target different too. | Open (found 2026-12-14, OP7.6b; what remains of OP7.5's bimodal `terrain-rays` launches) | The RVT's residency (and the terrain's normals and the rays' hits with it) differs per launch. Judge the pose by timing per Mhit and surface planes until the RVT state at capture is pinned (a residency wait before the capture). Late in OP7.6b's session the `terrain` pose showed it too: 2 of 9 post launches (consecutive) had the whole terrain's normal-roughness different (658k pixels above 0.05 against the reference pair's 131k; lit HDR mean 12.6-19.9%), base colour and every object identical, the second of them the first's retry; the next launch was good. Likely terrain texture or RVT normal residency under the session's VRAM pressure (memory: some sessions run slower); not reproduced on demand. |
| D51 | OP7.5's gate recorded `MaterialsSurfaceGpuTests` 176/176, though its build of `.compose` fails D46's bound with unchanged inputs. | Open (found 2026-12-14, OP7.6b) | Unexplained; possibly the run filtered or retried the test. Check the OP7.5 gate's ctest log if kept. |
| D53 | `OpenRenderGraphExternalResourceTests` failed once in the stage gate's ctest under -j16 (8.65 s), and passed alone (0.69 s). | Open (found 2026-12-14, OP7.6b) | A flake under load, like `BasicTelemetryTests`; untouched by the stage. Its output was not kept (ctest's LastTest.log was overwritten). |
| D54 | Demo `displacement`'s deferred_vsm captures differed from the reference (HDR mean 1.96%, base colour differs) in the stage gate's launch, the first after the preprocess (31 compiles); the retry passed (4 compiles, surfaces identical except Reyes ties). | Open (found 2026-12-14, OP7.6b) | Likely terrain RVT or Reyes state captured while pipelines were still compiling. Known flake: one retry. CS1b found the likely cause: `displacement`'s USD panels built a different program on a fresh import than from the cached assembly (fixed). |
| D60 | SaveLab logs "Static scene cut has owned groups but no selectable pages" in some launches of either side (run 20261215_030948: census pre2, terrain-rays pre2, terrain post2), and the harness fails a post launch when no pre launch of the same pose logged it. A first-run terrain post launch also captured 55% of base colour off the reference with "Static scene publication remains in flight" logged (run 20261215_021736), and matched on every other launch. Static streaming state, not materials. OP8.2's gate (run 20261215_043104): the cut message in terrain-rays pre1 (judged run-wide, W87), and "Static scene publication remains in flight" in one terrain-rays post launch and no pre launch, which the strict rule (only the cut message is known) fails. | Open (found 2026-12-15, OP8.1 gate) | Not judged as OP8.1's. Since OP8.2 the harness judges it run-wide (W87). |
| D62 | Two demo launches of OP8.3's full smoke (run 20261215_060655) failed at frame 2, right after the first graph attach, in scenarios that do not load the example module: `instance-pt` ("UpscalingPass failed to record: PixelBuffer 'Primary Camera HDR Color Target' is unmaterialized", then a failed prepared submission, a timeline monotonicity violation and a fatal exception) and `terrain-blend-cs` (13708 "DX12 GetCompletedValue called with a stale timeline handle (index=42, gen=1)"). Both passed when run again (run 20261215_062746). Graph host and submission state at startup, not materials. | Open (found 2026-12-15, OP8.3 gate) | Not judged as OP8.3's: intermittent, in launches whose code OP8.3 does not change. Catch it with a repeat loop of `instance-pt` and a DRED capture. |
| D65 | Demo `program-kinds`' A/A pair (steps 0 and 1: the same content programs captured twice in one launch) differed by more than the 1% HDR rule in two gate launches of OP8.5 (run 20261215_081129: 1.12%; run 20261215_082550: 1.46%, that launch also carrying 3100 C1 "stale timeline handle" errors), with every surface plane identical. A clean launch of the same post exe outside the harness gave 0.53% (step 2, the bound twins, 0.57%), and one of the pre exe 0.56%. `dynamic` was at 1.009% once in the same run (identical surfaces) and 0.2% on rerun. | Open (found 2026-12-15, OP8.5) | Not OP8.5's: steps 0 and 1 run no scripted bind, so OP8.5's scripted-bind change cannot reach them. Looks like lit-image launch state at a deterministic frame (shadow or history settling) near the rule's 1% edge. If it recurs, capture the A/A pair's per-tile difference map to see where it sits, and compare with D48/D49's launch noise. |
| D69 | `br::textures::LoadTexture`'s ready callback never fires for a pipeline texture that is not a material texture (streaming id 0; seen with `demo.splats`' textures, `isParticipatingMaterialTexture` false). `TextureStreamingManager::LoadPipelineTexture` files the callback under `GetStreamingTextureID()` (0), and `TrackTexture` skips id 0. The likely cause, not confirmed: the residency path that would call `FinishPipelineLoad` works from tracked textures, so nothing finishes id 0. The texture itself loads and publishes its image. | Open (found 2026-12-15, OP9.2) | Not OP9.2's: texture streaming. The demo reads readiness from the texture instead (W107). Fix: key the pending callbacks by the texture (or call back at once for a texture with no streaming id once its image is published), and check whether any caller of `LoadTexture` with a non-material texture waits on the callback. |
| D71 | `ModulePublicationTests` (headless state graph and publisher, a worker posting while the main thread commits) failed once in OP9.3's gate ctest under -j16 (run 20261215_142132, 4.7 s, no output captured) and passed alone at once. OP9.3 touches nothing it runs. | Open (found 2026-12-15, OP9.3) | A timing-dependent flake like `BasicTelemetryTests` under -j16. Next time it fails, keep its output (`--output-on-failure`) to see which posting rule broke. Failed again in OP9.5d's gate ctest under -j16 (run 20261216_020700, 2.4 s, no output kept) and passed alone. |
| D75 | In the land form, the RVT bake marks more pages as generated short of a source texture and re-renders more of them: at SaveLab's terrain pose, since startup, 1734 short and 1647 refreshed pages against the custom form's 1267 and 1170 (runs 20261215_201432 and 20261215_201507, `SARP_FRAME_CAPTURE_RVT`). Allocated pages 1277 against 1267, page keys identical, 0 pages waiting at the capture in both: the final state converges. | Open (OP9.4, land form only) | Likely the host bake's texture feedback (`g_brTerrainBakeFeedback`, shared by every layer node of the texel) noting textures the custom bake's blend does not reach; not investigated. The custom form's bake is the module's own and unchanged. |
| D76 | OP9.3b's reciprocal compensation costs the `stress` case +4.4% deferred and +3.5% stochastic in `EvaluateMaterialGroups` (§17 OP9.3b; SaveLab flat). | Accepted 2026-12-15 (OP9.3c) | OP9.3c stored the average table in the GGX texels' zw (bit-identical, no separate fetch): -0.2% deferred, -0.8% stochastic over two warm interleaved pairs, inside the launch spread, so reverted (§17 OP9.3c). The cost is the lobe's arithmetic (`SlabMultipleScatteringFresnel`, the shape term, the compensated albedo in the albedo, cover, composer and fit), not the table read. A later pass would start from the kernel's registers and ALU (pass optimization workflow), not the tables. |
| D83 | Direct light alone (`GLTF_EXTENSIONS_LIGHTING=sun_only`), the `clearcoat` row (roughness 0.1) differs raster against path traced (error 0.42-0.45: -0.76/-1.00/-0.55 against -0.51/-0.86/-1.00), before and after OP9.5d. Under the gate's sky and sun it is inside the bound (0.009-0.018). | Open (OP9.5d); cause found (OP9.6a) | **Cause (OP9.6a, run 20261216_032312, sun only, captures kept):** raster's direct specular lights with the sun as a delta direction, the path tracer with the sun's disc (`pathTracingLights.hlsli`: the directional light's radiance spread over its cone, `lightModel.hlsli`'s default half angle). On a roughness 0.1 coat (alpha 0.01) raster's highlight peaks at 45-185 per pixel against path tracing's 5-12 over a wider spot. Per sphere the energy agrees: the coat's net change over the base is -13.7% raster and -14.0% path traced at weight 1 (highlight +24%/+17%, darkening -38%/-32% of the base); the sweep's tile measure follows the peak, which lands in one or two tiles. Not the coat's response. The fix is a disc-aware specular for directional lights in every raster lighting path (a roughness widening by the sun's solid angle, or a representative point), which changes every sun-lit raster image and the references: a lighting stage, not a materials one. Until then the gate judges this row under `sky_sun` only. |
| D85 | In OP9.5d's full demo retake (run 20261216_023110) the raster `gltf-extensions` `sheen` sweep's second step measured 0.12 of its change against path tracing's 0.41 (err 0.295, bound 0.170), where four other launches of the same code, alone or with the scoped set, measured 0.28-0.29 (err 0.123-0.128). The sweep's whole change is +0.044 under `sky_sun`, so 0.17 of it is 0.007 of the tile measure; the other rows of that launch were in bound. | Open (found 2026-12-16, OP9.5d) | If it repeats, keep the launch's captures (`--keep-captures`) and compare the sheen step 2 spheres with a good launch (history or a late-streaming texture in a long full-set run are the guesses). |
| D86 | `record-list` failed once in OP9.5d's full demo retake (run 20261216_023110): `demo.splats: the extensions are not live (BR_DEMO_SPLATS=1)` after 1 frame; it passed at once alone (0 compiled, 13.2 s). OP9.5d touches nothing it runs. | Open (found 2026-12-16, OP9.5d) | A startup ordering flake in `BrDemoSplats` going live; next time, keep its log to see what was not yet registered. |
| D89 | Two one-off raster HDR differences with equal surfaces and 0 compiles in OP9.7's demo runs: `instance` step 0 against the reference (tile_max 0.153, mean 1.54%; run 20261216_064540; other runs 0.009-0.018), and `program-kinds` steps 1 and 2 against step 0 in one launch (tile_max 0.31, mean 1.18%; run 20261216_074342; its other runs and the rerun 0.031-0.036). Each passed on the next launch. | Open (seen once each, OP9.7) | Not reproduced; the surfaces were equal, so the difference is in lighting or timing, not the program. Watch for it in later demo runs. |
| D90 | SaveLab's census program and row counts vary between launches of one build (reference launches 15-18 programs, 3813-3815 rows; objects exact, 16873). Cause, from the per-program registration log OP9.7 added: which materials bind inside the census window. Two post launches of the same build differed by one program, `Material_63bc0ba10694` (`dirtcliffsroots01_n`), bound 2.7 s in by the second launch and not at all by the first; the other 16 programs were equal, in another registration order. It is streaming and residency timing, not the program set: both programs are in the preprocessed set (0 compiled in either launch). | Documented (OP9.7) | Counts are judged as a range (the gate's WARN); making them exact needs the census to wait for every visible material's bind, a SaveLab harness change. |
| D92 | `BasicTelemetryTests` exited 0xc0000409 once in OP9.7b's ctest (-j16, run 20261216_081956); it passed alone straight after. No materials code is in it. | Open (seen once, OP9.7b) | Not reproduced; watch later ctest runs. |
| D95 | OP9.7b's cold-against-warm cache trees (one fresh root, `SARP_CACHE_PACK_KEEP_LOOSE=1`): the warm run removed 14 `clod/merged/*.clodbin`/`.clodmeta` files the cold run wrote and added `textures/processed_header_index.bin`. No OP9.7 code writes either; the recipe packs and Object Reyes payloads that also differed are rewritten by every warm run by design. | Open (seen once, OP9.7b) | Not investigated (merge hierarchy and texture caches, outside the materials work): whether a warm run evicting merged CLod entries the cold run wrote is intended. |
| D96 | `kind-mix-pt`'s `w0 vs none` endpoint failed once on the path traced rule (accumulation tile_max 0.0102 against `pt_tile_max_max` 0.01, mean_rel 0.00000; material planes identical; w1 vs ground 0.0021) in OP9.8's kind-mix rerun (run 20261216_095633); the full gate's launch of the same build gave 0.0065. No OP9.8 change reaches the image (the archive's entry names and the gate's brush row only). | Open (seen once, OP9.8) | A path traced launch's accumulation noise at one tile, at the bound. Watch it: if it recurs, the endpoint's tile_max needs the accumulation's measured spread, not a loosened bound. 2026-12-21: `w1 vs ground` read 0.0105 in run 20261221_183343, the value of runs 20261219_004614 and 20261219_223101. |
| D99 | `kind-mix-stochastic`'s coat-mix row read w05 0.432 (expected 0.5) once, failing its stochastic steps and the stochastic-against-path-traced comparison (CS1's first demo set, run 20261216_123139); the same build's next launch read 0.495 (run 20261216_130148), and the other rows of both launches agree. | Open (seen once, CS1) | Launch state of the stochastic lighting on the coated mix, like D96 for the path tracer. The same build and shaders gave 0.495 on relaunch, so it is not a CS1 change in the material's evaluation. Watch it: if it recurs, measure the row's launch spread. |
| D101 | SaveLab `terrain-pt` post failed its capture once on `motion` (share 0.329% against noise 0.002%, mean_rel 0.618%; normal-roughness mean_rel 0.445% against 0.069%; run 20261216_141926) with 0 compiles and records matching; the same build's launches before and after (runs 20261216_141350, 20261216_142120) passed. PathTracePass in this session's post launches read 11.90, 11.85 and 10.99 ms against the stage start's 10.64/10.75 (03:09 the same day), with no CS1b change on SARP's path traced rows (its content is NIF, on the description path). | Open (the capture flake); the timing part closed (CS2 step 0) | Something in the scene moved during the capture (an actor); watch later terrain-pt captures. The path tracer's launch-to-launch spread is wider than the 3% rule; judge it with interleaved pre,post launches when a stage's caches allow them. **CS2 step 0:** an interleaved `terrain-pt` pre,post,pre,post A/A at CS1b (run 20261216_142541) read PathTracePass 11.03, 10.74 (pre) and 10.63, 10.72 ms (post), 0 compiles: the 11-12 ms was launch spread (the first launch the outlier), not a CS1b regression. |
| D109 | `ModulePublicationTests` fails at times under the gate's parallel ctest (`capacityChanges > 0`: 10 of its 62 frames had the group, no capacity change; runs 20261216_182333 and 20261216_183206) and passes alone and in the next parallel run (20261216_183356): its group posts depend on worker timing. CS2 touches nothing it reads. | Open (CS2) | Wait for the posts the check needs instead of a fixed frame count. |
| D121 | Found in CS3b: demo `instance-pt` failed once with `frame graph build 2 failed ... Replacement lost a required descriptor snapshot: slot 14 read by pass 'LensFlareSourcesPass' (no views)`, rebuilt for `setting upscalingMode, setting pathTracingAccumulate` (run 20261217_024433, the first launch after CS3b's build). 1 of 8 post launches with CS3b's upscaling change, 0 of 4 launches of the pre bundle; not placed. CS3b changed how the upscaling pass declares its legacy interop textures (`LegacyInteropUse`, a use with a token, where `LegacyInterop` declared none), the first user of that builder call, so it was a suspect. Cleared by reading, not by a pre reproduction: the failing graph is the path traced one (CLodRayTracing batches in the log), and there `LensFlareSourcesPass` reads only buffers and ray tracing resources (`LensFlarePasses.h`; the depth texture only in raster), none of which the upscaling pass declares; both builder calls also end in the same `addLegacyInterop`. It failed in the second frame after the attach, beside the staged placement replacements (the area of the base fix's CLod RT scratch and moved-caster shadow fixes). In the kept runs: 1 of 39 post launches and 0 of 4 pre launches that rebuilt for those settings. | Open (base; diagnostics added in base fix 2) | Base fix 2, not placed. Ruled out by reading: the slot is almost certainly the sources buffer, `LensFlareSourcesPass`'s only declared view on the path traced graph (`bindings.sources`, 'Lens flare sources', a persistent indexed UAV buffer of GhostFlareManager, not a transient). A recording with no views needs a capture whose `CaptureBindlessViews` found no descriptor slot: rotation, relocation and materialisation all change slots under the backing lock that `Capture` holds, and the setters invalidate the views cache. The other way is a binding made elsewhere (the binding-log replay, deferred sharing, `ClearPassBindings`). The persistent path never fills `diagnosticResourceNames`, so the error named no resource. It now gives the resource id, its backing generation and whether the replaced binding had views (PersistentGraph.cpp), and the direct bind path appends the resource's name (RenderGraphPersistent.cpp). Next: the next occurrence names it. |
| D128 | Found in CS4: every rebuild of the frame graph epoch that holds the virtual shadow maps resets them. The setup pass keeps the previous clipmaps in its instance (`VirtualShadowMapSetupPass::m_previousClipmapInfosValid`), and a new graph makes a new instance, so the first frame after the attach treats every clipmap as new ("no previous state") and every cached page is rendered again. A launch rebuilds that epoch 6 to 8 times (`gltf-extensions`, run 20261217_133146: a scene change, two upscaler configuration changes, a stale alias placement, two frame placements, two readback capture sites). | CS4 | Open, outside materials (VirtualShadows). A cost per rebuild (a full shadow rerender); it also hid stale pages of moved casters (fixed in CS4). **CS5 attempt, reverted:** the history (clipmaps, page offsets, light direction, resolution, layout, local faces) moved to a `vsm::SetupHistory` held by the persistent `DirectionalAtlas`, the per-build forced reset (`TakeResetRequest`) removed, and a frame that does not follow the last one set up, or a new atlas, starting over. Rebuilt graphs then continued the cache (14 continues, 4 starts in 3 launches) and every other check of the full default demo set passed, the moved-caster steps included, twice (runs 20261217_161144 and 20261217_165939, the second with the capture fixes), but `record-list-coverage` lost most of the card's sun shadow: 62 shadow tiles against 229 at HEAD, and its `-rays` twin 206 against 238, the same counts in a second launch after the capture fixes (run 20261217_165152 at HEAD: 229 and 238; the retry, run 20261217_165658: 61 and 206). Not placed. The lead: the physical pages, static physical pages and page table are unmaterialized textures the graph places (`VsmAtlas.cpp`, `CreateSharedUnmaterialized`), and the launch continues across `frame placement` rebuilds, which may give them new memory, so a continued page table would point at pages whose contents did not move; the other candidate is a coverage change of the card after the first pages, which nothing invalidates and the per-build reset used to cover. Next: compare the three resources' backing generations (`BackedResource::GetBackingGeneration`, as this graph's tokens resolve them) at each graph's first frame, keep them in the history and start over when one changed; if they are unchanged, the coverage path is the one to chase. The attempt's patch: `cs5/vsm_d128/` in the CS5 step agent's scratch folder (also described in plan §11.6 "As built, CS5"). |
| D129 | Asked in CS4: is the `frame placement 1` rebuild after a configuration change unnecessary? Not under ORG's design, but it doubles the change's rebuilds. The sequence in every launch (run 20261217_133146, `gltf-extensions`): the configuration change rebuilds epochs 1 to 4 (build 2); ORG proposes a frame placement from the built graphs' summaries (placement 1); one epoch rebuilds for stale alias placements (build 3); then the epochs the proposal changes rebuild to adopt it, all attaching in one frame (build 4, "why: frame placement 1"; `HostFramePlacement.h`: "the application builds the epochs a proposal changes for it (BuildForPlacement), stages them, and attaches them together, which adopts it"). Each rebuild costs 80 to 120 ms on the build thread and a shadow reset (D128). | CS4 | Open, outside materials (ORG). Needed while a layout can only come from built graphs: a new resource set has no places until a build has declared it. Avoidable by placing inside the build that changes the resources (propose from the staged graphs' declarations before they compile, so one build both changes and adopts), or by having the proposal keep the places of resources whose keys did not change so that only new ones wait. Not worth it while a rebuild resets the shadow maps (D128): that reset is the larger cost of each rebuild. |
| D134 | Found in OP10.3's gate: the demo `terrain` scenario's `layers` step differs from its reference (taken 2026-12-16) in `raw_sarp.surface.base-color-opacity` in deferred_vsm and stochastic, on the pre side (OP10.2's HEAD) as on the post: 26 of 36 captures identical pre, 23 post, raster tile_max 5.8-68.6 pre and 24.5-70.0 post (runs 20261218_021005, 20261218_015513). A material evaluation output, so nothing in OP10.3 or D133's lighting dispatch reaches it; the spread between launches suggests the layers' streaming or a nondeterministic step, not a code change. SaveLab's terrain pose matched. **OP10.4 (2026-12-18):** not OP10.4's. The pre bundle (OP10.3's HEAD, 6303aa32) and OP10.4's tree write byte-identical `base-color-opacity` captures on the layers step in both modes; each differs from the reference in the same 17 of 16,384,000 bytes, at most 4 levels (runs 20261218_052026 pre and 052113 post, captures kept; the gate-speed run 20261218_050213 saw the same failure on OP10.4's tree). | OP10.3 | Open. Find which commit since 2026-12-16 moved it (the pre bundle of an earlier stage), or retake the reference if the change is explained. **OP10 close-out (2026-12-19, full gate 20261219_153514, pre = HEAD da434fe):** `terrain`, `terrain-rays` and `terrain-displacement` fail the same way on HEAD (raster tile_max up to 101, layers step); captures kept in that run. Not retaken: the cause is not explained; owner decision (Handoff §6.1, class (c)). **Bisect (2026-12-20, from the record, no launch):** the range is one commit. CS4's default demo set passed 115 of 115 (run 20261217_141404) and CS5's passed every check but `record-list-coverage` (runs 20261217_161144, 165939), both including `terrain`, `terrain-rays`, `terrain-displacement`, `displacement` and `displacement-rays`, against today's references (taken 2026-12-16 02:35-02:41, never retaken) under today's rules (the surface comparison is unchanged since). OP10.2's HEAD (62bf0d3e) fails (run 20261218_021005). Between CS5 (52466f78) and 62bf0d3e the only code commit is **62bf0d3e, OP10.1-OP10.2** (the other two are docs); its submodule pointers are unchanged. The difference (run 20261219_153514 against the reference): 10 pixels in both modes, at most 4 codes, on a line (x 461-619, y 360-453), all 10 on edges of the identity target (39% of the box's pixels are), so it sits at triangle edges, where a UV and its gradients come from one triangle or its neighbour. Mechanism not found: nothing in 62bf0d3e names base colour, UVs or gradients (it adds the F82, anisotropy and thin-film evaluation, registers THIN_FILM, ANISOTROPY and F82 as built-in kinds, extends the surface-shader lowering and the slab tables), and later stages' shader edits never moved these bytes. Confirming it and bisecting inside the commit need a build of CS5's exe (waits for the owner). Shares its cause with D151. **Owner (2026-12-20): accepted as a side effect of 62bf0d3e, references retaken, mechanism left for later.** References of `terrain`, `terrain-rays`, `terrain-displacement`, `displacement` and `displacement-rays` retaken on HEAD (run 20261220_033900; the old ones in `build/materials_gate/reference_backup_d134_d151_20261220`); judged against them, all five pass (run 20261220_034145). Open only for the mechanism: which part of 62bf0d3e moves edge texels' base colour. |
| D138 | Found in the recompile-time step (2026-12-18): after D137 the demo preprocess's program phase is half of a full recompile (436 s of 813) at 3-7 compiles in flight. `PreprocessMaterialPrograms` compiled the path tracer's closest hits once per provider-resource union (four `PrecompilePathTraceProgramLibraries` calls, each a parallel loop with a barrier), and each wave ended on its slowest closest hit: 95-160 s single compiles (median 15 s), about 400 s of serial tail in all. Per compile, a closest hit is the costliest shader (4584 of 11695 compile core-seconds); DXC spends about half of a `materialEvaluate` compile in the always-inline inliner and 30% unrolling loops (`-ftime-report`, 4.4 s idle). | Narrowed (2026-12-18, option 1) | `PrecompilePathTraceProgramLibraries` takes every union (`PathTraceProgramUnion`: its programs' bin defines, proxy flags and leading defines) and compiles their closest hits in one parallel loop; the twelve main libraries (4 unions x 3 lens sets) compile in a parallel loop first, and a closest hit compiles once per distinct main slot list across unions as well as lenses. Same probe (an unused `static const` in materialClosure.hlsli): full recompile 813 s to 636 s (run 20261218_141849), program phase 436 s to 260 s at 24 in flight for its first 160 s; replay unchanged (375 s). Same 783 compiles, 0 failed, 1092 closest hits counted; warm, 2350 store requests all hits (the 173 fewer are duplicate requests across unions, which were absorbed). Recording the preprocess's compiles in the manifest so the replay overlaps them was not taken: it changes what the manifest holds (W187's pruning, the rename pass reads it) for a gain the merge mostly gets. Open: the program phase's last 100 s are 5-10 compiles of 107-195 s that drew a late start (58-139 s in); ordering the closest hits by their last compile time would bring it toward its 170-200 s floor (4077 core-seconds over 24 lanes, slowest single 195 s). Below that the count or cost has to fall: dropping embedded debug info from the non-program shaders, fewer closest-hit variants or a cheaper closest hit (owner decisions; not approved). |
| D140 | Found in OP10.5's gate (2026-12-18): with the transmission lobe compiled into the path tracer, the closest hit of glTF's unlit program (`br_gltf_unlit`: every BSDF input a literal zero, so no lobe to sample) hung the GPU on its first frame (DXGI device hung; DRED: inside PathTracePass's DispatchRays), deterministically, under sky alone, with SER reordering off; at max bounces 1 too before the first workaround. The same closure from a .mtlx document (its values constant rows, not literals) does not hang. Bisected with early returns in `PathTraceShadeForm`, at max bounces 1: it hung whenever the path that ends there (no lobe) wrote the generator's state back to the payload, whether through `PathBsdfSample`'s own first test or an explicit one, and not when it ended without the write. An exit placed there still hung at the default bounce count, where the light sample also takes `PathBsdfPdf` for its MIS weight (the gate's run 20261218_170452 hung at the unlit row); an exit before the light sample does not (all 18 rows captured). Every loop on the path is bounded in source, so the cause is codegen or undefined behaviour not found. | OP10.5 | Worked around (W197). Next: compile the unlit program's closest-hit library offline and read its DXIL for undef or out-of-range local array access around the payload write; try the 92-byte payload (throughOrigin derived in ray generation, interiorEvent packed) to rule a payload-size path in or out. |
| D145 | Found in D144's work (2026-12-18): raster's image-based diffuse light differs from path tracing's by direction. Under `sky.hdr` alone, no floor, a plain diffuse double-sided card (the `gltf-extensions` base material) seen from behind, facing -z: raster 1.302e4 against path traced 1.56e4 (16.5% low); the same card's diffuse transmission is low by the same share (t=1: 0.485 against 0.570 of the front's light), and under a uniform environment both agree exactly (1.340/1.684/2.032 against 1.342/1.685/2.031), so the lobe is right and the light it is given is not. Suspected: the order-2 spherical harmonics irradiance (`irradianceSH`) of a sky with a sharp horizon. Not judged by any check: the gate's rows are ratios to the base row, which carry the same error. | OP10.5 | Open. Next (a lighting stage): raster's irradiance against a brute-force cosine integral of the environment, per direction. |
| D148 | Found in OP10.6 (2026-12-18, run 20261218_220112): the first launch of the new `subsurface` scenario compiled `HairShaders/hairResolve.hlsl:HairResolveCS` (`no_record`), 64.8 s; every later launch compiled nothing. The demo preprocess knew no use of that variant before a launch recorded it. | OP10.6 | Open. A new scenario can still meet a first-use compile outside materials (owner: no on-demand compiles). Next: find which scene property selects the hair resolve variant and compile it from known usage. OP10.9 found the same class: after a full demo preprocess the first launch compiled `RtSubsurfaceTraceCS` (`no_record`). Cause: `PSOManager::PrecompileRecordedShaderBundlesWithAddedDefines` skipped a recorded line that already had one of the added defines, so a line recorded with an older `MATERIALS_COVERAGE_DISPATCH` was never recompiled with the current one. It now replaces those defines with the new values. The HairResolveCS case was not reproduced; kept open for it. |
| D151 | Found in OP10.6's full gate (run 20261218_223901, again in 20261218_232455): demo `displacement` and `displacement-rays` differ from their references in `raw_sarp.surface.base-color-opacity.bin` (deferred_vsm and stochastic steps 1 and 2; 398 pixels of 4.1M, up to 99 codes, all inside the displaced object's bounds). Against HEAD 06c51518's pre bundle (2026-12-19, runs 20261219_003953 post and 20261219_004110 pre): the pre and post captures are byte-identical, both 398 pixels off the reference in the same files, every run, so the difference is deterministic and not the working tree's. The references are OP9.5d's (2026-12-16); the last full gate before OP10.6 to run `displacement` passed at OP9.8 (pre HEAD 50c3fe4), so the change entered between OP9.8 and OP10.6 (CS1 to OP10.6, not bisected). The same full gates (20261218_223901 and 20261219_004614) fail `terrain` and `terrain-rays` the same way (D134). | OP10.6 | Open. **OP10 close-out (2026-12-19, full gate 20261219_153514):** unchanged on HEAD da434fe (`displacement` 17 of 36 captures identical, `displacement-rays` 9 of 18; base colour inside the displaced panels); captures kept. Not retaken: the cause is not explained; owner decision (Handoff §6.1, class (c)): bisect CS1 to OP10.6, or accept and retake. **Bisect (2026-12-20):** the same single commit as D134, OP10.1-OP10.2 (62bf0d3e): CS4 and CS5 passed `displacement` and `displacement-rays` (D134's row has the runs). Run 20261219_153514 against the reference: 398 pixels, all on the checker's edges (`coat_checker.png` on the displaced USD panels). Depth, specular-ao and emissive are byte-identical, and so is everything else in the base colour. A pixel takes either a texel or the edge's blend: the reference has 104 where the post side has 5, or 106 against 202. No side is consistently cleaner: the post value is closer to its neighbours' median at 251 pixels, the reference at 142. So some pixels' UV or texture footprint moved by a fraction of a texel. The mechanism is open, as in D134. **Owner (2026-12-20): accepted as a side effect of 62bf0d3e, references retaken, mechanism left for later.** References of `terrain`, `terrain-rays`, `terrain-displacement`, `displacement` and `displacement-rays` retaken on HEAD (run 20261220_033900; the old ones in `build/materials_gate/reference_backup_d134_d151_20261220`); judged against them, all five pass (run 20261220_034145). Open only for the mechanism: which part of 62bf0d3e moves edge texels' base colour. |
| D153 | Found in OP10.7 (2026-12-19): the path tracer's hybrid subsurface estimator is noisier per sample than the random walk it replaces: at 4 samples against 64 of the same launch, error 0.78 against the walk's 0.58 (1.34x; `check_subsurface_hybrid`, `subsurface-pt-noise`). Each path takes one branch (the profile's probe with probability P, the traced orders 0 and 1 otherwise), so each carries 1/P or 1/(1 - P) of the energy. Per sample it is far cheaper (see the plan's As built, OP10.7), so per millisecond it is ahead; per sample it is not. | OP10.7 | Open. Next: both branches per path (the probe as a second shadowed light sample at its exit, the traced branch continuing the path), or the talk's ReSTIR on the refraction direction; the noise check's bound is 1.5 until then. |
(`raw_sarp.surface.base-color-opacity.bin` of the layers step) and `terrain-displacement` on its layers HDR (tile_max 14.8-19.7): the same
cause is likely. | OP10.6 | Open, pre-existing at HEAD. Next: bisect the demo build between 50c3fe4's BasicRenderer and 06c51518 on `displacement-rays` (one launch per step); if the moved pixels are a deliberate change (the scene cache 11 re-import, a record layout), retake the two references (Q8) and close. |
| D157 | Found in OP10.7's cost step (2026-12-19): raster's ray traced subsurface pass is over owner Q5's budget (1.5 ms at 1080p, half the frame covered): on the full-screen subsurface card at the demo's 2560x1600 the trace takes 7.6-7.9 ms and the resolve 1.25-1.34 (runs 20261219_032702, 035910) (deferred and stochastic alike), at least 2.3 ms scaled to 1080p half covered if the card covered the whole frame. The trace spends per pixel an entry re-hit, two direction candidates (the fresh one and the reused one, each traced), the branch's probe or walk and one shadowed light sample, each hit's triangle fetched from CLod's pages; the resolve 25 bilateral taps and 4 history taps. | OP10.7 | Open, recorded (Q5: measure, do not block). Next: trace at half resolution with the resolve upsampling (subsurface is low frequency), reuse the visibility buffer's triangle for the entry instead of a re-hit, a separable or a-trous filter. |
| D158 | Found in OP10.7 (2026-12-19, `subsurface-motion`): a transform a scenario sets every frame reaches the rendered frame only every two to four frames (the fallback twins' consecutive captures are byte-identical in runs of two or three frames, while the script logs one new angle per frame). | OP10.7 | Open, not investigated. The motion check averages seven neighbour pairs so the cadence evens out. Next: find where `ApplyTransformsAndLights` (RendererScriptBackend.cpp) meets the renderer's transform upload. OP10.9 (after the D159 fix; the scratch run was pruned before it was kept): deferred_vsm's `motion_fallback` frames 1-4 are byte-identical, then change every frame; stochastic's change every frame. So the D159 cause (a stale resolver after a recording attaches) is a candidate for the first frames only; still open. |
| D163 | OP10.9 (2026-12-19, gate run 20261219_075137, cost case `optical-transmission`, the full-screen thin-walled card over `optical-slab`): deferred shading +3.15 ms (4.69 against 1.55), material evaluation +0.33 ms; stochastic: deferred shading +1.25 ms, evaluation +0.42, shade +0.09, trace +0.13; the path tracer +0.75 ms (+6.1%). Over owner Q5's budget, as D157 is for subsurface. | OP10.9 | Open. Measured again after D160 (2026-12-19, run 20261219_150016): unchanged, deferred shading 4.72 against 1.54 ms (+3.18), evaluation +0.34; stochastic deferred shading 1.80 against 0.55; path tracer +0.65 ms (+5.2%). The case binds `transmission.mtlx` to the masked card through `material.program`, which keeps the card's bucket, so it still measures the deferred path; glTF content with KHR_materials_transmission now draws forward. Next: a cost case on a transmitting glTF card, to measure the forward shade's refraction; the deferred lobe's cost stays for programs bound this way. **Measured at the OP10 close-out (2026-12-19, full gate 20261219_153514, two launches each):** new cost cases `optical-transmission-gltf` (`transmission/card.glb`: the `transmission` scenario's thin-walled pane material on the coverage card's 1.2 m quad, filling the view at 2560x1600; `make_fixtures.py transmission`) and `optical-transmission-gltf-opaque` (the same card without the extension). The glTF card draws forward: deferred_vsm `TransparentVBOITShade` 3.34 ms, extinction passes 0.09, the background pyramid 0.13 ms; against the opaque card, evaluation 0.40 vs 0.85 ms and deferred shading 3.05 vs 1.54 ms (the background behind the card is now shaded), so about +4.4 ms in all. Stochastic: VBOIT shade 2.60 ms, deferred shading 0.38 vs 0.55, evaluation 0.40 vs 0.86, about +2.2 ms. Path tracer 10.16-10.74 ms against 10.64-10.74 (no added cost). For scale, the `avboit` case's plain blended close-up shades in 2.35 ms, so the refraction costs about 1.0 ms of the forward shade's 3.34. Q5 names no budget for specular transmission; recorded, not blocking (Q5: measure, do not block). Open: a cheaper forward shade for transmission (one refraction tap without dispersion where the program has none). |
| D167 | OP10.9 follow-up (2026-12-19, gate run 20261219_150016 and `gltf-extensions-pt`): the path tracer renders `gltf-extensions`' transmission row darker with weight (to near black at 1) and the volume row near black, under the sky and sun, while raster now shows the floor and sky through them. Pre-existing (run 20261219_084433: the same path traced fractions -0.36 / -0.70 / -1.00); the `transmission` scenario's furnace and objects pass. Not investigated. | OP10.9 | Open. The `gltf-extensions vs gltf-extensions-pt` rows transmission and volume stay recorded (GLTF_RECORDED_ROWS). |
| D171 | OP10 close-out (2026-12-19, full gate 20261219_153514): demo `contributor-coat`'s first launch after a full demo preprocess compiled `ExampleContributorShaders/exampleContributor.hlsl:ExampleContributorCS` twice (`no_record`, 1.9 and 2.9 s); its second launch compiled nothing (run 20261219_162955). The contributor's recorded lines named generated program files of the older compiler version (D160's `kMaterialCompilerVersion` 3), which the manifest replay skips (2641 of 5991 lines skipped), and the program phase does not recompile the example contributor's bundles. | OP10.9 | Open (D148's class). Next: the program phase re-targets a contributor's recorded bundles to its programs' current files, as CS1b's usage options do for renamed programs. |
| D172 | Demo `blend`'s `w1 vs ground` step exceeds its history-noise allowance in every launch since D150's fix (W210, the form pass's groupshared): tile_max 0.0548, 0.0506, 0.0511 against 0.044-0.046 (runs 20261219_004614, 20261219_153514, 20261219_162955); surfaces identical, mean ratio 0.9996-0.9999. It passed in OP10.6's full gate (20261218_223901). `custom-surface`'s `w1 vs ground` (the same check_blend rule) failed once the same way in run 20261219_174640 (tile_mean 0.001633 against 0.001589; surfaces identical). | OP10.6 follow-up | Open. Next: compare the `w1` capture before and after W210's change (the composed pixels' form pass); if the composed lighting moved by design, re-derive the allowance. |
| D174 | Pre-OP11 (D166, 2026-12-19): demo `baselines`' path traced `sky_sun` accumulation differs between launches at the blended `sheets` beyond `pt_tile_max_max` (0.01): tile_max 0.0118-0.0347 in 5-13 of 16000 tiles, all on the sheets (runs 20261219_174640, 20261219_182051, 20261219_184238; before D166, 0.002-0.007). The sheets now pass stochastically per path (W248); a launch-to-launch variation of the path tracer (seen before as 0.002-0.007) is amplified there. The reference was retaken (20261219_174450). | Pre-OP11 | Open. Next: find the launch-to-launch source (accumulation frame count, BVH contents in the first frames), or judge `baselines` with the highlight rule (`highlight_pt_tile_share_max`) as growth-pt is. |
| D175 | Pre-OP11 fix 2 (2026-12-19): the coverage dispatch costs in proportion to its case count, in every inline ray pass, the path tracer's any-hits and its shadow query, on every alpha-tested candidate. The switch inlines each case's coverage and cutoff into ray generation's shadow loop and the any-hits. The demo's dispatch has five cases (every programmable coverage program the preprocess saw), the pre-OP10.4 baseline's one: `PathTrace` on `coverage` programmable 7.45 against 7.22 ms (+3.2%), baked +2.0%; with the card's case called alone, 7.22 (probe run 20261219_200227). Fix 4 (2026-12-20) found D178's path tracer cost on content without the thin medium was this: the demo's program-set archive with the kind registered seeds a coverage dispatch over 5 programs, the one without it over 1 (D179), and the registered cover dispatch itself costs nothing measurable (runs 20261220_025915, 20261220_030423). The owner dropped fix 4's per-pipeline gating of the kind (2026-12-20). **Measured (pre-OP11 rows (a), 2026-12-20).** The gate's `coverage-c<N>` cost cases bind N-1 extra programmable coverage programs (`SLAB_COVERAGE_EXTRA_CASES`, each the card's program with k no-op adds, so its own case) and log the dispatch's case count (W262). Case count alone, path tracer, `coverage` programmable over 1 case (6.81 ms, the mean of four launches in runs 20261220_035544, 20261220_040936 and 20261220_050007): 5 cases +0.2%, 16 +2.7%, 32 +2.7%; baked (the card's own case unused) shows no growth (7.57-7.95 ms, noise larger than any trend); stochastic's trace (0.053-0.062 ms) and shade (0.17-0.20 ms) flat. So count alone is within the 3% target to 32 cases. What costs is the cases' weight: the demo's five real programs (a record list opened through `MaterialsListOpen`, a noise3d field, differing host inputs) cost +6.1% against one case (7.12 against 6.71 ms, run 20261220_040936). A switch's cost is the heaviest case's code and live state in the ray generation's shadow loop and the any-hits, so an index or jump table would not remove it. | Pre-OP11 | Open, accepted provisionally (2026-12-20, owner away; plan §13 "D175 coverage dispatch cost"): option (c), accept. Case count alone is +2.7% at 32 cases, inside the 3% target, and OP11's statics are texture alpha tests of similar weight. Left for later: (a) per-program callable shaders for the path tracer's shadow loop (raygen may call them; any-hits and compute may not) and (b) heavy programs kept out of the ray dispatch (their candidates opaque-tested on their baked row coverage in rays). OP11.4 measures D175 at SaveLab's case count, with vertex alpha in coverage: OP11.1 found it on 81% of SaveLab's alpha-tested placements. OP11.6 takes (a) or (b) only if the 3% rule fails. OP11.4a (2026-12-20) measured it at Skyrim content: SaveLab binds 559 alpha-tested rows, all class 1, 0 programmable, pre and post, and its logs show no coverage dispatch cases (run 20261220_092750). Option (c) holds while Skyrim alpha tests stay class 1; vertex alpha in coverage (W278) would make them class 3, so measure again then. |
| D176 | Pre-OP11 fix 3 (2026-12-19): THIN_MEDIUM is expensive per pixel. The full-screen card (`optical-thin-medium`: an amber film layered over `optical-slab`'s dielectric, 2560x1600) against `optical-slab`, run 20261219_223101: deferred shading 14.4 against 1.5 ms, stochastic's deferred shading 12.5 against 0.55, material evaluation 2.3 against 0.8 (both modes), the path tracer 16.3 against 9.4. The generic layered paths evaluate the kind many times per pixel: the albedo transfer of the closure under the film (`SlabSurfaceLobeThroughput`, 9 samples for each of two lobes) calls the film cover's `Transmission` at two directions per sample, three trilinear table reads each; `Albedo` reads the 4D Fresnel moments (48 loads). W259 removed the averages' quadrature (material evaluation 5.5 to 2.3 ms, path tracer 20.6 to 16.3) but not deferred shading's cost. Content without the kind is unaffected (fix 3's cost table). Fix 4 (node-pair table: the BRDF read 16 to 8 loads, the directional 8 to 4; the cover's `MeanTransmission` hook, 96 loads to 12, W260), run 20261220_030801 (HEAD 49b7686e against fix 4, pre,post,pre,post): deferred shading 14.4 to 13.0 ms (-10%), stochastic's 12.5 to 10.7 (-15%), the path tracer 16.3 to 15.2 (-7%), material evaluation unchanged (2.3); `optical-slab` unchanged (within 0.4%). | Pre-OP11 fix 3 | Open (owner: whether it blocks OP11 content that uses the film). Still 8.5x the Slab card in deferred shading. Candidates: precompute the cover's per-channel transmission curve in `MakeCover` (the cover payload has no room for it beside the interface's terms as laid out now), a kind-level mean-throughput hook so the 9-sample transfer is skipped for this cover, or a hardware-filtered table once the path tracer's library has a free resource (W236). |
| D177 | Pre-OP11 fix 3 (2026-12-19): after a shader change, the thin-medium programs' pipelines take the driver many seconds to build. `thin-medium` with deferred and stochastic in one launch failed both gate runs: stochastic never settled in the 37 s left (run 20261219_211554), and deferred's first step still had 2 pipelines pending after 11 s (run 20261219_223101). No shader compiled (0 DXC compiles): the time is the driver's. With its cache warm and a launch per mode every step passes (run 20261219_233328). Likely code size: each table lookup's unrolled 8- or 16-tap loop per channel is inlined at every kind call site. Measured with fix 4 and on-demand compiles (0 DXC compiles in every launch, so all of it is the driver's): stochastic's thin-medium pipelines build in 12.6, 29.5 and 47.8 s cold (`BR.Pipeline.Build`, run 20261220_024837; the scenario's first capture 52 s after its programs went live) and in 0.28 s warm (run 20261220_025257: scenario 7.8 s); HEAD's (fix 3) cold, in `optical-thin-medium`'s first pre launch, up to 50.3 s (run 20261220_030801, 82 s of scenario time). Fix 4 does not shorten it: the table's node pairs cut loads, not the lookups' unrolled code. Deferred, RT and path traced launches built in at most 0.28 s (their driver cache was warm). | Pre-OP11 fix 3 | Open. Tried: `[loop]` in the lookups (run 20261219_234756): stochastic's first step still had a pipeline pending after 45 s, and the kind's own cost rose (deferred shading 18.6 against 14.4 ms, the path tracer 20.5 against 16.3); reverted. Next: have the preprocess create these pipelines (the driver caches them), or shrink the kind's code otherwise. The gate splits the modes into launches (`thin-medium`, `thin-medium-stochastic`) and the scenario waits up to 45 s for a mode's first step; a rerun passes once the driver's cache holds them. |
| D179 | Pre-OP11 fix 4 (2026-12-20): a cost A/B across a kind registration (`--pre-env BR_DEMO_THIN_MEDIUM=0`) compares different coverage dispatches. The program-set archive is keyed by the registered kinds (`ProgramSetArchive` `id.kinds`), so each side seeds its own program set: with the thin medium registered the dispatch is over 5 programs (`coverage dispatch 67d5d27e4d9666af over 5 programs`), without it over 1 (`b7809f8d2f103ce0`). D175 makes that +5% on `coverage` programmable and +1.5% on baked in the path tracer (run 20261220_025915), which fix 3 read as D178. The harness neither reports the dispatch's case count per side nor flags a mismatch. | Pre-OP11 fix 4 | Open, harness side done (pre-OP11 rows (a), 2026-12-20): the cost step notes each launch's `coverage dispatch N cases`, and a pre/post timing whose sides ended on different case counts is reported `NOT COMPARABLE` (INFO, not judged). Not yet exercised on a mismatching pre/post run. Next: close after one; or the A/B seeds both sides from one program set. |
| D180 | Pre-OP11 rows (a), D38 (2026-12-20): `TextureProcessingManager::PredictedFormat` predicts the processed format from the processing settings alone (BC5 for a normal map that asks for compression), but a DDS that streams as provided (`ProvidedPassthroughShape`) keeps its own format: SaveLab's `_n.dds` maps are BC3. Until the header is read a pipeline texture reports the prediction, so every producer that picks the normal decode from `Format()` (SARP `AssetBridge::StaticNormalChannelsForTexture` and `MaterialBridge` `NormalChannelsForTexture`, the NIF and USD importers, terrain) picks reconstructed Z for an RGB map when it runs early. The content program offer now takes the decode from the real format (W263), so programs are right; the fixed row data (`Material::RefreshTextureBindings`, which only upgrades to 0,1,4) and the descriptions' channels are not. | Texture pipeline (before OP10) | Open. Next: `PredictedFormat` returns nothing for a source that would pass through, or producers wait for `SourceShapeKnown`. |
| D182 | OP11.3a (2026-12-20): the protocol closed set is over §11.8.3.5's budget of 64 per function. Measured offline by SARP `ProtocolMaterialSetTests` with today's lowering (`skyrim_default`, `br_openpbr_surface`): legacy protocol descriptions give 180 program members over 54 family maximals; Community Shaders PBR descriptions 1576 members over 576 maximals. Each absent optional file slot is a distinct member (the runtime coalesces rows onto a live family parent but still compiles the member), and CS PBR's value-driven structure (subsurface, coat, fuzz, glint, tinted F0) multiplies it. So no protocol set is compiled yet: OP11.3b waits on the set's form. | Plan (§11.8.3.5) | Decided provisionally in OP11.3b (2026-12-20, owner away): (b) for legacy protocol materials, adapted: a member not in the archive binds its largest family superset with the same coverage class (`content-maximal`; placeholders bound neutral), compiled in SARP's preprocess by default (78 programs, D184); exact archived programs kept. CS PBR: (c), known usage until OP11.5 (W274). Owner to confirm. 2026-12-20 (OP11.5b): CS PBR is compiled too (W274 retired): `skyrim_pbr` binds the family maximal like legacy materials, its feature maps one packed read so their presence is not structure; its record values that are structure (coat, fuzz, subsurface, glint) keep it at 384 bound programs, over the budget (D193). |
| D183 | OP11.3a (2026-12-20): a Community Shaders PBR material with a displacement map (`PBRDisplacement`) does not compile, opaque and one-sided included: `StageViolation [function 0] node 'parallax': ND_br_parallax_uv is read by the coverage slice, which its stages exclude`. 2688 of 49152 enumerated CS PBR graphs; first failure on a NIF-texture record. The legacy height-map parallax compiles. SaveLab has no CS PBR content, so no launch shows it; statics with such maps would hit it too. | Lowering / stage slicing (`br_openpbr_surface` parallax under CS PBR) | **Fixed in OP11.3b (2026-12-20).** The failing cases are a displacement map with a coat or fuzz map (CS PBR's feature maps), opaque included: with no coverage output the slice analysis takes an opaque surface's root coverage through the coat's and fuzz's `Weight` nodes, whose weights read the marched coordinate. Legacy parallax has neither. `br_openpbr_surface` now states an opaque surface's coverage as 1 when it has parallax and a coat or fuzz (`MaterialLibrary.cpp`; no other program changes: those graphs did not compile before). CS PBR set: 0 gaps (1824 programs, 672 maximals); `ProtocolMaterialSetTests` requires 0 gaps for both sets. Workaround of the analysis' conservatism: W273. |
| D184 | OP11.3b (2026-12-20): the legacy protocol set D182 (b) compiles is 78 programs, over §11.8.3.5's budget of 64 per function: 18 opaque family maximals plus 60 supersets of masked and blended members, which keep `base_color_file` and `opacity_file` absent so the coverage class stays canonical (a placeholder there makes the coverage slice read a texture: bakeable, another coverage pass). | Plan (§11.8.3.5) | Closed 2026-12-20 (OP11.5b): the budget is per function (§11.8.3.5), and counted per function the 78 are `skyrim_default` 30 and `skyrim_parallax` 48, both within it; SARP `ProtocolMaterialSetTests` now checks each function against 64. (Was open: to reach 54, let the coverage slice skip a placeholder read whose neutral value is known, or restructure the coverage inputs.) |
| D189 | OP11.4b (2026-12-20): `TextureAsset::Meta().alphaIsAllOpaque` (BR `Texture.h`) is never written: it stays `true` for every texture. So the rules that read it never fire: `baseAlphaVaries` (`MaterialDescriptionGraph.cpp`, the description's and the Skyrim converter's), the glTF two-sided rule (`Material.cpp`), `Material.h`'s blend guess, and texture processing's alpha handling (`TextureFactory.cpp`, `TextureProcessingManager.cpp`, whose key hashes it). | Converter (found OP11.4b) | Open. Fix: set it when a texture's alpha is analysed (or drop the rules). Changes images wherever a base colour's alpha varies and a rule depends on it; not taken in OP11.4b (no Skyrim input depends on it). |
| D190 | OP11.4b (2026-12-20): raster (deferred, before upscaling) draws scattered single-pixel sparkles around a smooth specular sphere's highlight when the normal map is flat: the `skyrim-library` `masks` row (gloss 200, specular strength 2-4, `normal_flat.png` or `normal_mask.png`). Path tracing shows none. It predates OP11.4b: the same launch with `BR_TEST_SKYRIM_4B_OFF=1` draws them (runs 20261220_102955 and 20261220_104849, captures kept); the `default` row's bumpy normal hides them. | Renderer (raster specular) | Open. Not investigated: find the raster pass that adds them (sun specular, specular occlusion, or a reflection pass) on a flat-normal card. |
| D191 | OP11.5a (2026-12-20): in the stage's first gate (run 20261220_112428, KEEP: logs and `demo/skin_crops_deferred_stochastic_pt.png`, top deferred, middle stochastic, bottom path traced) deferred lighting drew the `skyrim-library` `skin` row's spheres 0 and 1 (a volumetric subsurface coloured by slot 2's red map) untinted, like the unmapped sphere 2 (raster/pt to base 1.55:1.06, 1.73:1.15), while stochastic agreed with path tracing. That deferred launch compiled 16 programs on first use and ran 63 s (over budget). | Renderer (capture during first-use compiles) | Closed 2026-12-20, not reproduced: the full gate's deferred launch (run 20261220_113634, 0 compiled) agrees: 1.07:1.06, 1.16:1.15, err 0.025 against 0.051. Taken as a capture made before the subsurface variant's programs settled (the known capture-after-compiles trap); if it recurs, watch one pixel of sphere 0 and compare `FormSurfaceSubsurfaceOf`'s words with the guide target's albedo. Seen again 2026-12-20 in OP11.5b's demo runs (run 20261220_143816, deleted: deferred skin raster/pt to base 1.53:1.02, 1.73:1.15 with 0 compiles), once in four launches; intermittent, not tied to first-use compiles. Reopen if it recurs in a gate. |
| D192 | OP11.5b (2026-12-20): OP11.5a's slots 6 and 7 (`SurfaceInputs::innerLayer`, `backlight`) never bound a texture at run time: `MaterialDescriptionGraph`'s Skyrim branch binds the slots it lists, and the list missed both, so `skyrim_multilayer_parallax`'s inner layer and the back-light map read the neutral texel in a live bind (the offline set and the tests build graphs without binding, so neither saw it). | BasicRenderer (`MaterialDescriptionGraph.cpp`) | Fixed 2026-12-20 (OP11.5b, uncommitted): the bind list includes `innerLayer` and `backlight`. The multilayer row's look changes where its inner layer shows (judged in the OP11.5b gate's demo rows; SaveLab's 0.2% multilayer ice is outside the census view). |
| D193 | OP11.5b (2026-12-20): `skyrim_pbr`'s protocol closed set is 384 bound programs, over §11.8.3.5's budget of 64 (SARP `ProtocolMaterialSetTests`, allowed up to the measured count). D182 (c) offered two structures: always-present coat, fuzz and subsurface (`SkyrimPbrStructure::Full`: 48 programs) or the structure the record states (`Exact`). Measured with the statistical profiler on a fullscreen plain CS PBR panel (gate cost case `skyrimpbr`, run 20261220_122823), Full against Exact: EvaluateMaterialGroups 3.02 against 1.41 ms (deferred) and 3.12 against 1.41 (stochastic), DeferredShading 2.07 against 1.57, subsurface passes 0.26 ms (screen space) and 1.09 ms (ray traced) where Exact has none, PathTrace 32.8 against 9.1 ms. Far over the 3% rule, so Exact is the default (provisional, plan §13 "OP11.5b choices") and Full a test switch (`BR_TEST_SKYRIM_PBR_FULL=1`). | Plan (§11.8.3.5) | **Decided by the owner 2026-12-20: (a), accept 384 for now** (compile time and the shader cache were the next work; since CT8, 2026-12-21, SARP's preprocess compiles the set by default). The options were: (a) accept 384 for `skyrim_pbr` (preprocess time only, but large: the cold compile took about 100 minutes on 24 cores and ran past the gate's 3600 s preprocess timeout, run 20261220_123737; compiled by default now, warm 140 s), (b) a runtime skip of a zero-weight layer in the generated code, so Full costs what Exact does (a compiler change), (c) tiers (coat and fuzz together, subsurface apart: about 192). The count needs the subsurface kind registered: the test registers the built-in extension kinds as the renderer does (without them it read 192). **(b) tested (2026-12-20, owner's request; Exact stays the default):** generator 20 (SlabCore `MaterialHlsl.cpp`) evaluates a `Weight` node's closures, and an extension whose kind is absent at zero weight (`AbsentAtZeroWeight`: subsurface), inside `[branch] if (asfloat(kN.c) != 0.0f)` on the material constant that zeroes the weight (`HlslGate`); an instance's closed gates (`ClosedGateMask`, `ProgramRuntime::ClosedGates`) put it in its own evaluation bin (`MaterialProgramGateBinKey`: program, bit 57 and the mask in bits 32-47, the program's pipeline), the row record carries them (`closedGates`) and the path tracer's `MaybeReorderThread` hint adds their low 8 bits (11 bits). Test switch `BR_TEST_NO_RUNTIME_GATES=1`. Statistical profiler, cost case `skyrimpbr`, one build (runs 20261220_155301 Full without gates, 155609 Full with gates, 155828 Exact): EvaluateMaterialGroups 2.63 / 2.39 / 1.49 ms (deferred) and 2.65 / 2.42 / 1.50 (stochastic); DeferredShading 2.09 / 1.56 / 1.57; stochastic DeferredShading 0.72 / 0.56 / 0.57, StochasticShade 0.19 / 0.19 / 0.19; ScreenSpaceSubsurface 0.28 / 0.002 / 0.003, RayTracedSubsurface 1.09 / 0.005 / 0.004; PathTrace 29.4 / 33.0 / 9.5. Shading and the subsurface passes are recovered (the subsurface extension, and so the header's subsurface bit, is gone at zero weight); material evaluation (+60%) and path tracing (3.5x) are not: the program's static shape stays sized for three closures, two splits and an extension (the form, fit, tree and encode loops, registers), and in the path tracer `transmits` is a per-program fact, so the transmission lobe, random walk and wavelength code stay compiled (a lean build for instances closing the subsurface gate measured 15.8 ms, run 20261220_154235, and is unsound per program, so it was removed). Recovering those needs the structure compiled per case, which is Exact. Batching: in `skyrim-library` under Full the log reports 24 bound bins, 6 of them gate variants, "0 bins mix rows closing different gates" (run 20261220_160114). Images (runs 20261220_162522 Exact, 20261220_161910 Full with gates): the `pbr` row's spheres 1-3 and all of `pbr2` match (path traced: equal to 1e-4; raster within run noise), the `pbr` row's fuzz-in-bands sphere is 1.0-1.5% darker in raster and path traced with a different noise pattern (not separated between Full's structure and the gates: Full without gates does not settle in that scenario, D195). Kept: the gates (on; ungated programs generate the same text, only the key changes), the bins and the hint (Exact unchanged: run 20261220_155828, PathTrace 9.53 against 9.61-9.71 before) and an exact generic win, `MaterialsFormEmissionAt` returning 0 before `MaterialsChainPrepare` when no live closure emits (Full with gates' evaluation 3.33 to 2.52 ms in the first runs; Exact unchanged, run 20261220_154456). Not done: SARP's closed set stays opt-in (W296). |
| D194 | OP11.5b (2026-12-20): in the `skyrim-library` demo, raster (deferred and stochastic) draws the `pbr` row's Community Shaders metal (sphere 1: RMAOS green 1, roughness 0.3) 10% brighter than path tracing (raster/pt to base 0.77 against 0.70, runs 20261220_144729 and 145100); the glint metal (`pbr2` sphere 0) agrees (0.71 against 0.70), and the dielectric, coat and fuzz spheres agree within 0.016. Earlier in the stage both modes were far off for a fixture reason, fixed: the USD import loaded the RMAOS and feature maps per binding semantic (one channel kept), so metal, AO and the feature maps read 0 (raster drew black diffuse through AO, path tracing a red coat), and cached manifests lost the record before their textures loaded (crops before the cache fix: run 20261220_144456, KEEP, `demo/pbr_crops.png`, top deferred, bottom path traced; rows base, pbr, pbr2). | Renderer (raster against path traced on a rough metal) | Open, small. Sphere 1 is recorded, not judged (W295). Next: the same metal on the glTF path (`gltf-extensions`) to tell a Skyrim-path cause from raster's metal shading. |
| D195 | D193 (b) (2026-12-20): with `BR_TEST_SKYRIM_PBR_FULL=1` and `BR_TEST_NO_RUNTIME_GATES=1` the `skyrim-library` scenarios never settle: `WaitUntilStable` does not return after the content programs go live, warm (all shader-store hits), so the scenario times out at 60 s (runs 20261220_161035, 20261220_163037). With the gates on (Full) and under Exact they settle. Likely the subsurface passes Full's always-present subsurface starts, not investigated; test switches only. | Plan (§11.8.3.5) | Open |
| D196 | OP11.7 (close-out full gate, run 20261220_185955): after D193 (b)'s generator bump (19 to 20) the demo's program-set archive (`build/ninja-renderer-host/BasicRenderer/cache/shaders/MaterialsPrograms/program_set.bin`, written 02:04) was rejected ("not this build's ... its sets are not used"), and nothing rebuilds it: gate launches compile on demand and the gate never runs `BasicRenderer.exe --preprocess` (owner, 2026-12-20). Without its sets, demo `dynamic` and `instance` never make their scripted programs live (2 and 1 pending after 8 s, warm retries too) and `fold-pt`'s splats never settle; it does not depend on D193 (b)'s gates (`BR_TEST_NO_RUNTIME_GATES=1`, run 20261220_195901: the same). After `BasicRenderer_gate.exe --preprocess --preprocess-documents Scripting/Scenarios` (about 50 minutes, 20:02-20:52) all three pass (run 20261220_205241). So, by these runs, a program these scenarios bind goes live only when an archived set seeds it; the on-demand path does not make it live (mechanism not traced). | Plan (§11.8 "As built, OP11.7") | Open: make the on-demand path make scripted programs live without the archive, or have the gate rebuild the demo archive when its key changes. |
| D197 | OP11.7 (close-out, runs 20261220_185955, 20261220_205241, 20261220_205859, KEEP): demo `terrain`, `terrain-rays`, `terrain-displacement` (the `layers` step) and `displacement`, `displacement-rays` differ again from the references retaken for D134 and D151 at 03:39 (run 20261220_033900), which passed at 03:41 (run 20261220_034145). The terrain `layers` base colour differs on 10 of 4.1 M pixels, by at most 4/255 (one capture kept in run 205859), and HDR by a mean of 0.65-1.52%, also with gates off and with a current demo archive. No demo terrain or displacement scenario ran between 03:41 and the close-out, so the change lies anywhere in the pre-OP11 (a) rows, OP11.2a-OP11.5b, D193 (b) or the ORG-Materials move. Same scenarios and symptom family as D134 and D151. | Plan (§11.8 "As built, OP11.7") | Open, owner: bisect (worktree builds, terrain scenarios only) or retake the five references once more. 2026-12-21 (API pass gate, run 20261221_183343): all five scenarios pass against the same references. Cause of the drift and of its end not looked for. |
| D199 | CT2 (2026-12-21, from the code): a program's path traced closest hit never compiled with `PATH_TRACE_WATCH` (the pixel watch's switch went only into the path tracer's main library, `PathTracePass.cpp`; `MakePathTraceProgramLibrary` built the hit libraries without it), so with `BR_RT_PIXEL_WATCH` on, `PathTraceWatchProgramHit`'s records (picked hits for `CLodPixelPick`, empty primary hits, non-finite BSDF values) were compiled out of every program hit. | `PathTracePrograms.cpp` | Fixed in CT2: `PathTraceWatchRequested()` (read once) adds the define to the main library and every program hit library; the watch code is under `#if PATH_TRACE_WATCH`. Not run live (debug-only switch). |
| D200 | CT3 (2026-12-21, offline, SARP `material_program_compile_time.py`, generator-20 programs d607/0ecb/4433/84a2): DXC 1.10.2611 (retail SM 6.10, release asset `dxc_2026_11_26.zip`, sha256 c3a3a2ae...f113, Microsoft-signed) compiles 3-14% faster on the slow variants (4433 base 7.11 to 6.56 s, pt 17.86 to 15.32 s) but its DXIL is not equal: +0 to +1.1% instructions (4433 base +84: 13 more `cbufferLoadLegacy`, 8 more `createHandleFromHeap`/`annotateHandle`), i.e. less load/handle CSE. `-disable-lifetime-markers` cuts base compiles 23-40% (terrain base 13.4 to 8.1 s: Jump Threading and a third of the inliner go) but changes codegen (0ecb pt hit 13.1k to 39.4k instructions, DXIL 99 to 252 KB; others -1.4 to +3.9%); `-opt-enable partial-lifetime-markers` is 2.5-4x slower (Dxil Loop Unroll). -O1/-O2 cost the same as -O3 (different DXIL); -Vd saves nothing. Terrain pt (120 s): LLVM Unroll loops 77.5 s + Dxil Loop Unroll 28.4 s. | DXC | Not adopted: no swap (not instruction-equal), lifetime markers and the terrain pt unroll are for the owner (GPU A/B needed). |
| D201 | CT3 (2026-12-21): AlwaysInliner clone volume (issue 9075). DXC inlines early, over unoptimized HL IR, bottom-up, so each single-call level clones the whole accumulated body: in 4433 base 1.87M of 2.36M cloned IR instructions (79%) are clones of single-call callees (72-84% across d607/4433/84a2 base and pt); the chain entry, `MaterialEvaluateProgramPixel`, `MaterialsEvaluateFittedKernel`, `MaterialsFitApplyOp`, `MaterialsFitFold`, `MaterialsFitFoldCover` alone is about 1.5M. Measured: moving `MaterialEvaluateProgramPixel`'s body into `EvaluateMaterialGroupCS` (one level, 400k) cut the inliner 4.40 to 3.67 s (model predicts 0.75 s), same instruction multiset but not byte-identical DXIL (4433: selects permuted; d607: intrinsic declaration order). | `materialEvaluate.hlsl`, DXC `InlineFunction.cpp` | Not adopted (not identical). A DXC fork that splices single-use internal callees instead of cloning would save an estimated 24-50% of base compiles and 3-24% of pt hits; owner decision. |
| D202 | CT4 (2026-12-21): the terrain program's 115 s path traced hit was a capacity bug, not a terrain loop. A program with a parameter fold (4 of 803 generated: the terrain programs) includes `materialFold.hlsli`, which includes `surfaceFit.hlsli` and `surfaceForm.hlsli` ahead of the kernel, where the program's `FORM_CLOSURES` (defined after its includes) was not yet visible: `MATERIALS_FORM_MAX_CLOSURES` took surfaceForm's default of 4, so a one-closure program lit and encoded at 4 closures. Bisected by turning `[unroll]` into `[loop]` per file, then per range: surfaceLighting.hlsli alone held the time, chiefly `MaterialsLightingTransfer` (`for k < 4` / `for state < 1 << k` / `for c < k`, 15 states, surfaceLighting.hlsli:1309; tree loops at 362, 411, 460) and the tree loops (`MaterialsTreeChainPrepare`, `MaterialsTreeProbability`, `MaterialsTreeInterreflection`: lo/hi/len over 4 with `MATERIALS_TREE_CHILDREN` selects), all constant-trip `[unroll]` at 4. Fix: generator 23 writes a fold program's `FORM_CLOSURES`/`FORM_SINKS`/`EXTENSIONS` before its includes (other programs' text, and names, unchanged), and `materialFold.hlsli` sets the form's capacity from them when `MATERIALS_KERNEL_FIT` and the program's value is defined (an older file keeps the default). Offline (`material_program_compile_time.py`, p_84a2 generator-20 text with the defines moved): pt 115.5 to 15.0 s (LoopUnroll 70.7 s + Dxil Loop Unroll 30.2 s before), DXIL 40268 to 38055 instructions, allocas 25 to 0; base 13.4 to 11.75 s, 21615 to 20113, allocas 35 to 0. d607/0ecb/4433 text unchanged (no fold). GPU (savelab terrain-pt, statistical profiler): pre 14.49-15.76 ms over 7 launches; post 15.01, 15.69 warm (13.15 cold); two controls with the post executable and HEAD shaders read 15.06-15.49, so the post side carries a ~2% launch bias with identical shaders and the change itself is neutral. Images: post2 against pre2 lit-hdr mean_rel 0.45%, normal-roughness 0.15%, base colour 0.004% (pre-to-pre noise 0.42%, 0.14%, 0.002%). The terrain-pt reference captures are stale: pre fails them as post does (lit-hdr 16.9%, motion 4.6%). A real 4-closure program (3 programs of capacity 4-5 here) still pays the 4-closure unroll. | `MaterialHlslProgram.cpp`, `MaterialHlsl.h`, `materialFold.hlsli` | Done (CT4). |
| D203 | CT4 (2026-12-21): D201's flattening adopted: `MaterialEvaluateProgramPixel`'s body is now `EvaluateMaterialGroupCS`'s (`materialEvaluate.hlsl`; the function is gone from `materialProgramEvaluation.hlsli`). Base compiles d607 1.74 to 1.61 s, 0ecb 1.60 to 1.43, 4433 7.01 to 6.21, terrain 11.75 to 11.07 (min of 2); instruction, dx.op, branch and alloca counts equal on all four, disassembly reordered (10-206 lines). GPU (savelab census, raster, 8 launches): EvaluateMaterialGroupsPass pre 1.150, 1.122, 1.209, 1.117 ms, post 1.186, 1.167, 1.149, 1.140 (means +0.9%, within the 3% rule); picks match. Every evaluation variant's text changes, so the next preprocess recompiles them all. | `materialEvaluate.hlsl`, `materialProgramEvaluation.hlsli` | Done (CT4). |
| D204 | CT5 (2026-12-21, offline, SARP `material_program_compile_time.py`, serial): `MaterialsLightingTransfer` as two flat loops: a table of the products of tau(L) over each state's covers (each product written out, in increasing closure, as the old innermost loop formed it) and one loop over the 2^N - 1 term slots with running (closure, state) counters, in place of the nest closure k / state < 2^k / cover c < k. A range bisect (CT4's `[unroll]` to `[loop]`) put most of a 5-closure program's (p_30d3, tree capacity 4) 150 s path traced hit in it: LLVM Unroll loops 107.6 s, Dxil Loop Unroll 35 s. The transfer is inlined about 30 times per hit (per closure in `MaterialsLightingEvaluate`, the directional albedo, sampling, transmission), and each copy was 20 loops to unroll; the loop count, not the work, is the cost: the same products with a constant-trip cover loop per slot (16 loops) took 147 s. Before to after: p_30d3 pt 150.5 to 86.3 s, p_279a (3 closures) pt 37.9 to 27.7, p_4433 pt 16.4 to 14.0 (with D205), p_d607/p_0ecb (1 closure) unchanged within noise. Instruction multisets equal on d607, 0ecb, 4433 (4433 pt disassembly identical); p_279a pt +3 store, -1 bitcast, -2 lifetime (allocas 18 = 18), p_30d3 pt +5 store, -1 bitcast, -2 lifetime (45 = 45): zero-initialising stores of the form chain's arrays that dead-store elimination no longer reaches, not the transfer's products. Variants not taken: a shared doubling table (87 s, +6 fmul: products shared between states reassociate differently), products inline without a table (85 s, p_30d3 +30 instructions and +1 alloca). GPU (statistical profiler, CT5 pre bundle): SaveLab census (raster + stochastic) EvaluateMaterialGroupsPass pre 1.140, 1.159 post 1.209, 1.158; DeferredShadingPass 0.263, 0.264 vs 0.269, 0.259; StochasticShadePass 0.083, 0.087 vs 0.085, 0.088. Cost case stress, deferred_vsm: DeferredShading pre 17.99, 18.00, 18.93, 17.88 post 17.86, 17.95, 17.70; EvaluateMaterialGroups pre 2.68, 2.69, 2.59, 2.58 post 2.66, 2.68, 2.57 (the stochastic mode's pre launches timed out at 94 s; one cold pre sample). SaveLab terrain-pt PathTracePass pre 14.35, 14.59, 15.64 post 15.02, 14.33, 14.58 warm (16.12 on a launch that compiled, dropped); images post against pre lit-hdr mean_rel 0.45% (pre to pre 0.40%), normal-roughness 0.12% (0.08%), base colour 0.006% (0.001%). Within the 3% rule. A D60 static-cut error appeared on one post launch in two of the runs (streaming, intermittent). | `surfaceLighting.hlsli` | Done (CT5). |
| D205 | CT5 (2026-12-21): `MaterialsFitFold`'s body moved into `MaterialsFitApplyOp`'s fold branch (its only caller; its loop's `kind` renamed `topKind`): one level less in the kernel's single-call chain, so `MaterialsFitFoldCover`'s ~200k unoptimized instructions are cloned once less (D201). p_4433 base 6.11 to 5.65 s, disassembly identical (base and pt); p_30d3 base 16.8 to 16.6, -1 br, -2 icmp; d607 and 0ecb (no fit ops) unchanged. Moving `MaterialsFitMerge` in as well cut p_4433 base to 5.62 s but added 6 stores (-3 bitcast, -6 lifetime): not taken. | `surfaceFit.hlsli` | Done (CT5). |
| D206 | CT5 (2026-12-21): trials not taken, and what remains. (a) `MATERIALS_TREE_CHILDREN` written out as three guarded selects instead of its loop: p_30d3 pt 90 to 79 s, but +52 instructions and +1 alloca there (p_4433 pt -70 and -3 allocas, bases -3 and -9). (b) `MaterialsFitFoldCover`'s two `MaterialsFitMergeClosures` calls as one call site in a 2-pass `[unroll]` loop: p_4433 base 6.11 to 5.32 s, but +52 instructions and +3 allocas (the closure operand picked in a branch goes through memory). (c) Path traced extension slots (p_0ecb, one closure with a diffuse transmission extension): a bisect finds only `MaterialsLightingImageClosure`'s slot loop costs; `[loop]` on the five branchy slot loops is 9.27 to 7.59 s but 13.1k to 22.6k instructions (each slot's Bake dispatch stops folding). That loop bakes Fresnel and Frame kinds, which p_0ecb cannot hold: the generator could write the program's extension kinds (or interfaces) as a mask for the slot loops to skip, fewer instructions, a generator bump and a GPU A/B (estimate 1.5-2 s per hit for such programs). Remaining costs: (1) the tree sums (`MaterialsTreeProbability`, `MaterialsTreeInterreflection`, `MaterialsTreeChainPrepare`, `MaterialsTreeParentOf`: nests over (length, start) and (a, b) with `MATERIALS_TREE_CHILDREN` loops inside): `[loop]` over surfaceLighting.hlsli 348-700 cut p_30d3 pt a further ~35% after D204; flattening them as D204 did is an estimated 20-30 s on 4-5 closure hits and ~5 s on 3-closure ones, but (a) shows the allocas move, so each step needs the count check; (2) 5-closure kernel forms in base compiles (p_30d3 base 16.6 s: LLVM Unroll loops 6.8 s, inliner 3.9 s, 107 allocas from the fit's node-indexed form arrays; `MaterialsTreeFromForm`'s pointer doubling is 4 x 9 x 9 bodies at 9 nodes); (3) `surfaceSampling.hlsli` (`[loop]` there cut p_30d3 pt ~20%). Terrain feedback and UV prefetch per sample: unchanged (owner: later). | `surfaceLighting.hlsli`, `surfaceForm.hlsli`, `surfaceFit.hlsli` | Open: (1)-(3) and the extension mask for a later stage. |
| D207 | CT6 (2026-12-21, offline, serial, SARP `material_program_compile_time.py`): the tree sums as flat loops (D206 (1)). `MaterialsTreeChainPrepare`, `Tops`, `Probability`, `Interreflection` and `MaterialsTreeParentOf` visit the ranges in one loop with running (range) counters instead of a nest over (length, start) or (a, b), and `Probability` and `Interreflection` pick a split's children in one loop for every value instead of one `MATERIALS_TREE_CHILDREN` loop per value; evaluation order kept. Beside them: `MaterialsLightingEvaluate` takes every closure's transfer from one pass over the terms (`MaterialsLightingTransfers`; it had two inlined transfers per closure), `MaterialsLightingTransmissionTransfer` is one sum, `MaterialsLightingExtensionSlot` one loop, and `MaterialsLightingDominantTransfer` gives the sampler and the path tracer's guide albedo a closure's three lobe attenuations in one pass over its own terms (it was two or three whole transfers). With D208, before to after: p_30d3 pt 88.6 to 53.8 s (the figures in parentheses are D207 alone, timed on the form D209 (a) rejects, which compiles as fast: 55.5), pt-opaque 58.1 to 36.4; p_279a pt 24.9 to 15.3 (16.7), opaque 16.3 to 9.7; p_4433 pt 14.0 to 10.3 (10.9), opaque 11.5 to 8.0; p_0ecb pt 8.3 to 3.9 (6.5), opaque 6.2 to 2.6; p_d607 pt 5.9 to 4.1 (4.5), opaque 4.6 to 2.8. Bases: disassembly identical, times unchanged. Instructions (allocas) pt: p_30d3 127887 to 116135 (45 = 45; D208's glint removal, D207 alone about -40), p_279a -66 (18 = 18, 4 texture loads fewer), p_4433 -135 (21 to 18), p_0ecb +3, p_d607 +3 (0 = 0); opaque: -11998 (45 to 43), -66, -58 (18 = 18), 0, +3. Deferred shading, no program: general 4-closure list -216, grid -103, small list -48, simple identical, stochastic +7. GPU (statistical profiler, CT6 pre bundle, final tree): stress deferred_vsm DeferredShading pre 18.02, 17.99 post 17.84, 17.99, EvaluateMaterialGroups pre 2.62, 2.66 post 2.67, 2.50; SaveLab terrain-pt PathTracePass pre 15.84, 15.08 post 14.63, 15.34 (launch spread; an earlier form in the same session pre 14.71, 14.60 post 14.91, 15.02), images post against pre lit-hdr mean_rel 0.39-0.61% (pre to pre 0.59%), normal-roughness 0.08-0.33% (0.31%); SaveLab census EvaluateMaterialGroups pre 1.121, 1.118 post 1.142, 1.130, DeferredShading 0.267, 0.262 vs 0.265, 0.269, StochasticShade 0.087, 0.100 vs 0.096, 0.087. The D60 static-cut error appeared on one post launch of two runs and no pre launch (streaming, intermittent, as in CT5). | `surfaceLighting.hlsli`, `surfaceForm.hlsli`, `surfaceSampling.hlsli`, `pathTracingBsdf.hlsli` | Done (CT6). |
| D208 | CT6 (2026-12-21): a program's extension kinds (D206 (c); generator 24). Every program defines `<ns>_EXTENSION_KINDS`, bit n for extension kind n, bit 0 (the glint) when some closure's glint input is not the literal false; `slabRegisteredKinds.hlsli` gains the registered kinds of each interface as masks (`SLAB_REGISTERED_<DISTRIBUTION, FRESNEL, FRAME>_EXTENSION_KINDS`). The kernel passes the mask on as `MATERIALS_LIGHTING_EXTENSION_KINDS` (it replaces `MATERIALS_LIGHTING_PROGRAM_NO_EXTENSIONS`; every kind outside a program), and lighting compiles the Fresnel, Frame and Distribution code, and the per-light extension loop, only for the interfaces in it. A kinds file without the masks is an `#error`. Effect alone: p_0ecb pt 6.5 to 3.9 s; p_30d3 pt 55.5 to 51.3 s and -11.8k instructions: the glint's code, which no closure of that program can reach and DXC could not prove dead. About 600 of 770 programs on disk have only literal-false glints. The masks of the 469 generator-24 programs the session wrote agree with their text (none had a registered kind; MaterialCompilerTests checks one that has). Every program's text changed, so each compiles once more. | `MaterialHlslProgram.cpp`, `MaterialHlslTree.cpp`, `SlabKinds.cpp`, `materialKernel.hlsli`, `surfaceLighting.hlsli` | Done (CT6). |
| D209 | CT6 (2026-12-21): trials not taken, and what remains. (a) `Interreflection`'s sum of what lies beneath each cover as one pass over the splits for every closure: as fast to compile as the form taken and fewer instructions (deferred shading -770), but stress deferred_vsm DeferredShading 18.1-18.3 ms against 17.9-18.0 in two interleaved runs of four launches, 18.3-18.4 with the pass behind a branch on the split's layer: it works for closures the state does not hold, which the per-closure loop skips. Static counts do not show this. The original nests there ran at 17.58-17.67 ms but compile about 16% slower than the form taken (17.81-17.98). (b) Evaluate without the all-closure transfer: 18.44-18.48 ms. (c) Selects over the closures written out by macro instead of `[unroll]` (`MaterialsLightingClosureAt` and others): 3-4% faster, +507 instructions on p_279a. (d) Some combinations of the same pieces give p_30d3 one more alloca (a 9-node form array DXC copies or not by layout): the set taken has none. Remaining: (1) `LLVM Unroll loops`, 68% of p_30d3's pt after the tree sums; (2) the fit's node-indexed form in base compiles (p_30d3 base 17-19 s, 107 allocas; D206 (2)), untouched; (3) `MaterialsSamplingPrepare`'s closure loop and `MaterialsLightingEvaluate`'s. | `surfaceLighting.hlsli` | Open: (1)-(3). |
| D210 | CT7 (2026-12-21, found by reading; preserved by the move): the preprocess's coverage dispatch holds masked programmable coverages only, while a launch makes a case of blended ones too (`CoverageCase` since D166). A launch that binds a blended program with class 3 coverage outgrows the preprocess's dispatch, and every pipeline that traces CLod's BVH compiles on first use. Not reproduced in a launch. | Open | In `NeededVariants` (Materials `ProgramWarmCache.cpp`), take `kProgramVariantCoverageCase` from `CoverageCase` alone; the coverage buckets stay masked programs'. It changes the dispatch, so the recorded ray passes and closest hits compile again. |
| D211 | CT7 (2026-12-21, found by a unit test; older than the move): an archive or usage entry's `unbound` list is empty for a program that took a provider's default. `Program::unboundProviders` is the canonical graph's link (MaterialCompiler.cpp), where the unbound declaration is already folded to its default. `ProgramSetLinkMatches` then lets a registry that has the provider match, so with the fullest registry first (the demo's order) the program compiles as the other launch's program: "not reproduced", and the launch without the library compiles it on demand. Known-program counts of the demo and SaveLab caches show none today. | Open | Record the source graph's unbound names in the usage entry (`MakeUsage`; `CompileResult::unboundNames` has them), or try the registries that match until one gives the identity. |
| D212 | CT8 (2026-12-21; generator 25): constants and zero terms folded in the generated text (Materials_Codegen.md "Folded text"). The redundancy per program (SaveLab archive's 161 programs / `skyrim_pbr`'s 384): component extractions with a literal index 17.7 / 35.6, closure inputs that are literals behind `MaterialsFinite` 6.2 / 8.5, products with 1 4.5 / 7.2, sums with 0 2.4 / 5.3, and one or two literal flag, F90 and medium tests; almost none is left. The generated text is 12-14% smaller. It changes little else: DXC folded these already, and the generated text is a small part of what it reads (the shared kernel is about 12,000 lines). Five programs, base and pt: allocas equal, instructions 0 to -0.5%, two of the base shaders identical, compile times within noise (serial: base 31.4 s before, 31.2 s after; pt 36.3 and 36.2 s for four of them, and the largest 53.1-53.4 s before, 53.0, 54.7 and 60.0 s after). It merges no programs: 708 programs give 708 texts before and after, because the canonical graph is folded before it is hashed. GPU: SaveLab census, terrain-pt and stress deferred_vsm within noise (runs 20261221_152525, 20261221_153444). Not folded: products with 0 in gradients (12 to 22 per program; the other factor may not be finite). Not taken: `saturate(w)` for `MaterialsFraction(w, 1.0f)`, which cost an alloca in programs of two and three closures. | `MaterialHlslValues.cpp`, `MaterialHlslClosures.cpp`, `MaterialHlslTree.cpp`, `MaterialHlslDerivatives.cpp` | Done (CT8). |
| D213 | AP1 (2026-12-21; the breaking API pass, step 1: `br_` to `orgm_`): a definition's name is part of a program's identity. The canonical graph hashes its nodes by definition name (`NodeStructure`, `MaterialCompiler.cpp`), so the rename moved every program hash; the hash is in the generated text's first line, so every text key moved too, and every program compiles cold although the generator is unchanged (25). Of 56 programs (the MaterialX fixtures and the blend, kind mix, fold and instance scenarios), 55 have the same text but for hashes; in 1 (`M_mapping_input_classes`) nodes and constants are ordered differently, because hashes break ties in canonical order. | Open: accepted for this rename | A commutative pair may swap operands, so captures that must be exact between the sides can differ by rounding. `MaterialCompilerTests` "folded text" had one operand order written in; it takes either now. To make names free to change, hash a stable definition id instead (a compiler version bump; owner's call). |
| D216 | AP1 (2026-12-21; seen in the preprocess started 17:33): the compile manifest's replay compiles programs no launch asks for any more. `ProgramSourceStore::Retired` recognises only version-keyed files (generators before 22); a text-keyed program (since CT2) is always taken as current. AP1 renamed every program (D213), so the old ones are replayed: in SARP's manifest 228 lines over 64 programs (7,433 lines over 568 version-keyed programs are skipped correctly), in the demo's 177 lines over 37 programs. Those with the parallax node fail with "use of undeclared identifier 'BrParallaxUv'" (AP1 renamed the function to `OrgmParallaxUv`) and are dropped from the manifest; the others compile for nothing. No program written after AP1 failed. Pruning does not catch them either on the first run: it comes after the replay, and keeps files younger than 24 hours. | Fixed 2026-12-21 | Judged by who names the file, not by its text. Before the replay `JudgeKnownPrograms` (the materials module) identifies the archive's and the usage files' programs: graph to file name, no DXC. `ProgramSourceStore::Current` then takes a program, displacement or coverage dispatch as current when this process, the archive or a usage file names it, or a process wanted it since the archive was written (less the 6 hours a repeated use leaves unmarked). Another text of a known program is not current, nor a dispatch over it. In doubt, and whenever the archive or a usage file cannot be read, a file is current. The replay skips the other lines and keeps them (`RegisterUnwantedSourceCheck`); the content compile, whose programs are only known later, compiles those that turn out to be its own (`CompileSkippedRecordedShaderBundles`); the rest go with their files, at 24 hours (`PlanPrune`). |
| D218 | API pass gate (2026-12-21): `OpenRenderGraphPersistentVulkanHostTests.Rebinding` fails now and then in a parallel ctest and passes alone: `RebindingGpuTests.cpp:1114: captured.load() > 0` (run 20261221_183343, `ctest_full.log`; once more in AP3, text lost). The test needs a capture to land while it rebinds, so it reads as a timing dependence of the test, not shown. The same run had `OpenRenderGraphRangePoolTestsD3D12` at `RangePoolTests.cpp:550` (40 objects moved twice, it wants more than 50), also passing alone. | ORG tests | Fixed 2026-12-22 with D223. |
| D219 | Shader store (2026-12-21): the saved index never dropped a file list (dependency set) when a source edit replaced it, nor the file and path records only such lists name. The demo's index held 63,281 lists for 28,071 variants, of which 10,138 were used (98 MB, written every few seconds while compiling); SARP's 41,808, of which 11,284 were used (68 MB). | Shader store | Fixed 2026-12-21: `ShaderStore::Impl::SerializeIndex` saves only what a variant uses (same schema, older builds read it): 19.9 MB and 23.9 MB, no variant, artifact or protected entry lost. Tests in `ShaderStoreTests.cpp`. |
| D220 | Materials gate (2026-12-21): the ctest step read failures with a pattern that knew only some of ctest's statuses, so `BasicTelemetryTests (Exit code 0xc0000409)` in run 20261221_203942 was neither named nor run again. | Gate | Fixed 2026-12-21: the step reads ctest's JUnit output, and fails when it names another number of failures than ctest counts. Test: `SARPMaterialsGateCtestTests`. |
| D221 | ORG packages, B7 (2026-12-21, by reading): ClusterLOD packs a segment's refined group into the high 16 bits of its page descriptor without a check (`ClusterLODClustering.cpp`, `(tag + 1) << 16`), so a mesh with more than 65,534 groups refines into the wrong ones. Repacking copies the packed value; merged regions are checked (`ClusterLODMergeHierarchy.cpp`). The GPU voxel builder's `clodStructs.hlsli` packs the same way. | ClusterLOD | Open. The fix is one check that throws, but the file is in `SARPMergedMeshBuilderFingerprint`: any edit rebuilds every merged region once. Make it with the next change that does so anyway (the page format generator). |
| D222 | ORG packages, B10 (2026-12-21, by reading): an opacity micromap file is taken as current when its material coverage identity and the CLod container's byte count match (`CLodOpacityMicromapCache.cpp`), so a rebuilt container of the same size is used with micromaps of other triangles; at load only each group's cluster count is compared. | ClusterLOD | Open. Nothing stored identifies the container's content. It needs a content hash of the container in the file's header, whose 24 reserved bytes are zero today (zero: unknown, accepted as now), written by the bake and compared by both readers. The file is in the same fingerprint as D221's. |
| D223 | Stage 2 gate of the ORG packages plan, on `dev` (2026-12-22, run 20261222_012528): three more tests fail now and then in a parallel ctest and pass alone. `OpenRenderGraphPersistentVulkanHostTests.Relocation` at `RelocationTests.cpp:2449` (a dormant epoch's old backing must go within 40 rounds, which a loaded deleter thread can miss), `OpenRenderGraphRangePoolTestsD3D12` at `RangePoolTests.cpp:489` (`drain` wants the pool empty right after `DrainAll`), and `BasicRHIPresentationLayerSmoke`, which hung for its 120 s after the validation layer reported `vkDestroySwapchainKHR` on a swapchain a queue still uses (VUID 01282). The first two read as timing dependences of the tests, not shown; the third may be a real missing wait before the swapchain is destroyed. | ORG and BasicRHI tests | Fixed 2026-12-22. Under a CPU load that failed them nearly every time, each cause was found. **BasicRHI, a real missing wait:** a swapchain made again under a presentation layer finished its last acquire after the device was found idle, and destroyed the old swapchain while that batch still ran (`VkCreateOrResizeSwapchain`). **ORG:** `Deleter::Drain` waited for a thread below normal priority, which gets next to no time on a busy PC; it runs at normal priority while a drain waits. `drain` in `RangePoolTests` now drains the deleter before `DrainAll`, as the runtime's end does. **Tests:** what counted rounds or slept waits for its event for up to 60 s (`org::test::Deadline`), also in `BuiltSyncSubmit`, `ModulePublicationTests` and `BasicTelemetryTests`. The dormant epoch in `Relocation` was D226. |
| D224 | Materials rename gate (2026-12-22): `terrain` and `displacement` differed from the references in base colour only (10 pixels by up to 4/255, and 398 by up to 99/255). The rename changed the converter fingerprint, so the demo's conditioned terrain textures were encoded again. The program of 2026-12-21, run on its own bundle, gives today's planes byte for byte, so the references were made from textures an older encoder left in the cache. Two related facts: a conditioned texture that is missing while `processed_header_index.bin` still lists it is not rebuilt, only warned about, and `materials_gate.py` cannot see that a reference depends on a cache's age. | demo textures, gate | References of the six planes refreshed. Open: rebuild a listed file that cannot be read. |
| D225 | Found with D223 (2026-12-22): `PersistentVulkanHostTests.AsyncInline` failed about once in 200 runs under load, frame 3 writing the host buffer that had just been replaced. A live epoch's ticket is prepared on the host's thread, which bound the backings, prepared each pass and only then read its revision. A buffer replaced in between (`ExternalBufferResource::RefreshShared`, then the pass's revision) left a ticket with the old buffer and the new revision, which the submission took as current. | ORG, live async epochs of any host | Fixed 2026-12-22: a pass's revision is read before it prepares, and a ticket that bound a backing replaced during its preparation is prepared again. The test replaces the buffer at that point on purpose; without the fix it fails every time. |
| D226 | Found with D223 (2026-12-22): a dormant revision-driven epoch could keep memory that a move had left behind until something else moved (`RelocationTests`, "a dormant revision-driven epoch lets go", still held after 60 s). `GraphHost::DropSuperseded` looks again only when something was superseded since, or when it left a ticket behind. A ticket prepared after its pass, with an old recording its application still held, was neither. | ORG, relocation | Fixed 2026-12-22: such a ticket is marked as left behind when it takes the recording (`AddRevisionCandidate`). |

**Workarounds.** Each row is something done to get past an obstacle rather than the design the plan wants, kept so it can
be addressed later. A stage that adds one adds its row in the same commit. Design choices the owner accepted are not listed.

| # | What and where | Why it was needed | Proper fix | Added in |
|---|---|---|---|---|
| W1 | Module publication resolvers bind their fallback before the first publication: `PublishedStateResourceResolver::UseFallbackBeforeFirstPublication`, set on every family by `BrModulePublicationService`. The first publication is then a membership change, like a growth. | SARP builds its first graph before any module post. A declared published resolver with no published state had no member, and a scalar use needs one: the commands' `IndirectArguments` use threw `Resource use is not scalar`. Not the resolver default: for every published resolver, ProceduralWind's view tokens taken from a fallback lost their slot when the published backing replaced it. | Make "no publication yet" a declared state a graph builds against: a default version per family posted at registration (empty, at the growth policy's minimum), or a build that waits for the family's first post. Then remove the flag. | OP6b.3b |
| W4 | `RenderGraph::RemoveExtension` keeps the extension's kept state; only `GraphHost::DropKeptState` or the host's end drops it. | BasicRenderer removes and re-adds every extension whenever its extension set changes, so dropping at removal would lose the AVBOIT fit at each change. | BasicRenderer updates its extension set incrementally (unchanged extensions are not removed), and `RemoveExtension` drops the state. | OP6b.1 |
| W5 | No write journal in either publication service (`DefaultModulePublicationService`, `BrModulePublicationService`): writes patch a CPU image per family and every version uploads the whole image. | The simplest correct first version. | A journal of writes per version: a new version copies the previous one on the GPU and uploads only the patched ranges. | OP6b.1 (default), OP6b.2b (BasicRenderer) |
| W6 | The material tables' startup fallbacks (`MaterialManager`: one-element `CreateIndexedStructuredBuffer`s for `PerMaterialCB` and the coverage rows, contents unspecified), bound until the first material state is published. | The tables' resolvers need a resource before any state exists. | As W1: the material state publishes a declared empty first version, and the host-made placeholders go. | Before OP6b; off `DynamicStructuredBuffer` in OP6b.3c |
| W9 | A freed instance row is reused only after a fixed 8 commits (`BrMaterialProgramTable::kInstanceGraceCommits`). | Frames still bind older posts for a few frames, and footprint words for a row are read back a few frames after they are written. | Free a row when the last frame that binds a post naming it completes, from the publication's acknowledgements, instead of a commit count. | OP6b.2b |
| W10 | The program table asks its after-graph readbacks (footprints, record cursor, pixel counts) again after 16 commits without an answer. | C9: a capture asked for just before a rebuild can wait seconds and answer with old contents. | **Kept in CS5.** `ReadbackCaptureService` warns when an after-graph capture is answered more than 500 ms after its request. In CS4's full default set 43 such answers in 10 of 52 launches (551 to 1432 ms) were all behind a single-frame `capture.hdr`: the readback service copied each completed plane on the render thread, and the demo's capture callbacks converted and wrote there under a lock the render thread takes every frame. CS5 moved both off the render thread (large readbacks copied on a worker; conversions and writes outside the job's lock). In CS5's full default set (run 20261217_165939) one launch of 52 still had slow answers: 4 in `coverage-program-rays` at 519 ms, behind a 443 ms submission on the submission thread (`submit 443.19`), not a capture and not a rebuild. C9 as first seen (a rebuild just after the request) did not recur; the retry stays for answers held back by the GPU or the submission thread. Fix C9 in `ReadbackCaptureService`, then drop the retry. | Before 14a |
| W12 | The gate harness's pre side (SARP `scripts/materials_gate.py`, `PreSide`) renames the deployed and runtime `shaders` and `MaterialsShaders` links and puts junctions to a kept bundle in their place while a pre exe runs, restoring them afterwards (and at the start of every invocation, after a crash). Since OP6.5 it also swaps the deployed program archive's dispatch sets (`displacement_set.txt`, `coverage_set.txt`; `PROGRAM_SETS`) for the ones `pre-snapshot` kept, so a pre host seeds its dispatches from the preprocess of its own code, not the stage's (OP6.4's gate: a pre SaveLab launch grew its displacement dispatch at runtime and compiled `ReyesPatchRasterCS` because the post preprocess's set numbered its cases differently). | The renderer finds its shader trees next to its executable, with no override, so a kept exe of the previous stage would compile the current shaders. | A shader root override (an environment variable or argument read where the renderer and the modules register their shader roots), so a pre exe points at its own trees and nothing is renamed. | OP6b.4 (harness) |
| W14 | Class 2 content has no mask: no content path bakes coverage masks. The SARP preprocessor's micromap bake prints an `error:` line for class 2 alpha-tested materials and their micromaps classify the class 1 projection; at runtime `MaterialManager::ApplyContentCoverage` logs an error per row and counts it ("class 2 rows with no mask"), and the row runs as the projection. `materials_gate.py` fails the preprocess on a non-zero "2 bakeable" count and a SaveLab launch on a non-zero "class 2 rows with no mask". Masks are baked only for scripted bindings (`material.program`, before the bind, from the textures' CPU twins). | No importer emits class 2: description graphs are class 0 or 1 by construction (SaveLab and the demo scenes count 0 class 2), so a content bake would have no content to run on or test. | The preprocessor evaluates each class 2 content coverage with `slab::mg::BakeCoverageMask` over its decoded textures (`CpuTextureSampler` reads processed caches), writes the mask beside the micromaps keyed by the coverage identity, bakes the micromaps from it, and the renderer loads the mask when it binds the row, failing loudly when it is missing. | OP6.2b |
| W16 | A ray hit on a programmable coverage (class 3) runs the program only where the pass's pipeline holds the program table's coverage dispatch (`MaterialsPrograms/c_<id>.hlsli`, `MATERIALS_COVERAGE_DISPATCH`; `clodHostRayMaterial.hlsli`). Elsewhere the hit tests the row's class 1 projection: in every ray pass between a bind that grows the dispatch and the graph build that redeclares the pass (`RendererFrameUpdate.cpp` asks for one). The path tracer's part (its any-hit shaders and inline shadow rays) closed in OP6.3c2: its library takes the dispatch too. The hit's raster sample has the cone's gradients (UV footprint along both axes, triangle edges scaled to the cone's width), and its normal is the interpolated vertex normal turned toward the side the ray hit (since CS3b). | A rebuild is the only point a pass's pipeline changes. | A ray pass could build the next dispatch's pipeline in the background and switch when ready, as CLod's displacement variants do. | OP6.3c1 |
| W17 | The path tracer tests class 3 coverage in its generic any-hit shaders (`PathTraceRadianceAnyHit`, `PathTraceShadowAnyHit`) through the coverage dispatch's switch, not in an any-hit per coverage program. | A hit group is chosen per TLAS instance (CLod's `rayTracingSceneBuild.hlsl`: 0 general, 2 terrain), and an instance's clusters can hold several material rows, so a per-program any-hit is exact only for single-material instances and needs a per-instance contribution CLod would take from the host. The shadow rays are inline anyway (0.6 ms cheaper than any-hit through the table), so they need the switch whatever the radiance rays do. | Per-program any-hit groups for single-material instances, through a host hit group offset per instance, if content brings several class 3 programs and the switch shows up. OP6.3d measured it not mattering now: the coverage card filling the view, `PathTracePass` 6.49-6.57 ms with the class 3 program through the switch against 7.21-7.27 ms with the class 2 program's mask (the dissolve clears more of the card than the mask, so class 3 is cheaper here, not dearer); the switch holds one case, and SaveLab has no class 3 rows (imported content is classes 0 to 2). | OP6.3c2 |
| W20 | `materials_gate.py` judges its Reyes scenarios (`REYES_TIES`: `displacement`, `displacement-rays`) with `reyes_tie_pixels_max` = 8: a surface plane may differ in up to 8 pixels where the frame's depth is byte-identical. | D29: Reyes micro-triangles meeting at equal depth tie in the visibility buffer, and which one a pixel keeps varies between launches of one exe (one pixel per capture in OP6.4's launches). | Make the Reyes visibility tie-break deterministic (D29), then drop the rule. | OP6.4 |
| W21 | A program's raster key (OP6.5) moves a row's clusters through the row record's `forwardBuckets`, the entry forward and coverage buckets use (`BrMaterialProgramTable::CommitKeyBuckets`, `SetRowRasterKeys`; `clodHostMaterial.hlsli` `ClodHostRasterBucket`): the mesh's own record keeps the material's bucket, and Reyes patches keep it. The key applies to rows whose program neither blends, displaces nor has programmable coverage, and whose material neither blends nor displaces. | The record's bucket is interned per drawing mesh and material when the mesh registers (`ComposeRuntimeRasterFlags`), before a program binds, and a row's program can change after. A blended material draws in the transparent phases, which the bucket does not choose (D26). | The record's bucket composed from the bound program's key when the program binds (re-interning the mesh records of the row), so no remap entry is needed; with D26, the phases too. | OP6.5 |
| W24 | Forward and AVBOIT shading, coverage buckets and contributor programs do not compose (`ForwardDefinesFromBin`, `CoverageDefinesFromBin` and `RegisterContributorProgram` strip the overlay defines): an opted-in instance drawn in a transparent phase, or its coverage, shows the program alone. | The blend sources of OP7 (terrain, decals) apply to opaque surfaces; composing a transparent surface over a field source has no use yet and would add the overlay dispatch to every forward pipeline. | Compose in the forward kernels when a transparent program opts in (a defined use first). | OP7.1 |
| W25 | Contributors (grass, hair) do not compose: their programs are registered without the overlay defines, and the grass inline block has no overlay record. | Contributors evaluate through their own storage (inline blocks, the hair session's files); a grass blade into terrain is a contributor-side policy, not an overlay. | Overlay records for contributors when a contributor needs a source (grass into terrain, OP9). | OP7.1 |
| W28 | A custom surface node's declared shape (`SurfaceShape`) may only be one Slab closure, with or without a glint (OP7.2); any other shape is refused with a diagnostic and the material renders as its proxy. | The compiler, the fit's reference and the generated binding treat a node's surface as one leaf, as they do a field surface; terrain, the first user, needs exactly that. Several closures need the leaf to become a Mix cluster in the shape count, the reference and the binding. | Shapes of several closures (a Mix of declared closures, then covers) when a user needs one. | OP7.2 |
| W30 | `materials_gate.py` `check_blend` judges the raster `custom-surface` scenario's `w1` against `ground` (the Mix at weight 1 against the custom node alone) with the deferred profile's tile terms (`tile_mean`, `tile_p95`, `tile_max`) widened by that launch's history noise, measured as `w0` against `none` (equal surfaces). The blend scenarios keep the profile (only `mean_ratio` widened, as before). | The steps rebind the sphere between programs, and the raster HDR of two steps differs by their temporal history across the frame, not by the surface: in OP7.2's runs `w0` against `none` measured tile_max 0.032-0.042 with byte-identical surface planes, over the profile's 0.033, while `w1` against `ground` had identical surface planes and tile_mean 0.0011 (profile 0.00083). Path traced, the same pair is within 1e-4. | Captures whose history does not depend on the steps before (a history reset per capture, or the deterministic capture settling the history), then drop the widening. | OP7.2 |
| W31 | The terrain program's binding asks for three host behaviours no content program has (`MaterialProgramBinding::reyesGeometry`, `hostRayHits`, `hostEvaluationDebug`; `MaterialManager.cpp` sets them for the terrain graph): its Reyes geometry variant is made though it has no displacement slice, and the Reyes fetch (`materials_program_pixel.hlsli`) displaces a patch whose row has no program displacement through the fixed terrain displacement, which reads the material row (`MaterialInfo`: `geometricDisplacementEnabled`, `heightUvSetIndex`); its rows get no ray hit bin, so reflection hits keep the terrain hit shading (`TERRAIN_SECONDARY_HITS`) and the path tracer its terrain hit groups, though the ray hit variant is built; and its bins take the evaluation's debug dimensions (`kMaterialProgramHostDebugViews`, `kMaterialProgramHostRvtTelemetry`), whose defines only the terrain node reads. | OP7.2 makes terrain a program for primary visibility only (OD28); displacement, ray hits and the path tracer move in OP7.3, and the debug views are BasicRenderer's terrain and RVT views, which no program language expresses. | **Narrowed in OP7.3:** `reyesGeometry` and `hostRayHits` are gone (terrain displaces through its program's displacement slice and its ray hits take the program's bins; the fixed terrain displacement, the terrain hit shading and the path tracer's terrain hit groups are deleted). `hostEvaluationDebug` stays: the debug dimension becomes OP0's debug program variant (taps) when programs get one. | OP7.2 |
| W33 | A displacement slice that reads no UV set publishes UV set 0 in the row record's displacement entry (`BrMaterialPrograms.cpp`), and `materials::DisplacementCase` accepts a slice reading zero or one set. | The terrain's displacement reads a world position, no UV; CLod's Reyes patches carry one UV set per displacing material and dice in it. | Let a displacing material declare that it needs no UV set, so the patch carries none (a CLod interface change: the patch UV becomes optional). | OP7.3 |
| W34 | The gate judges the terrain fixture with rules of its own (`materials_gate.py` `HIGHLIGHT`, `SURFACES_REPORTED`): lit captures by the mean relative difference with each pixel clamped to 8x the frame's mean (limit 2%), the path traced capture by the share of tiles beyond the tile rule (limit 0.1%), and `terrain-displacement`'s surface planes and identity words are reported, not judged. | The fixture's polished sphere mirrors the sun into a few pixels of several thousand times the frame's mean, which move between launches of one build and swamp a mean; and the displaced terrain's heights come from whichever RVT height pages are resident at the captured frame, which differs between launches (two launches of one exe differ in depth and normal). | Give the fixture a deterministic capture: a sun the sphere does not mirror into the camera (or a rougher sphere), and a displacement capture that waits for the height pages of its footprint (the RVT has no "settled" signal a scenario can wait on). Then drop both sets. | OP7.3 |
| W35 | SaveLab image checks (`materials_gate.py` `check_savelab_capture`, poses `terrain`, `terrain-pt`, `terrain-rays`): a post launch's `frame.capture` is compared, target by target, with the reference's first capture and may differ by 1.5x what the reference's two captures differ by (floors 0.2% of pixels, 1% mean). An 8-bit target (base colour, specular-ao) is judged by its mean difference only, its share of differing pixels reported: texture and RVT residency move 1-7% of its pixels by a step or two between launches of one build (OP7.3: base colour mean difference 0.04-0.05% of its level). A pre launch whose host cannot capture (`frame.capture` named a resource the graph no longer held, fixed in OP7.3) warns instead of failing. In OP7.3 the reference captures are the stage's own post launches (the gate run's two post launches, copied to `reference/current/savelab-<pose>-captures/a` and `b`): its SaveLab images are checked for agreement between launches and by eye, not against the stage's start. (`--update-captures` also writes a pose's counts and pass timings, `savelab-<pose>-start.json`, which stand in for pre launches in a run that has none.) | No host before OP7.3 could capture, so there is no SaveLab image from before the change. | From OP7.4 the pre bundle captures: take `--sides pre,pre --update-captures` at the stage's start, then judge post against it; the rule's factor should become a measured noise table like the demo's `RULES`. **Accepted by the owner 2026-12-14:** 8-bit targets (base colour, specular-ao) are judged by their mean difference (plan §13). OP7.4 took its references at its start from the pre bundle, as above. | OP7.3 |
| W36 | The program host keeps a "point patch" in statics (`materials_program_host.hlsli`: three corner positions, their stable derivatives, the corner being evaluated), set by the displacing passes around a patch's three corner evaluations (`ClodProgramBeginPatch`/`PatchCorner`/`EndPatch`); the terrain height node reads it and samples the three corners together at corner 0. | A patch's three heights must come from one RVT level or the patch cracks; a program's displacement slice is evaluated a point at a time and the language has no notion of the neighbours of a point. | A footprint for point evaluation in the slice contract (a displacement slice receives its patch, or a level of detail chosen by the caller), so a custom node needs no side channel. | OP7.3 |
| W42 | `check_blend` widens the raster tile terms by the launch's history noise (`w0` against `none`) for every blend scenario, not only `custom-surface` (W30). | Since OP7.4 an opted-in row moves to its program's compose variant, so every scenario's steps rebind the sphere between programs, and the raster history moves the tiles as W30 measured (`blend` `w1` against `ground`: tile_max 0.054 over the profile's 0.033 with byte-identical surface planes). | As W30. | OP7.4 |
| W44 | The terrain source's base surface is a height lattice the host gives per region (`TerrainRegionDesc::surfaceHeightStart`, packed before the region's weights; `TerrainRegionInfo::surfaceHeightWord`, `TerrainSampleSurfaceHeight`). `demo.terrain` supplies it; SARP's regions supply none, so the source composes nothing over SARP terrain. | The terrain module keeps no base heights on the GPU: its geometry is CLod's meshes, and the RVT holds layer heights, not the surface's. | The terrain module keeps its base heightfield (SARP's LAND heights) as a sampling resource, from the same data its meshes are built from, when OD31 opens SARP blending. | OP7.4 |
| W46 | The terrain source samples the terrain's surface where the mesh hides it, through the RVT's resident pages: those pages get no feedback (the terrain there is occluded), so a composed pixel reads the coarsest resident level and, path traced, shows its texels as blocks on a wide band. | The RVT's feedback comes from the terrain's own visible pixels; the source runs in the mesh's program. | The source's samples write RVT feedback (or take the direct evaluation where the RVT is coarser than the pixel's footprint). | OP7.4 |
| W47 | `check_terrain_blend` compares raster with path tracing by where raster composes (the tiles whose base colour the step moves, `TERRAIN_BLEND_SURFACE_CHANGE` 0.03) against where the traced image changes, not image against image. | Raster has no indirect light: the spheres' parts in their own shadow are black in raster and lit by the terrain's bounce in path tracing, so the same composition changes different tiles' luminance (image against image IoU 0.73-0.75; raster surface against traced image 0.83-0.86). | A raster mode with indirect light in the fixture (stochastic with GI), or a path traced surface capture (the hit's base colour) to compare like with like. | OP7.4 |
| W51 | Reyes patches, voxels and SARP grass receive no decal (the host's `MaterialsHostResolveLayerPixel` skips them), and domain pixels (a contributor's own BSDF: hair) are not composed. Rays and the path tracer do not show decals. | A layer's program evaluates at the pixel through the host's fetch, which needs the program's Reyes and voxel geometry variants that layers do not compile; grass is an external visibility key. Decals are primary visibility only (OD32). | Layer variants for Reyes and voxel geometry; grass through its contributor's fetch. | OP7.5 **OP7.6a:** the decal part closes by removal (Materials_Decal_Review.md). The same limit for overlay sources (Reyes patches, voxels, SARP grass and ray hits do not compose) is W60 and W63. |
| W52 | The compose pass refits only stored shapes it has a plan for: per live program, the plans for its high-preset stored shape under MixOver and LayerOver (`ProgramComposePlans`, found by the shape's key). A pixel whose stored shape has no plan composes only when the composed form is within the high budget as it is; otherwise it keeps its surface and shows no decal (a pixel stored as its simple projection, a program whose closures a weight pruned, a shape whose plan needs more than 3 sinks). | Plans are built on the CPU from the programs' fits, as data; a GPU planner for arbitrary shapes is the fit's search, which the kernels do not run. | Plans per stored shape the fit can produce (each pruning of a program's shape), or the GPU fit's merge order generalised so a plan is not needed. | OP7.5 **OP7.6a:** moves with the compose pass to overlay sources (the terrain's): a stored shape without a plan for the source keeps its surface. |
| W56 | A composed pixel keeps the stored surface's folded emission times (1 - w) under both operators: the decal slab is taken as opaque, so a LayerOver decal hides the emission beneath it like a MixOver one. | Storage folds emission at the root (N8); the stored surface no longer says which closure emitted, so the cover's transmission cannot be applied to it. | Emission kept per closure in the record (a layout change), attenuated by the cover's transmittance. | OP7.5 **OP7.6a:** moves with the compose pass to overlay sources: a composed pixel keeps the stored emission times (1 - w) under both operators. |
| W57 | The compose pass costs 1.44 ms (deferred; 1.45 stochastic) where the decal covers the whole view (the `decals` cost case: the coverage card close up, a 2 m box around it), about twice `EvaluateMaterialGroupsPass` (0.74 ms) on the same pixels. A pixel needing no plan composes on the canonical tree in registers (`MaterialsComposeTree`); a pixel whose shape needs a plan runs the form path (`MaterialsComposeOverlay`, `MaterialsFitApplyOp` with node ids from the table, so its arrays are in local memory), which shares the shader and so sets its register count. The first version composed every pixel on the form: 11.5 ms. | One shader for both paths keeps the pass a single dispatch until OP7.6 gives it a pixel list. | OP7.6's R2: the classification lists the planned pixels apart, and the form path runs in its own dispatch over them. | OP7.5 **OP7.6a:** moves with the compose pass to overlay sources: the form path is its own dispatch over the form list (`Stage::ComposeForm`, `ComposeFormCS`); the decal case is deleted. Terrain-blend numbers in §17's OP7.6a row (W61). |
| W59 | The path tracer composes no overlay source after OP7.6 (R3 deleted the kernel compose it ran): an opted-in object path traced shows its own surface. The demo's `blend-pt`, `blend-cs-pt` and `terrain-blend`'s path traced steps are judged equal to their none step. | The owner's answer 5 to the blend study: rays are raster's for now, the path tracer's continuation ray (R5) comes later. Composing on the hit's tree in shared code is the study's R3 note, and would need the source's plans at every hit group. | R5's path traced continuation: the hit composes its object's `Field` source through the compose pass's shared code (`MaterialsComposeTree`, the plans as data). | OP7.6a |
| W60 | Reflection hits do not compose: the hit classification builds no compose list (`Options::compose` false for it), so a reflected opted-in object shows its own surface. | The compose pass reads the primary surface targets and the overlay target; the hit records have no pixel lists of their own for it yet, and answer 5 keeps rays raster's for now. | The hit classification lists its composing hits and the compose pass runs over the hit records as over the primary ones (the study's R2 "reflection hits through it"). | OP7.6a |
| W61 | The terrain blend's over-budget pixels (`M_blend_layered`) compose in the form pass (`ComposeFormCS`, `Stage::ComposeForm`), which costs about twice the register pass and compiles in about 42 s on a cold store. | A stored tree of 3 closures plus the source's leaves no room in registers; the form pass recomputes the source and refits with the plan from local memory. | A merge in registers within the Merge bounds (compose-after-fit, the study's question 3) so over-budget pixels need no form pass; or the form pass's arrays sized per plan. Numbers: §17's OP7.6a row. | OP7.6a  Gate 2026-12-14 (OP7.6a): terrain-blend Compose 1.24 ms + ComposeForm 1.47 ms (+2.65 ms over none, against +3.2 in-kernel); the view-filling plane blend `blend` costs +1.93 ms (deferred) and +2.00 ms (stochastic) in the pass against +0.58 ms in-kernel at OP7.5. |
| W62 | While any `Field` source is registered (SaveLab: the terrain's), the classification writes compose lists (2 regions of width x height words, about 17 MB at 1080p) and the compose passes exist, though no row opts in; the field pipelines compile with the program host. | Opt-in is a row record word, read by the classification at run time, so the passes and lists exist for any row that may opt in without a graph rebuild or compile. | Lists sized from the opted rows' pixel counts (the classification's readback), and the passes skipped (an empty indirect dispatch costs little) or left out until the first opt-in. | OP7.6a |
| W63 | Field composition covers primary triangle pixels only: the host's classification marks Reyes patches, voxels and ray hits as not composing (`MaterialsHostClassifyPixel`'s compose out), so those of an opted-in object show its own surface. | The compose hook (`MaterialsHostComposeQuery`) fetches the pixel's surface through the program host's fetch of the triangle path; the Reyes and voxel fetches are not in the field pipelines. | The field pipelines compiled with the host's Reyes and voxel fetch variants, keyed as the bins' geometry variants. | OP7.6a |
| W64 | Opt-in is off by default for the terrain source: nothing composes unless an object is opted in (`Renderer::SetInstanceMaterialOverlay`). | The owner's question 2 of the blend study (opt-in or opt-out) is open; CS's default is opt-out. | R5 flips the default if the owner picks CS's look (per-object opt-out data). OP7.6b kept opt-in (W74). | OP7.6a |
| W65 | The gate's terrain blend scenarios (`terrain-blend`, `terrain-blend-animated`, `terrain-blend-cs`) are post-only, judged by `check_terrain_blend` alone, and their OP7.5 references no longer apply. | The pre side (OP7.5) composes `blend.height` (answer 4 dropped it) and composes path traced (W59), so its images and the old references differ from OP7.6 by design. | Back on both sides with new references once OP7.6's bundle is the pre side. | OP7.6a |
| W67 | `MaterialsSurfaceGpuTests.compose` holds plans with a cover move (Sink, Fold) to the fit's bound 0.11 instead of the merges' 0.02 (D46). | Sink keeps every absolute weight and dilutes the top's presence (Materials_Fit.md §4), so its plans gain average albedo by design (over_budget's MixOver +0.0627). | An energy-correct sink (renormalise the sunk closure's weight), then one bound. **Owner 2026-12-14:** the 0.11 bound accepted now (D46); the energy-correct sink waits for fit work. **OP9.1: not built; the residual stays recorded.** The compose test holds cover-move plans to 0.11 (worst still 0.0627, over_budget's fuzz MixOver at w 0.5; directional 0.075). Renormalising the sunk closure's weight alone cannot keep the energy: the sunk leaf s (weight w_s, albedo a_s) goes under a top of presence f_T = w_T / w_L, which the sink dilutes to w_T / (w_L + w_s), so the region's energy moves by f_T w_s w_L / (w_L + w_s) [A_B (1 - rho) - a_s (1 - rho_s)] (rho the top's through-and-back factor tau^2 g). An energy-correct sink keeps the top's presence (its weight raised to f_T (w_L + w_s)) and gives s the albedo a_s' = (a_s - f_T a_T) / ((1 - f_T) + f_T tau^2 g), clamped at 0 (where a_s < f_T a_T, a residual); CPU and GPU (`SlabFit.cpp` `Sink`, `surfaceFit.hlsli` `MaterialsFitSink`). It darkens a sunk overlay's own albedo, which is an owner question. **OP9.3: attempted, not landed; the 0.11 bound stays.** Two forms were built in `SlabFit.cpp`, `SlabFit.h` and `surfaceFit.hlsli` and reverted. (1) The design above (keep the top's presence, give s the compensating albedo) is not exact at the endpoint w = 1: `SlabFitTests`' overlay plan `MixOver(Layer(coat, dielectric), soil)` (sink 2,4; merge 1,2) jumps there, since the raised top presence does not vanish as the sunk leaf's weight goes to 0. (2) A continuous form (dilute the presence as now, and compensate the base gain on the sunk leaf) keeps the endpoints but does not lower `compose`'s cover-move excess (0.0654 against 0.0546-0.0627 before) and moves an interior plan (glTF `MixOver` medium at w 0.9999) by one closure. The patch is kept outside the tree for the next attempt (SARP `build/materials_gate/op93_w67_sink_attempt.patch`). An energy-correct sink needs the merge and the sink planned together (the top's presence and the base's albedo solved jointly), not a sink-local renormalisation. | OP7.6b |
| W68 | A composed complex pixel takes a new record from the pool's tail; its stored record is not reused. Record words with the plane blend (`blend`) opted: OP7.5 in-kernel +1.52M words over none (about 5.8 MB), OP7.6 +2.82M (about 10.8 MB); the pool grows to 146 MB for 102 MB of demand at the cost view. | The compose pass appends after the evaluation's records (`surfaceRecordAllocation.hlsli`). | Reuse the stored record when the composed tree fits it. | OP7.6b |
| W69 | The view-filling compose (`blend`, 2.05M composed pixels) costs 1.85 ms, about 0.9 ns a pixel; the terrain blend about 15.9 ns a composed pixel (157k pixels, 138k complex), half of it the form pass. Split by early-return probes (deferred, `blend`): list, object, record, query and weight 0.18 ms; the source's surface 0.13 ms; decode, compose, encode and store 1.54 ms (dead-code elimination hides the split inside it). | No contained fix found: the cost is the tree arithmetic and the stores, not the fetch. | Store only what changed (simple results without a record write), or compose-after-fit (fewer closures to encode). | OP7.6b |
| W70 | The terrain's depth push applies in every visibility view a depth-offset bucket draws (CLod's `PSO_DEPTH_OFFSET`), and only the primary view's linear depth is resolved back; the projected and device depth stay pushed (TAA and the upscaler's depth, AVBOIT's opaque test, hair). | CLod's raster knows no primary view; the resolve runs in BR's evaluation (`BrResolvePushedDepth`). | The offset gated per view (a view flag in `ClodViewRasterInfo`), and the projected depth resolved with the linear. | OP7.6b |
| W71 | Readers of the visibility key's depth before the evaluation see pushed terrain: VSM page marking, the classification and compose's near limit, ray-traced shadows' and reflections' origins (they read the key). The depth pyramid's phase 2 (after the evaluation) sees the resolved depth, phase 1 the pushed. | The linear depth map is resolved in the evaluation, after CLod's last copy (D-less ordering: the classification runs before `LinearDepthCopyPass2`). | Resolve in CLod's depth copy through a host hook, before the pyramid and page marking. | OP7.6b |
| W72 | The depth push is one setting (`clodRasterDepthOffset`, its near depth `clodRasterDepthOffsetNear`, default 1024; env `SARP_CLOD_RASTER_DEPTH_OFFSET`), read when a terrain row is made (`Material::SetTerrainSetIndex` sets `MaterialRasterFlagsDepthOffset` and `MATERIAL_DEPTH_OFFSET`): rows made while it is 0 are never pushed. Reyes patches, voxels and traced visibility are not pushed. | A raster bucket is keyed when the row is made; a per-source push needs a bucket per source. | The push as the terrain source's parameter, its rows rebucketed when it changes. **Owner 2026-12-14:** accepted; one global setting, off by default, until a host needs it, then the terrain source's parameter. The SaveLab push stays off; `terrain-push` is a measurement-only pose. | OP7.6b |
| W73 | `terrain-blend-cs` sets the push before `demo.terrain` and turns it off for its none and above steps (offset 0). Its first launch compiles the depth-offset bucket's raster pipelines (2 on a cold store); SaveLab's `terrain-push` pose (`SARP_CLOD_RASTER_DEPTH_OFFSET=16`) compiles the same 2, since the preprocess runs without the push. | W72; the demo has no preprocess; the preprocess does not know the push. | W72's per-source push, with the preprocess warming the pushed buckets of rows that use it. | OP7.6b |
| W74 | The per-object opt-out default (the owner's answer 2, CS's default) is not built: opt-in stays the default. | Item C's costs: a listed pixel costs about 0.12 ns in the classification and the compose's front half even where nothing composes, about 0.3-0.5 ms at SaveLab's resolution if most object pixels list, near the 3% rule before any composing; owner question. | A source-level default binding (every object composes unless its record opts out), its list limited to pixels within the near limit. **Owner 2026-12-14:** accepted; opt-in stays now, opt-out comes after a classification that lists only pixels within the near limit. | OP7.6b |
| W75 | The path tracer shows neither look: it composes nothing (W59) and traces primary rays itself, so the push changes nothing there (`terrain-blend-cs` pathtraced steps equal none). | Raster only (owner's answer 5). | The continuation ray (R5's later part). | OP7.6b |
| W76 | R4's additions cost the composing passes where something composes: the query's view direction (`materials_compose.hlsli`, a normalize per pixel), the source's normal out of every distance function, the policy distance and the lit-at test. Demo cost (pre against post, statistical profiler): `blend` Compose 1.862 to 1.983 ms deferred (+6.5%); `terrain-blend` ComposeForm 1.305 to 1.478 ms (+13%), Compose 1.248 to 1.225. With nothing composed (`blend-off`, SaveLab) nothing changed. | Information-only cost cases; the 3% rule applies where nothing opts in. | Fill the view direction only for `view_depth` records (the host's query hook sees the record), and look at the form pass's register use with the source's normal live. | OP7.6b |
| W87 | `materials_gate.py` judges D60's static-streaming error ("Static scene cut has owned groups but no selectable pages", `RUN_WIDE_KNOWN_ERRORS`) run-wide: a post launch's occurrence no pre launch of its pose logged is excused when a pre launch of any pose in the run logged the same normalised message and the post side's rate (launches logging it over launches) is at most 2x the pre side's; post-only or a higher rate fails. Every occurrence is reported on a `savelab errors D60` line. Since OP8.3 D60's other message, "Static scene publication remains in flight", is judged by the same rule (`RUN_WIDE_KNOWN_ERRORS` "D60 publication": a pre launch of the run logged it, post rate at most 2x pre's); the launch's captures, counts and picks are judged by their own checks, so a capture mismatch still fails. Every other error keeps the per-pose rule. | Owner instruction 2026-12-15: D60 is static streaming state, not materials, and appears in some launches of either side, so a per-pose rule fails stages on chance. | Fix D60, then drop the rule (empty `RUN_WIDE_KNOWN_ERRORS`). | OP8.2, OP8.3 |
| W89 | The provider resources a pass declares are the union over the programs the run has written (`ProgramSourceStore::Resources()`, seeded from the preprocess's `resource_set.txt`), monotonic, not the programs live in the pass's dispatch this frame. A growth (a newly written program with a new set) raises the requested revision; the frame update rebuilds the graph once (`RendererFrameUpdate`, "material provider resources") and refreshes CLod's displacement interface; programs and displacement dispatches whose sets the attached graph lacks are held (`Program::held`, `BrDisplacementVariant`) until it is attached. A program written before CLod's first interface registration is covered only through the archive seed. | Declarations are graph structure: a per-frame live set would rebuild the graph as rows come and go. The union changes once per new set. | Declare per dispatch from the live rows once ORG can rebind a pass's optional resources without a rebuild. | OP8.2 |
| W92 | CLod's named attribute sets keep the UV-set names in its API and cache (`UvSetData`, `uvSets`, `uvBits`, `CLodPageDecoder` "UV set"): a set gains `components` (1 or 2) and `weight` (its simplification weight, 0: the default), and the component count goes in `uvBits` bits 16+ only when it is not 2, so every cache written before reads the same. | A rename touches every CLod consumer and the converter fingerprint's files, which turns every warm run cold, for names only. | Rename to attribute sets with the next change that bumps the CLod cache layout anyway. | OP8.3 |
| W93 | The glTF importer reads a named attribute (an accessor whose name starts with `_`, the glTF custom-attribute rule; `_example.mask` is the stream `example.mask`) of 1 or 2 float components, and only on a primitive that also has `TEXCOORD_0` (`GlTFGeometryExtractor.cpp`). USD (OP9.6b): a float primvar a material network reads (`geompropvalue`, `UsdPrimvarReader_float`) is a one-component set, not flipped, after the texture sets and `st` (`USDGeometryExtractor.cpp`, `BuildMaterialUvSetDescriptors`); a two-component read of a texture set is that set's `texcoord` (`BindNetworkUvSets`). NIF imports no named streams. | The named sets follow UV set 0 in CLod's set list, which the clustering treats as the primary set. | Allow a named set without UV set 0 once CLod's set list does not assume set 0 is the texture set; (USD primvars: done in OP9.6b.) | OP8.3 |
| W94 | A resource view's addressing is generated for `world-planar` and `uv` only (`MaterialHlsl.cpp` `ViewRead`, `materialProviderView.hlsli`); `screen` and `instance` parse (`ParseViewAddressing`) and the generator reports an error for a program reading such a view. | No provider of those addressings exists; their coordinates (the pixel, the instance row) differ per host and are not host inputs yet. | Generate them with the first provider that needs one. | OP8.3 |
| W95 | Only the demo registers the example module (`BR_DEMO_EXAMPLE_PROVIDERS` `startup` or `late`, `src/Integrations/ExampleProviders`): two recipe extensions, the wetness pass in the visibility epoch and the exports (no pass) in every frame graph (`kNoFrameEpoch`, which `PipelineRecipe::AddExtension` now accepts), both kept in path-traced recipes (`KeepExtensionWhenPathTraced`; `MakePathTracedRecipe` drops every other extension, as before). SARP does not link the module. | The module is a fixture proving the provider shapes in-tree; a module whose exports another epoch reads has no single-extension form (an extension's passes and resources share its epochs). | An ORG extension option for resources visible to later epochs' graphs, if a second module needs it. | OP8.3 |
| W98 | The provider defaults debug view (`MATERIALS_DEBUG_VIEW_PROVIDER_DEFAULTS`, BasicRenderer output type 80) is shown by program bins only, in their debug variant (`kMaterialProgramHostDebugViews`, which a program noting its defaults now takes like terrain: `GeneratedProgram::notesDefaults`). Ray hits, the path tracer, forward/AVBOIT buckets and contributors compile the notes out (the macro is empty there). A program noting its defaults also gets the terrain's RVT telemetry dimension (harmless defines, three debug variants per geometry in the preprocess). Unbound geometry streams (`geomprop`, `BindingState::Deferred`) and host values are not noted. | The view is a debug aid for OP8.3's missing cases; the bins are where primary-visibility pixels are evaluated, and the debug dimension already existed there. Noting unbound streams would give every content program reading a vertex attribute debug variants. | Becomes OP0's debug program variant (taps) when programs get one (W31), which can carry the notes to every host. | OP8.4 |
| W99 | The example contributor (`Plugins/ExampleContributor`) is raster only: its pass writes the surface of primary-visibility pixels (ray-sphere per pixel against the scene depth), its extension is not kept in path-traced recipes and it has no ray hits, so `contributor-coat` runs deferred and stochastic, not path traced. Only the demo registers it (`BR_DEMO_EXAMPLE_CONTRIBUTOR=1`). | A contributor's surfaces are its own geometry's; giving the example ray hits would mean a hit group of its own, which the module API does not need to prove the record write. | A contributor with ray hits (hair's strands, when traced) proves the record write in a hit; the example gets one if the module API grows a hit-side write. | OP8.4 |
| W100 | `SlabSurfaceTests`' fuzz lobe check (the lobe's integral against its albedo) allows max(1% of the albedo, 6e-4) instead of 1% with a floor of 1e-2 of albedo. | The reciprocal sheen's albedo A (OP9.1) is linear between the fuzz table's 32 mu nodes, while the lobe's reverse half reads R and the LTC at any mu_l: 5.2e-4 at fuzz roughness 0.2, mu 0.25 (A 0.038, falling steeply), 1.4% of it. | A finer mu axis for A (a table of its own), or A at the lookup's mu from the lobes the lookup reads. | OP9.1 |
| W101 | `SlabKindGenericTests` bounds `SlabSurfaceModel::DirectionalAlbedo`'s closed form against the layered BSDF's integral at 0.05 (worst 0.041). | The closed form averages a cover's transfer over nine directions per lobe, which the Fuzz cover's grazing reflectance defeats; nothing in the renderer reads it. | A transfer the closed form resolves (more directions, or the cover's own average transfer). | OP9.1 |
| W105 | While a coverage dispatch exists, CLod's raster interface and its ray hits declare the whole provider resource union (W89's), not the sets the coverage programs read. A change to the dispatch, or growth of the union, rebuilds the graph once (`RefreshBrCLodRasterInterface`). With no coverage dispatch nothing changes: SaveLab's coverage set is empty. | Declarations are graph structure (W89's reason); the union is the set the evaluation passes already declare. | Declare per dispatch from its programs' sets, with W89's exit. | OP9.2 |
| W106 | `demo.splats`' textures are pipeline textures, not material textures (`isParticipatingMaterialTexture` false, `BrDemoSplats.cpp`): they have streaming id 0, so no scenario streams a texture reached through a handle from data. The per-texture feedback for data handles (`materials_program_host.hlsli` `MaterialsHostSampleRole`, the `MATERIALS_ROLE_DATA` branch: `RecordTextureStreamingFeedback` with the handle's streaming id) compiles in the full host and is exercised only with id 0, which records nothing. The point-only and raster-sample hosts (displacement points, coverage) record none, as the kernel's footprints for role textures are not reported there either. | A material texture is owned by the material texture registry and its streaming; the demo's list is host data with no material. Its textures load whole. | A host list whose records hold streamed material textures (the land function, OP9.4, or SARP's in OP11), with a scenario that checks their residency moves with the feedback. | OP9.2 |
| W107 | `BrDemoSplats` reads its textures' readiness from the textures (`ReadyImage`: a published image), not from `br::textures::LoadTexture`'s callback, which never fires for them (D69). | D69 is outside OP9.2's scope (texture streaming); the demo needs readiness only to report it (`demo.splats` returns `uploaded_textures_ready`). | Use the callback once D69 is fixed. | OP9.2 |
| W111 | Two GPU-against-CPU bounds are loosened for the Kulla-Conty compensation lobe: `SlabSurfaceGpuTests` evaluate 1e-5 to 5e-5 (measured 1.83e-5, a smooth metal at a grazing view) and `SlabComposeGpuTests` BSDF 1.5e-2 to 4e-2 (measured 0.021, varnished metal at 80/80 degrees). | The lobe divides (1 - E(l)) (1 - E(v)) by 1 - E_avg; at low roughness all three are small differences read from tables, so the f32 table interpolation (64 mu nodes, linear) is a larger share of the result than it was of Turquin's factor. The GPU tables store each node's exact complement only through (1 - a) - b at the node; between nodes it is interpolated. | Workaround (OP9.3b): the two bounds raised, with comments at each. Exit: a 1 - E table on a grazing-dense mu axis (and a finer roughness axis near 0) baked by SlabCore's table build, then the old bounds. | OP9.3b |
| W112 | The graph form (`M_terrain_land`) has no terrain or RVT debug views: they are written by the custom node (`BrTerrainNodeSurface`'s `BrTerrainWriteSurfaceDebugPixel`, under the host's debug hook), which the graph form does not run. CLod's normal spread and the Reyes RVT normal blend are applied per layer and to the RVT's values before the merge (`BrTerrainLandAdjust`), which is close to, not equal to, the custom node's adjustment of the blended surface. | The debug views need the whole terrain surface in one place, which only the custom node has. | A debug hook on programs (the materials debug views over the generated surface), with W31. | OP9.4 |
| W113 | The RVT's host bake compiles the land program for one row: terrain set 0 and the geometric displacement's sample flags, inline in the bake pipeline (`BrTerrainRvtBake`). BasicRenderer has one active terrain set, so this is every row it has. | The bake pipeline is the terrain module's and compiles once per graph build; a block per set would need the bake to read rows from the material table by set. | Read the set's row from the program table in the bake (a host input) when a host has several sets. | OP9.4 |
| W114 | The graph form's glint coordinate (`terrain_glint_texcoord`) and its footprint come from the world position's gradients through the graph (the closure's glint coordinate and its gradients as the generated program passes them), not the custom node's tangent-plane footprint (`TerrainSetSurfaceGlint`): the glints' filter width differs slightly at grazing angles. | The graph cannot reach the tangent-plane gradients the custom node computes from the camera. | A host input for the tangent-plane gradients, or accept it. | OP9.4 |
| W115 | The terrain's overlay source (`terrain-blend*`, `terrain_overlay_source.hlsli`) composes the module's evaluation (`TerrainEvaluateSurface`) in both forms: meshes blended into a land-form terrain take the custom form's surface. | The overlay source is a provider function, not a program; its surface is the custom form's by construction. The two agree within the demo's RULES (OP9.4's `terrain-blend*` in the land form). | Compose an overlay source from a program's surface slice when one is registered (OP7's source API). | OP9.4 |
| W117 | MaterialX's PugiXML is compiled with its namespace renamed (`Plugins/Materials/cmake/MaterialX.cmake`: `pugi=MaterialX_pugi` on `MaterialXFormat`): the renderer library links `ORGMaterialsMtlx` since OP9.4, and a binary that also links vcpkg's pugixml (assimp's; `CLodCacheTool`, the host) had duplicate `pugi::` symbols. | MaterialX compiles its own PugiXML release into `MaterialXFormat` and uses it only inside `XmlIo.cpp`. | Build MaterialX against the vcpkg PugiXML when their releases agree. | OP9.4 |
| W118 | The terrain form is chosen by an environment variable read once by BasicRenderer (`BR_TERRAIN_FORM`: custom, the default, or land; `BR_TERRAIN_HOST_BAKE=0` keeps the module's bake under the land form), not a renderer setting or a terrain module option. | The module ships both documents and loads neither (Q1); choosing one is the host's. A setting would need the terrain programs rebound and the RVT rebuilt on change. | **Kept in CS4:** no user needs a run-time switch yet, and since CS4 the preprocess compiles the land form's RVT bake variant, so the environment choice no longer costs a compile at the first land-form launch. The fix stands as written. A renderer setting that rebinds the terrain rows and rebuilds the graph, when a user needs to switch at run time. | OP9.4 |
| W119 | The terrain module's `TerrainEvaluateSurface` (`terrainCommon.hlsli`, the custom-node form and the module's own bake) keeps its own body, a copy of the code `TerrainTrySampleRvtSurface`, `TerrainBuildLayerContext` and `TerrainSampleLayer` factor out for the graph form's layer nodes; the two are kept in step by hand. | Built on the helpers, `EvaluateMaterialGroupsPass` at SaveLab's terrain pose went from 1.23 to 1.47 ms (+19%; census +12%, terrain-grass +17%), with the generated program text unchanged; with the single body back, 1.258 ms against pre 1.232 (OP9.4, runs 20261215_192401 and the A/B after it). DXC's code for the layer loop over the context struct (about 40 words, passed by value) is the likely cause; it was not taken further. | **Kept in CS5, attempted again:** the per-layer body as one function taking the context as scalars (`TerrainSampleLayerAt`, `TerrainSampleLayer` a wrapper over it), `TerrainEvaluateSurface` built on `TerrainTrySampleRvtSurface`, `TerrainBuildLayerContext` and that function. Interleaved SaveLab A/B (run 20261217_155840, pre, post, pre, post, 0 compiled): `EvaluateMaterialGroupsPass` census 1.055 and 1.110 ms pre, 1.245 and 1.283 post (+12.1%), terrain 1.328 and 1.329 pre, 1.570 and 1.605 post (+18.2%): the same cost as OP9.4's struct form, so the struct is not the cause; the cost follows the layer loop calling one shared per-layer body. The 117 recompiles it caused in the demo preprocess took 1,641 s (no baseline for that many terrain compiles). Reverted. The duplication is still two copies kept in step by hand. One body, once the helpers compile as well (or the context is passed as scalars). The graph form's layer nodes pay the same code (LS6's numbers include it). | OP9.4 |
| W120 | The land form's RVT bake (`terrain_rvt_bake.hlsli` `TerrainHostBakeSurface`) stores albedo and metallic recovered from the merged slab's diffuse albedo and F0 by their luminances (`D = A (1 - m)`, `F0 = lerp(0.04, A, m)`); where F0's luminance comes out at or below 0.04 the metallic is 0. Small metallics on dark layers are lost: SaveLab's terrain pose has the record's metallic-workflow identity flag (bit 8) clear on about half of its terrain pixels in the land form, set in the custom form. | The RVT's layout is the module's (albedo, normal, roughness, metallic, occlusion); the slab has no metallic. | Store the slab's F0 (or a metallic the fold carries as a parameter) in the RVT, if the land form's bake is kept. | OP9.4 |
| W125 | `ANISOTROPY`'s tangent direction is stored in its extension payload (world space, a 32-bit octahedral code), not in the record's basis table as §11.5 OP9.5 planned. | The extension unit had room and the basis table holds normals only; a tangent there needs a layout change. | The basis table carries a tangent (with the normal's sharing) when a second Frame kind or shared tangents need it. | OP9.5b |
| W131 | The `gltf-extensions` checks judge tiles, not pixels: a weight-0 sphere by its mean luminance within 1% and its 16-pixel tiles' mean absolute difference within 2%; raster against path traced by each sphere's change against the base row's, with each mode's noise (the spread of the rows that render as the base) added to the blend tolerance, a sweep row's changes taken against its own weight-0 sphere, and the texture rows (unlit, texture transform, procedurals) by their ratios over the row's mean; the spheres from raster's depth; path traced `emissive_strength` at weight 0 recorded, not judged. | Raster's stochastic lighting differs per pixel between two steps of one launch where nothing changed (1.7% per pixel on a sphere, 0.25% per tile, a 0.1-0.2% offset per step); the row's emitters light its weight-0 sphere in path tracing (+1.1%); a texture row's change against the lit base holds each mode's lighting of the base (raster's spheres are 17% darker than path traced's). | Deterministic stochastic lighting between steps (the DT row's SaveLab part); a scene per emissive sphere. | OP9.5c Re-measured in OP9.5d with the prefiltered environment no longer clamped at 1: the base row's spheres are 26-28% darker raster than path traced under the sky and sun (0.70 before), and the sphere with no specular (`specular` at 0) as dark (0.735), so the gap is the indirect light raster has none of (the floor's bounce; direct light alone raster is 0.46-0.55 of path traced), not the environment's terms. |
| W133 | The `gltf-extensions` sheen row's raster against path traced bound has an allowance of 0.10 on top of the blend bound (`GLTF_ROW_ALLOWANCE`). | The sheen's split sum (8 filtered importance samples of the prefiltered environment) is an approximation `TestIblSplitSum` records (sheens alone 21% off under a sun lobe, 7% under a gradient); its sweep measured 0.116-0.122 under the sky and sun, direct light alone 0.061, inside the blend bound. The magnitudes: +4.5% raster against +3.0% path traced at colour 1. OP10.3 tried Q12's single LTC-guided lookup (one probe read at the LTC's mean direction, its lod from the lobe's pdf there): sheens alone under the sky gradient erred 0.178 against the 8 taps' 0.071 (`TestIblSplitSum`, bound 0.08), for any lod scale 0.5-1.5 and with a bend toward the normal; not adopted. | A sheen IBL nearer the integral (more taps, or a fitted table of its environment response); a single lookup is not enough. | OP9.5d |
| W136 | `fold`'s `M_fold_argmax` raster against path traced tolerance is 0.07, not the blend tolerance 0.05 (`FOLD_TOLERANCE`). | Its floor glints under the environment's sun. OP10.3 gave image-based light a glint term (Q12 (b), `FormSurfaceGlintImageFactor` in `formSurface.hlsli`): four stratified visible-normal taps of the smooth lobe, each a probe read at its pdf's footprint, weighted by the Distribution extension's factor (the path tracer's own estimator, deterministic). It does not move this check: 0.0525 with it on (run 20261217_232835) and 0.0523-0.0524 off (run 20261218_002536; 0.056-0.057 is the upscaled measure, reported), so the floor's tiles are not what the term changes; its effect shows in `glint-ibl` below. It is off by default for its cost (W175), and the tolerance stays. Q12 (a), Kneiphof and Klein 2025's counting, does not fit our NDF: its facets are explicit only in a 4x4 cell neighbourhood of a query, so counting those in a solid angle is not constant time. `glint-ibl` (disc environment alone): raster's sparse sphere sparkles 0.163 over metal_r40 against path tracing's 0.310, the coated one 0.151 against 0.174 (`check_glint_ibl`, at least 0.25 of path tracing's; judged with `--judge-glint-ibl`). | A glint image-based term cheap enough to be on (W175); then 0.05. | OP9.5d |
| W138 | A USD material with a displacement keeps the description path (`ReadMaterialNetwork` refuses it with this row's name): UsdPreviewSurface's `displacement` connected or nonzero, or a connected displacement output. | Displacement (object Reyes, the displaced CLod build) is driven by the description's height map and scale, which a network's program does not state. | Build displacement from a network's displacement shader once programs carry displacement for imported content. OP11.4b (2026-12-20): not taken; W280 was settled without it (a BRNifly height is parallax, the engine's look, not geometric displacement), so no Skyrim content needs a network displacement. Exit unchanged, for a USD stage that imports displaced networks. | OP9.6b |
| W140 | The `usd-materials` raster against path traced check takes a per-row allowance on top of the blend bound (`USD_ROW_ALLOWANCE` in `scripts/materials_gate.py`): `preview` 0.04, `openpbr` 0.03, `network` 0.05. Since CS3c, on the pre-upscale image, `openpbr` 0.06: its gold metal reads 11% bright against the base row because raster's base sphere has no floor bounce (CS3d; err 0.103 against bound 0.111 in 6 of 6 launches). Since OP10.2, `optical` 0.06: its F82 gold is 1.38 of the base against path tracing's 1.51 (W140's metal gap), the anisotropic metals and the coat within 0.04; err 0.078 against bound 0.111 (0.051 without it; run 20261217_212212). | Measured (OP9.6b, run 20261216_041957): raster lights a coat 8-10% below path tracing (D83's cause), a gold metal 7% and the specular workflow 9%, and `network`'s two-tile checker 9% (its lower half is lit by the floor's bounce in path tracing alone; its 4- and 8-tile spheres are within 0.04). The `openpbr` row measures the same on the description path in the pre exe (per-sphere ratios equal to 0.01, err 0.069), so the gap is the lighting's, not the import's. Errors 0.076-0.080 (`preview`, its specular-workflow sphere; three launches), 0.069-0.070 and 0.081 against bounds 0.091, 0.081 and 0.101. | Retire with D83 and a bounce term in raster, or judge per sphere against a lighting-only twin. | OP9.6b |
| W146 | The demo's preprocess (`BasicRenderer.exe --preprocess`) takes scene content (the glTF and USD fixtures) from known usage, not by importing the scenes: a launch records each program it registers, with its source graph, as a usage file (`MaterialsPrograms/usage/u_<identity>.bin`), and the next preprocess compiles them. A scene no launch of this build has loaded compiles its changed programs at its first launch. The `.mtlx` documents (`--preprocess-documents`) are read directly. | Importing a scene offline means the importer without a device (textures, the scene cache's descriptions to graphs); known usage covers the gate's scenes after one launch, and a program the store already holds compiles nothing. | The preprocess reads the scene caches' material sources (glTF scene cache v7, USD manifest v13) and lowers them as SARP's does its payloads. Accepted by the owner for now (OP9.7b, 2026-12-16): open. | OP9.7 |
| W147 | The demo registers the example providers' shader prefix and the example surface contributor's shaders in every launch and in its preprocess, and their libraries and pass only when switched on (`BR_DEMO_EXAMPLE_PROVIDERS`, `BR_DEMO_EXAMPLE_CONTRIBUTOR`). A shader's store key covers the whole prefix table, so before this a launch with either switch re-keyed every shader, and one preprocess could not serve both. The change re-keyed every demo shader once. | One prefix table for every demo configuration. | The store key covers only the prefixes a shader's includes resolve through (ORG `ShaderStore`). Deferred by the owner as ORG work (OP9.7b, 2026-12-16): open. | OP9.7 |
| W154 | `check_kind_mix`'s brush row counts a raster pixel brushed only when the pixel step moves its luminance by more than 0.4 of its own (`KIND_MIX_BRUSH_RASTER_CHANGE`), path tracing's at 0.1. | Raster's frame noise (history and the stochastic lights) moves about 10k pixels of the band at amplitude 0 (where the image must equal none) at 0.1, 400-600 at 0.4; path tracing's moves 0-1. The share plateaus at 0.4-0.5 (87-92%). | A raster A/A pair (or the amplitude 0 step) subtracted per pixel, or a raster without frame noise for captures. | OP9.8 |
| W157 | The thin film's diffuse complement comes from the baked (averaged) F0, not the per-direction film albedo (the film's bound is 3%, not 1%). OP10.1 closed the rest of this row: path tracing samples a Frame extension's anisotropic lobe from its visible normals (`LobeAlphas`), and image-based light filters the film's factor over the lobe (`ImageFactor`). | The extension interfaces give a factor, an image factor and a bake; the diffuse takes the baked closure. | The film's directional albedo for the diffuse complement (a per-direction table or the image factor at the light's l . h). | CS2 |
| W158 | Per-slot `KHR_texture_transform` (CS2) reaches the graph only: the proxy row (`GltfProxyArguments`, `MaterialData`'s UV transform), the description coverage row and the micromap bake carry the first transform group's (base colour's when present). | `br_openpbr_surface` and `MaterialData` carry one affine map. | Coverage rows from the program (they are, for a program-bound row); drop the proxy's transform with the description path. | CS2 |
| W159 | A network's two-channel normal reconstruction (CS2) covers unsigned two-channel files only (DDS BC5, R8G8 UNORM): signed ones (BC5_SNORM) and grey-alpha PNGs read as authored. | The header names the format; signed data and grey-alpha need other decodes, and no content uses them. | Their decodes when content needs them. | CS2 |
| W160 | A description's coverage reads base colour alpha and opacity on one UV set (`DescriptionCoverageUvSet`: base colour's, else opacity's); a description whose two textures name different sets reads opacity on the base colour's. | `PerMaterialCoverageCB` carries one UV set for its reads. | A set per read, or the program's row (which carries each read's). | CS2 |
| W161 | `UsdTextureReadsSrgb`'s `auto` falls back to the texture's `rgb` output (the rule before CS2) when the image header is not read: KTX2, a DDS FourCC float, an unresolved path. | `ImageHeader.cpp` reads PNG, JPEG, TGA, BMP, DDS, EXR and HDR. | Read the remaining formats' headers. | CS2 |
| W162 | The repeated-name check (CS2: a name repeated among one element's children fails the read) scans the document's text with its own small tokenizer (comments, processing instructions, quoted attributes), not an XML parser: CDATA and entity-encoded names are not understood. | MaterialX drops the duplicate before its tree can be inspected; its parser (pugixml) is not exported. | MaterialX reporting duplicates, or a parser the module links. | CS2 |
| W163 | A shaders-only preprocess checks the list of mod folders and the load order, not the files inside the folders: a mesh or texture edited in place goes unnoticed, and the next launch imports it and compiles any new program. | Checking every file costs what the full run's resolve does, and the mode is for shader work. | A change journal of the mod folders, if content and shader edits ever mix. | CS-P |
| W165 | `kind-mix`'s brush row, raster against path traced, judges raster's brushed pixels on 3 x 3 means of its HDR before the upscaler (`KIND_MIX_BRUSH_PRE_UPSCALE_BOX` in `scripts/materials_gate.py`). `check_kind_mix` judges raster's steps (the Mix weights' fractions, the brush) on that image in both passes, not on `hdr.bin`; the endpoints' reference comparisons (`compare_trees`) still read `hdr.bin`. | The 16-frame mean keeps the shadows' per-pixel noise in dark pixels: the amplitude 0 step moved 5386 pixels past the brush limit, so 8445 "brushed" pixels were mostly noise and 46.7% of them path tracing's (bound 80%; run 20261217_092242). With the means: 57 pixels moved at amplitude 0, 2985 brushed (upscaled image 3202 to 3439), 93.8% path tracing's. On `hdr.bin` the amplitude 0 change is the upscaler's history: 0.43% to 0.62% over 7 launches against a 0.5% limit (failed 3); before the upscaler 0.10%; `coat-mix` w0 on `hdr.bin` -0.058 to +0.017 and w1 1.001 to 1.034 over 8 launches (limit 0.05; failed 1), before the upscaler 0.006 and 1.001. A departure from the gate's split (checks within a mode on `hdr.bin`, raster against path traced before the upscaler) for this check alone. | A raster image without the shadows' per-frame noise (a deterministic rotation per capture), or path tracing's mask judged at the same filter. | CS3d |
| W166 | The coats' anisotropy is not lowered: OpenPBR `coat_roughness_anisotropy` and standard_surface `coat_anisotropy` and `coat_rotation` are read and ignored (`MaterialSurfaceShaders.cpp`); the description path reports OpenPBR's as `optical_inputs_ignored`. | An extension node over a surface reaches every closure of it, and the coat is built inside `brlib`'s coat functions, so no node puts `ANISOTROPY` on the coat's closure alone. | `br_slab`'s anisotropy inputs (W167), which the coat functions would pass through. | OP10.1 |
| W167 | `br_slab` has no `anisotropy` and `rotation` inputs (§11.7 OP10.1 planned them): an anisotropic slab is `br_ext_anisotropy` over a surface, which reaches each of its closures. | A closure node's inputs are its kind's schema; lowering two of them to an extension on that closure is new compiler work, and OP10.1's importers needed only the surface-level node. | The inputs on `br_slab`, lowered to `ANISOTROPY` on that closure (the extension stays the storage). | OP10.1 |
| W168 | OpenPBR and standard_surface lower their base to one slab, so partial metalness is approximate in two OP10.2 mappings: the metal's edge tint is `F82` with `color82` = mix(1, `specular_color`, metalness) over the blended F0, and standard_surface's `coat_affect_color` raises the shared base colour by mix(gamma, 1, metalness). Both are exact at metalness 0 and 1. | One slab carries one F0 and one base colour for its dielectric and metal shares. | A Mix of a dielectric and a metal slab when metalness is fractional, measured against the cost of the second closure. | OP10.2 |
| W169 | A closure holds two extensions (`kMaxExtensionsPerClosure`): an OpenPBR base with anisotropy, a thin film and a metal edge tint keeps the first two and the compiler drops the edge tint with a warning. | Layout 8's extension table has two slots per closure. | A third slot (a layout change), if content needs all three. | OP10.2 |
| W170 | DXC (the vendored compiler, and the WARP tests') crashes compiling a kind method that calls another method of its interface struct, implicitly on `this` ("Internal compiler error: access violation", reading 0xA8, at `-O3`; first `SlabKindGenericGpuTests`, the crash takes the process down with no output). The kinds call free functions instead: `slabExtensionF82.hlsli`'s `Bake` calls `SlabF82Factor`, not the struct's own `FresnelFactor` (OP10.2), and the thin medium cover's `Transmission` is the free function `SlabThinMediumTransmission`, which its other methods call (pre-OP11 fix 3, D139; was W253). | The free functions are equivalent; found by bisecting the method bodies. | For any new kind: call free functions from methods, not sibling methods. `DxcSiblingMethodTests` (BasicRenderer, 2026-12-20) compiles the generic kind test's shader with the thin medium's `MeanRoundTrip` calling `Transmission` in a child process: it passes while DXC crashes there (exit 0xC0000005) and fails once a DXC update compiles it, when the workaround, this row and the test can go. | OP10.2 |
| W171 | Image-based light's anisotropic reflection (OP10.1, `prefilteredRadianceAnisotropic`, Cocco 2024's four taps) moves the `gltf-extensions` `anisotropy` sweep away from path tracing: under the sky alone raster's anisotropic spheres lose up to 0.016 of luminance where path tracing's gain up to 0.012 (runs 20261217_211252, 211429); in the sky and sun the third sphere reads -0.30 to -0.36 against -0.16, err 0.146-0.200 (runs 20261217_210445, 211917, 232835, 233907). `GLTF_ROW_ALLOWANCE`'s anisotropy is 0.13 (was 0.07). | OP10.3 found the cause: the four taps. A brute-force reference (`IBL_ANISOTROPIC_REFERENCE` in `IBL.hlsli`, off by default: 1024 visible-normal samples of the prefiltered environment's top mip, each weighted by masking) turns raster's sky-only sweep to path tracing's (fractions 0/+0.46/+0.91/-1.00 against path tracing's 0/+0.12/+0.91/-1.00, run 20261217_225345) and the sky and sun's err to 0.12 (run 20261217_231041), inside the old allowance: the taps lose 0.5-1.4% of the spheres' sky light. The port matches the authors' algorithm (tap directions, uniform weights, ellipse alpha/sqrt 2, horizon clamp); only the lod mapping is recalibrated, so an isotropic lobe reads its own roughness. Offline variants (16 taps, the authors' lod, bending toward the normal, quantile taps, filtered importance sampling) did not improve the sphere means in a CPU model of the row. The 0.13 is the four-tap method's measured cost, the owner's choice (OP10 Q-table), not a defect. | A cheaper estimator nearer the reference (e.g. more taps on the anisotropic tiles only); the reference mode measures any candidate. | OP10.1 |
| W172 | Specular haze is the library function `br_haze` (two `br_slab` closures under an exact `br_mix`, OP10.3), not inputs on `br_slab`, and no importer maps it: OpenPBR's `specular_haze` is still only planned (OpenPBR §3.4.1), and glTF and USD have no haze. | Q3 (a): no storage, one more closure per hazy pixel. `br_slab` taking haze inputs would make every slab call a mix. | Haze inputs on `br_slab` (or Q3 (b), a Slab kind feature) once OP10's cost case shows the second closure costs more than a kind would; the importer mapping once OpenPBR publishes the inputs. | OP10.3 |
| W173 | The haze fixture (`gltf-extensions`' `haze` row, bound to `haze.mtlx`) is judged in deferred and path traced only; stochastic and forward/AVBOIT draw it but no check compares them. | The `gltf-extensions` scenarios run those two modes. A `br_mix` of two slabs is the same exact mix every mode already composes (`kind-mix` judges it in stochastic). | Add the haze row to a stochastic scenario when one judges `gltf-extensions` rows. | OP10.3 |
| W174 | The `gltf-extensions` `haze-mtlx` row's raster against path traced bound has an allowance of 0.12 (`GLTF_ROW_ALLOWANCE`). | Raster's haze lobe (roughness 0.74) loses more of the sphere's light than path tracing's, as any rough lobe does in this scene: path tracing's rough lobe also reflects the sunlit floor, which raster's environment lacks (a 0.74 metal under the sun alone keeps 0.46 of a 0.35 metal's light in raster, 0.77 in path tracing, run 20261217_234526). `br_haze` itself is exact in both modes: bound to plain `br_slab` spheres, `specular_haze` 1 equals a slab at the haze roughness within 0.03 raster and 0.005 path traced, and 0 the core slab within 0.0002 and 0.005 (run 20261217_234317). Over the base row's dielectric the largest change is only 0.02 of the sphere, so the fractions are sensitive: raster -0.20/-0.54 against path tracing's -0.13/-0.36, 0.002 of the sphere's light. Judged against the haze row's own spheres (the gate's final logic), err 0.181 against the other bound terms' 0.126 (run 20261217_232835's captures re-judged) and 0.193 against 0.095 (run 20261218_002536); the allowance is the larger excess, 0.098, plus 0.022 margin. (0.03 was set from the earlier logic's 0.139, judged against the base row; the final logic failed with it.) | Local indirect light in raster's image-based light (a scene probe), or a fixture whose floor does not light the spheres. **Owner, 2026-12-18:** deferred to the later lighting stage, with D83 and W140 (raster's image-based light has no floor, so hazy and rough spheres go dark on their lower side; image evidence run 20261217_232835 `haze-mtlx`, raster against path traced). | OP10.3 |
| W175 | Glint image-based light (`FORM_SURFACE_GLINT_IBL`, `formSurface.hlsli`, OP10.3) is off by default; `glint-ibl` is recorded, judged only with `--judge-glint-ibl` after a preprocess with it on. | Its four taps each evaluate the glint NDF: on the `optical-glint` profiler case (a glinty card filling the screen) deferred shading goes from 4.1 to 14.7 ms and stochastic's from 2.5 to 14.0 ms (run 20261217_235433; 4.07 ms off, run 20261218_002536; 2.94 off once one-closure pixels have their own list, D133's fix, run 20261218_015513). On, `glint-ibl`'s sparse sphere sparkles 0.163 against path tracing's 0.310 (0.001 off), the coated one 0.151 against 0.174 (0.022 off); `fold`'s `M_fold_argmax` does not move (W136). | One tap, or taps only where the environment's bright directions fall in the lobe; or Kneiphof and Klein 2025 if the NDF gains a constant-time count. | OP10.3 |
| W176 | Anisotropy, F82 (any Fresnel, Frame or Distribution extension) and haze miss owner OP10 Q5's budget (anisotropy and F82 under 1% of lighting, haze one closure) where they cover the screen. | On the `optical-*` profiler cases (a card filling the screen), after D133's fix (the single pixel list, run 20261218_015513), deferred shading over the plain metal is +1.79 ms deferred_vsm and +1.14 ms stochastic for anisotropy (3.20 against 1.41, 1.57 against 0.42), +1.78 and +1.21 for F82; haze (two closures, Q3 (a)) +3.42 and +2.44 over a slab. Probes split the extensions' share: the complex path's own decode, prepare and generic lighting 0.45 ms stochastic (1.0 deferred_vsm), the extension's dispatch and evaluation 0.70-0.77 (0.8); its taps are in the noise. In SaveLab, where few pixels take the complex path, OP10.1's dispatch was under the 1% rule. | A simple-class form for one closure with one extension (its payload in the guide targets, no record decode), or Q3 (b) for haze (about half of (a)'s cost, plan §11.7 "As built, OP10.3"). | OP10.3 |
| W177 | `INTERIOR` is one 16-byte unit (σ_a and σ_s as six 16-bit float codes, 0.2% relative; g in 16 bits; thin-walled one bit); the mean free path is derived (1 / (σ_a + σ_s)), not stored. Plan §11.7 said 32 B. | An extension slot is the widest registered kind's units (`SLAB_EXTENSION_SLOT_UNITS`): a two-unit interior would double every closure's extension words in deferred, stochastic, forward and path-traced lighting, the register cost D133 measured. 0.2% is below anything the interior passes resolve. | A second unit only if a later interior needs more than the coefficients (a radius scale, a per-channel mean free path apart from them); measure the slot cost then. | OP10.4 |
| W178 | Where a fit plan still merges two closures that both carry interiors, the values merge as any extension's (`MergeExtensions`, `surfaceFit.hlsli`): the first's medium is kept and the strengths are area-weighted; the coefficients are not averaged. | The plan makes such merges the last choice (+3 on the merge's cost, OP10.4) and no content has an interior yet. | Average σ_a and σ_s by weight (g by scattering weight) in both twins when content reaches it. | OP10.4 |
| W179 | The path tracer's interior "stack" is a depth counter in ray generation (`PATH_TRACE_INTERIOR_MAX_DEPTH` 4, back faces not culled while it is above 0) with one medium in the payload (W230), and a shadow ray toward a light stops at a transmitting surface (`PathTraceShadowAnyHit` ignores only alpha): light reaches through glass or a thin wall only by the path's continuation, never by the light sample. As of the OP10 close-out (2026-12-19) OP10.5's thin walls, OP10.6's walk and OP10.9's Beer-Lambert media are built; the shadow ray's transmittance is not. | Scope: Beer-Lambert is OP10.9, the random walk OP10.6, thin-walled OP10.5. A stack in the payload costs registers on every trace before anything reads it. | Shadow rays that carry the transmittance of the transmitting surfaces they cross (specular and thin), and a media stack if nested volumes need it (W230). | OP10.4 |
| W180 | The transmission lobe's attenuation is the view side's alone: the lighting form's `MaterialsLightingTransmissionTransfer` (the specular terms with every cover's tau(l) at 1) and SlabCore's `TransmissionThroughput` (the covers' transmission at v). Covers do not refract, and nothing accounts for what lies below the surface on the light's side. | No kind transmits yet; this is the contract's placeholder. | A later lighting stage: the covers' effect on transmission measured against the path tracer (OP10.5 and OP10.9 left this attenuation as it is; still accurate at the OP10 close-out). | OP10.4 |
| W182 | `SlabDesc` (`SlabGraph.h`) has no interior: the interior lives only in the MaterialGraph, as the extension node `br_ext_interior`, which the compiler pushes to closures, counts in the record and carries in the fit's shape like every registered extension. | SlabGraph carries no extensions of any kind (glints, thin films, anisotropy and F82 are MaterialGraph extension nodes too). | None needed unless SlabGraph gains extensions. | OP10.4 |
| W183 | `tests/data/materials_surface_test.hlsl` initialises `2 * SLAB_EXTENSION_SLOT_UNITS` extension parameter vectors where the form now holds `2 * MATERIALS_EXTENSION_PARAMETER_VECTORS` (OP10.4: eight floats per slot); with one-unit slots, entries 2-3 stay uninitialised there. | No kind that test registers reads them (only `INTERIOR` reads a slot's second vector), and the file differs from HEAD in line endings only in this working tree (on the no-touch list). | Change the loop when that file is next edited for content. | OP10.4 |
| W184 | The demo's judging stays on the CPU over full-resolution captures written to disk (numpy, `material_image_compare.py`); no GPU reduction or capture-time statistics. | The capture writer (`capture.hdr`, `BasicRenderer.cpp`) is in OP10.4's uncommitted files, so the gate-speed step did not change it. Judging runs on worker threads beside the later launches instead (W185). Writing statistics and a reduced image at capture time (full planes only on failure) would cut most of the write and read volume (a raster step writes about 0.6 GB); it needs `--rejudge` evidence that every check's values are unchanged. |
| W185 | Demo judging (reference comparisons and the step-judged groups) runs on `JUDGE_WORKERS` threads at the lowest priority beside the later demo launches, not after each launch. | The renderer is GPU-bound and captures are frame-indexed, so judging beside it should change no captured pixel; a capture that waits on CPU-side streaming could still see a different state under contention. Cost and SaveLab launches never overlap judging. If a scenario's launch noise grows, `--judge-workers 0` judges each launch before the next, as before. |
| W186 | `--fast-exit` (on in the `scripts/gates/` profiles) stops each demo and cost launch 0.5 s after its log says "Cleanup complete" instead of letting the process exit: D3D12's device destruction waits for the NVIDIA driver's background shader compiles (a "D3D Background Thread" in nvgpucomp64, `BackgroundTaskScheduler::Shutdown`), 0.3-22 s a launch. | The driver's background work for that launch is dropped, and with it whatever it would have cached; results, captures and the sampling database are written before that line. Measured: demo exit 154 to 40 s over 25 launches (runs 20261218_043541, 050213), cost exit 75 to 16 s over 6 (050213, 051437), same verdicts. The fix is a renderer-side shutdown that does not wait on the driver (or a device kept across scenarios); `--no-fast-exit` reverts. |
| W188 | The stochastic light guide's far field (`GuideAddFar`) weighs a light by the reflection side only; a light behind a transmitting pixel is selected through the near field and the per-light weights, which do weigh the back lobe. | The far field's cone bound is a per-tile summary that assumes lights above the surface; widening it for every pixel costs selection quality where nothing transmits. | A far-field term for the back hemisphere, built only in tiles with a transmitting pixel. | OP10.5 |
| W189 | Diffuse transmission folds into the Slab kind's closure only (`MaterialsLightingPrepare`, `FoldInteriors`): a registered non-Slab closure kind carrying `DIFFUSE_TRANSMISSION` ignores it. | Only the Slab kind has a transmission lobe that a stored extension can drive; other kinds answer transmission from their own parameters. | A closure-kind hook that takes an interior extension's transmission, or a rule in the fit that refuses the pair. | OP10.5 |
| W190 | A path-traced surface whose transmitting closures mix thin (Slab with diffuse transmission) and thick (an `INTERIOR` without `thin_walled`) crosses as thick: `PATH_TRACE_INTERIOR_THIN` applies only when every transmitting closure is the Slab kind. | No content mixes them; one event per hit keeps the payload at 27 words. | A per-sample choice of the crossed closure, with its event, once OP10.9 gives thick crossings a medium. | OP10.5 |
| W191 | Shadow maps and the VSM hold no transmittance: a thin-walled caster blocks its light completely in raster, so light that crosses one thin wall to reach another surface (a leaf behind a leaf, a lampshade's far wall from a light outside) is lost there; the path tracer carries it. The `translucency` fixtures light each wall directly (the sun behind the card, the point light inside the tube), so they do not judge it. | Transmittance in the shadow maps is a coloured depth or a moment per page, a VSM format change outside this stage. | Translucent shadow maps (a transmittance channel written by thin-walled casters), and a fixture with a second wall behind the first. | OP10.5 |
| W193 | `SlabThinMediumTests` checks reciprocity on a dedicated 3x5x8x8 table at 400k paths an entry and skips the grazing cosine bin; Kubelka-Munk's worst error against the walk is 0.086 (albedo 0, optical thickness 0.85). | The grazing bin's Monte Carlo noise at that sample count is above the threshold; KM is the low tier. | More paths in the grazing bins (importance by cosine) if the GPU table shows grazing artifacts. | OP10.5 |
| W194 | The thin-medium table's axes are capped: albedo at 0.999 (axis 1-sqrt(1-a)) and optical thickness at 64 (axis tau/(1+tau)); beyond them the lookup clamps. | A conservative albedo near 1 at large tau makes walks unbounded (an uncapped build ran without end). | A diffusion (semi-infinite H-function) closed form beyond the caps. | OP10.5 |
| W195 | Ray-traced sun shadows trace from the flipped normal for any pixel with the interior header bit (`MATERIALS_HEADER_INTERIOR`) that faces away from the sun, not only for pixels whose closure transmits. | The header bit is what the shadow pass can read cheaply; an `INTERIOR` without transmission is not shipped content. | A header bit or a classification flag for transmitting pixels. | OP10.5 |
| W196 | The thin-medium walk is checked against closed forms (unscattered and single-scatter energy per order, and Chandrasekhar's H-function for a semi-infinite slab), not against Bitterli and d'Eon 2022's published tables. | The paper's tables are not available here in machine-readable form; the H-function and the order checks cover the same walk. | Compare the table with the paper's figures when the GPU cover kind (D139) is built. | OP10.5 |
| W197 | `PathTraceShadeForm` ends a path with no lobe to sample (`context.lobeProbabilities` all zero) before the light sample and `PathBsdfSample`, without writing the generator's state back to the payload. | The unlit program's closest hit hung the GPU otherwise (D140). Ray generation draws nothing after a path ends, and a form with no lobe reflects no light, so the result is the same: its emission alone. | Find D140's cause; then the early return can stay as a cheap exit or go. | OP10.5 |
| W198 | A light behind a transmitting pixel takes the sun's hard virtual-shadow-map lookup (`sourceHalfAngleDegrees` 0 for that lookup, `lighting.hlsli` AccumulateDirectLight), not the soft shadow's rays (SMRT). | SMRT on back-lit pixels cost a lit surface's shadow (deferred shading 8.6 ms against 4.5 on the full-screen optical-translucent card) for light the diffuse lobe blurs anyway. | A cheaper soft lookup for transmission (a wider PCF on one clipmap), if penumbrae through leaves show. | OP10.5 |
| W199 | The `translucency` fixtures are the leaf and the lampshade, both opaque: no blended (forward bucket) object, and no forward or stochastic-forward mode judged against path tracing. | The blended leaf drew nothing in either path (D141). | A blended translucent fixture once D141 is understood, judged in forward as in deferred. | OP10.5 |
| W201 | The demo's `--preprocess-only FILTER` (selective recompile, `RunPartialDemoPreprocess` in BasicRenderer.cpp) replays only the compile manifest lines the filter matches and skips the program phase, the switchable variants, documents and imports. | Filtering the program phase would mean a filter inside `PreprocessMaterialPrograms` and `PrecompilePathTraceProgramLibraries`. `ShaderArtifactCompilation.cpp` is a SARP content-material fingerprint source, and after a shader-only edit the program phase compiles only what no launch has recorded. Pipelines a launch uses but the manifest leaves out (a generated include: the RT hit coverage dispatch, the displacement dispatch, the terrain RVT host bake) are not recompiled, so a launch compiles them if the edit reached them. | Record those variants (or their recipe before the generated define) so the filter can see them, or pass the filter to the program phase's compiles. | Selective-recompile step |
| W202 | `--preprocess-list` with a `dep:` term, and `--preprocess-only` with one, compile or read from the store the path tracer main library a closest hit is on before matching (`SelectRecordedLines`, PSOManager.cpp). | A closest hit's store key holds its main library's slot list (`BR_LIBRARY_FIXED_SLOTS`), which comes from that library's artifact, and the manifest line does not hold it. Listing then compiles a stale main library (about 2 s). | Keep the slot list hash, or the variant key, beside the manifest line. | Selective-recompile step |
| W203 | The gate records the `gltf-extensions` row `diffuse_transmission` raster against path traced without judging it (`GLTF_RECORDED_ROWS`, materials_gate.py). | The row's spheres are closed and single-sided: most of the light their walls let through is light inside the sphere, which raster's thin-walled lobe cannot have (it transmits the light behind the wall) and path tracing carries only as far as its bounce budget (D144): under the sky and sun its ratios to the base are 0.788/0.793/1.084 at the default 2 bounces and 0.973/1.378/2.152 at 8, against raster's 0.885/0.887/1.033. On open double-sided cards the lobe agrees (sun alone within 0.3%, a uniform environment exact), and the `translucency` scenarios judge it raster against path traced. | A raster model of a closed thin-walled object's interior light, or a row of open cards in the scenario. | D144 |
| W204 | The path tracer's subsurface fold (`PathTraceSubsurfaceFold`, pathTrace.lib.hlsl) changes the Slab closure after `MaterialsLightingPrepare` built the surface: a cover (coat) over a subsurface closure keeps the weights it took from the fallback diffuse, and only the first Slab closure with a `SUBSURFACE` extension walks (a second keeps its fallback). | No fixture has a coated subsurface or two; the gate judges the uncoated slab and sphere. | When OP10.7 or a content row puts a coat over subsurface: fold before the covers' weights, or judge a coated fixture against its path-traced fallback. |
| W205 | The random walk's exit spawns 2 cm outside the surface along the geometric normal (`PathTraceShadeWalkExit`, `max(0.02, 3e-7 |p|)`), leaves as diffuse transmission ((1 - E(mu)) / (1 - E_avg) / pi of the closure's specular, no refraction), and any surface hit from inside ends the walk (other geometry in the medium, and nested interiors, are not modelled; the walk ignores `interiorDepth`). | The fixtures are closed, convex and alone; the 2 cm spawn keeps exit rays off the surface they left (a smaller offset was not tried). | Spawn at the usual offset and track the medium across other surfaces (OP10.9 built refraction with one medium, W230, and left the walk's exit as it is; still accurate at the OP10 close-out). |
| W206 | The walk is capped at 256 scatterings (`PATH_TRACE_WALK_MAX_SCATTERS`) with Russian roulette below a throughput of 0.05, and entry, walk and exit count as one bounce. | Thick, high-albedo media scatter hundreds of times; the energy the cap drops was not measured apart (the slab, A up to 0.8, matched its fallback within 0.012). | If a fixture with A above 0.95 shows a deficit against its fallback. |
| W209 | The `subsurface` fixtures judge deferred_vsm, stochastic and path traced; the forward (blended) bucket, ray-traced reflections and the specular image-based light shade the fallback through the base colour too, but no fixture exercises them. | The fallback is in the lowering (the base colour), so every consumer reads the same diffuse; deferred and stochastic are the judged consumers since OP10.5. | When OP10.7 or OP10.8 add the techniques: add a blended and a reflected subsurface object. |
| W211 | The hybrid's probe rays go along the entry's normal only (`SLAB_SUBSURFACE_PROBE_AXIS_N` 1, `slabSubsurfaceHybrid.hlsli`), and count only a hit on the entry's instance (`walkInstance`, `pathTrace.lib.hlsl`). The three-axis form (King et al. 2013, n at 1/2, t and b at 1/4) is in the density, but with first-hit probes it measured worse (sphere 0.59 of the walk's light against 0.78): the density counts every axis that could have reached x, while a tangent probe stops at the first front face. | The normal-only density is exact for the first hit; silhouettes lose what projects off the object. | Probes that keep every hit along the ray (one picked uniformly, the count in the density): then the three axes. |
| W212 | The hybrid against the walk is judged per fixture by measured ranges, not one allowance: the thick slab 0.95-1.05 (measured 0.970), the sphere 0.70-1.05 (0.754), the scale sweep by floors per scale (0.83, 0.74, 0.75, 0.87 at 0.25-2; 0.92 at 4 and 0.96 at 8, converging). The sphere's reduced mean free path is a fifth to a tenth of its radius, a point light behind it: planar diffusion's limit on translucent curved geometry, which the walk crosses. | Diffusion is the talk's model; the difference shrinks with scale as it should. | When the traced branch carries the talk's exit-bounded single scattering, or a thickness term: tighten the sphere's range. |
| W213 | The hybrid's traced branch walks orders 0 and 1 by free flights, ending the path at the second scattering, not the talk's single scattering bounded by the exit distance (a ray to the exit, a distance in (0, d), an HG direction, a ray to the exit, a light sample there). | Unbiased and reuses OP10.6's walk; it spends more paths on paths that end. | With D153's fix. |
| W214 | `BR_RT_SUBSURFACE=1` asks for the BVH in deferred with shadow maps so the ray traced subsurface pass runs there: nothing tells the renderer that a scene has subsurface content, so without it deferred builds no TLAS and shades the local fallback. The gate's subsurface scenarios and `optical-subsurface` set it. | A scene trait would need the materials to report their extensions per scene. | With a per-scene extension census. OP10.8: where the ray traced pass is not built (deferred with shadow maps without this variable, or no clustered ray tracing) the screen-space pass runs instead, so subsurface content is no longer left on the local fallback there; its pass dispatches over an empty pixel list on content without subsurface (0.003 ms, `optical-slab`). |
| W215 | The ray traced subsurface pass evaluates every exit with the entry's closure (its interface complement, albedo and medium) rather than the material at the exit point. | One record load per pixel; exact for objects of one material (every fixture). | When mixed-material subsurface content appears. |
| W216 | The pass's exits are lit by the environment's SH irradiance unshadowed plus one light from the path tracer's light sampler (`PathSampleOneLight`) with a shadow ray, in deferred and stochastic alike, not by each mode's own light path (shadow maps, the stochastic reservoirs). | One sampler for both modes; the light sample is the plan's "each path's own sampler". | If the exits' lighting disagrees with the surface's in either mode. |
| W217 | The pass's ReSTIR (M = 1, one reused candidate from a random 3x3 neighbour of the reprojected pixel, similarity-tested, re-traced) is biased (no visibility-aware MIS), and the resolve scales down a sample brighter than 4x the held history (`RT_SUBSURFACE_FIREFLY`). Against the walk the clamp costs 0.4-1% (slab 0.973 to 0.964, sphere 0.757 to 0.746). | Stable at one sample per pixel. | With D157's rework, or if the allowance tightens. |
| W218 | The resolve's history is bilinear over the four previous pixels that were the same surface, which smears along the motion (the turning sphere shows streaks), and a disoccluded edge restarts at one sample under a 5x5 filter (a noisy edge on the turning box). | Cut the motion check from 0.19 to 0.033-0.048 (nearest-pixel history re-sampled its own noise each frame). | With a variance-guided filter. |
| W219 | The lighting's fold (`PerFrameCB::subsurfaceRayTraced`, set from the graph the frame before) can disagree with the graph for one frame when the pass is turned on or off; and while the scene has no TLAS yet (`RT_SUBSURFACE_TRACED` 0) the trace writes nothing lit, so the folded pixels lose the subsurface share until the BVH exists. | Keeps the flag in the per-frame buffer without a graph query. | If the first frames after a load or a toggle matter. |
| W220 | The pass keeps its reservoir and history of a pixel that was not subsurface last frame (stale words, rejected only by the similarity test of depth and normal). | Clearing them would take a full-screen write the pixel lists avoid. | If ghosting is seen where subsurface objects move over others. |
| W221 | `BR_RT_SUBSURFACE_DEBUG=1` replaces the pass's output with its history length (red) and the entry re-hit's misses (green); the trace writes the signal's alpha as 2 for a miss. | A diagnostic for the motion work (history length 40 of 64 under motion, re-hit misses 1e-5). | Keep while the pass is tuned (D157). |
| W222 | The screen-space split takes the pixel's whole diffuse light (`LightingOutput.diffuse`: every closure's diffuse lobes, and the stochastic shade's diffuse in stochastic mode) as the subsurface closure's, per unit of its albedo (E = D / max(p0, w A)). | One diffuse sum is what the light loop returns; a per-closure split would carry a second accumulator through it. | Where a subsurface closure is mixed with another diffuse closure and the spread looks wrong. |
| W223 | The screen-space pass's back-lit transmission is the sun's alone, in deferred with virtual shadow maps alone (thickness from the sun's clipmap depth): no transmission in stochastic or with ray traced shadows, none from point or spot lights. It costs 0.64 ms of the split's 1.27 on the full-screen card. | The plan's scope (thickness from the VSM depth); the local lights' maps hold no depth the split reads. | If back-lit subsurface under local lights or in stochastic is needed. |
| W224 | The screen-space pass keeps a pixel's history and moments when last frame's pixel at the reprojected position was at a depth within 2% (no normal or object test); a pixel that was not subsurface last frame has stale texels, rejected only by that test (as W220 for the ray traced pass). | Clearing them would take a full-screen write the pixel list avoids. | If ghosting is seen where subsurface objects move over others. |
| W225 | Diagnostics and gate switches: `BR_DISABLE_CLOD_RAY_TRACING=1` (DeviceManager: run as on a GPU without clustered ray tracing; the gate's `subsurface-nort`), `BR_SS_SUBSURFACE=0` (no screen-space pass: the local fallback where the ray traced pass is not built; `optical-subsurface-local`), `BR_SS_SUBSURFACE_SAMPLES=n` (fixed taps), `BR_SS_SUBSURFACE_DENOISE=0` (no temporal accumulation), `BR_SS_SUBSURFACE_DEBUG=1` (taps red, history length green). | Gate and tuning tools. | Keep while the passes are tuned. |
| W226 | The screen-space pass's tap floor is 4, not the plan's 8 (Xie et al. 2020): with the 16-frame accumulation 4 matched 8 on every OP10.8 check (walk, sweep, motion) at 1.55 ms against 2.41 on the full-screen card. | Within Q5's budget with the split (owner OP10 Q5). | If noise is seen under motion on real content (Skyrim, OP11). |
| W227 | OP10.9's dielectric transmission is evaluated in flux form: the 1/eta^2 radiance scaling across the interface is left out (SlabCore `SlabDielectric.h`, `slabDielectric.hlsli`), so a path entering and leaving a closed object carries the same factor both ways. | Exact for closed objects (the factors cancel) and keeps the tables' E_T reciprocal per side (SlabDielectricTests' reciprocity case: forward = backward x eta^2). | If a camera or light inside a medium (underwater) is wanted. |
| W228 | A closure with both specular and diffuse transmission keeps the specular one alone (SlabCore `FoldInteriors`, `slabSurface.hlsli` `SlabSurfaceFoldInteriors`, `surfaceLighting.hlsli`): one transmission lobe per closure (lobe 2). | No mapping produces both (the OpenPBR and standard_surface mappings skip diffuse transmission under specular). | If content needs both on one closure. |
| W229 | The interface's IOR comes from the closure's mean F0 (`SlabDielectricIorFromF0`), not a stored IOR: a tinted F0 gives one IOR. | The Slab closure stores F0, not IOR; glTF and OpenPBR dielectrics have grey F0. | If coloured dielectric F0 with transmission matters. |
| W230 | The path tracer carries one absorbing medium: entering a nested volume replaces the outer one's sigma_a, leaving any volume clears it; the nested interface refracts at the inner material's IOR against air, not against the outer medium (no relative IOR). | The water-in-glass fixture renders plausibly; a medium stack costs payload words. | If nested media (liquids in glass) are judged against a reference. |
| W231 | OpenPBR and standard_surface `transmission_scatter` routes to the INTERIOR extension's scattering as a single-scattering albedo (sigma_s = scatter x sigma_t), but the path tracer absorbs sigma_a only: no scattering walk inside a specular-transmission volume. | The plan's routing is in place for the interior; a walk inside refracting volumes is OP10.6's walk joined to a refracting boundary. | When a scattering refractive medium (murky water, jade) is wanted. |
| W232 | A thick transmission under a volumetric subsurface stays thin (OpenPBR and standard_surface mappings): three Interior extensions would exceed a closure's two. | Rare combination; it renders. | If the closure's extension limit rises. |
| W233 | standard_surface `transmission_extra_roughness` is read (not refused) but not applied. | The refraction roughness equals the specular roughness in the Slab closure. | If content uses it. |
| W234 | Dispersion samples one hero wavelength per path at the first dispersive surface (`LensSampleWavelength`, the path's weight times the spectral weight), not four with the secondaries dropped (Wilkie et al. 2014), and not the lens's own wavelength sample. | Unbiased; noisier colour fringes at low sample counts. | If prism fringes converge too slowly, or when the lens simulation is on. |
| W235 | KHR_materials_volume's `thicknessTexture` is not read; `thicknessFactor` is recorded. Raster's screen-space refraction (D160, built) has no thickness either (W239); the path tracer traces the real thickness. | The path tracer needs no thickness. | With W239 (thickness in the forward bucket). |
| W236 | The path tracer reads the dielectric table through a descriptor in misc root constant 22 (`PathTracePass.h` `kPathTraceDielectricTableSlot`, `pathTrace.lib.hlsl` `SLAB_TABLE_DIELECTRIC_DESCRIPTOR`), not by name: `pathTrace.lib.hlsl` already names 64 resources, the descriptor-index root constants' limit ("Shader library preprocessing requires 65 descriptor index root constants"; the first OP10.9 preprocess dropped the library's five lines). | The pattern OP10.7 used for the subsurface list; one table. | When the library's named resources are trimmed or the limit rises; the next table any path tracer feature adds meets the same wall. |
| W238 | A closure holds two extensions (`kMaxExtensionsPerClosure`); the description path's OpenPBR lowering (D161) emits every optical extension the material asks for, and the fit drops the lightest beyond two: anisotropy with a thick transmission loses the volume (`INTERIOR`), anisotropy, thin film and transmission one of the three. The anisotropy direction follows the tangent frame of the normal's UV set (as the mapping does; `anisotropy_rotation` arrives as its cosine and sine). | The closure storage's limit (W232's class); such combinations are rare. | If content combines them. |
| W239 | OP10.9 (D160): raster has no thickness for a thick specular transmission (glTF's `thicknessFactor` is not stored, W235): the refracted path runs to the opaque depth behind the pixel, at most 1 m (`CLOD_HOST_REFRACTION_MAX_PATH`), and Beer-Lambert takes that length. A box before a far backdrop absorbs as if 1 m thick (`transmission` absorber: raster 0.25 of the path traced light). | No back-face depth or thickness in the forward bucket. | If content needs it: store `thicknessFactor` or render back-face depth. |
| W240 | OP10.9 (D160): raster refracts once, at the front interface, toward the opaque background; the exit interface is not traced. A solid sphere shows a shifted background, not the path tracer's inverted image (`transmission` glass 0.19, prism 0.21 of the path traced light; recorded). | Screen-space refraction as KHR's sample viewer does. | With D168 or a second interface. |
| W241 | OP10.9 (D160): a transmitting object draws in the forward bucket, so it leaves the depth the screen-space ambient occlusion reads: its neighbours and the floor under it brighten (`gltf-extensions` transmission row's first sphere +7%, recorded in raster). | The forward bucket writes no depth. | If it shows in content. |
| W242 | OP10.9 (D160): the transmission background pyramid is built after deferred shading and read by CLod's forward shade; a mode whose forward shade runs before it (deep visibility, not a default) reads last frame's or an unwritten pyramid. The pyramid is built only with the alpha technique (on demand with blended content, D141), and costs 0.13 ms at 2560x1600 (copy 0.081, downsamples 0.046 + 0.004; run 20261219_144801). | One insert point (`BrTransparentTailInsertPoint`). | If deep visibility becomes a default. |
| W243 | OP10.9 (D164): blended CLod content reaches the BVH only through the pure-compute culling backend: the work graph backend's unified culling and RT primary visibility (`rayTracedPrimaryVisibility`, which draws the transparent phase itself) leave the transparent phase out of the BVH. The flag rides in the records' high bits, so node ids stay below 2^28 and group ids below 2^30. | The work graph path is secondary (kept compiling); the record layouts have no spare field. | If the work graph backend becomes a default. |
| W244 | Pre-OP11 (D168): ray traced shadows and the stochastic trace's visibility have one channel, so a tinted transmittance is reduced to its luminance: the RT shadow mask is 1 - luminance (`rayTracedShadows.hlsl`), the stochastic visibility passes a ray with that probability (`stochastic_visibility.hlsli`). Coloured glass casts a grey shadow in raster. | The mask and the visibility are single-channel resources; a coloured mask is a new target and a lighting change. | If tinted shadows matter in raster (the path tracer has them). |
| W245 | Pre-OP11 (D168): a transmitting material casts no virtual shadow map shadow (`Material.cpp` `TechniqueFromRowTraits` leaves `ShadowMapsPass` out when `MaterialRowTraits::transmits`); a blended material that does not transmit still casts an opaque one. With ray traced shadows on, glass shadows come from the rays alone; with the VSM alone, glass casts none. Demo `transmission-shadow` records the VSM (1.000 of the empty step's light). | Deferred shading combines the RT sun occlusion and the VSM by max (`lighting.hlsli`), and the VSM has no transmittance: an opaque glass shadow in it would override the rays' partial one. | When the VirtualShadows plugin gains a transmittance channel. |
| W246 | Pre-OP11 (D168): what a transmitting material's covered share lets through a ray is a per-material constant (`MaterialCoverageInfo.rayTransmission`, `rayAbsorption`), derived once at compile by the reference interpreter at a neutral sample with every texel white (SlabCore `DeriveRayThrough`): the first closure with specular transmission, its weight times (1 - mean F0) per face (thin: both faces in one), thick: sigma_a from the interior. Textured tint, roughness, layering beyond the first closure and the Fresnel angle are not evaluated per hit. A programmable blended coverage gives its opacity only in passes that have the coverage dispatch; elsewhere the row's coverage. | Evaluating the program per candidate in every inline ray loop would put the full material in each ray pass (register and compile cost) and the path tracer library at its resource limit (W236). | If raster RT shadows of textured glass must match the path tracer. |
| W247 | Pre-OP11 (D168): Beer-Lambert absorption between a thick material's faces is summed as signed sigma_a t over the leaving faces less the entering ones (the candidates come in no order) and applied only when entering and leaving faces pair up; a ray that starts or ends inside, or a mirrored instance whose facing swaps, gets none. The absorption is weighted by the opacity. | A ray query reports candidates unordered; pairing faces exactly would need a sorted candidate list per ray. | If shadows from inside a volume (underwater, a camera in glass) matter. |
| W248 | Pre-OP11 (D166, D168): rays that take one hit (RT reflections, the stochastic trace's hits, the path tracer's any-hit) pass a translucent candidate at random: with the luminance of what it lets through, or for the path tracer (which shades the surface's own transmission) with 1 - opacity. The number is a hash of the ray and the hit (`CLodRtCandidateRandom`; the path tracer's from its payload's random state), not a sample of the pass's own sequence. The reflection pass's sun query (`rayTracedReflectionProgramShade`, forced opaque) still sees translucent objects opaque. | One hit per ray; the passes' sequences are not reachable from ClusterLOD's hit helpers. | If reflections through glass show correlated noise, or the reflected sun's shadow through glass matters. |
| W249 | Pre-OP11 (D166): the path tracer's shadow rays multiply in a blended candidate's uncovered share (1 - opacity) only, not its transmission: a transmitting surface still blocks shadow rays in the covered share, its light reaching through by paths (as in OP10.9). | The library is at its resource limit (W236), and the transmission is shaded where the path hits. | With D162/D136's path tracer cost work. |
| W250 | Pre-OP11 (D166, D168): a ray tracing instance with any translucent material keeps both faces (`TRIANGLE_CULL_DISABLE`, `rayTracingSceneBuild.hlsl`), even for a single-sided material, so back-face-culling rays (shadows, stochastic visibility) meet the leaving face of glass and a blended sheet from behind. | Thick absorption needs the leaving face; the instance flags are per instance, not per material. | If a single-sided blended sheet's back must not shadow. |
| W251 | Pre-OP11 fix 2 (D136): a closest hit compiled without transmission (`PATH_TRACE_PROGRAM_TRANSMITS` 0) that a random walk's segment reaches (a surface inside another object's medium) ends the path rather than shading the walk's exit (`pathTrace.lib.hlsl`). | Exit shading is the transmission code D136 compiles out of such hits. | If subsurface objects that enclose or touch other objects show dark seams in the path tracer. |
| W252 | Pre-OP11 fix 2 (D136): a program counts as transmitting (`GeneratedProgram::transmits`, `MaterialHlsl.cpp`) when any closure is a field surface's, which the host supplies, whether or not that surface transmits. While a scene's graph is rebuilt for a program that newly transmits (`PATH_TRACE_SCENE_TRANSMITS` 0 to 1), that program has no hit group in the lean table and its rows shade through the proxy (`PathTracePrograms::Select`) for those frames. | A field's closures are not known when its program is compiled. The transient keeps the preprocess free of lean variants of transmitting programs, which would otherwise compile on first use. | If field surfaces become common in path traced scenes without transmission, or the transient frames show. |
| W254 | Pre-OP11 fix 3 (D139): THIN_MEDIUM is a registered closure kind with its own cover role (id 19, `kThinMediumClosureKindId`), not a built-in id as D139's row asked, and registration is opt-in (`materials::RegisterThinMediumKind`). The demo registers it (`BR_DEMO_THIN_MEDIUM=0` leaves it out); SARP does not. | A built-in id compiles into every host's dispatch (`slabKinds.hlsli`), so content without the kind would pay for it; a registered kind compiles only where a host registers it, and a host that does not has HEAD's shaders. | When OP11's content needs a thin medium in SARP: register it there (one call) and measure its lighting passes. |
| W255 | Pre-OP11 fix 3 (D139): the thin medium's table (the baked 16^4 BRDF block and the directional, hemispherical, Fresnel-moment and hemispherical Fresnel-moment blocks derived from it at load, 104704 texel pairs, 838 KB as R32G32) rides in the dielectric table texture (`Materials::Slab::DielectricAlbedo`, rows after the dielectric's), read through `SLAB_TABLE_DIELECTRIC`, in every host whether or not it registers the kind. | No new resource: the path tracer's library is at its 64-resource limit (W236) and every consumer already binds the dielectric table. | If the texture's size matters on a host without the kind, or a consumer that lacks `SLAB_TABLE_DIELECTRIC` needs the table (it falls back to Kubelka-Munk there, W258). |
| W256 | Pre-OP11 fix 3 (D139): the medium is index-matched to its interface (cosines are not bent by refraction), its phase is isotropic (the bake's walk at g = 0), and the interface couples to the body by (1 - E(v))(1 - E(l)) / (1 - E_avg) (the body's directional albedo is exact through the Fresnel moments, at 8 of the GGX table's roughness rows). | The table's four axes are albedo, optical thickness and two cosines; an index or a phase axis multiplies its size. | If a film with a refractive index far from 1 or a strongly forward-scattering medium (fog, milk) is needed. |
| W257 | Pre-OP11 fix 3 (D139): the THIN_MEDIUM closure does not transmit (`Transmits` false): what crosses the film reaches the layer below through its cover role only. A thin medium alone (no base under it) loses the transmitted share rather than letting it through as thin-walled transmission. | Transmitting closures turn the path tracer's and the lighting's transmission code on (fix 2, D136); a film over a base is the case D139 asked for. | If content needs a free-standing scattering film (a sheet of paper or a curtain without a base): add the transmission lobe and count the kind as transmitting. |
| W258 | Pre-OP11 fix 3 (D139): a shader that includes the kinds without `SLAB_TABLE_DIELECTRIC` evaluates the thin medium by Kubelka-Munk (`SlabThinMediumKubelkaMunk`, worst 0.086 against the walk in diffuse light, `SlabThinMediumTests`) and its Fresnel moments as Kubelka-Munk times the average Fresnel. | The table is reachable only where the dielectric table is bound. | If a pass without the dielectric table shades thin media on screen. |
| W259 | Pre-OP11 fix 3 (D139): the THIN_MEDIUM closure's `AverageAlbedo` is (1 - E_avg) times the body's cosine-weighted mean (the hemispherical and hemispherical Fresnel-moment blocks), not the integral of their product, and the cover's `MeanRoundTrip` is ((1 - E_avg) T_hem)^2. The average albedo reads up to 0.0047 high (`SlabKindGenericTests`' tolerance 0.006: the body falls with mu where 1 - E_spec rises); the round trip is at most the exact (both factors rise with mu, Chebyshev), 2% under it at the examples. | Eight-node quadrature of `Albedo` and `Transmission` took about 800 table loads per pixel for the two: the first gate run had deferred shading at 14.2 ms on the full-screen card against 1.5 for the Slab card. | If a film's layered energy or its fit's diffuse is visibly off at low roughness and high albedo, or the generic test's average albedo check fails on a new example: tabulate the products. |
| W260 | Pre-OP11 fix 4 (D176): the thin-medium cover's `MeanTransmission` is (1 - E_avg) T_hem, the product of the interface's and the medium's cosine-weighted means, which is at most the exact mean of the product (both factors rise with mu, Chebyshev). | It replaces 96 table loads (four Gauss-Legendre directions of the cover's `Transmission`) with 12. | If a film's diffuse lighting through the cover reads visibly dark at low roughness and thin media against the path tracer. |
| W261 | Pre-OP11 fix 4 (D176): the thin-medium GPU table stores node pairs (`ThinMediumGpuTexels`, 108800 texels) and drops S_T; it grows the dielectric table texture by 4096 texels. | Pairs halve the BRDF's loads (16 to 8) and the directional read's (8 to 4); S_T has no GPU reader since the closure does not transmit (W257). | If a transmitting thin medium needs S_T on the GPU. |
| W262 | Pre-OP11 rows (a), D175: the gate's `coverage-c<N>` cost cases set `BR_DEMO_THIN_MEDIUM=0` so the demo's program-set archive is keyed away (D179) and seeds no preprocessed coverage case; the dispatch is then exactly the card's N programs (`SLAB_COVERAGE_EXTRA_CASES=N-1`). | A case count that does not depend on what the last preprocess saw. | If the archive gains a way to seed nothing, or D179 seeds both sides from one set. |
| W263 | Pre-OP11 rows (a), D38: `MaterialManager::OfferRowToContentPrograms` waits for the normal texture's shape (`TextureAsset::WhenSourceShapeKnown`) and `NormalizeContentNormalChannels` overwrites the description's normal channels from the real format (two-channel: 0,1,4, glTF reconstructs Z; otherwise 0,1,2), because producers read a predicted format (D180). | Each material converts to one program on every launch. | When D180 is fixed at the producers; the rule itself matches every producer's. |
| W264 | OP11.2a: the Skyrim argument block's surface part (`SkyrimMaterialArguments::surface`, `libraries/skyrim`) holds the description lowering's inputs, not Skyrim's: OpenPBR values (a legacy material's translation or a CS PBR material's own), the legacy F0 and emissive, resolved texture reads (file, colour space, channels, UV set), the height, displacement and triplanar choices, the transparency policy. `skyrim_default`'s body (`SkyrimSurfaceArguments`) repeats `MaterialDescriptionGraph`'s arithmetic on them, so program identities do not move; the shader part (type, flags, lighting attributes) is stored and unread. `SkyrimArgumentsFromDescription` (BR) fills the block from a finished description. | OP11.2's identical-image switch: SARP's edits after payload load need texture loads, file probes, CS PBR records and atlas bakes, so they produce values, not Skyrim inputs; the body must equal today's lowering byte for byte (`MaterialDescriptionGraphTests` "skyrim"). | OP11.4: `skyrim_base` computes the values from the shader part (glossiness, specular colour and strength, emissive) and the surface part keeps only what a host resolves (reads, height, displacement, CS PBR); `SkyrimArgumentsFromDescription` goes when the importers and SARP fill the block directly (OP11.2b). **Partly retired by OP11.4a (2026-12-20):** for a lighting shader part `skyrim_base` (`SkyrimSurfaceArguments`) now takes roughness and F0 from glossiness and specular colour and strength (specular flag, no roughness texture), emission from the emissive colour and multiple (own-emit or glow), and sides from the double-sided flag; the surface part still supplies the reads, height, displacement and the CS PBR and unflagged values, and `SkyrimArgumentsFromDescription` stays. |
| W265 | OP11.2a: `skyrim_default` names BasicRenderer's host inputs for parallax and displacement (`br.parallax_scale`, `br.parallax_fade`, `br.displacement_scale`) as literals, as `MaterialDescriptionGraph` does. | The library depends on SlabCore only and cannot include BR's `kParallaxScaleInput` names; the names must match for identical programs. | When a second host (Community Shaders' ORG fork) links the library: the names become arguments or a library-level host-input table. |
| W266 | OP11.2b: a Skyrim graph source's `row` (`MaterialGraphSource::row`) is the full `MaterialDescription` it was bridged from, not the identity row a graph source keeps elsewhere; `ToCacheDescription` rebuilds the description from it, `SetBaseColor` edits it and re-bridges, coverage (`DescriptionCoverageUvSet`, `ContentMaterialCoverage`) and the micromap bake read it as before. | SARP's edit chain (`MaterializeStaticMaterialTextures`, overrides, atlas binding) works on descriptions and starts from `ToCacheDescription()`; the switch had to leave every program, coverage row and micromap identity unchanged. | When SARP edits the block natively and the coverage row comes from the program (OP11.4/OP11.5); W158 and W160 close then. |
| W268 | OP11.2b: BRNifly exports `softLighting` and `textureClampMode` now; the shader part's `backLightPower` and `subsurfaceRolloff` (Fallout 4 fields, absent from Skyrim SE's lighting shader property) and any attribute PyNifly's `BSLSPAttrs` does not expose stay at defaults. `kSkyrimArgumentsVersion` 2 adds `softLighting`. | PyNifly is outside this work's reach; nothing in OP11.2 reads the shader part. | When OP11.4's `skyrim_base` reads an attribute BRNifly does not export. 2026-12-20 (OP11.5a): the multilayer, hair-tint and eye attributes are such attributes (W287). |
| W270 | OP11.3a: protocol texture slots 0-7 map onto the library's NIF-order slots by identity (`ProtocolShaderInputs`, SARP `MaterialBridge.h`). CommonLib names `BSTextureSet` slots in TXST order, but the host binds slot 3 as glow and slot 4 as height (and filters cubemaps on slot 4), which matches neither cleanly. | The shader part is unread until OP11.4, and images must not change. | Before OP11.4 reads the shader part: a game-connected check of the engine's slot order, then fix the mapping (and, if needed, the host's labels). OP11.4a (2026-12-20): still open. It cannot be checked without the game. What OP11.4a reads from the shader part is flags and lighting attributes, not texture slots (the reads stay the surface part's), so the mapping moves no image yet; it matters when a function reads a slot through the shader part (OP11.4b's environment mask, Q8's soft-light map). OP11.4b (2026-12-20): still open, but the evidence now leans to the NIF's order: the Community Shaders PBR reads in both the plugin (`CopyCommunityShadersPBRSlots`) and the TXST path (`BuildStaticTextureSetOverride`) take index 3 as the displacement and 5 as RMAOS (the NIF's height and environment-mask slots), and the host filters cubemaps out of slot 4 (the NIF's cubemap). The identity mapping stays; OP11.4b's new reads come from the description, not from these slots, and a texture set's slot 2 no longer overrides anything new (W283). |
| W271 | OP11.3a: the plugin sets `MATERIAL_BINDING_FOLIAGE` from `kTreeAnim` only (`SceneStateStore.cpp` `GatherShaderSource`). | No better engine signal found offline; the flag enters identity only. | With OP11.4's foliage function, confirm the signal (the census's tree and grass shapes) or widen it. |
| W272 | OP11.3b: D182's no-compile check is a fixture, not a game-connected run: SaveLab's census camera with `SARP_TEST_PROTOCOL_FIXTURE` (SARP `DynamicSceneRuntime`), one rock-pile object per program the legacy protocol set binds on plus a sample of member programs, each material made offline (`MaterialBridge::AddOfflineMaterial`: slots bound by path, no texture loaded, so each binding binds the normal decode it describes and the other twin is not exercised). | No game in the loop; the fixture exercises the bind policy, the archive lookup and every bound program's runtime variants. | A game-connected launch with protocol content after a preprocess, usage files deleted first: 0 compiles (owner, with OP11.7's close-out). |
| W273 | OP11.3b (D183): `br_openpbr_surface` states coverage 1 for an opaque surface with parallax and a coat or fuzz, instead of the slice analysis treating a `Layer` over a fully covering bottom as covering (it reads the top's weight for the root coverage, conservatively). | The narrowest change: no other program's identity moves. | If another function meets it (OP11.4's `skyrim_parallax` with layers), make the analysis' root coverage of a `Layer` the bottom's. |
| W274 | OP11.3b (D182): Community Shaders PBR protocol materials keep binding their own programs, compiled on first use and then from known usage (the orchestrator's provisional (c) for CS PBR); its closed set (1824 members, 832 programs bound under the maximal policy) is not compiled. `SARP_PROTOCOL_PROGRAM_SET=report` counts it. | Over any budget until `skyrim_pbr` (OP11.5) restructures its value-driven structure. | OP11.5: restructure, then compile its set and give CS PBR materials the maximal policy (`MaterialBridge::ProtocolBindsFamilyMaximal`). Retired 2026-12-20 (OP11.5b): `skyrim_pbr` built, CS PBR protocol materials bind the family maximal (`ProtocolBindsFamilyMaximal` always true), and the SARP preprocess compiles both sets by default, per function (`report` mode removed); its size is D193. |
| W275 | OP11.3b (D182): the cost of a coverage-preserving superset against its member is not measured. The gate's `protocol-fixture` pre side (`BR_MATERIAL_BIND_FAMILY_MAXIMAL=0`, known usage deleted) compiles each member's pipelines on first use and never settles inside the 90 s launch (runs 20261220_080528, 20261220_081757), so pose `protocol-fixture` fails its pre/post check by construction. The post side's pass time with 65 maximal binds is within the census launches' spread without them. | Gate runs at the 60 s budget cannot wait out first-use compiles. | Measure with members archived (a preprocess with D182 off, then a pre launch keeping usage), or judge supersets by the cost harness when OP11.4/OP11.5 change the set; make the pose's pre side reported only. |
| W276 | OP11.4a: the Skyrim functions (`skyrim_default`, `skyrim_parallax`, `skyrim_glow`) are argument mappings onto one `br_openpbr_surface` call (`SkyrimSurfaceArguments`), not MaterialX node tables. | D182's family-maximal supersets need `br_openpbr_surface`'s family (optional inputs as file parameters with a neutral value); a node table would be a new family with its own supersets, closed set and coverage analysis. | If a function needs structure the OpenPBR body cannot express (Q8's soft-light map as transmission colour may; OP11.5's `skyrim_pbr`), give the library its own family. |
| W277 | OP11.4a: raster draws every alpha-tested program two-sided (`BrMaterialProgramKeyFlags` adds `MaterialRasterFlagsDoubleSided` with the alpha test) while the path tracer honours the side the program states; and the path tracer draws a blended surface opaque. Seen in `skyrim-library`'s alpha row (one-sided alpha-tested spheres show the far wall's inside in raster and the floor in path tracing; the alpha 0.5 sphere is opaque in path tracing), so the gate records those spheres (`SKYRIM_RECORDED_SPHERES`). W267's rule (decided provisionally in OP11.4a: a Skyrim lighting source takes its program's technique, sides from the NIF's double-sided flag or a blend) therefore reaches the path tracer and the row's technique, not raster. | Raster's rule is BasicRenderer's for every alpha-tested program (glTF masks included); changing it moves every masked material's raster image, outside OP11.4a. Census: 3,538 one-sided alpha-tested placements outside decals (fences, branch cards, hay, candles), 9,057 decals. | Owner: whether raster should honour one-sided alpha tests (cheaper: fewer fragments) — a BR-wide look change with its own gate. |
| W278 | OP11.4a: vertex alpha does not enter coverage. Skyrim multiplies an alpha-tested shape's alpha by its vertex alpha unless the shape is tree-animated (CS `Lighting.hlsl` `TestedAlpha`); BasicRenderer's host vertex colour is RGB (`materials_program_host.hlsli` `vertexColor` float3) and decals keep their geometry-time cutoff (`vertexAlphaCutoff`). | Census: of 58,254 alpha-tested placements with vertex alpha, 49,459 are tree-animated (Skyrim does not multiply) and 7,724 decals (already cut); 1,071 placements on 59 shapes remain. Vertex alpha in coverage makes the coverage programmable (class 3), D175's cost. | OP11.4b, or never if the 1,071 placements show no visible difference in SaveLab. OP11.4b (2026-12-20): not taken. Building it makes alpha-tested coverage programmable (D175); with few placements and no SaveLab evidence, it waits for a scene that shows it. |
| W281 | OP11.4b: `skyrim_envmap` reads no cubemap. The environment's reflection is the renderer's (probes, ray traced or path traced); the shape's slot-4 cubemap and its environment-map scale shape only the dielectric's F0 (`dielectricF0 * clamp(scale) * mask`). | Q7: a physically based mapping. A per-shape cubemap is a baked approximation of what the renderer computes. | Never, unless a look needs a cubemap's tint (e.g. a stylised glass); then as a tint over the specular, owner's call. |
| W282 | OP11.4b: Q8's soft-light transmission reads the soft-lighting attribute and the slot-2 map only. Rim lighting and back lighting get a fixed weight of 0.5; the rim power, the back-light power and the slot-7 back-light mask are not read (slot 7 is not loaded). | The engine's rim and back terms are view- and light-dependent hacks with no physical counterpart; diffuse transmission is the physical stand-in, and its weight is the one parameter with meaning. | When a look needs it: load slot 7 and use it as a transmission mask. |
| W283 | OP11.4b: a texture set override (TXST) does not reach the Skyrim environment mask or the soft-light map. The override's slot 2 is skipped (`ApplyStaticTextureOverride`), and slot 3 still goes to the emissive as before; the NIF's own maps stay. | Which protocol slot holds which map is W270's open question; feeding a guessed slot into a new read would change images on a guess. | With W270. |
| W284 | OP11.4b: SARP's protocol program set (`ProtocolMaterialProgramSet.cpp`) enumerates property-None legacy bindings only, so no shader-part structure: a protocol material whose shader part selects `skyrim_envmap`, a normal-alpha mask or Q8's transmission compiles on first use. Statics (NIF payloads) are enumerated by the content preprocess and are not affected. | The set's enumeration predates the shader part (OP11.3); enumerating Skyrim structure multiplies D184's 78 programs. | With D182/D184's budget work: enumerate the shader part's structural bits. 2026-12-20 (OP11.5b): D184 closed (per function, `skyrim_default` 30 of 64), so the shader part's bits now have room under each function's budget; not done in OP11.5b. |
| W285 | OP11.4b: BasicRenderer's texture processing keeps two channels of a normal map (`ChooseWorkingFormat` R8G8, `ChooseCompressedFormat` BC5, `TextureProcessingManager.cpp`), so the normal map's alpha reads 1 wherever BasicRenderer loads the normal (the demo, BRNifly USD, the NIF loader with textures). The Skyrim specular mask (the normal's alpha) then has no effect there: the `skyrim-library` `masks` row's spheres 0 and 2 match their switch-off launch. SARP loads its static normal maps itself, alpha kept, and SaveLab shows the mask. | Keeping alpha means a four-channel normal (BC7) where a Skyrim specular program reads it: a loader change (the binding's processing settings) plus the texture cache key, beyond OP11.4b's scope. | When BasicRenderer's own Skyrim content needs the mask: process a normal that a Skyrim specular program reads as RGBA (`preservePackedChannels`). |
| W286 | OP11.5a: protocol (dynamic) materials carry none of the Skyrim-only maps: SARP's `MaterialBridge.h` does not fill `MaterialDescription::skyrimTextures`, so the environment mask, the soft-light or skin subsurface map (slot 2), the multilayer inner layer (slot 6) and the back-light or skin specular map (slot 7) are absent there. Actors are protocol content, so in game `skyrim_skin` takes its subsurface colour from the base only, `skyrim_eye`'s coat is unmasked and `skyrim_multilayer_parallax` draws its cover without the inner layer. Statics (NIF payloads, SARP `AssetBridge.cpp`) load all four. | The protocol slots follow TXST numbering by identity (W270), and the protocol's `Multilayer` and `BacklightMaskOrSpecular` slots are not yet routed to the library's slots; no game-connected run checks actors. | With W270's slot audit: route protocol slots 2, 6 and 7 into `skyrimTextures` by shader type, and enumerate them in the protocol set (W284). |
| W287 | OP11.5a: the multilayer, hair and eye attributes are not exported by BRNifly (PyNifly's `BSLSPAttrs` has no field for them; W268): the inner layer's thickness, refraction scale and UV scale, the envmap strength that weights the cover, the hair tint colour and the eye cubemap scale stay at the library's defaults on static content (NIF payloads and BRNifly USD; the multilayer ice and snow statics take the default thickness, scales and cover weight). Protocol materials carry them (SARP `MaterialBridge.h` from the game's shader property), so actors' hair tint and eye scale are the game's. | PyNifly is outside this work's reach (W268), and the NIF payload reader does not read the type-specific fields. | When BRNifly or the NIF payload reader reads Skyrim's lighting shader property's type-specific fields. |
| W288 | OP11.5a: the skin functions read no FACE tint mask and no detail map: `skyrim_skin` takes FACE and SKINTINT alike (the SKINTINT tint colour on SKINTINT only), slot 2 as the subsurface map, slot 7 as the specular map. Skyrim's face tint layers (FaceGen tint masks, applied by the game into a baked face texture) are the game's; the baked diffuse is what the shape binds. | No content in SaveLab or the demo has face tint layers; the baked texture already carries them in game. | If an actor check shows faces lacking their tint. |
| W289 | OP11.5a: `skyrim_skin`'s subsurface radius (`kSkinSubsurfaceRadius`, 3.7, 1.4 and 0.7 mm, a human skin profile) is in metres, so it assumes the scene's unit is the metre, and the radius is constant (Skyrim's subsurface map tints, it does not scale the radius). The weight is the rolloff when set, else 0.5 (`kSkinSubsurfaceWeight`). All provisional (plan section 13, OP11.5a choices). | No reference to fit against; the demo's spheres are a metre across, so the radius shows only as a softening of the shading. | With actor content in a game-connected check: fit the weight and radius by eye against Skyrim's own skin. |
| W290 | OP11.5b: of a Community Shaders material object (PBRMaterialObjects, the projected material) `skyrim_pbr` reads only its glint (it wins when it renders, as before); its base colour scale, roughness and specular level, and the texture set's inner-layer displacement offset, are carried in the argument block (`CommunityShadersPbrInputs`) but not read. | The projected material is a second material over the first (a blend by the projection), a layer the library has no input for yet. | With CS projected-material content in a game-connected check. |
| W291 | OP11.5b: `skyrim_pbr`'s subsurface is volumetric at the surface part's radius (OpenPBR's default scale), as today's lowering; CS draws it as a wrapped diffuse tinted by the subsurface colour, not a scattering distance. Provisional (plan §13 "OP11.5b choices"). | No reference to fit against; CS states no radius. | With CS PBR content in a game-connected check: fit by eye against CS. |
| W292 | OP11.5b: a Community Shaders protocol binding without all of its diffuse, normal and RMAOS (`MaterialBridge::ProtocolPbrComplete`) lowers as a legacy material: its record is dropped and slots 5 to 7 are not read as PBR maps. CS needs the three to draw PBR. | Keeps the incomplete cases in the legacy functions' sets (`skyrim_default` 30) instead of multiplying `skyrim_pbr`'s. | If incomplete CS PBR records show up in content: lower them through `skyrim_pbr` with neutral maps. |
| W293 | OP11.5b: a CS PBR texture set's record with no `coatStrength` reads 1 (the struct's default, as before), so it gets a coat wherever its coat weight (feature map 0's alpha, or 1 without the map) allows; and under `Exact` a bound feature map turns the coat or fuzz on even at weight 0. | The record's defaults predate OP11.5b; the fixtures state every value. | Check CS's own default for an absent `coatStrength` and match it. |
| W294 | OP11.5b: BRNifly (PyNifly) does not write `brnifly:communityShadersPbr`; the key, its JSON (CS's camelCase keys) and the USD slot layout BasicRenderer reads (2 emissive, 5 RMAOS, 6 and 7 the feature maps) are BasicRenderer's, exercised by the `skyrim-library` fixtures only. NIF payloads get the record from SARP's static path (`ApplyStaticPBRNifTextureRecord`, the texture-set override). | PyNifly is outside this stage. | When BRNifly exports CS PBR records: match its key and layout. |
| W295 | OP11.5b: the gate records, not judges, raster against path traced for `skyrim-library` `pbr` sphere 1 (D194) and `pbr2` sphere 1 (the record's volumetric subsurface on a metre-wide sphere: raster 1.78, stochastic 2.55, path traced 2.22 to base, as skin's but stronger; W291); `pbr2` sphere 2 (emissive) is recorded as an emitter. | D194 open; raster subsurface cannot follow path tracing's light through a metre of medium. | With D194; the subsurface with W291's fit. |
| W297 | OP11.7 (close-out, 2026-12-20, owner away): the exit's cache-tree compare (cold against warm, NIF payloads byte-identical between runs, SARP `docs/preprocessing.md` "Verifying a change") was not rerun at payload 60. It last ran at OP11.2b (payload 57, runs 20261220_060915 and 061859: 100333 files identical but `preprocess/merge_regions.bin`). Payloads 58-60 add fields written field by field (`WriteTextureBinding`, `WriteSkyrimMaterialArguments`'s `Writer`: no raw struct bytes, so no D111-style padding). | A payload-only cold run needs a version or converter-fingerprint change; without one, forcing it means editing a converter file and a second cold run to undo it (each payload rebuild about 5 minutes, plus `SARP_CACHE_PACK_KEEP_LOOSE=1`). | Run the compare with the next NIF payload or manifest bump. | OP11.7 |
| W298 | CT1 (compile time, 2026-12-20): SARP `scripts/material_program_compile_time.py` times programs from the build's generated `MaterialsPrograms/` (generator 20). Those files lack `kFitOpCount` (generator 21), so the harness inserts it into its staged copies (the last plan's `kFitPlanStart`, which equals the op count) instead of regenerating; it copies the generated `MaterialsKinds/` because the build root's copy is stale (no extension kinds); and its path-traced closest-hit variants (`pt`, `pt-opaque`) omit the provider slot defines the store passes. Regenerate programs (any SARP preprocess or the content generator) to drop the patch. |
| W300 | CT2 (2026-12-21): the preprocess's longest-first order uses estimated costs, not measured ones: an evaluation variant is its program's text size, x2 for Reyes, x1.5 with the debug views, x1.25 voxel, x9/8 RVT telemetry; a raster pipeline counts as one average evaluation variant, a coverage bucket's as a quarter; a path traced closest hit is its program's text, x2 when it transmits. The new schedule (one ordered loop for evaluation, compose, forward and coverage pipelines; the closest hits in a second lane from the start) was not timed. | Owner rule (no broad baselines): a cold subset preprocess still compiles each program's closest hit per union, ray hit variant and lens set, about 8 s to 2 min each (CT2's harness: 7.3 s and 114 s for two programs). | Log each compile's time in the preprocess and fit the weights; time the schedule on the next preprocess that is cold anyway. |
| W301 | CT2 (2026-12-21): with `BR_RT_PIXEL_WATCH` on, the path tracer's main library and every program closest hit compile with `PATH_TRACE_WATCH=1`, which the preprocess does not compile unless it ran with the variable: a debug session compiles its closest hits on demand (no-on-demand-compiles exception for a debug tool). | The watch costs registers and DXC time; normal builds compile without it (D199). | If watch sessions become routine: run the preprocess with the variable set. |
| W302 | CT2 (2026-12-21): tbbmalloc.dll is copied beside the renderer's executables (`SyncTbbRuntime.cmake`: `BasicRenderer.exe`, its tests and tools in the runtime folder), but the GPU test harness (`tests/SlabGpuHarness.h`: `MaterialsCodegenGpuTests`, `MaterialsSurfaceGpuTests`, the Slab GPU tests) makes its own DXC with `DxcCreateInstance`, on the process heap. | Out of CT2's scope; those tests compile one shader per program and are not the preprocess's path. | If those tests' wall time matters: create their DXC with `DxcCreateInstance2` on tbbmalloc, as PSOManager does. |
| W303 | CT7 (2026-12-21): pruning judges the offline compile's own generated folder and the archive. A renderer that runs from another folder (SARP's deployed `Renderer/generated/MaterialsPrograms`, 637 files, 9 MB) keeps the program files it wrote; nothing deletes them. The demo and SARP's preprocessor share the build's generated folder but not the archive, so each prunes the other's copies there once unwanted for a day; they are restored or written again on use. | The runtime writes nothing at start that would need the policy, and the files are small. | `PlanPrune` at a renderer's start over its own folder, or a clean on deploy, if the folder grows. |
| W304 | AP2 (2026-12-21): four texts still cite header paths from before the move: the first lines of the generated `slabKinds.hlsli` and `slabRegisteredKinds.hlsli` (`SlabCore/SlabKinds.h`; `GenerateKindsHlsl`, `GenerateRegisteredKindsHlsl`), the first line of the generated coverage and overlay dispatch files, which are named by their content (`Materials/ProgramSourceStore.h`; `ProgramSourceStore.cpp`), and a comment in `Plugins/ExampleMaterialProviders/shaders/example_providers.mtlx` (`Materials/ProviderLibrary.h`). | The step must not change generated text or serialized data. The library document's `.mtlx.bin` stores a hash of the document, so a comment edit there changes it. | Correct the four with the next generator bump, rerun `SlabSurfaceTests` with `SLAB_WRITE_KINDS_HLSL=1` and `MaterialsProviderLibraries` on the example library. |
| W305 | AP3 (2026-12-21): three parallel loops of `ORGMaterials::Core` do not go through `slab::ParallelFor`, so a host's executor does not run them: `BakeCoverageMask` (`MaterialCoverage.cpp`; its own threads, `CoverageMaskOptions::threads`), and the table builders of `SlabTables.cpp` and `SlabReference.cpp` (`std::execution::par`). | The step covered `ParallelFor` alone. BasicRenderer reaches only `BakeCoverageMask`, from a demo command that blocks either way; the other two serve tests and the bake tool. | Route the three through `ParallelFor`, and drop the `threads` option. Compare the masks and tables byte for byte. |
| W306 | API pass gate preparation (2026-12-21): the gate runs a pre demo exe as a patched copy (`pre/BasicRenderer_documents.exe`; `point_exe_at_documents` in `scripts/materials_gate.py`): the two source tree paths compiled into it (D214) are overwritten in the file with paths into the bundle, relative to the runtime folder and filled to the same length with repeated slashes. | The pre exe is already built and has no option for its libraries; the source tree must not be swapped under a running gate. A path the harness does not know, or one too short, stops the run. | Have the demo read its library folders from the environment (or from its staged `MaterialsShaders/mtlx` and `TerrainShaders`), and drop the patch once every pre bundle in use has that. |
| W307 | D198 (2026-12-21, fixed; the same cause as D150, whose cap W210 is removed): a compute pipeline that needs more than about 5.5 KB of local memory a thread (arrays indexed at run time, plus the driver's spills) removes the device on the RTX 5070 Laptop (driver 621.14) when it is bound on one queue while another queue has work in flight, even with a dispatch of no groups. Reason 0x887A0005, no TDR event; DRED (`SARP_D3D12_DRED=1`) gives no breadcrumb and no page fault; the debug layer hides it. Reproduced in a small D3D12 program with a synthetic kernel (5376 B passes, 5632 B removes the device, with any groupshared size) and with the shader store's own `ComposeFormCS` builds. The groupshared cap (W210) only moved the spills. The form pass now keeps one form (`surfaceComposeClosure.hlsli`): 5184 to 1992 B of arrays, about 290 to 150 MiB reserved. **Guard (2026-12-21):** every real compile of a compute shader measures the local arrays of its final DXIL and logs a warning above 4 KB (`ComputeLocalArrayWarning`, limit `kComputeLocalArrayWarningBytes`, `ORGModuleServices/ShaderReflection.h`; called by `PSOManager::CompileShader` and ORG's `ShaderCompiler`); it never fails a compile, changes no store key, and a store hit does not pay for it (alone, over 313 compute shaders: median 1.5 ms, mean 4.8 ms, largest 130 ms). SPIR-V is not covered. `ORGShaderLocalArrays <store folder>` measures what a store holds. A run over both whole stores found 41 compute artifacts above the limit, none of them current (no variant record with today's sources, not protected): `ComposeFormCS` (25, to 5204 B), `EvaluateMaterialGroupCS` (6, to 6124 B), `HairSimulateCosseratCS` (5, 5604 B), `HairSimulateRodTieredCS` (6144 B), `ComposeOverlayCS` (4464 B), `ComposeFieldCS` (65536 B) and `CLodDeepVisibilityResolveCS` (2, to 4460 B). The earlier sampled scan had found none above 3.3 KB. Not tested: whether other stages have the limit; the largest are 2600 B (pixel), 108 B (vertex), 0 (mesh) and 5548 B in one ray tracing library function. **Do not run the reproduction beside other work:** the PC blue-screened (bugcheck 0x3B) while a loop of such probes ran beside a build (2026-12-21); the cause is not proven. | A driver limit found by experiment, not documented; the threshold may differ on other GPUs and drivers. | The compile-time warning guards it; retire both if a driver fixes it. |
