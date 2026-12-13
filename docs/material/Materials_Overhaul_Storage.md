# Materials overhaul: storage spike, baseline and performance fixtures

OP0 items 3 and 15 of [Materials_Overhaul_Plan.md](Materials_Overhaul_Plan.md), and the OP0 baseline. Measured
2026-12-09 on the development machine (one GPU, nothing else running). All times are GPU milliseconds from the
statistical profiler (mean of 25 to 40 accepted samples, 2% relative half-width target).

Summary:

- Reading records costs about the same for a pool and a texture array. It grows linearly with bytes: 80 B on every
  covered pixel adds about 0.25 ms to SARP's deferred pass and 0.53 ms to the demo's.
- Writing records into a record-major pool is slow. Interleaving each 32-record block word by word fixes it.
- **OD4: the per-frame pool, with words interleaved per 32-record block and bin bases aligned to 32 records.**
- The pixel list is not in screen order. Each wave's pixels are contiguous, which is enough.

## 1. Method

### SARP SaveLab

- Scene: MO2 profile `SaveLab`, `scripts\sarp_mo2_scene_benchmark.cmd --radius 20 --pos -17514.22,8938.78,3701.70
  --yaw 82.319 --pitch -16.536`, fov 70, 1711x1048. This is the census pose.
- Lighting: raster with stochastic lighting (`SARP_STOCHASTIC_LIGHTING=1`, `SARP_RT_PATH_TRACING=0`).
- Profiler: `--sampling-config <file> --sampling-control-pipe <name>`. The config has the scene block above, readiness
  10 stable and 5 settling frames, 25 to 30 samples. Passes: `BuildPixelListPass`, `EvaluateMaterialGroupsPass`,
  `EvaluateTerrainRegionMaterialGroupsPass`, `SlabTileClassifyPass`, `DeferredShadingPass`, the six `Stochastic*`
  passes.
- Driver: a Python script on `scripts/sarp_control.py`. It waits until `static_index_ready` is 1 and pending
  placements, CLod requests, shader compile tasks and pending snapshots are all 0 for 2 s. Then it issues one
  `profile.run` per configuration (with `settings.set` between them) and shuts the host down. One launch fits in 58 s.
- The host used for the baseline is the deployed, unmodified one.

### BasicRenderer demo

