# Module boundary survey: Materials, CLod and Transparency against BasicRenderer

Surveyed 2026-12-11, after OP5 stage 14f, read-only. Owner decisions taken the same day are in §6. The plan stages that
act on it are in [Materials_Overhaul_Plan.md](Materials_Overhaul_Plan.md) §11.1. The resource design that decision R2
asked for is [Module_Resource_Ownership.md](Module_Resource_Ownership.md).

**2026-12-22:** nothing uses ORGModuleServices' facade any more, and its `dev` has removed it. Materials and BasicRenderer, its last users, add modules through ORG's own
extension API (`IRenderGraphExtension`, `ModuleManifest`, `ModuleBindings`). What this document says about `facade::` types is history.

Paths are relative to the BasicRenderer repository. `host/` means `BasicRenderer/shaders/host/` and `Inc/` means
`BasicRenderer/shaders/Include/`. Line numbers are as of the survey and will drift.

The questions:

1. What is the material library's interface with BasicRenderer, and what does a host have to provide?
2. Do Transparency and CLod depend on the material representation, explicitly or implicitly?
3. What is the target, where each module stands alone and the application glues them?

## 1. Verdicts

**Materials against BasicRenderer.** The shader-side split is mostly right; ownership is wrong.

- The module does not depend on host code. `MaterialsModuleOwnBoundaryAudit` holds: no CLod, OIT or host includes and no
  `Builtin::` names in `Plugins/Materials`. The compiled-program host interface (`materialProgram.hlsli:14-40`: 2 types
  and 8 functions) has the right size and shape. Hair implements it in 135 lines with no program table
  (`host/hair/hairProgramHost.hlsli`), which shows a second client can.
- About 2,650 lines of generic program machinery live in the host, in
  `src/Integrations/Materials/Programs/BrMaterialPrograms.{h,cpp}`: the instance pool, the constant, span and dynamic-record
  buffers, footprint readback, coalescing, the proxy, record-pool growth, bin record words and the code generation of the
  displacement dispatch.
- The host creates every buffer the module's passes need: 10 classification buffers (twice, once for ray hits), 4 lookup
  tables, the record pool and cursor, and 14 `Materials::Programs::*` buffers. The 14 carry the module's prefix, but no
  module shader reads them by name.
- Two interfaces are dead or inverted. `materials.textures.v1` (1 type, 11 functions) has had no consumer since stage 14d.
  The module never calls the `materials.debug.v1` hooks.
- Storage encoding is copied into the host: `Inc/slab/surfaceContributor.hlsli` duplicates the module's surface write.
- The module writes SARP's identity record and uses SARP's resource names.

**Transparency.** Clean. No reference to slab, surface records, `MaterialInfo`, coverage rows, bins or MaterialX. Its whole
contract is `oitFragment.hlsli` (Q and premultiplied radiance); its host obligations are 3 imports and 1 hook. It is the
model the others should follow.

**CLod.** No explicit dependency on Materials: it includes nothing from `MaterialsShaders/`, material slots are opaque, and
the slab knowledge sits in BasicRenderer's `Inc/materials/clodHost*.hlsli`, where it belongs. It has implicit dependencies
(§3): coverage is assumed to be a function of the raster material and UV set 0 only; host and terrain concepts sit in its
public headers; it sets a host lighting define. It depends on Transparency explicitly and optionally, through the OIT
contract only, which is fine.

**The target.**

- Transparency already is one: an extension that owns its resources, declares imports and needs one hook.
- Materials becomes the same: a module that owns its buffers, tables, pool and program runtime; its surface addressed by
  module names the host binds; the program host interface cut to geometry and sampling; identity left to the host.
- CLod generalises its raster coverage interface for OP6 (the UV set, then a richer sample for class 3) and moves its
  terrain and bin concepts behind host hooks, which mostly happens in OP7.
- The host glue that remains is a fetch (CLod sample to material inputs), a bin map (CLod slot to program instance) and a
  shade (surface to lighting), each in one place instead of copied across four consumers.

## 2. Inventory of host obligations

"Needed" means needed by the module as written at the survey. "Proposal" is the survey's; §6 says what the owner decided,
and the plan's §11.1 says in which stage each item lands.

### 2.1 Include prefixes and files

