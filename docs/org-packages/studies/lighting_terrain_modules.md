# ORG-CORTAO, ORG-StochasticDI, ORG-TerrainRVT: consumer and architecture study

Read-only, by reading and grep. Nothing was built or run. Paths are relative to `BasicRenderer/` (BR); `P/` is `Plugins/`,
`SL` is `P/StochasticLighting`, `T` is `P/Terrain`, `C` is `P/CORTAO`. Line numbers are as of 2026-12-21.

## 0. Verdict

The boundary work is done and holds. None of the three includes BR, ORG-Materials, CLod or each other. Their only links are
OpenRenderGraph and ORGModuleServices, enforced by an audit each. No environment variables, no BR settings reads, no
singletons (one function-local static, T/src/Terrain.cpp:583). What remains:

| | CORTAO | StochasticDI | TerrainRVT |
|---|---|---|---|
| Reusable today? | Yes, almost as is | Yes, but the HLSL contract is not in the package | Yes, with a lot of host work |
| Host C++ in BR | 49 lines | 179 lines | 378 + 250 (layer list) lines, plus TerrainManager (1278) which fills the rows |
| Host HLSL in BR | none | 407 lines, 3 files | 76 lines minimum; 550 more for the MaterialX nodes |
| Own tests | audit only | audit only | audit only |
| Main problem | silent wrong result under dynamic resolution | undocumented contract, SM 6.10, hard-coded units | page-reset race, default memory, Skyrim constants |

## 1. Bugs and hazards

**B1. Terrain: the frame reset reads and overwrites `RvtInfo[0]` in one dispatch (race).** T/shaders/TerrainRvt.hlsl:55-59:
every thread reads `previousInfo = infoBuffer[0]` and derives `initialized` from its flag and `contentRevision`; thread 0 then
stores the new info with the new revision (:85-87). The dispatch covers every page-table entry (524,288 in BR's settings, 8192
groups; Terrain.cpp `FrameResetPass::TakeFrameValues`). A group that starts after thread 0's store can see the new revision, take
`initialized = true`, find its tag matching (:256-258) and keep a page baked from the old content. README "Content changes"
promises that every page is freed.
- Certain: the unsynchronized read and write of the same element. Not known: whether it shows. A GPU that keeps the first
  read of that line cached per shader core hides it. First use is probably harmless if memory starts at zero (unverified).
- Consequence if it happens: old terrain content after a terrain or layer change. Early groups may also free the owners (:159-161)
  while later groups keep the entries, leaving entries that point at pages the allocator considers free.
- Fix: write the info from a second one-thread dispatch after a UAV barrier, or keep the "previous" revision in another element
  that is updated afterwards. About 2 files. No API change.
- Check: bump `contentRevision` with changed layers, read back `RvtPageTable`; no valid entry may survive the reset.

**B2. CORTAO: a frame smaller than the resources gives wrong AO, silently.** `Frame::renderSize` is per frame and
`Options::renderSize` per graph (C/include/CORTAO/Cortao.h:75, :89), and nothing says they must be equal (Stochastic's header
does say so). The vendored pass computes `texCoords = (pixel + 0.5) / resolution` from the frame's size (CORTAOMainPass.h:372) and
the module samples the packed texture with it, normalized to the texture's size (CORTAOMain.hlsl:36-41; Gather in
CORTAOFilter.hlsl:35-51). With dynamic resolution the taps land in the wrong place. Certain by reading; BR never does it.
Fix now: document and check it (skip the frame and log, or throw). Fix properly: a uv scale in the three sampling callbacks,
which are the module's own files, so the vendored code stays untouched.

**B3. Stochastic: frame size against resource size is documented but not checked** (StochasticLighting.h:79-80;
`MakeFrameConstants` and `PrepareLocked` copy it as is). A mismatch writes out of the tile lists' layout. Low severity: a check
in `Update` closes it.

**B4. Stochastic: `STOCHASTIC_SIGNATURE_LOWRES` cannot be changed as its comment says.** The header says the signature sits in the
top-left texels of full-resolution textures and that `pso.recompile` may set 0
(stochasticLightingRootConstants.h:291-300). The C++ allocates block-sized textures under the same macro
(StochasticResources.cpp:55), so a shader-only change addresses texels that do not exist. Certain; affects experiments only.
Fix the comment or remove the 0 path.

