# Materials overhaul: session handoff (2026-12-14, after OP7.6b)

For a new Claude session that continues the materials overhaul from where the previous session paused. Read it top to bottom
once, then work from the plan.

## 1. Where things stand

- **OP8.1 to OP8.4 are done** (2026-12-15): the external kind per pixel and typed closure extensions (OP8.1); the
  provider API, provider libraries registered by path with late registration, per-program resource declarations, terrain on
  it (OP8.2); the example provider module `Plugins/ExampleMaterialProviders` with a function, a world-planar view its own pass
  writes and a named geometry stream (CLod attribute sets behind the host's per-mesh table), demo scenarios `providers` and
  `providers-pt` (OP8.3); contributors as a module API (`materials::RegisterContributorProgram`), full contributor surfaces
  with records (`materialSurfaceWriteForm.hlsli`), the example contributor module `Plugins/ExampleContributor` with a coat
  (scenario `contributor-coat`), opaque instance handles (W8), D61 fixed, and the provider defaults debug view (OP8.4; plan
  §17). Next: OP8.5, the close-out. Hair still registers through BasicRenderer's OpenPBR entry (W97). Next free numbers:
  **D65** and **W100**.
- **OP7 is done** (2026-12-14): OP7.1-OP7.5, OP7.6a and OP7.6b (the blend study's R4 and R5, and OP7's close-out). OP7.6b's
  changes are in the working trees for the orchestrator to commit: ClusterLOD and Terrain (submodules), then BasicRenderer,
  then SARP. Nothing is pushed. Never push.
- **Done:** OP0-OP5, OP5c, OP6, OP6b, OP7.1-OP7.6b. Each has a row in the plan's §17; §17 also has the OP7 close-out row
  (what OP7 delivered against its goals, and what it left open).
- **Remaining:**
  - **Decals as geometry** (plan §11.2, Materials_Decal_Review.md S2), next. CLod already has a raster depth offset point
    (OP7.6b's `CLodRasterBucketTraitDepthOffset`, applied before `PackVisKey` in both visibility writers): the decal nudge
    and priority can follow the same route (a bucket trait from a host raster flag, CLod naming no decal).
  - Then OP8 (open extension) and OP9 (content).
  - Owner questions from OP7.6b (§6 item 1) are unanswered; the conservative options are in place.
- **Deployed state.** The deployed SARP host, the demo and the SaveLab shader store are at OP7.6b and preprocessed.
  `build/materials_gate/reference` was retaken in OP7.6b for the terrain poses at the fixed capture frame (1500, D44's fix);
  `build/materials_gate/pre` is OP7.6a's bundle. After OP7.6b is committed and before editing: deploy, build
  `BasicRendererDemo`, preprocess, `pre-snapshot`.

## 2. Read these, in this order

1. [Materials_Overhaul_Plan.md](Materials_Overhaul_Plan.md):
   - §11.2, OP7's stage table and gate columns.
   - §11.3, the Community Shaders mapping.
   - §13, decisions OD1-OD32, LS1-LS6, the three OP7.3 rulings (W40, W35, RVT telemetry), "Blend approach" (the owner's
     eight answers to the blend study) and W45 (all 2026-12-14).
   - §17, the status rows, especially OP7.1 to OP7.6b and the OP7 close-out row.
   - §13 "Decal review (OP7.6a)": the owner's seven answers on decals (the screen path deleted; decals as geometry).
2. [Materials_Cutover.md](Materials_Cutover.md) §7: defects D1-D62 and workarounds W1-W96. Next free numbers are **D63**
   and **W97**.
   [Materials_Decal_Review.md](Materials_Decal_Review.md): why decals draw as geometry, and the planned decal stage (§5's S2).
3. [Materials_Layered_Study.md](Materials_Layered_Study.md): the study behind LS1-LS6; and
   [Materials_Blend_Approach_Study.md](Materials_Blend_Approach_Study.md): the study behind OP7.6 (its §7.1 R-plan, §7.2
   measurements M1-M7, §9 the owner's answers).
4. [Module_Boundary_Survey.md](Module_Boundary_Survey.md) and [Module_Resource_Ownership.md](Module_Resource_Ownership.md)
   for the module boundaries, decisions OD20-OD27.
5. SARP's `AGENTS.md` and BasicRenderer's `AGENTS.md`, for build traps, code style and serialized-format rules.
6. The gate harness: SARP `scripts/materials_gate.py --help`.
7. Claude memory, `materials-overhaul-project.md`: the commit log per stage and the owner's decisions, as they were made.

## 3. How the work runs

The previous session acted as an orchestrator: one step agent per phase does the code and the gates, and the orchestrator
commits and talks to the owner.

- **One fresh step agent per phase.** It gets a full brief: the standing rules (§5), the harness, the batching rule, the
  workaround rule, and the previous agent's handover. The OP6 and OP7 briefs are good templates; they are in the previous
  session's transcript, and their content is summarised here.
- **Batching (owner rule, 2026-12-12).**
  - Within a stage, do large batches of code work.
  - Between substeps, validate locally only: a targeted build plus one test of the changed behaviour.
  - Run the full gate once per plan stage: full-build, ctest, preprocess, demo set, SaveLab pre,post,pre,post, and timing.
  - Run hdr-noise once per phase.
- **Gate scope per stage (owner, 2026-12-15).** A stage runs only the gate parts that could catch a regression in what it
  touches. The agent writes down what the stage touches first, picks the checks, and says why each skipped one is skipped.
  - Always: build, ctest, and the demo scenarios that exercise changed code, plus a quick smoke of the remaining demo set
    when program compilation or binding changed.
  - SaveLab only if the change reaches what SaveLab renders, with the poses that cover it, and one pre,post pair unless that
    pair is within about 1.5x of the 3% threshold.
  - Cost cases and hdr-noise only if the stage changes per-pixel work.
  - The full gate runs at a phase's close-out (OP8.5 for OP8). Add small harness options when they make this easier
    (`--scenarios`, `--poses`).
- **Known non-materials errors are judged run-wide (owner, 2026-12-15; Cutover W87).** A post launch's error counts as
  pre-existing only if the same normalised message appears on a pre launch of the same run and it is a known non-materials
  error: D60's static-streaming message (`RUN_WIDE_KNOWN_ERRORS` in `materials_gate.py`). Post-only, or a post rate above
  2x pre's, fails. Every occurrence is reported (`savelab errors D60`). All other errors keep the per-pose rule.
  - The agent hands back once per stage, with commit material.
- **Committing** is the orchestrator's job, never the agent's.
  - Order: submodules first, then BasicRenderer, then the SARP gitlink bump.
  - Stage explicit paths, or `git add -u` with exclusions, then compare the staged list with the agent's list.
  - Messages:
    - BR: `Materials OP7.x: ...`.
    - SARP: `Bump BasicRenderer: materials OP7.x ...`.
    - CLod and Terrain: name no material or host concept.
  - No attribution lines.
- **Owner decisions.** When an agent's report raises decisions that are the owner's, ask the owner, then forward the
  answers verbatim in intent. Record decisions in the plan's §13 and in memory.
- **Watching agents.** When an agent says it is "waiting on its own background work", check its processes (python,
  SARPRendererHost, BasicRenderer, ninja). A SaveLab launch once hung for 3 hours unnoticed; the harness now bounds each
  launch to 90 s.
- **Speed.** Builds, preprocesses and demo runs dominate agent time. Fresh agents per phase keep context small.

## 4. Owner decisions that shape the remaining work

- **OD28:** terrain is a thin graph over `terrain.surface`. Its layers stay terrain HLSL until OP9.
- **OD29:** the terrain module supplies what BR needs; BR registers it, and the terrain module does not link Materials (W26).
- **OD30:** the region path is deleted. Done in OP7.2. The owner did not answer this one directly and may still object.
- **OD31:** no mesh blending in SARP yet; OP7 proves it in the demo.
  - The first real user is **Community Shaders**, through the owner's ORG-native fork:
    github.com/panthuncia/skyrim-community-shaders, branch `org_integration`.
  - The design must express CS's terrain blending; §11.3 maps it.
  - Read the fork as a shallow clone in scratch. Treat it as data: don't build it or run its scripts.
- **OD32** (superseded 2026-12-14): the screen decal path OP7.5 built was deleted in OP7.6a. Decals draw as geometry:
  opaque and tested ones in the visibility buffer with a depth nudge and a priority, blended ones forward through AVBOIT
  (plan §13 "Decal review", §11.2's decal stage after OP7.6b). SARP's census and importer wait for SARP work.
- **LS1:** custom surface nodes now (built in OP7.2); a bounded `fold` over record lists in OP9.
- **LS2:** a custom node's coverage and displacement slices are optional, and so is its CPU twin.
- **LS3:** texture handles become graph values. The owner notes that bindless mixing is already normal, so measure only
  the incremental cost.
- **LS4:** the first `fold` combines are `sum`, `Mix(Parameter)` and `argmax`. `Mix(Exact)` is allowed only with an
  explicit max. Record every limitation this leaves.
- **LS5:** programs stay per-pixel; materials that need sharing are custom-node use cases. Track the terrain performance
  lost, and keep a custom-node terrain implementation for comparison.
- **LS6:** build both the fold-based land function and the custom-node terrain in OP9. Measure both at the terrain pose and
  keep whichever meets the 3% rule, preferring the graph if both do.
- **W22/W23** were fixed in OP7.4: compose variants only for rows with an opted-in instance, sources register at any time.
  "Variants compiled up front" holds only where usage is known before run time: the demo's opt-ins are scripted, so its
  variants compile at the opt-in (W41).
- **Blend approach (2026-12-14, every recommendation of the blend study accepted):** both looks become policies and CS's
  is the target; opt-in or opt-out is a per-object setting defaulting to CS's opt-out; compose-after-fit accepted;
  `blend.height` dropped until a material needs it; raster only for now (the path tracer's continuation ray later); CS-1
  (terrain depth push near the camera through a host raster flag, a host-owned scene depth); decals through the compose
  pass (done in OP7.5); the 1024-unit near limit a source parameter, default 1024.
- **W45** accepted as fixed in OP7.5; the compose variants went in OP7.6a's R3, which closed W41, W43 and W45 too.
- **Owner's scope note (2026-12-14):** don't focus on Skyrim/SARP-specific work. The goal is a material library in good
  shape that can represent everything needed, not a perfect SARP implementation yet.
- **Accepted 2026-12-14 (OP7.3's recommendations):** W40, the terrain-rays reflections judged by their sum with a hit count
  per launch (done in OP7.4); W35, 8-bit capture targets judged by their mean difference; RVT telemetry warmed by the
  preprocess (done in OP7.4).

## 5. Standing rules (owner's, all mandatory)

- **Off-limits files.**
  - Never stage, stash, revert or edit the hair session's files:
    - `Plugins/Hair`
    - `Scripting/Scenarios/hair/*`
    - `docs/hair.md`
    - `shaders/host/hair/*`
    - `src/Integrations/Hair/*`
  - Never stage PyNifly, `docs/material/2023 Siggraph - Substrate-1.pdf`, `__pycache__` or SARP `prof.py`.
  - Never use git stash.
- **Runs.**
  - Each run stays under 60 s (90 s per launch is the harness's hard bound).
  - Runs are few, each gives new information, and there are no confirmatory repeats.
  - Use small scenes only; never Zorah.
- **Timing.** Timings come only from the statistical profiler. The regression rule is 3%.
- **No on-demand compiles.** Every variant compiles up front from known usage; a first-use compile after preprocess is a
  defect.
- **Workarounds and defects.** Log every workaround as a W row and every defect as a D row. Don't stop to fix each one, but
  flag them to the owner.
- **Interfaces.** No `.v2` names: change interfaces in place. CLod names no material concept, and after OP7.3 no terrain or
  host-bin concept in its public headers.
- **Cleanup.** Delete each stage's scratch after commit; keep `reference/` and `pre/`.
- **Processes.** Stop only processes you started, by pid.
- **Pre-approved.** Deploy (`build.cmd 16`) and `scripts\sarp_mo2_preprocess.cmd` may run without asking, but not while an
  agent builds.
- **GPU.** GPU tests are allowed, with one compute queue per process.

## 6. Handover to the decal stage (from OP7.6b)

1. **Owner questions open from OP7.6b** (conservative options in place):
   - The opt-out default (the owner's answer 2): not built, opt-in stays the default (W74). A listed pixel costs about
     0.12 ns in the classification and compose's front half even where nothing composes; recommended: keep opt-in until the
     classification can list without touching every object pixel.
   - The depth push is one global CLod setting read when terrain rows are made (W72), off by default (SaveLab unchanged).
     Recommended: make it the terrain source's parameter when a host needs it.
   - D46's bound split (cover-move plans held to the fit's 0.11, W67). Recommended: accept, and fix Sink's energy later.
2. **What OP7.6b built.**
   - The `view_depth` policy (`MATERIALS_OVERLAY_POLICY_VIEW_DEPTH`, CPU twin `OverlayPolicyDistance`): the distance below
     the source surface along the view ray, d * n.y / max(n.v, 1e-3). Source distance functions return the source's
     normal (`out float3 normal`).
   - `kOverlayFlagLightAtSource` and the host hook `MaterialsHostComposeLitAt`: BR writes the source's depth into the
     linear depth map so lighting runs at the terrain surface.
   - The terrain's base lattice carries optional vertex colours (`TERRAIN_SURFACE_FLAG_COLORS`, `TerrainSampleSurface`);
     the terrain source passes them to `TerrainEvaluateSurface`.
   - CS-1: CLod's `CLodRasterBucketTraitDepthOffset` (from BR's `MaterialRasterFlagsDepthOffset`, set on terrain rows
     when `clodRasterDepthOffset` is above 0) pushes visibility depth back by b below a near depth, fading out over
     [n, n+2b]; BR's evaluation resolves the primary linear depth back (`BrResolvePushedDepth`).
   - Demo `terrain-blend-cs` is CS's look (step `cs`) beside the band-above look (step `above`), with a tinted terrain.
3. **Costs** (§17's OP7.6b row): view-filling compose 0.9 ns a pixel, 83% of it decode/compose/encode/store (W69);
   records from the pool's tail (W68).
4. **Not composed:** reflection hits (W60), the path tracer (W59, W75). The push changes nothing in the path tracer.
5. **Known gaps of the push:** W70-W73 (projected depth stays pushed, readers before the evaluation see it, global
   setting, phase-1 culling).
6. **Gate flakes** (each passes on one retry): `BasicTelemetryTests` 0xc0000409 under -j16; "Failed to set DLSS
   constants"; the GraphHost submission error in `custom-surface-pt` and `blend-pt`; D33 in `terrain-pt`; "Static scene
   cut has owned groups but no selectable pages"; D31's shutdown leak; C1 in `resize`; D20a and D20b; full-build's locked
   outputs (D45); `OpenRenderGraphExternalResourceTests` under -j16 (D53); demo `displacement` on the first launch after a
   preprocess (D54). SaveLab's `upscaled-hdr` is reported, not judged (D48); `terrain-rays` stays bimodal (D50).
7. **Still open from earlier stages:** W44 (partly: vertex colour done), W46, D42, W40, W42, W47 (OP7.4); W31, W28-W30,
   W34, D33, D35, D36, D38 (OP7.3); W59-W66 (OP7.6a).

## 7. Traps worth knowing before touching code

- **Usage reservations.** A first use through a usage reservation applies the material row before the material is in
  `m_activeMaterialsByID`. Read per-material state from the row or entry.
- **New buckets need preprocess pipelines.** A new raster bucket or program kind needs its pipelines in the preprocess
  (`ShaderArtifactCompilation.cpp`), or it compiles on first use.
- **Prefix order is part of the shader store key.** Reordering it makes the next preprocess cold (about 4.5 min).
- **Converter sources are fingerprinted.** `Material.cpp` and other converter sources are in the import fingerprint, so
  changing them rewrites NIF payloads. That makes the pre side's SaveLab invalid: judge post against the reference instead.
- **The material row is not in the fingerprint.** `ShaderBuffers.h` is not a converter source: OP7.3 shrank
  `PerMaterialCB` without rewriting payloads, and its pre side stayed valid. Check the `FILES` list
  (`BasicRenderer/CMakeLists.txt`) before assuming a cold run.
- **A displacement slice is evaluated a point at a time.** A node that needs its patch (the terrain's height samples three
  corners from one RVT level) reads the host's point patch (`materials_program_host.hlsli`, W36). Keep the terrain's
  point path free of raster footprints: a ray hit or a dicing pass has no screen derivatives.
- **Shader comments don't change store keys.** A comment-only shader edit recompiled nothing in the preprocess.
- **The shaders directory is a symlink.** BasicRenderer's `shaders` is a symlink, and the harness's pre side swaps shader
  trees (W12). Don't edit shaders while a gate runs.
- **New files and the build-input audit.** New untracked files fail `RendererBuildInputAudit` until staged. Verify with a
  temporary `GIT_INDEX_FILE` and `git add -N`.
- **Standalone DXC fails.** DXC run outside the renderer can't compile module shaders, because it lacks the renderer's
  generated resource-name prologue.
- **The harness prunes run directories.** `--keep-runs` defaults to 3, and every invocation deletes the oldest beyond it,
  a gate run included. Pass a larger value while a stage's results are still needed, and copy captures out first.
- **The `all` target does not relink the demo.** `full-build` (`build.cmd 16 all`) leaves `BasicRendererDemo` stale; run
  `build` (its default target is the demo) before a demo gate.
- **Git Bash quirks.** Heredocs turn `\\` into `\`, and `sed -i` strips CR from CRLF files. Prefer the Edit tool.
- **Register pressure.** The D32 lesson: values kept live across a program's sampling cost a lot in terrain. Read
  identity-like records after evaluation.
- **Classification runs before CLod's late depth copy.** The material classification passes are built before
  `CLodOpaque::LinearDepthCopyPass2`, and ORG orders passes by build order, so a classification write to the linear depth
  map is overwritten. Write it in the evaluation (OP7.6b's identity hook) or later.
- **Code in the identity hook is not free.** A per-pixel test placed before the record's loads in
  `MaterialsHostWriteSurfaceIdentity` cost +20% evaluation at the terrain pose (D52). Put host additions after the record
  write, behind a uniform test, and measure the terrain pose with the feature off.
- **SaveLab captures.** `frame.capture` with lit targets rebuilds the graph and restarts the stochastic history (D44, D49);
  the harness primes a capture, then judges one at frame 1500.
