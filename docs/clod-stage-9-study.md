# Is stage 9 worth building?

Written 2026-12-30, offline, on existing caches of schema 89. Stage 9 of [the parts plan](clod-unified-parts-plan.md) is portals within portals: transforms composed at run time, a builder
that no longer copies merged parts, USD libraries as parts in one file, and merged parts for nesting without an error cap. Steps 11 and 12 are those of [GPU memory on demand](gpu-memory-on-demand.md).

Each number is marked where it matters: **measured** (counted in caches), **derived** (arithmetic on measured numbers) or **estimate**. Nothing here was run on a GPU.

## Answer

**Do not build stage 9.** The copies it would remove are not there: no merged region in the Skyrim cache holds a cluster copied from a model or from another region. In USD assemblies the
copies are real, but they cost disk and some build time, not GPU memory.

| Item | Worth today | Cost | Verdict |
|---|---|---|---|
| Composed transforms at run time | 0 MiB in Skyrim, 0 in the demo's assets | Large: walk, every transform read, ray tracing's placements, skinning, links | **No.** Helps only content nobody has |
| Builder stops copying merged parts | 0 copied clusters in 6,445 regions | Needs the item above | **No** |
| Merged parts without an error cap | Nothing without nesting. The setting exists already | None | **No** |
| USD assemblies name their parts | About 3.1 GiB of disk for the pine, up to 10 of 96 s of its build, no GPU memory | Medium: builder, importer. No shaders | **Later, if USD content ships** |
| Step 12a, page classes in half steps | About 90 MiB at rest (estimate), 100 before part-filled slabs (derived) | Small. **No format change, no rebuild** | **Build first** |
| 4 MiB streaming slabs for small classes | 32 MiB at best alone, 64 with the new classes (derived) | Small | **Build second** |
| Step 11, moving pages | At most 80 raster, 64 path traced (derived); little after the two above | Medium | **Not now** |
| Step 12b, one pool | About 11 MiB (derived) | Medium, a new policy for kept pages | **Drop** |

## 1. What is stored

Measured with `CLodEval sharing-census` and `scripts/clod_sharing.py` (SARP), which compare clusters by what they draw, in whatever part, page or level they are.

The Skyrim pack holds three generations of terrain of about 4 GiB each, of which at most one is in use. One is counted here. I did not determine which is current; they are nearly the same size.

| Kind | Parts | Pages | MiB | MiB in the pool | Base MiB | Portals |
|---|---|---|---|---|---|---|
| Models | 30,805 | 76,125 | 2,205.6 | 2,988.3 | 801.7 | 0 |
| Terrain | 48 | 20,090 | 4,011.5 | 4,521.2 | 3.3 | 0 |
| Merged regions | 6,445 | 25,917 | 2,219.6 | 2,993.6 | 731.1 | 248,529 |

"In the pool" is with every page rounded up to its class.

### Copies in Skyrim

| Where the same cluster is stored again | MiB |
|---|---|
| In another model | 237.6 |
| In another merged region | 0.7 |
| In terrain | 0.4 |
| In the same part | 8.0 |
| **From a model or region into a region that contains it** | **0** |
| All, of 8,410 | 246.7 (2.9 %) |

- Embedded parts keep their own space, so a copy is found bit for bit. The same comparison finds every copy in the USD assemblies below, and the region files list no embedded part either.
- Of the model copies, 184.4 MiB are 4,166 whole models equal to another one: the same mesh with other textures. They take 257.1 MiB in the pool, if all were loaded.
- Tamriel's 5,130 regions name 6,010 models, 728 of them equal to another: at most 31.7 MiB in the pool, 7.8 of it base. Models placed without a region are not in this.
- Regions do hold 163.8 MiB of exact triangles of small models. That is a choice of the builder, cheaper than a portal, and not something nesting would remove.

### What sharing by name already saves

The 13,345 models that portals name take 925.1 MiB. Half are named by at least 2 regions, a tenth by 18 or more, one by 2,174. Stored once per region they would take 13,002 MiB, once per
portal 17,753 MiB. Placements cost 16.7 MiB, portals 3.8. **This is the saving that parts were built for, and it is there without nesting.**

### A second level of regions

This is the one place where nesting could apply in Skyrim. The census of 2026-12-27 has it, built but not in use.

- 821 second-level regions embed the first level's portals: 252,119 in both. **Every region is embedded exactly once**, so naming instead of embedding shares nothing.
- It would save the first level's files, about 2.2 GiB of disk, if both levels are kept.
- The level's own geometry, built without an error cap, added 3.3 % clusters (997,763 to 1,030,450).
- The plan's stage 4 measured why the level stays off: 468 MiB less base, but 300 to 400 MiB more streaming, culling 8 and 17 % slower, a pack 56 % larger, no faster loading. Nesting changes
  only the pack size.

