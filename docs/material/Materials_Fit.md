# The budget fit

Status: normative for OP2 where marked **settled**, 2026-12-08. It settles [overhaul plan](Materials_Overhaul_Plan.md)
§16 items 9 and 10, and refines §6.4, §7.1 and OD19. It gives the evidence for OD5 (section 8). Section 11 lists the
plan changes. It works on the [normal form](Materials_Normal_Form.md) and uses its terms.

The CPU prototype (f64) is `Plugins/Materials/SlabCore/{include/SlabCore/SlabFit.h, src/SlabFit.cpp}`. The proof is
`SlabFitTests` (about 22 s). It prints every table in this document.

## 1. Terms

- **Budget.** Closures, covers (closures that lie in some `Layer`'s top) and record bytes (OD5).
- **Mix cluster.** The leaves and `Layer` units reached from one node through `Mix` splits only. Its members are
  exclusive alternatives with the same chain of covers. Reordering a cluster is exact (a `Mix` tree is associative).
  This generalises §6.4's "same cover chain".
- **Node ids.** Closure `i` is node `i`; split `s` is node `closures + s`. Ids are stable while a plan runs.
- **Shape.** The closure kinds, the medium flags, the split kinds and the paths. Never a weight value.

## 2. Leaf rules (settled)

Every rule keeps coverage `C` and the occupied transmittance `U = C·T` at normal incidence exactly. Every rule returns
the other input unchanged when one weight is 0 (a branch), and is continuous in the weights. Emission is not touched:
it is folded before the fit (normal form N8).

**`Merge(a, b, wa, wb)`**, `a` and `b` in one Mix cluster. The result has weight `wa + wb` and `a`'s path.

1. Different kinds: `ToSlab` each, then as Slab.
2. Slab + Slab: the two specular lobes become one by the rule `Fold` uses (its four steps below, `MergeRule::DominantLobe`, the
   default and the only rule the GPU has), with `E_a` and `E_b` the inputs' own specular averages (before `ToSlab`) times their
   share of the area. So a rough paint does not blur the copper it is mixed with. The averages of specular and diffuse
   light together are the area-weighted means of the inputs'.
3. Until 2026-12-24 the roughness was the area mean of `α² = r⁴` and F0 the area mean, with F90 solved for the average
   (`MergeRule::AreaRoughness`, kept on the CPU for comparison). On mixes of two coloured bases the filtered error fell from 0.260 to
   0.072 and the albedo error from 0.067 to 0.037 (`SlabCore/studies/README.md`).
4. Fuzz + Fuzz: roughness by bisection so the normal-incidence albedo `A(1)` of the reciprocal sheen is the mean (so
   `U` is kept, `T = 1 - A`; `A(1)` is monotone in roughness, which the test checks). Then the colour that matches the mean average albedo.
5. Medium flag: the OR of the inputs. Leaf transmittance: the area-weighted mean, set by crossing the medium over the
   closure's crossing distance (1 m when it has none).

`Merge` is bitwise symmetric.

**`ToSlab(c)`.** The identity for Slab. Otherwise, through the kind interface:

- roughness from the kind's `Shape`;
- F0 and F90 solved so the specular albedo matches at normal incidence and in the hemispherical average;
- the diffuse albedo matches at normal incidence, capped so the diffuse average does not exceed the kind's average
  (a kind brighter at normal incidence than on average would otherwise gain energy).

F0 and F90 come from a quadratic; both CPU and GPU use the cancellation-free root `-2c / (b + sqrt(b² - 4ac))`: the textbook form cancels in float and lost every digit of the F0 roots.

A Fuzz becomes a clear medium slab (`T = 1`), so as a cover it transmits what the fuzz did at normal incidence.
Registered kinds go through `FromBase`, then the same.

**`Fold(L)`**, `L` a `Layer` whose top is one closure `t`.

- If `L`'s bottom is itself a `Layer`, rotate first: `Layer(t, Layer(T, B)) → Layer(Layer(t, T), B)`. This is exact
  when the inner layer is fully present; otherwise it is the independence approximation.
- `t` then folds into every leaf `b` of the bottom cluster. Each `b` becomes `FoldCover`: an area-weighted merge of three
  states:
  - `t` over `b`;
  - `b` alone;
  - its share of `t` alone. The share is `1/n` over the `n` base leaves. It is shape-only by design.
- One slab is fitted to the three states at once (`FoldRule::DominantLobe`, the default and the only rule the GPU has). `E_t` and
  `E_b` are the specular averages of the top and of the base as seen from outside, summed over the states by area. The base's
  is `g_s ∫ τ² E_b,spec 2μ dμ` where `t` covers it. The diffuse averages are summed likewise (`g_d τ̄ ∫ τ D_b 2μ dμ` where covered).
  1. **Roughness**: the log-mean of the two, each weighted by `(E_i / (α_i + 0.075))²`, the square of the lobe's brightness at
     its peak. So it follows the lobe that shows.
  2. **Spread light**: a lobe broader than the result keeps `(α + 0.36) / (α_i + 0.36)` of `E_i`. The rest goes to the diffuse
     average.
     Both decisions are then adjusted by fitted terms (`kLobeShapeTerms`): the smoother lobe's weight in step 1 times `e^x` and the kept
     part in step 2 to the power `e^y`, with `x` and `y` linear in the two roughnesses, that weight, the diffuse part of the energy, and how
     much more the rough lobe rises at grazing views. A coat's fold and a merge each have their own terms; a fuzz's are zero. They change
     no energy, since steps 3 and 4 solve it, and nothing where one lobe is absent or both are equally rough.
  3. **F0 and F90**: solved together, for the specular average and for the specular albedo at μ = 0.2.
  4. **Diffuse albedo**: solved for the diffuse average.
- Emission and transmittance are area means, so `U` is kept. The covered base's emission carries the cover's `g`.
- An opaque top gives `t`; a top of weight 0 gives `b`.
- The CPU keeps two older rules for comparison (`FoldRule::EnergyWeighted`, the default until 2026-12-24, and `TopRoughness`).
  The constants and how they were measured: `SlabCore/studies/README.md` in the Materials module.

**`Sink(s, L)`**, a leaf `s` and a `Layer` `L` of one Mix cluster. `s` moves into `L`'s bottom under a new `Mix`. It
keeps every absolute weight and dilutes the top's presence fraction. It is exact at both endpoints. It is used only by
overlay plans.

**Rules the normal form cannot carry yet** (the rule is settled, but its storage is not):

- **Normals.** `n = normalize(wa na + wb nb)`. The lost variance widens α² by `2(1 − |m|)/|m|`, with `m` the
  area-weighted mean normal (Toksvig).
- **Glint.** The strength `S' = 1 + s(S − 1)` keeps the mean at 1. A merge keeps a glint if either input has one, with
  the area-weighted strength. The lattice is not merged: the context is the first glinty input's. The variant payload
  needs a strength field (open).

## 3. Albedo bounds (settled, measured)

These are 200 random pairs per row. Average albedos are at or below the mean by construction (excess below 1e-12). The
directional albedo can exceed the weighted mean, because matching the average moves the lobe shape. These are the
"tested bound" that §7.1's energy property asks for.

| Pair | Directional, max above the weighted mean | Average, max above the mean | Normal incidence, max \|difference\| |
|---|---|---|---|
| dielectric + dielectric | 0.1202 | 1.8e-15 | 0.0143 |
| dielectric + metal | 0.0550 | 1.6e-15 | 0.0186 |
| metal + metal | 0.0213 | 1.4e-15 | 0.0213 |
| coat + coat | 0.0310 | 1.7e-15 | 0.0078 |
| dielectric + coat (opaque + medium) | 0.0871 | 1.8e-15 | 0.0126 |
| fuzz + fuzz | 0.1274 | 2.8e-17 | 0.0412 |
| fuzz + coat (ToSlab) | 0.1059 | 1.7e-15 | 0.1059 |
| fuzz + dielectric (ToSlab) | 0.1051 | 2.0e-15 | 0.1032 |

For `ToSlab(fuzz)` over 100 random fuzzes, the normal-incidence difference is 2.6e-5. Its average is not above the
fuzz's, and its directional albedo is at most 0.0077 above.

## 4. Plans (settled)

A **fit plan** is compile-time data: a list of `FitOp {kind, first, second, cost}` on node ids. It depends only on the
shape and the budget. `PlanFit` never reads a weight value. Flattening for planning uses `FlattenStructure`: it keeps
closures and splits of weight 0, so a program has one shape. The test checks that plans are identical at weights 0, 0.01,
0.3, 0.99 and 1. The GPU executes the plan; it does not choose.

**Generic heuristic.** While over budget, take the candidate with the smallest key:

```
(−reduces, cost class, −depth, tree distance, first id, second id)
```

- `reduces` is the number of over-budget dimensions the operation reduces (closures, covers, and bytes or cost). Without it a
  2-closure, 0-cover budget over-reduced to 1 closure.
- The cost classes:
  - 0: same kind, same medium flag;
  - 1: same kind, the medium flag differs;
  - 2: a fold;
  - 3: different kinds (through `ToSlab`).
  - A merge that touches an Interior extension (OP10.4: one closure's interior over the other's area, or two interiors joined
    by `MergeExtensions`) costs 3 more, so every merge that keeps interiors apart is tried first. An interior is never merged
    away: the union keeps it (`Push` makes room by dropping a non-interior extension) and the byte cap's `DropExtension` last
    resort never picks it. Two media (INTERIOR, SUBSURFACE) average (`MergeMediumWords`, `SlabInteriorMergeWords`): sigma_a and
    sigma_s by area times strength, g by the scattering, thin-walled only when both are; the strengths are area-weighted.
- Only operations that reduce an over-budget dimension are candidates. When only covers are over, only merges of covers
  and folds are.
- Depth prefers the innermost pair; distance prefers the nearest pair.

**Overlay plans (OD19).** No pass runs them since 2026-12-24 ([Materials_Runtime_Blend.md](Materials_Runtime_Blend.md)); the compiler still makes them for `CompileOptions::overlays`.
`PlanOverlayFit(program, source, op, budget)` plans the composed shape. `ComposeOverlay`
builds that shape without the endpoint branches, so it does not depend on `w`. The policy is **source-first**: use only
operations that touch a source closure and vanish at both endpoints. Then `w → 0` gives the program and `w → 1` gives
the source, exactly.

- `MixOver`: merge a source leaf with a program leaf of the same kind in its cluster, or `Sink` it into a program
  `Layer`.
- `LayerOver`: fold the source top into the program. When the program's root is a `Layer`, this rotates into its top.
- Cross-kind merges are not used, and neither are folds into non-Slab bases. `ToSlab` of a base is not the base as the
  coverage goes to 0. When nothing else applies, the generic plan finishes the job and the plan reports
  `endpointExact = false`.

## 5. Continuity (settled, proved)

1. **Claim.** For a fixed plan, the fitted form is continuous in every weight.
   - **Why.** Each operation is a composition of continuous maps of the weights. These are:
     - area-weighted means;
     - bisections on monotone functions;
     - the F90/F0 solve, whose two branches agree at the clamp;
     - presence fractions clamped to [0, 1].
   - The plan is shape-only, so no operation switches as weights move.
2. **Claim.** The endpoints are exact.
   - **Why.** A zero weight makes each rule a branch that returns the other input. Source-first overlay plans touch
     only source closures, so they leave the program alone at `w = 0` and leave the source alone at `w = 1`.
3. **Remark.** The old α² merge behaved like a square root near a weight of 0. The new rule's roughness weights are squares of the
   shares, so it leaves an endpoint gently (last row below: largest step 1.64 before, 0.25 now).

`SlabFitTests` sweeps `w` in 32 steps, cuts the worst interval into 16, and requires the largest piece to be under half
the largest step (a jump would not shrink). It also measures the gap to each endpoint at `w = 1e-6`:

| Case | Plan | Largest step (32) | Largest piece of it (16) | Gap at 0 | Gap at 1 | Generic plan's gap at 0 |
|---|---|---|---|---|---|---|
| MixOver(Mix(rock, moss), soil) | merge 0,2 | 0.0119 | 0.0007 | 2.8e-07 | 2.9e-07 | 0.020 |
| MixOver(Layer(coat, dielectric), soil) | sink 2,4; merge 1,2 | 0.0863 | 0.0056 | 9.9e-07 | 1.0e-06 | 0.519 |
| LayerOver(dielectric, water) | fold 2 | 0.2607 | 0.0164 | 3.5e-07 | 2.1e-06 | 0.000 |
| LayerOver(Layer(coat, dielectric), water) | fold 3 | 0.0618 | 0.0039 | 5.8e-07 | 2.0e-06 | 0.541 |
| Mix(dielectric, gold) (own weight) | merge 0,1 | 0.0348 | 0.0022 | 0.0e+00 | 0.0e+00 | 0.000 |
| Layer(Mix(coat A, coat B), wood) (own weight) | merge 0,1; fold 3 | 0.2473 | 0.0157 | 0.0e+00 | 0.0e+00 | 0.000 |

The last column is why overlay plans are source-first. The generic plan is continuous too, but it misses the program at
`w = 0` by up to 0.97.

## 6. Fit error table (measured)

The table shows, for each fixture, budget (closures/covers) and plan, the maximum over `w = 0.25, 0.5, 0.75` of these
measures:

- **Albedo error**: the largest absolute difference in directional albedo against the unfitted form, at μ = 1, 0.8,
  0.5, 0.25 and 0.1. **Gain** is the largest increase.
- **BSDF L1**: the cosine-weighted L1 per view against `EnumeratedSurfaceReference`, relative. It saturates near 1
  whenever two sharp lobes become one.
- **Filtered L1**: energy in 8×8 importance-sampled cells per view. It shows what a filtered, rough view sees.
- **Old rule**: albedo error, BSDF L1 and filtered L1 with `FoldRule::EnergyWeighted`.

Coverage and `U` are exact (below 1e-9) in every row. The fitted anchor stays within 0.02.

| Fixture | Budget | Plan | Albedo error | Gain | BSDF L1 | Filtered L1 | Old rule |
|---|---|---|---|---|---|---|---|
| Mix(dielectric A, dielectric B) | 1/0 | merge 0,1 | 0.046 | +0.024 | 0.301 | 0.052 | |
| Mix(dielectric, gold) | 1/0 | merge 0,1 | 0.020 | +0.011 | 0.412 | 0.063 | |
| Mix(gold, silver) | 1/0 | merge 0,1 | 0.038 | +0.006 | 0.569 | 0.369 | |
| Mix(r 0.15, r 0.85) | 1/0 | merge 0,1 | 0.018 | +0.004 | 0.138 | 0.031 | |
| Layer(Mix(coat A, coat B), wood) | 2/1 | merge 0,1 | 0.110 | +0.083 | 0.943 | 0.468 | |
| Layer(Mix(coat A, coat B), wood) | 1/0 | merge 0,1; fold 3 | 0.127 | +0.096 | 0.942 | 0.594 | 0.412, 0.997, 0.448 |
| Layer(Mix(W(fuzz, 0.7), coat), wood) | 2/1 | merge 0,1 | 0.288 | +0.024 | 0.224 | 0.357 | |
| Layer(Mix(W(fuzz, 0.7), coat), wood) | 1/0 | merge 0,1; fold 3 | 0.318 | +0.041 | 0.641 | 0.432 | 0.509, 0.998, 0.717 |
| Layer(Mix(fuzz A, fuzz B), wood) | 2/1 | merge 0,1 | 0.127 | +0.052 | 0.186 | 0.102 | |
| Layer(Mix(coat, opaque decal), wood) | 2/1 | merge 0,1 | 0.335 | +0.016 | 0.568 | 0.395 | |
| Layer(W(coat), dielectric) | 1/0 | fold 2 | 0.073 | +0.036 | 0.880 | 0.200 | 0.288, 0.991, 0.408 |
| Layer(W(coat), gold) | 1/0 | fold 2 | 0.248 | +0.066 | 0.990 | 0.327 | 0.312, 0.995, 0.335 |
| Layer(W(fuzz), dielectric) | 1/0 | fold 2 | 0.259 | +0.177 | 0.731 | 0.396 | 0.526, 0.872, 0.561 |
| Layer(W(opaque decal), wood) | 1/0 | fold 2 | 0.000 | +0.000 | 0.000 | 0.000 | 0.000, 0.000, 0.000 |
| Layer(coat, Mix(white, dark metal)) | 2/0 | fold 3 | 0.050 | +0.026 | 0.493 | 0.173 | 0.395, 0.995, 0.747 |
| Layer(coat, Mix(white, dark metal)) | 1/0 | fold 3; merge 1,2 | 0.050 | +0.026 | 0.464 | 0.174 | 0.412, 0.997, 0.699 |
| Mix(Mix(dielectric, gold), dielectric B) | 2/1 | merge 0,1 | 0.009 | +0.004 | 0.385 | 0.047 | |
| Mix(Mix(dielectric, gold), dielectric B) | 1/0 | merge 0,1; merge 0,2 | 0.056 | +0.013 | 0.552 | 0.092 | |
| Layer(varnish, Layer(W(decal), wood)) | 2/1 | fold 4 | 0.005 | +0.000 | 0.005 | 0.005 | 0.005, 0.005, 0.005 |
| Layer(varnish, Layer(W(decal), wood)) | 1/0 | fold 4; fold 3 | 0.099 | +0.044 | 0.083 | 0.117 | 0.132, 0.255, 0.163 |
| Layer(Layer(coat A, W(coat B)), dielectric) | 2/1 | fold 4 | 0.173 | +0.173 | 0.510 | 0.222 | 0.379, 0.995, 0.644 |
| Layer(Layer(coat A, W(coat B)), dielectric) | 1/0 | fold 4; fold 3 | 0.199 | +0.199 | 0.710 | 0.355 | 0.417, 0.995, 0.679 |
| MixOver(Mix(rock, moss), soil) | 2/1 | merge 0,2 | 0.004 | +0.001 | 0.015 | 0.017 | |
| MixOver(Layer(coat, dielectric), soil) | 2/1 | sink 2,4; merge 1,2 | 0.170 | +0.170 | 0.036 | 0.171 | |
| LayerOver(dielectric, water) | 1/0 | fold 2 | 0.067 | +0.038 | 0.982 | 0.242 | 0.313, 0.999, 0.434 |
| LayerOver(Layer(coat, dielectric), water) | 2/1 | fold 3 | 0.238 | +0.238 | 0.645 | 0.156 | 0.239, 0.784, 0.158 |

What it says:

- Merges within a Mix of opaque closures are cheap in albedo (0.002 to 0.06) and, except for two metals of different roughness
  (0.37), in filtered light (0.02 to 0.09; 0.17 to 0.58 with the old merge).
- Merging two different covers is the expensive case in albedo: 0.11 for coat + coat, 0.29 for fuzz + coat, 0.34 for coat + opaque (0.25,
  0.65 and 0.38 with the old merge).
- Folds cost 0.05 to 0.26 in albedo, from 0.13 to 0.53 with the old rule. Worst are a fuzz (0.26, which one GGX lobe cannot
  follow at grazing views), a coat over gold (0.25) and water over a coat (0.24, unchanged). A fold of an opaque top, or of a cover whose
  base is the same kind (nested varnish), is near exact.
- Where a cover merge comes first (the two `Layer(Mix(...), wood)` rows at 1/0), the merge is what costs.

## 7. Heuristic regret (measured)

`FitCandidates` lists every plan the planner could take. The heuristic's plan is compared to the best and worst of them
by BSDF L1 (maximum over `w = 0.25, 0.75`):

| Fixture | Budget | Plans | Heuristic | Best | Worst | Best plan |
|---|---|---|---|---|---|---|
| Layer(coat, Mix(white, dark metal)) | 2/0 | 2 | 0.493 | 0.493 | 0.613 | fold 3 |
| Layer(coat, Mix(white, dark metal)) | 1/0 | 2 | 0.464 | 0.464 | 0.613 | fold 3; merge 1,2 |
| Mix(Mix(dielectric, gold), dielectric B) | 2/1 | 3 | 0.385 | 0.044 | 0.385 | merge 0,2 |
| Mix(Mix(dielectric, gold), dielectric B) | 1/0 | 3 | 0.552 | 0.501 | 0.554 | merge 0,2; merge 0,1 |
| Layer(varnish, Layer(W(decal), wood)) | 2/1 | 2 | 0.004 | 0.004 | 0.127 | fold 4 |
| Layer(varnish, Layer(W(decal), wood)) | 1/0 | 2 | 0.083 | 0.083 | 0.134 | fold 4; fold 3 |

The heuristic finds the best plan in 4 of 6 cases. In the three-way Mix it merges the dielectric with the gold where the two dielectrics
are nearly the same surface: 0.385 against 0.044. The shape alone cannot tell them apart. The cost-aware planner
is to use the values it knows at compile time.

## 8. What this means for OD5

The record-size model here is provisional (§16 items 7 and 17 own it): a 4 B header, 16 B per closure, 2 B per split
and 1 B of path per closure. A pixel with one Slab closure costs 0 B.

- **High, 4 closures and 2 covers.** Every fixture above fits with no operation, so the fit is exact. With three splits,
  the provisional model gives 78 B, within 80 B. It does not count normals, the basis table or the cover groups
  (item 17), so 80 B is not yet confirmed.
- **Medium, 2 closures and 1 cover.** This is fine for Mix-of-opaque materials and for one cover over anything (albedo
  error 0.002 to 0.10; nested varnish 0.005). It is poor where two different covers share a cluster (0.25 to 0.64).
  Keep 1 cover at medium: dropping to 0 covers forces folds, which cost 0.05 to 0.26. Provisional size: 40 B.
- **Low, `SurfaceLite`.** One closure and no cover is the 1/0 rows: albedo errors of 0.2 to 0.7 on layered materials.
  That is acceptable only as an explicit low setting, as OD5 has it.
- **Overlays.** At 2/1, a `MixOver` of compatible kinds costs at most 0.14. A `LayerOver` water fold costs 0.07 to 0.24.
  At 4/2 the overlay fixtures fit without any operation.

### The cost cap

A budget also has a cost, in percent of one Slab closure's lighting (`FitCostModel`, `SlabFit.h`; measured in
Materials_Budget_Study.md section 9). `PlanFit` treats it as it treats the byte cap: a merge or a fold lowers it, and with none left, the
last resorts do (`DropExtension`, then `ToSlab`). A thin sheet alone (a THIN_MEDIUM film with no base) is neither merged, folded into
nor taken `ToSlab`: a Slab has no room for its transmission. Its form stays over budget instead, unless it has more closures than
storage holds and nothing else is left to merge.

