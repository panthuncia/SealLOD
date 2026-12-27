# Streaming ClusterLOD meshes out, and compacting what is left

> Superseded in part: [clod-unified-parts-plan.md](clod-unified-parts-plan.md) replaces the store retirement and table compaction (stages 2,
> 5 and 6). Its section 7 says what happens to each stage here.

> See also [clod-self-contained-pages.md](clod-self-contained-pages.md): what packing the hierarchy into pages would change here, which
> stages should wait for that decision, and two corrections to this plan from real cache data.

Status: design, 2026-12-27. Nothing here is built. It answers row D287 in `material/Materials_Cutover.md`. Every claim about
existing code was read in the code; what was not checked is marked *unverified*. No growth has been measured yet, so stage 0
measures it.

Path short forms: **CLOD** = `Plugins/ClusterLOD`, **Store** = `CLOD/src/Runtime/VirtualGeometry/GeometryStorage/CLodGeometryStore.cpp`,
**Streaming** = `CLOD/src/Runtime/VirtualGeometry/Streaming`, **RT** = `CLOD/src/Runtime/VirtualGeometry/RayTracing`,
**MS** = `ORGModuleServices`, **ORG** = `OpenRenderGraph`, **CS** = the local Community Shaders fork (read at 51c800c9f).

## 1. Summary

1. **There are two missing pieces, not one.** The store cannot give a mesh back. And nothing would ask it to: the asset
   libraries, the template map and the static templates all hold their meshes for the life of the process.
2. **Page data is mostly fine already.** Streaming pages are evicted and reused. What leaks is everything per mesh around them:
   table rows, index space, CPU streaming state, template rows, and the pinned pages of each mesh's coarsest groups.
3. **The pinned pages are probably the largest part, and the cheapest to fix.** The last SARP benchmark log on disk
   (2026-12-23) allocated 126 pinned slabs (504 MiB) against 10 general ones (640 MiB). The pinned pool has no cap, and a static
   template never lets go of its pinned pages. That is one load of one place, not growth, but every new place adds to it. Fixing that needs no retire protocol, because dynamic instances already do it.
4. **The first hard failure is index space, not memory.** The page map is limited to 2^20 entries because voxel clusters pack
   the slot in 20 bits. When it is full, `RegisterMesh` refuses the mesh and it is not drawn.
5. **Retiring is a handshake with the streaming worker**: stop using the mesh, make its groups non-resident, wait for reads and
   frames, then free the ranges. The existing page retirement does the same thing on a smaller scale.
6. **Compaction is mostly not needed, and ORG's mover is not the tool for the tables.** The tables hold global indices, so moving
   a mesh means rewriting its rows, not copying bytes. Free lists should be enough at first. Trim the tail and shrink the
   backings; move meshes only if measurements show the tail is held up.
7. **ORG's tools fit page slabs better**, but there it is cheaper to empty a slab and release it than to move it.

## 2. What CLod holds per mesh

### 2.1 GPU tables

The store's constructor makes fourteen `DynamicBuffer` tables (Store:125-206). `CLodMeshTableBytes::Add` (Store:101) counts a mesh's bytes
in them. All but the page map are published as immutable versions (`PublishedTables()`, Store:208), so an old frame keeps reading the
version it was given. **The page map is changed in place**, so its ranges need a real wait before reuse.

| Memory | Row size | Allocated by | Named by |
|---|---|---|---|
| Mesh metadata | 144 B per mesh | `RegisterMesh` | template rows, group `firstGroupVertex`, page-map owner fields, RT group lookup |
| Level infos | 16 B per level | `RegisterMesh` | metadata |
| Groups | 80 B | `RegisterMesh` | segments, nodes, parent and branch ids, streaming, RT, virtual shadows |
| Segments | 16 B | `RegisterMesh` | groups |
| Nodes | 64 B | `RegisterMesh` | metadata root, other nodes, **the assembly instances of other meshes** (`targetRootNode`) |
| Node skinning infos, bone indices | 8 B, 4 B | `RegisterMesh` | nodes |
| Assembly transforms, instances, remaps, remap indices, material bases | 48, 16, 16, 4, 4 B | `RegisterMesh` | metadata, nodes |
| Group page map | 16 B per page reference | `RegisterMesh`; written by streaming | groups, segments, packed voxel clusters |
| Mesh templates | 36 B per template | `CreateStaticTemplates`, `AddTemplateRow` | draw records, host side tables |
| Per-mesh rows (`PerMeshCB`), material palettes | host rows | BR `MeshManager` | templates, shading |

