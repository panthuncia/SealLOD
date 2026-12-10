# Material overhaul OP0: findings for §16 items 4, 5, 6, 11, 14, 16 and 19

Read-only investigation, 2026-12-08, for [Materials_Overhaul_Plan.md](Materials_Overhaul_Plan.md) §16. Nothing was built
or run. Each section says what the code does today, what the plan needs, what constrains it, and a rule the plan can
adopt. Paths are relative to the BasicRenderer repository unless they start with `SARP:` (the parent repository).
Statements marked **guess** were not confirmed in code or on hardware.

## Item 4: programs created at run time

### Today

- **Include prefixes are one process-wide table.** `org::services::RegisterShaderIncludePrefix`
  (`ORGModuleServices/src/Programs/ShaderIncludePrefixes.cpp:40`) serves both the renderer's PSOManager and ORG module
  pipelines (`ORGModuleServices/src/Modules/DefaultModulePipelineService.cpp:185`, `:375`;
  `ORGModuleServices/src/Programs/ProgramBuild.cpp:50`, `:93`).
- **Every variant key covers the whole prefix table.** `MakeShaderStoreKeys` adds each `prefix + directory` to the
  variant key (`BasicRenderer/src/Pipeline/PipelineState/PSOManager.cpp:631-638`). A prefix added mid-run re-keys every
  later compile and breaks offline manifest replay. That is why `br::RegisterRendererShaderIncludePrefixes`
  (`BasicRenderer/src/Integrations/BrModuleShaderRoots.cpp:48-97`) registers every linked module's roots up front, called
  from `PSOManager::initializeShaderCompiler` (`PSOManager.cpp:792`) before the compiler exists.
- **Generated kind dispatch** is closed in the same function (`BrModuleShaderRoots.cpp:77-96`):
  `slab::CloseKindRegistration()`, then either the module's staged stub or
  `SourceRoot()/generated/MaterialsKinds/slabRegisteredKinds.hlsli`, written by `materials::WriteRegisteredKindsHlsl`
  only when its text differs (`Plugins/Materials/src/MaterialKinds.cpp:64-82`). Registration after that throws
  (`Plugins/Materials/include/Materials/MaterialKinds.h:35-37`).
- **Store keys.** The variant key is: BRSL rewrite version, DXC argument fingerprint, compiler DLL content hash, format,
  stages and entry points, the source paths relative to the executable folder, the defines in order, and the prefix
  table (`PSOManager.cpp:586-646`). Include folders are left out; the dependency record covers what was read.
- **File contents are snapshotted per generation.** The store hashes each file once per generation
  (`ORGModuleServices/include/ORGModuleServices/ShaderStore.h:17-19`, `:208-210`). A generation moves only on reload
  (`br::shaderstore::BeginGeneration`, called at `PSOManager.cpp:135` and `:2330`). So a file rewritten mid-run without a
  new generation is validated against its old hash: the store can return the old artifact. **A root's content must not
  change mid-run.** A new file name is fine: it is hashed on first read.
- **In-memory sources exist.** `br::shaderstore::SetGeneratedSource(name, text)`
  (`BasicRenderer/src/Pipeline/ShaderCompilation/RendererShaderStore.h:84-90`, used by the lens polynomial,
  `BasicRenderer/src/Camera/Lens/LensManager.cpp:431-439`). The include handler finds them by file name in any folder,
  with no dependency record (`PSOManager.cpp:356-366`). The define must carry the content hash. Requests whose define
  values contain `generated/` are **not written to the compile manifest** (`PSOManager.cpp:1667-1683`), because the
  offline preprocessor cannot reproduce them.
- **Async compile.** Evaluation programs are module pipelines requested by key (`materials::evaluation::ProgramCache`,
  `Plugins/Materials/include/Materials/MaterialEvaluation.h:120-136`), built asynchronously. The Evaluate pass skips any
  program not `Ready()` (`Plugins/Materials/src/MaterialEvaluation.cpp:160-168`): that bin's pixels get no surface write
  this frame. There is no proxy today. Other on-demand paths: `PSOManager::TryGetRayTracingPipeline` and
  `TryGetComputePipeline` (`PSOManager.h:100-106`), both null until built.
