# Predictable material cost: a study

Status: study, 2026-12-24. Section 6 lists its decisions and where they stand; section 7 is what was done about the layer model and the fold. It asks what it takes for a material's cost to follow a budget, as
Unreal's Substrate does, and whether the slab library's layering math is a sound base for that. The budget planner itself is
[Materials_Fit.md](Materials_Fit.md); the layering model is [Materials_Normal_Form.md](Materials_Normal_Form.md).

## 1. What exists

The compiler already plans every program for three budgets (closures, covers, record bytes): high 4/2/96, medium 2/1/48, low
1/0/36. When this study was written every renderer path ran preset 0, "high", and the other plans were never selected (decision 4 changed that). Substrate's budget is also
closures and bytes, not time (SIGGRAPH 2023 talk, p. 55-64; `r.Substrate.BytesPerPixel`, 80 by default).

## 2. Where three closures spend their time

Full-screen card, a film over a two-lobe haze, 2560x1600, GPU ms. The lower of two launches, except "before" (one launch):

| Shader | Deferred | Stochastic: guide, select, deferred | Path traced |
|---|---|---|---|
| Before | 15.8 | 11.6, 7.8, 14.0 | 19.7 |
| Without extension code in the general deferred class | 13.2 | (not changed), 10.8 | (not changed) |
| Three closures' layering terms written out | 14.1 | 9.3, 6.2, 12.3 | 15.7 |
| Both | 11.2 | 9.3, 6.2, 9.5 | 15.8 |

- The written-out terms (`MaterialsLightingTripleTerms`) are the same values as the general loop's: the GPU test's worst error against
  the CPU reference is 0.00145 before and after, on 204 surfaces that include partly covering layers.
- If each layer simply added its own cost, the card would take about 7.5 ms in deferred.

The rest of the cost of 3 and 4 closures was shader size, not arithmetic a pixel needs: the deferred kernel is at the 256-register
limit and spills. 2026-12-24, the cost cards at the high tier, 2560x1600, GPU ms, one launch each:

| Card | Deferred: before, after | Stochastic guide + select + deferred: before, after |
|---|---|---|
| Two slabs mixed | 3.64, 3.51 | 6.93, 4.04 |
| Three slabs mixed | 11.98, 5.20 | 23.49, 8.72 |
| Four slabs mixed | 28.93, 9.35 | 30.89, 10.75 |
| A coat over two slabs mixed | 12.66, 8.98 | 25.32, 12.39 |
| The same, the metal anisotropic (an extension) | 16.82 in a shader for 4 closures, 13.03 in its own | 20.74, 17.38 |
| One slab | 1.66, 1.66 | 2.34, 2.06 |

"Before" for stochastic already has the first change below. What changed:

- **Transfers before the loop.** Image-based light computes every closure's transfer first, unrolled, and the loop over closures
  selects one (`LightingSurfaceIBL`, `MaterialsLightingImageTransfer`). The triple layer terms compute only the half the pixel's
  layering uses. A surface without layers returns early. The values are the same.
- **No extension code where no pixel has one.** The header says so, so pixels are listed by closures and extensions
  (`slabTileClassify.hlsl` `kLists`), and selection has a class per combination (`StochasticHostSurfaceClass`).
- **The guide uses the stored one-slab projection.** It takes 0.65 ms on every card, where it took 3 to 8. A transmitting pixel, whose projection has no transmission, adds a term for the light from behind (a lobe with a zero guide loses its light). Otherwise the guide only guides:
  shading divides by it and the denoiser multiplies it back. A coat over two mixed slabs, lit by 48 point lights and nothing else
  (`QUALITY_LIGHTS=48`), against noise-free deferred light:

| Guide | One frame: mean pixel error, 99th percentile | 16 frames: the same | Bias, one frame |
|---|---|---|---|
| Full surface | 0.0070, 0.052 | 0.0055, 0.039 | +0.05% |
| One-slab projection | 0.0070, 0.053 | 0.0056, 0.041 | +0.04% |

  The paired ratio (`stochasticLightingPaired`, off by default) needs the exact guide, so it keeps the full surface.

A second pass the same day, on where a layered pixel's remaining time goes. A coat over two mixed slabs, deferred: 8.7 ms; without
covers 4.5; with covers but the interreflection scales set to 1, 6.0; without image-based light's lookups 7.0. What came of it:

