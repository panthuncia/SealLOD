# Cuts across parts

> **Section 9 was added later and changes the recommendation in section 7:** merges should start from a level of the part that suits
> them. "Finish the part" and "one coarsest group per part" are then no longer needed.

Status: findings, 2026-12-27. Offline prototype and measurements; no renderer code was changed or run.
It answers two questions about [clod-unified-parts-plan.md](clod-unified-parts-plan.md) ("the plan"), whose terms it uses.

- **Option A.** A portal opens a whole part. What stands in for the part hides in the same step.
- **Option B.** A portal opens one piece of a part. The rest of the part can still be drawn by the parent's merged geometry.

## 1. Answer

1. **Yes, the ordinary cut rule is enough for option A, with no special case for what hides.** The stand-in clusters and the portal
   both test the same group: same sphere, same error, same residency word. They cannot disagree.
2. **Option B works, and it is not a large shader change.** The prototype draws every surface exactly once, at any cut and with any
   pages missing. It needs one more residency word per placement and one more bit in a traversal record.
3. **I recommend option A, plus one builder rule: every part must end in a single coarsest group.**
   - With that rule, a cut can already mix merged geometry with opened portals freely. The unit that switches is a placement, or one
     group inside it.
   - What A cannot do is cut through the *coarsest* group of one placement.
   - B adds something only for parts that end in several groups. Those are parts whose simplification got stuck.
   - Where that happened, B drew 2 to 3.5 times fewer triangles than A at some distances. **Finishing the part properly did as well or
     better in most cases**, and stores the result once per part instead of once per root.
4. **The format can still leave room for B.** A portal should name a target node, not "the part". Section 7 has the exact changes.

| | A today | A, parts finished | B |
|---|---|---|---|
| Special handling in the shader | none (as in the plan) | none | one word and one bit |
| Boundary locks between pieces of a part | no | no | yes, in every parent |
| Result of simplifying a stuck part | once per root | **once** | once per root |
| Can half of one placement's coarsest level refine? | no | no | yes |

## 2. Option A by metrics alone

The rule for every group, from section 3.2 of the plan:

- A cluster is hidden when the group it refines into is wanted and usable.
- A cluster draws, and a portal is entered, when its own group is wanted and usable.

Let G be the group that holds the portal. The stand-in for the part is the set of clusters that refine into G. So both sides evaluate
G, from the same numbers in the same space. Rounding cannot separate them.

Below the portal, the part's own groups use a different transform. That is safe, because traversal only gets there through G.

What the rule asks of the builder:

- **A portal is one indivisible input when groups are formed.** That is the only constraint. It is weaker than the plan's wording that
  an object's clusters must all go to one group "at the level just above portals". Above that level, any grouping is allowed.
- The part has one group that all its content is under. Otherwise the whole set must be treated as one unit, which is what costs so much
  in section 5.

Nesting works the same way at any depth: a group of a nested part is tested only after its portal's group was entered.

## 3. How option B works

### 3.1 Records

Take a part whose coarsest level is groups T1 to Tk. Everything finer is its **interior**. In B a placement has k + 1 portals, which share
one transform and one material base:

| Portal | Opens | Bounds and error |
|---|---|---|
| Top portal, one per Ti | the node of Ti | the parent's group that holds this portal |
| Interior portal, one per placement | a node over all groups below the tops | the largest over the interior; a tree test, not a cut |

- Ti's own error is infinite inside the part. In the parent, the group holding its portal supplies the boundary.
- The interior needs a portal of its own because one interior group is often under several tops. Reached through each top, it would draw
  twice.
- A directly loaded part is unchanged: its top node covers the interior and all tops.

### 3.2 Why wanted groups are consistent

Suppose Ti has opened, Tj is still drawn by merged geometry, and interior group R is under both. If R were wanted, it would replace part of
Tj's surface as well, and that surface would draw twice.

This cannot happen if every parent group above R has a larger error and a sphere that contains R's. An ordinary DAG builder gives exactly
that. It then holds as an inequality between two transforms, not as equal numbers. The prototype computes both sides separately in 32-bit
floats. It found no violation over 300 cameras at 10 distances in two scenes, with a 0.01% margin or with none.

