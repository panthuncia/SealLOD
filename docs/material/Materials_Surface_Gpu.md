# The surface on the GPU (OP4 stage 1)

OP4 stage 1 of Materials_Overhaul_Plan.md (§6, §7.1, §11 OP4). It covers the GPU half of the fitted surface:
- storage layout 7;
- the budget fit's plans;
- run-time composition;
- generic surface lighting.

Each piece is an HLSL twin of a SlabCore file and is tested against it on WARP. The render path does not use any of it yet.
Today's slab files stay as they are until stage 2.

| File (`Plugins/Materials/shaders/include/`) | Contents | CPU twin |
|---|---|---|
| `materialClosure.hlsli` | `MaterialsClosure`, the form rules, leaf transmittance (moved out of `materialProgram.hlsli`) | `SlabNormalForm.h` |
| `surfaceForm.hlsli` | `MaterialsForm`: the normal form as one tree, its helpers (§2) | `SlabFit.cpp` FitTree |
| `surfaceRecord.hlsli` | Layout 7 encode and decode, the lighting class (§3) | `SlabRecord.cpp` |
| `surfaceKinds.hlsli` | A form closure as a slab closure and as a cover | `SlabNormalForm.cpp` LeafCover |
| `surfaceFit.hlsli` | Fit operations and pending merges (§4) | `SlabFit.cpp` ApplyFitPlan |
| `surfaceCompose.hlsli` | MixOver and LayerOver (§5) | `SlabFit.cpp` ComposeOverlay |
| `surfaceComposeClosure.hlsli` | The same for a source of one closure, in place (the overlay form pass; Cutover W307) | `SlabFit.cpp` ComposeOverlay |
| `surfaceLighting.hlsli` | The N4 state sum, the N8 emission, the simple class (§6) | `SlabNormalForm.cpp` NormalFormModel |
| `materialKernel.hlsli` | The fitted kernel (§7) | `MaterialCompiler` FitForm |

The generator (`SlabCore/src/MaterialHlsl.cpp`, generator version 2) writes the plans into each program's file (§4).

## 1. Conventions

- All the surface files are headers. Their capacity is set at compile time by two macros:
  - `MATERIALS_FORM_MAX_CLOSURES` (default 4);
  - `MATERIALS_FORM_MAX_SINKS` (default 0).
- Storage and lighting hold at most 4 closures, which is layout 7's cap.
- The fit and the kernel hold as many closures as the program has.
- The includer defines the slab table loaders, as every slab consumer does.
- The record pool's accessors are macros:
  - `MATERIALS_RECORD_POOL_STORE(address, value)` builds the encoder;
  - `MATERIALS_RECORD_POOL_LOAD(address)` builds the decoder.

## 2. The form

`MaterialsForm` is FitTree with the same node ids, so a CPU plan names the same nodes:
- closure i is node i;
- split s is node `closureCount + s`;
- each Sink appends one Mix node after them.

Each node has these fields:
- a parent and a side;
- two children;
- an area weight from the root;
- a kind (closure, Mix or Layer);
- an alive flag.

A fit op retires nodes but never moves an id. A closure's weight is `weight[i]`; `closures[i].weight` is not read.

The form also carries:
- coverage C;
- occupied U (the generated `surface.occupied`). Forward AVBOIT reads it for transmittance;
- occlusion;
- the folded root emission;
- the overlay bit;
- each glint closure's four storage words and its strength.

## 3. Layout 7

`MaterialsEncodeSurface(form, offset)` and `MaterialsDecodeSurface(header, guide texels, offset)` are bit-exact twins of
`EncodeSurface` and `DecodeSurface`. Materials_Storage_Layout.md is the normative text.

**The encoder:**
1. It prunes closures of zero weight. N3 says storage prunes; the CPU's `EncodeSurface` expects an input that is
   already pruned.
2. It computes the guide sets and the basis table. A normal within 1e-6 of a basis reuses it. Past 4 bases, a normal
   takes the nearest one; this is a backstop, because the fit merges normals first.
3. It writes the shape word, the fraction words, the state-sum flag, the payloads, the bases and the glints.

A form with no closure left is stored as a black simple pixel.

**The record offset:** word k of a record is at pool word `O + 32 k`. These are word-major blocks of 32 records
(`MaterialsRecordOffset`).

**Registered kinds:** their 8 words hold `asuint(closure.record)`. A GPU form of each kind's `EncodeRecord` is open (§9).

**Lighting class:** `MaterialsClassifyHeader` returns one of four classes:

| Class | Condition |
|---|---|
| empty | header 0 |
| simple | a simple pixel |
| small | at most 2 closures, at most 1 cover, at most 1 extra basis, no registered kind |
| general | everything else |

## 4. The fit

Two ways run a plan, over the same closure math (`MaterialsFitMergeLeaves`, `MaterialsFitFoldLeaf`):
- the kernel runs steps the compiler resolved (`MaterialsFitApplyStep`): it knows the shape and the plan, so every closure id is a
  constant, every array stays in registers and nothing walks the tree;
- the compose pass gets its plan at run time and runs `MaterialsFitApplyOp` over the form's links.

`MaterialsFitApplyOp(form, op)` runs one plan op. The op word is `kind | first << 8 | second << 16`, and the kinds are
`MATERIALS_FIT_*`: Merge, Fold (with the rotate), Sink, DropVariant and ToSlab.

The closure math follows `SlabFit.cpp`:
- MergeClosures, with roughness merged in alpha squared;
- the F90 and diffuse solve that matches the average albedos;
- FoldCover, a quadrature of 32 steps;
- ToSlab, 24 iterations;
- the fuzz bisection, 24 steps.

MatchDiffuse is solved in closed form. The average diffuse albedo is rho F (1 - s) / (1 - rho (1 - F)), so rho =
t / ((1 - s) F + t (1 - F)).

Normals are handled on the GPU, where the CPU fit has only basis ids:
- Two closures with the same normal keep it.
- Two closures with different normals take the weighted mean direction. The roughness is widened by how much that mean
  shortens (Toksvig).
- A fold keeps the base's normal.
- Glints merge as in `SlabFit.h` MergeGlint.

`MaterialsFitPendingMerge(target, source, m)` performs the Parameter-mode merges that the generated surface leaves pending.
It calls MergeClosures at weights 1 - m and m. The target keeps its own crossing, weight, normal and glint, and the form
rules apply afterwards.

**Generated plans (generator 2).** Each program file now holds:

| Name | Contents |
|---|---|
| `kMergeTargets` | Merge m's target slot |
| `kFitPresetCount`, `kFitPlanCount` | The plan counts: `kFitPlanCount` is `kFitPresetCount + 1`, or 0 when the program is not fitted |
| `kFitStepStart`, `kFitSteps` | The resolved steps, one plan per preset in `Program::fits` order, then SurfaceLite's |
| `kFitNodes`, `kFitRoots`, `kFitNodeCount` | The tree each plan leaves |
| `kFitMaxSteps` | The longest plan's steps. 0: the kernel's fit is not compiled (a front-end constant, unlike the arrays) |
| `mp_<key>_FORM_CLOSURES`, `_FORM_SINKS` | Macros before the namespace. They size the kernel's form; the surface files test them with `#if`. |
| `mp_<key>_EXTENSION_KINDS` | The extension kinds the closures can hold, bit n for kind n (0 the glint). Lighting compiles only their interfaces' dispatch (`MATERIALS_LIGHTING_EXTENSION_KINDS`). |

The compiler makes its plans for `Program::fitShape`. Before using them, the generator checks that the generated slots
have the same shape: the same closures in order, with the same kinds and paths, and the same split kinds.

If the shapes differ, the generator:
- plans the presets again on the slot shape, without fitShape's normal and glint annotations;
- drops the overlay plans;
- warns, and sets `GeneratedProgram::fitReplanned`.

All 27 fixture programs match.

## 5. Composition

`MaterialsComposeOverlay(program, source, op, weight, thickness)` lays the result out as `ComposeOverlay` does:

| Operator | Root | Closures | Splits |
|---|---|---|---|
| MixOver | a new Mix of weight 1 | the program's first (scaled 1 - w), then the source's (scaled w) | the root, the program's, the source's |
| LayerOver | a new Layer of weight 1 | the source's first (the top, scaled c, crossing d where it had none), then the program's | the root, the source's, the program's |

Both inputs must be fresh forms. `MaterialsComposeEndpoint` takes the N10 and N11 branches:
- w ≤ 0 (either operator) gives the program alone, fitted with its own preset plan;
- MixOver at w ≥ 1 gives the source alone, with no plan.

Every other weight composes the two forms and fits the result with the overlay plan.

## 6. Lighting and emission

**Preparation.** `MaterialsLightingPrepare(form, v)` runs once per pixel. For every alive closure and every state of its
chain's tops, it keeps a term that holds:
- P(S), the state's probability;
- the product of τ(V) g over the present top leaves, once for diffuse and once for specular.

Q, Qp, E and the conditioned `Beneath` follow NormalFormModel's ChainStates, and Materials_Normal_Form.md N4 has the
formulas. Four closures give at most 15 terms.

