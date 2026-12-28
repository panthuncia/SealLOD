# Self-contained ClusterLOD pages, and what they would do to stream-out

> Superseded in part: [clod-unified-parts-plan.md](clod-unified-parts-plan.md) audits this study (corrections in its section 1) and replaces its
> stages and format proposal. The inventory and size measurements here still stand.

Status: design study, 2026-12-27. Nothing here is built or timed. It compares against [clod-streamout-plan.md](clod-streamout-plan.md)
("the plan"). Code claims were read in the code; data claims come from a cache on disk (section 1.1). What is an estimate or was not
checked is marked.

Shader lines below are from `Plugins/ClusterLOD/shaders/workGraphCulling.hlsl` unless another file is named. That file is being
edited, so lines may move a little.

## 0. Answer in short

1. **It would simplify the store, not the whole of stream-out.** Retiring tables, shrinking them and compacting them all go away.
   Knowing that a mesh is unused, letting the hosts drop it, waiting for reads and frames, and returning slabs all stay.
2. **It costs more than it removes.** The stages it deletes are small to medium. The format work is several large ones, in the
   renderer's most performance-critical shaders. Stream-out alone does not justify it.
3. **The tables are not the memory problem.** For a whole Skyrim cache of 37,154 meshes, every hierarchy table together is at most
   91 MiB, against 8,077 MiB of page data. The coarsest groups' pinned pages are up to 1,679 MiB.
4. **So part of the owner's suspicion is right:** defer retiring tables, and shrinking and compacting them. Do not defer
   measuring, use counts, or releasing pinned pages. Those fix the real growth and survive any format.
5. **The strongest reason for the new format is portals into parts that are not loaded.** Today a merged root loads and pins every
   part it can open. This can mostly be had earlier, without a new format (stage F1).
6. **If it is built, use a root page per mesh**: the hierarchy together with the coarsest geometry, which must be resident anyway.
   Only large hierarchies spill into hierarchy pages. Do not store hierarchy with the geometry it leads to.

**Two corrections to the plan**, found with this data:

- It called the 2^20 page-map limit "the first hard failure". The whole cache uses 129,428 entries, 12% of the limit. It is not
  urgent for this content.
- It rejected mesh-relative indices because of an extra lookup. Node traversal and cluster culling already load the mesh's metadata
  row, which holds the bases, so there the cost is mostly an addition. Section 6 uses this.

## 1. What is there today

### 1.1 The data

Source: `D:/sarp_op97b_cold/cache/clod/world.sarppack`, a full SARP preprocess of 2026-12-16 (metadata schema 85; the code is now
at 87). It holds 8,719 models, about as many as the latest preprocess log's 8,728. I read the metadata of all 37,154 meshes. "Tables"
means the bytes a mesh adds to the store's GPU tables, counted as `CLodMeshTableBytes::Add` does, with one skinning row per node. Rigid
meshes upload none, so 91 MiB is up to 4 MiB too high. Published versions and the CPU image multiply it; that factor was not measured.

| | All | Merged meshes | Others |
|---|---:|---:|---:|
| Meshes | 37,154 | 6,318 | 30,836 |
| Groups | 405,824 | 332,729 | 73,095 |
| Tables | 91 MiB | 68 MiB | 23 MiB |
| Page data | 8,077 MiB | 1,972 MiB | 6,105 MiB |
| Pinned coarsest pages, rounded to page classes (upper estimate) | 1,679 MiB | 512 MiB | 1,168 MiB |

| Per mesh | Median | 90% | 99% | Largest |
|---|---:|---:|---:|---:|
| Tables | 616 B | 5.2 KiB | 33 KiB | 2.3 MiB (a landscape) |
| Page data | 38 KiB | 282 KiB | 1.1 MiB | 2.6 GiB |
| Pinned pages | 16 KiB | 128 KiB | 384 KiB | 2.5 MiB |

Three facts shape everything below:

- **Hierarchies are tiny.** 88.5% fit in 4 KiB, 97.1% in 16 KiB, 99.7% in 64 KiB. Only 3 meshes exceed 256 KiB.
- **Most groups have no geometry.** 293,186 of 405,824 (72%) are page-less, nearly all in merged meshes.
- **Groups are coarse grained.** A geometry page holds one group at the median and eight at most. 95% of groups that have pages
  have one.

### 1.2 What the earlier studies settled

| Study | Said | Today |
|---|---|---|
| `clod_page_format.md` | One schema, generated writer and readers, layout hash in the cache | **Done**: `format/clod_page.format.jsonc`, `tools/CLodFormatGen`, container version 5 with `pageLayoutHash`. A new page kind is now mostly schema work |
| same, constraint 6 | Disk bytes are GPU bytes; no conversion at load | Still true. New page kinds must keep it, or change a few header words at commit |
| same, stage 7 | Bring group and node metadata under the schema | Not done: `.clodmeta` is still written by `SerializeMetadata` in `CLodCache.cpp`. **The format work needs this first** |
| `clod_architecture.md` | The compute path includes the whole work graph file; move shared culling to a header (S6) | Still so. Worth doing before traversal changes |

Neither study considered moving the hierarchy into pages.

### 1.3 Inventory

"Before" means it is read to decide whether a page is wanted, so it cannot live only in that page.

| Data | Read by | Before? | Bytes in the cache | Where it can live |
|---|---|---|---:|---|
| Nodes, 64 B | traversal | yes | 29.9 MiB | hierarchy or root page |
| Groups, 80 B | traversal, cluster culling, ray tracing, material slots | **yes**: bounds and error decide the cut | 31.0 MiB | hierarchy page, plus a short copy beside the parent's clusters |
| Segments, 16 B | leaves, ray tracing | yes | 2.1 MiB | folded into the leaf record |
| Page map, 16 B per reference | leaves, resolve, ray tracing | yes | 2.0 MiB | page directory in the root page, 4 B per page (0.4 MiB) |
| Node skinning info and bone indices | animated bounds | yes, with the node | up to 3.7 MiB | beside the node |
| Bone bounds | not stored: bounds are made from the node's sphere and bones | | 0 | nothing to move |
| Assembly transforms, 48 B | traversal **and later** raster, resolve, ray tracing | yes | 11.8 MiB | with its portal, addressed by page and index |
| Portals (assembly instances), 16 B; material bases, 4 B | traversal | yes | 3.9 + 1.0 MiB | same |
| Bone remaps and their indices | skinned assemblies | with the transform | about 0 | same |
| Level infos | levels, forced level | yes | 1.5 MiB | root page |
| Mesh metadata, 144 B | nearly every stage | yes | 5.1 MiB | 64 B global; the rest in the root page |
| Material slot per cluster, voxel clusters, vertices | shading, raster | no | in pages | already there |
| Material palettes, template rows, displacement rows | shading, culling | yes | host rows | **global**: they name host materials, and differ between users of one mesh |
| Group residency bits, touched bits | traversal | yes | a bit per group | per page: a non-zero directory entry, and a touched bit per pool page |
| CLAS run table (keyed by page since stage 5 of the unified parts plan); micromap table | ray tracing | yes | fixed at limits | **global**, rekeyed by page |
| Draw transforms, skinning slots, bone matrices | all | yes | instance data | **global**: not mesh data |

**Smallest global footprint per mesh: about 64 B** (estimate): root page id and generation, coarse-cut sphere and its two errors,
identity, flags, vertex format. Today it is 616 B at the median and 2,569 B on average. For the whole cache that is 91 MiB down to
about 2.3 MiB, but the bytes mostly move into pages; they do not vanish.

## 2. The format

### 2.1 Addresses

- **Inside a page:** byte offsets from the page start.
- **To another page of the mesh:** a *mesh page index* and an offset. The root page's **directory** turns the index into a pool page
  id, with 0 for absent. The pool's page table gives slab and offset, as it does now.
