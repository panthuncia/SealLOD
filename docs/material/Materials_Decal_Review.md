# Decals: does OP7.5's design fit how decals are used?

Review of 2026-12-14. Read-only: nothing was built or run. Sources: the OP7.5 design (Materials_Overhaul_Plan.md §7, §11.2
OP7.5/OP7.6, §13 OD32 and "Blend approach", §17 OP7.5; Materials_Cutover.md's overlay rows;
Materials_Blend_Approach_Study.md), the code as it stands in the working tree (which already carries part of OP7.6: compose
lists, the layer pass's box test before the fetch), SARP's import and capture code, and Community Shaders' `org_integration`
branch at commit 4a4b9e8 (2026-12-14), read as data from a shallow clone. CS paths below are relative to that repository.
Statements marked **(Skyrim knowledge)** are not confirmed in any source read here.

## 0. Answer in brief

- **The owner's claim holds for opaque and alpha-tested decals, which are the majority of Skyrim's decals by draw count.**
  CS measured Whiterun's exterior at about 140 opaque (alpha-tested) decal draws per frame against about 58 blended ones
  (Dragonsreach 17 against 13). None of Skyrim's Lighting-shader decals writes a subset of the G-buffer: opaque ones replace
  every target. Such a decal can be ordinary visibility-buffer geometry with its own material. It needs a **depth nudge and
  an order priority in the visibility key**, applied in the rasterisers' shaders (the visibility raster has no depth buffer,
  so no pipeline depth bias applies). It also needs no shadow casting and an opt-out from terrain blending. The coverage
  classes cover its edges.
- **Blended decals are not rare**: about 30% of Whiterun's decal draws, 43% of Dragonsreach's. Most of them (40.7 of 58) are
  blended *and* alpha-tested, so only their edge blends. The owner's 2026-12-14 option is to draw them as forward materials
  through AVBOIT, as SARP already draws every blended program. That is correct enough. For an alpha blend, forward is
  exactly `MixOver` at the radiance level: the lit decal mixed linearly with the lit base. What it loses is only what the
  forward lighting lacks: stochastic DI, RT/SSR reflections and AO on the decal's own pixels. It costs work in proportion to
  the decal's pixels, against OP7.5's full-screen pass per decal. AVBOIT's colour throughput also expresses Skyrim's
  multiplicative blood (DestColor/InvSrcAlpha) as tinted transmittance, which the compose pass's `MixOver`/`LayerOver`
  cannot express.
- **Under the owner's scope rule, the compose pass is for deferred surfaces that must blend (terrain), and decals do not
  need it.** Recommendation: **delete OP7.5's screen overlay** (the accumulation pass, the 64 B/pixel target, the
  per-decal full-screen dispatch, the layer API, `material.decal`, the C# binding and the `decals` fixture). **Keep the
  compose pass** for OP7.6's `Field` sources. Ask OP7.6 to stop extending the screen path (the layer pass's box test before the fetch and the screen
  compose list are in progress in the working tree).
- **The path tracer is the strongest argument.** SARP defaults to the path tracer (project notes, 2026-12-07; confirm).
  OP7.5's decals are invisible there (`decals-pt` at w = 1 equals "none"). Decals as geometry are in the acceleration
  structure, so the path tracer sees them, apart from exact depth ties (§2.1).

## 1. Taxonomy: what Skyrim and CS draw

### 1.1 How CS draws decals (the fork's ORG path)

CS's Drawcall Limit Fix (DCLF) draws every decal itself on the ORG graph (DXVK device), in three **decal groups** after the
opaque draws, inside the deferred pass, into CS's G-buffer:

| Group | Engine source | Depth | Blend | Files |
|---|---|---|---|---|
| 1 opaque | Lighting/Effect pass hint 2: `kDecal\|kDynamicDecal` with no blending alpha property and material alpha 1 | Depth test and write in a decal depth pre-pass (alpha test in the depth variant), so host fragments under the decal fail the colour pass's EQUAL test | none; every target written (state `[0][0][10][0]`: blending off, mask F) | `src/Features/DrawcallLimitFix/Core/Shading/LightingDescriptors.cpp` `DeriveDecalGroup` (l. 287-330); `Core/Gpu/Pipelines/MainPipelines.cpp` l. 705-770; `docs/development/skyrim-engine-notes.md` "Decals" (l. 470) |
| 2 blended | hint 3: material alpha < 1 or the alpha property blends | test only, LESS_EQUAL, no write | the engine's state: SrcAlpha/InvSrcAlpha on **all eight targets** (`src/Deferred.cpp` `OverrideBlendStates`, l. 612-675) | same |
| 3 layers | hint 12: a `BSMultiIndexTriShape`'s second pass | LESS_EQUAL, writes | as opaque | `Features/Decals/Decals.h`, `DecalsFeature.cpp` |

Common to all three:

- **Depth.** The engine's bias modes apply: 6/10 hold `DepthBias -1, SlopeScaledDepthBias -0.65`, and interiors (7/11)
  hold none. On top of that, a vertex-stage **nudge** moves the clip position toward the eye by 2^-20 of the depth range,
  or by 4 float steps where that is more (`package/Shaders/Common/DCLFObjects.hlsli` `DCLFDecalNudged`, l. 374-395). The
  nudge exists because of exact depth ties in content: an interior floor's `AlphaMoss` sub-shapes share their host's
  vertices.
- **Order.** Overlapping decals keep the engine's order, which DCLF rebuilds from the scene mirror
  (`Features/Decals/DecalOrder.cpp`). Without it they flicker.
- **Occlusion.** A decal is an occludee only. It never enters the Z pre-pass or the HZB.
- **What a blended decal writes.** Every target takes `alpha` (`package/Shaders/Lighting.hlsl` l. 4316-4383). Normal and
  gloss blend **stochastically**: `NormalGlossiness.w = (noise^2 < alpha) ? 1 : 0`, so a pixel takes the decal's normal or
  keeps the host's, with no lerp. An *additive-lighting* decal (weapon blood sheen) keeps the host's normal and gloss
  (`stochasticBlend = 0`).
- **Effect-shader decals** (`BSEffectShaderProperty` with the decal flags) draw in the same groups with the `Deferred`
  effect permutation. Their blend modes include additive and **multiplicative** (`MultBlendDecal`: DestColor/InvSrcAlpha;
  `Features/Effects/EffectDescriptors.cpp` l. 87-93, l. 137-142; `package/Shaders/Effect.hlsl` l. 1606).

CS does not use the Materials module or BasicRenderer's visibility buffer for any of this. Its decals are geometry the
engine hands it. None of them is a projected box.

### 1.2 The kinds

| Kind | How Skyrim makes it | How CS draws it | What it writes | How common |
|---|---|---|---|---|
| **Opaque / alpha-tested decal geometry** | Decal-flagged shapes inside NIFs (moss, dirt, cracks, signs); the depth bias holds them on their host | Group 1 | Every G-buffer target, no blending. Alpha test only at the edge | Whiterun ext. ~137.5 draws/frame (+ a few with z-write); Dragonsreach 17 (`skyrim-engine-notes.md` l. 516-518) |
| **Blended + alpha-tested** | Same shapes with an `NiAlphaProperty` that both blends and tests (typical decal flags **(Skyrim knowledge)**) | Group 2 | Every target by alpha; normal/gloss stochastic; the test removes the transparent part, so only the soft edge blends | Whiterun 40.7 draws/frame |
| **Blended only** | Fading or soft decals | Group 2 | As above, over the whole decal | Whiterun 11.8 + 5.9 draws/frame; Dragonsreach 13 for both blended kinds together |
| **Projected world decals** (impacts, blood splatter, placed texture-set decals) | `BSTempEffectSimpleDecal`: the engine **clips receiver triangles into a new `BSTriShape`** under the reference's `BGSDecalNode` and fades it over its last second (`skyrim-engine-notes.md` l. 2181-2184; `src/TruePBR.cpp` l. 1691) | Group 1 or 2 by its alpha property; PBR texture sets get a PBR material (TruePBR) | As its group | Gameplay-driven (combat); placed decals per cell **(Skyrim knowledge)** |
| **Skinned decals** (blood on actors) | `BSTempEffectGeometryDecal`: a `BSSkinnedDecalTriShape` sharing the actor's skin, effect shader, **multiplicative** blend, faded by material alpha (`skyrim-engine-notes.md` l. 2165-2178) | Group 2, a slot per skin partition | Multiplies RT0 (lit colour) | Gameplay-driven |
| **Effect-shader decals** (scorches, runes) | Effect property with the decal flags | Groups 1/2, `Deferred` permutation | Unlit; additive or multiplicative onto colour | Not counted |
| **Screen-space box decals** (deferred/DBuffer style) | **None.** Skyrim has no screen-space decals; even its projected decals are generated geometry | - | - | 0 |

