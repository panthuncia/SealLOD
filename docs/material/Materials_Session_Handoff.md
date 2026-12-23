# Materials overhaul: session handoff (2026-12-21, compile-time and cache work done; next: the breaking API pass)

For a new Claude session that continues the materials work from where the previous session paused. Read §00 first, then
§0's owner decisions (§0.0, especially "Library reuse decisions"), then the rest once. §1 onwards was written at OP10's
close-out (2026-12-19) and is still accurate except where §00 and §0 say otherwise.

## 00. Pause point (2026-12-21, after CT8)

The owner asked for a pause after CT8 and for this handoff. **Don't start item 2 without the owner's go-ahead**, and don't
push without being asked.

### 00.1 What is done: item 1 of the library reuse decisions (CT1-CT8, 2026-12-21)

Each stage is a Cutover row group, and its details are in Materials_Codegen.md.

| Stage | What | Rows |
|---|---|---|
| CT1 | Fit and merge guards, a single UV fetch, lighting without extensions (generator 21): about -45% compile time on the handful | — |
| CT2 | Programs named and keyed by a hash of their text, so a generator bump recompiles only changed text (generator 22, archive 4). Runtime gates became a per-compile option, the path tracer's watch hit became a define, compiles are scheduled longest first, and the demo uses tbbmalloc | W300-W302 |
| CT3 | DXC options and versions (report only). DXC 1.10.2611 is -8% but up to +1.1% instructions: on hold. Lifetime markers off is -25 to -40% but changes codegen and needs a GPU A/B: deferred. The DXC fork was skipped by the owner | D200, D201 |
| CT4 | Fold programs had been compiled at 4 closures (terrain PT hit 115 s to 15 s); evaluation flattened (generator 23) | D202, D203 |
| CT5 | `MaterialsLightingTransfer` written as flat loops; the fold's body moved into the plan-op | D204-D206 |
| CT6 | Tree sums as flat loops; a per-program extension-kind mask (generator 24). PT hits compile 27-53% faster: the 5-closure program went from 150 s (before CT5) to 54 s | D207-D209 |
| CT7 | The warm-cache policy moved into the module (`Materials/ProgramWarmCache.h`; host contract §3.7); files nothing names are pruned after 24 h (W299 retired) | D210, D211, W303 |
| CT8 | The generated text folds constants and zero terms (generator 25): 12-14% less text, but no measurable compile or GPU gain and no programs merged. `SARP_PROTOCOL_PROGRAM_SET` defaults to `all` (W296 retired) | D212 |

GPU A/Bs were within 3% at every stage that changed the compiled code.

**Commits, all local and unpushed:**
- ORG-Materials `main`: 7 commits, up to `30dab35`.
- BR `meshopt_improvements`: 8 commits, up to `8d4a5a38` plus this handoff.
- SARP `org-rebuild`: 8 commits, up to `04de8da` plus this handoff's bump.

**Next free rows:** D230, W309 (D229 is the path traced sheet drawn opaque; D128 is fixed; W308 is the raster VSM hang; the store index and gate ctest fixes took D219 and D220; D198's fix took W307 and retired W210; the gate took D218; AP1 took D213 and D214, AP2 D215 and W304, AP3 W305, the gate's preparation D216, D217 and W306).

### 00.2 State of the machine the next session inherits

- **The deployed cache is cold for materials.** Its program-set archive is from generator 20, and the shader basis predates
  this build. Consequences:
  - `--shaders-only` refuses until a full preprocess runs.
  - The next full `scripts\sarp_mo2_preprocess.cmd` compiles everything, now including `skyrim_pbr`'s 384 programs.
  - CT8 estimated **about 50 minutes** for the 384 alone (range 45-56, on 24 threads), from a real compile of 6 of them.
  - The legacy set and the statics come on top of that. Before CT1 to CT8 they took about 2 hours (run 20261220_165411).
  - Run it once, unattended, before any SARP timing work. That run is also the first time reachability pruning runs on the
    real caches: check its log line ("deleted N generated files nothing names any more").
  - The demo's archive (D196) is stale for the same reason.
- **Some recorded usage may be lost.** CT7 moved the deployed `usage` folder aside for a test, and a launch rewrote 20 of
  its 22 files. Three of the old copies were 8-32 bytes larger. At worst, a few variants compile on demand once.
- **D60 is effectively constant, not intermittent.** Since at least 2026-12-20, almost every SaveLab launch, on either side,
  logs one of D60's two messages: usually "Static scene publication remains in flight", occasionally "owned groups but no
  selectable pages" (about 15% of launches). The gate excuses them run-wide (W87), so check that they appear on both sides.
  It is static streaming, not materials, but it is worth a row of its own before it hides a real regression.
- **The terrain-pt gate references are stale.** The pre side fails them too. Compare post against pre until they are retaken
  (with D197).
- **`build.cmd 16 all` does not build `BasicRendererDemo`.** A demo "post" side may then be the old exe (CT8 lost one stress
  A/B to this). Build the demo target explicitly.
- **Disk:** C: has 71 GB free. `build/materials_gate/runs` holds 195 runs (43 GB). Most of the KEEP-marked runs from before
  CT1 are no longer cited by any open row; prune them by exact name.

### 00.3 Next: item 2, the breaking API pass (owner decisions in §0.0, "Library reuse decisions")

How big it is (counted at HEAD, 2026-12-21):
- **`br_` and `br*` names:** 93 files in ORG-Materials (32 `.mtlx`, 31 `.cpp`, 18 `.h`), 64 in BR (20 `.mtlx`, 11 `.cpp`, 13
  `.md`) and 8 in SARP (6 `.json`).
- **Includes:** 149 files in ORG-Materials and 62 in BR include `Materials/` or `SlabCore/`.
- **Namespaces:** `slab::mg` (50 files), `slab` (43), `materials` (39).

The owner's decision is: no `br_` read alias; documents, fixtures and serialized graphs are converted; NIF payload, USD manifest and SARP static schema versions bumped.

Suggested order, one step agent each, with a build and ctest between steps and the gate once at the end:
1. **The `orgm_` rename (AP1): done 2026-12-21, committed.** Nodes, types, attributes and `orgmlib` are renamed in the four
   repositories. An old name is an error (`Materials/RetiredNames.h`). Versions: NIF payload 61, USD manifest 21, SARP static
   schema 28, `kMaterialGraphSerialVersion` 2, `kProgramSetArchiveVersion` 5 (older versions no longer read) and
   `kSerializedLibraryVersion` 2; the generator (25), compiler (3) and glTF scene cache (12) stay. Program hashes and text keys
   all moved (D213).
2. **Namespace and include paths (AP2): done 2026-12-21, committed.** The host API is `org::materials`, the graph, compiler and
   library builders `org::materials::graph` (`slab::mg` before), the Skyrim library `org::materials::skyrim`; `slab` stays the
   language's name. Includes are `<ORGMaterials/X.h>`, `<ORGMaterials/Graph/X.h>`, `<ORGMaterials/Slab/X.h>` and
   `<ORGMaterials/Skyrim/SkyrimMaterial.h>`; seven internal headers are in `detail/`, which `MaterialsModuleBoundaryAudit` keeps
   hosts, their tests and the example modules out of. No aliases. No version moved: 107 sample programs are byte-identical, and
   only the NIF, USD and content-material fingerprints change (their sources did). The module README ("Headers and namespaces")
   has the rules and the list of headers that need OpenRenderGraph, for step 3. The hair file `BrHairShaderInterfaces.cpp`
   carries the mechanical edits, with the owner's permission. Rows D215 and W304.
3. **The target split (AP3): done 2026-12-21, committed.** `ORGMaterials::Core` has no OpenRenderGraph (SlabCore is part of it; the
   `SlabCore` and `ORGMaterials::Materials` targets are gone), and `ORGMaterials::Org` has the module object, the passes, the surface
   contract, closure lighting, contributor programs and shader roots. Tests and tools link Core instead of compiling module sources.
   `MaterialsCoreBoundaryAudit` keeps OpenRenderGraph out of Core, and `ORGMATERIALS_BUILD_ORG=OFF` builds Core alone. The plane
   names and record pool sizing moved to `SurfacePlanes.h`. `slab::ParallelFor` takes a host's executor; BR sets a oneTBB one
   (`BrMaterialsExecutor.cpp`). D215 is fixed; W305 lists the loops that do not use `ParallelFor`.
4. **The kind-id reservation table (AP3): done 2026-12-21, committed.** `slab::kKindIdReservations` (`SlabKindIds.h`) reserves ids
   per module. `RegisterClosureKind` and `RegisterExtensionKind` take the module's name, and their errors name both modules. No id a
   renderer uses moved.
5. **The end-of-pass gate: done 2026-12-21** (profile `api_pass`, run 20261221_183343, 47 minutes; 141 pass, 17 fail, none
   traced to the pass).
   - Before it: SARP's full preprocess in 54 minutes (515 programs, 0 gaps, 6374 shader compiles, `skyrim_pbr`'s 384 included)
     and the demo's in 6. The caches are warm: gate launches of SaveLab compiled nothing.
   - Cost cases, old build against new: neutral. This is the pass's before/after timing.
   - SaveLab ran post only: a host from before AP1 would overwrite the NIF payloads. `census` and `terrain` pass. `terrain-pt`
     fails only its stale reference (16873 objects, the scene has 17049); against the old host's captures (run 20261221_152525)
     it differs by launch noise (lit HDR 0.40-0.50% mean, two new launches 0.48%).
   - **Not cleared:** `terrain-rays` and `terrain-grass`, which have no baseline at 17049 objects. Their timings read +3.3 to
     +12.1% against the stale reference (`Ray Traced Reflections Pass` the most). Retake the references (owner).
   - Known or noise: D198 (`contributor-coat`), D174 (`baselines`, and `hdr-noise`, which fails old against old too), D96
     (`kind-mix-pt`), `gltf-extensions` iridescence at its bound (passed on rerun 20261221_192144), D218 (two ORG tests).
   - The pre demo reads its own documents (`pre/src`, step `pre-documents`), which closed D214; W306 is what is left of it.
   - Open for the owner: D216 (the replay compiles retired programs). D217 (the shader store could evict a preprocess's output) is
     fixed: the store keeps what the last complete preprocess requested (SARP `docs/preprocessing.md`, "The protected set").

No version moved in AP3, and the 123 sample graphs (107 programs, gates on and off) are byte-identical.

Each step that changes generated text or serialized data costs a cold recompile. Batch the steps so that the one full
preprocess falls at the end. Then do items 3 and 4 of the reuse decisions.

### 00.4 Open from the compile-time work (not started, owner's call)

- **Remaining compile costs (D206, D209):**
  - LLVM loop unrolling is still about two thirds of a 5-closure PT hit.
  - The 5-closure base compile is 17-19 s, with 107 allocas from the fit's node-indexed form.
  - There are per-closure loops in `MaterialsSamplingPrepare` and `MaterialsLightingEvaluate`.
  - D209 records a trade: the original interreflection nest was the fastest on the GPU (DeferredShading 17.6 ms against 17.8-18.0) but
    16% slower to compile.
- **Lifetime markers off:** a GPU A/B is needed (D200). DXC 1.10.2611 is on hold (D201).
- **Smaller items:**
  - W300: the compile schedule's weights are estimated, not timed. Time them on the next cold preprocess.
  - W302: the GPU test harness's DXC isn't on tbbmalloc.
  - W303: a renderer's own generated folder is not pruned.
- **Still open from OP11:** §0.0's 13 owner items, including D197, D196 and ORG's
  `materials/d159-resolver-hint` merge.

### 00.5 How the compile-time stages ran

These add to §3 and §0.4.

- **No broad baselines (owner).** Iterate on compile time with a handful of programs. Use
  `scripts\material_program_compile_time.py <program> --variants base,pt,...` (SARP), with `--dxc-args=`, `--overlay`,
  `--keep`, `--pt-library` and `--dxc` as needed.
  - The usual handful were a 5-closure, a 3-closure, p_4433, p_0ecb and p_d607. Their names change whenever their text
    changes.
  - Check instruction mix and alloca counts in the disassembly, not just time. DXC's dead-store and alloca results shift
    with code layout, and CT6 found that a form with 770 fewer instructions ran 1.4% slower on the GPU.
- **Gate harness:**
  - `materials_gate.py` skips A/Bs whose two sides are identical (executables compared outside link stamps, and shader
    trees). `--force-ab` overrides that.
  - Deploy with `.\build.cmd 16`. Don't use `SARP_SKIP_INSTALL`, which leaves the deployed host stale.
  - `--keep-run` needs a reason.
- **Test setup:** set up tests that need the caches on private copies. Don't move or replace files in the deployed caches.
- **Flaky tests under load:** `OpenRenderGraphRangePoolTests` and `OpenRenderGraphExternalResourceTests` can fail; rerun a
  failure alone.

## 0. Pause point (2026-12-20, 03:20)

### 0.0 OP11 closed (2026-12-20): what the owner must decide

OP11.6 was not needed and OP11.7 closed OP11, the last stage of the plan (plan §11.8 "As built, OP11.6" and "As built,
OP11.7", §17 "OP11 close-out"). The owner was away for most of OP11, so most of its choices are provisional. Each item
below points to where it is recorded. Review them, confirm or change them, and record the answers in plan §13.

1. **OP11 Q1-Q12** (plan §11.8.5, §13 "OP11 Q1-Q12"): all decided as recommended. Q1's order was amended by the census
   (`skyrim_envmap` moved to OP11.4, `skyrim_pbr` to OP11.5). Q8 (soft-light transmission) stays off: it costs +11% on census
   (W282).
2. **D175** (coverage dispatch cost, §13): (c) accept. SaveLab has no coverage dispatch cases, so it was not split in
   OP11.6. Measure it again if W278 (vertex alpha in coverage) is built.
3. **OP11.2b** (handoff §0.2 item 7): the row stays the description (W266, which keeps W158 and W160 open); statics carry a
   default shader part (W269, retired in OP11.4a); BRNifly's export limits (W268, W287, W294).
4. **D182, the protocol closed set's form** (§13 "OP11.3 closed set"): (b), adapted for legacy content: bind the largest
   coverage-preserving superset. The legacy set is 78 programs, which fits when counted per function (D184 closed). Texture
   slots are mapped by identity (W270), foliage comes from `kTreeAnim` (W271), and the no-compile check is a fixture (W272, W275).
5. **OP11.4a choices** (§13): the functions are `br_openpbr_surface` mappings (W276); `skyrim_base`'s roughness, F0 and
   emission formulas; W267's alpha-test sidedness rule; raster draws alpha tests two-sided (W277); vertex alpha is not in
   coverage (W278).
6. **OP11.4b choices** (§13): the normal-alpha specular mask; `skyrim_envmap` without a cubemap (W281); Q8's form (W282);
   TXST overrides (W283); protocol structure (W284); two-channel normals (W285). The SaveLab look changed on static rocks
   (references retaken; the backups `reference_backup_op11_4a_20261220` and `_op11_4b_` can be deleted once the look is
   accepted).
7. **OP11.5a choices** (§13): the multilayer, snow, skin, hair and eye values. Fit them by eye against Skyrim once actor
   content can be checked (W286-W289).
8. **OP11.5b choices** (§13): the `skyrim_pbr` mapping (W290-W295) and the `Exact` structure.
9. **D193: decided by the owner (2026-12-20): (a), accept 384 programs for `skyrim_pbr` for now.** Option (b) was tested
   (runtime gates, generator 20). It recovered shading and the subsurface passes, but not evaluation (+60%) or path tracing
   (3.5x), so `Exact` stays the default. The owner asked for compile-time and shader-cache work next. It is done (CT1-CT8), and
   SARP's preprocess compiles the 384 programs by default since CT8 (2026-12-21; W296 retired;
   `SARP_PROTOCOL_PROGRAM_SET=legacy` leaves them out). Evidence for that work: OP11.7's first full gate ran the cold compile after generator 20 (legacy set and
   statics: 547 programs, 6732 shader compiles). It took about 2 hours on 24 cores (run 20261220_165411, past the gate's
   3600 s preprocess timeout). The slowest program took 110 s (Reyes, debug views, RVT telemetry).