Index limits (`CLodGpuTypes.h:163-167`): 2^21 groups, 2^29 nodes, 2^20 page-map entries. At those limits the group table is 160 MiB
and the page map 16 MiB. The tables are therefore moderate in bytes, but the page map's limit is reachable. Each published table
also keeps a CPU image and several backings (up to twice the frames in flight plus two per size class), so a byte of table costs
several bytes in all.

### 2.2 Page pool

`CLodPagePool.h` has seven page sizes, 4 to 256 KiB.

| Memory | Size | Given back today? |
|---|---|---|
| General slabs | 16 MiB each, at most 2.25 GiB (`ORGCLOD_PAGE_POOL_MIB` changes it); one per page size, 4 to 256 KiB, at the start | Pages: yes, by eviction. Slabs: never; a drained slab can only change page size (`ConvertGeneralSlab`) |
| Pinned slabs | 4 MiB each, one page size per slab, **no cap** | Pages: only when no active template or instance uses the mesh. Slabs: never |
| Page table | one entry per page | Never shrinks |

A slab's descriptor index is stored in page-map entries, visible clusters and CLAS hit information. Ray tracing keeps a table of
slab addresses and assumes "slabs are only ever added" (RT `CLodRayTracingSystem.cpp:896`).

### 2.3 CPU state

| Memory | Where | Size |
|---|---|---|
| `RegisteredMesh` and `CLodSharedStreamingState` | `m_registeredMeshes`, keyed by asset id, never erased | copies of groups, segments, page references, locators, chunk hints and a page-map copy; child lists as one vector per parent |
| Mapped cache file | `mappedContainerLease` in that state | address space and a handle |
| Per-group streaming arrays | Streaming; sized to a power-of-two group capacity from 2^17 | roughly 200 B per group index (counted from the members, not measured) |
| Streaming maps by group or page key | `m_groupOwnedPages`, `m_groupOwnedMeshPageKeys`, `m_groupCommittedPageMaps`, `m_errorOverriddenGroups`, `m_unloadableGroups`, `m_groupLoadFailures` and others | per resident or failed group |
| Table images for the journal | `DynamicBuffer` | as large as each table's capacity |

### 2.4 Ray tracing (`RT/CLodRayTracingSystem.*`, `CLOD/shaders/include/clodRayTracingCache.hlsli`)

| Memory | Keyed by | On a mesh that leaves |
|---|---|---|
| CLAS group state, 16 B per group index (32 MiB at the limit) | group index | Entry stays until pool pressure evicts it |
| CLAS pages (about 1.9 GiB in that run, with the transient arenas) | group, plus a signature of the group's page placements | Same |
| BLAS cache, 256 MiB | selected clusters, plus CLAS addresses and build frame | Ages out; refuses entries whose CLAS changed |
| Opacity micromaps: GPU table, `m_ommKnown`, `m_ommRetries`, open files | group index plus material identity | Kept; `m_ommKnown` also remembers "this group has none" permanently |

These pools have a fixed size and recycle themselves, so they do not leak. **Their risk is reuse of a group index**; see section 6.

### 2.5 Other holders

- **Reads in flight** hold the streaming state (`shared_ptr<CLodMeshDiskSource>`), so a file stays open. But completion looks up its
  target again *by group index* (`PrepareCompletedResult`, `CLodDiskStreaming.cpp:781`).
- **Virtual shadows** keep per-group dependency buckets and residency generations in the streaming system.
- **Frames in flight** hold published table versions, visible clusters and draw records.
- **GPU feedback** (residency requests, used groups) returns through a ring of three readbacks, so group indices arrive late.
- **BR host maps**: `m_materialPaletteRows`, `m_windTypeSkeletons` (keyed by a raw `Skeleton*`) and `BrMeshStreams.cpp`'s
  `registry.templates` are never erased.

