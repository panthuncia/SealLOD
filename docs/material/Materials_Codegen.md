# Material code generation (the HLSL backend)

OP3 stage 2 of Materials_Overhaul_Plan.md: plan §4.1 stage 8 (Emit), §4.2 (generated sources), §5.1 (the kernel skeleton),
§5.2 (instance data) and Gate T2. A compiled `Program` (Materials_Compiler.md) becomes one HLSL file with one function per
slice. The module writes that file once under its content key. Instance data is packed on the CPU. A WARP test runs every
fixture's generated code against the f64 reference. Nothing in the renderer calls any of this yet; OP4 wires it in (§9).

| File | Contents |
|---|---|
| `SlabCore/include/ORGMaterials/Graph/MaterialHlsl.h`, `src/MaterialHlsl.cpp` | `GenerateProgramHlsl`, `GeneratedProgram`, the content key (§2-3) |
| `SlabCore/src/MaterialHlslGen.h` and `MaterialHlslProgram.cpp`, `MaterialHlslValues.cpp`, `MaterialHlslExternals.cpp`, `MaterialHlslDerivatives.cpp`, `MaterialHlslClosures.cpp`, `MaterialHlslTree.cpp` | The generator's internals (`Gen`, `Fn`) by concern: the program file, value nodes and lazy conditionals, images/externals/lists/custom nodes, gradients, closures/folds/runtime gates, the surface tree |
| `SlabCore/include/ORGMaterials/Graph/MaterialRuntimeGates.h` | `kMaxRuntimeGates`, the runtime gate limit a host's bin keys check |
| `shaders/include/materialProgram.hlsli` | What generated files build on: instance row, `MaterialsClosure`, numeric rules, the host interface (§6) |
| `shaders/include/materialKernel.hlsli` | The kernel: fetch, values; the fitted kernel (form, compose, emission fold, fit) behind `MATERIALS_KERNEL_FIT` (§6; Materials_Surface_Gpu.md §7) |
| `include/ORGMaterials/MaterialProgramSources.h`, `src/MaterialProgramSources.cpp` | Writes `MaterialsPrograms/p_<key>.hlsli` once (§4) |
| `include/ORGMaterials/MaterialInstanceData.h`, `src/MaterialInstanceData.cpp` | Rows, constant pool, binding spans (§5) |
| `BasicRenderer/tests/MaterialsCodegenGpuTests.cpp` | Gate T2 (§7); targets `MaterialsCodegenGpuTests`, `MaterialsCodegenTestSuiteGpuTests` |
| `BasicRenderer/tests/data/materials_codegen_test.hlsl`, `tests/data/MaterialsCodegen/` | The test kernel, the test host, custom-node stand-ins |

Paths without a prefix are under `Plugins/Materials/`.

## 1. Use

```cpp
CompileResult r = CompileMaterial(graph, registry, options);
GeneratedProgram g = GenerateProgramHlsl(*r.program, registry);           // g.ok, g.source, g.includePath, g.ns, metadata
org::materials::MaterialProgramSources sources(root);                          // root: an include root the host registers
sources.Ensure(g);                                                        // writes root/MaterialsPrograms/p_<key>.hlsli once
org::materials::MaterialInstancePool pool;
pool.Add(programSlot, *r.program, r.instance, g, meshStreams, resolveTexture);
```

A consumer shader defines `MATERIALS_PROGRAM_HOST_FILE` as its program host's include path (BasicRenderer's
`MaterialsHost/materials_program_host.hlsli`, or a contributor's own), includes `materialProgram.hlsli` (which includes that
host; without the define it stops with an `#error`, OD25), then `g.includePath`, then defines `MATERIAL_PROGRAM` as `g.ns` and
includes `materialKernel.hlsli`.

## 2. Identity

- **Key (CT2, generator 22).** `ProgramSourceKey(text)` hashes the generated file's text, with a placeholder
  (`@MATERIALS_PROGRAM_KEY@`) where the key goes; the generator then puts the key in. The file is `p_<key>.hlsli`; its
  namespace is `mp_<key>`; its include guard is `MATERIALS_PROGRAM_<key>`. The text's first line names the program hash
  (`ProgramHash`: canonical graph, layouts, link), so two programs never share a key, and names no generator version.
  The hash writes definitions by name (`ND_orgm_slab`), and canonical order ranks nodes by hashes of those names. So renaming a
  library definition moves every program hash, and with it every text key, although the generator and the rest of the text do
  not change; now and then it also swaps two commutative operands or renumbers constants (AP1, D213).
- **Determinism.** The output is a pure function of the program, the options (`HlslOptions`) and the generator. There are
  no timestamps, no pointer order and no unordered containers in the output. The T2 test generates every program twice
  and compares the bytes; `text-keyed programs` (MaterialCompilerTests) checks that the key hashes the text alone.
