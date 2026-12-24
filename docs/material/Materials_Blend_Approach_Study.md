# Mesh-into-terrain blending: is the current design the right one?

**Superseded in part, 2026-12-24.** The compose pass no longer adds a closure and refits: it blends in place
([Materials_Runtime_Blend.md](Materials_Runtime_Blend.md)). Community Shaders has changed too: its objects now read the terrain's virtual texture in their own shader and
lerp parameters above the ground, so §1's description of its depth-pushed alpha blend is of an older version.

Written 2026-12-14, during OP7.5, as a read-only study: nothing was built or run. The owner answered §8 the same day,
accepting every recommendation (§9); R0 was built in OP7.5, R1-R3 in OP7.6a and R4-R5 in OP7.6b (Materials_Overhaul_Plan.md §11.2, §17; the opt-out default of answer 2 is not built, W74). It
answers the owner's question of 2026-12-14:

> The goal is to be able to run something very similar to CS's terrain blending feature. The current approach requires upfront
> compile to enable blending, and if I understand correctly, makes those materials slower even when they *aren't* currently
> blending with something. The alternative approaches would be allowing multiple material rendering passes, which are then
> blended into each other in some way (mimicking how CS does terrain blending, but with compositing instead of directly blended
> draws), or allowing some kind of direct blending (like CS does), where we allow material-evaluation draws to include an alpha,
> which blends into the existing material at that pixel.

Sources: [Materials_Overhaul_Plan.md](Materials_Overhaul_Plan.md) (§5-§7, §11.2, §11.3, §13, §17),
[Materials_Cutover.md](Materials_Cutover.md) §7 (W22-W47, D40-D42), [Materials_Layered_Study.md](Materials_Layered_Study.md),
the code named below (working tree of 2026-12-14, including OP7.5's uncommitted edits), and Community Shaders (CS) read as
data from the owner's fork (`panthuncia/skyrim-community-shaders`, branch `org_integration`, commit 662ec94; §11.3 read
9f10067). Paths in the fork are prefixed `cs:`.

Every number below is either quoted from a measurement in the docs (with its row) or marked **estimate** with its
derivation.

## 0. The answer in brief

No. The current design is not the best way to get CS's terrain blending, for two independent reasons.

1. **It blends the other side of the contact.** CS fades the *terrain* over the part of an object that lies just *below* the
   terrain surface; the object above the ground is untouched. Our `height` policy, and the `terrain-blend-cs` scenario, put
   terrain material onto the object's pixels *above* the terrain. §11.3 maps CS wrongly on this point (§1.5). The two looks
   both hide the hard intersection line, but they are mirror images, not the same image.
2. **It pays in the wrong place.** Composition runs inside each opted program's kernel, so it needs a compose variant per
   (program, opted source set), compiled when a row first opts in (14-21 s per bin, 17-57 s per path tracer library on a
   cold store; the preprocess cannot know opt-ins). Every pixel of every object on an opted row then runs the larger kernel,
   and every pixel of an opted object evaluates the whole terrain surface before the weight is known, in the band or not
   (§2.2).

What is right and should stay: the semantics (MixOver of normal-form surfaces, the fit, exact endpoints, energy), the
`Field` source idea, the policies, the registry and the CPU plans.