- **To another mesh** (a portal): that mesh's record index. The record names its root page.
- **Generations:** a directory entry is 32 bits: 20 for the pool page id and 12 for a generation, raised when the pool page is
  given a new owner. The default pool needs at most 36 × 16,384 ids, which fits 20 bits. Anything kept across frames stores the pair.

The directory is written in place when pages come and go, exactly as the page map is today. The plan's rule therefore stays: a page is
reused only after the frames that could read the old entry.

### 2.2 Records

| Record | Contents | Place |
|---|---|---|
| Child block | up to 8 sibling nodes, contiguous as today, so one read covers them | one page, never split |
| Leaf | node metric, group fields and segment merged; one group record per group beside its leaves | hierarchy or root page |
| **Child link**, about 48 B | bounds, errors, flags, first page and page count of a refined group | in the *parent's geometry page*, one per refined group |
| Portal | target mesh record, transform, material base | hierarchy or root page |
| Page header patch, 4 B | the mesh record's index, written at commit | every page |

**The child link is the only real duplication.** Cluster culling must weigh a cluster against the group it refines into (line 5114).
At most one is needed per segment: 139,458 × 48 B = 6.4 MiB, under 0.1% of page data. In return, cluster culling finds it in the page
it is already reading, instead of loading the metadata row, its own group, the part's metadata row and the child group.

### 2.3 Mesh data and instance data

Assembly transforms are mesh data: they place a part in its root and are the same for every draw. But the visible cluster's side band
carries a **global transform index** that raster and resolve read much later. It becomes page id plus index, 32 bits, and those pages
must stay resident for the frame. They do, since a page in use is touched and retired pages wait. Skinning slots, wind state and
draw transforms are per instance and stay global.

## 3. Hierarchy and geometry: how to share pages

| | A. Hierarchy with the geometry it leads to | B. Separate pages | C. Mix: root page, spill to hierarchy pages |
|---|---|---|---|
| Bytes per page | geometry page: 74 KiB on average, of which a few hundred bytes hierarchy | hierarchy page: all hierarchy | root: hierarchy plus the coarsest groups |
| Pages without geometry | **72% of groups have no geometry page to go in** | none | none |
| Pages read per descent | one per level of detail | hierarchy pages, usually 1 | usually the root page only |
| Wasted loads | **high**: about 74 KiB fetched to read about 0.3 KiB and perhaps reject it | none | none beyond what is pinned already |
| Eviction | evicting geometry removes the way to finer groups | independent | root stays; the others independent |
| Small meshes | good, one page | **poor**: 4 KiB minimum each, 225 MiB for 91 MiB of tables | good, usually fits in space already allocated |

**Recommendation: C**, for reasons the data makes plain:

- The coarsest groups' pages must be resident anyway. In **31,671 of 37,154 meshes (85%) the whole hierarchy fits in the unused end
  of one of those pages**, at no cost. For 5,446 it would push the page into the next size class; those need 115 MiB more if done
  naively, so give them a hierarchy page of the smallest class that fits. 37 do not fit at all and must spill.
- Spill only above **64 KiB** of hierarchy: 106 meshes. Group whole subtrees into 64 KiB pages and keep the upper nodes in the root.
- Keep the two budgets separate. Hierarchy pages are few, small and needed first, so they should not compete with geometry for
  eviction. A cap for them of 5% of the pool is a starting guess.

A has a further problem. Traversal goes down one tree per level of detail over *all* groups, not from parent group to child group. A
finer group's leaf is reached without passing through its parent's geometry. Storing the leaf there would tie two unrelated orders together.

