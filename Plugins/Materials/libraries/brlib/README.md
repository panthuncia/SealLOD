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
| `ND_br_list_count`, `ND_br_list_get_<type>` | A record list read (OP9.2): `name` names a record list provider (a resource view with `brrecord`, the Materials README). `br_list_count(name)` is the records at the sample (an integer, 0 when the list is missing); `br_list_get_<type>(name, field, index, default)` is field `field` of record `index`, or `default` when the list is missing or `index` is at or past the count. Types: `float`, `integer`, `color3`, `color4`, `vector2`-`vector4` and `filename` (a texture handle from data, which has no `default`: missing is the null texture, and an `image` reading it returns its own default). `missing` as for an external. | §3.3, §11.5 OP9.2 |
| `ND_br_fold_index`, `ND_br_fold_sum_<type>`, `ND_br_fold_argmax_<type>`, `ND_br_fold_mix_brsurface` | A bounded fold (OP9.3): the compiler's canonical form, not written by documents. A document calls a node-graph function with `brfold` (`sum`, `argmax`, `parameter`, `exact`), `brlist` (the list's provider name) and `brmax`; the body's `index` input is the element. The compiler inlines the body between `br_fold_index` and the fold node. Semantics, limits and the normalising pattern (C4): Materials_Language_Reference.md §3.8. | §11.5 OP9.3, Layered Study LS4 |
| typedefs `brtexture2darray`, `brtexture3d`, `brtexturecube`; `ND_br_image2darray_<type>`, `ND_br_image3d_<type>`, `ND_br_imagecube_<type>` | Texture handles beyond 2D: a 2D array, a 3D texture and a cube, read from a record list (`br_list_get_<handle type>`); `filename` stays the 2D handle. `br_image2darray(file, layer, default, texcoord)`, `br_image3d(file, default, texcoord: vector3)` and `br_imagecube(file, default, direction)` (default the world normal) sample them like `image`, for `float`, `color3`, `color4`, `vector2`, `vector3` and `vector4`; an empty handle gives `default`. Language reference §3.8. | §3.1, §3.2 |
| `ND_br_external_brsurface` | A field surface: another module's surface as an operand (e.g. `terrain.surface`). Its default is a surface subgraph; unconnected, the empty surface. | §3.5, §7.2 (a) |
| `ND_br_material` | The material: the graph's named outputs. `surface`; `coverage` (unconnected and without a value: the root coverage of `surface`) with `alpha_mode` and `alpha_cutoff`; `two_sided`; `displacement` along the normal in meters; `occlusion`; the export `blend_height`. | §3.6, §5.4, §5.5, §7.3 |
| `ND_br_material_vector` | The same with `displacement_vector`, a tangent-frame vector in meters. | §3.6 |

Geometry-bound values are not brlib's: they are MaterialX's `geompropvalue` (a named stream with a `default`) and the
geometric nodes (`position`, `normal`, `tangent`, `texcoord`, `geomcolor`, `time`, `frame`), §3.3.

## Library functions

`brlib_ng.mtlx` holds functions written in MaterialX: node definitions implemented by node graphs of the standard library,
as `stdlib_ng.mtlx` implements its own (OP5 stage 4d, Materials_Cutover.md §5). A document can use them; the loader expands
them in place. The C++ library (`br_openpbr_surface`, `br_gltf_material`) and the loader's standard surface shaders call them
through SlabCore's `LibraryFunction()`, from a table the build tool `MaterialsLibraryFunctions` generates (`SlabCore/src/MaterialLibraryFunctions.inc`; Materials_Graph_IR.md §10).
A surface function (a `brsurface` output) is expanded and tabled the same way. After editing `brlib_ng.mtlx`, regenerate the
table; the ctest `MaterialsLibraryFunctionsCheck` fails until then.
`mtlx_nodedef_table.py` reads only `brlib_defs.mtlx`, so these definitions do not become node-table rows.