| Item | Where | Needed | Proposal |
|---|---|---|---|
| `MaterialsShaders/` prefix | `BrModuleShaderRoots.cpp:59-61` | Yes | The module registers it from `Options.shaderDirectory`, as OIT does. BasicRenderer registers prefixes up front only because of shader-store keying. |
| `MaterialsHost/` prefix | `BrModuleShaderRoots.cpp:71` | Yes | Keep: the only prefix the host owns. |
| `MaterialsPrograms/` prefix and folder | `BrModuleShaderRoots.cpp:77-82` | Yes | The module registers it under a generated root the host gives it; merged with Kinds. |
| `MaterialsKinds/` prefix, kind roots, `CloseKindRegistration`, `WriteRegisteredKindsHlsl` | `BrModuleShaderRoots.cpp:86-105` | Yes | One module call, `materials::RegisterShaderRoots(service, generatedRoot)`. |
| `MATERIALS_PROGRAM_HOST_FILE` (alternative program host) | `materialProgram.hlsli:95-99`; hair (`BrHairShaderInterfaces.cpp:122`), SARP grass | Yes | The only mechanism: every consumer names its host file (decision S2). The implicit `MaterialsHost/materials_program_host.hlsli` default goes. |
| `MATERIALS_HOST_SURFACE_WRITE` → `Inc/materials/terrainSurfaceWrite.hlsli` | `host/materials/materials_evaluation.hlsli:15` | Terrain only | Goes in OP7 (terrain as a program). |
| `MATERIALS_FORM_MAX_CLOSURES 3` | `materials_evaluation.hlsli:14` | No: the terrain surface has one closure; the comment cites the deleted writer | 1, or removed. |
| `materials.surface.write` implementation `Inc/slab/surfaceContributor.hlsli`, registered by path | `BrModuleHost.cpp:714`; the file's lines 79-110 | Duplicate: re-encodes guide targets, sqrt F0, identity packing and the SARP record, which `materialSurfaceIdentity.hlsli` already has | Into the module, built on `MaterialWriteSurfaceTargets`. The stale comment at `BrModuleHost.cpp:711-713` goes with it. |

### 2.2 HLSL hooks

| Item | Where | Needed | Proposal |
|---|---|---|---|
| `MaterialsHostClassifyExtent`, `MaterialsHostClassifyPixel` | `materials_classify.hlsli:113-151` | Yes | Keep: the host's binning. |
| `MaterialsHostSurfaceTarget(id)` (11 cases → `Builtin::Surface::*`) | `materials_surface.hlsli:17-46` | Only because names differ | Remove. The module reads its own names and the host binds them (`org::ModuleBindings`), as `oit::in` works. |
| `MaterialsHostSurfaceRecordCursor()` | `materials_surface.hlsli:50-53` | Workaround for the slot scan | Goes with the item above. |
| `MaterialsHostSurfaceView(pixel)` (branches on `PSO_CLOD_RAY_HIT`) | `materials_surface.hlsli:57-73`; called at `materialProgramEvaluation.hlsli:92` | Yes, per consumer | Returned in `MaterialsProgramPixel` by `ResolveProgramPixel`; the kernel already takes `v`. The hook stays for the terrain write until OP7. |
| Evaluation trio: type `MaterialsHostPixelSample`, `MaterialsHostResolvePixel`, `MaterialsHostFinishPixel` | `materials_evaluation.hlsli:25-63` | Terrain only | Deleted in OP7 with `materialEvaluation.hlsli` and `materialHostSurfaceWrite.hlsli`. |
| Program host types `MaterialsHostSample`, `MaterialsHostKernelInput` | `materials_program_host.hlsli:114-150` | Yes | Keep. |
| `MaterialsHostFetch`, `MaterialsHostInput`, `MaterialsHostSpaceMatrix`, `MaterialsHostSampleRole`, `MaterialsHostFieldSurface` | `materials_program_host.hlsli:128-161, 364-480, 506-527, 570-574` | Yes: geometry and sampling are the host's | Keep. |
| `MaterialsHostLoadConstantRow`, `MaterialsHostLoadSpanEntry`, `MaterialsHostLoadDynamicRow` | `materials_program_host.hlsli:197-236`; hair re-implements them (`hairProgramHost.hlsli:44-70`) | Only because the table is the host's | Module defaults over its own table, plus an "inline block" variant for contributors (hair, grass) chosen by define. The host keeps a one-line stable-scene-id hook for instance records. |
| `MATERIALS_HOST_FOOTPRINT_TARGET` | `materials_program_host.hlsli:532-538` | Only because the buffer is the host's | Module default (its footprint buffer, keyed by instance row). |
| `MATERIALS_HOST_GLINT_WORDS` | `materials_program_host.hlsli:544-567` | Partly: only the UV 0 fallback is host knowledge | The module encodes; the host supplies `MaterialsHostDefaultGlintUv(input)`. |
| `MaterialsHostOverlaySource` | `materialKernel.hlsli:240` | Only under `MATERIALS_KERNEL_COMPOSE`, which BasicRenderer never sets | Keep for OP7. |
| `MaterialsHostResolveProgramPixel` | `materials_program_pixel.hlsli:721-785` | Yes | Keep, shrunk. The binding and proxy lookup and the two-sided flip are copied in four consumers (§3). It reads `MaterialInfo` for identity (772-783). |
| `materials.textures.v1`: `MaterialsHostTextureFeedback` and 11 functions | `host/materials/materials_textures.hlsli`; module `materialTextures.hlsli` | **No.** No shader includes `materialTextures.hlsli`. Only `ResolveTextureDescriptor` is used, by the host's own program host (`materials_program_host.hlsli:522`). | Delete both; keep one private host helper. |
| `materials.debug.v1`: `MaterialsHostDebugView`, `MaterialsHostWriteDebugValue`, `MaterialsHostWriteDebugMip` | `host/materials/materials_debug.hlsli`; included by `materialDebug.hlsli:65` | **No.** Only host files call them (`deferred.hlsl:36`, `Inc/canonicalSurfaceDebug.hlsli:7`). | The module keeps `MaterialsDebugViewFromSurface` and the view enum and drops its `MaterialsHost/` include; the hooks become private host code. |
| Input name ids (FNV-1a constants such as `0xc7a83f0d`) | Copied at `materials_program_host.hlsli:305-331` and `hairProgramHost.hlsli:63` | Module values, copied | A generated `materialInputIds.hlsli` from SlabCore's `HlslInputId`, as `slabKinds.hlsli` is generated. |
| `SURFACE_FLAG_SLAB` redefinition | `materials_program_pixel.hlsli:717-719` | Copy of the `slabTypes.hlsli` constant | Include the module header. |
| Record packing in host code (`semanticFamily & 0xffff`, payload profile 0) | `materials_program_pixel.hlsli:779`; `surfaceContributor.hlsli:96-101` | Module and SARP knowledge in the host | Goes with identity (decision R3). |