**One trap.** The shader takes the longest transformed axis as the scale. For a draw stretched unevenly, with an unevenly scaled or
nested portal, that can be smaller than the true stretch. A child's scale can then exceed the product of its parents'. I checked the
one-level case with a uniformly scaled portal: it is safe with the shader's formula, but not with the builder's stricter one (up to 12%
over). For nesting, B would have to multiply scales down the chain. A does not depend on this.

### 3.3 Residency: the one real addition

Pages of a part are shared by all its placements. So R can be in memory because another root needed it, while in *this* root the merged
group over Tj is still missing. The merged geometry then stands for Tj, and R draws as well.

**Rule:** the interior of a placement opens only when all parent groups holding its top portals are usable.

- That is one more directory entry per placement, whose dependencies are those groups. The CPU maintains it like any other entry.
- Top portals must know it too. If the interior is closed, Ti's clusters must *not* hide in favour of R. This is the extra bit.
- In nested parts the bit is inherited: closed above means closed below.

I tested this by making merged groups and part groups unusable at random, keeping each part's own dependencies intact:

| Scene A, 764 portals | Pages missing | Paths not drawn exactly once |
|---|---:|---:|
| With the rule | 0, 10%, 30% | **0** |
| Without it | 10% | 6.4 million |
| Without it | 30% | 3.6 million |

### 3.4 Cracks

Two pieces of one part meet along shared vertices. When one is refined and the other is not, both sides must keep those vertices. The parent
must therefore lock vertices shared between its groups, as the ordinary builder does. The part's own geometry is not affected, so
sharing it between roots at many transforms is no obstacle.

Open edges along such seams, scene A, pieces of about 20 clusters, at 8 scene radii:

| Merged simplification | Seam edges | Open | |
|---|---:|---:|---:|
| No locks | 116,136 | 22,166 | 19% |
| Locks | 178,028 | 638 | 0.4% |
| Locks, and no pruning of small components | 181,037 | 8 | 0.004% |

- Pruning can delete a small component that has locked vertices. B would have to forbid that.
- I did not trace the last 4 to 16 edges.
- Locks cost little here: 4% more triangles at 8 radii, up to 28% at 64 radii.
- **Positions would still differ slightly.** The part stores them on its own grid and transforms them at run time; the merged geometry
  stores them on the root's grid. The grids are 1/256 to 1/16384 of a unit, by object size. By estimate the gaps are far below a pixel, but
  not zero, so stray pixels are possible. Not measured. A has no such seams within an object.

### 3.5 Cost in the shaders

| Place | Change for B |
|---|---|
| Portal record | target node (exists today as `targetRootNode`) and a second entry number |
| Portal branch, `computeCulling.hlsl` about 755-810 | one more directory read; set the bit in the child record |
| Leaf branch, about 877 | skip `CLodRefinedChildSuppressesParent` when the bit is set |
| Interior portal | same branch; its bounds are only a tree test |
| Traversal record | **one bit. The plan's 12-byte record has none left** (page 20, block 9, 3 flags; page 20, index 10, 2 flags), so an index field must shrink |
| Requests | the interior's entry must be requestable, since its missing groups may be off screen |
| Cluster records, raster, shading | none |

Other systems, by reading:

- **Ray tracing:** no change. All portals of a placement share a transform, so they stay one BLAS and one instance.
- **Materials:** no change. Same base for all portals of the placement.
- **Shadow views:** same traversal. A closed interior must record a dependency, as a missing group does.
- **Voxels:** a voxel stand-in cannot be watertight against triangles, so a mixed cut would show at the seam. Best not to split
  a part into pieces there.

So the shader argument against B is modest. The case against it is that it gains little.

## 4. SARP's real merged meshes

All 37,154 meshes of the cache (schema 85, 2026-12-16). My cut agrees with `CLodEval merge-report` in 198 of 206 cuts over 25 roots, on
merged clusters, opened portals and part clusters. The other 8 are cuts printed rounded, exactly at a group's error.

### 4.1 There is almost nothing to split

| | Count | With several coarsest groups |
|---|---:|---:|
| Parts named by portals | 13,334 | **1** |
| Portals in merged roots | 257,078 | **1** |
| Merged roots, not counting portals without a stand-in | 6,318 | 17 |
| Placed directly only | 17,502 | 0 |

