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
| `VirtualGeometry/` | Geometry storage, streaming, culling, rasterization, Reyes, voxels, and feature graph integration. |
| `Scene/`, `Animation/`, `Terrain/` | Ingestion, object/view state, skeletons and pose, and terrain residency. |
| `Assets/` | Format adapters, geometry representations/processing, textures, and caches. |
| `Pipeline/`, `Materials/` | Recipes, shader compilation, pipeline state, material evaluation, and texture streaming. |
| `Lighting/`, `VirtualShadows/`, `Transparency/`, `PostProcessing/` | Feature-owned CPU state, integration, and passes. |
| `Diagnostics/` | Telemetry, debug rendering, and menu implementation. |

Beside `BasicRenderer/`, `CLodCore/` builds the generator and cache format from these sources into
libraries the renderer and tools share, so a tool can link them without the renderer. `CLodEval/` is an
executable built on those. `CLodCacheTool/` links the renderer library for its USD importer, but must never create a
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

## Test

Renderer tests and boundary audits are registered in `BasicRenderer/CMakeLists.txt`.
The current SARP RelWithDebInfo tree registers 44 tests, including first-party and
ProceduralWind tests. Query the configured tree rather than relying on test numbers:

```powershell
ctest -N -C RelWithDebInfo --test-dir build\vs2026-renderer-host
ctest -C RelWithDebInfo --test-dir build\vs2026-renderer-host --output-on-failure
```

The build compiles 149 public-header smoke units without the renderer PCH. The
include audit is `python scripts/Audit-RendererBoundaries.py`; its fixtures are
`python scripts/TestRendererBoundaries.py`. Explicit source-list and header-smoke
coverage is checked by `python scripts/Audit-RendererBuildInputs.py`. Independent installed first-party
package consumption is checked by `scripts/Test-InstalledPackages.ps1`.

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
- `docs/performance/` — **performance-experiment writeups and measurements** (CLOD compute vs work-graph,
  VSM rerender, deferred-shading, small-pass and material-evaluation rounds, stochastic lighting, lighting and
  texture streaming measurements). These are lab notebooks tied to specific experiments, not architecture
  references.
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

