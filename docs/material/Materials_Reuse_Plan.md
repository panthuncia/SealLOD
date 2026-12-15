# Materials module reuse: plan

Written 2026-12-08, after the [module extraction](Materials_Module_Plan.md) (its stages 0-12). That plan moved the slab material
system into `Plugins/Materials` and made the boundary audits strict. This plan makes the module reusable by another
OpenRenderGraph application **without reproducing BasicRenderer's internals**, using the ClusterLOD module
(`Plugins/ClusterLOD`) as the reference for how a complex module meets its host.

Each stage fits one working session and leaves the tree building with no regressions in its exit checks.

## 1. Where the split stands

The audits pass because every include crosses through a prefix. Semantically, though, the module's shaders still depend on
BasicRenderer: `MaterialsHost/materials_inputs.hlsli` includes `structs.hlsli`, `cbuffers.hlsli`, `vertex.hlsli`,
`materialFlags.hlsli` and eight more BasicRenderer headers, and the module's code reads what they define.

| # | Gap | Evidence | CLod's answer |
|---|---|---|---|
| G1 | **The material parameter layout is BasicRenderer's.** The module's row, `SlabMaterialInfo`, holds only program, topology and kind. Every factor and texture index `materialInputs.hlsli` samples comes from BasicRenderer's rows. | `materialInputs.hlsli` reads `MaterialInfo` (20 uses), `OpenPBRMaterialInfo` (20) and `MaterialEvalInfo` (15) from `structs.hlsli`, BasicRenderer's `MATERIAL_*` flags (`materialFlags.hlsli`), `PSO_*` compile defines (BasicRenderer's `MaterialCompileFlags`) and `VISUTIL_*` macros. The rows are built in `Material.cpp`/`MaterialManager.cpp`. | The scene interface returns CLod's own types (`ClodDrawRecord`, `ClodInstanceTransform`, `clodSceneTypes.hlsli`), "whatever the host's rows look like". |
| G2 | **The module encodes the surface; BasicRenderer decodes it.** | `LoadSlabLightingSurface`, `BuildSlabLightingSurface`, `BuildSlabMaterialSurface`, the F90 rule, view facing and the coat/fuzz layer assembly are in BasicRenderer's `shaders/Include/slab/slabLighting.hlsli` (359 lines, on `FragmentInfo`). Slab tile classification (`slabTileClassify.hlsl`, `SlabTileClassificationPasses.h`) is BasicRenderer's, though the module owns its resource names. | CLod owns everything from a visibility key to the geometry sample (`ClodFetchVisKey`, `ClodFetchSurface`); the host only reads its fields. |
| G3 | **Resources are bound through HLSL glue, not logical names.** | `materials_surface.hlsli` is a switch from target ids to `Builtin::Surface::*`; the module's own row (`Materials::Rows::Slab`) is read through the host's `MaterialsHostLoadSlabRow`. | CLod's shaders read logical names (`CLodIn::*`) and the host binds them with `org::ModuleBindings`; slot aliases make the host's declarations answer to them. |
| G4 | **No single integration point.** The host wires about ten things by hand: prefixes, table upload, the 8 classification buffers and 3 tile buffers, surface target creation, the seven passes in order, the write interface, kind-registration closing, a `DeclareClosureLighting` call per lighting pass. | `RenderGraphBuildHelper.h`, `BrMaterialEvaluation.cpp`, `SlabLookupResources.cpp`, `BrModuleShaderRoots.cpp`, `BrModuleHost.cpp`. | One `clod::CLodHostServices` install, `MakeCLodExtension`, passes placed against anchors the host binds (`clod.visibility-read`). |
| G5 | **Host fields in module types.** | `MaterialInputs` carries about twenty `terrainRvt*` debug fields; the evaluation's host-facing macros are named `VISUTIL_*` (BasicRenderer's visibility-utility shaders). | CLod's types carry no host fields; host data goes through the host's own structs. |
| G6 | **The CLod-to-Materials glue is in BasicRenderer.** An application using both modules rewrites it. | `shaders/Include/materials/clod*.hlsli` (about 2,400 lines; `clodResolveCommon.hlsli` 627, `clodMaterialUvs.hlsli` 507) and `BrMaterialEvaluation.cpp`'s hand declarations of CLod's visible-cluster, side-band, dice-queue and tessellation-table buffers. Much of it is generic: CLod's geometry sample into a `MaterialGeometrySample`. | — (the first pair of modules that compose) |
| G7 | **Nothing proves reuse.** No plain-ORG sample; the GPU tests build only in BasicRenderer. | `Plugins/Materials/README.md`. | Hair's acceptance was `Plugins/Hair/samples/PlainOrgHost` against a golden file. |

