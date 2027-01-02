# CLod voxel raster: optimization experiments

`CLodOpaque::VoxelSoftwareRasterizePass1` and `CLodShadow::VoxelSoftwareRasterizePass1` (`Plugins/ClusterLOD/shaders/voxelSoftwareRaster.hlsl`,
`VoxelRasterCS`), on a forest of 72 x 72 pines, 9 m apart: `Scripting/Scenarios/VoxelForest.cs`, model `pine_4` (a part of the Baltic pine).
2560×1600, RTX 5070 Laptop (GB206), default lighting. Times are the statistical sampler's, 100 samples, spread about ±0.3%. NVPerf for counters only.

Views: *aerial* over the forest at 90 m looking to its horizon, *mid* down at trees 130 to 250 m away, *high* from 420 m (a voxel is about a
pixel), *ground* between the trunks.

## Where the work went (2026-12-31)

| | aerial | mid | high | ground |
|---|---:|---:|---:|---:|
| Clusters | 147K | 69K | 97K | 170K |
| Pixels of the cubes' rectangles | 98.9M | 55.6M | 46.3M | 136.9M |
| behind the depth already there | 46.3M | 20.8M | 13.1M | 103.2M |
| traced | 52.6M | 34.8M | 33.2M | 33.7M |
| traced and missed | 45.2M | 29.4M | 30.0M | 28.8M |
| written | 7.4M | 5.4M | 3.3M | 4.9M |

86% of the traces missed: the rectangle was that of a sphere around the cube, rounded out to whole pixels, for cells one or two pixels wide.
NVPerf: issue active 53%, occupancy 28%, 120 registers, 2,564 bytes of shared memory a group, 13.3 of 32 lanes, DRAM 2.7%. So the pass was
limited by the instructions it ran, not by memory.

## One kernel without shared memory (kept)

The old kernel had one lane load a cluster, put it in shared memory, prepare 16 cubes at a time and queue their pixels there. The new one has
every lane load what the cluster shares and take every 32nd cube. What changed for the work itself:

- a cube goes to the view in one step (cells, assembly, bone, view) as a corner and three edges; its rays come from three cross products;
- its rectangle is that of its occupied cells' box, and holds only pixels whose center can hit;
- a small cube's pixels are its lane's; those of a cube over 32 pixels are shared by the wave (16 to 256 made no difference);
- the walk through the cells stays in the occupied bounds and steps one packed index.

Steps, aerial, hot-swapped in one session: old 15.0 ms; new kernel with the old walk 5.6; with a test of every occupied cell in place of the
walk 7.6; with the new walk 3.4.

The table compares two whole checkouts, each with its own program and shaders (SARP `d60afbe`, and the queue of cluster numbers below), run one after the other through the same views in
the same order. The wind is frozen (`--script-fixed-dt 1e-7`), so both draw the same shadow pages each frame.

| ms, before → now | aerial | mid | high | ground | ground, moving |
|---|---:|---:|---:|---:|---:|
| Voxel raster, trees at rest | 15.1* → 3.6 | 9.4 → 2.3 | 8.5 → 1.7 | 15.2 → 3.4 | 15.1 → 3.4 |
| Voxel raster, trees in wind | 16.5 → 3.8 | 10.3 → 2.7 | 8.8 → 1.7 | 16.3 → 3.7 | 16.3 → 3.7 |
| Voxel shadow raster, trees at rest | not measured → 0.01 | 3.6 → 0.01 | 0.84 → 0.01 | 73.7 → 0.01 | 68.2 → 0.01 |
| Voxel shadow raster, trees in wind | 2.9 → 1.3 | 2.3 → 0.66 | 0.88 → 0.55 | 34.6 → 3.1 | 30.8 → 3.2 |

(*) From an earlier launch: this one was still loading in that view.

Two traps, both found by pictures or tests, not by times:

- A camera's axes are not exactly of unit length. Projecting on them, in place of the inverse of `viewInverse`, moved rays by up to a pixel at
  the screen's edge, and the resolve, which traced its own way, found nothing there: black pixels. The resolve now builds the same cube and
  the same ray (`clodVoxelRasterCube.hlsli`) and takes the nearest cell when rounding still differs. This also made material evaluation
  0.2 to 0.4 ms cheaper.