**Recommendation (§7):** move composition out of the program kernels into **one generic compose pass** after evaluation:
it reads the stored surface of the pixels that need it, evaluates the source there (or reads OP7.5's overlay target), applies
`MixOver`/`LayerOver`, refits with a plan read from a buffer, and re-encodes. Programs never compile a compose variant;
opting in is data; pixels that do not blend pay no kernel cost. On top of it, a **CS mode** (terrain over the buried mesh)
is a policy plus a host raster change (the terrain's primary visibility pushed back by the band, as CS does), which the
owner should choose after seeing both looks side by side. This is, in substance, the owner's alternative B with
normal-form semantics in place of hardware blending; alternatives A and B collapse into the same pass in our storage model
(§3, §4).

## 1. Community Shaders' Terrain Blending, precisely

### 1.1 Files

| What | Fork path |
|---|---|
| Feature, hooks, passes (D3D11 path) | `cs:src/Features/TerrainBlending.h`, `cs:src/Features/TerrainBlending.cpp` |
| The ORG path (graph passes, published resources) | `cs:src/Features/TerrainBlending/ORGTerrainBlending.h/.cpp` |
| Depth blend compute shader | `cs:features/Terrain Blending/Shaders/TerrainBlending/DepthBlend.hlsl` |
| Mask binding (t55) | `cs:features/Terrain Blending/Shaders/TerrainBlending/TerrainBlending.hlsli` |
| Blend factor, G-buffer alpha, buried-part lighting | `cs:package/Shaders/Lighting.hlsl` (lines ~822-828, ~2022-2036, ~2977-2995, ~4332-4337) |
| Terrain depth push | `cs:package/Shaders/Utility.hlsl` (`OFFSET_DEPTH`, `PositionCS.z += 10.0`); DCLF's pulled vertex path in `Lighting.hlsl` (~748, `kZDrawPushOffsetDepth`) |
| Terrain deferred to after opaque | `cs:src/Deferred.cpp` `Deferred::WorldOpaqueEnd` → `TerrainBlending::RenderTerrainBlendingPasses` |
| Drawcall Limit Fix integration | `cs:src/Features/DrawcallLimitFix/Integrations/TerrainBlending/TerrainBlendingIntegration.cpp` |
| Consumers of the blended depth | `ORGExponentialHeightFog.cpp`, `ORGSunRays.cpp`, `ScreenSpaceShadows.cpp`, DCLF's scene depth t17 |

### 1.2 The algorithm

**Depth prepass** (`TerrainBlending::AroundDepthPass`, `BSBatchRenderer__RenderPassImmediately::thunk`, `TerrainShaderHacks`):

1. A terrain depth texture is cleared (`ResetDepth`; on the ORG path an `EarlyPrepass` anchor pass).
2. Every terrain pass (`kMultiTextureLandscape`) whose block is within `kTerrainDepthDistance` = 1024 units of the eye
   (bounding sphere edge) is drawn **twice**: once into the terrain depth with its own vertex shader (true depth), and once
   into the **main** depth with the `OFFSET_DEPTH` vertex shader, which adds 10 to clip-space z: the terrain is **pushed back**
   in the main depth. Objects draw their depth normally. So the main depth holds, near the camera,
   `min(object, terrain pushed back)`: the part of an object just below the terrain surface wins the main depth.
   Farther terrain is drawn once, unpushed.
3. A compute pass (`DepthBlend.hlsl`; on the ORG path the `depth-blend` dispatch at the `DepthDone` anchor,
   `MakeBlendClient`) writes `min(main, terrain)` as `BlendedDepth` (R32) and `BlendedDepth16` (R16): the depth of what will
   finally be visible. On the ORG path it also copies the main depth into `Mask`; the D3D11 path copies the main depth into
   the terrain depth texture instead (`CopyResource` at the end of `BlendPrepassDepths`), which then serves as the mask.
4. The engine's depth table names the blended depth until the terrain passes are done, so every reader of "scene depth" in
   between (fog, sun rays, screen-space shadows, DCLF's t17, the objects' own `SharedData::DepthTexture`) sees the visible
   surface, not the pushed one.

**Colour (G-buffer) pass:**

5. All terrain lighting draws are **held back** (`terrainRenderPasses`), and so are objects flagged
   `kNoTransparencyMultiSample` (an unused engine flag CS repurposes as "do not blend", `renderPasses`). Every other object
   draws normally, depth test equal against the main depth, so the buried part of each object within the push is shaded.
6. In those objects' shader (`Lighting.hlsl`, `TERRAIN_BLENDING_OBJECTS`, deferred only, not landscape): where the object
   lies behind the blended depth (`buriedDepth = viewZ - visibleDepth - one 16-bit step`), the normal is bent towards world
   up by `saturate(buriedDepth / 10)`, and the local shadow position is moved along the view ray to the visible surface
   (`localShadowPosition *= 1 - buriedDepth / viewZ`), so the buried part lights like the terrain in front of it and is not
   shadowed by that terrain.
7. After all opaque objects (and DCLF's), `RenderTerrainBlendingPasses` draws the held terrain passes with **alpha blending
   on** (`alphaBlendMode = 1`) and depth test `LESS_EQUAL` with writes. The terrain's shader (`Lighting.hlsl` with
   `TERRAIN_BLENDING`, which is undefined for every shader but `LANDSCAPE`) computes
   `blend = saturate((linear(mask) - linear(pixel)) / 10)` and sets it as the alpha of **every** G-buffer output: `Diffuse`
   (the forward-lit colour), `Specular`, `Albedo`, `Reflectance`, `NormalGlossiness` (the encoded normal and gloss) and
   `MotionVectors`. Where the mask equals the pixel's depth, alpha is 1.
   - Pure terrain: the mask is the pushed terrain, so the difference exceeds 10 and alpha is 1.
   - An object above the terrain: the terrain fails the depth test; the object is untouched.
   - An object's part buried by `d` units of view depth: the terrain draws over it with alpha `d / 10`: the object shows
     through at the contact and is gone 10 units (14.3 cm) of view depth below the terrain surface.
   The terrain's depth writes leave the scene depth at the terrain surface.
8. The no-blend objects then redraw with depth test `EQUAL`: above the terrain they overwrite the blend; their buried part
   fails the test (the terrain wrote its depth), so they cut hard.

So CS blends **the terrain over the object's buried skirt**, in the terrain's pixels, weighted by the view-depth distance
between the two surfaces along the ray.

### 1.3 Inputs, configuration and costs

- **Weight:** linear view-depth difference, band 10 units, a constant in the shader. No noise, no height above terrain, no
  per-material term.
- **User settings:** one, `TerrainBlending.Enabled` (`cs:src/Features/TerrainBlending.cpp`, `DrawSettings`). Blending is
  **opt-out** per mesh (`kNoTransparencyMultiSample`), on by default for every Lighting-shader object. The feature also turns
  off the engine's `bEnableLandFade` (`DataLoaded`).
- **Shader compiles:** `TERRAIN_BLENDING` is a define on every shader type while the feature is loaded
  (`HasShaderDefine` returns true; `Deferred.cpp` adds it to the composite); `Enabled` is a run-time constant. Nothing
  compiles when it is toggled.
- **Per-frame cost** (no measurements in the fork; these are the work items): near terrain drawn twice in the depth
  prepass; one full-screen compute (two depth reads, two or three writes); the terrain's colour pass moved after the
  opaque pass with blending on; the buried skirt of every object shaded (overdraw within the push); one depth load and a
  branch per deferred object pixel (`TERRAIN_BLENDING_OBJECTS`).

### 1.4 How the ORG integration touches it

`ORGTerrainBlending` makes the terrain depth a persistent, published graph texture exported to D3D11, clears it at
`EarlyPrepass`, runs the blend at `DepthDone`, and publishes `TerrainBlending::BlendedDepth`, `::BlendedDepth16`, `::Mask`
and `::TerrainDepth`; the fog, sun rays and DCLF read them by id. DCLF holds the terrain and no-blend groups
(`RegisterHeldGroup`, orders 2 and 3) and draws near terrain twice (`RegisterNearTwin`). The shading itself stays in
Skyrim's D3D11 lighting shaders through DXVK. The fork at 662ec94 does not consume the Materials module at all (no
`ORGMaterials` reference anywhere outside `extern/`), so it cannot use our overlay sources until its content is shaded by
Materials programs; §11.3's last bullet holds.

### 1.5 Corrections to plan §11.3

| §11.3 says | The source says |
|---|---|
| Step 1: "Objects that blend draw their depth pushed back, so the terrain wins near the contact." | The **terrain** is pushed back (10 in clip z) in the main depth, and drawn a second time unpushed into the terrain depth; objects draw normally, so their buried part wins the main depth. Only within 1024 units. |
| Step 3: "An object's lighting shader … writes it as the G-buffer alpha … the object is alpha-blended over the terrain already in the G-buffer, fully opaque 10 units in front of the terrain and gone at it." | `TERRAIN_BLENDING` is undefined except for `LANDSCAPE`. The **terrain's** shader computes the factor; terrain draws are deferred to after the opaque pass and alpha-blended **over** the objects. The object is fully visible above the terrain, and fades out over 10 units of view depth **below** it. |
| Step 4 (buried part's normal bent, shadows at the visible surface) | Correct. |
| Table row 2: our `height` policy with `offset = -band` is the equivalent ("w = 1 at the terrain, 0 a band above it"). | That is the mirror image: it changes the object's pixels above the contact, where CS changes the terrain's pixels in front of the object's buried part. `blend-cs` and `terrain-blend-cs` therefore do not show CS's look. |
| Row 4: "Not needed: our depth is not offset, so the buried part stays hidden." | Without the buried part, there is nothing for the terrain to fade over: this is exactly what a CS-like look needs. |
| (absent) | Opt-out per mesh, not opt-in; the 1024-unit near limit; `bEnableLandFade` off; no-blend meshes redrawn with `EQUAL`; what is blended includes the lit colour and the encoded normal, linearly. |

### 1.6 What "very similar" requires, and what can be dropped

Required for the same image:

- The blend region: pixels where the terrain is in front and an opted object lies at most `b` behind it along the view ray.
  Above-ground object pixels untouched.
- The weight: terrain fraction `saturate(Δ / b)`, `Δ` the view-depth distance, `b` = 10 units (a source default).
- The buried skirt lit at the visible (terrain) surface, with a normal that tends to the terrain's as `Δ` grows.
- Opt-out semantics, or an opt-in list broad enough to equal it (OD31's rocks, cliffs, mountains, debris).

Can be dropped or done better:

- The second terrain depth draw and the depth-blend compute pass: `Δ` can come from the terrain's field (its height and
  normal at the point), and the downstream depth can be written directly (§5.3).
- The linear blend of encoded normals, lit colour and gloss: `MixOver` of normal-form surfaces is the physical version
  (lighting is linear in area weight), and it is what we already have.
- The 16-bit blended depth, the mask texture, DCLF's held groups: CS plumbing.
- The 1024-unit limit is a cost choice; keep it as a source parameter.

## 2. The current design, stated honestly

As built in OP7.4, with OP7.5's working-tree change to the overlay dispatch (`AppendOverlayDefines` now takes the sources the rows opt
into, not every registered source).

### 2.1 When compiles happen

- A row composes when any object on it opts in (`Renderer::SetInstanceMaterialOverlay` → `m_composeRows`).
  `BrMaterialProgramTable::RetargetRow` moves the row to `EnsureComposeVariant(program, RowComposeKey(row))`, which builds
  `slab::mg::ComposeProgram` (the program with overlay plans per source and preset, a new hash), generates its HLSL and
  registers it as another runtime program: a new program bin, Reyes and voxel variants where the program has them, a ray-hit
  variant and a path tracer hit group (a new PT library).
- These compile at the first opt-in, at run time. The preprocess compiles no compose variant because it knows no opt-ins.
  Measured on a cold store: 14-21 s per `EvaluateMaterialGroupCS` bin with the terrain source, 17-57 s per path tracer
  library. The terrain-blend scenarios were split into separate launches because compiling these variants exceeded the
  60 s launch rule.
- The count is per **program** and source set, not per material: SaveLab has 15 programs over 3813 rows (OP7.4 gate), so a
  SARP opt-in list would make at most about 15 variants per source set (**estimate**: one per program with an opted row).
- A source registered later reaches only variants compiled after it.

### 2.2 What an opted material pays where it does not blend

Read from `materialKernel.hlsli` (`MaterialsEvaluateFittedKernel`), `materialOverlay.hlsli` (`MaterialsHostOverlaySource`),
`terrain_overlay_source.hlsli` (`BrTerrainOverlaySource`), `ProgramRuntime::Add` and `materialProgramEvaluation.hlsli`:

| Cost | Who pays | Detail |
|---|---|---|
| Larger kernel, lower occupancy | Every pixel of **every object on the row**, opted or not | `MATERIALS_FORM_MAX_CLOSURES` grows by the source's closures, the fit loop takes overlay ops, and the source dispatch (for terrain: `TerrainSampleSurfaceHeight`, `TerrainEvaluateSurface` with the RVT, its direct layer fallback, stochastic texturing and parallax) is inlined into the kernel. OP7.4's gate measured the effect of code that is present but not run: the `blend` case composing over `demo.ground` ran `EvaluateMaterialGroups` 2.20-2.25 ms with the terrain source in its dispatch and 1.29 ms without. |
| Instance record lookup | Every pixel of every object on the row | `MaterialsOverlayLoadRecord` → `MaterialsFindInstanceRecord`: a linear-probe hash lookup in the per-instance table (`materialDynamicRecord.hlsli`). Objects that did not opt in find nothing and stop here. |
| **The whole source evaluation** | Every pixel of an **opted object**, in the band or not | `MaterialsHostOverlaySource` calls `MaterialsOverlayDispatch`, which evaluates the source's surface *and* its distance; only then does `MaterialsOverlayWeight` give `w`. For the terrain that is a height lattice sample, optionally the geometric height, and a full `TerrainEvaluateSurface`. There is no early exit on the band. Whether DXC sinks the evaluation under the `w > 0` branch was not checked (no DXIL inspected); the source is written so that it cannot, since distance and surface come out of one call. |
| Divergence | Waves holding both kinds of pixels | The endpoint test (`MaterialsComposeEndpoint`), the compose (`MaterialsComposeOverlay`) and the fit loop's longer op list are per lane; there is no wave-uniform skip. A wave with one composing lane runs the compose and the longer fit for all 32. |
| Record reservation | Every pixel of the variant's bin | `ProgramRuntime::Add` sizes `recordWords` by the largest overlay plan; a bin reserves `recordWords` for every pixel (`binBase + indexInBin × R`). A simple one-slab program reserves 0 bytes alone and 20 bytes as a compose variant. Writes do not grow: a `w = 0` pixel encodes the program's own form. **Estimate** of the reservation: SaveLab's frame is about 1.79 M pixels (the plan's 143 MB at 80 B per pixel); if opted rock rows covered 30% of it, 20 B each adds about 10.7 MB to a pool measured at up to 18 MB. A bin that does not fit stores its pixels as their simple projection (`materialProgramEvaluation.hlsli`), so this is a quality risk, not only memory. |