- **Version.** Bump `kHlslGeneratorVersion` whenever the same program would produce different text. It is not in the text
  or the key: it keys the program-set archive (`ProgramSetIdentity`), so a bump regenerates every archived program from its
  graph, and only the programs whose text changed get new files. The rest keep their names, so the shader store's compiles
  of them stay valid and a preprocess compiles nothing for them. Files of generators 1 to 21 were named by program hash and
  version (`ProgramSourceGeneratorVersion` reads their header); `ProgramSourceStore::Retired` retires them all.
- **Pruning (CT7).** A text-keyed file may be any generator's, so its age by version cannot be judged. The offline compile
  (`UpdateWarmCache`, Materials `ProgramWarmCache.h`) deletes the `p_`, `d_` and `c_` files that nothing names: not the
  archive (its programs, its cases and the dispatches over them), a usage file, the running process, nor a dispatch that stays.
  A file whose generated or archived copy a process wanted less than 24 hours ago (`kProgramPruneMinAge`) stays: finding a
  file already written marks it used (its write time, `MarkProgramFileUsed`), and `RestoreArchived` keeps the archive's
  time. If the archive or a usage file cannot be read, only retired files go.

## 3. The generated file

**Header.**
- Constants: `kRequirements{Surface,Coverage,Displacement,Occlusion}` and their union, `kInputCount`, `kMatrixCount`,
  `kSampleCount`, `kStreamCount`, `kRoleCount`, `kConstantBlockSize`, `kClosureCount`, `kSplitCount`, `kMergeCount`,
  `kBlendCount`, `kAlphaMode`, `kTwoSided`, `kCoverageClass`, `kDisplacementComponents`, `kMaxPath`.
- Arrays: `kClosureKinds`, `kClosurePathLength`, `kClosurePaths` (`split << 1 | side`, root first) and `kSplitKinds`.
- The fit (generator 2, Materials_Surface_Gpu.md §4): `kMergeTargets`; `kFitPresetCount`, `kFitPlanCount`,
  and each preset's plan, then SurfaceLite's, resolved against the program's shape (generator 27, D266; `SlabFit.h`
  `ResolveFitPlan`): `kFitStepStart` and `kFitSteps` (merges and folds on fixed closure ids), `kFitNodes` and `kFitRoots` (the tree the
  plan leaves). `kFitMaxSteps` is the longest plan, a scalar the kernel tests so a program with none compiles no fit step. Before the namespace, the macros
  `mp_<key>_FORM_CLOSURES` and `_FORM_SINKS` size the kernel's form; a program with a fold defines them before its includes
  (generator 23), since `materialFold.hlsli` includes the surface files ahead of the kernel and sizes the form by them. (The overlay plans, `kOverlayPlan*`, went in OP7.6, generator 12.)
  `mp_<key>_FORM_SINGLE_COVER 1` is there when the form has four or more closures of which one lies in a Layer's top, and no overlay
  plans (generator 29): the record's encoder then compiles the closed form of the layer scales alone (Materials_Storage_Layout.md section 5.7).
  `mp_<key>_FORM_FIRST_COVER 1` is there when the form has three closures, no sinks and no overlay plans, and no closure but the first
  can cover another (generator 32): the record's encoder then leaves out the shape where one closure covers one of two (`MaterialsTreeOneOverTwo`).
  `mp_<key>_EXTENSION_KINDS` (generator 24, every program) is the mask of the extension kinds the closures can hold, bit n for
  kind n: bit 0, the glint, when some closure's glint input is not the literal false. Lighting compiles only the dispatch of
  those kinds' interfaces.
- `struct Surface`: closures, merge sources and weights, split weights, `coverage` (C), `occupied` (U) and `occlusion`.

**Functions, one per slice (plan §4.1 stage 5).** Each takes `(MaterialsHostSample s, MaterialsInstanceRow row)`:

| Function | Contents |
|---|---|
| `EvaluateSurface` | The normal form in registers: closure slots after the boundary rules, split weights, C and U (Materials_Normal_Form.md N7) |
| `EvaluateSurfaceLite` | The surface slice; its one-closure fit is the kernel's (OP4) |
| `EvaluateCoverage`, `EvaluateAlphaCutoff` | The coverage output, or C computed from the weights alone (no closure parameters) |
| `EvaluateDisplacement` | A `float4`: the leading components are the output |
| `EvaluateOcclusion` | The occlusion output, or 1 |
| `EvaluateBlend<i>`, `EvaluateBlend(index)` | Blend exports, as `float4` |

**Values.**
- Values are emitted on demand in dependency order. Each slice gets only the nodes it reads, as `v<n>` / `v<n>_<o>`.
- Constant rows are read once per function (`k<r> = MaterialsConstantRow(row, 16r)`) and unpacked with `asfloat`/`asint`. A row is
  loaded before the function-level statement that first reads it (generator 32), so it is not held in registers from the top.