**B5. Stochastic: off-centre projections rebuild the wrong position.** `StochasticViewPosition` uses only
`projectionInverse[0][0]` and `[1][1]` (stochasticCommon.hlsli:123). Its comment covers sub-pixel jitter only. VR eyes and
tiled captures have large off-centre terms. Certain by reading; no current host has one.

**B6. Terrain README contradicts the code on host bakes.** README:117: false leaves the texel empty. The code runs the
module's own evaluation (TerrainRvt.hlsl:5-9, :939). Documentation bug, certain.

**B7. Terrain: eviction ignores age.** Resolve stamps each page's last use into `physicalPageOwner.y`, and nothing reads it (written at :448 and :503). The reuse cursor restarts at 0 every frame (TerrainRvt.hlsl:97, :325), so the lowest-numbered page not requested
last frame goes first. Not wrong, but a full atlas can re-bake pages just left. Impact unmeasured.

Minor: `RvtConfig::Clamped` guards its warning with a non-atomic static (Terrain.cpp:583). CORTAO registers slot prefix
`"cortao::"` while its names are `"Cortao::"` (Cortao.cpp:435, Cortao.h:32-34); Stochastic registers `"stochastic::"` while its
name is `"Stochastic::Guide"` (StochasticLighting.cpp:752). A host shader that names those resources relies on the host having
registered the right prefix itself.

## 2. What a consumer must do

### CORTAO
Link `ORGCORTAO::CORTAO`, call `cortao_stage_module_shaders`, call `cortao::AddPasses`, read `Cortao::OutputAO`. Smallest set: a
module host with a pipeline service, two input names (linear depth, world normals), a `frame` callback. No host shaders, no root
values, no light or surface types. Assumptions: right-handed view looking down -Z, row-vector matrices, linear depth with the sky
at 3e38 or more, float world normals (a UNORM-encoded normal needs a host pass), SM 6.7, one instance per graph (fixed names).
World radius is a parameter. All but the single instance and SM 6.7 are documented.

### StochasticDI
Link `ORGStochasticLighting::StochasticLighting`; stage; register `StochasticHost/`; bind 7 names through `org::ModuleBindings`;
put a `stochastic::Frame` into the host frame each frame; declare resources through three callbacks; implement three HLSL files.
- **It does not need BR's light model or ORG-Materials.** BR's implementation uses both, by choice.
- **The contract is not written down in the package.** README:49 says `stochasticCommon.hlsli` "documents each function's
  contract". It documents the defines and only calls the functions. The signatures and meanings are listed in BR's
  `shaders/host/stochastic/stochastic_lights.hlsli` and `stochastic_surface.hlsli` headers. The kernels use 3 types and about 23
  functions (two of them optional); README names only a few.
- **SM 6.10 for every kernel that includes a host file** (StochasticLighting.cpp:46-51), selection, guide and shading included.
  The stated reason is a visibility implementation with 6.10 ray features, which only the trace and the reference include.
- **Units.** Minimum light radius 0.01 "1 cm", directional ray length 100000, ray origin offset `max(0.05, 0.002 d)`, end bias
  0.01 (stochasticCommon.hlsli:29-31, :223, :232). A host whose unit is not about a metre gets leaks or detached shadows, and has
  no option for it.
- Camera: the full 736-byte `OrgCamera`; the shaders read only `viewInverse`, `projection`, `projectionInverse`, `prevView` and
  `viewProjection`. Which fields matter is not stated.
- `SpecularAlbedo` is square-root encoded, always (documented).
- 20-bit light index, 8-bit light key: documented in shader comments only.

### TerrainRVT
Link `ORGTerrain::Terrain`; stage; register `TerrainHost/` and the `Terrain::` slot prefix; publish six row buffers; fill a
`terrain::Frame`; keep a `Persistent`; call `EnsurePersistent`, `RegisterResources`, `MakeExtension`; call `DeclareSampling` on each
sampling pass and forward `ShaderDefines`; implement `terrain_textures.hlsli` (5 functions, 1 type; trivial without streaming).
- **It does not need ORG-Materials.** The MaterialX documents are data. A host that wants the node route needs ORG-Materials and
  must write `terrain_material_nodes.hlsli`, 550 lines in BR.
