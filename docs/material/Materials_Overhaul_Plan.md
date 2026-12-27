# Material system overhaul: a compiled graph language with run-time composition

Proposed 2026-12-08. Status: proposal, nothing started. It answers [Materials_System_Gaps.md](Materials_System_Gaps.md)
(the "gaps doc") and replaces the paused [reuse plan](Materials_Reuse_Plan.md). It builds on the parts of the
[slab plan](Slab_Implementation_Plan.md) that hold up: the operator semantics (its §4.3), the closure and cover kind
contract (Phase 5b) and the closure lighting API. The decisions in §13 need an answer before OP1 starts.

**Renamed 2026-12-21 (AP1):** the library's MaterialX prefix `br_`/`br*` is `orgm_`/`orgm*` (`brlib` is `orgmlib`), with no read
alias. §1 to §9 use the new names; §10 onwards is dated history and keeps the names it was written with.

**Moved 2026-12-21 (AP2):** the C++ API is `org::materials` (`materials` before), `org::materials::graph` (`slab::mg` before) and
`org::materials::skyrim`, included as `<ORGMaterials/...>` (`Materials/`, `SlabCore/` and `MaterialsSkyrim/` before), with internal
headers in `detail/`; `slab` stays the closure-model language's namespace. §1 to §9 are updated.

**Split 2026-12-21 (AP3):** the module is two libraries, `ORGMaterials::Core` (SlabCore, the program runtime and everything else
without OpenRenderGraph) and `ORGMaterials::Org` (the module object, the passes, the surface contract, closure lighting, contributor
programs); the targets `SlabCore` and `ORGMaterials::Materials` are gone. Kinds register under their module's name, against the id table
`slab::kKindIdReservations`; `slab::ParallelFor` takes a host's executor.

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
  a custom library, `orgmlib`, that defines our closure kinds, operators and external-value nodes as MaterialX node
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
checked node and not a convention. Added by `orgmlib`: typed texture handles beyond 2D (array, 3D, cube) and `surface`,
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
`tangent`, `texcoord`, `geomcolor`, `time`, `frame`). Any other source is `orgmlib`'s `external` node, with the same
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
| Raster and path tracer agree | The same operators, sources and plans in both. (As built in OP7.6, composition is a pass after primary evaluation and the path tracer composes nothing until it gets a continuation over the compose pass: the owner's answer 5 of the blend study, W59.) |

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

**(b) Overlay sources, composed after evaluation.** A module registers an overlay source: for a sample, it yields a
signed distance (what the weight policy reads), an operator and a normal-form surface, evaluated only where the weight is
above 0. Since OP7.6 (Materials_Blend_Approach_Study.md R1-R3) the module's compose pass applies them after evaluation, over
a list of the pixels the classification marks as composing, decoding the stored surface and refitting with plans read as
data; programs know no source and are not recompiled per source or per opt-in. An object opts in through its row record
and its overlay record (no compile, no graph rebuild). Decals are not overlays: OP7.5's screen overlay was deleted in
OP7.6a (owner, Materials_Decal_Review.md §6), and decals draw as geometry (opaque and tested decals in the visibility
buffer, blended ones forward through AVBOIT; §11.2's decal stage). The `Screen` source domain is gone.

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
4. **A mesh instance flagged to blend** runs its own program unchanged. The compose pass then computes the weight from
   the source's policy: a height blend on the sample's distance below the terrain's surface (the mesh's `blend.height`
   offset was dropped in OP7.6, owner's answer 4 of the blend study), and applies `MixOver`.
5. **The fit** brings the pixel to budget. Within budget the mesh keeps its own closures and normals, and the terrain's
   closure its own, so the seam shows two materials side by side, not a blend of their parameters. Over budget, the
   terrain closure merges with the nearest mesh closure by `Merge`.
6. **Geometry.** The blend also wants the mesh's shading normal to approach the terrain's near contact. That is a
   property of the source's surface (its closure carries the terrain normal), so it needs no extra mechanism.

Cost: one flag test per pixel of opted-in instances; where the weight is non-zero, one cache sample and one extra
closure. Meshes that do not opt in pay nothing, and no shader is compiled per pair. (As built in OP7.6: the classification
lists opted-in pixels; the compose pass decodes, composes and re-encodes them; pixels over the budget take a second pass with
the plans. Measured in §17's OP7.6a row.)

Decals draw as geometry, not as overlays (Materials_Decal_Review.md; OP7.5's screen overlay was deleted in OP7.6a).
Wetness is a `Field` source with
`LayerOver` and a thin water slab. Porous darkening of the base is a modification of the base's inputs, not a
composition, and belongs in the material's graph as an input (`weather.wetness`).

## 8. Extension points

As built at OP9's close (2026-12-16; OP8's close, 2026-12-15, with OP9's additions). The column "How" names the entry point; "Example" the in-tree user that proves it.

| Extension | How | Notes | Example |
|---|---|---|---|
| Input (provider) | §3.3. Host inputs: the host's registry (`ContentProgramProviders`). Modules: a provider library (MaterialX `orgm_external` declarations and `nodedef`s with `orgmhlsl`), registered by the host with `org::materials::RegisterProviderLibrary(path, shaderRoot)` (OP8.2). MaterialX reads the document (`ORGMaterialsMtlx`) where the host installed the reader; otherwise `ORGMaterials` loads its checked-in serialized form `<library>.mtlx.bin` (tool `MaterialsProviderLibraries`, check `MaterialsProviderLibrariesCheck`; OP9.7b). | Three shapes: `Function`, resource view (world-planar and UV addressing; screen and instance not built, W94) and geometry stream (a mesh's named CLod attribute set behind the host's per-mesh table, OP8.3). Late registration recompiles exactly the dependents (`ProviderDependents`). A resource view can be a record list (`orgmrecord` records; `orgm_list_count`, `orgm_list_get_<type>`, OP9.2), which a bounded `fold` iterates (OP9.3: sum, `Mix(Parameter)`, argmax, `Mix(Exact)` with max at most 4). Missing cases take the declaration's default and are noted (debug view, output type 80; W98). | `Plugins/ExampleMaterialProviders`; terrain's `terrain_providers.mtlx` (its `land` fold over the region's layer list, OP9.4); the demo's `demo.splats` list |
| Custom node | §3.4: a `nodedef` with an `orgmhlsl` implementation, or a registered `Function` provider of its name. Optional CPU twin (LS2). Texture handles are graph values (`filename` inputs, or `orgm_list_get_filename` from a record, OP9.2). | Custom surface nodes (OP7.2) output one Slab closure, with or without a glint (W28). | terrain's `ND_terrain_surface` (`M_terrain`); `pom_texture_handle.mtlx` |
| Library surface function | An `orgmlib` function written in MaterialX (checked-in node tables), called by an importer or a document: glTF, OpenPBR, Standard Surface and UsdPreviewSurface (`orgm_usd_preview_surface_*`), and SlabCore's `orgm_gltf_material` (OP9.5, OP9.6). | glTF stores the call's arguments (`GltfMaterialArguments`, scene cache 7); USD networks and `sourceAsset` documents build graphs through `MaterialSurfaceShaders` and `BuildSurfaceNetwork` (manifest 13). NIF content and USD displacement still lower a `MaterialDescription` (W138, W139; OP11). | the glTF and USD importers; `gltf-extensions`, `usd-materials` |
| Closure kind | `org::materials::RegisterClosureKind(model, shaderRoot)` (OP8.1): a `ClosureKindModel` (evaluate, albedo, sampling, shape, `RecordInputs`, `EncodeRecord`, `FromBase`, cover role, CPU twin) and an HLSL struct implementing `ISlabClosureKind`; ids 16-31. | Stored as a Slab base plus a record of 16 or 32 B (layout 8). Per-pixel inputs from the graph; any number per pixel within the budget. The fit merges or folds it through the generic `ToSlab` (from its shape and albedos), not a per-kind `Merge`. | `EXTERNAL_DIFFUSE`, `EXTERNAL_TWO_TONE` |
| Cover | A closure kind's role (`CoverModel`, `MakeCover`), registered with its closure kind (Q3 (c)). | No standalone cover kind (`RegisterCoverKind` removed in OP8.1): a cover is its closure's interface and stores nothing of its own. | `TEST_VEIL` (tests) |
| Closure extension | `org::materials::RegisterExtensionKind(model, shaderRoot)` (OP8.1): an `ExtensionKindModel` (interface, units, parameters, `Encode`, `PayloadOf`, CPU twin) and its HLSL; ids 16-31. | Up to two per closure, in 16-byte units, listed in the record's extension table. Each interface has its lighting dispatch (OP9.5b): Distribution modulates the specular lobe, Fresnel scales it by `FresnelFactor` over Schlick's, Frame turns the closure's local frame (`TangentFrame`) and scales the lobe (`FrameModulation`). Each has a drop-or-bake fit move (Distribution drops; Fresnel and Frame `Bake` into F0, F90 and roughness). Glint is the first Distribution extension. | `EXAMPLE_BRUSH`; `TEST_RIPPLE` (tests); the Materials module's `THIN_FILM` (Fresnel) and `ANISOTROPY` (Frame), registered by `org::materials::RegisterGltfExtensionKinds` |
| Overlay source | §7.2 (b), `ORGMaterials/OverlaySources.h` (OP7.1, OP7.6a): a distance function and a surface function, a weight policy and a near limit. | Composed after evaluation in the compose pass, raster only (W59, W60). | the terrain source; `demo.ground` |
| Contributor | `org::materials::RegisterContributorProgram(graph, providers, options)` (OP8.4): any surface graph, the host's providers injected; with `records`, a full surface through `MaterialsWriteSurfaceForm`. | The pass owns its geometry and fetch (its own program host). Raster only: no hit-side write (W99). Hair registers through it with an OpenPBR graph (`BuildOpenPBRSurface`), as grass does. | `Plugins/ExampleContributor` (coat); SARP grass (one slab) |

The generic kind tests (`SlabKindGenericTests`, CPU; `SlabKindGenericGpuTests`, GPU against CPU) run over every built-in and
registered kind: albedo, sampling, pdf, average albedo, layering under every cover (the furnace), `FromBase`, cover roles,
and an extension's mean-1 modulation and encoding. Since OP9.1 they also check, per kind, `ToSlab`
(albedo at normal incidence and over directions, and the average, against the kind) and the energy of a `Merge` of two
`Mix` siblings, and reciprocity (`f(l, v) = f(v, l)`; Slab's multiple-scattering term is held to a looser limit because it is not exactly reciprocal). On the
GPU the same fit checks run over random forms with every registered kind in `MaterialsSurfaceGpuTests.registered`.

## 9. Authoring and content

- **MaterialX documents are the authoring and interchange form** (§3.0): the standard library for values, `orgmlib` for
  surfaces and external values. `MaterialGraph` is what they load into, and it also has a builder API (C++, and the C#
  scenario bindings) for importers and tests. Content caches store the material's source (a library call's arguments, a
  network or a document reference), and the program set is its own archive (OP9 Q2 (b), amending OD9; OP9.7).
- **Standard library** of graph functions: `OpenPBRSurface`, `GltfMetallicRoughness` and the `KHR_materials_*`
  extensions, `TerrainLayer`, triplanar and parallax addressing, normal blending.
- **Importers produce graphs.** glTF and USD call library functions (OP9.5, OP9.6). NIF still lowers a
  `MaterialDescription` to `orgm_openpbr_surface` (OP11's). Graph sources' rows come from their graph and program since CS1b; NIF and USD displacement rows still come from descriptions.
- **SARP** (OP11, §11.5). A Skyrim library with one function per lighting-shader type (default, environment map, glow, parallax,
  multilayer parallax, skin, hair, eye, tree, LOD, land). Vertex colour and vertex alpha become inputs and multilayer
  parallax a real `Layer`. `AssetBridge` and the protocol path call it. The static path lowers offline: caches store
  the material's source and the preprocessor compiles the program set into the archive (OD9 as amended by OP9 Q2 (b)). The surface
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
| **OP9** Content: the library side (re-scoped 2026-12-15, §11.5) | Kind and fit correctness (the Fuzz cover's furnace excess, reciprocity, the energy-correct Sink); texture handles as values and record lists; the bounded `fold`; the terrain's `land` function measured against the custom-node terrain (LS6); glTF and USD materials through library functions (MaterialX's surface shaders, `KHR_materials_*`, MaterialX networks in USD); offline program sets and cache formats, with a BasicRenderer preprocess. | Each stage's gate in §11.5. At the close-out: every new fixture in deferred, stochastic and the path tracer; LS6 decided by measurement; warm demo and SaveLab runs compile nothing; cache trees verified as SARP's preprocessing doc describes. |
| **OP10** Optical features (planned 2026-12-17, §11.7; ahead of Skyrim content by the owner, 2026-12-17) | Anisotropy and the thin film completed (sampling, stretched image-based light, OpenPBR and standard_surface inputs); Fresnel and coat corrections (F82 edge tint, the coat's effect on the base); specular haze; the interior contract (a transmission lobe, an interior extension, the path tracer through surfaces); thin-walled and diffuse transmission, the thin scattering medium; subsurface scattering (a path-traced random-walk reference, the hybrid of traced low orders and diffusion on hardware ray tracing, screen-space diffusion without it); specular transmission, volume absorption and dispersion. | Each stage's gate in §11.7. At the close-out: every feature has a fixture judged in deferred, stochastic, forward and the path tracer against the path tracer's reference; energy and sampling tests per feature; costs published per feature; warm demo and SaveLab runs compile nothing; no importer drops an input silently. |
| **OP11** Skyrim content (split from OP9 on 2026-12-15) | The Skyrim library and SARP's lowering (§9), SARP's static and protocol materials through library graphs and OP9.7's program sets, SARP's cache formats, SARP's grass opting into a coat if its content wants one (OP8 Q1). SARP binds its surface names and identity through OP6b.4's host hook (§11.1). Renumbered from OP10 on 2026-12-17; follows OP10's close-out. Stages in §11.8 (planned 2026-12-20). **Closed 2026-12-20** (§17 "OP11 close-out"). | SARP statics and protocol materials render through library graphs; cache trees verified as the preprocessing doc describes; SARP's identity readers unchanged in output. |

Optical extensions are OP10 (§11.7), each delivered with the per-feature template of slab plan Phase 6. Anisotropy, the
thin film, F82 and the thin scattering medium are kind or extension features as this paragraph used to say of all of them;
transmission, thin-walled translucency and subsurface are not: they need a transmission lobe in the closure contract, an
interior description in storage and the compiler, and path-tracer and screen-space machinery outside any kind (§11.7
"What the template claim gets wrong").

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
| **OP6.3** Class 3: rich raster sample and coverage hook | `clod.material.raster` changes in place again: CLod hands a raster sample (UV sets on demand, vertex colour, position, instance, time) to a host coverage hook, which the host implements by calling the program's coverage slice (`MaterialsEvaluateCoverageKernel`). Raster bins by coverage program; an any-hit per coverage program; inline queries per §16 item 6 (a baked approximation or a generated switch). The coverage-only kernel for AVBOIT occupancy and capture. CLod still names no material concept. | Programmable-coverage fixtures in raster, shadows, rays and AVBOIT; class-3 cost reported per program; classes 0 to 2 unchanged in time. | OP6.1, OP6b.2 (class-3 bins are registered through the module's runtime) |
| **OP6.4** Displacement slices | Displacement binned by displacement program; the gate on `MaterialInfo` (`heightMapIndex`, `geometricDisplacementEnabled`, `heightUvSetIndex` in `materials_program_pixel.hlsli` and `ClodHostHasMeaningfulDisplacement`) comes from program metadata. Programs with equal displacement slices share one. | Displacement fixtures in raster, shadows and rays; the displaced panel equal to its stage-4c2 baseline; no program-path read of `MaterialInfo` for displacement. | OP5c.2 |
| **OP6.5** Forward keys from programs; empty steps | Forward bucket and geometry-variant keys follow program metadata (UV sets, vertex colour, alpha test, two-sided; counted but not applied since Materials_Cutover.md stage 10). Empty bin steps go (programs-on evaluation cost more than programs off: a GPU-side step list or fewer registered bins). | Forward fixtures within tolerance; SaveLab evaluation at or below programs-off (the programs-on overhead closed or attributed). | OP6.1 |
| **OP6b.1** Resource ownership in ORG and ORGModuleServices | Per [Module_Resource_Ownership.md](Module_Resource_Ownership.md) as OD21 settles it. Recommended: `ModuleManifest::exports` with lifetime classes, `ModuleBindings::supplied`, kept state keyed by extension id in `GraphHost` (C1); `IModulePublicationService` with BasicRenderer's implementation over its state graph and a default over ORGModuleServices' `StateGraph` (C2). First user: Transparency's `OitAvboitPersistentState` leaves `ProducerPersistentState`. | ORG tests: an unsupplied export is provided by its module, a supplied one by the host, a missing one fails naming module and export; an ORGModuleServices test grows a published buffer while frames run and every frame binds a version it accepted; AVBOIT images and fit behaviour unchanged across a rebuild. | OP5c |
| **OP6b.2** Program runtime into the module | The split in the table below. BasicRenderer's `BrMaterialProgramTable` becomes a host adapter: material-row maps, geometry and consumer variants, pipelines. The module's runtime is handle-based (the host holds instance handles; the module frees an instance after its last handle and the grace period) and publishes its storage through OP6b.1's service. | A headless module test registers programs, binds instances, posts dynamic and per-instance values, publishes and retires them with no BasicRenderer code; `MaterialsModuleOwnBoundaryAudit` green; images bit-identical; SaveLab counts exact, binding times within noise. | OP6b.1 |
| **OP6b.3** Materials' resources by lifetime class | The module exports its surface targets, lookup tables, classification buffers (one set per classification instance the host names), record pool and cursor and program storage, by the classes of the design's §4. BasicRenderer binds the surface exports to `Builtin::Surface::*`, merges its row data into one row-record table published beside `PublishedMaterialState`, and stops making resources under `Materials::` names. `MaterialsHostSurfaceTarget` and `MaterialsHostSurfaceRecordCursor` go. | No BasicRenderer registration of a `Materials::` name; no materials buffer is an `IDeferredBackingResizeClient`; record-pool growth and bin-capacity growth exercised on the stress scene through published versions; SaveLab counts exact, frame time flat. | OP6b.2 |
| **OP6b.4** Identity out of the module | The SARP record (`materialSurfaceIdentity.hlsli`, `MaterialsProgramPixel::record`) and the `sarp.surface.*` names (`SurfaceContract.h:35-42`) leave the module. Identity becomes a host hook or payload (OD22); BasicRenderer implements it from its own row (the `MaterialInfo` identity fields read at `materials_program_pixel.hlsli:772-783` today) and binds the SARP names, keeping their strings, so SARP's code needs no change. `SARPContributorAbiAudit`'s text checks of the slab flag and payload profile follow the identity code to BasicRenderer's host file (a SARP commit with the bump). | `MaterialsModuleOwnBoundaryAudit` rejects `sarp`/`SARP` in the module; SARP SaveLab identity readers (pick, protocol readback) give the same values; images bit-identical. | OP6b.3 |
| **OP6b.5** The program host as one interface | The program host registers as one shader interface with its resource list (as `DeclareCLodShaderInterfaces` does), declared by evaluation, hit evaluation, forward/AVBOIT, the path tracer and ray-hit passes. The storage hooks get module defaults over its own tables, with an inline-block variant for contributors; the host keeps a stable-scene-id hook and a default glint UV hook. One module call registers the module's shader roots (`MaterialsShaders/`, `MaterialsPrograms/`, `MaterialsKinds/`). | The survey's counts re-measured: about 12 hooks, 2 host-made resources, 1 host prefix; images bit-identical. | OP6b.3 |
| **OP7** additions | Terrain as a program registers through the module's runtime. CLod's terrain special cases become host hooks or generic paths: `CLOD_RASTER_FLAG_TERRAIN` and its hit-group contribution `2u` (a host contribution hook), `CLOD_GEOMETRY_FEATURE_TERRAIN`/`PSO_TERRAIN` in the fetch, `VISBUF_REYES_TERRAIN_*`, `clod.material.displacement.terrain`; `CLodMaterialPaletteEntry` becomes an opaque payload. The terrain evaluation hooks (`materials_evaluation.hlsli`, `MATERIALS_HOST_SURFACE_WRITE`, `materialEvaluation.hlsli`, `materialHostSurfaceWrite.hlsli`), the terrain region scan copy (`materialPrefixSum.hlsl`) and `TerrainLayerInfo.glintParameters` go. `OldPathCounters` and `oldPathCounters.hlsli` are deleted (S4). | OP7's gate; no CLod public header names terrain or a host bin; no `MaterialInfo` evaluation field left. | OP6b.2 |
| **OP8** additions | `RegisterContributorProgram` becomes a module API with host-injected providers; the resource-view provider of the example module uses OP6b.1's exports. The external route (OD27): an out-of-tree module reaches these features only through ORG's C contributor ABI, so each feature it needs gets a C form queried through `ORGRenderGraphAPI::QueryService` with an id, a service version and `structSize`: a shader service that compiles the module's HLSL against the host's registered prefixes and interfaces, and answers whether an interface id is present; the root ABI version in `ORGPipelineService` (its reserved field); exports and published buffers as C descriptors. `ORGContributorSample` exercises them. Whether OP8's example module must load as a DLL is OD27's second part. | OP8's gate; if the example loads as a DLL, it registers, compiles HLSL that calls a host interface, and is refused cleanly when its API version or a struct size is wrong. | OP6b.5 |
| **OP11** additions (OP9's until 2026-12-15, §11.5) | SARP binds the surface names and implements identity through OP6b.4's hook in its own lowering. | OP11's gate. | OP6b.4 |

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
| `BrMaxStoredClosures`, `GetStats` | Module | Program facts. |
| The program host's root constants (`VISBUF_VOXEL_MATERIAL_BIN_INDEX` 12, `MATERIALS_HOST_PROGRAM_BINDING_ROWS` 18, `MATERIALS_HOST_RAY_HITS_BUFFER` 19; formerly `kProgramBindingRowsConstant`, `kRayHitsConstant`) | Host | Its root-constant range, `shaders/PerPassRootConstants/materialsHostRootConstants.h` (OP5c.2). |
| `OldPathCounters` and its readback | Host until deleted in OP7 | Diagnostics of the old path. |

**Decisions (owner).** OD21 (C), OD22 (a) and OD26 (a) were accepted 2026-12-11 as recommended; the table keeps the options considered. OD27, added the same day when the owner reconsidered OD24 and OD26 for external DLLs, was accepted as (d) the same day; it narrows OD24 and OD26 without reversing them.

| ID | Choice | Recommendation | Blocks |
|---|---|---|---|
| OD21 | Resource ownership: (C) lifetime classes in ORG core plus a publication service in ORGModuleServices; (C') the same in the facade only; (B) keep the bespoke per-module pattern | C ([Module_Resource_Ownership.md](Module_Resource_Ownership.md) §5) | OP6b.1 |
| OD22 | Identity: (a) a host hook the kernel calls after the surface write, with the pixel's context (material row, instance, sample); (b) an opaque host payload carried in instance data | (a): the data is already the host's; no bytes added to instance rows; compiled out for a host without identity | OP6b.4 |
| OD26 | The C++ services' `kVersion` in `IModuleHost::QueryService(id, version)`: (a) drop it with the shader suffixes; (b) keep it | (a): every module and host compile together, as the shader ids do; the id-keyed lookup stays | OP5c.3 (the last item only) |
| OD27 | Accepted 2026-12-11: (d), with (i) for OP8 (added 2026-12-11, survey §4.1). Versioning with external DLLs in view: (a) per-contract versions everywhere; (b) no versions anywhere; (c) one top-level version over the whole external surface; (d) two boundaries: the C contributor ABI keeps one API version plus `structSize`/`apiVersion` and C service versions; C++ module interfaces and shader contracts are source contracts with no hand versions and never cross a DLL as binaries; a future C++ DLL loader would check a generated build identity. Second part: (i) OP8's example module stays in-tree; (ii) it loads as a DLL through the C ABI, which pulls the C shader service into OP8 | (d): it versions what a loader can check and nothing else; hand versions on C++ classes cannot catch STL or toolchain drift, and on HLSL they repeat what the compiler checks. (i): no module needs the DLL route yet; the C forms land with the first one that does | OP5c.3 (wording only), OP8 |

### 11.2 OP7 stages (planned 2026-12-12)

OP7's work and gate (§11) with the "OP7 additions" row of §11.1, split into five stages; a sixth, OP7.6, was added on
2026-12-14 for the blend study's R1-R5 ([Materials_Blend_Approach_Study.md](Materials_Blend_Approach_Study.md) §7.1; §13
"Blend approach"). Each stage gate is the harness's full
run: `pre-snapshot --git-head` at the stage's start; at its end `deploy preprocess`, then `full-build ctest demo savelab --sides
pre,post,pre,post` (and `timing` where a stage names a pass); `hdr-noise` once, at OP7.5's end. "Images unchanged" means the
harness's `RULES` against the reference (surfaces byte-identical except identity; raster HDR mean at most 1%; path traced
tile_max at most 0.01). Where a stage changes program identity or a converter fingerprint, the pre side's SaveLab is not a
valid comparison for images, and post is judged against the reference (as in OP6.2a).

Today's state the stages start from (2026-12-12): terrain is a CLod mesh whose row keeps the old path
(`DescriptionGraphGap::Terrain`); SARP's recipe shades it in `EvaluateMaterialGroupsPass` through two fixed bins (`kMaterialBinTerrain`,
`kMaterialBinTerrainReyes`) that run `materialEvaluate.hlsl` without a program (`MaterialEvaluatePixel` → the host's
`materials_evaluation.hlsli` → `ClodEvaluateTerrain` → `TerrainEvaluateSurface` → `terrainSurfaceWrite.hlsli`); the region pass
exists but SARP runs it off. The RVT bake already calls `TerrainEvaluateSurface`. The path tracer and reflections shade terrain
in their own hit group (contribution 2) and resolve. Reyes dicing reads terrain height through `clod.material.displacement.terrain`.
The kernel's `Compose` step, `surfaceCompose.hlsli`, overlay plans (`OverlayShape`, `kOverlaySources`) and the `blend.*` slices
exist and are tested headless; no host implements `MaterialsHostOverlaySource` and nothing reads `EvaluateBlend`. The demo has
no terrain content.

| Stage | Scope | Exit gate | Depends on |
|---|---|---|---|
| **OP7.1** Overlay sources and weight policies | **Module:** overlay sources (`Materials/OverlaySources.h`): a source has a name, a domain (`Field`, `Screen`), an operator and a static shape (OD19); `OverlaySourceSet` holds a process's sources, gives their shapes to the compiler as `overlays` (every program's overlay plans; program identity changes only in a process with sources) and generates the dispatch `MaterialsPrograms/o_<id>.hlsli`: a switch over the sources' sample functions, as the coverage dispatch is. An instance's binding (source, policy and its parameters, thickness, two source parameter vectors) is a 4-row record in the per-instance table under the reserved program key `kOverlayRecordProgram` (`ProgramRuntime::SetObjectOverlay`). Weight policies in the module's HLSL (`surfaceOverlayPolicy.hlsli`, CPU twin `OverlayWeight`): `constant` (w = the weight) and `height` (the weight times a ramp over a band of the depth below the source's surface, offset by the source's offset and the program's `blend.height` scaled; §7.3 step 4), the height read through the program's `EvaluateBlend`. The kernel's compose step (`materialOverlay.hlsli`) implements `MaterialsHostOverlaySource` once for every host: the record, the host's query (`MaterialsHostOverlayQuery`: position, shading normal, pixel, depth), the dispatch, the policy. A composed pixel's record is sized by the program's overlay plans. **Host:** composition is process-wide: with registered sources, every program bin, ray-hit variant and path tracer program compiles the compose step, so the preprocess builds them with the programs and nothing compiles when an instance opts in; forward, AVBOIT, coverage and contributors do not compose (W24, W25). Public calls `RegisterMaterialOverlaySource`/`MaterialOverlaySources` (`BasicRenderer/Assets/MaterialOverlay.h`; sealed at the first program compile) and `Renderer::SetInstanceMaterialOverlay`; the demo command `material.overlay` for scripts. A demo `Field` source (`demo.ground`: a horizontal plane holding one slab) for tests and scenarios. | **§7.1 as tests:** energy (average albedo of the unfitted composition at most the weighted mean, of the fitted one within the fit's tested bound), endpoints (`w` = 0 and 1 give the base and the source), continuity (one plan for every `w`; a dense `w` sweep changes the response by at most a bound per step), CPU and WARP against the CPU twin; the policies on WARP against `OverlayWeight`. Demo scenarios `blend` (deferred), `blend-stochastic`, `blend-pt`: w = 0 equals no overlay, w = 1 matches the source's slab as a program, w = 0.5 makes half the change, raster within 0.05 of path tracing; `blend-animated` sweeps w in eighths (linear and monotone); `blend-cs`/`blend-cs-pt` the CS-style blend (OD31; §11.3). Demo cost: `cost --cost-cases blend,blend-off` reports the compose cost. Baselines and every existing scenario unchanged; SaveLab counts exact, picks equal, 0 compiles, `EvaluateMaterialGroupsPass` within the 3% rule (SARP registers no source). | OP6 |
| **OP7.2** Custom surface nodes; terrain as a program; the RVT as its cache | **Module (LS1, amended 2026-12-12): custom surface nodes.** A custom node (a `CustomNodeDef`, implemented by its own HLSL or by a registered Function provider of its name) may have a `surface` output with a declared static shape (`SurfaceShape`: its closures by kind and features; this stage builds one Slab closure, with or without a glint, and refuses other shapes with a diagnostic, W28). Code generation calls the function with the node's inputs (values with their gradients, texture handles by role) and binds its `MaterialsClosure` output into the normal form like a field surface's leaf; the compiler's shape (closures, glints, `maySimple`) and the fit's reference take the declared shape. The MaterialX loader reads the shape from the node definition. A demo custom surface node (`demo.stripes`) and a scenario `custom-surface` (the node in a `Mix` with a graph surface, raster and path traced). **Terrain module:** `terrain.surface`, the first custom surface node (one Slab with a glint: the RVT sample, else the direct layer evaluation that `TerrainEvaluateSurface` does today), and `terrain.height` (a value node), as Function-provider HLSL in `TerrainShaders/`, inputs wired in the graph (world position with its gradients, the geometric normal, the vertex colour, the terrain set and the sample flags as instance values), and the terrain graph as a document (`br_material` over `terrain_surface`, `blend_height` from `terrain_height`) (OD28, OD29). No special input. The glint leaves `TerrainLayerInfo.glintParameters` for the terrain module's own fields. The RVT bake calls the `terrain.surface` provider's function in a `Field` context (no RVT read) instead of the host's evaluation; compiling the terrain program's whole surface slice into the bake waits for a terrain graph that is more than the node (OP9). **Host:** BasicRenderer registers the terrain program and providers through the Materials runtime; a terrain row binds it like any content row (no `DescriptionGraphGap::Terrain`), identity through OP6b.4's hook from the row (SARP's Terrain family); the fixed bins and keys (`kMaterialTerrainKey`, `kMaterialBinTerrain*`, `BR_MATERIAL_BIN_TERRAIN*`, the warm lists) go; the Reyes variant is the program's, as for displacing programs. **Deleted:** the region path (OD30, answered (a); the owner may still object before OP7.2 lands: its passes, `VisUtil.hlsl`, `VisUtilEvaluateTerrainRegion.hlsl`, the scan copy `materialPrefixSum.hlsl`, the setting and menu entry, the `TERRAIN_REGION_*` blocks); the evaluation hooks (`materials_evaluation.hlsli`, `materialEvaluation.hlsli`, `materialHostSurfaceWrite.hlsli`, `MATERIALS_HOST_SURFACE_WRITE`, `terrainSurfaceWrite.hlsli`, the non-program branch of `materialEvaluate.hlsl`). The terrain and RVT debug views move to the terrain provider's debug output through the host's debug hook. **Fixture:** moved to OP7.3 (amended 2026-12-12): the pre side of this stage cannot publish a demo terrain, so a demo `terrain` reference could only be taken after it. **Harness:** a SaveLab terrain pose (pitch -50, about 55% terrain) beside the census pose. | SaveLab census and terrain poses: counts exact, 0 compiles, terrain picks equal (identity, family), raster images within the RULES against the reference; terrain pose `EvaluateMaterialGroupsPass` within 3% of the pre side; RVT page counts and telemetry equal. Demo `custom-surface`: the node's endpoints (Mix weight 0 and 1) equal the graph surface and the node alone, raster against path traced within the blend tolerance, 0 compiles (the study's §6 item 1); the terrain through the node within 3% of the pre side at the terrain pose. Every other scenario unchanged. No `MaterialInfo` read by terrain evaluation; no shader includes the deleted files. | OP7.1 |
| **OP7.3** Terrain in rays and displacement; CLod's terrain special cases out; `OldPathCounters` deleted | **Rays:** terrain hits run the terrain program like any program hit: the path tracer's terrain hit groups (`PathTraceTerrainRadiance`/`Shadow`, `PathTraceShadeTerrainHit`, `pathTracingHit.hlsli`, `PathBsdfMakeContextTerrain`) and the reflections' terrain shade (`rayTracedReflectionShade.hlsl`'s terrain path) go. **Displacement:** terrain displaces through its program's displacement slice (`terrain.height`) in the displacement dispatch; the terrain bound and Reyes UV density come from the host's binding, as the displacement bound does. **CLod:** `CLOD_RASTER_FLAG_TERRAIN` and its contribution `2u` become a host contribution hook; `CLOD_GEOMETRY_FEATURE_TERRAIN`/`PSO_TERRAIN` in the fetch, `VISBUF_REYES_TERRAIN_*` (to the program host's root constants), `clod.material.displacement.terrain` and its declarers, CLod's terrain settings (`CLodCommon.h`) and the `PSO_TERRAIN` resolve in `clodResolveCommon.hlsli` go; `CLodMaterialPaletteEntry` becomes an opaque host payload. **Deleted:** `OldPathCounters`, `oldPathCounters.hlsli`, their readback and call sites; `MaterialInfo`'s remaining evaluation fields (`terrainSetIndex` and the glint fields) and `Material::SetTerrainSetIndex`'s evaluation side. **Fixture** (from OP7.2): a demo heightfield with four layers (the storage doc's blended-terrain scene) published through the renderer's terrain API, and a scenario `terrain` (raster, path traced), its reference taken at this stage's start. | No CLod public header names terrain or a host bin (`CLodModuleBoundaryAudit` gains the check); no `MaterialInfo` evaluation field; SaveLab path traced and reflections at the terrain pose within the RULES against the reference; SaveLab Reyes terrain (counts, picks, images) unchanged; demo `displacement` and `displacement-rays` unchanged; demo `terrain` path traced against raster within the blend tolerance, raster against the reference taken at the stage's start; 0 compiles. | OP7.2 |
| **OP7.4** The terrain overlay source and mesh blending | **Terrain module:** registers the `terrain` `Field` overlay source: at a world position the RVT-cached terrain surface (one slab), the terrain height and normal; `MixOver` with the `height` policy (the mesh's `blend.height` and the terrain's). The fit brings a composed pixel to budget (§7.3 step 5); the terrain normal rides the source's closure (step 6). Registered by BasicRenderer's terrain integration (OD29). **Compose variants by opt-in (owner 2026-12-12):** a program bin, ray-hit variant and path tracer program compiles the compose step only when an instance of its rows opts into a source; the others keep their OP7.0 pipelines, so instances that do not opt in pay nothing. Sources register at any time (no sealed registry): a source's shape enters only the opted programs' compose variants, and the variants are compiled up front from known usage (the preprocess and the static import's variant requests see the opt-ins; no first-use compile). Measured before and after: `EvaluateMaterialGroupsPass` with a source registered and no instance opted in, against no source (demo and SaveLab). **Host:** no SARP opt-in, RuntimeConfig list or protocol flag (OD31): blending is exercised by demo fixtures, and Community Shaders is to be its first user (§11.3). **Fixture:** the demo heightfield with a blended rock and an over-budget blended program, scenarios `terrain-blend` (raster, path traced), `terrain-blend-animated` (the band swept) and `terrain-blend-cs` (CS's blend: the band above the terrain, no `blend.height`; §11.3). | OP7's gate: the §7.1 tests of OP7.1 pass with the terrain source (CPU twin of the source shape); `terrain-blend` raster against path tracer within tolerance; demo cost: the terrain-blend scene's `EvaluateMaterialGroupsPass` with and without the opt-in (the compose cost reported, records within budget after the run-time fit), in place of a SaveLab blended-scene gate (OD31); SaveLab unchanged (counts exact, 0 compiles, timing within 3%); with a source registered and nothing opted in, `EvaluateMaterialGroupsPass` within 3% of no source. | OP7.3 |
| **OP7.5** Decal accumulation; the compose pass (R0) | **Deleted in OP7.6a (owner, Materials_Decal_Review.md): the screen overlay, its passes, API, binding and fixture; the compose pass stays for `Field` sources.** **Module:** the screen overlay and its accumulation pass after visibility: decal programs (projected boxes, each a program instance with coverage) accumulate into a per-pixel overlay (one slab, coverage, operator). **Amended 2026-12-14 (owner, the blend study's R0):** the overlay is not a `Screen` source composed in the program kernels; a generic compose pass after evaluation (`Stage::Compose`, `materialOverlayCompose.hlsl`) decodes each covered pixel's stored surface, composes the overlay by MixOver or LayerOver, refits with a plan read as data (`Materials/ComposePlans.h`: per program, the plans for its stored shape, found by the shape's key) and re-encodes, taking records from the pool's tail. Every primary pixel in a decal's box receives it (no opt-in); ray consumers and the path tracer do not compose it. The pass is built to take OP7.6's `Field` sources (R2). **Host:** a public decal call (box, program, operator) and its C# binding; SARP's decals wait for OP9 (OD32). With no decal, neither the overlay target nor its passes exist. **Fixture:** scenario `decals` (MixOver and LayerOver decals over a floor, and a decal over a four-closure program that only its compose plan brings back to budget). **Close-out:** hdr-noise here; the OP7 close-out moves to OP7.6. | `decals` raster against its reference, endpoint decals (weight 0, 1) exact; with no decal, every scenario and SaveLab unchanged and `EvaluateMaterialGroupsPass` within 3%; the path tracer ignores the screen overlay (stated in its report); hdr-noise PASS; the decal passes' cost measured (decals against none). | OP7.1 |
| **OP7.6** The compose pass for `Field` sources; compose variants out (the blend study's R1-R5) | Built in two halves: OP7.6a (R1-R3) and OP7.6b (R4, R5, close-out); §17. Planned 2026-12-14 from the owner's answers (§13 "Blend approach"). **R1:** the source interface split into `Distance` and `Surface`; the weight first, the surface evaluated only where `w > 0`. **R2:** `Field` sources through OP7.5's compose pass: a classification list of the pixels to compose (in place of the full-screen scan), a host resolve hook, plans from `PlanOverlayFit` per (program stored shape, source), tail records; reflection hits through it. **R3:** compose variants deleted (`ComposeProgram`, `EnsureComposeVariant`, `RetargetRow`'s retargeting, `AppendOverlayDefines`, `MATERIALS_KERNEL_COMPOSE`, the `kOverlayPlan*` generation); opt-in becomes data. **R4:** the `viewDepth` policy; the terrain source with vertex colour (W44). **R5:** CS's look as the target: a policy for it beside ours (both kept); CS-1, the terrain's depth pushed back near the camera through a host raster flag, and a host-owned scene depth; composed pixels lit at the terrain surface; opt-out per object, defaulting to CS's; the near limit a source parameter (default 1024 units); `blend.height` dropped until a material needs it; raster only (the path tracer's continuation ray later). **Close-out (OP7's):** docs (`docs/material/`, the Terrain and Materials READMEs, `docs/static_streaming.md` if SARP's terrain code moves). | The study's M1-M7 (§7.2): M1 the in-kernel terrain-blend cost (measured in OP7.5); M2 after R1; M3 evaluation plus the compose pass against M1, time per composed pixel; M4 `terrain-blend` and `blend` endpoints exact, raster against path traced within the blend tolerance, `M_blend_layered` compared between in-kernel and pass composition; M5 SaveLab census and terrain poses with a source registered and nothing opted within 3% and 0 compiles, then an opt-in toggled at run time with 0 compiles; M6 record pool bytes with rows opted, before and after; M7 CS-1 against band-above on the demo terrain, and SaveLab's HZB culling counts with the terrain pushed. Every other scenario and SaveLab unchanged. | OP7.5 |
| **Decals as geometry** (after OP7.6b; planned 2026-12-14, not built; **deferred by the owner 2026-12-14**: the approach to decals will be revisited later, and OP8 follows OP7.6b directly) | The decal review's S2 (Materials_Decal_Review.md §4.4 items 1-2, §5): a depth nudge and a priority folded in before `PackVisKey` in the visibility writers, as CLod host hooks (CLod names no decal; OP7.6b's `CLodRasterBucketTraitDepthOffset` is the model: a bucket trait from a host raster flag, applied before `PackVisKey` in both visibility writers); the AVBOIT coplanar nudge for blended decals; an LOD floor at full detail for decal meshes plus a footprint-sized nudge; exact ties in the path tracer offset along the normal at import. **Fixture:** a demo scene with a coplanar decal (exact tie and offset), overlapping decals with priorities, a blended decal in AVBOIT and a multiplicative decal, raster and path traced. SARP's census and importer (S0, S3) are not in it. | No flicker across frames (pick stability), the decal visible at every LOD, path traced against raster within tolerance for offset decals; every other scenario and SaveLab unchanged. | OP7.6b |

**Owner decisions for OP7** (proposed 2026-12-12; recommendations in the last column; answered 2026-12-12, see §13: OD28 (a), OD29 (a), OD30 (a), OD31 no SARP blending yet, OD32 (a); and the study's LS1 (custom surface nodes in OP7, folded into OP7.2; `fold` in OP9), process-wide composition and the sealed source registry to be fixed in OP7.4).

| ID | Decision | Recommendation |
|---|---|---|
| OD28 | The terrain program's form. (a) A thin graph over a terrain-module field surface `terrain.surface` (the RVT sample, else today's direct layer evaluation, stochastic texturing, parallax and dominant glint included) plus `terrain.height`; the layers stay terrain HLSL until OP9's Skyrim `land` library function (§9). (b) §7.3 step 1 in full now: layer functions in the library, `Mix(…, Parameter)` over layers with `terrain.layerWeights` and texture arrays. | (a). Images stay equal and the tuned evaluation (group-shared weights, stochastic texturing, RVT parallax) is kept. (b) needs a loop over a per-region layer count, which graphs cannot express (a custom node taking texture handles, §16 item 8), texture arrays the terrain does not have (layers are bindless descriptors per region), and changes the image; it fits OP9, which writes the `land` function anyway. |
| OD29 | Where the terrain program and providers register. (a) The terrain module ships its graph document and provider HLSL; BasicRenderer's terrain integration registers them with the Materials runtime, so ORG-TerrainRVT does not link Materials (host-injected providers, as OP8 plans). (b) The terrain module links `ORGMaterials` and registers itself. | (a): no new module-to-module dependency, and a submodule never depends on BasicRenderer's in-tree plugin. Recorded as a W row until OP8 gives modules a provider API. |
| OD30 | The terrain region evaluation path (`enableTerrainRegionMaterialEvaluation`). (a) Delete it with its passes, shaders and setting. (b) Keep it and port it to the program. | (a). SARP runs it off; OP4 measured it at 4.3x the main bins per terrain pixel; the OP7 additions row deletes its scan copy. The storage doc's blended-terrain fixture ("the region evaluation path must run") is amended to the main bins. |
| OD31 | Which SARP objects blend into terrain, and the default. (a) A RuntimeConfig list of model path prefixes (rocks, cliffs, mountains, landscape debris) that SARP marks per object (a protocol flag, both sides in one commit), on by default, with a setting to turn blending off. (b) The same, off by default (the gate turns it on). (c) A geometric rule (statics whose bounds meet the terrain). | (a), with the band width a source default overridable per instance. It is a visual change to SaveLab, so the owner chooses the default. |
| OD32 | Decal scope (superseded 2026-12-14: the screen path built under (a) was deleted in OP7.6a; decals draw as geometry, Materials_Decal_Review.md). (a) OP7 builds the `Screen` source, the accumulation pass, a renderer API and a demo fixture; SARP's decals (placed texture-set decals, decal-flagged meshes, which draw as geometry today) move to it in OP9. (b) SARP's decal-flagged meshes move in OP7 too. | (a): SARP does not capture placed decals today, and its decal-flagged meshes are content work (OP9). |

### 11.3 Community Shaders' terrain blending on overlay sources (OD31, 2026-12-12)

Community Shaders (CS) is to be the first user of mesh-into-terrain blending. What follows was read from the owner's fork
(`skyrim-community-shaders`, branch `org_integration`, commit 9f10067 of 2026-12-09) as data; nothing of it was built.
**Corrected 2026-12-14** from [Materials_Blend_Approach_Study.md](Materials_Blend_Approach_Study.md) §1.5, which read the
shaders more closely: steps 1 and 3 and the table's second and fourth rows below had the blend on the wrong side of the contact
(CS fades the terrain over the object's buried part; it does not fade the object). The owner chose CS's look as the target
(§13 "Blend approach"); OP7.6 builds it.

**What CS does.** Terrain Blending (`src/Features/TerrainBlending*`, `features/Terrain Blending/Shaders/`) works on depth:

1. The depth prepass draws terrain twice: pushed back (10 in clip z) into the main depth, and unpushed, with a vertex shader
   override, into a terrain depth. Objects draw normally, so their part just below the terrain wins the main depth. Only
   within 1024 units of the camera.
2. A compute pass (`DepthBlend.hlsl`; on the ORG path the pass at the `DepthDone` anchor in `ORGTerrainBlending.cpp`) writes
   `min(main, terrain)` to a blended depth (32- and 16-bit) and, on the ORG path, the main depth into a mask. These are
   published as `TerrainBlending::BlendedDepth`, `::BlendedDepth16`, `::Mask` and `::TerrainDepth`; the exponential height
   fog, sun rays and the drawcall limit fix (DCLF) read them.
3. The **terrain's** lighting shader (`Lighting.hlsl`; `TERRAIN_BLENDING` is defined only for `LANDSCAPE`) takes the factor
   from the view depths, and terrain draws are deferred to after the opaque pass and alpha-blended **over** the objects: the
   object is untouched above the terrain and fades out over 10 units of view depth below it. Meshes are opt-out (CS blends
   every lit object except flagged ones); the lit colour and the encoded normal blend linearly.
4. The part of the object behind the terrain (made visible by step 1) bends its normal towards up over the same 10 units and
   takes local shadows at the visible surface (`TERRAIN_BLENDING_OBJECTS`), so it lights like the terrain it fades into.

The shading itself stays in Skyrim's D3D11 lighting shaders, run through DXVK; the ORG side owns only the depth passes and
their resources.

**On our sources and policies.** The same picture is a `Field` overlay source plus the `height` policy:

| CS | Ours |
|---|---|
| The terrain depth, per pixel along the view ray | The terrain source's height at the sample's world position (`terrain.height`); the distance is vertical, so on steep terrain our band is thinner along the view than CS's by the view angle. |
| The terrain alpha-blended over the object's buried part, by view depth below the terrain | Not what we built: our `height` policy with `offset = -band` changes the object's pixels a band *above* the contact, the mirror image (so `blend-cs` and `terrain-blend-cs` do not show CS's look). CS's look is OP7.6's R5 (the terrain's depth pushed back, and a policy composing the terrain over the buried part). A per-material `blend.height` (crevices fill first) is ours alone; CS has none, and OP7.6 drops it until a material needs it. |
| Terrain drawn first, the object alpha-blended over it in the G-buffer | The terrain's slab composed into the object's stored surface by the compose pass after evaluation (OP7.6); the G-buffer and records hold the composed surface (one more closure, or merged by a plan in the form pass). |
| The buried part's normal bent up, its shadows taken at the visible surface | Needed for CS's look: without the depth push the buried part stays hidden and there is nothing for the terrain to fade over. OP7.6's R5: composed pixels lit at the terrain surface. |
| Deferred only (forward objects do not blend) | Since OP7.6 primary visibility only (the compose pass), like CS: ray hits and the path tracer do not compose (owner's answer 5; W59, W60), forward/AVBOIT do not (W24). Within 1024 units like CS: the source's near limit (`OverlaySourceDesc::nearLimit`, answer 8). |

The demo's `blend-cs` scenario is this mapping on the plane source: the floor (the visible terrain) a band below the source's
plane is equivalent to `offset = -band` at the floor, with no `blend.height`; raster and path traced change the same tiles.

**How CS's ORG integration would consume the module.** CS would not keep its depth trick for surfaces BasicRenderer shades:

- *Passes:* none of CS's. The Materials module's compose passes (`MaterialOverlayComposePass`, `MaterialOverlayComposeFormPass`,
  after `EvaluateMaterialGroupsPass`) compose; CS's `DepthDone` blend pass, the terrain depth, and the mask go for those surfaces. If CS keeps D3D11 shading for
  some content, its depth passes stay for that content only.
- *Resources:* the fog, sun rays and DCLF read the blended depth today. With composition the scene depth is already the blended
  one (no depth offset), so they read the primary depth.
- *Interfaces:* the terrain source registered by the terrain module's host (OD29), with the band as a source default; per
  object opt-in through `Renderer::SetInstanceMaterialOverlay` from CS's object classification (what it now marks for
  `TERRAIN_BLENDING`); the setting `Enabled` maps to registering the source and opting in, or to the binding's weight.

**What in our design would make the switch harder.**

- The source registry is process-wide (a source registers at any time). Since OP7.6 programs know no source: a registered
  source compiles the compose pass's field pipelines once (the preprocess compiles them from the host's sources), and opting in
  or out changes a row record and an overlay record only, so CS may toggle per frame; it compiles nothing and rebuilds no graph.
  (OP7.4-OP7.5 compiled a compose variant per opted-in program.) A registered source makes the classification list its pixels
  and the compose lists exist (W62).
- The opt-in names an object and its material rows (`Renderer::SetInstanceMaterialOverlay` takes object ids with their
  material ids since OP7.4): a row's pixels are listed when any of its objects opts in, and the compose pass looks up each
  listed pixel's own object, so the other objects on that row cost a record lookup and keep their surface.
- The opt-in is per instance (stable scene id) in the per-instance table, one binding per instance. CS classifies per draw
  (shader permutation); an object needing two sources (terrain and snow) needs a second binding slot.
- CS's distance is view depth, ours vertical height. A CS look on cliffs needs a source distance read from a terrain depth
  (the compose pass runs at primary visibility, where one exists; OP7.6's R5), or a policy reading the terrain normal to
  measure distance along it.
- CS shades through D3D11 lighting shaders: composition happens only where our programs shade. Until CS's content is shaded by
  Materials programs, it cannot use the source at all; that is the switch's real cost, not the blending.

### 11.4 OP8 stages (planned 2026-12-14)

OP8's work and gate (§11) with the "OP8 additions" row of §11.1, in five stages. OD27 (i) holds: the example module is
in-tree and loads with the host, so the C forms of the services (a C shader service, the root ABI version, exports as C
descriptors) wait for the first out-of-tree module and are not built here. The decal stage before OP8 is deferred (§13).
Each stage gate is the harness's full run, as OP7's (§11.2): `pre-snapshot --git-head` at the stage's start; at its end
`deploy preprocess`, then `full-build ctest demo savelab --sides pre,post,pre,post` and `cost` for the passes a stage names;
`hdr-noise` once, at OP8.5. Features are proven by in-tree demo fixtures and C# scenarios; SaveLab shows only that nothing
regressed (counts exact, 0 compiles, `EvaluateMaterialGroupsPass` within 3%).

**What exists (2026-12-14).** Closure kinds register from outside the module with their schemas (`materials::RegisterClosureKind`,
`RegisteredKindSchema`, P5b.5) and are stored as a 32-byte record (Slab base plus the kind's 16 bytes; Materials_Storage_Layout.md
§5.3); `Plugins/ExampleMaterialKinds` (`EXTERNAL_DIFFUSE`) renders through programs in `program-kinds`, alone on a sphere,
registered by the demo (since OP8.1 at startup, through the module's `RegisterExampleKinds`). Registered cover and variant kinds dispatch and pass the generic
tests but nothing stores them: the normal form has no cover payload (a cover is its closure's interface), and the record's variant
bit means "a glint follows". `ProviderRegistry` holds all three shapes and the link binds them, but only `Host` inputs and
`Function` custom nodes reach the GPU: a `ResourceView` input emits `MaterialsHostInput(source View)`, which BasicRenderer's
host answers false for every id; a geometry stream's presence bits are computed from the program's own stream list, so every
stream reads as present. Providers register only in BasicRenderer's `ContentProgramProviders` (the terrain's three nodes).
`RegisterContributorProgram` is BasicRenderer's (`BasicRenderer/Assets/ContributorProgram.h`), builds `br_openpbr_surface`
only, and a contributor's pixel is simple or domain (`materialSurfaceWrite.hlsli`: no record), so a contributor cannot have a
coat. Instance ids are rows. Displacing passes declare the terrain's resources whether or not terrain is live.

| Stage | Scope | Exit gate | Depends on |
|---|---|---|---|
| **OP8.1** The external kind per pixel; covers as a kind's role; typed closure extensions (storage layout 8) | **Kinds:** the example module registers its kind through its own module registration (the demo's `BR_EXAMPLE_MATERIAL_KINDS` switch goes; the preprocess sees the kind, so its programs compile up front). A fixture `kind_mix.mtlx`: `Mix(EXTERNAL_DIFFUSE, Slab, w)` with `w` per pixel (a texture's channel and a procedural ramp), and `Layer(coat, Mix(...))`. **Storage (Q3 decided (c), 2026-12-15):** covers stay each closure kind's role: a closure kind (built-in or registered) declares how it acts in a top (transmission, interreflection, top roughness, mean round trip from its own payload), the built-ins express their dielectric and fuzz covers through it, and standalone `RegisterCoverKind` goes. The glint-only variant bit becomes typed per-closure extensions: a closure carries up to two, each a kind id, a declared size in 16-byte units and an interface (D, Fresnel, frame); glint moves onto the slot as the first D extension, and the example module registers a second D extension (a mean-1 modulation of D with its CPU twin) used in the fixture. Each extension has a drop-or-bake fit move, the generalisation of "drop the variant". Registered closure kinds declare a record size of 16 or 32 B (the example kind exercises 32). Layout 8: CPU encoder, decoder, `SlabRecordTests`, the record-size formula (Materials_Storage_Layout.md §7) and the GPU twin follow; `kSurfaceMax*` unchanged. | T1/T2: `SlabRecordTests` round trips with extensions of both sizes, registered kinds of both record sizes and registered kinds in tops; the fit's extension moves against the reference; `SlabKindGenericGpuTests` over the new extension. T3: scenarios `kind-mix` and `kind-mix-pt`: endpoints (`w` 0 and 1) equal the single-kind programs, raster against path traced within the blend tolerance, deferred and stochastic, 0 compiles after preprocess. SaveLab unchanged. | OP7.6b |
| **OP8.2** The provider API: modules declare, the host injects; terrain off host-side registration | **Module:** providers are declared as data a module ships, never as a call into Materials (no module links another; Q4): a provider library, a MaterialX document of `nodedef`s with `brhlsl` implementations (Function providers, as custom nodes load today) and `brlib` `external` declarations carrying the provider contract's terms (§3.3: shape, type and space, domain, stages, requirements, version, determinism, footprint, previous frame, and for a view its export name, encoding, addressing and fallback). `materials::RegisterProviderLibrary(path, shaderRoot)` loads one into the module's registry; the host calls it with the paths a module's options name. Registration may come after programs exist: the programs whose link recorded a newly bound name are recompiled and their rows rebound (`LinkResult::InvalidatedBy`), and the preprocess registers the same libraries first, so a warm run compiles nothing. **Per-program resource declarations:** a program records the resources its providers read; evaluation, hit evaluation, displacement and the path tracer declare the union over the programs live in their dispatch, not a fixed list. **Terrain (OD29):** ORG-TerrainRVT ships `terrain_providers.mtlx` beside its HLSL and its graph document; BasicRenderer passes the paths; `ContentProgramProviders` loses its terrain block; `clod.material.displacement` stops naming `terrain::SamplingInterfaceResources`. **As built (2026-12-15):** the library is read by the module's own XML subset reader, not MaterialX (OD14), and MaterialX validates the terrain library in a test; the passes declare the union over the programs the run has written (seeded from the preprocess's archived set), growing once per new set with one graph rebuild, not per dispatch per frame (W89); the terrain graph stays BasicRenderer's C++, checked against the library's node definitions. | Build, ctest (a module test registers a library after a program compiled with the name unbound and sees exactly that program recompile; a malformed library gives the stated diagnostics). Terrain demo scenarios and SaveLab terrain poses: images within the RULES, 0 compiles, `EvaluateMaterialGroupsPass` and the displacing passes within 3%. | OP8.1 |
| **OP8.3** The example provider module: three shapes, four missing cases | **New in-tree module** `Plugins/ExampleMaterialProviders` (ORG module, links neither Materials nor BasicRenderer; its provider library and HLSL staged under its own prefix): a **Function** provider `example.ripple` (a pure procedural, with its CPU twin); a **resource view** `example.wetness`, a world-planar texture its own compute pass writes each frame (animated), exported through OP6b.1's exports with a fallback, its availability published per frame; a **geometry stream** `example.mask`, a named per-vertex stream on meshes that declare it (Q2 decided (c) by the owner 2026-12-15: a CLod attribute set behind the host's per-mesh name table, staged as the note's steps 1-3; the instance-row presence bits go). The module's provider library declares its three providers (Q4 (a)); it registers no kind or extension (those are OP8.1's, Q3 (c)). **Materials:** generated accessors for the standard view addressings (world-planar, UV set, screen, instance index) over the export's descriptor; the availability bit and fallback; the stream table. **Host:** BasicRenderer's fetch answers `View` and named `Stream` sources through the module's accessors and the mesh's stream table. **Fixture:** `providers.mtlx` reading all three into one material, scenarios `providers` and `providers-pt`, each missing case driven by the scenario: compile (the module's library not registered: the defaults and one diagnostic per material, then registered mid-run: exactly those programs recompile, from the preprocess's set), instance registration (a mesh without `example.mask`: the default on that mesh only, one diagnostic per material and mesh), frame (the producer pass switched off: the fallback, the availability counter), sample (outside the view's region, and `example.ripple` returning false: the default per sample, the debug view's marker). | Every case's image against its expected default within the RULES; raster against path traced within tolerance; the producer pass ordered before evaluation by the graph (no manual order); 0 compiles after preprocess except the stated mid-run registration, whose programs the preprocess compiled; the module's boundary audit (no Materials or BasicRenderer include). SaveLab unchanged. | OP8.2 |
| **OP8.4** Contributors as a module API; full surfaces; grass with a coat | **Module:** `materials::RegisterContributorProgram(graph, providers, options)` in the Materials module: any graph (not only `br_openpbr_surface`), the host's registry injected; BasicRenderer's function becomes a thin adapter over it, and the hair and grass callers keep working (hair's code is not touched). A contributor may write a full surface: `materialSurfaceWrite.hlsli` gains the record path (the pool and cursor, as evaluation's tail records), so a contributor's pixel can be any normal form within the budget. **Instance handles:** the runtime's instance ids become opaque handles (row and generation); a stale handle is refused. **Grass with a coat (Q1):** the example module's contributor pass (a procedural card field drawn by its own compute raster, writing the surface through the module) with a coated program, in the demo; SARP's grass moves to the module API and stays one slab (Q1 answered (b)). | Scenario `contributor-coat` (and `-pt` if the contributor has ray hits; otherwise raster only, stated): the coated pixels decode to two closures with the coat's values, lit in deferred and stochastic; a test that a stale handle is refused; SaveLab: grass pixels unchanged (raster+stochastic pose), counts exact, 0 compiles. | OP8.3 |
| **OP8.5** Close-out | READMEs (Materials, the two example modules, Terrain), `docs/scripting.md` for new commands, the handoff, §8's extension table brought to what exists, Materials_Storage_Layout.md §5 and §10. `hdr-noise` once. | The full gate; hdr-noise; the OP8 close-out row in §17 against §11's goals. | OP8.4 |

**Owner questions for OP8** (asked 2026-12-14; recommendations in the last column). Answered 2026-12-14: Q1 (b), Q4 (a)
(§13). Q2 and Q3 were sent back for the design notes below: Q2 returns to the owner, the orchestrator decides Q3.

| ID | Question | Recommendation |
|---|---|---|
| Q1 | "Grass with a coat" in OP8's gate. (a) SARP's grass program gains a coat (a SARP change, validated in SaveLab with raster and stochastic). (b) The module API lets contributors write full surfaces, proven by an in-tree example contributor with a coat in the demo; SARP's grass moves to the new API but stays one slab. (c) Both. | (b): the scope rule (prove in BR fixtures, not Skyrim content); SARP's grass can opt in when its content wants a coat (OP9). |
| Q2 | How a named geometry stream reaches a mesh, and where its absence is detected. (a) A named stream aliases one of a mesh's generic channels (colour 0-1, UV 1-3), named per mesh when the mesh is made (a per-mesh stream table); the host's fetch checks the table per mesh (constant per cluster), and the CPU reports each material and mesh pair at instance registration; §3.3's "presence bit in the instance row" becomes "the mesh's stream table", since one material row serves meshes with different streams. (b) As (a), but presence stays in the instance row: a material drawn on meshes with different stream sets gets one instance row per stream set (more rows, a row per (material, stream set) in CLod's palette). (c) New vertex streams in CLod's cluster pages (a cache format change). | (a): no CLod format change, no extra rows; the detection is still per draw and still reported on the CPU. (c) when a real stream outgrows the spare channels. |
| Q3 | "Cover and variant kinds stored". The normal form gives covers no payload (a cover is its closure's interface). (a) A registered cover kind is the cover role of a registered closure kind (a closure kind may declare one, used when it sits in a top); standalone `RegisterCoverKind` goes. A registered variant kind is stored after its closure with its kind id in the payload, 16 bytes. (b) Covers get their own payloads (a normal-form change). (c) Store only variants now; covers wait for a kind that needs one. | (a): keeps the normal form's rule and the record's size classes; registered records stay 16 bytes (a declared size per kind waits for a kind that needs more). |
| Q4 | The form of the provider API for modules that must not link Materials. (a) A module ships a provider library (MaterialX `nodedef`s with `brhlsl` implementations and `brlib` `external` declarations with the contract's terms), and the host hands its path to `materials::RegisterProviderLibrary`. (b) A header-only data contract from the Materials module that provider modules include (a source dependency, no link). (c) Keep host-side C++ registration per module (as today). | (a): MaterialX is already the authoring and interchange form (§9) and loads custom nodes this way; no module includes another's headers; the host only routes paths. |

#### Design note: named geometry streams (Q2, 2026-12-14)

**Constraints (owner).** Materials is not tied to CLod and CLod is not tied to Materials, and CLod should eventually support
custom mesh streams.

**What exists.**
- *Materials.* A `geompropvalue` binds to a `GeometryStream` provider, which the link leaves `Deferred`. The generated code reads
  it as `MaterialsStreamPresent(row, k) && MaterialsHostInput(s, Stream, id, slot, …)`. `MaterialsStreamPresent` tests one of 24
  presence bits in the instance row, which `materials::StreamPresence` sets from the streams the host names at
  `AddInstance`. BasicRenderer passes the program's own list, so every stream reads as present. The bits are per material row,
  and one row is drawn on many meshes, so the instance row cannot carry per-mesh presence.
- *CLod.* A triangle page has a fixed attribute mask (normal, joints, weights, RGBA8 colour, tangent frame, plus CLod's own
  blocks) and `uvSetCount` **UV sets**. A UV set is already a generic, named stream: the ingest takes
  `UvSetData{name, float2 values}`, the simplifier carries each set as attributes with a weight, and the replacement vertices
  re-solve it. Each set is quantised per meshlet (`CLodMeshletUvDescriptor`: bit offset, min and scale, `uvBits` = bitsU:8 |
  bitsV:8, with the upper 16 bits free). It is decoded on demand per set (`ClodFetchAttributeSet`), and a set the page does not have
  decodes to zero. Only set 0 has meaning to CLod (the UV remap and normal spread blocks hang off its descriptor). The raster
  sample, the resolve, Reyes (through the source triangle) and path hits all read sets through the same `ClodGeometrySample`.
  Voxels carry one UV and a colour per cube, and point samples (displacement) carry one UV set.

**Options.**
- **(a) Spare-channel aliasing.** A named stream rides in an existing colour or UV slot, and the host keeps a per-mesh table
  from name to slot.
  - *Coupling:* none.
  - *Cost:* no format change.
  - *Weakness:* it hijacks meanings. A mask in a UV slot is weighted as a UV by the simplifier and counted by the appearance
    channel, and colour is 8-bit. Slots are scarce and collide with real UV sets.
- **(b) Instance rows per stream set.** Presence stays in the instance row, with a row per (material, stream set).
  - *Weakness:* it multiplies rows and CLod palette entries for a per-mesh fact, and it does not supply the data.
- **(c) CLod attribute sets.** CLod's UV sets become **attribute sets**: named, indexed, quantised streams of 1-4 components,
  each with its own simplification weight. CLod knows only a name, a component count and a weight. The component count goes
  in `uvBits`' free upper bits, and 0 means 2, so every existing cache reads unchanged and only meshes that carry a custom
  set write new data. 3-4 components take two bitstreams under one descriptor, or two sets in a first cut.
  - *Presence:* per mesh, from the host's table of name to set index (built from the ingest's names, as `MeshUvSetData` is
    today). CLod's `uvSetCount` is the bounds guard.
  - *Supply:* the host's `MaterialsHostInput` answers a `Stream` id by looking up the mesh's set index. One table load is
    uniform per cluster, and the set's decode costs what a UV set read costs.
  - *Missing streams:* a mesh without the stream returns false, so the program takes the default. Missing streams are found
    at the fetch, per mesh, and are reported on the CPU per (material, mesh) pair when the host binds a mesh. The instance
    row's presence bits go: a host whose presence really is per row answers false the same way.
- **(d) Host-side streams outside CLod pages.** The host keeps a side buffer per source vertex.
  - *Weakness:* LOD clusters re-index and replace vertices, so the mapping is CLod's to know. This puts CLod's internals into
    the host, or CLod's into Materials.

**Comparison.**

| | (a) aliasing | (b) rows per set | (c) attribute sets | (d) side buffers |
|---|---|---|---|---|
| Either library names the other's concepts | no | no | no (CLod: names and component counts; Materials: names and host answers) | CLod vertex identity leaks to the host |
| Per-mesh presence | host table | extra rows | host table + page guard | host |
| Fetch | a UV/colour read | unchanged | one table load + a UV-like decode | an extra indirection per corner |
| Memory | none extra (steals a slot) | rows | about 1-2 B per vertex per scalar at 8-16 bits | full precision side data |
| Cache format | none | none | backward compatible (count in free bits); new data only where used | none in CLod, new host caches |
| Reyes / path traced | as UV | as before | free: same fetch through the source triangle / hit | per consumer |
| Voxels, point samples | absent unless aliased into their single UV | – | absent (default) until CLod's voxel builder averages sets into cube samples and points carry a requested set: later work in CLod's own terms | – |
| Non-CLod geometry (contributors, terrain lattice) | each program host answers `Stream` ids from its own data; Materials needs nothing more | | same | same |
| Migration | – | – | from (a): only the host table's targets change (slot to set index); content and Materials unchanged | – |

**Recommendation: (c).** **Decided by the owner 2026-12-15: (c), built in OP8.3.** The contract between the libraries is the host's per-mesh table from stream name to attribute set.
Materials asks by name, CLod stores named sets without meaning, and neither names the other. It reuses CLod's tested UV-set
path (quantisation, simplification, replacement vertices, every consumer's fetch), so a custom stream costs what a UV set
costs, and existing caches stay valid.

Staging inside OP8.3:
1. CLod: rename UV sets to attribute sets in its API, add the per-set weight, and support 1-2 components. No format change for
   existing data.
2. The host: the per-mesh table, the `Stream` answer, and the CPU report.
3. Materials: drop the instance-row presence bits.
4. Later, in CLod's terms: 3-4 components, and voxels averaging sets into cube samples.

(a) is not built, since (c)'s first step costs about the same and leaves nothing to migrate.

#### Design note: storing cover and variant kinds (Q3, 2026-12-14)

**Goal.** A library that can represent what is needed: Substrate-like layered materials, coats with their own parameters,
sheen and fuzz, thin films, glints, and contributor layers. Judged on expressiveness, record size and budget (OD5), fit
behaviour, compose and refit, lighting cost and code complexity.

**What exists.**
- *Covers.* A cover is derived from its closure: every closure in a `Layer`'s top is a cover leaf, and its interface is its
  closure's (normal form §2). A medium Slab closure gives a dielectric cover, a Fuzz closure a fuzz cover, and an opaque
  closure a cover that transmits nothing. Covers cost no bytes (storage §7: a coat over a base is 44 B; 4 closures with
  2 covers are 80 B).
- *Variants.* Bit 31 of a closure's first word means "a glint payload follows" (16 B). `CoverKindModel` and
  `VariantKindModel` can be registered (P5b.5) but nothing stores them.
- *Registered closure kinds.* A Slab base plus a 16-byte record (32 B). The fit's last resorts are to drop the variant, then
  `ToSlab` a registered kind.

**Options.**
- **(a) Covers as a closure kind's role; variants stored with a kind id.** A closure kind, built-in or registered, declares
  how it acts in a top. Its cover role answers transmission, interreflection, top roughness and mean round trip from the
  closure's own payload, as the Slab and Fuzz kinds already do. A standalone `RegisterCoverKind` goes. Variants keep their
  per-closure slot, with the kind id in the payload's first bits.
- **(b) Covers with their own payloads.** Every `Layer` group stores a cover kind and payload apart from its top's closures.
- **(c) (a), with "variants" generalised to per-closure extensions** (recommended). A closure carries up to two typed
  extensions. Each has a kind id, a declared size in 16-byte units (1 or 2) and an interface naming what it modulates: D
  (glint, a registered microstructure), Fresnel (thin film: iridescence changes F, not D, so it cannot be a D variant), or the
  tangent frame (anisotropy needs a tangent, which the basis table lacks; storage §10). Registered closure kinds also declare
  their record size, 16 or 32 B, for the subsurface or scattering slab of the optical extensions (§11). The record's
  decoders read sizes from the kind table, so storage needs no per-kind code.

**Each criterion.**
- *Expressiveness.*
  - The Substrate slab is one interface plus a medium (and its features), stacked vertically and mixed horizontally. That is
    exactly a closure whose kind supplies both its reflection and its cover role, under `Layer` and `Mix`. A coat with its
    own parameters is a medium closure in a top, and a registered coat kind is a registered closure kind with a cover role.
  - (b) adds only a cover whose transmission is not its own interface's: a top that transmits by rules unrelated to how it
    reflects. No known material needs that, and it breaks the normal form's identity that a top's leaves are its cover
    (N2's exact product and sum rules over leaves).
  - Thin film, anisotropy and per-closure microstructure need typed extensions, which (a) cannot store and (c) can.
- *Record size and OD5.*
  - (a) and (c) add nothing to covers. A coat over a base stays 44 B within medium's 48 B, and four layers with four
    normals stay 92 B within 96 B.
  - (b) adds at least 16 B a group: the coat is 60 B, over medium's cap, so every coated pixel at medium would be fitted.
    Fuzz over coat over a Mix is 108 B, over high's cap.
  - (c)'s extensions cost only where used: a thin film at about 8-16 B, as a glint is 16 B today.
- *Fit, compose and refit.*
  - The fit's moves (Merge, Sink, Fold, `ToSlab`, drop variant) act on closures. Covers follow their leaves, so a merged or
    sunk closure carries its cover role with it.
  - (b) needs cover-level merges and sinks, a second fit over groups, and compose plans that map source covers onto
    destination groups. That roughly doubles the fit's case table, and D46 shows the cover moves are already its least exact
    part.
  - (c)'s extensions add one last-resort move per interface, the generalisation of "drop the variant": drop or bake the
    extension (a thin film baked into F0 and F90 at the view-averaged angle), in a fixed order.
- *Lighting cost.*
  - (a) and (c) dispatch the cover role through the kind switch lighting already runs, and the registered dispatch is one
    more case.
  - (b) adds a cover decode per group.
  - (c)'s extensions cost one bit test where absent. Where present they run in the lobe they modulate (D in the specular
    evaluation, F in the Fresnel term), so a Fresnel extension costs about what a glint costs.
- *Complexity.*
  - (a) is a small change: the cover-role interface on closure kinds, and the variant id in storage.
  - (c) adds the extension table and the size-by-kind decode. It replaces the special cases glint has today (the bit 31
    meaning, glint-only drop), so the storage code is about as large but uniform.
  - (b) touches the normal form, encoder, decoder, fit, compose plans and lighting's cover walk.

**Recommendation: (c).** **Decided 2026-12-15 (the orchestrator, by the owner's delegation): (c), built in OP8.1.**
- Covers remain each closure kind's role. This is the Substrate model and costs nothing in OD5.
- The glint-only variant slot becomes typed per-closure extensions (D, Fresnel and frame interfaces, declared sizes).
- Registered closure kinds declare a record size of 16 or 32 B.
- OP8.1 builds:
  - the cover role on closure kinds (built-ins expressed through it, `RegisterCoverKind` removed);
  - the extension slot with glint moved onto it, and a registered D extension from the example module (the gate's stored
    variant);
  - declared record sizes, exercised by the example kind.
- Later, each as a feature through this slot with no storage work of its own: a thin film (Fresnel interface), anisotropy
  (frame interface plus a tangent in the basis table), and the optical extensions of §11.
- This changes storage's layout (layout 8) and `SlabRecordTests`. Records are written each frame by generated code, so as far as read no cache
  version changes; the shader store recompiles the encoders once (to confirm in OP8.1).
- As built (OP8.1, 2026-12-15): no cache version changed; the first preprocess after the change rebuilt the static
  import shaders (548 of 1369) and rewrote 12,640 CLod pack entries, because the SlabCore sources are in the converter
  fingerprint (939 s against the usual warm run). An extension kind's `Modulation` takes the closure's `LocalFrame`
  (HLSL `SlabFrame`), so a D extension can be anisotropic about the tangent. A demo or host that registers no extension
  compiles one extension slot (`SLAB_EXTENSION_SLOTS` 1) and 16 B records (`SLAB_REGISTERED_RECORD_WORDS` 4), so SaveLab
  keeps the glint slot it had.

### 11.5 OP9 stages: content, the library side (planned 2026-12-15)

**Scope.** The owner's standing rule of 2026-12-14 puts library and renderer capability, proven by demo fixtures, ahead of
Skyrim and SARP work: the goal is a material library that can represent everything needed. The OP8 close-out recommended
staging OP9's library items first, and the orchestrator accepted that under the owner's delegation (2026-12-15, §13
"OP9 scope"). OP9 is therefore the library side of §11's old OP9 row:

- the bounded `fold`, and the `land` function measured against the custom-node terrain (LS1, LS4, LS6);
- glTF and USD materials through library functions;
- offline program sets and cache formats.

The Skyrim library and SARP's lowering (§9's SARP bullet, the rest of the old row and §11.1's surface-name and identity
row) become **OP11**, planned after OP9's close-out with its own owner questions. Decals as geometry stay deferred by the
owner and are not in OP9 (§13).

**Standing rules that shape the stages.**
- No on-demand compiles: every new program, variant and pipeline compiles up front from known usage.
- Modules do not depend on each other: the terrain and example modules ship data and HLSL, and the host registers them.
- Materials knows no geometry representation.
- No versioned names: interfaces change in place.
- Each stage's gate is scoped to what the stage touches, and says why each skipped check is skipped (handoff §3). The full
  gate runs once, at OP9.8.

**What exists (2026-12-15, OP8 closed).**
- *Language.*
  - `MaterialGraph`, the f64 reference, and the MaterialX loader `ORGMaterialsMtlx`, which is import side only (OD14). The
    loader brings MaterialX's surface shaders in as small stand-in graphs (§17, OP1 stage 2).
  - `brlib` functions written in MaterialX reach the renderer as checked-in node tables (`MaterialLibraryFunctions.inc`,
    written by a build-time tool).
  - Module provider libraries are read by the module's XML subset reader (since OP9.7b, MaterialX reads them: offline
    into a serialized form the module loads, or directly where `ORGMaterialsMtlx` is linked).
  - Graphs have no loops. A texture is an instance constant of one `Sample` node, not a value. An external is a single
    value.
  - A custom surface node is one Slab closure (W28).
- *Terrain.*
  - A thin C++ graph over `terrain.surface`, `terrain.height` and the occlusion node. The layers stay terrain HLSL
    (`TerrainEvaluateSurface`): the per-region layer loop, group-shared weights, stochastic tiling, parallax and the dominant
    glint (the study's C1-C7).
  - The RVT bake calls the surface provider, not the terrain program's surface slice.
  - SaveLab terrain pose `EvaluateMaterialGroupsPass`: about 1.23-1.26 ms (OP8.5).
- *Importers.*
  - glTF reads `KHR_materials_clearcoat`, `sheen`, `specular`, `ior`, `transmission`, `volume`, `emissive_strength`,
    `unlit` and `KHR_texture_transform` into `MaterialDescription`.
  - USD reads UsdShade networks (UsdPreviewSurface, OpenPBR inputs) into `MaterialDescription`, and NIF does the same.
  - All three lower at load through `BuildMaterialDescriptionGraph` to `br_openpbr_surface`.
  - The caches store `MaterialDescription` under the import converter fingerprint: NIF payloads (version 56), USD material
    manifests (version 12) and the glTF scene cache.
- *Kinds and fit.*
  - Extensions dispatch Distribution only: a Fresnel or Frame extension is refused at registration.
  - `ToSlab` is generic, and there are no per-kind `Merge`/`ToSlab` checks (§8).
  - Plans with a cover move are held to the fit's 0.11 bound (W67).
  - The Fuzz cover over a white base exceeds the furnace (1.017 at normal incidence), and the model is not reciprocal (0.36 relative difference with fuzz).
- *Program sets.*
  - SARP's preprocess compiles the content program set from its static descriptions
    (`PrecompileContentMaterialPrograms`), the archive replay, `resource_set.txt` and `displacement_set.txt`.
  - BasicRenderer has no preprocess, so the demo compiles new programs, compose pipelines and Reyes variants on first use;
    the terrain's Reyes variants take 40-68 s on a cold store.
  - Each generator bump makes SARP's preprocess cold. OP8 had three (12 to 15), each 669-939 s.

| Stage | Delivers | Depends on |
|---|---|---|
| **OP9.1** Kind and fit correctness | The Fuzz cover's furnace excess, reciprocity, the energy-correct Sink (W67), per-kind `Merge`/`ToSlab` checks, extension-list merges, the fit tables callers pass down | OP8 |
| **OP9.2** Handle values and record lists | Texture handles as graph values (LS3); the record list as a resource-view provider form; provider resources declared in coverage hits | OP9.1 |
| **OP9.3** `fold` | The bounded `fold` with LS4's combines, its reference, twin and code generation | OP9.2 |
| **OP9.3b** Reciprocal energy compensation | Slab's Turquin multiple-scattering term replaced by a reciprocal (Kulla-Conty style) compensation; the rest of the reciprocity error (owner, 2026-12-15) | OP9.3 |
| **OP9.4** The `land` function; LS6 | Terrain layers as a library over `fold`; both terrain forms kept, each with a somewhat complex example, and measured (Q4); the terrain graph from a document, the RVT bake through the surface slice | OP9.3b, Q1, Q4 |
| **OP9.5** glTF through the library | MaterialX surface shaders and `KHR_materials_*` as library functions; Fresnel and Frame extensions; `KHR_texture_procedurals` | OP9.1, Q1, Q3 |
| **OP9.6** USD through the library | UsdPreviewSurface, OpenPBR and MaterialX networks in USD as graphs; primvars as named streams (W93's USD half) | OP9.5 |
| **OP9.7** Offline program sets and cache formats | The program-set archive; BasicRenderer's preprocess; content caches per Q2; provider libraries read through MaterialX per Q1 | OP9.4, OP9.6, Q2 |
| **OP9.8** Close-out | Docs, the handoff for OP11, the full gate, the OP9 close-out row | OP9.7 |

OP9.4 and OP9.5 to OP9.6 are independent after OP9.3b and OP9.1, so they may run in either order. They share nothing but the
build. OP9.3b runs before OP9.4 so that the SaveLab and demo references are retaken once, before the terrain work judges
images against them.

#### OP9.1 Kind and fit correctness

Fix the library's known energy and reciprocity errors before new content reaches them: glTF sheen is a fuzz over a base,
and `Mix(Exact)` folds and over-budget imports go through the fit's cover moves.

- **Scope.**
  - The furnace excess: find the term in the Fuzz cover's transfer or interreflection that puts a white Lambertian base at 1.017 of the
    furnace, and fix it in the model, the closure HLSL and the CPU twin. Then EXTERNAL_TWO_TONE gets its white case
    (A = B = 1) back.
  - Reciprocity (owner wants it fixed): find the terms that break light-view symmetry, fuzz layering and albedo-scaled transmission
    first, and fix them. Reciprocity becomes a test with a limit, on the CPU and on WARP.
  - The energy-correct Sink (W67; the owner's answer of 2026-12-14 left it for fit work): renormalise the sunk closure's
    weight so that plans with a cover move meet the merges' bound. If the bound is not reached, record the residual.
  - The per-kind checks §8 planned: for every built-in and registered kind, `ToSlab`'s albedo error against the reference,
    and the energy of a merge of two `Mix` siblings of that kind. A registered kind is then checked as a built-in is.
  - Extension merges: a plan records the extension kind it drops (a `DropExtension` before the merge), so that the shape and the values
    name the same survivors. The GPU fit follows bit for bit.
  - Tables: callers pass their `SlabTables` down, the lazy table build goes, and TEST_VEIL gets a Slab-like BSDF again.
- **Exit gate.**
  - T1 and T2:
    - The layered furnace within 1e-3 for every kind under every cover, white bases included.
    - The reciprocity test within its stated limit, fuzz included.
    - `MaterialsSurfaceGpuTests.compose` with one bound for every plan (W67 closed), or the residual recorded in W67.
    - The per-kind checks in `SlabKindGenericTests` and `SlabKindGenericGpuTests` (the GPU's per-kind fit checks are
      `MaterialsSurfaceGpuTests.registered`'s); `SlabFitTests` and
      `MaterialFitCompileTests` updated.
  - T3: images change only where fuzz or a cover-move plan is. Those changes are attributed against the reference and judged
    raster against path traced within the blend tolerance. The scenarios: `kind-mix`, `kind-mix-pt`, `program-kinds`,
    `contributor-coat` and the fuzz and coat baselines. New references are taken.
  - SaveLab unchanged (it has no fuzz and no coats).
- **Gate scope.**
  - Touches: SlabCore's model and fit, and the closure HLSL, so every lighting shader.
  - Runs: build, ctest, and the whole demo set (lighting changed everywhere).
  - SaveLab census and terrain poses, one pre,post pair, to show nothing changed. SlabCore is in the import converter
    fingerprint, so the preprocess is cold and the pre side's images are not a comparison: post is judged against the
    reference.
  - Cost: the coverage and deferred cases only if the fix adds per-pixel work.
  - hdr-noise: skipped (no change to history or noise).

#### OP9.2 Handle values and record lists (LS3)

- **Scope.**
  - *Handle values.* Texture handles become graph values, with a type per dimension (§3.1's handle types), legal in instance
    data, in records and as node arguments:
    - `Sample` takes a handle value, with `NonUniformResourceIndex` where the compiler cannot prove the handle is uniform;
    - custom nodes take handle arguments (§16 item 8; the parallax march is the first case);
    - streaming feedback reports per texture for handles from data (§16 item 11);
    - a handle from data carries no gradient.
  - *Record lists.* An external whose value is a list: a count and typed per-element fields, texture handles among them, at
    a sample. It is a resource-view provider with a generated accessor, `Count(s)` and `Get(s, i)`, declared in provider
    libraries (a `br_external` with a record schema). This extends §3.3's view rows, and is not a fourth shape.
    - Missing cases: compile (unregistered: the declaration's default); frame (no resource: the fallback, a count of 0);
      sample (an index at or past the count: the default).
    - The CPU twin reads fixture lists.
  - *Fixture.* `demo.splats`, a demo host record list (BasicRenderer's demo only, as `demo.ground` is) whose records hold
    handles to the demo's textures, read per world tile. The example modules stay as they are.
  - *Coverage hits.* The fixture gives a coverage program a list read (a splat with alpha holes), so the coverage dispatch's hit
    tests declare the provider resource union, as evaluation does.
- **Exit gate.**
  - T1: handle and list types through validation, link and the reference.
  - T2: generated code against the reference on WARP, for handle samples and list reads.
  - The three missing cases each give their stated default.
  - Scenarios `record-list` and `record-list-pt`: raster against path traced within the blend tolerance; the coverage read
    in rays.
  - LS3's incremental cost, measured on a cost case against the same material with constant handles: the handle loads per
    element and the samples per pixel.
  - Programs without handles generate the same text (a diff of the program archive).
  - Demo compiles: none after the demo's preprocess (OP9.7; before it, first use only, none repeated).
- **Gate scope.**
  - Touches: the compiler, code generation, the provider library reader and the coverage dispatch's declarations.
  - Runs: build, ctest, the new scenarios, and a smoke of the demo set (program compilation changed).
  - SaveLab census only if the generator version moves, for 0 compiles and exact counts.
  - Cost: the new case only.
  - hdr-noise: skipped.
- **As built (2026-12-15).**
  - *List reads* are brlib node definitions, read by an `ExternalDecl` with `read` = `ListCount` or `ListField` and a
    `field`:
    - `br_list_count(name, missing)` gives an integer;
    - `br_list_get_<type>(name, field, index, default, missing)` gives a value of the field's type, for `float`, `integer`,
      `color3`, `color4`, `vector2`-`vector4` and `filename` (the handle, which has no `default`: an absent handle is the
      null texture).
  - *A record list* is a resource view whose library entry has `brrecord="field:type, ..."` (`ProviderLibrary.cpp`; a view
    with an export and a state). Its fields are laid out in `uint4` rows: a field never crosses a row, and a handle takes a
    row of its own, a `MaterialBindingSpanEntry`. The export holds a header row per cell (first record row, count) and then
    the records. The state holds the available flag, the planar rows and the grid.
  - *Link.* A list read binds only a record list, a value read only a value provider, and the field must exist with the
    read's type. Anything else is rejected as a type mismatch.
  - *The missing cases, as specified:*
    - compile: unregistered gives the read's default, a count of 0 or the null texture;
    - frame: no resource, or the state's flag clear, gives an empty list;
    - sample: an index at or past the count gives the default.
  - *Handles from data.* An `image` whose `file` is a list read samples `MaterialsDataTexture(row)` with the sample's
    gradients. The texture's descriptors are non-uniform: the host's `MaterialsHostSampleRole` uses `NonUniformResourceIndex`,
    as for every texture. The host reports streaming feedback per texture for `MATERIALS_ROLE_DATA` (W106). A custom node
    takes a `filename` argument as a `MaterialsTexture`. Programs without lists generate the same text, so there is no
    generator version bump.
  - *The CPU twin* reads `SampleInputs::lists`; `MaterialsCodegenGpuTests` runs `record_list.mtlx` on WARP from a fixture
    list. The case set covers a valid index, an out-of-range index, an unregistered list, a custom node with a handle
    argument, and the whole material with the list unavailable.
  - *The fixture* `demo.splats` (`src/Integrations/DemoSplats`, `BR_DEMO_SPLATS=1`, command `demo.splats`) is a 4 x 4
    grid of world tiles over x, z in [-8, 8], with 0-3 records per tile of `tex:filename, tint:color3, scale:float`. Its
    scenarios are `RecordList.cs` with `record_list.mtlx`, and `MaterialBaselines.cs`' coverage card with
    `record_list_coverage.mtlx`.
  - Coverage hits declare provider resources; the declarations are the whole union while a coverage dispatch exists (W105).
  - New rows: W105-W107 and D69.

#### OP9.3 `fold` (LS1, LS4)

- **Scope.**
  - `fold(list, body, combine, max)` as a `brlib` node, `br_fold`. For a fixed `max` its MaterialX reference is the
    unrolled expansion (the study's §4). It needs:
    - graph IR and validation;
    - the optimiser inside loops (constant folding stops at per-element data; slices still split, so a coverage slice folds
      only the coverage);
    - the derivative plan (the body's gradients are the sample's);
    - code generation (`[loop]` with an early exit at the count);
    - the CPU twin, an interpreter loop, and the f64 reference.
  - Combines (LS4):
    - `sum`;
    - `Mix(Parameter)`, one closure set;
    - `argmax(key)`;
    - `Mix(Exact)`, only with an explicit `max` of at most the budget's closure count. Its static shape is the body's times
      `max`, brought to budget at compile time by the fit of OP9.1.
  - Normalisation over a list (the study's C4) is two folds, a `sum` of the weights and then the body. This is documented in
    the language reference as the pattern, not as a combine.
  - Fixtures:
    - `fold_layers.mtlx`: a vertex-painted four-layer wall. A fold over `demo.splats` records, with a height blend (C4) and
      the stochastic sample as a custom node (C5). (As built: a planar-projected floor, not a vertex-painted wall, and the
      stochastic sample a node-graph definition rather than an HLSL custom node; see "As built" below.)
    - `fold_argmax.mtlx`: the dominant record's glint (C7).
    - An Exact fold with `max` 2 over budget.
  - Each limitation found is recorded in the study's §7 and in §13 (LS4).
- **Exit gate.**
  - T1:
    - Every combine against the unrolled reference.
    - Identity stable: `max` enters identity, the list's contents do not.
    - Derivatives against finite differences.
  - T2: per slice on WARP.
  - Scenarios `fold` and `fold-pt`:
    - endpoints: a list of one equals the body alone, and a count of 0 gives the default;
    - raster against path traced within the blend tolerance, in deferred and stochastic.
  - Cost: a fold program against the same material unrolled by hand as a graph. The loop's overhead is reported (it feeds
    LS6).
- **Gate scope.**
  - Touches: the compiler and code generation. Programs without `fold` generate the same text (archive diff).
  - Runs: build, ctest, the fold scenarios, and a smoke of the demo set.
  - SaveLab only if the generator version moves (0 compiles, exact counts).
  - Cost: the fold cases.
  - hdr-noise: skipped.
- **As built.**
  - *Form.* MaterialX has no function-typed inputs, so a fold is written as a call of a node-graph function (a `nodedef`
    with an `index` input) carrying `brfold` (`sum`, `argmax`, `parameter`, `exact`), `brlist` and `brmax` attributes; the
    loader lowers it to the canonical `br_fold_index` and `br_fold_*` nodes (brlib). An optional `default` input doubles as
    the fold's default and is passed to the body only if the body reads it, so an unread argument does not make the caller's inputs live in the coverage slice. Language reference §3.8.
  - *Compiler.* `ExpandFolds` (`MaterialFold.cpp`) unrolls `Mix(Exact)` before compilation (max at most 4,
    `kFoldExactMaxLimit`; at most 64 otherwise); nested folds are refused. Code generation emits a `[loop]` with an early
    exit at the count; a parameter fold merges in program (`materialFold.hlsli` `MaterialsFoldMerge`, the fit's closure
    merge, so its host binds the fit tables), and its closure is labelled `c<fold node>`. A list is
    opened once per function body and coordinate. Generator version 15 to 16.
  - *Reference and twin.* The f64 reference and the CPU twin run the loop; T1 checks every combine against the unrolled
    reference, the endpoints, identity (`max` in, list contents out) and gradients against finite differences
    (`MaterialFoldTests`); T2 per slice on WARP (`MaterialsCodegenGpuTests` with `fold.mtlx`). Two bugs found and fixed: a program's identity took the source link's
    provider versions, and the codegen test's host aliased the fit tables.
  - *Fixtures, as built.* `fold_layers.mtlx` folds over `demo.splats` on the demo floor with a planar projection, not a
    vertex-painted wall: `M_fold_layers` (an argmax height fold, then a parameter fold weighted by height, C4),
    `M_fold_layers_stochastic` (C5: the stochastic sample is a node-graph definition over `cellnoise3d`, offset by half a
    cell so a flat floor does not sit on the lattice, not an HLSL custom node) and `M_fold_exact_budget` (an Exact fold of
    coated layers, five closures, over budget). `fold_argmax.mtlx` (C7): the dominant record's tint and glint density.
    `fold_cost.mtlx`: a sum fold and the same graph unrolled by hand.
  - *W67.* Attempted and not landed: two forms of the energy-correct `Sink` were built and reverted (Cutover W67).
  - *Gate (run 20261215_142132, SaveLab rerun 20261215_144653).* Build, deploy, preprocess cold (719 s, 38 programs, 0
    gaps); ctest 180/182 (`BasicTelemetryTests` 0xc0000409 and `ModulePublicationTests`, D71, each passing alone); the
    build-input audit with the new files intent-to-add in a temporary index. Program archive: the 35 SARP programs with
    generator 15 and 16 files are identical after the header and content key; 4 programs have new identities with text
    identical to their generator-15 files (identity no longer takes the link's provider versions). Demo smoke: baselines, reflections, instance, instance-pt,
    coverage-program, displacement, kind-mix, providers, record-list, record-list-pt, record-list-coverage pass. `fold`
    and `fold-pt`: the unavailable list gives the default (base colour span 0), the folds change 4791-5515 of 16000 floor
    tiles; raster against path traced, ratio error over the default 0.0081/0.0073 (layers), 0.0097/0.0100 (stochastic),
    0.0245/0.0228 (Exact), 0.0466/0.0470 (argmax, judged at 64 px tiles, glints alias at 16), deferred/stochastic,
    tolerance 0.05, IoU 0.92-0.99. SaveLab census, terrain, terrain-grass pre,post: 0 compiles, counts equal,
    `EvaluateMaterialGroupsPass` 1.096/1.080, 1.228/1.228, 1.227/1.212 ms (the first pair's pre was invalid: it mixed shader generations);
    terrain-grass post hit D60 once and passed on one retry. Cost (one pair, information): the fold against the unrolled
    graph, `EvaluateMaterialGroups` deferred 0.731 against 0.742 ms, stochastic 0.738 against 0.744, `PathTrace` 1.773
    against 1.715 (+3.4%); the fold's three-record material covers part of the frame, so its loop overhead is within the
    whole pass's noise in raster.

#### OP9.3b Reciprocal energy compensation

The owner decided on 2026-12-15 (§13 "Reciprocal compensation") to replace Slab's Turquin multiple-scattering term with a
reciprocal one. It is the remaining asymmetry OP9.1 measured: 0.08 at roughness 0.3 up to 0.56 at roughness 1 on rough
metals.

- **Scope.**
  - A reciprocal energy-compensation lobe in the Kulla-Conty form, `f_ms(l, v) = (1 - E(l)) (1 - E(v)) / (pi (1 - E_avg))`,
    scaled by a Fresnel average term for coloured F0, in place of Turquin's `1 + F0 (1 / E - 1)` factor on the single-scatter
    lobe. `E` and `E_avg` come from the baked GGX and average tables (the single baked table set); a new column or table is
    baked if the Fresnel average term needs one, in SlabCore's table build.
  - The model (`SlabKinds.cpp`), the closure HLSL (the Slab family's evaluation and its sampling pdf, which gains the
    compensation lobe's cosine-weighted share), the CPU twin and every consumer that calls them: deferred, stochastic,
    forward/AVBOIT and the path tracer.
  - The fit's `ToSlab` and merge moves, whose albedo targets include the compensation, are checked again; any merge that
    matched Turquin's albedo is refitted.
  - The reciprocity limit for the Slab family drops from 0.2 to the other kinds' 1e-3 (`SlabKindGenericTests`), and
    `MaterialsSurfaceGpuTests.sampling` keeps its limit with metals included.
- **Exit gate.**
  - T1 and T2: the layered furnace within its OP9.1 bound for every kind under every cover; reciprocity within 1e-3 for
    every kind, metals and rough Slab included, on the CPU and on WARP; `SlabFitTests` and `MaterialFitCompileTests`
    updated.
  - T3: images change where rough metals and rough dielectrics are. Raster against path traced within the blend tolerance
    on `kind-mix`, `program-kinds`, `growth` and the baselines.
  - **References retaken once**: the demo set's references, and SaveLab's `build/materials_gate/reference`, so that OP9.4's
    terrain work is judged against references that already carry the new compensation.
- **Gate scope.**
  - Touches: SlabCore's model and tables, and the closure HLSL, so every lighting shader (as OP9.1).
  - Runs: build, ctest, the whole demo set, SaveLab census, terrain and terrain-grass, one pre,post pair, post judged
    against the reference (SlabCore and the closure includes move every program's compile; the generator version moves only
    if generated text changes).
  - Cost: the deferred and stochastic cases (the compensation is per-pixel work in every Slab evaluation).
  - hdr-noise: skipped.
- **As built.**
  - *Model.* `f = D G2 F / (4 mu_l mu_v) + F_ms (1 - E(l)) (1 - E(v)) / (pi (1 - E_avg))`, with
    `F_ms = F_avg^2 E_avg / (1 - F_avg (1 - E_avg))` and Schlick's cosine-weighted `F_avg = F0 + (F90 - F0) / 21`. The
    directional albedo is `F0 a + F90 b + F_ms (1 - E)`, its average `F0 A + F90 B + F_ms (1 - E_avg)`; at F = 1 the
    furnace is exact. CPU `SlabKindMath.h` (`MultipleScatteringFresnel`, `MultipleScatteringShape`, `SpecularAlbedo`,
    `SpecularAverage`), `SlabKinds.cpp`, the f64 reference (`SlabReference.cpp`, the lobe's albedo integrated with cosine
    samples); HLSL `slabClosureEval.hlsli` (`SlabEvaluateSpecular`, `SlabMultipleScatteringFresnel`, `SlabSpecularAlbedo`),
    `slabTables.hlsli` (`SlabLookupGgxAverage`), the covers and the composer. Glints multiply the whole specular, the lobe
    included, as they did Turquin's factor.
  - *Tables.* The average table is two columns (A, B; was A, B, Ak, Bk), `R32G32_Float`; `E_avg = A + B`. No new table: the
    compensation reads E and E_avg from the GGX and average tables. `1 - E` is read through a `complement` interpolated from
    each node's exact `(1 - a) - b`, not as `1 - (a + b)` after interpolation (float cancellation at low roughness). The
    reference's GGX quadrature warps toward the VNDF disk's rim (`u1 = 1 - (1 - t)^4`), because 1 - E (now read by the
    lobe) was resolved to 30-80% at low roughness; `BuildSlabTables`' default grid is 128 (was 64); `SlabTablesBaked.inc`
    rebaked (GGX, FON and average change).
  - *Sampling.* Slab's specular sampling stays pure VNDF (pdf > 0 wherever the lobe is, so unbiased), not the plan's
    mixture with a cosine share: with the mixture, `AlbedoThroughput`'s nine fixed points missed covered albedos by 5-8%
    (`SlabSurfaceTests` covered albedo 0.048/0.081 against 0.013 with VNDF; IBL split-sum 0.038/0.066 against 0.013).
  - *Fit.* `MatchSpecular` and `ToSlab` solve the compensated albedo, `(P - Q u)(1 - e u) = K u^2` for u = F_avg, by the
    cancellation-free root (the form that keeps a small root's digits in float) for F90 (`SolveF90`) and F0 (`SolveF0`) (CPU `SlabFit.cpp`, GPU `surfaceFit.hlsli`).
    `ToSlab` caps F90 by the normal-incidence solve only where F0 clamps to 0 (otherwise F90 alone compensated at mu 1;
    a general cap amplified float error past `MaterialsSurfaceGpuTests.registered`'s fit bound). The cover merges' et/eb use
    the compensated albedo.
  - *Limits.* `SlabKindGenericTests`: every kind, Slab and TEST_VEIL included, reciprocal to 1e-3 (worst 1.65e-15; was 0.2,
    worst 0.186); layered furnace 0. `MaterialsSurfaceGpuTests.sampling` includes metals and holds the device's lighting to
    1e-3 (worst 3.85e-7; was 0.02 without metals). Two GPU-against-CPU bounds loosened for the lobe's table conditioning (W111).
  - *Images.* Coloured rough metals darken, as Kulla and Conty's series is below Turquin's `F0 (1 - E)` term (white metals
    and dielectrics barely move). Baselines deferred, by roughness over metal pixels (F0 > 0.3): r < 0.25 +0.3%,
    0.25-0.5 0.0%, 0.5-0.75 -3.7%, > 0.75 -9.6%; dielectrics within 0.1%; whole frame -0.1%. Scenario means against
    OP9.3's references (mean relative HDR difference, raster / path traced): baselines 0.49% / 0.26%, reflections 0.55%,
    instance 0.55% / 0.13%, growth 0.37% / 0.26%, dynamic 0.56%, displacement 0.76%, coverage 0.19-0.28% / 0.14-0.16%,
    terrain 2.0% (highlight-clamped 0.64%) / 0.20%, terrain-rays 1.7%; decals and terrain blends identical. Surface planes
    identical (Reyes ties and W34's reported planes aside). SaveLab lit-hdr against OP9.3's references: terrain 1.14%,
    terrain-grass 1.14%, terrain-pt 2.04%, terrain-rays within noise; every other plane within noise.
  - *Gate (runs 20261215_152502 to 20261215_164304).* Build and full build; ctest 180/182 (D53's
    `OpenRenderGraphExternalResourceTests` under -j16, passing alone; the build-input audit passes, no new files); deploy,
    preprocess (1135 s, 38 programs, 0 gaps, 0 failed). Demo, every default scenario (references written): all pass; the first
    launches of `baselines`, `dynamic` and `program-kinds` compiled on demand and failed, then passed warm; raster
    against path traced (`kind-mix`, `custom-surface`, `blend`, `providers`, `record-list`, `fold`) within tolerance. SaveLab
    census, terrain, terrain-pt, terrain-rays, terrain-grass, pre,post: 0 compiles, counts equal; images change in lit-hdr
    only (above); `EvaluateMaterialGroupsPass` 1.137/1.108, 1.283/1.304, terrain-rays and terrain-grass within the pre
    launches' spread on a second pair (the first pair's terrain-rays reflections +11% and terrain-grass +5.1% were launch
    noise: `Ray Traced Reflections Pass` is bimodal, 2.8 or 3.3 ms, on both sides, D50). References retaken (post,post; the
    old set kept in `build/materials_gate/reference_backup_20261215_op93`), then post judged against them: demo smoke and
    every SaveLab pose within noise. **Cost:** `stress` `EvaluateMaterialGroups` +4.4% deferred (2.505/2.528 against
    2.625/2.614 ms) and +3.5% stochastic (2.512/2.538 against 2.629/2.609), over two pairs: the lobe's arithmetic and the
    average lookup the albedo, cover and composer now make. Coverage cases flat (only 2-3 us passes flagged). The harness
    fails a SaveLab or cost launch with shader compile errors instead of timing it (a follow-up to the pre bundle that mixed shader generations).

#### OP9.4 The `land` function and LS6

- **Scope.**
  - *The land library.* The terrain module (ORG-TerrainRVT) ships its layers as a library, a `.mtlx` document that the
    Materials module loads directly through `ORGMaterialsMtlx` (Q1, answered 2026-12-15: only Materials links MaterialX;
    the terrain module does not):
    - `LandLayer`, a function from a layer record and the sample to slab inputs and a height, using the stochastic sample
      custom node (C5);
    - `land`: `fold(terrain.layers, LandLayer, Mix(Parameter), 8)`, after a first fold for the height blend (C4), with
      `argmax` for the dominant glint (C7) and parallax as a custom node over the blended height with handle arguments
      (C6);
    - `terrain.layers`: a record list of the region's layer references, with handles from the layer table;
    - the weights: first a Function provider that reads the region blocks per sample (the cooperative load is lost,
      LS5's tracked cost). A `terrain.weights` resource view, whose producer pass loads cooperatively, is built only if the
      3% rule needs it.
  - *The terrain graph as a document the module ships.* BasicRenderer registers it (OD29); the C++ graph goes.
  - *The RVT bake.* It runs the selected form: the program's surface slice in a `Field` context for the graph, the provider for the custom node.
  - *LS6.* Both forms are built, selectable by a terrain module option, and measured. Both stay (Q4, answered 2026-12-15):
    the measurement is recorded in §13, and neither form is deleted.
  - *Examples of both paths.* Each form gets a somewhat complex example beyond the demo terrain: several layers with a
    height blend, the stochastic sample, the dominant glint and parallax, so that both are exercised as library users would
    write them.
  - *Kept behaviour, either way:*
    - the overlay source's surface (`terrain-blend*`);
    - Reyes displacement through `terrain.height`;
    - ray hits;
    - the terrain and RVT debug views through the host's debug hook (W31 stays open);
    - identity (family Terrain).
- **Exit gate.**
  - T1 and T2: `land` against its unrolled reference with fixture layer tables. `LandLayer`'s stochastic node has no twin,
    so it is checked by path tracer agreement, and the report says so.
  - Demo `terrain`, `terrain-pt`, `terrain-rays`, `terrain-displacement`, `terrain-blend` and `terrain-blend-cs`: images
    within the RULES against the custom node's references, with differences attributed against the reference.
  - SaveLab terrain, terrain-pt, terrain-rays and terrain-grass:
    - 0 compiles, counts and picks equal;
    - RVT page counts and telemetry equal;
    - captures within the RULES against the reference.
  - LS6: `EvaluateMaterialGroupsPass` and the RVT bake passes at the terrain pose, the graph against the custom node,
    interleaved pre,post,pre,post. The result is recorded in §13 under LS6; both forms are kept whatever it shows (Q4).
  - The terrain graph is a document; the graph form's RVT bake runs the surface slice in a `Field` context.
- **Gate scope.**
  - Touches: the terrain module, its library and BasicRenderer's terrain registration.
  - Runs: build, ctest, the terrain demo scenarios, and the SaveLab poses above, pre,post,pre,post.
  - The census pose once (8.6% of its pixels are terrain).
  - Cost: the demo `terrain` case.
  - hdr-noise: skipped.
  - Terrain read wrong over the whole frame in some post launches, as in OP8.5. LS6's timing pairs leave
    out launches that show its signature.
  - If the GPU layer table's layout changes and SARP's terrain material cache layout with it, `kTerrainMaterialCacheVersion`
    is bumped (SARP's `AGENTS.md`).
- **As built (2026-12-15).**
  - *Documents.* The terrain module ships `terrain_material.mtlx` (`kMaterialDocument`): `M_terrain`, the custom-node form
    (the module's evaluation, unchanged), and `M_terrain_land`, the graph form. `terrain_land.mtlx` (`kLandLibrary`) holds
    the fold bodies: `ND_terrain_land_layer` (a `parameter` fold's body: one layer through `ND_terrain_layer`, weighed by its
    paint weight times `exp(height * land_sharpness)`, one slab with the dominant glint), `ND_terrain_land_occlusion` (a sum
    fold) and `ND_terrain_glint_texcoord`. `terrain_providers.mtlx` adds the layer nodes (`ND_terrain_layer`,
    `ND_terrain_layer_occlusion`, `ND_terrain_rvt`, `ND_terrain_glint`) and the record list `terrain.layers` (eight providers).
    The module links no MaterialX (Q1); BasicRenderer loads the document through `ORGMaterialsMtlx` (`Libraries::Load` takes
    module libraries) and builds the run's form (`BrTerrainMaterialGraph`); the C++ terrain graph is gone.
  - *The fold.* `M_terrain_land`'s default is the RVT's surface (`terrain_rvt`); where the page is resident the layers are
    skipped (weight 0). `terrain.layers` is a record list of the region's layer references, written each frame by
    BasicRenderer's producer (`BrTerrainLayerList`, the `TerrainLayers` technique).
  - *Bake (the graph form runs its surface slice).* The module's RVT bake takes a host hook (`Options::rvtBake`,
    `TERRAIN_RVT_HOST_BAKE`, `TerrainHost/terrain_rvt_bake.hlsli`); under the land form BasicRenderer bakes each texel by
    evaluating the program's surface slice (`terrain_rvt_bake_host.hlsli`) and recovering albedo and metallic from the slab
    (W120). The custom form keeps the module's own bake.
  - *Choice.* `BR_TERRAIN_FORM=custom|land` (default custom; W118); the preprocess compiles both forms' programs.
  - *Examples.* `Scripting/Scenarios/Materials/terrain_examples.mtlx`: `M_terrain_land_rules` (the land fold with height
    sharpness 6, a stochastic cellnoise moss detail weight, a slope and altitude snow rule with fractal albedo, `br_mix` chains,
    vertex colour, blend height) and `M_terrain_custom_rules` (the custom node with the same rules). `TerrainExamples.cs` binds
    each form and example to the demo terrain (`material.program`); `MaterialDescriptionGraphTests` compiles both.
  - *Kept behaviour.* The overlay source composes the module's evaluation in both forms (W115); Reyes displacement through
    `terrain.height` in both; ray hits evaluate the land program (SaveLab terrain-rays: one more hit bin); debug views are the
    custom form's (W112); identity family Terrain (the land nodes set the record's glint and metallic flags as the custom node).
  - *Found and fixed.* A `static` layer context cached between node calls read back zeros in some programs; each node
    builds its own. The function split of `TerrainEvaluateSurface` cost +19% `EvaluateMaterialGroupsPass` at SaveLab's terrain
    pose with unchanged program text; the custom form keeps its single body (W119). The land form's Reyes normal blend and CLod
    normal spread are applied per layer (`BrTerrainLandAdjust`). Glint density at or below 0 is no glint (reference and kernel).
  - *Differences, land against custom (attributed).* Demo `terrain`: 65 px of base colour by 1 LSB and 360 px of normals by
    0.02 degrees. Demo `terrain-displacement` (RVT on, Reyes): normals mean 0.84, p99 3.9 degrees, colours 1-2 LSB, depth under
    1e-3 relative but 675 px and 618 silhouette flips. SaveLab terrain: normals mean_rel 5.0%, lit HDR 4.0%, at the layers'
    transitions: the fold merges normals through the fit (world space, pairwise), the custom blend in derivative space, and the
    land bake bakes it into the RVT (Layered Study limitation). Metallic-workflow identity flag clear on about half the terrain
    pixels (W120). RVT: page keys identical, allocated 1277 against 1267, more pages short and refreshed since startup (D75).
  - *LS6 (§13).* `EvaluateMaterialGroupsPass` at SaveLab's terrain pose, alternating custom, land, custom, land: 1.226, 1.804,
    1.231, 1.823 ms (and a land warm-up 1.785): land +47%; terrain-grass 1.250 against 1.780; terrain-rays 1.283/1.234 against
    1.756, hit evaluation 1.49 against 1.59; `PathTracePass` within its bimodal spread (10.6-12.2 custom, 11.9-13.2 land). Demo
    terrain (`terrain-examples` cost case; no RVT, so every pixel evaluates its layers as the bake does per texel), stochastic:
    custom 6.588/6.522, land 13.711/13.718 ms (2.1x); the examples: land-rules 11.893, custom-rules 9.136. The RVT bake passes
    run only on page requests, so they have no steady-state timing; the demo case is their per-sample cost. Custom stays the
    default; both are kept (Q4).
  - *Gate (scoped; runs 20261215_182037 to 20261215_202836).* Touches the terrain module (its shaders, documents and bake
    hook), BasicRenderer's terrain integration and nodes, the MaterialX loader's module libraries, the glint form rule, the
    harness. Checks: full build, ctest 180/182 (`OpenRenderGraphCopyQueueUploadTests` passes alone; `RendererBuildInputAudit`
    passes with the new files intent-added in a temporary index), boundary audits; deploy, preprocess (39 programs, 0 gaps; one
    warm preprocess failed once in the static scene recipe plans and passed on rerun). Demo, custom form: `terrain`, `terrain-pt`, `terrain-rays`,
    `terrain-displacement`, `terrain-blend`, `terrain-blend-cs`, `terrain-examples` pass (last run 20261215_202836, surfaces
    identical but identity and one Reyes tie); land form: the same six pass with surface differences reported (above), terrain
    against terrain-pt share difference 0.0030. Smoke: `blend` (a known w1 flake once), `custom-surface`, `fold`,
    `record-list`, `providers` pass; `baselines` differs in three path-traced tiles of one specular highlight (tile_max 0.0132
    against 0.01, mean_rel 3e-5; the pre bundle matches its reference, so it is the recompiled path tracer's sampling, not a
    material change). SaveLab, custom form, pre,post then post,pre (runs 20261215_195102, 195705) and terrain-pt
    pre,post,pre,post (200215): 0 compiles, objects 16873, rows 3813, picks match, captures within noise;
    `EvaluateMaterialGroupsPass` terrain 1.227/1.219, census 1.078/1.049 and 1.110/1.080, terrain-grass 1.218/1.250 and
    1.226/1.223, terrain-rays 1.244/1.283 and 1.281/1.234; `PathTracePass` 10.609/10.695 against 10.560/10.627 interleaved
    (the pairs' +11% was its bimodality); terrain-rays reflections D50's bimodality. D60's message in some post launches,
    reported. Land form SaveLab: 0 compiles after the store had the bake variant (compiled when a land-form graph is first built), counts equal, captures beyond noise as
    attributed above. Cost: LS6 above (the demo `terrain` cost case is `terrain-examples`). hdr-noise skipped (no history
    change).

#### OP9.5 glTF through the library

- **Scope.**
  - *MaterialX's surface shaders as library functions*, replacing the loader's stand-ins: `gltf_pbr` and
    `open_pbr_surface`, then `standard_surface`. They are written in MaterialX where they can be, and reach the run time as
    `brlib`'s functions do.
  - *The glTF importer builds graphs.* It calls a base library function and one function per extension, so
    `MaterialDescription` leaves the glTF path (OD10). The extensions are:
    - today's eight and `KHR_texture_transform`;
    - `KHR_materials_iridescence`, a thin film through a Fresnel extension;
    - `KHR_materials_anisotropy`, through a Frame extension and a tangent in the basis table.
  - Refused with a diagnostic, their base kept (Q3 (a), answered 2026-12-15): `KHR_materials_dispersion` and
    `KHR_materials_diffuse_transmission`. `KHR_materials_variants` is out of scope.
  - *Fresnel and Frame extensions.* A dispatch per interface in the generated kinds file, and the lighting that applies it (Fresnel in the specular
    term, the frame before the closure's local frame) in deferred, stochastic, forward/AVBOIT and the path tracer. Each
    gets a CPU twin and a drop-or-bake fit move.
  - *`KHR_texture_procedurals`.* MaterialX graphs in glTF's JSON are walked into a `MaterialGraph` through the node table
    (nodes are named by their `nodedef`). This needs no MaterialX at run time.
  - The glTF scene cache stores the material's source (Q2 (b)), with its version bumped.
  - *Fixtures.* Generated glTF files (`make_fixtures.py`), one per extension with a parameter sweep, and the scene
    `gltf-extensions`.
- **Exit gate.**
  - T1: each library function against the reference at fixture values; the Fresnel and Frame extensions in `SlabRecordTests`
    and the generic tests (encoding, CPU against WARP).
  - Scenarios `gltf-extensions` and `gltf-extensions-pt`:
    - raster against path traced within the blend tolerance per row;
    - an extension at weight 0 equals the base material.
  - The existing glTF content in the demo set: images within the RULES against the reference.
  - A `KHR_texture_procedurals` material equals the same graph loaded from `.mtlx` (identity equal, surface planes
    identical).
- **Gate scope.**
  - Touches: the importer, the library and the kinds dispatch. Every slab-lighting shader gains the per-interface
    dispatch.
  - Runs: build, ctest, the whole demo set, and the SaveLab census pose, one pre,post pair (SaveLab registers no Fresnel or
    Frame extension, so: unchanged, 0 compiles).
  - Cost: the coverage and AVBOIT cases (the lighting dispatch changed).
  - hdr-noise: skipped.
  - If `MaterialDescription.h` or another fingerprinted converter source changes, the NIF payloads are rewritten, and
    SaveLab post is judged against the reference.
- **Split (2026-12-15).** OP9.5 runs in three sub-steps, each gated and reported on its own: **(a)** the library's surface
  functions and the glTF importer building graphs; **(b)** the Fresnel and Frame dispatch in every lighting path with
  CPU twins, then `KHR_materials_iridescence` and `KHR_materials_anisotropy`; **(c)** `KHR_texture_procedurals`, the
  fixtures and the `gltf-extensions` and `gltf-extensions-pt` scenarios.
- **As built, OP9.5a (2026-12-15).**
  - *Surface functions* in `brlib_ng.mtlx`: `br_ior_f0`; `br_gltf_pbr_base`, `br_gltf_unlit`, `br_gltf_clearcoat`,
    `br_gltf_sheen`; `br_open_pbr_base`, `_coat`, `_fuzz`; `br_standard_surface_base`, `_coat`, `_sheen` (thin wrappers
    over the OpenPBR ones). `MaterialsLibraryFunctions` tables surface nodes too (closure, Mix, Weight, Layer).
  - *Loader*: `open_pbr_surface`, `standard_surface` and `gltf_pbr` call those functions, one per layer the shader has (a
    layer whose weight is a literal 0 is not called). A `brsurface` definition with a node graph expands as a function
    instead of becoming a kind. UsdPreviewSurface keeps the loader's own graph until OP9.6.
  - *SlabCore*: `br_gltf_material` (`BuildGltfMaterial(GltfMaterialArguments)`, `GltfMaterialFamily`, `GltfProxyArguments`,
    `GltfKindSchemaNode`, `GltfUvTransform`), calling the brlib functions once with numeric arguments; T1 in
    `MaterialLibraryTests` ("gltf": nine variants against `br_openpbr_surface` through the proxy, to 1e-9) and
    `MaterialsMtlxLoadTests` ("SurfaceFunctions": `gltf_pbr` and `open_pbr_surface` documents against the C++ library).
  - *Importer*: the glTF describer writes `GltfMaterialArguments`, not a `MaterialDescription`; the scene cache stores
    them (`kSceneCacheMaterialVersion` 5, Q2 (b)), each texture slot naming its scene texture by key (`#<index>`). The
    realizer calls `Material::CreateFromGraphSource`: the content program is built from the source
    (`BuildMaterialGraphSourceGraph`); the row is still made from an internal description. `dispersion` and
    `diffuse_transmission` are refused with a warning, the base kept (Q3 (a)). One texture transform per material, the first texture slot's;
    the kind base is built in C++. Behaviour change: under `KHR_materials_unlit` the vertex colour now multiplies
    the emission, as the extension specifies.
  - *Gate* (runs 20261215_215653, the warm rerun 222837 and the pre-side check 223046): deploy, preprocess (39 programs, 0 gaps; NIF payloads rewritten,
    `Material.cpp` is fingerprinted), full build, ctest 182/182 (259/259 in the full tree). Demo: every scenario passes
    against the reference except `baselines` and `growth-pt`, whose path traced tiles (tile_max 0.0132 and 0.0153) are
    identical on the pre side (OP9.4's); `displacement`, `terrain-rays`, `kind-mix-pt` and `program-kinds` failed in
    their first launch, which compiled, and passed warm; `kind-mix deferred_vsm vs pathtraced` sits at its bound for brushed tiles. Every
    surface plane identical except identity. SaveLab census: post 0 compiled, 16873 objects and 3813 rows as the
    reference (pre launch 14946 objects: the pre host against rewritten payloads); `EvaluateMaterialGroupsPass` 1.124 ms
    post, 1.194 pre. Cost flat: coverage `EvaluateMaterialGroups` 0.569/0.571 (programmable), 0.695/0.698 (baked);
    avboit `TransparentVBOITShade` 2.280/2.282, `EvaluateMaterialGroups` 0.371/0.368; the flagged passes are 1 us
    rounding steps on 0.002-0.020 ms passes.
- **As built, OP9.5b (2026-12-16).**
  - *Fresnel and Frame dispatch.* `ExtensionKindModel` gains `FresnelFactor`, `TangentFrame`, `FrameModulation` and `Bake` (defaults: 1, the
    frame, 1, the parameters); `RegisterExtensionKind` accepts Fresnel and Frame kinds. The generated kinds files dispatch
    each interface over its own kinds (`SlabExtensionKindFresnelFactor`, `...TangentFrame`, `...FrameModulation`, `...Bake`,
    `...Interface`; the registered file adds `SLAB_REGISTERED_FRESNEL_EXTENSION_COUNT` and `..._FRAME_...`).
  - *Lighting* (`surfaceLighting.hlsli`, so deferred, stochastic, forward/AVBOIT and the path tracer): with a registered
    Fresnel or Frame kind, a closure's frame is turned by its Frame extension before anything reads directions in it, and
    each extension's factor on the specular is per channel: Fresnel `F_ext / Schlick(F0, F90)` at l . h (F0 the closure
    shape's specular colour, F90 the Slab payload's), Frame its anisotropic D G2 over the isotropic one. Without such a kind
    the code is the Distribution path alone (compiled out). The factor scales the whole specular, the multiple-scattering lobe included; IBL applies none
    (until OP9.5d). CPU twin: `SlabSurfaceModel::Evaluate`, and `slabSurface.hlsli` `SlabSurfaceEvaluate` for the GPU tests.
  - *Fit:* `MATERIALS_FIT_DROP_EXTENSION` bakes a Fresnel or Frame extension into F0, F90 and roughness (`Bake`) before it
    drops it; Distribution extensions are dropped as before. A Fuzz closure takes no extension of any interface.
  - *Kinds* (the Materials module's SlabCore, `SlabExtensionsGltf.cpp`, HLSL `slabExtensionThinFilm.hlsli`,
    `slabExtensionAnisotropy.hlsli`): `THIN_FILM` (id 26, Fresnel; factor, thickness nm, film IOR; Belcour and Barla's
    sensitivity form as the glTF sample renderer evaluates it; bake: the cosine-weighted average F matched by Schlick's)
    and `ANISOTROPY` (id 27, Frame; strength and a world direction, W125; the KHR alphas `mix(a, 1, s^2)` and `a`; bake:
    alpha toward the RMS of the two). A host opts in with `materials::RegisterGltfExtensionKinds()`; the demo does
    (`BR_DEMO_GLTF_EXTENSION_KINDS=0` turns it off), SARP does not (W128).
  - *glTF:* `GltfMaterialArguments` carries `KHR_materials_iridescence` and `KHR_materials_anisotropy` (`kGltfMaterialVersion`
    2); `br_gltf_material` puts `br_ext_thin_film` and `br_ext_anisotropy` over the base, before the coat and sheen, when the
    kinds are registered (else the base alone, a warning from the importer). The anisotropy direction is the tangent
    frame's (`tangent`, `bitangent` of the normal map's UV set) rotated by the rotation and the texture's rg, not by `KHR_texture_transform`'s rotation. The
    importer reads both; the scene cache stores them (`kSceneCacheMaterialVersion` 6); `GltfTextureSlots` lists the slots
    once for the importer, the cache and the description graph.
  - *T1:* `SlabRecordTests` "typed extensions" (encoding, lighting decoded against the original to 1e-2, strength 0 equal
    to the base to 1e-12, Fuzz refused); `SlabKindGenericTests` (generic Fresnel and Frame checks; THIN_FILM against an
    independent Python evaluation at four fixture points to 1e-9; factor 0 exactly 1); `SlabKindGenericGpuTests` category
    6 (CPU against the GPU: Fresnel factor 2e-6, frame 6e-8, modulation 5e-7, bake 5e-7); `MaterialLibraryTests` "gltf
    extensions" (both, textured or not, compile and evaluate as their source, payloads, structure against values, factor
    and strength 0 leave the factors 1) and "gltf extensions unregistered" (the base's program).
  - *Gate* (runs 20261215_224915 pre-snapshot, 225847 build and ctest, 230226 preprocess, 232604 demo, 235538 warm
    `program-kinds`, 235557 and 235721 SaveLab, 235941 cost): deploy, full build, ctest 180/182 then 182/182
    (`MaterialsSurfaceGpuTests.registered` ran a stale binary: `build.cmd 16 all` does not build it; `OpenRenderGraphCopyQueueUploadTests` passed on rerun),
    preprocess 39 programs, 0 gaps (1412 s, 899 static import shaders recompiled; no NIF rewrite). Demo: every scenario
    passes against the reference except `baselines` and `growth-pt` (OP9.4's path traced tiles, 0.0132 and 0.0153, as
    before) and `program-kinds`, which compiled in its first launch and passed warm; surface planes identical except
    identity; `kind-mix`'s brush 84%/82%. SaveLab census pre,post twice: counts, picks and 0 compiled equal;
    `EvaluateMaterialGroupsPass` +5.1% and +3.8%: launch spread (the evaluation shaders of eight census
    programs compile to identical DXIL pre and post). Cost: coverage and AVBOIT flat
    (`EvaluateMaterialGroups` 0.571/0.573 programmable, 0.700/0.700 baked; `TransparentVBOITShade` 2.287/2.281; the flags are
    1 us steps on 0.002-0.07 ms passes); `stress` +2.1% deferred, +2.5% stochastic (2.629/2.684, 2.640/2.707), inside 3%.
  - *Left for (c):* `KHR_texture_procedurals`, `make_fixtures.py`, the `gltf-extensions` and `gltf-extensions-pt`
    scenarios (raster against path traced per row, an extension at weight 0 equal to the base in images).
- **As built, OP9.5c (2026-12-16).**
  - *`KHR_texture_procedurals`* (SlabCore `MaterialProcedurals.h/.cpp`): `ProceduralGraph` holds a graph as the extension's
    JSON does (inputs, outputs, nodes; a node input is a value, a node and output, or a graph input).
    `BuildProceduralOutput` walks an output into a `MaterialGraphBuilder` through the node table: a node by its `nodedef`, or
    resolved from its category and types (`ResolveNodeDef`); graph inputs become their values; links are type-checked;
    cycles, unknown nodes, out-of-range links and wrong value sizes are refused with the graph's name. Only primitive and
    provider nodes; anything else refuses the graph. No MaterialX at run time.
  - *glTF:* a texture slot (`TextureSlot`) may name a procedural graph and output instead of a file; `br_gltf_material`
    samples it as a texel (float splatted, vector2 as (x, y, 0, 1), three channels with alpha 1), so every slot that takes a
    texture takes a procedural. `GltfMaterialArguments` carries the graphs (`kGltfMaterialVersion` 3); the importer reads
    the root `procedurals`, checks each slot's graph and output, and on any failure warns and keeps the fallback texture;
    the scene cache stores the graphs (`kSceneCacheMaterialVersion` 7). Graph values are program structure. The
    proxy row drops a procedural slot to its factor.
  - *T1:* `MaterialLibraryTests` "gltf procedurals" (the spec's checker graph: compile, equivalence, the checker at five
    UVs, a packed metallic-roughness output, a nodedef-named node equal to a resolved one, a graph value a new program and
    a factor not, the proxy, six refusals); `MaterialsMtlxLoadTests` SurfaceFunctions (the same graph as a `.mtlx` nodegraph
    on `gltf_pbr`'s base colour equals `br_gltf_material` with the procedural at three UVs to 1e-9).
  - *Fixtures:* `make_fixtures.py` writes `gltf_extensions/<row>.glb` (a row of four spheres per extension, a sweep each:
    the eight, `texture_transform`, `iridescence`, `anisotropy`, `procedurals` (the checker at tilings 2-16), the refused
    `dispersion` and `diffuse_transmission`) and `procedurals.mtlx` (the same graphs as materials).
  - *Scenarios* `gltf-extensions` (deferred_vsm) and `gltf-extensions-pt` (`GltfExtensions.cs`): every row loaded once and
    parked, then placed one at a time on the stage; `procedurals-mtlx` binds the procedural row's spheres to
    `procedurals.mtlx`. The gate's `check_gltf_extensions` judges them (W131): rows that render as the base (transmission
    and volume recorded, dispersion and diffuse transmission refused) by the reference rules; each sweep's weight-0 sphere
    against the base; `procedurals-mtlx` against `procedurals` (identity equal, surface planes identical); raster against
    path traced per row within the blend tolerance plus each mode's noise.
  - *Gate* (runs 20261216_000940 pre-snapshot, 002359 build, 002506 and 002822 first scenario runs, 003554 deploy, full
    build, ctest, preprocess and demo, 010000 warm `instance` and `program-kinds`): deploy, full build, ctest 182/182,
    preprocess 39 programs, 0 gaps, 0 static import shaders compiled (no NIF rewrite: no fingerprinted source changed). Demo:
    every scenario passes except `baselines` and `growth-pt` (OP9.4's path traced tiles, 0.0132 and 0.0153, as before),
    `instance` (mean 1.69% in a launch with 3148 C1 errors) and `program-kinds` (A/A 1.01-1.07%, D65; it compiled 3),
    both passing warm. `gltf-extensions` and `gltf-extensions-pt` (0 compiled, 40 s and 39 s): steps pass in both modes
    (weight-0 spheres within 0.24% mean and 0.36% per tile raster, 0.06% path traced; base rows equal; `procedurals-mtlx`
    equal to `procedurals`, identity and surface planes identical). Raster against path traced: clearcoat, emissive
    strength, ior, procedurals, texture transform and unlit within the bound; **anisotropy and iridescence out (image-based light applied no extension),
    sheen and specular out (fixed in OP9.5d)**, so that check fails as known. SaveLab skipped: SARP calls none of the changed code
    (`BuildGltfMaterial`, `TextureSlot`, the glTF scene cache and importer are glTF-only), no shader and no fingerprinted
    converter source changed, and preprocess compiled nothing. Cost skipped: no lighting or evaluation shader changed.
  - *OP9.5 exit gate:* T1 (OP9.5a-c's tests) passes; the scenarios' weight-0 and procedurals checks pass; the existing glTF
    content passes against the reference; raster against path traced holds for six of the ten changing rows, and the four
    out are image-based light applying no extension and the environment's weak specular. OP9.5 closed with both open; OP9.5d
    fixed them.
- **As built, OP9.5d (2026-12-16; image-based light's extensions and specular, a correctness stage before OP9.6).**
  - *Triage.* `GltfExtensions.cs` takes `GLTF_EXTENSIONS_LIGHTING` (`sky_sun`, the default; `sun_only`, the sun under the
    black environment; `sky`, the environment alone). Direct light alone, every row matched raster against path traced
    (0.02-0.03); the environment alone, raster's specular response was far too weak (`ior` +1.7% against +12.7%, the
    `specular` sweep's sign reversed). Cause: the prefiltered environment cubemap was RGBA8 UNorm, so the split sum's
    specular radiance was clamped at 1 while the SH irradiance kept the sky's sun (52% of `sky.hdr`'s energy).
  - *Environment fixed* (`EnvironmentManager.cpp`, `EnvironmentFilterPass.h`, `blurEnvironment.hlsl`): the prefiltered cubemap is
    RGBA16F; its BC6H cache takes it unconverted under a new name (`<env>_prefiltered_hdr_<res>_bc6h.dds`; the clamped files
    are ignored); the prefilter's sample count scales per mip (2^24 a face, 64 to 65536 a texel, 1 for the mirror mip), so
    the sun stays smooth in the rough mips. It changes every environment-lit raster image (SARP's too: SaveLab uses `sky`),
    so the demo and SaveLab references were retaken (owner's decision, option A).
  - *Extensions in image-based light* (`surfaceLighting.hlsli` `MaterialsLightingImageClosure`, `formSurface.hlsli`): image-based light lights a
    Slab closure with each Fresnel and Frame extension baked in by its kind's `Bake`; compiled out without registered
    Fresnel or Frame kinds (SARP). A Frame extension's stretched reflection is not modelled (W134).
  - *Sheen colour fixed* (`brlib_ng.mtlx` `br_gltf_sheen`, regenerated `MaterialLibraryFunctions.inc`, `GltfShapeArguments`): glTF's
    sheen weights its fuzz by max(sheen colour), colour over that, so the base keeps 1 - max(colour) E as the spec says; it
    was dimmed by the colourless fuzz cover's 1 - E at any non-zero colour. The proxy row weighs by the factor, not per texel.
  - *Cover transmission in image-based light fixed* (`MaterialsLightingCoverMeanTransmission`, `FormSurfaceImageTransfer`): the diffuse lobe's image-based light
    takes each cover's cosine-weighted mean transmission (its kind's `Transmission` at four Gauss-Legendre points, once per
    surface), not its transmission at the normal, which kept nearly all of a fuzz's. (sqrt of `MeanRoundTrip` was tried
    first: its dielectric crossing doubles a coat's absorption path, and `fold`'s coated row moved away from path tracing.)
  - *Gate harness:* `GLTF_KNOWN_OFF` is empty; the sheen row has an allowance of 0.10 from measured evidence (W133: the
    sheen's split sum, `TestIblSplitSum`'s recorded approximation); `check_fold`'s `M_fold_argmax` tolerance is 0.07 (W136:
    its glints' sun reflection, smooth in image-based light); `MaterialLibraryTests` compares a textured sheen's fuzz by its
    weighted colour (the proxy row weighs by the factor, not per texel).
  - *Open:* D83 (direct-light clearcoat row, not in the gate's lighting). W131's "raster darker" is the missing indirect
    light, not the environment (re-measured, Cutover W131).
  - *Gate:* `pre-snapshot --git-head` (HEAD SARP 26e53eb, BR 33c61dcd); deploy, ctest 181 of 182 (D71's `ModulePublicationTests` flake under -j16, passed alone), preprocess 39 programs, 0 gaps (run 20261216_020700). Demo, scoped (run 20261216_021551, 0 compiled): `gltf-extensions` against `gltf-extensions-pt` passes every row (anisotropy err 0.033 of bound 0.075, clearcoat 0.022/0.053, ior 0.002/0.050, iridescence 0.022/0.056, sheen 0.124/0.171 with W133, specular 0.014/0.065; `GLTF_KNOWN_OFF` is empty); `fold` raster against path traced passes (`M_fold_exact_budget` 0.0415 of 0.05, `M_fold_argmax` 0.056-0.057 of W136's 0.07); `kind-mix` (all three modes), `program-kinds` pass; `reflections` and `baselines` failed only against OP9.3b's references (raster lit HDR mean_rel 1.5-1.9% from the specular image-based light; `baselines`' path traced tile_max 0.0132 as before), so retaken. Raster against path traced under the sky alone and sun alone (`GLTF_EXTENSIONS_LIGHTING`) before and after: sun-only rows unchanged (mean 0.0002, sheen +0.003 by the sheen colour fix); sky-only ior +1.7% against path traced's +12.7% before, in bound after; the specular sweep's sign fixed. SaveLab census pre,post,pre,post (run 20261216_022306, after one discarded launch that wrote the new cache and compiled its BC6H compressor): counts equal (16873 objects, 15 programs, 3813 rows), 0 compiled, `EvaluateMaterialGroupsPass` pre 1.072/1.081 post 1.065/1.076 ms, `DeferredShadingPass` (the image-based light) pre 0.235/0.234 post 0.235/0.235 ms: no RGBA16F bandwidth cost. Cost (runs 20261216_022504, 022745): `EvaluateMaterialGroups` coverage 0.570/0.573 (programmable), 0.697/0.696 (baked), stress 2.621/2.647 (+1.0%), avboit interleaved 0.368,0.369/0.380,0.376; `TransparentVBOITShade` 2.268,2.279/2.280,2.335; flagged rows only 2-3 µs raster passes. References retaken (old set in `build/materials_gate/reference_backup_20261216_op95d`): demo default set (run 20261216_023110, which includes `baselines` and `growth-pt` path traced; its step failures were transient: D85, D86, W30's `custom-surface` w1, `program-kinds`' first launch; all passed again alone, run 20261216_025219); SaveLab poses `census,terrain,terrain-pt,terrain-rays,terrain-grass` (runs 20261216_025450 and, for the captures, 20261216_030616, `--update-captures --sides post,post`: OP9.3b's captures stayed after `--update-reference` alone), judged post against them: SaveLab every pose within its launch noise, 0 compiled (run 20261216_031203; terrain lit HDR mean_rel 0.159% against noise 0.160%), and `baselines`, `reflections`, `growth`, `growth-pt`, `dynamic`, `instance` pass (run 20261216_031514; `baselines`' and `growth-pt`'s path traced failures from before OP9.5d are gone with the retaken references).

#### OP9.6 USD through the library

- **Scope.**
  - USD material conversion builds graphs:
    - UsdPreviewSurface as a library function (MaterialX's `UsdPreviewSurface` definition);
    - OpenPBR networks through OP9.5's function;
    - any UsdShade network of MaterialX nodes (`info:id` `ND_*`, the UsdMtlx form), walked into a `MaterialGraph` through
      the node table, like `KHR_texture_procedurals`.
  - `.mtlx` files referenced from USD are loaded by the Materials module through `ORGMaterialsMtlx` (Q1).
  - Primvar reads (`geompropvalue`, primvar readers) bind as named geometry streams, CLod attribute sets behind the host's
    per-mesh table, when a network reads a non-UV primvar. This is W93's USD half.
  - The USD material manifest (`USDMaterialCache`) stores the material's source (Q2 (b)), with its version bumped.
  - *Fixtures.* Small generated USD files: a UsdPreviewSurface, an OpenPBR, and a MaterialX network with a procedural and
    a primvar read. Scenarios `usd-materials` and `usd-materials-pt`.
- **Exit gate.**
  - A USD network's graph equals the equivalent `.mtlx` document's (identity equal, surfaces identical).
  - Raster against path traced within the blend tolerance.
  - Existing USD content: images within the RULES.
  - Stale manifests are rejected and rebuilt, not misread.
  - `CLodCacheTool` still loads no `d3d12.dll` or `dxgi.dll`.
- **Gate scope.**
  - Touches: the USD importer and its cache.
  - Runs: build, ctest, the USD scenarios, and a smoke of the demo set.
  - SaveLab census, one post launch against the reference: the USD conversion sources are in the import converter
    fingerprint, so NIF payloads are rewritten. The check is 0 compiles and exact counts.
  - Cost and hdr-noise: skipped (no per-pixel change).

- **Split (2026-12-16).** OP9.6 runs in two sub-steps, each gated on its own: **(a)** the library side: brlib's
  UsdPreviewSurface functions (replacing the loader's own small graph), the standard surface shaders' mapping shared by the loader and a network walker, and the
  walker for UsdShade networks of MaterialX nodes (images and a surface shader as the root), with T1 equivalence against
  `.mtlx` documents; **(b)** the importer side: the USD importer reads UsdShade networks (the `mtlx` render context and
  `ND_*` shader ids; UsdPreviewSurface networks as the same form, so existing USD content moves onto brlib's function), a
  `.mtlx` referenced by a shader's `sourceAsset` loads through `ORGMaterialsMtlx`, `MaterialGraphSource` carries a network or
  a document reference, the manifest stores that source (`kManifestVersion` 13), primvar reads bind as named geometry streams
  (W93's USD half), the fixtures and the `usd-materials` and `usd-materials-pt` scenarios, and the exit gate.
- **As built, OP9.6a (2026-12-16).**
  - *Carry-overs.* The preprocess compiles TextureFactory's block compressors (BC7 mode 6, BC6H) with the
    switchable variants (`br::render::TextureBlockCompressionPipeline`, declared by the pass and precompiled by
    `PrecompileRecordedShaderArtifacts`), and `BC7CompressionReadbackPass` keeps one readback timeline with a value per batch
    (a timeline per batch died with its job while the runtime still held its handle). D83's cause found and recorded (raster
    lights a coat with the sun as a delta direction, the path tracer with its disc; Cutover D83), left open as a lighting
    change.
  - *UsdPreviewSurface in brlib* (`brlib_ng.mtlx`): `br_usd_preview_surface_base` (metallic workflow), `_specular_base` (specular workflow:
    structure, so the caller picks) and `_clearcoat` (index 1.5, 0.1 mm), regenerated `MaterialLibraryFunctions.inc`.
  - *The mapping* (SlabCore `MaterialSurfaceShaders.h/.cpp`): the loader's stand-in moved into SlabCore as
    `BuildSurfaceShader` over a `SurfaceShaderInputs` interface (an input as connected, literal or unset; a port for one),
    with `RecogniseSurfaceShader` and the tables of the inputs it reads with MaterialX's defaults (`SurfaceShaderInputDefs`;
    open_pbr_surface, gltf_pbr, UsdPreviewSurface). The loader resolves the inputs from its document; its open_pbr_surface,
    standard_surface and gltf_pbr graphs are unchanged, UsdPreviewSurface now calls brlib's functions.
  - *The network walker* (`MaterialProcedurals.h`): `BuildSurfaceNetwork(builder, network, shaderNode)` and
    `CheckSurfaceNetwork` walk a `ProceduralGraph` read from a UsdShade network: the node table's value, geometric and image
    nodes (a `file` input is a filename with its `colorspace`, as the loader maps an image), and one standard surface shader
    as the root, its unset inputs from the tables. `standard_surface` is refused (accepted since CS2); brlib's nodes are refused. Fixed: a geometric stream was read in the working colour
    space, where the loader reads data.
  - *T1:* `MaterialsMtlxLoadTests` "Networks": each shader with no inputs against its document (every default in the
    tables against MaterialX's definition), a UsdPreviewSurface network (textured diffuse through a primvar UV, connected
    normal, specular workflow, clearcoat, opacity threshold) and an OpenPBR network (a texcoord checker and a primvar read on
    the coat weight) against the equivalent `.mtlx` documents: equal program identity, instance values, constant block and
    bindings; refusals (standard_surface, an unknown input, a non-shader root, a brlib node).
  - *Gate:* `pre-snapshot --git-head` (run 20261216_031836; HEAD SARP b64e7e5, BR 1bf30845); deploy, full build, ctest 182/182, preprocess 39 programs, 0 gaps (run 20261216_033317; no NIF rewrite: no fingerprinted source changed). Verification of the compressors' precompile (run 20261216_033905): SaveLab census with `sky_prefiltered_hdr_2048_bc6h.dds` deleted rebuilt it, 0 compiled, no stale-handle or UAV line. SaveLab census post against the reference (run 20261216_033940): 0 compiled, 16873 objects, 15 programs, 3814 rows as the reference. Demo smoke of the scenarios that load documents (run 20261216_034010: `baselines`, `program-kinds`, `kind-mix`, `fold`, `gltf-extensions`, `gltf-extensions-pt`, `custom-surface`, `terrain`, `record-list`): all pass, 0 compiled. Skipped: the rest of the demo set (no shader, binding or program compilation changed; the loader's graphs for open_pbr_surface, standard_surface and gltf_pbr are unchanged, and no demo or SaveLab content loads a UsdPreviewSurface document), cost and hdr-noise (no per-pixel change), the USD scenarios (OP9.6b's).
  - *Left for (b):* everything in the split's (b): no USD content reads a network yet, so the exit gate's USD checks are (b)'s.
- **As built, OP9.6b (2026-12-16).**
  - *The reader* (`src/Assets/Import/USD/USDMaterialNetwork.h/.cpp`, `ReadMaterialNetwork`): the surface output of the `mtlx`
    context, else the universal one. A shader with `info:implementationSource = sourceAsset` and `info:mtlx:sourceAsset` is a
    Document source (the resolved file, the material by `subIdentifier`). A shader whose id is `ND_open_pbr_surface_surfaceshader`,
    `ND_gltf_pbr_surfaceshader`, `ND_UsdPreviewSurface_surfaceshader` or `UsdPreviewSurface` is a Network source: every node
    upstream as a `ProceduralGraph` node (`ND_*` as itself; a value, a connection, an interface input; a file's colour space
    from its attribute). USD's own nodes are written as MaterialX's `usd_preview_surface.mtlx` implements them: UsdUVTexture is
    `ND_image_color4` (fallback as default; wrap modes; `scale` and `bias` as multiply and add when not identity; outputs by
    `extract` and `combine3`; `sourceColorSpace` sRGB, raw, or auto: sRGB when the shader prim has an `rgb` output, raw otherwise), UsdPrimvarReader_* is `geompropvalue`,
    UsdTransform2d is scale, `rotate2d` by minus the rotation and offset, conjugated by the importer's v flip, (s, 1 - t). Refused,
    with a warning naming the reason, onto the description path: displacement (W138), BRNifly's content (W139), an unmapped
    node, a network `CheckSurfaceNetwork` refuses.
  - *The source* (`MaterialGraphSource`, `Material.h`): `kind` Gltf, Network or Document; the network and its shader node, or
    the document and material; `row`, the importer's description, which the row is built from; `textures` by file.
    `BuildMaterialGraphSourceGraph` builds a network through `BuildSurfaceNetwork` (an image's file renamed to its loaded asset)
    and loads a document through `ORGMaterialsMtlx` (`LoadMaterialDocument`: the terrain material's libraries, a document cache;
    `MaterialGraphImages` names its images), so BasicRenderer links MaterialX only through the Materials module (owner Q1). A
    network that does not build or a document that does not load renders as the proxy with a warning (`MaterialManager`).
    `Material::ForEachReferencedTexture` visits a network's or document's textures, so they stream (they are loaded apart from
    the row's; found by the fixture's textured sphere sampling the white fallback).
  - *The importer.* `ProcessMaterial` reads the network after the description, loads its images
    (`LoadMaterialGraphSourceTextures`, sRGB per the image's colour space), and `ResolveMaterialForMesh` builds the material
    with `Material::CreateFromGraphSource`. Existing UsdPreviewSurface content (MaterialBaselines' USD layouts) now builds from
    its network through brlib's `br_usd_preview_surface_*`, which fixes the description path's near-black specular workflow in
    the path tracer for it.
  - *W93's USD half.* `BindNetworkUvSets`: a two-component read of a texture set (`st`, or a set the description names) is
    that set's `texcoord`. Every other primvar a network reads is a named stream: the mesh's float primvars of those names are
    one-component sets, not flipped, after the texture sets and `st` (`BuildMaterialUvSetDescriptors`, the headless
    extractor's `requiredUvSetNamesFor`), read by programs through the host's per-mesh stream table. A document's primvar reads
    are not streams: its `geompropvalue` nodes take their defaults.
  - *The manifest* (`USDMaterialCache`, `kManifestVersion` 13): each entry stores its source (network or document, no row or
    textures), and a cached assembly builds its material from it; another version is rejected and rebuilt. The headless
    extractor (`AppendWholeAssetAssemblyCaches`, `CLodCacheTool`) stores it too. `USDMaterialNetwork.cpp/.h` are in the import
    converter fingerprint.
  - *T1* (`MaterialDescriptionGraphTests` "usd networks"): a network in the `mtlx` context against the same graph through a
    sourceAsset document (program identity, instance block, bindings); a UsdPreviewSurface network (UsdUVTexture sRGB with
    clamp and scale, UsdTransform2d, a primvar reader of `st` bound as texture set 0, opacity threshold) builds a cutout and
    compiles; displacement and BRNifly refused; the manifest round-trips the network, and version 12 is rejected.
  - *Fixtures and scenarios.* `make_fixtures.py` writes `usd_materials/` (gitignored `.usda`, rows of four spheres: `base`,
    `same`, `preview`, `openpbr`, `network`, `network-mtlx`) and the committed `usd_materials.mtlx` (the network row's
    materials as a document, from the same node lists). `UsdMaterials.cs`; the gate's `usd-materials` and `usd-materials-pt`
    (POST_ONLY, default set), judged by `check_usd_materials`: `same` equals `base` and `network-mtlx` equals `network` by the
    reference rules, and raster against path traced per row by GltfExtensions' pattern rule with W140's allowances.
  - *Gate:* `pre-snapshot --git-head` (run 20261216_034828; HEAD SARP 2d094f2, BR b433455c); targeted build and full build, ctest 181/182 (run 20261216_042114; `RendererBuildInputAudit` fails only because `USDMaterialNetwork.cpp/.h` are untracked until the commit); preprocess 39 programs, 0 gaps (run 20261216_042323; NIF payloads rewritten: `Material.cpp` and the USD sources are fingerprinted). Demo default set (run 20261216_042703): 97 of 98 pass, the existing USD content (`baselines`' layered and UsdPreviewSurface layouts, now on networks) within the RULES against the reference; `displacement` failed its first launch with 4 compiles (the demo is not preprocessed) and passes warm, 0 compiled (run 20261216_044601). `usd-materials` and `usd-materials-pt`: `same` = `base` and `network-mtlx` = `network` in both modes (identity equal, surfaces identical except identity), raster against path traced within bound per row (W140; captures kept in run 20261216_041957). Stale manifests: version 12 rejected (T1; the version and the converter fingerprint are both checked on load). `CLodCacheTool` on `network.usda`, `preview.usda` and `network-mtlx.usda` with an empty cache root: exit 0, built and stored the network sources, no `d3d12.dll` or `dxgi.dll` loaded. SaveLab census post (run 20261216_044651): 0 compiled, objects 16873 as the reference, programs 16 and rows 3815 (the reference launches 16/17 and 3813/3814: rows vary with load order, WARN), `EvaluateMaterialGroupsPass` 1.025 ms against 1.062-1.102 at start; D60 fired once (known). Cost and hdr-noise skipped (no shader changed).
  - *Found on the way:* the fixture's textured sphere sampled the white fallback (network images were not in the material's streamed set; fixed in `ForEachReferencedTexture`), and a primvar read of `st` read no stream (fixed: `BindNetworkUvSets`). The description path's specular workflow rendered near black path traced; found by running the scenarios on the pre exe (run `pre_usd_scratch`).
  - *OP9.6 closed:* every exit check above holds; open rows W138-W140, D83.

#### OP9.7 Offline program sets and cache formats

- **Scope.**
  - *The program-set archive, a Materials format.* It holds:
    - per program: its source and identity, and the variants its known usage needs (Reyes, voxel, ray hit, debug views,
      each registered source's compose pipelines);
    - the generator version, the kind and extension registry's identity and the provider libraries' identities;
    - the resource union and the displacement set, today's `resource_set.txt` and `displacement_set.txt`.

    It is versioned: a mismatch is rejected and rebuilt, never misread.
  - *BasicRenderer's preprocess.* A device-free entry (DXC only) that lowers the content it is given, compiles the set and
    writes the archive and the shader store. Its inputs:
    - glTF and USD scenes and `.mtlx` documents;
    - the demo scenarios' fixture lists;
    - registered module libraries and overlay sources.

    The demo and `deploy_demo.ps1` run it, so a demo gate launch compiles nothing.
  - *SARP's `PrecompileContentMaterialPrograms`* moves onto the same API, with the same output for SaveLab. SARP's lowering
    itself is OP11's.
  - *Content caches.* glTF scene cache, USD manifest and NIF payload store the material's source (Q2 (b)): a library call
    with its argument block, or a document reference. The program set is the separate archive above, keyed by program
    identity and generator version. Versions are bumped and
    fingerprint lists updated (both `AGENTS.md`s).
  - *Provider libraries through MaterialX.* Q1's route: the Materials module's XML subset reader for provider and module libraries moves onto MaterialX
    (`ORGMaterialsMtlx`), which Materials may now link at run time; the subset reader goes.
- **Exit gate.**
  - Cache trees verified as SARP's `docs/preprocessing.md` "Verifying a change" describes, a cold tree against a warm one,
    for BasicRenderer's caches and SARP's.
  - The demo set and SaveLab: 0 compiles after their preprocess, counts and program counts equal.
  - A stale archive or cache is rejected and rebuilt.
  - Under Q2 (b): a generator bump recompiles programs and leaves content caches warm. Load-time lowering at SaveLab scale
    (about 1,044 materials in a frame) is measured and reported.
- **Gate scope.**
  - Touches: caches, the preprocess and program loading.
  - Runs: deploy, preprocess cold then warm, full-build, ctest, the whole demo set, and the SaveLab census and terrain
    poses, one pre,post pair, judged against the reference (converter fingerprints move).
  - Cost and hdr-noise: skipped (no per-pixel change).
- **As built, OP9.7a (2026-12-16).** Part (a) of the split the scope allows: the archive, BasicRenderer's preprocess and SARP on
  its API. Part (b) remains (below).
  - *The program-set archive* (`Plugins/Materials/include/Materials/ProgramSetArchive.h`, `kProgramSetArchiveVersion` 1,
    `MaterialsPrograms/program_set.bin`, magic `BRPS`): the compiled side's identity (`kHlslGeneratorVersion`,
    `kMaterialCompilerVersion`, a hash of the registered closure and extension kinds), the generation (preprocesses that wrote
    it), the provider registrations (`name@version`, recorded; since CS1 an entry also carries its bound and unbound names, which pick the registry), per program its identity, file, namespace, a material it
    was made for, the compile options' name (`content`, `plain`), the host debug flag, its **source graph** and its variant
    bits (Reyes, voxel, ray hit, debug views, forward, coverage buckets, coverage case, path trace), and when it was last seen;
    the resource union and the displacement and coverage sets (`resource_set.txt`, `displacement_set.txt`, `coverage_set.txt`
    retired: a write of the archive deletes them). Another format version is unreadable; another compiled side is rejected:
    a runtime logs it and seeds nothing from it, the next preprocess recompiles its programs from their graphs and rewrites
    it. `ProgramSourceStore` reads and writes it (`ReadArchive`, `WriteProgramEntries`, the set writers).
  - *Graph serialization* (`SlabCore/MaterialGraphSerial.h`, `kMaterialGraphSerialVersion` 1, magic `BRMG`): a
    `MaterialGraph` to bytes and back, definitions by name (node definitions, kind and extension schemas), so a read graph
    compiles to the same program (T: `ProgramRuntimeTests` "program-set archive", families included).
  - *Known usage.* A binding carries its source graph and options (`MaterialProgramBinding::sourceGraph`,
    `compileOptions`); `EnsureProgram` records each newly registered program as `MaterialsPrograms/usage/u_<identity>.bin`
    (`RecordUsage`, once per program) and logs `Material programs: program N is <file> (first bound for '<material>')`.
  - *BasicRenderer's preprocess API* (`ShaderArtifactCompilation.h`): `LowerMaterialDescriptions` (descriptions to graphs, the
    normal-decode twins) and `PreprocessMaterialPrograms` (replacing `PrecompileContentMaterialPrograms`): content graphs, the
    terrain forms, the archive's programs and the usage files (taken and deleted), compiled against the given registries (a
    known program against each until one reproduces its identity); entries unseen for `kProgramSetKeepGenerations` (4)
    preprocesses are dropped (since CS-P a generation is a preprocess of all of the host's content, §11.6). The rest is the existing derived-variant pipeline. The
    path tracer's closest hits are compiled
    once per provider resource union a launch can have (the base registry's sets with any subset of the opt-in libraries'),
    each program only where its sets all are; a launch seeds only the archived sets its registered providers name
    (`SetResourceFilter`), since a launch's union is part of every closest hit's key.
  - *The demo's preprocess* (`BasicRenderer.exe --preprocess [--preprocess-documents <dir>]`, `RunDemoPreprocess`): device
    free (no window, no renderer; DXC only), after WinMain's registrations. It replays the compile manifest, then compiles the
    program set: the `.mtlx` documents under the directory (as `material.program` compiles them), known usage and the
    terrain and proxy programs, against the base, with the splats, and with the splats and example providers. The example
    providers' prefix and the example contributor's shaders are registered in every launch (W147). `deploy_demo.ps1` copies
    the archive and runs it in the deployment; the gate's `demo-preprocess` step runs it in the runtime directory, and the
    demo step now fails any post-side compile. Scene content comes through known usage (W146).
  - *SARP* (`apps/Preprocessor/Main.cpp`) calls `LowerMaterialDescriptions` then `PreprocessMaterialPrograms`: the same output
    for SaveLab (39 programs, 0 gaps), and the archive (generation 1: 56581 content graphs).
  - *Gate:* see the §17 row.
  - *Remaining (OP9.7b):* the provider libraries' reader (owner decision); graph sources' rows left for OP11 (rows are not
    the archive's); content caches
    unchanged: the glTF scene cache (v7) and USD manifest (v13) already store the material's source (OP9.5, OP9.6), and the
    NIF payload stores the `MaterialDescription`, which Q2 (b) names as today's source, so no version or fingerprint moved;
    making it generic is SARP's lowering (OP11). The demo's preprocess does not import scenes (W146).

- **As built, OP9.7b (2026-12-16).** Part (b): provider libraries read through MaterialX by the owner's decision (MaterialX not required by `ORGMaterials`, one
  reader), the remaining exit-gate items, and OP9.7 closed.
  - *Provider libraries through MaterialX* (`Materials/ProviderLibrary.h`, "Reading"): the module reads no XML. A library is
    its document's elements (`LibraryElement`: category, attributes in order, children), which `BuildProviderLibrary`
    interprets as the subset reader's parser did (diagnostics name the document but no line: MaterialX keeps no source lines). `ORGMaterialsMtlx` reads documents
    (`materials::mtlx::ReadLibraryDocument`, `ReadLibraryDocumentString`, `ParseProviderLibrary`; not upgraded, XIncludes
    read; MaterialX drops repeated sibling names without a diagnostic, so the first definition of a name is kept). Offline, the tool `MaterialsProviderLibraries` writes the elements
    beside the document as `<library>.mtlx.bin` (magic `BRPL`, `kSerializedLibraryVersion` 1, the document's hash),
    checked in and staged with it (`terrain_providers.mtlx.bin`, `example_providers.mtlx.bin`). At run time
    `LoadProviderLibrary` reads the serialized form (a warning when the document beside it changed since), or the document
    through MaterialX where the host installed the reader (`InstallLibraryDocumentReader`; BasicRenderer with MaterialX
    does, `EnsureBrProviderLibraryReader`). The demo splats' inline library is built as elements in code. The subset reader
    is gone; `ORGMaterials` still links no MaterialX (the configure check), so the no-MaterialX demo and the Community
    Shaders fork read the serialized forms. `ProviderLibraryTests` and `MaterialFoldTests` need MaterialX now (their libraries are document text).
  - *Equivalence:* `MaterialsProviderLibrariesCheck` (registered in the root `CMakeLists.txt`) fails while a serialized form
    differs from the tool's output, and checks that `LoadProviderLibrary` gives the same library from the serialized form
    and from the document (elements equal, every provider and node field equal); `ProviderLibraryTests` "serialized form"
    adds the round trip, a stale document's warning and another version's rejection. `TerrainProviderLibraryValidate`
    had never been registered (fixed, passes).
  - *Program identity:* every module library gives the programs it gave before: the demo archive's 59 and SaveLab's 39
    identities are the same before and after (only the material a program's source graph was taken from differs: the first to register it in that run).
  - *Deployment:* `deploy_demo.ps1` now deploys the materials module's and the example modules' shader folders (a
    deployment's preprocess failed on `MaterialsShaders/` and a launch could not run) and the scenarios from the repository
    (the runtime's staged copy lagged); the gate's `demo-preprocess` reads the repository's scenarios too.
  - *Cache trees:* a cold SARP preprocess into a fresh cache root (`SARP_CACHE_ROOT` on D:, `SARP_CACHE_PACK_KEEP_LOOSE=1`; run 20261216_083225, 1763 s, 39 programs, 0 gaps, 326 shaders compiled cold) against a warm one on the same root (run 20261216_090323, 122 s, 1 compiled), by `scripts/compare_preprocess_caches.py`: 88152 files cold, 88139 warm; content differs in 9, the recipe packs (6) and finalized Object Reyes payloads (3) a warm run rewrites by design; 14 `clod/merged` files the warm run removed and `textures/processed_header_index.bin` it added (D95, no OP9.7 code); everything else identical. The program-set archive (under `shaders/`, which the script skips) compared by identity: cold 39, warm 39 and the deployed root's 39 equal, file, namespace, variants and sets equal (the source-graph material, generation and last seen normalized). BasicRenderer's caches are covered by the same tree (CLod, payload, texture and material caches the preprocessor writes through BasicRenderer) and, for the demo, by the deployment above (a fresh program-file tree from the archive, 0 compiles at launch). The cold root is left for the owner to delete (`D:\sarp_op97b_cold`, 24 GB).
  - W146 stays open (accepted by the owner), W147 open (deferred as ORG work), D90 accepted (census counts as a range);
    graph sources' rows and NIF payload generalization are OP11's.

#### OP9.8 Close-out

- **Docs:**
  - the language reference (handles, record lists, `fold`), and the layered study's §7 limitations;
  - the Terrain, Materials and example-module READMEs, and `docs/scripting.md` for new commands;
  - SARP's `docs/preprocessing.md` (the program-set archive, the cache formats);
  - Materials_Storage_Layout.md if a layout changed, and §8's table as built;
  - the handoff, with OP11's planning as its next step.
- **The full gate:** `pre-snapshot --git-head` first, then deploy, preprocess, full-build, ctest, the demo set, SaveLab
  `--sides pre,post,pre,post` on every pose (`terrain-grass` included), cost and hdr-noise, with `--keep-runs 20` or more.
- **Gate harness:** `check_kind_mix`'s brush row judged by pixel, not tile (it sat at its tile bound): the share of raster's brushed pixels that
  path tracing brushes too, replacing the tile bound `KIND_MIX_BRUSH_MIN_INSIDE` (0.75 since OP9.5b, below the 80-84%
  tile spread).
- **The OP9 close-out row** in §17, against §11's OP9 row and this section.
- **As built (2026-12-16).**
  - *Docs:* the language reference (§1.2's USD UV origin resolved; §1.5 named streams per importer; new §1.9 surface shaders
    and importers through the library, §1.10 typed extensions, §1.11 provider libraries and the program-set archive; §3.8's
    fold lowering; §4 and §5 current); the layered study (a status paragraph; §7 with LS4's and LS6's limitations);
    Materials_Storage_Layout.md (no layout changed in OP9: `kRecordLayoutVersion` 8; stale extension statements fixed);
    the Terrain, Materials and example-module READMEs; `docs/scripting.md` (the preprocess's outputs,
    `BR_DEMO_GLTF_EXTENSION_KINDS`, `BR_TERRAIN_FORM`); SARP's `docs/preprocessing.md` (the archive, the material sources per
    cache, comparing archives); §8 and §9 as built; this section's open-rows table; the handoff, with OP11's planning next.
  - *Gate harness:* the kind-mix brush row judged by pixel, bound `KIND_MIX_BRUSH_MIN_PIXELS` 0.80 from two launches per
    mode (87.1-91.2%), raster pixels counted above 0.4 of their own luminance for frame noise (W154).
  - *Deterministic archive entries:* entries take the smallest giving material's name, options and graph (`PreprocessMaterialPrograms`); two
    preprocesses from the same state write byte-identical archives (demo 64 programs, SaveLab 39); format unchanged.
  - *The full gate:* §17's OP9.8 row.


As built at OP9's close (OP9.8, 2026-12-16): what each stage fixed, and what OP9 left and why.

**In OP9:**
- OP9.1: the Fuzz cover's furnace excess (and EXTERNAL_TWO_TONE's white case), reciprocity, W67 (D46's follow-up), the
  per-kind checks of §8, extension-list merges, the fit tables callers pass down.
- OP9.2: provider resources declared in coverage hits.
- OP9.4: the terrain graph as the module's document, the RVT bake through the surface slice.
- OP9.5: the Fresnel and Frame extension dispatch, and image-based light baking those extensions; the environment's
  clamped specular, glTF sheen colour and image-based cover transmission found and fixed on the way.
- OP9.6: W93's USD half; UsdPreviewSurface in brlib; the BC6H compressor precompiled, geometric streams read as data,
  and the specular workflow's near-black path tracing for networks.
- OP9.3b: the rest of the reciprocity error (Slab's Turquin compensation).
- OP9.7: no on-demand compiles in the demo (preprocess, archive), provider libraries through MaterialX by Q1's route;
  the terrain library's validate test registered, the demo deployment fixed.
- OP9.8: the kind-mix brush row judged by pixel, and deterministic archive entries.
- Not done as planned: W67's energy-correct `Sink` (OP9.1, two attempts recorded with the row; the residual stays recorded).

**Left out, and why:**

| Rows | Why not in OP9 |
|---|---|
| W89 | Needs ORG to rebind a pass's optional resources without a graph rebuild (ORG core work). OP9.7's archive seeds the union, so a warm run does not grow it. |
| W92 | The rename waits for the next CLod cache layout bump. OP9 plans none. (Done 2026-12-22, with the page format's schema.) |
| W93 (glTF half) | Needs CLod's set list to stop treating set 0 as the texture set (a CLod change). The USD half is in OP9.6. |
| W94 | No provider needs screen or instance addressing. Its exit is the first user; OP11's per-object values (§16 item 5) are the likely one. |
| W95 | Needs an ORG extension option, and only if a second module needs it. |
| W98, W31 | Debug program variants (taps, §16 item 14) have no OP9 user. Terrain debug views keep their host hook. |
| W99 | A hit-side contributor write has no user until a contributor is traced (hair). |
| W28 | Custom surface nodes of several closures have no user: `land` is a fold, and its custom nodes are value nodes. |
| W59-W65, W68-W76, W44, W46 | Composition and its cost. Raster only by the owner's answer; W72 and W74 are answered; SARP opts nothing in (OD31). The continuation ray is later. |
| W30, W34, W42, W47, W87 | Gate harness rules. They change when a check needs them. |
| D33, D38, D42, D43, D48-D51, D53, D54, D60, D62, D65 | Launch state and flakes, fixed when they block a gate. |
| D49 | The stochastic denoiser's restart (StochasticLighting), not materials. |
| Decals as geometry | Deferred by the owner (2026-12-14). |
| W138, W139; the NIF payload's generic source | OP11's: USD displacement and BRNifly content keep the description path until the Skyrim library and SARP's lowering exist. |
| W146 | Accepted open by the owner (OP9.7b): the demo preprocess takes scene content from known usage. |
| W147 | Deferred by the owner as ORG work (prefix registration per module). |
| D83, W140 | Raster's sun is a point, path tracing's a disc: deferred by the owner to a lighting stage; W140's allowances retire with it. |
| W133, W136 | Accepted approximations (owner): the sheen split sum and the argmax glint's smooth image-based light. |
| W134 | Deferred (owner): a Frame extension's stretched reflection in image-based light. |
| D90 | Accepted (owner): SaveLab census counts are judged as a range. |
| D95 | Outside materials: a warm SARP preprocess removes 14 `clod/merged` files a cold one wrote (reported, not investigated). |
| OP9's other open workarounds (from W100, not named above) | Each has its exit in Materials_Cutover.md §7; none stops the library representing a material, they bound how (cost, an allowance, a refused case). |

**Owner questions for OP9** (asked 2026-12-15; recommendations in the last column; answered 2026-12-15, below the table and
in §13). Each one changes what gets built.

| ID | Question | Recommendation |
|---|---|---|
| Q1 | How MaterialX documents reach a renderer that does not link MaterialX (OD14): module libraries with node graphs (the `land` function), and `.mtlx` content files. (a) Graph tables: the node tables the build-time tool already writes for `brlib` (`MaterialLibraryFunctions.inc`), made a versioned file format. MaterialX-linked tools write them (the host's build for module libraries, the preprocess for content), and Materials reads them at run time. (b) Grow the module's XML subset reader into a MaterialX graph reader at run time. (c) Link MaterialXCore and MaterialXFormat into the renderer's import side, amending OD14. | (a). It keeps OD14 and gives one reader, a table loader rather than a reimplementation of MaterialX. A document's programs must compile up front anyway (no on-demand compiles), so the offline step adds no new constraint. UsdShade networks and `KHR_texture_procedurals` are walked through the node table and need none of this. The cost: a `.mtlx` file dropped into a run that was not preprocessed renders its proxy, with a diagnostic. |
| Q2 | What content caches hold (OD9). (a) As OD9 reads: the compiled side, the program hash and the instance block. (b) The material's source: a library call with its argument block (what `MaterialDescription` is today, made generic), or a graph table for document materials. Programs and identities are derived at load, and the program set is its own archive keyed by program identity and generator version (OP9.7). | (b), amending OD9. Under (a), every generator bump (three in OP8, each a 669-939 s cold preprocess) would also rewrite every content cache. Under (b), it recompiles programs only, and caches stay readable and testable as importer output. The cost is lowering at load: OP9.7 measures it at SaveLab scale, and if it is visible in load time, the program identity is cached beside the source as a hint, still validated. |
| Q3 | glTF extensions in OP9.5. (a) Today's eight, plus iridescence and anisotropy through Fresnel and Frame extensions (registration refused them until then). Refused with a diagnostic (base kept): `dispersion` and `diffuse_transmission`. Out of scope: `KHR_materials_variants`, which switches materials and is not a material feature. (b) As (a), plus `diffuse_transmission` as a new built-in closure kind (thin translucency), the first of §11's optical extensions. (c) Today's eight through the library only, with the Fresnel and Frame dispatch waiting. | (a). The extension slot was designed for exactly these (OP8 Q3's note), and their dispatch otherwise has no user. Diffuse transmission is an optical-extension kind with its own template (§11); it is better built when OP11 knows what Skyrim's foliage needs, since masked foliage is 18% of SaveLab's pixels. |
| Q4 | After LS6's measurement, the terrain form that loses. (a) Delete it: one terrain path, with the measurement recorded in §13 (LS5's comparison point kept as a number). (b) Keep both, selectable by a terrain module option. (c) Keep the loser as a test fixture only. | (a). Two terrain paths double the work for every later terrain change and gate. If the custom node wins, `fold` stays proven by OP9.3's fixtures. |

Answers (owner, 2026-12-15):

- **Q1: (c), scoped.** The Materials module may link MaterialX at run time, through the existing `ORGMaterialsMtlx` loader, so
  `.mtlx` documents load directly and no offline node-table format is built. No other module or library links MaterialX:
  CLod, Terrain, the example modules, SlabCore if it is separate, and BasicRenderer apart from what reaches MaterialX
  through Materials. This amends OD14. The module's XML subset reader for provider libraries can move onto MaterialX in OP9.7.
- **Q2: (b).** Content caches store the material's source; the program set is a separate archive keyed by program identity
  and generator version. This amends OD9.
- **Q3: (a).** Today's eight extensions plus iridescence and anisotropy. `dispersion` and `diffuse_transmission` are refused
  with a diagnostic; `KHR_materials_variants` is out of scope.
- **Q4: keep both terrain forms**, the fold-based `land` graph and the custom-node terrain. OP9.4 delivers a somewhat complex
  example of each path and records LS6's measurement without deleting either.

### 11.6 Cleanup stages (CS, 2026-12-16)

Cleanup after OP9's close-out: open workarounds closed in order, public API and formats first, so later stages change no
format. Each stage has a §17 row.

- **As built, CS1 (public API and formats).**
  - **Kind API (registered kinds with their own cover role).** `SurfaceClosure` carries its medium's `T(1)` (`transmittance`); `ClosureKindModel::MakeCover`
    takes the closure, coverage, weight and parent (`CoverSource` gone; HLSL `SlabRegisteredClosureKindMakeCover(kind,
    closure, transmittance, ...)`). Programs' coverage statistics read `MaterialsKindLeafTransmittance`, which is the
    plain leaf transmittance unless a closure kind registers a cover model (`SLAB_REGISTERED_COVER_CLOSURE_KIND_COUNT`), so
    no program's text changes where none does. `kHlslGeneratorVersion` 18 (17 skipped: a demo preprocess at 17 met program files that exist with other bytes).
  - **Displacement bound.** Derived from the slice per instance by interval arithmetic (`slab::mg::DisplacementBound`,
    `ProgramRuntime::DisplacementBound`); the binding's bound, the library's formula and the demo's `displacement_bound`
    argument are gone. A slice with no finite bound is no Reyes candidate, with a `Register` warning.
  - **Host naming.** `SetHostNames` gone: the helpers take a `HostNaming`; BasicRenderer passes
    `BrSurfaceHostNaming()`. Hair registers through `materials::RegisterContributorProgram` and includes the module's
    surface write; the OpenPBR overload and `surfaceContributor.hlsli` are deleted.
  - **Archive identity and known usage.** A program records its link (bound providers at their versions, unbound names); the
    archive entry carries it (`kProgramSetArchiveVersion` 2) and the preprocess picks the registry it matches.
    `ProgramRuntime::Register` records known usage from the source the host gives (graph, options, debug flag).
  - **Slices through calls.** An argument is live only where the callee's parameter is read; `AnalyzeSlices`
    iterates to a fixpoint; the loader's unread-`default` special case is gone.
  - **Gate harness.** The cost step does not judge a pass whose means are all below 0.005 ms.
  - **Left, with owner questions (CS1 report):** the displacement scale kind bit (putting the object and terrain scales in
    the graphs changes library graphs and the settings path; done in CS3), union-independent closest hits (path tracer state
    work; done in CS3e). Classification-neutral slot names did not fall out of host naming (done in CS3d and CS3e).
    Contributor programs recorded no usage (fixed in CS1b).

- **As built, CS1b (material rows from programs).**
  - **Rows from the graph and program.** SlabCore `MaterialRow.h`: `DeriveMaterialRowTraits(graph)` gives the
    alpha mode, sides, displacement and images of the graph a program compiles from; `CoverageRowMicromapEligible(program,
    row)` says whether a micromap bake may answer for the program's coverage row. Host-neutral; BasicRenderer packs them in
    `Material::CreateFromGraphSource` for glTF, network and document sources alike: the technique (blend: OIT; mask: alpha
    test; the graph's sides), `MATERIAL_ALPHA_TEST`, `MATERIAL_DOUBLE_SIDED`, the streaming set (`ForEachReferencedTexture`
    visits the source's textures for every kind). No fixed slots and no description coverage: until the program binds its
    coverage row the row tests nothing and has micromap identity 0; `ContentMaterialCoverage` gives a graph source its
    program's row only. `GltfRowDescription` is deleted; BasicRenderer's sides rule (a base colour texture with alpha) is
    applied to the glTF source before the graph is built, so program and row follow it. A graph-sourced material's
    `ToCacheDescription` is the importer's description as given (the USD manifest's), or the name alone for glTF. The row
    derivation is the one a lowered description will take (OP11, W139): there is no second row builder for graphs.
  - **Left to descriptions (until CS3).** A network's or document's gprim sides, proxy arguments and record flags still come from
    the importer's description (`MaterialGraphSource::row`). NIF and BRNifly content keep the description path (W139).
  - **Contributor usage.** `ContributorOptions::usageOptions`/`usageName`: `RegisterContributorProgram` records the
    program's graph through `ProgramSourceStore::MakeUsage`, the entry `ProgramRuntime::Register` records. The preprocess
    compiles every recorded bundle that included a known program's old file again with its new file and namespace
    (`PSOManager::PrecompileRecordedShaderBundlesRenamingDefines`), the contributor pass's case after a generator change.
  - **Formats.** None changed: the row is BasicRenderer's (`PerMaterialCB` unchanged), the archive and usage files keep their
    versions (`kProgramSetArchiveVersion` 2), the generator stays 18. `Material.cpp` is a converter source, so its import
    fingerprint moved: NIF payloads and USD manifests are rebuilt once.

- **As built, CS2 (import correctness).**
  - **Extension energy.** A typed Slab closure (one with Fresnel or Frame extensions) is lit as two lobes: the single
    scattering of the closure's own parameters times the extensions' factor, plus the Kulla-Conty lobe and the diffuse
    complement of the baked closure (each kind's `Bake`: the thin film's averaged F0, the anisotropy's RMS alpha). HLSL
    `SlabEvaluateSpecularSingle` / `SlabEvaluateSpecularMultiple`, `SlabClosureSlabEvaluateExtended`,
    `MaterialsLightingClosureExtended` (typed builds only, `MATERIALS_LIGHTING_TYPED_EXTENSIONS`: SARP, registering no such
    kind, compiles the same shaders); lobe choice and pdfs read the baked closure (`MaterialsSamplingClosure`). SlabCore's
    `SlabSurface` does the same (`BakedClosure`). Sampling stays isotropic (W157).
  - **glTF texture transforms.** `TextureSlot::transform`; `BuildGltfMaterial` emits one affine per distinct
    transform among the present slots and reads each slot under its own; the anisotropy angle subtracts its texture's
    rotation. `kGltfMaterialVersion` 4, `kSceneCacheMaterialVersion` 8. The proxy row keeps the first group (W158).
  - **USD.** `UsdTransform2d` acts on st without flips (the earlier premise that a network's texcoord sees the importer's
    (s, 1 - t) was wrong).
    `sourceColorSpace` by UsdPreviewSurface's rule from the image header (`src/Assets/Import/ImageHeader.cpp`), in networks
    and the description path alike, stored per binding (`TextureAndConstant::sourceColorSpace`) so a cached load decodes as
    a fresh one (the importer and the cached assembly built different programs); `kManifestVersion` 14, then 15. Two holes the demo set found: the manifest is keyed in lower case
    with backslashes (`CanonicalSourceIdentifier`), so `demo-preprocess`'s `MakeAssetKey` import and the demo's path name one
    manifest, and `Material::ToCacheDescription` and the headless extractor (`ExtractMaterialDescription`) store the colour space too; version 15 stores the
    source's write time so an edited source imports again; the manifest path carries the `BR_TEST_REYES_ANY_HEIGHT` identity suffix as the CLod identities do. The fixture generator authors colour textures `sRGB`. A two-channel unsigned normal map gets its blue reconstructed in networks. A
    `sourceAsset` document's `geompropvalue` reads are streams (`MaterialRowTraits::streams`, `MaterialDocumentStreams`).
    `standard_surface` maps in networks with both versions' defaults (`kStandardSurfaceInputs`, `_100`).
  - **Libraries.** `ReadLibraryDocument(String)` refuses a name repeated among siblings before MaterialX reads it.
  - **Coverage.** A description's coverage row reads on its base colour (else opacity) texture's UV set.
  - **Demo preprocess.** `--preprocess-documents` also imports the directory's USD files
    (`USDLoader::PreprocessImportUsdFile`, as CLodCacheTool does), writing their manifests.
  - **Not done (done in CS3)** (a network's sides, proxy arguments and record flags from the graph). It needs the proxy evaluated
    from the program's surface and a manifest field for the sides. The next CS stage takes it; no image depends on it today (no shading reads the
    record flags; the sides are the gprim's either way).
  - **Image light of a Fresnel extension.** `MaterialsLightingImageAlbedo` (`surfaceLighting.hlsli`), read by
    `FormSurfaceClosureIBL`: the closure's own single-scattering albedo times the extension's factor at the mirror direction,
    the compensation lobe and diffuse from the baked closure, the same split direct light evaluates since CS2's extension energy change. A Frame extension stays
    baked (W134).
  - **The compile manifest (16 shaders compiled on first use after the demo recompile).** A closest hit's line also holds the library whose slots it shares and its roots, so the
    replay compiles the key a launch asks for. `demo-preprocess` also builds the programs of the scenarios' glTF files.
  - **Formats.** Generator 18 and archive version 2 unchanged; USD manifest 15, scene cache materials 8, glTF arguments 4.
    New converter sources `ImageHeader.cpp/.h` are in the import fingerprint list.

- **As built, CS-P (cheap SARP preprocesses).**
  - **Shaders only.** `SARPPreprocessor --shaders-only` (`SARP_PREPROCESS_SHADERS_ONLY=1` for the `.cmd`, `--preprocess-mode
    shaders` for the gate) compiles the recorded bundles, the static import requests the last full run recorded and the
    archive's programs, and builds nothing else. It refuses (exit code 3) when the load order, mod folders, asset
    configuration, NIF converter or content lowering differ from that run's, or there is no such record
    (`preprocess\shader_basis.json`), or the archive is missing. SARP's `docs/preprocessing.md`, "Shaders only".
  - **Two import fingerprints.** `kNifConverterFingerprint` and `kUsdConverterFingerprint`; the conversion of a USD
    stage, which BRNifly's output goes through, is in both. The UsdShade reading moved from `USDMaterialConversion.cpp` to
    `USDMaterialShaders.cpp` and the import by path from `USDLoader.cpp` to `USDFileImport.cpp`, both USD only.
  - **Merged regions.** The preprocess keeps a merged region whose builder inputs hash the same, so a run that changed
    nothing takes 21 s instead of 94 s and leaves the cache pack's step 1.4 s.
  - **Archive ageing.** `MaterialProgramPreprocess::completeContent`, `ProgramSetEntryExpired`,
    `kProgramSetKeepUsageDays`; archive version 3 (version 2 read).
  - **Left.** After a wide shader edit the time is shader compiles in two stages run one after the other (recorded bundles
    115-129 s, programs 88-125 s), each ending on a few long ones with most cores idle. Running them together needs the
    replay's rewrite of the compile manifest to keep the lines the program stage adds meanwhile.
- **As built, CS3 (capability gaps, first half).**
  - **Displacement scale.** Option (a): a displacement slice returns the final offset. The object and terrain scales
    are host values the description graphs and `terrain_material.mtlx` read (`br.displacement_scale`,
    `terrain.displacement_scale`), per frame in the shaders; the entry's scale kind, `MaterialDisplacementScale` and
    `SetDisplacementBound` are gone. `ProgramRuntime::SetHostValueRanges` gives the derived bound each value's range and
    recomputes live bounds when one changes. A document or script that reads neither value displaces by what it says.
  - **`displacementshader`.** The MaterialX loader maps a `surfacematerial`'s displacement shader (float and vector3), which
    it ignored. A vector displacement's normal component displaces (it displaced by its x, a tangent component).
  - **Library functions as nodes.** SlabCore's function table holds MaterialX's stdlib definitions implemented by node
    graphs beside brlib's, with signatures (`FindLibraryFunction`, `ResolveLibraryFunction`). Procedural graphs and USD
    networks call them, and procedurals read images (a glTF texture index with a `colorspace`). `VisitProceduralFiles` is
    the one place that says which files a graph reads and in which colour space.
  - **Values are arguments.** `BuildProceduralOutput` hands a graph's values to a sink; `br_gltf_material` (version 5)
    makes them parameters, so graphs that differ in values share a program.
  - **Evaluated proxies.** `EvaluateProxyArguments` evaluates any graph's surface to `br_openpbr_surface`
    arguments; networks, documents and procedural slots take their proxy from it, and the record flags follow it.
    `MaterialGraphSource::twoSided` holds the mesh's sides. A row's images follow a file through function calls to the image
    that reads it, so a document's `tiledimage` loads in its own colour space.
  - **One source for glTF's base inputs.** brlib `br_gltf_base_inputs`.
  - **Builds without MaterialX.** `ProviderLibraryTests` and `MaterialFoldTests` run in every build; library
    diagnostics name the element by its path.
  - **Formats.** glTF arguments 5, scene cache materials 9, USD manifest 16. Generator unchanged (18).
  - **Left for CS3b:** W94, more texture handle types (no provider or material uses either yet), coverage's vertex
    streams, W16, union-independent closest hits, classification-neutral slot names. W14
    stays deferred: no importer emits class 2 content, so a content bake has nothing to run on.
- **As built, CS3b (defects first, then coverage's vertex streams).**
  - **Defects.** The upscaling pass resolves its textures through its declaration (`UpscalingTexture`, public
    `UpscalingTypes.h`). `coverage-program-avboit`'s record-offset failure is not the renderer's: the record offset is undefined at simple pixels; the gate judges it only at
    written complex pixels. The gate's savelab step no longer crashes after a launch timeout (its pre/post line compares the
    launches that finished). The flaky glTF sheen check placed as a lighting nondeterminism (not a material one); D121 opened
    (base).
  - **Coverage reads the vertex streams.** CLod's raster sample has `CLOD_RASTER_SAMPLE_COLOR` (the colour stream as the
    shading fetch decodes it) and `CLOD_RASTER_SAMPLE_NORMAL` (the skinned, interpolated vertex normal, turned toward the
    rasterized side: `SV_IsFrontFace`, the software rasterizer's winding, a ray's hit face with the cluster's rewinding), filled
    by the mesh shader, the software rasterizer and the ray hits. BasicRenderer asks for them when a coverage slice reads colour,
    a normal or a tangent frame (`BrCoverageRasterSampleRequirements`); the raster host offers `COLOR0` and the cotangent frame
    the shading builds, so normal maps apply in coverage. The ray dispatch's requirements are all eight bits (0xFF). Fixture:
    `vertex_stream_coverage.mtlx` on `streams_card.glb`, gate scenarios `coverage-streams` and `coverage-streams-sw`.
  - **Design calls for CS3c (owner, 2026-12-17).** Texture handles (a): brlib handle types `brtexture2darray`, `brtexture3d`,
    `brtexturecube` with brlib sample nodes and record fields of those types; `filename` stays the 2D handle. Slot names (a):
    classification-neutral slot names that each pass maps to its own classification's export, renamed once. Union-independent closest hits go to CS3c
    with them; W94 waits for the first provider that needs a screen or instance addressing. W16 left (see §17's CS3b row).
  - **As built, CS3c-2.** The flaky sheen check, option (a): `capture.hdr` target `hdr_pre_upscale` (readback anchor `before:UpscalingPass`); the
    gate judges raster against path traced on it and everything within a mode on the upscaled `hdr.bin`; openpbr's USD
    allowance re-derived on it (0.06). The gate's `--keep-run WHY` writes a `KEEP` file that pruning and `clean` skip.
    Texture handles (a): brlib `brtexture2darray`, `brtexture3d`, `brtexturecube`, `br_list_get_<type>` for each, and
    `br_image2darray`, `br_image3d`, `br_imagecube`, sampled by the module (`materialTextureDims.hlsli`) from data handles
    only; fixture `texture_handles.mtlx`. Slot names not started (proposal in the stage report).
  - **As built, CS3d.** The pre-upscale image averaged: `capture.hdr` takes `average` (with `frames` N, one RGBA32F file per target, the
    mean, converted and summed off the render thread), and the scenarios write `hdr_pre_upscale.bin` as the mean of 16
    deterministic frames ending at the capture frame (`MATERIALS_PRE_UPSCALE_FRAMES`). The cross checks' noise terms fell from
    0.006 to 0.001; bounds re-derived (sheen 0.175-0.180, was 0.28-0.30; iridescence 0.072-0.076, was 0.19; anisotropy's
    allowance 0.037 to 0.07 for W134's gap, now visible, bound 0.155-0.159, was 0.27-0.30); six launches of each pair, no
    cross check failed. The openpbr gold metal (11% brighter in raster) is not wrong; the base row lacks the floor's bounce in raster (W140), so
    its allowance stays 0.06, re-derived. The gate's `NO_PRE` list is empty. Slot names (a): the module's shaders read
    `Materials::Slot::<plane>`; every evaluation pass declares its own classification's export (`Options::classification`)
    and maps it to the slot (`NameUse`); no compatibility alias. The gate: a pre-upscale pass that judges nothing
    fails; W165 (`kind-mix` raster steps judged before the upscaler, its brush pixels as 3 x 3 means). Union-independent
    closest hits not done (proposal in the stage report).
  - **As built, CS3e.** `Failed to set DLSS constants` fixed at its cause: Streamline's result 27 is `eErrorDuplicatedConstants`; the frame index was the
    upscaling pass's run count, which a graph replacing the post epoch (the `frame placement` rebuild that follows every
    configuration change) restarted at 1 on the same viewport. The index now counts the viewport's evaluations
    (`Feature::streamlineFrameIndex`). Evaluation buffers get the same treatment as surface planes: shaders read `Materials::Slot::Evaluation::<leaf>`
    (`evaluation::SlotName`), and each pass maps its classification's export with `NameUse`. Union-independent closest hits by the owner's option A:
    the path tracer's library names every registered provider interface the registry names, not the union, so binding a program
    mid-run changes no closest hit's key. Rejected B: a per-hit-group table read through a buffer and a 64-way root-constant switch, with
    per-hit cost and a new `ShaderLibraryInfo` field. Slot budget: 35 own names plus the provider resources; the demo with the
    example providers uses 64 of 64. New casters' missing sun shadows after a scene change read, not fixed: the two-frame moved and settled window is the likely gap
    (fixed in CS4). The upscaler's ahead allocation was found failing with `eErrorInvalidParameter` in a fifth of preparations (fixed in CS5).
    W16 not done (proposal in the stage report).
  - **As built, CS4.** Missing sun shadows after a scene change fixed at their cause: the moved-caster window was keyed on the host's ECS marks, while the GPU
    reads the instance transforms of the frame's published object buffers, which trail the scene sync by about two frames even
    idle; at the move and settled frames the invalidation and the culling saw the old transform, so the stage's static pages
    kept no shadow. `BrCLodInstanceChanges` (one per renderer now) reports a change moved until the frame's published instance
    transform version holds the object's last write, then settled (`BeginFrame`, `PublishedObjectBufferState`); CLod's contract
    says "changed" is as the frame's GPU work sees it, CLod's code unchanged. Proved by a deterministic repro (a 40-frame wait
    before the first row) that failed before and passes, and the full default demo set twice. Workarounds closed: CLod's pick
    record no longer names host words, the codegen test runs at SM 6.6 through a descriptor heap, and the preprocess compiles
    the land form's RVT bake variant. `ReadbackCaptureService` warns on an after-graph answer slower than 500 ms.
  - **As built, CS5.** The upscaler's ahead allocation (`slAllocateResources` on the preparation worker) failed for the first
    DLSS and the first Ray Reconstruction preparation of every launch with `eErrorInvalidParameter`: Streamline 2.14.16 keeps
    a viewport's constants in three frame slots, and the allocation looks its constants up in frame 0's slot, which is empty
    before a plugin's first evaluation (an empty slot leaves the plugin's constants pointer null, the lookup fails silently).
    `PrepareFeature` now sets the stand-in constants on three frame tokens, so every slot holds them, and names the options,
    tags and constants results in a failure, logged as a warning. Single-frame `capture.hdr` stalled the render thread about
    0.6 s per step, and every readback answered after it waited as long: the readback service copied each completed plane
    out of its mapped buffer on the render thread (`FrameReadbackCaptures::ProcessCompleted`), and the demo's capture
    callbacks converted and wrote files there, under the job's lock, which the render thread takes every frame (`Pump`).
    Readbacks of 4 MB or more are now copied on a worker and answered once copied (`m_copying`); the callbacks convert and
    write on their own threads, outside the job's lock (a target's last frame stays outstanding until its file is written).
    D128 attempted and reverted: the setup pass's clipmap history moved to a `vsm::SetupHistory` held by the persistent
    `DirectionalAtlas` (a rebuilt graph continues the page cache unless the atlas was made again or the frame does not follow
    the last one set up; the per-build forced reset removed). Every other check passed, the moved-caster steps included, but
    `record-list-coverage` lost most of the card's sun shadow, reproducibly; the lead is the graph placing the atlas's
    unmaterialized pages anew at a `frame placement` rebuild (Cutover D128). Terrain: the per-layer body as one function with
    the context passed as scalars cost the same +12% (census) and +18% (terrain) as the struct form; reverted (W119). Every
    fixed and closed D/W/C row left the docs; code comments and gate messages that cited them state their reason inline or
    drop the citation.

### 11.7 OP10 stages: optical features (planned 2026-12-17)

**Scope.** The owner reordered the plan on 2026-12-17: before Skyrim content, the optical features. That means anisotropy,
haze, thin scattering and subsurface, plus any other useful material property the library does not support yet. Skyrim
content was OP10 and is now **OP11**; it follows this phase's close-out, and its planning (handoff §8) is unchanged. The
standing rules of §11.5 hold: no on-demand compiles, modules independent, no versioned names, library capability over SARP
polish, scoped gates per stage and the full gate once at the close-out. The owner added a design input for subsurface on
2026-12-17: Zhang and d'Eon's SIGGRAPH 2025 Advances talk (below) where hardware ray tracing is available, and a
screen-space path for when it is not.

Paths in this section are relative to the BasicRenderer repository. `M/` is `Plugins/Materials/`, `S/` is
`BasicRenderer/shaders/`.

**Consumers.** All six consumers evaluate one normal form through `MaterialsLightingEvaluate`
(`M/shaders/include/surfaceLighting.hlsli:1086`). Every feature below is judged against each of them:
- **deferred**: `S/deferred.hlsl:200`, `S/Include/slab/formSurface.hlsli:212-222`; 3 closures in the general class;
- **stochastic**: `S/host/stochastic/stochastic_surface.hlsli:129`, with a 4-closure wide class; its guide reads closures
  without extensions, `formSurface.hlsli:352`;
- **forward/AVBOIT**: `S/Include/materials/clodHostShade.hlsli:18-22`; throughput Q = (1-C)+C·T,
  `M/shaders/include/surfaceForm.hlsli:347`;
- **path tracer**: `S/Include/pathTracingBsdf.hlsli:97` evaluates, `:122` samples;
- **inline-ray hits**: `S/Reflections/rayTracedReflectionProgramShade.hlsl:64-68`;
- **image-based light (IBL)**: a split sum per closure on extension-baked closures, `formSurface.hlsli:277-312`.

Hardware ray tracing is gated by `DeviceManager::GetCLodRayTracingSupported()`. Deferred without it shadows through VSMs
(`BasicRenderer/src/Lighting/Shading/RenderPasses/DeferredShadingPass.h:77-78`, `:252-254`).

#### What exists (2026-12-17, after CS5)

Key: **S** supported, **A** approximated, **M** missing. Columns: deferred (D), stochastic (St), forward/AVBOIT (F), path
tracer (PT), inline-ray hits (H), image-based light (IBL).

| Feature | D | St | F | PT | H | IBL | Evidence and notes |
|---|---|---|---|---|---|---|---|
| Anisotropy (Frame extension `ANISOTROPY`, id 27) | S | A | S | A | S | A | `M/SlabCore/include/SlabCore/SlabKindIds.h:34`; model `M/shaders/include/slabExtensionAnisotropy.hlsli:4-10`. It turns the single-scattering lobe only; multiple scattering and diffuse use the isotropic bake (`surfaceLighting.hlsli:893-910`). St: the guide ignores it. PT: sampled isotropically at the RMS alpha (`M/shaders/include/surfaceSampling.hlsli:31-43`, W157). IBL: the bake's RMS roughness with an unstretched `reflect` (`surfaceLighting.hlsli:831-836`, `formSurface.hlsli:268`, W134). Opt-in: only the demo registers it, so SARP loads the base with a warning (W128). Not reachable from `br_slab` (`MaterialLibrary.h:342-351`); OpenPBR `specular_roughness_anisotropy`, `coat_roughness_anisotropy`, standard_surface `specular_anisotropy`/`_rotation` and `coat_anisotropy` are not mapped (`M/SlabCore/src/MaterialSurfaceShaders.cpp:35-70`). |
| Thin film / iridescence (Fresnel extension `THIN_FILM`, id 26) | S | S | S | A | S | A | Belcour-Barla, `M/shaders/include/slabExtensionThinFilm.hlsli:4-11`. PT: lobe choice from the baked closure; the film's factor is taken at l·h with the closure's F0 (W157). IBL: the factor at the mirror direction (`surfaceLighting.hlsli:913-919`). Slab kind only. Opt-in as anisotropy (W128). glTF maps it (`GlTFLoader.cpp:1403-1425`); OpenPBR and standard_surface `thin_film_*` are not mapped. |
| Haze (second specular lobe) | M | M | M | M | M | M | One GGX lobe per closure (`M/shaders/include/slabClosureSlab.hlsli:4-8`); listed as future work (`M/libraries/brlib/README.md:136`). Only a graph `Mix` of two slabs approximates it. No import model in the repository carries haze: OpenPBR 1.1.2 (`ThirdParty/MaterialX/libraries/bxdf/open_pbr_surface.mtlx:6`), standard_surface, UsdPreviewSurface and the ratified KHR extensions have no haze input. It is a `brlib`-native feature. OpenPBR lists hazy specular as planned (`specular_haze`, `specular_haze_spread`; "References" below). |
| F82 edge tint (metal `specular_color`) | A | A | A | A | A | A | Schlick F0 with F90 from F0 (`SlabF90FromF0`); OpenPBR's metal `specular_color` is dropped silently: "the F82 tint has no Schlick equivalent" (`M/libraries/brlib/brlib_ng.mtlx:1126-1128`, `:1163-1166`). MaterialX `generalized_schlick_bsdf` (`color82`) has no mapping. |
| Coat effects on the base | A | A | A | A | A | A | Darkening (`slabCoverDielectric.hlsli:8-11`, `:59-61`) and tint (`:51`) are supported. Approximated: the coat IOR sets the path length and interreflection only (`:31-33`, `:50`, `:57`). Missing: the base's F0 against the coat's IOR, roughening of the base by a rough coat, refracted directions under the coat (the chain uses the outside l and v, `slabSurface.hlsli:315-335`). standard_surface `coat_affect_color`, `coat_affect_roughness` are not mapped; its `coat_darkening` is fixed at 1 (`brlib_ng.mtlx:1324`). Coat thickness is fixed at 1 mm (OpenPBR) or 0.1 mm (UsdPreviewSurface). |
| Sheen / fuzz | S | S | S | S | S | A | Fuzz closure and cover kinds (`slabClosureFuzz.hlsli`, `slabCoverFuzz.hlsli:12`). IBL: 8 filtered taps, W133's allowance. |
| Glints (Distribution extension, id 0) | S | S | S | A | S | M | PT samples the smooth lobe (`surfaceLighting.hlsli:854`). IBL keeps the smooth lobe (`:834`, W136). |
| Emission | S | S | S | S | S | — | Attenuated by covers (`slabSurface.hlsli:126-131`). |
| Opacity / coverage | S | S | S | A | S | — | `AlphaMode` Opaque, Mask, Blend (`M/SlabCore/include/SlabCore/SlabGraph.h:150-160`). Blend shades in the forward bucket only (`clodHostShade.hlsli:18`, `:26-27`). PT: any-hit is an alpha test. No partial or stochastic transmission for Blend was found; OP10.4 confirms this first. |
| Specular transmission, refraction | M | M | A | M | M | M | No lobe below the surface: evaluation returns 0 for l.z ≤ 0 or v.z ≤ 0 (`surfaceLighting.hlsli:749`, `:902`, `:990`; `slabSurface.hlsli:442`, `:719`). PT: "every closure reflects", below-horizon samples rejected (`pathTracingBsdf.hlsli:12-20`); a path never continues through a surface. F: a medium slab's T composites straight through, unbent (`Plugins/Transparency/shaders/include/oitFragment.hlsli:29-30`). glTF transmission and volume are recorded and render opaque (`GlTFLoader.cpp:1476-1493`); OpenPBR and standard_surface `transmission_*` are not mapped. |
| Volume absorption | A | A | A | A | A | A | Only inside a Layer: the medium's T(1)^(1/mu) (`slabCoverDielectric.hlsli:39-51`). No participating interior. |
| Dispersion | M | M | M | M | M | M | Refused by OP9 Q3 (`GlTFLoader.cpp:1496-1502`). The path tracer samples a wavelength for the lens only (`S/PathTracing/pathTrace.lib.hlsl:188`). |
| Thin-walled; diffuse transmission (translucency) | M | M | M | M | M | M | `geometry_thin_walled` is accepted and unused (`M/SlabCore/src/MaterialLibraryFunctions.inc:8076`); glTF `thinWalled` recorded only (`MaterialLibrary.h:273-274`). `KHR_materials_diffuse_transmission` refused (OP9 Q3). No translucency code in any lighting path. |
| Thin scattering medium | M | M | M | M | M | M | A cover's medium absorbs only (above); it does not scatter. |
| Subsurface | M | M | M | M | M | M | `subsurface_weight` accepted and dropped (`MaterialLibraryFunctions.inc:8056`); OpenPBR and standard_surface `subsurface_*` not mapped. |
| Retroreflection | M | M | M | M | M | M | None. The slab plan's D7 lists Chan's retroreflective diffuse as an option. No surface shader in scope exposes it, but MaterialX's pbrlib BSDF nodes have a `retroreflective` boolean (`dielectric_bsdf`, `conductor_bsdf`, `generalized_schlick_bsdf`: `ThirdParty/MaterialX/libraries/pbrlib/pbrlib_defs.mtlx:67`, `:86`, `:106`), which the library does not lower, and OpenPBR lists retroreflection as planned (owner Q11). |

**Importers today.** One mapping (`BuildSurfaceShader`, `MaterialSurfaceShaders.cpp:305`) serves OpenPBR, standard_surface,
gltf_pbr and UsdPreviewSurface. They handle an input the mapping does not read in three ways:
- **`.mtlx` documents** ignore it with a note (`M/src/mtlx/MaterialsMtlxLoader.cpp:1157-1167`).
- **USD networks** refuse the whole network for it (`M/SlabCore/src/MaterialProcedurals.cpp:402-405`). The material falls
  back to the description path, which records OpenPBR `subsurface_*`, `transmission_*`, `thin_film_*` and the anisotropies
  and then drops them without a diagnostic (D131).
- **glTF** warns per material.

UsdPreviewSurface has no optical feature this phase adds. Its gaps are workflow inputs (`specularColor` in the metallic
workflow) and are out of scope.

**Storage and contract facts the stages rely on.**
- **Closure kinds** have two lobes, `SLAB_LOBE_SPECULAR` and `SLAB_LOBE_DIFFUSE` (`slabSurface.hlsli:42-43`). The response
  is {diffuse, specular} (`:102-106`), and the sampler draws from 2 lobes per closure (`surfaceSampling.hlsli:23`).
- **Payloads** are three `float4` per closure, cover and extension. Slab's are full but for p2.w
  (`slabClosureSlab.hlsli:8`).
- **Extension interfaces** are three: Distribution, Fresnel and Frame (`SlabKindIds.h:27`). Each gives a factor and a bake,
  not a sampler (`M/shaders/include/slabKinds.hlsli:68-112`).
- **Storage** is record layout 8 (`M/SlabCore/include/SlabCore/SlabRecord.h:33`; header `surfaceHeader.hlsli:8-23`, flag
  bits 12-23 used, 24-30 free). An extension table holds up to 2 extensions per closure at 16 or 32 B.
- **Capacity:** 4 closures in storage (`surfaceRecord.hlsli:23-24`).
- **Kind ids:** built-in 0-15, registered 16-31.
- **`SlabDesc`** has no transmission, thin-walled, subsurface or interior field (`SlabGraph.h:98-125`).

#### The per-feature template, and what the template claim gets wrong

Slab plan Phase 6 (Slab_Implementation_Plan.md, "Phase 6") delivers each feature as its own work item with:
- a source fixture;
- a CPU or offline reference (openpbr-bsdf where it applies);
- direct, IBL and PT behaviour;
- a sampling method and PDF;
- storage bits and tier placement;
- a low-tier approximation;
- incremental bytes, shader time and fallback behaviour.

Its gate: energy and sampling verified across the parameter range; an animated reference scene inspected at two quality
tiers; costs published. Features advance independently. OP10 keeps the template, and adds a row per consumer (the six
above) and the importer mappings (glTF, OpenPBR, standard_surface, USD).

§11 used to say that the optical extensions "no longer need storage or compiler work of their own". Checked against the
code, that holds for some features and not others:
- **Holds:**
  - **Anisotropy and the thin film.** They exist as Frame and Fresnel extensions. What is left is a sampler and a
    stretched IBL lookup, both methods on the existing interfaces.
  - **F82.** A Fresnel extension (factor and bake) carries it.
  - **The thin scattering medium.** It is a cover kind with a scattering albedo in its payload.
  - **Haze.** It can be a `brlib` function over two slabs with no storage at all.
- **Wrong for transmission, thin-walled translucency and subsurface:**
  - The closure contract has no lobe below the surface (above). A transmission lobe changes `ISlabClosureKind`
    (`Evaluate`, `Sample`, `Pdf` and `Albedo` over the sphere), the response struct, the sampler's lobe count, the
    stochastic guide and the furnace tests.
  - An interior (absorption, scattering, mean free path, phase anisotropy, thin-walled) needs a place in the normal form,
    `SlabDesc`, the compiler's slices and the fit. The fit must never merge an interior away or blend two interiors by
    parameter without a rule. It also needs a record in storage: Slab's payload has one free float.
  - The path tracer must continue through surfaces and track an interior. That is renderer machinery, not a kind.
  - Subsurface needs neighbourhood transport that no per-pixel kind can express: traced probes (hardware ray tracing) or
    a screen-space diffusion pass. Deferred and stochastic must therefore keep the diffuse irradiance of subsurface pixels
    apart from the rest of the lighting.
  - Dispersion needs wavelength sampling in the path tracer beyond the lens.
- **Partly wrong for haze as a kind.** If haze is built as a Slab feature rather than a library function, it needs one
  `float4` more than Slab's payload has, and IBL needs a second prefiltered lookup per closure.

#### Subsurface: the design

**The reference talk.** Zhang and d'Eon, "Real-Time Subsurface Scattering via Hybrid ReSTIR-Path-Tracing and Diffusion",
SIGGRAPH 2025 Advances in Real-Time Rendering (NVIDIA Omniverse RTX; open-source implementation in the RTX Character
Rendering SDK, github.com/NVIDIA-RTX/RTXCR). Slide numbers are the deck's.

- **Ground truth** is a volumetric random walk inside a homogeneous interior bounded by the mesh. A transmission BSDF
  applies at entry and exit, with a Henyey-Greenstein phase function (slides 18-22).
- **Parameters** (slides 27-29): artist colour, mean free path (per channel), a uniform scale and anisotropy g. They map to
  σ_s and σ_t through Kulla and Conty 2017's colour-to-single-scattering-albedo fit, divided by the mean free path. There is
  no interior emission.
- **The method** (slides 44-46) traces zero and single scattering, which carry most of the look where curvature is
  comparable to the mean free path. Diffusion supplies the higher orders.
  - The boundary term is analytic.
  - Single scattering samples a distance in (0, d) after one ray finds the exit distance d. It samples HG for a new
    direction, casts a second ray to the exit, applies the exit transmission BSDF and takes a light sample (slides 52-68).
  - Multiple scattering uses a **multiple-scattering-only Burley profile**: Burley's profile minus its single-scattering
    term, the first term of a Taylor series in the single-scattering albedo, fitted by Monte Carlo for a diffuse-transmission
    interface at IOR 1.4 (slides 71-77). Burley's full profile added to traced single scattering double-counts and
    oversaturates (slide 71). The profile is sampled by radius, with a probe ray onto the geometry and a light sample there
    (slide 83).
- **ReSTIR on the refraction direction** (slides 92-98) has M = 1 and the boundary term as the target function, so the
  reservoir weight is the estimate and no extra ray is needed. Temporal reuse runs through the reservoir; spatial reuse is a
  3x3 screen neighbourhood. The constant overhead is one ray.
- **Irradiance at the exit points** reuses the renderer's own light sampling: LTC plus a ratio shadow estimator, or
  sampled many-light lighting. A back-face screen-space irradiance cache is optional (slides 89-90, 99).
- **Denoising.** Demodulate by the single-scattering albedo, then denoise. This is not needed with DLSS-RR (slide 103).
  Channel selection for an RGB σ_t uses a CDF, or hero wavelengths (slide 104).
- **Cost:** 2.38 ms for the whole path-tracing kernel at 1080p DLAA on an RTX 5090 (13.7M triangles, 7M groom). That is 4
  rays per SSS vertex, 2 of them shadow rays (slides 81-84).
- **Limits:** it still inherits diffusion's colour error under layered interfaces (a reflection lobe makes the diffuse
  transmission weight depend on direction). It also misses some high-order energy for medium-density materials (slides
  86-87).
- **Screen-space diffusion.** The talk shows Burley's profile in screen space ([Golubev 2018]) degrading with scale and
  failing on thin geometry and curvature (slides 36-42). That is the fallback's known error, not a reason to omit it.

**One parameter set, one record.**
- **Parameters.** Subsurface follows OpenPBR: `subsurface_weight`, `subsurface_color`, `subsurface_radius` × `_radius_scale`
  (mean free path per channel, metres) and `subsurface_scatter_anisotropy`.
- **Conversion.** The conversion to σ_a, σ_s and g runs once, in the CPU twin and HLSL, and every technique reads the
  converted values. It is OpenPBR's own (Portsmouth, Kutz and Hill 2025, §3.1.2: van de Hulst's albedo formula inverted,
  the fit for a diffuse-transmission boundary at IOR 1.4, and the similarity relation α = α*/(1-g(1-α*)) for anisotropy),
  since the parameters are OpenPBR's and other OpenPBR renderers then agree with ours; the talk's Kulla and Conty fit is the
  cross-check, and the difference between the two is recorded in OP10.6.
- **Storage.** These live in a new **interior extension**: the fourth extension interface, a 32 B record in the existing
  extension table. It is shared with transmission and thin-walled (OP10.4), not a payload field.
- **Albedo convention.** The multiple-scattering albedo A (the colour) is what the **local fallback** shades as diffuse.
  Every technique below conserves A when its spread is ignored, so the consumers agree in average energy and differ only in
  where the light lands.
- **Classification.** A header flag (one of bits 24-30) marks subsurface pixels, so tile classification and the subsurface
  passes touch only those pixels.

**Per consumer.**

| Consumer | With hardware ray tracing | Without it |
|---|---|---|
| Path tracer | The talk's hybrid in the path: at a sampled transmission event, the boundary and single scattering are traced, and the multiple-scattering-only profile is sampled by probe ray. Hit shading at the exit points needs only the geometric normal and the interior, because the exit is diffuse transmission as in the talk. A **reference mode** replaces it with the full random walk, accumulated offline; it judges every other technique. | Not applicable. |
| Deferred | A subsurface pass over flagged pixels, after lighting: the same hybrid estimator as the path tracer, from the visibility buffer's point, against the TLAS. Light samples come from the renderer's sampling (VSM-shadowed analytic lights in deferred). Then ReSTIR as in the talk, and the existing denoiser or DLSS-RR. | **Screen-space diffusion**: lighting writes the diffuse irradiance of flagged pixels to its own target; a pass convolves it with Burley's **full** profile (no traced single scattering to subtract), by importance-sampled disc taps (Golubev 2018), depth-aware. Back-lit transmission through thin parts estimates thickness from the shadow map's depth (the VSM). |
| Stochastic | As deferred with hardware ray tracing. The exit-point light samples reuse the stochastic light selection and its reservoirs, which is what the talk recommends. | Stochastic lighting shadows by ray tracing (`ShadowingMode::StochasticRayTraced`, `DeferredShadingPass.h:253`), so this case does not arise. |
| Forward/AVBOIT | Local fallback: diffuse with albedo A, no spread. Transparent subsurface is rare; a ray-traced hybrid there is an owner question (Q4). | Local fallback. |
| Inline-ray hits (reflections) | Local fallback. A reflected subsurface surface keeps its average colour. | Local fallback. |
| IBL | The diffuse split sum with albedo A. | Same. |

The two raster techniques share the parameter conversion, the interior record, the flag, the diffuse-irradiance split and
the denoiser input. They differ in the pass that spreads the light. The path tracer's random-walk mode is the reference for
both, and also for the path tracer's own hybrid. Each subsurface stage judges its technique against that reference on the
same fixtures (thick and thin slabs, a lit edge, a backlit ear-like fin, the talk's scale sweep), with an allowance
recorded per technique. The screen-space technique's allowance is expected to be wide on thin geometry; that is a known limit
of diffusion and is recorded, not fixed.

#### Stages

| Stage | Work | Depends on | Gate scope (scoped; full gate at OP10.9) | References to retake |
|---|---|---|---|---|
| **OP10.1** Anisotropy and thin film completed | Sampling and pdf methods on the Frame interface: the path tracer samples the anisotropic VNDF (W157) by spherical caps (Dupuy and Benyoub 2023: the same density as today's Heitz 2018 sampler, so pdfs and MIS are unchanged; the bounded variant of Eto and Tokuyoshi is measured on the rough end of the sweep and kept only if it lowers variance); the film's factor at the sampled half vector (Belcour and Barla 2017, OpenPBR's appendix E as the reference implementation). IBL: anisotropy by Cocco et al. 2024's major-axis sampling, several taps of the existing prefiltered probe along the lobe's major axis with the mip from the lobe's width (W134; no new prefiltered data; about 1.5× the isotropic specular lookup's cost on anisotropic pixels only). The film factor in IBL is filtered over the lobe's spread of light directions instead of taken at the mirror direction; Kneiphof et al. 2019's prefiltered light-direction moments are adopted only if the cheaper filtering misses the stage's allowance on rough iridescent rows ("References"). The stochastic guide reads the Frame bake. `br_slab` gains `anisotropy` and `rotation` inputs (the extension stays the storage). OpenPBR `specular_roughness_anisotropy`, `coat_roughness_anisotropy`; standard_surface `specular_anisotropy`/`_rotation`, `coat_anisotropy`/`_rotation`, `thin_film_*`; OpenPBR `thin_film_*`. Whether `ANISOTROPY` and `THIN_FILM` become built-in (W128) is owner Q2. D131's report added here. | — | Kind generic tests (furnace, sampling histogram, reciprocity) for both extensions with the new samplers; WARP GPU-against-CPU; `gltf-extensions` and `gltf-extensions-pt` (anisotropy and iridescence rows: raster against path traced within the blend bound without W134's slack); a new OpenPBR/standard_surface anisotropy fixture; PT variance measured on the anisotropy sweep (equal spp, before and after). | `gltf-extensions` rows; PT references that show anisotropy (none in SaveLab unless Q2 registers the kinds there) |
| **OP10.2** Fresnel and coat corrections | F82-tint Fresnel (OpenPBR's model: Schlick minus b·μ(1-μ)^6, b from the tint at μ = 1/7; Hoffman 2023 for the F90 and exponent generalisation) as a built-in Fresnel extension for metals, and `generalized_schlick_bsdf`'s `color82` and exponent through it; OpenPBR metal `specular_color` mapped. Its average albedo is closed form (F0 + (1-F0)/21 - b/126, OpenPBR eq. 67), so energy compensation needs no new table; the split sum needs one more pre-integrated channel, ∫ D·G·μ(1-μ)^6, beside the existing scale and bias. Coat over base: the base's F0 against the coat's IOR, base roughening under a rough coat (OpenPBR's rule: r' = min(1, r_B^4 + 2·x·r_C^4)^(1/4), x = 1 - min(η, 1/η), blended by coat weight), coat darkening by OpenPBR's Δ = (1-K0)/(1-E_b·K0·T²) with K0 between the smooth and rough internal-reflection estimates (eqs. 76-83), standard_surface `coat_affect_color` and `coat_affect_roughness` (standard_surface has no `coat_darkening` input, so its lowering's 1 at `brlib_ng.mtlx:1324` stays; OpenPBR's is already mapped, `MaterialSurfaceShaders.cpp:51`). The refracted base lobe and interlayer scattering stay out (Q9; Belcour 2018 and de Dinechin and Belcour 2022 are the references when they come in). Coat thickness from content where a model has it. | — (parallel with OP10.1) | Fresnel extension tests; layered furnace and reciprocity under the Dielectric cover with the new base terms; `usd-materials` (the `openpbr` gold row: W140's allowance re-derived), `gltf-extensions` clearcoat rows, `kind-mix`; T1 identity of unchanged materials. | Demo default set where a coat or metal changes (`usd-materials`, `baselines`); SaveLab only if its programs change (expected not) |
| **OP10.3** Specular haze; glints and sheen in IBL | **Haze:** a `brlib` function (`br_haze` and `br_slab`'s haze inputs) lowering to a `Mix` of two slabs sharing F0. Inputs follow OpenPBR's planned hazy specular, so a later OpenPBR version maps one to one: `specular_haze` (weight w) and `specular_haze_spread` (ξ), haze roughness r_h = (1-ξ)·r + ξ, lobe (1-w)·f_core + w·f_haze. Barla et al. 2018's perceptual mapping (haziness and extent with energy kept, as Unity HDRP's StackLit and Substrate's helper node expose it) is an optional front end over the same two inputs. Measure the closure count, bytes and lighting cost on a fixture. A built-in haze kind (one more payload `float4`, a second prefiltered lookup) only if the measurement asks for it (owner Q3). **Glints in IBL (W136):** by owner Q12's choice. **Sheen in IBL (W133):** one prefiltered lookup at the LTC lobe's mean direction with the mip from its spread, in place of the 8 taps, kept only if it is within W133's allowance and cheaper. | OP10.1 (shares the IBL work if a kind is built) | Furnace and sampling for the mix (existing tests); a haze fixture in deferred, stochastic, forward and PT against PT; the glint scene's IBL rows against PT (the glint's statistics, not per-pixel: mean and variance over 64 px tiles); the sheen rows against W133's allowance; the cost step on the fixtures. | The glint and sheen demo rows if they change |
| **OP10.4** The interior contract | A third lobe, `SLAB_LOBE_TRANSMISSION`, in the closure contract (sphere-wide `EvaluateLocal`, `SampleLocal`, `PdfLocal`, `Albedo` split into reflection and transmission; the response gains a transmission term); the **interior extension** (fourth interface: σ_a, σ_s, g, mean free path, thin-walled flag; 32 B; CPU twin; Merge and ToSlab rules that keep interiors apart); `SlabDesc`, the normal form, the compiler's slices and surface outputs; header flag for interior pixels; layout 9. Path tracer: transmission sampling and continuing the path through a surface, with a small interior stack in the payload; Blend coverage in PT confirmed or made stochastic. No new look yet: transmission weight 0 everywhere renders as before. | OP10.1 (sampler pattern) | Every Slab and kind test unchanged in tolerance; storage round-trip at layout 9; WARP GPU-against-CPU; the demo set and SaveLab A/B against pre with identical images (no material uses the lobe); the record pool and cost steps (bytes unchanged for pixels without an interior). | None (A/B must be identical) |
| **OP10.5** Thin-walled, diffuse transmission, thin scattering medium | Thin-walled: transmission without refraction, both sides lit. Diffuse transmission as the transmission lobe of the Slab kind (Lambert across the surface): deferred and stochastic light it from the back with the light's shadow (the stochastic light selection weighs the back lobe); IBL takes diffuse light on -N; PT samples it and continues. `KHR_materials_diffuse_transmission` (lifting OP9 Q3's refusal; a Khronos release candidate on 2026-12-17, not ratified), OpenPBR thin-walled `subsurface` (its spec turns it into diffuse transmission), standard_surface `thin_walled`. The thin scattering medium as a cover kind whose medium scatters: albedo, mean free path and thickness in the payload, transmission and interreflection from them. Substrate has no closed form here: it uses a 4D table of back-scattered energy (single-scattering albedo, mean free path rescaled to a 1 m slab, view and light angles) computed offline, and lists an analytic solution and the blur ("spreading") as future work. OP10.5 builds that table offline from a slab random walk written here and reused by OP10.6's reference mode (Bitterli and d'Eon 2022 as its check), with a two-flux (Kubelka-Munk) closed form as the low tier; the table's size and its per-channel lookups are measured in the cost step. | OP10.4 | Kind tests (furnace over the sphere, sampling, reciprocity under transmission); fixtures: a leaf card backlit by the sun, a lampshade, a tinted thin film over a base; deferred (VSM and ray-traced shadows), stochastic, forward, PT, raster against PT; cost step. | New fixtures; SaveLab unchanged (no content uses it until OP11) |
| **OP10.6** Subsurface: parameters, local fallback, path-traced reference | OpenPBR and standard_surface `subsurface_*` mapped (no glTF extension exists; a `BR_materials_subsurface` glTF extension is owner Q6); the talk's parameter conversion on the CPU and the GPU; the interior record and subsurface flag; the local fallback in every consumer (diffuse with albedo A); the path tracer's random-walk reference mode (HG phase, RGB σ_t by channel CDF). | OP10.4, OP10.5 (exit as diffuse transmission) | Conversion tests (A round trip against Monte Carlo of the slab); random walk against an analytic semi-infinite reference (Burley's fit within its stated error); local fallback energy equals the random walk's total reflectance on a thick slab; every consumer renders the fixtures with the flag. | New fixtures and their PT references |
| **OP10.7** Subsurface on hardware ray tracing (the talk) | The multiple-scattering-only Burley profile (slides 71-77, its fit checked against our random walk); the hybrid estimator as a shared HLSL library; in the path tracer; in deferred and stochastic as the subsurface pass after lighting (visibility-buffer origin, TLAS probes, light samples from each path's own sampler); ReSTIR on the refraction direction (M = 1, boundary target, temporal plus 3x3 spatial); albedo demodulation into the denoiser, DLSS-RR as is. | OP10.6 | Hybrid against the random-walk reference per fixture (allowance recorded); the scale sweep; temporal stability on the animated fixture; cost per technique at the demo resolution against the budget (owner Q5); no compiles on warm runs (the pass's variants in the preprocess). | Subsurface fixtures (PT) |
| **OP10.8** Subsurface without hardware ray tracing (screen space) | The diffuse-irradiance split for flagged pixels in deferred (VSM path); the screen-space Burley diffusion pass (importance-sampled disc by the profile's inverse CDF, depth-aware, Golubev 2018 and 2019), with Xie et al. 2020's variance-guided adaptive sample count (8 to 64 taps per pixel from a temporal variance texture; 2-6× faster than fixed sampling at equal quality in Unreal, where it ships); thickness from the VSM depth for back-lit transmission; chosen automatically when `GetCLodRayTracingSupported()` is false, and selectable for comparison. | OP10.6 (parallel with OP10.7) | Screen-space against the random-walk reference per fixture, allowance recorded (wide on thin geometry by design); against OP10.7 on the same frames; cost; a forced non-RT launch of the demo set with 0 compiles. | Subsurface fixtures (raster) |
| **OP10.9** Specular transmission, volume and dispersion; close-out | Rough and smooth dielectric transmission (refraction) in the path tracer (Walter et al. 2007's generalised half vector, sampled through the visible normals as reflection is), with Beer-Lambert through the interior. Energy compensation for the rough dielectric needs the reflection and transmission albedo E(μ, α, η) from both sides of the interface: a 3D table per side (Kulla and Conty 2017's scheme; Sforza and Pellacini 2022 compare the options), computed offline by the CPU twin. Raster: forward/AVBOIT keeps straight-through for thin-walled, and gains screen-space refraction for thick (the opaque scene colour's mip chain, offset by the refracted ray and thickness, the mip from roughness and IOR: KHR's sample-viewer approach, which Substrate's rough refraction also uses as a blur of what lies behind); inline-ray hits straight through. `KHR_materials_transmission`/`volume` with their textures, OpenPBR and standard_surface `transmission_*`; `transmission_scatter` routes to the interior's scattering. Dispersion: path tracer by hero wavelengths (Wilkie et al. 2014: four wavelengths per path, the secondaries dropped at the first dispersive refraction) through the lens's wavelength sample, the IOR per wavelength from the Abbe number as `KHR_materials_dispersion` and OpenPBR (`transmission_dispersion_abbe_number`, `_scale`) define it; raster by three refraction taps; lifts OP9 Q3's refusal (owner Q7). Close-out: docs, the handoff for OP11, the full gate, the OP10 close-out row. | OP10.4 (OP10.6 for scatter) | Transmission furnace (energy over the sphere) and sampling; glass, water-in-glass and absorbing-volume fixtures, raster against PT; `gltf-extensions` transmission rows rendered for the first time; the full gate. | `gltf-extensions` and its PT reference (transmission rows) |

**Recommended order:** OP10.1 and OP10.2 first. They are cheap, they finish work already half there, and they retire W134
and W157. Then OP10.3 (haze is library only; glints and sheen in IBL are bounded IBL items, Q12), then OP10.4 (the risk: contract, storage and path tracer
together, behind an identical-image A/B). Then OP10.5, whose foliage translucency is the most visible gain for OP11's Skyrim
content (masked foliage is 18% of SaveLab's pixels), and then subsurface in OP10.6 to OP10.8. OP10.7 and OP10.8 are
independent and may run in either order or together. Specular transmission comes last (OP10.9): it is the most consumer
work for the least Skyrim content, and SSS does not need refraction (the talk's interface is diffuse transmission).

**Retakes.** References change only where a stage changes a material's look. OP10.2 and OP10.1 change demo rows, and OP10.4
must change nothing. The demo references are retaken at the end of each stage that changes them, as OP9.5d did (owner Q8).
SaveLab's references are retaken only if its programs change; they are not expected to before OP11.

#### As built, OP10.1 (anisotropy and thin film completed)

- **Sampling.** The path tracer samples a Frame extension's anisotropic lobe (W157's sampling part retired): the Frame
  interface gains `LobeAlphas` (the lobe's alphas along its turned frame), and `SpecularMixture` (SlabCore `SlabSurface`,
  HLSL `surfaceSampling.hlsli`) picks between the anisotropic VNDF and the baked RMS isotropic lobe, the isotropic share
  clamp(1 - Ess, 0.1, 0.5); the pdf is the mixture's. CPU (SlabRecordTests): variance 0.067-0.516x of the isotropic match,
  pdf integral error 0.0001. The VNDF draw is the bounded spherical cap (Dupuy and Benyoub 2023; Eto and Tokuyoshi 2023),
  kept because it lowered variance (0.15-0.71x isotropic, 0.84-0.99x anisotropic, against unbounded caps), its pdf zeroed
  outside the cap. The kind's `SampleLocal` stays Heitz: `AlbedoThroughput`'s fixed points depend on it.
- **Image-based light.** Cocco, Zanni and Chermain 2024: four taps along the lobe's major axis
  (`prefilteredRadianceAnisotropic`, IBL.hlsli), the probe roughness from the minor width (W134 retired). The stochastic
  guide reads the same shaped closure (`MaterialsLightingImageClosure`). Under the sky alone the sweep moves the other way
  from path tracing by under 2% of the sphere (W171, allowance 0.13).
- **Thin film over the lobe.** The Fresnel interface gains `ImageFactor` (the factor averaged over the lobe for image-based
  light); the thin film's is four taps (weights 1/3, 1/6, 1/6, 1/3), and the path tracer evaluates the film per sample.
- **Surface shaders.** OpenPBR's `specular_roughness_anisotropy` with `geometry_tangent`, standard_surface's
  `specular_anisotropy`, `specular_rotation` and `tangent`, and both thin films (`thin_film_*`) lower to the
  `ANISOTROPY` and `THIN_FILM` kinds (MaterialSurfaceShaders.cpp); coat anisotropy is not lowered (W166). `br_slab` has no
  anisotropy inputs yet (W167).
- **Built in (Q2, W128 retired).** `materials::RegisterBuiltInExtensionKinds` registers `THIN_FILM`, `ANISOTROPY` and
  (OP10.2) `F82` in every host; the demo's opt-out is gone. Cost: SaveLab pre/post/pre/post
  (run 20261217_221854, kept): every pass within the pre launches' spread or under 3% (terrain-rays'
  `EvaluateMaterialGroupsPass` +1.2%, its reflections' sum +2.4%), counts equal. The kinds' own per-pixel cost (Q5's 1% of
  lighting) has no profiler case and is not measured.
- **Retakes.** The bounded caps sample every Slab closure, so every path traced image changes its noise, unbiased (signed
  mean within 0.05% in the demo, -0.08% in SaveLab's `terrain-pt`; the outlier tiles are moved fireflies). The demo's 14
  path traced references were retaken (backed up first): baselines, instance-pt, growth-pt, coverage-program,
  coverage-streams, terrain-pt (run 20261217_214753; verified run 215100). SaveLab's `terrain-pt` reference was not: it
  is outside the pre-approved retakes, and its check fails (lit-hdr mean_rel 10% against 0.35% noise) until the owner
  approves one.
- **D131 (report).** A description path that drops optical inputs it cannot lower sets the approximation bit
  `optical_inputs_ignored` (`MaterialDescriptionGraph`); lowering them stays with OP10.9.

#### As built, OP10.2 (Fresnel and coat corrections)

- **F82.** Kind `F82` (id 28, `slabExtensionF82.hlsli`, SlabCore `F82Extension`): F = mix(F0, F90, (1-μ)^p) - a·μ(1-μ)^6,
  a from the tint at μ = 1/7 (OpenPBR eq. 67; Hoffman 2023's exponent p, MaterialX `generalized_schlick` `color82` and
  `exponent`, br_ext_f82). `Bake` is the 8-point Gauss-Legendre average. Image-based light reads one more pre-integrated
  term, ∫ f·vh(1-vh)^6, as the GGX table's third channel (`GgxAlbedo` is R32G32B32A32_Float; `SlabLookupGgxF82`): the
  filtered factor alone erred up to 30-39% at grazing (Python study), the table 0.0005 against quadrature. Payload: a
  10-bit unorm tint and the exponent (1-20). `generalized_schlick_bsdf` stays excluded as a node (pbrlib BSDFs are).
- **Metal edge tint.** OpenPBR's metal `specular_color` (dropped before) is `F82` with color82 = mix(1, specular_color,
  metalness) (W168), in the MaterialX surface shader and the description path (`metalEdgeTint`).
- **Coat.** OpenPBR §5: the base's dielectric F0 against the coat (F0 of specular_ior/coat_ior, symmetric) mixed by coat
  weight, and roughening r' = mix(r, min(1, r^4 + 2x·rc^4)^(1/4), w). Darkening was already OpenPBR's (the cover
  interreflection, `SlabCoverInterreflection`). standard_surface's `coat_affect_roughness` and `coat_affect_color` follow
  the MaterialX node graph (W168 for partial metalness).
- **Limits.** Two extensions per closure (W169); the F82 `Bake` calls a free function (W170, a DXC crash).
- **Proof.** The demo's `usd-materials` gains an `optical` row (anisotropic metals, an F82 gold, a coated dielectric),
  raster against path traced err 0.078 (allowance 0.06, W140). OpenPBR's metal `specular_color` moved the `openpbr`
  row's gold from 1.56 to 1.29 of the base against path tracing's 1.39 (err 0.103 to 0.080). Cost: as OP10.1's (SaveLab
  has no F82 material; no per-feature profiler case).

#### As built, OP10.3 (haze; glints and sheen in image-based light)

- **W171 (anisotropic image-based light).** Cause found: Cocco 2024's four taps. An off-by-default brute-force reference
  (`IBL_ANISOTROPIC_REFERENCE`, `IBL.hlsli`: 1024 visible-normal samples of the top mip, masking-weighted) turns raster's
  sky-only `anisotropy` sweep to path tracing's and the sky and sun's err to 0.12, inside the old 0.07 allowance (runs
  20261217_225345, 231041). The port matches the authors'; no offline variant improved the sphere means, so the 0.13
  allowance stays as the method's measured cost and the reference mode is kept to measure candidates.
- **Haze (Q3 (a)).** `brlib`'s `br_haze` (OpenPBR's planned `specular_haze`, `specular_haze_spread`: a second slab at
  roughness mix(r, 1, spread) sharing F0, F90 and the diffuse, under an exact `br_mix`) and `br_haze_gloss`, Barla et al.
  2018's hazy-gloss front end as Unity HDRP's StackLit maps it (`haziness`, `haze_extent`: the core's F0 raised to keep the
  peak, the haze weight k_h/r_max). No storage and no importer mapping (W172); `MaterialsMtlxLoadTests`' `Haze` checks both
  against double-precision formulas. Proof: `gltf-extensions`' `haze-mtlx` step (`haze.mtlx`, the base row's slab at haze 0
  to 1, spread 0.6), raster against path traced err 0.181-0.193 judged against the haze row's own spheres (allowance 0.12,
  W174: the sweep changes the sphere by only 0.02, and rough lobes miss the floor's bounce in raster; runs 20261217_232835
  re-judged, 20261218_002536); with plain slabs bound, haze 1 equals a slab at the haze roughness within 0.03 raster and 0.005 path traced (run
  20261217_234317). Deferred and path traced only (W173).
- **Glints in image-based light (Q12, W136).** (a) does not fit: our NDF (Kemppinen 2025) has explicit facets only in a 4x4
  cell neighbourhood of a query, so a facet count over a solid angle is not constant time. (b) built, **off by default**
  (`FORM_SURFACE_GLINT_IBL`, W175): `FormSurfaceGlintImageFactor` (`formSurface.hlsli`) scales a Distribution extension's
  specular image-based light by four stratified visible-normal taps' ratio, each tap's probe read at its pdf's footprint,
  weighted by the extension's factor (`MaterialsLightingDistributionBit`, `surfaceLighting.hlsli`); complex tiles only, not the
  traced closure. `glint-ibl` (disc environment alone): with it on, the sparse sphere's sparkle 0.163 against path tracing's
  0.310, coated 0.151 against 0.174; off, 0.001 and 0.022 (`check_glint_ibl`, judged with `--judge-glint-ibl`; runs
  20261217_232835, 20261218_002536). `fold`'s `M_fold_argmax` does not move: 0.0525 on, 0.0523-0.0524 off (0.056-0.057 is
  its upscaled measure, reported). Its cost decided the default: deferred shading 4.1 to 14.7 ms on the `optical-glint` case (run
  20261217_235433). So (c) in effect: W136 stays at 0.07.
- **Sheen in image-based light (W133).** One LTC-guided lookup erred 0.178 against the 8 taps' 0.071 (`TestIblSplitSum`);
  not adopted, W133 stays.
- **Cost (Q5).** Profiler cases `optical-{metal,anisotropy,f82,slab,haze,glint}` (the coverage close-up card filling the
  screen, bound to `Scripting/Scenarios/Materials/optical_cost/*.mtlx`; deferred, stochastic and path traced; recorded, not
  judged), run 20261217_235154: deferred shading 1.41 ms for a metal, 6.39 with anisotropy, 6.51 with F82; 1.51 for a slab,
  5.23 with haze; the path tracer adds 2-3% for anisotropy and F82, 25% for haze.
- **D133 (the complex path's cost), profiled and fixed.** An extension makes a one-closure pixel complex (an extension table:
  the general class; a glint: the small class), and the general permutation is sized for 3 closures (7 term slots, three
  closures' extension words, every unrolled select over them). NVPerf on the anisotropic card, stochastic mode's deferred
  shading: 249 registers (occupancy 17%, the metal's 72 and 55%), 8x the metal's instructions, LSU traffic 9x (spills; in
  deferred_vsm 70x). Probes (the general permutation re-sized, then extensions ignored) split stochastic mode's +4.5 ms
  (anisotropy over metal): sizing for 3 closures 3.4 ms; the complex path's own decode, prepare and generic lighting 0.45 ms;
  the extension's dispatch and evaluation 0.70 ms (F82 0.77); the pixel list's lost locality about 0.25 ms (the grid
  dispatch of the same shader was faster). deferred_vsm alike: 3.3, 1.0 and 0.8 ms (that variant sits at 256 registers in
  every class). The 4 anisotropic taps cost nothing measurable (anisotropy and F82 within 5%). **Fix:** the pixels modes list
  every complex pixel of one closure apart (the single list, `slabTileClassify.hlsl`), shaded by the general permutation sized
  for one closure (deferred variant 7, `DEFERRED_FORM_CLASS` 6): 95 registers, occupancy 41%, no spills. Run 20261218_015513
  (deferred_vsm / stochastic, ms): anisotropy 6.39/5.12 to 3.20/1.57, F82 6.51/4.82 to 3.19/1.64, glint (image term off)
  4.07/2.5 to 2.94/1.42; metal 1.41/0.42, slab 1.52/0.55 and haze 4.94/2.98 unchanged; every demo image judged identical or
  within its bound (`terrain`'s layers step differs from its reference on the pre side too: D134). Q5's budget (under 1% of
  lighting) is still not met where every pixel carries an extension: +1.1 ms stochastic and +1.8 ms deferred_vsm on a
  full-screen card (W176).
- **Q3 (b), haze as a Slab feature.** Haze as two closures (a) costs +2.4 ms stochastic and +3.4 ms deferred_vsm over a slab on
  the full-screen card. As one closure with a haze payload (b), a hazy pixel takes the single list like an anisotropic one:
  about 1.6 ms stochastic and 3.2 ms deferred_vsm (an extension's cost here, plus one more prefiltered lookup, which the
  anisotropic taps show is in the noise), so +1.1 and +1.7 ms over a slab, about half of (a)'s. (b) needs a payload
  `float4` (an extension kind: a Distribution extension whose factor is the mixed NDF over the core's would need no new
  interface, but image-based light ignores Distribution factors, W136, so it needs its own image term) and the path tracer's
  sampling of the mixture; (a) stays exact and needs none of that. Recommendation: keep (a) until content uses haze widely.
- **D132 closed.** `growth-pt` against its reference measured tile_max 0.0122 and 0.0288 on the pre side (OP10.2) and 0.0159
  and 0.0288 on the post, mean_rel 0.00000 each (runs 20261218_022746 to 022845): launch noise on both sides, so the gate judges
  it by tile_share as `terrain-pt` (`HIGHLIGHT`); two launches then passed. `kind-mix-pt`'s within-launch steps measured
  0.0020-0.0067 in three launches (runs 20261218_015513, 022759, 022845) and keep the 1% rule.

#### As built, OP10.4 (the interior contract)

- **The closure contract's third lobe.** Every closure kind has three lobes (`kLobesPerClosure`, `SLAB_LOBE_TRANSMISSION`):
  `EvaluateLocal` answers over the sphere of l (l below the horizon in the response's new `transmission` channel), `Albedo`
  has a transmission channel, `LobeEligible`, `SampleLocal` and `PdfLocal` take the transmission lobe, and
  `ClosureKindModel::Transmits()` says whether a kind can scatter through. No shipped kind transmits, so the GPU compiles the
  lobe only when the registry has a transmitting kind (`SLAB_SURFACE_TRANSMISSION`, from
  `SLAB_REGISTERED_TRANSMITTING_CLOSURE_KIND_COUNT`); without one a closure has two lobes and the code is HEAD's. The lighting
  form (`MaterialsLightingEvaluate`, `MaterialsLightingTransmissionTransfer`), the sampler (`surfaceSampling.hlsli`) and the
  path tracer's BSDF (`pathTracingBsdf.hlsli`) carry the lobe; the view side's covers alone attenuate it, without their interreflection scales (W180). CPU twin:
  SlabCore's `SlabSurface` (`TransmissionThroughput`, three lobe probabilities per closure). `TEST_TRANSLUCENT` (CPU tests
  only) is a Lambertian reflection and transmission that exercises the lobe (`SlabKindGenericTests`).
- **The interior extension.** The fourth extension interface, `Interior`, and the built-in kind `INTERIOR` (id 29, node
  `br_ext_interior`: `absorption`, `scattering` (1/m), `anisotropy` g, `thin_walled`), registered in every host with
  `THIN_FILM`, `ANISOTROPY` and `F82`. One 16-byte unit, not 32 (W177: σ_a and σ_s as 16-bit float codes, 0.2%; the mean free
  path derived). CPU twin `SurfaceInterior`/`ScaledInterior`, HLSL `slabExtensionInterior.hlsli`; lighting skips Interior
  extensions (`MaterialsLightingPrepare`'s bitmask), so a pixel with one lights as without it. An extension passes up to eight
  parameter floats to its encoder (`kExtensionParameterFloats`, `MATERIALS_EXTENSION_PARAMETER_VECTORS` 2). The fit keeps
  interiors apart (a merge touching one costs 3 more; never dropped; W178 for the merge that still happens). `SlabDesc` has
  no interior (W182): it lives in the MaterialGraph, as every extension does.
- **Storage layout 9.** Header bit 24, `MATERIALS_HEADER_INTERIOR`: some closure carries an interior. A pixel without one
  stores layout 8's bytes and bits (only the version nibble moves). `kRecordLayoutVersion` 9 and the HLSL generator's
  version 19 (`kHlslGeneratorVersion`) invalidate stored records and programs; SARP's preprocess ran cold once (1098 s, 1599
  shader compiles). Materials_Storage_Layout.md §5.6, Materials_Renderer_Storage.md "Layout 9".
- **The path tracer through surfaces.** Compiled only with a transmitting kind: the payload gains the far side's spawn point
  and the interior events (enter, exit, shadow through); ray generation keeps an interior depth (at most 4) and stops culling
  back faces inside; a shadow ray toward a light below the surface starts across it (W179: no medium yet). Blend coverage in
  the path tracer stays the deterministic cutoff alpha test (W181).
- **The A/B (no content uses the lobe or an interior).** Run 20261218_052833 (`--profile op10_4`): `baselines` (25 of 38
  captures identical, surfaces identical except identity; raster tile_max 0.77-0.93, the established noise; path traced
  0.0026), `kind-mix`(-pt), `contributor-coat`, `record-list`(-pt), `gltf-extensions`(-pt), `usd-materials`(-pt): all pass, 0
  compiles. The gate-speed run 20261218_050213 ran the whole demo set on this tree: all pass but `terrain`'s layers step,
  which is D134 (the pre bundle and this tree write byte-identical captures there; runs 20261218_052026 and 052113). ctest
  (`Slab|Material`) 52 of 52, with the storage round trip at layout 9 and the WARP GPU-against-CPU interior check. SaveLab
  census pre, post, pre, post after a full preprocess: counts, programs, rows and the four picks match; one post launch logged
  D60's static-streaming message (a static scene cut with no selectable pages), which the stage does not reach.
- **Cost.** Deferred and stochastic shading, material evaluation and pixel classification are unchanged against the pre side
  within 1% on the optical slab, metal and anisotropic cards and the coverage card's two programs (run 20261218_052833), and
  the deferred permutations' registers are identical (NVPerf: deferred_vsm 252, stochastic simple class 73, the one-closure
  list 95, stochastic shade 48; runs 20261218_052630 and 052709). The path tracer is 2-4% slower on all five cases (D136,
  open: the extension parameters' size is ruled out; without `INTERIOR` registered the metal card's share went away but the slab's did not; its cause is not found).

#### As built, OP10.5 (thin-walled and diffuse transmission; the thin medium's offline half)

- **Diffuse transmission is the Slab kind's transmission lobe.** f_t = rho_t / pi (1 - E(mu_v)) (1 - E(|mu_l|)) / (1 - E_avg):
  a Lambert across the surface scaled at both directions by the specular's energy complement, as the diffuse is; its albedo is
  rho_t (1 - E(mu_v)), it is reciprocal between the sides, and it samples a cosine on the lower hemisphere (SlabCore
  `SlabKinds.cpp`, HLSL `slabClosureSlab.hlsli`). The Slab kind now transmits, so `SLAB_BUILTIN_TRANSMITTING_CLOSURE_KIND_COUNT`
  is 1 and the lobe compiles into every complex lighting permutation; the simple class's permutations (deferred, stochastic,
  specular IBL) define `SLAB_SURFACE_TRANSMISSION 0`, since their one Slab closure comes from guide targets that hold none.
  Kind tests: albedo against sphere quadrature 2.9e-4, white furnace 1.7e-3, pdf normalisation 1.2e-5, sampling 1.9e-3
  (`SlabSurfaceTests`), reciprocity under transmission with l mirrored (`SlabKindGenericTests`).
- **The extension.** `DIFFUSE_TRANSMISSION`, built-in Interior kind id 30 (node `br_ext_diffuse_transmission`: `weight`,
  `color`), registered in every host with the other built-ins. Its unit stores the weight as unorm16 and the colour at 10 bits
  a channel; the strength is the slot's. Lighting folds it into its Slab closure before anything reads the closure (GPU
  `MaterialsLightingPrepare`, CPU `SlabSurfaceModel` `FoldInteriors`): the diffuse albedo times 1 - t, rho_t = t c packed in the
  kind closure's p2.w (three 8-bit codes of sqrt(rho_t)). No storage layout change: header bit 24 (any Interior) marks the
  pixel. `TEST_RIPPLE` moved from id 30 to 23 (ExampleMaterialKinds' test kinds).
- **Lighting.** Deferred and stochastic light a transmitting closure from behind (`LightingSurfaceFacesLight` counts a
  transmitting closure as facing every light; raster's two lobes take the transmission as diffuse). The shadow lookup for a light
  behind starts on that side (the normal offset flipped) and, for the sun's virtual shadow map, is the hard lookup without SMRT
  (W198). Ray-traced sun shadows trace from the flipped normal for an Interior pixel facing away from the sun (W195); stochastic
  lighting's trace does the same, and its per-light selection weighs the back lobe (the far field does not, W188). Image-based
  lighting adds the irradiance on -N through the lobe's albedo. The path tracer samples the lobe and crosses with a new event,
  `PATH_TRACE_INTERIOR_THIN`: the next ray starts across the surface with no change of interior depth, when every transmitting
  closure is the Slab kind (W190). Its payload grows to 27 words (`PathTracePass` recipe 108 bytes).
- **Mappings.** glTF `KHR_materials_diffuse_transmission` (factor, texture from alpha, colour factor and sRGB texture; OP9 Q3's
  refusal lifted; the scene cache's material version 9 to 10), colour times 1 - metallic. OpenPBR thin-walled subsurface:
  t = w (1 + g) / 2 of colour S (1 - m), base colour rewritten so the reflected share keeps OpenPBR's (mix(reflection / (1 - t),
  base, metalness)). standard_surface `thin_walled`: t = subsurface, colour subsurface_color (with coat_affect_color's gamma) times
  1 - metalness. Thick subsurface stays OP10.6's. A material with KHR transmission and diffuse transmission keeps the diffuse
  only (W192).
- **The thin medium's offline half (the cover kind is D139).** SlabCore `SlabThinMedium.h`: Kubelka-Munk (K = 2 (1 - a) tau,
  S = a tau), a slab random walk with a Henyey-Greenstein phase, and the 4D reflectance and transmittance table over albedo
  (axis 1 - sqrt(1 - a), capped at 0.999), optical thickness (axis tau / (1 + tau), capped at 64) and the two cosines, read
  quadrilinearly (16 taps). Checks (`SlabThinMediumTests`): the walk's scattering orders against the closed-form unscattered
  and single-scattered energy (worst 1.66 sigma), the semi-infinite limit against Chandrasekhar's H-function (worst 0.53%),
  reciprocity on a dedicated table (0.035 against 0.05; W193), interpolation 0.0043, Kubelka-Munk within 0.086 of the walk
  (albedo 0, tau 0.85; the low tier). Size and cost: 16^4 entries, 262144 bytes as half floats (R and T), built in 1.0 s at
  40000 paths an entry; CPU lookup 41 ns, Kubelka-Munk 13 ns. Bitterli and d'Eon 2022 are not compared directly (W196).
- **Fixtures.** Demo scenario `translucency` (`Translucency.cs`, `make_fixtures.py translucency`): a leaf card backlit by the
  sun and a lampshade with a point light inside, each with its opaque twin, under a black environment; deferred_vsm,
  stochastic, deferred with ray-traced shadows (`translucency-rt`) and path traced (`translucency-pt`). The gate judges each
  object's light and its gain over the opaque twin, raster against path traced (`check_translucency`, allowance 0.10; the
  path-traced leaf must gain at least half again). The blended leaf drew nothing in either path (D141) and was dropped (W199);
  the tinted film waited for D139 (built in pre-OP11 fix 3: the `thin-medium` scenario). `optical_cost/translucent.mtlx` is
  OpenPBR thin-walled subsurface for the cost step.
- **A path-tracer hang and its workaround.** With the lobe compiled in, glTF's unlit program hung the GPU in the path tracer
  (D140, cause not found); `PathTraceShadeForm` now ends a path with no lobe before the light sample and the BSDF sample, with
  its emission alone (W197). An exit after the light sample still hung at the default bounce count.
- **A scenario that never settled.** `ObjectManager` scheduled its deferred-retire drain every frame with an empty queue, and a
  script's `WaitUntilStable` counts a queued background task as pending: the translucency scene's stochastic captures took 36 s
  to settle, then never did within 60 s (D142, fixed: the drain is scheduled only with ranges waiting).
- **A stale scene after a shadow view goes (D143, fixed after the stage).** Stochastic lighting gives up the point light's six
  shadow faces (`UpdateLocalShadows(false)`), and `IndirectCommandBufferManager::UnregisterBuffers` released the removed views'
  lifetime and argument artifacts at once, while the published indirect root still named them. The state graph then rebuilt
  that root without end (71k builds) and never the admitted one, so the indirect mailbox stayed blocked and `ObjectManager`'s
  object-buffer publication, which waits on it, froze: every later move and new object was missing (depth, surfaces and
  identity alike). Any change of local shadow views did it, in any mode; the pre exe (BR 82aaaada) shows it too. The release
  now waits until a root built at or after the unregister revision is published (`ReleaseRetiredViews`). W200's switch is
  gone from `Translucency.cs`, and the gate checks each raster mode's steps follow the moves (empty step's light at most 0.01
  of the opaque step's; it fails on the stale captures of run 20261218_193436).
- **glTF's `diffuse_transmission` row (D144, closed after the stage).** Its spheres are closed and single-sided. Split by light
  and geometry (scratch fixtures): on open double-sided cards raster equals path tracing under the sun alone (within 0.3%)
  and a uniform environment (exact); under `sky.hdr` raster's environment irradiance is 16.5% low behind the card for plain
  diffuse too (D145, open). On the closed spheres the path tracer was inconsistent: continuation rays culled the far wall's
  back face and left, while light samples' shadow rays stopped at it. A single-sided wall crossed by thin transmission now
  enters or leaves the object (`PATH_TRACE_INTERIOR_THIN` with ENTER or EXIT by hit kind, pathTrace.lib.hlsl), and a back
  face's normal is flipped (pathTracingProgram.hlsli). Under a uniform environment at 8 bounces the spheres then match the
  enclosure estimate (t=1: 1.995 against raster 2.086). The rest is interior light: raster's thin lobe transmits the light
  behind the wall, and the path tracer's interior depends on its bounces (sky and sun, ratios to base 0.788/0.793/1.084 at
  2 bounces, 0.973/1.378/2.152 at 8; raster 0.885/0.887/1.033). The gate records the row without judging it (W203); the
  translucency scenarios judge the lobe.
- **Results** (runs 20261218_175155, the op10_5 profile, and 20261218_182829, the translucency scenarios after W200). Against
  path traced, allowance 0.10 on each object's light and on its gain over the opaque twin: deferred_vsm leaf 0.002/0.002,
  lampshade 0.001/0.001; stochastic leaf 0.002/0.002, lampshade 0.003/0.002; deferred with ray-traced shadows leaf 0.002/0.002,
  lampshade 0.008/0.008. Path traced lampshade 6.85x its opaque twin; raster 6.81-6.86x. glTF's `diffuse_transmission` row
  against path traced was outside its bound (D144, above). After D143 and D144 (run 20261218_204055, the op10_5 profile's
  build to savelab steps, W200 gone) the translucency rows are unchanged (stochastic leaf 0.002/0.002, lampshade 0.003/0.002). The rest of the demo set passed with 0 launch compiles, ctest 53/53,
  SaveLab census pre and post equal.
- **Cost.** Content without transmission, raster, pre against post: optical-slab and optical-metal unchanged, anisotropy
  deferred 3.227 to 3.301 ms (+2.3%) and stochastic 1.565 to 1.593 (+1.8%), coverage cards unchanged; the path tracer 2-5%
  slower (D136, not judged). A full-screen translucent card (OpenPBR thin-walled subsurface) against the Slab card: deferred
  shading 4.43 against 1.51 ms (the one-closure anisotropic card costs 3.30), stochastic 1.61 against 0.55, stochastic shade
  +0.08, material evaluation +0.26. Q5's 0.1 ms is missed on a full screen: the complex class plus the sun's hard lookup on
  back-lit pixels, which skipped the light before. Registers (NVPerf, average per thread): deferred_vsm shading 252 on both
  cards; stochastic, both cards: shading 73, shade 48, select 138.5, trace 113.7. The one-closure list's 95 was not measured
  apart.

#### As built, OP10.6 (subsurface: parameters, local fallback, path-traced reference)

- **The extension.** `SUBSURFACE`, built-in Interior kind id 31 (node `br_ext_subsurface`: `weight`, `color` (A, default
  0.8), `radius` (mean free path, default 1, 0.5, 0.25) and `anisotropy`), registered in every host with the other built-ins
  (`SlabExtensionsGltf.cpp` `SubsurfaceExtensionModel`, `slabExtensionSubsurface.hlsli`). It stores `INTERIOR`'s words (the
  converted medium, thin-walled 0) and the weight as unorm9 in word 0 bits 17-25 (bits 26-31 are the slot's strength). Its
  `Interior()` gives the medium, g, the weight and A (`SurfaceInterior::subsurfaceWeight`, `subsurfaceAlbedo`). Storage layout
  10: header bit 25 (`MATERIALS_HEADER_SUBSURFACE`), set by both encoders; nothing else moved, and the HLSL generator version
  is unchanged (no program's text changes).
- **The conversion** (SlabCore `SlabSubsurface.h`, HLSL `SlabSubsurfaceSingleScatteringAlbedo`): OpenPBR §3.1.2, s the stable
  root of van de Hulst's 0.139 s^2 - (1.139 + 1.17 A) s + (1 - A) = 0 (2c / (b + sqrt(b^2 - 0.556 c))), alpha = (1 - s^2) /
  (1 - g s^2), sigma_t = 1 / max(mfp, 1e-5), sigma_s = alpha sigma_t. The forward map (A from alpha* = alpha (1 - g) / (1 -
  alpha g)) round-trips within 6e-14 on the CPU; the GPU's encode is bit for bit the CPU's (`SlabKindGenericGpuTests`).
  Against the CPU Monte Carlo of a semi-infinite slab (`SlabSubsurfaceTests`, diffuse incidence, index-matched): |R - A| at
  most 0.0018 for g 0 (allowance 0.0025), 0.0006 for g 0.5 (0.0012), 0.0013 for g 0.8 (0.005). Burley's normalized diffusion
  against the walk's radial profile, as CDF distance: at most 0.028 for A up to 0.8 (allowance 0.035), 0.093 at A 0.95 (0.10;
  Burley's tail is too short there), 0.079 at worst for diffuse incidence (0.10). **Kulla-Conty, the talk's fit, against
  OpenPBR's:** its reflectance is 3-5% below A for A of 0.9 and above, and its extinction (sigma_t = 1 / (mfp s)) is 3.82x
  OpenPBR's at A 0.05 and 1.03x at A 0.95: the two agree on energy except at high albedo and disagree on scale at low albedo.
  OpenPBR's printed constants differ from the fit's by 1.95e-5. Run time 10.1 s.
- **Mappings.** OpenPBR (`geometry_thin_walled` false, `subsurface_weight` w): base_weight 1, base colour mix(mix(base_weight
  base_color, S, w), base_color, metalness), the extension's weight w (1 - metalness), colour S, radius `subsurface_radius`
  times `subsurface_radius_scale`, g `subsurface_scatter_anisotropy`. standard_surface (`thin_walled` false): the same with
  `subsurface`, `subsurface_color` (coat_affect_color's gamma), `subsurface_radius` times `subsurface_scale`,
  `subsurface_anisotropy`. glTF: `BR_materials_subsurface` (owner OP10 Q6, the demo's fixtures only: `weight`, `color`,
  `radius`, `anisotropy`), base colour mixed with the colour by weight (1 - metallic), the extension before the coat (scene
  cache material version 11). The description path drops it (W208).
- **The local fallback** is in the lowering: the base colour is A where the subsurface is, so every raster consumer shades a
  diffuse of albedo A with no shader change, and lighting skips the extension as an Interior one. Raster's subsurface
  object against its fallback twin (a plain diffuse of colour A): within 0.0025 of its light in deferred_vsm and stochastic.
- **The path tracer's random walk.** At a front-face hit on a Slab closure with the extension (`PathTraceFindSubsurface`;
  unless `BR_PT_SUBSURFACE_FALLBACK=1`), the closure's diffuse loses w A and gains a transmission lobe of albedo w
  (`PathTraceSubsurfaceFold`), so the specular and the rest reflect as before and the crossing enters the medium
  (`PATH_TRACE_INTERIOR_SUBSURFACE`, the medium's words in the payload). Ray generation walks: a free flight in one channel
  picked by a CDF over the throughput (one-sample spectral MIS), a miss is a scattering (sigma_s T / sum p sigma_t T, then a
  Henyey-Greenstein direction), a hit the exit (T(d) / sum p T(d)); segments carry `PATH_TRACE_INTERIOR_WALK`, so the miss
  shader returns at once and the closest hit shades the exit (`PathTraceShadeWalkExit`): diffuse transmission out, (1 - E(mu))
  / (1 - E_avg) / pi of the closure's specular, a light sample (MIS against the cosine) and a cosine sample on. The entry,
  the walk and the exit are one bounce; at most 256 scatterings, roulette below 0.05 (W206). The payload grows to 31 words
  (124 bytes). The exit spawns 2 cm outside along the geometric normal (W205); covers keep their fallback weights (W204).
- **Fixtures and checks.** Demo scenario `subsurface` (`Subsurface.cs`, `make_fixtures.py subsurface`): a thick slab (0.8 x
  0.45 x 0.6, A 0.8, 0.5, 0.3, mfp 6, 3, 1.5 mm, g 0) and a sphere (radius 0.3, A 0.9, 0.6, 0.4, mfp 120, 60, 30 mm, g 0.3),
  each with its fallback twin, under the sun and a point light, black environment; deferred_vsm and stochastic, path traced at
  one bounce (`subsurface-pt`). `check_subsurface`: raster subsurface against its twin within 0.01 (measured 0.0025);
  path-traced walk against the path-traced fallback on the slab within 0.05 (measured 0.988, err 0.012: the fallback's energy
  is the walk's total reflectance on a thick slab); raster's fallback against path traced within 0.10 (0.003); the sphere's
  walk over fallback 1.171, recorded (light crosses it: its mean free path is a tenth of its radius). With
  `BR_PT_SUBSURFACE_FALLBACK=1` the path-traced subsurface objects equal their twins (1.000). `optical_cost/subsurface.mtlx`
  (OpenPBR, subsurface_weight 1, radius 1 cm) is the cost case.
- **Cost.** Content without subsurface, raster, pre against post (interleaved): within 3% on every pass (optical-slab,
  coverage; StochasticTrace 0.06 ms read +5% once and within the pre spread on the rerun). Deferred shading registers 252.0
  pre, 252.3 post on the slab card (NVPerf, average per thread). The path tracer is 14-16% slower on content without
  subsurface (coverage 7.0-7.9 to 8.1-9.1 ms, optical-slab 9.36 to 10.7 ms; the payload's 4 words and the walk's loop; D136,
  not judged; D147). A full-screen subsurface card over the Slab card: deferred shading 3.21 against 1.52 ms (+1.69),
  stochastic 1.53 against 0.55 (+0.98), material evaluation +0.27 and +0.40, deferred registers 256.8: the extension puts the
  pixel in the complex lighting class though raster reads nothing of it (D149). Path traced 96.9 against 10.7 ms (the card is
  a semi-infinite medium to the walk).
- **D146** (the boundary audit): the demo's partial preprocess and list moved behind the public API,
  `br::assets::PrecompileRecordedShaderArtifactsMatching` and `ListRecordedShaderArtifactsMatching`
  (`ShaderArtifactCompilation.h`, returning `FilteredShaderArtifacts`); `BasicRenderer.cpp` includes no private header, no
  exception added. `RendererBoundaryAudit` passes; `--preprocess-list` and `--preprocess-only` work as before.

#### As built, OP10.7 (subsurface on hardware ray tracing; 2026-12-19)

- **D150 first** (OP10.6's full gate): demo `contributor-coat` lost the device at the material overlay's form pass
  (`ComposeFormCS`) once the `SUBSURFACE` kind was registered. Launching the pipeline was enough (an early return before any
  work still failed; skipping the dispatch passed); removing the interpreted fit-op loop passed, removing any one op kind's case
  did not, and DXIL local-array sizes did not order the variants. Fixed by capping the pass's occupancy with an unused 17 KiB
  groupshared reservation (W210, a driver heuristic's workaround). (2026-12-21: the cause was the
  pass's local memory a thread, not its occupancy; the reservation is gone, Cutover W307.) Full gate 20261219_004614 (pre HEAD 06c51518, `--keep-exes`):
  `contributor-coat` passes; its failures are D151 (displacement and terrain base colour, byte-identical on HEAD's pre: pre-existing,
  not bisected), D155 (SaveLab `terrain-pt` against its reference, pre and post), and flakes passing on retry (locked link outputs,
  `OpenRenderGraphRangePoolTests` under -j, `blend`, `custom-surface` and `kind-mix-pt` steps; run 20261219_012920).
- **The profile** (SlabCore `BurleyShapeMultiple(A, g)`, `SubsurfaceMultipleScatteringShare(A, g)`; `SlabSubsurfaceTests`
  `MultipleProfile`): Burley's normalized diffusion fitted to the walk's exits of order 2 and up under diffuse incidence, 2^20 paths
  per albedo. At g 0: s_ms(A) a cubic (d = mfp / s_ms; CDF distance at most 0.077 for A up to 0.9, 0.041 above, the Burley form's
  own limit being 0.042-0.076), the share of A that scattered twice or more a quartic in sqrt(A) (within 0.0014; 0.13 at A 0.05,
  0.79 at 0.98). Anisotropy (g 0.3, 0.6, 0.85): the single-scattering share falls as (1 - g)^k(A) (share within 0.027) and the shape
  in reduced mean free paths (1 / (sigma_t - g sigma_s)) grows by 1 + 0.4 g A (within 9%). The g 0 fit alone left the g 0.3 sphere
  at 0.69 of the walk's light; with g, 0.75.
- **The library** (`Plugins/Materials/shaders/include/slabSubsurfaceHybrid.hlsli`, the CPU fits' twin): the profile per channel
  (d from the reduced extinction, energy A share), Burley's area density, radius sampling (the mixture of two exponentials),
  the branch probability (the profile's share of the expected energy, in [0.1, 0.9]) and the probe's density and weight over up to
  three axes (normal-only by default, W211).
- **The path tracer** (`pathTrace.lib.hlsl`): the hybrid is the default, the walk the reference behind `BR_PT_SUBSURFACE_WALK=1`
  (bit 17 of `CLOD_RT_PT_FLAGS`, `PathTracePass.h`). At the walk's start, one branch per path: with probability P a radius from
  the channel picked by the throughput times the energy, a probe ray along -n from r + 1 mm above the tangent plane (TMax twice
  that, back faces culled, `PATH_TRACE_INTERIOR_PROBE`), its hit on the entered instance the exit (`PathTraceShadeWalkExit`, the
  outward side toward the probe's origin; the exit's geometric normal returned in `payload.medium.y`), weight R(|x - p|) over the
  density and P; otherwise the walk with weight 1 / (1 - P), ended at its second scattering (W213). The entry normal is the
  direction from the walk's start to the reflection's spawn point. No payload growth.
- **D152 fixed**: the GPU encoders' header bit 25 tested `SLAB_EXTENSION_KIND_SUBSURFACE`, which the registered kinds' file defines
  after `surfaceRecord.hlsli` in some programs, so the bit was compiled out; they test `MATERIALS_SUBSURFACE_EXTENSION_ID` (31,
  `surfaceHeader.hlsli`). No layout change.
- **Checks** (`scripts/gates/op10_7.json`, `check_subsurface_hybrid`; run 20261219_015409): hybrid against walk per object, the thick
  slab 0.970 (range 0.95-1.05), the sphere 0.754 (0.70-1.05; W212); the sweep of the sphere's scale 0.83, 0.74, 0.75, 0.87 at
  0.25-2 (floors), 0.92 at 4 and 0.96 at 8 (converging, run outside the gate); the slab against its fallback 0.958 (OP10.6's check,
  now the hybrid); noise, error of 4 samples against 64 in the same launch (an accumulation restarts the same sequence), hybrid 0.78
  against the walk's 0.58 (D153); 0 compiles after a full demo preprocess; raster's fallback checks unchanged.
- **Cost** (statistical profiler, the full-screen subsurface card, path traced, post only, D136 not judged): the hybrid 18.3 ms
  against the walk's 131.4 ms (OP10.6 recorded 96.9 for the walk; the Slab card is 10.7). At the fixtures' noise that is about four
  times the walk's quality per millisecond.
- **Raster's pass** (D154 fixed; `src/Lighting/Subsurface/RenderPasses/RayTracedSubsurfacePass.h`, `Lighting/rayTracedSubsurface.hlsl`,
  `Lighting/rayTracedSubsurfaceResolve.hlsl`, `Include/rayTracedSubsurfaceReservoir.hlsli`, root constants
  `rayTracedSubsurfaceRootConstants.h`): two compute passes after primary lighting in deferred and stochastic, built when ray
  tracing is ready and the setting `enableRayTracedSubsurface` is on (default; `BR_RT_SUBSURFACE=0` off, `=1` also asks for the BVH
  in deferred with shadow maps, W214). They dispatch indirectly over the deferred classification's complex pixel lists (small,
  general, general4, single; the list's descriptor in a root constant, D159), since a pixel with an extension is never simple; the grid
  when the classification is off. The trace
  (`RtSubsurfaceTraceCS`, `CLodRtComputePipeline`, CLod's ray queries) takes pixels with header bit 25, loads the surface
  (`FormSurfaceLoad`, `FormSurfaceFindSubsurface`), re-hits the entry in the BVH across the visibility buffer's depth (the exact
  position and geometric normal, the walk's 0.1 mm inset; without it the slab read 0.78 of the walk), then:
  - **ReSTIR on the refraction direction** (M = 1, target the boundary term mu (q . exp(-sigma_t t) + 0.1)): a fresh cosine candidate
    and last frame's reservoir from a random 3x3 neighbour of the reprojected pixel (depth within 5%, normals within 0.9), both
    traced, one kept by RIS; the reservoir (octahedral direction, W, depth, normal; 16 B) stored per parity (W217).
  - **The hybrid** from `slabSubsurfaceHybrid.hlsli`: with probability P the profile's probe (same-object exit), otherwise orders 0
    and 1 along the chosen direction, weight 1 / (1 - P) (W213); each exit lit by SH irradiance and one shadowed light from the path
    tracer's sampler (W216), with the entry's closure (W215).
  - **Demodulation**: the estimate divided by the entry albedo times its weight (`modulation`); the resolve filters the demodulated
    signal (5x5 joint bilateral on depth and normal), accumulates it over up to 64 frames through a bilinear reprojection of the
    same-surface history (W218), clamps fireflies at 4x the history or the pixels around, whichever is brighter (W217) and adds signal times modulation to the HDR target.
    DLSS-RR is unchanged (it runs in the path tracer only).
  - **Half rate** (the setting `rayTracedSubsurfaceHalfRate`, `BR_RT_SUBSURFACE_HALF_RATE=1`; off by default): half of the pixels
    trace in a frame, a checkerboard that alternates, and the resolve fills the others from their neighbours and the history. Half
    the samples per frame: slower to converge, more noise where the history is lost.
  - **The lighting's fold**: `PerFrameCB::subsurfaceRayTraced` (a padding word, offset 204) tells `FormSurfaceLoad` the pass runs;
    the subsurface share w A then leaves the diffuse lobe of a complex pixel with the extension (W219). The local fallback returns
    when the pass is off.
- **Checks** (`scripts/gates/op10_7.json`, `check_subsurface_raster`; run 20261219_035910): raster's pass against the walk per object,
  deferred / stochastic: slab 0.964 / 0.963, sphere 0.746 / 0.745 (allowed slab 0.90-1.10, sphere 0.65-1.10, as the path tracer's
  hybrid, W212); the scale sweep 0.81, 0.72, 0.74, 0.86 (deferred) and 0.83, 0.74, 0.75, 0.86 (stochastic) at 0.25-2 (floors 0.70,
  0.65, 0.65, 0.70); the turning fixtures (`subsurface-motion`, eight consecutive frames, interiors only) 0.037-0.045 over their
  fallback twins (at most 0.06; 0.19 before the bilinear history and the 5x5 filter, 0.005 with the objects still); the local step
  (the pass off) equal to the fallback twin; 0 compiles on warm runs.
- **Cost** (statistical profiler, the full-screen subsurface card at 2560x1600): trace 7.6-7.9 ms, resolve 1.25-1.34 ms in both modes,
  over owner Q5's 1.5 ms at 1080p half covered (D157, recorded); deferred shading 3.27 ms with the pass against 3.23 without
  (D149). On content without subsurface the two passes cost 0.003 ms each in stochastic (0.15 and 0.05 when they covered the
  grid); deferred with shadow maps builds no BVH for them unless forced. Raster passes pre against post (06c51518) pass the 3% rule;
  the path tracer is 13-15% slower on content without subsurface (D156, from the path-tracer half).

#### As built, OP10.8 (subsurface without hardware ray tracing; 2026-12-19)

- **D149 first, by storage layout 11** (`Materials_Storage_Layout.md`): a lone Slab closure that is simple but for one
  `SUBSURFACE` extension stays simple: header bits 12, 24 and 25, a record offset and a 4-word record (the extension's unit with
  the slot's strength in word 0's bits 26-31). Encoders: `surfaceRecord.hlsli` (`simpleSubsurface`) and SlabCore `SlabRecord.cpp`
  (`SimpleSubsurface`); the decoder appends the extension, so the overlay compose and the CPU twin keep it. `kRecordLayoutVersion`
  11 is in the program identity hash: every program recompiles once (the demo's cold preprocess took 1460 s). The subsurface
  passes read the unit from the record (`formSurface.hlsli` `FormSurfaceSubsurfaceOf`, `FormSurfaceSimpleFragment` for a simple
  pixel's closure from the guide targets). The full-screen subsurface card over the Slab card, local fallback: deferred shading
  +0.045 ms (+2.9%), stochastic -0.003 (D149 measured +1.69 and +0.98); with the ray traced pass's fold +0.37 / +0.13 ms.
- **The subsurface pixel list.** The deferred classification (`slabTileClassify.hlsl`) appends every `SUBSURFACE` pixel, any
  class, to a fifth list (`kSubsurfacePixelsArgsOffset` 88, `kArgsUints` 26, the pixel list 5 x `GeneralPixelListBase`) in every
  classified dispatch mode. Both subsurface passes dispatch once over it (the ray traced pass dispatched over the four complex
  lists, which a simple subsurface pixel is no longer in).
- **The screen-space pass** (`ScreenSpaceSubsurfacePass.h`, `screenSpaceSubsurface.hlsl`, `screenSpaceSubsurface.hlsli`,
  `screenSpaceSubsurfaceRootConstants.h`). Deferred lighting is not folded in this mode (`subsurfaceRayTraced` stays 0): it
  shades the local fallback and, for each `SUBSURFACE` pixel, writes its diffuse light per unit albedo E = D / max(p0, w A)
  (`LightingOutput.diffuse`, with the stochastic shade's diffuse in stochastic mode; W222) to an RGBA16F target and the
  multiple-scattering profile (w x its share, d per channel, the normal) to an RGBA32_UINT target (root constants 30 and 31; ~0u
  without the pass). In deferred with virtual shadow maps a light from behind (the sun, or a spot or point light with its own map)
  adds its transmission through the thickness toward it (the receiver's light-view depth less the map's nearest occluder,
  T(t) = (e^-t/d + 3 e^-t/3d) / 4, Golubev 2018) into
  E and its local share to the light (W223). The pass, after lighting: taps on a disc facing the view at the pixel's depth, a
  channel by its energy share, the radius from that channel's profile (`SlabSubsurfaceSampleRadius`, the profile's inverse CDF,
  OP10.7's profile, not forked), golden-angle angles turned per pixel and frame; each tap weighted by the profile at
  sqrt(r^2 + dz^2) over the sampling density (depth-aware), normalized per channel over the taps that landed on subsurface pixels;
  4 to 64 taps from the per-tap relative variance the temporal moments hold (Xie et al. 2020; 64 without history; the floor is 4,
  not 8: W226); temporal accumulation up to 16 frames by the motion vectors where last frame's depth is within 2% (W224). It adds
  w E_ms (diffusion - E(x)) to the HDR target: single scattering stays local in lighting.
- **Choice.** The ray traced pass where it is built (clustered ray tracing, `enableRayTracedSubsurface`, and the BVH: deferred
  with shadow maps needs `BR_RT_SUBSURFACE=1`, W214); otherwise the screen-space pass (`enableScreenSpaceSubsurface`, default on,
  `BR_SS_SUBSURFACE=0` off); never under the path tracer. `BR_RT_SUBSURFACE=0` selects the screen-space pass for comparison;
  `BR_DISABLE_CLOD_RAY_TRACING=1` (DeviceManager) runs as on a GPU without clustered ray tracing (W225). Subsurface.cs's local
  step turns both settings off and restores them as the launch set them; `SUBSURFACE_STEPS` picks plain steps.
- **Checks** (`scripts/gates/op10_8.json`, `check_subsurface_raster` technique "ss"; run 20261219_053026): the screen-space pass
  against the walk, deferred / stochastic: slab 1.009 / 1.008, sphere 0.884 / 0.876 (allowed slab 0.90-1.10, sphere 0.75-1.10);
  against OP10.7's pass on the same frames: slab 1.046, sphere 1.18 (the screen-space pass is nearer the walk on the sphere, where
  the ray traced pass is 0.746 of it; allowed 0.95-1.10 and 1.05-1.30); the scale sweep 0.76, 0.81, 0.88, 0.97 at x0.25-x2
  (floors 0.65, 0.70, 0.75, 0.85: thin geometry loses most, the light carried round a small sphere's back is off screen); the
  turning fixtures 0.001-0.009 over their twins (at most 0.03); the no ray tracing launch equal to the comparison launch (slab
  1.000, sphere 1.000, L1 0.016) with 0 compiles; baselines, translucency and the ray traced pass's checks unchanged (slab 0.965,
  sphere 0.747). One failure: `subsurface`'s stochastic `empty` step captures the previous step's objects (D159, reproduced 4 of 4
  on this tree, also with the screen-space pass off; not with the settings left alone).
- **Cost** (statistical profiler, the full-screen card at 2560x1600): the pass 1.54-1.57 ms (2.41 with the 8-tap floor, 16.7 at
  64 taps), the split in deferred shading +1.22 ms with virtual shadow maps (0.64 of it the transmission lookup) and +0.35 in
  stochastic: 2.8 ms and 1.9 ms in all, about 0.7 and 0.5 ms at owner Q5's 1080p half covered (budget 1.5; OP10.7's pass is
  7.7 + 1.3 ms, D157). On content without subsurface the pass costs 0.003 ms (an empty list); raster passes pre against post
  (the pre bundle is c942ebd, OP10.6) pass the 3% rule (deferred shading -0.4 to +1.0%); `PathTrace` +12.7-12.9% is D156's.

#### As built, OP10.9 (specular transmission, volume and dispersion; 2026-12-19)

- **D159 first** (`Materials_Cutover.md` D159): a kept recording's resolvers were captured with the build-start manifest lease
  but stored the newest lease's version hint, so polls after the attach skipped re-resolving and a step kept the previous
  publication's transforms. `IResourceResolver::DeclarationVersionHint(const ResolverCaptureContext&)`; the published-state
  resolver answers with the capture lease's sequence. Separately, `PSOManager::PrecompileRecordedShaderBundlesWithAddedDefines`
  now replaces a recorded line's added defines with the current values (a line recorded with an older
  `MATERIALS_COVERAGE_DISPATCH` compiled on first use: `RtSubsurfaceTraceCS`, D148's class).
- **SlabCore's dielectric** (`SlabDielectric.h/.cpp`, `SlabDielectricTests`): dielectric Fresnel, Walter et al. 2007's
  generalised half vector for refraction (flux form, W227), VNDF-sampled transmission and its pdf, a dispersion IOR from the Abbe
  number (`KHR_materials_dispersion`'s definition), and the per-side directional albedo E_R, E_T(mu, alpha, eta) by quadrature.
  The tables (16 IORs in [1, 3] x 16 roughnesses x 32 cosines, entering and leaving) are baked into
  `SlabDielectricTablesBaked.inc` (written by the test under `SLAB_WRITE_DIELECTRIC_TABLES=1`) and published as the fifth closure
  table, `Materials::Slab::DielectricAlbedo` (R32G32, 32 x 512). Off-grid interpolation: sum within 0.0034, the parts within
  0.042 near the critical angle (leaving side).
- **The kind** `SPECULAR_TRANSMISSION` (Interior extension id 17): weight, colour, dispersion; folded into the Slab closure's
  transmission lobe (lobe 2, `p2.w` negative codes: colour, thin bit, dispersion) and in place of diffuse transmission (W228).
  Outside a thick object the lobe is albedo x (1 - E_spec(mu_v)) x f_T / E_T (the compensated rough dielectric); a thin one the
  mirrored GGX over E_ss; inside, the bare interface at 1/IOR normalised by E_R + E_T. The CPU twin's lobe matches its albedo
  within 0.1% thick and thin, inside and out. The IOR comes from the closure's mean F0 (W229).
- **Path tracer** (`pathTrace.lib.hlsl`): the payload grows to 32 words (`wavelength`, `PATH_TRACE_INTERIOR_ABSORB`); the hit
  sets `g_SlabTransmissionInside` from the hit kind; entering a volume carries its sigma_a (INTERIOR's absorption, W230), the
  raygen applies exp(-sigma_a t) per segment inside. Dispersion samples a hero wavelength at the first dispersive surface
  (W234).
- **Raster:** a transmitting program stays in the deferred bucket (W237): its transmission lobe lit by the lights, from
  behind too, and by the image-based light through its albedo; nothing behind it shows. Routing it to the forward bucket (Blend)
  made every transmitting object draw nothing in raster and path tracing alike, which is D141 (blended glTF content draws
  nothing in scripted scenes), so that route was reverted. The forward half is written for blended transmitting content:
  `clodHostShade.hlsli` adds `MaterialsTreeSpecularThrough` (each closure's weight and covers' attenuation toward the view x albedo x
  (1 - its specular albedo)) to
  AVBOIT's throughput. Straight-through for glTF content, screen-space refraction, raster absorption, three-tap dispersion
  and inline rays passing through are D160.
- **Mappings:** glTF `KHR_materials_transmission` (factor and texture), `_volume` (attenuation as INTERIOR's absorption,
  -ln(c)/d; `thicknessTexture` not read, W235), `_dispersion` (Q7 lifts OP9's refusal); OpenPBR `transmission_*` (weight x
  (1 - metalness), colour, depth, scatter (W231), dispersion scale / Abbe); standard_surface likewise
  (`transmission_extra_roughness` read, not applied: W233); a thick transmission under a volumetric subsurface stays thin (W232).
  Scene cache material version 12.
- **Follow-up (2026-12-19): D161 fixed.** The description path lowers OpenPBR's optical inputs recorded from USD: `OpenPBRSurfaceArguments` carries anisotropy, thin film, thin-walled, subsurface and transmission with its volume, and
  `BuildOpenPBRSurface` emits the Frame, `DIFFUSE_TRANSMISSION`, `SUBSURFACE`, `SPECULAR_TRANSMISSION`, `INTERIOR` and `THIN_FILM`
  extensions as the surface shader mapping does (`MaterialDescriptionGraph.cpp` `OpticalArguments`); `optical_inputs_ignored`
  now marks only what is still dropped (coat anisotropy, optical inputs on a kind-node base, unregistered extensions). W238 (two
  extensions per closure). `MaterialLibraryTests` `openpbr optical`.
- **Follow-up: D141's raster half fixed.** The demo lacked CLod's transparent geometry (`ClusterLodAlphaTechnique`) unless
  `BR_DEMO_CLOD_ALPHA=1`; it now adds it on demand, when the first blended CLod workload is published
  (`Renderer::SetCLodAlphaOnDemand`, `PipelineRecipe::AddAfter`; while path tracing, into the raster recipe it restores), so content
  without blended objects keeps its passes. Gate scenarios `blend-draws` / `blend-draws-pt` (`check_blend_draws`). The path
  tracer's half is D164: CLod's ray traced selection reads only opaque draw lists, so blended content is not in the BVH; it needs a
  ClusterLOD change (owner's decision pending) and blocks D160's routing. D160's raster half is not built.
- **Gate:** profile `scripts/gates/op10_9.json`; scenario `transmission` / `transmission-pt` (`Transmission.cs`,
  `make_fixtures.py transmission`), judged by `check_transmission`; `gltf-extensions`' transmission row is a neutral row,
  transmission and volume recorded raster against path traced (D160); cost case `optical-transmission`.
- **Results** (gate run 20261219_075137, profile `op10_9`, kept): build, preprocess (warm, 47 s), ctest 58/58, every demo check
  passes (baselines, transmission, transmission-pt, gltf-extensions and its PT twin, subsurface (D159's empty step), translucency).
  Path traced furnace, object over environment: glass 0.998, frosted 0.989 (the compensated rough dielectric), prism 0.99 (allowances
  0.01, 0.025, 0.02); absorber 0.84/0.34/0.17, water in glass 0.71/0.88/0.95, pane 0.80/0.94/1.00, each in its tint's channel
  order. Every object changes its pixels against its opaque twin by 0.51-1.09 of their light; the prism's colour spread 15.3
  against the clear glass's 0.22. Raster against path traced recorded (D160). Cost: raster on content without transmission within
  the 3% rule; the path tracer +17-24% there (D162, under D136); the full-screen transmission card D163. Two full shader cycles
  (the first's path tracer library exceeded the 64 named resources, W236).
- **Follow-up (2026-12-19): D164 fixed** (owner's approval of the `Plugins/ClusterLOD` change). CLod's ray traced selection
  takes the transparent phase's draw lists as BVH-only workloads (`PrepareCLodCullingWorkloads`' `rayTracingOnlyPhase`,
  `CLodCullingWorkload::rayTracingOnly`, root constant 46), in the ray tracing view's own selection and in unified culling's phase
  1 with the pure-compute backend; `computeCulling.hlsl` carries the flag in a node record bit (28) and a cluster-run bit (30)
  and emits ray tracing clusters only; `workGraphCulling.hlsl`'s `ClusterCullBody` keeps such work out of the raster lists.
  `blend-draws-pt` 0.129 of the frame. The path tracer draws blended instances opaque (D166); limits W243.
- **Follow-up: D160 fixed (the raster half).** `RenderedAlphaMode` (SlabCore `MaterialRow`) makes an opaque graph with a specular
  transmission (weight not a literal 0) blended in the row and the program (`kMaterialCompilerVersion` 3), so raster draws it in
  CLod's forward bucket. Thin-walled: straight through (the tree's Q). Thick: `ClodHostRefractedBackground` (`clodHostShade.hlsli`)
  refracts once at the front interface, runs to the opaque depth behind (at most 1 m, W239; one interface, W240), samples the
  new `Builtin::Color::TransmissionBackground` pyramid at mip log2(width) x roughness x clamp(2 ior - 2, 0, 1), Beer-Lambert
  with the volume's sigma_a, three taps with dispersion. The pyramid (`TransmissionBackgroundPass.h`, `transmissionBackground.hlsl`:
  the HDR after deferred shading with linear depth in alpha, RGBA16F, 11 mips in three passes) is built with the alpha technique
  only and read through the `clod.material.shade` interface; 0.13 ms at 2560x1600 where blended content is, nothing elsewhere
  (W242). Only programs whose closures can hold an Interior extension compile the forward transmission code (`CLOD_HOST_SPECULAR_THROUGH`: the
  `avboit` sheets' shade was +0.09 ms, 3.7%, with it). Inline rays and the VSM still see the objects opaque (D168).
- **Follow-up: D165 fixed** (the gate's raster noise floor, `GLTF_NOISE_FLOOR` 0.001).
- **Follow-up results** (runs 20261219_150016, 20261219_144801, 20261219_145346, kept): 0 compiles after the full preprocess;
  `transmission` raster against path traced judged: frosted 1.06 / 0.87, water_glass 0.76 / 0.69, pane 0.68 / 0.65
  (deferred_vsm / stochastic; allowances 0.25, 0.4, 0.4); glass 0.19, prism 0.21 (W240) and absorber 0.25 (W239) recorded.
  `gltf-extensions`' transmission row's first sphere +7% in raster (its neighbours leave the ambient occlusion, W241; recorded);
  its transmission and volume rows against the path tracer stay recorded (D167: the path tracer darkens them). Baselines' path
  traced `sky_sun` now shows the blended sheets (reference retake at the close-out). D163 measured again: the cost case binds
  through `material.program`, which keeps the card's deferred bucket, so it is unchanged.

#### OP10 close-out: what is left (2026-12-19)

Every open row is classified in the Handoff's §6.1 ((a) before OP11, (b) can wait, (c) owner). In short:

- **Before OP11 consumes Skyrim content (a):** D38 (statics convert to different programs per launch; fixed, item 5 below), D111 (NIF payload bytes not deterministic; with OP11's first converter change), D170 (the SARP preprocess leaves new passes' pipelines to the first launch; fixed, item 5 below).
- **Owner decisions (c):** the path tracer's cost on content without the features (D136, D147, D156, D162; each stage's cost against its own pre bundle: +2-4%, +14-16%, +13-15%, +17-24%); D134 and D151 (bisect or accept and retake the demo terrain and displacement references); the OP10 item not built, the thin medium's GPU side (D139); D173 (the inline ray passes' cost on alpha-tested content since the pre-OP11 fix); the OP7.6b blend questions (W64, W72, W74).
- **Later (b):** the lighting stage's rows (D83, D85, D145, W140, W174 and the other raster image-based light approximations), the optical features' recorded limits (W166-W243 as listed in §6.1), costs over Q5 (D157, D163, W176), and gate flakes.

#### Pre-OP11 fixes (2026-12-19)

Fixes the owner asked for before OP11, each with its own gate profile (`scripts/gates/<name>.json`).

**1. D166 and D168, blended and transmitting objects in ray tracing** (profile `pre11_rt_glass`, run 20261219_184238).
- *BVH.* A material row drawn in the transparent phases or whose surface transmits sets `CLOD_RASTER_FLAG_RAY_TRANSLUCENT`
  (`MaterialManager::BuildCoverageRow`); ClusterLOD's instance build leaves such instances non-opaque with both faces
  (`rayTracingSceneBuild.hlsl`, W250). Opaque instances stay forced opaque.
- *Per hit.* One host hook, `ClodHostRayThrough`, answers a candidate: an alpha-tested row by its test, a translucent row
  by its translucency, the coverage (the program's, where the pass has the coverage dispatch, which now also covers
  programmable blend coverage and returns the coverage value) as opacity, and per-material constants for what the covered
  share lets through (`MaterialCoverageInfo.rayTransmission`, `rayAbsorption`, from SlabCore `DeriveRayThrough` at a
  neutral sample, W246). The coverage row grew from 80 to 112 bytes.
- *Consumers.* Shadow rays (RT shadows, stochastic visibility) multiply the transmittance with Beer-Lambert between a
  thick material's faces (`CLodRtTraceTransmittance`, W247); the mask and the visibility are one channel (W244).
  Single-hit rays (reflections, the stochastic trace) pass a translucent candidate at random (W248). The path tracer's
  any-hit passes blended coverage stochastically and its shadow query multiplies 1 - opacity (W249); transmission is
  still shaded at the closest hit (OP10.9). No new path tracer resources (W236).
- *VSM.* Transmitting materials cast no shadow map shadow (W245): deferred combines the VSM and the RT sun occlusion by
  max, and the VSM has no transmittance. Blended materials that do not transmit still cast opaque VSM shadows.
- *Gate.* New demo scenario `transmission-shadow` (`Transmission.cs` modes `deferred_rt`, `stochastic`, `deferred_vsm`,
  `TRANSMISSION_SUN`): the transmissive step keeps 0.826 (RT) and 0.822 (stochastic) of the empty step's light where the
  opaque twins keep 0.04-0.10 (allowance at least 0.3); the VSM is recorded (1.000). `blend-draws-pt` 0.129 of the frame.
  New cost case `rtshadow-slab`. References retaken: `coverage-program-avboit`, `baselines`, `reflections`.
- *Cost.* Path tracer on content without blended or transmitting objects +0.4-2.0% (`optical-slab` 12.35 to 12.54 ms,
  `coverage` baked 10.62 to 10.66, programmable 9.63 to 9.73). Raster: RT shadows +10% and the stochastic trace +9-11% on
  alpha-tested content (D173); `avboit` (blended, no rays) unchanged.
- *Open.* D173 (fixed in fix 2), D174.

**2. Unused features cost nothing: D136 (with D147, D156, D162) and D173** (profile `pre11_cost`, run 20261219_200620).
- *Cause.* Since OP10.5 the Slab kind transmits, so the path tracer compiled transmission into every closest hit and ray
  generation (`SLAB_SURFACE_TRANSMISSION` 1), and OP10.6-OP10.9 grew it: the walk, the hybrid, interiors, volume, wavelength.
  Measured apart on `coverage` programmable (path tracer alone): HEAD 10.11 ms, lean closest hits 8.30, lean ray generation as
  well 7.45. The payload's size measured within noise and keeps one layout (32 words).
- *Path tracer.* A closest hit compiles transmission only when its program's surface can transmit
  (`PATH_TRACE_PROGRAM_TRANSMITS`; SlabCore `GeneratedProgram::transmits`); ray generation only when some program of the
  scene can (`PATH_TRACE_SCENE_TRANSMITS`, from the published program set; a graph rebuild when it changes). The preprocess
  compiles each main library for both scene values; closest hits key on the slot list, so a lean program's hit is shared by
  both. W251 (a lean hit ends a walk's path), W252 (field closures count as transmitting; the rebuild's transient).
- *Ray passes (D173).* The ray hit variant carries `BR_RAY_TRANSLUCENT_ROWS` (`BrMaterialRayHitDefines`, from the rows with
  `CLOD_RASTER_FLAG_RAY_TRANSLUCENT`); without translucent rows the translucency paths compile out, and an opaque program's
  coverage answers before the coverage row is loaded. Every ray pass is preprocessed for both values.
- *Cost.* Path tracer against pre-OP10.4 (BR 6303aa32, interleaved): `coverage` baked +2.0%, programmable +3.2%,
  `optical-slab` +1.1%; against HEAD -26%. The programmable remainder is the coverage dispatch's case count (five against
  one, D175). With the features (`optical-transmission-gltf`, `optical-subsurface`): unchanged to 3% faster. Raster:
  `RayTracedShadowTrace` -8% (back to before D168), `StochasticTrace` -8 to -15%.
- *Harness.* A pre-side launch no longer adds to the compile manifests (`materials_gate.py` `compile_manifests`): its
  recipes, made with the pre bundle's defines, were dropped by the next preprocess as "no longer compiles".
- *Gate.* ctest 58 of 58; the path traced transmission, subsurface, dispersion and blended checks pass; 0 compiles after the
  `Select` fix (run 20261219_202759). *Open.* D175.

**3. D139, the thin scattering medium on the GPU** (profile `pre11_thin_medium`, runs 20261219_223101, 20261220_004912).
- *Kind.* `THIN_MEDIUM` is a registered closure kind with its own cover role, id 19 (`kThinMediumClosureKindId`), not a built-in
  id (W254): registration is opt-in (`materials::RegisterThinMediumKind`), so a host that does not register it compiles HEAD's
  shaders. The demo registers it (`BR_DEMO_THIN_MEDIUM=0` leaves it out); SARP does not, until OP11's content needs it. The
  closure is the interface's GGX (the Slab kind's specular) over the medium's BRDF S_R / (2 pi), coupled by
  (1 - E(v))(1 - E(l)) / (1 - E_avg) (W256); since 2026-12-23 a film in no Layer's top transmits by a lobe of its own. The cover passes
  (1 - E_spec(mu)) (e^{-tau/mu} + T_dir(mu)) and routes the base's interreflection as the Fuzz cover does. Record: albedo (3),
  thickness, mean free path (3); `br_thin_medium` in MaterialX, layered with `br_layer`. CPU twin `SlabThinMedium.h/.cpp`, GPU
  `slabClosureThinMedium.hlsli`.
- *Table.* The walk's BRDF block is baked once (16^4 nodes, 400000 paths per node, symmetrised, half floats:
  `SlabThinMediumTableBaked.inc`, written by `SlabThinMediumTests` with `SLAB_WRITE_THIN_MEDIUM_TABLE=1`); the directional,
  hemispherical, Fresnel-moment and hemispherical Fresnel-moment blocks are derived from it at load by exact integration of its
  interpolant. 104704 texel pairs (838 KB) appended to the dielectric table texture (`Materials::Slab::DielectricAlbedo`, W255):
  no new resource, none in the path tracer (W236). Without the table a shader falls back to Kubelka-Munk (W258). `AverageAlbedo`
  and `MeanRoundTrip` read the hemispherical blocks (W259).
- *Checks.* `SlabThinMediumTests` (the baked block symmetric, its directional block against the integrated BRDF 8.8e-8, the
  hemispherical 0.0018, energy at most 1 + 0.0048, the directional albedos against fresh walks 0.0036); `SlabKindGenericTests`
  over the kind (albedo 0.00016, average albedo 0.0047 against 0.006, the round trip at most the exact) and
  `SlabKindGenericGpuTests` (GPU against CPU, worst 1.2e-6). Demo scenario `thin-medium` (new; `ThinMedium.cs`, fixtures from
  `make_fixtures.py thin_medium` and `thin_medium/thin_medium.mtlx`): an amber film over a blue base and a white film over a red
  one, under the sun, black environment; per object and channel, raster against path traced, the film's light and its change over
  the base: deferred 0.001 and 0.004, RT shadows the same, stochastic up to 0.024 and 0.012 (allowance 0.10); path traced, the films
  change the light by 0.54 and 5.1 of the base's. ctest 58 of 58, 0 compiles.
- *Cost.* Content without the kind (the demo registering it, against `BR_DEMO_THIN_MEDIUM=0` in the same build): raster
  unchanged (`optical-slab` deferred 1.53-1.56 against 1.54, `coverage` 3.05-3.14 against 3.05-3.18, stochastic equal);
  path tracer slower with the kind registered (D178: its cover role turns the registered cover dispatch on everywhere;
  interleaved, `coverage` programmable +4.6%, baked +2.3%, `optical-slab` +0.8%). SARP registers no cover kind. The kind itself (`optical-thin-medium` against `optical-slab`, full screen): deferred shading 14.4 against
  1.5 ms, stochastic 12.5 against 0.55, material evaluation 2.3 against 0.8, path tracer 16.3 against 9.4 (D176).
- *Found.* DXC crashes on a kind method calling a sibling method (W253). The films' pipelines take the driver many seconds to
  build after a shader change (D177): the gate runs a launch per mode.
- *Open.* D176, D177, D178.

(Since 2026-12-23 the medium is a closed form without a GPU table; the table below is the tests' reference. See D176 and W256.)

**4. D176 and D178: the thin medium's table and cover cheaper; D178 was D175** (profile `pre11_thin_medium`,
runs 20261220_024837, 20261220_025257, 20261220_025326, 20261220_025756, 20261220_025915, 20261220_030423, 20261220_030801).
- *Thin medium (D176).* The GPU table stores node pairs along each lookup's last axis (`ThinMediumGpuTexels`, 108800 texels,
  S_T dropped, W261): the BRDF read takes 8 loads instead of 16, the directional 4 instead of 8. Cover kinds gain a
  `MeanTransmission` hook (SlabCore `CoverKindModel::MeanTransmission`/`OwnMeanTransmission`; the generated
  `SlabCoverKindMeanTransmission`, which the diffuse image-based light in `surfaceLighting.hlsli` calls; built-in covers keep
  the four Gauss-Legendre points). The film's own takes it from 96 loads to 12 (W260). `SlabKindGenericGpuTests` checks the hook
  GPU against CPU.
- *D176 before/after* (HEAD against fix 4, `optical-thin-medium`, run 20261220_030801): deferred shading 14.4 to 13.0 ms (-10%),
  stochastic's 12.5 to 10.7 (-15%), the path tracer 16.3 to 15.2 (-7%), material evaluation 2.3 unchanged; `optical-slab`
  within 0.4% in every pass. D176 stays open: deferred shading is still 8.5x the Slab card's.
- *D178 was D175.* Interleaved, path tracer alone, four launches a side: HEAD without the kind against fix 4 with it, `coverage`
  programmable +5.0%, baked +1.5%, `optical-slab` +0.2% (run 20261220_025915). The sides' coverage dispatches differ: the
  program-set archive is keyed by the registered kinds, and the registered one seeds a dispatch over 5 programs where the other
  seeds 1 (D179). With equal dispatches the kind costs nothing measurable: HEAD with the kind against fix 4 with it (5 programs
  both) -0.5% (programmable, the first pre launch an outlier left out), -0.1%, +0.1% (run 20261220_030423); both without it (1
  program) -1.0% and -0.9% (run 20261220_025756). So the registered cover dispatch never cost the path tracer; the coverage
  dispatch's case count did (D175, now carrying this). Raster with all modes (run 20261220_025326): deferred, stochastic and
  material evaluation within 1%. D178 closed.
- *Dropped (owner, 2026-12-20).* Fix 4 also built kinds compiled only where used (a kind's `CompiledWhereUsed()`, its dispatch
  cases behind `SLAB_USED_KINDS`, set per path tracer closest hit and per scene, every subset preprocessed; THIN_MEDIUM opted
  in). Those measurements ran with it; it showed no gain, because D178 was D175, and the owner dropped it (§13). The shading code
  measured above is unchanged by the removal.
- *D177.* Unchanged: stochastic's thin-medium pipelines take the driver up to 47.8 s cold (HEAD's 50.3), 0.28 s warm, with no DXC
  compile in either.
- *Gate.* ctest 58 of 58; demo `thin-medium` (all four launches), `program-kinds`, `kind-mix`, `kind-mix-pt` pass, 0 compiles
  (run 20261220_024837); after the removal, ctest 58 of 58, demo `thin-medium`, `thin-medium-pt` and `kind-mix` pass with 0 compiles: the store absorbed every
  shader, so their preprocessed text is what was measured (run 20261220_032013).
- *Open.* D175, D176, D177, D179.

**5. The (a) rows D38, D170 and D175** (profile `pre11_rows_a`, runs 20261220_035544, 20261220_040936, 20261220_041345,
20261220_044652, 20261220_045104, 20261220_045622, 20261220_050007).
- *D38, statics converting to different programs per launch: fixed.* Not the texture overrides. A streamed texture reports a
  predicted format until its header is read (`TextureProcessingManager::PredictedFormat`: BC5 for a compressed normal map), but
  SaveLab's `_n.dds` maps stream as provided, BC3 (D180). SARP's descriptions take the normal decode from `Format()`, so a
  material described early got reconstructed Z (`p_06c237d356aed1e9`) and one described late RGB (`p_d52ca922b1f78111`); the
  bind log (`BR_MATERIAL_PROGRAM_BIND_LOG=1`, one line per content bind with the normal texture's format, shape state and
  channels) showed both for one description across launches (runs 20261220_041345, 20261220_045104). Now a content offer waits
  for its normal texture's shape (`TextureAsset::SourceShapeKnown`, `WhenSourceShapeKnown`, fired by
  `ApplyPipelineSourceShape`, `AdoptPipelineImage` or a terminal failure) and takes the decode from the real format both ways
  (`MaterialManager::NormalizeContentNormalChannels`, W263). Two census launches (run 20261220_045622): 3810 descriptions bound
  to the same program in both, 0 differ; 14 programs each, 0 compiled. SaveLab's BC3 normal maps now decode RGB, as stored.
- *D170, first-use compiles after the SARP preprocess: fixed.* SARP's default is path traced, so the warm-up launch never
  declared the raster-only passes (transmission background, ray-traced subsurface). The warm-up now runs once per renderer
  configuration (`$warmupConfigurations` in `scripts\sarp_mo2_task.ps1`: path traced, raster with stochastic lighting, raster
  with virtual shadow maps, raster with ray-traced shadows and reflections), each declaring its graph's pipelines, which the
  renderer waits for. Full preprocess then SaveLab (run 20261220_041345): 46 programs, 0 gaps; the first launch 209 requests,
  0 compiled; and after the D38 change, 0 compiled (run 20261220_045622).
- *D175, the coverage dispatch's cost per case: measured, owner decision.* Count alone is within the 3% target to 32 cases
  (path tracer +0.2% at 5, +2.7% at 16 and 32; stochastic flat); the cases' weight is not (the demo's five real programs
  +6.1%). Cutover D175 has the numbers and the options. The gate's `coverage-c1/c5/c16/c32` cost cases stay (W262).
- *Harness.* The cost step notes each launch's coverage dispatch case count and reports a pre/post timing whose sides differ
  as not comparable (D179, open until exercised).
- *Gate* (run 20261220_050007). ctest 59 of 59; demo `coverage-program-rays`, `record-list-coverage-rays`, `gltf-extensions`,
  `usd-materials` pass (19 path tracer compiles, `dependency_changed`: this item changed no shader).
- *Open.* D175 (owner), D179, D180.

#### References (researched 2026-12-17)

The owner asked for modern references per feature, of the kind that served the glints (Kemppinen et al., "Evaluating and
Sampling Glinty NDFs in Constant Time", SIGGRAPH Asia 2025, P5b.2) and subsurface (Zhang and d'Eon 2025, above). One
**primary** per feature, with the reason, then alternatives. Costs are as the authors report them, on their hardware.
Consumers: D deferred, St stochastic, F forward/AVBOIT, PT path tracer, H inline-ray hits, IBL. No licence or patent terms
are stated in any paper below; code licences are noted where a repository exists. The stage tables above already carry the
design consequences.

**Two cross-cutting references.**
- **Portsmouth, Kutz and Hill, "OpenPBR: Novel Features and Implementation Details", arXiv 2512.23696 (2025, rev. 2026),
  https://arxiv.org/abs/2512.23696.** The specification's implementation companion, and the SIGGRAPH 2025 Physically Based
  Shading course talk (Kutz). It gives, as formulas: the F82-tint metal and its closed-form albedo (§3.2, eq. 67), coat
  darkening (eqs. 76-84) and roughening (eq. 86), thin film from first principles (appendix E), subsurface's albedo
  inversion (§3.1.2, eqs. 45-50), thin-walled mode (§7), and the *planned* hazy specular (§3.4.1) and retroreflection
  (§3.4.2). Since the library's reference model is OpenPBR, this is the default source for every parameterisation below.
- **Hillaire and de Rousiers, "Unreal Engine Substrate", SIGGRAPH 2023 Advances (in this folder).** For how a shipping
  slab system handles each feature (Slab_Technical_Guide.md summarises it). Facts checked against the deck for this plan:
  anisotropy uses Kulla and Conty's parameterisation with a full tangent frame (2 × octahedral, 32 bits); haze is a second
  GGX lobe with a free weight and a Barla et al. helper; a rough top slab roughens the bottom ("roughness tracking") and
  blurs it by a screen-space Gaussian for refraction; the optically thin medium is a 4D LUT (energy only, no spread).

| Feature | Primary | Alternatives | Why the primary |
|---|---|---|---|
| Anisotropy: sampling | Dupuy and Benyoub, "Sampling Visible GGX Normals with Spherical Caps", CGF 42(8), HPG 2023, https://arxiv.org/abs/2306.05044 | Heitz, "Sampling the GGX Distribution of Visible Normals", JCGT 7(4) 2018 (today's sampler); Eto and Tokuyoshi, "Bounded VNDF Sampling for Smith-GGX Reflections", SIGGRAPH Asia 2023 TC, and Tokuyoshi and Eto, "Bounded VNDF Sampling for the Smith-GGX BRDF", PACMCGIT 7(1), I3D 2024, https://gpuopen.com/download/publications/Bounded_VNDF_Sampling_for_the_Smith-GGX_BRDF.pdf | Same density as Heitz (so pdf and MIS unchanged), exact for anisotropic α, fewer instructions, and it also samples transmission (OP10.9). The bounded variant cuts rejected below-horizon samples on rough reflection; its anisotropic bound is loose by the authors' own account and it does not apply to transmission, so it is measured, not assumed. |
| Anisotropy: energy compensation | Turquin, "Practical Multiple Scattering Compensation for Microfacet Models", ILM 2019, https://blog.selfshadow.com/publications/turquin/ms_comp_final.pdf | Kulla and Conty, "Revisiting Physically Based Shading at Imageworks", SIGGRAPH 2017 PBS course | No paper gives an anisotropic compensation table; both use an isotropic-equivalent roughness, which is what the bake does today. Keep it and record the error on the anisotropy sweep. |
| Anisotropy: IBL | Cocco, Zanni and Chermain, "Anisotropic Specular Image-Based Lighting Based on BRDF Major Axis Sampling", CGF 43(7), Pacific Graphics 2024, https://xavierchermain.github.io/publications/aniso-ibl (code: github.com/iota97/AnisotropyEditor, licence not stated) | The bent-normal trick (KHR_materials_anisotropy sample viewer, Filament); Kt, Heitz, Dupuy and Narayanan, "Bringing Linearly Transformed Cosines to Anisotropic GGX", HPG 2022, https://arxiv.org/abs/2203.11904 (area lights, 8^4 table, for the stochastic/analytic lights rather than IBL) | A drop-in replacement for the bent normal using the same prefiltered probe: taps along the lobe's analytic major axis, mip from its width. About +50% on the specular IBL evaluation, only on anisotropic pixels. No new data, so it suits D, St, F and H's IBL equally. |
| Thin film | Belcour and Barla, "A Practical Extension to Microfacet Theory for the Modeling of Varying Iridescence", SIGGRAPH 2017 (TOG 36(4)), https://belcour.github.io/blog/research/publication/2017/05/01/brdf-thin-film.html, with OpenPBR appendix E as the implementation reference | Kneiphof, Golla and Klein, "Real-time Image-based Lighting of Microfacet BRDFs with Varying Iridescence", CGF 38(7), Pacific Graphics 2019 (IBL: prefiltered first and second moments of the light direction; removes the halos and oversaturation of a mirror-direction film factor on rough surfaces; small cost); Fourneau, Pacanowski and Barla, "Interactive Exploration of Vivid Material Iridescence based on Bragg Mirrors", CGF 43(2), EG 2024 (multi-layer films, later) | Already the model in the code; the gap is where it is evaluated (PT at the sampled half vector, IBL filtered over the lobe). Kneiphof 2019 is the IBL fix if the cheap filtering fails: it costs prefiltered moment channels per probe. |
| Haze | Barla, Pacanowski and Vangorp, "A Composite BRDF Model for Hazy Gloss", CGF 37(4), EGSR 2018 (best paper), https://hal.science/hal-01818666 | OpenPBR §3.4.1's planned `specular_haze`/`specular_haze_spread` (a convex mix with r_h = (1-ξ)r + ξ); Substrate's second lobe | Two GGX lobes with a perceptual mapping that stays reciprocal and energy-conserving; shipped in Unity HDRP's StackLit and Substrate's helper. Its lobes are what OP10.3's `Mix` of two slabs is, so it needs no storage; OpenPBR's naming is adopted for the inputs so a future OpenPBR maps directly. |
| F82 and edge tint | OpenPBR §3.2's F82-tint (from Kutz et al., "Novel Aspects of the Adobe Standard Material", Adobe 2021), with Hoffman, "Generalization of Adobe's Fresnel Model", white paper rev. 1.1, 2023, https://renderwonk.com/publications/wp-generalization-adobe/gen-adobe.pdf, for F90 and the exponent | Hoffman, "Fresnel Equations Considered Harmful", MAM 2019 (the F82 reparameterisation it refines); Gulbrandsen, "Artist Friendly Metallic Fresnel", JCGT 2014 | The model OpenPBR specifies, and with Hoffman's generalisation what MaterialX `generalized_schlick_bsdf` (`color82`, exponent) needs. Albedo closed form (OpenPBR eq. 67); one more split-sum channel. All consumers. |
| Coat effects on the base | OpenPBR §5 (darkening eqs. 76-84, roughening eq. 86) | Weier and Belcour, "Rendering Layered Materials with Anisotropic Interfaces", JCGT 9(2) 2020, https://jcgt.org/published/0009/02/03/ (Belcour 2018's statistical adding-doubling per anisotropy axis; in Unity HDRP); de Dinechin and Belcour, "Rendering Layered Materials with Diffuse Interfaces", PACMCGIT 5(1), I3D 2022, https://arxiv.org/abs/2203.11835 (a rough dielectric over Lambertian, real time) | Closed forms over the existing per-closure chain; no table and no new lobe. The Belcour line moves the base lobe (mean direction and variance after refraction) and is the route for the refracted base lobe and interlayer scattering when Q9 brings them in: it needs the FGD and TIR tables (3D: elevation, roughness, IOR). |
| Sheen in IBL | Zeltner, Burley and Chiang, "Practical Multiple-Scattering Sheen Using Linearly Transformed Cosines", SIGGRAPH 2022 Talks, https://github.com/tizian/ltc-sheen (tables; code licence in the repository) | glTF Sample Viewer: a Charlie-filtered probe plus a LUT channel (Estevez and Kulla 2017's Charlie sheen; KHR_materials_sheen) | Already our model. Its LTC gives the lobe's mean direction and spread in closed form, so one lookup of the existing probe can replace the 8 taps. A Charlie-filtered probe would be a second probe for a different lobe shape. |
| Glints in IBL | Kneiphof and Klein, "Real-time Image-based Lighting of Glints", CGF 2025 (EGSR 2025), https://arxiv.org/abs/2507.02674 (open access, CC BY) | Importance-sampling the glinty NDF with Kemppinen et al. 2025's constant-time sampler and a few low-mip probe taps; Wang, Deng and Holzschuch 2020 (prefiltered, glint probability independent of the environment) | The only real-time method whose glints follow the environment's bright regions. The probe is split into K levels of constant radiance and filtered (2× the probe's memory, filterable per frame); a dual-gated Gaussian approximates the multinomial count. RTX 4090, 4K full-screen plane: smooth 1.5 ms, K = 4 2.4 ms, K = 8 6.3 ms (instruction-cache bound). **Fit risk:** it is built on Deliot and Belcour 2023's binomial counting, not on our Kemppinen NDF; adapting it needs the count of facets in a solid angle from our model (owner Q12). |
| Specular transmission, rough refraction | Walter, Marschner, Li and Torrance, "Microfacet Models for Refraction through Rough Surfaces", EGSR 2007, https://www.graphics.cornell.edu/~bjw/microfacetbsdf.pdf, sampled by Dupuy and Benyoub 2023 | Sforza and Pellacini, "Enforcing Energy Preservation in Microfacet Models", STAG 2022 (compares compensation for dielectrics); KHR_materials_transmission's sample-viewer refraction (raster); de Rousiers et al., "Real-Time Rendering of Rough Refraction", TVCG 2012 (spherical Gaussians against prefiltered maps) | No newer model has replaced Walter's BTDF; the modern part is the sampling and the compensation. Raster refraction stays the screen-space mip chain, as in the glTF viewer and Substrate. Data: dielectric E tables (3D, both sides). |
| Thin-walled, diffuse transmission | OpenPBR §7 (thin-wall dielectric and thin-wall subsurface) | KHR_materials_diffuse_transmission (release candidate, 2025: Lambert BTDF, colour and factor); Substrate's two-sided foliage | The reference model's own definition, which also fixes what `geometry_thin_walled` means for every other input; KHR's is the glTF mapping. Lambert across the surface: no table; IBL is irradiance on -N; the stochastic guide must weigh the back lobe. |
| Thin scattering medium, volume absorption | Substrate 2023 (thin slab over a slab: Beer-Lambert transmission, a 4D table of back-scattered energy) | Bitterli and d'Eon, "A Position-Free Path Integral for Homogeneous Slabs and Multiple Scattering on Smith Microfacets", CGF 41(4), EGSR 2022, https://arxiv.org/abs/2205.00587 (the PT and table reference); KHR_materials_volume and OpenPBR `transmission_depth`/`_color`/`_scatter` (parameters); two-flux Kubelka-Munk (closed form, low tier) | The only shipping real-time treatment. No 2018-2026 paper gives a closed-form finite-slab BRDF/BTDF; the table is built from our own random walk. The blur of what lies behind (Substrate's open "spreading") stays out. |
| Dispersion | KHR_materials_dispersion (2024: dispersion = 20/V_d over the Abbe number V_d; requires volume), with OpenPBR's `transmission_dispersion_abbe_number` | Wilkie et al., "Hero Wavelength Spectral Sampling", CGF 33(4), EGSR 2014 (the PT method; older than the bar but still the standard); Belcour, "Spectral Rendering in a Non-Spectral Renderer", SIGGRAPH 2025 PBS course (fluorescence in RGB; context only) | Defines the IOR per wavelength from the importers' own parameters; hero wavelengths make the PT colour noise manageable. Raster's three taps are the glTF viewer's approach. |
| Subsurface, screen space (no hardware RT) | Xie, Olano, Karis and Narkowicz, "Real-Time Subsurface Scattering with Single Pass Variance-Guided Adaptive Importance Sampling", PACMCGIT 3(1), I3D 2020, https://thisistian.github.io/publication/real-time-subsurface-with-adaptive-sampling | Golubev, "Efficient Screen-Space Subsurface Scattering Using Burley's Normalized Diffusion in Real-Time", SIGGRAPH 2018 Advances, and "Sampling Burley's Normalized Diffusion Profiles", 2019 (blog); Xie and Olano, "Real-time Subsurface Control Variates", I3D 2021; Liang et al., "Efficient Photon Beam Diffusion for Directional Subsurface Scattering", TVCG 31(9) 2025 | **Burley/Golubev is still the screen-space state of the art in shipping engines;** Xie 2020 is the same profile with adaptive per-pixel sample counts from one temporal variance texture, Unreal's implementation (Quadro P4000, 1080p: 1.2-2.8 ms against 4.0-11.9 ms for Golubev's fixed 64 taps at similar PSNR). Zhang and d'Eon cite exactly these three as the current practice. Liang 2025 adds light-view photon-beam samples for back-lit translucency and is the candidate if Q10 ever widens; no public code was found. |
| Subsurface, hardware RT | Zhang and d'Eon 2025 (above) | Werner, Schüßler and Dachsbacher, "ReSTIR Subsurface Scattering for Real-Time Path Tracing", PACMCGIT 7(3), HPG 2024, https://cg.ivd.kit.edu/restir-sss.php (BSSRDF-sampled candidates with spatiotemporal reuse and a hybrid shift; a few ms of SSS passes per frame on an RTX 3070 in its tables; code on the page) | Unchanged: the talk's hybrid is cheaper (one constant ray of overhead) and has a public SDK. Werner 2024 is the alternative if the talk's diffusion term proves too coloured under layered interfaces. |
| Retroreflection | Portsmouth, Raab, Belcour and Liu, "The Minimal Retroreflective Microfacet Model", JCGT 15(1) 2026, https://arxiv.org/abs/2606.08739 | Belcour et al., "BRDF Measurements and Analysis of Retroreflective Materials", JOSA A 2014 (the back-vector it builds on); Chan, "Material Advances in Call of Duty: WWII", SIGGRAPH 2018 | One substitution (v becomes v reflected about n) turns any microfacet BSDF retroreflective, reciprocal and energy-conserving; sampling and energy tables are reused; fitted to measured tapes. It is the model OpenPBR plans and MaterialX's `retroreflective` flag uses. Fits our Frame-extension idea (a transform of the directions), all consumers. |
| Multiple scattering between layers | Belcour, "Efficient Rendering of Layered Materials using an Atomic Decomposition with Statistical Operators", TOG 37(4), SIGGRAPH 2018, extended by Weier and Belcour 2020 | de Dinechin and Belcour 2022; Guo, Hašan and Zhao, "Position-Free Monte Carlo Simulation for Arbitrary Layered BSDFs", TOG 37(6), SIGGRAPH Asia 2018 (the PT reference); Wang et al., "SpongeCake", TOG 2022 (microflake layers, neural fit) | The only real-time family with production use (HDRP StackLit; Substrate's roughness tracking derives from it). It replaces albedo scaling by moments (energy, mean, variance) through the stack, with FGD and TIR tables. Out of OP10 (Q9); recorded so the later investigation starts here. |

**Per consumer.** Every primary above serves all six consumers except: Cocco 2024 and Kneiphof 2025 are IBL only; Xie 2020
is D only (the non-RT path); Zhang and d'Eon is D, St and PT; Walter 2007's refraction is PT, with raster's screen-space
refraction separate. **Storage and the closure contract.** None of the primaries needs payload bytes beyond §11.7's plan:
anisotropy, film, F82 and retroreflection are extensions (Frame, Fresnel, Fresnel, Frame), haze is two closures, coat effects
are formulas over existing fields, and the interior extension carries transmission, the thin medium and subsurface. New
tables: one split-sum channel (F82), the dielectric E tables (OP10.9), the thin-medium table (OP10.5), and 2× probe memory
only if Q12 picks Kneiphof 2025.

**Owner questions (OP10).** Answered by the owner on 2026-12-17: Q1-Q12 all **as recommended** (§13).

| ID | Question | Recommendation (owner 2026-12-17: every question answered as recommended) |
|---|---|---|
| Q1 | Naming: this phase as **OP10 Optical features**, Skyrim content renumbered **OP11** (done in the docs on 2026-12-17), or another name. | As done. |
| Q2 | Make `ANISOTROPY` and `THIN_FILM` built-in kinds, so every host (SARP included) gets them, instead of opt-in through `RegisterGltfExtensionKinds` (W128). The cost is the Fresnel and Frame dispatch compiled into every lighting path. | Built in, once OP10.1 measures the dispatch's cost on SaveLab and finds it under the 1% rule; tiles without extensions already skip it by classification. |
| Q3 | Haze: (a) a `brlib` function over two slabs (no storage, one more closure per hazy pixel); (b) a built-in haze feature of the Slab kind (one payload `float4` and a second IBL lookup); (c) not now. | (a) first; (b) only if OP10.3's measurement shows the second closure costs more than the kind would. |
| Q4 | Subsurface in forward/AVBOIT and inline-ray hits: local fallback only (diffuse with albedo A), or a traced hybrid there too. | Local fallback. Transparent and reflected subsurface surfaces are rare, and the fallback keeps their energy. |
| Q5 | Cost budgets per feature at the demo's resolution: suggested anisotropy and F82 < 1% of lighting, haze one closure, diffuse transmission < 0.1 ms, subsurface hybrid < 1.5 ms and screen-space < 0.5 ms at 1080p on this GPU for a frame half covered by subsurface. | Accept, and hold each stage to its budget, or have the stage report why not. The references' own figures ("References") put anisotropic IBL at about +50% of the specular IBL lookup on anisotropic pixels, and Xie 2020's screen-space SSS at 1.2-2.8 ms at 1080p on a Quadro P4000, so the 0.5 ms budget is plausible on this GPU with adaptive sampling and unlikely with fixed 64-tap sampling (4.0-11.9 ms there). |
| Q6 | Import mappings: which first. OpenPBR and standard_surface for every feature (they are the library's reference models); glTF for transmission, volume, diffuse transmission, dispersion; a `BR_materials_subsurface` glTF extension for fixtures (no Khronos one exists). | All three, OpenPBR first. The `BR_` extension is for the demo's fixtures only. |
| Q7 | Dispersion: lift OP9 Q3's refusal in OP10.9 (path tracer exact by wavelength, raster three taps), or keep refusing. | Lift it in OP10.9. It costs nothing on materials without it. |
| Q8 | References: retake the demo set at the end of each stage that changes its rows (as OP9.5d did), or once at the close-out. | Per stage. Later stages then judge against a reference that already contains the earlier features. |
| Q9 | Other properties: which belong in OP10. Recommended in: F82, the coat's effect on the base, `coat_affect_*`, glints in IBL (W136, via a glint-aware prefilter lookup), Blend coverage in the path tracer. Recommended out (later): retroreflection (Q11), MaterialX `subsurface_bsdf`/`translucent_bsdf` as nodes beyond the surface shaders, rough spatial refraction and interlayer multiple scattering (the slab plan's separate investigations; Belcour 2018 and Weier and Belcour 2020 are where they start). Glints in IBL and sheen in IBL joined OP10.3 on 2026-12-17 (the owner's feature list). | As listed. |
| Q10 | Screen-space subsurface's scope: Burley disc diffusion with VSM-thickness transmission (recommended), or also a screen-space single-scattering approximation. | Burley plus thickness only; the hybrid is the quality path, and the fallback's error is recorded per fixture against the reference. |
| Q11 | Retroreflection: the Minimal Retroreflective Microfacet model (JCGT 2026; v reflected about n before the usual evaluation, the same sampling and energy tables) is cheap and is what OpenPBR plans and MaterialX's pbrlib `retroreflective` flag uses. Add it in OP10 as a Frame-style extension with a `brlib` input and the pbrlib flag where the library lowers those nodes, or leave it until OpenPBR ships it. | Leave it until OpenPBR ships the input: no importer the library lowers carries it today and no content uses it, and the model choice (MRM) is recorded so the later work is small. |
| Q12 | Glints in IBL (W136): (a) Kneiphof and Klein 2025's region-filtered probe and multinomial count, adapted from Deliot and Belcour's counting model to our Kemppinen NDF (2× probe memory; about +0.9 ms for a 4K full-screen glinty plane on an RTX 4090 at K = 4); (b) a few importance-sampled glint directions from Kemppinen's constant-time sampler, each a low-mip probe tap (no new data, noisy, relies on temporal accumulation); (c) keep W136 (smooth lobe in IBL). | (a) as a bounded prototype in OP10.3: first show that the facet count over a solid angle can be had from our NDF; if not, (b), judged by the glint scene's tile statistics against PT; (c) stays the fallback. |

### 11.8 OP11 stages: Skyrim content through the library (planned 2026-12-20)

**Scope.** §11's OP11 row: the Skyrim library, SARP's static and protocol materials through library graphs and OP9.7's
program sets, SARP's cache formats, grass's coat question (OP8 Q1) and identity through OP6b.4's host hook. Planned on
2026-12-20 before any OP11 code, in the form of §11.4, §11.5 and §11.7: starting point, goals, design, stages with gate scope,
owner questions, risks. **The owner was away:** OP11 Q1-Q12 are decided provisionally as recommended (§13) until the owner
reviews them, and OP11.1's grouping changes are provisional too. D38 and D170 were fixed before OP11 (BR 1524b4d1, §11.7
"Pre-OP11 fixes" item 5), so OP11.1 is the census only (done 2026-12-20).

Paths: SARP paths from the SARP root; `BR/` is `BasicRenderer/BasicRenderer/`, `M/` is `BasicRenderer/Plugins/Materials/`,
`NIFLY/` is `BasicRenderer/BRNifly/src/`.

#### 11.8.1 Starting point (2026-12-20, HEAD 6c58328, after the pre-OP11 fixes)

**Static content (NIF).** A NIF reaches a material in four steps; none of them knows the lighting-shader type as a material:
1. *BRNifly* reads the shape's shader block into JSON (`NIFLY/main.cpp:1806` `ReadShapeMaterial`): `shaderType` and
   `shaderTypeName` (the 21 `BSLightingShaderProperty` types, `NIFLY/main.cpp:428`), `shaderFlags1/2` with names, the
   lighting attributes (UV offset and scale, emissive colour and multiplier, environment map scale, alpha, glossiness,
   specular colour and strength, refraction, rim light power, skin tint) and the effect shader's. It writes a USD stage whose
   material is a `UsdPreviewSurface` with **only `opacity`** set (`NIFLY/main.cpp:2265-2276`) and the JSON as `customData`
   (`brnifly:material`, `brnifly:textures`, `brnifly:shader`, `brnifly:alphaProperty`).
2. *BasicRenderer's USD conversion* reads that into a `MaterialDescription` (`BR/src/Assets/Import/USD/USDMaterialConversion.cpp:563`
   `ApplyBrniflyMaterialMetadata`): textures by slot, vertex alpha, parallax (flags 1 bit 11, 28; flags 2 bit 24) as height from
   base alpha, model-space normals, decal and dynamic decal, z-write, two-sided, alpha from the lighting attributes and the alpha
   property. **Not read:** the shader type (only `USDGeometryConversion.cpp:262` reads it, for LOD objects' geometry), glossiness,
   specular colour and strength, emissive, environment map scale, skin tint, refraction. Statics are lit with the description
   defaults for those.
3. *The NIF payload* stores the description (`BR/src/Assets/Import/NIF/NifLoader.cpp:1879` `WriteMaterialDescription`,
   `kPayloadCacheVersion` 56 at `:779`), fingerprinted by `kNifConverterFingerprint` (`BR/CMakeLists.txt:562-617`). D111: the
   `OpenPBRSurface` block is written as raw bytes with three uninitialised padding bytes.
4. *SARP's asset bridge* edits the description after every payload load (`src/RendererHost/Assets/AssetBridge.cpp`, 8,080 lines):
   texture-set overrides (`ApplyStaticTextureOverride`, `:6241`), Community Shaders PBR records
   (`ApplyStaticPBRNifTextureRecord`, `:5642`, `TranslateLegacyMaterialDescriptionToOpenPBR`), parallax height discovery
   (`:5434`), Object Reyes atlas binding and height bake (`:4120`, `:4398`), constant normalisation (`:5409`), provenance
   (`GetOrCreateStaticMaterial`, `:3520`: semantic family). The material is `Material::CreateShared(desc, SarpStatic)`;
   `MaterialManager` lowers it at bind through `BuildMaterialDescriptionGraph` (`BR/src/Integrations/Materials/MaterialDescriptionGraph.h:103`)
   to one call of `br_openpbr_surface` (`M/SlabCore/include/SlabCore/MaterialLibrary.h:77-83`, version 6). The row (flags,
   technique, coverage, UV transform) comes from the description (CS1b moved only graph-sourced rows onto programs).

**Offline.** `SARPPreprocessor` lowers `AssetBridge::StaticMaterialProgramSources()` (`AssetBridge.h:790`) with
`LowerMaterialDescriptions` (normal-decode twins included) and compiles them with `PreprocessMaterialPrograms`
(`apps/Preprocessor/Main.cpp:3831`, `BR/include/BasicRenderer/Assets/ShaderArtifactCompilation.h:65-144`) into the program-set
archive. SARP's own conversion is outside the NIF payload and covered by `SARPContentMaterialFingerprint` (`CMakeLists.txt:965`).

**Dynamic content (protocol).** The plugin fills `MaterialBinding` (`src/Shared/Protocol/SceneProtocol.h:134-181`, schema
`VERSION` 23) in `GatherMaterialBindingsRecursive` (`src/SkyrimPlugin/SceneCapture/SceneStateStore.cpp:957-1055`): texture
paths by `BSTextureSet` slot plus the CS PBR slots, specular colour and strength, specular power as a Blinn-Phong roughness,
alpha, two-sided, model-space normals, parallax (from flags and `GetFeature()`), alpha test and blend; effect shaders give base
colour and two textures. **The shader type is not sent**, and the flags `MATERIAL_BINDING_SKIN`, `HAIR`, `EYE`,
`ENVIRONMENT_MAP`, `GLOW`, `FOLIAGE`, `SNOW`, `DECAL` are declared but never set by the plugin (no writer in
`src/SkyrimPlugin`). The host's `MaterialBridge::BuildMaterial` (`src/RendererHost/Assets/MaterialBridge.h:653-850`) builds a
description from it (CS PBR by texture set, NIF texture or material object), lowered at bind like a static's. Protocol programs
reach the preprocess only through known usage (OP9.7's usage files).

**Terrain and grass.** Terrain is a description with the terrain family that converts to the terrain module's program
(`src/RendererHost/Scene/Terrain/TerrainRuntime.cpp:657`; OD28, OP9.4's two forms). Grass is a contributor with one
`br_openpbr_surface` program (`src/RendererHost/Grass/GrassMaterialProgram.h`), one slab (OP8 Q1 (b)).

**Identity.** OP6b.4 put the identity hook in BasicRenderer's host (`BR/shaders/host/materials/materials_surface.hlsli:36`): it
writes `SARPSurfaceRecordV1` (`include/SARP/RenderModule/Surface.h`) from the row's `MaterialInfo` identity fields, which come
from the description (`sourceMaterialIdentity`, `semanticFamily`, `surfaceFlags`, `diagnosticReason`). The `sarp.surface.*`
names are BasicRenderer's (`BR/src/Pipeline/PipelineState/PSOManager.cpp:161-172`, `BrSurfaceNames.h`).

**What SaveLab content is** (`Materials_Overhaul_Census.md`, 2026-12-08; by mesh structure, not shader type): 3,762 static
meshes, 3,175 materials, 11 programs. Pixels in one frame: base and normal 64.9%, alpha-tested two-sided foliage 18.1%, terrain
8.6%, alpha-tested 1.5%, triplanar 1.4%, 902 small materials 5.6%. By mesh: 43 + 6 parallax, 5 + 1 emissive-textured. OP11.1 took
the census by lighting-shader type ("As built, OP11.1" below); actors, interiors and effects were not sampled then.

**What the library has for it.** `br_openpbr_surface` (base, coat, fuzz, cover, occlusion, parallax through `br_parallax_uv`,
displacement, object triplanar, registered kinds), brlib's MaterialX functions as checked-in node tables
(`M/libraries/brlib/brlib_ng.mtlx`, `M/SlabCore/include/SlabCore/MaterialLibraryFunctions.h`), the glTF library as the model of a
"library call plus arguments" source (`GltfMaterialArguments`, `MaterialLibrary.h:332`, `BuildGltfMaterial` `:475`, stored in
the glTF scene cache, `kSceneCacheMaterialVersion` 12), graph sources with rows from programs (`MaterialGraphSourceKind`,
`BR/include/BasicRenderer/Assets/Material.h:28-57`), and every OP10 optical feature (diffuse transmission, subsurface, haze,
anisotropy, thin film, F82).

#### 11.8.2 Goals and exit criteria

From §11's OP11 row, §9's SARP bullet and §11.1's OP11 additions:
- **The Skyrim library:** one function per lighting-shader type; vertex colour and vertex alpha as inputs; multilayer parallax
  a real `Layer`. `AssetBridge` and the protocol path call it.
- **SARP's static and protocol materials through library graphs** and OP9.7's program sets; the static path lowers offline
  (caches store the source, the preprocessor compiles the set).
- **SARP's cache formats** moved to the source form, versions and fingerprints bumped (both `AGENTS.md`s).
- **Grass** opts into a coat only if its content wants one (OP8 Q1).
- **Identity** through OP6b.4's host hook, filled from SARP's lowering.

**Exit (the close-out's full gate):** every SaveLab static and protocol material renders through a Skyrim library graph (count
of description-path rows for Skyrim content: 0, every exception a W row); cache trees cold against warm as SARP's
`docs/preprocessing.md` "Verifying a change" describes, NIF payloads byte-identical between runs (D111); SARP's identity readers
(`surface.pick`, protocol readback) unchanged in output; warm SaveLab and demo launches compile nothing after their preprocess,
protocol materials included; each Skyrim function has a demo fixture judged in deferred, stochastic, forward and the path
tracer; costs per stage within the 3% rule or recorded with the owner's acceptance.

#### 11.8.3 Design

#### 11.8.3.1 The Skyrim library

**Shape.** Like the glTF library: an argument block (`SkyrimMaterialArguments`) filled by importers, a builder
(`BuildSkyrimMaterial(arguments)`) whose graph calls exactly one function per material (its coalescing family), and the
functions written in MaterialX (`skyrim_*.mtlx`) and compiled to checked-in node tables by the existing tool
(`MaterialsLibraryFunctions`), so no consumer links MaterialX at run time (OP9 Q1).

**Where** (Q3): a library beside brlib in the materials plugin, `M/libraries/skyrim/` (MaterialX documents and their node
table) with a small C++ target (`ORGMaterialsSkyrim`: the argument block, its serialization, `BuildSkyrimMaterial`) that
depends on SlabCore only. BasicRenderer's NIF importer, SARP's asset bridge and protocol path, and Community Shaders' ORG fork
(OD31's first user, a Skyrim renderer) link it. The generic module stays free of Skyrim (an audit like
`MaterialsModuleOwnBoundaryAudit` keeps "skyrim" out of SlabCore and `ORGMaterials`).

**Arguments** (one POD-like block, written field by field):
- `shaderType` (the 21 types), `shaderFlags1`, `shaderFlags2`, the alpha property (blend, test, threshold), two-sidedness;
- textures by `BSTextureSet` slot (diffuse, normal, glow/skin/detail, height/parallax, environment, environment mask,
  multilayer/inner, backlight/specular) and the CS PBR slots (RMAOS, displacement, features 0/1, emissive), each with its UV
  set and transform (per slot: W158's form);
- the lighting attributes (UV offset and scale, emissive colour and multiplier, environment map scale, alpha, glossiness,
  specular colour and strength, refraction strength, rim and back light power, subsurface rolloff, skin and hair tint,
  multilayer parallax's inner thickness, refraction scale, inner layer scale and envmap strength, eye cubemap scale);
- the CS PBR record (roughness and displacement scale, specular level, subsurface, coat, fuzz, glint, projected glint),
  when the material is a True PBR one;
- SARP's additions as SARP fills them: displacement range and the Object Reyes atlas binding, height-from-diffuse-alpha;
- an **identity block** (source material identity, semantic family, surface flags, diagnostic reason) that is row metadata,
  not graph input.

**Functions** (Q1). Every function shares one base subgraph, `skyrim_base` (diffuse times vertex colour when the vertex-colour
flag is set; tangent-space or model-space normal; the specular mask from the normal map's alpha; glossiness to roughness by the
`LegacySkyrimExponent` convention SARP already defines; specular colour times strength as the dielectric F0 scale; emissive
colour times multiplier; vertex alpha into opacity when the flag says so). Then, by type:

| Function | Types | Adds | First? |
|---|---|---|---|
| `skyrim_default` | DEFAULT, TREEANIM, LODOBJECTS, LODOBJECTSHD, DISMEMBERMENT, and any type not built yet (counted, never silent) | the base; back/soft/rim lighting flags as diffuse transmission (Q8), weighted by the soft-light map in slot 2 when bound (OP11.1: 35% of SaveLab's placed shapes); decal flags as row traits, as today | OP11.2 (as a re-expression of today's lowering), OP11.4 (Skyrim inputs) |
| `skyrim_parallax` | PARALLAX, PARALLAXOCC, and any type whose arguments carry SARP's height (OP11.1: SaveLab's parallax is all SARP's, none from a NIF) | `br_parallax_uv` on the height slot; Object Reyes displacement when SARP sets it | OP11.4 |
| `skyrim_glow` | GLOWMAP | emissive from the glow texture times colour and multiplier | OP11.4 |
| `skyrim_pbr` | any type with CS's True PBR flag or record | RMAOS, coat, fuzz, glint, subsurface (W208) | OP11.5 (moved from OP11.4 by OP11.1's census, provisional: SaveLab has no CS PBR content) |
| `skyrim_envmap` | ENVMAP | specular weight from the environment mask times scale (the cubemap texture itself is not sampled; Q7) | OP11.4 (moved from OP11.5 by OP11.1's census, provisional: SaveLab's second type) |
| `skyrim_multilayer_parallax` | MULTILAYERPARALLAX | a real `Layer`: the inner layer under a dielectric cover with thickness and refraction scale | OP11.5 |
| `skyrim_snow` | SNOW, MULTIINDEXSNOW | the snow sparkle as a glint over the base | OP11.5 |
| `skyrim_skin` | FACE, SKINTINT | tint, subsurface from the subsurface map and rolloff (OP10.6) | OP11.5 |
| `skyrim_hair` | HAIRTINT | tint; anisotropic specular along the tangent (OP10.1) | OP11.5 |
| `skyrim_eye` | EYE | a coat over the iris base | OP11.5 |
| `skyrim_land` | MULTITEXTURELANDSCAPE, LODLANDSCAPE, LODLANDSCAPENOISE, MULTITEXTURELANDSCAPELODBLEND | none: terrain stays the terrain module's program (OD28); the function name maps onto it | (exists) |
| (not built) | CLOUD; `BSEffectShaderProperty` | stay on the description path, each a W row (decals and effects deferred by the owner, 2026-12-14) | — |

The order follows SaveLab's content: the default and alpha-tested foliage carry 83% of the pixels, and OP11.1's census puts
98.8% of placed shapes on DEFAULT, then ENVMAP, GLOWMAP and MULTILAYERPARALLAX at 0.2% each. Parallax is SARP's height on
default-type statics. CS PBR has no SaveLab content and moved to OP11.5 (provisional). The actor types (skin, hair, eye) are
protocol content and need OP11.3 first.

**Program count.** Structure (which slots are bound, alpha mode, two-sidedness, flags that add nodes) is program identity;
every number is an instance value; animatable values (UV offset and scale, emissive multiplier, alpha) are dynamic inputs with
the material constant as default (OP0 findings, "three slot classes"). An absent optional slot coalesces onto the family's
maximal member, as `br_openpbr_surface`'s do. So each function has a small closed set of members, which the preprocess can
enumerate (§11.8.3.5).

#### 11.8.3.2 The NIF payload's material source (Q2)

The payload stores the **library call**: a source kind (`Skyrim`), the function's version and the argument block, written field
by field (D111 fixed by construction). Not a graph table: a graph in every payload ties the payload to
`kMaterialGraphSerialVersion`, so a serialization change would turn every warm SARP run cold (1,763 s cold in OP9.7b), and the
program-set archive already holds each program's graph. `kPayloadCacheVersion` 56 to 57.

The argument block is filled where BRNifly's JSON is read: the shared stage conversion (`USDMaterialConversion.cpp`,
`ApplyBrniflyMaterialMetadata`), so a USD stage with BRNifly metadata gets the same source (W139). BRNifly must export what
the arguments need and it does not today (backlight power, subsurface rolloff, the multilayer parallax and eye attributes, the
texture slots' UV sets): `NIFLY/main.cpp` gains them. Both are converter sources, so the NIF fingerprint moves (one payload
rebuild, about 75 s plus the 108 s pack, per converter change).

#### 11.8.3.3 Rows onto programs (Q4)

A Skyrim material becomes a graph source (`MaterialGraphSourceKind::Skyrim`, `Material::CreateFromGraphSource`): flags,
technique, two-sidedness, coverage and its UV set, the texture streaming set and the proxy's arguments come from the graph
(`DeriveMaterialRowTraits`, as for glTF since CS1b). The source's `row` description keeps only the identity (name, identity
block) and is what `ToCacheDescription` returns. This retires W158 and W160 for Skyrim content (each read's own UV set and
transform). SARP's edits after payload load (texture-set overrides, CS PBR records, parallax height discovery, the Object Reyes
atlas) move from descriptions onto the argument block: they become small, ordered, deterministic edits of slots and values
(D38 was not the overrides but the normal decode read from a predicted texture format; fixed before OP11, D180 open.)

The micromap bake (`src/RendererHost/Preprocessing/OpacityMicromapBake.cpp`) reads the program's coverage row instead of the
description's; its identities change once (D21 is watched).

#### 11.8.3.4 Protocol (dynamic) materials (Q5)

The protocol carries the argument block: `MaterialBinding` gains the shader type, both flag words and the lighting attributes
the plugin can read from `BSLightingShaderMaterialBase` and its subclasses (`BSLightingShaderMaterialEnvmap`, `...Glowmap`,
`...Parallax`, `...MultilayerParallax`, `...FacegenTint`, `...HairTint`, `...Eye`, `...Snow`), and the plugin fills the
`MATERIAL_BINDING_*` family flags it declares today. Schema 23 to 24, both sides in one commit (SARP `AGENTS.md`), the v23
adapter kept as v22's is. `MaterialBridge` fills the same `SkyrimMaterialArguments` and calls the same builder, so a placed
static and the same mesh as an actor part lower to the same program.

#### 11.8.3.5 Program sets: no compiles for protocol content (Q6)

Dynamic content is not in the static scene the preprocess walks, so today it compiles on first use unless a launch recorded it
(known usage). OP11 closes that: the preprocess compiles every member of each Skyrim function's closed set (§11.8.3.1: maximal
members by alpha mode, two-sidedness and structural flags), so any protocol material binds a compiled program. The set's size is
reported per function (`slab.report`), and a member count above a budget (proposed: 64 per function) is a design defect, not
a reason to compile on demand.

#### 11.8.3.6 Identity and the host hook (Q9)

The identity block travels with the source to the row (`MaterialInfo` identity fields), and BasicRenderer's hook
(`materials_surface.hlsli`) writes it unchanged. So SARP's identity is filled by SARP's lowering (the row's "OP11 additions"),
and `surface.pick` answers are compared pre and post in every stage that touches sources. The `sarp.surface.*` names stay in
BasicRenderer: moving them is SARP polish (BasicRenderer names SARP in 106 files; the names are a separate cleanup, W row).

#### 11.8.3.7 Grass (Q10)

Skyrim's grass has no coat; grass keeps its one-slab contributor program. OP8 Q1's item closes as "content wants none". The
grass program stays `br_openpbr_surface` (it has no lighting-shader type).

#### 11.8.3.8 Cache formats, versions, fingerprints

| What | Change | Where |
|---|---|---|
| NIF payload | source kind and Skyrim arguments, field by field; `kPayloadCacheVersion` 57 | `NifLoader.cpp` |
| USD material manifest | BRNifly-sourced materials store the Skyrim source; `kManifestVersion` 17 | `USDMaterialCache.h:35`, `.cpp` |
| NIF and USD fingerprints | the Skyrim library's C++ and BRNifly's export join `_br_import_shared_files` | `BR/CMakeLists.txt:562` |
| `SARPContentMaterialFingerprint` | the Skyrim library's builder and node table | `CMakeLists.txt:965` |
| Scene protocol | schema 24 | `SceneProtocol.h` |
| Program-set archive | no layout change; every SaveLab program identity changes once (OP11.4 on) | none |
| Library function versions | `kSkyrimLibraryVersion` per function, as `kOpenPBRSurfaceVersion` | the new library |
| Terrain material cache, grass caches, CLod containers | unchanged (CLod's appearance identity hashes textures, not the material's source form: verified by the cache-tree compare) | none |

Docs: SARP `docs/preprocessing.md` (material sources, the table above), both `AGENTS.md`s ("Import cache identity", "Changing
serialized formats").

#### 11.8.3.9 Open rows retired by OP11

| Row | How |
|---|---|
| W139 | BRNifly-sourced USD materials get the Skyrim source (OP11.2). |
| W158 | Skyrim rows come from programs, per-slot transforms included (OP11.2); glTF's proxy keeps its row until the description path goes. |
| W160 | The program's coverage row carries each read's UV set (OP11.2). |
| W208 | `skyrim_pbr`'s subsurface (CS PBR records) and `skyrim_skin` lower subsurface (OP11.5). |
| W138 | USD displacement: built from the network's displacement once Skyrim displacement comes from programs (OP11.4); if that is more than a small change, its exit is restated for a later USD stage. |
| D111 | Fixed with OP11.2's payload change. |
| D38, D170 | Fixed before OP11 (pre-OP11 rows (a), 2026-12-20; plan §11.7 "Pre-OP11 fixes" item 5). |
| D175 | Accepted provisionally (option (c), §13); measured at OP11's coverage case counts in OP11.4; split in OP11.6 only if the 3% rule fails. |

#### 11.8.4 Stages

Each stage's gate is scoped to what it touches (handoff §3); launches compile on demand and stay few and small; the full gate
runs once, at OP11.7. SaveLab means the census and terrain poses, raster with stochastic lighting, r20.

| Stage | Scope | Files likely touched | Gate scope | Exit |
|---|---|---|---|---|
| **OP11.1** Census | D38 and D170 were fixed before OP11 (pre-OP11 rows (a), BR 1524b4d1), so OP11.1 is the census only: shader type, flags and attribute use over SaveLab's NIF set, read offline from the NIFs, weighted by mesh and by placement. No code, no look change. | none (a scratch script) | None: nothing in the tree changes. | The census table recorded here and Q1's order confirmed or amended by it. **Done 2026-12-20** ("As built, OP11.1"). |
| **OP11.2** The source switch (the riskiest; identical images) | The library skeleton (`M/libraries/skyrim/`, `ORGMaterialsSkyrim`, the argument block and its serialization, `BuildSkyrimMaterial`) with one function whose body **is today's lowering**: arguments to `OpenPBRSurfaceArguments` to `br_openpbr_surface`, so program identities do not change. BRNifly metadata to arguments in the shared conversion (W139); NIF payload 57 and USD manifest 17 store the source, field by field (D111). Rows from programs (`MaterialGraphSourceKind::Skyrim`; W158, W160). SARP's edits on arguments (overrides, CS PBR, height discovery, Object Reyes), `StaticMaterialProgramSources` returning graph sources; the identity block to the row. | new `M/libraries/skyrim/*`, `M/CMakeLists.txt`; `Material.h/.cpp`, `MaterialDescriptionGraph.*`, `MaterialManager.cpp`, `NifLoader.cpp`, `USDMaterialConversion.cpp`, `USDMaterialCache.*`, `BR/CMakeLists.txt` lists; `AssetBridge.*`, `SarpStaticMaterialVariant.h`, `OpacityMicromapBake.cpp`, `apps/Preprocessor/Main.cpp`, `CMakeLists.txt:965` | Library CPU tests (round trip of the argument block; `BuildSkyrimMaterial` equal to the description lowering's graph for every SaveLab source, by identity); ctest; SARP preprocess twice (cold for payloads, then warm) and the cache-tree compare (payloads byte-identical, no CLod or terrain file rewritten); SaveLab census and terrain pre,post: **program identities, program and row counts, objects and picks identical**, images within the HDR noise floor, `EvaluateMaterialGroupsPass` flat. No demo launches (BasicRenderer content has no BRNifly material; the USD fixtures' manifests are checked by `usd-materials` only if the manifest version moved its rows: one narrowed launch). | Every SaveLab static is a Skyrim graph source; nothing visible changed; W139, W158, W160, D111 closed. **OP11.2a (the library skeleton) done 2026-12-20; OP11.2b (the switch) open** ("As built, OP11.2"). |
| **OP11.3** Protocol materials | Schema 24 (shader type, flags, attributes, family flags set); the plugin's gather (`SceneStateStore.cpp`) and `MaterialBridge` onto the argument block and builder; the closed program set per function in the preprocess (§11.8.3.5). Still today's lowering, so no look change. | `SceneProtocol.h`, `SceneStateStore.cpp`, `SceneTypes.h`, `MaterialBridge.h`, `apps/Preprocessor/Main.cpp`, SARP protocol tests | ctest (protocol layout tests, `SARP*`); SaveLab census pose pre,post: dynamic materials' rows and picks identical, **0 compiles on the post side's first launch after its preprocess, with the usage files deleted first** (proves the closed set, not known usage). | Protocol materials lower through the library and compile nothing at first use. |
| **OP11.4** The Skyrim inputs, first functions (look changes) | `skyrim_base` with Skyrim's inputs; `skyrim_default` (with Q8's transmission for back/soft-lit foliage and its slot-2 map), `skyrim_parallax` (Object Reyes displacement from the program's displacement output; W138 if small), `skyrim_glow`, `skyrim_envmap` (moved here by OP11.1, provisional). Demo fixtures: a `skyrim-library` scenario of MaterialX documents calling each function on synthetic textures (no game assets in BasicRenderer). D175 measured at SaveLab's coverage case count after the change. | the library's MaterialX and node table, `BuildSkyrimMaterial`; `Scripting/Scenarios/Materials/` (new scenario), the fixtures script; `MaterialDescriptionGraph.cpp` only if W138 is taken | Library f64 reference against WARP per function (existing harness); demo `skyrim-library` in deferred, stochastic, forward and path traced, raster against PT; SaveLab census and terrain pre,post (looks change: judged by program counts within the expected set, picks' identity fields identical, no new error signatures; images reviewed, then **references retaken once** at the end); cost: SaveLab `EvaluateMaterialGroupsPass`, deferred and stochastic passes against pre, and the `coverage` cost case only if the coverage dispatch's case count grew (D175). | Statics lit by their Skyrim inputs; SaveLab references retaken; costs recorded against the 3% rule. **OP11.4a done 2026-12-20** ("As built, OP11.4": default, parallax and glow; the shader part carried, schema 24; SaveLab references retaken, D181 closed, D175 measured). OP11.4b open (W278-W280). |
| **OP11.5** The other functions | `skyrim_pbr` (W208's CS PBR half; moved here by OP11.1, provisional), `skyrim_multilayer_parallax` (a real `Layer`), `skyrim_snow`, `skyrim_skin` (subsurface; W208's other half), `skyrim_hair`, `skyrim_eye`; their demo fixtures. | the library; the `skyrim-library` scenario | Library reference and WARP per new function; demo `skyrim-library` narrowed to the new rows (all four consumers); SaveLab census pose only if it shows the multilayer parallax ice or the snow icicles (OP11.1 found 17 and 3 models in the r20 set, 0.2% of placements); no SaveLab check for CS PBR or the actor types (none in SaveLab: its launches are static-scene runs without the game, so no protocol content), which are judged on the demo fixtures. | Every type in Q1's table has a function or a W row. **OP11.5a done 2026-12-20, uncommitted** ("As built, OP11.5": multilayer parallax, snow, skin, hair, eye; SaveLab look unchanged, references kept). **OP11.5b done 2026-12-20** (`skyrim_pbr`, the CS PBR closed set; W274 retired, D184 closed; D193 decided (a)). |
| **OP11.6** Costs (conditional) | Only if OP11.4 or OP11.5 fails the 3% rule: D175's split of the coverage dispatch (per bin or per instance class), or the function's own cost (register pressure: the handoff's §9 traps). Skipped otherwise, with the measurement as its record. | `ClodHostRayThrough` and the coverage dispatch's generator | The `coverage` and `rtshadow-slab` cost cases and SaveLab pre,post timing. | Within the rule, or the owner's acceptance recorded. **Not needed, 2026-12-20** ("As built, OP11.6"). |
| **OP11.7** Close-out | The count of description-path rows for Skyrim content (0, or each a W row); grass's OP8 Q1 item closed; docs (plan §11.8 "As built", SARP `docs/preprocessing.md`, both `AGENTS.md`s, the handoff for what follows); the full gate (`scripts/gates/full.json`): cache trees cold against warm, every demo scenario, SaveLab both poses, ctest, 0 compiles after preprocess. | docs; `scripts/gates/op11_*.json` | The full gate. | §11.8.2's exit criteria. **Done 2026-12-20** ("As built, OP11.7": run 20261220_185955; D196-D198 and W297 open). |

**Order.** OP11.1 first (done). OP11.2's identical-image gate is meaningful because two launches now agree (D38) and compile
nothing (D170), both fixed before OP11. OP11.2 is the riskiest (formats, rows, SARP's edits, identity all move) and the most enabling, so it is built with no
look change, as OP10.4 was. OP11.3 may run beside OP11.4 after OP11.2 (they share only the builder). Looks change from OP11.4
on, so SaveLab's references are retaken at the end of OP11.4 and OP11.5, not per function.

#### As built, OP11.1 (the census; 2026-12-20)

**Method.** Offline, with nothing launched. The set is the 1,852 NIFs a SaveLab r20 launch loaded
(`build/SARP_static_scene_benchmark_assets.csv`, 2026-12-12; the `#sarp-tree-wind-v1` variants folded into their NIF). That is
5,213 shapes. They were read from the host's BSA extraction cache (`%TEMP%\SARP\ResourceCache\BSAExtract`). SaveLab today is
vanilla plus Creation Club: load order 80, no MO2 mod enabled, no loose meshes in `Data`, and no Community Shaders PBR
records loaded. Each placement weight is the number of `stream=1` placements of the model within 20 cells of Tamriel
(-5, 2), from `SARPGameDataDump --find-exterior-grid`: 158,638 placed shapes over 1,335 models. LOD models have no
placements of their own. A scratch script reads each NIF's block sizes and parses only the shapes, `BSLightingShaderProperty`
(type, both flag words, the lighting attributes), `BSEffectShaderProperty`, `NiAlphaProperty` and texture sets (bound slots).
It is not in the tree. Pixel weights are the 2026-12-08 census's ([Materials_Overhaul_Census.md](Materials_Overhaul_Census.md)).

| Lighting-shader type | Shapes | Models | Placed shapes |
|---|---:|---:|---:|
| DEFAULT | 5,034 (96.6%) | 1,807 | 156,722 (98.8%) |
| ENVMAP | 72 (1.4%) | 50 | 327 (0.2%) |
| GLOWMAP | 50 (1.0%) | 44 | 315 (0.2%) |
| MULTILAYERPARALLAX | 22 (0.4%) | 17 | 294 (0.2%) |
| MULTIINDEXSNOW | 3 | 3 | 8 |
| `BSEffectShaderProperty` | 13 (0.2%) | 10 | 49 |
| No shader property | 19 | 10 | 923 (0.6%) |
| The other 16: PARALLAX, PARALLAXOCC, SNOW, FACE, SKINTINT, HAIRTINT, EYE, TREEANIM, LODOBJECTS, LODOBJECTSHD, CLOUD, DISMEMBERMENT, the land types | 0 | 0 | 0 |

LOD meshes are DEFAULT shapes with `LOD_OBJECTS` set: 1,408 shapes. Terrain is not NIF content.

| Over the 5,181 lighting shapes | Shapes | Placed shapes |
|---|---:|---:|
| Alpha test | 943 (18.2%) | 72,048 (45.7%) |
| of it with vertex alpha | 483 | 58,254 (81% of the tested) |
| Alpha blend | 4 | 8 |
| Two-sided | 257 (5.0%) | 59,580 (37.8%) |
| Vertex colours | 4,230 (81.6%) | 155,017 (98.3%) |
| Vertex alpha | 832 (16.1%) | 73,447 (46.6%) |
| Specular | 3,125 (60.3%) | 74,306 (47.1%) |
| Soft lighting (174 DEFAULT shapes with a soft-light map in slot 2: trees, plants) | 185 (3.6%) | 54,811 (34.8%) |
| Back lighting / rim lighting | 14 / 10 | 82 / 71 |
| Decal (all also dynamic decal) | 372 (7.2%) | 9,066 (5.8%) |
| Skinned | 55 | 24,197 (15.3%) |
| Emissive colour non-zero | 70 | 516 |
| UV offset or scale not identity | 5 | 17 |
| Bound slots: glow/skin 265, height 0, environment 93, environment mask 27, inner layer 22, backlight 21 | | |
| None or almost none: model-space normals, both parallax flags, multi-index snow flag, greyscale palette, CS PBR, refraction (1 shape) | 0 | 0 |

There are 42 distinct structures, counting type, alpha test, blend, two-sided, vertex alpha, soft lighting and bound slots
0-7. DEFAULT has 24, ENVMAP 8, GLOWMAP 6, MULTILAYERPARALLAX 3 and MULTIINDEXSNOW 1, well inside §11.8.3.5's budget of 64 per
function.

**What it changes (provisional, owner away).**
- *Q1's order, amended.* `skyrim_envmap` moves to OP11.4 and `skyrim_pbr` to OP11.5. SaveLab has no CS PBR content and no
  PARALLAX-type NIF. Its 49 parallax meshes (Census.md) get their height from SARP's import, on DEFAULT shapes. So
  `skyrim_parallax` stays in OP11.4, selected by SARP's height as well as by type. After the move, OP11.4's functions cover
  every SaveLab lighting placement except the multilayer ice and the snow icicles (0.2%).
- *`skyrim_default` carries the visible Skyrim inputs.* Soft lighting with its slot-2 map is on 35% of placed shapes (the
  trees and plants), so Q8's transmission is OP11.4's largest look change and its largest cost risk. Vertex colours are on
  98% of placed shapes. Decals (5.8%) keep their flags as row traits.
- *Vertex alpha in coverage is common.* 81% of the alpha-tested placements also carry vertex alpha (coverage class 3). The
  risk table's "vertex alpha in coverage is measured before it ships" is the common case, not a corner. D175's acceptance (§13) assumes texture alpha tests of similar
  weight, so OP11.4 measures it with vertex alpha in.
- *Actors.* SaveLab launches stream statics from the plugins without the game, so they carry no protocol materials. The skin,
  hair and eye functions and OP11.3 are judged on demo fixtures and protocol tests. A game-connected check is an owner question.

#### As built, OP11.2 (done 2026-12-20: OP11.2a and OP11.2b)

OP11.2 proved too large for one session, so it is split at a buildable, gate-passing point: **OP11.2a** (the library skeleton)
and **OP11.2b** (the switch itself), both done. Nothing a launch runs changed in OP11.2a: images, program identities and caches
cannot move, so its gate is build and ctest (profile `scripts/gates/op11_2.json`, run below).

**OP11.2a, as built.**
- *Where* (Q3 (b)): `M/libraries/skyrim/`, target `ORGMaterialsSkyrim` (alias `ORGMaterials::MaterialsSkyrim`) on SlabCore
  only, namespace `slab::mg::library::skyrim`, header `MaterialsSkyrim/SkyrimMaterial.h`. BasicRenderer links it publicly.
  `MaterialsModuleOwnBoundaryAudit` now also refuses "skyrim" in SlabCore and `ORGMaterials` (it scans `include/`, `src/`,
  `shaders/`, `SlabCore/`; the library is outside them).
- *The block* (`SkyrimMaterialArguments`): `name`; the **shader part** (`ShaderInputs`: property kind (lighting, effect, none),
  the 21 types, both flag words, the alpha property, the nine texture-set paths, `LightingAttributes` with every attribute of
  §11.8.3.1's list); the **surface part** (`SurfaceInputs`, below); the **identity block** (`IdentityBlock`: source identity,
  semantic family, surface flags, diagnostic reason). Written field by field (`WriteSkyrimMaterialArguments`, magic and
  `kSkyrimArgumentsVersion` 1, every field, no padding: D111's form by construction); a read fails on another version, a short
  or long buffer or an out-of-range enum.
- *Adjustment to §11.8.3.1 (provisional, W264):* the arguments carry a **surface part** that §11.8.3.1 did not name: the
  description lowering's own inputs (OpenPBR values, the legacy F0 and emissive, resolved texture reads with file, colour space,
  channels and UV set, the height, displacement, atlas and triplanar choices, the transparency policy, the UV transform).
  SARP's edits after payload load (texture loads, sibling probes, CS PBR records, atlas bakes) produce exactly these values, not
  Skyrim inputs, and OP11.2 must equal today's lowering byte for byte. So `skyrim_default`'s OP11.2 body
  (`SkyrimSurfaceArguments`, then `BuildOpenPBRSurface`) reads only the surface part, and the shader part is stored and unread.
  OP11.4's `skyrim_base` moves the value computation onto the shader part (glossiness, specular colour and strength, emissive),
  and the surface part shrinks to what a host resolves. The CS PBR record's raw fields are not in the block yet: its effect is in
  the surface part's values; the raw record joins with `skyrim_pbr` (OP11.5, a `kSkyrimArgumentsVersion` bump).
- *Functions:* `SkyrimFunctionFor` maps type and inputs to §11.8.3.1's table (a host height selects parallax on any type, PBR
  values select `skyrim_pbr`) and reports `built` (always `skyrim_default` in OP11.2) and `fallback`, for the host to count.
  `kSkyrimDefaultVersion` is `kOpenPBRSurfaceVersion`. No MaterialX document yet: the per-type functions and their `skyrim_*.mtlx`
  node tables arrive in OP11.4 and OP11.5.
- *Host names (W265):* the body names BasicRenderer's parallax and displacement inputs as literals.
- *The bridge:* BR's `SkyrimArgumentsFromDescription` (`MaterialDescriptionGraph.h`) fills the block from a finished
  description with the lowering's own slot rules (it refuses terrain, a registered kind and additional textures).
- *Tests:* `SkyrimMaterialTests` (round trip of a block with every field set, rejects, the function table, the build);
  `MaterialDescriptionGraphTests` "skyrim": 415 descriptions (the corpus and a 400-material sweep) written and read back as a
  block build a graph byte-equal to `BuildMaterialDescriptionGraph`'s (`SerializeMaterialGraph`), with the same texture files and
  identity; 6 refused (kinds, terrain).

**OP11.2b, as built** (provisional choices marked; owner away):
- *The source kind* (`Material.h`): `MaterialGraphSourceKind::Skyrim`, the block in `MaterialGraphSource::skyrim`. Made by
  `Material::CreateSkyrimShared(desc, family, shader)`: the bridge fills the block from the finished description (the shader
  part from the caller, else defaults), `CreateShared` makes the material, and its description becomes the source's `row`.
  A description the bridge refuses (terrain, a registered kind, additional textures) stays a description material, counted.
  `CreateFromGraphSource` hands a Skyrim source to it. `MaterialDescriptionRow(programSource, graphSource)` names the row a
  coverage or offer reads.
- *Provisional: the row stays the description (W266).* `ToCacheDescription` rebuilds the description from the fields as for a
  description material (the plan's trap: never the identity row), `SetBaseColor` edits the row and bridges again, coverage and
  the micromap bake read it (`ContentMaterialCoverage` treats a Skyrim row as description coverage), so micromap identities do
  not move. W158 and W160 stay open, tied to W266.
- *Provisional: the technique stays the description's (W267).* The program's row traits (`DeriveMaterialRowTraits`) are
  compared with `PickTechnique` for every material and the difference counted (`Material::SkyrimCounts`): over SaveLab's 41.6k
  static materials 4958 differ, all of the seen ones alpha-tested materials that `PickTechnique` draws two-sided (raster 0x3)
  and the traits one-sided (0x1). The flag-only traits (vertex alpha, decal bits, z-write) are not in the program yet. The
  owner decides the alpha-test sidedness rule; OP11.4 joins the flag traits.
- *Bind* (`BuildMaterialGraphSourceGraph`): each surface read's file binds to the run's asset (colour space from the asset),
  `baseAlphaVaries` from the asset's alpha, then `BuildSkyrimMaterial`. The normal decode follows D38's rule:
  `MaterialManager` waits for a Skyrim source's normal texture shape and sets `reconstructZ` from the real format.
- *Converter:* NIF payload 57 writes the description, then the source (0 description, 1 Skyrim and the block); a read keeps
  the shader part and makes the material again through `CreateSkyrimShared`. `OpenPBRSurface` is written up to its last field
  (D111 closed by construction: no padding bytes). USD manifest 17 stores a Skyrim source; a BRNifly mesh prim's material is a
  Skyrim source with the shape's shader part (`ReadBrniflySkyrimShader`; W139 closed). BRNifly exports `softLighting` and
  `textureClampMode`; `kSkyrimArgumentsVersion` 2 adds `softLighting` (W268: Fallout 4 fields and what PyNifly does not expose
  stay default). `Material.h` and the library join `_br_import_shared_files`.
- *SARP:* `AssetBridge::GetOrCreateStaticMaterial` makes every static material through `CreateSkyrimShared` after the edit
  chain (W269: default shader part). The preprocessor lowers the graph sources too (`LowerMaterialGraphSources`, normal twins
  in both decodes) and prints the counts. **Provisional: `StaticMaterialIdentity` stays at schema 23:** no layout SARP stores
  changed, and a bump would only turn every recipe cold; the bump moves to the stage that carries the shader part through the
  recipe (OP11.4). The library joins `SARPContentMaterialFingerprint`. The micromap bake is unchanged (above).
- *Test switch:* `BR_TEST_SKYRIM_SOURCE_OFF=1` makes the bridge refuse everything, so every Skyrim source falls back to the
  description path in one build and one cache generation (`SkyrimArgumentsFromDescription`; the file is in no runtime cache's
  fingerprint). The gate's SaveLab pre side now takes `--pre-env`.
- *Gate* (profile `op11_2b`): build and ctest 60/60 (runs 20261220_062118, 20261220_064845). SARP preprocess cold (payload
  rebuild, 452 s, run 20261220_060915: 0 gaps, 0 failed compiles, Skyrim sources 41592, fallbacks 0) then warm (run
  20261220_061859): cache trees identical, 100333 files, except `preprocess/merge_regions.bin` (the manifest's build
  statistics; every region reused). HEAD's host cannot read payload 57 (its pre side re-converts and loses 1552 merged meshes,
  run 20261220_062118), so pre,post is an **A/B of one build**: the pre side with `BR_TEST_SKYRIM_SOURCE_OFF=1` (run
  20261220_064348, after a payload regeneration with the source on, run 20261220_064225): census and terrain objects 17049 =
  17049, programs 13 = 13, rows 5311/5312 and 5307/5310 (D90's load-order spread), all 9 picks match, EvaluateMaterialGroupsPass
  within 3%, terrain captures differ from each other no more than two launches of one side do (lit HDR mean 1e-5, 3.6% of
  pixels). Program identity sets equal (runs 20261220_063018 and 20261220_063105). A preprocess and census with the switch on
  both sides (runs 20261220_063741, 20261220_063859) give the same counts.
- *Found:* the census counts moved from the old reference (16873 objects, 15 programs, 3814 rows) with this payload
  generation, independently of the Skyrim source (the switch's runs above): **D181**, open. The preprocess's program count
  varies between runs of one build (48, 46, 45) with its known-usage inputs; not a defect of this stage.

#### As built, OP11.3 (OP11.3a and OP11.3b done 2026-12-20)

OP11.3a carries the argument block over the protocol and measures the closed set; it does not compile the set, because the
measurement shows §11.8.3.5's assumption is wrong (below). Images cannot change: protocol materials still lower through
today's description, and SaveLab launches carry no protocol materials.

- *Schema 24* (SARP `SceneProtocol.h`, both sides): `MaterialBinding` gains `MaterialShaderSource shader` at its end: property
  (none, lighting, effect), shader type (CommonLib's `Feature` numbering, as the library's), both flag words, the alpha
  property's flags and threshold, UV offset and scale, emissive colour and multiple, alpha, glossiness, specular colour and
  strength, refraction, soft lighting, rim and back light, subsurface rolloff, envmap scale, skin and hair tint, the
  multi-layer parallax attributes and the eye's cubemap scale. Defaults are the library's (`DefaultMaterialShaderSource`).
  The v23 adapter copies the old prefix and sets the defaults, as the v22 adapter now also does. The plugin
  (`SceneStateStore.cpp` `GatherShaderSource`) fills it from `BSLightingShaderProperty` and its material subclasses, and sets
  the family flags it declares: vertex colour, envmap, glow, decal, snow, skin, hair, eye and foliage (foliage from
  `kTreeAnim`, provisional: W271). The family flags enter the protocol materials' identity (`surfaceFlags`), not any shader.
- *Host:* `RuntimeMaterialBinding` carries the shader source; `MaterialBridge::BuildMaterial` makes a Skyrim source
  (`CreateSkyrimShared(desc, SarpProtocol, &shader)`) with `ProtocolShaderInputs` as the shader part. Texture slots map onto
  the library's NIF-order slots by identity (provisional: W270). The program equals the description's, as for statics
  (W266/W267 hold here too).
- *The closed set, measured.* `ProtocolMaterialProgramSet` (SARP, in `SARPContentMaterialFingerprint`) enumerates every
  description the bridge can make for protocol content, offline (`MaterialBridge::DescribeProtocolMaterialOffline`, synthetic
  texture paths), lowers each and identifies its program with BR's new `IdentifyContentProgram`
  (`ShaderArtifactCompilation.h`: the program and family-maximal hashes the archive would key, without compiling). The test
  `ProtocolMaterialSetTests` reports, with today's lowering (`br_openpbr_surface`, `skyrim_default`):

  | Set | Bindings | Graphs | Do not compile | Programs (members) | Family maximals | Time |
  |---|---|---|---|---|---|---|
  | Legacy (alpha cases × diffuse × normal kind × glow × height kind) | 960 | 1600 | 0 | 180 | 54 | 0.2 s |
  | Community Shaders PBR (record kind × slots × 16 optional maps × 32 value structures) | 25600 | 49152 | 2688 | 1576 | 576 | 15 s |

  §11.8.3.5 assumed structure is a few bits per function and absent slots coalesce, with a budget of 64 per function. Neither
  holds today: each absent optional file slot of `br_openpbr_surface` is a distinct member (the runtime coalesces a row onto
  a live family parent, but the member is still compiled), so legacy content alone is 180 members over 54 maximals, and
  Community Shaders PBR's value-driven structure (subsurface, coat, fuzz, glint, tinted F0) multiplies past any budget.
  Which form the closed set takes is **D182**, decided provisionally in OP11.3b (below).
- *Found:* a Community Shaders PBR material with a displacement map does not compile, opaque or not (`StageViolation`:
  `ND_br_parallax_uv` read by the coverage slice): **D183**. Statics with such maps would hit it too; SaveLab has none. Fixed in OP11.3b.
- *Preprocessor:* `SARP_PROTOCOL_PROGRAM_SET=report` prints both sets' counts; `=compile` adds the legacy set's 180 members to
  the content compile. Off by default in OP11.3a; OP11.3b replaces it (below).
- *Gate:* `op11_3` (build and ctest; SaveLab, demo and cost steps skipped, nothing they render changed), run
  20261220_071314: build PASS, ctest 61/61.
- *OP11.3b (2026-12-20), D182 decided provisionally (owner away):* (b) for legacy protocol materials, adapted; (c) for
  Community Shaders PBR until OP11.5.
  - *Bind policy.* A protocol material from a legacy record (no texture set, no NIF texture:
    `MaterialBridge::ProtocolBindsFamilyMaximal`) is a Skyrim source with `bindFamilyMaximal` (`MaterialGraphSource`; a bind
    policy, not identity or serialized). `MaterialManager::CompileContentProgram` keeps the member's own program when the
    archive holds it (`ProgramSourceStore::Archived`), so content that binds an exact program today keeps it; otherwise it
    compiles the member with `ContentMaximalProgramOptions` (options `content-maximal`): SlabCore `CompileOptions::familyMaximal`
    turns every absent optional family input into a placeholder (bound to the neutral texture, as a family parent's row is),
    and accepts the result only if family and coverage class are unchanged, else it keeps the member (a warning).
  - *Coverage stays.* A placeholder for `base_color_file` or `opacity_file` makes the coverage slice read a texture, moving a
    canonical (class 1) masked or blended member to bakeable (class 2), a different coverage pass. So those two inputs carry
    `FamilyOptionalInput::coverage` and stay absent in non-opaque materials: the superset is the largest family member with
    the same coverage class, not always the family maximal. Equivalence (the superset's reference output equals the member's
    for every argument) is checked in `MaterialLibraryTests` `TestFamily`; images are equal by construction.
  - *The set.* `ProtocolMaterialProgramSet` now also lowers what each legacy case binds: legacy 1600 graphs, 0 gaps, 180
    members, **78 bound programs** (18 opaque family maximals, 60 coverage-preserving supersets of masked and blended members),
    0 family or coverage mismatches. 78 is over the 64 budget: **D184**. Community Shaders PBR: 0 gaps (D183 fixed), 1824
    members over 672 maximals, 832 bound if it took the same policy; it does not yet (W274).
  - *Preprocess:* SARP's content compile includes the 78 by default (`SARP_PROTOCOL_PROGRAM_SET`: `off` leaves them out,
    `report` prints both sets); BR's preprocess compiles options `content-maximal` like `content`.
  - *D183 fixed:* `br_openpbr_surface` states coverage 1 for an opaque surface with parallax and a coat or fuzz; the root
    coverage was read through the coat and fuzz `Weight` nodes at the marched coordinate (W273: fixed in the library, not
    the slice analysis).
  - *0-compile check:* a fixture, not a game-connected run (W272). `SARP_TEST_PROTOCOL_FIXTURE=1` places one rock-pile object
    per bound legacy program (and every third member) in front of the SaveLab camera, its bindings' materials made offline
    (`MaterialBridge::AddOfflineMaterial`); gate pose `protocol-fixture` deletes known usage before each launch and fails the
    post side on any compile or with no family-maximal bind. The pre side runs `BR_MATERIAL_BIND_FAMILY_MAXIMAL=0` (members).
  - *Gate:* profile `op11_3b`. Run 20261220_074150: build PASS, ctest 71/71, preprocess PASS (123 programs, 0 gaps; cold, the
    fingerprints changed); its fixture did not apply (the free-camera benchmark path never set the fixture's camera; fixed).
    Run 20261220_080528 (build, deploy, census and protocol-fixture, pre,post,pre,post): census counts equal pre and post,
    `EvaluateMaterialGroupsPass` post 1.093/1.059 ms within pre 1.078/1.061 (statics bind exactly as before); protocol-fixture
    post 0 compiled, 0 compiles logged, 74 objects over 52 bound programs (the fixture takes the first normal-decode twin, so
    52 of the 78), 65 family-maximal binds, twice. The pre side (members, known usage deleted) never settles inside 90 s: it
    compiles each member's pipelines on first use, which is the defect D182 removes. Run 20261220_081757 repeats the fixture
    pose with the same result. So the cost of a superset against its member is not measured (W275); the fixture's 65 maximal
    binds put the pass at 1.056-1.109 ms against 1.059-1.093 ms without them. The census post side's FAIL is against the
    stale reference (objects 16873, load-order table numbers), the same as every launch since OP11.2.

#### As built, OP11.4 (OP11.4a and OP11.4b done 2026-12-20)

OP11.4a makes the Skyrim library read the shader part. Choices marked *provisional* were taken with the owner away (§13
"OP11.4a choices").

- *Functions as mappings (W276, provisional).* `skyrim_default`, `skyrim_parallax` and `skyrim_glow` are built, each one
  `br_openpbr_surface` call over `SkyrimSurfaceArguments`, not MaterialX node tables: D182's family-maximal supersets need
  `br_openpbr_surface`'s family. Selection (`SkyrimFunctionFor`): by type for a lighting shader part; the glow-map flag on
  DEFAULT selects `skyrim_glow`; a host's height selects `skyrim_parallax` (as before); every other type lowers as the default,
  counted. `ShaderInputs::property` now defaults to None ("none known": the type is not read, the surface part alone lowers).
- *`skyrim_base` (provisional values).* For a lighting shader part without CS PBR (`SkyrimSurfaceArguments`):
  - roughness, with the specular flag and no roughness texture: `clamp((2 / (glossiness + 2))^0.25, 0.02, 1)` (the Phong
    exponent's Beckmann alpha, `sqrt(2 / (n + 2))`, as perceptual roughness, its square root). Without the flag the surface
    part's values stay (Skyrim draws no highlight then; ours keeps a dielectric one);
  - F0, with the specular flag: `clamp(0.04 * specularColor * specularStrength)` per channel;
  - emission: own-emit, a GLOWMAP type or the glow-map flag give the emissive colour times its multiple, with the slot-2
    glow texture only for a glow map; otherwise none (the description's emissive is dropped: BRNifly's slot 2 is not a glow map
    on other types, D185);
  - sides (W267's rule, provisional): the NIF's double-sided flag, or a blend. A lighting Skyrim source takes its program's
    technique (`Material::CreateSkyrimShared`), so sides reach the row and the path tracer. Raster still draws every
    alpha-tested program two-sided (W277): SaveLab's post launches count 355-356 rows whose raster key differs from the
    material's two-sided bit, 0 before.
- *Carrying the shader part (W269 retired).* `MaterialDescription::skyrimShader` (BR) holds it through a host's edits; it is
  not written with the description (the payload and the USD manifest store it in the Skyrim source; BR `AGENTS.md`).
  SARP's `BuildStaticMaterialCacheKey` appends its bytes (`WriteSkyrimShaderInputs`) and `STATIC_MATERIAL_SCHEMA_VERSION` is
  24. Test switch `BR_TEST_SKYRIM_SHADER_OFF=1` drops the shader part (the gate's pre side: OP11.3's lowering of the same
  payloads).
- *Fixed on the way:*
  - **D185**: BRNifly's texture slots were read in the engine's TXST order (slot 3 as glow, slot 4, the environment cubemap,
    as height with displacement). Now NIF order (`ApplyBrniflyTextureSlot`): slot 2 the glow map (cleared unless the type or
    flags say glow map), slot 3 the height, slots 4 and 5 nothing. SARP's TXST overrides were already right.
  - **D186**: a content row whose generated program is the proxy's (a blended untextured surface under the path tracer) waited
    for ever: the commit skipped pending bindings on the proxy program. They go live like any other now.
  - **D187**: BRNifly USD shapes never became Skyrim sources in BasicRenderer: the material's preview surface, which the
    network reader also accepts, won over the shape's metadata, and the whole-asset assembly's stored rows were the preview
    surface's (no BRNifly textures). The shape's Skyrim source now comes first (`ResolveMaterialForMesh`,
    `AppendWholeAssetAssemblyCaches`), and the extractor applies BRNifly's metadata to the stored rows. Opened **D188**
    (`CarriesBrniflyMetadata` misses BRNifly's nested key form).
- *Deferred to OP11.4b (W278, W279):* vertex alpha in coverage (census: 1,071 placements on 59 non-decal, non-tree shapes;
  the host's vertex colour has no alpha), `skyrim_envmap` (the slot-5 mask), Q8's soft-light transmission with the slot-2 map,
  the normal map's alpha as specular mask, the decal flags as row traits. Vertex colours stay on.
- *Demo `skyrim-library`* (`SkyrimLibrary.cs`, fixtures from `make_fixtures.py skyrim_library`: BRNifly-style USD rows with
  the shape's shader and texture metadata on synthetic textures). Rows `base`, `same` (twin), `default` (no specular; gloss 80;
  gloss 512 tinted, strength 3; own emit), `glow` (GLOWMAP; DEFAULT with the glow flag; slot 2 without it; GLOWMAP with a black
  colour), `parallax` (the flag on the diffuse's alpha; PARALLAX and PARALLAXOCC with a slot-3 height; normal only), `alpha`
  (test one-sided; test double-sided; test with vertex alpha; blend 0.5). Deferred, stochastic and path traced (no forward
  mode). Judged raster and stochastic against path traced per row (`check_skyrim_library`), with emitters, one-sided alpha
  tests and the blend recorded, not judged (`SKYRIM_RECORDED_SPHERES`, W277: emitters add light that the ratio-to-base metric
  does not scale; the own-emit sphere's added light is 0.619 raster and 0.620 path traced). The slot-3 height spheres show no
  relief in either mode: an explicit height goes to the Object Reyes atlas route, which the demo does not displace (W280); the
  base-alpha sphere exercises the parallax branch.
- *Looks, judged by eye on crops and by metrics:* glow spheres glow (texture times colour) and the other two do not; the two
  specular spheres show the broad (gloss 80) and the sharp tinted (gloss 512) highlights; the own-emit sphere is orange; path
  traced and raster agree on all judged spheres (err 0.016-0.018 against a bound of 0.051). SaveLab terrain, shader part off
  against on (same build and payloads; runs 20261220_092200 and 20261220_090735): mean relative luminance difference 3.75%,
  6.2% of pixels over 10%, all on static rocks and boulders (terrain, grass and trees unchanged), frame luminance -2.7%. Rock
  highlights are a little softer and cooler; nothing looks broken.
- *SaveLab references retaken once* (backup of the old set: `build/materials_gate/reference_backup_op11_4a_20261220`):
  census objects 17049, programs 16, rows 3813; terrain 17049, 16, 3811 (runs 20261220_092301, 20261220_092557). Rows vary by
  3 between launches of one build (3810-3814). **D181 closed**: the counts it saw after OP11.2b (programs 13, rows about 5310)
  no longer appear; the +176 objects are in both sides of one-build A/Bs since OP11.2b, so they come from the payload
  generation, not material code; the retake records them.
- *D175 at OP11.4a's content:* SaveLab binds 559 alpha-tested rows, all class 1 (canonical), 0 programmable, on both sides; its
  logs show no coverage dispatch cases (only the displacement dispatch, over 2 programs). Option (c) holds: the case count does
  not grow with Skyrim content while alpha tests stay class 1. Vertex alpha in coverage (W278) would make them class 3; measure
  again then. `EvaluateMaterialGroupsPass` post against pre: census -0.7%, terrain +1.6% (within 3%).
- *W275* (superset cost) not measured: OP11.4a did not change the protocol set's form, and the measurement needs a cold
  member preprocess (not cheap). *W270* stays open: it needs the game; OP11.4a reads flags and attributes, not slots, from the
  shader part. *W138* not taken (no displacement change).
- *Preprocess:* 135 programs (OP11.3b: 123): sides and glow emission are program structure, so OP11.4a adds program variants.
- *Gate:* profile `op11_4a` (build `all,BasicRendererDemo`; `all` does not build the demo exe, which the demo launches run).
  Run 20261220_090735 (deleted by a later ad-hoc run's pruning; its log is quoted here): build, ctest 71/71, deploy, preprocess
  (cold, 364 s), demo 3/3, SaveLab pre,post counts and picks match, failing only against the old reference (D181). Final run
  **20261220_092750** (KEEP), against the retaken references: 26 of 26 PASS. Captures for the look review: runs
  20261220_093614 (demo) and 20261220_092200 (terrain pre side).
- *OP11.4b (open at OP11.4a's end):* W279's list, W278 if SaveLab shows the difference, W280, then SaveLab's references again at
  OP11.5's end.

OP11.4b builds the rest of OP11.4's inputs. Choices marked *provisional* were taken with the owner away (§13 "OP11.4b choices").

- *`br_openpbr_surface` structure (SlabCore `MaterialLibrary`):* `specularWeightTexture` (a scalar map) and
  `specularWeightFromNormalAlpha` (the normal map's alpha, read from the normal's own texel, as `1 + amount * (alpha - 1)` with
  `specularWeightNormalAlphaAmount` a value) multiply the dielectric F0;
  `subsurfaceColorFromBase` and `subsurfaceColorTexture` colour a thin-walled subsurface. All are structure added only when asked,
  so existing programs keep their identity and `kOpenPBRSurfaceVersion` is unchanged. Skyrim's argument block is version 3.
- *Specular mask (provisional):* with the specular flag, the normal map's alpha multiplies F0 (Skyrim's convention). The read
  is structure wherever a Skyrim shape has a normal map, its amount a value (1 with the flag, 0 without), so the flag does not
  split programs: with the flag as structure SaveLab bound 24 programs (16 before) and `EvaluateMaterialGroupsPass` rose by up
  to 5.9% on census; as a value, 18 programs and +0.3% to +0.5%.
- *`skyrim_envmap` (Q7, provisional):* built. F0 times the clamped environment-map scale, times the slot-5 environment mask where
  one is bound (it then replaces the normal-alpha mask), else the normal-alpha mask. No cubemap is read (W281): the reflection is
  the renderer's.
- *Q8 soft-light transmission (provisional, off by default):* BasicRenderer setting `skyrimSoftLightTransmission` (env
  `SARP_SKYRIM_SOFT_LIGHT_TRANSMISSION`; SARP `docs/preprocessing.md`). On a soft-, rim- or back-lit shape: thin-walled diffuse
  transmission, weight `clamp(softLighting)` with the soft flag, else 0.5; colour the base times the slot-2 soft-light map. Rim
  power, back-light power and the slot-7 mask are not read (W282).
- *Decal flags as row traits:* `SkyrimRowFlagsFor` (the shader part's vertex-alpha, z-write, decal and dynamic-decal flags) sets
  the description's `brnifly*` traits in `Material::CreateSkyrimShared`; the shader part wins over the description's own.
- *Carrying the maps:* `MaterialDescription::skyrimTextures` (`softLight`, `environmentMask`), written by both serializers (NIF
  payload 58, USD manifest 18). BRNifly import: slot 5 is the environment mask; slot 2 on a soft/rim/back-lit, non-glow shape is the
  soft-light map. SARP loads both itself (`MaterializeStaticMaterialTextures`), keys them (`STATIC_MATERIAL_SCHEMA_VERSION` 25).
  A TXST override does not reach either (W283; W270 now leans to the NIF's slot order, see its row). The protocol program set
  does not enumerate the new structure (W284).
- *Fixed on the way:* **D188** (`CarriesBrniflyMetadata` accepts the nested `brnifly` key). **W280** closed: the shader metadata
  is read before the texture slots, so the parallax flags chose the diffuse's alpha as height before slot 3 was bound, and the
  explicit height was never read; slot 3 now wins (`ApplyBrniflyTextureSlot`), and an explicit height no longer marks geometric
  displacement (parallax, as the engine draws it; Reyes stays the host's opt-in). The `parallax` row's spheres 1-2 show relief,
  path traced agreeing (err 0.010).
- *Not taken:* **W278** (vertex alpha in coverage): not built, so SaveLab cannot show its difference; its 1,071 placements
  (59 shapes) are few, and building it makes alpha-tested coverage programmable (D175's cost); stays open. **W138**: not needed for W280, restated for a later USD stage. Found:
  **D189** (`alphaIsAllOpaque` never written), **D190** (raster sparkles on a flat-normal specular sphere, predates OP11.4b),
  **W285** (BasicRenderer's normal processing drops alpha, so the specular mask has no effect in the demo; SARP keeps it).
- *Test switch:* `BR_TEST_SKYRIM_4B_OFF=1` (the gate's pre side) drops the new reads (envmap lowers as default, no masks, no Q8)
  on the same payloads.
- *Demo `skyrim-library`:* rows `masks` (specular with the normal-alpha mask; ENVMAP with a slot-5 mask, scale 4; ENVMAP with the
  normal-alpha mask, scale 2; the plain specular reference) and `soft` (soft 0.6; soft with the slot-2 map; back-lit; none), with
  the setting on. The soft row is recorded, not judged (as W203: closed spheres; raster/path traced to base 0.81:0.75,
  0.83:0.61, 0.88:0.80). Looks by eye on crops: the envmap mask's bands brighten F0 where set; the soft spheres shade flatter
  and the mapped one shows orange where unlit; the normal-alpha spheres match their switch-off launch (W285).
- *SaveLab, setting off (judged by eye on crops and by metrics):* terrain pre against post (runs 20261220_100417 and
  20261220_104849, whose post captures agree to 0.26%): mean relative luminance difference 4.9%, 13.6% of pixels over 10%, frame -4.9%, all on
  static rocks: their grey sheen goes and the mossy, olive albedo shows (the masks cut the highlight, as Skyrim draws them).
  Terrain, grass and trees unchanged. Programs 16 to 18 in both poses; objects, rows and picks match.
  `EvaluateMaterialGroupsPass` post against pre: census +0.3%, +0.4%; terrain +0.1%, +0.5% (runs 20261220_104849,
  20261220_110558).
- *Q8 on (`--post-env SARP_SKYRIM_SOFT_LIGHT_TRANSMISSION=1`, run 20261220_102043, measured while the specular flag was still
  structure):* programs 34, 26 compiled on first use (the
  preprocess ran with it off). Conifers go dark blue-grey (frame -1.9% against off, 5% of pixels over 10%): their diffuse energy
  moves to a transmission lit from behind. Cost against the off launches: census about +11%, terrain about +3%. Kept off.
- *SaveLab references retaken* (backup of the old set: `build/materials_gate/reference_backup_op11_4b_20261220`): the
  references and the terrain captures from two post launches (`--update-reference --update-captures --sides post,post`, run
  20261220_110300): census objects 17049, programs 18, rows 3812; terrain 17049, 18, 3810-3813. Rows still vary by a few between
  launches.
- *Gate:* profile `op11_4b` (pre side `BR_TEST_SKYRIM_4B_OFF=1`). Run **20261220_104849** (KEEP, demo captures kept): build,
  ctest 71/71, deploy, preprocess (196 programs, 0 failed), demo 3/3 and its judging, SaveLab pre,post counts, picks and
  timings pass; it fails only against the pre-OP11.4b references (terrain lit-hdr 5.4%, the judged look change). The demo's
  first launch after the change compiled 40 programs on first use (94.6 s, over the 60 s budget once; the next launches compile
  none). Final SaveLab check against the retaken references: run **20261220_110558** (KEEP), 11/11 PASS. Also kept: 20261220_100417
  (the first gate, SaveLab look), 20261220_101735 (a timing sample), 20261220_102043 (Q8 on), 20261220_102955 (demo with the
  switch on, D190).

#### As built, OP11.5 (OP11.5a done 2026-12-20; OP11.5b done 2026-12-20, uncommitted)

OP11.5a builds the five legacy functions; OP11.5b builds `skyrim_pbr` and compiles the CS PBR closed set. Choices marked
*provisional* were taken with the owner away (section 13 "OP11.5a choices", "OP11.5b choices").

- *`br_openpbr_surface` (SlabCore `MaterialLibrary.cpp`), new structure only when asked (`kOpenPBRSurfaceVersion` stays 6,
  existing identities kept):* an inner layer under the base colour (`OpenPBRSurfaceArguments::innerLayerTexture`, scale,
  depth, refraction): the base becomes `mix(base.rgb, inner.rgb, 1 - base.a)`, the inner texture read at
  `uv * scale + depth * (v.t, v.b) / max(|v.n|, 0.05) - depth * refraction * (m.t, m.b)` (v the view in the tangent frame, m
  the mapped normal), Skyrim's multilayer parallax. The volumetric subsurface takes its colour from the base and a texture
  as the thin-walled one does, and the SUBSURFACE extension's colour is that port. MaterialLibraryTests cover both.
- *The Skyrim library (`kSkyrimArgumentsVersion` 4: `SurfaceInputs::innerLayer` slot 6, `backlight` slot 7):*
  `SkyrimFunctionFor` builds every function but `skyrim_pbr` and `skyrim_land`. Each maps onto the surface (W276):
  - `skyrim_multilayer_parallax`: the inner layer (depth = thickness / 1024, the refraction scale, the inner UV scale) under a
    coat (weight = the envmap strength clamped, IOR 1.31, roughness from glossiness with the specular flag, else 0.1).
  - `skyrim_snow` (SNOW, MULTIINDEXSNOW): the sparkle as a glint (density 2e7, micro-roughness 0.02).
  - `skyrim_skin` (FACE, SKINTINT): the SKINTINT tint; a volumetric subsurface (weight = the rolloff, else 0.5; colour =
    base times slot 2's map; radius 3.7, 1.4, 0.7 mm: W289); slot 7 as the specular map in place of the normal's alpha.
    Q8's soft-light transmission does not apply to skin.
  - `skyrim_hair` (HAIRTINT, the shader type, not the strand hair plugin): the hair tint; anisotropy 0.8 rough along u.
  - `skyrim_eye`: a coat (weight = the eye cubemap scale clamped, IOR 1.376, roughness 0.02) masked by the environment mask.
- *Plumbing:* `MaterialDescription::skyrimTextures` gains `innerLayer` and `backlight` (NIF payload 59, USD manifest 19,
  SARP static schema 26); BRNifly USD slots 6 and 7 bind them, and slot 2 is kept as the soft-light/subsurface map on FACE
  and SKINTINT too. Protocol materials carry none of the Skyrim-only maps (W286); BRNifly and the NIF payload reader do
  not export the multilayer, hair-tint and eye attributes (W287). Test switch `BR_TEST_SKYRIM_5A_OFF=1` maps the five
  types to `skyrim_default` and drops the two new slots (the gate's pre side).
- *Tests:* SkyrimMaterialTests `TestFunctions5a`; MaterialsCodegenGpuTests gains the five functions (WARP against the f64
  reference: surface error about 1e-6). ctest 71/71.
- *Demo (`skyrim-library`, 13 rows; rows multilayer, snow, skin, hair, eye, four spheres each):* judged by eye on crops
  (deferred, stochastic, path traced) and by raster against path traced: run 20261220_113634, every row within the bound
  (multilayer err 0.048 of 0.051, the closest; skin 0.025; hair 0.021; snow and eye under 0.03). The first launches after the
  change compiled 16 programs on first use (63 s, over budget once) and caught deferred skin before it settled (D191, closed,
  not reproduced). The upscaled comparison (reported only) would fail on the eye row.
- *SaveLab (look unchanged, references kept):* programs 18 to 21 in both poses (the multilayer and snow statics take their
  functions); objects 17049, rows and picks match. Terrain capture against the OP11.4b references: lit-hdr mean_rel 0.177%
  (noise 0.169%), so not retaken. The census pose has no capture; its three new programs are not judged by eye.
  `EvaluateMaterialGroupsPass` post against pre: census +0.8%, terrain +1.5% (run 20261220_114642); the full gate's single
  census sample read +4.1% (run 20261220_113634), taken as noise against the second sample.
- *Gate:* profile `op11_5a` (pre side `BR_TEST_SKYRIM_5A_OFF=1`). Run **20261220_113634** (KEEP): build, ctest 71/71, deploy,
  preprocess (203 programs, 0 failed, 260 s cold: payload 59), pre-snapshot, demo 3/3 and its judging pass; it fails only on
  the census timing sample (+4.1%) and D60's intermittent publication error. SaveLab rerun **20261220_114642** (KEEP,
  census and terrain): 10/10 PASS. Also kept: 20261220_112428 (D191's evidence, logs and crops only).
- *OP11.5b, `skyrim_pbr` (`kSkyrimArgumentsVersion` 5: `SkyrimMaterialArguments::pbr`, the raw CS PBR record,
  `CommunityShadersPbrInputs`: texture set or NIF patch, its values and flags, glint, the material object's).* A record
  selects and builds `skyrim_pbr` (without one, PBR values still fall back to the default). It maps onto the surface (W276):
  base colour and the RMAOS reads from the surface part; roughness = the record's roughness scale (clamped 0.04 to 1, times
  RMAOS red); F0 = its specular level (the legacy tint leak dropped); the coat (a texture set's strength, colour, roughness,
  specular level as IOR, the base's F0 relative to it) and fuzz (weight, colour) with feature maps 0 and 1 (rgb the colour,
  alpha the weight: one packed read of one file, present or absent, through `br_openpbr_surface`'s new opt-in
  `absentCoatColor`/`absentFuzzColor` and `coatWeightInColorAlpha`/`fuzzWeightInColorAlpha`); the subsurface (a texture set's
  opacity and colour, a NIF patch's behind its flags; volumetric at the default radius, W291); the glint (the material
  object's when it renders, else the record's, moment matched as before). The material object's other values and the
  inner-layer displacement offset are carried, not read (W290).
- *Structure (D182 (c), D193; provisional):* `SkyrimPbrStructure::Exact`, the default, builds the coat, fuzz and subsurface
  where the record weights them or binds their map. `Full` (always built, weights as values) brings the closed set to 48
  programs but costs a plain material 2.1x EvaluateMaterialGroups, +0.5 ms deferred shading, the subsurface passes and 3.6x
  PathTrace (gate cost case `skyrimpbr`, run 20261220_122823): far over the 3% rule, so it is a test switch
  (`BR_TEST_SKYRIM_PBR_FULL=1`). Under Exact `skyrim_pbr`'s closed set is 384 bound programs, over the 64 budget (D193,
  owner to decide).
- *D193 (b), runtime gates (tested 2026-12-20 at the owner's request; Exact stays the default):* generator 20 evaluates a
  zero-weight layer's closure (a `Weight` node's subtree) and an extension absent at zero weight (subsurface) inside a branch
  on the material constant that zeroes it; instances closing different gates get separate evaluation bins (one pipeline per
  program, a bin per gate mask), the row record carries the mask and the path tracer's reorder hint includes it. On the
  `skyrimpbr` panel (runs 20261220_155301, 155609, 155828: Full without gates / with gates / Exact) shading and the subsurface
  passes are recovered (DeferredShading 2.09 / 1.56 / 1.57 ms; subsurface 1.37 / 0.007 / 0.007), material evaluation and
  path tracing are not (EvaluateMaterialGroups 2.63 / 2.39 / 1.49; PathTrace 29.4 / 33.0 / 9.5): the program's shape and its
  path-tracer transmission build are static. Kept on (ungated programs unchanged), switch `BR_TEST_NO_RUNTIME_GATES=1`;
  `MaterialsFormEmissionAt` skips the emission fold when no live closure emits (exact). Numbers, batching and images: Cutover
  D193; D195 (Full without gates never settles in `skyrim-library`).
- *The closed set (W274 retired, D184 closed):* CS PBR protocol materials bind the family maximal like legacy ones, and the
  SARP preprocess compiles both sets by default, counted per function (`ProtocolMaterialProgramsByFunction`):
  `skyrim_default` 30, `skyrim_parallax` 48, `skyrim_pbr` 384. Counted per function the legacy 78 fit (D184 closed). A CS
  binding without diffuse, normal and RMAOS lowers as legacy (W292). SARP `ProtocolMaterialSetTests` checks each function
  against 64 (`skyrim_pbr` up to its measured 384).
- *Plumbing:* `MaterialDescription::skyrimPbr` (NIF payload 60, USD manifest 20, SARP static schema 27; the static key carries
  the record's bytes). SARP sets it from the texture-set override, the NIF texture record and protocol bindings; USD reads
  `brnifly:communityShadersPbr` (BasicRenderer's key; BRNifly does not write it yet, W294). Fixed D192: slots 6 and 7
  (OP11.5a's inner layer and back-light map) were never bound at run time. Test switch `BR_TEST_SKYRIM_5B_OFF=1` drops the
  record (the gate's pre side).
- *Tests:* SkyrimMaterialTests `TestPbr` (selection, values, Exact and Full structure, the packed feature maps) and the
  round trip with a full record.
  SARP `ProtocolMaterialSetTests` registers the built-in extension kinds as the renderer does (without the subsurface kind
  it undercounted `skyrim_pbr` at 192). ctest 71/71.
- *Demo (`skyrim-library`, 15 rows; rows `pbr` and `pbr2` from `make_fixtures.py`'s `pbr_shape`, and MaterialBaselines.cs
  layout `skyrimpbr`, a fullscreen CS PBR panel, for the cost case):* judged by eye on crops and raster against path
  traced. The USD fixture first drew wrongly in both modes: the import loaded the RMAOS and feature maps per binding
  semantic (one channel kept) and cached manifests lost the record before their textures loaded; fixed (packed loads for a
  record's maps, `USDFileImport` restores the record). Final run 20261220_145438: 12/12 PASS; `pbr` err 0.016 with its
  rough metal 10% brighter in raster (D194, recorded), `pbr2`'s subsurface sphere recorded (W295). D191's untinted deferred
  skin was seen once more in four launches.
- *SaveLab (no CS PBR content; look unchanged, references kept):* run 20261220_142619 census pre/post: objects 17049,
  programs 21, rows 3812/3813 (load order), the four picks match, EvaluateMaterialGroupsPass 1.138 against 1.125 ms.
- *Preprocess:* the protocol set is 558 programs with the statics; the cold compile of `skyrim_pbr`'s 384 took about 100
  minutes on 24 cores (run 20261220_123737's preprocess timed out at the gate's 3600 s; the process finished at 14:24 and
  the warm rerun took 140 s, 0 compiled). The shader store keeps them across payload bumps; a shader or generator change
  pays it again (D193).
- *Gate:* profile `op11_5b` (pre side `BR_TEST_SKYRIM_5B_OFF=1`) and `op11_5b_cost` (Full against Exact). Runs (KEEP):
  20261220_123737 (build, ctest 71/71, deploy, preprocess timeout, pre-snapshot), 20261220_142619 (preprocess warm, demo,
  SaveLab; 12 PASS, the two demo comparisons FAIL on the pbr rows before the fixture fixes, SaveLab post WARN only on its row count varying with load order), 20261220_145438 (demo 12/12),
  20261220_122823 (cost), 20261220_144456 (crops), 20261220_144729 and 145100 (D194's numbers).

#### As built, OP11.6 (costs: not needed; 2026-12-20)

OP11.6 runs only if OP11.4 or OP11.5 failed the 3% rule (§11.8.4). Neither did, so nothing was built. The record:

| Stage | SaveLab `EvaluateMaterialGroupsPass`, post against pre | Run |
|---|---|---|
| OP11.2b | within 3% (identical programs) | 20261220_064348 |
| OP11.4a | census -0.7%, terrain +1.6% | 20261220_092750 |
| OP11.4b | census +0.3%, +0.4%; terrain +0.1%, +0.5% | 20261220_104849, 20261220_110558 |
| OP11.5a | census +0.8%, terrain +1.5% (one +4.1% census sample, noise against its second) | 20261220_114642 |
| OP11.5b | census 1.138 against 1.125 ms (+1.2%; SaveLab has no CS PBR content) | 20261220_142619 |

- *D175 (coverage dispatch case count):* SaveLab binds its 559 alpha-tested rows as class 1, so it has no coverage dispatch
  cases (only the displacement dispatch, over 2 programs; the close-out's preprocess again: 2 programs). The case count did
  not grow with Skyrim content, so (c) stands and neither split is taken. It grows only with W278 (vertex alpha in coverage),
  which is not built; measure D175 again with it.
- *What failed the rule was kept off, so it binds no default:* Q8's soft-light transmission (census +11%, terrain +3%: the
  setting stays off, W282) and `skyrim_pbr`'s `Full` structure (2.1x material evaluation, 3.6x path tracing: a test switch,
  D193; with D193 (b)'s runtime gates still 1.6x evaluation and 3.5x path tracing, so it stays off). `Exact` costs what the record states; SaveLab has no CS PBR content, and its per-material cost is the demo's (W295).
- *Cumulative:* the stages' deltas sum to at most about +3.6% on terrain and +1.7% on census, each inside its sample spread.
  The single A/B of all of OP11 (`--pre-env BR_TEST_SKYRIM_SOURCE_OFF=1`) was not run: the owner cut the close-out's A/B
  launches (pre and post identical), and the per-stage record above is the evidence.

#### As built, OP11.7 (close-out; 2026-12-20)

- *Full gate* (`--profile full`, run **20261220_185955**, KEEP; the pre bundle is HEAD, so pre and post are the same code).
  The first attempt (run 20261220_165411, KEEP) stopped at the preprocess's 3600 s timeout: D193 (b)'s generator 20 made every
  content program stale, and the cold compile (547 programs, 6732 shader compiles) took 16:55-18:58 on 24 cores; the slowest
  program took 110 s (Reyes with debug views and RVT telemetry). Then:
  - deploy, full build and build pass; **ctest 200/200**. An earlier -j16 run's `OpenRenderGraphRangePoolTestsD3D12` and
    `OpenRenderGraphPersistentVulkanHostTests` failures pass alone: GPU-test contention under -j16, not chased.
  - **Preprocess warm, 64 s:** 547 programs, 0 gaps, 0 failed, **0 compiled** (16258 shader requests). Statics:
    `Skyrim sources=110008 description fallbacks=0` (technique differences 12336: W267's rule). Protocol set: `skyrim_default`
    30 and `skyrim_parallax` 48 bound programs, 0 gaps; `skyrim_pbr`'s 384 opt-in until CT8 (2026-12-21), the default since (D193 decided (a)).
  - **SaveLab** census, terrain, terrain-pt and terrain-rays: **0 compiled** on every launch after the preprocess; objects
    17049, programs 21, rows 3810-3813 (D90), picks match. Timings: pre and post are identical code, so they are not judged.
    terrain-pt's +3.3% PathTracePass is spread between launches, as at OP10's close-out. `terrain-grass`, `cost` and
    `hdr-noise` were not run: the owner stopped the gate's A/B steps, since pre and post are identical (the harness now
    checks this, `ab_identical`).
  - **Demo:** every scenario passes, apart from these:
    - `baselines`: `sky_sun`'s path traced accumulation, tile_max 0.02-0.03 (D174).
    - `dynamic`, `instance`, `fold-pt`: the demo's program-set archive was stale after generator 20. They pass once it is
      rebuilt (D196).
    - `terrain`, `terrain-rays`, `terrain-displacement`, `displacement`, `displacement-rays`: differ from the references
      retaken at 03:39 (D197).
    - `contributor-coat`: removes the device (D198; fixed 2026-12-21, cause in Cutover W307).

    None of them depends on D193 (b)'s gates (run 20261220_195901, gates off). Follow-up runs: 20261220_205241 (after the
    demo archive rebuild) and 20261220_205859 (D197's capture).
- *Exit criteria (§11.8.2):*
  - **Skyrim library graphs:** every SaveLab static is a library graph, with 0 description fallbacks. The row is still the
    description (W266, so W158 and W160 stay open). Protocol materials are Skyrim sources (OP11.3).
  - **Cache trees cold against warm:** not rerun at payload 60 (W297). It was last run at OP11.2b.
  - **Identity readers:** picks match on every pose.
  - **Warm launches compile nothing:** SaveLab passes. The demo does after a demo preprocess (D196 is about the stale
    archive).
  - **Demo fixtures:** each Skyrim function has a fixture judged in deferred, stochastic, forward and the path tracer
    (OP11.4, OP11.5).
  - **Costs:** within the 3% rule per stage; what failed it is off by default (OP11.6).
  - **Grass:** OP8 Q1's item closes as "content wants none" (§11.8.3.7), with no code.
- *Rows:* W208 retired: both halves are lowered (OP11.5a skin, OP11.5b CS PBR). D193 decided by the owner, (a). Opened W297,
  D196, D197 and D198. W296 (the opt-in) stayed until the compile-time and shader-cache work made `all` the default (CT8, 2026-12-21).
- *Docs:* SARP `docs/preprocessing.md` (schema 27, the fallback count line, the protocol set's default) and SARP
  `AGENTS.md` (static materials are Skyrim sources; which version to bump). The handoff's §0.0 lists the owner's decisions.

#### 11.8.5 Owner questions (decided provisionally as recommended, 2026-12-20, owner away; §13)

**Q1. The function list and which types come first.** (a) The plan's eleven functions, all in one stage. (b) The table in §11.8.3.1:
`default` (re-expressed first, then with Skyrim inputs), `parallax`, `glow` and CS `pbr` in OP11.4; `envmap`, `multilayer
parallax`, `snow`, `skin`, `hair`, `eye` in OP11.5; `land` stays terrain; CLOUD and effect shaders stay descriptions (W rows).
(c) Census first, list after. **Recommended: (b), amended by OP11.1's census** (done: `skyrim_envmap` to OP11.4, `skyrim_pbr` to OP11.5). SaveLab's pixels are 83% default and foliage,
and CS PBR is the content SARP's users already author; ordering by pixels makes each stage's SaveLab judgement mean something.
Every unbuilt type falls back to `default` with a count, so nothing is silent and the order is reversible.

**Q2. What the NIF payload stores.** (a) The library call: source kind, function version, argument block. (b) A graph table.
**Recommended: (a).** It is OP9 Q2 (b)'s form and the glTF scene cache's; the archive already holds graphs; a graph in every
payload makes each graph-serialization change a cold SARP preprocess.

**Q3. Where the Skyrim library lives.** (a) In SlabCore beside the glTF library. (b) A separate library in the materials plugin
(`M/libraries/skyrim/`, its own small target on SlabCore). (c) In SARP. **Recommended: (b).** BasicRenderer's NIF importer
must call it (the payload is BasicRenderer's), so (c) would need a generic library-call plugin interface first; (a) puts Skyrim
in the generic core. (b) also lets Community Shaders' ORG fork, the module's first outside user and a Skyrim renderer, use the
same functions, and it is easy to move.

**Q4. Do Skyrim rows move onto programs in OP11?** (a) Yes: Skyrim materials are graph sources, rows from programs (CS1b's
rule). (b) Keep description rows beside the library graph. **Recommended: (a).** It retires W158 and W160, removes the last
large description-path user, and keeps one rule for rows; OP11.2's identical-image gate checks rows and picks exactly, so a
row derivation difference shows up before any look change.

**Q5. Protocol materials.** (a) The protocol carries the argument block (schema 24, both sides in one commit). (b) The host
rebuilds arguments from today's binding (no shader type: everything lowers as `default` or by guessed flags). **Recommended:
(a).** The type is what selects the function; guessing it from texture slots would encode a heuristic in the library's
inputs. The plugin already holds the material object; the change is a gather and a struct.

**Q6. No compiles for protocol content.** (a) The preprocess compiles each function's closed set of members. (b) Known usage
only (a launch records, the next preprocess compiles). **Recommended: (a).** (b) is a first-use compile in a shipped path,
which the standing rule calls a defect; (a) is affordable because structure is a few bits per function and absent slots
coalesce.

**Q7. How faithful to Skyrim's look.** (a) Physically based mapping: glossiness to roughness, specular colour and strength and
the normal-alpha mask into F0, the environment mask and scale into specular weight, the renderer's own lighting for the
environment (the cubemap texture unused); rim and soft lighting as transmission (Q8). (b) Emulate Skyrim's shading (sample the
cubemap as added light, Phong-like specular). **Recommended: (a).** The library describes materials, not Skyrim's lighting
model; (b) would add non-physical terms to every consumer and the path tracer could not agree with raster. Each dropped input
(the cubemap, rim power) is a W row with its reason.

**Q8. Foliage translucency.** Skyrim's back, soft and rim lighting flags (and the backlight mask) map to OP10.5's diffuse
transmission. (a) On by default. (b) Built and mapped, behind a SARP setting off by default until measured. (c) Not in OP11.
**Recommended: (b), turned on in OP11.4 if SaveLab's costs pass the 3% rule.** It is the most visible OP10 gain for Skyrim
(foliage is 18% of SaveLab's pixels), but a transmitting program makes the path tracer's ray generation take the transmission
path for the whole scene (pre-OP11 fix 2), so it must be measured on SaveLab before it is the default.

**Q9. Identity and surface names.** (a) Identity values from the Skyrim source's identity block through BasicRenderer's existing
hook; the `sarp.surface.*` names stay in BasicRenderer (a W row). (b) Also move the names and the record format to SARP.
**Recommended: (a).** OP11's exit is "identity readers unchanged in output", which (a) meets with nothing renamed; (b) is
renderer cleanup across many BasicRenderer files and is not material-library capability.

**Q10. Grass.** (a) No coat; grass stays one slab (OP8 Q1 closed as "content wants none"). (b) A coat for wet or snowy grass.
**Recommended: (a).** Skyrim's grass shader has no coat input; a coat would be invented content.

**Q11. The thin medium and D176/D177.** SARP registers no `THIN_MEDIUM` kind and no Skyrim function needs it. (a) SARP keeps
not registering it in OP11; D176 and D177 do not block. (b) Register it for some Skyrim content. **Recommended: (a).** No Skyrim
type is a thin scattering film; registering it would bring D177's long pipeline builds for nothing.

**Q12. SaveLab references.** (a) Equal-image switch first (OP11.2, OP11.3), then references retaken once at the end of each
look-changing stage (OP11.4, OP11.5). (b) One retake at the close-out. **Recommended: (a).** It is OP10 Q8's rule; a retake per
look stage keeps each stage's own judgement against a reference that shows only its change.

#### 11.8.6 Risks

| Risk | Where | How the stages limit it |
|---|---|---|
| Moving SARP's description edits (overrides, CS PBR, height discovery, Object Reyes) changes rows or programs silently | OP11.2 | Identical program identities, row counts and picks are the gate; the function body is today's lowering, so any difference is a porting bug. |
| A converter change turns warm runs cold | OP11.2, OP11.4 | Each NIF converter change costs one payload rebuild (about 3 minutes), not a cold preprocess; CLod and terrain caches are checked untouched by the cache-tree compare. Converter changes are batched per stage. |
| Program count grows with Skyrim's structural variety | OP11.4, OP11.5 | Structure kept to a few bits per function, absent slots coalesce, the closed set reported per function with a budget; `slab.report` counts each stage. |
| Coverage dispatch cost (D175) grows with alpha-tested Skyrim content | OP11.4 | Skyrim alpha test stays class 1 (base alpha times factor through one affine UV); vertex alpha in coverage (class 3) is measured before it ships; OP11.6 splits the dispatch only if needed. |
| Protocol change lands on one side | OP11.3 | One commit for plugin and host; the protocol tests and schema bump; the v23 adapter. |
| Look regressions hidden by retaken references | OP11.4, OP11.5 | Each function has a demo fixture judged raster against the path tracer before SaveLab is retaken; picks' identity fields stay identical. |
| Transmission on foliage costs the path tracer scene-wide | OP11.4 | Q8 (b): behind a setting until SaveLab measures it. |
| BRNifly exports change for the arguments | OP11.2 | BRNifly is a converter source (fingerprint); its new fields are additive JSON; the census in OP11.1 says which are worth adding. |
| Dynamic content still compiles on first use | OP11.3 | The gate deletes usage files before the post launch, so only the closed set can serve. |
| Load-time lowering at SaveLab scale (about 1,044 materials a frame) | OP11.2 | `BuildSkyrimMaterial` is measured against `BuildMaterialDescriptionGraph` on the same sources; the graph is built once per distinct source. |

#### 11.8.7 Not determined here

- ~~The census by lighting-shader type~~: taken in OP11.1.
- ~~Whether SaveLab's poses show actors~~: they cannot; SaveLab launches stream statics from the plugins without the game
  (OP11.1). An actor check needs a game-connected launch, which the gate does not have.
- Which `BSLightingShaderMaterial*` fields CommonLibSSE exposes for every subclass (multilayer parallax, eye, hair tint): read in
  OP11.3 before the protocol layout is fixed.
- Whether W138's USD displacement is a small change once Skyrim displacement comes from programs: decided in OP11.4.
- ~~How many statics use `BSEffectShaderProperty`~~: 13 shapes in 10 models, 49 placed shapes (OP11.1); they stay descriptions.
- Pixel weights by type (`object.pick` on the census pose): OP11.1 weighted by placement instead; a pick pass can be added to OP11.4's SaveLab run if a function's judgement needs it.

## 12. Substrate as a reference

| Substrate (public documentation, SIGGRAPH 2023) | Here |
|---|---|
| Slabs with horizontal, vertical and coverage operators | Same operators, kept from the slab plan. No `Add`. |
| Parameter blending as an option on a horizontal blend | `Mix(…, Parameter)`, and the same rule inside the fit. |
| Closures per pixel and bytes per pixel as project budgets, with compile-time simplification | Per-quality budget; the same fit also runs on the GPU for run-time composition. |
| Adaptive GBuffer with simple, single and complex tiles | Header plus record; `simple`, `small`, `general` classes. Records in a pool addressed from the visibility bins, which a visibility-buffer renderer can do and a rasterised GBuffer cannot. |
| Blendable GBuffer: one closure, fixed size | The `SurfaceLite` slice and the simple pixel. |
| Material graph compiled to HLSL per material, analytic derivatives for Nanite | Per program by structure, with instance data separated; forward-mode derivatives for coordinates only. |
| DBuffer decals blending parameters | Decals as geometry: opaque and tested decals in the visibility buffer (a depth nudge and a priority), blended ones forward through AVBOIT; no screen overlay (Materials_Decal_Review.md, OP7.6a). |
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
| OD9 | Where content lowers to graphs | Offline for static content (cache holds program hash and instance block); at load for protocol materials, against a precompiled program set. Amended 2026-12-15 by OP9 Q2 (b): content caches hold the material's source, programs and identities are derived at load, and the program set is its own archive keyed by program identity and generator version (OP9.7). |
| OD10 | `MaterialDescription` | Demoted to an argument of a library function. Importers may build graphs directly. |
| OD11 | CPU twins | Required for built-in nodes and kinds. Optional for registered ones, which are then checked against the path tracer and reported as such. |
| OD12 | Surface algebra | `Mix`, `Weight`, `Layer` only. |
| OD13 | Language basis | MaterialX's standard library as the value-node vocabulary and MaterialX documents as the authoring form; our own surface nodes as a MaterialX library (`brlib`); our own compiled IR and code generation. Not MaterialX's shader generation, not MDL. |
| OD14 | MaterialX dependency | A submodule pinned to a release tag, building `MaterialXCore` and `MaterialXFormat` only, import side only (importers, tools, preprocessor). Never in SlabCore's compile or run-time path. Not a binary dependency: no Windows archives were visible on the release page. Amended 2026-12-15 by OP9 Q1: the Materials module may link MaterialX at run time through `ORGMaterialsMtlx`, so `.mtlx` documents load directly; no other module or library links it (CLod, Terrain, the example modules, SlabCore if separate, and BasicRenderer beyond what reaches MaterialX through Materials). |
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
| OD28 | The terrain program's form (§11.2) | Answered 2026-12-12: (a), a thin graph over the terrain module's field surface `terrain.surface` plus `terrain.height`; the layers stay terrain HLSL until OP9. With it, a study of the materials the graph language cannot express (per-region layer loops, texture arrays): [Materials_Layered_Study.md](Materials_Layered_Study.md). |
| OD29 | Where terrain programs and providers register | Answered 2026-12-12: (a), the terrain module ships them and BasicRenderer registers them; the module does not link Materials (host-side registration until OP8's provider API). |
| OD30 | The terrain region evaluation path | Answered 2026-12-12: (a), deleted with its passes, shaders and setting, no earlier than OP7.2; the owner may still object before then. |
| OD31 | SARP objects blending into terrain | Answered 2026-12-12: none yet. Demo fixtures and scenarios only (no SARP opt-in, RuntimeConfig list or protocol flag); the design must express Community Shaders' terrain blending or an equivalent, since CS is to be its first user (§11.3); the SaveLab blended-scene performance gate is replaced by the demo blend scenarios and a demo cost measurement. |
| OD32 | Decal scope | Answered 2026-12-12: (a), runtime only: the `Screen` source, the accumulation pass, the API and a demo fixture; SARP's decals move in OP9. Superseded 2026-12-14 by "Decal review" below: the screen path is deleted. |
| LS1 | Layered materials the graph cannot express ([Materials_Layered_Study.md](Materials_Layered_Study.md)): which direction, in which order | Decided 2026-12-12: custom surface nodes now (OP7, in OP7.2, with `terrain.surface` the first), `fold` over record lists in OP9. |
| LS2 | A custom surface node's contract | Decided 2026-12-12, as recommended: coverage and displacement slices optional (absent means none, stated in the program's metadata); CPU twin optional. |
| LS3 | Texture handles as graph values | Decided 2026-12-12, as recommended: handles are graph values, in records and node arguments. Bindless textures in large mixed batches are already the norm, so the cost to measure is only the incremental part (handle loads per fold element, extra samples per pixel), wherever handles from data are first used. |
| LS4 | `fold` combines | Decided 2026-12-12, as recommended: `sum`, `Mix(Parameter)`, `argmax`; `Mix(Exact)` only with an explicit `max`. Every limitation this leaves is recorded in the study (§7) and here as it is found. Found in OP9.3: (1) `Mix(Parameter)` merges pairwise, elements first and the default last, so its result depends on the list's order wherever the merge is lossy; (2) the in-program merge runs the fit's closure merge at the fold, so every host that runs a parameter fold's surface slice binds the fit tables; (3) a body returns one closure (a surface body's `Layer` or `Mix` is merged to one first); (4) no nested folds, and `Mix(Exact)`'s `max` is at most 4 (the high budget's closure count), its static shape the body's times `max` before the fit; (5) the CPU gradient of a list value is element 0's (the GPU's is each element's own); (6) the MaterialX form is a call of a node-graph definition with `brfold`, `brlist` and `brmax` attributes rather than a `br_fold` node, since MaterialX has no function-typed inputs. |
| LS5 | Group-shared cooperation in programs | Decided 2026-12-12: none for now. Materials that need it are a use case for custom nodes, which may implement their own sharing. The performance lost by moving the terrain's cooperative weight load out of the program is tracked, and a custom-node terrain is kept alive as the comparison point. |
| LS6 | Terrain's form | Decided 2026-12-12: build both, the `fold`-based `land` function (OP9) and the custom-node terrain (OP7.2); measure both at the terrain pose and keep whichever meets the 3% rule, the graph if both do. Q4 (2026-12-15) keeps both. **Measured (OP9.4, 2026-12-15):** `EvaluateMaterialGroupsPass` at SaveLab's terrain pose, alternated, custom 1.226/1.231 ms against land 1.804/1.823 ms (+47%; terrain-grass +42%, terrain-rays +37-42%); the demo terrain, every pixel evaluating its layers (the bake's per-sample work), custom 6.55 against land 13.71 ms (2.1x). Only the custom node meets the 3% rule: it stays the default, the land form is selectable (`BR_TERRAIN_FORM=land`). The land form's cost is its nodes rebuilding the region context per layer (W119) and the fold's per-element merges. |
| Compose scope (OP7.1) | Process-wide compose and the sealed source registry | Decided 2026-12-12: fixed in OP7.4 (compose variants only for opted-in instances, sources registered at any time, variants compiled up front from known usage); what non-opted instances pay is measured before and after. |
| Reflection judging (OP7.3) | How the gate judges the SaveLab terrain-rays reflections | Accepted 2026-12-14: the reflection passes (`ReflectionHitEvaluatePass` and `Ray Traced Reflections Pass`) are judged by their sum, and each launch logs its reflection hit count (the hit classification's bins with hits and their total) so launches compare at matched workload. Done in OP7.4. |
| W35 (OP7.3) | SaveLab captures' 8-bit targets | Accepted 2026-12-14: base colour and specular-ao are judged by their mean difference. |
| Blend approach (OP7.5 study) | The eight questions of [Materials_Blend_Approach_Study.md](Materials_Blend_Approach_Study.md) §8 | Answered 2026-12-14, every recommendation accepted: (1) both looks become policies, CS's is the target; (2) opt-in or opt-out is a per-object setting, defaulting to CS's opt-out; (3) compose-after-fit accepted; (4) `blend.height` dropped until a material needs it; (5) rays: raster only for now, the path tracer's continuation ray later; (6) CS-1: the terrain's depth pushed back near the camera through a host raster flag, and a host-owned scene depth; (7) OP7.5's decals compose through the new generic compose pass from the start (R0, built in OP7.5); (8) CS's 1024-unit near limit becomes a source parameter, default 1024. Plan: R0 in OP7.5; R1-R5 a new stage OP7.6 before OP8, gated by the study's M1-M7 (§11.2). |
| Decal review (OP7.6a) | The seven questions of [Materials_Decal_Review.md](Materials_Decal_Review.md) §6 | Answered 2026-12-14: (1) delete the screen path (done in OP7.6a); (2) blended decals draw forward through AVBOIT, missing stochastic DI, reflections and AO on their own pixels accepted for now; (3) keep the hard alpha test, hashed alpha later as an off-by-default option; (4) decal meshes get both an LOD floor at full detail and a footprint-sized nudge; (5) exact ties in the path tracer: offset along the normal at import; (6) dynamic decals: capture the engine's generated geometry; (7) multiplicative blood as AVBOIT tinted transmittance is fine. The decal-as-geometry stage is §11.2's row after OP7.6b; the SARP census and importer (the review's S0, S3) wait for SARP work. |
| Compose sources (OP7.4, fixed OP7.5) | The terrain source's code in every compose variant | Accepted 2026-12-14 as fixed in OP7.5 (a row's compose variant holds only the sources its instances opt into); the variants themselves go in OP7.6's R3. |
| RVT telemetry (OP7.3) | The `kMaterialProgramHostRvtTelemetry` variant compiled on first use | Accepted 2026-12-14: the preprocess warms it (with the debug views, alone and together); no exception to the no-first-use-compile rule. Done in OP7.4. |
| OP7.6b questions | The opt-out default (W74), the push's scope (W72), D46's bound split (W67), the SaveLab push | Answered 2026-12-14, every recommendation accepted: (1) blending stays opt-in now; it becomes opt-out later, after a classification that lists only pixels within the near limit (W74); (2) the depth push stays one global CLod setting, off by default, until a host needs it; then it becomes the terrain source's parameter (W72); (3) the 0.11 bound for plans with a cover move is accepted now; an energy-correct Sink waits for fit work (D46, W67); (4) the SaveLab push stays off, and `terrain-push` is a measurement-only pose. |
| OP8 Q1 | Grass with a coat (§11.4) | Answered 2026-12-14: (b). Contributors get full surfaces, proven by an in-tree example contributor with a coat; SARP's grass moves to the new API but stays one slab. |
| OP8 Q4 | The form of the provider API (§11.4) | Answered 2026-12-14: (a). MaterialX provider libraries, loaded from paths the host passes (`materials::RegisterProviderLibrary`); no module links or includes another. |
| OP8 Q3 | Storing cover and variant kinds (§11.4 design note) | Decided 2026-12-15 by the orchestrator under the owner's delegation: (c). Covers stay each closure kind's role and `RegisterCoverKind` goes; the glint variant bit becomes typed per-closure extensions (kind id, declared size, D/Fresnel/frame interface), each with a drop-or-bake fit move; registered closure kinds declare a record size of 16 or 32 B; storage layout 8. Built in OP8.1. |
| OP8 Q2 | Named geometry streams (§11.4 design note) | Decided by the owner 2026-12-15: (c), CLod attribute sets: named, indexed, quantised streams of 1-4 components in CLod (no material concept), the host's per-mesh table from stream name to set, presence per mesh at the fetch, the CPU report per (material, mesh) pair; the instance-row presence bits go. Built in OP8.3. |
| OP8 Q2, Q3 | Named geometry streams; storing cover and variant kinds | Sent back 2026-12-14 for design notes (§11.4). Q2's note recommends CLod attribute sets behind a host name table (owner to decide); Q3's recommends covers as each closure kind's role plus typed per-closure extensions and declared kind record sizes (orchestrator to decide). |
| Decals as geometry (2026-12-14) | The decal stage planned after OP7.6b (§11.2, [Materials_Decal_Review.md](Materials_Decal_Review.md) S2) | Deferred by the owner 2026-12-14: the approach to decals will be revisited later. OP8 follows OP7 directly. |
| OP9 scope (2026-12-15) | OP9 as written was mostly SARP content, which the owner's 2026-12-14 rule puts behind library capability | Decided 2026-12-15 by the orchestrator under the owner's delegation, as the OP8 close-out recommended: OP9 is the library side (the bounded `fold` and the `land` function with LS6's measurement, glTF and USD through the library, offline program sets and cache formats, plus the kind and fit fixes they rest on), staged in §11.5. The Skyrim library and SARP's lowering become OP11, a later phase. Owner questions OP9 Q1-Q4 are in §11.5. |
| OP9.1 follow-ups (2026-12-15) | What OP9.1 left: the energy-correct `Sink` (W67), the single baked table set and Slab's Turquin compensation, the remaining reciprocity error | Decided 2026-12-15 by the orchestrator under the owner's delegation, at OP9.2's start: (1) W67's energy-correct `Sink` is done in OP9.3, alongside `fold`, whose `Mix(Exact)` combine is brought to budget by the same fit; (2) the single baked table set compiled into SlabCore is kept; (3) replacing Slab's Turquin compensation with a reciprocal one (reciprocal Kulla-Conty, the rest of the reciprocity error) is held for the owner (decided 2026-12-15: replaced, row "Reciprocal compensation"). W67 was attempted in OP9.3 and not landed (Cutover W67). |
| OP9 Q1-Q4 (2026-12-15) | The OP9 owner questions (§11.5) | Answered by the owner 2026-12-15: Q1 (c) scoped: only the Materials module links MaterialX at run time (`ORGMaterialsMtlx`), `.mtlx` documents load directly, no offline node-table format; every other module and library stays free of MaterialX; amends OD14; the provider libraries' XML subset reader moves onto MaterialX in OP9.7. Q2 (b): content caches store the material's source; the program set is a separate archive keyed by program identity and generator version; amends OD9. Q3 (a): today's eight extensions plus iridescence and anisotropy; `dispersion` and `diffuse_transmission` refused with a diagnostic; `KHR_materials_variants` out of scope. Q4: both terrain forms are kept; OP9.4 delivers a somewhat complex example of each and records LS6's measurement without deleting either. |
| Reciprocal compensation (2026-12-15) | Slab's Turquin multiple-scattering term, the remaining reciprocity error (0.08 at roughness 0.3 up to 0.56 at 1 on rough metals) | Decided by the owner 2026-12-15: replace it with a reciprocal energy-compensation term (Kulla-Conty style). New stage OP9.3b, before OP9.4, so that the demo and SaveLab references are retaken once before the terrain work. |
| OP10 Q1-Q12 (2026-12-17) | The OP10 owner questions (§11.7) | Answered by the owner 2026-12-17: all twelve as recommended. Q1 the naming as done; Q2 `ANISOTROPY` and `THIN_FILM` built in once OP10.1 measures the dispatch under the 1% rule; Q3 haze (a) first; Q4 local fallback; Q5 the budgets accepted; Q6 OpenPBR, standard_surface and glTF mappings, OpenPBR first, a `BR_` subsurface glTF extension for fixtures only; Q7 dispersion lifted in OP10.9; Q8 references retaken per stage; Q9 as listed; Q10 Burley plus thickness; Q11 retroreflection left until OpenPBR ships it; Q12 (a) as a bounded prototype, then (b), (c) the fallback. |
| Pre-OP11 fix 4 used kinds (2026-12-20) | Keep fix 4's kinds compiled only where used (`CompiledWhereUsed`, `SLAB_USED_KINDS` per path tracer closest hit and per scene) | Decided by the owner 2026-12-20: (b) dropped. D178's path tracer cost was the coverage dispatch's case count (D175, D179), not the registered cover dispatch, so the mechanism had no measured gain (§11.7 "Pre-OP11 fixes" item 4). D176's table and cover changes kept. |
| D175 coverage dispatch cost (2026-12-20) | The coverage dispatch's cost per case (Materials_Cutover.md D175; §11.7 "Pre-OP11 fixes" item 5): (a) per-program callable shaders in the path tracer's shadow loop, (b) heavy programs kept out of the ray dispatch, (c) accept | Decided provisionally 2026-12-20 by the orchestrator, owner away, until the owner reviews: (c) accept. Case count alone costs +2.7% at 32 cases, inside the 3% target, and OP11's statics are alpha tests of similar weight. (a) and (b) are left for later: OP11.4 measures D175 at SaveLab's case count, and OP11.6 takes (a) or (b) only if the 3% rule fails. OP11.1 found that 81% of SaveLab's alpha-tested placements also carry vertex alpha, so OP11.4 measures with that weight in. |
| OP11 Q1-Q12 (2026-12-20) | The OP11 owner questions (§11.8.5) | Decided provisionally 2026-12-20 by the orchestrator, owner away, until the owner reviews: all twelve as recommended. Q1 (b), amended by OP11.1's census (`skyrim_envmap` to OP11.4, `skyrim_pbr` to OP11.5; §11.8 "As built, OP11.1"). Q2 (a): the NIF payload stores the library call. Q3 (b): the library lives in `Plugins/Materials/libraries/skyrim/`. Q4 (a): rows come from programs. Q5 (a): the protocol carries the argument block (schema 24). Q6 (a): the preprocess compiles each function's closed set. Q7 (a): a physically based mapping. Q8 (b): transmission behind a SARP setting, turned on in OP11.4 if SaveLab passes the 3% rule. Q9 (a): identity through the host hook; the names stay. Q10 (a): grass gets no coat. Q11 (a): SARP registers no thin medium. Q12 (a): references are retaken per look stage. |
| OP11.3 closed set (D182, 2026-12-20) | The protocol closed set's form (§11.8 "As built, OP11.3"): (a) compile every member (legacy 180), (b) bind protocol materials on the family maximal (legacy 54) with neutral textures for absent slots, a BR bind change, (c) restructure the functions in OP11.4 so absent slots and value structure stop being members; and for Community Shaders PBR, reduce its structure or accept known usage for it | Decided provisionally 2026-12-20 (orchestrator, owner away): (b) for legacy, adapted so the superset keeps the member's coverage class (78 bound programs, over budget: D184), exact programs kept where archived; (c) for CS PBR, known usage until OP11.5 (W274). Owner to confirm. OP11.3b done. Provisional in OP11.3a: texture slots by identity (W270), foliage from `kTreeAnim` (W271). |
| OP11.4a choices (2026-12-20) | §11.8 "As built, OP11.4": the functions as `br_openpbr_surface` mappings (W276); `skyrim_base`'s values (roughness from glossiness as `(2 / (n + 2))^0.25`, F0 `0.04 * specular colour * strength`, both only with the specular flag; emission for own-emit and glow maps); W267's alpha-test sidedness rule (the NIF's double-sided flag or a blend, through the program's technique; raster keeps two-sided, W277); vertex alpha out of coverage (W278); envmap, Q8 and the decal traits to OP11.4b (W279); the SaveLab pre side as the same build with `BR_TEST_SKYRIM_SHADER_OFF=1` | Decided provisionally 2026-12-20 by the step agent, owner away, until the owner reviews. |
| OP11.4b choices (2026-12-20) | §11.8 "As built, OP11.4": the normal map's alpha as the specular mask (with the specular flag); `skyrim_envmap` as F0 times the scale and the slot-5 mask (else the normal-alpha mask), no cubemap (W281, Q7); Q8 as thin-walled diffuse transmission behind the off-by-default setting `skyrimSoftLightTransmission`, weight the soft-lighting attribute or 0.5, colour base times the slot-2 map, rim and back-light powers and slot 7 unread (W282); the decal and vertex-alpha flags from the shader part as row traits; an explicit NIF height as parallax, not Reyes (W280 closed); TXST overrides not reaching the new maps (W283); W278 left open; the SaveLab pre side as the same build with `BR_TEST_SKYRIM_4B_OFF=1` | Decided provisionally 2026-12-20 by the step agent, owner away, until the owner reviews. |
| OP11.5a choices (2026-12-20) | Section 11.8 "As built, OP11.5": the multilayer depth unit 1/1024 and cover (IOR 1.31, roughness 0.1 without the specular flag, weight = envmap strength); snow's glint density 2e7 and micro-roughness 0.02; skin's subsurface weight 0.5 without a rolloff, radius 3.7, 1.4, 0.7 mm in metres (W289), colour = base times slot 2's map, no Q8 on skin, slot 7 as its specular map; hair anisotropy 0.8 along u; the eye cornea IOR 1.376, roughness 0.02, weight = cubemap scale masked by the environment mask; slot 2 kept on FACE and SKINTINT; protocol materials without the Skyrim-only maps for now (W286). | Provisional (owner away); fit by eye against Skyrim once actor content can be checked. |
| OP11.5b choices (2026-12-20) | Section 11.8 "As built, OP11.5": `skyrim_pbr` as a `br_openpbr_surface` mapping of the raw CS PBR record (argument block 5); F0 = the record's specular level (no legacy tint); roughness = its roughness scale clamped to 0.04-1; the coat's IOR from its specular level and the base's F0 relative to it; feature maps 0 and 1 as one packed read (rgb colour, alpha weight); the subsurface volumetric at the default radius (W291); the material object's glint read, its other values carried (W290); incomplete CS bindings lowered as legacy (W292); the CS USD slot layout and `brnifly:communityShadersPbr` key (W294); structure `Exact` (what the record states) over `Full` (always-present coat, fuzz and subsurface), by the 3% rule (D193: Full costs 2.1x material evaluation and 3.6x path tracing on a plain material), leaving `skyrim_pbr`'s closed set at 384 programs, over the budget | Decided provisionally 2026-12-20 by the step agent, owner away, until the owner reviews. D193's budget question (accept 384, a runtime zero-weight skip in generated code, or tiers): (b) tested 2026-12-20 and not enough (evaluation +60%, path tracing 3.5x); **decided by the owner 2026-12-20: (a), accept 384 for now**, with compile-time and shader-cache work next, after which SARP's preprocess compiles the set by default (it does since CT8, 2026-12-21). The runtime skip, (b), was tested 2026-12-20 at the owner's request: it recovers shading and the subsurface passes but not material evaluation (+60%) or path tracing (3.5x), so `Exact` stays the default and the closed set at 384 (gates kept on, switch `BR_TEST_NO_RUNTIME_GATES=1`; Cutover D193). Left: (a) or (c). |
| OP11.7 choices (2026-12-20) | §11.8 "As built, OP11.7": the cache-tree compare not rerun at payload 60 (W297); the cumulative SaveLab A/B of all of OP11 not run (the owner cut identical A/Bs; per-stage record instead); D196-D198 recorded, not fixed (each needs a bisect or a run-time change beyond a close-out fix) | Decided provisionally 2026-12-20 by the step agent, owner away, until the owner reviews. |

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
| OP5 (cutover) | Done 2026-12-11 (stages 1-14f and the OP5 gate; records in Materials_Cutover.md) | Staged plan in Materials_Cutover.md (14 stages). Stage 1 (library function `br_openpbr_surface`, `MaterialDescriptionGraph` converter) done 2026-12-09. Stage 2 (content binding by material row, `BR_MATERIAL_PROGRAMS` on by default) done 2026-12-09: images match program-off within noise; evaluation 10% faster (fixtures) and 38% (stress); lighting at parity on stress, 3-8% slower on fixtures (unattributed); warm rerun compiles nothing. Fixed on the way: host texcoord now MaterialX space, sRGB views, derived F90, BC5 channels, name-free generated files (generator 4). Stage 2b done 2026-12-09: function-body literals static, so content programs are `maySimple` and the fixtures pool stays at 64 KiB; program pixels set record flags (bits 8-12). The fixtures lighting gap (3-5% deferred, 8-11% guide) is not lighting work: NVPerf shows the same instructions and bytes, and it vanishes when evaluation is pinned to one queue; it is overlap with the other queue, pending a frame-time check. SARP check of stages 2/2b (Materials_Cutover.md §5): SaveLab binds 0 programs, because batched admission (`ApplyMaterialRowArtifactLocked`) never offers rows to programs; record pool stays 64 KiB; frame time unchanged; fixed-path evaluation 8-13% above the OP4 run, unattributed. Stage 2c done 2026-12-09: every admission path offers its row to programs from `ApplyMaterialRowArtifactLocked` (one posted offer); the 0xE0000000 demand was a readback of the never-written record cursor before the first classification, so the cursor is zeroed at creation, with a CPU check besides; the demo shows fixed-path evaluation at the stage 2b numbers, so the SARP 8-13% is likely drift (needs a same-session A/B). SARP check of 2c: ~5,160 rows bind in 11-12 programs; terrain lost its row in 3 of 4 launches; programs-on ready 2-3 s later. Stage 2d done 2026-12-09: a retired slot is reused only after its posted retirement ran (the late retirement journalled a zero row over the next owner, terrain); conversion and compile moved to background workers, the bind stays on the acceptance domain; program shaders are already warmed by the manifest replay once they have run once (wrong for SARP, see 2e). SARP check of 2d: terrain no longer black, readiness gate passes, but bright terrain regions in 4 of 6 launches, and the preprocess drops program bundles. Stage 2e done 2026-12-09: the bright regions are the terrain layer fallback colour, baked into RVT pages generated before the layer's texture binding landed (terrain race, widened by binds, not material rows); generation now notes an unbound layer texture as a deficit so the page re-renders. Program sources are archived beside the compile manifest and restored before the replay, so the preprocessor compiles them under the runtime's keys. SARP check of 2e passed: no bright terrain, 0 runtime compiles after the preprocess, frame time flat. Stage 2 done 2026-12-09. Stage 3 split into 3a-3g. Stage 3a done 2026-12-09: programs count their instance rows, retire after a grace period (600 commits, `BR_MATERIAL_PROGRAM_RETIRE_COMMITS`) and return their bin; the registry reuses released program slots; instance rows are reused in place; gate `ProgramLifetime.cs` (unbind returns the bin). Stage 3b done 2026-12-09: glints through programs (`MATERIALS_HOST_GLINT_WORDS`, UV set 0 footprint; other footprints keep the fixed path as gap `glint_footprint`); glint scene matches off within launch noise. Stage 3c done 2026-12-09: registered kinds' records encoded on the GPU in the kernel (kind HLSL `EncodeRecord`, `SlabExtensionEncodeRecord`, generator 5 `kClosureRecordComponents`); WARP bit-exact against the CPU; kinds scene through programs matches the fixed path (`ProgramKinds.cs`). Stage 3d done 2026-12-09: per-frame dynamic records (`material.*`, presence mask so unset slots keep defaults, generator 6), `time` (`PerFrameCB.materialTimeSeconds`, wrapped at 16384 s, holdable) and `frame`; WARP fixture with absent slots poisoned, animated-UV scene matches constant twins (`ProgramDynamic.cs`). Per-instance records split to 3d2. Stage 3d2 done 2026-12-10: per-instance records (`instance.*`) keyed by (stable scene id, program) in a hash table (`Materials::Programs::InstanceRecords`), records in the shared dynamic pool; `Renderer::SetInstanceMaterialValue`, demo `material.instance`; WARP and hardware fixture finds the record among decoys; two instances of one material take their own tints and match constant twins (`ProgramInstance.cs`). Stage 3d3 done 2026-12-10: the preprocess compiles content programs from the static materials it makes (`br::assets::PrecompileContentMaterialPrograms`, normal reconstructed-Z twins included; archive kept as fallback); SaveLab after deploy and preprocess with no prior launch compiles 0 shaders and is ready at 9.8 s; the main evaluation takes terrain-region from its own graph, so a region toggle no longer leaves terrain unevaluated until the new graph attaches (pre-existing). Stage 3e done 2026-12-10 (owner decision, Materials_Cutover.md §4): programs write one footprint per (instance row, coordinate base) through a host contract (`materialFootprint.hlsli`, `MATERIALS_HOST_FOOTPRINT_TARGET`); SlabCore exports per-role base and log2 offset (`AnalyzeFeedback`, generator 7); BR's streaming maps them to textures; the per-sample feedback in the program host is gone; requests match program-off within noise on SaveLab and Bistro, evaluation cost unchanged. Stage 3f done 2026-12-10 (owner decision: Reyes and voxel bins are host geometry variants; the library never names a representation): bindings uint4, variant bins made on classification demand, Reyes fetch displaces as the dicing does; variants go live in SaveLab (voxel) and the demo (Reyes, test switches); the image match is open, because the fixed path does not draw the synthetic Reyes panel either. Stage 3g done 2026-12-10: tiles mode lights 4-closure pixels fully (0.63% against pixel mode). Stage 3 done. Stage 4 split into 4a-4f and 4c2 (Materials_Cutover.md §3). 4a/4b done 2026-12-10: host inputs (`Vworld`, renderer values by host name), a CPU twin hook for custom nodes, parallax as the custom HLSL node `br_parallax_uv`. 4c1 done: the displacement output and its metadata; Reyes materials bind (dicing through programs is 4c2). 4d done: object triplanar as brlib MaterialX functions, compiled from a checked-in table, with lazy branches in codegen. 4e done: kind schemas derived from registered kind models; registered kinds bind through content descriptions. 4f done (census): no non-terrain row stays on the fixed path in the demo scenes or SaveLab (terrain only), and sharing the triplanar density cut the SaveLab triplanar program from 1,408 to 955 lines; stage 4 is closed except 4c2. 4c2 done 2026-12-10: CLod's Reyes dicing and the fetch call the program's displacement through a content-named dispatch, built in the background in every displacing pass (the work graph build is now asynchronous) and warmed by the preprocess; images match the fixed row within noise. Stage 4 is closed. Stage DT done 2026-12-10: graph builds failing on alias placement with the terrain RVT fixed in ORG frame placement, capture timeouts fixed (a lost retry in the async state graph), `capture.hdr` `at_frame` makes captures land on one renderer frame (parallax 0.004% between launches); SaveLab noise not measured. Open items in Materials_Cutover.md §7 (P2, P3). |
| Module boundary survey | Done 2026-12-11 | [Module_Boundary_Survey.md](Module_Boundary_Survey.md): Transparency clean; CLod has no explicit Materials dependency but assumes UV-0 coverage and carries host terrain and bin concepts; Materials' program runtime (about 2,650 lines), every module buffer (about 35 named resources) and SARP's identity sit on the wrong side; 2 dead host interfaces; host glue copied four times. Owner decisions OD20-OD26 accepted 2026-12-11. Phases OP5c and OP6b added and OP6-OP9 restaged (§11.1); resource design in [Module_Resource_Ownership.md](Module_Resource_Ownership.md). |
| OP5c.1 (dead and copied interfaces) | Done 2026-12-11, hair items open | `materials.textures.v1` deleted (`MaterialsHostResolveTextureDescriptor` is private to the program host); the debug views are private host code (`include/materials/materialDebugViews.hlsli`) and `materialDebug.hlsli` includes no host file; `materialInputIds.hlsli` is generated by SlabCore `GenerateInputIdsHlsl` (MaterialCompilerTests checks it, `SLAB_WRITE_INPUT_IDS_HLSL=1` rewrites it) and the program host includes it, keeping only the host-owned `br.parallax_*` ids; the contributor write is the module's `materialSurfaceWrite.hlsli` (`surface::kWriteInclude`) over `MaterialWriteSurfaceGuides`, with the host naming its eight targets through `MaterialsHostSurfaceWriteTargets` (the slot scan would otherwise ask contributors for the record pool and cursor); SARP's `SARPContributorAbiAudit` reads the module file; `materials_program_binding.hlsli` and `MaterialsHostTwoSidedFlip` serve the four consumers; `DeclareProgramHostReads` is the one list for both evaluations; terrain's `MATERIALS_FORM_MAX_CLOSURES` is 1. Gate: surface targets bit-identical on fixtures, gltfext, glint, kinds and gltfcoat (identity.y exact; identity.x and complex pixels' record offsets are allocation order, which varies between launches of one build); raster HDR differs between launches of one build in sharp highlights (post against post as far as pre against post), PT accumulations within launch noise (gltfcoat bit-identical); hair surfaces match on the pixels both launches cover, as A/A; grass not run live: its resolve's DXIL is the pre-stage instructions reordered (offline compile). Hair follow-ups (hair session): `host/hair/hairProgramHost.hlsli` includes `MaterialsShaders/include/materialInputIds.hlsli` instead of its copied ids; `host/hair/hairSurfaceWrite.hlsli` includes `MaterialsShaders/include/materialSurfaceWrite.hlsli`, then `Include/slab/surfaceContributor.hlsli` (a forwarder now) is deleted; `BrHairShaderInterfaces.cpp`'s comment names the module file. |
| OP5c.2 (explicit program hosts and names to the host) | Done 2026-12-11 | `materialProgram.hlsli` has no default host: without `MATERIALS_PROGRAM_HOST_FILE` it stops with `#error "materialProgram.hlsli: this shader names no program host; ..."`, and DXC's include stack names the shader (ctest `MaterialsProgramHostRequired`, `cmake/ExpectShaderCompileError.cmake` over `tests/data/materials_no_program_host_test.hlsl`). BR's bins, forward buckets, ray hit variants and path tracer hits get the define from `HostProgramBinDefines`; `RegisterContributorProgram` drops it, so grass and hair name their own hosts with unchanged define lists; the dicing passes' dispatch defines it in `clodProgramDisplacement.hlsli`; the two test shaders name the test host. The slab tile names are `Builtin::SlabTiles::{TileArgs,TileList,PixelList}` (BuiltinResources.h.json), gone from `Materials.h`. Root constants: the module's classification slots in `Materials/RootConstants/materialClassifyRootConstants.h` (staged into `MaterialsShaders/include/`), CLod's fetch and resolve masks in its headers, the host's in `shaders/PerPassRootConstants/materialsHostRootConstants.h` (`VISBUF_VOXEL_MATERIAL_BIN_INDEX` 12 moved from CLod, binding rows 18, ray hits 19; `kProgramBindingRowsConstant`/`kRayHitsConstant` removed; the terrain region classification's 0-1 named), and `BrMaterialEvaluation.cpp` static_asserts the four masks pairwise disjoint; no `UintRootConstantN` or numeric slot is left in the material evaluation shaders and C++ outside those headers. `LIGHT_GRID_FORWARD` is set by `clodHostShade.hlsli` (with an `#error` if the grid was included first with the opaque runs), no longer by CLod's AVBOIT and deep visibility shaders. Gate: build and ctest (173, one `BasicTelemetryTests` flake under -j16 that passes alone); offline DXIL byte-identical before and after for all 371 compiling variants of `sarp_compile_clod_shaders.py` (now `--output`), 36 AVBOIT shade / deep visibility variants over fixture programs with clustered lighting, and the three Reyes dicing passes over three generated displacement dispatches; demo surfaces bit-identical (fixtures deferred_vsm and stochastic with live forward buckets, gltfext; identity.y exact, identity.x and complex record offsets are allocation order), HDR and PT within same-build launch noise; SaveLab raster + stochastic with grass and terrain live (new `SARP_FRAME_CAPTURE_SURFACE_ANCHOR=DeferredShadingPass` captures grass surfaces): grass 37.7k pixels, all-simple headers, c.1-to-c.2 differences smaller on every target than c.2-to-c.2 between launches. Migration: the compile manifest's recorded program bundles lack the define, so the first preprocess drops them (425) and the first SaveLab launch compiled 19 pipelines; the next launch compiled none.
| OP5c.3 (unversioned contract ids) | Done 2026-12-11 | `clod.material.resolve`, `clod.material.shade` and `oit.fragment` lose their suffixes (CLodShaderInterfaces.h, the host files under `shaders/host/clod/`, CLod's and the transparency module's shaders, headers and READMEs, `docs/lighting.md`, the Transparency CMake comment); `OIT_FRAGMENT_VERSION`, `OIT_FRAGMENT_EXPECTED_VERSION`, the `#error` pair and the three providers' defines are deleted; `FacadeSample.cpp` uses `sample.view`, `sample.wind`, `sample.lighting`. The rule (OD24) replaces the "new id per incompatible change" clause in `ShaderInterfaceService.h`, `CLodShaderInterfaces.h`, `oitFragment.hlsli` and the Transparency README: an interface changes in place with its host implementations, and a change of meaning changes a signature. `DefaultShaderInterfaceService::RegisterInterface` throws `std::invalid_argument` for an id ending in `.v` and digits (`IsVersionedShaderInterfaceId`; `TestShaderInterfaces` checks three such ids and four that are not). OD26: the ten services' `kVersion`, the concept's requirement and the version parameter of `IModuleHost::QueryService`, `DefaultModuleHost::Provide`/`ProvideService` and `BrModuleHost::QueryService` are gone (the version-mismatch case left `ModuleHostTests`); `IModuleHost`'s comment and the ORGModuleServices README say C++ services never cross a DLL and the binary boundary is ORG's C contributor ABI (OD27). Untouched: `ORG_RENDER_GRAPH_API_VERSION_2`, `structSize`/`apiVersion`, the C service versions, SARP's C headers, `kModuleRootAbiVersion`, format and cache versions; stage records keep their names. Check: no `\.v[0-9]+"` interface id in code. Shipped after BF-47 (shader store keys; preprocess derives terrain evaluation) and the BF-41 note (SARP host exit). |
| OP5c.4 (fetch-only program-bin defines) | Done 2026-12-11 | `BrMaterialEvaluationProgramDefines` returns the fetch's defines only: a program bin's are `BrMaterialProgramDefines`, a terrain key's are the terrain resolve's. `PrecompileContentMaterialPrograms` drops the base defines for programs and the proxy in the same way. `GetShaderDefines(0)` was `PSO_SPECULAR_IBL` alone, which only `deferred.hlsl` and `lighting.hlsli` read, and the evaluation kernel includes neither: `dxc -P` of a program bin and a terrain bin gives identical text with and without it. Gate: the first SaveLab launch after the build (raster + stochastic, grass and terrain live), before any preprocess, made 208 requests: 176 hits, 32 absorbed, 0 compiled. Each re-keyed evaluation bin resolved to the existing artifact for its unchanged text, so its DXIL, and therefore the images, are bit-identical by construction. Captures across two launches differ only by launch noise (camera and time), as before. One preprocess: 37 programs (2 Reyes, 12 voxel, 3 proxy and 38 ray hit variants), 0 compiled, 74 absorbed. The next launch made 208 requests, all hits, 0 absorbed and 0 compiled, with `shader_compiles=0` throughout. The compile manifest's 103 recorded evaluation-bin lines under the old keys were filtered out before that preprocess. Elsewhere a replay re-resolves them as absorbed, harmlessly. P3, a lone compile: SaveLab program `p_c23021877d915ecb` with the deployed `dxcompiler` 1.10.2605.37 and no debug info (13,552 non-blank preprocessed lines; the BRSL slot rewrite emulated). DXC's `-ftime-trace` gives a 2.82 s compile against stage 4f's 6.3 s (4f's was with debug info and in parallel; P3's table had 2.37-2.40 s for another program). The frontend is 69 ms (2.5%) and the optimizer 2.65 s: the always-inline inliner takes 1.61 s (0.73 s of it cloning), mostly `MaterialsEvaluateFittedKernel` and the `MaterialsFit*` fold and merge, and loop unrolling takes 0.55 s. `-ftime-report` pass totals were 2.66-2.69 s over three runs. A smaller include set would therefore save under 3%, so it is not done. The remaining lever is the fit kernel's shape (its inlined call tree and unrolled loops) or DXIL libraries, which belongs to later work. Build and ctest: 173 of 173 (one `BasicTelemetryTests` fast-fail under -j16 that passed alone and on a full rerun). |
| OP5c close-out | Done 2026-12-11 | All four stages shipped. The two dead host interfaces and the copied host glue are gone (c.1). Every program shader names its host, the slab tile names and root-constant ranges belong to their owners, and `LIGHT_GRID_FORWARD` is set by the host (c.2). Contract ids and C++ services carry no hand versions, and registration rejects a `.vN` id (c.3, OD24, OD26 and OD27). Evaluation bins carry only the fetch's defines (c.4). Fixed alongside: BF-47 (shader store keys matched between preprocess and runtime; terrain evaluation variants derived from code) and BF-41 (SARP host exit). Every stage's gate held: images bit-identical or within same-build launch noise, and a warm SaveLab launch compiles 0 shaders after one preprocess. Open: c.1's hair follow-ups (hair session: `hairProgramHost.hlsli` to the generated input ids, `hairSurfaceWrite.hlsli` to the module write, then delete `surfaceContributor.hlsli`); P3's fit-kernel compile cost. Next: OP6b and OP6, when the owner confirms. |
| OP6.1 (coverage UV set) | Done 2026-12-11 | `clod.material.raster` changes in place. The host names each raster material's coverage UV set with `ClodHostCoverageUvSet(rasterMaterial)`, defined in `clodHostCoverage.hlsli`, so the raster and the ray interfaces both supply it. CLod decodes that stream at every alpha-test site: `clusterRasterMesh.hlsl` (the one mesh shader behind the visibility, VSM, deep visibility and AVBOIT capture and shade pixel shaders), `softwareRaster.hlsl`, and `clodRayTracingHits.hlsli` (inline ray alpha tests: stochastic visibility, ray-traced shadows and the path tracer). The mesh shader includes the raster host only in its alpha-tested variants. The coverage row stores the set in `reads` bits 16-19 (`kMaterialCoverageUvSetShift`, `MATERIAL_COVERAGE_UV_SET_SHIFT`). `BuildCoverageRow` writes the program row's `uvSet`; the description's row stays on set 0. `SameCoverage` compares the set, so a row on another set drops its OMMs, which the offline bake makes on set 0, and is counted as differing. The `coverageUvSet` count is now applied, not just counted: the log reads "on a UV set other than 0 (applied)". §16 item 20 needed no change: class 1 already admits an affine transform from instance constants (MaterialCompiler's `transformed`; the `dynamic_transform` and `uv1` cases in MaterialCompilerTests are Canonical), and the row already carries it. Fixtures (`make_fixtures.py`): `masked_card_uv1.glb` has its base colour on TEXCOORD_1, which holds the card's UVs turned a quarter, halved and offset; `masked_card_uv1_twin.glb` has those UVs as its only set. A new `MaterialBaselines.cs` layout, `coverage` (with `SLAB_COVERAGE_CARD`), puts one card on the floor with its shadow in view. Gate (demo, EXACT, deferred_vsm, stochastic and pathtraced at 64 spp): **UV-1 card against its twin:** depth, base colour, normal-roughness, specular-AO, slab header and record offsets are byte-identical in both raster modes, and the path-traced accumulation is byte-identical. The HDR passes the stochastic tolerance profile. In deferred_vsm only `tile_max` fails (0.065 against 0.033): the difference is speckle in the shadow penumbrae, larger than two launches of the twin itself (0.019). The likely reason is that the twin is a different mesh: with one UV set its vertex layout, and possibly its clusterisation, differ, which moves the VSM penumbra filtering. A wrong coverage set gives cell-sized errors, tile_p95 0.26. **The same card on the pre-stage shaders:** it shows the 8 x 8 checker of UV 0 in the visibility buffer, its VSM shadow and the path tracer (193k depth words differ; HDR tile_p95 0.26 and 0.20). **UV-0 content (the `fixtures` layout, which has `masked_card`), pre-stage shaders against post with the same exe:** every surface target except identity is byte-identical. Identity is allocation order and differs in A/A too. HDR and PT differences are at the size of a same-build A/A launch pair, in the same tiles (metal-sphere highlights; card region max 0.43 against A/A 0.35, PT card region equal). **SaveLab** (raster + stochastic, grass), after one preprocess (16 compiled, the changed CLod shaders): 208 requests, 208 hits, 0 compiled, with 403 tested rows exact and 0 on another UV set. The `[Static]` counts match the pre-stage run except publication revision counters and draw-set insert calls, which also vary between two post-stage launches, as do the grass and streaming counters. **Build and checks:** ctest 173 of 173. `sarp_compile_clod_shaders.py` compiles 371 of 375 variants; the same 4 fail as before (three stale fixture programs and the terrain-only reflection shade). Open: a description-path (gap) row with base colour on a non-zero set still tests set 0, because MaterialData has no base colour UV set. AVBOIT's alpha-tested variants take the mesh shader's stream but have no content: no blended row is alpha tested. |
| OP6.2a (micromaps from the coverage row; class counts) | Done 2026-12-12 | OP6.2 splits in two: **a** (this row) bakes opacity micromaps from the material table's coverage row instead of the description; **b** bakes class-2 coverage slices into mask textures that run as class 1 (and so bake their micromaps from the mask). **CLod:** the bake classifies against the host's coverage, not a material: `CLodCache::OpacityMicromapCoverageKey` (up to two reads, each a texture key and a channel; UV set; affine transform; factor; cutoff) replaces `OpacityMicromapMaterialKey`, `kOpacityMicromapCacheVersion` 3. `opacityMicromapBake.hlsl` takes a coverage record (two reads with their channels in the flags word) and the UV pass a UV set (`CLodOmmOfflineConstants::uvSet`); `clodOpacityMicromap.hlsli` reads each read's channel (`CLodRtOmmTexture::channel`). **BasicRenderer:** `BasicRenderer/Assets/MaterialCoverage.h` (public): `MaterialCoverage` (the coverage row before its textures become descriptors), `MaterialCoverageOmmIdentity`, `DescriptionMaterialCoverage` and `ContentMaterialCoverage` (convert, compile and derive the row as a content bind does, else the description's). The material table's row carries its own identity: the description's when the program's row computes the same coverage (`SameCoverage`, as before, so the identity does not move when the program binds), else the program row's, UV set and transform included; it no longer drops to 0 when the row differs. `Material` computes the description's identity through the same function, and a UV transform no longer zeroes it (`SetUvTransform`). The coverage log line adds bound programs by coverage class. **SARP:** the preprocessor's bake (`OpacityMicromapBake`) takes each alpha-tested material's coverage from `ContentMaterialCoverage`, once per material; the CPU applies the transform to the decoded corner UVs and moves each triangle by whole periods into [0, 1); the stage prints materials by coverage class. **Gate:** `build.cmd 16 all` clean; ctest 175 of 176, the one failure `RendererBuildInputAudit` reporting the four new files untracked (0 violations against an index with them added). Preprocess (SaveLab): 3246 alpha-tested meshes baked (all, the identities changed), 2.1M triangles, 1.13M with a micromap, 160 MiB; micro-triangles transparent 24.9%, opaque 41.8%, unknown 33.3%; **classes:** alpha-tested materials 2526 class 1 from programs, 0 of classes 0, 2 and 3, 4 from the description; at runtime 3256 bound programs class 0, 559 class 1, none of classes 2 or 3 (imported content is all class 0 and 1). **Micromaps against any-hit:** `SARP_OMM_ANALYZE_VERIFY=1` checks every known micro-triangle against the sampler at 87 points: 0 of 43.2 billion points disagree. **SaveLab path traced** (r20, 2-state default): groups loaded 829-833, instances alpha 46746 with micromaps 46388; 683 asked-for files are missing, 673 of them merged containers (the open item of SARP's docs/path_tracing.md) and 10 a runtime material the bake does not see (D21); both were not asked for before, because their coverage has a UV transform. PathTracePass 9.21-9.39 ms with micromaps, 13.72 ms with `SARP_RT_OMM=0`; 213 requests, 0 compiled. An image comparison of micromaps on against off was not taken: the SARP host has no HDR capture (frame.capture reads the surface targets, before lighting), and the demo has no baked micromaps; the verification above is the equality check. **Demo:** baselines, reflections, dynamic, instance, instance-pt, growth, growth-pt, lifetime: every surface target byte-identical except identity, raster HDR mean 0.04-0.45%, path traced tile_max at most 0.0064; 0 compiled. Resize failed once on C1's stale-timeline-handle flood (2532 lines, not in the reference) and passed on a second launch. **SaveLab pre against post is not valid in this stage:** `Material.cpp` is in the import converter fingerprint, so the post preprocess rewrote the NIF payloads under a new fingerprint and the pre exe's asset caches fail (2644 'asset cache failed unexpectedly', 15320 objects and 907 rows against post's 16873 and 3813). Post against the reference: objects 16873 equal, rows 3813 (3814, load order), picks equal, 0 compiled (204-208 requests), 2 error kinds. EvaluateMaterialGroupsPass post 1.141 and 1.125 ms against OP6b.5's post 1.083 and 1.091 (+4%, across sessions; the stage changes no evaluation code). Next stage's pre side, taken at this commit, compares again. |
| OP6.2b (class 2 baked into masks) | Done 2026-12-12 | **SlabCore:** `slab::mg::BakeCoverageMask` (`MaterialCoverage.h`) evaluates a class 1 or 2 coverage with the reference interpreter at the texel centres of the unit square of the one UV set it reads (texels from the caller's `TexelFixture`, threaded), into an R8 mask; its `CoverageRow` reads the mask (`kCoverageMaskRole`, red) on that set with the identity transform, factor 1 and the cutoff, so raster, VSM, rays and the micromap bake test it as any class 1 row. A coverage periodic in the unit square samples with wrap and is exact to the mask's resolution; any other is held in the square and clamped outside (row not exact). Opaque, class 3, constant and two-UV-set coverages are refused with a reason. `SampleCoverageMask` is the linear sampler's top-level read. The coverage expression is shared with `DeriveCoverageRow` (`FindCoverageExpression`); a root that is neither a coverage output nor a Weight is evaluated per point (`texture_mix`). **Gate test** (`MaterialCompilerTests` "coverage masks"): `two_textures`, `noise_field` (new: noise at 6 cells per unit around the cutoff), `texture_mix` and `factor` masks at 128 x 96 against the programmable twin (the reference's coverage of the source graph) at 3000 points off the grid (in [-0.75, 1.75] when wrapped): 0, 4, 3 and 1 points test differently, every one within one texel of the twin's boundary; the same check with the mask read three texels off fails, so it discriminates; bakes take 3-70 ms. **Fixture:** `baked_coverage.mtlx` (two textures at scales 4 and (3, 2) of UV set 0, times 2.2; class 2, its mask periodic; `MaterialCompilerFixtureTests` checks both); fixture count 28. **Masks from known usage, before the first frame:** the demo's `material.program` bakes a class 2 program's mask before posting the bind (procedural textures through their CPU twin; `mask_size`, `mask_out` PGM), and `MaterialProgramBinding::coverageMask` carries it. `MaterialManager::BindMaterialProgram` uploads it (one level, R8, wrap or clamp sampler) through the material transfer service and holds the binding until the image is shader-ready (checked each `ProcessPendingMaterialUpdates`), then binds program and coverage in one mutation, so no frame renders the program without its mask. A mask read names no streaming id (every `TextureAsset` has one; a mask's would resolve to an unregistered streaming row, which discarded the whole card on the first try). Scripted class 1 and 3 bindings keep the description's row as before. **Content:** no importer emits class 2, and no content path bakes masks (W14): class 2 content logs an error per row and counts "class 2 rows with no mask"; the SARP micromap bake prints an `error:` line for class 2 materials; `materials_gate.py` fails the preprocess on a non-zero "2 bakeable" and a SaveLab launch on a non-zero "class 2 rows with no mask". The coverage log line adds "rows on a baked coverage mask" and that count. **Gate:** `build.cmd 16 all` clean. ctest 174 of 176 under -j16: `BasicTelemetryTests` (0xc0000409, the known -j16 flake) and `OpenRenderGraphCopyQueueUploadTests`, both untouched by the stage and both passing alone. Preprocess: 37 programs, 0 compiled, class 2 alpha-tested materials 0. Demo: every scenario passes against the reference (surfaces identical except identity, raster HDR mean 0.04-0.46%, PT tile_max at most 0.0027), 0 compiled. New scenario `coverage-mask` (`MaterialBaselines.cs` coverage layout with `SLAB_COVERAGE_PROGRAM=baked_coverage.mtlx` on `masked_card.glb`): the 256 x 256 mask bakes in 28 ms and binds one row; the card shows the mask's ellipses in deferred_vsm, its VSM shadow and the path tracer alike; reference taken. SaveLab pre, post, pre, post (valid pre side: no fingerprinted file changed): objects 16873 everywhere, 0 compiled, coverage line 0 class 2 and 0 masks; rows 3813 post against 3814 pre and picks' table indices differ (load order, as OP6.2a); post1 logged "Static scene cut has owned groups but no selectable pages" once (an intermittent static streaming kind seen in older runs, docs/frame_graph_composition_plan.md; post2 and both pre launches did not). **EvaluateMaterialGroupsPass recheck:** pre 1.072 and 1.115 ms, post 1.084 and 1.084 ms: post inside the pre launches' spread, so OP6.2a's +4% was session drift. OMM-on against OMM-off images: not applicable (no class 2 content reaches the micromap bake; the demo bakes no micromaps). Open: masks have one level (distant cards alias as an unfiltered alpha texture would); W14. |
| OP6.3a (raster sample and host coverage hook) | Done 2026-12-12 | **CLod:** `clodRasterSample.hlsli` (new, staged) defines `CLodRasterSample` (raster material, uv; on request position, instance (draw record, assembly transform) and UV sets 0-3) and the request bits the host sets per bucket through `CLOD_HOST_RASTER_SAMPLE_REQUIREMENTS` (default 0); per-frame values such as time are the host's. The mesh shader writes the requested fields into `VisBufferPSInput` (VSM path included, its position from the triangle filter's groupshared copy); `CLodRasterSampleFromInput` rebuilds the sample in the pixel shader. The pixel hook changes in place: `ClodHostAlphaTest(uint, float2)` is now `ClodHostRasterCoverage(CLodRasterSample)`, called by the five raster outputs (visibility, VSM, AVBOIT shade and capture, deep visibility). CLod names no material concept. **Host:** `clodHostRasterMaterial.hlsli` implements the hook with the same row test as before. Behaviour-identical: at requirement 0 the 28 CLod variants whose DXIL changed are instruction-equivalent (phi operand order only), 373/377 compile as before; with requirements 0xF3 the alpha-tested mesh variants and the visibility and VSM pixel shaders compile. **Gate harness:** the pre side swaps every staged module shader tree (the first SaveLab attempt mixed post CLod shaders with HEAD host headers and stalled, D22), each launch has a 90 s wall limit and is stopped by pid with its last log lines on timeout. **Gate:** `build.cmd 16 all` clean; ctest 176 of 176; preprocess 37 programs, 0 compiled; demo every scenario passes against the reference; SaveLab pre, post, pre, post: objects 16873 everywhere, 0 compiled, 4 picks match, no post-only errors, EvaluateMaterialGroupsPass pre 1.055 and 1.128 ms, post 1.117 and 1.100 ms (inside the pre spread). New rows: D22 (a failed raster pipeline stalls static import silently), D23 (host crash on shutdown during load, once). |
| OP6.3b (class 3 coverage in raster bins) | Done 2026-12-12 | **CLod:** the software rasterizer hands its per-sample hook the raster sample: `ClodHostAlphaTestFailed(ClodHostAlphaMaterial, CLodRasterSample)` changes in place (was uv and its gradients). `CLodRasterSample` gains gradients (`gradients` 1: uv, position and UV set steps per pixel, which the software rasterizer fills from the triangle; the hardware hook takes ddx/ddy). `softwareRaster.hlsl` keeps the requested positions in groupshared and the instance and UV set streams per cluster, only when the bucket's `CLOD_HOST_RASTER_SAMPLE_REQUIREMENTS` asks. CLod names no material concept. **Host:** `MaterialRasterFlagsCoverageProgram` (bit 4) with the program slot in bits 22-31 marks a coverage bucket (no shading variant, no transparent surface). `BrMaterialProgramTable` gives a masked class 3 program without displacement a coverage bucket per geometry key, compiled with `BR_MATERIALS_COVERAGE_PROGRAM` and the sample requirements its coverage slice needs (`BrCoverageRasterSampleRequirements`: position and instance for world values, instance for per-instance constants, the UV sets it names). It requests the five pipelines (hardware visibility multi and single view, VSM; software visibility and VSM) at the first commit and moves the row in through the row record's bucket entry once all are Ready; until then the row keeps the description's row test. `clodHostRasterMaterial.hlsli` runs `MaterialsEvaluateCoverageKernel` in both hooks through the program host's new raster mode (`MATERIALS_HOST_RASTER_SAMPLE`: geometry from the sample only, geometric normal, no colour or tangent frame, no footprints, closure tables stubbed); `clod.material.raster` lists the program host's resources but footprints. The preprocessor compiles content coverage buckets (`PrecompileContentMaterialPrograms`; SaveLab content has none: 0 programs, 0 pipelines). **Fixture:** `programmable_coverage.mtlx` becomes two-sided (its single-sided bucket cast no sun shadow); demo `material.program` binds it in `MaterialBaselines.cs` coverage scene with material time held at 0, `SLAB_COVERAGE_SOFTWARE=1` sends the card to the software rasterizer; gate scenarios `coverage-program` and `coverage-program-sw`, references taken. Raster and VSM show the program's world-noise dissolve in the card and its shadow; software and hardware agree but for edge pixels; rays still test the row (OP6.3c). **Checks:** requirement 0 DXIL (207 of 211 CLod and materials variants compile pre and post, the 4 failures the harness's own) is byte-identical except `wg-sw:rigid0` (work graph software raster: 6 instructions fewer, a compare and phi reshaped); with the fixture's program the hardware, single view, VSM and software mesh/compute variants and the visibility and VSM pixel shaders compile at requirements 0, 0x3 and 0xF3 (22 of 22 each). **Gate:** `build.cmd 16 all` clean; ctest 176 of 176; preprocess 37 programs, 0 failed, class 2 0; demo every scenario passes against the reference; SaveLab pre, post, pre, post: objects 16873 everywhere, 0 compiled, 4 picks match, no post-only errors, EvaluateMaterialGroupsPass pre 1.064 and 1.085 ms, post 1.095 and 1.103 ms (0.9% over, limit 3%). |
| OP6.3c1 (class 3 coverage in inline ray queries: the coverage dispatch) | Done 2026-12-12 | OP6.3c splits in two: **c1** (this row) takes §16 item 6's generated switch for every inline ray query; **c2** gives the path tracer an any-hit per coverage program and its inline shadows a dispatch in its own host mode (W16). **Module:** `ProgramSourceStore` keeps a second case set beside displacement's (the `DisplacementDispatch` struct becomes `ProgramDispatch` in place): `CoverageCase` (a masked program with class 3 coverage, the low 32 bits of its key), `AddCoverageCase`, `CoverageTarget`, `WriteCoverageSet`, and the generated `MaterialsPrograms/c_<id>.hlsli` with `MaterialsCoverageDispatch(caseId, sample, row, out covered)`; `ProgramRuntime` registers a program's case. **CLod:** `CLodRtTriangleIsTransparentAt` builds a `CLodRasterSample` at the hit (uv, and on the row's request position, instance and UV sets, with ray cone gradients) and hands it to `ClodHostRayAlphaTransparent`; `clod.material.ray` gains `ClodHostRaySampleRequirements`. Two host services, `CLodHostServices::rayHitDefines` (`CLodHostRayHitDefines`, added to `rayTracedVisibility.hlsl`'s pipeline) and `declareRayHits` (called by `DeclareCLodRayTracing`). CLod names no material concept. **Host:** the row record gains `coverage` (case, sample bits; 48 bytes), filled while a row is bound. `clodHostRayMaterial.hlsli` runs the case through the program host's raster sample mode when the pass has the dispatch, else the row test. BasicRenderer's ray passes take the defines through `CLodRtHitDefines` (ray traced shadows, reflections, lens flare sources) and stochastic lighting's trace and reference through the new `StochasticLighting::Options::visibilityDefines`. Every tracing pass declares the program host's reads (`declareRayHits`). A new dispatch rebuilds the graph (`RendererFrameUpdate.cpp`). Class 3 rows get no opacity micromaps (`MaterialCoverageOmmIdentity`, `SlotCoverage::programmable`). The preprocessor writes the content's coverage dispatch and compiles every recorded ray tracing pipeline again with it (`PSOManager::PrecompileRecordedShaderBundlesWithLeadingDefines`, `CLodRtHitShader`). With no case there is no dispatch and those pipelines are unchanged: SaveLab content has none ("coverage dispatch none over 0 programs"), so the precompile path is not exercised there. **Checks:** with the demo's dispatch, all nine ray kernels (shadow trace and filter, reflection trace and clear, lens flare sources, stochastic reference, trace arguments and trace, CLod ray traced visibility) compile offline with and without it (18 of 18). The path tracer's library failed with the dispatch, on a `SLAB_TABLE_*` redefinition and on the conflicting host mode, so it stays out (W16). Stochastic lighting's sun shadow of the card changes from the row's checker to the program's dissolve, matching the VSM. **Fixture/gate:** the gate scenario `coverage-program-rays` uses the coverage scene with ray traced sun shadows and reflections in the deferred mode. It leaves out ray traced primary visibility, whose graph build fails before this change too (D24). References for it and `coverage-program` taken. **Gate:** `build.cmd 16 all` clean; ctest 176 of 176; preprocess 37 programs, 0 failed, class 2 0, coverage dispatch none; demo every scenario passes against the reference (`coverage-program-rays` had none); SaveLab pre, post, pre, post: objects 16873 everywhere, 0 compiled, 4 picks match, no post-only errors, EvaluateMaterialGroupsPass pre 1.073 and 1.082 ms, post 1.092 and 1.080 ms (within the pre spread). New rows: W16 (path tracer and stale dispatches test the row), D24 (ray traced primary visibility in the demo's coverage scene). |
| OP6.3c2 (class 3 coverage in the path tracer) | Done 2026-12-12 | **Host:** the path tracer's library compiles with the ray hit defines (`MakePathTraceState` puts `CLodRtHitDefines` ahead of the lens's), so its any-hit shaders (`PathTraceRadianceAnyHit`, `PathTraceShadowAnyHit`) and its inline shadow rays run the coverage dispatch's switch (`clodHostRayMaterial.hlsli`). Its program closest hits compile without it, against the main library's slot list, as before. `pathTrace.lib.hlsl` includes `slabTableLoads.hlsli` ahead of the hit test, so the slab tables take the real loads. With the c1 order, the dispatch's stubs redefined `SLAB_TABLE_*`, and DXC's `-WX` made that an error. The preprocess writes the coverage dispatch before the path tracer's libraries and compiles each main library (default and per polynomial lens) with its defines first (`PrecompilePathTraceProgramLibraries(..., leading)`). Not an any-hit per coverage program: a hit group is per TLAS instance, and an instance can hold several rows (W17). **Checks:** the library compiles offline with and without the demo's dispatch. In `coverage-program` the path traced card and its shadow change from the row's checker to the program's dissolve, matching raster. Reference retaken. **Gate:** full build, ctest 176/176, preprocess (37 programs, 0 gaps; static import 1181 requests, 3 compiled, 0 failed). Demo: 0 compiled in every scenario; `coverage-program`'s path traced captures changed as intended (tile_max 0.80, mean 4.0%: the card and its shadow show the program's dissolve, as raster does, not the checker) and were retaken as reference; raster captures and every other scenario within threshold. `resize` failed once on the stale timeline handle flood (C1, pre-existing) and passed on rerun. SaveLab pre/post/pre/post: 0 compiled, counts match, 4 picks match, no post-only errors; EvaluateMaterialGroupsPass pre 1.083/1.048, post 1.057/1.026 ms. W16's path tracer part closed; new rows W17 (switch in the generic any-hit), D25 (one graph build after the dispatch rebuild failed, "TextureStreamingFeedbackBuffer is not materialized"). |
| OP6.3d (AVBOIT throughput-only kernel, class 3 cost; closes OP6.3) | Done 2026-12-12 | **Throughput kernel:** `MaterialsEvaluateThroughputKernel` (`materialKernel.hlsli`; the surface slice's C and U, no form, fit or feedback; absent under `MATERIALS_KERNEL_COMPOSE`, where compose changes them) behind clod.material.resolve's `ClodHostEvaluateThroughput`, an opaque `ClodHostThroughput` and `ClodHostThroughputThrough`. `AVBOITCapture.hlsl` (occupancy and capture) loads it through `ClodLoadTransparentThroughput` and no longer includes the shade interface; the shade pass keeps the fitted kernel. The host hands back C and U and CLod makes Q after its early return: a Q made in the host crossed the return as a vector phi and DXC lost "gray stays gray" (+0.003 ms in capture). DXIL of the demo's blended programs: capture and occupancy -72%/-77% (noise programs), -28%/-29% (textured), unchanged for constant ones. New fixture `programmable_blend.mtlx` (blended soft dissolve, 29 fixtures). **Cost per program:** `materials_gate.py cost` profiles the close-up coverage card (deferred_vsm, stochastic, path traced) with `programmable_coverage.mtlx` (class 3) and `baked_coverage.mtlx` (class 2) and reports class 3 over class 2 per pass, and the AVBOIT sheet pre against post. Class 3 over class 2: `RasterizeClusters` +0.127 ms (0.219 against 0.092, the coverage bins), VSM raster +0.000 (0.003), `StochasticTrace` +0.008 (0.055 against 0.047), `PathTracePass` -0.7 ms (6.54 against 7.22: the dissolve clears more of the card), so W17 does not matter now (row updated). AVBOIT pre against post: capture 0.040/0.045 against 0.040/0.042 ms, occupancy 0.064/0.066 against 0.066/0.066, shade 2.29 against 2.27: unchanged at this size. Classes 2 and 3 pre against post: within the 3% bound. **Fixed:** `coverage-program`'s c2 reference showed the glTF checker (captured before the coverage bucket went live); `material.programs` reports `coverage_live_rows` and `MaterialBaselines.cs` waits on it under `SLAB_COVERAGE_LIVE=1` (the class 3 scenarios and the cost step); the three class 3 references were retaken and a rerun passes (raster mean 0.21-0.26%). New D26 (a program bound to a material of another alpha mode keeps the material's path). **Gate:** full build; ctest 175/176 (BasicTelemetryTests 0xc0000409, C6, passes alone); preprocess 37 programs, 0 gaps, static import 1181 requests, 0 compiled. Demo: 0 compiled in every scenario; all within threshold except `coverage-program` (fixed above); new `coverage-program-avboit` (deferred_vsm, stochastic; not path traced, which draws no blended content) against a pre reference mean 0.18-0.23%. SaveLab pre/post/pre/post: 0 compiled, counts (16873, 14, 3813) match, 4 picks match, no post-only errors; EvaluateMaterialGroupsPass pre 1.058/1.103, post 1.106/1.089 ms (within spread). **OP6.3 gate column:** programmable-coverage fixtures in raster (`coverage-program`, `-sw`), shadows (VSM in both, ray traced in `-rays`, path traced in `coverage-program`), rays (`-rays`: inline shadows and reflections; stochastic; path tracer any-hit) and AVBOIT (`coverage-program-avboit`); class 3 cost reported per program (`cost`); classes 0 to 2 unchanged in time (cost's class 2 pre/post, SaveLab's EvaluateMaterialGroups). |
| OP6.4 (displacement slices) | Done 2026-12-12 | **SlabCore:** `GeneratedProgram::displacementKey`, an FNV-64 of `EvaluateDisplacement`'s text (0 without a displacement output). The compiler's canonical post-order visits the displacement output first and the generator emits its function first, so equal displacement subgraphs give equal text (node, constant-slot, role and sample indices); programs without displacement generate the same text as before. `slab::mg::library::DisplacementBound`. **Module:** a displacement case is the low 32 bits of the key, and programs with equal keys share one case (`ProgramSourceStore::AddDisplacementCase` takes the key; the displacement set's lines carry it as a 4th field, and older lines are skipped). **Host:** the row record's displacement entry is a `uint4` (case, instance row, UV set, bound; `RowRecord` 56 bytes). The bound comes from the binding (`MaterialProgramBinding::displacementBound`). `clodProgramDisplacementEntry.hlsli` (new) loads it; the program path's dicing (`clodHostDisplacement.hlsli`), Reyes candidacy (`ClodHostHasMeaningfulDisplacement`: bound > 1e-5) and Reyes fetch (`materials_program_pixel.hlsli`) read only the entry. `MaterialInfo` is read for displacement only on the fixed (terrain) path, and the program path no longer checks `heightMapIndex` (a missing texture already reads 0). A content row whose program is not yet live is no Reyes candidate (before: Reyes, undisplaced). Fixed: `clodDisableReyesRasterization` set while path traced was lost. **Fixtures:** `make_fixtures.py` writes `displaced_panel.usda` and `displaced_checker_panel.usda` (equal displacement slices, different surfaces); `MaterialBaselines.cs` layout `displacement`; gate scenarios `displacement` (deferred VSM, stochastic) and `displacement-rays` (ray traced shadows and reflections). **Gate:** full-build, ctest 176/176, preprocess (37 programs, 0 gaps) PASS. Demo: every scenario PASS (`coverage-program-rays` logged one `Failed to set DLSS constants` and passed on rerun). The displaced panels equal the pre (stage 4c2 path) reference except one or two pixels of normal-roughness per capture at byte-identical depth (D29, Reyes visibility ties; W20). The two panels share one case (dispatch over 1 program, pre 2). SaveLab pre/post/pre/post: counts equal (16873 objects, 14 programs, 3813 rows), post 0 compiles, picks match; EvaluateMaterialGroupsPass pre 1.087/1.093, post 1.051/1.097 ms. SaveLab content displaces through one shared case (post: dispatch over 1 program; pre grew to 2 at runtime and compiled `ReyesPatchRasterCS`). New rows: D29, W19, W20. |
| OP6.5 (program raster keys; empty steps; closes OP6) | Done 2026-12-12 | **Raster keys:** a bound program's alpha test and two-sided (its coverage and metadata) now choose the raster bucket its row draws in, instead of being counted (Materials_Cutover.md stage 10). `BrMaterialProgramKeyFlags` maps them as `PickTechnique` does (alpha test draws double-sided). `MaterialManager::UpdateRowRasterKeys` compares the key with the material's technique flags, which the row now carries (`MaterialUsageBatchEntry` and `MaterialRowArtifact` `techniqueRasterFlags`, `techniqueBlend`: a first use through a usage reservation applies the row before the material is active, so the active material cannot supply them). A key that differs goes to `BrMaterialProgramTable::SetRowRasterKeys`, and `CommitKeyBuckets` acquires a bucket per key (with `Skinned` when skinned geometry exists) and requests its visibility, VSM and software pipelines. The upload gives a keyed row's record that bucket through `forwardBuckets`, the remap forward and coverage buckets already use (W21). Excluded: blended, displacing and class 3 programs, and blended or displacing materials. The preprocess compiles the six key flag sets' pipelines with the coverage buckets, so a key never compiles on demand. `material.programs` reports `key_live_rows`. UV sets and vertex colour are not bucket keys: the raster sample requests them per bucket from the row record already (OP6.3a), and the evaluation reads them per program. **Empty steps:** each evaluation step's `ExecuteIndirect` takes its bin's pixel count as the count buffer, capped at one command (`PassBindings::counts`), so an empty bin dispatches nothing. Three interleaved SaveLab runs show no gain above the launch spread (the step's bind stays), so the programs-on overhead is closed as attributed: about 0.02 ms to the empty steps' binds, the rest to the programs' own per-pixel cost. **Harness:** `PreSide` also swaps the deployed program archive's dispatch sets for the pre bundle's (`PROGRAM_SETS`, W12). That was the OP6.4 pre launch's `ReyesPatchRasterCS` compile: the post preprocess's `displacement_set.txt` made the pre host seed one case and grow to two at runtime. The `materialRowRecord.hlsli` miss showed the pre side reading its own header, so the shader trees do not leak. W19's re-assert is gone (the pre bundle has the Reyes setting's fix). The bound stays the host's: a MaterialX displacement port has no range, so the demo cannot derive the bound as content does. **Fixtures:** `keys_card.glb` (opaque, one-sided, facing away) bound to `baked_coverage.mtlx` (masked, two-sided) under `SLAB_COVERAGE_KEYS=1`, and its twin `keys_card_twin.glb` (the material itself masked and double-sided). The gate's `TWINS` compares `keys` with `keys-twin` in the same run, so the program's key must draw as the material's would. **Gate:** full-build, preprocess (37 programs, 0 gaps; static import 1219 requests, 3 compiled, 0 failed) PASS; ctest 176/176 after `PipelineRecipeTests` learned the count buffer. Demo: every scenario PASS with 0 compiles (`keys` vs `keys-twin` raster mean 0.06-0.25%, surfaces identical). `coverage-program` (`Failed to set DLSS constants`) and `displacement-rays` (D31, a shutdown leak) failed on errors only and passed on rerun. The pre side's `keys` vs `keys-twin` fails (tile_max 1.16), so the scenario discriminates. SaveLab pre/post/pre/post: 0 compiles, counts equal, 4 picks match, raster keys differing 0/0 (no key buckets), `EvaluateMaterialGroupsPass` pre 1.075/1.087, post 1.102/1.072 ms (within spread). hdr-noise PASS (post-pre tile_max 0.898/0.710, mean 0.34/0.32%, within pre-pre and post-post). New rows: D30 (runtime dispatch growth compiles on demand for programs the preprocess did not see), D31, W21; W12 extended; W19 dropped; the programs-on overhead attributed. |
| OP6 close-out | Done 2026-12-12 | All five stages shipped (OP6.1 to OP6.5; OP6b ran alongside). Coverage reads its UV set; micromaps bake from the coverage row; class 2 bakes into masks; class 3 coverage runs in raster bins, inline rays, the path tracer's any-hit shaders and AVBOIT; equal displacement slices share one case; a program's raster key chooses its bucket. Open for later phases: D21, D22 (the no-escalation part), D23, D24, D25, D26 (a program bound across alpha modes keeps the material's path), D29 (Reyes ties), D30 (dispatch growth compiles on demand), D31; W17, W20, W21 (re-intern mesh records on bind). |
| OP6b.1 (resource ownership: exports, kept state, publication service) | Done 2026-12-11 | Per [Module_Resource_Ownership.md](Module_Resource_Ownership.md) §5 (OD21, C); §7 there lists the departures. **C1, ORG:** `ModuleManifest::exports` (logical name, kind, `ResourceLifetime` Frame, Persistent or Published) and `ModuleBindings::supplied`. The graph registers a module's export provider after its `PrepareForBuild` (`IRenderGraphExtension::GetExportProvider`, which a host's wrapper such as BasicRenderer's `EpochTaggedExtension` forwards; null means the extension itself), leaving out supplied keys. After the gather every unsupplied export must be provided; a missing export, the host registering an unsupplied export, a module registering a supplied one, two extensions exporting one host name, a supplied name that is no export, and a name both imported and exported each fail naming module and export. Kept state: `RenderGraph::KeptState<T>(*this)` keyed by the extension's registration id, in a `KeptStateStore` each `GraphHost` graph shares; `RemoveExtension` keeps it (BasicRenderer removes and re-adds extensions to change the set), `GraphHost::DropKeptState` drops it. **C2, ORGModuleServices:** `IModulePublicationService` (families, intents with patch writes, groups, resolvers) and `DefaultModulePublicationService` over `async::StateGraph`, in its own target `ORGModuleServices::ModulePublication` so the base library needs no state graph; `DefaultModuleHost::EnablePublication` answers it from `QueryService`. BasicRenderer's implementation over its state graph moves to OP6b.2 with its first user; the facade's render extent to OP6b.3. **First user:** Transparency's `OitAvboitPersistentState` leaves `ProducerPersistentState`. The "Oit" manifest exports 14 resources (DepthBounds Persistent, the rest Frame); the fit state and depth bounds are kept state; the extension no longer calls `RegisterProvider`. **Tests:** ORG ModuleBindingsTests cover each export case above (unbound, bound, supplied read by a module pass, wrapped provider, every failure), and kept state across `RequestRebuild` and remove/add, a type mismatch and `DropKeptState`. ORGModuleServices `PublicationServiceTests` (WARP; built by hand, SARP's tree does not enable the state graph option): a table grows over 12 posts and 5 capacities while 15 frames run, every frame's readback equals the version that frame accepted, a group's two families always bind equal revisions, patch writes and a GPU-written family land. **Gate (demo, sheets, furnace, EXACT, deferred_vsm, deferred_noshadow, deferred_vsm_again, stochastic):** the gate found the wrapper gap (epoch graphs failed: `Oit::Frame` not registered), fixed by `GetExportProvider`. Against an exe with the pre-stage Transparency and BasicRenderer files and the same ORG: every surface target byte-identical except record offsets (allocation order, also differs within one launch). AVBOIT HDR depends on how many frames the adaptive fit has run, which differs between launches: two pre-stage launches differ by tile_max up to 0.0128; a post-stage and a pre-stage launch of equal frame counts (1670, 1669) by at most 0.0008 in every mode. One of four launches of the new exe stopped completing frames after the scene's rebuild (queues 0 and 1 waiting, no device removal); three later launches (one new, two pre-stage) did not; not attributed. **SaveLab** (raster + stochastic, r20, no preprocess: no shader changed): the scene loads and reaches readiness (45089 imports, 17541 static objects); SARP's graph has no OIT passes. **Build and checks:** `build.cmd 16 all` clean; ctest 173 of 173. |
| OP6b.2a (program runtime core into the module) | Done 2026-12-11 | OP6b.2 splits in three: **a** the runtime core (this row); **b** publication: BasicRenderer's `IModulePublicationService` over its state graph, the runtime's storage (rows, constant blocks, spans, value records) posted as one group and bound by published version, off the frame-boundary resize path; **c** the rest of the split table's module rows (footprints and their readback, record pool and cursor, bin record words, program sources and archive, displacement dispatch generation, proxy program and instance builder, coalescing, defines split, stats), then the whole stage's gate. **a:** `materials::ProgramRuntime` (`Plugins/Materials/include/Materials/ProgramRuntime.h`): programs by content key (`Find`, `Add`; entries never move or reuse an index; a retired key is forgotten), record words, closures, value layouts and feedback plan per program, `Tick` (idle counting and retirement, with programs the host keeps; frees rows past their grace), reference-counted instance rows over `MaterialInstancePool` (`AddInstance`, `ReplaceInstance`, `Retain`, `Release`; the last release frees the row after `instanceGraceCommits`, 0 for now), per-frame values per instance (`SetDynamicValues`, the host mapping its rows) and per-object values (`SetObjectValue`), and the storage images (`BuildStorage`, `BuildValueRecords`). `BrMaterialProgramTable` keeps its row maps, bins, variants, forward buckets, ray-hit and path-tracer state per runtime index (`Program::rt`), and drives the runtime; its buffers and upload are unchanged until b. **Gate:** `ProgramRuntimeTests` (no host, no device): programs by key, instance counts, held and freed rows, layout reuse, an over-release throws, a per-frame record equal to `PackDynamicRecord`'s, an object's record found for the program with the slot and not for one without, a cleared value, grace and retirement with kept programs, a retired key making a new entry. Demo, pre-stage exe against post (same build otherwise): MaterialBaselines fixtures (sky_sun, EXACT, deferred_vsm, stochastic, path traced 64 spp), `ProgramDynamic.cs`, `ProgramInstance.cs`. Every surface target is byte-identical except identity (allocation order, also differs between launches). HDR and the path-traced accumulation differ by the size of same-build launch pairs: deferred_vsm tile_p95 0.0023 to 0.0065 between any two launches of either exe, path traced tile_max 0.0026 (pre against pre and post against pre alike); the dynamic and instance scenes' steps differ less post against pre than pre against pre (tile_max at most 0.014 against 0.023). SaveLab (raster + stochastic, r20, no preprocess: no shader changed): 210 shader requests, 210 hits, 0 compiled; 17541 static objects as before; 7 programs, 1939 rows live. ctest 174 of 174. |
| OP6b.2b (module publication over the state graph) | Done 2026-12-11 | Per [Module_Resource_Ownership.md](Module_Resource_Ownership.md) §8, which lists the departures. **Service:** `br::render::BrModulePublicationService` implements `IModulePublicationService` over BasicRenderer's state graph: a family is a `VersionedBufferFamily` (content-revisioned, built by the versioned-buffer producer, catalogued under the new `Modules` fragment); one root `{ ModulePublication }` names every family's newest version with exact requirements, so a frame's manifest takes a group's families from one post; `Resolver(family)` binds the version the frame's lease selected; the renderer acknowledges each committed state. A group post checks every intent before submitting any; a post that changes no bytes posts no root. Frames wait for the first module publication once anything was posted. No journal: each version uploads the whole image. `BrModuleHost::QueryService` answers the service; opt-in validation (`BR_MODULE_PUBLICATION_VALIDATE=1`) checks every frame's groups and resolvers, read by the demo's `module.publications` and through the public `Diagnostics/ModulePublicationStats.h`. **Program table:** group `Materials::Programs`, eleven families: the runtime's rows, constant blocks, spans, dynamic offsets, dynamic and per-instance records, and the table's binding table and row records (displacement, forward buckets, ray-hit bins, proxy rows), since those name instance rows. They left the frame-boundary resize path (11 `DynamicStructuredBuffer`s removed); the evaluation's binding-row bound is the published element count. Instance grace 8 commits (`kInstanceGraceCommits`). Footprints and their readback, bin record words, record bases, pool, cursor and bucket flags stay `DynamicStructuredBuffer`s until c. `ProgramLifetime.cs` waits for freed rows past the grace. **Gate:** `ModulePublicationTests` (headless, BasicRenderer's real state graph and publisher, no device): posting rules, then 240 group posts with growing sizes from a worker while the main thread commits frames: 61 frames, 60 posts bound, 8 capacity changes, 0 mixed, the final post published; 3 of 3 runs pass. Growth under load in the demo, `ProgramGrowth.cs` (`BR_MATERIAL_PROGRAM_TABLE_MIN_CAPACITY=1`, validation on): 32 instances placed in batches while frames run, programs bound and rebound mid-run; three runs: 14 to 15 capacity changes bound, 21 to 25 posts bound, 0 mixed, 0 resolver mismatches. The first run found the service holding its 11 fallback buffers past device cleanup; fixed (shutdown drops families and resolvers). Demo, pre-stage exe against post: MaterialBaselines fixtures (sky_sun, EXACT, deferred_vsm, stochastic, path traced 64 spp), `ProgramDynamic.cs`, `ProgramInstance.cs`; every surface target byte-identical except identity; HDR within same-build launch pairs (deferred_vsm tile_max 0.47 post against pre, 0.57 to 0.62 pre against pre; stochastic 0.58 against 0.58 to 0.60; path traced 0.0018 to 0.0064 against 0.0058 to 0.0061); all scenarios pass, 0 compiled. SaveLab after one preprocess (raster + stochastic, r20, validation on): stable in 4.7 s, 0 shader compiles, 17541 static objects, 18 programs, 4087 rows live. ctest 174 of 175: `RendererBuildInputAudit` flags only the four new files until they are tracked. |
| OP6b.2c1 (program runtime split: the CPU pieces into the module) | Done 2026-12-11 | OP6b.2c splits in two: **c1** (this row) moves the split table's remaining module rows that are CPU logic; **c2** moves the resources still on `DynamicStructuredBuffer` (footprints, bin record words, record bases, pool, cursor, bucket flags) off the frame-boundary resize path, then the whole OP6b.2 gate. Per [Module_Resource_Ownership.md](Module_Resource_Ownership.md) §8, which lists the departures. **Module (`Plugins/Materials`):** `ProgramSourceStore` (generated program files, their archive and restore, the displacement case per program and the dispatch file, `DisplacementCase` moved from BasicRenderer); `ProxyProgram` (the proxy program's source and its instance builder from OpenPBR arguments); `ProgramFeedback.h`: `WordsReadback` (cadence: every 8 commits, retry after 16), `FootprintFeedback` (footprint words per instance row, doubling growth, awaiting rows settled after the host's sink), `RecordPoolGrowth` (demand to pool words, implausible demand reported once); `ModuleLog.h` (a log sink). `ProgramRuntime` gained `Register` (writes the source, adds the displacement case, notes roles with no footprint base), the proxy mark (never retires), `Stats`, `BinRecordWords` (from the host's bin list), `FeedbackOffsets`, `ReadsStreamedTextures`, `DisplacementTextures`, family data per instance row, `FindFamilyParent`, `Coalesce` (from host pixel counts and a host coverage predicate) and `AddFamilyInstance`/`ReplaceWithFamilyInstance`. **BasicRenderer:** `BrMaterialProgramTable` delegates to them and keeps bins, geometry variants, pipelines, forward buckets, ray-hit and path tracer state, the proxy's `MATERIALS_PROGRAM_PROXY` define and its binding shape, and the readback copy itself (a request function over its buffers until c2). The dispatch file names the module, so the dispatch id changed once (d_37f3bc2ac3e14c7d after one preprocess). `MaterialBaselines.cs`: `SLAB_BASELINE_EXACT_ALIGN` (default 64). **Gate (c1):** `ProgramRuntimeTests` with sources and displacement, proxy, coalescing, feedback and pool tests; ctest 175 of 175. Preprocess (SaveLab): 37 programs, 0 gaps, 0 shaders compiled. Demo, pre-stage exe against post: MaterialBaselines fixtures (sky_sun, EXACT, align 256, deferred_vsm, stochastic, path traced 64 spp): every surface target byte-identical except identity (cluster ids: they differ between any two launches); HDR: deferred_vsm tile_max 0.52 to 0.54 post against pre, 0.37 to 0.40 pre against pre (0.47 to 0.62 at 6b.2b); stochastic 0.35 to 0.38 against 0.92 to 0.94; path traced passes its tolerance (tile_max 0.0026 to 0.0057; pre against pre 0 to 0.0057). The committed tolerance profiles fail pre against pre too, so the raster HDR is judged against launch pairs. Matched frames: the aligned capture frame matched pre against post (1024, 1280, 2560, 2816) but not the second pre launch, which started faster (256 to 1024): a fixed alignment cannot match launches whose startup differs by more than the alignment, and matched frames halved stochastic's tile_max but not deferred's, so the raster HDR noise is launch state (CLod cluster allocation), not frame index. `ProgramDynamic.cs`, `ProgramInstance.cs`, `ProgramGrowth.cs` (min capacity 1, validation on) and `ProgramLifetime.cs` (`BR_MATERIAL_PROGRAM_RETIRE_COMMITS=60`) pass; `ProgramGrowth.cs` shows the per-instance closest-hit compile failure in both exes. SaveLab, pre-stage host against post (raster + stochastic, census pose, r20, `config/sarp_sampling_material_eval_timing.json` at r20): 0 shader compiles in both (post: 205 requests, 204 hits, 1 absorbed); 16873 static objects; 3814 rows live in both; programs 14 pre, 16 post; EvaluateMaterialGroupsPass 1.050 ms (95% 1.045 to 1.054, 30 samples) pre, 1.079 ms (1.068 to 1.089, 62 samples) post, inside the 1.004 to 1.22 ms launch spread recorded before; c2's gate measures it again. **Program and row counts (open item from 6b.2b):** the counts are the stats line logged at each change, so a figure depends on when it was read and on load order. One launch climbs from 3 programs and 17 rows to 16 and 3814 within 2.5 s (post: 12 programs at 1893 rows midway), and programs count every entry not yet retired, including ones whose last row rebound (retirement waits 600 commits), so the final count varies with order (14 and 16 here, same rows). 7 / 1939 at 6b.2a was a mid-load line; 18 / 4087 at 6b.2b was the benchmark's default pose, not the census pose. |
| OP6b.2c2 (program runtime split: the GPU-written buffers; the OP6b.2 gate) | Done 2026-12-11 | Per [Module_Resource_Ownership.md](Module_Resource_Ownership.md) §8, which lists the departures. **ORGModuleServices:** a `gpuModified` family kind (a UAV from a posted image; every post a new version) and `VersionedBufferFamily::PostSnapshot`. **BasicRenderer:** the publication service implements `gpuModified`; `BrMaterialProgramTable` publishes bin record words and bucket flags in its group (13 families) and record bases, the record pool (`gpuWritten`), the record cursor and the footprint words (`gpuModified`) as four families posted when they grow; readbacks go through the families' resolvers; `ReadbackCaptureService::RequestReadbackAndFillAfterGraph` resets the footprint words in place after their copy, so a reset changes no binding (a version per reset re-recorded kept batches: 990 records naming `Programs::Footprints` in one fixtures launch). Path traced accumulation now restarts on module publications. **Gate (OP6b.2):** ctest 175 of 175. Demo, the exe with the closest-hit fix against post: `MaterialBaselines.cs` fixtures (sky_sun, EXACT, align 256): every surface target byte-identical except identity; path traced 64 spp tile_max 0.0026; HDR deferred_vsm tile_max 0.23 to 0.25 and stochastic 0.71 to 0.73, launch noise (c1 measured 0.37 to 0.40 and 0.92 to 0.94 pre against pre). `ProgramDynamic.cs`, `ProgramInstance.cs` (raster; path traced twice, byte-identical on all five steps after the accumulation fix), `ProgramLifetime.cs` and `ProgramGrowth.cs` (raster and path traced; 17 families, mixed 0, resolver mismatches 0, 14 to 18 growths bound) pass with min capacity 1 and validation on; 0 shaders compiled in the raster runs. A temporary check read each footprint buffer back after its fill: 0 of 256 words left in 44 of 44 checks, while the answers held set words. SaveLab (raster + stochastic, census pose, r20): 0 shader compiles after one preprocess (203 and 205 requests, all hits); 16873 static objects. EvaluateMaterialGroupsPass, statistical profiler, three pre launches (closest-hit fix host) and two post: pre 1.054 (95% 1.043 to 1.064, n 30), 1.069 (1.058 to 1.079, n 46), 1.085 (1.075 to 1.095, n 53); post 1.083 (1.072 to 1.094, n 53), 1.082 (1.071 to 1.093, n 34). The post launches sit inside the pre launches' 3% spread; the means differ by 1.2%. So no regression is resolvable at launch-to-launch noise, and c1's +2.8% was launch spread. (The first c2 build, which posted a version per footprint reset, measured 1.090 and 1.090.) |
| OP6b.3a (Materials resources by lifetime class: the module extension, the render extent, surfaces and lookup tables) | Done 2026-12-11 | OP6b.3 splits in three: **3a** (this row) makes the module a graph extension that exports its surfaces and lookup tables; **3b** moves the classification buffers (primary and hit, sized from Options) into the module; **3c** merges the row records into one host table beside `PublishedMaterialState`, exports the record pool and cursor, removes `MaterialsHostSurfaceTarget` and `MaterialsHostSurfaceRecordCursor`, and runs the OP6b.3 gate. Per [Module_Resource_Ownership.md](Module_Resource_Ownership.md) §9, which lists the departures. **OpenRenderGraph:** a render extent per graph (`RenderGraph::GetRenderExtent`), set by `GraphHost::SetRenderExtent` and taken by each build with its inputs (no implicit rebuild). **ORGModuleServices:** the facade's `ModuleSetup::RenderExtent`, a `Module::ProvideExports(ExportSetup&)` hook called in the extension's `PrepareForBuild` (the graph registers export providers before the structural build, so `Setup` is too late), `NativeModuleExtension` as the module's `IResourceProvider`, and `ITextureService` (`Modules/TextureService.h`: an always-resident texture from texels). **Module:** `materials::Module` (`MaterialsModule.h`), one classification instance per `ModuleOptions::classifications` name (the primary first); each exports its surface's Frame planes (`Materials::Surface::<plane>`, `Materials::<class>::Surface::<plane>` for the others), made at the build's extent and kept while it stays, so a host's epoch graphs share one set; the four lookup tables are Persistent exports made once through the texture service. **BasicRenderer:** the Materials extension (classifications `Main` and `RayHits`) in every frame graph, bound to the existing host names (`sarp.surface.*` and the rest for `Main`, `br.reflection-hits/*` for `RayHits`); `BrModuleHost` answers `ITextureService` over the renderer's texture factory; the renderer sets the graph host's extent from the build's render resolution. Gone: `SlabLookupResources` (header, source, public-header smoke unit), `CreateCanonicalSurfaceResources` and the hit surface's `CreateTargets`. **Gate (3a):** ORG `TestRenderExtent` (none until set; a set extent reaches the next build and builds nothing by itself); `MaterialsModuleTests` (WARP, GraphHost: without an extent the build fails naming a surface export; both classifications' planes at the extent, distinct; the same objects on a rebuild at one extent, new ones of the new size at another; the tables made once with their whole contents); ctest 175 of 176, `RendererBuildInputAudit` failing only on the two new untracked `BrModuleTextureService` files (passes once they are staged). Demo, pre-stage exe against post, `MaterialBaselines.cs` fixtures (sky_sun, EXACT, align 256, deferred_vsm, stochastic, path traced 64 spp): every surface target byte-identical except identity; HDR deferred_vsm tile_max 0.32 to 0.41, stochastic 0.45 to 0.48 (launch noise, c1 measured 0.37 to 0.40 and 0.92 to 0.94 pre against pre); path traced 1 byte-identical, 2 tile_max 0.0064. With `SLAB_BASELINE_REFLECTIONS=1` (the hit surface): surfaces byte-identical except identity; HDR post against pre deferred 0.38 to 0.40 and stochastic 0.65 to 0.70 tile_max, against 0.35 to 0.37 and 0.59 to 0.63 for two pre launches, all at the same tile, mean 0.42 to 0.48% in every pair. A scratch scenario switching DLAA, Performance, DLAA (2560x1600, 1280x800, 2560x1600) with reflections on: surfaces at each extent, no errors, HDR close to the pre exe's. SaveLab (raster + stochastic, census pose, r20): 0 shader compiles in both (205 and 201 requests, all hits); 16873 static objects; 3814 rows live; EvaluateMaterialGroupsPass, statistical profiler, 1.080 ms (95% 1.071 to 1.089, n 30) post against 1.096 (1.086 to 1.107, n 36) pre; the same three errors in both logs (two Reyes atlas bindings, one publication in flight). |
| OP6b.3b (classification buffers into the module) | Done 2026-12-12 | Per [Module_Resource_Ownership.md](Module_Resource_Ownership.md) §9, which lists the departures. **Module:** makes both classifications' buffers. The bin-sized ones (pixel counts, offsets, write cursors, record bases, block sums, scanned block sums, commands; `materials::BinBuffer`) are `gpuWritten` publication families in one group, posted together at each capacity (doubling from `ModuleOptions::initialBins`, `Module::EnsureBinCapacity`) and exported as Published. The pixel list and total are Frame exports made per graph at the build's extent. Export names: the primary's are the module names, another classification's `Materials::<class>::...` (`ClassificationExportName`). **BasicRenderer:** the classification `DynamicStructuredBuffer`s, their resizes and the host-made pixel lists and totals are gone; record bases left the program table's families; the pixel-count readback reads through the module's resolver; the material state requires the module root that last grew the bins (`LatestAtLeast`), and no state is published before the module is set; the module is created right after the texture factory; `BR_MATERIAL_PROGRAM_TABLE_MIN_CAPACITY` also sets `initialBins`. Module publication resolvers take their fallback before the first publication (`UseFallbackBeforeFirstPublication`): SARP's first graph build failed with `Resource use is not scalar` on the commands' indirect-argument use. **Gate:** ctest 176 of 176 (`MaterialsModuleTests` checks bin growth through published versions and the per-graph pixel list). Demo `MaterialBaselines` (exact, deferred_vsm, stochastic, path traced 64 spp, publication validation), 3a against 3b: 63 of 76 files identical, every surface target byte-identical except identity, HDR tile max 0.33 to 0.36 deferred and 0.78 to 0.85 stochastic (mean 0.24% and 0.29%, launch noise), path traced 0.006 (mean 0); with reflections (before the fallback fix) 61 of 72 identical, surfaces identical except identity. Resolution change (`ResizeSurface.cs`, scratch, min capacity 1, validation): render 2560x1600, 1280x800, 2560x1600 with RT reflections; the bins grew 1 to 8 to 16 through published versions with no frame-boundary resize; families 30, growths 12, mixed 0, resolver mismatches 0, 318 frames validated, 0 errors. `ProgramGrowth.cs` raster and path traced (min capacity 1, before the fallback fix): passed, mixed 0, 0 errors. SaveLab (raster + stochastic, r20): 0 shader compiles (201 requests pre, 205 and 203 post, all hits); 16873 objects in both; rows 3814 pre, 3816 then 3814 post (load-time spread, as the 14 to 16 programs); no coalescing; the same three streaming errors in both. EvaluateMaterialGroupsPass, statistical profiler: 1.007 ms (95% 0.998 to 1.017, n 30) pre, 1.069 (1.058 to 1.079, n 65) and 1.037 (1.026 to 1.047, n 32) post, within the launch-to-launch spread of earlier rows (1.050 to 1.096). |
| OP6b.3c (host row table, record pool and cursor; the OP6b.3 gate) | Done 2026-12-12 | Per [Module_Resource_Ownership.md](Module_Resource_Ownership.md) §9, which lists the departures. **Module:** owns the program storage group `Materials::Programs` (rows, constant blocks, spans, dynamic offsets, dynamic and per-instance records, bin record words; `materials::ProgramBuffer`) and exports it as Published; the host's families join it (`RegisterProgramHostFamily`) and post with it (`PostProgramStorage`). The record pool (`gpuWritten`; `GrowRecordPool`), its cursor and the footprint words (`gpuModified`) are module families; the pool and cursor are exported as `Materials::Surface::RecordPool` and `RecordCursor`, bound to the existing host names. The module shaders read the planes and the cursor by export name; `MaterialsHostSurfaceTarget`, `MaterialsHostSurfaceRecordCursor` and `MATERIAL_SURFACE_TARGET_*` are gone. **BasicRenderer:** one row record per material table row (`Builtin::MaterialPrograms::RowRecords`, 40 bytes: binding, proxy row, ray-hit bin, displacement, forward buckets; `materialRowRecord.hlsli`) replaces the binding table and four per-row tables, in the module's group, not beside `PublishedMaterialState` (departure); bucket flags stay a family of their own. Old-path counters are a `gpuModified` host family reset after each readback; the startup fallbacks are one-element indexed buffers. The program table is made when the module is set. BasicRenderer registers no `Materials::` name and no materials buffer is a `DynamicStructuredBuffer`. **Workarounds** are now tracked in [Materials_Cutover.md](Materials_Cutover.md) §7 (seeded from earlier records). **Gate (OP6b.3):** `build.cmd 16 all` clean; ctest 176 of 176 (`MaterialsModuleTests` also checks the program exports, a host family posted with the storage, and record pool growth through a new version). Preprocess (SaveLab): 37 programs, 0 gaps, 0 did not compile. Demo, 3b exe and shaders against 3c, `MaterialBaselines.cs` (exact, align 256, deferred_vsm, stochastic, path traced 64 spp, publication validation), two launches each: every surface target byte-identical except identity; HDR tile_max post against pre deferred 0.48 to 0.66, stochastic 0.23 to 0.62 (mean 0.39 to 0.60%), against pre-pre 0.38 to 0.40 and 0.22 and post-post 0.37 to 0.45 and 0.77 to 0.80: launch noise; path traced byte-identical or tile_max 0.0057, mean 0, in every pair. The first post launch timed out at 60 s compiling the changed module shaders (the demo is not preprocessed). With reflections (`SLAB_BASELINE_REFLECTIONS=1`, rerun after 3b's fallback fix): surfaces identical except identity, HDR tile_max 0.11 to 0.16 deferred, 0.57 to 0.61 stochastic. `ProgramGrowth.cs` raster and path traced (min capacity 1, validation): pass, 27 families, 28 and 24 growths, mixed 0, resolver mismatches 0, 0 errors; the raster run grew the record pool to 3178496 words through a new version. `ResizeSurface.cs` (scratch; 2560x1600, 1280x800, 2560x1600 with RT reflections): 14 growths, 370 frames validated, mixed 0, mismatches 0, 0 errors. SaveLab (raster + stochastic, census pose, r20), interleaved pre, post, pre, post: 0 shader compiles (201 requests, all hits or absorbed, each launch); 16873 objects, 14 programs, 3814 rows live in all four; no coalescing; the same three errors (two Reyes atlas bindings, one publication in flight). EvaluateMaterialGroupsPass, statistical profiler: pre 1.100 (95% 1.084 to 1.115, n 120) and 1.134 (1.119 to 1.150, n 120), post 1.107 (1.091 to 1.123, n 120) and 1.133 (1.122 to 1.145, n 115): flat (3b's 3 to 6% was launch drift). |
| OP6b.4 (identity out of the module) | Done 2026-12-12 | Per [Module_Resource_Ownership.md](Module_Resource_Ownership.md) §9, which lists the departures. **Module:** names no SARP resource and writes no SARP record. `surface::Target` has no host name (export plane only, `surface::plane::*`); `evaluation::Pass` declares the export names through `resourceName`; `CreateTargets` takes the record stride (`ModuleOptions::surfaceRecordStride`). Identity is a host hook (OD22): with `MATERIALS_HOST_SURFACE_IDENTITY`, the program kernel calls `MaterialsHostWriteSurfaceIdentity(pixel, info.identity)` after the surface write and `MaterialsWriteSurface` calls `MaterialsHostWriteContributorIdentity`; `materialSurfaceIdentity.hlsli` became `materialSurfaceGuides.hlsli` (guide writes only); the slab flag, slab closure payload and no-material-row values left `slabTypes.hlsli` and `materialSurfaceWrite.hlsli`. `MaterialsModuleOwnBoundaryAudit` rejects "sarp" in any case, comments included. **BasicRenderer:** `BrSurfaceNames.h` maps planes to `Builtin::Surface` (the SARP strings, unchanged); the bindings, the main evaluation's new `resourceName` and `BrRayHitResourceName` use it; `BrModuleHost` sets the module's host naming; `materials_surface.hlsli` holds the hook, the `SARPSurfaceRecordV1` write and the three values; the program pixel and the terrain write fill and pass the record. **SARP:** `SARPContributorAbiAudit` reads the three values from BasicRenderer's `materials_surface.hlsli`; SARP's host gained `surface.pick` on its control pipe (the gate harness's pick check). **Gate** (SARP `scripts/materials_gate.py`, pre side the OP6b.3c commit): `build.cmd 16 all` clean; ctest 175 of 176, the one failure `RendererBuildInputAudit` reporting the new header untracked (0 violations against an index with it added). Preprocess (SaveLab): 37 programs, 0 gaps, 0 did not compile. Demo against the reference set: baselines, reflections, dynamic, instance, instance-pt, growth (27 growths), growth-pt (24), lifetime and resize all pass; every surface target byte-identical except identity, whose packed word is identical; raster HDR mean 0.29 to 0.61%, path traced tile_max at most 0.0057; publication validation mixed 0, mismatches 0. SaveLab (r20) pre, post, pre, post: 0 shader compiles (201 requests each); 16873 objects, 14 programs, 3814 rows in all four; the same two error kinds pre and post; `surface.pick` records at four pixels identical pre and post. EvaluateMaterialGroupsPass, statistical profiler: pre 1.076 and 1.035 ms, post 1.060 and 1.077: flat. |
| OP6b.5 (the program host as one interface; the module's shader roots; OP6b closes) | Done 2026-12-12 | Per [Module_Resource_Ownership.md](Module_Resource_Ownership.md) §9, which lists the departures. **Module:** `materialProgram.hlsli` gives the three storage hooks as defaults: `MATERIALS_PROGRAM_STORAGE_MODULE` reads the module's program tables (per-frame records by instance row, per-instance records by stable scene id and program); `MATERIALS_PROGRAM_STORAGE_INLINE` reads one compiled-in block (`MATERIALS_PROGRAM_INLINE_BLOCK`, `_ROWS`; span entry = role id), the host keeping the dynamic-row load. The kernel writes footprints into `Materials::Programs::Footprints` (`MATERIALS_PROGRAM_FOOTPRINTS`, needs module storage) and encodes glints itself (`MATERIALS_PROGRAM_GLINTS`, `MaterialsKernelGlintWords`); `MATERIALS_HOST_FOOTPRINT_TARGET` and `MATERIALS_HOST_GLINT_WORDS` are gone. New host hooks: `MaterialsHostStableSceneId(s, out instanceRow, out program, out stableSceneId)` and `MaterialsHostDefaultGlintUv(input, out uv, out dUVdx, out dUVdy)`. `materials::RegisterShaderRoots` (`Materials/ShaderRoots.h`) registers `MaterialsShaders/`, `MaterialsPrograms/` and `MaterialsKinds/` (closing kind registration, writing the registered kinds' HLSL) in one call; `materials::kProgramHostInterface` = `materials.program.host`. **BasicRenderer:** registers that interface (`BrProgramHostInterface.h`: include, `MATERIALS_PROGRAM_HOST_FILE`, the row records and program tables as SRVs, footprints as UAV); the evaluation and hit evaluation (`DeclareProgramHostReads`), the path tracer's programs and the program bins' defines take it; CLod's shade interface (forward, AVBOIT) and displacement interface append its list (displacement: the point subset). `BrModuleShaderRoots.cpp` registers `MaterialsHost/` and makes the module call. `materials_program_host.hlsli` lost the three loads, the footprint target and the glint encoder. **SARP:** grass uses the inline variant (`GrassMaterialProgram.cpp` defines `MATERIALS_PROGRAM_INLINE_BLOCK`/`_ROWS`). The harness: demo errors are compared with the reference's signatures (`demo_errors.json`), demo compiles get their own line (fails on an artifact compiled twice in one run), SaveLab errors are judged after every launch (a pre launch after a post one now excuses it), and the timing line states the delta. **Counts against the survey (§2.6):** program-path shader hooks 12 (classify 2; program types 2 + fetch, input, space matrix, sample role, field surface; pixel 1; stable id 1; default glint UV 1), target about 12; outside that target the host still implements 11: surface and identity 6 (`MaterialsHostSurfaceView`, `MaterialsHostSurfaceWriteTargets`, the identity type, `MaterialsHostWriteSurfaceIdentity`, `MaterialsHostWriteContributorIdentity`, `MATERIALS_HOST_SURFACE_IDENTITY`) and the terrain evaluation 5 (`MaterialsHostPixelSample`, `MaterialsHostResolvePixel`, `MaterialsHostFinishPixel`, `MaterialsHostWriteSurface`, `MATERIALS_HOST_SURFACE_WRITE`; OP7). Host-made named resources 2 (row records, bucket flags), target about 2. Host prefixes for materials 1 (`MaterialsHost/`) plus the module call, target the same. `MaterialsHost/` files 6 (classify, program binding, program host, program pixel, surface, terrain evaluation), target 3 plus the terrain file. Hair still implements the storage hooks (its files are the hair session's). **Gate** (pre side the OP6b.4 commit): `build.cmd 16 all` clean; ctest 175 of 176, the one failure `RendererBuildInputAudit` reporting the new header untracked (passes against an index with the three new files). Preprocess (SaveLab, cold after the prefix re-key): 37 programs, 0 gaps, 0 did not compile; 3 recorded bundles dropped (grass resolves recorded with the old `SARP_GRASS_PROGRAM_BLOCK` defines). Demo: baselines, reflections, dynamic, instance, instance-pt, growth (28 growths), growth-pt (24) and lifetime pass, every surface target byte-identical except identity; raster HDR mean 0.01 to 0.57%, path traced tile_max at most 0.0027. Resize failed once with an alias placement error in Hair passes (D20) and passed on a second post launch and a pre launch. Demo compiles 35, all first use of the changed shaders (26 `EvaluateMaterialGroupCS` program bins, 9 `pathTrace.lib`, dependency changed), none repeated. SaveLab (r20) pre, post, pre, post: 0 compiles (201 requests each); 16873 objects, 14 programs, 3814 rows in all four; the same two error kinds; picks identical. EvaluateMaterialGroupsPass, statistical profiler: pre 1.055 and 1.053 ms, post 1.083 and 1.091: post above both pre launches by 2.7%, under the 3% rule (OP6b.4's two pre launches differed by 3.9%); the shader and pass-declaration changes read as neutral, a DXIL diff was not made (the renderer's generated prologue). hdr-noise (once per phase): pre-pre tile_max 0.979 mean 0.50%; post-post 0.560, 0.37%; post-pre 0.342, 0.26% and 0.957, 0.35%: the change is inside launch noise. The helpers that name host resources still take the host's plane names (the program host interface gives the surface-name call sites no host). |
| OP7 staging | Done 2026-12-12 | Five stages in §11.2 (OP7.1 overlay sources and weight policies; OP7.2 terrain as a program, the RVT as its cache; OP7.3 terrain in rays and displacement, CLod's terrain special cases and `OldPathCounters` out; OP7.4 the terrain overlay source and mesh blending; OP7.5 decal accumulation and close-out), each with its gate. Owner decisions answered 2026-12-12 (§13): OD28 (a) with the study [Materials_Layered_Study.md](Materials_Layered_Study.md), OD29 (a), OD30 (a), OD31 no SARP blending yet (demo fixtures, Community Shaders first, §11.3), OD32 (a). |
| OP7.1 (overlay sources and weight policies) | Done 2026-12-12 | As §11.2's row. **Module:** `OverlaySources.h/.cpp` (sources, `OverlaySourceSet`, dispatch text, record packing, `OverlayWeight`, `PlaneOverlaySource`), `ProgramSourceStore::WriteOverlayDispatch`, `ProgramRuntime::SetObjectOverlay` (4-row records under `kOverlayRecordProgram`) and record words sized by the overlay plans (a composed pixel in a simple program's bin otherwise had no record and was projected to the simple pixel: the raster w = 0.5 step showed 1.58 of the change before the fix), shaders `materialOverlay.hlsli`, `materialOverlayTypes.hlsli`, `surfaceOverlayPolicy.hlsli`, `overlayPlane.hlsli`; the kernel includes the compose step under `MATERIALS_KERNEL_COMPOSE` with `MATERIALS_OVERLAY_DISPATCH`. **BasicRenderer:** `MaterialsHostOverlayQuery`; process-wide compose defines, sealed registry, forward/AVBOIT/coverage/contributors stripped (W24, W25); `BasicRenderer/Assets/MaterialOverlay.h`, `Renderer::SetInstanceMaterialOverlay`, `MaterialManager::SetInstanceMaterialOverlay`; the demo registers `demo.ground` (`BR_DEMO_OVERLAY_SOURCES=0` turns it off) and has `material.overlay`. **Tests:** `ProgramRuntimeTests` (registry, dispatch file, records, policy endpoints); `MaterialsSurfaceGpuTests` policy mode (2347 cases, max 8.9e-8 against `OverlayWeight`) and the compose test's dense sweep (6 plans x 17 weights: endpoints within 2.2e-5, interior steps linear, GPU beyond CPU 2.8e-7) and energy at w = 0.5 (unfitted average albedo excess 5.5e-17; fitted 0.0107 for `mapping_units` MixOver at the medium preset, a merge renormalising weights, inside the 0.02 bound; directional bound 0.11 as Materials_Fit.md §3). Scenarios `blend`, `blend-stochastic`, `blend-pt`, `blend-animated`, `blend-cs`, `blend-cs-pt` (`ProgramBlend.cs`, `blend_programs.mtlx`), judged by `check_blend`. **Gate** (pre side HEAD e7466db): deploy and preprocess (37 programs, 0 gaps; 163 static-import compiles after the shader edits); `build.cmd 16 all` clean; ctest 175 of 176 with `OpenRenderGraphExternalResourceTests` failing once under -j16 and passing alone (untouched by the stage); demo: every scenario passes against the reference, `dynamic`, `growth` and `keys-twin` on a second launch (the first launched while the demo's 55 compose-variant program bins compiled for the first time: first use of the changed kernels, none repeated); blend steps: w = 0 surfaces equal no overlay, w = 1 surfaces byte-equal the source as a program (hdr mean ratio 0.99989 deferred, 1.00000 path traced), w = 0.5 fraction 0.500 in every mode, the sweep 0.125 per eighth, raster against path traced within 0.001 on the constant steps and changed-tile IoU 0.96 (height) and 0.94 (CS). SaveLab pre, post, pre, post: 0 compiles (201 requests), 16873 objects, 14 programs, rows 3813/3814 (load order), the same two error kinds, picks match; `EvaluateMaterialGroupsPass` pre 1.102, 1.087 ms, post 1.103, 1.092 ms (inside the pre spread). Demo cost (`blend` over `blend-off`, the sphere opted in at w = 0.5 against no opt-in, both with the source registered): `EvaluateMaterialGroups` +0.29 ms deferred, +0.31 ms stochastic (the composed pixels' cost: the sphere covers about a sixth of the frame, 2560 of 16000 tiles), `PathTrace` +0.29 ms. Not measured: process-wide compose's cost to pixels that do not opt in (SaveLab registers no source). |
| OP7.2 (terrain as a program) | Done 2026-12-12 | As §11.2's row. **Custom surface nodes** (SlabCore, OD28): a custom node whose output is a `surface` declares its shape (`CustomSurfaceShape`, MaterialX `brshape`): one Slab closure with or without a glint (W28). The node is a leaf of the surface tree, under a weight of its return value, and has no coverage or displacement slice. Demo node `demo_stripes` (`MaterialsHost/demo_surface_nodes.hlsli`), fixture `custom_surface.mtlx`, scenarios `custom-surface` and `custom-surface-pt` judged by `check_blend` (W30). **Terrain program:** `BuildTerrainMaterialGraph` (`MaterialDescriptionGraph.cpp`) has three custom nodes that BasicRenderer registers as Function providers (`ContentProgramProviders`; the terrain module does not link Materials): `ND_terrain_surface` (Slab with a glint) on `surface`, `ND_terrain_occlusion` on `occlusion` and `ND_terrain_height` on `blend.height`. They read `Pworld` (passthrough), `Nworld`, `color0` and two shared instance values (terrain set, sample flags), so one program serves every terrain row. Their HLSL (`MaterialsHost/terrain_surface_node.hlsli`) evaluates `TerrainEvaluateSurface` once per sample and keeps the host's parts: tangent-plane gradients on raster pixels, the Reyes patch's RVT normal blend, CLod's normal spread, the per-pixel record flags (`g_brSurfaceIdentityFlags`), and the terrain and RVT debug views in the bins' debug variant (`kMaterialProgramHostDebugViews`). RVT telemetry is the `kMaterialProgramHostRvtTelemetry` dimension (first-use compile, as before). The glint coordinate is in texture space (`MATERIALS_CLOSURE_GLINT_COORD_TEXTURE`). The terrain module's glint is its own fields (`TerrainLayerInfo::glintDensity`, `glintMicroRoughness`, `glintFilterWidth`). Terrain rows bind the program like content; `DescriptionGraphGap` is empty. The binding asks for a Reyes variant, no ray hit bin (reflections and the path tracer keep their terrain hits until OP7.3) and the debug dimensions (W31). The RVT bake calls the surface provider. The preprocess compiles the terrain program whether or not it saw terrain, with its Reyes and debug-view variants. **Deleted:** the fixed terrain bins, keys and warm list, the colour-only key bit, the non-program evaluation (`materials_evaluation.hlsli`, `materialEvaluation.hlsli`, `materialHostSurfaceWrite.hlsli`, `terrainSurfaceWrite.hlsli`), and the terrain region evaluation path (OD30: `VisUtil.hlsl`, `VisUtilEvaluateTerrainRegion.hlsl`, `materialPrefixSum.hlsl`, `TerrainRegionMaterialEvaluationPasses.h`, `TERRAIN_REGION_*`). Host bins are now none 0, voxel fallback 1, Reyes fallback 2, programs from 3. **Terrain pose cost (LS5):** the terrain pose's evaluation was +23.6% (pre 1.276, post 1.576 ms). The program pixel resolve held the identity record across the program's sampling; it now keeps two indices and the hook reads the record after the write (1.558 to 1.305 ms). Sharing the instance slots, so the surface and occlusion nodes' shared evaluation folds, took 1.576 to 1.558 ms; the debug variant about 0.04 ms. **Gate:** deploy and preprocess (38 programs, 0 gaps, 0 did not compile; the static-import failures are recorded bundles of the deleted terrain keys and VisUtil shaders, dropped); `build.cmd 16 all` clean; ctest 176 with `BasicTelemetryTests` (0xc0000409 under -j16) passing alone. Demo: every scenario passes. `blend` (W30 tile terms), `custom-surface-pt` (a GraphHost submission error) and `growth` (bindings not live in 8 s) failed once and passed on rerun. Earlier demo launches timed out in WaitUntilStable at about 43 Hz, the pre bundle as well: display sleep; the gate ran with the display kept awake. SaveLab pre, post, pre, post, both poses: 0 compiles, counts equal (programs +1: the terrain program), picks match (terrain picks family Terrain); `EvaluateMaterialGroupsPass` census pre 1.139, 1.129, post 1.140, 1.131 ms; terrain pre 1.282, 1.325, post 1.286, 1.319 ms (within the pre spread). Terrain-pose reference written (`savelab-terrain.json`). New rows: W28, W30, W31. **Open:** terrain displacement through the fixed path in the Reyes fetch (reads `MaterialInfo`) and terrain ray hits (W31, OP7.3); the RVT telemetry variant compiles on first use; terrain debug views and the telemetry toggle not checked live; `OUTPUT_MATERIAL_EVAL_FEATURES` shows 0 in red for terrain; `OldPathCounters.terrainPixels` is always 0 (OP7.3 removes the counters). |
| OP7.3 (terrain in rays and displacement; CLod's terrain special cases out) | Done 2026-12-14 | As §11.2's row. **Rays:** a terrain hit runs the terrain program like any program hit. The binding's `hostRayHits` is gone, so terrain rows get a ray hit bin; the reflections' terrain shade (`rayTracedReflectionShade.hlsl`, `TERRAIN_SECONDARY_HITS` use) and the path tracer's terrain hit groups (`PathTraceTerrainRadiance`/`Shadow`, `PathTraceShadeTerrainHit`, `pathTracingHit.hlsli`, `PathBsdfMakeContextTerrain`) are deleted with the fixed resolve family they were the last users of (`clodResolveCommon.hlsli`, `clodResolveTypes.hlsli`, `clodResolveVoxel.hlsli`, `terrainSurfaceTree.hlsli`); a row whose program is not live takes the proxy's hit group in the path tracer, and its reflection hit is not shaded. In a point bin the terrain nodes sample without a raster footprint. **Displacement:** the terrain graph gains a `displacement` output, `terrain.height` scaled into the row's range (`TerrainGraphArguments::displacementMin/Max`, instance values), and a displacing terrain row displaces through that slice in the displacement dispatch. `materials::DisplacementCase` accepts a slice that reads no UV set (W33); the entry's bound comes from the binding (`displacementBound`) and its scale kind from `MaterialProgramBinding::displacementScale` (entry bit 31; CS3 replaced it with slices returning the final offset). `reyesGeometry` and the fixed terrain displacement (the `MaterialInfo` read in `clodHostDisplacement.hlsli` and the fetch's else branch) are gone. A patch's three corners sample the RVT together through the host's point patch (`ClodProgramBeginPatch`/`PatchCorner`/`EndPatch`, W36). `reyesUvDensity` has no GPU consumer, so nothing moved for it. W31 is narrowed to `hostEvaluationDebug`. **CLod:** the hit-group contribution is the host's raster flag hook; `CLOD_GEOMETRY_FEATURE_TERRAIN`/`PSO_TERRAIN` leave the fetch; `VISBUF_REYES_TERRAIN_NORMAL_*` become the program host's root constants (`MATERIALS_HOST_REYES_TERRAIN_NORMAL_*`, slots 14 and 15) and CLod's two settings become BasicRenderer's (`terrainReyesNormalBlend`, `terrainReyesNormalMipBias`; renamed from `clodReyesTerrainNormal*`); `clod.material.displacement.terrain` and its declarers are gone (the one displacement interface carries the terrain's sampling resources until OP8.2); `CLodMaterialPaletteEntry` is `hostWords[2]`, packed and read by the host; the pixel watch loses its terrain kinds (kinds renumbered). No file of the CLod tree names terrain, and `CLodModuleBoundaryAudit` fails on a public header that names terrain or a host bin (87 headers). **Deleted:** `OldPathCounters`, `oldPathCounters.hlsli`, the readback and its call sites; `MaterialInfo`/`PerMaterialCB` keep no evaluation field (80 to 32 bytes: flags, micromap identity, the surface identity and record flags), and a terrain row's terrain set reaches the GPU only as the program's instance value. **Fixture:** `demo.terrain` (a four-layer heightfield through the renderer's terrain API, under a polished sphere) and `Terrain.cs`; gate scenarios `terrain`, `terrain-rays`, `terrain-pt`, `terrain-displacement`, references taken at the stage's start (W32, W34). **Gate harness:** SaveLab poses `terrain-pt` and `terrain-rays`, a `frame.capture` at the end of each terrain launch (`check_savelab_capture`, W35), `--update-captures`. SARP's `frame.capture` had failed since OP6b.3 (its target list named the record pool, a store family since then; fixed), so this is the first stage with SaveLab images and it has none from before its change. **Gate** (pre side the bundle taken 2026-12-14 with `--git-head` at SARP b4646f0 / BR dd886d85, OP7.2's exes): deploy and preprocess (38 programs with 39 ray hit, 3 Reyes, 12 voxel and 2 debug view variants; 0 gaps, 0 did not compile; a second preprocess after comment-only shader edits compiled 0 and dropped no recorded bundle); `build.cmd 16 all` clean; ctest 176 of 176 (`CLodModuleBoundaryAudit` among them: 87 public headers name no terrain or host bin). Demo against the reference: every scenario passes. `dynamic` and `growth` failed the gate's launch while program bins compiled on the demo's cold store, and the harness did not retry them (fixed); both passed on one rerun. The `all` target does not relink the demo, so the gate's demo launches ran an exe linked before the last comment-only source edits; relinked, `dynamic`, `growth` and `terrain-displacement` were rerun on it and pass. `displacement` and `displacement-rays` unchanged (surfaces identical except identity and W20's Reyes ties, 1-2 px). Terrain fixture against the stage-start reference (W32, W34): `terrain` and `terrain-rays` surfaces identical except identity, lit captures within the highlight rule; `terrain-pt` surfaces identical except identity, tiles within the rule; raster against path traced (`check_terrain`): layers/flat share 0.980 in both, mean difference 0.0028 of the mean share (limit 0.05). `terrain-displacement`'s surfaces are reported, not judged (W34): over three launches the depth was byte-identical to the reference in the flat step every time and in the layers step once, and differed in 32% of the layers step's pixels in another (RVT height residency); normals differ in 4-33% of pixels, base colour in 0-4%. Demo compiles 67, all first use of changed shaders, none repeated. SaveLab (r20), pre, post, pre, post, 0 compiles in every launch: census objects 16873, rows 3813 (reference 3814: load order), picks match, `EvaluateMaterialGroupsPass` pre 1.111, 1.100 ms, post 1.065, 1.115 ms; terrain pose picks match (family Terrain), pre 1.252, 1.247 ms, post 1.254, 1.249 ms; terrain-pt `PathTracePass` pre 10.895, 11.126 ms, post 10.486, 12.289 ms; terrain-rays `EvaluateMaterialGroupsPass` pre 1.224, 1.226 ms, post 1.254, 1.230 ms (+0.3%). Program counts are 15 or 16 (18 once) on both sides (D38). **Reflections:** terrain hit shading moved from `Ray Traced Reflections Pass` into `ReflectionHitEvaluatePass`, so the gate's per-pass result (hit evaluation +4.5%, FAIL) compared different work. The reflection workload also varies between launches of one build: two pre launches counted 2.17M and 3.42M terrain reflection hits over 8 frames. Over the gate and two more interleaved runs, the two passes' sum was pre 3.538, 3.645 / 2.814, 3.441 / 4.062, 4.081 ms and post 2.906, 4.814 / 4.026, 2.708 / 4.741, 4.122 ms. In the last run `ReflectionHitHistogramPass` measured the workload: pre 0.266, 0.266 ms, post 0.258 (matched) and 0.378 ms (42% more). At the matched workload the sum is +1.0%, within the rule. The gate now judges the sum. One post launch logged "Static scene cut has owned groups but no selectable pages" (a known flake). **SaveLab images:** the pre host cannot capture, and the harness now warns on that instead of failing. The reference captures are the gate's two post launches (W35). Between them, terrain-pt's surface planes are identical; at the terrain pose 31% of normal-roughness pixels differ (mean 1.1%) and 0.4% of base-colour pixels. Later post launches at terrain-rays pass the rule; 8-bit targets are judged by their mean (W35, amended). **Open:** D33, D38; W32-W36. **Handover for OP7.4:** the trees hold OP7.3 uncommitted (commit order ClusterLOD, Terrain, BasicRenderer, SARP). `reference/current` holds the terrain fixture's demo references (stage start) and the SaveLab terrain captures (OP7.3's post launches). `pre/` is OP7.2's bundle, so OP7.4 starts by replacing it after OP7.3 is committed: build `BasicRendererDemo` as well as the deploy (the `all` target does not relink the demo), preprocess, then `pre-snapshot`, then `savelab --poses terrain,terrain-pt,terrain-rays --sides pre,pre --update-captures`, so W35's references and the start's timings come from the stage's start. Empty `NO_PRE` (W32). Pass `--keep-runs` above 3 in a gate: the default deletes the oldest run directories, the gate run's included. Judge terrain-rays reflections by their sum. |
| OP7.4 (the terrain overlay source; compose variants per opted-in row) | Done 2026-12-14 | As §11.2's row. **Compose variants:** content and scripted programs compile without overlays, so a program's identity no longer depends on the sources. `slab::mg::ComposeProgram` (SlabCore) makes a program's compose variant: the program with its overlay plans per source and preset, no family, its own hash. `BrMaterialProgramTable` registers it as another runtime program the first time a row of the program opts in (`EnsureComposeVariant`, with the overlay dispatch of the current source revision) and moves the rows whose objects opted in onto it (`RetargetRow`, an instance copy: `ProgramRuntime::CopyInstance`, `MaterialInstancePool::Copy`); blended and proxy rows do not compose (W24). The opt-in names objects and their material rows (`Renderer::SetInstanceMaterialOverlay` takes object ids with material ids; `material.overlay` collects them from the object's mesh instances). The registry takes a source at any time (copy-on-write set with a revision; the dispatch file is per revision). A source's closures count their own normal basis in the plans (`ComposeOverlay`; a record sized without it overran its block). **Terrain source (OD29):** BasicRenderer's terrain integration registers `terrain` (`RegisterBrTerrainOverlaySource`, `Field`, `MixOver`, one slab; `BR_TERRAIN_OVERLAY_SOURCE=0` skips it); its HLSL (`MaterialsHost/terrain_overlay_source.hlsli`) evaluates the terrain's surface at the sample's position projected onto the terrain's base surface (`TerrainEvaluateSurface`: the RVT where resident, W46), the terrain's normal riding the closure, and gives the depth below the base surface plus the terrain's blend height (its layers' geometric height times `a.y`); the mesh's `blend.height` enters through the height policy. The base surface is a per-region height lattice (`TerrainRegionDesc::surfaceHeightStart`, `TerrainRegionInfo::surfaceHeightWord`, `TerrainSampleSurfaceHeight`; W44: only `demo.terrain` supplies one). `MaterialsOverlayQuery` gained the sample's position gradients. **Also:** the preprocess warms the RVT telemetry variant (owner ruling 2026-12-14, §13); the hit classification's per-bin counts are read back and logged per launch (§13). **Fixture:** `TerrainBlend.cs` (two spheres on `demo.terrain`: `M_blend_rock`, one slab, and `M_blend_layered`, four closures, whose composed five fit back to four; record words 11 and 21), scenarios `terrain-blend`, `terrain-blend-pt`, `terrain-blend-animated` (band 0.05-0.45), `terrain-blend-cs`, `terrain-blend-cs-pt` (§11.3: the band above the terrain, no blend height), judged by `check_terrain_blend` (W47). **Tests:** `MaterialFitCompileTests` compose program (hash, plans equal to a compile with overlays, budget, no family); `ProgramRuntimeTests` instance copy. **Gate** (pre side OP7.3's bundle, SARP 37c9212): deploy and preprocess (38 programs, 0 gaps, 0 did not compile; 203 static-import compiles after the shader edits); `build.cmd 16 all` clean; ctest 176 of 176 (`CLodModuleBoundaryAudit` among them). Demo: every scenario passes against the reference (post side; the terrain blend ones post only, judged against each other): blend steps unchanged (w = 0.5 fraction 0.500 in every mode, raster against traced IoU 0.96 height, 0.93 CS); terrain-blend 574 raster / 581 traced tiles change, IoU 0.86; CS 446/428, IoU 0.83; the sweep's change grows 45 to 177 over the five bands. Demo compiles 77, all first use of changed shaders (32 dependency-changed program bins, 14 path tracer libraries for the new programs), none repeated. SaveLab (r20) pre, post, pre, post, every pose, 0 compiles: counts equal (16873 objects, 15 programs, 3813 rows), picks match; census `EvaluateMaterialGroupsPass` pre 1.063, 1.079, post 1.112, 1.104 ms (+2.3%, the terrain source registered, nothing opted in); terrain pose and terrain-pt within the pre spread; terrain-rays: every pass within the pre spread, sum of reflections pre 4.386, 4.828, post 4.833, 4.307 ms, post hit counts 939168 and 938912 (6 bins). One terrain-rays post launch logged "Static scene cut has owned groups but no selectable pages" (a known flake), and one terrain-pt post launch failed the capture rule on `record-offset` alone with its records matching (D42). Captures against the stage-start references pass (W35's rule; 8-bit targets by mean). **Demo cost**, statistical profiler: a registered source with nothing opted in against no source (post): `EvaluateMaterialGroups` 0.739/0.740 against 0.752/0.746 ms, `PathTrace` 7.50/7.58 against 7.50/7.55; before (pre, process-wide compose) 1.13/1.11 and 8.23/8.13 ms, so non-opted pixels got 35% cheaper. Coverage and AVBOIT cases: `EvaluateMaterialGroups` pre 0.91-1.06 ms, post 0.57-0.70 ms (the same process-wide compose cost removed); AVBOIT's two smallest passes (0.04-0.06 ms) read above the pre side in the gate run by 4 µs and within it on a rerun. Composing (`blend`, the card at w = 0.5 over `demo.ground`): 2.20-2.25 ms with the terrain source registered, 1.29 ms without (every compose variant held every source), 0.74 ms not composing; OP7.3 1.43-1.47 ms. The terrain fixture's compose cost is unmeasured (the profiler never started with `demo.terrain`). **Open:** W42, W44, W46, W47, D42. **Handover for OP7.5:** commit order Plugins/Terrain, BasicRenderer, SARP. `pre/` is OP7.3's bundle: after the commit, deploy, build the demo, preprocess, `pre-snapshot`, then `savelab --poses terrain,terrain-pt,terrain-rays --sides pre,pre --update-captures`; the pre host then logs reflection hits, so `sum reflections per Mhit` is judged. Move the terrain blend scenarios out of `POST_ONLY` and take references. Per-source compose variants are the first thing to fix if a composing pixel's cost matters to OP7.5's decals, which add a Screen source to every variant's dispatch. |
| OP7.5 (decals; the compose pass, R0; per-source compose variants, the profiler with terrain) | Done 2026-12-14 | As §11.2's row, amended by the owner's answers (§13 "Blend approach"). **Module:** the Overlay stage (`materialOverlayAccumulate.hlsl`: a clear, then one dispatch per layer running the layer's program over its box into the overlay target, `overlayLayers.hlsli`) and the Compose stage (`materialOverlayCompose.hlsl`, `MaterialEvaluation.h` `Stage::Compose`): after evaluation, each covered pixel's stored surface is decoded, the overlay composed by MixOver or LayerOver (on the canonical tree in registers when the result is within the high budget, `MaterialsComposeTree`; else on the form with the stored shape's plan), re-encoded with a record from the pool's tail (`MaterialSurfaceAllocateRecord`), the header's overlay bit set. Plans as data (`Materials/ComposePlans.h`: per program, `PlanOverlayFit` on its high-preset stored shape under each operator, keyed by the record's shape word and the closures' flags and basis labels; the table `Materials::Programs::ComposePlans` in the program storage group). `MaterialsTreeSimpleProjection` moved to `surfaceRecord.hlsli` (shared by evaluation and the pass). No `Screen` source and no per-row variant for decals (the domain stays registered until R3 removes it). **Host:** `Renderer::SetMaterialOverlayLayer` (`BasicRenderer/Assets/MaterialOverlay.h`: a program, a box, an operator, weight, thickness), the demo command `material.decal` and C# `ctx.Materials.Decal`; every primary pixel in the box receives the decal (no opt-in; Reyes patches, voxels and SARP grass excepted, W51); the overlay target and both passes exist only while a layer is published (graph rebuilt on the first and last); the preprocess builds the clear and compose pipelines. **Per-source variants** (accepted): a row's compose variant holds only the sources it opts into. **Profiler with terrain fixed:** the scene task's in-flight flag became a backlog flag. **Fixture:** `Decals.cs` (`decals`, `decals-pt`; references written at this stage's end); `MaterialBaselines.cs` `SLAB_DECAL_WEIGHT` for the `decals` cost case. **Gate (2026-12-14):** deploy, preprocess (one "bad function call" mesh artifact failure, PASS on rerun), full-build (two output locks, PASS on retry), ctest 176/176, demo all PASS (`coverage-program-sw` and `blend-pt` on their one retry; the terrain blend scenarios differed from their OP7.4 references only in `record-offset`, the per-subset variants resizing the variant bins' records, and their references were retaken), `decals` endpoints exact (w0 surfaces identical; w1 base colour equal to ground's on the floor, 0.0000; w05 0.499-0.500; the four-closure program composed only inside the box through its plan), `decals-pt` w1 equal to none. SaveLab pre,post,pre,post: counts exact, 0 compiles, timing within the rule (census `EvaluateMaterialGroupsPass` pre 1.091/1.103, post 1.093/1.130 ms; terrain pose pre 1.268/1.240, post 1.223/1.243; `terrain-pt` `PathTrace` pre 10.583/10.552, post 10.696/10.535; terrain-rays reflections per Mhit pre 4.668/4.654, post 4.596/5.135); terrain-rays post captures beyond the rule on lit HDR alone (launches are bimodal, a pre launch as far from the reference). Cost: no decal, `EvaluateMaterialGroups` pre 0.755/0.741, post 0.739/0.742 ms (deferred), `PathTrace` 7.491/7.519 against 7.496/7.496 (PASS); a view-filling decal: `MaterialOverlayCompose` 1.44 ms (W57; 11.5 ms on the form before the tree path), `MaterialOverlayLayers` 2.0 ms, evaluation unchanged. hdr-noise PASS (post-pre tile_max 0.872, mean 0.36%). New rows D43, W51, W52, W56, W57. |
| OP7.6a (the blend study's R1-R3; the screen decal path deleted) | Done 2026-12-14 | **R1:** a source is two functions, `Distance` and `Surface` (`Materials/OverlaySources.h`, generated dispatch `MaterialsOverlayDistance`/`MaterialsOverlaySurface`); the weight comes first and the surface is evaluated only where `w > 0`. The near limit is a source parameter, default 1024 units (owner's answer 8); `blend.height` is no longer read by composition (answer 4; the export itself stays in the language). **R2:** `Field` sources compose in the module's compose pass, not in program kernels: the classification lists the pixels whose row record carries the compose word (`MATERIALS_HOST_CLASSIFY_COMPOSE`, `composeList.hlsli`, a list of the covered pixels), `Stage::Compose` (`ComposeFieldCS`, the canonical tree in registers) composes them and appends pixels whose result is over budget to a second list, which `Stage::ComposeForm` (`ComposeFormCS`, its own dispatch, W57) composes with the plan for the stored shape and source, read as data (`ProgramComposePlans` per registered source). Opt-in is per-object data (the overlay record and the row's compose word): toggling it compiles nothing and rebuilds no graph. The opt-in default stays off (W64; the owner's CS-style opt-out default is R5's). Reflection hits are not composed (W60) and the path tracer composes nothing (W59; R5's continuation ray). **R3:** compose variants deleted (`ComposeProgram`, `EnsureComposeVariant`, `RetargetRow`'s retargeting, `AppendOverlayDefines`, `MATERIALS_KERNEL_COMPOSE`, the `kOverlayPlan*` generation; generator version 12). **Decals (owner, Materials_Decal_Review.md):** the screen path is deleted (accumulation pass, screen compose, overlay target, `Renderer::SetMaterialOverlayLayer`, `material.decal`, the C# binding, the `decals` scenarios, the `Screen` domain); decals become geometry in §11.2's decal stage. **Measured** (demo cost cases, post against the OP7.5 bundle, statistical profiler): terrain-blend (M1: in-kernel 9.80/9.86 ms against 6.60 none, +3.2) now Evaluate 6.60/6.34 + Compose 1.24 + ComposeForm 1.47 ms, about 9.2 ms, +2.65 ms over none (M3: -0.6 ms against M1; M2 after R1 alone, measured in-kernel earlier in the stage: +2.82). The view-filling plane blend (`blend`): in-kernel +0.58 ms (1.33 against 0.75), the pass +1.93 ms deferred and +2.00 ms stochastic: about 3.3x for a full-screen compose (W61). A source registered with nothing opted: the two empty indirect dispatches 0.04 ms, Evaluate 0.742 against 0.747 (M5's demo half). SaveLab: census and terrain Evaluate within the pre launches' spread, terrain-pt PathTrace +0.8%, 0 compiles (M5: SaveLab registers the terrain source and opts nothing in, OD31; the run-time toggle is the demo's). D43: blend against blend-noterrain PathTrace +0.3% post (gone); the path tracer is 0.6 ms cheaper in `blend` since it no longer composes. Not measured: time per composed pixel, M4's `M_blend_layered` old-against-new image, M6's record pool bytes (W62 lists the compose lists' 17 MB at 1080p). **Gate** (run 20261214_202603, retries 20261214_205935): deploy, preprocess (38 programs, 0 gaps), full-build PASS; ctest 175/176 (`MaterialsSurfaceGpuTests.compose`, D46); demo all PASS on their judgments (`coverage-program-rays` on its one retry, the DLSS flake; the three terrain-blend scenarios failed only the retired compose-variant check, removed from the harness); blend, terrain-blend and custom-surface endpoints exact (w0 = none, w1 = ground at fraction 1.000); custom surface raster against path traced within 0.004; SaveLab census and terrain-pt PASS; terrain post2's capture outlier passed on retry (surface planes within noise); terrain-rays: reflections' sum +3.8% at 9-48% more hits (per Mhit -4.2%) and the known "Static scene cut ... no selectable pages" flake; lit and upscaled HDR not meaningful until the bimodal terrain-rays launches are fixed. Found and fixed in the gate: with a `Field` source registered, the reflection-hit classification did not declare the compose commands. |
| OP7.6b (the blend study's R4 and R5; OP7's close-out) | Done 2026-12-14 | **R4:** the `view_depth` policy (`OverlayPolicy::ViewDepth`, `MATERIALS_OVERLAY_POLICY_VIEW_DEPTH`): the depth below the source surface along the view ray, d * n.y / max(n.v, 1e-3), then the height ramp; the CPU twin `OverlayPolicyDistance`, tested against the GPU on WARP (`MaterialsSurfaceGpuTests.compose`'s policy cases, 4 normals x 6 views x 17 depths) and on the CPU (`ProgramRuntimeTests`). A source's distance function returns the source's normal; the query carries the view direction. The terrain source carries vertex colour (W44's half): the base lattice holds optional RGBA8 colours (`TERRAIN_SURFACE_FLAG_COLORS`, `TerrainSampleSurface`), passed to `TerrainEvaluateSurface`. **R5:** CS's look is a policy beside ours (`view_depth` with `light_at_source`), both selectable per instance (`Renderer::SetInstanceMaterialOverlay`, `material.overlay`). CS-1: a host raster flag (`MaterialRasterFlagsDepthOffset`, set on terrain rows when `clodRasterDepthOffset` is above 0) maps to CLod's `CLodRasterBucketTraitDepthOffset`, which pushes visibility depth back by b below a near depth n (default 1024) and fades it out over [n, n+2b] in the hardware and software visibility writers; CLod names no terrain. The host-owned scene depth: BR's evaluation resolves the primary linear depth back for pushed rows (`BrResolvePushedDepth`, in the identity hook: the classification runs before CLod's late depth copy), and composed `light_at_source` pixels write the source surface's depth (`MaterialsHostComposeLitAt`), so they light at the terrain. Raster only: the path tracer shows neither look and the push changes nothing there (W75). The opt-out default is not built (W74, owner question); the push is a global setting, off by default (W72). Demo: `terrain-blend-cs` is CS's look (step `cs`, the buried skirt revealed and faded into a tinted terrain) beside band-above (step `above`). **Gate fixes:** bimodal terrain-rays captures (SaveLab captures at a fixed frame after a prime capture, RGB-only judging of float targets, references retaken), D46 (cover-move plans held to the fit's bound, W67). **Measured** (statistical profiler): Item C (W61): the view-filling `blend` composes 2,051,083 pixels in 1.85 ms deferred (about 0.9 ns a pixel; early-return probes: list, object, query and weight 10%, the source 7%, decode/compose/encode/store 83%, W69); `terrain-blend` 157,230 composed pixels (138,374 complex), Compose 1.24 + ComposeForm 1.30 ms, about 15.9 ns a composed pixel. M6: records with `blend` opted +2.82M words over none (OP7.5 in-kernel +1.52M; W68). M4 (OP7.5 reference against OP7.6, terrain-blend, by identity; confounded by OP7.5's `blend.height`, W65): the plain row 12.8% HDR mean, the layered row 23.1%. M7, demo (`terrain-blend-cs` cost case, post): none Evaluate 6.666 ms; above Compose 0.677 + ComposeForm 1.253; cs Compose 0.404 + ComposeForm 0.363, Evaluate +0.062 (the resolve), Raster2 0.010 against 0.002. M7, SaveLab terrain pose, push 16 against off (one launch each, 120 samples): HierarchicalCulling1 0.461/0.457, Culling2 0.193/0.197, Raster1 0.380/0.395, Raster2 0.004/0.004, SW raster 1 0.344/0.345, SW raster 2 0.021/0.020, Evaluate 1.283/1.228 (+4.5%, the resolve); the pose compiles the pushed bucket's 2 raster pipelines (W73); culling counts are not in the harness's output. Push off: SaveLab within 3% of the stage start (below). R4's compose additions: `blend` Compose +6.5%, `terrain-blend` ComposeForm +13% pre to post (W76); `blend-off` Evaluate 0.745/0.744. The opt-out default was not built: its list and front-half cost over SaveLab's object pixels is estimated near or above 3% (W74). **Gate** (run 20261214_220006, follow-ups 20261214_225150 to 20261214_231331): deploy, preprocess (896 s cold: 653 static import shaders, 2 recorded compose bundles of the old dispatch dropped; 38 programs, 0 gaps) and full-build PASS; ctest 175/176, `OpenRenderGraphExternalResourceTests` failed under -j16 and passed alone (D53); demo: every scenario PASS on its judgment except `displacement` (HDR 1.96%, base colour), which passed on its retry (D54); blend, terrain-blend, terrain-blend-cs steps PASS (above 2.9%, cs 0.9-1.0% of tiles); `MaterialsSurfaceGpuTests` all PASS (D46's split). SaveLab: Material.cpp is in the converter fingerprint, so the pre side read rewritten payloads (874 rows against 3813) and is not a comparison; post was judged against the reference and the stage start. The gate's post launches failed timing (Evaluate +9 to +20%: the push's depth resolve tested the record's flags before its loads); fixed and re-measured post against the stage start: census Evaluate 1.054/1.078 against 1.087/1.082, terrain 1.259/1.275 against 1.229/1.254 (+0.4%), terrain-pt PathTrace 10.661/10.697 against 10.507/10.573 (+0.8%), terrain-rays Evaluate -3.7%, reflections passes within 3%; 0 compiles everywhere. Captures against the reference at frame 1500 PASS except terrain post2 and its retry (the whole terrain's normals, D50); terrain-rays post2 in the gate, base colour 31% (D50). hdr-noise PASS (pre-pre tile_max 0.812 mean 0.46%; post-post 0.499, 0.39%; post-pre 0.421, 0.36%; post-pre2 0.780, 0.37%). New rows D48-D51, D53, D54, W67-W76; closed D46. |
| OP7 close-out | Done 2026-12-14 | **Delivered against OP7's goals (§11, §11.2):** overlay sources and weight policies as module data (OP7.1); custom surface nodes, terrain as a program with the RVT as its cache (OP7.2); terrain in rays and displacement, CLod's terrain special cases out (OP7.3); the terrain overlay source (OP7.4); the generic compose pass (OP7.5, R0); `Field` sources through it with compose variants deleted and opt-in as data (OP7.6a); the `view_depth` policy, vertex colour and CS's look through a CLod depth-offset trait (OP7.6b). The module expresses Community Shaders' terrain blending as data and policies (§11.3), raster only. The screen decal path was built and deleted (OD32 superseded): decals become geometry. **Open:** the opt-out default (W74) and the push as a per-source parameter (W72), owner questions; the path tracer's continuation ray (W59, W75) and reflection hits (W60); compose cost (W61, W69: store/encode dominates; W76: R4's additions) and tail-record growth (W68); the push's readers before the resolve (W70, W71, W73); D48-D51 and D53-D54 (capture noise, denoiser restart, RVT and terrain-normal bimodality, OP7.5's ctest record, two gate flakes); SARP opts nothing in (OD31). **Next:** Decals as geometry (§11.2), then OP8. (Decals as geometry deferred by the owner 2026-12-14: OP8 is next, §11.4.) |
| Decals as geometry | Deferred 2026-12-14 (owner) | The decal stage of §11.2 (Materials_Decal_Review.md S2) is not built: the approach to decals will be revisited later. |
| OP8 staging | Planned 2026-12-14; Q1 (b), Q4 (a) answered; Q3 decided (c) and Q2 decided (c) 2026-12-15 | Five stages in §11.4: OP8.1 the external kind per pixel in a `Mix`, registered variant kinds stored (and covers as a registered closure kind's role); OP8.2 the provider API (module-shipped provider libraries, host-injected, terrain moved onto it, per-program resource declarations); OP8.3 the in-tree example provider module (Function, resource view written by its own compute pass through OP6b.1's exports, geometry stream; the four missing cases each); OP8.4 contributors as a Materials module API with full surfaces (opaque instance handles; a coated contributor); OP8.5 close-out. OD27 (i): no C forms. Q1 answered (b), Q4 (a); Q2 decided (c) by the owner 2026-12-15 (CLod attribute sets behind the host's per-mesh name table, built in OP8.3) and Q3 decided (c) 2026-12-15 (covers as a closure kind's role plus typed per-closure extensions, built in OP8.1). |
| OP8.1 (the external kind per pixel; covers as a kind's role; typed closure extensions) | Done 2026-12-15 | **Kinds:** the example module registers its kinds through `example_kinds::RegisterExampleKinds` (the demo calls it; the `BR_EXAMPLE_MATERIAL_KINDS` switch is gone): EXTERNAL_DIFFUSE, EXTERNAL_TWO_TONE (closure 17, a 32 B record) and EXAMPLE_BRUSH (extension 16, a Distribution extension of one unit: S = 1 + a cos 2phi about the frame's tangent, mean 1, with its CPU twin). **Storage, layout 8:** header bit 19 `extensions`, bit 23 `extensionTable`; a closure's payload word 0 bit 31 marks extensions, a table word after the extra bases, 16-byte extension units, up to two per closure; registered closure records of 16 or 32 B (Materials_Storage_Layout.md). Glint is the first Distribution extension (`slabExtensionGlint.hlsli`; `slabVariantGlint.hlsli` deleted). Covers are each closure kind's role (`CoverModel`/`MakeCover`), `RegisterCoverKind` removed; each extension has a drop-or-bake fit move (`DropExtension`). Generator 12 to 13; compose key entries 5 words. **Fixtures:** `kind_mix.mtlx` and `KindMix.cs` (scenarios `kind-mix`, `kind-mix-stochastic`, `kind-mix-pt`: `Mix(EXTERNAL_DIFFUSE, Slab, w)` with w from a texture channel and a ramp, and `Layer(coat, Mix)`, judged raster against path traced per tile); `program-kinds` widened; test kinds TEST_RIPPLE (a 2-unit extension) and TEST_VEIL (32 B record, own cover) in the GPU tests. **Gate** (runs 20261215_021736 and 20261215_030948): full build, ctest 177/177; preprocess 38 programs, 0 gaps, 0 failed (939 s, see §11.4); demo every scenario passes, 0 compiled except the known Reyes `no_record` pair (`growth-pt` and `resize` failed on GraphHost submission/placement flakes in the first run and passed on rerun); SaveLab pre,post,pre,post: 0 compiled in every launch, counts equal (objects 16873, rows 3813/3814 by load order), picks match, every timed pass within the pre launches' spread or under 3% (EvaluateMaterialGroupsPass census 1.039/1.147 pre against 1.047/1.091 post; terrain-pt PathTracePass 10.50/10.52 against 11.09/10.54, +0.1%); captures match the references (slab-header planes differ only in the layout version, a rule the harness now applies); one post launch logged the streaming error D60, also logged by two pre launches of the run. Cost: coverage and blend-off pre and post equal. **Fixed:** the pixel pick's stale glint bit, the GPU fit's fold of a registered kind into a Dielectric cover, registered kinds with more than 4 record floats, and the harness's pre side not swapping `MaterialsKinds/`. **Open:** the Fuzz cover over a white Lambertian at 1.017 (fixed in OP9.1), D60. |
| OP8.2 (the provider API; terrain onto it) | Done 2026-12-15 | **Module:** `Materials/ProviderLibrary.h`: `ParseProviderLibrary`/`LoadProviderLibrary` (a MaterialX document of `nodedef`s with `brhlsl` implementations and `br_external` declarations, the contract's terms as `br*` attributes, read by an in-module XML subset reader until OP9.7b), `ProviderSet` (copy-on-write snapshots, listeners, all-or-none library registration), `Providers()`, `RegisterProviderLibrary(path, shaderRoot)`, `ProviderDependents` (the programs whose link left a name unbound; `TakeInvalidated` on registration). `ProviderRegistration` gained `exportName`, `encoding`, `addressing`. `GeneratedProgram::resources` is the union of its bound providers' resource sets; `ProgramSourceStore::Resources()` the union over the programs written (archived as `resource_set.txt`, slot files `r_<id>.hlsli`), `ProgramDispatch::resourceRevision`. **Host:** `MaterialManager` listens to the set and recompiles exactly the dependents (`RecompileForProviders`); `ContentProgramProviders` is the `Providers()` snapshot. `BrProviderResources` maps set names to resources (`RegisterBrProviderResourceInterface`), declares the union on evaluation, hit evaluation, compose (with overlay sources' sets), CLod's displacement interface and the path tracer (`MATERIALS_PROVIDER_RESOURCE_SLOTS` replaces the terrain slot scan); a growth rebuilds the graph once and holds programs and displacement dispatches until it is attached (W89). **Terrain:** ORG-TerrainRVT ships `terrain_providers.mtlx` and `TerrainHost/terrain_material_nodes.hlsli` (moved from `MaterialsHost/terrain_surface_node.hlsli`); BasicRenderer registers it (`RegisterBrTerrainProviders`); `DeclareBrTerrainSampling` is gone; the terrain graph stays C++ (until OP9.4). **Tests:** `ProviderLibraryTests` (parse, the stated diagnostics, late registration recompiles exactly the two programs with the name unbound, resource sets), `MaterialDescriptionGraphTests` (the terrain graph's nodes equal the library's), `TerrainProviderLibraryValidate` (MaterialX validate). **Gate** (scoped by the owner's 2026-12-15 rule; runs 20261215_035831, 040441, 042506, 043104, 043628): deploy; preprocess 38 programs, 0 gaps, 0 failed (44 stale recorded bundles of the old terrain programs dropped); full build; ctest 176/178 (`RendererBuildInputAudit`: the two new `BrProviderResources` files are untracked until staged; `BasicTelemetryTests` C6, passes alone); demo, all 37 scenarios: every one passes, `custom-surface`'s w1 step was 2% over its history-noise allowance once (surface planes identical) and passed on rerun; demo compiles are the path tracer libraries' first build (their identity carries the slot define) and the Reyes pair. SaveLab census, terrain, terrain-rays, terrain-pt, pre,post then post,pre: 0 compiled, objects 16873 and rows 3813 equal, picks match; `EvaluateMaterialGroupsPass` census +3.2% then -1.5%, terrain +0.8%, terrain-rays +0.7%/-0.2%; `PathTracePass` +16.4% then -0.8%; terrain-rays reflections sum +8.4% and +12.6% with post at 939k hits against pre at 683k/776k (per Mhit -21%/-7%), then an interleaved pre,post,pre,post within spread with both sides in both modes (pre 485k/939k, post 939k/639k hits): D51's bimodality. Captures match the references. Cost and hdr-noise skipped (no per-pixel change). **Harness:** the run-wide rule for D60 (W87). **Open:** W87, W89. |
| OP8.3 (the example provider module; named geometry streams) | Done 2026-12-15 | **Module:** `Plugins/ExampleMaterialProviders` (target `ORGExampleMaterialProviders`; links ORG and ORGModuleServices, no Materials, SlabCore or BasicRenderer include: `ExampleProvidersModuleBoundaryAudit`): `example_providers.mtlx` declares `example.ripple` (Function; CPU twin `RippleTwin`, attached by the host), `example.wetness` (view, world-planar, its export, fallback and state `ExampleProviders::Wetness`, `::WetnessFallback`, `::WetnessState`, resource set `example.wetness`) and `example.mask` (stream). Its compute pass `ExampleProviders::Wetness` writes the state and fallback every frame and the texture while `Runtime::wetness` is on; `Options::pass` and `Options::exports` split the pass from the exports for a host of several graphs. `ExampleProvidersTests` checks the library and the twins. **Materials:** `materialProviderView.hlsli` `MaterialsViewRead` (world-planar and UV; W94), generator 14 emits view reads and stream reads as host `Stream` inputs; `ProviderLibrary` reads `brstate` and validates `braddressing`; the instance-row stream presence bits are gone (`MaterialInstanceData`, `ProgramRuntime`). **CLod (Q2 (c), staging steps 1-3):** a UV set gains `components` (1-2) and a simplification `weight`; the component count sits in `uvBits` bits 16+ only when not 2, so no cache changes (names kept, W92); `CLodPageDecoder::UvComponents`. **Host:** BasicRenderer's per-mesh stream table (`BrMeshStreams`, `Builtin::MaterialPrograms::MeshStreams`: per template the bound programs' stream names to set index), answered in `materials_program_host.hlsli` (`MaterialsProgramMeshStream`, through `ClodFetchAttributeSet`, for every host that includes it; the path tracer's slot scan names the table); missing (material, mesh) pairs are reported once each and counted (`MaterialProgramStats::missingStreamPairs`). glTF imports `_name` attributes as named sets (W93). `PipelineRecipe` gains `KeepExtensionWhenPathTraced` and accepts `kNoFrameEpoch` extensions (W95). **Demo:** `BR_DEMO_EXAMPLE_PROVIDERS` `startup`/`late`, the `example.providers` command, scripted programs rebound through `ProviderDependents` on registration. **Scenarios:** `providers` (raster) and `providers-pt` (path traced): fixtures `mask_sphere.glb` (with `_example.mask`) and its twin without; steps before registration (defaults), registered with the producer off (ripple, the fallback, the stream on one mesh only, missing pairs 0/1/1, availability unchanged), producer on (the texture's spread, availability rising), 2 rebinds; harness `check_providers`. **Not covered:** a sample outside the view's region and the debug view's default marker are not judged separately; screen and instance addressings (W94); coverage hits declare no provider resources (no coverage program reads a view; fixed in OP9.2). **Found:** equal-content materials loaded together gave an intermittent logged refusal (fixed in OP8.4). W87 now also covers D60's publication message. |
| OP8.4 (contributors as a module API; full contributor surfaces; opaque instance handles) | Done 2026-12-15 | **Module:** `Materials/ContributorProgram.h`: `materials::RegisterContributorProgram(graph, providers, options)` compiles any surface graph against the host's providers and writes it through the host's `ProgramSourceStore` (`ContributorOptions`: compile options, store, host defines, `records`); it returns the pipeline's defines (the module's program defines, then the host's), the constant block, roles, instance slots, `recordWords` and `closures`. With `records`, a program that is not one simple slab defines `MATERIALS_CONTRIBUTOR_RECORD_WORDS`, and the pass writes its full surface with `MaterialsWriteSurfaceForm` (`materialSurfaceWriteForm.hlsli`, interface `materials.surface.write.records`, `SurfaceContract::kContributorRecordWrite` on the record offset, pool and cursor): the kernel's form encoded, the record taken from the pool's tail (cursor word 0, as the compose does). It is a file beside `materialSurfaceWrite.hlsli` rather than a path inside it, so one-slab contributors (grass, hair) declare no record resources. **BasicRenderer:** `GetContributorProgramHost()` (its providers, compile options, store and host defines); the OpenPBR-arguments entry stays as a compatibility path for hair (removed in CS1). **SARP:** grass calls the module API, one slab. **Example contributor (Q1):** `Plugins/ExampleContributor` (target `ORGExampleContributor`, boundary audit `ExampleContributorModuleBoundaryAudit`; host side `src/Integrations/ExampleContributor`, `shaders/host/example_contributor`): a compute pass that ray-casts up to four spheres per pixel against the scene depth and writes each hit's surface through the module, after material evaluation; variants plain (one slab) and coat (coat weight 1, roughness 0.1, IOR 1.6 over a 0.6 base: two closures, 10 record words). Deviation from the row: spheres, not a card field drawn by its own raster (the record write is what is proved; the geometry is the contributor's own either way). Raster only (W99): no ray hits. Demo: `BR_DEMO_EXAMPLE_CONTRIBUTOR=1`, command `example.contributor`. Scenario `contributor-coat` (deferred_vsm and stochastic; harness `check_contributor`). **Instance handles:** `materials::InstanceHandle` (row and generation); a stale handle is refused by every call (`ProgramRuntimeTests` `TestStaleHandles`). **Equal-content materials fixed:** a row artifact older than the row's applied source revision retires quietly and re-dirties the material (`MaterialManager::ApplyMaterialRowArtifact`); the twin fixture has the same clay again. **OP8.3's open criteria:** the provider defaults debug view (`MATERIALS_DEBUG_VIEW_PROVIDER_DEFAULTS`, output type 80): generator 15 notes each provider read that takes its default and every read of an unbound `marker` declaration (`MATERIALS_PROGRAM_NOTE_DEFAULT`, `GeneratedProgram::notesDefaults`), shown by the program bins' debug variant, which such programs now take (W98). `providers.mtlx`'s ripple is `marker`; `Providers.cs` adds the `outside` step and a defaults view capture per raster step; `check_providers` judges the outside sample (defaults), the view per step and raster against path traced. **Gate:** passed 2026-12-15. Builds clean (all targets, BasicRendererDemo); ctest 258 of 258 (BasicTelemetryTests alone, C6; the build-input audit with the new files intent-added in a temporary index). Demo: `providers`, `providers-pt` and `contributor-coat` pass (outside sample at the default: green/red 1.00x, blue/red 5.21x raster and 4.46x path traced; defaults view as expected per step; raster vs path traced 14 ratios, worst 0.168 against 0.2; coated pixels 2 closures, coat roughness 0.1, plain 1 closure, 520042 px per mode, lit in deferred and stochastic); the whole demo set 61 of 64, the rest passing in a rerun or known: `coverage-program-rays` once (a scripted bind dropped by a content offer, fixed in OP8.5), `blend-pt` (D62), `custom-surface` w1 tile_max 0.0596 against 0.0592 once; 98 compiles, none repeated. `ProgramRuntimeTests` refuses a stale handle. Preprocess cold (generator 15): 669 s, 38 programs, 0 gaps. SaveLab: census pass (0 compiled, counts exact, -1.2%); terrain pass in a second pair (+1.4%, capture matches) after one outlier launch (terrain read wrong over the whole frame); grass (pose `terrain-grass`): 0 compiled, grass pixels 16738 against 16737, base colour, normal-roughness, slab headers and identity equal on all common grass pixels, lit HDR mean 0.08%, one slab per grass pixel. Next: OP8.5. |
| OP8.5 (close-out) | Done 2026-12-15, gate passed but for two known-defect lines | **Fixed:** scripted binds outrank content offers. `BrMaterialProgramTable` records the rows a scripted `Bind` holds (`IsScriptedRow`), cleared only by `UnbindRow`; `MaterialManager::ApplyContentCompileResult` and `OfferRowToContentPrograms` leave such rows alone, so a late content compile no longer drops a pending scripted binding through `DropPendingRow`. No unit test (the table needs the publication service; the race is timing-dependent); `coverage-program-rays` and the whole demo set are the check. **Docs:** `docs/scripting.md` "The materials scenarios" (the `material.*`, `example.providers`, `example.contributor` and `surface.pick` commands, `BR_DEMO_EXAMPLE_PROVIDERS`/`_CONTRIBUTOR`, output type 80); READMEs for `Plugins/ExampleContributor`, `Plugins/ExampleMaterialProviders`, `Plugins/ExampleMaterialKinds` (none existed); `Plugins/Materials/README.md` (registered kinds, the example modules, the contributor host and hair's registration); `Plugins/Terrain/README.md` checked, current since OP8.2; §8's extension table as built; Materials_Storage_Layout.md §2 (contributor complex pixels), §4.1 (the tail allocation built), §10 (the GPU twin done); the handoff rewritten; hair's exact registration change written down (handoff §7). **Gate** (full, `--keep-runs 25`): `pre-snapshot --git-head` first (OP8.4's exes, 0 shader files taken from HEAD; no converter-fingerprint file changed, so the pre side is valid). Deploy, BasicRendererDemo, preprocess (warm: 38 programs, 0 gaps, 0 failed, 128 s), full-build, ctest 181 of 181 (run 20261215_080700). Demo, all 40 scenarios (run 20261215_081129): 37 pass, 0 compiled; `dynamic` (HDR mean_rel 1.009% against 1%, surfaces identical) and `terrain-blend` (9612 C1 "stale timeline handle" errors) passed on rerun (run 20261215_082550); `program-kinds`' A/A steps failed twice (1.12%, 1.46%; surfaces identical) and passed in a clean launch of the same exe outside the harness (0.53%; pre exe 0.56%): D65, not reachable by OP8.5's change (no scripted bind before its step 2). `coverage-program-rays` passed; `custom-surface` w1 tile_max 0.0255 (allowance about 0.059); providers, providers-pt and contributor-coat pass as in OP8.4. SaveLab pre,post,pre,post on census, terrain, terrain-pt, terrain-rays, terrain-push and terrain-grass (run 20261215_082911): 0 compiled in all 24 launches; objects 16873 everywhere, rows 3813-3816 by load order; picks match; every timed pass within the pre launches' spread (`EvaluateMaterialGroupsPass` census pre 1.040/1.066 post 1.041/1.059; terrain pre 1.235/1.260 post 1.248/1.226; terrain-grass pre 1.233/1.225 post 1.227/1.217; `PathTracePass` pre 11.86/10.66 post 11.90/10.63; terrain-rays reflections sum pre 4.86/3.46 post 4.84/4.87, D50's bimodality; terrain-push CLod passes within spread). Captures: `terrain-post1` failed (lit HDR mean_rel 18.6% against noise 1.8%) and `terrain-grass-post2` was as wrong against `reference/op84_grass` (the harness has no grass reference set; judged by hand, lit 23.3%, base colour 0 on 54% of pixels): terrain read wrong over the whole frame recurred, two of four post launches of those poses, none of the four pre; OP8.5's code is inert in SaveLab (no scripted bind logged). `terrain-post2`, `terrain-grass-post1` and every terrain-pt and terrain-rays capture match. D60/W87: the static-streaming message in 1 of 12 pre launches (terrain-push-pre2) and 0 of 12 post; the publication message in 11 of 12 pre and 12 of 12 post, reported only. Cost (coverage, avboit; pre,post,pre,post, run 20261215_084423): every pass within spread; hdr-noise post-pre 0.23% and 0.47%, against pre-pre 0.46% and post-post 0.42%. **Found:** D65. **Open:** a terrain surface read wrong over the whole frame at the capture (later closed), hair's move (done in CS1). |
| OP8 close-out | Done 2026-12-15 | **Work (§11's OP8 row, with §11.1's "OP8 additions"), delivered:** kind registration with schemas and storage from outside the module (`materials::RegisterClosureKind`, `RegisterExtensionKind`, `RegisteredKindSchema`; registered closure records of 16 or 32 B, layout 8; OP8.1); "cover and variant kinds stored" as decided in Q3 (c): a cover is its closure kind's role and stores nothing of its own (by design: the normal form gives covers no payload), and the glint-only variant bit became typed closure extensions stored in the record's extension table, up to two per closure, with drop-or-bake fit moves (OP8.1); providers of all three shapes from another module, the resource view through OP6b.1's exports (OP8.2's provider libraries, OP8.3's example module); contributor registration as a module API with host-injected providers (`materials::RegisterContributorProgram`, OP8.4). **Gate criteria:** (1) *The external example kind used per pixel in a `Mix`*: met. `kind-mix`, `kind-mix-stochastic` and `kind-mix-pt` (`Mix(EXTERNAL_DIFFUSE, Slab, w)` with w per pixel from a texture channel and a ramp, and `Layer(coat, Mix)`): endpoints equal the single-kind programs, raster against path traced within the blend tolerance (OP8.1, and every later gate). (2) *An example module that supplies one value as a function, one as a resource view written by its own compute pass, and one as a mesh stream, each with its four missing cases exercised*: met where a case applies to the shape, not literally "each with four". The compile case (the library unregistered: defaults, then a mid-run registration recompiling exactly the dependents) is exercised for all three; the instance-registration case (a mesh without the stream: the default on that mesh only, one reported pair) applies to the stream only; the frame case (the producer pass off: the fallback, availability counted) to the view only; the sample case (outside the view's region, and the ripple returning false past its radius: defaults per sample, marked by the defaults view) to the function and the view. A function has no per-mesh or per-frame presence and a stream no per-sample one, so those combinations do not exist. Not covered: screen and instance-index view addressing (W94), a coverage program reading a view (done in OP9.2). (3) *Grass with a coat*: met as the owner reinterpreted it (Q1 (b)): an in-tree example contributor whose coated program stores a full surface (two closures, 10 record words, lit in deferred and stochastic, `contributor-coat`), and SARP's grass moved to the module API and stays one slab (SaveLab `terrain-grass`: grass pixels equal). Deviations: spheres ray cast by a compute pass rather than a card field drawn by its own raster (the record write is what is proved), and raster only (W99). (4) §11.1's DLL criterion does not apply: OD27 (i) kept the example modules in-tree, so the C forms of the services (C shader service, root ABI version, exports as C descriptors, `ORGContributorSample`) were not built and wait for the first out-of-tree module. **Also done in OP8:** opaque instance handles, terrain providers as a library, per-program resource declarations, the equal-content and scripted-bind races. **Not met or open:** hair still registered through BasicRenderer's OpenPBR overload (moved in CS1); Fresnel and Frame extensions are refused (lighting dispatched only Distribution until OP9.5b); the planned per-kind `Merge` and `ToSlab` checks of §8 were not added (the fit's `ToSlab` is generic and covered by `SlabFitTests`); the provider library is read by a subset reader, not MaterialX (until OP9.7b), and provider resources are the union over the run's programs (W89); the terrain graph is still C++ (until OP9.4); CLod's attribute sets keep UV-set names (W92); only the demo registers the example modules (W95); the defaults view only in program bins (W98); the Fuzz cover over a white Lambertian at 1.017 of the furnace (fixed in OP9.1) and the gate's flakes and launch-state defects D60, D62 and D65. **Next:** OP9 (content), which needs its stage plan (a §11.5) and the owner's scope call first (handoff §8). Decals as geometry stay deferred by the owner. |
| OP9 staging | Planned 2026-12-15; owner questions OP9 Q1-Q4 answered 2026-12-15 (§11.5, §13); OP9.3b added 2026-12-15 (the rest of the reciprocity error) | Re-scoped to the library side (§13 "OP9 scope"); the Skyrim library and SARP's lowering are OP11. Eight stages in §11.5: OP9.1 kind and fit correctness (the Fuzz cover's furnace excess, reciprocity, the energy-correct Sink W67, per-kind `Merge`/`ToSlab` checks); OP9.2 texture handles as graph values and record lists (LS3); OP9.3 the bounded `fold` (LS4); OP9.4 the terrain's `land` function over `fold` and LS6's measurement against the custom-node terrain; OP9.5 glTF through library functions, with MaterialX's surface shaders, `KHR_materials_*`, iridescence and anisotropy through Fresnel and Frame extensions, and `KHR_texture_procedurals`; OP9.6 USD through the library (UsdPreviewSurface, OpenPBR and MaterialX networks; primvars as named streams); OP9.7 the program-set archive, BasicRenderer's preprocess and content cache formats (no on-demand compiles in the demo; provider libraries through MaterialX by Q1's route); OP9.8 close-out with the full gate. Open rows left out are listed with reasons in §11.5. Questions: Q1 the run-time form of MaterialX documents (recommended: graph tables written offline); Q2 what content caches hold (recommended: the material's source, amending OD9); Q3 which glTF extensions (recommended: today's eight plus iridescence and anisotropy); Q4 the terrain form that loses LS6 (recommended: deleted). |
| OP9.1 (kind and fit correctness) | Done 2026-12-15 | **Furnace and reciprocity (sheen):** the Fuzz closure's LTC sheen is made reciprocal, `0.5 (R(v) D_v(l) / l.z + R(l) D_l(v) / v.z)` (CPU `SlabKinds.cpp`, GPU `slabClosureFuzz.hlsli` `SlabFuzzLobe`); the fuzz table's fourth column is now its albedo `A = (R + X) / 2` (X the reverse albedo, integrated when SlabCore builds the table) and one more row holds the cosine-weighted average of A per roughness; a fuzz cover transmits `1 - A`, and the fuzz merge bisects on `A(1)`. The layered furnace (`SlabKindGenericTests`) is within 0.05 of a closed-form bound for every closure under every cover (W101); the Fuzz-over-white-Lambertian case is no longer above 1. **Reciprocity (rest):** layering and covers are symmetric; reciprocity is a test (`SlabKindGenericTests`, limit 1e-3 for every kind but the Slab family's multiple-scattering term, 0.2; GPU `MaterialsSurfaceGpuTests.sampling` 0.02 without metals); the remaining asymmetry is Slab's Turquin compensation on rough metals (0.08 at r 0.3 up to 0.56 at r 1), left for an owner decision. **Fit:** extension merges (the plan records `DropExtension` of each extension kind a merge cannot keep, before the merge; `DropExtension` drops a slot and the GPU follows; a three-kind test), the GPU's F0/F90 quadratic lost precision (both sides use the cancellation-free root), a record basis threshold the CPU and GPU encoders now share, `ToSlab` matched the diffuse at normal incidence only (`ToSlab` capped the diffuse at the kind's average; merges match the inputs' own averages); per-kind `ToSlab` and Merge energy checks and reciprocity in `SlabKindGenericTests`, and on the GPU in `MaterialsSurfaceGpuTests.registered`. One baked table set, compiled into SlabCore (`SlabTablesBaked` library gone); `TEST_VEIL` is Slab-like; white and saturated two-tone examples. **Not done:** the energy-correct `Sink` (W67: residual recorded with the design; the compose test's directional bound stays). **Gate:** full-build and ctest 180/181 (`BasicTelemetryTests` 0xc0000409, C6, passes alone 3 of 3); deploy and preprocess (38 programs, 0 gaps, 756 shaders recompiled, no cache format changed: SlabCore is not fingerprinted); demo whole set: every scenario passes but `growth-pt`, whose difference is the sheen sphere alone (the furnace fix; reference retaken) and the known flakes (`custom-surface-pt` GraphHost, `blend` w1, `program-kinds` D65), each passing on one retry; SaveLab census, terrain, terrain-grass pre,post: counts equal, captures within noise, `EvaluateMaterialGroupsPass` post below pre on all three. Cost (new `stress` case, the fullscreen coat and fuzz panel): `EvaluateMaterialGroups` deferred 2.587/2.658 pre against 2.596/2.618 post, stochastic 2.581/2.634 against 2.640/2.650 (+1.4% over two pairs, inside 3%); coverage case unchanged. |
| OP9.2 (handle values and record lists) | Done 2026-12-15 | **Delivered (§11.5 "As built"):** record lists as a resource-view provider form (`brrecord` in provider libraries; `br_list_count`, `br_list_get_<type>` in brlib), texture handles as graph values (a `filename` field read from a record list feeds an `image` or a custom node; sampled with `NonUniformResourceIndex`; per-texture streaming feedback in the full host; no gradient of its own), the three missing cases (compile: default; frame: count 0; sample: default), the CPU twin over fixture lists, the demo's `demo.splats` (`BR_DEMO_SPLATS=1`); the coverage raster interface and ray hits declare the union while a coverage dispatch exists). **Gate (scoped):** touches the compiler, code generation, the provider library reader, the shared program includes (`materialProgram.hlsli`, `materialProviderView.hlsli`), the BasicRenderer host's sample function and CLod's coverage declarations. T1: `ProviderLibraryTests` (schema, layout, link rules, the three missing cases in the reference), `MaterialsMtlxFixtureTests` and the fixture suites with `record_list.mtlx`. T2: `MaterialsCodegenGpuTests` 72 cases on WARP (record_list's valid, out-of-range, unregistered and unavailable cases, a custom node with a handle; worst 4e-7); the 69 earlier programs byte-identical to the pre-change generation. build all and ctest 181/181 (`RendererBuildInputAudit` with the new files intent-to-add in a temporary index). Demo: `record-list` against `record-list-pt` ratio error 0.006 of the mean (tolerance 0.05), IoU 0.85; unavailable base colour one value; `record-list-coverage` and `-rays`: the card spans x -0.597 to -0.003 (its west half), floor shadows IoU 0.96. Smoke: baselines, coverage-program (and -sw, -rays), keys, displacement-rays, custom-surface (and -pt), providers (and -pt), contributor-coat, blend, program-kinds, kind-mix, terrain-blend all pass. Program archive: 320 programs shared with the pre-change run identical, the 5 new files are the list programs and their coverage dispatch; no generator version bump. Compiles: first use only (18 `dependency_changed` after the include edits); reruns compile 0. Cost (LS3, `record-list`): `EvaluateMaterialGroups` deferred 0.868 against 0.792 ms with constant handles (+9.7%), stochastic 0.869 against 0.806 (+7.8%), path traced within noise; per element 7 list opens, 6 record-row loads, 2 data-handle samples (Materials_Layered_Study.md). **Skipped:** SaveLab (generator unchanged, SaveLab's coverage set empty, so its programs and declarations are unchanged; the host change is under the data role SaveLab programs never emit), hdr-noise (no history change), full demo set (OP9.8). Gate harness: `record-list*` scenarios and `check_record_list`, the `record-list` cost cases, `terrain-push` out of the default SaveLab poses. New rows W105-W107, D69. |
| OP9.3 (`fold`) | Done 2026-12-15 | **Delivered (§11.5 "As built"):** the bounded fold with LS4's combines (`sum`, `argmax`, `Mix(Parameter)` merged in program, `Mix(Exact)` unrolled with max at most 4) in the graph IR, validation, the optimiser, derivatives, code generation (`[loop]`, early exit at the count), the f64 reference and the CPU twin; the MaterialX call form (`brfold`, `brlist`, `brmax`); one list open per body and coordinate, generator version 16. Fixtures `fold.mtlx` (T1, WARP), `fold_layers.mtlx` (C4, C5), `fold_argmax.mtlx` (C7), `fold_cost.mtlx`; scenarios `fold` and `fold-pt`; the gate's `check_fold`. Limitations in the Layered Study §7 and §13 LS4. **Rows:** fixed: identity from the canonical link's providers, the gate's pre bundle mixing shader generations, the codegen test's aliased fit tables; D71 (flake); W67 attempted and not landed. **Gate:** build, deploy, preprocess cold, ctest 180/182 (two flakes, each passing alone), build-input audit; program archive identical for every program without a fold or list (35 shared; 4 identities moved, text identical, from the identity fix); the fold scenarios and the demo smoke pass; SaveLab census, terrain, terrain-grass pre,post with 0 compiles, counts equal and `EvaluateMaterialGroupsPass` within 3% (after the pre bundle fix); cost, one pair, information: fold against unrolled within noise in raster, path traced +3.4%. hdr-noise skipped. |
| OP9.3b (reciprocal energy compensation) | Done 2026-12-15 | **Delivered (§11.5 OP9.3b "As built"):** Kulla and Conty's reciprocal lobe in place of Turquin's factor on the CPU model, the reference, the closure HLSL, the covers, the composer and the fit (`MatchSpecular`, `ToSlab`, the cover merges); the average table two columns; tables rebaked at grid 128 with a rim-warped quadrature. Reciprocity fixed: every kind reciprocal to 1e-3 on the CPU (1.65e-15) and the GPU with metals (3.85e-7). Sampling stays VNDF (the cosine mixture measured worse). Rough coloured metals darken (-9.6% at roughness > 0.75), dielectrics within 0.1%. Demo and SaveLab references retaken. **Not met:** the stress cost case +4.4%/+3.5% on `EvaluateMaterialGroups` (SaveLab flat); W111 (two GPU bounds loosened). W67 left for the fit planner. |
| OP9.4 (`land` and LS6) | Done 2026-12-15 | **Delivered (§11.5 OP9.4 "As built"):** the terrain's material as the terrain module's document (`terrain_material.mtlx`) in two forms, `M_terrain` (the custom node, default) and `M_terrain_land` (a `parameter` fold over the record list `terrain.layers`, the RVT's surface its default), chosen by `BR_TERRAIN_FORM`; the fold library `terrain_land.mtlx`; the layer, RVT and glint nodes; the RVT bake's host hook, under which the land form bakes from its own program; the module links no MaterialX (Q1), BasicRenderer loads the document through `ORGMaterialsMtlx`; the graph form's RVT bake runs its surface slice. Examples of both forms (`terrain_examples.mtlx`: height blend, stochastic moss detail, slope and altitude snow, vertex colour) with `TerrainExamples.cs`, the `terrain-examples` scenario and cost cases. **LS6:** land +47% `EvaluateMaterialGroupsPass` at SaveLab's terrain pose, 2.1x on the demo's direct layers; custom stays the default, both kept (Q4). **Images:** custom form unchanged (demo and SaveLab within noise); land form within the RULES in the demo, beyond noise in SaveLab at layer transitions (normals merged by the fit; attributed). **Rows:** fixed: a `static` layer context read back zeros; D75 open; W112-W115, W117-W120 new (W119: `TerrainEvaluateSurface` keeps its own body, the split cost +19%). |
| OP9.3c (average in the GGX texels) | Done 2026-12-15, not kept | **Tried:** the owner's 2026-12-15 follow-up to OP9.3b's stress cost: the average table's two columns (A, B) stored in the zw of every GGX texel of their roughness row (`Materials::Slab::GgxAlbedo` as `R32G32B32A32_Float`), so `SlabLookupTerms` took E_avg from the view lookup's own fetches (`SlabLookupGgxWithAverage`) and the albedo, cover, composer and fit call sites likewise; float32, the same nodes and the same lerp, so bit-identical. Gate (runs 20261215_203733 to 212053): full build, ctest 182/182 (reciprocity and furnace at their bounds), deploy, preprocess (39 programs, 0 gaps); demo `baselines`, `reflections`, `kind-mix` (and -stochastic, -pt), `program-kinds`, `coverage-program`, `coverage-program-avboit` pass against the reference (`baselines`' three path-traced tiles, tile_max 0.0132, are OP9.4's, identical on the pre side). **Cost:** `stress` `EvaluateMaterialGroups` over the warm launches of two interleaved pairs, deferred pre 2.640/2.666/2.646 against post 2.670/2.600/2.665 ms (-0.2%), stochastic pre 2.662/2.676/2.663 against post 2.677/2.608/2.655 (-0.8%): within the launch spread (about 2.5%), not measurable; coverage and avboit flat. The extra fetch was two loads of a 512-byte texture, cache-resident; OP9.3b's +4.4%/+3.5% is the lobe's arithmetic. **Not kept** (owner's rule: no measurable win, accept the cost): code reverted to HEAD, the deployed host and store back at HEAD (SaveLab census 0 compiled); D76. The patch is not kept in the tree. |
| OP9.5a (surface functions; glTF builds graphs) | Done 2026-12-15 | First of OP9.5's three sub-steps (§11.5 OP9.5 "Split", "As built, OP9.5a"). **Library:** brlib surface functions for glTF (`br_gltf_pbr_base`, `_unlit`, `_clearcoat`, `_sheen`), OpenPBR and Standard Surface, tabled by `MaterialsLibraryFunctions`; SlabCore's `br_gltf_material` over them. **Loader:** `open_pbr_surface`, `standard_surface`, `gltf_pbr` call them. **Importer:** glTF materials are `GltfMaterialArguments`, the scene cache stores them (version 5, Q2 (b)), programs come from the source (`Material::CreateFromGraphSource`); dispersion and diffuse_transmission refused (Q3 (a)). **Gate:** green bar the pre-existing path traced tiles (`baselines`, `growth-pt`, identical pre) and the kind-mix brush row at its bound; first-launch compile failures pass warm; SaveLab post as the reference, 0 compiled; cost flat. **Left:** (b) the Fresnel and Frame dispatch and iridescence/anisotropy, (c) `KHR_texture_procedurals`, fixtures and the `gltf-extensions` scenarios. |
| OP9.5b (Fresnel and Frame extensions; iridescence and anisotropy) | Done 2026-12-16 | Second of OP9.5's sub-steps (§11.5 "As built, OP9.5b"). **Extension dispatch:** a dispatch per extension interface in the generated kinds files, applied by `surfaceLighting.hlsli` in every lighting path (compiled out without a registered Fresnel or Frame kind), the CPU twin in `SlabSurfaceModel::Evaluate`, a bake fit move. **Kinds:** `THIN_FILM` (Fresnel) and `ANISOTROPY` (Frame) in the Materials module, registered by the demo. **glTF:** `KHR_materials_iridescence` and `KHR_materials_anisotropy` through `br_gltf_material` and the importer (scene cache version 6). **Gate:** green bar the pre-existing path traced tiles (`baselines`, `growth-pt`) and a first launch that compiled; SaveLab counts equal, 0 compiled, `EvaluateMaterialGroupsPass` +3.8%/+5.1%, launch spread (identical DXIL for eight census programs pre and post); cost flat, `stress` +2.1%/+2.5%. **Gate harness:** the `build` step also builds every test executable ctest runs (a stale test binary had run); `check_kind_mix`'s brush row bound 0.75 (per-pixel at OP9.8). **Rows:** W125, W128. **Left:** (c). |
| OP9.5c (`KHR_texture_procedurals`; fixtures; scenarios) | Done 2026-12-16 | Last of OP9.5's sub-steps (§11.5 "As built, OP9.5c"). **Library:** SlabCore `MaterialProcedurals` walks a `KHR_texture_procedurals` graph into a `MaterialGraph` through the node table (nodes by `nodedef` or resolved; primitive and provider nodes only; no MaterialX at run time); a glTF texture slot may be a procedural output (`kGltfMaterialVersion` 3, scene cache version 7); graph values are program structure and the proxy drops a procedural slot. **Fixtures:** `make_fixtures.py` writes `gltf_extensions/` (16 rows, a sweep each) and `procedurals.mtlx`. **Scenarios:** `gltf-extensions` and `gltf-extensions-pt` (`GltfExtensions.cs`), judged by the gate's `check_gltf_extensions` (tile measures, W131). **Gate:** ctest 182/182; demo as before plus the new scenarios; raster against path traced fails as known on anisotropy and iridescence (image-based light applied no extension) and sheen and specular (the clamped environment; both fixed in OP9.5d). SaveLab and cost skipped (no SARP-reached code, shader or fingerprinted source changed). |
| OP9.5d (image-based light) | Done 2026-12-16 | §11.5 "As built, OP9.5d". **Fixed:** the prefiltered environment cubemap was RGBA8 UNorm and clamped the specular image-based light at 1 (52% of `sky.hdr`'s energy is its sun); it is RGBA16F, its BC6H cache is passed through and renamed `_prefiltered_hdr_`, and the prefilter takes 2^24/size² samples per mip (64-65536). **Extensions in image-based light:** the image-based light bakes each typed Fresnel and Frame extension (`MaterialsLightingImageClosure`; compiled out with no registered kinds). Fixed: glTF sheen weight is its colour's max; diffuse image-based light under a cover takes its mean transmission. `GLTF_KNOWN_OFF` empty; W133 (sheen 0.10), W136 (`M_fold_argmax` 0.07). **Gate:** ctest 181/182 (D71 flake); demo scoped set passes, raster against path traced in bound for every glTF row; SaveLab census counts equal, 0 compiled, material and deferred passes within the rule; references retaken (backup `reference_backup_20261216_op95d`). Open: D83, D85, D86. |
| OP9.6a (USD, library side; the BC6H compressor, D83) | Done 2026-12-16 | First of OP9.6's two sub-steps (§11.5 OP9.6 "Split", "As built, OP9.6a"). **Carry-overs:** block compressors precompiled by the preprocess (the cubemap cache's first launch compiled them; one readback timeline per pass); D83's cause found (raster's delta sun against path tracing's disc on a roughness 0.1 coat), left open as a lighting change. **Library:** UsdPreviewSurface in brlib (`br_usd_preview_surface_base`, `_specular_base`, `_clearcoat`); SlabCore `MaterialSurfaceShaders` (the standard surface shaders' mapping, shared by the loader and networks; input tables with MaterialX's defaults); `BuildSurfaceNetwork` walks a UsdShade network of MaterialX nodes (images, a surface shader root) through the node table; geometric streams read as data, not in the working colour space. **T1:** `MaterialsMtlxLoadTests` Networks (networks against `.mtlx` documents: equal identity, values, block, bindings). **Gate:** ctest 182/182; preprocess 39 programs, 0 gaps; a launch with the prefiltered cubemap cache deleted 0 compiled, no stale handle; SaveLab census 0 compiled, counts as the reference; demo smoke (nine scenarios) passes, 0 compiled; cost, hdr-noise and the rest of the demo set skipped (no per-pixel, shader or binding change). **Left:** OP9.6b (the importer side, W93's USD half, fixtures, scenarios, the exit gate). |
| OP9.6b (USD, importer side; W93's USD half) | Done 2026-12-16 | Second of OP9.6's sub-steps (§11.5 "As built, OP9.6b"). **Importer:** `ReadMaterialNetwork` reads UsdShade networks (`mtlx` context, `ND_*` ids; UsdPreviewSurface's nodes as MaterialX implements them) and `sourceAsset` documents into `MaterialGraphSource` (kind Network or Document, the description as the row); documents load through `ORGMaterialsMtlx`; existing UsdPreviewSurface content builds through brlib's functions (which fixes its near-black specular workflow path traced). Displacement and BRNifly content keep descriptions (W138, W139). **Streams:** W93's USD half (float primvars as one-component sets; `st` reads bound as texture sets). **Cache:** `kManifestVersion` 13 stores the source; the headless extractor too. **Fixtures/scenarios:** `usd_materials/`, `usd_materials.mtlx`, `usd-materials`, `usd-materials-pt`, `check_usd_materials`. **Gate:** demo default set passes (displacement warm); SaveLab 0 compiled, objects exact; CLodCacheTool device-free. **Rows:** W138-W140; W93 updated. |
| OP9.6 (USD through the library) | Closed 2026-12-16 | OP9.6a and OP9.6b (§11.5 OP9.6's "As built" notes). Exit gate: the network's graph equals its `.mtlx` document's (T1 and both scenario modes); raster against path traced within the blend bound plus W140's measured allowances; existing USD content within the RULES; version 12 manifests rejected; `CLodCacheTool` loads no `d3d12.dll` or `dxgi.dll`. |
| OP9.7a (offline program sets: the archive, BasicRenderer's preprocess, SARP on its API) | Done 2026-12-16 | First of OP9.7's two parts (§11.5 "As built, OP9.7a"). **Gate:** pre-snapshot `--git-head` (run 20261216_045644, HEAD SARP 77a6730). Targeted builds; ctest 182/182 (run 20261216_074342; `RendererBoundaryAudit` failed once on the demo including a private header, fixed by `br::assets::ContentProgramProviderSnapshot`; new files are untracked until the commit). Demo preprocess cold 1793 s (once: every demo shader re-keyed by W147, and 1208 stale manifest lines dropped), warm 0.6-5 s; whole demo set, post (run 20261216_074342): 99 of 100 checks, **0 compiled** in every launch, `program-kinds` steps once off and passing on rerun (D89). The first two runs after the preprocess found that the resource union keys every closest hit and a seed-before-providers fault (the Reyes pass read `Terrain::Frame` undeclared), both fixed. Deploy and SARP preprocess (run 20261216_070934): 39 programs, 0 gaps, 0 compiled; archive generation 1 (56581 content graphs). SaveLab census and terrain, pre,post,post (run 20261216_071950): 0 compiled in every launch, objects 16873, census programs pre 18, post 16 and 17 (D90: which materials bind inside the window, not the program set), terrain 17/17, `EvaluateMaterialGroupsPass` +0.7% census, within spread terrain; D60 known. The gate keeps `resource_set.txt` for a pre exe (its first SaveLab pre side ran without it). Load-time lowering at SaveLab scale: about 3814 binds, 3.7-4.3 s summed converting and compiling per launch (about 1 ms a bind), pre and post equal. Stale archive: rejected and rebuilt (T, and live). Generator bump (16 to 17, reverted): the archive rejected with its reason, 64 known programs compiled again from their graphs, 0 not reproduced, 366 shaders, content caches warm; one hair resolve variant compiled at the next launch (a program registered outside the content bind records no usage). Not run: the cold SARP preprocess and cache-tree comparison (no SARP cache format or converter file changed; the archive's generation numbers differ by design between runs), cost and hdr-noise. **Remaining (OP9.7b):** the provider libraries' reader (owner decision), W146. |
| OP9.7b (provider libraries through MaterialX; the remaining exit-gate items) | Done 2026-12-16 | Second of OP9.7's parts (§11.5 "As built, OP9.7b"). **Provider libraries** (owner decision: MaterialX not required by `ORGMaterials`, one reader): libraries are read by MaterialX only, offline into `<library>.mtlx.bin` (`MaterialsProviderLibraries`) or directly with `ORGMaterialsMtlx`; the subset reader is gone; the terrain library's validate test registered, the demo deployment fixed; D92, D95 recorded. **Gate:** pre-snapshot `--git-head` (run 20261216_080957, HEAD SARP 595628b). Targeted build (run 20261216_081811); deploy, full-build, ctest 183/184 (run 20261216_081956; `BasicTelemetryTests` 0xc0000409 once, passed alone, D92; new `MaterialsProviderLibrariesCheck` and `TerrainProviderLibraryValidate` pass). Demo preprocess and SARP preprocess (run 20261216_082219): 39 programs, 0 gaps, 1843 static import requests, 0 compiled. Demo provider-library scenarios, post (run 20261216_082641: `providers`, `custom-surface`, `fold`, `record-list`, `terrain`, `terrain-examples`, `gltf-extensions`, `usd-materials`, `kind-mix`, `program-kinds`): 21 of 21 checks, **0 compiled** in every launch. SaveLab census and terrain, one post launch each (run 20261216_083118): 0 compiled, objects 16873, census programs 17 and rows 3815, terrain 16 and 3813 (within D90's range), `EvaluateMaterialGroupsPass` within 3%; D60 known. Program identity: the demo archive's 59 and SaveLab's 39 identities equal before and after (bar which material a program's source graph was taken from). `deploy_demo.ps1` (to the scratchpad): after the deployment fix it preprocessed (12 compiled, the documents the runtime's stale copy lacked) and its `providers` launch compiled 0; the gate's `demo-preprocess` on the repository's scenarios (run 20261216_083910): 15 documents, 64 programs. Cache trees: cold (run 20261216_083225, 1763 s) against warm (run 20261216_090323) on a fresh root: 88152/88139 files, the 9 content differences are the recipe packs and Object Reyes payloads a warm run rewrites, plus D95's 14 removed `clod/merged` files and one added texture header index; the archive's 39 identities equal cold, warm and deployed. Cost and hdr-noise skipped (no per-pixel change). |
| OP9.7 (offline program sets and cache formats) | Closed 2026-12-16 | OP9.7a and OP9.7b (§11.5's "As built" notes). Exit gate: cache trees cold against warm (OP9.7b); the demo set and SaveLab compile 0 after their preprocess with counts in range (OP9.7a, OP9.7b); a stale archive is rejected and rebuilt, a generator bump recompiles programs with content caches warm, load-time lowering at SaveLab scale measured (OP9.7a). W146 (accepted) and W147 (ORG work) open. |
| OP9.5 (glTF through the library) | Closed 2026-12-16 (sheen and specular fixed in OP9.5d) | OP9.5a-c (§11.5 OP9.5's "As built" notes). Exit gate: T1 passes (surface functions, the Fresnel and Frame extensions, procedurals, the `.mtlx` twin); the scenarios' weight-0 rows equal the base and the procedurals row equals its `.mtlx` twin (identity equal, surface planes identical); the existing glTF content passes against the reference; raster against path traced holds for clearcoat, emissive strength, ior, procedurals, texture transform and unlit and not for anisotropy and iridescence (image-based light applied no extension) or sheen and specular (the clamped environment), both fixed in OP9.5d. |
| OP9.8 (close-out: docs, the kind-mix brush row, deterministic archives, the full gate) | Done 2026-12-16, gate passed but for four lines explained below | §11.5 OP9.8 "As built". **Docs:** the language reference, the layered study's §7, the storage layout (unchanged: layout 8), the READMEs, `docs/scripting.md`, SARP's `docs/preprocessing.md`, §8, §9, §11.5's open-rows table and the handoff (OP11's planning next). **Gate harness:** the kind-mix brush row judged by pixel (bound 0.80; 87.1-91.2% over two launches per mode; W154). **Archives:** deterministic archive entries; two preprocesses from one state wrote byte-identical archives (demo 336817 B, SaveLab 705889 B; warm SaveLab preprocess 131-132 s). **Full gate** (pre: HEAD 50c3fe4 by `pre-snapshot --git-head`, 0 files from HEAD): deploy, build, full-build PASS; ctest 184 of 184; demo-preprocess 64 programs, 0 gaps; SARP preprocess 39 programs, 0 gaps, 0 compiled. Demo set (50 scenarios, run 20261216_092108): every launch 0 compiled; 96 of 98 checks passed, the two `kind-mix ... vs pathtraced` lines failed on the brush row's first per-pixel form (raster at 0.1, frame noise; 51-53%), which led to W154's 0.4; judged again on the kept captures with the final rule, both pass (84-91%), and the kind-mix rerun (run 20261216_095633) passed both, with D96 (the path traced `w0 vs none` tile at 0.0102 against 0.01, once). No known flake recurred (instance, program-kinds, blend w1 passed first time). SaveLab `--sides pre,post,pre,post`, every pose (run 20261216_093943): 37 checks PASS, 0 compiled in every launch; counts as ranges (D90): objects 16873 everywhere, programs 15-18, rows 3813-3817; `EvaluateMaterialGroupsPass` census pre 1.050/1.093 post 1.051/1.075 ms, terrain pre 1.255/1.238 post 1.232/1.229, terrain-rays pre 1.227/1.244 post 1.229/1.252, terrain-grass pre 1.236/1.214 post 1.222/1.222; terrain-pt `PathTracePass` pre 10.557/10.606 post 10.657/10.644 (+0.4%); terrain-rays reflections sum +0.6%; picks match; D60 reported run-wide (post 1/10, publication 9/10 against pre 7/10). Cost and hdr-noise (run 20261216_095128): coverage cases pass (class 3 over class 2 as before), hdr-noise pass (post-pre tile_max 0.72-0.93, mean 0.50-0.51%); `cost timing avboit` failed on `Shadow:RasterizeClusters1` 0.002 against 0.003 ms with identical shaders (an owner decision: the cost step now does not judge passes below 0.005 ms). **Not done:** D95 (outside materials) reported only. |
| OP9 close-out | Done 2026-12-16 | **Work (§11's OP9 row, re-scoped to the library side in §11.5), delivered:** kind and fit correctness (OP9.1: the Fuzz cover's furnace excess and the sheen's reciprocity, per-kind `ToSlab` and `Merge` checks, extension merges, one baked table set); Slab's reciprocal Kulla-Conty compensation in place of Turquin's (OP9.3b, the rest of the reciprocity error); texture handles as graph values and record lists (OP9.2, LS3); the bounded `fold` with LS4's combines (OP9.3); the terrain's `land` function and the custom-node terrain, both kept and measured (OP9.4, LS6, Q4); glTF through library functions with iridescence, anisotropy and `KHR_texture_procedurals` (OP9.5, Q3; Fresnel and Frame extensions in direct and image-based light); USD networks and `sourceAsset` documents through the library (OP9.6; W93's USD half); the program-set archive, BasicRenderer's device-free preprocess and SARP on the same API (OP9.7a; no on-demand compiles in the demo); provider libraries through MaterialX with serialized forms (OP9.7b, Q1). **Gate criteria:** (1) *Every new fixture in deferred, stochastic and the path tracer:* met for fold, record lists, kind-mix, gltf-extensions and usd-materials (their `-pt` scenarios and the raster/path traced comparisons); the stochastic mode is covered where a scenario has it (kind-mix, blend) and otherwise by the deferred path's shared programs. Raster against path traced holds within the blend bound with recorded allowances: W133 and W136 (accepted approximations), W140 (retires with D83, deferred to a lighting stage). (2) *LS6 decided by measurement:* met (land +47% at SaveLab's terrain pose, 2.1x on the demo's direct layers; both kept, Q4). (3) *Warm demo and SaveLab runs compile nothing:* met (OP9.8's full gate: every demo, SaveLab and cost launch 0 compiled after their preprocess). (4) *Cache trees verified as SARP's preprocessing doc describes:* met in OP9.7b (cold against warm, D95 outside materials), archives byte-comparable since OP9.8. **Not landed in OP9:** W67's planned energy-correct `Sink` (two attempts recorded with the row). **Open, by owner decision:** W146 (accepted), W147 (deferred, ORG), D83 and W140 (a lighting stage), the description path's specular workflow path traced (open then), W133 and W136 (accepted), W134 (deferred), D90 (counts as a range). **Open, for OP11:** graph sources' rows (done in CS1b), W138, W139 and the NIF payload's generic source. **Outside materials:** D95. **New in OP9.8:** D96, W154. **Next:** OP11 (Skyrim content), planned first with its own owner questions (handoff §8). Decals as geometry stay deferred. |
| CS1 (cleanup: public API and formats) | Done 2026-12-16 | §11.6 "As built, CS1". **Built:** `MakeCover` takes the closure; kind-aware coverage statistics; generator 18 (17 skipped: stale generator-17 files; the gate's demo-preprocess now fails on unwritten programs); the displacement bound derived from the slice per instance (the binding's and the demo's bound gone); per-call `HostNaming`; hair on the module API; `surfaceContributor.hlsli` deleted; the archive entry's link (`kProgramSetArchiveVersion` 2) and usage recorded by `ProgramRuntime::Register`; slices through calls (the loader's special case gone); the cost step's 0.005 ms floor. **Opened:** D99 (a stochastic coat-mix w05 at 0.432 once). **Left:** the displacement scale kind bit and union-independent closest hits (owner questions), classification-neutral slot names. **Gate** (pre HEAD, run 20261216_105234): full-build, ctest 184/184, deploy, demo-preprocess (0 not written), SARP preprocess (39 programs, 0 gaps); the demo set 95 of 96 with 0 compiles (`custom-surface-pt`'s GraphHost submission flake, passed on retry), after a second demo-preprocess (the first gen-18 archive had lost the scripted programs to the gen-17 archive); SaveLab census and terrain pre,post within the timing rule (+2.1%), counts in range (D90); cost coverage, avboit, stress: two single-launch cells over 3% (StochasticTrace 0.046/0.050), inside the pre launches' spread interleaved (0.045-0.050 pre against 0.049-0.051 post). No reference image changed. |
| CS1b (cleanup: material rows from programs) | Done 2026-12-16 | §11.6 "As built, CS1b". **Built:** a graph-sourced row (glTF, USD network or document) comes from SlabCore `DeriveMaterialRowTraits` and the program's coverage row: technique, alpha mode and test, sides, streaming set, record flags, micromap eligibility through `CoverageRowMicromapEligible`; `GltfRowDescription` deleted; the row carries no sheen; contributors record known usage through `ContributorOptions::usageOptions`: hair, the example contributor, terrain's RVT bake, SARP's grass; the preprocess recompiles recorded bundles of a renamed program). **Opened:** a network's or document's sides, proxy arguments and record flags still from the importer's description (done in CS3); USD displacement's fresh and cached description paths built different programs (fixed in CS2; likely D54's cause), D101 (a terrain-pt motion capture once; PT launch spread). No cache or row format changed; the import converter fingerprint moved (`Material.cpp`), so NIF payloads and USD manifests were rebuilt. **Left:** W139 and W138 (OP11). **Gate** (pre HEAD, run 20261216_133651): build, full-build, ctest 184/184; deploy, demo-preprocess (64 programs, 0 gaps, 0 not written), SARP preprocess (40 programs, 0 gaps, 0 not written); the demo set 94 of 96 with 0 compiles (run 20261216_135304): `displacement` compiled 4 on the first launch after the preprocess (the fresh and cached description paths) and `kind-mix-pt`'s w0 endpoint read 0.0102 (D96), both passed on one retry (run 20261216_141223); no reference image changed, so no row-derived state changed an image. Contributor usage recorded live (hair, example coat and plain). SaveLab post only on every pose against the reference (run 20261216_141350): the moved fingerprint makes a pre launch reject the payloads (a pre launch drew 874 rows against 3813, run 20261216_142120), so the pre side cannot be judged; captures within noise, counts in range (D90: 3813-3815 against 3814). Timing against the stage start (another session): terrain-grass Evaluate +3.4% then -0.2% on a second launch, terrain-pt PathTrace +10.7%, +10.2%, then +2.2% (D101); the micromap rule was corrected between the first and second launches (a constant mask bakes all opaque, as before CS1b). |
| CS2 (cleanup: import correctness) | Done 2026-12-16 | §11.6 "As built, CS2". **Built:** typed extensions scale the single-scattering lobe (compensation and diffuse from the baked closure; furnace abs(E-1) at anisotropy 0.9 0.286 to 0.057); per-slot `KHR_texture_transform` with the anisotropy frame rotated (glTF arguments 4, scene cache materials 8); `UsdTransform2d` acts on st without flips (the v-flip premise was wrong); UsdPreviewSurface's `sourceColorSpace` rule from the image header; `standard_surface` networks with both versions' defaults; two-channel normals reconstructed; document streams; repeated sibling names refused; description coverage rows on their texture's UV set; fresh and cached USD descriptions agree (demo-preprocess writes the scenarios' manifests); two manifest holes found on the way (manifest key spelling and the extractor's and `ToCacheDescription`'s colour space; the Reyes test switch in the manifest path; source write time, manifest 15). **Opened:** W157-W162, D109. Fixed in the stage: the compile manifest's closest-hit lines and glTF fixtures' programs; raster's image light of a thin film. **Left:** graph-derived sides, proxy arguments and record flags (CS3), archive ageing (CS-P), D109. The fixture generator authors colour textures `sRGB`; no reference image changed. **Gate** (pre HEAD, run 20261216_142532): build, full-build; ctest 182 of 184 (RendererBuildInputAudit: only the four new files untracked until committed; BasicTelemetryTests crashed under -j16 and passed alone; run 20261216_171330); deploy, demo-preprocess (17 USD files, 84 programs, 0 gaps), SARP preprocess (40 programs, 0 gaps; one "bad function call" mesh artifact failure). Demo set 94 PASS, 0 compiled (run 20261216_164532); `displacement` and `displacement-rays` failed there (the manifest without the Reyes switch, fixed) and `usd-materials` once on `network-mtlx` hdr (surfaces identical); all passed after the fix, 0 compiled (run 20261216_171059); `gltf-extensions` against path traced was off on anisotropy and iridescence and the first launches after the recompile compiled 16; after their fixes both rows pass (iridescence 0.043 against 0.067, anisotropy 0.088 against 0.114 with its 0.037 allowance) and seven demo scenarios and the cost cases compile 0 after a shader edit and a fresh preprocess (run 20261216_180705); the whole demo set then passed, 98 checks, 0 compiled (run 20261216_183619); ctest 183 of 184 (run 20261216_183356: only the four untracked files). SaveLab every pose against the reference (run 20261216_171503): captures within noise, rows 3813-3815 (D90); timing within 3% of the stage start but terrain-grass Evaluate +4.8%, +0.8% on a second launch (launch spread); terrain-pt PathTrace -0.7%. Cost (run 20261216_171807): coverage class 3 over class 2 BuildPixelList -13.7%, RasterizeClusters1 0.218 against 0.091 ms; avboit Evaluate 0.377 ms; stress Evaluate 2.601 ms, one `pathTrace.lib` compile. |
| CS-P (cheap SARP preprocesses) | Done 2026-12-16 | §11.6 "As built, CS-P". **Built:** archive ageing counts only full-content preprocesses; separate NIF and USD import fingerprints; merged regions kept when their inputs hash the same. **Opened:** W163, D111. **Measured** (SaveLab, the gate's `preprocess` step): full with nothing changed 39 s (preprocessor 94 s to 21 s, pack 11 s to 1.4 s); NIF converter change 304 s; shaders only 10 s with nothing changed, 212 and 263 s after an edit to `constants.hlsli` (150 compiled). **Checks:** a SaveLab launch after the shaders-only run compiled 0 of 208 requests, and so did a full run's 1965 (runs 20261216_193809, 20261216_194331, 20261216_194410); the shaders-only run left the archive byte-identical; refusals seen for no record, changed converter and lowering hashes, and a missing archive; a converter edit in each list moves only its fingerprint; 1498 NIFs converted by the old and new code match (D111's padding apart); demo `usd-materials`, `usd-materials-pt` and `displacement` pass with 0 compiles (run 20261216_195402). No rendering code changed, so no reference or cost check. |
| CS3a (capability gaps, first half) | Done 2026-12-16, uncommitted | §11.6 "As built, CS3". **Built:** as §11.6. Found and fixed: a vector displacement displaced along a tangent component; the shader store's index saved during a long preprocess (from the submodule update). **Opened** (the unification's, for the stage after CS3): a frame-1 fatal error in the CLod ray tracing pass, and raster steps that move objects in rendering without their sun shadows. **Checks:** build (demo and 116 test executables) and the full SARP build; ctest 193 of 195 (OpenRenderGraphExternalResourceTests, known; one BasicTelemetryTests crash under the parallel run, passed 25 times alone); demo preprocess 3310 s (every recorded bundle recompiled after the material headers changed), 0 gaps; demo scenarios displacement, displacement-rays, terrain, terrain-pt, terrain-displacement, gltf-extensions, gltf-extensions-pt, usd-materials, usd-materials-pt, program-kinds, kind-mix, kind-mix-pt, custom-surface, custom-surface-pt with 0 compiles, judged on runs without those two; cost step pass; SARP full preprocess 1279 s, SaveLab 5 poses with 0 compiles and captures within noise; timings against the 2026-12-16 start (before CS1) mixed, -3.8% to +6.5%, no A/B (a pre launch would rebuild the fingerprinted caches). `procedural_images` has no MaterialX twin step: `material.program` binds procedural textures, not files; MaterialsMtlxLoadTests ProceduralImageTwin compares the two builds instead. **Next:** CS3b (W94, W16, texture handle types, coverage's vertex streams, union-independent closest hits, slot names) |
| CS3b (defects, then coverage streams) | Done 2026-12-17, uncommitted | §11.6 "As built, CS3b". **Built:** the upscaling pass resolves its textures through its declaration (public `UpscalingTexture`; no other pass records from its objects' current resources); the gate judges record offsets at written complex pixels only (no reader decodes them at simple pixels); colour and vertex normal in the raster, software and ray coverage samples. The gate's savelab step no longer crashes after a launch timeout (exercised by a timed-out launch). **Opened:** the flaky glTF sheen check (lighting; closed in CS3c), D121 (base). **Left:** W16, which needs pipelines built in the background, and the coverage row test's hold until Ready, which no fixture shows. Both go to CS3c with texture handles (a), slot names (a) and union-independent closest hits. W94 waits for a provider. **Checks:** build (demo and 116 test executables) and the full SARP build; ctest 193 of 195 (OpenRenderGraphExternalResourceTests, failing since the unification; BasicTelemetryTests crashed under the parallel run, passed 3 of 3 alone; run 20261217_045058); demo preprocess 1406 s (3253 bundles, 0 dropped, 933 compiled, 0 failed); demo coverage-program, -sw, -rays, -avboit, coverage-mask and keys-twin pass with 0 compiles (run 20261217_043048); the new `coverage-streams` and `coverage-streams-sw` (now in the default set) have references taken in run 20261217_050016, after a check of each variant's kept region in hardware raster, the software rasterizer and path tracing (full: top right quarter; colour only: upper half; normal only: right half), and pass against them with 0 compiles (run 20261217_050143); cost pass, class 3 over class 2 RasterizeClusters1 0.217 against 0.096 ms (CS2: 0.218 against 0.091); SARP shaders-only preprocess 2279 s (1630 bundles, 1449 shaders compiled, 0 failed, 50 programs, 0 gaps); SaveLab 5 poses with 0 compiles (run 20261217_044210): terrain-grass hit an `AsyncStateGraph` artifact failure, and terrain-rays EvaluateMaterialGroupsPass +6.4% passed at +2.9% over two more launches (run 20261217_044920; that shader is unchanged by the stage). |
| CS3c (the flaky sheen check, texture handles) | Done 2026-12-17, uncommitted | §11.6 "As built, CS3c-2". **Built:** cross checks on the HDR before the upscaler (15 of 15 launches pass, the upscaled image would have failed 5 of 15); handles beyond 2D. The gate skipped terrain's pre side until the next pre snapshot (emptied in CS3d). **Checks:** build (demo and 116 test executables), ctest 283 of 283, MaterialsCodegenGpuTests with `texture_handles.mtlx` (a mutated CPU twin fails each of the three nodes), the default heap path compiled at cs_6_6, demo preprocess (0 gaps), the affected demo set. Not run: SaveLab (no SARP shader changed). |
| CS3d (pre-upscale bounds, the openpbr gold metal, slot names) | Done 2026-12-17, uncommitted | §11.6 "As built, CS3d". **Built:** slots `Materials::Slot::<plane>`; the gate's terrain pre side back; the openpbr gold metal is no material defect (W140's missing bounce); a pre-upscale pass that judges nothing fails. **Opened:** a long render-thread stall, or a busy full demo set, leaves a step's new casters unshadowed (predates CS3d; fixed in CS4); the DLSS error (fixed in CS3e; `Failed to set DLSS constants`, Streamline `eErrorInvalidParameter` at a configuration's frame index 1, intermittent since this build), W165. **Checks:** build (demo and 116 test executables) and full build, ctest 195 of 195, demo preprocess (0 gaps), two full default demo sets and the affected scenarios (see the stage report), cost, SARP shaders-only preprocess and one SaveLab launch. |
| CS3e (DLSS constants, evaluation slots, union-independent closest hits) | Done 2026-12-17, uncommitted | §11.6 "As built, CS3e". **Built:** the DLSS constants error fixed at its cause; evaluation slots; union-independent closest hits (option A). **Found:** the upscaler's ahead allocation failing (fixed in CS5). **Read, open:** new casters' missing sun shadows (fixed in CS4). **Checks:** build (all and the demo), ctest 195 of 195, demo preprocess (88 programs, 0 gaps), the full default demo set once (fails only on the missing-shadow signature, `gltf-extensions` and `usd-materials` base steps; both pass alone), 37 path traced launches of the DLSS-constants scenarios without the error (the race itself did not recur), cost twice interleaved (one 2 microsecond flag per run, on different passes each time: noise at the cost step's 0.005 ms floor), SARP full preprocess (the content fingerprint covers `ShaderArtifactCompilation.cpp`; 924 s, 0 gaps) and one SaveLab census launch (0 compiled; `EvaluateMaterialGroupsPass` +5.4% against the stage start of 2026-12-16, from another session, the unattributed drift the brief names; no interleaved pre/post possible with the fingerprint changed). |
| CS4 (missing sun shadows after a scene change, workarounds) | Done 2026-12-17 | §11.6 "As built, CS4". **Built:** moved and settled casters reported against the published instance transforms; three workarounds removed (CLod pick record host words, the codegen test's host defines, the land form's RVT bake variant left to first use). **Kept:** W118, W119. **Opened:** D128, D129. **Checks:** build (demo and 116 test executables), ctest 195 of 195, `MaterialsCodegenGpuTests` on the hardware GPU and on WARP (uncached, 86 of 86), demo preprocess (88 programs, 0 gaps), a deterministic repro of the missing shadows (run 20261217_133146), the full default demo set twice (20261217_134755: one A/A-noise miss in `custom-surface` w1 against ground, p99_abs 0.06503 against 0.065, a scenario with no moving object; 20261217_141404: 115 of 115), SARP deploy and full preprocess (20261217_143909: 48 programs, 0 gaps) and SaveLab (20261217_144154: 0 compiled in every pose; `EvaluateMaterialGroupsPass` within session drift, no interleaved pre/post). |
| CS5 (upscaler ahead allocation, capture stalls, VSM history, row cleanup) | Done 2026-12-17 | §11.6 "As built, CS5". **Built:** the upscaler's stand-in constants set on all three Streamline frame slots (every configuration allocates ahead; a failure names the options, tags and constants results); large readbacks copied on a worker and capture conversions and writes outside the job's lock; every fixed and closed D/W/C row removed from the docs, the code's citations of them restated inline or dropped. **Attempted, reverted:** D128 (a continued VSM page cache loses most of `record-list-coverage`'s card shadow), W119 (one per-layer body with scalar context: +12% census, +18% terrain, interleaved, run 20261217_155840). **Kept:** W10 (one launch of 52 with slow answers, behind a 443 ms submission). **Checks:** build (demo and 116 test executables), ctest 195 of 195 (twice: after the comment edits and on the final tree, run 20261217_172124), demo preprocess (88 programs, 0 gaps, 0 compiled after the comment edits), the full default demo set with the D128 attempt (20261217_161144 and 20261217_165939: every check but `record-list-coverage`'s shadow comparison), the final tree's VSM and readback scenarios (20261217_172124: 13 of 13, `record-list-coverage` 229 against 238, no slow answers, no ahead-allocation failure), SARP deploy, full preprocess and SaveLab (see the handoff's deployed state). |
| OP10 staging (optical features) | Planned 2026-12-17; references researched 2026-12-17 (§11.7 "References"); owner questions OP10 Q1-Q12 answered 2026-12-17, all as recommended (§13) | Ordered ahead of Skyrim content by the owner (2026-12-17). Nine stages in §11.7: OP10.1 anisotropy and thin film completed; OP10.2 Fresnel and coat corrections (F82, the coat's effect on the base); OP10.3 specular haze, glints and sheen in IBL; OP10.4 the interior contract (transmission lobe, interior extension, layout 9, the path tracer through surfaces; identical-image A/B); OP10.5 thin-walled, diffuse transmission, thin scattering medium; OP10.6 subsurface parameters, local fallback and the path-traced random-walk reference; OP10.7 subsurface on hardware ray tracing (Zhang and d'Eon 2025); OP10.8 screen-space subsurface without it; OP10.9 specular transmission, volume, dispersion and the close-out. The survey found §11's claim that optical extensions need no storage or compiler work wrong for transmission, thin-walled translucency and subsurface (§11.7). Opened D131 (USD description path drops optical inputs silently). |
| OP10.1 (anisotropy and thin film completed) | Done 2026-12-17, uncommitted | §11.7 "As built, OP10.1". **Built:** anisotropic VNDF sampling by bounded spherical caps mixed with the baked isotropic lobe; Cocco 2024 anisotropic image-based light and guide; the thin film filtered over the lobe (`ImageFactor`); OpenPBR and standard_surface anisotropy and thin film; `THIN_FILM`, `ANISOTROPY` built in; D131's report bit. **Retired:** W128, W134, W157's sampling part, D131. **Opened:** W166, W167, W171, D132. **Retakes:** the demo's 14 path traced references (sampler noise, unbiased); SaveLab's `terrain-pt` awaits the owner. |
| OP10.2 (Fresnel and coat corrections) | Done 2026-12-17, uncommitted | §11.7 "As built, OP10.2". **Built:** kind `F82` (OpenPBR/Hoffman, `color82`, `exponent`) with the GGX table's third channel for image-based light; OpenPBR's metal `specular_color` as an F82 edge tint; OpenPBR coat F0 and roughening; standard_surface `coat_affect_*`; the demo's `optical` USD row. **Opened:** W168, W169, W170. D131's lowering is OP10.9's (the description path's dropped inputs, not this stage's importer code). |
| OP10.3 (haze; glints and sheen in IBL) | Done 2026-12-18, uncommitted | §11.7 "As built, OP10.3". **Built:** W171's cause (the four taps; `IBL_ANISOTROPIC_REFERENCE`), `br_haze` and `br_haze_gloss`, glint image-based light (Q12 (b), off by default for its cost), the `haze-mtlx` and `glint-ibl` checks, the optical cost cases. **D133 fixed:** one-closure complex pixels get their own pixel list and a permutation sized for one closure (deferred variant 7): anisotropy and F82 2.0x cheaper in deferred_vsm, 2.9-3.3x in stochastic on a full-screen card; Q5's budget still missed there (W176); Q3 (b) estimated at about half of (a)'s cost, (a) kept. **Not adopted:** single-lookup sheen (W133). **Corrected:** the glint image term does not move `fold`'s `M_fold_argmax` (0.0523-0.0525 on and off); `haze-mtlx`'s allowance is 0.12 under the gate's final logic (W174). **Gate:** demo (22 scenarios, `baselines` exact), optical cost, full build, ctest 195/195, deploy, full preprocess, SaveLab pre/post (runs 20261218_002536, 015513, 021057, 004611, 022338): all pass but `terrain-pt`'s capture (OP10.1's sampler noise, the owner's retake decision) and `terrain`'s layers step (D134, on the pre side too). Rows: W172-W176 and D134 opened, D133 fixed, D132 closed (growth-pt judged by tile_share); W136, W133, W171, W174, W175 updated. **Owner, 2026-12-18:** the raster against path traced gap on rough and hazy lobes (W174, run 20261217_232835 `haze-mtlx`) is deferred to the later lighting stage, with D83 and W140. |
| OP10.4 (the interior contract) | Done 2026-12-18, uncommitted; D136 open | §11.7 "As built, OP10.4". **Built:** the closure contract's transmission lobe (compiled only with a transmitting kind; none ships), the Interior interface and built-in `INTERIOR` extension (16 B, W177), header bit 24 and storage layout 9 (generator version 19), the fit's interior rules, the path tracer's continuation through surfaces (compiled out until a kind transmits). **A/B:** every judged demo image identical or within its noise (run 20261218_052833; the whole set in 20261218_050213), SaveLab census matched pre, ctest 52/52; `terrain`'s layers step is D134's (byte-identical pre and post). **Cost:** shading, evaluation and registers unchanged; the path tracer 2-4% slower on unused content, cause not found (D136). **Rows:** W177-W183 opened (OP10.4), D136 opened, D134 updated. Gate: `scripts/gates/op10_4.json`; the optical cost cases now run on both sides and are judged. |
| OP10.5 (thin-walled and diffuse transmission) | Done 2026-12-18; D139, D140, D141 open (D143 and D144 fixed after it, D145 opened) | §11.7 "As built, OP10.5". **Built:** the Slab kind's diffuse transmission lobe and the built-in `DIFFUSE_TRANSMISSION` Interior extension (id 30; no layout change), lit from behind in deferred, stochastic, image-based light and the path tracer (`PATH_TRACE_INTERIOR_THIN`, payload 108 bytes); KHR_materials_diffuse_transmission, OpenPBR thin-walled subsurface and standard_surface `thin_walled`; the thin medium's offline half (Kubelka-Munk, slab walk, 16^4 table, 256 KiB, CPU lookup 41 ns; the cover kind is D139); the `translucency` scenario and check. **Fixed:** D142 (a retire drain every frame kept scripts from settling). **A/B:** leaf and lampshade within 0.008 of path traced in deferred_vsm, stochastic and RT shadows; D144's glTF row outside its bound (since recorded, not judged: W203). **Cost:** content without transmission within 3% in raster; a full-screen translucent card +2.9 ms deferred, +1.1 ms stochastic (Q5 missed); registers unchanged. **Rows:** D139-D144, W188-W200. Gate: `scripts/gates/op10_5.json`. |
| OP10.6 (subsurface: parameters, local fallback, path-traced reference) | Built 2026-12-18; D146 fixed; D147-D151 opened; **the full gate fails on D150** (contributor-coat loses the device) | §11.7 "As built, OP10.6". **Built:** the built-in `SUBSURFACE` Interior extension (id 31; OpenPBR §3.1.2 conversion on the CPU and GPU, bit for bit; storage layout 10, header bit 25); OpenPBR and standard_surface volumetric subsurface and glTF `BR_materials_subsurface` (scene cache material version 11); the local fallback in the lowering (base colour A, every raster consumer); the path tracer's random walk (HG phase, channel CDF, diffuse exit; payload 124 bytes; `BR_PT_SUBSURFACE_FALLBACK`); `SlabSubsurfaceTests` (Monte Carlo slab, Burley, Kulla-Conty recorded); the `subsurface` scenario and check. **Fixed:** D146 (the demo's partial preprocess behind `ShaderArtifactCompilation.h`; the boundary audit passes, no exception). **A/B:** walk against fallback on the thick slab 0.988; raster fallback within 0.003 of path traced; raster subsurface within 0.0025 of its twin. **Cost:** content without subsurface within 3% in raster, deferred registers 252.0 to 252.3; path tracer 14-16% slower (D147, not judged); a full-screen subsurface card +1.69 ms deferred, +0.98 stochastic (general class, D149). **Full gate** (run 20261218_223901; its pre side was not HEAD): post demo, SaveLab and cost pass but for D150, D151, terrain's layers steps (D134) and SaveLab terrain-pt (awaits the owner). **Rows:** D147-D151, W204-W209. Gate: `scripts/gates/op10_6.json`. |
| OP10.7 (subsurface on hardware ray tracing) | Built 2026-12-19; D150, D152 and D154 fixed; D153 and D155-D159 open | §11.7 "As built, OP10.7". **Built:** the multiple-scattering-only Burley profile fitted to the walk (g included), `slabSubsurfaceHybrid.hlsli`, the path tracer's hybrid (the walk behind `BR_PT_SUBSURFACE_WALK=1`), raster's ray traced subsurface pass in deferred and stochastic (ReSTIR on the refraction direction, albedo demodulation, a 5x5 bilateral filter and bilinear temporal accumulation, over the classification's complex pixel lists). **Gate:** `op10_7.json` run 20261219_035910: raster and path-traced hybrids against the walk per fixture, the scale sweep, the turning fixtures, 0 compiles; cost recorded against Q5 (D157, over budget) and the 3% rule (raster unchanged; the path tracer's D156). SaveLab skipped (D155 at OP10.9's close-out). |
| OP10.8 (subsurface without hardware ray tracing) | Built 2026-12-19; D149 fixed (layout 11); D159 recurs (open) | §11.7 "As built, OP10.8". **Built:** storage layout 11 (simple subsurface pixels), the classification's subsurface pixel list, the screen-space pass (split in deferred, Burley disc importance-sampled by OP10.7's profile, depth-aware, 4-64 adaptive taps, temporal accumulation, VSM sun transmission), chosen where the ray traced pass is not built; `BR_DISABLE_CLOD_RAY_TRACING=1`. **Gate:** `scripts/gates/op10_8.json`, run 20261219_053026: walk slab 1.009 / sphere 0.884, sweep 0.76-0.97, motion excess <= 0.009, no-RT launch equal with 0 compiles; fails only on D159 (subsurface stochastic empty step), RendererBuildInputAudit (the new pass header untracked) and PathTrace (D156). **Cost:** pass 1.55 ms + split 1.22 / 0.35 ms on the full-screen card. W222-W226. |
| OP10.9 (specular transmission, volume and dispersion) | Done 2026-12-19; closed by the OP10 close-out (next row) | §11.7 "As built, OP10.9". **Built:** D159 fixed; the preprocess re-targets recorded lines with an older coverage dispatch; SlabCore `SlabDielectric` and its per-side E(mu, alpha, eta) tables (the fifth closure table); `SPECULAR_TRANSMISSION` (id 17); path traced refraction, Beer-Lambert volumes, hero-wavelength dispersion; glTF transmission, volume, dispersion and OpenPBR/standard_surface `transmission_*` mappings (scene cache material version 12); gate profile `op10_9`, scenario `transmission`; raster's half (D160): forward routing, straight-through, screen-space refraction from the transmission background pyramid, Beer-Lambert, three-tap dispersion. **Not built:** inline-ray hits straight through (D168). **Follow-up:** D161 fixed; D141 fixed (raster: the demo adds CLod's transparent geometry on demand; path tracer: D164 fixed, blended content in the BVH through ClusterLOD's BVH-only workloads); D165 fixed; W238 opened; runs 20261219_084433, 20261219_150016, 20261219_144801, 20261219_145346. **Opened:** W227-W243, D160-D168 (D160, D164, D165 fixed; W237 closed). **Close-out:** full gate, reference retakes (baselines' path traced `sky_sun` shows the sheets since D164), the OP10 close-out row. |
| OP10 close-out | Done 2026-12-19 | **Work (§11's OP10 row, §11.7's nine stages), delivered:** anisotropy and the thin film completed (VNDF sampling, Cocco 2024's image-based light, OpenPBR and standard_surface inputs; OP10.1); F82 and the coat's effect on the base (OP10.2); haze as `br_haze`, glint image-based light (off by default for its cost) and D133's one-closure pixel list (OP10.3); the interior contract (transmission lobe, `INTERIOR`, layout 9; OP10.4); thin-walled and diffuse transmission and the thin medium's offline half (OP10.5); volumetric subsurface with the local fallback and the path tracer's walk (OP10.6), the hybrid on hardware ray tracing (OP10.7) and the screen-space pass without it (OP10.8; layout 11); specular transmission with Beer-Lambert volumes and hero-wavelength dispersion in the path tracer, and raster's forward refraction from the transmission background pyramid (OP10.9, D160, D164). **Gate criteria (§11.7's stage table):** each stage's fixtures judged raster against the path tracer with recorded allowances (`translucency`, `subsurface*`, `transmission`, `gltf-extensions`' optical rows, `blend-draws`); costs recorded against Q5 (D157, D163, W176 over it: Q5 is measure, not block); not met: the thin medium's GPU side (D139) and inline-ray straight-through (D168), both owner decisions (Handoff §6.1). **Full gate** (`--profile full`, run 20261219_153514; pre bundle HEAD da434fe retaken with `--git-head`, run 20261219_151304): full preprocess 46 programs 0 gaps; demo preprocess 0 gaps; ctest 198 of 198; SaveLab `terrain`, `terrain-pt` (against the retaken reference), `terrain-rays` pass (WARNs are D90's load-order counts); census and `terrain-grass` passed on rerun (runs 20261219_162814, 20261219_162634) after two findings below; hdr-noise passes; cost: two small passes over the 3% rule in `coverage` (stochastic `RasterizeClusters1` 0.102-0.105 against 0.097-0.099 ms, `MaterialOverlayComposeForm` 0.021 against 0.020 ms): pre and post are the same commit, so launch spread; the first pre launch of `coverage` hit the 60 s limit and was not timed. **Fixed at the close-out:** D169, SARP grass's canonical surface resolve did not declare `Materials::Slab::DielectricAlbedo` (OP10.9's fifth closure table), so every `terrain-grass` launch failed to record its graph (`GrassRenderExtension.cpp`). **Failures left, each an open row:** demo `terrain`, `terrain-rays`, `terrain-displacement` (D134) and `displacement`, `displacement-rays` (D151): deterministic, cause unknown, owner's call; `blend` steps (D172); the census pose's first launch compiling four pass pipelines (D170) and `contributor-coat`'s first launch two (D171), each once. **References retaken** (backup `build/materials_gate/reference_backup_20261219_op10`): SaveLab `terrain-pt` (D155, owner-approved; the path tracer's sampling changed since OP10.4: per-pixel 10% mean difference, mean ratio 1.000; run 20261219_153329); demo `baselines` (`sky_sun`: the sheets drawn in raster since D141's raster half and opaque in the path tracer since D164, D166) and `coverage-program-avboit` (stochastic: the blended card's solid ray traced shadow since D164, D166), both from the full gate's captures (run 20261219_162946). `transmission_sphere` is in no reference (the `gltfext` layout is no gate scenario; `gltf-extensions` is judged raster against the path tracer). **D163:** measured on a glTF transmission card (cost cases `optical-transmission-gltf` and `-opaque`): the forward shade 3.34 ms deferred_vsm, 2.60 ms stochastic on a full-view card, about 1.0 ms of it the refraction; recorded. **Rows:** removed as fixed or closed D46, D135, D137, D141, D142, D155, D159, D160, D161, D164, D165, W19, W32, W192 (superseded by W228), W237; W179, W180, W205 and W235 re-stated; opened D170-D172. The classification of every open row is in the Handoff's §6.1 and this section's "what is left" list (§11.7). |
| OP11 staging (Skyrim content) | Planned 2026-12-20 (§11.8); OP11 Q1-Q12 decided provisionally as recommended, owner away (§13) | Renumbered from OP10 on 2026-12-17. Seven stages: OP11.1 the census, OP11.2 the source switch (identical images), OP11.3 protocol materials, OP11.4 and OP11.5 the Skyrim functions, OP11.6 costs (conditional), OP11.7 the close-out. |
| OP11.1 (census) | Done 2026-12-20 | §11.8 "As built, OP11.1". Offline, from the NIFs a SaveLab r20 launch loaded (1,852 models, 5,213 shapes). DEFAULT is 98.8% of placed shapes, then ENVMAP, GLOWMAP and MULTILAYERPARALLAX at 0.2% each. SaveLab has no parallax-type, CS PBR or actor content. Soft lighting covers 35% of placed shapes, and 81% of alpha-tested placements carry vertex alpha. Grouping amended, provisionally: `skyrim_envmap` to OP11.4, `skyrim_pbr` to OP11.5. |
| OP11.2 (the source switch) | Done 2026-12-20 (OP11.2a, OP11.2b) | §11.8 "As built, OP11.2". SaveLab's static materials, payload NIF shapes and BRNifly USD prims are Skyrim graph sources whose program equals the description's; payload 57, manifest 17, D111 and W139 closed. Provisional: row stays the description (W266), technique stays the description's (W267), schema stays 23. Gate `op11_2b` as an A/B of one build (`BR_TEST_SKYRIM_SOURCE_OFF`): counts, program identities and picks identical, captures within launch noise. Opened D181 (counts moved from the old reference with the payload generation), W264-W269. |
| OP11.3 (protocol materials) | OP11.3a and OP11.3b done 2026-12-20 | §11.8 "As built, OP11.3". Schema 24 (`MaterialShaderSource`, v23 adapter), the plugin gathers the shader part and family flags, protocol materials are Skyrim sources with shader inputs (W270, W271). OP11.3b: D182 decided provisionally, (b) adapted for legacy (a member not archived binds its largest coverage-preserving family superset, `content-maximal`; 78 programs in SARP's preprocess by default, over budget: D184), (c) for CS PBR (W274); D183 fixed (W273); 0-compile fixture `SARP_TEST_PROTOCOL_FIXTURE` and gate pose `protocol-fixture` (W272). Gate `op11_3b`: runs 20261220_074150 (ctest 71/71, preprocess), 20261220_080528 and 20261220_081757 (fixture post 0 compiled; pre cannot settle, W275). |
| OP11.4 (Skyrim inputs, first functions) | Done 2026-12-20 (OP11.4a, OP11.4b) | §11.8 "As built, OP11.4". `skyrim_base` reads the shader part (roughness, F0, emission, sides); default, parallax, glow and envmap built as `br_openpbr_surface` mappings (W276); the normal-alpha specular mask; Q8 off by default; decal flags as row traits; `MaterialDescription::skyrimShader` and `skyrimTextures`, SARP schema 25; D185-D188 fixed, W280 closed; demo `skyrim-library` rows `masks` and `soft`; SaveLab references retaken twice. Gates `op11_4a` (run 20261220_092750: 26/26) and `op11_4b` (run 20261220_104849; SaveLab 20261220_110558: 11/11). Open: W277, W278, W281-W285, D189, D190. |
| OP11.5 (the other functions) | Done 2026-12-20 (OP11.5a, OP11.5b) | §11.8 "As built, OP11.5". `skyrim_multilayer_parallax`, `skyrim_snow`, `skyrim_skin`, `skyrim_hair`, `skyrim_eye` (OP11.5a; slots 6 and 7, payload 59, schema 26) and `skyrim_pbr` from the raw CS PBR record (OP11.5b; payload 60, manifest 20, schema 27; structure `Exact`). The protocol closed set compiled per function (W274 retired, D184 closed); D192 fixed; D193 decided by the owner (a), after (b) was tested (runtime gates, generator 20: shading recovered, evaluation +60% and path tracing 3.5x not); the 384 were opt-in (W296) until CT8 made them the default. Gates `op11_5a` (SaveLab 20261220_114642: 10/10) and `op11_5b` (demo 20261220_145438: 12/12). Open: D194, D195, W286-W296. |
| OP11.6 (costs) | Not needed, 2026-12-20 | §11.8 "As built, OP11.6". Every stage within the 3% rule on SaveLab; D175's case count did not grow (no coverage dispatch cases), so (c) stands; what failed the rule (Q8, `skyrim_pbr` Full) is off by default. |
| OP11.7 (close-out) | Done 2026-12-20 | §11.8 "As built, OP11.7". Full gate run 20261220_185955: build, ctest 200/200, warm preprocess 0 compiled (0 description fallbacks over 110008 Skyrim sources), SaveLab four poses 0 compiled with identical counts and picks; the gate's A/B timings, terrain-grass, cost and hdr-noise not judged (pre and post identical, owner). Demo failures: D174 (known), D196 (stale demo archive after generator 20: `dynamic`, `instance`, `fold-pt` pass once rebuilt), D197 (terrain and displacement drift since the 03:39 retake), D198 (`contributor-coat` removes the device). W208 retired; W297 (cache-tree compare not rerun). |
| OP11 close-out | Done 2026-12-20 | **Work (§11's OP11 row, §11.8's seven stages), delivered:** the Skyrim library (`Plugins/Materials/libraries/skyrim/`, `ORGMaterialsSkyrim`) with ten functions as `br_openpbr_surface` mappings (W276): default, parallax, glow, envmap, multilayer parallax, snow, skin, hair, eye and CS PBR; SARP's statics, NIF payloads and BRNifly USD prims as Skyrim graph sources (NIF payload 60, USD manifest 20, SARP static schema 27); protocol materials through the library with a closed set compiled per function (scene protocol 24); grass keeps its one-slab program (OP8 Q1 closed: content wants none). **Gate:** OP11.7's run 20261220_185955. **Not met or deferred:** the cache-tree compare at payload 60 (W297); demo regressions D196-D198 found at the close-out (first broad demo run since the 03:39 retake); a game-connected check of actor content. **Provisional:** almost every OP11 choice (owner away); the list is in the handoff's §0.0. **Decided by the owner:** D193 (a). The materials module is now the ORG-Materials submodule (same path). |

Open issues (not blocking a gate):

- **Demo graph builds fail on alias placement with terrain RVT** (seen 2026-12-10, OP5 stage 3f; fixed 2026-12-10,
  stage DT). A staged build's frame placement packed resources over legacy-interop textures the running graphs still
  held. ORG `Keeping` now holds those pins' bytes. Materials_Cutover.md §5 "Stage DT".
- **Host geometry variants are built on demand** (OP5 stage 3f; owner ruling 2026-12-10).
  They must compile when the material binds, and the preprocess must warm them. Scheduled for stage 5.