- **The averages of the albedo table are a rational function** (`SlabLookupGgxAverage`, and the CPU's
  `LookupGgxAverage` with the same coefficients), within 0.3% of the integral for the energy a lobe loses, which
  the compensation lobe divides by. The gain is in material
  evaluation, which reads them for every fit: 2.23 to 1.75 ms for a coat over two mixed slabs and 2.10 to 1.60 for two coats at high;
  4.13 to 2.99 and 3.06 to 2.29 at low.
- **The albedo table has twice the roughness rows and a finer quadrature** (128 rows, grid 256; baked offline, the same work per
  lookup, 128 KB more). The exact average showed that the lost energy read from the table was up to 0.4% high between rows at
  roughness 0.3 and 3% at 0.1, and its quadrature 40% high at 0.06. The old average had the same bias, which hid part of it. Two
  independent evaluations of fuzz over varnished gold now agree to 0.0002 instead of 0.0009.
- **Selection's importance folds what does not depend on the light** into its closures (`FormSurfaceGuideClosure`). The value is the
  same but for image-based light's cover transmission in place of the one at the closure's normal. Selection under 48 point lights
  went from 7.8 to 6.5 ms, with the noise unchanged; three slabs mixed, from 3.5 to 2.7.
- **The scales that only a cover in the middle needs share one call site** (`MaterialsLightingTripleTerms`). Deferred: 8.8 to 8.0 ms for
  a coat over a mix, 10.8 to 10.1 for two coats. Stochastic's total: 14.7 to 13.3 for two coats, 11.1 to 11.5 for a coat over a mix.

Measured and not taken:

- The directional albedo table (two bilinear reads a closure and light) replaced by free arithmetic: about 0.2 ms a closure at most.

The other passes over the screen are small: under 48 lights, classifying tiles takes 0.09 ms, listing a material's pixels 0.15, the
material histogram 0.08 (`QUALITY_PASSES=1` logs every pass). They sort pixels by what is visible, which no compiler knows.

A third pass moved work into the compiler. Material evaluation in ms, full screen at 2560x1600:

| Card | Tier | Before | Zero emission static | Fit baked |
|---|---|---|---|---|
| Coat over two mixed slabs | low | 3.98 | 2.53 | 0.80 |
| Two coats | low | 2.95 | 1.99 | 0.80 |
| Three slabs mixed | low | | 1.67 | 0.91 |
| Coat over two mixed slabs | high | 2.25 | 1.39 | (no fit) |
| Two coats | high | 2.04 | 1.43 | (no fit) |
| One slab | any | 0.79 | 0.78 | (no fit) |

- **An emission of exactly 0 is static.** The kernel folded every closure's emission through its covers behind a branch on the emission.
  The branch was never taken, but it kept the whole form alive in registers.
- **A fit fed only by constants is the compiler's** (Materials_Fit.md section 8). It then costs what one slab costs.
- **One closure with an F90 of its own has its own lighting class.** The guide targets hold a slab whose F90 follows from its F0; a merge
  solves F90 for the energy at grazing angles, so its slab is a stored record, and was lit by the shader sized for two closures. Three
  slabs mixed at low: deferred 3.1 to 2.7 ms, stochastic 3.4 to 2.7 (one simple slab: 1.8 and 1.9).
- **Evaluation stores the interreflection scales** (storage layout 13, Materials_Storage_Layout.md section 5.7). They depend on the material
  alone, but every lighting pass computed them. The code they need costs lighting more in registers than in work. At high, ms:

| Card | Evaluation | Deferred | Stochastic, total |
|---|---|---|---|
| Coat over two mixed slabs | 1.39 to 1.67 | 7.9 to 6.4 | 11.6 to 8.2 |
| Two coats | 1.43 to 1.90 | 10.2 to 7.4 | 13.6 to 8.9 |
| Anisotropic coat over a mix | 1.75 to 1.97 | 12.5 to 11.4 | 16.1 to 14.5 |

- Tried without a gain: fixing the stored tree's shape and normal bases when no weight can be 0 (evaluation unchanged, 1.42).

## 3. Layering: a linear form is accurate enough

The exact form sums over every combination of present covers: 1, 3, 7 and 15 terms for one to four closures. The alternative keeps
one scale per (closure, cover) pair and multiplies along the chain, so the pairs number 0, 1, 3 and 6. Relative response error
against the exact sum, 200 random surfaces per row, median / 95th percentile / worst:

| Surfaces | One scale per pair | One scale per cover (mean field) |
|---|---|---|
| 3 closures, full covers | 0 / 0 / 0 | 0 / 0.026 / 0.256 |
| 3 closures, partial covers | 0 / 0.011 / 0.089 | 0 / 0.016 / 0.089 |
| 4 closures, full covers | 0 / 0 / 0.026 | 0 / 0.030 / 0.196 |
| 4 closures, partial covers | 0 / 0.027 / 0.309 | 0.001 / 0.048 / 0.308 |

Three closures no longer need it: written out, they are exact. It is a candidate for four. The worst cases are partial covers under
other covers; the compiler knows a program's shape, so it can keep the exact sum for those.

## 4. The layer model against a random walk

Reference: light walked through a rough dielectric interface (IOR 1.5) over a base, with every bounce between them. Directions a
microfacet blocks are drawn again, so no energy is lost there. This is a check of size, not a published reference.

**Blur.** Perceptual roughness of a metal seen through a clear coat, view along the normal (from the median slope of the lobe):

| Coat, base roughness | Random walk | `Layer` before section 7 | OpenPBR's formula |
|---|---|---|---|
| 0.1, 0.1 | 0.130 | 0.100 | 0.114 |
| 0.1, 0.3 | 0.367 | 0.300 | 0.301 |
| 0.5, 0.1 | 0.324 | 0.100 | 0.452 |
| 0.5, 0.3 | 0.432 | 0.300 | 0.472 |
| 0.7, 0.1 | 0.416 | 0.100 | 0.633 |
| 0.7, 0.6 | 0.628 | 0.600 | 0.734 |

- `Layer` does not blur what lies beneath. The OpenPBR and Standard Surface conversions apply their own formula; other graphs get none.
- OpenPBR's formula blurs smooth bases under rough coats too much, by this measure. It is still what OpenPBR specifies.
- For small angles, refraction gives `a^2 = n^2 a_base^2 + (n - 1)^2 / 2 a_coat^2` (a = roughness squared). It matches the walk on smooth
  bases (0.30 and 0.42 for the 0.5 and 0.7 coats over 0.1) and overshoots on rough ones (0.75 against 0.63 for the 0.7 coat over 0.6), where total
  internal reflection cuts the lobe. It would need a cap.

**Energy.** Directional albedo, random walk / `Layer` before section 7:

| Coat over base | View cosine 1 | 0.5 | 0.2 |
|---|---|---|---|
| Clear 0.1 over white 0.9 | 0.793 / 0.790 | 0.804 / 0.796 | 0.857 / 0.858 |
| Clear 0.1 over grey 0.2 | 0.128 / 0.128 | 0.172 / 0.155 | 0.398 / 0.412 |
| Tinted 0.1 over white 0.9 | 0.316 / 0.318 | 0.337 / 0.327 | 0.514 / 0.528 |
| Clear 0.1 over metal 0.9 | 0.880 / 0.934 | 0.805 / 0.892 | 0.804 / 0.829 |
| Tinted 0.1 over metal 0.9 | 0.553 / 0.582 | 0.436 / 0.525 | 0.519 / 0.608 |
| Clear 0.5 over metal 0.9 | 0.875 / 0.911 | 0.803 / 0.895 | 0.785 / 0.880 |

Diffuse bases agree within 4%, except grey at an oblique view (10% dark). **Coated metals are 3 to 20% too bright.** At the normal, a simple
series for a smooth coat gives 0.900 where `Layer` gives 0.934. The likely cause is that light returned from a metal is given the
coat's average reflectance over all directions, not the reflectance at the angle it arrives. Section 7 confirms it.

## 5. The fold is the weak rule

Folding a cover into its base (needed for the low tier, and for the medium one when merges are not enough), against the best single slab
an optimiser found. Each cell: largest albedo error, filtered response error.

