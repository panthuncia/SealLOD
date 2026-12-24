# Predictable material cost: a study

Status: study, 2026-12-24. Section 6 lists the decisions it needs. It asks what it takes for a material's cost to follow a budget, as
Unreal's Substrate does, and whether the slab library's layering math is a sound base for that. The budget planner itself is
[Materials_Fit.md](Materials_Fit.md); the layering model is [Materials_Normal_Form.md](Materials_Normal_Form.md).

## 1. What exists

The compiler already plans every program for three budgets (closures, covers, record bytes): high 4/2/96, medium 2/1/48, low
1/0/36. Every renderer path runs preset 0, "high". The other plans are generated and never selected. Substrate's budget is also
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
- If each layer simply added its own cost, the card would take about 7.5 ms in deferred. Where the remaining 3.7 ms goes is not measured.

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

| Coat, base roughness | Random walk | `Layer` today | OpenPBR's formula |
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

**Energy.** Directional albedo, random walk / `Layer`:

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
coat's average reflectance over all directions, not the reflectance at the angle it arrives. That is not yet confirmed by a fix.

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

1. **Fold rule.** Replace it with one that follows the dominant specular lobe and keeps F90 high. It must stay continuous in the weights and
   keep coverage and transmittance (Materials_Fit.md section 2). Recommended; it changes only fitted surfaces.
2. **Coated metals' energy.** Correct the return reflectance. Recommended, but it darkens every coated metal in every tier, so it needs
   its own image review.
3. **Blur under rough coats in `Layer`.** Recommended for graphs that do not bring their own rule; OpenPBR and Standard Surface keep theirs.
4. **Tiers.** A global setting (default high) and a per-material override. The path traced reference always runs high. A cap of two means
   the three- and four-closure passes are never dispatched.
5. **Cost model.** Measured cost per closure, cover and extension, so that the planner takes the plan of least error under a cost cap,
   not under a closure count. After 1 and 4.

A cap bounds the cost of a pixel, not of a frame: that also depends on how much of the screen is covered.

## 7. Not covered

Coloured layers, separate normals per layer, fuzz, registered kinds' folds, anisotropy, and coats of another IOR. The published papers
(Belcour 2018; Weier and Belcour 2020; Guo et al. 2018) were used for what they track, not reimplemented for comparison.
