# brlib: the surface node library

`brlib_defs.mtlx` defines BasicRenderer's surface nodes as MaterialX node definitions
([Materials_Overhaul_Plan.md](../../../../docs/material/Materials_Overhaul_Plan.md) §3.0, OD13). Value graphs use MaterialX's
standard library unchanged. Surfaces, external values and the material node are these. A document using them loads after
MaterialX's `stdlib`, `pbrlib`, `bxdf` and `targets` libraries. `MaterialsMtlxValidate` (`../../tools/`) loads all of them
and runs MaterialX's `validate()`; `MaterialsMtlxFixtureTests` runs it over `../../fixtures/mtlx/`.

There are no implementations yet. The compiler (OP1 onward) gives these nodes their meaning; MaterialX's generators never
see them.

## Conventions

- Every name starts with `br`, so no MaterialX release can collide with it. The plan's names map as: `surface` type is
  `brsurface`, `Mix` is `br_mix`, `Weight` is `br_weight`, `Layer` is `br_layer`, `external` is `br_external`.
- Node definitions follow MaterialX's form: `ND_<node>[_<type>]`, one per output type, a `nodegroup`, `uniform="true"` on
  inputs that select structure (they are static parameters, §4.1 stage 3; everything else becomes instance data).
- Directions are `vector3` in world space with `defaultgeomprop="Nworld"`, as pbrlib's BSDFs declare them (§3.1, §3.2).
- Distances are meters (`unittype="distance" unit="meter"`), so MaterialX's unit conversion applies to authored values.

## Definitions

| Definition | Meaning | Plan |
|---|---|---|
| typedef `brsurface` | A surface: closures under `br_mix`, `br_weight` and `br_layer`. The compiler flattens it to the normal form (weighted closures under chains of cover groups). Only brlib nodes produce or combine it. | §3.1, §3.5, §6.1 |
| targetdef `brhlsl` | The implementation target of custom nodes: an HLSL file under the providing module's shader prefix, and a function. | §3.4, §4.3 |
| `ND_br_slab` | The `Slab` closure kind (SlabCore `SlabDesc`, kind id 0): `diffuse_albedo`, `f0`, `f90`, `roughness`, `diffuse_roughness` (EON sigma), `emission`, and a normal. An `f90` of exactly (1, 1, 1), the default, means derived: saturate(50 `f0`), in the reference, the generated code and storage alike (OP5 stage 2). `medium` (static) gives it an absorbing medium (`medium_transmittance` at normal incidence through `medium_distance`); such a slab has no diffuse lobe and, on a Layer's top, makes a dielectric cover. `glint` (static) adds the Glint distribution variant with its three parameters. | §3.5; TG §2.2, §2.4 |
| `ND_br_fuzz` | The `Fuzz` closure kind (kind id 1): `color`, `roughness`, normal. On a Layer's top it is also the Fuzz cover over what lies beneath. | §3.5 |
| `ND_br_mix` | `Mix(a, b, w) = (1 - w) a + w b`, area mixture. Inputs follow MaterialX's `mix`: `bg` = a, `fg` = b, `mix` = w. `mode` (static): `exact` keeps both sides' closures; `parameter` blends the sides' closure inputs first and needs both sides to have the same closure structure. | §3.5, slab plan §4.3 |
| `ND_br_weight` | `Weight(a, u)`: the surface covers fraction `weight` of the area. | §3.5, §6.1 |
| `ND_br_layer` | `Layer(top, base, thickness)`: `top` over `base`. The top's leaves become one cover group (exclusive alternatives) above every closure of the base. `thickness` in meters is the distance the top's media are crossed. `darkening` is OpenPBR's `coat_darkening` for the dielectric covers this layer makes. | §3.5, §6.1, OD18 |
| `ND_br_external_<type>` | An external value: a declaration of a value the graph reads but does not compute. `name` (the registered input, e.g. `snow.depth`), `default` (instance data), `missing` (`default`, `marker` or `required`). `vector3` and `vector4` add `space`. A colour's colour space is MaterialX's `colorspace` attribute on the node. One definition per type: `float`, `integer`, `boolean`, `color3`, `color4`, `vector2`, `vector3`, `vector4`, `matrix33`, `matrix44`, and `brsurface`. | §3.3, OD15, OD16 |
| `ND_br_external_brsurface` | A field surface: another module's surface as an operand (e.g. `terrain.surface`). Its default is a surface subgraph; unconnected, the empty surface. | §3.5, §7.2 (a) |
| `ND_br_material` | The material: the graph's named outputs. `surface`; `coverage` (unconnected and without a value: the root coverage of `surface`) with `alpha_mode` and `alpha_cutoff`; `two_sided`; `displacement` along the normal in meters; `occlusion`; the export `blend_height`. | §3.6, §5.4, §5.5, §7.3 |
| `ND_br_material_vector` | The same with `displacement_vector`, a tangent-frame vector in meters. | §3.6 |

Geometry-bound values are not brlib's: they are MaterialX's `geompropvalue` (a named stream with a `default`) and the
geometric nodes (`position`, `normal`, `tangent`, `texcoord`, `geomcolor`, `time`, `frame`), §3.3.

## Registered kinds

A closure or cover kind registered by another module (§8) publishes its own node definition the same way, with an output
of type `brsurface` and its schema as inputs (the fixture `mix3_kinds.mtlx` declares `EXTERNAL_DIFFUSE` so). The module
loads it with brlib.

## Open

- `blend.*` exports: only `blend_height` is defined. MaterialX input names cannot contain `.`, and a node definition's
  inputs are fixed, so each further export is a new optional input of `br_material` (a library change). An open-ended form
  (export nodes collected by name) is possible if more than a few exports appear.
- Texture handles beyond 2D (array, 3D, cube, §3.1) and handles as values for iterative custom nodes (§16 item 8) have no
  type here yet; they come with the image nodes (§4.3).
- Feature bits beyond glints (anisotropy, second lobe, thin film, §3.5) add inputs to `ND_br_slab` when the kind grows.
- Which inputs are `uniform` beyond the structural ones is §16 item 12.
