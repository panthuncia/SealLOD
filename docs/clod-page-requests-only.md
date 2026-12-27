# CLod: page requests only, without "opening" merged groups

Status: the design and offline measurements behind stage 2c of the [parts plan](clod-unified-parts-plan.md) ("the plan"), whose terms it uses. Written 2026-12-27 against
ORG-ClusterLOD `bc86c52` (stage 2), before anything was built: "today" means that. Section 9's changes are in the plan, and what was built and measured is in its "Stage 2c results".

## 1. In short

- **Opening can go away.** A merged cluster should refine into *one member*: one part, or one child node. Then hiding it needs the same test
  as any cluster: is the page it refines into usable? The page may belong to another part. That is the only thing left that is special.
- **The data allows it.** 89.5% of merged clusters already come from a single member (1.13 on average, of 8 in a node). The builder only has to make it a rule. For
  99.999% of portals the entry level is a single group, so "the page it refines into" is well defined.
- **It removes a concept more than it saves bytes.** In my simulation, reads fall by 1 to 2% while the pool has room and by 2 to 5% when it is full. A merged node
  waits for 1 part instead of 5 (median), and merged groups no longer close because another part's page was evicted.
- **Off-screen members are not why stage 2 reads more.** They cost about 3% of what a view needs and under 2% of the reads. The likely cause is a fuller pool:
  the parts' bases left pinned memory, where pages go down to 4 KiB, for the streaming pool, where a page takes at least 16 KiB. Their median is 3.6 KiB.
- **Pinning can shrink to the bases of actual roots, and roots can be few.** Tamriel's merged roots pin 482 MiB today. With 8 regions a root that is about 44 MiB,
  and with 64 about 6 MiB. This frees memory; it does not reduce reads by itself.
- **One wait remains.** Some clusters really do stand for several members: terrain chunks that share a border, and voxels that cover several members. Their link
  lists several pages. An ordinary group that spans several pages waits in the same way.

**Try first**, both on today's tables: small page sizes in the streaming pool, and one group per member in the merge builder (section 8).

## 2. What the measurements say

