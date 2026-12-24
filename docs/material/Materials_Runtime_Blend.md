# Runtime blending: a source over a stored surface

How an overlay source (the terrain) blends into the objects standing in it, after material evaluation. Written 2026-12-24. The code:
`materialOverlayCompose.hlsl` (the two passes), `include/surfaceBlend.hlsli` (the blend), `ORGMaterials/OverlaySources.h` (sources and
flags), `include/overlayWeights.hlsli` (optional weights for sources). Which pixels blend, and by how much, is unchanged from [Materials_Blend_Approach_Study.md](Materials_Blend_Approach_Study.md).

## What it does

Both passes are indirect dispatches over pixel lists, not full-screen ones.

1. **Band test** (`ComposeFieldCS`), over the pixels of opted-in objects. It takes the pixel's position from its depth and asks the
   source for the most its weight can be there. Pixels outside the band stop here: no triangle fetch, no texture, no decode.
2. **Blend** (`ComposeFormCS`), over the pixels in the band. It fetches the surface, takes the exact weight, evaluates the source's one
   slab and blends it in.

The blend changes the stored surface in place. The pixel keeps its closures, header and record, so it lights at the cost it had, and
lighting never compiles for a closure the source would have added. At weight 1 the pixel becomes the source alone, one simple slab.

An object chooses how, by a flag on its overlay record:

| Mode | The pixel shows | Good for | Cost of it |
|---|---|---|---|
| parameters (default) | one surface with blended parameters | no noise | where the two normals differ, the band is lit as neither |
| pick (`kOverlayFlagPick`) | the source or its own surface, chosen by the weight against noise | the exact mix on average, for any material | noise, so it needs a temporal upscaler |

Registered kinds, and a fuzz that is not itself a cover, have no parameters to blend and always pick.

## Who decides what

The library owns how two surfaces blend: the pixel lists, the blend in place, parameters or pick. The application owns where and how much,
in its own HLSL. A source is two functions:

- **the weight** (`MaterialsOverlayBlend`: a weight, and optionally where along the view to light the pixel). The pass calls it twice. With
  `q.bound` set it has a position only and returns the most the weight can be; then it returns the exact weight.
- **the surface**, one slab, called only where the weight is above 0.

An object's record holds the source's name, the library's two flags, and a mode word and three float4 that only the source reads. A new
source, or a change to one, recompiles the two blend shaders and no material.

A bound that is too low cuts the blend off along a hard edge. `BR_OVERLAY_CHECK_BOUND=1` paints those pixels magenta (it blends every listed
pixel, so use it for checking only).

`overlayWeights.hlsli` is a set of helpers a source may use, each with its bound: the ramps (constant, height, view depth, smooth), and
Community Shaders' edge over them (`MaterialsOverlayEdge`, `MaterialsOverlayUnfold`). The terrain source
(`terrain_overlay_source.hlsli`) uses them all, its parameters switching each on:

| Feature | What it does | Community Shaders' value |
|---|---|---|
| noise | the band's edge wanders by up to half a band; wavelengths of two bands and half a band | 1 |
| flatten | faces parallel to the ground lose this share of the band, so a flat rock is not covered | 0.75 |
| unfold | a face above the ground reads it folded up along itself, so it does not streak down steep ones | on |
| relief (`kOverlayFlagRelief`) | dark parts of the object fill first, bright ones stand out | 1 |

**Relief** is the stored colour's brightness over its surroundings' mean. Community Shaders reads that mean from a texture's mip; the stored
surface has none, so the band test averages 16 pixels of the same object within 32 pixels, and keeps the result in 6 bits of the blend
list's entry. It runs there because the blend writes the colours it reads. A material's real height would be better where it has one.

## The parameter rule

- **Roughness**: the log-mean, each lobe weighted by its share and its brightness at the peak.
- **F0**: the area mix. What a broader lobe reflects outside the result's lobe goes to the diffuse, so energy is kept.
- **Normal**: normalized lerp, one per base.
- **Covers** (a coat, a fuzz) fade out with the weight. The base's share of the source grows by what they absorbed.
- **Extensions** (glints, subsurface) fade by their strength.

`SlabCore/studies/SlabBlendStudy.cpp` compares the rule with the exact mix.

## Cost

Demo, 2560x1600, RTX 5070 Laptop, ms. "Before" is the pass that added a closure and refitted.

| Case | Blend passes before | Now | Deferred lighting before | Now |
|---|---|---|---|---|
| `blend`: every pixel at weight 0.5 | 3.32 | 0.67 | 3.53 | 2.61 |
| `blend`, stochastic lighting | | 0.67 | 1.31 | 0.49 |
| `terrain-blend`: two spheres in the terrain | 2.40 | 0.64 | | 2.79 |
| `terrain-blend`, pick | | 0.57 | | 2.83 |
| `terrain-blend-cs`, band above the ground | 1.68 | 0.40 | | 2.92 |
| `terrain-blend-cs`, view-depth band | 0.75 | 0.20 | | 2.87 |

- The band test is 0.06 ms on the terrain scenes, and 0.12 ms with every pixel listed.
- Most of the rest is evaluating the terrain's layers. With the terrain's virtual texture on (`BR_DEMO_TERRAIN_RVT=1`), `terrain-blend`'s
  blend pass fell from 0.57 to 0.31 ms.

The edge's features, on `terrain-blend-look` (two objects, a band of 0.35), band test and blend together:

| plain | noise | flatten | unfold | relief | all four |
|---|---|---|---|---|---|
| 0.93 | 1.04 | 0.72 | 0.94 | 1.15 | 1.01 |

Flatten saves because fewer pixels blend. Relief adds 0.09 to the band test for its 16 taps, and 0.13 to the blend, whose band it widens.

## Error

`terrain-blend` scenes, the light in the band against pick (the exact mix on average), over 16x16 pixel tiles:

| Object | The old pass | Parameters |
|---|---|---|
| one slab | 2.5-3.2% | 35-57% |
| four closures | 8-22% (it refitted five closures into four) | 28-41% |

The parameters' error is almost all the normal, and this scene shows it at its worst: sun only, a black sky, and spheres whose sides
face away from the ground they meet. Community Shaders lerps the normal too.

`MaterialsSurfaceGpuTests.compose` holds the ends: over 244 surfaces, weight 0 is the surface and weight 1 the source, without a jump beside
either.

## How others do it

- **Community Shaders** (`Lighting.hlsl`, `EM_TERRAIN_VT_OBJECTS`): the object's own shader reads the terrain's virtual texture and lerps base
  colour, normal and roughness or gloss. It branches out above the band. No lobe is added.
- **Substrate**: a horizontal mix keeps both slabs unless "Use Parameter Blending" is on, which merges them into one with lerped
  parameters. Its simplification does the same. We found nothing on how it treats blending meshes into terrain.

## Limits

- A source is one slab, mixed by weight. There is no `LayerOver`, so no water film with thickness (W318).
- One normal per base (W319), and noise where a kind must pick (W320).
- Pick has not been judged through a temporal upscaler or the stochastic denoiser.
- Relief is measured in screen pixels, so it changes slowly with distance (W321).
- Pixels past 8192 in either direction do not blend: the blend list's entry has 13 bits for each.
- Raster only: rays and the path tracer see the object without its blend.