### 2.3 Defines and root constants

| Item | Where | Needed | Proposal |
|---|---|---|---|
| Program-bin defines (`MATERIALS_EVALUATE_PROGRAM`, `MATERIAL_PROGRAM_FILE`, `MATERIAL_PROGRAM`, `MATERIALS_KERNEL_FIT`) | `MaterialEvaluation.h:212`, supplied by the module | Yes | Keep. |
| Every renderer base define added to every program bin | `BrMaterialEvaluation.cpp:339-356` (`PSOManager::GetShaderDefines(0)`) | Not by the module | Only the fetch's defines (decision S5). Bears on P3 compile time and store keys. |
| Root-constant slots: module 0-1 and indirect 0-3; CLod fetch 4-11 and 17; CLod resolve 12-16; host 18 (binding rows) and 19 (ray hits) | `materialClassify.hlsl:3-5`; `clodFetchRootConstants.h:11-18`; `clodMaterialResolveRootConstants.h:11-15`; `BrMaterialPrograms.h:145-148` | Shared by hand, nothing enforces it | Each owner declares the range it uses or leaves to hosts; the host static_asserts the allocation. |

### 2.4 Resources the host creates

| Item | Where | Needed | Proposal |
|---|---|---|---|
| 4 lookup tables (`materials::res::Slab::*`) | `src/Integrations/Materials/Slab/SlabLookupResources.cpp:53-58` | Yes | The module creates them. |
| `Materials::Slab::TileArgs`, `TileList`, `PixelList` | Named at `Materials.h:33-35`; made and used only by the host (`SlabTileClassificationPasses.h:71-74`, `slabTileClassify.hlsl`) | Not by the module | The names move to the host (decision S3). |
| 10 classification buffers (`evaluation::res::*`), created twice (main and ray hits, `ReflectionHits::` prefix) | `MaterialManager.cpp:348-371`; `RenderGraphBuildHelper.h:106` | Yes | The module creates them, one set per classification instance the host names. |
| Surface targets (11) | `surface::CreateTargets` (module), registered by the host at `RenderGraphBuildHelper.h:516,581` | Yes | The module registers them under its names; the host binds. |
| Record pool and cursor, with growth (`RecordPoolWordsFor`, readback) | `BrMaterialPrograms.cpp:715, 1392` | Yes | The module: the policy already is its own (`SurfaceContract.h:52-68`). |
| `BinRecordWords`, `RecordBases` | `BrMaterialPrograms.h:39` | Yes | The module. |
| `Materials::Programs::{Rows, Constants, Spans, DynamicOffsets, Dynamic, InstanceRecords, Footprints}` (7) | `BrMaterialPrograms.h:150-166` | Generic program storage | The module's program runtime. |
| `Materials::Programs::{Bindings, ProxyRows, RayHitBins, Displacement, ForwardBuckets}` (5, all keyed by material row) | Same place | Host concept (material row) spread over 5 buffers | One host row-record buffer under a host name. |
| `Materials::Programs::BucketFlags` | Same place | Host (forward buckets, Materials_Cutover.md A2) | Host, renamed out of `Materials::`. |
| `Materials::Programs::OldPathCounters`, `Inc/materials/oldPathCounters.hlsli` | Same place; still called at `rayTracedReflectionShade.hlsl:64,67` and `pathTrace.lib.hlsl:754,761` | Diagnostics for unbound and terrain hits | Deleted in OP7 (decision S4). |
| Evaluate-stage declarations: about 23 `Builtin::*` SRVs, CLod slabs and frame, 9 program buffers, footprints, debug, streaming feedback, terrain sampling | `BrMaterialEvaluation.cpp:102-153`, nearly repeated at 227-252 for hits | Yes, copied by hand | A registered program-host shader interface with its resource list, declared by every program consumer, as `DeclareCLodShaderInterfaces` works. |

