# ORG packages: plan for outside consumers (proposal, 2026-12-21)

Status: **stages 1 and 2 and the rename (section 7) are done (2026-12-22), and the rest is a proposal.** It combines six studies in [studies/](studies/), which hold the file:line evidence. The
studies were made by reading code. Nothing was run to reproduce a bug. "Checked" below means that a second reader confirmed the
claim in the code.

Packages: ORG-ClusterLOD, ORG-VirtualShadowMaps (VSM), ORG-Transparency, ORG-DepthPyramid, ORG-CORTAO, ORG-StochasticDI,
ORG-TerrainRVT, ORG-Materials and ORG-Hair, on top of OpenRenderGraph (ORG), ORGModuleServices (OMS) and BasicRHI.

## 1. Where the packages stand

| Package | For a new consumer | Largest obstacle |
|---|---|---|
| Hair | Closest to ready: sample, golden image, fallbacks | Heavy defaults (about 475 MB); no change without its owner session |
| CORTAO, DepthPyramid, Transparency | Good shape | No sample, no tests of their own |
| ClusterLOD | Builder and cache work without a graph or GPU (Windows) | The runtime has no sample, stub shaders or defaults |
| Materials | Compiler and codegen usable alone | MaterialX is found only through BR; no path from nothing to a drawn material |
| StochasticDI | Clean boundary | About 23 host shader functions that no document lists |
| TerrainRVT | Clean boundary | Defaults take about 1.5 GB of GPU memory (BR uses about 255 MB) |
| VSM | Not usable without copying BR code | Clipmap cameras and local light faces are built in BR; needs CLod's settings |

The Community Shaders fork uses only the base (ORG, OMS, BasicRHI), none of the nine packages yet.

## 2. Bugs

| # | Package | Bug | Affects BR/SARP today | Checked |
|---|---|---|---|---|
| B1 | Materials | An offline compile that dies after a generator change leaves an archive that is accepted as current but names programs that were never compiled (`ProgramSourceStore.cpp` `UpdateArchiveLocked`, called while planning) | Yes: on-demand compiles after an interrupted preprocess | Yes |
| B2 | Materials | Usage records are deleted before the archive that absorbs them is written (`TakeUsage`) | Yes, same case | Yes |
| B3 | Materials | A damaged generated program file is never repaired | Possible after a crash | No |
| B4 | TerrainRVT | `TerrainRvtFrameResetCS`: every thread reads `RvtInfo[0]`, thread 0 overwrites it in the same dispatch, so some pages can survive a content change | Possible | Yes |
| B5 | VSM | The sun's direction is compared with the previous frame's, so a slow sun never resets the cached shadows | Possible; depends on how the sun moves | Yes |
| B6 | DepthPyramid | Above 4096 padded texels, coarse mips are partly unwritten; CLod's occlusion reads them | Only when rendering that wide | No |
| B7 | ClusterLOD | The refined group is packed into 16 bits unchecked (`ClusterLODClustering.cpp:1696`) | Only meshes with 65,535+ groups | Yes |
| B8 | ClusterLOD | The writer and the shader derive the tangent basis from different normals (fixed in stage 4: the writer now uses the decoded normal, as the shader does) | A few normals | No |
| B9 | ClusterLOD | The cache key ignores the build settings passed in (fixed in stage 4: `CLodCache::BuilderSettingsCacheKey`) | Consumers; BR to be established | No |
| B10 | ClusterLOD | Opacity micromap freshness compares only the container's size (fixed in stage 4: the micromap file stores the container's content hash) | Rare | No |
| B11 | VSM, ClusterLOD | Settings are read with `.value()` although the service is documented as optional | Consumers only | Yes (VSM) |
| B12 | CORTAO | Wrong result, with no error, when frame size and resource size differ | Consumers only | No |
| B13 | Materials | `SharedProgramCache` ignores a second caller's defines; archive identity depends on registration order | Latent | No |

The studies list further, smaller ones.

## 3. The base has forked (blocks other work)

Solved by stage 2 on 2026-12-22. Before it, BR and the Community Shaders fork used different lines of the base. On 2026-12-21, `dev` was ahead of BR's pins by 82 commits in
ORG (which also had one commit `dev` lacked), 28 in OMS and 53 in BasicRHI. OMS `dev` removed the module facade on 2026-12-18
(`9684bcf`, "Nothing used it"), but `MaterialsModule.h` derived from it. So Materials did not compile against the base that
Community Shaders uses, and BR broke when it took `dev`.

## 4. Stages

Each stage is committed and gated on its own. Stages 1 and 2 can run in parallel. Stage 4 touches only ClusterLOD and its
callers, so it can run beside 3 or 5 in a worktree.