- Scenario `storage-bench` (C#), run with `--script <file> --script-exit --exit-after-seconds 60`,
  `BASICRENDERER_DEMO_DEFAULT_LIGHT=0`, path tracing off, render overlap off, 2560x1600.
- Two layouts from `Scripting/Scenarios/Materials`, as in `MaterialBaselines.cs`:
  - `fixtures`: the floor, six dielectric and six metal spheres (roughness 5 to 100), red dielectric, emissive panel,
    two glass panes, masked card. Camera fov 55 from (0, 4.2, 6.5) to (0, 0.2, -1.6).
  - `stress`: the floor and `stress_panel.usda` (OpenPBR with coat from a checker texture and fuzz), filling the view.
    Camera fov 55 from (0, 1.25, 2) to (0, 1.25, 0).
- Modes: `deferred_vsm` (shadows, no stochastic) and `stochastic`. One directional light.
- Per case: `WaitUntilStable`, 60 frames, then one profiler run per configuration. Readiness 20 stable and 10 settling
  frames, 30 to 40 samples.

### Traps

- **Shader edits force a cold compile.** The shader store is content-keyed. The first SARP run after an edit spent
  34 s in `BR.Pipeline.Build` and never became ready. Run once to warm up, then measure.
- **BasicRenderer shaders are symlinked** into the runtime directories. A shader edit reaches every exe at once,
  including a "baseline" exe. Measure the baseline with the edit reverted.
- **Leftover hosts.** A SARP host can outlive its launch script. The next launch then collides with it. Check that no
  `SARPRendererHost.exe` runs before each launch.
- **Drift between runs is about ±5% on evaluation** (SARP eval 0.94 to 1.04 with identical settings). Compare only
  within one launch, against an `off` row in the same launch. Every spike launch starts and ends with `off`.

The scripts and databases for these runs are in the session scratchpad (`storage\`), with the spike patch
(`storage_spike.patch`). They are temporary; this section is meant to be enough to rebuild them.

## 2. Baseline (OP0 row)

### Times

SARP SaveLab, stochastic, three A/A runs in one launch:

| Pass | ms |
|---|---|
| BuildPixelList | 0.051-0.057 |
| EvaluateMaterialGroups | 1.026 / 1.021 / 1.040 |
| EvaluateTerrainRegionMaterialGroups | did not run |
| SlabTileClassify | about 0.04 |
| DeferredShading | 0.278-0.279 |
| Stochastic guide / select / trace / shade | 0.66-0.67 / 0.43-0.45 / 0.27 / 0.08 |
| Stochastic denoise temporal / spatial | 0.542 / 0.375 |

BasicRenderer demo, 2560x1600:

| Layout / mode | list | eval | tiles | deferred | stochastic passes |
|---|---|---|---|---|---|
| fixtures / deferred_vsm | 0.143 | 0.650 | 0.074 | 4.156 | |
| fixtures / deferred_vsm (A/A) | | 0.651 | | 4.153 | |
| fixtures / stochastic | 0.146 | 0.660 | | 0.495 | guide 1.386, select 0.889, trace 0.092, shade 0.172, dtemp 1.009, dspat 0.432 |
| stress / deferred_vsm | 0.179 | 1.741 | | 18.43 | |
| stress / stochastic | | 1.751 | | 13.22 | guide 2.527, select 5.534, shade 0.164, dtemp 1.303, dspat 0.382 |

The stress panel's deferred pass is ALU-bound (coat and fuzz on every pixel). Storage changes barely show there.

### Bytes per pixel

From the SaveLab capture of the census (run 5): 559,445 covered pixels of 1711x1048 (31.2%). Two headers only
(`0x80001096` on 447,073 pixels, `0x80001116` on 112,372), no coat. 66,372 unique slab records, 0.119 per covered
pixel.

Evaluation writes per covered pixel:

| Target | Format | B |
|---|---|---|
| BaseColorOpacity | RGBA8 | 4 |
| NormalRoughness | RGBA16F | 8 |
| SpecularAo | RGBA8 | 4 |
| Emissive | RGBA16F | 8 |
| Motion | RG16F | 4 |
| Identity | RG32UI | 8 |
| SlabHeader | R32UI | 4 |
| Slab record (32 B, deduplicated per wave) | structured | about 3.8 |
| **Total** | | **about 43.8** |

Coat pixels add Payload0 and Payload1 (16 B). Fuzz, glint and extension planes (8, 16, 16 B) are written only where
the feature is present. SaveLab has none of these.

The deferred pass reads, through `GetFragmentInfoCanonicalSurface` and `LoadSlabLightingSurface`: base 4, normal and
roughness 8, specular and AO 4, emissive 8, identity 8, header 4, linear depth 4. That is **40 B per pixel**, plus the
shared 32 B record (mostly cache hits). Coat pixels add 16 B.

These bytes come from reading the shaders and the capture, not from hardware counters.

## 3. The storage spike

### What it did

Behind `BR_MATERIALS_STORAGE_SPIKE` (off by default; `pool`, `array` or `1` for both), with a renderer setting
`materialsStorageSpike` that selects the case at run time:

- Mode: P is the pool, record-major (`element = record × slices + slice`). Q is the pool with each 32-record block
  stored word-slice by word-slice (`element = (i & ~31) × slices + slice × 32 + (i & 31)`). A is the texture array:
  up to five `RGBA32_UINT` slices, one per 16 B.
- Size: 16, 32, 48 or 80 B (1 to 5 slices of 16 B).
- Fraction: 5%, 25% or 100% of covered pixels. Selected per 8x8 screen tile (coherent) or per pixel (scattered,
  suffix `s`), by hash.
- Writer: the end of `materialSurfaceWrite.hlsli`, in `EvaluateMaterialGroupCS`. The pool address is the pixel's
  pixel-list index (`IndirectCommandSignatureRootConstant1 + index`). A 4 B offset target holds it for selected
  pixels.
- Readers: the deferred pass and `StochasticHostLoadSurface` read and fold every word, so the reads cannot be
  removed by the compiler.
- Tail path: writers with no list index take records from a tail region after `W × H` records, one atomic per wave.
  It compiles, but nothing exercised it (see §4).

The spike is a throwaway patch and is not in the tree.

### Demo, fixtures, stochastic (ms)

`off` rows open and close each launch. Launch 1 is P and A; launch 2 is Q, with P and A repeated.

| Case | deferred | eval | guide |
|---|---|---|---|
| off (launch 1, start / end) | 0.505 / 0.503 | 0.691 / 0.691 | 1.448 |
| P16 / P32 / P48 / P80, 100% | 0.617 / 0.703 / 0.830 / 1.058 | 0.759 / 0.906 / 1.096 / 1.615 | 1.74 / 1.71 / 1.69 / 1.78 |
| A16 / A32 / A48 / A80, 100% | 0.579 / 0.674 / 0.794 / 1.033 | 0.727 / 0.768 / 0.854 / 1.149 | 1.53 / 1.66 / 1.79 / 1.95 |
| P32 / P80, 25% | 0.574 / 0.621 | 0.741 / 0.837 | |
| A32 / A80, 25% | 0.571 / 0.654 | 0.717 / 0.744 | |
| P32 / P80, 5% | 0.525 / 0.536 | 0.715 / 0.727 | |
| A32 / A80, 5% | 0.529 / 0.552 | 0.702 / 0.709 | |
| P32 / P80, 25% scattered | 0.602 / 0.654 | 0.771 / 1.281 | |
| A32 / A80, 25% scattered | 0.616 / 0.771 | 0.876 / 1.804 | 1.915 (A80) |
| off (launch 2, start / end) | 0.461 / 0.465 | 0.688 / 0.690 | |
| Q16 / Q32 / Q48 / Q80, 100% | 0.568 / 0.671 / 0.791 / 1.028 | 0.745 / 0.784 / 0.858 / 1.129 | 1.67 / 1.75 / 1.87 / 2.12 |
| P80 / A80, 100% (launch 2) | 1.025 / 0.991 | 1.626 / 1.140 | 2.08 / 1.94 |
| Q32 / Q80, 25% | 0.542 / 0.603 | 0.734 / 0.781 | |
| Q80, 5% | 0.504 | 0.722 | |
| Q32 / Q80, 25% scattered | 0.590 / 0.740 | 0.904 / 1.719 | |
| P80 / A80, 25% scattered (launch 2) | 0.732 / 0.847 | 1.262 / 1.803 | |

Select, trace and shade did not change with any case. They read little or none of the surface per pixel.

### Demo, stress, stochastic (ms)

| Case | eval | deferred |
|---|---|---|
| off | 1.743 | 13.378 |
| P16 / P32 / P48 / P80, 100% | 1.826 / 2.042 / 2.457 / 3.198 | P80: 14.010 |
| A16 / A32 / A48 / A80, 100% | 1.791 / 1.826 / 1.866 / 1.947 | A80: 14.034 |
| P80 / A80, 25% scattered | 2.055 / 2.823 | |

Guide at 80 B: A 3.249, P 3.010.

### SARP SaveLab, stochastic (ms)

Pool launch:

| Case | deferred | eval | guide |
|---|---|---|---|
| off | 0.266 | 1.027 | 0.676 |
| P16 / P32 / P48 / P80, 100% | 0.322 / 0.370 / 0.423 / 0.522 | 1.064 / 1.139 / 1.149 / 1.281 | 0.835 / 0.848 / 0.857 / 0.945 |
| Q32 / Q80, 100% | 0.364 / 0.519 | 1.051 / 1.141 | 0.855 / 1.039 |
| P80 / Q80, 25% | 0.335 / 0.337 | 1.057 / 1.066 | 0.755 / 0.782 |
| P80 / Q80, 25% scattered | 0.391 / 0.455 | 1.150 / 1.200 | 0.972 / 1.025 |

Array launches (A48 and A80 at 100% missed readiness in the first and were rerun in the second):

| Case | launch | deferred | eval | guide |
|---|---|---|---|---|
| off | 1 | 0.279 | 0.943 | 0.652 |
| A16 / A32, 100% | 1 | 0.322 / 0.374 | 0.994 / 1.057 | 0.738 / 0.802 |
| A32 / A80, 25% | 1 | 0.313 / 0.353 | 0.982 / 1.035 | 0.699 / 0.743 |
| off (start / end) | 2 | 0.258 / 0.257 | 0.967 / 0.996 | 0.650 / 0.655 |
| A48 / A80, 100% | 2 | 0.411 / 0.512 | 1.122 / 1.252 | 0.862 / 0.953 |
| A32, 100% | 2 | 0.352 | 1.084 | 0.802 |
| A80, 5% | 2 | 0.283 | 1.019 | 0.691 |
| A32 / A80, 25% scattered | 2 | 0.313 / 0.404 | 1.074 / 1.245 | 0.796 / 0.929 |

### What the numbers say

- **Reads scale with bytes and coverage, and the layout barely matters.** At 80 B on every covered pixel, deferred
  rises by 0.25 ms in SARP (0.27 to 0.52) and by about 0.53 ms in the demo, for P, Q and A alike. 25% coherent costs
  about a quarter of that. 5% is within noise.
- **Record-major pool writes are slow.** At 80 B the demo's eval rises by 0.92 ms for P, 0.44 for Q and 0.45 for A.
  On the stress panel: P +1.45 ms, A +0.20. A wave writing record-major touches 32 strided lines per word. Q writes
  each word of 32 records as one contiguous 512 B run. Q's eval matches A in the demo and beats it in SARP
  (+0.11 ms against +0.28 at 80 B).
- **Scattered selection hurts the array most.** Demo eval at 80 B, 25% scattered: A 1.80, Q 1.72, P 1.26. Deferred:
  A 0.77-0.85, Q 0.74, P 0.65-0.73. In SARP, scattered costs both layouts about the same.
- The spike's pool was sparse. It addressed by list index over all pixels, so unselected pixels left holes. The real
  pool is dense: a bin is one program, and a program either has records on every pixel or on none. So the scattered
  cases overstate the pool's write cost. They are fair for the array, whose slots are fixed per pixel.
- The guide pass reads neighbourhoods. It prefers the array slightly in the demo at 80 B (1.94 against 2.08-2.12). In
  SARP all layouts are within noise.

### Pixel-list order

The plan says the pixel-list build "already orders each bin". It does not, in screen order:

- `BuildPixelListCS` runs 8x8 groups. Each wave does one `InterlockedAdd` per bin on `writeCursors[bin]`, then writes
  its lanes at lane-ranked offsets.
- So a bin is ordered by wave arrival, which is nondeterministic. Within one wave, its pixels of one bin are
  contiguous and come from one 8x4 block (wave32).
- That is enough. Record `i` of a bin comes from the same small screen block as its neighbours `i ± 31`. The deferred
  pass reads in screen order and each 8x8 group touches about two record blocks. The measured read cost of P and Q
  matches the array, which has perfect screen locality.
- The evaluate thread knows its list index already, so a record address costs no extra atomic. With per-program
  record sizes, bin bases come from a byte-weighted exclusive scan over the bin counts, beside the existing `Offsets`
  scan.

### Contributors and terrain regions

- **Terrain regions** have their own region pixel list, built the same way. They can use the same rule: a region base
  after the bins, plus index in region × record size. SaveLab ran no region evaluation (the pass measured 0). Its
  terrain pixels (8.6%) went through the main bins.
- **Contributors** (grass and other external writers, `ClodVisKeyIsExternal`) write outside any list. They take
  records from a tail region with one atomic per wave, as plan §6.2 says. The tail is sized from a frame budget and
  bounds-checked; an overflowing pixel falls back to its simple form. The spike's tail path compiled but was not run:
  grass was off and the demo has no contributors. The cost of one atomic per wave is bounded by `BuildPixelList`,
  which does the same per bin: 0.05 ms in SARP, 0.15 ms in the demo.

## 4. OD4 conclusion

**Use the per-frame record pool.** Lay it out in 32-record blocks with each word-slice contiguous within a block
(Q above). Align each bin's base to 32 records.

Why:

- Reads, the plan's main worry for the DRAM-bound deferred pass, cost the same as the texture array: deferred +0.25 ms
  at 80 B on all of SaveLab's covered pixels, for both.
- Q's writes match or beat the array: SARP eval +0.11 ms against +0.28 at 80 B and 100%.
- Memory follows the screen. An 80 B array costs W × H × 80 B whatever is on screen: 143 MB at 1711x1048, 328 MB at
  2560x1600. A pool for SaveLab today (one 32 B slab record per covered pixel, at most) is 18 MB.
- The array's one advantage, the guide pass on neighbourhoods, is 0.1-0.2 ms in the demo at 80 B and not visible in
  SARP.

The plain record-major pool (P) must not be used. Its writes cost twice the array's.

Plan changes this implies (not applied; the plan is edited by its owner):

- §6.2: "the pixel-list build already orders each bin" becomes "each bin is in wave order: a wave's pixels are
  contiguous". "Computed by prefix sum with no atomics" becomes "by a byte-weighted scan of bin counts, with no atomic
  beyond the list build's". Add the interleaved 32-record block layout and the 32-record alignment of bin bases. Add:
  terrain regions use the same rule from their own list.
- §6.2: the texture-array alternative is measured and rejected (this document).
- §13 OD4: "confirmed against a texture array in OP4" becomes "measured in OP0 (Materials_Overhaul_Storage.md):
  pool with interleaved blocks".
- §14: the "record pool reads lose locality" risk is retired; replace it with "record-major pool writes are slow",
  mitigated by the interleaved layout.
- §10 performance gates: add the baseline numbers of §2 here as the reference.

## 5. Performance fixtures (item 15)

The §10 fixture set checks capability. These three check cost. Each runs inside 60 s with the method of §1 and has a
budget against a stand-in measured today.

### Heavy graph

- **Contents.** One material over a full-screen panel (the `stress` layout). About 16 texture samples, a triplanar
  projection, a noise and a height blend driving a `Mix`, three closures (slab, fuzz, a second slab) under a coat.
  Its record is at the 80 B budget, so the fit runs at compile time.
- **Build.** A MaterialX document in `Plugins/Materials/fixtures`, bound to `stress_panel` geometry by a
  `storage-bench`-style scenario. Until OP3 it has no kernel; the stand-in below measures the same panel on today's
  path.
- **Budget.** Eval at most 3.0 ms at 2560x1600 (about 0.7 ns per pixel). Deferred and stochastic no worse than the
  stand-in. Record bytes exactly the declared budget.
- **Stand-in today.** The stress panel: eval 1.741 / 1.751 ms, deferred 18.43 ms (deferred_vsm) and 13.22 ms
  (stochastic), guide 2.527 ms.

### Many-program scene

- **Contents.** 64 distinct programs on a grid of spheres and panels in the demo, with pixel counts that follow the
  census: two programs carry about 80% of pixels, a long tail of near-empty bins, some programs with records and some
  without.
- **Build.** Generated MaterialX documents (structural variants: which closures, which textures, which `Mix`), placed
  by a scenario. SARP SaveLab is the real-content check.
- **Budget.** List + eval + tile classification at most the same content's cost on one program plus 11 µs per
  non-empty bin (the census' near-empty bin cost). SaveLab eval no worse than its baseline.
- **Stand-in today.** SaveLab: 11 programs, list 0.05 ms, eval 1.02-1.04 ms. Demo `fixtures`: 11 programs, list
  0.143 ms, eval 0.650 ms.

### Blended-terrain scene

- **Contents.** Terrain covering most of the screen with four to six blended layers per pixel and run-time `MixOver`.
  Terrain goes through the main bins (amended in OP7.2: the terrain region evaluation path was deleted, OD30).
- **Build.** In SARP, a SaveLab pose looking down at landscape, chosen so that terrain is above 50% of pixels (the gate's
  `terrain` pose: pitch -50 degrees, about 55% terrain). In the demo, a heightfield with a four-layer splat scenario
  for a contributor-free check.
- **Budget.** Terrain eval (main-bin terrain, in `EvaluateMaterialGroupsPass`) no worse than today's at the same pose. Records within
  the budget after the run-time fit. Tail-region overflow zero.
- **Stand-in today.** None measured. SaveLab's terrain is 8.6% of pixels and goes through the main bins, inside the
  1.02-1.04 ms eval. The region pass did not run. Record the pose and its baseline when OP4 starts, before any
  storage change.