What already holds and is **not** reopened: publication and residency stay in the host (MM2), texture streaming stays in the
host behind `materials.textures` (MM3), the light loops stay in the host (MM4), raster buckets stay in the host (MM10), the
`sarp.surface.*`/`br.surface.slab-*` resource strings do not change (MM8), and the module's C++ speaks `slab::SlabGraph`, never
`MaterialDescription` (MM9).

## 2. Decisions

The owner asked for the plan and its implementation in one go (2026-12-08); these are taken on that basis, each with its reason.

| ID | Decision | Why |
|---|---|---|
| R1 | **The module owns the material parameter rows.** `MaterialGpuTypes.h` gains the shared C/HLSL rows for what material evaluation reads (today's `MaterialInfo`, `OpenPBRMaterialInfo`, `MaterialEvalInfo`, under module names), the material flag bits and the texture-slot table. BasicRenderer's `ShaderBuffers.h` and `structs.hlsli` alias them, as `PerMaterialSlabCB` already aliases `SlabMaterialInfo`. | G1. A second host must not have to reproduce BasicRenderer's layouts. Aliasing keeps BasicRenderer's (and SARP's) names compiling unchanged. |
| R2 | **The host still builds and publishes the rows (MM2), from a module-defined input.** The module adds `materials::MaterialParameters` (factors, texture bindings with sampler, streaming id, UV set and transform, flags) and `PackMaterialRows(parameters)`. BasicRenderer's `Material.cpp` maps its description to `MaterialParameters`. | A second host fills a plain struct instead of learning the row packing; BasicRenderer keeps its asset model (MM9). |
| R3 | **The evaluation's feature key is the module's.** The `PSO_*` defines `materialInputs.hlsli` reads become module-owned `MATERIAL_FEATURE_*` defines, with a C++ `materials::EvalFeatures` bit set and `FeatureDefines(features)`. BasicRenderer's `MaterialCompileFlags` maps onto them in its `programDefines`; geometry and raster bits stay BasicRenderer's. | G1. The material half of the key is material semantics; the geometry half (vertex layout, skinning, Reyes) is the host's (MM5, MM10). |
| R4 | **Surface decode moves into the module.** The module adds `MaterialSurfaceSample` (what the planes decode to), `MaterialsLoadSurfaceSample(pixel)`, `MaterialsSurfaceSampleFromInputs(MaterialInputs, ...)` and `MaterialsBuildSlabSurface(sample, v, out SlabSurface)`, carrying today's F90 rule, view facing, and coat/fuzz/glint/kind assembly. BasicRenderer's `slabLighting.hlsli` keeps only the `FragmentInfo` adapter and the IBL loop. | G2. Encode and decode are one format and must live together. IBL is lighting (MM4): the environment, prefiltering and AO are the host's. |
| R5 | **Slab tile classification becomes a module pass**, built like `evaluation::Pass`. | G2. It reads only the slab header the module writes, and the resource names are already the module's. |
| R6 | **Module shaders read logical names; the host binds.** `Materials::Surface::*`, `Materials::Rows::*` and the tables are read directly by the module. BasicRenderer binds them to its resources with `org::ModuleBindings` (slot aliases), as CLod binds `CLodIn::*`. The `materials_surface.hlsli` switch and `MaterialsHostLoadSlabRow` go. | G3. One mechanism for every module; no per-host HLSL for plain resource lookup. |
| R7 | **One integration point: `materials::MakeMaterialsExtension(options)`.** It creates the lookup tables (through ORG's upload service), the classification and tile buffers (sized from `options.binCapacity` and the render resolution) and the surface targets; builds the passes; places them against the anchors `materials.visibility-ready` and `materials.surface-lighting` which the host binds; and exports `materials.surface-ready`. `materials::HostServices` holds the module host, the shader directory and the host callbacks (today's `Options`). BasicRenderer's hand wiring goes. | G4, following `MakeCLodExtension`/`CLodHostServices`. |
| R8 | **The kind registry stays process-wide.** | Registered kinds are code compiled into every material shader, and the shader store is per process. `materials::System` (extraction plan §3.1) is not built; the extension holds per-renderer state. Revisit if a process ever hosts two renderers with different kind sets. |
| R9 | **Host data in module types goes through host hooks.** `MaterialInputs` loses its `terrainRvt*` fields; a host adds its own through `MATERIALS_HOST_INPUTS_FIELDS` (empty by default), which BasicRenderer defines for its terrain debug. `VISUTIL_*` macros the module reads become `MATERIAL_EVAL_*`. | G5. Keeps the module type clean without breaking BasicRenderer's debug views. |
| R10 | **A CLod adapter ships with the materials module**: `Plugins/Materials/adapters/CLod/` (target `ORGMaterials::CLodAdapter`, shader prefix `MaterialsCLod/`). It depends only on both modules' public surfaces. It holds the generic part of the CLod-to-Materials glue: a CLod geometry sample into a `MaterialGeometrySample`, UV sets and their derivatives, and the C++ that declares CLod's per-build buffers for evaluation. BasicRenderer keeps what is its own (its material record table, `PerMeshBuffer`, terrain, debug payloads). | G6. A third repository is not worth it for the glue alone; the adapter is optional and has its own audit. |
| R11 | **Acceptance is a plain-ORG sample**, `Plugins/Materials/samples/PlainOrgHost`, headless D3D12 like Hair's. It has analytic geometry (a visibility buffer of spheres written by its own pass), no streaming (the textures interface's no-streaming form), a handful of materials (rough dielectric, metal, textured, coat, fuzz, glint, one registered kind), the module's evaluation and surface decode, and a tiny directional light loop. It compares against `golden.json`. It includes no BasicRenderer file. | G7; the bar Hair set. |
| R12 | **The full sample comes last; a symbol ratchet comes first.** `MaterialsHostSymbolAudit` counts the BasicRenderer-defined identifiers the module's shaders use (row types, `FragmentInfo`, `PSO_*`, `VISUTIL_*`, `terrainRvt*`, BasicRenderer's flag macros) and fails if the count rises. Stage 8 drives it to zero. | Building the sample first would mean rewriting its host glue at every stage. The ratchet gives the same pressure for less work. |