- Each node rule mirrors `MaterialReference.cpp`, including component broadcasting, the §2.3 numeric rules
  (`Materials*` functions in `materialProgram.hlsli`), `convert` padding and matrices as rows with `mul(v, M)`.
- Imported MaterialX functions (`mxStdlib.hlsli`) are called by name.

**Folded text (generator 25, CT8; `Times`, `Plus`, `UniformLiteral` and `FiniteLiteral` in `MaterialHlslGen.h`).**
- What the generator knows is written folded. A literal closure input is its value after its finite test and range (an F90 of
  1 as saturate(50 F0)). A literal component index is a swizzle. A product with a literal 1 and a sum with a literal 0 are the
  other operand. A closure flag is written only where it can be set, and a slab whose medium input is the literal false writes
  no medium parameters. A value that is another value's variable, or a literal, gets no variable of its own. The coverage slice
  writes no transmittance.
- A literal here is one in the program's text, such as an input at its default. A material's own constants are instance data
  (`asfloat(kN.c)`), so nothing about them folds, and a runtime gate's branch stays.
- A product with 0 is not folded, because the other operand may be NaN or infinite: `uv * scale`'s gradient keeps its
  `uv * 0.0f` term.
- `MaterialsFraction(w, 1.0f)` is not written as `saturate(w)`, though it equals it: DXC then kept one alloca more in two and
  three closure programs.
- Folding does not merge programs. The program hash already covers a canonical graph with its constants folded, and the text's
  first line names it.

**Gradients (Materials_Compiler.md §8).**
- Only the derivative plan's dual nodes carry gradients (`v<n>dx`, `v<n>dy`).
- Hand rules (`Tangent`) exist for the operations that UV and position chains use. Other analytic primitives, and rule
  Finite, use three-point evaluation: `f(x + dx) − f(x)`.
- Imported functions with gradient parameters receive the duals.
- Custom nodes follow their rule:
  - Provided: the function takes and returns gradients.
  - Passthrough: the gradients come from its first float input.
  - Finite: three-point evaluation.

**Images.**
- An `image` node becomes `MaterialsSampleRole(s, row, role, sampleId, float2(u, 1 − v), float2(dx.x, −dx.y), …)`,
  with D3D texture space and explicit gradients. The result is decoded to the working space afterwards (transfer
  function, then matrix). A span entry with `MATERIALS_SPAN_SRGB_VIEW` (bit 26 of `packedRole`) reads an sRGB view, which
  the hardware decodes: the sRGB transfer is skipped for it (OP5 stage 2).
- The `constant` address mode is a span-entry bit (§5): outside [0, 1] the node's default is read. Other address modes
  are the sampler's.

**Conditionals (generator 9, OP5 stage 4d; fused branches: generator 10, stage 5d).**
- `ifgreater`, `ifgreatereq` and `ifequal` are selects by default: both sides are evaluated, then `cond ? in1 : in2`.
- A conditional becomes a lazy branch when a side has work worth skipping. That is: the node is marked `branch`, or the
  nodes only that side reads include a texture node or a custom node.
- "Only that side reads": a node is exclusive to a side when every reader is that input or another exclusive node, and no
  material output reads it. Nodes the other side, the condition or later code also read are emitted before the branch.
- The emitted form: `T v; [branch] if (cond) { v = side 1; } else { v = side 2; }`. Each block keeps its own record of
  emitted values, so nothing emitted inside one block is used outside it.
- Gradients: a conditional whose value carries duals stays a select. Lazy branches apply to value-only conditionals.
- Nesting works: orgmlib's `orgm_object_triplanar` gates each plane by its weight, and each tap inside a plane by its
  barycentric weight, so a pixel reads only the taps it uses (12 branches in a two-texture program, fused).
- Fused branches (generator 10). Lazy conditionals in the same block with the same condition share one branch. Same
  condition means the same operator, the same connected operands and the same condition text. A literal operand is an
  instance constant of its own, so tests against two literals do not fuse. They fuse only when
  neither reads the other, directly or through other nodes. Then everything each one shares is emitted before the
  branch, each value is declared there, and each side's block assigns every member's value in turn. A conditional
  nested in a fused member counts as being in the fused block, so nested ones fuse too: triplanar slots share each plane
  and each tap. Which conditionals a function emits, and in which block, is known only after it is generated. So
  generation runs twice when the first pass found two in one block with the same condition; the second pass fuses
  them. Each block still keeps its own record of emitted values.
- The reference and the equivalence check do not change: a branch computes what the select computes.

**Runtime gates (generator 20, Cutover D193 (b)).**
- A `Weight` node's subtree, and an extension whose kind says it is absent at zero weight (`AbsentAtZeroWeight`:
  subsurface), are built inside `[branch] if (asfloat(kN.c) != 0.0f && ...)` when the weight is a product reaching material
  constants: any of them zero makes the weight zero. The closure (or extension) is declared before the branch with its
  default, so a closed gate leaves weight 0, which the kernel prunes.
