# Program bins (OP4 stage 3)

Compiled material programs run in BasicRenderer. A program from SlabCore's `MaterialCompiler` (OP2) is generated as HLSL
(OP3, [Materials_Codegen.md](Materials_Codegen.md)), written under `MaterialsPrograms/`, and evaluated in its own
visibility-buffer bin. Its pixels store layout 7 records ([Materials_Renderer_Storage.md](Materials_Renderer_Storage.md)),
allocated per bin by a prefix sum, in a pool sized by the content. Lighting holds up to 4 closures.

Status and results are in [Materials_Overhaul_Plan.md](Materials_Overhaul_Plan.md) §17, row "OP4 stage 3".

## 1. Program bins

A program bin is a compile-flag slot of the MaterialManager's registry under a synthetic key:
`kMaterialProgramBinFlag` (bit 63) with the program's index in the program table in the low bits
(`src/Integrations/Materials/Programs/BrMaterialPrograms.h`). The slot is published with the other slots
(`PublishedMaterialState`). The module's classification therefore sizes, scans and lists program bins like any other bin.

- **Defines.** The Evaluate pass builds a program bin with the base defines plus
  `materials::evaluation::ProgramBinDefines` (`MATERIALS_EVALUATE_PROGRAM`, `MATERIAL_PROGRAM_FILE`, `MATERIAL_PROGRAM`,
  `MATERIALS_KERNEL_FIT`). `BrMaterialEvaluationProgramDefines` picks them by key.
- **Terrain.** Program keys are never terrain keys (`IsTerrainMaterialFlags` is false with bit 63 set). The terrain region
  evaluation consumes them like other keys. Before this fix, program bins were skipped whenever terrain region evaluation
  was on.
- **Classification.** A pixel reaches a program bin only through a binding. `Materials::Programs::Bindings` holds one
  `(instance row + 1, bin)` per material table row (0 = not bound). `materials_classify.hlsli` reads it for rows below
  `UintRootConstant18`, the bound row count. Unbound rows classify as before.
- **Evaluation.** `materialProgramEvaluation.hlsli` (module) evaluates the program and runs the kernel's fit, compose and
  encode. BasicRenderer's host is `shaders/host/materials/materials_program_host.hlsli` (the sample: CLod's visibility fetch
  with world derivatives) and `materials_program_pixel.hlsli` (the binding, the instance row, the identity).
- **Going live.** A binding goes live only once its program's pipeline is built and its bin is published. Until then the
  material renders through its own variant's bin. This is the overhaul's proxy rule.

### The program table and its host file

`BrMaterialProgramTable` owns the bindings, the instance rows, the constant pool and the binding spans
(`Materials::Programs::Rows`, `Constants`, `Spans`). It also owns the bins' record words (`BinRecordWords`) and record
bases (`RecordBases`), the record pool and its cursor.

Generated files go to `<shader source root>/generated/MaterialsPrograms/`. `BrModuleShaderRoots.cpp` registers that folder
as the `MaterialsPrograms/` include prefix at startup, empty or not, so the prefix table is fixed.

Textures: a fixture document names placeholder files. A span whose descriptor has `MATERIALS_PROGRAM_PROCEDURAL_TEXTURE`
set samples the codegen tests' procedural texel by file id, so in-app fixtures match the CPU reference. Other spans are
bindless SRVs.

Glints (`MATERIALS_HOST_GLINT_WORDS`): the glint lattice lies in UV set 0 in D3D texture space, with its screen gradients.
That is the fixed path's default. A glint description whose base colour uses another UV set, or that has a UV transform,
keeps the fixed path (gap `glint_footprint`).

Time and frame: `time` is `PerFrameBuffer.materialTimeSeconds` (seconds since start, wrapped at 16384 s, holdable with
`material.time`); `frame` is `frameIndex`. Per-frame records (`material.*`): the program table keeps values per material row
and uploads a record per instance row (`Materials::Programs::DynamicOffsets`, `Materials::Programs::Dynamic`; a presence
mask, then the data). A slot no value sets reads the program's default. The demo sets values with `material.dynamic`
(Materials_Cutover.md stage 3d). Per-instance records (`instance.*`): the program table keeps values per object (stable scene
id) and packs a record per object and program into the same pool. The host finds it through
`Materials::Programs::InstanceRecords`, a hash table keyed by (stable scene id, program). The demo sets values with
`material.instance` (stage 3d2).

Warm start: a preprocess compiles content programs from the content's descriptions
(`br::assets::PrecompileContentMaterialPrograms`, stage 3d3), so a launch binds them without compiling.