1. **Bug fixes that change no API and no stored bytes (done 2026-12-22).** B1-B4, B6 (an error, or the split dispatch), B7 (a build error), B10-B12.
   B5 needs a decision first (question 5).
2. **One base line (done 2026-12-22).** Materials and BR left the facade, and BR takes `dev` of ORG, OMS and BasicRHI. Before a base
   change is pushed, `materials_gate.py build ctest '--ctest-exclude='` in SARP builds all nine packages with every test.
3. **Consumer basics (done 2026-12-22).**
   - `OrgModule.cmake` in OMS: dependencies, test switches, shader staging and one boundary audit for all packages, instead of a copy in each.
     A package needs `ORG_MODULE_SERVICES_DIR` and finds the rest beside it; the variables are the same for all nine. A missing dependency
     stops the configure with the package, the dependency, the variable and the repository's address.
   - Tests, tools and samples are off inside another project. BR turns them all on.
   - `scripts/org_package_configures.py` configures every package alone, all nine in a small host, and builds with a dependency missing.
     Run it after a change to a package's CMake.
   - TerrainRVT's defaults take 269 MiB instead of 1.6 GiB, and `EstimateRvtMemory` gives the size of any settings.
   - StochasticDI's README lists its 24 host functions, and `shaders/fallback/` implements them; a test compiles every pipeline against them.
   - `https` submodule URLs in BR. The READMEs' build sections are true again.
   - Materials: MaterialX from a source tree, a package or the host (1.39.4 or later), the offline tool `MaterialsCompile`, fallback host hooks,
     and `samples/PlainOrgHost`, which draws four MaterialX documents without BR.
   - Nothing that used ORG linked against BasicRHI's default settings (Vulkan off): BasicRHI now has stubs for the missing functions.
     The Vulkan headers are still needed to compile ORG. All nine packages were built outside BR with the default settings.
   - `org::Sampler` is implemented in ORG, which declared it; until then a plain host could not link it.
4. **The CLod format from one schema (done 2026-12-22)** (section 5). In two commits: the conversion, which left every cached container
   byte-identical, then the one rebuild: B8, B9, the micromap check (B10), the names (attribute sets, W92) and the layout hash as identity.
5. **One breaking pass for names**, as Materials had: `org::<package>`, one include prefix each, `detail/` for internals, Core
   targets without the graph where that makes sense, settings ids, environment variables moved to the host. All at once, so
   that consumers break once. **Names, include prefixes and environment variables done 2026-12-22** (section 7); `detail/`, Core targets
   and settings ids are open.
6. **A plain-ORG sample and headless test per package**, after Hair's `PlainOrgHost`. For VSM, first move clipmap building and local
   face selection from BR into the package.
7. **Vulkan for packages.** The shipped module host makes only DXIL, while Community Shaders runs on Vulkan by default. Prove it with
   DepthPyramid or CORTAO. Move this up if Community Shaders adopts a package soon.
8. **Internal clean-up**, only where the studies show a gain: dead code, one depth pyramid instead of two, CLod's reader, builder and
   runtime as separate targets, shared culling code out of `workGraphCulling.hlsl`.

## 5. The CLod page format

**Built 2026-12-22.** The schema is `Plugins/ClusterLOD/format/clod_page.format.jsonc`, the generator `tools/CLodFormatGen`; ClusterLOD's
README ("The page format") says how to change it. Before that, four places in C++ held the page's section order, HLSL mirrored the
structs by hand, and there were several decoders for the same streams. The design:

- **One schema file** describes the packed structs, the page's sections and its bit-packed streams.
- **A small C++ generator** in ClusterLOD writes the structs, the layout planner, the writer, a reader that validates, and the
  HLSL accessors, in the load shapes the shaders use now.
- **The outputs are checked in**, and a test fails when they are stale. Consumers need no generator, parser or Python.
- **The schema's hash enters the cache identity**, which replaces hand-bumped numbers.
- **Not in the schema:** quantisation and clustering choices, GPU-only queues, micromap bits, the material graph and archive.
- The generator moves to OMS when a second package needs it (VSM's stats struct and Materials' shared constants are candidates).

Order: pin today's pages with golden tests; generator beside the manual code; move the C++ readers (every cached page must read
the same); move the writers (cache trees byte-identical); move the HLSL one family at a time (DXIL identical); then the schema hash.
Combine that last step with B8 and B9, so that all CLod caches are rebuilt **once**. First show that two builds of unchanged code
give identical caches.

## 6. Questions for the owner

1. ~~Facade~~ **Decided 2026-12-21:** Materials and BR move off it. Loadable module DLLs are still wanted, for a later Community
   Shaders API, through ORG's own contributor API (`ContributorAPI.h`), not through a layer in OMS.
2. ~~Licence~~ **Decided 2026-12-21:** MIT for all the ORG repositories, as ORG has (this replaces a short-lived choice of GPL-3.0). Added
   the same day. BR's own code and SARP have no licence yet.
