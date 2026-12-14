# Materials overhaul: session handoff (2026-12-14)

For a new Claude session that continues the materials overhaul from where the previous session paused. Read it top to bottom
once, then work from the plan.

## 1. Where things stand

- **OP7.5 is done and gated** (2026-12-14); its changes are in the working trees for the orchestrator to commit, in the
  order BasicRenderer, SARP (OP7.4 is committed: SARP `27253fb`). Nothing is pushed. Never push.
- **Done:** OP0-OP5, OP5c, OP6, OP6b, OP7.1 (overlay sources and weight policies), OP7.2 (custom surface nodes, terrain
  as a program, region path deleted), OP7.3 (terrain in rays and displacement, CLod's terrain special cases out), OP7.4
  (the terrain overlay source, compose variants per opted-in row) and OP7.5 (decals through the generic compose pass, R0;
  W45 and D41 fixed). Each has a row in the plan's §17.
- **Remaining:**
  - OP7.6: the blend study's R1-R5 (`Field` sources through the compose pass, compose variants deleted, CS's look), gated
    by the study's M1-M7, and OP7's close-out. §6 below is its handover.
  - Then OP8 (open extension) and OP9 (content).
- **Deployed state.** The deployed SARP host, the demo and the SaveLab shader store are at OP7.5 and preprocessed.
  `build/materials_gate/reference` is valid; OP7.5 wrote the `decals`, `decals-pt`, `terrain-blend`,
  `terrain-blend-animated` and `terrain-blend-cs` references. `build/materials_gate/pre` is OP7.4's bundle. After OP7.5 is
  committed, and before editing: deploy, build `BasicRendererDemo`, preprocess, `pre-snapshot`. From OP7.6 the pre side
  has `material.decal`: empty `NO_PRE` in the harness.

## 2. Read these, in this order

1. [Materials_Overhaul_Plan.md](Materials_Overhaul_Plan.md):
   - §11.2, OP7's stage table and gate columns.
   - §11.3, the Community Shaders mapping.
   - §13, decisions OD1-OD32, LS1-LS6, the three OP7.3 rulings (W40, W35, RVT telemetry), "Blend approach" (the owner's
     eight answers to the blend study) and W45 (all 2026-12-14).
   - §17, the status rows, especially OP7.1 to OP7.5.
2. [Materials_Cutover.md](Materials_Cutover.md) §7: defects D1-D45 and workarounds W1-W58. Next free numbers are **D46**
   and **W59**.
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
- **OD32:** decals are runtime only (screen source, accumulation pass, API, demo fixture). SARP's decals move in OP9.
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
- **W45** accepted as fixed in OP7.5; the compose variants go in OP7.6's R3. **W41** stays open until R3.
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

## 6. Handover to OP7.6 (from OP7.5)

1. **The compose pass is the base for R2.** `materialOverlayCompose.hlsl` (`Stage::Compose`) reads the overlay target
   (`overlayLayers.hlsli`), decodes the stored surface, composes, refits and re-encodes. To add a `Field` source: a sample
   function per source returning a slab and weight at the pixel's position (the host's resolve hook), plans with that source's
   id (`ComposePlans.h` `ComposePlan::source`; `ProgramComposePlans(program, source, sourceShape)`), and a pixel list from
   classification instead of the full-screen scan (W48). The plan table is published with the program storage
   (`Materials::Programs::ComposePlans`), so sources' plans join it per program.
2. **Two paths in the pass.** `MaterialsComposeTree` composes a one-slab source over a stored tree of at most 3 closures
   directly on the canonical tree (registers); anything over budget runs the form path with the plan (local memory). The
   form path in the same shader sets the register count: 1.44 ms for a view-filling decal against 0.74 ms for evaluation
   (W57). Split the planned pixels into their own dispatch with R2's list. A source of more than one closure needs the tree
   path generalised (append a subtree, not a closure).
3. **M1 is measured** (D41 fixed): demo `terrain-blend` cost case, `EvaluateMaterialGroupsPass` 6.525 ms none against 9.745 ms
   blend (+49%), one post launch. M2-M7 are OP7.6's gate.
4. **R3 deletes:** `ComposeProgram`, `EnsureComposeVariant` (now keyed by `RowComposeKey`, W45's subset), `RetargetRow`'s
   retargeting, `AppendOverlayDefines`, `OverlaySourceSubset`, `MATERIALS_KERNEL_COMPOSE`, the `kOverlayPlan*` generation,
   `materialOverlay.hlsli`'s kernel compose. W41, W43, W45 close with it; decide W27 (the `Screen` domain) then.
5. **D43:** the path tracer's `blend` case is 0.33 ms dearer with the terrain source registered after W45's fix, unexplained;
   R3 removes most candidates; compare the libraries if it survives.
6. **Decal limits** (W48-W58): full-screen passes, a pipeline per decal program built on first use (W50), no Reyes, voxel
   or grass receivers (W51), plan-less over-budget shapes left uncomposed (W52), emission times (1 - w) under both operators
   (W56), the layer pass 2.0 ms for a view-filling box (W58).
7. **D44:** SaveLab `terrain-rays` lit HDR is bimodal between launches (pre as far from the reference as post); judge it
   against the run's pre launches until its cause is found. **D45:** one preprocess failure "bad function call" (passed on
   rerun) and two locked outputs in full-build.
8. **Still open from OP7.4:** W44 (terrain base heights only in `demo.terrain`), W46 (hidden-terrain RVT pages), D42
   (judge `record-offset` by its records), W40-W43, W47.
9. **Still open from OP7.3:** W31 (narrowed), the terrain and RVT debug views not checked live, `OUTPUT_MATERIAL_EVAL_FEATURES`
   red channel 0 for terrain, W28-W30, W34, D33, D35, D36, D38.
10. **Gate flakes.** Each passes on one retry: `BasicTelemetryTests` 0xc0000409 under -j16; "Failed to set DLSS
    constants" (`coverage-program-sw` in OP7.5); the GraphHost submission error in `custom-surface-pt` and `blend-pt`, and
    D33 in `terrain-pt`; `growth` bindings not live in 8 s; "Static scene cut has owned groups but no selectable pages"; D31's
    shutdown leak; C1 in `resize`; D20a and D20b in the Hair passes; full-build's locked outputs (D45). Never take a
    reference from a launch that hit D20b.
11. **Other open rows.**
    - Defects: D8, D17, D20-D26, D29, D31, D33, D35, D36, D38, D42-D45 (D30 narrowed; D41 fixed).
    - Workarounds: W1, W2, W5-W8, W10-W18, W20, W21, W24-W44, W46-W58 (W31 narrowed; W22, W23, W45 closed).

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