[docs/hair.md](docs/hair.md) is the reference for the strand-hair proof of concept in `Plugins/Hair/`: the importers
(procedural, `.hair`, Alembic grooms), the builder and its data model, the `.groom` file, the LOD invariants and the
tests that prove them, and the runtime plugin (`HairPlugin`, registered by the demo): its commands, attachment modes,
GPU buffers and passes (LOD selection, strand evaluation, the compute rasterizer into the hair visibility
target, the resolve of that target into the canonical surface, depth and motion vectors, and a debug overlay). On that
path, the default, hair is lit as an opaque surface with a placeholder material, and a strand thinner than a pixel is
written with the probability of its coverage (`hair.lod` `coverage`; "Partial coverage measurements" has what that buys
and costs). `hair.render {path: "layered"}` selects the other path: three depth-ordered layers and the summed coverage a
pixel, every drawn strand vertex lit by hair's own light loop with a hair shading model (the R, TT and TRT lobes of the
real-time Marschner model with Chiang's parameters, in `HairBsdfShared.h`, one text for the shader and the CPU tests;
"The hair shading model", "Hair shading measurements"), and a composite over the lit frame that gives the upscaler
hair's depth, motion and a reactive mask ("The layered path", "Layered path measurements"; the mask goes through
`Extensions/UpscalerReactiveMask.h`). On that path hair shadows itself and takes light scattered between fibres through a density volume per groom, rebuilt every frame and marched from every lit vertex (`hair.volume`; dual scattering in `HairScatterShared.h`; "The density volume", "Multiple scattering", "Self-shadowing measurements"). On that path hair also casts the sun's shadow: `HairExtension` is a caster provider of the virtual shadow map (`hair.shadows`; a shadow view that keeps the clusters over shadow pages drawn this frame, a second, smaller strand pool, and a compute rasterizer that writes depth with coverage dithered; "Shadow casting", "Cast shadow measurements"). Spot and point lights get no shadow from hair, and on the surface path hair casts none. The layered path has two rasterizers: the direct one, a thread per segment, every strand drawn, and the culled one (`hairRasterCulled.hlsl`; `hair.render` `raster`, `auto` by default, which takes it where strands are about a pixel wide), which keeps a hidden depth per pixel that hair itself lowers, cuts segments into 8-pixel chunks, draws first what the frame before saw and then tests the rest against the frame's own hidden depths, and keeps a quarter of a hidden cluster's strands in the pool ("The culled rasterizer", "Hidden clusters", "Rasterizer cost measurements": 12.1 ms to 3.6 ms with a groom of wide strands filling the view, 1.9 ms when the camera is not jittered, which is how the profiler measures unless told otherwise, and no gain for hair of real width). It also covers
the opt-in simulation (`hair.sim`): guides simulated on the GPU with a fixed timestep, sphere and capsule colliders, and
render strands interpolated from their guides. Simulation follows the view: a groom the main camera
does not show is not simulated ("View-following measurements"). Per-instance memory follows it too: no buffer holds root
frames (each pass works out the ones it needs), and guide state is lent to the instances that are simulated or keep a
shape, out of a fixed buffer, with a rigid fallback when it runs out ("Guide rows", "On-demand memory measurements").
Its "POC measurements" section has the
many-groom scenario's numbers: cost against distance and groom count, memory, continuity and curls under reduction. Its "Stress baseline"
section has the simulation's stress cases (`hair_stress.cs`: shake, wind, drop, turn on three grooms), the metrics, the
baseline of the current solver and the runner that reruns them per solver. The default solver is `rod` (a
Kirchhoff rod with a quaternion material frame per segment, bend, stretch and twist in one banded solve with unilateral
contact and Coulomb friction inside it, its own sag-free rest state, a physical material per groom in SI units kept in
the `.groom` file, and render strands that turn with the guides' frames; "The rod solver", "Rod solver measurements",
"Rod corrections (S1)"); `hair.sim {solver: "cosserat"}` selects step S2's Stable Cosserat Rods prototype ("The Cosserat solver"; "Cosserat prototype measurements (S2, stopped)": stable on every stress groom only at 16 substeps, 1.5 to 5 times the rod's cost); `hair.sim {solver: "current"}` selects the old one as the cheap tier ("Solver comparison (B4)"
compares them with stage 2's `sagfree` solver, deleted in step S1). "Physics reference (S0)" maps a physical fibre (SI) to the solvers' compliances and
has the rod's finite-difference derivative checks, a single-strand physics suite of both solvers against beam theory
(CPU in `HairCoreTests`, GPU in `hair_physics.cs`), the per-substep simulation trace (`hair.trace`) and what it showed
about the guides that keep moving after violent motion, the physically plausible test grooms and body colliders of
`hair_stress.cs`, and its strain and penetration metrics. "Rod corrections (S1)" has the rod's unilateral contact,
Coulomb friction, twist to torque equilibrium and physical material (`GroomPhysicalMaterial`, `.groom` schema 4), their
CPU tests (`HairRodContactTests.cpp`), what they did to the guides that kept moving, how far the shape pull can be
lowered, and their cost. "Body contact (S3)" has colliders that follow a second entity (`hair.colliders {body_entity}`:
a body the head turns on), grooms laid over a body (procedural `obstacles`), collider travel in the substep count and
what it guarantees against a collider passing through hair (`hair.sim {count_tunnels}`), static friction inside the
rod's solve (`rod_stick`, off by default, and why), and the drape-over-a-shoulder tests on the CPU and the GPU. "Pull-off dynamics and support options (S4a)" has the rod with the shape pull off on grooms that lie on the head and body (Cem Yuksel's `wStraight` fitted to a head among them), what keeps such hair moving (a two-substep contact and twist cycle, hops of held points, coarse guides fed by the sag-free prestress), and what bonding, contact and friction, local stiffening (`hair.load {rod_stiffen}`), a twist bonding exponent and a lower exit angle each buy and cost. "Rest-state inverse and pull-off gate (S4b)" has the exact (conservative) bend rows (`hair.sim {rod_exact_bend}`), the regularized rest-state inverse with collider reactions and its stiffening to the bounds and stability check (`hair.load {rod_inverse}`, `HairRodInverse.cpp`; the CPU substep now lives in `include/Hair/HairRodCpu.h`), and the gate S4 measurements with the pull off. "Lingering fixes (S4c)" has contact admission (`hair.sim {rod_admit}`) and the fold-aware bend energy (`hair.sim {rod_fold}`), both off by default, the trace's meta rows and the replay that needs no groom, and the pull-off gate's criteria (settling, energy, supported end states, slip, release drift, sharp-turn release). "Curly stretch and root motion (S4d)" has the substep-peak strain metric, the bounded stretch correction (`hair.sim {rod_stretch_bound}`), selective refinement (`rod_refine_substeps`), the rigid pose interpolated within a frame for pins, colliders and friction (`rod_pose_path`), a smoothed body path test (`rod_smooth_path`), all off by default, and the Yuksel models' refit head. "Friction through the solve (S4e)" has running two demo instances at once (the slotted runner), the new defaults (arc bend rows, contact admission, the pose path and the bounded stretch always; the inverse stiffened to its bounds as every groom's rest state; the Gauss-Newton rows, `rod_exact_bend`, the smoothed path and selective refinement deleted), and friction carried through the rod's solve and stretch passes (`hair.sim {rod_friction_solve}`, off by default). "Groom validation and dense-groom preprocessing (S4f)" has the CPU groom validation tool (`Plugins/Hair/tools/HairGroomCheck.cpp`: every guide built as the runtime builds it and run on the CPU at rest and under a shake, with per-guide geometry, rest-state, burst causes, interpolation error and a calibrated cost estimate, and auto-tuning of the builder settings), the guide view (`hair.debug {view: "guides"}`), the guides' own geometry and binding by shape (`hair.load` `guide_segments_per_turn`, `guide_bind_shape`; `.groom` schema 5), the bend compliance from the material length a segment stands for, the non-finite guard, and why `wcurly` burst at start. "Collective grid (S5)" has the per-groom grid the guides exchange velocity through (`hair.sim {grid, grid_pic, grid_pressure}`, on by default with PIC 0.3: `HairGridShared.h`, `hairGrid.hlsl`, pass `Hair::Grid` before `Hair::Simulate`), its data layout for stage 4, its controls (a guide alone, a group moving as one, guide count and LOD), damping and cost, and step S5's builder defaults (guides resampled, bound by shape). "Variation (S6)" has seeded, spatially correlated variation of the guides' radius, modulus and friction and of the strands' curl, made at build before the rest state (`hair.load {variation}`, off by default; `GroomVariation.h`, the guide rows' `stiffness`, `friction` and `mass`), its controls, the spread of settled states under repeated motion (`hair_stress.cs` `HAIR_STRESS_REPEAT`), a pull-off volume measure and why the compression-only pressure had nothing to act on. "Ties, bundles and braids (S7)" has the rig (ties, pins, bundles in `GroomSource`, the JSON sidecar `<file>.rig.json` read by `GroomRig.h`, `hair.load {rig}`, `.groom` schema 6), the ponytail and braid generators (`hair.load {procedural: {style: "ponytail" | "braid"}}`), how the builder ties guides (knots at ties and pins, binding within a tie or bundle, a bundle's guide its centre rod, the rest state past the pins), the formulation chosen on the CPU (pins and ties on the transform as kinematic points in the banded solve; free ties as a per-substep Jacobi projection among the members of one wave; sliding as one-dimensional Coulomb friction on the clamp's reaction), `hair.tie {release}`, the CPU tests (`HairTieTests.cpp`), `hair_ties.cs`, captures and cost. "Mesh collision (S8a)" has mesh colliders: a decimated, skinned collision proxy a model keeps when asked before its import (the one core extension point, `Extensions/MeshCollisionProxy.h`, documented in `docs/renderer-architecture.md`), its signed distance field built on the GPU in the entity's mesh space (splat, jump flood, the winding number for the sign), the field as one more collider in the rod's contact code, grooms fitted to a scalp mesh at load with per-root skin binding (`hair.load scalp`), the test bust (`make_assets.py`), and the measurements against capsules and the sphere. "Render strands by guided interpolation (S8b)" has physically guided interpolation of near render strands (`hair.sim {pgi}`, off by default; `HairInterpShared.h`): a sweep from the root turning each segment by its guides' joint turns, a 5% drift toward frame skinning and a collider penalty solved as a turn of the segment, with its penetration, shape, stillness and cost against frame skinning, and the ear-trap experiment. "Crowd tiers and memory (S9)" has the crowd tiers (near, mid, far by coverage with hysteresis: the far tier without a grid, guided interpolation faded in the near tier; `hair.sim {tiers}`), the scratch lent per frame and the smaller guide-row pool (pooled 974 to 666 MB), per-guide sleep in the simulate and guide-level passes (`hair.sim {sleep_speed}`), the faster guided interpolation (`pgi_fast`), why the far tier is not the current solver, `hair_tiers.cs`, and the crowd's cost against the 2.5 ms target. "Physical drag and media (M0)" has the physical drag on each fibre (Lamb's and White's cylinder drag, integrated exactly, buoyancy; `HairDragShared.h`; `hair.medium` with air and water presets; the default drag is still the rate per groom, and why), hair reading the ProceduralWind plugin's wind through the renderer's shared view of it (`Extensions/DynamicWindField.h`, `dynamicWindShared.hlsli`) without linking it, and guided interpolation on by default where an instance has a mesh collider. "Volumetric wind and shielding (M1)" has, with the physical drag, the air through the collective grid's fibres and the body (each cell's transmittance from a one-dimensional momentum balance of the air through the fibres, `sigma = L (d/2) C_D`, pass `Hair::Grid`'s `HairGridAirCS`, `Hair.GridAir`), the air inside the groom moving with the hair, the far tier's scalar transmittance, the drag in the rod solve's mass (`hair.medium {shielding, shield_scale, drag_in_solve}`), the momentum balance measured, M0's table rerun, water against the substep, cost, and why the rate is still the default. "Local airflow (M2)" has, with the physical drag and `hair.medium {airflow: true}`, a persistent incompressible air field for near-tier characters in the collective grid's fluid channels (now 14, held from frame to frame: `HairGridShared.h`, `HairAirShared.h`, `hairAir.hlsl` inside `Hair::Grid`): a staggered grid holding the disturbance of the free air, semi-Lagrangian advection, red-black Gauss-Seidel projection, moving bodies, vorticity confinement, the implicit momentum-conserving exchange with the hair that the guides read instead of M1's transmittance, the fade at tier changes, sleep, the field's divergence, energy and wake, its drawing (`HAIR_STRESS_AIR_DUMP`, `air_slice.py`), cost by resolution and rate, and why the rate is still the default. "Anisotropic porous coupling (M3)" has, with the field, the orientation tensor splatted into the grid with each guide row's fibre alignment (`GuideFibreAlignments`) and its LOD invariance, the resistance tensor `k_perp (I - Q) + k_par Q` from the fibre array's drag (Stylianopoulos et al. 2008 with Drummond and Tahir's square-array coefficients; `HairDragArrayAcross`/`Along`) solved implicitly as a 3x3 per face of the staggered grid at the relative velocity after the exchange (`HairAirExchangeTensor`), the same law on the guides that read the field, the sponge on inflow that stops a flow through the grid (`hair.medium {air_porous, air_sponge}`), the momentum balance measured over the substeps (`air_taken_steps`), M2's failures traced (the floating guides were that through-flow; the curly gust strain is load on exposed curls), and why the rate is still the default.

[docs/clod-simplification-validation.md](docs/clod-simplification-validation.md) covers the opt-in validation of CLod
simplification results against the original surface: checks, retry policy, settings and Bistro measurements. It also covers
the later opt-in stages: replacement vertices, optimal placement, controlled topology changes (seam relaxation), and error channels with appearance-aware LOD selection
(`CLodSelectionError`, the runtime settings `clodLodGeometricChannel` and `clodLodAppearanceWeight`).
[docs/clod-appearance-stage6.md](docs/clod-appearance-stage6.md) is stage 6's design (independent appearance: remap and baked
atlases, filtered normals) and its increments: the texture term of the appearance channel, CLodEval's `quality.texture`, its colour
weighting, opt-in UV remap blocks in triangle pages (a material-evaluation lookup, `clodUvRemap.hlsli`), the builder defaults (the
recommended build) and the single CLod cache format (schema 84).

[docs/renderer-architecture.md](docs/renderer-architecture.md) covers renderer boundaries: ownership contracts,
cross-subsystem dependencies and placement rules. [docs/unified-binding-ownership.md](docs/unified-binding-ownership.md)
covers descriptor binding ownership across ORG publications.