| Surface | Today's rule | Top's roughness | Best single slab |
|---|---|---|---|
| Gloss coat over dielectric | 0.40, 0.43 | 0.03, 0.17 | 0.03, 0.10 |
| Gloss coat over metal | 0.35, 0.23 | 0.46, 0.80 | 0.09, 0.24 |
| Rough coat over metal | 0.40, 0.15 | 0.25, 0.42 | 0.06, 0.05 |
| Half gloss coat over dielectric | 0.23, 0.19 | 0.21, 0.17 | 0.02, 0.08 |
| Half gloss coat over metal | 0.17, 0.11 | 0.19, 0.28 | 0.04, 0.10 |
| Water over rough soil | 0.58, 0.55 | 0.17, 0.24 | 0.09, 0.13 |
| Coat over coat over dielectric | 0.45, 0.55 | 0.08, 0.51 | 0.09, 0.27 |
| Coat over white and dark metal | 0.31, 0.39 | 0.02, 0.26 | 0.05, 0.15 |

One slab can stand in for these surfaces much better than it does. The two causes visible in the fitted parameters:

- **Roughness.** Over a dielectric the best slab keeps the coat's sharp highlight (0.09 for a 0.1 coat); today's rule averages it
  away (0.40). Over a metal the base's roughness is right. The rule should follow the lobe that dominates.
- **F90 over metals.** The rule lowers it to 0 to 0.64 to match the average albedo, which darkens grazing views. The best is 0.65 to 1.

The surfaces are grey and the optimiser weighs filtered response and albedo equally, so this is a bound to aim at, not a rule.

## 6. Decisions

1. **Fold rule.** Replace it with one that follows the dominant specular lobe and keeps F90 high. **Done (section 7), CPU and GPU.**
2. **Coated metals' energy.** Correct the return reflectance. **Done (section 7).** It darkens every coated metal in every tier.
3. **Blur under rough coats in `Layer`.** **Done (section 7)** for graphs that do not bring their own rule.
4. **Tiers.** A global setting (default high) and a per-material override. The path traced reference always runs high. A cap of two means
   the three- and four-closure passes are never dispatched. **Done:** [Materials_Fit.md](Materials_Fit.md) section 8; costs in section 8 here.
5. **Cost model.** Measured cost per closure, cover and extension, so that the planner takes the plan of least error under a cost cap,
   not under a closure count. After 1 and 4.

A cap bounds the cost of a pixel, not of a frame: that also depends on how much of the screen is covered.

## 7. The corrections

**Energy (done, every tier).** A sharp lobe from a specular base leaves the coat by the way it came. A rough one sends part of its light past
the critical angle; that part is trapped, meets the base again and is absorbed a little each time. `CoverInterreflection` now takes the
share a specular lobe loses this way from its roughness (formulas and limits: `SlabCompose.h`). The constants are fitted to the walk on
245 cases. On 96 others, the error in the share of light that leaves, relative to the base's albedo, is (mean / worst):

| Base albedo | Before | Now |
|---|---|---|
| 0.95 | 0.05 / 0.17 | 0.015 / 0.05 |
| 0.8 | 0.15 / 0.43 | 0.03 / 0.11 |
| 0.5 | 0.24 / 0.61 | 0.04 / 0.14 |

Directional albedo, random walk / `Layer` now (base roughness as authored; `Layer` blurs it as below):

| Coat over base | View cosine 1 | 0.5 | 0.2 |
|---|---|---|---|
| Clear 0.1 over metal 0.9, roughness 0.3 | 0.880 / 0.874 | 0.805 / 0.833 | 0.804 / 0.828 |
| Tinted 0.1 over metal 0.9, roughness 0.3 | 0.553 / 0.470 | 0.436 / 0.432 | 0.519 / 0.571 |
| Clear 0.5 over metal 0.9, roughness 0.3 | 0.875 / 0.836 | 0.803 / 0.823 | 0.785 / 0.830 |
| Clear 0.1 over metal 0.5, roughness 0.3 | 0.489 / 0.428 | 0.421 / 0.429 | 0.520 / 0.594 |
| Clear 0.1 over metal 0.9, roughness 0.6 | 0.799 / 0.735 | 0.781 / 0.734 | 0.835 / 0.816 |
| Clear 0.1 over metal 0.5, roughness 0.6 | 0.356 / 0.271 | 0.344 / 0.293 | 0.514 / 0.520 |

