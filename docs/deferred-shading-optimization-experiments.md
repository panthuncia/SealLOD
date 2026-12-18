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
