# Module resource ownership: who makes a module's buffers, and how they are resized

Written 2026-12-11 for owner decision R2 of the [module boundary survey](Module_Boundary_Survey.md) §6. Status: the owner accepted
the recommendation (§5) as plan OD21. The plan stages that carry it out are OP6b.1 and OP6b.3 in
[Materials_Overhaul_Plan.md](Materials_Overhaul_Plan.md) §11.1. OP6b.1 is done (2026-12-11); §7 lists where it departs
from this design.

**2026-12-22:** nothing uses ORGModuleServices' facade any more, and its `dev` has removed it. Materials and BasicRenderer, its last users, add modules through ORG's own
extension API (`IRenderGraphExtension`, `ModuleManifest`, `ModuleBindings`). What this document says about `facade::` types is history.

The owner's goals, in order:

1. **A simple application interface.** An app that does not care how a module's buffers are made should not have to make
   them, name them or resize them.
2. **No lost flexibility.** An app that does care keeps control over how and when a resource is replaced or resized, per
   resource.
3. Consistent with the renderer's state model: GPU-side changes (resizes, refills, uploads) are published revisions in the
   asynchronous dependency graph, not main-thread hooks at the frame boundary
   ([renderer-state-ownership.md](../../OpenRenderGraph/docs/renderer-state-ownership.md), "Migration invariants").

## 1. What exists

### 1.1 ORG's module system

- **Extensions** (`OpenRenderGraph/include/Render/RenderGraph/RenderGraphExtension.h`). `GraphHost::AddExtension(id, factory,
  epochs, bindings)` makes a new extension instance from the factory at every graph build, once per graph, "so they may size
  resources from current host state". An extension may also be an `IResourceProvider` (`ProvideResource`,
  `ProvideResolver`), so the graph can ask it for the resources it names.
- **Module bindings** (`ModuleBindings.h`, [module-bindings.md](../../OpenRenderGraph/docs/module-bindings.md)). A
  `ModuleManifest` declares `imports` (with required flag and shape), anchors and epochs. `ModuleBindings` maps logical
  names to host names, in strict mode with an `ownedPrefix` for module-owned names. Lookups *and registrations* by the
  extension translate through the bindings. Shader slot names stay logical (`ShaderSlotAliases`). The manifest has no
  `exports`: nothing declares which resources a module makes.
- **The facade** (`ORGModuleServices/include/ORGModuleServices/Facade/`). A `facade::Module` is one object that serves every
  extension instance its factory makes ("Setup, AddPasses and Teardown run once per graph"). `OwnedResource::CreateBuffer`
  and `CreateTexture` make module resources in `Setup`. The module object outlives graph builds, so it can keep state
  across them; nothing in it covers resources whose size changes while graphs run.
- **Host frames** (`Modules/HostFrame.h`): a module's per-frame values travel in the frame's host data.

### 1.2 How the existing modules own resources

| Module | Frame-sized | Kept across builds | Content-sized, changing while frames run |
|---|---|---|---|
| Transparency (AVBOIT) | `OitAvboitExtension` makes its targets per build from the render size read once; a resize is a new graph. | `OitAvboitPersistentState` (the adaptive fit), held by the host in `ProducerPersistentState::oitAvboit` (`BasicRenderer/include/BasicRenderer/Extensions/ProducerPersistentState.h`) and handed to each new instance. | None. |
| CLod | Per build, inside the extension. | `CLodStreamingSystem` in `ProducerPersistentState::clodStreaming`. | The residency bitset: streaming fills a new buffer, then hands it to `ICLodResidencyPublisher::PublishStorage(capacity, buffer)`; frames bind through `ICLodNonResidentBitsBinding::Resolver()` (`CLod/Runtime/CLodPublishedState.h`). "A storage never grows in place." The host implements both interfaces over its state graph. |
| Terrain | — | `terrain::Persistent` in `ProducerPersistentState::terrain`, dropped on device loss by `InvalidateTerrainRvt()`. | Through BasicRenderer's terrain artifacts. |
| VSM | — | `ProducerPersistentState::directionalVsm`, `virtualShadowInvalidations`. | — |
| Materials | Surface targets: the module describes them (`surface::CreateTargets`), the host registers them. | Lookup tables: the host makes them (`SlabLookupResources.cpp`). | Everything else, made by the host by name: 10 classification buffers twice, record pool and cursor, 14 program buffers. |

`ProducerPersistentState` is a host struct with one typed field per module. Every module with state that outlives a build
adds a field, and the host must know the module's type.

### 1.3 How resizes and replacements flow today

- **The published path.** BasicRenderer's material tables are `PublishedMaterialState{baseTable, coverageTable}`
  (`src/Integrations/Materials/Store/MaterialStateArtifacts.h`), built as published buffer versions by the state graph and
  bound through `PublishedStateResourceResolver` with a `PublishedResourceKey` (`MaterialManager.cpp:387-400`). A frame
  binds the version its accepted publication selected. Growth is a new version (`VersionedBufferBuild.h`: Patch or
  Replace, `gpuWritten` growth copies, suspension when the backing pool is exhausted), registered by
  `RegisterVersionedBufferProducer` on the host's `async::StateGraph<Binding>` (`Async/VersionedBufferProducer.h`).
