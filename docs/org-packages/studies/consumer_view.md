# The ORG packages from a consumer's side

Study date 2026-12-21. Read-only. BR = `BasicRenderer`, OMS = ORGModuleServices, ORG = OpenRenderGraph, CS = the Community
Shaders fork. Paths are relative to BR unless a repository is named. "Verified" means a command or a configure run showed it;
nothing was compiled, so nothing here proves that a package compiles or links outside BR.

## 0. Main results

1. **CS uses none of the nine modules.** Its `.gitmodules` and `cmake/RenderGraph.cmake:20` name OpenRenderGraph, BasicRHI,
   BasicTelemetry, volk, OMS and tree-sitter-hlsl. `src/` includes nothing from `ORGModuleServices/Modules/`, and
   `cmake/RenderGraph.cmake:73-74` says so: "The named-slot shader scanner is for hosts of render graph modules, which CS is not".
   It is a consumer of the base, and a possible first consumer of the modules.
2. **The base has forked between the two hosts, and one side has broken a module.** OMS `dev` commit `9684bcf` (2026-12-18)
   removed the module facade because "Nothing used it: no host, sample or library includes the facade headers". ORG-Materials
   does: `include/ORGMaterials/MaterialsModule.h:34` includes `ORGModuleServices/Facade/Module.h` and `Module` derives from it
   (`:89`). BR uses it too (`BasicRenderer/src/Runtime/Renderer/RendererGraphConstruction.cpp:2318`). So
   `ORGMaterials::Org` cannot compile against OMS `dev`, which is what CS pins. No pin, CI or test could have shown it.
3. **The shipped plain-ORG module host makes DXIL only.** `ORGModuleServices/src/Modules/DefaultModulePipelineService.cpp:219`
   sets `ShaderBinaryFormat::Dxil` whatever the device is; the CS-side `dev` has the same line. CS runs on Vulkan by default.
   Without its own `IModulePipelineService`, CS cannot build one module pipeline.
   The Vulkan switch also has two names: OMS defines `BASICRHI_SHADER_API_VULKAN` (`Programs/ShaderTarget.h:24`), while
   `shaders/Modules/orgRtasArgs.hlsli:20` and ClusterLOD's `rayTracingSceneBuild.hlsl:1866` test
   `BASICRENDERER_SHADER_API_VULKAN`, which only BR's PSOManager defines.
4. All nine modules do configure, alone and together, once the traps in §3 are known.

## A1. The family compared

### Names and builds

| Repo | Folder | CMake project | Targets (alias) | C++ namespace | Include prefix | Shader prefix (host prefix) | Build switches |
|---|---|---|---|---|---|---|---|
| ORG-ClusterLOD | ClusterLOD | ORGClusterLOD | CLodCacheFormat, CLodBuildCore, CLodRuntime (`ORGClusterLOD::CacheFormat/BuildCore/Runtime`) | `clod`, also `CLodCache`, `CLodCacheLoader`, `clod_texture` | `CLod/`, `ThirdParty/` | `CLodShaders/` (`CLodHost/`) | `CLOD_*`, `ORGCLUSTERLOD_*_DIR` |
| ORG-VirtualShadowMaps | VirtualShadows | ORGVirtualShadows | VsmCore (`ORGVirtualShadows::Core`) | `vsm` | `VSM/` | `VsmShaders/` (`VsmHost/`) | `ORGVSM_*_DIR` |
| ORG-Transparency | Transparency | ORGTransparency | `ORGTransparency::Contract`, `::Avboit`, `::Samples` | `oit` | `OIT/` | `OitShaders/` (`OitHost/`) | `ORGTRANSPARENCY_*_DIR` |
| ORG-DepthPyramid | DepthPyramid | ORGDepthPyramid | `ORGDepthPyramid::DepthPyramid` | `depthpyramid` | `DepthPyramid/` | `DepthPyramidShaders/` | `ORGDEPTHPYRAMID_*_DIR` |
| ORG-CORTAO | CORTAO | ORGCORTAO | `ORGCORTAO::CORTAO` | `cortao` | `CORTAO/` | `CortaoShaders/` | `ORGCORTAO_*_DIR` |
| ORG-StochasticDI | StochasticLighting | ORGStochasticLighting | `ORGStochasticLighting::StochasticLighting` | `stochastic` | `StochasticLighting/` | `StochasticShaders/` (`StochasticHost/`) | `ORGSTOCHASTIC_*_DIR` |
| ORG-TerrainRVT | Terrain | ORGTerrain | `ORGTerrain::Terrain` | `terrain` | `Terrain/` | `TerrainShaders/` (`TerrainHost/`) | `ORGTERRAIN_*_DIR` |
| ORG-Materials | Materials | ORGMaterials | `ORGMaterials::Core/Org/MaterialsMtlx/MaterialsSkyrim` | `org::materials`, `slab` | `ORGMaterials/` | `MaterialsShaders/`, `MaterialsKinds/`, `MaterialsPrograms/` (`MaterialsHost/`) | `ORGMATERIALS_*`, `SLABCORE_OPENPBR_BSDF_DIR` |
| ORG-Hair | Hair | ORGHair | HairCore, HairModule (`ORGHair::HairCore/HairModule`) | **`br::hair`** | `Hair/` | `HairShaders/` (`HairHost/`) | `ORGHAIR_*_DIR` |