So the owner's understanding is **right**, and the cost is broader than stated: it reaches objects on an opted row that did
not opt in, and for opted objects the expensive part (the terrain's evaluation) runs everywhere, not only in the band.

Where it is **not** right: since OP7.4, materials whose rows never opt in pay nothing (`blend-off` 0.739/0.740 ms
against `blend-nosource` 0.752/0.746 ms; before OP7.4, with process-wide compose, 1.13/1.11 ms). And the up-front compile is
per program, not per material.

### 2.3 What a blending pixel pays

- In the demo `blend` case (a card at `w` = 0.5 over `demo.ground`): `EvaluateMaterialGroups` 1.29 ms without the terrain
  source registered, against 0.74 ms not composing. That is the compose step itself, with the cheapest source there is.
- With the terrain source: unmeasured. The statistical profiler never started in a scene with `demo.terrain`, which blocked the
  terrain-blend cost case.
- A composed pixel writes the composed record (11 words for `M_blend_rock`, 21 for `M_blend_layered`, OP7.4 fixture).

### 2.4 What it can express that the alternatives below cannot (or can only at extra cost)

- **Compose before the fit.** The program's unfitted closures and the source are fitted together with a plan made for that
  pair. The alternatives compose after the program's fit; they differ only when the composed surface is over budget.
- **The program's `blend.height`** read in the same kernel (`EvaluateBlend`). Elsewhere it must be stored or re-evaluated.
- **Composition in registers** for a consumer with no stored surface (forward, AVBOIT). Not used: W24 strips it.
- Physical correctness and "terrain under any material" are **not** unique to it: any approach that composes normal-form
  surfaces with `MixOver` and the fit has them.

### 2.5 Smaller defects found on the way

- The terrain source passes vertex colour 1 to `TerrainEvaluateSurface` (`terrain_overlay_source.hlsli`), and the terrain
  multiplies its albedo by vertex colour (`terrainCommon.hlsli`, `surface.albedo = rvtSample.albedo * vertexColor`). Skyrim's
  LAND vertex colours would be missing in the band, so it would not match the terrain next to it. W44's base heightfield
  for SARP should carry vertex colour too.
- The source samples the terrain at the point projected vertically. On slopes this is not the terrain point along the view;
  CS's `Δ` is along the view.
- W44 (no base surface for SARP terrain) and W46 (no RVT feedback from source samples) stand.

## 3. Alternative A: separate evaluation passes, composited

The family: evaluate each surface in its own pass, store it, then combine stored surfaces by a per-pixel weight.

### A1. An overlay buffer read by the program kernels

The terrain's surface is evaluated once per pixel that needs it into a per-pixel overlay buffer (as OP7.5's accumulation
target does for decals: one fitted slab, 64 B per pixel in `overlayLayers.hlsli`), and the opted programs' compose variants
read that buffer as a `Screen`-like source.