- **The mutable path.** The program table's 14 buffers (and the classification buffers) are `DynamicStructuredBuffer`s,
  written in place by uploads and resized through `org::IDeferredBackingResizeClient` at the frame boundary, and found by
  frames through `MaterialManager`'s bootstrap resource map (`MaterialManager.cpp:348-378`). That is the "resource-provider
  lookup" the state-ownership inventory lists as compatibility to remove for `MaterialManager`, and the frame-boundary
  resize the owner ruled out for GPU state changes. It also breaks the plan's own §5.2 rule that rows, constant blocks and
  spans publish as one atomic set.

The state model's rule that decides the design: "The state graph builds persistent versions; the render graph schedules one
accepted frame. Neither graph absorbs the other's lifetime domain."

## 2. Lifetime classes

Every module resource falls into one of four classes. The class, not the module, decides who makes it and how it changes.

| Class | Size set by | Changes | Lives in | Example |
|---|---|---|---|---|
| **Frame** | The build's inputs: render extent, settings | Only by a new graph (as AVBOIT's targets today) | The extension instance | Surface targets, the pixel list |
| **Persistent** | Fixed, or by the module at a rebuild | Contents by the module's own passes; never resized while graphs run | Across builds: the module object (facade) or a host-held store keyed by extension id | Lookup tables, the record cursor, the AVBOIT fit |
| **Published** | Content: programs, instances, bins, demand | New versions built off the frame thread and published; frames bind the accepted one | The host's state graph and publication catalog | Program storage, the record pool, bin-sized classification buffers |
| **Imported** | The host | The host's business | The host | Visibility buffer, camera, CLod slabs |

Anything whose size depends on content and changes while frames run is Published. That is the only class that touches
the state graph, and the only place where resizing happens without a rebuild.

## 3. Alternatives

### A. Status quo: the host makes everything by name

The module names its resources; every host makes, sizes, resizes and registers them. Maximum control, no new mechanism.
Every app reimplements the same 35 resources, and BasicRenderer's implementation is the mutable path of §1.3. Fails goal 1.

### B. Bespoke per module (Transparency, CLod and Terrain today)

Each module makes Frame resources in its extension, asks the host to hold a typed persistent object across builds, and
defines its own publisher interface for content-sized resources (as `ICLodResidencyPublisher`). It works and keeps the
state model, but each module invents its own publisher, the host implements each one, and `ProducerPersistentState` grows
a field per module. Partly fails goal 1 (per-module host work), and the app interface grows with the module count.

### C. Lifetime classes in ORG, publication as a module service (recommended)

Two parts, split along the state model's line between the render graph and the state graph.

**C1, ORG core (render-graph domain): exports, supplied resources, kept state.**

- `ModuleManifest` gains `exports`: `ModuleExport{ logical, kind, lifetime }`, each a resource the module makes. Validation
  as for imports (`::`-segmented names, no dots, no duplicates).
- An export is **provided by the module** unless the host supplies it. The graph registers the extension as the provider
  of its unsupplied exports (the `IResourceProvider` path exists; this makes it declared and checked). A build that needs
  an export nobody provides fails naming the module and the export, instead of "No resource provider registered for key".
- `ModuleBindings` gains `supplied`: the exports the **host** provides itself, under the bound name. That is the
  flexibility escape hatch, per resource. Renaming (`resources`) and ownership (`supplied`) are independent: an export
  bound to a host name and not supplied is made by the module and registered under the host's name, so host passes that
  declare the host name read the module's resource.
- **Kept state across builds.** A facade module already keeps it in its module object. For raw extensions, `GraphHost`
  gains a store keyed by extension id (`GraphHost::KeptState<T>(id)`, dropped with the extension or by
  `GraphHost::DropKeptState(id)` on device loss). The `oitAvboit`, `terrain` and `directionalVsm` fields of
  `ProducerPersistentState` become entries in it, so the host no longer names module types.
- Frame exports are sized from the build's inputs. The facade's `ModuleSetup` gains the build's render extent, so a module
  sizes them without importing a host setting.

**C2, ORGModuleServices (state-graph domain): a publication service.**

- `IModulePublicationService` (queried like the other module services): a module registers a **buffer family** (name,
  stride, growth policy, `gpuWritten`, backing pool hint) and gets a handle; posts **intents** to it (a patch of writes or a
  replacement image, the existing `VersionedBufferBuildInput`); and gets a **resolver** to provide for its export. Families
  may be grouped so that several publish as one atomic set (program rows, constants and spans; plan §5.2).
- The host implements the service over its state graph. In BasicRenderer: one generic artifact kind for module buffers,
  keyed by family in the artifact address (the binding's `ArtifactKind` enum is fixed at compile time, so modules cannot add
  kinds), built by `RegisterVersionedBufferProducer`, published into the catalog, bound through
  `PublishedStateResourceResolver`. Frames bind the version their accepted publication selected; retired versions return
  their backings when their frames complete.
- `DefaultModuleHost` gets an implementation over ORGModuleServices' own `async::StateGraph`, so a small host or a test has
  the same semantics with no work of its own.
