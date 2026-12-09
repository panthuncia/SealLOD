# The material compiler (front half)

OP2 stage 1 of Materials_Overhaul_Plan.md: plan §4.1 stages 1-5 and the coverage classes of §5.4. The compiler turns a
`MaterialGraph` (Materials_Graph_IR.md) into a shared **program** and a per-material **instance**. It lives in SlabCore
and stays renderer-free. Nothing in the renderer calls it yet. Derivatives, the budget fit, reports (stage 2) and code
generation (OP3) come later.

| File | Contents |
|---|---|
| `SlabCore/include/SlabCore/MaterialProgram.h`, `src/MaterialProgram.cpp` | `Program`, `Instance`, constant layouts and their packing, `InstantiateProgram`, `DescribeProgram` |
| `SlabCore/include/SlabCore/MaterialCompiler.h`, `src/MaterialCompiler.cpp` | `CompileMaterial`, `RebuildInstance`, families, `CheckEquivalence` |
| `SlabCore/tests/MaterialCompilerTests.cpp` | Purpose-built graphs (target `MaterialCompilerTests`) |
| `Plugins/Materials/tests/MaterialCompilerFixtureTests.cpp` | The 26 fixtures and MaterialX's stdlib test suite (targets `MaterialCompilerFixtureTests`, `MaterialCompilerTestSuite`) |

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
   - *static*: surface literals, strings, uniform integers and booleans, kind-static inputs, `constant` address modes;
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
     unless an address mode is `constant` (only then can it be read).
   - *Constant substitution.* A constant node read once, a binding constant and a static constant read by at most one
     weight become literals on their readers. Shared slot constants stay nodes, so one slot serves every reader.
   - *Order.* Nodes are emitted in a depth-first post-order from the outputs (surface, coverage, cutoff, displacement,
     occlusion, blend exports by name). Commutative operands are visited in the order of their structural hashes. The
     order, and with it every index, does not depend on the source graph's order or names.
6. **Emit.** The canonical `MaterialGraph`: slot literals zeroed and binding strings emptied (the template),
   declarations re-created for the canonical nodes, spaces re-inferred. Then slots, roles, layouts, slices, the coverage
   class, the surface shape and the identity.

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
first) and kinds. `recordBytes` = 4n + 16 per Slab + 8 per Fuzz + 32 per registered kind + 4 per extra basis + 16 per
glint. `exceedsRecord` flags more than 4 closures or 3 extra bases: the fit (stage 2) must reduce those. `maySimple`: one
Slab, no glint, F90 not connected.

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
member's slots or roles do not nest in the maximal program's, it keeps its own layout and a note says so. Until OP9's
library functions declare their own optional inputs, the caller supplies the specs.

## 7. The compile-evaluate check

`CheckEquivalence` evaluates the source graph and `InstantiateProgram(program, instance)` in the f64 reference with the
same inputs and compares what a consumer sees: proxy, coverage, cutoff, occlusion, root coverage statistics, displacement,
blend exports, the surface's response (`NormalFormModel::Evaluate` at 16 x 16 direction pairs) and emission. The
tolerance is relative, |a - b| <= t (1 + |b|). With `InstanceValues::Block` the program reads the block's binary32 values.

Results (2026-12-09):

- `MaterialCompilerTests` (10 cases, under 1 s): layouts and their round trip; identity under reorder, rename, value and
  texture-name edits, and its change under a structural edit, a texture-sharing change and an endpoint crossed;
  commutative operands; mask identity (N6); functions called twice; slices' requirement sets; coverage classes on 12
  purpose-built graphs; slot classes; families; the check catching a wrong slot value and a wrong texture.
- `MaterialCompilerFixtureTests` (about 2.5 s): 26 fixtures, 28 materials, **28 distinct programs** (no two fixture
  materials share a structure). Coverage: 26 class 0, 2 class 3 (`M_programmable_coverage` reads `Pworld`, as built;
  `M_usd_preview_surface` reads the `st` stream, see §9). Every material is equivalent at f64 and within 1.2e-7 at
  binary32, rebuilds its own instance, and its canonical graph recompiles to the same program, also with every slot value
  moved. 26 value graphs (outputs as blend exports, on a stand-in closure) are equivalent too.
- `MaterialCompilerTestSuite` (about 1 s): 79 documents, 478 value graphs, 477 compiled and equivalent (294 distinct
  programs), 1 skipped for a load error. Outputs of types a blend export cannot carry (integer, boolean, matrix, string,
  4-vectors: 206) are not compared.

## 8. Decisions

1. **Texture sharing is structure.** Roles merge by file, sampler strings and colour space. Naming two textures alike
   changes the program. Otherwise a role count would vary within one program.
2. **Colour space is part of the role**, not a slot or a view format chosen per instance. One file read raw and as sRGB is
   two roles. Open whether OP3 binds them as two views of one resource.
3. **Sampler strings are bindings,** except `constant` addressing, which is code (the border colour path).
4. **Alpha mode and two-sidedness are static.**
5. **The endpoint rule is narrow:** surface Mix 0/1, Weight 0, value mix 0/1 and literal-selector conditionals, each only
   when a side with a fetch, closure, surface operator, custom node or non-geometric value is dropped. No multiply-by-zero
   or empty-filename endpoints: the reference has no empty-filename rule, so an empty name is an ordinary binding.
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

## 9. Open items

- **Stage 2 starts here:** derivatives (coordinate subgraphs are known from `AnalyzeSlices`; image samples already put
  `gradients` in the requirement set), the budget fit (`SurfaceShape::exceedsRecord` marks what needs it; the canonical
  graph is the input), and reports (`DescribeProgram` is the seed). The plan's program reference counting and bin slot
  reclamation need a program store; none exists yet.
- **Static numerics in the canonical graph.** The IR cannot mark a numeric literal static. A declaration's fallback or a
  fold of uniform values on a non-uniform input comes back as a slot when the canonical graph is recompiled (one program
  in the test suite). One more round reaches a fixed point. An IR flag would remove it if the store ever recompiles
  canonical graphs.
- **USD `st`.** The language reference maps `st` to the UV set the USD importer registers. The test registry has no such
  alias, so the fixture reads a named stream (class 3). With the alias registered as a texcoord provider, the classifier
  should see a UV set; it does not yet look at provider aliases.
- **Class 1 transforms on the CPU.** The preprocessor and the visibility pass need the affine UV transform as data. The
  compiler records that one exists, not its matrix.
- **Layer with an empty base** is not folded (the reference keeps it).
- **Coalescing exactness.** A family member equals its maximal program with neutral inputs only when the neutral values
  are exact identities of the math (white times x). Specs with other neutrals need a check of their own.
- **Value graph outputs** of non-exportable types are not compared.

## 10. Changes to the plan

- §4.1 stage 3: the endpoint rule as in decision 5; slots per occurrence (decision 10); roles per texture view (decisions
  1, 2).
- §4.1 stage 4: identity excludes inlined function versions and unbound names; they are per-material compile
  dependencies (decision 13).
- §5.4: class 1 admits a uniform coverage without a texture, and factors, transforms and cutoffs from any slot class;
  class 2 excludes per-frame and per-instance values.
