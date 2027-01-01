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