### USD assemblies in the demo

Of 424 entries only 54 have the current schema: the pine and a branch. The other 370 were not read. Zorah was left out as asked, so this says nothing about it.

| | Parts | MiB |
|---|---|---|
| Models | 27 | 3,088.0 |
| Assemblies | 27, with 3,388 portals | 3,088.7 |
| **Assembly clusters that are also in a model's entry** | | **3,086.7** |

- An assembly's file contains all its parts, and each part also has an entry of its own. Half of the disk is copies.
- The separate entries are made during the import and are not drawn beside the assembly (by reading, not checked live). So **no GPU memory is saved**.
- Nesting in the source is already flattened to placements of leaves, at 64 B plus bone remaps each. No geometry is copied for it.
- 312.7 MiB are the same branch imported from two scenes.
- Build time, one run of the pine: 96 s, of which the assembly step 10.4 s and the parts 86 s. The two largest parts end the parts' time, so nothing here shortens it.
- Peak memory of a full build was 38.4 GiB. The kept parts are about 3.1 GiB of it at most (estimate).

## 2. What it would cost

From reading the code. No time was measured.

### Composed transforms

- **Schema:** stays 89. `CLOD_INSTANCE_NAME_FLAG_COMPOSED` and a portal's `depth` are reserved. The builder's revision changes, so merged regions and assemblies are rebuilt.
- **Walk:** opening a portal *replaces* the transform by the portal's (`computeCulling.hlsl`, `workGraphCulling.hlsl`). It would have to multiply, and write the product to a per-frame buffer:
  one allocation per portal opened inside a portal, in both phases and every view, with a rule for when the buffer is full.
- **Readers:** all go through `CLodLoadAssemblyTransform` and `CLodLoadAssemblyPlacement` in `clodPartAccess.hlsli`. That is one place to edit, but a branch in every raster, Reyes, shadow,
  material and hit shader. About 20 shader files call them.
- **More than a matrix:** material bases add up and bone remaps chain.
- **Ray tracing:** the placement table and the persistent TLAS key a placement by its owner and transform name. A name from a per-frame counter would change each frame and rewrite the TLAS. So
  the name must be stable, for example a hash of the path. The wind skin cache has the same need.
- **CPU:** `LinkPortalParts` refuses parts that open parts. Use counts, held roots and release (stage 8b) would have to follow references through levels, and refuse cycles.
- **Depth:** 2 would do for a second level. More needs a bound in the walk.
- **Culling:** it adds work to the walk whose cost [the culling study](clod-combined-culling.md) wants lower. How much is a guess: small per node, but paid by all content.

### USD assemblies that name their parts

- The format stores bone remaps for portals into other parts already. The builder refuses them for parts outside the file (`ClusterLODMergeHierarchy.cpp`), and the importer hands it artifacts
  instead of names (`USDAssetAssembly.cpp`, `USDGeometryExtractor.cpp`).
- No shader, walk or ray tracing change. USD caches are rebuilt.
- Skinned placements have nothing that stands for them, so all parts still load when the assembly is registered.
- A cheaper way to the same disk: delete the parts' entries once the assembly is stored. An interrupted import then starts again from the first part.

## 3. Steps 11 and 12 after stage 8b

8b removed the separate pinned pool as a limit on its own, returns empty slabs and lets go of roots. What is left is rounding of pages to their class, and slabs that are only partly used.

### Page classes in half steps

The table in gpu-memory-on-demand.md calls this a format change. **It is not.** A stored page has its real size, and only the pool rounds it. Measured on the pages of today's pack, without
a rebuild (122,132 pages, 8,436.7 MiB, 1,099.3 of them base):

| Classes | Pool MiB | Base MiB |
|---|---|---|
| Today: 4, 8, 16, 32, 64, 128, 256 KiB | 10,503.1 | 1,536.1 |
| + 192 | 10,081.3 | 1,465.0 |
| + 96, 192 | 9,844.5 | 1,388.4 |
| **+ 12, 24, 48, 96, 192** | **9,601.4 (-8.6 %)** | **1,322.1 (-13.9 %)** |

For the saved view at rest (section 14 of gpu-memory-on-demand.md, one launch), derived with the pack's mix of page sizes per class, which the view need not have:

| MiB | Raster | Path traced |
|---|---|---|
| Base, 717 in use now | -100 | -100 |
| Streaming pages, in use or idle | 524 to 481 | 566 to 519 |
| Streaming slabs held today | 672 | 688 |
| Slabs needed if every class filled its slabs: today | 592 | 624 |
| the same, half steps | 592 | 624 |
| the same, 4 MiB slabs up to 32 KiB, today's classes | 560 | 592 |
| the same, half steps and 4 MiB slabs up to 48 KiB | 528 | 560 |