### 2.5 C++ interfaces

| Item | Where | Needed | Proposal |
|---|---|---|---|
| `evaluation::Options`: `host`, `shaderDirectory`, `declare`, `frame`, `programDefines`, `resourceName`, `classifyDefines`, `label`, `appendRecords` | `MaterialEvaluation.h:177-205` | Yes | Keep `frame` and `programDefines`; `declare` becomes an interface id; the second classification becomes a named classification instance. |
| 7 `Pass` builds × 2 classifications | `MaterialEvaluation.h:251-253` | Yes | Unchanged until the module places its own passes (optional, see the resource design). |
| `ProgramCache`, `SharedProgramCache`, `ProgramPipelineDesc` | `MaterialEvaluation.h:212-233` | Yes | Keep. |
| `MaterialProgramSources` × 2 (live and archive), `RestoreArchivedMaterialProgramSources` | `BrMaterialPrograms.h:210-215`; `.cpp:166-200` | Generic | The module owns the archive too. |
| Displacement dispatch code generation (`MakeDisplacementDispatchLocked`) | `BrMaterialPrograms.cpp:141-200` | Generic | The module. |
| Coalescing, proxy program, `MakeBrMaterialProxyInstance` | `BrMaterialPrograms.h:240-245` | Generic | The module (the proxy's arguments type is the library's). |
| `RegisterContributorProgram` | `include/BasicRenderer/Assets/ContributorProgram.h` | Generic apart from the providers | A module API; the host injects providers and options. |
| `ContentProgramProviders` (host providers `br.parallax_*`), `ContentProgramOptions` | `BrMaterialPrograms.cpp:493-518` | Yes: host inputs are the host's | Keep in the host; passed into the module's runtime. |
| `DeriveCoverageRow`, feedback plan, `MaterialInstancePool`, `PackMaterialBinding*` | `MaterialManager.cpp:801`; `MaterialInstanceData.h` | Yes | Internal to the module's runtime. |
| `DeclareClosureLighting`, `ClosureTableNames` (5 lighting passes) | `DeferredShadingPass.h:103`, `SpecularIBLPass.h:49`, `BrStochastic.cpp:65`, `PathTracePass.h:369`, `RayTracedReflectionsPass.h:98` | Yes | **Fine as is.** |
| Footprint sink to streaming; pixel-count readback | `BrMaterialPrograms.h:304-311` | Yes | Module callbacks. |
| `MaterialDescription` → graph converter | `src/Integrations/Materials/MaterialDescriptionGraph.h` | Yes: it reads the host's import format | **Correct in the host.** OP9 replaces it. |

### 2.6 Counts

| | At the survey | Target |
|---|---|---|
| Include prefixes the host registers | 4, plus kind roots | 1 (`MaterialsHost/`) and one module call |
| `MaterialsHost/` files | 7 | 3: classify, program host, program pixel (and the terrain evaluation file until OP7) |
| Shader hooks | about 38: classify 2, surface 3, evaluation 3 + 1 type + 1 define, program 8 + 2 types + 2 macros, pixel 1, textures 11 + 1, debug 3 | about 12: classify 2, program 2 types + 5, pixel 1, stable id 1, default glint UV 1 |
| Host-created named resources | about 35, plus 11 targets registered | about 2 (row records, bucket flags) |
| Host adapters re-encoding module storage | 1 (`surfaceContributor.hlsli`) | 0 |
| Copied magic-constant sets | 3 (input ids twice, `SURFACE_FLAG_SLAB`) | 0 |
| C++ options struct | 9 fields, 4 callbacks | `frame`, `programDefines`, an interface id |

## 3. Cross-module dependencies

