# Rebuilding BasicRenderer materials around slabs

**Status:** Phase 0 in progress (2026-12-07). Decisions D1–D10 accepted as recommended (§12). Progress per work item: [Phase 0 status](#phase-0-status).
**Baselines:** BasicRenderer `d0e2829e`, SARP `b9444df`. Facts about current code were read from those trees; symbol names are given so they survive line drift.
**Companion documents:** [Slab technical guide](Slab_Technical_Guide.md) (cited as **TG §n**) and the SIGGRAPH 2023 deck beside it, [`2023 Siggraph - Substrate-1.pdf`](2023%20Siggraph%20-%20Substrate-1.pdf) (cited as **S23 p.n**, physical one-based page as in TG §11). Other references are listed in [References](#references) and cited as **[Rn]**.

## Contents

1. [Goal, scope and milestones](#1-goal-scope-and-milestones)
2. [How to work this plan](#2-how-to-work-this-plan)
3. [Current system: facts the plan depends on](#3-current-system-facts-the-plan-depends-on)
4. [Target architecture](#4-target-architecture)
5. [Phase 0 — Baselines, harnesses and invariants](#phase-0--baselines-harnesses-and-invariants)
6. [Phase 1 — Compile and render one opaque slab](#phase-1--compile-and-render-one-opaque-slab)
7. [Phase 2 — Composition and bounded compilation](#phase-2--composition-and-bounded-compilation)
8. [Phase 3 — Program publication and deferred storage](#phase-3--program-publication-and-deferred-storage)
9. [Phase 4 — Lighting the closures across raster and rays](#phase-4--lighting-the-closures-across-raster-and-rays)
10. [Phase 5 — Content migration and default switch](#phase-5--content-migration-and-default-switch)
11. [Phase 5b — Closure kinds and legacy retirement](#phase-5b--closure-kinds-and-legacy-retirement)
11. [Phase 6 — Optical extensions by measured demand](#phase-6--optical-extensions-by-measured-demand)
12. [Decisions needed before Phase 1](#12-decisions-needed-before-phase-1)
13. [Risk register](#13-risk-register)
14. [References](#references)

---

## 1. Goal, scope and milestones

Replace BasicRenderer's fixed OpenPBR-shaped material path with a **slab/operator material language** that is compiled to a bounded set of **closures**, evaluated once per visible sample, and consumed by every lighting path. This is Substrate-like in spirit (TG §1), not a port: storage, dispatch, simplification and lighting are designed for BR's visibility-buffer resolve, ORG frame graph, stochastic DI and path tracer.

**Milestones**

| ID | Milestone | Proves |
|---|---|---|
| **M1** | An existing Skyrim specular/gloss material and an existing glTF metallic/roughness material render through an opt-in single-slab path, using the same textures, visibility and V1 targets as today, with every lighting difference from baseline attributed to a correction. | Translation and single-lobe scattering are right, independent of storage. |
| **M2** | An authored partially varnished metal (`Layer(Weight(varnish, mask), metal)`) with independent coat and base normals renders correctly as the light moves independently of the camera. | Composition and per-light layer attenuation — the capability that justifies the rewrite. |
| **M3** | The same graph renders in deferred, stochastic DI, path tracing and forward/AVBOIT, or reports a declared fallback. | One material semantics across all transport. |
| **M4** | The slab backend is the default for all content families, with a session-level fallback to legacy. | Migration complete. |

**In scope:** material IR and compiler, importer lowering, publication, deferred storage, lighting adapters, migration, validation infrastructure.

**Out of scope (separate investigations, TG §10.3):** rough spatial refraction, interlayer multiple scattering beyond the first-order approximation [R10], spectral rendering, arbitrary MaterialX/MDL closure graphs, screen-space SSS. Hair keeps its fiber BSDF; eyes and water stay specialized (TG §8.2).

**Principles carried through every phase**

- **Correctness over parity.** Exact reproduction of today's shading is *not* a goal. Where the current system is physically wrong — the deferred decode losses in §3.3, ad hoc conventions, ignored source inputs — the slab path fixes it. What *is* required is that every appearance difference from the Phase 0 baseline is **attributed**: either an intended correction, checked against an independent reference (CPU f64 evaluator, `openpbr-bsdf`, accumulated PT), or a bug. Baselines exist to make differences explainable, not to freeze them.
- **Source semantics are preserved; shading is not.** Existing assets load without re-authoring, and importers keep enough source data to re-lower when the model improves (TG §8.3, last paragraph). The legacy→OpenPBR translator is an oracle for *what the source meant*, not for how it should look.
- **The material system is built as a future module.** Code is laid out behind the boundary it will have as an ORG module (§4.6), so extracting it later is a move, not a rewrite.
- **The plugin/contributor surface interface may be redesigned.** Grass, hair and other external writers move to a material-module contributor interface (§4.6). A change to SARP's [`Surface.h`](../../../include/SARP/RenderModule/Surface.h) still lands on both sides in one commit.
- **The legacy backend stays selectable for A/B** until Phase 5 retires it. It is a diagnostic switch, not a parity target.
- **The common, simple pixel must not get slower than the Phase 0 budget.** The [deferred experiment](../deferred-shading-optimization-experiments.md) shows deferred shading is already DRAM-bound at about 64 B/pixel.

## 2. How to work this plan

- **Phases are sequential at their exit gates; work items inside a phase can parallelise.** Work items carry IDs (`P1.4`) so commits, handoffs and memory notes can refer to them.
- **Each work item names its files.** "New" means a file to create; everything else already exists. New C++ and headers are added to CMake by hand; CMake does not glob sources.
- **Each phase ends in a gate.** A gate is a list of checks that pass with recorded evidence: test output, capture IDs, sampler reports. A phase is not "done" on a green build.
- **Validation tiers** used throughout:
  - **T1 CPU:** unit tests in a plain executable (BR has no test framework; follow [`MaterialEvalVariantTests.cpp`](../../BasicRenderer/tests/MaterialEvalVariantTests.cpp)).
  - **T2 headless GPU:** an ORGModuleServices WARP/hardware test that compiles a shader, dispatches it and reads back (pattern: [`ResolveMultisampleTests.cpp`](../../ORGModuleServices/tests/Passes/ResolveMultisampleTests.cpp)).
  - **T3 in-app:** demo or SARP host driven by a C# scenario ([scripting](../scripting.md)) or the control pipe ([TESTING](../../TESTING.md)), with `capture.hdr` and the statistical sampler.
  - **T4 SARP end-to-end:** [`sarp_mo2_scene_benchmark.cmd`](../../../scripts/sarp_mo2_scene_benchmark.cmd), with snapshot counts compared exactly.
- **Timing claims come from the statistical sampler** (`--sampling-config`), never from single frames or menu captures.
- **Image comparisons** use tolerances set in Phase 0 from A/A runs, not chosen per change.

## 3. Current system: facts the plan depends on

This section replaces the skeleton's "Where the design fits BR" table with verified detail. All paths are relative to this file.

### 3.1 Authoring and import

| Area | Current behaviour | Plan consequence |
|---|---|---|
| [`MaterialDescription.h`](../../BasicRenderer/include/BasicRenderer/Assets/MaterialDescription.h) | `MaterialModel` is `LegacyPreviewSurface` or `OpenPBR`. Texture slots are `TextureAndConstant` (texture, factor, channel swizzle with `4` = reconstruct Z, UV set, source path). Neither color space nor a per-slot UV transform is stored on the slot. sRGB is chosen at texture request time through `TextureSemantic`, and one `MaterialUvTransform` applies to every slot. `OpenPBRMaterialParameters` carries base, subsurface, specular, coat, fuzz, transmission, thin-film, emission and geometry parameters. `OpenPBRTextureBindings` holds six coat/fuzz textures. | The slab IR's texture reference must carry color space, swizzle, UV set and transform explicitly (P1.2). Lowering cannot rediscover color space from the description alone; it must take it from the texture request semantic. |
| Legacy→OpenPBR | `TranslateLegacyMaterialDescriptionToOpenPBR` derives `specularIor = (1+√peak)/(1−√peak)` and `specularColor = F0/peak` from the RGB F0 peak, splits emission into luminance and color, and sets opacity. `BuildCanonicalOpenPBRMaterial` picks either path. | This is the **compatibility oracle** for Phase 1 (TG §2.2 gives the same IOR inversion). |
| Transparency policy | `PickTransparency` / `PickTechnique` in [`Material.h`](../../BasicRenderer/include/BasicRenderer/Assets/Material.h). Masked materials get AlphaTest+DoubleSided; blended materials go to OIT. | Coverage semantics must map onto these, not replace them, until Phase 4 (TG §3.1: coverage ≠ transmission). |
| glTF | [`GlTFLoader.cpp`](../../BasicRenderer/src/Assets/Import/GlTF/GlTFLoader.cpp) `GltfSceneDescriber::Material` reads core metallic/roughness, normal (green inverted), occlusion, emissive, alpha mode, `doubleSided`, `KHR_texture_transform` (first slot's transform wins), `KHR_texture_basisu`. `KHR_materials_emissive_strength` and `KHR_materials_unlit` are accepted as required extensions **but not read**. No other `KHR_materials_*` extension is handled. Materials stay `LegacyPreviewSurface` with F0 0.04. (P5.2 changed this: see the Phase 5 status.) | Phase 5 adds extension-aware lowering [R12]. Phase 0 records `emissive_strength` as an "accepted but ignored" baseline difference. |
| USD | [`USDMaterialConversion.cpp`](../../BasicRenderer/src/Assets/Import/USD/USDMaterialConversion.cpp): Preview Surface reads diffuse, metallic, roughness, opacity, emissive, opacityThreshold, displacement; `specularColor`/`useSpecularWorkflow`/`ior`/`clearcoat` are not read. OpenPBR (`ApplyOpenPBRConstantInput`) reads base, specular, coat, fuzz, emission, opacity and thin_walled; subsurface, transmission, thin film, anisotropy and diffuse roughness are not parsed. No `UsdTransform2d`. Cache: [`USDMaterialCache`](../../BasicRenderer/src/Assets/Import/USD/USDMaterialCache.cpp) `kManifestVersion = 7`, which serializes `openPBR` as raw POD and drops `sourceMaterialIdentity`, `semanticFamily`, `surfaceFlags`, `diagnosticReason` and the legacy specular fields. | The cache must be versioned and extended when lowering needs those fields (P3.6, P5.2). "A scalar present in a source struct is evidence of an input, not of end-to-end support." |
| Scene cache | `SceneCache.cpp` serializes legacy specular fields but **throws for OpenPBR materials**. | Slab descriptions must not route through this cache until it is extended. |
| SARP | [`MaterialBridge.h`](../../../src/RendererHost/Assets/MaterialBridge.h) `BuildMaterial` maps protocol `MaterialBinding` into `MaterialDescription`. Gloss→roughness is done in the plugin (`SceneStateStore.cpp`: `roughness = clamp(sqrt(2/(p+2)), 0.02, 1)`, `metallic = 0`). F0 is computed in `SceneProtocolCodec.cpp::ToProtocolMaterialBinding` (`metallic ? baseColor : specularColor × strength × 0.04`). With a Community Shaders set it switches to OpenPBR: RMAOS→roughness/metal/AO, `PBRFeatures0`→coat, `PBRFeatures1`→fuzz, plus subsurface and glint from CS/MATO records. Static path: `AssetBridge.cpp` (`ApplyStaticPBRNifTextureRecord`, `ApplyStaticTextureOverride`, `BuildStaticMaterialCacheKey`). | Skyrim content enters through *two* translators: the protocol path and the static path. Both need pinned fixtures (P0.2). The exponent→roughness fit is a convention, not physics (TG §8.2, last paragraph), so it stays a named `GlossToRoughnessConvention`. |

### 3.2 Publication

| Area | Current behaviour | Plan consequence |
|---|---|---|
| Rows | Three GPU rows per material slot: `PerMaterialCB` (372 B, HLSL `MaterialInfo`), `PerMaterialEvalCB` (352 B, `MaterialEvalInfo`), `PerMaterialOpenPBRCB` (`OpenPBRMaterialInfo`), all in [`ShaderBuffers.h`](../../BasicRenderer/include/BasicRenderer/Extensions/ShaderBuffers.h) / `structs.hlsli`. | A fourth "slab instance" row and a program table follow the same journaling rules (P3.1). |
| Publication | [`MaterialStateArtifacts.cpp`](../../BasicRenderer/src/Integrations/Materials/Store/MaterialStateArtifacts.cpp) `BuildMaterialState` requires all three tables at the same `writeSequence` and element count, else `Retry`. `JournalMaterialRow` appends one slot to all three journals with equal revisions. Producers run on `TaskDomain::MaterialAcceptance`. Rows wait for `LatestAtLeast(TextureBinding, revision, UploadSubmitted)` ([material publication](../../../docs/material_publication.md)). | New tables join the same atomic set; nothing else may publish them. |
| Slots | `GetMaterialSlotLocked` reuses the free list; there is no reserved row 0 (slot 0 is the first material allocated); startup fallbacks are 1-element buffers. Retirement in `DecrementMaterialUsageCount` journals a zero row. A zero row is a valid identity UV transform. | A zero slab row must decode to "legacy/unsupported", never to a black material (P3.1). |
| Index invariant | The canonical writer loads the OpenPBR row with `material.openPBRMaterialDataIndex`; the deferred decoder loads it with `record.materialTableIndex`. Both equal the material slot (`MaterialManager` calls `SetOpenPBRMaterialDataIndex(materialSlot)` and fills `materialTableIndex` from the slot) — **by convention, not by type**. | Make it explicit before adding more per-slot tables (P0.5). |
| Compile flags | `MaterialCompileFlags` (64-bit, 30 bits used) in [`DrawWorkload.h`](../../BasicRenderer/include/BasicRenderer/Pipeline/DrawWorkload.h), split by `kMaterialCompileGeometryVariantMask`. [`MaterialEvalVariants.h`](../../BasicRenderer/include/BasicRenderer/Pipeline/MaterialEvalVariants.h) `GetMaterialEvaluationShaderKey` drops only `TextureStreaming`. `MaterialCompileFlagsSlotRegistry` slots are never reclaimed. PSOs come from `PSOManager::TryGetMaterialEvalPSO` / `CreateMaterialEvalPSO` (lazy, async), one `ExecuteIndirect` per active slot. | Program identity joins the shader key, as a small number of template IDs rather than one bit per feature (P2.6, P3.2). Never-reclaimed slots argue against one slot per authored topology. |
| Textures | Pre-resolved descriptor table has **8 fixed slots** (`materialTextureResolveConstants.h`); the six coat/fuzz textures resolve separately from `PerMaterialOpenPBRCB`. A material has 14 tracked bindings. Fallbacks: white, flat normal. | Graphs with more textures need a binding span (P3.3, built). |

### 3.3 Visibility, evaluation and the V1 surface

| Area | Current behaviour |
|---|---|
| Resolve chain | Histogram → block scan → pixel list → indirect args → descriptor resolve → `EvaluateMaterialGroupCS` ([`VisUtilEvaluate.hlsl`](../../BasicRenderer/shaders/VisUtilEvaluate.hlsl)) → `EvaluateCanonicalSurfaceOptimized` ([`canonicalSurface.hlsl`](../../BasicRenderer/shaders/canonicalSurface.hlsl)) → `ResolveClodCommonSampleFromGeometry` → **`ClodEvaluateMaterial`** ([`clodResolveCommon.hlsli`](../../BasicRenderer/shaders/Include/materials/clodResolveCommon.hlsli)), which returns `MaterialInputs` ([`structs.hlsli`](../../BasicRenderer/shaders/Include/structs.hlsli)). Terrain regions call the same evaluator through `EvaluateTerrainRegionMaterialGroupCS`. |
| Geometry sample | `ClodGeometrySample` supplies analytic barycentric derivatives (or ray-cone derivatives under `CLOD_RESOLVE_RAY_HIT`), geometric/interpolated normals, tangent with sign, vertex color, Reyes and voxel data. UV sets go through `MaterialUvCache`. TBN is derivative-based or from the vertex tangent. `CLodApplyNormalSpread` widens `roughness` and `coatRoughness` at the end of `ClodEvaluateMaterial`. |
| Writer | `WriteCanonicalSurfaceSample` writes `BaseColorOpacity` (RGBA8: `albedo·baseWeight·(1−metal)`, opacity), `NormalRoughness` (RGBA16F), `SpecularAo` (RGBA8: F0 = lerp(dielectric, metal), AO), `Emissive` (RGBA16F), `Motion`, `Identity` (RG32UI). When `payloadProfile ≠ 0` (coat, fuzz or glint) it also writes `Payload0 = (coatColor, coatWeight)` and `Payload1 = (fuzzColor, fuzzRoughness)`, plus a 32-byte `SARPSurfaceRecordV1` shared per wave. That is **36 B/pixel always**, +16 with payloads, +32 per distinct record per wave. **`coatRoughness`, `fuzzWeight` and glint parameters are not stored.** |
| Deferred decode | `GetFragmentInfoCanonicalSurface` ([`utilities.hlsli`](../../BasicRenderer/shaders/Include/utilities.hlsli)) sets `coatRoughness = 0`, `fuzzWeight = 0` (so the fuzz lobe is off), `baseMetalness = 0` and `glintEnabled = 0`, then calls `PopulateFragmentInfoFromOpenPBR`, **which rebuilds `dielectricSpecularF0` from the OpenPBR row** (specular IOR, color, weight). It then overwrites `F0` with the stored `SpecularAo`. |
| **Consequence (verify in P0.3, fix in the slab path)** | Deferred **analytic** lighting evaluates the base specular through `MakeOpenPBRBaseLayerStateForLighting`, which takes `dielectricSpecularF0` and `metalSpecularF0·metalSpecularWeight` — with metalness forced to 0, the metal lobe has zero weight. The stored F0 reaches only `evaluateSpecularIBL`. Expected symptoms: in deferred direct light, metals shade with dielectric specular and near-zero diffuse; IBL uses the correct F0. Hair and grass write `materialTableIndex = 0`, so their deferred specular uses **slot 0's** OpenPBR row. Grass writes payload profile 4 with `Payload1 = (baseColor, 1)`, which the decoder reads as fuzz color and roughness (inert only because fuzz weight is forced to 0). |
| Forward/PT | `FillFragmentInfoDirect` keeps every coat/fuzz field, so forward, AVBOIT and path-traced hits see a richer material than deferred. |
| Clearing | `ClearVisibilityBufferPass` clears `Identity` to `0xFFFFFFFF` and float targets to 0. The `Records` buffer is not cleared. |
| Contributors | Hair (`HairSurfaceWrite`) and SARP grass (`SARPGrassCanonicalSurfaceResolveCS`) write V1 targets directly. ABI: [`Surface.h`](../../../include/SARP/RenderModule/Surface.h) (families 0–11, flags 0–13, payload profiles 0–4, `SARP_SURFACE_BACKGROUND_RECORD`). |

### 3.4 Lighting consumers

| Consumer | Entry points | Reads |
|---|---|---|
| Deferred | `DeferredCSMain` ([`deferred.hlsl`](../../BasicRenderer/shaders/deferred.hlsl)); `PSOManager::GetDeferredPSO(psoFlags, shadowingMode)` specialises `DEFERRED_SHADOWING_MODE` 0/1/2. No tile classification exists (there is a TODO in `deferred.hlsl`). | All V1 targets plus records |
| BRDF | `EvaluateOpenPBRSurfaceBrdfFrame` / `EvaluateOpenPBRSurfaceBrdf` ([`lighting.hlsli`](../../BasicRenderer/shaders/Include/lighting.hlsli)); base layer `EvaluateOpenPBRBaseLayerDirectView` with EON diffuse; coat `MakeOpenPBRCoatLayerState`; fuzz LTC; LUTs from [`OpenPBRLookupResources.cpp`](../../BasicRenderer/src/Integrations/Materials/Evaluation/OpenPBRLookupResources.cpp) (32³ dielectric energy complements by IOR/α/cosθ, metal complements, fuzz LTC) | `FragmentInfo` → `LightingParameters` |
| IBL / SSR | `EvaluateFragmentIBL` → `evaluateIBL`; `evaluateSpecularIBLFromSSR`; `SpecularIBLPass` | Canonical surface |
| Stochastic DI | `StochasticHost*` in [`stochastic_surface.hlsli`](../../BasicRenderer/shaders/host/stochastic/stochastic_surface.hlsli). Its contract is that `StochasticHostEvaluateLight` equals the deferred per-light contribution exactly ([stochastic lighting](../stochastic_lighting.md), "Shading convention"). Guides use `OpenPBRSurfaceBrdfFrame`; `StochasticBrGuideMidMatchesFull` checks coat, fuzz and glint. Denoiser guides: NormalRoughness, BaseColorOpacity, SpecularAo. | Canonical surface, so it has the decode losses |
| Path tracing | `CLodResolvePathHit` ([`pathTracingHit.hlsli`](../../BasicRenderer/shaders/Include/pathTracingHit.hlsli)) → `ClodEvaluateMaterial` → `FillFragmentInfoDirect`. `PathBsdfContext` has 4 lobe probabilities (diffuse, specular, coat, fuzz) chosen from V; `PathBsdfPdf` sums all lobes ([`pathTracingBsdf.hlsli`](../../BasicRenderer/shaders/Include/pathTracingBsdf.hlsli)). Ray cones are in `pathTrace.lib.hlsl`. | Evaluated material in registers |
| Forward / AVBOIT | `ClodHostShadeSurface` ([`clodHostShade.hlsli`](../../BasicRenderer/shaders/Include/materials/clodHostShade.hlsli)); `OitCaptureExtinction(…, through, share)` ([`oitFragment.hlsli`](../../Plugins/Transparency/shaders/include/oitFragment.hlsli), `oit.fragment.v2`) | Per-channel throughput Q and premultiplied radiance (Materials_Cutover.md stage 6b) |
| Ray alpha | `ClodHostRayAlphaTransparent` ([`clodHostRayMaterial.hlsli`](../../BasicRenderer/shaders/Include/materials/clodHostRayMaterial.hlsli)), OMM identity | Base row alpha inputs |
| Others | XeGTAO, CORTAO, FidelityFX SSSR, RT reflections (`rayTracedReflectionShade.hlsl` uses `lightFragmentColor`), RT shadows, DLSS-RR guides (diffuse albedo, specular albedo), pixel inspection (`RendererCLodInspection.cpp`), frame captures | NormalRoughness, SpecularAo, BaseColorOpacity, Identity, Records |

### 3.5 Validation assets that already exist

- **Independent BSDF oracle:** [`openpbr-bsdf`](../../openpbr-bsdf/) is Adobe's OpenPBR 1.1 reference (Apache-2.0), with C++ interop and `openpbr_prepare/eval/sample/pdf`, runnable on the CPU without LUT textures. Today only its LUT data is used.
- **Shared C++/HLSL header pattern:** [`HairBsdfShared.h`](../../Plugins/Hair/include/Hair/HairBsdfShared.h) is compiled both as C++ (integral checks in `HairCoreTests.Bsdf`) and HLSL.
- **Headless GPU tests:** ORG/ORGModuleServices tests on WARP by default; `HairPlainOrgHost` with golden statistics.
- **In-app:** `capture.hdr` (HDR, accumulation, stochastic diffuse/specular targets), statistical sampler, [`material_evaluation_sampling.json`](../../config/material_evaluation_sampling.json) (BuildPixelList + EvaluateMaterialGroups), C# scenarios with `WaitUntilStable` and fixed dt.
- **Missing:** an image-comparison tool, a seed API for scripts, a surface-target capture command, GPU-vs-CPU material tests, any test of `MaterialDescription` translation or importers. Separately, `RendererBoundaryAudit`, `RendererBoundaryAuditTests` and `RendererBuildInputAudit` called scripts that were absent from the tree. Those scripts were restored 2026-12-08; see P0.5 in §8 for what still fails.

## 4. Target architecture

### 4.1 Layers and data flow

```text
 Importers (glTF, USD, SARP protocol, SARP static, native builder)
        │  MaterialDescription  /  SlabGraphBuilder
        ▼
 ┌──────────────── SlabCore (CPU, no renderer dependency) ────────────────┐
 │ Authored graph  →  validate  →  lower  →  simplify to tier  →  Program  │
 │                                       ↘ CPU reference evaluator (f64)  │
 └─────────────────────────────────────────────────────────────────────────┘
        │  Program (immutable, hashed)  +  Instance (constants, bindings)
        ▼
 MaterialManager rows + program table + binding spans  (one atomic publication)
        │
        ▼
 Visibility → bins by (geometry variant, program template) → EvaluateMaterialGroupCS
        │  value graph → slabs → bottom-up aggregates → top-down context → closures
        ▼
 EvaluatedSurface ──► V1 projection (guide/compat targets, always written)
                 ├──► slab header + extension planes (deferred, Phase 3)
                 └──► in registers (forward, PT closest hit, AVBOIT)
        ▼
 Shared closure lighting API: Evaluate / Sample / Pdf / Albedo / Emission / Guide
   used by deferred, IBL, stochastic DI, PT, forward, RT reflection hits
```

### 4.2 Representations

| Representation | Lifetime | Contents | References |
|---|---|---|---|
| **Authored graph** (`SlabGraph`) | Asset/editor; serialized in caches | Typed value nodes (scalar, color, direction, distance, texture sample with explicit color space, swizzle, UV set and transform) and surface nodes `Slab`, `Mix(A,B,w)`, `Weight(A,w)`, `Layer(top,bottom,thickness)`. Source identity and per-node source locations for diagnostics. | TG §3, §4.1 |
| **Program** (`SlabProgram`) | Immutable; shared by every instance with the same topology and static features | Template ID or op list; constant-folded topology; required attributes (UV sets, tangents, vertex color); closure and byte bounds per tier; feature mask; visibility slice (coverage, alpha test, displacement); layout version; compiler version. Hash = topology + static features + target caps + compiler/layout versions. | TG §5.1, §9.6 |
| **Instance** (`SlabInstance`) | Per material; editable without recompiling | Constants and texture bindings in the program's binding layout. A material keeps its identity across recompiles and edits. | TG §9.6 |
| **Slab parameters** (evaluated) | Per sample, registers | Diffuse albedo, F0, F90, perceptual roughness, shading basis index, emission, coverage, medium (absorption tint at reference distance, thickness), later features (anisotropy, haze, fuzz, SSS). | TG §2.2–2.4 |
| **Closure** | Per sample | Leaf response *in context*: lobe parameters, basis index, area weight, covering-layer transfer (coverage, normal-incidence transmittance, coat interface parameters for Fresnel transmission), effective roughness. One closure may hold several lobes. | TG §4.4 |
| **EvaluatedSurface** | Per sample | Geometric normal and sidedness, up to N closures, shared basis table, emission, root coverage/throughput, V1 projection (guide normal, roughness, albedos, provenance). | TG §4.2, §9.2 |

### 4.3 Operator semantics (normative for this codebase)

These definitions are fixed in Phase 2. The CPU reference implements them literally; GPU code must match within tolerance.

- **Mix:** `f = (1−w)f_A + w f_B`. Coverage and occupied transmission combine linearly (TG §3.2), with `U = C·T` kept internally to avoid dividing by zero coverage. Emission mixes by area.
- **Weight:** `C' = w·C_A`, `T' = T_A`. Emission scales by `w`. At the root, the uncovered fraction is background (TG §3.3).
- **Layer:** ordered. Independent coverage: `C = C_t + C_b(1−C_t)`, `U` as TG §3.4, `Q = Q_t·Q_b`. The lower closure's reflected contribution under a partially covered top is weighted by `(1−C_t) + C_t·τ_t(L)·τ_t(V)` evaluated **at light time**. Here `τ_t(ω) = (1 − F_t(ω)) · T_t(1)^{1/μ_t(ω)}`, `μ_t` is the refracted cosine inside the top medium, and `T_t(1)` is normal-incidence transmittance through the top's thickness. This is the fixed-occupancy approximation of TG §3.4, **not** `Q_t(L)·Q_t(V)`. The covered term is multiplied by the top's **interreflection** `g_t` per lobe (decided in P4.1, 2026-12-07; derived in `SlabCompose.h` `CoverInterreflection`). Light scattered below meets the top again from inside, where two things happen. A diffuse lobe's radiance spreads over the wider outside solid angle, so it keeps `1/η²`. The fraction `K_d = 1 − (1 − E_t,avg)/η²` reflects back down, most of it by total internal reflection. The trapped light is summed as a geometric series over the lower slabs' averaged albedos and leaves diffusely, so it is added to the diffuse lobe. This is OpenPBR's coat darkening [R9] and the interface term of layered microfacet models [R15]. Without it a coated red base was 1.3× too bright (2.1× in its dark channels) and a white base lost 10% (P4.1). TG §2 and §3.4 list interlayer reflection as omitted; this adds its diffuse part, not refracted lower directions.
- **Mask correlation:** coverage masks are independent unless the compiler can prove two weights read the same value expression. A shared expression is evaluated once and its correlated combination used (e.g. identical masks give `C = C_mask`, not `1−(1−C)²`). This is documented in diagnostics (TG §3.4, last paragraph).
- **Light-dependent terms stay unbaked:** the context pass stores what is needed to recompute `τ(L)` per light (top F0/IOR, roughness, `T(1)`, coverage); it must not store a camera-only weight (TG §4.3).
- **Emission** is added once per surface, attenuated by the covering layers' view-direction throughput only.

### 4.4 Units and conventions

| Quantity | Convention |
|---|---|
| Color | Linear Rec.709 RGB. Texture color space is explicit on each texture reference. |
| Roughness | Artist-facing perceptual roughness `r`; `α = r²`, clamped to BR's `MIN_PERCEPTUAL_ROUGHNESS`; one conversion function shared by CPU and HLSL (TG §2.2). |
| F0 / IOR | Slabs carry RGB F0 directly. IOR is derived where a LUT needs it, by `η = (1+√F0_max)/(1−√F0_max)`, the same inversion as `TranslateLegacyMaterialDescriptionToOpenPBR`. Conductors use F0 and F82 tint, never an invented complex IOR (TG §2.2). |
| Distances | **Meters** in the IR. Importers convert: glTF meters, USD `metersPerUnit`, Skyrim units through SARP's world scale. Absorption from tint: `σ_a = −ln(clamp(T_ref, 1e−6, 1)) / d_ref` (TG §2.4). |
| Normals | One geometric normal for sidedness; one shading basis per slab, held in a shared basis table and referenced by index (TG §9.1). |
| Energy | BR's OpenPBR LUTs are reused only for lobes with matching integrands (Turquin-style compensation [R7], dielectric/metal energy complements). A new lobe brings its own table or analytic fit, with a furnace test (TG §2.3). |

### 4.5 Proposed code layout

The layout anticipates extraction into a module (§4.6). Module-shaped code lives where the module will live, and BR keeps only an integration adapter, following the CLod, Stochastic and Hair precedent (`src/Integrations/<Module>/`, host shader implementations under `shaders/host/<module>/`, a module boundary audit).

| Location | Contents |
|---|---|
| **New `SlabCore/`** (BR repo root, beside `LensCore/`, `CLodCore/`) | `include/SlabCore/{SlabGraph.h, SlabBuilder.h, SlabValidate.h, SlabProgram.h, SlabCompiler.h, SlabReference.h, SlabDiagnostics.h, SlabShared.h}`, `src/…`, `tests/SlabCoreTests.cpp`. No BR, ORG or D3D dependency. `SlabShared.h` is HLSL/C++ shared text for parameter conversions and packing (pattern: `HairBsdfShared.h`). |
| **New `Plugins/Materials/`** (the future module, D9) | Created when Phase 1 starts with what is already module-shaped. Public: `include/Materials/{MaterialModule.h, SurfaceContributor.h, ClosureLighting.h}`. Shaders under the module's own shader prefix: `slabTypes.hlsli`, `slabParameters.hlsli` (value → slab), `slabCompose.hlsli` (aggregate + context), `slabClosureEval.hlsli` (Evaluate/Sample/Pdf/Albedo), `slabEncode.hlsli` / `slabDecode.hlsli` (Phase 3), `slabTemplates.hlsli` (Phase 2), `surfaceContributor.hlsli` (Phase 3). Passes it will own move in during Phases 3–5. |
| `BasicRenderer/src/Integrations/Materials/` (new) | BR adapter: `MaterialDescriptionLowering.{h,cpp}` (description → graph), bridges to `MaterialManager`, PSO keys, descriptor resolve. Shrinks as `MaterialManager`, publication and the eval passes move into the module. |
| `BasicRenderer/shaders/host/materials/` (new) | Host-side implementations the module calls through (geometry sample reconstruction, UV cache, texture binding resolve), so the module's shaders do not include BR internals directly. |
| `BasicRenderer/tests/` | `SlabLoweringTests.cpp` (T1, needs BR types), `SlabGpuTests.cpp` (T2). |
| `scripts/` | `material_image_compare.py` (Phase 0). |
| `Scripting/Scenarios/Materials/` | Fixture scenarios (Phase 0). |
| `config/` | `slab_baseline_sampling.json` (Phase 0). |

### 4.6 Module boundary and the plugin interface

The material system becomes its own module eventually; the slab rework is the time to draw that boundary. The target ownership:

| The material module owns | The host (BR) provides | Contributors (plugins) use |
|---|---|---|
| Material IR, compiler, program registry; instance rows and their publication; eval PSO keys; the surface encoding (V1 projection, slab header, extension planes); the closure lighting API; surface clear; inspection decode. | Geometry sample reconstruction (CLod fetch, skinning, Reyes, voxel, UV remap), texture streaming and descriptor resolve, the frame graph, PSO compilation, light lists and shadowing. | A **surface contributor interface** in place of writing V1 targets by hand. |

**Surface contributor interface (replaces direct V1 writes).** Grass, hair and future plugins currently write `BaseColorOpacity`, `NormalRoughness`, `SpecularAo` and the rest, and choose payload profiles themselves (§3.3); that is how the grass payload misread and the slot-0 OpenPBR row read arose. The rework gives contributors one of two paths:

1. **Material path (preferred):** the contributor registers ordinary slab materials (e.g. grass = thin two-sided slab with transmission) and writes per-pixel *inputs* through `MaterialsWriteSurface(pixel, ContributorSurfaceInputs, programHandle)` in `surfaceContributor.hlsli`. The module encodes V1, header and closures, so the final-writer rule (P3.7) holds by construction.
2. **Domain path:** a contributor with its own BSDF (hair fiber) writes a declared **guide projection** plus an opaque domain tag through the same entry point. Lighting dispatches to the contributor's registered evaluator through the closure API; the module still owns the encoding and the header.

Contributors declare themselves at registration (`IMaterialModule::RegisterSurfaceContributor`, through the existing module host services), so the module knows every writer of the surface and its frame-graph position. `SARPSurfaceRecordV1` provenance continues as an output of the module, but its producer-chosen fields (family, payload profile, flags) become inputs the module validates. SARP's `Surface.h` is revised in the same commit as the BR side; `SARPContributorAbiAudit` is updated to the new contract.

Until extraction, the boundary is enforced the way other modules are: a `MaterialsModuleBoundaryAudit` (pattern: the existing `*ModuleBoundaryAudit` ctests) that fails when module code includes BR internals, or BR code outside `src/Integrations/Materials/` includes module internals.

Decision D1 (below) asks whether `SlabCore` stays a standalone library or folds into the module; D9 and D10 cover the module's home and the contributor interface shape.

---

## Phase 0 — Baselines, harnesses and invariants

**Goal.** Make every later comparison attributable. Build the measurement and comparison tools this plan needs, capture what each path renders today including its known losses, and pin the invariants new code will lean on.

### Work items

**P0.1 Fixture content.** One asset per case, each with source identity recorded:

| Fixture | Source | Exercises |
|---|---|---|
| Matte dielectric sphere/plane | glTF | Diffuse, F0 0.04 |
| Rough and smooth metal spheres (α sweep 0.05–1) | glTF | Metal lobe (the P0.3 deferred question), energy compensation |
| Colored-F0 Skyrim asset (non-CS) | SARP protocol path, saved camera | `resolvedSpecularF0`, gloss convention |
| Community Shaders PBR asset with coat and fuzz textures | SARP static path | RMAOS, `PBRFeatures0/1`, OpenPBR switch |
| Textured coat/fuzz | USD OpenPBR | Payload path; deferred-vs-forward coat/fuzz difference |
| Masked two-sided foliage | glTF MASK + SARP tree | Alpha test across raster, VSM, ray any-hit, OMM |
| Terrain/RVT region | SARP | Terrain region dispatch, RVT |
| Overlapping colored glass sheets | glTF BLEND | AVBOIT chromatic path |
| Hair | Demo / `HairPlainOrgHost` | External writer |
| SARP grass | SARP | External writer, payload profile 4 |
| Emissive panel | glTF (+ `KHR_materials_emissive_strength`, currently ignored) | Emission and the ignored extension |
| Furnace scene | Uniform white environment, no lights | Energy, PT reference |
| Sparse hero scene | Mostly simple materials plus a few complex ones, moving camera | Common-case cost |
| Fullscreen stress | One complex material filling the screen | Worst case |

Scenarios go under `Scripting/Scenarios/Materials/`; SARP fixtures use saved cameras with the MO2 benchmark profile.

**P0.2 Determinism and capture tooling.**
- Add a `capture.surface` pipe command that dumps the V1 targets (`BaseColorOpacity`, `NormalRoughness`, `SpecularAo`, `Emissive`, `Identity`, `Payload0/1`, `Records`) for one frame, reusing the frame-capture readbacks in `RendererFrameUpdate.cpp`. Later phases extend it to slab planes.
- Expose the stochastic and PT seeds to scripts (a settings key or pipe command) so A/A runs are reproducible. Record seed, camera, exposure, lights, shadow mode, texture residency (`SARP_TEXTURE_FEEDBACK_FORCE_MIP` where relevant), resolution, GPU, driver and both repo revisions in a JSON sidecar beside every capture.
- New `scripts/material_image_compare.py`: per-channel absolute and relative error, tile-mean error (the method used in the [deferred experiment](../deferred-shading-optimization-experiments.md)), percentile maps and a difference image. It reads DDS from `capture.hdr` and the surface dumps.

**P0.3 Path-by-path baselines.** For each fixture, capture deferred (no-shadow, VSM and stochastic modes), forward/AVBOIT where applicable, and accumulated PT. Then write a **feature matrix** (`docs/material/baseline_feature_matrix.md`, new) listing each imported field as *rendered*, *approximated* or *unused* per path. Confirm or refute with captures:
- deferred direct-light metal specular (§3.3 "Consequence");
- coat roughness and fuzz dropped in deferred but kept in forward/PT;
- hair/grass specular from slot 0's OpenPBR row;
- grass `Payload1` read as fuzz;
- `KHR_materials_emissive_strength` ignored.

Each confirmed difference becomes a named entry marked **fix in slab path**, with the reference that defines "correct" (CPU f64, `openpbr-bsdf`, PT). Later changes are then read as intended corrections, not regressions. Also run each fixture through accumulated PT and the CPU reference now: the gap between today's raster output and the reference is the correction target.

**P0.4 Cost baselines.** New `config/slab_baseline_sampling.json`, extending the material sampling config with `DeferredShadingPass`, `SpecularIBLPass`, the stochastic passes and the PT pass. For the sparse-hero and fullscreen fixtures record: GPU time per pass (sampler, render-graph GPU timer), bytes allocated per surface target, NVPerf DRAM throughput, register count and occupancy for `EvaluateMaterialGroupCS` and `DeferredCSMain`, active eval PSO count, and cold/warm shader compile time (`shadercache.stats`). Re-derive the ≈64 B/pixel deferred traffic figure on the target GPU.

**P0.5 Invariants and pre-existing defects.**
- Make the material-slot index relationship explicit: one helper or field that the canonical writer, the decoder and every future per-slot table use, plus an assertion in `JournalMaterialRow`.
- Pre-existing defects: (a) deferred metal/coat/fuzz/glint decode losses, (b) the grass payload profile, (c) hair/grass `materialTableIndex = 0`, (d) the uncleared `Records` buffer. Parity is not a goal, so none are preserved. (a) is fixed by the slab decode (P1.4, P4.1); (b) and (c) are fixed by the contributor interface (§4.6, P3.7); (d) is fixed with the slab header clear (P3.5). Fix any of them earlier only if it blocks a baseline from being read (D2).
- Restore or remove the missing boundary-audit scripts so Phase 5's gate can run them.

**P0.6 Budget agreement.** From A/A distributions, set per-channel image tolerances (quantization of RGBA8 and RGBA16F plus observed noise). These tolerances decide whether two renders are *the same*: they apply to changes that should not alter appearance (packing, dispatch, storage) and to agreement with references, not to intended corrections. Also set timing confidence bounds, and agree a **common-case budget**: simple-material resolve + deferred time and bytes/pixel must not exceed the baseline by more than an agreed margin, proposed at the A/A noise floor. Record SARP benchmark snapshot counts as a separate streaming regression check.

**P0.7 First implementation PR (CPU-only lowering).** Lands with the fixtures. It contains:
- the `SlabCore` skeleton (graph, builder, validation, single-slab parameters, scalar f64 reference for diffuse + isotropic GGX + emission);
- `MaterialDescriptionLowering` alongside the current translator, never replacing it;
- `SlabLoweringTests` covering: colored dielectric; metal; emissive scaling (luminance × color equals the source emissive); two-sided cutout coverage; a Community Shaders material with coat/fuzz routed to the legacy backend with a reason code until Phase 4;
- a `slab.dump` tool or test output that prints source identity, graph, instance bindings and lowering reason for each fixture.

This gives the first GPU PR fixed inputs, expected optical parameters and reference frames, and lets translation policy be reviewed separately from GPU packing.

### Exit gate

- [ ] A/A image distributions and timing distributions saved for every fixture and path; tolerances written into `material_image_compare.py` defaults.
- [ ] Feature matrix published; every known difference has an ID and a reference that defines the corrected result.
- [ ] Common-case time and memory budget agreed and recorded.
- [x] SARP snapshot counts recorded.
- [ ] P0.7 merged; `SlabCoreTests` and `SlabLoweringTests` registered in ctest.

**References:** TG §10.1–10.2; [deferred experiment](../deferred-shading-optimization-experiments.md); [TESTING](../../TESTING.md); [scripting](../scripting.md).

### Phase 0 status

| Item | State | Where |
|---|---|---|
| P0.7 SlabCore | Done: graph, builder (folds only all-constant operations, so constant values never change the program), validation, `TopologyHash`/`InstanceHash`, f64 reference (GGX + height-correlated Smith + Turquin compensation, EON diffuse albedo-scaled for reciprocity, tabulated albedos). 9 tests: white furnace max \|1 − albedo\| 2.2e-3, reciprocity, table error 1.8e-6. | [`SlabCore/`](../../Plugins/Materials/SlabCore/), `SlabCoreTests` |
| P0.7 lowering | Done: `MaterialDescription` → single slab (+ root `Weight` for coverage) with reason codes; coat/fuzz/glint route to Legacy. 8 tests including the dump. | [`MaterialDescriptionLowering`](../../BasicRenderer/src/Integrations/Materials/MaterialDescriptionLowering.h), `SlabLoweringTests` |
| P0.2 surface capture | Done as `capture.hdr` target `surface`: raw reads of `BaseColorOpacity`, `NormalRoughness`, `SpecularAo`, `Emissive`, `Payload0/1` after `DeferredShadingPass`, each with a format sidecar. Raw reads now go by identifier, so the copy pass finds the resource in the graph it is built into. `Identity`, `DeviceDepth` and `Records` stay available as `raw:` targets. | `BasicRenderer.cpp` (`DemoHdrCaptures`) |
| P0.2 capture sidecar | Done: every `capture.hdr` writes `<path>.capture.json` with all readable settings, camera pose and projection, frame counters, and the request's `meta` (scenario, revisions). | same |
| P0.2 seeds | Resolved without a new control: shader randomness derives from `frameIndex` (and the PT sample index), which also drives TAA jitter and temporal history, so pinning it would not make two runs equal. A/A means repeated captures after the same warm-up; tolerances absorb the noise. | — |
| P0.2 compare tool | Done: per-pixel and 16×16 tile-mean error relative to baseline mean luminance, percentiles, mean ratio, difference DDS, `aa` (tolerances from A/A sets) and `check` (exit code). Reads DDS and raw reads. | [`scripts/material_image_compare.py`](../../scripts/material_image_compare.py) |
| P0.1 fixtures | glTF part done: roughness sweeps (dielectric, gold), coloured dielectric, emissive panel with `KHR_materials_emissive_strength`, BLEND glass pair, MASK two-sided checker card, floor. Generated, not committed. Furnace layout done. USD OpenPBR coat, fuzz and textured-coat spheres (`layered`), the sparse hero (`hero`) and the fullscreen stress panel (`stress`) added 2026-12-07 (`SLAB_BASELINE_SCENE`), captured twice in every path. USD models do not trace (BF-17), so their PT captures show the floor only. SARP, hair and grass captures open: SARP's host has no `capture.hdr`, and hair and grass need their own layouts. | [`Scripting/Scenarios/Materials/`](../../Scripting/Scenarios/Materials/) |
| P0.3 baselines | glTF sets captured under four lightings (furnace, sun only, sky + sun, environment disc) in deferred, deferred + VSM, stochastic and accumulated PT, twice each; the first set (with the demo's hidden sun) discarded. Furnace checked per pixel against the f64 reference: PT within 2–4%, raster dielectrics +9–12%, raster metals 2–6% and grey. [Feature matrix](baseline_feature_matrix.md) BF-1…BF-16; BF-2 attributed to the environment terms (BF-9 SH projection, BF-10 SH wiped on an environment's first session, BF-11 PT clamps environment radiance). BF-5 (`enableShadows` reverted on leaving path tracing) fixed in the settings observers; BF-15 (VSM shadows lost after shadows are toggled off and on) open, worked around by mode order. SARP/USD/hair/grass captures open. | `MaterialBaselines.cs`, `material_furnace_check.py`, `SlabReferenceTool`, [matrix](baseline_feature_matrix.md) |
| P0.3 environment fixes | Found while attributing BF-2, independent of materials. BF-9 (SH projection) and BF-10 (SH wiped on first session) fixed 2026-12-07: SH in their own GPU-written buffer, solid-angle weighted and cosine-convolved; furnace raster dielectrics now within 0.5% of the f64 reference. BF-11 open (needs a decision: one sun, counted once). BF-12 (BC6H readback copy boxes) fixed in the RHI. | matrix |
| P0.6 A/A | Done: image tolerances per path in [`config/material_image_tolerances.json`](../../config/material_image_tolerances.json) (`deferred`, `stochastic`, `pathtraced`, `surface`, plus fixture-mean bounds), read by `material_image_compare.py` by profile name. Timing A/A: run-to-run drift up to 4% per pass, above each run's own interval. | matrix, "A/A noise", "GPU cost" |
| P0.4 | Raster measured (`sky_sun`): pixel list 0.14 ms, material evaluation 0.60–0.65 ms, deferred shading 0.48 (stochastic) / 0.77 (no shadows) / 4.23 ms (VSM), stochastic passes listed. Run with `SLAB_BASELINE_PROFILE=1`, `--sampling-config config/slab_baseline_sampling.json --sampling-control-pipe <name>`, under 60 s. Path tracing not profiled (needs a config of its own). Sparse hero: evaluation 0.64 ms, deferred 0.50–4.10 ms; fullscreen stress: evaluation 1.41 ms, deferred 0.65–1.68 ms. Registers, PSO count and compile times open. | [matrix, "GPU cost"](baseline_feature_matrix.md) |
| P0.6 budgets | Set (recommended, revisable): simple-material **evaluation + deferred shading GPU time within 5%** of the legacy path (above the 4% drift), judged on alternating A/B runs, two pairs at least; **V1 surface bytes unchanged** at 48 B/pixel written (RGBA8 ×2, RGBA16F ×4, RG32_UInt); no new eval PSO for a tint edit. Image sameness: the P0.6 profiles. Corrections listed in the matrix are judged against their reference, not these. | — |
| P0.6 SARP counts | Recorded 2026-12-07 (SARP b9444df + uncommitted slab/SH work, BR d0e2829e + same): `sarp_mo2_scene_benchmark.cmd --benchmark-auto-exit --benchmark-timeout-ms 60000`, MO2 `SaveLab`, radius 13, two stable runs identical: active cells 729, applied = published placements 19616, live static objects 7515, placement-set digest 1518107316788922939, assets 1450 succeeded / 0 failed. A run that times out mid-load (the first after shader edits) reports partial counts; only `status=stable` runs count. | `build/SARP_static_scene_benchmark.txt` |
| P0.5 | Slot assertion in `JournalMaterialRow` added. Boundary-audit scripts (deleted in `1217391b`) restored 2026-12-08 (`scripts/Audit-RendererBoundaries.py`, `scripts/Audit-RendererBuildInputs.py`), and their three ctests run again. `RendererBoundaryAudit` and `RendererBoundaryAuditTests` pass. `RendererBuildInputAudit` fails, by design, until the uncommitted work is git-added: its 49 violations are build inputs that git does not track yet. Examples are the new public headers such as `Streaming/GraphSchedulerAdapter.h` and their smoke units under `BasicRenderer/tests/PublicHeaders/`. Phase 5's gate needs that audit green after the commit. | — |

---

## Phase 1 — Compile and render one opaque slab

**Goal (M1).** One opaque slab — diffuse, isotropic GGX, RGB F0, F90, normal, emission, coverage via the existing alpha policy — evaluated on the GPU in material resolve, written to V1, lit through the existing decoder, and checked against both the CPU oracle and the Phase 0 baselines.

### Work items

**P1.1 Single-slab model, CPU.** In `SlabCore`:
- `SlabParameters` for the single-slab subset (TG §2.2 table rows `F0`, `F90`, `roughness`, `normal`, `emission`).
- `EvaluateSlabReference(params, L, V)` in f64. Diffuse is EON, matching `OpenPBRDiffuseEON`, so parity is achievable; the Chan retroreflective diffuse of S23 pp. 25–27 is a Phase 6 option. Specular is GGX with Smith height-correlated visibility and Schlick Fresnel with F90, multiple-scattering compensated [R7]. Diffuse is energy-coupled to the specular by albedo scaling [R11].
- `DirectionalAlbedo(params, V)` and `HemisphericalIntegral` via quadrature, for furnace tests.
- Cross-check: for OpenPBR-representable parameters (dielectric with IOR, metal with F0/F82), compare against `openpbr-bsdf`'s `openpbr_eval` on angular sweeps. Expected agreement is within LUT resolution where BR uses LUTs.

**P1.2 Value inputs.** `SlabTextureRef {binding, channels/swizzle, uvSet, colorSpace, transform, scale}` and constant inputs. Lowering takes color space from the request semantic (`TextureSemantic`) and the transform from `MaterialUvTransform`. A per-slot transform is allowed in the IR even though current descriptions have one per material.

**P1.3 Lowering.** `LowerMaterialDescription(desc) → {graph, instance, reasons[]}`. Lowering is **source-faithful**, not appearance-faithful: it reproduces what the source *means*, then the slab model shades it correctly.
- Metallic/roughness: diffuse = `B·(1−m)`, F0 = `lerp(F0_dielectric, B, m)`, with `F0_dielectric` from the source's IOR/specular inputs (default 0.04) (TG §8.1). The translator's effective IOR, specular weight and factor multiplication are the oracle for these *parameters*; tests assert lowering agrees with it.
- Skyrim specular/gloss: RGB F0 directly from `resolvedSpecularF0`; no IOR round trip. Roughness stays behind the named `GlossToRoughnessConvention`. Improving that fit (TG §8.2) is a tracked correction with its own fixture, not a silent change.
- Coat and fuzz inputs route the material to the legacy backend with reason `UsesCoatOrFuzz` until Phase 2/4 provide layers. This is a staging choice, not a parity requirement.
- Ignored source inputs found in P0.3 that a single slab can represent (e.g. `KHR_materials_emissive_strength`) are honoured here.
- Add `SlabGraphBuilder` and `Material::CreateShared(const SlabGraph&, const SlabInstance&)` entry points beside the description path.

**P1.4 GPU single-slab evaluator.**
- New `slabTypes.hlsli` and `slabParameters.hlsli`; the parameter math sits in `SlabShared.h` and is compiled by both C++ and HLSL.
- Evaluation is opt-in by a new material-feature compile flag `MaterialCompileFlags::SlabSingle` (bit 30, in `kMaterialCompileMaterialFeaturesMask`, mapped to `PSO_SLAB_SINGLE` in `PSOManager::GetShaderDefines`). It is a *fixed* eval variant: tint and roughness edits change rows, not the shader key or the raster bucket.
- Encoding: reuse the existing rows for this milestone (D3). Native RGB F0, F90 and a profile tag go into `PerMaterialOpenPBRCB`, either in currently unused space or in a new tail with the `static_assert` size updated. The general program table is Phase 3.
- `ClodEvaluateMaterial` branches under `PSO_SLAB_SINGLE` after the shared texture sampling, reusing the UV cache, gradients, TBN construction, normal spread (applied to the slab roughness) and every geometry variant (skinning, Reyes, voxel, UV remap, terrain). The output is a `SlabSample` that `WriteCanonicalSurfaceSample` projects to V1.
- **Lighting the slab:** because deferred rebuilds base specular from the OpenPBR row (§3.3), a slab pixel must be lit from its stored F0. Add a slab-aware branch in `GetFragmentInfoCanonicalSurface`, keyed by a record flag bit or payload profile, that builds `FragmentInfo` from `SpecularAo` F0 directly (`dielectricSpecularF0 = F0`, `metalSpecularWeight = 0`, IOR derived from F0 for the energy LUT). Stochastic DI and SpecularIBL inherit this through the shared decoder.

**P1.5 GPU vs CPU check (T2).** `SlabGpuTests`: a compute shader includes `slabParameters.hlsli` and `slabClosureEval.hlsli`, evaluates a parameter grid × direction sweep into a buffer, and the test compares it to `EvaluateSlabReference`. It runs on WARP by default. This separates BSDF errors from packing errors before anything is rasterized.

**P1.6 In-app A/B (T3).** For each Phase 0 fixture without coat or fuzz, run the slab variant and the legacy variant, comparing V1 surface dumps and HDR frames per path. Then:
- Classify every difference above tolerance: an expected feature-matrix correction (e.g. deferred metals regaining metal specular) or a defect.
- Show that each correction moves the result toward the reference: the CPU oracle on the furnace and angular-sweep fixtures, and accumulated PT on scene fixtures.
- Require deferred, forward and PT to agree with each other on slab pixels, which they do not today.

**P1.7 Instance edit.** Add a pipe command `material.set` (material ID, parameter, value) that changes a tint at run time. Verify that no new PSO, compile-flags slot or raster bucket is created (`shadercache.stats`, active slot count).

**P1.8 Cost.** Run the sparse-hero and fullscreen fixtures with all simple materials forced through `SlabSingle`. Compare evaluation and deferred time, registers and occupancy against the P0.6 budget.

### Exit gate

- [ ] Original assets load unchanged; every fixture lowers with a recorded profile and reason.
- [ ] Every difference from the Phase 0 baseline is attributed to a feature-matrix correction, and each correction is closer to the reference than the baseline was. No unexplained differences.
- [ ] Lowered parameters (diffuse, F0, roughness, emission) agree with the translator oracle in `SlabLoweringTests`.
- [ ] Deferred, forward and PT agree on slab pixels within P0.6 tolerances.
- [x] GPU/CPU angular sweeps agree within the declared tolerance; white-furnace integrals for native slabs are ≤ 1 + ε for every roughness and F0 in the grid.
- [x] Native metal fixture is correct in deferred direct light, which fixes the P0.3 difference for slab pixels.
- [x] Tint edit updates an instance with no new shader or bucket.
- [x] Simple-material benchmark within the Phase 0 budget.

**References:** TG §2.1–2.3, §8.1, §8.2 (Skyrim paragraph), §10 stage 1; S23 pp. 15–24; [R7], [R9], [R11].

### Phase 1 status

State on 2026-12-07 (uncommitted; BasicRenderer d0e2829e + working tree). The slab path is opt-in: `BR_MATERIAL_SLAB_SINGLE=1` routes every material whose lowering backend is `Slab` through it.

| Item | State | Where |
|---|---|---|
| P1.1 CPU model | Done in Phase 0 (`SlabReferenceModel`, f64). **Open:** the `openpbr-bsdf` cross-check: the library needs GLM, which is neither vendored nor in vcpkg. | [`SlabCore/`](../../Plugins/Materials/SlabCore/) |
| P1.2/P1.3 lowering | Done in Phase 0 for metallic/roughness and Skyrim F0. `KHR_materials_emissive_strength` is honoured, in the glTF importer rather than lowering, so both backends get it (BF-3 fixed). `Material::CreateShared(SlabGraph, SlabInstance)` not added: nothing needs it yet. | `GlTFLoader.cpp` |
| P1.4 GPU path | Done, with deviations: the V1 writer already stored slab parameters (diffuse `B(1−m)`, F0 `lerp(F0d, B, m)` in `SpecularAo`), so evaluation needed no slab branch. `PSO_SLAB_SINGLE` only marks the record (`SURFACE_FLAG_SLAB`, bit 14, also in `identity.y[31:16]`); lighting builds the base layer from the stored F0 (`ApplySlabBaseLayer`, `utilities.hlsli`: a dielectric lobe with RGB F0, no metal lobe, IOR from mean F0 for the energy tables). Forward does the same under `MATERIAL_SLAB_SINGLE`. No `PerMaterialOpenPBRCB` change. Shaders are in `shaders/Include/slab/`, not `Plugins/Materials` (D6 deferred to the module move). | `slabTypes.hlsli`, `utilities.hlsli`, `canonicalSurface.hlsl`, `Material::UsesSlabSingle` |
| P1.5 GPU vs CPU | Done: `SlabGpuTests` on WARP, 216 parameter sets × 48 direction pairs; worst relative error 1.35e-5 (tolerance 2e-4). Found float32 cancellation in GGX D near the mirror direction (1.4% at roughness 0.06), fixed with the `sin² + cos² α²` form. | `slabClosureEval.hlsli`, `tests/SlabGpuTests.cpp` |
| P1.6 A/B | Furnace: slab metals within 0.2% of the f64 reference at every roughness, gold (BF-1 fixed for slab pixels); dielectrics unchanged (≤ 0.5%). Getting there exposed **BF-20**: image-light dielectric specular lacked the Turquin compensation that direct light applies; fixed for every path. Sky + sun: slab metals 0.91–1.00 of PT from roughness 0.2 up (legacy 0.02–0.06); dielectric and floor differences unchanged and attributed to BF-11. Sun only: slab metals gold, 0.59–0.83 of PT (legacy 0.006–0.044), the same shortfall as the dielectrics (0.60–0.70, raster has no floor bounce under a black environment); floor and emissive panel unchanged; slab dielectrics 0.4–1.0% below legacy, attributed to BF-21 (F0 quantized in RGBA8 `SpecularAo`, a Phase 3 storage item). PT has no slab branch and was already correct for metals, so deferred, stochastic and PT now agree on slab metals within the furnace's PT bias (2–4%). | [matrix](baseline_feature_matrix.md) BF-1, BF-3, BF-20 |
| P1.7 tint edit | Done: pipe command `material.set {name, base_color}` (by material name, posted to the material acceptance domain, which logs the count). `MaterialTintEdit.cs`: surface base colour (0.8 → 0.099, 0.6, 0.099) and the lit sphere follow; pipeline list identical (175 before and after, none compiling). The edit path never reaches the compile-flags or raster-bucket allocators. | `BasicRenderer.cpp`, `MaterialManager::EditMaterialBaseColor`, `Scripting/Scenarios/Materials/MaterialTintEdit.cs` |
| P1.8 cost | Hero, ABBA (two runs each): material evaluation +3.2–3.6%, deferred shading −0.2 to +0.8%; evaluation + shading +2.1% (no shadows), +0.9% (VSM), +1.6% (stochastic), inside the 5% budget. Stress lowers to legacy (coat, fuzz) in both runs and serves as the A/A control: every pass within 1%. Unexplained: the pixel list reads 3% (0.004 ms) higher with the slab path on. Registers and occupancy not yet read. | `config/slab_baseline_sampling.json` |


---

## Phase 2 — Composition and bounded compilation

**Goal (M2).** `Mix`, `Weight` and `Layer` work in the CPU reference and in a deterministic offscreen HLSL evaluator; graphs compile to bounded programs with diagnostics. No production screen storage yet: closures live in registers.

### Work items

**P2.1 CPU composition reference.** In `SlabCore`, implement §4.3 literally:
- A postorder aggregate pass: coverage `C`, occupied transmission `U`, throughput `Q`, top interface summary for Fresnel transmission, effective roughness.
- A root-to-leaf context pass producing closures: area weight, covering transfer parameters (TG §4.2–4.3; pseudocode in TG §4.3 is the model, not recursive HLSL).
- `EvaluateSurfaceReference(surface, L, V) = Σ_closures f_i(L,V)·weight_i·transfer_i(L,V)` plus emission.
- Also an **enumerated-path reference**: for small trees, explicitly enumerate every independent coverage combination and its straight-through attenuation, to check the aggregated statistics (TG §10.1 "Composition statistics").

**P2.2 Absorbing dielectric coat.** Top slab with IOR/F0, roughness, own normal, absorption tint at a reference distance and a thickness in meters. Per-light transfer `τ(ω) = (1−F(ω))·T(1)^{1/μ_inside}`. Lower-slab roughness broadening from the coat is TG §2.6 roughness tracking, which the talk leaves unspecified (TG §10.3). Start with none, add a documented fit if the reference shows a need, and record the choice.

**P2.3 Offscreen HLSL evaluator (T2).** `slabCompose.hlsli` and `slabClosureEval.hlsli` implement the same passes with fixed maximums (`SLAB_MAX_CLOSURES`, `SLAB_MAX_BASES`). The varnished-metal fixture with a scratch mask is rendered as a sphere in a T2 test with a light sweep independent of the camera, compared to P2.1.

**P2.4 Validation and diagnostics.** Reject cycles, type errors, unbounded expansion (a DAG node referenced in two layer contexts becomes two contextual instances, TG §4.1, counted against the budget) and unsupported visibility inputs (a coverage mask that feeds alpha test must be expressible in the geometry/visibility slice). Every diagnostic names the source node and source material identity.

**P2.5 Optimisation passes.**
- Constant folding.
- Exact-endpoint pruning: `w = 0/1`, `C = 0/1`, opaque fully covering top hides the bottom.
- Texture-sample deduplication, only when texture, sampler, coordinates, gradients and color-space interpretation all match (TG §9.1).
- Unique-basis collection.
- Runtime pruning thresholds that are conservative (TG §5.1): never cull a transparent top because its own reflection is small.

**P2.6 Bounded programs and tiers.**
- **Program form (D4):** start with a small fixed set of **templates** compiled as specialised HLSL: `T_SINGLE`, `T_MIX2`, `T_LAYER(coat, slab)` and `T_LAYER(coat, MIX2)`, with optional `Weight` on any child. A graph is matched to the smallest template that represents it after simplification. Generated per-topology straight-line HLSL is deferred until templates prove insufficient, because compile-flag slots are never reclaimed and PSO count matters.
- **Quality tiers:** 1, 2 and 4 closures. Simplification order: merge the deepest compatible mixes first (parameter blending per TG §5.2: albedo and F0 independently, normals renormalized, roughness fitted in α² space); then fit a documented layer approximation; then drop optional features. Coverage, alpha decisions, emissive energy and absorption are preserved through every merge (TG §5.2).
- A material that no tier can represent acceptably takes its declared fallback and gets a diagnostic.

**P2.7 Report.** `slab.report` (CLI or pipe) emits, per material: original topology, chosen template and tier, closures and bytes per tier, worst-case instruction and sample counts (from DXC reflection), merge reasons, and lost features.

### Phase 2 status

| Item | State |
|---|---|
| P2.1 | Done. `SlabCore/SlabCompose.h`: `ComposeSurface` (postorder statistics, root-to-leaf closures with their covers), `SurfaceReference`, and `EnumerateCoverageStatistics` (one Bernoulli variable per distinct weight value, at most 16). `SlabComposeTests`: 8 tests. Choices recorded in `SlabCompose.h`: a Layer's thickness applies to its top's media; medium slabs have no diffuse lobe; a mixed top's interface is area-averaged; `Layer(Weight(X,w), Weight(Y,w))` is rewritten to `Weight(Layer(X,Y), w)`. |
| P2.2 | Done, no roughness broadening of the lower slab. Known limit: interlayer multiple reflection is not modelled, so a clear coat over a white base has albedo 0.92–0.98 in the furnace (`LayeredFurnace` prints it). |
| P2.3 | Done. `shaders/Include/slab/slabCompose.hlsli` and `slabTables.hlsli` (bilinear directional-albedo tables, loaders supplied by the includer). `SlabComposeGpuTests` runs the varnished metal at scratch 0, 0.35 and 1, nested covers and a weighted emissive slab (400 light/view cases) on WARP against P2.1: worst BSDF error 7.5e-3 (table resolution, the varnish's near-mirror lobe), emission 2.6e-4, coverage exact. |
| P2.4 | Done. `SlabCore/SlabCompiler.h`. Cycles and type errors were already rejected by `Validate` (topological order, component checks). New: `UnboundedExpansion` (a DAG node reached through several parents is one contextual instance per path; over 64 instances is an error, counted before expanding), `UnsupportedVisibilityInput` (the root coverage, built as a value expression, may read at most one texture sample when alpha test or blending reads it; warnings for a mask that never discards and an opaque material with coverage below 1), `EmptySurface`, `FallbackTaken`. Diagnostics name the node, its source label and the material's identity. |
| P2.5 | Done. Values are hash-consed with all-constant operations folded; texture bindings with the same texture and interpretation merge, so their samples merge. Surface: exact endpoints (`Weight 0/1`, `Mix 0/1`, an opaque fully covering top hides its bottom) when `pruneEndpoints` (a pruned endpoint is part of the program: an edit across it recompiles), empty-subtree propagation, nested weights collapsed, `Mix(A, A) = A`, and correlated masks `Layer/Mix(W(X,w), W(Y,w)) = W(Layer/Mix(X,Y), w)` rewritten on the CPU, so the GPU composer gets them exact. Unique bases are counted (`CountBases`). New value ops `Divide`, `Sqrt`, `Pow` (for merges); folding and evaluation share `ApplyValueOp`. Optimizing and expanding 48 random graphs changes nothing (worst difference 1e-16). |
| P2.6 | Done. Templates `Single`, `SingleCoverage`, `Mix2`, `Layer`, `LayerMix2`, each with optional weights (`ProgramTemplate`, `slabTemplates.hlsli` sizes the composer per template). Tiers 1, 2, 4: the deepest compatible `Mix` of two slabs merges first (area-blended, roughness in α² space), then the deepest `Layer` is fitted to one slab (`SlabCompiler.h` states the fit), then any `Mix`; coverage and emitted energy are preserved exactly (tested), losses are recorded, and each tier's directional-albedo error against the full surface is measured. The highest tier with a template and error ≤ 0.2 is selected; otherwise `FallbackTaken`. On WARP every template's shader matches the CPU reference on every compiled tier of seven fixtures (worst BSDF error 7.5e-3, the table-resolution bound of P2.3); DXIL instructions: general 11199, single 472, single_coverage 2036, mix2 5698, layer 5698, layer_mix2 9435. Measured tier errors: varnished metal 1 closure 0.18, 2 closures 0.17 (scratch 0.35); 50% sharp metal / rough dielectric 1 closure 0.23. |
| P2.7 | Done. Pipe command `slab.report {path, max_closures}` (`Renderer::WriteSlabReport`): every distinct material in use is lowered, compiled and reported (source topology, optimizer actions, visibility samples, per tier: template, closures, bytes beyond V1, texture samples, merges, losses, albedo and coverage error, selection; diagnostics; lowering backend and reasons), after a summary line. Instruction counts per template come from `SlabComposeGpuTests` (above), not the report. `SlabReport.cs` runs it on the Phase 0 fixtures: 12 materials, templates layer 3, single 7, single_coverage 2, no fallbacks; the textured coat's 1-closure tier is rejected (error 0.28). Lowering now emits an OpenPBR coat as `Layer(Weight(coat, coat_weight), base)` (coat_color the transmittance through 1 mm, `coat_darkening` reported as ignored); coat materials still render legacy until Phases 3–4. Fuzz is not lowered. |

The slab tests run in about 3 s together (`ctest -R ^Slab -j5`). SlabCore builds its dense directional-albedo tables on all cores, and the GPU test builds its 64×128 tables with its own coarser quadrature instead of 64 dense reference tables.

### Exit gate

- [x] Coverage limits: `Weight(A,0)` vanishes, `Weight(A,1) = A`, `Mix(A,B,0/1) = A/B`, an opaque top hides the base. A zero-thickness reflecting top differs from a zero-coverage top. Reversed layer order differs.
- [x] Shared masks are handled; deliberately correlated masks are documented as approximation failures.
- [x] Beer–Lambert at normal and 60° matches `exp(−σ_a·d/μ)`; unit conversion cases pass.
- [x] Aggregate throughput matches the enumerated-path reference for independent coverages.
- [x] A 50% sharp-metal/rough-dielectric mix equals the weighted sum of the separate renders (deterministic), and the parameter-blended tier's error is reported, not hidden (TG §8.1 worked example).
- [x] Varnished-metal fixture: GPU matches CPU across light sweeps; the light moving independently of the camera shows no view-baked attenuation.
- [ ] Each tier's worst-case instructions, samples, closures and encoded bytes verified; report emitted for every fixture.

**References:** TG §3, §4, §5; S23 pp. 35–42 (operators), 44–55 (tree processing), 57–64 (simplification), 91–94 (aggregation appendix); [R10].

---

## Phase 3 — Program publication and deferred storage

**Goal.** Programs and instances publish through the existing artifact system; deferred storage carries 1–2 closures (4 optional) with a strict maximum, a final-writer rule and V1 coexistence.

### Work items

**P3.1 Material artifact family.** Add `PerMaterialSlabCB` (instance row: program ID, template, tier, binding span offset/count, constants) as a fourth table variant (`kMaterialSlabTableVariant = 4`) in [`MaterialStateArtifacts.h`](../../BasicRenderer/src/Integrations/Materials/Store/MaterialStateArtifacts.h).
- `BuildMaterialState` requires all four tables at the same `writeSequence`.
- `JournalMaterialRow` journals it with the others.
- `MaterialGpuUploadSignature` covers it.
- A zero row decodes to "legacy backend".
- Integrate both the reservation path (`CaptureMaterialUsage` / `ReserveMaterialUsage` / `ApplyMaterialRowArtifactLocked`) and the dirty path (`MarkMaterialDirty` → `FlushDirtyMaterial`).
- Follow the [publication rules](../../../docs/material_publication.md): no recursive registry lock, never drain posted mutations under the lock, rows wait for their textures.

**P3.2 Program table.** Immutable programs are deduplicated by hash in a `SlabProgramRegistry`. Program storage is refcounted by instances and retired only after the last frame that could reference it completes (the same acknowledgement point as buffer-family retirement). The template ID joins `GetMaterialEvaluationShaderKey` through a small field, not per-feature bits.

**P3.3 Binding spans.** Textures beyond the fixed 8-slot resolved table go into a per-material binding span. The span is resolved by an extension of `ResolveMaterialTextureDescriptorsPass` with the same streaming-ID / neutral-fallback rule as `ResolveMaterialTextureDescriptor`, tracked for streaming feedback like the existing 14 bindings.

**P3.4 Lifecycle tests (T1 where possible, T3 otherwise).** Cover hot edit, delayed texture binding, cancellation, slot reuse after retirement (no stale program or span), renderer restart and startup fallback buffers. Add a CPU-constructible seam so the slab row builders are unit-testable without a GPU device; today `MaterialManager` needs one.

**P3.5 Deferred storage.** Design constraints (TG §6, §9.2):
- **Header:** new BR-private `Builtin::Surface::SlabHeader` (R32_UInt). It holds layout version, closure count, basis count, tier, feature bits (`hasMultipleNormals`, `needsColoredTransmission`, …) and a "written this frame" bit. `ClearVisibilityBufferPass` clears it to 0, which means legacy/background.
- **Closure 0** stays in the V1 targets with their current meaning, so every existing reader remains correct.
- **Closure 1:** a 16-byte extension plane. Option A (recommended, D5) reuses `Payload0/1` when the header marks a slab pixel, adding no capacity; option B adds a private `SlabClosure1` RGBA32_UInt plane (126.6 MiB at 4K before aliasing).
- Indicative closure-1 packing for a coat: octahedral normal 24 b, perceptual roughness 8 b, F0 or IOR 24 b, transmittance tint 24 b, coverage 8 b, thickness/weight 16 b, flags 8 b. To be finalised with round-trip error bounds.
- **Four-closure capacity** is allocated only for a selected profile after measurement. On exhaustion, use the precompiled lower tier and count affected pixels in telemetry. Never write a partial closure (TG §9.2).
- Provenance stays in `Records`; the slab data is not addressed through the shared record index.

**P3.6 Serialized formats.** Bump `USDMaterialCache::kManifestVersion` (7 → 8) and serialize the source fields lowering needs, plus either the authored graph or enough source data to re-lower. Extend `SceneCache` for OpenPBR/slab descriptions or keep them off it explicitly. Derived shader-store entries invalidate through the template/layout version in the shader key. Geometry cache identity stays independent of material topology wherever masking and displacement inputs allow.

**P3.7 Final-writer rule through the contributor interface.** Any pass that writes the surface for a pixel must write the slab header for that pixel too. This is enforced by routing every writer through `MaterialsWriteSurface` (§4.6), not by patching each writer.
- Audit the order of material eval, terrain region eval, grass resolve and hair write in the frame graph; record it in the contributor registrations.
- Move hair (domain path) and SARP grass (material path: a registered thin two-sided slab, which also fixes the payload misread and the slot-0 row read) onto the interface. The SARP side, `Surface.h` revision and `SARPContributorAbiAudit` update land in one commit.
- A contributor not yet migrated forces the V1 backend for that view, so it is never silently overwritten with a stale header.
- Classification and lighting run only after the final registered opaque writer.
- Declare every new read/write in ORG passes, following the conditional-declare rules in [stochastic lighting](../stochastic_lighting.md) "Declaring resources conditionally": shader-named `Builtin` resources declared in every graph or removed by a define.

**P3.8 Inspection.** Extend `RendererCLodInspection` and `capture.surface` to decode the header and closures. Pixel inspection still resolves the V1 record.

### Phase 3 status

| Item | State |
|---|---|
| P3.1 | Done. A fourth per-slot table, `PerMaterialSlabCB` (32 B then, 48 B since P3.3: program id, template, tier, closure count, topology hash, binding span; HLSL `SlabMaterialInfo`, `Builtin::PerMaterialSlabDataBuffer`, catalog variant 4), is journaled in `JournalMaterialRow` at the other three tables' write sequence and published, requested, captured and activated with them (`BuildMaterialState` requires all four). A legacy-routed material's row is zero. Material evaluation takes the header's tier from it, so a published-without-row bug shows as covers with tier 0 (`slab_storage_decode.py` fails on that). Live: `layered` 318,293 tier-1 cover pixels, images within the repeat noise of the run before. `SlabLoweringTests` SlabRow checks the row (Layer tier 1 / two closures, Single, zero for legacy; constants do not change the topology hash, the coat does). |
| P3.2 | Done. The template id is a 3-bit field of `MaterialCompileFlags` (bits 31–33, `WithMaterialSlabTemplate`), kept by `GetMaterialEvaluationShaderKey` and emitted as `PSO_SLAB_TEMPLATE` (`MaterialEvalVariantTests`); `SlabProgramTemplateFor` (Material.cpp) picks it from the lowered graph (Single, SingleCoverage or Layer; other templates stay legacy until evaluation composes, Phase 4). `SlabProgramRegistry` (`src/Integrations/Materials/Slab/`) interns programs by topology hash and binds material slots to them when their rows are journaled; a program no slot names retires when the publication at its release revision is acknowledged, and only then is its id reused. The id is the row's `programId`; `slab.report` prints the registry's counts. There is no GPU program table: evaluation needs nothing beyond the template in the PSO key and the row, so the table waits for a consumer (Phase 4 composition). |
| P3.3 | Done. A material's textures beyond the fixed slots are a run of 16-byte entries (descriptor, sampler, streaming ID, packed role / UV set / channel swizzle) in one shared table, `Builtin::PerMaterialBindingSpanBuffer` (catalog variant 5), named by the slab row's `bindingSpanOffset`, `bindingSpanCount` and `bindingSpanRoleMask` (`PerMaterialSlabCB` is now 48 B). Entries are sorted by role, so a role's entry is at popcount(mask below it), with no search (`include/BasicRenderer/Materials/MaterialBindingSpans.h`, HLSL `slab/slabBindingSpan.hlsli`, `materialBindingSpan.hlsli`). Roles 0–5 are the OpenPBR coat/fuzz textures; roles 8–31 are a program's own (`MaterialDescription::additionalTextures`, carried by `Material`, streamed with the material's feedback slot, serialized in the USD manifest, now version 9). `JournalMaterialRow` writes a changed span before the rows that name it, from a first-fit allocator whose released ranges are reused only after the publication at their release revision is acknowledged; the commit captures the span journal last and checks it by its own sequence and count, so a published row never names a span its table version lacks. Material evaluation (`MATERIAL_EVAL_BINDING_SPANS`) takes the coat/fuzz bindings from the span instead of the OpenPBR row. The span is resolved per sample through the streaming row, like the coat/fuzz textures before, not by an extension of `ResolveMaterialTextureDescriptorsPass`: that pass is a stopgap the old path's deletion revisits. Tests: `MaterialBindingSpanTests` (materials with all 6 OpenPBR roles plus up to 24 program textures, lookups, packing, allocator coalescing and acknowledgement, 8 threads churning 32k spans); `SlabGpuTests` runs 16,384 HLSL lookups on WARP against the CPU, exact; `SlabLoweringTests` ManifestRoundTrip round-trips 8 program textures and rejects version 8. Live (`layered`, deferred): every surface target is byte-identical to the run before; with `BR_MATERIAL_BINDING_SPAN_ONLY=1` (the OpenPBR row's coat/fuzz textures cleared) the textured coat keeps its texture (coverage mean 0.529, std 0.341, 259 levels, as before; differences only at texture edges, from a sub-pixel shift between the runs). `slab.report` prints the span table's counts. |
| P3.4 | Done. `SlabProgramRegistryTests` (CPU, 0.5 s): interning, rebind without retiring, legacy unbinding, retirement only at acknowledgement, id reuse only after it, revival before retirement, eight threads binding 16k slots. |
| P3.5 | Done for one cover. `SlabCore/SlabStorage.h` and `slabStorage.hlsli` define the header (layout version, closure count, template, tier, bases, feature bits, written bit) and closure 1 in Payload0/1 as halves: T(1).rgb, coverage, F0, roughness, octahedral normal. Round trip: values within 2⁻¹¹ relative, normal within 1e-3 rad rounded (`SlabCoreTests` Storage, 20k cases); WARP's `f32tof16` truncates, 1 ulp and 1.9e-3 rad (`SlabGpuTests`, 4096 cases, header bits exact). `Builtin::Surface::SlabHeader` (R32_UInt, BR-private, 16 MiB at 2560×1600) is cleared to 0 with the visibility buffer; material evaluation writes it for slab pixels and, for a Layer program with coverage > 0, the coat as closure 1 (payload profile `SARP_SURFACE_PAYLOAD_SLAB_CLOSURE` = 5). Hair and SARP grass write it through `materials.surface.write` (P3.7). The deferred reader decodes it; the cover is lit through the OpenPBR coat lobe (`ApplySlabCover`) until Phase 4, and so are forward, PT and RT reflections for slab coats. Coats alone now lower to the slab backend (`RouteCoat` only beside fuzz or glints). Live (`layered`, sky+sun, deferred and stochastic): 318k Layer pixels, 2.56M single, 0 failures (`scripts/slab_storage_decode.py`); legacy runs read 0 everywhere. Slab vs legacy: clear coats within the repeat noise; the new `coat_tinted_sphere.usda` +9% (BF-23, BF-6). Found and fixed on the way: BF-22 (inverted coat refraction, all paths) and the lowering's coat transmittance, which was coat_color per passage but OpenPBR defines coat_color as the round trip (T(1) = √coat_color now). Four-closure capacity and overflow telemetry are not built (no fixture selects more than two closures). |
| P3.6 | Done for USD. `USDMaterialCache::kManifestVersion` 7 → 8 serializes the source fields lowering reads (identity, semantic family, surface flags, diagnostic reason, resolved and legacy specular, gloss convention). `SlabLoweringTests` ManifestRoundTrip saves and loads a manifest, checks the fields and that the replayed description lowers identically, and that a manifest rewritten as version 7 is rejected. Live: the four USD fixtures' v7 manifests were rejected and rewritten on the first run. `SceneCache` still throws for OpenPBR descriptions, which keeps slab descriptions off it explicitly. |
| P3.7 | Done for the two contributors, grass not run live. Every `BrModuleHost` registers the `materials.surface.write` shader interface (`Integrations/Materials/BrMaterialsShaderInterfaces`): HLSL `MaterialsWriteSurface(pixel, ContributorSurfaceInputs)` in `shaders/Include/slab/surfaceContributor.hlsli` writes the V1 targets, identity, record and slab header, with payload profile 0 and no material row (`SARP_SURFACE_NO_MATERIAL_TABLE`; `LoadOpenPBRMaterialInfo` returns OpenPBR defaults for it). Material path (SARP grass): a one-closure slab, header Single. Domain path (hair): its V1 projection, header 0, family `SARP_SURFACE_HAIR`. Hair's `hair.surface.write` lists the interface's resources plus its depth targets; SARP grass declares the interface through `ShaderInterfaceDeclarer`. This fixes BF-7 and BF-8. The writer order is recorded in `BrMaterialsShaderInterfaces.h` (material evaluation, then grass resolve, then hair resolve; lighting after). Every contributor is migrated, so the "unmigrated contributor forces V1" rule has nothing to act on and is not built. The entry takes no program handle: both paths have one fixed program each; a handle comes with registered contributor materials. `SARPContributorAbiAudit` now also fails when Surface.h's slab flag, slab closure profile or no-row index drift from the HLSL. Live: `hair_single` passes and renders; grass is compiled C++ only, because it runs only in SARP's renderer host. |
| P3.8 | Done. `capture.hdr` "surface" and SARP's frame capture include the header; `scripts/slab_storage_decode.py` decodes header and closure 1 and checks them. The CLod inspection frame reads the header and payloads, and `PickCLodPixel`/`FormatCLodPixelPick` decode them (header fields, the cover's T, coverage, F0, roughness and normal). The demo's `surface.pick {x, y}` logs a pick (`SLAB_BASELINE_PICK` in `MaterialBaselines.cs`); live, the tinted coat's cover reads T = (0.948, 0.774, 0.547) = √(0.9, 0.6, 0.3). |

### Exit gate

- [ ] CPU↔GPU round trips for every layout, at precision bounds, on odd resolutions, through resize, multi-view, at maximum count and with forced overflow.
- [ ] A pixel alternates between layered geometry, grass, hair and background across frames, and identity, guides and lighting follow the winner every frame.
- [ ] No stale table/descriptor mix under streaming churn (radius-20 flight plus forced texture churn).
- [ ] High-water memory and measured bandwidth recorded, including V1 coexistence; common case within budget.
- [x] USD cache version bump verified: old caches rejected, new ones round-trip (P3.6).

**References:** TG §6, §9.2, §9.6; S23 pp. 66–80; [material publication](../../../docs/material_publication.md).

---

## Phase 4 — Lighting the closures across raster and rays

**Goal (M3).** One shared closure lighting API consumed by every path, deterministic first, then optimised.

### Shared API (P4.0)

In [`slab/slabSurface.hlsli`](../../Plugins/Materials/shaders/include/slabSurface.hlsli), mirrored formula for formula by `SlabCore`'s `SlabSurfaceModel` ([`SlabSurface.h`](../../Plugins/Materials/SlabCore/include/SlabCore/SlabSurface.h)), both reading the same GPU-sized tables ([`SlabTables.h`](../../Plugins/Materials/SlabCore/include/SlabCore/SlabTables.h)):

```hlsl
SlabSurfaceResponse     SlabSurfaceEvaluate(SlabSurface s, float3 L, float3 V);          // f cos, diffuse/specular split for denoisers
SlabSurfaceResponse     SlabSurfaceDirectionalAlbedo(SlabSurface s, float3 V);           // guides, DLSS-RR albedos
SlabSurfaceSampleResult SlabSurfaceSample(SlabSurface s, float3 V, float3 u);            // lobe mixture; pdf and f cos / pdf
float                   SlabSurfacePdf(SlabSurface s, float3 L, float3 V);               // full mixture marginal
float3                  SlabSurfaceEmission(SlabSurface s, float3 V);                    // under its cover's view throughput
SlabSurfaceGuide        SlabSurfaceMakeGuide(SlabSurface s, float3 V);                   // stochastic importance proxy
float                   SlabSurfaceGuideImportance(SlabSurfaceGuide g, float3 L, float3 V);
```

A one-closure surface built from the legacy `FragmentInfo` goes through the same API, so legacy and slab pixels share one light loop.

### Consumers

| ID | Consumer | Work | Acceptance |
|---|---|---|---|
| P4.1 | **Deferred analytic + IBL** | `DeferredCSMain` sums surviving closures per light, with one visibility query per light shared across closures on the same geometric path (TG §9.3). Directional coat attenuation for direct light. For IBL: per-closure split-sum prefiltered lookups with coat transfer evaluated at the closure's reflection direction; document the approximation (TG §7.1). SSR serves the closure that matches the guide normal; the others take IBL. Emission under coat; AO applied per the current `ApplyScreenSpaceAO` convention. Keep the shadow-mode specialization (`DEFERRED_SHADOWING_MODE`). | Each light and the environment compared against angular integration from `SlabCore`. |
| P4.2 | **Dispatch** | Pre-resolve bins stay keyed by (geometry variant, template). New post-resolve classification: an 8×8 tile pass reads `SlabHeader` and builds simple/complex tile lists with indirect args (TG §6.3; S23 p. 78). Benchmark one dispatch with a branch against classified dispatch, including classifier cost and mixed tiles; dispatch complex tiles first. | Enabled only where total frame cost improves; registers and occupancy reported per class. |
| P4.3 | **Stochastic DI** | `StochasticHostLoadSurface` decodes the slab surface; `StochasticHostEvaluateLight` = deterministic closure sum, which preserves the "equals deferred per-light contribution" contract. `StochasticHostLightImportance` and the guide use `SlabMakeGuide`: a mixture of the per-closure diffuse energy and specular lobe bounds, giving support to every contributing closure (TG §9.3). `StochasticBrGuideMidMatchesFull` is extended to the closure count. Denoiser guides use mixture-consistent albedos (`SlabDirectionalAlbedo`), and history is tied to material revision + program ID, not to per-frame random choices (TG §9.4). | Stochastic mean matches the deterministic reference within measured error, on moving coats, lights, normals and disocclusions. Time-to-quality reported. |
| P4.4 | **Path tracing** | `CLodResolvePathHit` evaluates the program at the hit with the existing ray-cone derivatives and primary-hit feedback policy. Closure scratch stays local; the payload stays bounded. `PathBsdfContext` generalises to per-closure lobe probabilities from directional albedo, floored as today. `PathBsdfPdf` is the full mixture marginal; delta and transmission events are handled explicitly as they arrive (TG §7.3). | PDF normalization, sample means and grazing-angle energy against quadrature. Raster vs PT on supported static triangles and terrain under matched lighting; PT furnace keeps its current numbers (0.997 dielectric, 1.01 metal per [path tracing](../../../docs/path_tracing.md)) or improves. |
| P4.5 | **RT reflections, SpecularIBL pass** | `rayTracedReflectionShade.hlsl` and `SpecularIBLPass` move to the shared API. | Covered by the same comparisons. |
| P4.6 | **Forward / AVBOIT** | `ClodHostShadeSurface` consumes the surface in registers. For a thin absorbing slab, carry premultiplied radiance and RGB through-transmission `Q = (1−C) + C·T` (TG §7.2) into `OitCaptureExtinction` / `OitShadeOutputs`. If `opacity + transmissionTint` cannot represent per-channel `Q` exactly, add `oit.fragment.v3` with a v2 compatibility adapter. Legacy alpha blending stays. | Two overlapping colored sheets over a known background match analytic compositing. |
| P4.7 | **Downstream guides** | Define the V1 projection precisely: `NormalRoughness` = top visible interface (or the dominant specular closure, D6); `BaseColorOpacity` = summed diffuse albedo; `SpecularAo`/DLSS-RR `SpecularAlbedo` = summed specular directional albedo. Check XeGTAO, CORTAO, SSSR, DLSS-RR and RT shadows against the projection. | No regression in AO, SSR or upscaled output on the fixtures. |

### Phase 4 status

| Item | State |
|---|---|
| P4.0 | Done (CPU and HLSL; no consumer yet). A surface is up to 2 closures (slab BSDF, own shading normal, area weight) and 1 cover (a Layer's top as one interface: coverage, T(1), F0/F90, roughness, normal); the cover's own reflection is a closure of weight C. Closures below a cover see the per-light transfer (1 − C) + C τ(n_c·L) τ(n_c·V) g, τ(μ) = (1 − E_c(μ)) T(1)^(1/μ_inside), g the cover's interreflection per lobe (added in P4.1). `DirectionalAlbedo` is closed form: EON's albedo exact, the specular complement at L replaced by its average, and the cover's τ(L) averaged over 4 fixed lobe directions. `Sample` picks a lobe by albedo luminance floored at 2% of the largest, then visible-normal GGX (Heitz 2018) or cosine; `Pdf` is the mixture marginal. The guide is Σ diffuse albedo n·L/π + specular albedo D G2 / (4 μ_v Ess), which integrates to the albedo. Local frames: Duff et al. 2017. `SlabSurfaceTests` (CPU, 1.4 s, against quadrature; measured 2026-12-07): one closure through the tables vs the exact reference 1.75e-4; pdf normalization 7e-4; sampled vs quadrature albedo 7.5e-4; closed-form albedo 0.5% single closure, 1.4% under a cover; white furnace 0.1%; guide integral vs albedo 0.09%. `SlabSurfaceGpuTests` (WARP, 1960 cases over 8 surfaces including a two-closure mix and a near mirror, light directions over the whole sphere) agrees with the CPU at float32 precision: evaluate 1.4e-6, albedo 1.9e-7, sample direction 5.6e-5, pdf 8.7e-7, guide 5.1e-5. The slab GPU harness serializes its WARP runs: concurrent WARP devices crash in WARP's shader JIT (`d3d10warp!FeCleanup::Pass2`, 6 of 48 loaded runs before). |
| P4.1 | Done (deferred, all shadow modes; SpecularIBL composite). **Tables:** `SlabTablesBake` writes SlabCore's tables as exact hex floats (`SlabTablesBaked.inc`, library `SlabTablesBaked`, `BakedSlabTables()`). `SlabLookupResources` uploads them as float32 textures bound as `Builtin::Slab::{GgxAlbedo, FonAlbedo, SpecularMoments}`; `SlabSurfaceGpuTests` checks the baked tables against a fresh build (difference 0). **Lighting:** `slabLighting.hlsli` rebuilds a deferred pixel's surface from storage (`LoadSlabLightingSurface`: closure 0 from the V1 targets; a two-closure header adds the cover and its reflection, then `SlabSurfaceResolveCovers`). Only passes that declare `Builtin::Slab::*` include it: BRSL finds names in the preprocessed source, so `deferred.hlsl` defines `LIGHTING_SLAB_SURFACES` and `specularIBL.hlsl` includes it directly. The one light loop takes a `DirectLightSurface`. Its slab branch is `SlabSurfaceEvaluate` × incident radiance × one shared visibility query per light; the facing test passes if any closure faces. **IBL** (`EvaluateSlabIBL`) is a per-closure split sum [R6]. Diffuse: SH irradiance / π × albedo × cover throughput × AO, with multi-bounce AO. Specular: the prefiltered environment at the dominant direction × albedo × throughput, with Lagarde's specular occlusion. In the SSR/RT composite, closure 0 takes the traced sample. `SlabSurfaceTests` `IblSplitSum` bounds the split sum against angular integration of the same surface: constant environment 1.95%, sky gradient 10.3%, sun lobe 46% (varnished 0.7 at grazing). The Lagarde dominant direction and a lobe-centroid lookup only moved the error between cases. **Live** (2026-12-07, `fixtures`/`layered`, deferred no-shadow and VSM): every slab shader compiled. Furnace against `SlabReferenceTool`'s E(μ) at each pixel's view: metals median within ±0.05%, dielectrics +0.33% (the closed-form albedo), p95 under 1% for all 13 materials. Against the legacy lighting of the same G-buffer: legacy pixels identical, single closures +0.26%. **Finding, coat interreflection:** covered pixels were +28% (clear coat 1.43×, textured 1.19×, tinted 1.24×). For a smooth coat over a Lambertian base (the exact Fresnel series that `SlabSurfaceTests` `CoverInterreflection` now checks), the slab Layer was 1.31× too bright at albedo 0.7, 2.1× at 0.08, and lost 10% of a white base. It left out the 1/η² spreading and the trapped light that OpenPBR's coat darkening [R9] approximates. Fixed in the Layer semantics (§4.3, `CoverInterreflection`) in all four implementations (CPU and HLSL surface, CPU reference and GPU compose) and in the compiler's layer fit. Results: within 1.4% of the exact series (`CoverInterreflection` test, T 1 and 0.7, albedo 0.08–1); a white base under a clear coat 0.990–1.008 (0.90 before); the Mix(Layer, Layer) tier-2 fit error 0.10. Live covered pixels are now +1.7% overall against legacy: clear coat 1.075 (legacy Δ is 0.73 against the exact 0.76, plus its coat-lobe formulas), textured 1.046, tinted 0.91 (the series loses T(1)^4 per round trip in the coat, which Δ ignores). `coat_darkening` < 1, an artistic override, is not honored: a slab coat always darkens physically. Test kernels that evaluate the composition now resolve covers (DXIL general 18577, layer 9121); the storage compose is unchanged. `ctest -R ^Slab`: 9 tests, 17 s wall with -j8. |
| P4.2 | Done; default **pixels over the grid** (`BR_SLAB_DEFERRED_DISPATCH`, 3 when unset). `SlabTileClassificationPasses.h`: after material evaluation, a classify pass reads `SlabHeader` and builds indirect args. Mode 1 builds 8×8 tile lists (a tile is complex if any pixel has a cover), complex tiles first. Mode 2 puts complex pixels in a per-pixel list one by one (the per-pixel sort suggested instead of tiles) and every tile with any other pixel in the simple tile list, whose shader skips the complex pixels. Mode 3 classifies as 2 and shades the complex pixels from the list, then the simple class over the whole screen in raster order, skipping complex pixels, which keeps the grid's locality. Mode 0 is one grid dispatch with a branch per pixel. Deferred PSO variants: grid, tile list, tile list one-closure, pixel list, grid one-closure (`DEFERRED_SIMPLE_SURFACES` builds closure 0 only). GPU time, deferred shading + classify, ms, 2560×1600 (`hero`: 63 simple spheres with 3 layered among them, camera orbiting; `stress`: a fullscreen coat + fuzz panel): hero grid 4.30, tiles 4.43 + 0.085, pixels 4.39 + 0.074, hybrid 4.12 + 0.074 (−2.5%); stress grid 1.78, tiles 1.61 + 0.079, pixels 1.62 + 0.063, hybrid 1.56 + 0.063 (−9%). Hybrid wins both, so it is enabled. Registers and occupancy per class are not reported: this GPU's driver exposes no SASS to read them from. |
| P4.3 | Done, static scenes. `stochastic_surface.hlsli` loads the slab surface (`LoadSlabLightingSurface`) with `LIGHTING_SLAB_SURFACES`; `EvaluateLight` is `SlabSurfaceEvaluate` × incident radiance (the deterministic closure sum, so the "equals the deferred per-light contribution" contract holds); `LightImportance` uses `SlabSurfaceGuideImportance` from `SlabSurfaceMakeGuide`; the guide's mid/full shortcut is legacy only. `BrStochastic.cpp` declares the slab tables. The denoiser's albedos stay the V1 inputs, used for both demodulation and remodulation, so its mean is unchanged by that choice. **Live** (2026-12-07, `layered`, sun only): stochastic/VSM per sphere: dielectric 0.9994, clear coat 0.9990, textured coat 0.9870, tinted coat 0.9996, fuzz 0.9996; the floor is +10% in both slab and legacy, a shadowing difference. Denoised A/A noise, slab vs legacy: clear coat 0.012 vs 0.024, tinted 0.0014 vs 0.042, textured 0.37 vs 0.13 (deferred A/A there is 0.26 vs 0.11: the checker texture under jitter, not the estimator). Not done: moving coats, lights and disocclusions, and time-to-quality; the accumulated reference does not converge within the 60 s run limit. |
| P4.4 | Done. `pathTracingBsdf.hlsli` gains a slab context: `PathBsdfMakeSlabContext`, with `Eval`/`Pdf`/`Sample` through `SlabSurfaceEvaluate`/`SlabSurfacePdfWithLobes`/`SlabSurfaceSample` (u.z picks the lobe) and zero below the geometric horizon. `PathTraceShadeHit` builds the hit's slab surface with `BuildSlabMaterialSurface` (no storage) and takes `SlabSurfaceEmission`. Quadrature checks are `SlabSurfaceTests`' (P4.0). The path tracer has no USD assemblies, so layered fixtures were added as glTF: `KHR_materials_clearcoat` is imported (factors only) as an OpenPBR coat, and `make_fixtures.py` emits `coat_sphere_gltf.glb` (roughness 0.05) and `coat_rough_sphere_gltf.glb` (0.4). **Furnace** (`material_furnace_check.py`, PT 128 spp, per pixel against the f64 reference): slab PT dielectrics 0.957–0.982, metals 0.947–0.975, flat at 0.95 across roughness. Legacy PT: dielectrics 0.951–0.982 (slab 0.8% higher at each roughness), metals 0.952–0.979 rising at high roughness with a blue cast (1.03). Both carry the known 2–4% PT bias (BF-11, environment radiance clamped); the plan's 0.997/1.01 were measured one-bounce with geometric normals, a different setup. Slab deferred in the same capture: dielectrics 1.003, metals 1.000. **Raster vs PT** (furnace, deferred/PT luminance): glTF coat 0.05 1.021, coat 0.4 1.010, the uncoated red dielectric 1.004; legacy coats 1.12 and 1.11. |
| P4.5 | Done. `rayTracedReflectionShade.hlsl` builds a `DirectLightSurface`, slab via `BuildSlabMaterialSurface`, and lights through `lightFragmentSurface`; `RayTracedReflectionsPass` declares the slab tables. SpecularIBL moved in P4.1; P4.7 points its traced sample at the top interface's closure. **Live** (`gltfcoat`, sky + sun): RT reflections over IBL alone add 3.8–5% on slab coats (3.6% on the dielectric), 10–14% on legacy coats; no NaN. |
| P4.6 | Done; the overlap was limited by AVBOIT (BF-24, fixed 2026-12-08: now Porter-Duff over). `ClodHostShadeSurface` lights slab materials in registers through `lightFragmentSurface` (`BuildSlabMaterialSurface`, `clodHostShade.hlsli`); CLod's shade interface declares the slab tables. A BLEND material's alpha is coverage (glTF alpha coverage; OpenPBR `geometry_opacity`), so Q = 1 − C, grey: `ClodHostSurfaceTransmissionTint` is white for slab materials. `opacity` + `transmissionTint` represent any per-channel Q exactly (opacity 1 − exp(mean ln Q), tint Q), so `oit.fragment` stays v2. The `sheets` layout (red sheet over green, furnace, needs `BR_DEMO_CLOD_ALPHA=1`) found **BF-4**: the sheets were missing without that opt-in, and composited at 0.4³ with it (alpha counted three times); fixed. A single sheet now reads 0.6 + 0.4 × its radiance (red (0.964, 0.675, 0.656)). The overlap (0.695, 0.680, 0.480) is not Porter-Duff over (0.756, 0.629, 0.472). AVBOIT leaves the two sheets unordered: its lookup is 2 of 16 slices in front of a fragment, and both sheets see T = 1, still 3 m apart. The overlap matches the equal-weight model (0.696, 0.680, 0.482) to 0.2%. Legacy, which tints Q by the base colour, is off by up to 24% there. |
| P4.7 | Done. **Projection (D6, storage layout 2):** a covered pixel's `NormalRoughness` is the top visible interface, the cover's normal and roughness; `Payload1` carries (cover F0, base roughness, octahedral base normal) (`slabStorage.hlsli`, `SlabStorage.h`, `kSlabStorageLayoutVersion` 2). `SlabDecodeCover` returns both; `GetFragmentInfoCanonicalSurface` and `LoadSlabLightingSurface` take closure 0 from the payload. The SSR/RT sample was traced for `NormalRoughness`, so it now serves the cover's reflection (closure 1) on covered pixels (`SlabLightingTracedClosure`, `EvaluateSlabIBL`). `BaseColorOpacity` and `SpecularAo` keep closure 0's diffuse colour and F0, which lighting reads; the stochastic denoiser demodulates by them consistently. The path tracer's primary guides (DLSS-RR) take the slab projection: `NormalRoughness` the top interface, base colour and specular albedo from `SlabSurfaceDirectionalAlbedo` (`PathTraceWritePrimarySurface`). Pixel pick and `slab_storage_decode.py` read layout 2. **Live** (2026-12-07): `layered` covered spheres 0.9988–0.9999 of layout 1 (half-precision roughness), uncovered 0.9998; `gltfcoat` deferred 0.9998–0.9999, PT within noise; covered `NormalRoughness.w` holds the coat roughness (0.05, 0.4); storage decode clean. The covers share the shading normal, so AO (XeGTAO, CORTAO) and RT shadows read the same normals as before; SSR and denoisers now see the coat's roughness. `ctest -R "^Slab|MaterialEval|^SARP"`: 21 tests, 13 s with -j16. |

### Exit gate

- [x] The varnished-metal graph renders in deferred (all shadow modes), stochastic, PT, forward and AVBOIT, or reports its capability fallback. Layered materials render in each (P4.1–P4.6); PT has no USD assemblies, so its layered fixtures are glTF clearcoat.
- [x] Deterministic results and many-sample estimates agree within measured error: stochastic vs VSM 0.987–0.9996 per sphere (P4.3), raster vs PT 1.004–1.021 under the furnace (P4.4), within the PT bias of BF-11.
- [ ] Published: common and worst-case timings (P4.2), done. Time-to-quality for stochastic modes and moving-scene checks, open. Closure histograms, open. Register/occupancy per lighting class, unavailable on this GPU.

**References:** TG §7, §9.3–9.5; S23 pp. 76–80; [stochastic lighting](../stochastic_lighting.md); [path tracing](../../../docs/path_tracing.md); [R13].

---

## Phase 5 — Content migration and default switch

**Goal (M4).** Every content family lowers through the slab builder; the slab backend is default; legacy remains a session switch until retired.

| ID | Family | Migration |
|---|---|---|
| P5.1 | **Skyrim / BRNifly** | Both entry paths (protocol `MaterialBridge::BuildMaterial` and static `AssetBridge`). Preserve resolved specular RGB, `GlossToRoughnessConvention`, normal space and green inversion, vertex alpha, decal and depth policy (`brnifly*` flags), emissive, and the CS packed channels (RMAOS; `PBRFeatures0/1` → native coat/fuzz closures). Pin representative assets by source identity. Unsupported shader families show `FALLBACK` in inspection. Any `SceneProtocol.h` change lands on both sides in one commit with `SARPSceneProtocolMaterialTests`. |
| P5.2 | **glTF** | Core metallic/roughness through the builder. Packed metallic textures cannot recover unmixed endpoints, so intermediate metalness stays a parameter blend (TG §8.1, last paragraph). Add extension-aware lowering per Khronos semantics [R12]: `emissive_strength` (fixes the P0.3 difference), `ior`, `specular`, `clearcoat` (+ normal), `sheen`, `transmission` (never treated as alpha), `volume` (attenuation color/distance → σ_a in meters), `unlit`. Report anything unsupported. |
| P5.3 | **USD Preview Surface / OpenPBR** | Add the missing Preview Surface inputs (`specularColor` + `useSpecularWorkflow`, `ior`, `clearcoat`, `clearcoatRoughness`) and `UsdTransform2d`. OpenPBR lowers base/specular/coat/fuzz/emission/thin-walled per its spec [R9]; subsurface and transmission wait for Phase 6 and fall back with a diagnostic. Provide an explicit response-mix mode for authored metal/dielectric boundaries (TG §8.1). Cold import and cached load must produce the same graph. |
| P5.4 | **Terrain, foliage, grass** | Terrain/RVT initially lowers the blended sample to one slab (`TerrainSurface` → slab), keeping height blending, texture feedback, region scheduling and distant LOD. Trial two closures only at selected transitions where source layers are available (TG §9.5). Foliage keeps coverage, the two-sided frame and transmission separate. Alpha decisions are checked across raster, VSM, ray any-hit (`ClodHostRayAlphaTransparent`) and OMMs, including their invalidation keys (`ClodHostOmmIdentity`). |
| P5.5 | **Specialized and external writers** | Every writer is on the contributor interface (§4.6) by this phase. Hair keeps its fiber BSDF on the domain path. Legacy decals stay parameter edits. A new material-layer decal must resolve before closure storage (TG §9.5), as a contributor that edits material inputs rather than writing the surface. The frame-local identity and debug contract is part of the interface. |
| P5.6 | **Module extraction** | Move `MaterialManager`, publication artifacts, the eval/resolve passes, the surface encoding and the closure lighting API into the materials module. BR keeps `src/Integrations/Materials/` plus host shader implementations. Module shader roots are registered in `BrModuleShaderRoots.cpp`; the module attaches through `PipelineRecipe::AddExtension` and host services ([renderer architecture](../renderer-architecture.md)). Deferred, stochastic and PT reach materials only through `ClosureLighting.h` / `slabClosureEval.hlsli`. Extraction may slip past the default switch, but nothing added in Phases 1–5 may cross the boundary audit. |

### Exit gate

- [x] The new backend is enabled per content family, with a session switch (`material.backend legacy|slab`) and per-family fallback counts.
- [ ] Passing: `MaterialEvalVariantTests`, `MaterialOwnershipGuardTests`, `ShaderPreprocessTests`, `RendererShaderStoreTests`, `BasicRendererPublicHeaderSmoke`, the module boundary audits including `MaterialsModuleBoundaryAudit`, the restored renderer boundary audits, SARP `SARPContributorAbiAudit` (updated contract) and `SARPSceneProtocolMaterialTests`.
- [ ] SARP MO2 scene benchmark with matched inputs: snapshot counts exactly equal; timings statistically compared; images for interiors, foliage, terrain and LOD transitions reviewed, with every difference attributed (corrections listed in the feature matrix).
- [ ] Common profile promoted only after all required consumers, including external writers, pass.
- [ ] Duplicate lighting code retired after one release with the fallback exercised and remaining dependencies accounted for.

### Status

| Item | Status |
|---|---|
| Backend switch | Retired 2026-12-07. The session-level switch served the A/B (P5.1: counts identical, lit means within 0.1%, time to stable equal) and is gone: no `BR_MATERIAL_BACKEND`/`BR_MATERIAL_SLAB_SINGLE`, no `GetMaterialBackend`/`SetMaterialBackend`, no SARP pin (`RendererHostMaterialBackend.h` removed). Every material renders on slab unless lowering routes it to legacy (fuzz, glints, coat with either) or no evaluation template writes its program; `GetMaterialBackendStats`, the `material.backend` pipe command and SARP's report (`material_backend_<family>_*`) count those per family. Live: SARP renders 4052 static materials + terrain on slab with no environment variable. |
| P5.2 | Done but for textures the renderer has no slot for. `GltfSceneDescriber::Material` lowers, per the Khronos definitions: `emissive_strength` (P1); `ior` and `specular` as the dielectric F0 = min(F0(ior) × specularColorFactor, 1) × specularFactor (`resolvedSpecularF0`); `clearcoat` with `clearcoatTexture`.r and `clearcoatRoughnessTexture`.g as OpenPBR coat textures; `sheen` as OpenPBR fuzz with `sheenColorTexture` and `sheenRoughnessTexture`.a (routed to legacy until Phase 6); `transmission` + `volume` recorded as OpenPBR transmission (attenuationColor at attenuationDistance is transmission_color at transmission_depth, the same σ_a in metres; thickness 0 is thin-walled), rendered opaque with `IgnoredTransmission`, never as alpha; `unlit` as emission through the base colour texture with no diffuse, no specular, and its alpha kept. Anything else is logged per material ("not read: …"): `specularTexture`, `specularColorTexture`, `clearcoatNormalTexture`, `transmissionTexture`, `thicknessTexture` and unknown extensions. **Two lighting corrections came with it.** The coat keeps the geometric normal, unbent by the base's normal map (`MaterialInputs::coatNormalWS`, stored as the cover normal; KHR_materials_clearcoat without its normal texture, and OpenPBR/standard_surface `geometry_coat_normal`'s default): before, the coat shared the bumped shading normal, in deferred and PT alike (BF-25). F90 = saturate(50 F0) per channel instead of 1 (`SlabF90FromF0`, CPU lowering likewise; Schüler's rule, as Filament uses): 1 for every real interface, 0 at F0 = 0, so IOR 1, specularFactor 0 and unlit surfaces stop mirroring at grazing angles (BF-26). The Khronos F90 = specularFactor is matched at 0 and from 0.5 up, not between. **Scene cache:** sections hold OpenPBR descriptions and the six coat/fuzz texture slots; `kSceneCacheMaterialVersion` 2, and a section of another version loads from its source instead of serving materials described without the extensions. **Live** (SLAB22, `gltfext` layout, sky + sun, deferred VSM and PT 128 spp): the coat over the bumpy base keeps one sharp sun highlight in both paths (PT showed every bump mirrored before the fix); IOR 1 and specularFactor 0 show no highlight; IOR 2.4 a strong one; the tinted specular a red one; the transmission sphere opaque; the unlit panel its own colour; the sheen sphere stores fuzz (0.9, roughness 0.5) on a legacy pixel. Open: `clearcoatNormalTexture` (needs a coat normal texture through the material-evaluation PSO keys and UV cache), the specular and transmission textures. |
| P5.3 | Done but for the response-mix mode. UsdPreviewSurface (`USDMaterialConversion.cpp`, per OpenUSD's specification and Storm's `previewSurface.glslfx`): `ior` sets the metallic workflow's dielectric F0 = ((1 − ior)/(1 + ior))²; `useSpecularWorkflow` 1 takes `specularColor` as F0 and drops metallic; `clearcoat`/`clearcoatRoughness` become OpenPBR's untinted IOR 1.5 coat, textured ones through the coat weight/roughness slots; connected `specularColor`/`ior` are reported. `UsdTransform2d` between a primvar reader and a `UsdUVTexture` becomes the material's UV transform: the importer stores uv = (s, 1 − t), so R(θ)·S·st + T is the KHR form with the same θ and S and offset (tx − sin θ·sy, 1 − ty − cos θ·sy); different transforms per texture are reported, first wins. OpenPBR: subsurface, transmission, thin film and anisotropy constants are now parsed into the description, so lowering reports them (`Ignored*`) instead of the material looking authored without them; any other unread OpenPBR input is logged. USD material cache version 10. **Cold = cached:** `SlabLoweringTests` `ManifestRoundTrip` (USD manifest) and the new `SceneCacheRoundTrip` (glTF scene section: OpenPBR, coat slot, transmission, UV transform; an older material version falls back to the source) check that a replayed description lowers to the same dump. **Live** (SLAB23, `usdpreview`, sky + sun, deferred VSM): the clearcoat, specular-workflow (gold reflection over near-black diffuse) and ior 1 (no highlight) spheres and the 45°/×2 transformed checker all render as specified. Open: an explicit response-mix mode for authored metal/dielectric boundaries (TG §8.1). |
| P5.1 | Validated on the static path; the protocol path is unexercised. SARP needed no lowering changes: `AssetBridge` (static) and `MaterialBridge` (protocol) already fill `MaterialDescription` with the resolved specular, gloss convention, normal space, `brnifly*` policy and the CS OpenPBR parameters/textures, and BR lowers them. Added: the SARP benchmark report lists per-family backend counts (`material_backend_<family>_slab/legacy_*`, from `GetMaterialBackendStats`); static alpha-tested materials and terrain now carry their `SARPSurfaceSemanticFamily` (AlphaTested, Terrain) for records and inspection, as the protocol path already did. **SARP MO2 benchmark** (SaveLab, Whiterun 3,−3 r13; 2026-12-07): all 4066 static materials and the terrain material render on slab, none routed or template-less. Path traced (SARP's default) 2+2 runs and raster + stochastic 1+1: status stable throughout; applied/published placements 19616, live objects 7515, draw records 25923/25924, material textures 791, alpha-tested 208, identical in every run; no count differs systematically between backends; time to stable, three alternating warm pairs on the default path: legacy 3.53/3.72/3.77 s (mean 3.68), slab 3.60/3.85/3.53 s (mean 3.66), readiness stall 2.2–2.4 s on both; no difference. Two earlier slab runs of 5.6 and 6.3 s did not repeat. Lit HDR mean luminance slab/legacy 0.9990 (raster) and 1.0002 (PT, same view); per-pixel differences are dominated by the camera, time and wind not being frozen, so a per-pixel attribution needs a frozen capture. Open: protocol (runtime object) materials need a scene with live actors; CS `PBRFeatures` coat/fuzz assets pinned by source identity; a frozen-camera capture for interiors/LOD transitions. Raster + VSM still removes the device on both backends (pre-existing, unrelated). |
| P5.4 | Terrain and alpha consistency done. Terrain lowers the blended sample to one slab: in the raster capture every terrain pixel (family 2, 394k) has a Single header. Alpha-tested materials write SingleCoverage (family 1, 171k). Grass writes a Single slab through the contributor in both sessions. Alpha: the hardware raster now tests one coverage, factor × base alpha × opacity, as the software raster, ray any-hit and the OMM bake (whose identity keys cutoff and factor) do (BF-27). Open: 110 covered pixels (0.01%) at foliage edges where visibility kept the sample but evaluation's alpha rejected it (fallback record, no header); two-closure terrain transitions (TG §9.5) not trialled; foliage transmission waits for Phase 6. |
| P5.5 | Done for the existing writers. The surface writers are material evaluation (`canonicalSurface.hlsl`) and the contributor interface (`MaterialsWriteSurface`, `surfaceContributor.hlsli`): grass on the slab path, hair on the domain path with its fibre BSDF; both write identity, records and the slab header (contract in `include/SARP/RenderModule/Surface.h`, `SARPContributorAbiAudit`). Legacy decals are parameter edits. A material-layer decal contributor (edits inputs before closure storage) has no user yet. |
| P5.6 | Stages 0-10 of [Materials_Module_Plan.md](Materials_Module_Plan.md) done 2026-12-08 (status per stage in its §8). The material system's model is the in-tree module `Plugins/Materials` (`ORGMaterials::Materials`): SlabCore under it; the program registry, row selection (`LowerProgram`), binding spans and GPU rows (`MaterialGpuTypes.h`); the surface contract (`SurfaceContract.h`, the `materials.surface.write` interface) and the lighting passes' declarations (`ClosureLighting.h`); material classification and evaluation (`MaterialEvaluation.h`, entry shaders `materialClassify.hlsl`/`materialEvaluate.hlsl`); the closure, surface and material-input HLSL (`MaterialsShaders/include/`, including the material half of `utilities.hlsli`). It reaches BasicRenderer only through three HLSL host interfaces (`materials.textures.v1`, `materials.geometry.v1`, `materials.debug.v1`; BR's in `shaders/host/materials/`) and the module services. BasicRenderer keeps the input description and lowering, the material store with row publication and texture gating, texture streaming, the evaluation adapter, the terrain region evaluation and the lighting passes (MM2-MM4; publication stays in BR, a change from this row's original wording, because it is built on BR's async state graph). Both boundary audits are strict at zero (`MaterialsModuleBoundaryAudit`, `MaterialsModuleOwnBoundaryAudit`), and the module configures, builds and passes its CPU tests on its own. Every stage was checked on the synthetic scenes against warm baselines (raster within repeat noise; PT within its run-to-run variance). Stage 11 (P5b.5 kind registration) done 2026-12-08. Stage 12 (SARP build, deploy, preprocess, SaveLab) done 2026-12-08: stable in raster+stochastic and PT, every material on slab, every covered pixel with a layout-6 header; open items BF-43 and BF-44 (Materials_Module_Plan §8). |

**References:** TG §8; [R9], [R12]; [TESTING](../../TESTING.md); [SARP benchmark](../../../scripts/sarp_mo2_scene_benchmark.cmd).

---

## Phase 5b — Closure kinds and legacy retirement

**Goal.** Retire the legacy (OpenPBR layered) lighting path, and let a module add slab types without editing the composer or
the lighting paths. Decided 2026-12-07 with the owner: one closure contract, checked by the shader compiler, that every slab
type implements; fuzz and glints are its first new users.

**Why the legacy backend could not simply be deleted.** After the session switch was retired (P5 status), materials still
reach the legacy path for three reasons: lowering routes fuzz and glints there (slab has neither); pixels with no slab
header (evaluation's fallback writes, the hair domain path) are lit by the OpenPBR loop; and the path tracer samples the
OpenPBR BSDF for non-slab hits. OpenPBR as the *input* description stays: importers, the scene cache and lowering read it.

### The contract

Three extension points, because they compose differently:

| Kind | Role | Today | First new |
|---|---|---|---|
| Closure kind | A lobe set with its own normal and area weight: evaluated, sampled, guided, albedo known | GGX + EON slab (also the coat's own reflection, zero diffuse) | Fuzz reflection (sheen) |
| Cover kind | A Layer's top summarized as one interface: transmission tau(mu), interreflection g with what is beneath | Dielectric coat | Fuzz layer |
| Distribution variant | Replaces D inside a closure kind's specular lobe; G, F and every albedo stay the smooth lobe's | — | Glints (Kemppinen et al. 2025) |

Every kind implements, in HLSL, an interface the compiler checks: a kind is a struct implementing `ISlabClosureKind` or
`ISlabCoverKind`, and DXC rejects one that misses a method or changes a signature. (The renderer's BRSL pass first lost both:
tree-sitter-hlsl had no `interface` rule, and pruning cut member functions out of their structs. Fixed 2026-12-07 in the
grammar, panthuncia/tree-sitter-hlsl `03a69d5`, and in ORGModuleServices' pruning, which keeps member functions with their
type; `ORGShaderSlotsTests` "types and members".)

- closure kind (two lobes, `SLAB_LOBE_SPECULAR` and `SLAB_LOBE_DIFFUSE`): `EvaluateLocal(c, L, V)` (diffuse/specular split,
  no cosine), `Albedo(c, mu_v)`, `AverageAlbedo(c)`, `LobeEligible(c, lobe)`, `SampleLocal(c, V, u, lobe)`,
  `PdfLocal(c, L, V, lobe)`, `Shape(c)` (the specular lobe's roughness for the guide and the prefiltered environment, and the
  colours AO multiplies), `GuideInverseEss(c, mu_v)`;
- cover kind: `Transmission(cover, mu)`, `Interreflection(cover, belowDiffuse, belowSpecular)` (the scales g per lobe and for
  emission), `Roughness(cover)` (the top interface's, for guides), `MeanRoundTrip(cover)` (tau(L) tau(V) averaged over
  cosine-weighted directions: what an outer cover's interreflection sees of what lies beneath this one). Covers nest: each
  names its parent (the cover above it), and a closure's transfer is the product along its chain (P5b.1);
- both: a fixed payload (three `float4`) whose meaning is the kind's own, and `Encode`/`Decode` into deferred storage within a
  declared budget (the header names the kinds; P5b.1).

Each kind has a CPU twin in SlabCore (a C++ class behind the same methods, f64) and must pass the generic tests every kind
runs: GPU against CPU on WARP, a white furnace (albedo <= 1, Evaluate integrates to DirectionalAlbedo within the stated
approximation), sampling (histogram against Pdf, `value = f / pdf`), and layering under each cover kind. A kind that cannot
give an albedo cannot be layered and belongs on the domain path (hair).

**Dispatch.** HLSL has no runtime polymorphism. Dispatch is a `switch` on the kind id per method (`SlabClosureKind<Method>`,
`SlabCoverKind<Method>`) in `Plugins/Materials/shaders/include/slabKinds.hlsli`, which SlabCore's registry generates (`GenerateKindsHlsl`,
`SlabCore/SlabKinds.h`) together with the kind ids, the interfaces and the kinds' includes. The built-in kinds'
file is checked in; `SlabSurfaceTests` (`KindsHlslCurrent`) fails while it differs from the generator's output and rewrites it
under `SLAB_WRITE_KINDS_HLSL=1`; a module that registers kinds gets a generated file under a shader root registered before any compile
(shader-store keys hash file contents, so a new kind set recompiles what includes it). Tile classification specializes
deferred and stochastic permutations by the kinds a tile uses, so a kind costs only the pixels that have it.

**Graph.** SlabCore's `Slab` leaf gains a kind and that kind's parameters; a `Layer`'s top names its cover kind. The compiler,
templates and storage tiers are unchanged by the kinds themselves: a template is a shape, the kinds fill it.

### Steps

| Step | Work | Exit |
|---|---|---|
| P5b.0 | Contract and restructure, no visual change: generic closure/cover payloads with a kind id on GPU and CPU; the slab BSDF becomes the `Slab` closure kind and the coat the `Dielectric` cover kind; every lighting path calls the dispatch. | Every existing Slab test passes unchanged in tolerance (`SlabSurfaceGpuTests`, `SlabSurfaceTests`, `SlabGpuTests`, `SlabStorage`); the dispatch file equals the generator's. |
| P5b.1 | Fuzz: a `Fuzz` closure kind (sheen lobe) and a `Fuzz` cover kind (albedo-scaling transmission), stored with header kind bits; lowering stops routing fuzz. | Kind tests above; the `gltfext` sheen sphere lit by slab in deferred, stochastic and PT; `route_fuzz` 0. |
| P5b.2 | Glints: Kemppinen et al. 2025 as a distribution variant of the `Slab` kind's specular lobe; footprint from visibility-buffer UV gradients (raster) and ray cones (PT); its stored inputs within the payload budget; layering keeps the smooth lobe's albedo. | Dense-limit test (mean D_glint / D_GGX -> 1), brute-force neighborhood test, sampling test; `route_glint` 0. |
| P5b.3 | No header-0 pixels: evaluation's fallback writes a Single slab; the hair domain surface is skipped by the generic lighting, not lit as OpenPBR. | Captures show a header on every covered non-domain pixel. |
| P5b.4 | Delete the legacy lighting and BSDF path and every fork that chooses it (`MATERIAL_SLAB_SINGLE` branches, OpenPBR lighting in `lighting.hlsli`, `IBL.hlsli`, `utilities.hlsli`, `pathTracingBsdf.hlsli`). | Tests and the SARP benchmark green; shader line count reported. |
| P5b.5 | Module registration API: a module registers closure/cover kinds (HLSL file, payload, CPU twin, lowering from its graph node). Lands with or after P5.6. | A test kind registered from outside BR passes the generic kind tests. |

### Status

| Step | Status |
|---|---|
| P5b.0 | Done 2026-12-07. `SlabSurfaceClosure`/`SlabSurfaceCover` (and SlabCore's `SurfaceClosure`/`SurfaceCover`) are a kind id, a three-`float4` payload, normal, weight/coverage and cover index; the slab BSDF is the `Slab` closure kind (`slabClosureSlab.hlsli`, `SlabMakeSlabClosure`), the coat the `Dielectric` cover kind (`slabCoverDielectric.hlsli`, `SlabMakeDielectricCover`); `slabSurface.hlsli`, `slabLighting.hlsli` (builders, IBL) and the path tracer's guide reach them only through the dispatch. CPU twins: `ClosureKindModel`/`CoverKindModel` in `SlabKinds.cpp`. All 9 Slab tests pass unchanged; `SlabSurfaceGpuTests` packs payloads generically. SARP raster+stochastic lit capture against the pre-change shaders: lit mean ratio 1.0001, per-family header coverage unchanged (geometry differs run to run, so no pixel diff); the PT run is stable with no shader diagnostics. |
| P5b.1 | Done 2026-12-08. **Kinds.** `Fuzz` closure kind (`slabClosureFuzz.hlsli`, `MakeFuzzClosure`): Zeltner, Burley and Chiang 2022's sheen LTC from OpenPBR's published 32 × 32 table (`SlabTables::fuzz`, built from the data at start-up, not baked; `Builtin::Slab::FuzzTable`), evaluated in a view-aligned frame, sampled exactly through the LTC, albedo color R(mu_v). `Fuzz` cover kind (`slabCoverFuzz.hlsli`, `MakeFuzzCover`): tau(mu) = 1 - R(mu) untinted, the fibres returning color E_avg downward on each pass (interreflection and mean round trip (1 - E_avg)^2). **Nested covers:** `SurfaceCover::parent`, capacities 3 closures / 2 covers; each cover's interreflection weights the closures beneath it by the deeper covers' `MeanRoundTrip`. **Albedo throughput** is now a 3 × 3 grid of the lobe's own samples weighted by f cos / pdf (four unweighted points left a metal under a coat 2% bright at grazing views, under a fuzz and a coat 4.4%; now within 1.1%); the GPU loops are `[loop]` (WARP's JIT ran out of heap unrolled). **Storage layout 3:** header bit 17 marks a fuzz layer, its record in a BasicRenderer-private plane `br.surface.slab-fuzz` (R32G32_UInt: sqrt(colour) as three 10-bit unorms; weight and roughness as 10-bit unorms). A deliberate exception to D5: the payloads already hold the coat, and the fuzz must coexist with it; 8 bytes, written and read only where the bit is set. `SlabHeaderHasCoat` (HLSL and SlabCore) names the coated case: closures are the base, the coat's reflection when coated, the sheen when fuzzed, so a fuzz-only pixel's two closures hold no cover (the first live run decoded garbage covers there, losing the sun on the sheen sphere, until `GetFragmentInfoCanonicalSurface` used it). **Graph and compiler:** `SlabDesc::kind` (fuzz colour in `diffuseAlbedo`, fuzz roughness in `roughness`, no medium); validation keeps a fuzz slab on a Layer's top (W?(fuzz)); it is part of the topology hash (`kSlabProgramCompilerVersion` 3); the optimizer no longer prunes the base under a full-coverage fuzz (it transmits); Mix never blends different kinds; a tier that must fit a fuzz layer into one slab drops it and records the loss. New template `Layer2` = W?(Layer(W?(Slab), W?(Layer(W?(Slab), W?(Slab))))) (`SLAB_TEMPLATE_LAYER2`, two covers in the GPU composer; WARP within 6e-4 on nested covers). The CPU reference composer (`SlabCompose`) composes fuzz slabs through the kinds: against the lighting's `SlabSurfaceModel` on velvet and fuzz over varnished gold the BSDF agrees within 1e-4, the albedo within 1.1% (the kinds' 3 × 3 transfer). **Lowering:** OpenPBR fuzz lowers to `Layer(Weight(fuzz, fuzz_weight), everything else)`, over the coat (Layer2 with one, Layer without); `RouteFuzz` (and `RouteCoat`) only beside glints. Material rows: Layer2 is tier 2, three closures. **Live** (SLAB23 `gltfext`, sky + sun): the sheen sphere stores 82,783 fuzz pixels (colour 0.9, weight 1, roughness 0.5 as authored), Layer, two closures, tier 1; deferred, stochastic and PT show sun shading, the base's highlight through the fibres and the sheen rim, the raster/PT ratio as red_dielectric's within the sky-tinted rim's channel shift (2.00/1.38/1.23 against 2.16/1.64/1.42); `slab_storage_decode.py` reads layout 3 clean. SARP SaveLab raster+stochastic: `route_fuzz` 0 (no fuzz in its statics), header coverage per family unchanged, lit mean 0.9998. All 9 Slab tests pass. **Open:** BF-28, the split-sum IBL takes the sheen's environment at roughness 1 through the GGX prefilter, which misses the sheen's grazing shape: 61% off angular integration under a sun lobe at grazing views (`SlabSurfaceTests` bound 0.65; a constant environment is exact). A sheen prefilter (or the stochastic path's sampled environment) would close it. The GPU composer (`slabCompose.hlsli`, test-only) is still kind-unaware. |
| P5b.2 | Done 2026-12-08. **Model.** Kemppinen et al. 2025's glinty NDF as a distribution variant of the `Slab` kind's specular lobe (`SlabGlint.h`, `slab/slabGlint.hlsli`): the glint modulates closure 0's specular; its pdf, albedo, sampler and the stochastic guide stay the smooth lobe's, so layering above it (a coat over a glinted base) composes as before. No closure is added. `SlabCore` tests: `DenseLimit` (mean D_glint / D_GGX -> 1 across levels, blends, roughnesses), `NeighbourhoodMatchesBruteForce` (the 2 × 2 × 2 × 2 neighbourhood plus its compensation equals the sum over every candidate), `Sampling` (the smooth sampler's estimate matches the quadrature of the glinted Evaluate); `SlabSurfaceGpuTests` adds glinted metals and a glinted varnish base. **Material input.** `MaterialGlint` {density (facets per unit UV area), microRoughness (alpha*), filterWidth (pixels)} replaces the legacy `glintParameters` float4 (`PackMaterialGlint`; `glTF` reads `BR_materials_glint`); cache versions: NIF payload 55, USD material manifest 11, scene cache material 3, SARP terrain material cache 10. The glint UV is the base colour's bound UV sample, else UV set 0 (builders append set 0 for glinted materials); triplanar materials use the dominant-axis projection; terrain uses its XY times the dominant glint layer's `uvScale`, with world-derivative gradients. Footprint: visibility-buffer UV gradients in raster, ray cones in PT (`pathTracingHit` no longer forces glints off). **Storage layout 4:** header bit 18 marks a glint, its context (level, blend, footprint sigma, micro-roughness) in a second private plane `br.surface.slab-glint` (R32G32B32A32_UInt; D5 exception as the fuzz plane); a glinted pixel is complex (`SlabHeaderIsComplex`), so the one-closure deferred class compiles the variant out. The legacy glint (`EvaluateGlintContribution`, `CLOD_FORWARD_GLINT` blocks, FragmentInfo fields, payload profile 3) is deleted; lowering no longer routes glints (`HasGlint` is recorded, `route_glint` 0). **Live** (SLAB24 `glint` layout, sky + sun): deferred decode 553,414 glint pixels, levels 5–23, micro 0.0202, `slab_storage_decode.py` layout 4 clean; deferred and stochastic show sparse glints in the sun highlight, the dense sphere ≈ smooth, the coated sphere glints beneath its coat; PT also glints across the sky reflection. The raster split-sum IBL stays smooth for glints by design (the prefilter has no footprint); the stochastic path's sampled environment and PT are the glinted environment. SARP SaveLab raster+stochastic: `route_glint` 0, `legacy_routed` 0, no glinted statics in view. The lit mean moved 0.2498 → 0.2471 (bottom third −4.5%), reproduced in a second run: stored inputs per slab class are equal, and the difference is tree shadows on the ground and foliage that the earlier runs lacked, with the static slab material count 4066 → 2584. Attributed to the payload regeneration the version bump forced: payload version 54 had stood since 2026-09-27 while NIF/SARP conversion code changed, so earlier runs used payloads built by older code (see the open item). Not attributed to one commit. **Open:** BF-29, the Community Shaders glint mapping is an uncalibrated convention. Payload cache versioning does not cover conversion-code changes, so stale payloads can survive any number of converter changes; a converter hash in the payload identity would close it. The intermittent preprocessor failure "mesh preprocessing artifact failed: bad function call" (static scene recipe plans) passed on retry. |
| P5b.3 | Done 2026-12-08. **Storage.** Layout 5: header bit 19 marks a domain pixel (`SlabHeader::domain`, `SlabHeaderIsDomain`, `SlabMakeDomainHeader`; HLSL, SlabCore and `slab_storage_decode.py` in step), zero closures, never complex. A cleared header (0) now means background only. **Writers.** Material evaluation always writes a slab: `SelectSlab` defaults every program to the Single template, and non-writable templates (mixes) and legacy-routed descriptions render as Single (`MaterialBackendFamilyStats::fallbackSingle`, report key `fallback_single`, replacing `legacyTemplate`). `canonicalSurface.hlsl` lost its non-slab forks and the profile-1 coat/fuzz payload. The contributor domain path writes the domain header; the slab path writes Single. **Hair (deviation from the row's wording).** Hair's surface path writes a placeholder rough dielectric (the attach's `color`/`roughness`), not the fibre BSDF, which lives only on the layered path and writes no surface; so the hair surface write moved to the contributor slab path (header Single, lit generically). The domain path stays in the contract with no live user (P5b.5). **Consumers.** Deferred writes emissive only and returns on domain pixels; stochastic's `StochasticHostLoadSurface` and specular IBL skip them; tile classification counts them simple. **Check.** `slab_storage_decode.py` reads the identity and linear depth (added to the `surface` capture list) and fails on `covered_without_header`; `capture.hdr` raw targets take their row size from the format, not from the pitch. **Results.** Slab ctests and MaterialEvalVariantTests 11/11. Fixtures, gltfext and glint (deferred_vsm, stochastic, 2 frames each) and hair_single: 0 covered pixels without a header (2.83 M, 2.77 M, 2.69 M and 0.16 M covered); glint HDR matches P5b.2 (p99 relative 0.0165 deferred, 0.0007 stochastic); gltfext differs from P5b.1 only by shadow-noise speckle; the hair placeholder is slightly warmer and brighter than under the legacy loop. SARP not run. |
| P5b.4 | Done 2026-12-08. **Deleted.** The OpenPBR layered BSDF on every path: its light loop, BRDF frame and IBL in `lighting.hlsli` (736 → 342 lines) and `IBL.hlsli` (912 → 95, helpers only), the OpenPBR fragment population and legacy payload decode in `utilities.hlsli`, the OpenPBR lobes and sampler in `pathTracingBsdf.hlsli` (340 → 98), the guide's OpenPBR middle term in `stochastic_surface.hlsli` (417 → 201; `STOCHASTIC_GUIDE_CHEAP_BRDF`, `_MID_*`, `_PIXEL_BRDF` gone), the OpenPBR LUTs (`OpenPBRLookupResources`, `Builtin::OpenPBR::*` and every pass declaration of them), `MATERIAL_SLAB_SINGLE`, `MaterialCompileSlabSingle`/`PSO_SLAB_SINGLE`, `UsesSlabSingle`, the forward metal flag (`CLOD_FORWARD_METAL`), `MaterialBackend` and the `Route*` lowering reasons, and the `legacy_routed`/`route_*` report keys (BR `material.backend`, SARP `material_backend_*`). OpenPBR stays the input description. **One model.** Deferred, forward/AVBOIT, RT reflections, stochastic and the path tracer all light a `SlabSurface` through `lightFragmentSurface` or the closure API. Forward, ray and PT hits build theirs with `BuildSlabMaterialSurface` over `MakeSlabMaterialBase`, the closure-0 builder `canonicalSurface.hlsl` now uses too, so the metal F0 and the cover F0 (untinted, BF-23) match storage. `FragmentInfo` keeps only what slab lighting reads. The RT reflection trace skips domain pixels (the composite already did). **Results.** Shader lines (`find BasicRenderer/shaders -name "*.hlsl*" \| xargs cat \| wc -l`) 28153 → 26262; plugin shaders unchanged (70312). Slab ctests, MaterialEvalVariantTests, ShaderPreprocessTests, RendererShaderStoreTests and SARP's audits pass (17/17); SARPRendererHost builds. Live (fixtures, gltfext, glint × deferred_vsm, stochastic, pathtraced; hair_single), no shader failures: per-object means within ±0.2% of P5b.3 in raster, and in PT within noise at equal run timing. Pixel differences are repeat noise (jitter phase; P5b.3's own repeats differ as much). The exceptions are attributed: a VSM shadow-state change on one floor patch (deferred only), fibre state in hair. Found while checking: the fixtures PT mirror highlight depends on run timing (−12…−20% in runs with cached shaders, either exe), not on this change. SARP not run. |
| P5b.5 | Done 2026-12-08 as stage 11 of [Materials_Module_Plan.md](Materials_Module_Plan.md) (details, numbers and deviations in its §8). A kind registry in SlabCore (built-in ids 0-15, registered 16-31; `Materials/MaterialKinds.h` registers a kind's CPU twin and shader root). The HLSL dispatch is generated in two levels: the checked-in built-in `slabKinds.hlsli` falls through to `MaterialsKinds/slabRegisteredKinds.hlsli`, which is generated for the registered set before anything compiles (a no-kinds stub otherwise), so every consumer gets a registered kind without edits. Storage layout 6: header bits 20-24 name one registered closure kind per pixel, with its 16-byte record in `materials.surface.slab-ext`. Lowering takes `MaterialDescription::extensionKind {name, parameters}` (glTF `BR_materials_kind`). The external test kind `EXTERNAL_DIFFUSE` (Fujii Oren-Nayar, `Plugins/ExampleMaterialKinds/`) passes the generic kind tests on CPU (`SlabKindGenericTests`) and WARP (`SlabKindGenericGpuTests`, every kind's HLSL against its CPU twin). Open: stored forms for registered cover/variant kinds, textured kind parameters, contributor registration. |

---

## Phase 6 — Optical extensions by measured demand

**Order:**
1. Parity for authored coat/fuzz/glint features already in content, before their compatibility path is retired.
2. Anisotropic bases (Kulla–Conty parameterization [R11]) and the secondary specular lobe (haze [R14]) as a convex combination.
3. Thin scattering medium (S23 pp. 30, 89; TG §2.5), with an explicit fallback by distance/footprint.
4. Bottom-layer subsurface with canonical MFP units (TG §2.4–2.5).

**Separate investigations** that are not on this roadmap: rough spatial refraction (TG §2.6), interlayer multiple scattering [R10], arbitrary MaterialX/MDL import, glints beyond the existing model.

**Per-feature template**, each delivered as its own work item:
- source fixture;
- CPU or offline reference (openpbr-bsdf where it applies);
- direct, IBL and PT behaviour;
- sampling method and PDF;
- storage bits and tier placement;
- low-tier approximation;
- incremental bytes, shader time and fallback behaviour.

**Gate per feature:** energy and sampling verified across the supported parameter range; an animated reference scene inspected at two quality tiers; costs published. Features advance independently, so a costly effect cannot hold up the common renderer.

---

## 12. Decisions needed before Phase 1

All ten were accepted as recommended on 2026-12-07.

| ID | Decision | Recommendation |
|---|---|---|
| D1 | Home of the CPU compiler/reference | Standalone `SlabCore/` like `LensCore`: testable without a GPU device, and reusable by tools and SARP's preprocessor. The materials module depends on it. |
| D2 | Fix any pre-existing V1 defect ahead of the slab path? | No, unless it stops a baseline from being read. Each is fixed where the slab rework replaces the code (P0.5). |
| D3 | Phase 1 slab parameter storage | Extend `PerMaterialOpenPBRCB` rather than adding a fourth table before Phase 3. |
| D4 | GPU program form | Fixed templates first; generated per-topology HLSL only if templates prove insufficient. |
| D5 | Second-closure storage | Reuse `Payload0/1` under a slab header; add a private plane only if precision or bandwidth measurements demand it. (P5b.1 added one, `br.surface.slab-fuzz`, because a fuzz must coexist with the coat the payloads hold; P5b.2 a second, `br.surface.slab-glint`, for the glint context beside both.) |
| D6 | Meaning of the V1 `NormalRoughness` projection for layered pixels | Top visible interface, because SSR, AO and denoisers see the coat. Revisit for the stochastic specular guide if lower highlights smear (TG §9.4). |
| D7 | Diffuse model for native slabs | EON (current OpenPBR diffuse) for parity; Chan retroreflective diffuse as a Phase 6 option. |
| D8 | Canonical distance unit | Meters, converted at importer boundaries. |
| D9 | Module home and timing | `Plugins/Materials/` from Phase 1 for new module-shaped code (shaders, public interfaces); move existing `MaterialManager`/publication/passes in P5.6. Alternative: an `ORG-Materials` repository from the start, like the other ORG modules. That has a higher setup cost while the IR is still changing weekly. |
| D10 | Contributor interface shape | Two paths (material inputs, domain guide projection) through one `MaterialsWriteSurface` entry point and registration on the module host (§4.6). The alternative — contributors keep writing V1 and also write the header — retains today's failure mode. |

## 13. Risk register

| Risk | Where it bites | Mitigation |
|---|---|---|
| Deferred is already DRAM-bound | P3.5, P4.1 | Closure 0 in V1; reuse payload planes; read extension planes only when the header says so; classification only where it pays. |
| Register pressure in the general lighting shader | P4.1, P4.2 | Templates plus per-class lighting variants (TG §6.3: 40/56/128 VGPR classes); keep the shadow-mode specialization. |
| Intended corrections mask real regressions, because appearance is allowed to change | P1.6, P5 | Every difference is attributed in the feature matrix and checked against an independent reference; the "same render" tolerances still gate packing, storage and dispatch changes. |
| Stale slab header after a contributor overwrites a pixel | P3.7 | Contributor interface owns the header; per-frame clear; alternating-pixel test. |
| Module boundary erodes before extraction | All phases | `MaterialsModuleBoundaryAudit` from Phase 1; lighting consumers only through the closure API. |
| PSO and compile-flags slot growth | P2.6, P3.2 | Templates; the program ID is a small key field; slot count reported in `slab.report`. |
| Mask correlation errors | P2.1 | Shared-expression detection; documented approximation; enumerated-path tests. |
| Stochastic guide misses lower lobes, raising variance | P4.3 | Mixture guide with full support; time-to-quality gates. |
| Streaming/publication races with new tables | P3.1 | Same atomic `writeSequence` rule; reuse the ownership guards; radius-20 flight. |
| openpbr-bsdf and BR's OpenPBR disagree | P1.1 | Treat disagreements as findings to classify (LUT resolution, model version 1.1 vs BR's), not as automatic failures. |

## References

Internal:
- **TG** — [Slab technical guide](Slab_Technical_Guide.md)
- **S23** — local copy [`2023 Siggraph - Substrate-1.pdf`](2023%20Siggraph%20-%20Substrate-1.pdf); see TG §11 for its recommended page ranges

External:
1. Hillaire & de Rousiers, *Unreal Engine Substrate: Authoring Materials That Matter*, SIGGRAPH 2023 Advances. [Deck](https://advances.realtimerendering.com/s2023/2023%20Siggraph%20-%20Substrate.pdf) · [Course](https://www.advances.realtimerendering.com/s2023/index.html)
2. Epic Games, [Substrate Materials Overview](https://dev.epicgames.com/documentation/unreal-engine/overview-of-substrate-materials-in-unreal-engine)
3. Epic Games, [Programming with Substrate GBuffer Formats](https://dev.epicgames.com/documentation/unreal-engine/programming-with-substrate-gbuffer-formats)
4. Epic Games, [Importing MaterialX Files](https://dev.epicgames.com/documentation/unreal-engine/importing-materialx-files-in-unreal-engine)
5. Not cited directly by this plan; it is TG's reference 5 (Unreal Fest Stockholm 2025, see TG §11). The number is kept so RN numbers match the guide.
6. Karis, *Real Shading in Unreal Engine 4*, SIGGRAPH 2013. [Notes](https://cdn2.unrealengine.com/Resources/files/2013SiggraphPresentationsNotes-26915738.pdf)
7. Turquin, [*Practical Multiple Scattering Compensation for Microfacet Models*](https://blog.selfshadow.com/publications/turquin/ms_comp_final.pdf), 2019
8. Zeltner, Burley & Chiang, [*Practical Multiple-Scattering Sheen Using LTCs*](https://disneyanimation.com/publications/practical-volumetric-sheen/), 2022
9. ASWF, [OpenPBR Surface specification](https://academysoftwarefoundation.github.io/OpenPBR/index.html); Adobe reference implementation vendored at [`openpbr-bsdf`](../../openpbr-bsdf/)
10. Belcour, [*Efficient Rendering of Layered Materials using an Atomic Decomposition with Statistical Operators*](https://belcour.github.io/blog/research/publication/2018/05/05/brdf-realtime-layered.html), SIGGRAPH 2018
11. Kulla & Conty, *Revisiting Physically Based Shading at Imageworks*, SIGGRAPH 2017 PBS course (energy compensation, albedo scaling, anisotropy parameterization)
12. Khronos, [glTF material extensions](https://github.com/KhronosGroup/glTF/tree/main/extensions/2.0/Khronos) (`KHR_materials_*`)
13. Heitz, [*Sampling the GGX Distribution of Visible Normals*](https://jcgt.org/published/0007/04/01/), JCGT 2018
14. Barla et al., *A Composite BRDF Model for Hazy Gloss*, EGSR 2018 (cited from S23 p. 86)
15. Weidlich & Wilkie, *Arbitrarily Layered Micro-Facet Surfaces*, GRAPHITE 2007 (Fresnel transmission, total internal reflection and absorption between layers)

Codebase docs: [stochastic lighting](../stochastic_lighting.md) · [lighting](../lighting.md) · [deferred experiments](../deferred-shading-optimization-experiments.md) · [scripting](../scripting.md) · [renderer architecture](../renderer-architecture.md) · [TESTING](../../TESTING.md) · [SARP material publication](../../../docs/material_publication.md) · [SARP path tracing](../../../docs/path_tracing.md)