### 2.6 Who keeps the mesh itself alive

| Holder | Lifetime today |
|---|---|
| SARP `AssetBridge::_records` | Process. Nothing erases a published record |
| BR `ImportedAssetLibrary::_entries` | Library. Its comment promises that parts stay valid that long, and `IStaticAssetSource::TryGetReadyParts` returns a raw pointer to them |
| Coordinator `templateRefs` (`StaticImportCoordinatorState.h:152`) | Only grows; copied to workers as an immutable snapshot; each `StaticMeshTemplateRef` holds a mesh and a material |
| `DrainTemplateRequests` side effects | Raster buckets, material usages and displacement rows taken for a template are not released after success |
| Published variant artifacts, frame snapshots | Until replaced |
| `Mesh::m_portalParts` | As long as the root mesh |

When a cell leaves, `ProcessStaticRetirementApplyForWorker` and `ProcessStaticRetirementCommitForWorker` (`StaticImportRuntime.cpp`)
free its objects and draw records. Templates, meshes and materials stay. This is the place to attach the signal.

## 3. Ownership and the signal

### 3.1 Use counts, not `shared_ptr` counts

A mesh pointer is held by maps, snapshots and artifacts that do not mean "in use". Waiting for the last pointer would never end, or
would end on whichever thread dropped it. Count uses explicitly instead.

- **`StaticTemplateLease`** (new, BR): a small shared object; its destructor posts the template index to a queue. The holders are
  published group ownership (`StaticGraphGroupOwnership`), the group being built, and dynamic users of the row. The map
  `templateRefs` holds the template *without* a lease.
- **Store counts**, all under `AuthoringMutex()`: `activeInstanceCount` as today, a new `templateCount`, and a new
  `rootCount` on a portal part.

A count is raised when a group is admitted, not when it is drawn, so a template cannot leave between those points. The count is
lowered in `ProcessStaticRetirementCommitForWorker`, after the publication without the group is acknowledged.

### 3.2 Three states

| State | Holds | Return cost |
|---|---|---|
| **Active** | everything | none |
| **Idle** | all table rows and CPU state; no pinned pages; its other pages may be evicted | coarsest groups must be read again unless still cached |
| **Retired** | nothing | import from the CLod cache, registration, streaming |

*Idle* is what a dynamic mesh already becomes when its last instance goes (`UntrackInstance`, Store:571, sends `ActiveRangeRemoved`).
Static templates never do so, because `CreateStaticTemplates` (Store:434) raises the count and nothing lowers it.

**A mesh returning from Idle can be drawn before its coarsest groups are back.** Loading already has this state, so it is not new,
but a visible gap would be worse here. The rule is therefore:

- A group is admitted when its template is active again and its coarsest groups are resident. The admission path must gain this
  wait for returning templates (*unverified* whether the first-load path can be reused unchanged).
- A grace period keeps short round trips from reaching Idle at all.

### 3.3 A budgeted cache of unused meshes

- **Active to Idle:** after 10 s without a user, or at once under memory pressure.
- **Idle to Retired:** least recently used first, only while a budget is exceeded. Budgets: idle table and CPU bytes (start at
  128 MiB) and index space (start above 60% of any limit, stop below 50%).
- At most a fixed number of retirements run at once (start with 64 meshes), which bounds the work per streaming update.

With no pressure nothing is retired, so walking back and forth across a cell border costs nothing. The numbers are starting points
for stage 0's measurements to correct.

### 3.4 Returning after retirement

`RegisterMesh` releases the asset's CPU hierarchy, and `CheckMesh` refuses the same asset again (`AlreadyUploaded`, Store:243).
So a returning mesh needs a **new** `CLodMeshAsset`, with a new `Id()`, read from the CLod cache. Keep that rule: asset ids are never
reused, which makes them good keys for "is this still the same mesh".

The asset library therefore needs a way to drop a record and load it again:

- Add `IStaticAssetSource::ReleaseAsset(assetKey)`. After it, `TryGetReadyParts` returns null and
  `QueueOrPollRenderableAsset` starts a load.
