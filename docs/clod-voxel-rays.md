# Which voxel cells are drawn: rays close the walls

How the voxel builder picks the cells that stand for a mesh, for a part's own levels, merged levels and grass alike. Code: `VoxelThinning.cpp` (`CloseSurfaces`, `DrawWhatIsMissing`, `ThinByCubes`)
and `VoxelGroupBuilder.cpp` in `Plugins/ClusterLOD/src/Voxels`. The plan and the history are in [clod-unified-parts-plan.md](clod-unified-parts-plan.md), "Voxel levels of merged meshes".

**State, 2027-01-01:** built, with **builder revision 16**, and imported for `pine_q`, `pine_4`, the whole pine, `rocks` and `canopy` (see "Full imports"). Measured offline only; not seen on the GPU.
Meshes with voxels in caches of older revisions are built again when they are opened. SARP's merged regions are made again by their keys. Grass has the rays in its key too, but 48 rays could be set before, with the old builder behind them, so its schema is 13 now.

## The rule

1. **Rays.** Through every cell face go 4 x 4 parallel rays, a little displaced so that they do not line up with the source. All cells of a row share them: a ray goes once through the whole row, and each cell records which of its 16 rays met a triangle in it
   (`VoxelCell::met`, a mask for each axis). A texel that the material cuts out is no hit, so a hole in a texture is a hole here.
2. **Closing.** Look along a row of cells. Where the source blocks all 16 rays, one of the cells that did it must be drawn. This is asked of every stretch between two cells that are drawn already, so the front and the back of a trunk are both closed.
   The same is asked of a strip as wide as a cell that lies half in one row and half in the next, since the grid may cut a wall anywhere. The cell that closes the most stretches is taken first, among equals the one in the fullest cube.
3. **Filling.** A solid cube, seen from a random direction, covers 1.5 times one of its faces. So to cover the area that the source covers, the number of cells is the coverage of all cells added up, divided by 1.5. What closing has not drawn of that is filled in where most is missing:
   the cube of 4 x 4 x 4 cells with the most missing area in and around it draws it, and its surroundings then miss that much less. This ends when no place misses half a cell.
   So area is drawn at most a cube from where it belongs, and cells still come together in few cubes. Sparse leaves miss less than half a cell everywhere; what is left is therefore filled in the same way in cubes twice as wide, and so on up to the whole group.

Nothing asks what the asset is, what its material is, or how full a cell is. A thing is closed if light does not get through it, and only then. The result is the same on any number of threads.

## What it replaced, and why

Until builder revision 15 a cell had 8 rays, 4 along x, 2 along y and 2 along z, and a row was closed if the *shares* of blocked rays in up to five cells of it added up to enough.

- *Sums are not sight.* Two cells that each block half of the rays may block the same half. Needles one behind the other were so taken for a wall: at revision 15 a bough had 1.2 times the area of its triangles in cells of 2.8 mm, and 52% more cells than at revision 14.
  And a wall at 45 degrees, half in one cell and half in the next, could count as open.
- *Two rays along an axis* are too few to tell a wall from a twig, and the uneven split made the slit in the trunk of revision 14.
- *The covered area was too large,* as a cell counted as one face and not 1.5.
- *At least four cells a cube* (`voxelCellsPerCube`) was a number without a reason. It pulled the cells of twigs together in dashes. It is gone.

The same rays now also give a cell's coverage, normals, texture coordinates, main bone and, in merged levels, its materials. Those came from the 8 rays (64 and more in merged levels), and all are better for it: 48 rays, spread evenly over the face, both ways along all three axes.

## Results

Cells, cubes, area against the triangles' (1 is right, mean over directions), and see-through share of what is solid (mean and worst direction). Revisions 14 and 15 against this rule, offline:

| Part, cell | Rev. 14 | Rev. 15 | Now |
|---|---|---|---|
| Needles, 2.8 mm | 92,695 / 23,881 / 1.08 / 2.0, 4.7% | 141,204 / 29,456 / 1.20 / 0.4, 0.9% | 85,194 / 25,218 / 1.05 / 2.6, 5.0% |
| Needles, 11.2 mm | 5,908 / 719 / 1.09 / 0.6, 1.8% | 8,166 / 996 / 1.26 / 0.1, 0.2% | 3,756 / 676 / 0.96 / 2.4, 5.3% |
| Bark of the bough, 2.8 mm | 20,846 / 3,484 / 1.39 / 2.5, 10.8% | 22,362 / 3,493 / 1.42 / 0.9, 2.6% | 19,634 / 3,225 / 1.26 / 1.1, 2.1% |
| Bark of the bough, 11.2 mm | 936 / 270 / 1.57 / 3.5, 19.4% | 1,141 / 339 / 1.83 / 2.3, 13.7% | 648 / 211 / 1.19 / 4.1, 10.4% |
| Trunk, 32 mm | 6,281 / 722 / 1.09 / 3.3, 14.3% | 7,762 / 722 / 1.12 / 0.4, 0.9% | 8,668 / 732 / 1.12 / 0.1, 0.4% |

The trunk in cells of 64, 128 and 256 mm is at worst 0.3, 0.6 and 0.3% see-through, and has 1.21, 1.35 and 1.52 times the area of the triangles.

*Merged levels,* eight boughs on a trunk (`CLodEval voxel-outline`), revision 15 to now: area 1.46 to 1.23 at 100 m, 1.63 to 1.22 at 200 m, 1.40 to 1.22 at 400 m; cubes 1,961 to 1,667, 559 to 465 and 135 to 153. See-through pixels in what is solid: 0 to 33 of 2,586 at 100 m, 0 to 8 of 549 at 200 m, 4 to 3 of 98 at 400 m.

*Import,* seconds and largest memory on 12 threads, revision 15 (two runs) to now: the trunk part 9.6 and 11.5 to 9.8 s, 12.6 to 5.5 GB; the bough part 9.3 and 10.9 to 9.8 s, 3.5 to 2.2 GB; eight boughs on a trunk 14.6 and 13.6 to 4.5 s, 9.0 to 5.9 GB. Cubes of all levels: the trunk 86,927 to 77,371, the bough 175,974 to 129,993.

*What is open in the bark at 11.2 mm.* On average it is more see-through than at revision 15 (4.1 and not 2.3%), from the worst direction less (10.4 and not 13.7%). It is the twigs: of pixels a cell wide that the bark fills, wood 1 to 1.5 cells thick is 11% open, 1.5 to 2 cells 6%, 2 to 3 cells 1.7%, and 3 cells and more 1.0%.
From the direction in which wood of 3 cells and more is most open (2.3%), not one of its pixels is half open. Wood under 2 cells has 65% of all that is open, wood from 3 cells on 3%. (With finer samples than the table above: 3.2% open in all.)

*The 33 open pixels of the eight boughs at 100 m* (a pixel is 72 mm): 29 are mostly bark, all in the thin side branches of the trunk part, mostly some 54 mm thick. Of about 1,950 pixels that bark of 80 mm or more half covers, one is open in three views; of 1,350 with 150 mm or more none, and none in the trunk.
At 200 m one of about 340 pixels with 150 mm or more is open (a branch of 180 mm, 1.25 pixels).

**How to fill,** compared in cubes (needles at 2.8, 5.6, 11.2 mm):

| | Cubes | Twigs |
|---|---|---|
| At least four cells a cube | 20,646, 3,382, 586 | dashes with gaps |
| No such limit, along a curve | 27,277, 5,267, 961 | fine dots |
| Where most is missing (built) | 25,218, 4,190, 676 | fine dots |

The first two were measured with an earlier order among cells that close equally much, which changes cubes by up to 3%.

Pictures are not kept in the repository. On the machine where this was made: `D:/SARPData/clodparts/runs/proto/pic/sheet.png` and `pic/bark2.png` (the prototype beside the triangles and revisions 14 and 15),
and `D:/SARPData/clodparts/runs/proto/pic2/fill.png` (the three ways to fill).