- Only nodes exclusive to the gated cone are built inside (as for lazy conditionals); a surface under a parameter-mode
  `Mix`, a field or custom surface, a fold op or a weights-only slice is not gated.
- `GeneratedProgram::gates` lists each gate's constant offsets; `ClosedGateMask` gives an instance's mask (bit i: gate i
  closed). The host bins an instance by program and mask, so a bin never mixes rows taking different paths
  (`MaterialProgramGateBinKey`); the row record's `closedGates` feeds the path tracer's reorder hint.
- `HlslOptions::runtimeGates = false` (BasicRenderer reads `BR_TEST_NO_RUNTIME_GATES=1` once and passes it to every
  generation; `ProgramSourceStore` keeps it in the archive identity, `ProgramSetIdentity::options`) turns them off. The text
  differs, so the file does; a program with no gate generates the same file either way.

**Externals.**
- Dynamic slots (per-frame and per-instance) read `MaterialsHostLoadDynamicRow(s, class, slot offset, row)` and fall back
  to the default when it returns false. The host returns false when the sample has no record or the record does not set
  that slot (the presence mask of `materialDynamicRecord.hlsli`). Generator version 6 passes the slot's own offset.
- Host values, streams and resource views read `MaterialsHostInput(s, source, id, slot, …)`, where `id` is the FNV-1a 32
  hash of the name and `slot` indexes `GeneratedProgram::inputs`.
- Streams sit behind the row's presence bit. Space transforms read `MaterialsHostSpaceMatrix` and the implicit
  `Tworld`/`Bworld`/`Nworld` inputs.
- (OP8.3, OP8.4) A function provider calls its own HLSL, a resource view `MaterialsViewRead`; a stream is a host input of
  source `Stream` answered per mesh (no presence bit). Generator 15: where a provider's read (function, view, stream) returns
  false the program takes the default and calls `MATERIALS_PROGRAM_NOTE_DEFAULT()`, and a `marker` declaration with no
  provider calls it unconditionally; the file defines the macro empty unless the host defined it first
  (`GeneratedProgram::notesDefaults`; the provider defaults debug view, `materialProgramEvaluation.hlsli`).