| Part | Cost |
|---|---|
| 1, 2, 3, 4 closures | 100, 200, 320, 490 |
| a cover, of 2, 3, 4 closures | 30, 60, 290 |
| an extension, of 1, 2, 3, 4 closures | 90, 80, 300, 300 |
| a registered closure kind, over a Slab | 40 |

Only medium has one: 350, which two closures, a cover and one extension fit (310) and two extensions do not (450 until the layer scales were stored
and the model was measured again; the plans are the same). Its byte cap was 48 until 2026-12-24, which merged
closures away to save bytes that cost next to no time. It is now high's 96.

Overlay sources need no budget: they blend into the stored surface in place ([Materials_Runtime_Blend.md](Materials_Runtime_Blend.md)).

### Quality tiers

A tier is one of the presets, by name. It decides the plan of every surface a renderer stores or shades in raster: the
evaluation bins, ray hits shaded from them, the forward (AVBOIT) surface, hair and contributors' programs.

- **The host's tier.** `CompileOptions::quality`. BasicRenderer reads `BR_MATERIAL_QUALITY=high|medium|low` once, at start;
  high by default. An unknown name is high, with a warning.
- **A material's own.** `MaterialOutputs::quality`, over the host's in either direction. In a document it is
  `orgmquality="medium"` on the `orgm_material` or `surfacematerial` element. The demo's `material.program` command takes `quality`.