10. **W297** (OP11.7): the cache-tree compare (cold against warm) was not rerun at payload 60. Run it with the next payload
    bump.
11. **A game-connected check** of protocol (actor) content: SaveLab launches carry no protocol materials. The skin, hair, eye
    and CS PBR functions were judged on demo fixtures only (§11.8 "As built, OP11.1", "Actors").
12. **ORG's D159 commit** is on branch `materials/d159-resolver-hint` of OpenRenderGraph, because ORG's remote `dev` moved on.
    It needs merging into `dev`.
13. **The close-out's demo regressions** (Cutover D196-D198). D198 (`contributor-coat` removes the device; **fixed 2026-12-21**, Cutover W307) was a real
    regression. For D197 (terrain and displacement drift), choose between a bisect and a retake. For D196
    (scenarios that need a current demo archive), choose between a run-time fix and having the gate rebuild the archive when
    its key changes.

Still open from before OP11 and still the owner's: D134 and D151 (mechanism only; references retaken), D176 and D177
(thin medium), W64, W72 and W74 (blend questions); §6.1 has the classes.

**Library reuse decisions (owner, 2026-12-20)**, from two reviews of the material path after OP11: one on architecture, one
on code. All are accepted as recommended, except that `br_` naming is deleted, with no alias. Order of work:

1. **Compile-time and cache work.**
   - Key compiled programs by a hash of their generated text. The generator version no longer appears in file names or
     include guards, so a bump recompiles only the programs whose text changed.
   - Move the warm-cache policy into the module: usage, expiry, relinking and case selection, today in BasicRenderer's
     `ShaderArtifactCompilation.cpp`. The host supplies only its variant list and a compile function.
   - Runtime gates stay on by default. They become a per-compile option in the program key, replacing the process-wide
     flag.
   - Then fold constants and zero terms in the generated text, and make W296's `all` the default. Done (CT8, 2026-12-21):
     generator 25, D212; W296 retired. Item 1 is complete.
2. **One breaking API pass, before outside content or hosts depend further.**
   - Naming:
     - The host API moves to namespace `org::materials`, with includes under `<ORGMaterials/...>`.
     - `slab` stays the name of the closure-model language.
     - The MaterialX node and attribute prefix `br_`/`br*` (`brhlsl`, `brshape`, `brresources`, `brlib`) becomes `orgm_`
       (`orgm*`).
     - **No `br_` read alias:** existing documents, fixtures and serialized graphs are converted, and the payload and
       manifest versions bumped.
   - Public headers: stable ones stay public; internals move to `detail/`.
   - Target split: `ORGMaterials::Core` has no OpenRenderGraph (SlabCore, the program runtime, the archive, the source
     store and provider libraries); `ORGMaterials::Org` holds the passes, surface contract and closure lighting. Tests and
     BasicRenderer link Core instead of compiling module sources.
   - Kind ids: a reservation table with a block per module, and registration errors that name the conflicting modules.
     Ids assigned at registration only when a third party needs them.
3. **Standalone build.**
   - Use the parent's targets when present, with clear errors otherwise.
   - Gate the BasicRHI test on that target existing.
   - Vendor the openpbr header if its license allows.
   - Move the host-facing reference docs into the module.
   - No nested ORG or ORGModuleServices submodules.
   - Install and export come after item 2.
4. **Small items.** W207's fallback switches become one path-tracer setting; test switches no gate profile uses are retired;
   `ParallelFor` gets an executor hook, done with the target split.

### 0.1 State

- **OP11.6 and OP11.7 done (2026-12-20; plan §11.8 "As built, OP11.6", "As built, OP11.7", §17 "OP11 close-out").**
  OP11.6 was not needed: every stage is within the 3% rule. Full gate run 20261220_185955: ctest 200/200; warm preprocess
  compiled nothing, with 0 description fallbacks; SaveLab compiled nothing, with identical counts and picks. Demo failures,
  each a row:
  - D174 (known).
  - D196: the demo's program-set archive goes stale after a generator bump, and `dynamic`, `instance` and `fold-pt` need it.
    I rebuilt it with `BasicRenderer_gate.exe --preprocess --preprocess-documents Scripting/Scenarios`, which took 50 minutes.
  - D197: terrain and displacement drifted from the 03:39 references.
  - D198: `contributor-coat` removes the device. Fixed 2026-12-21 (Cutover W307).

  W208 retired; W297 opened (the cache-tree compare was not rerun). The cold content-program compile after generator 20 took
  about 2 hours (run 20261220_165411). Next: the owner's compile-time and shader-cache work (D193, W296), then D198 and D197.