- At a cube's far face rounding let the walk step out and name a cell of another row: 1.5% of the hits were invented.
  `Regression_vsm6_voxel_cube_geometry` compares the shared code with a reference in double precision.

## Shadows of trees at rest are cached (kept)

The voxel shadow raster took 82 to 99 ms at ground level with a still camera and no wind: 483 pages were cleared and drawn again every frame.
Every skinned caster went to the dynamic shadow layer whether anything moved it or not. While nothing displaces foliage
(`Frame::deformationAtRest`, no wind displacement scale), foliage that only wind moves is now drawn into the static pages like a rigid caster.
99.5 → 0.01 ms still, 0.05 with a moving camera. In wind it is drawn every frame as before.

## Occlusion tests for posed nodes and voxel leaves (dropped)

Voxel clusters are tested against the frustum only, and nodes of skinned meshes are not tested against the depth pyramid. With both tests
added (phase 1 against the last frame, replay in phase 2) the raster got 0.1% fewer clusters, also at ground level, and culling took 0.1 to
0.3 ms more. The needles leave holes everywhere, so nearly every texel of the pyramid holds something far away.

## Cubes around the camera (kept)

A cube of more than 2,097,152 pixels was dropped, a limit taken over from the old kernel. A view of 2560 x 1600 has 4,096,000, so a coarse
cube around the camera left a hole. The limit is now a whole 7680 x 4320 view. That alone cost 210 to 320 ms, because every box that crosses
the camera's plane was given the whole view. Such a box has a true rectangle too: it is endless only on the sides that reach across the
view's axis. With it, 48 to 55 ms where the cubes used to be missing, and 32 ms, as before, where none was. That is with level 3 forced on
trees within arm's reach; no ordinary view has such cubes. In a shadow map, which is 16,384 texels wide, a cube over a page's worth of
texels is walked page by page, and only pages that take it are traced.

Since 1 January 2027 a cluster's group traces no cube of more than 16,384 pixels. It cuts the cube into tiles (256 x 256 pixels, in a shadow
1,024 x 1,024 texels walked page by page), and a second dispatch has a group for each. The picture stays the same to the bit
(`voxel_raster_guard_gpu.cpp`, on WARP). Before, one cluster of 128 cubes with a bone matrix of 1e15 traced 128 whole views, 32.8 million
pixels at 640 x 400. Such cubes are now rejected: for large cubes only, the group checks that the numbers of the cube's rays are finite. A pass holds
32,768 tiles for rigid and as many for skinned clusters, 242 cubes over a whole 3840 x 2160 view each; cubes past that lose tiles. The log warns of rejected
cubes and of lost tiles (`CLodVoxelRasterGuard.h`). A cube of 32 pixels or less runs no instruction more. The time on the GPU is not measured yet.

## Shadow pages are tested before the trace (kept)

The page of a texel was looked at after its ray was traced. In wind, voxel shadow raster, ms, swapped in one session:

| | aerial | high | ground |
|---|---:|---:|---:|
| Test after the trace | 1.34 | 0.40 | 12.5 |
| Before, for every texel | 1.43 | 0.47 | 6.3 |
| Before, once for a cube that lies in one page | 1.21 | 0.40 | 5.3 |
| Both: once for a cube in one page, every texel for others | 1.26 | 0.41 | 3.8 |

The last is what is built. The ground view's time depends on the pages the camera's path has left; compare only within a session.

## The queue holds numbers of visible clusters (kept)

A record of the raster's queue was 56 bytes, a copy of what the visible list holds, and there were 1,048,576 of them: a forest of whole pines wants 1.3 to 1.8 million, and what did not fit left holes. An entry is
now the cluster's number in the visible list, and a queue has as many places as that list (`clodVisibleClusterCapacity`), so the list is always full first. When it is, the clusters past its end are dropped and
counted (`raster_dropped`), and leave holes. Four queues take 61 MiB for 4,000,000 places each; four took 224 MiB for a quarter of the places.

Loading the rest again costs the raster 4 to 5%. Two builds, each launched twice, trees at rest, ms:

| | aerial | mid | high | ground |
|---|---:|---:|---:|---:|
| 16 bytes: number, skinning row, addresses in the page (244 MiB) | 3.47, 3.47 | 2.20, 2.24 | 1.54, 1.60 | 3.12, 3.21 |
| 4 bytes: number (61 MiB) | 3.60, 3.64 | 2.34, 2.29 | 1.68, 1.67 | 3.37, 3.37 |

