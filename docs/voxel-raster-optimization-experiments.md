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

| ms, before → after | aerial | mid | high | ground |
|---|---:|---:|---:|---:|
| Voxel raster, trees at rest | 15.1 → 3.3 | 9.0 → 2.2 | 8.1 → 1.5 | 14.7 → 3.0 |
| Voxel raster, trees in wind | 16.6 → 3.6 | 10.3 → 2.6 | 8.7 → 1.6 | 16.4 → 3.5 |
| Voxel shadow raster, trees in wind | 2.8 → 1.2 | 2.4 → 0.66 | 0.85 → 0.54 | 37.9 → 6.2 |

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

## Shadow pages are tested before the trace (kept)

The page of a texel was looked at after its ray was traced. In wind, voxel shadow raster, ms, swapped in one session:

| | aerial | high | ground |
|---|---:|---:|---:|
| Test after the trace | 1.34 | 0.40 | 12.5 |
| Before, for every texel | 1.43 | 0.47 | 6.3 |
| Before, once for a cube that lies in one page | 1.21 | 0.40 | 5.3 |
| Both: once for a cube in one page, every texel for others | 1.26 | 0.41 | 3.8 |

The last is what is built. The ground view's time depends on the pages the camera's path has left; compare only within a session.

## Where the rest goes

Without its pixels the new raster takes 0.74 of 3.3 ms (aerial) and 0.81 of 3.0 (ground). Not posing cubes by their bones saves 0.05. So
2.2 to 2.6 ms are pixels: aerial 46.5 million projected, 25.4 million traced after the depth test, 7.2 million written, for 4.1 million on
the screen; ground 52.6, 15.5 and 4.8 million.