- **The base saves about 100 MiB**, less some 10 for part-filled 4 MiB slabs of five more classes (estimate).
- **Streaming saves nothing by classes alone**: with 16 MiB slabs, five more part-filled slabs take back what the rounding gave. It could even cost up to about 40 MiB (estimate). So streaming
  should get the new classes only together with small slabs.
- The page planner also counts in powers of two. Telling it about the new classes would pack better at the next rebuild. That gain was not measured, and is no reason to rebuild.
- 192 KiB does not divide a slab: 1.6 % of a 4 MiB slab is lost, 0.4 % of 16 MiB.

### Moving pages out of thin slabs

Held slabs minus perfectly filled ones is 80 MiB raster and 64 path traced. That is the most that moving can give. It costs a GPU copy, a changed directory entry at a safe frame, and a rebuild
of the CLAS of moved pages, because a CLAS keeps the address that hits are decoded from. The idle rule already empties slabs over time. Small slabs get part of it more simply.

### One pool

Base pages have 728 MiB of slabs for 717 used. Mixing them with streaming pages could save those 11 MiB, and would then keep streaming slabs from emptying unless kept pages can move.

## 4. Recommendation

In this order. Steps 1 and 2 are independent of stage 9 and of any cache.

**Step 1. Classes in half steps for base pages** (S, a few hours).
- Files: `CLodPagePool.h/.cpp` (sizes per role, the check for powers of two), `CLodPageResidency.h` (`kSizeClasses` is a copy of the count), `CLodPageStreamer.h/.cpp` and
  `CLodStreamingSystem.cpp` (loops and the log), `clod-memory.md`.
- Tests without a GPU: `pclod_streaming_random` and `clodrt_streaming_tests` with the new classes. New: a page of each size gets the smallest class that holds it, and the last page of a
  192 KiB slab ends inside the slab. Page offsets are multiples of 4 KiB, as addresses need.
- **Built 2026-12-30**. The pack's base pages take 1,322.1 MiB in slabs of 1,372; before, 1,536.1 in 1,560. In the game the base went from 736 to 644 MiB of slabs.
- *Done when* they pass, and the pool filled with the pack's base pages takes 1,322 MiB plus part-filled slabs. Then one live launch: base about 90 MiB smaller, same image.

**Step 2. Small slabs and half steps for streaming pages** (S to M, a few hours).
- 4 MiB slabs for classes up to 48 KiB, as section 7 of gpu-memory-on-demand.md designed.
- **Built 2026-12-30**, without the second buffer that this study first asked for: large slabs are runs of four small ones in the same buffers. In the game, at the saved view, 624 MiB of streaming
  slabs instead of 720 in raster and 720 instead of 848 path traced: it stays. The numbers are in [clod-memory.md](clod-memory.md), "Page classes".
- Tests as in step 1, plus a random run in which both kinds of slab run out.
- *Done when* they pass, and one live launch at the saved view holds fewer slabs than 672 raster and 688 path traced, with no more missed pages. Between 0 and 144 / 128 MiB is possible; if
  it is below 30, undo it.

**Then stop.** Measure thin slabs again before thinking about moving pages.

**Only if USD content is to ship: USD assemblies name their parts.**
1. The builder accepts skinned placements of parts outside the file (S). Test: `CLodEvalTests` builds one assembly both ways and compares `digest`.
2. The importer passes names, and the runtime loads the parts (M). *Done when* the pine's pack is about 3.1 GiB smaller, and the import still resumes after an interruption.

**When to look at nesting again.** When content places the *same group of parts* many times: building kits, copied forest patches, a USD scene that instances assemblies. The census shows it as
second-level regions embedding a region more than once. Until then the refusal and the reserved bits stay, and cost nothing.

**A larger saving that is not stage 9:** the two unused generations of terrain are about 8 GiB of the pack, a known open defect.

## 5. Limits

- The view's numbers come from one launch at one place. The pack's sums do not depend on a view.
- Which pages a typical view loads was not recorded. Zero copies in the pack means zero in any view, but the split of page sizes per class is an assumption.
- Clusters are compared bit for bit by what they draw. The same surface cut into other clusters is not found.
- The second level was judged from an older census, not from a build with today's format.

## 6. Repeating it

```
CLodEval sharing-census <cache root> --out <prefix>
python scripts/clod_sharing.py <prefix> --skip "<regex of parts to leave out>"
```

10 s and 0.7 GB for the Skyrim cache.