- **Ray tracing state objects** are created whole. The RHI can set `ALLOW_STATE_OBJECT_ADDITIONS`
  (`BasicRHI/rhi_dx12.cpp:2051-2054`), but nothing calls `AddToStateObject`.

### What the plan needs

§4.2 wants generated sources under a module root registered before any compile, keyed by content, compiled async with
a proxy, and offline compilation through the compile manifest.

### Constraints found

1. Roots are startup-only (key stability). Content under a root must be write-once (snapshot semantics).
2. `SetGeneratedSource` is the wrong carrier for programs: it is excluded from the manifest, so warm runs could never
   be compile-free.
3. A define value containing the substring `generated/` silently drops the request from the manifest. The existing
   `MaterialsKinds/` root lives on disk under `generated/`, but it is reached through its prefix, so its defines do not
   contain that substring. A program include named `"generated/..."` in a define would trip the check.
4. Paths in the store are relative to the executable folder (`RendererShaderStore.h:14-18`), so the preprocessor and the
   deployed renderer share artifacts only if both have the same file under the same relative path with the same bytes.
5. Proxy by coalesced parent: the parent program reads its constants in its own layout. A child instance's block is in
   the child's layout. Unless the layouts nest (the child's slots at the same offsets in the parent's block), the parent
   cannot read the child's instance. Today's skip-if-not-ready leaves stale target contents for the bin.

### Recommended rule

> Superseded in part by the OP5 owner decision of 2026-12-10 (`Materials_Cutover.md` §4, "Streaming feedback"):
> the library writes one footprint per (instance row, coordinate base) and exports per-role metadata; the host maps it to
> textures. There is no per-sample feedback in the library, including explicit-level samples.

- **Form.** A generated program is a content-addressed file: `MaterialsPrograms/p_<programHash>.hlsli`, under one root
  (`SourceRoot()/generated/MaterialsPrograms`) registered in `br::RegisterRendererShaderIncludePrefixes` with the other
  module roots. The evaluation program's define names it through the prefix (`MATERIAL_PROGRAM="MaterialsPrograms/p_….hlsli"`),
  never as `generated/…`. A file is written once, never rewritten, before the first request that names it. Generation is
  deterministic from the program's canonical form, so the preprocessor and the renderer write identical bytes; the
  renderer writes a missing file from its registry before requesting the pipeline. Not a virtual source, and not
  restricted to the preprocessor: the preprocessor precompiles the known set, and anything new at run time compiles the
  same way and enters the manifest.
- **Async and proxy.** A program enters a bin only when its pipeline is `Ready()`. Until then its instances bin to the
  **proxy program**: one built-in program, always compiled, that writes a constant slab from a small proxy block in the
  instance row (albedo, roughness, F0, emission, normal from geometry) the compiler fills from instance mean values. A
  coalesced parent may serve instead only when the child's layout is a prefix-compatible subset of the parent's; the
  compiler records that relation, otherwise the constant proxy is used. The per-frame bin list is the hand-off: the
  host's `frame()` substitutes the proxy key for a bin whose program is not ready.
- **What a registry change invalidates.**
  - Closure, cover and variant kinds: startup-only, as today. A kind change is a restart.
  - Include roots: startup-only.
  - A provider registered mid-run: changes the identity of exactly the programs whose unbound-name list holds its name
    (§3.3). Those get new hashes, new files and new pipelines; old pipelines are dropped when unreferenced. No other
    program's key changes, because the prefix table and existing files are untouched.
  - A provider's version or HLSL change mid-run: same as above for programs bound to it. Its HLSL file must itself be
    content-named or under a root whose files are never rewritten.
  - Path tracer: any change to the program set needs a new state object and shader table, built async
    (`TryGetRayTracingPipeline`); the old table stays in use, with unknown programs routed to the proxy hit group
    (item 16).

## Item 5: animated and per-object material values

### Today

- **SARP sends no animated material values.** The wire format has no material event: `EventType`
  (`SARP:src/Shared/Protocol/SceneProtocol.h:289-302`) covers objects, transforms, poses, lights and camera. Material
  values travel only in `MaterialBinding`s attached to an object upsert (`SceneProtocol.h:42-58`, `:134-181`;
  `SARP:src/SkyrimPlugin/SceneCapture/SceneEventWriter.cpp:106-112`).