The shadow raster shows no difference. The short entry is kept: 0.15 ms for 183 MiB.

The entry's size goes from the program to the shaders as `CLOD_VOXEL_RASTER_WORK_STRIDE`, and they do not compile when their struct has another. That is because of a GPU hang (2026-12-31, 07:58, device removed
0x887A0006, three nvlddmkm events 153): a program built for 16-byte entries ran staged shaders that read 56-byte records, so cubes, bones and rectangles were garbage. DRED named `CLodOpaque::VoxelSoftwareRasterizePass1`
as not finished, without a page fault. It never was in a commit. Two rules follow: the target `BasicRenderer` builds only the library, `BasicRendererDemo` the program; and shaders are swapped under a running program only
when nothing they share with it has changed. To compare old with new, use two checkouts.

## Depth test for all of a small cube's pixels before the trace (dropped)

A mask of the pixels that pass the depth test, then a loop over its bits. Two readings each, ms: aerial 3.56, 3.48 without and 3.57, 3.56 with; ground 3.37, 3.23 and 3.18, 3.27. No gain.

## Occlusion tests of voxel leaves, again (kept)

The tests dropped above were judged on `pine_4`. A forest of 72 x 72 whole pines is another case: 1.4 to 3.0 million clusters of about 20 cubes. Clusters whose every pixel is behind what is drawn already:

| | aerial | mid | high | ground |
|---|---:|---:|---:|---:|
| Whole pines, share of the clusters | 56% | 26% | 36% | 73% |
| their share of the projected pixels | 32% | 14% | 13% | 46% |
| `pine_4`, share of the clusters | 2% | 0% | 0% | 38% |

The new test takes the leaf's posed sphere and reads every texel of its rectangle, at most 6 x 6, at a finer level than the four corners read before. What seems hidden in the last frame's depth is tested again in phase 2. Whole pines, ms, two
readings each, switched by one condition in the shader:

| | aerial | high | ground | ground, moving |
|---|---:|---:|---:|---:|
| Voxel raster, off | 22.7, 22.6 | 12.3, 12.5 | 21.3, 21.6 | 21.3, 21.6 |
| on | 22.3, 22.3 | 12.5, 12.4 | 13.1, 13.3 | 13.3, 13.3 (both phases) |
| All passes, off | 32.8, 32.6 | 17.9, 18.0 | 34.5, 35.0 | 35.6, 35.2 |
| on | 32.8, 32.8 | 18.3, 18.1 | 28.7, 29.1 | 29.5, 29.6 |

From the air it finds almost nothing (1% of the clusters): the spheres are too wide on the screen for the gaps between needles. At 58% of their size, about what a perfect box would give, it would be 11%. Last frame's matrices are loaded at the test;
taken from the camera loaded at the top, they cost 0.5 to 1.1 ms more in every view.

Over all views, still and moving (31 December, two readings a side, trees posed but at rest: the wind plugin was on, its displacement scale at the default 0): on `pine_4` no pass differs by more than the readings of one side do (all passes: aerial 6.67, 6.83 off, 6.70, 6.72 on; ground 9.99, 9.97 and 10.02, 9.89). On the whole pines culling 1 costs 0.1 to 0.3 ms more from the air and at mid height, and the sum stays within 0.3 ms: aerial moving 30.83, 30.78 off, 30.80, 31.34 on; mid moving 21.24, 21.47 and 21.21, 21.54; high moving 17.05, 17.18 and 17.09, 17.24. So it is kept for the 5 to 6 ms on the ground.

The GPU hung once during an earlier check of this step, with the test switched off (`docs/open-defects.md` of SARP).

## Small cells are drawn directly (kept)

A cube whose cells take less than 4 pixels each (the rectangle around one cell, so cells up to about 1.5 pixels wide) is no longer traced in each pixel of its rectangle. The kernel steps through its occupied cells and
tests each in the 1 to 4 pixels around its place, by the same ray and against the same cube's near depth. The atomic minimum keeps the nearest cell, which is what the trace finds. Before that it reads the cube's rectangle, up to 32 pixels, until
one is not nearer than the cube. Posed cubes, both phases and perspective or orthographic views take this path. Shadows, larger cells and cubes deep enough for their distance to change their cells' size are traced as before.

