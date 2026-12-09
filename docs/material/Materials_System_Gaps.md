# The material system: what it lacks for arbitrary materials

Written 2026-12-08. This is an inventory, not a design. It records what the current system can and cannot express. It names
which decisions in the [module extraction plan](Materials_Module_Plan.md) and the [reuse plan](Materials_Reuse_Plan.md)
followed the current limits instead of exposing them, and the decisions of the [slab plan](Slab_Implementation_Plan.md) they
rest on. It also lists the assumptions to revisit for a system that can express arbitrary materials. That means graphs of
any structure, compiled by a real graph compiler, and inputs that are not material constants: values a shader computes or a
host supplies at run time (vertex colours, terrain and RVT samples, instance data, and so on).

The reuse plan is paused (its §5). Nothing in it should resume until this inventory has been discussed.

## 1. What actually happens today

The slab plan's target data flow (§4.1) was: graph → compiler → program + instance → binning by program → GPU evaluation of
the value graph → slabs → composition → closures → storage → closure lighting. The render path does something narrower:

```text
MaterialDescription (OpenPBR-shaped, plus Skyrim/glTF extras)
   │
   ├─► MaterialDescriptionLowering ─► SlabGraph ─► AnalyzeProgram ─► template id, topology hash, registered kind
   │                                       └─────► CompileSurface (tiers, fits): diagnostics report only
   │
   └─► Material.cpp / MaterialManager ─► MaterialInfo + OpenPBRMaterialInfo + MaterialEvalInfo rows (fixed fields)
                                                │
 GPU evaluation (bins = BasicRenderer MaterialCompileFlags slots, PSO_* defines)
   materialInputs.hlsli reads the fixed rows ─► MaterialInputs (fixed struct: albedo, metallic, roughness, coat, fuzz, ...)
   materialSurfaceWrite.hlsli ─► closure 0 (V1) + coat cover (payloads) + fuzz plane + glint plane + one kind record
                                                │
 Lighting: slabLighting.hlsli rebuilds a fixed shape (base, optional coat, optional fuzz) ─► closure API
 Forward / RT / path tracer: BuildSlabMaterialSurface from MaterialInputs (same fixed shape)
```

So on the render path, the slab graph is only used to classify a material: it picks the header's template and a
registered kind. The values the GPU evaluates never come from the graph. Concretely:

| Capability | In SlabCore (CPU) | On the render path |
|---|---|---|
| Value expressions (constants, texture samples, 10 ops) | Yes (`SlabGraph.h` `ValueOp`) | No. Values come from fixed OpenPBR row fields. |
| `Mix`, `Weight`, `Layer` composition | Yes (`SlabCompose.h`, CPU reference) | No general composition. `materialSurfaceWrite.hlsli` assumes "a Layer program's tops are the coat and the fuzz layer". |
| GPU composer (`slabCompose.hlsli`, `slabTemplates.hlsli`) | Tested against the CPU reference on WARP (`SlabComposeGpuTests`) | Not included by any rendering shader. |
| Compiler: optimisation, tiers, layer fit (`CompileSurface`) | Yes | Called only by `RendererDiagnostics.cpp` (the `slab.report` command). |
| Templates | 7 shapes (`ProgramTemplate`) | 4 render: `Single`, `SingleCoverage`, `Layer`, `Layer2`. `Mix2` and `LayerMix2` fall back to `Single` (`MaterialPrograms.cpp`, `ProgramCategory::FallbackSingle`). |
| Program instance (`SlabInstance`: constants and bindings in the program's layout) | Planned in slab plan §4.2 | Never built (Phase 1 status: "not added: nothing needs it yet"). |
| Coverage as a compiled visibility slice | `visibilityCoverage` value, at most one texture sample | Alpha test reads BasicRenderer's opacity texture and `alphaCutoff` (`clodHostRasterMaterial.hlsli`, `clodRayTracingAlpha.hlsli`). |

The phase gates still passed honestly. They measured content lowered from `MaterialDescription`, whose shapes are exactly the
ones the fixed path handles: a base, an optional coat, an optional fuzz, glints and one kind. Nothing exercised a graph that
`MaterialDescription` cannot produce.

## 2. Weaknesses by layer

### 2.1 The language (SlabGraph)

- **Value inputs are constants and 2D texture samples only.** There is no node for anything a shader computes or a host
  provides:
  - geometry attributes: vertex colour, position, normals and tangents as values, UVs as values, curvature;
  - instance or object data;
  - time, view and screen terms;
  - terrain layer weights and RVT samples;
  - procedural noise;
  - other modules' outputs (wind, hair, decals).
- **Vertex colour is hard-wired.** It is a base-colour multiplier inside `materialInputs.hlsli` (`vertexColorMultiplier`),
  not an input a graph can route.
- **The value operators are minimal**: `Constant`, `Texture`, `Multiply`, `Add`, `Lerp`, `OneMinus`, `Clamp01`, `Divide`,
  `Sqrt`, `Pow`. Missing:
  - dot, cross, normalize, length, min, max, abs;
  - remap and smoothstep;
  - comparisons and select;
  - component construction and splitting beyond texture channels;
  - colour-space conversion as a node;
  - matrix and space transforms;
  - user functions and subgraphs.
- **Texture addressing is a node attribute, not a value.** A sample has a UV set index and a `KHR_texture_transform`. There
  are no computed UVs (parallax, flow, distortion), no triplanar or object-space addressing as nodes (both exist only as
  material flags in the fixed path), no LOD or bias control, no 3D, cube or array textures, and no texture arrays indexed by
  a value (terrain layers).
- **Normals are not values.** Each slab has one `NormalInput`: a map, a space and a scale. Blending normals, detail normals,
  bent normals and normals from height or computed values cannot be expressed.
- **The slab parameter set is fixed and partial**: diffuse albedo, F0, F90, roughness, EON sigma, emission, medium
  transmittance and distance. Lowering reports what it drops (`MaterialDescriptionLowering.cpp`): subsurface,
  transmission, thin film and specular and coat anisotropy. Displacement and height are not graph outputs. Height and
  parallax exist only in the fixed path. Displacement is read by CLod's host from BasicRenderer's rows.
- **Surface operators are four**: `Slab`, `Mix`, `Weight`, `Layer`. That is enough for Substrate-like layering. It is not
  a general closure graph (MaterialX/MDL `add`, `multiply`, conditional closures), which slab plan §1 put out of scope.

### 2.2 The compiler

- **No GPU program comes out of the compiler.** Slab plan D4 chose fixed templates first, with generated per-topology HLSL
  only if templates proved insufficient. The render path then did not wire the templates either. The compiler's output
  (tiers, merges, fits, losses) is a report.
- **The bounds are fixed:** 64 expanded surface nodes, closure tiers of 1, 2 and 4, at most one texture sample in the
  coverage slice, and a DAG expanded into a tree (a shared node becomes one instance per path).
- **Program identity exists but nothing is keyed on it.** `TopologyHash` names a program. Shader specialisation and
  binning are keyed instead on BasicRenderer's `MaterialCompileFlags` (which fixed fields are textured, normal-map flags,
  parallax, triplanar) plus the template define.
- **No input layout is derived from a program.** The compiler does not assign constant slots or binding roles, so there is
  nothing a generic instance row could be packed from.

### 2.3 GPU evaluation

- **`MaterialInputs` is the real material model.** Every evaluator fills the same fixed struct: deferred evaluation,
  forward, RT hits, the path tracer and terrain region evaluation. It has OpenPBR's fields, debug fields (`selectedMaterialMip*`,
  `parallaxApplied`) and about twenty `terrainRvt*` debug fields.
- **Evaluation is keyed per feature flag, not per program.** Shaders are specialised on the `PSO_*` defines. The path tracer
  sets all of them and branches on runtime flags (`pathTracingHit.hlsli`, `MATERIAL_TRIPLANAR_SAMPLES`).
- **Geometry is resolved by the host and evaluated in the same call** (`MaterialsHostResolvePixel`, extraction stage 8,
  deviation 3), because the material's compile flags steer the geometry fetch. A material cannot declare which geometry
  attributes it needs; the host's fixed fetch decides.
- **Terrain is a parallel path.** A `MATERIAL_TERRAIN` material is evaluated by the fixed path and then overwritten by the
  terrain module's surface (`terrainMaterial.hlsli`: `TerrainSurfaceFromMaterialInputs`, `TerrainSurfaceToMaterialInputs`).
  Terrain region evaluation is a separate pass and shader (`VisUtilEvaluateTerrainRegion.hlsl`). Terrain layers and RVT
  samples are not graph inputs.

### 2.4 Parameters and instance data

