# AGENTS.md

BasicRenderer is a DX12 research renderer built around virtualized geometry. This file covers
orientation, build and test; [README.md](README.md) covers the feature list and the reasoning behind
the dependency model, and [TESTING.md](TESTING.md) covers the sampling and benchmark harness.

Its own code is ~263k lines across 739 files. A further ~72k lines are vendored under
`ThirdParty/` and nine vendored submodules.

## Search scope — read this before your first grep

**Use `rg`, not `grep -r`.** There is an `.ignore` at the repository root that does two jobs:

1. It re-includes `BasicRenderer/`. The parent SARP repository's `.ignore` lists `BasicRenderer/` so
   that searches of SARP's code are not swamped by this submodule — and because ripgrep applies
   parent ignore files during traversal, that same pattern matches *this* repository's own source
   directory. Without the negation, `rg` here returns thousands of vendored files and not one line
   of BasicRenderer's own code.
2. It excludes eight vendored submodules, which are ~6,400 of the ~6,800 files ripgrep would
   otherwise walk. (`ThirdParty/` is already excluded by `.gitignore`.) To search one deliberately:
   `rg --no-ignore <pattern> GPU-Reshape/`.

With both in place, `rg` sees 1,209 files instead of 6,758, and 817 of them are this repository's
own source rather than none.

`grep -r` honors neither that file nor `.gitignore`, so it will also walk `out/`, which holds
generated shader dumps — including fully-preprocessed HLSL of ~10k lines that will match almost any
shader identifier you search for.

## Layout

Supported headers live in `BasicRenderer/include/BasicRenderer/`; private headers live
beside implementations in `BasicRenderer/src/`. `Runtime/Detail` declarations are
compile-visible for existing by-value members and are not supported consumer entry points.
See [renderer boundaries](docs/renderer-architecture.md) for the ownership contracts and placement rules.

| Path under `BasicRenderer/src/` | Contents |
|---|---|
| `Runtime/` | Renderer orchestration, device/resource services, scheduling, state graph, publication, frame support, and settings. |
| `Scene/`, `Animation/`, `Terrain/` | Ingestion, object/view state, skeletons and pose, and terrain residency. |
| `Assets/` | Format adapters, geometry representations/processing, textures, and caches. |
| `Pipeline/` | Recipes, shader compilation and pipeline state. |
| `Integrations/Materials/` | BasicRenderer's side of the materials module ([plan](docs/material/Materials_Module_Plan.md)): description lowering to `org::materials::slab::SlabGraph`, the material store and row publication with texture gating (`Store/`), the slab table upload (`Slab/`) and the evaluation adapter (`Evaluation/`: options, program defines). The model, the evaluation passes and the closure HLSL are the module's (`Plugins/Materials/`). Texture streaming is `Assets/Textures/Streaming/`. |
| `Lighting/`, `PostProcessing/` | Feature-owned CPU state, integration, and passes. |
| `Diagnostics/` | Telemetry, debug rendering, and menu implementation. |