Voxel raster, both phases, ms, swapped in one session, averages of two readings (wind: one, strength 0.3, every tree bends):

| before → now | aerial | mid | high | ground |
|---|---:|---:|---:|---:|
| Whole pines, at rest | 22.45 → 21.67 | 14.80 → 13.75 | 12.48 → 12.58 | 13.38 → 12.43 |
| Whole pines, in wind | 22.58 → 21.81 | 14.70 → 13.87 | 12.70 → 12.58 | 13.91 → 13.00 |
| `pine_4`, at rest | 3.58 → 3.21 | 2.35 → 1.88 | 1.61 → 1.78 (1.70 → 1.70 in the next session) | 3.34 → 3.14 |

The whole pine gains little because 13.8 of its 22.5 ms (aerial) remain when no pixel is looked at: 2.9 million clusters of 19 cubes. Aerial, millions: pixel tests 196.9 → 149.5, rays 47.1 → 22.5, rays that miss 34.7 → about 7,
writes 12.4 → about 15.
A fit of four costs over the eight whole-pine readings (0.4 ms off at most before, 0.13 now; only four views, so trust the order and not the digits), ns:

| | cluster | cube | test that ends at the depth | ray |
|---|---:|---:|---:|---:|
| traced | 4.1 | 0.09 | 0.008 | 0.094 |
| directly (the steps from cell to cell are in the ray's cost: about 5 cells for each) | 4.0 | 0.11 | 0 | 0.16 |

For a cache of 0.05 million clusters, 5 million cubes, 32 million voxels and 100 to 165 million rectangle pixels this gives, as an estimate, about 3.5 to 4.5 ms traced and 2.5 to 3 ms directly.

The pictures agree. The depth differs by more than a thousandth in 0.05% of the pixels (aerial 0.049%, mid 0.057%); the same shader twice gives up to 0.008%. Nearly all of them are nearer now: the walk stops a millionth of the depth
short of the box's far face, which at 200 m is a few thousandths of a cell, and passes cells it only grazes there. The resolve, which traces, finds no cell in these pixels and takes the nearest one. Stopping the direct
test as early loses about as many pixels instead (0.036% farther), so it does not. Tile means of the lit picture differ as much as two pictures of one shader do.
`Regression_vsm6_voxel_cube_geometry` compares the direct path with the trace and the reference (36 of 110,077 pixels differ, all at edges).

Tried and dropped, ms, whole pines aerial unless noted:

- Limits: 2 pixels a cell loses most of the gain (`pine_4` mid 2.05 against 1.70 at 4), 8, 16 and no limit are within the noise of 4. A limit by the cube's rectangle (cells' tests at most 1, 1.5, 2 or 3 times its pixels) is no better.
- The cell's own depth against the buffer after the hit test, in place of the cube's near depth before it: 23.8 against 22.4.
- One loop over all cells and pixels in place of nested ones: 23.5 against 20.9.
- One linear hit test for all of a cube, in place of each pixel's ray: 3.02 against 3.05 (`pine_4`), and less exact.
- Without the test of the cube's rectangle: ground 12.84 against 11.95, aerial 21.9 against 21.7; `pine_4` aerial 3.12 against 3.22 the other way. Reading it only when it is small against the cells' tests: no gain.
- No loop for a lane's own traced cube (all others by the whole wave): no difference. A kernel without any trace: 20.9 against 21.9, `pine_4` 2.93 against 3.09. Registers are 80 either way, so what it saves is a cost for each cluster, and
  a second queue is not worth it once there are fewer clusters.
- Shadows directly: aerial 4.96 and 5.00 against 4.61 and 4.69 traced, ground and high the same.

## Where the rest goes

Without its pixels the new raster takes 0.74 of 3.3 ms (aerial) and 0.81 of 3.0 (ground). Not posing cubes by their bones saves 0.05. So
2.2 to 2.6 ms are pixels: aerial 46.5 million projected, 25.4 million traced after the depth test, 7.2 million written, for 4.1 million on
the screen; ground 52.6, 15.5 and 4.8 million.

