# The surface normal form

Status: normative for OP1, 2026-12-08. It settles [overhaul plan](Materials_Overhaul_Plan.md) §16 items 1 and 18 and
amends §6.1, §7.1 and OD18 (section 11 lists the changes). The CPU prototype is
`Plugins/Materials/SlabCore/{include/SlabCore/SlabNormalForm.h, src/SlabNormalForm.cpp}`. The proof is
`SlabNormalFormTests` (section 10).

Rules are numbered N1 to N11. Each says whether it is exact relative to the enumerated paths (section 1) or an
approximation, and bounds the approximation where it can.

## 1. What "exact" means: the enumerated paths

The operators keep the semantics of [slab plan](Slab_Implementation_Plan.md) §4.3. The truth they are checked against is
the enumerated-path model:

- Every distinct weight value read by a `Mix` or a `Weight` is one Bernoulli variable with that probability. A `Mix`
  takes `b` when its variable is true; a `Weight` keeps its child when true. A value read twice is one variable, so
  identical masks are correlated.
- One assignment of the variables leaves a stack of slabs, outermost first. Each slab is crossed over the thickness of
  the nearest `Layer` whose top holds it.
- A stack is lit as a chain of single-slab layers by `ComposeSurface` and `SurfaceReference`, with the interreflection
  `g` of `CoverInterreflection`. For a stack this is the model, by definition.
- A surface's response is the probability-weighted sum over assignments.

`EnumeratedSurfaceReference` (in `SlabNormalForm.h`) implements this. It extends `EnumerateCoverageStatistics`, which
enumerates the same way for coverage only. It is exponential in the variables and exists only to check the form.

## 2. The data

A normal form, at one shading point, is:

| Part | Contents |
|---|---|
| **Closures** | Kind, payload, normal (basis index), area weight `w_i`, emission, crossing distance `d_i`, and path. |
| **Split table** | One entry per binary node of the surface tree: kind (`Mix` or `Layer`) and area weight `w_s`. |
| **Root** | Coverage `C`, occupied transmittance `U = C·T` (RGB, normal incidence), occlusion, the basis table, and the emission folded at the end of evaluation (N8). |

- The **path** of a closure is the list of splits from the root to it, each with the side taken. For a `Layer`, side 0
  is the top and side 1 the bottom.
- The **crossing distance** `d_i` is the thickness of the nearest `Layer` whose top holds the closure. It sets the
  medium transmittance `T_i(1)` when the closure acts as a cover. It is unset for a closure in no top.
- **Weights.** `w_i` and `w_s` are products of the `Mix` and `Weight` weights above. `Weight` nodes leave no split.
- **Presence fractions.** For a node `n` with parent split `p`, `f(n) = w_n / w_p` is the probability that `n` is present
  given `p` is. At the root, `f` is the root's own weight.

Cover groups are derived, not stored separately:

- **Group.** Every `Layer` split `s` is one cover group. Its *top* is the subtree on side 0. The closures on side 1
  (at any depth) lie beneath it. A closure's **chain** is the list of `Layer` splits it lies beneath, outermost first.
- **Cover leaf.** Every closure in a group's top is a cover leaf of that group. A leaf's interface is its closure's:
  the closure's F0, F90, roughness and normal, with `T(1)` from its medium over `d_i`. A medium `Slab` closure gives a
  `Dielectric` cover, a `Fuzz` closure a `Fuzz` cover, and an opaque closure a cover that transmits nothing. So a
  cover needs no payload of its own.
- **Cover expression.** A group's top is read as an expression over its leaves: a `Mix` split is a sum of its sides
  weighted by `f`, with the remainder `1 − Σf` passing light unchanged; a `Layer` split inside a top is a product of its
  sides, each `(1 − f) + f·x`; a leaf is its interface.

## 3. Flattening

**N1. Operators** (exact). Flatten from the root with weight `w = 1`, an empty path and no crossing distance.