No Skyrim or CS decal writes a masked subset of channels (albedo but not normal, say). The only "keep what is below"
behaviours are blending itself, the multiplicative blend, and the additive-lighting decal that keeps the host's normal.

### 1.3 How SARP draws them today

- **Static (preprocessed NIF):** `ApplyBrniflyMaterialMetadata` (`USDMaterialConversion.cpp` l. 1035-1079) reads
  `kDecal`/`kDynamicDecal` (shaderFlags1 bits 26/27) into `brniflyDecal`/`brniflyDynamicDecal`. An alpha test wins over
  blending (`BLEND_STATE_MASK`), so **blended + tested decals are already drawn as alpha-tested visibility-buffer
  geometry**. Blended-only ones become `BLEND_STATE_BLEND` and draw through AVBOIT. The decal flags do one thing only:
  decal meshes with vertex alpha and a mask are **skipped altogether** ("Temporarily skipping BRNifly vertex-alpha overlay
  mesh", `USDGeometryConversion.cpp` l. 601-604, 674-679, 1624-1672). There is no depth bias, no nudge, no priority and no
  shadow opt-out.
- **Live (protocol):** `MATERIAL_BINDING_DECAL` exists (`SceneProtocol.h` l. 93) and `MaterialBridge.h` l. 760 maps it,
  but `src/SkyrimPlugin/` never sets it. Projected, skinned and placed decals are not captured (OD32's premise is right).

## 2. The owner's claim, tested

> "Most decals are going to be opaque, and can be in the visibility buffer instead of the blend pass, making them invisible to
> the blending system."

### 2.1 Winning a coplanar depth

The visibility raster writes `InterlockedMin(PackVisKey(linearDepth, cluster, tri))` into a UAV, with **no depth target**
(`Plugins/ClusterLOD/shaders/visibilityOutput.hlsl` l. 64-67; `CLodRasterPipelines.cpp` l. 128-131). The key is 31 bits of
linear float depth, 26 of cluster and 7 of triangle (`visibilityPacking.hlsli`). Consequences:

- A pipeline depth bias (the RHI has one, `PipelineLibrary.cpp` l. 171) does nothing here. The bias must change the depth
  **before `PackVisKey`**, in every writer: the hardware raster's `visibilityOutput.hlsl`, `softwareRaster.hlsl` l. 499,
  `reyesPatchRaster.hlsl` and `voxelSoftwareRaster.hlsl`. The natural carrier is a raster-bucket trait ("decal", beside
  `CLodRasterBucketTraitAlphaTest`), so ordinary buckets pay nothing.
- **Exact ties** (CS's `AlphaMoss` case) resolve by the lower cluster index, and visible-cluster indices are compaction
  order, which changes from frame to frame. Without a nudge they flicker.
- **Precision is not the problem.** Linear float depth keeps about 2^-22 relative, far better than D24, so a small relative
  nudge (CS's 2^-20 of depth) wins real ties at any distance.
- **LOD is the problem.** CLod simplifies the host and the decal separately. A coarse host cluster can rise above its decal
  by up to its geometric error, about a pixel's footprint (on the order of 1e-3 times the depth at 1080p and 60° FOV). CS
  has no such problem, because Skyrim's hosts keep full detail near the camera. Options, cheapest first: a nudge with a
  slope or footprint term, as CS's slope bias covers grazing views; a decal's LOD floored at full detail (decal meshes are
  small); or both. **This is the one real correctness risk of the claim.** OP7.5's box decals avoid it, because they
  project onto whatever surface is visible.
- **Order between overlapping decals:** a few priority steps added to the nudge (priority × one step), from the engine's
  order (CS rebuilds it in `DecalOrder.cpp`; SARP would carry it in the protocol).
- **Reyes:** a displaced host can rise above a decal by up to its displacement. Neither design handles this today: W51
  makes OP7.5's decals skip Reyes patches too. A decal over a displacing host needs a nudge of at least
  `geometricDisplacementMax`, or no displacement under decals.
- **Path tracer and reflections:** decal geometry is in the TLAS like any mesh. Class-2 masks bake to OMMs, and
  `CLodRtTriangleIsTransparentAt` tests the coverage. A physical gap wins. An exact tie is undefined (whichever triangle
  traversal commits). The fix that serves raster and rays alike is a small offset along the normal at import or
  generation, for decals flagged as tied, with the raster nudge on top. The path tracer has no LOD-error problem beyond
  raster's, because it traces the same CLAS LOD.
- **HZB and shadows:** a decal in the visibility buffer is part of the HZB. It sits in front of its host by the nudge, so it
  occludes no more than the host does, which is harmless. Decals should not cast into the VSM (CS keeps them out of
  shadows), and should be opted out of terrain blending (CS: "a decal or layer is always `Ineligible::Held`").

### 2.2 Partial channel writes

A visibility-buffer pixel names one cluster, so the decal replaces the host's surface entirely, and the host is not
evaluated. Keeping the host's normal under a decal's albedo (UE's DBuffer style) needs the host's surface, and that is
where a compose step would be genuinely needed. **Skyrim content has no such decal** (§1.2): opaque Lighting decals
replace every target in CS (blend off, mask F). Its only "keep what is below" cases are blends, covered in §3. So partial
writes are not a reason to keep the screen overlay for CS or SARP. If authored PBR decals ever need them, they belong in a
geometry-driven variant (§4.3), not a box path.

### 2.3 Coverage edges

Opaque decals are alpha-tested: class 1 (one channel against a cutoff), or class 2 baked to a mask and an OMM. Vertex alpha
times texture alpha (a common decal fade **(Skyrim knowledge)**) is not UV-static, so it is **class 3**: programmable
coverage, with raster bins and any-hit (OP6.3, built). SARP's importer drops exactly these meshes today (§1.3). With class
3 they can draw. A hashed (stochastic) cutoff, as CS uses for its normals, would also be class 3. It is an option for soft
edges (§3.1).

### 2.4 Verdict

| | Holds? | Needs |
|---|---|---|
| Opaque / alpha-tested decal geometry in the visibility buffer, invisible to blending | **Yes**, and cheaper than any compose path: the decal's program runs once per pixel, and the host's fragments are rasterised but never evaluated | The decal raster trait (nudge + priority), no shadow casting, terrain-blend opt-out, and an LOD floor or footprint nudge |
| "Most decals are opaque" | **Yes by count** (Whiterun ~70%, Dragonsreach ~57%), **and ~90%** if blended + tested decals keep SARP's current alpha test | A census of SARP's own content (§5, S0) |
| "The only ones that need to blend are alpha-blended decals, which I haven't encountered" | **No.** Blended decals are about a third of draws in Whiterun. Multiplicative skinned blood occurs in every fight. The blended-only part (~18 draws/frame in Whiterun) and blood are the ones that cannot be made opaque | §3 |
| Decals that change some channels and keep others | Not present in Skyrim content | Nothing now |

## 3. Blended decals: three routes

### 3.1 Forward through AVBOIT (the owner's option of 2026-12-14)

**How they draw.** A program whose alpha mode is `Blend` and which does not displace is forward-eligible
(`BrMaterialPrograms.cpp` l. 771-786). It gets its own raster buckets, one unskinned and one skinned, keyed by its slot.
Its occupancy, capture and shading pipelines run its kernel in AVBOIT's pixel shaders (`BrMaterialPrograms.h` l. 94-104;
OP5 stages 6/6c; `Plugins/ClusterLOD/shaders/AVBOITShade.hlsl`). SARP's blended-only decals already take this path
(§1.3). A decal adds only the decal trait:

- **Depth.** AVBOIT shading rejects a fragment **with `linearDepth >= opaqueDepth`** (`AVBOITShade.hlsl` l. 63) and tests
  `LESS_EQUAL` against the D32 copy of the opaque depth (`CLodRasterPipelines.cpp` l. 175-178). A decal exactly on its host
  fails one or both at random. The same nudge as in §2.1 fixes it, applied to `input.linearDepth` and, for the hardware
  test, as pipeline depth bias on the decal buckets.
- **Order.** AVBOIT is order-independent and weights by depth. Overlapping coplanar blended decals mix without the engine's
  order. The priority steps of the nudge give them distinct depths, which AVBOIT then orders.
- Skinned blood decals use the skinned bucket. AVBOIT draws no Reyes patches and no voxels (A6), which does not matter for
  decals.

**What it loses against composing in the normal form.**

| Aspect | Forward/AVBOIT | Compose pass (`MixOver`) |
|---|---|---|
| Energy and the blend itself | AVBOIT composites `alpha × L_decal + (1 - alpha) × L_base` (per-channel throughput `Q`, premultiplied radiance, Cutover 6b). With the same lighting that is exactly `MixOver`, because a mix of closures is a mix of radiances. Energy is conserved by construction | `MixOver` of closures, then a refit. Equal within budget; a `Merge` approximation over budget (W52: a shape without a plan shows no decal) |
| Lighting position | At the decal's own surface, which is right, since it lies on its host | At the host pixel, which is the same thing |
| Lighting model | `ClodHostShadeSurface` → `lightFragmentSurface` (`clodHostShade.hlsli` l. 60): the classic light loop with the VSM and punctual flags and the active environment probe. **No stochastic DI, no RT/SSR reflections, no CORTAO on the decal's pixels.** The base under the decal keeps all of them. With raster + stochastic DI, the decal's shading can differ in brightness and shadowing from its neighbours. For a soft edge or a small blood splat that is minor. For a large blended-only decal it can show | Deferred lighting, stochastic DI, reflections and AO all see the composed surface |
| Multiplicative blend (skinned blood, `MultBlendDecal`) | **Expressible**: per-channel throughput `U` is a tinted transmittance with no added radiance, which is DestColor × src | **Not expressible**: `MixOver` and `LayerOver` have no multiply. It would need a new operator, or the decal as a tinted cover over the base (a `LayerOver` with absorption, which changes more than the albedo) |
| Additive decals | Radiance added with full throughput | `MixOver` cannot add; it needs an emission-only cover |
| Rays (reflections of the decal, the path tracer) | Blended geometry is in the TLAS. How rays treat a blend-mode program's opacity (a cutoff or stochastic) was **not confirmed** in this review. If it is a cutoff, a blended decal in the path tracer is a hard-edged mask: visible, but not blended | Primary visibility only. The path tracer shows nothing (W51; the `decals-pt` gate) |
| CS's look | Vanilla Skyrim's look (a forward lit blend). CS's deferred look differs only in that deferred effects see the decal | CS's look (G-buffer blend), with a physical mix instead of a parameter lerp |

**Cost.** Proportional to the decal's own pixels: occupancy, capture and shading over its triangles only. AVBOIT already runs
in any SARP frame with blended content, so a decal adds no fixed pass. For scale, the stage 6b gate measured the program
forward shade at 0.375 ms for a sheet filling the demo view. By comparison, OP7.5's compose route for one decal costs a full
render-extent dispatch for the layer (2.0 ms when the box fills the view), plus 1.44 ms of compose per full screen
of covered pixels (W57). It also costs a separate dispatch for every decal, so Whiterun's ~58 blended decals would be ~58
full-extent dispatches before any tile binning of the layers. Even with OP7.6's box test before the fetch, each such dispatch still
reads the depth of every pixel. **Forward is the cheaper path by a wide margin, and it scales with what is drawn.**

### 3.2 Hashed alpha in the visibility buffer

Treat blend alpha as a per-pixel stochastic cutoff (`noise < alpha`, class 3 coverage) and let TAA/DLSS resolve it. This is
CS's own trick for normals. It costs nothing extra: no pass, and full deferred lighting, DI, reflections and AO, in the path
tracer too (stochastic opacity is natural there). It is noisy under motion and wrong for multiplicative and additive
decals. It is a good fit for the **blended + tested** decals' soft edges (Whiterun's 40.7), which SARP renders hard-edged
today. It is an option, not a default.

### 3.3 The compose pass (OP7.5 as built)

This is the most expensive route (§3.1). It expresses only `MixOver`/`LayerOver`. It is primary-only, and it misses Reyes,
voxels, grass and hair (W51). It needs a separate full-extent dispatch per decal and a 64 B/pixel target (twice the
render extent of `uint4`: ~133 MB at 1080p, ~531 MB at 4K, `overlayLayers.hlsli`). Its one advantage is that deferred
lighting, DI and AO see the decal. Under the owner's scope rule that does not justify it for decals.

### 3.4 Choice

| Decal | Route |
|---|---|
| Opaque / alpha-tested | Visibility buffer (§2) |
| Blended + tested | Visibility buffer, alpha-tested as SARP does today; hashed alpha as an opt-in for soft edges (§3.2) |
| Blended only, multiplicative, additive, effect decals | Forward/AVBOIT with the decal trait (§3.1) |
| Anything that must blend in the G-buffer | Nothing in current content. If a case appears, a geometry-driven variant of the compose pass (§4.3), not boxes |

## 4. OP7.5 judged

### 4.1 Keep

- **The compose pass** (`materialOverlayCompose.hlsl`, `Stage::Compose`/`ComposeForm`): decode, compose, refit by plans as
  data (`ComposePlans.cpp`, `Materials/ComposePlans.h`), tail records. It is OP7.6's basis for `Field` sources (R2) and for
  terrain blending, which must stay deferred on virtualised geometry and must blend: the owner's scope rule.
- `surfaceCompose.hlsli`, `MixOver`/`LayerOver`, the §7.1 tests. They serve `Field` sources.
- W52, W56 and W57, and the compose plan table built with every program storage publication, remain as rows of the compose pass and move to OP7.6 (the `Field` path has the same issues).

### 4.2 Delete (no consumer, and every alternative is cheaper and shows in the path tracer)

| Item | Files | What it closes |
|---|---|---|
| Screen accumulation pass and its clear | `Plugins/Materials/shaders/materialOverlayAccumulate.hlsl`; `Stage::Overlay` in `MaterialEvaluation.cpp`/`.h`; `OverlayPipelineDesc` | The full-screen dispatch per decal and its 2.0 ms cost; the decal pipeline compiled when a decal is first set |
| The overlay target (64 B/pixel, 2x extent) and its reader | `include/overlayLayers.hlsli`; `res::OverlayTarget`; `MATERIALS_OVERLAY_TARGET*`; `BrMaterialOverlayLayersPresent` and the graph rebuild on the first and last layer | The render graph rebuilt on the first and last decal |
| The screen half of the compose pass | `ComposeScreenCS`, `MaterialsOverlayLayerClaim`, `MATERIALS_COMPOSE_LIST_SCREEN`, `MATERIALS_COMPOSE_SOURCE_SCREEN` (the field pass then composes one source, without the claim) | The whole-extent compose scan, for the screen overlay |
| Host layer resolve | `BasicRenderer/shaders/host/materials/materials_overlay_layer.hlsli`; `MATERIALS_HOST_OVERLAY_LAYER` in `materials_program_host.hlsli` | W51's decal part |
| The layer API | `MaterialOverlayLayer`, `MakeMaterialOverlayBox` (`BasicRenderer/Assets/MaterialOverlay.h`), `Renderer::SetMaterialOverlayLayer`, `MaterialManager`'s layer store, `material.decal` (`src/BasicRenderer.cpp`), the diagnostics lines | - |
| C# binding and fixture | `MaterialsApi.cs` `Decal`/`ClearDecal`/`DecalOperator`; `Scripting/Scenarios/Materials/Decals.cs`, `decal_programs.mtlx`; `MaterialBaselines.cs` `SLAB_DECAL_WEIGHT`; the gate's `decals`, `decals-pt` and the `decals` cost case (`scripts/materials_gate.py`, `check_decals`) | Decals in C# through a demo command, not an ABI entry |
| `OverlayDomain::Screen` | `Materials/OverlaySources.h`, `MATERIALS_OVERLAY_SCREEN` | `Screen` sources that register but compose nowhere |

The over-budget plan path that the `decals` fixture covered (the four-closure program) stays covered by `terrain-blend`'s
`M_blend_layered`, through the same pass.

**Timing.** OP7.6 is in progress, and its working-tree changes extend the screen path (`MATERIALS_HOST_LAYER_POSITION`,
the layer pass's box test before the fetch, the screen compose list). That work is spent on a path recommended for deletion. Do the
deletion inside OP7.6, before R2's lists are finalised, so R2 builds a field-only list.

### 4.3 If G-buffer decals are ever needed

Do not revive boxes. Rasterise the **decal's geometry**: Skyrim and CS supply geometry, and SARP would too. Write it into a
compact per-pixel overlay through hardware blend in draw order, which keeps order without a sort or a dispatch per decal,
and compose it with the kept compose pass as one more source. The cost scales with decal pixels. This also gives partial
channel writes if PBR-authored decals ever want them.

### 4.4 A minimal decal path that serves CS and SARP's OP9

1. **Decal raster trait** (CLod host trait + host defines): a nudge of `max(2^-20 × depth, n float steps)` plus a slope or
   footprint term, plus `priority × step`, before `PackVisKey`, in all four visibility writers. The same nudge in
   `AVBOITShade.hlsl`'s opaque test and as depth bias on decal AVBOIT buckets.
2. **Decal rows:** no shadow casting, opted out of terrain blending, an LOD floor for small decal meshes.
3. **Importer (SARP, OP9):** keep test over blend; draw vertex-alpha decals as class 3 instead of skipping them; set
   `MATERIAL_BINDING_DECAL` from the plugin (both sides in one commit, per SARP's protocol rule) and route it to the trait;
   carry engine order as the priority.
4. **Dynamic decals (OP9):** capture world decals (`BSTempEffectSimpleDecal`) and skinned blood
   (`BSTempEffectGeometryDecal`) as the engine's generated geometry, so no projection path is needed.
5. **CS:** while CS shades through D3D11 shaders on DXVK it needs nothing from us. Its decal ordering, bias and blend
   states stay its own. When it shades through Materials programs, its decals map one-to-one: group 1 to the visibility
   buffer with the trait; group 2 to forward/AVBOIT (or hashed alpha for tested ones); multiplicative and effect decals
   to AVBOIT throughput.

## 5. Recommendation and staged changes

**Recommendation.** Accept the owner's claim for opaque and tested decals, and the owner's forward option for blended
ones. Delete OP7.5's screen overlay and its API, binding and fixture. Keep the compose pass for terrain (OP7.6). Add the
small decal raster trait before SARP's decals arrive in OP9.

| Stage | Do | Cost | Gate |
|---|---|---|---|
| S0 | Census of SARP's content: decal-flagged shapes by alpha mode (test, blend + test, blend only, vertex alpha, effect with mult/add), from the preprocessed BRNifly metadata or `GameDataDump`; plus per-pose counts at SaveLab | Small, CPU only | Numbers to set the defaults |
| S1 (in OP7.6) | Delete §4.2's list; remove the screen region from R2's lists; update plan §7.2/§7.3 ("Decals use the same pass"), §12's DBuffer row, OD32's wording, and the screen path's Cutover rows (closed by removal) | Medium, mostly deletion | Every scenario except `decals*` unchanged; SaveLab unchanged; the compose pass's cost cases unchanged |
| S2 (before OP9) | §4.4 items 1-2 in CLod host hooks and BR; a demo fixture with a coplanar decal (exact tie and offset), overlapping decals with priorities, a blended decal in AVBOIT, a multiplicative decal, all raster and path traced | Small-medium | No flicker across frames (pick stability), decal visible at every LOD, path traced against raster within tolerance for offset decals |
| S3 (OP9) | §4.4 items 3-4 (SARP importer and protocol) | Content work | SaveLab decal census and picks |
| S4 (only if needed) | Hashed alpha for tested decals' edges, as an off-by-default option; a geometry-driven G-buffer decal (§4.3) only if a case appears that forward cannot serve | - | - |

## 6. Open questions for the owner

1. **Delete or freeze** the screen overlay (accumulation, target, API, binding, fixture)? Recommended: delete in OP7.6, and
   stop OP7.6's layer-pass box test and screen-list work now.
2. **Blended decals through forward/AVBOIT:** acceptable that their own pixels miss stochastic DI, RT/SSR reflections and
   AO (the base keeps them)? With SARP's default being the path tracer, is the raster difference secondary?
3. **Blended + tested decals** (the largest blended group): keep the hard alpha test (today), or hashed alpha for soft edges
   as an option?
4. **The LOD tie:** floor decal meshes at full detail, use a footprint nudge, or both? (It decides whether a far host can
   swallow its decal.)
5. **Exact ties in the path tracer:** offset tied decals along the normal at import (changes the geometry by a hair), or a
   decal-aware hit rule?
6. **OP9's dynamic decals:** capture the engine's generated geometry (recommended; no projection path), or projections,
   which would need a screen decal path again?
7. **Multiplicative skinned blood:** acceptable as AVBOIT tinted transmittance on the lit colour, the vanilla look?
8. **Not confirmed here:** how rays (reflections, the path tracer) treat a blend-mode program's opacity, as a cutoff or
   stochastically. It decides what blended decals look like in SARP's default mode.

**Answered 2026-12-14 (owner):** (1) delete the screen path, done in OP7.6a (S1: the accumulation pass, the screen
compose pass, the overlay target, `Renderer::SetMaterialOverlayLayer`, the `material.decal` command, the C# binding, the
`decals` scenarios and the `Screen` stages). (2) Blended decals
draw forward through AVBOIT; missing stochastic DI, reflections and AO on their own pixels is accepted for now. (3) Keep
the hard alpha test; hashed alpha later as an off-by-default option. (4) Both: decal meshes get an LOD floor at full
detail and a footprint-sized nudge. (5) Exact ties in the path tracer: offset along the normal at import. (6) Dynamic
decals: capture the engine's generated geometry. (7) Multiplicative blood as AVBOIT tinted transmittance is fine.
Question 8 stays open. S2 is planned as a stage after OP7.6b (plan §11.2); S0 and S3 wait for SARP work.