**What is left is the angle.** The mean over views is right, but `g` is one number per cover and closure, so the model is too dark along the
normal (15% for the tinted coat, which the old model had 5% too bright; 24% for the dark rough metal) and too bright at grazing
views. Over the three rows section 4 also has, the mean error is 5%, from 10%. Closing it needs a factor per light direction that stays
reciprocal, which costs time in every lighting loop. The diffuse lobe of a dielectric base keeps its old factor, but its specular lobe takes
the new one: a clear coat over a white dielectric returns 1.000 to 1.002 of the light on average, 1.009 along the normal and 0.968 at a view
cosine of 0.1.

**Cost** (full-screen cards, ms, before / now): the three-closure card's deferred pass 14.1 / 14.1; its stochastic guide 9.3 / 10.4, which sums
a third quantity over each cover's closures; select 6.2 / 6.4; stochastic deferred 12.3 / 12.6; path traced 15.7 / 16.1. The two-closure haze
card's deferred pass is unchanged at 4.1.

**Blur (done, every tier).** `orgm_layer` now blurs what lies beneath a refracting top. The model, its limits and its rules are in
`Graph/LayerRoughening.h`. It is applied once per pixel, before the form is stored, so records and lighting loops do not change.

- Against the walk's own roughness, held out: mean error 0.03, worst 0.08. Without a blur 0.14 and 0.51; with OpenPBR's formula 0.08 and 0.23.
- That roughness is an average over views. Along the normal, a rough base is blurred too much (0.70 against 0.61 for a 0.1 coat over 0.6).
- The input `roughening` (0 to 1, default 1) controls it and is fixed at compile time: 0 generates no code. OpenPBR and Standard Surface coats
  set 0, because their base brings its own formula. The glTF and UsdPreviewSurface clearcoats set 0, because those standards have none.
- A top laid over a surface at run time (`LayerOver`) does not blur it (W316).

**Fold rule (done, every tier that folds).** `FoldCover` fits one slab to the covered and uncovered parts together: the roughness
follows the lobe that shows, light a broader lobe spreads goes to the diffuse lobe, and F0 and F90 match the average and a grazing albedo
(Materials_Fit.md section 2). On 96 random surfaces a family that it was not fitted to:

| Surfaces | Rule | Albedo error, mean / 95% | Filtered error, mean / 95% |
|---|---|---|---|
| grey | EnergyWeighted | 0.168 / 0.536 | 0.214 / 0.703 |
| grey | TopRoughness | 0.118 / 0.421 | 0.284 / 1.047 |
| grey | DominantLobe | 0.062 / 0.180 | 0.079 / 0.231 |
| grey | DominantLobe, first 16 | 0.073 / 0.248 | 0.073 / 0.183 |
| grey | best slab, first 16 | 0.029 / 0.099 | 0.064 / 0.150 |
| colour | EnergyWeighted | 0.243 / 0.583 | 0.269 / 0.849 |
| colour | TopRoughness | 0.218 / 0.628 | 0.356 / 1.228 |
| colour | DominantLobe | 0.095 / 0.237 | 0.127 / 0.405 |
| stack | EnergyWeighted | 0.369 / 0.675 | 0.480 / 1.155 |
| stack | TopRoughness | 0.261 / 0.501 | 0.394 / 0.921 |
| stack | DominantLobe | 0.119 / 0.238 | 0.228 / 0.511 |
| mix | EnergyWeighted | 0.236 / 0.535 | 0.390 / 0.971 |
| mix | TopRoughness | 0.201 / 0.476 | 0.400 / 0.934 |
| mix | DominantLobe | 0.110 / 0.238 | 0.231 / 0.665 |
| mix | DominantLobe, and the merges too | 0.108 / 0.219 | 0.185 / 0.505 |
| fuzz | EnergyWeighted | 0.253 / 0.617 | 0.251 / 0.843 |
| fuzz | TopRoughness | 0.280 / 0.592 | 0.557 / 1.624 |
| fuzz | DominantLobe | 0.180 / 0.397 | 0.126 / 0.297 |
| blend (a mix, no coat) | merge AreaRoughness | 0.067 / 0.217 | 0.260 / 0.992 |
| blend (a mix, no coat) | merge DominantLobe | 0.037 / 0.096 | 0.072 / 0.272 |

- `EnergyWeighted` was the rule until 2026-12-24. The new one has the lower mean error in all five families, 1.4 to 3.1 times lower in
  albedo.
- The constants were fitted on grey surfaces. Fitting them again on all five families gains 1.5% and trades albedo for highlight error, so
  they stay.
