# CLod parts: one paged geometry format, everything streamed

Status: plan, 2026-12-27. Nothing here is built or timed. It replaces the format proposal in
[clod-self-contained-pages.md](clod-self-contained-pages.md) ("the study") and most of the store work in
[clod-streamout-plan.md](clod-streamout-plan.md) ("the stream-out plan"). Section 1 audits the study.

Code claims were read in the code. Data claims were measured on the study's cache (`D:/sarp_op97b_cold`, 37,154 meshes, schema 85).
Shader line numbers are from `Plugins/ClusterLOD/shaders/`, which is being edited, so they may move.

## 0. In short

- **Goal.** All geometry data of a part lives in pages: hierarchy, links, portals, transforms and clusters. The fourteen global
  tables go, except the host's template rows. What remains per known part is one 32-byte record.
- **Three concepts.** A **part** is a self-contained piece of geometry. A **portal** is a link in a part that opens another part. A
  **root** is a part the host loads directly instead of one reached through a portal.
- **Loading a root loads that root.** The parts behind its portals stay on disk until a view wants a group that needs them.
- **Merged geometry is ordinary geometry.** A merged cluster refines into *one member*: one part, or one child node. So nothing waits for
  unrelated parts, and no group is ever "opened" ([design](clod-page-requests-only.md)). Only portals remain special, and only because they name another part.
- **Cuts can cross parts.** Some merged groups can draw while their neighbours have refined through portals, at any depth, with no shader
  special case. The builder makes this work by starting each merge from the level of the part that suits it, not always from the
  part's coarsest.
- **One residency rule.** Every "can the finer level replace this?" question becomes a test of **page** words. Before stage 2 there were three
  different rules, and one of them could leave holes.
- **The page becomes the unit of streaming.** Requests, residency, use and eviction are per page. Groups remain only as the unit
  of level-of-detail choice.
- **Order of work.** First the residency rule on today's tables, then the format with one cache rebuild, then page identity
  downstream of culling, then traversal, then delete the tables. Each stage leaves the tree working.
- **Main risk.** Traversal and cluster culling speed. Stage 0 measures it before the format is fixed.

## 1. Audit of the study

### 1.1 What holds up

- The table inventory, the size totals and the pinned figure. I recomputed the pinned pages and got the same 1,679 MiB.
- A root page per mesh, holding the hierarchy and the coarsest geometry.
- Keeping finer geometry out of the hierarchy's pages.
- Child links stored beside the parent's clusters.
- The warning that page-less groups count as resident without a test.

### 1.2 What is wrong or missing

| # | The study says | What the code or data shows | Effect here |
|---|---|---|---|
| 1 | The page-less rule is safe today, because parts are pinned | Portals are not the only children of a merged node: 17,457 of 36,090 page-less groups also stand for **merged siblings, which are streamed**. The parent hides as soon as that group is wanted (`workGraphCulling.hlsl` 3017), whether or not the sibling is in. By reading, that is a hole today until it loads. `MergeHierarchyTests` now shows it (stage 0) | Make the siblings one ordinary group (section 3.2) |
| 2 | One bit on the page-less group is enough | Portals and siblings decide for themselves: `CLodInstanceRootWantsTraversal` and `CLodPrepareRenderableLeaf` never look at the page-less group. With only the parent gated, both levels would draw. The first also opens a portal when the *parent's* pages are missing, a second rule the study does not mention | Same: one group, one word |
| 3 | Portals without a stand-in are an edge case, so keep their parts pinned | **4,806 of 6,318 merged roots have them**, 19,310 portals in all. Pinning them forces the loads we want to avoid | Section 3.5 |
| 4 | A part needs only a record, so eager loading goes away | It starts earlier. `MergedMeshAssetSource` loads every part's **whole asset** before the root is ready, and the root's palette takes its materials from those loaded meshes | Host work is its own stage (stage 4) |
| 5 | DirectStorage never shows the CPU the bytes | Ordinary pages are read through a mapped file and uploaded by the CPU. Only pinned pages use GPU reads, and those are checksummed through the mapping first (`CLodDiskStreaming.cpp` 379-415) | No obstacle to parsing pages on the CPU, though this plan avoids needing to |
| 6 | One readback ring of three frames per round trip | The ring has at least 8 slots, but latency depends on fences. A code comment puts a load at about 150 ms. The residency bit goes up in a second upload after the payload | Round trips cost more than implied (section 6) |
| 7 | "Coarsest groups" have spare room in their pages | The packer's test for "coarsest" ignores the merge flag, so merged children share those pages | Fix the packer's rule; pack the base on purpose |
| 8 | Group residency can become page residency | Not by itself: 11,500 pages hold several groups, and in 11,398 of them the groups have different parents. One such page can depend on up to 46 others | New packing rule. Costs 0.7% (section 4.4) |
| 9 | `.clodmeta` is the metadata to convert | NIF payloads and grass data embed their own copies | They must store a reference instead |
| 10 | The ray tracing view just sees coarser stand-ins | True for parts behind portals. But today everything's coarsest level is pinned, so rays always hit *something*. Without pins, an unloaded root is missing from reflections and shadows | Roots are held by the host (section 3.6) |
| 11 | A traversal record grows to 16 bytes | It can stay at 12 if a part's hierarchy blocks are at most 32 KiB (section 4.5) | No larger frontiers |

Two defects found on the way, both fixed in stage 0 (`Regression_clodrt_group_identity`):

- **CLAS reuse.** The signature that validates a cached CLAS covers only page placement. If another mesh got the same group index
  and pages, the old CLAS would pass. Nothing frees group indices today, so it could
  not happen yet. The signature now starts from the group's bounds, errors and counts.
- **Ray traced visibility.** Its hash key keeps 20 bits of the CLAS ID (`rayTracedVisibility.hlsl` 54), but there are 2^21 IDs. Two
  clusters of one instance could be taken for the same record. The key now holds 22 bits of CLAS ID and 21 bits of each draw, and ray
  tracing stays off, with a message, if a pool is larger than that.

### 1.3 Where the study's recommendation changes

The study asked whether the format is worth its cost *for stream-out*, and answered no. With "nothing unneeded is resident" as the goal,
the answer changes, but the numbers should be clear about where the gain is. The coarsest pages of the whole cache:

| Loaded because | Meshes | Coarsest pages | What frees it |
|---|---:|---:|---|
| It is a merged root | 6,318 | 512 MiB | The host releasing the root |
| Only a root's portal names it | 13,334 | 461 MiB | **Portals loading on demand** |
| Neither; placed directly | 17,502 | 707 MiB | The host releasing the root |

- Portals on demand save at most 461 MiB over the whole world, and less in one scene, because roots share parts.
- They also save the CPU work of importing every named part before a root can draw. That may matter more for load time. It is not
  measured.
- The larger share needs hosts to release roots, which this plan makes simple: a handle, not a retirement protocol.

## 2. Terms

| Term | Meaning | Replaces |
|---|---|---|
| **Part** | A self-contained piece of geometry: its pages, and nothing outside them | mesh asset, merged mesh, external part, assembly part |
| **Entry level** | The level of a part that merged geometry above a portal was built from. Chosen per placement by the builder | |
| **Root** | A part the host loads directly. A *role*, not a type: the same part can be a root and also be reached through portals | merge root, hierarchy root, static template's mesh |
| **Part instance** | An entry in a part's instance table: another part, a transform and a material base | assembly instance, assembly transform |
| **Portal** | A part instance and a link to the page it enters at. It opens the part at a target node. Normally an instance has one portal | assembly instance, `INSTANCE_ROOT`, part portal |
| **Link** | What a run of clusters refines into: a sphere, errors, and one or more target pages, in its own part or in others. A portal carries, bit for bit, the link of the clusters that stand in for it | refined group, group with portals |
| **Member set** | The children of a merged node that refine together, normally one. Several where a surface crosses them, where one voxel covers them, or where they are too small to be worth a group each | |
| **Source entry** | Of a portal: the page of the clusters that carry its link, or, if none do, of the next coarser group. The portal opens only while it is in | |
| **Placement** | One part as reached through one portal under one draw | occurrence |
| **Merged part** | A part whose geometry was simplified from other parts. Matters to the builder only | merged mesh |
| **Base** | What must be in memory before a part can draw at all: root page and coarsest groups. Pinned for held roots only | coarsest ranges, root groups, pinned groups |
| **Root page** | A part's first page | |
| **Top node** | Where traversal of a part starts | root node |
| **Group** | The unit of level-of-detail choice: clusters, or portals, which appear and disappear together | also the page-less children group, assembly proxy and merge child |
| **Run** | One group's clusters within one page | segment, group chunk |
| **Cluster** | The unit of culling and raster | meshlet |
| **Entry** | One word in a part's directory: a page, usable or not | page map entry, non-resident bit |
| **Part record** | A known part's row on the GPU | mesh metadata |
| **Template**, **draw** | Host rows: a root with its materials; one placed object | mesh template; mesh instance |

Rules:

- "Root" is never used for a node, a group or a level. "Root constants" and "root page" are the only other uses.
- "Mesh" means the host's source mesh. "Instance" is for ray tracing instances and skinning.
- "Terminal" is dropped. Today it means the finest geometry for a segment and a stuck coarse group for a group.
- There are no links to nodes within a part. A piece used several times inside one asset is a part of its own. Several parts may share
  one file.

The glossary, with what the code calls each today, is `Plugins/ClusterLOD/docs/glossary.md` (stage 1).

## 3. Residency

### 3.1 The directory

Each root page contains the part's **directory**: one 32-bit word per entry.

| Entry | Word when usable |
|---|---|
| 0: the root page itself | (its address is in `CLod::RootPages`, one word per part) |
| A geometry or hierarchy page | pool address, 20 bits, and flags |

- Zero means not usable. A further flag marks an entry that can never load, so shadows do not wait for it, as today.
- The CPU makes an entry usable only when **everything it depends on is usable**. The GPU never checks a chain.
- Entries change at one point in the frame's graph, before culling, so every reader in a frame decides alike.

What an entry depends on is worked out offline and stored in the part's file:

| Entry | Depends on |
|---|---|
| Geometry page | the pages of its groups' parents, and the hierarchy pages on the way to its leaves |
| Hierarchy page | its parent hierarchy page |

All of them are in the same part. A target in another part is tested by whoever refines into it, and is nobody's dependency.

These dependencies have no cycles. I checked all 111,025 pages of the cache; the only loops are pages that hold both a parent and its
child, which load together anyway.

### 3.2 Merged geometry is ordinary geometry

**Does a merged part hide all at once today?** Not the whole part, but each merged *node* does. A merged part is a tree of nodes with
about 8 children each, and different nodes already refine independently. Within one node everything switches together.

**That is what an ordinary group does too.** Clusters made by simplifying a group all hide together when that group is wanted. Merged
geometry differs only in how the builder writes it down:

| | Ordinary geometry | Merged geometry today |
|---|---|---|
| A cluster refines into | a group with clusters | a page-less group with nothing in it |
| The finer content is | that group's clusters | separate groups and portals, each carrying a copy of the page-less group's bounds and error |
| Finer content is resident when | the group's bit says so | assumed |

**So they can be one group** (what stage 2 built; stage 2c then split it by member, which removed the wait for unrelated parts). The page-less group takes its children's clusters and portals as members. Each child's clusters go on
refining into their own finer group, which a group's runs already allow.

I checked this on all 6,318 merged parts. **Every child has exactly the bounds and error of its page-less group**, so the cut does not
change. The 36,090 page-less groups become:

| Group | Count |
|---|---:|
| Portals only | 18,633 |
| Clusters and portals | 16,983 |
| Clusters only | 474 |

The combined groups hold 24 clusters at the median, 75 at 90% and 193 at 99%. **Five exceed the limit of 512**; the builder must give those
nodes fewer children.

**What goes away:** page-less groups, `CLOD_GROUP_FLAG_MERGE_CHILD`, the proxy group per portal, the parent lookup made for merged
children, their exemption from the coarsest set, and the sibling hole of section 1.2.

**The rule for the cut**, for every group:

- **A cluster is hidden** when the group it refines into is wanted and usable.
- **A cluster draws, and a portal is entered,** when its own group is wanted and usable.

Both read the same word: the group's own entry if it has portals, otherwise its first page's. So there is neither a hole nor a double
draw. Traversal still visits groups that are not usable, to request them, so all levels wanted within one part are requested in the same
frame.

**What cannot be made ordinary:**

- **A link may name a page of another part.** Nothing else about portals is special.
- **Voxels.** A voxel group's kind and material slot are group flags, so today triangles and voxels, or two voxel materials, cannot share a
  group. The new format moves both to the run. Seven parts in this cache have a voxel branch.

**Regrouping: for one surface in pieces, not for merged objects.** Clusters can be regrouped by neighbourhood at each level, as the ordinary
builder does, instead of staying in a fixed tree.

- **Terrain is built this way since stage 2d.** Its chunks are pieces of one surface, and in a fixed tree their shared borders stay locked
  at every level. Regrouped, a border is inside a group one level later. The result is one ordinary part without portals, and distant terrain
  takes about half the triangles.
- **Merged objects keep the fixed tree.** They share no surface, and in a prototype on Zorah regrouping gave no clear gain in triangles and
  kept more in memory ([findings](clod-cross-part-cuts.md), section 5.5).

### 3.3 Cuts across parts

Measured and prototyped in [clod-cross-part-cuts.md](clod-cross-part-cuts.md).

**No special case is needed to hide what stands in for a part.** The stand-in's clusters refine into the group that holds the portal, and the
portal belongs to that same group. Both sides test the same sphere, error and word, so they cannot disagree. The builder has one duty:
**a portal is one indivisible member when groups are formed.** The error metrics do the rest.

**What a cut can then do:**

| | Possible |
|---|---|
| One merged group draws while the next has refined through its portals | yes |
| Different parts, or different placements of one part, at different levels | yes |
| Different groups inside one placement at different levels, once its portal is open | yes |
| The same through portals within portals | yes, once stage 9 allows them |
| Half of one placement refined through its portal, the other half still merged | **no** |

The last row is no different from any ordinary group, which also switches whole.

#### Where merging starts: the entry level

Until stage 0b a merge always started from a part's **coarsest triangles**. That is a poor source when the part's last levels are crushed: a
part simplified to a blob 1.7 times its own size gives a merged group at least that wrong. Stage 0b replaced both rows of the merge
builder below with one rule.

**The voxel paths already avoided this:**

| Path | What a merged level is made from |
|---|---|
| Assembly builder, voxels (`selectAssemblySourceGroup`) | The coarsest level of the voxel tail that is fine enough for the assembly's grid |
| Merge builder, voxels | The level where the part switches to voxels, below its voxel tail |
| Merge builder, **triangles** | **The part's coarsest groups, always** |

In all three, the portal opens the part at its **top node**. The part's own cut then picks the level: once a parent of error E is no longer
good enough, the part draws groups finer than E and passes over its coarser ones. So starting a merge at a finer level changes the
builder, and **neither the shaders nor the portal record**.

**The rule, for triangles and voxels alike:** use the coarsest cut of the part whose error is at most a share F of the *placement's own*
radius, and at most half the region's error cap if there is one. F = 0.3 is the starting value.

Measured with the Zorah prototype ([findings](clod-cross-part-cuts.md), section 9), triangles drawn:

| Scene, distance | From the coarsest level | Entry level, F = 0.3 | Part finished, for comparison |
|---|---:|---:|---:|
| A, 32 radii | 68,216 | **46,661** | 46,973 |
| C, 16 | 496,362 | **261,380** | 389,366 |
| C, 32 | 360,429 | **88,774** | 302,097 |
| D, 8 | 277,892 | **162,893** | 181,975 |
| D, 32 | 75,691 | **28,682** | 46,657 |

- **The price** is merged geometry stored per root: 8.5 k to 44 k triangles in A, 7 k to 335 k in C, 326 k to 732 k in D. Triangles in memory
  were about level or lower in A and C. In D, which has many small parts, they rose by up to 72% (357 k to 615 k at 4 radii) and fell only beyond 16 radii.
- **SARP** gains stand-ins (section 3.5). Of its 256,833 portals, 33,957 would enter finer; the rest already start from a level that is
  accurate for their size.
- The voxel assemblies size the entry by the whole assembly. In the prototype, the placement's own size worked better in scene D.

**When a portal is ready.** When its link's targets and its source entry are usable. The part opened through its top node could briefly show a level *coarser*
than the merged group it replaced, so the target is the page of the part's **entry level**, whose word already covers the coarser pages it depends on.

**What it settles about parts with several coarsest groups.** They need no special builder step. The current builder's last resort
nearly always ends a part in one group (in SARP, all but one of 13,334), and the bad quality of that last level no longer matters to
merges. The step "finish the part" from the earlier version of this plan is dropped.

#### Several portals into one part instance

The format separates the two things a portal says today. A part has an **instance table** (which part, where, with which materials), and a
**portal** is an instance number and a target node. Any number of portals may lead into one instance.

**The format allows it; the builder emits one portal per instance for now.** The split costs a 4-byte index per portal. It is also the natural
place for what belongs to an instance and not to a portal: the ray tracing instance, the material base, and a "ready" entry if one is needed.
The triangle and voxel branches of a forked part, two portals today, share one instance.

**What several portals would need:**

- **Together they form a complete level.** A finer group is usually shared by several coarser ones, so it can only open when all the
  portals above it are open. Groups can therefore open at different *times*, but one instance can seldom be entered at different *levels*.
- **Shared finer groups are reached once**, by a portal of their own, or by giving each group one owner among its parents.
- **A ready entry per instance.** Pages of a part are shared by all its instances, so a page's own state cannot say that one instance is only half
  open. Without this entry the prototype drew millions of surfaces twice or not at all when pages were missing.
- **One traversal bit**, for "this group is entered from outside: ignore its own error, and do not hide clusters while the instance is half
  open". The record has none free.
- **Locked seams** between the parent's groups.

**Why not now:** there is almost nothing to split. In SARP's cache, 37,582 of 37,630 levels that can refine are a single group. Of the 48 others, 42
cannot be split into independent pieces. In the prototype, entering 105 placements through 510 portals changed the triangles drawn by -5% to
+8% ([findings](clod-cross-part-cuts.md), section 10).

**When to use it:** very large parts among small ones, such as a floor or cliff face of millions of triangles, where the near end should be
open and the far end merged. Splitting such a part into several parts when it is built does the same with no runtime cost, if its pieces can keep
their shared border locked.

### 3.4 What refining into portals costs

A cluster waits for what it stands for. Tamriel's 5,130 merged roots, measured offline before stage 2c:

| | Median | 90% | 99% | Most |
|---|---:|---:|---:|---:|
| Members of a node | 8 | 8 | 15 | 29 |
| Distinct parts a group with portals waited for (stage 2) | 5 | 8 | 14 | 33 |
| **Members one merged cluster has triangles from** | **1** | **2** | **3** | **8** |

| Per merged root | Median | 90% | 99% | Largest |
|---|---:|---:|---:|---:|
| Distinct parts it names | 18 | 56 | 151 | 448 |
| Their coarsest pages (loaded today) | 0.88 MiB | 2.2 MiB | 4.7 MiB | 14.7 MiB |

Parts that are off screen are needed only by a cluster whose member set has more than one member.

### 3.5 Portals without a stand-in

Three quarters of merged roots have portals with no merged geometry above them. Nothing covers for such a part while it loads.

- Each becomes **a top group with one portal**, requested when a view sees it. It is not part of the base, so it holds up neither the
  root nor the other portals.
- When a host loads a root, these parts are also queued as low-priority reads, so they are usually in before they are seen.
- They concern 1,525 distinct parts and 94 MiB for the whole world, so the cost of being generous here is small.
- **Most of them exist only because merging starts at the coarsest level.** For 17,152 of 19,299 (the triangle branch), the part's coarsest
  error is over SARP's cap of 440, so nothing may stand for it. Every one of those parts has a finer level under half the cap, of 9
  clusters at the median. With the entry level of section 3.3, at most 4,409 of the 4,806 merged roots concerned would have none left.
  That was an upper bound. **The real build (stage 0b) leaves 47 of 21,130 portals without a stand-in**, on the cache of that day.
- The other 2,147 are nearly all exact parts (no simplification error) that found nothing to merge with, or did not fit the budget.

### 3.6 Who asks for what

| Asked by | What | How long |
|---|---|---|
| **Host** | A root, through a `RootHandle` | Its base stays while the handle lives |
| **Views** | Pages, by request | Until least recently used |

- Hosts hold roots, so nothing the host considers loaded disappears from reflections or shadows, or pops in when the camera turns.
- A host with a very large world can take a handle that is **not held**. Then a visible draw requests the root like anything else, and
  the root may be missing for a moment.
- The part record holds the bounds and errors needed to judge such a draw before its root page is loaded.
- Which views may ask for pages follows today's rules.

### 3.7 One builder for merges and assemblies

**Done in stage 3b**; what was decided is in its results. `ClusterLODAssembly.cpp` is gone. The text below is the plan.

`ClusterLODAssembly.cpp` (USD assemblies) and `ClusterLODMergeHierarchy.cpp` (merged regions) solve the same problem twice: placed parts,
merged geometry above them, portals below. They become one.

| | Assembly builder | Merge builder | Unified |
|---|---|---|---|
| Entry level | Voxels: by the assembly's grid | By the placement's size, for both (stage 0b) | One rule for both |
| Merged as | Voxels only. **Triangle-only and forked parts get nothing above them** | Triangles, plus voxels for forked parts | Per branch: simplify triangles, or voxelize |
| Grouping | Fixed fanout, by position | By error, then position | The merge builder's |
| Error | Parent above child, by a repair pass | Parent above child, by construction | The merge builder's |
| Error cap, folding, dissolving | No | Yes | Yes, as settings |
| Parts | Copied into the file | Named, never copied | Parts of one file, or named |
| Skinning | Bone remap per placement | None | Remap on the portal; skinned placements keep an open portal at first |