- Readbacks that drive growth (record-cursor demand, footprints, pixel counts) stay on the readback service; the module turns
  them into intents.

What this keeps of the app's control:

| Control | How |
|---|---|
| Who makes a resource | Per export: module by default, host when listed in `supplied`. |
| How it grows | The module's growth policy by default; the host's service may impose its pools, budgets and growth policy per family. |
| When a change takes effect | The module posts when content changes; the host's graph schedules, admits and publishes; a frame never sees a version it did not accept. A host can hold publication (budget, loading screen) without the module knowing. |
| Patch or replace, copy on growth | Per intent and per family (`gpuWritten`), as `VersionedBufferBuild` already does. |
| What a frame-sized resource costs | Frame exports are ordinary graph resources: aliasing and transient placement apply. |

What the app writes, for Materials after OP6b:

```cpp
auto materials = materials::Module::Create(moduleHost, { .shaderRoot = ..., .generatedRoot = ...,
    .classifications = { "Main", "RayHits" } });
graphHost.AddExtension("Materials", materials->ExtensionFactory(), {}, hostBindings); // hostBindings optional
```

plus its HLSL host files. BasicRenderer's `hostBindings` maps the surface exports to its `Builtin::Surface::*` names and
supplies nothing. A minimal app passes no bindings and reads `Materials::Surface::*` (the module's own shaders read the
slots `Materials::Slot::*`, which each evaluation pass maps to its exports, CS3d).

### C'. The same, in the facade only

Exports and kept state in `facade::ManifestBuilder` and `facade::Module` only, with no change to ORG's manifest or
`GraphHost`. Less ORG work, but raw extensions (CLod, Transparency, Terrain) cannot use it, and the build-time check of
exports would live outside the graph that resolves them. The publication service (C2) is the same in both.

### D. Module-internal mutable buffers with deferred resize (rejected)

The module keeps `DynamicStructuredBuffer`s and resizes them through `IDeferredBackingResizeClient`, as BasicRenderer does
on its behalf today. Simple, but it is the frame-boundary path the owner ruled out, it lets a producer change resources
after frame acceptance, and the program storage cannot publish atomically.

## 4. Materials resources by class

| Resource | Today | Class | Notes |
|---|---|---|---|
| Surface targets (11) | Described by the module, registered by the host | Frame | Exports; BasicRenderer binds `Builtin::Surface::*`. The `sarp.surface.*` names leave the module (R3): SARP's names are a host binding. |
| Lookup tables (4) | Host, `SlabLookupResources.cpp` | Persistent | Made once with their contents. |
| Record cursor | Host (program table) | Persistent | One word, reset by the module's passes. |
| Render-sized classification buffers (pixel list) | Host, `MaterialManager.cpp:348-371` | Frame | Per classification instance. |
| Bin-sized classification buffers (pixel counts, offsets, write cursors, record bases, block sums, commands) | Host, mutable | Published | `gpuWritten`, replaced without copy when the bin capacity grows. One set per classification instance the host names (`Main`, `RayHits`), replacing the `ReflectionHits::` copies. |
| `BinRecordWords` | Host, mutable | Published | CPU-written per bin. |
| Record pool | Host, mutable, grown from the cursor readback | Published | Replaced without copy (records are rewritten every frame). |
| Program rows, constant blocks, spans | Host, mutable | Published, one group | Atomic per plan §5.2. |
| Dynamic offsets and records, instance records | Host, mutable | Published | The per-frame and per-instance slot classes (plan §16 item 5). |
| Footprints | Host, mutable | Published | `gpuWritten`, sized by instance rows. |
| Row records (`Bindings`, `ProxyRows`, `RayHitBins`, `Displacement`, `ForwardBuckets`), `BucketFlags` | Host, mutable, under `Materials::Programs::` | Host's, Published | Merged into one row-record table under a host name, published with `PublishedMaterialState` beside the base and coverage tables. |
| `OldPathCounters` | Host | — | Deleted in OP7 (S4). |
| Tile classification (`TileArgs`, `TileList`, `PixelList`) | Host, module names | Host's | Names move to the host (S3). |

After OP6b.3, BasicRenderer makes no resource under a `Materials::` name and no materials buffer is an
`IDeferredBackingResizeClient`.

## 5. Recommendation

**C**, with exports, `supplied` and kept state in ORG core (C1) and the publication service in ORGModuleServices (C2).

- It meets goal 1: a module with no host bindings provides everything it exports; the app adds one extension.
- It meets goal 2 per resource: `supplied` hands any export back to the host, and the host's publication service keeps
  control of when and how content-sized resources change.
- It is the state model, generalised: Frame and Persistent stay in the render graph's domain, Published in the state
  graph's. No module touches a frame-boundary resize hook.
- It retires two bespoke mechanisms over time: `ProducerPersistentState`'s typed fields, and per-module publishers such as
  `ICLodResidencyPublisher` (CLod may move later; the plan does not require it).

Order: C1 and C2 with tests in ORG and ORGModuleServices; Transparency's kept state as the first real user (small, already
clean); then Materials (OP6b.3).

## 6. Risks

