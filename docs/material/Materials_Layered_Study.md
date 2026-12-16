# Materials the graph language cannot express: a study

Written 2026-12-12 with OD28 (Materials_Overhaul_Plan.md §11.2, §13). OD28 keeps the terrain's layers in terrain HLSL behind a
thin graph over `terrain.surface`, because the graph language cannot say what the terrain does. This study asks what it would
take for the language to say it, and the related cases: per-region layer loops, texture arrays, and the iterative and
cooperative techniques around them. It compares what other systems do, lists the gaps, and recommends a design with its costs
and the decisions it raises. Nothing here is scheduled; the natural home is OP9, which writes Skyrim's `land` library function.

Status (OP9.8, 2026-12-16): built. Custom surface nodes in OP7.2; handle values and record lists in OP9.2 (LS3); `fold` in
OP9.3 (LS4); the `land` function and LS6's measurement in OP9.4. Sections 1-6 are the study as written; section 7 holds
the answers, the measurements and the limitations left.

Two directions were asked for, and they combine:

1. **The language expresses these materials naturally and efficiently** (the owner's preference).
2. **An API for HLSL custom nodes that blend like any node**: hand-written HLSL that yields a surface the compiler composes,
   fits and stores like a graph's.

## 1. The cases

What the terrain does today (`Plugins/Terrain/shaders/include/terrainCommon.hlsli`, `TerrainEvaluateSurface`), and its
relatives in other content:

| # | Case | Today | Why a graph cannot say it |
|---|---|---|---|
| C1 | **Per-region layer loop.** A region (a terrain cell quadrant) lists its layers: `region.layerRefCount` references into a layer table, each with textures, tiling, height-blend and glint parameters. The pixel loops over them (`[loop] for (localLayer < region.layerRefCount)`). | Terrain HLSL. | Graphs have no loops (MaterialX has none), and the trip count is data, not a compile-time constant. |
| C2 | **Texture sets as data.** Each layer's diffuse, normal and height are bindless descriptors (streaming texture ids) in the layer record. | Terrain HLSL reads the ids from a structured buffer. | A graph's textures are instance constants (one handle per `Sample` node). A list of handles indexed by a loop variable is not a value the language has. Texture arrays (`Texture2DArray`) exist as a handle type (§3.1), but the terrain has none: its layers are separate, separately streamed textures. |
| C3 | **Weights from a cached field with cooperative loading.** Layer weights are cubic-interpolated from per-region weight blocks that a thread group loads into group-shared memory first. | Terrain HLSL in the evaluation pass. | A program is per sample; it cannot cooperate across a group. The weight lookup is a provider (a resource view) at best. |
| C4 | **Height-based layer blending across the list.** Weights sharpened by each layer's height (`TerrainHeightBlendWeights`), normalised over all layers. | Terrain HLSL. | A reduction over the list: every layer's height must be known before any layer's final weight. Expressible for a fixed list as a graph, not for a data-sized one. |
| C5 | **Stochastic tiling.** Three hex-grid samples per texture, variance-preserving blend through an inverse LUT. | Terrain HLSL. | Expressible as a subgraph (three samples, arithmetic, a LUT sample), but cost and gradients want it hand-tuned: a natural custom node. |
| C6 | **Parallax occlusion mapping** over the blended height. | Terrain HLSL (`TerrainParallaxCoords`, a `[loop]` march). | Iterative (plan §16 item 8: a custom node taking texture handles). |
| C7 | **Dominant-layer selection.** The glint of the layer with the largest weight. | Terrain HLSL (`TerrainSampleDominantGlint`). | An arg-max over a data-sized list. |
| C8 | **A surface whose closure count follows data.** A layer of another kind (wet mud, snow with glints) where present. | Not done: today's terrain is one slab. | The normal form's shape is static per program (OD19). A loop can only make a shape-uniform result (all layers `Parameter`-mixed into one closure) or a bounded worst case. |

Outside terrain the same shapes recur: vertex-painted multi-layer walls (a fixed 2-4 layers: C4 and C5, no C1), decal and
splat atlases (C2), snow and moss over anything (overlay sources, done in OP7.1), triplanar rocks (fixed, expressible).

## 2. What other systems do

**Unreal Engine, Substrate.** Substrate's material is a tree of slabs combined by operators: horizontal mix, vertical layer,
add, weight, and select (Siggraph 2023, the PDF beside this doc). The tree is compiled; at run time each pixel holds at most
a budgeted number of closures, and an over-budget tree is simplified at compile time ("Substrate tree" simplification, with
a per-platform closure budget). Layering is therefore static in structure. Variable layer counts do not exist inside a
material; they come from the systems below, which generate a static material per combination.

**Unreal Engine, Material Layers and Landscape.** *Material Layers* (the layer-stack asset) compile a fixed stack of
material-attribute functions blended by masks into one shader; changing the stack's structure on an instance makes a new
permutation. *Landscape* materials use `Landscape Layer Blend` (weight, height and alpha blend modes) over named layers whose
weights come from weight maps (four layers per RGBA map). The engine compiles a material permutation per combination of
layers a landscape component actually uses, so each component's shader has a fixed, small layer list; the cost of many
layers is paid in permutations, not in loops. The texture sampler limit caps the list (shared samplers lift it). Runtime
Virtual Texturing caches the blended result for distant terrain and for meshes that blend with it (mesh blending reads the
RVT, as our §7.2 (c) and OP7.4 plan). *Custom* expression nodes take arbitrary HLSL, may loop, and can take texture objects
as inputs; they output values, not surfaces (a Custom node cannot emit a Substrate slab; its outputs feed slab inputs).

**MaterialX and OpenPBR.** MaterialX node graphs have no loops and no arrays of textures (`filename` is a single image, with
`<UDIM>` and other tokens resolved per file). Layering is the `layer` BSDF node (vertical) and `mix` (horizontal), and
OpenPBR is one monolithic surface model (base, specular, coat, fuzz, thin film, transmission, subsurface) whose layers are
fixed by the model: a layered look is expressed by parameters, not by stacking surfaces. Custom nodes are a `nodedef` plus an
`implementation` per target (inline `sourcecode` or a file and function), returning values or closures in the target's own
closure model. Iteration lives in custom implementations only.

**Frostbite.** The published terrain work (Andersson, "Terrain Rendering in Frostbite Using Procedural Shader Splatting",
Siggraph 2007; Widmark, "Terrain in Battlefield 3", GDC 2012) splats procedural material shaders per terrain tile and caches
the result in a virtual texture: the per-pixel cost is a cache read, and the layer loop runs only when a page is (re)built.
The shader graph system generates fixed-structure shaders; layer variability is handled by which shaders a tile's splat
list runs, chosen on the CPU.

**Unity HDRP, LayeredLit.** A fixed maximum of four layers (base plus three), blended by vertex colour or mask, optionally
by height ("height-based blend" with a transition width and per-layer height offset), compiled as keywords per enabled layer
count. No data-driven count.

**Far Cry and other open-world terrains** (Ubisoft's adaptive virtual textures, GDC 2015 and 2018) follow Frostbite: a
material id or weight map per texel, a bake into a virtual texture page with all layers, and only the page read per pixel.

**What they share.** No production system exposes a data-sized loop over layers to authors in its graph language. Two
strategies replace it: (i) *permutation by combination* (Unreal Landscape, Unity), where each region's actual layer list
compiles to a fixed shader, and (ii) *bake to a cache* (Frostbite, Far Cry, Unreal RVT), where the loop runs at page build in
code the engine owns. Hand-written code (Custom nodes, implementations) covers iteration everywhere. None lets custom code
return a closure that the layering system then fits: custom code feeds a fixed closure's inputs.

## 3. Our gaps, against the cases

| Need | Cases | Our language today |
|---|---|---|
| A loop over a data-sized list, with a bound | C1, C4, C7 | None. |
| A list of records as an external value (count, per-element fields, texture handles) | C1, C2 | Externals are single values; a resource-view provider can expose a buffer, but a graph cannot index it by a loop variable. |
| Texture handles as values passed through to nodes | C2, C6 | Plan §16 item 8 already needs it (handles as values in the instance layout); not built. |
| A reduction across iterations (normalise, arg-max) | C4, C7 | None. |
| Cross-sample cooperation | C3 | Out of scope for programs: the provider's pass does it, and the program reads a resource view. |
| Iterative techniques | C6 | Custom value nodes (Function providers), planned with handle arguments. |
| A surface from hand-written code that composes like a graph's | C5 wrapped, C8, CS-style content | Field surfaces (`Input("terrain.surface")`, a module-registered surface) exist as *inputs*, and overlay sources (OP7.1) as run-time operands; a custom node returning a surface with a declared shape does not. |

## 4. Direction 1: the language says it

**Bounded folds over lists.** A new graph construct, `fold`:

```
fold(list, body, combine, max)
```

- `list` is an external of a new provider shape, a **record list**: a count and a per-element record (typed fields,
  texture handles among them) at a sample (the terrain region's layer list; a splat atlas's entries). The provider is a
  resource view; its accessor is `uint Count(s)` and `Record Get(s, i)`.
- `body` is a graph function from a record (and the sample) to a value or a surface.
- `combine` is `sum` (values), `Mix(…, Parameter)` (surfaces of one closure structure: the result is one closure set, the
  terrain's case), `Mix(…, Exact)` (keeps every element's closures: the shape is the body's times `max`, which the fit then
  brings to budget at compile time), `argmax(key)` (C7), or a two-pass `normalize(weightField)` (C4: first fold the
  weights, then the surfaces).
- `max` bounds the trip count. The compiler emits a `[loop]` with an early out at `Count`, and the normal form's static shape
  is the combine's shape at `max` (one closure set for `Parameter`).

**Handle values.** Texture handles become values with a type per dimension (the §3.1 handle types), legal in records and as
node arguments; a `Sample` node samples a handle value (with `NonUniformResourceIndex` when the compiler cannot prove it
uniform across the wave). This is plan §16 item 8's requirement, made general.

**Derivatives.** The body is per sample, so its gradients are the sample's; a handle from data carries none (item 8's rule).
POM stays a custom node.

**What the terrain becomes.** `land = fold(terrain.layers, LandLayer, Mix(Parameter), 8)` with `LandLayer` a library function
(stochastic sample custom node, height, normal, slab inputs), the weights from a `terrain.weights` resource view (the
cooperative load moves into its producing pass, C3), the height-blend as a first fold. The RVT bake compiles the same program
in a `Field` context.

**Costs.**

| Item | Work | Risk |
|---|---|---|
| Record-list provider shape, accessor generation, presence and fallback rules (§3.3's table, extended) | Medium | Low: a resource view with a generated accessor. |
| Handle values in records and node arguments; instance layout carrying handles; `NonUniformResourceIndex` analysis | Medium | The incremental cost only (handle loads per fold element, extra samples per pixel; bindless divergence is already the norm, LS3). |
| `fold` in the IR, the optimiser (constant folding, slice splitting inside loops), the derivative plan, code generation | Large | Loops defeat some of the compiler's whole-graph rewrites (CSE across iterations, constant folding of per-element data); the slices must still split (a coverage slice that folds only the coverage). |
| CPU twin (interpreter loops) and the reference (MaterialX has no loop: our `brlib` node, with an unrolled MaterialX expansion for a fixed `max` as the reference) | Medium | The unrolled reference grows with `max`. |
| Normal form: `Exact` folds produce `max`-sized shapes; the fit's compile time grows with them | Small (Parameter) to medium (Exact) | The shape at `max` drives the record budget; most uses must be `Parameter`. |
| Performance parity with today's terrain | Unknown until measured | The hand-written terrain is tuned (shared weights, LUT tricks). A generated loop must match within the 3% rule at the terrain pose, or the terrain keeps the custom-node route. |

Altogether about the size of an OP stage pair (language plus terrain port), and OP9's `land` function is the natural place.

## 5. Direction 2: HLSL custom surface nodes

A **custom surface node** is a Function provider (§3.3) whose output type is `surface`, with what a surface needs declared at
registration:

- **Static shape** (as overlay sources declare theirs, OD19): closures by kind, covers, the record bound. The compiler plans
  fits against it like any subgraph's shape.
- **The function** writes a `MaterialsForm`-shaped result (closure inputs per declared closure, weights, covers) through a
  generated struct, so the compiler binds its outputs into the program's normal form. Inside, anything goes: loops, handles
  from its own records, group-shared data is still out (per sample).
- **Slices**: an optional coverage function and displacement function; without them the node has none (coverage 1, no
  displacement), stated in the program's metadata.
- **Requirements, footprint, determinism, derivatives** as §3.3 asks of any provider.
- **CPU twin** optional (OD11): without one, raster against path tracer, and the report says so.

Composition then works unchanged: `Mix(rock, customSurface, w)`, `Layer(dust, customSurface)`, an overlay source whose sample
function calls it.

**What the terrain becomes.** `land = TerrainLand(...)`, the existing evaluation behind a custom surface node with a one-slab
shape: what OD28 (a) does today with `terrain.surface`, made a general facility rather than a terrain-module special input.

**Costs.**

| Item | Work | Risk |
|---|---|---|
| Surface-typed Function providers: shape declaration, generated output struct, binding into the normal form | Small to medium | Low: field surfaces and overlay sources already do most of it. |
| Handle values as node arguments (shared with direction 1) | Medium | As above. |
| Optimiser opacity | none | The compiler cannot fold constants into it, split its slices, or share its samples with the rest of the graph. |
| Validation | Small | No CPU twin by default; agreement is by path tracer only. |
| Portability | none | HLSL only; a second target (a Vulkan host's SPIR-V through DXC is fine; a MaterialX export is not) writes its own. |

## 6. Recommendation

Both, in this order:

1. **Custom surface nodes first** (direction 2), with handle values as node arguments. They are small, they generalise what
   OD28 (a) and OP7's overlay sources already do, they give Community Shaders and other hosts an escape hatch for hand-tuned
   code that still composes and fits, and they give the terrain a uniform route (`TerrainLand` as one node) before the
   language can say it. Gate: a custom one-slab surface node in a `Mix` with a graph surface, CPU-less agreement with the path
   tracer, 0 compiles, and the terrain through it within 3% of OD28 (a)'s cost.
2. **`fold` over record lists second** (direction 1), in OP9 when the `land` library function is written: the terrain's
   layers as library functions over a `terrain.layers` list, `Parameter` combine, handle values, the weights as a resource
   view. Keep the custom node as the fallback if the generated loop does not meet the 3% rule, and measure both at the
   terrain pose before deleting either.
3. **Not** cross-sample cooperation in programs (C3): it stays in provider passes, which already order before evaluation.
4. **Not** data-dependent shapes (C8 beyond a bound): a bounded `Exact` fold is the most the static-shape normal form allows;
   a region with a wet-mud layer pays the bound everywhere the program runs, so such layers should be overlay sources (OP7)
   instead, which cost only where present.

## 7. Decisions this raises

| ID | Decision | Recommendation |
|---|---|---|
| LS1 | Which direction, in which order | Custom surface nodes first, `fold` in OP9 (§6). |
| LS2 | Custom surface nodes' contract: must they declare coverage and displacement slices, and is a CPU twin required? | Slices optional (absent means none, stated in metadata); CPU twin optional per OD11. |
| LS3 | Handle values: a texture handle as a graph value (in records and node arguments), with the instance layout carrying it | Yes; it serves item 8 (POM), both directions and splat atlases. |
| LS4 | `fold` combines: which are in the first version | `sum`, `Mix(Parameter)`, `argmax`; `Mix(Exact)` only with an explicit `max` of at most the budget's closure count. |
| LS5 | Group-shared cooperation in programs | No: provider passes do it and publish a resource view. |
| LS6 | Terrain in OP9: graph (`fold`) or custom node | Whichever meets the 3% rule at the terrain pose; the graph if both do. |

**Answered 2026-12-12.** LS1: custom surface nodes now (OP7.2, `terrain.surface` the first), `fold` in OP9. LS2: as
recommended (slices and CPU twin optional; absent slices are stated in metadata). LS3: as recommended; the divergence cost
of §4 is restated below. LS4: as recommended (`sum`, `Mix(Parameter)`, `argmax`; `Mix(Exact)` only with an explicit `max`).
LS5: no group-shared cooperation in programs for now; materials that need it are custom nodes, which may share on their own;
the cost of moving the terrain's cooperative weight load out of the program is tracked, with a custom-node terrain kept as the
comparison point. LS6: both are built (the custom-node terrain in OP7.2, the `fold` land function in OP9), measured at the
terrain pose, and the one meeting the 3% rule kept, the graph if both do.

**LS3's cost, restated.** Bindless sampling with per-pixel varying descriptors is already the norm in large mixed-material
batches (every program bin samples its rows' textures through descriptor indices), so handle values add no new kind of
divergence. What they add is incremental: one handle load per fold element (a record read) and the extra samples per pixel a
data-sized list costs. These are measured where handles from data are first used (the `fold` land function).

**LS3's cost, measured (OP9.2, 2026-12-15).** The `record-list` cost case runs `RecordList.cs` with the statistical
profiler on the demo floor (`demo.splats` world tiles of 0-3 records). It compares two materials:
`M_record_list` (two texture handles read from records, plus tint and scale) and `M_record_list_const`, the same graph with
constant handles.
- Per element, the list program opens the list once per read: 7 `MaterialsListOpen` calls, which share their state and
  header rows. It also makes 6 record-row loads, one `uint4` per field, two of them handles, and 2 samples through
  data handles with `NonUniformResourceIndex`. The const program makes 2 role samples and no list loads.
- `EvaluateMaterialGroups`: deferred 0.868 against 0.792 ms (+0.077, +9.7%), stochastic 0.869 against 0.806 ms (+0.063,
  +7.8%).
- `PathTrace`: 1.762 against 1.783 ms (within noise).
- Every other pass is within noise.

The cost is the list's loads and the opens repeated per read (Materials_Cutover.md W104), not divergence: the floor's
handles vary per world tile. `fold` (OP9.3) reads one element's fields once per iteration, so it pays the open once.

**LS6's cost, measured (OP9.4, 2026-12-15).** Both terrain forms run from the terrain module's document
(`terrain_material.mtlx`): `M_terrain` (the custom node) and `M_terrain_land` (a `parameter` fold over `terrain.layers`, the
RVT's surface its default).
- SaveLab's terrain pose, `EvaluateMaterialGroupsPass`, launches alternated: custom 1.226 and 1.231 ms, land 1.804 and
  1.823 ms (+47%). terrain-grass 1.250 against 1.780, terrain-rays 1.234-1.283 against 1.756; the reflection hits' evaluation
  1.49 against 1.59 ms.
- The demo terrain (no RVT: every pixel evaluates its layers, which is what the RVT bake does per texel), stochastic,
  `terrain-examples` cost case: custom 6.588 and 6.522 ms, land 13.711 and 13.718 ms (2.1x). The examples: `M_terrain_land_rules`
  11.893, `M_terrain_custom_rules` 9.136 ms.
- Where it goes: each layer node rebuilds the region's context (no sharing between nodes, D73), the fold merges a slab per
  element through the fit, and the occlusion is a second fold over the same list. Even where the RVT page is resident the
  loop runs, with every element skipped.

The custom node is the one that meets the 3% rule; it stays the default and the graph form stays selectable (Q4).

**Limitations the decisions leave** (kept current as they are found):

- A custom surface node's shape is one Slab closure, with or without a glint (W28); several closures wait for a user.
- A custom surface node has no coverage slice: its program is opaque, and a node returning false leaves a weightless, opaque
  surface.
- `Mix(Exact)` folds pay their `max` everywhere the program runs; data-dependent shapes remain overlay sources.
- No group-shared data in programs (LS5): a fold over per-region weights reads them per pixel, or from a provider pass's
  resource view.
- (OP9.3) A `parameter` fold is a chain of pairwise merges in element order (each at `w_i / W_i`, the default last). The
  fit's merge is not associative, so the result depends on the list's order where parameters differ much; the reference, the
  unrolled expansion and the generated loop make the same chain, so they agree with each other, not with an N-way merge.
- (OP9.3) A `parameter` fold merges in the program at the closure's own crossing (-1), not at the kernel's fit step: a
  parameter fold in a Layer's top merges its media at the closure's own distance, not the layer's thickness. Its host needs the
  fit tables where the surface slice runs (the CLod coverage hosts stub them, and a coverage slice merges nothing).
- (OP9.3) A `parameter` fold's body is one closure: no mix, layer, weight or parameter-dependent structure.
- (OP9.3) Folds do not nest (a body has no fold), and `exact` folds have `max` at most 4.
- (OP9.3) The CPU gradient evaluator reports a fold body's texture samples at element 0's values only (the samples inside a
  loop are one consumer); a sum fold's float result carries the summed gradient.
- (OP9.3) The MaterialX form is a call with `brfold`, `brlist` and `brmax` attributes, not a `br_fold` node: MaterialX has
  no function values, so the body is named by the calling node's definition.
- (OP9.3) The loop's cost against the same material unrolled by hand is in the plan's §17 OP9.3 row (Fold.cs' cost case).
- (OP9.4) A `parameter` fold of layers merges their normals through the fit (pairwise, in world space), not in a tangent or
  derivative space a hand-written blend would use: the `land` terrain's normals differ from the custom node's where layers
  cross (SaveLab's terrain: normals mean_rel 5.0%, lit HDR 4.0%, plan §11.5 OP9.4 "As built"), and an RVT baked from the
  graph carries the difference.
- (OP9.4) Nodes cannot share work: each layer node of a fold rebuilds what its layers have in common (the terrain's region
  lookup and basis), since a `static` cache between node calls read back zeros in some programs (Materials_Cutover.md D73).
- (OP9.4) A host's per-pixel surface adjustments (CLod's normal spread, a Reyes normal blend) apply to each fold element and
  to the default, not to the merged result (close to, not equal to, the custom node's adjustment of the blended surface;
  Materials_Cutover.md W112).
- (LS4) There is no `normalize` combine: normalising over a list is two folds, the first computing what the weights need
  (language reference §3.8, "Pattern"). A list is read twice for it.
- (LS4) `argmax` keeps the first element with the strictly largest key; with no element it gives the default and key 0.
- (LS4) A fold's `default` is passed to the body only when the body reads it: the coverage slice treats a call
  as reading every argument (W110), so the loader drops an unread `default`.
- (LS4) Image-based light keeps a Distribution extension's smooth lobe, so an `argmax` fold's dominant glint reflects the
  environment's sun smooth in raster and sparkling in path tracing; `M_fold_argmax`'s raster against path traced tolerance
  is 0.07, not 0.05 (W136).
- (LS6, OP9.4) The `land` form costs more than the custom node: +47% `EvaluateMaterialGroupsPass` at SaveLab's terrain pose
  and 2.1x on the demo terrain without an RVT (above). The loop runs even where the RVT page is resident, every element
  skipped, and the occlusion is a second fold over the same list. Both forms are kept (Q4), the custom node the default.
- (OP9.4) The form is chosen by an environment variable read once by BasicRenderer (`BR_TERRAIN_FORM`, `custom` or
  `land`), not a renderer setting or a terrain module option (W118).
- (OP9.4) The custom form keeps its own copy of the layer code the land form's nodes factor out, kept in step by hand: built
  on the shared helpers it cost +19% with the same program text (W119).
- (OP9.4) The land form has no terrain or RVT debug views; they are the custom node's (W112).
- (OP9.4) The terrain's overlay source composes the module's evaluation in both forms, so meshes blended into a land-form
  terrain take the custom form's surface (W115).
- (OP9.4) The land form's RVT bake recovers albedo and metallic from the merged slab by luminance; small metallics on dark
  layers are lost (W120). It compiles the land program for one row, terrain set 0 (W113), and its bake variant is compiled
  when a land-form graph is first built, not by the preprocessor (W116). It marks more pages short of a source texture and
  re-renders more of them than the custom form's bake (D75, open).
- (OP9.4) The land form's glint coordinate and footprint come from the world position's gradients through the graph, not
  the custom node's tangent-plane footprint; the glints' filter width differs slightly at grazing angles (W114).