- **D193 (b) tested, uncommitted (2026-12-20, owner's request: skip zero-weight layers at run time).** Generator 20 gates a
  zero-weight layer's closure and the subsurface extension on the material constant that zeroes them; instances closing
  different gates evaluate in separate bins (same pipeline), the row record carries the mask (`closedGates`) and the path
  tracer's reorder hint includes it. Result (runs 20261220_155301 / 155609 / 155828, Full without gates / with gates / Exact):
  shading and subsurface recovered, EvaluateMaterialGroups 2.63 / 2.39 / 1.49 ms and PathTrace 29.4 / 33.0 / 9.5 not, so
  **Exact stays the default**, `skyrim_pbr`'s set stays 384 and SARP's preprocess kept it opt-in (W296, retired by CT8). Gates kept on (switch
  `BR_TEST_NO_RUNTIME_GATES=1`), plus an exact emission-fold skip. Batching shown (0 bins mixing gate masks, run
  20261220_160114); images: `pbr` fuzz-in-bands sphere 1.0-1.5% darker under Full, the rest equal (Cutover D193). Opened D195
  (Full without gates never settles in `skyrim-library`). The generator bump recompiles every program once. Gate profile
  `d193_skip` (SARP, cost case only). D193 still needs the owner: (a) accept 384 or (c) tiers.
- **OP11.5b done, uncommitted (2026-12-20; plan section 11.8 "As built, OP11.5", section 13 "OP11.5b choices", all provisional).**
  `skyrim_pbr` built from the raw CS PBR record (`kSkyrimArgumentsVersion` 5; NIF payload 60, USD manifest 20, SARP static
  schema 27); `br_openpbr_surface` gains opt-in packed feature-map reads. Structure `Exact` (Full costs 2.1x material
  evaluation, 3.6x path tracing: D193, run 20261220_122823). The protocol closed set is compiled by default per function
  (W274 retired, D184 closed): default 30, parallax 48, pbr 384 (over budget, D193: **owner decision**; its cold compile took
  about 100 minutes and ran past the gate's preprocess timeout). Fixed D192 (OP11.5a's slots 6 and 7 never bound at run time).
  Opened D193, D194 (raster 10% bright on a rough CS metal), W290-W295. SaveLab unchanged (run 20261220_142619, references
  kept); demo 12/12 (run 20261220_145438). `build/materials_gate/pre` is OP11.5b's pre tree (run 20261220_123737's
  pre-snapshot; profile `op11_5b`'s pre side runs it with `BR_TEST_SKYRIM_5B_OFF=1`). Next: OP11.5 close-out, then OP11.6.
- **OP11.5a done, uncommitted (2026-12-20; plan section 11.8 "As built, OP11.5", section 13 "OP11.5a choices", all provisional).**
  `skyrim_multilayer_parallax` (inner layer under a coat: `br_openpbr_surface` gains an inner layer, structure only when asked),
  `skyrim_snow` (glint), `skyrim_skin` (volumetric subsurface coloured by slot 2's map; slot 7 specular map), `skyrim_hair`
  (tint, anisotropy), `skyrim_eye` (masked coat). `kSkyrimArgumentsVersion` 4 (slots 6 and 7), NIF payload 59, USD manifest
  19, SARP static schema 26. Opened W286-W289 (protocol lacks Skyrim-only maps; attributes not exported; no FACE tint mask;
  skin radius in metres); D191 opened and closed (not reproduced); W208 and W268 updated. Demo rows multilayer, snow, skin,
  hair, eye judged; SaveLab look unchanged (references kept), programs 18 to 21. Gate profile `op11_5a` (pre side
  `BR_TEST_SKYRIM_5A_OFF=1`): run 20261220_113634 (fails only on one census timing sample +4.1% and D60 publication), SaveLab
  rerun 20261220_114642 10/10 PASS (+0.8%, +1.5%). `build/materials_gate/pre` is OP11.5a's pre tree (run 20261220_113634).
  Next: OP11.5b (`skyrim_pbr` with the CS PBR record, `kSkyrimArgumentsVersion` 5; the CS PBR closed set within budget, D182
  (c), W274; W284; D184).
- **OP11.4b done, uncommitted (2026-12-20; plan §11.8 "As built, OP11.4", §13 "OP11.4b choices", all provisional).** The
  normal-alpha specular mask (structure where a normal is bound, amount a value), `skyrim_envmap` (F0 x scale x slot-5 mask, no
  cubemap: W281), Q8 behind the off-by-default setting `skyrimSoftLightTransmission` / `SARP_SKYRIM_SOFT_LIGHT_TRANSMISSION`
  (W282), decal flags as row traits, `MaterialDescription::skyrimTextures` (NIF payload 58, USD manifest 18, SARP static schema
  25). Fixed D188; closed W280 (slot 3 now wins over the parallax flags' diffuse alpha) and retired W279. Opened D189, D190,
  W281-W285; W270 and W278 updated, W138 restated. SaveLab's look changed on static rocks (judged); references and terrain captures
  retaken (backup `build/materials_gate/reference_backup_op11_4b_20261220`). Gate profile `op11_4b`: run 20261220_104849 (fails
  only against the old references), final SaveLab check 20261220_110558: 11/11 PASS. `build/materials_gate/pre` is OP11.4b's
  tree (run 20261220_104849's pre-snapshot; the pre side runs it with `BR_TEST_SKYRIM_4B_OFF=1`). Next: OP11.5.
- **Committed, local, never pushed:** pre-OP11 fixes 1 to 3. BR HEAD is 49b7686e (fix 3, D139) and SARP HEAD is 4eed795.
  ClusterLOD is at ffa0fdf. Never push.
- **Pre-OP11 fix 4 (D176, D178) is measured, documented and uncommitted** (plan §11.7 "Pre-OP11 fixes" item 4). Its changes:
  - D176: the thin-medium GPU table stores node pairs (`ThinMediumGpuTexels`, 108800 texels). The BRDF read drops from 16
    loads to 8 and the directional read from 8 to 4. Cover kinds gain a `MeanTransmission` hook (`CoverKindModel::
    MeanTransmission`, generated `SlabCoverKindMeanTransmission`); the film's own replaces 96 loads with 12.
  - **The owner dropped the used-kinds half (2026-12-20, plan §13):** kinds compiled only where used (`CompiledWhereUsed`,
    `SLAB_USED_KINDS` per path tracer closest hit and per scene) had no measured gain, because D178 was D175. It is removed;
    the files it alone touched are back to HEAD.
  - Files changed: BR `tests/SlabKindGenericGpuTests.cpp`, `tests/data/slab_kind_generic_test.hlsl`, and in Materials
    `SlabCore/{SlabKinds,SlabThinMedium}.h/.cpp`, `src/Materials.cpp`, `shaders/include/{slabClosureThinMedium,slabKinds,surfaceLighting}.hlsli`
    and `shaders/kinds/slabRegisteredKinds.hlsli`; the docs `Materials_Overhaul_Plan.md`, `Materials_Cutover.md` and this
    handoff. In SARP, `scripts/gates/pre11_thin_medium.json`. `git diff --ignore-all-space --ignore-cr-at-eol --numstat` shows
    exactly these (ClusterLOD's two files differ in line endings only). Everything else in `git status` is line-ending-only
    noise (§5).
- **Fix 4's measurements** (runs 20261220_024837 to 20261220_030801, all marked KEEP):
  - Gate: ctest 58 of 58; demo `thin-medium` (four launches), `program-kinds`, `kind-mix`, `kind-mix-pt` pass, 0 compiles.
  - **D178 was D175, and is closed.** (Measured with the used-kinds half in place; the shading code is unchanged by its removal.) HEAD without the kind against fix 4 with it, path tracer alone: `coverage` programmable
    +5.0%, baked +1.5%, `optical-slab` +0.2%. But the two sides' coverage dispatches differ (5 programs against 1: the
    program-set archive is keyed by the registered kinds, D179). With equal dispatches the registration costs nothing
    measurable (HEAD against fix 4, both registered: -0.5%, -0.1%, +0.1%; both unregistered: -1.0%, -0.9%). Raster within 1%.
  - D176: deferred shading 14.4 to 13.0 ms, stochastic's 12.5 to 10.7, the path tracer 16.3 to 15.2, evaluation unchanged.
    Still open.
  - D177: unchanged. Stochastic's thin-medium pipelines take the driver up to 47.8 s cold (HEAD's 50.3), 0.28 s warm, with no
    DXC compile.
- **Gate state:**
  - `build/materials_gate/pre` is OP11.5a's working tree (run 20261220_113634's pre-snapshot; profile `op11_5a`'s pre side runs it with `BR_TEST_SKYRIM_5A_OFF=1`). Before: OP11.4b's (run 20261220_104849's pre-snapshot; profile `op11_4b`'s pre side
    runs it with `BR_TEST_SKYRIM_4B_OFF=1`).
  - The old pre bundle is backed up in `build/materials_gate/pre_backup_pre11d` (1.7 GB). Delete it once fix 4 is committed.
- **Disk:** 78 GB free on C: (2026-12-20, after OP11.7). Before: 81 GB (after OP11.5b). Before: 43 GB (after OP11.5a; 36 GB at its low point, before deleting run 20261220_112428's captures). Before: 47 GB after OP11.4b. The runs directory holds 120 runs.
- **Fixed 2026-12-22, D145 and D190:** both came from the sun disc in a sky image (sky.hdr: half its light). It left the order-2
  harmonics for a direction of its own (`environmentIrradiance.hlsli`, `EnvironmentSH::brightIrradiance`), and the reflection prefilter
  adds it apart (`blurEnvironment.hlsl`; new cache name `_prefiltered_hdr2_`). SaveLab terrain raster against path traced, by 32-pixel
  blocks: median error 10.2% to 7.9%. Raster references taken before are off by 1.7% (demo) and 5.7% (SaveLab terrain) in lit colour.
- **Trap:** the build target `all` leaves out the demo; `demo` gate runs need `BasicRendererDemo` built, or they test an old program.
- **Next free numbers:** D199 and W298 (OP11.7 added D196-D198 and W297, retired W208). Before that: D196 and W297 (D193 (b) added D195). Before that: D195 and W297 (W296: CS PBR protocol set opt-in in SARP's preprocess, orchestrator after OP11.5b). Before that: D195 and W296 (OP11.5b added D192-D194 and W290-W295, fixed D192, closed D184, retired W274). Before that: D192 and W290 (OP11.5a added W286-W289 and D191, closed D191). Before that: D191 and W286 (OP11.4b added D189, D190 and W281-W285, fixed D188, closed W280, retired W279). Before that: D189 and W281 (OP11.4a added D188 and W276-W280, fixed D185-D187, closed D181, retired W267 and W269). Before that: D185 and W276 (OP11.3b added D184 and W272-W275, fixed D183, decided D182 provisionally). Before that: D184 and W272 (OP11.3a added D182, D183, W270 and W271). Before that: D182 and W270 (OP11.2b added D181 and W266-W269, closed D111 and W139). Before that: D181 and W266
  (OP11.2a added W264 and W265); before that D181 and W264. The (a) rows (item 3 below) added D180, W262 and W263, closed D38 and D170, and updated
  D175 and D179. Fix 4 added D179, W260 and W261, closed D178, and updated D175-D177.

### 0.2 Work queue, in order (owner's decisions of 2026-12-19)

1. **Commit fix 4.** The owner answered (2026-12-20): the used-kinds half is dropped and removed; D176's changes stay. Commit
   BR, then the SARP bump. Commit message draft: "Pre-OP11 fix 4 (D176, D178): thin medium GPU table in node pairs (BRDF 16 to 8
   loads, directional 8 to 4); cover kinds' MeanTransmission hook (the film's 96 loads to 12). D178 closed: it was the coverage
   dispatch's case count (D175, D179)." **Done 2026-12-20:** committed as BR 1d6a1d88 and SARP 8edbafa;
   `pre_backup_pre11d` deleted; the exe's `--preprocess-only/--preprocess-list` modes and state file removed (§3).
2. **Bisect D134/D151.** These are demo reference drifts on terrain. The owner's rule: "Bisect, but try to avoid full shader
   recompiles- target only terrain shaders". With on-demand compiles this is automatic: launch only the terrain scenarios at
   each bisect point, narrowed to the drifting mode (`terrain@...` where it has modes), and only the terrain pipelines the
   bisect point changed compile.
   **Narrowed 2026-12-20, from the record, with no launch:** both drifts entered in one commit, BR 62bf0d3e (OP10.1-OP10.2).
   CS4's and CS5's default demo sets passed all five scenarios against today's references; OP10.2's HEAD fails. Cutover D134
   and D151 have the runs and the pixel analysis. Mechanism not found: the commit names no base colour, UV or gradient code.
   No exe of CS5's era exists, and the current exe cannot run CS5's shaders (kinds, slots, layouts). So confirming the
   commit, and bisecting inside it, needs a worktree build of CS5 (52466f78) with its own cache root.
   **Done 2026-12-20 (owner: accept and retake, mechanism noted for later):** the five references retaken (run
   20261220_033900; old ones in `build/materials_gate/reference_backup_d134_d151_20261220`); judged against them, all pass
   (run 20261220_034145). D134 and D151 stay open only for the mechanism, for later.
3. **The (a) rows from §6.1:** D170 (SaveLab first-use compiles of new passes), D38, D111, and D175 (the coverage
   dispatch's cost grows with its case count).
   **Done 2026-12-20 except D111 (another agent's) and D175's decision, uncommitted** (plan §11.7 "Pre-OP11 fixes" item 5):
   D38 fixed (the normal decode was read from a predicted texture format; offers now wait for the real one; D180 opened for
   the prediction), D170 fixed (one warm-up launch per renderer configuration in `sarp_mo2_task.ps1`), D175 measured: case
   count alone is within 3% to 32 cases, case weight is not (+6.1% for the demo's five real programs). **Owner question
   (D175):** callable shaders per coverage program in the path tracer's shadow loop, heavy programs kept out of the ray
   dispatch, or accept. Profile `pre11_rows_a`; runs 20261220_035544 to 20261220_050007 marked KEEP.
   **D175 decided provisionally 2026-12-20 (owner away):** (c) accept. Count alone is +2.7% at 32 cases, and OP11's statics are
   alpha tests of similar weight. (a) and (b) are left for later (plan §13, Cutover D175). OP11.4 measures it and OP11.6 splits
   only if the 3% rule fails.
4. **OP11 planning** (§8): Skyrim content consumed by SARP. Write the plan's section and the owner's questions before any
   code. The owner wants the material representation complete before SARP (and later Community Shaders) consumes it.
   **Done 2026-12-20:** the plan's **§11.8** (seven stages OP11.1-OP11.7, design, risks, OP11 Q1-Q12). The owner was away, so
   Q1-Q12 are decided provisionally as recommended (plan §13) until the owner reviews them. The draft file is folded in and
   deleted.
5. **OP11.1, the census: done 2026-12-20** (plan §11.8 "As built, OP11.1"; offline, nothing launched). DEFAULT is 98.8% of
   SaveLab's placed shapes, then ENVMAP, GLOWMAP and MULTILAYERPARALLAX at 0.2% each. There is no parallax-type, CS PBR or
   actor content: SaveLab is vanilla plus Creation Club, and its launches carry no protocol materials. Soft lighting is on 35%
   of placed shapes, and vertex alpha on 81% of the alpha-tested ones. Provisional regrouping: `skyrim_envmap` to OP11.4,
   `skyrim_pbr` to OP11.5. **Next: OP11.2**, the source switch with identical images.
6. **OP11.2a, the Skyrim library skeleton: done 2026-12-20, uncommitted** (plan §11.8 "As built, OP11.2"). New
   `Plugins/Materials/libraries/skyrim/` (`ORGMaterialsSkyrim`: the argument block, its serialization, `SkyrimFunctionFor`,
   `BuildSkyrimMaterial` = `br_openpbr_surface` on the block's surface part), BR's `SkyrimArgumentsFromDescription` bridge, tests
   (`SkyrimMaterialTests`; `MaterialDescriptionGraphTests` "skyrim": 415 descriptions build byte-equal graphs), the boundary audit
   refuses "skyrim" in the generic module. No runtime caller yet, so no launch changed; gate `op11_2` (build, ctest). W264, W265.
   **Next: OP11.2b**, the switch itself (the plan's four numbered items, with the `ToCacheDescription` trap).
7. **OP11.2b, the source switch: done 2026-12-20, uncommitted** (plan §11.8 "As built, OP11.2"). SARP's static materials,
   payload NIF shapes and BRNifly USD prims are `MaterialGraphSourceKind::Skyrim` sources (`Material::CreateSkyrimShared`);
   NIF payload 57 and USD manifest 17 store the source; D111 and W139 closed. Provisional (owner away): the row stays the
   description (W266), the technique stays the description's (W267: 4958 of 41.6k statics differ, alpha-tested sidedness),
   `StaticMaterialIdentity` stays 23, statics carry a default shader part (W269), BRNifly's export limits (W268). Test switch
   `BR_TEST_SKYRIM_SOURCE_OFF=1`; the gate's SaveLab pre side takes `--pre-env`. Gate `op11_2b` as an A/B of one build (HEAD
   cannot read payload 57): identical counts, program identities and picks; captures within launch noise. **Open: D181**, the
   census counts moved from the old reference with the payload regeneration, not with the source (owner: retake the reference
   or bisect with a HEAD generation). **Owner decisions pending:** W267's alpha-test sidedness rule, D181, the schema-24 timing.
   **Next: OP11.3.**
8. **OP11.3a, protocol materials carry library arguments: done 2026-12-20, uncommitted** (plan §11.8 "As built, OP11.3").
   SARP schema 24 (`MaterialShaderSource` on `MaterialBinding`, v23 adapter, both sides); the plugin gathers the shader part and
   the family flags; protocol materials are Skyrim sources with shader inputs (texture slots by identity, W270; foliage from
   `kTreeAnim`, W271). The closed set is measured, not compiled: SARP `ProtocolMaterialProgramSet` + BR `IdentifyContentProgram`;
   legacy 180 members over 54 family maximals, CS PBR 1576 over 576, both past the 64 budget (**D182**, owner: the set's form).
   CS PBR displacement maps do not compile (**D183**). Preprocess opt-in `SARP_PROTOCOL_PROGRAM_SET=report|compile`, off by
   default. Gate `op11_3` (build, ctest 61/61; run 20261220_071314, KEEP). Images cannot change (SaveLab has no protocol content).
   Then OP11.3b once D182 is decided (compile or bind the set; a 0-compile launch with protocol content), or OP11.4.
9. **OP11.3b, the protocol closed set: done 2026-12-20, uncommitted** (plan §11.8 "As built, OP11.3"). D182 decided
   provisionally (owner away; owner to confirm): legacy protocol materials bind their largest coverage-preserving family
   superset (`MaterialGraphSource::bindFamilyMaximal`, options `content-maximal`, SlabCore `CompileOptions::familyMaximal`),
   exact archived programs kept; SARP's preprocess compiles the 78 by default (`SARP_PROTOCOL_PROGRAM_SET=off|report`); 78 > 64
   is **D184**. CS PBR keeps known usage until OP11.5 (W274). D183 fixed in `br_openpbr_surface` (W273); both sets 0 gaps.
   0-compile check: fixture `SARP_TEST_PROTOCOL_FIXTURE` + gate pose `protocol-fixture` (W272); post 0 compiled, 65 maximal
   binds; its pre side cannot settle in 90 s (W275), so that pose's pre/post check fails by construction. Gate `op11_3b`:
   runs 20261220_074150 (ctest 71/71, preprocess 123 programs 0 gaps), 20261220_080528, 20261220_081757 (all KEEP).
   Material.h/.cpp changed: NIF/USD payloads go cold once. **Next: OP11.4.**
10. **OP11.4a, the Skyrim inputs: done 2026-12-20, uncommitted** (plan §11.8 "As built, OP11.4"). `skyrim_base` reads the
   shader part: roughness and F0 from glossiness and specular colour and strength (specular flag only), emission for own-emit
   and glow maps, sides from the double-sided flag (W267's rule, provisional; raster keeps alpha tests two-sided, W277).
   `skyrim_default`, `skyrim_parallax`, `skyrim_glow` built as `br_openpbr_surface` mappings (W276). The shader part rides
   `MaterialDescription::skyrimShader` (not serialized with the description); SARP's static key appends it, schema 24 (W269
   retired). Fixed D185 (BRNifly slots in NIF order), D186 (rows on the proxy's program never went live), D187 (BRNifly USD
   shapes were never Skyrim sources); opened D188, W276-W280. Demo `skyrim-library` (deferred, stochastic, path traced).
   SaveLab references retaken (old set in `build/materials_gate/reference_backup_op11_4a_20261220`; delete once the owner
   accepts the look), D181 closed, D175 holds (0 programmable coverage rows in SaveLab). Gate `op11_4a`, run 20261220_092750
   (KEEP): 26/26; also KEEP 20261220_092200, _092301, _092557, _093614. Owner to review: the provisional values, W277's raster
   sidedness, W278. **Next: OP11.4b** (W279's list: `skyrim_envmap`, Q8's soft-light transmission, the specular mask, decal
   traits; W280 with W138; W278 if SaveLab shows it), then OP11.5.

### 0.3 Build-time census (gate runs 2026-12-17 22:53 to 2026-12-20 01:23)

The census comes from the `phases` of the summary.json files of the 76 gate runs that existed then. It counts gate steps
only. The step agents' own cmake builds and launches outside the harness are not counted. The harness's `build` step is
incremental and averaged 0.1 min.

| Phase | Total | Runs | Mean per run |
|---|---|---|---|
| All gate steps | 11.4 h | 76 | |
| `demo-preprocess` | 4.2 h (37%) | 25 | 10.2 min |
| (of it, recorded-bundle replay) | 3.2 h | 25 | 7.7 min |
| (of it, documents and programs) | 1.0 h | 25 | 2.4 min |
| `demo` (scenario launches) | 2.9 h | 33 | 5.3 min |
| `cost` | 1.6 h | 47 | 2.1 min |
| `savelab` | 1.1 h | 9 | 7.7 min |
| SARP `preprocess` | 0.9 h | 5 | 10.5 min |
| `ctest` | 0.3 h | 17 | 1.2 min |

Every launch spends about 30% of its time in startup and exit: demo launches average 1.2 min of startup and 0.5 min of
exit against 3.9 min of run.

**The full demo preprocess has grown five-fold.** It took 11 min at OP10.5 (run 20261218_170452) and 48-57 min on each of
fix 3's three runs (20261219_211554, 20261219_223101, 20261219_234756). The documents part grew only from 6 to 8-12 min.
Almost all the growth is in the recorded-bundle replay, which went from 5 to 41-46 min. Fix 3 alone spent 157 of its
190 gate minutes in demo preprocesses. The causes, as far as the logs show:

- **The compile manifest only grows.**

  | | OP10.5 | Now |
  |---|---|---|
  | Manifest lines | 4129 | 5985 |
  | Dead lines (name generated files no longer made) | 2641 | 2641 |
  | Live bundles replayed | 1488 | 3344 |

  The live bundles grow with each new pass and with each cost-gating define, because the preprocess compiles both values of
  `PATH_TRACE_PROGRAM_TRANSMITS`, `PATH_TRACE_SCENE_TRANSMITS` and `BR_RAY_TRANSLUCENT_ROWS`. Fix 4 doubles the path
  tracer's main library again for each opted-in kind.
- **The shader store is always full.** At every open since OP10.9 it held 4095 of its 4096 MB (24k variants, 34k
  artifacts). With pre and post bundles, both define values and every scenario in one store, a replay probably recompiles
  what the previous run evicted. With 83 GB free, raising `SARP_SHADER_STORE_MAX_MB` to 16384 is cheap. **Test this first:
  it may remove most of the growth.** Compare the replay time of two consecutive preprocesses with no shader edit between
  them.
- **A change to the registered kinds touches every material shader.** The generated `slabKinds.hlsli` is included by every
  material shader, so fix 3 and fix 4 invalidate nearly every bundle.
- **No per-bundle timing.** The log records the replay's total time but not each bundle's, so the slow ones (likely the
  path tracer's 16 closest-hit unions × 3 libraries) are not identified. Adding per-bundle compile times to the replay
  log is the cheapest next step for the harness.

Resolved 2026-12-20 by the owner: the gate no longer preprocesses at all. Launches compile on demand and are kept few and
small (§3). The full demo preprocess stays for packaging only.

### 0.4 Session mechanics the old session used

- The orchestrator launched one step agent per stage with `model: "opus"`. It verified the reported files with
  `git diff --ignore-all-space --ignore-cr-at-eol --numstat`, committed locally (ClusterLOD/ORG, then BR, then the SARP
  gitlink bump), deleted that stage's uncited gate runs by exact name, and updated memory.
- Agents never commit, stage, push or stash.
- Before every run, agents check free space and stop below 40 GB. They never keep captures on all-scenario runs (about
  56 GB each).
- The auto-mode classifier once refused `materials_gate.py pre-snapshot` without a backup. Copy `pre/` to a backup
  directory first. If a refusal happens, report it and do not work around it.
- The old session's 40-minute keep-warm cron belonged to that session and did not carry over.

## 1. Where things stand

- **OP8 is done** (2026-12-15): OP8.1 to OP8.5. Each has a row in the plan's §17, and §17 has the OP8 close-out row (each gate
  criterion of §11's OP8 row against what was delivered, and what is not met).
  - OP8.1: the external kind per pixel in a `Mix`; covers as each closure kind's role; typed closure extensions; storage
    layout 8.
  - OP8.2: the provider API (provider libraries a module ships as data, `materials::RegisterProviderLibrary`); terrain on it.
  - OP8.3: the example provider module (`Plugins/ExampleMaterialProviders`: a function, a world-planar view its own pass
    writes, a geometry stream as a CLod attribute set behind the host's per-mesh table).
  - OP8.4: contributors as a module API (`materials::RegisterContributorProgram`), full contributor surfaces with records,
    the example contributor module with a coat (`Plugins/ExampleContributor`), opaque instance handles, the provider defaults debug view (output type 80).
  - OP8.5: scripted binds outrank content offers; D65 found; READMEs for the three example modules and the Materials
    module; `docs/scripting.md` has the materials commands and switches; the plan's §8 extension table is as built;
    Materials_Storage_Layout.md §4.1, §10 current; the full gate.
- **Commits.** OP9.1 is BR a13dff1a / SARP b070db9; OP9.2 is BR 366295af / SARP 7b6bf38; OP9.3 is BR d5b3039f / SARP f484c33; OP9.3b is BR c4ff006b / SARP d2c8403. OP9.4's changes are in the
  working tree for the orchestrator to commit (the Terrain submodule, then BasicRenderer, then the SARP gitlink bump with
  `scripts/materials_gate.py`).
  Nothing is pushed. Never push.
- **Done:** OP0-OP5, OP5c, OP6, OP6b, OP7, OP8. Deferred by the owner: decals as geometry (plan §11.2, §13; "the approach to
  decals will be revisited later").
- **OP9 is closed** (OP9.8, 2026-12-16; §17's OP9.8 and OP9 close-out rows). **Next: OP10 (optical features)**, planned in the plan's §11.7 on 2026-12-17 (owner questions answered as recommended); **OP10.1 to OP10.6 are done** (2026-12-17/18, §11.7 "As built, OP10.1" to "OP10.6"; OP10.3 also fixed D133, the one-closure complex pixels' cost, with a fourth deferred pixel list; OP10.4 left D136 open, the path tracer 2-4% slower on unused content; OP10.5 added diffuse and thin-walled transmission and left D139-D141 open; its follow-up fixed D143 and D144 and opened D145; OP10.6 fixed D146, added volumetric subsurface (the `SUBSURFACE` extension, the local fallback in the base colour, the path tracer's random walk; layout 10) and opened D147-D151; D150 (demo `contributor-coat` losing the device) is fixed (2026-12-19, W210: the form pass's occupancy capped by an unused groupshared reservation; full gate 20261219_004614 passes it, its other failures D151 and D155 pre-existing at HEAD, the rest flakes passing on retry). **OP10.7 is done** (2026-12-19, §11.7 "As built, OP10.7"): the multiple-scattering-only profile fitted to SlabCore's walk (g included), `slabSubsurfaceHybrid.hlsli`, the path tracer's hybrid as the default (the walk behind `BR_PT_SUBSURFACE_WALK=1`), D152 fixed; raster's ray traced subsurface pass (`RayTracedSubsurfacePass.h`: ReSTIR on the refraction direction, albedo demodulation, a bilateral filter and temporal accumulation over the classification's complex pixel lists; D154 fixed); open: D153 (the hybrid's per-sample noise), D156 (the path tracer 13-15% slower on content without subsurface since the PT half), D157 (the raster pass over Q5's budget), D158 (scripted transform cadence), D159 (a stalled step while the pass named the pixel list); gate `scripts/gates/op10_7.json`. **OP10.8 is done** (2026-12-19, §11.7 "As built, OP10.8"): D149 fixed by storage layout 11 (a lone `SUBSURFACE` extension keeps the pixel simple, its unit in a 4-word record; every program recompiled once), the classification's subsurface pixel list (both passes dispatch over it), raster's screen-space subsurface pass (`ScreenSpaceSubsurfacePass.h`: the split in deferred, the Burley disc sampled by OP10.7's profile, 4-64 adaptive taps, temporal accumulation, the sun's VSM transmission), chosen where the ray traced pass is not built (`BR_RT_SUBSURFACE=0` for comparison, `BR_DISABLE_CLOD_RAY_TRACING=1` for a no-RT launch); W222-W226; D159 recurs in `subsurface`'s stochastic empty step (open); gate `scripts/gates/op10_8.json`, run 20261219_053026. **OP10.9 is built** (2026-12-19, §11.7 "As built, OP10.9"; close-out pending): D159 fixed (a kept recording's resolver version hint from its capture lease; OpenRenderGraph `IResourceResolver`, BR `PublishedStateResourceResolver`), the preprocess re-targets recorded lines with an older coverage dispatch (D148's class; D148 itself open); SlabCore `SlabDielectric` (Walter 2007 transmission, VNDF sampling, per-side E_R/E_T tables baked, the fifth closure table `DielectricAlbedo`), the `SPECULAR_TRANSMISSION` extension (id 17), the path tracer's refraction, Beer-Lambert volumes and hero-wavelength dispersion (dielectric table by root constant 22, W236), glTF transmission/volume/dispersion and OpenPBR/standard_surface `transmission_*` mappings (scene cache material version 12); raster shows no background through transmission (D160; W237); W227-W237; follow-up 2026-12-19: D161 fixed (the description path lowers OpenPBR's optical inputs; W238), D141's raster half fixed (the demo adds CLod's transparent geometry on demand; gate `blend-draws`), D164 fixed (ClusterLOD: the transparent phase's draw lists as BVH-only workloads, `rayTracingOnlyPhase`, in the ray tracing view's own selection and pure-compute unified culling; W243; the path tracer draws blended instances opaque, D166), D160 fixed (raster half: `RenderedAlphaMode` routes a transmitting program to the forward bucket, `kMaterialCompilerVersion` 3; thin straight through, thick screen-space refraction from the new `Builtin::Color::TransmissionBackground` pyramid (`TransmissionBackgroundPass.h`, with the alpha technique only, 0.13 ms), Beer-Lambert, three-tap dispersion; only programs with extensions compile it; W239-W242), D165 fixed (gate noise floor), D163 measured again (its case binds through `material.program` and stays deferred), D167 (the path tracer darkens gltf-extensions' transmission/volume rows) and D168 (inline-ray straight-through not built) opened; runs 20261219_150016, 20261219_144801, 20261219_145346; gate `scripts/gates/op10_9.json`, scenario `transmission`/`transmission-pt` (raster vs path traced now judged). OP10.9's close-out is done (next bullet); Skyrim content is OP11
  below: a §11.7 with its stage table and owner questions, before any code.
- **OP10 is closed** (2026-12-19, the close-out; plan §17 "OP10 close-out" and §11.7 "OP10 close-out: what is left").
  Full gate (`--profile full`, run 20261219_153514, pre bundle retaken at HEAD da434fe with `--git-head`, run 20261219_151304):
  ctest 198 of 198, full preprocess 46 programs 0 gaps, demo preprocess 0 gaps. Reference retakes (backup
  `build/materials_gate/reference_backup_20261219_op10`): SaveLab `terrain-pt` (D155, owner-approved; run 20261219_153329),
  demo `baselines` (the sheets now drawn in raster, D141, and opaque in the path tracer, D164/D166) and
  `coverage-program-avboit` (its blended card's solid ray traced shadow in stochastic, D164/D166). Fixed at the close-out:
  D169, SARP grass's resolve pass not declaring the fifth closure table (`Materials::Slab::DielectricAlbedo`, OP10.9), which
  failed every `terrain-grass` launch (`GrassRenderExtension.cpp`). Opened: D170 (SaveLab first-use compiles of OP10.7/OP10.9's
  passes), D171 (the demo contributor's first-use compile), D172 (`blend` steps over their allowance). D163 measured on a glTF
  transmission card (cost cases `optical-transmission-gltf` and `-opaque`). Remaining full-gate failures, each an open row:
  D134 and D151 (demo references, owner's call), D172. The open-row classification for OP11 is §6.1. **Next: OP11's
  planning** (§8).
- **Pre-OP11 fix 1: D166 and D168 are fixed** (2026-12-19; plan §11.7 "Pre-OP11 fixes"; gate profile `pre11_rt_glass`, run
  20261219_184238). Blended and transmitting CLod instances are non-opaque with both faces in the TLAS (ClusterLOD
  `CLOD_RASTER_FLAG_RAY_TRANSLUCENT`); every inline ray reads their translucency through one host hook (`ClodHostRayThrough`):
  shadow rays multiply it in (Beer-Lambert between a thick material's faces), single-hit rays pass at random, the path
  tracer passes blended coverage stochastically (W181 removed). Transmitting materials cast no VSM shadow (W245). Demo
  `transmission-shadow` (new): glass passes 0.83 of the sun in raster RT shadows and stochastic. References retaken (backup
  `build/materials_gate/reference_backup_pre11_rt_glass`, run 20261219_174450): `coverage-program-avboit`, `baselines`,
  `reflections`. Opened D173 (inline ray passes +9-11% on alpha-tested content) and D174 (`baselines` path traced launch
  variance at the sheets), W244-W250.
- **Pre-OP11 fix 2: unused features cost nothing** (2026-12-19; plan §11.7 "Pre-OP11 fixes" item 2; gate profile `pre11_cost`,
  run 20261219_200620). The path tracer compiles transmission (the lobe, interiors, walk, hybrid, volume, wavelength) only in
  closest hits whose program can transmit (`PATH_TRACE_PROGRAM_TRANSMITS`) and in ray generation only for a scene with such a
  program (`PATH_TRACE_SCENE_TRANSMITS`); ray passes compile translucency out when no row is ray translucent
  (`BR_RAY_TRANSLUCENT_ROWS`). Path tracer -26% against HEAD on content without the features, within 1-3% of pre-OP10.4
  (programmable coverage +3.2%: the dispatch's five cases, D175); RT shadows and the stochastic trace back to before D168.
  Closed D136, D147, D156, D162, D173; opened D175, W251, W252. The harness keeps pre-side launches out of the compile
  manifests. Next free then: D176, W253.
- **Pre-OP11 fix 3: D139, the thin scattering medium on the GPU** (2026-12-19; plan §11.7 "Pre-OP11 fixes" item 3; gate
  profile `pre11_thin_medium`, runs 20261219_223101 and 20261220_004912). `THIN_MEDIUM` is a registered closure kind with a
  cover role (id 19), opt-in (`materials::RegisterThinMediumKind`): the demo registers it, SARP does not until OP11 needs it.
  A film of a scattering medium behind a GGX interface, read from the walk's baked BRDF table and the blocks derived from it,
  appended to the dielectric table texture (no new resource). New demo scenario `thin-medium` (tinted and milky films over a
  base): raster within 0.024 of path tracing per channel (allowance 0.10). Content without the kind: raster unchanged, path
  tracer +0.8 to +4.6% in the demo, which registers it (D178: its cover role turns the registered cover dispatch on
  everywhere; SARP is unaffected). The kind itself is expensive (D176) and its pipelines build slowly in the driver after a
  shader change (D177). Closed D139; opened D176-D178, W253-W259. Next free: D179, W260.
- **OP9.1, OP9.2 and OP9.3 are done** (2026-12-15), each with a §17 row. OP9.1 covers kind and fit correctness. OP9.2 covers
  texture handles as graph values and record lists (`br_list_count`, `br_list_get_<type>`, `brrecord` in provider
  libraries), plus the demo's `demo.splats` and provider resources declared for the coverage dispatch's ray hits. OP9.3 is the bounded `fold` (sum, `Mix(Parameter)`, argmax,
  `Mix(Exact)` with max at most 4; language reference §3.8), with one list open per body and coordinate, and
  generator version 16; W67's energy-correct `Sink` was attempted and not landed (Cutover W67). **OP9.3b is done**
  (2026-12-15, §17 row): Slab's Turquin compensation replaced by Kulla and Conty's reciprocal lobe (every kind
  reciprocal to 1e-3 on the CPU and the GPU), the average table reduced to two columns, the demo and SaveLab references
  retaken (old set in `build/materials_gate/reference_backup_20261215_op93`). **OP9.4 is done** (2026-12-15, §17 row; §11.5
  OP9.4 "As built"): the terrain's material is the terrain module's document (`terrain_material.mtlx`) in two forms, the
  custom node (`M_terrain`, the default) and the `land` fold (`M_terrain_land`, `BR_TERRAIN_FORM=land`), with an example of
  each (`terrain_examples.mtlx`), and the RVT bake compiles the program's surface slice; LS6 measured (land +47% at SaveLab's terrain pose, 2.1x on the demo's
  direct layers; both kept, Q4). **OP9.3c is done, not kept** (2026-12-15, §17 row): the average table packed into the GGX
  texels' zw (bit-identical, no separate fetch) won nothing measurable on `stress` (-0.2%/-0.8%, inside the launch spread), so
  it was reverted and OP9.3b's cost accepted (D76: the lobe's arithmetic, not the table read). **OP9.5a is done**
  (2026-12-15, §17 row; §11.5 OP9.5 "Split" and "As built, OP9.5a"): brlib surface functions for glTF, OpenPBR and
  Standard Surface; the loader's standard shaders call them; SlabCore's `br_gltf_material`; the glTF importer writes
  `GltfMaterialArguments`, the scene cache stores them (version 5) and programs come from that source
  (`Material::CreateFromGraphSource`). **OP9.5b is done** (2026-12-16, §17 row; §11.5 "As built, OP9.5b"):
  Fresnel and Frame extension kinds accepted (a dispatch per extension interface, applied in every lighting path when a Fresnel or Frame kind is
  registered, CPU twin, bake fit move); `THIN_FILM` and `ANISOTROPY` kinds in the Materials module, registered by the demo
  only then (built in for every host since OP10.1); `KHR_materials_iridescence` and `KHR_materials_anisotropy` through `br_gltf_material` and the importer
  (scene cache version 6). SaveLab's `EvaluateMaterialGroupsPass` +3.8%/+5.1% was launch spread (identical DXIL). The gate's
  `build` step now builds every test executable ctest runs, and the kind-mix brush row's bound is 0.75 (per-pixel at
  OP9.8). **OP9.5c is done and OP9.5 closed** (2026-12-16, §17 rows; §11.5 "As built, OP9.5c"):
  `KHR_texture_procedurals` walked into graphs by SlabCore's `MaterialProcedurals` (primitive and provider nodes;
  graph values are structure; `kGltfMaterialVersion` 3, scene cache version 7); `make_fixtures.py`'s
  `gltf_extensions/`; the `gltf-extensions` and `gltf-extensions-pt` scenarios and the gate's `check_gltf_extensions`
  (tile measures, W131). Raster against path traced fails as known on anisotropy and iridescence (no closure extension in image-based light) and on sheen and
  specular. **OP9.5d is done** (2026-12-16, §17 row; §11.5 "As built, OP9.5d"): the prefiltered environment cubemap was RGBA8 UNorm, clamping the specular IBL at 1; now RGBA16F, its BC6H cache renamed `_prefiltered_hdr_`, the prefilter's samples scaled per mip; IBL bakes Fresnel and Frame extensions; glTF sheen weighted by max colour and IBL diffuse under a cover takes its mean transmission; every `gltf-extensions` row judged again (sheen with W133's allowance). The demo and SaveLab references were retaken (old set in `build/materials_gate/reference_backup_20261216_op95d`, deletable after OP9.6). **OP9.6a is done** (2026-12-16, §17 row; §11.5 OP9.6 "Split", "As built, OP9.6a"): block compressors precompiled, one readback timeline; D83's cause recorded (raster's delta sun on a sharp coat; a lighting change, open); the loader's UsdPreviewSurface built by brlib `br_usd_preview_surface_*`; SlabCore's `MaterialSurfaceShaders` (the standard surface mapping shared by the loader and networks) and `BuildSurfaceNetwork` (UsdShade networks of MaterialX nodes through the node table); procedural `geompropvalue` and `geomcolor` nodes read data, not the working colour space. **OP9.6b is done and OP9.6 closed** (2026-12-16, §17 rows; §11.5 "As built, OP9.6b"): the USD importer reads UsdShade networks (`mtlx` context, `ND_*` ids, UsdPreviewSurface's own nodes) and `sourceAsset` `.mtlx` documents (through `ORGMaterialsMtlx`) into `MaterialGraphSource` (`USDMaterialNetwork.h`); existing UsdPreviewSurface content builds through brlib's functions; displacement and BRNifly content keep descriptions (W138, W139); W93's USD half (float primvars as streams, `st` reads bound as texture sets); manifest version 13 stores the source; `make_fixtures.py`'s `usd_materials/` and the `usd-materials`/`usd-materials-pt` scenarios (`check_usd_materials`, W140 allowances). Next is **OP9.7** (offline program sets and cache formats).
- **OP9.7a is done** (2026-12-16, §17 row; §11.5 "As built, OP9.7a"): the program-set archive (`program_set.bin`, Materials `ProgramSetArchive.h`; replaces `resource_set.txt`, `displacement_set.txt`, `coverage_set.txt`), graph serialization (SlabCore `MaterialGraphSerial.h`), known usage (`MaterialsPrograms/usage/`), BasicRenderer's preprocess API (`LowerMaterialDescriptions`, `PreprocessMaterialPrograms`), the demo's device-free `--preprocess` (gate step `demo-preprocess`; the demo step now fails any post-side compile) and SARP on the API.
- **OP9.7b is done and OP9.7 closed** (2026-12-16, §17 rows; §11.5 "As built, OP9.7b"): by the owner's decision the module reads no XML; MaterialX reads provider libraries, offline into `<library>.mtlx.bin` (tool `MaterialsProviderLibraries`, checked in and staged beside each document; `MaterialsProviderLibrariesCheck`) which `ORGMaterials` loads without MaterialX, or directly where `ORGMaterialsMtlx` is linked and its reader installed (BasicRenderer with MaterialX). After editing a provider library, rerun `MaterialsProviderLibraries <library.mtlx>` (the check test fails until then). Program identities unchanged (demo 59, SaveLab 39). `deploy_demo.ps1` deploys the materials module's folders, and the gate's `demo-preprocess` reads the repository's scenarios; D92 (`BasicTelemetryTests` crash once under -j16) recorded. W146 accepted as open, W147 deferred as ORG work, D90 accepted. Cache trees cold against warm (OP9.7's last exit item) checked: as expected but for D95 (a warm run removes 14 `clod/merged` files). The deployed host and SaveLab store are at OP9.7b, preprocessed (run 20261216_082219); `pre` is HEAD 595628b (OP9.7a), taken at OP9.7b's start (run 20261216_080957).
- **OP9.8 is done and OP9 closed** (2026-12-16, §17 rows; §11.5 OP9.8 "As built"): the docs (language reference §1.9-§1.11,
  the layered study's §7, the READMEs, `docs/scripting.md`, SARP's `docs/preprocessing.md`, the plan's §8, §9 and open-rows
  table); the kind-mix brush row judged by pixel, bound 0.80 (W154); archive entries take the smallest giving
  material's graph (byte-identical archives from one state); the full gate (pre HEAD 50c3fe4): ctest 184/184, demo set and
  SaveLab (every pose, pre,post,pre,post) 0 compiles, timings within the rule; D96 (a path traced endpoint tile at 0.0102,
  once) recorded. The deployed host, the SaveLab store and
  the demo runtime are at OP9.8, preprocessed; `pre` is HEAD 50c3fe4 (OP9.7b), taken at OP9.8's start (run 20261216_090750).
- **CS1 is done** (2026-12-16, §17 row; plan §11.6 "As built, CS1"): cleanup stage 1, public API and formats:
  `MakeCover` takes the closure, which carries its medium's `T(1)`; kind-aware coverage statistics (generator 18);
  the displacement bound derived from the slice per instance (the demo's `displacement_bound` argument is gone);
  per-call `HostNaming` (`SetHostNames` gone); hair on the module API and the module's surface write;
  the archive entry's link picks the registry (archive version 2); `ProgramRuntime::Register` records usage;
  slice analysis through calls; the cost step's 0.005 ms floor.
- **CS1b is done** (2026-12-16, §17 row; plan §11.6 "As built, CS1b"): material rows from programs: a graph-sourced row comes from SlabCore `DeriveMaterialRowTraits` and the program's coverage row, packed by `Material::CreateFromGraphSource` (`GltfRowDescription` deleted); contributor usage through `ContributorOptions::usageOptions` (the preprocess recompiles recorded bundles of renamed programs). NIF and BRNifly content keep descriptions (W139, OP11). Found D101 (a terrain-pt motion capture once; PathTrace spread 10.99-11.90 ms across launches).
- **CS2 is done** (2026-12-16, §17 row; plan §11.6 "As built, CS2"): import correctness: extension factors on the single-scattering lobe (multiple scattering and diffuse from the baked closure); per-slot `KHR_texture_transform`, and anisotropy turns with its texture; the conjugated `UsdTransform2d` fixed; UsdPreviewSurface colour rule from the image header; `standard_surface` in networks; two-channel normals; document streams; repeated library names refused; description coverage UV set; fresh and cached USD descriptions agree (demo-preprocess imports the scenarios' USD files; the USD manifest notices source edits, manifest 15). Also fixed on the way: first-launch compiles after a shader or glTF builder change (the manifest's closest-hit lines name the library whose slots they share, and demo-preprocess builds the scenarios' glTF programs) and raster's image light of a thin film (the anisotropy row has a measured allowance). D109 (a timing-dependent test) open. New: W157-W162. D101's timing part closed by step 0 (launch spread).
- **CS-P is done** (2026-12-16, §17 row; plan §11.6 "As built, CS-P"): cheap SARP preprocesses. A shaders-only mode, separate NIF and USD converter fingerprints, merged regions reused, and the program-set archive's ageing rule (only a preprocess of all of the host's content counts as a generation; archive version 3). Use `--preprocess-mode shaders` where a stage changes only shaders or generated code (§3).
- **CS3a is done** (2026-12-16, §17 row; plan §11.6 "As built, CS3"): host displacement scales, `displacementshader`,
  MaterialX library functions and images in procedurals and USD networks, procedural values as instance data, evaluated proxies,
  provider tests without MaterialX. **A material's displacement is in mesh units unless it reads the host's scale**
  (`br.displacement_scale`, `terrain.displacement_scale`). CS3b is left: W94, W16.
- **CS3d is done** (2026-12-17, §17 row; plan §11.6 "As built, CS3d"): the pre-upscale capture is a 16-frame mean (`capture.hdr` `average`), cross bounds re-derived; the `usd-materials` `openpbr` gold's raster-against-path-traced gap is no material defect; **module shaders read `Materials::Slot::<plane>`**, and each evaluation pass maps its classification's export to the slot (a shader run in a module evaluation pass that read `Materials::Surface::<plane>` reads the slot now; passes outside the module still read the exports or the host's names).
- **CS3e is done** (2026-12-17, §17 row; plan §11.6 "As built, CS3e"): Streamline's frame index per viewport (no more duplicated DLSS constants), evaluation buffers read through `Materials::Slot::Evaluation::*`, option A for the path tracer's provider resources (its library names the registered provider interfaces; 64 of 64 root-constant slots with the demo's example providers, so no headroom).
- **CS4 is done** (2026-12-17, §17 row; plan §11.6 "As built, CS4"): new casters' missing sun shadows after a scene change fixed (CLod's moved and settled casters are reported against the instance transforms the frame's published object buffers hold, `BrCLodInstanceChanges::BeginFrame`; the publication trails the scene by about two frames, so keying on ECS marks left new casters unshadowed). Three workarounds removed; W118 and W119 kept. Opened: D128 (a rebuild of the VSM epoch resets the shadow cache), D129 (the frame placement rebuild after a configuration change, needed by ORG's design).
- **CS5 is done** (2026-12-17, §17 row; plan §11.6 "As built, CS5"): the upscaler's ahead allocation now succeeds for every configuration (Streamline 2.14.16 reads frame 0's constants slot, empty before a plugin's first evaluation; `PrepareFeature` fills all three slots); single-frame `capture.hdr` no longer stalls the render thread (large readbacks copied on a worker, capture conversions and writes outside the job's lock). D128 attempted and reverted (a continued page cache loses most of `record-list-coverage`'s card shadow; lead: the graph placing the atlas's pages anew; patch kept in the CS5 scratch folder `cs5/vsm_d128/`). W119 attempted again and reverted (+12% census, +18% terrain). W10 kept with new data. Every fixed and closed D/W/C row is removed from the docs.
- **Next free numbers:** **D180** and **W262** as of 2026-12-20 (§0; also in the Cutover's §7 header). Fixed and closed rows are removed from the docs (CS5); an ID is never reused.
- **Deployed state.** OP10 close-out (2026-12-19): the deployed SARP host is HEAD da434fe plus the D169 grass fix, the SaveLab store fully preprocessed for HEAD (run 20261219_151304: 46 programs, 0 gaps), the demo preprocessed (state `full`); `pre` is HEAD da434fe (run 20261219_151304). Earlier, CS5 (2026-12-17): the deployed SARP host is CS5's final working tree and the SaveLab store is fully preprocessed for it (run 20261217_172743: 46 programs, 0 gaps; its SaveLab census launch compiled nothing, `EvaluateMaterialGroupsPass` 1.121 ms, +1.7% against the stage start). Before that: the deployed SARP host and the SaveLab shader store were at OP9.5d and preprocessed (OP9.5d's
  preprocess, run 20261216_020700: 39 programs, 0 gaps). SARP's environment cache holds the new
  `sky_prefiltered_hdr_2048_bc6h.dds`, written by OP9.5d's first SaveLab launch (that launch compiled the BC6H compressor
  on first use; later launches load the cache with 0 compiles); the old `sky_prefiltered_2048_bc6h.dds` is unused and
  deletable once no pre bundle older than OP9.5d is needed. The demo was preprocessed from OP9.7a until 2026-12-20, when gate launches went to on-demand compiles (§3); the old rule was to run the gate's `demo-preprocess` step after every build or shader edit (a
  launch that registers a program no earlier launch did still compiles it once; the next preprocess takes it, W146).
  `build/materials_gate/reference` was retaken at OP9.5d (demo default set, which includes the `baselines` and `growth-pt`
  path-traced references, and SaveLab `census,terrain,terrain-pt,terrain-rays,terrain-grass`; `reference/op84_grass` kept);
  its backup `build/materials_gate/reference_backup_20261216_op95d` (18 GB, the OP9.3b set) is deletable after OP9.6.
  `build/materials_gate/pre` is HEAD b64e7e5 (OP9.5d), taken at OP9.6a's start with `--git-head`; retake it at the next stage's start. OP9.6a deployed and preprocessed (run 20261216_033317) and rebuilt the deployed `sky_prefiltered_hdr_2048_bc6h.dds` with 0 compiles. OP9.6b deployed and preprocessed (full build run 20261216_042114, preprocess run 20261216_042323: 39 programs, 0 gaps; NIF payloads rewritten by the fingerprint); `pre` is still HEAD 2d094f2 (OP9.6a), taken at OP9.6b's start (run 20261216_034828).

## 2. Read these, in this order

1. [Materials_Overhaul_Plan.md](Materials_Overhaul_Plan.md):
   - §11's phase table (OP9's, OP10's and OP11's rows), §11.7 (OP10's stages, its "References" subsection: one primary paper or spec per feature with costs and fit, and owner questions), §11.5 (OP9's stages and their "As built" notes, and "Open rows folded in, and
     those left out"), §9 (authoring and content: OP11's starting point), §8 (the extension points as built at OP9's close).
   - §13, the decisions: OD1-OD32, LS1-LS6, the OP7.3 rulings, "Blend approach", the decal review, OP8 Q1-Q4.
   - §17, the status rows, especially OP9.1 to OP9.8 and the OP9 close-out row.
2. [Materials_Cutover.md](Materials_Cutover.md) §7: defects and workarounds. Next free numbers are in §1 above.
3. [Materials_Layered_Study.md](Materials_Layered_Study.md) (LS1-LS6: `fold` and the `land` function are OP9's) and
   [Materials_Language_Reference.md](Materials_Language_Reference.md).
4. The module READMEs: `Plugins/Materials/README.md`, `Plugins/ExampleMaterialKinds`, `Plugins/ExampleMaterialProviders`,
   `Plugins/ExampleContributor`, `Plugins/Terrain`.
5. SARP's `AGENTS.md`, BasicRenderer's `AGENTS.md`, `docs/scripting.md` ("The materials scenarios"), and SARP's
   `docs/preprocessing.md` ("Cache identity", "Verifying a change": OP9 changes cache formats).
6. The gate harness: SARP `scripts/materials_gate.py --help`.
7. Claude memory, `materials-overhaul-project.md`: the commit log per stage and the owner's decisions, as they were made.

## 3. How the work runs

The previous session acted as an orchestrator: one step agent per stage does the code and the gates, and the orchestrator
commits and talks to the owner.

- **One fresh step agent per stage.** It gets a full brief: the standing rules (§5), the harness, the batching rule, the
  workaround rule, and the previous agent's handover. OP8.5's brief is a good template for a close-out.
- **Batching (owner rule, 2026-12-12).** Large batches of code work within a stage; between substeps, a targeted build plus
  one test of the changed behaviour; the full gate once per phase.
- **Each stage writes its own gate profile (owner, 2026-12-18).** At the stage's start the step agent writes
  `scripts/gates/<stage>.json` (e.g. `op10_5.json`; `op10_4.json` is the worked example) and gates with
  `python scripts/materials_gate.py --profile <stage> --keep-runs 40`. The profile names the steps, the demo scenarios, the cost
  cases, the SaveLab sides and poses, the ctest regex and the preprocess mode, and its `description` says what the stage touches
  and why each skipped part is skipped (format: the harness docstring, "Profiles"). Command-line options override it. The close-
  out gate is `--profile full`. A stage brief says "write your stage's gate profile". Every run's `summary.json` has `phases`
  (where the gate's time went); `--rejudge RUN_DIR` re-judges a run's kept captures without launching. Profiles set
  `fast_exit` (W186: launches are stopped after "Cleanup complete"; `--no-fast-exit` reverts), and demo judging overlaps the
  later launches (W185; `--judge-workers 0` reverts).
- **Gate scope per stage (owner, 2026-12-15).** A stage runs only the gate parts that could catch a regression in what it
  touches. The agent writes down what the stage touches first, picks the checks, and says why each skipped one is skipped.
  - Always: build, ctest, and the demo scenarios that exercise changed code, plus a quick smoke of the remaining demo set
    when program compilation or binding changed.
  - SaveLab only if the change reaches what SaveLab renders, with the poses that cover it, and one pre,post pair unless that
    pair is within about 1.5x of the 3% threshold.
  - Cost cases and hdr-noise only if the stage changes per-pixel work.
  - The gate's `preprocess` step is SARP's content preprocess. Run it only for a stage that changes how Skyrim content
    becomes materials (the NIF converter, SARP's asset bridge, the lowering, recipes), and at close-outs. It is never needed
    for shaders.
  - The full gate at a phase's close-out (`--profile full`): `pre-snapshot --git-head` first; then deploy, preprocess,
    full-build, ctest, the demo set, SaveLab `--sides pre,post,pre,post` on every pose (`terrain-grass` included), cost,
    hdr-noise; always `--keep-runs 20` or more. The pre-snapshot copies the **deployed** host and the built demo into the
    pre bundle and reverts only shader and module trees to HEAD: with a stage's work built and not yet committed, add
    `--keep-exes` (keeps the bundle's HEAD exes), or the pre side is the stage's exes on HEAD's shaders (OP10.6's full run
    20261218_223901 did this; its pre/post lines are not a comparison).
- **Identical A/Bs are skipped (owner, 2026-12-20).** Before savelab, cost and hdr-noise the harness checks `ab_identical`
  (pre bundle exes and shader trees against the deployed and built ones); if they match and no --pre-env/--post-env is given,
  savelab runs one post launch per pose and cost and hdr-noise report INFO "not judged" (`--force-ab` overrides).
- **The demo's program-set archive** goes stale with any generator, compiler or kinds bump and the gate never rebuilds it
  (D196): after such a bump, run `BasicRenderer_gate.exe --preprocess --preprocess-documents <SARP>/BasicRenderer/Scripting/Scenarios`
  from the runtime dir with `ThirdParty/NvPerf/bin/x64` on PATH (about 50 minutes after generator 20) before judging the demo.
- **Launches compile on demand (owner, 2026-12-20).** The gate runs no shader preprocess. `demo-preprocess`,
  `--preprocess-only/--preprocess-list`, `--preprocess-mode` and the `demo-preprocess state` check are gone from the harness.
  Every demo, cost and SaveLab launch compiles what it uses, and the store keeps it: an artifact is reused while every file
  its build read is unchanged. So a launch pays only for the pipelines it uses that the edit made stale, and **gate time is
  set by how few and how small the launches are**:
  - Pick only the scenarios, cost cases and poses that exercise what the change touches.
  - Narrow a MaterialBaselines scenario to the modes the change reaches: `--scenarios baselines@deferred_vsm,glint-ibl@pathtraced`.
    Only those modes compile and render; their captures are compared with the reference's subtrees of those modes, and the
    scenario is left out of the cross-scenario and cross-mode checks (groups, twins, terrain pair). `--update-reference`
    refuses narrowed scenarios.
  - Leave the path tracer out unless the change reaches it: one closest hit takes about 90 s to compile (2026-12-18).
  - Compile cost, not queueing, bounds a cold launch. Measured 2026-12-20 with an unused `static const` in `deferred.hlsl`:
    `thin-medium` compiled 5 deferred permutations, concurrently, in 45 s. Run one at a time they took 0.8, 8.6, 14.9, 20.8
    and 39 s (84 s together), so the slowest permutation alone sets the wait. Scenario timeouts no longer count frames that
    begin with shader compiles pending (scripting `FrameScheduler.TimeoutTime`), so a cold launch passes first time: that
    run's first launch took 59.7 s and the next compiled nothing.
  - Compile rules: a compile is judged only when a later launch of the same run and side compiles an artifact an earlier one
    already compiled (the store did not keep it). SaveLab reports compiles and no longer fails on them. Captures wait for
    compiles (`WaitUntilStable`), and the samplers wait before they time.
  - Cold launches: gate launches set `SARP_SCHEDULER_SHADER_CONCURRENCY` to every core (the runtime default is 2). The 90 s
    wall limit is extended while the launch log shows compiles finishing (`COMPILE_GRACE` 45 s, up to `COLD_LAUNCH_MAX` 900 s).
    A demo, cost or SaveLab launch that fails having compiled is relaunched once, warm (`--no-retry-cold`). A killed
    launch keeps what it compiled, because the store rescans unsaved pack tails at startup.
  - `BasicRenderer.exe --preprocess` (the whole compile manifest and every document's programs, about 50 min after a kinds
    change) stays for packaging (`scripts/deploy_demo.ps1`) only. Its `--preprocess-only/--preprocess-list` modes and the
    state file (`demo_preprocess_state.txt`) were removed from the exe (2026-12-20).
  - Checking a path tracer closest hit with DXC directly (OP10.6, 2026-12-18): a scratch folder of junctions for the include
    prefixes (`MaterialsHost`, `CLodHost`, `VsmHost`, `OitHost`, `TerrainHost`, `StochasticHost` to `shaders/host/*`;
    `MaterialsKinds` and `MaterialsPrograms` to the runtime's `generated/`; `ORGModuleServices` to
    `VsmShaders/ORGModuleServices`), first on the include path, then the runtime's `shaders`, `shaders/include` and root,
    with the defines from the failure's log line. Resource names (`Builtin::`, `Materials::` ...) stay undeclared without the
    renderer's preprocessor; every other error is real.
- **Known non-materials errors are judged run-wide (owner, 2026-12-15; W87).** A post launch's error counts as pre-existing
  only if the same normalised message appears on a pre launch of the same run and it is a known non-materials error: D60's
  static-streaming messages (`RUN_WIDE_KNOWN_ERRORS`). Post-only, or a post rate above 2x pre's, fails. Every occurrence is
  reported (`savelab errors D60`). All other errors keep the per-pose rule.
- **Committing** is the orchestrator's job, never the agent's.
  - Order: submodules first, then BasicRenderer, then the SARP gitlink bump.
  - Stage explicit paths, or `git add -u` with exclusions, then compare the staged list with the agent's list.
  - Messages: BR `Materials OP9.x: ...`; SARP `Bump BasicRenderer: materials OP9.x ...`; CLod and Terrain name no material
    or host concept. No attribution lines.
- **Owner decisions.** When an agent's report raises decisions that are the owner's, ask the owner, then forward the
  answers verbatim in intent. Record decisions in the plan's §13 and in memory.
- **Watching agents.** When an agent says it is "waiting on its own background work", check its processes (python,
  SARPRendererHost, BasicRenderer, ninja). The harness bounds each launch to 90 s.

## 4. Owner decisions that shape the remaining work

- **Scope (2026-12-14):** don't focus on Skyrim/SARP-specific work. The goal is a material library in good shape that can
  represent everything needed, not a perfect SARP implementation yet. This weighs on how OP9 is staged (§8).
- **OD27 (i):** example modules stay in-tree; the C forms of the services (C shader service, root ABI version, exports as C
  descriptors) land with the first out-of-tree module. Not built in OP8.
- **OP8 Q1-Q4** (plan §13): Q1 (b) contributors with full surfaces, proven by an in-tree example, SARP grass stays one slab;
  Q2 (c) named geometry streams as CLod attribute sets behind a host table; Q3 (c) covers as each closure kind's role plus
  typed per-closure extensions; Q4 (a) provider libraries as MaterialX data the host registers.
- **OD28:** terrain is a thin graph over `terrain.surface`. Its layers stay terrain HLSL until OP9.
- **OD29:** the terrain module supplies what BR needs; BR registers it (done through provider libraries in OP8.2).
- **OD31:** no mesh blending in SARP yet. The first real user is **Community Shaders** through the owner's ORG-native fork
  (github.com/panthuncia/skyrim-community-shaders, branch `org_integration`); read it as a shallow clone in scratch, as data.
- **OD32 / decals:** the screen decal path is deleted; decals as geometry are deferred by the owner (2026-12-14).
- **LS1:** custom surface nodes now (built, OP7.2); a bounded `fold` over record lists in OP9.
- **LS2:** a custom node's coverage and displacement slices are optional, and so is its CPU twin.
- **LS3:** texture handles become graph values; measure only the incremental cost.
- **LS4:** the first `fold` combines are `sum`, `Mix(Parameter)` and `argmax`; `Mix(Exact)` only with an explicit max.
  Record every limitation this leaves.
- **LS5:** programs stay per-pixel; materials that need sharing are custom-node use cases. Track terrain performance lost.
- **LS6:** build both the fold-based `land` function and the custom-node terrain in OP9 and measure both at the terrain pose.
  **Both are kept** (OP9 Q4, 2026-12-15), each with a somewhat complex example; the measurement is recorded, nothing deleted.
- **OP9 Q1-Q3 (2026-12-15, plan §11.5 and §13):** Q1: only the Materials module links MaterialX at run time
  (`ORGMaterialsMtlx`), so `.mtlx` documents load directly (amends OD14; provider libraries move onto MaterialX in OP9.7); no other module
  or library links it. Q2 (b): content caches store the material's source, the program set is its own archive keyed by
  program identity and generator version (amends OD9). Q3 (a): today's eight glTF extensions plus iridescence and
  anisotropy; `dispersion` and `diffuse_transmission` refused with a diagnostic; `KHR_materials_variants` out of scope.
- **Reciprocal compensation (2026-12-15):** Slab's Turquin multiple-scattering term is replaced by a reciprocal Kulla-Conty style
  compensation, in OP9.3b, before OP9.4, so references are retaken once before the terrain work. Done (OP9.3b); Slab's
  specular sampling stayed pure VNDF (the plan's cosine-share mixture measured worse, §17 OP9.3b).
- **Blend approach (2026-12-14):** both looks are policies and CS's is the target; opt-in default kept for now (W74); raster
  only (W59, W75); CS-1's depth push a global setting, off by default (W72).
- **Rough lobes in raster (2026-12-18):** the gap between raster and path tracing on rough and hazy lobes (raster's
  image-based light has no floor, so their spheres go dark on the lower side; W174, `haze-mtlx`'s 0.12 allowance; run
  20261217_232835) is deferred by the owner to the later lighting stage, with D83 and W140.
- **Open owner questions from OP7.6b**, unanswered, conservative options in place: the opt-out default (W74), the push as a
  per-source parameter (W72). (D46's bound split was accepted by the owner on 2026-12-14; W67 keeps the energy-correct Sink.)

## 5. Standing rules (owner's, all mandatory)

- **Off-limits files.**
  - Never stage, stash, revert or edit the hair session's files: `Plugins/Hair`, `Scripting/Scenarios/hair/*`,
    `docs/hair.md`, `shaders/host/hair/*`, `src/Integrations/Hair/*`.
  - Never stage PyNifly, `docs/material/2023 Siggraph - Substrate-1.pdf`, `__pycache__` or SARP `prof.py`.
  - `RendererLifecycle.cpp` differs only in line endings: leave it out of commit lists.
  - Never use git stash.
- **Runs.** Each run under 60 s (90 s per launch is the harness's hard bound); few runs, each with new information, no
  confirmatory repeats; small scenes only, never Zorah.
- **Timing.** Timings come only from the statistical profiler. The regression rule is 3%.
- **No on-demand compiles in renderer designs.** A shipped system compiles every variant up front from known usage; a
  first-use compile after a packaging preprocess is a defect. Gate launches are exempt (owner, 2026-12-20): they compile on
  demand (§3, "Launches compile on demand").
- **Workarounds and defects.** Log every workaround as a W row and every defect as a D row. Don't stop to fix each one, but
  flag them to the owner.
- **Interfaces.** No `.v2` names: change interfaces in place. CLod names no material concept, and no terrain or host-bin
  concept in its public headers.
- **Cleanup.** Delete each stage's scratch after commit; keep `reference/` (with `reference/op84_grass`) and `pre/`.
- **Processes.** Stop only processes you started, by pid. The csbuild python processes are not yours.
- **Pre-approved.** Deploy (`build.cmd 16`) and `scripts\sarp_mo2_preprocess.cmd` may run without asking, but not while an
  agent builds.
- **GPU.** GPU tests are allowed, with one compute queue per process.
- **Library over SARP polish** (owner, 2026-12-14): library and renderer capability first. Loosening a gate rule is OK only
  if it does not change the correctness of what is judged.

## 6. Open rows

Materials_Cutover.md §7 has each row's reason and exit. Grouped:

- **OP8's own:** W89 (provider resources are the union over
  the run's programs), W92
  (CLod's attribute sets keep UV-set names), W93 (glTF `_name` attributes), W94 (screen and instance view addressing not
  built), W95 (only the demo registers the example modules), W98 (the defaults view in program bins
  only), W99 (the example contributor is raster only).
- **OP9.1's:** W67 (Sink not energy-correct: residual recorded with the design; OP9.3's two attempts recorded there), W100 (fuzz lobe furnace allowance), W101
  (closed-form layered albedo bound).
- **OP9.2's:** W105 (the coverage raster interface and
  hits declare the whole union), W106 (no streamed texture is read through a data handle yet), W107 and D69 (the
  `LoadTexture` callback never fires for a texture with no streaming id).
- **OP9.3's:** D71 (`ModulePublicationTests` failed once under -j16, passes alone).
- **Gate state and flakes:** D60 (static streaming's "owned groups but no selectable pages", judged run-wide, W87), D62
  (demo launches failing at frame 2 after the first attach), D65 (`program-kinds`' A/A pair above the 1% HDR rule in some launches, surfaces identical). Older flakes, each passing on one retry: `BasicTelemetryTests`
  0xc0000409 under -j16; the GraphHost submission error in `custom-surface-pt` and
  `blend-pt`; D33 in `terrain-pt`; D31's shutdown leak; C1 in `resize`; D20a and D20b; full-build's locked outputs (another process holding an obj or test exe);
  `OpenRenderGraphExternalResourceTests` under -j16 (D53); demo `displacement` on the first launch after a preprocess
  (D54); `custom-surface`'s w1 step a few percent over its history-noise allowance (surface planes identical). SaveLab's
  `upscaled-hdr` is reported, not judged (D48); `terrain-rays` stays bimodal (D50, D51).
- **OP9.5-OP9.8's, by owner decision:** W146 (accepted open), W147 (deferred, ORG), D83 and W140 (a lighting stage), W133 and W136 (accepted), W134 (deferred), D90 (counts as a range). For OP11: W138, W139, the NIF payload's
  source. Outside materials: D95. OP9.8's: D96, W154. The plan's §11.5 open-rows table has the rest.
- **OP10's:** OP10.1 retired W134, W128 and W157's sampling part and closed D131 by its report (the bit
  `optical_inputs_ignored`; lowering the dropped inputs is OP10.9's). Opened by OP10.1 and OP10.2: W166-W171 and D132. W140's
  `openpbr` gold now reads 1.29 against path tracing's 1.39 of the base (err 0.080, was 0.103); its allowance stays. OP10.5
  takes OP9 Q3's `diffuse_transmission` refusal and OP10.9 its `dispersion` one (plan §11.7).
- **CS2's:** W157 (isotropic sampling of anisotropic lobes; the film's l . h and averaged-F0 diffuse), W158 (proxy row keeps the first transform), W159 (signed and grey-alpha two-channel normals read as authored), W160 (description coverage reads both textures on one set), W161 (unreadable headers keep the rgb-output rule), W162 (the repeated-name scan is a small tokenizer).
- **From OP7:** W59-W65 and W75 (the path tracer composes nothing; reflection hits not composed), W61, W68, W69, W76
  (compose cost), W70-W74 (the depth push), D42, D43, D49.
- **Earlier:** W28, W30, W31, W34, W42, W44, W46, W47; D33, D38. W111 (OP9.3b's two loosened GPU bounds).

### 6.1 OP10 close-out: the open rows classified (2026-12-19)

Every open D and W row in Materials_Cutover.md §7 after the close-out's sweep, re-read against the tree at HEAD da434fe:
(a) must be fixed before OP11 consumes Skyrim content, (b) can wait or is accepted, (c) needs an owner decision. Rows that
share a reason share a line. The C, P and A rows (C1, C6, C8, C9; P2, P3; A1, A2, A4-A6) are older cleanup, flakes and
future work: (b).

| Class | Rows | Reason |
|---|---|---|
| (a) | D38 | SaveLab's statics convert to different programs per launch. **Fixed 2026-12-20** (plan §11.7 "Pre-OP11 fixes" item 5): the normal decode came from a predicted texture format (D180). OP11 moves every static onto library programs and judges them by program and row counts; the conversion must be deterministic first. |
| (a) | D111 | NIF payloads differ by three uninitialised bytes per material between runs. OP11's gate verifies cache trees cold against warm; fix it with OP11's first NIF converter change (it moves the fingerprint anyway). |
| (a) | D170 | The first SaveLab launch after a full SARP preprocess compiled four pass pipelines (OP10.7's and OP10.9's new passes): the SARP preprocess only replays what launches recorded. **Fixed 2026-12-20:** one warm-up launch per renderer configuration. OP11 changes every static's program; its preprocess must leave nothing to compile on first use. |
| (a) | D175 | The coverage dispatch costs in proportion to its case count in every inline ray pass and the path tracer's any-hits and shadow query (pre-OP11 fix 2: +3.2% path tracer at five cases against one). OP11's content has many programmable coverage programs: measure at its case counts before it lands. (D136, D147, D156, D162 and D173 were fixed by pre-OP11 fix 2.) |
| (c) | D134, D151 | Demo `terrain`, `terrain-rays`, `terrain-displacement` (D134) and `displacement`, `displacement-rays` (D151) differ deterministically from their OP9.5d references, cause unknown, entered between OP9.8 and OP10.6; they fail every full gate. Decide: bisect (several builds and cold demo preprocesses) or accept and retake those references. |
| (c) | D176, D177 | THIN_MEDIUM (pre-OP11 fix 3, D139 built; the demo registers it, SARP does not): its own per-pixel cost (after fix 4, deferred shading 13.0 against 1.5 ms on a full-screen card, the path tracer 15.2 against 9.3) and its pipelines' long driver builds after a shader change (up to 48 s cold). Decide whether these block OP11 content that uses the film. (D178 closed in fix 4: it was D175's case count, D179.) |
| (c) | W64, W72, W74 | The open OP7.6b blend questions (the opt-out default, the depth push per source); OD31 keeps mesh blending out of SARP, so they can wait, but only the owner can answer them. |
| (b) OP11's own work | W138, W139, W158, W160 (W208 retired at OP11's close-out) | The description path's limits (USD displacement, BRNifly content, per-slot transforms, one coverage UV set, dropped subsurface fields) are what OP11's lowering replaces. |
| (b) accepted or recorded | D76, D90, D157, D163, W67, W100, W101, W111, W133, W136, W146, W154, W174, W176 | Accepted by the owner or recorded under OP10 Q5 ("measure, do not block"). |
| (b) later lighting stage | D83, D85, D145, W140, W157, W171, W175, W180, W188, W191, W198, W222, W223 | Raster's lighting approximations against the path tracer; the owner put them in a later lighting stage (2026-12-18). |
| (b) optical follow-ups | D140, D153, D167, W166-W170, W172, W173, W177-W179, W182, W183, W189, W190, W193-W197, W199, W203-W207, W209, W211-W221, W224-W236, W238-W250 | Limits of OP10's features as built, each with its exit; none is on OP11's path (Skyrim content uses no specular transmission, subsurface or dispersion yet). W179 and W205 were re-stated at the close-out; W199's exit is unblocked (D141 fixed). |
| (b) outside materials | D20, D60, D128, D129, D148, W87, W147 | Static streaming, VirtualShadows, ORG, hair; owned elsewhere. |
| (b) gate flakes, one-offs and rule overruns | D171, D172, D174, D17, D22-D25, D29, D31, D33, D42, D48-D51, D53, D54, D62, D65, D69, D71, D75, D86, D89, D92, D96, D99, D101, D109, D121, W20, W30, W34, W35, W42, W65, W131, W165, W184-W187, W201, W202 | Intermittent or harness-side; each passes on a retry or is judged by its own rule. |
| (b) design debt with an exit | D21, D26, D30, D43, D138, D158, W1, W4-W6, W9, W10, W12, W14, W16, W17, W21, W24, W25, W28, W31, W33, W36, W44, W46, W47, W51, W52, W56, W57, W59-W63, W68-W71, W73, W75, W76, W89, W92-W95, W98, W99, W105-W107, W112-W115, W117-W120, W125, W159, W161-W163 | Working as recorded; none blocks OP11. Watch in OP11: D21 (micromaps for retextured placements), D30 (runtime dispatch growth for unseen content), W14 (class 2 content has no mask), W89/W105 (provider unions), W163 (a shaders-only preprocess misses edited files). |

## 7. Hair onto the module API: done in CS1

CS1 moved hair's registration onto `materials::RegisterContributorProgram` with `GetContributorProgramHost()`, pointed
`hairSurfaceWrite.hlsli` at `MaterialsShaders/include/materialSurfaceWrite.hlsli`, and deleted the OpenPBR overload and
`shaders/Include/slab/surfaceContributor.hlsli`. Hair also passes `BrSurfaceHostNaming()` to
`WriteInterfaceResources` (per-call host naming).

## 8. After OP11: the overhaul plan is done; OP11 (Skyrim content) closed 2026-12-20

**OP11 is closed** (plan §17 "OP11 close-out"). With it every phase of §11 is done (OP0-OP11). What is left:
- **The owner's review** of OP11's provisional decisions (§0.0).
- **Compile time and the shader cache**, which the owner asked for next (2026-12-20, with D193 (a)). Two numbers to start from: the
  CS PBR set's 384 programs take about 100 minutes cold, and the default set (547 programs, 6732 shader compiles) took about
  2 hours after generator 20 (run 20261220_165411). Done: SARP's preprocess compiles `all` by default since CT8 (2026-12-21).
- **The close-out's regressions:** D197 and D196 (§0.0 item 13).
- Open rows are carried in Materials_Cutover.md §7. OP11 left W266 (which keeps W158 and W160 open), the open rows of W276-W297, and D189, D190 and D193-D198,
  each with its exit.

The OP11 planning brief follows, for the record.

### 8.1 OP11 planning brief (OP10 done)

The owner reordered the plan on 2026-12-17: the optical features come before Skyrim content. Skyrim content was OP10 and is
now OP11 (every doc renumbered). **OP10 is planned** in the plan's §11.7: a survey of each feature per consumer, the per-feature
template, the subsurface design (Zhang and d'Eon's SIGGRAPH 2025 hybrid where hardware ray tracing is available, screen-space
Burley diffusion without it, the path tracer's random walk as the reference for both), nine stages and owner questions OP10
Q1-Q12. A research pass on 2026-12-17 added §11.7's "References" (one primary reference per feature, in the manner of the
glint paper and the subsurface talk) and changed the stages accordingly: spherical-cap VNDF sampling and Cocco et al. 2024's
major-axis IBL for anisotropy, OpenPBR's formulas for F82 and the coat, OpenPBR's planned haze inputs, glints and sheen in IBL
added to OP10.3, a table (not a closed form) for the thin medium, Xie et al. 2020's adaptive sampling for screen-space SSS,
OpenPBR's subsurface conversion. Each stage reads its rows there first. **The owner answered Q1-Q12 on 2026-12-17, all as recommended** (plan §13); OP10.1 (anisotropy and thin film completed) and OP10.2 (Fresnel
and coat corrections) are done (2026-12-17). OP10.3 is done (plan §11.7 "As built, OP10.3": W171's cause, haze as `br_haze`, glint image-based light, off by default for its cost; sheen's single lookup rejected; D133 fixed: one-closure complex pixels have their own pixel list and a permutation sized for one closure, 2-3x cheaper; W176 records Q5's budget still missed on full-screen extensions; Q3 (b) estimated at half of (a)'s cost, (a) kept; D132 closed as launch noise, `growth-pt` judged by tile_share; D134 open: demo `terrain`'s layers step differs from its reference on the pre side too). OP10.4 (the interior contract) is done (plan §11.7 "As built, OP10.4": the transmission lobe and the path tracer's continuation compile out until a kind transmits; `INTERIOR` and layout 9; identical images; D136 open: the path tracer 2-4% slower on unused content, cause not found; D134 confirmed not OP10.4's). Next: OP10.5 (thin-walled, diffuse transmission, the thin medium), the first stage whose content uses the lobe; its gate profile starts from `scripts/gates/op10_4.json`. D131 (USD's description path drops optical inputs silently) is OP10's to fix.

**OP10 is done** (2026-12-19). What OP11 starts from: every optical feature of §11.7 in the library and in the six consumers as built (anisotropy, thin film, F82 and coat, haze, glint IBL off by default, the interior contract, thin-walled and diffuse transmission, volumetric subsurface with the ray traced and screen-space passes, specular transmission with volumes and dispersion; storage layout 11, `kMaterialCompilerVersion` 3), the classification of the open rows in §6.1 (class (a): D38, D111, D166, D170 before or at the start of OP11; class (c): the owner's calls), and these deferred plan items: the thin medium's GPU side (D139) and inline-ray straight-through (D168).

**OP11 is planned in the plan's §11.8** (2026-12-20): starting point, goals, the Skyrim library's design, seven stages with
gate scopes, owner questions OP11 Q1-Q12 and risks. The owner was away, so Q1-Q12 are decided provisionally as recommended
(plan §13) until the owner reviews them. OP11.1, the census, is done (§11.8 "As built, OP11.1"); the next stage is OP11.2.
The text below is the planning brief §11.8 was written from.

The plan's §11 row: "The Skyrim library and SARP's lowering (§9), SARP's static and protocol materials through library
graphs and OP9.7's program sets, SARP's cache formats, SARP's grass opting into a coat if its content wants one (OP8 Q1).
SARP binds its surface names and identity through OP6b.4's host hook (§11.1)." Gate: SARP statics and protocol materials
render through library graphs; cache trees verified as `docs/preprocessing.md` describes; SARP's identity readers
unchanged in output. §9's SARP bullet lists the library's functions (one per lighting-shader type).

What OP11 inherits from OP9 (each row's exit is in Materials_Cutover.md §7):
- **The NIF payload's source:** NIF payloads store the `MaterialDescription` (Q2 (b) names it as today's source); making it a
  generic source (a Skyrim library call and its arguments) is SARP's lowering, with a payload version bump.
- **W139:** USD materials under BRNifly metadata keep the description path (Skyrim's shader flags, decals, parallax and
  object Reyes have no library function yet). W138 (USD displacement keeps descriptions) is related.
- The scope rule still holds (owner, 2026-12-14): library capability over SARP polish. Owner decisions to carry in: OD31 (no
  mesh blending in SARP yet), OP8 Q1 (grass stays one slab unless its content wants a coat), D83 (raster's point sun;
  deferred to a lighting stage, W140's allowances retire with it), W146 accepted open, W147 deferred as ORG work.

Questions OP11's planning will likely need from the owner: the Skyrim library's function list and which lighting-shader
types come first; whether the NIF payload stores a library call (Q2 (b)'s form) or a graph table; whether material rows move
onto programs in OP11 (as graph-sourced rows did in CS1b) or stay descriptions; how SaveLab judges a change of every static's program (references
retaken once, as OP9.3b did).

## 9. Traps worth knowing before touching code

- **Terrain (OP9.4).** No `static` caches of large structs between node calls in program HLSL: they read back zeros in
  some programs; the layer nodes build their context per call. Splitting `TerrainEvaluateSurface` into helper functions with a context struct cost +19% of
  `EvaluateMaterialGroupsPass` with the same program text (W119): time a terrain shader refactor at SaveLab's terrain pose.
  The demo terrain has no RVT unless `BR_DEMO_TERRAIN_RVT=1`, so the land form's RVT path is exercised only by
  `terrain-displacement` and SaveLab. `materials_gate.py savelab --passes` must list only passes that run every frame: a
  sample is rejected unless every listed pass is in it, so the RVT bake passes (request-driven) leave a launch with no
  profile. SaveLab's first launch after a shader edit is timed while programs are pending (0.74-0.77 ms readings): judge the
  second.
- **Folds (OP9.3).** A parameter fold merges in program (`materialFold.hlsli` `MaterialsFoldMerge`, through the fit's
  closure merge), so any host that runs such a program's surface slice needs the `SLAB_TABLE_*` fit tables bound. The fold
  scenarios need `BR_DEMO_SPLATS=1`. Cellnoise lattices at integer coordinates put a flat floor on a cell boundary, where
  raster and path tracing pick different cells (`fold_layers.mtlx` offsets its stochastic sample by half a cell). The
  argmax glint is judged at 64 px tiles: glints alias at 16 px.

- **Record lists in the demo (OP9.2).** `demo.splats` registers only with `BR_DEMO_SPLATS=1`. Without it a list read
  links unbound and takes its default: the card in `record-list-coverage` vanishes, and the floor in `record-list` shows
  no splats. The gate's `check_record_list` judges the coverage card by where it sits: its world x, rebuilt from linear
  depth, must span -0.6 to 0. It also requires the virtual shadow map's and the rays' floor shadows to agree. A card that
  looks whole in the image is already the cut card, since only the west half of the 1.2 m card is drawn.
- **Scripted and content binds (OP8.5).** A scripted `material.program` bind holds its rows against content
  offers until `material.unbind`. A test that wants a row's content program back must unbind first.
- **The example modules are opt-in in the demo.** `BR_DEMO_EXAMPLE_PROVIDERS` (`startup`/`late`) and
  `BR_DEMO_EXAMPLE_CONTRIBUTOR=1` register shader prefixes before anything compiles; a run without them never compiles their
  programs. The example kinds always register (they change every slab-lighting shader).
- **Late provider registration recompiles exactly the dependents.** A program whose link left a name unbound is recompiled
  when a library registers it; the preprocess registers the same libraries first, so a warm run compiles nothing.
- **Generator bumps make the preprocess cold.** OP8.1-OP8.4's generator changes (12 to 15) each cost a cold preprocess
  (669-939 s). A comment-only shader edit recompiles nothing.
- **A full demo recompile is about 10.5 minutes** (D137, D138; 2026-12-18; to recompile only the pipelines being debugged, see
  "Debugging one shader" in §3): an edit that changes a header every material includes
  recompiles 783 shaders in the demo preprocess (636 s: manifest replay 375 s at 24 in flight, program phase 260 s, every provider
  union's path tracer closest hits in one loop and its tail the slowest few, 107-195 s each; it was 813 s with one loop per union). It was 33-35 minutes while the replay compiled every earlier generator's programs; those lines are now
  skipped ("Compile manifest replay: N of M recorded lines skipped" in the log). A comment-only edit, or going back to a state the
  store holds, costs about a minute. Pass `SARP_SHADER_CACHE_DIAGNOSTICS=1` to the gate to log each compile with its time. A probe
  that compiles the tree twice over can push the store past its 4096 MB limit, and the next start then evicts the state you return to:
  raise `SARP_SHADER_STORE_MAX_MB` for such runs (launches take it through `--post-env`).
- **Usage reservations.** A first use through a usage reservation applies the material row before the material is in
  `m_activeMaterialsByID`. Read per-material state from the row or entry.
- **New buckets need preprocess pipelines.** A new raster bucket or program kind needs its pipelines in the preprocess
  (`ShaderArtifactCompilation.cpp`), or it compiles on first use.
- **Prefix order is part of the shader store key.** Reordering it makes the next preprocess cold.
- **Converter sources are fingerprinted.** `Material.cpp` and other converter sources are in the import fingerprint, so
  changing them rewrites NIF payloads and makes the pre side's SaveLab invalid: judge post against the reference instead.
  `ShaderBuffers.h`, `MaterialManager.cpp` and the program table are not converter sources. Check the `FILES` list.
- **A displacement slice is evaluated a point at a time.** Keep the terrain's point path free of raster footprints.
- **The shaders directory is a symlink.** The harness's pre side swaps shader trees (W12). Don't edit shaders while a gate
  runs.
- **New files and the build-input audit.** New untracked source files fail `RendererBuildInputAudit` until staged. Verify
  with a temporary `GIT_INDEX_FILE` and `git add -N`. (New READMEs do not trip it.)
- **Standalone DXC fails** on module shaders: it lacks the renderer's generated resource-name prologue.
- **The harness prunes run directories.** `--keep-runs` defaults to 3, and every invocation deletes the oldest beyond it.
  A run cited as evidence (a defect row, a close-out) must survive later gates: pass `--keep-run "WHY"`, which writes a
  `KEEP` file (the reason) into the new run directory, and pruning and `clean` skip it. Delete a kept run by hand, by its
  exact name, once nothing cites it.
- **The `all` target does not relink the demo.** Run `build` (default target the demo) before a demo gate.
- **Git Bash quirks.** Heredocs turn `\\` into `\`, and `sed -i` strips CR from CRLF files. Prefer the Edit tool.
- **Markdown tables.** A `|` inside a table cell (for example `|d|`) splits the row; write `abs(d)`.
- **Register pressure.** Values kept live across a program's sampling cost a lot in terrain (reading the pixel's
  identity record before evaluation cost +23.6% `EvaluateMaterialGroupsPass` at SaveLab's terrain pose). Read identity-like
  records after evaluation; code in the identity hook is not free (a depth-resolve test there cost +20%).
- **Classification runs before CLod's late depth copy.** A classification write to the linear depth map is overwritten;
  write it in the evaluation or later.
- **SaveLab captures.** `frame.capture` with lit targets rebuilds the graph and restarts the stochastic history (D49);
  the harness primes a capture, then judges one at frame 1500.
