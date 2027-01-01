# Renderer boundaries

## Contracts and ownership

Supported headers live under `include/BasicRenderer/`: host/runtime, Scene, Assets,
Streaming, Pipeline, Extensions, and Diagnostics. `Runtime/Detail` is compile-visible
implementation needed by existing by-value members, not an external entry point.
Private code lives under `src/`. Member ownership and cleanup order are significant;
classes are not PImpl'd.

Scene ingestion is serialized before frame preparation. Static requests express
bulk/asynchronous work and artifact readiness, not immediate GPU residency. The async
graph coordinates artifact production; immutable publications retain resources for
accepted frames. Geometry residency, page retirement, GPU completion, and shadow
notifications each have their own owners and ordering. Graph topology changes do
not end persistent producer lifetimes. Producers join before their request services
and device-bound resources are destroyed.

The demo uses only supported public entry points and includes no private renderer
headers. The renderer's device integration uses two ORG lifecycle-manager headers
directly; these are cross-package implementation dependencies, not public consumer access.

## Cross-subsystem dependencies

Implementation edges between subsystems have specific responsibilities: renderer
composition wires feature owners; graph adapters register local passes and coordinate
geometry, virtual shadows, and transparency; pipeline and runtime resource services
supply device, PSO, and buffer facilities; asset import uses processing and cache
implementations; diagnostics reads feature state for menus and telemetry. Generic
state-graph and scheduler code does not depend on feature managers.

## Mesh collision proxies (an extension point)

A mesh keeps no CPU geometry after upload. A plugin that needs a mesh's shape on its own terms (strand hair's mesh
colliders, `docs/hair.md`, "Mesh collision (S8a)") asks for a **collision proxy** with
`include/BasicRenderer/Extensions/MeshCollisionProxy.h`, which is off by default and costs nothing for any other mesh:

- `RequestMeshCollisionProxies(sourcePathPart, maxTriangles)`, before the model is loaded: every mesh imported from a
  source whose path contains `sourcePathPart` (case-insensitive, either slash) keeps one. The request names a source and
  not a scene entity because the mesh is shared by every entity made from it and exists before any of them.
- The glTF extractor (`GlTFGeometryExtractor.cpp`) makes the proxy from the source vertices, skin influences and indices
  with `MakeMeshCollisionProxy` (welded by position, collapsed triangles dropped, `meshopt_simplify` toward the budget,
  the four strongest influences renormalized) and hands it to the `MeshIngestBuilder` (`SetCollisionProxy`), whose
  `Build` attaches it to the `Mesh` (`AttachMeshCollisionProxy`). On a CLod cache hit the source geometry is read for the
  proxy alone and dropped again (`MeshIngestBuilder::ReleaseSourceGeometry`), so the mesh is built exactly as a hit
  builds it.
- `FindMeshCollisionProxy(mesh)` gives a plugin the proxy of a mesh it reaches through an entity's
  `Components::MeshInstances`; `FindMeshCollisionProxies(sourcePathPart)` every live one of a source (for work done
  before an entity exists, such as fitting a groom to a scalp at load).

