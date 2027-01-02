# CLod compute culling: optimization experiments

`CLodOpaque::HierarchicalCullingPass1` and `Pass2` (pure compute backend: `Plugins/ClusterLOD/shaders/computeCulling.hlsl`, with
`ClusterCullBody`, now in `clodClusterCull.hlsli`) on the Zorah scene: raster with stochastic direct lighting, capped quality
(`SARP_TEXTURE_FEEDBACK_FORCE_MIP=4`, `clodLodErrorPixels` 3), frozen lights, moving camera (`ZORAH_CAMERA_MOTION=profile`),
2560×1600, RTX 5070 Laptop (GB206). Times are the in-situ render graph timer, A/B/A/B in one session; NVPerf for counters.

## Reading NVPerf on this pass

`ComputeCullingRecorder::Mark` opens a sub-range per indirect dispatch. Under NVPerf each one is its own range,
`<pass>/<stage> L<level>` (for example `CLodOpaque::HierarchicalCullingPass1/cull clusters L3`), and the pass's own range keeps
only what is outside them (clears, argument builds, object culling). Profiled by the pass name alone it reported 0.10 ms against
the timer's 2.9 ms; name the sub-ranges in the sampling config instead (`"required": false` for levels that may not run). The
render graph timer has no sub-ranges outside kept recordings (`BeginSubRangeQuery` needs an owned query set), so per-stage time
comes from NVPerf only.

Per stage and level, NVPerf (ms, 2026-11-21): 7 traversal levels; `cull clusters` at levels 2-4 held 2.2 of 3.4 ms (0.55, 0.84,
0.85), node and leaf traversal ~0.6 ms together, object culling and the rest ~0.13 ms. It is work, not dependent-dispatch latency.

## Cluster culling registers (kept)

`PureComputeDenseClusterWorkCS`: 152 registers, 23.5% occupancy, latency-bound (issue active 23%, long scoreboard the largest
stall). Stub probes, edited into the deployed `workGraphCulling.hlsl` and recompiled live (registers):

| Variant | Registers |
|---|---:|
| Baseline | 152 |
| Previous model composed at the phase 1 occlusion test instead of with the model (kept) | 128 |
| Camera infos loaded at their use sites (on its own) | 136 |
| Both | 120 |
| No occlusion test | 120 |
| No LOD child suppression | 136 |
| No skinned meshlet bounds | 112 |
| No previous-pose skinned bounds | 144 |
| No skinned bounds of either kind | 96 |
| Benchmark-only "software raster disabled" path removed | 152 |

`ClusterCullBody` composed the whole `PerObjectBuffer` (model, previous model and inverse, each through the assembly transform)
in its setup, and the previous model, used only by phase 1's occlusion test, stayed live through the meshlet's bounds. It now
composes the model alone (`ComposeAssemblyModel`) and the previous model at the test (`ComposeAssemblyPrevModel`,
`instanceDrawRecordHelpers.hlsli`).

| | Pass 1 | Pass 2 |
|---|---:|---:|
| Baseline | 2.81 ms | 0.925 ms |
| Previous model at its use | 2.53 ms (-10%) | 0.83 ms (-10%) |
| Also the camera infos at their uses (120 registers) | 2.55 ms | 0.84 ms |

The camera variant stays in the same register step and adds loads, so it was not kept. Visible clusters were identical with the
old and new shaders swapped in one session at a still camera (188,931 of 3.64M).

Zorah has no skinned meshlets (`live_evaluations=0`), so the skinned bounds code is dead here and costs 128 → 96 registers. A
rigid-only culling variant chosen per scene was left out on purpose (user, 2026-11-21): other scenes have skinning.

## Traversal registers (kept)

`PureComputeTraverseFrontierCS` had the same pattern (the whole `PerObjectBuffer` at the top, the previous model used by the
streaming and occlusion tests). Composing it at those uses: node traversal 152 → 128 registers (occupancy 21.5 → 28%, ~10% faster
by NVPerf), leaf traversal 160 → 144 (no occupancy step, ~3%).

## Leaves and portals of other levels are not listed (kept, 2026-12-31)

A mesh's hierarchy has a tree per level, and the trees of the two branches (triangles, voxels) hang under the same nodes. Traversal listed every leaf and portal below a node it opened, and nine of ten were of a level or branch
the view does not draw. `CLodWalkWorthListing` (`clodPageWalk.hlsli`) now makes the first tests of `CLodWalkPrepareLeaf` and `CLodWalkOpenPortal` before listing. One whole pine, by distance:

| | 15 m | 40 m | 100 m | 200 m | 400 m | 700 m |
|---|---:|---:|---:|---:|---:|---:|
| Leaves visited before | 83,279 | 168,873 | 75,785 | 4,705 | 2,067 | 736 |
| Leaves visited now | 9,647 | 9,617 | 4,272 | 2,016 | 664 | 330 |
| Clusters drawn, both | 14,808 | 11,306 | 2,095 | 1,391 | 506 | 254 |
| Inner nodes visited, both | 20,977 | 41,448 | 19,501 | 717 | 355 | 134 |

Clusters drawn, cubes and triangles are equal to the digit. Culling pass 1, the filter switched off and on twice in one session (one condition in the shader), ms:

| | aerial | mid | ground | ground, moving |
|---|---:|---:|---:|---:|
| Branch part (`pine_4`), off | 1.78, 2.00 | 1.49, 1.91 | 2.70, 3.24 | 2.69, 3.28 |
| on | 1.20, 1.11 | 1.30, 1.26 | 2.16, 1.82 | 2.20, 1.82 |
| 72 x 72 whole pines, off | 11.9, 11.1 | 8.56, 8.03 | 13.3, 12.3 | not measured |
| on | 6.58, 6.50 | 4.05, 3.99 | 7.18, 7.20 | not measured |

With the filter off, the leaf list of the whole pines was at its limit and full in some views, so those rows do not do all the work. Shadow culling was not timed. The work graph path was not changed.

About a third of the leaves still listed are hidden by their refined groups. Inner nodes that lead nowhere are the subject of the next section.

## One tree by branch, and merged voxels with fewer leaves (kept, 2026-12-31)

Counted offline with `CLodEval view-cost --branch voxel --distances 15,40,…` (cuts, visits, bytes; without frustum and occlusion) and `CLodEval voxel-fill` (how full voxel groups, runs and
clusters are, and why). **Nothing here was timed on the GPU.** Assets: `pine_4` (390 placements of 2 parts), and `pine_q`, every fourth placement of the whole pine (417 placements of 11 parts,
21 material slots of 4 different materials). The first has a slot for each material and hardly any items beside nodes, so of the three changes only the tree does anything for it.

1. **One tree over all levels** (`BuildClusterLODTraversalTree`), in place of a tree for each level under one root. Leaves that are wanted alike (same sphere and errors) share a node, the
   branches and the portals are kept apart below the top nodes, and the rest is cut in two along x, y, z or the error, whichever gives the least surface times range of error. Inner nodes carry the branches of all that is below
   them (cache schema 91), and the walk asks that first (`CLodWalkInBranches` in `computeCulling.hlsl`). The leaves are the same ones.
2. **One slot for a material in merged nodes** (`ClusterLODMergeSettings::slotMaterials`). Each prototype of a USD tree has material prims of its own, so the palette named four materials with 21 slots, and each slot of a
   node was a voxel group, a cluster and leaves of its own. The importer compares materials by content (all but the name), with their cut-out's UV set.
3. **One node for the items of a mixed set.** Where placements merge beside nodes, voxels need the placements to have nodes of their own first. Each got one, with some 23 cubes; now they get one together.

`pine_q`, before → after each change (the tree does not alter leaves, clusters or cubes):

| | 15 m | 40 m | 100 m | 200 m | 400 m | 700 m |
|---|---:|---:|---:|---:|---:|---:|
| Inner nodes, before | 10,649 | 10,133 | 562 | 160 | 71 | 68 |
| 1 | 1,535 | 1,448 | 171 | 57 | 42 | 42 |
| 1, 2 | 1,489 | 1,402 | 125 | 29 | 19 | 19 |
| 1, 2, 3 | 1,457 | 1,370 | 161 | 26 | 18 | 18 |
| Leaves, before and 1 | 3,374 | 1,710 | 668 | 265 | 188 | 187 |
| 1, 2 | 3,102 | 1,437 | 395 | 91 | 47 | 46 |
| 1, 2, 3 | 2,908 | 1,243 | 247 | 81 | 47 | 46 |
| Clusters, before and 1 | 10,363 | 1,052 | 438 | 185 | 139 | 139 |
| 1, 2 | 10,364 | 1,052 | 335 | 74 | 36 | 36 |
| 1, 2, 3 | 10,364 | 1,052 | 187 | 64 | 36 | 36 |
| Cubes, before and 1 | 203,013 | 73,708 | 8,557 | 2,468 | 1,060 | 992 |
| 1, 2, 3 | 203,076 | 73,708 | 10,219 | 2,423 | 1,025 | 957 |
| Pages wanted, before | 1,914 | 749 | 108 | 40 | 28 | 27 |
| 1, 2, 3 | 1,856 | 691 | 73 | 17 | 10 | 9 |
| MiB of them, before | 156.8 | 18.7 | 1.5 | 0.4 | 0.2 | 0.2 |
| 1, 2, 3 | 156.7 | 18.6 | 1.7 | 0.3 | 0.2 | 0.1 |