- **The rows are BasicRenderer's fixed schema**: `MaterialInfo` (8 fixed texture slots with samplers, scalar factors),
  `OpenPBRMaterialInfo` (the OpenPBR parameter list) and `MaterialEvalInfo` (UV sets and transforms), all in
  `structs.hlsli`. The module's own row, `SlabMaterialInfo`, holds only program id, template, tier, closure count, topology
  hash, binding span and kind record.
- **Binding spans are the one general mechanism, and they are half used.** Roles 0–5 are the OpenPBR coat and fuzz
  textures. Roles 8 and up are published and streamed but read by no shader (`MaterialBindingSpans.h`: "sampled once slab
  programs read them").
- **No per-material constant block** of a size and layout the program chooses.
- **Registered kinds** carry one constant 16-byte record. They have no texture inputs and no per-pixel values.

### 2.5 Storage (the deferred surface)

- **The per-pixel shape is fixed:**
  - closure 0 is projected into the V1 targets;
  - one cover (the coat) goes in the two payloads, and its normal and roughness take over `NormalRoughness` (layout 2);
  - the fuzz has its own plane (`br.surface.slab-fuzz`), as does the glint context (`br.surface.slab-glint`);
  - one registered closure kind's record goes in the extension plane (`materials.surface.slab-ext`);
  - the 4-byte header has fixed bit fields (template, tier, closure count, coloured transmission, fuzz, glint, extension
    kind).
- **The general storage the compiler budgets for was not built.** The compiler counts "16 bytes per closure beyond the
  first" (`kSlabExtraClosureBytes`), but storage has no general closure list. Each feature got its own plane, and a `Mix`
  of two slabs has nowhere to go.
- **One extension kind per pixel, and only on closure 0.** Registered cover and variant kinds register and dispatch but
  cannot be stored (extraction stage 11, deviations).
- **The storage budget is a real constraint.** Deferred shading is already DRAM-bound at about 64 bytes per pixel (slab
  plan §1). Any general encoding has to keep the common simple pixel at today's cost; the current fixed shape achieves that
  by never storing anything the fixed path does not need.

### 2.6 Consumers (lighting and visibility)

- **Decode mirrors the fixed encode.** `LoadSlabLightingSurface`, `BuildSlabLightingSurface` and `BuildSlabMaterialSurface`
  (BasicRenderer's `slabLighting.hlsli`) rebuild base, optional coat and optional fuzz from `FragmentInfo` or
  `MaterialInputs`. The closure API (`slabSurface.hlsli`) can light more general surfaces than anything produces.
- **Transparency ignores transmission.** Forward/AVBOIT surfaces have opacity and a grey tint with T = 0
  (`clodHostShade.hlsli`: "lowering ignores transmission"). The slab medium (`mediumTransmittance`, `mediumDistance`) is not
  on the transparent path.
- **Alpha test, any-hit and displacement read BasicRenderer's rows**, not graph outputs. A graph's coverage or height cannot
  steer CLod raster, ray tracing or Reyes.
- **The path tracer evaluates the same fixed `MaterialInputs`**, so it cannot serve as a reference for graphs the fixed path
  cannot express. Only the CPU f64 reference can.

### 2.7 Extension points

- **Kinds** replace closure 0 with a constant record (above).
- **Contributors** (grass, hair) write one slab through `ContributorSurfaceInputs`: normal, diffuse albedo, opacity, F0,
  roughness, AO and emissive. They cannot write a coat, a fuzz or a kind. `RegisterSurfaceContributor` (slab plan D10) was
  deferred twice (extraction stages 4 and 11) and does not exist. The domain path is a pixel flag with no registered
  evaluator.
- **No host input nodes, no custom nodes, no subgraph library.** A host cannot add a value source; a client cannot add an
  operator.

### 2.8 The module boundary

These are the reuse findings (reuse plan §1, G1–G7), restated as consequences of the above:
- the module's shaders depend on BasicRenderer's row types, flags and compile defines (G1);
- decode lives in the host (G2);
- binding is done through HLSL switches (G3);
- integration is wired by hand (G4);
- host fields sit in module types (G5);
- the CLod glue is BasicRenderer's (G6);
- nothing proves reuse (G7).

G1, G2 and G5 are symptoms of §2.3 and §2.4. The module owns a fixed material model, not a language.

## 3. What the plans got wrong

### 3.1 Underlying slab plan decisions

The two later plans inherited these. Each was reasonable on its own; together they left the language unused at run time.

| Decision | What it caused |
|---|---|
| D3: extend `PerMaterialOpenPBRCB` for slab parameters "before Phase 3" | The temporary storage became permanent. No program-shaped instance row was ever needed, so none was built (`SlabInstance`). |
| D4: fixed templates, generated HLSL "only if templates prove insufficient" | Templates were never insufficient, because the render path never consumed graphs. The test that would have shown it (a graph outside the `MaterialDescription` shapes) was never part of a gate. |
| §1 out of scope: arbitrary MaterialX/MDL closure graphs | Correct for that plan's goal (M1–M4). It is the goal now. |
| Gates on lowered content | Every gate checked what `MaterialDescription` produces, so a fixed path passed them all. |
| D10 contributor registration | Deferred until "something consumes it", and nothing did, because contributors write one fixed slab. |

### 3.2 The module extraction plan

| Decision or stage | Problem |
|---|---|
| MM9: the module's C++ speaks `slab::SlabGraph`, never `MaterialDescription` | Right in principle, but nominal: the GPU half consumes fixed rows, so the module's real input was still BasicRenderer's row layout. |
| MM2: "the module owns the row contents and layouts" | In practice only `SlabMaterialInfo`. The rows evaluation reads stayed BasicRenderer's, injected through `MaterialsHost/materials_inputs.hlsli`. |
| Stage 7: moved `utilities.hlsli`'s material code into the module unchanged | Turned the fixed OpenPBR evaluation (`materialInputs.hlsli`, 3,189 lines) into the module's core, with BasicRenderer's types as a host dependency. |
| MM5 / stage 8, deviation 3: the host resolves geometry and evaluates the material in one call | Keeps the geometry fetch steered by BasicRenderer's compile flags. A material cannot declare the attributes it needs, which any graph with geometry inputs requires. |
| Stage 10: the boundary was redefined to the module's private parts | Honest, and recorded. But the audits measure include paths, not semantic dependence, so "strict at zero" coexists with G1. |
| P5b.5 / stage 11 deviations: constant kind records, closure 0 only, unstorable cover and variant kinds | Sensible as steps. They leave kinds far from a closure extension mechanism. |

### 3.3 The reuse plan (written earlier today)

It aimed at making the current system portable, not general. Had it run, it would have frozen the fixed model further:

| Decision | Problem |
|---|---|
| R1: move `MaterialInfo`, `OpenPBRMaterialInfo` and `MaterialEvalInfo` into the module | Makes "OpenPBR plus extras" the module's permanent contract. |
| R2: a module-defined `MaterialParameters` struct the host fills | A fixed schema in a new place. Arbitrary graphs have arbitrary inputs, so a fixed struct cannot hold them. |
| R3: the feature key as module-owned `MATERIAL_FEATURE_*` flags over the fixed fields | Keys specialisation on which fixed slots are textured, not on the program. |
| R4: move decode into the module, keeping the fixed shape | Correct placement, wrong contents. The decode would still assume base + coat + fuzz. |
| R7/R8: fallback interfaces and a golden-image sample over the fixed model | Would certify portability of the fixed model only. |

R5 (one entry point and anchors), R6 (bindings through logical names) and the CLod adapter idea (R10) are independent of
the material model and stay valid.

## 4. Assumptions to revisit

Each row lists what currently depends on the assumption, so that changing it is scoped honestly.

| Assumption | Depends on it today |
|---|---|
| A fixed set of templates, with composition shapes known ahead | Header template bits, `SLAB_TEMPLATE` composer sizing, the `PSO_SLAB_TEMPLATE` define, `LowerProgram`, storage's coat-and-fuzz layout |
| Closure tiers of 1, 2 and 4, chosen offline | `kClosureTiers`, header tier bits, `SlabMaterialInfo.tier`, tile classification (simple vs complex) |
| Inputs are constants and 2D texture samples | `ValueOp`, `TextureBinding`, binding spans, the streaming feedback contract (`materials.textures`) |
| The material's inputs are a fixed OpenPBR-shaped struct (`MaterialInputs`) | Every evaluator, `MaterialWriteSurfaceSample`, `BuildSlabMaterialSurface`, the debug views, terrain's overwrite, `ContributorSurfaceInputs` |
| Shader specialisation by feature flags rather than by program | `MaterialCompileFlags`, `MaterialEvalVariants.h`, compile-flag slots (never reclaimed), bins, SARP's `StaticSceneImportPreparation.h` |
| The host resolves geometry with a fixed fetch | `MaterialsHostResolvePixel`, `clodResolveCommon.hlsli`, `MaterialGeometrySample`'s fixed fields |
| Coverage is at most one texture sample, evaluated by the host | CLod raster alpha test, RT any-hit, OMM baking, `kMaxVisibilityTextureSamples` |
| Fixed per-pixel storage: V1 plus one cover plus named feature planes | `slabStorage.hlsli`, `SurfaceContract.h`, the 64 B/pixel budget, SARP's V1 contract (`Surface.h`, `SARPContributorAbiAudit`), capture tools and `slab_storage_decode.py` |
| The V1 projection is the primary storage of closure 0 | SSR, AO, denoisers, stochastic guides, SARP's contract (slab plan D6) |
| `MaterialDescription` (OpenPBR plus Skyrim/glTF extras) is the authoring input | glTF/USD/NIF importers, SARP's `AssetBridge`, scene caches (material version 4), NIF and USD converter fingerprints |
| One registered kind per pixel, closure 0, constant record | Header bits 20–24, the ext plane, `SlabExtensionClosureFromBase` |
| Contributors write one slab | `ContributorSurfaceInputs`, grass (SARP), hair |
| Light-time composition needs only what storage holds (slab plan §4.3) | `LoadSlabLightingSurface`; any general graph has to store enough to rebuild its covers per light |
| A CPU f64 twin for every kind and operator | The test strategy (`SlabKindGenericTests`, the GPU vs CPU tests). Arbitrary host inputs and custom nodes have no CPU twin by default. |

## 5. What a generally capable system would need

These are capabilities, stated without choosing how to build them.

1. **A real graph compiler with a GPU target.** Arbitrary DAGs of value and surface nodes go to code, generated or
   interpreted, for every consumer: deferred evaluation, forward, ray hits, the path tracer and the visibility slices.
   Programs are deduplicated by structure, compile time and shader count are bounded, and caching is keyed on program
   identity.
2. **Program-derived instance layouts.** The compiler assigns constants and texture bindings to slots, so a material
   instance is data in the program's layout and an edit changes data, not code. Binding spans are the natural carrier for
   textures.
3. **Open value inputs.** A registry of input nodes whose values come from geometry (attributes, derivatives, space
   transforms), from the host (instance data, frame values) or from other modules (terrain layer weights, RVT samples). Each
   declares what it requires, so the geometry fetch can provide it and binning can key on it. Vertex colour, terrain and RVT
   become ordinary inputs, not special paths.
4. **Custom nodes and functions.** Clients add operators and subgraphs, with an HLSL body and, where testing needs it, a
   CPU twin.
5. **General surface composition at run time.** `Mix`, `Weight` and `Layer` over any number of slabs, within a budget,
   with simplification as a fallback rather than the only form.
6. **Closure storage that is not one plane per feature.** Variable or bounded closure records that keep the common pixel
   at today's bytes, with decode that rebuilds covers per light from any stored shape.
7. **Compiled visibility, displacement and transmission.** Coverage, alpha test, any-hit, displacement and the transparent
   medium come from the graph and reach CLod raster, ray tracing, Reyes and AVBOIT through their interfaces.
8. **Extension at every level.** Kinds with per-pixel inputs and textures (closures, covers and variants, storable).
   Contributors that write any program's inputs or a registered domain closure.
9. **A reference for what the GPU cannot check itself.** CPU twins where possible, plus a path tracer that evaluates the
   same compiled programs, so new graphs have a reference other than the fixed path.
10. **An authoring input above `MaterialDescription`.** A graph-native input, with `MaterialDescription` lowered into it as
    one importer among several.

## 6. Open questions

- Does every consumer run compiled programs (code generation per program), or does an interpreter cover the long tail with
  generated code for common programs? This decides shader counts, compile time and PSO cache size.
- What is the storage contract for a general graph in deferred: a closure budget with offline fitting (as now, but
  generic), a variable-length per-pixel record, or re-evaluating the material at lighting time from the visibility buffer
  instead of storing closures?
- How do host and runtime inputs reach the material while keeping CLod's fetch generic? The material declares, the
  host provides, and evaluation stays one pass?
- What becomes of `MaterialDescription` and SARP's `AssetBridge`, NIF and USD caches? Are they lowered to graphs offline
  (cache format) or at load?
- Which tests replace "within noise of the fixed path" as the gate, once graphs exist that the fixed path cannot render?
- Do SARP's V1 targets stay the projection every surface writes, and at what cost for surfaces V1 describes poorly?