From the deployed cache (schema 87, stage 2's builder), Tamriel's 5,130 merged roots with 164,827 portals into 6,010 parts.

### 2.1 Members of a merged cluster

Sample: 300 roots, 1,477 merged nodes. The builder snaps its input vertices to a known grid and the simplifier keeps vertices, so each merged vertex can be traced
to the members that have it. This worked for 1,385 nodes; the other 92 are left out.

| | Median | 90% | 99% | Most |
|---|---:|---:|---:|---:|
| Members of a node | 8 | 8 | 15 | 29 |
| Distinct parts a group with portals waits for (all roots) | 5 | 8 | 14 | 33 |
| **Members one merged cluster has triangles from** | **1** | **2** | **3** | **8** |

- Clusters with one member: 89.5%. Two: 8.9%. More: 1.6%. Materials cause most of this, because a cluster has one material slot.
- 2.5% of merged triangles join two members, after the builder welded them.
- 12.9% of members have no triangle left in the merged geometry. They were pruned as smaller than the error.
- **Cost of the rule.** Rebuilding the sample's clusters by slot and member instead of by slot gives 14% more merged clusters and 0.7% more vertices. My rebuild
  ignores normal and UV seams, so take 14% as an estimate. Clusters under 8 triangles would be 16% of the merged ones, against 7% today.

### 2.2 Entry levels

| | |
|---|---:|
| Portals whose entry level is one group | 99.999% |
| Size of the entry group: median, 90%, mean | 6.5, 55, 19 KiB |
| Size of the coarser groups above it: median, 90%, mean | 0, 19, 6.6 KiB |
| Entry level fits, with all coarser groups, in 32, 64, 128 KiB | 88%, 94%, 96% |

### 2.3 What views need

A simulation of the cut over all 5,130 roots, for the saved view, the jumps and the flight of `clod_parts_moves.py`, and a walk. Camera only, terrain as the only
occluder, one pixel of error at 1080 lines. It leaves out terrain, trees, LOD blocks and dynamic objects.

| MiB | Needed at the saved view | Needed on average, 20 s orbit | Read over all legs, nothing evicted |
|---|---:|---:|---:|
| Before stage 2 (part bases pinned) | 277 | 312 | 909 |
| **Today** | **286** | **324** | **995** |
| Only members in view (candidate 2) | 279 | 313 | 979 |
| The same, without the coarser pages of entry levels | 279 | 313 | 979 |
| **Links by member** (recommended) | 280 | 314 | 980 |

Why today's saved view needs 286 MiB:

| Reason | MiB |
|---|---:|
| Groups that draw something | 132 |
| Coarser groups that are wanted but draw nothing: the ordinary rule that a finer page needs its coarser ones | 102 |
| Other groups in the same pages | about 45 |
| Members out of view | 7 |
| Coarser pages that only an entry level needs | under 0.1 |

- Off-screen members matter little because parts are shared, and most groups in a view lie inside it completely.
- The coarser pages of an entry level cost nothing extra: once a part is entered, its own cut wants them anyway.
- The step from "before" to "today" adds 9% to the reads. Stage 2 measured two to three times as much, so something else is at work.

### 2.4 The pool is the likely cause

The same simulation with a pool that evicts the least recently used pages. It also asks for what lies within 300 m around the camera at twice the
error, as a stand-in for shadow views. Pool sizes are chosen so that it fills up, because the live pool (2.25 GiB) also holds content I leave out.

| Reads in the 20 s orbit, MiB | Pool 700 | 800 | 900 | 1,000 | 1,100 |
|---|---:|---:|---:|---:|---:|
| Before stage 2 | 334 | 261 | 157 | 72 | 37 |
| Today | 423 | 363 | 290 | 193 | 82 |
| Links by member | 409 | 349 | 270 | 167 | 78 |
| Today, pages in 4 KiB steps | 298 | 169 | 74 | | |
| Merged groups closed by eviction in another part, all legs, today | 563 | 505 | 316 | 220 | 122 |

- With a full pool, today reads 1.3 to 2.7 times as much as before stage 2 in the orbit. Live, it was 2.3 to 3 times.
- "Before" had 154 MiB of part bases in pinned pages *beside* the pool. They now live inside it, and the pool did not grow.
- **Rounding is a large part.** Streaming pages take 16, 32, 64, 128 or 256 KiB. In total that is 30% more than their contents.
- **Eviction crosses parts.** `SetGroupResidentBit` closes every merged group that depends on an evicted group, and all their finer groups, and frees their pages. One idle page
  can empty groups in many roots. Links by member end this: evicting a page touches only its own part.

This is an explanation by simulation, not a proof. Stage 2c should first count, live, how many pages are read a second time after eviction.

## 3. The candidates

| | Verdict |
|---|---|
| **1. Usable = the pages the members live in are resident** | Right, and part of the recommendation. Alone it still waits for all 5 parts of a group |
| **2. Decide per view, over visible members** | **Rejected.** It saves 2 to 3% of what a view needs and under 2% of the reads. It costs up to 435,000 more bounds tests at the saved view and 950,000 at another, if each merged cluster in view tests each member. The answer then depends on the view, which breaks one word for all: shadow pages, rays and both occlusion phases would each need their own argument |
| **3. Provenance** | **Recommended**, in its strictest form: one member per cluster. Regrouping with the ordinary DAG is not needed, because members of different objects share no edges |
| **4. Every member keeps something of its own** | Rejected. It is stage 1's pinning: 154 MiB for Tamriel's parts, and the merged geometry already is that something |

**Why off-screen members stop being a problem.** A cluster asks for what it refines into. If the cluster is in view, its one member is, or nearly is. When a link has several
targets, the visible cluster asks for all of them, so the ones off screen arrive too. Nothing depends on an invisible member asking for itself.

## 4. The rules

Definitions:

- **Entry**: a page of a part. One word in the part's directory. *There are no entries for groups with portals any more.*
- **Link**: what a run of clusters refines into. A sphere, errors, and one or more target entries. The targets are in the same part, or in others.
- **Portal**: an instance and a link. It carries bit for bit the same link as the clusters that stand in for it.
- **Source entry** of a portal: the first page of the merged group whose clusters carry its link. Without such clusters (pruned, or a top portal) it is the first page of the parent
  group, or the root page.

| | Rule |
|---|---|
| **Usable** | The CPU sets a page's word when its bytes, the other pages its groups span, and its coarser pages *in the same part* are in. Words change at one point per frame, before culling |
| **Hide** | A cluster is hidden when its link is wanted and all its targets are usable |
| **Draw** | A cluster draws when its own group is wanted, its page is usable, and it is not hidden |
| **Enter** | A portal is entered when its link is wanted, all its targets are usable, and its source entry is usable. The part is then traversed from its top node, by these same rules |
| **Request** | Whoever finds a page it needs missing asks for that page. A page is asked for by (part, entry). The CPU adds the coarser pages of the same part |
| **Use** | A drawn cluster marks its page. An entered portal marks its targets and its source entry. The CPU counts the coarser pages of the same part as used |
| **Evict** | A page may go when it is idle and no finer page of its part is usable. Clear the word, wait for the frames in flight, reuse it. Finer idle pages of the same part go first. Other parts are not touched |
| **Pin** | Only the base of a part that a host holds as a root |

A target may be any page of the part as far as correctness goes. The builder names the page of the entry group so that the part is never coarser than what it replaces.

### 4.1 No holes, no double draws

Within one frame, for one placement and one view:

1. Words are the same for every reader. Wanted depends on the link's sphere and errors, which are bit-identical in clusters and portal, and on the view's one LOD
   camera. So *hide* and *enter* get the same answers for wanted and for targets.
2. **Source usable.** The clusters with the link can draw. Either the link is wanted and its targets usable: they hide and the portal opens. Or not: they stay, and it does not. Exactly one.
3. **Source not usable.** The portal does not open. The clusters are not drawn either. The next coarser clusters refine into that same source page, so they do not hide. This
   repeats upward and ends at the base of the root, which is always in.
4. **Inside the part.** A usable target means that its coarser pages are usable, down to the base. The base is always wanted, so the part has a complete cut by the ordinary
   argument.
5. **Nested parts** repeat 2 to 4, with the part in the place of the root.
6. **Pruned members** have nothing standing in. Until their page arrives, something smaller than the merged group's error is missing. That is so today as well.

**Pages arriving and leaving.** Words change only between frames, and each frame is correct by itself. If a target goes while its source stays, the merged clusters come back. If a source goes, the next coarser
level comes back. A portal keeps its source alive by marking it, so this is a fallback, not the normal case.

### 4.2 Each kind of view

| View | Why it holds |
|---|---|
| **Camera** | A visible stand-in, or a visible portal, asks for all targets. Culling removes only what is not in view |
| **Both occlusion phases** | Words do not change between them. A cluster tested in one phase and its portal in the other still agree |
| **Cached shadow pages** | A shadow page is drawn from a complete cut, so nothing missing is ever stored in it. A coarser result records (shadow page, missing entry) as today, and is drawn again when the entry arrives. With several targets, record the first missing one |
| **Ray tracing** | Has no frustum, asks for nothing while raster is on, and reads the same words. Off screen it keeps the stand-in. "This part has no triangles" becomes a flag on the link, so both sides see it |
| **Reflections, probes** | As ray tracing, or as a camera with its own LOD view. No state per view |

### 4.3 When a cluster must have several targets

Splitting by member is safe because separate objects never shared an edge. Two cases differ:

- **Pieces of one surface**, such as stage 2b's terrain chunks (`sharedItemBorders`). The merged node simplifies across the borders of its own chunks. If one chunk refined
  alone, it would not meet its neighbour's merged half. So those chunks are one *member set*, and the node's clusters link to all of them, at most 8.
- **Voxels** that cover several members. Tracing each member by itself avoids it but costs more cubes where they overlap. Start with a list of targets. No merged SARP part
  has voxels, so this is untested on real content.

A member set is usually one member. The GPU loops over the targets, and nobody keeps state for them.

Members whose surfaces only touch, such as the pieces of a wall, can part by up to the merged error, which is below the pixel threshold. This happens today between neighbouring nodes, and it will
happen at more places. The prototype must count open pixels.

## 5. What it changes

| | Change | Deleted |
|---|---|---|
| **Merge builder** | Track which member each triangle came from. Build clusters per slot and member set. One group per member set, with the node's error and the *member's* sphere. Entry level is one group; for the two portals in 164,827 where it is not, take the coarser cut | The limit of a node's children to 512 clusters in one group; `dissolved` and `folded` stay |
| **Format** (stage 3) | A link has a target count. Targets are 4 bytes: part (17 bits) and entry (15), the same word as a request. The file names a part reference; the loader writes the part's number when it uploads the page. Portals have a link and a source entry | Directory words for groups with portals; the entry level page list in part instances |
| **Shaders** | *Hide* and *enter* use one function. Reading another part's word takes two loads: part record, then directory. This is per run, not per cluster | `CLodPortalWanted` as a separate rule, `CLOD_GROUP_FLAG_HAS_PORTALS`. `g_clodRequestOnly` from stage 7, when a part that is not in has no hierarchy to walk |
| **CPU** | Dependencies stay inside a part | `GetCLodGroupDependencies`, `m_groupDependencies`, `m_groupDependents`, `ParkRequestForDependency` and its waits, `StageGroupWithoutPages`, `QueueTopPortalGroups`, eviction across parts |

## 6. Pinning and the number of roots

### 6.1 What is pinned today

| | MiB |
|---|---:|
| Pinned in the live scene (stage 2) | 668 to 672 |
| Bases of Tamriel's 5,130 merged roots, in power-of-two pages (measured in the cache) | 482 |
| of which rounding | 141 |
| The rest: terrain, trees, LOD blocks and other direct placements (by subtraction; I did not split it) | about 190 |

A root's base is 27 clusters and 58 KiB at the median. The error cap of 440 sets it: a region stops merging at one pixel from the far edge of a radius-100 scene.
The saved view needs about 60 MiB of the 341 MiB.

### 6.2 What guarantees geometry if only roots are pinned

| | Guarantee |
|---|---|
| Anything in a merged root | The merged clusters above it, up to the root's base |
| Parts placed directly, and dynamic objects | They *are* actual roots, so their base stays while the host holds them. To pin less, merge them |
| Portals without a stand-in (47) | None until they load. Larger roots built without a cap leave none |
| Ray tracing | Uses what is there. Off-screen regions may be only the larger root's geometry |
| Full pool | The pinned bases always fit, because the pool sets them aside first. Everything else degrades to coarser geometry, never to a hole |

### 6.3 How few roots

A larger root merges regions with the same builder and no error cap. The extra geometry is small: about one node for seven regions.

| Tamriel roots | Pinned geometry | Hierarchy, links and portals that must be in | Extra stored geometry | Extra round trips after a jump | Needs |
|---:|---:|---:|---:|---:|---|
| 5,130, today | 482 MiB | in the global tables | 0 | 0 | |
| 5,130, 4 KiB steps | about 350 MiB | 50 MiB | 0 | 0 | Pool change |
| **642** (8 regions) | **about 44 MiB** | 50 MiB, 80 KiB a root | 43 MiB | **0** | `SARP_MERGE_SECOND_LEVEL=8`, exists |
| 81 (64 regions) | about 6 MiB | 32 KiB a root, the rest in hierarchy pages | 48 MiB | 0 or 1 | Hierarchy pages (stage 3) |
| 1, nested | about 0.1 MiB | the world part's own nodes, in pages | 49 MiB | 1 | Portals within portals (stage 9) |

- The geometry columns are the measured mean base (68 KiB) times the number of roots. I built no larger roots. The hierarchy column counts links and portals by member, twice
  today's 24 MiB.
- **Embedding does not reach one root.** All regions in one part would have about 195,000 member groups, and one part may have 32,767 entries. One root per world needs regions to stay parts of
  their own, which is stage 9. A region's portal is a plain translation.
- **Round trips.** In an embedded root all levels are requested in the same frame, so unpinned regions add none. A nested region adds one: its root page must be in before its
  portals are seen. Stage 2 measured 0.16 to 0.40 s for a whole jump to settle, so I estimate 0.1 to 0.15 s for one more.
- **Existing option, old numbers:** `SARP_MERGE_SECOND_LEVEL=8` made 759 roots from 5,952 in November, and the picture matched but for LOD edges. It had no cap.

### 6.4 What unpinning buys

Memory, not traffic. In the simulation, with links by member:

| Pool, MiB | Memory in all | Reads at the saved view | Reads while moving | of which the orbit |
|---|---:|---:|---:|---:|
| 900, roots pinned beside it | 1,382 | 242 | 992 | 270 |
| 1,376, nothing pinned | 1,376 | 303 | 1,000 | 117 |
| 900, nothing pinned | 900 | 303 | 1,601 | 523 |
| 900 in 4 KiB steps, roots pinned | about 1,250 | 242 | 750 | 76 |

- Give the freed memory to the pool, and coming back to a place gets cheaper while new places cost a little more.
- Take the memory away, and reads rise by 60%.
- **4 KiB steps reduce traffic more than anything else measured here**, and they do not need the new design. The simulation ignores fragmentation.

## 7. What gets worse

- About 14% more merged clusters, and more very small ones. Part clusters do not change, and they are most of what is drawn.
- **1.7 times as many runs in view** (10,575 to 18,228 at the saved view), so more leaf records in traversal.
- On today's tables one group per member means 195,000 groups instead of 32,000 for these roots. At about 285 bytes of CPU state each that is some 45 MiB. The format in stage 3 removes them.
- Loading a portal's link reads two words instead of one.
- With roots of 8 regions, a changed region rebuilds its whole root, and a root enters and leaves with its host cell.
- With fewer pinned bases, turning quickly shows the larger root's geometry until pages arrive. Reflections keep it for off-screen regions.

## 8. What to try first

**Step 0, a counter.** Live, count pages read again after eviction, pages evicted because another part's page went, and bytes lost to rounding. *It confirms section 2.4 if at least half
of the flight's reads are repeats.* If it does not, find the real cause before going on.

**Step 1, small pages in the streaming pool.** Allow 4 and 8 KiB pages. Slabs are 64 MiB for one page size, which is too much for a small class, so give small classes
smaller slabs, or divide slabs into regions. *It passes if* the 20 s flight reads at most 600 MiB (now 960 to 1,020), nothing resident grows, and pass times stay within 1%.

**Step 2, one group per member, in the builder only.** Today's runtime accepts it unchanged: a group with one portal waits for one part. Only merged roots rebuild. *It passes if:*

| Check | Criterion |
|---|---|
| `MergeHierarchyTests`, random load and evict | Every item drawn exactly once at any cut, with any pages missing |
| `clod_parts_moves.py` | No hole, early or at rest; settled pictures match |
| Open pixels between pieces that touch, moving and still | No more than today |
| Merged clusters drawn | At most 10% more at the saved view |
| Culling | At most 2% slower |
| Settling after jumps | Not slower |
| Reads | Not higher. A saving of 2 to 5% is within the noise and is not required |

If culling is too slow, let small members share a cluster and a link with several targets. That is the same rule with larger member sets.

## 9. Where it belongs, and what to change in the plan

| Stage | Change |
|---|---|
| **2c, new**, after 2b and before 3 | Steps 0 to 2 above |
| 3 | Links have targets in any part. Portals have a link and a source entry. No directory words for groups with portals, no entry level page lists. The loader writes part numbers into targets. The unified builder takes member sets for terrain and voxels |
| 4 | A target's part is registered when a page that names it loads |
| 6 | Shorter: requests, use and eviction by page, inside a part. No counters of missing dependencies, no lists of groups that name a part |
| 7 | Deletes `g_clodRequestOnly`. Check that settling does not get slower |
| 8 | Pins only the bases of held roots. SARP builds roots of 8 regions, then tries 64. The pool grows by what this frees |
| 9 | Regions as nested parts under one root per world. Do it only if 81 roots are still too many |

Plan text to change:

| Section | New text |
|---|---|
| 0 | "One residency rule" becomes: every such question is a test of **page** words. Add: *a merged cluster refines into one member, so nothing waits for unrelated parts* |
| 2 | **Portal**: an instance and a link to the page it enters at. **Entry**: a page. Add **Link**, **Member set** and **Source entry**. **Base**: pinned for held roots only |
| 3.1 | Delete the rows for groups with portals in both tables, and "the base of every part its portals open" |
| 3.2 | "What cannot be made ordinary": a link may name a page of another part. Nothing else about portals is special |
| 3.3 | "When a portal is ready": when its link's targets and its source entry are usable. "Half of one placement refined": unchanged |
| 3.4 | Replace the table with section 2.1 here. "A group needs all its parts, even those off screen" holds only for member sets of more than one |
| 3.6 | Views ask for pages only |
| 4.1, 4.2 | Links with targets, as in section 5 here |
| 5.1 | Delete "Groups with portals need a counter" and "If anything in a group with portals is used" |
| 6 | Delete "Large groups with portals thrash" |
| 8, decision 3 | Was: a group loads all parts behind its portals. Now: **a cluster loads the parts it stands for, normally one** |

**For the owner to decide:** whether the memory freed from pinned bases goes to the pool or back to the system (section 6.4), and whether coarser off-screen regions in reflections are
acceptable. I would give it to the pool and accept the reflections.

## 10. Not checked

- Nothing was run on the GPU. The costs of runs, links and small clusters are counts, not times.
- Absolute reads in the simulation are lower than live, because it lacks most shadow requests, terrain, trees and LOD blocks. Compare its rows with each other, not with live numbers.
- Root heights are fitted to the terrain, not read from the recipes. Buildings and rocks hide nothing in it.
- It assumes that merged pages are packed as today.
- One session's evidence for the cause of the extra reads: section 2.4 needs step 0.
- Zorah, USD assemblies, skinned portals and voxel members were not measured.

Scripts are in `D:/SARPData/clodparts/design_pages`, outside the repository. Run in this order: `ex1.py` (copies the metadata out of the pack), `parse.py`, `ex2.py 300`, `ed.py` and `prov3.py`
(members), `exp.py`, `ter2.py`, `mk.bat`, `out/sim.exe` (views), `out/sim.exe 1 <MiB>` (full pool; `STEP4=1`, `UNPIN=1`), `pin.py` and `st.py` (bases, counts; run `pin.py` from `out`).
