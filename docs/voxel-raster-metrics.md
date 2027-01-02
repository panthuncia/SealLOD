# CLod voxel raster: what its work is good for

Counters for `Plugins/ClusterLOD/shaders/voxelSoftwareRaster.hlsl`: how many rays, pixel tests and writes each voxel pixel of the finished picture costs, and what became of every cube and cluster the raster was given.
They are for comparing builder revisions and raster changes. Off by default and compiled out: without them the shaders are the same, byte for byte, and no pass, pipeline or buffer differs.

## Reading them

From the SARP checkout (a forest of 8 x 8 trees, about 40 s for eight views; `--side 1` for one tree):

```
python scripts/clod_voxel_metrics.py run new.json --model tree.usda --cache <cache root built by the new builder>
python scripts/clod_voxel_metrics.py table old.json new.json [--of shadow] [--bins]
```

`table` prints the ratios below, two files as `old > new`, and every sum that does not hold; `--bins` adds them by the size of a cell. By hand: start the renderer with `ORGCLOD_VOXEL_METRICS=1` and ask it for
`clod.voxel_metrics.get`. That is a command of the control pipe, and in a scenario `ctx.Commands.Invoke("clod.voxel_metrics.get")`. The reply is JSON: `camera` and `shadow`, each with `frame`, `phase1` and, when it ran, `phase2`.

- **No time taken with the counters on counts.** The raster makes millions of atomic additions and every cube is gone through twice.
- The variable is read once, at the start. The counters are in `CLod::StreamingLoadCounter`, which is read back each frame anyway, so nothing is captured and no graph is built for them.
- `run` refuses more than 8 x 8 trees without `--any-size`. Counters are 32 bits.

## How they are made

- The raster (`CLOD_VOXEL_RASTER_METRICS=1`) counts what it does.
- Then a second kernel, the same file with `CLOD_VOXEL_RASTER_METRICS=2` (`clodVoxelRasterExamine.hlsli`), goes through the same clusters. It looks at every pixel of each cube's box without a depth test, and the visibility buffer
  says whose the pixel is. So *final* is the finished picture of the phase, not "nearest at the time".
- A third counts the voxel pixels of the picture, whoever drew them.

*Final* is after the voxel raster of a phase. Triangles that the same phase draws later, or the second phase, can still cover a pixel; `frame` divides by the second phase's picture when there is one.

## Numbers

| Name | |
|---|---|
| `clusters`, `cubes`, `cells` | given to the raster; occupied cells |
| `cubes_direct` | drawn cell by cell (a cell below 4 pixels); the others are traced |
| `cubes_behind` | of those, found behind the picture as a whole, before any cell is drawn |
| `pixel_tests`, `tests_behind` | pixels compared with the depth, and those not nearer. A cube found behind as a whole counts with all pixels of its box |
| `rays`, `rays_traced`, `rays_missed` | rays through a cube (traced) or against one cell; those that hit nothing |
| `cell_steps`, `rays_by_cell_steps` | cells the rays visited, 1 for a ray against one cell; the spread is of traced rays, 0 to 10 |
| `writes`, `nearest_at_the_time` | atomic writes, and those that were nearest at that moment |
| `box_pixels`, `covered_pixels`, `final_pixels` | pixels of the cubes' boxes; those over an occupied cell, hidden or not; those the picture has from the cube. At the top level `final_pixels` is the picture's own count (`picture_pixels`) for a camera's `frame` |

| Ratio | |
|---|---|
| `rays_per_final_pixel`, `pixel_tests_per_final_pixel`, `writes_per_final_pixel` | work for each pixel that remains |
| `covered_per_final_pixel` | layers of voxels behind each other: overdraw if nothing were tested |
| `box_per_covered_pixel` | how empty the boxes are: 1 is a full one |
| `cell_steps_per_ray`, `tests_behind_share`, `rays_missed_share` | |
| `cubes_passed_share` | of the cubes drawn cell by cell, those whose cells are drawn: not found behind as a whole |
| `visible_cubes_share`, `visible_clusters_share` | those with at least one final pixel |
| `lanes_at_work_share` | 32 cubes are drawn at a time, a lane each, and all wait for the one with the most pixels: pixels done, over 32 times the most. Pixels only, not the placing of cubes |
| `cells_per_cube`, `cubes_per_cluster`, `final_pixels_per_cube` | |

What became of a cube, the first that holds (`cubes_by_fate`); a cluster has the first that one of its cubes has:

| | |
|---|---|
| `visible` | has a pixel in the picture |
| `behind_same_phase` | covered, and voxels of the same phase are in front of some of it: what an earlier or better depth test could save |
| `behind_before` | covered, and only what was drawn earlier is in front. All hidden cubes of a shadow, whose pages keep no owners |
| `rays_missed` | its box has pixels and no cell is at one |
| `between_pixels` | its box has no pixel's center |
| `no_page` | a shadow: no page under it takes it |
| `off_screen`, `empty` | |
| `large` | drawn in tiles, or rejected for bad data: not looked at, so its pixels are missing in `final_pixels` of the phase |

`by_cell_pixels` and `by_cell_size` hold all of this by a cell's longest edge in pixels and in metres. The level of detail is not in the cluster's record; the cell's size in metres stands for it.

`checks` lists the sums that do not hold and must be empty: cubes against their fates, rays against misses and writes, tests against those behind and the rays, traced rays and steps against the spread, both halves of the bins against
each other, and the pixels found for the cubes against the voxel pixels of the picture.

## Test

`Regression_voxel_raster_metrics` (WARP) compares 15 scenes with numbers counted by hand, among them one cube, two behind each other, one behind triangles, one off the screen, one between the pixels and one that every ray misses. It
requires all sums, the same picture as without the counters, and that each of seven mistakes planted in the shader is noticed.
