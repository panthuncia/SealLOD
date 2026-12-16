# ExampleMaterialKinds

An in-tree example of **slab kinds defined outside the materials module** and registered with it: two closure kinds and a
closure extension, each with a CPU twin (`src/`) and HLSL (`shaders/`, included as `ExampleKindsShaders/...`). It proves
the materials overhaul's open kinds (P5b.5; OP8.1 in [plan §11.4](../../docs/material/Materials_Overhaul_Plan.md)): an
external kind used per pixel in a `Mix`, registered closure records of 16 and 32 bytes, and typed closure extensions.

Target `ORGExampleMaterialKinds` (links SlabCore publicly and the materials module privately, for the registration).

## The kinds

| Name | Id | Record | What |
|---|---|---|---|
| `EXTERNAL_DIFFUSE` | closure kind 16 | 16 B | The Fujii Oren-Nayar diffuse lobe (FON, as Portsmouth, Kutz and Hill 2024 define it, without EON's energy compensation). Record: sigma and an RGB tint; it turns a Slab closure into FON over the base's albedo times the tint. `ExternalDiffuse.h`, `shaders/externalDiffuse.hlsli`. |
| `EXTERNAL_TWO_TONE` | closure kind 17 | 32 B | A reciprocal two-colour diffuse that turns from A toward B where light and view both graze. Record: the two colours, six floats. `ExampleKinds.h`, `shaders/externalTwoTone.hlsli`. |
| `EXAMPLE_BRUSH` | Distribution extension 16 | one 16 B unit | A mean-1 modulation of a closure's D, S = 1 + a cos 2 phi about a world direction projected into the tangent plane (amplitude at most 0.95). Node `br_ext_example_brush` (amplitude, direction). `ExampleKinds.h`, `shaders/exampleBrush.hlsli`. |

Each closure kind keeps the default cover role (a dielectric cover of its base) when it sits in a top: covers are each
closure kind's role, not kinds of their own (plan decision Q3 (c)). `EXTERNAL_TWO_TONE`'s examples include a white case (A = B =
1), which the generic tests' layered furnace holds at 1 under every cover (D58 and W86 closed in OP9.1).

## Registration

A host stages the shaders (`example_material_kinds_stage_shaders(<target> <dir>)` in CMake) and calls
`example_kinds::RegisterExampleKinds(shaderDirectory)` once, before its first shader compiles. BasicRenderer's demo does at
startup, unconditionally, so the preprocess sees the kinds and their programs compile up front.

Registering changes every shader that lights a slab: the generated kinds dispatch (`MaterialsKinds/`),
`SLAB_EXTENSION_SLOTS 2` and `SLAB_REGISTERED_RECORD_WORDS 8`. A host that does not use the kinds should not register them.

`EXAMPLE_BRUSH` is a Distribution extension. Fresnel and Frame extensions are dispatched in every lighting path too (OP9.5b);
the materials module's own glTF kinds `THIN_FILM` and `ANISOTROPY` are examples of those
([Materials README](../Materials/README.md)).

## Tests and scenarios

- `SlabKindGenericTests` runs the generic kind checks (albedo against a sampled estimate, the sampling histogram, pdf,
  average albedo, layering under every cover, `FromBase`; cover roles; an extension's mean-1 modulation and encoding) over
  every built-in kind with these registered, plus two test kinds in `tests/` (`TEST_RIPPLE`, a two-unit extension, and
  `TEST_VEIL`, a 32 B record with its own cover). BasicRenderer's `SlabKindGenericGpuTests`
  compares the HLSL twins on WARP.
- Demo scenarios: `program-kinds` (each kind alone on a sphere), and `kind-mix`, `kind-mix-stochastic` and `kind-mix-pt`
  (`Scripting/Scenarios/Materials/KindMix.cs`, fixture `kind_mix.mtlx`: `Mix(EXTERNAL_DIFFUSE, Slab, w)` with `w` from a
  texture channel and a ramp, and `Layer(coat, Mix)`, raster judged against path traced).