- **Capture reads static values once per gather** (`SARP:src/SkyrimPlugin/SceneCapture/SceneStateStore.cpp:957-1060`):
  `QMaterialAlpha` or `materialAlpha` as opacity, alpha test threshold, specular, glossiness, texture paths; effect
  shaders' base colour. No controller is read. Lighting shaders' emissive colour and multiplier are not captured.
- **UV transforms are sent as identity.** `ToProtocolMaterialBinding` sets every `textureCoordinates[].transform` to
  identity (`SARP:src/SkyrimPlugin/SceneCapture/SceneProtocolCodec.cpp:214-216`). The NIF's static UV offset and scale are
  extracted by BRNifly (`BRNifly/src/main.cpp:633-677`, emitted at `:1829-1851`) but nothing in SARP or BasicRenderer
  reads those JSON fields.
- **Per-object values become separate materials.** The renderer host interns a runtime binding by a key that includes
  base colour, emissive, roughness, metallic, opacity and cutoff (`SARP:src/RendererHost/Assets/MaterialBridge.h:345-360`).
  An object whose alpha differs gets its own material row.
- **Static per-reference overrides** are texture-set swaps (`recipe::MaterialOverride`:
  `BasicRenderer/include/BasicRenderer/StaticImport/StaticSceneRecipe.h:71-79`), producing a material variant per
  override hash. They change textures, not values.
- **BasicRenderer per-instance data** has no material values: `PerObjectBuffer` and `PerInstanceTransformBuffer` hold
  matrices, flags and a stable id (`BasicRenderer/shaders/Include/structs.hlsli:422-452`). A mesh instance can point at
  another material row (`materialSlotBase`: "the mesh's own, an override's or a palette's", `structs.hlsli:440-442`).
- **Run-time edits** go through the material store's journal (`MaterialManager::JournalMaterialRow`,
  `BasicRenderer/src/Integrations/Materials/Store/MaterialManager.cpp:1965`); the only public edit is
  `Renderer::EditMaterialBaseColor` (`BasicRenderer/include/BasicRenderer/Renderer.h:192-193`).
- **Time.** `PerFrameBuffer` has `deltaTime` and `frameIndex` (0-64), no absolute time
  (`structs.hlsli:61-110`).

What Skyrim content animates (from the NIF format, not from SARP code): `NiTextureTransformController` (UV offset,
scale, rotation: water, lava, waterfalls, magic effects), `BSEffectShaderPropertyFloatController` and
`ColorController` (emissive multiplier and colour, alpha, UV offset and scale on effect shaders),
`BSLightingShaderPropertyFloatController` and `ColorController` (emissive multiplier and colour, alpha, UV offset and
scale on lighting shaders), and alpha-test-threshold controllers. Per object at run time: fade alpha (LOD fades, actor
fades), hair and skin tint, and effect shader overrides applied by spells.

### What the plan needs

§4.1 stage 3 makes every non-structural constant an instance slot in a journaled block. A per-frame rewrite of blocks
would push controller values through the journal every frame, and per-object values would multiply material
instances.

### Recommended rule: three slot classes

| Class | Holds | Written | Published as | Read in the kernel as |
|---|---|---|---|---|
| **Material constant** | Everything authored per material: factors, cutoffs, static UV transform, texture roles | On load or edit | The instance's constant block, journaled (§5.2) | `instanceConstants` |
| **Per-frame dynamic** | Values driven by a controller or by time, shared by every object that uses the material: UV offset/scale/rotation from a texture transform controller, emissive multiplier and colour, alpha, cutoff | Every frame the controller runs | A small per-frame buffer of dynamic records, double-buffered by frame, not journaled. The instance row holds a dynamic-record index (or none). | `MaterialsDynamic(index).slot[k]`, an external value provider of shape *resource view* with domain `Surface` |
| **Per-instance** | Values that differ by object on the same material: fade alpha, tint, per-reference emissive, a controller instance that runs per object | When the object changes | The per-instance data the host already publishes per draw, extended with an optional small material-value record | An *instance data* provider (§3.3), addressed by the draw's instance index |