## Where the time goes with clusters of 90 to 120 cubes (2027-01-01)

Whole Baltic pine, revision 16, 72 x 72 trees at rest, 2560x1600, RTX 5070 Laptop; voxel raster in ms, both phases (the second is 0.02). One launch a row, the unchanged shader timed between the variants. *aerial* was read before the
graph rebuild that a grown list causes, *up* (into the near crowns from the ground) and *ground* after it; each difference is between readings in the same state. Further words: `voxel-raster-metrics.md`.

**Each step done twice**, the picture unchanged:

| added by doing twice | aerial, 5.28 | up, 9.35 | ground, 5.34 |
|---|---:|---:|---:|
| placing the cubes | +0.40 | +0.71 | +0.58 |
| the test of a cube's rectangle | +0.40 | +1.16 | +0.74 |
| drawing cells | +3.41 | +4.90 | +2.39 |
| of that, the write alone | +0.65 | +1.19 | |
| traced cubes, small and large | none | none | none |
| all | +4.46 | +7.48 | +4.08 |

A cell's place, the depth read and the ray done twice alone add nothing that can be measured; the compiler may have folded them. Traced cubes read 0.15 to 0.38 *less* when doubled, so differences of that size are noise here.

**Stopping early**, no occlusion tests on either side: group start 0.15 (aerial) and 0.30 (up), cluster loaded 0.36 and 0.76, cubes placed 0.99 and 1.87, all 5.19 and 9.10. Without bones 5% and 4% less.

**One tree** (one launch): 0.55 ms at 15 m, 0.31 at 30 m, 0.16 at 60 m. Drawing cells twice adds 67%, 67% and 47%, the rectangle's test 2 to 8%, placing 3 to 5%. The same picture as in the forest.

**NVPerf** (aerial / up, after a rebuild): 9.9 / 11.1 of 32 lanes at work in an average instruction, issue active 56 / 53%, occupancy 43%, 80 registers, L1 hits 68 / 78%, L2 95%, DRAM 10.5 / 5.5%. Most stalls wait for memory.

**What the work was good for** (metrics, 8 x 8 trees at rest, phase 1; no voxels in *mid* and *wide*, in 72 x 72 trees many of these are quite different, see "The 8 x 8 forest was not like the large one" below):

| | aerial | ground | up | inside | one tree, 30 m |
|---|---:|---:|---:|---:|---:|
| cubes with a visible pixel | 16% | 24% | 18% | 14% | 26% |
| hidden by voxels of the same phase | 60% | 46% | 58% | 68% | 63% |
| hidden by what was drawn before | 0 | 10% | 9% | 8% | 2% |
| off the screen | 19% | 17% | 10% | 8% | 0 |
| clusters with a visible pixel | 76% | 77% | 72% | 63% | 91% |
| cubes that pass the rectangle's test | 60% | 64% | 59% | 51% | 66% |
| layers of voxels (covered / final pixels) | 7.1 | 5.1 | 7.9 | 12.0 | 5.4 |
| pixel tests / final pixel | 16.9 | 11.6 | 20.2 | 27.9 | 10.7 |
| rays / final pixel | 5.5 | 3.8 | 4.8 | 5.0 | 3.9 |
| writes / final pixel | 3.8 | 2.7 | 3.1 | 3.8 | 3.0 |
| rays that miss | 31% | 29% | 35% | 25% | 24% |
| box / covered pixels | 3.7 | 3.9 | 4.5 | 3.8 | 2.8 |
| occupied cells a cube | 4.0 | 4.0 | 4.0 | 3.7 | 4.2 |
| lanes with a pixel to do | 19% | 18% | 19% | 18% | 18% |

Nearly all cells are 0.5 to 1 pixel wide, and nearly all rays are against one cell, so a ray has one step.

**Hidden work is not what costs.** The raster run a second time over its own finished picture knows all depths in advance, which no occlusion test can beat:

| | aerial | up | ground | |
|---|---:|---:|---:|---|
| first run, ms | 5.27 | 9.32 | 5.31 | 72 x 72, before and after a rebuild alike |
| second run, ms | 4.59 | 8.54 | 4.54 | two launches, one with the second run |
| cubes that pass, first > second | 60 > 32% | 59 > 42% | 64 > 47% | 8 x 8 |
| rays, millions | 2.60 > 1.02 | 8.60 > 4.35 | 1.84 > 1.01 | 8 x 8 |
| writes, millions | 1.80 > 0.70 | 5.56 > 2.81 | 1.31 > 0.73 | 8 x 8 |

