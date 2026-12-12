# Material system overhaul: a compiled graph language with run-time composition

Proposed 2026-12-08. Status: proposal, nothing started. It answers [Materials_System_Gaps.md](Materials_System_Gaps.md)
(the "gaps doc") and replaces the paused [reuse plan](Materials_Reuse_Plan.md). It builds on the parts of the
[slab plan](Slab_Implementation_Plan.md) that hold up: the operator semantics (its §4.3), the closure and cover kind
contract (Phase 5b) and the closure lighting API. The decisions in §13 need an answer before OP1 starts.

IDs: phases are `OP0`–`OP9` (with `OP5c` and `OP6b`, added 2026-12-11), work items `OP3.2`, decisions `OD1`–`OD27`.
"TG" is the [slab technical guide](Slab_Technical_Guide.md).

## 1. Goal and principles

Replace the fixed OpenPBR-shaped evaluation path with a material **language** that the render path actually runs. A
material is a graph of any structure. A compiler turns it into GPU code for every consumer. Its inputs may be constants,
textures, geometry attributes, host values or other modules' outputs. Two materials can be combined in one pixel at run
time without having been compiled together.

Principles, in priority order where they conflict:

1. **Run-time performance first.** Everything a program does not use is absent from its shader. The common pixel (one
   opaque slab) costs no more bytes and no more time than today. Generality is paid for only by the pixels that use it.
2. **One semantics, every consumer.** Deferred, forward/AVBOIT, inline ray hits and the path tracer run the same generated
   program and light the same surface form. The path tracer is therefore a reference for any graph.
3. **Program and data are separate.** Structure selects code. Constants and textures are instance data in a layout the
   compiler derives. An edit changes data, never code.
4. **Composition is physical or declared.** The only ways to combine surfaces are area mixture (`Mix`), coverage (`Weight`)
   and ordered layering (`Layer`), at compile time and at run time alike. Any cheaper form (blending parameters, merging
   closures) is a named approximation of one of those, applied by a rule the compiler or the fit states and reports.
5. **No backwards compatibility.** Rows, flags, storage layouts, cache formats and SARP's surface contract change freely.
   Caches are rebuilt. Each phase lands part of the final design; none adds an adapter that a later phase removes.
6. **Open at every level.** Inputs, value nodes, closure kinds, cover kinds and overlay sources are registered, not
   enumerated in the module.

Out of scope: rough spatial refraction, spectral rendering, screen-space subsurface, and non-energy-conserving closure
algebra (MaterialX/MDL `add` of BSDFs). Emission is the only additive term.

## 2. Design in brief

```text
 Authoring: MaterialGraph (builder API, text form, standard library: OpenPBR, glTF, Skyrim shader types, terrain)
        │
        ▼
 Compiler (CPU, no renderer dependency)
   validate → inline functions → canonicalize (CSE, fold, constants to slots) → program identity
   → slices {Coverage, Displacement, Surface, SurfaceLite} → derivatives for coordinates → budget fit → HLSL per slice
        │                                   │
        │  Program (immutable, hashed)      │  Instance (constant block + texture span, in the program's layout)
        ▼                                   ▼
 Program registry, generated shader root, shader store        Instance rows, constant pool, binding spans
        │
        ▼
 Evaluation kernel, one per (program, consumer):
   host fetch of the declared inputs → generated values → closures and covers (normal form)
   → run-time composition with overlay sources → fit to budget → { registers | guide targets + record }
        │
        ├─ visibility buffer: bins keyed by program            ├─ forward / AVBOIT: registers
        ├─ inline ray hits: hit buffer, then the same bins      └─ path tracer: hit group per program (SER)
        ▼
 Storage: guide targets (every pixel) + 4-byte header + a record in a per-frame pool (complex pixels only)
        ▼
 Lighting: closure API over the normal form, specialised per tile class
```

Three ideas carry the design:

- **Generated code per program, data-driven surface form.** Everything specific to a material is straight-line generated
  HLSL. What it produces is one fixed, general form, the *normal form* (§6): a list of weighted closures, each under a
  chain of covers. Storage, lighting and run-time composition only ever see that form, so none of them is specialised
  per material.
- **The normal form is closed under the operators.** Mixing two normal-form surfaces is a rescale and a concatenation.
  Layering one over another adds a cover to a chain. That is what makes run-time blending of arbitrary materials
  possible without compiling pairs (§7).
- **Slices.** One graph yields several entry points. Visibility, displacement and shading each get only the part of the
  graph they need, and the simplest forms of each stay on today's data-driven fast paths.

### What is kept, changed and deleted

| Kept | Changed | Deleted |
|---|---|---|
| Operator semantics (slab plan §4.3), cover interreflection, mask correlation | `SlabGraph` grows into `MaterialGraph`: typed values, open inputs, functions, closure nodes of any kind | `materialInputs.hlsli` and the `MaterialInputs` struct |
| Closure and cover kind contract, generated dispatch, CPU twins | Kinds take per-pixel inputs from the graph and declare storage, merge and projection | `MaterialInfo`, `OpenPBRMaterialInfo`, `MaterialEvalInfo` rows |
| Closure lighting API (`slabSurface.hlsli`), tile classification | Lighting decodes the generic record, not base + coat + fuzz | `MaterialCompileFlags`, compile-flag slots, `PSO_*` material defines |
| Binding spans, texture streaming feedback | Spans become the only texture carrier, laid out by the compiler | Templates (`ProgramTemplate`, `slabTemplates.hlsli`), fixed tiers 1/2/4 |
| CPU f64 reference, `SlabCompose` | Reference interprets the whole language, with input fixtures | Feature planes (`slab-fuzz`, `slab-glint`, `slab-ext`), the payload cover layout |
| Guide targets for SSR, AO, denoisers, upscaler | Defined by the module as the projection of any surface | `MaterialDescription` as the render path's input (it becomes an importer convenience) |
| RVT | It is the cache of the terrain program's surface | Terrain's parallel evaluation and overwrite path |

## 3. The language

### 3.0 Relationship to MaterialX and MDL

The language is not designed from nothing, and it is not MaterialX or MDL used outright (OD13). It has three parts
with three different answers:

| Part | Source | Why |
|---|---|---|
| **Value nodes**: types, node names, signatures, semantics | **MaterialX's standard library**, adopted as is | It is the vocabulary OpenPBR, USD and glTF's procedural-texture extension already use. Every node has a written definition and reference implementations to test against. Inventing another set gains nothing. |
| **Surface nodes**: closures and the operators | **Ours** (`Mix`, `Weight`, `Layer`, registered kinds), published as a MaterialX node library | MaterialX's BSDF nodes and MDL's distribution functions describe a material for a renderer that evaluates it per light, in place. Neither has coverage, thickness, a closure budget or a storable form. Those are what this renderer's performance rests on. |
| **Compiled form**: canonical graph, program/instance split, slices, derivatives, code generation | **Ours**, with MaterialX's node function bodies imported (§4.3) | MaterialX's shader generation emits one whole forward shader per material and has no HLSL target. MDL's compiler hands evaluation to its own BSDF runtime. Neither produces closures as data, slices, or structural program identity. |

Consequences:

- **The authoring and interchange format is a MaterialX document.** Value graphs use the standard library. Surfaces use
  a custom library, `brlib`, that defines our closure kinds, operators and external-value nodes as MaterialX node
  definitions. Custom node definitions are MaterialX's own extension mechanism, so MaterialX-aware editors can author
  these materials. There is no second, invented text format.
- **`MaterialGraph` is the in-memory compiled-side IR**: compact, typed, id-indexed as `SlabGraph` is now. A MaterialX
  document loads into it mechanically: node for node in the value graph, after MaterialX's own flattening of
  node-graph-defined nodes. Most standard-library definitions are per-type inline expressions or functions; only 200
  of 654 value-node definitions are graphs. The compiler implements 96 primitive node names, most of them one-line
  inline rules, and gets 48 more by flattening ([Materials_Language_Primitives.md](Materials_Language_Primitives.md)).
- **The MaterialX library is an import-side dependency only** (document model, flattening, unit and colour-space
  resolution). It links into importers, tools and the preprocessor, not into SlabCore or the renderer's hot path. The
  vendored USD build has no MaterialX support, so this is a new dependency: a submodule pinned to a release tag
  (v1.39.6 at the time of writing), building only `MaterialXCore` and `MaterialXFormat` (OD14). The GitHub releases
  show prebuilt archives for Linux and macOS but none for Windows, and the submodule also supplies the `libraries/`
  data the loader and the import tool of §4.3 read.
- **Standard surface shaders map to library functions.** `open_pbr_surface`, `standard_surface`, `gltf_pbr` and
  `UsdPreviewSurface` are recognised at the shader-node level and become our library graphs (§9), not translations of
  their BSDF node graphs. Unreal's MaterialX importer takes the same approach into Substrate.
- **Hand-built MaterialX BSDF graphs are translated where the meaning carries**: `mix` to `Mix`; `layer` to `Layer` at
  full coverage; a dielectric over a diffuse base to one `Slab` closure; `sheen_bsdf` to `Fuzz`. `add` and `multiply`
  of BSDFs have no energy-conserving meaning here and are rejected with a diagnostic (OD12).
- **MDL is not a core.** An MDL importer is possible later through the MDL SDK's distilling to a target model. It is not
  scheduled and nothing in the design depends on it.

The standard library's reference implementations are test oracles: each primitive node's HLSL and f64 twin are checked
against MaterialX's own test documents (OP1).

### 3.1 Types