- **The path tracer** always takes preset 0, high, so it stays the reference the tiers are compared with.

The compiler resolves the tier to `Program::surfaceFit` (`kFitSurfacePreset` in the generated file), which is part of the
program's identity. Where the tier's plan and record are high's, the choice is 0: a one-slab material has one program at every tier,
and changing the tier compiles only what it changes. A family's members all take the choice of its maximal program, so a member
still runs on any parent.

A changed tier needs a restart, and a preprocess run with the same setting. The archive's known programs are compiled again for the
tier the preprocess runs with; without that, programs the tier changes compile on first use.

The gate's `quality-tiers` scenes hold this: one layered material at each tier in raster, against path tracing.

### Fits the compiler makes

A fit does not depend on the view, so a surface whose fit reads only material constants has the same fitted form at every pixel. For
such a program the compiler runs `ApplyFitPlan` itself and puts the result into the instance's constant block (`BakeFit`,
`Program::bakedFit`); the kernel loads it instead of running the plan's steps (`MaterialsLoadBakedFit`).

- **When.** The tier's plan has steps; every closure is Slab or Fuzz without an extension, and all share one normal; nothing emits
  (its emission is exactly 0); the alpha mode is not blend; and every parameter, weight and thickness is a literal or arithmetic on
  literals (a space transform is not: it reads the object's matrices). Normal maps and textured occlusion or opacity stay per pixel and do not prevent it.
- **What it holds.** Three rows for each closure the plan leaves, five when one is a cover or has a medium, and a row for each split's
  weight. They are ordinary slots after the graph's own, so uploads and instance edits work as before. A value edit keeps the program
  and recomputes the rows.
- **Families.** A baked program leaves its family, since a family parent would run the steps the rows replace.
- **Path tracing** takes preset 0 whatever the tier, so it runs that preset's steps unless preset 0 is the tier's own plan.
- **Check.** `BR_MATERIAL_BAKE_FITS=0` turns it off. The `quality-tiers` scene then gives the same headers, and colours equal to the
  difference between two launches (mean 0.04%).

Not covered: a closure with an extension, a fit with one textured input, and materials whose textures all read one coordinate, which
could be fitted per texel when the textures are made.

## 9. Coalescing (§16 item 10; settled except where marked)

**Family.** A library function declares which of its inputs are optional, and each optional input's neutral default.
Two programs are in one family when they come from the same library function (same id and version) and their graphs
are equal once the optional inputs are removed (the same canonical hash). A program records its family id and a
bitmask of its connected optional inputs.

**Coalescing.** A program `P` coalesces into `Q` when they are in one family and `P`'s mask is a subset of `Q`'s. Among
compiled candidates, take the smallest superset (fewest extra bits, then the lowest hash). This is the only subsumption
the registry checks. General graph subsumption is not checked.

**Neutral defaults** (declared per input, never inferred):

- a weight, a mask or a coverage: 0;
- a multiplicative texture: white, through a built-in 1×1 texture index;
- a normal map: flat (0.5, 0.5, 1);
- a scalar: the input's declared default.

An absent `Mix` operand gets weight 0, and an absent `Layer` top gets coverage 0. Both are endpoints of the normal form,
so the parent's surface equals the child's. The fit plan is the one exception (see below).

**Layout (Findings item 4, constraint 5).** Each family has one constant layout: the maximal graph's slots in
declaration order, per slot class (material constant, per-frame dynamic, per-instance; Findings item 5). Each program of
the family uses the family's offsets. Its block ends after its last present slot. So a child's slots are always at the
same offsets as in its parent: the layouts nest by construction.

**What a coalesced child supplies.** It supplies a block of the parent's length, holding:

- its own slot values, at the shared offsets;
- the neutral defaults in the slots of the inputs it lacks. The compiler writes these once. Dynamic slots among them are
  never updated.

Moving an instance between its own program and a parent only changes how long its block is. No slot is repacked. A
child cannot be coalesced when its instance data cannot reach the parent's length (for example, a full slot class).
Then it uses the constant proxy, as the Findings recommend.

**The fit plan under coalescing.** The parent's plan is made for the parent's shape. Its operations stay exact for a
coalesced child when they touch only closures of absent inputs (weight 0, so each operation is a branch). Otherwise
the child renders with the parent's fit error, not its own. That is acceptable for a fallback. The compiler records,
for each (child, parent) relation, whether the coalescing is exact. Whether an inexact relation should prefer the proxy
is open.

## 10. Open

- Cover merges across kinds (fuzz + coat: 0.64) are the worst rows. A better `ToSlab(fuzz)` as a cover, or a rule that
  prefers folding a fuzz to merging it, is open.
- The glint strength field in the variant payload (`p2.z` is free). Per-closure normals in the normal form.
- `Merge` and `ToSlab` as virtuals of `ClosureKindModel` for registered kinds. The prototype handles Slab and Fuzz, and
  routes other kinds through `FromBase`.
- The GPU side: tables for the F90 solve, the fold quadrature and the fuzz bisection, and how the kernel encodes a plan.
- The real record size (§16 items 7 and 17), and so OD5's byte number.
- The fold's `1/n` share of the top-alone area is shape-only by choice. A weight-proportional share would be more
  accurate, but it is discontinuous where a weight reaches 0. It has not been measured.

## 11. Changes to the overhaul plan

- **§6.4.**
  - Step 1 merges within a Mix cluster, not just "under the same cover chain".
  - The merge matches averages after the parameter blend (F90, then ρ).
  - Step 2's fold matches layered averages by quadrature and spreads the top-alone area `1/n`.
  - A third operation, `Sink`, exists for overlays.
  - The plan is a list of `FitOp` chosen by the heuristic of section 4.
- **§7.1.** "Endpoints are exact" holds by source-first plans, not by branches in the composed shape: the composed
  shape has no branches, so it stays shape-only. The energy property's "tested bound" is section 3's table.
- **§16 item 9.** Settled by sections 2 to 7.
- **§16 item 10.** Settled by section 9, except whether an inexact coalescing should prefer the proxy.
- **OD19.** Plans are as specified. A source that offers no same-kind merge, sink or fold falls back with
  `endpointExact = false`. The compiler should report this per pair.
- **OD5.** The closure and cover numbers are supported (section 8). Keep 1 cover at medium. The 80 B still waits on item
  17.
- **§4.2 coalescing.** "A program whose structure is a subset of another's" becomes section 9's family-and-mask rule.
