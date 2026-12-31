# One culling walk for raster and rays: what it costs, and what stage 7 must provide

Part 1 of the culling study beside [clod-unified-parts-plan.md](clod-unified-parts-plan.md), measured 2026-12-29. The question: one hierarchy
walk now serves raster (frustum and occlusion culling) and ray tracing (neither), yet it saved little against two walks. Why, and can it
become much cheaper than both?

**Answer.** In the Skyrim view it saves 9% as built (16% with the passes serialized), because raster no longer stops at occluded nodes, the
shared walk gave up a shortcut the ray walk has, and every leaf runs a costly test for rays. With the first and last fixed, as an
experiment, it is 29% cheaper than both walks and gives the same lists. What is left is close to raster's own cost plus about 0.15 ms, so
further savings must come from raster's walk and from the fixed cost of the levels, not from more sharing.

**As built, culling costs 37% less than before, still, and 32% less moving** (1.81 to 1.13 ms, 1.92 to 1.30; "What it saves"). Part of that is a
change that helps two walks as well. Against two walks that have it too, one walk saves 20 to 21% still and 11 to 23% moving.

**It did not run in Skyrim when the study was measured** (it does now: "What is built"). Unified culling needs raster on the triangle branch, and
SARP's pipeline turns voxels on. Skyrim runs two walks, and `SARP_CLOD_UNIFIED_CULLING` changes nothing there. All unified results below force
the branch (`ORGCLOD_FORCE_BRANCH=triangle`).

## Setup

RTX 5070 Laptop, 2560x1600, hybrid rendering with stochastic lighting, streaming at rest, `ORGCLOD_PAGE_IDLE_SECONDS=86400` in most runs
(pages that only rays see age out otherwise, and the list drifts). *Separate* is raster's two phases plus the ray tracing view's pass.
*Moving* is an orbit of 5 m at 8 m/s. Times are pass times in ms unless they say NVPerf. The ray pass runs beside others on the async
queue and varies by 10 to 20%, so the main comparison was repeated with async compute off, where nothing overlaps.

## Unified, separate, raster alone

Skyrim, the saved view (45,000 objects entered). Phase 1 + phase 2 [+ ray view]:

| | Still | Moving | Still, one queue | Moving, one queue |
|---|---|---|---|---|
| Raster alone | 1.14 to 1.19 | 1.27 | 1.16 | 1.30 |
| Separate | 0.85 + 0.29 + 0.77 = **1.92 to 1.95** | **2.09 to 2.20** | 0.86 + 0.30 + 0.92 = **2.08** | **2.18** |
| Unified as built | 1.40 + 0.36 = **1.72 to 1.79** | **1.82 to 2.02** | 1.39 + 0.35 = **1.74** | **2.04** |
| Unified, raster stops at occluded nodes | 1.20 + 0.29 = 1.48 to 1.50 | 1.76 to 1.81 | 1.50 | 1.80 |
| The same, and a stored "CLAS can be built" bit | 1.09 + 0.29 = **1.37 to 1.39** | **1.58 to 1.64** | **1.36** (with "decided") | not run |
| Separate with the bit and "decided" | 1.76 | 1.93 | 1.71 | not run |

The last row is the fair opponent: the stored bit helps two walks as well. Against it the experiment saves 21% still and about 17% moving.

Frame times follow, but launches differ by up to 0.6 ms, so only steps of one launch compare: 12.63 unified to 12.33 with everything on (still).

| Other views, still / moving | Separate | Separate with the bit | Unified | Unified, occluded stop and bit |
|---|---|---|---|---|
| Soul Cairn (865 objects) | 1.04 / 1.13 | 0.96 / 0.97 | 0.76 / 0.73 | 0.64 / 0.69 |
| Dragonsreach hall (1,535 objects) | 0.24 / 0.26 | 0.24 / 0.25 | 0.19 / 0.18 | 0.18 / 0.20 |

There the walk already saves 25 to 35%, because most of the time is fixed cost, which is paid once instead of twice. One launch a side each.

**Not measured: a large demo scene.** Zorah's cache is in the old format; building it again takes about an hour, 133 GB of disk, and nearly
exhausted memory when a launch tried. The earlier Zorah results (4.61 to 3.36 ms, and 2.63 against 2.60 ms) stay unexplained.

## What is visited

Skyrim, still, draws the BVH covers. "Occluded" is below a node or object that raster's walk stops at.