- Fuzz stays the worst in albedo: one GGX lobe cannot follow it at grazing views. Registered kinds fold through `ToSlab` as before and were
  not measured.
- **`Merge` follows the same rule now** (last rows): it had the same fault, a rough paint blurring the metal it is mixed with.
- Section 5's table was measured with the old rule, before the corrections above.

The programs are kept in the Materials module: `SlabCore/studies` (`SlabFoldStudy`, `SlabLayerStudy`, and a README with these results).

## 8. The tiers, measured

(Before the cost cap of section 9, and without the evaluation pass, whose fit costs section 9 has.)

Full-screen cards, 2560x1600, GPU ms, 2026-12-24 (high: one launch; medium and low: the lower of two):

| Card, tier | Deferred | Stochastic: guide, select, deferred | Path traced (always high) |
|---|---|---|---|
| One slab, high | 1.83 | 0.90, 0.69, 0.70 | 7.8 |
| One slab, medium / low | 1.84 / 1.64 | 0.90, 0.70, 0.70 | 7.9 |
| Three closures, high | 13.6 | 10.0, 6.1, 12.2 | 15.5 |
| Three closures, medium / low | 3.10 / 2.90 | 2.5, 1.2, 1.7 | 15.5 |

One slab has the same program at every tier. The three-closure card (a film over a two-lobe haze) costs the same at medium and low
because its film's record passes medium's 48 bytes: both plans leave one closure, with an albedo error of 0.54 and 0.53. The cap
holds the cost; for this material the image pays for it.

`quality-tiers` (coated paint and copper) against path tracing, mean error of the floor: high 0.061, medium 0.116, low 0.092 (0.246
and 0.207 before the merge followed the dominant lobe, D265). Medium keeps two closures there and is still a little worse than low. On
random surfaces of the same shape it is the other way around, 0.09 against 0.23 (section 9).

## 9. The planner: what to gain

`SlabPlanStudy` scores every plan of nine shapes on 32 random surfaces each (error: albedo plus filtered light). A plan is one for all
of a program's instances, so its mean error is what counts.

- **The order of the operations is already right.** The planner's fixed order (nearest merges first, then folds from the inside) is the plan of
  least mean error in 18 of 22 cases, and within 4% of it in the other four. A search by error would gain nothing there.
- **The number of closures kept is what matters.** Three closures to two: 0.08 to 0.16. Three to one: 0.20 to 0.53. Four to three: 0.04
  to 0.10.
- **The values would help a little.** Choosing per surface gains a further 0 to 0.06, but instances of one program share one plan.

So the planner needs a better place to stop, not a better order: a cost cap beside the closure count.

**What a shape costs.** Full-screen cards, 2560x1600, high, GPU ms, 2026-12-24, one launch each. The last column is deferred plus the stochastic
passes, over one slab's:

| Card | Evaluation | Deferred | Stochastic: guide, select, deferred | Lighting over one slab |
|---|---|---|---|---|
| one slab | 0.79 | 1.77 | 0.89, 0.69, 0.70 | 1 |
| one slab with a glint | 1.11 | 3.26 | 2.91, 1.36, 1.74 | 2.3 |
| two mixed | 1.02 | 3.64 | 3.12, 1.48, 1.98 | 2.5 |
| three mixed | 1.23 | 11.98 | 8.57, 5.20, 9.76 | 8.8 |
| four mixed | 1.43 | 28.93 | 1.96, 9.02, 20.88 | 15.0 |
| coat over one | 1.39 | 4.53 | 3.62, 1.91, 2.40 | 3.1 |
| coat over one with a glint | 1.56 | 6.93 | 4.14, 2.06, 3.60 | 4.1 |
| film over one | 1.37 | 5.07 | 3.83, 2.13, 2.90 | 3.4 |
| fuzz over one | 1.09 | 5.38 | 3.36, 1.71, 2.64 | 3.2 |
| coat over two mixed | 2.19 | 12.62 | 9.12, 5.56, 11.05 | 9.5 |
| two coats over one | 2.03 | 14.04 | 9.85, 6.05, 12.36 | 10.4 |
| coat over three mixed | 2.65 | 31.82 | 1.97, 8.90, 24.96 | 16.7 |

- **The closure count decides, and not linearly.** Three and four closures cost far more than three and four times one. That is not
  their work (section 2), so it can be won back.
