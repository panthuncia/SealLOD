# ORG-ClusterLOD: consumer readiness, API and architecture

Read-only study at ClusterLOD commit 71b4cf7, by reading and grep. Nothing was built or run. Paths are relative to
BasicRenderer\Plugins\ClusterLOD` unless they start with `BR:`
(BasicRenderer`). The page and disk format is left to the other study.
`CLodShadowVariant.{cpp,h}` had someone else's uncommitted edits during the study.

"Certain" below means certain from the code; no failure was reproduced.

## 1. Bugs and hazards

### B1. Bug: the "optional" settings service is required (certain)
`include/CLod/Runtime/CLodHost.h` and the README say CLod works without the host's `ISettingsService`. Many passes call
`CLodTryGet...Setting(...).value()`, which throws `std::bad_optional_access` when there is no service or the setting is not
registered: `CLodRasterPipeline.cpp:79,100,102,105,128,286`, `ComputeCullingPass.cpp:63,68`, `WorkGraphCullingPass.cpp:192`,
`ClusterRasterizationPass.cpp:382`, `ClusterSoftwareRasterizationPass.cpp:145,151,334,337`, the raster bucket and Reyes passes,
and `include/CLod/Runtime/CLodCommon.h:92-113,270-279`. Empty getters are also called unguarded
(`CullingPassCommon.cpp:44-47`, `ComputeCullingPass.cpp:432`), which throws `std::bad_function_call`.
BR is unaffected because it has the service. Fix: one accessor that falls back to the declared default.

### B2. Bug: a setting reader made before registration is dead (high confidence; BR unaffected)
`CLodStreamingSystem.cpp:917-923` takes the upload-budget reader in its constructor. CLod registers its settings only in the
`CLodExtension` constructor body (`CLodExtension.cpp:42`). ORGModuleServices' `MakeSettingReader` returns an empty function for
an unregistered id (`SettingsService.h:53-56`). A host that relies on CLod's own registration and makes the streaming system
first gets the fallback budget of 10000 instead of the declared default of 500, and changing the setting does nothing. BR
registers the settings itself. Variants built without the core extension never register at all.
Fix: register in `InstallCLodHostServices`.

### B3. Hazard: the cache key ignores the settings a mesh was built with (certain)
`TryLoadPrebuilt` and `SavePrebuilt` use `ComputeBuildConfigHash(sourceIdentifier)` (`CLodCache.cpp`, about 1303-1405), made
from environment text, the asset rule and struct defaults. The `ClusterLODBuilderSettings` given to `MeshIngest` are not in it.
Two builds of one source with different settings therefore share a key, and the second loads the first's result.

This is easy to hit, because struct defaults differ from `GetDefaultBuilderSettings()`:

| Setting | Struct default | GetDefaultBuilderSettings |
|---|---|---|
| voxelRaysPerCell | 64 | 8 |
| voxelFallbackScalingFactor | 0.75 | 2.5 |
| voxelFallbackMaxRetryCount | 1000 | 10 |
| voxelFork | Off | Auto |
| clusterHostWord | none | Skyrim |

Voxel settings enter the hash only as environment text, so a changed code default does not invalidate caches either.
BR's demo terrain builds with struct defaults and saves (`BR:BasicRenderer/src/BasicRenderer.cpp:3567`); probably harmless there.
SARP's grass adds its own identity string (`GrassVoxelClodCacheIdentity.h:124-130`); its completeness was not checked.

### B4. Hazard: environment overrides beat explicit settings (certain)
The `MeshIngest` constructor applies the process environment on top of the settings the caller passed.
`SetClusterLODBuilderSettings` does not, so the two routes give different builds.

### B5. Hazard: the library picks up a config file from any parent directory (certain)
`DefaultCLodSettings.cpp:44-65` walks from the working directory to the root looking for `config/asset_settings.json` or
`asset_settings.json`. A consumer's unrelated file of that name would change their meshes.

