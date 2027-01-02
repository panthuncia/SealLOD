# Deferred shading: optimization experiments

`DeferredShadingPass` (`shaders/deferred.hlsl`, `DeferredCSMain`) on the Zorah scene, raster with stochastic direct lighting
(`SARP_RT_PATH_TRACING=0`, `SARP_STOCHASTIC_LIGHTING=1`, `SARP_TEXTURE_FEEDBACK_FORCE_MIP=4`, `clodLodErrorPixels` 3, frozen
lights, `ZORAH_CAMERA_MOTION=profile`), 2560×1600 render resolution, RTX 5070 Laptop (GB206). VRAM ~9.2 GB of a 10.7 GB budget,
so no texture pull-back. Times are the in-situ render graph timer, A/B/A/B in one session; NVPerf for counters only.

## Shadowing-mode variants (kept, 2026-11-21)

The deferred PSO was keyed only on the global PSO flags, so one shader held every shadowing mode and chose at run time from
`GetRootShadowingMode()`. In stochastic mode the light loop and every shadow map lookup are dead, but they were compiled in and
set the register count.

| | Registers | Occupancy | Launch stall: registers | DRAM throughput | GPU time |
|---|---:|---:|---:|---:|---:|
| One shader, mode at run time | 257 | 15.8% | 24% | 51% | 0.662 ms |
| Compiled for stochastic mode | 73 | 55.2% | 23% | 74% | 0.637 ms (-3.7%) |

Now `PSOManager::GetDeferredPSO(psoFlags, shadowingMode)` compiles one variant per `ShadowingMode`, with `DEFERRED_SHADOWING_MODE`
set; the stochastic and unshadowed variants also define `LIGHTING_NO_VIRTUAL_SHADOW_MAPS`. The pass passes the mode it writes to
the root constants. Images matched within the noise floor (tile mean error 0.49% against 0.50% for A against A').

The time moved much less than the occupancy because the pass is now bandwidth-bound: about 64 bytes a pixel are read and written
(depth 4, base colour 4, normal and roughness 8, specular and AO 4, emissive 8, identity 8, CORTAO 4, stochastic diffuse and
specular 16, HDR write 8). That is ~262 MB a frame, ~410 GB/s at 0.64 ms, at this GPU's DRAM peak with L2 hits supplying the
rest.

## Not done: fewer bytes

The remaining lever is bytes a pixel. Two candidates were found and left for a decision:

- **Emissive** (8 bytes, RGBA16F) is read for every pixel and is zero on most. An identity flag bit (like the payload profile
  bits) would let `GetFragmentInfoCanonicalSurface` skip the load. It needs a new `SARPSurfaceFlags` bit in SARP's public
  contributor header (`include/SARP/RenderModule/Surface.h`), and a contributor that writes emission without setting it would
  lose its emission. An inverted "no emission" bit avoids that. Expected gain ~0.05 ms.
- **Stochastic diffuse and specular** (16 bytes) are read only to be added. They stay separate for `capture.hdr`'s
  `stochastic_diffuse` and `stochastic_specular` targets, which the stochastic lighting benchmarks use.

## One-closure complex pixels: their own pixel list (kept, 2026-12-18, D133)

A different setup: the demo's `optical-*` profiler cases (`scripts/materials_gate.py cost`; the coverage close-up card bound to
`Scripting/Scenarios/Materials/optical_cost/*.mtlx`, filling the screen), statistical profiler and NVPerf, RTX 5070 Laptop. An
anisotropic or F82 metal is one closure with an extension: the extension table makes it a general-class pixel, and the general
permutation is sized for 3 closures.

| Stochastic mode, `DeferredShadingPass` | Registers | Occupancy | GPU time |
|---|---:|---:|---:|
| Plain metal (simple class) | 72 | 55% | 0.42 ms |
| Anisotropic metal, general permutation (3 closures) | 249 | 17% | 5.12 ms |
| The same, general permutation sized for 2 closures (probe) | | | 2.68 ms |
| The same, sized for 1 closure: the single pixel list (kept) | 95 | 41% | 1.57 ms |
| The single list with the extensions ignored (probe) | | | 0.87 ms |

