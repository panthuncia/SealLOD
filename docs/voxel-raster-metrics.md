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
| `clusters`, `cubes`, `cells` | given to the raster; occupied cells. Since 2027-01-02 the culling leaves out clusters that are behind the picture as a whole (`CLOD_VOXEL_CLUSTER_OCCLUSION`): these are in no fate, and one put off to phase 2 counts there |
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
| `lanes_at_work_share` | 32 cells are drawn at a time, a lane each, and all wait for the one with the most pixels: pixels done, over 32 times the most. The same for 32 small traced cubes at a time. Pixels only, not the placing of cubes. Until 2027-01-02 a lane drew all cells of its cube (`voxel-raster-optimization-experiments.md`, "The cells are dealt out"): values from before are 0.18 to 0.19 and measure the same thing |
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

## The forest of 72 x 72 trees

Whole Baltic pine, revision 16, at rest, 2560x1600, first phase, 8 x 8 > 72 x 72 trees, before each cluster was tested for occlusion. The raster from before the cells were dealt out, except for the last row. No voxels in *mid* of the small forest.

| | aerial | ground | up | inside | mid |
|---|---:|---:|---:|---:|---:|
| clusters, thousands | 12 > 118 | 10 > 185 | 51 > 242 | 75 > 259 | 76 |
| cubes, millions | 1.5 > 12.9 | 0.9 > 18.8 | 4.6 > 24.7 | 8.2 > 27.6 | 8.8 |
| `visible_cubes_share` | 0.16 > 0.12 | 0.24 > 0.05 | 0.18 > 0.07 | 0.14 > 0.04 | 0.20 |
| hidden by voxels of the same phase | 0.60 > 0.75 | 0.46 > 0.64 | 0.58 > 0.65 | 0.68 > 0.68 | 0.67 |
| hidden by what was drawn before | 0 > 0 | 0.10 > 0.17 | 0.09 > 0.17 | 0.08 > 0.12 | 0 |
| off the screen | 0.19 > 0.08 | 0.17 > 0.05 | 0.10 > 0.05 | 0.08 > 0.07 | 0.09 |
| `visible_clusters_share` | 0.76 > 0.73 | 0.77 > 0.36 | 0.72 > 0.41 | 0.63 > 0.27 | 0.89 |
| `cubes_passed_share` | 0.60 > 0.56 | 0.64 > 0.24 | 0.59 > 0.34 | 0.51 > 0.22 | 0.69 |
| `covered_per_final_pixel` | 7.1 > 10.7 | 5.1 > 26.2 | 7.9 > 20.7 | 12.0 > 31.3 | 6.5 |
| `pixel_tests_per_final_pixel` | 16.9 > 25.6 | 11.6 > 61.4 | 20.2 > 63.1 | 27.9 > 74.2 | 15.9 |
| `rays_per_final_pixel` | 5.5 > 7.1 | 3.8 > 5.6 | 4.8 > 6.1 | 5.0 > 6.0 | 6.3 |
| `writes_per_final_pixel` | 3.8 > 5.0 | 2.7 > 4.4 | 3.1 > 4.3 | 3.8 > 4.6 | 3.9 |
| `rays_missed_share` | 0.31 > 0.30 | 0.29 > 0.21 | 0.35 > 0.31 | 0.25 > 0.24 | 0.38 |
| `box_per_covered_pixel` | 3.7 > 3.7 | 3.9 > 2.8 | 4.5 > 4.5 | 3.8 > 3.1 | 4.2 |
| `cells_per_cube` | 4.0 > 3.7 | 4.0 > 3.9 | 4.0 > 3.9 | 3.7 > 3.8 | 3.6 |
| `lanes_at_work_share` | 0.19 > 0.18 | 0.18 > 0.15 | 0.19 > 0.16 | 0.18 > 0.16 | 0.20 |
| the same with the cells dealt out | 0.44 > 0.45 | 0.44 > 0.45 | 0.46 > 0.46 | 0.45 > 0.45 | 0.45 |

For a forest seen from among its trees the small one is therefore no stand-in where hidden cubes matter; for the lanes and the cells it is.

At this size: one launch a view, 17 to 32 s each. A reading takes the words of the last frame and builds no graph and captures nothing. *up* and *inside* build the graph once more while the view loads, before the reading. The largest single counter was at 7% of 32
bits, the lanes' places (not in the output) below 31%, and all sums held. The launches ran with `--side 72 --any-size`.

## Test

`Regression_voxel_raster_metrics` (WARP) compares 15 scenes with numbers counted by hand, among them one cube, two behind each other, one behind triangles, one off the screen, one between the pixels and one that every ray misses. It
requires all sums, the same picture as without the counters, and that each of seven mistakes planted in the shader is noticed.