### B6. Hazard: "no task runner means everything runs on the calling thread" is false (certain)
README and `CLodBuildHost.h` say so, but oneTBB is called directly in `ClusterLODSimplifyValidation.cpp:106,133,464,891`,
`VoxelGroupBuilder.cpp:514,2390` and `VoxelSurfaceTrace.cpp:202,214,254`; `CachePack.cpp:353-365` starts up to 16 threads.

### B7. Hazard: mesh input is not validated (certain)
Nothing checks index range, a triangle-multiple index count, UV set sizes, or vertex size against flags.
`BuildClusterLODArtifactsFromGeometry` divides by the vertex size (`ClusterLODClustering.cpp:1948` on), so 0 crashes.

### B8. Hazard: an oversized page is caught only by an assert (assert certain; reachability unknown)
Binning puts a single cluster larger than a page in a page of its own (`ClusterLODClustering.cpp:1455`), and the size check
there is an `assert` (`:1923`), absent with `NDEBUG`. The repack in `ClusterLODPagePacking.cpp:497` returns an empty blob
instead. Whether a real cluster (many UV sets plus skinning) can exceed a page was not worked out.

### B9. Hazard: one CLod runtime per process (certain)
Installed host services, virtual shadow state (`CLodCommon.h:303-332`) and about 80 telemetry atomics (`CLodTelemetry.h`) are
process-wide. `RegisterCLodWithModuleHost` remembers its host by raw pointer (`CLodSettings.cpp:272-288`), so a second host
allocated at the same address is never registered (low likelihood).

### B10. Performance drift: Reyes split misses a culling optimisation (divergence certain, cost unmeasured)
`CLodVirtualShadowDirtyHierarchyAnyHit` uses a sample width of 1 (at most 4 loads) in culling but still 2 (at most 9 loads) in
`shaders/reyesSplit.hlsl:326`.

### Fixed 2026-12-26: Reyes shadows ignored assembly skinning (medium to low confidence)
`reyesPatchVirtualShadowRaster.hlsl:10-13` deliberately uses older skinning without assemblies. Displaced skinned assemblies
could cast shadows in the wrong pose, only in the non-default Reyes shadow mode.

## 2. What a consumer has to do today

**Builder and cache only: works.** Link `ORGClusterLOD::BuildCore`; no graph or GPU is needed. It is Windows-only
(`CachePaths.cpp`, `_dupenv_s`), and `CLodCacheFormat` brings KTX, DirectXTex and TBB because texture decoding and voxel tracing
live in the same target as the reader. Every `find_package` (Embree and nlohmann_json included) is unconditional, and CLodEval
is always added.

**Runtime only: possible, but not separable.** `CLOD_BUILD_RUNTIME` is off by default; `CLodRuntime` links `CLodCacheFormat`
publicly, so it needs the builder's dependencies too.

**Smallest runtime host.** There is no sample host, stub shader set or default implementation. A host supplies:
- Six required services: module host (pipelines and shader interfaces), frame source, task runner, device, published state,
  raster bucket traits. Ten more are optional; ray tracing also needs descriptors.
- Nine HLSL headers under `CLodHost/` with about 55 `ClodHost*` functions.
- Bindings for its cameras, scene and skinning. `CLodManifest.cpp` marks `SkinningInstances`, `BoneTransforms`,
  `InverseSkinMatrices` and `SkinnedAssemblyPlacements` as required in every role, so a rigid-only host must fake them.
- `ICLodSceneSource`, `ICLodResidencyPublisher`, `ICLodNonResidentBitsBinding`, and `ICLodGeometryStorage` (about 24 virtuals).
  The module's own `CLodGeometryStore` does not implement the last one; BR hand-writes a pass-through
  (`BR:BasicRenderer/src/Integrations/CLod/MeshManagerCLodGeometryStorage.h`).

BR's integration directory is about 4,150 lines, 2,558 of them the debug panel.