Not provided yet: field surfaces. Reyes (CLod's tessellated evaluation) is not overridden by bindings.

### Loading a fixture in-app

The demo's `material.program` command (`src/BasicRenderer.cpp`) takes `material`, `file`, `name`, `expect` and
`expect_grid`. It loads a MaterialX document, compiles the named material with the baked tables, generates its HLSL and
calls `Renderer::BindMaterialProgram`. With `expect`, it also writes the CPU reference: the stored surface (header, base
colour, roughness, F0) over a grid of texture coordinates, through the same fit, plan and encoder.

MaterialX is linked into the demo executable only (`BASICRENDERER_WITH_MATERIALX`; `BASICRENDERER_DEMO_HAS_MTLX`). The
renderer library does not link it, following OD14: MaterialX is an import-side dependency. The public binding type is
`include/BasicRenderer/Assets/MaterialProgramBinding.h`.

## 2. BRSL pruner fix

The shader slot pruner (ORGModuleServices `ShaderSlots`) keyed calls by their full text. A namespace-qualified call such as
`mp_x::EvaluateSurface` did not match its definition, so the generated program's functions were pruned. The fix strips
the qualification (`UnqualifiedCallName`) at all three call sites. `ShaderPreprocessTests` has a test for it.

`kSlotScanVersion` went from 2 to 3. This invalidates every cached scan in the shader store, so the first run after the
update recompiles all shaders. The store also remembers failed builds by their sources; the version bump clears those.

## 3. Record allocation

A program pixel's record is allocated by a per-bin prefix sum, not per wave:

- **Words per bin.** A bin of `n` pixels takes `ceil(n / 32)` blocks of 32 records of `BinRecordWords[bin]` words. That is
  the program's high-preset record (`fits[0].recordBytes / 4`). Records come in blocks of 32: record `i` starts at
  `base + (i & ~31) * R + (i & 31)`, and word `k` is 32 words further per `k` (layout 7).
- **Scan.** `BlockScanCS` and `BlockOffsetsCS` scan the pixel counts and then the record words, in the same dispatches.
  The second level moves the record cursor once: word 0 by the total, word 1 = the start.
- **Pixel.** A program pixel's base is `cursor[1] + RecordBases[bin]`. Its record index is its position in the bin's list.
  If the bin does not fit in the pool, the pixel stores its simple projection.
- **Other writers.** Pixels that allocate per wave (the transitional writer for non-program complex pixels) take the
  words after the bins'.

## 4. Record pool

The pool was screen-sized: 24 words per pixel, 172 MB at 1711x1048, even when nothing used it (SaveLab). It is now sized by
the content:

- It is persistent. It starts at `kRecordPoolInitialWords` (16384 words, 64 KiB; `SurfaceContract.h`).
- After the graph, every 8 commits, the table reads back the cursor (`RequestReadbackCaptureAfterGraph`). Word 0 is the
  words the frame asked for, fitted or not.
- When the demand exceeds the capacity, the pool grows to `RecordPoolWordsFor(demand)`, half again the demand.
- Until it grows, pixels that do not fit store their simple projection. With a 60 Hz commit rate the first frames of a new
  complex scene look simple for about 8 frames.
- Simple pixels never touch the pool. A simple-only scene keeps 64 KiB.

Fix found on the way: the readback service sized buffers through `org::Buffer` only. `DynamicStructuredBuffer` is an
`org::BufferBase`, so its captures were dropped silently. `ReadbackCaptureService.cpp` now takes any `BufferBase`.

Open: the pool is grow-only. A large complex scene keeps its memory after it leaves (the stress scene grows it to 305 MB
at 2560x1600, still below the old 393 MB). A shrink after a run of small demands would return it.

## 5. Four closures

Layout 7 stores up to 4 closures. Stage 2 lit 3. Compiled programs make 4-closure pixels (for example
`over_budget.mtlx` after its fit). A 4-closure surface costs registers in every pass that holds one, so only 4-closure
pixels pay for it:

| Pass | 4-closure pixels | Others |
|---|---|---|
| Deferred | Class 5 (`DEFERRED_FORM_CLASS 5`, variant 6): its own pixel list at `2 * GeneralPixelListBase`, arguments 14-17 | Classes as in stage 2 |
| Specular IBL | Draw class 5, only while a live program has 4 closures (`BrMaterialProgramsHaveFourClosures`, root constant `MiscSpecularIblFourClosureDraw`) | Classes 2 and 4 |
| Stochastic selection | Wide class 3 (`StochasticLighting::Options::wideSurfaceClass`), dispatched only while such a program is live (`STOCHASTIC_FLAG_WIDE_SURFACES`) | Classes 1 and 2 |
| Stochastic guide | The complex class, by the simple projection | Classes 1 and 2 |

Why the guide keeps 3 and selection does not: selection's surface is the estimate's (`f V / p`), so a projection there
changes the result. The guide only guides. Shading divides by the guide and the denoiser multiplies it back, so the guide's
surface changes only the noise. Measured: with the projection in selection, the 4-closure sphere was 5% brighter in
stochastic than in deferred. With the wide class, they match within 0.02%.

Why not raise the complex classes to 4: on the stress scene (full-screen complex pixels) that doubled the guide
(6.85 → 13.78 ms), made selection 1.6x slower (3.11 → 4.95 ms) and specular IBL 1.7x slower (6.11 → 10.12 ms).

The slab tile classification's tiles mode has no 4-closure class. There, 4-closure pixels are lit by their simple
projection. Pixel modes (the default) are exact.

## 6. Validation

`Scripting/Scenarios/Materials/ProgramBins.cs` binds four fixtures to four spheres:

| Sphere | Document | Closures after the fit |
|---|---|---|
| `dielectric_r40` | `std_standard_surface.mtlx` | 3 |
| `metal_r40` | `layer_over_mix.mtlx` | 3 |
| `clay_sphere` | `over_budget.mtlx` | 4 |
| `dielectric_r60` | `std_open_pbr_surface.mtlx` | 3, one extra basis (the coat's geometric normal) |

`mix3_kinds.mtlx` was not used: it needs a registered kind and has no surface output.

The scenario writes each binding's CPU reference (`<sphere>.expect.csv`), then captures the surface and lit targets in
deferred and stochastic. Environment variables are listed in the script. `scripts/program_bins_check.py` checks a capture:

- per sphere (connected complex region), the nearest CPU sample's distance in base colour, roughness and F0 (p99 within
  0.03);
- the stored header against that sample's (version, closures, covers, kinds);
- no two complex pixels share a record offset;
- no NaN, Inf or negative lit values, and the deferred and stochastic mean luminance per sphere.

Results (2560x1600, 721k program pixels, 173k of them 4-closure):

| Check | Result |
|---|---|
| Guide distance | p50 0.0039, p99 0.0039-0.0118, max 0.0157 (one 8-bit step) |
| Header equal | 100% of pixels, all four spheres |
| Record offsets | 721,326 unique |
| Lit stochastic / deferred | 0.9998-0.9999, except `dielectric_r60` 1.049 |

`dielectric_r60` is the only sphere with a normal map. Its perturbed normals receive sun light past the geometric
terminator, where VSM (deferred) and the stochastic estimator's shadow rays disagree. With shadows off
(`PROGRAM_BINS_SHADOWS=0`) all four spheres match to 1.0000. It is a shadowing difference, not a material one.

## 7. Performance

Statistical profiler, GPU ms, 2560x1600, `StorageBench.cs` (stage 2b's bench). Simple pixels (fixtures) are at or below
stage 2b. Complex pixels (stress) are too.

| Pass | Fixtures 2b | Fixtures 3 | Stress 2b | Stress 3 |
|---|---|---|---|---|
| Evaluation | 0.673 | 0.673 | 3.944 | 3.817 |
| Deferred (VSM) | 3.866 | 3.793 | 8.963 | 8.839 |
| Deferred (stochastic) | 0.357 | 0.360 | 7.976 | 7.798 |
| Guide | 0.802 | 0.806 | 6.604 | 6.452 |
| Select | 0.546 | 0.540 | 3.102 | 2.972 |
| Shade | 0.182 | 0.169 | | 0.160 |

Program bins, `ProgramBins.cs` with SSR on (the spheres cover 18% of the screen), against the same scene unbound (glTF
materials, simple pixels):

| Pass | Unbound | Bound |
|---|---|---|
| Evaluation | 0.62 | 1.69-1.83 |
| Deferred (VSM) | 3.26 | 5.33 |
| Deferred (stochastic) | 0.31 | 1.60 |
| Specular IBL | 0.31 | 2.32-2.39 |
| Guide | 0.78 | 1.70 |
| Select | 0.54 | 1.31 |

The stage 2b runtime could not start after the shader store change, so the stage 2b columns are stage 2b's record (same
bench, same machine), not a fresh run.

## 8. Open

- The pool is grow-only (section 4).
- Tiles mode lights 4-closure pixels by their projection (section 5).
- Per-instance records and field surfaces are not provided to programs (section 1).
- Reyes evaluation ignores bindings.
- Bindings by material name serve the demo's command. Content binds by material row since OP5 stage 2
  (`BrMaterialProgramTable::BindRow`, `MaterialManager::BindContentProgram`; Materials_Cutover.md §5). A rebind of the
  same program repacks the row in place; a different program goes live when its bin does, and the old binding serves
  until then. `UnbindRow` returns the row to its variant's bin when the material retires or stops being covered.
- A program with no instance rows retires after a grace period (600 commits, `BR_MATERIAL_PROGRAM_RETIRE_COMMITS`) and
  returns its bin; the registry reuses the slot for the next program (Materials_Cutover.md §5, stage 3a).
- A content program reserves no record words when it is `maySimple`. Literals inside a library function's body are
  static (Materials_Compiler.md decision 15), so `br_openpbr_surface`'s F90 default no longer blocks that, and the
  fixtures scene keeps the pool at 64 KiB (Materials_Cutover.md §5, stage 2b).