| | Raster alone | Rays alone | Unified: raster alive | off screen | occluded |
|---|---|---|---|---|---|
| Inner nodes | 47,857 | 47,889 | 39,527 | 1,479 | 35,278 |
| Leaves | 114,239 | 140,668 | 115,189 | 4,378 | 110,228 |
| Clusters tested | 271,272 | 331,729 | 276,076 | 9,092 | 179,678 |
| Phase 2: nodes / clusters | 7,817 / 100,946 | none | 0 / 277,904 | | |

- **Lists.** Within a launch every variant gives the same raster list and the same ray list (count and hash of each cluster's bounds and its
  object's place), with the coarse-cut shortcut off. With it on, the ray list is shorter, as in the separate view, since those instances use another's BLAS.
- **Unified against separate:** raster 164,220 against 164,219 clusters. Rays 467,489 against 460,525 (+1.5%, shortcut off). **Not explained**;
  a guess is that the unified walk asks for groups that the separate ray view, which never streams, does without.
- Two thirds of all visited leaves emit nothing: 71,933 of 233,000 do in the unified walk, 34,109 of 114,000 for raster alone.
- Today's Skyrim, voxels on, visits the same as the forced triangle branch (47,857 nodes, 114,239 leaves, 270,183 clusters).

## Where the time goes

NVPerf, ms. It serializes, so sums are about a tenth above the pass times.

| Stage | Raster alone | Rays alone | Unified | Occluded stop | and bit, "decided" |
|---|---|---|---|---|---|
| Clears, counters, arguments, barriers, phase 1 | 0.14 | 0.13 | 0.14 | 0.15 | 0.14 |
| Objects | 0.13 | 0.12 | 0.12 | 0.13 | 0.15 |
| Inner nodes and portals | 0.21 | 0.20 | 0.26 | 0.23 | 0.22 |
| Leaves | 0.15 | **0.27** | **0.38** | 0.32 | 0.21 |
| Clusters | 0.35 | 0.16 | **0.64** | 0.50 | 0.49 |
| Phase 2, clears and arguments | 0.15 | | 0.15 | 0.16 | 0.15 |
| Phase 2, the rest | 0.26 | | 0.33 | 0.26 | 0.27 |
| **Sum** | **1.39** | **0.88** | **2.02** | **1.75** | **1.61** |

Time per item, ns: a cluster costs raster 1.30, rays 0.48, the unified walk 1.37. A leaf costs raster 1.35, rays 1.9 (1.1 with the bit), the
unified walk 1.6 (1.2 with the bit). Registers do not differ (95 to 130 in every stage and mode), nor does occupancy (cluster stage 27 to 29%).

- **Raster's output is what makes its clusters dear.** Its kernel runs with 12 of 32 threads active in phase 1 and 28 in phase 2, where
  every cluster is rejected and nothing is written. A tested and rejected cluster costs about 0.6 ns there. That leaves about 0.2 ms of the
  0.35 for the 164,000 clusters written (derived, not timed apart). Rays run with 23 threads, the unified kernel with 11.
- **A quarter to a third of the pass is fixed.** Clears and arguments plus dispatches with next to no threads take 0.69 of 2.27 ms for two
  walks, 0.52 of 2.02 unified, 0.50 of 1.61 in the experiment. Of phase 2, about 0.3 ms is this. The hall's 0.19 ms for 5,800 clusters is
  nearly all of it.

## The guesses

| Guess | Verdict |
|---|---|
| 1. Low ceiling: raster's own walk is a small part of what rays visit | **Refuted** for Skyrim. Raster alone costs more (1.16 ms) than rays alone (0.77), and most of what they visit is the same |
| 2. Raster lost its early outs | **Confirmed, but for occlusion only.** Stopping raster at off-screen nodes gains nothing (1.74 against 1.76). Stopping at occluded ones too gains 0.26 ms still and 0.2 to 0.27 moving. Phase 2 tested 2.75 times the clusters without it |
| 3. Every item got dearer | **Partly.** Registers and occupancy are the same. The buildable test costs 0.11 to 0.15 ms. The cluster stage takes about 0.09 ms more than raster's clusters plus the extra ray clusters would apart |
| 4. The numbers mislead, since passes overlap | **Partly.** The ray pass is 0.77 beside others and 0.92 alone. Serialized, unified saves 16% still and 6% moving; overlapped, 9% and about 10% |

**Causes that were not on the list**

- It is off wherever raster draws voxels, which is all of Skyrim.
- The separate ray view lets 28,644 instances skip the walk with the coarse cut. Unified allows that only off screen, so rays' leaves rise from 141,000 to
  230,000. An occluded instance can take the shortcut once raster hands it to phase 2: 19,281 do in the experiment.
- `CLodRtGroupUsable` walks a group's segments, the page map and the page header for every leaf and refined group.
- Leaves have no LOD test before they are queued; inner nodes do.
- The fixed cost of ten levels in each phase.

## Ceilings

Skyrim, still. *Measured* is from the experiments, *bound* is what the stage costs.

| Idea | Saves | How known |
|---|---|---|
| "Raster is done" carried with the node, occluded nodes go to phase 2, shortcut for occluded instances | 0.26 ms | measured |
| Stored "CLAS can be built" | 0.11 to 0.15 ms | measured, with the test left out |
| Fewer levels in phase 2, and fewer dispatches a level | at most 0.3 ms in phase 2, 0.2 in phase 1 | bound; not tried. Helps two walks as well |
| LOD test of leaves in their parent | at most 0.13 ms, less the cost of the test | bound; not tried. Helps two walks as well |
| Split kernels after the shared walk | at most 0.09 ms, less a dispatch a level (0.005 each) | derived; not tried |
| "Decided" runs skip the refined group's test per cluster | 0.06 ms alone, nothing on top of the first two | measured: **drop** |
| Keep the off-screen cut from frame to frame | at most 0.02 ms | item counts times cost: **drop** |
| Coarser cut for off-screen rays | at most 0.02 ms of culling (not what it saves in BLAS builds) | the same: **drop**, for culling |

The two "drop" ideas for off-screen work hold in Soul Cairn too, where half of what is visited is off screen, but only 15,400 clusters.

## What is built

The walk below, on the paged hierarchy, for raster with and without voxels (2026-12-30). It is the default wherever raster and ray tracing both cull.
Except for this section and the next, the numbers in this document are those of the study's experiments on the code before it.

- **Marks.** A node's and a run's word carry "bounds tested", "raster is done" and "rays are done" above the address (`CLOD_WALK_*`, `clodPageWalk.hlsli`).
- **Purposes.** `CLodWalkFor` is a question's or an answer's two halves. Nodes, links, portals, leaves and clusters are decided for each half by its
  own branch, metric and tests, so either list is that of a walk of its own. A link, a boundary or a portal's source that differs between the
  branches is read for each; anything else once.
- **Occluded nodes and objects** go to phase 2 themselves, whether or not rays go on below them.
- **Shortcut.** Every covered instance may take it, as in the separate ray view, not only one that raster is done with. Raster then goes on alone.
- **Pages.** Only raster asks (`CLodWalkAsks`). Before, the walk for both also asked for what rays wanted, at any distance behind voxels. This may
  be the study's 1.5% more ray clusters: a guess from reading the code. What is in counts as used for either (`CLodWalkKeeps`), so
  what rays use off screen does not go after 60 s ("What rays keep in").
  - Rays mark what their own view marks where it streams: the page of each leaf that they want, the pages that have to be in together with it, a
    portal's page and what its link needs. Coarser pages, the hierarchy above and a part's base need no mark: the CPU holds what a used page waits
    for, and the base of a part that is drawn. Instances that take the shortcut have the pages of the one that is walked.
  - The marks have to be made in the walk: `clodUsedPages.hlsl` only reports the bits that culling set, and never sees a cluster list.
  - A used page is never evicted. So rays' marks stop for 10 s whenever a load finds no page in a full pool with nothing cold in it
    (`CLodPageStreamer::IsShortOfPages`), and while the host is short of memory (`MemoryShares::Short`). Pages of rays alone are idle then: they go
    after what was idle before, and never before raster's go, which stay in use. Rays do not ask for them again.
  - The setting `clodRaysKeepPages` (on) switches the marks while running.
  - A page that rays keep stays though another that it is only used together with is missing: nobody asks for that one until raster does.
- **Phase 2** compiles as plain raster.
- **Levels.** In every view and both phases a level is two dispatches (its arguments and its nodes), where it was six. The leaves and cluster runs of
  all levels are culled once, after the last. Nothing depends on what another level drew: phase 1 tests against the last frame's depth, phase 2
  against phase 1's. The second leaf list is gone (46 MiB a pass before the frame graph shares memory).
  The number of levels is still that of the deepest hierarchy: an object that is occluded as a whole is replayed from its root, so nothing shorter is
  safe without reading counts back.
- **Overflow** is counted in `CLodReplayBufferState::nodeDropped`: records that fit no list, and what is still listed after the last level, in both
  phases. It is in the log's replay-state line. Shadow pages drawn in such a frame are not taken as complete.
- **Not built:** split cluster kernels, and what the study says to drop. **Dropped:** judging leaves by branch and error in their parent. It changed the
  sum by at most 0.03 ms in either direction, in three views.

### What it saves

Pass times in ms, phase 1 + phase 2 [+ the rays' own pass], one launch with every variant (2026-12-30, two profiles each unless noted, nothing else running).
*Joined* is the change to the levels above.

| Skyrim, saved view | Still | Frame | Moving | Frame |
|---|---|---|---|---|
| Two walks, before | 0.95 + 0.18 + 0.68 = **1.81** | 12.75 | 0.89 + 0.31 + 0.72 = **1.92** | 13.21 |
| One walk | 1.17 + 0.18 = **1.34** (-26%) | 12.32 | 1.16 + 0.30 = **1.46** (-24%) | 12.68 |
| Two walks, joined (one profile) | 0.74 + 0.19 + 0.49 = **1.42** (-22%) | 12.55 | 0.68 + 0.28 + 0.49 = **1.45** (-24%) | 12.76 |
| **One walk, joined: as built** | 0.95 + 0.18 = **1.13** (-37%) | 12.12 | 0.99 + 0.31 = **1.30** (-32%) | 12.50 |

- One walk itself saves 20% against two joined walks still, and 11% moving. The study's 29% was against two walks as they were then.
- The BVH build's passes took about 0.1 ms more beside one walk (1.0 to 1.1 ms). A guess: they overlap with other work differently. The frame time has it in.
- Dragonsreach hall: 0.27 to 0.20 (-26%). Joined levels change nothing there. Soul Cairn, before joining: 0.95 to 0.72 still, 1.01 to 0.75 moving (-25%).

NVPerf, one launch, serialized. Two walks 2.13, one walk 1.94, one walk joined 1.34. The leaves of all levels take 0.07 ms in one dispatch.
Level by level they took 0.15, and 0.53 in one walk, 0.39 of it in the first level that has leaves (not explained; the pass times do not show that much).
Objects 0.15, nodes 0.33, clusters 0.41, phase 2 0.25, clears and arguments 0.10.

The final code, one more launch, two profiles a side (two walks have joined levels too, and there is no switch back):

| | Still | Moving |
|---|---|---|
| Skyrim, two walks | 1.48, 1.49 | 1.58, 1.60 |
| Skyrim, one walk | 1.17, 1.16 (**-21%**) | 1.24, 1.22 (**-23%**) |
| Dragonsreach hall, two walks | 0.23, 0.24 | 0.26, 0.27 |
| Dragonsreach hall, one walk | 0.19, 0.22 (-13%) | 0.20, 0.19 (-26%) |

The frame gets about 0.1 ms shorter still (12.48 against 12.56, within noise) and 0.35 ms moving.

**The lists are the same.** `clod_culling_compare.py` on the final code, voxels on: raster, voxels and rays have equal counts and hashes with one walk and
two, at the saved view (163,209, 105 and 467,995 clusters) and at three more places. Moving, counts agree within what two runs of one side differ by.

**How full the lists get** (highest seen, saved view, moves and an orbit). Phase 1: 387 thousand leaves, 127 thousand runs. Phase 2: 4,745 leaves, 10,723 runs,
17,566 nodes, 114,661 clusters and 75,914 nodes replayed. The lists hold 4 million; nothing was dropped.

### What rays keep in

- The marks cost no time that can be measured (phase 1 0.99 to 1.02 ms with, 1.04 without). They hold 7,661 pages in use at the saved view, 6,751 without.
- **They do not save the reads of a turn of the camera.** 70 s one way, 70 s turned round, back: 305 MiB read with the marks, 311 without. Off screen, rays take detail as
  if it were 8 times as far away (`CLOD_RT_OFFSCREEN_LOD_SCALE`), so they never use the fine pages that raster drew there.
- What they do keep is that coarse geometry for the rays themselves: 136 MiB more were in after 70 s turned away. Without the marks it goes, and since rays ask for nothing,
  what rays see off screen should get coarser still (from the code, not looked at in a picture). That is why they stay on.
- **A full pool.** Held to 768 MiB, a turn runs short: the rays' marks stop (8,016 pages in use), come back after 10 s (10,040), and nothing is read, evicted
  or drawn differently then. At first they did not stop, because the pass was never told; one launch that logs the marked pages every 2 s showed it.
- Held to 448 MiB, what raster wants does not fit. The marks stay off, and the pool reads and evicts about 35 MiB a second at rest. Two walks do the same: see "A page pool that
  is far too small" in SARP's `docs/open-defects.md`.

`Regression_clodwalk_agree` runs the shaders, turned into C++, over random hierarchies: one walk has to give the lists, replays, page requests and page
marks of two (rays' marks against a view of theirs that streams), ask raster's camera as often, and read no more nodes. `Regression_clodwalk_settles` checks that a view uses each page that it would ask for. `Regression_clodwalk_faults` puts faults into the shaders, which have to be
noticed. Neither knows how fast a GPU is, how waves of many lanes behave, or what the rest of the cluster kernel does with a decision.

To measure, in SARP: `python scripts/clod_culling_compare.py <folder>`. One launch profiles both sides, still and moving, then compares counts and
hashes of their lists, and fails when both sides are the same walk or the lists differ.

## Recommended design

1. **Objects.** Test frustum and last frame's depth. If raster is done, set the bit; if occluded, queue the root node for phase 2. With the
   bit set, the coarse-cut shortcut applies.
2. **Inner nodes.** With the bit clear, the same two tests. An occluded node queues *itself* once for phase 2, and its children carry the bit. With the bit
   set, do no tests for raster and ask for no pages. The LOD test is shared.
3. **Leaves.** Test their LOD in the parent, as for inner children. A leaf decides per purpose (raster, rays) from the bit, its branches and the
   stored CLAS bit. A leaf's own occlusion needs no bit: it would mark 2,719 more.
4. **Clusters.** One kernel. The bit skips frustum, occlusion and raster's output. Split it only if stage 7's version still shows the 0.09 ms.
5. **Phase 2 is raster's alone** and replays nodes, then the clusters whose nodes were visible. Covered nodes must be tested against the new
   depth there; today's unified code skips that. Give it as few levels as its queue needs.

Expected in this view: steps 1, 2 and the stored bit give 1.37 ms against 1.93 (measured, 29% less). If the level and leaf ideas reach
half their bounds, 1.1 to 1.2 ms (estimate).

## What stage 7 must provide

**Traversal record: no new bit, if two old ones go.** The packing in section 4.5 of the plan has four flags: three in the node word, one in the transform word.

| Flag | |
|---|---|
| allow refine | as today |
| bounds tested | as today |
| **raster is done** | today's "rays only" bit (28) with a wider meaning. Verified: with this one bit for off screen, occluded and ray-only workloads, both lists are identical and the gain is the same |
| **rays are done** | new, for voxels: a portal or link that only raster's branch enters. Not tried |

- "Request only" goes with stage 7 as planned.
- "Replay source" is not needed: everything in phase 2 is a replay and nothing in phase 1 is (`CLodWorkGraphIsPhase2`). From reading the code, not tried.
- The bit also means "ask for no pages". A ray-only workload's draws are asked for by their own raster pass.
  Since routes (step 9R) there are no such workloads: the walk lists draws that write no depth for raster too, and asks for their pages.

**Cluster run record:** the raster and ray bits, beside page and run.

**Phase 2's node queue:** the full traversal record (page and block, transform name), written with both "done" bits as raster needs them: raster clear, rays set.

**"A CLAS can be built", in the page.** Today's test asks for triangles, float positions (the only format), at most
`CLOD_RT_CACHE_MAX_RUN_CLUSTERS` (512) clusters in the group, and a page that is in. All but the last is known when the page is written, and a page that is read is in.

- *Links have it:* `CLodLinkName`'s `allTriangles` says that rays can follow every target. The writer must also clear it when a target's group has more
  than 512 clusters. The link target word itself has no free bit.
- *Leaves and portals need it:* one of the free bits 5 to 7 of `CLodPageNode.kindAndFlags`. Without it a leaf must read its run to learn its kind.
- *Runs:* a flag beside `CLOD_RUN_FLAG_*`, for the same limit.

**Siblings:** a leaf's LOD sphere and errors must be readable from its parent's child loop, as inner children's are. `CLodPageNode` has them (`lodSphere`,
`quadricError`, `measuredError`, `appearanceError`). Keep leaves in their parent's block, or the test costs another page read.

**Voxels and triangles in one walk.** The branches of a node and a run, and `hasVoxelLink` of a link's name, already say what belongs to which purpose. The walk
must evaluate a link once per branch, as usable for raster's voxels does not mean usable for rays. Rays enter a part where voxels stand in for it,
at any distance (`CLodPortalWanted`): that part is entered with "raster is done" set. Without this, none of the savings reach Skyrim. Not measured. Today's
voxel branch visits almost the same as the triangle branch in this view, which suggests the same gain.

**Order of kernels a level:** nodes, leaves, clusters, as now. Phase 2 needs its own, shorter list of levels, so do not fix one count for both.

## Limits

- One launch only: Soul Cairn, the hall, the one-queue results, all NVPerf columns, the one-bit check. The Skyrim results come from two or three launches a side.
- Only lists were compared, no images.
- The "CLAS can be built" result leaves the test out, except for voxels. The bit itself would cost one more read bit, not one more load.