- The compiler decides the class per slot from the graph: a slot fed by a `dynamic` external declaration
  (`material.uvOffset`, `material.emissiveScale`, …) is per-frame; one fed by an `instance` declaration is per-instance;
  all other constants are material constants. The library functions for Skyrim shader types declare their animatable
  parameters as dynamic inputs with the material constant as default, so a material without a controller pays one
  presence-bit branch and no fetch.
- Dynamic and per-instance values never enter program identity and never cause journal traffic.
- Coverage class 1 must accept a UV affine transform from **any** of the three classes (item 20 of §16), since an
  animated UV transform on an alpha-tested texture is common in effects. The ray alpha test already applies a
  per-material transform today (`ClodHostRayAlphaTransparent` → `TransformMaterialUv`,
  `BasicRenderer/shaders/Include/materials/clodHostRayMaterial.hlsli:79-96`).
- SARP side (work for OP9, recorded here): capture static UV offset/scale and lighting-shader emissive at gather, add a
  per-frame material event (controller-driven values keyed by object and shape index), and stop folding opacity and
  emissive into the material intern key once they are per-instance slots. Any protocol change lands on both sides in
  one commit.

## Item 6 (with 16 and 19): ray consumers

### Inventory

All tracing goes through the CLod BVH (CLAS clusters). Ray queries use `CLodRtTrace`
(`Plugins/ClusterLOD/shaders/include/clodRayTracingHits.hlsli:93-117`), whose loop tests non-opaque candidates with
`CLodRtCandidateIsTransparent` → host `ClodHostRayAlphaTransparent`
(`BasicRenderer/shaders/Include/materials/clodHostRayMaterial.hlsli:79-96`): base colour factor × base colour alpha ×
opacity alpha against the cutoff, with the material's UV transform and a ray-cone mip. That is class 1 coverage today.

| Consumer | File | Form | Needs | Material selection |
|---|---|---|---|---|
| RT primary visibility (CLod) | `Plugins/ClusterLOD/shaders/rayTracedVisibility.hlsl:144-181` | inline query, compute | coverage; writes visibility keys, then normal binned evaluation | cluster's palette slot (`CLodRtHitPaletteIndex`, `:34-47`) |
| RT shadows (sun) | `BasicRenderer/shaders/Lighting/rayTracedShadows.hlsl:71-76` | inline query | coverage only | — |
| Stochastic DI visibility | `BasicRenderer/shaders/host/stochastic/stochastic_visibility.hlsli:37-43`, called from `Plugins/StochasticLighting/shaders/include/stochasticCommon.hlsli:374` | inline query | coverage only | — |
| Lens flare occlusion | `BasicRenderer/shaders/PostProcessing/lensFlareSources.hlsl:99-112` | inline query (`LENS_FLARE_RAY_QUERY`) | coverage only | — |
| RT reflections, trace | `BasicRenderer/shaders/Reflections/rayTracedReflections.hlsl:17-82` | inline query | coverage during traversal; writes a hit record (draw, transform, CLAS slot, primitive, barycentrics, t, cone) | — |
| RT reflections, shade | `BasicRenderer/shaders/Reflections/rayTracedReflectionShade.hlsl:31-104` | compute over hit records | full surface, lit | per cluster via the resolve; two all-features variants, terrain and not (`RayTracedReflectionsPass.h:77-96`) |
| Path tracer radiance | `BasicRenderer/shaders/PathTracing/pathTrace.lib.hlsl:277-284`, hit shaders `:647-682` | `dx::HitObject::TraceRay`, `MaybeReorderThread`, `Invoke`; closest hit + any-hit | full surface (closest hit); coverage (any-hit) | hit group per instance (general 0, terrain 2: `Plugins/ClusterLOD/shaders/rayTracingSceneBuild.hlsl:2245-2246`); material per cluster inside the one closest hit |
| Path tracer shadow | `pathTrace.lib.hlsl:296-315` | inline query in raygen (moved from TraceRay: 0.6 ms of 14.8 saved) | coverage only | — |
| BVH build (not a trace) | `rayTracingSceneBuild.hlsl:2205-2262` | compute | instance flags from up to 64 palette entries; requests ray alpha-test mips | per-row palette range |

