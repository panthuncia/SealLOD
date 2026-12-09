# Material overhaul OP0: the program census (§16 item 2)

Measured 2026-12-08 for [Materials_Overhaul_Plan.md](Materials_Overhaul_Plan.md) §16 item 2. It answers three questions:
how many programs real content makes, how visible pixels spread over them, and what one small evaluation bin costs
today. Paths are relative to the BasicRenderer repository unless they start with `SARP:`.

## Answers in brief

- **Programs are few.** Each content set makes 1 to 11 programs under the census hash, and at most 19 under the plan's
  literal endpoint rule. SARP SaveLab's 3,762 static meshes (3,175 distinct materials) make 11.
- **A handful of programs carry almost every pixel.** In a SaveLab frame, two programs hold 83% of the covered pixels.
  The top four programs plus terrain hold at least 94%. The whole frame has two distinct slab headers.
- **An empty bin costs nothing measurable. A near-empty bin costs about 11 µs** of evaluation pass time on this GPU.
  That equals the evaluation work of very roughly 15,000 to 35,000 simple pixels.
- **OD1 and OD2 hold.** There is no long tail for an interpreter to serve. Coalescing is worth having for bins under a few
  thousand pixels, but SaveLab today would gain well under 0.1 ms from it.

## Method

### Tool