| Direction | Evidence | Kind | Fix |
|---|---|---|---|
| Transparency → Materials | None. `Plugins/Transparency` searched for slab, Material, closure, coverage, alpha, program: only AVBOIT's own transmittance and coverage debug terms. | none | — |
| Transparency → CLod | None. | none | — |
| CLod → Transparency | `AVBOITShade.hlsl:10-11` and `AVBOITCapture.hlsl` include `OitShaders/include/oitFragment.hlsli` (with `OIT_FRAGMENT_EXPECTED_VERSION 3`); `CLodAlphaVariant`; optional under `CLOD_WITH_TRANSPARENCY`. | explicit, contract only, optional | Fine; the version define goes (decision R5). |
| CLod → Transparency, semantic | `clod.material.shade.v2` is defined in `oit.fragment.v3`'s terms (`CLodShaderInterfaces.h:54-60`). | implicit, benign | Fine: Q is physical, not OIT-specific. |
| CLod → Materials, explicit | None: no `MaterialsShaders/` include; slots are opaque (`clodMaterialSlot.hlsli`, `clodMaterialPalette.hlsli:13-15`). | none | — |
| CLod → material coverage model | `ClodHostAlphaTest(uint rasterMaterial, float2 uv)` is called with UV stream 0 (`clusterRasterMesh.hlsl:152`; `visibilityOutput.hlsl:61`, `VirtualShadowOutput.hlsl:115`, `AVBOITShade.hlsl:54`, `AVBOITCapture.hlsl:46`, `DeepVisibilityOutput.hlsl:63`, `softwareRaster.hlsl:425-431`, `clodRayTracingHits.hlsli:82`). SlabCore's row has `uvSet` (`MaterialCoverage.h:42`); BasicRenderer counts the mismatch without handling it (`MaterialManager.cpp:907`, `coverageUvSet`). | implicit: coverage assumed f(slot, UV 0) | OP6.1 and OP6.3 (decision R4): the UV set per raster material, then a rich raster sample and a host coverage hook, changing `clod.material.raster` in place. OP6.3a: the pixel hook is now `ClodHostRasterCoverage(CLodRasterSample)` (`clodRasterSample.hlsli`). |
| CLod → host material bins | `VISBUF_VOXEL_MATERIAL_BIN_INDEX` in CLod's public `clodMaterialResolveRootConstants.h:11`, used only by BasicRenderer (`clodHostMaterial.hlsli:49`). | implicit: host evaluation concept in a CLod header | A host constant. |
| CLod → host terrain | `CLOD_RASTER_FLAG_TERRAIN` picks hit-group contribution `2u` (`rayTracingSceneBuild.hlsl:2245`), the host path tracer's table layout. `CLOD_GEOMETRY_FEATURE_TERRAIN` and `PSO_TERRAIN` (`clodFetch.hlsli:274-275`). `kShaderInterfaceMaterialDisplacementTerrain` (`CLodShaderInterfaces.h:49`). `VISBUF_REYES_TERRAIN_NORMAL_*` (`clodMaterialResolveRootConstants.h:13-14`). Terrain settings in `CLodCommon.h:33-120`. | implicit: magic constant, host concept | A host contribution hook replaces the flag; in OP7, with terrain a program, the terrain displacement interface and the `PSO_TERRAIN` fetch feature fold into the generic ones. **Done in OP7.3:** no CLod public header names terrain (`CLodModuleBoundaryAudit` checks it); the contribution is the host's raster flag hook, the displacement interface is one, and the normal settings and root constants are the host's. |
| CLod → host material record layout | `CLodMaterialPaletteEntry { materialDataIndex, rasterBucketIndex }` "with PerMeshCB's layout" (`CLodGpuTypes.h:12-18`), mirrored at `Inc/materials/clodHostMaterial.hlsli:23-28`. | implicit: layout copied on both sides | An opaque palette payload with neutral names. **Done in OP7.3:** `CLodMaterialPaletteEntry { hostWords[2] }`; the host packs and reads it (`MakeMaterialPaletteEntry`, `clodHostMaterial.hlsli`). |
| CLod → host lighting | `#define LIGHT_GRID_FORWARD 1` before host includes (`AVBOITShade.hlsl:2`, `DeepVisibilityOutput.hlsl:5`). | implicit: a define another module expects | Into BasicRenderer's `clodHostShade.hlsli`, which knows it is forward. |
| CLod root constants ↔ host program constants | Slots 4-17 CLod's, 18-19 the host's, unenforced. | implicit ordering | Declared ranges and a static_assert. |
| Materials → SARP | `SurfaceContract.h:7-9, 35-42`: `"sarp.surface.*"` names. `materialSurfaceIdentity.hlsli:10-19, 44-76` writes the SARP record (`SARPSurfaceRecordV1` layout). `materialProgramEvaluation.hlsli:49` says "the SARP record". 31 "sarp" hits in the module. | explicit: names and layout | Out of the module (decision R3). |
| Materials → visibility buffer | `MaterialsHostClassifyPixel(... out uint64_t visibility)`; `PixelRef` stores a 64-bit key (`materialClassification.hlsli:30-47`). | implicit, opaque | Acceptable; rename it a sample key. Ray-hit classification already passes 0. |
| Host glue CLod × Materials | `Inc/materials/clodHost{Material,RasterMaterial,RayMaterial,Displacement,ProgramSurface,Shade,Resolve}.hlsli` | glue, correctly in the host | Keep the location. |
| Host glue copied 4× | Instance lookup `Bindings[row].x` / `ProxyRows[row]` at `materials_program_pixel.hlsli:735-752`, `clodHostProgramSurface.hlsli:39-46`, `pathTracingProgram.hlsli:43-50`, `materials_classify.hlsli:26-41`. Two-sided flip at `materials_program_pixel.hlsli:756-769`, `clodHostProgramSurface.hlsli:50-54` and the path tracer's. | glue in the right place, copied | One host helper each. |
| Program path → fixed `MaterialInfo` | Reyes program displacement is gated by `MaterialInfo.heightMapIndex`, `geometricDisplacementEnabled`, `heightUvSetIndex` (`materials_program_pixel.hlsli:608-623, 673-691`; `clodHostRasterMaterial.hlsli:146-155`). Identity comes from `MaterialInfo` (772-783). Glint fields survive in `MaterialInfo` for terrain (`Inc/structs.hlsli:143-164`). | implicit: the program reads a fixed row | OP6.4: the gate comes from program metadata; identity per R3. |
| Terrain → Materials representation | `TerrainLayerInfo.glintParameters` holds the host's packed slab glint (`Plugins/Terrain/shaders/include/terrainCommon.hlsli:40-43`). The terrain region scan copies module classification (`BasicRenderer/shaders/materialPrefixSum.hlsl`). | implicit: an opaque packed format | OP7 removes both. |
| Hair → Materials | Only through BasicRenderer (`BrHairShaderInterfaces.cpp:122`). Copies input ids (`hairProgramHost.hlsli:63`); re-implements the storage hooks. | glue in the host; one copied constant set | Generated ids; module inline-block storage hooks. Hair files change in a hair-session commit. |