**Standalone build.** Dependency paths default to `external/...`, described as the repository's submodules, but the repository
has no `external/` and no `.gitmodules`. There are no install rules, and I found no licence file in the module.

**Conventions.** The vertex layout and camera row are described in headers. I found no README statement of handedness, depth
direction, winding or matrix order.

### BR and SARP assumptions still in the module
- About 100 `BASICRENDERER_CLOD_*` variables, mostly `ClusterLODBuildTypes.h:571-720` and `CLodCache.cpp:1190-1400`; also
  `SARP_*` (`CachePack.cpp:117`, `CLodDiskStreaming.cpp:41,63,83`, `CLodSettings.cpp` 140-240,
  `CLodRayTracingSystem.cpp:134-487`) and `BR_RT_PIXEL_WATCH*` (`:172-178`). Few are documented.
- A Skyrim hook in the default settings (`DefaultCLodSettings.cpp:123-150,298`) writes a word per cluster that, by its own
  comment, nothing reads. Grep agrees outside tests and packing.
- `CLodFrame.h:14-17` forward-declares BR's global `enum MaterialRasterFlags` in the public frame struct, although the flags are
  meant to be opaque to CLod.
- CLod registers settings it never reads (DirectStorage, debug roughness and metallic, normal-spread roughness, LOD height mode)
  and all of the VSM module's settings. In another host they appear and do nothing.
- `clodRayTracingSetupRootConstants.h`, about 355-435, holds BR's path tracer and secondary-ray constants. The module uses only
  the pixel-watch part.

## 3. Public API

- **Global namespace.** `BoundingSphere`, `PageTableEntry`, `PagePool`, `ICLodGeometryStorage`, most builder types, options,
  bucket traits and telemetry are global. Elsewhere there are about ten namespaces (`clod`, `CLod`, `CLodCache`,
  `CLodCacheLoader`, `CachePack`, `budget`, ...). ORG-Materials now has one namespace, one include root and `detail/`.
- **Vendored types leak.** `ClusterLODShaderTypes.h:9` includes the modified 2,793-line `clusterlod.h` for one five-float struct
  (`clodBounds`). A consumer with their own upstream `clusterlod.h` gets clashing global types.
- **Internal headers are public.** `CLodCommon.h` (720 lines: queue entries, replay strides, VSM globals, "ForTesting" caps used
  in production), `CLodTelemetry.h` (771 lines), most of `RootConstants/`, `VoxelGroupBuilder.h`, `ClusterLODUtilities.h`.
- **Two task-runner interfaces**: `clod::ITaskRunner` (builder) and `ICLodTaskRunner` (runtime).
- **Errors** are about 112 throws, bool returns with a log line, and one status enum, with no stated rule.
- **Small faults**: `CLodExtensionType::VisiblityBuffer`; a misplaced comment above `AcquireCLodFrameConstantsBuffer`;
  `CLodSettings.h` and `CLodExtension.cpp:41` say debug panels are registered, which the code does not do; a stale CMake comment
  that the library holds only the non-GPU part.

## 4. Architecture and code

**Largest functions** (approximate lines): `BuildClusterLODArtifactsFromGeometry` 1,540; `BuildVoxelFallbackCandidates` 1,482;
`BuildClusterLODGroupOutput` 1,201; `ClusterCullBody` (HLSL) 1,155; `BuildClusterLODAssemblyArtifacts` 1,147;
`GatherStructuralPasses` 734; `CLodGeometryStore::RegisterMesh` 602.

**The default path sits on the secondary one.** `computeCulling.hlsl` includes the 6,620-line `workGraphCulling.hlsl` with
`CLOD_COMPUTE_INCLUDE_ONLY`. The shared culling code has no header of its own.

**Duplicated HLSL**
- `reyesPatchRaster` and `reyesPatchVirtualShadowRaster`: about 149 lines of micro-triangle raster. They differ in the writer
  and the tiny-triangle fallback.