- `TryGetReadyParts` must return `shared_ptr<const std::vector<RenderableAssetPart>>`, or a caller could hold a pointer into a
  dropped record. This is an interface change in BR and SARP together.
- Meshes shared by several records (material variants, merged regions) are retired only when no record and no template uses them.

## 4. The retire protocol

New domain event kinds beside `ActiveRangeAdded` and the others: `RangeRetiring` (store to streaming), and a reply queue
`TakeRetiredRanges()` (streaming to store). The mesh gets `RegistrationState { Live, Retiring }`.

| Step | Thread | Action | Waits for |
|---|---|---|---|
| 1. Unused | any | Lease count reaches zero, grace passes, the budget selects the mesh | geometry and draw publication without its draws, acknowledged (`AcknowledgePublishedBufferState`) |
| 2. Close | store, `AuthoringMutex` | Check the counts again; mark `Retiring`; tombstone it in the asset map; free its template rows after the frame wait; send `RangeRetiring` | |
| 3. Cancel | streaming worker | Clear active and pinned bits (existing `ActiveRangeRemoved` code), drop queued requests, refuse new ones for the range | |
| 4. Empty | streaming worker | `ForceGroupNonResident(..., clearPageMapEntries = true)` for each group; release pages through `RetirePhysicalPage` | |
| 5. Drain | streaming worker, over updates | Nothing left in the range | reads (`IsGroupReadInFlight`, `IsGroupQueued`), uploads, micromap loads, the batch with the non-resident bits, retired pages, `m_streamingReadbackRingSize + 2` ticks |
| 6. Forget | streaming worker, RT owner | Purge every map in 2.3 for the range; restore array defaults; drop micromap entries; remove shadow dependency buckets | |
| 7. Reply | streaming worker | Post `RangeRetired{ asset id, generation, submission point }` | frames up to that point complete |
| 8. Free | store, `AuthoringMutex` | `CLodGroupRangeIndex::Remove`, free all views, erase `RegisteredMesh`, close the file lease | |

**Why this order is safe**

- After step 1 no new frame can draw the mesh. Older frames read older table versions, plus the page map and bits in place, which
  is why step 7 waits for frames and not only for uploads.
- Between steps 2 and 8 the range is owned by the retirement. It cannot be allocated, so late feedback finds a retiring mesh and is
  dropped. `TryQueuePendingLoadRequest` (`CLodStreamingAdmission.cpp:62`) does not check that a group is active; it must.
- The non-resident bits of a free range stay **set**. New meshes rely on that: a mesh can be drawn before its event is handled.
- Lock order stays `AuthoringMutex`, then `m_clodResidencyMutex`. The worker posts a reply and does not call into the store.

**If the mesh is wanted again**

- Before step 2: raise the count; nothing was lost.
- From step 2 on: do not reverse. The new request loads a new asset; both may exist briefly. Reversing a half-emptied mesh would
  need a second protocol and saves only a rare reload.

**Failures.** A read that never completes blocks only its own range. Log a mesh that stays in *Retiring* longer than 10 s, with the
condition it waits for. On shutdown or `FullReset` all retirements complete at once, after the device is idle.

**Where the pattern exists.** `RetirePhysicalPage`, `DrainRetiredPhysicalPages` and `IsPhysicalPageRetired`
(`CLodStreamingPageResidency.cpp:505-690`) already wait for ticks and for the fence that carried the non-resident bits.
`ObjectManager` defers draw-record ranges by frame in the same way (`deferBufferRangeRetirement`).

## 5. Shared parts

- A merged root's portal instances hold the part's global node index (`targetRootNode`). Parts may not have portals of their own, so
  sharing is one level deep and cannot form a cycle.
- Registering a root raises `rootCount` on each distinct part. Step 8 of the root lowers it. **A part can retire only when
  `rootCount`, `templateCount` and `activeInstanceCount` are all zero**, so always after its roots.
- An active root keeps its parts active. Static templates raise the parts' counts today; a leaving static template must lower
  them. `UntrackInstance` does not touch parts, so check whether dynamic instances of merged roots exist and make both paths call one
  helper.