Notes:
- **Deferred hit shading already exists for reflections**: trace writes a record, shade resolves it. What OD7 changes is
  the shade step: binned by program instead of one all-features shader per surface kind.
- **The path tracer's closest hit is all-features.** `pathTracingHit.hlsli:20-26` defines every texture `PSO_*`, and the
  resolve branches on run-time material flags (`:70-100`). Path hits trace static triangles only: no skinning, voxel or
  Reyes (`pathTracingHit.hlsli:8-10`).
- **The 14-slot palette is not a selection limit.** `uint palette[14]` in `pathTrace.lib.hlsl:630-637` is a PathWatch
  dump width. Palettes are unbounded rows from `materialSlotBase` (`Plugins/ClusterLOD/shaders/include/clodMaterialPalette.hlsli:83-90`);
  the BVH build scans at most 64 for instance flags.

### Item 16: per-triangle program selection

- **Selection is per cluster, not per triangle.** A cluster's material is descriptor word 15 (part-local slot) plus the
  portal occurrence's base, mapped through the drawing root's palette (`clodMaterialPalette.hlsli:4-12`, `:56-66`,
  `:83-90`). All triangles of a cluster share a material. So "per triangle" in §16 item 16 means "per hit cluster".
- **Hit groups are per instance.** One instance spans a palette range, so `InstanceContributionToHitGroupIndex` cannot
  name a per-program hit group.
- **`SetShaderTableIndex` is available to the compiler.** The vendored `BasicRenderer/dxcompiler.dll` is
  1.10.2605.37 and contains `HitObject_SetShaderTableIndex`, `HitObject_ShaderTableIndex`, `HitObject_ClusterID`,
  `HitObject_FromRayQuery`, `HitObject_LoadLocalRootTableConstant` and `MaybeReorderThread` (string search of the DLL).
  Path tracing compiles as `lib_6_10` (`BasicRenderer/src/Pipeline/PipelineState/PSOManager.h:53`). The Agility SDK is
  722 in every host (`BasicRenderer/src/BasicRenderer.cpp:122`, `SARP:apps/RendererHost/Main.cpp:2593`). The path tracer
  already uses `dx::HitObject::TraceRay`, `GetShaderTableIndex`, `MaybeReorderThread` and `Invoke` on this hardware
  (`pathTrace.lib.hlsl:277-318`). **Not run:** `SetShaderTableIndex` itself has not been exercised on this GPU and
  driver (guess: it works, as it is part of the same SM 6.9 SER feature set).
- **Mechanism that fits the code.** After `HitObject::TraceRay` (any-hits run during traversal from the instance's hit
  group), the raygen reads `hit.GetClusterID()`, `GetInstanceID()` and `GetInstanceIndex()`, resolves the cluster's
  material slot as `ClodFetchPathHitCluster` does, looks up the slot's program record index in a table published with
  the shader table, calls `hit.SetShaderTableIndex(index)`, then `dx::MaybeReorderThread(hit, programBits, n)` and
  `Invoke`. A slot whose program has no record in the current table uses the proxy hit group. Cost: one palette and
  descriptor load in raygen per bounce, which the closest hit does today anyway (it moves, it is not added).
- **State object growth.** New programs need new hit groups. Without `AddToStateObject` in the RHI, the state object and
  table are rebuilt async (`TryGetRayTracingPipeline`) and swapped; the path tracer already keeps the last table until a
  new one exists (`BasicRenderer/src/Lighting/PathTracing/RenderPasses/PathTracePass.h:64-110`).
- Alternative not checked: CLAS geometry index as a per-cluster hit-group selector. It would avoid the raygen lookup but
  ties program identity into CLAS builds. **Guess**; not investigated.

### Class 3 coverage in inline queries

Every inline consumer (RT visibility, shadows, stochastic, lens flare, reflection trace, path-trace shadow) calls the
same `ClodHostRayAlphaTransparent` inside the `Proceed` loop. A generated switch over class-3 programs there would put
run-time-varying code into six or more pipelines, each recompiled when a class-3 program appears.

**Recommended rule.**
- Inline queries never run per-program coverage code. They see class 0-2 only: a class-3 program must declare a ray
  fallback, either a baked class-2 mask (default) or opaque. The report counts programs on the fallback.