- **Default memory.** Header defaults (Terrain.h:108-119) give 3,145,728 page-table entries at 104 bytes each (page table 4, keys
  16, height cache 48, masks 4, request list 32): 312 MiB. The automatic atlas is 120 x 120 pages of 136 texels: 1.24 GiB
  compressed, 3.5 GiB not. BR runs 48 x 48 pages, 2 sets, 16 levels (RendererSettings.cpp:399-411): 52 MiB and 203 MiB. The log
  line reports the atlas only (Terrain.cpp:124).
- **Skyrim left in the module.** (Fixed 2026-12-25, D276.) `TERRAIN_DEFAULT_LAYER_UV_SCALE = 24/4096`, a Skyrim cell's tiling, scales RVT parallax for every
  host whatever the layers' `uvScale` is (terrainCommon.hlsli:15, :1284). `TERRAIN_CELL_SIZE`, `TERRAIN_QUADRANT_SIZE` (:10-11) are
  unused. `TERRAIN_LAYER_FLAG_SNOW` is never read by the module; only SARP and TerrainManager use it. `rmaos` is a packing the
  README does not describe.
- Fixed world convention: Y up, terrain y = -world z (documented). It lives in few helpers (`TerrainXYFromWorldPosition` and
  copies), but also inline in the bake and parallax.

## 3. API review

- **Names.** Global `cortao`, `stochastic`, `terrain`, against `org::materials`. Include roots `<Terrain/...>`, `<CORTAO/...>`.
  `Terrain/` is the likeliest directory name in any engine; BR itself has `src/Terrain/`. Repository, target and namespace
  disagree: ORG-TerrainRVT / ORGTerrain / terrain; ORG-StochasticDI / ORGStochasticLighting / stochastic.
- **Three shapes for the same job.** CORTAO: `AddPasses(graph, options)` and a `frame` callback. The others: `MakeExtension` and a
  carried `HostFrame`. CORTAO's input names are strings in Options; Stochastic imports logical names (the decided rule); Terrain's
  rows are fixed names the host registers.
- **Terrain mixes shape and per-frame settings.** `RvtConfig` holds both; `Frame::rvt` carries all of it but four fields are read
  (Terrain.cpp `Shared::Config`). `Frame::constants` is the GPU struct, with fields the host must leave alone
  (`contentRevision`) and debug fields (`rvtDebugView`, `rvtForceDirect`) beside real ones.
- `Persistent::InvalidateRvt` has no caller and `Persistent::generation` no reader in BR or SARP (BR drops the whole object).
- `TerrainRvtGenerationRequest::pad0` (TerrainGpuTypes.h:259) carries the texture deficit, under a padding name.
- Error handling is good and consistent: `std::invalid_argument` at creation. Per-frame mistakes are silent (B2, B3).
- GPU structs: Terrain shares one header with sizes asserted (good). Stochastic shares one header, but writes each root slot
  number twice, as `STOCHASTIC_ROOT_X n` and `UintRootConstantN` (:11-49 and :99-139), and host slot 44 a third way. CORTAO mirrors
  the vendored structs with asserted offsets: fine.

## 4. Code

- **Terrain evaluation exists twice, on purpose.** `TerrainEvaluateSurface` (terrainCommon.hlsli:2122, 417 lines) against
  `TerrainTrySampleRvtSurface`, `TerrainBuildLayerContext`, `TerrainSampleLayer` (:1636-2083). About 56 to 62% of the helpers' lines
  appear verbatim in the big function. Recorded as W119: sharing cost +19% of `EvaluateMaterialGroupsPass`. Kept in step by hand,
  with nothing that checks it.