### Packaging

| | Nine modules | OMS | ORG | BasicRHI | BasicTelemetry |
|---|---|---|---|---|---|
| install / find_package | none | yes, incomplete (below) | yes | yes | yes |
| Version, tags, changelog | none; no tags | "1.0.0" in the config file, no tags | 1.0.0 (its vcpkg.json: 0.1.0) | 1.0.0 (vcpkg.json: 0.1.0) | 1.0.0 |
| License file | **none** (only CORTAO's vendored code has one) | **none** | MIT | **none** | **none** |
| CI | none | none | none | none | none |
| Record of the ORG/OMS/RHI commits it works with | **none**: no `.gitmodules`, although CMake comments say "the repository's submodules by default" | none | none | n/a | n/a |
| Package manifest (vcpkg.json) | none | none | yes | yes | none |
| README | good, all nine | long, one stale line (§A5) | good | good | **none** |

Tests that run alone (`ctest -N` on the standalone configures): Materials 28 (27 for Core alone), Hair 25. The other seven have
**only their boundary audit** (ClusterLOD also lists BasicTelemetry's test).

### What a consumer trips on

- Repository, folder and target names differ for four packages: VirtualShadowMaps/VirtualShadows/VsmCore,
  StochasticDI/StochasticLighting, TerrainRVT/Terrain, and Transparency's `OIT/` includes and `oit` namespace.
- `br::hair` is the host's namespace in a standalone package.
- Generic include roots: ORG exports `Render/`, `Resources/`, `Interfaces/`, `Managers/`, `RenderPasses/`; BasicRHI exports its
  whole source folder (`BasicRHI/CMakeLists.txt:347-350`), tests and `third_party` included; ClusterLOD exports `ThirdParty/`.
- BR's `.gitmodules` uses `git@github.com:` for every first-party submodule. A consumer without a GitHub SSH key cannot clone
  recursively. CS uses `https://` for the same repositories.
- The published heads lag: ORG-Materials is 11 commits behind the local one, Terrain 1, and BR's OMS commit `bd57a1a` is on no
  remote branch. The public Materials still has `<Materials/...>`. This is the owner's push policy, but nobody outside can
  reproduce BR's head today.

## A2. Declared and real dependencies

Declared and real mostly agree: every module links ORG and OMS publicly, and its includes stay inside that. No cycles. The only
module-to-module links are ClusterLOD to VirtualShadows and to Transparency, both optional.

| Hidden or misplaced need | Evidence |
|---|---|
| Hair as a subdirectory needs the **host** to have called `find_package(nlohmann_json)`; Hair calls it only when standalone | `Plugins/Hair/CMakeLists.txt:15`; configure error in run h4 |
| OMS needs a tree-sitter-hlsl checkout beside it by default (`ORG_MODULE_SERVICES_SHADER_SLOTS` is ON), and no module README says so | `ORGModuleServices/CMakeLists.txt:176-201`; run dp_no_ts |
| OMS takes `dxcapi.h` from a sibling FidelityFX-SDK checkout or the Vulkan SDK. With neither, it only warns, and `ORGModuleServices::ModulePipelines` silently does not exist | `CMakeLists.txt:74-93, 281`; run dp_novk |
| BasicTelemetry is needed by ORG but missing from every module's build instructions | `OpenRenderGraph/CMakeLists.txt:53-65` |
| ClusterLOD's meshoptimizer: BR carries a 1.3 tree in `ThirdParty/`; the README does not name a version | `Plugins/ClusterLOD/README.md:127` |
| BasicRHI's public `rhi.h:2318` uses `std::to_underlying` (C++23), but no base target propagates C++23; OMS advertises `cxx_std_20` | `ORGModuleServices/CMakeLists.txt:67` |
| `TBB::tbb` can be USD's old TBB; oneTBB must have been built with a preview macro for OMS's arenas | `ORGModuleServices/cmake/AsyncScheduler.cmake:8-14, 28-30` |
| Module ABI headers must be registered by the host under `ORGModuleServices/`, from a source tree: OMS does not install its shaders | `ORGModuleServices/CMakeLists.txt`, install section |

Duplicates: `ffx_a.h` and `ffx_spd.h` exist three times, byte-identical (OMS `shaders/`, DepthPyramid, BR). Five separate
spdlog-flavour variables must agree or the link collides: `BASICRHI_`, `OPENRENDERGRAPH_`, `ORG_ASYNC_STATE_GRAPH_SPDLOG_TARGET`,
`CLOD_SPDLOG_TARGET`, `BASICRENDERER_SPDLOG_TARGET`.

## A3. Standalone configures

CMake configure and generate only, on `git archive` copies of each HEAD, against BR's already installed vcpkg packages. Logs are in
`org-study\consumer_view_logs\<run>.log` (the build folders and clones were deleted afterwards).

| Run | Setup | Result |
|---|---|---|
| dp_defaults | DepthPyramid, no arguments | Fails: `external/OpenRenderGraph` does not exist |
| dp_readme_nopkgs | README command | Fails: spdlog not found. The README names no packages |
| dp_readme_pkgs | README command + `CMAKE_PREFIX_PATH` | Fails: `flecs::flecs` not found. A static flecs exports only `flecs::flecs_static`; ORG's installed config handles that (`cmake/OpenRenderGraphConfig.cmake.in:9`), its `CMakeLists.txt` does not |
| dp_vcpkg | the same + vcpkg toolchain | **Passes** (tree-sitter-hlsl happened to be beside OMS) |
| dp_no_ts | the same, without that sibling | Fails: OMS, no `src/parser.c` |
| vsm, CORTAO, Transparency, Stochastic, Terrain, Hair | README + toolchain + siblings | **Pass**. VSM's README omits `ORGVSM_MODULE_SERVICES_DIR`, which it needs |
| clod_vcpkg | README, no meshoptimizer | Fails: package not found |
| clod_mo, clod_rt | with meshoptimizer 1.3; runtime ON | **Pass** |
| mat_core | Core alone, no toolchain at all | **Passes**: the easiest package in the family |
| mat_all | the README's "Everything" command | **Fails**: `ORGModuleServices::ModulePublication` not found. Needs `-DORG_MODULE_SERVICES_ENABLE_ASYNC_STATE_GRAPH=ON`, which the README does not say |
| h1 | host adds DepthPyramid and VSM without ORG | Fails with a generic target error. Only Materials explains itself (`CMakeLists.txt:106-108`) |
| h2 | FetchContent of ORG, OMS, DepthPyramid | Fails: ORG looks for `../BasicRHI`, and FetchContent names folders `basicrhi-src` |
| h3 | the same, with BasicRHI, BasicTelemetry and the grammar fetched first | Fails: OMS's facade sample names `<ORG>/../BasicRHI/tests/StreamlineStubs.cpp`. Passes with Streamline off (h6). OMS `dev` no longer has the sample |
| h4 | host adds all nine | Fails twice: Hair (nlohmann_json), and **Materials builds its tests in every host** |
| h5 | h4 + find nlohmann_json + `ORGMATERIALS_BUILD_TESTS=OFF` | **Passes** |
| h7 | h5 on the ORG/OMS/RHI commits CS pins | Configures; Materials would then fail to compile (missing facade header) |

The Materials test bug: the option defaults to `${PROJECT_IS_TOP_LEVEL}` (`Plugins/Materials/CMakeLists.txt:39`), but the module calls
`project()` only when standalone, so in a host the variable is the host's own and is true. The cache of h4 shows
`ORGMATERIALS_BUILD_TESTS=ON`. Hair (tests, a tool and the sample) and ClusterLOD (CLodEval) have no switch at all.

What each route needs:

- **add_subdirectory:** works today; needs clear errors, test switches and complete dependency finds.
- **FetchContent:** needs dependencies found by target, not by `../Name`.
- **find_package:** absent in all nine. OMS's package installs no shaders and does not export ShaderSlots, ModulePipelines or
  ModulePublication, so an installed OMS cannot host a module. I would not build install support for the modules yet (§C).

## A4. Shared conventions

| Convention | State |
|---|---|
| Shader staging | Every module has its own `<name>_stage_module_shaders(target dir)`, 17 to 35 lines each, nearly the same code |
| Standalone block | The same `<PREFIX>_OPENRENDERGRAPH_DIR` / `_MODULE_SERVICES_DIR` block, nine times. Materials defaults to `../../`, the rest to `external/` |
| Boundary audit | Nine CMake scripts, 53 to 143 lines, same job |
| Pipelines | All go through `IModulePipelineService`. Good |
| Host input | Small modules: an `Options` struct of functors. ClusterLOD: installed global services. Hair: a host object. Materials: a facade module plus free passes. Four shapes |
| Entry point | `MakeExtension`, `MakePass`, `AddPasses` (CORTAO), `Module::Create` (Materials), others in classes |
| Root constants | Shared headers, two styles: `#define X UintRootConstantN` (ClusterLOD, Hair) and plain slot numbers (Stochastic) |
| Settings | `ISettingsService` in ClusterLOD and VSM; functors elsewhere |
| Environment variables | ClusterLOD (129) and Hair (51) carry distinct `BASICRENDERER_`, `SARP_`, `BR_` and `HAIR_` names as string literals, tools included; most are environment variables |
| Logging | ClusterLOD has 286 direct `spdlog::` calls, Hair 41, VSM 4; the others throw and do not log. No way to redirect |
| Telemetry | `ITelemetryService` in ClusterLOD and VSM; Tracy directly in ClusterLOD |
| Errors | `std::invalid_argument` for missing options, consistently. Good |
| Threads | ClusterLOD: oneTBB directly plus `ICLodTaskScope`; Materials: `ParallelFor` seam; Hair: `std::thread` in the groom builder |
| ABI versions | Settled (Module_Boundary_Survey §4.1); not reopened |

## A5. The base

**OMS** is three packages in one repository: CPU async and containers (`Async/`, `ShaderStore`, `Cpu/`), GPU host machinery (growable
buffers, `Programs/`, `Passes/`, on `dev` also `Host/`, `Memory/`, `Fx/`), and the module contract (`Modules/`). CS uses the first two
heavily and none of the third; modules use mostly the third. The targets are partly split already, but `ORGModuleServices` itself
still holds both halves.

- **Two shader models.** OMS's own passes take a host-built `ComputeKernel` (`Passes/HzbPass.h`); modules declare pipelines through
  `IModulePipelineService`. A pass from one side does not run on the other.
- **Two depth pyramids.** OMS `HzbPass` (used by CS, which added array HZBs on `dev`) and ORG-DepthPyramid, both SPD.
- `Async/Detail/StateGraphImplementation.h` (4,742 lines) is installed as a public header, by design for custom bindings.
- README: the first bullet promises "D3D12 upload allocations and shader-visible descriptor heaps"; no header offers them.
- `Modules/` is described as BasicRenderer's layout and names throughout (34 mentions in its headers and shaders). The module root
  ABI is 117 constants; CS's rules ask for small push blocks because the rest spills to memory on Vulkan
  (`docs/development/shader-rules.md:179`). Whether that costs anything was not measured.
- There is no "write a host" guide. The nearest is Hair's `samples/PlainOrgHost` (1,084 lines).

**ORG:** good README and docs; one C contributor sample, no C++ host sample. **BasicRHI:** Streamline and PIX default ON, which gives
two warnings on every fresh configure, and with the headers present the host must also supply the Streamline symbols (CS writes
forwarders for this, `cmake/RenderGraph.cmake:31-33`). **BasicTelemetry:** no README or license; tests and tools default ON.

Host cost in BR, as a measure of adoption: CORTAO 63 lines of C++, DepthPyramid 66, Transparency 118, VSM 174, Stochastic 210 (+407
HLSL), Hair 737 (+785), Terrain 768 (+779), ClusterLOD 6,006 (+242), Materials 10,360 (+1,649). The small modules are ready for
others; ClusterLOD and Materials are not yet.

## A6. Shared structs and serializers

There is no common mechanism. Three styles exist:

1. **One header compiled as C++ and HLSL:** Hair (14 headers), Terrain (`TerrainGpuTypes.h`), Stochastic. Cannot drift.
2. **Two hand-written copies with `static_assert(sizeof)`:** ClusterLOD (30+ struct names defined on both sides), VSM (12),
   Transparency (5), OMS scene contracts. A size check misses two swapped fields of equal size.
3. **Byte-addressed packing by hand on both sides:** ClusterLOD's pages. `clodPageFormat.h` shares only six size macros.

CPU serializers: small `Writer`/`Reader` pairs are written again in OMS `ShaderStore.cpp:95`, Materials `ProgramSetArchive.cpp:22`,
`MaterialGraphSerial.cpp:14`, `SkyrimMaterial.cpp:41` and `ProviderLibrary.cpp:73`, and in BR's `NifLoader.cpp:1172` and
`USDMaterialCache.cpp:31`. The ones I read check their bounds, and they carry versions.

**Should the CLod generator be one shared tool? Yes, with a narrow scope.** Use it for packed or byte-addressed layouts that C++ and
HLSL both touch. Struct mirrors should move to style 1, which needs no tool. Variable, tree-shaped CPU files (graphs, archives)
gain little from it.

**Where:** `ORGModuleServices/tools/`, as a build-time script with no runtime library. Each package commits its schema and the
generated C++/HLSL, and a ctest regenerates and compares. Consumers then need neither Python nor OMS to build
`CLodCacheFormat`, which must stay free of ORG. Start it inside ClusterLOD and move it when a second package uses it. The schema's hash
should feed the cache identity. The clod-format study owns the schema itself.

## B. The first consumer: Community Shaders

Branch `org_integration`, head `34c8fc5` of 2026-12-21 (the newest of the ORG branches). Pins against BR:

| Package | CS pin | CS has, BR lacks (non-merge commits) | BR has, CS lacks |
|---|---|---|---|
| ORG | `d68a7cf` | 66 | 1 (`7c675d4`, D159, on `materials/d159-resolver-hint`) |
| OMS | `89b2bb5` (= `origin/dev`) | 22 | 1 (`bd57a1a`, protected set, unpublished) |
| BasicRHI | `7f855e6` | 40 | 0 |
| BasicTelemetry | `617c09d` | 4 | 1 (`ad3a4dd`) |

CS is **ahead**, not behind. No header the modules include is missing from the CS pins except the facade; behaviour changes were not
checked.

What CS carries, and what would remove it:

| CS carries | Evidence | Package change |
|---|---|---|
| 33 forced cache variables to configure four packages | `cmake/RenderGraph.cmake:34-63, 70-82` | One spdlog variable; library-friendly defaults (tests, tools, Streamline, PIX off) |
| Copies OMS's shaders into its own source tree at configure time | `:88-99`, `.gitignore:18` | A shared staging function for OMS's shaders and every module's |
| Includes six OMS `cmake/*.cmake` files by path, in a required order | `:87, 195, 210`; `FrameExecutor.cmake:4`; `DclfSceneGraph.cmake:4`; `CMakeLists.txt:454` | OMS options or components that define those targets |
| Its own tree-sitter build, posing as the vcpkg target name | `cmake/TreeSitter.cmake:1-17` | OMS accepts a tree-sitter source folder, as it does for the grammar |
| Finds DXC in the Vulkan SDK and ships it; only a warning when missing | `:101-111` | Document the DXC requirement in one place |
| A oneTBB port built with a preview macro | `cmake/ports/tbb/portfile.cmake` | Ship the port, or detect the macro at configure |
| A header-only DirectX-Headers port, and a Tracy port with an added option | `cmake/ports/directx-headers`, `cmake/ports/tracy` | Family-wide vcpkg overlay and baseline |
| Adds debug-info flags to ORG and BasicRHI targets; keeps volk first in unity batches | `:183-189`; `cmake/BuildSpeed.cmake:84-89` | Small: a volk-first header in BasicRHI |
| Forwarding headers from its names to OMS's (`ComputeProgram.h`, `Lanes.h`, ...) | `src/RenderGraph/` | None: normal adaptation after code moved into OMS |
| Its own fork of DXVK | `.gitmodules` | None: not a package problem |

I found no patched copy of an ORG package in CS: it fixes them upstream on `dev`. That is why `dev` moves fast, and why BR and the
modules have to follow it.

**The recent ORG-Materials breaking changes** (`org::materials`, `<ORGMaterials/...>`, `orgm_`, Core/Org): CS has none to take, because
it does not use Materials (a search for the old and new names finds no use). When it adopts it, it starts on the new names. It will need:
the facade question settled, a Vulkan pipeline service, and the published commits.

## C. Proposed package standard

1. One name for repository, folder, project, target prefix, include prefix and namespace (`org::<name>`).
2. LICENSE, README (purpose, dependencies with versions, host obligations, three build routes), CHANGELOG, a version in `project()`, and a tag
   whenever a host moves its pin.
3. A checked record of the ORG, OMS, BasicRHI and BasicTelemetry commits it was tested with.
4. Dependencies by target first, then an explicit `_DIR` variable; never `../Name`. A missing one stops the configure and says what to do.
5. Finds everything it links, also as a subdirectory.
6. `<NAME>_BUILD_TESTS`, `_TOOLS`, `_SAMPLES`, default OFF unless `CMAKE_SOURCE_DIR` is the package.
7. Its CMake features (C++ standard) on the target, PUBLIC where headers need them.
8. Shaders under one prefix, staged by the shared function; layouts shared with C++ in one header or generated.
9. No host names, host environment variables or direct global logging.
10. CI: configure alone and as a subdirectory, build, ctest, and compile the public headers one by one, on the recorded commits and on `dev`.

## D. Ranked proposals

### Quick wins

| # | Problem and evidence | Change | Packages | Breaking | Risk | Verify |
|---|---|---|---|---|---|---|
| 1 | Facade removed on OMS `dev` while Materials and BR use it (§0.2) | Before merging `dev` into BR: restore the facade, or move Materials and BR off it | OMS, Materials, BR | Depends on the choice | Medium: module object and exports | Build Materials and BR on the merged OMS; `MaterialsModuleTests` |
| 2 | Materials' tests build in every host; Hair and ClusterLOD have no switch (§A3) | Standard item 6 | Materials, Hair, ClusterLOD | Hosts that want the tests must ask | Low | Runs h4, h5 |
| 3 | Missing finds and unhelpful errors (h1, h4, mat_all, flecs) | Hair finds nlohmann_json always; the Materials message in all modules; Materials turns on or guards ModulePublication; ORG aliases `flecs_static` | all | No | Low | Rerun §A3's table |
| 4 | READMEs name dependencies incompletely; no license in 12 of 13 repositories | Fix both (license is the owner's choice) | all but ORG | No | None | A reader follows it on a clean machine |
| 5 | SSH submodule URLs in BR | `https://` in `.gitmodules` | BR | No (pushes can keep SSH through `pushInsteadOf`) | Low | Recursive clone without a key |
| 6 | C++23 in `rhi.h` not declared | `target_compile_features(BasicRHI PUBLIC cxx_std_23)`, or drop the one use | BasicRHI | No | Low | A C++20 consumer of `rhi.h` |

### Structural work

| # | Problem and evidence | Change | Packages | Breaking | Risk | Verify |
|---|---|---|---|---|---|---|
| 7 | No module can run on CS's backend through the shipped host (§0.3) | `DefaultModulePipelineService` takes the format from the device through `Programs/ShaderTarget.h`, which already does this for OMS's own programs; one Vulkan define for all shaders; then DepthPyramid or CORTAO as the Vulkan proof | OMS, one small module | No | Medium: BR's PSOManager can emit SPIR-V (`PSOManager.cpp:2446`), but its README calls the Vulkan backend unimplemented, and I found no test of module shaders there | A headless Vulkan run of one module |
| 8 | Two hosts, one moving base, no common check (§0.2, B) | One line of `dev` for ORG, OMS, RHI and Telemetry, and a small family build: all nine modules against the base's head, run before a base change is pushed | all | No | Low; the cost is keeping it running | It would have failed on `9684bcf` |
| 9 | Boilerplate nine times (§A4) | OMS `cmake/OrgModule.cmake`: dependency resolution, test switches, staging, boundary audit. Fetched folders found by target | OMS, all modules | Staging function names, unless wrappers stay | Medium | §A3's table, plus identical staged trees |
| 10 | Five spdlog variables, defaults meant for BR (§A2, B) | One `ORG_SPDLOG_TARGET` that the others default to; Streamline, PIX, tests and tools OFF by default | base, ClusterLOD | Defaults change; BR and CS set theirs already | Low | Configure BR and CS with their settings unchanged |
| 11 | OMS mixes a module contract with host machinery (§A5) | Separate targets inside the repository: async, GPU host, module contract. No new repositories | OMS | Link lines, unless the umbrella target stays | Medium | Boundary audit per target |
| 12 | Struct mirrors that only check size (§A6) | Move them to one shared header per package, VSM and Transparency first, then ClusterLOD beside its page-format work | VSM, Transparency, ClusterLOD | No | Low to medium: packing rules | Offsets from DXC reflection against `offsetof` |
| 13 | Two depth pyramids, three copies of SPD (§A2, A5) | Decide which one stays; keep one copy of the SPD headers in OMS | OMS, DepthPyramid, BR, CS | For the users of the one removed | Medium | Mip comparison on the same depth |
| 14 | Names (§A1), environment variables and logging (§A4) | `br::hair` to `org::hair` and the rest in one breaking pass per package, before others depend on them; variables become settings or options; a log callback in the module host | Hair, ClusterLOD, VSM, others | **Yes** | Low technically, wide diffs | Builds; a grep audit for host names |

### Leave it, because

- **find_package for the modules:** they compile with the host's options and change together with ORG. Source consumption is what CS and BR
  do. Finish OMS's package only when someone asks for it.
- **Merging the repositories into one:** it would solve the pinning, but CS wants only the base, and each module has its own pace. Proposal 8 gets
  most of the benefit.
- **A shared CPU serializer library:** the copies are small, bounds-checked and versioned, and Materials Core links nothing by design.
- **The contract versioning, resource lifetime and Materials API decisions:** already taken (Module_Boundary_Survey §6, Module_Resource_Ownership §5,
  handoff §00).

## E. Not checked

- Compiling or linking any package outside BR, or any package against the CS pins (only headers and target names were compared).
- Whether module shaders compile to SPIR-V, and what the 117-constant ABI costs on Vulkan.
- A fresh vcpkg install: the configures used BR's installed packages. MaterialX-dependent parts of Materials were skipped by configure.
- Linux. The insides of the modules (other agents). CS's code beyond its use of the packages.
- The older CS branches were only listed with their pins.