| Risk | Mitigation |
|---|---|
| One generic artifact kind for all module families makes BasicRenderer's graph traces and policies coarser | Families carry names into traces; per-family policy (`ArtifactKindPolicy`) set at registration. |
| Kept state shared by the graphs of several epochs | A module declares which epochs use an export (`epochsUsed`); kept resources written by one epoch's passes only. |
| A version per bin-capacity change adds a frame of latency before new bins can be used | Capacity grows ahead of demand (the growth policy), as the record pool already does. |
| Exports change what a build checks, and old hosts registered some of these names themselves | Duplicate registration of an export that is not `supplied` fails the build with both owners named, so a missed host registration is found at once. |

## 7. As built in OP6b.1

C1 is in ORG (`ModuleBindings.h`, `KeptStateStore.h`, `RenderGraph`, `GraphHost`; documented in ORG's
`docs/module-bindings.md`). C2 is in ORGModuleServices (`Modules/PublicationService.h`, `DefaultPublicationService`).
Transparency's `OitAvboitPersistentState` is the first user. Where it departs from §5:

- **Kept state is keyed by the extension, asked for by the extension.** `RenderGraph::KeptState<T>(*this)` keys it by the
  extension's registration id; each graph a `GraphHost` makes shares the host's store. The host names no module type.
- **The graph registers the export provider itself**, after `PrepareForBuild`. A host that wraps a module's extension
  (BasicRenderer's `EpochTaggedExtension`) forwards `IRenderGraphExtension::GetExportProvider`; the design named no such hook.
- **`RemoveExtension` does not drop kept state.** BasicRenderer removes and re-adds extensions whenever the set changes;
  dropping there would lose the AVBOIT fit. State is dropped by `GraphHost::DropKeptState(id)` or with the host.
- **The default publication service is its own target**, `ORGModuleServices::ModulePublication`, so the base library does
  not need the async state graph. `DefaultModuleHost::EnablePublication` is defined in that target.
- **The default service keeps a journal per family** (`services::BufferJournal`): a version uploads what changed since its pooled
  backing was filled, for writes and whole images alike. A `gpuModified` family keeps a CPU image and uploads it whole.
- **BasicRenderer's implementation over its own state graph is deferred to OP6b.2**, where its first user and test arrive.
  BasicRenderer builds the default target so it keeps compiling.
- **The facade's render extent in `ModuleSetup` is deferred to OP6b.3**, its first user.
- **Only Transparency's state moved.** Terrain and directional VSM state stay in `ProducerPersistentState`.
- **`epochsUsed` (§6) is not added**; no export so far is written by more than one epoch's passes.
- **Gaps:** that every unsupplied export was provided is checked after the passes are gathered; a supplied export is
  checked when it is looked up. A host registration made before the module is added is not detected as a duplicate.

## 8. As built in OP6b.2

**OP6b.2a, the program runtime (`materials::ProgramRuntime`).** One departure from the plan's handle-based runtime:

- **Instance ids are row indices, not opaque handles.** `AddInstance` returns the instance's row in the runtime's instance
  pool, and that row is what the host stores and what the storage's binding table names. `Retain` and `Release` are the handle
  operations (a reference count per row; the last release frees the row after the grace). OP8's API work should replace the
  row with an opaque handle (a row plus a generation, say) before the runtime is offered to other hosts: today a host that
  keeps a row past its release can name a row another instance took.

**OP6b.2b, publication.** BasicRenderer's `IModulePublicationService` is `br::render::BrModulePublicationService`
(`Runtime/Publication/BrModulePublicationService.h`), over the renderer's state graph:

- A family is a `VersionedBufferFamily` at `{ BufferVersion, kModulePublicationPrimaryId, family }`, built by the renderer's
  versioned-buffer producer and catalogued under `{ Modules, ShaderResource, 0, 0, family }`.
- **One root for all families**, `{ ModulePublication, 0, 0 }`, whose fragment is the manifest's new `Modules` fragment. Each
  post (`Post` or `PostGroup`) that changes a version posts a root naming the newest version of every family, with exact
  requirements. A frame's manifest holds one root, so a group's families always come from one post. The design named one root
  per group; a manifest fragment holds one root address, so one root for all families was simpler and also atomic.
- `Resolver(family)` is a `PublishedStateResourceResolver` on the family's catalog key: a frame binds what its lease selected.
  The renderer acknowledges each committed state (`Acknowledge`), so superseded backings return to their pools.
- **A root that fails to build is posted again** without a new post from the module (`RetryFailed`, each frame), with new versions
  of the families whose own failed. The wait is `StateBuildRetry`'s, 250 ms doubled up to 4 s, as for every other state the
  renderer posts. A GPU-modified family then starts again from its last intent's contents.
- **Frames wait for each family's first publication** once it was posted (`Ready`, in the renderer's publication gate),
  so no frame binds a fallback in place of posted contents. The interface's "frames bind an empty buffer until the first
  version" still holds for a family nobody posted to.
- **A journal per family**, as in the default service. A family whose bytes did not change keeps its version; a post that
  changes no version posts no root.
- **Opt-in validation**, `BR_MODULE_PUBLICATION_VALIDATE=1`: every frame, each group's versions must be the ones one post
  recorded, and each family's resolver must resolve the version the frame's state names (`module.publications` reports the
  counts; hosts read them through `BasicRenderer/Diagnostics/ModulePublicationStats.h`).