- **Unused HLSL in Terrain** (one occurrence in 2576 files of BR, plugins and SARP): `TerrainLoadWeightRowCubic`,
  `TerrainSampleLayerHeight` (83 lines), `TerrainParallaxOcclusionUv`, `TerrainRvtClipRatio`, `TerrainRvtClipTexelWorldSize`,
  `TerrainRvtFarPageWorldSize`, `TerrainRvtTryComputePageAtClip`, `TerrainRvtTryComputePageFromPosition`,
  `TerrainRvtTrySampleNormalBiased` (103 lines), `TerrainRvtUnpackPageTableEntry`, two cell constants,
  `TERRAIN_RVT_ENCODE_MATERIAL`. `TerrainRvtMarkVisited` is an empty function with callers. The count is by name over
  comment-stripped text; functions reached only from these are not listed.
- **Fixed switches in Terrain.** `TERRAIN_RVT_ENABLE_DIRECT_FALLBACK`, `..._COARSER_RESIDENT_FALLBACK` (always 1),
  `..._VALIDATE_SAMPLE_OWNER`, `..._HOT_SAMPLE_DEBUG` (always 0), with no `#ifndef`: 10 `#if` sites.
- **Request list oversized.** It has an entry per page-table entry, but only the first `maxGeneratedPagesPerFrame` (2048 at most)
  are ever read (TerrainRvt.hlsl:345-347; dispatch at Terrain.cpp:328). 16 MiB in BR, 96 MiB at defaults, 64 KiB needed.
- **BR copies Terrain's stats struct by hand**, about 70 fields (RendererTelemetryRequests.cpp:28-102), though the module
  exports `gpu::TerrainRvtStats`. Only the total size is asserted.
- **Stochastic's denoiser is 1905 lines with a 749-line entry point.** Experiments that lost are still in it, off by default:
  `DENOISE_CHANGE_DETECT`, `BOUND_CHANGE`, `RECONSTRUCT_MOMENTS`, `REPROJECT_PLANE`, `PAIRED_SPIKE`, `MIXTURE_BILINEAR`,
  `NORMALIZE_BOUND`; in the guide `FAR_SPECULAR`; in selection `DRAW_OFFSET_PER_PIXEL`. Outside the shaders each is named only in
  `docs/stochastic_lighting.md`. The first three alone govern 21 `#if` lines. (Removed 2026-12-21; results in `docs/stochastic_lighting.md`,
  "Rejected experiments".)
- **Helpers copied between packages.** Cone sampling and its basis in `stochasticCommon.hlsli:160-186` are the code of BR's
  `lightModel.hlsli:104-127`. The same basis (Duff) also appears in Materials, VSM, CLod and `environmentBright.hlsli`.
  Octahedral packing: Hair, Materials (twice), BR, Stochastic. `terrainParallax.hlsli` says it is a copy of BR's `parallax.hlsli`.
- **Build glue copied.** Ten `*_stage_module_shaders` functions and thirteen boundary audits. The audits' forbidden lists have
  drifted: CORTAO's lacks `Terrain/`, `StochasticLighting/`, `DepthPyramid/`; none of the three lists `ORGMaterials/` (CORTAO also allow-lists HLSL includes, so there the gap is C++ only).
- **Docs in the wrong place.** Stochastic's algorithm is in BR's `docs/stochastic_lighting.md`; the module's comments cite it and BR
  setting names (`stochasticLightingNormalize`) and BR's `pso.recompile` throughout.

## 5. Proposals, ranked

Columns: breaks API / changes generated DXIL / performance risk.