A proxy is positions in the mesh's bind pose and mesh space, triangle indices, and joints and weights indexing the skin's
joints (the bone palette's order). Not covered: a scene loaded from its scene cache alone (`.brscene.json`), which has no
source geometry, and importers other than glTF. The registry holds weak references to the meshes and is thread-safe.

## The dynamic wind field (a shared interface)

The ProceduralWind plugin publishes its wind in the frame graphs it builds for: a frame state (one `DynamicWindFrameGPU`
row: the field's slices, origin, cell size and direction bracket, the wind's clock, strength and gust) and the field's two
direction slices, registered under the names in `include/BasicRenderer/Extensions/DynamicWindField.h`. A consumer that must
not depend on the plugin (strand hair, `docs/hair.md`, "Physical drag and media (M0)") looks the frame state up by name in
its graph, allowing failure (`RenderGraph::RequestResourcePtr(name, true)`), declares it and the slices when they are there,
and reads them through `shaders/include/dynamicWindShared.hlsli`: `DynamicWindSampleLevel0` (Skyrim space) or
`DynamicWindSampleRenderer` (renderer space) for the exposure vector, and `DynamicWindGust` for the gust every consumer
shares, so that foliage and other consumers gust alike. Neither side links the other.

## Recipe extensions (plugins)

An application adds a plugin to the frame with `PipelineRecipe::AddExtension(id, factory, epoch, bindings)` (SARP's grass,
the demo's hair, ProceduralWind). A plugin reaches the renderer through the application's `br::BrModuleHost`, the same
`org::modules::IModuleHost` that modules use: pipelines and command signatures (`IModulePipelineService`), settings
(`ISettingsService`, including its own registered settings), readbacks after the graph (`IReadbackService`) and ImGui panels
(`IDebugPanelService`). The menu draws every host's panels, other than CLod's own, under "Modules". BasicRenderer's private
pass helpers are not part of that contract; `ORGModuleServices/Modules/PassRevision.h` and `RecordHelpers.h` are.

The renderer names no plugin. What it keeps for one is anonymous, and the plugin names it:

- **Streaming artifacts and trace events.** `ArtifactKind::Plugin0..3` and `AsyncStateGraphTraceEventID::PluginEvent0..8`
  (`include/BasicRenderer/Streaming/ArtifactTypes.h`). The plugin gives them names, and its events' payload fields, with
  `RegisterPluginArtifactKindName` and `RegisterPluginTraceEventName`. A graph trace (format version 2) stores those names,
  so its report prints them.
- **Published state.** `PublishedFragmentKind::Plugin` and `PublishedRendererState::plugin`.
- **Buffer usage.** `RegisterVersionedBufferUsageHint(prefix, hint)` tags the versioned buffers whose names start with the
  prefix (the longest match wins).

`BASICRENDERER_DISABLE_EXTENSIONS` lists recipe extension ids, separated by commas, to leave out of the graph (render-graph
isolation).

## The frame graph

The renderer owns one `org::GraphHost` (`m_frameHost`, set up in `RendererLifecycle.cpp`).
The frame is four host epochs, each a graph of its own, executed in this order every frame
(`include/BasicRenderer/Extensions/FrameEpochs.h`): Visibility, Shading, Post and Overlay.
A fifth epoch, `Renderer::kUploadEpoch`, holds only the host's upload pass. It runs on frames
held back for publications (`SubmitUploadsWithoutFrame`).

- **Revisions.** Nothing builds a graph inline. Settings, resizes, pipelines and capacity growth
  post revisions (`FrameRevisions`, `RequestGraphRebuild`). The render thread consumes them once
  a frame at the consolidation point, `Renderer::ConsolidateFrameGraph`.
- **Builds.** A build runs on the build thread (`FrameBuildWorker`, `GraphHost::BuildEpochGraph`)
  from a settings snapshot and a render-thread snapshot of its inputs (`MakeFrameBuild`). The
  attached graphs keep rendering meanwhile. Its outputs are published at the attach
  (`PublishFrameBuild`). The finished set attaches as one staged set
  (`GraphHost::AttachStagedEpochGraphs`), so a frame never mixes graphs from two builds. A
  replaced graph is destroyed on the runtime's deleter thread. `BASICRENDERER_SYNC_FRAME_BUILD=1`
  runs the same build on the render thread, for debugging. `BASICRENDERER_REBUILD_GRAPH_EVERY=<N>`
  asks for a rebuild every N frames, to test what goes wrong around one.
- **Placement.** ORG plans a layout of the frame's transients from the epochs' usage summaries and
  proposes it when it saves enough memory (`GraphHost::ProposedFramePlacement`). The renderer looks
  once a frame, with no build in flight, and builds the epochs the layout changes for it
  (`Renderer::AdoptFramePlacement`, `GraphHost::BuildForPlacement`), on the build thread like any
  other build. Their attach as one staged set adopts the layout. A layout whose set fails or is
  refused is dropped and not tried again. Until then every graph keeps its places.
  A transient that several epochs use can only be placed when it is versioned: its owner makes it
  with `org::services::FrameTransients`, and the build makes the versions at the new places, which
  become current at the attach (`PlacementVersions`). The materials module's surfaces, the debug
  visualization, the bloom chain and Shading's lighting inputs are. A plain one shared by epochs keeps
  memory of its own, as do textures the upscaler takes through legacy barriers (HDR color, motion,
  projected depth, the ray reconstruction guides). A pass that keeps such a transient's pointer asks
  the graph for it in each `Prepare` (`br::render::NamedTexture`,
  `RenderGraph::RequestCurrentResource`). While video memory is short (`Renderer::FollowVideoMemory`)
  ORG proposes smaller savings too. `BASICRENDERER_FRAME_PLACEMENT_LOG=1` logs the planned lifetimes.
- **Kept recordings.** Visibility, Shading and Post keep their recordings
  (`GraphHost::SetKeptEpochs`). A run reuses each batch while its passes' revisions are unchanged,
  and records only stale batches, with a named reason. A build records the kept epochs' copies on
  the build thread before the attach (staged recordings). Overlay records every frame.
  `BASICRENDERER_KEPT_RECORDINGS=0` (and an NVPerf capture) turns keeping off.
- **Resolution.** Window size and upscaler changes are a resolution revision, taken once a frame
  with no build in flight. They build a staged set like any other revision. The attach switches the
  resolution objects (`SwitchResolutionObjects`), and that frame's present resizes the swapchain
  on the submission thread (`ResizeSwapChainAtPresent`), without a device wait.
- **Pipelines.** Nothing compiles a shader on the render thread. A pass names the pipelines it
  will use in `Declare` (`br::render::DeclarePipeline`, `PipelineLibrary`). The build thread waits
  for them, so the new graph attaches with its pipelines built and the old graph renders
  meanwhile. A setting that selects a pipeline variant is a graph input: its change requests a
  rebuild (`RequestGraphRebuild` or a recipe replacement in `RendererSettings.cpp`), never a
  switch inside a pass. The deferred pass is the example: its variants follow the shadowing mode
  and the global PSO flags at build, and its frames only use them. The preprocess warms every
  switchable variant from a fixed list (`br::assets::PrecompileRecordedShaderArtifacts`), so a
  warm launch compiles none. Still synchronous: `PSOManager::MakeRayTracingPipeline`, and
  `PipelineState::Bound()` at record time for a library pipeline that was not declared. A general
  asynchronous replacement (old pipeline serves while a new one builds) is future work: A1 in
  `docs/material/Materials_Cutover.md` §7.
- **Submission.** The render thread runs each epoch's update and preparation (`ExecuteFrame`).
  The host's submission thread does the uploads, admission, recording, queue submission and the
  present (`EnqueuePresent`). `GetTotalFramesRendered` counts `Render` calls;
  `GetPresentedFrames` counts presents that ran.
- **Guards.** `GetFrameGuardCounters` counts builds, staged recordings found stale at their first
  run, re-records with no named reason, `StallPipeline` calls, submission drains and device-wide
  waits. In a steady frame they stay at zero; `renderer.revisions` reports them.
  `StallPipeline` is called only at shutdown and shader reload. `BASICRENDERER_CHECK_BUILD_SETTINGS=1`
  reports a live setting read on the build thread.

ORG's side of this is in `OpenRenderGraph/docs/persistent-epochs.md`. The plan that built it is
SARP's `docs/frame_graph_composition_plan.md`.

## Placement rules

Folders are subfeature-first: `Lighting/Clustered`, for example.
Private headers accompany their implementations. Pass-local bindings and recording
helpers go with the passes; CPU state, residency, scheduling, and import logic stay
outside `RenderPasses`. Graph adapters live with their feature. Shaders live under
`BasicRenderer/shaders/`. Cross-feature graph composition is an intentional dependency.

| Location | Contents |
| --- | --- |
| `Runtime/Renderer` | Runtime composition |
| `Runtime/StateGraph` | Generic async machinery |
| `Runtime/Publication` | Publication |
| `Lighting/Clustered` | Lighting cluster generation |
| `Assets/` | Format adapters, geometry processing, representations, and caches |
| `Assets/Textures/RenderPasses` | The four texture pass types nested in `TextureFactory`; the factory and its persistent job state stay outside |

Feature producers live with their owners.

CLod's runtime (streaming, culling, rasterization, Reyes, voxels, ray tracing, its virtual shadow map writer and transparent
output) is in the ClusterLOD module (`Plugins/ClusterLOD/src/Runtime/`, the `CLodRuntime` library BasicRenderer links). It is
reached only through its public headers (`CLod/Runtime/`, forwarded by `include/BasicRenderer/Extensions/VirtualGeometry/`): `CLodModule.h` (extensions, streaming, state producers),
`CLodRayTracing.h` (the BVH a host's passes trace), `CLodHost.h` and the contract headers beside them. CLod reads its host only
through the services installed with `clod::InstallCLodHostServices` (`CLod/Runtime/CLodHost.h`); `Renderer::Initialize` installs
BasicRenderer's (`MakeBrCLodHostServices`, over the application's module host or `BrDefaultModuleHost`) unless the application
installed them first (`SetCLodModuleHost`). BasicRenderer's adapters to CLod's contracts (the mesh registry `MeshManager`, frame
source and view conversion, scene inputs, published state (`BrCLodPublishedState`) and the state graph producers of CLod's residency
(`Publication/`), bindings, the services in `BrCLodHost.cpp`, and the debug panels over CLod's settings and telemetry
(`BrCLodDebugPanel`)) are in `Integrations/CLod/`. The scene rows CLod owns (draw
record, mesh template, culling camera) are CLod's types (`CLod/Runtime/CLodSceneLayouts.h`), which `ShaderBuffers.h` aliases
under the renderer's names, and CLod finds its draw lists by its own phase key (`clod::CLodPhase`), which `BrRenderPhaseOf` maps onto the renderer's passes. `CLodConsumerBoundaryAudit` fails on an include of CLod's implementation anywhere else and ratchets
the adapters' remaining ones; `CLodRuntimeBoundaryAudit` ratchets the other direction.

The material system's model is the materials module (`Plugins/Materials`, targets `ORGMaterials::Core`, which has no OpenRenderGraph, and `ORGMaterials::Org` on top of it;
[plan](material/Materials_Module_Plan.md)): the slab language and its compiler (SlabCore), the material language's program sources (`MaterialProgramSources.h`),
binding entries (`MaterialBindingSpans.h`), the surface contract (`SurfaceContract.h`: the surface planes and the `materials.surface.write` interface), the
lighting passes' declarations of what they read (`ClosureLighting.h`), material classification and evaluation
(`MaterialEvaluation.h`, with its entry shaders), and the closure, surface and material-input HLSL behind the `MaterialsShaders/`
prefix. The module reaches BasicRenderer only through three HLSL host interfaces under `MaterialsHost/` (textures, geometry,
debug; BasicRenderer's in `shaders/host/materials/`) and the module services. BasicRenderer keeps the input side and the store:
`Material`/`MaterialDescription` and the importers, the host row (`MaterialInfo`, `PerMaterialCB` in `ShaderBuffers.h`), the material
store with row publication through the state graph and its texture gating (`Integrations/Materials/Store/`), texture streaming
(`Assets/Textures/Streaming/`), the evaluation adapter (`Integrations/Materials/Evaluation/`), the lighting passes, and two
lighting adapters (`shaders/Include/slab/`). `MaterialsModuleBoundaryAudit` fails on any BasicRenderer include of the module's
private parts; the module's own `MaterialsModuleOwnBoundaryAudit` fails on any host include from inside it.

USD import is split into stage entry, material/texture conversion, geometry
preprocessing, skeleton/animation conversion, and asset assembly; `USDLoader.cpp`
owns traversal and model/payload entry orchestration. What only a USD file reaches (not BRNifly's stage) is in
`USDFileImport.cpp` (import by path) and `USDMaterialShaders.cpp` (UsdShade materials). A whole-asset assembly keeps the
animations of its skeletons in its skeleton artifact, unless a skeleton has wind groups: the wind then moves the assembly.

ClusterLOD clustering, hierarchy, assembly, node skinning, page packing and its
telemetry, voxel fallback and voxel-only construction, voxel packing, and validation
are separate units. `ClusterLODBuildState` and the bit writer/size calculator
shared with clustering are private and inline where used in packing loops.

## Packaging

All exported and detail headers compile in individual units without the renderer
PCH or SARP's dependency umbrella (`BasicRendererPublicHeaderSmoke`), and each API
category has a build-tree consumer (`BasicRendererApi<Category>Smoke`).

Root and inner CMake entry points both configure with installed first-party packages
and `BASICRENDERER_ENABLE_SUBMODULE_FALLBACK=OFF`. The inner standalone entry needs
the same external package inputs as the root: SARP's vcpkg installation and the
selected USD package directory. BasicRenderer itself does not export an installed package.

## Validating a change

Run SARP's `build.cmd 1` from the SARP root, one build at a time. Structural moves
need a build. Function-body relocation also needs the relevant tests and the
radius-100 exit-on-stability harness; trust its report and leave visual validation
to the owner.
