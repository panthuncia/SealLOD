# Material language reference: MaterialX mapping, numeric semantics, derivatives

Written 2026-12-08 in OP0 for [Materials_Overhaul_Plan.md](Materials_Overhaul_Plan.md) §16 items 12, 13 and 8. It is the
part of the language reference that says what a MaterialX document means here: which values are program and which are
data, which conventions are converted at import, what each operator returns at its edges, and how gradients are formed.
Brought up to date with OP9 at its close-out (OP9.8, 2026-12-16): handles, record lists and folds (§3.8), surface shaders
and importers through the library (§1.9), typed extensions (§1.10), provider libraries and the program-set archive (§1.11).

Conventions:

- **Normative** marks a rule the compiler, the f64 reference, the HLSL backend and the importers must follow. Changing one
  is a plan change.
- **Open** marks a point this document could not settle, with what is missing.
- "MaterialX" means the pinned submodule `ThirdParty/MaterialX` (v1.39.6): its specification documents
  (`documents/Specification/`) and its data libraries (`libraries/`). Where they disagree, the specification wins, except
  where a rule below says the implementation is the reference.
- Fixtures are under [`Plugins/Materials/fixtures/mtlx/`](../../Plugins/Materials/fixtures/mtlx/README.md). The ones named
  "new" were added with this document. All pass `MaterialsMtlxValidate`.

It must stay consistent with three OP0 findings ([Materials_Overhaul_OP0_Findings.md](Materials_Overhaul_OP0_Findings.md)):
slot classes (item 5), feedback per coordinate base (item 11) and generated programs as content-named files (item 4).

---

## 1. MaterialX mapping (§16 item 12)

### 1.1 Program, binding and slot classes

Every input of every node instance ends in exactly one class. The class decides where its value lives.

| Class | Lives in | Changes | Enters program identity |
|---|---|---|---|
| **static** | the generated code | only by recompiling | yes |
| **binding** | the instance's binding span entry (descriptor, sampler, streaming id) | on load or edit | no, only its role |
| **material constant** | the instance's constant block (journaled, §5.2) | on load or edit | no, only its slot |
| **per-frame dynamic** | the per-frame dynamic record (findings item 5) | every frame its controller runs | no |
| **per-instance** | the per-instance material record (findings item 5) | when the object changes | no |

**Normative.** The class of an input is decided in this order:

1. **Connected** to a node output: no class of its own; it is that node's value.
2. **Connected to an `orgm_external`** whose name binds to the materials module's dynamic provider (`material.*`): per-frame
   dynamic, with the external's `default` as a material constant used when the record is absent. Bound to the instance-data
   provider (`instance.*`): per-instance, the same way. Any other provider: the provider's own class (§3.3 of the plan).
   The class follows the provider bound at link, not the document.