| # | Proposal | Files | API | DXIL | Perf | Verify |
|---|---|---|---|---|---|---|
| 1 | Fix B1 (split the reset) | 2 | no | yes | negligible | readback after a content change |
| 2 | Fix or refuse B2, B3 | 3-5 | no | only if uv scale is added | none | half-size frame in a larger target against a native one |
| 3 | Put the Stochastic contract in the package: `shaders/include/stochasticHostInterface.md` or a commented template trio, with a trivial implementation (Lambert, a flat light list, `RayQuery` on one TLAS). Correct README:49 | 4-6 new | no | no | none | the template compiles in the sample (5) |
| 4 | Terrain defaults: explicit small atlas, 1-2 sets, 16 levels; `RvtConfig::EstimatedBytes()`; log all memory; size the request list by the budget cap | 3 | defaults change | no | none (saves 16 MiB in BR) | BR sets every value, so frames are identical |
| 5 | A plain-ORG sample and headless test per module, on the pattern of `P/Hair/samples/PlainOrgHost`. CORTAO first: a plane gives visibility 1, a corner less. Then Stochastic against its own reference; Terrain with solid-colour layers, which also covers B1 | ~4 a module | no | no | none | they are the tests |
| 6 | Stochastic: `Options::hostShaderModel` or 6.6 for kernels without visibility; `Options::worldUnitsPerMetre` (or explicit biases) | 3 | additive | SM change: yes | measure the SM change in BR first, keep 6.10 there if it differs | compile all kernels at the lower model; image equality at scale 1 |
| 7 | Terrain: parallax scale as a frame field (BR passes 4096/24); delete cell constants; turn the snow bit into "bits 16-31 are the host's" | 5-6, SARP included | small | yes | none | image equality |
| 8 | Names, in one pass: `org::cortao`, `org::stochastic`, `org::terrain`; `<ORGCortao/...>`, `<ORGStochastic/...>`, `<ORGTerrain/...>`. Keep shader roots and slot names, as Materials did | ~4, ~6, ~20 | yes | no | none | build; shader keys unchanged |
| 9 | One `org_add_module_shaders()` and one parameterized audit in ORGModuleServices/cmake | 13 modules | no | no | none | staged trees identical; a planted include fails each audit |
| 10 | Delete unused Terrain functions and fixed switches; BR uses `gpu::TerrainRvtStats` | 4 | no | should be identical | none | compare DXIL |
| 11 | Delete Stochastic's rejected experiments; keep results in the docs | 3 | no | must be identical | none | compare DXIL per kernel |
| 12 | Split `RvtConfig` into shape and per-frame settings; build the GPU constants inside the module | 4 | yes | no | none | build, image equality |
| 13 | Ship Terrain's generic node bodies, with hooks for gradients and per-pixel adjustments; BR keeps CLod, Reyes and debug parts | 3 | no | risk | medium: DXC is sensitive here (W119) | DXIL, then `EvaluateMaterialGroupsPass` |
| 14 | Move Stochastic's algorithm doc into the package; BR keeps settings, scenes and benchmarks | 2 docs + comments | no | no | none | links |
| 15 | Shared `orgSampling.hlsli` (basis, cone, octahedral) in ORGModuleServices | ~8 | no | should be identical | low | compare DXIL |

Dependencies: 1, 2, 4 and 6 before outside users pin a version. 8 is cheapest now, and should land with any other module's
rename. 5 gives 6, 7, 12 and 13 a test without BR.

**Quick wins:** 1, 2 (the check), 3, 4, 7, 10, B4 and B6 comments, slot prefixes. **Structural:** 5, 8, 9, 12, 13, 15.

## 6. Looks bad, leave it

- **Terrain's duplicated evaluation** (W119): the shared form was measured at +19%. Add a check instead: the headless test (5)
  can evaluate both at the same points and compare.
- **CORTAO's field-by-field parameter copies and mirrored structs:** the vendored headers cannot be included together, and offsets
  are asserted. Keeping the vendored code unmodified is worth more.
- **Stochastic binding both history textures and swapping by parity in the shader:** kept recordings need it.
- **Guide and signature bound when their setting is off:** lets the setting change without a graph build.
- **The three `declare*` callbacks:** they look like boilerplate, but the module cannot know what the host's HLSL reads.
- **Terrain's scratch as buffers, not textures:** aliasing reasons, stated at Terrain.cpp `RegisterScratch`.
- **CORTAO as `AddPasses` rather than an extension:** simplest for a host that owns its graph. Offer `HostFrame` as well only if
  a consumer asks.
- **Core targets without the graph** (as ORG-Materials has): not worth it. These modules are passes; Terrain's
  `TerrainGpuTypes.h` already has no dependency.

## 7. Not checked

No build, no compile, no GPU. B1's visible effect, whether the kernels compile at SM 6.6, DXIL equality, and the standalone CMake
configure are all untested. `stochasticSelect`, `stochasticShade`, `stochasticGuide` and `stochasticDenoise` were surveyed by
structure and searched, not read line by line; the same for the middle of `terrainRvtCommon.hlsli` and the BC encoders.
TerrainManager, SARP's terrain producer and the external consumers' code were not reviewed.