3. ~~Schema syntax~~ **Decided 2026-12-21:** JSON with comments.
4. ~~Names~~ **Decided 2026-12-21:** one breaking pass, without aliases.
   **Names decided 2026-12-22** (section 7).
5. ~~Sun (B5)~~ **Decided 2026-12-21:** a setting, 0.25 degrees by default; the shadow direction moves in the same steps.
6. ~~CLod caches~~ **Decided 2026-12-21:** one full rebuild, for the schema hash, B8 and B9 together.
7. ~~First package~~ **Decided 2026-12-21:** probably Materials. So its sample, its MaterialX sourcing and its Vulkan path come first in
   stages 3, 6 and 7.
8. ~~`VirtualShadowMapSetupHistory.h`~~ **Decided 2026-12-21:** keep it. It is the attempt at D128 of 2026-12-17, reverted on purpose because
   `record-list-coverage` lost shadow tiles (62 instead of 229). The whole attempt is in SARP's `build/cs5_d128_attempt`. To integrate it, on
   top of the held sun direction (B5): start over when the atlas's memory moves (`GetBackingGeneration`), invalidate pages when a
   material's programmable coverage becomes ready, and clear the per-graph candidate count on each graph's first frame.
   **In use since 2026-12-23 (D128 fixed):** rebuilt graphs continue the shadow cache. The attempt's missing shadows were casters
   left out of the first pages while their raster pipelines were still building; writers now report them
   (`org::vsm::State::CastersLeftOut`, `CastersDrawn`), and the cache starts over once when they can be drawn. The setup clears the candidate
   count every frame, as a new graph's buffer is new.
9. **Decided 2026-12-21, removals:** StochasticDI's nine rejected experiments and the recompilation of retired material programs (D216).
   **Open again:** OMS's `HzbPass` was to go as unused, but the Community Shaders fork uses it (occlusion culling, on `org_integration`).

Smaller questions are at the end of each study.

## 7. The names (decided 2026-12-22)

Repositories and packages keep their `ORG-*` names, and shader folder prefixes (`CLodShaders/` ...) stay. No aliases.

| Package | Namespace now | Becomes | Include folder now | Becomes |
|---|---|---|---|---|
| ORG-Materials | `org::materials`, global `slab` | `slab` to `org::materials::slab` | `ORGMaterials/` | stays |
| ORG-ClusterLOD | `clod`, `CLodCache`, `CLodCacheLoader`, `clod_texture` and other small ones, global names | `org::clod`, the small ones inside it | `CLod/` | `ORGClusterLOD/` |
| ORG-VirtualShadowMaps | `vsm`, global `Vsm*` names | `org::vsm` | `VSM/` | `ORGVirtualShadowMaps/` |
| ORG-Transparency | `oit` | `org::oit` | `OIT/` | `ORGTransparency/` |
| ORG-DepthPyramid | `depthpyramid` | `org::depthpyramid` | `DepthPyramid/` | `ORGDepthPyramid/` |
| ORG-CORTAO | `cortao` | `org::cortao` | `CORTAO/` | `ORGCORTAO/` |
| ORG-StochasticDI | `stochastic` | `org::stochasticdi` | `StochasticLighting/` | `ORGStochasticDI/` |
| ORG-TerrainRVT | `terrain` | `org::terrain` | `Terrain/` | `ORGTerrainRVT/` |
| ORG-Hair | `br::hair` | `org::hair` | `Hair/` | `ORGHair/` |

Host names inside the packages go too: Materials' `BR_materials_*` glTF extensions become `ORG_materials_*`, its `br.*` names `orgm.*`,
and the `BR_*`, `BASICRENDERER_*` and `SARP_*` environment variables become options the host sets (or `ORGM_*` and the like for tests).
Order: Materials first, then the other eight together.

**Done 2026-12-22, all nine.** What differs from the plan: the environment variables were renamed by prefix and did not become host
options. What ORG-ClusterLOD reads is `ORGCLOD_*` (`ORGCLOD_RT_*` for ray tracing, `ORGCLOD_CACHE_PACK`), what ORG-Hair reads is
`ORGHAIR_*`; variables that only a host reads keep their names (`SARP_RT_PATH_TRACING`, `SARP_CLOD_UNIFIED_CULLING` ...). The cache root
and the asset settings path are given by the host (`SetCacheRootProvider`, `SetAssetSettingsPathProvider`). In ClusterLOD the resource
names are in `org::clod::res`, `rt` and `in`, and in VirtualShadowMaps in `org::vsm::res` and `in::view`. The names of the graph's resources (`"Vsm::Frame"`)
are as before. Hair's staged shaders are in `HairShaders/ORGHair/`; the other staged shader folders stay.
