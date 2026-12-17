# Materials overhaul: session handoff (2026-12-16, after cleanup stage CS1)

For a new Claude session that continues the materials overhaul from where the previous session paused. Read it top to bottom
once, then work from the plan.

## 1. Where things stand

- **OP8 is done** (2026-12-15): OP8.1 to OP8.5. Each has a row in the plan's §17, and §17 has the OP8 close-out row (each gate
  criterion of §11's OP8 row against what was delivered, and what is not met).
  - OP8.1: the external kind per pixel in a `Mix`; covers as each closure kind's role; typed closure extensions; storage
    layout 8.
  - OP8.2: the provider API (provider libraries a module ships as data, `materials::RegisterProviderLibrary`); terrain on it
    (W26, W38 closed).
  - OP8.3: the example provider module (`Plugins/ExampleMaterialProviders`: a function, a world-planar view its own pass
    writes, a geometry stream as a CLod attribute set behind the host's per-mesh table).
  - OP8.4: contributors as a module API (`materials::RegisterContributorProgram`), full contributor surfaces with records,
    the example contributor module with a coat (`Plugins/ExampleContributor`), opaque instance handles (W8 closed), D61 fixed,
    the provider defaults debug view (output type 80).
  - OP8.5: D64 fixed (scripted binds outrank content offers); D65 found; READMEs for the three example modules and the Materials
    module; `docs/scripting.md` has the materials commands and switches; the plan's §8 extension table is as built;
    Materials_Storage_Layout.md §4.1, §10 current; the full gate.
- **Commits.** OP9.1 is BR a13dff1a / SARP b070db9; OP9.2 is BR 366295af / SARP 7b6bf38; OP9.3 is BR d5b3039f / SARP f484c33; OP9.3b is BR c4ff006b / SARP d2c8403. OP9.4's changes are in the
  working tree for the orchestrator to commit (the Terrain submodule, then BasicRenderer, then the SARP gitlink bump with
  `scripts/materials_gate.py`).
  Nothing is pushed. Never push.
- **Done:** OP0-OP5, OP5c, OP6, OP6b, OP7, OP8. Deferred by the owner: decals as geometry (plan §11.2, §13; "the approach to
  decals will be revisited later").
- **OP9 is closed** (OP9.8, 2026-12-16; §17's OP9.8 and OP9 close-out rows). **Next: plan OP10 (Skyrim content)**, §8
  below: a §11.7 with its stage table and owner questions, before any code.
- **OP9.1, OP9.2 and OP9.3 are done** (2026-12-15), each with a §17 row. OP9.1 covers kind and fit correctness. OP9.2 covers
  texture handles as graph values and record lists (`br_list_count`, `br_list_get_<type>`, `brrecord` in provider
  libraries), plus the demo's `demo.splats` and W91. OP9.3 is the bounded `fold` (sum, `Mix(Parameter)`, argmax,
  `Mix(Exact)` with max at most 4; language reference §3.8), with W104 closed (one list open per body and coordinate) and
  generator version 16; W67's energy-correct `Sink` was attempted and not landed (Cutover W67). **OP9.3b is done**
  (2026-12-15, §17 row): Slab's Turquin compensation replaced by Kulla and Conty's reciprocal lobe (M1 fixed; every kind
  reciprocal to 1e-3 on the CPU and the GPU), the average table reduced to two columns, the demo and SaveLab references
  retaken (old set in `build/materials_gate/reference_backup_20261215_op93`). **OP9.4 is done** (2026-12-15, §17 row; §11.5
  OP9.4 "As built"): the terrain's material is the terrain module's document (`terrain_material.mtlx`) in two forms, the
  custom node (`M_terrain`, the default) and the `land` fold (`M_terrain_land`, `BR_TERRAIN_FORM=land`), with an example of
  each (`terrain_examples.mtlx`); W90 and W29 closed; LS6 measured (land +47% at SaveLab's terrain pose, 2.1x on the demo's
  direct layers; both kept, Q4). **OP9.3c is done, not kept** (2026-12-15, §17 row): the average table packed into the GGX
  texels' zw (bit-identical, no separate fetch) won nothing measurable on `stress` (-0.2%/-0.8%, inside the launch spread), so
  it was reverted and OP9.3b's cost accepted (D76: the lobe's arithmetic, not the table read). **OP9.5a is done**
  (2026-12-15, §17 row; §11.5 OP9.5 "Split" and "As built, OP9.5a"): brlib surface functions for glTF, OpenPBR and
  Standard Surface; the loader's standard shaders call them; SlabCore's `br_gltf_material`; the glTF importer writes
  `GltfMaterialArguments`, the scene cache stores them (version 5) and programs come from that source
  (`Material::CreateFromGraphSource`; the row still from an internal description, W121). **OP9.5b is done** (2026-12-16, §17 row; §11.5 "As built, OP9.5b"):
  W77 closed (a dispatch per extension interface, applied in every lighting path when a Fresnel or Frame kind is
  registered, CPU twin, bake fit move); `THIN_FILM` and `ANISOTROPY` kinds in the Materials module, registered by the demo
  only (W128); `KHR_materials_iridescence` and `KHR_materials_anisotropy` through `br_gltf_material` and the importer
  (scene cache version 6). SaveLab's `EvaluateMaterialGroupsPass` +3.8%/+5.1% was launch spread (D78 closed: identical DXIL). The gate's
  `build` step now builds every test executable ctest runs (D79), and the kind-mix brush row's bound is 0.75 (D77; per-pixel at
  OP9.8). **OP9.5c is done and OP9.5 closed** (2026-12-16, §17 rows; §11.5 "As built, OP9.5c"):
  `KHR_texture_procedurals` walked into graphs by SlabCore's `MaterialProcedurals` (primitive and provider nodes, W130;
  graph values are structure, W132; `kGltfMaterialVersion` 3, scene cache version 7); `make_fixtures.py`'s
  `gltf_extensions/`; the `gltf-extensions` and `gltf-extensions-pt` scenarios and the gate's `check_gltf_extensions`
  (tile measures, W131). Raster against path traced fails as known on anisotropy and iridescence (W127) and on sheen and
  specular (D80). **OP9.5d is done** (2026-12-16, §17 row; §11.5 "As built, OP9.5d"): D80 fixed (the prefiltered environment cubemap was RGBA8 UNorm, clamping the specular IBL at 1; now RGBA16F, its BC6H cache renamed `_prefiltered_hdr_`, the prefilter's samples scaled per mip), W127 closed (IBL bakes Fresnel and Frame extensions), D81 (glTF sheen weighted by max colour) and D82 (IBL diffuse under a cover takes its mean transmission) fixed; every `gltf-extensions` row judged again (sheen with W133's allowance). The demo and SaveLab references were retaken (old set in `build/materials_gate/reference_backup_20261216_op95d`, deletable after OP9.6). **OP9.6a is done** (2026-12-16, §17 row; §11.5 OP9.6 "Split", "As built, OP9.6a"): D84 fixed (block compressors precompiled, one readback timeline), D83's cause recorded (raster's delta sun on a sharp coat; a lighting change, open), W122 closed (brlib `br_usd_preview_surface_*`), SlabCore's `MaterialSurfaceShaders` (the standard surface mapping shared by the loader and networks) and `BuildSurfaceNetwork` (UsdShade networks of MaterialX nodes through the node table), D87 fixed, W137. **OP9.6b is done and OP9.6 closed** (2026-12-16, §17 rows; §11.5 "As built, OP9.6b"): the USD importer reads UsdShade networks (`mtlx` context, `ND_*` ids, UsdPreviewSurface's own nodes) and `sourceAsset` `.mtlx` documents (through `ORGMaterialsMtlx`) into `MaterialGraphSource` (`USDMaterialNetwork.h`); existing UsdPreviewSurface content builds through brlib's functions; displacement and BRNifly content keep descriptions (W138, W139); W93's USD half (float primvars as streams, `st` reads bound as texture sets); manifest version 13 stores the source; `make_fixtures.py`'s `usd_materials/` and the `usd-materials`/`usd-materials-pt` scenarios (`check_usd_materials`, W140 allowances). D88 recorded (fixed for networks). Next is **OP9.7** (offline program sets and cache formats).