- Idle roots do not keep parts active, but they do keep them registered. Budget accounting charges a part to itself, and the cache
  must retire an idle root before it can reclaim that root's parts.
- Pages are owned per mesh range, not shared between meshes, so they need no rule. Material palettes are shared by content and need
  a count, as do displacement rows and raster buckets.

## 6. Reusing rows and indices

| Reused thing | Who may still name the old one | Protection |
|---|---|---|
| Group index | late feedback | step 5's readback wait, and the retiring check |
| Group index | disk completion, looked up by index | step 5; **also** put the asset id in the request and compare it in `PrepareCompletedResult` |
| Group index | CLAS group state | see below |
| Group index | micromap entries and `m_ommKnown` | explicit release for the range (new `ForgetGroups(first, count)`) |
| Groups base | page keys from `MakeCLodMeshPageKey(groupsBase, page)` | purged in step 6; assert that none remains |
| Page-map slot | voxel clusters in frames in flight | step 7's frame wait |
| Template row | draw records in frames in flight, `BrMeshStreams` map | wait for frames, erase the host entry; today `ReleaseTemplateRow` frees at once |
| Metadata row | page-map owner fields, RT per-mesh arrays | page map cleared in step 4; RT arrays are rebuilt each frame |

**The CLAS case is a real fault once ranges are reused.** A cached CLAS is accepted when the group's page placements (slab and
offset) match. If a new mesh gets the same group index and its pages land in the same places, the old geometry is accepted as
current. The owner is not part of the test. Mix the low bits of the mesh identity from the metadata row into the signature. That
covers it without clearing GPU state, and the old entries then age out. BLAS entries follow, because their validity covers CLAS
addresses and build frames.

**Generations.** The asset id serves on the CPU. On the GPU no generation field is needed in clusters or requests, because step 5
and step 7 wait out every reader. In debug builds, keep a per-group 8-bit generation in the streaming arrays and check it on every
completion and feedback entry.

I found no buffer outside ray tracing and shadow dependencies that keeps group or cluster ids from one frame to the next. Occlusion
replay appears to stay within one frame. *Confirm this in stage 2* by listing persistent CLod resources.

**Freeing template rows.** `CreateStaticTemplates` allocates a whole batch with `AddDataRange`, and `DynamicBuffer::DeallocateRange`
needs the exact offset and size of an allocation. Allocate rows one by one, or let `DeallocateRange` split a block.

## 7. Compaction

### 7.1 What needs it

| Pool | Fragmentation | Action |
|---|---|---|
| Pages in general slabs | None within a page size | None. To free a slab: evict its pages (`AdvanceSlabRebalance`), then release it |
| Pinned slabs | Real: one live 16 KiB page holds 4 MiB | Reload the page elsewhere, then release the slab (7.3) |
| Variable-length tables | Possible: meshes differ in size | Coalescing free list; trim; move only if measured (7.4) |
| One-row tables | None that matters | Free rows are reused |
| CLAS, BLAS, micromap pools | Handled inside | None; they hold device addresses and cannot move |
| Per-group CPU arrays | Follow the group table | Shrink with it |

### 7.2 What ORG offers, and how the CS fork uses it

| Tool | What it does | Use in CS |
|---|---|---|
| `RangePool` | Objects in 16 MiB pages; a worker empties pages with many holes; moves are switched in at `CommitRelocations`; `ReadMoves` reports them; old bytes are reused after the GPU has passed | One pool for the engine's static vertex and index buffers: `RenderGraphRuntime.cpp:594-607`. Followers: `GpuResources.cpp:290-335`, `GeometryHistory.cpp:100-150` |
| `Mover` with `relocation::Service` | Moves whole resources between allocator blocks, in batches of at most 64 moves or 32 MiB; `DrainPlan` picks the blocks | Textures, and only under memory pressure: `RenderGraphRuntimeFrame.cpp:150-240`. Buffers are excluded because address holders cannot follow in time |
| `Hold`, `ReleaseHold`, `HandOut` | Keep a resource in place while someone outside the graph uses it | `NativeDeviceInterop.cpp:59` |
| `BlockCensus`, `AllocatorBudget`, `ReleaseEmptyBlocks` | Say how full blocks and the budget are | `Vram/VramLedger.cpp`, `Vram/Target.h` |

