# GPU memory on demand

A design, 2026-12-29. The owner accepted it the same day, with the order and the two rules under [Owner's decisions](#owners-decisions). What is built, with results, is in sections [11](#11-part-a-results) to [14](#14-part-d-results). It answers one question: how do our large GPU buffers take video memory only when they need it and give it
back, with one system and not one copy of the code per buffer?

## Summary

Most large buffers are made at their limit when the renderer starts. In Skyrim the ray tracing cluster cache holds 1,867 MiB and uses 675 at rest. The
culling queues have room for 4 million clusters and see 375 thousand. The page pool grows and never shrinks.

**Most of the reusable system already exists, and BasicRenderer does not use it.** ORGModuleServices has growth and shrink rules, one budget target and a trim
of empty heaps. OpenRenderGraph (ORG) can move small resources out of nearly empty heaps, place a frame's working buffers over each other, and build a
resized graph on another thread. So the design adds four small pieces and moves clients onto what is there:

1. **`SlabBuffer`** (ORG, over new reserved buffers in BasicRHI): one buffer with its limit as address space. Memory is attached and taken away slab by
   slab. For caches: the CLAS and BLAS caches, micromaps, the page pool.
2. **`SlabDrain`** (ORGModuleServices): picks the slab to empty and follows it until nothing is left in it.
3. **`MeasuredCapacity`** (ORGModuleServices): sizes a one-frame working buffer from what the GPU asked for.
4. **`MemoryShares`** (ORGModuleServices): one list of who holds what, and who gives back first.

Tables that follow the scene use ORG's `VersionedBuffer`, which exists. Five copies of one resize state machine, about 1,600 lines, then go.

**Two findings change the plan as proposed.** First, working buffers already share memory: 3,058 MiB by name take 871. Only the frame's peak counts, and no
buffer may shrink until its overflow is safe. Today a full queue drops geometry, which is a hole. Second, unmapping empty page slabs frees little, because
few are empty: after moving around, 1,256 of 1,872 MiB hold pages nobody looks at. What matters is a rule for letting idle pages go.

**Expected, all estimates:** about 1.8 GiB less in raster and 1.3 GiB less when path tracing after the camera has moved, before stage 6 of the parts plan.
Idle pages can give several hundred MiB more after it.

**First step:** a small GPU test of reserved buffers, with a table that says which result decides what (section 9).

### Owner's decisions

2026-12-29. They override what follows where the two differ.

1. **Order.** Before stage 6 of the parts plan: steps 1, 2, 3, 4, 5 and 7 of section 9. After stage 6: steps 8 and 10. Later: step 6 (working buffers) and step 9 (one table class). Steps 11 and 12 stay where they are.
2. **Idle geometry stays 60 s when memory is plentiful.** Test it for the renderer we expect to have: raster and ray tracing will probably share **one culling phase without frustum culling**. Geometry behind the camera
   then counts as used, so turning around costs few rereads, and what goes idle is what is far away or hidden. Raster runs with frustum culling overstate both the idle memory and the cost of turning. So judge
   the age on views whose culling has no frustum, such as the path traced one, by moving and not only by turning. The estimate of 1,256 MiB idle in raster will shrink to nearer the path traced 701.
3. **No CPU work for every page.** Loops over all pages have caused CPU trouble in large scenes before. CPU work per tick follows what changed (pages that became idle, came back, loaded or left), not what is resident:
   - The GPU knows which pages were used. It keeps their age and reports only pages that cross a limit, as the aging pass of the CLAS cache does for its entries. No readback of a bit for every page that the CPU then walks.
   - Live and idle bytes of a slab are counters, changed when one of its pages changes. `SlabDrain` never scans pages, and choosing a slab looks at slabs only.
   - Two loops over all pages exist and go: `CLodStreamingSystem::LogPagePoolUse` (every `kPoolUseLogTicks`; step 3) and `RequestSlabRebalance` (at most every 8 ticks while a class wants a slab; step 7).
     The counters per slab that `SlabDrain` needs replace both.
   - A slab is drained in bounded pieces per tick. Every such step has a test or counter that shows its cost with ten times the pages and the same changes: it must stay flat.

Not answered yet: whether a frame that runs out of queue space may be drawn coarser (decision 1 of section 10). It matters only for step 6. The other decisions of section 10 stand as recommended.

How facts are marked: **[M]** measured, one launch a view, from [clod-memory.md](clod-memory.md) unless another source is named. **[R]** read in code or official
documentation. **[I]** inferred or estimated. Sizes are MiB. `CLod/` is short for `Plugins/ClusterLOD/`, `Services/` for `ORGModuleServices/include/ORGModuleServices/`.

## 1. Inventory

### What is held, by need

**A. Caches.** Contents live for many frames. The GPU keeps addresses into them.

| Resource | Held [M] | In use [M] | Written by; read by | Size set by | When full |
|---|---|---|---|---|---|
| Page pool | 1,792; 2,816 after moves | 479 raster, 1,143 path traced in the last second, plus 711 to 718 pinned | DirectStorage and copies; culling, raster, BLAS builds, shading | buffers of 256, 512, 1,024, 1,024 (`CLod/include/ORGClusterLOD/Runtime/CLodPagePool.h:64`) | evicts, then grows, then takes a slab from another class; a coarser parent is drawn |
| CLAS cache | 1,867 | 675 at rest; peak 998 raster, 1,182 path traced | GPU builds; BLAS builds, rays | a sixth of the budget, 768 to 2,048 (`CLodRayTracingSystem.cpp:413-415`) | evicts by age, else a one-frame arena, else no cluster that frame |
| BLAS cache | 251 to 256 | peak 20 raster, 49 path traced | GPU builds; TLAS, rays | `ORGCLOD_RT_BLAS_CACHE_MB`, split evenly over 17 size classes | not cached, built for the frame |
| Micromaps | 5 raster, 197 path traced | about 12 of 128 | GPU builds; rays | constants | no micromap |
| Shadow atlas, 2 layers (textures) | 512 at 4,096 pages; not made in Skyrim's traced view | not measured | shadow raster; lighting | page count setting, up to 16,384 pages | the shadow is marked incomplete and redone |

The atlas size is from a renderer log of 2026-12-28 ("VSM sizing"). By arithmetic, 16,384 pages are 2 GiB [I].

**B. Working buffers.** Contents last one frame. They are placed over each other already, so the sizes are not a sum.

| Resource | By name [M] | In use [M] | When full today [R] |
|---|---|---|---|
| Visible clusters and sorted copies, opaque | 550 | 67 thousand of 4 million; software raster 100 thousand | dropped without a word: **holes** |
| Visible clusters, ray tracing | 96 | 527 thousand of 4.2 million | dropped, counted: **holes in rays** |
| Traversal and cluster queues | 791 raster, 272 path traced | 375 thousand clusters, 142 thousand leaves of 4 million | dropped: **holes** (`computeCulling.hlsl:217,569,808,979,1144`) |
| Occlusion replay | 120 raster, 60 path traced | 33 thousand of 0.5 million, 104 thousand of 1.3 million | dropped: **holes** |
| Reyes queues, opaque | 611 | not logged | dropped, counted: **holes** (`reyesSplit.hlsl:674,823,858-865`) |
| Voxel raster work | 224 | 107 of 1 million | dropped, counted: **holes** |
| CLAS build arena and scratch | 92, 146 | at most 16,384 clusters a frame | waits a frame |
| BLAS scratch, TLAS scratch | 82 + 72, 160 + 72 | 164 and 240 thousand of 1 million; 134 and 217 thousand of 524 thousand | dropped, counted: **holes in rays** |
| Shadow raster lists | not made in Skyrim | | safe: marked and redone (`clodCullingConfig.hlsli:119-131`) |
| Terrain compression scratch | 217 (log, 2026-12-28) | | fixed work a frame |
| **All working memory of a frame** | 3,058 raster | | **takes 871 raster, 505 path traced** |

BLAS data (97 raster, 140 path traced) and TLAS (87) are kept from frame to frame, but have the same kind of limit.

**C. Tables that follow the scene.** Written by the CPU when something changes, read by most passes: CLod groups, nodes, segments and templates (95 to 170),
published object and transform tables (52 each), bone matrices (36), terrain weights (64), material surface records (2 x 55) and the record pool (64). Sizes other
than CLod's are from one renderer log. They grow by copying or by a new version. Most never shrink. None overflows.

**D. Textures under a budget.** Material texture windows (22 to 90 here) already grow and shrink. Terrain's atlases (about 255 with their tables) are fixed.

**E. Fixed.** CLAS tables (110), draw table and other ray tracing (76), surfaces, histories, reservoirs. Sized by resolution or constants.

**F. Host memory.** Readback and staging, 200 to 320. Staging grows and shrinks already.

**G. Heaps that stay after a peak.** Small resources sit in 64 MiB heaps (`BasicRHI/rhi_allocator_config.h:71`). Runs of one build had 25 to 36 of them, up to
about 700 MiB apart [M]. The runs with more had a large peak of texture windows while loading. Likely the heaps were never given back [I]: the allocator
frees only empty blocks, and one small resource keeps a block. About 237 MiB of the growth since stage 4 is inferred to be room in these heaps that the pool's
16 MiB slabs used to fill, before the pool got buffers of its own.

**Overflow is noticed in three ways.** Some counters keep counting past the capacity, so the wanted size is known (Reyes, voxels, ray tracing). The visible
cluster counter is cut to the capacity (`clodClusterCull.hlsli:782,895`), so the wanted size is lost. Queues that feed queues hide what the dropped entries would have added.

### Code that resizes today

This is the measure of reuse: what the new system must replace, not sit beside.

| Code | Lines | After this design |
|---|---|---|
| The same asynchronous resize state machine, five times: `ORGModuleServices/src/Buffers/DynamicBuffer.cpp:81-478,1229-1300`, `LazyDynamicStructuredBuffer.h:166-445,540+`, `DynamicStructuredBuffer.h:93-344,479+`, `Plugins/ProceduralWind/src/WindStructuredBuffer.h:103-354,489+`, `SortedUnsignedIntBuffer.cpp:119-200,450-527` | about 1,600 | gone: over `VersionedBuffer` |
| Page pool slabs and buffers, `CLodPagePool.h` and `.cpp` | 737 | loses buffer making, slab placing and the buffer sizes; keeps classes and page state |
| Slab taking between classes, `CLodStreamingPageResidency.cpp:1256-1345` | 90 | becomes `SlabDrain` |
| CLAS and BLAS pools made at their limit, `CLodRayTracingSystem.cpp:405-560` | part of 2,229 | limits stay, pools become `SlabBuffer`s; the even split of BLAS classes goes |
| `ProportionalBudgetAllocator.h` and Reyes sizing | 207 + 150 | gone: `MeasuredCapacity` per queue |
| `ResizeStructured`/`ResizeBytes` in ten pass files (raster buckets, shadow blocks, culling queues, order-independent transparency) | 13 calls | gone: declared with the graph. ORG has deprecated resizing a graph buffer in place |
| Material bins and records, `MaterialsModule.cpp:134-190` | small | keeps its versions, gains shrinking |

What exists and stays as it is [R]: `GrowthPolicy.h`, `ElasticCapacity.h` (growth, and shrinking after a quiet window), `Memory/BudgetTarget.h`, `Memory/BlockTrim.h`,
`BackingPool.h` (`RetirementClock`), all in `Services/`; `VersionedBuffer`, `RunReadback.h` and `Mover.h` in ORG. A search finds no use of the budget target, the block
trim or the mover in BasicRenderer, SARP or the plugins.

## 2. The abstraction

### Which piece for which need

| Need | Piece | State |
|---|---|---|
| A. Cache | `SlabBuffer` + `SlabDrain` | new |
| B. Working buffer | `MeasuredCapacity`, then a normal graph build | new, about 150 lines over `ElasticCapacity` [I] |
| C. Scene table | `VersionedBuffer` with `BackingShrink::Settled` | exists |
| D. Texture windows | the texture streaming policy, as a client of the budget | exists, one connection |
| G. Heaps | `BlockTrim` and `Mover` | exist, must be started |
| All | `MemoryShares` over `BudgetTarget` | new, about 200 lines [I] |

One class for all of them would be worse. A cache must keep addresses, a working buffer must not keep anything, a table must keep old versions. They share the
rules for growing, shrinking, waiting for the GPU and reporting, and those are shared code.

### Layers

```
BasicRHI             reserved buffer, map/unmap a run of tiles from one heap on a queue, capability query
OpenRenderGraph      SlabBuffer: address range, slab heaps, mapping, retirement, graph resource
ORGModuleServices    SlabDrain, MeasuredCapacity, MemoryShares (no GPU calls; testable alone)
CLod, Materials ...  what a slab holds, which entry is old, what happens on overflow
BasicRenderer/SARP   makes MemoryShares, sets limits, stores last session's sizes
```

### Sketches

These are the proposal. `SlabBuffer` and `SlabDrain` were built a little differently, with two more classes: see section 12.

```cpp
// OpenRenderGraph: Resources/Buffers/SlabBuffer.h
enum class SlabUse : uint8_t { Buffer, AccelerationStructure };   // never share a heap between the two

struct SlabBufferDesc {
    std::string name;
    uint64_t    limitBytes;       // address space only
    uint32_t    slabBytes;        // a multiple of 64 KiB; one heap each
    SlabUse     use;
    uint32_t    spareSlabs = 1;   // empty slabs kept, against mapping back and forth
    std::function<bool(uint64_t bytes)> mayTake;   // the host connects MemoryShares here; ORG does not know it
};

class SlabBuffer {
public:
    // One thread, the owner's. Neither call waits. A run is contiguous in addresses.
    std::optional<SlabRun> Acquire(uint32_t slabs);  // nullopt: at the limit, or mayTake said no
    void Release(SlabRun run);                       // "nobody will start reading it"; unmapped once every queue has passed

    std::span<const SlabRun> TakeReady();            // memory is attached: the owner may hand it out now
    std::span<const SlabRun> TakeFailed();           // no heap could be made: the owner's overflow answer applies

    const std::shared_ptr<Buffer>& Resource() const; // whole range: one descriptor, one address, one graph resource
    SlabFigures Figures() const;                     // limit, mapped, spare, retiring, failed
};
```

```cpp
// ORGModuleServices: Memory/SlabDrain.h. Which slab to empty, and is it empty yet? Knows no GPU objects.
class SlabDrain {
public:
    void SetLive(uint32_t slab, uint64_t liveBytes, uint64_t idleBytes);   // the owner's counts
    std::optional<uint32_t> Choose(uint64_t maxLoss) const;  // least lost in use; none above maxLoss
    void Close(uint32_t slab);                               // the owner hands out nothing there any more
    bool Empty(uint32_t slab) const;                         // closed and live == 0: the owner calls Release
    void Reopen(uint32_t slab);                              // demand came back first
};

// ORGModuleServices: Memory/MeasuredCapacity.h. A working buffer's size, from what the GPU asked for.
struct MeasuredCapacityDesc {
    std::string  name;
    uint64_t     floor, limit;                               // elements; limit is today's preset
    GrowthPolicy growth;                                     // default: Headroom(50 %, floor)
    ShrinkPolicy shrink;                                     // default: below 25 % for 10 s
    enum class Overflow { RedoLater, Coarser, Fallback, KeepLimit } overflow;  // no default: must be answered
};
class MeasuredCapacity {
public:
    void     Wanted(uint64_t elements, uint64_t frame);      // from a readback; may exceed the capacity
    void     Expect(uint64_t elements);                      // a cut, a new view, a load: grow before it is asked for
    bool     Changed();                                      // the owner asks for a graph build
    uint64_t Value() const;                                  // read once, when the graph is declared
};

// ORGModuleServices: Memory/MemoryShares.h
class IMemoryClient {
public:
    virtual MemoryClientFigures Figures() const = 0;         // limit, held, needed now, can give back per GiveBack level
    virtual void GiveBack(GiveBackLevel level, uint64_t bytes) = 0;   // starts it; Figures shows when it is done
};
class MemoryShares {
public:
    Registration Register(std::string name, IMemoryClient&);
    bool MayTake(uint64_t bytes, Need need);                 // asked before a heap is made
    void AtFrameEnd(uint64_t usage, uint64_t driverBudget);  // follows BudgetTarget, asks for bytes back in order
};
```

There is no resize call, no copy and no generic allocator inside a slab: each client already has its own, and they differ.

### Six clients

| Client | Uses | Says itself | Loses |
|---|---|---|---|
| CLAS cache (built) | `SlabPool` (acceleration structure, 16 MiB) | which clusters are old; the shader hands out its 8 KiB pages from open slabs only | the pool made at a sixth of the budget |
| BLAS cache (built) | the same, 1 MiB slabs; a class takes a slab, or a run of them, when it needs one | class of a BLAS | the even split over 17 classes |
| Page pool | 3 or 4 `SlabPool`s of up to 1 GiB with adjacent descriptors | page classes, idle rule | `AddBuffer`, `PlaceSlab`, the four buffer sizes, the rebalance drain |
| Reyes queues, culling queues | a `MeasuredCapacity` each | overflow answer | `ProportionalBudgetAllocator`, resize calls in the passes |
| Shadow raster lists | `MeasuredCapacity`, `RedoLater` | nothing new: the completion flag exists | resize calls in three passes |
| Material bins and records; wind, CLod and scene tables | `VersionedBuffer` / `ElasticCapacity` | wanted size | growth-only rules, the five state machines |

A later client is the shadow atlas. One shadow page is 128 x 128 texels of 4 bytes, which is exactly one 64 KiB tile, so a reserved **texture** could follow the
pages in use [I]. It needs a texture version of the RHI call. It is not in the first version, because no client before it needs that.

## 3. Backing

| | Reserved buffer | Several placed buffers behind a table | Recreate and copy | One buffer at the limit (today) |
|---|---|---|---|---|
| Shader cost | none expected; **test** | a table lookup cost culling about 5 %, 32 buffers 10 to 20 % (`clod-unified-parts-plan.md:506,547-549`) | none | none |
| Works with GPU addresses kept in GPU data | yes | yes, a buffer never moves | **no**, every kept address breaks | yes |
| Growing | make a heap, map it on a queue | make a buffer and a descriptor | old and new exist at once | no |
| Giving back | slab by slab | a whole buffer | at the next copy | no |
| ORG | one resource, never aliased | one resource per buffer; long resource lists cost submission time | `VersionedBuffer` does it | one resource |
| Fits | caches | caches, if the test fails | tables | nothing here |

Rules that shape the design [R]:

- **Tiles are 64 KiB. Mapping is a queue operation**, and one call may name many ranges ([UpdateTileMappings](https://learn.microsoft.com/windows/win32/api/d3d12/nf-d3d12-id3d12commandqueue-updatetilemappings)).
- **Unmapped tiles read zero and drop writes from tier 2 on** ([tiers](https://learn.microsoft.com/windows/win32/api/d3d12/ne-d3d12-d3d12_tiled_resources_tier)). This is a safety net only. Vulkan promises
  zeros only with `residencyNonResidentStrict`, and acceleration structures must not touch unbacked memory.
- **Acceleration structures** ([DXR, memory restrictions](https://microsoft.github.io/DirectX-Specs/d3d/Raytracing.html)): a tile must not be mapped into an acceleration structure buffer and another buffer at the
  same time, and mapping a tile in or out ends its contents. So their slabs use their own heaps, and **a CLAS cannot be moved by remapping**. It
  moves with the cluster move operation or is built again. Scratch memory must be outside these buffers.
- **Vulkan** ([sparse resources](https://docs.vulkan.org/spec/latest/chapters/sparsemem.html)): `vkQueueBindSparse` is ordered by semaphores and fences only. Ranges an acceleration structure is built into must be fully backed.
- **GPU-driven mapping** ([ExecuteTileMappings](https://microsoft.github.io/DirectX-Specs/d3d/D3D12ExecuteTileMappings.html)) exists for the newest tier. No client needs it.
- **BasicRHI has no reserved resources today**, on either backend.

**Mapping cost is the main unknown.** I found no official figures. Reports by others disagree: from 0.13 ms a call to hundreds of milliseconds for scattered tiles, and
about 1 ms for one contiguous range. They agree that cost follows the number of separate ranges. Therefore: **one heap per slab, one contiguous range per slab, never single tiles**,
from a worker thread, at most a few slabs a frame.

**DirectStorage** into a reserved buffer: I found no statement for or against it. The page pool depends on it, the CLAS cache does not. So the CLAS cache comes first.

**Descriptors:** one view over the whole range, made once. **Fences:** the owner gets a slab only after the mapping's fence has signalled on the CPU, so no other queue has
to wait. **Tools:** debug layer and PIX are part of the test. **Residency:** priority must be set on the slab heaps, not on the buffer [I].

### No heaps left behind

Moving a pool out of the shared 64 MiB heaps can leave those heaps standing, held by a few small resources each. The bytes then exist twice. Four rules prevent it:

1. **A slab's heap is its own.** It never comes from the shared heaps, and nothing else is placed in it. Freeing the slab always frees the memory.
2. **Clean the shared heaps first.** `BlockTrim` and `Mover` start in step 3, before any pool moves. The mover empties thin heaps, the trim frees them.
3. **Large or short-lived resources stay out of them.** Buffers of 16 MiB and more get memory of their own (`SetOwnMemory` exists), and texture windows get their own block pool
   (`SetMemoryGroup` exists for buffers), so that a loading peak does not mix with resources that live for hours.
4. **A step is judged by what the device holds**, not by the sum of its resources. `BlockTrim`'s figures give the room in shared heaps. A step that saves less on the device than by name has not passed.

**Fallback:** `SlabBuffer` hides the backing. On a device without tier 2 it maps the whole limit at once, which is today's behaviour. If reserved
buffers fail the test, the page pool keeps its four placed buffers, and the CLAS cache becomes several placed buffers. That costs shaders nothing, because CLAS are found by address.

## 4. Working buffers

### Sizes come from the shared peak

Making one buffer smaller helps only if it is part of the peak. For path tracing the peak is most likely the ray tracing cull: queues 272, visible clusters 96, replay 60,
together 428 of the 430 in buffers [I]. For raster (748 in buffers) the log does not say which buffers form it. **So the first change is a log line from the frame
placement: the peak's step, and the buffers alive there.** After shrinking, the terrain scratch (217) and ray tracing scratch (up to 160) set the floor.

### Measuring

- A pass writes the **wanted** count, not the kept count. `RunReadback` already brings lists and counters back. The cut at `clodClusterCull.hlsli:782,895` needs a second counter.
- Counts arrive a few frames late. That is fine for sizing and never enough for correctness. A comment at `CLodRayTracingSystem.cpp:1779-1781` records what happened when
  dispatches were sized from an old count: clusters were dropped during a sudden load.
- Size = peak of the window + 50 %, rounded up, between floor and limit. The floors are generous: for visible clusters 512 thousand, 5 times what was seen. The last
  megabytes are not worth a risk.

### Growing without a stall

A size change is a **graph build**, which runs on its own thread and is attached at a frame boundary. The setting `clodVisibleClusterCapacity` does this today
(`RendererSettings.cpp:871`). In renderer logs of stage 5 a build takes 30 to 64 ms on its thread and about 0.01 ms on the host's, and the new size is in use 100 to 400 ms after it was asked for.
Nothing is copied, since contents last one frame. Several changes go into one build, at most one build a second unless something overflowed.

A pass must not hold a capacity. It reads `Value()` when it is declared, and all passes of the graph see the same number. That matters: software-rastered clusters fill
the visible list from the end, and patch numbers start at its capacity (`CLodVisKeySpace.cpp:15-23`). Shaders get capacities as root constants, so nothing is compiled again.

### The frame that overflows

The size is always late, so **every client must be safe when it is too small. A client without a safe answer keeps its limit as its size.**

| Answer | Who | How |
|---|---|---|
| Redo later | shadows | exists: the shadow is marked incomplete and drawn again |
| Coarser | visible clusters, culling queues, replay, ray tracing list | see below |
| Fallback | Reyes | a patch that finds no room is drawn as its undivided triangles |
| Keep the limit | everything until its answer is built and tested | today's behaviour |

**Coarser.** After the first culling phase and before anything is drawn, a small pass compares the wanted counts with the capacities. If they fit, which is nearly always, the indirect
arguments of a second cull are zero. If not, the lists are reset and the cull runs again with a larger error threshold, chosen from the overflow. The result is a few frames, until the new size is
attached, with coarser geometry and no holes. Page requests of that repeat are ignored, or streaming would evict fine pages. The next frame starts with the larger threshold, and goes back when the new buffers arrive.

This has two limits, and both need a test:

- **The second phase** draws what the first phase wrongly thought hidden. By then the first phase is on screen. Repeating at another level could draw
  a parent over its children. So phase one must leave room: it counts what it passes to the replay as if visible. Hidden *nodes* can still expand beyond that count. The margin covers them, and a
  counter reports if it ever does not.
- **Queues feeding queues** hide the full demand. The repeat therefore raises the threshold by a large step (4 times), and once more if needed. Beyond that, geometry is dropped as today at the limit.

I also considered letting full queues spill into one shared range. It needs a branch in every reader, and that range must be sized as well. A second try at coarser detail is simpler.

**Expected jumps** do not wait for an overflow: a new view, a camera cut and a loading screen call `Expect` with the last session's peak.

### Built: the lists of culling (2026-12-31)

`CLodListDemand.h`. Compute culling's lists of nodes, leaves and cluster runs have lengths of their own, per kind of view (camera, shadow, ray tracing). The wanted counts travel behind the streaming request count, which comes
back every frame anyway. A list that was too short grows to wanted + 50% with the next graph build, up to 16.8 million entries, and shrinks by the rule below. **Its floor is the visible list's capacity, today's length**: there is no safe
answer to an overflow, so nothing starts shorter than before. It uses `FitCapacity` of `ElasticCapacity.h`; `MeasuredCapacity` as a class of its own was not needed for one client.

72 x 72 whole pines: the camera's leaves went from 4.1 to 6.2 million places, 46.5 to 70.5 MiB for each of the two passes (aliased with other working buffers), one graph build, new length in use about 130 ms after the overflow. At the
limit a list takes 192 MiB (nodes, and there are two; leaves) or 320 MiB (runs).

### Shrinking and unused features

`ShrinkPolicy` waits until use stayed below 25 % for 10 s and then goes to the window's peak plus margin. With growth to 150 % this cannot swing back and forth quickly. A feature that is
off is not declared and costs nothing. One that is on but unused (voxels: 107 of 1 million records) stays at its floor.

## 5. Budget

Today texture streaming measures what everything else uses and takes the rest up to 92 %, and always at least 2 % of the budget ([texture-streaming.md](texture-streaming.md)). The frame placement has its own limits of 96 and 92 %
(`RendererGraphConstruction.cpp:394-402`). The CLAS cache took a sixth at start. Nobody can ask anybody for memory back. In one run textures lost up to 12 % of their fine detail
that way, while other parts held memory they did not use (`clod-unified-parts-plan.md`, "Texture memory"). The 2 % ended the worst of it, but not the cause.

*Built, simpler than this: section 14 says where it departs.*

`MemoryShares` follows one `BudgetTarget`. Above the limit it asks for bytes back in this order, and stops when the frees on their way are enough:

| Level | What | Who |
|---|---|---|
| 1. Empty | spare slabs, empty heaps, old working memory, spare staging | `SlabBuffer`, `BlockTrim`, frame placement |
| 2. Idle | pages, CLAS, BLAS not used for a second or more, oldest first | page pool, CLAS and BLAS caches |
| 3. Unseen detail | texture mips kept for surfaces out of view | texture streaming |
| 4. Seen detail | one step coarser for textures **and** geometry, together | texture streaming, CLod's error threshold |
| Never | what this frame reads | |

- **Taking:** a client asks `MayTake` before it makes a heap. Between target and limit only needs of the current frame are granted, not caching.
- **Fair shares within a level:** oldest first across clients, with a cost for bringing it back. A CLAS costs GPU time to rebuild, a page a read from disk.
- **Texture streaming keeps its policy** and gets its allowance from `MemoryShares`, not from its own measure. Its 2 % minimum stays.
- **Mistakes to avoid:** bytes on their way out must count as freed (`SetPendingFrees`), or every client is asked twice. The limits of the three systems become one.

## 6. Caches

### Life of a slab

```
absent -> mapping -> open -> closing -> retiring -> absent (or spare)
                      ^         |
                      '-reopened'      only while closing: contents are still there
```

1. **Closing:** the owner hands out nothing there. Its entries are evicted, or are made again elsewhere.
2. **Retiring:** no table names the slab any more. `RetirementClock` waits until every queue has passed the last frame that could use it: graphics, compute, copy and DirectStorage.
3. **Unmap**, on a queue. When that fence has passed, the heap is freed or kept as the spare.

A frame in flight therefore never sees a slab change. A new or moved entry is written first, then the one word that names it is switched, and then the old place retires. This is the
order the page pool uses today (owner word before page map).

### Which slab, and move or evict

`SlabDrain` picks the slab that loses least that is in use, from counters per slab and without visiting pages. Idle entries are evicted, not moved, since moving them would spend work on something nobody reads. Entries in use are moved, if the client can.
A slab with more than a quarter in use is not drained, except when memory is short.

| Client | Idle rule | Entries in use | Needs |
|---|---|---|---|
| CLAS cache | built: unused for 60 s, a quarter of that when memory is short (section 12). Proposed: unused for 600 frames, or less when memory is short. Today entries leave only when space runs out, so "used" is all that was ever seen | built again elsewhere, within the frame's budget of 16,384 builds; the old one serves until then | a close bit and a live count per slab, read back. The aging pass exists (`rayTracingSceneBuild.hlsl:380-390`) |
| BLAS cache | the same | dropped; built for the frame, as when the cache is full | the same |
| Micromaps | when their CLAS goes | go with it | nothing |
| Page pool | see below | copied to another slab, one directory entry switched | stages 6 and 7 of the parts plan |

I recommend rebuilding over the cluster move operation for draining CLAS slabs. Rebuilding is an existing path, a move into the cache's middle is not, and at a few slabs a minute the cost does not matter [I].

### Idle pages

Built as proposed, except that the age falls to 5 s and not to 1 (section 14). Until part D a page idle for 0.5 s went when its class needed room, but only after 60 s while the pool could still grow, and nothing went without need.
That kept rereads low and memory high. The proposal:

- **Plenty of memory** (below target): keep idle pages for 60 s, then let slabs drain, a few a second. Memory falls slowly after a move.
- **Who finds them:** the GPU, which reports pages as they cross the age limit or come back (rule 3 of the owner's decisions). The CPU never walks all pages.
- **Above the target:** the age falls step by step to 1 s, oldest first, on request of `MemoryShares`.
- **Never** a page used in the last 60 ticks, or a parent that a resident page needs.

A longer age costs memory, a shorter one costs reads when the camera returns. The moves script already logs evictions and rereads, so one run each at 10, 60 and 300 s decides the number, in a view without frustum culling (rule 2 of the owner's decisions).

### Moving pages

A page can move when its place is written in **one** entry. Today it is in the page map, groups and segments, and in work that is under way. After stages 6 and 7 the directory entry is the only place.
Then a move is: copy on the GPU, wait, switch the entry with a new content stamp, retire the old place. CLAS built from the page stay valid if they are found by
part and page, and not by address. Since stage 6 they are found so, but a CLAS still holds the address that hits decode, so a moved page needs its CLAS built again.

## 7. Content

### Where numbers come from

| Number | From | Why |
|---|---|---|
| Limits | settings, scaled by the video memory budget | a promise to the user, not content |
| Page classes | code, one set for all content (`CLodPageClasses.h`) | pages are cut for powers of two, but any class that holds a page will do; addresses step by 4 KiB, so any multiple works |
| Slab size per class | rule in code: 16 MiB, and 4 MiB for classes up to 48 KiB (built 2026-12-30) | the small classes use 2 to 41 MiB each, and waste most of a 16 MiB slab |
| Starting capacities of working buffers | last session's peaks | they depend on view, resolution and settings, which preprocessing does not know |
| Slabs opened at the start | last session's use at rest, at most half the limit | avoids growing one by one while loading |
| Number of slabs per class | nobody: they are taken as needed | a preset here is what we want to be rid of |

So this departs from the idea that preprocessing sets slab counts. It can know what a world *holds*, but not what a view *needs*: the pack holds 12.4 GiB of pages, a view uses 0.5 to 1.1.

**Storage:** one small file next to the shader cache, with a version, the device, and for each client name the peak and the use at rest, under a key of resolution and
renderer mode. It is only a hint. A missing or wrong file costs a few growth steps, never correctness.

### Page classes

Computed offline on 2026-12-29 from the page records of all 37,322 files in the pack that `readers.pages.csv` names: 141,689 pages, 12,439 MiB of contents. Check: today's row gives 20.7 %, the preprocessor's own figure is 20.6 %.
The column "small parts" leaves out 139 files that differ from the CSV, among them the largest merged and terrain files. Its first row is close to what a running game loads (1,023 MiB of contents in 1,379, 35 % over).

| Classes (KiB) | Count | Over contents, whole pack | Over contents, small parts | Saved of 1,379 loaded [I] |
|---|---|---|---|---|
| Today: 4, 8, 16, 32, 64, 128, 256 | 7 | 20.7 % | 34.9 % | |
| and 192 | 8 | 16.5 % | 28.0 % | about 70 |
| and 96, 192 | 9 | 14.4 % | 22.9 % | about 120 |
| half steps: and 12, 24, 48, 96, 192 | 12 | 12.4 % | 17.6 % | about 175 |
| those, and 80, 112, 160, 224 | 16 | 8.3 % | 11.9 % | about 235 |
| every 4 KiB | 64 | 2.2 % | 4.5 % | about 310 |

Each class also leaves a part-filled slab, on average half of one: about 25 for the five more classes. **Recommended: half steps**, about 150 net. Corrected 2026-12-30: that needs
neither a new format nor a rebuild. The sixteen-class rows would need no rebuild either. Streaming pages gain only with smaller slabs, see [the study](clod-stage-9-study.md).

## 8. Tests and statistics

**Without a GPU:**

| Piece | Test |
|---|---|
| `SlabDrain` | choice, closing, reopening; random entries against a simple model: no slab is released with live entries |
| `SlabBuffer` | a fake device that records calls: one range per slab; ready only after the fence; unmap only after all queues; a failed heap comes back as failed; no heap shared between the two uses |
| `MeasuredCapacity` | recorded counts from real runs played back: number of resizes, frames too small, bytes over time. Never two builds for one spike |
| `MemoryShares` | four pretend clients and a falling budget: order, no double asking, no swinging, minimum shares |

**With a GPU,** small and inside the limits: one scene with the visible list set far below its need, compared with the full image for holes. The result must be coarser geometry. The tests
`clodcull8_phase2_cluster_room_gpu` and `clodcull8_overflow_occlusion_gpu` are the place to start. A small capacity is a normal setting: nothing is out of bounds, and nothing removes the device.

**Statistics.** Clients do nothing for these. `SlabBuffer`, `MeasuredCapacity` and `MemoryShares` report by name: limit, held, wanted, in use, idle, peak; slabs mapped, freed, failed; time spent mapping;
resizes; frames that overflowed and the answer used. One log line per client at a change and every minute, one table in the debug panel, one line for the whole budget with the room in shared heaps. An overflow is always
logged. This replaces the separate log lines that `clod-memory.md` was put together from.

## 9. Order of work

### First step: the GPU test

One program in BasicRHI's tests, about 400 lines [I]. It uses its own buffers and valid operations only, runs under a minute, and **no other GPU program may run beside it**. All cases run
once with the debug layer, and once without for times.

| Question | Measured | Decides |
|---|---|---|
| 1. Which tier? Do NULL tiles read zero? | capability; from tier 2 on, one read inside the buffer's range | below tier 2: the whole limit is mapped |
| 2. What does mapping a slab cost? | CPU time of the call, GPU time on the queue, longest frame while a simple pass loops: 1, 4 and 16 slabs of 4 and 16 MiB; the same with 100 slabs mapped already | under 0.2 ms: from the frame's thread. Up to 5 ms: worker only, a slab a frame. If frames on **other** queues stall over 1 ms: map only at loads and quiet moments, or use placed buffers |
| 3. Which queue may map? | direct, compute, copy | the copy queue if it works, else direct |
| 4. Do shaders read as fast? | random and linear reads over 512 MiB, reserved from 32 heaps against placed | up to 2 % slower: go. Over 5 %: page pool stays placed. Between: try with real culling |
| 5. Do acceleration structures work? | CLAS and BLAS built into reserved memory, traced, moved; slab unmapped, mapped again, rebuilt; image equal, debug layer silent; trace time | any error: the CLAS cache uses several placed buffers |
| 6. Does DirectStorage write there? | 64 pages, also across a slab border, compared on the CPU | no: load into staging and copy, or the pool stays placed |
| 7. Is memory really given back? | the driver's usage after unmap, and after the heap is freed; how long it takes | if only later: `SetPendingFrees` covers the time |
| 8. Do tools work? | one PIX capture opened, if PIX is at hand | noted only |

The same cases on Vulkan when that backend next gets work. Until then it maps the limit.

### Steps

Savings are estimates from the measured use, "raster / path traced", after the moves unless noted. Size: S is up to 300 changed lines, M up to 1,000, L more [I].

| # | Step | Checked by | Saves | Size | Risk |
|---|---|---|---|---|---|
| **Before stage 6** | | | | | |
| 1 | The GPU test above | its table | 0 | S | low |
| 2 | Log the members of the working memory's peak; count the wanted visible clusters | the log adds up to 748 and 430 | 0 | S | low |
| 3 | BasicRenderer starts `BudgetTarget` and `BlockTrim`, then `Mover` for buffers; block pools as in section 3 | heaps after a loading peak return to 25 to 28 or fewer; no slow frame while moving | part of the 237 left since stage 4; up to 700 after a loading peak | S | medium: the mover has run in ORG's tests only |
| 4 | `SlabBuffer`, `SlabDrain`; CLAS cache with idle rule | same image; held follows use; no refused clusters in the moves | up to 870 / 685; at rest up to 1,190 | L | medium |
| 5 | BLAS cache and micromaps onto it | the same | about 235 / 350 | S | low |
| 6 | `MeasuredCapacity`: shadows and unused features first, then the coarser repeat, culling, ray tracing list, Reyes with its fallback | a tiny capacity shows no holes; image equal when nothing overflows; same frame time | 450 to 500 / 200 to 270 | L | **highest: correctness** |
| 7 | Page pool over `SlabBuffer`s; no other behaviour changes | same image, load time and frame time | 220 / 52; at the saved view about 410 in raster | M | medium: DirectStorage |
| 8 | **Done** (section 14). `MemoryShares`, texture streaming as client | a run with a small test budget: order as in section 5, no lost fine detail while idle memory exists | none itself; makes shortage harmless | M | medium |
| 9 | One table class in place of five state machines | existing tests, same images | little; about 1,600 lines | L | medium; one class at a time |
| **After stage 6** | | | | | |
| 10 | **Done** (section 14). Idle rule for pages, slabs drained | rereads in the moves run against age | up to 1,256 / 701 at age 1 s; part of that at 60 s | S | low |
| **After stage 7** | | | | | |
| 11 | **Dropped for now** (2026-12-30). Moving pages out of thin slabs | random moves under a fixed camera: same image | at most 80 / 64 at rest | M | medium |
| **With stage 8** | | | | | |
| 12a | **Done** (2026-12-30). Page classes in half steps, and 4 MiB slabs for streaming classes up to 48 KiB | the pack's own pages through the pool: `pclod_streaming_random pack`; and in the game ([clod-memory.md](clod-memory.md), "Page classes") | measured: 92 of pinned slabs; 96 raster and 128 path traced of streaming slabs at the saved view, 168 and 212 after the moves | S | low: no format change, the pool rounds, not the file |
| 12b | **Dropped for now** (2026-12-30). No pinned pool | | about 11 | M | kept pages would have to move |
| Later | Shadow atlas as a reserved texture | | the unused part of 512 | M | |

Steps 11 and 12b: the numbers and the reasons are in [the study of stage 9](clod-stage-9-study.md), section 3.

The savings of steps 4 and 5 are limit minus peak. With a spare slab and part-filled slabs, expect 10 to 15 % less than that. Steps 4 to 7 together are about 1.8 GiB raster and
1.3 GiB path traced. Step 3 is not in that sum, because it differs from run to run.

Steps 1, 2 and 3 do not depend on each other. Steps 4, 5 and 7 need the test, and come after step 3 so that no heaps are left behind. Step 7 can be before stage 6 because it leaves page addresses as they are. If stage 6
is about to start, it can wait. Step 6 saves less than nominal sizes promise and is the riskiest, so it comes after the caches.

### The patch with other pool buffer sizes

`pool-buffer-sizes.patch` makes the buffers 512, 1,024, 1,024, 256 in place of 256, 512, 1,024, 1,024. The sum is the same, 2,816. What it saves depends on how many slabs are needed (arithmetic):

| Slabs needed | Today | Patched | Patch saves |
|---|---|---|---|
| up to 256 | 256 | 512 | -256 |
| 257 to 512 | 768 | 512 | 256 |
| 513 to 768 | 768 | 1,536 | **-768** |
| 769 to 1,536 (raster saved view: 1,380) | 1,792 | 1,536 | 256 |
| 1,537 to 1,792 | 1,792 | 2,560 | **-768** |
| 1,793 to 2,560 (one raster moves run: 2,532) | 2,816 | 2,560 | 256 |
| over 2,560 (raster after moves: 2,596, path traced: 2,764) | 2,816 | 2,816 | 0 |

**Not worth applying now.** It moves the waste to other scenes, and saves nothing in the two fullest cases measured, where memory is shortest. Step 7 removes the waste at every size. If the test rules out reserved
buffers, or step 7 waits until after stage 6, the patch is a fair stopgap for Skyrim: one line, tuned to one place.

### Where this departs from the proposal

| Proposed | Here | Why |
|---|---|---|
| Reserve the maximum, map by slab, unmap empty slabs | the same, but the idle rule matters more than unmapping | few slabs are ever empty |
| Working buffers from measured peaks | the same, but only for buffers with a safe overflow answer, through a graph build | a late measure plus dropped geometry is a hole; the graph already shares and resizes this memory |
| Preprocessing or last session gives starting sizes | code gives page classes, last session the rest | content does not know the view |
| Defragment by moving pages | evict idle pages first, move only what is in use; rebuild CLAS | cheaper, and most of what fills slabs is idle |
| A new reusable system | mostly existing parts, four new ones | they exist, have tests and are not used |

## 10. Decisions for the owner

| # | Question | Recommendation |
|---|---|---|
| 1 | May a frame that runs out of queue space be drawn coarser for a moment, in place of today's holes? | **Yes.** Without it most working buffers stay at their limits, and 200 to 500 MiB are not saved |
| 2 | How long may unused geometry stay in memory when there is plenty? | **60 s**, checked with one run each at 10 and 300 s (section 14) |
| 3 | When memory is short, who loses first? | The order in section 5: empty, idle, unseen, then textures and geometry together |
| 4 | Keep today's sizes as limits? | **Yes.** Page pool 2,304 for streaming, CLAS a sixth of the budget, 4 million clusters |
| 5 | May Vulkan hold the full limit for now? | **Yes**, until that backend is worked on |
| 6 | Page classes in half steps, with a rebuild of the cache? | **Yes.** It needs no rebuild (2026-12-30) |
| 7 | Replace the five resizing buffer classes, though it saves little memory? | **Yes, one at a time.** Otherwise the new system is a sixth copy |
| 8 | Remember sizes between sessions in a small file? | **Yes**, as a hint only |

## 11. Part A results

### The GPU test (step 1)

2026-12-29. NVIDIA RTX 5070 Laptop, driver 621.14, D3D12 only. Each time is from **one launch**. The checks ran with the debug layer, which stayed silent; the times without it. The program is
`BasicRHID3D12ReservedBufferSmoke` in BasicRHI (`tiles`, `read`, `dstorage`, `clusters` run in ctest; `timing` and `readtiming` by hand).

| Question | Result | Decides |
|---|---|---|
| 1. Tier, NULL tiles | Tier 4. Unmapped tiles read zero, by copies and by shaders, and drop writes | Reserved buffers can be used |
| 2. Cost of mapping | The call: 0.04 ms for a slab (median, longest 0.39), 0.10 to 0.19 for 4, 0.32 to 0.59 for 16 (longest 1.7). From the call to a signalled fence on the copy or compute queue: 0.2, 0.45 and 1.4 ms. The slab's size (4 or 16 MiB) and 100 slabs mapped before change nothing. Frames on the graphics queue: longest 4.8 ms without mapping, 4.7 to 5.2 with it. **Making the heap costs more than mapping it:** 0.36 ms for 4 MiB (longest 0.57), 0.6 for 16 MiB (longest 1.1); freeing it 0.2 to 0.3 | The median is under the limit of 0.2 ms, the longest is not, and the heap is over it in any case. **So heap and mapping go to a worker**, a slab at a time. Frames on other queues did not stall by 1 ms, so mapping is allowed at any time |
| 3. Queues | Direct, compute and copy can all map and unmap. On the direct queue the mapping waits behind the frames (7 to 9 ms) | The copy queue |
| 4. Reading speed | Reserved and placed are within 2 %: random, 1 KiB blocks and linear, with heaps of 4, 16, 64 and 512 MiB, in order or shuffled. See the note below | Go |
| 5. Acceleration structures | CLAS and BLAS built, moved to another slab, old slab unmapped, mapped again, rebuilt: the image is the same each time. Tracing 0.804 ms against 0.814 in buffers of their own | The CLAS and BLAS caches can use reserved buffers |
| 6. DirectStorage | 64 pages arrive intact, one of them across a slab border | The page pool can be loaded into directly |
| 7. Giving memory back | 2 GiB of reserved buffer hold 0 MiB. 16 heaps of 16 MiB hold 256 MiB from the moment they are made, mapped or not. Unmapping gives back nothing, freeing the heap all of it at once (1.6 ms for the 16) | **An unmapped slab saves nothing until its heap is freed.** `SetPendingFrees` need only cover the fence wait, not a delay in the driver |
| 8. Tools | Skipped. PIX is installed, but replaying a capture is one more risk of a GPU reset on this machine and decides nothing | Not known |

**Note on question 4.** In the first measurement a buffer with a heap for each slab read 71 % slower in linear reads. That was not the slabs: single allocations of 512 MiB do this, placed ones too. A second placed
buffer with the same contents was 37 to 42 % slower than the first. The slow ones lose 60 to 70 % in linear and block reads and about 2 % in random ones. It follows the allocation, not its backing, the
order of slabs or the contents. The cause is not known; a guess is where in video memory the allocation lies. A timing of one buffer against another therefore needs a second allocation of the same kind as control.

**What part B can rely on:** `ResourceAllocationFeatureInfo::reservedBuffers` says whether the device can do it. `Device::CreateReservedBuffer` makes the buffer, `Queue::UpdateBufferTiles` maps or unmaps one run of
64 KiB tiles from one heap. An unmap goes to the queue only after the fences of every queue that may still read the slab. Vulkan reports `false`, and both calls return `Unsupported`.

### The peak of the working memory (step 2)

The frame placement logs it for each new layout: `Frame placement N peak of buffers: ...` names the step, the bytes and every member from 1 MiB on. The sums are the blocks' sizes exactly, so packing leaves no gaps.

| | Raster | Path traced |
|---|---|---|
| Peak of buffers | **747.62** | **430.00** |
| At | second culling pass, opaque (`CLodOpaque::HierarchicalCullingPass2`) | first culling pass (`CLodRayTracing::HierarchicalCullingPass1`) |
| Traversal and cluster queues | 260 (cluster frontier 76, four node and leaf frontiers of 46) | 272 (80, four of 48) |
| Visible clusters and their transform indices | 92 | 96 |
| Occlusion replay | 60 | 60 |
| Reyes: dice, split and dice replay, outputs, owned | 222 | none |
| Voxel raster work, rigid and skinned of the second phase | 112 | none |
| Used group bits | 2 | 2 |

So step 6 must shrink Reyes, voxel work and the queues **together**. One alone gives back its own size only, until the next step of the frame becomes the peak.

**Wanted clusters.** The telemetry has a counter for every cluster that asked for a place in the visible list (`visible_wanted`, gauge `BasicRenderer.CLod.Readback.VisibleClustersWanted`). In raster it is 166 thousand: 67 thousand by hardware raster, the rest
by software raster. `visible_writes` has always counted hardware raster only. Nothing was dropped. What is wanted beyond the capacity is wanted less capacity. It counts only while telemetry is on, so step 6 needs one that always
runs. It does not cover the ray tracing list, and was 0 in the path traced view.

### Shared heaps (step 3)

`ORG_BLOCK_REPORT` showed the cause, which was not the one assumed. Texture windows and versions of small buffers lay in the same 64 MiB blocks. After loading, 24 blocks of 1,432 MiB held 682, and each of the thin ones was kept by a few
textures of 64 KiB, which no move can copy (they are externally immutable), or by a few published buffers of 0.5 to 8 MiB.

What was done:

1. Material textures go to ORG's `EngineTextures` pool (blocks of 32 MiB), which existed for this.
2. The shared blocks are 16 MiB (`org::memory::SetSharedBlockBytes`). The allocator gives anything over half a block memory of its own, so the rule "16 MiB and more" became "8 MiB and more" without a flag per buffer.
3. `BudgetTarget` (92 %, what texture streaming fits its windows to) and `BlockTrim` run. New: `SetReleaseIdleAfter`. Blocks that stay empty for 10 s go even when memory is plentiful. It looks once a second and costs nothing per resource.
4. The room is logged every 1,200 frames (`[VRAM] allocator blocks`).

MiB, one launch a side:

| | Raster, saved view | Raster, after the moves | Path traced, saved view | Path traced, after the moves |
|---|---|---|---|---|
| Device-local memory | 7,673 to **7,272** | 8,737 to **8,287** (1) | 7,384 to **6,673** | 8,651 to **8,033** |
| Heaps, with the working memory's | 2,303 to 1,477 | 2,303 to 1,461 | 2,050 to 1,095 | 2,050 to 1,143 |
| Number of heaps | 27 to 39 | 27 to 37 | 28 to 35 | 28 to 37 |
| Room in shared blocks | 802 to 265 | 750 to 253 | 895 to 231 | 822 to 212 |

(1) The last line of the before run said 9,185, with 25 buffers alive for a moment. 8,737 is what it held for the minute before. The after run's own last line is used.

**The number of heaps is above the 25 to 28 asked for, because they are smaller.** Their size fell by 830 to 950 MiB, which is what the limit was for. Part of that is large buffers that moved to memory of their own; the device's figure has both.

**The mover was not started.** This departs from the plan. It moves resources of class `ReadOnly` only, and nothing in BasicRenderer, the plugins or SARP sets a class, so all are `Written`: the report says 0 blocks would go today. It would
have listed every allocation four times a second for nothing. If every written buffer could move, 220 MiB would go in raster and 148 when path tracing. To get there, someone must seal published buffers and make their readers follow a
move. These keep an index or address outside the graph:

| Who | Keeps |
|---|---|
| `VersionedGpuBufferArtifacts.cpp` | the SRV index of every published buffer |
| `IndirectStateArtifacts.cpp` | SRV indices of visibility generations and the active draw list |
| `ProceduralWindExtension.cpp` | SRV and UAV indices in its type and frame data |
| `CLodRayTracingSystem.cpp` | addresses, SRV and UAV of its own buffers (instance rows, CLAS and BLAS storage) |
| `RtShaderTable.cpp` | the address of the shader table |
| `GraphHostBackings.cpp` (ORGModuleServices) | the address of backings that ask for one |
| Materials, terrain, environment, wind field | SRV indices of textures |

Found by searching for the calls, so indices passed on from there are not listed. **Recommendation:** leave the mover off. A published buffer is replaced at its next change anyway. If the 150 to 220 MiB are wanted, publishing it again without a change is simpler and
safer than moving it. Blocks of 8 MiB are the cheaper step before that (not tried).

**Checks.** Pictures match, no holes, lost detail at most 0.1 %, texture pull-back 0. Culling and raster passes and the path tracer are within their spread (path tracer 15.36 to 15.15 ms). Loading from the open scene took 8.3 s against 8.2. Submissions over 20 ms
after loading: 10 to 8 in raster, 0 to 2 when path tracing. There the same 36 slow submissions occur on both sides, with a median of 10.9 ms before and 11.7 after (10.4 in a third run with the same memory code), so that is probably noise.

### Loops over all pages or groups

Measured in the full moves runs with timers that are not in the code. All run in the streaming service's tick on a worker, not on the frame's thread.

| Loop | Visits | How often | Mean cost, raster / path traced |
|---|---|---|---|
| `ProtectReferencedPages::UsedGroups` | every visible group and its ancestors (2.8 / 5.7 thousand groups) | **every tick, also when nothing changed** | **1.33 / 2.02 ms**, longest 9 |
| `RecentlyUsedOwnedGroups` | groups used lately (6 / 12 thousand) | every tick | 0.06 / 0.11 ms |
| Rebuild of the used group bits | groups in the readback | every second tick | 0.06 / 0.12 ms |
| `ReconcileStaleDiskIoRequests` | the state of **all** 262 thousand groups | one tick in four: while requests are open and the reader is idle | 0.08 / 0.09 ms |
| `LogPagePoolUse` | all 28 thousand pages | every 300 ticks; now only with `ORGCLOD_PAGE_POOL_USE=1` | 0.28 / 0.07 ms |
| `RequestSlabRebalance` | all pages | at most every 8 ticks when the pool is at its cap | never ran in these runs; the same walk as above |
| `RebuildStreamingDomainFromSnapshot`, `ApplyActiveBranches` | all groups | at the start, and when the view mode changes | not measured |

**Stage 6 of the parts plan removed all of them** but the last row and `LogPagePoolUse`, which is off by default. What is left is listed in its results.

The first one is the surprise: it follows what is visible, not what changed, and costs more than all others together. A culling without frustum makes it larger. Part C should take it along with the counters per slab.
The search covered CLod's streaming and geometry storage, not its ray tracing.

### What part B must know

- Make a slab's heap and map it on a worker, through the copy queue. Free the heap to save anything.
- `EngineTextures` and 16 MiB blocks are in place, so no pool that moves out leaves a 64 MiB heap behind. Slab heaps must not come from the shared blocks.
- A buffer over 8 MiB is committed now. The CLAS and BLAS caches were already.
- About 210 to 270 MiB of room remain in the shared blocks. Leave them out when judging a slab's savings: compare the device's figure.
- `BlockTrim` calls the target "over" at 92 % of the budget. `SetPendingFrees` is not fed yet.
- When timing a buffer against another, make a second one of the same kind as control (question 4).

## 12. Part B results

`SlabBuffer` (OpenRenderGraph), `SlabDrain`, `SlabPool` and `SlabRanges` (ORGModuleServices, [memory-budget.md](../ORGModuleServices/docs/memory-budget.md)) hold the CLAS cache, the BLAS
cache and the micromaps (steps 4 and 5). Skyrim, the saved view and the moves script, one launch a side.

### Memory

| MiB | Before | Raster | Path traced |
|---|---|---|---|
| CLAS cache and transient arenas, mapped | 1,935 always | 224 at the start, 1,136 at most, down to 912 | 256 at the start, 1,360 at most, down to 1,184 |
| BLAS cache, mapped | 249 to 256 | 14 to 38 | 50 to 91 |
| Micromap arrays and indices | 5 / 197 | none | 36 |
| Device, last figure of the run | 8,286 / 8,033 | **7,561** | **6,943** |

The design hoped for up to 870 and 685 from the CLAS cache and 235 and 350 from the rest. The device's figure fell by 725 and 1,090. What raster misses is mostly idle time: at the end 845 of its 1,088 MiB were unused,
but for less than 60 s.

**It shrinks.** With the 600 frames of the proposal (9 to 16 s) the CLAS cache fell from 1,216 to 688 path traced, and from 976 to 400 to 512 in raster, while the camera was away. With 60 s it falls that much later, since the moves
script seldom stays away for so long. The device's memory goes with it at once.

### Why 60 seconds and not 600 frames

With 600 frames, each return to a place left 10 s before built its CLAS again, through the budget of 16,384 clusters a frame. Clusters without CLAS over the run:

| | Before | 600 frames | 60 s |
|---|---|---|---|
| Path traced | 317,774 (253,000 to 318,000 in two launches) | 407,231 | 375,144 |
| Raster | 125,150 (106,000 to 125,000 in three) | 484,121 | 136,550 |

With 60 s nearly all of it is the first load, before anything was evicted: 344,750 path traced against 299,445 before at about the same point, for which the build budget is the limit on both sides. Free pages never ran out (5,143 at least) and nothing was refused. That
the load differs by launch is a guess: one launch a side cannot show it. After evictions, one frame missed 1,402 clusters (path traced) and one 758 (raster), which the before side would not have. `ORGCLOD_RT_IDLE_SECONDS` changes the time.

### Time

Medians in ms a frame, before and after: raster 0.93 and 1.03 for the whole scene build, path traced 2.11 and 2.08. The cache's own passes cost 0.03 more (0.03 to 0.06). The raster passes are equal. `PathTracePass` took 15.1 before and 13.0 and 16.5 in
two launches after; launches since stage 2 lie between 13.7 and 17.4, so nothing can be said below that. The host logs 9 and 11 slow frames in raster, 5 and 5 path traced. On the CPU, `SlabDrain` takes 1.1 us a frame for 256 slabs, the same with ten times the entries.

A check that was switched off by a root constant cost 0.25 ms in Place, path traced: the dispatch covers the whole list's capacity, and the 64-bit division in a branch never taken slowed every thread (0.32 with it, 0.07 without, in the demo). It is a compile variant now.
**Do not put optional checks behind a constant in passes that run over a capacity.**

### Who keeps an address

| Keeper | Why it is safe |
|---|---|
| CLAS addresses by ID | read only through entries of this frame's rows; an entry in a closed slab goes, or is built elsewhere, before the slab can be empty |
| Move arguments, BLAS address array | written and read within the frame |
| BLASes built for the frame | their ring is as long as the frames in flight |
| Kept BLASes | found only by a hash of their CLAS addresses and build frames, and let go after 8 frames |
| TLAS | rebuilt each frame. The partitioned one, off by default, disables the slots that are not listed |
| Micromaps | inside the CLAS built with them, which are evicted first, and in the table the GPU reads |

A page is handed out again only after the protected frames. A slab goes when counts the GPU made after it knew of the closing show nothing for the protected frames, and then `SlabBuffer::Release` waits for every queue.
`ORGCLOD_RT_SLAB_VALIDATE=1` checks each address on the GPU, and `=2` also closes and opens slabs without pause: 30,945 runs were built elsewhere in the demo, and no address pointed at missing memory.

### Where it departs from the proposal

- **`SlabPool` and `SlabRanges`** are new. The first joins buffer and drain, since all clients need the same loop. The second places ranges of any size from the CPU, for the micromaps.
- **`SlabBuffer` has no `spareSlabs` and no `mayTake`.** The drain's room ahead does the first. `MemoryShares` (step 8) will need the second.
- **Size classes are groups in `SlabDrain`**, so that a slab can change class by going and coming back.
- **No free lists are kept.** Each frame the GPU lists free pages and blocks from marks, in open slabs only. So nothing has to be taken out of a list when a slab closes.
- **The table echoes a tick.** The CPU's slab table reaches the GPU a frame late, and counts say which table they were made with.
- **BLAS slabs are 1 MiB**, not 4: 17 classes with one part-filled slab each would hold 68. Blocks larger than a slab take a run of them.
- **Slabs with less than half in use may drain** (CLAS), not a quarter. Micromap slabs only go when empty, because nothing can move them.
- **About 176 MiB of CLAS slabs are kept ahead** of use: what the build budget can fill while more is on its way.
- **A micromap array larger than its slab** (4 MiB) is not loaded, and the any-hit shader tests alpha. None was in the runs.

### What part C must know

- One `SlabPool` for each buffer of up to 1 GiB, `SlabUse::Buffer`, slabs of 16 MiB for general pages and 4 for pinned ones. `Resource()` keeps its address and descriptor for life: make descriptors once.
- One group for each page class. A page larger than a slab takes a run (`slabsPerRun`). `AddBuffer`, `PlaceSlab`, the four buffer sizes and the rebalance drain can go.
- Give out nothing before a slab is open, and count what lives in it where pages are given and taken, never by a walk.
- `reopens` can be true: the pool's own retirement keeps pages from being handed out while they are read.
- A slab takes 1 to 25 ms to arrive, and up to 474 at a loading peak. Ask ahead, and let a read wait for its slab.
- DirectStorage must have passed too before `Release`. The debug layer reports id 1047 for the page pool's `Buffer2` today, a DirectStorage write beside a copy queue's.
- It also reports id 1047 twice when the micromap arrays are mapped while the compute queue writes other tiles of the buffer. The layer seems to look at the whole resource (a guess): nobody uses the tiles being mapped. Part C will see it more often.
- The debug layer stays off in the host unless `BASICRENDERER_NVPERF_ALLOW_D3D12_DEBUG_LAYER=1` is set beside `BASICRENDERER_VULKAN_VALIDATION=1`.
- **Path traced pictures from 27 to 29 December can have bare far trees, tree by tree**: a cached run could miss its micromaps for good. It was not this part, and it is fixed (`docs/open-defects.md` of SARP). Compare such old pictures only where the same trees are full.

## 13. Part C results

The page pool takes its memory from `SlabPool`s. An earlier build of this part lost the device once (SARP `docs/open-defects.md`, first entry). **The cause is not known.**
After it, two shader bounds were added and a page's reuse delay was corrected (below); the three Skyrim runs and two demo runs since then, all with DRED on, were clean.
That is too few to show that the hang is gone.

### Measured in Skyrim, one launch each, MiB

| | Raster before | Raster | Path traced before | Path traced | Raster, limit 768 |
|---|---:|---:|---:|---:|---:|
| Device-local after the moves | 7,561 | 6,828 | 6,950 | 6,643 | 6,079 |
| Streaming slabs after the flight | 1,792 | 1,728 | 1,968 | 1,808 | 768 |
| Pinned slabs | 724 | 728 | 732 | 736 | 732 |
| Evicted / read / read again in the flight | 363 / 289 / 210 | 176 / 150 / 77 | 224 / 181 / 102 | 123 / 104 / 31 | 1,597 / 1,226 / 1,138 |
| Load, s | 11 to 14 | 17.5 | 11 to 14 | 13.6 | 11.3 |

- No holes, no residency violations, no lost texture detail, comparisons with the runs before pass. With a limit of 768 slabs change class all the time and the pictures hold.
- After the moves the pool still maps about 1,750 for streaming, of which about 1,300 (raster) and 1,580 (path traced) are idle. Only step 10 can give those back; that is most of the
  gap to the design's estimate.
- Two launches of the build before these fixes loaded in 33 s, the first launch after this deploy in 17.5, the next two in 13.6 and 11.3. The extra time was in creating the device and DirectStorage,
  before the pool exists. Its cause is not known.
- Culling, pass 1, raster: 0.97 ms (0.94 to 1.00) against 0.87 before, one launch each with DRED on in the new one only. Not settled; check it when timing without DRED.
- A tick and a choice of slab cost 1.78 us with 14,731 pages and 1.74 us with 235,711.

### Corrected on the way, all older than this part

- **A page's reuse delay started at eviction.** If the upload of the not-resident bit was late, frames that still read the page could run while it was written again. The delay now starts when that upload
  has completed (`IsPhysicalPageRetired`). By reading; it was not seen to happen.
- **`CLodRefinedGroupUsable` walked link targets until one was marked last,** without a bound: zeroed data hung the GPU without a page fault. It now stops at `CLOD_LINK_MAX_TARGETS`.
- **`CLodLoadNodeSegment` could make a cluster count of 4 billion** from two records that disagree. It is now limited.

### How it works

- The streaming limit is split into pools of at most 1 GiB, pinned pages have one of their own (4 MiB slabs). A group is a page class. Nothing is mapped at the start.
- **At the limit a class asks for the one slab that another gave up**, and for no more, whatever it wants. Until 2026-12-30 a class that missed more than a slab of bytes in every tick kept
  its turn, and no other class got a slab (`pclod_streaming_random fullpool`).
- **Room asked for**: what groups missed since the last tick, what was taken in the last 128 ms, and 1 MiB for a class in use. Streaming asks ahead only while
  the oldest page of the class is not stale.
- **A slab changes class** through `SlabDrain::Vacate`: counters pick the donor, and only the pages of that slab are visited.
- **Cold pages are counted by change**, but the change is noticed in the walk over protected pages that already runs. That walk visits visible pages, not all.
- Pinned groups that find no memory wait and are tried again.
- Up to 16 mapping jobs share one fence wait.
- Only empty slabs go back, after 600 ticks. Each page class in use holds at least one slab of 16 MiB, or of 4 since 2026-12-30 for pages up to 48 KiB ([clod-memory.md](clod-memory.md), "Page classes").

### Who keeps a page address

| User | Why its slab cannot leave |
|---|---|
| Culling, raster, Reyes, shadow maps, skinning, path tracer, through the page map | a page is free only once the upload that marks its group not resident has passed its fence, and then the readback ring plus two ticks have gone by; the slab counts it until then, and is unmapped after every queue |
| Page map entries of groups that are not resident | may name old addresses; the not-resident bit keeps shaders from them. `ORGCLOD_PAGE_SLAB_VALIDATE=1` checks the committed ones when a slab goes |
| CLAS and micromap builds | read pages of the frame's resident groups, as above |
| Uploads on the copy queue | a slab stores its last upload batch and is live until that has arrived |
| DirectStorage | writes only pages that are taken, and a taken page is not given back while its read is in flight |

By reading, not by a test on the GPU. `ORGCLOD_PAGE_SLAB_VALIDATE=2` also empties one slab after another; the demo ran with it, raster and path traced, with the
final code: 105 and 64 slabs left, no entry pointed into one. The debug layer's id 1047 ends the camera script after seconds, so most of it ran with the camera still.

### Id 1047

The debug layer reports it for the pool between the queue that maps tiles and the one that uploads. It looks at the whole resource (a guess). The tiles being mapped are used by
nobody until the mapping fence has passed, and uploads and DirectStorage write only pages that are taken, each with one writer. By that reading it is a false alarm. It is not silenced.

## 14. Part D results

Two things: idle pages go although the pool could grow (step 10), and one place decides who gives memory back first (step 8).

### Idle pages, by age

Path traced, `clod_parts_moves.py run --view skyrim-pt --quick --rest 75`, one launch each, checks and DRED on, MiB. "Way back" repeats the jumps and the flight after the rest.

| | 10 s | 60 s | 300 s |
|---|---:|---:|---:|
| Streaming slabs, start and end of the rest | 1,664, 1,424 | 1,920, 704 | 1,920, 1,920 |
| Pages resident at the end, 717 of them pinned | 1,280 | 1,280 | 2,571 |
| Device late in the rest | 5,782 to 6,040 | 4,754 | 6,275 |
| Flight: evicted, read, read again | 1,137, 752, 599 | 0, 153, 0 | 0, 153, 0 |
| Way back, jumps: read, read again | 831, 798 | 829, 797 | 33, 0 |
| Way back, flight: read, read again | 1,041, 1,041 | 80, 80 | 0, 0 |

**60 s stays.** 10 s reads 599 MiB again while the camera flies, and in 75 s it did not even free more: its pages left slabs thin, and thin slabs stay until pages can move (step 11). In 75 s the
rule never acts at 300 s, so that column is what the renderer did without it.

**In a full moves run the rule costs rereads.** The flight comes 60 to 80 s after the load, and passes things last used then. Path traced, two launches: 350 and 534 evicted, 237 and 432 read again, against 72 and 0 in
stage 6. Of those, 214 and 397 were read again within 10 s of leaving. That the timing is the reason follows from the run's clock; it was not traced page by page. A longer age moves that point, it does not remove it. No picture showed it.

### Memory at rest, by page class

Full moves runs of the final code with 75 s of rest, one launch a view, checks and DRED on, MiB:

| | Raster, stage 6 | Raster | Path traced, stage 6 | Path traced |
|---|---:|---:|---:|---:|
| Device after the moves | 6,908 | 6,906 | 6,637 | 6,626 |
| Device after 75 s of rest | not measured | 5,066 | not measured | 4,834 |
| Streaming slabs after the moves, after the rest | 1,824 | 1,824, 672 | 1,840 | 1,840, 688 |
| Flight: evicted, read, read again | 54, 74, 1 | 418, 324, 249 | 72, 75, 0 | 534, 510, 432 |
| Way back, jumps: read, read again | | 886, 886 | | 829, 829 |
| Way back, flight: read, read again | | 80, 79 | | 80, 79 |

Nothing went by itself before part D, so without the rule the device stays where the moves left it. The streaming slabs after the rest:

| Page size | Raster: slabs | Used | Idle | Free | Path traced: slabs | Used | Idle | Free |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| 4 KiB | 16 | 2 | 0 | 14 | 16 | 3 | 0 | 14 |
| 8 KiB | 16 | 5 | 0 | 11 | 16 | 6 | 0 | 10 |
| 16 KiB | 16 | 9 | 0 | 7 | 16 | 9 | 0 | 7 |
| 32 KiB | 32 | 21 | 1 | 11 | 32 | 23 | 0 | 9 |
| 64 KiB | 64 | 47 | 1 | 16 | 80 | 52 | 0 | 28 |
| 128 KiB | 160 | 110 | 3 | 47 | 160 | 128 | 0 | 32 |
| 256 KiB | 368 | 302 | 23 | 44 | 368 | 345 | 0 | 23 |
| All | 672 | 495 | 27 | 150 | 688 | 565 | 0 | 123 |

What is free there is room in slabs that still hold a used page. Moving pages (step 11) could give back at most 80 and 64 of it: with every slab full, 592 and 624 would still be needed.

### How idle pages leave

- `CLodPageStreamer::LetIdleGo`, once a tick: from the front of each class's idle list, oldest first, while the page is older than the age. 128 MiB a second and at most 32 pages a tick; 1 GiB a second when memory
  is short. Nothing looks at pages that stay: 0.8 us a tick with 2,600 pages and 1.3 us with 24,400 (`pclod_streaming_random tickcost`).
- A page used in the last 60 ticks stays whatever the age says, and so does one that a resident page waits for.
- `ORGCLOD_PAGE_IDLE_SECONDS` sets the age.

### MemoryShares

What it does is in ORGModuleServices `docs/memory-budget.md`. Clients: the page pool, the CLAS cache, the BLAS cache, the micromaps, and texture streaming as the one that is flexible.

| Raster, `--quick --rest 20`, texture demand raised to 697 MiB (`SARP_TEXTURE_FEEDBACK_FORCE_MIP=1`) | 9,200 MiB budget | 7,300 MiB budget |
|---|---|---|
| Room for all that is in use | yes | no |
| Texture detail held back | 0 throughout | 1 mip after 5 s, 2 from the first jump on; never back up |
| Allowance, lowest | 1,151 | 145 (its 2 %) |
| Idle age | 60 s, down to 5 in 2 s of shortage, up again after calm: between 5 and 20 with the moves | 5 s |
| Rest: read per second once settled | about 2 | about 5 |
| Holes, violations, GPU events | 0, 0, 0 | 0, 0, 0 |

So idle geometry goes and textures keep all their detail, as long as what is in use fits. Skyrim's own demand is 30 to 110 MiB, below the 2 % that textures always get, so without the raised demand the test would show nothing.
With 7,300 the scene did not come to rest within the script's 120 s after loading; the cause was not looked for, pages still coming and going is a guess.

**The least age is 5 s, not 1.** With 1 s and the 7,300 budget a still camera read about 20 MiB a second for as long as it was watched: some pages are used only every few seconds, were dropped and read again. With 5 s it is about 5.

### Time

CPU time of a streaming tick, a temporary timer, no DRED, one launch a side, the flight from full moves runs and the rest from quick ones; stage 6's figures from its own table:

| Mean of a tick, ms | Raster, stage 6 | now | Path traced, stage 6 | now |
|---|---:|---:|---:|---:|
| At rest | 0.044 | 0.020 | 0.070 | 0.027 |
| In the flight | 0.073 | 0.084 | 0.094 | 0.124 |

The flight's ticks cost more because they evict and read about four times as much (above); by second it is 16 ms in both views now. Load without DRED: 10.9 and 11.3 s raster, 11.1 twice path traced; stage 6 had 10.9 path traced, and the build before it 11.3 raster and 11.8 path traced.

### Checks

- No holes, 0 residency violations, 0 GPU events and no texture detail held back in either final run; `compare` passes against stage 6's runs, fine detail within 0.2 %. The full test suite passes.
- With the normal budget of 11,202 MiB memory is never short, and the age stays 60 s throughout.
- `MemorySharesTests` runs pretend clients against a falling budget, and catches each of nine faults put into the code on purpose.

### Where it departs from the proposal

- **Clients are asked by polling, not by callback.** Each reports numbers and reads one age or one allowance. No lock is held across systems and nobody is asked twice.
- **No `MayTake`.** The limits of the pools hold as before; a client that is short of memory for this frame still takes it.
- **One age for all caches** in place of a cost for bringing back. The CLAS cache follows it in steps of 64 frames, 128 at least.
- **Geometry is not drawn coarser when memory is short** (level 4). Only textures give up detail. After that the pool's own limit decides.
- **Frame placement keeps its own marks**, short above 96 % and until 92 %.
- **The CLAS cache keeps about 176 MiB of free slabs ahead**, also when memory is short.
- **`SARP_TEXTURE_STREAMING_BUDGET_MB` is the test budget of the whole process** and can only lower the driver's.

### The extra 64 MiB of raster after stage 6

`Module::Materials::Surface::RecordPool`, not stage 6's. It grows by doubling, and the demand differs by launch: at 17.7 million words it takes 128 MiB, below 16.8 million 64. SARP `docs/open-defects.md` has the entry.
Stage 6's own tables are about 4.5 MiB.

## Not known

- How much of the CLAS cache a moving view needs. The logs show no evictions, so its peaks are totals of what was seen. The real need is lower.
- Memory of the shadow atlas in use, and the Reyes queues' real use: no log had them.
- Why some allocations of 512 MiB read slower than others (section 11).
- All memory figures are from one launch a view, in one place in Skyrim.