## Full imports

Revisions 14, 15 and 16, offline, 1080 lines at a pixel. Cubes drawn at a distance, and revision 16 against 15:

| | 15 m | 30 m | 60 m | 100 m | 125 m | 200 m | 400 m | 1,309 m | 2,806 m |
|---|---|---|---|---|---|---|---|---|---|
| Whole pine, rev. 14 | 564,117 | 158,629 | 31,411 | 13,400 | 6,971 | 2,968 | 686 | 173 | 173 |
| rev. 15 | 784,299 | 161,120 | 31,364 | 13,849 | 7,430 | 3,015 | 691 | 36 | 14 |
| rev. 16 | 483,701 (0.62) | 142,298 (0.88) | 51,646 (**1.65**) | 11,969 (0.86) | 11,643 (**1.57**) | 2,375 (0.79) | 523 (0.76) | 25 (0.69) | 25 (1.79) |
| `pine_q`, 16 against 15 | 0.59 | 0.95 | 0.88 | 0.91 | 1.16 | 0.97 | 0.90 | 0.48 | 1.15 |
| `pine_4`, 16 against 15 | 0.60 | 0.99 | 0.71 | 0.86 | 0.80 | 0.96 | 0.83 | 0.89 | 0.56 |

- *More cubes at some distances* (whole pine 1.20 at 42, 1.65 at 60, 1.33 at 80, 1.57 at 125, 1.30 at 170 m; `pine_4` 1.39 at 80 m): a region was also divided where it had over three million source triangles, and that limit is gone. Only the radius of 200 voxels divides it now, so nodes are fewer and larger (at 14 mm 56 regions and not 151).
  A larger node has a nearer side, and a level takes over a little later. The cost still falls with distance. Smaller regions would switch earlier and have more nodes; that was not tried.
- *The coarsest levels of the whole pine:* **cells of 1.3 m are made (25 cubes), cells of 1.8 and 2.6 m are not,** cells of 3.7 m are (7 cubes). From 25 cubes a level can save at most about 15, and `VoxelMergePays` asks for 16, a quarter of a cluster. Revision 15 had 36 cubes there, and so a level of 2.6 m with 14.
- *Trunk,* 100, 140 and 200 m, from the camera that saw the slit and 16 directions: 0.0% open in all three pines, mean and worst (to a tenth of a percent). Revision 15: 0.2 to 1.2, worst 2.0%. Revision 14: 3.3 to 7.5, worst 17.0%.
- *Outline against the triangles,* three directions: whole pine at 100, 200, 400 m 1.00 to 1.01, 1.00 to 1.02, 1.00 to 1.01 (revision 15: 1.08 to 1.09, 1.10 to 1.12, 1.12 to 1.16); `pine_q` 1.03 to 1.06 at 100 m and 1.05 to 1.07 at 200 m (1.18 to 1.19, 1.23 to 1.24); `pine_4` 1.06 to 1.08 and 1.06 to 1.10 (1.21 to 1.22, 1.28 to 1.31).
- *Open pixels in what is solid,* the crown's twigs: whole pine 101 to 140 of some 16,000 at 100 m (revision 15: 19 to 27) and 34 to 42 of 4,000 at 200 m (2 to 6); `pine_q` 1.3 to 1.8% at 100 m and 1.9 to 2.6% at 200 m (about 0.3 and 0.4%).
- *`rocks`:* no open pixel at 100 and 196 m, outline as before. Near the camera 18 to 31% fewer cubes than revision 14, but 9 to 25% more clusters; from 46 m on within 4%, mostly. *`canopy`:* within 4% of revision 15 up to 139 m, less beyond; 15 to 19 open pixels of 34,000 at 100 m (0 to 2).