Two lessons from CS apply here. Dependents key on the *contents* of a range and not on its address, so its BLAS survives a move
(`RayStructures.cpp:66-160`). And copies are cheap: its notes give 15.4 MB in 0.062 ms and 162.6 MB in 0.619 ms on the graphics queue
(`relocation-design.md:96-106`).

BR already commits relocations each frame (`GraphHost::SealSubmitted`), but nothing in BR, CLod or SARP uses these tools yet.

**Why `RangePool` does not fit the tables.** Its pages are separate buffers and each object gets its own view. CLod's tables are one
index space in one structured buffer, and the rows contain global indices. A byte copy would leave every index wrong.

**Where ORG's mover does help.** CLod's published backings and slabs are committed or block-sized buffers. Letting `Mover` move them
gains little, since freeing them returns whole allocations. Its value is for the renderer's other resources, and that is separate
work.

### 7.3 Slabs

**General slabs.** Add `PagePool::ReleaseSlab(index)`. Choose the slab with the fewest recently used pages, drain it with the
existing rebalance code (at most 256 evictions per update), and wait for its pages to retire. Then:

1. Mark the slab index free and keep its page ids for the next slab. Page ids and slab order must stay stable.
2. Remove the buffer from the slab `ResourceGroup`; the graph rebuilds what binds it.
3. Hold buffer and descriptor until frames in flight pass. Only then may the descriptor index be reused.
4. Tell ray tracing: replace the "known slabs" counter by a per-slab version, and write a slab address only while no frame reads
   that entry. CLAS built from the old slab contain their own geometry, and the signature forces a rebuild for new placements.

**Pinned slabs.** A pinned page cannot be evicted while its mesh is active. To empty a slab, read the page from disk into a page in
another slab, then commit the new placement as an ordinary residency commit and retire the old page. This is "load again, then
swap", reuses the upload path and needs no GPU copy. Limit it to 8 MiB per update, and only for slabs less than 25% used.

### 7.4 Tables

Do these in order and stop when the numbers are good:

1. **Reuse.** `DynamicBuffer` picks the best fit and joins neighbouring free blocks. A streamed world keeps loading meshes of similar
   sizes, so I expect this to hold the high-water mark near the peak live size. Stage 0 and the model test decide.
2. **Trim.** When the last block of a table is free, lower the element count; let the published backing shrink with
   `ShrinkPolicy::WhenBelow` (exists in `ElasticCapacity.h`, unused here; the default is `Never`). `BufferJournal` must learn to
   lower its extent, because today only a commit can and appends take the maximum.
3. **Evacuate the tail.** Only if a few live meshes at the end hold a mostly empty table. Pick meshes above a cut line and re-register
   each at a lower range.

**What a move costs.** It rewrites every rebased index of the mesh: groups, segments, nodes, page references, bone remaps, and the
`targetRootNode` of every root that uses it. It changes the group base, so all streaming state must follow. The simplest correct move
is *retire the mesh and load it again*, choosing one that is Idle. For an active mesh: register a second copy, bring its coarsest
groups in, change the template rows in one publication, and retire the first copy. That needs no new patching code, and the cost is
one mesh's reload: table bytes plus its coarsest pages. Budget it at 4 meshes per second.

Because the tables are versioned, all rows of a move appear in one cut under `AuthoringMutex()` (`PublishDesiredBufferState`,
`MeshManager.cpp:845`), so no frame sees half of it.

**Rejected: mesh-relative indices.** Bases added in the shader would make moves cheap, but every node and group visit would pay for
an extra lookup, in the hottest loops of culling, to serve a rare event.

## 8. Memory pressure

React to three measures: free index space, the unused-mesh budget, and the video memory budget (`memory::AllocatorBudget`).
In order of visible cost:

1. Move unused meshes to Idle now, without the grace period.
2. Retire idle meshes, oldest first.
3. Release empty slabs, then drain and release the coldest general slabs.
4. Lower the general slab cap for a while. This coarsens distant detail through the existing eviction.
5. If a new mesh still does not fit, **queue it** until a retirement finishes instead of refusing it. `CanAllocate` (Store) already
   answers the question; the refusal should report whether space is coming. If nothing can be retired, refuse it as today and say so
   once.

Use separate start and stop levels at every step, or streaming and releasing will chase each other. After releasing a slab, wait at
least 10 s before adding one, unless the visible groups do not fit.

## 9. Backends

- **D3D12 and Vulkan share the protocol**: waits are submission points of ORG, not backend fences.
- **Slab release** is the only stage with a real difference. D3D12 returns a 64 MiB buffer's memory when the resource goes; Vulkan
  returns it when the allocator frees the block. Check both with `BlockCensus`. Descriptor reuse waits for frames on both.
- **Mapped cache files**: closing a lease allows the cache file to be replaced on Windows, a side benefit.
- **DirectStorage** (D3D12) uploads finish outside the graph. Step 5 must include pending DirectStorage uploads
  (`m_clodPendingDirectStorageUploads`), which carry only a pipeline-wide generation.
- **Ray tracing on Vulkan** compiles, but per `docs/clod_raytracing.md` in SARP it has only run on D3D12. Test the CLAS signature
  there on D3D12, and by shader compile on Vulkan.

## 10. What has to be added to ORG and its services

| Addition | Where | Needed by |
|---|---|---|
| A retire list for sub-ranges: `Retire(range, point)` on `RetirementClock`, released in order | MS | stage 1 |
| `DynamicBuffer`: partial frees, a report (live, high water, largest hole, holes), `TrimTail()` | MS | stages 0, 1, 5 |
| `BufferJournal`: lower the extent; publication accepts a `ShrinkPolicy` per table | MS | stage 5 |
| Removing a member from a `ResourceGroup` while frames are in flight, with a test (*unverified* whether complete today) | ORG | stage 4 |
| A memory pressure signal with start and stop levels, taken from the idea of CS's `Vram::Target().Over()` | ORG | stage 4 |
| More than one `RangePool` per process (`RangePool::Active()` allows one) | ORG | not needed by this plan |
| An allocator for index ranges with a planner that picks what to evacuate, like `PagesToEmpty` | MS | stage 6 only |

## 11. Testing and measuring

**CPU model tests** (`CLOD/tests/Regression`, beside `pclod_streaming_random.cpp` and `clodrt_streaming_tests.cpp`):

- *Random churn.* Register, activate, idle, retire and re-register random meshes with shared parts, with random delays in reads,
  fences and feedback. A simple model checks after each step: no two live ranges overlap; every index in a live row points into its
  own mesh or a registered part; a free range has non-resident bits set, an empty page map and no entry in any streaming map.
- *Return to start.* After everything retires, all tables, maps and page counts equal the starting values.
- *Directed cases.* A completion after retirement; feedback for a retired range; wanted again before and after step 2; root and part
  retired together; index space full with a retirement pending; shutdown in the middle.
- *Fragmentation.* A trace of mesh sizes from stage 0 replayed against `DynamicBuffer`, reporting high water over live size. ORG's
  `MoverBenchmark` already replays traces and is a model for this.

**GPU tests**, small and bounded, on both backends where they apply:

- Reuse a group range with the same page placements and different geometry; the CLAS must be rebuilt (D3D12).
- Reuse a page-map range and draw the new mesh; compare with a fresh store.
- Release a slab and add another; draw from the new one.

**Demo churn scenario** (`Scripting/Scenarios/streaming/churn.cs`). It loads models in a loop, moves the camera between two places,
destroys entities and loads again, at least 20 rounds inside 60 s. It checks that memory after round 20 is within 5% of round 5 and
that the image at a fixed camera equals the first round's. Two gaps to close first: the scripting API caches loads by path and has no
unload, so it needs `Scene.Unload(path)`; and the store's figures must be readable through a command.

**SARP.** One scripted walk between two distant places and back, after stage 3. Unit tests do not exercise static streaming.

**Figures to record** (telemetry, one block per second):

