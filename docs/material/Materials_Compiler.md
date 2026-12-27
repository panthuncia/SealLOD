# The material compiler (front half)

OP2 of Materials_Overhaul_Plan.md: plan §4.1 stages 1-8 without HLSL emission, the coverage classes of §5.4, and the
budget fit of §6.4. The compiler turns a `MaterialGraph` (Materials_Graph_IR.md) into a shared **program** and a
per-material **instance**. It lives in SlabCore and stays renderer-free. Nothing in the renderer calls it yet. Stage 1
built §1-7; stage 2 added derivatives (§8), the budget fit (§9) and reports (§10). Code generation is OP3.

| File | Contents |
|---|---|
| `SlabCore/include/ORGMaterials/Graph/MaterialProgram.h`, `src/MaterialProgram.cpp` | `Program`, `Instance`, constant layouts and their packing, `InstantiateProgram`, `DescribeProgram`, budget presets |
| `SlabCore/include/ORGMaterials/Graph/MaterialCompiler.h`, `src/MaterialCompiler.cpp` | `CompileMaterial`, `RebuildInstance`, families, `CheckEquivalence` |
| `SlabCore/include/ORGMaterials/Graph/MaterialDerivatives.h`, `src/MaterialDerivatives.cpp` | The derivative plan and the CPU gradient evaluator (§8) |
| `SlabCore/src/MaterialFitCompile.cpp` | `FitProgram`, `FitForm`, `MeasureFitErrors` (§9) |
| `SlabCore/include/ORGMaterials/Graph/detail/MaterialReport.h`, `src/MaterialReport.cpp` | The report as text and JSON (§10) |
| `SlabCore/tests/MaterialCompilerTests.cpp` | Purpose-built graphs (target `MaterialCompilerTests`) |
| `SlabCore/tests/MaterialDerivativeTests.cpp` | Hand rules and the evaluator against finite differences (target `MaterialDerivativeTests`) |
| `SlabCore/tests/MaterialFitCompileTests.cpp` | Fits per preset, the kind-pair error table, last resorts, overlays, the report (target `MaterialFitCompileTests`) |
| `Plugins/Materials/tests/MaterialCompilerFixtureTests.cpp` | The 27 fixtures and MaterialX's stdlib test suite (targets `MaterialCompilerFixtureTests`, `MaterialCompilerTestSuite`) |
| `Plugins/Materials/tools/MaterialsCompileReport.cpp` | Loads `.mtlx` documents, compiles, prints reports (§10) |

## 1. Use

```cpp
CompileResult r = CompileMaterial(graph, registry, options);   // r.program (shared), r.instance, r.diagnostics
std::optional<Instance> i = RebuildInstance(*r.program, edited, registry);  // a value or texture edit; nullopt if the program changed
MaterialGraph g = InstantiateProgram(*r.program, r.instance);  // the program with its instance data, as a graph
EquivalenceReport e = CheckEquivalence(graph, *r.program, r.instance, registry, inputs);
```

A graph with validation errors does not compile (`program` is null). Link errors (a required value, an unresolved custom
node) still compile; `proxy` says the material renders as its proxy.

## 2. Stages

1. **Validate and link.** `ValidateGraph`, then `Link` against the provider registry. The link decides which declarations
   are bound, deferred (geometry streams) or missing, per slice.