- Removes the terrain evaluation from the program kernels: the source becomes four texel loads (`MaterialsOverlayLayers`).
  The cost of the terrain code inlined into the kernel (§2.2) should mostly disappear (**expected**, to be measured).
- Keeps compose variants and everything in §2.1: compile at opt-in, the record reservation, the record lookup, divergence.
- Needs a pass that knows which pixels want the terrain before evaluation: the classification would have to compute the
  pixel's position and the band test, which it does not today (it reads the cluster and material slot only,
  `materials_classify.hlsli`).
- Rays: the buffer exists only at primary visibility; ray hits keep the in-kernel `Field` path.

A1 fixes the inlined terrain code's cost measured in §2.2 and nothing else.

### A2. Evaluate, then compose in a separate generic pass

1. Program bins evaluate and store as today, unchanged, with no compose step and no variant.
2. A list of candidate pixels is built (the pixels of rows with opted objects; §5.1).
3. A compose pass, one shader for all programs, runs over the list: for each pixel it computes the weight first, exits at
   `w = 0`, evaluates (or reads) the source, decodes the stored surface (`MaterialsDecodeSurface` already returns a
   `MaterialsForm` with the CPU's canonical node ids), applies `MaterialsComposeOverlay`, runs the fit ops of a plan read
   from a buffer, encodes (`MaterialsTreeFromForm`, `MaterialsEncodeTree`) into a record taken from the pool's tail
   (`surfaceRecordAllocation.hlsli`, the contributors' allocator), and rewrites the guide targets, header and offset.

Interaction with the normal form, the fit and the budget:

- One record per pixel, not two: the stored record is read and replaced; the source's surface lives in registers (or in an
  overlay buffer for `Screen` sources). No pixel needs two records at once in the pool.
- The fit is already an interpreter: `MaterialsFitApplyOp(f, op)` executes op words in a `[loop]`
  (`materialKernel.hlsli`, `surfaceFit.hlsli`). Plans are made on the CPU by `PlanOverlayFit(shape, sourceShape, op,
  budget)`. For A2 the CPU plans each program's **stored** (after-fit) shape against each source at program registration
  and uploads the ops to a buffer indexed by (program, source, operator, preset). No shader compile. The shape-only rule
  (§7.1: plans from shapes, never from weights) holds, so continuity holds.
- Within budget (the common case: a one- or two-closure program plus a one-slab terrain, at most 3 of 4 closures) the
  result is the exact `MixOver`, the same as today's. Over budget, the merge is chosen from the fitted program shape
  instead of the unfitted one: a different approximation, bounded by the same Merge tests.
- Endpoints stay exact: `w = 0` leaves the stored surface untouched (no write), `w = 1` (MixOver) stores the source alone.

Costs:

- Per frame, nothing opted: one indirect dispatch with zero groups and the classification's extra test (a row bit already
  loaded with the binding).