Beside `BasicRenderer/`, `Plugins/ClusterLOD/` (the ORG-ClusterLOD submodule) holds CLod's GPU-free code: the
generator and cache format (`CLodBuildCore`, `CLodCacheFormat`, public headers `ORGClusterLOD/`) and `CLodEval`. `CLodCore/`
builds BasicRenderer's side of them (`CLodBrSupport`: CLod host services, the cache source identity) and `CLodEvalTests`.
BasicRenderer's caches share CLod's cache root (`ORGClusterLOD/CachePaths.h`, named by `SARP_CACHE_ROOT`). `Plugins/VirtualShadows/` (the
ORG-VirtualShadowMaps submodule) holds the virtual shadow map library (`VsmCore`): its writer contract (
`ORGVirtualShadowMaps/VsmWriter.h`, `ORGVirtualShadowMaps/VsmTypes.h`), which CLod, grass and hair draw through, and its shaders (`Plugins/VirtualShadows/shaders/`:
page management, the writer contract `vsmWriter.hlsli` and the receiver lookup `vsmReceiver.hlsli`, which
`shadows.hlsli` only includes; receivers declare its reads with `org::vsm::DeclareReceiverReads`). They are staged into `VsmShaders/` beside `shaders/` in the
runtime folder and reached through the `VsmShaders/` include prefix (registered by `PSOManager`); CLod and the renderer
include them directly, under their `Vsm*` names. The page management passes
(`src/PageManagement/`) run in the `VirtualShadows` graph extension (`ORGVirtualShadowMaps/VsmExtension.h`), which BasicRenderer registers after `CLodShadow`. `VsmModuleBoundaryAudit` keeps host and writer
headers out of the library. `Plugins/Transparency/` (the ORG-Transparency submodule) holds the transparency module's
contract (`ORGTransparency::Contract`: the anchors, resource names, shader interface ids and AVBOIT layouts under `OIT/`),
the AVBOIT extension and its passes (`ORGTransparency::Avboit`, `ORGTransparency/OitAvboitExtension.h`), a sample provider
(`ORGTransparency::Samples`) and all of their shaders, staged into `OitShaders/` and reached through the `OitShaders/` prefix.
BasicRenderer's side (bindings, shader interfaces, module host, view depth range) is `src/Integrations/Transparency/`;
`OitModuleBoundaryAudit` keeps host and provider headers out of the module. `Plugins/CORTAO/` (the ORG-CORTAO submodule) is
CORTAO screen-space AO (`ORGCORTAO::CORTAO`, `org::cortao::AddPasses` in `ORGCORTAO/Cortao.h`). Its shaders are staged into
`CortaoShaders/`, and BasicRenderer's side is `src/Integrations/CORTAO/`. `Plugins/DepthPyramid/` (the ORG-DepthPyramid
submodule) is the Hi-Z depth pyramid (`ORGDepthPyramid::DepthPyramid`, `ORGDepthPyramid/DepthPyramid.h`), staged into
`DepthPyramidShaders/`, with BasicRenderer's side in `src/Integrations/DepthPyramid/`. `Plugins/StochasticLighting/` (the
ORG-StochasticDI submodule) is stochastic direct lighting (`ORGStochasticLighting::StochasticLighting`,
`org::stochasticdi::MakeExtension` in `ORGStochasticDI/StochasticLighting.h`), staged into `StochasticShaders/`. It reads the host's
lights, surface and visibility through three HLSL interfaces that BasicRenderer implements in `shaders/host/stochastic/stochastic_*.hlsli`;
BasicRenderer's C++ side is `src/Integrations/Stochastic/`. `Plugins/Terrain/` (the ORG-TerrainRVT submodule) is the layered
terrain material and its runtime virtual texture (`ORGTerrain::Terrain`, `org::terrain::MakeExtension` in `ORGTerrainRVT/Terrain.h`), staged
into `TerrainShaders/`. BasicRenderer keeps the material rows (`src/Terrain/Residency/TerrainManager`), implements
`shaders/host/terrain/terrain_textures.hlsli` over its texture streaming, adapts samples in `shaders/Include/materials/terrainMaterial.hlsli`,
and its C++ side is `src/Integrations/Terrain/`. `Plugins/Materials/` (the ORG-Materials submodule, split out with its history on 2026-12-20) is the materials module
([plan](docs/material/Materials_Module_Plan.md)): `ORGMaterials::Core` (no OpenRenderGraph: SlabCore in `Plugins/Materials/SlabCore/`,
the program runtime, GPU rows, source store and archive) and `ORGMaterials::Org` (the module object, surface contract, closure-lighting
declarations and the classification/evaluation passes); headers `<ORGMaterials/...>`, namespace `org::materials`; `detail/` headers are the module's own), and
the closure, surface and material-input HLSL, staged into `MaterialsShaders/`; BR implements its host interfaces in
`shaders/host/materials/`.
Each has a boundary audit (`DepthPyramidModuleBoundaryAudit`, `StochasticModuleBoundaryAudit`, `TerrainModuleBoundaryAudit`,
`MaterialsModuleOwnBoundaryAudit`; `MaterialsCoreBoundaryAudit` keeps OpenRenderGraph out of `ORGMaterials::Core`; BR's side of the materials boundary is the strict `MaterialsModuleBoundaryAudit`). A module owns its shader prefix
(`kShaderPrefix`) and, when the host implements HLSL for it, its host prefix (`kHostShaderPrefix`, BR's implementations in
`shaders/host/<module>/`), and registers its root from its options' `shaderDirectory`. BR still registers every linked module's
prefixes up front in `br::RegisterRendererShaderIncludePrefixes` (`src/Integrations/BrModuleShaderRoots.cpp`), which `BrModuleHost`
calls before any module registers its own: store keys cover the whole prefix table, so it must not change mid-run. `CLodCacheTool/` links the renderer library for its USD importer, but must never create a
device: it fails at exit if `d3d12.dll` or `dxgi.dll` was loaded.

Pass code lives in each owning subfeature's `RenderPasses/` directory, alongside CPU
architecture rather than in a global pass bucket. TextureFactory retains ownership
of its nested passes, whose definitions live in `Assets/Textures/RenderPasses`.
Shader paths remain under `BasicRenderer/shaders/`.

`Scripting/` is C# scenario scripting: a native host library that loads .NET in-process, a renderer backend
(`BasicRendererScriptingRenderer`) that applies scripts' scene writes from a `Renderer::AddSceneMutationHook`, and a
managed runtime that compiles loose `.cs` scenarios with Roslyn and runs them one slice per frame (the demo's
`--script`). It uses only public renderer headers. See [docs/scripting.md](docs/scripting.md); its ABI tables are
append-only.

`BasicRHI/`, `OpenRenderGraph/`, `BasicTelemetry/`, `BasicScene/`, and
`ORGModuleServices/` are first-party dependencies. Other vendored submodules are not
edited as part of renderer organization work.

Shader compilation goes through DXC (`BasicRenderer/dxcompiler.dll`, vendored in-tree) and Slang, with
tree-sitter used to parse HLSL during preprocessing — `ShaderPreprocessTests` covers that path.

## Build

Two contexts, and which one you are in changes the commands.

**As a SARP submodule** (the usual case): build from the SARP root, not here. SARP's CMake pulls
this in and its presets drive it.

```powershell
.\build.cmd 1
```

See SARP's own `AGENTS.md` for the sharp edges there — notably that a successful link auto-deploys
to a Skyrim directory and fails while the renderer is running.

**Standalone**, three stages, because `BasicRHI` and `OpenRenderGraph` are consumed as packages
first and only fall back to in-tree `add_subdirectory`:

```powershell
cmake -S BasicRHI -B out/build/rhi -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build out/build/rhi
cmake --install out/build/rhi --prefix out/install/rhi

cmake -S OpenRenderGraph -B out/build/org -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_PREFIX_PATH="out/install/rhi"
cmake --build out/build/org
cmake --install out/build/org --prefix out/install/org

cmake -S . -B out/build/renderer -G Ninja -DCMAKE_BUILD_TYPE=Debug -DBASICRENDERER_USE_PACKAGE_DEPS=ON -DBASICRENDERER_ENABLE_SUBMODULE_FALLBACK=OFF -DCMAKE_PREFIX_PATH="out/install/rhi;out/install/org"
cmake --build out/build/renderer
```

Options worth knowing: `BASICRENDERER_USE_PACKAGE_DEPS` (default `ON`),
`BASICRENDERER_ENABLE_SUBMODULE_FALLBACK` (default `ON`), `BASICRENDERER_USD_VARIANT=dbg|rel`,
`BASICRHI_ENABLE_RESHAPE` (default `OFF`), `BASICRENDERER_BUILD_BRNIFLY` (default `ON`).

To package the demo as a folder that runs by double-clicking `BasicRenderer.exe` (runtime DLLs, shaders, textures and
a warm shader cache, no models), run `scripts\deploy_demo.ps1` (`-Build` builds `BasicRendererDemo` first,
`-Destination` defaults to `D:\BasicRendererDemo`). It finds SARP's build when this is SARP's submodule, otherwise
the newest under `out\build`.

The root `CMakeLists.txt` handles repository configuration. Target definitions and
explicit renderer source lists are in `BasicRenderer/CMakeLists.txt`. Shared
first-party dependency discovery is in `cmake/RendererDependencies.cmake`.

**Import cache identity.** NIF payloads (`kPayloadCacheVersion` in `NifLoader.cpp`) and USD material manifests
(`USDMaterialCache::kManifestVersion`) store a version and their converter's fingerprint, `br::generated::kNifConverterFingerprint`
and `kUsdConverterFingerprint`: build-time hashes of the converters' sources (`cmake/SourceFingerprint.cmake`; the lists are
`_br_import_shared_files`, `_br_import_nif_files` and `_br_import_usd_files` in `BasicRenderer/CMakeLists.txt`). Bump the version
when a layout changes. A converter change needs no bump: the fingerprint changes, and that converter's caches are rebuilt. A NIF is
converted through the USD stage conversion, so those files are in the shared list. Code only a USD file reaches (`USDFileImport.cpp`,
`USDMaterialShaders.cpp`, `USDMaterialNetwork.cpp`) is in the USD list alone: keep it unreachable from a converted NIF. A file added
under `src/Assets/Import/USD` or `NIF` must join a list (configure fails otherwise); so must a converter file elsewhere. A field added to `MaterialDescription` must be written by both serializers (`WriteMaterialDescription` in
`NifLoader.cpp`, `WriteMaterial` in `USDMaterialCache.cpp`). One exception: `skyrimShader` (the Skyrim library's shader part, OP11.4a) is not written with the description; the payload
and the manifest store it in the material's Skyrim source, and `Material::CreateSkyrimShared` sets it again on load. The glTF scene cache (`SceneCache.cpp`) stores the material's
source, the library's `GltfMaterialArguments`, not a description: a field added to those is written there, with
`kSceneCacheMaterialVersion` bumped.

**Program-set archive.** `cache/shaders/MaterialsPrograms/program_set.bin` (Materials `ProgramSetArchive.h`) holds every
material program's source graph and the sets a launch seeds from. It is keyed by the compiled side
(`kHlslGeneratorVersion`, `kMaterialCompilerVersion`, the registered kinds): a bump of either rejects it, and the next
preprocess regenerates its programs from their graphs while the content caches above stay warm. Program files are named by a
hash of their text, not the generator version, so only programs whose text changed compile again. Bump
`kProgramSetArchiveVersion` with a layout change, `kMaterialGraphSerialVersion` (and the archive version
with it) with a change to how graphs serialize or to a library definition's name.
The demo is preprocessed (`BasicRenderer.exe --preprocess`, `docs/scripting.md`); run it after a build or a shader edit.

**Provider libraries.** A module's provider library (`terrain_providers.mtlx`, `example_providers.mtlx`) has a checked-in
serialized form beside it, `<library>.mtlx.bin`, which `ORGMaterials::Core` reads in builds without MaterialX (Materials
`ProviderLibrary.h`, "Reading"). After editing a library, rerun `MaterialsProviderLibraries <library.mtlx>`;
`MaterialsProviderLibrariesCheck` fails until then.

## Test

Renderer tests and boundary audits are registered in `BasicRenderer/CMakeLists.txt`.
The current SARP RelWithDebInfo tree registers 44 tests, including first-party and
ProceduralWind tests. Query the configured tree rather than relying on test numbers:

```powershell
ctest -N -C RelWithDebInfo --test-dir build\vs2026-renderer-host
ctest -C RelWithDebInfo --test-dir build\vs2026-renderer-host --output-on-failure
```

The build compiles 207 public-header smoke units (one per header under `include/BasicRenderer`, in
`BasicRenderer/tests/PublicHeaders`, listed in `BasicRendererPublicHeaderSmoke`) without the renderer PCH. The
include audit is `python scripts/Audit-RendererBoundaries.py`; its fixtures are
`python scripts/TestRendererBoundaries.py`. Explicit source-list and header-smoke
coverage is checked by `python scripts/Audit-RendererBuildInputs.py`. Independent installed first-party
package consumption is checked by `scripts/Test-InstalledPackages.ps1`.

Those audits run as `RendererBoundaryAudit`, `RendererBoundaryAuditTests` and `RendererBuildInputAudit`.
A new public header needs a smoke unit; a new renderer `.cpp` needs an explicit entry in
`BasicRenderer/CMakeLists.txt`, `CLodCore/CMakeLists.txt`, `CLodCacheTool/CMakeLists.txt` or a
`CMakeLists.txt` under `BasicRenderer/src`; and both must be tracked by git. The boundary audit's reviewed
exceptions are in [docs/renderer-boundary-policy.json](docs/renderer-boundary-policy.json), each with its
reason: two renderer/ORG lifecycle includes, the demo (`src/BasicRenderer.cpp`) reaching the private plugin
integrations, shader store, device and settings singletons, and `CLodCacheTool` reusing the private glTF loader.
Each needs a public API before it can go. Regenerate
[docs/renderer-header-inventory.json](docs/renderer-header-inventory.json) with
`python scripts/Audit-RendererBoundaries.py --write-inventory docs/renderer-header-inventory.json`.

`CLodCacheFormatTests` and `CLodEvalTests` are the tests that run the CLod generator, cache and page
decoding. To measure a generator change, use `CLodEval`: see
[docs/clod-evaluation.md](docs/clod-evaluation.md).

CPU tests do not draw frames. For changes that could affect execution or lifetimes,
use SARP's documented exit-on-stability harness and inspect its reports. Structural
moves require a build and boundary checks. Visual validation remains with the owner.

## Code style

There is no `.clang-format` or `.editorconfig`. Indentation is predominantly four spaces (about 80%
of `src/` files), with a tab-indented minority. **Match the file you are editing** rather than
imposing a style, and do not reformat surrounding code as a side effect of a change — an unrelated
whitespace diff across one of the large files is very hard to review.

## Documentation state

Be aware of what does and does not exist before you go looking:

- [README.md](README.md) — feature list, dependency model, standalone build. Accurate.
- [TESTING.md](TESTING.md) — sampling harness, named-pipe experiment control, the CLOD
  virtual-shadow CPU benchmark and its request tracing. Detailed and accurate.
- `docs/` — references for systems as they exist now (listed below).
- `docs/*-optimization-experiments.md` — **performance-experiment writeups** (culling, deferred shading, software
  raster). These are lab notebooks tied to specific experiments, not architecture references. Older rounds (CLOD
  compute vs work-graph, VSM rerender, small-pass and material-evaluation) were removed in 3fd36b6d and live in git
  history. `docs/performance/` holds the pass optimization workflow.
- `docs/architecture/` — the SysML model and a subsystem overview.

[docs/performance/pass-optimization-workflow.md](docs/performance/pass-optimization-workflow.md) is the workflow for making a GPU pass faster:
moving-camera A/B timing with hot-swapped shaders, NVPerf limiters and register arithmetic, Nsight per-line register
exports (`scripts/nsight_shader_lines.py`), validation, and the patterns that have and haven't paid.

[docs/texture-streaming.md](docs/texture-streaming.md) is the reference for material texture streaming: per-material
feedback, the residency policy and its VRAM budget.

[docs/scripting.md](docs/scripting.md) is the reference for C# scenarios: running them, the threading rule, the
result document, and the ABI rules for adding API.

[docs/lighting.md](docs/lighting.md) is the reference for analytic lights: the light model, the single direct-light
loop and its visibility options, and the shadowing modes a new technique slots in beside.

[docs/stochastic_lighting.md](docs/stochastic_lighting.md) is the reference for stochastic (MegaLights-style) direct
lighting.

[docs/hair.md](docs/hair.md) is the reference for the strand-hair proof of concept in `Plugins/Hair/`. Its sections: "Architecture and pipeline" (importers, the builder,
the runtime module `HairModule` (BasicRenderer's binding: `BasicRenderer/src/Integrations/Hair/`) registered by the demo, attachment modes, GPU buffers, the pass list and its ordering rationale, guide-row lending),
"Data model and the `.groom` file" (schema 6, LOD invariants), "Commands and settings reference" (every `hair.*` command, statistics, debug views),
"Rendering" (selection, the strand pool, the compute rasterizers, the surface path's resolve, "The layered path" with its density volume, "Shadow casting" into the sun's
virtual shadow map, the Marschner-style shading model, costs and known limits), and "Simulation" (the default Kirchhoff `rod` solver with its contact, friction, rest-state inverse
and physical material; the `current` and `cosserat` solvers; simulation LOD and view following; then the collective grid, variation, ties and bundles, "Mesh collision (S8a)",
guided interpolation, crowd tiers and sleep, and the media: "Physical drag and media (M0)", shielding, local airflow, porous coupling). "Tools and validation" has
`HairGroomCheck` (CPU validation and auto-tuning of a groom's guides), the guide view, the trace replay and the C# scenarios; "Testing methodology and traps" has the stress suite,
its metrics and the pull-off gate, timing rules and the traps that invalidated runs; "Rejected approaches", "Open issues" and "Current experiments" (exposed curl loads and static
support; S10a's guarded substep `hair.sim {rod_guarded}` (the default since S10b), drag exposure and pull-off gate results; S10b's opt-in guide contacts `hair.sim {guide_contacts}`) close it. The default render path draws hair as an opaque surface with probabilistic coverage; `hair.render {path: "layered"}` selects three-layer shading and compositing.
Simulation is opt-in (`hair.sim {enabled}`). The development record is in git history (`git show 234ca86b:docs/hair.md`).

[docs/clod-simplification-validation.md](docs/clod-simplification-validation.md) covers the opt-in validation of CLod
simplification results against the original surface: checks, retry policy, settings and Bistro measurements. It also covers
the later opt-in stages: replacement vertices, optimal placement, controlled topology changes (seam relaxation), and error channels with appearance-aware LOD selection
(`CLodSelectionError`, the runtime settings `clodLodGeometricChannel` and `clodLodAppearanceWeight`).
[docs/clod-appearance-stage6.md](docs/clod-appearance-stage6.md) is stage 6's design (independent appearance: remap and baked
atlases, filtered normals) and its increments: the texture term of the appearance channel, CLodEval's `quality.texture`, its colour
weighting, opt-in UV remap blocks in triangle pages (a material-evaluation lookup, `clodUvRemap.hlsli`), the builder defaults (the
recommended build) and the single CLod cache format (schema 85).

[docs/renderer-architecture.md](docs/renderer-architecture.md) covers renderer boundaries: ownership contracts,
cross-subsystem dependencies and placement rules. [docs/unified-binding-ownership.md](docs/unified-binding-ownership.md)
covers descriptor binding ownership across ORG publications.