- Exact class 3 runs in raster and in `TraceRay` any-hit (path-tracer radiance), where a coverage hit group per
  coverage program is selected per instance or by the same lookup as above.
- Full-surface ray consumers: reflections shade from hit records through the visibility bins (OD7 confirmed: the record
  format exists). The path tracer selects per program with `SetShaderTableIndex`. Coverage-only consumers stay inline.

### Item 19: temporal readers of last frame's surface

| Reader | What it reads from the previous frame | Source |
|---|---|---|
| Stochastic DI select and denoise | its own surface history: linear depth + octahedral normal (R32G32_UInt), written by the pass itself; previous visible light lists; demodulated diffuse/specular radiance, moments, change and mixture histories | `Plugins/StochasticLighting/include/StochasticLighting/RootConstants/stochasticLightingRootConstants.h:18-37`, `:94-135`; `stochasticSelect.hlsl:304-330`; `stochasticDenoise.hlsl:1241` |
| Path tracer accumulation | accumulated radiance only | `pathTrace.lib.hlsl:185-201` |
| Upscaler / DLSS-RR | its own internal history; given this frame's guides and motion | `BasicRenderer/src/PostProcessing/Upscaling/UpscalingManager.cpp:1141` |
| VSM receiver history | shadow telemetry | `Builtin::Shadows::VsmReceiverHistory`, `BasicRenderer/shaders/deferred.hlsl:2` |
| Linear depth history | depth | `LinearDepthHistoryCopyPass` (`BasicRenderer/src/Runtime/GraphIntegration/RenderGraphBuildHelper.h:432-434`) |
| Terrain RVT | its page cache, persistent by design | `Plugins/Terrain/shaders/TerrainRvt.hlsl:48-52`, `:700` |

No pass reads last frame's slab storage (header, closure planes or records). A search for history and previous-frame
names found none in CORTAO, GTAO, the reflection passes or the materials module. Hair's surface reads
(`Plugins/Hair/shaders/interfaces/hairSurfaceRead.hlsli`) were not traced in detail (guess: this frame only).