- **The program table's group holds more than the runtime's storage.** `Materials::Programs` posts eleven families: the
  runtime's rows, constant blocks, spans, dynamic offsets, dynamic and per-instance value records, and also the table's binding
  table and its per-row records (displacement, forward buckets, ray-hit bins, proxy rows), because those name instance rows and
  must change with them. The binding table's row bound in the material evaluation is the published element count.
- **The instance grace is 8 commits** (`BrMaterialProgramTable::kInstanceGraceCommits`): frames still bind older posts for a
  few frames, and the footprint words they write per instance row are read back a few frames later, so a freed row waits that
  long before another instance takes it.
- At shutdown the service drops its families and resolvers (both hold device memory) before the device goes.
- `BrModuleHost::QueryService` answers `IModulePublicationService` with the renderer's service.

**OP6b.2c1, the CPU pieces.** Departures from the split table's rows:

- **Coalescing has no remap callback.** The module decides per program (`Coalesce`, from the host's pixel counts) and keeps
  each instance row's family data (constant block, bindings, textures), so it can make the parent's family instance itself
  (`AddFamilyInstance`). The host moves its own rows (live, pending, proxy) and supplies the coverage predicate for geometry
  variants, since only it knows which representations a program's pipelines cover.
- **The readback cadence is the module's; the copy is the host's.** `WordsReadback`, `FootprintFeedback` and
  `RecordPoolGrowth` take a request function rather than naming a buffer to `IReadbackService`, because footprints and the
  pool cursor are still the host's buffers. c2 moves them to published resources and the request reads through the family's
  resolver (below).
- **Bin record words are rebuilt per upload** from the host's bin list (`BinRecordWords`); bins stay the host's.
- **The defines split was already in place:** the module's `ProgramBinDefines` from the runtime's include path and
  namespace; the host adds its host file, debug info, the proxy's `MATERIALS_PROGRAM_PROXY` and its variant defines.
- **The proxy's define and binding shape stay in BasicRenderer.** The module builds the proxy's source and instances
  (`ProxyProgram`); the host marks the entry (`MarkProxy`) and binds it like any program.
- **Stats are split:** program, retirement, coalescing and instance-row counts from `ProgramRuntime::Stats`; bins, variants,
  forward, ray-hit and old-path counts stay the host's.
- **The dispatch file names the module** (`Materials/ProgramSourceStore.h`), so the displacement dispatch id changed once.

**OP6b.2c2, the GPU-written program buffers.** The table's last `DynamicStructuredBuffer`s on the frame-boundary resize path
(footprints, bin record words, record bases, the record pool and its cursor, bucket flags) are module publications.
Departures:

- **A third family kind, `gpuModified`** (`ORGModuleServices` `BufferFamilyDesc`): a UAV that starts from the posted image,
  like a CPU family, but which the GPU then changes, so every post is a new version even when its bytes repeat (a content
  revision would keep a version the GPU has written over). It excludes `gpuWritten`. `VersionedBufferFamily::PostSnapshot`
  takes the revision explicitly for it. The record cursor (starts at zero) and the footprint words (start empty) use it; the
  record bases and pool are `gpuWritten` (rewritten every frame, no contents).
- **Publication, not the lifetime classes.** All four grow while frames that bind the old size are in flight, which is what
  a version gives; a persistent resource would need the resize path this stage removes. They are four ungrouped families,
  each posted when it grows: record bases when the bins outgrow them, the pool when the read-back cursor asks for more
  words, footprints when the instance rows outgrow them. Nothing is copied into a grown version: the bases and pool are
  rewritten each frame, and a new footprint version starts empty.
- **Bin record words and bucket flags join the `Materials::Programs` group** (13 families), since both are rebuilt with the
  rows they describe.
- **The readback reads the family's newest version** through its resolver (`BrMaterialProgramTable::ReadbackRequest`), not
  a resource by name. A readback that straddles a new version reads the old one, whose words stay valid (a footprint is a
  minimum, the cursor a demand).
- **Footprint resets are in place.** `ReadbackCaptureService::RequestReadbackAndFillAfterGraph` copies a buffer after the
  graph and, in a second submission on the same queue, sets every word to the given value from a cached upload-heap source.
  The first c2 build reset by posting a new empty version per answer: each new version changes the frames' binding, which
  re-recorded kept batches (990 records naming `Programs::Footprints` in one `MaterialBaselines.cs` launch). The reset now
  happens at the copy, not when the answer arrives, so no evaluation between the two is lost.
- **Pixel counts and old-path counters stay `DynamicStructuredBuffer`s.** The pixel counts are the classification's buffer
  (`MaterialManager`), which the table only reads back, and moves with the classification's buffers in OP6b.3; the old-path
  counters are a fixed-size diagnostic that never resizes.

## 9. As built in OP6b.3 to OP6b.5

OP6b.3 is split in three. **3a** makes the module a graph extension exporting its surfaces (Frame) and lookup tables
(Persistent). **3b** moves the classification buffers into the module. **3c** merges the row records into a host table,
exports the record pool and cursor, and runs the stage's gate.

**OP6b.3a, the module extension, the render extent, surfaces and lookup tables.** Departures:

- **Exports are provided in `PrepareForBuild`, not `Setup`.** The graph registers an extension's export provider right after
  the extension's `PrepareForBuild` and checks the exports before the structural build; the facade's `Setup` runs after it.
  The facade gained `Module::ProvideExports(ExportSetup&)`, which `NativeModuleExtension::PrepareForBuild` calls; the
  extension is the module's `IResourceProvider` and answers by logical name. `ModuleSetup::RenderExtent` is there too.
- **The render extent is the graph host's, not a module option.** `GraphHost::SetRenderExtent` stores it and each build takes
  it with its inputs (`RenderGraph::GetRenderExtent`); setting it requests no rebuild, since a host that renders at another
  size rebuilds anyway. BasicRenderer sets it in `UpdateFrameInterface` from the build's render resolution. That is safe
  because a renderer frame build starts only when none is in flight, so no build reads a later build's extent. A host that
  overlaps builds of different extents would need the extent per build (a `BuildEpochGraph` argument).
- **One surface per classification and extent, cached in the module.** A build at the cached extent gets the same objects, so
  a host's epoch graphs still share one surface, as the old cross-epoch registrations did. A build at another extent makes a
  new set and replaces the cache. Graphs still running at the old extent keep the objects they registered. Builds that
  alternated between two extents would make a new set each time, but nothing here does that.
- **The lookup tables come from `org::modules::ITextureService`** (`ORGModuleServices/Modules/TextureService.h`: an
  always-resident texture from texels, made on the calling thread). The module makes them once, in its constructor, on the
  renderer's thread. BasicRenderer's service is process-wide (`BrModuleTextureService.cpp`) over the renderer's texture
  factory. It is set in `CreateGlobalResources`, and at shutdown it is cleared, after the module and before the factory. A
  host without the service gets no tables, and a build that reads them fails, naming the export.
- **Export names.** The primary classification's surface exports are `Materials::Surface::<plane>`; any other
  classification's are `Materials::<class>::Surface::<plane>` (`surface::ExportName`). The record pool and cursor are not
  exported yet (3c).
- **BasicRenderer binds the exports to its existing names, not `Builtin::Surface::*`.** `Main` binds to the planes' current
  host names (`sarp.surface.*`, `br.surface.slab-header`, `materials.surface.record-offset`) and `RayHits` to
  `br.reflection-hits/*`. Shaders, captures and SARP name these strings, and OP6b.4 keeps them when the SARP names leave the
  module. A rename would change all of them and gain nothing here.
- **The extension is in every frame graph** (`kNoFrameEpoch`), including graphs that read no surface, because the passes
  that read the surfaces are spread over several epochs. An export that no pass declares is registered but never
  materialized.
- **The hit classification's pixel list and total stay host-made** until 3b moves the classification buffers.

**OP6b.3b, the classification buffers.** The module makes both classifications' buffers (`MaterialsModule.cpp`). The
bin-sized ones are `gpuWritten` publication families: pixel counts, offsets, write cursors, record bases, block sums, scanned
block sums and commands (`materials::BinBuffer`). The pixel list and the total are Frame exports at the build's extent.
Their `DynamicStructuredBuffer`s and frame-boundary resizes are gone. Departures:

- **One group for every classification's bin buffers** (`Materials::Classification`, 7 families per classification). A
  growth posts them all in one `PostGroup` at the new capacity (doubling, from `ModuleOptions::initialBins`, 256), so a
  frame never binds bin buffers of two capacities. `Module::EnsureBinCapacity` grows it; `MaterialManager` calls it where it
  resized the buffers before (`EnsureBinBufferCapacity`).
- **The material state requires the module root that grew the buffers.** `MaterialManager` keeps the root revision of its
  last growth (`BrModulePublicationService::PostedRootRevision`), and the material state adds `LatestAtLeast` on
  `{ ModulePublication }` at it. A frame whose state lists grown bins therefore binds the grown buffers. Before, record bases
  were a program-table family posted on growth with no such requirement.
- **Record bases moved from the program table into the module's group.** The program table keeps the record pool, the cursor
  and the footprints. Its pixel-count readback reads the module's pixel counts through their resolver
  (`SetPixelCountResolver`), taking the newest version when it copies.
- **The pixel list and total are made per graph, not cached** like the surfaces. They are aliasable scratch written and read
  within one frame, as the old per-graph registrations were. The hit classification's come from the module too; BasicRenderer
  binds `Materials::RayHits::*` to the `br.reflection-hits/*` names its hit passes declare (`MakeBrMaterialsBindings`).
- **Module families stand in their fallback before the first publication.** A declaration of a published resolver with no
  published state had no member, and a scalar use needs one: `IndirectArguments` of the commands (the module's evaluation
  and BasicRenderer's terrain region passes) threw `Resource use is not scalar`. SARP builds its first graph before any
  publication, so its first build failed; the demo happened to build later. `PublishedStateResourceResolver::
  UseFallbackBeforeFirstPublication` makes the declaration take the fallback, as `Resolve()` already did, and
  `BrModulePublicationService` sets it on every family. The first publication is then a membership change, like a growth.
  It is not the resolver's default: tried for every published resolver, ProceduralWind's view tokens taken from a fallback
  lost their slot when the published backing replaced it (`Declared view has no lowered resource slot`).
- **No material state before the module is set.** `CommitGpuVisibleSnapshot` drains its mutations and publishes nothing
  until `SetMaterialsModule`, which commits. Otherwise the first state listed bins with no buffer to hold them. The module
  and the module texture service are now created in `RendererLifecycle.cpp` right after the texture factory, not in
  `CreateGlobalResources`.
- **`BR_MATERIAL_PROGRAM_TABLE_MIN_CAPACITY` also sets `initialBins`**, so the tests that force row growth force bin growth
  too.
- **Left for 3c or OP7:** the old-path counters (`Materials::Programs::OldPathCounters`, fixed size) and the startup
  fallbacks are still `DynamicStructuredBuffer`s.

**OP6b.3c, the host row table, the record pool and cursor.** The module owns the program storage group
(`Materials::Programs`): the runtime's rows, constant blocks, spans, dynamic offsets, dynamic and per-instance records, and
the bin record words, exported as Published under their `Materials::Programs::*` names (`materials::ProgramBuffer`,
`Module::ProgramResolver`). The record pool (`gpuWritten`), its cursor and the footprint words (`gpuModified`) are module
families too, each posted on its own; the pool and cursor are exported as `Materials::Surface::RecordPool` and
`RecordCursor`, which BasicRenderer binds to its existing host names. The module shaders read the surface planes and the
cursor by export name (`ResourceDescriptorIndex(Materials::Surface::<plane>)`; by slot, `Materials::Slot::<plane>`, since
CS3d); `MaterialsHostSurfaceTarget`,
`MaterialsHostSurfaceRecordCursor` and the `MATERIAL_SURFACE_TARGET_*` indices are gone. BasicRenderer registers no
`Materials::` name, and no materials buffer is a `DynamicStructuredBuffer`. Departures:

- **The row records join the module's program group, not the material state.** The plan put the merged table beside
  `PublishedMaterialState`. Its rows name instance rows of the program storage, so they must change in the same post as
  the storage; the material state publishes on its own debounce and acknowledgement schedule, and instance rows are reused
  8 commits after release. So `BrMaterialProgramTable` registers its families into the module's group
  (`Module::RegisterProgramHostFamily`) and the module posts them with its own (`PostProgramStorage`, the host's intents
  beside the storage). The program runtime and its upload stay in the host's table.
- **One row record per material row, bucket flags apart.** `Builtin::MaterialPrograms::RowRecords` (40 bytes:
  binding, proxy row, ray-hit bin, displacement, forward buckets; `materialRowRecord.hlsli`, `BrLoadMaterialRowRecord`)
  replaces the binding table and the four per-row tables. `Builtin::MaterialPrograms::BucketFlags` stays its own family,
  since it is indexed by forward bucket, not by row.
- **Surfaces resolve through the graph's slot aliases, and the hit classification renames.** Passes declare the host
  name (`sarp.surface.*`), and the binding makes the module's export name a slot alias of it in every graph. The module's
  shaders read neutral slots (`Materials::Slot::<plane>`, CS3d): every `materials::evaluation::Pass`, the primary's
  included, declares its own classification's export (`Options::classification`; `Materials::RayHits::Surface::*`, which
  BasicRenderer names `br.reflection-hits/*`) and maps it to the slot with `NameUse`. No slot is an export.
- **The program table is created when the module is set** (`MaterialManager::SetMaterialsModule`), since its families
  join the module's group. Nothing reads it earlier: no material state is published before the module is set (3b).
- **Old-path counters are a host family.** `Builtin::MaterialPrograms::OldPathCounters` is a `gpuModified` family of
  BasicRenderer's (8 words), reset in place after each readback (`RequestReadbackAndFillAfterGraph`), until OP7 deletes it.
- **The startup fallbacks are one-element indexed buffers** (`CreateIndexedStructuredBuffer`), not
  `DynamicStructuredBuffer`s. Their contents are unspecified, as before; nothing reads them once a state is published.

**OP6b.4, identity out of the module.** The module names no SARP resource and writes no SARP record. Its surface planes
have no host names: `materials::surface::Target` keeps its export plane (`plane::*`, export name
`Materials::Surface::<plane>`), and `evaluation::Pass` declares the export names, through `Options::resourceName`.
BasicRenderer maps them to `Builtin::Surface` (`BrSurfaceNames.h`: `BrSurfaceHostName`, `BrSurfaceResourceName`), which
keep the SARP strings, in its bindings, in the main evaluation's `resourceName` (new) and under the hit classification's
(`BrRayHitResourceName` maps an export name to the host name first, so the hit names are unchanged). Identity is a host hook
(OD22): with `MATERIALS_HOST_SURFACE_IDENTITY` defined, the program kernel calls `MaterialsHostWriteSurfaceIdentity` after
the surface write and the contributor write calls `MaterialsHostWriteContributorIdentity`; without it nothing writes
identity. BasicRenderer's hook (`shaders/host/materials/materials_surface.hlsli`) writes the `SARPSurfaceRecordV1` and the
packed identity word as the module did, and holds `SURFACE_FLAG_SLAB`, `SURFACE_PAYLOAD_SLAB_CLOSURE` and
`SURFACE_CONTRIBUTOR_NO_MATERIAL_ROW`, which SARP's `SARPContributorAbiAudit` now reads there. The terrain's surface write
calls the hook too. `MaterialsModuleOwnBoundaryAudit` rejects "sarp" in any case anywhere in the module's code, comments
included. Departures:

- **The hook takes a host payload, not the pixel's context.** OD22 has the kernel call the hook with the material row,
  instance and sample. The host already resolves those in `MaterialsHostResolveProgramPixel`, so it fills its identity there
  (`MaterialsProgramPixel::identity`, of the host's type `MaterialsHostSurfaceIdentity`) and the kernel hands it to the hook
  after the surface write. No bytes are added to instance rows, and a host without identity has no field and no call.
- **The identity planes stay module planes.** `Identity` and `Records` are still made, exported and declared by the module
  (the evaluation passes, the contributor interface, the lighting's `DeclareClosureLighting`); only their contents are the
  host's. The records' stride is the host's (`ModuleOptions::surfaceRecordStride`, 4 bytes unless set; BasicRenderer sets
  32, `kBrSurfaceRecordStride`). Moving the planes to the host would change every pass that declares the surface and the hit
  classification's slot mapping for no change in output. The hook writes them by slot (`Materials::Slot::Identity`,
  `Records`), which each pass maps to its own classification's planes.
- **The host passes its plane names to each helper** that declares host resources (`TargetNames`,
  `WriteInterfaceResources`, `RegisterShaderInterfaces`, `DeclareClosureLighting` through `ClosureLightingUse::naming`):
  `surface::HostNaming`, BasicRenderer's `BrSurfaceHostNaming`. There is no process-wide setter.
- **Contributors keep their provenance fields.** `ContributorSurfaceInputs` still carries the object and material ids, the
  semantic family and the source flags (hair and grass set them); the module passes them to the host's hook unread.
- **Renames.** `materialSurfaceIdentity.hlsli` is now `materialSurfaceGuides.hlsli` (the guide-target writes only). The
  planes' debug names and memory usage hint say "Materials Surface" instead of "SARP Surface".

**OP6b.5, the program host as one interface; the module's shader roots.** BasicRenderer registers the program host as one
shader interface, `materials.program.host` (`materials::kProgramHostInterface`; `BrProgramHostInterface.h`): the include
`MaterialsHost/materials_program_host.hlsli`, the define `MATERIALS_PROGRAM_HOST_FILE`, and the resources a program reads
(the row records and the program storage group's rows, constants, spans, dynamic offsets, dynamic and per-instance records
as SRVs, the footprints as a UAV). The material evaluation and the hit evaluation (`DeclareProgramHostReads`) and the path
tracer's programs (`PathTracePrograms::Declare`) declare it; the program bins' defines take the host file from it.
`materialProgram.hlsli` gives the storage hooks as module defaults: with `MATERIALS_PROGRAM_STORAGE_MODULE` over the
module's program tables, with `MATERIALS_PROGRAM_STORAGE_INLINE` over one compiled-in block (SARP's grass). The kernel
writes footprint feedback (`MATERIALS_PROGRAM_FOOTPRINTS`) and encodes glints (`MATERIALS_PROGRAM_GLINTS`) itself. The host
keeps `MaterialsHostStableSceneId` and `MaterialsHostDefaultGlintUv`. `materials::RegisterShaderRoots`
(`Materials/ShaderRoots.h`) registers `MaterialsShaders/`, `MaterialsPrograms/` and `MaterialsKinds/` (with the registered
kinds' HLSL and roots) in one call; BasicRenderer registers only `MaterialsHost/` for materials. Departures:

- **The stable-scene-id hook also returns the instance row and the program.** The dynamic-row default needs the row for
  per-frame records and the program for the per-instance table, and the footprint default needs the row; the sample is the
  host's opaque type, so one hook gives all three. It returns false for a sample with no object (a displacement point).
- **BasicRenderer registers the interface, not the module.** Its include is BasicRenderer's host file and its resource list
  includes the row records, a host family (`BrMaterialPrograms`). The id is the module's.
- **CLod's interfaces copy the list rather than name the interface.** A `ShaderInterface` cannot include another, so the
  CLod shade interface (forward and AVBOIT) appends the program host's resources, and the displacement interface appends
  the point host's subset (`BrProgramHostPointResources`: no per-instance records, no footprints).
- **Footprint feedback needs module storage.** The kernel writes it at the module's instance row, so
  `MATERIALS_PROGRAM_FOOTPRINTS` without `MATERIALS_PROGRAM_STORAGE_MODULE` is a compile error.
- **The inline variant leaves the dynamic-row load to the host.** Grass's per-instance record is one value, its alpha
  cutoff, which comes from the sample. Hair still implements all three storage hooks (`hairProgramHost.hlsli` is the hair
  session's; it can move to the inline variant in a hair-session commit).
- **The prefix table's order changed.** `MaterialsShaders/` now registers after the other modules' prefixes, inside the
  module call. The shader store's key covers the table, so every shader re-keyed once (a cold preprocess).