- An opted pixel outside the band: one list entry, the host's position reconstruction, one height lattice sample, exit.
  No effect on the program kernels' registers. (**Estimate**: of the order of a cheap full-screen pass over the opted
  pixels only.)
- A blending pixel: the source evaluation (as today), plus a decode and re-encode: reading the guide targets (36 B), header
  and record, and writing them again. **Estimate** from the plan's storage measurement (80 B per covered pixel adds 0.25 ms
  to SaveLab's deferred pass): about 200 B of extra traffic per composed pixel costs about 0.6 ms per full screen of
  composed pixels, so about 0.03 ms for a band covering 5% of the frame, before the terrain evaluation itself.
- Compiles: the compose pass, one pipeline per source set (the sources are the host's, known at startup, so the preprocess
  can build it). No compile at opt-in, ever.

Rays and the path tracer:

- Reflection hits are already binned and evaluated like pixels (`ReflectionHitEvaluatePass`), so the same compose pass can
  run over the hit list (`Field` sources only).
- The path tracer evaluates a hit in its program's hit group and hands a generic `MaterialsTree` back
  (`pathTracingProgram.hlsli`: `hit.tree = MaterialsTreeFromForm(form)`). The compose can run on that tree in shared code
  (`MaterialsFormFromTree`, compose, plan from the buffer, fit). Whether it lands in shared ray generation code or in every
  hit group depends on where `hit.tree` is consumed; to check.

Relation to OP7.5's `Screen` source: OP7.5 already builds the producer half of A (`materialOverlayAccumulate.hlsl`: decal
programs evaluated per layer into a per-pixel overlay target; `overlayLayers.hlsli` reads it). Its accumulation is itself a
parameter blend ("over", with the parameters lerped into one slab): a declared approximation inside the overlay, followed by
a physical `MixOver`/`LayerOver` into the base. If OP7.5 composes that target through compose variants, every row a decal
can land on must opt in and compile a variant, which does not fit decals, which can land anywhere. Composing it in A2's pass
fits: the accumulation already marks its pixels (coverage > 0).

## 4. Alternative B: direct blending into the stored material

The owner's version: a material evaluation writes with an alpha that blends into the material already at the pixel, as CS's
terrain draw does into its G-buffer.

### 4.1 What "blend" can mean here

Our pixel is not a set of linear G-buffer channels. It is guide targets (some encoded: the normal), a 4-byte header naming
the shape, and a packed record of closures, split presence words and payloads whose size depends on the shape (layout 7).

- **A linear blend of records is not meaningful.** Two pixels can have different closure counts and kinds; payload words
  are packed (octahedral normals, quantised parameters); `F0`, roughness and normals do not combine linearly in their
  encoded forms. Hardware blending cannot read the header to know what it is blending, and compute writes to the pool
  have no blend unit anyway.