- Page attribute decoding (joints, weights, normal, position, UV): `reyesPatchRaster.hlsl:31-205` and
  `include/clodResolveMeshlet.hlsli:81-190`.
- Shadow and frustum tests: `reyesSplit.hlsl` and `workGraphCulling.hlsl`, about 70 lines, one copy already drifted (B10).
  `SphereOutsideFrustumViewSpace` exists three times.

**Duplicated C++**: about 99 lines within `ClusterLODVoxelFallback.cpp` (409 and 599) and 61 within the voxel-only builder
(304 and 595).

**Dead code**
- `include/CLod/RootConstants/clodRootConstants.h`: only `CMakeLists.txt:344` names it.
- Unused defines: `CLOD_RT_CACHE_MAX_CHUNKS`, some `CLOD_RT_SEC_*`, two virtual-shadow raster stats slots, and
  `CLOD_MAX_CLUSTERS_PER_GROUP`.
- C++ names that occur once across the module and BR: `CLodEstimatePagesNeeded`, `ClusterLODDiskChunkSpan`,
  `CLodNodeReplayStrideBytes`, three `PagePool` getters and others. Re-grep, SARP included, before deleting.
- Every shader entry point is referenced from C++.

**Options.** There are about 60 shader defines with `PSO_`, `CLOD_` and `REYES_` prefixes. The software-raster setting is read in
about 19 places, so passes could in principle see different values in one build.

**Tests.** The module has only a CMake include audit. The functional tests are in BR. `CLodCacheFormatTests` and
`MergeHierarchyTests` link only the builder and a small BR support library, so they are the easiest to move; others reach into
the module's private runtime directory. Nothing tests a stub host or a host without settings. The audit does not catch
environment names, host settings or `MaterialRasterFlags`.

**Vendored code.** `clusterlod.h` is heavily modified, with no record of the upstream revision or patch list.

## 5. Proposals

Ordered by value to a consumer against cost and risk. File counts are rough.

### Quick wins

| # | Change | Files | Breaks | Verify |
|---|---|---|---|---|
| Q1 | Fix B1 and B2: default fallback in one accessor, registration at install | ~15 | nothing | test with no settings service and with the default module host |
| Q2 | Ship the geometry-store adapter; only the residency publisher stays with the host | 3-4 | nothing if BR migrates | BR builds and streams as before |
| Q3 | Skinning imports optional, for hosts that declare no skinning | ~5 plus shaders | nothing | rigid-only manifest test; shaders with skinning unchanged |
| Q4 | `MaterialRasterFlags` becomes `uint32_t` in the frame struct | 3-5 | small API break | compile |
| Q5 | Own five-float bounds struct; `clusterlod.h` private; record upstream revision and patches | 5-10 | users of `clodBounds` (BR `ShaderBuffers.h:8`) | size and offset asserts; identical caches |
| Q6 | Validate `MeshIngest` input; turn the page-size assert into an error | 2-3 | bad input now fails | unit tests; valid meshes give identical caches |
| Q7 | Conditional `find_package`, optional CLodEval, honest standalone defaults | 2 | nothing by default | configure reader-only and builder-only |
| Q8 | Delete the dead header and names; fix typo and stale comments; document conventions, threads, variables | ~15 | removed names | grep, compile |
| Q9 | Give `reyesSplit` culling's hierarchy query | 1-2 | nothing | shadow image compare, pass timing |

Q3 is the least certain quick win: every culling and raster pass declares those slots, so it may need a shader define or
module-owned empty buffers. Performance risk is nil except Q9, which should only reduce loads.

### Structural

**S1. Make build settings a value, and key caches by it (B3, B4, B5).** Hash the effective settings in the lookup and save calls.
The host reads the environment, the JSON file and the Skyrim hook, and passes the result in. About 15 files plus BR and SARP
callers. Breaks the API, and changes cache keys unless default builds deliberately keep the old value; dropping the host word
changes page bytes. Best done with the format change, for one recook. No runtime risk.
Verify: different settings give different keys, and cache trees match for unchanged settings.