## 3. Stages

**Builds:** `cmake --build build/ninja-renderer-host --target <targets>` from the SARP root with `BasicRendererDemo` and the tests named
explicitly (`--target BasicRenderer` builds only the library). Never `build.cmd` before stage 9: it deploys to Skyrim.
`SARPRendererHost` builds compile-only (`SARP_SKYRIM_DIR` empty) wherever a stage touches shared headers or shaders SARP compiles.

**Scenes:** `Scripting/Scenarios/Materials/MaterialBaselines.cs`, layouts `fixtures`, `gltfext`, `glint` and `kinds` (the last
with the example kind registered: `BR_EXAMPLE_MATERIAL_KINDS=1` then, at startup since OP8.1), in `deferred_vsm`, `stochastic` and `pathtraced`, plus `Scripting/Scenarios/hair/hair_single.cs`.
Each run is under 60 s. Compare with `material_image_compare.py` and per-object means against stage R0's two warm runs. Path
tracing differs run to run more than raster (extraction plan, trap 8); compare it over two runs. The demo exe is
`BasicRenderer/BasicRenderer/RelWithDebInfo/BasicRenderer.exe` (the runtime directory's own copy is stale); run from a private
runtime directory when another session is using the shared one.

**Exactness:** stages R1, R3, R4 and R6 change no arithmetic and should be identical within raster noise. Stage R2 moves
arithmetic unchanged; it is also identical within noise.

| Stage | Work | Exit checks |
|---|---|---|
| **R0. Baselines and ratchet** | Rebuild the scene wrappers in the session scratchpad (the old ones are gone). Capture the scene set twice, warm. Add `MaterialsHostSymbolAudit` (R12) beside `MaterialsModuleOwnBoundaryAudit` as a ratchet, and record its starting count here. | Ratchet passes and prints its count. Slab suite and the materials audits pass. Baselines recorded with repeat noise. |
| **R1. Logical bindings** (G3, R6) | Module shaders read `Materials::Surface::*` (new names in `SurfaceContract.h`, one per plane) and `Materials::Rows::*` directly. BasicRenderer binds the surface names to its `Builtin::Surface::*` resources and its published rows to `Materials::Rows::*` through `org::ModuleBindings`. Delete `materials_surface.hlsli` and `MaterialsHostLoadSlabRow`. Update `SARPContributorAbiAudit` if it reads them. | Scenes identical. `PipelineRecipeTests`, schedule unchanged. Ratchet falls or holds. |
| **R2. Surface decode and tile classification** (G2, R4, R5) | Add the module's `materialSurfaceDecode.hlsli` with `MaterialSurfaceSample` and the three functions of R4. Move the arithmetic out of `slabLighting.hlsli` unchanged. BasicRenderer's deferred, specular IBL, stochastic, forward, ray-traced reflections and path tracer go through it via the `FragmentInfo` adapter. Slab tile classification becomes `materials::tiles::Pass` with its shader under `MaterialsShaders/`. | Scenes identical in every mode, including forward/OIT `glass_*` and path tracing over two runs. Slab GPU tests. `SlabKindGenericGpuTests`. Ratchet falls (`FragmentInfo` leaves the module). |
| **R3. Host hooks in module types** (G5, R9) | Remove `terrainRvt*` from `MaterialInputs`; add `MATERIALS_HOST_INPUTS_FIELDS`; BasicRenderer defines it for the terrain debug views. Rename the `VISUTIL_*` macros the module reads to `MATERIAL_EVAL_*`; BasicRenderer's program defines set them. | Scenes identical; terrain debug views compile (CLod shader matrix). Ratchet falls. |
| **R4. Parameter rows and feature key** (G1, R1-R3) | Move `MaterialInfo`, `OpenPBRMaterialInfo`, `MaterialEvalInfo`, the material flag bits and the texture-slot ids into module-owned shared C/HLSL headers; BasicRenderer aliases them. Add `EvalFeatures`/`FeatureDefines`; `materialInputs.hlsli` reads `MATERIAL_FEATURE_*`; BasicRenderer maps `MaterialCompileFlags` onto them. Add `MaterialParameters`/`PackMaterialRows`; `Material.cpp` builds its rows through them. The host's `materials_inputs.hlsli` keeps only loads and the frame. May be split into R4a (types), R4b (features) and R4c (parameters) if one session is not enough. | Scenes identical (pipeline keys may change: judge on a warm rerun). `MaterialEvalVariantTests`, `SlabLoweringTests`, `MaterialOwnershipGuardTests`, `BasicRendererPublicHeaderSmoke`, `SARPRendererHost` and `SARPPreprocessor` build. New module CPU test: `PackMaterialRows` against the rows BasicRenderer built before, for the fixture materials. Ratchet near zero. |
| **R5. Extension entry point** (G4, R7) | `materials::HostServices`, `MakeMaterialsExtension`, the anchors, and module-created tables, classification and tile buffers and surface targets. BasicRenderer replaces its wiring with one install and anchor bindings. `README.md`'s host checklist becomes "install services, bind anchors, implement the `MaterialsHost/` interfaces". | `PipelineRecipeTests`, schedule diff (same passes in the same order), scenes identical, warm runs compile nothing new. |
| **R6. CLod adapter** (G6, R10) | `Plugins/Materials/adapters/CLod/`: the generic part of `clodResolveCommon.hlsli`/`clodMaterialUvs.hlsli`, and the declaration helper for CLod's per-build buffers. BasicRenderer's files shrink to their BasicRenderer-specific parts. The adapter has its own audit (includes only `MaterialsShaders/`, `CLodShaders/`, `ORGModuleServices/` and the two modules' public C++). | Scenes identical; CLod shader matrix compiles; audits pass. Report the line counts moved. |
| **R7. Fallback host interfaces** | Module fallbacks for each `MaterialsHost/` interface (no streaming, no debug, rows from the module's `Materials::Rows::*`), as `Plugins/Hair/shaders/fallback`. A CMake test compiles the module's entry shaders against only the fallbacks with DXC. | The compile test passes. `MaterialsHostSymbolAudit` at zero and made strict. |
| **R8. Plain-ORG sample** (G7, R11) | `Plugins/Materials/samples/PlainOrgHost` as R11, with `golden.json`, deterministic, registered as a ctest that returns 77 without suitable hardware. Docs: the module README, `renderer-architecture.md`'s materials paragraph, this plan's status. | The sample passes against its golden twice in a row; it includes nothing from BasicRenderer (its own audit). Full material test set green. |
| **R9. SARP** | `build.cmd 16` (deploys), preprocess, SaveLab raster+stochastic and path-traced runs; grass and terrain checked. | Stable runs; counts equal to the extraction plan's stage 12 (`material_backend_sarp_static_slab` and the header coverage); lit means within a same-generation run. |

## 4. Risks and traps

1. **Pipeline keys change when declaration order or defines change** (R1, R4, R5): the first run recompiles and can exceed 60 s. Judge on a warm rerun.
2. **SARP compiles BasicRenderer shaders at run time** (grass includes `surfaceContributor.hlsli`). Breakage there shows only in stage R9 unless the CLod shader matrix (`scripts/sarp_compile_clod_shaders.py`) covers it; run it after each shader stage.
3. **`structs.hlsli`/`utilities.hlsli` edits recompile about 125 shaders**; a `materialInputs.hlsli` edit makes the path tracer's pipeline rebuild take about 95 s.
4. **Module shaders are staged copies**; rebuild the staging target after a shader edit.
5. **BasicRenderer's runtime `shaders` directory is a symlink to the source tree**: an edit reaches running sessions. Another session (hair) may be using the shared runtime directory and GPU; use a private runtime directory and discard VRAM-starved runs (DLSS skipped for memory pressure).
6. **Ownership rules of the material store** (SARP `docs/material_publication.md`): stage R4's `PackMaterialRows` must not move row building into a registry critical section. `MaterialOwnershipGuardTests` and the log's guard lines are the check.
7. **Generated `BuiltinResources.h` and the `sarp.surface.*` names** are SARP's contract (`SARPContributorAbiAudit`). R1 adds logical names; it does not rename the resources.

## 5. Status

**Paused 2026-12-08** before R0 finished: decisions R1-R4 would fix the OpenPBR-shaped model in the module. See
[Materials_System_Gaps.md](Materials_System_Gaps.md) §3.3 before resuming.

| Stage | Status |
|---|---|
| R0 | Not started |
| R1 | Not started |
| R2 | Not started |
| R3 | Not started |
| R4 | Not started |
| R5 | Not started |
| R6 | Not started |
| R7 | Not started |
| R8 | Not started |
| R9 | Not started |
