# Material fixtures (MaterialX)

The fixture set of [Materials_Overhaul_Plan.md](../../../../docs/material/Materials_Overhaul_Plan.md) §10: materials the
fixed evaluation path cannot render, one capability per document, authored as MaterialX documents over the standard
library and [brlib](../../libraries/brlib/README.md). The OP0 gate is that each loads in MaterialX's own validator:
`MaterialsMtlxFixtureTests` runs `MaterialsMtlxValidate` over every document listed in `Plugins/Materials/CMakeLists.txt`.
A new fixture goes in that list.

Texture file names are placeholders: validation does not open them. Later phases bind them to test textures.

| Document | Capability | Gates that use it (§11) |
|---|---|---|
| `mix3_kinds.mtlx` | Three-way `br_mix` of three closure kinds: `Slab`, `Fuzz` and the registered `EXTERNAL_DIFFUSE` (its node definition declared in the document, as a registration publishes it). | OP1 (CPU reference, normal form), OP3 (WARP), OP4 (multi-closure lit in deferred and stochastic), OP5, OP8 (external kind per pixel in a Mix) |
| `layer_over_mix.mtlx` | `br_layer` whose top is a `br_mix` of a medium slab (dielectric cover) and a fuzz (fuzz cover): one cover group with two exclusive covers. | OP1 (flattening against `SlabCompose`, §16 item 1), OP3, OP4, OP5 |
| `computed_uvs.mtlx` | Texture coordinates computed by an affine placement, a sine warp and a noise, feeding two samples: gradients through a non-affine coordinate subgraph. | OP2 (derivatives against finite differences), OP3, OP5 (ray hits) |
| `vertex_color_routing.mtlx` | `geomcolor` tints the albedo and its alpha drives a `br_mix`; `geompropvalue "curvature"` darkens crevices. Missing streams take the defaults. | OP1 (provider link, missing cases), OP3 (host fetch by requirement mask), OP5, OP8 (geometry stream provider) |
| `blended_normal.mtlx` | Two normal maps blended by a mask, then a height-derived perturbation, as one closure's normal value. | OP1, OP3 (basis table), OP4 |
| `programmable_coverage.mtlx` | Coverage from time and world position (class 3), mask mode. | OP2 (coverage classification), OP6 (raster, shadows, any-hit) |
| `programmable_blend.mtlx` | The same dissolve as a soft edge in blend mode: `br_weight` by a smoothstep of the field, so the root coverage C reads time and world position. | OP6.3 (programmable coverage in AVBOIT; the throughput-only kernel, Materials_Cutover.md A3) |
| `baked_coverage.mtlx` | Coverage from two textures at two scales of UV set 0 (class 2), mask mode: baked into a mask that runs as class 1. | OP2 (coverage classification), OP6.2 (mask bake; the demo's `material.program` bakes it before the bind) |
| `custom_node.mtlx` | A custom node: `ND_fixture_brick` with a `brhlsl` implementation reference (file and function), multi-output, driving an albedo and a `br_mix`. | OP1 (no CPU twin: fixture values), OP3, OP8 (function provider) |
| `custom_surface.mtlx` | A custom surface node (OP7.2): `ND_fixture_stripes` with a `brsurface` output and `brshape="slab+glint"`, its closure written by HLSL, in a `br_mix` with a graph slab. | OP7.2 (shape counting, the call, no CPU twin: a constant twin in the tests), OP3 (WARP) |
| `field_surface.mtlx` | `br_external` of type `brsurface` (`terrain.surface`) mixed with a rock by height above the terrain and slope; default a soil slab. Also a `float` external (`terrain.height`). | OP1 (link and default), OP7 (static field reference, §7.2 a) |
| `over_budget.mtlx` | Seven closures and three covers in two nested Layers, over the high budget (4 closures, 2 covers). | OP2 (fit and its error table), OP4 (GPU `Fit`), OP5 |
| `runtime_mixover.mtlx` | Run-time `MixOver`: see the note below. | OP4 (synthetic overlay source), OP7 |
| `runtime_layerover.mtlx` | Run-time `LayerOver`: see the note below. | OP4 (synthetic overlay source), OP7 |
| `std_open_pbr_surface.mtlx` | `open_pbr_surface` with textures, coat, fuzz; MaterialX libraries only. | OP1 (loader: shader-node mapping, §3.0), OP5 and OP9 (importers through the library), §16 item 12 |
| `std_standard_surface.mtlx` | `standard_surface` with textures, coat, sheen; MaterialX libraries only. | As above |
| `std_gltf_pbr.mtlx` | `gltf_pbr` with the packed occlusion-roughness-metallic texture, normal map, clearcoat, sheen; MaterialX libraries only. | As above |
| `std_usd_preview_surface.mtlx` | `UsdPreviewSurface` with `UsdUVTexture` and `UsdPrimvarReader`, opacity threshold, clearcoat; MaterialX libraries only. | As above |
| `mapping_input_classes.mtlx` | One input of each class: static, binding, material constant, per-frame dynamic (`material.*`), per-instance (`instance.*`); expected classes in its header ([language reference](../../../../docs/material/Materials_Language_Reference.md) §1.1). | OP1 (loader), OP2 (program/instance split, identity) |
| `mapping_uv_orientation.mtlx` | MaterialX's lower-left UV origin against top-left mesh UVs: the cancelled flip pair, `ramptb`, `place2d`, `gltf_image` with a transform, OpenGL and DirectX normal maps, UV set 1's tangent frame (§1.2). | OP1 (reference), OP3 (WARP against a test texture), OP5 |
| `mapping_colorspaces.mtlx` | Colour spaces: sRGB views, a linear AP1 matrix, a gamma decode, `data`, converted constants, a coloured `geomcolor`, a `br_external` with a space, the scope rule (§1.3). | OP1, OP3 |
| `mapping_displacementshader.mtlx` | A `surfacematerial`'s `displacementshader`: `displacement`'s value times its scale, scalar and vector (§1.4). | CS3 |
| `mapping_units.mtlx` | Units: millimeters, feet, a centimeter texture and geomprop, radians into a degree input (§1.4). | OP1 |
| `mapping_geomprops.mtlx` | Geometric properties to streams: UV set 1 by index and `geompropdef`, USD `st`, a glTF alias, `color0` with a white default, colour set 1, object and model position, `time`, `frame` (§1.5). | OP1 (link), OP3 (requirement masks), OP5 |
| `mapping_filenames.mtlx` | `fileprefix`, an interface token, a host attribute, `<UDIM>` and a frame sequence; the last two are valid MaterialX that our loader resolves to the image's default (§1.6). | OP1 (loader test, not a validator rejection) |
| `mapping_versions.mtlx` | Node versions: `UsdUVTexture` default (2.3) and 2.2, `gltf_pbr` 2.0.1 named (§1.7). | OP1 |
| `mapping_upgrade_138.mtlx` | A MaterialX 1.38 document (`swizzle`, `normalmap` `space`) loaded through MaterialX's upgrade; must hash equal to its 1.39 form (§1.7). | OP1, OP2 (identity) |
| `numeric_edges.mtlx` | Numeric edge cases as slots, one nodegraph output each: divide by zero, negative sqrt and power bases, `ln 0`, zero normalize, inverted clamp, degenerate smoothstep and remap, modulo, out-of-range acos, `atan2(0, 0)`, rounding, float-to-int overflow, a singular matrix, an overflowing `exp` reaching a closure (§2). | OP1 (f64 reference), OP3 (WARP agreement) |
| `derivative_rules.mtlx` | Derivatives: a flow-map dependent read, `fract` tiling, an integer cell path, a conditional on world position, `heighttonormal` from a sampled height (§3). | OP2 (against finite differences), OP3, OP5 (ray hits) |
| `pom_texture_handle.mtlx` | Parallax occlusion as a custom node taking a texture handle (`filename` input), a uniform loop bound, and the document-level registration attributes `brpure`, `brderivative`, `brrequires`, `brstages` (§3.7, §3.8). | OP1, OP3, OP8 |
| `object_triplanar.mtlx` | brlib's `br_object_triplanar` and `br_object_triplanar_normal`: functions written in MaterialX (`brlib_ng.mtlx`), expanded by the loader; their taps compile to lazy branches (Materials_Cutover.md stage 4d). | OP5 |
| `record_list.mtlx` | Record lists (OP9.2): `br_list_count` and `br_list_get_<type>` over `test.splats`, a `filename` field sampled as a texture handle, and the valid, out-of-range, unregistered and unavailable cases. | OP9.2 (T1, WARP T2) |
| `fold.mtlx` | Folds (OP9.3) over `test.splats`: `sum` and `argmax` of value bodies (`M_fold_values`), `Mix(Parameter)` of a surface body with a default (`M_fold_parameter`) and without (`M_fold_parameter_bare`), and `Mix(Exact)` with `max` 2 (`M_fold_exact`). | OP9.3 (T1 against the unrolled reference, WARP T2) |
| `texture_handles.mtlx` | Texture handles beyond 2D (W103): `brtexture2darray`, `brtexture3d` and `brtexturecube` fields of `test.splats` sampled by `br_image2darray` (a layer per record), `br_image3d` and `br_imagecube` (along the world normal), with empty and unregistered handles giving the defaults. | W103 (T1, WARP T2) |

`invalid/` holds documents the validator must reject (a misspelt node; a type mismatch and an undeclared input). They run
as `MaterialsMtlxRejects_*`, expected to fail, so the fixture test cannot pass by accepting everything.

## The run-time fixtures

`MixOver` and `LayerOver` compose two materials that were never compiled together (§7.1), so each document holds two
materials and the scene supplies the composition:

- `runtime_mixover.mtlx`: `M_mixover_mesh` (a rock, exporting `blend_height` from its height map) is placed in terrain whose
  surface is `M_mixover_terrain`. The scene registers that surface as a `Field` overlay source (the terrain's, normally from
  its RVT cache) with the default height-blend weight policy, and flags the rock's instance to blend. `Compose` applies
  `MixOver(rock, terrain, w)` per pixel, `w` from height above the terrain offset by the rock's `blend.height`.
- `runtime_layerover.mtlx`: `M_layerover_base` (painted wood, darkened by its own `weather.wetness` input) is drawn with a
  `Field` overlay source `weather.wetness` whose surface is `M_layerover_deposit` (a thin water film: a medium slab).
  The source's operator is `LayerOver`, its coverage the wetness value and its thickness 0.2 mm.

Until OP7 the overlay source is the synthetic one OP4 calls for: a constant weight or coverage and a fixed surface.