deferred_vsm sits at about 256 registers in every class; there the 3-closure size cost 3.3 ms (6.39 to 3.20 ms), with
local-memory spills (LSU instructions 72x the metal's, 2.7x after). Shading the anisotropic card through the any-class grid
dispatch was 0.25 ms faster than through the general pixel list: the list loses the grid's locality. The pixels modes now list
every complex pixel of one closure apart (`slabTileClassify.hlsl`, deferred variant 7). Glints (small class, sized for 2)
gained too: 4.07 to 2.94 ms deferred_vsm.

## Virtual shadow maps: where the time goes in a forest (2027-01-02)

The demo with 72 x 72 whole pines, 2560 x 1600, virtual shadow maps, 2 rays of 3 samples each for the sun's soft shadow, no wind, RTX 5070 Laptop. Variants were swapped in one launch and compared with the base measured right before and after. All
pixels are simple class (0% complex), with one light, and none is lit from behind, so the tile classification and the pixel lists do nothing here. Base, ms: *aerial* 4.73, *mid* 5.43, *up* 5.2, *inside* 5.1, *ground* 4.8, *ground* in the gale 4.84.

| Variant | *aerial* | *up* | *ground* |
|---|---:|---:|---:|
| Stops at once | 0.01 | 0.01 | 0.01 |
| Stops after the position | 0.16 | 0.18 | 0.15 |
| No sun shadow | 0.94 | 1.11 | 1.04 |
| One shadow lookup, no rays | 1.41 | 1.57 | 1.48 |
| Only the sun shadow, nothing else | 2.58 | 2.69 | 2.49 |
| No image-based light | -0.42 | -0.74 | -0.62 |
| No light loop | -0.40 | -0.46 | -0.36 |
| 1 ray, not 2 | -1.96 | -2.10 | -1.97 |
| 4 rays | +2.85 | +2.64 | +2.59 |
| 6 samples a ray, not 3 | +0.84 | +0.75 | +0.90 |
| No screen trace (the ray then starts nearer) | -1.5 to -2.1 | -1.4 to -2.2 | -1.95 |

- **The soft shadow's rays are 70 to 75% of the pass**, and most of a ray is not the shadow map: the trace through the camera's depth that finds the ray's start reads 11 to 13 depths a pixel, the shadow map about 5 to 6.
- Ambient occlusion is made by passes of its own (0.9 to 1.0 ms together) and only read here.
- Pixels that face away from the sun (*up* 57%, *inside* 36%, *ground* 28%, *aerial* 17%, *mid* 9%) make no lookup, but their lanes wait: 17.5 of 32 lanes work on a sample in *up*, 23 *inside*, 27 *aerial* and *ground*, 29 in *mid*. Voxel pixels are
  the worse (14 to 18 from below and inside), since their normals change from pixel to pixel; triangles keep 26 to 31.
- Two rays of a pixel agree mostly: 90 to 93% of the traced pixels are fully lit or fully in shadow.

**Two halves were cheaper than the whole.** The sun shadow alone and the pass without it add up to 3.53, 3.79 and 3.53 ms, 1.2 to 1.5 ms less than the one shader. NVPerf, *aerial* (*up* the same):

| | Registers | Waves a shader core holds | Warp instructions | Time by NVPerf, ms |
|---|---:|---:|---:|---:|
| One shader | 152 | 24.3 | 604 M | 4.9 |
| Only the sun shadow | 128 | 31.8 | 456 M | 2.8 |
| Without it | 128 | 32.4 | 157 M | 1.0 |

The halves run as many instructions as the whole. Above 128 registers a core holds 24 waves, not 32, and these shaders mostly wait for memory. `LightingSunShadowFirst` had already moved the lookup ahead of the loop, but the compiler still gave
the one shader 152.

## The sun's shadow in a dispatch of its own (kept, 2027-01-02)

`DeferredShadingPass` now shades the simple class's grid in two dispatches where the sun has a virtual shadow map: variant 12 writes each pixel's sun shadow to a texture of the pass, variant 4 reads it and does the rest
(`deferred.hlsl`, `DEFERRED_SUN_SHADOW`). A UAV barrier stands between them. The texture is R32_FLOAT, 4 bytes a pixel and transient, so nothing is rounded. The pixel lists of the complex classes still do both at once.

Two launches a side, alternating, 30 graph builds in each, `DeferredShadingPass` in ms (the two launches):

| View | One dispatch | Two | Pass | All passes together |
|---|---:|---:|---:|---:|
| *aerial* | 4.72 / 4.71 | 3.52 / 3.52 | -25% | -1.1 ms |
| *mid* | 5.25 / 5.24 | 3.92 / 3.92 | -25% | -1.2 |
| *up* | 5.11 / 5.27 | 3.78 / 3.90 | -26% | -1.2 |
| *inside* | 4.94 / 4.93 | 3.67 / 3.66 | -26% | -1.2 |
| *ground* | 4.68 / 4.70 | 3.51 / 3.50 | -25% | -1.1 |
| *ground*, gale | 4.68 / 4.67 | 3.51 / 3.51 | -25% | -1.1 |

The picture: a probe made the lookup in the second dispatch as well and compared it with the texture, in the same frame. 9 to 62 of 4.1 million pixels differ, nearly all by one ray of the two and in both directions. That is a ray at the edge of a comparison,
which another compilation rounds to the other side; a missing barrier would have shown the last frame's noise in several percent of the pixels. The lit
pictures of two versions differ as much as those of two launches of one (tiles of 16 pixels, *aerial* 1.3 to 1.7% against 1.8%, *ground* 0.74 to 0.79% against 0.73 to 0.76%), and the depth is equal to the bit. `Regression_limits_3` compares the two dispatches with the one, and finds six planted mistakes.

One tree from 15 and 60 m: 3.06 to 2.34 ms and 2.42 to 1.86. An ordinary mesh (`dragon.glb`, 8 and 40 m): 2.32 to 1.82 and 2.32 to 1.83. Bistro was not measured, its materials compile longer than the driver script waits.

Open, and older than this change: one of 51 launches, of the program before it, drew without the sun's shadow (the pass took 1.6 ms, nearly no pages were asked for, depths differed in the last bits). Cause unknown. Check the time of the base before believing a difference.

### Ranked and not built

| | Remedy | Expected | How sure | Cost | Picture |
|---|---|---|---|---|---|
| 1 | The screen trace's depths read four at a time and its bisection places at once | 0.2 to 0.3 ms with the split (measured as a probe), 0.5 to 0.7 without | high | small: one function, but harder to read | 0.2 to 2.7% of the rays start at a distance that differs, believed to be in the last bits; not proven |
| 2 | The soft shadow in fewer pixels (one ray where the neighbours agree) | up to 1 ms | guess, from 90 to 93% of pixels that agree | large, needs a second pass | changes |
| 3 | No screen trace, the ray starts a fixed distance away | 0.8 to 1.0 ms with the split | high for the time | small | changes: surfaces may shadow themselves |
| 4 | One ray | 1 ms and more | high | none | changes: more noise |

Tried as probes and dropped: pixels that face the sun gathered in each 8 x 8 group before the trace (0.00 to +0.07 ms: it has to read depth and normal first, and a group is too small to fill more waves), skipping the bisection where its result is cut
off anyway (-0.4 to +0.2 ms, noise), stepping in clip space (-0.1 to -0.2 ms).

### Material evaluation in the same views

| | *aerial* | *up* | *ground* |
|---|---:|---:|---:|
| Whole pass, ms | 2.57 | 4.24 | 3.22 |
| Read of the pixel lists | 0.23 to 0.28 | | |
| Fetch of the surface (vertices or voxel, normal, motion), with the lists | 1.64 | 2.74 | 2.10 |
| Program with its textures | 0.55 | 1.0 | 0.68 |
| Writing the surface | 0.37 | 0.43 | 0.5 |
| Only voxel bins / only triangle bins | 2.38 / 0.21 | 2.96 / 1.26 | 1.72 / 1.53 |

- More than half is the fetch, not the materials. A triangle pixel costs about twice a voxel pixel (1.9 against 0.8 to 0.9 ns, *up*).
- Three programs cover the trees and one the ground; five bins have pixels at all. Bins with few pixels cost nothing that can be measured, so merging groups has nothing to gain here. Two groups of 1.94 million pixels each share the kernel and differ in
  their textures.
- Remedies, all guesses so far: a cheaper fetch of triangles (neighbours share a triangle; up to about 0.5 ms from among the trees), a fetch of voxels without what the material does not use (up to about 0.5 ms). Both need a probe of the fetch's parts
  first.

### Measuring this pass

- It runs on the **Compute** queue: an NVPerf configuration for the Graphics queue gives zeros.
- `pso.recompile` keeps 8 generations of a pipeline, so 7 variants a launch. It refuses a shader that no longer names every resource of the first: switch code off with a constant in an `if`, not with `#if`, where that is a resource's only use.