## 4. Versioned contract names

Decision R5 asked what drives the `.vN` suffixes. Nothing parses them: every lookup is by the whole string. Three things
keep them alive:

1. **A rule in ORGModuleServices.** `Modules/ShaderInterfaceService.h:10-16` already says ids carry no version, because a
   module and the host's HLSL compile together and a mismatch fails to compile, but adds: "A module that must keep old hosts
   working through an incompatible change gives the new form a new id." Every bump so far took that clause.
2. **CLod's restatement.** `CLodShaderInterfaces.h:9-11`: "CLod owns the ids and versions them (a change to the functions or
   to what a pass expects of them is a new id)".
3. **The OIT compile check.** `oitFragment.hlsli:38-43` defines `OIT_FRAGMENT_VERSION 3` and fails with `#error` unless the
   provider defines `OIT_FRAGMENT_EXPECTED_VERSION` to the same value. Providers: `AVBOITShade.hlsl:10`,
   `AVBOITCapture.hlsl:8`, `samples/shaders/oitSampleSpheres.hlsl:7`.

Uses in code and living docs at the survey (stage records not counted):

| Name | Hits | Where |
|---|---|---|
| `oit.fragment.v3` | 23 | Transparency (include, README, CMake comment, `OitResourceNames.h`, `OitPhase.h`, `OitAnchors.h`, sample), CLod (AVBOIT and deep-visibility shaders, passes, `CLodManifest`, root-constant headers, README), BasicRenderer `avboitCommon.hlsli` |
| `clod.material.shade.v2` | 15 | `CLodShaderInterfaces.h`, `CLodHost.h`, BasicRenderer `host/clod/clod_material_shade.hlsli`, `clodHostShade.hlsli`, `BrCLodBindings.cpp`, `docs/lighting.md` |
| `clod.material.resolve.v3` | 8 | `CLodShaderInterfaces.h`, `host/clod/clod_material_resolve.hlsli`, `clodResolveCommon.hlsli`, `DeepVisibilityResolve.hlsl` |
| `materials.debug.v1` | 6 | Deleted with the interface (S1) |
| `materials.textures.v1` | 4 | Deleted with the interface (S1) |
| `materials.geometry.v1` | 1 | A stale comment |
| `sample.{view,lighting,wind}.v1` | 5 | `ORGModuleServices/tests/Facade/FacadeSample.cpp:355-369` |

Not part of the scheme, and kept: format and cache versions that make stale data rejected (`kTerrainMaterialCacheVersion`,
generator versions, `kSlotScanVersion`, record layout numbers) and `kModuleRootAbiVersion`. The C++ service `kVersion`
constants passed to `IModuleHost::QueryService(id, version)` (ten services, all 1) are the same scheme on the C++ side
(plan OD26).

### 4.1 Binary and source contracts (reconsidered 2026-12-11; owner accepted (d) the same day)

The owner asked whether dropping versions is still right if modules are later compiled as external DLLs and loaded
through ORG's external contributor API, or whether one top-level API version that bumps on any change would be better.

**What exists.**