3. **`filename`**: binding. It becomes a binding role of the program; the texture's identity is instance data.
4. **Sampler-state strings** (`uaddressmode`, `vaddressmode`, `filtertype` of `image`, `tiledimage`, `gltf_image` and the
   others that forward to them, `UsdUVTexture`'s `wrapS`, `wrapT`): binding. They select the sampler index in the span
   entry, which `MaterialBindingSpanEntry` already holds. Exception: the address mode `constant` (and USD's `black`) is
   static, because it is code: outside [0, 1] the node returns its `default`, sampled with a clamp sampler.
5. **`uniform="true"` of type `string`, `boolean` or `integer`**: static. These select streams, spaces, swizzles and
   structure (`texcoord` and `geomcolor` `index`, `space`, `geomprop`, `extract` `index`, `triplanarprojection` `upaxis`,
   orgmlib's `medium`, `glint`, `mode`, `missing`, `name`, `alpha_mode`, `two_sided`).
6. **`uniform="true"` of a numeric type** (`float`, colours, vectors, matrices; e.g. `UsdUVTexture` `scale` and `bias`):
   material constant. MaterialX's `uniform` restricts connections (no per-sample value), not editability.
7. **Anything else unconnected**, including non-uniform integers (`fractal2d` `octaves`, `ramp` `num_intervals`,
   `place2d` `operationorder`) and conditional selectors (`switch` `which`, `ifgreater` operands): material constant,
   unless plan §4.1 stage 3's endpoint rule makes it static (an exact value that removes a closure, a layer or a fetch).
   For a selector, that is the case when an unselected side holds a fetch or a closure.

Consequences:

- Static inputs are the only document values that select code. A document edit that touches no static input and no
  connection is a data edit.
- A loop bound that is a material constant (`octaves`) compiles to a loop with a run-time count. One that is static (a
  uniform integer, as the POM fixture's `steps`) compiles to a constant count.
- **Plan change (orgmlib).** `orgm_material`'s `alpha_cutoff` is `uniform="true"` today. By rule 6 it is a material constant
  anyway, but `uniform` forbids connecting it to an `orgm_external`, and Skyrim animates alpha-test thresholds (findings
  item 5). Drop `uniform` from `alpha_cutoff` in both `orgm_material` definitions. The README's sentence "uniform on inputs
  that select structure" then holds exactly.

Fixture (new): `mapping_input_classes.mtlx`, one input of each class, with the expected class in its header.

### 1.2 Texture coordinates and orientation

MaterialX 1.39.6 fixes the convention in the specification and, since PR 3001, in its own loaders: texture coordinate
(0, 0) is the image's **lower-left** corner and v grows upwards (`StandardNodes.md`, `image`). Every render target
compensates for its own image origin. glTF's `gltf_image` encodes the same rule: its `place2d` pivots at (0, 1) and
negates the v offset, translating `KHR_texture_transform` (defined top-left) into MaterialX space.

Our content stores UVs the D3D way (top-left origin, v down): glTF UVs are used as stored, Assimp imports with
`aiProcess_FlipUVs`, NIF UVs are DirectX. Texture memory is top row first.

**Normative.**

- **Inside a graph, coordinates follow MaterialX.** Procedural nodes depend on orientation (`ramptb`, `splittb`, every
  noise, `place2d` rotation sense), so they would differ from MaterialX's reference otherwise.
- **The `texcoord` provider returns `(u, 1 − v)`** for a stream stored top-left. Every mesh stream declares its origin; all
  of today's are top-left, USD's included (below).
- **Every 2D sample reads at `(u, 1 − v)`**, with its v gradients negated.
- **The compiler cancels an adjacent pair**: `texcoord` feeding a sample directly, or through nodes that do not read v
  (swizzles keeping v as is, a `multiply` by 1 on v is not one). The common program is then unchanged from today.
  Through an affine chain, the pair may be folded into the chain (`F·T·F` is affine); that is an optimisation, not a
  rule, and is left to OP3's measurements.
- **Coverage class 1** runs in D3D space. Its affine transform is converted on the CPU when the class-1 record is written:
  `T_d3d = F·T_mx·F`, with `F(u, v) = (u, 1 − v)`. A flip is affine with determinant ±1, so it adds no coordinate base and
  a log2 footprint offset of 0 (findings item 11).
- **Library transforms are written in MaterialX space.** The glTF library function uses `gltf_image`'s semantics
  (pivot (0, 1)). The Skyrim library expresses a NIF UV offset and scale `uv' = uv·s + o` (D3D space) as
  `v' = v·s_v + (1 − s_v − o_v)`, computed in the graph from the slots, so the slots keep the NIF's own values.
- **Tangent frame.** `tangent` (index n) is ∂P/∂u of UV set n. `bitangent` is the direction of increasing MaterialX v,
  that is the image's up. The host's stored frame (MikkTSpace on top-left UVs) has its bitangent towards increasing
  D3D v, so the provider negates it.
- **Normal maps.** MaterialX's `normalmap` takes an OpenGL-convention map (green towards image up). glTF maps decode as
  stored, so the importer's current green flip (`GlTFLoader.cpp`, `invertNormalGreen = true`) goes away. DirectX maps
  (Skyrim, today's native convention) invert green in the library function before `normalmap` (`g' = 1 − g`). The two
  flips (bitangent, green) cancel for DirectX content, so the generated decode does what today's does.
- **UV sets beyond 0** have no stored frame. `tangent` and `bitangent` with index > 0 are computed by the host per
  triangle from its positions and that set's UVs, which every consumer has (raster, visibility buffer, ray hits).

Fixture (new): `mapping_uv_orientation.mtlx`. A test texture with a red top row and a green left column; checks the direct
pair, `ramptb`, `place2d` with a pivot and rotation, `gltf_image` with a transform, an OpenGL and a DirectX normal map, and
UV set 1's tangent frame. The existing `std_gltf_pbr.mtlx` and `std_usd_preview_surface.mtlx` exercise it through the
standard shaders.

USD meshes (resolved, OP9.6b): `st` is lower-left by USD convention, and the importer stores it as (s, 1 − t)
(`USDGeometryExtractor`), top-left like every other stream, so the provider's flip applies. A UsdShade network's
`texcoord` and its primvar read of `st` see st itself (the provider's (u, 1 − v) of the stored (s, 1 − t)), so a
procedural on texture coordinates reads as a USD renderer's, and `UsdTransform2d` acts on st as USD defines it, with no
flip. `UsdUVTexture`'s `sourceColorSpace` `auto` follows UsdPreviewSurface: the
file's own colour space, else sRGB for an 8-bit image of three or four channels, raw otherwise; a two-channel
unsigned normal map (BC5, R8G8) gets its blue reconstructed. In a network of MaterialX nodes an attribute's `colorSpace`
means what a MaterialX element's does (�1.3): a colour image is decoded from it, a colour value is converted from it, and an
image read as anything but a colour is data whatever its tag. A value whose colour space name is unknown is taken as linear,
with a warning.

Open:
- The sign derivation of the stored bitangent for glTF tangents (`tangent.w`) must be checked against today's renderer
  output in OP1 (today's path is known correct, so it is the oracle).

### 1.3 Colour spaces

The rendering colour space is `lin_rec709_scene`. MaterialX says documents name their working space on `<materialx>` and
any input may override it; scopes nest (nodegraph, node). The application converts. `data` (and its alias `none`) means
no conversion. Since 1.39.6 an unknown colour space is an error in MaterialX's generators.

MaterialXCore has no colour transforms (they are in MaterialXGenShader, which we do not build), so the loader carries a
table of transfer functions and primaries matrices for the spaces of the specification's table and the deprecated names.

**Normative.**

| Where the colour space applies | Handling | Class |
|---|---|---|
| A colour value (constant, unconnected input, `orgm_external` default) | Converted at load, in f64, then rounded to float. The slot holds the converted value. An editor writes values in the document's space; the edit API converts. | material constant |
| A texture in `srgb_rec709_scene` or `srgb_texture` | An sRGB view; the hardware decodes. No code. | binding |
| A texture in `lin_rec709_scene`, `lin_rec709` or `data` | Nothing. | binding |
| A texture in any other linear space | A 3×3 matrix after the sample. | static |
| A texture in a gamma or other encoded space (`g22_*`, `g18_*`, `g24_*`, `srgb_ap1_scene`, `srgb_p3d65_scene`) | The transfer function, then the matrix if the primaries differ. | static |
| `geomcolor`, `geompropvalue` with a `colorspace` | Its default is `data` (MaterialX). Otherwise as a texture in that space: decode code after the fetch. | static |
| `orgm_external` with a `colorspace` | The provider registers the space of its value. If it differs, the link inserts the conversion. | static |
| An unknown colour space name | Load error for the material (renders as proxy) with a diagnostic, as MaterialX 1.39.6 does. | — |

The colour space of a texture is part of its binding role (it decides the view format), so two instances whose textures
differ only between `srgb` and linear still share a program. A material whose texture changes to an encoded space other
than sRGB recompiles.

Fixture (new): `mapping_colorspaces.mtlx`, one input per row, including the scope rule (a nodegraph-level space) and the
deprecated `srgb_texture`.

Open: Skyrim vertex colours. Whether today's shaders treat NIF vertex colours as sRGB or linear was not checked. The
Skyrim library sets the `geomcolor` colour space to match today's output.

### 1.4 Units

**Normative.**

- The scene distance unit is the **meter**. orgmlib's distances are meters (README).
- A value with a `unit` is converted at load to the scene unit of its `unittype`, or, when the node definition declares a
  `unit` on that input, to that unit (MaterialX: `place2d`'s `rotate` is in degrees, so a value given in radians becomes
  degrees, not a scene unit). The slot holds the converted value.
- A `filename` input with a `unit` means the texture's values are in that unit. The loader inserts a multiply by the
  scale after the sample. The scale is a compiler literal (static), so it is absent when the unit is already the target.
- A `geompropdef` with a unit: the same, after the stream fetch.
- MaterialX's validator requires the `unittype` on the input that carries a `unit`, even where the node definition
  declares it (found writing the fixture). Importers that write documents must emit both.
- **Displacement bound.** A displacing program's bound (the largest displacement its slice can return, which
  sizes Reyes bounds and decides Reyes candidacy) is derived from the graph, per instance: `org::materials::DisplacementBound`
  evaluates the displacement slice by interval arithmetic over the instance's slot values. A texture sample, geomprop or
  any op outside constants, `convert`, `extract`, `combine*`, arithmetic, `min`/`max`, `absval`, `clamp`, `mix`, `remap`,
  `smoothstep` and the `if*` ops (a hull of both branches) is unbounded until a `clamp` or `smoothstep` bounds it; a
  missing input takes its node definition's default; a vector's bound is its length. A slice with no finite bound: `ProgramRuntime::Register` notes a
  warning and the row is no Reyes candidate. Neither content nor a script supplies a bound (`material.program`'s
  `displacement_bound` argument is gone).
- **Masked materials do not displace.** The rasters of displaced patches test no coverage, so a program whose alpha mode is
  `Mask` has no displacement case (`org::materials::DisplacementCase`): it is drawn cut out and flat in every path, and `Register`
  notes it.
- **Displacement scale.** The slice returns the final offset, in the mesh's units; a host applies nothing on top.
  A host's own scale is a value its graphs read: an `orgm_external` (BasicRenderer's `orgm.displacement_scale` for objects,
  `terrain.displacement_scale` for terrain; `OpenPBRSurfaceArguments::displacementScaleInput` in the library), read per
  frame by the shaders. The host states the value's range to the bound (`ProgramRuntime::SetHostValueRanges`), which
  recomputes the live instances' bounds when a range changes. A document or script displaces by what it says: it is
  scaled only if it reads such a value.
- **`displacementshader` (CS3).** A `surfacematerial`'s `displacementshader` input loads: MaterialX's `displacement` node,
  its `displacement` times `scale`. A `vector3` displacement is in the tangent frame; the renderers displace along the
  normal, so its normal (third) component is used and `Register` notes it. Another displacement shader gives a warning and
  no displacement. Fixture: `mapping_displacementshader.mtlx`.

Fixture (new): `mapping_units.mtlx`: millimeters on a Layer thickness and a medium distance, feet on a constant, a
centimeter texture, radians into `place2d`, a centimeter geomprop.

Open: SARP's world scale. Skyrim units (about 1/70 m) must reach materials as meters through SARP's world transform.
Whether every SARP position is in meters by the time it reaches `position` was not checked.

### 1.5 Geometric properties, mesh streams and providers

MaterialX's geometric nodes and `geompropvalue` are satisfied by host fetch and geometry-stream providers (plan §3.3).

**Normative.** Each mesh carries a stream name table, filled by its importer. A name resolves in that table first, then as
a canonical name. Canonical names:

| MaterialX source | Resolves to | Missing |
|---|---|---|
| `texcoord` index n; geomprop `UV0`; a `geompropdef` with `geomprop="texcoord" index="n"`; canonical `uv<n>` | UV set n | `texcoord`: zero (MaterialX default) |
| `geomcolor` index n; canonical `color<n>` | colour set n (RGBA; `color3` takes RGB, `float` takes R) | zero (MaterialX) |
| `geompropvalue "color<n>"` with a default | colour set n | its default (importers use this, with white, where a missing colour must not black out the albedo) |
| `tangent`, `bitangent` index n; geomprops `Tworld`, `Bworld`, `Tobject`, `Bobject` | the tangent frame of UV set n (§1.2) | MaterialX's node defaults |
| `normal`; `Nworld`, `Nobject` | host fetch: interpolated shading normal, normalised, facing the viewer for two-sided materials | — |
| `position`; `Pworld`, `Pobject` | host fetch | — |
| `viewdirection` (world); provider `Vworld` | host: unit vector from the camera to the sample, or the ray's direction at a shaded ray hit (Materials_Cutover.md stage 4a) | — |
| `position` / `normal` in `model` space | the undeformed (bind-pose) position or normal; equal to `object` for rigid meshes, a host requirement for skinned and morphed ones | — |
| glTF attribute names `TEXCOORD_<n>`, `COLOR_<n>` | aliases the glTF importer adds | as above |
| USD primvar names (`st`, `displayColor`, …) | the names the USD importer registers, plus the canonical alias of the set it chose | as above |
| Any other name | a named mesh stream (plan §3.3, geometry stream provider) | the node's default |
| `time` | absolute time in seconds, a per-frame host value | — |
| `frame` | the frame number, a per-frame host value | — |

- **Type.** A stream whose component count or format does not match the node's type is treated as missing at instance
  registration, with the default and one diagnostic per material and mesh pair. This is the instance-registration row of
  plan §3.3; a geometry stream's type is only known there.
- **Requirements.** Each resolved name adds its fetch to the program's requirement mask (plan §3.3), so an unread UV set
  or colour set is not fetched.
- **Named streams by importer.** glTF: an attribute whose name starts with `_` (the custom-attribute rule) of 1 or 2 float
  components is the stream of that name without the `_`, read only on a primitive that also has `TEXCOORD_0`. USD
  (OP9.6b): in a network, a two-component read of a texture set (`st`, or a set the description names) is that set's
  `texcoord`; every other primvar the network reads is a named stream, the mesh's float primvar of that name as a
  one-component set, not flipped (`BindNetworkUvSets`, `BuildMaterialUvSetDescriptors`). A `sourceAsset` document's
  `geompropvalue` reads are streams too: the importer loads the document to name them. NIF imports no named streams (Materials_Cutover.md
  W93).
- **Finding.** `geomcolor` has no `default` input; MaterialX says a missing colour is zero. `vertex_color_routing.mtlx`'s
  README line says "missing streams take the defaults": for its `geomcolor` that default is black, not white. The fixture
  is valid; its expected missing-case output should say black albedo and moss weight 0.

**Vertex alpha.** `geomcolor` as `color4` reads the mesh's alpha in its fourth component, in every path (raster, coverage,
ray hits). glTF (`COLOR_0` of four components) and Assimp meshes carry it. Every other source has alpha 1: USD, NIF, merged
hierarchies and meshes made by code (Materials_Cutover.md W278, W329). The glTF material does not multiply its alpha by it (W328).
CLod pages keep it in a byte they already had, so the page format did not change; a page built before 2026-12-25 reads as 1.

`Scripting/Scenarios/Materials/TextureHelpers.cs` tests vertex alpha, the mip control and orgmlib's texture helpers against
the same graphs written out (gate scenarios `texture-helpers` and `texture-helpers-pt`).

Fixtures: `vertex_color_routing.mtlx` (existing: `geomcolor`, a named stream). New: `mapping_geomprops.mtlx`: UV set 1 by
index and by `geompropdef`, `UsdPrimvarReader` `st`, a glTF alias, `color0` with a white default, colour set 1, object and
model position, world normal, `time`, `frame`.

Open:
- Resolved (OP5 stage 3d): BasicRenderer's `time` is `PerFrameBuffer.materialTimeSeconds`, the sum of frame times since
  start, wrapped at 16384 s (2^14) so float keeps about 1 ms. An animation sees a jump at the wrap, every 4.6 hours;
  periodic animations whose period divides 16384 s do not. Scenarios hold it (`material.time`).
- Which stream names SARP's NIF path will register (vertex alpha as `color0.a` is assumed) belongs to OP11, SARP's
  lowering; NIF imports none yet (W93).

#### Animated shapes

A coverage or a displacement may read `time` and per-frame values (`material.*`). What draws the shape follows it:

- **Coverage.** Reading `time`, a `material.*` or an `instance.*` value makes a coverage programmable (class 3): the rasterizers and
  ray hits run the program, because no coverage row, baked mask or opacity micromap is rewritten when a value changes.
- **Shadows.** The host reports the casters whose shape changed this frame as moved (`BrCLodInstanceChanges`,
  `BrMaterialShapes.h`), so the shadow map renders the pages under them again: every frame for a shape that reads `time` while it
  runs, and in the frames that bind a new value otherwise. They draw into the dynamic layer, and settle into the static one.
- **Motion vectors.** A displaced surface's previous position is the displacement at the previous frame's time and values. A
  generated file that needs it says so (`kDisplacementAnimated`), and only then is the displacement evaluated twice. A cutout's
  edge has no motion of its own: the surface under it does not move.
- **Limits.** A displacement cannot read `instance.*`. Skinned displaced patches use the undisplaced previous position (W323).

`Scripting/Scenarios/Materials/AnimatedShadows.cs` tests both (gate scenarios `animated-shadows` and
`animated-shadows-stochastic`).

### 1.6 Filenames: prefixes and substitutions

**Normative.**

| Feature (MaterialX §"Filename Substitutions") | Handling |
|---|---|
| `fileprefix` | Resolved at load. |
| Interface tokens `[name]` | Substituted at flattening. Tokens are uniform strings, so this is per document. Supported. |
| Host attributes `{name}` | Resolved from a host substitution table at load. An unknown name makes the image unresolvable. |
| `<UDIM>`, `<UVTILE>` | Not supported. The image is unresolvable. |
| `{frame}`, `{0Nframe}`, `framerange`, `frameoffset`, `frameendaction` | Image sequences are not supported. The image is unresolvable. |
| `layer` | Supported only empty (the default layer). Otherwise unresolvable. |
| An unresolvable image | MaterialX's own rule: the node returns its `default` input. The loader reports it. No proxy, no load error. |

UDIMs and sequences are not in any content we import today (glTF, NIF). Open: UDIM support. The natural form is a texture
array binding (tiles of one size) and a tile-to-layer table in the constant block, sampled as `(frac(uv), layer)` with
the coordinate's own gradients. Not scheduled.

Fixture (new): `mapping_filenames.mtlx`: an interface token set on the instance, `fileprefix`, a host attribute, `<UDIM>`
and a frame sequence. MaterialX accepts all of it, so the rejection cases are an OP1 loader test, not a validator test.

### 1.7 Node versions and the pin

**Normative.**

- **Document versions.** Documents older than 1.39 load through MaterialX's own `upgradeVersion()` (on by default in
  `readFromXmlFile`). The compiler sees only the upgraded, flattened document. A 1.38 document and its 1.39 equivalent
  must give the same program hash.
- **Node versions.** A node instance with a `version` resolves to that exact node definition. One without resolves to the
  definition marked `isdefaultversion`. A version the pinned library does not have is a load error (proxy and diagnostic).
- **Shader nodes mapped to library functions** (`open_pbr_surface`, `standard_surface`, `gltf_pbr`, `UsdPreviewSurface`,
  plan §3.0) are recognised by (node, version). An unrecognised version is a load error naming it; it is not silently
  treated as another version. The functions they map to are orgmlib's (§1.9).
- **Upgrading the pin** is one reviewed change that:
  1. bumps the submodule to a release tag;
  2. regenerates `mxStdlib.hlsli` (its test fails until the diff is checked in, plan §4.3), the primitive list
     ([Materials_Language_Primitives.md](Materials_Language_Primitives.md), by its script) and the golden values (OP1);
  3. reviews the CHANGELOG for semantic changes to nodes we implement as rules (they are ours, so they do not change by
     themselves) and to default versions;
  4. lets program identity change: the MaterialX version and the hash of the imported library enter the compiler version
     of plan §4.1 stage 4, so every program re-keys and caches rebuild (principle 5).
- A new default version changes what unversioned documents mean. That is MaterialX's semantics and is accepted; the
  review in step 3 lists such nodes.

Fixtures (new): `mapping_versions.mtlx` (`UsdUVTexture` default and 2.2, `gltf_pbr` 2.0.1 named explicitly);
`mapping_upgrade_138.mtlx` (a 1.38 document with `swizzle` and `normalmap`'s removed `space` input; it validates, so the
upgrade ran).

### 1.8 Rows and fixtures

| Row | Fixture | Status |
|---|---|---|
| Input classes | `mapping_input_classes.mtlx` | new |
| Coordinate origin, tangent frame, normal-map convention | `mapping_uv_orientation.mtlx`; `std_gltf_pbr.mtlx`, `std_usd_preview_surface.mtlx` | new; existing |
| Colour spaces | `mapping_colorspaces.mtlx` | new |
| Units | `mapping_units.mtlx` | new |
| Geometric properties and streams | `mapping_geomprops.mtlx`; `vertex_color_routing.mtlx` | new; existing |
| Prefixes, tokens, UDIM, sequences | `mapping_filenames.mtlx` | new |
| Node versions; document upgrade | `mapping_versions.mtlx`; `mapping_upgrade_138.mtlx` | new |

For the coordinator: add the new documents of this section and of §2 and §3 to `MATERIALS_MTLX_FIXTURES` in
`Plugins/Materials/CMakeLists.txt`. Their README lines are written.

### 1.9 Surface shaders and importers through the library (OP9.5, OP9.6)

**Normative.**

- **Surface shaders are orgmlib functions** (`orgmlib_ng.mtlx`): `orgm_gltf_pbr_base`, `orgm_gltf_unlit`, `orgm_gltf_clearcoat`,
  `orgm_gltf_sheen`; `orgm_open_pbr_base`, `_coat`, `_fuzz`; `orgm_standard_surface_base`, `_coat`, `_sheen` (thin wrappers over
  the OpenPBR ones); `orgm_usd_preview_surface_base` (metallic workflow), `_specular_base` (specular workflow) and
  `_clearcoat`. The loader's `open_pbr_surface`, `standard_surface`, `gltf_pbr` and `UsdPreviewSurface` call one function
  per layer the shader has; a layer whose weight is a literal 0 is not called. An opacity without a cutoff weighs the surface
  (`orgm_weight`): blending reads the surface's root coverage, so an `orgm_material` with `alpha_mode` "blend" must weigh its
  surface too; its `coverage` input alone does not make it translucent. The mapping, with the inputs each shader
  reads and their MaterialX defaults, is SlabCore's `MaterialSurfaceShaders.h` (`RecogniseSurfaceShader`,
  `BuildSurfaceShader`, `SurfaceShaderInputDefs`). An `orgmsurface` definition with a node graph expands as a function, not a
  kind.
- **Hazy specular** (OP10.3) is an orgmlib function, not a kind: `orgm_haze` takes `orgm_slab`'s inputs (no medium or glint) and
  OpenPBR's planned `specular_haze` (w) and `specular_haze_spread` (xi), and is `orgm_mix` (exact) of two `orgm_slab` closures
  sharing F0, F90, the diffuse and the normal, the second at roughness (1 - xi) r + xi: the lobe (1 - w) f_core + w f_haze,
  one more closure per hazy pixel and no storage. `orgm_haze_gloss` is Barla et al. 2018's perceptual front end over it
  (`haziness`, `haze_extent`; Unity HDRP StackLit's mapping, its formula in `orgmlib_ng.mtlx`). No importer maps haze: no
  shader the library reads carries it (OpenPBR 1.1 lists it as planned).
- **glTF** builds graphs. The importer writes `GltfMaterialArguments` (SlabCore `MaterialLibrary.h`), not a
  `MaterialDescription`, and the scene cache stores them (`kSceneCacheMaterialVersion`). `orgm_gltf_material`
  (`BuildGltfMaterial`) calls the orgmlib functions with numeric arguments. It reads the eight extensions it read before,
  `KHR_texture_transform` (per slot, CS2: each slot reads under its own transform; the anisotropy direction turns with its
  texture's rotation; the proxy row keeps the first, Materials_Cutover.md W158), `KHR_materials_iridescence` and
  `KHR_materials_anisotropy` (typed extensions, §1.10) and `KHR_texture_procedurals` (below).
  `KHR_materials_dispersion` and `KHR_materials_diffuse_transmission` are refused with a warning, the base kept;
  `KHR_materials_variants` is out of scope. `orgm_gltf_base_inputs` turns glTF's metallic-roughness inputs into a closure's
  (diffuse albedo, F0, emission); `orgm_gltf_pbr_base` is `orgm_slab` on it, and a registered kind's base takes the same
  outputs, in the importer's function and in a document alike. The material's row comes from
  its graph and program (below, "Rows").
- **`KHR_texture_procedurals`** (SlabCore `MaterialProcedurals.h`: `ProceduralGraph`, `BuildProceduralOutput`). A texture
  slot may name a procedural graph and output instead of a file; it is sampled as a texel (a float splatted, a `vector2` as
  (x, y, 0, 1), three channels with alpha 1). A node resolves by its `nodedef` or by category and types (`ResolveNodeDef`);
  links are type-checked. Cycles, unknown nodes, out-of-range links and wrong value sizes refuse the graph: the importer
  warns and keeps the slot's fallback texture. No MaterialX at run time.
  - Nodes: the node table's, images, and the library table's value functions: MaterialX's stdlib nodes that a
    node graph implements (`place2d`, `tiledimage`, `checkerboard`, `triplanarprojection`, the noise nodes, ...) and
    orgmlib's. A node that takes or returns a surface is refused. The table holds every such stdlib definition but
    `ND_UsdPrimvarReader_*`, whose primvar name is a parameter.
  - An image's file input names a glTF texture by its index, as `"texture": n` or as an integer `value`, with an optional
    `"colorspace"` (`srgb_texture`, ...); without one the texel is in the working space, as in a MaterialX document.
  - Float, vector and colour values and files are arguments of the material's function, not structure, so graphs that
    differ in them share a program. Integers, booleans, strings, uniform inputs and the nodes are structure.
  - The proxy row reads files only: a procedural slot becomes the evaluated material's mean (`GltfProxyArguments`,
    `EvaluateProxyArguments`).
- **USD** (`BasicRenderer/src/Assets/Import/USD/USDMaterialNetwork.h`, `ReadMaterialNetwork`) reads the surface output of
  the `mtlx` context, else the universal one.
  - A shader with `info:implementationSource = sourceAsset` and `info:mtlx:sourceAsset` names a `.mtlx` document (the
    material by `subIdentifier`), loaded through `ORGMaterialsMtlx`: BasicRenderer links MaterialX only through the
    Materials module.
  - A shader whose id is `ND_open_pbr_surface_surfaceshader`, `ND_standard_surface_surfaceshader` (or `_100`, with that
    version's defaults), `ND_gltf_pbr_surfaceshader`, `ND_UsdPreviewSurface_surfaceshader` or `UsdPreviewSurface` is a
    network: every upstream node becomes a
    `ProceduralGraph` node (an `ND_*` id as itself), built by `BuildSurfaceNetwork` (`MaterialProcedurals.h`) with unset
    shader inputs from `SurfaceShaderInputDefs`. USD's own nodes are written as MaterialX's `usd_preview_surface.mtlx`
    implements them: UsdUVTexture as `ND_image_color4`, `UsdPrimvarReader_*` as `geompropvalue`, UsdTransform2d as scale,
    `rotate2d` and offset on st (§1.2). A node of the library table (above) is called as a function, its images loaded with
    the network's; orgmlib's surface nodes are refused.
  - Primvars a network reads are streams (§1.5).
  - A displacement that is the red channel of a UsdUVTexture (its scale and bias, and `ND_displacement_float`'s scale,
    included) gives the row its height map and range; the program displaces by the row's object Reyes atlas. On a mesh
    without an atlas the material is made from the row's description, which draws the height as parallax.
  - Kept on the description path, with a warning naming the reason: any other displacement, content with BRNifly's
    metadata (W139), an unmapped node, a network `CheckSurfaceNetwork` refuses. A network that does not build or a document
    that does not load renders as the proxy, on an opaque row. The row comes from the graph and program (below, "Rows"),
    with the proxy's arguments and the record flags (`EvaluateProxyArguments`: the surface evaluated at a few texture
    coordinates with mid-grey texels). `MaterialGraphSource::twoSided` is the gprim's sides, and
    `MaterialGraphSource::row`, the importer's description, only names the material.
  - The USD material manifest stores the network or document (`USDMaterialCache`, `kManifestVersion`).
- **Rows** (SlabCore `MaterialRow.h`). A host's material row is derived from the graph the program
  compiles from, not from a description, so the two cannot disagree. `DeriveMaterialRowTraits(graph)` gives the alpha mode,
  two-sidedness, whether the material displaces and every image it samples with its decode; the bound program's coverage row
  (`DeriveCoverageRow`) gives the alpha test's reads, and `CoverageRowMicromapEligible` whether an opacity micromap bake may
  answer for it (a mask whose coverage is not programmable, at most two reads; a constant mask bakes all opaque). BasicRenderer packs them in
  `Material::CreateFromGraphSource`: blend draws in the OIT pass, mask is alpha tested, the graph's sides are the raster
  key's, the images are the texture streaming set; there are no fixed texture slots, and until the program binds the
  coverage row tests nothing and no micromap answers for it. Descriptions (NIF content, BRNifly USD content, W139) keep
  their own row until OP11 lowers them to graph sources, which then take this path.

### 1.10 Typed extensions (OP9.5b)

**Normative.**

- **Interfaces.** A closure extension implements one interface: Distribution, Fresnel or Frame. `ExtensionKindModel`
  has `FresnelFactor`, `TangentFrame`, `FrameModulation` and `Bake` (defaults: 1, the frame, 1, the parameters), and
  `RegisterExtensionKind` accepts all three interfaces. The generated kinds files
  dispatch each interface over its own kinds (`SlabExtensionKindFresnelFactor`, `...TangentFrame`, `...FrameModulation`,
  `...Bake`).
- **Lighting**, in every path (`surfaceLighting.hlsli`: deferred, stochastic, forward/AVBOIT and the path tracer): a Frame
  extension turns the closure's frame before anything reads directions in it. Each extension's factor on the specular is
  per channel: Fresnel `F_ext / Schlick(F0, F90)` at l · h, Frame its anisotropic D G2 over the isotropic one. The factor
  scales the single-scattering lobe; the multiple-scattering lobe, the diffuse and the sampler take the closure with each
  Fresnel and Frame extension baked in by `Bake`. Image-based light lights the baked closure too,
  except that a Fresnel extension's single-scattering albedo is the closure's own times the kind's `ImageFactor`
  (`MaterialsLightingImageAlbedo`; OP10.2): `THIN_FILM` filters its factor over the reflected lobe's spread of l · h (four
  taps), `F82` reads its pre-integrated term from the GGX table's third channel. A Frame extension's lobe (`LobeAlphas`, the
  turned frame's GGX alphas) is filtered along its major axis in image-based light (four taps of the prefiltered probe, placed
  by the lobe's visible normals, `prefilteredRadianceAnisotropic`) and sampled from its visible normals in path tracing (bounded spherical caps mixed
  with the baked isotropic lobe, OP10.1). With no Fresnel or Frame kind registered, these paths compile out.
- **Fit.** `MATERIALS_FIT_DROP_EXTENSION` bakes a Fresnel or Frame extension into F0, F90 and roughness (`Bake`) before
  it drops it. A Fuzz closure takes no extension of any interface. The CPU fit keeps interiors apart (OP10.4): a merge that
  touches an Interior extension costs 3 more, so merges that keep interiors apart come first; the byte cap's last resort never
  drops one; a merge makes room for one (Materials_Fit.md). Where a plan still merges two closures with interiors, the
  values merge as any extension's (`MergeExtensions`: the first's medium, the strengths area-weighted; Materials_Cutover.md
  W178).
- **Interior (OP10.4).** The fourth interface: the medium beneath a closure, which its transmission lobe enters. The closure
  contract has a third lobe for it, `SLAB_LOBE_TRANSMISSION` (`EvaluateLocal` over the sphere of l, `Albedo` with a
  transmission channel, `ClosureKindModel::Transmits`). Lighting reads one Interior kind, `DIFFUSE_TRANSMISSION` (OP10.5): the
  Slab kind transmits since OP10.5, its lobe a Lambert across the surface, f_t = rho_t / pi (1 - E(mu_v)) (1 - E(|mu_l|)) /
  (1 - E_avg), so a pixel with it is lit from both sides (deferred, stochastic, forward and image-based light on -N; the light's
  shadow is looked up from the lit side) and the path tracer samples it and continues across the wall. `SUBSURFACE` (OP10.6)
  is a medium raster never reads: its local fallback is in the lowering (below), and the path tracer walks it. `INTERIOR`'s
  media wait for the path tracer's interior (OP10.9).
- **Kinds.** `THIN_FILM` (Fresnel, `KHR_materials_iridescence`, node `orgm_ext_thin_film`), `ANISOTROPY` (Frame,
  `KHR_materials_anisotropy`, node `orgm_ext_anisotropy`; its direction is in its payload, W125) and `F82` (Fresnel, node
  `orgm_ext_f82`: OpenPBR's F82-tint with Hoffman 2023's exponent, inputs `color82` and `exponent`, as MaterialX's
  `generalized_schlick_bsdf` states them; OP10.2) and `INTERIOR` (Interior, node `orgm_ext_interior`, OP10.4: inputs
  `absorption` and `scattering` (color3, 1/m), `anisotropy` (Henyey-Greenstein g) and `thin_walled`; 16 B, Storage
  Layout §5.6) and `DIFFUSE_TRANSMISSION` (Interior, node `orgm_ext_diffuse_transmission`, OP10.5: inputs `weight` (float, 0)
  and `color` (color3, 1); weight t of the closure's diffuse goes through the surface as a Lambert lobe of colour c, the rest
  reflects; thin-walled; 16 B, Storage Layout §5.6) and `SUBSURFACE` (Interior, node `orgm_ext_subsurface`, OP10.6: inputs `weight`
  (float, 0), `color` (color3, 0.8: the multiple-scattering albedo A), `radius` (color3, 1, 0.5, 0.25: the mean free path in
  scene units) and `anisotropy` (Henyey-Greenstein g); it stores INTERIOR's medium, converted from A, radius and g by OpenPBR
  §3.1.2 (van de Hulst inverted, then the similarity relation), and the weight as unorm9; the record's header bit 25 marks the
  pixel; 16 B, Storage Layout §5.6). They are built in (owner OP10 Q2): `org::materials::RegisterShaderRoots`
  registers them for every host (`org::materials::RegisterBuiltInExtensionKinds()`, `ORGMaterials/MaterialKinds.h`).
  `orgm_gltf_material` puts the glTF ones over the base, before the coat and sheen.
- **Surface shaders (OP10.1, OP10.2).** OpenPBR `specular_roughness_anisotropy` (along `geometry_tangent`) and standard_surface
  `specular_anisotropy` and `specular_rotation` lower to `ANISOTROPY` over the base, exactly: the base takes roughness
  sqrt(alpha_y) and the extension the strength that makes alpha_x. OpenPBR `thin_film_*` and standard_surface `thin_film_*` lower
  to `THIN_FILM`. OpenPBR's metal `specular_color` is its edge tint, `F82` with `color82` = mix(1, specular_color,
  base_metalness). Under an OpenPBR coat the base dielectric's IOR is relative to the coat's and its roughness rises
  (min(1, r^4 + 2 x rc^4)^(1/4)), both by the coat's weight; standard_surface's `coat_affect_roughness` and `coat_affect_color`
  are MaterialX's. The coats' own anisotropy (OpenPBR `coat_roughness_anisotropy` along `geometry_coat_tangent`,
  standard_surface `coat_anisotropy` and `coat_rotation`) lowers to `ANISOTROPY` over the coat's closure in the same way; a
  coat without it keeps its program. `orgm_slab` takes the same as `anisotropy`, `rotation` (turns) and `tangent`: absent or
  0, it is the plain slab. Thin-walled subsurface (OP10.5)
  lowers to `DIFFUSE_TRANSMISSION` over the base: OpenPBR (`geometry_thin_walled` true, `subsurface_weight` w,
  `subsurface_color` S, `subsurface_scatter_anisotropy` g) transmits t = w (1 + g) / 2 of colour S and reflects the rest, the
  base colour rewritten so the reflection is (1 - w) base + w S (1 - g) / 2 (OpenPBR §7's thin lobe; the radius means nothing
  on a thin wall); standard_surface (`thin_walled` true) transmits t = `subsurface` of colour `subsurface_color` (its
  `translucent_bsdf`). Both scale the colour by 1 - metalness. A connected `thin_walled` selects no structure; a volumetric
  subsurface (thin_walled false, OP10.6) lowers to `SUBSURFACE` over the base, with the local fallback in the base colour:
  OpenPBR's base colour becomes mix(mix(base_weight base_color, S, w), base_color, metalness) with base_weight 1, the
  extension's weight w (1 - metalness), colour S, radius `subsurface_radius` times `subsurface_radius_scale`, anisotropy g;
  standard_surface's the same with `subsurface`, `subsurface_color` (coat_affect_color's gamma), `subsurface_radius` times
  `subsurface_scale` and `subsurface_anisotropy`. Every raster consumer so shades a diffuse of albedo A, which leaves the
  surface as the walk's light leaves it; the path tracer takes w A out of the diffuse and walks the medium instead
  (`BR_PT_SUBSURFACE_FALLBACK=1` keeps the fallback). The glTF extension `ORG_materials_subsurface` (the demo's fixtures only,
  owner OP10 Q6: `weight`, `color`, `radius`, `anisotropy`) lowers the same way in `orgm_gltf_material`.
  `OpenPBRSurfaceArguments::subsurfaceAdds` (the Skyrim library's Community Shaders PBR records) adds the subsurface instead: with
  D the base's diffuse (after 1 - metalness), the diffuse is k (D + w S) and k w S of it the medium's (thin-walled: w S on each
  side), k = 1 / max(1, max3(D) + w max3(S)), since a slab does not reflect more than it receives; F0 keeps the base colour.
  glTF `KHR_materials_diffuse_transmission` lowers the
  same way (the colour times 1 - metallic). Transmission (OP10.9) lowers to `SPECULAR_TRANSMISSION`, with an `INTERIOR` volume
  where it is thick. OpenPBR has no input for the object's thickness, which raster's refraction ends its path at (the path tracer
  has the geometry), so the library adds one, **an extension of ours and not part of OpenPBR or MaterialX**:
  `orgm_transmission_thickness` (float, 0) on `open_pbr_surface`, `OpenPBRSurfaceArguments::transmissionThickness` in
  `orgm_openpbr_surface` (parameter `transmission_thickness`). It means what glTF's `thicknessFactor` means: a length in the
  object's space, scaled by the node. In USD it is authored in the stage's units and read as `metersPerUnit` times that, as the
  points are, on a network's `ND_open_pbr_surface_surfaceshader` (a value or a link) and on an OpenPBR shader the description path
  reads (a value). Unset or 0, the material's program is the one without the input, and the path runs to the background, at most
  1 m. A thin-walled transmission, or one under a volumetric subsurface, does not read it. It changes no path traced image. A
  `.mtlx` document cannot state it: MaterialX refuses an input its definition lacks. A closure holds two extensions: a third
  (anisotropy, a film and an edge tint together) is dropped by the compiler with a warning.

### 1.11 Provider libraries and the program-set archive (OP9.7)

**Normative.**

- **Provider libraries are read through MaterialX** (`ORGMaterials/ProviderLibrary.h`, "Reading"). The module
  reads no XML and links no MaterialX: a library reaches it as its document's elements (`LibraryElement`), which
  `BuildProviderLibrary` interprets. `ORGMaterialsMtlx` reads documents (`org::materials::mtlx::ReadLibraryDocument`; not
  upgraded, XIncludes read). Offline, the tool `MaterialsProviderLibraries` writes the elements beside the document as
  `<library>.mtlx.bin` (`kSerializedLibraryVersion`), checked in (`terrain_providers.mtlx.bin`,
  `example_providers.mtlx.bin`); `MaterialsProviderLibrariesCheck` fails while one differs from the tool's output. At run
  time `LoadProviderLibrary` reads the serialized form (a warning when the document beside it changed since), or the
  document through MaterialX where the host installed the reader (`InstallLibraryDocumentReader`). Diagnostics name the
  document but no line; a name repeated among one element's children is refused before MaterialX reads the document
(which would keep the first without a word).
- **Retired names** (`ORGMaterials/detail/RetiredNames.h`, 2026-12-21). The library's names began with `br` before `orgm`. A document or
  provider library that uses an old attribute, type, target, `<br_material>`, `<br_external>` or `br_ext_` node is refused
  with an error that gives the new name; any other old node name is an unknown node. Nothing reads the old spelling.
- **Graph serialization** (SlabCore `MaterialGraphSerial.h`, `kMaterialGraphSerialVersion`): a `MaterialGraph` to bytes
  and back, definitions by name, so a read graph compiles to the same program. Another version fails the read.
- **The program-set archive** (`ORGMaterials/ProgramSetArchive.h`, `MaterialsPrograms/program_set.bin`,
  `kProgramSetArchiveVersion`) is keyed by the compiled side: `kHlslGeneratorVersion`, `kMaterialCompilerVersion` and a
  hash of the registered closure and extension kinds. Per program it holds the identity, file, namespace, compile options,
  source graph, variant bits and link (the providers it bound with their versions, the names it left unbound; version 2); for the run, the provider resource union and the displacement and coverage sets (which
  replace `resource_set.txt`, `displacement_set.txt` and `coverage_set.txt`). Another format version is unreadable;
  another compiled side is rejected: a launch seeds nothing from it, and the next preprocess recompiles its programs from
  their graphs. An entry's material, options and source graph are those of the smallest material (by name, then options,
  then graph bytes) that gives the program, so preprocesses of the same content write byte-comparable archives.
  Entries unseen for `kProgramSetKeepGenerations` preprocesses of the whole content are dropped, those only runtimes
  register after `kProgramSetKeepUsageDays` days besides (version 3), so preprocesses run between launches do not drop a
  program only a launch uses and leave it to compile on first use.
- **Known usage.** `ProgramRuntime::Register` records each program it newly registers whose `ProgramSource` names its source
  graph (`graph`, `options`, `hostDebug`) as `MaterialsPrograms/usage/u_<identity>.bin`, with its link, for any host; the next preprocess compiles and deletes them. A contributor program (`RegisterContributorProgram`) records its
  graph the same way when `ContributorOptions::usageOptions` names its compile options (BasicRenderer's contributor host:
  `content`), under `usageName`. After a generator change the preprocess compiles every recorded pipeline that
  included a known program's old file again with its new file and namespace (`PrecompileRecordedShaderBundlesRenamingDefines`:
  a contributor's pass, which no program bin covers).
- **Preprocess.** The policy is the module's `UpdateWarmCache` (`ORGMaterials/ProgramWarmCache.h`, CT7): usage, expiry,
  relinking, variant and case selection, the archive and pruning. BasicRenderer supplies its variant list and compile function:
  `PreprocessMaterialPrograms` (`BasicRenderer/Assets/ShaderArtifactCompilation.h`) compiles content
  graphs, the terrain forms, the archive's programs and the usage files against the registries it is given, a known
  program against the one that binds exactly its link (`ProgramSetLinkMatches`), else the first. The demo runs it as
  `BasicRenderer.exe --preprocess [--preprocess-documents <dir>]`, device free (DXC only), and takes scene content through
  known usage, not by importing scenes (W146). SARP's preprocessor calls `LowerMaterialDescriptions`, then
  `PreprocessMaterialPrograms`.

---

## 2. Numeric semantics (§16 item 13)

### 2.1 Types and precision

**Normative.**

| Type | Generated HLSL | f64 reference | CPU twin of an imported function |
|---|---|---|---|
| `float`, colours, vectors, matrices | 32-bit `float` | `double` | 32-bit `float` |
| `integer` | 32-bit `int`, two's-complement wrap | `int32_t` with wrapping arithmetic (no signed-overflow UB) | `int` |
| `boolean` | `bool` | `bool` | `bool` |

- **No `half` in value evaluation.** Values are float everywhere: coordinates tiled 100× would lose whole texels in half
  (ULP 0.0625 at 100), and the compiler cannot prove ranges. Half and other packed formats appear only in storage (guide
  targets and records, §16 item 7), encoded by kinds. Open: an opt-in half path for colour-only subgraphs, if OP3 shows
  register pressure that it would relieve.
- **CPU twins of imported functions are float32**, not f64. MaterialX's noise hashes float bit patterns
  (`floatBitsToInt`), which only float32 reproduces. The f64 reference calls these twins and widens the result.
- **Denormals** may flush to zero in generated code (DXIL's default). Tests keep inputs out of the denormal range.
- **Constant folding** (static parameters, compiler literals) evaluates in f64 with the rules below and rounds once to
  float. Instance slots never fold.

### 2.2 The rule

**Normative.**

1. **Where MaterialX defines a result, it is the rule**: the specification first, then its `genglsl` implementation where
   the specification is silent (e.g. `smoothstep`'s boundaries).
2. **Where MaterialX leaves a result undefined** (an input outside "Accepted Values", or GLSL undefined behaviour), the
   result here is a total, finite function, given in §2.3. This refines MaterialX; it does not contradict it.
3. **The exceptions kept from `SlabGraph`** (§2.3) contradict MaterialX's de facto GPU behaviour where that behaviour is
   NaN or infinity. They are kept because a single non-finite pixel poisons storage, denoiser history and TAA.
4. **Node rules are ours, imported bodies are not.** Every operation the compiler emits for an inline node rule follows
   §2.3 (a `/` inside `remap` is a guarded divide). Code inside an imported function body keeps MaterialX's arithmetic
   unchanged, since it is MaterialX's reference behaviour, except for the rewrites in §2.5.
5. **Overflow is not guarded in value nodes.** A finite input can still overflow (`exp(100)`). Finiteness is enforced at
   the closure boundary (§2.4).

### 2.3 Operator table

`ulp` and `FLT_MIN` are float32's. Rows marked *exception* differ from MaterialX's GLSL output for the same inputs.

| Operator | Edge | Result here | MaterialX | Fixture case (`numeric_edges.mtlx`) |
|---|---|---|---|---|
| `divide` (scalar, vector, colour) | `b = 0` | `0`, per component | `a/0`: ±inf or NaN | `div_zero`, `div_zero_vec` — *exception, from `SlabGraph::Divide`* |
| `divide` (matrix), `invertmatrix` | singular (`det = 0`) | zero matrix | inverse of a singular matrix | `invert_singular` — *exception* |
| `sqrt` | `x < 0` | `sqrt(max(x, 0))` | NaN (accepted values `[0, +inf)`) | `sqrt_neg` — *exception, from `SlabGraph::Sqrt`* |
| `power` | `x < 0` | `pow(max(x, 0), y)` (so `(−2)² = 0`) | `pow`: NaN for `x < 0` on GPUs | `pow_neg_base` — *exception, from `SlabGraph::Pow`*; signed powers use `safepower` (`safepow_neg` = −8) |
| `power` | `x = 0, y < 0` | `0` (the reciprocal of 0, by the divide rule) | +inf | `pow_zero_neg` — *exception* |
| `power` | `x = 0, y = 0` | `1` | `exp2(0·log2 0)` = NaN | `pow_zero_zero` |
| `ln` | `x ≤ 0` | `ln(max(x, FLT_MIN))` (≈ −87.34 at 0) | −inf or NaN (accepted `(0, +inf)`) | `ln_zero` |
| `normalize` | length 0 | the zero vector | NaN | `normalize_zero` |
| `normalmap` | the perturbed vector has length 0 (a texel that decodes to zero, e.g. 0.5 grey) | the input `normal`, normalized | NaN | `definition_using_definitions` (MaterialX test suite) |
| `magnitude`, `distance` | — | as MaterialX | — | — |
| `clamp` | `low > high` | `min(max(x, low), high)` (`high` wins) | GLSL undefined | `clamp_inverted` |
| `smoothstep` | `low ≥ high` | MaterialX's `mx_smoothstep_float`: `x ≥ high` → 1, else `x ≤ low` → 0 | same | `smoothstep_degenerate` = 1 |
| `remap` | `inlow = inhigh` | `outlow` (guarded divide) | ±inf or NaN | `remap_degenerate` = 2 |
| `modulo` | any | GLSL `mod`: `a − b·floor(a/b)`; the sign of `b` (non-negative for `b > 0`). **Never HLSL `fmod`**, which truncates. | same | `mod_negative` = 0.75 |
| `modulo` | `b = 0` | `0` | NaN (accepted `b ≠ 0`) | `mod_zero` |
| `fract` | — | `x − floor(x)` (HLSL `frac` is the same) | same | — |
| `asin`, `acos` | `|x| > 1` | input clamped to [−1, 1] | NaN | `acos_out_of_range` = 0 |
| `atan2` | `(0, 0)` | `0` | GLSL undefined | `atan2_origin` |
| `round` | halfway | to even (`round(2.5) = 2`); the f64 reference uses `nearbyint` under round-to-nearest, not `std::round` | GLSL: implementation-defined; HLSL `round` is to even | `round_half` = 2 |
| float → `integer` (`floor`, `ceil`, `round` integer variants, `convert`) | NaN, out of range | D3D's rule: NaN → 0, out of range clamps to `INT_MIN`/`INT_MAX` | GLSL undefined | `floor_to_int_huge` = 2147483647 |
| `exp`, `tan`, any overflow | result beyond float | unguarded (±inf); the closure boundary makes it finite | same | `exp_overflow` |
| comparisons, `ifequal` | — | exact float comparison | same | — |
| `min`, `max` with equal operands | — | `in1` | — | — |

Costs: each guard is one compare and select, emitted only where the operand is not a compiler-known safe value (a
non-zero literal divisor, a literal exponent ≥ 0, a value proven ≥ 0). The common program (texture × constant into a
slab) has none.

### 2.4 Finiteness at the closure boundary

**Normative.**

- Instance constants are checked on the CPU when written: a non-finite slot value is rejected by the edit API and replaced
  by the input's default at load, with a diagnostic.
- The compiler marks each value **finite-safe** when it is built only from finite-safe operations on finite-safe operands.
  Safe operands: slots, literals, samples of UNORM, SNORM, sRGB and BC formats, and host values the host declares finite
  (UVs, positions, normals). Safe operations: every row of §2.3 except overflow-capable ones (`exp`, `tan`, `power` with
  a non-literal exponent, `divide` by a value not bounded away from 0, imported functions, providers that do not declare
  finite output, float-format texture samples).
- Every value that reaches a closure or cover input, `coverage`, `displacement`, `occlusion`, emission or a `blend.*`
  export and is not finite-safe passes one `isfinite` select per component; a non-finite component becomes that input's
  schema default. Range clamps (roughness, albedo ≤ 1) are the kind's job (its schema), not the value language's.
- A closure normal input of length below `1e-6` (after the `normalize` rule gives zero) is replaced by the geometric
  normal by the kind's input decode.
- A Slab's glint with `glint_density` at or below 0 is no glint (OP9.4): the reference drops it, and the kernel's form
  rules clear the closure's glint flags. A graph that needs a glint on some samples only (a fold whose layers' glints differ;
  the terrain's dominant glint layer, absent where none weighs) sets `glint` true and drives the density to 0 where it has
  none, since a parameter fold's elements and default must share one structure.

Open: whether float-format textures (EXR displacement, HDR emission) are common enough that their `isfinite` selects
matter. Probably not; measured in OP3.

### 2.5 Agreement between the three implementations

**Normative.**

- **Matrices.** MaterialX writes matrices row-major and transforms row vectors: `transformmatrix(v, M) = v·M`, with the
  translation in the last row of a `matrix44` (`(v, 1)·M` for a `vector3`). The generated HLSL builds `float3x3`/`float4x4`
  from the document's row-major values and emits `mul(v, M)`. `MaterialsNodeImport` must rewrite GLSL matrix products
  for that storage: GLSL `m * v` becomes `mul(v, m)`, `v * m` becomes `mul(m, v)`, `m1 * m2` becomes `mul(m2, m1)`
  (`mx_matrix_mul` in `genglsl/lib/mx_math.glsl`; MaterialX's Slang generator notes its borrowed GLSL has transposed
  matrices). The f64 reference follows the same convention.
- **Token rewrites with a semantic trap**: `mod` → a GLSL-semantics `mx_mod` helper, never `fmod`; `atan(y, x)` →
  `atan2(y, x)`; `fract` → `frac`; `mix` → `lerp`; `floatBitsToInt` → `asint`; `inversesqrt` → `rsqrt`.
- **Derivative intrinsics** in imported bodies are rewritten (§3.7): `mx_aastep` (used by `splitlr`, `splittb`) calls
  `dFdx`/`dFdy`; `mx_hextile` and `mx_heighttonormal_vector3` do too, but those are ours (rewritten, not imported).
- **Tolerances.** T1 and T2 compare the f64 reference with WARP output per fixture and node. Starting values: arithmetic
  and inline rules within `4 ulp(|ref|) + 1e-7`; transcendental intrinsics within `2e-6·|ref| + 1e-6`; imported functions
  (float twin against WARP) within `1e-6` absolute, with integer hash intermediates bit-exact; edge cases of §2.3 exact.
  Open: these are starting values; OP1 sets them from WARP measurements, and T3 (hardware) compares raster against the
  path tracer on the same GPU instead.

---

## 3. Derivatives (§16 item 8)

### 3.1 Model

**Normative.**

- Gradients are **screen-space forward-mode duals**: a differentiated value `x` carries `(x, ∂x/∂X, ∂x/∂Y)`, where `X`, `Y`
  are the sample's footprint axes (one pixel in screen space for pixel consumers; the cone's axes for rays, §3.2).
- **Only coordinate subgraphs carry gradients.** A coordinate subgraph is the backward cone of:
  - the coordinate input of every gradient-filtered sample (an explicit-level or explicit-bias-only sample needs none);
  - every custom-node or provider input that declares it needs a gradient (e.g. the POM node's `texcoord`);
  - the coordinate inputs of `splitlr`, `splittb` (their antialiased step, §3.7) and of `heighttonormal`.
  Everything else is evaluated without duals.
- **Gradients are analytic in every consumer**, including forward pixel shaders. No generated code uses `ddx`/`ddy` on a
  computed value. So a sample inside a `branch` is valid (no quad divergence), compute and ray consumers need no quad,
  and forward, deferred and path-traced pixels see the same mip for the same footprint (principle 2).

### 3.2 Seeds

**Normative.** Seeds are the gradients of the host-fetched inputs. Every consumer derives them the same way: from
barycentric derivatives, as the host fetch already does (`BarycentricDeriv`, `clodFetch.hlsli`).

| Consumer | Barycentric derivatives from |
|---|---|
| Visibility buffer (compute) | The pixel's screen-space derivatives of the triangle, as today. |
| Forward pixel shader | The same analytic form from the triangle (or `ddx_fine`/`ddy_fine` of the interpolated barycentrics, equal within tolerance). Only seeds; nothing downstream uses hardware derivatives. |
| Ray consumers (path tracer, deferred hit shading, CLod ray hits) | The ray cone: a footprint on the triangle's plane, `coneWidth` across the ray and `coneWidth / max(|cos θ|, 0.05)` along it, as `CLodPathHitBarycentrics` (`clodFetchPathHit.hlsli`) does. The cone is the camera pixel's at primary hits and spreads per bounce as the path tracer does today. The per-edge form in `clodFetch.hlsli` (`g_clodRtConeWidth / length(edge)`) is replaced by this one. |

From barycentric derivatives:

- **Interpolated streams** (UVs, colours, normals, positions, tangents): `∂a/∂X = Σᵢ aᵢ ∂λᵢ/∂X` over the triangle's
  vertices. The provider does this; a material never sees barycentrics.
- **Field inputs** (world position and anything a provider computes from it): from `∂P/∂X`, `∂P/∂Y`.
- **Screen inputs** (`Screen` domain): `∂(screen uv)/∂X = (1/width, 0)`; primary visibility only.
- **Constant within the sample** (slots, per-frame and per-instance values, `time`, `frame`, instance matrices): zero.
- **Resource-view providers**: a value read from a view carries no gradient unless the provider declares one; their
  standard addressings (a UV set, world-planar, screen) take their coordinate's gradient as above.

### 3.3 Rules per primitive class

**Normative.** Rules for the primitive classes of [Materials_Language_Primitives.md](Materials_Language_Primitives.md).
Flattened nodes have no rule of their own: they are differentiated through their expansion.

| Class | Nodes | Rule |
|---|---|---|
| Constant | `constant`, unconnected inputs, `dot` (pass-through) | zero; `dot` passes its input's |
| Linear and construction | `add`, `subtract`, `invert`, `combine*`, `separate*`, `extract`, `convert` (float types), `place2d` (flattened), `dotproduct`, `crossproduct`, `transformmatrix`, `transformpoint`/`vector`/`normal` (constant matrices) | linear; products of two varying operands by the product rule |
| Products and quotients | `multiply`, `divide`, `mix` (varying weight), `remap`, `modulo`, `magnitude`, `distance`, `normalize` | product and quotient rules. Every quotient in a gradient uses the guarded divide (§2.3), so where the value's divisor is 0 the gradient term is 0. `modulo`: `da − floor(a/b)·db`. |
| Smooth elementary | `sin`, `cos`, `tan`, `asin`, `acos`, `atan2`, `exp`, `ln`, `sqrt`, `power`, `safepower`, `smoothstep` | chain rule on the totalised function of §2.3: zero where an input is clamped (`sqrt` and `ln` below their domain, `asin`/`acos` outside [−1, 1], `power`'s base below 0); the chain rule's own divisions guarded (`d sqrt(x) = dx / (2 sqrt x)` is 0 at `x = 0`) |
| Piecewise linear | `absval` (`sign(a)·da`), `min`/`max` (the selected operand's; `in1` on ties), `clamp` (`da` strictly inside, else the bound's gradient), `fract` (`da`) | as stated. `fract` passes the gradient through its jumps: tiled coordinates filter without seam spikes, unlike hardware quad derivatives. |
| Piecewise constant | `floor`, `ceil`, `round`, `sign`, `cellnoise2d`, `cellnoise3d` (constant on each unit cell), comparisons, `and`/`or`/`not`, every integer or boolean output | zero |
| Selection | `ifgreater`, `ifgreatereq`, `ifequal`, `switch` | the gradient of the selected input; the condition contributes none |
| Texture sample | `image` and every sampling node (ours) | **none**: §3.4 |
| Imported function without a hand rule | the 28 function-implemented primitives but `cellnoise*` (piecewise constant, above; since OP5 stage 4d) (noise family, `worley*`, `fractal*`, ramps, splits, `burn`/`dodge`, HSV, `luminance`, `premult`/`unpremult`, `rotate2d`/`3d`, `creatematrix`, `flake*`, `disjointover`, `normalmap`, `smoothstep_float`) | three-point evaluation (§3.6) |

A hand rule may replace three-point evaluation for an imported function (linear ones first: `rotate2d`, `rotate3d`,
`luminance`, `creatematrix`, the `transformmatrix` functions, `ramplr`/`ramptb`, `smoothstep_float`), once a test checks
it against finite differences (OP2). Open: analytic gradients of Perlin and fractal noise, if OP3 shows three-point
evaluation of noise in coordinate subgraphs is costly (`computed_uvs.mtlx` triples its noise).

### 3.4 Through a texture sample (dependent reads)

**Normative.**

- **A sample's result carries no gradient** unless its node provides one. So a dependent read (`uv + k·tex(…)`, flow
  maps, distortion, parallax offset from a height sample) filters with the gradient of its non-texture terms only.
  This is a stated approximation: it ignores the texel-to-texel variation of the inner texture, which is what makes
  hardware quad derivatives produce mip pops and seams on such content.
- **A node that needs the gradient of a value computed from samples** (`heighttonormal`, and `bump` through it) gets it by
  three-point evaluation of that input's subgraph, samples included (§3.6). That is "the node provides one". It costs
  the subgraph twice more; the compiler reports it. A step moves the external values that carry gradients; what a custom
  node reads from the host by itself stays, so a height from such a node alone is flat. With no footprint (or where the
  coordinate does not span it) the node is flat, (0.5, 0.5, 1).
- **`hextiledimage` and `hextilednormalmap`** sample three times, each tile with the coordinate's gradients turned and scaled
  as the tile is. Two results differ from MaterialX 1.39.6. Its normal map turns each tile's tangent frame the same way as the
  tile's coordinate, which lights the relief from a direction off by twice the tile's rotation; ours turns it back. Black
  samples at full `falloffcontrast` blend by the tiles' weights, where it divides by zero. The normal map's result is a
  normal, not a texel: without a texture each sample is `default`, and the flat default gives the `normal` input.
- **The footprint as a value.** `orgm_footprint` is the length of the longer of a coordinate's two gradients; its own gradient
  is zero. `orgm_filter_width` returns its coordinate and changes its gradients: times `scale`, then lengthened to `width`
  along their own direction (along the coordinate's first and second axis where they are zero). They are the way to control a
  mip: a bias is `scale` = 2^bias (`orgm_mip_bias`), a fixed footprint `scale` 0 and a `width`. A graph has no explicit
  level, because the level depends on the texture's size, which a document does not know. Both make a coverage programmable.
  Streaming feedback asks for the levels the scaled footprint reads; with `scale` 0 it asks for every level. The CPU
  reference does not see a filter width (Materials_Cutover.md W327).
- A sample inside a coordinate subgraph is itself evaluated once per three-point point only when a gradient-demanding
  node needs it; forward mode never re-samples.

Fixtures: `animated_textures.mtlx` (footprint, filter width, the texture animation functions). `derivative_rules.mtlx` (flow-map distortion, `fract` tiling, an integer cell path, a conditional on world
position, `heighttonormal` from a sampled height). `computed_uvs.mtlx` (existing) covers affine, trigonometric and noise
rules.

### 3.5 Conditionals and `branch`

**Normative.**

- A conditional selects the gradient with the value. The condition carries none (it is piecewise constant).
- Both sides are evaluated, duals included, unless the node is a branch (plan §3.2). Then each side is computed inside
  its block, and the unselected side is not evaluated. Because gradients are analytic (§3.1), a gradient-filtered sample
  inside a branch side is valid in every consumer.
- Which conditionals are branches (generator 9, OP5 stage 4d; Materials_Codegen.md §3): those marked `branch`, and those
  one of whose sides alone reads a texture or a custom node. The value is the same either way, so a graph cannot tell;
  only the cost differs. A conditional whose value carries gradients stays a select for now.
- At the switch point the gradient is discontinuous. Nothing smooths it; the hardware behaves the same.

### 3.6 Integer, boolean and matrix values

**Normative.**

- `integer` and `boolean` values carry no gradient, and the compiler allocates none. Conversions from float drop it;
  conversions to float start from zero.
- Matrix values carry a gradient only when they vary within a sample's footprint (a matrix computed from varying values,
  a provider's). Matrix products then use the product rule per element. Instance, per-frame and space-transform matrices
  are constant: zero.

### 3.7 Imported functions and custom nodes

**Normative.**

- **Rule kinds.** Every function-like node has one:

  | Rule | Meaning | Who may use it |
  |---|---|---|
  | `analytic` | a hand rule in the compiler | primitives (§3.3) |
  | `none` | outputs carry no gradient (like a sample) | custom nodes, providers |
  | `passthrough:<input>` | each vector output of the input's type takes that input's gradient | custom nodes (the POM node) |
  | `provided` | the function returns its outputs' gradients; it receives its inputs as duals | custom nodes, providers |
  | `finite` | three-point evaluation | the default for imported functions and for pure custom nodes without a rule |

- **Three-point evaluation.** With the inputs at the sample `x₀`, the compiler evaluates the function three times: at
  `x₀`, at `x₀ + ∂x/∂X` and at `x₀ + ∂x/∂Y`, offsetting every input that carries a gradient by its own seed and leaving
  integer, boolean and gradient-free inputs alone. The output gradients are the forward differences. The step is one
  footprint, not an infinitesimal: the result is the secant over the footprint, which is what filtering wants and what a
  quad derivative measures. All outputs of a multi-output node come from the same three evaluations. The cost (three
  calls) is in the program report.
- **Purity is required for `finite`.** A pure node's results depend only on its arguments and on resources it declared
  read-only and stable within the frame. It writes nothing (no UAV, no feedback), and uses no wave, quad or derivative
  intrinsics and no per-sample state not passed as an argument. MaterialX's imported pattern functions are pure. A
  custom node that is impure has rule `none` or `provided`; an impure node with neither, inside a coordinate subgraph, is
  a compile error (the material renders as proxy, with a diagnostic).
- **Derivative intrinsics in imported bodies.** `MaterialsNodeImport` rewrites `dFdx(e)`, `dFdy(e)` and `fwidth(e)` into
  extra parameters that receive the forward-mode gradients of `e`. Today this concerns `mx_aastep` only, so `splitlr` and
  `splittb` take their texcoord as a coordinate (§3.1). Generated and custom code never calls `ddx`/`ddy`: they are not
  defined in compute.
- **Registration in a document.** A custom node defined in a document (not registered from C++) carries its registration
  as attributes on its `orgmhlsl` `implementation`: `orgmpure`, `orgmderivative` (one of the rules above), `orgmrequires`,
  `orgmstages`. MaterialX accepts custom attributes. The C++ registration has the same fields. Absent attributes: impure,
  no stated rule, no requirements, all stages; so a coordinate-subgraph use fails until the author states purity.
- **Custom surface nodes** (OP7.2). A custom node definition whose one output has type `orgmsurface` declares its static
  shape with `orgmshape` on the `nodedef` (or on its `orgmhlsl` implementation): `slab` (one Slab closure) or `slab+glint`
  (one Slab closure that may carry a glint). The C++ registration's field is `CustomNodeDef::surface`
  (`CustomSurfaceShape`, closures by kind and glint). Its HLSL function is
  `bool F(MaterialsHostSample s, inputs…, out MaterialsClosure c)`, the inputs passed as a value node's (duals by its
  `orgmderivative` rule, texture handles by role); it returns false where the node has no surface. A surface output without
  `orgmshape`, an unknown `orgmshape`, another shape (several closures, another kind: W28) or other outputs beside the surface
  are errors, and the material renders as its proxy. The node has no coverage or displacement slice (coverage 1) and needs
  no CPU twin (LS2 open). It composes like any surface: `orgm_mix`, `orgm_weight`, `orgm_layer` (an exact Mix; a
  `parameter`-mode Mix over it is refused, as over a field surface). An `orgmsurface` definition without an `orgmhlsl`
  implementation is a closure kind (§3.5), not a custom node. Fixture `custom_surface.mtlx`.

### 3.8 Iterative techniques and texture handles

MaterialX graphs have no loops, so parallax occlusion mapping, relief mapping and similar marches cannot be subgraphs.

**Normative.**

- **Iterative techniques are custom nodes** that take the textures they march as **texture handles**: inputs of type
  `filename` (uniform, as MaterialX requires). A handle is a binding role of the program like an `image`'s `file`. The
  instance layout carries it in the binding span. The generated call passes the span entry as a `MaterialsTexture`
  value (descriptor index, sampler index, streaming id, packed bits, and the role); the node samples through the module's helpers, never through a
  raw descriptor.
- **Handles from data (OP9.2, LS3).** A handle can also come from a record list: `orgm_list_get_filename(name, field, index)`
  reads a record's `filename` field. Connected to an `image`'s `file` or to a custom node's handle input, it selects a
  texture per sample. Such a handle is not a binding role. It is the record's four words laid out as a span entry
  (`MaterialsDataTexture`, role `MATERIALS_ROLE_DATA`), and it is sampled through `NonUniformResourceIndex` like every
  texture. A missing handle (an unregistered list, an empty cell, an index past the count) is `MaterialsNullTexture()`:
  an `image` returns its `default`, and a custom node can test it with `MaterialsTextureValid`. A handle from data has no
  gradient of its own: the sample uses the coordinate's. The host reports streaming feedback for it per texture (plan
  §11.5 OP9.2).
- A literal handle is uniform. Besides a handle from data, a per-sample choice between textures is an array texture and
  an index value (plan §3.2). In generated code the handle is a `MaterialsTexture` (span entry and role).
- **Handles beyond 2D.** orgmlib types `orgmtexture2darray`, `orgmtexture3d` and `orgmtexturecube` are handles of a 2D
  array, a 3D texture and a cube. They come from data only: a record list field of that type (`orgm_list_get_<type>`); a
  literal value binds nothing and is the empty handle. `filename` stays the 2D handle. orgmlib samples them:
  `orgm_image2darray(file, layer, default, texcoord)` reads layer `layer` (an integer; the texture clamps it to its layers)
  at the coordinate, `orgm_image3d(file, default, texcoord)` at a `vector3` coordinate (u, v, w), and
  `orgm_imagecube(file, default, direction)` along a direction (default the world normal; not normalised first). Each
  returns `float`, `color3`, `color4`, `vector2`, `vector3` or `vector4` like `image`, decodes by the file input's
  colour space as `image` does, and returns its `default` for an empty handle. The array and the 3D coordinate follow
  §1.2 (v flipped, the depth not); a cube direction is used as given. The array honours the handle's address modes as
  an `image` does (constant outside gives the default); 3D and cube sample with the handle's sampler. Each samples with
  `SampleGrad` and its coordinate's gradients, in the module's own HLSL (`materialTextureDims.hlsli`); a host without a
  descriptor heap defines `MATERIALS_HOST_TEXTURE_DIMS` and implements the three `MaterialsHostSample*` functions. They
  report no streaming feedback of their own.
- **Gradients.** An iterative node receives its coordinate as a dual and declares how its output coordinate is
  differentiated. For POM the rule is `passthrough:texcoord`: the marched coordinate takes the input's gradient, which
  is the usual practice and avoids mip pops along the march. Its internal height reads use `SampleGrad` with the input's
  gradients or an explicit level.
- **Feedback.** Samples inside a custom node report nothing of their own. The samples that read at the node's output
  coordinate report against the base its derivative input derives from, with the passed-through gradient (OP5 owner
  decision, `Materials_Cutover.md` §4).
- **Loop bounds** that are uniform integers are static (§1.1 rule 5), so the march count is a compile-time constant.
- **Stages.** A march that needs the view direction declares the requirement (`view_tangent`) and the stage `surface`.
  It cannot feed coverage or displacement unless it declares those stages and its requirements are available there.
  `orgm_parallax_uv` takes `view` in world space (`Vworld`) and the tangent frame as inputs, so it needs no `view_tangent`.

Fixture (new): `pom_texture_handle.mtlx`: `fixture_pom` with a `filename` height map, a uniform `steps`, the four
registration attributes, and two samples at its output coordinate. `custom_node.mtlx` (existing) is the procedural case
without handles.

**Folds (OP9.3, Layered Study LS4).** A bounded loop over a record list is a *fold*: a call of a node-graph definition (the
*body*) with three attributes on the calling node.

```xml
<fold_layer_surface name="layers" type="multioutput" orgmfold="parameter" orgmlist="demo.splats" orgmmax="4">
  <input name="top" type="float" nodename="highest" output="key" />
  <input name="default" type="orgmsurface" nodename="base" />
</fold_layer_surface>
```

- `orgmlist` names the record list; `orgmmax` is the bound, a program constant (it enters program identity; the list's
  contents and length do not). The loop runs `n = clamp(count, 0, max)` times, the count read at the sample.
- The body's integer input `index` is the element's and is never given. Its other inputs are the fold's arguments, the same
  for every element. Its `default` input, when it has one, is also the fold's result over no element (else the output
  type's zero, or the empty surface); it is passed to the body only if the body reads it.
- `orgmfold` is the combine, over the body's outputs by name:
  - `sum` (output `out`, any float type): `default + sum of out_i`, in element order.
  - `argmax` (outputs `out` and `key`): the `out` of the first element with the strictly largest `key`; with no element the
    default and key 0.
  - `parameter` (outputs `out`, one closure, and `weight`): one closure, the chain of pairwise parameter merges of the
    elements' closures, each at `w_i / W_i` (`w_i = max(weight_i, 0)`, 0 when not finite; `W_i` the weights so far), then
    the default merged last at `max(1 - W, 0) / max(W, 1)`. Weights are normalised by `max(1, W)`, so the default fills
    what the weights leave. With an empty default the merge is weighted by `min(W, 1)`. The fold's `weight` output is `W`.
    The body must be one closure (no mix, layer or weight), and the default must have its structure.
  - `exact` (outputs `out` and `weight`): `max` at most 4 (`kFoldExactMaxLimit`). The same coefficients as `parameter`,
    each a `Mix(Exact)`: every element's closures are kept (elements past the count at weight 0), so the program's shape is
    the body's `max` times and the fit brings it to budget at compile time. The compiler unrolls it before compiling.
- Limits: `max` at most 64 (`kFoldMaxLimit`); folds do not nest (a body has no fold).
- Lowering: the loader lowers the call to orgmlib's `orgm_fold_index` and `orgm_fold_*` nodes; `ExpandFolds` (`MaterialFold.h`)
  unrolls an `exact` fold before compiling. Code generation emits a `[loop]` with an early exit at the count, and a
  `parameter` fold merges in the program (`materialFold.hlsli` `MaterialsFoldMerge`, the fit's merge, so its host binds the
  fit tables). A list is opened once per function body and coordinate.
- Reference and derivatives: the f64 reference runs the body per element (an interpreter loop); a body's texture samples are
  differentiated per element with the sample's seeds, and a sum fold's float result carries the gradient sum.

**Pattern: normalising over a list (C4).** A combine does not normalise by a quantity it has not seen yet. Two folds do it:
the first computes what the weights need (a `sum` of the weights, or an `argmax` for the largest height), the second takes it
as an argument. The height blend of `Scripting/Scenarios/Materials/fold_layers.mtlx` is the second form: an argmax fold
returns the highest layer's height `H`, then a parameter fold weights layer `i` by `saturate((h_i - H + depth) / depth)`.

Fixture: `fold.mtlx` (a sum, an argmax, a parameter fold with and without a default, an exact fold of max 2 over
`test.splats`).

### 3.9 Consistency with the other OP0 rules

- **Feedback (findings item 11).** A coordinate base is a coordinate subgraph root with its own gradient: an affine
  function of a UV set or projection shares its base (log2 offset from the CPU), anything else is a new base. The v flip
  of §1.2 is affine and shares the base. Dependent reads, iterative nodes and three-point nodes in coordinates make new
  bases, and their gradients come from this section at no extra cost.
- **Slot classes (findings item 5).** Per-frame and per-instance values are constant within a sample: zero gradient.
  An animated UV offset therefore does not blur the texture.
- **Generated programs (findings item 4).** Derivative code is part of the generated program file, so a change to a rule
  is a compiler version change (plan §4.1 stage 4).

---

### 2.6 Amendments from OP3 (2026-12-09)

- Finiteness (§2.4) is float32's: the reference treats |x| > FLT_MAX as non-finite at every boundary
  (`FiniteInFloat`), so `exp(100)` is non-finite in all three implementations.
- Blend exports get the §2.4 finite select at their boundary, like closure inputs.
- `extract` on a matrix returns a row, as MaterialX defines it (reference, gradient rule and generator).
- An instance row holds 24 stream-presence bits; the generator warns above that.

## 4. Changes to the plan

| Section | Change |
|---|---|
| §3.2 Textures | Addressing modes and filtering (except MaterialX's `constant`) are binding data (the span entry's sampler), not program structure. |
| §3.3 | Per-frame and per-instance classes are reached by provider name spaces: `material.*` (dynamic) and `instance.*` (per-instance). |
| §4.1 stage 3 | Class rules of §1.1, in particular: MaterialX `uniform` numbers are slots; uniform strings, booleans and integers are static. |
| §4.1 stage 4 | Program identity includes the MaterialX version and the hash of the imported node library. |
| §4.1 stage 6 | Seeds come from barycentric derivatives in every consumer; rays use `CLodPathHitBarycentrics`' anisotropic cone form; gradients are analytic everywhere, including forward pixel shaders. Rule kinds `analytic`, `none`, `passthrough`, `provided`, `finite`. Three-point evaluation is a one-footprint forward difference. |
| §4.3 | `MaterialsNodeImport` must rewrite matrix products for row-major storage, `mod` to GLSL semantics, and derivative intrinsics into parameters (`mx_aastep`: `splitlr`, `splittb`). CPU twins are float32. |
| §5.4 class 1 | Its affine transform is converted from MaterialX to D3D UV space on the CPU (§1.2). |
| §9 importers | glTF stops flipping normal-map green; Skyrim's library inverts green and converts NIF UV transforms to MaterialX space; mesh streams declare their UV origin and a name table. |
| orgmlib | Drop `uniform` from `orgm_material` `alpha_cutoff` (both definitions). Document-defined custom nodes carry `orgmpure`, `orgmderivative`, `orgmrequires`, `orgmstages` on their `orgmhlsl` implementation. |
| §10 | Add the fixtures of §1.8, `numeric_edges.mtlx`, `derivative_rules.mtlx` and `pom_texture_handle.mtlx` to the set and to `MATERIALS_MTLX_FIXTURES`. |
| §11.5 OP9.3 (as built) | `fold` is a call of a node-graph definition with `orgmfold`, `orgmlist` and `orgmmax`, not an `orgm_fold` node taking a function (§3.8): MaterialX has no function values. |
| §11.5 OP9.5 (as built) | `ANISOTROPY`'s direction is in its extension payload, not a tangent in the basis table (Materials_Cutover.md W125). |
| §11.5 OP9.7 (as built) | Provider libraries are read through MaterialX offline or by a host that installs the reader, and reach `ORGMaterials` as serialized element trees (§1.11); `ORGMaterials` links no MaterialX. |

## 5. Open

- glTF bitangent sign against today's output (§1.2). (The USD importer's UV origin was resolved in OP9.6b, §1.2.)
- Skyrim vertex colour space (§1.3); SARP world scale in meters (§1.4).
- Absolute time in `PerFrameBuffer`, and its wrap period (§1.5).
- UDIM support (§1.6).
- Half precision for colour-only subgraphs (§2.1); `isfinite` cost on float textures (§2.4); numeric tolerances (§2.5).
- Analytic noise gradients (§3.3).
- From OP9.5-OP9.7: Skyrim content through networks (W139); USD displacements other than one height texture.