| Import | Rev. 14 | Rev. 15 | Rev. 16 |
|---|---|---|---|
| Whole pine | 1,934 s, 22.0 GB | 2,889 s, 22.1 GB | **541 s, 12.0 GB**, with a build and tests beside it |
| `pine_q` | 597 s, 16.9 GB | 812 and 1,061 s, 17.9 GB | 244 s, 11.9 GB |
| `pine_4` | 257 s, 13.3 GB | alone 250 s, 14.3 GB | alone 87 s, 7.9 GB |
| `rocks` | 121 s, 8.7 GB | 147 s, 9.6 GB | 113 s, 5.7 GB |
| `canopy` | 86 s, 6.3 GB | 49 s, 6.8 GB | 60 s, 4.1 GB |

On disk, parts and all: whole pine 2,808, 2,922 and 2,664 MB; the shared parts of the pines 2,745, 2,843 and 2,599 MB; `rocks` 537, 584 and 606 MB; `canopy` 147, 121 and 103 MB.

*Grass,* made-up tufts through the real preprocessing of grass voxels, not Skyrim's: 20,000 tufts took 1.74 s before (8 rays) and 1.75 s now (48 rays), 2,000 tufts 0.19 and 0.18 s. Not slower: all rays of a row are traced at once.

## Merged levels

A merged node is voxelized from the full triangles of everything below it. Each part mesh is in memory once, with a ray tree of its own, and its placements are instances in a ray tree on top (`VoxelSourceTriangleBVH::Build` with `VoxelSourcePlacement`). Nothing is copied, simplified or thinned.
**Whether a merge pays is traced, not estimated.** Until now a region was refused before tracing if an estimate of its cubes, from points on its triangles, was too high (`VoxelMergeCouldPay`, with a margin of nine tenths, `kSure`). The estimate was a model of the old thinning, and against the rays it was about 45% too high.
So it refused merges that pay: of the nodes of `pine_q` in cells of 21 mm it let 2 through and not 8, and the level of 0.12 m was missing. It is gone.
Now a region is skipped only if even a single cube would not pay for it, and else traced, in coarse voxels first (`TraceRegionIfItCanPay`): 8 and 4 times as wide, for a 64th and a 16th of the rays. Finer voxels never cost less, so what does not pay in coarse ones is refused there. Twice as wide is traced too where the coarser ones let expect a refusal; that guess decides the work and not the result.
Against tracing every region, the caches of all five assets are the same byte for byte. Of a region smaller than a cube of the coarse voxels they say nothing, and are left out: without that, single nodes of cells from 7 m on were lost.
It costs time all the same: the merge of `pine_q` takes 50 s, with the estimate 9 s. Most of it is regions within a width or two of paying. **SARP's merged regions in Skyrim are not measured.**
Before, the triangles of all placements were copied into one list of at most three million. Above that surfaces were simplified, and only some pieces of the foliage stayed, each enlarged. Rays through such a list cannot tell what is closed.
The limit (`nodeVoxelSourceTriangles`), the pieces and the simplified sources are gone. The whole pine has 4.7 million different triangles, placed to 614 million.

## The remaining constants

