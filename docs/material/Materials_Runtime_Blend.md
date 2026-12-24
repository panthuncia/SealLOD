# Runtime blending: a source over a stored surface

How an overlay source (the terrain) blends into the objects standing in it, after material evaluation. Written 2026-12-24. The code:
`materialOverlayCompose.hlsl` (the two passes), `include/surfaceBlend.hlsli` (the blend), `ORGMaterials/OverlaySources.h` (sources,
policies, flags). Which pixels blend, and by how much, is unchanged from [Materials_Blend_Approach_Study.md](Materials_Blend_Approach_Study.md).

## What it does

Both passes are indirect dispatches over pixel lists, not full-screen ones.

1. **Band test** (`ComposeFieldCS`), over the pixels of opted-in objects. It takes the pixel's position from its depth and asks the
   source for its distance. Pixels outside the band stop here: no triangle fetch, no texture, no decode.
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

## What Community Shaders has and we do not yet

All four fit the source's two functions, but the last also needs the object's texture:

- noise on the band's edge;
- a quarter-width band on faces parallel to the ground, so a flat rock is not covered;
- the ground unfolded onto steep faces, where a straight projection stretches it;
- a height blend, by the object's brightness against its local mean.

## Limits

- A source is one slab, mixed by weight. There is no `LayerOver`, so no water film with thickness (W318).
- One normal per base (W319), and noise where a kind must pick (W320).
- Pick has not been judged through a temporal upscaler or the stochastic denoiser.
- Raster only: rays and the path tracer see the object without its blend.