- **A linear blend of the guide targets alone** is CS's blend: a parameter mix of one slab. It is meaningful only for a
  simple pixel (one slab, no record), as `Mix(…, Parameter)`. Principle 4 allows it as a named approximation. It is cheap,
  but it is not what we have now (MixOver keeps both closures side by side), lighting would no longer equal the area
  mixture, and every complex pixel would need the record path anyway.
- **Blend as composition**: the overlay's dispatch reads the stored surface, composes `MixOver(stored, overlay, α)`, refits
  and writes it back. That is A2's compose step run inside the overlay's own dispatch.

So in our storage model the owner's A and B are not two mechanisms. Both reduce to "read the stored surface, compose,
refit, write": A runs the overlay's evaluation in one pass and the compose in another; B fuses them.

### 4.2 Ordering, determinism, energy

- **Order:** `MixOver` chains are well defined in a fixed order: `MixOver(MixOver(s, a, w1), b, w2)` gives weights
  `(1 − w1)(1 − w2)`, `w1(1 − w2)`, `w2`. Two blend producers touching one pixel must run in a fixed order (separate
  dispatches, or one accumulation as OP7.5 does). Terrain over a mesh is one producer, so there is one order.
- **Determinism:** fixed dispatch order and one writer per pixel per dispatch make it deterministic. Records come from the
  tail allocator, whose offsets depend on atomics (D42's lesson: judge records, not offsets).
- **Energy:** `MixOver` is a convex combination; the fit's bounds apply. A parameter blend of guides keeps each parameter in
  range, so the result is a valid slab, but it is not the mixture's lighting.
- **Repeated refits:** each fused blend refits the stored surface. With several overlapping producers, refitting per layer
  accumulates merge error; one accumulation then one compose (OP7.5's shape) avoids it.

### 4.3 Costs and compiles

- Fused into the overlay's evaluation: the compose code is compiled into the **overlay's** pipeline (for terrain, the
  terrain source's pass; for a decal, the decal program's accumulation entry), not into every opted program. The compile
  count is the number of overlay producers, not the number of opted programs.
- Per-pixel cost: as A2 (§3), minus one dispatch.

## 5. Better options: the compose pass, and the CS look on top of it

### 5.1 The compose pass (A2 with the `Field` producer fused, i.e. B in normal-form terms)

One module-owned pass, after `EvaluateMaterialGroupsPass` and before tile classification (which reads headers):

| Step | Where | Notes |
|---|---|---|
| Candidate list | Classification (`materialClassify.hlsl` with the host's `materials_classify.hlsli`) | A pixel whose material row has an opted object (a bit in the row's binding record, which the classification already loads per pixel) is appended to a compose list, one atomic per wave. |
| Query | Host hook (as `MaterialsHostOverlayQuery` and OP7.5's `MaterialsHostResolveLayerPixel`) | Position, gradients, normal, pixel, depth; the module still knows no geometry. |
| Record and weight | Module | The instance's overlay record (or a per-instance bit in host data instead of the hash probe), then the source's **distance** and the policy's `w`. Exit at `w = 0`. Needs the source interface split in two: `Distance(q)` and `Surface(q)`. |
| Source surface | Generated dispatch, compiled into this one pass | `Field`: the terrain's `BrTerrainOverlaySource`. `Screen`: OP7.5's target. |
| Compose, fit, encode | Module | `MaterialsDecodeSurface` → `MaterialsComposeOverlay` → plan ops from a buffer → `MaterialsFitApplyOp` → encode into a tail record → guide targets, header, offset. Identity untouched. |
| `blend.height` | Program bins, optional | A program that exports `blend.height` writes it to a small target when its row is opted (a uniform branch on the row bit, no variant). Or drop it until a material needs it: CS has none. |

What it changes from today:

- No compose variants: `ComposeProgram`, `EnsureComposeVariant`, `RetargetRow`'s retargeting, `AppendOverlayDefines` per
  program, `MATERIALS_KERNEL_COMPOSE` in the kernel and the generated `kOverlayPlan*` tables go. The compiles at first opt-in, the
  split terrain-blend launches and the overlay dispatch's inlined source code go with them.
- Opt-in is data. Toggling it, or opting in a new program, compiles nothing.
- Programs that never compose and opted pixels outside the band pay no kernel cost.

### 5.2 Weight policies needed for CS

- `viewDepth`: `w_terrain = saturate(Δ / b)`, `Δ` the distance from the sample to the terrain surface along the view ray.
  With the terrain's base height `h` and normal `n` at the sample (already returned by `TerrainSampleSurfaceHeight`),
  `Δ = (h − P.y) n.y / |n · V|` for a locally planar terrain (the vertical depth below a plane, measured along `V`). Exact
  on flat ground, approximate on curved terrain within one band.
- The existing `height` policy stays for the band-above look.

### 5.3 The CS look: terrain over the buried mesh

The compose pass above can produce either look; the CS look also needs the buried skirt to be visible. Two ways:

**CS-1, the depth push (CS's own mechanism).** Terrain rows within a near distance raster into the primary visibility with
their depth pushed back by the band (a host raster flag; since OP7.3 the hit-group contribution and raster flags are host
hooks, and CLod names no terrain). Buried mesh parts within the band win the visibility buffer and are evaluated by their
own programs. The compose pass composes the terrain into them with `viewDepth`, and the host writes the terrain-surface
depth for those pixels and the true depth for pushed terrain pixels. That depth is what CS's blended depth is: lighting,
shadows, SSR, AO and fog then work at the visible surface, which is CS's shadow-position fix for free. Notes:
- Our evaluation writes no depth today (`MaterialWriteSurfaceTargets` writes guides, motion, header, offset). Downstream
  passes derive position from the visibility depth. CS-1 needs a resolved scene depth the host owns, or a rewrite of the
  depth bits of the 64-bit visibility word for these pixels. This is the main cost of CS-1 and must be checked first.
- No second terrain depth draw and no depth-blend pass: `Δ` comes from the field.
- The HZB built from the pushed depth is conservative by the band near the camera; occlusion culling loses a little.
- The path tracer and reflections do not see the push. To agree, a terrain hit near opted instances would trace a short
  continuation ray (length about `b / |n · V|`) against opted instances only, and compose as raster does. CS itself has no
  ray equivalent.

**CS-2, a second visibility layer.** Opted meshes raster again into a "behind" layer, keeping fragments behind the primary
depth by at most the band; those pixels are evaluated by their programs (the same bins, the output sent to overlay storage
instead of the surface), and the compose pass composes the mesh into the terrain pixel with `1 − viewDepth`. The primary
depth is untouched. Cost: a second raster of opted geometry near the terrain (cluster culling against the terrain's
heights), a second classification, and overlay storage of a record per band pixel. More new work in CLod and the
classification than CS-1.

Both use the compose pass unchanged; they differ in how the second surface reaches the pixel. CS-1 is closer to CS and
smaller; CS-2 is cleaner for depth consumers.

## 6. Comparison

`C` is the current design. `A1` keeps compose variants but reads an overlay buffer. `P` is the compose pass (§5.1: A2 with
the Field producer fused, equivalently B with normal-form semantics). `Bp` is the literal parameter blend into guide
targets. The CS look (CS-1 or CS-2) is an addition to `P`, rated in the last column.

| | C (today) | A1 | P (recommended) | Bp | P + CS-1 |
|---|---|---|---|---|---|
| Image against CS | Mirror image (band above the contact) | Same as C | Either look, by policy | CS's blend math, wrong region unless with CS-1 | Same region, weight and lighting position as CS |
| Physical correctness | MixOver, fit before compose | As C | MixOver, fit after the program's fit (same within budget) | Parameter blend of one slab | As P |
| Opted material, pixel not blending | Larger kernel, hash probe, **full terrain evaluation**, larger record reservation; per lane | Larger kernel, probe, buffer read, reservation | List entry, position, one height sample, exit; no kernel cost | Producer's band test | As P, plus the pushed terrain's depth fixes |
| Blending pixel | In-kernel compose: `blend` case +0.55 ms over not composing with `demo.ground`; terrain unmeasured (the profiler did not start with `demo.terrain`) | As C minus the in-kernel terrain code | Source evaluation + decode/encode (**estimate** about 0.6 ms per full screen of composed pixels in traffic) | Cheapest: guide RMW only | As P |
| Materials that never opt in | Nothing (since OP7.4) | Nothing | Nothing | Nothing | Nothing (terrain rows: depth push near the camera) |
| Compiles | Per (program, source set): bins, Reyes/voxel, ray hit, PT library, at first opt-in | As C | One compose pipeline per source set, at startup; none at opt-in | One producer pipeline | As P |
| Late source registration | New variants for rows opting into it | As C | Rebuild one compose pipeline | Rebuild one producer | As P |
| Rays and path tracer | Field sources in every ray-hit variant and PT hit group | Rays as C | Reflection hits through the same pass; PT in shared code on `hit.tree` | Primary only | Needs a continuation ray in the PT to agree |
| Size from today | Built | Medium: buffer producer + variant reads | Medium: compose pass, classification list, plan buffer, source split, PT hook; deletes the variant machinery | Small, but a second, non-physical path | P plus host raster flag and depth resolve |
| Module boundaries (OD20-OD29) | Holds; terrain source HLSL in BR | Holds | Holds: the module owns decode/compose/fit/encode and the pass; the host resolves pixels and owns the source HLSL; the terrain module links nothing new | Holds | Depth push and depth resolve are host and CLod-host hooks |
| OP8 (contributed providers and sources) | Each contributed source multiplies compose variants | As C | A contributed source joins one pipeline | Per producer | As P |
| OP9 (SARP list, land, decals) | SARP opt-ins compile variants on first use unless the preprocess learns the list | As C | SARP's list is data; SARP decals use the Screen path | Possible for simple pixels only | As P |

## 7. Recommendation

Build the **compose pass** (`P`), keep the semantics and the CPU side of OP7.1-OP7.4, delete the compose variants, and add
the CS look as a policy plus CS-1 once the owner has seen both looks.

Why: it is the only option that removes all three of the owner's costs at once (no compile at opt-in, no cost to opted
pixels outside the band, no cost to programs that never opt in), it serves decals (OP7.5) and terrain with one mechanism,
it keeps the normal form's guarantees, and it is the only one in which CS's look (CS-1) and our band-above look are both
just policies. In-kernel composition's one real advantage, compose-before-fit, matters only for over-budget composed
surfaces and is bounded by the same Merge tests.

### 7.1 Staged plan

| Stage | Do | Keep, change, delete |
|---|---|---|
| R0 (now, within OP7.5) | Have OP7.5 compose its `Screen` target through the new pass rather than through compose variants, or at least not make decals depend on per-row variants. Fix the statistical profiler never starting in a scene with `demo.terrain`. | Keep OP7.5's accumulation (`materialOverlayAccumulate.hlsl`, `overlayLayers.hlsli`). |
| R1 | Split the source interface into `Distance` and `Surface`. In the current kernel, compute `w` first and evaluate the surface only where `w > 0`. A small change that also gives measurement M2 below. | Change `MaterialsOverlayDispatch`, `BrTerrainOverlaySource`, `MaterialsOverlayPlane`. |
| R2 | The compose pass: classification list, host resolve hook, plan buffer from `PlanOverlayFit` on each program's stored shape, tail records, re-encode. Reflection hits through it. | Keep `surfaceCompose.hlsli`, `surfaceFit.hlsli`, policies, registry, `OverlayWeight`, the §7.1 tests (rerun against the pass). |
| R3 | Delete compose variants: `ComposeProgram`, `EnsureComposeVariant`, `RetargetRow`'s retargeting and `CopyInstance` use for it, `AppendOverlayDefines`, `MATERIALS_KERNEL_COMPOSE`, `kOverlayPlan*` generation, `m_composeRows`' variant role. PT composes on `hit.tree` in shared code. | Delete. |
| R4 | `viewDepth` policy; the terrain source with vertex colour (and W44's base heightfield carrying it). Demo: render band-above and a path traced CS-style continuation side by side for the owner. | Add. |
| R5 (if the owner picks the CS look) | CS-1: terrain depth push near the camera as a host raster flag; the host's resolved scene depth; composed pixels light at the terrain surface; opt-out per object if the owner wants CS's default; PT continuation ray. | Add; `terrain-blend-cs` scenarios redefined to CS's region. |

### 7.2 Measurements that would confirm it (for the orchestrator to schedule)

All in the demo with `demo.terrain` unless noted; statistical profiler only.

1. **M1:** the profiler made to start in a scene with `demo.terrain`, then the current design's terrain-blend cost case: `EvaluateMaterialGroups` with the spheres opted in
   against not opted.
2. **M2 (after R1):** the same case with the source evaluated only where `w > 0`. The difference from M1 is what opted
   non-blending pixels pay for the unconditional terrain evaluation.
3. **M3 (after R2):** `EvaluateMaterialGroups` plus the compose pass against M1. Expected: evaluation equal to the
   not-opted run, the compose pass proportional to the composed pixels. Report time per composed pixel.
4. **M4:** images: `terrain-blend` and `blend` endpoints exact, raster against path traced within the blend tolerance, and
   `M_blend_layered` (the over-budget fixture) compared between C and P.
5. **M5:** SaveLab census and terrain poses with the source registered and nothing opted: within 3%, 0 compiles; then an
   opt-in toggled at run time: 0 compiles.
6. **M6:** record pool bytes with rows opted, C against P (§2.2's reservation estimate).
7. **M7 (R5):** CS-1 against band-above on the demo terrain, and SaveLab's HZB culling counts with the terrain pushed.

## 8. Open questions for the owner

1. **Which look?** CS's (terrain fades over the mesh's buried skirt, mesh above ground untouched) or ours (terrain material
   creeps up the mesh above the contact), or both as policies? Today's `blend-cs` scenarios show ours.
2. **Opt-in or opt-out?** CS blends every lit object except flagged ones. With the compose pass either is data.
3. **Accept compose-after-fit?** It equals today's result within budget and differs, within the Merge bounds, when the
   composed surface is over budget.
4. **`blend.height`:** keep it (program bins write it for opted rows) or drop it until a material needs it? CS has none.
5. **Rays:** must reflections and the path tracer show the CS look (a continuation ray per terrain hit near opted
   instances), or is raster-only acceptable, as in CS?
6. **CS-1 or CS-2?** The depth push changes the primary visibility of terrain rows near the camera and needs a host-owned
   scene depth; the second layer leaves visibility alone but costs a second raster of opted geometry.
7. **OP7.5:** should decals compose through the new pass from the start (R0), given that per-row variants do not fit
   decals?
8. **The near limit:** keep CS's 1024 units as a source parameter, or blend at every distance?

## 9. The owner's answers (2026-12-14)

Every recommendation was accepted. Recorded in Materials_Overhaul_Plan.md §13 ("Blend approach").

| # | Question (§8) | Answer |
|---|---|---|
| 1 | Which look | Both become policies; CS's look is the target. |
| 2 | Opt-in or opt-out | A per-object setting, defaulting to CS's opt-out. |
| 3 | Compose-after-fit | Accepted. |
| 4 | `blend.height` | Dropped until a material needs it. |
| 5 | Rays | Raster only for now; the path tracer's continuation ray comes later. |
| 6 | CS-1 or CS-2 | CS-1: the terrain's depth pushed back near the camera through a host raster flag, and a host-owned scene depth. |
| 7 | OP7.5's decals | Compose through the new generic compose pass from the start (R0). |
| 8 | The near limit | A source parameter, default 1024 units. |

**Plan.** R0 went into OP7.5: decals compose through `Stage::Compose` (`materialOverlayCompose.hlsl`), with plans as data
(`Materials/ComposePlans.h`), tail records, and no per-row variant or `Screen` source in the program kernels; every primary
pixel in a decal's box receives it. R1-R5 are a new stage, OP7.6, between OP7.5 and OP8; its gate is §7.2's M1-M7. M1 was
measured in OP7.5 once the profiler started in that scene (the hang was a race in its readiness check, not the terrain):
`EvaluateMaterialGroups` 6.525 ms with nothing opted against 9.745 ms with the two spheres opted (+3.22 ms, +49%).