2. **Expand.** The root body is copied into a work graph, and every `Call` is inlined with its arguments in place of its
   `Parameter` nodes. `dot` nodes pass through. A declaration that no provider binds in any slice that reads it, with the
   `Default` policy and no marker, becomes its default (its `default` input, else the declaration's fallback). Marker,
   required and stage-mixed declarations stay as external nodes.
3. **Classify literals** (language reference §1.1). Every unconnected input is one of:
   - *static*: surface literals, strings, uniform integers and booleans, kind-static inputs, `constant` address modes,
     numeric literals the input graph marks static (`MaterialGraph::staticLiterals`, below), and every literal inside a
     function body (decision 15);
   - *binding*: filenames, texture handles, the sampler strings `uaddressmode`, `vaddressmode` (unless `constant`) and
     `filtertype`;
   - *slot*: every other number (floats, vectors, colours, matrices, non-uniform integers and booleans).

   Uniform inputs that a constant node feeds take the constant's literal, so they stay static.
4. **Simplify.** In topological order:
   - *Empty operands.* A Mix of two empty sides, a Weight of an empty input and a Layer with an empty top become their
     remaining operand (the reference lowers them the same way).
   - *Endpoints* (the census's narrow rule). A surface Mix whose weight is exactly 0 or 1 drops the other side. A Weight
     of exactly 0 is the empty surface. A value `mix` at exactly 0 or 1, and `ifgreater`, `ifgreatereq`, `ifequal` with
     literal selectors, drop a side only when it is costly: a texture, a closure, a surface operator, a custom node or a
     non-geometric external value, or anything reading one. Otherwise the weight stays a slot.
   - *Constant folding.* A primitive whose inputs are all static is evaluated with `EvaluateValueNode` and becomes a
     constant. Transforms, `dot` and multi-output nodes are not folded.
   - Endpoints and folds are disabled where they would change what the reference computes: surface operands under a
     `Parameter`-mode Mix (the reference blends those top-down), and value nodes a surface weight reads directly (their
     identity is a mask's identity, item 6 below).
5. **Canonicalise.**
   - *Pins.* A node a surface weight (`mix`, `weight`, `thickness`) reads directly keeps its own identity: it carries a
     unique token into its key and never merges. The reference gives each such port its own identity (N6: one mask read by
     two weights is one value; two equal masks are two).
   - *Common subexpressions* in post-order, keyed by class, definition, colour space, branch flag, inputs (connections by
     representative, static literals by value, slots and bindings by source token) and, for external nodes, the whole
     declaration and its binding. Commutative primitives (`add`, `multiply`, `min`, `max`, `dotproduct`, `and`, `or`
     with operands of one type) sort their operand keys. Impure custom nodes never merge. An image's `default` is ignored
     unless an address mode is `constant` or its file is a handle from data, which may be empty (only then can it be read).
   - *Constant substitution.* A constant node read once, a binding constant and a static constant read by at most one
     weight become literals on their readers. Shared slot constants stay nodes, so one slot serves every reader.
   - *Order.* Nodes are emitted in a depth-first post-order from the outputs (surface, coverage, cutoff, displacement,
     occlusion, blend exports by name). Commutative operands are visited in the order of their structural hashes. The
     order, and with it every index, does not depend on the source graph's order or names.
6. **Emit.** The canonical `MaterialGraph`: slot literals zeroed and binding strings emptied (the template),
   declarations re-created for the canonical nodes, spaces re-inferred. Every numeric static literal is listed in
   `staticLiterals`, so a recompile of the canonical graph keeps it static (a declaration's fallback, a fold of uniform
   values on a non-uniform input). Then slots, roles, layouts, slices (`surface`, `surfacelite`, `coverage`,
   `displacement`, `occlusion`), the coverage class, the surface shape, the derivative plan (§8) and the identity.
7. **Fit** (§9). The surface as a normal-form shape, a plan per budget preset, SurfaceLite's plan and the overlay plans.
   With `CompileOptions::tables`, each fit's error at the instance.

## 3. Program and instance

**Slots.** One slot per source literal occurrence (a slot constant read by several nodes is one slot). Slots are listed in
the canonical order of their first reader. There is no merging of slots by value: equal values in two places stay two
slots, so a value edit never changes the layout.

**Slot classes** (findings item 5). Material constants live in the instance's block. A bound provider with
`SlotClass::PerFrameDynamic` (`material.*`) or `PerInstance` (`instance.*`) gets a slot in that class's layout, by
declaration name. `time` and `frame` are per-frame but time-dependent; they are not slots.

**Constant layout** (`PackConstantLayout`, `kConstantLayoutVersion` 1). A slot of n 32-bit words (n <= 4; integers and
booleans are one word) takes n consecutive words inside one 16-byte row, at the first place in slot order where it fits.
A matrix takes whole rows, one float4 per matrix row, appended. Blocks are a whole number of rows. Floats are binary32,
integers int32, booleans 0 or 1. `Instance::values` keeps the f64 values; `Instance::block` the bytes.

**Binding roles.** A role is a texture view: file, the three sampler strings and the image node's colour space. Image nodes
that agree on all five share a role, so the pattern of sharing is structure. A filename read anywhere else (a custom node)
is a role of its own. `Instance::bindings` holds one `RoleBinding` per role.

**Slices** (plan §3.6). `surface`, `coverage`, `displacement`, `occlusion` and one per blend export. Each lists its nodes,
texture samples, slots, roles, dynamic values and its own `RequirementSet`: the bound providers' requirements, deferred
streams, custom nodes' requirements, and `gradients` for image samples, `splitlr`/`splittb` and custom nodes that take
derivatives. The coverage slice is the coverage output's cone, or the weights of the surface tree when coverage is not
connected (`AnalyzeSlices`).

**Surface shape** (Materials_Storage_Layout.md §7). Closure instances (a closure reached twice counts twice), covers
(closures inside a Layer's top), layers, mixes, field surfaces, glints, extra bases (distinct closure normals beyond the
first) and kinds. `recordBytes` = 4n + 16 per Slab + 8 per Fuzz + 16 + 8, 16 or 32 per registered kind + 4 per extra basis + 16 per
glint. `exceedsRecord` flags more than 4 closures or 3 extra bases: the fit (stage 2) must reduce those. `maySimple`: one
Slab, no glint, F90 not connected. A custom surface node (OP7.2) counts its declared closures and glints
(`customSurfaces` counts the nodes), adds its own normal, and is never `maySimple` (its F90 is its own); see
Materials_Codegen.md, "Custom surface nodes".

## 4. Identity

`ProgramHash` is 64 bits. It covers:

- the compiler, constant-layout and record-layout versions;
- every canonical node: class, definition name and version (kinds: node, version and kind id; custom nodes: name,
  version, HLSL file and function, purity, derivative rule, requirements and the bound custom provider), colour space,
  branch flag, output types;
- every input: a connection by canonical index, a slot by slot index and type, a binding by role index, a static literal
  by value;
- every external node's declaration and its link binding (states per slice, marker, provider name, version, slot class);
- roles, outputs (ports, alpha mode, two-sidedness, blend export names), bound provider versions;
- the layouts' offsets and types, roles' family numbering, and the family id and present mask.

It does not cover values, texture names and sampler strings, node names, declaration order, or how the source got there.
Two things the compile depends on are not identity, because the canonical structure already holds what they produce. They
are in `CompileResult`: `unboundNames` (a registration under one of these must recompile the material, which may reach
another program) and `functions` (the inlined functions, name@version).

## 5. Coverage classes (plan §5.4)

| Class | Rule |
|---|---|
| 0 opaque | Alpha mode opaque; or the surface is structurally full (closures, Mixes of full sides, Layers over a full base, Weights of exactly 1 or more); or the coverage is the constant 1 |
| 1 canonical | The cutoff is uniform, and coverage is `uniform * ... * channel(image(uv))` with a constant channel index, non-constant addressing and an affine function of one UV set as coordinate; or coverage is uniform (no texture). The factor, the transform and the cutoff may read slots of any class |
| 2 bakeable | Everything the coverage slice reads is UV-space: textures, UV sets, material constants, noise of UV. The preprocessor can bake a mask |
| 3 programmable | Anything else: positions, normals, vertex colour, time, named streams, per-frame or per-instance values in a non-class-1 shape |

Uniform means static, a material constant, or a per-frame or per-instance value. Class 2 excludes the dynamic values,
because a bake cannot follow them. A root `Weight(full, w)` without a coverage output classifies `w`. `CoverageInfo`
records the role, channel, UV set, whether the UV is transformed, whether a factor multiplies, the slot classes read, and
for classes 2 and 3 the reason.

## 6. Families (Materials_Fit.md §9)

`CompileOptions::families` lists `FamilySpec`s: a library function, its version and its optional inputs with neutral
values (a filename's neutral is usually "" and samples a neutral texel, white by default). A graph whose root body calls
the function exactly once is in the family. An optional argument equal to its neutral value is *absent*: it becomes
static, an absent texture's samples become the neutral texel, and the program specialises (`presentMask`).

The compiler also builds the family's *maximal* program (absent arguments as placeholders: slots or roles that the
endpoint rule never reads as exact). The family id hashes the function, version and the maximal program's structure. A
member's material-constant slots take the maximal program's offsets (matched by source token), its roles the maximal
numbering (`familyRole`), and `Instance::familyBlock`/`familyBindings` hold the instance in the maximal layout with absent
inputs neutral, for running on any coalesced parent. A member with every input present is the maximal program. If a
member's slots or roles do not nest in the maximal program's, it keeps its own layout and a note says so. A placeholder
texture has the same structure as a bound one, so every member builds the same maximal program; the maximal program's
`presentMask` lists the optional inputs the function has, not every input the spec names. Until OP9's
library functions declare their own optional inputs, the caller supplies the specs.

## 7. The compile-evaluate check

`CheckEquivalence` evaluates the source graph and `InstantiateProgram(program, instance)` in the f64 reference with the
same inputs and compares what a consumer sees: proxy, coverage, cutoff, occlusion, root coverage statistics, displacement,
blend exports, the surface's response (`NormalFormModel::Evaluate` at 16 x 16 direction pairs) and emission. The
tolerance is relative, |a - b| <= t (1 + |b|). With `InstanceValues::Block` the program reads the block's binary32 values.

Results (2026-12-09, after stage 2):

- `MaterialCompilerTests` (11 cases, under 1 s): layouts and their round trip; identity under reorder, rename, value and
  texture-name edits, and its change under a structural edit, a texture-sharing change and an endpoint crossed;
  commutative operands; mask identity (N6); functions called twice; function-body literals static; slices' requirement sets; coverage classes on 12
  purpose-built graphs; slot classes; families; the check catching a wrong slot value and a wrong texture.
- `MaterialCompilerFixtureTests` (about 3.5 s): 27 fixtures, 29 materials, **29 distinct programs** (no two fixture
  materials share a structure). Coverage: 27 class 0, 1 class 2 (`M_usd_preview_surface`: with `st` registered as an
  alias of UV set 0 its coverage is UV-space, but not one channel times a factor), 1 class 3 (`M_programmable_coverage`
  reads `Pworld`, as built). Every material is equivalent at f64 and within 1.2e-7 at binary32, rebuilds its own
  instance, and its canonical graph recompiles to the same program, also with every slot value moved; **no program
  respecialises** on the recompile (the test requires 0). Every material is fitted at every preset and SurfaceLite within
  budget, with coverage and U kept; the test prints record bytes and the albedo error per preset. 26 value graphs (outputs
  as blend exports, on a stand-in closure) are equivalent too.
- `MaterialCompilerTestSuite` (about 1 s): 79 documents, 478 value graphs, 477 compiled and equivalent (294 distinct
  programs), 1 skipped for a load error. Outputs of types a blend export cannot carry (integer, boolean, matrix, string,
  4-vectors: 206) are not compared. No program respecialises.
- `MaterialDerivativeTests` (under 1 s) and `MaterialFitCompileTests` (about 1.5 s): §8 and §9.

## 8. Derivatives (plan §4.1 stage 6; language reference §3)

`AnalyzeDerivatives(graph)` makes the plan the HLSL backend emits; `Program::derivatives` holds it for the canonical graph.

- **Rules per node** (`GradientRule`): `Zero` (literals, piecewise-constant nodes such as `floor`, `ceil`, `round`,
  `sign` and the logic nodes, integer and boolean outputs), `Analytic` (a hand rule, `PrimitiveTangent`), `Finite`
  (three-point evaluation), `Seed` (an external value: host-fetched gradients), `None` (texture samples, custom nodes with
  rule none), `Passthrough` and `Provided` (custom nodes' stated rules).
- **Hand rules** cover 323 definitions: the arithmetic and unary math nodes, `min`, `max`, `clamp`, `smoothstep`,
  `remap`, `mix`, `invert`, the vector nodes (`dotproduct`, `crossproduct`, `magnitude`, `normalize`), `combine*`,
  `extract`, `convert`, the conditionals (the selected side's gradient), `transpose`, `transformmatrix`,
  `transformpoint`, `transformvector`, and the compositing nodes (`plus` ... `outside`). Everything else with a float
  output is `Finite`: the noise family, `rotate2d`, `rotate3d`, `transformnormal` (it normalises), `determinant`,
  `invertmatrix`.
- **Consumers** (`GradientConsumer`): a texture's `texcoord` (`Sample`), `splitlr` and `splittb`'s `texcoord`
  (`Split`), a custom node's passthrough or provided inputs (`Custom`), and `heighttonormal`'s `in`
  (`HeightToNormal`: three-point evaluation of the whole input subgraph, samples included; counted in
  `threePointSubgraphs`, not propagated as duals).
- **Duals.** A node carries a dual (value plus d/dX, d/dY) when it lies in a consumer's backward cone *and* a seed
  reaches it through gradient-passing inputs. A sample's result, a selection's condition (`value1`, `value2`) and a
  node that reads only sample results and literals carry none. `seeds` lists the external declarations whose gradient
  is read.
- **Impure custom nodes.** An impure node without a stated rule (or with rule `finite`) whose gradient is read is an
  `ImpureCoordinate` error. Validation reports it too; the plan's diagnostic is appended to the compile's, and the
  material compiles as its proxy.

`EvaluateGradients` is the CPU evaluator: values from the f64 reference, gradients forward over the plan. Seeds come from
`GradientInputs::seeds` by declaration name, only when the declaration is bound and the sample has its value; otherwise
an external takes its `default` port's gradient. Three-point nodes use `f(x + dx) - f(x)` per direction; custom nodes
use CPU twins from `GradientInputs`.

`MaterialDerivativeTests` checks:

- every hand-rule definition against central differences at 16 random points (floats in [0.2, 0.9], random index and
  space strings). A point where differences at h and h/2 disagree is a kink and is skipped. 5164 points compared, 4
  skipped; the worst relative error is 2.6e-7;
- a chain (`sin`, `divide`, `dotproduct`, `normalize`) against central differences of the seeds, to 1e-6;
- a dependent read: the second sample's coordinate has exactly the UV's gradient;
- `ifgreater` with and without the branch flag, on both sides of the condition;
- three-point nodes (`rotate2d`, `noise2d`) against the explicit secant, to 1e-12;
- `splitlr` and `heighttonormal` consumers;
- custom nodes: impure without a rule fails to compile; `none`, `passthrough`, `provided` and pure `finite` give the
  expected gradients.

## 9. The budget fit (plan §4.1 stage 7, §6.4)

`FitProgram` runs at the end of `CompileMaterial`.

1. **The shape.** `FitForm` instantiates the program, evaluates the reference at a sample (`CompileOptions::fitInputs`;
   default: geometric defaults and every texel 0.5), lowers the surface and flattens it with `FlattenStructure`, which
   keeps zero weights. Each closure is traced back to its canonical node: surface nodes are renamed `c<id>` before
   evaluation, and the lowered slab's source label names it. The reference's stand-in for the empty surface is pruned
   (`PruneClosures`, normal form N3). Two annotations feed the record size: `basis` (closures that read one normal port,
   or one literal normal, share a basis; a field surface and a merge of different normals have their own) and `variant` (a glint).
2. **Plans.** `PlanFit(shape, budget)` per preset in `CompileOptions::budgets` (OD5 by default: `high` 4/2/96 B,
   `medium` 2/1/96 B and a cost cap, `low` 1/0/36 B), and SurfaceLite at `kSurfaceLiteBudget` (1/0/36 B: one closure, no cover). The
   plans read only the shape, so a weight edit gives the same plans (tested).
3. **Record bytes** are storage layout 7's (`FitRecordBytes`): 4n + 16 per Slab + 8 per Fuzz + 16 + 8, 16 or 32 per registered kind +
   4 per extra basis + 16 per variant. One Slab without a variant is the simple pixel (0 B). `ProgramFit::recordBytes`
   counts a fitted single Slab as 20 B (a merge makes F90 free), and an unfitted one as 0 B only when `maySimple`.
   It is an estimate, which picks the plans and the tier: the record a bin gets is `GeneratedProgram::recordBytes`, the same count over
   the surface the generator emits, so what the kernel writes always fits (a field surface over a layered default, for one, has more
   closures there than in `FitForm`'s shape).
4. **Last resorts.** `FitOpKind::DropVariant` (cost 4) and `FitOpKind::ToSlab` of a registered kind (cost 5) are
   candidates only while the record is over its byte cap and nothing else reduces anything. Tested: a glinting slab
   (36 B) under a 24 B cap drops the variant; a registered kind (36 B) under 24 B becomes a Slab.
5. **Overlays** (OD19). For each `CompileOptions::overlays` source shape and each preset, `PlanOverlayFit`. The plan
   reports `endpointExact`.
6. **Errors.** With `CompileOptions::tables`, `MeasureFitErrors` applies each plan at the instance and compares with the
   unfitted form: directional albedo at mu = 1, 0.8, 0.5, 0.25, 0.1 (grid 32), the largest absolute difference and the
   largest gain over channels, plus root coverage and the occupied transmittance U at normal incidence. The unfitted
   form is the reference because it equals the enumerated-path reference to 1e-12 except a covered lobe over a random
   context (Materials_Normal_Form.md).

Presets and overlay shapes enter program identity (`FinalHash`). The plans do not: they follow from the structure.

Kind-pair table (`MaterialFitCompileTests`; `Mix` at w 0.4, `Layer` with thickness 1e-3; a pair fits high and medium
exactly, so these are the `low` and SurfaceLite errors, max |albedo - reference|):

| Pair | Mix | Layer a over b | Layer b over a |
|---|---|---|---|
| dielectric, dielectric | 0.000 | 0.000 | |
| dielectric, metal | 0.014 | 0.000 | 0.000 |
| dielectric, coat | 0.153 | 0.000 | 0.332 |
| dielectric, fuzz | 0.136 | 0.000 | 0.132 |
| metal, metal | 0.000 | 0.000 | |
| metal, coat | 0.092 | 0.000 | 0.186 |
| metal, fuzz | 0.091 | 0.000 | 0.173 |
| coat, coat | 0.000 | 0.100 | |
| coat, fuzz | 0.401 | 0.487 | 0.411 |
| fuzz, fuzz | 0.000 | 0.332 | |

An opaque top hides its base, so folding it is exact. The large errors are grazing directions: the leaf rules match
albedo at normal incidence and on average, not per direction. The magnitudes agree with SlabFitTests' own table. A
four-closure, three-cover graph errs 0.095 at high, 0.090 at medium and 0.325 at low. Coverage and U are kept to 1e-9
in every case.

Fixtures (record bytes and albedo error at high / medium / low): `M_over_budget` 72 B 0.021 / 32 B 0.145 / 20 B 0.230;
`M_layer_over_mix` 52 B exact / 40 B 0.344 / 20 B 0.376; `M_open_pbr_surface` 56 B exact / 36 B 0.083 / 20 B 0.155;
`M_standard_surface` 52 B exact / 32 B 0.158 / 20 B 0.190; `M_gltf_pbr` 56 B exact / 36 B 0.070 / 20 B 0.070.
Single-closure fixtures need no fit.

## 10. Reports (plan §4.1 stage 8's metadata)

`ProgramReportText(program, result)` and `ProgramReportJson(program, result)` build one tree and render it as indented
text or JSON. Sections: program (hash, versions), structure (canonical nodes by class, samples, custom nodes, compile
statistics), outputs, slices (requirement mask and names, streams, providers, nodes, samples, slots, roles, dynamic
values), layouts per slot class, roles, coverage class and reason, surface shape, derivatives (consumers, dual nodes by
rule, three-point nodes, seeds), the fit per preset and SurfaceLite (budget, plan and ops, counts before and after,
record bytes, error), overlay plans with `endpointExact`, the family, and the diagnostics' counts.

`MaterialsCompileReport` (Plugins/Materials/tools) prints them:

```
MaterialsCompileReport --mtlx-libraries <MaterialX>/libraries --orgmlib <orgmlib> [--json] [--material <name>]
                       [--host name=value]... <document.mtlx>...
```

It compiles with the host providers and the baked slab tables. `MaterialsCompileReportSmoke` runs it on
`over_budget.mtlx` with `--json`.

## 11. Decisions

1. **Texture sharing is structure.** Roles merge by file, sampler strings and colour space. Naming two textures alike
   changes the program. Otherwise a role count would vary within one program.
2. **Colour space is part of the role**, not a slot or a view format chosen per instance. One file read raw and as sRGB is
   two roles. Open whether OP3 binds them as two views of one resource.
3. **Sampler strings are bindings,** except `constant` addressing, which is code (the border colour path).
4. **Alpha mode and two-sidedness are static.**
5. **The endpoint rule is narrow:** surface Mix 0/1, Weight 0, value mix 0/1 and literal-selector conditionals, each only
   when a side with a fetch, closure, surface operator, custom node or non-geometric value is dropped; and a closure's
   emission of 0 (a literal, a product with 0, or a mix or sum of zeros). No other multiply-by-zero, and no
   empty-filename endpoint: the reference has no empty-filename rule, so an empty name is an ordinary binding.
6. **Mask identity wins over merging.** Weight-read nodes are pinned; endpoints and folds that would merge them are
   skipped. This keeps compile-evaluate exact under N6.
7. **Endpoints do not mark shared literals static.** The endpoint node is removed, so the structure records the endpoint.
   A constant behind it stays a slot for its other readers. This keeps the canonical graph a fixed point.
8. **Unbound `Default` declarations compile to their default;** marker, required and stage-mixed ones stay.
9. **Time-dependent values are not uniform** (class 3); per-frame and per-instance values are uniform for class 1 and not
   bakeable for class 2.
10. **Slots are per occurrence,** never merged by value.
11. **`RebuildInstance` recompiles** and compares hashes. It is the only safe edit path: an edit can cross an endpoint.
12. **Families are explicit** (a `FamilySpec`), with absent arguments static and the layout from the maximal program.
13. **Unbound names and inlined function versions are not identity** (§4).
14. **A 64-bit hash.** Collisions are not handled. The program store (OP3) can compare canonical graphs on a hit.
15. **Function-body literals are static** (OP5 stage 2b). A literal inside a function body, a node input or a nested
    call's argument, is part of the function's definition: no instance can change it. Only the root's literals and the
    root call's arguments are slots. So a library function's defaults (`orgm_slab`'s `f90` of 1 in `orgm_openpbr_surface`)
    fold and decide structure: the slab stays `maySimple`, and a program bin reserves no records for it. Before, they were
    material constants, zeroed in the canonical graph, and every content program reserved a record per pixel. Their
    values now enter the hash, as every static literal's does.
15. **Duals need a seed.** A node in a consumer's cone that no seed reaches carries no dual. This keeps the plan the set of
    nodes whose gradient can be nonzero.
16. **Three-point evaluation is a forward difference** with the gradient as the step (language reference §3.4), so it is
    first order: within O(|dx|^2) of the true gradient, exactly the secant.
17. **Fit errors are measured against the unfitted normal form,** not the enumerated paths, at one sample. The enumerated
    reference is SlabFitTests' job; the form equals it to 1e-12 bar one documented case.
18. **The fit's shape comes from the reference at one sample.** Exact mixes keep both sides at weight 0, so the shape does
    not depend on values. A parameter-mode mix of like structures is one closure, as at run time.
19. **Budget presets and overlay shapes are identity;** plans are not (they follow from the structure).
20. **Static numerics are marked in the IR** (`MaterialGraph::staticLiterals`) instead of re-derived, so a canonical graph
    is a fixed point on the first recompile.
21. **A texcoord alias is a UV set.** A bound host `vector2` provider that requires a texcoord and has no slot class
    (USD's `st`) counts as UV set N for its stream `uvN`, or set 0 with no stream. The host registers the alias.

## 12. Open items

- **OP3 starts here:** HLSL emission from the canonical graph, the derivative plan (`Program::derivatives`: emit duals for
  `dual` nodes, SampleGrad at `Sample` consumers, three-point calls for `Finite` nodes and `HeightToNormal`) and the fit
  plans (`Program::fits`, `surfaceLite`, `overlayFits`). The plan's program reference counting and bin slot reclamation
  need a program store; none exists yet.
- **SurfaceShape over-counts parameter-mode mixes.** Stage 1's `SurfaceShape` counts both sides (e.g. 2 closures, 40 B);
  the fit's shape sees one closure (20 B). The fit's numbers are the right ones. Not fixed: deciding "like structures"
  at compile time needs the reference's blend rule.
- **The fit needs the reference to lower the surface.** A surface that does not lower (a validation error in the
  lowered graph) has no plans, with a warning. None of the fixtures or tests hits it.
- **Per-closure normals and the glint lattice** are shape annotations only (`basis`, `variant`); the fit's merges do not
  apply `MergeNormals` or `MergeGlint` to values yet (SlabFit's note).
- **Hand rules are not exposed for custom HLSL.** A `provided` custom node's gradient twin is the test's; OP3 decides the
  HLSL signature.
- **The USD importer** must register `st` (and other aliases) as texcoord providers; the fixture test does it by hand.
- **Class 1 transforms on the CPU.** The preprocessor and the visibility pass need the affine UV transform as data. The
  compiler records that one exists, not its matrix.
- **Layer with an empty base** is not folded (the reference keeps it).
- **Coalescing exactness.** A family member equals its maximal program with neutral inputs only when the neutral values
  are exact identities of the math (white times x). Specs with other neutrals need a check of their own.
- **Value graph outputs** of non-exportable types are not compared.

## 13. Changes to the plan

- §4.1 stage 3: the endpoint rule as in decision 5; slots per occurrence (decision 10); roles per texture view (decisions
  1, 2).
- §4.1 stage 4: identity excludes inlined function versions and unbound names; they are per-material compile
  dependencies (decision 13).
- §5.4: class 1 admits a uniform coverage without a texture, and factors, transforms and cutoffs from any slot class;
  class 2 excludes per-frame and per-instance values.
- §4.1 stage 6: duals are the intersection of the consumers' backward cones and the seeds' forward cones (decision 15).
- §4.1 stage 7, §6.4: the record size is storage layout 7's (`FitRecordBytes`), with DropVariant and ToSlab as the byte
  cap's last resorts; SurfaceLite is the 1/0/36 B fit; presets and overlay shapes enter identity, plans do not (decision
  19); errors are against the unfitted normal form (decision 17).
- §4.1 stage 8: the report is text and JSON from one tree; `MaterialsCompileReport` is the tool. The compiler version is
  2.