- **The record's bytes cost next to nothing.** Medium's 48-byte cap merged closures away to save 0.05 ms.

**The same after the lighting work** (fewer spills, a one-closure class, layer scales stored in the record; 2026-12-24, one launch each):

| Card | Evaluation | Deferred | Stochastic: guide, select, deferred | Lighting over one slab |
|---|---|---|---|---|
| one slab | 0.78 | 1.83 | 0.62, 0.76, 0.54 | 1 |
| one slab with a glint | 1.12 | 3.27 | 0.64, 1.44, 1.77 | 1.9 |
| two mixed | 1.00 | 3.38 | 0.65, 1.51, 1.92 | 2.0 |
| three mixed | 1.26 | 5.32 | 0.64, 2.67, 3.32 | 3.2 |
| four mixed | 1.67 | 8.57 | 0.65, 2.92, 6.20 | 4.9 |
| coat over one | 1.12 | 3.97 | 0.65, 1.69, 2.19 | 2.3 |
| coat over one with a glint | 1.56 | 5.70 | 0.64, 1.91, 3.06 | 3.0 |
| film over one | 1.21 | 4.49 | 0.66, 1.86, 2.81 | 2.6 |
| fuzz over one | 1.17 | 5.23 | 0.66, 1.72, 2.67 | 2.8 |
| coat over two mixed | 1.68 | 6.56 | 0.66, 3.58, 3.88 | 3.9 |
| coat over two mixed, anisotropic | 1.98 | 11.43 | 0.67, 4.53, 9.60 | 7.0 |
| two coats over one | 1.91 | 7.62 | 0.66, 3.87, 4.25 | 4.4 |
| coat over three mixed | 2.31 | 13.44 | 0.66, 4.55, 10.64 | 7.8 |

Mixed closures now cost about what their number says. A Layer over three closures and an extension on three are what is left above that.
Four closures store each state's whole factor: coat over three mixed was 23.2 ms deferred and 28.8 in select and deferred without it.
`FitCostModel` has these numbers, by closure count since one price per cover or extension no longer fits.

**Done:** Medium caps the cost (Materials_Fit.md section 8) and its bytes at high's 96. A film's record
is 8 bytes, not 32. Medium now keeps two closures of the film over the haze: deferred 5.1 ms, against 13.8 at high.

**What the fit itself costs**, evaluation ms over the unfitted card:

| Plan | Before | Now |
|---|---|---|
| one merge (coat over two mixed, medium) | | +0.5 |
| one fold (coat over one, low) | +5.4 | +0.9 |
| two folds (two coats, low) | +7.9 | +1.5 |
| two folds and a merge (coat over two mixed, low) | +11.6 | +2.1 |