**Per light.** `MaterialsLightingEvaluate(s, l, v)` evaluates:
- each closure's BSDF through the kind dispatch;
- each cover's τ(L);
- one product per term.

It returns f·cos for each lobe. The glint variant (`S' = 1 + s (S - 1)`) has one call site, in a loop over the glint
mask. An unrolled call per closure multiplied the shader by about 4.9k instructions for each closure.

**The simple class.** `MaterialsSimpleClosure` rebuilds the closure from the guide texels, as `DecodeSurface`'s simple
branch does, and `MaterialsLightingSimple` lights it.

**The small class** is the same code compiled with `MATERIALS_FORM_MAX_CLOSURES 2`.

**Emission (N8).** `MaterialsFormEmissionAt(form, v)` attenuates each closure's emission by its chain at V, with g's
emission scale. `MaterialsFormFoldEmission` adds that value to `form.emission` and clears the closures' emission.

Cost, in DXIL instructions (cs_6_0, decode and prepare included in the first light):

| Class | One light | Each extra light | Without the glint call site |
|---|---|---|---|
| simple | 556 | +446 | the same |
| small (2 closures) | 10488 | +6523 | about 5.4k, +1.6k |
| general (4 closures) | 16088 | +8977 | about 10.8k, +3.9k |

## 7. The kernel

`MaterialsEvaluateFittedKernel(input, row, v, preset)` needs `MATERIALS_KERNEL_FIT=1`. `preset` is an index into the
program's presets; `kFitPresetCount` selects SurfaceLite. Raster paths pass `kFitSurfacePreset`, the material's quality tier
([Materials_Fit.md](Materials_Fit.md) section 8); the path tracer passes 0. The kernel runs these steps:
1. `MaterialsEvaluateKernel` produces the generated `Surface`.
2. `MaterialsKernelForm` applies the pending merges and builds the tree from `kClosurePaths` and `kSplitKinds`.
3. (Compose was a kernel step here until OP7.6; it is now the module's compose pass after evaluation,
   `materialOverlayCompose.hlsl`, with plans as data, `ComposePlans.h`.)
4. `MaterialsFormFoldEmission(form, v)` folds the emission.
5. The kernel runs the chosen plan's steps, unrolled (section 4), and takes the tree they leave from the program's constants. The preset
   must be a compile-time constant.

Without `MATERIALS_PROGRAM_GLINTS` from the host, the kernel drops each glint variant and keeps the smooth lobe. With it,
the kernel encodes a glint closure's storage words from its glint inputs and the UV footprint (`MaterialsKernelGlintWords`;
the host's `MaterialsHostDefaultGlintUv` when the closure names no coordinate).

With `MATERIALS_PROGRAM_FOOTPRINTS`, the kernel writes each coordinate base's finest log2 footprint once per evaluation into
`Materials::Programs::Footprints` at the sample's instance row (`MaterialsKernelReportFootprints`, a wave-reduced
`InterlockedMin` per base). The buffer layout and encoding are in `materialFootprint.hlsli`. Without the define the kernel
writes no feedback (OP5 stage 3e, Materials_Cutover.md §5; host macros until OP6b.5).

The form's capacity comes from the program's macros unless the includer sets it.

DXIL instructions across the fixtures (cs_6_2):

| Kernel | Instructions |
|---|---|
| Fitted, one-closure programs | 534-1227 |
| Fitted, three closures | 6.7k-9.0k |
| Fitted, `over_budget` (7 closures) | 12.3k |
| Compose added | about 9.5k-10.5k more |

## 8. Tests

`MaterialsSurfaceGpuTests` runs as seven ctests, `MaterialsSurfaceGpuTests.<part>`. Each part takes about 8-26 s alone.