- (OP9.2) A record list read (`orgm_list_count`, `orgm_list_get_<type>`) opens the list at the sample's coordinate:
  `MaterialsListOpen(addressing, c, exportIndex, stateIndex, strideRows)` from `materialProviderView.hlsli`, with `c` the
  host input the provider's addressing names (`Pworld` or `uv0`). It reads the count, or `MaterialsListRow(list, index,
  row)` for a field when the index is below the count. Otherwise it takes the default. A list is opened once per function and
  coordinate: the first read emits the open into a variable the others share (OP9.3; generator version 16). A `filename` field becomes a `MaterialsTexture` through `MaterialsDataTexture(row)`, and an `image`
  whose `file` is one samples it with role `MATERIALS_ROLE_DATA`, or returns its `default` when the handle is not valid.
  The texture is not a binding role. `GeneratedProgram::lists` (an `HlslList` per provider) and `HlslSample::data` describe
  these to the host. The buffers load through `ResourceDescriptorHeap` (SM 6.6), in every host: the codegen test serves
  them from a heap too. A program with no list reads generates the same
  text as before, so the generator version did not move.
- (OP9.3) A fold (`orgm_fold_sum_<T>`, `orgm_fold_argmax_<T>`, `orgm_fold_mix_orgmsurface` over `orgm_fold_index`; language reference
  §3.8) is one `[loop]` over `n = clamp(count, 0, max)` (`fn<id>`), the canonical graph's loop region (the nodes between the
  index and the combine that read the index) emitted inside it once per element. Before the loop it emits what the region reads
  that is not per element (arguments, externals, custom node outputs) and opens every list the region reads, so an element
  reads each field once per iteration. Accumulators: a sum adds into `v<id>_0` (and its gradient variables), an
  argmax keeps the first strictly greater key (`v<id>_0`, `v<id>_1`, `fh<id>`), and a parameter fold merges each element's
  closure into `fa<id>` with `MaterialsFoldMerge(acc, e, w_i / W_i)` (`materialFold.hlsli`, included only by programs with a
  parameter fold; W_i the weights so far), then the default last at `max(1 - W, 0) / max(W, 1)`, or, with an empty default,
  weights the merge by `min(W, 1)`. The merged closure is labelled by the fold's node (`c<id>`), as the reference names it.
  The merge runs in the program, at the closure's own crossing (not deferred to the kernel's fit step as a parameter mix's
  pending merge is), so the program's host needs the fit tables (`SLAB_TABLE_*`); the coverage slice computes only the weights.
  An exact fold never reaches code generation: the compiler unrolls it (`MaterialFold.h` `ExpandFolds`) before compiling.

**Custom nodes.**
- The node's definition or its provider names a file and a function. The file is added to the program's includes.
- Signature: `F(s, inputs…, outputs…)`. Under rule Provided, each float input is followed by its `dx, dy` and each
  output by its `dx, dy`, whether or not anything reads the node's gradient.
- A texture-handle input arrives as `MaterialsTexture`: `MaterialsRoleTexture(row, role)` for a literal file, or a
  handle from a list read (`MaterialsDataTexture`, or `MaterialsNullTexture()` when missing; test with
  `MaterialsTextureValid`). The function samples it with `MaterialsHostSampleRole(s, t.entry, t.role,
  MATERIALS_SAMPLE_CUSTOM, …)`.

**Custom surface nodes (OP7.2, Materials_Layered_Study.md §5).**
- A custom node whose one output has type `surface` declares a static shape (`CustomNodeDef::surface`, a
  `CustomSurfaceShape`: closures by kind and glint; MaterialX `orgmshape`, language reference §3.7). This stage builds one
  Slab closure, with or without a glint; validation refuses any other shape, a surface output without a shape and a surface
  node with other outputs (`DiagnosticCode::SurfaceShape`, the material is its proxy; Materials_Cutover.md W28).
- Signature: `bool F(MaterialsHostSample s, inputs…, out MaterialsClosure c)`, inputs as a value node passes them (texture
  handles by role, a passthrough input as a dual, every float input as a dual under rule Provided, whether or not the node
  is dual: its output is a surface). Generated: `MaterialsClosure cs<n> = MaterialsDefaultClosure(); const bool cp<n> =
  F(s, …, cs<n>);`, then `cs<n>.kind = 0u` and, when the shape has no glint, the glint flags cleared.
- The closure is a leaf of the surface tree, as a field surface's is (`STree::K::Field`, label `f<n>`), under a Weight of
  `cp<n> ? 1 : 0`: a function that returns false leaves no surface there. The closure carries its own normal, glint,
  `glintUv` and `glintGrad`; the fit gives it its own basis (`0xFFFF0000 + node`) and the declared glint's variant.
- No coverage or displacement slice (LS2 open): the slice analysis does not read the node for coverage, the coverage slice
  takes its leaf as present without calling it, and the compiler's structural coverage counts it as full. No CPU twin is
  required: the reference makes a default slab of the declared shape (or `ReferenceInputs::customSurfaces`' constant twin).
- The compiler's shape (`SurfaceShape`) counts the declared closures and glints (`customSurfaces` counts the nodes); the
  node's closure never makes the program `maySimple` (its F90 and normal are its own). Program identity covers the shape
  (and, as for value nodes, a provider's name and version).
- Fixture `custom_surface.mtlx` (WARP: `FixtureShaders/fixtureStripes.hlsli`); demo scenario `CustomSurface.cs`
  (`custom-surface`, `custom-surface-pt` in SARP's `materials_gate.py`), its node `demo_stripes` in
  `MaterialsHost/demo_surface_nodes.hlsli`.
- The terrain program (OP7.2) is a graph of three custom nodes BasicRenderer registers as Function providers
  (`BrMaterialPrograms.cpp` `ContentProgramProviders`; graph: since OP9.4 the terrain module's document
  `terrain_material.mtlx`, `M_terrain`, loaded by `BrTerrain.cpp` and given the row's values by `BuildTerrainMaterialGraph`;
  its other form, `M_terrain_land`, folds the layer nodes over `terrain.layers`):
  `ND_terrain_surface` (shape Slab with a glint) on `surface`, `ND_terrain_occlusion` on `occlusion` and `ND_terrain_height`
  on `blend.height` and, scaled into the row's displacement range, on `displacement` (OP7.3: a displacing terrain row
  displaces through this slice, which reads no UV set). Each reads `Pworld` (passthrough, with its gradients), `Nworld`, `color0` and two integer instance
  values (terrain set, sample flags), so one program serves every terrain set. Their HLSL is
  `TerrainHost/terrain_material_nodes.hlsli`; the surface and occlusion nodes share one terrain evaluation per sample. A
  node's glint coordinate may already be in D3D texture space (`MATERIALS_CLOSURE_GLINT_COORD_TEXTURE` with
  `MATERIALS_CLOSURE_GLINT_COORD`): the kernel takes `glintUv` and `glintGrad` as they are, without the MaterialX v flip.

**Closures and the surface.**
- Closures follow `MakeClosure`: each input passes `MaterialsFinite` with the schema default, then the kind's range;
  the normal falls back to the geometric normal below 1e-6.
- The surface tree mirrors the reference's lowering:
  - Mix with an empty side becomes a Weight.
  - Layer with an empty top or base reduces as in the reference.
  - Parameter-mode blends lerp the closure inputs when both sides have the same structure, mix exactly otherwise, and
    record Slab/Fuzz pairs as **pending merges**.
- The tree is then flattened statically, as `SlabNormalForm.cpp` Emit does: closures with weight ≤ 0 are kept as
  zero-weight slots because the structure is static; paths and split kinds become constants.
- C and U are computed in the code from the split weights and the leaf transmittances (N7).
- `MaterialsApplyFormRules` applies Emit's structural rules: a medium slab has no diffuse lobe, and a fuzz has no
  emission.
- A connected `glint_texcoord` (generator 11, OP5 stage 4g) sets `glintUv` to the coordinate, `glintGrad` to its screen
  derivatives (dx in xy, dy in zw, in MaterialX texture space) and the flag `MATERIALS_CLOSURE_GLINT_COORD`. The input
  is marked as a gradient consumer, so the derivative plan carries duals to it. Parameter-mode blends lerp both and OR
  the flag. Unconnected, the host lays the lattice in UV set 0.

**Not emitted (generator errors; `ok` is false).**
- A weight read by two co-present operators (N6). This needs Shannon expansion (§9).
- A space that is not static.
- A primitive without an HLSL rule.
- A custom node without HLSL (a custom surface node without HLSL leaves an empty leaf).

`hextiledimage` and `hextilednormalmap` take three samples of their role or handle, at the coordinates and gradients
`materialTextureNodes.hlsli` gives, and blend them there. `heighttonormal` (generator 30) writes its height's subgraph again in
a block per screen axis, with the external values below it moved by their gradients; only what reads such a value is written
again. The reference evaluates both nodes with the same text compiled as C++ (`SlabCore/src/MaterialTextureNodes.cpp`), and takes
the footprint from `ReferenceInputs::footprint`; without one `heighttonormal` is flat.

## 4. Generated sources (plan §4.2)

`MaterialProgramSources::Ensure` writes `root/MaterialsPrograms/p_<key>.hlsli`:

- The file is written through a temporary file and a rename. A concurrent writer of the same key (the preprocessor and
  the renderer) gets the same bytes, and a reader never sees a partial file.
- An existing file is never rewritten. If its bytes differ, `Ensure` returns an error instead of overwriting it: either
  the generator is not deterministic, or `kHlslGeneratorVersion` was not bumped.
- The host registers `root` as an include root. Shaders include `MaterialsPrograms/p_<key>.hlsli`; no define names the
  folder.
- Eviction (files of programs no longer used) is not done here. The shader store's eviction covers compiled shaders, not
  these sources. See §9.

## 5. Instance data (plan §5.2)

`MaterialInstancePool::Add` packs one instance:

- **Row (16 bytes; HLSL `MaterialsInstanceRow`).**
  - `program`: the program's slot in the host's table.
  - `constantOffset`: the byte offset of the instance's material-constant block, 16-aligned.
  - `spanOffset`: the first binding-span entry.
  - `flags`: bits 0-23 are the presence bits of the program's geometry streams, in `GeneratedProgram::streams` order; bit
    31 marks a proxy. A program with more than 24 streams gets a generator warning, and streams past bit 23 read their
    defaults.
- **Constant pool.** `Instance::block`, the material-constant layout, is appended at a 16-byte boundary. Per-frame and
  per-instance values are the host's dynamic records, not part of this pool.
- **Binding spans.** One `MaterialBindingSpanEntry` per binding role, in role order. The host's resolver supplies
  `descriptorIndex`, `samplerIndex` and `streamingTextureID`. `packedRole` holds the role in bits 0-7 and MaterialX's
  `constant` address mode in bits 24 (u) and 25 (v).

## 6. The kernel and the host interface (plan §5.1)

`MaterialsEvaluateKernel(input, row)`:
- `MaterialsHostFetch(input, row, kRequirementsSurface)` fetches only what the requirement mask names.
- `EvaluateSurface` runs next.
- It returns the generated `Surface` as is. `MaterialsEvaluateFittedKernel(input, row, v, preset)` (with
  `MATERIALS_KERNEL_FIT=1`) turns it into a fitted `MaterialsForm`: merges, N8's emission fold, then the preset's plan. Materials_Surface_Gpu.md §7 has the details. Materials_Surface_Gpu.md §7 has the details.

`MaterialsEvaluateCoverageKernel` is the visibility test for masked programs: coverage ≥ cutoff.

`MaterialsEvaluateThroughputKernel` (OP6.3d) is for passes that need only how much light a surface lets through (AVBOIT's
occupancy and capture): C and U as `float4(U, C)`, seen along a view direction, without footprint feedback. They are the surface
slice's, without the form, the fit or the emission fold, which keep C and U. A program whose closures can hold an Interior
extension (`MATERIALS_KERNEL_SPECULAR_THROUGH`) builds the fitted tree and adds what its thin specular transmissions pass straight
through (`MaterialsTreeSpecularThrough`) to U, so every transparent phase takes the same Q.

Compose (OP7.1-OP7.5) was a kernel step under `MATERIALS_KERNEL_COMPOSE`, with overlay plans generated into the program.
OP7.6 deleted it: composition runs after evaluation in the module's compose pass (`materialOverlayCompose.hlsl`;
[Materials_Runtime_Blend.md](Materials_Runtime_Blend.md)), and the kernel knows no source. The `height` policy reads the source's signed distance alone
(`blend.height` went with the kernel step).

The host implements the file `MATERIALS_PROGRAM_HOST_FILE` names (BasicRenderer's is `MaterialsHost/materials_program_host.hlsli`).
The complete list is in `materialProgram.hlsli`'s
header:
- `MaterialsHostSample` and `MaterialsHostKernelInput` (both opaque);
- `MaterialsHostFetch`;
- loads of the constant pool, span entries and dynamic records. Since OP6b.5 these are the module's defaults when the host
  defines `MATERIALS_PROGRAM_STORAGE_MODULE` (the module's program tables; the host gives `MaterialsHostStableSceneId`) or
  `MATERIALS_PROGRAM_STORAGE_INLINE` (one compiled-in block; the host keeps the dynamic-row load), and the host's own otherwise;
- `MaterialsHostInput`, `MaterialsHostSpaceMatrix`, `MaterialsHostSampleRole` and `MaterialsHostFieldSurface`.
- optionally `MATERIALS_PROGRAM_FOOTPRINTS`, footprint feedback into the module's footprint buffer at the sample's instance
  row (OP5 stage 3e; a host-supplied target until OP6b.5). The generator emits
  `kFeedbackBaseCount` and `FeedbackFootprint(s, row, base)` for it; `GeneratedProgram::feedback` holds the per-role
  base and log2 offset (`ORGMaterials/Graph/MaterialFeedback.h`).

Displacement metadata (OP5 stage 4c). For a program with a displacement output, `GeneratedProgram` names what
`EvaluateDisplacement` reads, so a host can stream and bind it before calling the stage:
- `displacementRoles`: the texture roles the displacement slice samples.
- `displacementInputs`: the host inputs it reads (for example `uv1`).
- `displacementUvSet`: the one UV set it reads, or `kInvalid` when it reads none or several.

The generated text does not change, so the generator version did not either. `orgm_openpbr_surface` exports displacement
as one scalar, `mix(min, max, clamp(h, 0, 1))` along the normal in object units; renderer scales are the host's.

BasicRenderer's host (stage 4c2) uses the metadata to pick displacing programs: a program displaces when it names a
displacement UV set and at least one role. It generates a dispatch over them (`MaterialsPrograms/d_<FNV-64 of the text>.hlsli`,
`MaterialsDisplacementDispatch`), which calls each program's `EvaluateDisplacement` by case id. The dispatch is host code.

Since OP6.4 the case id is the low 32 bits of `displacementKey`, an FNV-64 of the `EvaluateDisplacement` function's text
(0 without a displacement output). Programs whose displacement slices are equal share one case. For equal subgraphs to give
equal text, the compiler visits the displacement output first in its canonical post-order, so the slice's nodes, constant
slots and texture roles take the lowest indices, and the generator emits the displacement function first, so its sample ids
come first too. Programs without a displacement output generate the same text as before. The displacement
bound is derived from the slice (`org::materials::DisplacementBound`, interval arithmetic over the instance's values).

The only implementation today is the T2 test host. BasicRenderer's (visibility buffer, hit shaders) is OP4. The slab
table loaders come from the includer, as for every slab consumer.

## 7. Gate T2

`MaterialsCodegenGpuTests` loads every fixture in `MATERIALS_MTLX_FIXTURES`. Each material is one case. Each nodegraph's
outputs, as blend exports of a default surface, form a second case. For each case the test:

- compiles it, generates the HLSL twice and checks that the bytes are equal;
- writes the source through `MaterialProgramSources`;
- compiles one `cs_6_2` shader per program with DXC, in parallel;
- runs it on WARP at 6 sample points.

Inputs are seeded per point, with point 5 outside [0, 1] for address modes. Gradient seeds are nonzero. The test host
serves values, matrices, field closures and dynamic rows from buffers that the f64 reference reads too, plus a procedural
texture that both sides evaluate.

The test compares, per point:
- coverage, alpha cutoff, occlusion, displacement and blends;
- per closure, every input by canonical name, plus pending merges and their weights;
- split weights;
- C and U against `NormalFormStatistics` of the reference's form;
- the `NormalFormModel` response and emission at three directions;
- texture-tap gradients against `EvaluateGradients`.

Tolerances: values `2e-4` absolute plus `2e-4` relative; the response `2e-4 + 1e-3` relative; gradients `1e-6 + 2e-3`
relative.

`MaterialsCodegenTestSuiteGpuTests` runs the same harness on every value graph of MaterialX's stdlib test suite.

**Results (2026-12-09, WARP).** The worst error per slice is `|GPU − ref| / max(|ref|, 1)`.

| Run | Cases | Pass | Time | Worst error |
|---|---|---|---|---|
| Fixtures: 26 files, 28 materials, 26 value graphs | 54 (54 programs) | 54 | 7.3 s | surface 3.0e-6, blend 3.0e-6, gradients 6.0e-7, coverage 5.2e-7, occlusion 3.7e-7, displacement 7.6e-10 |
| MaterialX stdlib test suite | 477 (294 programs) | 477 | 8.5 s | blend 4.6e-5 (noise: float hashing and `pow` chains) |

Tolerances stay at 2e-4: about 4× the test suite's worst case, and about 70× the fixtures'.

Slices per fixture: every material runs the surface, coverage and occlusion slices. These also run:
- gradients, on every material with a sampled texture (20);
- blend, on `M_blended_normal`, `M_mixover_mesh` and every value-graph case;
- displacement, on `M_mapping_units`.

Pending merges are checked in `vertex_color_routing`, `custom_node` and `M_mixover_terrain`. `field_surface` covers scalar
fields. No fixture has a surface-valued field, so `MaterialsHostFieldSurface` has not been run (§9).

**Two reference fixes found by T2.**
- **Finiteness is float's.** At every boundary (closure inputs, weights, thickness, coverage, occlusion, displacement,
  blend exports) the reference now treats `|x| > FLT_MAX` as non-finite: `FiniteInFloat`. `exp(100)` is +inf in the
  generated code (§2.3) but finite in f64. Blend exports now pass the §2.4 finite select in both implementations; they
  had none.
- **`extract` on a matrix returns a row**, as in MaterialX's genglsl `in[index]`. The reference, its gradient rule and
  the generator all returned a scalar component.

The test's UV points avoid round values (0.137 + 0.17k). The reference has no screen footprint, so its `splitlr` step is
hard, and a point on the test suite's 0.3 centre would compare MaterialX's filtered edge with a step.

## 8. Decisions

1. **The backend lives in SlabCore. Files and instance packing live in the module.** Generation is a pure function of the
   program, renderer-free, and the CPU tests can call it. Writing files and packing GPU-shaped data are the host's side.
2. **Decode after filtering.** Colour decoding runs on the filtered sample, which matches the reference. Hardware sRGB
   views, which filter decoded values, are an OP4 option for sRGB roles. OP5 stage 2 takes it for content: a texture
   created with an sRGB format (`preferSRGB`) binds with the span's sRGB-view bit, the hardware decodes, and the program
   skips its own decode, as the language reference's colour-space rule says.
3. **The `constant` address mode is a span bit.** A sampler cannot express it. The other modes (periodic, clamp, mirror)
   are the sampler's.
4. **Parameter-mode Slab/Fuzz merges are pending.** `MergeClosures` needs the slab tables and belongs to Fit, so the
   surface slice records the source and weight and Fit (OP4) applies them. Other kinds blend their inputs directly.
5. **N6 is an error, not an expansion.** No fixture needs it. Shannon expansion is §9.
6. **Three-point fallback.** An analytic primitive without an HLSL hand rule uses `f(x + dx) − f(x)`, which matches the
   reference's gradient within tolerance. A hand rule is added when profiling shows it matters.
7. **Lazy branches by structure (generator 9, OP5 stage 4d; replaces "no branch flag").** A conditional is a branch when
   the node is marked `branch` or a side alone reads a texture or a custom node (§3 "Conditionals"). Otherwise slices stay
   straight-line code. The rule is generic: it does not know triplanar. A cheap side stays a select, because a branch
   around a few ALU instructions costs more than it saves.
8. **Statically flattened form.** The closure slots, paths and split kinds are compile-time constants. Zero-weight
   closures stay as slots, so OP4's storage can index them statically.
9. **One finite select per boundary component, always.** The finite-safe analysis of §2.4 is not emitted yet, so constant
   slots also get `isfinite`. Cost is §9.

## 9. Open items (for OP4 and later)

- The BasicRenderer host: `materials_program_host.hlsli` for the visibility buffer and hit shaders, program table slots,
  uploading the pools, and the bins keyed on `row.program`.
- Fit on the GPU: `MATERIALS_KERNEL_FIT` (the budget plan and pending merges); `EvaluateSurfaceLite`'s one-closure fit.
- Shannon expansion for N6-correlated weights.
- The §2.4 finite-safe analysis, to drop selects on slots and literals.
- Duplicate host reads: a closure normal's declared input and its implicit geometric fallback can read the same input
  twice. DXC usually merges them; this needs checking in a real host.
- Eviction of `MaterialsPrograms/` files.
- Field surfaces (`MaterialsHostFieldSurface`) are generated, but no fixture exercises them: one is needed before OP4's
  terrain use.
- Registered-kind record inputs beyond four components are an error.