**Partial residency of a hierarchy saves little.** All hierarchy above 64 KiB per mesh is 13 MiB for the entire cache. What
saves memory is not loading a *part's* root page. Epic's Nanite talk, as I found it summarised, keeps the whole culling hierarchy
resident because it is small and because traversal must look beyond the streaming cut
([Karis, Stubbe and Wihlidal 2021](https://advances.realtimerendering.com/s2021/Karis_Nanite_SIGGRAPH_Advances_2021_final.pdf); I could
not open the slides themselves). For very large scans the balance may differ; the cache has only three such meshes.

**Several meshes in one page?** Not recommended. 5,585 meshes have under 4 KiB of data, so it would save their rounding, but a page
could then leave only when all its meshes do, and each would need its own place in it. Rounding overall costs 24% (10,017 MiB
against 8,077), mostly in large pages. A 2 KiB class or finer class steps would be simpler to try.

## 4. A partially resident hierarchy

### 4.1 Does today's cut rule carry over?

Today's rule: a cluster is hidden when the group it refines into is wanted *and resident* (`CLodRefinedChildSuppressesParent`, 3050).
The finer group draws when it is wanted *and resident* (`CLodPrepareRenderableLeaf`, 3156). Both use the same group record and one residency
bit per group, so all clusters on both sides decide alike. **The rule carries over if "resident" keeps meaning "can really be
drawn". There are two concrete cases where it would not:**

1. **Geometry in, leaf out.** The parent is hidden because the finer group's bit is set, but the hierarchy page with that group's
   leaf is absent, so traversal never reaches it. Nothing draws. *Fix:* a group counts as resident only when its geometry pages
   **and the hierarchy pages on the way to its leaf** are in. Install in that order and evict in reverse. Commit already holds a group
   back until its parent is resident, and eviction already takes descendants along (`CLodStreamingResidencyCommit.cpp`, about 405).
2. **Page-less groups count as resident without a test** (3017: `if (group.pageCount == 0u) return true`). A merged node's
   clusters refine into exactly such a group, whose job is to open the portals. Today this is safe because parts register before the
   root and their coarsest groups are pinned. If a portal may lead to an absent part, the merged geometry would hide and nothing would
   replace it. *Fix:* the page-less group gets a real bit, set only when **every** portal beneath it can draw. It must be one bit for
   all of them, because the siblings switch together.

Portals with no parent proxy are open at every distance (2840) and have no stand-in, so the parts they open stay pinned. The voxel branch
reads a second record (`CLodViewGroup`, 2798), which must be in the same page as the first.

With those two definitions the cut is unchanged, and nothing in simplification or error evaluation needs to change.

### 4.2 Requests

- **A missing page is requested by name**: mesh record and mesh page index, in the existing request list. `CLodStreamingRequest` has
  a spare word (`reserved`). For a portal the page is the part's root, index 0.
- **Priority:** the projected error of the node whose child block is absent. A node's error is the largest below it, so a
  hierarchy request ranks at least as high as the geometry it leads to. Use the existing 16-bit priority, and break ties for hierarchy.
- **What the CPU still needs:** today one request brings in all missing ancestors, because the CPU knows every parent
  (`QueueLoadRequestWithParents`). Keep a compact parent and page list per loaded hierarchy page. DirectStorage uploads never show the
  CPU the bytes, so hierarchy pages must be read through memory.

**Round trips for a deep descent**, each being readback (a ring of three frames), read, upload and commit:

| Case | Today | Proposed |
|---|---:|---:|
| Mesh whose hierarchy is in its root page (99.7%) | 1 | 1 |
| Large hierarchy, spilled one level | 1 | 2 |
| Through a portal to an absent part | 1 | 2 |
| Through a portal to a large absent part | 1 | 3 |

When the camera moves fast, the stand-in stays on screen for one or two more round trips. Two things limit this: when a merged node's
geometry is requested, also request its parts' roots, and load all hierarchy pages of a mesh together when they total under 256 KiB.

### 4.3 Per path

| Path | Effect |
|---|---|
| Pure compute (default) | A traversal record is 12 B, with 29 bits of node id and three flags. A page id (20 bits) and block index (12 bits) fill a word, so the flags need another: 16 B, and each 4M frontier grows from 46 to 61 MiB. Replay stores the same address |
| Work graph | Shares the functions, so it follows if S6 moves them to a header. Must keep compiling; not tuned |
| Shadow views | They already request what they miss. Pages drawn before a missing part arrived must be drawn again; today's list of such cases is keyed by group and must be keyed by page |
| Ray tracing view | Traverses off screen but does not stream. It will see fewer hierarchies there and use coarser stand-ins, as it already does for geometry |
| CLAS and BLAS | Built from the visible list, so they need the group's cluster ranges, which move into its pages. CLAS state must be rekeyed from global group to page and group within it. **The hardest rekeying.** BLAS keys follow the CLAS and need no change |

### 4.4 Merged meshes as plain hierarchy

A portal becomes a child link whose target is another mesh's root page, and may be absent. What is special today, and what happens to it:

| Today | Where | Goes away? |
|---|---|---|
| Parts register before their root, so that the target node index is known | `StaticImportStreamingPump.cpp:198`, `CLodGeometryStore.cpp:970-990` | **Yes.** A part needs only a record, made from the cache name the root already stores (`externalParts`) |
| The root's template activates and pins all its parts | `CLodGeometryStore.cpp:515` | **Yes.** An open portal asks for the part's root page |
| `hasPortalParts`: parts may not have portals | `CLodGeometryStore.cpp:982` | Not by the format. A portal *replaces* the transform instead of composing it, and palettes are keyed by transform. Until that changes the builder must keep embedding copies |
| Page-less children groups | 3017 | They stay, but as ordinary groups with a readiness bit |
| `CLOD_GROUP_FLAG_MERGE_CHILD` (removed in stage 2 of the parts plan) | `CLodMeshAsset.cpp:142` | **Yes**, if every group stores its streaming parent the same way |
| Part lookup through `partIndex` in cluster culling | 4793-4799 | **Yes.** The page header names its mesh |
| `CLOD_MESH_FLAG_PART_PORTAL_ROOT` and ray tracing slots per occurrence | `rayTracingSceneBuild.hlsl` | No. One draw still makes many placed instances |
| Palette, material bases, displacement row of the root | `MeshManager`, `clodMaterialPalette.hlsli` | No. They name host materials, and the merged stand-in uses the same slots, so the materials load with the root |
| Reference counts from root to part | the plan, section 5 | **Smaller.** A part's record must outlive the roots that name it; its pages need no count |

## 5. What it does to the stream-out plan

### 5.1 Item by item

| Item in the plan | With self-contained pages |
|---|---|
| Stage 0, measure | Stays |
| Stage 1, idle static templates | **Stays unchanged.** Use counts and unpinning do not depend on the format |
| Stage 2, retire in the store | **Smaller**, L to M. Freeing a mesh is: evict its pages, clear its record |
| Stage 3, retire from the hosts | Stays. Asset libraries, templates, palettes and buckets are outside CLod |
| Stage 4, give slabs back | Stays, slightly harder: root pages sit in slabs and cannot simply be evicted |
| Stage 5, shrink tables | **Disappears** |
| Stage 6, move meshes to compact tables | **Disappears** |
| Handshake 1 and 2, unused, close | Stay |
| 3 to 5, cancel, empty, drain | Stay, per page instead of per range |
| 6, forget the range everywhere | **Mostly disappears**: page generations reject late answers |
| 7 and 8, reply, free fourteen ranges | One record to free, after the frame wait |
| Row and index reuse | One record and page ids, both with generations |
| CLAS signature fault | Fixed by including the page generation. **The plan's fix is a small change and works today** |
| 2^20 page-map limit | Becomes a limit on *resident* pages. Not pressing either way |
| Shared parts | Counts shrink to record lifetime |
| CPU state per group (about 200 B, some 77 MiB for the whole cache) | Per page, about a quarter as many entries. A real saving |

Owner decisions in the plan: 5 (compact the tables) and 7 (widen the page map) **disappear**. 1, 2, 3, 6 and 8 remain. 4, letting
libraries drop records, stays necessary: a mesh is still held by them.

### 5.2 Total work

| | Plan as written | Format, then stream-out |
|---|---|---|
| Common to both | stages 0, 1, 3, 4: S + M + L + M | the same |
| Store retirement | L | M |
| Tables: shrink and move | M + M, the second probably never | none |
| Format work | none | L + L + L + M (section 7) |

The format saves roughly one large and one medium stage and costs about four. It is worth doing for other reasons: portals into absent
parts, one data path, less CPU state, smaller global tables, and content with far larger hierarchies. It is not a shortcut to stream-out.

### 5.3 Compaction, and ORG's tools

Compaction of tables is no longer a subject. Everything lives in pages of fixed classes, so a hole is just a free page. A page is
moved either by **evicting and loading it again**, or by **copying it and changing one directory entry**, which only becomes
possible with this format, because nothing inside a page depends on where it is.

- `RangePool` still does not fit well: it manages variable objects in its own 16 MiB pages, and CLod has fixed classes in slabs with
  descriptor indices in shaders. Its *pattern* fits: copy, switch at commit, reuse the old bytes after the frames.
- `Mover` could move whole slabs, but emptying a slab is still cheaper.
- Copying helps where eviction cannot: root and pinned pages. That replaces the plan's "load again, then swap" for pinned slabs.
  CLAS info names the page a cluster was decoded from, so a moved page still means rebuilding its CLAS.

## 6. Costs and risks

**GPU cost.** On the Zorah scene (`docs/culling-optimization-experiments.md`), cluster culling took 2.2 of 3.4 ms and node and leaf
traversal about 0.6 ms.

| Loop | Today | Paged |
|---|---|---|
| `PureComputeTraverseFrontierCS`, inner node | metadata row, node, up to 8 children | page-table read, node, up to 8 children; one directory read if the children are in another page |
| Same, leaf | node, group, segment, child group, page map, residency word | leaf record, child link, directory reads. **Probably fewer dependent reads** |
| `ClusterCullBody` | metadata row, own group, part's metadata, per cluster the child group and residency word | page header, per cluster the child link and a directory entry. **Probably fewer** |
| Material slot, resolve, ray hits | group, part metadata | page header |

Risks to that picture: reads become raw loads from slabs chosen per thread, which can cost registers. These kernels are limited by
latency and registers, and one register step was worth 10%. Records also grow by a word. **Whether the result is faster or slower is
unknown and must be measured before the format is fixed.**

**Other costs**

- **Caches:** every CLod cache rebuilds once (the whole cache pack was 32 GiB in the last preprocess log; CLod was 8 of 11 GiB in the pack read here). NIF and USD payloads embed the same data and change too.
- **Disk size:** below 1% more, for child links and padding.
- **Reach:** about 20 shader files read groups, segments or the metadata row, and about 50 C++ files name these arrays or similarly
  named ones. That includes the builder, merger, validator, CLodEval, SARP's grass generators and micromap baker. Path: extend the schema first,
  then give readers a view so that most of them do not care.
- **Debugging:** a wrong global index is easy to inspect; a wrong page link shows as missing geometry some frames later.
- **Backends:** raw loads mean the same on D3D12 and Vulkan. Ray tracing has only run on D3D12, so its rekeying is untested on
  Vulkan.

## 7. What to do now

### 7.1 Should stream-out wait?

**Partly.** Split the plan by what it touches:

| Do now, kept under any format | Wait | Would be thrown away if done now |
|---|---|---|
| Stage 0, measure | Stage 2, retire in the store | Stage 2's range handling, about half of it |
| Stage 1, use counts, idle templates release pinned pages | Stage 3's part that needs stage 2 | Stage 5 |
| Stage 3's groundwork: `ReleaseAsset`, counts on palettes and buckets | Stage 4, pinned slabs, until moving pages is decided | Stage 6 |
| The CLAS identity fix, small | | |

**Is there a real problem while waiting?**

- *Tables:* no. They are bounded by the content: at most 91 MiB for this cache, times the published copies and the CPU image.
  A session cannot grow past that unless the same mesh is registered again under a new asset. Stage 0 should watch for exactly that.
- *Page-map limit:* no, 12% for this cache.
- *Pinned pages:* **yes**, up to about 1.7 GiB if a session visited everything, outside the pool's budget. Stage 1 fixes it.
- *Hosts with much larger or unbounded content* (the Community Shaders fork, streamed scans) could reach the limits sooner. If one
  is planned soon, stage 2 should not wait.

### 7.2 Stages for the format

Each leaves the tree working.

| Stage | Content | Size | Risk |
|---|---|---|---|
| **F0. Decide cheaply** | Measure two shader experiments with today's cache (below) | S | Low |
| **F1. Portals to absent parts** | A real readiness bit for page-less groups; parts no longer pinned by their roots; open portals request their part. Parts still register | M | Medium: a wrong bit makes a hole |
| **F2. Relative indices** | Rows hold mesh-relative indices, bases come from the metadata row; portals name a mesh record. Same cache | M | Medium: touches every reader, no visible change expected |
| **F3. Metadata in the schema** | Nodes, groups, portals and links described in `clod_page.format.jsonc`; one serializer | M | Low; one cache rebuild |
| **F4. Root pages** | Hierarchy packed with the coarsest groups; directory; 64 B mesh record; tables deleted. Every hierarchy still loads whole | L | **High**: traversal, streaming keys |
| **F5. Page keys** | Residency, touched bits, requests, shadow dependencies, CLAS and micromap state keyed by page with generations | L | **High**, ray tracing most |
| **F6. Spilled hierarchies** | Hierarchy pages for the 106 large meshes; residency rule 1; loading order | L | Medium. Skip unless content needs it |
| **F7. Stream-out** | The reduced stage 2, then the rest of stage 3 | M + L | Medium |

F1 and F2 are worth having even if F4 never happens. F2 also makes a cheaper alternative possible: **one block per mesh** holding all
its rows, in one buffer. That gives a single range to free and lets a mesh be moved by a plain copy, so `RangePool`-style compaction
fits. It delivers most of the stream-out simplification for M instead of L + L. If F0 shows paged traversal to be slower, stop there.

**F0's experiments**

1. Copy the node table into a raw buffer reached through a page-table read, keep everything else, and time traversal on Zorah and on a
   Skyrim view.
2. Add the child links as a side buffer beside the clusters, and time cluster culling with and without the group reads.

Go on to F4 only if the sum of both is no slower than today, within 2%. Also count, over a session, how many parts are pinned only
because a root names them. That number decides the value of F1, and the cache alone cannot give it.

### 7.3 Decisions for the owner

| # | Question | Recommendation |
|---|---|---|
| 1 | Does stream-out wait for the format? | **Only the table work** (stages 2, 5, 6). Do stages 0 and 1 now |
| 2 | Is the format worth doing at all? | **Decide after F0.** Its case is portals, CPU state and larger content, not stream-out |
| 3 | How is hierarchy stored? | **Root page with the coarsest geometry; hierarchy pages only above 64 KiB** |
| 4 | Must hierarchies be partially resident within a mesh? | **Not in the first version.** It affects 106 of 37,154 meshes and 13 MiB. Let whole parts be absent instead |
| 5 | Do merged roots stop pinning their parts, at one more round trip when the camera approaches? | **Yes** (F1) |
| 6 | Accept one block per mesh as the end point if paged traversal is slower? | **Yes** |
| 7 | Allow one full cache rebuild? | **Yes, once**: put F3 and F4 in the same schema bump if they come close together |

## 8. Not checked

- No timing was taken; every GPU cost here is counted from reads in the code.
- The cache is from 2026-12-16. Newer merge settings may change the share of merged meshes.
- The pinned figure counts the pages of parentless groups in every mesh, embedded copies included, and assumes all meshes are
  active. The benchmark log of 2026-12-23 had 504 MiB of pinned slabs after one load.
- How many parts are placed directly as well as through a merged root.
- Whether the visible cluster can drop its 21-bit group id in favour of the page. It already carries the page, but every reader of the
  id was not traced.
- How often the published tables' copies are all alive at once.