The third change makes larger groups, which are refined a little earlier: between 90 and 100 m the cubes are up to a fifth more, and between 110 and 190 m 2 to 3% fewer. Over eleven distances from 50 to 300 m together the cubes are 1% more, the
bytes 1% fewer, the clusters 67%, the leaves 49% and the inner nodes 14% of what they were. `pine_4`: inner nodes 8,429, 8,358, 132, 52, 41, 39 → 1,353, 1,267, 32, 14, 14, 14, all else equal.

The whole pine was not built again. With the nodes of a cache rearranged in memory (change 1 alone), its inner nodes go from 42,253, 40,403, 2,913, 420, 161, 123 to 7,399, 7,307, 756, 140, 90, 65. At 40 m 98% of the visits before were in the parts, at
100 m three quarters; from 200 m on nearly all were in the merged nodes. After, a part that is opened takes about four.

**Tried and dropped**

- *The mask alone, on a tree for each level*: at 40 m 18,498 of 23,899 empty nodes stay, since each level's tree is opened by its error and then has nothing for the branch or the distance. Trees by level and by branch: 25,465 inner nodes at 40 m and 1,810 at
  100 m, against 7,307 and 756 for the one tree.
- *A lower error bound for nodes*, so that one with nothing but replaced leaves is not opened: 11% of the inner nodes left at 100 m on the whole pine and 6 of 161 on `pine_q`. A replaced leaf must still draw while what replaces it is not in memory, so the bound
  would have to know residency.
- *More children for each voxel node* (16 and 32, not 8). 32 without change 3: cubes 26% fewer at 100 m, but a third more at 200 m and half more from 400 m on, clusters twice as many at 200 m. 16 with change 3: 90 portals open at 100 m, not 36, cubes 39% more there
  and 72% more at 400 m, page bytes 24% more at 100 m. A larger node switches as one, at the distance of its nearest and worst child.

**What is left.** In parts, the finest three or four voxel levels have two or more cubes in the same place, from groups that share a refined group (coverage overlap 1.4 to 1.8, each child with up to 2.6 parents). One owner for each child would thin them out, but it only concerns
views from up to some 40 m, and a missing owner is a hole when neighbours are at different levels. Not done.

## Clusters of voxel leaves, a thread each (kept, 2027-01-01)

Builder revision 16 draws the same trees with far fewer voxel leaves, and each leaf holds 31 to 45 clusters on average (136 at most at 40 mm cells) where revision 15 had 3 to 4 (13 at most). One thread tested all clusters of a
deforming leaf, each against the bones it moves with (up to 64). The longest leaf carries 2,200 to 2,600 bones, was 200 to 270, and everything waits for it: the first culling pass took 0.8 to 1.0 ms more in the forest.

The bones are the cause. One whole pine, first culling pass in ms, with the bone loop and with it taken out of the shader: 27 m 0.83 and 0.54, 60 m 1.04 and 0.40, 90 m 1.47 and 0.42, 125 m 1.42 and 0.39, 185 m 0.75 and 0.25.

Now `ExpandPureComputeVoxelLeavesCS` walks a leaf's pages and writes a record for each cluster, and `PureComputeSkinnedVoxelClustersCS` tests one cluster a thread. The records go into the cluster run list, which has been read by then,
so there is no new memory and no batch size. Phase 1, phase 2, the shadow views and the unified walk go through the same function. The work graph path and leaves that do not deform keep the walk in one go.
A run list that is too short counts what it dropped and asks for more room, as it does for triangle clusters.

GPU ms before / after, two launches a side, alternating. Forest of 72x72 whole pines:

| | First culling pass | All passes |
|---|---:|---:|
| Aerial | 1.79 / 0.66 | 19.85 / 18.66 |
| Mid | 1.52 / 0.49 | 18.68 / 17.75 |
| High | 0.52 / 0.43 | 14.97 / 15.08 |
| Ground | 2.12 / 1.04 | 22.74 / 22.16 |
| Up into the crowns | 2.26 / 1.17 | 29.69 / 28.70 |
| Inside | 2.44 / 1.37 | 31.05 / 29.91 |
| Gale, aerial | 2.20 / 1.20 | 22.22 / 20.87 |
| Gale, ground | 3.44 / 2.44 | 30.96 / 29.00 |
| One pine, 15 m | 0.43 / 0.36 | 9.06 / 8.97 |
| One pine, 90 m | 1.48 / 0.29 | 8.06 / 6.81 |

