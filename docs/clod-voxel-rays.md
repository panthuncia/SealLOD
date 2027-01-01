# Which voxel cells are drawn: rays close the walls

How the voxel builder picks the cells that stand for a mesh, for a part's own levels, merged levels and grass alike. Code: `VoxelThinning.cpp` (`CloseSurfaces`, `DrawWhatIsMissing`, `ThinByCubes`)
and `VoxelGroupBuilder.cpp` in `Plugins/ClusterLOD/src/Voxels`. The plan and the history are in [clod-unified-parts-plan.md](clod-unified-parts-plan.md), "Voxel levels of merged meshes".

**State, 2027-01-01:** built and measured offline on a bough and the trunk of the pine, and on eight boughs on a trunk. Not seen on the GPU, and no full tree, rock or plant has been imported with it.
The builder revision is still 15, so **meshes in caches made before are not rebuilt: raise it before this is used.** SARP's merged regions and its grass have the rays a cell in their keys (8 before, 48 now) and are made again once by themselves.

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

**How to fill,** compared in cubes (needles at 2.8, 5.6, 11.2 mm):

| | Cubes | Twigs |
|---|---|---|
| At least four cells a cube | 20,646, 3,382, 586 | dashes with gaps |
| No such limit, along a curve | 27,277, 5,267, 961 | fine dots |
| Where most is missing (built) | 25,218, 4,190, 676 | fine dots |

The first two were measured with an earlier order among cells that close equally much, which changes cubes by up to 3%.

Pictures are not kept in the repository. On the machine where this was made: `D:/SARPData/clodparts/runs/proto/pic/sheet.png` and `pic/bark2.png` (the prototype beside the triangles and revisions 14 and 15),
and `D:/SARPData/clodparts/runs/proto/pic2/fill.png` (the three ways to fill).

## Merged levels

A merged node is voxelized from the full triangles of everything below it. Each part mesh is in memory once, with a ray tree of its own, and its placements are instances in a ray tree on top (`VoxelSourceTriangleBVH::Build` with `VoxelSourcePlacement`). Nothing is copied, simplified or thinned.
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

`clodvox6_findings.cpp`: `ClosedWalls` (walls at all angles, trunks from 16 directions), `LooseLeaves` (leaves at random, by density), `Thinning` (a loose field, thin posts), `CutOutWall` (a wall with holes in its texture), `Placed` (instances against the same triangles copied), `Threads` (the same cells on any number of threads).
`MergeHierarchyTests`: `TestThinnedFoliage` (sparse leaves get the cells they are due), `TestThinSolids` (posts from one and a half cells on).

Each of these planted mistakes makes at least one of them fail: no strips between rows, no closing, closing where a single ray is blocked, a cube that counts as one face, left-overs that are not drawn farther away, rounding up that is not paid back, cut-outs ignored, one placement's normals or group used for all,
and a result that depends on the thread.