| Constant | What it means | What happens over its range |
|---|---|---|
| Rays a face, 4 x 4 (`voxelRaysPerCell` 48, three axes) | If all 16 hit, less than 17% of the face is open, at 95% | 2 x 2: gaps between needles are missed, needles get 11 to 16% more area and 24 to 41% more cubes. 6 x 6 and 8 x 8: 4 to 11% fewer cubes, 1 to 5% less area, somewhat more see-through (bark in cells of 2.8 mm 1.9 to 3.2% at worst), and 1.5 to 2.3 times the time to trace |
| The half cell of the strips | The grid may cut a wall anywhere | Without them bark is up to 17% see-through at worst and not 8%. With quarter steps needles get 8 to 9% more cubes and 4 to 5% more area |
| 1.5 faces a cube | Geometry: a quarter of a cube's surface is seen on average | Not to be tuned. With 1 all loose things are too wide |
| A cube's surroundings, 3 x 3 x 3 cubes, half the weight for each axis | How far from its place area may be drawn | A narrower one tends to dots in more cubes, a wider one to lumps. Only this one was measured |
| Half a cell | Rounding: what a whole refined group misses at the end, less than half a cell, is not drawn | Every refined group draws at least one |
| `kMostToClose`, 1.5 (`VoxelsFit`) | How far closing may take a part's first voxel level past its limit of cells | From revision 14, not changed |
| `rounding` (`VoxelGroupBuilder.cpp`), 16 steps of a 32-bit float at the distance of the hit | A hit this near to the border of two cells counts as on it, and so in the upper cell. Without it a wall that lies on the grid has hits on both sides by chance, and neither cell blocks all rays | Not a size in the picture: some 0.00001 to 0.001 of a cell, more the finer the cells are for the size of the mesh. Nothing changes until a wall is really that near to a border. From about a tenth of a cell it would move surfaces |
| The width cubed (`TracedCost::AtLeast`) | What did not pay is traced again at a coarser width only if it could pay there. The cubes of a surface fall with the width squared, and those that fill a space with the width cubed | Geometry: nothing falls faster. It only saves tracing |
| `kMostSquares`, `kMostAtOnce` | How many rays are in memory at once | No influence on the result |

Ray, strip and weight figures are from a prototype that filled at least four cells a cube; only the differences between its rows count.

## Known limits and decisions

- **Thin twigs are drawn as dots.** *Decided by the owner on 2027-01-01, "for now".* A twig thinner than a cell does not block all rays, so it is not closed. It gets as many cells as its area needs, and they stand apart from each other.
  The covered area is right and the twig is not too thick, but its line is broken up into fine dots. It shows wherever a twig is thinner than the cell. In the bough, cells of 2.8 mm break up only the thinnest twigs, cells of 5.6 mm most of the side twigs; the main stem and the thick branches stay whole in both. At a threshold of one pixel a dot is at most about a pixel wide (a cell of 5.6 mm at 5 m and more, 1080 lines).
  The alternatives, and why not:
  - at least four cells a cube gives dashes with longer gaps (for 15 to 19% fewer cubes of needles);
  - a rule that keeps lines unbroken makes them as thick as a cell, which is too thick, and needles pay for it too;
  - finer cells show the twig as it is, but each halving of the cell costs about four to six times the cubes.
- **Trunks are wider than their triangles,** because of the size of the cells: a cell that closes the edge of the trunk sticks out. 1.12 times the area in cells of 32 mm, 1.52 in cells of 256 mm, where the trunk is a few cells wide. Closing with fewer cells would open the trunk again.
- **Needles are a little more see-through than at revision 15** (2.6 and not 0.4% of what is solid, 5% from the worst direction). That was paid for with 20% too much area.
- **Thin walls between two axes** stay closed in the tests (0.4% open on average, 1.6% at worst, over all angles), with 16 rays and not for certain: what 16 rays all miss is not seen.
- **Cells of two materials in one place** are as before: see "Each place is drawn once" in the plan.

## Tests

`clodvox6_findings.cpp`: `ClosedWalls` (walls at all angles, trunks from 16 directions), `LooseLeaves` (leaves at random, by density), `Thinning` (a loose field, thin posts), `CutOutWall` (a wall with holes in its texture), `Placed` (instances against the same triangles copied), `NoneMissed` (every width over a whole scene is traced by the test too, and the builder has to make just the levels that pay; the mistakes it was tried with: coarse voxels larger than the region are believed, and a cost taken 1.45 times too high), `Threads` (the same cells on any number of threads).
`MergeHierarchyTests` (a ctest entry for each case, `MergeHierarchyTests.TestThinSolids` and so on): `TestThinnedFoliage` (sparse leaves get the cells they are due), `TestThinSolids` (posts from one and a half cells on).

Each of these planted mistakes makes at least one of them fail: no strips between rows, no closing, closing where a single ray is blocked, a cube that counts as one face, left-overs that are not drawn farther away, rounding up that is not paid back, cut-outs ignored, one placement's normals or group used for all,
and a result that depends on the thread.