| Part | Checks | Result |
|---|---|---|
| record | CPU encode → GPU decode → GPU re-encode; GPU encode → CPU decode. 400 random surfaces (glints, normals) and the fixtures. | Decoded values within 1.6e-7. Re-encoded records bit-exact 427/427. GPU encode: headers 427/427, records bit-equal 423/427 (the other 4 differ by rounding), decoded values within 4.7e-5. |
| fit | GPU plans vs `ApplyFitPlan`: 118 random plans and 26 fixture presets with SurfaceLite. Pending merges vs MergeClosures (192 pairs). | Parameters within 9.8e-4; response within 1e-4 relative. Merges within 1.1e-5. |
| compose | Compose and fit vs `ComposeOverlay` + `ApplyFitPlan`, and the endpoint branches. Fixtures × {slab, fuzz} source × operator × {high, medium} × w ∈ {0, 1e-4, 0.5, 1-1e-4, 1}. | 540 cases. Endpoints within 2.2e-5, interior within 2.4e-4. The GPU adds at most 7.9e-4 to the CPU's own jump at an endpoint. |
| lighting | Decode + prepare + evaluate vs NormalFormModel. 160 random surfaces (a quarter with full tops), coat-over-mix sweeps and the fixtures; 24 direction pairs. | Within 0.0064 relative (+0.02 floor). 65 surfaces carry the state-sum flag. |
| emission | `MaterialsFormEmissionAt` vs `NormalFormModel::Emission`. 120 forms with up to 6 closures, 24 views. | Within 1.2e-4. |
| cost | DXIL instruction counts for each lighting class (§6) | Reported only |
| kernel | Every fixture program through the fitted kernel, with and without compose | All compile. Instruction counts in §7. |

The fixtures are compiled with two overlay sources: "wet" (a slab, MixOver) and "moss" (a fuzz, LayerOver).

Test traps:
- **GetDimensions on root SRVs.** It is undefined on a root SRV, which has no size. On WARP it returned garbage, and
  the out-of-range writes that followed removed the device (0x887a0005). The counts now come in t3.
- **Weights at exactly 1.** FoldCover's opaque-top branch (tau ≤ 0) is discontinuous. Random weights therefore lie on
  a 2^-12 grid, which keeps presence at exactly 1 the same in float and double.
- **GPU division.** It is approximate (D3D allows 2.5 ulp; on NVIDIA x / x can be 0.99999994). A ratio that must be exactly 1
  at its end uses `MaterialsFitFraction` (OP5 test-turnaround work, Materials_Cutover.md "The fit on hardware").
- **WARP time.** WARP's JIT time grows with shader size. Fewer cases do not help much, but fewer call sites do.

## 9. Decisions

| # | Decision | Why |
|---|---|---|
| G1 | The GPU encoder prunes zero weights itself | N3; zero weights appear after compose and fit at run time |
| G2 | The CPU encode in the test takes a pruned form (`PruneClosures`) | `EncodeSurface` keeps zero weights; storage must not |
| G3 | Registered kinds store `asuint(record)` as their 8 words | No GPU `EncodeRecord` per kind yet |
| G4 | Normals merge by weighted mean with Toksvig widening | The CPU fit has basis ids only; the GPU has real normals |
| G5 | MatchDiffuse is closed form | Exact for the fit's model; the CPU bisects 48 steps per channel |
| G6 | Each plan runs from one op-loop call site | The op body is large; a second call site doubled the compose shader and its WARP time (27 s to 12 s) |
| G7 | The glint variant has one call site per light | About 4.9k instructions less per extra closure |
| G8 | N8's emission is folded before the fit | The fit's merges would otherwise move emission through covers |
| G9 | An overlay with no plan is ignored | Composing without a plan can exceed the record's 4 closures |
| G10 | The kernel drops glints without a host hook | The glint context needs the host's UV footprint |
| G11 | The form's capacity comes from preprocessor macros in the program file | The surface files size arrays and test sizes with `#if` |
| G12 | A shape mismatch replans on the generated shape and warns | Plan ids must name the generated nodes; no fixture triggers it |
| G13 | The test is split into seven ctests | Each stays under 60 s |

## 10. Open items

- **A CPU endpoint jump.** The CPU's own overlay plan for `numeric_edges` (fuzz source, MixOver, high) is marked
  endpoint-exact but jumps by 1.02 in relative response between w = 1 - 1e-4 and w = 1. The GPU matches the CPU there.
  PlanOverlayFit or the flag needs a look.
- **The opaque-top branch.** FoldCover's tau ≤ 0 branch is discontinuous in the weights.
- **Glints are not checked in lighting.** The lighting test turns glints off, because NormalFormModel has none. The
  glint call site is the existing slab variant code.
- **Registered kinds.** The kernel encodes their records with the kind's GPU `EncodeRecord` since OP5 stage 3c
  (Materials_Cutover.md §5). The record test still has no registered kind.
- **Register counts.** Only DXIL instruction counts were measured. Register pressure on hardware is stage 2's to measure.
- **Stage 2 starts here.** It needs a renderer host, which:
  - implements `MaterialsHostOverlaySource` and glints (`MATERIALS_PROGRAM_GLINTS` since OP6b.5);
  - runs the fitted kernel in the bin pixel kernels;
  - writes the guide targets, header, offset and pool with `MaterialsEncodeSurface`;
  - lights decoded pixels by class: simple, small (MAX_CLOSURES 2) and general.