| Contract | Crosses a DLL today? | Kind | Versioning | What checks it |
|---|---|---|---|---|
| ORG contributor ABI (`OpenRenderGraph/include/OpenRenderGraph/ContributorAPI.h`) | Yes, by design: plain C, `extern "C"` entry `ORG_GetRenderGraphAPI(version, out)`, found with `GetProcAddress`; `samples/ContributorSample.cpp` builds as a shared library | Binary | One API version (`ORG_RENDER_GRAPH_API_VERSION_2`); every struct starts with `structSize, apiVersion`; C services by id and version through `ORGRenderGraphAPI::QueryService` (`ORG_PIPELINE_SERVICE_VERSION_1`) | The host at load and at every call: rejects a struct smaller than its own or of another version. SARP's `SARPContributorAbiAudit` (`tests/ContributorAbiAudit.cmake`) fails if retired v1 names return or the current version is not 2. |
| SARP's public contributor ABI (`SARP/include/SARP/RenderModule/`) | `sarp_register_render_contributor` is an exported C entry; `RenderModuleAPI.h`, `Surface.h`, `Vsm.h` are C | Binary | `SARP_PRODUCER_CONTRACT_VERSION 1`, `SARP_SURFACE_VERSION_1`, `SARP_VSM_VERSION_1`; capability structs carry `structure_size` and `contract_version` | Callers check the version fields. The audit also compares three `Surface.h` values with BasicRenderer HLSL as text (the slab flag and payload profile in `slabTypes.hlsli`, the no-material-row value in `Inc/slab/surfaceContributor.hlsli`). `ProducerCore.h` is a C++ class, used only in-process (the renderer host and the SKSE plugin link it). |
| Module root ABI (`ORGModuleServices/.../Modules/ModuleRootAbi.h`) | Indirectly: the pipeline layouts `ORGPipelineService` hands out are this layout | Binary (GPU root layout) | `kModuleRootAbiVersion = 1` | A `static_assert` in `ModuleHostTests.cpp` only. Nothing exposes it to an external contributor. |
| C++ module services (`IModuleHost`, `QueryService(id, kVersion)`, ten services) | No. `IModuleHost`'s comment anticipates "an extension shipped outside the host", but nothing loads one | Source | `kVersion` per service, all 1 | An exact-match lookup, which catches only a change someone remembered to bump. The services pass `std::string_view`, `std::function`, `std::vector`, `std::shared_ptr` and vtables: a different compiler, STL version, CRT or debug/release setting breaks them with no version change at all. |
| ORG and facade C++ (`ModuleManifest`, `ModuleBindings`, `IRenderGraphExtension`, `facade::Module`) | No | Source | None | The compiler. |
| Shader interface ids, include prefixes, HLSL host functions | No | Source, compiled at run time against the host's headers | `.vN` suffixes on three ids; the OIT `#error` check | A signature change fails to compile, loudly. A change of meaning under the same signature compiles and is wrong. |
| External contributors' shaders | Yes | Binary: a contributor passes DXIL bytes to `create_pipeline` (`BasicRHI/rhi_c.h`, `basicrhi_c_pipeline_desc_v1`); the C ABI offers no shader compilation and no host shader interfaces | — | Nothing beyond the root layout it binds against. |
| Layouts written by C++ and read by HLSL (root-constant slots, uploaded structs such as `CLodMaterialPaletteEntry`, `Surface.h` values) | Only if a DLL writes them | Binary across languages | None | `static_assert`s and the text audit, where present. |

No code in ORG, ORGModuleServices, BasicRenderer, the plugins or SARP loads a module dynamically. The only `LoadLibrary`
and `dlopen` calls load vendor libraries (DXC, NvPerf, FidelityFX) and, in the sample, the host.

**The options.**

- **(a) Per-contract versions, as today.** On source contracts they check nothing the compiler does not, and cost renames
  across modules at every bump (23 hits for `oit.fragment.v3`). On C++ services they check only what someone bumped, and
  they cannot detect layout drift from a toolchain change, so a passing check still allows memory corruption.
- **(b) No versions anywhere.** Right for source contracts; wrong for the C ABI, where a size or version mismatch must be
  refused before any call.
- **(c) One top-level version that bumps on any change of the external surface.** Right for a binary surface that is
  small and C: it is what ORG's contributor ABI already does (`ORG_RENDER_GRAPH_API_VERSION_2` plus `structSize`). Over
  everything, it would bump on every in-tree shader or C++ change, reject compatible external modules, and still depend on
  people remembering to bump.