**S2. A minimal host in the repository, with its own tests.** Stub `CLodHost` shaders, a rigid single-mesh scene and default
services; move the cache-format and merge-hierarchy tests in. Mostly new files, no break. It would have exposed B1 and B2, and it
is the best documentation a consumer can get. Verify: standalone configure, build and test without BR.

**S3. Split reader, builder and runtime targets.** Texture decoding, voxel tracing and default settings leave
`CLodCacheFormat`. About 10 files and CMake; keep the old alias for BR. Verify: the runtime links without KTX, DirectXTex or
Embree.

**S4. One namespace, one include root, `detail/`.** Follow ORG-Materials. Touches most files plus BR and SARP, and breaks source
compatibility, so do it before more consumers arrive. Shader-visible names can stay. Verify: compile, identical shader hashes.

**S5. Return host-only parts to the host.** Path tracer and secondary-ray constants, pixel watch and unread settings go to BR; VSM
settings go to the VSM module. About 15 files. Setting ids should not change. Verify: settings list before and after, path
tracer image.

**S6. Shared shader headers.** Move common culling code out of `workGraphCulling.hlsl`, and share page decode and the Reyes
micro-raster. About 8 shaders. No API break; shader caches rebuild. Register allocation could shift, so compare DXIL and pass
timings. Work graphs must still compile. Take page decode after the format study, whose generator may emit it.

**S7. Resolve settings once per graph build; make state per instance (B9).** A resolved options struct passed to passes, with VSM
state and telemetry owned by the runtime object. About 30 files. Breaks telemetry readers. Only worth completing if two runtimes
per process matter; the options struct is useful alone.

**S8. One task-runner interface (B6).** Route the direct TBB calls through it, or document TBB as required. About 6 files.
Nested parallelism could change build speed. Verify: identical caches, build timing.

**S9. Split the longest builder functions.** Readability only, no consumer value. Do it when a function is being changed anyway,
gated on byte-identical cache trees.

### Looks bad, but leave it
- **Work-graph node repetition** (`ClusterCull1` to `64`): mostly boilerplate, on a secondary path.
- **Host services as a struct of functions, and the HLSL host interfaces**: a sound boundary. It lacks a sample, not a redesign.
- **Import names, anchors and manifests**: clear, and well documented in `CLodResourceNames.h`.
- **Root constants shared between C++ and HLSL as macros**: that sharing keeps the two sides equal.
- **The streaming system spread over about ten `.cpp` files**: large, but split by subject.
- **Replaced host services kept until exit**: deliberate, so references that accessors returned stay valid (`CLodHost.cpp:42`).
- **The generated tessellation table.**

Already done, and not proposed again: opaque palette words, no terrain or material-bin names, no `.v2` names.

## 6. Questions for the owner
1. Is one CLod runtime per process acceptable? It decides how far S7 goes.
2. Rename namespaces and headers as in ORG-Materials, with no aliases?
3. Is one full recook acceptable, shared by settings-based keys, removal of the Skyrim word and the format change?
4. Should the library read environment variables at all, or only take options from the host?
5. Is oneTBB a hard dependency?
6. Do the new consumers need rigid-only scenes, or a builder on something other than Windows?
7. Keep the non-default Reyes shadow mode?
8. Which licence?

## 7. Not checked
- Nothing was compiled or run, including a standalone configure and the failures in section 1.
- `docs/clod-*.md` and `renderer-architecture.md` were searched, not read through.
- `clodUtil.hlsl`, `rayTracingSceneBuild.hlsl` and `voxelSoftwareRaster.hlsl` in depth; streaming thread safety.
- `clusterlod.h` against upstream; whether SARP's grass identity covers all its settings; whether a page can really overflow.
- What OpenRenderGraph and ORGModuleServices themselves ask of a consumer.