44 to 61% fewer rays and writes, 8 to 15% less time. Drawing the list from last to first changes -3 to +1%. So the earlier guess, that the near views pay for hidden cubes, is wrong, and a depth mask, sorting from front to back or an
occlusion test for each cube have at most these 8 to 15% to gain, before their own cost. (Wrong for a test that leaves cubes or clusters out, see *The limits of occlusion ideas, measured again*.)

What fits all of this, though it is not proven by a test of its own: 32 cubes are drawn at a time and all lanes wait for the one with the most pixels. Less work in most lanes does not shorten the longest one.

### Remedies, ranked

Gains are of the voxel raster's time. "Bound" is measured, "guess" is not. 1 is built and 2 was tried: see "The cells are dealt out" below.

| | Remedy | Gain | How sure | Cost to build | Picture | Metric that should move |
|---|---|---|---|---|---|---|
| 1 | Even out the lanes: test and place 32 cubes, then deal the cells of those that pass out to all lanes (prefix sum over the cells' counts, the cubes' places in shared memory) | 20 to 35%, a guess; the cells' share of the time, 45 to 65%, is above it | middling: three measurements point at it, the cost of sharing places is unknown | middling, one kernel | same | `lanes_at_work_share` 0.19 to above 0.6 |
| 2 | The small version: each lane goes on with its own next cube (3 or 4 a cluster) without waiting for the others; large cubes afterwards | 5 to 15%, a guess | low: lanes then place cubes at different times | small, shader only. A quick first test for 1 | same | `lanes_at_work_share` to about 0.3 |
| 3 | Cubes tested against the last frame's depth, the failed ones again after the phase | (2027-01-02: the bound was wrong, a perfect test saves 45 to 72%) at most 8 to 15% (bound) less the second test | high that it is not more | large: a list for the second phase, last frame's place of each cube | same | `cubes_passed_share` 0.60 to 0.32 (aerial), `writes_per_final_pixel` 3.8 to about 1.5 |
| 4 | Fewer atomic writes: compare once more just before the write, or keep a cube's nearest cell for each pixel first | at most about 12% (the write done twice) | middling; the cell's own depth test was dropped before | small | same | `writes_per_final_pixel` |
| 5 | Less work for each cluster (larger queue entries) | at most 7% (bound: 0.36 of 5.19, 0.76 of 9.10) | high | 183 MiB before | same | none |
| - | Drawing from front to back, depth mask before the loop | none in practice (bound as 3; the order measured at -3 to +1%) | high | | | |

Earlier verdicts that deserve another look, because they were made with 20 cubes a cluster, less than one a lane: the kernel with a queue in shared memory (now 1) and one loop over cells and pixels (now 2). Not worth one: larger queue
entries, and the second queue without traces.

Proposals for the builder, none tried:

- **Cubes of like cost beside each other**: 32 cubes in a row are drawn together, so sort a cluster's cubes by their number of cells. Costs nothing at run time and does not change the picture. `lanes_at_work_share`; gain unknown, and limited, because
  which cubes pass the test stays random.
- **Fuller cubes**: 4 of 64 cells are occupied and the box has 3.7 times the pixels its cells cover. Twice the cells a cube halves the cubes, and placing and testing them is 0.8 ms (aerial) to 1.9 ms (up). `cells_per_cube`, `box_per_covered_pixel`.
- **Larger cells far away**: cells are 0.5 to 1 pixel wide, 2 visible pixels for each visible cube. One pixel a cell would be up to half the cells, but this is a choice of quality: it changes the picture.
- **Smaller clusters: not worth it.** 76% of the clusters are visible with 16% of their cubes, but better culling is under the bound of 3, and each cluster costs.

## The cells are dealt out (kept, 2027-01-02)

Remedy 1 of the ranking, `VoxelRasterDrawCells`. The lanes place and test 32 cubes as before. Then the cells of the cubes that passed are one row, and lane *i* takes cells *i*, *i* + 32, ... of it, whichever cube they belong to. A
lane finds the cell's cube from a prefix sum of the cells, and reads the cube's place and rays from the lane that placed it (`WaveReadLaneAt`). Traced cubes, tiles and shadows are as before.