- **(d) Two boundaries (recommended).**
  1. **The binary boundary is ORG's C contributor ABI and SARP's C headers, and nothing else.** Keep their scheme: one
     top-level API version, `structSize` and `apiVersion` in every struct, C services by id and version through the C
     `QueryService`. This is option (c), applied where a loader can check it.
  2. **C++ module interfaces never cross a DLL.** They are source contracts with no hand versions (OD26 stands). If a C++
     module is ever loaded as a DLL, the loader compares a build identity generated from the public C++ headers, compiler,
     STL and configuration (the way `BasicRenderer/cmake/SourceFingerprint.cmake` fingerprints converters), exported by
     the DLL. That check is mechanical and catches what hand versions miss; it is not needed until such a loader exists.
  3. **Shader contracts are source contracts** (OD24 stands), with one rule: a change of meaning must change a signature
     (a function, parameter or struct name), so stale callers fail to compile. An external module that uses host shader
     interfaces must ship HLSL and compile it through the host at run time, so it gets the same loud failure. A module
     that ships DXIL may rely only on the binary GPU contracts: the root layout and its own resources.
  4. **Cross-language layouts are binary.** A layout a DLL writes and host HLSL reads is defined in a C header of the
     binary boundary and checked against the HLSL by `static_assert` or audit, as `Surface.h` is today.

What a loader can check at load time: the API version and struct sizes (a C ABI), the presence of a service or shader
interface by id (a query), and a generated build identity (a C++ DLL). It cannot check the meaning of an HLSL function or
the layout of a C++ class from a hand-maintained number.

**What (d) adds to the plan:** OP5c.3 keeps its renames and records the rule; OP5c.1 and OP6b.4 move
`SARPContributorAbiAudit`'s text checks with the files they read; OP8 gains the external route's missing pieces (a C
shader service, the root ABI version through `ORGPipelineService`, interface presence queries), each in the C ABI's own
versioning. See the plan's OD24, OD26 and OD27.

## 5. Survey recommendations, ranked by value against cost

1. Delete the dead and inverted interfaces (`materials.textures.v1`, the `materials.debug.v1` hooks), fix
   `MATERIALS_FORM_MAX_CLOSURES`, the `SURFACE_FLAG_SLAB` copy and the stale comments. Hours; removes 15 hooks.
2. Generate `materialInputIds.hlsli` from SlabCore.
3. Move the contributor surface write into the module; delete `surfaceContributor.hlsli`.
4. One host helper for instance resolution and the two-sided flip, used by the four consumers.
5. A registered program-host shader interface holding the resource list, declared by every program consumer.
6. CLod coverage for OP6: the UV set, then a rich sample and a host coverage hook for class 3.
7. Program runtime into the module (large, high value).
8. Materials owns its resources; module names bound by the host.
9. Identity out of the module.
10. CLod terrain and bin decoupling (mostly OP7).
11. A root-constant range contract.
12. Program bins get only the fetch defines.
13. Tile classification names to the host.

Fine as it is: the Transparency module; the CLod material interface split itself (opaque slot; resolve, shade, raster,
ray and displacement files); `DeclareClosureLighting`; `materialProgram.hlsli`'s geometry hooks; bins being the host's
concept in `MaterialEvaluation.h`; the description-to-graph converter in the host.

## 6. Owner decisions (2026-12-11)

| # | Decision | Where it lands |
|---|---|---|
| R1 | **Program runtime.** Only the truly shared machinery moves into the module, and the module never knows the geometry representation. BasicRenderer keeps building the pipelines (fetch and geometry variants, forward, ray-hit and path-tracer consumers) and what they need. The line is drawn per piece in the plan's §11.1, OP6b.2. | Plan OD20; OP6b.2 |
| R2 | **Resources.** Investigate before committing. Goals: a simple app interface, and no lost flexibility over how and when resources are replaced or resized. Consider making part of the ORG extension machinery core, so any module can provide its own buffers when the app need not drive them. | [Module_Resource_Ownership.md](Module_Resource_Ownership.md); plan OD21 (proposed); OP6b.1, OP6b.3 |
| R3 | **Identity** leaves the module as a host payload or hook: no SARP record and no `sarp.surface.*` names in Materials. | Plan OD22; OP6b.4 |
| R4 | **CLod coverage in OP6:** first the per-material UV set, then the rich raster sample with a host coverage hook. No `.v2` contract: the existing interface changes in place. | Plan OD23; OP6.1, OP6.3 |
| R5 | **Versioned names go.** Remove what drives `clod.material.*.vN`, `oit.fragment.vN`, `OIT_FRAGMENT_EXPECTED_VERSION` and the like (§4), in the cleanup stage. Reconsidered the same day for external DLLs (§4.1): source contracts stay unversioned, the C contributor ABI keeps its single API version. Accepted 2026-12-11 (OD27). | Plan OD24, OD26, OD27; OP5c, OP8 |
| S1 | Delete the dead textures and debug interfaces. | OP5c |
| S2 | Every shader names its program host explicitly. | OP5c |
| S3 | The tile-classification names go to the host. | OP5c |
| S4 | OldPathCounters are deleted in OP7. | OP7 |
| S5 | Program bins get only the fetch defines, done alongside P3. | OP5c |