The builder aims for 384 clusters per group and allows 512, so small parts are often a single group. For this content B and A are the same.

But that one group is not always light: 3,784 of 30,836 unmerged meshes have over 16 clusters in it, and 720 have over 64.

### 4.2 Finer switching would gain almost nothing

I compared today's rule with a limit case: every portal decides with its *own* sphere and the node's error. No grouping with the same
errors can switch more finely, except by cutting inside a part's coarsest group. All 6,318 roots, one camera per distance and root, one
pixel of error at 1080 lines and 60 degrees, everything resident:

| Distance to root | Portals opened | Clusters drawn, merged + part | Drawn only because the node switches whole |
|---:|---:|---:|---:|
| 6,000 | 252,481 | 3.03 M | 0.3% |
| 25,000 | 232,088 | 2.72 M | 0.3% |
| 100,000 | 161,117 | 2.07 M | 0.3% |
| 200,000 | 102,142 | 1.44 M | 0.3% |
| 400,000 | 36,431 | 0.60 M | 2.4% |

Uses distance to the sphere, as the ray tracing view does off screen, where raster uses view depth.

### 4.3 Why

A stand-in with error E switches at a distance of about 935 E. Splitting a part pays only if the part is deep compared with that distance.
Of the 237,768 portals with a stand-in, **0.9% open a part whose radius is over a tenth of its switch distance**. They hold 2% of the
coarsest clusters. Large error at the switch means a far switch, and from there the whole part needs about the same detail.

It takes a part with a very accurate, and so very heavy, coarsest level to change this. That is a stuck part.

## 5. Zorah

### 5.1 What was used

I read only the needed buffers of the glTF and built the DAGs with the vendored `clusterlod.h` and meshoptimizer 1.3. As in the renderer,
each primitive is a part.

| Scene | Selection | Placed meshes | Parts | Portals | Triangles, unique / placed |
|---|---|---:|---:|---:|---:|
| A | within 3 m of (59.7, 9.5, -16.0): arch portal, metal grates, walls, planters, bushes, hedges, a palm | 24 | 47 | 105 | 12.1 M / 33.6 M |
| B | within 2.5 m of (1.1, 1.4, -37.8): garden wall, flowers, bushes | - | 31 | 78 | 3.5 M / 8.1 M |
| C | within 2.5 m of (67.3, 3.7, -10.8): trees, bushes, stone floor, arch, planter wall | - | 46 | 87 | 26.1 M / 54.6 M |
| D | within 25 m of (60, 6, 0): all meshes up to 120,000 triangles | - | 725 | 4,574 | 11.3 M / 85.2 M |

Helper cubes and planes were left out, and in B and C the 19-million-triangle floor `SM_StoneFloor_6m_A1`. Each `.scene` file lists the
meshes and matrices. Meshes in scene A by placements:

| Mesh | Placed | Triangles |
|---|---:|---:|
| `ArchPortal_B_Bottom` | 4 | 3,134,980 |
| `ArchPortal_B_Arc` | 4 | 2,280,922 |
| `MetalGrate_A1` | 2 | 3,144,948 |
| `Planter_A2` | 2 | 810,650 |
| `Wall_C1` | 2 | 744,633 |
| `Bush_A03` | 2 | 482,782 |
| `BushCover_A01` | 2 | 91,046 |
| `ArchPortal_B_Top`, `Flowers_A01`, `Bush_A01`, `TravelersPalm_A01`, `BushCover_A02`, `F02_SmallBush` | 1 each | 860,032; 270,727; 114,493; 72,487; 55,202; 37,124 |

Checks in every run: each path from the coarsest level to an original cluster is drawn exactly once, and no child is wanted without its
parents. Both counts were 0. Cuts use one pixel of error, 2 to 16 camera directions, distances in scene radii.

### 5.2 With today's fallback, no part has several coarsest groups

`clusterlod.h` now simplifies stuck groups with the sloppy simplifier as a last resort. With that on, at the default group size, **all 849 parts
in the four scenes end in one group**. In scenes A to C it is one cluster. Options A and B
are then identical. With small groups (24 clusters), one of scene A's 47 parts ended in two.