| Group | Figures |
|---|---|
| Tables | live, high-water and backing bytes; largest hole; share of each index limit |
| Pages | general and pinned slabs; live pinned bytes; slabs released |
| Meshes | active, idle, retiring, retired; CPU bytes of streaming state |
| Behaviour | retire time (median and worst) and the step it waited in; returns from Idle; reloads within 60 s of retirement |
| Cost | time under `AuthoringMutex`, streaming update time, frame time at the 99th percentile |

## 12. Stages

Each leaves the tree working and is useful alone. Size: S = up to about 300 lines with tests, M = 300 to 1000, L = more.

| Stage | Content | Main files | Size | Risk |
|---|---|---|---|---|
| **0. Measure** | Figures from section 11; a benchmark that visits several distant places; record growth and a size trace | Store, `CLodPagePool`, `DynamicBuffer`, telemetry | S | Low |
| **1. Idle static templates** | Template leases; lower the counts when groups retire; grace period; free template rows after frames; return waits for coarsest groups; pinned pages are reused | `StaticImportRuntime.cpp`, coordinator, `MeshManager`, Store:434 | M | Medium: a lost count unpins a mesh that is drawn, which shows as missing geometry |
| **2. Retire in the store** | Section 4, part counts, asset id on reads, request check, CLAS signature, micromap release, random model test. Called only by tests and the demo | Store, Streaming, `CLodDiskStreaming`, RT, `clodRayTracingCache.hlsli` | L | High: races. The model test must come first |
| **3. Retire from the hosts** | `ReleaseAsset`, `shared_ptr` parts, drop entries from `templateRefs`, release buckets, material uses, palettes and displacement rows; the budgeted cache; queue instead of refuse; churn scenario | `StaticAssetSource.h`, `ImportedAssetLibrary`, SARP `AssetBridge`, `StaticImportStreamingPump.cpp` | L | Medium: many holders, two repositories |
| **4. Give slabs back** | Release general slabs; empty pinned slabs; pressure signal | `CLodPagePool`, `CLodStreamingPageResidency.cpp`, RT, ORG | M | Medium: stale slab descriptors |
| **5. Shrink tables** | Trim, journal extent, shrink policy | MS `DynamicBuffer`, `BufferJournal`, `MeshManager.cpp:845` | M | Low to medium |
| **6. Evacuate the tail** | Section 7.4 point 3. **Only if** high water stays above 1.5 times live size after stage 5 | Store, `MeshManager` | M | Medium |

Order: 0, 1, 2, 3. Stages 4 and 5 are independent of each other; 4 can follow 1. D287 can be closed after stage 3, because growth is
then bounded; stages 4 and 5 lower the bound after a peak.

**Contact with other work.** The static arrivals and departures work (D281) uses the same retirement points as stage 1: a departure
must invalidate its shadow pages before the template goes idle. The displacement bounds work changes the template row and its writers,
which stage 1 also touches. Material rebinding changes which templates exist; it should take and drop leases like any other user.

## 13. Decisions for the owner

| # | Question | Recommendation |
|---|---|---|
| 1 | Keep unused meshes until a budget is exceeded, or retire them after a fixed time? | **Budget**, with the 10 s grace only for pinned pages. No reloads while there is room |
| 2 | How large may the unused cache be? | **128 MiB of tables and CPU state, and 60% of any index limit**; revise after stage 0 |
| 3 | May a mesh that returns appear late rather than with a gap? | **Yes, wait for its coarsest groups.** The alternative keeps every coarsest page pinned, which is today's growth |
| 4 | May the asset libraries drop records, changing `IStaticAssetSource`? | **Yes.** Without it no mesh is ever unused. It touches BR and SARP in one step |
| 5 | Compact the tables, or only reuse, trim and shrink? | **Only reuse, trim and shrink**; stage 6 waits for evidence |
| 6 | Give page slabs back to the system? | **Yes, under memory pressure only**, so that normal play does not reallocate 64 MiB blocks |
| 7 | Widen the page-map index beyond 2^20? | **Not now.** It costs bits in the packed voxel cluster. Reconsider if one view alone passes 75% |
| 8 | New mesh does not fit: queue it, or refuse it as today? | **Queue** while a retirement can free space, else refuse |
