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
2. Slab + Slab: area-weighted parameters. Roughness is averaged in `α² = r⁴`.
3. Then the averages are matched to the area-weighted means of the inputs' own averages (each input's average
   from its own parameters, not the merged roughness's). The specular average is set by F90, so F0 (normal
   incidence) is kept. Where F90 would leave [0, 1] it is clamped and F0 is solved instead. The diffuse albedo is found by
   bisection so the diffuse average matches. Without this step a dielectric + metal merge lost 22% of its albedo; with
   it, 0.7%.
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
- The state `t` over `b` is the layer fit (`SlabCompiler.h`): `ρ = ρ_t + ρ_b·τ(1)²·g_d`, and F0 and F90 likewise with
  `g_s`. Its averages are then matched by quadrature over μ (weight `2μ dμ`):
  - specular: `E_t,avg + g_s ∫ τ² E_b,spec 2μ dμ`;
  - diffuse: `g_d τ̄ ∫ τ D_b 2μ dμ`.
- An opaque top gives `t`.
- Roughness is `EnergyWeighted` (the default: α² weighted by each specular contribution's albedo at normal
  incidence) or `Top` (the compiler's rule). Which should be the default is open (section 10).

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
| dielectric + dielectric | 0.0172 | 4.1e-14 | 0.0166 |
| dielectric + metal | 0.0572 | 3.7e-13 | 0.0247 |
| metal + metal | 0.0244 | 1.8e-14 | 0.0244 |
| coat + coat | 0.0165 | 6.2e-13 | 0.0158 |
| dielectric + coat (opaque + medium) | 0.0291 | 1.2e-13 | 0.0291 |
| fuzz + fuzz | 0.1087 | 2.8e-17 | 0.0418 |
| fuzz + coat (ToSlab) | 0.0311 | 1.9e-15 | 0.0311 |
| fuzz + dielectric (ToSlab) | 0.0263 | 1.7e-15 | 0.0263 |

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

- `reduces` is the number of over-budget dimensions the operation reduces (closures, covers, bytes). Without it a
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

**Overlay plans (OD19).** `PlanOverlayFit(program, source, op, budget)` plans the composed shape. `ComposeOverlay`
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
3. **Remark.** The α² merge behaves like a square root near a weight of 0. It is steep but continuous.

`SlabFitTests` sweeps `w` in 32 steps, cuts the worst interval into 16, and requires the largest piece to be under half
the largest step (a jump would not shrink). It also measures the gap to each endpoint at `w = 1e-6`:

| Case | Plan | Largest step (32) | Largest piece of it (16) | Gap at 0 | Gap at 1 | Generic plan's gap at 0 |
|---|---|---|---|---|---|---|
| MixOver(Mix(rock, moss), soil) | merge 0,2 | 0.0126 | 0.0008 | 4.1e-07 | 2.8e-07 | 0.065 |
| MixOver(Layer(coat, dielectric), soil) | sink 2,4; merge 1,2 | 0.1173 | 0.0130 | 7.0e-06 | 9.9e-07 | 0.969 |
| LayerOver(dielectric, water) | fold 2 | 0.0315 | 0.0020 | 4.2e-07 | 1.0e-06 | 0.000 |
| LayerOver(Layer(coat, dielectric), water) | fold 3 | 0.0295 | 0.0019 | 4.9e-07 | 9.6e-07 | 0.744 |
| Mix(dielectric, gold) (own weight) | merge 0,1 | 0.0543 | 0.0035 | 0 | 0 | 0 |
| Layer(Mix(coat A, coat B), wood) (own weight) | merge 0,1; fold 3 | 0.0570 | 0.0042 | 0 | 0 | 0 |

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
- **Top roughness**: the albedo error and BSDF L1 with `FoldRoughness::Top`.

Coverage and `U` are exact (below 1e-9) in every row. The fitted anchor stays within 0.02.

| Fixture | Budget | Plan | Albedo error | Gain | BSDF L1 | Filtered L1 | Top roughness |
|---|---|---|---|---|---|---|---|
| Mix(dielectric A, dielectric B) | 1/0 | merge 0,1 | 0.087 | +0.015 | 0.652 | 0.180 | |
| Mix(dielectric, gold) | 1/0 | merge 0,1 | 0.007 | +0.001 | 0.226 | 0.156 | |
| Mix(gold, silver) | 1/0 | merge 0,1 | 0.100 | +0.013 | 0.858 | 0.417 | |
| Mix(r 0.15, r 0.85) | 1/0 | merge 0,1 | 0.199 | +0.023 | 0.999 | 0.581 | |
| Layer(Mix(coat A, coat B), wood) | 2/1 | merge 0,1 | 0.246 | +0.044 | 0.993 | 0.413 | |
| Layer(Mix(coat A, coat B), wood) | 1/0 | merge 0,1; fold 3 | 0.460 | +0.187 | 0.998 | 0.576 | 0.291, 0.993 |
| Layer(Mix(W(fuzz), coat), wood) | 2/1 | merge 0,1 | 0.639 | +0.044 | 1.000 | 0.750 | |
| Layer(Mix(W(fuzz), coat), wood) | 1/0 | merge 0,1; fold 3 | 0.681 | +0.080 | 1.000 | 0.765 | 0.689, 1.000 |
| Layer(Mix(fuzz A, fuzz B), wood) | 2/1 | merge 0,1 | 0.149 | +0.022 | 0.199 | 0.115 | |
| Layer(Mix(coat, opaque decal), wood) | 2/1 | merge 0,1 | 0.378 | +0.033 | 0.998 | 0.643 | |
| Layer(W(coat), dielectric) | 1/0 | fold 2 | 0.298 | +0.094 | 0.992 | 0.402 | 0.193, 0.986 |
| Layer(W(coat), gold) | 1/0 | fold 2 | 0.338 | +0.072 | 0.995 | 0.338 | 0.412, 0.976 |
| Layer(W(fuzz), dielectric) | 1/0 | fold 2 | 0.520 | +0.023 | 0.879 | 0.562 | 0.527, 0.924 |
| Layer(W(opaque decal), wood) | 1/0 | fold 2 | 0.000 | +0.000 | 0.000 | 0.000 | 0.000, 0.000 |
| Layer(coat, Mix(white, dark metal)) | 2/0 | fold 3 | 0.415 | +0.133 | 0.996 | 0.774 | 0.063, 1.884 |
| Layer(coat, Mix(white, dark metal)) | 1/0 | fold 3; merge 1,2 | 0.439 | +0.150 | 0.998 | 0.861 | 0.063, 1.884 |
| Mix(Mix(dielectric, gold), dielectric B) | 2/1 | merge 0,1 | 0.004 | +0.001 | 0.193 | 0.105 | |
| Mix(Mix(dielectric, gold), dielectric B) | 1/0 | merge 0,1; merge 0,2 | 0.081 | +0.014 | 0.890 | 0.451 | |
| Layer(varnish, Layer(W(decal), wood)) | 2/1 | fold 4 | 0.005 | +0.000 | 0.005 | 0.005 | 0.005, 0.005 |
| Layer(varnish, Layer(W(decal), wood)) | 1/0 | fold 4; fold 3 | 0.189 | +0.085 | 0.344 | 0.230 | 0.145, 0.137 |
| Layer(Layer(coat A, W(coat B)), dielectric) | 2/1 | fold 4 | 0.384 | +0.256 | 0.995 | 0.639 | 0.202, 1.157 |
| Layer(Layer(coat A, W(coat B)), dielectric) | 1/0 | fold 4; fold 3 | 0.430 | +0.311 | 0.996 | 0.716 | 0.208, 1.553 |
| MixOver(Mix(rock, moss), soil) | 2/1 | merge 0,2 | 0.002 | +0.000 | 0.015 | 0.021 | |
| MixOver(Layer(coat, dielectric), soil) | 2/1 | sink 2,4; merge 1,2 | 0.142 | +0.142 | 0.039 | 0.171 | |
| LayerOver(dielectric, water) | 1/0 | fold 2 | 0.320 | +0.106 | 0.999 | 0.434 | 0.196, 0.998 |
| LayerOver(Layer(coat, dielectric), water) | 2/1 | fold 3 | 0.224 | +0.224 | 0.785 | 0.160 | 0.222, 0.594 |

What it says:

- Merges within a Mix of opaque closures are cheap in albedo (0.002 to 0.10). Their BSDF error comes from the lobe
  shape: one GGX lobe cannot be two (smooth + rough: L1 near 1).
- Merging two different covers is expensive. It is 0.25 for coat + coat, 0.38 for coat + opaque, and 0.64 for
  fuzz + coat.
- Folds cost 0.2 to 0.5 in albedo. A fuzz fold is the worst (0.52). A fold of an opaque top, or of a cover whose base
  is the same kind (nested varnish), is near exact.

## 7. Heuristic regret (measured)

`FitCandidates` lists every plan the planner could take. The heuristic's plan is compared to the best and worst of them
by BSDF L1 (maximum over `w = 0.25, 0.75`):

| Fixture | Budget | Plans | Heuristic | Best | Worst | Best plan |
|---|---|---|---|---|---|---|
| Layer(coat, Mix(white, dark metal)) | 2/0 | 2 | 0.996 | 0.996 | 0.999 | fold 3 |
| Layer(coat, Mix(white, dark metal)) | 1/0 | 2 | 0.998 | 0.998 | 0.999 | fold 3; merge 1,2 |
| Mix(Mix(dielectric, gold), dielectric B) | 2/1 | 3 | 0.167 | 0.167 | 0.848 | merge 0,1 |
| Mix(Mix(dielectric, gold), dielectric B) | 1/0 | 3 | 0.890 | 0.890 | 0.890 | merge 0,1; merge 0,2 |
| Layer(varnish, Layer(W(decal), wood)) | 2/1 | 2 | 0.004 | 0.004 | 0.290 | fold 4 |
| Layer(varnish, Layer(W(decal), wood)) | 1/0 | 2 | 0.344 | 0.312 | 0.344 | fold 3; fold 4 |

The heuristic finds the best plan in 5 of 6 cases and comes within 0.03 in the sixth. The fixtures are small, so this
is evidence, not proof.

## 8. What this means for OD5

The record-size model here is provisional (§16 items 7 and 17 own it): a 4 B header, 16 B per closure, 2 B per split
and 1 B of path per closure. A pixel with one Slab closure costs 0 B.

- **High, 4 closures and 2 covers.** Every fixture above fits with no operation, so the fit is exact. With three splits,
  the provisional model gives 78 B, within 80 B. It does not count normals, the basis table or the cover groups
  (item 17), so 80 B is not yet confirmed.
- **Medium, 2 closures and 1 cover.** This is fine for Mix-of-opaque materials and for one cover over anything (albedo
  error 0.002 to 0.10; nested varnish 0.005). It is poor where two different covers share a cluster (0.25 to 0.64).
  Keep 1 cover at medium: dropping to 0 covers forces folds, and every fold costs 0.2 to 0.5. Provisional size: 40 B.
- **Low, `SurfaceLite`.** One closure and no cover is the 1/0 rows: albedo errors of 0.2 to 0.7 on layered materials.
  That is acceptable only as an explicit low setting, as OD5 has it.
- **Overlays.** At 2/1, a `MixOver` of compatible kinds costs at most 0.14. A `LayerOver` water fold costs 0.22 to 0.32.
  At 4/2 the overlay fixtures fit without any operation.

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

- The fold roughness default. `Top` has the lower albedo error in 9 of the 14 fold rows (3 worse, 2 equal; fold over a
  Mix: 0.063 against 0.415), but it nearly doubles the BSDF L1 there (1.88 against 1.00). `EnergyWeighted` stays the default until a filtered
  comparison of both exists.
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