| Node | Rule |
|---|---|
| `Closure` | Emit it with `(w, path, d)`. |
| `Weight(A, u)` | Flatten `A` with `w·u`. No split. |
| `Mix(A, B, m)` | Add split `s = (Mix, w)`. Flatten `A` with `w·(1 − m)` and path `+ (s, 0)`; `B` with `w·m` and path `+ (s, 1)`. |
| `Layer(T, B, t)` | Add split `s = (Layer, w)`. Flatten `T` with `w`, path `+ (s, 0)` and crossing distance `t`; `B` with `w`, path `+ (s, 1)` and the outer `d`. |

Closures of weight 0 are not emitted. A DAG node reached through two parents is flattened once per path (two
instances). A split with an empty side is removed from the table and from every path (N3).

**N2. The cover of a top is its whole tree** (exact for transmission). The plan asked what "a leaf of T" is when `T`
contains a `Layer`. It is every slab instance in `T`, inner layers included. The bottom of `Layer(T, B)` sees `T`'s
cover expression (section 2): sums for `Mix`, products for inner `Layer`s, presence fractions for `Weight`s. So
`Layer(Layer(X, Y), B)` gives `B` the product `X·Y`, which equals the chain of `Layer(X, Layer(Y, B))`. And
`Layer(Mix(Layer(X, Y), Z), B)` gives `B` the sum `(1 − m)·(X·Y) + m·Z` without copying `B`. A flat list of
exclusive covers per group (the plan's wording) is the special case of a top with no inner `Layer`.

The top's own closures are flattened as usual, so a `Layer` inside a top is also a group for the closures beneath it
within the top. Its interreflection sees what lies beneath the enclosing `Layer` as well (N4).

**N3. Pruning** (exact). A split whose side has no closure (a weight of 0 or 1, or a vanished subtree) is dropped. A
`Layer` whose bottom vanished keeps its top's crossing distance, as `ComposeStatistics` does.

**N6. Correlated masks** (exact). When one weight value is read by two operators that are co-present (one is an
ancestor of the other, or their nearest common ancestor is a `Layer`), the tree is expanded on it (Shannon expansion):
`tree = Mix(tree|v=0, tree|v=1, P(v))`, with operators on `v` replaced by their outcome and empty subtrees removed.
Repeat until no shared value is co-present. Shared values that only meet at a `Mix` are exclusive and need nothing.

- This is exact. It generalises the existing rewrite `Layer(W(X, w), W(Y, w)) = W(Layer(X, Y), w)`, which it
  reproduces.
- Cost: each expanded value can double the part of the tree that reads it. The compiler reports it and counts it
  against the budget.
- Only value identity is detected. `w` and `1 − w` (complementary masks, a puddle over dry ground) are two values and
  are composed as independent. That is an approximation; a value-level proof of complementarity is open.
- Without the expansion, `Layer(W(coat, w), W(slab, w))` errs by a factor of up to 17 (section 10).

## 4. Light-time attenuation

**Interreflection input.** Each cover leaf `c` needs the albedo beneath it, per lobe (diffuse, specular), to compute
its `g` (`CoverInterreflection`, slab plan §4.3). A third value, the specular's share that is trapped like diffuse light
(`a_s` times `LobeSpread` of the closure's roughness), is summed exactly as `a_s` is. Under a condition `K` on which nodes are present:

```text
Beneath(n | K):  p = parent(n)
    none                  -> 0
    p a Layer, n its top  -> Ref_f(bottom of p | K) + Trip_f(bottom of p | K) * Beneath(p | K)
    otherwise             -> Beneath(p | K)

Ref(leaf j)    = a_j                                   (the closure's average lobe albedo, AverageLobeAlbedo)
Ref(Mix)       = Σ_k Ref_f(k)
Ref(Layer)     = Ref_f(top) + Trip_f(top) * Ref_f(bottom)
Trip(leaf j)   = the interface's mean round trip       (CoverModel::MeanRoundTrip)
Trip(Mix)      = Σ_k f_k Trip(k) + (1 − Σ_k f_k)
Trip(Layer)    = Trip_f(top) * Trip_f(bottom)
Ref_f(n)  = f(n | K) Ref(n)          Trip_f(n) = (1 − f(n | K)) + f(n | K) Trip(n)
f(n | K)  = 1 if K marks n present, 0 if absent, else f(n)
```

Marking a node present marks its ancestors present and, at each `Mix` ancestor, the other side absent. The recursion
walks up through the enclosing `Layer`s, so a group inside a top sees the base beneath the outer `Layer` too.

**N4. Attenuation of closure `i`** (normative). Let its chain be groups `G_1 … G_n` with tops `T_1 … T_n`. A *state*
`σ` assigns presence to every node of those tops (each `Mix` picks one side or none, each inner `Layer` side and each
leaf is present or absent), with probability `P(σ)` from the fractions `f`. Then

```text
A_i(L, V) = w_i · Σ_σ P(σ) · Π_{leaves c present in σ} τ_c(L) τ_c(V) g_c(Beneath(c | σ, i present))
```

per lobe (the diffuse and specular `g`). `τ_c` is the cover kind's transmission at the cover's normal. The closure's
response is `A_i,spec · f_spec + A_i,diff · f_diff`.

- **Exact** for every closure whose context beneath is fixed once `σ` and `i` are: given them, everything between each
  cover and `i` is fixed, which is the enumerated path. That covers every base closure (nothing beneath it), every
  opaque closure (it transmits nothing, so what lies beneath it does not enter) and every closure over a fixed stack.
  Base closures carry almost all of a layered surface's energy.
- **Approximation** only for a transmitting closure that is itself covered and lies over a random context: a coat's or
  fuzz's own lobe, under another cover, over a `Mix` or a partially present top. Its `g` sees the context's
  conditional mean, not each alternative.
  - Bound: `g` depends on the albedo beneath through `R = (a_d K_d + a_s K_s) T(1)^4 ≤ K_d`, mostly as `1 / (1 − R)`,
    so to first order the error is the Jensen gap of `1 / (1 − R)` across the context's alternatives. For two
    alternatives with probability `p` that is `p(1 − p)(R_1 − R_0)² / ((1 − R_0)(1 − R_1))` of that lobe's `g`, at
    most 0.19 for a clear `η = 1.5` cover between black and white. The lobe is a top interface's reflection (about F0
    of the light), so the surface-level error is small: 1.1% worst over a 24-case sweep (coat or fuzz tops,
    black/white contexts, `p` 0.1 to 0.9, F0 0.04 and 0.12), 0.44% to 0.61% on the fixtures.
- With no top partially present (every `f` 0 or 1), `σ` has one value and N4 is a product of the groups' factors.

**N5. The product-of-sums form** (approximation, not normative). Today's lighting and the plan's §6.1 multiply one sum
per group:

```text
A_i = w_i · Π_k [ Σ over states of T_k: P · Π_{c present} τ_c(L) τ_c(V) g_c ]
```

That equals N4 only when each `g` is fixed per leaf. Two variants were measured:

- `g` given `i` and `c` present (ClosureAndCover): exact for a `Layer` over a `Mix`, a `Mix` in a top, a `Weight` in a
  top, nested and shared layers. Wrong when a partial top lies beneath another cover on the same chain: a varnish over
  a 50% opaque decal over wood errs by 34%, because the varnish's `g` must differ where the decal is and where it is
  not, and a product of sums cannot carry that.
- `g` from the unconditional mean beneath the cover (MeanField, which is what `ComposeSurface` and
  `slabSurface.hlsli` do today): also wrong for a `Layer` over a `Mix`. A clear coat over 50% white and 50% dark metal
  errs by 39%: the coat's `g` sees half the white albedo, so the white half is lit as if it were grey.

The lighting may use the product form where it is exact (no top on the chain partially present), which is the common
case: one coat over anything, or several full coats. The compiler knows this per program.

## 5. Coverage, transmittance and occlusion at the root

**N7.** (C and U exact; occlusion an approximation under `MixOver`.)

- `C` and `U` follow from the split tree alone: a leaf is `(1, T_i(1))` (a fuzz leaf its fuzz transmission at normal
  incidence); a `Mix` adds its sides scaled by `f`; a `Layer` combines its scaled sides by
  `C = C_t + C_b(1 − C_t)`, `U = U_t(1 − C_b) + (1 − C_t)U_b + U_t U_b`; the root scales by its `f`. This is
  `ComposeStatistics`' algebra, and it equals the enumeration (`EnumerateCoverageStatistics`) to rounding. It is
  `LayerOver`'s input for the top's statistics at the new thickness.
- Transmittance is `T = U / C`, and the forward consumers read `U` (plan §5.3).
- Occlusion is one scalar per form. `MixOver` takes the area mean, which is exact only when the two occlusions are
  equal (the usual case: both read the mesh's AO). `LayerOver` keeps the base's: a deposit follows the base's
  geometry. Per-closure occlusion is open.

## 6. Emission under covers (item 18)

**N8. Decision: emission stays per closure in the form, is attenuated by its chain at the sample's own `V`, and is
folded into the root's single emission once, after run-time composition and before the fit.**

```text
E(V) = Σ_i w_i e_i · Σ_σ P(σ) · Π_{c present} τ_c(V) g_c,emission(Beneath(c | σ, i present))
```

- Exact in the same cases as N4. Emitters are base closures in practice, so it is exact for them.
- `V` is known wherever the kernel runs: the camera at primary visibility, the ray at a hit. Emission does not depend
  on `L`. So per-light attenuation would repeat the same number for every light, and storing per-closure emission
  would cost up to 12 bytes per closure for no gain.
- Folding at normal incidence when flattening (the other option the plan named) is rejected. It drops the view's
  Fresnel and path length: 49% error at grazing views on the emission fixture.
- Folding happens after `Compose`, because `LayerOver` attenuates the base's emission by the new top (per closure,
  with the base's own states), and before `Fit`, so the fit never touches emission (plan §7.1's table).
- The stored surface keeps one RGB emission, today's guide target. No bytes change.

## 7. Counts

**N9.** Let `N` be the slab instances reachable from the root after DAG expansion, and `k` the values expanded by N6.

| Quantity | Bound |
|---|---|
| Closures | `N` without N6; at most `N · 2^k` with it (each expansion at most doubles the subtree that reads the value). |
| Splits | at most closures − 1 (a binary tree). |
| Groups | the `Layer` splits, at most closures − 1. |
| Cover references | `Σ_groups (closures in its top)`. A closure in nested tops is a leaf of each enclosing group; its interface is stored once (section 2). |
| Chain length of closure `i` | the `Layer`s whose bottom holds it. |
| States of a top, `S(T)` | `S_any(n) = [f(n) < 1] + S_present(n)`; `S_present(leaf) = 1`; `S_present(Mix) = Σ_k S_present(k) + [Σ f < 1]`; `S_present(Layer) = S_any(top) · S_any(bottom)`. |
| Light-time terms of closure `i` | `Π_k S_any(T_k)` states, each a product of at most (leaves of the chain) factors. |
| `g` values per pixel | `Σ_i Σ_σ` (present leaves in `σ`), resolved once per pixel, not per light. |

Under OD5's high budget (4 closures, 2 covers) a closure has at most 2 groups. With single-leaf tops that is at most
4 states per closure and 3 distinct `g` values (the outer cover's with the inner present and absent, the inner's).
With full coverage it is 1 state, today's cost.

## 8. Run-time composition

**N10. `MixOver(base, other, w)`** (equal to compile-time `Mix`). `w = 0` returns `base`, `w = 1` returns `other`, as
branches. Otherwise: a new root split `(Mix, 1)`; `base`'s closures and splits scaled by `1 − w` with `(root, 0)`
prepended to their paths; `other`'s by `w` with `(root, 1)`. Root statistics and emission follow (N7, N8).

The new split is required. It tells the interreflection that the two surfaces are exclusive alternatives (N4). Plain
concatenation would let a cover of one see the other's closures beneath it.

**N11. `LayerOver(base, top, c, t)`** (equal to compile-time `Layer(Weight(top, c), base, t)`). `c = 0` returns `base`.
Otherwise: a new root split `(Layer, 1)`; `top`'s closures and splits scaled by `c` with `(root, 0)` prepended, and
every top closure without a crossing distance gets `t`; `base`'s with `(root, 1)`.

- The top's cover expression is read from its form (its split table), so `top` needs no cover summary of its own and
  may be any normal form. A run-time top is usually one fitted slab (OD19): then it is one leaf.
- Every base closure gains the new group at the head of its chain. The top's inner groups now see the base beneath them
  (N4's walk), so their `g` changes too. Lighting resolves `g` from the stored form, so nothing stored is stale.
- The plan's "interreflection between a run-time top and a base beyond the cover model" is not an extra loss: N4 is
  the same model at compile and run time.

Both operators equal flattening the composed graph to rounding (section 10), so they inherit every exactness
statement above. Energy: `MixOver`'s directional albedo is `(1 − w)·A + w·B`, and `LayerOver`'s is linear in `c`
between the base and the fully covered base (the top's interreflection does not depend on its coverage). A blend
therefore never exceeds its endpoints. The endpoints are compile-time surfaces with the layer model's own furnace
error: a clear coat over a white base reads 1.004 at normal incidence (`CoverInterreflection`), a pre-existing property
of slab plan §4.3, not of the form.

## 9. Exactness summary

| Rule | Relative to the enumerated paths | Bound or measurement |
|---|---|---|
| N1 weights, N3 pruning | Exact | < 1e-12 |
| N2 cover expression, transmission part | Exact | < 1e-12 |
| N4 attenuation, closures with nothing beneath | Exact | < 1e-12 |
| N4, a covered transmitting top over a random context | Approximation: `g` at the context's conditional mean | Jensen bound above (≤ 0.19 on that lobe's `g`); 1.1% worst measured |
| N5 product of sums, `g` given closure and cover | Approximation; exact without partial tops on a chain | 34% (varnish over partial decal) |
| N5 product of sums, mean-field `g` (today) | Approximation | 39% (coat over a white/dark `Mix`) |
| N6 Shannon expansion | Exact | < 1e-12; 17× without it |
| N7 `C`, `U` | Exact | < 1e-12 |
| N7 occlusion under `MixOver` | Approximation | exact when equal |
| N8 emission at the sample's `V` | As N4 | < 1e-12 on the fixture; normal-incidence folding 49% |
| N10, N11 against composing graphs first | Equal | < 1e-12 |

## 10. Proof: `SlabNormalFormTests`

`SlabNormalFormTests` (SlabCore's standalone build; under 2 s) flattens each fixture, evaluates the form at f64 over
210 light and view pairs (10 views, 20 lights per view, plus each view's mirror direction) and compares it with the
enumerated paths. The error is `max |a − b| / max(|b|, 1e-3)` over directions and channels. Emission is compared at
the 10 views, the root statistics against `EnumerateCoverageStatistics`. Exact fixtures must agree to 1e-9; all agree to
1e-12. "Chain states" and "g per pixel" are N9's counts; "Paths" are the reference's assignments with nonzero
probability. The `ComposeSurface` column is today's reference (an averaged interface for a mixed or layered top,
mean-field `g`).

| Fixture | Closures | Groups | Cover refs | Chain states | g per pixel | Paths | N4 (normative) | N5, closure and cover | N5, mean field | ComposeSurface | Emission | Root C, U |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| single slab | 1 | 0 | 0 | 1 | 0 | 1 | <1e-12 | <1e-12 | <1e-12 | <1e-12 | <1e-12 | <1e-12 |
| coat over slab | 2 | 1 | 1 | 2 | 1 | 1 | <1e-12 | <1e-12 | <1e-12 | <1e-12 | <1e-12 | <1e-12 |
| Mix(dielectric, metal) | 2 | 0 | 0 | 2 | 0 | 2 | <1e-12 | <1e-12 | <1e-12 | <1e-12 | <1e-12 | <1e-12 |
| Layer(Mix(W(fuzz), coat), slab): two cover kinds in one group | 3 | 1 | 2 | 5 | 2 | 4 | <1e-12 | <1e-12 | <1e-12 | 0.3 | <1e-12 | <1e-12 |
| three-way Mix | 3 | 0 | 0 | 3 | 0 | 4 | <1e-12 | <1e-12 | <1e-12 | <1e-12 | <1e-12 | <1e-12 |
| Layer(coat, Mix(white, dark metal)) | 3 | 1 | 1 | 3 | 2 | 2 | <1e-12 | <1e-12 | 0.39 | 0.39 | <1e-12 | <1e-12 |
| Layer(Mix(coat A, coat B), slab) | 3 | 1 | 2 | 4 | 2 | 2 | <1e-12 | <1e-12 | <1e-12 | 0.58 | <1e-12 | <1e-12 |
| Layer(Layer(c1, c2), slab) | 3 | 2 | 3 | 3 | 3 | 1 | <1e-12 | <1e-12 | <1e-12 | 2.5 | <1e-12 | <1e-12 |
| Layer(Mix(Layer(c1, c2), c3), slab) | 4 | 2 | 4 | 5 | 4 | 2 | <1e-12 | <1e-12 | <1e-12 | 1.2 | <1e-12 | <1e-12 |
| Layer(Weight(coat, 0.35), slab) | 2 | 1 | 1 | 3 | 1 | 2 | <1e-12 | <1e-12 | <1e-12 | <1e-12 | <1e-12 | <1e-12 |
| Mix(Layer(coat, A), Layer(coat, B)), coat shared | 4 | 2 | 2 | 4 | 2 | 2 | <1e-12 | <1e-12 | <1e-12 | <1e-12 | <1e-12 | <1e-12 |
| Layer(varnish, Layer(Weight(decal, 0.5), wood)) | 3 | 2 | 2 | 4 | 4 | 2 | <1e-12 | 0.34 | 0.33 | 0.33 | <1e-12 | <1e-12 |
| Layer(c1, Layer(c2, Mix(white, black))) (inexact class) | 4 | 2 | 2 | 4 | 5 | 2 | 0.0044 | 0.0044 | 0.59 | 0.59 | <1e-12 | <1e-12 |
| sweep of the inexact class, 24 cases | | | | | | | 0.011 | | | | | |
| Layer(Weight(coat, w), Weight(slab, w)), N6 | 2 | 1 | 1 | 2 | 1 | 1 | <1e-12 | <1e-12 | <1e-12 | <1e-12 | <1e-12 | <1e-12 |
| same, masks taken as independent | 2 | 1 | 1 | 3 | 1 | 1 | 17 | | | | | |
| Layer(Weight(coat, w), Mix(Weight(Y, w), Z)), N6 | 4 | 1 | 1 | 4 | 2 | 3 | <1e-12 | <1e-12 | 0.088 | 9.5 | <1e-12 | <1e-12 |
| Layer(W(coat), Layer(W(coat), Mix(e1, e2))), emissive base | 4 | 2 | 2 | 11 | 9 | 8 | 9.6e-6 | 0.0046 | 0.021 | 0.021 | <1e-12 | <1e-12 |
| same, emission folded at normal incidence | | | | | | | | | | | 0.49 | |
| MixOver(coated mix, deposit, 0.37) as one graph | 5 | 1 | 1 | 7 | 2 | 28 | <1e-12 | <1e-12 | 0.083 | 0.083 | <1e-12 | <1e-12 |
| LayerOver(coated mix, deposit, 0.6) as one graph | 5 | 2 | 3 | 22 | 18 | 32 | 0.0061 | 0.0061 | 0.087 | 0.23 | <1e-12 | <1e-12 |
| LayerOver(coated mix, Layer(c1, W(c2)), 0.6) as one graph | 5 | 3 | 4 | 17 | 22 | 16 | 0.0044 | 0.044 | 0.082 | 0.096 | <1e-12 | <1e-12 |

The rows with a nonzero N4 error are the inexact class of N4 (a covered coat's lobe over a mixed base). Also checked,
each to < 1e-12: `MixOver` of two independently flattened forms against flattening `Mix(A, B, w)` for `w` = 0, 0.37
and 1; `LayerOver` against `Layer(Weight(top, c), base, t)` for `c` = 0, 0.6 and 1, and with a layered top; the
endpoints `w = 0`, `w = 1` and `c = 0` returning their input unchanged; the directional albedo of both operators linear
in `w` (3.2e-14) on a white furnace, endpoints at most 1.004.

## 11. Changes to the overhaul plan

The coordinator folds these in. Sections named are the plan's.

1. **§6.1, the "exact because linear in area" argument is wrong under interreflection.** It holds for the
   transmission `τ` alone. `g` depends on what lies beneath the cover, so: (a) `g` must be resolved per closure, from
   the albedo beneath given that closure present, or a `Layer` over a `Mix` errs by 39% (today's composer and
   `slabSurface.hlsli` have this error); (b) groups at different levels are not independent once `g` is in: an outer
   cover's `g` depends on whether an inner partial cover is present, so the product of per-group sums is not the sum
   over paths (34% for a varnish over a partial decal). Corrected rule: N4, a sum over the joint states of the
   closure's chain, which reduces to the product form when no top on the chain is partially present.
2. **§6.1, the data.** A group's covers are not always a flat list of exclusive alternatives: a top with an inner
   `Layer` under a `Mix` or `Weight` needs sums and products (N2). The form therefore keeps the split table (kind and
   weight per `Mix` and `Layer` node) and a path per closure; groups and cover expressions derive from it. Covers are
   closures' interfaces, not separate payloads. The root's emission is folded per N8.
3. **§6.1, counts.** "Closure count is the number of closure leaves" holds, times the N6 expansion. "Cover count the
   number of top leaves" holds per group; a leaf in nested tops is referenced by each enclosing group. Add the
   light-time state count of N9.
4. **§6.1 / §4.3 mask correlation.** The general rule is Shannon expansion on shared values (N6), not only the
   `Layer(W(X, w), W(Y, w))` rewrite. Complementary masks (`w`, `1 − w`) are not detected; open.
5. **§7.1.** `MixOver` adds a root `Mix` split; plain concatenation is wrong for interreflection (N10). `LayerOver`'s
   "cover summary" is the top's whole cover expression, read from its form, and the top's inner groups re-resolve
   their `g` over the new base (N11). The "interreflection beyond the cover model" caveat goes. The kernel order becomes
   Compose, fold emission, Fit.
6. **§16 item 18.** Settled by N8: per-closure emission, attenuated at the sample's `V`, folded once before the fit.
   Neither light-time attenuation nor normal-incidence folding.
7. **OD18** stands, with "exclusive cover alternatives" read as N2's cover expression and the attenuation read as N4.
8. **For item 7 (storage).** Lighting must resolve `g` from stored data, so the record carries the split table and the
   paths: for 4 closures at most 3 splits (a kind bit and a weight each) and 3 path steps per closure (2-bit split index
   and a side bit). A few bytes, inside item 17's arithmetic. A cover needs no payload beyond its closure's medium
   transmittance and crossing distance.
9. **For item 9 and §6.4 (the fit).** A merge of two closures is defined for exclusive alternatives: siblings under one
   `Mix` split, which the merge removes. Folding a cover (§6.4 step 2) acts on a group's whole cover expression. The
   fit must re-resolve `g` afterwards. Today's `ComposeSurface` is not the reference for mixed or layered tops (errors
   0.3 to 2.5 in section 10); the fit's error table should be measured against the enumerated paths.

## 12. Open

- Per-closure occlusion, so that `MixOver` of two surfaces with different AO is exact (N7).
- Complementary-mask detection (N6).
- Whether the GPU evaluates N4's state sum in general or only the product form plus the two-group partial case. The
  budget (2 covers) makes the general sum small; the choice belongs to OP4 with measured register pressure.
- The `g` of a covered transmitting top over a random context (N4's inexact class). An exact rule exists (expand that
  context's states too) but its cost grows with the context. Not proposed at 1.1% measured.
- Normals. The prototype evaluates every closure and cover in one frame. Separate normals change only `τ`'s argument
  (`n_c · L`), not the rules.