MaterialX's: `float`, `integer`, `boolean`, `color3/4`, `vector2/3/4`, `matrix33/44`, `filename` (a texture). Directions
carry a **space** (MaterialX's `object`, `world`, `tangent`, `model`) and colours a colour space, so a transform is a
checked node and not a convention. Added by `brlib`: typed texture handles beyond 2D (array, 3D, cube) and `surface`,
the result of a closure node or a surface operator.

### 3.2 Value nodes

- **Operators.** The MaterialX standard library: arithmetic, min/max/abs/sign, dot/cross/normalize/length, remap,
  smoothstep, comparisons and `ifgreater`/`switch`, swizzle and construction, colour-space conversion, space
  transforms, trigonometry, exp/log, the noise family, ramps and compositing. A conditional evaluates both sides unless
  the compiler marks it `branch` (the unselected side is expensive and the condition coherent), which emits an `if`.
- **Textures.** `Sample(texture, coords, addressing)`. Coordinates are a value, so parallax, flow, distortion, triplanar
  and object-space addressing are ordinary subgraphs. Addressing gives filtering, LOD mode (derivative, bias, explicit
  level) and an array index that may be a value.
- **Normals are values.** `NormalMap` decodes a sample into a tangent-space direction. `BlendNormals`, `HeightToNormal`
  and `TransformSpace` are nodes. A closure takes a direction value as its normal. The compiler shares equal normal
  expressions and builds the basis table from them.
- **External values** (§3.3) and **functions** (§3.4).

### 3.3 External values

An external value is anything the graph reads but does not compute: a geometry attribute, a host value, another
module's data, or the output of a shader someone else wrote.

**In the graph, an external value is only a declaration.** The node states what the material needs and what to use
when it is absent. It says nothing about who supplies it:

| Declared by the node | Example |
|---|---|
| Name | `snow.depth` |
| Type, with space or colour space | `float`; `vector3` in `world` |
| Default | `0.0` (instance data, so editable) |
| On missing | `default` (the usual case), `marker` (debug colour), or `required` (the material renders as its proxy, §4.2) |

In MaterialX terms: a geometry-bound value is the standard `geompropvalue` node, which already has exactly this shape
(a named property and a `default` input). The built-ins are the standard geometric nodes (`position`, `normal`,
`tangent`, `texcoord`, `geomcolor`, `time`, `frame`). Any other source is `brlib`'s `external` node, with the same
fields.

**A provider satisfies a declaration.** The host and modules register providers with the materials module. A provider
takes one of three shapes, by where its value comes from. A material cannot tell them apart.

| Shape | The value is | What the provider author writes | Examples |
|---|---|---|---|
| **Function** | computed inside the material's own evaluation | An HLSL function and its node definition (a MaterialX `nodedef` with an `implementation` naming the file and function). This is a custom node, §3.4. | A procedural noise, a pattern generator |
| **Resource view** | produced by another pass into a texture or buffer, then read by the material | The producing pass, and a *view* registration: the frame-graph resource, its encoding, and how a sample addresses it. Standard addressings (a UV set, a world-planar transform, screen position, instance index) need no HLSL: the module generates the accessor. A custom addressing supplies an accessor function. | A simulated snow-depth map, a flow field, per-instance buffers, terrain layer weights, an RVT |
| **Geometry stream** | carried by the mesh | Nothing in the materials module. The mesh declares a named stream and the host's fetch returns it. | Vertex colour, a baked curvature channel, a procedurally generated per-vertex mask |

So a user with their own procedural shader chooses by where it should run. If it is cheap and pure, it is a Function
provider and runs inline. If it is expensive, stateful or simulated, it runs as its own pass, writes a resource, and
registers a view.

**The provider contract.** Every provider registration states the following. The module checks what it can at
registration and the generic provider tests check the rest.

| Term | Obligation |
|---|---|
| Name, type, space, version | Match the declarations that will bind to it. The version (and the HLSL's content) enters program identity, so a change recompiles and re-caches what uses it. |
| Accessor | `bool Name(in MaterialSample s, out T value)`, plus gradient outputs when it claims derivatives. Returns false when it has no value for this sample. Reads resources only through the bindings it declared. |
| Requirements | What the host must fetch for it: UV set *n*, tangent frame, previous position, instance data. |
| Resources and latency | The frame-graph resources it reads, and whether they are this frame's or the previous frame's. The evaluation pass declares those reads, so the frame graph orders the producer before material evaluation, or reports the cycle. |
| Domain | Where it has values: `Surface` (any visible or hit sample), `Field` (any world position), `Screen` (primary visibility only). |
| Stages | Which slices may read it. A view produced after visibility cannot feed coverage or displacement. |
| Determinism | The same sample gives the same value in every consumer within a frame. Time dependence is declared. Raster, deferred ray hits and the path tracer must agree. |
| Footprint | Whether it band-limits to the sample's footprint (pixel or ray cone). One that does not is flagged as an aliasing source in the report. |
| Fallback binding | A resource view always binds something. When its resource does not exist this frame, the provider binds its declared fallback resource and clears its availability bit. |
| CPU twin | Optional (OD11). Without one, tests supply fixture values and the value is checked raster against path tracer. |

A program's requirement set is the union over its providers. It is a compile-time constant of that program's shaders,
so the host's fetch is a function of the mask (`MaterialsHostFetch(sample, kRequirements)`) and everything not required
compiles out. This replaces the fetch that `MaterialCompileFlags` steers today. Vertex colour, terrain layer weights,
RVT samples, wind and instance data stop being special paths.

**Missing values are detected at four points**, each as early and as cheaply as it can be:

| When | What can be missing | Detected by | Result |
|---|---|---|---|
| **Compile (link)** | No provider is registered under the name; type or space mismatch; the provider's domain or stages exclude the slice or consumer | The compiler, binding declarations to the registry | The declaration compiles to its default. A diagnostic names the material, the input and the reason. A type mismatch is an error. The program records the unbound name, so registering a provider later (a module loads) invalidates and recompiles exactly those programs. |
| **Instance registration** | The mesh this material is drawn on lacks a declared stream | The host, comparing the program's requirement set with the mesh's streams, on the CPU | A presence bit in the instance row is cleared; the generated code takes the default on that bit (a branch that is constant per draw). One diagnostic per material and mesh pair. |
| **Frame** | A view's resource was not produced this frame | The provider's availability bit, published with its bindings | The fallback resource is read. The count of frames and providers is telemetry. No shader changes. |
| **Sample** | Outside the view's region, a non-resident page, a domain the consumer cannot reach | The accessor returning false | The default, per sample. A debug view shows such pixels (and the `marker` policy shows them always); a counter rides the existing feedback path. |

Nothing is detected by reading garbage: every path ends in the declaration's default. `required` turns the first two
rows into "render the proxy and report" for materials that are meaningless without the value.

### 3.4 Functions and custom nodes

- **Graph functions** are MaterialX node graphs with typed interfaces, held in libraries and inlined by the compiler.
  The standard library (§9) is written in them.
- **Custom nodes** are the Function providers of §3.3: a node definition and an HLSL implementation. A registration
  also gives purity, the stages it may run in, its requirements and a derivative rule. A node without a CPU twin is
  checked by raster-against-path-tracer agreement only, and the report says so.

### 3.5 Surface nodes

- **Closure nodes.** `Closure(kind, inputs…)`. The kind's registration declares its named inputs, so the `Slab` kind is
  one closure node among several and its parameter set is not special. A kind grows by feature (anisotropy, second
  lobe, thin film, subsurface, transmission) under feature bits that the record size follows. The existing `SlabDesc`
  fields become the `Slab` kind's schema.
- **Operators.** `Mix(a, b, w, mode)`, `Weight(a, w)`, `Layer(top, bottom, thickness)`, with the semantics of slab plan
  §4.3. `Mix` gains a mode:
  - `Exact` keeps both sides' closures;
  - `Parameter` blends the two sides' closure inputs before the closures are built, when both sides have the same
    closure structure. It costs one side's closures. It is the declared approximation terrain layers and most
    mask-driven blends want, and it is the same merge rule the budget fit uses (§6.4).
- **Surface inputs.** A registered input may have type `Surface` (a *field surface*, §7.2), so a graph can name another
  module's surface as an operand.

### 3.6 Outputs

A graph has named outputs. Each is compiled only into the slices that need it.

| Output | Type | Consumers |
|---|---|---|
| `surface` | `Surface` | All shading |
| `coverage` | scalar, with the alpha mode and cutoff | Raster alpha test, any-hit, OMM baking, shadows. Defaults to the root coverage of `surface`. |
| `displacement` | scalar or vector | CLod displacement, Reyes |
| `occlusion` | scalar | Lighting occlusion |
| `blend.*` | any | Exports the run-time composition reads, e.g. `blend.height` (§7.3) |

## 4. The compiler

SlabCore becomes the compiler library. It stays free of renderer dependencies.

### 4.1 Stages

1. **Validate** types, spaces, stage rules (a coverage slice may not read a `Screen` input) and kind schemas.
2. **Inline** functions. **Canonicalise:** common subexpressions, constant folding, commutative operands sorted, texture
   bindings that name the same texture merged.
3. **Split program from instance.** Every constant becomes a slot unless it is an exact endpoint that removes a closure, a layer or a fetch (the
   census found the broader endpoint rule the largest multiplier of program count). Every
   texture becomes a binding role. The compiler packs slots into a constant block (16-byte aligned, scalars packed) and
   assigns span roles. A parameter marked `static` stays in the program and specialises it.
4. **Identity.** Program hash = canonical structure + static parameters + registered node and kind versions + compiler
   and layout versions. Programs are reference counted and their bin slots reclaimed.
5. **Slice** the graph per output (§3.6). Each slice has its own requirement set, so a coverage slice does not fetch a
   tangent frame because the surface slice needs one.
6. **Derivatives.** Texture sampling in compute and in ray hits needs gradients for every coordinate expression. The
   compiler differentiates the subgraph feeding each `Sample` in forward mode (a value with its two screen gradients),
   seeded by the inputs' declared derivatives, and emits `SampleGrad`. Only coordinate subgraphs carry gradients. Ray
   consumers seed from the ray cone. A custom node without a derivative rule is differentiated by evaluating it at
   three points, or rejected in a coordinate subgraph if it is impure.
7. **Budget fit.** The surface tree is reduced until it meets a closure and cover budget (§6.4), by the existing
   simplifier generalised from templates to any tree. `SurfaceLite` is the same graph fitted to one closure, for
   consumers that want a cheap answer (far reflections, deep path bounces). Each fit records what it merged and its
   directional-albedo error against the f64 reference.
8. **Emit** one HLSL function per slice and the program's metadata: requirement masks, constant layout, span roles,
   record size, closure and cover counts, kinds used, coverage class (§5.4).

### 4.2 Shader count and compile time

Programs are deduplicated by structure, not by material. Because constants are slots, two materials that differ only
in values or textures share a program. Content lowered through one library function (every Skyrim lighting-shader
material of one type) yields one program per feature combination that is structurally present.

Controls, in the order they are applied:

- **Canonicalisation**, so trivially different graphs hash equal.
- **Coalescing.** A program whose structure is a subset of another's can run on the larger program with neutral
  instance data (weight 0, white texture). "Subset" is defined per family: programs from one library function that
  differ only in which optional inputs are connected, sharing one constant layout ([Materials_Fit.md](Materials_Fit.md) §9). The registry coalesces a program whose visible pixel count stays under a
  threshold (8,192 pixels to start; the census puts break-even at about 20k to 110k pixels against about 11 µs per
  near-empty bin), or whenever the larger program is already compiled and the smaller is not. A program with no visible
  pixels costs nothing (its steps dispatch zero groups), so it is never coalesced for frame time; slot reclamation is
  about memory and slot count. This is today's fixed path turned into a tunable fallback instead of the only form.
- **Offline compilation.** SARP's preprocessor compiles the program set of the content it processes, through the
  compile manifest it already replays. A warm run compiles nothing.
- **Proxy while compiling.** A program not yet compiled renders through its coalesced parent, or else as a constant
  slab the compiler precomputed from the instance's mean values. No frame waits on a compile.

Generated sources go to a module shader root registered before any compile, like the generated kind dispatch today.
The shader store keys them by content.

### 4.3 Code generation target

Investigated 2026-12-08 against MaterialX's main branch and its 1.39.5 and 1.39.6 release notes.

**What MaterialX has.** A Slang generator (`MaterialXGenSlang`) shipped in 1.39.5. There is still no HLSL generator.
The Slang generator is the same hardware generator as GLSL and MSL (`MaterialXGenHw`):

- it emits one vertex and one fragment entry point per material, with inputs published as uniforms and a light count;
- BSDF nodes are functions evaluated per light direction (`mx_dielectric_bsdf(ClosureData closureData, …, inout BSDF
  bsdf)`, where `BSDF` is `{ response, throughput }` and `closureData` carries `V`, `L` and a closure type of
  reflection, transmission or indirect);
- it has almost no Slang sources of its own. Its node implementations are the GLSL files, rewritten by token
  replacement after emission (`vec3` to `float3`, `mix` to `lerp`, `fract` to `frac`), with a note that the borrowed
  GLSL has its matrices transposed. `stdlib/genslang` holds two helper files and 31 implementation entries, mostly
  geometric nodes; the image nodes point at `../genglsl/*.glsl`.

MaterialX's stated direction is that Slang may later become the single source from which GLSL, HLSL, MSL and WGSL are
produced, and that Slang's automatic differentiation is a goal. Neither exists today. The one helper file read has no
`[Differentiable]` annotations; the rest of the repository was not searched.

**Options.**

| Option | Verdict |
|---|---|
| Use MaterialX's Slang (or any) generator for whole materials | No. It evaluates BSDFs in place per light inside a forward shader. There are no closures as data, no slices, no program/instance identity, and no deferred or ray form. |
| Emit Slang from our compiler and compile kernels with Slang | No. Slang is linked today only for reflection in the debug UI; every shader goes through DXC, the BRSL preprocessing, the shader store and the HLSL kind interfaces. A kernel includes host and module HLSL, so all of that would have to pass a second front end. The gain would be automatic differentiation, which MaterialX's sources do not yet support, and we need gradients only for coordinate subgraphs. |
| **Emit HLSL from our compiler; import MaterialX's node function bodies at build time** | **Yes** (OD17). |
| Emit HLSL and hand-write every node | Workable, but it re-derives the noise, hex-tile, colour and ramp functions whose exact output is what makes a MaterialX document portable. |

**The chosen form.**

- Our compiler emits HLSL for DXC. Nothing from MaterialX runs at shader-compile time or at run time.
- A build tool, `MaterialsNodeImport`, reads MaterialX's implementation tables for the hardware target and translates
  the pattern-node sources to HLSL with the same kind of token rewrite MaterialX's own Slang generator applies. Inline
  expressions become node rules in the compiler. Function files become one generated library,
  `MaterialsShaders/mxStdlib.hlsli`, with a table of node definition, function and signature.
- The generated library is checked in, and a test fails while it differs from the tool's output, as
  `slabKinds.hlsli` is handled today. Upgrading the MaterialX pin is then a reviewed diff.
- **Not imported:** image and texture nodes (ours: binding spans, explicit gradients, streaming feedback), geometric
  nodes (providers, §3.3), and every BSDF, EDF, VDF, light and surface-shader implementation.
- **CPU twins of imported functions** come from compiling the same generated source as C++ against a small header of
  HLSL vector types, the shared C++/HLSL pattern `HairBsdfShared.h` already uses. That is the same source on both
  sides, so it is not an independent check. Independence comes from golden values baked once per node by MaterialX's
  own renderer (OP1; a developer script, not a build step).
- **Derivatives** stay in our compiler (§4.1 stage 6): a rule per primitive, and three-point evaluation for imported
  functions that have none.

If MaterialX later ships native Slang node libraries, only the import tool's input changes. Slang syntax is close
enough to HLSL that the output library keeps its form.

**No interpreter is planned** (OD2). Every consumer can be binned by program (§5.3), so an interpreter would be a
second backend to keep bit-compatible, for no consumer that needs it.

## 5. Evaluation

### 5.1 The kernel

For program P and a consumer, the generated kernel is:

```text
inputs   = HostFetch(sample, P.requirements)            // host, specialised by mask
values   = P_Surface(inputs, instanceConstants, span)   // generated
surface  = closures and covers in normal form           // generated, straight-line
surface  = Compose(surface, overlays(sample))           // generic, §7; compiled out when no source is registered
surface  = Fit(surface, budget)                         // generic; a no-op when P alone fits
out      = registers | WriteGuide + WriteRecord         // per consumer
```

Only the second and third lines differ between programs. The module owns the kernel, the host implements `HostFetch`
and the input accessors, and a material never sees the host's row types. That removes gaps G1, G2 and G5 at the root.

### 5.2 Instance data

A material instance row is `{ program id, constant block offset, binding span offset, flags }`. Constant blocks live in
one pooled buffer, sized by the program. Rows, blocks and spans publish as one atomic set under the existing
journaling rules. Kinds and custom nodes read their parameters from the same block: there is no separate kind record.

### 5.3 Consumers

| Consumer | How it reaches program P |
|---|---|
| Visibility buffer | The existing chain (histogram, pixel list, indirect arguments), with bins keyed by `(program, geometry variant)` in place of compile-flag slots. One dispatch per active bin. |
| Forward / AVBOIT | Draws are already per material. The pixel shader is P's kernel with register output. The medium's RGB transmittance reaches AVBOIT from the root's `U = C·T`. |
| Inline ray queries (RT reflections, CLod ray hits) | **Deferred hit shading.** The trace pass writes a hit record (instance, primitive, barycentrics, ray cone). Hits then go through the visibility buffer's binning and the same kernels. This removes the all-features shader that branches on run-time flags. |
| Path tracer | A hit group per program in the shader table. `HitObject` and thread reordering, which the path tracer already uses, sort by program. Deep bounces may select `SurfaceLite`. |
| Terrain regions, RVT pages | The terrain program's kernel with a `Field` context (§7.2). |
| Contributors (grass, hair surface) | They register a program and call its kernel with their own fetch, or write a registered domain closure (§8). |

### 5.4 Coverage

Arbitrary coverage code in the rasterisers is the most expensive thing a graph could ask for. The compiler classifies
each program's coverage slice:

| Class | Form | Raster and any-hit |
|---|---|---|
| 0 Opaque | constant 1 | Nothing |
| 1 Canonical | one texture channel × constant against a cutoff, static UV | Today's data-driven test. No per-program code, no raster bins. |
| 2 Bakeable | depends only on UV-space static inputs | The preprocessor evaluates the slice into a mask texture. It then runs as class 1. OMMs bake from the same mask. |
| 3 Programmable | anything else (time, world position, instance data) | A generated coverage function. Raster bins by coverage program; ray paths use an any-hit per coverage program, or a deferred test for inline queries. |

Classes 0 to 2 must cover all imported content. Class 3 exists so the language is complete, and its cost is reported
per program.

### 5.5 Displacement

The displacement slice compiles to a function the CLod host calls through its displacement interface, binned by
displacement program. Programs with equal displacement slices share one. It may read only `Surface`-domain inputs
available before visibility.

## 6. The normal form and its storage

### 6.1 Normal form

Any tree of `Mix`, `Weight` and `Layer` over closures flattens, without approximation beyond those of slab plan §4.3, to:

- **closures**: kind, payload, normal (an index into the basis table), area weight, and the index of the innermost
  cover group above it;
- **cover groups**: one per `Layer`, each a list of covers that are exclusive alternatives with area fractions summing
  to 1, and a parent group. A cover has a kind, payload, normal and coverage;
- **root**: coverage, RGB transmittance, emission, occlusion, bases, and an outermost cover group (empty unless a
  run-time `LayerOver` set it).

Flattening, with a context of area weight `w` and innermost group `g`:

- `Closure`: emit it with `(w, g)`.
- `Weight(A, u)`: flatten `A` with `(w·u, g)`.
- `Mix(A, B, m)`: flatten `A` with `(w·(1 − m), g)` and `B` with `(w·m, g)`.
- `Layer(T, B, d)`: flatten `T` with `(w, g)` for its own reflection. Build a group `h` with parent `g`, holding one
  cover per leaf of `T`, with that leaf's area fraction within `T` and its coverage. Flatten `B` with `(w, h)`.

Light-time attenuation of a closure is the product over its chain of groups of
`Σᵢ aᵢ · ((1 − Cᵢ) + Cᵢ·τᵢ(L)·τᵢ(V)·gᵢ)`. A `Mix` inside a top therefore does not duplicate what lies beneath: the
bottom's closures see the area-weighted sum of the alternatives' factors, which is exact because the factor is linear
in area. Groups at different levels are independent, since the bottom is the same under every alternative, so the
product of sums equals the sum over paths. Closure count is the number of closure leaves and cover count the number of
top leaves. A node shared through two parents is still two instances.

`slabSurface.hlsli` lights chains of single covers today. Groups, emitting the whole form and storing it are new. The
flattening is normative only once OP1 has checked it against `SlabCompose`'s enumerated-path reference (§16, item 1).

**Superseded by [Materials_Normal_Form.md](Materials_Normal_Form.md) (OP0, 2026-12-08).** The product of per-group sums
with a fixed `g` is wrong once interreflection is in: 39% for a Layer over a Mix (today's `slabSurface.hlsli` has the
same error) and 34% for a partial cover beneath another on one chain. The normative rule (N4) sums over the joint states
of a closure's chain; it reduces to the product above when no top on the chain is partial. The form keeps a split table
(each Mix and Layer with its weight) and per-closure paths, not flat cover lists. Emission stays per closure, attenuated
at the sample's V and folded into the root after Compose (N8). `MixOver` adds a root Mix split; it is not a plain
concatenation. All fixture cases match the extended enumerated-path reference to below 1e-12, except a covered lobe
over a random context (Jensen gap, 1.1% worst).

### 6.2 Storage

- **Guide targets, every pixel.** Top-interface normal and roughness, diffuse albedo, specular albedo and occlusion,
  emission, motion, identity. They are the module-defined projection of any surface, computed from the kinds' `Shape`
  and albedo. SSR, AO, denoisers and the upscaler read only these. Size as today (36 B).
- **Header, 4 B.** Closure and cover counts, kinds-present bits for classification, flags (domain, simple), layout
  version.
- **Simple pixel.** One isotropic `Slab` closure with no cover is fully recoverable from the guide targets, as closure
  0 is today. It has no record. Bytes and decode cost are unchanged.
- **Record, complex pixels only.** A packed word stream: closures then covers, each `kind id + payload` at the size its
  kind declares (the `Slab` closure and the dielectric cover at 16 B each). The header's bits say what follows, so
  decode reads no more than the pixel has.

Where records live (OD4, measured in OP0, [Materials_Overhaul_Storage.md](Materials_Overhaul_Storage.md)): a
**per-frame record pool**, not a fixed set of per-pixel planes. A program's record size is a compile-time constant.
Each bin's pixel list is in wave-arrival order (one atomic per bin per wave, each wave one 8x4 block), so a pixel's record
address is `binBase + indexInBin × recordSize`, with bin bases from a byte-weighted scan of the bin counts and no
further atomic. Records are stored in **blocks of 32**, word-major inside a block (word *k* of all 32 records together),
and bin bases are aligned to 32 records; record-major writes measured twice as slow. A second target holds the 4-byte
offset for complex pixels. Memory follows what is on screen, not resolution × worst case: SaveLab's pool is at most
about 18 MB where an 80 B per-pixel array would be 143 MB. Any number of closures is storable up to the budget, and a
new kind needs no new plane. Pixels with overlays (§7) take the budget cap as their size. Terrain regions address
records the same way from their own region list. Contributors that write outside the bins allocate from a tail region
with one atomic per wave (compiled in the spike, not yet run).

Measured and rejected: Substrate's adaptive layout, a texture array sized to a per-pixel byte cap. Reads cost the same
as the pool (linear in bytes: 80 B on every covered pixel adds 0.25 ms to SaveLab's deferred pass), writes are no
faster than the blocked pool, and its memory is resolution × cap.

The bit-level layout (layout 7) is [Materials_Storage_Layout.md](Materials_Storage_Layout.md): guide targets keep their
formats, with `Emissive.a` now carrying the diffuse roughness; a simple pixel is one Slab closure with
F90 = saturate(50·F0) and no variant; the record is a shape word, one presence word per split, then payloads (Slab 16 B,
Fuzz 8 B, registered kind 32 B, extra normal 4 B, glint 16 B). Covers have no payload of their own. The V1 payload planes,
`SlabFuzz`, `SlabGlint` and `slab-ext` retire at the cutover.

Not chosen: re-evaluating the material at lighting time from the visibility buffer. Stochastic lighting, reflections
and the denoisers read the surface in several passes, so each would re-run texture sampling.

### 6.3 Classification and lighting

Tile classification reads the headers as now, into classes that specialise the lighting shaders: `simple`,
`small` (up to 2 closures and 1 cover, built-in kinds) and `general` (the budget, any kinds present in the tile). The
kind dispatch stays generated. A class is a permutation, so register pressure in the general class does not reach the
simple one.

### 6.4 Budget and fit

A quality setting gives the per-pixel budget: closures, covers and record bytes (OD5; Substrate exposes the same pair,
closures per pixel and bytes per pixel). The fit reduces a surface to it and is one algorithm on the CPU (compile time)
and the GPU (run-time composition):

1. merge two closures of the same kind under the same cover chain, by the kind's `Merge(a, b, wa, wb)` (area-weighted
   albedos, roughness in α² space, normals averaged with the lost variance widening roughness);
2. fold a cover into what lies beneath it by the layer fit already defined (`SlabCompiler.h`);
3. merge closures of different kinds by projecting each to a `Slab` closure first (`ToSlab`, which preserves the
   directional albedo and the diffuse/specular split at normal incidence), then as in 1.

Every kind must implement `Merge` and `ToSlab`. So any surface reduces to one slab, and the fit always terminates.

Specified in [Materials_Fit.md](Materials_Fit.md) (OP0): merges work within a Mix cluster, match the averaged albedos
after blending, folds use quadrature, and a plan is a list of operations chosen from shape alone. Overlay plans are
source-first so both blend endpoints stay exact.

## 7. Run-time composition

The requirement: two materials that were not compiled together share a pixel. A mesh blends into the terrain it sits
in; a decal or a weather deposit lies over whatever is there.

### 7.1 Semantics

Run-time composition offers exactly the compile-time operators, applied to normal-form surfaces:

- **`MixOver(base, other, w)`**: `other` occupies area fraction `w` of the pixel. Physically, soil, sand or snow covers
  part of the mesh at a scale below the pixel. Base closure weights scale by `1 − w`, the other's by `w`, and the lists
  and cover chains concatenate. This is exact in the sense that compile-time `Mix` is exact: lighting is linear in
  area weight.
- **`LayerOver(base, top, coverage, thickness)`**: `top` is a deposit over the base: a water film, dust, frost, a
  varnish decal. The top's cover summary becomes the outermost cover of every base closure.

There is no run-time parameter interpolation as an operator. Parameter blending happens only inside the fit, by the
kinds' own `Merge`.

What is guaranteed for any pair of materials, including ones never meant to blend:

| Property | Why it holds |
|---|---|
| Energy is conserved | A mixture is a convex combination of energy-conserving closures; covers only attenuate; `Merge` and `ToSlab` are required to keep directional albedo at or below their inputs' weighted mean plus a tested bound. |
| Endpoints are exact | `w = 0` returns the base untouched and `w = 1` the other. Both are branches, not arithmetic. |
| Coverage, alpha and emission are preserved | The fit never touches them (as at compile time). |
| The result is continuous in `w` | Which closures merge is decided from the two programs' shapes and the budget, never from weight values, so a moving blend cannot pop. |
| Raster and path tracer agree | Composition lives in the shared kernel, and world-domain sources exist at ray hits. |

What is not guaranteed, and reported instead: that a merged pair looks like its unmerged mixture (the fit's error is
measured per kind pair in tests, not per material pair), mask correlation between the two materials (assumed
independent), and interreflection between a run-time top and a base beyond the cover model.

### 7.2 Mechanisms

Three ways for a second material to reach a pixel, from cheapest to most general.

**(a) Static reference in the graph.** A graph names another surface as an operand:
`Mix(rock, Input("terrain.surface"), w)`. The input is a **field surface**: a program whose requirements can all be
met from a world position (`Field` domain), registered by its module. The compiler inlines its kernel, or a sample of
its cache, and optimises the pair as one program. The pairing is authored, and the count is programs × the few fields
each names. Use it when a material is designed to blend.

**(b) Overlay sources, composed in the kernel.** A module registers an overlay source: for a sample, it yields an
operator, a weight policy and a normal-form surface. The kernel's `Compose` step applies the registered sources after
the program's own closures are built. Programs are not recompiled per source. A material instance or object opts in
by flag, and pixels without the flag skip the step on a coherent branch. Sources have a domain: `Field` sources (the
terrain, a snow or wetness field) work in every consumer; `Screen` sources (accumulated decals) work at primary
visibility only and say so.

**(c) Caches as surfaces.** A field program may publish a cache of its evaluated surface, and the RVT is one: the
terrain program fitted to one slab, stored as albedo, normal, roughness and F0, and height. A field surface or overlay
source may sample the cache instead of running the program. A source that can write into a cache (a road mesh
splatting into the RVT) blends in the other direction, mesh onto terrain, without touching the terrain's visibility.

### 7.3 Mesh and terrain, worked through

1. **Terrain is a program.** Its layers are instances of layer functions from the library, combined by
   `Mix(…, Parameter)` with weights from the `terrain.layerWeights` input and texture arrays indexed by layer. It yields
   one closure per layer structure, normally one. Layers of a different kind (a wet-mud closure, snow glints) mix
   `Exact` and cost closures only where present. It exports `blend.height`. `TerrainSurfaceToMaterialInputs` and the
   overwrite path go away.
2. **The RVT caches it** (c). Region evaluation and page encoding call the terrain kernel in a `Field` context.
3. **The terrain module registers a `Field` overlay source** (b): at a world position it returns the cached terrain
   surface, the terrain height and its normal.
4. **A mesh instance flagged to blend** runs its own program unchanged. `Compose` then computes the weight from the
   source's policy. The default is a height blend: distance above the terrain, offset by the mesh's `blend.height`
   export when it has one and by the terrain's, so the deposit fills the mesh's crevices first. That is the physical
   picture of loose material collecting around an object. It then applies `MixOver`.
5. **The fit** brings the pixel to budget. Within budget the mesh keeps its own closures and normals, and the terrain's
   closure its own, so the seam shows two materials side by side, not a blend of their parameters. Over budget, the
   terrain closure merges with the nearest mesh closure by `Merge`.
6. **Geometry.** The blend also wants the mesh's shading normal to approach the terrain's near contact. That is a
   property of the source's surface (its closure carries the terrain normal), so it needs no extra mechanism.

Cost: one flag test per pixel of opted-in instances; where the weight is non-zero, one cache sample and one extra
closure. Meshes that do not opt in pay nothing, and no shader is compiled per pair.

Decals use the same step with a `Screen` source: a pass after visibility accumulates decal programs into a per-pixel
overlay (one fitted slab, coverage and operator), and `Compose` applies it. Wetness is a `Field` source with
`LayerOver` and a thin water slab. Porous darkening of the base is a modification of the base's inputs, not a
composition, and belongs in the material's graph as an input (`weather.wetness`).

## 8. Extension points

| Extension | Registers | Notes |
|---|---|---|
| Input | §3.3 | Host and modules. Includes `Surface`-typed field inputs. |
| Custom node | §3.4 | HLSL function, optional CPU twin. |
| Closure kind | Input schema, HLSL implementation of `ISlabClosureKind`, encode/decode with a declared size, `Merge`, `ToSlab`, CPU twin | Per-pixel inputs from the graph. Any number per pixel within the budget. |
| Cover kind | The same for `ISlabCoverKind`, plus the cover summary of a top | Storable; nests. |
| Distribution variant | As today, stored in its closure's payload under a feature bit | Glints lose their private plane. |
| Overlay source | §7.2 (b) | Domain, weight policy, surface. |
| Contributor | A program and its own fetch, or a domain closure with a registered evaluator | `RegisterSurfaceContributor` finally exists, because the kernel is the entry point. Grass can write a coat or a fuzz by registering a program that has one. |

The generic kind tests (GPU against CPU, furnace, sampling, layering) gain `Merge` and `ToSlab` checks: albedo bound,
endpoints, symmetry.

## 9. Authoring and content

- **MaterialX documents are the authoring and interchange form** (§3.0): the standard library for values, `brlib` for
  surfaces and external values. `MaterialGraph` is what they load into, and it also has a builder API (C++, and the C#
  scenario bindings) for importers and tests. Caches store the compiled side (program hash and instance block), not
  documents.
- **Standard library** of graph functions: `OpenPBRSurface`, `GltfMetallicRoughness` and the `KHR_materials_*`
  extensions, `TerrainLayer`, triplanar and parallax addressing, normal blending.
- **Importers produce graphs.** glTF, USD and NIF call library functions. `MaterialDescription` survives only as an
  argument struct to `OpenPBRSurface`, if the importers find it convenient (OD10).
- **SARP.** A Skyrim library with one function per lighting-shader type (default, environment map, glow, parallax,
  multilayer parallax, skin, hair, eye, tree, LOD, land). Vertex colour and vertex alpha become inputs and multilayer
  parallax a real `Layer`. `AssetBridge` and the protocol path call it. The static path lowers offline: caches store
  the graph's program hash and the instance block, and the preprocessor compiles the program set (OD9). The surface
  contract in `Surface.h` becomes the guide targets plus the kernel entry point, changed with BasicRenderer in one
  commit.
- **USD and glTF** materials that carry MaterialX graphs (UsdMtlx networks, `KHR_texture_procedurals`) load through the
  same path as `.mtlx` files.

## 10. Validation

The gate that the slab plan lacked: **fixtures the fixed path could not render.** OP0 defines a fixture set authored as
graphs, each exercising one capability: a three-way `Mix` of different kinds, a `Layer` over a `Mix`, computed UVs with
derivatives, vertex-colour routing, a blended normal, a programmable coverage, a custom node, a field surface, a
run-time `MixOver` and `LayerOver`, an over-budget surface. Each later gate lists which fixtures must pass in which
consumers.

| Tier | What it checks |
|---|---|
| T1 CPU | Compiler stages, canonical identity, layouts, the fit, the f64 reference over the whole language with input fixtures |
| T2 WARP | Generated HLSL against the reference per fixture and slice; record encode/decode; `Compose` and `Fit` against their CPU twins; kind generic tests |
| T3 in-app | Each fixture in deferred, stochastic, forward and path tracer; raster against accumulated path tracing within the Phase 0 tolerances of the slab plan |
| T4 SARP | Scene benchmark: counts exact; program count, bin count, bytes per pixel and pass times from the statistical profiler |

Performance gates, measured on the SARP SaveLab scene and the BasicRenderer fixtures: simple-pixel bytes equal to
today; material evaluation and deferred lighting times no worse than today's fixed path on the same content (the
generated programs do strictly less per pixel, so worse means a binning or storage cost to find); warm load compiles
no shader.

"Within noise of the fixed path" remains a gate only at the cutover (OP5), for content both paths can render.

## 11. Phases

Each phase ends in a gate with recorded evidence. Work inside a phase may be parallel.

| Phase | Work | Exit gate |
|---|---|---|
| **OP0** Decisions and fixtures | Settle §13 and every item of §16. Vendor MaterialX (import side). Write `brlib`: node definitions for the closure kinds, operators and `external`. List the standard-library primitives to implement and those obtained by flattening. Author the fixture set as MaterialX documents. Record today's timings and bytes as the baseline. | Fixtures load in MaterialX's own validator against stdlib + `brlib`; primitive list reviewed; baseline recorded. |
| **OP1** Language and reference | `MaterialGraph` and the MaterialX loader, type and space checking, the primitive value nodes, the provider registry and the declaration-to-provider link with its diagnostics, functions, closure nodes by kind schema. The f64 reference interprets all of it, including `Mix` modes and the normal form. | T1: every fixture evaluates on the CPU; primitive nodes agree with MaterialX's test documents; missing-provider and type-mismatch cases give the stated diagnostics and defaults; operator tests ported from `SlabCompose`. |
| **OP2** Compiler | Canonicalisation, program/instance split and layouts, identity, slicing, coordinate derivatives, coverage classification, the generalised fit with `Merge`/`ToSlab`, reports. | T1: identity is stable under reordering and value edits; layouts round-trip; derivative tests against finite differences; fit error table per kind pair. |
| **OP3** HLSL backend and kernel | Code generation per slice, the generated shader root, the kernel with `HostFetch` by requirement mask, the host's input accessors, instance rows and the constant pool, binding spans by compiler role. Headless only. | T2: every fixture's generated code matches the reference on WARP, per slice. |
| **OP4** Normal-form storage and lighting | Guide projection, header, record format, the pool, generic decode, classification classes, deferred, stochastic and IBL over the generic surface. Visibility-buffer bins by program, so fixture materials run their kernels in-app. `Compose` and `Fit` on the GPU with a synthetic overlay source. The one transitional piece of the plan: the old evaluation's writer (`materialSurfaceWrite.hlsli`) emits the new guide targets and records, so existing content keeps rendering beside the new bins until OP5 deletes it. | T2 round trips; T3 multi-closure fixtures lit in deferred and stochastic; simple-pixel bytes and deferred time at baseline; existing content unchanged within tolerance. |
| **OP5** Cutover | Forward/AVBOIT, deferred hit shading for inline rays, path-tracer hit groups, proxy and coalescing, importers through the library, contributors through the kernel. Delete what §2 lists, including the old evaluation and its writer. | T3: all fixtures in all consumers; raster against path tracer; T4 green with the performance gates; warm load compiles nothing. |
| **OP5c** Boundary cleanup | Dead and copied interfaces out, unversioned contract ids, explicit program hosts, fetch-only bin defines (§11.1). | §11.1. |
| **OP6** Visibility and displacement | The per-material coverage UV set, coverage classes 1 to 3, mask baking and OMMs from compiled coverage, the rich raster sample with a host coverage hook, raster bins and any-hit for class 3, displacement slices, forward keys from programs (§11.1). | Programmable-coverage and displacement fixtures in raster, shadows and rays; imported content is all class 0 to 2; §11.1 per stage. |
| **OP6b** Module runtime and resources | Module resource ownership in ORG and ORGModuleServices ([Module_Resource_Ownership.md](Module_Resource_Ownership.md)), the program runtime into the module, Materials' resources by lifetime class, identity out of the module, the program host as one interface (§11.1). | §11.1; the survey's counts re-measured. |
| **OP7** Run-time composition | Overlay source registration, weight policies and `blend.*` exports, terrain as a program (registered through the module's runtime), the RVT as its cache, the terrain overlay source and mesh blending, decal accumulation. CLod's terrain special cases and the terrain evaluation hooks go; `OldPathCounters` is deleted (§11.1). | The §7.1 properties as tests (energy, endpoints, continuity under an animated weight, raster against path tracer); a SARP scene with blended meshes inside the performance gates; §11.1. |
| **OP8** Open extension | Kind registration with schemas and storage from outside the module, cover and variant kinds stored, providers of all three shapes from another module (the resource-view provider through OP6b's exports), contributor registration as a module API. Grass and hair already run as contributors (OP5 stages 11 and 12). | The external example kind used per pixel in a `Mix`; an example module that supplies one value as a function, one as a resource view written by its own compute pass, and one as a mesh stream, each with its four missing cases exercised; grass with a coat. |
| **OP9** Content | The Skyrim library and SARP's lowering, offline program sets in the preprocessor, cache formats, glTF and USD extensions through the library. SARP binds its surface names and identity through OP6b.4's host hook. | SARP statics and protocol materials render through library graphs; cache trees verified as the preprocessing doc describes; SARP's identity readers unchanged in output. |

Optical extensions (anisotropy, haze lobe, thin scattering medium, subsurface) follow as kind features, each with the
per-feature template of slab plan Phase 6. They no longer need storage or compiler work of their own.

Module portability (the reuse plan's R5, R6 and R10) was not a phase. The kernel and input registry gave the boundary
the reuse plan wanted, but the [module boundary survey](Module_Boundary_Survey.md) of 2026-12-11 found the module's
ownership still on the host's side: the program runtime, every buffer and SARP's identity. OP5c and OP6b fix that before
OP7 and OP8 build on it. A second host remains the proof and can follow OP6b.

### 11.1 After OP5: the module boundary (planned 2026-12-11)

From the [survey](Module_Boundary_Survey.md) and the owner's decisions of 2026-12-11 (its §6; here OD20-OD26). Each stage
leaves the tree building with ctest green, fits a working session or a short series of them, and is checked on the
material baseline scenes and, where it touches the render path, on SaveLab (counts exact, warm load compiles nothing after
a preprocess). Stages within a phase run in the order listed unless "Depends on" says otherwise. OP6 and OP6b may
interleave after OP5c; OP6.3 waits for OP6b.2.

| Stage | Scope | Exit gate | Depends on |
|---|---|---|---|
| **OP5c.1** Dead and copied interfaces | Delete `materials.textures.v1` (module `materialTextures.hlsli`, `host/materials/materials_textures.hlsli`; `MaterialsHostResolveTextureDescriptor` becomes a private helper of the program host). The `materials.debug.v1` hooks become private host code and `materialDebug.hlsli` drops its `MaterialsHost/` include. Generate `materialInputIds.hlsli` from SlabCore's input ids and include it in BasicRenderer's program host (hair's copy follows in a hair-session commit). The contributor surface write moves into the module (`materials.surface.write` built on `MaterialWriteSurfaceTargets`); `Inc/slab/surfaceContributor.hlsli` goes; SARP's `SARPContributorAbiAudit` reads that file for `SURFACE_CONTRIBUTOR_NO_MATERIAL_ROW`, so the audit moves to the module's file in a SARP commit with the bump. One host helper each for the instance lookup and the two-sided flip, used by the four consumers; one declaration list for `DeclareEvaluate` and `DeclareHitEvaluate`. Stale items: `MATERIALS_FORM_MAX_CLOSURES 3`, the `SURFACE_FLAG_SLAB` copy, the comment at `BrModuleHost.cpp:711-713`, `host/materials/README.md`. | Build and ctest; images on the baseline scenes bit-identical to before the stage; grass and hair surfaces bit-identical; no shader includes `materialTextures.hlsli` or `materials_textures.hlsli`. | OP5 gate (stage 14f) |
| **OP5c.2** Explicit program hosts and names to the host | Every shader that includes `materialProgram.hlsli` defines `MATERIALS_PROGRAM_HOST_FILE`; the implicit default goes, and a missing host is a compile error naming the shader (OD25). The tile-classification names (`materials::res::Slab::Tile*`, `PixelList`) move to BasicRenderer. Root constants: each owner (module, CLod fetch and resolve, the program host) declares its range in its header with no literal slot numbers elsewhere, and BasicRenderer static_asserts the allocation. `VISBUF_VOXEL_MATERIAL_BIN_INDEX` moves from CLod's public header to the host; `LIGHT_GRID_FORWARD` moves from CLod's AVBOIT and deep-visibility shaders into `clodHostShade.hlsli`. | Build and ctest; images bit-identical; a test shader that includes `materialProgram.hlsli` without a host define fails to compile with the stated message; no literal root-constant slot outside the owners' headers. | OP5c.1 |
| **OP5c.3** Unversioned contract ids | Rename `clod.material.resolve.v3`, `clod.material.shade.v2` and `oit.fragment.v3` to `clod.material.resolve`, `clod.material.shade` and `oit.fragment`; delete `OIT_FRAGMENT_VERSION`, `OIT_FRAGMENT_EXPECTED_VERSION` and the `#error` (`oitFragment.hlsli:38-43`) and the providers' defines; rename the `sample.*.v1` ids in `FacadeSample.cpp`. Replace the "new id per incompatible change" clause in `ShaderInterfaceService.h:10-16` and `CLodShaderInterfaces.h:9-11` with the rule of OD24: an interface changes in place, with its host implementations in the same commit, and a change of meaning changes a signature so stale callers fail to compile. `IShaderInterfaceService` registration rejects an id ending in `.v` and digits. Per OD26, the C++ services' `kVersion` goes, and `IModuleHost`'s comment says C++ services never cross a DLL (OD27). Untouched: ORG's C contributor ABI (`ORG_RENDER_GRAPH_API_VERSION_2`, `structSize`/`apiVersion`, C service versions), SARP's C headers' versions, `kModuleRootAbiVersion`. Living docs (module READMEs, `docs/lighting.md`, the Transparency CMake comment) follow; stage records keep the names they had. | Build and ctest (the rejection has a test); no `\.v[0-9]+"` interface id in code; images bit-identical. | OP5c.1 (the deleted `.v1` interfaces) |
| **OP5c.4** Fetch-only program-bin defines | Program bins get the fetch's defines, not `PSOManager::GetShaderDefines(0)` (`BrMaterialEvaluation.cpp:339-356`), alongside the rest of cutover defect P3 (Materials_Cutover.md §7). | Shader keys change once: after one preprocess, warm load compiles nothing; a lone program compile time recorded against P3's 6.3 s; images bit-identical. | OP5c.2 |
| **OP6.1** Coverage UV set | `clod.material.raster` changes in place: the host names the coverage UV set per raster material, and CLod decodes that stream for every alpha-test call site (`clusterRasterMesh.hlsl:152`, `visibilityOutput.hlsl`, `VirtualShadowOutput.hlsl`, `AVBOITShade.hlsl`, `AVBOITCapture.hlsl`, `DeepVisibilityOutput.hlsl`, `softwareRaster.hlsl`, `clodRayTracingHits.hlsli`). Class 1 admits the affine UV transform (§16 item 20). The `coverageUvSet` count (`MaterialManager.cpp:907`) becomes an applied key. | A fixture with alpha on UV 1 is correct in raster, VSM shadows, stochastic visibility, inline ray tests and AVBOIT; UV-0 content bit-identical; SaveLab counts exact. | OP5c.3 |
| **OP6.2** Class 2: baked masks and OMMs | The preprocessor bakes class-2 coverage slices into mask textures, which then run as class 1; OMMs bake from the same masks, replacing the description-coverage bake (Materials_Cutover.md stage 10). | Baked fixture against its programmable twin within one texel; OMM-on against OMM-off images equal; class counts reported; imported content is all class 0 to 2. | OP6.1 |
| **OP6.3** Class 3: rich raster sample and coverage hook | `clod.material.raster` changes in place again: CLod hands a raster sample (UV sets on demand, vertex colour, position, instance, time) to a host coverage hook, which the host implements by calling the program's coverage slice (`MaterialsEvaluateCoverageKernel`). Raster bins by coverage program; an any-hit per coverage program; inline queries per §16 item 6 (a baked approximation or a generated switch). The coverage-only kernel for AVBOIT occupancy and capture (Materials_Cutover.md A3). CLod still names no material concept. | Programmable-coverage fixtures in raster, shadows, rays and AVBOIT; class-3 cost reported per program; classes 0 to 2 unchanged in time. | OP6.1, OP6b.2 (class-3 bins are registered through the module's runtime) |
| **OP6.4** Displacement slices | Displacement binned by displacement program; the gate on `MaterialInfo` (`heightMapIndex`, `geometricDisplacementEnabled`, `heightUvSetIndex` in `materials_program_pixel.hlsli` and `ClodHostHasMeaningfulDisplacement`) comes from program metadata. Programs with equal displacement slices share one. | Displacement fixtures in raster, shadows and rays; the displaced panel equal to its stage-4c2 baseline; no program-path read of `MaterialInfo` for displacement. | OP5c.2 |
| **OP6.5** Forward keys from programs; empty steps | Forward bucket and geometry-variant keys follow program metadata (UV sets, vertex colour, alpha test, two-sided; counted but not applied since Materials_Cutover.md stage 10). Empty bin steps go (P1: a GPU-side step list or fewer registered bins). | Forward fixtures within tolerance; SaveLab evaluation at or below programs-off (P1 closed or attributed). | OP6.1 |
| **OP6b.1** Resource ownership in ORG and ORGModuleServices | Per [Module_Resource_Ownership.md](Module_Resource_Ownership.md) as OD21 settles it. Recommended: `ModuleManifest::exports` with lifetime classes, `ModuleBindings::supplied`, kept state keyed by extension id in `GraphHost` (C1); `IModulePublicationService` with BasicRenderer's implementation over its state graph and a default over ORGModuleServices' `StateGraph` (C2). First user: Transparency's `OitAvboitPersistentState` leaves `ProducerPersistentState`. | ORG tests: an unsupplied export is provided by its module, a supplied one by the host, a missing one fails naming module and export; an ORGModuleServices test grows a published buffer while frames run and every frame binds a version it accepted; AVBOIT images and fit behaviour unchanged across a rebuild. | OP5c |
| **OP6b.2** Program runtime into the module | The split in the table below. BasicRenderer's `BrMaterialProgramTable` becomes a host adapter: material-row maps, geometry and consumer variants, pipelines. The module's runtime is handle-based (the host holds instance handles; the module frees an instance after its last handle and the grace period) and publishes its storage through OP6b.1's service. | A headless module test registers programs, binds instances, posts dynamic and per-instance values, publishes and retires them with no BasicRenderer code; `MaterialsModuleOwnBoundaryAudit` green; images bit-identical; SaveLab counts exact, binding times within noise. | OP6b.1 |
| **OP6b.3** Materials' resources by lifetime class | The module exports its surface targets, lookup tables, classification buffers (one set per classification instance the host names), record pool and cursor and program storage, by the classes of the design's §4. BasicRenderer binds the surface exports to `Builtin::Surface::*`, merges its row data into one row-record table published beside `PublishedMaterialState`, and stops making resources under `Materials::` names. `MaterialsHostSurfaceTarget` and `MaterialsHostSurfaceRecordCursor` go. | No BasicRenderer registration of a `Materials::` name; no materials buffer is an `IDeferredBackingResizeClient`; record-pool growth and bin-capacity growth exercised on the stress scene through published versions; SaveLab counts exact, frame time flat. | OP6b.2 |
| **OP6b.4** Identity out of the module | The SARP record (`materialSurfaceIdentity.hlsli`, `MaterialsProgramPixel::record`) and the `sarp.surface.*` names (`SurfaceContract.h:35-42`) leave the module. Identity becomes a host hook or payload (OD22); BasicRenderer implements it from its own row (the `MaterialInfo` identity fields read at `materials_program_pixel.hlsli:772-783` today) and binds the SARP names, keeping their strings, so SARP's code needs no change. `SARPContributorAbiAudit`'s text checks of the slab flag and payload profile follow the identity code to BasicRenderer's host file (a SARP commit with the bump). | `MaterialsModuleOwnBoundaryAudit` rejects `sarp`/`SARP` in the module; SARP SaveLab identity readers (pick, protocol readback) give the same values; images bit-identical. | OP6b.3 |
| **OP6b.5** The program host as one interface | The program host registers as one shader interface with its resource list (as `DeclareCLodShaderInterfaces` does), declared by evaluation, hit evaluation, forward/AVBOIT, the path tracer and ray-hit passes. The storage hooks get module defaults over its own tables, with an inline-block variant for contributors; the host keeps a stable-scene-id hook and a default glint UV hook. One module call registers the module's shader roots (`MaterialsShaders/`, `MaterialsPrograms/`, `MaterialsKinds/`). | The survey's counts re-measured: about 12 hooks, 2 host-made resources, 1 host prefix; images bit-identical. | OP6b.3 |
| **OP7** additions | Terrain as a program registers through the module's runtime. CLod's terrain special cases become host hooks or generic paths: `CLOD_RASTER_FLAG_TERRAIN` and its hit-group contribution `2u` (a host contribution hook), `CLOD_GEOMETRY_FEATURE_TERRAIN`/`PSO_TERRAIN` in the fetch, `VISBUF_REYES_TERRAIN_*`, `clod.material.displacement.terrain`; `CLodMaterialPaletteEntry` becomes an opaque payload. The terrain evaluation hooks (`materials_evaluation.hlsli`, `MATERIALS_HOST_SURFACE_WRITE`, `materialEvaluation.hlsli`, `materialHostSurfaceWrite.hlsli`), the terrain region scan copy (`materialPrefixSum.hlsl`) and `TerrainLayerInfo.glintParameters` go. `OldPathCounters` and `oldPathCounters.hlsli` are deleted (S4). | OP7's gate; no CLod public header names terrain or a host bin; no `MaterialInfo` evaluation field left. | OP6b.2 |
| **OP8** additions | `RegisterContributorProgram` becomes a module API with host-injected providers; the resource-view provider of the example module uses OP6b.1's exports. The external route (OD27): an out-of-tree module reaches these features only through ORG's C contributor ABI, so each feature it needs gets a C form queried through `ORGRenderGraphAPI::QueryService` with an id, a service version and `structSize`: a shader service that compiles the module's HLSL against the host's registered prefixes and interfaces, and answers whether an interface id is present; the root ABI version in `ORGPipelineService` (its reserved field); exports and published buffers as C descriptors. `ORGContributorSample` exercises them. Whether OP8's example module must load as a DLL is OD27's second part. | OP8's gate; if the example loads as a DLL, it registers, compiles HLSL that calls a host interface, and is refused cleanly when its API version or a struct size is wrong. | OP6b.5 |
| **OP9** additions | SARP binds the surface names and implements identity through OP6b.4's hook in its own lowering. | OP9's gate. | OP6b.4 |

**The program runtime split (OP6b.2, OD20).** The module gets what depends only on programs and instances; BasicRenderer
keeps what depends on the material row, the geometry representation or a consumer's pipeline. Pieces are named as in
`src/Integrations/Materials/Programs/BrMaterialPrograms.{h,cpp}`.

| Piece today | Side | Why |
|---|---|---|
| Program registry by content key (`m_programs`, `m_programByKey`, `EnsureProgram`), reference counts, retirement grace and slot reuse (Materials_Cutover.md stage 3a) | Module | Program identity only. |
| Instance rows (`AddInstance`, `AddInstanceUse`, `ReleaseInstanceUse`, in-place reuse) over `MaterialInstancePool` | Module | An instance is a program, a constant block and spans (§5.2): no row, no geometry. Handles replace row-keyed bookkeeping. |
| Storage: `Rows`, `Constants`, `Spans`, `DynamicOffsets`, `Dynamic`, `InstanceRecords`, `Footprints` | Module (Published) | Read only by the kernel's load hooks. |
| Dynamic values (`SetDynamicValue`) | Module stores per instance; the host maps material row to instance | The material row is the host's key. |
| Per-instance values (`SetInstanceValue`, the `(stable scene id, program)` table) | Module | The host supplies the stable scene id through one fetch hook. |
| Footprint readback, feedback offsets, `AwaitingFootprintRows`, displacement texture reports (`ReportDisplacementTextures`) | Module, up to a sink of (texture binding, footprint) | Streaming is the host's sink, as `SetFootprintSink` already is. |
| Record pool and cursor, growth from the demand readback (`RecordPoolWordsFor`) | Module | The policy is the module's (`SurfaceContract.h:52-68`). |
| Bin record words and record bases | Module, given the host's bins | Words come from program metadata; bins are the host's (program, variant) slots, passed in per frame. |
| Program sources and archive (`WriteContentProgramSource`, `MaterialProgramSources`, `RestoreArchivedMaterialProgramSources`) | Module | Generated files under the module's roots. |
| Displacement dispatch generation (`WriteContentDisplacementDispatch`, `BrMaterialDisplacementCase`, `MakeDisplacementDispatchLocked`) | Module | A switch over program cases; nothing geometric. |
| Displacement dispatch activation (`SetBrMaterialDisplacementDispatchActive`, `BrMaterialDisplacementDispatchTarget`) | Host | Tied to which CLod passes displace. |
| Proxy program and instance builder (`EnsureProxyProgram`, `MakeBrMaterialProxyInstance`) | Module | Library program and arguments. Which rows go to the proxy (`BindRowToProxy`: no description, failed, pending) stays host policy. |
| Coalescing (`Coalesce`, `FindFamilyParent`, `MakeFamilyInstance`, family data) | Module, fed per-bin pixel counts by the host | Families are a program rule (§16 item 10). The module remaps instances; the host's row map follows a remap callback (`MoveLiveRow` becomes host code). |
| Pending bindings and compile readiness (`m_pending`, `PendingBinding`) | Split | The module reports program and instance readiness; the host switches a row's binding words when its own pipelines for that program are ready. |
| Material-row maps and binding words (`m_rowInstances`, `m_liveRows`, `m_rowProxies`, `m_bindingWords`, `Bind`, `BindRow`, `UnbindRow`, `RowHasBinding`) | Host | Rows are BasicRenderer's material store. |
| Row records (`BindingEntry{instance, bin, reyesBin, voxelBin}`, `ProxyRows`, `RayHitBins`, `Displacement`, `ForwardBuckets`, `BucketFlags`) | Host, one row-record table | Consumer and geometry variants per row. |
| Geometry-variant bins (`WantVoxelVariant`, `NoteBrMaterialVoxelGeometryRows`, `TakeVoxelGeometryRows`, variant demand readback) | Host | Representation (owner ruling of stage 3f). |
| Bin slot acquisition (`Commit(acquireSlot, releaseSlot, RasterBuckets)`, `BrMaterialBinWasEmpty`) | Host, from the module's live-program list and metadata | Bins are the host's. |
| Forward buckets and flags (`CommitForwardBuckets`, `BrMaterialProgramForwardDefines`, `BrMaterialProgramForwardFlags`, `RegisterBrMaterialForwardPrecompileSlot`, `SetBrMaterialForwardShadingFlags`, `BrSwitchableHostPipelineFlagSets`) | Host | Forward pipelines (A2). |
| Path-tracer program set (`PublishPathTracePrograms`, `BrMaterialPathTraceProgramSet`) and ray-hit bins | Host | Hit groups and the shader table. |
| Per-program defines (`BrMaterialProgramDefines`) | Split | The module supplies the program's defines (`ProgramBinDefines`); the host adds its fetch and variant defines. |
| `ContentProgramProviders` (`br.parallax_*`), `ContentProgramOptions` | Host provides, module consumes | Host inputs are the host's. |
| `BrMaterialProgramsHaveFourClosures`, `GetStats` | Module | Program facts. |
| The program host's root constants (`VISBUF_VOXEL_MATERIAL_BIN_INDEX` 12, `MATERIALS_HOST_PROGRAM_BINDING_ROWS` 18, `MATERIALS_HOST_RAY_HITS_BUFFER` 19; formerly `kProgramBindingRowsConstant`, `kRayHitsConstant`) | Host | Its root-constant range, `shaders/PerPassRootConstants/materialsHostRootConstants.h` (OP5c.2). |
| `OldPathCounters` and its readback | Host until deleted in OP7 | Diagnostics of the old path. |

**Decisions (owner).** OD21 (C), OD22 (a) and OD26 (a) were accepted 2026-12-11 as recommended; the table keeps the options considered. OD27, added the same day when the owner reconsidered OD24 and OD26 for external DLLs, was accepted as (d) the same day; it narrows OD24 and OD26 without reversing them.

| ID | Choice | Recommendation | Blocks |
|---|---|---|---|
| OD21 | Resource ownership: (C) lifetime classes in ORG core plus a publication service in ORGModuleServices; (C') the same in the facade only; (B) keep the bespoke per-module pattern | C ([Module_Resource_Ownership.md](Module_Resource_Ownership.md) §5) | OP6b.1 |
| OD22 | Identity: (a) a host hook the kernel calls after the surface write, with the pixel's context (material row, instance, sample); (b) an opaque host payload carried in instance data | (a): the data is already the host's; no bytes added to instance rows; compiled out for a host without identity | OP6b.4 |
| OD26 | The C++ services' `kVersion` in `IModuleHost::QueryService(id, version)`: (a) drop it with the shader suffixes; (b) keep it | (a): every module and host compile together, as the shader ids do; the id-keyed lookup stays | OP5c.3 (the last item only) |
| OD27 | Accepted 2026-12-11: (d), with (i) for OP8 (added 2026-12-11, survey §4.1). Versioning with external DLLs in view: (a) per-contract versions everywhere; (b) no versions anywhere; (c) one top-level version over the whole external surface; (d) two boundaries: the C contributor ABI keeps one API version plus `structSize`/`apiVersion` and C service versions; C++ module interfaces and shader contracts are source contracts with no hand versions and never cross a DLL as binaries; a future C++ DLL loader would check a generated build identity. Second part: (i) OP8's example module stays in-tree; (ii) it loads as a DLL through the C ABI, which pulls the C shader service into OP8 | (d): it versions what a loader can check and nothing else; hand versions on C++ classes cannot catch STL or toolchain drift, and on HLSL they repeat what the compiler checks. (i): no module needs the DLL route yet; the C forms land with the first one that does | OP5c.3 (wording only), OP8 |

## 12. Substrate as a reference

| Substrate (public documentation, SIGGRAPH 2023) | Here |
|---|---|
| Slabs with horizontal, vertical and coverage operators | Same operators, kept from the slab plan. No `Add`. |
| Parameter blending as an option on a horizontal blend | `Mix(…, Parameter)`, and the same rule inside the fit. |
| Closures per pixel and bytes per pixel as project budgets, with compile-time simplification | Per-quality budget; the same fit also runs on the GPU for run-time composition. |
| Adaptive GBuffer with simple, single and complex tiles | Header plus record; `simple`, `small`, `general` classes. Records in a pool addressed from the visibility bins, which a visibility-buffer renderer can do and a rasterised GBuffer cannot. |
| Blendable GBuffer: one closure, fixed size | The `SurfaceLite` slice and the simple pixel. |
| Material graph compiled to HLSL per material, analytic derivatives for Nanite | Per program by structure, with instance data separated; forward-mode derivatives for coordinates only. |
| DBuffer decals blending parameters | `Screen` overlay source composed by `MixOver`/`LayerOver`. |
| RVT for landscape, sampled by meshes to blend | The RVT as the terrain program's surface cache; blending as surface composition, not parameter reads. |

## 13. Decisions needed

| ID | Decision | Recommendation |
|---|---|---|
| OD1 | GPU program form | Generated HLSL per program for every consumer. |
| OD2 | Interpreter for the long tail | None. Coalescing and proxies cover uncompiled and rare programs. Revisit only if OP5 measures a bin-count cost coalescing cannot remove. |
| OD3 | Deferred surface: stored closures or re-evaluation | Stored, in normal form. |
| OD4 | Record placement | Per-frame pool addressed from the visibility bins, in word-major blocks of 32 records. Measured against a texture array in OP0 (§6.2). |
| OD5 | Default budget | High 4 closures, 2 covers, 96 B record; medium 2 and 1, 48 B; low `SurfaceLite` (1 and 0), 36 B. Set in OP0 from the fit error table and the record formula of [Materials_Storage_Layout.md](Materials_Storage_Layout.md): 4n + 16 per Slab + 8 per Fuzz + 32 per registered kind + 4 per extra normal + 16 per glint. |
| OD6 | Guide targets | Keep today's formats and meanings (top interface), owned by the module. SARP's contract becomes these. |
| OD7 | Inline ray consumers | Deferred hit shading through the visibility bins. |
| OD8 | Run-time composition | Operators on the normal form in the kernel (§7.2 b), plus static field references (a) and caches (c). No pair compilation, no parameter-lerp operator. |
| OD9 | Where content lowers to graphs | Offline for static content (cache holds program hash and instance block); at load for protocol materials, against a precompiled program set. |
| OD10 | `MaterialDescription` | Demoted to an argument of a library function. Importers may build graphs directly. |
| OD11 | CPU twins | Required for built-in nodes and kinds. Optional for registered ones, which are then checked against the path tracer and reported as such. |
| OD12 | Surface algebra | `Mix`, `Weight`, `Layer` only. |
| OD13 | Language basis | MaterialX's standard library as the value-node vocabulary and MaterialX documents as the authoring form; our own surface nodes as a MaterialX library (`brlib`); our own compiled IR and code generation. Not MaterialX's shader generation, not MDL. |
| OD14 | MaterialX dependency | A submodule pinned to a release tag, building `MaterialXCore` and `MaterialXFormat` only, import side only (importers, tools, preprocessor). Never in SlabCore's compile or run-time path. Not a binary dependency: no Windows archives were visible on the release page. |
| OD15 | External values | One declaration node with a default and a missing policy; three provider shapes (function, resource view, geometry stream) behind one accessor contract (§3.3). |
| OD16 | Default missing policy | `default`, silently in release, with diagnostics at link and instance registration and a debug view for sample-time misses. `required` is opt-in per declaration. |
| OD17 | Code generation | Our compiler emits HLSL for DXC. MaterialX's pattern-node function bodies are imported at build time into a checked-in generated library (§4.3). MaterialX's generators and Slang are not on the generation path. |
| OD18 | Cover groups | The normal form holds exclusive cover alternatives per layer (§6.1), so a `Mix` in a top costs covers, not copies of the bottom. |
| OD19 | Overlay sources have a static shape | A source declares the closures and covers its surface can have (typically one slab). The fit plan for (program, source) is then computed at compile time and the GPU only executes it (§16, item 9). |
| OD20 | Program runtime ownership (survey R1) | Accepted 2026-12-11: only the shared, representation-free machinery moves into the module; BasicRenderer keeps building the pipelines (fetch and geometry variants, forward, ray-hit and path-tracer consumers) and what they need. The split is in §11.1. |
| OD21 | Module resource ownership (survey R2) | Accepted 2026-12-11 (option C): lifetime classes (Frame, Persistent, Published, Imported); exports, host-supplied overrides and kept state in ORG core; content-sized resources published through a module publication service over the host's state graph ([Module_Resource_Ownership.md](Module_Resource_Ownership.md)). |
| OD22 | Identity (survey R3) | Accepted 2026-12-11: the SARP record and `sarp.surface.*` names leave the module, as a host hook the kernel calls after the surface write with the pixel's context (material row, instance, sample); compiled out for a host without identity. |
| OD23 | CLod coverage (survey R4) | Accepted 2026-12-11: first the per-material UV set (OP6.1), then the rich raster sample with a host coverage hook (OP6.3). `clod.material.raster` changes in place; no `.v2`. |
| OD24 | Contract ids carry no version (survey R5) | Accepted 2026-12-11: interfaces change in place with their host implementations in the same commit; the `.vN` suffixes, the OIT version check and the "new id per incompatible change" rule go (OP5c.3). Format and cache versions stay. Amended and accepted 2026-12-11 (OD27): this covers source contracts only (shader ids, include prefixes, HLSL functions); a change of meaning must change a signature so stale callers fail to compile; an external module that uses host shader interfaces compiles its HLSL through the host. |
| OD25 | Smaller boundary items (survey S1-S5) | Accepted 2026-12-11: the dead textures and debug interfaces are deleted; every shader names its program host; the tile-classification names go to the host; `OldPathCounters` is deleted in OP7; program bins get only the fetch defines, with P3. |
| OD26 | C++ service versions | Accepted 2026-12-11: `kVersion` leaves `IModuleHost::QueryService` with the shader suffixes (OP5c.3); format, cache and module root ABI versions stay. Amended and accepted 2026-12-11 (OD27): C++ module interfaces never cross a DLL boundary; the binary boundary is ORG's C contributor ABI (and SARP's C headers), which keeps its single API version, `structSize`/`apiVersion` and C service versions. A C++ DLL loader, if one is ever wanted, checks a generated build identity, not hand versions. |
| OD27 | Versioning with external DLLs in view (survey §4.1) | Accepted 2026-12-11 (option d; OP8 example stays in-tree): two boundaries, as OD24 and OD26 now read; OP8's example module stays in-tree, and the C forms of the services (shader compilation against host interfaces, root ABI version, exports) land with the first out-of-tree module (§11.1). |

## 14. Risks

| Risk | Where | Mitigation |
|---|---|---|
| Many small bins make evaluation dispatch-bound | OP5 | Measured low in OP0: SaveLab yields about 11 programs, the top two carry 83% of pixels, a near-empty bin costs about 11 µs, an empty one nothing. Coalescing by pixel threshold; bin count and steps under 64 pixels in the T4 report from the first cutover run. |
| Record pool writes are slow when record-major | OP4 | Measured in OP0: the blocked word-major layout brings them to or below the texture array's. Read locality measured equal to the array (risk retired). |
| Generated shader count and compile time | OP3, OP9 | Structural identity, offline program sets, proxy rendering, counts in `slab.report`. |
| Derivative code inflates coordinate-heavy programs | OP2 | Gradients only for coordinate subgraphs; cost reported per program. |
| Run-time `Fit` register pressure in every kernel | OP4, OP7 | `Compose` and `Fit` compile out of kernels with no overlay source and no over-budget program; the over-budget case is a compile-time fit. |
| Class 3 coverage spreads through content | OP6 | Baking to class 2 by default; class counts reported; importers never emit class 3. |
| The big cutover (OP5) hides regressions | OP5 | OP3 and OP4 are complete and tested headless first; cutover compares against the fixed path on content both render. |
| Corrections mask regressions, as in the slab plan | All | Differences from baseline are attributed, against the f64 reference or the path tracer. |

## 15. Coverage of the gaps doc

| Gaps doc | Answered by |
|---|---|
| §5.1 compiler with a GPU target | §4, §5.1, §5.3 |
| §5.2 program-derived instance layouts | §4.1 stage 3, §5.2 |
| §5.3 open value inputs | §3.3 |
| §5.4 custom nodes and functions | §3.4 |
| §5.5 general composition at run time | §6.1, §7 |
| §5.6 closure storage | §6.2 |
| §5.7 compiled visibility, displacement, transmission | §3.6, §5.3 (AVBOIT), §5.4, §5.5 |
| §5.8 extension at every level | §8 |
| §5.9 a reference | §10; the path tracer runs the same kernels |
| §5.10 authoring above `MaterialDescription` | §9 |
| §6 code generation or interpreter | OD1, OD2 |
| §6 storage contract | OD3, OD4, OD5 |
| §6 host and run-time inputs with a generic fetch | §3.3: requirement masks |
| §6 `MaterialDescription`, `AssetBridge`, caches | OD9, OD10 |
| §6 which tests replace "within noise" | §10: the fixture set |
| §6 V1 targets | OD6 |

## 16. To settle in OP0, before implementation

A review of this plan on 2026-12-08 found the items below underspecified. Items 1 to 4 can change the design and come
first. Each ends OP0 as a section of the language reference, a measurement, or an amended section here.

| # | Item | Why it matters | How to settle it |
|---|---|---|---|
| 1 | **Normal-form specification.** The flattening of §6.1 with cover groups, interreflection `g` inside a group, mask correlation between a top's weight and a bottom's, and worst-case counts. | Kinds, storage, the fit and run-time composition all rest on it. Today's lighting handles single-cover chains only. | Write it as a normative section with the equations; prove it against `SlabCompose`'s enumerated paths on the multi-closure fixtures before any GPU work. |
| 2 | **Program census.** How many distinct programs real content produces under the proposed canonicalisation, and how visible pixels distribute over them. | OD1, OD2 and coalescing assume a few dozen programs carry almost every pixel. The bin dispatch cost per program is unmeasured. | Run the existing lowering and a canonical hash over the SARP SaveLab statics and the glTF and USD fixtures; histogram pixels per program from a capture. Measure the cost of one near-empty bin in today's evaluation chain. |
| 3 | **Storage spike.** Record pool against a texture array, with synthetic records in today's renderer. | The deferred pass is DRAM-bound, and the pool's locality is the plan's least proven performance claim. Record sizes freeze in OP2. | A throwaway branch: write 16 to 80 B records for a chosen fraction of pixels both ways and time deferred and stochastic reads with the statistical profiler. Also confirm the pixel-list order the address computation assumes, and how contributors and terrain regions get addresses. |
| 4 | **Programs created at run time.** Generated sources appear when a material streams in, but the shader store's keys cover the include-prefix table, which must not change mid-run, and the kind dispatch is generated before anything compiles. | Decides whether run-time code generation is a file under a fixed root, a virtual source, or restricted to the preprocessor. | Read the shader store and `PSOManager` paths for generated includes; decide the form and the async compile and proxy hand-off; state what a registry change (a new provider or kind mid-run) invalidates. |
| 5 | **Animated and per-object parameters.** Skyrim content animates UV offsets, alpha and emissive through controllers, and objects may override material values. | The instance layout (§4.1 stage 3) assumes edits are rare. A per-frame rewrite of constant blocks through the journal may be too slow, and per-object values need a home that is not the material's block. | Inventory what SARP animates today and how it publishes it. Define slot classes: material constant, per-frame dynamic (a separately published small buffer), per-instance (instance data provider). |
| 6 | **Ray consumer inventory.** Every pass that traces, whether it needs coverage only or a full surface, and whether it uses inline queries or hit shaders. | Deferred hit shading (OD7) restructures each inline consumer. Programmable coverage (class 3) cannot run inside an inline query loop. | A table of consumers from the code (reflections, CLod ray hits, shadow and stochastic visibility rays, the path tracer). Rule for class 3 in inline queries: a baked approximation, or a generated switch over the few class-3 programs present. |
| 7 | **Bit-level storage layout.** Guide target formats, header bits, per-kind record layouts, and exactly which `Slab` closure is "simple". | The simple pixel must be recoverable from the guide targets alone, and the current targets may not hold F90 or diffuse roughness. | Write the layout section with precision bounds, as `SlabStorage.h` documents today's. Follows item 3. |
| 8 | **Derivative rules.** Gradients through a texture sample (dependent reads), through `branch`, and for integer and boolean values; iterative techniques. | Dependent UVs (parallax, distortion) need a stated approximation. MaterialX graphs have no loops, so parallax occlusion mapping cannot be a subgraph. | Rule: a sample's result carries no gradient unless its node provides one, so a dependent read filters with the gradients of its non-texture terms. Iterative techniques are custom nodes that take a texture handle, which means handles are values the instance layout must carry through to node arguments. |
| 9 | **Fit plans.** The merge order for a program over budget and for each (program, overlay source) pair, and the `Merge` and `ToSlab` mathematics for the existing kinds (`Slab`, `Fuzz`, the glint variant, the dielectric and fuzz covers). | Continuity in the blend weight (§7.1) requires the plan to be shape-only. The kinds' merge rules do not exist yet. | Specify the plan as compile-time data. Derive each kind's rules with their albedo bounds in the reference first (OP2's fit error table then measures them). |
| 10 | **Coalescing rule.** What "a subset of another program" means. | General graph subsumption is not tractable or needed. | Define it on optional inputs: two programs coalesce when they come from the same graph with different sets of optional inputs connected, and the absent ones have neutral defaults. Library functions declare which inputs are optional. |
| 11 | **Texture streaming feedback.** What generated code reports for each sample, with computed coordinates, explicit levels and array indices. | Streaming is per material and per fixed slot today (`materials.textures`). | Extend the feedback contract to span roles; state the cost per sample and whether coverage-slice samples report. |
| 12 | **MaterialX mapping details.** Which inputs are `uniform` (program) and which are instance data; texture coordinate origin (1.39.6 unified it across targets); colour-space and unit attributes; `geompropvalue` names to mesh streams; tokens and UDIMs; node versions and the upgrade policy for the pin. | These decide whether a document from another tool renders the same here. | A mapping table in the language reference, with one fixture per row. |
| 13 | **Numeric semantics.** Precision of values (float or half per type), division by zero, NaN and negative-base rules where the current graph and MaterialX differ. | The f64 reference, the generated HLSL and imported functions must agree at the edges. | State MaterialX's behaviour as the rule and list the exceptions kept from `SlabGraph` (for example `Divide` returning 0). |
| 14 | **Debug outputs.** The mip, parallax and RVT debug fields that live in `MaterialInputs` today. | They disappear with the struct. | Named debug taps: a compile variant of a program that routes a chosen value to the debug target. Decide whether that is a program variant or a separate slice. |
| 15 | **Performance fixtures.** | The fixture set of §10 checks capability, not cost. | Add a heavy graph, a many-program scene and a blended-terrain scene to the baseline, each with a budget. |
| 16 | **Program selection in the path tracer.** CLod picks a material per cluster (descriptor word 15 and the portal base, through an unbounded palette), and DXR picks a hit group per instance and geometry. A per-program hit group cannot be reached through those offsets alone. | §5.3's "hit group per program" needs a mechanism. | Settled (findings doc): after `HitObject::TraceRay`, look up the cluster's program, call `HitObject::SetShaderTableIndex` (present in the vendored DXC; path tracing is `lib_6_10`), `MaybeReorderThread` on the program, `Invoke`. The state object is rebuilt in the background when programs change (no `AddToStateObject` in the RHI). Not yet run on hardware. |
| 17 | **Budget arithmetic.** OD5's 80 B record does not hold 4 closures and 2 covers at 16 B each (96 B), before per-closure area weights, normal indices, the basis table and the cover groups' fractions and parents. | The budget presets and the fit error table rest on real record sizes. | Size the record's fixed parts in item 7, then set OD5 from them. |
| 18 | **Emission under covers.** The root holds one emission, but a bottom's emission is attenuated by the covers above it. | The normal form must say where that attenuation happens. | In item 1: per-closure emission attenuated at light time, or folded into the root at normal incidence when flattening. |
| 19 | **History reads.** Records live in a per-frame pool. A temporal pass that reads last frame's surface would need the previous pool. | Decides whether the pool is double-buffered. | Inventory temporal readers with item 6. Proposed rule: history reads use the guide targets only. |
| 20 | **Coverage class 1 with UV transforms.** Imported alpha-tested content commonly carries an affine UV transform (`KHR_texture_transform`, Skyrim UV offset and scale). | Without it, most such content falls to class 2 and is baked. | Admit an affine transform from instance constants in class 1. |

Items 16 to 20 were added in the review of 2026-12-08.

## 17. Status

**Gate harness (from OP6b.4).** SARP's `scripts/materials_gate.py` runs a stage's checks and prints one line per check, with a JSON summary and a non-zero exit code when a check fails. Steps, run in the order given: `build` (targeted, `--targets`), `deploy`, `full-build` (`build.cmd 16 all`, once per stage), `ctest` (the standard filter), `preprocess` (SaveLab), `demo` (`MaterialBaselines` exact, with and without reflections, and the `Program*` and `ResizeSurface` scenarios with publication validation; captures compared with the reference set), `savelab` (shader store line, objects, programs, rows, coalescing, error signatures, the statistical profiler's times for `--passes`, and the `surface.pick` records at the `--picks` pixels; `--sides pre,post,pre,post` interleaves) and `hdr-noise` (baselines pre, post, pre, post, compared pairwise). The comparison rules are the script's `RULES`: surface targets byte-identical except identity, whose packed family/payload/flags word must still match exactly; `surface.pick` records equal (the material table index only warns); a SaveLab error kind not in the reference fails unless a pre launch of the same run logged it too (launch state); raster HDR mean relative difference at most 1% (tile_max is launch state and only reported); path traced tile_max at most 0.01; interleaved timing fails when every post launch is more than 3% above every pre launch. The reference set (`build/materials_gate/reference/current`) is written by `demo savelab --update-reference` from the committed tree; the pre side (`pre-snapshot`, then `--side pre` or `--sides`) points the deployed and runtime shader trees at a kept bundle by junctions and always restores them (Materials_Cutover.md section 7, W12). A stage gate is usually: at stage start `pre-snapshot` (and `demo savelab --update-reference` if the reference is older than HEAD); at the end `deploy preprocess` after shader edits, then `full-build ctest demo savelab --sides pre,post,pre,post`, and `hdr-noise` once per phase. Since OP6b.5: a demo `[error]` fails its scenario unless the reference launch of that scenario logged the same signature (`demo_errors.json`), then it warns; the demo's compiles are their own line ("demo compiles": the unpreprocessed demo compiles the shaders a stage changed on first use), which fails when one run compiles an artifact twice; SaveLab errors are judged after every launch, so a post error any pre launch of the run also logged warns.

| Phase / item | State | Notes |
|---|---|---|
| §13 decisions | Accepted as recommended, 2026-12-08 | OD5's numbers set 2026-12-09 from items 7 and 17. |
| Items 4, 5, 6, 11, 14, 16, 19 | Settled 2026-12-08 | [Materials_Overhaul_OP0_Findings.md](Materials_Overhaul_OP0_Findings.md) has the rules and its "Changes to the plan" table. Open: `SetShaderTableIndex` on hardware; a census of the controllers in SaveLab content. |
| OP0 MaterialX, `brlib`, fixtures | Done 2026-12-08 | Submodule `ThirdParty/MaterialX` v1.39.6, built by `cmake/MaterialX.cmake` (Core and Format only, option `BASICRENDERER_WITH_MATERIALX`; MaterialX's own CMake is not used). `brlib` names are `br`-prefixed (`brsurface`, `br_mix` with MaterialX's `bg`/`fg`/`mix`, `br_weight`, `br_layer`, `br_external`, `br_slab`, `br_fuzz`, `br_material`); covers have no nodes, they are what a Layer's top makes; glints are a `br_slab` feature; only `blend_height` is exported so far. 15 fixtures pass `MaterialsMtlxFixtureTests` (stricter than `validate()`: every node must resolve), two rejection tests. For §4.3: the import must also translate `genglsl/lib/mx_math.glsl`; `transform*` nodes become compiler rules; `hextilednormalmap` and `heighttonormal` belong to our texture work. |
| Items 1, 18 (normal form) | Done 2026-12-08 | [Materials_Normal_Form.md](Materials_Normal_Form.md) rules N1-N11; `SlabNormalForm.h/.cpp` and `SlabNormalFormTests` (15 tests) in SlabCore. Changes §6.1 (note there), §7.1 (MixOver as a root split; order Compose, fold emission, Fit), §6.4 and item 9 (merges on Mix siblings re-resolve `g`; fit error measured against enumerated paths), item 7 (record carries the split table and paths). Open: per-closure occlusion under MixOver, complementary masks, GPU form of the state sum (OP4), per-closure normals. |
| Item 2 (census) | Done 2026-12-08 | [Materials_Overhaul_Census.md](Materials_Overhaul_Census.md). Programs: SaveLab 11 (lower bound: host-side changes after load not counted), Bistro 7, Zorah 5, USD trees 2, fixtures 11. One SaveLab frame: 1,044 materials, base+normal 64.9% of pixels, masked foliage 18.1%, terrain 8.6%. OD1 and OD2 hold. Changed §4.1 stage 3 (endpoint rule narrowed), §4.2 (threshold), §14. Tools in the scratchpad. |
| Items 8, 12, 13 (language reference) | Done 2026-12-08 | [Materials_Language_Reference.md](Materials_Language_Reference.md): input classes (connected, provider-bound, binding, static, material constant); MaterialX UV origin inside graphs with the flip at `texcoord` and sample, cancelled by the compiler; colour spaces and units resolved at load or as static decode; no UDIM or sequences; float32 values, `SlabGraph`'s total-and-finite exceptions kept and extended; analytic forward-mode derivatives in every consumer, a sample's result has none, three-point only for pure nodes. 11 fixtures added (26 total, all valid). For §4.3: the importer must turn `dFdx`/`dFdy` in `mx_aastep` into gradient parameters, rewrite matrix products for row-major and keep GLSL `mod`. `br_material.alpha_cutoff` is no longer `uniform` (Skyrim animates it). Trap: MaterialX's `geomcolor` returns 0 when missing, so importers wanting white use `geompropvalue "color0"` with a default. The reference's §4 lists further plan edits, to apply when OP1 starts. |
| Items 9, 10 (fit, coalescing) | Done 2026-12-08 | [Materials_Fit.md](Materials_Fit.md); `SlabFit.h/.cpp`, `SlabFitTests` (about 22 s). Coverage and U exact in every row. Albedo error: opaque merges in a Mix 0.002-0.10; two different covers 0.25-0.64; folds 0.2-0.5. Plans identical across weights; continuity tested. OD5: 4/2 fits every fixture with no operation; keep 1 cover at medium; bytes wait on item 17. Open: fold roughness default, fuzz+coat merges, `Merge`/`ToSlab` for registered kinds, GPU encoding of plans, whether an inexact coalescing should use the proxy. |
| Items 3, 15, baseline | Done 2026-12-09 | [Materials_Overhaul_Storage.md](Materials_Overhaul_Storage.md). Baseline (statistical profiler): SaveLab stochastic 1711x1048 eval 1.02-1.04 ms, deferred 0.278 ms; demo 2560x1600 eval 0.65 ms (fixtures), 1.74 ms (stress panel); about 43.8 B written per covered pixel. OD4: pool in blocks of 32 (§6.2). Performance fixtures defined (heavy graph, many programs, blended terrain) with budgets. Spike patch in the scratchpad (`storage_spike.patch`), reverted from the tree. Open: a terrain-heavy SaveLab baseline (the region pass did not run), the contributor tail path unmeasured. |
| Primitive list review | Done 2026-12-09 | The pbrlib value helpers (`artistic_ior`, `blackbody`, the roughness and hair absorption helpers) output values, not closures: reclassified as primitives (96 primitive names, 48 flattened, 28 excluded). `geompropvalueuniform` (filename, string) resolves at instance registration as a binding, not as static code, so per-mesh values do not split programs. Noise, `splitlr`/`splittb` and `normalmap` carry derivative and provider requirements (language reference §3). |
| Items 7, 17 (layout, OD5 bytes) | Done 2026-12-09 | [Materials_Storage_Layout.md](Materials_Storage_Layout.md); `SlabRecord.h/.cpp`, `SlabRecordTests`. Simple-pixel texels bit-identical to today apart from `Emissive.a`; decoded records light within 0.41% (limit 1%). OD5 set (§13). Fit gains two last-resort operations (drop the variant, then `ToSlab`), so any cap of 20 B or more is reachable. Coated pixels cost 32 B more than today (SaveLab has none). §6.3: the small class also needs no registered kind and at most one extra basis. Open: GPU twin (OP4), compact 8 B grey-coat payload, more than 4 closures. |
| OP0 | Done 2026-12-09, except the terrain-heavy baseline | Exit gate met: fixtures validate against stdlib and `brlib`, primitive list reviewed, baseline recorded. The terrain-heavy SaveLab baseline is due before OP4's storage work. Each OP0 document's "changes to the plan" sections not yet folded into the plan text are applied when the phase that uses them starts. |
| OP1 stage 1 (graph, validation, providers, reference) | Done 2026-12-09 | [Materials_Graph_IR.md](Materials_Graph_IR.md). `MaterialGraph` beside `SlabGraph` in SlabCore: a node table generated from the pinned MaterialX and `brlib` (510 rows), validation, the provider registry and link with the §3.3 diagnostics, and the f64 reference (`MaterialReference`) over every primitive and the normal form. `MaterialGraphTests` 6/6, `MaterialReferenceTests` 16/16. Decided: geometric nodes and `geompropvalue` are declarations bound to built-in providers (one link path); the Screen-in-coverage rule belongs to the link; Parameter mode merges with `MergeClosures`; values carry identity so shared masks stay correlated (N6). Open: `SlabGraph`'s placement rules (Fuzz only on a Layer top, registered kinds only on the base) reject two fixtures; golden values from MaterialX's renderer; the hex-tiled and height-to-normal nodes return defaults until OP3. |
| OP1 stage 2 (MaterialX loader) | Done 2026-12-09 | `ORGMaterialsMtlx` (`include/Materials/MaterialsMtlx.h`, `src/mtlx/`), import side only: loads with stdlib, pbrlib and `brlib` as the data library, upgrades (1.38 reads as 1.39), expands definitions implemented by node graphs, registers document kinds and `brhlsl` custom nodes, converts colours to lin_rec709 and units to the definition's (else metres), resolves filenames (UDIM and sequences take the image default). Standard surface shaders load as small stand-in graphs until OP9's library functions. The reference lifts `SlabGraph`'s placement rules (Fuzz and registered kinds anywhere a closure may be); the render path keeps them until OP5. Kind values are clamped at the closure boundary (wide-gamut colours can convert to negatives). `normalmap` made total (language reference §2.3). Tests: `MaterialsMtlxLoadTests` 12/12; `MaterialsMtlxTestSuite` evaluates 616 outputs of 79 MaterialX test-suite documents, all finite (11 suite documents have upstream format errors and are reported, not failed). |
| OP1 | Done 2026-12-09, gate partly | Met: every fixture evaluates on the CPU; missing-provider and type-mismatch diagnostics; operator tests ported. Not met: golden values from MaterialX's own renderer (the suite check is load-and-finite only); the float32 twins are hand ports until OP3's import; `hextiledimage`, `hextilednormalmap`, `heighttonormal` return defaults until OP3. |
| OP2 stage 1 (canonicalise, split, identity, slices, coverage classes) | Done 2026-12-09 | [Materials_Compiler.md](Materials_Compiler.md); `MaterialProgram`, `MaterialCompiler` in SlabCore. Tests: `MaterialCompilerTests` (identity stable under reordering, renaming, value and texture edits; changes on structure), `MaterialCompilerFixtureTests` (every fixture compiles and evaluates equal to its source at f64), `MaterialCompilerTestSuite` (477 of 478 MaterialX suite value graphs, 294 distinct programs). The 28 fixture materials are 28 programs. Decided: a binding role is one texture view (file, sampler, colour space); one slot per source occurrence; the endpoint rule is narrow (§4.1 stage 3 as amended); identity excludes inlined function versions and unbound names, which are per-material dependencies that trigger recompiles; class 1 admits uniform coverage without a texture and factors, transforms and cutoffs from any slot class, class 2 excludes per-frame and per-instance values. Open: a literal folded from a fallback returns as a slot on recompile (one more round reaches a fixed point); provider aliases such as `st` not yet treated as UV sets; class 1 records a UV transform's presence, not its matrix; no program store yet. |
| OP2 stage 2 (derivatives, fit, reports) | Done 2026-12-09 | `MaterialDerivatives` (a gradient rule per canonical node; duals only where a consumer's backward cone meets a seed's forward cone; 5164 random points against central differences, worst 2.6e-7), `MaterialFitCompile` (fit plans per OD5 preset, SurfaceLite as the 1/0/36 B fit, overlay plans with endpointExact, `DropVariant` and `ToSlab` as last resorts, record bytes by layout 7, errors measured against the unfitted form), `MaterialReport` (text and JSON) and the `MaterialsCompileReport` tool. Presets and overlay shapes enter identity; plans do not. Stage-1 open items fixed (static literals marked in the canonical graph; `st`-style aliases are UV sets). All 28 fixture materials fit every preset. Open: parameter-mode mixes over-counted in the stage-1 shape; merges do not yet blend per-closure normals or glint values; the USD importer must register `st`; no program store. |
| OP2 | Done 2026-12-09 | Gate met: identity and layouts (stage 1 tests), derivatives against finite differences, fit error table per kind pair (`MaterialFitCompileTests`, worst 0.49 for fuzz over coat at grazing angles). |
| OP3 stage 1 (MaterialX node import) | Done 2026-12-09 | `tools/MaterialsNodeImport.py` (Python, `--check`) writes `shaders/include/mxStdlib.hlsli` (82 nodedefs, 35 node names; only reachable helpers), `mxStdlibDispatch.hlsli` and `SlabCore/src/MaterialNodeImport.inc`. The same source compiles as C++ against `MaterialHlslTypes.h` and replaces the hand ports. `dFdx`/`dFdy` become explicit gradient parameters; `mod` keeps GLSL semantics; two patches (total `normalmap`, `aastep` at zero footprint is a step). Smoothstep, creatematrix and transformmatrix stay f64 rules. Tests: `MaterialsNodeImportCheck` (generated files match the tool), `MaterialsNodeImportGpuTests` (WARP against the C++ twin, edge inputs included, worst 0.58 of tolerance); old and new reference agree within float32 rounding. GPU-against-twin tolerance is 1e-5 absolute + 1e-5 relative. MaterialX golden values still unchecked. |
| OP3 stage 2 (code generation, kernel) | Done 2026-12-09 | [Materials_Codegen.md](Materials_Codegen.md). Backend `MaterialHlsl` in SlabCore (one function per slice, duals per the derivative plan, imported functions via `mxStdlib`); generated files `MaterialsPrograms/p_<hash>.hlsli` written once by `MaterialProgramSources`; kernel skeleton `materialKernel.hlsli` and host interface `materialProgram.hlsli` (Compose and Fit stubbed for OP4/OP7); `MaterialInstancePool` packs rows, constant blocks and spans by role. Gate T2 on WARP: `MaterialsCodegenGpuTests` 54/54 (all 28 fixture materials, every slice; worst 3.0e-6 surface, 6e-7 gradients) and `MaterialsCodegenTestSuiteGpuTests` (477 MaterialX suite value graphs, worst 4.6e-5 in noise). Reference fixes folded into the language reference §2.6. Instance rows carry 24 stream-presence bits. Open: BasicRenderer's host file, GPU Fit and SurfaceLite fit, N6 Shannon expansion in generated code (a generator error for now), file eviction, field surfaces unexercised. |
| OP3 | Done 2026-12-09 | Gate T2 met. |
| OP4 stage 1 (layout 7 on the GPU, Compose and Fit) | Done 2026-12-09 | [Materials_Surface_Gpu.md](Materials_Surface_Gpu.md) (decisions G1-G13). New module HLSL: `surfaceForm`, `surfaceRecord` (layout 7 encode/decode, guide projection, header and class), `surfaceFit` (plans, pending merges, DropVariant, ToSlab, SurfaceLite), `surfaceCompose` (MixOver/LayerOver through `MaterialsHostOverlaySource`; a source without a plan is ignored), `surfaceLighting` (N4 state sum with simple/small/general paths, emission N8), `surfaceKinds`, `materialClosure`; the kernel's Fit and Compose are filled; generator version 2. `MaterialsSurfaceGpuTests` on WARP: records bit-exact on re-encode, fit within 1e-4 response, compose endpoints within 2.2e-5, lighting within 0.64% of NormalFormModel including Layer over Mix. DXIL size per class (one light): simple 556, small 10.5k, general 16.1k instructions; the glint call site accounts for about half of small. Open: the `numeric_edges` overlay plan is flagged endpoint-exact but jumps at w=1 on the CPU; FoldCover's tau<=0 branch is discontinuous; glint lighting unchecked against the CPU; registered kinds need a GPU record encoder; registers not yet measured on hardware. |
| OP4 stage 2 (renderer storage, classification, lighting) | Done 2026-12-09, performance gate not met | [Materials_Renderer_Storage.md](Materials_Renderer_Storage.md). Every writer (material evaluation's transitional writer, contributors, terrain regions) stores layout 7 and every reader goes through `FormSurface`; the payload cover layout, SlabFuzz, SlabGlint and slab-ext planes are retired (56 B/px), RecordOffset adds 4 B/px. Records are allocated per wave with one atomic (per-bin prefix sums move to stage 3); closure cap 3 for now. Deferred has six class variants; stochastic and specular IBL use one permutation with a runtime branch. Images match layout 6 except the coated and sheen spheres (coat darkening now 1; sheen moves toward the path tracer) and glint sparkle positions. Simple pixels: bytes unchanged; fixtures deferred 4.04 → 3.86-4.02 ms, guide+select+shade+deferred 2.98 → 2.98 ms. Not met: stress scene eval 1.77 → 9.86 ms, stochastic guide 2.6 → 21.7 ms, deferred 18.6 → 24.4 ms (dynamic indexing into local memory in general-class lighting and the encoder); stochastic select +10% on simple pixels. SARP not validated: a terrain Reyes evaluation variant takes ~100 s to compile (also at HEAD), longer than a 60 s run, and needs the preprocessor first. Open: coat+fuzz+glint needs 19 record words (pool holds 16); pick tool decodes layout 6; Payload0/1 targets can be removed. |
| OP4 stage 2b (performance) | Done 2026-12-09 | Materials_Renderer_Storage.md §8. Dynamic indexing removed (no allocas from layout 7 in evaluation, deferred or the stochastic guide; DXC trap: a struct copy plus `continue` in an `[unroll]` loop stayed rolled); stochastic guide (per 8x8 group) and select (per pixel) and specular IBL split by class; pool 24 words per pixel (exact size reserved per pixel); pick tool decodes layout 7; Payload0/1 targets removed (SARP's public ABI macros kept, marked retired). Simple pixels at or below layout 6 (fixtures guide 1.39 → 0.80 ms, select 0.89 → 0.55 ms; shade 0.167 → 0.182). Complex pixels (stress) total faster than layout 6 (eval + lighting 12.9 vs 20.1 ms deferred, 21.9 vs 23.3 stochastic), but evaluation is 2.2x (1.77 → 3.94 ms: 60 B records and per-closure guide values) and the guide 2.6x (2.53 → 6.60 ms: three closures with layer transmission per light where layout 6 lit one approximation). Images within tolerance of stage 2. |
| OP4 SARP validation | Done 2026-12-09 | Materials_Renderer_Storage.md §9. After deploy and preprocess, warm loads reach readiness in 7-12 s with no shader compiles. SaveLab is 100% simple pixels (header `0x80011017`), about 42 B written per covered pixel, clean images. Stochastic 1711x1048 against today's layout 6: evaluation 0.98-1.06 vs 0.98-1.00 ms (within launch drift), deferred 0.21 vs 0.27, guide 0.38 vs 0.66, select 0.28 vs 0.45 ms. Terrain-heavy baseline recorded (pitch -50, 55% terrain): region pass 3.1 ms (3.1 ns per terrain pixel, 4.3x the main bins; unchanged per pixel from layout 6), main eval 0.50 ms with it on. Found: the record pool is sized for the screen (24 words per pixel, 172 MB at 1711x1048) though SaveLab uses none of it, against OD4's intent; with the region pass on, terrain is 14% brighter from different fine-normal sampling (open whether new); the renderer host's profiler loop stalls when a profiled pass leaves the graph (not a renderer hang; `apps/RendererHost/Main.cpp`). |
| OP4 stage 3 (program bins, fixtures in-app) | Done 2026-12-09 | [Materials_Program_Bins.md](Materials_Program_Bins.md). Compiled programs run in their own visibility-buffer bins (synthetic compile-flag key, bit 63), bound by material name through the demo's `material.program` command (MaterialX linked into the demo exe only, OD14). Records are allocated per bin by a prefix sum in the classification scan; the record pool is content-sized (64 KiB start, grown from the read-back cursor), so simple pixels use none of it. 4 closures: deferred class 5, a specular IBL draw and a stochastic selection class that run only while a 4-closure program is live; the guide keeps 3 (projection changes only noise). Fixes on the way: the BRSL pruner dropped namespace-qualified calls (ORGModuleServices, `kSlotScanVersion` 3, whole shader store invalidated); program bins were skipped with terrain region evaluation on; readback of `DynamicStructuredBuffer` was silently dropped. T3: four fixtures (one 4-closure, one extra basis) match the CPU reference within one 8-bit step, headers 100% equal, record offsets unique; deferred and stochastic within 0.02% except the normal-mapped sphere (+4.9%, shadowing past the terminator; equal with shadows off). Simple pixels at or below stage 2b (fixtures deferred 3.79, eval 0.673, guide 0.806, select 0.540 ms); stress also at or below. Open: pool grow-only; tiles mode projects 4-closure pixels; no time, per-frame or per-instance records, fields or glints in programs; Reyes ignores bindings; no unbind. |
| OP5 (cutover) | Done 2026-12-11 (stages 1-14f and the OP5 gate; D16 fixed; records in Materials_Cutover.md) | Staged plan in Materials_Cutover.md (14 stages). Stage 1 (library function `br_openpbr_surface`, `MaterialDescriptionGraph` converter) done 2026-12-09. Stage 2 (content binding by material row, `BR_MATERIAL_PROGRAMS` on by default) done 2026-12-09: images match program-off within noise; evaluation 10% faster (fixtures) and 38% (stress); lighting at parity on stress, 3-8% slower on fixtures (unattributed); warm rerun compiles nothing. Fixed on the way: host texcoord now MaterialX space, sRGB views, derived F90, BC5 channels, name-free generated files (generator 4). Stage 2b done 2026-12-09: function-body literals static, so content programs are `maySimple` and the fixtures pool stays at 64 KiB; program pixels set record flags (bits 8-12). The fixtures lighting gap (3-5% deferred, 8-11% guide) is not lighting work: NVPerf shows the same instructions and bytes, and it vanishes when evaluation is pinned to one queue; it is overlap with the other queue, pending a frame-time check. SARP check of stages 2/2b (Materials_Cutover.md §5): SaveLab binds 0 programs, because batched admission (`ApplyMaterialRowArtifactLocked`) never offers rows to programs; record pool stays 64 KiB; frame time unchanged; fixed-path evaluation 8-13% above the OP4 run, unattributed. Stage 2c done 2026-12-09: every admission path offers its row to programs from `ApplyMaterialRowArtifactLocked` (one posted offer); the 0xE0000000 demand was a readback of the never-written record cursor before the first classification, so the cursor is zeroed at creation, with a CPU check besides; the demo shows fixed-path evaluation at the stage 2b numbers, so the SARP 8-13% is likely drift (needs a same-session A/B). SARP check of 2c: ~5,160 rows bind in 11-12 programs; terrain lost its row in 3 of 4 launches; programs-on ready 2-3 s later. Stage 2d done 2026-12-09: a retired slot is reused only after its posted retirement ran (the late retirement journalled a zero row over the next owner, terrain); conversion and compile moved to background workers, the bind stays on the acceptance domain; program shaders are already warmed by the manifest replay once they have run once (wrong for SARP, see 2e). SARP check of 2d: terrain no longer black, readiness gate passes, but bright terrain regions in 4 of 6 launches, and the preprocess drops program bundles. Stage 2e done 2026-12-09: the bright regions are the terrain layer fallback colour, baked into RVT pages generated before the layer's texture binding landed (terrain race, widened by binds, not material rows); generation now notes an unbound layer texture as a deficit so the page re-renders. Program sources are archived beside the compile manifest and restored before the replay, so the preprocessor compiles them under the runtime's keys. SARP check of 2e passed: no bright terrain, 0 runtime compiles after the preprocess, frame time flat. Stage 2 done 2026-12-09. Stage 3 split into 3a-3g. Stage 3a done 2026-12-09: programs count their instance rows, retire after a grace period (600 commits, `BR_MATERIAL_PROGRAM_RETIRE_COMMITS`) and return their bin; the registry reuses released program slots; instance rows are reused in place; gate `ProgramLifetime.cs` (unbind returns the bin). Stage 3b done 2026-12-09: glints through programs (`MATERIALS_HOST_GLINT_WORDS`, UV set 0 footprint; other footprints keep the fixed path as gap `glint_footprint`); glint scene matches off within launch noise. Stage 3c done 2026-12-09: registered kinds' records encoded on the GPU in the kernel (kind HLSL `EncodeRecord`, `SlabExtensionEncodeRecord`, generator 5 `kClosureRecordComponents`); WARP bit-exact against the CPU; kinds scene through programs matches the fixed path (`ProgramKinds.cs`). Stage 3d done 2026-12-09: per-frame dynamic records (`material.*`, presence mask so unset slots keep defaults, generator 6), `time` (`PerFrameCB.materialTimeSeconds`, wrapped at 16384 s, holdable) and `frame`; WARP fixture with absent slots poisoned, animated-UV scene matches constant twins (`ProgramDynamic.cs`). Per-instance records split to 3d2. Stage 3d2 done 2026-12-10: per-instance records (`instance.*`) keyed by (stable scene id, program) in a hash table (`Materials::Programs::InstanceRecords`), records in the shared dynamic pool; `Renderer::SetInstanceMaterialValue`, demo `material.instance`; WARP and hardware fixture finds the record among decoys; two instances of one material take their own tints and match constant twins (`ProgramInstance.cs`). Stage 3d3 done 2026-12-10: the preprocess compiles content programs from the static materials it makes (`br::assets::PrecompileContentMaterialPrograms`, normal reconstructed-Z twins included; archive kept as fallback); SaveLab after deploy and preprocess with no prior launch compiles 0 shaders and is ready at 9.8 s; the main evaluation takes terrain-region from its own graph, so a region toggle no longer leaves terrain unevaluated until the new graph attaches (pre-existing). Stage 3e done 2026-12-10 (owner decision, Materials_Cutover.md §4): programs write one footprint per (instance row, coordinate base) through a host contract (`materialFootprint.hlsli`, `MATERIALS_HOST_FOOTPRINT_TARGET`); SlabCore exports per-role base and log2 offset (`AnalyzeFeedback`, generator 7); BR's streaming maps them to textures; the per-sample feedback in the program host is gone; requests match program-off within noise on SaveLab and Bistro, evaluation cost unchanged. Stage 3f done 2026-12-10 (owner decision: Reyes and voxel bins are host geometry variants; the library never names a representation): bindings uint4, variant bins made on classification demand, Reyes fetch displaces as the dicing does; variants go live in SaveLab (voxel) and the demo (Reyes, test switches); the image match is open, because the fixed path does not draw the synthetic Reyes panel either. Stage 3g done 2026-12-10: tiles mode lights 4-closure pixels fully (0.63% against pixel mode). Stage 3 done. Stage 4 split into 4a-4f and 4c2 (Materials_Cutover.md §3). 4a/4b done 2026-12-10: host inputs (`Vworld`, renderer values by host name), a CPU twin hook for custom nodes, parallax as the custom HLSL node `br_parallax_uv`. 4c1 done: the displacement output and its metadata; Reyes materials bind (dicing through programs is 4c2). 4d done: object triplanar as brlib MaterialX functions, compiled from a checked-in table, with lazy branches in codegen. 4e done: kind schemas derived from registered kind models; registered kinds bind through content descriptions. 4f done (census): no non-terrain row stays on the fixed path in the demo scenes or SaveLab (terrain only), and sharing the triplanar density cut the SaveLab triplanar program from 1,408 to 955 lines; stage 4 is closed except 4c2. 4c2 done 2026-12-10: CLod's Reyes dicing and the fetch call the program's displacement through a content-named dispatch, built in the background in every displacing pass (the work graph build is now asynchronous) and warmed by the preprocess; images match the fixed row within noise. Stage 4 is closed. Stage DT done 2026-12-10: D4 fixed in ORG frame placement (D2 and D3 were D4), capture timeouts fixed (a lost retry in the async state graph), `capture.hdr` `at_frame` makes captures land on one renderer frame (parallax 0.004% between launches); SaveLab noise not measured. Open items in Materials_Cutover.md §7 (D1, D5, D6, P1-P3). |
| Module boundary survey | Done 2026-12-11 | [Module_Boundary_Survey.md](Module_Boundary_Survey.md): Transparency clean; CLod has no explicit Materials dependency but assumes UV-0 coverage and carries host terrain and bin concepts; Materials' program runtime (about 2,650 lines), every module buffer (about 35 named resources) and SARP's identity sit on the wrong side; 2 dead host interfaces; host glue copied four times. Owner decisions OD20-OD26 accepted 2026-12-11. Phases OP5c and OP6b added and OP6-OP9 restaged (§11.1); resource design in [Module_Resource_Ownership.md](Module_Resource_Ownership.md). |
| OP5c.1 (dead and copied interfaces) | Done 2026-12-11, hair items open | `materials.textures.v1` deleted (`MaterialsHostResolveTextureDescriptor` is private to the program host); the debug views are private host code (`include/materials/materialDebugViews.hlsli`) and `materialDebug.hlsli` includes no host file; `materialInputIds.hlsli` is generated by SlabCore `GenerateInputIdsHlsl` (MaterialCompilerTests checks it, `SLAB_WRITE_INPUT_IDS_HLSL=1` rewrites it) and the program host includes it, keeping only the host-owned `br.parallax_*` ids; the contributor write is the module's `materialSurfaceWrite.hlsli` (`surface::kWriteInclude`) over `MaterialWriteSurfaceGuides`, with the host naming its eight targets through `MaterialsHostSurfaceWriteTargets` (the slot scan would otherwise ask contributors for the record pool and cursor); SARP's `SARPContributorAbiAudit` reads the module file; `materials_program_binding.hlsli` and `MaterialsHostTwoSidedFlip` serve the four consumers; `DeclareProgramHostReads` is the one list for both evaluations; terrain's `MATERIALS_FORM_MAX_CLOSURES` is 1. Gate: surface targets bit-identical on fixtures, gltfext, glint, kinds and gltfcoat (identity.y exact; identity.x and complex pixels' record offsets are allocation order, which varies between launches of one build); raster HDR differs between launches of one build in sharp highlights (post against post as far as pre against post), PT accumulations within launch noise (gltfcoat bit-identical); hair surfaces match on the pixels both launches cover, as A/A; grass not run live: its resolve's DXIL is the pre-stage instructions reordered (offline compile). Hair follow-ups (hair session): `host/hair/hairProgramHost.hlsli` includes `MaterialsShaders/include/materialInputIds.hlsli` instead of its copied ids; `host/hair/hairSurfaceWrite.hlsli` includes `MaterialsShaders/include/materialSurfaceWrite.hlsli`, then `Include/slab/surfaceContributor.hlsli` (a forwarder now) is deleted; `BrHairShaderInterfaces.cpp`'s comment names the module file. |
| OP5c.2 (explicit program hosts and names to the host) | Done 2026-12-11 | `materialProgram.hlsli` has no default host: without `MATERIALS_PROGRAM_HOST_FILE` it stops with `#error "materialProgram.hlsli: this shader names no program host; ..."`, and DXC's include stack names the shader (ctest `MaterialsProgramHostRequired`, `cmake/ExpectShaderCompileError.cmake` over `tests/data/materials_no_program_host_test.hlsl`). BR's bins, forward buckets, ray hit variants and path tracer hits get the define from `HostProgramBinDefines`; `RegisterContributorProgram` drops it, so grass and hair name their own hosts with unchanged define lists; the dicing passes' dispatch defines it in `clodProgramDisplacement.hlsli`; the two test shaders name the test host. The slab tile names are `Builtin::SlabTiles::{TileArgs,TileList,PixelList}` (BuiltinResources.h.json), gone from `Materials.h`. Root constants: the module's classification slots in `Materials/RootConstants/materialClassifyRootConstants.h` (staged into `MaterialsShaders/include/`), CLod's fetch and resolve masks in its headers, the host's in `shaders/PerPassRootConstants/materialsHostRootConstants.h` (`VISBUF_VOXEL_MATERIAL_BIN_INDEX` 12 moved from CLod, binding rows 18, ray hits 19; `kProgramBindingRowsConstant`/`kRayHitsConstant` removed; the terrain region classification's 0-1 named), and `BrMaterialEvaluation.cpp` static_asserts the four masks pairwise disjoint; no `UintRootConstantN` or numeric slot is left in the material evaluation shaders and C++ outside those headers. `LIGHT_GRID_FORWARD` is set by `clodHostShade.hlsli` (with an `#error` if the grid was included first with the opaque runs), no longer by CLod's AVBOIT and deep visibility shaders. Gate: build and ctest (173, one `BasicTelemetryTests` flake under -j16 that passes alone); offline DXIL byte-identical before and after for all 371 compiling variants of `sarp_compile_clod_shaders.py` (now `--output`), 36 AVBOIT shade / deep visibility variants over fixture programs with clustered lighting, and the three Reyes dicing passes over three generated displacement dispatches; demo surfaces bit-identical (fixtures deferred_vsm and stochastic with live forward buckets, gltfext; identity.y exact, identity.x and complex record offsets are allocation order), HDR and PT within same-build launch noise; SaveLab raster + stochastic with grass and terrain live (new `SARP_FRAME_CAPTURE_SURFACE_ANCHOR=DeferredShadingPass` captures grass surfaces): grass 37.7k pixels, all-simple headers, c.1-to-c.2 differences smaller on every target than c.2-to-c.2 between launches. Migration: the compile manifest's recorded program bundles lack the define, so the first preprocess drops them (425) and the first SaveLab launch compiled 19 pipelines; the next launch compiled none.
| OP5c.3 (unversioned contract ids) | Done 2026-12-11 | `clod.material.resolve`, `clod.material.shade` and `oit.fragment` lose their suffixes (CLodShaderInterfaces.h, the host files under `shaders/host/clod/`, CLod's and the transparency module's shaders, headers and READMEs, `docs/lighting.md`, the Transparency CMake comment); `OIT_FRAGMENT_VERSION`, `OIT_FRAGMENT_EXPECTED_VERSION`, the `#error` pair and the three providers' defines are deleted; `FacadeSample.cpp` uses `sample.view`, `sample.wind`, `sample.lighting`. The rule (OD24) replaces the "new id per incompatible change" clause in `ShaderInterfaceService.h`, `CLodShaderInterfaces.h`, `oitFragment.hlsli` and the Transparency README: an interface changes in place with its host implementations, and a change of meaning changes a signature. `DefaultShaderInterfaceService::RegisterInterface` throws `std::invalid_argument` for an id ending in `.v` and digits (`IsVersionedShaderInterfaceId`; `TestShaderInterfaces` checks three such ids and four that are not). OD26: the ten services' `kVersion`, the concept's requirement and the version parameter of `IModuleHost::QueryService`, `DefaultModuleHost::Provide`/`ProvideService` and `BrModuleHost::QueryService` are gone (the version-mismatch case left `ModuleHostTests`); `IModuleHost`'s comment and the ORGModuleServices README say C++ services never cross a DLL and the binary boundary is ORG's C contributor ABI (OD27). Untouched: `ORG_RENDER_GRAPH_API_VERSION_2`, `structSize`/`apiVersion`, the C service versions, SARP's C headers, `kModuleRootAbiVersion`, format and cache versions; stage records keep their names. Check: no `\.v[0-9]+"` interface id in code. Shipped after BF-47 (shader store keys; preprocess derives terrain evaluation) and the BF-41 note (SARP host exit). |
| OP5c.4 (fetch-only program-bin defines) | Done 2026-12-11 | `BrMaterialEvaluationProgramDefines` returns the fetch's defines only: a program bin's are `BrMaterialProgramDefines`, a terrain key's are the terrain resolve's. `PrecompileContentMaterialPrograms` drops the base defines for programs and the proxy in the same way. `GetShaderDefines(0)` was `PSO_SPECULAR_IBL` alone, which only `deferred.hlsl` and `lighting.hlsli` read, and the evaluation kernel includes neither: `dxc -P` of a program bin and a terrain bin gives identical text with and without it. Gate: the first SaveLab launch after the build (raster + stochastic, grass and terrain live), before any preprocess, made 208 requests: 176 hits, 32 absorbed, 0 compiled. Each re-keyed evaluation bin resolved to the existing artifact for its unchanged text, so its DXIL, and therefore the images, are bit-identical by construction. Captures across two launches differ only by launch noise (camera and time), as before. One preprocess: 37 programs (2 Reyes, 12 voxel, 3 proxy and 38 ray hit variants), 0 compiled, 74 absorbed. The next launch made 208 requests, all hits, 0 absorbed and 0 compiled, with `shader_compiles=0` throughout. The compile manifest's 103 recorded evaluation-bin lines under the old keys were filtered out before that preprocess. Elsewhere a replay re-resolves them as absorbed, harmlessly. P3, a lone compile: SaveLab program `p_c23021877d915ecb` with the deployed `dxcompiler` 1.10.2605.37 and no debug info (13,552 non-blank preprocessed lines; the BRSL slot rewrite emulated). DXC's `-ftime-trace` gives a 2.82 s compile against stage 4f's 6.3 s (4f's was with debug info and in parallel; P3's table had 2.37-2.40 s for another program). The frontend is 69 ms (2.5%) and the optimizer 2.65 s: the always-inline inliner takes 1.61 s (0.73 s of it cloning), mostly `MaterialsEvaluateFittedKernel` and the `MaterialsFit*` fold and merge, and loop unrolling takes 0.55 s. `-ftime-report` pass totals were 2.66-2.69 s over three runs. A smaller include set would therefore save under 3%, so it is not done. The remaining lever is the fit kernel's shape (its inlined call tree and unrolled loops) or DXIL libraries, which belongs to later work. Build and ctest: 173 of 173 (one `BasicTelemetryTests` fast-fail under -j16 that passed alone and on a full rerun). |
| OP5c close-out | Done 2026-12-11 | All four stages shipped. The two dead host interfaces and the copied host glue are gone (c.1). Every program shader names its host, the slab tile names and root-constant ranges belong to their owners, and `LIGHT_GRID_FORWARD` is set by the host (c.2). Contract ids and C++ services carry no hand versions, and registration rejects a `.vN` id (c.3, OD24, OD26 and OD27). Evaluation bins carry only the fetch's defines (c.4). Fixed alongside: BF-47 (shader store keys matched between preprocess and runtime; terrain evaluation variants derived from code) and BF-41 (SARP host exit). Every stage's gate held: images bit-identical or within same-build launch noise, and a warm SaveLab launch compiles 0 shaders after one preprocess. Open: c.1's hair follow-ups (hair session: `hairProgramHost.hlsli` to the generated input ids, `hairSurfaceWrite.hlsli` to the module write, then delete `surfaceContributor.hlsli`); P3's fit-kernel compile cost. Next: OP6b and OP6, when the owner confirms. |
| OP6.1 (coverage UV set) | Done 2026-12-11 | `clod.material.raster` changes in place. The host names each raster material's coverage UV set with `ClodHostCoverageUvSet(rasterMaterial)`, defined in `clodHostCoverage.hlsli`, so the raster and the ray interfaces both supply it. CLod decodes that stream at every alpha-test site: `clusterRasterMesh.hlsl` (the one mesh shader behind the visibility, VSM, deep visibility and AVBOIT capture and shade pixel shaders), `softwareRaster.hlsl`, and `clodRayTracingHits.hlsli` (inline ray alpha tests: stochastic visibility, ray-traced shadows and the path tracer). The mesh shader includes the raster host only in its alpha-tested variants. The coverage row stores the set in `reads` bits 16-19 (`kMaterialCoverageUvSetShift`, `MATERIAL_COVERAGE_UV_SET_SHIFT`). `BuildCoverageRow` writes the program row's `uvSet`; the description's row stays on set 0. `SameCoverage` compares the set, so a row on another set drops its OMMs, which the offline bake makes on set 0, and is counted as differing. The `coverageUvSet` count is now applied, not just counted: the log reads "on a UV set other than 0 (applied)". §16 item 20 needed no change: class 1 already admits an affine transform from instance constants (MaterialCompiler's `transformed`; the `dynamic_transform` and `uv1` cases in MaterialCompilerTests are Canonical), and the row already carries it. Fixtures (`make_fixtures.py`): `masked_card_uv1.glb` has its base colour on TEXCOORD_1, which holds the card's UVs turned a quarter, halved and offset; `masked_card_uv1_twin.glb` has those UVs as its only set. A new `MaterialBaselines.cs` layout, `coverage` (with `SLAB_COVERAGE_CARD`), puts one card on the floor with its shadow in view. Gate (demo, EXACT, deferred_vsm, stochastic and pathtraced at 64 spp): **UV-1 card against its twin:** depth, base colour, normal-roughness, specular-AO, slab header and record offsets are byte-identical in both raster modes, and the path-traced accumulation is byte-identical. The HDR passes the stochastic tolerance profile. In deferred_vsm only `tile_max` fails (0.065 against 0.033): the difference is speckle in the shadow penumbrae, larger than two launches of the twin itself (0.019). The likely reason is that the twin is a different mesh: with one UV set its vertex layout, and possibly its clusterisation, differ, which moves the VSM penumbra filtering. A wrong coverage set gives cell-sized errors, tile_p95 0.26. **The same card on the pre-stage shaders:** it shows the 8 x 8 checker of UV 0 in the visibility buffer, its VSM shadow and the path tracer (193k depth words differ; HDR tile_p95 0.26 and 0.20). **UV-0 content (the `fixtures` layout, which has `masked_card`), pre-stage shaders against post with the same exe:** every surface target except identity is byte-identical. Identity is allocation order and differs in A/A too. HDR and PT differences are at the size of a same-build A/A launch pair, in the same tiles (metal-sphere highlights; card region max 0.43 against A/A 0.35, PT card region equal). **SaveLab** (raster + stochastic, grass), after one preprocess (16 compiled, the changed CLod shaders): 208 requests, 208 hits, 0 compiled, with 403 tested rows exact and 0 on another UV set. The `[Static]` counts match the pre-stage run except publication revision counters and draw-set insert calls, which also vary between two post-stage launches, as do the grass and streaming counters. **Build and checks:** ctest 173 of 173. `sarp_compile_clod_shaders.py` compiles 371 of 375 variants; the same 4 fail as before (three stale fixture programs and the terrain-only reflection shade). Open: a description-path (gap) row with base colour on a non-zero set still tests set 0, because MaterialData has no base colour UV set. AVBOIT's alpha-tested variants take the mesh shader's stream but have no content: no blended row is alpha tested. |
| OP6.2a (micromaps from the coverage row; class counts) | Done 2026-12-12 | OP6.2 splits in two: **a** (this row) bakes opacity micromaps from the material table's coverage row instead of the description; **b** bakes class-2 coverage slices into mask textures that run as class 1 (and so bake their micromaps from the mask). **CLod:** the bake classifies against the host's coverage, not a material: `CLodCache::OpacityMicromapCoverageKey` (up to two reads, each a texture key and a channel; UV set; affine transform; factor; cutoff) replaces `OpacityMicromapMaterialKey`, `kOpacityMicromapCacheVersion` 3. `opacityMicromapBake.hlsl` takes a coverage record (two reads with their channels in the flags word) and the UV pass a UV set (`CLodOmmOfflineConstants::uvSet`); `clodOpacityMicromap.hlsli` reads each read's channel (`CLodRtOmmTexture::channel`). **BasicRenderer:** `BasicRenderer/Assets/MaterialCoverage.h` (public): `MaterialCoverage` (the coverage row before its textures become descriptors), `MaterialCoverageOmmIdentity`, `DescriptionMaterialCoverage` and `ContentMaterialCoverage` (convert, compile and derive the row as a content bind does, else the description's). The material table's row carries its own identity: the description's when the program's row computes the same coverage (`SameCoverage`, as before, so the identity does not move when the program binds), else the program row's, UV set and transform included; it no longer drops to 0 when the row differs. `Material` computes the description's identity through the same function, and a UV transform no longer zeroes it (`SetUvTransform`). The coverage log line adds bound programs by coverage class. **SARP:** the preprocessor's bake (`OpacityMicromapBake`) takes each alpha-tested material's coverage from `ContentMaterialCoverage`, once per material; the CPU applies the transform to the decoded corner UVs and moves each triangle by whole periods into [0, 1); the stage prints materials by coverage class. **Gate:** `build.cmd 16 all` clean; ctest 175 of 176, the one failure `RendererBuildInputAudit` reporting the four new files untracked (0 violations against an index with them added). Preprocess (SaveLab): 3246 alpha-tested meshes baked (all, the identities changed), 2.1M triangles, 1.13M with a micromap, 160 MiB; micro-triangles transparent 24.9%, opaque 41.8%, unknown 33.3%; **classes:** alpha-tested materials 2526 class 1 from programs, 0 of classes 0, 2 and 3, 4 from the description; at runtime 3256 bound programs class 0, 559 class 1, none of classes 2 or 3 (imported content is all class 0 and 1). **Micromaps against any-hit:** `SARP_OMM_ANALYZE_VERIFY=1` checks every known micro-triangle against the sampler at 87 points: 0 of 43.2 billion points disagree. **SaveLab path traced** (r20, 2-state default): groups loaded 829-833, instances alpha 46746 with micromaps 46388; 683 asked-for files are missing, 673 of them merged containers (the open item of SARP's docs/path_tracing.md) and 10 a runtime material the bake does not see (D21); both were not asked for before, because their coverage has a UV transform. PathTracePass 9.21-9.39 ms with micromaps, 13.72 ms with `SARP_RT_OMM=0`; 213 requests, 0 compiled. An image comparison of micromaps on against off was not taken: the SARP host has no HDR capture (frame.capture reads the surface targets, before lighting), and the demo has no baked micromaps; the verification above is the equality check. **Demo:** baselines, reflections, dynamic, instance, instance-pt, growth, growth-pt, lifetime: every surface target byte-identical except identity, raster HDR mean 0.04-0.45%, path traced tile_max at most 0.0064; 0 compiled. Resize failed once on C1's stale-timeline-handle flood (2532 lines, not in the reference) and passed on a second launch. **SaveLab pre against post is not valid in this stage:** `Material.cpp` is in the import converter fingerprint, so the post preprocess rewrote the NIF payloads under a new fingerprint and the pre exe's asset caches fail (2644 'asset cache failed unexpectedly', 15320 objects and 907 rows against post's 16873 and 3813). Post against the reference: objects 16873 equal, rows 3813 (3814, load order), picks equal, 0 compiled (204-208 requests), 2 error kinds. EvaluateMaterialGroupsPass post 1.141 and 1.125 ms against OP6b.5's post 1.083 and 1.091 (+4%, across sessions; the stage changes no evaluation code). Next stage's pre side, taken at this commit, compares again. |
| OP6b.1 (resource ownership: exports, kept state, publication service) | Done 2026-12-11 | Per [Module_Resource_Ownership.md](Module_Resource_Ownership.md) §5 (OD21, C); §7 there lists the departures. **C1, ORG:** `ModuleManifest::exports` (logical name, kind, `ResourceLifetime` Frame, Persistent or Published) and `ModuleBindings::supplied`. The graph registers a module's export provider after its `PrepareForBuild` (`IRenderGraphExtension::GetExportProvider`, which a host's wrapper such as BasicRenderer's `EpochTaggedExtension` forwards; null means the extension itself), leaving out supplied keys. After the gather every unsupplied export must be provided; a missing export, the host registering an unsupplied export, a module registering a supplied one, two extensions exporting one host name, a supplied name that is no export, and a name both imported and exported each fail naming module and export. Kept state: `RenderGraph::KeptState<T>(*this)` keyed by the extension's registration id, in a `KeptStateStore` each `GraphHost` graph shares; `RemoveExtension` keeps it (BasicRenderer removes and re-adds extensions to change the set), `GraphHost::DropKeptState` drops it. **C2, ORGModuleServices:** `IModulePublicationService` (families, intents with patch writes, groups, resolvers) and `DefaultModulePublicationService` over `async::StateGraph`, in its own target `ORGModuleServices::ModulePublication` so the base library needs no state graph; `DefaultModuleHost::EnablePublication` answers it from `QueryService`. BasicRenderer's implementation over its state graph moves to OP6b.2 with its first user; the facade's render extent to OP6b.3. **First user:** Transparency's `OitAvboitPersistentState` leaves `ProducerPersistentState`. The "Oit" manifest exports 14 resources (DepthBounds Persistent, the rest Frame); the fit state and depth bounds are kept state; the extension no longer calls `RegisterProvider`. **Tests:** ORG ModuleBindingsTests cover each export case above (unbound, bound, supplied read by a module pass, wrapped provider, every failure), and kept state across `RequestRebuild` and remove/add, a type mismatch and `DropKeptState`. ORGModuleServices `PublicationServiceTests` (WARP; built by hand, SARP's tree does not enable the state graph option): a table grows over 12 posts and 5 capacities while 15 frames run, every frame's readback equals the version that frame accepted, a group's two families always bind equal revisions, patch writes and a GPU-written family land. **Gate (demo, sheets, furnace, EXACT, deferred_vsm, deferred_noshadow, deferred_vsm_again, stochastic):** the gate found the wrapper gap (epoch graphs failed: `Oit::Frame` not registered), fixed by `GetExportProvider`. Against an exe with the pre-stage Transparency and BasicRenderer files and the same ORG: every surface target byte-identical except record offsets (allocation order, also differs within one launch). AVBOIT HDR depends on how many frames the adaptive fit has run, which differs between launches: two pre-stage launches differ by tile_max up to 0.0128; a post-stage and a pre-stage launch of equal frame counts (1670, 1669) by at most 0.0008 in every mode. One of four launches of the new exe stopped completing frames after the scene's rebuild (queues 0 and 1 waiting, no device removal); three later launches (one new, two pre-stage) did not; not attributed. **SaveLab** (raster + stochastic, r20, no preprocess: no shader changed): the scene loads and reaches readiness (45089 imports, 17541 static objects); SARP's graph has no OIT passes. **Build and checks:** `build.cmd 16 all` clean; ctest 173 of 173. |
| OP6b.2a (program runtime core into the module) | Done 2026-12-11 | OP6b.2 splits in three: **a** the runtime core (this row); **b** publication: BasicRenderer's `IModulePublicationService` over its state graph, the runtime's storage (rows, constant blocks, spans, value records) posted as one group and bound by published version, off the frame-boundary resize path; **c** the rest of the split table's module rows (footprints and their readback, record pool and cursor, bin record words, program sources and archive, displacement dispatch generation, proxy program and instance builder, coalescing, defines split, stats), then the whole stage's gate. **a:** `materials::ProgramRuntime` (`Plugins/Materials/include/Materials/ProgramRuntime.h`): programs by content key (`Find`, `Add`; entries never move or reuse an index; a retired key is forgotten), record words, closures, value layouts and feedback plan per program, `Tick` (idle counting and retirement, with programs the host keeps; frees rows past their grace), reference-counted instance rows over `MaterialInstancePool` (`AddInstance`, `ReplaceInstance`, `Retain`, `Release`; the last release frees the row after `instanceGraceCommits`, 0 for now), per-frame values per instance (`SetDynamicValues`, the host mapping its rows) and per-object values (`SetObjectValue`), and the storage images (`BuildStorage`, `BuildValueRecords`). `BrMaterialProgramTable` keeps its row maps, bins, variants, forward buckets, ray-hit and path-tracer state per runtime index (`Program::rt`), and drives the runtime; its buffers and upload are unchanged until b. **Gate:** `ProgramRuntimeTests` (no host, no device): programs by key, instance counts, held and freed rows, layout reuse, an over-release throws, a per-frame record equal to `PackDynamicRecord`'s, an object's record found for the program with the slot and not for one without, a cleared value, grace and retirement with kept programs, a retired key making a new entry. Demo, pre-stage exe against post (same build otherwise): MaterialBaselines fixtures (sky_sun, EXACT, deferred_vsm, stochastic, path traced 64 spp), `ProgramDynamic.cs`, `ProgramInstance.cs`. Every surface target is byte-identical except identity (allocation order, also differs between launches). HDR and the path-traced accumulation differ by the size of same-build launch pairs: deferred_vsm tile_p95 0.0023 to 0.0065 between any two launches of either exe, path traced tile_max 0.0026 (pre against pre and post against pre alike); the dynamic and instance scenes' steps differ less post against pre than pre against pre (tile_max at most 0.014 against 0.023). SaveLab (raster + stochastic, r20, no preprocess: no shader changed): 210 shader requests, 210 hits, 0 compiled; 17541 static objects as before; 7 programs, 1939 rows live. ctest 174 of 174. |
| OP6b.2b (module publication over the state graph) | Done 2026-12-11 | Per [Module_Resource_Ownership.md](Module_Resource_Ownership.md) §8, which lists the departures. **Service:** `br::render::BrModulePublicationService` implements `IModulePublicationService` over BasicRenderer's state graph: a family is a `VersionedBufferFamily` (content-revisioned, built by the versioned-buffer producer, catalogued under the new `Modules` fragment); one root `{ ModulePublication }` names every family's newest version with exact requirements, so a frame's manifest takes a group's families from one post; `Resolver(family)` binds the version the frame's lease selected; the renderer acknowledges each committed state. A group post checks every intent before submitting any; a post that changes no bytes posts no root. Frames wait for the first module publication once anything was posted. No journal: each version uploads the whole image. `BrModuleHost::QueryService` answers the service; opt-in validation (`BR_MODULE_PUBLICATION_VALIDATE=1`) checks every frame's groups and resolvers, read by the demo's `module.publications` and through the public `Diagnostics/ModulePublicationStats.h`. **Program table:** group `Materials::Programs`, eleven families: the runtime's rows, constant blocks, spans, dynamic offsets, dynamic and per-instance records, and the table's binding table and row records (displacement, forward buckets, ray-hit bins, proxy rows), since those name instance rows. They left the frame-boundary resize path (11 `DynamicStructuredBuffer`s removed); the evaluation's binding-row bound is the published element count. Instance grace 8 commits (`kInstanceGraceCommits`). Footprints and their readback, bin record words, record bases, pool, cursor and bucket flags stay `DynamicStructuredBuffer`s until c. `ProgramLifetime.cs` waits for freed rows past the grace. **Gate:** `ModulePublicationTests` (headless, BasicRenderer's real state graph and publisher, no device): posting rules, then 240 group posts with growing sizes from a worker while the main thread commits frames: 61 frames, 60 posts bound, 8 capacity changes, 0 mixed, the final post published; 3 of 3 runs pass. Growth under load in the demo, `ProgramGrowth.cs` (`BR_MATERIAL_PROGRAM_TABLE_MIN_CAPACITY=1`, validation on): 32 instances placed in batches while frames run, programs bound and rebound mid-run; three runs: 14 to 15 capacity changes bound, 21 to 25 posts bound, 0 mixed, 0 resolver mismatches. The first run found the service holding its 11 fallback buffers past device cleanup; fixed (shutdown drops families and resolvers). Demo, pre-stage exe against post: MaterialBaselines fixtures (sky_sun, EXACT, deferred_vsm, stochastic, path traced 64 spp), `ProgramDynamic.cs`, `ProgramInstance.cs`; every surface target byte-identical except identity; HDR within same-build launch pairs (deferred_vsm tile_max 0.47 post against pre, 0.57 to 0.62 pre against pre; stochastic 0.58 against 0.58 to 0.60; path traced 0.0018 to 0.0064 against 0.0058 to 0.0061); all scenarios pass, 0 compiled. SaveLab after one preprocess (raster + stochastic, r20, validation on): stable in 4.7 s, 0 shader compiles, 17541 static objects, 18 programs, 4087 rows live. ctest 174 of 175: `RendererBuildInputAudit` flags only the four new files until they are tracked. |
| OP6b.2c1 (program runtime split: the CPU pieces into the module) | Done 2026-12-11 | OP6b.2c splits in two: **c1** (this row) moves the split table's remaining module rows that are CPU logic; **c2** moves the resources still on `DynamicStructuredBuffer` (footprints, bin record words, record bases, pool, cursor, bucket flags) off the frame-boundary resize path, then the whole OP6b.2 gate. Per [Module_Resource_Ownership.md](Module_Resource_Ownership.md) §8, which lists the departures. **Module (`Plugins/Materials`):** `ProgramSourceStore` (generated program files, their archive and restore, the displacement case per program and the dispatch file, `DisplacementCase` moved from BasicRenderer); `ProxyProgram` (the proxy program's source and its instance builder from OpenPBR arguments); `ProgramFeedback.h`: `WordsReadback` (cadence: every 8 commits, retry after 16), `FootprintFeedback` (footprint words per instance row, doubling growth, awaiting rows settled after the host's sink), `RecordPoolGrowth` (demand to pool words, implausible demand reported once); `ModuleLog.h` (a log sink). `ProgramRuntime` gained `Register` (writes the source, adds the displacement case, notes roles with no footprint base), the proxy mark (never retires), `Stats`, `BinRecordWords` (from the host's bin list), `FeedbackOffsets`, `ReadsStreamedTextures`, `DisplacementTextures`, family data per instance row, `FindFamilyParent`, `Coalesce` (from host pixel counts and a host coverage predicate) and `AddFamilyInstance`/`ReplaceWithFamilyInstance`. **BasicRenderer:** `BrMaterialProgramTable` delegates to them and keeps bins, geometry variants, pipelines, forward buckets, ray-hit and path tracer state, the proxy's `MATERIALS_PROGRAM_PROXY` define and its binding shape, and the readback copy itself (a request function over its buffers until c2). The dispatch file names the module, so the dispatch id changed once (d_37f3bc2ac3e14c7d after one preprocess). `MaterialBaselines.cs`: `SLAB_BASELINE_EXACT_ALIGN` (default 64). **Gate (c1):** `ProgramRuntimeTests` with sources and displacement, proxy, coalescing, feedback and pool tests; ctest 175 of 175. Preprocess (SaveLab): 37 programs, 0 gaps, 0 shaders compiled. Demo, pre-stage exe against post: MaterialBaselines fixtures (sky_sun, EXACT, align 256, deferred_vsm, stochastic, path traced 64 spp): every surface target byte-identical except identity (cluster ids: they differ between any two launches); HDR: deferred_vsm tile_max 0.52 to 0.54 post against pre, 0.37 to 0.40 pre against pre (0.47 to 0.62 at 6b.2b); stochastic 0.35 to 0.38 against 0.92 to 0.94; path traced passes its tolerance (tile_max 0.0026 to 0.0057; pre against pre 0 to 0.0057). The committed tolerance profiles fail pre against pre too, so the raster HDR is judged against launch pairs. Matched frames: the aligned capture frame matched pre against post (1024, 1280, 2560, 2816) but not the second pre launch, which started faster (256 to 1024): a fixed alignment cannot match launches whose startup differs by more than the alignment, and matched frames halved stochastic's tile_max but not deferred's, so the raster HDR noise is launch state (CLod cluster allocation), not frame index. `ProgramDynamic.cs`, `ProgramInstance.cs`, `ProgramGrowth.cs` (min capacity 1, validation on) and `ProgramLifetime.cs` (`BR_MATERIAL_PROGRAM_RETIRE_COMMITS=60`) pass; `ProgramGrowth.cs` shows D18 in both exes. SaveLab, pre-stage host against post (raster + stochastic, census pose, r20, `config/sarp_sampling_material_eval_timing.json` at r20): 0 shader compiles in both (post: 205 requests, 204 hits, 1 absorbed); 16873 static objects; 3814 rows live in both; programs 14 pre, 16 post; EvaluateMaterialGroupsPass 1.050 ms (95% 1.045 to 1.054, 30 samples) pre, 1.079 ms (1.068 to 1.089, 62 samples) post, inside the 1.004 to 1.22 ms launch spread recorded before; c2's gate measures it again. **Program and row counts (open item from 6b.2b):** the counts are the stats line logged at each change, so a figure depends on when it was read and on load order. One launch climbs from 3 programs and 17 rows to 16 and 3814 within 2.5 s (post: 12 programs at 1893 rows midway), and programs count every entry not yet retired, including ones whose last row rebound (retirement waits 600 commits), so the final count varies with order (14 and 16 here, same rows). 7 / 1939 at 6b.2a was a mid-load line; 18 / 4087 at 6b.2b was the benchmark's default pose, not the census pose. |
| OP6b.2c2 (program runtime split: the GPU-written buffers; the OP6b.2 gate) | Done 2026-12-11 | Per [Module_Resource_Ownership.md](Module_Resource_Ownership.md) §8, which lists the departures. **ORGModuleServices:** a `gpuModified` family kind (a UAV from a posted image; every post a new version) and `VersionedBufferFamily::PostSnapshot`. **BasicRenderer:** the publication service implements `gpuModified`; `BrMaterialProgramTable` publishes bin record words and bucket flags in its group (13 families) and record bases, the record pool (`gpuWritten`), the record cursor and the footprint words (`gpuModified`) as four families posted when they grow; readbacks go through the families' resolvers; `ReadbackCaptureService::RequestReadbackAndFillAfterGraph` resets the footprint words in place after their copy, so a reset changes no binding (a version per reset re-recorded kept batches: 990 records naming `Programs::Footprints` in one fixtures launch). D18 was fixed before this row (Materials_Cutover.md §7); D19 (path traced accumulation did not restart on module publications) is fixed here. **Gate (OP6b.2):** ctest 175 of 175. Demo, D18 exe against post: `MaterialBaselines.cs` fixtures (sky_sun, EXACT, align 256): every surface target byte-identical except identity; path traced 64 spp tile_max 0.0026; HDR deferred_vsm tile_max 0.23 to 0.25 and stochastic 0.71 to 0.73, launch noise (c1 measured 0.37 to 0.40 and 0.92 to 0.94 pre against pre). `ProgramDynamic.cs`, `ProgramInstance.cs` (raster; path traced twice, byte-identical on all five steps after D19), `ProgramLifetime.cs` and `ProgramGrowth.cs` (raster and path traced; 17 families, mixed 0, resolver mismatches 0, 14 to 18 growths bound) pass with min capacity 1 and validation on; 0 shaders compiled in the raster runs. A temporary check read each footprint buffer back after its fill: 0 of 256 words left in 44 of 44 checks, while the answers held set words. SaveLab (raster + stochastic, census pose, r20): 0 shader compiles after one preprocess (203 and 205 requests, all hits); 16873 static objects. EvaluateMaterialGroupsPass, statistical profiler, three pre launches (D18 host) and two post: pre 1.054 (95% 1.043 to 1.064, n 30), 1.069 (1.058 to 1.079, n 46), 1.085 (1.075 to 1.095, n 53); post 1.083 (1.072 to 1.094, n 53), 1.082 (1.071 to 1.093, n 34). The post launches sit inside the pre launches' 3% spread; the means differ by 1.2%. So no regression is resolvable at launch-to-launch noise, and c1's +2.8% was launch spread. (The first c2 build, which posted a version per footprint reset, measured 1.090 and 1.090.) |
| OP6b.3a (Materials resources by lifetime class: the module extension, the render extent, surfaces and lookup tables) | Done 2026-12-11 | OP6b.3 splits in three: **3a** (this row) makes the module a graph extension that exports its surfaces and lookup tables; **3b** moves the classification buffers (primary and hit, sized from Options) into the module; **3c** merges the row records into one host table beside `PublishedMaterialState`, exports the record pool and cursor, removes `MaterialsHostSurfaceTarget` and `MaterialsHostSurfaceRecordCursor`, and runs the OP6b.3 gate. Per [Module_Resource_Ownership.md](Module_Resource_Ownership.md) §9, which lists the departures. **OpenRenderGraph:** a render extent per graph (`RenderGraph::GetRenderExtent`), set by `GraphHost::SetRenderExtent` and taken by each build with its inputs (no implicit rebuild). **ORGModuleServices:** the facade's `ModuleSetup::RenderExtent`, a `Module::ProvideExports(ExportSetup&)` hook called in the extension's `PrepareForBuild` (the graph registers export providers before the structural build, so `Setup` is too late), `NativeModuleExtension` as the module's `IResourceProvider`, and `ITextureService` (`Modules/TextureService.h`: an always-resident texture from texels). **Module:** `materials::Module` (`MaterialsModule.h`), one classification instance per `ModuleOptions::classifications` name (the primary first); each exports its surface's Frame planes (`Materials::Surface::<plane>`, `Materials::<class>::Surface::<plane>` for the others), made at the build's extent and kept while it stays, so a host's epoch graphs share one set; the four lookup tables are Persistent exports made once through the texture service. **BasicRenderer:** the Materials extension (classifications `Main` and `RayHits`) in every frame graph, bound to the existing host names (`sarp.surface.*` and the rest for `Main`, `br.reflection-hits/*` for `RayHits`); `BrModuleHost` answers `ITextureService` over the renderer's texture factory; the renderer sets the graph host's extent from the build's render resolution. Gone: `SlabLookupResources` (header, source, public-header smoke unit), `CreateCanonicalSurfaceResources` and the hit surface's `CreateTargets`. **Gate (3a):** ORG `TestRenderExtent` (none until set; a set extent reaches the next build and builds nothing by itself); `MaterialsModuleTests` (WARP, GraphHost: without an extent the build fails naming a surface export; both classifications' planes at the extent, distinct; the same objects on a rebuild at one extent, new ones of the new size at another; the tables made once with their whole contents); ctest 175 of 176, `RendererBuildInputAudit` failing only on the two new untracked `BrModuleTextureService` files (passes once they are staged). Demo, pre-stage exe against post, `MaterialBaselines.cs` fixtures (sky_sun, EXACT, align 256, deferred_vsm, stochastic, path traced 64 spp): every surface target byte-identical except identity; HDR deferred_vsm tile_max 0.32 to 0.41, stochastic 0.45 to 0.48 (launch noise, c1 measured 0.37 to 0.40 and 0.92 to 0.94 pre against pre); path traced 1 byte-identical, 2 tile_max 0.0064. With `SLAB_BASELINE_REFLECTIONS=1` (the hit surface): surfaces byte-identical except identity; HDR post against pre deferred 0.38 to 0.40 and stochastic 0.65 to 0.70 tile_max, against 0.35 to 0.37 and 0.59 to 0.63 for two pre launches, all at the same tile, mean 0.42 to 0.48% in every pair. A scratch scenario switching DLAA, Performance, DLAA (2560x1600, 1280x800, 2560x1600) with reflections on: surfaces at each extent, no errors, HDR close to the pre exe's. SaveLab (raster + stochastic, census pose, r20): 0 shader compiles in both (205 and 201 requests, all hits); 16873 static objects; 3814 rows live; EvaluateMaterialGroupsPass, statistical profiler, 1.080 ms (95% 1.071 to 1.089, n 30) post against 1.096 (1.086 to 1.107, n 36) pre; the same three errors in both logs (two Reyes atlas bindings, one publication in flight). |
| OP6b.3b (classification buffers into the module) | Done 2026-12-12 | Per [Module_Resource_Ownership.md](Module_Resource_Ownership.md) §9, which lists the departures. **Module:** makes both classifications' buffers. The bin-sized ones (pixel counts, offsets, write cursors, record bases, block sums, scanned block sums, commands; `materials::BinBuffer`) are `gpuWritten` publication families in one group, posted together at each capacity (doubling from `ModuleOptions::initialBins`, `Module::EnsureBinCapacity`) and exported as Published. The pixel list and total are Frame exports made per graph at the build's extent. Export names: the primary's are the module names, another classification's `Materials::<class>::...` (`ClassificationExportName`). **BasicRenderer:** the classification `DynamicStructuredBuffer`s, their resizes and the host-made pixel lists and totals are gone; record bases left the program table's families; the pixel-count readback reads through the module's resolver; the material state requires the module root that last grew the bins (`LatestAtLeast`), and no state is published before the module is set; the module is created right after the texture factory; `BR_MATERIAL_PROGRAM_TABLE_MIN_CAPACITY` also sets `initialBins`. Module publication resolvers take their fallback before the first publication (`UseFallbackBeforeFirstPublication`): SARP's first graph build failed with `Resource use is not scalar` on the commands' indirect-argument use. **Gate:** ctest 176 of 176 (`MaterialsModuleTests` checks bin growth through published versions and the per-graph pixel list). Demo `MaterialBaselines` (exact, deferred_vsm, stochastic, path traced 64 spp, publication validation), 3a against 3b: 63 of 76 files identical, every surface target byte-identical except identity, HDR tile max 0.33 to 0.36 deferred and 0.78 to 0.85 stochastic (mean 0.24% and 0.29%, launch noise), path traced 0.006 (mean 0); with reflections (before the fallback fix) 61 of 72 identical, surfaces identical except identity. Resolution change (`ResizeSurface.cs`, scratch, min capacity 1, validation): render 2560x1600, 1280x800, 2560x1600 with RT reflections; the bins grew 1 to 8 to 16 through published versions with no frame-boundary resize; families 30, growths 12, mixed 0, resolver mismatches 0, 318 frames validated, 0 errors. `ProgramGrowth.cs` raster and path traced (min capacity 1, before the fallback fix): passed, mixed 0, 0 errors. SaveLab (raster + stochastic, r20): 0 shader compiles (201 requests pre, 205 and 203 post, all hits); 16873 objects in both; rows 3814 pre, 3816 then 3814 post (load-time spread, as the 14 to 16 programs); no coalescing; the same three streaming errors in both. EvaluateMaterialGroupsPass, statistical profiler: 1.007 ms (95% 0.998 to 1.017, n 30) pre, 1.069 (1.058 to 1.079, n 65) and 1.037 (1.026 to 1.047, n 32) post, within the launch-to-launch spread of earlier rows (1.050 to 1.096). |
| OP6b.3c (host row table, record pool and cursor; the OP6b.3 gate) | Done 2026-12-12 | Per [Module_Resource_Ownership.md](Module_Resource_Ownership.md) §9, which lists the departures. **Module:** owns the program storage group `Materials::Programs` (rows, constant blocks, spans, dynamic offsets, dynamic and per-instance records, bin record words; `materials::ProgramBuffer`) and exports it as Published; the host's families join it (`RegisterProgramHostFamily`) and post with it (`PostProgramStorage`). The record pool (`gpuWritten`; `GrowRecordPool`), its cursor and the footprint words (`gpuModified`) are module families; the pool and cursor are exported as `Materials::Surface::RecordPool` and `RecordCursor`, bound to the existing host names. The module shaders read the planes and the cursor by export name; `MaterialsHostSurfaceTarget`, `MaterialsHostSurfaceRecordCursor` and `MATERIAL_SURFACE_TARGET_*` are gone. **BasicRenderer:** one row record per material table row (`Builtin::MaterialPrograms::RowRecords`, 40 bytes: binding, proxy row, ray-hit bin, displacement, forward buckets; `materialRowRecord.hlsli`) replaces the binding table and four per-row tables, in the module's group, not beside `PublishedMaterialState` (departure); bucket flags stay a family of their own. Old-path counters are a `gpuModified` host family reset after each readback; the startup fallbacks are one-element indexed buffers. The program table is made when the module is set. BasicRenderer registers no `Materials::` name and no materials buffer is a `DynamicStructuredBuffer`. **Workarounds** are now tracked in [Materials_Cutover.md](Materials_Cutover.md) §7 (W1-W11, seeded from earlier records; 3c added W11). **Gate (OP6b.3):** `build.cmd 16 all` clean; ctest 176 of 176 (`MaterialsModuleTests` also checks the program exports, a host family posted with the storage, and record pool growth through a new version). Preprocess (SaveLab): 37 programs, 0 gaps, 0 did not compile. Demo, 3b exe and shaders against 3c, `MaterialBaselines.cs` (exact, align 256, deferred_vsm, stochastic, path traced 64 spp, publication validation), two launches each: every surface target byte-identical except identity; HDR tile_max post against pre deferred 0.48 to 0.66, stochastic 0.23 to 0.62 (mean 0.39 to 0.60%), against pre-pre 0.38 to 0.40 and 0.22 and post-post 0.37 to 0.45 and 0.77 to 0.80: launch noise; path traced byte-identical or tile_max 0.0057, mean 0, in every pair. The first post launch timed out at 60 s compiling the changed module shaders (the demo is not preprocessed). With reflections (`SLAB_BASELINE_REFLECTIONS=1`, rerun after 3b's fallback fix): surfaces identical except identity, HDR tile_max 0.11 to 0.16 deferred, 0.57 to 0.61 stochastic. `ProgramGrowth.cs` raster and path traced (min capacity 1, validation): pass, 27 families, 28 and 24 growths, mixed 0, resolver mismatches 0, 0 errors; the raster run grew the record pool to 3178496 words through a new version. `ResizeSurface.cs` (scratch; 2560x1600, 1280x800, 2560x1600 with RT reflections): 14 growths, 370 frames validated, mixed 0, mismatches 0, 0 errors. SaveLab (raster + stochastic, census pose, r20), interleaved pre, post, pre, post: 0 shader compiles (201 requests, all hits or absorbed, each launch); 16873 objects, 14 programs, 3814 rows live in all four; no coalescing; the same three errors (two Reyes atlas bindings, one publication in flight). EvaluateMaterialGroupsPass, statistical profiler: pre 1.100 (95% 1.084 to 1.115, n 120) and 1.134 (1.119 to 1.150, n 120), post 1.107 (1.091 to 1.123, n 120) and 1.133 (1.122 to 1.145, n 115): flat (3b's 3 to 6% was launch drift). |
| OP6b.4 (identity out of the module) | Done 2026-12-12 | Per [Module_Resource_Ownership.md](Module_Resource_Ownership.md) §9, which lists the departures. **Module:** names no SARP resource and writes no SARP record. `surface::Target` has no host name (export plane only, `surface::plane::*`); `evaluation::Pass` declares the export names through `resourceName`; `CreateTargets` takes the record stride (`ModuleOptions::surfaceRecordStride`). Identity is a host hook (OD22): with `MATERIALS_HOST_SURFACE_IDENTITY`, the program kernel calls `MaterialsHostWriteSurfaceIdentity(pixel, info.identity)` after the surface write and `MaterialsWriteSurface` calls `MaterialsHostWriteContributorIdentity`; `materialSurfaceIdentity.hlsli` became `materialSurfaceGuides.hlsli` (guide writes only); the slab flag, slab closure payload and no-material-row values left `slabTypes.hlsli` and `materialSurfaceWrite.hlsli`. `MaterialsModuleOwnBoundaryAudit` rejects "sarp" in any case, comments included. **BasicRenderer:** `BrSurfaceNames.h` maps planes to `Builtin::Surface` (the SARP strings, unchanged); the bindings, the main evaluation's new `resourceName` and `BrRayHitResourceName` use it; `BrModuleHost` sets the module's host naming (W13); `materials_surface.hlsli` holds the hook, the `SARPSurfaceRecordV1` write and the three values; the program pixel and the terrain write fill and pass the record. **SARP:** `SARPContributorAbiAudit` reads the three values from BasicRenderer's `materials_surface.hlsli`; SARP's host gained `surface.pick` on its control pipe (the gate harness's pick check). **Gate** (SARP `scripts/materials_gate.py`, pre side the OP6b.3c commit): `build.cmd 16 all` clean; ctest 175 of 176, the one failure `RendererBuildInputAudit` reporting the new header untracked (0 violations against an index with it added). Preprocess (SaveLab): 37 programs, 0 gaps, 0 did not compile. Demo against the reference set: baselines, reflections, dynamic, instance, instance-pt, growth (27 growths), growth-pt (24), lifetime and resize all pass; every surface target byte-identical except identity, whose packed word is identical; raster HDR mean 0.29 to 0.61%, path traced tile_max at most 0.0057; publication validation mixed 0, mismatches 0. SaveLab (r20) pre, post, pre, post: 0 shader compiles (201 requests each); 16873 objects, 14 programs, 3814 rows in all four; the same two error kinds pre and post; `surface.pick` records at four pixels identical pre and post. EvaluateMaterialGroupsPass, statistical profiler: pre 1.076 and 1.035 ms, post 1.060 and 1.077: flat. |
| OP6b.5 (the program host as one interface; the module's shader roots; OP6b closes) | Done 2026-12-12 | Per [Module_Resource_Ownership.md](Module_Resource_Ownership.md) §9, which lists the departures. **Module:** `materialProgram.hlsli` gives the three storage hooks as defaults: `MATERIALS_PROGRAM_STORAGE_MODULE` reads the module's program tables (per-frame records by instance row, per-instance records by stable scene id and program); `MATERIALS_PROGRAM_STORAGE_INLINE` reads one compiled-in block (`MATERIALS_PROGRAM_INLINE_BLOCK`, `_ROWS`; span entry = role id), the host keeping the dynamic-row load. The kernel writes footprints into `Materials::Programs::Footprints` (`MATERIALS_PROGRAM_FOOTPRINTS`, needs module storage) and encodes glints itself (`MATERIALS_PROGRAM_GLINTS`, `MaterialsKernelGlintWords`); `MATERIALS_HOST_FOOTPRINT_TARGET` and `MATERIALS_HOST_GLINT_WORDS` are gone. New host hooks: `MaterialsHostStableSceneId(s, out instanceRow, out program, out stableSceneId)` and `MaterialsHostDefaultGlintUv(input, out uv, out dUVdx, out dUVdy)`. `materials::RegisterShaderRoots` (`Materials/ShaderRoots.h`) registers `MaterialsShaders/`, `MaterialsPrograms/` and `MaterialsKinds/` (closing kind registration, writing the registered kinds' HLSL) in one call; `materials::kProgramHostInterface` = `materials.program.host`. **BasicRenderer:** registers that interface (`BrProgramHostInterface.h`: include, `MATERIALS_PROGRAM_HOST_FILE`, the row records and program tables as SRVs, footprints as UAV); the evaluation and hit evaluation (`DeclareProgramHostReads`), the path tracer's programs and the program bins' defines take it; CLod's shade interface (forward, AVBOIT) and displacement interface append its list (displacement: the point subset). `BrModuleShaderRoots.cpp` registers `MaterialsHost/` and makes the module call. `materials_program_host.hlsli` lost the three loads, the footprint target and the glint encoder. **SARP:** grass uses the inline variant (`GrassMaterialProgram.cpp` defines `MATERIALS_PROGRAM_INLINE_BLOCK`/`_ROWS`). The harness: demo errors are compared with the reference's signatures (`demo_errors.json`), demo compiles get their own line (fails on an artifact compiled twice in one run), SaveLab errors are judged after every launch (a pre launch after a post one now excuses it), and the timing line states the delta. **Counts against the survey (§2.6):** program-path shader hooks 12 (classify 2; program types 2 + fetch, input, space matrix, sample role, field surface; pixel 1; stable id 1; default glint UV 1), target about 12; outside that target the host still implements 11: surface and identity 6 (`MaterialsHostSurfaceView`, `MaterialsHostSurfaceWriteTargets`, the identity type, `MaterialsHostWriteSurfaceIdentity`, `MaterialsHostWriteContributorIdentity`, `MATERIALS_HOST_SURFACE_IDENTITY`) and the terrain evaluation 5 (`MaterialsHostPixelSample`, `MaterialsHostResolvePixel`, `MaterialsHostFinishPixel`, `MaterialsHostWriteSurface`, `MATERIALS_HOST_SURFACE_WRITE`; OP7). Host-made named resources 2 (row records, bucket flags), target about 2. Host prefixes for materials 1 (`MaterialsHost/`) plus the module call, target the same. `MaterialsHost/` files 6 (classify, program binding, program host, program pixel, surface, terrain evaluation), target 3 plus the terrain file. Hair still implements the storage hooks (its files are the hair session's). **Gate** (pre side the OP6b.4 commit): `build.cmd 16 all` clean; ctest 175 of 176, the one failure `RendererBuildInputAudit` reporting the new header untracked (passes against an index with the three new files). Preprocess (SaveLab, cold after the prefix re-key): 37 programs, 0 gaps, 0 did not compile; 3 recorded bundles dropped (grass resolves recorded with the old `SARP_GRASS_PROGRAM_BLOCK` defines). Demo: baselines, reflections, dynamic, instance, instance-pt, growth (28 growths), growth-pt (24) and lifetime pass, every surface target byte-identical except identity; raster HDR mean 0.01 to 0.57%, path traced tile_max at most 0.0027. Resize failed once with an alias placement error in Hair passes (D20) and passed on a second post launch and a pre launch. Demo compiles 35, all first use of the changed shaders (26 `EvaluateMaterialGroupCS` program bins, 9 `pathTrace.lib`, dependency changed), none repeated. SaveLab (r20) pre, post, pre, post: 0 compiles (201 requests each); 16873 objects, 14 programs, 3814 rows in all four; the same two error kinds; picks identical. EvaluateMaterialGroupsPass, statistical profiler: pre 1.055 and 1.053 ms, post 1.083 and 1.091: post above both pre launches by 2.7%, under the 3% rule (OP6b.4's two pre launches differed by 3.9%); the shader and pass-declaration changes read as neutral, a DXIL diff was not made (the renderer's generated prologue). hdr-noise (once per phase): pre-pre tile_max 0.979 mean 0.50%; post-post 0.560, 0.37%; post-pre 0.342, 0.26% and 0.957, 0.35%: the change is inside launch noise. W13 stays (the program host interface gives the surface-name call sites no host). |

Open issues (not blocking a gate):

- **Demo graph builds fail on alias placement with terrain RVT** (seen 2026-12-10, OP5 stage 3f; fixed 2026-12-10,
  stage DT). A staged build's frame placement packed resources over legacy-interop textures the running graphs still
  held. ORG `Keeping` now holds those pins' bytes. Materials_Cutover.md §5 "Stage DT".
- **Host geometry variants are built on demand** (OP5 stage 3f; Materials_Cutover.md §7 D1, owner ruling 2026-12-10).
  They must compile when the material binds, and the preprocess must warm them. Scheduled for stage 5.