### 5.3 Without that fallback, B has a case, and finishing the part answers it

With the fallback off, a few parts get stuck: 2 of 47 in scene A, 3 of 46 in C, 4 of 725 in D. The worst is a primitive of `ArchPortal_B_Top`: 291,496
triangles, 10 coarsest groups, 3,445 clusters. Four ways to treat them:

- **A, stuck:** the portal opens all coarsest groups together.
- **B:** one portal per coarsest group, with locks.
- **A, finished:** the *part* is first simplified to one group, with the same simplifier the merge uses (pruning, then sloppy with locks).
- **A, sloppy:** today's last-resort fallback.

Triangles drawn:

| Scene, distance | A, stuck | B | A, finished | A, sloppy |
|---|---:|---:|---:|---:|
| A, 16 radii | 289,862 | 146,946 | **136,930** | 156,360 |
| A, 32 | 198,860 | 57,054 | **46,973** | 68,216 |
| A, 64 | 63,472 | 27,852 | **19,026** | 41,017 |
| C, 8 | 1,007,804 | 715,471 | **696,776** | 909,568 |
| C, 16 | 697,496 | 415,841 | **389,366** | 496,362 |
| C, 32 | 353,269 | 310,926 | **302,097** | 360,429 |
| D, 4 | 427,640 | 423,568 | **377,327** | 627,446 |
| D, 8 | 192,650 | 191,838 | **181,975** | 278,326 |
| D, 32 | 47,280 | **43,664** | 46,657 | 75,640 |
| D, 128 | 5,479 | **4,078** | 6,955 | 9,556 |

Triangles in memory (groups in use, parts counted once, plus merged groups):

| Scene, distance | A, stuck | B | A, finished | A, sloppy |
|---|---:|---:|---:|---:|
| A, 16 | 415 k | 133 k | **115 k** | 157 k |
| C, 16 | 1,011 k | 603 k | **541 k** | 555 k |
| D, 0.5 | 3,477 k | 3,448 k | 1,760 k | **1,697 k** |
| D, 8 | 257 k | 254 k | 216 k | **207 k** |

- B beats a stuck A because coarsest groups of one part have very different errors, and A must wait for the largest.
- Finishing the part removes that difference at its source. In scene D it also cuts the merged geometry stored in the root from 2.34 to
  0.45 million triangles.
- B wins at the far end of scene D, where few triangles are left.
- **Side result:** today's sloppy fallback drew 1.1 to 2.2 times as many triangles as finishing with pruning. The two builders
  accumulate error differently, so confirm this with the real builder before relying on it.

### 5.4 Entering a part below its coarsest level

B could also let the parent merge from a finer level of each part. This makes parts multi-piece on purpose. Scene A, groups of about 24 clusters:

| At 8 radii | Stored merged triangles | Drawn | In memory |
|---|---:|---:|---:|
| Enter at the top (A) | 8 k | **431 k** | **424 k** |
| Enter at up to 64 clusters, B | 480 k | 521 k | 758 k |
| Same, whole part (A) | 480 k | 504 k | 746 k |
| Enter at up to 256 clusters, B | 1,992 k | 767 k | 1,366 k |
| Same, whole part (A) | 1,995 k | 780 k | 1,407 k |

- It stores unique geometry per root, about as much as the level it enters at, and gives up the sharing that parts are for.
- It draws *more*, since merged errors grow from a lower start.
- At the same entry level, B draws between 5% less and 3% more than A at 4 and 8 radii. On average up to 25 of 105 placements were partly open.
- With the real group size, a level has several groups only above about 384 clusters, or 45,000 triangles per placement.

### 5.5 Regrouping merged levels

The plan keeps this as a separate experiment. Scene D, 4,574 portals, parts finished; drawn / in memory:

| Distance | Fixed tree of 8, no locks | Regrouped each level, locks |
|---:|---:|---:|
| 2 radii | 897 k / 539 k | 906 k / 640 k |
| 8 | 207 k / 159 k | 182 k / 216 k |
| 32 | 44 k / 41 k | 47 k / 77 k |

No clear winner in triangles, and regrouping keeps more in memory. **Leave the tree as it is.** My tree copies the current builder's method, not its code.

## 6. Prior art