`MaterialsCensus.exe`, a C++ tool in the session scratchpad
(`C:\Users\matth\AppData\Local\Temp\claude\416d0768339fe832\31e71850-cf64-4fba-806e-a82c904443f7\scratchpad\census\`).
It is not in the repository, so it may be gone. The hash below is specified fully, so it can be rebuilt. It links against
the main build tree's libraries with CLodCacheTool's flags (`make_build.py` there). It reads:

- **glTF** through `GlTFLoader::DescribeScene`. Uses are part placements.
- **USD** through `USDLoader::ParseMaterialGraph`, without loading textures. Each material prim is one use.
- **SARP NIF payloads** through `NifLoader::TryLoadCachedImportedAsset` on the deployed cache. The asset list is the
  1,464 assets in `SARP_asset_resolution_dump.txt` from a SaveLab radius-20 run. Each mesh is one use.

Per material it runs the real lowering (`br::materials::LowerMaterialDescription`), the real technique
(`PickTechnique`, with `MaterialCompileTextureStreaming` cleared) and `GetMaterialEvaluationShaderKey`. It writes one
CSV row per mesh or material with today's eval key and several hashes. Scripts beside it: `analyze.py` (per-set counts and
shares), `sarp_pixels.py` (the live SARP run), `pixels_join.py` (joins pixels to census rows), `BinCost.cs` with
`bincost.cmd` and `bincost_sampling.json` (the bin cost run).

### Content sets

| Set | Source | Rows | Notes |
|---|---|---:|---|
| `sarp_savelab` | SARP SaveLab statics, NIF payloads | 3,762 | Offline payloads only. See "What the offline census misses". |
| `bistro` | `bistro.glb` | 131 | Textured metal/rough. |
| `zorah` | `models/zorahv2/zorah_main_public.v2.gltf` | 2,882 | The public file has no textures at all: 3,283 constant materials. A weak content sample. |
| `trees_usd` | Baltic pine and Norway spruce USD | 83 | |
| `fixtures` | `Scripting/Scenarios/Materials/*.glb, *.usda` | 43 | Built to cover features, so every program is rare by design. |
| `dragon_tiger` | `dragon.glb`, `tiger.glb` | 1 | Both use the default material. Ignored below. |

## The census hash

The census hash approximates plan §4.1 stages 2 to 4: the lowered structure with every constant turned into a slot and
texture identity removed. It is FNV-1a 64 over the lowered `slab::SlabGraph`, plus the technique flags that live outside
the graph today.

**Covered:**

- Every value node: op, component count, argument ids. Node ids are kept: the builder is deterministic, so equal
  structure gives equal ids.
- Texture nodes: the binding's usage (role), channel swizzle, UV set, and whether a UV transform is present (not its
  value).
- Every slab: closure kind, input value ids, and the normal input: map present, channels, reconstruct/invert/negate
  flags, normal space, UV set, transform present.
- Every surface node (kind, slab, children, weight, thickness), the root, and the AO value.
- Alpha mode and two-sidedness.
- From the technique and description: glint, parallax, height from base alpha, object triplanar, terrain.

**Left out:**

- Constant values. All are slots.
- Which texture a binding names, so sharing one texture between roles does not split programs. Colour space, which is a
  view format and so instance data.
- Geometric displacement. It is the displacement slice, not the surface program.
- Vertex colour and vertex alpha. Today neither is part of evaluation for statics (vertex colour is set only for
  terrain). Hashing them would take SaveLab from 11 to 15 programs.
- Object-space normal maps, beyond the normal space already hashed.

**Variants** computed beside it:

| Variant | Change | Meaning |
|---|---|---|
| `evalkey` | Today's `GetMaterialEvaluationShaderKey` | Today's bins. |
| `topo` | `slab::TopologyHash` plus the extras | Today's slab topology. Counts equal `census` in every set. |
| `coarse` | Drops two-sidedness and transform presence | What canonicalisation could still merge if both became instance data. |
| `endpoint` | Constants exactly 0 or exactly 1 are hashed | The plan's literal stage 3 rule: "every constant that is not an exact structural endpoint becomes a slot". |
| `family` | Model, slab kinds, node count, alpha mode, kind name, extras | The coalescing bound: programs one library function produces, if every optional input coalesces (§16 item 10). |

**How it differs from the real compiler:**

- *Undercounts* where the real compiler specialises more. The `endpoint` column bounds this: a constant 0 or 1 may become
  structural. It also undercounts by leaving out vertex attributes and object-space normals, and by not modelling
  `static` parameters, node versions and kind versions. Kinds appear only as a name in `family`.
- *Overcounts* where canonicalisation would merge more. The census keeps value-node ids and argument order, with no
  common subexpressions or constant folding. Swizzles and UV sets stay structural. `endpoint` overcounts too: it treats
  every 0 or 1 as structural, even one that removes nothing.
- *Same on purpose:* surface tree shape, alpha mode, two-sidedness, parallax, triplanar and glint.

## Programs per content set

Distinct counts under each hash.

| Set | Rows | Distinct materials | evalkey | topo | census | coarse | endpoint | family |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| sarp_savelab | 3,762 | 3,175 | 10 | 11 | 11 | 8 | 11 | 5 |
| bistro | 131 | 131 | 6 | 7 | 7 | 6 | 9 | 3 |
| zorah | 2,882 | 341 | 4 | 5 | 5 | 3 | 10 | 3 |
| trees_usd | 83 | 83 | 2 | 2 | 2 | 2 | 2 | 1 |
| fixtures | 43 | 43 | 8 | 11 | 11 | 11 | 19 | 10 |

What the columns show:

- Removing texture identity and colour space merges nothing beyond today's topology hash (`topo` = `census`).
- The endpoint rule is the biggest multiplier: Zorah doubles and the fixtures go from 11 to 19. SaveLab does not move:
  its constants come from a fixed converter.
- Making two-sidedness and transform presence instance data would take SaveLab from 11 to 8.

### Use-weighted concentration (census hash)

Uses are placements for glTF, material prims for USD, and meshes for SARP (not placements).

| Set | Programs | Top 1 | Top 5 | Top 10 | Programs used once |
|---|---:|---:|---:|---:|---:|
| sarp_savelab | 11 | 85.2% | 99.4% | 100% | 2 |
| bistro | 7 | 84.2% | 99.8% | 100% | 1 |
| zorah | 5 | 59.9% | 100% | 100% | 0 |
| trees_usd | 2 | 53.0% | 100% | 100% | 0 |
| fixtures | 11 | 60.5% | 86.0% | 97.7% | 6 |

SaveLab's programs, by meshes:

| Meshes | Template | Today's eval key | Features |
|---:|---|---|---|
| 3,204 | single | `80000018` | base, normal |
| 312 | single_coverage | `10000001e` | base, normal, mask |
| 168 | single_coverage | `10000001e` | base, normal, mask, two-sided |
| 43 | single | `80000218` | base, normal, height, parallax |
| 12 | single | `80000000` | untextured |
| 8 | single | `8000001c` | base, normal, two-sided |
| 6 | single_coverage | `10000021e` | base, normal, height, parallax, mask |
| 5 | single | `80000108` | base, emissive texture |
| 2 | single | `88000018` | base, normal, triplanar |
| 1 | single | `80000008` | base |
| 1 | single | `8000010c` | base, emissive texture, two-sided |

### What the offline census misses

The SARP rows are the static NIF payloads before the renderer host converts them. Not included: the host's own material
changes after payload load (AssetBridge and MaterialBridge: CS PBR records, parallax height discovery, texture-set
overrides), terrain, grass, object LOD and distant trees, and actors. So 11 is a lower bound for SaveLab. The live
run below shows what this leaves out in one frame: terrain (one program) and object LOD meshes, which resolve to
existing census programs.

## Pixels per program (SARP, one frame)

### Run

SARP SaveLab, radius 20, raster with stochastic lighting (`SARP_RT_PATH_TRACING=0`, `SARP_STOCHASTIC_LIGHTING=1`),
grass off (the scene script's default), 1711 x 1048. The camera is the pose of `SARP:config/sarp_sampling_material_eval_timing.json`
(`--pos -17514.22,8938.78,3701.70 --yaw 82.319 --pitch -16.536`): a valley with a town, cliffs and forest. The control pipe
locks the camera, so the remembered camera is not used. The run took 60 s end to end.

`frame.capture` saved the visibility, identity and surface records targets. For every covered pixel, identity.x names a
32-byte record. Its material table index is the material. That gives pixels per material. `object.pick` on one pixel of
each material, largest first, returns the material's name and draw mesh. The name joins to the census rows. A name
shared by meshes of different structure is matched by the pick's cache source, else by the most common row (16,114
pixels).

### Results

Covered: 559,445 pixels (31% of the frame), in 1,044 materials. Picks reached 142 materials, holding 94.4% of the covered
pixels. The other 902 materials hold 5.6%. 758 materials have fewer than 64 pixels each (one wave), 9,718 pixels in all.

| Program | Template | Today's eval key | Pixels | Share of covered |
|---|---|---|---:|---:|
| base, normal | single | `80000018` | 362,840 | 64.9% |
| base, normal, mask, two-sided (foliage) | single_coverage | `10000001e` | 101,079 | 18.1% |
| terrain (host material, not in the census) | | | 47,938 | 8.6% |
| base, normal, mask | single_coverage | `10000001e` | 8,454 | 1.5% |
| base, normal, triplanar | single | `88000018` | 7,947 | 1.4% |
| not picked (902 small materials) | | | 31,187 | 5.6% |

- Cumulative: top 1 64.9%, top 2 83.0%, top 3 91.6%, top 5 94.4% of covered pixels, with the unpicked 5.6% unassigned.
- By material, not program: the largest material holds 9%, the top 10 hold 48%, the top 100 hold 92%. Materials are a long
  tail; programs are not.
- The slab header target has exactly two values over the whole frame: Single (80%) and SingleCoverage (20%).
- Object LOD blocks (`sarp-merged:*`) carry NIF material names and resolve to the base-and-normal program.

### Caveats

- **Near terrain is missing from the frame.** The lower part of the view has no visibility, identity or surface data at
  the capture point. Distant terrain is there (family 2 in the records). The same gap appeared at a second camera position.
  Terrain is one program, so this lowers terrain's share, not the program count. Not investigated further.
- Grass was off. With grass on, grass adds one program and a large pixel share.
- One frame, one view. Interiors, actors and effects were not sampled.

## The cost of a small bin today

### How today's bins run

`materials::evaluation::Pass::Record` (`Plugins/Materials/src/MaterialEvaluation.cpp:231`) records one step per active
compile-flag slot: bind the program's pipeline, push constants, and `ExecuteIndirect` for that bin's dispatch. The active
slots come from the scene's materials, not the view (`VisitMaterialEvaluationPrograms`,
`BasicRenderer/src/Integrations/Materials/Evaluation/BrMaterialEvaluation.cpp:186`). So a program whose objects are all off
screen still records a step, with zero groups. There are no barriers between steps.

### Run

One demo run, 30 s (`BinCost.cs`, deferred lighting with VSM shadows, the profiler with `bincost_sampling.json`):

1. Base: floor and 12 spheres (the dielectric and metal rows), all one program.
2. Six fixtures added behind the camera at 2% scale, each a program the base lacks (coat; coat with a normal map; coat
   with a textured weight; coat and fuzz; masked card; UV-transformed base texture). These are six empty bins.
3. The same six moved into view: a few pixels each. Six near-empty bins (one or two waves each).
4. The six removed: the base again, as a drift check.

Statistical profiler, GPU time of `EvaluateMaterialGroupsPass`, 30 to 40 samples each:

| Case | Mean (ms) | Std dev (ms) | Delta from base |
|---|---:|---:|---:|
| Base | 0.6311 | 0.0026 | |
| + 6 empty bins | 0.6320 | 0.0046 | +0.9 µs (noise) |
| + 6 near-empty bins | 0.6955 | 0.0074 | +64.4 µs |
| Base again | 0.6306 | 0.0030 | -0.5 µs |

`BuildPixelListPass` and `SlabTileClassifyPass` did not change.

### Reading

- **Empty bin:** within the noise (about 1 µs for all six together). Binding a pipeline and an empty indirect dispatch
  is free here.
- **Near-empty bin:** about 10.7 µs each. The pixel work in those bins is a few hundred pixels in all, worth well under
  1 µs. The rest is a dispatch that cannot finish faster than one wave of that program. The total suggests the six
  do not overlap, although no barrier separates them (inferred from the sum, not observed).
- **In pixels:** a whole-frame evaluation costs on the order of 0.3 ns per pixel for a single slab and 0.7 ns per pixel
  for the layered stress panel (from the earlier `slab_baseline_sampling` runs: 1.47 ms for the full-screen stress
  panel; the pixel counts behind both figures are estimates, not measured). So one near-empty bin costs about as much as 15,000 to 35,000 pixels of evaluation. These per-pixel figures are
  rough: the pass totals include pixels the census did not count.

Four of the six bins were layered programs, one masked and one single slab. Per-bin costs were not separated. A bin of a
short program may cost less.

## Conclusions for the plan

**OD1 (generated HLSL per program) holds.** The plan assumed a few dozen programs carry almost every pixel. The census
finds fewer: 5 to 11 per content set under the census hash, 19 at most under the literal endpoint rule, and two programs
carrying 83% of a SaveLab frame. Compile counts are small. The warm-load target (compile nothing) is easy to meet for this
content.

**OD2 (no interpreter) holds.** There is no long tail of programs. SaveLab has 1,044 materials in one view but they map to
about five programs. At 11 µs per near-empty bin, even 10 near-empty bins cost about 0.1 ms. An interpreter would not pay
for itself.

**Coalescing thresholds.** Coalescing pays when the saved step costs more than the extra work of running the small
program's pixels on the larger one:

`pixels x (parent cost per pixel - child cost per pixel) < about 11 µs`

With a per-pixel difference of 0.1 to 0.5 ns, break-even is 20,000 to 110,000 pixels. Recommendations:

- Coalesce a program into a compiled parent when its visible pixels stay under **8,192** (about 0.4% of 1080p). That is
  safely below break-even for any parent within about 1.3 ns per pixel of its child.
- Do not coalesce by pixel count when the program has zero pixels: empty steps are free. Program and slot reclamation is
  needed for slot count and memory, not for frame time.
- For SaveLab today the gain is small: the census found one or two programs with few pixels per view.

**Canonicalisation priorities.**

- Restrict the endpoint rule. Treating every constant 0 or 1 as structural doubles Zorah and nearly doubles the fixtures,
  while it removes no closure. Keep an endpoint structural only when it removes a closure, a layer or a texture fetch
  (a coat weight of 0, a missing map).
- Making two-sidedness and UV-transform presence instance data would merge SaveLab's 11 programs into 8.
- Vertex colour and vertex alpha will become structural when the Skyrim library reads them. Expect SaveLab to go from
  11 to about 15 programs. That is still far under the plan's assumption.

**Measure again at OP5.** The plan's T4 report should carry the bin count, the steps with pixels, and the steps under
64 pixels, from the first cutover run. Repeat this census with grass on, actors and an interior.

## Runs

Five SARP launches, each under 60 s. The first four failed on the camera: the default camera faces the sky (run 1 and a
retry with the same pose), and `--pitch -20` from the default position put the camera inside a mountain. The fifth gave
the results above. One demo launch (30 s). The deployed `demo_camera_state.json` was edited for the second launch and
restored byte for byte. The demo exe was staged as `BasicRenderer_census.exe` in the runtime folder.