- **No limit and no memory.** Nothing is stored, so no row is too long (the most is 32 cubes of 64 cells, 64 rounds) and no cell can be dropped. Groupshared memory stays unused: the cubes' places would take 4.2 KB a group, which leaves room for
  about 11 groups in 48 KiB.
- **Bones** are read in one place, as before.

Whole Baltic pine, revision 16, 72 x 72 trees, 2560x1600, RTX 5070 Laptop. The same program with the two shaders, two launches a side in the order before, now, now, before, 58 graph builds in each (one tree: 16 in each). GPU ms, averages:

| | voxel raster, before > now | | all passes, before > now |
|---|---:|---:|---:|
| aerial | 5.38 > 3.58 | -33% | 18.68 > 16.99 |
| mid | 4.29 > 2.75 | -36% | 17.62 > 16.34 |
| high | 1.92 > 1.25 | -35% | 14.96 > 14.47 |
| sixty | 4.94 > 3.21 | -35% | 18.15 > 16.65 |
| wide | 4.18 > 2.66 | -36% | 17.70 > 16.46 |
| ground | 5.43 > 4.09 | -25% | 21.96 > 20.76 |
| up | 9.58 > 6.67 | -30% | 28.84 > 26.24 |
| inside | 8.02 > 6.08 | -24% | 29.59 > 27.81 |
| gale, aerial | 5.08 > 3.55 | -30% | 20.89 > 19.43 |
| gale, ground | 6.77 > 5.01 | -26% | 30.90 > 29.17 |
| one tree, 15 m | 0.51 > 0.38 | -25% | 9.10 > 8.83 |
| one tree, 30 m | 0.28 > 0.19 | -32% | 8.00 > 7.78 |
| one tree, 60 m | 0.14 > 0.11 | -21% | 7.12 > 6.97 |
| one tree, 125 m | 0.09 > 0.07 | | 6.96 > 6.78 |

The shadow raster reads 1.37 > 1.29 (gale, aerial) and 4.74 > 4.69 (gale, ground). That is noise: DXC gives the same code as before for all shadow and tile variants.

**The picture.** At rest the depth is the same to the bit in all pixels of 72 x 72 trees (aerial, mid, high, ground, up, inside).

**Lanes with a pixel to do** (`lanes_at_work_share`, at rest):

| | aerial | ground | up | inside | mid |
|---|---:|---:|---:|---:|---:|
| 72 x 72, before > now | 0.18 > 0.45 | 0.15 > 0.45 | 0.16 > 0.46 | 0.16 > 0.45 | 0.20 > 0.45 |
| 8 x 8, before > now | 0.19 > 0.44 | 0.18 > 0.44 | 0.19 > 0.46 | 0.18 > 0.45 | |

Clusters, cubes, cells, covered and final pixels are the same as before. Counts that depend on which cluster is drawn first move a little: in 72 x 72 trees rays and writes by +6 to +7% in *aerial* and *mid*, by less than 1.5% in the others. The share
stays under the 0.6 that was hoped for, probably because a cell has one to four pixels and 32 lanes wait for the cell with the most.

**So the guess about the cause was right**: the same cells, dealt out evenly, take 24 to 36% less time in the large views.

### A trap: `&&` in a wave operation

The first version lost cells: 4 to 9% of the pixels at rest had another depth, most of them farther away. It asked `WaveActiveBallot(cellCount != 0u && firstCell < base)`. `&&` is a branch in HLSL 2021, and DXC moved the ballot into both sides of it, so lanes
without cells counted only each other. WARP did not show it, since the tests there replace the wave operations. So: no `&&`, `||` or `?:` in a wave operation's argument, but `select`, or a value computed before.
`Regression_voxel_raster_cells` now also counts the wave operations in the compiled kernel. In the other variants of the voxel raster DXC left as many ballots as their text has.

Only the comparison of depths found it. The times looked good.

### Tried and dropped

Against the raster before (B) or against the kept version (K), voxel raster, one launch a row, the base timed between the variants:

| | | aerial | up | ground |
|---|---|---:|---:|---:|
| Remedy 2: each lane goes on with its own next cube, one cell a step | B | +23% | +31% | +28% |
| the same, looking for the next cube that passes in an inner loop | B | +45% | +56% | +51% |
| Cubes' places in groupshared memory instead of lane reads (*) | B | +18% | +29% | +39% |
| The pixels that pass the depth test dealt out once more | K | +49% | +47% | +46% |
| One loop over a cell's pixels in place of two | K | +9% | +10% | +10% |
| Cells clamped to the screen, not to the cube's rectangle (2 words less to read) | K | 0 | -1% | -1% |
| Without the test of the cube's rectangle | K | -4% | -6% | +8% |

(*) Measured with the faulty ballot, so with cells missing. The pictures of remedy 2's variants were not compared.

- Remedy 2 is no cheap version of remedy 1. My guess at the reason: lanes that place a cube while others draw cost more than waiting did.
- Fewer words to read and fewer alive at a time pay: the first version took 21 to 23% off in *aerial*, the rectangle in two words instead of four made it 29 to 30%, the rays read after the cell's pixels are known 32% (all three with the faulty ballot).
- The rectangle's test was left in: what it costs from the air it saves on the ground.

## The 8 x 8 forest was not like the large one (2027-01-02)

The metrics in 72 x 72 trees (`voxel-raster-metrics.md` has the table). The small forest was right about the lanes, the size of the cells, rays that miss and how empty the boxes are. It was wrong about what is hidden:

- **Views from among the trees are far more covered.** Layers of voxels: *ground* 26, not 5; *up* 21, not 8; *inside* 31, not 12. From the air 11, not 7. The small forest ends after eight trees, and behind it there is sky.
- **Most cubes there are for nothing.** 4 to 7% have a visible pixel, not 14 to 24%. 27 to 41% of the clusters do, not 63 to 77%, so the earlier verdict that culling clusters more finely has little to gain holds only from the air (73%).
- **The test of a cube's rectangle does most of the work there**: 22 to 34% of the cubes pass, not 51 to 64%.
- **Size does not follow the view.** *inside* has 3.4 times the cubes of the small forest, *ground* 21 times, and *mid* has no voxels at all in the small one.

### The limits of occlusion ideas, measured again (2027-01-02)

One launch, 72 x 72 trees, 2560 x 1600, the raster with its cells dealt out. A probe drew the finished picture, marked what has a visible pixel, cleared the voxel pixels and drew again, leaving out what a perfect test would. Saved of the present
raster's time, without the cost of the test:

| View | Raster now, ms | All depths known in advance | Perfect test for each cluster | Perfect test for each cube and cluster |
|---|---:|---:|---:|---:|
| *aerial* | 3.58 | 0.38 (11%) | 0.27 (8%) | 1.6 (45%) |
| *up* | 6.67 | 0.43 (6%) | 2.86 (43%) | 4.3 (64%) |
| *inside* | 6.08 | 0.38 (6%) | 3.23 (53%) | 4.4 (72%) |
| *ground* | 4.09 | 0.34 (8%) | 1.86 (45%) | 2.8 (69%) |

- **Knowing the depths is not the limit it was taken for.** A raster that knows all depths still starts every cluster and projects every cube. The old verdict, at most 8 to 15% for any occlusion idea, is wrong for ideas that leave clusters or cubes out.
- **Among the trees a finer culling of clusters is worth building next**: half of the raster, if the test were perfect and free. From the air it is not.
- The skipped clusters still had their group start in these figures (an earlier estimate: 0.15 ms *aerial*, 0.30 *up*), so a list without them saves a little more.
- The second picture was not compared bit for bit with the first. The passes after it cost the same.
- A test of each cluster's sphere is built (`culling-optimization-experiments.md`, "Each voxel cluster is tested for occlusion"). Measured with 4 texels: 0.8, 1.4 and 0.5 ms less raster (*up*, *inside*, *ground*), 0.65, 1.15 and 0.37 after the cost of the test, nothing from the air.

### What is left

- 45% of the places have a pixel. Cubes of like cost beside each other (a proposal for the builder above) matters little now: only the test of the rectangle still goes cube by cube.
- Small traced cubes still wait for the one with the most pixels. In shadows all cubes are traced: `lanes_at_work_share` is 0.05 in the one view that has small ones (8 x 8). Not studied.