[Nanite Assemblies](https://dev.epicgames.com/documentation/en-us/unreal-engine/nanite-assemblies) make the same choice as far as the documentation
tells: "root clusters of assembly parts are combined to create the lowest-resolution levels of the assembly". Merging starts at the
parts' coarsest clusters. They support "a single layer of instancing", so nesting goes beyond them. The page does not say how partial cuts are
handled, and I did not read the engine source.

## 7. Recommendation: changes to the plan

| Section | Change |
|---|---|
| 2, Terms | Add to *Part*: "It ends in one coarsest group." |
| 3.2, "A portal cannot be half open" | Replace with: "A portal is one member of a group, like a cluster. The clusters that refine into the group hide when it opens. The builder must not divide a portal's part between groups; above that it may group freely." This is no special case |
| 3.2, "The builder could go further" | Add the result of section 5.5: no gain measured |
| 3.1, directory | No change. Note that B would add one entry per split placement |
| 4.1, portals | The portal names a **target node** in the part, by default its top node. Costs nothing, and keeps B possible without a format change |
| 4.5, traversal record | Record that no flag is free; B needs one |
| 5.3, portals within portals | A merged part used as a part must also end in one group. SARP's error cap prevents that today: 4,806 of 6,318 merged roots have portals without a stand-in. Such a part needs an uncapped build, or its loose portals become part of what opens together |
| 9 | Remove nothing; add the open points below |

| Stage | Change |
|---|---|
| 0 | Add to `CLodEval`: coarsest groups per part, and clusters in them. Compare the sloppy fallback with "finish the part" in the real builder |
| 2 | Add the builder rule, checked by the validator: one coarsest group per part. Finish stuck parts with the merge simplifier. This changes part caches, so it can move to stage 3's rebuild |
| 3 | Portal record with a target node |
| 9 | Nested merged parts: build to one group |

**When to come back to B:** if real content has parts that are heavy at their coarsest level, are deep compared with their switch distance, and
cannot be finished without visible damage. The stage 0 counts will show it.

## 8. Risks and what was not checked

- **Finishing a stuck part can look worse.** The result was not judged by eye. In the real builder a part can also be stuck because
  validation rejected every candidate. Validation was not in the prototype.
- **The prototype is simpler than the real builder.** It has positions and normals only: no UVs, materials, validation, replacement vertices,
  voxels or skinning. Merged error is the sum of the steps, which is stricter than the current merge builder.
- SARP's part triangles were not decoded. Its results use bounds, errors and cluster counts, so no locks or cracks were tested on them.
- Nested portals were reasoned through, not prototyped.
- No GPU timing. Shader costs are from reading the code.
- Memory is counted in triangles of whole groups, not pages.
- The SARP cache predates the current builder (schema 87). Newer settings may leave more or fewer parts stuck.
- One prototype run failed because two runs wrote the same intermediate file. It was repeated alone.

Scripts, prototype and raw output: `D:\SARPData\crosspart` (`README.txt`, `src\xpart.cpp`, `res\`).

## 9. Addition: starting merges below the coarsest level

**Question.** Voxel assemblies build their parents from a chosen level of the part's voxel tail. Can triangles do the same?

**Method.** `src/xmatch.cpp` is `xpart.cpp` with the entry level chosen per placement: the coarsest level whose error is at most F times
the placement's own radius (`own:F`), or F times the scene's (`abs:F`). Real group size (384), sloppy last resort on, one portal per
placement. Without a match it reproduces the earlier numbers exactly. No run had a double draw, a hole or a non-monotonic cut. Cracks were not
counted.

Triangles drawn:

| Scene, distance in radii | Coarsest | own 0.3 | own 0.1 | own 0.3, portal per group |
|---|---:|---:|---:|---:|
| A, 16 | 156,360 | 137,726 | 152,332 | 137,726 |
| A, 32 | 68,216 | 46,661 | 72,671 | 46,661 |
| A, 128 | 25,826 | 9,723 | 18,519 | 9,723 |
| C, 8 | 909,568 | 738,980 | 725,412 | 733,446 |
| C, 16 | 496,362 | 261,380 | 208,610 | 256,858 |
| C, 32 | 360,429 | 88,774 | 63,697 | 91,919 |
| C, 128 | 274,202 | 7,557 | 7,235 | 8,916 |
| D, 8 | 277,892 | 162,893 | 187,619 | 162,893 |
| D, 16 | 150,864 | 70,520 | 80,707 | 70,520 |
| D, 32 | 75,691 | 28,682 | 34,338 | 28,682 |
| D, 128 | 9,556 | 4,916 | 3,689 | 4,916 |

Triangles in memory (parts once, plus merged), and merged triangles stored per root:

| | Coarsest | own 0.3 | own 0.1 |
|---|---:|---:|---:|
| A, stored | 8 k | 44 k | 118 k |
| C, stored | 7 k | 335 k | 458 k |
| D, stored | 326 k | 732 k | 2,039 k |
| C, 16, in memory | 555 k | 367 k | 371 k |
| D, 0.5, in memory | 1,671 k | 2,013 k | 2,699 k |
| D, 4, in memory (the worst case) | 357 k | 615 k | - |
| D, 16, in memory | 122 k | 125 k | 159 k |

- **Why section 5.4 found the opposite.** It entered *every* part at a fixed cluster count, down to levels far finer than needed. Here only parts
  whose coarsest level is bad for their size enter finer: 43 of 105 placements in A, 51 of 87 in C, 447 of 4,574 in D.
- **F below 0.3 stores much more** and helps only in C.
- **`abs:F` was no better.** Its best runs in D matched `own:0.3` at 32 radii only with similar or more stored geometry.
- **Small groups** (24 clusters, scene A): a portal per group drew 143 k against 149 k at 16 radii.

**SARP** (`j.py`, cache metadata only, triangle branch, 256,833 portals):

- 19,299 portals have no stand-in. For 17,152 the part's coarsest error is over the cap of 440. The median coarsest error of all 19,299 is 0.85 of
  the portal's radius; for portals that have a stand-in it is 0.009.
- Cut at an error of 220 or less, those 17,152 parts have 9 clusters at the median, 22 at 90% and 567 at most.
- 4,806 roots have such portals; 397 would still have some if every one over the cap could merge.
- With F = 0.3 and at most 220, 33,957 portals would enter finer: 338 k source clusters instead of 132 k.
- Not tested: whether the merged groups then fit the cap and the triangle budget. That needs the part geometry.

## 10. Addition: several portals into one part instance

**Question.** Let a part have an instance table, and let any number of portals name an instance and a target group. Is that option B?

**The same structure, but more freedom.** B's portals already shared one transform per placement and opened groups one by one. B did not
test entering one placement at *different levels*, and in section 9 most entry levels were one group, so there was little to split.

**Entering at different levels is mostly impossible.** To enter group h instead of its parent g, all of g is refined. But h usually has other parents,
whose clusters it also replaces, so they must be refined too, and so on along the level. `k.py` finds the independent pieces of every level in SARP's unmerged
parts (triangle branch):

| | |
|---|---:|
| Levels that can refine | 37,630 |
| ... that are one group | 37,582 |
| ... with several groups, in 16 parts | 48 |
| ... of those, all in one piece | 42 |

**With more to split.** Scene A, entered at a finer level and with small groups, so that placements have several entry groups. Merged
geometry stored is the same for both. Triangles drawn, one portal per placement / one per entry group:

| Group size, entry | Portals | 8 radii | 16 | 32 | 64 |
|---|---:|---:|---:|---:|---:|
| 24 clusters, 0.3% of the scene | 105 / 510 | 689 k / 677 k | 384 k / 366 k | 188 k / 184 k | 68 k / 74 k |
| 24, 1% | 105 / 181 | 393 k / 381 k | 181 k / 178 k | 97 k / 90 k | 52 k / 48 k |
| 64, 0.3% | 105 / 168 | 651 k / 624 k | 370 k / 337 k | 175 k / 150 k | 67 k / 68 k |

- Mostly 1% to 9% fewer triangles, 14% at best, and up to 8% more far away.
- These settings draw more than one portal at the matched entry level with the real group size (359 k, 138 k, 47 k, 21 k), and store 7 to 30 times as much.
- **Not tested:** a part far larger than its neighbours. The 19-million-triangle floor was left out of scene C.
