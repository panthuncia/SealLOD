# Materials overhaul: session handoff (2026-12-12)

For a new Claude session that continues the materials overhaul from where the previous session paused. Read it top to bottom
once, then work from the plan.

## 1. Where things stand

- **Paused by the owner** after OP7.2. Resume only when the owner says so.
- **Last commits:**

  | Repo | Commit | What |
  |---|---|---|
  | Plugins/Terrain | `1e5058c` | Layer glint as named fields; region-binned evaluation dropped |
  | BasicRenderer | `d9effbb1` | Materials OP7.2: terrain as a compiled program |
  | SARP | `53fd37c` | Bump BasicRenderer (OP7.2) and gate harness changes |

  Nothing is pushed. Never push.
- **Done:** OP0-OP5, OP5c, OP6, OP6b, OP7.1 (overlay sources and weight policies) and OP7.2 (custom surface nodes, terrain
  as a program, region path deleted). Each has a row in the plan's §17.
- **Remaining:**
  - OP7.3: terrain in rays and displacement; CLod's terrain special cases out; `OldPathCounters` deleted.
  - OP7.4: the terrain overlay source and mesh blending, plus the W22/W23 fix described in §4.
  - OP7.5: decal accumulation, OP7's hdr-noise run and its close-out.
  - Then OP8 (open extension) and OP9 (content).
- **Deployed state.** The deployed SARP host, the demo and the SaveLab shader store are at OP7.2 and preprocessed.
  `build/materials_gate/reference` is valid and includes the new terrain-pose reference. There is no valid pre bundle, so
  take `pre-snapshot --git-head` before editing.

## 2. Read these, in this order

1. [Materials_Overhaul_Plan.md](Materials_Overhaul_Plan.md):
   - §11.2, OP7's stage table and gate columns.
   - §11.3, the Community Shaders mapping.
   - §13, decisions OD1-OD32 and LS1-LS6.
   - §17, the status rows, especially OP6 close-out, OP7.1 and OP7.2.
2. [Materials_Cutover.md](Materials_Cutover.md) §7: defects D1-D32 and workarounds W1-W31. Next free numbers are **D33**
   and **W32**.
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
- **W22/W23 must be fixed within OP7**, scheduled into OP7.4:
  - compose variants only for instances that opt in, so instances that don't pay nothing;
  - overlay sources can register at any time;
  - variants are compiled up front;
  - measure the cost to non-opted instances before and after.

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

## 6. Open items carried from OP7.2

1. **W31, until OP7.3.** Reyes still displaces terrain through the fixed terrain displacement, which reads `MaterialInfo`.
   Reflections (`TERRAIN_SECONDARY_HITS`) and the path tracer's terrain hit groups still shade terrain hits themselves,
   although the terrain program's ray-hit variant is built.
2. **RVT telemetry.** The `kMaterialProgramHostRvtTelemetry` variant compiles on first use when the debug switch is on;
   the preprocess doesn't warm it. Decide whether this debug toggle is an exception to the no-first-use-compile rule, or
   warm it.
3. **Not checked live:** the terrain and RVT debug views, and toggling RVT telemetry at runtime.
4. **`OUTPUT_MATERIAL_EVAL_FEATURES`** shows 0 in its red channel for terrain.
5. **`OldPathCounters.terrainPixels`** is always 0. OP7.3 deletes the counters (W3).
6. **SaveLab program counts are one higher** than before OP7.2, because the terrain program is always bound.
7. **W29.** The RVT bake calls the surface provider instead of the terrain program's surface slice.
8. **W28.** A custom surface node's shape may only be one Slab, with or without a glint.
9. **W30.** `check_blend` widens raster tile terms by the launch's history noise.
10. **Gate flakes.** Each of these passes on one retry:
    - `BasicTelemetryTests` 0xc0000409 under -j16;
    - "Failed to set DLSS constants";
    - the GraphHost submission error in `custom-surface-pt`;
    - `growth` bindings not live in 8 s;
    - "Static scene cut has owned groups but no selectable pages";
    - D31's shutdown leak;
    - C1's stale timeline handles in `resize`;
    - D20a and D20b in the Hair passes.

    Never take a reference from a launch that hit D20b.
11. **Recorded bundles.** Pre-side launches record old keys into the compile manifest, so the post preprocess reports a few
    dropped "failed" bundles. This is harmless; check those lines before calling one a defect.
12. **Unattended runs** need the display kept awake (`SetThreadExecutionState`) and the session unlocked; otherwise demo
    scenarios throttle to about 43 Hz and time out.
13. **Other open rows.**
    - Defects: D8, D17, D20-D26, D29 and D31 (D30 is narrowed; see its row).
    - Workarounds: W1-W3, W5-W8, W10-W18, W20-W30.

## 7. Traps worth knowing before touching code

- **Usage reservations.** A first use through a usage reservation applies the material row before the material is in
  `m_activeMaterialsByID`. Read per-material state from the row or entry.
- **New buckets need preprocess pipelines.** A new raster bucket or program kind needs its pipelines in the preprocess
  (`ShaderArtifactCompilation.cpp`), or it compiles on first use.
- **Prefix order is part of the shader store key.** Reordering it makes the next preprocess cold (about 4.5 min).
- **Converter sources are fingerprinted.** `Material.cpp` and other converter sources are in the import fingerprint, so
  changing them rewrites NIF payloads. That makes the pre side's SaveLab invalid: judge post against the reference instead.
- **The shaders directory is a symlink.** BasicRenderer's `shaders` is a symlink, and the harness's pre side swaps shader
  trees (W12). Don't edit shaders while a gate runs.
- **New files and the build-input audit.** New untracked files fail `RendererBuildInputAudit` until staged. Verify with a
  temporary `GIT_INDEX_FILE` and `git add -N`.
- **Standalone DXC fails.** DXC run outside the renderer can't compile module shaders, because it lacks the renderer's
  generated resource-name prologue.
- **Git Bash quirks.** Heredocs turn `\\` into `\`, and `sed -i` strips CR from CRLF files. Prefer the Edit tool.
- **Register pressure.** The D32 lesson: values kept live across a program's sampling cost a lot in terrain. Read
  identity-like records after evaluation.