(The last two rows' "before" already has the four-point rule; "now" is over the same card with folds that do nothing.)

- **The structure moved into the compiler** (D266, fixed). The shader used to walk the layer tree per pixel to find what each operation
  touches. The compiler now writes the steps with fixed closure ids: evaluation 13.8 to 5.1 ms for the coat over two mixed, 10.0 to
  3.8 for two coats.
- **The average takes two views, not four.** One is the grazing view the match samples anyway; the other makes the pair exact for
  quadratics; the result is scaled by the base's known average. Errors are as before (SlabCore/studies/README.md). Evaluation: 5.1 to
  4.1 ms and 3.8 to 3.1 ms.
- **Precomputing the coat's half of a fold is not worth it**: with all of a coat's own values as constants, a fold gets 0.1 ms faster.
  The cost is the lookups of the closure beneath, which texture inputs change per pixel.

## 10. A fitted rule instead of a network

The published neural BRDFs replace the reflectance or its parameters by a network (SlabCore/studies/README.md, `SlabShapeStudy`). What fits this library is smaller:
the rule keeps the energy, and a fit adjusts only its two decisions about shape. Three things were measured (2026-12-24):

- **The room.** The best decisions for each surface cut the error of a fold or merge by 21 to 34%.
- **The form.** A linear formula cuts it by 10% for a coat and 9% for a merge on surfaces it was not fitted to; a network of 402 numbers by 15 and
  14%. So the formula is in use, and there is no network. It is two dot products, under 0.1 ms on a full screen. A fuzz's fold keeps the plain rule.
- **What it is judged by.** A first fit, judged by total light and broad lights only, gained more on average and made the gate's coated floor twice
  as wrong under the sun. The errors now include a small light, and a surface that gets worse counts more than one that gets better.
- **The rest.** The best slab of all, which only a search per surface or texel finds, cuts a coat's error by 39%, without the small light. With it the
  gate's floor has 7% to gain, so the compiler does not search.

At the 95th percentile a coat over a mix went from 0.489 to 0.345 in filtered light, and from 0.549 to 0.509 under a small light.

## 11. Inputs, and the general decode

Full-screen glTF cards with real textures (2026-12-25; 2560x1600, tier high, deferred with shadow maps, averaged GPU ms). A program graph bound
by a script samples procedural stand-ins, so such a card does not measure texturing.

| Evaluation of | ms |
|---|---|
| A slab of constants | 0.73 to 0.76 |
| The same with a colour map / colour and roughness maps / a normal map alone | 1.15 / 1.23 / 1.36 |
| A slab with all three | 1.59, now 1.28 |
| That and a clearcoat with three maps | 2.14, now 1.90 |

- **A UV set is decoded once per sample.** The coordinate, the tangent, the bitangent and the streaming footprint each decoded it from the
  meshlet: that was the difference above. The host's sample now carries UV set 0, and a program that does not read it does not compile it.
- **The texture reads are 0.27 ms of the slab**, and what is left of its inputs is about as much.
- **Not worth changing**: the tests around each sample (procedural, missing, outside under a constant address mode) cost under 1%, and the
  footprint report nothing that shows.
- **Lighting's three-closure decode has a closed form**, as the two-closure one: three closures have two tree shapes, and one bit says which.
  A slab under a clearcoat and a sheen: 6.8 to 6.25 ms. Only a shader that takes four closures parses the tree code.
- **Constant rows load where they are first read**, and a three-closure program whose first closure alone covers leaves a layer scale case out.
  Fewer registers stay live (128 to 96 on a coat over a mix), which gives layered programs up to a quarter of their time and a plain slab nothing.

## 12. Image-based light

Lighting's parts by leaving them out (2026-12-25; the cards of section 11, deferred with shadow maps, averaged GPU ms):

| Card | Sun shadow lookup | Direct light | Image-based light | The rest |
|---|---|---|---|---|
| A slab of constants | 0.31 | 0.45 | 0.50 | 0.07 |
| A slab with three maps | 1.14 | 0.43 | 0.48 | 0.16 |
| That and a clearcoat | 0.96 | 0.83 | 1.21 | 0.55 |
| A clearcoat and a sheen over a slab | 1.46 | 1.34 | 2.47 | 0.98 |

- **A normal map costs lighting next to nothing itself**: what it adds is the sun's shadow lookup, on pixels a flat card did not make it for.
- **A sheen's tap has a closed form.** Its direction needs no unit length and its density is the cosine's times aInv^2 |p|^3. The same taps.
- **A cover's mean transmission has one too**: 1 - E_avg for a fuzz, (1 - E_avg) T^k for a dielectric, in place of four table reads and
  powers (`CoverMeanTransmission` in SlabSurfaceTests holds the error: 0.003 for a tinted coat from IOR 1.4 up, 0.009 from 1.1, 0.0001 for a clear coat or a fuzz).
- **BasicRenderer's lighting filters the tables with a sampler** (`SLAB_TABLE_SAMPLER`), one instruction for four loads. Evaluation, the path
  tracer and the tests keep the loads: it gains evaluation nothing.
- **A Lambertian reads no Oren-Nayar table**: its value there is 1.
- Together: 6.25 to 5.48 ms on the three layers (19% fewer instructions), 4.26 to 4.07 on the clearcoat, 1% on the single slabs.
- **Not worth it**: skipping the diffuse of a closure that has none (nothing), and one sheen tap for eight (a further 0.6 ms, for
  an environment taken from one direction; its images were not compared).

**Measuring**: the driver compiles one shader in one of several ways per launch (here 154 or 160 registers, 3.55 to 4.42 ms, each steady to
0.01 ms within its launch). Compare several launches a side, interleaved, not one of each.

## 13. Not covered

Separate normals per layer, registered kinds' folds, anisotropy, and coats of another IOR. The published papers
(Belcour 2018; Weier and Belcour 2020; Guo et al. 2018) were used for what they track, not reimplemented for comparison.