**Recommended rule (confirms §16 item 19's proposal).** History reads use guide targets only. The record pool is
single-buffered per frame. A temporal pass that needs more of last frame's surface copies what it needs into its own
history, as stochastic lighting already does with depth and normal.

## Item 11: texture streaming feedback

### Today

- **One footprint per material evaluation.** A material evaluation opens a feedback scope and writes the finest
  footprint (log2 UV per pixel) over its UV sets, or over the three triplanar planes, to word `2·slot+1`
  (`Plugins/Materials/shaders/include/materialInputs.hlsli:1551-1586`; encoding in
  `BasicRenderer/shaders/Include/materialTextureStreaming.hlsli:172-186`). Samples inside the scope write nothing.
  Reference: `docs/texture-streaming.md` "Feedback".
- **The CPU turns that footprint into a mip per texture** for the 14 fixed textures of the row and every additional
  binding-span texture (`MaterialManager.cpp:1975-1994`, `TextureStreamingManager::SetMaterialFeedbackTextures`). It
  assumes every texture of the material is sampled at the footprint of its UV set.
- **Samplers outside an evaluation write per texture** (word `2·streamingTextureID`, requested top mip + 1): terrain,
  RVT pages, Reyes displacement, ray alpha (`clodHostRayMaterial.hlsli:28-75`) and the OMM bake.
- **Writes are wave-reduced** `InterlockedMin`s, with a per-word peeling loop when a wave holds mixed words
  (`materialTextureStreaming.hlsli:71-125`). Path hits cannot reduce (reordering): every primary-hit sample writes for
  itself, and non-primary hits write nothing (`:74-82`, `:179-183`, `:337-341`).
- **Coverage writes nothing.** Alpha tests in depth, shadow and visibility raster report nothing; alpha-tested textures
  keep a minimum resident size. Rays request the alpha test mip per alpha-tested BVH instance at build time
  (`ClodHostRequestRayAlphaTestMips`, `rayTracingSceneBuild.hlsl:2262`).
- Spans carry `streamingTextureID` per entry (`Plugins/Materials/include/Materials/MaterialBindingSpans.h:38-44`).

### What generated code changes

Coordinates become values: a texture may be sampled at `uv·k` (detail tiling), through parallax, distortion, a
world-planar projection, or at an explicit level. One footprint per UV set under-requests a texture tiled ×8 by three
mips, and misses textures with non-UV coordinates entirely.

### Recommended rule

- **Report per coordinate base, not per sample.** The compiler groups `Sample` nodes by coordinate base (a UV set, a
  world-planar projection, a provider's addressing). For each texture role it records how the sample's footprint
  relates to its base's footprint: an affine coordinate gives a constant log2 offset, computed on the CPU from the
  instance's constants (static and per-frame classes, item 5); anything else (parallax, distortion, dependent reads)
  is its own base, with the gradient the derivative stage already computes. The kernel writes one word per base per
  evaluation (usually one), as today. The CPU maps (instance, base) to the textures and their offsets.
- **Feedback words are per instance and base**: `feedbackSlot + base`, allocated with the instance row. Most programs
  have one base, so most instances keep one word.
- **Explicit level samples** (`SampleLevel`, iterative custom nodes taking a texture handle) write the texture's own word
  (requested top mip), as samplers outside an evaluation do today.
- **Array textures** are one streamed texture; the array index does not affect feedback. A texture handle passed as a
  value (§16 item 8) carries its streaming id, and the node that samples it reports through the explicit-level path.
- **Coverage slices report nothing.** Class 0-2 coverage keeps today's rule (minimum resident size, BVH test-mip
  requests). Class 3 coverage samples also report nothing. A class-3 texture that is also sampled by the surface is
  covered by the surface's report.
- **Ray hits**: primary hits only, per sample without wave reduction (as today). Deep bounces and `SurfaceLite`
  report nothing.
- **Cost**: unchanged for the common program (one wave-reduced `InterlockedMin` per evaluation). Each extra coordinate
  base adds one, executed only by programs that have it. Gradients come from the derivative stage at no extra cost.

## Item 14: debug outputs

### Today

`MaterialInputs` (`Plugins/Materials/shaders/include/materialInputs.hlsli:22-78`) carries, besides the surface:

| Fields | Written by | Read by |
|---|---|---|
| `selectedMaterialMipLevel`, `selectedMaterialMipMaxLevel` | texture sampling, when tracking is on (`materialTextureStreaming.hlsli:209-275`; host `BasicRenderer/shaders/host/materials/materials_textures.hlsli:16-23`) | debug view `MATERIALS_DEBUG_VIEW_SELECTED_MIP` (`materialInputs.hlsli:356-361`) |
| `parallaxApplied` | object parallax, terrain (`Plugins/Terrain/shaders/include/terrainCommon.hlsli:1672`, `:1864`) | debug view `PARALLAX_PIXELS` (`materialInputs.hlsli:362-364`) |
| `geometricHeightDebug` | terrain (`terrainCommon.hlsli:2032`) | debug view `GEOMETRIC_HEIGHT` (`:353-355`); RVT page debug (`Plugins/Terrain/shaders/TerrainRvt.hlsl:947`) |
| `terrainRvt*` (19 fields) | terrain adapter (`BasicRenderer/shaders/Include/materials/terrainMaterial.hlsli`) | debug outputs `OUTPUT_TERRAIN_RVT_*` (`BasicRenderer/shaders/Include/canonicalSurfaceDebug.hlsli:95-110` and on); PathWatch `CLOD_RT_WATCH_DARK_TERRAIN_ALBEDO` (`pathTrace.lib.hlsl:640-644`) |
| `albedo`, `emissive`, `roughness`, `metallic`, `coatWeight`, `fuzzWeight`, `normalWS`, `openPBRMaterialDataIndex` | evaluation | PathWatch bad-material checks (`pathTrace.lib.hlsl:591-610`) and the debug views NORMAL, BASE_COLOR, METALLIC, ROUGHNESS, EMISSIVE, AO |
| `sourceObjectId`, `sourceMaterialId`, `materialTableIndex`, `semanticFamily`, `surfaceFlags`, `diagnosticReason` | resolve | not debug: SARP's surface identity record (`Plugins/Materials/shaders/include/materialSurfaceWrite.hlsli:31-40`, `:154-183`) |

How debug views compile: a program key without `MaterialCompileMaterialEvalColorOnly` is the debug variant
(`BasicRenderer/src/Integrations/Materials/Evaluation/BrMaterialEvaluation.cpp:195`, define
`VISUTIL_COLOR_ONLY_GBUFFER_EVAL` at `PSOManager.cpp:1388-1392`). In it, the view is a run-time branch on
`perFrame.outputType` after the surface write (`BasicRenderer/shaders/host/materials/materials_evaluation.hlsli:43-63`).
So debug is already a **program variant**, selected for the whole frame by output type.

### Recommended rule

- **Debug taps are a program variant, not a slice.** A tap reads a value inside the surface slice. A separate slice
  would recompute the surface's inputs. Variant key = (program, `debug`), one per program, built on demand when any
  debug output is selected, as today's color-only bit works. In the debug variant every tap the program has is
  compiled in, and a per-frame constant picks which one writes, so switching views does not recompile.
- **Taps are named values.** Built-in taps: each closure input of the root slab (base colour, roughness, metallic,
  normal, emission, occlusion), the selected mip per coordinate base, and per external value the "missing" flag (§3.3
  sample-time misses). Custom nodes and providers declare their own taps: parallax-applied is the parallax node's;
  geometric height and the RVT fields are the terrain provider's. The `terrainRvt*` fields leave the material struct
  and become terrain provider taps.
- **PathWatch** checks the normal form (finite closure payloads and weights, albedo range, emission bound, normal
  length) in the generic kernel, not material-specific fields. Its dark-terrain record reads the terrain provider's
  taps through the debug variant of the path tracer's hit group.
- **Identity is not debug.** The surface identity record stays a guide-target duty of the kernel (OD6), filled from
  the instance row.

## Changes to the plan

| Section | Change |
|---|---|
| §4.2 last paragraph | Generated program sources are content-named files under `MaterialsPrograms/`, a startup root; never rewritten; defines name them through the prefix, never as `generated/…` (manifest trap, `PSOManager.cpp:1667-1683`). Not `SetGeneratedSource`. |
| §4.2 "Proxy while compiling" | The constant proxy is a built-in program reading a proxy block in the instance row; a coalesced parent is a proxy only when layouts nest. Today the Evaluate pass skips unready programs and leaves the bin unwritten. |
| §4.1 stage 3, §5.2 | Add slot classes: material constant, per-frame dynamic, per-instance (item 5). |
| §5.3 path tracer row, §16 item 16 | Selection is per hit cluster. Mechanism: raygen lookup + `SetShaderTableIndex` + `MaybeReorderThread`; compiler support confirmed in DXC 1.10.2605, not yet run on hardware. State object rebuilt async on program-set change; proxy hit group for unknown programs. |
| §5.4 class 3 | Inline queries see class 0-2 only; class 3 declares a ray fallback (baked mask or opaque). |
| §5.3 inline row | Reflections already use trace/shade with hit records; OD7 replaces the all-features shade with binned kernels. |
| §16 item 19 | Confirmed: no reader of last frame's slab storage. Pool single-buffered; history reads use guide targets. |
| §2 table "Binding spans, texture streaming feedback" | Feedback becomes per (instance, coordinate base) with CPU-side per-role log2 offsets; coverage reports nothing. |
| §16 item 14 | Debug taps are a per-program debug variant with run-time tap selection; RVT and parallax fields become provider and node taps. |
| §16 item 20 | Ray alpha already applies a material UV transform; class 1 should admit transforms from any slot class. |

## Open

- `SetShaderTableIndex` on this GPU and driver: needs a one-shader test in OP5.
- CLAS geometry index as a hit-group selector: not investigated.
- Every D3D12 bundle compiled through `PSOManager::CompileShadersForBackend` is recorded in the manifest
  (`PSOManager.cpp:1745`). That module pipelines from `ProgramCache` reach it through BR's pipeline library
  (`BrModuleHost.cpp:514`) is inferred, not traced. Check before OP9.
- Which Skyrim controllers actually appear in the SaveLab scene: no census taken. Needs a NIF scan (BRNifly does not
  read controller blocks today).
