# Materials overhaul: session handoff (2026-12-14)

For a new Claude session that continues the materials overhaul from where the previous session paused. Read it top to bottom
once, then work from the plan.

## 1. Where things stand

- **OP7.4 is done and gated** (2026-12-14); its changes are in the working trees for the orchestrator to commit, in the
  order Plugins/Terrain, BasicRenderer, SARP (OP7.3 is committed: SARP `37c9212`). Nothing is pushed. Never push.
- **Done:** OP0-OP5, OP5c, OP6, OP6b, OP7.1 (overlay sources and weight policies), OP7.2 (custom surface nodes, terrain
  as a program, region path deleted), OP7.3 (terrain in rays and displacement, CLod's terrain special cases out) and OP7.4
  (the terrain overlay source, compose variants per opted-in row, W22/W23 closed). Each has a row in the plan's §17.
- **Remaining:**
  - OP7.5: decal accumulation, OP7's hdr-noise run and its close-out.
  - Then OP8 (open extension) and OP9 (content).
- **Deployed state.** The deployed SARP host, the demo and the SaveLab shader store are at OP7.4 and preprocessed.
  `build/materials_gate/reference` is valid (the demo's references, the terrain fixture's, and the SaveLab terrain poses'
  captures from OP7.4's start). `build/materials_gate/pre` is OP7.3's bundle. After OP7.4 is committed, and before editing:
  deploy, build `BasicRendererDemo` (the `all` target does not relink the demo), preprocess, `pre-snapshot`, then
  `savelab --poses terrain,terrain-pt,terrain-rays --sides pre,pre --update-captures`. The terrain blend scenarios are
  `POST_ONLY` (their pre exe has no terrain source); from OP7.5 they can run on the pre side too (move them out of
  `POST_ONLY` and take references).

## 2. Read these, in this order

1. [Materials_Overhaul_Plan.md](Materials_Overhaul_Plan.md):
   - §11.2, OP7's stage table and gate columns.
   - §11.3, the Community Shaders mapping.
   - §13, decisions OD1-OD32, LS1-LS6 and the three OP7.3 rulings (W40, W35, RVT telemetry; 2026-12-14).
   - §17, the status rows, especially OP7.1 to OP7.4.
2. [Materials_Cutover.md](Materials_Cutover.md) §7: defects D1-D42 and workarounds W1-W47. Next free numbers are **D43**
   and **W48**.
3. [Materials_Layered_Study.md](Materials_Layered_Study.md): the study behind LS1-LS6.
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

## 6. Open items carried from OP7.4

1. **W45, the composing pixel's cost.** Every compose variant's dispatch holds every registered source, so a pixel composing
   over `demo.ground` pays for the terrain source's code: demo `blend` `EvaluateMaterialGroups` 2.20-2.25 ms with the terrain
   source registered, 1.29 ms without (`blend-noterrain`), 0.74 ms not composing (OP7.3's process-wide compose: 1.43-1.47 ms).
   Rows that do not opt in pay nothing (W22 closed). The fix is a variant keyed by the sources its rows opt into.
2. **W41, compose variants compile at the opt-in.** No preprocess knows an opt-in; on a cold store a variant's program bins
   take 14-21 s and the path tracer's library 17-57 s. The demo's blend scenarios pass on a warm store and retry once cold
   (D39 fixed the retry for compiles logged after the store summary).
3. **W44, terrain base heights.** The terrain source reads a per-region height lattice only `demo.terrain` supplies; SARP's
   terrain has none, so nothing composes over it (moot until OD31 opens SARP blending).
4. **W46, hidden-terrain RVT pages** are coarse under a mesh; path traced composed bands show RVT texel blocks.
5. **D41:** the statistical profiler never starts with `demo.terrain` in the scene (`scene_task_in_flight` stays 1), so the
   `terrain-blend` cost case has no samples; the terrain's compose cost is unmeasured.
6. **D42:** SaveLab `terrain-pt` can fail the capture rule on `record-offset` alone (allocation order) while its records
   match; judge that plane by its records.
7. **W47, W43, W42:** how the terrain blend fixture is judged (raster's composed tiles by base colour against path tracing's
   image; raster and traced in separate launches; tile terms widened by history noise in every blend scenario).
8. **W40 done:** each SaveLab launch logs "Material programs: reflection hits: N bins with hits, M hits" and the harness judges
   `sum reflections per Mhit` once every launch of the pose has one (from OP7.5, when the pre side is OP7.4's host). OP7.4's
   post launches counted 939168 and 938912 hits in 6 bins.
9. **Still open from OP7.3:** W31 (narrowed), the terrain and RVT debug views and RVT telemetry not checked live (telemetry
   is now preprocessed), `OUTPUT_MATERIAL_EVAL_FEATURES` red channel 0 for terrain, W28-W30, W34, D33, D35, D36, D38.
10. **Gate flakes.** Each passes on one retry: `BasicTelemetryTests` 0xc0000409 under -j16; "Failed to set DLSS
    constants"; the GraphHost submission error in `custom-surface-pt` and D33 in `terrain-pt`; `growth` bindings not live in
    8 s; "Static scene cut has owned groups but no selectable pages" (OP7.4's gate: a terrain-rays post launch); D31's
    shutdown leak; C1 in `resize`; D20a and D20b in the Hair passes. Never take a reference from a launch that hit D20b.
11. **Recorded bundles, unattended runs, program counts (D38):** as before; a 43 Hz demo run means a slept display.
12. **Other open rows.**
    - Defects: D8, D17, D20-D26, D29, D31, D33, D35, D36, D38, D41, D42 (D30 narrowed).
    - Workarounds: W1, W2, W5-W8, W10-W18, W20, W21, W24-W47 (W31 narrowed; W22, W23 closed).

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