| Definition | Meaning |
|---|---|
| `ND_br_triplanar_weights_vector3` | The yz, zx and xy plane weights for a normal: `pow(abs(normalize(n)), exponent)`, normalised (sum held at 1e-5 or more). |
| `ND_br_stochastic_image_color4` | A three-tap stochastic image read. The texcoord's unit cell is split along its anti-diagonal; tap k reads at `fract(texcoord + o(cell + e_k))`, e = (0, 0), (1, 0), (0, 1), with the offset o from `cellnoise3d` in [-0.5, 0.5)². The taps blend by the barycentric weights of `fract(texcoord)`. A tap with weight 0 is not read. |
| `ND_br_triplanar_coordinates_vector2` | The three planes' coordinates at a position times a density (outputs `yz`, `zx`, `xy`), in MaterialX texture space: D3D's (y, z) is MaterialX's (y, -z). |
| `ND_br_object_triplanar_color4` | Object triplanar: the three planes' stochastic reads of one image at `Pobject` (default), blended by the weights of `Nobject` (default). A plane with weight 0 is not read. |
| `ND_br_normal_decode_vector3` | A tangent-space normal texel decoded as BasicRenderer's fixed path does: the chosen channels times 2 minus 1, z rebuilt from x and y when asked, normalised, times a sign per axis (negation, inverted green). |
| `ND_br_object_triplanar_normal_vector3` | Object triplanar for a tangent-space normal map: each plane's texel decoded, turned into the plane's object-space normal (the axis sign follows the normal's), blended by the weights, normalised, then to world space. |
| `ND_br_ior_f0_float` | A dielectric's normal-incidence reflectance from its IOR: `((max(ior, 1) - 1) / (ior + 1))^2`. |
| `ND_br_gltf_base_inputs` | glTF's metallic-roughness inputs as a closure's `diffuse_albedo`, `f0` and `emission` (CS3), for a base of any closure kind. |
| `ND_br_gltf_pbr_base` | glTF's metallic-roughness base (OP9.5) as one `br_slab` on `br_gltf_base_inputs`: F0 `mix(min(F0(ior) specular_color, 1) specular, base_color, metallic)` (KHR_materials_ior and KHR_materials_specular), diffuse `base_color (1 - metallic)`, emission `emissive emissive_strength`, the normal; glint inputs give the slab's Glint variant. |
| `ND_br_gltf_unlit` | KHR_materials_unlit: a `br_slab` with no diffuse, F0 0 (so F90 0) and roughness 1, whose emission is `color`. |
| `ND_br_gltf_clearcoat` | KHR_materials_clearcoat over a base: a clear dielectric medium slab (F0 0.04, transmittance 1) weighted by `clearcoat` and layered over `base` (1 mm), roughness `clearcoat_roughness`, on `clearcoat_normal`. |
| `ND_br_gltf_sheen` | KHR_materials_sheen over a base: a `br_fuzz` of `clamp(sheen_color, 0, 1)` and `sheen_roughness`, layered with thickness 0. |
| `ND_br_open_pbr_base`, `ND_br_open_pbr_coat`, `ND_br_open_pbr_fuzz` | OpenPBR's base, coat and fuzz as the loader maps `open_pbr_surface`: the base's dielectric F0 `specular_color min(F0(ior) specular_weight, 0.9999)` and metal F0 `base_color base_weight`, emission `emission_color emission_luminance`; the coat a medium slab of F0(coat_ior) with transmittance `sqrt(coat_color)` and its darkening on the layer; the fuzz a weighted, clamped `br_fuzz`. |
| `ND_br_standard_surface_base`, `_coat`, `_sheen` | Autodesk Standard Surface's base, coat (darkening 1) and sheen, through the OpenPBR functions. |
| `ND_br_haze`, `ND_br_haze_gloss` | A hazy specular (OP10.3): `br_mix` (exact) of two `br_slab` closures sharing F0, F90, the diffuse and the normal, the core at `roughness` and the haze at `(1 - specular_haze_spread) roughness + specular_haze_spread`, the haze's share `specular_haze` (OpenPBR's planned inputs). `br_haze_gloss` maps Barla et al. 2018's `haziness` and `haze_extent` onto it (Unity HDRP StackLit's mapping: the F0 and the haze's share from a rational Bezier curve). |

These port `ObjectSurfaceSampleTriplanar4` and its normal (`materialInputs.hlsli`). One difference is on purpose: the cell
hash is `cellnoise3d`, not the fixed path's arithmetic `frac` hash. That hash is chaotic between f32 and f64, so the
reference and the GPU could not agree on which offset a cell gets. The cells also lie in MaterialX's texture space, so the
triangle split is mirrored in v. The images differ in texel placement, not in statistics (Materials_Cutover.md §5 stage 4d).

## Registered kinds

A closure or cover kind registered by another module (§8) publishes its own node definition the same way, with an output
of type `brsurface` and its schema as inputs (the fixture `mix3_kinds.mtlx` declares `EXTERNAL_DIFFUSE` so). The module
loads it with brlib.

## Open

- `blend.*` exports: only `blend_height` is defined. MaterialX input names cannot contain `.`, and a node definition's
  inputs are fixed, so each further export is a new optional input of `br_material` (a library change). An open-ended form
  (export nodes collected by name) is possible if more than a few exports appear.
- Feature bits beyond glints (anisotropy, thin film, §3.5) add inputs to `ND_br_slab` when the kind grows (Materials_Cutover.md W167).
  The second lobe is `br_haze`, two closures (OP10.3); `br_slab` has no haze inputs (W172).
- Which inputs are `uniform` beyond the structural ones is §16 item 12.