- **OP9.7a is done** (2026-12-16, §17 row; §11.5 "As built, OP9.7a"): the program-set archive (`program_set.bin`, Materials `ProgramSetArchive.h`; replaces `resource_set.txt`, `displacement_set.txt`, `coverage_set.txt`), graph serialization (SlabCore `MaterialGraphSerial.h`), known usage (`MaterialsPrograms/usage/`), BasicRenderer's preprocess API (`LowerMaterialDescriptions`, `PreprocessMaterialPrograms`), the demo's device-free `--preprocess` (gate step `demo-preprocess`; the demo step now fails any post-side compile; W66, D35, D36 closed) and SARP on the API. **OP9.7b remains:** W88 (an owner decision: MaterialX as a dependency of `ORGMaterials`), and the demo preprocess importing scenes (W146). W121 is OP10's.
- **OP9.7b is done and OP9.7 closed** (2026-12-16, §17 rows; §11.5 "As built, OP9.7b"): W88 closed by the owner's decision: the module reads no XML; MaterialX reads provider libraries, offline into `<library>.mtlx.bin` (tool `MaterialsProviderLibraries`, checked in and staged beside each document; `MaterialsProviderLibrariesCheck`) which `ORGMaterials` loads without MaterialX, or directly where `ORGMaterialsMtlx` is linked and its reader installed (BasicRenderer with MaterialX). After editing a provider library, rerun `MaterialsProviderLibraries <library.mtlx>` (the check test fails until then). Program identities unchanged (demo 59, SaveLab 39). D91 (an unregistered terrain validate test), D93 (`deploy_demo.ps1` missed the materials module's folders and deployed stale scenarios; the gate's `demo-preprocess` now reads the repository's scenarios) fixed; D92 (`BasicTelemetryTests` crash once under -j16), D94 (archive source graphs differ between runs) recorded; W151-W153. W146 accepted as open, W147 deferred as ORG work, D90 accepted. Cache trees cold against warm (OP9.7's last exit item) checked: as expected but for D95 (a warm run removes 14 `clod/merged` files). The deployed host and SaveLab store are at OP9.7b, preprocessed (run 20261216_082219); `pre` is HEAD 595628b (OP9.7a), taken at OP9.7b's start (run 20261216_080957).
- **OP9.8 is done and OP9 closed** (2026-12-16, §17 rows; §11.5 OP9.8 "As built"): the docs (language reference §1.9-§1.11,
  the layered study's §7, the READMEs, `docs/scripting.md`, SARP's `docs/preprocessing.md`, the plan's §8, §9 and open-rows
  table); D77 (the kind-mix brush row judged by pixel, bound 0.80, W154); D94 fixed (archive entries take the smallest giving
  material's graph: byte-identical archives from one state); the full gate (pre HEAD 50c3fe4): ctest 184/184, demo set and
  SaveLab (every pose, pre,post,pre,post) 0 compiles, timings within the rule; D96 (a path traced endpoint tile at 0.0102,
  once) and D97 (the cost rule on a 2-3 microsecond pass; owner decision) recorded. The deployed host, the SaveLab store and
  the demo runtime are at OP9.8, preprocessed; `pre` is HEAD 50c3fe4 (OP9.7b), taken at OP9.8's start (run 20261216_090750).
- **CS1 is done** (2026-12-16, §17 row; plan §11.6 "As built, CS1"): cleanup stage 1, public API and formats. Closed W80
  (`MakeCover` takes the closure, which carries its medium's `T(1)`), W84 (kind-aware coverage statistics, generator 18),
  W18 (the displacement bound derived from the slice per instance; the demo's `displacement_bound` argument is gone), W13
  (per-call `HostNaming`; `SetHostNames` gone), W97 and W2 (hair on the module API and the module's surface write), W148
  (the archive entry's link picks the registry; archive version 2), W150 (`ProgramRuntime::Register` records usage), W110
  (slice analysis through calls) and D97 (the cost step's 0.005 ms floor). Left: W37 and W149 (owner questions in the CS1
  report), W11, and W155 (contributor programs record no usage) opened.
- **CS1b is done** (2026-12-16, §17 row; plan §11.6 "As built, CS1b"): material rows from programs. Closed W121, W141 (a graph-sourced row comes from SlabCore `DeriveMaterialRowTraits` and the program's coverage row, packed by `Material::CreateFromGraphSource`; `GltfRowDescription` deleted), W135 (moot: the row carries no sheen) and W155 (contributor usage through `ContributorOptions::usageOptions`; the preprocess recompiles recorded bundles of renamed programs). Opened W156 (a network's or document's sides, proxy arguments and record flags still from the importer's description). NIF and BRNifly content keep descriptions (W139, OP10). Found D100 (USD displacement's fresh import and cached manifest build different programs; the first launch after a fingerprint move compiles; likely D54) and D101 (a terrain-pt motion capture once; PathTrace spread 10.99-11.90 ms across launches).
- **CS2 is done** (2026-12-16, §17 row; plan §11.6 "As built, CS2"): import correctness. Closed W126 (extension factors on the single-scattering lobe, multiple scattering and diffuse from the baked closure), W124 and W129 (per-slot `KHR_texture_transform`, anisotropy turns with its texture), W144 (premise wrong, D102: the real defect was the conjugated `UsdTransform2d`, fixed), W145 (UsdPreviewSurface colour rule from the image header), W137 (`standard_surface` in networks), W142 (two-channel normals), W143 (document streams), W153 (repeated library names refused), W7 (description coverage UV set), D100 (fresh and cached USD descriptions agree; demo-preprocess imports the scenarios' USD files; its two holes D104 and the manifest's blindness to source edits D105 fixed too, manifest 15). Also fixed on the way: D106 (first-launch compiles after a shader or glTF builder change: the manifest's closest-hit lines name the library whose slots they share, and demo-preprocess builds the scenarios' glTF programs) and D107 (raster's image light of a thin film; the anisotropy row has a measured allowance). Left open: W156 (the next CS stage takes it, not OP10), D103 (a SARP preprocess failure seen once). D108 (the program archive ages by preprocess count) and D109 (a timing-dependent test) open. New: W157-W162, D102-D109. D101's timing part closed by step 0 (launch spread).
- **CS-P is done** (2026-12-16, §17 row; plan §11.6 "As built, CS-P"): cheap SARP preprocesses. A shaders-only mode, separate NIF and USD converter fingerprints, merged regions reused, and D108's ageing rule. Use `--preprocess-mode shaders` where a stage changes only shaders or generated code (§3).
- **CS3a is done** (2026-12-16, §17 row; plan §11.6 "As built, CS3"): host displacement scales, `displacementshader`,
  MaterialX library functions and images in procedurals and USD networks, procedural values as instance data, evaluated proxies,
  provider tests without MaterialX. **A material's displacement is in mesh units unless it reads the host's scale**
  (`br.displacement_scale`, `terrain.displacement_scale`). CS3b is left: W94, W103, W15, W16, W149 (per-hit slot table), W11.
- **CS3d is done** (2026-12-17, §17 row; plan §11.6 "As built, CS3d"): the pre-upscale capture is a 16-frame mean (`capture.hdr` `average`), cross bounds re-derived; D123 (no material defect); W164 and W11 closed: **module shaders read `Materials::Slot::<plane>`**, and each evaluation pass maps its classification's export to the slot (a shader run in a module evaluation pass that read `Materials::Surface::<plane>` reads the slot now; passes outside the module still read the exports or the host's names). Open: D124, D126 (see Cutover).
- **CS3e is done** (2026-12-17, §17 row; plan §11.6 "As built, CS3e"): D126 fixed (Streamline's frame index per viewport), evaluation buffers read through `Materials::Slot::Evaluation::*`, W149 closed by option A (the path tracer's library names the registered provider interfaces; 64 of 64 root-constant slots with the demo's example providers, so no headroom). Open: D124 (read, likely the two-frame moved/settled window), D127.
- **CS4 is done** (2026-12-17, §17 row; plan §11.6 "As built, CS4"): **D124 fixed** (CLod's moved and settled casters are reported against the instance transforms the frame's published object buffers hold, `BrCLodInstanceChanges::BeginFrame`; the publication trails the scene by about two frames, so keying on ECS marks left new casters unshadowed). W39, W53, W102, W108 and W116 closed; W10, W118, W119 kept. D127 narrowed (the first ahead allocation of each upscaler feature per launch fails). Opened: D128 (a rebuild of the VSM epoch resets the shadow cache), D129 (the frame placement rebuild after a configuration change, needed by ORG's design), D130 (single-frame `capture.hdr` writes stall the render thread about 0.6 s per step).
- **Next free numbers:** **D131** and **W166** (CS4 used D128-D130; CS3e used D127; CS3d used D123-D126 and W165; CS3b, CS3c and the base fixes used D117-D122 and W164; CS3a used D113-D116; D115 and D116 are the unification's, open; CS-P used D110-D112 and W163; CS2 used D102-D109 and W157-W162; CS1b used D100-D101 and W156; CS1 used D98-D99 and W155; OP9.8 used D96-D97 and W154; OP9.7b used D91-D95 and W151-W153; OP9.7a used D89-D90 and W146-W150; OP9.6b used D88 and W138-W145; OP9.6a used D87 and W137; OP9.5d used D81-D86 and W133-W136; OP9.5c used D80 and W130-W132; OP9.5b used D78-D79 and W125-W129; OP9.5a used D77 and W121-W124; OP9.3c used D76; OP9.4 used D73-D75 and W112-W120; OP9.1 used D66-D68 and W100-W102; OP9.2 used D69 and W103-W108; OP9.3 used D70-D72
  and W109-W110; OP9.3b used W111).
- **Deployed state.** CS4 (2026-12-17): the deployed SARP host is CS4's working tree and the SaveLab store is fully preprocessed for it (run 20261217_143909: 48 programs, 0 gaps); its SaveLab launches compiled nothing (run 20261217_144154). Before that: the deployed SARP host and the SaveLab shader store were at OP9.5d and preprocessed (OP9.5d's
  preprocess, run 20261216_020700: 39 programs, 0 gaps). SARP's environment cache holds the new
  `sky_prefiltered_hdr_2048_bc6h.dds`, written by OP9.5d's first SaveLab launch (D84: that launch compiled the BC6H compressor
  on first use; later launches load the cache with 0 compiles); the old `sky_prefiltered_2048_bc6h.dds` is unused and
  deletable once no pre bundle older than OP9.5d is needed. The demo is preprocessed since OP9.7a: run the gate's `demo-preprocess` step after every build or shader edit (a
  launch that registers a program no earlier launch did still compiles it once; the next preprocess takes it, W146).
  `build/materials_gate/reference` was retaken at OP9.5d (demo default set, which includes the `baselines` and `growth-pt`
  path-traced references, and SaveLab `census,terrain,terrain-pt,terrain-rays,terrain-grass`; `reference/op84_grass` kept);
  its backup `build/materials_gate/reference_backup_20261216_op95d` (18 GB, the OP9.3b set) is deletable after OP9.6.
  `build/materials_gate/pre` is HEAD b64e7e5 (OP9.5d), taken at OP9.6a's start with `--git-head`; retake it at the next stage's start. OP9.6a deployed and preprocessed (run 20261216_033317) and rebuilt the deployed `sky_prefiltered_hdr_2048_bc6h.dds` with 0 compiles (D84). OP9.6b deployed and preprocessed (full build run 20261216_042114, preprocess run 20261216_042323: 39 programs, 0 gaps; NIF payloads rewritten by the fingerprint); `pre` is still HEAD 2d094f2 (OP9.6a), taken at OP9.6b's start (run 20261216_034828).

## 2. Read these, in this order

1. [Materials_Overhaul_Plan.md](Materials_Overhaul_Plan.md):
   - §11's phase table (OP9's and OP10's rows), §11.5 (OP9's stages and their "As built" notes, and "Open rows folded in, and
     those left out"), §9 (authoring and content: OP10's starting point), §8 (the extension points as built at OP9's close).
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
- **Gate scope per stage (owner, 2026-12-15).** A stage runs only the gate parts that could catch a regression in what it
  touches. The agent writes down what the stage touches first, picks the checks, and says why each skipped one is skipped.
  - Always: build, ctest, and the demo scenarios that exercise changed code, plus a quick smoke of the remaining demo set
    when program compilation or binding changed.
  - SaveLab only if the change reaches what SaveLab renders, with the poses that cover it, and one pre,post pair unless that
    pair is within about 1.5x of the 3% threshold.
  - Cost cases and hdr-noise only if the stage changes per-pixel work.
  - The gate's `preprocess` step takes `--preprocess-mode`. `shaders` (10 s with nothing changed) is for a stage that
    changes shaders, the generator or the compiler: it compiles what the last full run recorded, skips all content and the
    pack, and a launch after it still compiles nothing. It fails in seconds, naming the reason, when only a full run can
    tell what a launch needs. `full` (the default, 39 s with nothing changed) is for close-outs and for a stage that
    changes how Skyrim content becomes materials: the NIF converter, SARP's asset bridge, the lowering, recipes.
  - The full gate at a phase's close-out: `pre-snapshot --git-head` first; then deploy, preprocess, full-build, ctest, the
    demo set, SaveLab `--sides pre,post,pre,post` on every pose (`terrain-grass` included), cost, hdr-noise; always
    `--keep-runs 20` or more.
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
  (`ORGMaterialsMtlx`), so `.mtlx` documents load directly (amends OD14; W88 moves onto MaterialX in OP9.7); no other module
  or library links it. Q2 (b): content caches store the material's source, the program set is its own archive keyed by
  program identity and generator version (amends OD9). Q3 (a): today's eight glTF extensions plus iridescence and
  anisotropy; `dispersion` and `diffuse_transmission` refused with a diagnostic; `KHR_materials_variants` out of scope.
- **M1 compensation (2026-12-15):** Slab's Turquin multiple-scattering term is replaced by a reciprocal Kulla-Conty style
  compensation, in OP9.3b, before OP9.4, so references are retaken once before the terrain work. Done (OP9.3b); Slab's
  specular sampling stayed pure VNDF (the plan's cosine-share mixture measured worse, §17 OP9.3b).
- **Blend approach (2026-12-14):** both looks are policies and CS's is the target; opt-in default kept for now (W74); raster
  only (W59, W75); CS-1's depth push a global setting, off by default (W72).
- **Open owner questions from OP7.6b**, unanswered, conservative options in place: the opt-out default (W74), the push as a
  per-source parameter (W72), D46's bound split (W67).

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
- **No on-demand compiles.** Every variant compiles up front from known usage; a first-use compile after preprocess is a
  defect.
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

- **OP8's own:** W77 (Fresnel and Frame extensions refused: no lighting dispatch); W80 and W84 closed in CS1 (W78, W82,
  W85 and W86 closed in OP9.1), W88 (closed in OP9.7b: MaterialX reads libraries), W89 (provider resources are the union over
  the run's programs), W90 (the terrain graph is still C++), W92
  (CLod's attribute sets keep UV-set names), W93 (glTF `_name` attributes), W94 (screen and instance view addressing not
  built), W95 (only the demo registers the example modules), W97 (closed in CS1, §7 below), W98 (the defaults view in program bins
  only), W99 (the example contributor is raster only). D58 fixed in OP9.1 (the reciprocal sheen). W91 closed in OP9.2.
- **OP9.1's:** W67 (Sink not energy-correct: residual recorded with the design; OP9.3's two attempts recorded there), W100 (fuzz lobe furnace allowance), W101
  (closed-form layered albedo bound), W102 (GPU per-kind fit checks live in `MaterialsSurfaceGpuTests.registered`).
- **OP9.2's:** W103 (2D handles only), W104 (a list is opened once per read), W105 (the coverage raster interface and
  hits declare the whole union), W106 (no streamed texture is read through a data handle yet), W107 and D69 (the
  `LoadTexture` callback never fires for a texture with no streaming id), W108 (the WARP codegen test serves lists
  from a bound buffer). W91 closed.
- **OP9.3's:** W110 closed in CS1 (slice analysis reads through calls). D70 fixed
  (identity from the canonical link's providers), W109 closed (the codegen test binds the real fit tables), W104 closed.
  D71 (`ModulePublicationTests` failed once under -j16, passes alone), D72 fixed (the pre bundle mixed shader generations
  after a stage that skipped deploy; `pre-snapshot --git-head` now brings the deployed module trees to HEAD).
- **Gate state and flakes:** D60 (static streaming's "owned groups but no selectable pages", judged run-wide, W87), D62
  (demo launches failing at frame 2 after the first attach), D63 fixed 2026-12-15 (RVT pages baked from texture table rows not yet published: stand-in rows now record a deficit;
  watch the terrain poses), D65 (`program-kinds`' A/A pair above the 1% HDR rule in some launches, surfaces identical). Older flakes, each passing on one retry: `BasicTelemetryTests`
  0xc0000409 under -j16; "Failed to set DLSS constants"; the GraphHost submission error in `custom-surface-pt` and
  `blend-pt`; D33 in `terrain-pt`; D31's shutdown leak; C1 in `resize`; D20a and D20b; full-build's locked outputs (D45);
  `OpenRenderGraphExternalResourceTests` under -j16 (D53); demo `displacement` on the first launch after a preprocess
  (D54); `custom-surface`'s w1 step a few percent over its history-noise allowance (surface planes identical). SaveLab's
  `upscaled-hdr` is reported, not judged (D48); `terrain-rays` stays bimodal (D50, D51).
- **OP9.5-OP9.8's, by owner decision:** W146 (accepted open), W147 (deferred, ORG), D83 and W140 (a lighting stage), D88
  (open), W133 and W136 (accepted), W134 (deferred), D90 (counts as a range). For OP10: W121, W138, W139, the NIF payload's
  source. Outside materials: D95. OP9.8's: D96, W154 (D97 fixed in CS1). CS1's: W155; W149 is CS3b's. The plan's §11.5 open-rows table has the rest.
- **CS2's:** W157 (isotropic sampling of anisotropic lobes; the film's l . h and averaged-F0 diffuse), W158 (proxy row keeps the first transform), W159 (signed and grey-alpha two-channel normals read as authored), W160 (description coverage reads both textures on one set), W161 (unreadable headers keep the rgb-output rule), W162 (the repeated-name scan is a small tokenizer); W156 still open (the next CS stage).
- **From OP7:** W59-W66 and W75 (the path tracer composes nothing; reflection hits not composed), W61, W68, W69, W76
  (compose cost), W70-W74 (the depth push), D42, D43, D46, D49.
- **Earlier:** W28-W31, W34, W40, W42, W44, W46, W47; D33, D35, D36, D38; the M1 reciprocity item (OP9.1: sheen fixed; OP9.3b: the compensation fixed). W111 (OP9.3b's two loosened GPU bounds).

## 7. Hair onto the module API (W97): done in CS1

CS1 moved hair's registration onto `materials::RegisterContributorProgram` with `GetContributorProgramHost()`, pointed
`hairSurfaceWrite.hlsli` at `MaterialsShaders/include/materialSurfaceWrite.hlsli`, and deleted the OpenPBR overload and
`shaders/Include/slab/surfaceContributor.hlsli` (W97, W2 closed). Hair also passes `BrSurfaceHostNaming()` to
`WriteInterfaceResources` (W13).

## 8. The next stage: OP10 (Skyrim content), planning first

OP9 is closed (OP9.8, §17's OP9 close-out row). **The first step of OP10 is to plan it**: a §11.7 in the plan, as §11.4 and
§11.5 were, with its stage table, each stage's gate scope, and owner questions asked before any code. OP10 has no stage
table yet.

The plan's §11 row: "The Skyrim library and SARP's lowering (§9), SARP's static and protocol materials through library
graphs and OP9.7's program sets, SARP's cache formats, SARP's grass opting into a coat if its content wants one (OP8 Q1).
SARP binds its surface names and identity through OP6b.4's host hook (§11.1)." Gate: SARP statics and protocol materials
render through library graphs; cache trees verified as `docs/preprocessing.md` describes; SARP's identity readers
unchanged in output. §9's SARP bullet lists the library's functions (one per lighting-shader type).

What OP10 inherits from OP9 (each row's exit is in Materials_Cutover.md §7):
- **W121:** material rows (flags, technique, the fixed texture slots the ray tracing alpha test and the opacity micromap
  bake read, `MaterialData`) are still made from a `MaterialDescription`; only the program comes from the source.
- **The NIF payload's source:** NIF payloads store the `MaterialDescription` (Q2 (b) names it as today's source); making it a
  generic source (a Skyrim library call and its arguments) is SARP's lowering, with a payload version bump.
- **W139:** USD materials under BRNifly metadata keep the description path (Skyrim's shader flags, decals, parallax and
  object Reyes have no library function yet). W138 (USD displacement keeps descriptions) is related.
- The scope rule still holds (owner, 2026-12-14): library capability over SARP polish. Owner decisions to carry in: OD31 (no
  mesh blending in SARP yet), OP8 Q1 (grass stays one slab unless its content wants a coat), D83 (raster's point sun;
  deferred to a lighting stage, W140's allowances retire with it), D88 open, W146 accepted open, W147 deferred as ORG work.

Questions OP10's planning will likely need from the owner: the Skyrim library's function list and which lighting-shader
types come first; whether the NIF payload stores a library call (Q2 (b)'s form) or a graph table; whether material rows move
onto programs in OP10 (W121's exit) or stay descriptions; how SaveLab judges a change of every static's program (references
retaken once, as OP9.3b did).

## 9. Traps worth knowing before touching code

- **Terrain (OP9.4).** No `static` caches of large structs between node calls in program HLSL: they read back zeros in
  some programs (D73). Splitting `TerrainEvaluateSurface` into helper functions with a context struct cost +19% of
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
- **Scripted and content binds (D64, fixed in OP8.5).** A scripted `material.program` bind holds its rows against content
  offers until `material.unbind`. A test that wants a row's content program back must unbind first.
- **The example modules are opt-in in the demo.** `BR_DEMO_EXAMPLE_PROVIDERS` (`startup`/`late`) and
  `BR_DEMO_EXAMPLE_CONTRIBUTOR=1` register shader prefixes before anything compiles; a run without them never compiles their
  programs. The example kinds always register (they change every slab-lighting shader).
- **Late provider registration recompiles exactly the dependents.** A program whose link left a name unbound is recompiled
  when a library registers it; the preprocess registers the same libraries first, so a warm run compiles nothing.
- **Generator bumps make the preprocess cold.** OP8.1-OP8.4's generator changes (12 to 15) each cost a cold preprocess
  (669-939 s). A comment-only shader edit recompiles nothing.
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
  exact name, once nothing cites it. Before CS3c-2 cited runs were pruned (D119's 023530, 023653, 023831).
- **The `all` target does not relink the demo.** Run `build` (default target the demo) before a demo gate.
- **Git Bash quirks.** Heredocs turn `\\` into `\`, and `sed -i` strips CR from CRLF files. Prefer the Edit tool.
- **Markdown tables.** A `|` inside a table cell (for example `|d|`) splits the row; write `abs(d)`.
- **Register pressure.** Values kept live across a program's sampling cost a lot in terrain (D32). Read identity-like
  records after evaluation; code in the identity hook is not free (D52).
- **Classification runs before CLod's late depth copy.** A classification write to the linear depth map is overwritten;
  write it in the evaluation or later.
- **SaveLab captures.** `frame.capture` with lit targets rebuilds the graph and restarts the stochastic history (D44, D49);
  the harness primes a capture, then judges one at frame 1500.