In the gale from the ground, the shadow views' culling goes from 0.74 to 0.52 ms. At rest it costs 0.01 ms more. High up, all passes together vary by as much as the difference shown.

In an 8x8 forest the voxel clusters of both phases are the same by count and hash, at rest and in the gale. In the 72x72 forest at rest no depth pixel differs; some hundred pixels differ in colour, where surfaces at the same depth are
settled by list order (31 to 211 between two launches of the old shader, 254 to 1,080 across the change). `Regression_clodcull_voxel_leaf_split` runs both kernels on WARP against planted mistakes.

**The list of deforming leaves.** It had 65,536 places. Past its end a leaf was drawn without the tests by bones, and nothing said so. The forest wanted up to 77,769 places at rest (up into the crowns, inside) and 98,931 in the gale (inside); the
shadow views 44,668 in the gale. It is now one of the lists the walk counts (`CLOD_LIST_VOXEL_LEAVES`): a list that was too short is logged and grows with the next graph. The times above were taken before that.

## Each voxel cluster is tested for occlusion (built and measured 2027-01-02)

Of the voxel clusters in the large forest only 27 to 41% are visible among the trees (`voxel-raster-metrics.md`), and until now only their leaves were tested for occlusion, as one sphere each. Now `CLodAppendVoxelRasterClusterWork` tests
every cluster of a camera's view after the frustum (`CLodVoxelClusterOccluded`, `clodVoxelRasterWork.hlsli`), with every texel of the sphere's rectangle (`CLodSphereOccludedBySpan`, `clodOcclusionCulling.hlsli`).

- **The sphere** is the live one for a cluster that deforms, the stored one for a rigid cluster, grown by the draw's displacement bound. A cluster without live bounds (too many bones, no valid skinning row, a deforming one drawn by the walk
  because the list of deforming leaves was full) is not tested.
- **Phase 1** tests against the last frame's depth, seen with the last frame's view and projection, but with the cluster where it is now. That may be wrong either way. The last pose is not computed: two bone loops in one kernel can hang the
  GPU (W308).
- **Phase 2** tests what phase 1 put off, and the clusters of replayed leaves, against the depth that phase 1 drew. Only what is hidden there is left out, so the picture does not depend on the test.
- **The replay.** The clusters go into the cluster replay list, with `CLOD_REPLAYED_VOXEL_CLUSTER` in `clusterIndexAndCount`, as `directory` holds the material slot there. `SeedPureComputeReplayClustersCS` puts triangle clusters at the front
  of the list of cluster runs and voxel clusters at its end, so neither kernel meets the other's. `PureComputeSkinnedVoxelClustersCS` then takes those of the end, rigid ones too, in a dispatch of its own ("cull replayed voxel clusters").
- **Full lists.** No more clusters are put off than the list of cluster runs has places (`CLOD_CLUSTER_REPLAY_CAPACITY`); the rest are drawn in phase 1. This holds for triangle clusters as well: what was replayed beyond that list used to be
  lost without a word. The host hears how many places were wanted, and the list grows with the next graph.
- **Shadow maps** and **work graphs** do without: the code is compiled out, and the shadow kernels are the same to the byte.

`CLOD_VOXEL_CLUSTER_OCCLUSION` at the top of `computeCulling.hlsl` is the width of the rectangle in texels: 4, the default, or 16, say. 0 switches the test off: the traversal kernels are then the ones of before, and the others differ only in what
handles replays. Only three pipelines read it (`CLod.PureCompute.Traverse`, `.Leaf`, `.SkinnedVoxelClusters`), and they may change one after the other in a running program: the rest works with any mixture.

**Measured** on an RTX 5070 Laptop, 72 x 72 whole pines, 2560 x 1600. Widths swapped inside one launch, off before and after each; off repeats within 0.06 ms at rest, mostly 0.02. The column for 8 is from a second launch, in which 4 gained 0.64, 1.14, 0.37, -0.05 (gale 0.57, 0.00). Ms gained over the two culling and the two voxel raster passes of the camera, minus is a loss:

| | Off: culling + raster | 4 texels: raster, culling, **together** | 8: together | 16: raster, culling, together |
|---|---:|---:|---:|---:|
| *up* | 1.47 + 6.47 | +0.78, -0.11, **+0.67** | +0.72 | +1.11, -0.51, +0.60 |
| *inside* | 1.67 + 5.87 | +1.38, -0.22, **+1.17** | +1.19 | +1.61, -0.74, +0.87 |
| *ground* | 1.35 + 3.99 | +0.47, -0.09, **+0.37** | +0.36 | +0.61, -0.39, +0.22 |
| *aerial* | 0.92 + 3.54 | +0.02, -0.06, **-0.04** | -0.04 | +0.03, -0.15, -0.12 |
| *mid* | 0.75 + 2.73 | 0.00, -0.07, **-0.07** | | +0.01, -0.11, -0.10 |
| *high* | 0.68 + 1.25 | 0.00, -0.03, **-0.02** | | 0.00, -0.08, -0.08 |
| gale, *up* | 2.95 + 7.36 | +1.01, -0.13, **+0.88** | | +1.37, -0.68, +0.69 |
| gale, *ground* | 2.80 + 4.94 | +0.65, -0.08, **+0.57** | +0.60 | +0.89, -0.51, +0.38 |
| gale, *aerial* | 1.44 + 3.52 | +0.05, -0.05, **0.00** | -0.05 | +0.06, -0.17, -0.11 |
| camera moving 0.15 m a frame, *up* | 1.49 + 6.59 | +0.65, -0.13, **+0.52** | | +0.94, -0.60, +0.34 |
| moving, *inside* | 1.74 + 5.85 | +1.19, -0.27, **+0.92** | | +1.37, -0.86, +0.51 |
| moving, *ground* | 1.37 + 4.04 | +0.38, -0.12, **+0.25** | | +0.51, -0.47, +0.04 |
| moving, *aerial* | 0.97 + 3.57 | -0.01, -0.04, **-0.05** | | +0.01, -0.17, -0.16 |

- The sum of all passes agrees: 24.70 > 24.03 (*up*), 26.44 > 25.22 (*inside*), 19.73 > 19.35 (*ground*), 16.04 > 16.09 (*aerial*), 15.27 > 15.34 (*mid*).
- **4 beats 16 in every view.** 16 finds more, but 0.2 to 0.35 ms of phase 1's culling goes into its texels. 8 is as good as 4 among the trees, a little better in some views and worse from the air; 2 finds less.
- **From the air it is a loss** of 0.02 to 0.07 ms, 0.5% of the frame at most: almost nothing is found, and phase 2 has one more dispatch and looks at the list again.
- **With living wind** (a clock of 1/60 s a frame) 4 gains 0.72 *up* and 0.68 on the *ground*. Those readings scatter by 0.1 to 0.2 ms, as the gusts change between them.
- **Clusters left out**, of the hidden ones, 4 / 16 texels: *up* 25 / 35%, *inside* 45 / 52%, *ground* 25 / 33%, *aerial* 9 / 9%. At rest phase 2 draws none of them. At most 98,000 are put off; the replay list holds 1.57 million.
- **The picture:** depth equal to the bit at rest in the six views (off, 4, 16), with the camera moving 0.15 m or turning 2 degrees a frame (five views, eight frames each), and in a living gale (4 against off, the same six frames of separate launches).
- **Off** costs the same as the program before, within 0.05 ms. The voxel raster's own time has two levels, 5% apart, that change from launch to launch with either program: compare only inside a launch.

`Regression_clodcull8_voxel_cluster_occlusion` runs the kernels of both phases on WARP: 6,000 random clusters before and behind walls that stood elsewhere in the last frame, through the list and through the walk, full replay lists, and 18
planted faults.

## Expansion factor (not changed)

`clod.phase2_expansion.set` (`CLodPureComputePhase2ExpansionFactorDefault`, 16): lanes per cluster run record in the dense cull.

| Lanes | 4 | 8 | 16 | 32 |
|---|---:|---:|---:|---:|
| Pass 1, before the register change | 2.77 ms | 2.75 ms | 2.84 ms | 3.07 ms |
| Pass 1, after | 2.44-2.45 ms | 2.39-2.40 ms | 2.46-2.47 ms | |

8 is ~2.7% faster for the primary view. The setting is shared with the virtual shadow views, which were not measured, so the
default stays 16.

## Traps

- The replay list has clusters of triangles and of voxels. Who reads it has to look at `CLOD_REPLAYED_VOXEL_CLUSTER` first.
- A stub that changes what culling keeps also changes streaming, and readiness then never settles (`timed out waiting for stable
  readiness`). For register probes use `stable_frames` 1.