**What stays different is only how a node makes its geometry.** Triangles are simplified from the entry level, and errors add up. Voxels are
traced against source triangles, so their error is their width. Both take the same input (sources with an error) and
return the same output (runs, with an error above their children's), so this is one function per kind, not two paths.

- Triangle-only USD assemblies gain merged levels. Today each of their placements stays open at any distance.
- **Checked in stage 3b:** the assembly builder traced its voxels against the parts' original triangles, the merge builder against the
  triangles where the part switches to voxels. The second is as good at the same number of rays, and the number of rays matters more.

## 4. The format

Built in stage 3a. Where it differs from what follows, [stage 3a's results](#stage-3a-results) say how and why; `format/clod_page.format.jsonc` in ORG-ClusterLOD is the layout.

### 4.1 Pages

Every page starts with a common header: kind, **owning part** (written at load), content stamp, vertex flags, slot count and the
offsets of its sections. A page has any of these sections:

| Section | Contents | In |
|---|---|---|
| Mutable block | directory | root page only |
| Nodes | blocks of up to 8 siblings | root and hierarchy pages |
| Part instances, bone remaps | 48-byte transform, material base | root and hierarchy pages |
| Portals | instance number, target node (normally the top node), link, source entry | root and hierarchy pages |
| Node bone lists | for skinned parts | beside the nodes |
| Runs | group error and bounds, first cluster, count, kind, material slot, flags | geometry pages, and root pages with geometry |
| Links | one per entry the page's clusters refine into | same |
| Clusters and their data | as today, triangle or voxel | same |

- **The root page** holds the mutable block, the hierarchy, then the coarsest groups. All of it fits one page of up to 256 KiB for
  36,488 of 37,154 meshes. The rest get separate pages for their coarsest geometry, which still belong to the base.
- **Hierarchy above 32 KiB** goes to hierarchy pages: 384 parts, 25 MiB. This uses the same directory and dependency rules, so it
  belongs in the first version. Leaving it out would mean a second format change.
- **Only the mutable block and the owner word are written after a page is made.** The rest is the file's bytes.

### 4.2 Links

A cluster's 16-bit refined group becomes an index into its page's links. A link has the finer group's sphere, its three errors, and the
first target with flags: **32 bytes**. A target is 4 bytes, part (17 bits) and entry (15), the same word as a request. The file names a part reference, and the loader writes the
part's number when it uploads the page. Almost every link has one target; a member set of several has more, up to 8 for terrain with locked borders. A link in a forked part has a second record for the voxel branch directly after it. At one per segment,
that is at most 4.3 MiB for the whole cache.

The leaf and its links must hold bit-identical bounds and errors, or the two sides disagree. The validator checks this.

### 4.3 What stays global

| Data | Size | Note |
|---|---|---|
| Part records | 32 B each | root page address, flags for each branch's base, coarse sphere, two errors |
| Pool slabs | at most 4 buffers | contiguous descriptors, so an address gives the descriptor without a read (section 4.5) |
| Used-page and requested bits | 128 KiB for used pages | one bit per 4 KiB of pool |
| Templates, palettes, displacement, draws, skinning, bones | host rows | they name host things, or belong to a draw |
| CLAS, BLAS and micromap caches | fixed pools | rekeyed by page (stage 5) |

A part gets a record when a host loads it or when a loaded page's portals name it. It loses the record when neither is true. A named but
absent part costs a record and a small CPU entry, and no more.

### 4.4 Packing rules

1. Groups with different parents may share a page. The page then lists **the parents of all its groups**, and is usable only when all of those are
   (accepted 2026-12-27). The first version of this rule, one set of parents a page, costs 0.7% of the pool on the cache of 2026-12-16, but does not fit
   terrain regrouped across chunks: Tamriel's 11,376 groups have 9,147 sets. Prefer groups with the same parents, so the lists stay short.
   **The dependencies between pages must not form a cycle.** Groups never do, but two pages that each hold a parent of the other's groups would wait
   for each other for ever, and a page must not hold both a group and its parent unless they load as one (the base). Packing only groups of one depth
   together is one way to guarantee it. The validator checks for cycles.
   Groups that a cluster names together (`CLOD_GROUP_FLAG_USED_WITH_NEXT`) load as one too, so they share pages, a group with its parent among them.
   Otherwise a link would wait for a page of each.
2. A group that needs several pages does not share them. They become usable together, and links test the first. 1,990 of 5,805 such
   groups share today; the cost of this rule is not measured.
3. The base uses the runtime's definition of coarsest, and is packed for the root page. A portal also lists the pages of its entry
   level, which it must wait for.
4. A group's clusters are contiguous in a page, and a page has at most 8 groups. That is today's maximum by chance; make it a rule.
5. A part has at most 32,767 entries. The largest here has 12,078. A larger scan must be split into parts.

### 4.5 Addresses

With pages at 4 KiB steps, **20 bits address a 4 GiB pool** directly: 2 bits of slab, 18 of offset. No page table read is needed. It
requires dropping the separate 4 MiB pinned slabs, which this plan does anyway.

**The pool must be a few large buffers**, at most 4 of up to 1 GiB, with descriptors next to each other. Today's 64 MiB slabs become
regions inside them. The cost of choosing a buffer per thread grows with the number of buffers (stage 0's result in section 7).

| Record | Packing |
|---|---|
| Traversal node, 1 word | page 20, block 9 (64-byte steps in 32 KiB), 3 flags. The fourth flag moves to the transform word |
| Transform name, 1 word | page 20, index 10, one bit for "composed at run time", one flag |
| Visible cluster | page 20 replaces slab and offset (34 bits) and the 21-bit group |
| Request, shadow dependency | part 17, entry 15: **one 32-bit word**, so the shadow library's key does not change |

The traversal record is then full. Several portals into one part instance (section 3.3) would need one more bit. The transform name already
identifies the part instance.

The pool is 2.25 GiB by default. A host that wants more than 4 GiB needs 8 KiB steps.

### 4.6 The file

- One schema (`clod_page.format.jsonc`) describes every page section. The generator needs arrays within records and 16-bit fields.
- Each part also has a **part index**, read by the CPU only: page locations, sizes, checksums, dependencies, and
  references to other parts. It is loaded with the part and dropped with it.
- So the CPU never parses hierarchy pages, and needs no group, parent or child arrays.
- A **part reference** names the other part and, for each of its slots, the material. Today only a loaded part can supply materials.
- NIF payloads, grass data and `ClodSerialization` store part references instead of copies of the metadata.

## 5. The runtime

### 5.1 Streaming

The worker keeps the same shape: requests, reads, upload, publish, evict. What changes is the unit.

| Today | Then |
|---|---|
| About 285 bytes for every group index, resident or not | State for each loaded part and page |
| Residency bit per group, plus page map entry | One directory word |
| Pages shared by groups that wait for each other | A page has one state |
| Pinned pool without a cap | Bases in the ordinary pool, kept by handles |
| Parents and children from the hierarchy | Dependencies from the part index |

- **Publishing.** Today the page map is written with the payload and a separate bit guards it. The directory word replaces both, so it
  must be written only after the payload's fence, as the bit is.
- **Use.** A drawn cluster marks its page. An entered portal marks its targets and its source entry. The coarser pages of the same part count as used too.
- **Eviction** goes the other way round from loading, and stays inside the part: make the entry unusable, and the finer ones that depend on it; wait for the frames; reuse the
  page. A part's root page goes last. Clusters elsewhere that refine into the page come back by themselves.
- **Priority.** Bases come before finer pages, with a share of the budget reserved for them.
- **Failure.** A part that is missing or does not match its reference has no usable entries. The stand-in stays.

### 5.2 Releasing

Dropping the last `RootHandle` makes the base evictable. When the root page is gone and no loaded portal names the part, its record is
freed after the frames and readbacks that could name it. This replaces the stream-out plan's eight-step retirement, its table
compaction and its index reuse rules.

### 5.3 Portals within portals

Today a portal **replaces** the transform, so parts reached through portals may not have portals. The builder copies them in instead.
Allowing it needs composed transforms made during traversal, in a per-frame buffer, with the inverse, material base and bone
remap that raster, shading and ray tracing also look up by transform.

- The format allows it from the start: the "composed at run time" bit.
- The runtime follows last (stage 9). No merged root in this cache embeds another, and only 11 other meshes use instances within
  themselves, so nothing current gains from doing it earlier.
- A merged part used inside another needs a stand-in for everything in it at its entry level. In 4,806 of SARP's 6,318 merged parts some portals have
  none. The entry level fixes most (section 3.5); the rest need a build without the cap.
- A portal in a directly loaded root keeps using its stored transform, without a composed copy.

### 5.4 Ray tracing

- CLAS entries are keyed by **page and the group's number in the part** (its runs there), and validated by the page's content stamp. The placement signature goes.
- A direct table over every possible run would take about 126 MiB. Use a small hash of entries, rebuilt each frame as the BLAS cache does.
- Micromaps are keyed by part, group, content stamp and material, so they survive a page moving.
- Hit shading finds everything in the page header and the portal's transform. Pages must stay until the frames that trace them are
  done, as now.
- Voxel geometry cannot be traced. A link carries a flag saying whether every part it leads to has
  triangles; without it, rays keep the stand-in.

## 6. Costs and risks

| Risk | Detail | Answer |
|---|---|---|
| **Culling gets slower** | Reads become raw loads from slabs chosen per thread. These kernels are sensitive to register use | Measured in stage 0: 2 to 6% faster if the pool is at most 4 buffers, 10 to 20% slower with 32. So the pool is a few large buffers (section 4.5) |
| **First view of a place takes longer** | After a jump: root, then the parts behind its portals, then their finer pages. Three trips of roughly 150 ms where hierarchies are all in memory today | Hosts hold roots; reads for parts start with the root. Judge by time until the picture is stable |
| **Holes from a wrong entry** | The hardest kind of bug to see | A debug mode that checks each published entry against its dependencies, and a test that loads and evicts at random |
| **Writes into slabs in use** | Directories change in buffers that older frames read | Same single upload point as today's bits. Measured in stage 0: 64k groups' entries a frame cost 0.03 ms and do not slow culling |
| **Cache rebuild** | All CLod caches, NIF and grass payloads, once. USD assets again in stage 9 | One schema bump for stages 3 and 4 |
| **Ray tracing on Vulkan** | Never run there | Out of scope; say so in the result |

## 7. Stages

### Progress

Started 2026-12-27 on branch `clod-unified-parts` (SARP, BasicRenderer, ORG-ClusterLOD). One line per finished stage: commit, result, what is
left open.

| Stage | State |
|---|---|
| 0 | **Done 2026-12-27. ORG-ClusterLOD `48310db`. Go, on one condition: the page pool is at most 4 large buffers.** Results below |
| 0b | **Done 2026-12-27. ORG-ClusterLOD `2468a9a`.** F = 0.3 (`SARP_MERGE_ENTRY_ERROR`). Portals without a stand-in: 21,130 before, 47 after. Merged roots take 22% more on disk. Images match an unmerged scene; pass times are unchanged. Results below |
| 1 | **Done 2026-12-27. ORG-ClusterLOD `d1388d7`.** Glossary, one accessor header, one C++ view, a GPU group struct, culling headers. Compiled shaders read the same buffers the same number of times; images, counters and pass times unchanged. Results below |
| 2 | **Done 2026-12-27. ORG-ClusterLOD `bc86c52`.** Merged nodes and assemblies are ordinary groups, with one rule for hiding, drawing and entering. Roots no longer pin their parts. Settled images match. Settling after a jump reads about twice as much and takes about 0.15 s longer. Results below |
| 2b | **Done 2026-12-27. ORG-ClusterLOD `cc5e8ee`.** Terrain is built in chunks of 4 x 4 cells with a merged part above them. All worlds build in 100 s instead of 286 s, in 6.6 GiB instead of 49.8 GiB. No cracks, images match, load and pass times unchanged. Results below |
| 2c | **Done 2026-12-27. ORG-ClusterLOD `0a27095`.** No opening: a merged cluster refines into one member by the ordinary test, and only roots are pinned. A 20 s flight reads a third of what it did (314 MiB), because the pool may grow before it evicts and has small pages. Jumps settle as before. Culling is 4% slower. The second merge level stays off. Results below |
| 2d | **Done 2026-12-27. ORG-ClusterLOD `db06348`.** Terrain is one ordinary part, built from chunks and regrouped across their borders at every level. Distant terrain takes about half the triangles, all worlds build in 51 s, and culling is no slower. No holes. Locked borders and overlap stay as options; overlap leaks. Results below |
| 3a | **Done 2026-12-28. ORG-ClusterLOD `7140d4b`.** Every part is written in the new format and read back into today's tables. All 37,274 parts have the same clusters and errors as before and pass the validator. Pages take 3.6% more of the pool, 19% less page memory is in use, 56 MiB more is pinned; images and pass times are unchanged. Results below |
| 3b | **Done 2026-12-28. ORG-ClusterLOD `9202207`.** Materials are stored once and named by part references; one builder makes merged regions and USD assemblies; tools read parts from their pages, and payloads name them. Same clusters and errors in all 37,274 parts. Path tracing varies too much between launches to compare. Results below |
| 4 | **Done 2026-12-28. ORG-ClusterLOD `f0e0c72`; the second merge level `3873a46`, which works but stays off.** Loading a root opens no other part's file. CLod loads the parts behind its portals when a view asks, and a missing or wrong part keeps its stand-in. No holes in Tamriel or the Soul Cairn. Loading is about 1 s faster than before the stage, after a follow-up; pass times are the same. Results below |
| 5 | **Done (2026-12-29).** Everything after culling finds a cluster by its page. Results below |
| 6 | **Done (2026-12-29). ORG-ClusterLOD `c89bab1`.** Streaming goes by part and page. A tick costs 0.04 to 0.09 ms instead of 1.9 to 2.5, and no longer grows with what is visible. A page's place is one word in its part's directory; the old bits and page map are written from it. Culling costs the same. Results below |
| 7a | **Done (2026-12-30). ORG-ClusterLOD `337fbe1`.** Culling walks nodes, links and runs in the pages, beside the old walk over the tables (`ORGCLOD_WALK`). Once streaming rests both give the same clusters, moving too. Schema 89 has all that stage 7b needs. Raster's passes cost the same, the ray pass 7% less. Results below |
| 7b | **Done (2026-12-30). ORG-ClusterLOD `8c535e0`.** Everything reads the pages; the geometry tables, the residency bitset and the old walk are gone, about 5,000 lines. Culling costs the same, and the device holds about 300 MiB less after the moves. Results below |
| 8a | **Host side done and run live (2026-12-30).** Root handles, their holders, and the letting go, off by default: it works, but saves nothing until CLod releases roots, which is stage 8b. Results below |
| 8b | **Done and run in the game (2026-12-30), on by default in SARP since the loose ends were closed.** CLod lets go of roots: base, pages, rows, numbers and the host's mesh row. A new template waits for its base. Memory comes back and stays flat over laps, after a leak in the static import was fixed. One pool is left. Results below |
| 9b | **Studied (2026-12-30), not built.** No merged region in the Skyrim cache holds a cluster copied from a model or another region, so there is nothing for portals within portals to share. USD assemblies do hold copies, but those cost disk and import time, not GPU memory. **What would reopen it:** content that places the same group of parts many times (building kits, copied forest patches), or USD as shipping content. The format bits and the refusal stay. [The study](clod-stage-9-study.md) led to finer page classes instead, which need no new format |
| 9a | **Done and drawn (2026-12-30).** An imported assembly names its parts, animated ones included, and scenes share them. The test branch takes 166 MiB instead of 332. Results below |
| 9A | **Done and drawn (2026-12-30).** An asset is one assembly for all materials and skeletons: a mesh's materials are slots of one part, and the assembly's host has the palette. The test branch is 1 assembly with 16 placements instead of 2 with 32, and draws the same triangles in the same time. Results below |
| 9R | **Done (2026-12-30).** Each cluster takes the route of its own material: one walk, a late list for clusters that write no depth, one test of it against the finished depth. The import makes one assembly again. Results at the end of 9R |
| 9c | **Done (2026-12-30).** Placements with bones merge in the ordinary import, with a voxel cube for each bone. 390 of them cost 8 portals instead of 390 at 200 m, in 7.5 MiB. [Results](#stage-9c-results) |
| Motion | **Done (2026-12-31).** Wind moves imported foliage in every application, posed meshes are shaded where they are, animated assets are path traced (at rest), and culling of posed merged trees is a quarter to a third cheaper at rest. [Results](#motion-results) |
| 9B | **Done (2026-12-31).** Checked on the GPU with made assets; an object with one skeleton pays about 2% more in culling. An assembly keeps skeletons that move by themselves apart: a slot, a row, a level, a phase and an animation each. Clusters name bones of one slot. Skinned shaders grow by 1 to 6%, the wind's simulation by 21%, unskinned mesh shaders not at all. [Results](#stage-9b-results) |
| Voxel sources | **Done (2026-12-31).** Voxels of cut-out USD, glTF and merged geometry follow the cut-outs too, and thinned voxel sources keep their cover. Checked on the GPU and in Skyrim. [Results](#cut-out-voxels-and-even-thinning-results) |
| 9V | **Cost of voxels: raster 4 to 5 times faster, lists of culling grow; shading and the last checks open.** |
| Voxel levels | **Built (2026-12-31) on branch `clod-tree-levels`, pictures on the GPU accepted past 100 m, nearer ones open.** Voxels merge by the ordinary merge, in regions, for every asset that has them. Past 100 m the pines take a third of the cubes and a third to a tenth of the clusters. [Results](#voxel-levels-of-merged-meshes) |
| Before 9R | **Done (2026-12-30).** Voxels of alpha tested NIF meshes follow the alpha test, and far voxel pixels are shaded with the cell their ray hits. Only two Skyrim meshes have voxels of their own (`tundrashrub04`, `floracanisroot01`). The rebuild took 4 minutes and 9.9 GiB |

#### Stage 0 results

**Go.** A prototype read nodes, links, directory entries, portals and placements from raw slabs chosen per thread. A GPU pass filled the
slabs from today's tables, and each launch switched between the two, so both sides drew the same geometry: the visibility counters agree,
but for the few that vary by themselves. Culling pass 1, milliseconds, 3 rounds a launch:

| Slab buffers | Skyrim (SaveLab), tables to slabs | Zorah, tables to slabs |
|---|---|---|
| 1 | 0.914 to 0.885, **-3.2%** (2 launches) | 1.037 to 0.977, **-5.8%** (2) |
| 4 | 0.935 to 0.894, **-4.4%** (3) | 1.041 to 1.001 and 1.051 to 1.033, **-2.7%** (2) |
| 4, descriptors looked up in a slab table | | 1.041 to 1.072, +3.0% (2) |
| 32, descriptors looked up in a slab table | 0.941 to 1.134, **+20.5%** (2) | 1.042 to 1.148, **+10.2%** (2) |

- Culling pass 2 is within 2% for 1 and 4 buffers. The shadow cull on Zorah (0.13 ms) is not slower.
- The cost comes from choosing a descriptor per thread, and it grows with the number of different buffers. One table lookup more costs
  about 5%. The layout itself is faster than today's tables. So: at most 4 buffers, today's 64 MiB slabs as regions in them, and
  descriptors in a row (section 4.5).
- For one Skyrim run the links were also copied into the buffer that holds the cluster's page (the "1" row). It makes no difference.
- The prototype kept today's record sizes. The packed addresses of 4.5 and the page-local layout were not timed.
- **Directory writes** into slabs being read: 4k groups a frame 0.011 ms, 64k groups 0.030 ms. No effect on culling.

**Parts opened**, Skyrim SaveLab, 5,063 roots naming 7,001 parts: 25% after standing still, 57% after a 5 m orbit, 62% after flying at
25 m/s; 12,206 of their 17,657 groups. No part is both named and placed directly. So the plan saves memory at the start, and less in a
session that moves around.

**Roots waiting for parts** (warm): 690 to 1,020 of 5,063 roots had a missing part when first asked for. Median 0, 90th percentile 10 to
990 ms, 99th 1.2 to 1.9 s, longest 1.6 to 2.1 s. Stage 4 removes this wait.

**Counts in the deployed cache** (`CLodEval parts-census`, 37,178 meshes):

| | Mean | Median | 90% | 99% | Most |
|---|---|---|---|---|---|
| Parts per root | 24.9 | 17 | 51 | 137 | 427 |
| Parts per group with portals | 3.3 | 2 | 7 | 12 | 41 |
| Portals per group with portals | 4.2 | 3 | 8 | 15 | 84 |
| Pages a page depends on | 1.28 | 1 | 4 | 7 | 15 |
| Coarsest groups per part | 1.00 | 1 | 1 | 1 | 2 |
| Clusters in them | 6.1 | 1 | 14 | 72 | 483 |
| Clusters in a root's coarsest groups | 26.3 | 22 | 45 | 92 | 411 |

**Defects and test.** Both defects of 1.2 are fixed (`Regression_clodrt_group_identity`). `MergeHierarchyTests` walks each cut with one
node not loaded and showed the sibling hole: 148 undrawn items. Since stage 2 the test requires none.

**Tools.** `scripts/clod_parts_runs.py` in SARP makes and compares runs; the state before this work is in `D:\SARPData\clodparts\pre`
(README.txt there). The prototype is a patch in `D:\SARPData\clodparts\proto` (NOTES.txt there).

**Not explained: GPU errors with the prototype on Zorah.** In 2 of about 12 such launches the driver logged errors (event 153), one of
which ended the program; a third stopped answering, with slabs that were too small. The two came at the time when the prototype refilled
all its slabs every frame. There were none in 7 launches on Skyrim, nor in the reference launches on Zorah without the prototype. The
cause was not looked for, because every try risks the machine. The timing points at the fill pass, but the slab reads are not ruled out. Stage 6
writes directories in place and stage 7 reads everything from the pool, so each should start with a small test of that kind.

Zorah's opening view fills the page pool, and residency then changes all the time. The camera at `ZORAH_CAMERA_T=0.15` never settles.
Its cache took 53 minutes and 133 GB (`D:\SARPData\clodparts\zorah`).

#### Stage 0b results
SaveLab, real preprocess, 6,445 merged regions (before: 6,349), region cap 440. "Half cap only" is F = infinity: only the cap's half limits
the entry level. Triangles are what all merged roots draw when asked for that error everywhere.

| | Before | Half cap only | F = 1 | F = 0.3 | F = 0.1 | **F = 0.3, halving** |
|---|---:|---:|---:|---:|---:|---:|
| Stored, MiB (pages + metadata) | 1,891 | 2,186 | 2,191 | 2,297 | 2,581 | **2,299** |
| Portals without a stand-in | 21,130 | 313 | 320 | 325 | 488 | **47** |
| Groupings rejected | 37 | 261 | 261 | 281 | 384 | 288 |
| Triangles, million, at error 440 | 15.65 | 8.43 | | 8.46 | 8.99 | **8.13** |
| at 256 | 34.53 | 28.64 | 28.58 | 30.18 | 34.95 | 30.12 |
| at 128 | 51.68 | 49.99 | 49.87 | 49.35 | 52.79 | 49.31 |
| at 32 | 90.47 | 90.30 | 90.31 | 89.82 | 90.96 | 89.81 |
| Merge time, warm, s | not kept | 46.2 | 48.6 | | 70.9 | 46.6 |

- **The cap's half does most of the work**, not F. F = 0.3 stores 5% more than no F at all and draws the fewest triangles up to an error
  of 128. F = 0.1 stores 12% more again and draws more.
- **Halving** is new: a grouping the cap rejects is tried again as two halves, down to pairs. Without it 325 portals stayed uncovered,
  nearly all light parts that had been grouped with one heavy one (a mountain peak, a palace). It costs no storage.
- **The merged groups fit.** None is over the cap. The 47 left sit in 24 roots, mostly in twos: even the
  pair alone was rejected, as over the cap or over four triangle budgets (4,096).
- **Images.** At five views, from the ground to 60,000 units up, raster differs from an unmerged scene by at most 0.0028% in coverage, and
  no 8x8 block by more than 8 of 255 in base colour. Path tracing is the same at four views. No holes, wrong materials or lost foliage.
- **Run time** (3 launches a side, saved camera): every raster pass within 1.2%, path tracing 13.26 to 13.38 ms, with one of six launches at
  15.6 ms, cause unknown. Resident CLod memory: raster 1,557 to 1,699 MiB, path tracing 2,069 to 1,762 MiB.
- **No version was bumped.** The region manifest has the settings and a hash of the builder's sources, so merged roots rebuild by themselves.
  Part caches did not change.
- **Not covered by real content:** voxel entry levels. No part SARP merges has a voxel branch, so only the unit tests exercise them.
- **For later stages:** `DescribeClusterLODMergePart` reads the metadata only; `ExtractClusterLODMergeCut` takes the cut of any mesh, merged
  ones included, at any error. Stage 2 stores each portal's entry level, the item's `ClusterLODMergeEntryError`.

#### Stage 1 results
**Where things are.** `Plugins/ClusterLOD/docs/glossary.md` has the terms and what the code calls each. Shaders read parts through
`clodPartAccess.hlsli` only, and `CLodPartAccessAudit` (CLod, BasicRenderer, SARP) fails on any other. C++ reads them through
`CLodPartView`, whose tables give elements by value, so no reader can keep an address into them. `workGraphCulling.hlsl` keeps the work
graph's nodes; the code it shared with the compute path is in eight headers (`clodCullingConfig`, `clodCullingTelemetry`, `clodCullingRecords`,
`clodCullingShadows`, `clodCullingBounds`, `clodTraversal`, `clodVoxelRasterWork`, `clodClusterCull`).

**Shaders compared**, 3,152 variants compiled before and after: culling, raster, ray tracing, work graph, stochastic lighting, hair, terrain
and grass, and a sample of 60 material and 60 path tracing programs.

| | Variants | Why |
|---|---:|---|
| Byte-identical | 2,168 | |
| Same instructions, in another order | 742 | Loads are made in the accessor calls |
| Same buffers and same counts of every DXIL operation, other control flow | 240 | Early returns in the accessors change where branches merge. TraverseFrontier has 14 fewer phis, the largest work graph 28; `StochasticTraceCS` has 6 more. Reyes creates a constant heap handle per bone index (42 to 84 more instructions, no more loads) |
| Other counts of DXIL operations | 2 | One overlay compositor no longer repeats a read it had made (3 raw loads fewer). One path tracing program computes one block in two branches (12 operations more) |

The renames changed nothing in any of them. Register use was not measured: no shader statistics are available on this machine. No culling
kernel gained an instruction, and none got slower.

**Kept under old names**, all for stage 7:
- `lodLevelRoots`, `CLodMeshAsset::RootNodeIndex()` and `ClusterLODAssemblyInstanceSpec::rootNode`. Renaming them touches files in the NIF and USD
  converter fingerprints, which would rebuild every payload.
- The setting `CLodForceTraversalDepthRoot*`, the telemetry's output names, and the segment and assembly tables.

**Not behind the view:** the builder, the cache's reader and writer, the geometry store (it owns the tables, uploads them whole, and keeps its own
copy of groups and segments for streaming), and tests of the stored format. Stages 5 and 6 replace the store's copy.

**For the page format:** call the accessor that says how the reader got there (`CLodLoadNodeGroup`, `CLodLoadRefinedGroup`,
`CLodLoadClusterGroup`, `CLodNodeChild`); they do the same today and differ then. `CLodLoadGroup` by index alone is left to what keeps state by group
index: streaming and the CLAS cache.

**Fixed on the way:** the cluster attribution log took a global group id for a mesh-local one and dropped its top bit.

#### Stage 2 results
**What changed.** A merge node's children, clusters and portals alike, are one group (`CLOD_GROUP_FLAG_HAS_PORTALS`, at most 512 clusters). The
merge-child flag, the proxy group per portal and their special cases are gone. The residency bit now means *usable*: the group's own pages, its
coarser group, and the levels its portals enter are all in. Groups without pages have a bit like any other. `GetCLodGroupDependencies` gives what a
group's portals need; the streaming system waits for it, keeps it while a usable group needs it, and clears a bit before anything it depends on goes.

**Other than planned:**
- USD assemblies have the same representation already, so no user of the proxy is left for stage 3.
- No schema bump. The entry levels are an optional cache section, and the merge builder's revision (6) rebuilds merged roots only.
- Traversal goes on through a wanted portal whose group is not usable yet, but only to ask for groups (`g_clodRequestOnly`). Without this, nested
  nodes arrived one level per GPU round trip, and jumps took 0.33 to 0.54 s to settle instead of 0.20 to 0.38 s. Pure compute culling only: the work graph path loads
  level by level.
- A group waiting for its portals' parts holds no pages of its own, so waits cannot fill the pool.
- Voxel groups of forked nodes still sit beside their node's group, with the hole, until stage 3.
- Tried and left out: deriving the entry level from the group's error instead of storing it. It read at most 9% less, within the noise.

**Measured** (SaveLab, raster unless noted; the state before is stage 1):

| | Before | After |
|---|---:|---:|
| Pinned pages | 804 MiB | 668 to 672 MiB |
| In memory at the start | 1,699 MiB, 21,290 groups | 1,846 MiB, 14,070 groups |
| Load, warm | 12.5 to 14.7 s | 12.3 to 14.5 s |
| Settled after four jumps to new places | 0.13, 0.24, 0.20, 0.10 s | 0.23, 0.40, 0.30, 0.16 s |
| Read for them | 65, 137, 83, 19 MiB | 178, 319, 246, 26 MiB |
| Read in 20 s of flight | 276 to 344 MiB | 870 to 885 MiB |
| Path tracing, the same jumps | 0.24, 0.30, 0.30, 0.27 s | 0.23, 0.43, 0.29, 0.34 s |
| Pool of 14 slabs: load; jumps | 40 s; 1.25, 2.11, 1.83, 0.31 s | 14 s; 0.84, 1.46, 1.43, 0.47 s |
| Culling, raster | 0.90 + 0.29, 0.86 + 0.75 ms | 0.88 + 0.29, 0.86 + 0.75 ms |
| Material evaluation; path tracing | 1.044; 13.74 ms | 1.071; 14.14 ms |
| Trees: opaque and shadow passes | | within 1.3% |

- **Memory did not fall.** 132 MiB less is pinned, but one group now brings all of a node's children, seen or not. Groups with portals hold about 1.7 GiB
  of the pool. Section 3.4 accepts this; loading by page (stages 5 and 6) and smaller vertices (stage 3) are what can reduce it.
- **Path tracing is 2.9% and material evaluation 2.6% slower** (three launches against two, made hours apart). Not explained.
- Settled pictures, and pictures taken while moving in steps, match. A picture taken a few frames after a jump differs in 0.4 to 0.9% of its tiles: some
  rocks are still coarse, and some terrain is in earlier than before.

**Holes in the terrain.** Runs of this stage sometimes lost large blocks of terrain, rocks and trees, for as long as the camera stayed. Residency was
right all along. The depth pyramid's downsampler needs its counter to start at zero, and nothing zeroed it: heaps are created not zeroed, and memory
is reused. When a graph rebuild made a new counter from used memory, the coarse mips were never written again and kept an old view's depth, which
culled what is visible. The fault is as old as the module (2026-12-06); that it showed in 4 of about 14 launches of this stage and in none of the 3 comparable ones before
is a matter of what memory was reused. Putting garbage in the counter gave the same hole in the same place. The pass now zeroes its counters each
time; ten launches were clean. Runtime mipmapping had the same fault and is fixed too.

**Tests and checks.** `Regression_pclod_streaming_portals` and `_smallpool` load and evict at random over merged roots with shared parts and over ordinary parts, and check each
published bit against its dependencies and that every surface is drawn exactly once. `ORGCLOD_STREAMING_VALIDATE=1` checks the bits in the running
renderer; no run found a violation. Neither can see an occlusion fault, so `RenderingModuleGpuTests.depth-pyramid` now starts its counters at garbage,
and `scripts/clod_parts_moves.py` in SARP fails a run in which anything drawn from the coarsest geometry is missing from the picture.

#### Stage 2b results

**What changed.** A world's terrain was one mesh of up to 744 blocks of cells. Now each chunk of 4 x 4 cells is a part with its own cache, and the ordinary merge
builder makes one part above them, which is what the host places. A changed cell rebuilds its chunk and the merged part. Neighbouring chunks meet at the same
vertices: the builder locks a chunk's outer edges (`lockExteriorEdges`), and the merge builder keeps the borders between a node's items and the outside
(`sharedItemBorders`). Both are options any mesh can use. SARP's `docs/preprocessing.md`, "Terrain geometry", describes the result and its settings.

**Build** (cold):

| | One mesh | Chunks |
|---|---:|---:|
| Tamriel, wall; CPU | 64.8 s; 351 s | 21.7 s; 235 s |
| Tamriel, peak memory; geometry on disk | 16.8 GiB; 911 MiB | 3.7 GiB; 922 MiB |
| All 48 worlds, wall; CPU | 286 s; 1,787 s | 100 s; 1,059 s |
| All 48 worlds, peak memory; on disk | 49.8 GiB; 4,141 MiB | 6.6 GiB; 4,656 MiB |
| Files, all worlds | 193 | 7,373 |
| Tamriel with one of 744 chunks missing | as cold | 9.5 s |

The one mesh spent its time in many serial phases over the whole mesh, so there was no single cheap fix in the builder. Worlds now run on the task
scheduler, largest first; on threads of their own they kept only 5 cores busy (233 s).

**Chunk size and entry error.** Tamriel took 28.7, 27.1, 20.1, 19.6 and 21.2 s with chunks of 2, 3, 4, 6 and 8 cells. With the default merge settings (1,024 triangles
a node, F = 0.3) all 744 portals stayed open; terrain uses fanout 4, 8,192 triangles a node and F = 0.0125. Triangles for the whole of Tamriel at 1 px of
error, all directions, from two places on the ground and four heights:

| | Ground A | Ground B | 82k up | 164k | 329k | 658k |
|---|---:|---:|---:|---:|---:|---:|
| One mesh | 5.27M | 4.50M | 4.22M | 3.04M | 1.63M | 0.75M |
| Chunks | 3.22M | 2.39M | 2.27M | 1.44M | 0.95M | 0.71M |

**Locked borders, not overlap.** Overlap was the first idea. Terrain alone, drawn offline from 3 places in 4 directions:

| | See-through pixels per place, 1 px; 4 px | Pixels with two surfaces | On disk |
|---|---|---|---:|
| Locked | 0; 0 | 0.03%, as one mesh | 922 MiB |
| Overlap of 1 quad | 1 to 5; 36 to 79 | 2 to 3% | 921 MiB |
| Overlap of 4 quads | 0; up to 5 | 7 to 12% | 1,003 MiB |

Overlap draws about 6% fewer triangles nearby and up to 40% fewer from very far, because its borders can simplify. But it only makes cracks rare, and
two nearly equal surfaces fight in the depth buffer and are hit twice by rays. Locked borders are exact between any two levels. A test (`shared-borders`: 8 x 8 tiles,
44 cuts) finds no open edge and no point with two normals; with free borders the same cuts have 39,225 open edges.

**Two faults this showed in stage 2's runtime.** Terrain is the first merged root placed as an ordinary instance instead of a static template.
- Its parts were registered after its hierarchy, which stopped the renderer at load.
- Its parts' streaming ranges were never activated, so nothing finer than their pinned level could load. The store now keeps the list of parts and activates them for both kinds
  of placement.

**Measured live** (SaveLab, against stage 2): load 13.1 against 13.9 s raster and 12.0 against 12.6 s path traced; in memory at the start 1,761 against 1,846 MiB, read
1,324 against 1,443 MiB. Four jumps read 157, 326, 281 and 37 MiB against 154, 339, 259 and 26. Raster passes are 0.3 to 0.9% faster and 3.41M against 3.66M triangles are drawn. Path
tracing in alternating launches: one mesh 17.3, 13.7, 16.9 ms, chunks 16.1, 13.7, 16.5. The spread between launches is larger than any difference, which also
means stage 2's 2.9% there is within what single launches show.

**For the next stages:**
- **Stage 3 must keep shared border vertices equal to the bit across parts**, positions and normals both, since displacement moves along the normal. Quantise on one
  grid for all parts, anchored at zero with a power-of-two step, and not relative to each part's bounds.
- Border vertices are the cost that is left: the merged part keeps about 746,000 for Tamriel, against about 360,000 if nodes grouped neighbours by shared border.
- Overlap was judged offline only. Live runs covered Tamriel; other worlds were only built. Grass, wind, runtime virtual textures and interiors had no runs of their own.

#### Stage 2c results

**What changed.**
- **No opening.** A merge node's clusters are built per member set, normally one child node or one part. A cluster hides when the group it refines into is wanted and
  resident, or, for a part behind a portal, when the part's groups at the entry level are. The portal tests the same groups, so both agree bit for bit. Everything missing is
  asked for by an ordinary page request.
- **Deleted:** opening of merged groups and the queue for top portals, page-less groups that hold clusters and portals, dependencies between parts in streaming, eviction because
  another part's page went, parked waits, and the map with one parent for each group. Streaming is 280 lines shorter.
- **All parents.** A group can have several coarser groups. Streaming waited for one of them; it now waits for all and keeps them all. Only large meshes have such groups: 2 of 41,643
  in ordinary meshes, none in merged regions, 4,293 of 30,881 in terrain. On a grid of 448 x 448 quads the old rule left 2,309 open edges over 60 cuts, the new one none. It costs no
  reads and no time.
- **Pool.** Pages of 4 and 8 KiB, slabs of 16 MiB, and the pool grows to its limit before it evicts. New counters tell what was read again after eviction.

**Traffic.** 71% of what the flight read were pages evicted a second or more after their last use, while the pool still had room to grow. So reads while moving did come back down, and
the price is memory: the streaming pool grows to 2.1 GiB inside its unchanged limit of 2.25 GiB.

| Skyrim, raster, full moves run | 2b | 2c |
|---|---:|---:|
| Load | 13.2 s | 13.4 s |
| Pinned slabs; pinned pages in use | 676 MiB | 680; 666 MiB |
| Four jumps settle in | 0.25, 0.52, 0.39, 0.16 s | 0.20, 0.27, 0.50, 0.15 s |
| Four jumps read (old counter) | 157, 326, 281, 37 MiB | 72, 188, 148, 39 MiB |
| 20 s flight (old counter; real reads; of which read again) | 951 MiB; not counted | 597; 314; 214 MiB |

The quick run starts with a cold pool, so its first jump reads 847 MiB and takes 1.2 s, the same in the step 2 build. Compare quick runs with quick runs only.

**A full pool thrashes.** Held to 896 MiB, the flight reads 2,451 MiB, 2,225 of them again; before links by member it was 2,076 and 1,861. Pages read for the first time are always about 220 MiB; what is read again
falls steadily with the size of the pool: 2,225, 1,015, 652 and 7 MiB at 896, 1,280, 1,664 and 2,304 MiB. A view at rest fits even in the smallest (every jump settles in 0.2 to 1.5 s), and eviction takes
only pages unused for at least 16 ticks. So what one moment wants does fit, and what a turn of the camera wants does not. 64% of the smallest pool's repeats come within 10 s of the
eviction, so a policy that looks further ahead might save some; that was not tried, as stage 6 rewrites eviction. Why it is 18% more than before was not isolated.

**Culling** (three launches a side, same evening): pass 1 0.952 against 0.906 ms, pass 2 0.287 against 0.283. That is 4% over both, or 0.05 ms, and more than the 2% asked for; launches of one side
spread by 6%. The extra time is in leaf traversal: 6% more leaves and a test for each link. Joined leaves hold at most eight segments, a cluster tests its target without noting its use, and the level of
detail is tested once for each leaf; without these pass 1 was about 14% slower. Raster and material times are unchanged. Merged clusters: 869,498 before, 904,758 after (+4%).

**Pictures.** At the saved view no pixel is newly open. All 11 poses at rest match 2b, and nothing is missing just after a jump. The Soul Cairn, the first world other than Tamriel to run with terrain chunks,
has no holes, still or moving, and its shadows look right. The path traced view matches 2b. The USD trees (voxel branch, virtual
shadow maps) differ from stage 2 by no more than two launches do, at the same pass times.

**Second merge level** (`SARP_MERGE_SECOND_LEVEL=8`: 821 roots instead of 6,498 top nodes) stays **off**:

| | One level | Two levels |
|---|---:|---:|
| Pinned slabs | 680 MiB | **220 MiB** |
| Load, quick runs | 12.5 to 13.5 s | 10.9 to 12.2 s |
| Flight, quick run: reads with the usual pool; with the same memory in all | 226 MiB | 725; 249 MiB |
| First jump, cold | 1.2 to 1.3 s | 1.9 s |
| Culling, both passes | 1.24 ms | 1.34 ms |
| Path tracing | 13.7 to 16.9 ms | 12.9 to 13.1 ms |
| Tiles that differ from one level 0.7 s after a jump; at rest | | 5.7%; 0% |

- **It leaves objects out at ordinary radii.** A root of eight regions is placed with its first region's cell. By the cell positions in Tamriel, about 26 of the 104 cells within radius 5 would have no merged objects, because
  their root's cell is outside, and 81 of 1,159 within radius 20. Only radius 100, which the measurements use, hides this.
- **Its stand-in is shown.** For most of a second after a jump, nearby rocks and ruins are a few large shards. One root's base has to stand for eight cells.
- To make it the default: load a root when any of its cells is near (as the adaptive regions' own recipes do), and pin or read ahead one level below the base. The 460 MiB are worth that work, and stage 9 needs
  the same.

**For the next stages:**
- Pinned memory did not fall. Portal parts had left it in stage 2 already, and what is left are the bases of 6,498 merged top nodes, terrain, trees and LOD blocks. The pool's limit does not count pinned slabs, so
  memory freed there has to be added to `ORGCLOD_PAGE_POOL_MIB`.
- Member sets with several targets stay for locked terrain borders and voxels, and are tested (`MergeHierarchyTests`, `pclod_streaming_random`).
- `ORGCLOD_STREAMING_VALIDATE=1` checks every parent. It found that the first version of the all-parents change evicted coarser groups without their finer ones.

#### Stage 2d results

**What changed.** A world's terrain is one ordinary part again. It is built from chunks: three levels inside each chunk with its border kept, then ordinary levels over the clusters of
all chunks, grouped anew by neighbourhood each time (`ClusterLODPiecewiseBuild.h`; section 3.2). There are no portals, merged groups, member sets or skirts in terrain, and nothing in traversal, streaming or the
shaders knows about it. Coarser vertices get the source's normals and colours averaged over 0.2 of their edges' length.

**The choices** (`SARP_TERRAIN_BORDERS`; SARP's `docs/preprocessing.md`, "Terrain geometry"):
- `regrouped` is the default.
- `locked` is stage 2b's form.
- `overlap` lets chunks reach `SARP_TERRAIN_OVERLAP_QUADS` quads (the skirt, 1 by default) into each other. **It leaks at every width**, so it is not the default: offline 363 and 2,149 background pixels over
  28 views at 1 and 4 px with 1 quad, 331 and 1,240 with 4 quads. Live with 1 quad, 11 to 37 pixels a picture in four of five poses at 4 px, against at most 4 with closed borders, all but one of them on silhouettes.

**Triangles.** Tamriel's terrain in thousands, in view, at the locked form's quality (offline):

| | Near, high, far at 1 px | At 4 px |
|---|---|---|
| Locked (2b) | 379, 477, 203 | 154, 181, 92 |
| Regrouped | 333, 425, 107 | 129, 133, 37 |
| Overlap of 1 quad | 332, 414, 183 | 122, 151, 62 |

So distant terrain needs about half of the locked form's triangles. Little of that shows in a full frame, where terrain is a small part: 3.34M against 3.37M triangles at the saved view.

**Build.** Stage 2b's figures, then this stage's, cold and outside MO2:

| | Locked, 2b | Regrouped |
|---|---:|---:|
| Tamriel, wall; CPU | 21.7; 235 s | 11.4; 60 s |
| All 48 worlds, wall; CPU | 100; 1,059 s | 51; 283 s |
| All 48 worlds, peak memory; on disk | 6.6 GiB; 4,656 MiB | 10.9 GiB; 4,153 MiB |

- Half of the wall time comes from the preprocessor's new heap. Its workers waited for the default heap's lock, so it now asks for Windows' segment heap in its manifest: Tamriel 23.6 to 11.4 s with the same files. The locked form was not
  timed with it alone; on the new heap it took 21.1 s for Tamriel.
- A changed cell builds its whole world again. The builder can store the chunks' levels, but Tamriel's are 855 MiB, so they are not stored.
- The full preprocess took 73 s with every merged region rebuilt. The terrain stage, sharing the cores with it, took 65 s.

**Live** (SaveLab; the same executable with both forms, three launches a side, alternating):

| | Locked | Regrouped |
|---|---:|---:|
| Culling pass 1; pass 2 | 0.955; 0.296 ms | 0.924; 0.289 ms |
| Raster pass 1; materials | 0.850; 1.074 ms | 0.841; 1.060 ms |
| Path tracing, one launch | 13.68 ms | 13.70 ms |
| Load | 11.7 to 13.9 s | 12.4 to 13.9 s |

| Moves run, against 2c's | 2c | 2d |
|---|---:|---:|
| Pinned slabs | 680 MiB | 676 MiB |
| Four jumps settle in | 0.20, 0.27, 0.50, 0.15 s | 0.20, 0.37, 0.53, 0.20 s |
| Four jumps: real reads | 205 MiB | 193 MiB |
| 20 s flight: real reads; read again | 314; 214 MiB | 295; 208 MiB |

- **No holes.** Nothing is missing early or at rest in Tamriel or the Soul Cairn, whose land has gaps. `ORGCLOD_STREAMING_VALIDATE=1` found no violation. All pictures at rest and on the way match 2c's; only the
  pictures drawn from the coarsest geometry alone differ, as that geometry is another.
- **All worlds.** Offline, 288 cuts through the 48 worlds, half of them with a quarter of the groups missing, have no open edge, no triangle turned over and one height at every point.
- **Shadows, layers, displacement.** Shadows and layer blending look the same in both forms, near and far. With terrain displacement switched on for a test (it is off by default, and only a build
  can change that), there are no holes either, and the pictures differ from the locked form's by at most 4.2 of 255 in any tile at 1 px.
- **Geometric error.** Offline it is 0.08 against 0.06 px rms at the default threshold of 1 px, and 0.27 against 0.20 at 4 px. Live, at 1 px, regrouped and locked pictures differ as much as two launches of one form do
  (0.1 to 0.5 of 255 on average over tiles, 5.3 at most). Nothing is visible, at 4 px either.

**Not covered:** grass, wind and interiors had no runs of their own; path tracing had one launch a side; terrain in other worlds than Tamriel, the Soul Cairn and one of 125 cells was checked offline only.

**For the next stages:**
- **Packing rule 1 (section 4.4) does not fit terrain.** 79% of its groups have several parents, and Tamriel's 11,376 groups have 9,147 different sets of parents. Today 3,740 of its 3,833 pages hold groups with different parents.
  With one set a page there would be at least 9,147 pages of about 95 KiB on average. So a page lists the parents of all its groups (accepted; section 4.4). Stage 3 measures what that adds to reads.
- Links stay few: 24,380 for those 11,376 groups, and at most 6 parents a group.
- A large mesh of any host can be built this way. Voxels, skinning and several materials are not supported.
- One pixel can show the background where a cluster drawn by the hardware meets one drawn in software. It is not terrain's fault (SARP `docs/open-defects.md`).

#### Stage 3a results

**What changed.** Every part is written in the format of section 4: one file of pages, each with the part header, nodes, runs and links it needs, and a part index in the metadata file. The two builders and the terrain
write it through one encoder (`CLodPartEncoder`), which takes the builder's tables and pages. The loader still fills today's tables, and the runtime reads the same buffers as before; it ignores the new sections. Schema 88,
builder revision 10, container 6.

**Same content.** `CLodEval digest` before and after, all 37,274 parts:

| | Same in everything | Same clusters, errors and leaves; a group on several pages is divided among them elsewhere | Merged, over such parts |
|---|---:|---:|---:|
| Ordinary meshes | 30,246 | 535 | |
| Merged regions | 6,371 | 44 | 30 |
| Terrain | 48 | | |

- In the third column the spheres of the leaves differ, and so may the nodes above them, the depth of the tree and the part's own bounds. A merged region takes its parts' bounds and depth, hence the last column. No cluster, vertex or cluster error differs.
- 5,126 old entries have no counterpart: terrain chunks and an earlier terrain form that nothing has used since 2d.

**Valid.** `CLodEval validate <cache root>` checks every rule on every entry, across parts: all 37,274 pass, in 7 s. The builders' tests validate whatever they save (`ORGCLOD_VALIDATE_SAVES=1`), break a real merged part in 38 ways and expect the
right complaint each time, and damage it at random 2,000 times in memory with nothing readable behind each page.

**What each later stage reads:**

| Stage | Reads | Where |
|---|---|---|
| 4 | The other part's key, build and content; its slots' materials | Metadata: `externalParts` (`material` is the name of its encoded material: `CLodCache::TryLoadMaterial`, then `NIFLoader::DecodeMaterial`), `partIndex.referenceContent` |
| 4 | Which part and node a portal opens, and what must be in first | Hierarchy pages: portals, part instances; links' targets with their part |
| 5 | Owner, page number, stamp, vertex flags, slot count | Every page: part header (the loader writes `owner`) |
| 5 | A cluster's kind, slot, branches, group, errors, and what it refines into | Runs and links; a cluster's link is the upper half of `kindFlagsAndBoneCount` |
| 5 | Keys of CLAS and micromaps | Page and `contentStamp`; the run's group for micromaps |
| 6 | Where a page is, its size, checksum, what it waits for in each branch, whether it is of the base, and pages that are only used together | `partIndex.pages`, `partIndex.dependencies` |
| 6 | What to ask for | A link's target word is the request word; a portal's `sourceEntry` is what it keeps in use |
| 7 | The hierarchy, its bones, voxel boundaries, portals, transforms, bone remaps | Root and hierarchy pages; a node is named by page and 64-byte block |
| 7 | One word a page: where it is, or that it is not usable | The root page's directory, empty in the file |
| 8 | What a released part gives back | Nothing new: the index goes with the part, and the base's flags say what a handle keeps |
| 9 | A transform to compose at run time; portals within portals; many parts in one source | `CLOD_INSTANCE_NAME_FLAG_COMPOSED`, a portal's `depth`, 17 bits for the part in every name |

**What the packing rules cost** (section 4.4), measured on the caches of 2d and of this stage. "In the pool" counts each page at its size class.

Of the 37,274 parts both caches have (dependencies: pages with the parents of a page's groups, all pages of each):

| | Pages | MiB | MiB in the pool | Dependencies: mean, median, 90%, 99%, most |
|---|---:|---:|---:|---|
| All, before | 93,384 | 8,314.8 | 10,104.9 | 0.98, 1, 2, 6, 13 |
| All, after | 121,151 | 8,413.3 | 10,465.8 (+3.6%) | 0.94, 1, 2, 5, 10 |
| Merged, before | 19,436 | 2,137.3 | 2,719.6 | 0.79, 1, 2, 3, 6 |
| Merged, after | 25,282 | 2,209.9 | 2,977.2 (+9.5%) | 0.81, 1, 1, 3, 6 |
| Tamriel's terrain, before | 3,833 | 857.5 | 958.0 | 2.82, 2, 5, 8, 13 |
| Tamriel's terrain, after | 4,205 | 858.9 | 963.5 (+0.6%) | 2.41, 2, 4, 6, 9 |

- "After" includes the new sections. 448 pages more hold only hierarchy (16 MiB). Padding is 21.5% of the bytes before and 24.4% after.
- The index lists fewer dependencies, as the base is left out and a group's pages count once: 0.87 a page, median 0, 90% 3, 99% 7, most 14.
- 1,211 groups are on several pages, and none shares one.

- Pages hold groups of one level only, which keeps the dependencies free of cycles and a group apart from its parent. Within a level the builder's order is kept, because neighbours have the same parents; sorting by parents gained nothing. The order is cut into
  pages by the least bytes in the pool, with 16 KiB added for each page. Without that addition the bytes are the same and there are more pages; filling pages greedily, as before, takes 8% more of the pool.
- A group that needs several pages has them alone. They count as one page for links and dependencies, which name the first.

**Differences from section 4, with reasons:**
- **The base is one branch's.** A group that both branches share can be the coarsest of one of them only. So the base has a flag for each branch, dependencies say which branch needs them, and a group that is base in one of its branches only gets its
  own pages. The root page is of both.
- **A set of groups used together** (merged voxels, locked borders) is one target: a cluster has one link for the whole set, and a leaf of a set names that link too, so a traversal finds the other members.
- **A link has up to 16 targets.** In this cache 614,791 links have one target and 4 have two. Further targets are in records of their own behind the link, so the usual link stays 32 bytes. The name of a link says how many there are and whether the voxel branch has its own.
- **The index is in the metadata file,** which the CPU reads anyway, and the container is pages only. The CPU never looks into a hierarchy page; the validator is what proves that pages and tables agree.
- **A part instance is 64 bytes**: transform, part, material base and bone remap. Portals are 16.
- **Hierarchy is cut at 510 nodes a page,** so that a block has 9 bits.
- **A page is still at most 256 KiB, with the new sections.** The builders leave room for them, which moves some clusters between the pages of a group that needs several.
- **Terrain has no material in its part references,** because no part references terrain, and its material is the host's.
- **Links are made for the content of the other part.** The index notes that content's hash. If the other part is built again, links into it may name wrong pages: stage 4 must compare the hash and build the root again, or go to the part's root page only.

**Found on the way:**
- `ClusterLODFirstUsedWith` took a group for the first of its set's parents' set when both sets were of the kind that is used together. Such a group counted as coarsest, and its pages were pinned, though the group before it in its set was not. Fixed: a set is
  followed by the groups' own parent. What this changes in pinned memory was not measured apart.
- Voxel pages of a forked part name the triangle version of their finer group (SARP `docs/open-defects.md`). The links are right.

**Preprocess.** With every mesh, region and world built again: 275 s, with 14.1 GiB of memory at the peak. Stage 2d's 73 s rebuilt only regions and terrain, so the two do not compare. The pack is 12,989 MiB. Terrain alone, cold and outside MO2: 52.7 s, 10.95 GiB of memory and 4,171 MiB on disk, against 51 s, 10.9 GiB and 4,153 MiB.

**Live** (SaveLab, one launch each, against 2d's):

| | 2d | 3a |
|---|---:|---:|
| Culling pass 1; pass 2 | 0.918; 0.285 ms | 0.916; 0.285 ms |
| Raster pass 1; materials | 0.842; 1.078 ms | 0.837; 1.055 ms |
| Path tracing | 13.70 ms | 13.86 ms |
| Load (2d: 11.7 to 13.9 s over its launches) | 13.1 s | 13.6 s |
| Page memory in use after loading | 1,918 MiB | 1,554 MiB |
| Pinned slabs | 676 MiB | 732 MiB |
| Four jumps settle in | 0.20, 0.37, 0.53, 0.20 s | 0.21, 0.25, 0.48, 0.20 s |
| 20 s flight: real reads; read again | 295; 208 MiB | 296; 213 MiB |

- The raster view differs from 2d's as much as two launches of 2d differ from each other. The path-traced pictures show the same scene, but path tracing has no launch pair of 2d to give the noise between launches. The moves run has no holes and no odd tiles.
- **Two things moved.** Page memory in use is 19% lower, because a page holds one level and brings in fewer groups that nobody asked for. Pinned memory is 56 MiB higher. Merged regions' root pages now hold their nodes, portals and instances,
  about 34 MiB in the whole cache before rounding to size classes, which fits the increase but was not measured apart. The tables that hold the same go in stage 7.
- Not covered: grass, wind and interiors, the demo's assemblies, and timing over several launches.

**For stage 3b:**
- Builders fill the tables and pages as before, and `PartEncoder` makes the file, so the merged builder needs no code for the format. New rules for groups go into `ClusterLODBuildTypes.h` (parents, base, sets), which the planner, encoder, validator and
  runtime share.
- Readers can use `CLodCache::PartSections` for the new sections. Portals and nodes in pages are in another order than in the tables: `PartIndex::nodeNumbers` and `portalNumbers` translate.
- The encoder looks up other parts in the cache while it saves. A part must be saved before what refers to it.
- Decoding a part reference's material needs the texture folders the NIF was imported with. Settled in 3b: they are part of the encoding.

#### Stage 3b results

**What changed.** Three steps, each built, tested and pushed by itself:
1. *Materials in part references.* A reference names its material by a 64-bit hash of the encoded material, kept once in `cache/clod/materials/<hash>.clodmat`. The texture search folders are part of the encoding, so whoever decodes it needs nothing else.
   171,791 slots name 13,977 materials: 63.7 MiB where copies would be 779.5 MiB. The merge stage deletes the ones that no region names.
2. *One builder* (section 3.7). USD assemblies are built by the merge builder.
3. *Readers.* Tools and builders read a finished part from its pages. Payloads name an entry and hold no copy of its tables.

Schema 88 is unchanged. Builder revision 11 rebuilds only parts with a voxel branch of their own, NIF payloads are at version 66 and grass top levels at version 10.

**Same content.** `CLodEval digest` against 3a, all 37,274 parts after a full rebuild: 6,445 merged regions, 48 terrain worlds and 30,779 of 30,781 ordinary meshes are the same in everything. The other two, `floracanisroot01` and `tundrashrub04`,
have the same groups, errors, leaves and hierarchy; only the word that names the finer group in their voxel clusters differs, which is the defect fixed below. All parts pass `CLodEval validate`, which now also reads each part from its pages and compares the
result with the tables, field by field.

**The builder, for assemblies:**
- A placement stays open, so it is drawn by its portal alone, when it is skinned, when its part is itself an assembly, has more than one UV set or no normals, when it is not entered at its part's top, or when the file would have too many groups.
  An item that a merged node replaces at every distance needs no portal.
- Library parts are copied in front of the root's groups, and the portals of parts in the same file go into the root page. There is one portal per instance; member sets for voxels and for locked borders are the merged regions' own.
- **Voxels are traced from triangles, with 512 rays a cell.** Compared with a reference from fine triangles, averaged over blocks of pixels (error of the picture at 8, 16 and 32 pixels of LOD error):

  | Traced from | 8 | 16 | 32 |
  |---|---:|---:|---:|
  | The old assembly builder, as it was | 10.55% | 8.13% | 6.46% |
  | The part's triangles where it changes to voxels | 10.18% | 7.10% | 5.02% |
  | The part's full triangles | 10.05% | 7.12% | 4.84% |

  With 8 rays, the regions' setting, the error is 14.4%, and with 64 it is 10.6%. 512 rays add 0.3 s to an 11 s build. Since the voxel levels of 2026-12-31 an assembly takes 64, and up to 512 in nodes of few cells. The full triangles are hardly better and cost much more to load. Merged regions keep 8 rays (SARP `docs/open-defects.md`).
- Every item is drawn exactly once: `MergeHierarchyTests` takes a rigid, a forked, a partly skinned and a skinned assembly through 210,000 states a branch, with any pages missing. None is undrawn and none is drawn twice.

**What readers use:**

| | |
|---|---|
| `CLodCache::OpenPart(source)` | A finished part: tables as its pages have them, its pages, and their content hash. The merger, the micromap baker, terrain's merge and `CLodEval` use it |
| `ReadPart`, `FindReadDifferences` (`CLodPartFile.h`) | The reader itself, and what it finds against the tables. `ORGCLOD_VALIDATE_SAVES=1` compares on every save |
| `CLodCache::TryLoadReferenced(source)` | The tables that the renderer uploads, for a payload that names the entry. Nothing if the entry is gone, damaged or of another build; the payload is then a miss |

- `ReadPart` takes from the metadata only names, sizes, counts, references, the palette, and per group what no page holds: depth, parent, `maxParentError`, vertex ranges, first meshlet and the diagnostic flags (simplify method, validation,
  no stand-in, used with the next); also the ranges of each level and the parts of a library. **Stage 7 must keep these in the metadata, or drop them with their readers** (`CLodEval`, `CLodCacheTool`). `segmentBounds` are in no page, and only the digest reads them.
- Pages do not keep the order of the segments' table, nor the border between two voxel segments of one leaf that refine into the same group. A portal into another part always enters its top.
- A merged region's key now has the page content of each part it names, and its record the content of its own. Before, a part whose pages changed and whose triangles did not would have left regions with links to old pages.

**Fixed:** voxel clusters of a forked part named the triangle version of their finer group. The encoder writes the right one, and the validator no longer allows for it.

**Pinned memory (+56 MiB in 3a), split by section.** The bases of all parts, offline, MiB in the pool:

| Clusters | Rounding to page sizes | Nodes | Part instances | Links | Runs | Headers | Portals | Directory | All |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 1,020.5 | 431.6 | 32.0 | 14.8 | 9.5 | 6.9 | 4.6 | 3.7 | 0.7 | 1,524.4 |

- The hierarchy in root pages takes 72.5 MiB of that, with the rounding it causes; 62 of them are merged regions'.
- **The planner cannot do better.** All but 3 MiB of the base is in pages with a single group, and the best cut saves 0.1 MiB. A page of its own for the hierarchy would save an estimated 10 to 30 MiB, and cost a read for each root.
- What is left goes in stage 7 (the tables that hold the same) and stage 8 (pinned slabs). Page sizes between the powers of two would save 218 MiB of the base and 921 MiB of all pages: decide on them with stage 8's single pool.

**Merged regions take 9.5% more of the pool than in 2d** (+258 MiB): 73 MiB more bytes in pages, nearly all new sections; 63 MiB because the hierarchy lifts root pages into the next size; and, by subtraction, about 122 MiB from pages that hold one level or only the base.

**Preprocess.** NIF payloads, regions and all 48 worlds rebuilt, meshes kept: 261 s with a peak of 11.9 GiB; terrain took 71 s inside that run. The pack is 16,280 MiB, of which about 4 GiB are terrain meshes of the builder before (SARP `docs/open-defects.md`).
3a's 275 s and 12,989 MiB are of a cleared cache, so neither compares directly.

**Live, SaveLab** (3a: one launch; 3b: as given):

| | 3a | 3b |
|---|---:|---:|
| Culling pass 1; pass 2 | 0.916; 0.285 ms | 0.951, 0.956; 0.257, 0.268 ms |
| Hardware raster pass 1; materials | 0.837; 1.055 ms | 0.822, 0.815; 1.071 ms (second launch) |
| Path tracing | 13.86 ms | 15.87, 16.19, 13.20, 16.95 ms |
| Load, raster view | 13.6 s | 14.8 s (24.5 s in the first launch after the preprocess) |
| Load, path traced view | | 11.3 to 12.6 s |
| Pinned slabs | 732 MiB | 732 MiB |
| Four jumps settle in | 0.21, 0.25, 0.48, 0.20 s | 0.21, 0.23, 0.51, 0.19 s |

- Pictures of the raster view differ from 3a's as much as two launches of 3b differ from each other. The moves run has no holes and no odd tiles.
- **Path tracing has two speeds, one a launch** (measured after 3b, four launches of its build): about 13.4 ms and about 17.1 ms, at the same GPU clock. The launches of stage 2b show both too, and an earlier note found that the driver compiles
  one shader in several ways. So one launch a side says nothing: take four a side and compare the fast ones with the fast ones. 3a's 13.86 ms and 3b's 13.20 ms are both fast launches.
- Culling pass 1 is not slower: four more launches of the same build took 0.907, 0.913, 0.901 and 0.912 ms (stage 4's before side). The 0.951 and 0.956 ms were noise between sessions. The shaders had changed since 3a, though only by code that no kernel uses.
- Grass was drawn with wind on, with impostors and with voxels from 6 cells out (`SARP_GRASS_MERGED_TO_VOXEL_CELL_DISTANCE=6`, as the default never reaches them). A second launch read the cells that the first had stored without refusing any.
  Cells were still loading when the pictures were taken.

**Assemblies, live:**
- *Triangles only* (400 rocks): near, the picture matches the old builder's (0.1% of the pixels differ by more than 10%). At 16 pixels of error it takes 1,855 clusters instead of 3,608. The far view was looked at and is whole; there is no far picture of the old builder.
- *A pine branch, 12 skinned placements:* 31,230 clusters near, 116 at 45 m, voxels in both views, and no violation of the residency check.
- *The whole pine:* 46 entries, all valid, 42 with a voxel branch; the others are a single group. It draws 77,253 voxel clusters, and nothing is missing in the picture. All its placements are skinned, so all stay open and nothing merges above them.
- **There is no picture of the pine with voxels from before.** Until this stage it was drawn without them, for two reasons older than 3b: the demo's pipeline left out `ClusterLodVoxelTechnique`, and the tree's rule in `config/asset_settings.json` was written for another path.
  Its earlier timings are therefore void.
- Building the pine offline takes 38.4 GiB with 4 imports at a time (`SARP_SCHEDULER_ASSET_IMPORT_CONCURRENCY=4`, 10 workers), and more than 32 GiB with the default. Whether the old builder took as much was not measured.

**Not covered:** interiors, path tracing against 3a side by side, and a merged region with voxels in a real cache (SaveLab has none; the tests cover them).

**For stage 4:**
- `externalParts[i].material` is a name: `CLodCache::TryLoadMaterial`, then `NIFLoader::DecodeMaterial`. Its texture folders come with it. The payload version is part of the encoding, so raising it renames every material.
- Compare `partIndex.referenceContent[i]` with the content hash of the part that is there before following links into it. The preprocessor now rebuilds a region when they differ; a part that the renderer imports again by itself can still differ.
- A payload names its parts, so a host can load a part from the name alone (`TryLoadReferenced`), without the payload's meshes.
- `runs/3b/readers.*` is the digest to compare with.

#### Stage 4 results

**What changed.** Registering a root reads its own entry and nothing of the parts it names. The geometry store (ORG-ClusterLOD, `CLodGeometryStoreParts.cpp`) loads those itself:
- *Asking.* A part that is not loaded has a **stand-in group**: no clusters, never resident. The portals' link groups name it, so the shared rule keeps those portals shut, and a view that asks for the group asks for the part. No shader and no request format changed.
  Until the part is there, the portal also has the stack depth `CLOD_PORTAL_PART_NOT_LOADED`, which no traversal follows.
- *Reading.* At most 64 parts at a time (8 until the follow-up below), by name (`TryLoadReferenced`), in blocking tasks.
- *Registering and attaching* is a streaming task: at most 4 ms a turn, and at most 1 ms at a time under the authoring lock. All parts registered since a root's last turn are attached to it at once. Nothing of it runs on the render thread.
- *Portals without a stand-in* ask for their part as soon as the root is registered, at the highest priority.
- *Wrong parts.* `partIndex.referenceContent[i]` is compared with the content of the part that is there before any link is followed. A part that is missing, damaged, of another build or of other content is refused, with one line in the log, and is not tried again. Its stand-in stays.
- *Materials* come from the references (`CLodCache::TryLoadMaterial`) and are registered with the root, as decided.

**Found on the way, and fixed:**
- Draw records waited for a geometry root that covers their rows. With parts attached all the time that root is always a new one, so placements were published late. They only ask for such a root now (`ObjectManager::RequireGeometryCoverage`).
- A batch of template materials ended after 256 joins. Merged regions name the same materials again and again, so it now ends after 256 different ones.
- The transform index of a waiting portal has to be rebased before the portal is stored. The new test found this one: parts would have appeared in the wrong place.

**What still reads parts through the host.**

| | |
|---|---|
| Ray and path tracing | Do not: they follow the same portals. Micromaps ask the store for each group's container |
| Picking, statistics, draw records | Name the root, as before |
| Shadows | Ask through the stand-in groups, and are drawn again when a part arrives |
| Wind | Skinned parts are never merged, so no part loaded by name is skinned |
| Voxel materials | Rows are made when a part is attached |
| Grass | Uses no such parts |
| Tools, the preprocessor, USD assemblies | Still pass parts in (`Mesh::SetPortalParts`); an assembly's parts are in its own file |

**Live, SaveLab, warm.** Before is `9202207`:

| | Before | Stage 4 |
|---|---:|---:|
| Assets that the host loads | 2,603 | 1,181 |
| Entries read during the load | not counted | 5,740 to 5,759, about 3,010 of them roots |
| Parts registered after loading | all 5,461 | about 2,730 of 5,461 named, 1.6 MiB of tables |
| Load, raster view, same session | 12.2, 12.3, 11.5 s | 13.2, 13.7, 13.7 s |
| Culling pass 1, same session | 0.926, 0.927, 0.928 ms | 0.930, 0.932, 0.947 ms |
| Culling pass 2 | 0.287 to 0.302 ms | 0.272 to 0.288 ms |
| Hardware; software raster pass 1 | 0.835 to 0.840; 0.739 to 0.746 ms | 0.83 to 0.84; 0.725 to 0.740 ms |
| Materials | 1.057 to 1.084 ms | 1.046 to 1.060 ms |
| Visible clusters | 66,471 | 66,471 |
| Load, path traced view, same session | 11.3, 11.6, 11.6, 11.9 s | 13.1, 12.4, 13.1, 12.9 s |
| Path tracing, same session | 13.69, 15.91, 16.64, 16.36 ms | 14.80, 16.33, 13.34, 13.94 ms |
| Pinned slabs | 732 MiB | 732 MiB |
| Four jumps settle in | 0.21, 0.23, 0.51, 0.19 s | 0.20, 0.41, 0.54, 0.20 s |
| 20 s flight: read; read again | 296; 213 MiB | 294; 215 MiB |
| Frames over 20 ms in the moves run | 7, longest 36.6 ms | 3, longest 27.3 ms |
| Interior (Dragonsreach): load; visible | 7.8 s; 2,057 | 8.0 s; 2,057 |

- These load times are from before the follow-up below, which made the load faster than before the stage.
- Path tracing has two speeds, so compare the fast launches: 13.69 before, 13.34 and 13.94 ms now. It is no slower.
- **A root opens no other part's file.** `clod_reads_*` in the sampling report counts entries, merged meshes, materials and loose containers. 5,740 entries are the roots and the parts that views asked for. In the interior no part is named and none is read.
- About half the parts are needed at rest anyway, since the view opens them. The gain is in what a root costs before it is looked at, which is what the second merge level needs.
- The pinned memory is the same: pinned are the roots' bases.

**Moves, with `ORGCLOD_STREAMING_VALIDATE=1`.** No holes at rest, early after a jump or in flight, and no error of the check:

| | Tamriel | Soul Cairn |
|---|---:|---:|
| Parts named | 5,464 | 302 |
| Loaded after the load; after the jumps; after the flight | about 2,730; 4,074; 4,174 | 210; 290; 294 |
| Their tables | 2.4 MiB | 190 KB |
| Jumps settle in | 0.20, 0.41, 0.54, 0.20 s | 0.08, 0.11, 0.11, 0.06 s |

Nothing is released yet (stage 8), so these only grow. The bases of loaded parts are streamed pages and can be evicted; the tables stay.

**Tests.** `clod_parts_by_name` loads roots and parts and evicts in 30 random orders, and takes a missing, a changed and a damaged part, each in a process of its own: 6 parts load, 1 is refused, its portal stays shut and the other 8 open.
`pclod_streaming_random lateparts` lets parts arrive late or fail in 100 random runs of the streaming system. The full ctest run passes, 742 of 742;
the run before it had three failures, two of them explained below.

**Follow-up: the slower load (2026-12-28).** Load is the time from the first log line to 3 s after the last CLod activity. Late textures do not start that wait over: the check counts none as pending. So the first
explanation, that parts made the textures later, was wrong.

- *Cause.* Placements are published when the last material variant is accepted, and that waits for the texture image table. The table was ready at 3.2 s, but waited 2.2 s for its turn (1.75 s before the stage). In the same
  one-at-a-time queue, every accepted batch of material uses ran a whole material commit, 1.6 to 1.9 ms each, with up to 377 batches waiting (213 before). The stage made an older cost larger.
- *Fix 1.* A batch asks for a commit instead of running one, and one commit takes in all batches accepted before it (`MaterialManager::ReserveMaterialUsage`). In the runs with timelines, all placements were published after 7.1 to 8.4 s, against 8.5 to 9.5 s before the stage and 10.0 to 10.9 s with it.
- *Fix 2.* What a portal needs of a part is worked out once per part, not once per root.
- *Fix 3.* 64 reads at a time. Parts arrive in larger bursts, so a root gets more of them at once: about 53,000 link groups written during a load, against 141,000 with 8 (same build, 4 launches each). Load 11.4 against 12.4 s, means of the same launches.

| Same session, first launch after a change of host left out | Before the stage | Now |
|---|---:|---:|
| Load, raster view | 12.31, 12.99, 12.48, 12.49 s | 11.31, 11.20, 11.65, 11.59 s |
| Load, path traced view | 12.51, 12.47, 14.14 s | 10.88, 11.10, 10.72 s |
| Visible clusters | 66,471 | 66,471 |

Moves in Tamriel, same session, stage 4 without and with these fixes: 11 and 11 frames over 20 ms after the load, longest 31.2 and 26.8 ms; during the load 17 and 16, longest 54.6 and 44.9 ms. No holes, no error of the check, and the pictures match.
The count varies between runs of the same code (3 to 36), so compare it only within a session.

**The tests that failed once.** The four `clod_parts_by_name` tests start together and named their folder only by the clock. ctest starts them so close together (median 18 us apart) that two can read the same 100 ns tick. They then share a folder, where each
spoils or deletes what the other uses. Shown: in 25 side-by-side starts two rounds had three folders for four tests. Exactly two tests failed in each, with the full run's message. The name has the process id now, in `matrt_Runtime` (two tests, same fault) and
`rev_test_support.h` too. In 40 more starts the same tick was read five times and all 160 tests passed. `AsyncStateGraphTests` cannot have this cause, as it is one test with a folder prefix of its own. It is not explained and stays in SARP `docs/open-defects.md`.

**The deployed cache.** The manifest of model payloads that was rebuilt by hand after the `--side pre` accident is now one that the preprocessor wrote: the same 8,728 lines in another order. The first full preprocess after the stage built the 6,445 merged regions and
the terrain again, because the stage changed files that the builder fingerprint covers; the next one reused all. Three launches after that wrote nothing to the cache: 11.88, 11.42 and 10.79 s, 66,471 visible.

**Not covered:** merged regions with voxels (SaveLab has none), a flight in the path traced view, and other interiors.

**Traps when measuring** (SARP `docs/open-defects.md`):
- `clod_parts_runs.py --side pre` is the snapshot from before stage 0, with other cache versions. It shares the deployed cache: it refused the payloads, imported everything again, and replaced `nif_meta_index/manifest.tsv` with a short one, after which today's host
  refused the pack's payloads too. That was undone, and the script now refuses that side unless told otherwise. For a before side, deploy the host of the commit before.
- The first launch after another host rebuilds the terrain material cache, and may settle with an empty scene.

**The second merge level** (`SARP_MERGE_SECOND_LEVEL=8`, SaveLab). It needed three changes and no new format:

- A root is in the recipe of every cell it covers, and stays while any of them is loaded.
- When embedded meshes share a part, the part's material name comes from whichever copy has it. Before, 217 of 642 roots were refused and their rocks were missing. The check for holes did not see that, because it only finds pixels that
  one can see through; the comparison with one level did.
- CLod reads the embedded meshes' coarsest groups once after the root is registered (`earlyRanges`). They are not pinned.

| | One level | Two levels |
|---|---:|---:|
| Load at radius 100, same session, without the first launch | 12.8, 13.6, 14.5 s | 14.6, 12.9, 14.0 s |
| Culling pass 1; pass 2 | 0.949 to 0.970; 0.287 to 0.296 ms | 1.014 to 1.056; 0.331 to 0.349 ms |
| Visible clusters at rest | 66,471 | 66,471 |
| Radius 100: pinned slabs; streaming slabs | 732; 1,808 MiB | 264; 2,112 to 2,208 MiB |
| Radius 5 after the flight: pinned slabs; streaming slabs | 264; 832 MiB | 176; 928 MiB |
| Live data in the pack; merged pages in it | 15.9; 10.0 GiB | 24.7; 18.7 GiB |
| Different tiles at rest and in flight: Tamriel radius 100, radius 5, Soul Cairn | | at most 0.16% each (limit 0.2%) |
| Different tiles just after a jump, worst: the same three | | 1.60%, 1.21%, 0.69% |

- **Nothing is missing** at rest or moving, near the edge of the loaded region too, in Tamriel or the Soul Cairn.
- **It stays off.** The pinned memory falls by 468 MiB at radius 100, but streaming memory takes 300 to 400 MiB of that back, and at radius 5 the total is the same. Culling takes about 8% and 17% longer, loading is no faster, the pack
  is 56% larger, and for a moment after a jump mountains and ruins show large flat pieces that one level does not show.
- **Before it can be the default:** `SarpStaticExtension::CollectGroupHold` keeps a group with a height atlas variant by one cell only, so the tiles of a root's other cells are not registered (from reading the code). A root that reaches
  out of the radius probably draws objects where LOD blocks are drawn too; not looked at.

#### Stage 5 results

**Done (2026-12-29).** Stage 5 makes everything after culling find a cluster by page and run.

**The pool (step 1, done).** At most 4 buffers with descriptors next to each other; today's slabs are regions in them. A page's address is
20 bits: 2 of buffer, 18 of offset in 4 KiB steps. The first 64 KiB of buffer 0 stay empty, so 0 is "no page". `clodPageAddress.hlsli`
decodes it, `PagePool::GetPageAddress` makes it.

- **Pinned pages** use the same buffers and the same address. Their 4 MiB slabs are placed after or between the streaming slabs, and go in stage 8.
- **Growth.** A new buffer is made when no buffer has room for a slab. Nothing moves, nothing waits: no page names the new buffer until its
  slab is in the pool, and its descriptor was reserved at the start.
- **Buffer sizes: 256, 512, 1024, 1024 MiB,** not 4 of 1 GiB. What a buffer has left over is video memory nobody else can use. With 1 GiB
  after the first, the saved view had 2304 MiB of buffers for 1420 to 1555 MiB of slabs; now 1792. A buffer is
  halved only when there is no memory for it. It used to be halved when the driver's budget had less room, which happened for a moment
  during one of 18 loads: the four buffers came to 1024 MiB in all, and streaming was stuck for the session. `ORGCLOD_PAGE_POOL_MIB` above the default asks for 1 GiB buffers.
- **Consequence for the cap.** Streaming and pinned slabs share 2816 MiB. With 732 MiB pinned, streaming stops at 2084 MiB, not 2304.
- **A trap for every reader:** a pool buffer has more bits than 32 bits can count. The UV readers added the page's offset up in bits, which
  wrapped past 512 MiB and gave wrong UVs in pages there. They now take the byte base apart from the bit offset.
- The GPU page table was read by nobody and is gone.

**Owner word and content stamp (step 2, done).** The page header's `owner` is written into the same upload as the page (into the staging copy; after
a DirectStorage read to video memory, by an upload of that one word when the load is completed). A page map entry names a page only after that, so nobody
reads a page without its owner. The build writes the content stamp. The random streaming test's model of the GPU accepts a page only with the right owner.

**The comparison.** `ORGCLOD_SOURCE_GROUP_VALIDATION=1` compiles a check into the raster bucket histogram, which sees every visible cluster of every
variant and phase, voxels and shadows too. It compares the page's owner, run, group, kind, joints, material slot and address with the group, segment,
page map and part tables (`clodSourceGroupValidation.hlsli`), and logs the first disagreements and running totals. Normal kernels have none of it. Before
any reader changed: 0 of 268 million clusters disagreed in Skyrim through jumps, a flight and rest, and 0 of 260 thousand for the voxel branch in the demo.

- **Deviation: the visible cluster names its page and its place in the page, not its run.** The descriptor (voxel record) names the run, and nearly no
  reader wants it. The 21 bits left over still carry the global group, for this comparison alone.
- **It goes with the tables it reads** (stages 6 and 7), and the group bits with it.

**The readers (step 3, done).** A cluster's page header gives its part's flags, joints, material slots and vertex layout. Its
descriptor names the run, and the run the group.

- **What the page cannot say is one row per placement of a part under a root,** `CLod::AssemblyPlacements`: where its material slots begin in the
  root's palette, and its bone remap. It replaces two tables and two metadata fields.
- **Skinning is the page's own question.** Reyes and the wind cache asked the drawn root's flags. A skinned part under a root without joints was rigid there and
  skinned in raster. Both now skin it. No content here has such a root, so this is not tested.
- **The audit** (`CLodPartAccessAudit`) fails if a shader after culling looks a cluster up through its group. Its exceptions are named in the script.

**Readers after culling: the checklist.** What each read of the tables, and what it reads instead.

| Reader | Before | Instead |
|---|---|---|
| Hardware and software raster (`clodRasterCluster`, `clodResolveMeshlet`, `clodDrawMesh`) | group and mesh metadata for the material slot and skinning | material slot and flags of the page header and descriptor |
| Voxel raster (`voxelSoftwareRaster`) | segment, page map (in the build of its work list); metadata for the bone remap | page address; bone remap by placement |
| Material resolve (`clodFetch`, `clodFetchVoxel`, `clodMaterialPalette`; hosts' `materials_program_pixel`, `canonicalSurfaceDebug`) | group's part for slots, metadata for the bone remap and geometry group | page header, placement |
| Reyes (`reyesClassify`, `reyesSeedPatches`, `reyesSplit`, `reyesBuildRasterWork`, `reyesPatchRaster`, `reyesPatchVirtualShadowRaster`) | metadata through the material slot | page header |
| Shadows (`virtualShadowBlockExpansion`, shadow raster) | group and metadata for the material slot | page header |
| Wind skin cache (`dynamicWindSkinCache`) | group | page header |
| Dicing in the work graph (`workGraphCulling`) | group | page header |
| Ray tracing: CLAS cache, groups, scene build, micromaps | group rows, page map, segments, metadata | page address, group within the part and content stamp; part, group, content stamp and material for micromaps |
| Ray hits (`clodFetchPathHit`, `rayTracedVisibility`; hosts' `pathTrace`, `rayTracedReflections`, `rayTracedSubsurface`) | group and metadata | page header |
| C++ passes that declare those tables only for the readers above | 17 files | their declarations go with the last reader in each |

**Ray tracing (step 4, done).** The CLAS cache finds a cluster's CLAS by its page's address and its group's number in the part, and uses it only while
the page has the content stamp it was built from. `docs/clod_raytracing.md` (SARP) describes the passes.

- **Deviation: the key is not the page's run but the run's group in that page.** A run is split by material slot too, so in Skyrim it has 2.5 clusters on
  average, and a group 26. Keyed by runs, 65,037 of them used up the 65,536 chunks of 32 CLAS IDs, and the cache never settled (40,646 clusters
  without CLAS every frame). A group's runs are next to each other in a page, and a CLAS doesn't care about the material slot.
- **A table of the frame's runs replaces the rows by global group.** 256k rows of 32 bytes, made anew each frame, last frame's kept. It does not grow with
  the scene. Which of two runs gets a row both want is up to timing, so their build order can swap.
- **Micromaps are named by part number, group, content stamp and material.** They survive a page that moves. A part that takes a freed number
  gets nothing of the other's, as the stamp differs.
- **Hits** read the page and the cluster's place in it from the CLAS info, then the page header and the placement. The info has the stamp only in the comparison.
- **The comparison** covers the CLAS as well: whether the page of each listed cluster's CLAS still has the stamp it was built from, and is the listed page.

**Wind caches** need no stamp: the bounds are per frame, and the skin cache is cleared for every pass.

**Found on the way.**

- **Loading got slower, and is not any more.** The CPU finds a part's pages by part number (`m_clodPartIndex`), in an index made for global groups. It copies the
  4096 entries around a number to change one. Group ranges are sparse, part numbers dense: every registration copied up to 4096 owners. The first
  timed jump took 1.80 to 1.92 s instead of 1.28 to 1.57 s. With 8 numbers a chunk it takes 1.28 s.
- **Step 4 disabled all micromaps when it was pushed** (`32d8dda`): the CLAS build read the content stamp in place of the material identity. Pictures stay right without
  micromaps, only slower, so no comparison saw it. `clod_parts_runs.py` now reports the counts of clusters with and without. Fixed in `fd24d0a`.
- **Two C++ decoders of page map entries** (pixel picks, cluster telemetry) still read the old address after step 1. Fixed in SARP `5af7c5f`.

**Checks.**

| Check | Result |
|---|---|
| Comparison, Skyrim raster, all moves | 537 million clusters, 0 disagree |
| Comparison, Skyrim path traced, rest and moves | 741 and 880 million clusters and CLAS, 0 disagree |
| Comparison, demo: voxel branch, skinned with Reyes, animated shadows | 0 disagree |
| Does the comparison see faults? | Yes. With a fault put in: 44 of 556 voxel clusters, and 62 million disagreements in ray tracing |
| Skyrim raster, old and new | 66,471 visible clusters both. Normals differ in 12% of pixels by rounding: 0.06% are off by more than 0.002, and 0.05% between two captures of one side |
| Moves, raster | No holes, nothing missing, no streaming violations. The run first cited here had blurred textures, which its checks did not see: see "Texture memory" below. This row is from a full run on the final code (`verify_moves`), with all fine detail within 0.3% of stage 4 |
| Work graph kernels | Compile |
| Moves, path traced, final code | No holes, no violations, 940 million clusters and CLAS compared, 0 disagree |
| Path traced picture, old and new | Light in 16 pixel blocks differs by 3.3%, two captures of one side by 3.2%; mean 0.05% apart. Not a converged reference: one sample a frame |
| Demo voxel view | 214,500 visible clusters both, picture within noise |
| ctest | 744 pass. One failed first: the scripts' fake host lacked a setting that `CLodPartsView.cs` sets since step 4 |

**Tests** by case. A page place taken by another part, moved content, two runs of a group, the last run of a page: `clodrt_run_identity`. Place reuse while
earlier frames' work names it, portals, forked parts: `pclod_streaming_random` (a model of the GPU) and `MergeHierarchyTests` (builder). Pool growth:
`clodrt_grow`. UVs far into a buffer: `clodpages_high_offset_uv`. Skinned parts and Reyes: only the demo scenarios.

**Numbers.** 2560x1600, milliseconds unless noted. Skyrim raster passes: means of 5 alternating pairs. The rest: one launch a side, in one session, with the final code

| | Before | After |
|---|---|---|
| Skyrim: culling, first and second phase | 0.955, 0.297 | 0.893, 0.290 |
| Skyrim: hardware, software raster | 0.835, 0.740 | 0.817, 0.683 |
| Skyrim: materials | 1.061 | 1.019 |
| Skyrim: path tracing (two speeds a launch, 1 ms apart or more) | 14.0 | 12.9 |
| Demo voxels: culling, both phases | 1.867, 0.226 | 1.638, 0.225 |
| Demo voxels: hardware, software, voxel raster | 1.459, 1.028, 14.82 | 1.221, 0.947, 14.57 |
| Demo voxels: shadow culling and raster | 2.169, 0.100 | 2.156, 0.088 |
| Submission thread a frame | 8.8 | 6.9 |
| Load, raster and path traced, first launch after a swap | 14.8 s, 10.8 s | 15.2 s, 11.2 s |
| Timed jumps | 1.28 to 1.57, 0.30, 0.65, 0.20 s | 1.28, 0.29, 0.65, 0.21 s |
| Ray tracing memory in all; CLAS of it | 2600, 631 MiB | 2574, 639 MiB |
| Pool buffers at the saved view (slabs in them) | 1420 to 1555 MiB | 1792 MiB (the same slabs) |
| Pool buffers after the raster moves (slabs in them) | 2596 MiB | 2816 MiB (2532) |

The 0.4 s of load may be left from this stage or chance: one launch a side does not tell. The renderer's own figure for video memory in use swings by several hundred MiB
between launches of one build, so the pool's row is the one to go by.

**Texture memory.** The full raster moves run of 2026-12-28 lost up to 12% of the fine detail in every pose after the first jump. Video memory had run out: everything but the
texture windows filled 92% of the budget, so all demand was pulled back, to free less than 1 MiB of 23. Three things came together:

- The pool's 4th buffer (1 GiB) is made during the moves, for slabs that need about 740 MiB of it.
- That run had about 700 MiB more in shared heaps than others. The validation options add no resources; the heaps were left over, probably from loading.
- Other programs on the desktop change the budget by several hundred MiB from run to run.

Texture windows now always get 2% of the budget (`texture-streaming.md`), and `clod_parts_moves.py` fails a run whose textures were pulled back, and a comparison that lost detail.
The memory itself is not back at stage 4's level. [clod-memory.md](clod-memory.md) has the account, by resource; how CLod sizes its buffers is to be decided anew.

#### For stage 6

- **A page's address** names its place: `PagePool::GetPageAddress`, `clodPageAddress.hlsli`. 20 bits, 0 is no page. It says nothing about what is there.
- **The owner word** says whose page it is, in the same upload as the page. The page map names the page only after that. Keep this order: every reader relies on it.
- **The content stamp** says which content. A place used again by the same part needs it. The CLAS cache and the micromaps compare it.
- **There is no page state yet.** Whether a page may be read is still in the page map and the non-resident bits. Nothing after culling reads them.
- **What still writes the old tables:** `CLodGeometryStore` groups, segments, mesh metadata and page map; `CLodDiskStreaming` and
  `CLodStreamingCompletions` page map entries; `CLodStreamingBeginFramePass` the non-resident bits.
- **What still reads them:** traversal and culling (the files are in `CLodPartAccessAudit.cmake`); the comparison; and on the CPU `GetCLodRayTracingRun`, which finds a
  micromap's source through segments and the page map. It needs a way from part, group and page to the page's file location.
- **What goes later.** `clodRayTracingGroups`, the comparison and the 21 group bits of a visible cluster: stage 7. The comparison is the only test that sees both ways, so
  keep it until the last table is gone. `rayTracedVisibility` keeps its one read of the draw's part record.
- **An index by part number must have small chunks** (`CLodGroupRangeIndex`, see above).
- **Resource lists cost.** The large buffers took the submission thread from about 8.8 to 6.9 ms a frame. A list of many buffers per pass would bring it back.

#### Stage 6 results

**Done (2026-12-29).** The CPU streams pages of parts: requests, reads, use, eviction and residency all go by part and page entry. No global group number is left in
streaming but in one function, `CLodStreamingSystem::WriteOldTables`.

- **`CLodPageResidency`** holds which pages are in, usable, held and idle, as plain CPU state with no storage behind it. **`CLodPageStreamer`** loads, places and evicts
  them and writes what the GPU is told. Both replace the group state machine.
- **Requests** name a page (`CLodPackEntryName`: entry and part). All requesters write the same list as before, sorted by the same pass.
- **Use** comes from the GPU as changes (`clodUsedPages.hlsl`): a page is reported when it is first used, and again when a stretch of 8 frames passed without use. What
  does not fit in a report stays unreported and comes in the next. A lost report shows as a gap in the numbers, and the GPU then starts over.
- **A page's place is written in one word** of its part's directory, in the root page, in place. The contents and the owner go in an earlier upload batch than the word.
- **The CLAS cache and the micromaps find a page by its name,** not its address.

**Deviation from 3.1: the root page's address is not in the part's record.** The metadata table is published as whole versions, so nothing may write into it in place.
`CLod::RootPages`, one word per part, belongs to streaming; `CLodMeshMetadata::rootPageSlot` names the word. `CLodFindPage` checks the owner, the entry and the directory's length, because
a frame can still hold a row that has been given away.

**CPU time of streaming's task**, a temporary timer, no validation, no DRED, one launch a side. The raster launch after had an idle age of 45 s, not 60:

| | Raster before | after | Path traced before | after |
|---|---:|---:|---:|---:|
| At rest, mean of a tick, ms | 2.04 | 0.044 | 2.28 | 0.070 |
| At rest, ms a second | 242 | 6 | 152 | 6 |
| In the flight, mean of a tick, ms | 1.90 | 0.073 | 2.54 | 0.094 |
| In the flight, 95th percentile, ms | 3.4 | 0.24 | 4.6 | 0.30 |
| Ticks a second in the flight | 173 | 302 | 101 | 170 |

`pclod_streaming_random tickcost` holds this: 0.8 us with 2,600 pages in use, 1.3 us with 24,400, and nothing changing. It also loads a deep part with two parents for each group, which must not
take a pass more than 250 ms (it takes 8).

**The moves runs**, one launch each, MiB. "Checked" runs had `ORGCLOD_STREAMING_VALIDATE=1`, the slab checks and DRED on, and 0 violations. No run had a hole. Detail is within 0.4 % everywhere.

| | Evicted, read, read again in the flight | Device, last two samples |
|---|---|---:|
| Raster before, checked and not | 176, 150, 77 and 178, 149, 78 | 6,828, 7,227 and 6,843, 6,895 |
| Raster, checked | 54, 74, 1 | 7,025, 7,434 |
| Path traced before, checked and not | 123, 104, 31 and 66, 77, 2 | 6,590, 6,643 and 6,715, 6,737 |
| Path traced, checked (idle age still in ticks) | 72, 74, 0 | 6,604, 6,648 |
| Path traced | 74, 76, 0 | 6,608, 6,620 |
| Raster, limit 768, before, checked | 1,597, 1,226, 1,138 | 6,079, 6,602 |
| Raster, limit 768, checked (idle age still in ticks) | 1,555, 1,191, 1,108 | 5,788, 6,032 |

**Raster reads half as much and holds more: 180 to 200 MiB in the sample before the last, one launch.** 64 MiB of that is one more buffer, not traced; about 96 are slabs (1,728 before, 1,824 after). Path tracing holds no more.
The reads and the slabs follow how long an idle page stays while the pool can grow. That was 3,600 ticks, so about 21 to 54 s
depending on the frame rate; now it is 60 s. The flight's figures follow this number, path traced: 277, 244, 174 with 20 s, 171, 142, 72 with 45 s, 74, 76, 0 with 60 s. Step 10 decides it anew.

**Culling costs the same.** Pass 1 at the saved view without DRED: 0.899 ms before, 0.89 to 0.94 in three launches after; pass 2 0.292 and 0.28 to 0.29. The 0.97 against 0.87 ms measured with DRED was not real.
The GPU time of the new use pass was not measured by itself.

**Faults that the tests did not see at first, and Skyrim did.** The first three have a random case now that fails without the fix.

- The root page can be the first page of a group on several. What was behind it was skipped, and its other pages got no word.
- `IsUnloadable` followed every way to a page, not every page. In a deep part that is more than can be counted: one pass took 21 s while loading.
- A page that many loads wait for asked the pool for room once for each. The pool grew to its limit with empty slabs.
- Idle ages counted ticks. Ticks became cheaper and so more frequent, and pages went sooner. Ages are milliseconds now: 60,000 while the pool can grow, else 500, and 130 rather than refusing a load. This one was found by measuring; no test covers it.

**Loops that are left in a tick, and why.** The page size classes (7). The slabs (about 200). Loads under way: queued, being read, ready, uploading; pages whose place is not free yet. A walk over all pages, parts or groups
happens only when the view mode changes what branches are drawn, on a full reset, and in checks that are off by default (`ORGCLOD_STREAMING_VALIDATE`, `ORGCLOD_PAGE_SLAB_VALIDATE=2`, `ORGCLOD_PAGE_POOL_USE`).

**What stage 7 must know**

- Delete `WriteOldTables` with what it calls (`WriteCLodPageMap`, `SetGroupResidentBit`), `GroupPageMap` and the bitset. The random test compares old and new until then (`LookAtTables`).
- A group without pages has no entry, so its old bit is never cleared. Links to one test pages of the parts behind it.
- Read pages with `CLodFindPage` only. The slot, the owner, the entry and the length are all needed: older frames can hold a stale row.
- The word of entry 0 stays 0; the root's address is in `RootPages`. The other pages of the root's own set do have words.
- `Regression_pclod_directory` reads directories in a shader while they are written in place. Extend it before traversal reads them.

**What step 10 (idle pages) must know**

- The idle lists are per size class, oldest first, so a policy takes from the front and walks nothing. `kStaleMs`, `kColdMs` and `kWarmMs` in `CLodPageStreamer.cpp` are the whole policy.
- `CLodPageStreamer` evicts only when a load misses a page. Letting pages go without need is one more caller of `EvictIdle`, with a budget.
- The GPU's age limit is `CLOD_USE_EPOCH_FRAMES`. A longer stretch makes it report later; the CPU's clock then starts at the report.
- Evicting a page also evicts what waits for it.

**What step 11 (moving pages) must know**

- A page's place is its directory word and, for a root page, its `RootPages` word. `MoveSlabs` lists the pages of a slab that leaves; today they are evicted and read again.
- CLAS hold the address that hits decode, so a moved page's CLAS is built again. Avoiding that needs hits that carry a page name.
- The old place is free when the batch with the new word has **arrived** and the frames before it are done (`Retire`).

#### Stage 7a results

**Done (2026-12-30).** Pure-compute culling (objects, nodes, leaves, clusters, phase 2; raster, voxels, rays, shadows) reads the hierarchy, links and runs from the pages.
The old walk over the tables is still built, for comparison. Everything after culling, the work graph and the ray tracing scene still use the tables: stage 7b.

**How it walks.** `clodPageWalk.hlsli` has the decisions, `clodPartPages.hlsli` finds the pages.

- **A part is entered once,** by number and root slot. That checks the owner and gives the *name of its directory* (root page and place in it), good for one frame. After that, whether a page is in is one load.
- **Another part is reached by a row in front of the directory** (`CLodPartReference`: number and root slot), which the CPU writes when it loads the root page. Files name the row. Pages are never patched,
  so a part gets its number and root slot when it is first named (a *stand-in*), and keeps them when it is loaded.
- **One rule:** clusters hide, and what they refine into draws, when their link is wanted and all its targets are in. Leaf, portal and cluster read the same link.
- **A part that is not in has no hierarchy.** Its portal stays shut, its stand-in draws, and the portal asks for the part. "Request only" is gone, and "replay source" too: phase 2 is all replay.
- **The record's flags** are bounds tested, raster is done, rays are done. "Allow refine" went as well, since nothing cleared it any more. The names of a node (29 bits) and of an instance (30) fill the rest.

**Schema 89** (one bump, one preprocess, for 7a and 7b):

- Nodes have flags (`CLOD_PAGE_NODE_FLAG_*`), the group's level, and links to what refines them and to the member set. "Traced" says that a CLAS can be built; runs have it too. `CLodEval validate` checks it against the clusters.
- Portals name what stands for them in each branch. Instances are behind the nodes, on 64 bytes. The root page has the reference rows, then the directory, on 64 bytes.
- **Hierarchy pages on the way to a portal are in the base.** Found in Skyrim as holes: clusters hide behind a portal's part, which waits for no page of the part that the portal is in, so the way to the portal
  has to be there always. 254 of 37,274 parts had it wrong. It costs 10 MiB of base (1,529 to 1,539 over all parts). The validator has the rule.

**`CLod::RootPages` has its full size from the start** (131,072 words, 512 KiB). It is written in place, and a table that grows is replaced: writes to the old one were lost.

**The comparison** (`ORGCLOD_WALK=compare`) runs both walks on the same frame and compares the lists by an order-free hash of part, page, run, cluster, transform and material. `split` runs the walk over pages twice,
the second time with rays and raster apart from the top, which tests "raster is done" and "rays are done". One launch each; "same" is no difference in any run:

| | Runs | Result |
|---|---:|---|
| Branch assembly, moving: hardware, software, voxels, voxel shadows | 1,560 | same |
| Branch assembly, unified, compared and split | 4,440 | same |
| Branch assembly, path traced | 18,600 | same |
| Skyrim, raster and separate ray pass | 3,120 | same once streaming rests, in motion too |
| Skyrim, raster, shadow maps | 3,240 | same once streaming rests, shadow lists too |
| Skyrim, unified, compared | 3,000 | same once streaming rests |
| Skyrim, unified, split | 3,000 | same from the first frame |
| Skyrim, path traced | 2,880 | same once streaming rests |
| Control: the pages' threshold moved by 1% | 1,800 | 1,507 differ |

**While pages arrive the two walks differ, and that is right.** On an orbit the first round differs in a few clusters a frame, the later rounds in none. The tables are published a little after the pages.
They also open a portal only after its part was *asked for* and attached, while a page sees a part as soon as a host has loaded it for itself.

**Cost.** Both walks in one launch, in turns of 64 frames, median of about 750 frames each, Skyrim's saved view, ms:

| | Pages | Tables | |
|---|---:|---:|---:|
| Raster, pass 1 | 0.634 | 0.632 | +0.3% |
| of it: nodes / leaves / clusters | 0.169 / 0.101 / 0.138 | 0.160 / 0.111 / 0.140 | |
| Raster, pass 2 | 0.272 | 0.279 | -2.7% |
| Separate ray pass | 0.648 | 0.699 | -7.3% |

At another place, one launch: +0.0%, -2.5%, -13.3%. **In a sampling session pass 1 is slower: 0.91 against 0.87 ms, +4%,** in two launches a side and within one launch too; pass 2 is 2% and the ray pass 12% faster there, and
the three together 3% faster. The same view costs 1.4 times as much in such a session. Why is not known: stages can't be timed there, because it turns kept recordings off.

**Streaming is as before.** Quick moves runs, two launches a walk: the same reads, jumps settle in 0.1 to 0.9 s with either. A full run evicted 619 MiB in the flight and read 473 again, against 344 and 180 with the tables and
418 and 249 before the stage, one launch each. That follows from when the 60 s of the idle rule run out: with an idle age of 8 s, so that both walks are under the same pressure, it is 1,182 and 823 against 1,198 and 811.

**Traps in measuring**

- **A sampling session stops streaming feedback once the view has settled,** so a camera that moves afterwards never loads anything. Send `renderer.deterministic {"enabled": false}` first, as `clod_parts_moves.py` does.
- Stages are timed in kept recordings only: `BASICRENDERER_GPU_TIMELINE_PATH` in a plain scene run, not in a sampling session.
- Editing the encoder makes the deployed caches stale (converter fingerprint).

**What stage 7b must know**

- Set `CLOD_PAGE_WALK` to 1 everywhere and delete the other side. With it go `ORGCLOD_WALK`, `CLodWalkComparison.*`, `clodWalkCompare.*`, `comparedReplay`, `CLOD_WG_FLAG_NO_COARSE_CUT`, `CLOD_WG_FLAG_SPLIT_RAYS_AND_RASTER`,
  and `clodWalkCompare` in `CLodPartAccessAudit.cmake`.
- The published traversal depth still comes from the tables' registration.
- The page walk writes 0 as a visible cluster's group. Only `clodSourceGroupValidation.hlsli` (debug) read it. The voxel root counters of the telemetry are not counted in the page walk.
- A forced level draws the leaves whose stored `level` is that one. A leaf that is not in no longer asks for what it refines into; the clusters or portals in front of it ask for its page.
- Requests carry the error over distance of what is wanted. Whatever is asked for while it is missing counts as used while it is in, pages that are only passed through (hierarchy) included. Until 2026-12-30 those were not marked, and went when culling drew nothing behind them ([clod-memory.md](clod-memory.md), "Pages that were asked for and not kept").
- A part that a host loaded for itself counts as in for the portals of others, but nothing holds it there. If the host drops it, its pages go, the portals shut and ask, and the store loads it: a short step back in detail.
  Holding named parts belongs to stage 8's handles.
- Links have at most `CLOD_LINK_MAX_TARGETS` targets, which bounds the shader's loop. The most in Skyrim is 9.

#### Stage 7b results

**Done (2026-12-30).** Nothing reads or publishes the global geometry tables any more, and they are gone: groups, segments, nodes, node skinning, part instances, assembly transforms and remaps, link targets, the page map and
the residency bitset, with their publication in the host and the old walk. 5,000 lines went, 650 came. Work graphs, the ray tracing scene build, the CLAS cache, materials, tools and picks read the pages.
What stays global: templates, a row for each part (`CLodMeshMetadata`, now 64 bytes instead of 144), root page addresses, and the frame's constants.

**How it works now**

- **A root's parts are numbers from the start.** When a root names a part, the part gets its row and its root slot (a *stand-in*), and the root's references hold both. When the part is loaded it takes them over, so nothing
  is written again: no portal, no link, no row of the root. `LinkPortalParts` does it once, at registration. `AttachParts` and its queue are gone.
- **Streaming hears `PartActivated` and `PartDeactivated`** with a part number, in place of group ranges. Groups are only counted.
- **Work graphs walk the pages** with the compute path's own functions (`clodPageWalk.hlsli`), so there is one set of decisions.
- **A visible cluster has no group number.** The page's group record has it. Diagnostics find a cluster's part and group from its page through `CLodClusterPlaces`, a list on the CPU of whose each page is. It can be some frames
  newer than the drawn frame.
- **The used-pages pass marks pages from the clusters' own addresses.**
- **A geometry cut waits for nothing** but its buffers. The gate that held it until a residency bitset was large enough has no purpose now.

**Two small changes in behaviour**

- A root's *early pages* (read before a view asks) are only those that portals into meshes embedded in the root need. Pages of other parts are no longer among them; those parts ask for their own base once they are loaded.
- The published traversal depth is not raised when a part arrives by name. It was not before either.

**Results**, against stage 7a:

| | Stage 7a | Stage 7b |
|---|---:|---:|
| Raster pass 1, plain run, ms | 0.648, 0.653 | 0.651, 0.645, 0.644, 0.641 |
| Raster pass 2 | 0.267, 0.268 | 0.265, 0.266, 0.270, 0.264 |
| Separate ray pass | 0.861, 0.859 | 0.859, 0.845, 0.839, 0.840 |
| Used-pages pass | 0.014 | 0.007 |
| Raster load, s (one launch) | 14.1 | 10.4 |
| Device memory after the moves, raster / path traced, MiB (one launch) | 6,920 / 6,573 | 6,618 / 6,251 |
| of it persistent buffers | 1,038 / 897 | 818 / 781 |
| Settling after the four jumps, raster, s | | 0.33, 0.53, 0.37, 0.25 |

- The passes cost the same. Each number is one launch (median of 1,500 frames, Skyrim's saved view), with 7a built and deployed again on the same day. **The ray pass's 0.648 ms in 7a's table is not comparable:** 7a's own build costs 0.86 now.
  Why is not known, so compare only runs of one day.
- The tables held between 116 and 220 MiB, old versions included. That is the difference in persistent buffers, not a count of the tables.
- The moves in raster, path tracing and raster with a pool of 768 MiB give 7a's pictures: no different tiles, no holes, detail within 0.4%. The small pool settles in 1.3 to 1.6 s.
- The demo's stress in raster and path traced has no residency violations. Its work graph draws the same depth and identity as compute with software raster off.
- Load times and memory are one launch each, so read them as "no worse".

**What the next stages must know**

- **Shaders reach the pool only through** `clodPartAccess.hlsli` and `clodPartPages.hlsli`; `CLodPartAccessAudit` holds them to it. A pass that reads pages must declare the pool's slabs. The transform tables used to be declared
  where slabs were not, so every pass that lost such a line was checked.
- **`BuiltinResources.h` is generated.** Change `generators/templates/BuiltinResources.h.json`, not the header: the next build that runs the generator undoes an edit by hand. The reader step had one such edit (`StreamingUsedPageBits`).
- **The first launch after a shader edit is not a comparison.** It compiled 233 shaders, and the terrain was drawn in plain white for the first minute, which `compare` reports as 80% different tiles. Warm first, with a quick moves run for each view.
- `GetCLodRayTracingRun` (micromap files) still needs the store's CPU copy of groups and segments. The pages have the same, so stage 8 can drop the copy.
- A part's CPU state is found by number in an array of `kMaxCLodParts` atomic pointers. The group range index is gone.

**Kept on purpose**

- `lodLevelRoots`, `CLodMeshAsset::RootNodeIndex()`, `LodNodeRanges()`, `CoarsestLodRootNodeIndex()` and `ClusterLODAssemblyInstanceSpec::rootNode`: `Mesh.h` and the USD importer name them, and those files are in the converter fingerprints.
  Rename or remove them together with the next change that rebuilds payloads anyway.
  *Schema 91 (2026-12-31) removed `lodLevelRoots` and what read it: a part has one tree over all its levels (`culling-optimization-experiments.md`).*
- `CLodForceTraversalDepthRoot*`, and the positions of the telemetry counters. The counters `rasterMeshShaderSourceGroupMismatch`, `WG_COUNTER_VOXEL_OBJECT_*` and `VOXEL_ROOT_*` are not counted by anything now.

#### Stage 8a results

The host's side of root handles, built without a GPU beside stage 7. SARP's `docs/static_streaming.md`, "Who Keeps a Mesh", describes how it works;
this section has the inventory, the choices and what CLod must offer. Dropping is off by default (`StaticImportSettings::letGoOfUnusedRoots`).

**Who held what, before**

| Held | Added by | Dropped now |
|---|---|---|
| `templateRefs` entry (mesh, material) | `DrainTemplateRefs` | When the root is let go |
| Template artifact, its completion, source and version | `EnqueueRequest`, the template build | The same |
| Raster buckets, material usages, palette displacement row | `DrainTemplateRequests` | `ReleaseTemplates`, after the frames (below) |
| Palette rows (`m_materialPaletteRows`), shared by content | `AddStaticMeshTemplatesBulk` | Counted per template; with the last one |
| `m_windTypeSkeletons`, its skinning instance | The same | Counted per template; with the last one |
| Template's displacement bound, `BrMeshStreams` entry | The same | `ReleaseStaticMeshTemplates` |
| Cached variant binding (meshes, materials) | The variant build | Held weakly; its groups hold it |
| Variant artifact | `ScheduleGroups` | When none of the variant's groups is pending |
| `ImportedAssetLibrary::_entries`, `MergedMeshAssetSource::_meshes`, `AssetBridge` records | The asset's load | `ReleaseAsset`, after the grace period |
| CLod template row, mesh activation, `AddActiveMeshlets` | `AddStaticMeshTemplatesBulk` | **Not yet: needs CLod, below** |
| `AssetBridge`'s material, texture and override payload caches | Material and texture loads | **Never.** Not part of this stage: they are shared across assets and need counts of their own |
| The mesh's own mesh record row (`Mesh::GetPerMeshBufferView`), which a template with one material names | `MeshManager::AddMesh` | **Not yet: needs CLod, below.** It is never given back, so never too early |
| Skinned assets in `ImportedAssetLibrary` | The asset's load | Never: `SkinnedPartsCallback` promises them for the library's life |
| `m_voxelRowsByPart` | Palettes whose part is not attached yet | When the part attaches, as before. An entry may name a material row that was freed since; stage 8 should drop it with the root |

Sections 2.5 and 2.6 of the stream-out plan were right except that dynamic objects and grass hold templates or parts too.

**When a row may be used again**

The grace period is not a wait for frames. When a root loses its last user, its objects have left the draw set's authoring state
(`ProcessStaticRetirementCommitForWorker` drops the handles after the removal is published), but frames in flight, and frames begun with an older
publication, still draw them. All of the template's rows therefore wait in the renderer's `SceneRetirementQueue`, the mechanism that dynamic objects
use: `LetGoOfTemplate` gives it the template (`StaticGeometryRequestService::RetireAfterFrames`), `Renderer::ReleaseRetiredSceneResources` lets it go
when the published draw set covers the removal and the retirement clock has passed `SupersededSafeAt`, and only then `ReleaseTemplates` runs.

| Row | Given back by | Used again | Named by | Wait |
|---|---|---|---|---|
| Raster bucket | `MaterialManager::ReleaseRasterBucket` (`MaterialManager.cpp:3339`) | At once with the last count | Mesh and palette records | The queue |
| Material usage, slot | `DecrementMaterialUsageCount`, `ReleaseRetiredMaterialSlot` (`MaterialManager.cpp:2337`) | After its retirement on the acceptance domain, not after frames | Mesh and palette records | The queue |
| Palette displacement row | `ReleasePaletteDisplacementRow` | As a material slot | The palette's last record | The queue |
| Palette rows | `MeshManager::ReleaseMaterialPaletteRows` | At once (`DynamicBuffer::Deallocate`) | The CLod template row | The queue |
| Wind skeleton, its skinning instance | `SkeletonManager::ReleaseSkinningInstance` | At once | The CLod template row | The queue |
| Template displacement bound, `BrMeshStreams` entry | `ReleaseStaticMeshTemplates` | Never today: keyed by the CLod row, which is kept | The program table | The queue, for when CLod reuses rows |

These owners waited correctly already and are unchanged: a dynamic object's material use and override row
(`SceneRenderableResidencyService::HoldMaterialUse`), a pose's skinning instance (`PoseInstanceRegistrationService.cpp:22`), and the draw records and
transforms (`RemoveObjectsBulkOptions::deferBufferRangeRetirement`). A template whose registration failed gives its rows back at once: nothing drew it.

**Choices**

- **Two kinds of root**: a template, whose record `MeshManager` makes, and an asset variant, whose record the coordinator makes. An asset is dropped 10 s
  after its last group, and so are its templates, because one asset gives several templates and materials decide which.
- **A count, not an adapter over the activation.** A handle counts in its `RootRecord`. The activation in `MeshManager` stays one per registered template,
  because CLod can not take it back yet. That is the one place to connect.
- **The coordinator drains the queues.** It alone changes `templateRefs`, so a returning group and the letting go can not cross.
- **Higher artifact revisions** after a release, because the state graph may answer the same revision with the archived payload.
- **What a template took is kept with it** (`StaticMeshTemplateRef::materialUse`). The raster flags used to be computed again at the release, and a
  material's flags may have changed by then.
- **The render thread only hands over.** The rows are given back on the template publication lane, which takes the CLod authoring lock anyway.

**Found by reading the letting go again and by the test** (2026-12-30), all fixed; each only with the option on, except the last two

- A refused asset with a grace period of 0 was tried again without end. It now waits at least a second (`UnusedRoots::NoteRefused`).
- A packet that required a released variant version failed and took its other groups with it. They are queued again.
- A template that was registered twice under one key gave nothing back for the first registration.
- A template build of an earlier request could take the source and the admission of the next one.
- A variant build that outlived its groups could replace the suspension of the next build, or load the asset again.
- A voxel grass cell held none of its templates between two attempts: with a short grace period it might never have been complete.
- `SceneRetirementQueue::TakeReady` got the draw set's sequence before it took the new releases. A release that came in between, right after its
  object's removal, was stamped with a sequence that the published draw set may have covered already, and could run while frames still drew the
  object. Found by the model of frames. Dynamic objects and pose instances, whose handles drop on any thread, had this too, with any setting.
- A host group (object LOD) that went stale before its publication left its objects in the draw set for good, with any setting; its roots went at once. It is
  now retired like one that went stale just after.

**What the host needs from CLod**

1. Per registered template row: take a root handle at registration (as `ActivateMesh` does now) and release it from any thread or under the authoring lock.
   `MeshManager::ReleaseStaticMeshTemplates` calls it. The release unpins the base and frees the row once the frames and readbacks that could name it are done.
2. The release undoes `AddActiveMeshlets`. The host knows the count (`Mesh::GetCLodMeshletCount`), so CLod should keep it with the row.
3. Whether the base of a new root is resident. Registration can then stay `pendingResources` until it is, and the existing retry makes the admission wait.
4. A mesh can be forgotten: after the release of its last row nothing in CLod holds the `Mesh` or its asset, and registering the same mesh again works like
   the first time.
5. Row numbers may be used again only when no frame in flight names them. The host calls the release after the frames, and drops its own rows by
   template row number in the same call.
6. Forgetting a mesh (4) is also when the host can give back the mesh's own record row (`MeshManager::RemoveMesh`): `AddMesh` refuses a mesh whose
   CLod asset is still registered, so the row can not go before that.

**What CLod must change** (from today's code, ORG-ClusterLOD `8c535e0`; the brief for the next step). Files without a folder are in
`src/Runtime/VirtualGeometry/`; the store is `GeometryStorage/CLodGeometryStore.cpp` and `CLodGeometryStoreParts.cpp`. "Part number" is `clodMeshMetadataIndex`.

1. *A handle per template row.* `CreateStaticTemplates` raises `activeInstanceCount`, sets `basePinned`, raises `portalActivations` through `ActivatePortalParts` and
   writes `m_clodStreamingStateByTemplate`, and nothing undoes it. Add `ReleaseStaticTemplates(rows)` that does what `UntrackInstance` does and frees the rows of
   `m_meshTemplates`. `AddDataRange` makes one block of a batch, and `DynamicBuffer::DeallocateRange` (ORGModuleServices) returns without a word for a range that is not a whole block: add the rows one by one, or let it split a block (`Deallocate`
   takes a view; `ReleaseTemplateRow` is for dynamic instances). `UntrackInstance` and `DeactivatePortalParts` clear `basePinned` only when nothing at all is active: a part that
   is drawn itself and also entered through portals keeps its base after its own last template went. Count templates and portals apart.
2. *Meshlets.* `AddActiveMeshlets` changes `m_activeMeshletCount` for whoever calls. Keep the count in `CLodStreamingInstanceState` (its `groupCount` is never set and can go),
   add it in `CreateStaticTemplates` and `TrackInstance`, take it off with the row, and drop the public function. The host calls it at three places in `MeshManager.cpp`.
3. *Is the base resident.* Only `CLodPageStreamer` knows it (`KeepBase`, `IsPublished`), on the streaming worker. `PublishSlot` reports pages through
   `CLodStreamingSystem::ReportPages`; let the streamer count the missing base pages of a part and tell the store when the count reaches 0, in an atomic beside `m_partStates`.
   Note that a part is only entered in the streamer after its `PartActivated`, so a registration must activate it first and be asked again later:
   `CLodTemplateRegistration::pendingResources` today means that nothing was registered, and `MeshManager::AddStaticMeshTemplatesBulk` gives everything back for it. It needs a third answer.
4. *Forgetting a mesh.* Nothing erases from `m_registeredMeshes`, `m_statesByEntry`, `m_portalParts`, `m_partsByStandIn` or `m_partStates`. `CLodSharedStreamingState::ownedMeshMetadataView` and
   `ownedRootPageView` are never given to `Deallocate`. Forgetting is allowed when `activeInstanceCount` is 0, no registered root lists the part in `portalParts` or `references`, and no
   `PortalPart` has it as `state`. `portalParts` are strong pointers from root to part, so a root must drop them first, and `waitingRoots` with it. A part that was `adopted`
   is listed under two asset ids. In the streamer `RemovePart` already evicts and waits for reads (`Leave`, `FinishLeaving`); `m_standIns` keeps an entry for each number for good.
   Also by mesh or number: `g_clodMeshSources` (`CLodTelemetry.h`) and `PageOwners`, which `PublishSlot` empties.
   `RecomputeCLodActiveMaxTraversalDepth` visits all registered meshes at each part that goes: with releases in bulk that is a loop over all parts, so call it once a batch, or count depths.
5. *Reuse of numbers.* The host waits for the frames of the **draws**. A part number is also named by what outlives a frame, so it needs its own wait:
   the root page's references of roots that are still loaded (rule 4 excludes them); page requests on their way back (`CLodDecodedRequest`, `CLodStreamingSystem::ProcessReadbacks`), which would
   load pages of the new part, harmless but wrong; reads in flight (`CLodDiskStreamingPipeline::Queue` holds the source, `Part::reading` the streamer's side; `AddPart` handles a number that
   is still leaving through `next`); micromaps (`OmmKey::partPlusOne` with group, content stamp and identity in `m_ommKnown` and the table: the same content gives the same key, other content another stamp);
   shadow dependencies (`m_virtualShadowDependencyBuckets`, by page name). The simplest rule: free the number when the streamer has finished leaving, plus `quietTicks`, told by an event back to the store.
   The root page slot (`m_clodRootPages`) goes with it, after its word was written 0 and that batch arrived.
6. *The mesh's own row.* With 4 in place `MeshManager::RemoveMesh` can run in `ReleaseStaticMeshTemplates` for the last template of a mesh, and the check `IsMeshRegistered` in `MeshManager::AddMesh` then passes.
   `MeshManager::ReleaseStaticMeshTemplates` is the one call that all of this hangs on: it runs under `AuthoringMutex()`, after the frames.

**In the game** (2026-12-30, merged with stage 7b; SaveLab)

- **Option off**, scene script, radius 100: the compared counts equal the build before the merge. Load 5,395 ms before, 5,323 and 4,306 after; frame 11.06 ms in all
  (capped by the display); coordinator tick, median, 48 before and 52 us after. Moves runs in raster and path tracing: no odd tiles against stage 7b.
- **Option on**: `scripts/clod_parts_flight.py` flies 10 cells away and back twice in one launch, static radius 5, and checks counts, pending work, holes, log and waiting cells.
  Raster with grass and a grace period of 2 s and of 0, path traced with 2 s. All pass: nothing missing, nothing pending, no residency violation, no GPU error.
  Against the option off, all with grass at rest: 0.00 % odd tiles at each return and away, detail within 0.4 %. Pictures looked at in full size.
- **What it lets go of**: 762 templates and 574 assets in two laps (774 templates without grace). 1,772 templates are left at home and 1,809 away on both laps.
- **It saves no memory that can be measured yet.** CLod and the caches named above still hold what was let go of. MiB, raster, grass at rest:

| | home | away 1 | home 1 | away 2 | home 2 |
|---|---|---|---|---|---|
| Host private, off | 11,257 | 11,698 | 11,972 | 11,751 | 12,044 |
| Host private, on, 2 s | 11,332 | 11,814 | 12,162 | 11,944 | 12,225 |
| Device, off | 4,365 | 4,585 | 4,617 | 4,585 | 4,633 |
| Device, on, 2 s | 4,317 | 4,569 | 4,677 | 4,645 | 4,693 |
| CLod, off | 402 | 528 | 528 | 523 | 527 |
| CLod, on, 2 s | 402 | 527 | 583 | 550 | 608 |

  From the first return to the second, private memory grows by 63 MiB with it on and by 72 with it off. CLod grows by 25, for the second set of rows and bases. So the option
  stays off until CLod can release a root.
- **Found on the way**, both older than this stage or its test only: grass waited for ever where no static used its normal texture (`docs/open-defects.md` of SARP; fixed), and
  `Regression_life_2` did too little work on a busy machine to pass its own minimum (it now runs on until it has).
- **Not checked live:** a hitch or a paused renderer while rows wait, dynamic objects that share a let-go template, voxel grass, and a run longer than two laps.

**Checked**

- `Regression_life_2_StaticRootsAreLetGo`: six threads admit, retire, return and shut down at random against a plain count of users, with a grace
  period of 200 us and of 0. Beside them a model of the renderer: a published draw set, three frames in flight, hitches, stretches without a
  publication, and rows that are used again at once when they come back through the real `SceneRetirementQueue`. No row may change hands while a frame
  names it. Deliberate breaks of the four headers are each noticed: nine of the counting, and rows given back at once, without the frames, without
  the publication, with the sequence read too early, and a refused root without a wait.
- `Regression_rev_3_released_asset_is_loaded_again`: `ImportedAssetLibrary` keeps an asset that is held or loading, forgets it otherwise, and loads it again.
- **Not checked by a test:** the coordinator, `MeshManager` and `AssetBridge` letting go for real. They need a device or game data; "In the game" above ran them. The packets that are queued again, the grass hold and the stale host group were only read. Nothing measured says that the default is
  unchanged either; new with it off are the counting, a log line, shared pointers to assets, the grass hold, and the last two fixes above.

**Review** (2026-12-30), without a GPU. What differs with the option off, besides the list above, all by reading:

- A registration that CLod refuses (also `pendingResources`, when the template table must grow during the load) gives back its palette rows, wind type and
  palette displacement row. Before, only its raster buckets. The retry takes them again. This released and destroyed wind skeletons on the
  publication lane while the render thread used them; fixed with a lock in `SkeletonManager` (`Regression_life_3_SkeletonManagerThreads`).
- `ImportedAssetLibrary::TryPublish` answers Loading for an entry that is gone, where it threw. The recipe's variant binding cache keeps the last binding, not the
  first. A group that was scheduled again in another packet is no longer cleared by the old packet's result.
- The coordinator wakes once more, 10 s after something became unused. `variantStates` keeps an entry for every variant ever seen.

Left as they are: `ReleaseMaterialPaletteRows` can not tell row 0 from no row if an allocation ever failed; `StaticImportStreamingPump.cpp` uses
`sceneIngestionServices.meshes` without the null check that the coordinator has; `AcquireSkinningInstance` uses an allocation without a check when the fixed
palettes are full (older than this stage).

**Live checks**, done except where "In the game" says otherwise

1. Option off, before and after: `GetBenchmarkSnapshot` counts equal, load time and frame time within noise. The log may say
   "templates and ... assets were unused", never "they are let go".
2. Option off, fly away 10 cells and back: the unused counts follow the cells that left.
3. `SARP_STATIC_STREAM_LET_GO_OF_UNUSED_MESHES=1` and `SARP_STATIC_STREAM_UNUSED_MESH_GRACE_MS=2000`, the same flight, twice: the log says "MeshManager: released", nothing is
   missing on return, the final image equals the one without the option, no group stays pending, memory does not grow from the second return on but for CLod's rows.
4. The same with grass on, and with validation on, for rows that are freed too early.
5. The same with a grace period of 0: slower on return, nothing else different, and no material that flickers or belongs to another object.

#### Stage 8b results

CLod lets go of roots. With `StaticImportSettings::letGoOfUnusedRoots` on, a mesh costs nothing once its last template went: its base, its pages, its
rows, CLod's records of it and the host's mesh row all go, and it can come back like a new one. Built without a GPU beside the culling work. The option
stays off by default. "In the game" below has the live results.

**What was built**, by the points above

1. *Counts apart.* A state counts the templates that draw it (`templates`) and the portals of drawn roots that lead to it (`portalUses`). Only
   the first brings its base in; it then stays until nothing uses the mesh (`keepsBase`). `PublishUses` tells the streamer when either changes. The meshlet count is kept with the row and goes with it.
2. *Rows.* `CLodGeometryStore::ReleaseStaticTemplates` frees the template rows one by one, so a batch need not go as one.
3. *Forgetting.* `ForgetMesh` gives up the host's claim. `UnregisterUnused` then drops the state when nothing else has it: no template, no portal
   in use, no root that opens it (`openingRoots`), no `PortalPart` that names it (`namedParts`). Its root link goes too, and with it the parts that only
   this root named. A release costs what the mesh holds.
4. *Numbers.* A part number goes through the streamer: `PartForgotten`, eviction, the wait for reads, then the queue in which the streamer's
   pages already wait for their frames, then `SetCLodPartGone`. Free numbers are used oldest first.
5. *The host's row.* `MeshManager::ReleaseStaticMeshTemplates` forgets each mesh whose last template went and gives its row back. `AddMesh` applies
   the kept hierarchy again, so the same `Mesh` can be added anew.
6. *The base before the draw.* `IsTemplateReady` is the third answer: the template is registered, and not ready. Only the option asks for it.
   `docs/static_streaming.md` of SARP has the host's wait and its end after 5 s. The registration is not held back itself: the part must be active
   for its base to load.

**Who names a part, and why it is finished before the number is used again**

| Names it | Finished because |
|---|---|
| Draws in frames under way | The host releases rows only after the frames (`SceneRetirementQueue`). A part behind a portal is reached only by drawing its root, which went the same way |
| The root page references of a loaded root | The root counts in `openingRoots` until it is forgotten itself |
| The word in `CLod::RootPages` | Written 0 first. The number waits until that upload has arrived and the frames submitted until then, and one more, have finished |
| Page requests on their way back | Nothing waits for them. One that comes after the number is used again loads a page of the new part, or names no page at all |
| Reads under way | The streamer keeps the part until none is left (`Leave`, `FinishLeaving`). The read holds its file itself |
| Pages waiting to be used again | In the same queue, before the number |
| `PageOwners` | Taken back when the page is unpublished, while the state is still there |
| Events from the store to the streamer | They keep their order. None names the number between `PartForgotten` and `SetCLodPartGone` |
| The streamer's stand-ins | Erased by `ForgetPart` |
| Shadow map dependencies | The streaming system drops the part's buckets with `PartForgotten` |
| Micromaps | Their key has the content's stamp and identity beside the number (`OmmKey`). A build that lags has another key than the new part's, or the same content |
| CLAS and BLAS caches | They go by page address and its stamp, not by number |
| `MeshMetadata` row | Read only by those above |

A cluster page also names its owner, and the shaders compare it.

**Tests.** `clod_parts_by_name life` and `lifemissing` run the real store and the real streamer against a model of the GPU, at random: roots that share parts through
portals, registered, drawn, released and returned; frames in flight that read the root words and the pages; page requests that come late; reads in flight; missing parts;
resets in between. Checked all along: every page a frame reaches belongs to the part it meant, a template that is ready shows no hole, and each template that waits
is ready in the end. After the last release nothing is left: no page, row, number or record.

Faults were planted one at a time, 200 cases a mode each. Noticed: a number given back at once; its root word not cleared; a stand-in kept; `openingRoots` not counted
down; a part forgotten although a portal part names it; a base told of before its upload has arrived; an activation that stays the same; `openingRoots` ignored when forgetting (rare: 2 cases of 400).

**The wait for frames** (added after this stage). Pages and numbers waited for ten ticks of the service, which can pass within one frame. They now wait for the frames
(`CLodFrameProgress`; `docs/open-defects.md` of SARP says what was found). In the model, ticks and frames go at rates of their own: up to 16 ticks at once, frames that take long,
none for a while. A frame holds the addresses it read until it is over. No such page may be given out again or lose its memory, and no number may go before the frames are over that
were begun when its word was cleared. The old rule fails in the third case. Also noticed: no wait for a page, or for a number (only with missing parts: elsewhere its pages stand
before it in the same queue); the frame that is being recorded not counted. Without faults 400 cases pass.

Without faults no case failed: 600 with the step for the base, 800 before it. Under ASan 150 more ran clean (a Clang tree with `-fsanitize=address`, without annotations of the standard containers). A case ends with a fresh pool, but no case fills the pool (256 MiB is its smallest limit); full pools are
tested on the streamer alone (`pclod_streaming`). `all` builds, the audits pass, and of the 681 tests without the label GPU all pass that this stage can reach. Those that do not:
eight that `all` does not build, `MaterialsCompileTool`, `LensCoreTests` (this tree was checked out with CRLF, which changes the hash of the lens file), and four tests of material shaders that ran on the software device for too long.
`Regression_clodrt_F3` failed there without this stage too; the main line had mended it already.

**Review (2026-12-30), by reading and CPU tests.** Fixed, each with a test that failed before:

- A mesh whose last template went while a portal in view still opened it lost its base, and the view had a hole if that portal has no stand-in. This also
  came with the option off, through the last dynamic instance.
- Page requests of a mesh were ignored for good when a load by name under its number had failed before (`CLodPageStreamer::IsUnloadable`). Older than this stage.
- `FrameClock` missed a count of the graph host that came before the frame was noted, and frames that submitted nothing: they stayed unfinished until a later count.
- Rows of material instances were freed by the old clock, which runs ahead of the frames (`BrModulePublicationService`). They follow `FrameClock` now.

**Left**

- A request for micromaps that comes back late looks its number up without a check of the stamp, so it can store micromaps of the new part under the old one's key. They are only
  used if the old content gets that same number again. Read in the code, not seen.
- A mesh whose template registration fails for good is not forgotten.
- *Material usage batches* stay in the state graph for good, one address each (about 360 a lap of 40 cells with the option on, a few hundred bytes to some KiB each by
  the look of the types; not measured in bytes). `StaticImportRuntime.cpp`, `ArtifactKind::MaterialUsageBatch`.
- *One pool.* Kept pages still have the fourth buffer with slabs of 4 MiB and no limit (`PagePool::Role::Pinned`). Taking it out is small in the pool, and shaders do not
  tell the two apart. What it needs first: a kept page can not be evicted, so it can hold a slab that wants to change class or to go (`MoveSlabTo`). The pool must
  then move kept pages, or keep them together by some other means; a page whose part becomes kept or unkept must no longer be read again; and the limit of 2,304 MiB must
  make room for bases. That is a change of the pool's policy with live measurements, not a removal, so it was not done here.
- *Meshes with dynamic instances* stay registered when their last static template goes, until the process ends. The last dynamic instance does not forget the mesh.
- `g_clodMeshSources` and `m_voxelRowsByPart` keep small entries for parts that never load.
- *The caches of `AssetBridge`* keep materials, textures and override payloads for good. `SARP_LOG_ASSET_MEMORY=1` says what they hold; the numbers are below.
- Without a running streaming system no number comes back, because nobody answers `PartForgotten`.

**In the game (2026-12-30).** Skyrim, static radius 5, grass on, raster unless noted. Validations and DRED on, but for the times. Single runs.

*Memory over three laps of 40 cells* (MiB, at home after lap 1, 2, 3; pages and device after lap 3):

| | Host private | Streaming pages mapped | Bases mapped / in use | Device |
|---|---|---|---|---|
| Option off, before the leak was fixed (no TBB allocator) | 11,430 / 11,478 / 11,520 | | 232 / | |
| Option on, before (no TBB allocator) | 11,374 / 11,529 / 11,749 | | 196 / | |
| Option off | 11,054 / 11,001 / 10,999 | 800 | 232 / 208 | 5,015 |
| Option on | 10,950 / 10,924 / 10,904 | 672 | 180 / 153 | 4,655 |

So the option saves about 180 MiB of pages after long flights and about 100 MiB of host memory. Without the TBB allocator host memory is as flat (10,991 / 10,937 / 10,972 on, 11,001 / 10,952 / 11,017 off), but
no lower with the option, so do not count on those 100. The device's difference is larger than the pages' and contains textures and heaps that vary between runs.

*A short flight* (10.3 cells, two laps) hardly saves anything, since most meshes are still in use nearby: pages at home 2 are 513 MiB against 527, away 454 against 524. Host private was 130 MiB higher with the option
(10,884 against 10,756) and the device 36. It does not grow with the laps. Parts are the same at home 1 and home 2: 2,375 registered, 747 named, 2,769 numbers in use. Same with a grace period of 0, and path traced.

*The leak.* Each static transaction has an address of its own in the state graph, and nothing released any. Its groups' ownership records held the variant binding, and that held meshes and materials. So with the option on
one `Mesh` stayed for each released template, and host memory grew by 150 to 200 MiB a lap; it leaked with the option off too. The coordinator now counts what is published from each transaction (`StaticTransactionUses`) and releases the address
once nothing is, and no page build in flight may still read it. The record also drops the binding when its retirement is published. `Regression_life_2b_StaticTransactionsAreForgotten` fails without the release, and when the wait for page builds is taken out.

*Right.* No holes, nothing missing at any stop, no "drawn before their geometry is in", no violation, no GPU event. A mountain that comes back can show its coarsest geometry for less than a second.
**Cells can come back later** when flying fast: path traced, the front cells were still bare terrain at step 22 of the flight home in three of four returns with the option, and in none of two without; at step 28, at least 1.5 s on, they were in.
In raster the arrival varies on both sides. Few samples, so how much later is not known. Minimized for 8 s during the letting go, it went
on and nothing was freed early; a resize, which builds the graph again, loses no callback (`frameProgress` is read at each call, `SetRetiredCallback` is set once per graph host). Host private and device were 230 and 190 MiB higher at home 2 in that flight than without the disturbance; there is no such flight with the option off to compare with.

*Times.* Frames cost the same: 10.6 to 10.8 ms on average in flight on both sides. The first flight out has a few frames of 40 to 55 ms, also with the option off, so they come from loading. A jump home settles in 0.2 to 0.3 s instead of 0.1. In both launches with the option
the second jump read a last 2.5 MiB 11 s late; why is not known. Radius 100, option off: 4.6 and 4.8 s against 4.9 before, equal counts.

*What `AssetBridge` keeps* (option on, two laps of 40): textures 48.7 MiB in 864 entries, of which 31.2 MiB (110) belong to no material in use; records 1.5 MiB; override payloads nothing. About 3,000 materials, of which only 15 are held by the caches alone. This was read before the leak was fixed;
the leak held materials too, so more may be the caches' alone now. The caches do not grow with the laps. The 31 MiB would go with weak entries for textures, as nothing else names them.

*What one pool would still save:* the unused rest of the pinned slabs. That is 17 to 18 MiB of 740 at radius 100, 22 of 176 at radius 5, and 24 to 27 after long flights. Not worth moving kept pages for by itself.

*The streaming thread's long drains* in the small pool runs are the validation: `ORGCLOD_STREAMING_VALIDATE=1` walks all parts and pages in each tick (8,000 to 13,500 long drains a run; the log prints one line per 5 s and counts the others as suppressed). Without it a whole flight logs one or two lines.

**Loose ends closed; on by default in SARP (2026-12-30).** Skyrim, static radius 5, grass on, grace period 2 s, single launches unless noted.

- *The jump that read its last bytes 11 s late* is gone since ClusterLOD `6213f39` (missing use marks): seven jumps home of 40 cells in four launches with letting go, raster and path traced, read their last bytes after 0.42 to 0.93 s.
- *Returning cells* are published later with letting go: raster 186 to 218 ms after the camera's step that asks for them against 71 to 96 without, path traced 368 to 468 against 89 to 186. Assets and materials are there after about
  20 ms; then the cells wait for the bases of the new templates (read, upload, the GPU's fence), which takes a number of frames, so longer at the path tracer's frame rate. The wait was looked at every 50 ms, now every 5: raster took 246 to 268 ms before;
  path tracing gains next to nothing.
- *The bare terrain on return, path traced, is not from letting go.* Until its cells are published a block's far LOD stands there. Then it is hidden, but the path tracer shows the new cells only some 0.15 s later. Captures at rising delays after that step:
  without letting go bare at 0.15 s and in at 0.3, with it bare at 0.45 and in at 0.6 to 0.9 (one capture for each delay). The flight's picture at step 22 comes about half a second after the step, so it fell into the gap only with letting go. SARP's `docs/open-defects.md` has the gap.
- *Host memory on the short flight is not higher.* With the same steps on both sides, at home after it: 9,795 MiB with, 9,855 without, less the driver's system heaps. The 128 MiB were the system heaps (49) and the spread of launches.
- *Memory after one long flight* (40 cells and back; pages and ray tracing data idle for 10 s, 20 s of rest), with and without: device 4,121 and 4,185 MiB, host less system heaps 9,784 and 9,876, bases in use 131 and 178, CLod 366 and 412.
  **Within the 60 s that idle data stays there is no gain on the device** (4,485 and 4,457): the CLAS of released meshes stay as idle for that time (608 MiB mapped against 512). A buffer of the renderer is 64 MiB larger with letting go; which one is not known.

**Live checks** (all done, see above)

1. Option off: `GetBenchmarkSnapshot` counts and the picture equal the build before.
2. Option on, `SARP_STATIC_STREAM_UNUSED_MESH_GRACE_MS=2000`: `scripts/clod_parts_flight.py` as in stage 8a. The log line "MeshManager: released" now ends with
   "Forgot … meshes; … parts are registered, … named, … of … part numbers in use": the last three must be as large at home 2 as at home 1.
   CLod's memory must not grow from home 1 to home 2 (it grew by 25 MiB). No warning "templates are drawn before their geometry is in".
3. The same with a grace period of 0, and path traced.
4. The same with `SARP_LOG_ASSET_MEMORY=1`: note the lines "Asset memory" at the end.
5. Look for holes and foreign geometry at each return, in motion, not only at rest.

### Stage 9: one assembly, many materials and skeletons

Added by the owner on 2026-12-30. From reading the code and from the census; nothing here is built yet.

**Today.** The importer puts the placements of an asset into one assembly per material and part skeleton (`AssetAssemblyBucketKey`: skinned,
skin domain, material path). The pine becomes 23 assemblies, which are 13 branch types with 1 to 3 materials each, and 3,324 placements
where 1,667 would do. The key is older than material slots. Merged regions already have slots in their parts, a material base per
placement and a palette per root, but the USD path makes meshes of one material and splits a source mesh by its `GeomSubset`s.
The skeleton in the key does nothing useful for the pine: the importer flattens all skeletons into one expanded skeleton, and every
placement has a remap into it.

**9A. One assembly for all materials and skeletons of an asset.** A source mesh with several subsets becomes one part with several material
slots, and all placements go into one assembly with a palette. The host needs palettes for imported meshes, static and dynamic, read from
the import cache too. No CLod shader change is expected. A part's identity then has to cover its slots; `kPartIdentityVersion` in the
extractor is there to be raised.
*Done when* the test branch is one assembly with material slots, every item is drawn once with the same surfaces and materials as before,
and the census expects 1 assembly and 1,667 placements for the pine.

**Before 9R: voxels of cut-out materials. Done (2026-12-30).** The shrubs have their leaves' color. It took a second fix: far voxel pixels read a cell that holds nothing (`docs/open-defects.md` of SARP). Approved by the owner on 2026-12-30. The NIF import gives the voxel builder no material sampler, so by reading the
code, voxels take the color of transparent texels, and plants with a black texture background turn into black clumps at a distance. The import gets the sampler
that other imports have, and the voxels of alpha tested Skyrim meshes are built again once. It follows the merge of 9A, so that caches are rebuilt for
both before routes are measured. *Done when* the black shrubs near the reference view have their leaves' color, and distant plants keep their coverage.

**9R. Routes: opaque and blended clusters from one walk.** Added by the owner on 2026-12-30, after 9A and before 9B. Merged on the same day;
the design as built and what the GPU showed are below the plan.

*Today.* A mesh goes into the draw lists of its phases on the CPU (`ForEachMeshDrawWorkload`), and each phase walks the hierarchy and emits every cluster.
The cluster's material is known where it is emitted (`clodClusterCull.hlsli`, `clusterPaletteIndex`) but only picks a raster bucket. So blended materials
need an assembly of their own (9A).

*First, two fixes that did not wait for routes* (done 2026-12-30; both went out again with the merge of routes: the walk of the transparent variant is gone, and a palette may mix):
1. **Blended parts do not merge with others.** `MergeHierarchyStage` did not look at blending, and a merged mesh's phases come from its first palette slot
   (`StaticImportStreamingPump`). A blended part among opaque ones would be drawn opaque, or the whole region blended. Until routes exist, a model with a
   blended material does not merge, and the summary counts it as a reason of its own. A palette that mixes both is an error (`CreateClusterLODMergedMesh`).
   *Today's Skyrim content does not run into it:* none of about 230,000 static meshes in the recipes has a blended technique. Shapes that ask for blending
   without an alpha test (at least 850 uses: glow windows, Blackreach crystals and mushrooms, candle lamps, ash dunes, shop signs) are drawn **opaque**, because the NIF
   import leaves their alpha policy open. The fix counts once they are blended.
2. **The transparent variant tests this frame's bounds and camera.** It culls after the last depth pyramid, so against this frame's depth, but the shaders tested the last
   frame's bounds there, as phase 1 of the opaque variant must, and no replay corrected it. Reproduced in the demo: a blended panel behind a gap lost a quarter of its
   pixels in alternate frames while the camera turned. With the fix it loses none, by compute and by work graphs. The pass says whether its depth is this frame's (`CLOD_WG_FLAG_DEPTH_IS_CURRENT`), and
   its place in the graph decides: where it runs before the pyramid (path tracing, ray traced primary visibility) the depth is the last frame's.

*Then routes.*
1. The host gives each material slot a route, in its table by slot as the raster bucket is. It says what the material *does*, and culling follows from it:

   | Route | Culling | Goes to |
   |---|---|---|
   | Writes depth | Two phases, as today | The visibility buffer's list |
   | Does not write depth | The same walk; its clusters skip the occlusion test there and are tested once against the finished depth | A late list |

2. Casting shadows and being seen by rays are flags of their own. Today every description material casts a full raster shadow, blended or not; that
   stays as it is until the host says otherwise.
3. The host can register more than one late list, each with its raster passes: transparency now; effects or refraction later.
4. A mesh has the union of its slots' routes. Draw lists, the passes that are added on demand (`SetCLodAlphaOnDemand`) and the walk use it, so a mesh with one
   route costs what it did.
5. Nodes that phase 1 finds hidden are replayed in phase 2 as today. Late clusters come out of both phases, before the one test against the finished depth.
6. A material change that changes the route writes the slot's row and the mesh's union. The mesh does not move between assemblies.
7. Rays: whether hits are forced opaque holds for a whole instance (`rayTracingSceneBuild.hlsl`, `anyTranslucent`). Mixed parts may need an instance for each kind;
   measure before building that.
8. Then the import makes one assembly again, and models with blended materials merge where the merged geometry stays triangles.

*Done when* an asset with opaque and blended materials is one assembly, walked once and with each cluster drawn once, in raster, shadows and ray tracing; the
pictures match the two-assembly version, camera moving included; and culling time in scenes without blended materials is unchanged.

*Not part of it.* **Voxels of blended materials**: what happens there today stays, and merged geometry with voxels takes no blended parts. The owner wants a design
pass of its own for this once the rest is settled. **Effects** (additive and multiplicative blending, soft fading near surfaces, animated opacity for each
object) come with Skyrim's effects. `AVBOITShade.hlsl` drops fragments without coverage, so a purely additive surface draws nothing until then. **Particles and
camera-facing sprites** stay outside the hierarchy; they may share the late list's shading.

*Design* (written 2026-12-30 against the code, before building; lane two, branch `clod-routes`).

1. **Where a route lives.** In the host's material record, as a third word (`PerMeshCB`, `CLodMaterialPaletteEntry`, 8 to 12 bytes). 0 writes depth; bits 0-7
   name late lists (bit 0: transparency); bit 8 says that the material casts no shadow map shadow. CLod asks through `ClodHostMaterialRoutes(slot)`. The record
   behind a palette, which holds its largest displacement today, holds the union of the slots' words. A mesh with one material has its own record as its union.
   `ClodMeshTemplate` keeps its layout.
2. **One function decides** (`MaterialRoutes` in `MeshDrawWorkload.h`), for the records and for the draw lists. A mesh is in one raster list: the opaque phase's when all
   its slots write depth, the transparent phase's when any does not. So "a list of the transparent phase exists" still means "something is blended", which is what
   `SetCLodAlphaOnDemand` asks. The first palette slot decides nothing any more. The shadow lists hold a mesh when any of its slots casts.
3. **The walk.** The opaque variant's walk culls the lists of both phases. A shader define (`CLOD_ROUTES`) compiles the routes in, only when the
   recipe draws blended geometry or has switched it off by hand. A scene without blended materials has neither lists of the transparent phase nor the define: its shader
   is the same as before. With the define, a cluster's material is read only when its mesh has a palette and the union is not 0.
4. **A late cluster** passes the frustum and level tests, skips the occlusion test (so it is never replayed for itself) and goes to the late list. It is
   not in the visibility buffer's list, the software raster's or Reyes'. Phase 2 has the same layout as today: its opaque clusters follow phase 1's in the visible list.
   Late clusters of both phases go to one list with one counter, which only phase 1 clears.
5. **The late list**: 16 bytes for each cluster, 8 for its transform and slot, a counter. A quarter of `clodVisibleClusterCapacity` (1 million: 24 MB), and the
   transparent variant's own lists take the same capacity, which saves more than the list costs. What does not fit is dropped and counted
   (`late_clusters_wanted`, `late_clusters_dropped`). The Visibility graph writes it and the Shading graph reads it, so the renderer owns it
   (`FrameTransients`, found by name), as the sun's shadow mask. That also avoids root constants, of which culling has none left.
6. **The one test.** `LateClusterCullPass` takes the place of the transparent variant's walk, after the last depth pyramid. It tests this frame's bounds, with the live pose for
   skinned clusters, against this frame's depth, and writes the variant's visible list. Everything behind it stays as it is. The walk, its replay buffers and frontiers go away for
   that variant. This replaces fix 2 above.
7. **Backends.** `ClusterCullBody` is shared, so the work graph writes the same late list. Both backends bind it by name.
8. **Shadows** keep their own walk. A blended cluster casts as today; bit 8 leaves a cluster out, which a mixed mesh could not say before.
9. **Rays.** The BVH has blended clusters as today: the unified walk lists them for rays, and the separate view culls both phases' lists. Where rays replace primary visibility, late
   clusters are treated as displaced ones are: raster keeps them, the ray tracing view leaves them out, cluster by cluster. Instances stay as they are: a part with
   a translucent material is not forced opaque. An instance for each kind is not built; its cost has to be measured first. Such an instance shows both faces
   to rays, so the hit test itself drops back faces of opaque, single sided clusters (`culledFace` in `clodRayTracingHits.hlsli`).
10. **Voxels** of a late slot are dropped where the walk would queue them. Today the transparent variant queues them and nothing draws them.
11. **Import.** One assembly for all materials. Blended and other materials of one USD mesh stay separate *parts* of it, so no part's geometry, and no voxel, changes.
    Merged regions take models with blended materials when the region has no voxels. This replaces fix 1 above.

*Where this differs from the plan:* the late list has one test pass instead of a second object-level walk, a mesh with mixed routes is listed under the transparent
phase, and blended materials stay parts of their own.

*As built* (2026-12-30). All eleven points.

- **Without blended materials** (554 kernels of the two culling backends, taken from the renderer's own compile lists): no route code is compiled in. 321
  kernels are the same bytes. In the others the record's stride went from 8 to 12 bytes, and the unified walk's object kernel lost 8 instructions, because
  draws for rays only are gone. There is no late list and no pass for it. The record grows by 4 bytes for each material use.
- **With them**, DXIL instructions in the median variant:

  | Kernel | Raster | Raster and rays |
  |---|---|---|
  | Clusters | 2,692 to 2,796 | 2,836 to 2,944 |
  | Traversal | 2,606 to 2,623 | 2,797 to 2,814 |
  | Objects | 741, same | 994, same |
  | Work graph, whole library | 27,922 to 28,664 | |

- **The walk on the CPU** (`Regression_clodwalk_*`, compute backend): in 399 random scenes for each kind of view, raster's list with routes is that of the walk without them less the late clusters.
  The late list is exactly what that walk draws when depth hides no cluster by itself. Rays, page requests and nodes read are the same. Three planted faults in the routes are noticed.
- **The import** (`Regression_asset_9_*`): an asset with opaque and blended materials is one mesh, in one raster list, built or read back. Assembly identity 26 (28 since placements with bones merge and large nodes thin their voxel source), manifest version 30.
- **Merged regions** (`MergeRegionTests`): a region that builds voxel nodes leaves out its blended placements when anything else in it forks, and always those that fork themselves.

*On the GPU* (demo: small scenes; Skyrim: the saved view and a flight). Blended content draws right in raster, hybrid, ray traced primary visibility and path tracing.

- **One asset against two:** an asset with opaque and blended parts looks like the same content split into two assets. Mean difference 0.03 to 0.07 of 255,
  which is shadow noise. Occlusion on and off give the same picture, also while the camera turns, and with a skeleton posed far from its bind pose.
- **Both backends** give the same picture.
- **The late test** takes 0.014 to 0.05 ms, the last with 44,474 late clusters (branches of a pine, every second one blended). None were dropped.
- **Found and fixed:** back faces of opaque clusters showed to rays when their merged instance also held blended ones (point 9). Before the fix the largest
  16 by 16 pixel tile was off by 83 of 255.
- **Skyrim has no blended statics, and nothing changed there:** pictures in raster and path tracing are the same but for noise. Times in ms, before and after:

  | | Before | After |
  |---|---|---|
  | Combined walk, still, two readings | 1.121; 1.211 | 1.103; 1.123 |
  | Combined walk, moving | 1.242; 1.421 | 1.230; 1.250 |
  | Separate walks, still; moving | 1.435; 1.564 | 1.421; 1.541 |
  | Flight: culling, raster, all passes | 0.128; 0.513; 2.386 | 0.123; 0.507; 2.301 |
  | Path tracing | 12.95 | 12.41 |

  One launch a side, so the small gains are not claimed. Loads took 4.0, 3.6 and 4.2 s, before 3.9 and 3.5 s. The pack grew by 3.3 GiB of rewritten files, whose old space it reuses later.
- **Not shown:** the skeleton asset path traced. An asset with authored animation is not path traced at all, and that is older than routes
  (`docs/open-defects.md` of SARP). In ray traced primary visibility, blended surfaces cast no ray shadows, in one asset or two; the old build was not compared.

**9B. Skeleton slots.** For assets whose rigs move independently, such as a root that joins two trees.
1. A root lists its skeletons, each a skeleton artifact and a transform into the root. A joint name is slot (10 bits) and joint (22 bits).
   Names in slot 0 are today's numbers.
2. A placement adds a skin base as it adds a material base, in the 16 bits of `CLodPartInstanceRecord::boneRemapFlags`, which have no
   meaning today. The remap comes first, then the base. In nested assemblies the bases add up.
3. An object owns a run of skeleton rows, one per slot, instead of the one row found by its transform. A reader takes the object's first row
   plus the slot, that row's level remap, and the matrix.
4. Matrices are stored in root space: the slot's transform is applied when the pose is evaluated, so vertex code does not change.
5. Each slot has its own skeleton level, static cutoff, phase and animation. A level renames a joint to an ancestor in the same slot, so
   names stay valid.
6. A joint that follows another belongs to the same skeleton and is flattened at import, as today (a branch on its trunk). Only rigs that
   move independently get slots.

*Done when* one asset with two skeletons of different types is drawn and moves right in raster, shadows and ray tracing, and an asset with one
skeleton costs what it did.

**9C. Merged geometry over several skeletons.** A vertex, a voxel cube or a node may name joints of several slots. Influences collapse within
a slot only; across slots they stay separate or go by weight. It follows 9B, and only if 9c holds up in motion.
*Decided by the owner (2026-12-31):* 9C is built, but only once the cost of culling, raster and evaluation is under control. The [voxel levels](#voxel-levels-of-merged-meshes) come first.
*Done when* two trees with skeletons of their own merge into shared far geometry whose posed error stays within the node errors.

**Checked against the code** (2026-12-30, on `clod-bone-merge`, after routes and bone merges).
- Joints are 32 bits in vertices, in the bone lists of nodes and pages, and in voxel cubes. A cube without a bone has `0xFFFFFFFF`, so slot
  1023 with joint 4,194,303 must never be a name.
- `boneRemapFlags` had no meaning, but builder, encoder and validator carried it from `ClusterLODAssemblyBoneRemap::flags`. It becomes `skinBase`.
- Skin matrices of an expanded skeleton are in root space already, and the placement's transform is applied around them. That fits point 4.
- Point 3 is more than the resolve function in `clodHostDeformation.hlsli`: the passes in `ProceduralWind.hlsl` that write the rows compute
  the same `SKINNING_TRANSIENT_SLOT_BASE + instanceTransformIndex` and change with it.
- Wind geometry is traced at rest and geometry with other skeletons is not traced, so ray tracing keeps no posed geometry and has no key to change.
  Two caches hold posed data: the wind skin cache of the virtual shadows and the cache of posed cluster bounds.

**Settled for 9B.**
1. *One slot for each cluster.* The cluster's record has its slot in the upper bits of `boneListOffset`, and the encoder refuses a cluster that names
   joints of two slots. A reader resolves the row once for each cluster and vertex code only drops the slot bits of a name. 9C needs a flag for
   mixed clusters and a general path for them. Nodes may already mix slots: their loop loads the next row when the slot changes.
2. *A remap's values are plain joints* of the placement's slot. A part whose vertices name several slots can be placed without a remap only.
3. *A row is found by the object's placement record,* not by its transform: `SKINNING_TRANSIENT_SLOT_BASE + placement index + slot` for wind and
   `the object's skinning slot + slot` for animated skeletons. An object's placement records are contiguous. Two skeletons under one transform
   no longer write the same row, and rigid objects no longer have one.
4. *The slot's transform* is a row of the inverse bind matrix buffer that the placement record names, so the record keeps its 48 bytes and an object
   with one skeleton stores nothing. It is used where the pose is evaluated. Two trees of one type in a root therefore share the skeleton type,
   which matters because the wind passes compare the types with each other. Animated poses are made in root space, so their slots have the identity.
5. *A slot without a pose is at rest.* In a node's bounds its bones count with the bind sphere. Only a node none of whose slots has a row falls
   back as before.
6. *Both caches of posed data* have the resolved row in the key, which with one slot for each cluster is every row that the entry reads. Whether an
   entry may stay is asked of that row, not of the object.
7. *When the importer makes a slot:* a skeleton without a bind joint starts one when it is animated by itself or, under wind, when it has a
   trunk of its own. Everything else follows a joint and is flattened, as before.

**Still open.**
- Every visible slot is evaluated down to its static cutoff, so a far patch with many skeletons may cost more than its geometry.

### Stage 9a results

**A part's name.** An assembly's part is an ordinary cache entry with the source `clod-parts` and, in place of a prim path, 128 bits of the SHA-256
of what its build reads (`ContentIdentity` in `USDGeometryExtractor.cpp`). Two scenes, prims or files with the same part share one entry.

| In the name | Not in the name |
|---|---|
| The extracted vertices, joints and weights, indices, UV sets (names, components, values), vertex layout. Units, up axis, tessellation, a mesh's bind transform and the choice of faces are in the extracted data | The scene's path, its layers and their times, the prim's path |
| The builder's settings that the scene's asset rule gives (`BuilderSettingsCacheKey`), and double-sided normals for voxels | The material: the assembly draws all its parts with its own |
| The build configuration, as for every entry: cache schema, page layout, the builder's revision, the defaults | |
| What an alpha tested material cuts out, for a part that can have voxels: its drawn texels and where the mesh reads them (`AlphaCoverage`) | The pixels otherwise: an edited colour keeps the entry |

Two placements of one mesh with different cut-outs therefore have a part each, triangles included. With the same one, or without any, they share as before. The
assembly's own entry names the cut-outs of its palette (`#usd_slot_coverage=`), since its merged nodes read them again.

So a new entry is built when any of the left column changes. The old one stays until somebody deletes it: no assembly names it any more, and nothing
counts who does.

**What an assembly's entry holds:** placements with their bones, the merged geometry above them, and the names of the parts with the hash of the content
they had. With only animated placements it has no page of clusters at all, only those of its hierarchy.

**The builder has no other way.** `BuildClusterLODAssembly` takes names only. Before the way that copied parts went, `MergeHierarchyTests` compared both
on the CPU (rigid, forked and skinned parts, the bones of the placements included) and found the same surfaces drawn. Nothing but tests still used it: no
assembly has an assembly as a part, and every import writes to the cache.

**When a part's entry is missing, damaged, cut off or was built again with other content,** the assembly's entry is a miss (`CLodCacheLoader::TryLoadPrebuilt`
logs it as STALE and removes it), so the import runs again and builds what is missing. In cache-only mode the entry stays and the lookup misses. If a part
fails to load after that, the store logs an error, because nothing stands in for a placement that is open at every distance.

**An interrupted import** goes on with the parts that are done: they are found by content. Before, an assembly's build built every part again, cached or not.

**At run time** nothing is new: parts are loaded by name, shared between roots and released with the last one (stages 4 and 8b), and a portal without a stand-in
asks for its part at once and holds back its root until the part's base is in.

**Measured** with the test branch (`branch.usda`: 306,194 source triangles, 16 skinned placements of 2 parts, 2 materials), by CLodCacheTool without a GPU:

| | Copied parts | Named parts |
|---|---|---|
| CLod files | 332.3 MiB | 166.2 MiB |
| Of these, the two assemblies | all | 18 KB |
| Peak memory of the import | 4.0 GB | 3.7 to 3.9 GB |

- The builder makes the same assembly both ways (`MergeHierarchyTests`: the same nodes, groups, clusters, placements, bones and errors, with
  rigid, forked and skinned parts), and `clod_parts_by_name` streams skinned parts: 960 random cases with lost parts and moving views, no failure.
- A second scene with the same parts adds only its two assemblies. A lost or a cut part file is built again. An import that was stopped between
  the two parts goes on and gives the same files. An import of a complete cache changes no file.
- The pine was imported with 9A, [below](#stage-9a-results-1).

### Stage 9A results

**One part for a mesh, whatever its materials.** The extractor names every material's faces by content as before, but builds them together:
each becomes a mesh of its own, and `JoinClusterLODMeshes` puts these into one part with a material slot each. The part's name covers the names of its
slots in order. A material's triangles are simplified apart from the others', as before, so nothing changes in what is drawn. A mesh with one material
is an ordinary entry without slots. When the materials cannot be joined (more groups than a cluster can name), each is a part of its own, placed with
the same transform.

**One assembly for the asset.** Its placements have a material base, as those of merged meshes do (`ClusterLODPrebuiltData::assemblyTransformMaterialBases`),
and slots of equal materials are shared between placements. Rigid and skinned parts go into the same one.

**Blended materials are in it too**, since routes (9R): the walk sends each cluster to the list of its material. Before, they had an assembly of their own,
because a workload was chosen for the mesh. A USD mesh with both kinds still gives two parts.

**The palette is the host's.** A merged mesh takes a slot's material from the part that the slot names. An assembly's parts know no material, so
the assembly's file gives only the number of slots, and the material manifest (version 30) lists the palette. From there on both are the same
mesh with a palette: `CreateClusterLODMergedMesh`, the palette rows in `MeshManager`, and the static import. Dynamic
objects now have palettes too: their material use holds a row for each slot, and a material change writes the rows again.

**What is still only an assembly's:**

| What | Why |
|---|---|
| The palette comes from the manifest | Its parts' names leave the material out, so that differently painted copies share a part |
| The base skeleton, and the bones that a placement renames | A merged region has no skeleton |
| It is made even when nothing merges, and for a single placement | It is the asset, where a merged region only saves work |

**No CLod shader changed.** A rigid part in a skinned assembly draws in place: its vertices have no weights, and its nodes no bones.

**The cost.** Rigid parts that share an assembly with skinned ones count as moving: their shadows go to the dynamic layer. An asset with a large rigid
half and a few skinned parts would pay for that.

**Measured** with the test branch, by `CLodEval view-cost` on the CPU:

| Eye | Before, two assemblies: triangles, clusters, pages | One assembly |
|---|---|---|
| 0,3,0 | 2,536,826 + 500,288; 63,221 + 11,941; 6,723 + 1,118 | 3,037,114; 75,162; 7,681 |
| 30,5,20 | 121,104 + 255,376; 2,944 + 4,720; 352 + 495 | 376,480; 7,664; 719 |
| 400,20,50 | 24,048 + 255,376; 256 + 4,704; 96 + 448 | 279,424; 4,960; 448 |

Portals are 16 instead of 32 at every eye. The files have the same size.

**On the GPU (2026-12-30), old build against new.** The test branch, raster with shadows, no wind; milliseconds near / middle / far, one launch each:

| | Two assemblies | One assembly |
|---|---|---|
| Culling, phase 1 | 0.280 / 0.266 / 0.198 | 0.260 / 0.227 / 0.216 |
| Culling, phase 2 | 0.119 / 0.117 / 0.117 | 0.118 / 0.116 / 0.115 |
| Hardware raster | 1.851 / 0.001 / 0.001 | 1.809 / 0.002 / 0.001 |
| Software raster | 0.169 / 0.021 / 0.021 | 0.167 / 0.022 / 0.022 |
| Voxels | 0.012 / 0.264 / 0.100 | 0.012 / 0.262 / 0.089 |
| Shadow culling | 0.254 / 0.226 / 0.202 | 0.275 / 0.226 / 0.215 |
| Roots walked; visible clusters | 32; 109,264 / 330 / 32 | 16; the same |

**The pine** (one tree, imported once: 70 s, 41.8 GB of memory at four imports at a time). Its files take 2,611 MiB instead of about 5.4 GiB, and it is one assembly
with 23 materials instead of 23 assemblies. The same table, near / middle / far:

| | 23 assemblies | One assembly |
|---|---|---|
| Culling, phase 1 | 0.332 / 0.333 / 0.294 | 0.349 / 0.364 / 0.330 |
| Culling, phase 2 | 0.145 / 0.138 / 0.141 | 0.169 / 0.149 / 0.170 |
| Hardware raster | 0.159 / 0.003 / 0.003 | 0.159 / 0.003 / 0.003 |
| Software raster | 0.217 / 0.057 / 0.056 | 0.223 / 0.060 / 0.059 |
| Voxels | 1.463 / 0.349 / 0.174 | 1.451 / 0.347 / 0.173 |
| Shadow culling | 0.356 / 0.293 / 0.319 | 0.378 / 0.344 / 0.312 |
| Shadow raster, hardware and software | 0.057 / 0.052 / 0.052 | 0.053 / 0.052 / 0.063 |
| Roots walked; visible clusters | 3,284 to 3,322; 12,644 / 3,341 / 3,324 | 1,666; 12,958 / 3,341 / 3,324 |

- Half the roots save no culling time, for the branch or for the pine. The pine's culling even reads 0.02 to 0.06 ms higher; with one launch each, that may be noise.
- What rigid parts beside skinned ones cost in the dynamic shadow layer is not measured: every part of the branch and of the pine is skinned.
- For the branch, the differences are as large as those between launches. Path tracing costs the same (8.77 ms).
- Pictures at three distances, still, after far jumps, in wind and path traced show the same branch. Mean difference in raster 0.49, 0.13 and 0.01 of 255.
- A second launch from the cache, and a launch after one part's file was taken away, are complete. The lost part is built again, byte for byte the same.
- Dropped for 15 s and made again, the branch and a dynamic object with a palette (three materials, voxels, displacement) come back complete.
- Skyrim does not change: `check_all.py` passes in raster, path tracing and with a small pool; two flights with the grace period of 10 s miss nothing on return. The warm
  load to visual stability takes 4.3 and 3.6 s (4.8 and 4.3 before), a flight 2.70 ms for each frame (2.68 before).

**A defect found on the way, older than this work, fixed.** An object made after another was removed was not drawn until one more object came. A phase's active list
keeps the entries of removed draws until it is compacted, but its length was cut to the number of draws that are left, so the newest entries
fell off. The culling shader skips entries that are out of date by itself, so the list is now as long as its entries (`IndirectStateArtifacts.cpp`).

**Found and left:**
- The launch that *imports* the branch shades with other normals than every later launch, which reads the cache (mean difference 3.4 of 255; depth and base color are equal).
  The old build does the same.
- `material.set` on a material of the palette reports one change and shows none, in both builds.

### Stage 9c results

`ClusterLODMergeSettings::joints` lets placements with bones merge. The USD import sets it to the assembly's skeleton, for wind and authored animation
alike. `CLodCacheTool --measure-assembly=<assembly.clodmeta>` builds an imported assembly again and measures every merged node; it saves nothing.

**How it works.** A placement's vertices take its bone names, so all joints are the assembly's. Clustering, simplification and voxels then see one
skinned mesh. The simplifier gets each vertex's place in two poses as attributes, so it keeps edges between parts that move apart.

**Measured** with the pine's skeleton (1,178 joints) and one of its branch types: 389 branches and the trunk, 6,384,944 triangles at the merge's lowest level, bone limit
16. 55 merged nodes in 3 levels, 70 pages, 7.0 MiB. Nothing stays open at the top. `CLodEval view-cost`, threshold 1 px:

| Distance | Open: triangles, clusters, portals | Merged, triangle branch | Merged, voxel branch |
|---|---|---|---|
| 100 m | 6,837,377; 120,590; 390 | the same | 43,881; 876; 1 |
| 200 m | 6,397,418; 115,922; 390 | 182,684; 3,747; 8 | 43,881; 792; 1 |
| 400 m | 6,274,857; 114,930; 390 | 151,883; 2,873; 8 | 31,407; 578; 1 |
| 800 m | 3,625,378; 72,529; 390 | 101,012; 1,982; 8 | 31,407; 578; 1 |
| 1600 m | 943,223; 8,344; 390 | 428; 11; 0 | 876; 9; 0 |

The open column is the triangle branch. Its voxel branch takes 6,252,710 triangles at 100 m and 908,602 at 1600 m.

**In motion**, in three random and two wind-like poses at the wind's largest angles. Distances over the node's error, so 1 is what the error claims. Up to 2,000
triangles or cells of each node were sampled:

| | At rest | Posed |
|---|---|---|
| Triangles to the items, the largest of any node | 0.41 | 0.47 |
| The same nodes without bones, 95% of points (the check that the measure sees lost motion) | | 12 to 128 |
| Voxel cells, 95%, moved by their own bone | 0.47 | 0.54 at worst |
| Voxel cells, 95%, moved by the cube's one bone, as now | 0.47 | 1.12 at worst |
| Items to the triangles, 95%, levels 1, 2, 3 | 0.56; 4.35; 1.47 | 0.56; 4.54; 1.38 |

- Bones add almost nothing to the error of triangles.
- The last row is about what is missing, not what moved: at level 2 the simplifier drops needles, and the node's error does not say so. It is the same at rest,
  so bones do not cause it. Rigid foliage was not measured, but the simplifier is the same.
- A cube follows one bone, so merged voxels get a cube for each bone. That is 8%, 20% and 22% more cubes at levels 1, 2 and 3.

**Not done: giving up joints.** A node could replace a joint by its parent where little motion is lost. In the study 1,373 joints went over all nodes, but the top
node's error grew from 0.96 to 2.53, so at 1600 m it drew 5,800 triangles instead of 428. It also needs a bound on the motion, which authored animation does not give.

**What the import needed besides:**
- *UV sets.* The import keeps `st` and the sets that a material of the asset reads through any texture, also displacement and opacity. The others are
  dropped. Merged nodes hold every set that is left.
- *Pages of a link.* A link names at most 16 pages (`CLOD_LINK_MAX_TARGETS`). Groups used together now share pages, a node whose children need more pages is
  not made, and an item is entered at a coarser cut when its own needs more.
- *Blended materials* (9R): a blended placement stays open when anything beside it in the assembly has voxels.
- *Bones of a traversal node.* Assemblies use the limit of 64, the most the format allows. Nodes above it, and all nodes above portals, use the coarse
  bound: safe, but looser.
- *Memory.* The builder makes an item's geometry when a node needs it, instead of holding all of it.

**Measured in the import** (final code; one branch type of the pine with its trunk, 390 placements):

| Eye | Open: triangles, clusters, portals, pages | Merged, triangle branch | Merged, voxel branch |
|---|---|---|---|
| 100 m | 6,837,377; 120,590; 390; 10,564 | 6,837,377; 120,590; 390; 10,208 | 43,881; 876; 1; 73 |
| 200 m | 6,397,418; 115,922; 390; 10,564 | 182,684; 3,747; 8; 276 | 43,881; 792; 1; 61 |
| 400 m | 6,274,857; 114,930; 390; 10,547 | 151,883; 2,873; 8; 235 | 31,407; 578; 1; 45 |
| 800 m | 3,625,378; 72,529; 390; 5,879 | 101,012; 1,982; 8; 153 | 31,407; 578; 1; 45 |
| 1600 m | 943,223; 8,344; 390; 2,378 | 417; 11; 0; 1 | 876; 9; 0; 2 |

- The open column is the triangle branch. The merged result is the study's.
- *Disk:* the assembly grows from 0.2 to 7.5 MiB. The parts shrink from 314 to 301 MiB, as a UV set that nothing reads is gone.
- *Import:* 124 to 170 s, of which merging takes 41 to 47 s. The largest memory use goes from 6.5 to 9.0 GB. The first version that merged took 22 GB.
- *The test branch* (16 placements): one merged node, of voxels. At 400 m the voxel branch draws 4 clusters without portals, at 1600 m 2.
- *Posed error:* at most 0.47 of the node's error for triangles, 0.54 for 95% of the voxel cells.
- *Bones:* of 202 traversal nodes with a bone list, 9 have more than 64. 895 are above portals.

**A large node's voxel source is thinned.** With voxels forced, as `config/asset_settings.json` does for the pine, a node's voxels are made from the finest triangles of
everything below it: 119 million for the 390 placements, 614 million for the whole pine. The first version ran out of 40 GB after 10 minutes. (The import times
above are for automatic voxels, whose source is about 18 million.) Now a node takes up to three million triangles (a million at first).
Its surfaces are simplified. Of the rest, an even share of whole pieces stays, and each grows to keep the area, but not past half a voxel. The voxels of four nodes are made side by side (eight at first), and the ray tree of a node serves every
width that is tried. No Skyrim region has that many triangles, so none is thinned.
*Superseded 2027-01-01:* nothing is thinned or copied any more, placements are traced as instances of their full meshes ([clod-voxel-rays.md](clod-voxel-rays.md)), and the limit (`ClusterLODMergeSettings::nodeVoxelSourceTriangles`) is gone. With it, surfaces and foliage kept their cover to within 5% in the nodes that were measured (SARP's `docs/open-defects.md`).

| 390 placements, voxels forced | Time | Largest memory |
|---|---|---|
| Without merges, parts cached | 3 s | 6.0 GB |
| All triangles | stopped at 595 s, 40 GB cap reached | over 40 GB |
| Thinned to 4 million, one node after another | 344 s | 12.5 GB |
| Thinned to 1 million, eight nodes at once (as first delivered), parts cached | 84 s | 16.4 GB |
| Thinned to 1 million, parts made too (2026-12-31) | 187 s, of which merging 83 s | 16.5 GB |
| Up to 3 million, surfaces simplified, four nodes at once, parts made too (2026-12-31) | about 195 s, of which merging 92 s | 16.1 GB |

*What thinning does to a merged node* (16 branches, 4.9 million triangles, the merged voxel node drawn much too near and at its own distance, against fine triangles):
covered pixels 1.28 times the fine picture's with thinning, 1.42 and 1.40 without; coverage in blocks of 16 pixels off by 0.195 and 0.203 near, 0.039 and 0.052 far. The
two were taken at different moments of the animation. So thinned voxels are at least as close.

**The whole pine** (614 million triangles) is imported and drawn: 1,666 placements of 13 parts, 190 merged nodes in 7 levels, none open at the top. The import took 1,254 s, with at most
32.0 GB. The merge is all but about 70 s of that. The cache grew by 2.4 GiB, parts included. About 408 of its 598 voxel nodes hold a single placement, needed where placements and merged nodes come
under one node, and these were made one after another; they are made side by side now.
Imported again on 2026-12-31 with sources of up to 3 million triangles: 1,477 s, at most 31.7 GB, 2.4 GiB. Same nodes, and nothing missing in its pictures.
Drawn alone it goes from 0.319 to 0.486 ms of culling and from 0.174 to 0.113 ms of voxel raster at 400 m (before: a build of the same afternoon, without routes), with 991 clusters instead of 3,324. Its pictures have nothing missing.

**Ordinary skinned voxels** keep one bone for a cube. In the pine every part with voxels has one joint, so of 78,747 cells none had another bone than its cube.
A part with several joints and voxels could have the same error; there was none to measure.

**Dropped needles.** A node's error can say it cheaply: 1,500 points of the source against the result's triangles. Raising the error to the distance of 95% of them leaves
level 1 alone and multiplies level 2's by 3 to 6. The triangle branch then draws 11% more triangles at 400 m, 16% more at 800 m, and 12,478 instead
of 417 at 1600 m. The voxel branch does not change, and it is what foliage draws from afar. It would also raise the errors of rigid merges. Not built.

**For 9B and 9C:** joints are plain 32-bit names here, and giving up a joint only walks to its parents. So a slot in the high 10 bits fits, and joints never merge across slots.

**Drawn (BasicRendererDemo, 2560 x 1600, voxels forced, ms).** Before is the build with routes, where every placement with bones is a portal.

| | Clusters | Portals | Culling, pass 1 | Voxel raster | Shadow culling |
|---|---|---|---|---|---|
| 64 trees of 390 placements, at about 600 m | 49,856 to 1,344 | 24,960 to 1,024 | 0.616 to 0.450 | 0.999 to 0.200 | 0.697 to 0.232 |
| The same at about 1,300 m | 49,856 to 1,344 | 24,960 to 512 | 0.527 to 0.408 | 0.885 to 0.116 | 0.415 to 0.238 |
| One tree, 22 m | 5,986 | 390 to 780 | 0.247 to 0.381 | 0.371 to 0.366 | 0.286 to 0.470 |
| One tree, 800 m | 779 to 21 | 390 to 16 | 0.243 to 0.605 | 0.070 to 0.099 | 0.265 to 0.278 |

- **One tree alone is culled a little slower, many are culled much faster.** At 800 m one tree visits 160 nodes instead of 35,558, but the time goes up. Probably it is waiting,
  not work: a merged node goes through up to 64 bones one after the other, and level waits for level. A third to a half of the increase is the GPU's clock, which falls when a frame has
  little to do: passes without any work took 1.45 times as long in the same runs.
- *Portals can double:* the triangle and the voxel branch each have their own.
- *Triangles only* (one tree): shadow raster 7.23 to 0.46 at 22 m, 1.09 to 0.03 at 100 m, 0.38 to 0.03 at 200 m. Software raster has the same work at 100 and 200 m and takes longer
  by about what the clock explains; at 800 m it goes from 1.26 to 0.21.
- *Path traced:* 1.79 to 1.91 on both sides, ray culling 0.25 to 0.39 (one tree).
- *Pictures.* Near, both sides cover the same pixels exactly. From where merged nodes take over, single pixels change; at 800 m the pine's trunk has more gaps, and its crown is a little lighter.
- *In motion* with an authored animation on the same branches (real wind: [Motion](#motion-results)): merged nodes follow the pose. At 1 px, blocks of 16 pixels differ from
  fine triangles by 0.06 in coverage. Seen much too near, the voxels are coarse cubes at the right places.
- *Skyrim* has no such assets. After rebuilding its caches (3 min) pictures differ by noise only, and culling, frame and load times are those of the routes build.
- A mesh alone in a scene with one skeleton did not move at all in raster before this step (fixed: its first pose was taken for "no pose yet").

### Motion results

**Wind** reaches every placement in `ObjectManager`, not only those of SARP's static import. How to turn it on: SARP's `docs/open-defects.md`.
The wind system tells the host how far it can move a type's points (`IWindPaletteService::SetWindReach`), and the coarse culling tests grow by it.

**Merged against parts** at one frozen moment (1 px against 0.05 px, which opens every portal): `branch.usda` with a wind group at 8 to 160 m and `pine_4` at 22 to 190 m, voxels and triangles, up to a
tree bent to the ground. Same pose, no torn or frozen pieces. Without occlusion culling the pictures are the same to noise at 21 m and beyond (nearer, the switch restarted the wind). Ground shadows follow. Path traced, foliage stands at rest.

**Culling, pass 1** (`pine_4`, voxels, 2560 x 1600, ms, GPU at 2.8 GHz on every side):

| | At rest | In wind |
|---|---|---|
| One tree, 40 m | 0.513 to 0.396 | 0.570 to 0.518 |
| One tree, 190 m | 0.430 to 0.321 | 0.432 to 0.418 |
| One tree, 800 m | 0.408 to 0.313 | 0.415 to 0.403 |
| 64 trees, 100 m | 0.929 to 0.623 | 0.930 to 0.787 |
| 64 trees, 600 m | 0.394 to 0.294 | 0.395 to 0.388 |

- *Drawn twice:* portals of posed meshes were always open, also where merged clusters stood for their parts, so both were drawn. At 190 m one tree drew 187 clusters and now draws 25.
  Now only portals without merged clusters are always open.
- *Bones:* a node whose size is at least 16 times the wind's reach is tested by its grown bind sphere instead of up to 64 bones one after the other. Without wind the reach is 0, so every node is.
- *What is left:* a tree has 12 levels, and each waits for the one before, about 0.015 ms a level for any number of trees. In wind the bones of levels 1 to 3 add 0.08 ms. Fewer levels at the top of an
  assembly would be the next step; not built.
- *Skyrim* (saved view, wind scale 0): the same pictures, culling 0.125 to 0.129 in a flight. Shading posed triangles where they are costs 0.05 a frame (`EvaluateMaterialGroupsPass` 0.260 to 0.310).
  Its caches were made again once (6.5 min).
- *Seen on the way:* the triangle levels of the pine's parts lose most needles at 22 m, at rest and before merging too. With voxels off, and path traced, the tree looks bare.

### Cut-out voxels and even thinning, results

Two branches, merged and checked on 2026-12-31. All 792 tests pass. What they changed is in SARP's `docs/open-defects.md` ("Thinned voxel sources") and `docs/preprocessing.md`.

**Found while checking, and fixed**
- *Normals at hard edges.* Simplifying a surface joined equal vertices and took the first one's normal. Voxels of boxes were off by 0.39 of 1; now 0. Sheets back to back were right, as a voxel's normal has no sign.
- *Materials that read only a further UV set.* Their voxels showed the texels of set 0. A voxel has one coordinate: it now keeps that set's, if the material reads no other.
- *NIF shapes lost their cut-out,* so the far tundra shrubs were black again. Seen by eye only: no picture check noticed.

**Pictures**
- *Small cut-out assets* (transparent texels red), voxels drawn much too near: no or almost no red, except with mirrored USD textures, where voxels and triangles differ (logged). Opaque ones are unchanged.
- *Pine, 390 placements.* At 800 m the trunk is under a pixel wide and has as many gaps as before: 5 of 17 rows have no pixel, 3 before; at 400 m 8 of 32, 9 before. Its shading is the same.
- *Two trees in the wind* at 110 m, three scene changes, and closing during a load: no errors.

**Skyrim**

| | Before | After |
|---|---|---|
| Preprocess, caches rebuilt | 11 min 43 s | 3 min 19 s, and 3 min 26 s after the NIF fix |
| Load, radius 100, two runs | 7.7 and 8.1 s | 7.5 and 7.5 s |
| Flight, all passes | 2.445 ms | 2.441 ms |
| Flight, culling | 0.135 ms | 0.135 ms |
| Cache pack in use | 12.0 GiB | 16.2 GiB, and 4.9 GiB unused until it is written anew |

The two rebuild times are not of the same work, so they say nothing about speed. Why 4.2 GiB more are in use was not found; entries of older builds stay in the pack.
No Skyrim region has voxels, so the cut-outs of merged regions are covered by tests only. Skinned cut-outs were not drawn.

### Stage 9B results

Cache schema 90, assembly settings 29 (28 names the pushed merge that thins its voxel source), 30 since merged voxels follow the materials' cut-outs, 32 since thinned voxel sources keep their cover, 33 since they also keep their normals at hard edges, 34 since a voxel keeps the texture coordinate its material reads, USD material manifest 31.

**The format.** `CLodJointName` is slot (10 bits) and joint (22 bits). A cluster record has the slot of its bones in the upper bits of its bone list offset, a
placement has `skinBase`. No record grew. The decoder refuses a cluster that lists a bone of another slot, and the encoder never writes one.

**The runtime.** An object has one `SkinnedAssemblyPlacementGPU` for each slot, one after another, the count in the first. Its skinning row is
`65,536 + index of the first record + skinBase + slot of the cluster`. Animated instances take neighbouring rows of `SkeletonManager` the same way.
An object with one skeleton is a run of one in the same code. The wind finds rows and visible skeletons by that record too, no longer by transform:
two skeleton types under one transform wrote the same row before. Rigid objects have no row any more.

**The import.** A skeleton without a bind joint starts a slot if it has an animation of its own or, under wind, a trunk group in its wind data (`unreal:dynamicWind:data`).
Two such skeletons are needed, else all is one skeleton as before. What follows a skeleton is joined to the one placed nearest to it in the stage's tree, then in space.
Two equal trees share the skeleton artifact and all parts. Assets with several trunks or several animations therefore get several slots now, and
their placements no longer merge across them (that is 9C).

**Culling took the rest pose before.** Clusters outside an assembly were culled with the type's resting row and drawn with the object's. All paths take the
row from one function now.

**Measured on the CPU.**

| Test asset (`tools/make_two_trees.py`) | Slots (joints) | Placements, parts | Merged nodes | Open at the top |
|---|---|---|---|---|
| one tree | 1 (8) | 29, 29 | 3 | 0 |
| two trees of different types | 2 (12, 8) | 74, 46 | 10 | 0 |
| two equal trees, one turned by 90 degrees | 2 (8, 8) | 58, 29 | 6 | 0 |
| two rigs with an animation each | 2 (12, 8) | 74, 46 | 10 | 0 |

Compiled shaders, 3,519 variants before and after: 2,327 are the same to the byte. The rest, in DXIL instructions:

| Shader | Change |
|---|---|
| Mesh shader raster | 205 skinned variants +28 (1.0 to 1.4%, one more buffer load); the 1,022 others are unchanged |
| Compute raster | +20 to 31 (0.7 to 1.9%) |
| Cluster and node culling | +0.2 to 6.8%; the largest is the pass for skinned voxel leaves |
| Wind simulation | +329 (21%), nearly all in a branch that a slot without a transform of its own skips |
| Wind skin cache | +1.7 to 5.8% |

Static counts say little about time; the measurements are below.

**Trees beside animated rigs** (joined with the motion work, 2026-12-31). What motion answered by object is answered by skeleton:

- *Row:* the wind writes no row for a skeleton it does not move. `ClodHostSkinningRow` then takes the skeleton's own row from its placement record.
- *Reach:* it is stored with the row (`ClodHostSkinReach`), and a node is tested by the reach of each skeleton whose bones it has. Before, a rig in an object with
  wind was culled as if only the wind moved it. A node whose bones are all at rest is now culled by its bind sphere.
- *Rays:* a mesh is posed by clips if one skeleton is. Beside raster, rays draw the clusters of its trees and raster those of its rigs (`CLodClusterPosedByClips`).
- *CPU:* a skeleton with wind groups and a clip is moved by the wind alone. It rests on the CPU and is computed once.
- *Import:* clips are read for skeletons without wind data also if the wind moves others. Before, one tree dropped every animation of the asset.

**Limits.** Coarse culling takes the whole object's bounds if it has several slots. Wind geometry is still traced at rest.

**On the GPU (2026-12-31).** Two trees of different types, two equal trees, two animated rigs, a rig beside a tree, and a rig, a tree and a wind tree with a clip in
one asset. Seen in pictures near, at 45 m and at 110 m: each tree sways in its own phase, the one placed turned bends downwind, raster shadows follow, each rig
plays its own clip. Rays pose the rigs and trace the trees at rest. No GPU errors.

The GPU found two bugs the CPU tests had missed:

- The passes that shade did not declare the placement table, which the row of a skeleton now needs. The frame graph refused to build.
- The compute raster looked bones up by their full name. Merged leaves of every slot but the first stood still.

**What one skeleton pays.** Medians, the build before and this one alternating, 64 copies in view:

| Pass, ms | One tree | Whole pine at 100 m |
|---|---|---|
| Culling, at rest | 0.163 to 0.166 | 0.492 to 0.503 |
| Shadow culling, in wind | 0.204 to 0.213 | 0.491 to 0.487 |
| Compute raster, at rest | 0.021 to 0.022 | 0.041 to 0.042 |
| Voxel raster, at rest | 0.012 to 0.012 | 1.262 to 1.266 |
| Wind simulation, at rest | 0.029 to 0.029 | 0.122 to 0.123 |

Opaque culling at rest is about 2% slower for the small tree in each of three launches, so that is small but real; for the pine, the two launches overlap. Shadow culling moved
between -2 and +4%, most rasters by 0 to 2%. The wind's pass that builds its commands read 0.025 to 0.028 ms instead of 0.006 in two of three launches of one of four poses; the
cause was not looked into. No load stood out that a run of one could skip: the old code read the row for each cluster too. The pine keeps one slot, and its import gives the same nodes and errors.
Of the assets at hand only the five made ones have several slots, judged by their USD text; the Norway spruce is binary and was not counted.

**Skyrim, before and after the merge.** Pictures of the same moves, raster and path traced: no odd tile in 33 comparisons each. Three loads at radius 100 took 3.8, 3.9 and 4.2 s before
and 3.7, 3.9 and 4.4 s after. In the flight, one launch each, all passes together took 2.445 ms on both sides; the first culling pass went from 0.095 to 0.100 ms.
The cold preprocess for schema 90 took 11.7 minutes. The pack is 12 GiB now, because 34 GiB of older builds were left out of it.

### Stage 9V: the cost of drawing voxels

**Where it stands (2026-12-31).** 72 x 72 of `pine_4`: the voxel raster takes 1.7 to 3.6 ms (8.5 to 15 before), voxel shadows at rest 0.01 ms, in wind 0.6 to 3.2. Whole pines cost 12 to 23 ms still: 1.4 to 3.0 million clusters
of about 20 cubes, most behind others. Culling's lists grow on demand, so near trunks no longer vanish, and leaves of other levels are not listed, which halves its first pass on whole pines. Open: occlusion tests of voxel leaves
(measured, not committed), a GPU hang seen once, shading of voxel pixels, a run in Skyrim. Details: `voxel-raster-optimization-experiments.md`, `culling-optimization-experiments.md`.


The owner asked for this on 2026-12-31. Raster and shading get very expensive when many voxels are visible, most of all when a forest of the pines is seen from the air. Those measurements are from
before merged trees, which made distant voxel trees much simpler, so the first step is to measure again.

**Goal.** Find where the time goes today, then cut it as far as possible in such a scene, first of all in the voxel raster (`voxelSoftwareRaster.hlsl`, whose time is the DDA trace of the cubes), then in shading.
**When.** After skeleton slots, cut-out voxels and even thinning are merged: each changes the voxels or this shader. Before the last complete gate. Voxel transparency stays a design pass of its own.
**How.** A fixed aerial view of a forest, NVPerf for the bottleneck, the statistical sampler for times, and shader hot reload in one session wherever no C++ changes. Brief: `VOXEL_COST.md`.

### Voxel levels of merged meshes

**Built on branch `clod-tree-levels`, compared offline and, for both small pines, by pictures on the GPU; near levels (30 to 40 m) and frame times are still to be judged.** Raster and culling cost of whole trees came from their voxel nodes: 8 children each, cut off at
512 cubes, so small, each on a grid of its own, and 2 to 5 times coarser than what they replaced. The same merge now makes levels of voxels for every asset with voxels, as the triangle merge does for triangles. Nothing asks what the asset is.

**The merge** (`BuildVoxelLevels`, `ClusterLODMergeHierarchy.cpp`):
- Widths rise by 1.41. At each, whatever has an error under width / 1.2 is divided in space into regions of at most 200 voxels in radius (`voxelRegionRadius`). Seen at a pixel a voxel, the far side of such a region is then at most
  1.43 times as far as the near side, one step. `pine_4` becomes one region at 0.16 m: 1 pixel a voxel at its near side when it takes over at 150 m, 0.77 at its far side.
- A region is voxelized from its source triangles, on a lattice through the asset's origin that all nodes share. It replaces its children if it pays (`VoxelMergePays`), or else the next width asks again.
  It must be 1.25 times cheaper, in cubes: one a cube or triangle, 64 a cluster, 64 a leaf or portal; the clusters and leaves that both have are left out (see "The last levels" below). It may take `voxelMergeBytes` for each unit it saves, and half of its children's bytes on top.
- *Until builder revision 15* most fine widths were refused before a ray was traced, by an estimate (`VoxelMergeCouldPay`), and others after 8 rays a cell. The estimate is gone: see "Merged levels" in [clod-voxel-rays.md](clod-voxel-rays.md). What stays takes 64 rays in an assembly, up to 512 in nodes of few cells, and 8 in a region.
- What a node replaces is divided into sets of at most 16 targets. Every cluster refines into one set, so a set that waits for pages keeps only its own clusters.
- A portal enters its part at the coarsest cut whose error is under its node's. The node's sphere and error alone decide which of the two is drawn.
- Items without voxels merge by the triangle loop beside them, so a mixed asset has two tops. In the pines that is one item, drawn by its portal up to 100 m. Not changed.

**One bone a cube** (`ShareBones`). All cells of a cube follow its heaviest bone if the skeleton's stand-in poses (each joint turned by 0.25 rad) move none of them more than `voxelBoneStray` voxels from where its own bone does; then the cubes
of a block of 4 x 4 x 4 in the same way. No bound uses the 0.25 rad: cluster spheres move by the bones that the cubes have. A test poses joints by up to 180 degrees.

**Superseded 2027-01-01 by [clod-voxel-rays.md](clod-voxel-rays.md):** which cells are drawn is now measured with rays. What this section says of closing surfaces, of four cells a cube (`voxelCellsPerCube`), of rays a cell and of 8 rays in regions
describes builder revisions 14 and 15 and stays for the figures.

**Thinning by cubes** (`ThinByCubes`, `VoxelThinning.cpp`; for a part's own levels too, see "One thinning for all voxel levels" below). Cells that close a surface stay. Of the others, as many stay as their coverage adds up to, in cubes of four or more (`voxelCellsPerCube`). Foliage keeps its number of cells within 0.2% and takes 2.6 to 4 times fewer cubes.
- *A surface* is a cell that hides at least half of what is behind it, or one of two neighbouring rows of five cells, seen along an axis, that together hide as much as a whole cell (`CloseSurfaces`). What a cell hides along an axis is asked of the rays along that axis (revision 15). Of two such rows one cell stays, in the cube that is fullest. What is a cell wide or more
  hides that much wherever the grid cuts it. Nothing asks for the material.
- *Why rows.* The first version looked at single cells. `pine_q`'s trunk at the width drawn at 280 m (0.24 m) is four cells side by side with a coverage of 0.3 to 0.5 each: 162 cells, none of them over a half. 20 of its 40 cubes were due 1.3 to 1.8 cells,
  less than the three that were asked for, and were skipped. On the GPU that was a trunk with gaps several rows high.
- What a surface takes beyond its coverage is not taken from later cubes. When it was, the thin branches beside a trunk went missing.

**Results,** before and after, one asset seen from the side, 1080 lines, a threshold of 1 pixel:

| Distance | `pine_4` clusters | cubes | `pine_q` clusters | cubes |
|---:|---:|---:|---:|---:|
| 30 m | 4,549 to 3,973 | 43,367 to 31,452 | 4,712 to 4,321 | 72,485 to 55,236 |
| 50 m | 883 to 199 | 43,823 to 21,816 | 942 to 211 | 55,034 to 23,358 |
| 100 m | 109 to 35 | 8,374 to 3,628 | 187 to 38 | 10,219 to 3,889 |
| 140 m | 27 to 22 | 2,747 to 1,942 | 120 to 19 | 6,890 to 1,915 |
| 200 m | 25 to 9 | 2,448 to 927 | 64 to 11 | 2,423 to 985 |
| 280 m | 25 to 5 | 2,448 to 493 | 60 to 8 | 2,079 to 520 |
| 400 m | 23 to 4 | 2,306 to 263 | 36 to 4 | 1,025 to 272 |
| 600 m | 23 to 3 | 2,238 to 123 | 36 to 3 | 957 to 139 |

*The whole pine*, from the side, 1600 lines, 1 pixel, one tree alone (before: the old builder):

| Distance | Cubes | Clusters | Voxels |
|---:|---:|---:|---:|
| 40 m | 298,969 to 239,112 | | 982,620 to 1,019,143 |
| 100 m | 86,388 to 27,109 | 2,070 to 245 | 213,845 to 143,980 |
| 200 m | 26,319 to 6,524 | 1,390 to 62 | 60,647 to 32,733 |
| 400 m | 6,130 to 1,383 | 503 to 15 | 11,116 to 7,536 |

- By step, `pine_4` at 200 m: the merge 19 clusters and 1,909 cubes, shared bones 18 and 1,738, thinning 13 and 1,016, blocks and a stray of 2 voxels 10 and 872, closed surfaces 9 and 927.
- **A forest from the air,** 4,098 trees past 100 m, each turned at random: cubes 11.4 to 3.1 million with `pine_4` and 13.1 to 3.7 with `pine_q`; clusters 113 to 33 thousand and 299 to 42; rectangle pixels within 1%.
- **On the GPU**, before surfaces were closed (72 x 72 `pine_q`, at rest, aerial, 2560 x 1600): voxel raster 4.45 to 2.13 ms, first culling pass 0.70 to 0.52. Of the raster about 1.1 ms went with cubes and 0.7 with pixels, and nothing measurable with clusters.
- Inner nodes visited at 15 m: 1,351 to 1,380 in `pine_4` and 1,410 to 1,186 in `pine_q`; at 50 m both fall from about 1,300 to 33.
- **Assets that are no trees.** 800 `rocks` at 66 m: 30,610 to 1,293 clusters; at 196 m, 401 to 78. At 36 m, 2.7 million triangles and 21 thousand cubes become 0.19 million and 473 thousand. 400 `canopy` plants at 69 m: 20,696 to 903; at 199 m, 200 to 61.
- The triangle branch is the same: triangles, clusters, portals and pages of both pines at 10 to 800 m.
- Skyrim's 6,445 merged regions hold no voxel items today (preprocess logs of 2026-12-27), so nothing changes there.
- Regions of one width share few places: 1.05 to 1.19 cubes a place in `pine_4`, all of different bones or materials, 1.00 in `rocks` and `canopy`.
- **Import:** `pine_4` 216 to 219 s and 16.4 to 13.5 GB, `pine_q` 288 to 406 s and 32.3 to 18.4 GB, `rocks` 10 to 63 s (450 MB more on disk), `canopy` 3 to 23 s (85 MB more). One run each, and the same program differs by a tenth or more between runs.
  Beside a program without closed surfaces, run right after: `pine_4` 178 s and `pine_q` 379 s. The step itself takes 11 s of thread time in `pine_q`; where the rest of the difference goes was not looked for.
  The whole pine (1,666 placements, 614 million triangles) takes 2,001 s from cached parts and 19.4 GB, on 18 of 24 cores below normal priority with builds beside it. The old builder took 1,477 s and 31.7 GB on all.
  From an empty cache, parts and textures included, it takes 2,804 s and 21.9 GB on 12 cores under a limit of 32 GB, and gives the same CLod files byte for byte.

**Where the picture can be worse** (`CLodEval voxel-outline`, mean of turns by 25, 70 and 145 degrees). From 140 to 400 m the outline has 1.19 to 1.28 times the area of the triangles', 1.21 to 1.28 before, and from 20 degrees above 1.25 to 1.38, 1.26 to 1.40 before. Worse are:
- Small gaps in what is solid, `pine_q` at 140, 200, 280 and 400 m: 20, 11, 6 and 4 pixels of about 5,000, 2,450, 1,240 and 600, where there were at most 2. Nearly all are in the crown. `pine_4` has as few as before.
- Trunks at 600 m, thinner than a voxel there: 1.75 to 2 times as wide as the triangles', 1.3 to 1.5 before.
- The error of single pixels rises a little, since fewer and larger cubes stand for the same foliage.

*The whole pine* is closer to its triangles than its quarter: from 100 to 600 m the area is 1.07, 1.08, 1.10 (200 m), 1.13 (280 m), 1.14 and 1.17 times theirs, and 1.08 to 1.23 from 20 degrees above. Its foot is 1.3 times as wide at 280 m and
1.6 at 600 m. Gaps in what is solid: 21, 15, 3, 2, 1 and 1 pixels at 100, 140, 200, 280, 400 and 600 m. There are no such figures of the old builder.

**One thinning for all voxel levels** (builder revision 14; entries with voxels are rebuilt, those without stay). A part's own levels, its tail, grass and the trial that decides whether a group may be voxels follow the rule of merged levels too.
Before, they kept as many cells as the coverage adds up to, evenly, without regard for surfaces. Two things changed in the rule:
- What a refined group is due is drawn in it, since it is replaced alone: nothing is carried from one into the next. What is left at its end goes to the cube with most coverage left, and no group is without a cell.
- The tail of a part starts from the cells before thinning. Those that are drawn leave places out now, and levels made from them lost up to a fifth of their area.

The trunk part of the pines, cells and cubes of all groups of a width, and how much of the bare trunk (1.5 to 6 m up, three turns, without its edges) is see-through:

| Width | Cells | Cubes | See-through |
|---:|---:|---:|---:|
| 0.038 m | 42,329 to 49,194 | 9,585 to 8,758 | 12.6 to 5.0% |
| 0.051 m | 10,714 to 12,850 | 2,557 to 2,349 | 11.9 to 3.2% |
| 0.061 m | 7,142 to 8,497 | 1,821 to 1,592 | 11.4 to 2.5% |
| 0.092 m | 3,007 to 3,490 | 954 to 752 | 10.3 to 0.9% |
| 0.138 m | 1,229 to 1,410 | 489 to 347 | 11.3 to 1.4% |
| 0.206 m | 500 to 563 | 215 to 124 | 16.9 to 5.8% |

- **The table looks along good directions only** (25, 70 and 145 degrees). On the GPU, 12 degrees off an axis of the trunk's grid, 8% of the trunk was see-through at 100 and 140 m, in a slit down its middle. That is fixed in revision 15, below.
- *The outline of a closed trunk is wider.* In the lowest fifth of both pines it has 1.17, 1.25 and 1.34 times the area of the triangles' at 100, 140 and 200 m, and 1.10, 1.14 and 1.20 to 1.23 before. Merged levels, which were closed already, have 1.33 to 1.36 at 280 m.
- *The limit on cells* (`VoxelsFit`). The first voxel level of a part may have as many cells as its source has vertices, and takes wider voxels until it does. Cells that only close a surface do not count: with them the trunk's first level had 49,194 of 48,235
  and became a tenth wider, and with it every coarser one, which was then drawn 5 m further out. Two bounds hold: the level takes no more cubes than the coverage alone asks for, taken evenly along the curve as before, and no more than one and a half times the limit.
- *Thin posts.* A post from 1.4 cells wide on is drawn in its every row. One that is just a cell wide and stands between the lines can miss a row in twenty, since no two cells beside each other fill it.
- *Grass* (made-up tufts of three cards in one cell, 200 to 50,000 of them): 1 to 32% more cells, most where it is dense, in 5 to 37% fewer cubes. Thin grass keeps its cells but in fewer, fuller cubes. Not seen in a picture yet.

**Each axis asks its own rays** (builder revision 15; entries with voxels are rebuilt; superseded by [clod-voxel-rays.md](clod-voxel-rays.md), where walls between two axes are closed too). A cell's coverage is the share of its 8 rays that hit, and 4 of them go along x, 2 along y and 2 along z (`GenerateCellRays`). So a wall facing y hid 0.25 to 0.4 by this measure where one facing x hid 0.5,
and two such rows beside each other did not add up to a whole cell. Now a cell also keeps what it hides along each axis (`VoxelCell::hides`), and `CloseSurfaces` asks that. A cell without such rays is judged by its coverage. It holds for every voxel mesh, and nothing asks for the material.

See-through share of the bare trunk, before and after, from the GPU's camera (offline): `pine_4` 7.5 to 0.3% at 100 m, 7.2 to 0.3% at 140 m, 6.5 to 1.2% at 200 m; `pine_q` 3.3 to 0.2% at 200 m. Over 16 directions at 100 m the mean goes from 3.5 to 0.3% and the worst from 17 to 1.1%.
The trunk is as wide as before within 1%, `pine_q` at 200 m 8% wider.

Cubes after against before, one asset seen from the side, 1 pixel, 1080 lines:

| Distance | 15 m | 20 | 27 | 30 | 36 | 42 | 50 | 60 | 63 | 70 | 80 | 100 | 125 | 140 | 170 | 200 | 280 | 400 | 600 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `pine_4` | 1.29 | 1.28 | 1.16 | 1.04 | 1.04 | 1.02 | 1.03 | 1.02 | 1.04 | 1.04 | 1.05 | 1.06 | 1.08 | 1.07 | 1.07 | 0.99 | 0.99 | 1.00 | 1.01 |
| `pine_q` | 1.39 | 1.36 | 1.18 | 1.07 | 1.02 | 1.04 | 1.02 | 0.96 | 1.05 | 1.04 | 1.05 | 1.05 | 1.06 | 0.99 | 0.99 | 0.99 | 1.00 | 1.00 | 0.99 |

- *Far away it is the trunk:* 78 and 85% of the added cubes at 100 m, 91 and 79% at 125 m, and hardly anything in the merged crown (1 to 2% more cells).
- *Near it is the crown,* and none of it the trunk. In `pine_4` the needles add 74% of the cubes at 15 m and 58% at 20 m, the bark of the boughs the rest. Needles hide little (7 to 17% of their cells hide half or more), so this is not a surface that was open, but rows that happen to add up.
- *What is drawn there.* In the levels of a bough, the cells of the needles that stay are 1.45 to 1.8 times what the coverage of all its cells adds up to, 1.05 to 1.23 before; the finest ones 1.26 to 1.33, 1.16 to 1.2 before. Bark of the boughs: about 1.3, 1.16 to 1.19 before.
  The covered area of the picture grows by 7% (`pine_4`) and 10% (`pine_q`) at 15 and 20 m, 4 and 2% at 100 m, 6 and 3% at 125 m. So near crowns get denser; whether they get brighter is to be seen on the GPU.
  Against the triangles (`voxel-outline`, 15 and 20 m) that is closer than before, 0.90 to 0.99 of their area in `pine_q` and 0.77 to 0.83 in `pine_4`, whose remaining triangle parts are not counted. But the lowest fifth goes from 1.05 to 1.13.
- *If near crowns cost too much or look wrong:* ask for closed rows only in a level whose cells hide enough on average, say 0.3. Not built. Needles average 0.21 to 0.28 in the levels of a bough, bark and trunk 0.32 to 0.45 in the levels drawn near. It would save most of the needles' share at 15 and 20 m and keep that of the bark.
  But the average also falls where a solid thing gets thinner than a cell: the trunk has 0.29 at 0.28 m and 0.23 at 0.42 m, and merged bark 0.26 to 0.29. Merged levels would have to keep the rule as it is. No other mark in the builder separates them: no material of the pines is cut out by its opacity, and being double-sided is stated for a mesh, needles and bark together.
- *Walls between two axes stay partly open.* A wall at 45 degrees crosses two cells of a row, and what each hides is taken to lie anywhere in it, so together they seem to let some through. 11% of the rows stay open with 8 rays and some with any number. What the rule does promise is that of two neighbouring rows one is closed: always with 384 rays,
  and with 8 rays but for 4 pairs in 400 rows. A single sheet at 45 degrees therefore lets some light through; a trunk, which has more behind it, at most 2.5% from its worst direction.
- *Test:* `ClosedWalls` (`clodvox6_findings.cpp`): walls facing all six ways, a trunk along each axis from 16 directions, walls between two axes. It fails with the old measure, with any two axes swapped, and with an axis's hits set against all rays.
- *Import:* `pine_4` 250 s and 14.3 GB, `pine_q` 812 s and 17.9 GB (both ran side by side). The whole pine: below.

**The last levels** (also builder revision 15, `VoxelMergePays`). The gain of 1.25 was asked of the whole cost. A node has at least a cluster and a leaf for each material, so with three materials both sides carry 384 and with four 512, whatever their cubes.
Logged in `pine_q`: 138 cubes to 68, 31, 17 and 13, at 0.68 to 1.93 m, cost 650 against 580 to 525 and were all refused for the gain, never for the bytes. Its next level was 2.7 m. The whole pine went from 0.65 m straight to 3.66 m, and its coarse shadows drew 173 cubes a tree.
- *Now* the clusters and leaves that node and children both have are left out, and the gain is asked of the rest. A node with no more of them than its children is judged by its cubes, and what it has more counts in full. The limit on bytes is as before.
- *No chains:* a level must save at least 16, a quarter of a cluster (the gain on one). So 27 to 13 cubes is refused and 27 to 9 is made.
- *Test:* `CoarseLevels` (`clodvox6_findings.cpp`), 96 clumps of four materials. With the old rule no level lies between 1.1 and 12.3 m. It fails then, and also without the least saving.

Cubes and clusters by the limit on a cell (1 pixel at 1080 lines is 1.07 mm a metre), old pine `m48` or `whole2`, revision 14, revision 15:

| Limit, m | Distance | `pine_4` | `pine_q` | whole pine |
|---:|---:|---|---|---|
| 0.50 | 468 m | 123/3, 122/3, 123/3 | 272/4, 273/5, 274/5 | 349/5, 345/6, 342/6 |
| 0.70 | 655 | 123/3, 122/3, 64/3 | 139/3, 140/4, 138/4 | 175/3, 173/3, 170/4 |
| 0.90 | 842 | 123/3, 122/3, 64/3 | 139/3, 140/4, 68/4 | 175/3, 173/3, 170/4 |
| 1.0, 1.2 | 935, 1,122 | 123/3, 122/3, 27/3 | 34/3, 140/4, 31/4 | 175/3, 173/3, 72/4 |
| 1.4, 1.65 | 1,309, 1,543 | 11/3, 12/3, 27/3 | 34/3, 140/4, 31/4 | 35/3, 173/3, 36/4 |
| 2.0, 2.5 | 1,871, 2,339 | 8/2, 12/3, 9/3 | 34/3, 140/4, 13/4 | 35/3, 173/3, 36/4 |
| 3.0, 3.5 | 2,806, 3,274 | 4/1, 12/3, 9/3 | 5/1, 8/4, 13/4 | 13/2, 173/3, 14/4 |
| 4.0, 5.0 | 3,742, 4,677 | 4/1, 5/2, 5/2 | 5/1, 5/3, 5/3 | 13/2, 11/3, 11/3 |
| 6.0 | 5,612 | 4/1, 5/2, 5/2 | 5/1, 5/3, 5/3 | 4/1, 11/3, 11/3 |

- Levels of the pines nearer than these are the same file for file with the old rule. `rocks` and `canopy` gain one level: 30 cubes in place of 68 from 2.9 m, and 23 in place of 49 from 2.0 m.
- *Left over:* `pine_4` draws 27 cubes at 1.4 to 1.65 m where it drew 12, as the level of 13 no longer saves enough. Above 3 m there are two to three clusters where the old pines had one, since a material now keeps at least one cell.
- **Every table of distances goes on to 5,612 m from now on** (842, 1,122, 1,309, 1,871, 2,806, 3,742 and 5,612 m: cells of 0.9 to 6 m). Sun clips draw these levels at any distance, and the tables here ended at 600 m, which is why nobody saw them go.

*The whole pine at revision 15,* against revision 14, 1080 lines: cubes 1.39 at 15 m (564,117 to 784,299), 1.35 at 20, 1.11 at 27, 1.02 at 30 and 36, 1.03 at 42, 50, 60, 1.03 at 70 and 100, 1.07 at 125, 0.96 at 140, 0.92 at 170, 1.02 at 200 to 280 m, 1.01 at 400 m. Clusters 2,244 to 1,374 at 36 m, else within 11%.
Import: 2,889 s with other imports beside it, 22.1 GB, 2,921 MB. Disk: `pine_4` 16 and `pine_q` 23 MB as before, `rocks` 537 to 584 MB (from closing surfaces, not from this rule), `canopy` 147 to 121 MB.

**Each place is drawn once** (`DrawPlacesOnce`, `ClusterLODVoxelOnly.cpp`; also builder revision 14). Materials are thinned one by one, and closing surfaces kept the same rows for needles and bark, so both had a cell in the same place and only one of them was seen.
Now one of them draws it: in each cube, along the curve, the material that is owed most. Each is owed its share of the cells kept there, and at most 4 cells carry over to the next cube, none to another refined set. No cell is added and no place is lost, so the outline is the same.
It holds for merged levels. A part's own levels still draw such places twice, since their materials are voxelized on grids that do not line up.

Share of bark among the nearest merged cells, seen from the side (`CLodEval voxel-limits`): the merge with shared bones alone, with one thinning, and with each place drawn once:

| Distance | `pine_4` | `pine_q` |
|---:|---|---|
| 60 m | 15.3, 15.7, 17.5% | not measured, 15.9, 17.4% |
| 100 m | 14.5, 13.7, 16.3% | not measured, 15.6, 17.1% |
| 140 m | 13.9, 13.6, 16.1% | 15.9, 15.1, 17.3% |
| 200 m | 12.6, 11.7, 14.2% | 13.1, 11.8, 13.6% |
| 400 m | 7.7, 8.7, 11.8% | 12.3, 11.2, 14.0% |

What is right in this measure is not known; no picture has been taken.

**Results of revision 14,** against the merged levels before it (`voxelMergeBytes` 48, parts thinned evenly), one asset seen from the side, 1 pixel. Ratio of cubes:

| Distance | 15 m | 20 | 27 | 30 | 36 | 42 | 50 | 60 | 63 | 70 | 100 | 140 | 200 | 400 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `pine_4` | 0.77 | 0.71 | 0.93 | 0.96 | 0.96 | 0.95 | 0.96 | 0.95 | 0.96 | 0.96 | 0.94 | 0.91 | 1.00 | 1.00 |
| `pine_q` | 0.74 | 0.72 | 0.83 | 0.87 | 0.92 | 0.95 | 0.96 | 0.97 | 1.10 | 0.97 | 0.95 | 1.00 | 1.00 | 1.00 |

- At 63 m `pine_q` is the one distance with more: 8,938 to 9,846 cubes. The cause was not looked for. At steps of 1 m from 24 to 75 m nothing else was over 1.02.
- At 36 m `pine_q` draws more clusters, 455 to 488, and more pages, 175 to 214; `pine_4` fewer, 382 to 343 and 144 to 134.
- *Outline,* area against the triangles' at 100, 140, 200, 280 and 400 m: `pine_4` 1.18, 1.21, 1.24, 1.21, 1.26 (1.17, 1.19, 1.22, 1.21, 1.26 before); `pine_q` 1.17, 1.20, 1.22, 1.24, 1.28 (1.16, 1.19, 1.21, 1.24, 1.28 before).
- *`rocks` and `canopy`* have one material each, so only the thinning and the limit of 60 bytes show. `rocks` takes 537 MB, 473 before, for more nodes in its three finest levels, which gain little: at 27 m 4 to 7% fewer triangles, at 37 m 5 to 10% more (the camera stands up to a metre apart). At 66 m it has 1,333 clusters and 151 thousand cubes, at 196 m 81 and 8.9 thousand.
  `canopy` takes 147 MB and has 966 clusters at 69 m and 69 at 199 m.
- *Import,* 12 cores below normal priority, one run each: `pine_4` 257 s and 13.3 GB, `pine_q` 597 s and 16.9 GB, `rocks` 121 s and 8.7 GB, `canopy` 86 s and 6.3 GB. Other builds ran beside some of them, so the times do not compare with those above.

*The whole pine,* from an empty cache, against the merged levels before. Both caches were read by the same `CLodEval`. From the side, 1 pixel, **1600 lines** (at 1080 lines the same levels are drawn at 0.675 of the distance):

| Distance | Cubes | Clusters | Pages | Inner nodes |
|---:|---:|---:|---:|---:|
| 15 m | 1,782,007 to 1,240,640 (0.70) | 23,756 to 19,576 (0.82) | 7,757 to 7,063 (0.91) | 5,242 to 5,424 (1.03) |
| 20 m | 969,319 to 711,372 (0.73) | 17,516 to 15,467 (0.88) | 5,817 to 5,574 (0.96) | 4,499 to 5,254 (1.17) |
| 30 m | 422,813 to 320,519 (0.76) | 12,300 to 11,961 (0.97) | 3,858 to 3,759 (0.97) | 3,745 to 4,866 (1.30) |
| 40 m | 239,112 to 191,126 (0.80) | 7,829 to 7,542 (0.96) | 2,638 to 2,404 (0.91) | 3,036 to 3,821 (1.26) |
| 50 m | 153,154 to 131,228 (0.86) | 2,602 to 2,824 (1.09) | 1,484 to 1,191 (0.80) | 2,525 to 3,064 (1.21) |
| 60 m | 91,896 to 87,621 (0.95) | 951 to 1,005 (1.06) | 375 to 342 (0.91) | 497 to 628 (1.26) |
| 70 m | 62,804 to 61,577 (0.98) | 583 to 565 (0.97) | 133 to 133 (1.00) | 88 to 88 (1.00) |
| 80 m | 50,886 to 50,240 (0.99) | 478 to 464 (0.97) | 113 to 113 (1.00) | 77 to 81 (1.05) |
| 100 m | 27,109 to 26,674 (0.98) | 245 to 240 (0.98) | 65 to 63 (0.97) | 47 to 47 (1.00) |
| 140 m | 13,742 to 13,400 (0.98) | 124 to 126 (1.02) | 37 to 34 (0.92) | 30 to 26 (0.87) |
| 200 m | 6,524 to 6,845 (1.05) | 62 to 65 (1.05) | 17 to 19 (1.12) | 16 to 20 (1.25) |
| 280 m | 3,027 to 2,968 (0.98) | 31 to 29 (0.94) | 10 to 8 (0.80) | 13 to 11 (0.85) |
| 400 m | 1,383 to 1,356 (0.98) | 15 to 15 (1.00) | 7 to 5 (0.71) | 10 to 8 (0.80) |
| 600 m | 694 to 686 (0.99) | 9 to 9 (1.00) | 6 to 4 (0.67) | 9 to 7 (0.78) |

- No distance has over 10% more cubes or clusters here. At 200 m it takes 19 pages in place of 17. At 1080 lines, measured at the same distances: 19 pages in place of 17 at 140 m, and 6 clusters in place of 5 at 600 m.
- The traversal visits up to 30% more inner nodes up to 60 m: fewer fine levels are merged now (68.5 to 23.3 MB in levels under 0.03 m), probably since parts cost less by themselves.
- *Outline* from the side at 100, 140, 200, 280, 400 and 600 m: 1.07, 1.09, 1.12, 1.12, 1.15 and 1.17 times the area of the triangles', 1.07, 1.08, 1.10, 1.13, 1.14 and 1.17 before.
  *Foot:* 1.18, 1.25, 1.35, 1.31, 1.21 and 1.58, and 1.10, 1.14, 1.19, 1.32, 1.21 and 1.58 before. Up to 40 m the trunk is triangles, which this figure leaves out.
- *Holes* in what is solid, pixels of three turns together: 73, 39, 10, 9, 4 and 1, and 64, 46, 10, 5, 4 and 2 before. In the lowest two fifths 10, 8, 0, 2, 2 and 0, and 11, 8, 4, 1, 2 and 0 before. So this measure hardly sees the trunk. The trunk part is the one of the small pines, byte for byte, so the table of its see-through share above holds here.
- *Bark of the branches* among the nearest merged cells at 60, 80, 100, 140, 400 and 600 m: 17.7, 16.2, 16.8, 16.0, 13.4 and 16.2%, and 15.3, 14.1, 14.3, 13.0, 9.6 and 9.0% before.
- *Import:* 1,934 s and 22.0 GB on 12 cores, 2,853 MB. From an empty cache before: 2,804 s, 21.9 GB and 2,891 MB. Why it is faster was not looked for. The tree's own file, which holds the merged levels, falls from 110 to 64 MB.

Tried and left out: closing every row that hides 60% by itself. It costs 4% more cubes and 7% more voxels and closes about half of the gaps in the trunk's middle.

Look along turned views only. Along an axis of the grid every cube shows one face, which flattered the old levels: 1.11 at 0 degrees, 1.24 at 25, 1.28 at 45 (`pine_q` at 200 m).

**Open figures:**
- *`voxelMergeBytes`: 16, and 60 in assemblies, provisionally. Open for the owner: it trades disk for near levels.* `rocks` grows from 473 to 537 MB with 60 and gains little by it. It was 48 until parts were thinned by cubes too: their levels got cheaper, and the finest merged level of `pine_4` saves a unit for 54 to 58 bytes. The caller says which, because the builder cannot know how often a mesh is placed: a region is placed once, an asset any number of times, and its
  placements share the bytes. Before that, the pine's first useful width (0.028 m) needed 36 bytes a unit, the rocks' three finest 60, 50 and 28, the canopy's 48. Beyond 50 m the limits give the same levels. Nearer:

  | Bytes | `pine_4` 30 m: clusters, cubes, inner nodes | 40 m | `pine_q` 30 m | 40 m | 800 `rocks` at 36 m: clusters, triangles | Disk: `pine_4`, `pine_q`, `rocks` |
  |---:|---|---|---|---|---|---|
  | 40 | 4,549, 43,367, 1,317 | 417, 37,787, 251 | 4,547, 63,969, 1,078 | 577, 51,429, 449 | 14,504, 451,200 | 12, 17, 423 MB |
  | 44 | 4,451, 41,332, 1,132 | 459, 39,375, 312 | 4,359, 56,303, 697 | 504, 48,795, 267 | 11,513, 315,840 | 12, 26, 441 MB |
  | 48 | 3,973, 31,452, 156 | 331, 36,387, 45 | 4,321, 55,236, 594 | 459, 47,882, 139 | 8,658, 189,504 | 16, 34, 473 MB |

  Import times do not differ.
- *`voxelBoneStray`: 2, with blocks.* Clusters of four widths on both pines: 62 with 1 voxel and no blocks, 58 with 2, 47 with 2 and blocks, one or two fewer a width with 4. In a strong wind 99% of the voxels stray by under 0.17 of a voxel and the worst
  by 0.6; in a gale 0.57 and 2.1. At 4 the worst are 1.0 and 3.1.
- *Halved and doubled.* Before surfaces were closed, on `pine_4` and `rocks`, beyond 50 m: a cluster's cost, a leaf's cost and the gain change cubes by under 10%. A cluster's cost of 32, or 20 bytes, refuse the finest level. 80 bytes take 50% more disk for `rocks`.
  A radius of 100 gives up to 20% fewer cubes in some views and more in others; 400 gives `rocks` up to 1.6 times as many.

**Dropped:** a chain of whole-asset levels on top of the old nodes (a layer for trees), an entry by the median of the parts' errors, and 512 rays everywhere (the outline is the same within 0.005 and the import of `rocks` three times as long).

**Order, decided by the owner:** 9C is built, but only once the cost of culling, raster and evaluation is under control. This redesign comes first. 9C can hand the same merge the entities of several skeletons.

**Tests:** `MergeHierarchyTests` (`TestVoxelLevels`, `TestThinnedFoliage`, `TestThinSolids`, `TestClusterBones`, `TestMergedBones`, `TestLinkPages`, `TestEntryLevels`). Each of 16 planted mistakes fails one of them. No test fails without the fix for exceptions in nested loops (`TaskSchedulerManager::ParallelForImpl`): the crash was seen in an import only.

Merged meshes with voxels are rebuilt once (builder revision 13, then 14 and 15; the schema stays 91).

### Content

| Stage | Content | Size | Risk |
|---|---|---|---|
| 0 | Measure and decide | S | Low |
| 0b | Merges start at a suitable level of each part | S to M | Low |
| 1 | Terms, and one way to read a part | M | Low |
| 2 | Merged geometry as ordinary groups, on today's tables | M | Medium |
| 2b | Terrain in chunks that merge above | M | Low |
| 2c | Page requests only: links by member, small pool pages | M | Medium |
| 2d | Terrain without locked borders: chunks regrouped into one part | M | Low |
| 3 | The format | L | Medium |
| 4 | Roots load without their parts | L | Medium |
| 5 | Page identity after culling | L | High for ray tracing |
| 6 | Streaming by entry | L | High |
| 7 | Traversal over pages; delete the tables | L | **High** |
| 8 | Handles, release, one pool | M | Medium |
| 9 | Portals within portals; assets split into parts | L | Medium |

**Beside the stages** (owner, 2026-12-29): the page pool, CLAS, BLAS and micromaps take memory on demand since parts A to C of [gpu-memory-on-demand.md](gpu-memory-on-demand.md). Since part D, after stage 6, idle pages go after 60 s and one place decides who gives memory back first.
**One culling walk for raster and ray tracing** (done 2026-12-30: [clod-combined-culling.md](clod-combined-culling.md)) runs in Skyrim, voxels on, with the same lists as two walks. Culling costs 37% less than before still and 32% less moving; against two walks with the same cheaper levels, 21 and 23%. The study before it went around stage 7: before it, measure why one walk for both saves so little against two, since stage 7 rewrites traversal and its node record; after it, make
the combined phase clearly cheaper than both run separately.

**Stage 0. Measure and decide.**
- Time node traversal reading from a raw slab buffer, and cluster culling with links in place of group reads, on Zorah and a Skyrim view.
  Several launches per variant.
- Time directory writes into slabs that are being read.
- Count, over a session, how many named parts are ever opened and how long roots wait for part imports.
- Add these counts to `CLodEval`: parts per root and per group, dependencies per page, coarsest groups per part and their clusters.
- Fix the two defects in section 1.2, and write a test for the merged-sibling hole.
- *Go on if* culling is no slower than today within 2%. If not, stages 1, 2 and 4 still stand, and the study's one-block-per-mesh
  layout is the fallback.

**Stage 0b. The entry level, in today's builder.** Independent of everything else, and probably the best return for the effort.
- `ExtractClusterLODMergeCut` returns the part's cut at a given error; there is no way left to ask for its coarsest groups. The merge builder asks
  per item, by the rule of section 3.3, for both branches. The part's own caches do not change; merged roots are rebuilt.
- Try F at 0.1, 0.3 and 1, and record stored bytes, portals without a stand-in and triangles per cut (`merge-report`, `merge-census`).
- *Done when* the builder test still draws every item exactly once at any cut, images match at equal error, and stored size is agreed.

**Stage 1. Terms, and one way to read a part.**
- Put section 2 in the submodule as the glossary, and correct SARP's `merge_hierarchies.md`.
- Rename only what survives: node kinds, top node, placement, base, draw and template indices. Do not rename the slots, tables and chunk
  types that stage 7 deletes.
- Give the GPU group its own struct. Today it reuses CPU fields under other names.
- Move traversal and culling code shared by the compute path out of `workGraphCulling.hlsl` into headers.
- Route every group, segment, node and metadata read through one accessor header, and one C++ view.
- *Done when* compiled shaders match, or differ only where explained.

**Stage 2. Merged geometry as ordinary groups, on today's tables.**
- The merge builder writes each page-less group and its children as one group. Merged parts are rebuilt; other caches are not.
- Clusters need nothing else: the existing residency bit, parents and eviction apply. Remove the merge-child and proxy code.
- A group with portals gets its residency bit only when its pages and its parts' entry levels are in. Portals test that bit, and the shader no
  longer treats groups without pages as always resident. Requesting such a group loads those pages.
- Roots no longer pin their parts. Portals without a stand-in get their own request.
- Record a shadow dependency for a group waiting on parts, which nothing does today.
- Merged nodes with voxels keep today's layout, and its hole, until stage 3 moves kind and slot to the run.
- Parts are still registered with the root, so this saves pages, not table rows.
- *Done when* the merge builder's test still finds every item drawn exactly once at any cut, the sibling test passes, and settled images
  match.

**Stage 2b. Terrain in chunks that merge above.** Added while stage 2 ran: every full SARP rebuild waited for the one-mesh terrain.
- Build each chunk of a few cells as a part, and merge them with the ordinary builder. Whatever that builder lacks is added for any mesh.
- Settle overlap against locked borders by cracks, triangles and pictures.
- *Done when* a cold terrain build is much faster, images match near and far, no view has cracks, and load, memory and triangles are no worse.

**Stage 2c. Page requests only.** The [design](clod-page-requests-only.md) and its measurements.
- Count what is read again after eviction. Allow small pages in the pool.
- The merge builder writes one group per member set. A cluster hides, and a portal opens, on the state of the pages of the set's targets, and nothing waits for a whole
  merged group.
- Pin only the bases of held roots, and give what that frees to the pool.
- *Done when* every item is drawn exactly once at any cut with any pages missing, no new pixel is open, and culling is at most 2% slower or the trade is agreed.

**Stage 2d. Terrain without locked borders.** Locked borders cost triangles at every distance.
- Compare overlap, skirts, a grid hierarchy and regrouping offline; build the best one, and keep locked borders and overlap as options.
- *Done when* distant terrain takes fewer triangles, no view has holes, still or moving, and culling is no slower.

**Stage 3. The format.**
- Schema for all sections; packing rules; part index; part references with materials; links with targets in any part; validator. The loader writes part numbers into targets.
- Merge the assembly builder into the merge builder (section 3.7), with member sets for voxels and for surfaces with locked borders.
- Today's tables are filled from the new file by a loader, so the runtime does not change yet.
- `CLodEval`, the merger, the micromap baker, NIF, grass and terrain read the new file.
- *Done when* a preprocess gives the same clusters and errors as before, and settled images match.

**Stage 4. Roots load without their parts.**
- `MergedMeshAssetSource` stops waiting for part assets. The palette comes from the part references.
- CLod loads parts itself, from their file. Hosts stop holding part meshes. A target's part is registered when a page that names it loads.
- Palette materials are still registered with the root, because the merged stand-in uses the same slots.
- Portals on today's tables name a part's node, so an opened part is registered on demand and its portals are filled in then.
- Second merge level (off after 2c: pinned 680 to 220 MiB, but objects near a region's edge can be missing because a root is placed with its first
  region's cell). Load a root when any of its cells is near, bring one finer level in early, then measure again as default. Measurements are in
  [stage 2c's results](#stage-2c-results).
- *Done when* loading a root reads no other part's file, and load time is compared on a warm run.

**Stage 5. Page identity after culling.**
- 20-bit addresses and the owner word. Visible clusters carry page and run.
- Raster, shading, Reyes, shadows and hit shading read the page header instead of group and metadata rows.
- CLAS and micromaps are rekeyed. Run the old and new lookups side by side in a debug build until they agree.

**Stage 6. Streaming by entry.**
- The CPU works on parts and pages: requests, use and eviction by page, inside a part. Requests carry part and entry.
- The old bits and page map are written from the new state until stage 7 removes their readers.
- *Done when* the random load and evict test and the shadow dependency tests pass.

**Stage 7. Traversal over pages; delete the tables.**
- Provide what [clod-combined-culling.md](clod-combined-culling.md) asks for ("What stage 7 must provide"): "raster is done" and "rays are done" in the
  traversal record, in place of "replay source" and "request only"; a stored "CLAS can be built" bit in leaves, portals and runs (links have `allTriangles`).
- Compute path first, then the work graph, which only has to keep compiling and drawing correctly.
- Both paths can be built at once for comparison, within this stage only.
- Split in two: 7a, the walk beside the old one ([results](#stage-7a-results)); 7b, all other readers, and deleting the tables.
- Delete `g_clodRequestOnly`, since a part that is not in has no hierarchy to walk. Check that settling does not get slower.
- Then remove the tables, the group range index, global index rebasing and the tables' publication in the hosts.
- *Done when* counts match exactly, images match, and culling is within 2%.

**Stage 8. Handles, release, one pool.**
- `RootHandle` replaces template activation. SARP drops handles when a cell leaves, using the stream-out plan's stage 1 and 3 hooks.
- Remove the pinned pool. Return empty slabs. Only the bases of held roots are kept, and the pool grows by what this frees.
- *Done when* walking a long loop through the world and back returns memory to where it started.

**Stage 9. Assemblies name their parts; portals within portals.** Split by the owner on 2026-12-30:
- *9a, being built:* a USD assembly names its parts' cache entries, animated ones included, and no longer copies them ([results](#stage-9a-results)).
  Culling does not change: such a portal is the one that merged regions have.
- *9b, [studied](clod-stage-9-study.md), not built:* portals within portals. Composed transforms at run time; the builder stops copying merged meshes into the mesh that embeds
  them. Merged parts meant for nesting are built without an error cap.
- *9c, done:* placements with bones of their own that merge ([results](#stage-9c-results)).
- *9A, 9B, 9C, added the same day:* one assembly for all materials and skeletons of an asset, skeleton slots, and merged geometry over
  several skeletons ([design](#stage-9-one-assembly-many-materials-and-skeletons)).

The order is 9a, 9A, 9c, 9B, 9V with the voxel levels, 9C, and 9b when it is needed.

Stages 2 and 4 are useful without the rest. Stages 5 to 7 are one effort and should not be left half done.

### What this does to the stream-out plan

| Its stage | Now |
|---|---|
| 0, measure | Merge with stage 0 here |
| 1, use counts for idle templates | Do now if pinned memory hurts today. The counts become handles in stage 8 |
| 2, retirement in the store | Do not build |
| 3, release from asset libraries | Still needed, in stage 8 |
| 4, return slabs | Stage 8 |
| 5 and 6, shrink and compact tables | Do not build |

## 8. Decisions for the owner

**All accepted as recommended on 2026-12-27.**

| # | Question | Recommendation |
|---|---|---|
| 1 | Who keeps a root's base loaded? | **The host's handle.** Fully on-demand roots as an option, since they pop in and go missing from rays |
| 2 | Portals without a stand-in | **Load on demand, with early reads.** The alternative is making them part of the root's base, at most 94 MiB |
| 3 | What does a merged cluster load? | **The parts it stands for, normally one** (stage 2c). Was: a group loads all the parts behind its portals |
| 4 | Spilled hierarchies in the first version? | **Yes.** It is the same mechanism, and avoids a second format change |
| 5 | Pool addressed directly, 4 GiB at most? | **Yes**, unless a host is planned that needs more |
| 6 | Portals within portals | **Format now, runtime last** |
| 7 | Are materials loaded with the root, though its parts are not? | **Yes for now.** Textures already stream by use |
| 8 | Build stage 2 on tables that will be deleted? | **Yes.** The rule and the CPU logic carry over, it fixes a likely hole, and it is the first real saving |
| 9 | An instance table, with any number of portals into an instance? | **Yes in the format, not yet in the builder or shaders.** It costs 4 bytes per portal. Parts have almost nothing to split today |
| 10 | Start merges from a suitable level instead of the coarsest? | **Yes**, for triangles as voxels already do, and first (stage 0b). It stores more merged geometry per root |
| 11 | One builder for merges and USD assemblies? | **Yes**, in stage 3 |
| 12 | Where does the memory freed from pinned bases go? | **To the page pool** |
| 13 | Coarser off-screen regions in reflections and rays? | **Accepted** |

Accepted later on 2026-12-27, after stages 2c and 2d:

| # | Question | Answer |
|---|---|---|
| 14 | Regrouped terrain as the default instead of overlap? | **Yes.** Overlap and locked borders stay as options |
| 15 | Culling 4% slower (0.05 ms) for merges that never open? | **Fine for now** |
| 16 | The second merge level | **Off by default** (stage 4, measured). It draws the same at rest, but shows coarse pieces just after a jump, culls slower and saves little memory in total |
| 17 | Pages that list the parents of all their groups, instead of one set of parents a page | **Yes** (section 4.4) |

### Left for later: very large parts among small ones

A floor or cliff face of millions of triangles should be open at its near end and merged at its far end. One portal cannot do that. The
test to run: Zorah's 19-million-triangle floor (`SM_StoneFloor_6m_A1`) with its neighbours, as

1. one portal at the matched entry level,
2. several portals into the one instance (section 3.3),
3. the floor split into several parts at build time, with locked shared borders.

Terrain has since shown that the third works for a surface with regular cuts (stage 2b): watertight at any mix of levels, 39 to 53% fewer triangles for a whole
world at equal error from up to 330k units, a third of the build time, and only what is near in detail. It needed large merge nodes and a small entry
error (8,192 triangles, F = 0.0125): with the defaults every portal stayed open. The cost is border vertices, which cannot simplify until both sides are in one
node. Still open for scans: where to cut a mesh without a grid, and whether separate neighbours can share nodes with the pieces.

Compare triangles drawn, stored merged geometry, memory and open edges. The prototype and scripts are in `D:\SARPData\crosspart`. The format already
allows all three, so nothing in this plan waits for the result.

## 9. Not checked

- The merged-sibling hole was never seen in a running game. A test shows it on the CPU model of the cut (stage 0).
- The cache is from 2026-12-16; later merge settings may shift the numbers.
- Zorah and other large scans: entries per part, and hierarchy sizes, against the limits in section 4.
- Whether ORG's synchronisation covers in-place directory writes as it does today's bits.
- Voxel merges in real SARP content: no part that merges today has a voxel branch, so only the unit tests cover that side of stage 0b, and only USD assemblies show the voxel levels.
- Portals within portals were reasoned through, not prototyped.
- How many parts are both placed directly and reached through portals. The table in 1.3 counts them as named by a root.
