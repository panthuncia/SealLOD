# Unreal Engine Substrate: architecture and implementation guide

**Scope:** Real-time material composition, compilation, deferred/forward shading, ray tracing, material migration, and a proposed implementation for a visibility-buffer renderer.  
**Research date:** 2026-12-07  
**Primary source:** Sébastien Hillaire and Charles de Rousiers, *Unreal Engine Substrate: Authoring Materials That Matter*, SIGGRAPH 2023, including the speaker notes and appendix in the supplied 99-page PDF.  
**Status:** Technical synthesis, not a source-code audit or a binary-compatible specification of Unreal Engine.

## Contents

1. [Design goals](#1-design-goals)
2. [Slabs and optical models](#2-slabs-and-optical-models)
3. [Composition operators](#3-composition-operators)
4. [Tree evaluation and closures](#4-tree-evaluation-and-closures)
5. [Scalability and material compilation](#5-scalability-and-material-compilation)
6. [GPU storage and scheduling](#6-gpu-storage-and-scheduling)
7. [Lighting and ray tracing](#7-lighting-and-ray-tracing)
8. [Legacy and interchange material conversion](#8-legacy-and-interchange-material-conversion)
9. [Implementation in a visibility-buffer renderer](#9-implementation-in-a-visibility-buffer-renderer)
10. [Implementation roadmap and validation](#10-implementation-roadmap-and-validation)
11. [References](#11-references)

## 1. Design goals

Substrate replaces a fixed catalog of surface shading models with a restricted language for describing matter and composing scattering responses. Its central abstraction is a **slab** (an optical interface over a medium), combined using **operators** (primarily horizontal mixing, vertical layering and coverage weighting). The authoring graph is compiled to a tree; the evaluated tree produces a collection of **closures** that can be consumed by the renderer. A closure is a compact parameterized scattering response plus the contextual weights/attenuation needed to evaluate it; it need not correspond to just one microfacet lobe.

Traditional material editors already allow complex texture/value graphs. This is not what makes Substrate different. Those graphs often end in one fixed shading model with a prescribed set of inputs, and layers interpolate those inputs before lighting. Substrate adds composition *of scattering behavior*, with a bounded and optimizable material representation between authoring and lighting.

| Issue | Fixed shading model | Substrate-like system |
|---|---|---|
| Combination of effects | Explicit shader variant for coat + SSS + anisotropy, etc. | Combine slabs and enable features independently, subject to renderer limits. |
| Spatial material mixtures | Interpolate parameters or choose one model per pixel. | Evaluate both material responses with area weights. |
| Layering | Special-purpose coat approximation. | Ordered layers with transmission, energy attenuation and independent normals. |
| Storage | Fixed fields, often overloaded by model ID. | Common compact case and variable feature/closure storage. |
| Scalability | Manual simplified materials or model-specific switches. | Compiler merges subtrees and removes optional features to fit budgets. |
| Interchange | Translate a richer material to a chosen model. | Translate supported material topology into operators and slabs. |
| Cost | Predictable storage and simple decoding. | More compiler, classification, storage and evaluation complexity. |

The SIGGRAPH talk motivates this using metal mixed with scattering plastic, coated subsurface materials, perpendicular anisotropic threads underneath plastic, and metalness transition artifacts (PDF pp. 3–10 [1]). A system with independently composable features avoids a combinatorial explosion in *engine-authored shading models*, but does not eliminate combinations, shader code size, or lighting work. Those costs must be managed explicitly.

### 1.1 Scope of Unreal's approach and subsequent evolution

The 2023 presentation primarily describes what is now called the **Adaptive GBuffer**. Epic's later documentation distinguishes two backends: a fixed-size **Blendable GBuffer**, which reduces authored topology to one closure and a legacy-compatible shading-model representation, and an **Adaptive GBuffer**, which preserves multiple closures and a varying layout. New projects since UE 5.7 enable Substrate by default, usually with Blendable storage; upgraded projects opt in. Adaptive is the backend to study for full composition. [2,3,5]

The material representation is therefore separable from its storage/evaluation backend. A renderer can adopt the language and compiler first, without implementing every advanced optical effect or a dynamic GBuffer at once. A constrained authoring vocabulary is also not the same as a completely general shader language or arbitrary MaterialX BSDF graph. Hair, eyes, water and some non-surface domains retain specialized treatment in Unreal. [2]

## 2. Slabs and optical models

### 2.1 Physical interpretation

A slab represents a locally planar piece of matter with a rough interface and a medium below it. Its normal and tangent describe the interface; its medium parameters determine absorption, scattering and transmission. The bottom-most slab may correspond to a thick geometric object, or a thin sheet with an explicit thickness. Upper slabs have authored thickness rather than requiring independent geometric surfaces.

```text
            light / view
                   ↘     ↗ surface reflection
      air     ~~~~~~~~~~~~~~~~~  microfacet interface (N, T, F0, roughness)
                   ↘  • ↗
      medium    •  ↘ •          scattering / absorption
                   ↓
      -------------------------  slab thickness d
                   ↓ transmission to lower layer
```

The slab's physical parameterization is important not only for appearance but also for simplification: different slabs have common parameters that can be merged approximately in a predictable way.

### 2.2 Interface: reflection and optional lobes

The following is the model family described in the presentation, not a verbatim specification of the current UE shader. [1, PDF pp. 15–24]

| Parameter | Interpretation / use |
|---|---|
| `F0 : float3` | Linear RGB normal-incidence reflectance. Neutral and low for most dielectrics, often colored/high for conductors. |
| `F90 : float3` | Artist-controlled grazing reflectance chromaticity; UE's 2023 model constrains grazing intensity, not a fully physical conductor Fresnel model. |
| `roughness` | Primary microfacet roughness; also affects base diffuse roughness. |
| `normal`, `tangent`, `anisotropy` | Local shading basis; anisotropic GGX permits different widths along tangent/bitangent. |
| `secondRoughness`, `secondWeight` | Optional second GGX lobe for hazy reflections or a longer specular tail. |
| `fuzzColor`, `fuzzAmount`, `fuzzRoughness` | Surface asperity/sheen layer over the main interface. |
| `glintDensity`, `glintUV` | Optional finite-microfacet appearance with footprint-dependent filtering. |
| `specularProfile` | Optional angular tint lookup for measured/art-directed effects. |
| `emission` | Radiance generated by the material; keep its energy accounting separate from reflected light. |

A suitable baseline BRDF is the usual GGX microfacet model:

$$f_s(\omega_i,\omega_o)=\frac{D(h)G(\omega_i,\omega_o)F(\omega_i,h)}{4|N\cdot\omega_i||N\cdot\omega_o|}.$$

Schlick Fresnel (illustrative general form):

$$F(c)=F_0+(F_{90}-F_0)(1-c)^5.$$

UE's F90 has additional constraints. Do not interpret this formula alone as its exact implementation. For a dielectric of relative IOR $\eta$ in air, $F_0=((\eta-1)/(\eta+1))^2$, so $\eta=(1+\sqrt{F_0})/(1-\sqrt{F_0})$ for the branch $\eta\ge1$. For arbitrary neighboring media, use their IOR ratio; conductor IOR is complex and cannot be reconstructed from RGB F0 alone. A new engine could retain IOR explicitly for transmission and choose a more accurate conductor Fresnel representation when needed.

For perceptual roughness $r$, a conventional GGX mapping is $\alpha=r^2$ (clamped away from zero). Define anisotropic $\alpha_x,\alpha_y$ with one consistent convention. The 2023 talk cites Kulla and Conty's anisotropy parameterization. The second specular lobe can be a convex combination of two energy-corrected GGX responses, not two unrestricted full-strength reflectors. Fuzz follows the multiple-scattering sheen family cited in [8]; account for energy it diverts before evaluating the surface beneath. Glints converge to the smooth distribution statistically as footprint grows; they require derivatives/footprint, not just a random per-pixel highlight.

### 2.3 Energy accounting

Single-scattering microfacet models lose energy at high roughness because some rays reflect onto other microfacets. UE describes multiple-scattering compensation following Turquin and uses directional-albedo tables to budget transmitted energy [1, p. 24; 7]. These are different problems: correcting lost energy in the interface does not automatically ensure the diffuse medium or lower layer receives only the remaining energy.

A useful abstraction is the directional-hemispherical reflectance

$$E(\omega)=\int_{\Omega^+} f_s(\omega,\omega')|N\cdot\omega'|d\omega'.$$

For a nonabsorbing interface, $1-E(\omega)$ is a useful estimate of the energy entering the medium, with appropriate treatment of transmission and IOR. For absorbing conductors, nonreflected energy is not necessarily available as transmission. Use per-channel energy estimates where needed. Bake/integrate the same BRDF you evaluate; inconsistent LUTs can brighten layered surfaces and break furnace tests. Distinguish microfacet multiple scattering (within an interface) from interlayer multiple reflections (between interfaces); the latter was identified as future work in the 2023 talk.

### 2.4 Medium parameterization

The medium uses RGB mean free path (MFP), diffuse albedo, phase anisotropy, and physical thickness. For homogeneous transport, define extinction $\sigma_t=\sigma_s+\sigma_a$, MFP $\ell=1/\sigma_t$, single-scattering albedo $a=\sigma_s/\sigma_t$, so $\sigma_s=a/\ell$, $\sigma_a=(1-a)/\ell$. All these operations may be per color channel. The uncollided transmittance through distance $s$ is

$$T(s)=\exp(-\sigma_t s)=\exp(-s/\ell).$$

**Important:** the authored diffuse albedo of Substrate is a multiple-scattering/infinite-medium appearance parameter in the 2023 thin-volume LUT derivation (PDF p. 89). It is not automatically identical to single-scattering albedo. Recover the latter via a fitted inverse transport model, e.g. the approach cited from Kulla/Conty; do not blindly substitute BaseColor for $a$. Also, uncollided transmittance using extinction is distinct from total scattered transmission. In a purely absorbing medium extinction equals absorption; for scattering media the chosen approximation must consistently allocate scattered energy.

To map an artist's absorption tint `Tref` at reference distance `dref` to absorption coefficients:

```hlsl
float3 sigmaA = -log(clamp(Tref, 1e-6, 1.0)) / dref;
float3 T = exp(-sigmaA * distance);
// Pure absorption: MFP = 1 / sigmaA (infinite for Tref == 1).
```

MFP equal to thickness yields $e^{-1}\approx0.368$ uncollided transmission at normal incidence. For a ray inside a planar slab, approximate its travel distance by $d/|N\cdot\omega_{inside}|$, with refraction and grazing-angle handling. Never mix centimeters and meters: current UE authoring docs use centimeters, whereas the talk's LUT normalization uses a 1-meter reference. Pick a canonical unit and convert only at boundaries. [1,2]

### 2.5 Four optical regimes

The talk splits the appearance space into four cases (PDF pp. 25–33):

| Regime | Physical motivation | UE 2023 approximation |
|---|---|---|
| Local opaque diffuse | Transport distance is unresolved by pixel footprint; negligible visible transmission. | Roughness-dependent retroreflective diffuse model (Chan). |
| Optically thick subsurface | Object remains opaque but lateral scattering is spatially resolvable. | Screen-space diffusion for raster, random walk for RT/PT; wrap-lighting fallback. |
| Optically thin scattering | Some light crosses the medium and some scatters back. | Analytical attenuation and precomputed scattering LUT, chiefly for coatings. |
| Non-scattering translucent | Absorption/refraction without appreciable medium scattering. | Beer-Lambert attenuation; colored compositing. |

Optical thickness ($d/\ell$) and projected pixel footprint relative to transport distance are separate quantities. A far-away SSS surface can appear locally diffuse while retaining its diffuse color. Use a footprint criterion to transition the method smoothly; do not treat the four regimes as a hard switch on MFP alone. In UE's original design, spatial SSS is restricted to the bottom visible slabs. Current docs expose wrap, two-sided wrap, diffusion, and simple volume modes; upper layers use the simple-volume-compatible representation. [2]

The original thin-medium method uses a 4D LUT of reflected/scattered luminance indexed by single-scattering albedo, normalized MFP (or optical thickness), N·L, and N·V. RGB can require separate lookups. It stores returned energy, not the full spatial point spread; this misses distant haze/blur. The later docs refer to a fitted scattering model; its exact implementation should be checked in the targeted engine revision. [1 pp. 30,89; 2]

### 2.6 Thickness and refraction

- Upper slabs: explicit top-layer thickness attached to vertical composition.
- Thin bottom surfaces (leaf, cloth, thin sheet): material-provided thickness.
- Thick bottom surfaces: geometric travel distance; raster needs an approximation (constant, thickness map, distance field, shadow/depth proxy); ray tracing can measure a boundary intersection.

Rough refraction through an interface is distinct from scattering in the medium. The 2023 raster implementation estimates angular spreading with a LUT and postprocess blur; for opaque coatings it can separate top and lower lighting into buffers, blur the lower response, and recombine. Roughness tracking approximates the additional apparent roughness of a lower interface. Do not confuse these with exact interlayer refraction or spatially displaced normal sampling. Current docs still label opaque rough reflection/refraction experimental. [1 pp. 23,54; 2]

## 3. Composition operators

### 3.1 Coverage, transmittance and throughput

Coverage $C\in[0,1]$ is the probability/area fraction that matter is present. Transmittance $T\in[0,1]^3$ measures passage through the occupied matter. Their combined one-way throughput is

$$Q=(1-C)+CT.$$

This is why reducing thickness is not the same as removing coverage. A zero-thickness clear coat may still have a modeled reflecting interface; zero coverage removes that interface entirely. A material compiler must not collapse those two cases into a conventional opacity scalar.

The following aggregate formulas describe **one-way straight-through statistics**, not the complete reflected BSDF. They correspond to the appendix of the talk (PDF pp. 91–94), with explicit normalization of conditional transmission below. Keep $U=CT$ internally if convenient to avoid a division near zero coverage.

### 3.2 Horizontal mixing

`Mix(A, B, w)` means that a footprint covers alternative materials, with B occupying fraction w.

$$f_{mix}=(1-w)f_A+w f_B.$$
$$C=(1-w)C_A+w C_B,$$
$$U=(1-w)C_A T_A+w C_B T_B,\quad T=U/C.$$

If C=0, set T to a defined convention (e.g. 0), since its conditional value is unused. Equivalently, $Q=(1-w)Q_A+w Q_B$. Evaluate the actual BSDF mixture or approximate it by parameter blending only when necessary. Normals, roughnesses, and nonlinear Fresnel/energy terms should generally remain separate at full quality. This is useful for metal/dielectric boundaries, layered terrain *spatial* transitions, paint damage, and fabric with interwoven thread directions.

### 3.3 Coverage weighting

`Weight(A, w)` changes the presence of a whole subtree, without changing its matter properties:

$$C'=wC_A,\quad T'=T_A,\quad Q'=1-w+wQ_A.$$

If the subtree is coated on another material, the uncovered part reveals the base. Its reflected/emitted contribution is weighted by coverage. If the subtree is at the root, the uncovered fraction belongs to the background. Masked raster materials may use a binary alpha test or stochastic cutout instead of alpha compositing.

### 3.4 Vertical layering

`Layer(Top, Bottom, thickness)` places one matter description over another. It is ordered, not commutative. For independent coverages, the probability of encountering any material is

$$C=C_t+C_b(1-C_t).$$

Probability-weighted occupied transmission (the sum in the talk's appendix):

$$U=C_t(1-C_b)T_t+(1-C_t)C_bT_b+C_tC_bT_tT_b.$$

Conditional occupied transmission is $T=U/C$ if C>0; the 2023 appendix slide 92 writes the probability-weighted sum as `T` without an explicit divide. Here we name it U and normalize, to preserve the earlier distinction between conditional transmittance and total throughput. This is an algebraic clarification for the proposed implementation, not a claim about the exact UE variable convention. Overall throughput is $Q=(1-C)+U=Q_tQ_b$.

These equations assume independent coverage. If the top and bottom use correlated masks, they can produce an incorrect intersection probability. E.g. two identical 50% cutout masks cover 50% jointly, not 75%. Consider exact mask evaluation, a correlated representation, or explicitly document the approximation.

For a fully covered coating and a single lower reflection, a schematic directional approximation is

$$f_{layer}(L,V)\approx f_t(L,V)+\tau_t(L) f_b(L',V')\tau_t(V),$$

where $\tau$ accounts for entry/exit attenuation and Fresnel transmission, and primed directions represent refracted directions if supported. This omits refraction Jacobians and radiance/importance IOR conventions, masking correlations, multiple interlayer reflection, and other transport effects; it is not a complete layered BRDF. Under partial coverage with fixed micro-area occupancy for both directions, an elementary two-way attenuation is $(1-C_t)+C_t\tau_t(L)\tau_t(V)$, not blindly $Q_t(L)Q_t(V)$ (which treats crossings as independent). The talk compresses such path statistics into an approximate closure representation; it does not provide all directional weighting equations. Preserve that distinction when implementing a new approximation.

### 3.5 Other operators

Epic's newer docs also describe additive composition (not necessarily energy conserving) and selection (a single chosen, parameter-blended branch). These should be explicit, separate semantic operations, not disguised versions of mixing. Stochastic selection is useful to constrain per-pixel closure count, but creates noise and requires suitable sampling/filtering. [2]

## 4. Tree evaluation and closures

### 4.1 What the material shader produces

A value graph computes textures, normal maps, procedural patterns, optical parameters and blend weights. A separate typed composition graph defines what those values mean. For example:

```text
Layer(topThickness = 0.00015 m)
├── Slab: tinted dielectric varnish
└── Mix(w = scratchMask)
    ├── Slab: brushed metal
    └── Slab: diffuse scattering plastic
```

The topology is known at compilation time in the original UE approach; the weights and slab parameters vary per shading point. A DAG used in authoring can share value expressions, but a slab used in two different layer contexts has different attenuation and cannot always share a single resulting closure. Compile to contextual tree instances or a bounded equivalent IR.

### 4.2 Bottom-up pass: aggregate operator statistics

1. Evaluate all live slab parameters, bases and local transmission.
2. Visit operator nodes in postorder; calculate aggregate coverage, transmission, roughness/refraction summary and any required directional energy estimates.
3. At the root, retain coverage and total throughput for background compositing.
4. At vertical nodes retain the top subtree's summary for use by lower descendants.

These aggregates are not replacement BRDFs for all the children. They summarize how the subtree affects material beneath it. A mix of several partially covered overlying layers could create many distinct optical paths to a single base slab. UE uses statistical aggregation so the base can still yield one closure rather than a separate closure per possible path. [1 pp. 44–58]

### 4.3 Context propagation: each leaf to root

The presentation describes walking each leaf through its ancestors, collecting:

- `ToViewThroughput`: accumulated view-path attenuation and mix/coverage weight.
- `TopTransmittance`: a representative attenuation of material above the leaf, remappable to light direction at lighting time.
- Effective roughness and refraction/blur information; other energy terms and local features.

For the example above, varnish has no covering material; metal and plastic get complementary mixture weights and attenuation from varnish. UE computes these contextual quantities during material evaluation, not by evaluating the original tree for every light. A new implementation could instead use a root-to-leaf pass carrying context, if equivalent and easier to schedule. The talk does not fully specify all propagation equations, roughness tracking, directional remapping or simplification heuristics. The following is illustrative pseudocode, not Epic shader code:

```cpp
struct Aggregate { float coverage; float3 occupiedT; /* roughness, refraction */ };
struct Context   { float weight; /* upper-layer transfer, effective roughness */ };
Aggregate aggregates[MAX_NODES];
// Emit material-specific straight-line code or bounded traversals.
for (Node n : postorder) aggregates[n.id] = Summarize(n, aggregates);
void Emit(Node n, Context ctx) {
    switch (n.kind) {
    case Slab:   if (Contributes(n, ctx)) EmitClosure(n, ctx); break;
    case Mix:    Emit(n.a, ScaleWeight(ctx, 1-n.w));
                 Emit(n.b, ScaleWeight(ctx, n.w)); break;
    case Weight: Emit(n.a, ScaleWeight(ctx, n.w)); break;
    case Layer:  Emit(n.top, ctx);
                 Emit(n.bottom, ApplyCover(ctx, aggregates[n.top], n.thickness)); break;
    }
}
```

The shown recursion is a compiler/CPU conceptual model, not a recommendation to use recursive HLSL. Keep mixture weight separate from covering-medium transmission, and do not multiply the same weight on both light and view paths. Directional transfer might include Fresnel directional albedo, path-length rescaling, and roughness broadening. For a homogeneous fully covered absorbing layer, normal transmission can be rescaled to angle via $T(\mu)=T(1)^{1/\mu}$ with $\mu$ the internal cosine; a mixture of different absorbing paths does not obey that identity exactly. Use appropriate bounds and compare with reference transport.

### 4.4 Closure representation

A closure is a leaf's optical response *in context*, e.g. local F0/albedo, basis index, feature bits, roughness, optional medium parameters, contribution weight, upper-layer attenuation. A separate root summary is used for compositing. The closure can internally have several lobes (diffuse, specular, secondary GGX, fuzz, transmission). Consequently, “three closures” is not the same thing as “three specular lobes.”

At lighting time decode each active closure, evaluate its BRDF/BTDF with the correct local basis and weights, and sum contributions. Spatial scattering, rough refraction, emission and background compositing require additional routing. This is an approximation of the full material transport, not a generic exact solver for arbitrary layered geometry.

## 5. Scalability and material compilation

### 5.1 Compilation stages

The original implementation computes a worst-case topology and flattens tree processing into shader code; it collects unique tangent bases and feature usage and estimates byte requirements. The presenters cite shader compiler issues with general dynamic tree loops. [1 p. 55] This is an implementation tradeoff, not a theoretical requirement to prohibit all dynamic graphs.

A proposed compiler pipeline:

```text
Authoring DAG
  → validate domains, units, types, cycles
  → lower legacy / standard-surface nodes into slab + operator IR
  → constant fold, remove unreachable branches, deduplicate value expressions
  → analyze feature masks, unique bases, worst-case closure and byte counts
  → simplify to target budget / backend capabilities
  → generate material-evaluation shader and layout metadata
  → runtime evaluate, cull inactive closures, choose smallest legal encoding
```

Static pruning removes zero-weight branches and unused feature work. Runtime pruning removes closures that have zero contribution (zero coverage/weight, or completely hidden by opaque coverage). For near-zero culling use conservative bounds and explicit thresholds; otherwise glancing highlights, colored channels or small but bright emissive components can disappear. Do not cull a transparent upper layer solely because its own reflected radiance is negligible: it can still affect lower closures.

### 5.2 Statistical aggregation versus parameter blending

These are two different simplifications:

- **Statistical transport aggregation:** compresses the effect of covering subtrees to avoid combinatorial path growth, while retaining their visible leaf closures.
- **Parameter blending:** collapses multiple visible slab responses into one approximation, reducing closure count and data size. It sacrifices appearance fidelity even if transport aggregation is already in use.

The talk's default simplifier merges deep subtrees first, with empirical rules for horizontal and vertical operators; it can also disable features. Its example progresses from three closures / 72 bytes to two / 48 bytes to one / 12 bytes (PDF pp. 60–64). Modern UE exposes closure count and byte budgets and parameter blending on operators. [2]

For a horizontal mix, diffuse albedo and F0 may be interpolated independently; normalize blended normals, use a robust frame merge, fit effective roughness in a suitable domain. Interpolating roughness is not equivalent to interpolating GGX lobes. A sharp and a wide highlight often need two lobes. For vertical layers, fit an effective interface/medium to angular response samples, preserving dominant normal/F0 and approximating the second lobe if possible. Do not simply average coat and base as if they were alternative surface patches. The original talk does not publish the complete UE fitting rules.

A custom simplifier could score candidate merges by estimated appearance error per byte or closure saved, prioritizing authored protected features; start with deterministic deepest-first for ease of implementation. Maintain stable material IDs/layouts across frames or quality changes; avoid abrupt runtime topology LOD changes without temporal filtering. Compile tiers such as one closure, two closures, four closures, plus optional feature ceilings. These numbers are suggested, not Unreal limits.

### 5.3 Current UE storage modes

The fixed-format backend deliberately sacrifices expressiveness. The adaptive backend can be constrained by project/platform closure limits and `r.Substrate.BytesPerPixel` (documented default 80), with `r.Substrate.MaxClosureCount` and `r.Substrate.BlendableGBuffer` as relevant controls. Feature support varies; use the target version's documentation. [2] Do not assume the 2023 packing tables are identical to today's implementation. Modern docs list some inconsistent details about haziness availability in Blendable mode, so verify feature compatibility in the chosen revision rather than relying on the priority list alone.

## 6. GPU storage and scheduling

### 6.1 Adaptive material buffer

The talk's GBuffer is a per-pixel stream of 32-bit words stored across slices of a uint texture array. Its header determines layout, number of closures and bases; the rest contains closure records with optional fields and shared bases. Auxiliary top-layer normal/roughness and SSS data service passes that do not need the entire material. This is **variable record length inside a maximum-sized addressable storage**, not necessarily heap allocation of precisely N bytes for each pixel.

Original UE design maps the first three word slices onto render targets and writes overflow slices via UAVs. Allocation grows as needed for visible material requirements and does not immediately shrink, reducing reallocation stalls. It can skip unused words, lowering actual writes/reads without automatically reclaiming resident memory. [1 pp. 66–80]

Example sizes from the supplied slides (2023, not current ABI):

| Material | Data per pixel in illustrated layout |
|---|---:|
| Simple diffuse/F0/roughness | 12 B |
| Single slab with haziness example | 20 B |
| Complex opal material with three closures | 76 B |

The simple layout image (PDF p. 71) shows 2 bytes header + 6 bytes closure + 4 bytes top-layer data. The complex layout (p. 73) shows 4 bytes header + two 4-byte tangent bases + 64 bytes closure data. Example quantization (p. 75): F0 7/7/6 bits RGB, diffuse albedo 7/7/6 bits sRGB, fuzz amount 6 bits, with dithering; anisotropic basis can use two octahedral encodings in a 32-bit word (p. 18). Implement quantizers with round-trip tests, perceptual/linear color conversions and temporal stability checks; don't assume these historical layouts are the UE 5.9 ABI.

### 6.2 Memory capacity versus bandwidth

For a dense buffer, capacity = width × height × allocated bytes/pixel. The following is arithmetic for a hypothetical single allocation, not measured UE total VRAM or extra memory on top of all other GBuffer resources:

| Allocated B/pixel | 1920×1080 (MiB) | 3840×2160 (MiB) |
|---:|---:|---:|
| 12 | 23.7 | 94.9 |
| 32 | 63.3 | 253.1 |
| 48 | 94.9 | 379.7 |
| 80 | 158.2 | 632.8 |

The 2023 talk's actual illustrative 1080p allocations (PDF p. 79) were 32 MB for its legacy material buffers, 58 MB for its Substrate material + top-layer buffers; the slide explicitly notes extra SSS storage and that allocated bytes are not all written. Treat these as historical configurations, not a prediction for your renderer. An occasional hero material can force dense capacity for the whole screen even if only a few pixels write long records.

### 6.3 Classification and lighting dispatch

After material evaluation, scan compact pixel headers to assign screen tiles to complexity classes. The original scheme uses Simple, Single, Complex, and Complex Special. Modern UE docs group features into similar classes, with anisotropy and glints belonging to more demanding paths. Classify actual surviving closures, not the worst case of the authored material. Build tile lists/indirect dispatch arguments; dispatch specialized lighting shaders to keep high-register complex code out of the simple case. A tile with a mixture of classes may be assigned to its highest class or processed in separate masked lists, depending on workload. Dispatching complex tiles first can help avoid a long GPU tail (talk p. 78).

The 2023 PS5 fullscreen-material benchmark (1080p, milliseconds, PDF p. 78) illustrates the motivation:

| Material | Legacy material | Legacy lighting | Substrate material | Substrate lighting |
|---|---:|---:|---:|---:|
| Metal | 0.08 | 0.20 | 0.10 | 0.20 |
| Cloth | 0.09 | 0.21 | 0.12 | 0.25 |
| SSS | 0.09 | 0.22 | 0.15 | 0.24 |
| 2 layers | — | — | 0.23 | 0.58 |
| 3 layers | — | — | 0.31 | 0.79 |

Reported classification cost was 0.03 ms (slide also lists 0.18 ms async); shader VGPR counts were 40/56/128 for Simple/Single/Complex. These are from a specific historical console test, not full-frame timing or expected performance on other hardware. The cloth models differ. The key observation is that specialized lighting keeps the common path inexpensive while complex material work scales with visible closure count.

### 6.4 Pipeline constraints

The 2023 implementation requires a depth prepass because arbitrary UAV writes are not resolved by render-target depth arbitration in the same manner; it uses DBuffer decals because encoded closure data cannot be hardware alpha blended as ordinary linear GBuffer attributes. A visibility-buffer resolve already evaluates the winning opaque surface, so it avoids the specific competing raster UAV-write problem. It still needs a defined decal composition stage and synchronization before lighting. Later Blendable UE mode permits traditional blendable decals; Adaptive still requires DBuffer in Epic's current docs. [1,2]

## 7. Lighting and ray tracing

### 7.1 Direct and environment evaluation

Expose a common closure API for direct and environment lighting. Conceptually:

```cpp
struct MaterialResponse { float3 diffuse, specular, transmission, emission; };
MaterialResponse EvaluateMaterial(ClosureList list, LightSample l, float3 V) {
    MaterialResponse out = Zero();
    for (Closure c : list) {
        // Includes local N/L, BRDF/BTDF, contextual weight and upper-layer transfer.
        out += EvaluateScattering(c, l, V);
    }
    return out; // emission is added separately, once per surface evaluation
}
```

Keep angular terms, normal conventions, visibility and PDFs explicit. Direct shading normally uses a light direction different from the view direction, so precomputed view throughput alone is insufficient. An area light may have to be integrated or sampled for multiple closure normals/roughnesses. Environment lighting needs closure-specific prefiltered radiance, split-sum terms or BSDF sampling; a single reflection vector cannot faithfully represent two differently oriented glossy layers. Store representative top-surface attributes for SSR, AO, and reprojection, but expose richer data where those passes need it. Separate spatial SSS accumulation from specular, and prevent postprocess blur from redistributing light between unrelated materials without appropriate rejection.

Current Epic programmer docs identify `Substrate.ush`, `SubstrateRead.ush`, `SubstrateEvaluation.ush`, `SubstrateDeferredLighting.ush`, and `SubstrateForwardLighting.ush`, as well as `SubstrateUpdateTree`, `SubstrateEvaluateBSDFCommon`, and `SubstrateEvaluateForEnvLight`. These are useful entry points if reviewing a licensed UE checkout; the publicly documented API is version-dependent. `SceneTextureLookup` on Adaptive exposes only the first closure, illustrating why old single-surface consumers need explicit semantics. [3]

### 7.2 Forward/translucent rendering

Forward shading evaluates closures in registers (or an appropriate local representation) without a persistent GBuffer. Root throughput determines background compositing independently from surface reflection. For nonrefracting colored transparency, the fundamental premultiplied composition is

$$L_{out}=L_{surface}+Q_{root}L_{background}.$$

Here surface radiance already includes coverage weighting. Dual-source blending can implement RGB destination multipliers on supported hardware. For multiple transparent layers with ordinary ordered compositing, apply the same equation back to front; refraction requires different background sample coordinates. A PPLL or another order-independent transparency scheme can store premultiplied radiance and RGB throughput, then compose in depth order; it cannot generally solve mutually refracting transparent objects exactly. Keep additive particle blending as a separate explicitly nonphysical mode.

### 7.3 Hardware ray tracing and path tracing

In the 2023 design, UE targets a 64-byte ray payload. Lumen's material at a ray hit is fully simplified to one closure for its GI use case; the path tracer stochastically selects one closure using directional albedo importance, transmitting that closure and selection information instead of the full list. This trades increased sample variance for payload size and execution cost. [1 p. 77] These are reported design choices, not a guarantee of current Lumen or PT internals.

For a material response $f=\sum_i f_i$, selecting i with $p_i>0$ wherever $f_i\ne0$ and returning $f_i/p_i$ is an unbiased estimator of that sum at a fixed direction. If subsequently sampling a direction from $q_i$, the joint density is $p_iq_i$. For mixture-based BSDF sampling the marginal directional PDF is $q(\omega)=\sum_i p_i q_i(\omega)$; when evaluating the full BSDF or doing MIS with light sampling, use the matching marginal PDF (or a rigorously derived component-wise MIS scheme), not an arbitrary selected-lobe PDF. Delta components require discrete probability handling. Keep probability support, transmission IOR factors, shading-normal correction and geometric sidedness consistent. A closure-sampling estimator cannot correct bias introduced by approximating the layered response itself.

Alternative for a DX12 renderer: use compact hit metadata and deferred material evaluation in a wavefront path tracer, or use inline ray queries and evaluate the material at the hit. This avoids assuming that every path tracer must pass a complete material through a 64-byte payload. Evaluate all closures at first, establish reference results, then benchmark stochastic selection and payload reduction.

## 8. Legacy and interchange material conversion

The practical advantage is that legacy materials can remain a source-level authoring interface, with a translation layer into slabs. Epic documents compile-time translation of unmodified legacy material graphs and optional permanent conversion of graphs in the editor. [2]

### 8.1 Metallic/roughness inputs

For linear RGB base color B, metalness m and Unreal's legacy scalar specular s, the conventional UE mapping is:

```hlsl
float3 diffuseAlbedo = B * (1.0 - m);
float3 F0 = lerp(0.08 * s, B, m);
// For a glTF-style dielectric without an extension: F0_d = 0.04 (IOR 1.5).
```

Preserve roughness, normal/tangent, emission, AO, and cutout inputs with their original color-space and filtering conventions. Default UE specular 0.5 maps to F0=0.04. This preserves the standard parameter mapping, not necessarily bit-identical appearance if you change diffuse, masking, multiple scattering or energy compensation models. For exact migration, implement a compatibility evaluator and compare to legacy outputs. [2,6]

A key advantage is independent diffuse and F0 interpolation. For metal A with B=(0.9,0.6,0.2), m=1, and dielectric B with B=(0.1,0.4,0.1), m=0 and F0=0.04, a 50% area mix yields parameter-approximate diffuse=(0.05,0.20,0.05) and F0=(0.47,0.32,0.12). Interpolating the original metallic/base color inputs first yields base=(0.50,0.50,0.15), m=0.5, diffuse=(0.25,0.25,0.075), F0=(0.27,0.27,0.095), which spuriously adds metal color to diffuse and plastic color to specular. Full closure mixing can also preserve separate roughnesses and normals. Existing packed metallic textures do not magically recover the missing unmixed endpoint colors; retain legacy translation for those assets or reauthor separate material layers.

### 8.2 Mapping fixed shading models

The following are recommended migration recipes informed by the talk and Epic's public nodes, not a comprehensive listing of the actual legacy conversion code.

| Legacy material | Slab/operator representation | Compatibility caveat |
|---|---|---|
| Default lit dielectric | Single slab: diffuse=B, dielectric F0, roughness, normal | Match existing diffuse and specular models if exact parity matters. |
| Metallic | Single slab: diffuse=0, F0=B, roughness | F90/complex IOR optional; do not invent measured optical constants. |
| Anisotropic | Default slab + signed anisotropy and tangent | Match tangent conventions and roughness mapping. |
| Clear coat | `Layer(Weight(coat, amount), base, d)` or optimized coat closure | Legacy coat may use different Fresnel and attenuation; preserve bottom normal. |
| Subsurface / skin | Base slab with RGB MFP or diffusion profile; legacy wrap where appropriate | Convert radius/profile to canonical length units; tint is not uniquely a scattering coefficient. |
| Two-sided foliage | Thin slab with two-sided wrap, thickness/coverage | Keep mask and backface normal conventions separate; legacy transmission tint may be empirical. |
| Cloth | Slab + fuzz/sheen; optional anisotropy or multiple woven slabs | Cloth mask and historical BRDF may need a compatibility mode. |
| Glass / thin translucent | Dielectric interface + absorption MFP; thickness, forward colored transmittance | Legacy opacity may mix material presence, transmission and artistic dimming; no unique inverse. |
| Unlit | Emissive-only response or dedicated unlit closure | No lighting; preserve premultiplied coverage/additive semantics. |
| Hair | Dedicated strand BSDF with fiber tangent and scattering parameters | Surface GGX slabs cannot model fiber scattering accurately. |
| Eye / water | Dedicated specialized closure or domain | Preserve geometric/refraction/volume features outside generic slab. |
| Terrain layers | Horizontal mix, or parameter-blended common slab | Height blending may control mix mask; preserve material-specific normals/roughness when affordable. |

For legacy Skyrim-style specular/glossiness materials, convert RGB specular reflectance directly to F0 if it truly denotes linear reflectance; convert glossiness via the original distribution (1-gloss is only correct for a particular authoring convention). Some assets use empirical specular power/intensity, tint, environment map scale, or shader flags rather than physical reflectance. Maintain a versioned per-shader-family translator and image-based regression cases. A Phong exponent can be approximately fit to GGX by matching highlight width or integrated appearance; do not claim that exponent-to-roughness is universally exact.

### 8.3 MaterialX, glTF and OpenPBR

Use the slab IR as an import target, not as a replacement for interoperable authoring standards. OpenPBR defines its own structured surface model, including base, coat, fuzz, transmission and scattering. Translate its prescribed composition and weights into slab operators and feature parameters; material exchange is not merely copying similarly named pins. UE's MaterialX documentation specifically distinguishes adaptive multi-response representation from fixed-format limitations. [4,9]

- glTF metallic-roughness: map as above, respecting sRGB/linear texture channels. Clearcoat, sheen, transmission, volume, IOR, specular, anisotropy, iridescence require extension-aware conversion. Do not treat glTF transmission as alpha coverage. Convert attenuation color/distance into absorption and retain volume thickness.
- OpenPBR/Standard Surface: lower metal/dielectric mixtures, separate coat and fuzz, map medium properties using each model's definitions; preserve thin-walled behavior and emission. Use a special approximation or dedicated feature when the exact lobe is unavailable.
- General MaterialX or MDL graphs: translate the supported subset of closure nodes and operators. Some procedural graphs, distributions, measured materials and arbitrary scattering compositions cannot be represented without extending the IR or baking/approximating them. Report unsupported nodes, fallback and fidelity loss.

For all importers preserve source material metadata so conversion can be redone when the renderer gains features. Avoid destructive conversion of existing assets. Add a material preview and inspector that exposes resulting closure count, storage size, and conversion warnings.

## 9. Implementation in a visibility-buffer renderer

This section is a proposed architecture for a custom DX12 renderer with visibility-buffer material resolve, compute lighting, stochastic direct illumination, and possible path tracing. It is not a description of Epic's implementation.

### 9.1 Separate geometry visibility, material evaluation, and lighting

```text
Scene geometry / meshlets
        ↓
Visibility rasterization (triangle/instance ID, depth, motion)
        ↓
Material resolve (reconstruct attributes, gradients, texture sampling)
        ↓
Evaluate slab parameters, reduce composition tree, emit active closures
        ↓
Compact common surface data + optional closure records
        ↓
Classify pixels/tiles, build indirect work lists
        ↓
Direct lighting, environment/GI, reflections, SSS and compositing
```

Your material resolve can write UAVs directly, because the visibility pass has already resolved depth ownership. Avoid recompiling geometry shaders for every material topology unless the geometry pass needs material-dependent alpha masking, displacement, tessellation, or WPO. In particular, alpha test must be available before visibility is committed, and ray tracing must have an equivalent any-hit or opacity-micromap representation where applicable.

The value graph consumes interpolated world/tangent-space attributes and analytic UV gradients. Sample normal and roughness textures at the correct footprint, including separate normal maps for coat and base. Deduplicate the underlying texture operations where possible; two closures sharing a base texture need not sample it twice. Distinguish geometric normal from every shading normal. Provide geometric sidedness and shading-normal handling for opaque, two-sided and transmissive BSDFs. Glints and normal variance filtering require explicit gradients in compute and suitable ray differentials/cones in ray tracing.

If material resolve is already binned by material ID or compile flags, extend bins with the material program identifier rather than sorting geometry by arbitrary BSDF topology. Classification after resolve should use *actual* per-pixel closure count and features, not authored material ID. This separates texture/shader locality from lighting complexity locality.

### 9.2 Choose an initial buffer design

Do not start by allocating a global dense 80-byte material buffer simply because UE documents that budget. For the visibility-buffer design, consider these alternatives:

| Design | Advantages | Disadvantages |
|---|---|---|
| Dense fixed-stride record with optional word planes | Direct addressing, simple bounds, easy debugging, good coherence | Capacity scales with worst-case per-pixel budget; unused planes may be resident. |
| Compact common record + overflow pool | Simple pixels need no pointer-chasing; reserve extra records only for complex pixels | Allocation/compaction, fragmentation, overflow handling, indirect fetches. |
| Material/feature-binned compact records | Dense coherent loads for homogeneous lighting kernels | Needs mapping from pixel to record; scatter writes and additional dispatch/scan. |
| Fused resolve + lighting | Avoids intermediate closure storage, ideal for some stochastic/forward paths | Repeated material evaluation or loss of reuse between GI/DI and other passes; increases register pressure. |

Recommended starting point: a dense common record and optional extension planes with a strict maximum; validate semantics, then profile whether a compact overflow pool pays off. One possible simple 16-byte record (illustrative, not a UE format):

| Word | Contents |
|---|---|
| 0 | Class/feature bits, encoded perceptual roughness, AO or reserved bits |
| 1 | Packed linear F0 RGB |
| 2 | Packed diffuse albedo RGB (with explicit encoding convention) |
| 3 | Octahedral shading normal |

Put shared geometry data, velocity, emission and depth in existing buffers or explicitly budget them. A multi-closure pixel needs a layout header, count, extension word offsets or a dense stride, per-closure feature/weight/attenuation, and shared normal/tangent basis table. Do not infer all of these will fit in the example simple header. Version packed layouts, document exact bit assignments, and assert decoder bounds. For overflow allocation, a two-pass count/scan/write scheme gives deterministic offsets but may require storing intermediate data or evaluating twice. A wave/tile-aggregated append allocator avoids extra passes but must handle capacity exhaustion safely; reserve a simple fallback encoding and record overflow telemetry. Never write an out-of-bounds partial closure.

Use separate flags for `needsSSS`, `needsColoredTransmission`, `hasMultipleNormals`, `needsGlints`, and `closureCount`. A normal/roughness proxy exported for screen-space consumers should have a documented meaning (top visible interface, dominant specular response, etc.). It is not a complete material.

### 9.3 Lighting and stochastic direct illumination

Start with a deterministic direct-light reference that sums every active closure for each sampled light. The lighting interface can be shared between direct illumination, GI, ray hit evaluation and forward translucency:

```cpp
// Proposed interfaces; not Unreal's API.
CompiledMaterial Compile(Graph, TargetCaps);
MaterialSample EvaluateMaterial(CompiledMaterial, SurfaceContext);
void EncodeMaterial(MaterialSample, PixelAddress);
MaterialSample DecodeMaterial(PixelAddress);
ScatteringResult Evaluate(MaterialSample, Direction L, Direction V);
BSDFSample Sample(MaterialSample, Direction V, RandomValues);
float Pdf(MaterialSample, Direction L, Direction V);
```

For stochastic DI, a light proposal should approximate the contribution of *all* active closures, not just the top-layer normal/roughness. An importance estimate can combine diffuse energy, specular directional albedo and roughness-aware lobe bounds. If using a reservoir or other importance sampler, use a consistent target and re-evaluate under the actual pixel's material. A proposal that ignores a lower specular lobe may still be unbiased if it has full support and proper weights, but variance can be severe. Do not reject lights using the top normal alone when lower normals or transmission can contribute. With one common visibility ray per light sample, multiple local reflection closures can often share the same visibility; transmission, shifted/refraction approximations and spatial scattering can require different handling.

Potential later optimization: stochastically select closures jointly with lights, or group compatible closures so they share evaluation and visibility. Keep the deterministic multi-closure path for testing. If selecting one closure, include its selection probability in the estimator; don't confuse sampling probability with material area coverage. Measure variance per contribution (especially narrow specular lobes) and time-to-quality, not just shader time.

### 9.4 Denoising and temporal history

A single roughness and normal may not adequately describe a material with two reflective layers or an SSS response. A denoiser guided solely by the top interface may smear sharp lower highlights or reject valid history. Consider outputting diffuse/specular/SSS separately, or dominant/secondary reflection signals when necessary. Track stable material identity and feature/topology changes; material weights animated across frames can change shading independently of motion vectors. If stochastic selection changes which closure is sampled each frame, do not treat that random choice as a persistent material identity. Use mixture-consistent guide attributes and test moving lights, dynamic coat masks, scrolling normals and disocclusions. Spatially separated specular signals may require separate roughness/normal guides. Do not add a blanket history rejection for any random selection change; it destroys convergence.

### 9.5 Decals, transparency, and virtualized geometry

- Evaluate material decals before emitting final closures. A dirt decal can be a partially covered diffuse top slab, whereas a painted decal can be a horizontal replacement of the underlying appearance. Legacy attribute decals can remain a parameter-space operation for compatibility. Distinguish these semantics explicitly.
- For linked-list transparency, store coverage-weighted source radiance and RGB throughput instead of only a scalar alpha. Sort by depth for simple colored transmission; refractive visibility and overlapping volumes require additional algorithms.
- Virtualized geometry, meshlet culling, and geometry LOD can remain largely independent of the closure IR. Material LOD based on screen footprint should be separate from geometry LOD, with stable transitions and correct derivatives. Keep masked visibility decisions compatible across main rendering, virtual shadow maps and ray tracing.
- A terrain material can use parameter blending for many low-cost layers and true horizontal closure mixing at important boundaries. Consider baking the cheap parameter fields into virtual textures while retaining separate high-frequency or strongly nonlinear closure features. A virtual texture cannot generally precompute arbitrary view/light-dependent scattering into ordinary base-color maps.

### 9.6 Compilation and resource lifecycle

Keep one versioned material IR and compile specialized evaluation variants only when capability sets require them. Use a canonical graph hash + target capability profile + layout version for material shader/cache keys. Bindless resource access can reduce per-material descriptor setup but does not remove specialization tradeoffs. Separate static topology/feature analysis from runtime texture or parameter changes so editing a color or weight need not recompile all variants. Use asynchronous pipeline compilation if supported by the renderer, with an explicit fallback material. Track total permutations and compile time; avoid creating a lighting permutation for every independent feature combination. Four-ish complexity classes with feature branches inside the expensive classes are a better starting point than a powerset of feature variants.

## 10. Implementation roadmap and validation

| Stage | Deliverables | Exit test |
|---|---|---|
| 1. Common slab | RGB F0 + diffuse, GGX, roughness, normal, emission; legacy translators; deterministic evaluator | Legacy reference images and furnace/energy checks. |
| 2. Composition | Horizontal mix, coverage, clear absorbing top layer; exact endpoint tests; context propagation | Smooth metal/plastic transition and coated SSS-placeholder/metal; colored attenuation behaves correctly. |
| 3. Multi-closure storage | Compact header, shared bases, bounded two/four-closure extensions, runtime pruning | Encode/decode round trip, zero-weight culling, overflow fallback and classification tests. |
| 4. Material compiler | Static pruning, worst-case bytes, feature masks, parameter blending, budgets | Same graph compiles to one/two/four closures; reports reasons and errors. |
| 5. Lighting integration | Specialized DI/IBL, translucency, ray hit material API, guide outputs | Deterministic reference matches stochastic means, denoising remains stable. |
| 6. Optical extensions | Energy compensation, anisotropy, secondary lobe, fuzz, MFP/SSS; later glints/rough refraction | Matched reference scenes and feature-specific cost measurements. |

Energy accounting should actually be established in Stage 1 and refined in Stage 6 as new lobes are added. Use a scalar/CPU high-precision reference before optimizing HLSL. If accurate SSS is not ready, keep a compatible wrap or diffuse fallback and explicitly label it as such.

### 10.1 Required correctness tests

- **White furnace:** integrate BRDF/BTDF responses at different roughnesses, incidence angles and layer counts. A passive material must not create energy (taking transport conventions into account). Test nearly ideal mirrors, rough conductors, diffuse dielectrics, and clear absorbing/nonabsorbing coatings.
- **Coverage limits:** `Weight(A,0)` vanishes; `Weight(A,1)` equals A; `Mix(A,B,0/1)` equals A/B; an opaque, fully covered top hides the base. Zero-thickness vs zero-coverage coat must have distinct interface behavior.
- **Beer-Lambert:** compare computed transmission against `exp(-d / MFP)` for a purely absorbing medium at known normal and oblique paths; check unit conversions and limiting cases.
- **Composition statistics:** compare aggregate throughput with enumerated independent coverage combinations; also test deliberately correlated masks to document approximation failure.
- **Material mixing:** compare true 50% two-closure response to parameter-blended fallback across angles and roughnesses. Include metal/dielectric and perpendicular anisotropy examples.
- **Sampling:** compare many-sample Monte Carlo estimates to numerical quadrature for closure selection; verify PDF normalization, MIS, transmission, grazing-angle stability and delta cases.
- **Storage:** test minimum/maximum record length, alignment, encode/decode errors, shared basis reconstruction, pool exhaustion, all combinations of feature flags, and cross-dispatch synchronization.
- **Temporal:** dynamic blend weights, motion, animated normals, moving lights, jitter, exposure changes, distance-based LOD, and material edits; compare with history-free deterministic references.
- **Cross-path:** compare forward, deferred, ray tracing and path tracing under identical lighting with shared BSDF semantics. Allow expected differences from raster SSS/refraction approximations, not unexplained shading drift.

### 10.2 Performance metrics

Measure material evaluation and lighting separately; include shader compilation time, register pressure, occupancy, wave divergence, bytes allocated and bytes written/read, closure-count histograms, percentage of complex tiles, tile-list build time, extension-pool high-water marks, ray payload size, and denoised time-to-quality. Use simple fullscreen materials, mixed scenes with sparse hero materials, dense foliage/terrain, and pathological maximum-feature materials. Compare fixed-shading legacy path, single-slab path, deterministic multiple closures and stochastic sampling. For any regression, isolate whether texture evaluation, encoding, bandwidth, classification, or lighting is responsible.

### 10.3 Design limitations and recommended priorities

Do not attempt a faithful copy of every current UE feature in the first version. The most valuable architectural addition is the material IR with context-aware closure compilation and a fast single-closure backend. General multi-bounce layer transport, arbitrary correlated coverage, wavelength-dependent effects, lateral scattering between layers, spatially accurate refraction and full MaterialX/MDL compatibility are separate research problems. The 2023 talk explicitly lists interlayer multiple reflections/refractions and spectral/volumetric extensions as future work; later versions may differ. For better layered transport, Belcour's statistical operators paper [10] is a useful next investigation; it tackles higher-order interlayer transport more directly than the simplified layering equations above.

The primary unresolved implementation details in the public materials are the exact modern bit packing, the complete per-closure directional attenuation and roughness-tracking formulas, and the empirical parameter-merging rules for all feature combinations. This guide intentionally does not invent these as Unreal behavior. The pseudo-interfaces and buffer layouts in Sections 4, 5, 7 and 9 are proposed starting points and require validation in your renderer. The presentation was inspected locally, including its diagrams/appendix; the web copy's screenshot endpoint was unavailable. No UE source checkout was inspected, and no benchmarks were run.

## 11. References

Numbered references above are linked here. PDF page numbers refer to the physical one-based page index of the supplied PDF (some slide numbers differ because the notes continue on additional pages).

1. Sébastien Hillaire and Charles de Rousiers. **Unreal Engine Substrate: Authoring Materials That Matter.** SIGGRAPH 2023 Advances in Real-Time Rendering course. [Public slide deck with notes](https://advances.realtimerendering.com/s2023/2023%20Siggraph%20-%20Substrate.pdf) · [Course page](https://www.advances.realtimerendering.com/s2023/index.html). Primary architecture source. Recommended reading: pp. 15–33 slab optics; pp. 35–42 operators; pp. 44–55 tree processing; pp. 57–64 simplification; pp. 66–80 storage and lighting; pp. 83–84 limitations; pp. 89–94 thin-medium and aggregation equations.
2. Epic Games. [Substrate Materials Overview](https://dev.epicgames.com/documentation/unreal-engine/overview-of-substrate-materials-in-unreal-engine). Live documentation inspected December 2026 (served as UE 5.9). Modern formats, nodes, authoring, migration, budgets and limitations. Select the version matching your checkout.
3. Epic Games. [Programming with Substrate GBuffer Formats](https://dev.epicgames.com/documentation/unreal-engine/programming-with-substrate-gbuffer-formats). Public shader API and source navigation for both formats.
4. Epic Games. [Importing MaterialX Files in Unreal Engine](https://dev.epicgames.com/documentation/unreal-engine/importing-materialx-files-in-unreal-engine). Modern Standard Surface/OpenPBR import and format constraints.
5. Epic Games. [Highlights from Unreal Fest Stockholm](https://www.unrealengine.com/news/highlights-from-the-unreal-fest-stockholm-opening-session) (2025); [Everything You Wanted to Know About Substrate (But Are Too Afraid to Ask)](https://www.youtube.com/watch?v=SqPaL8HS_Lw) (Unreal Fest Stockholm 2025, additional viewing; video transcript not analyzed here).
6. Brian Karis. **Real Shading in Unreal Engine 4.** SIGGRAPH 2013. [Course notes](https://cdn2.unrealengine.com/Resources/files/2013SiggraphPresentationsNotes-26915738.pdf). Background for legacy UE BRDF parameterization.
7. Emmanuel Turquin. [Practical Multiple Scattering Compensation for Microfacet Models](https://blog.selfshadow.com/publications/turquin/ms_comp_final.pdf), 2019. Interface energy compensation background.
8. Tizian Zeltner, Brent Burley and Matt Jen-Yuan Chiang. [Practical Multiple-Scattering Sheen Using Linearly Transformed Cosines](https://disneyanimation.com/publications/practical-volumetric-sheen/), SIGGRAPH 2022. Fuzz/sheen background.
9. Academy Software Foundation. [OpenPBR Surface specification](https://academysoftwarefoundation.github.io/OpenPBR/index.html). Structured surface material standard and reference for interchange.
10. Laurent Belcour. [Efficient Rendering of Layered Materials Using an Atomic Decomposition with Statistical Operators](https://belcour.github.io/blog/research/publication/2018/05/05/brdf-realtime-layered.html), SIGGRAPH 2018. Higher-order layered transport research.
11. Additional papers cited in the 2023 slide deck (p. 86): Kulla & Conty, *Revisiting Physically Based Shading at Imageworks* (2017); Danny Chan, *Material Advances in Call of Duty: WWII* (2018); Barla et al., *A Composite BRDF Model for Hazy Gloss* (2017); Chermain et al., *Real-Time Geometric Glint Anti-Aliasing with Normal Map Filtering* (2021); Xie et al., *Real-Time Subsurface Scattering with Single-Pass Variance-Guided Adaptive Importance Sampling* (2020); Fdez-Agüera, *A Multiple-Scattering Microfacet Model for Real-Time Image-Based Lighting* (2019). These are research leads for individual features rather than independently verified implementation specifications.

