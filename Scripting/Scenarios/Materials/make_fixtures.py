"""Writes the glTF material fixtures for the slab baselines (docs/material/Slab_Implementation_Plan.md P0.1) beside this script.

    python make_fixtures.py

One model per file, each one mesh with one material, metres, +Y up, so MaterialBaselines.cs can place them and every
fixture's material identity is its file name. Standard library only; the outputs are committed, as in ../assets.

    dielectric_r{RR}.glb   white dielectric sphere, roughness RR/100     (diffuse, F0 0.04, the roughness sweep)
    metal_r{RR}.glb        gold metal sphere, roughness RR/100           (metal lobe, energy compensation)
    red_dielectric.glb     coloured matte dielectric sphere
    coat_sphere_gltf.glb   red_dielectric under KHR_materials_clearcoat 1, roughness 0.05 (coat_sphere.usda's, traceable: the
                           path tracer has no assemblies, which USD models are)
    coat_rough_sphere_gltf.glb  the same with clearcoat roughness 0.4
    emissive_panel.glb     upright quad, emissive (1, 0.5, 0.2) x KHR_materials_emissive_strength 4
    normal_card.glb        upright card whose normal map tilts four bands to +x, -x, +y and -y (NormalMap.cs)
    normal_card.usda       the same card as UsdPreviewSurface (skyrim_library/normal_card.usda: as a Skyrim shape, its map green down)
    normal_card_geometry.glb  the same four tilts as vertex normals, without a normal map: what normal_card.glb must look like
    coat_bumpy_sphere_gltf.glb  red_dielectric with a strong bump normal map under a clear KHR_materials_clearcoat: the coat
                           keeps the geometric normal (P5.2), so its reflection stays sharp over the bumpy base
    ior_one_sphere.glb     white dielectric, KHR_materials_ior 1.0: F0 0, no reflection at any angle (P5.2)
    ior_diamond_sphere.glb white dielectric, KHR_materials_ior 2.4: F0 0.17
    specular_off_sphere.glb  white dielectric, KHR_materials_specular specularFactor 0: diffuse only, also at grazing angles
    specular_tint_sphere.glb  white dielectric, KHR_materials_specular colour (1, 0.3, 0.3): a red-tinted dielectric reflection
    unlit_panel.glb        upright quad, KHR_materials_unlit, orange (0.9, 0.4, 0.1): its colour regardless of lighting
    sheen_sphere.glb       red_dielectric with KHR_materials_sheen colour 0.9, roughness 0.5 (the slab fuzz layer, P5b.1)
    glint_sphere.glb       gold metal, roughness 0.4, ORG_materials_glint density 2e7 per UV area, alpha* 0.02 (P5b.2): sparse
                           glints, about 40 candidate facets in a pixel's footprint 3 m away
    glint_dense_sphere.glb the same at density 2e12: the dense limit, which renders as metal_r40
    glint_coat_sphere.glb  glint_sphere under KHR_materials_clearcoat 1, roughness 0.05: glints beneath a coat
    clay_sphere.glb        orange-tan dielectric (0.8, 0.5, 0.3), roughness 0.5: the base of the registered-kind spheres
    kind_clay_sphere.glb   clay_sphere with ORG_materials_kind EXTERNAL_DIFFUSE, sigma 1 (P5b.5): the example kind registered
                           from outside the materials module (the demo registers it at startup); a rough diffuse with no specular
    kind_tinted_sphere.glb the same, sigma 0.3 and tint (0.4, 1, 1); in a host that does not register it, both render as clay_sphere
    transmission_sphere.glb  white dielectric, KHR_materials_transmission 1 + KHR_materials_volume: opaque (P5.2 records it
                           for Phase 6), never alpha
    glass_{red,green}.glb  upright BLEND sheets, alpha 0.4, double-sided (AVBOIT chromatic path)
    masked_card.glb        upright double-sided MASK quad, checker alpha texture, cutoff 0.5 (alpha test everywhere)
    masked_card_uv1.glb    masked_card with its base colour (and so its coverage) on TEXCOORD_1, which holds the card's UVs
                           turned a quarter, halved and offset (4 x 4 checker cells, not 8 x 8): the coverage UV set (OP6.1)
    masked_card_uv1_twin.glb  the same card with those UVs as its only set, TEXCOORD_0: what masked_card_uv1 must look like
    streams_card.glb       masked_card with a vertex colour ramp (COLOR_0 black at the bottom, white at the top) and vertex
                           normals bent apart (object x -0.6 on the left edge, +0.6 on the right; z toward the front): what a
                           coverage reading vertex colour and the interpolated normal (vertex_stream_coverage.mtlx) cuts
    keys_card.glb          upright opaque one-sided quad facing -Z (its back toward the coverage camera), checker texture:
                           a program's raster keys (OP6.5) show it
    keys_card_twin.glb     the same card masked (cutoff 0.5) and two-sided: what keys_card must look like under one program
    mask_sphere.glb        clay_sphere with a one-component attribute "_example.mask" (0 at the bottom to 1 at the top): the
                           example providers' geometry stream example.mask (OP8.3)
    mask_sphere_twin.glb   the same sphere without it: a program reading the stream takes its default there
    texture_helpers/helper_card_0..7.glb  upright double-sided MASK quads with a white vertex colour whose alpha is the card's u, a
                           material name each: the cards of TextureHelpers.cs
    floor.glb              20 m grey dielectric plane, roughness 0.7
    furnace.hdr            uniform environment of radiance 1 (white furnace)
    black.hdr              uniform environment of radiance 0 (sun-only lighting)
    disc.hdr               black except a 2-degree disc of radiance 2000 at 45 degrees (a sun inside the map)
    coat_sphere.usda       USD OpenPBR red base under a clear coat (coat_* inputs)
    fuzz_sphere.usda       USD OpenPBR red base with fuzz (fuzz_* inputs)
    coat_textured_sphere.usda  coat weight from coat_checker.png (the texture payload path)
    coat_tinted_sphere.usda    rough amber coat (roughness 0.4, color (0.9, 0.6, 0.3)): coat roughness and tint in deferred
    preview_coat_sphere.usda  UsdPreviewSurface red under clearcoat 1, clearcoatRoughness 0.05 (P5.3)
    preview_specular_sphere.usda  UsdPreviewSurface specular workflow: near-black diffuse, specularColor (1, 0.7, 0.3)
    preview_ior_one_sphere.usda   UsdPreviewSurface grey, ior 1: no reflection
    preview_transform_panel.usda  upright quad, coat_checker.png through UsdTransform2d (45 degrees, scale 2, translation (0.1, 0))
    stress_panel.usda      4 x 2.5 m upright quad, coat (textured weight) and fuzz: the fullscreen stress material
    displaced_panel.usda   upright 1 m UsdPreviewSurface quad displaced by bumps_height.png (scale 0.25), grey (OP6.4)
    displaced_checker_panel.usda  the same displacement under a coat_checker.png diffuse: an equal displacement slice
    displaced_network_panel.usda  displaced_panel.usda with the scale on the height's UsdUVTexture, where UsdPreviewSurface has it: the
                           material is a network, not a description, and displaces alike (MaterialBaselines.cs)
    bumps_height.png       greyscale egg-crate height field in [0.1, 0.9]

glTF extensions through the library (Materials_Overhaul_Plan.md OP9.5c; GltfExtensions.cs): gltf_extensions/<row>.glb, one
file per extension, each a row of four spheres (x = -1.8, -0.6, 0.6, 1.8; materials <row>_0 to <row>_3) sweeping one
parameter over the base material (BASE_ROW: (0.6, 0.45, 0.3), roughness 0.35). The first sphere is the extension at weight 0
(the base's own value for the neutral rows) where the extension has a weight:
    base.glb                 the base material, four times
    clearcoat.glb            KHR_materials_clearcoat factor 0, 1/3, 2/3, 1 (roughness 0.1)
    sheen.glb                KHR_materials_sheen colour 0, 1/3, 2/3, 1 (grey), roughness 0.5
    specular.glb             KHR_materials_specular factor 1, 2/3, 1/3, 0
    ior.glb                  KHR_materials_ior 1.5, 1.8, 2.1, 2.4
    emissive_strength.glb    emissive (1, 0.5, 0.2) x KHR_materials_emissive_strength 0, 0.5, 1, 2
    unlit.glb                KHR_materials_unlit, the base colour x 0.25, 0.5, 0.75, 1 (no weight)
    transmission.glb         KHR_materials_transmission 0, 1/3, 2/3, 1: recorded, rendered opaque, so the base at every value
    volume.glb               transmission 1 with KHR_materials_volume attenuation distance 4, 1, 0.5, 0.25 (also the base)
    texture_transform.glb    a grey checker base colour texture through KHR_texture_transform: identity, scale 2, rotation 0.5,
                             offset (0.25, 0) (no weight)
    iridescence.glb          KHR_materials_iridescence factor 0, 1/3, 2/3, 1 (400 nm, IOR 1.3)
    anisotropy.glb           KHR_materials_anisotropy strength 0, 1/3, 2/3, 1, rotation 0
    haze.glb                 (OP10.3) the base material four times (haze_0 to _3); haze.mtlx binds each to M_haze_k, orgm_haze
                             over the base row's slab at specular_haze 0, 1/3, 2/3, 1 and specular_haze_spread 0.6 (no glTF
                             extension carries haze: the haze-mtlx step is its row)
    procedurals.glb          KHR_texture_procedurals: the extension's checkerboard on the base colour at tiling 2, 4, 8, 16
                             (a 2 x 2 grey fallback texture); procedurals.mtlx is the same four graphs as MaterialX documents
                             (M_procedurals_0 to _3, gltf_pbr), bound to the spheres by name for the twin check
    procedural_images.glb    KHR_texture_procedurals with images (CS3): the file's grey checker through place2d at three sets of
                             values (one program) and through tiledimage. No twin: material.program binds procedural
                             textures, not files (MaterialsMtlxLoadTests ProceduralImageTwin compares the two builds)
    dispersion.glb           KHR_materials_dispersion 0, 1/3, 2/3, 1 (refused, Q3 (a): the base at every value)
    diffuse_transmission.glb KHR_materials_diffuse_transmission 0, 1/3, 2/3, 1 on open double-sided upright cards of 0.9 m, not
                             spheres: a closed sphere's walls let through light from inside it, which raster does not have

USD materials through the library (OP9.6b; UsdMaterials.cs): usd_materials/<row>.usda, each a row of four spheres at the same
places, materials /<row>/Looks/M0 to M3: base and same (grey UsdPreviewSurface), preview (UsdPreviewSurface with UsdUVTexture and
UsdPrimvarReader), openpbr (ND_open_pbr_surface constants), network (MaterialX nodes in the mtlx context: a texcoord checker and a
coat weighted by the float primvar "mask"), network-mtlx (the same through sourceAsset into usd_materials.mtlx). See
usd_material_rows.

Skyrim library fixtures (OP11.4a; SkyrimLibrary.cs): skyrim_library/<row>.usda, each four spheres as BRNifly writes a converted
NIF's shapes (a UsdPreviewSurface material carrying brnifly:material and brnifly:textures, the mesh carrying brnifly:textures,
brnifly:shader and brnifly:alphaProperty), with synthetic textures under skyrim_library/textures/skyrim_library/ (no game
assets). BasicRenderer imports each shape as a Skyrim library source with its shader part. See skyrim_library_rows.
"""

import json
import sys
import math
import struct
import zlib
from pathlib import Path

GLB_MAGIC, CHUNK_JSON, CHUNK_BIN = 0x46546C67, 0x4E4F534A, 0x004E4942
FLOAT, UINT32 = 5126, 5125
ARRAY_BUFFER, ELEMENT_ARRAY_BUFFER = 34962, 34963
ROUGHNESS_SWEEP = (5, 20, 40, 60, 80, 100)


def sphere(radius=0.5, segments=64, rings=32):
    positions, normals, uvs, indices = [], [], [], []
    for ring in range(rings + 1):
        theta = math.pi * ring / rings
        for segment in range(segments + 1):
            phi = 2.0 * math.pi * segment / segments
            n = [math.sin(theta) * math.cos(phi), math.cos(theta), math.sin(theta) * math.sin(phi)]
            positions.append([radius * c for c in n])
            normals.append(n)
            uvs.append([segment / segments, ring / rings])
    stride = segments + 1
    for ring in range(rings):
        for segment in range(segments):
            a, b = ring * stride + segment, (ring + 1) * stride + segment
            indices += [a, a + 1, b, a + 1, b + 1, b]
    return positions, normals, uvs, indices


def quad(width, height, upright=True):
    """A quad centred on the origin: upright faces +Z with its bottom edge at y = 0; otherwise flat, facing +Y."""
    w, h = width / 2.0, height / 2.0
    if upright:
        positions = [[-w, 0.0, 0.0], [w, 0.0, 0.0], [w, height, 0.0], [-w, height, 0.0]]
        normal = [0.0, 0.0, 1.0]
    else:
        positions = [[-w, 0.0, h], [w, 0.0, h], [w, 0.0, -h], [-w, 0.0, -h]]
        normal = [0.0, 1.0, 0.0]
    uvs = [[0.0, 1.0], [1.0, 1.0], [1.0, 0.0], [0.0, 0.0]]
    return positions, [normal] * 4, uvs, [0, 1, 2, 0, 2, 3]


def open_cylinder(radius, height, segments=64):
    """An open tube about the Y axis from y = 0 to height, normals outward (a lampshade: double-sided, no caps)."""
    positions, normals, uvs, indices = [], [], [], []
    for segment in range(segments + 1):
        phi = 2.0 * math.pi * segment / segments
        n = [math.cos(phi), 0.0, math.sin(phi)]
        for y in (0.0, height):
            positions.append([radius * n[0], y, radius * n[2]])
            normals.append(n)
            uvs.append([segment / segments, 1.0 - y / height])
    for segment in range(segments):
        a = 2 * segment
        indices += [a, a + 1, a + 2, a + 1, a + 3, a + 2]
    return positions, normals, uvs, indices


def translucency_fixtures(here):
    """OP10.5's thin-walled diffuse transmission (Translucency.cs): translucency/<object>.glb and <object>_opaque.glb, the same
    object without KHR_materials_diffuse_transmission. leaf: an upright double-sided card, green, diffuseTransmissionFactor 0.6
    of colour (0.6, 0.9, 0.25); lampshade: an open double-sided
    tube, cream, 0.7 of colour (1, 0.8, 0.55); leaf_blend: the leaf with alphaMode BLEND at opacity 0.5 (its opaque twin is
    blended too, without the transmission)."""
    out = here / "translucency"
    out.mkdir(exist_ok=True)
    written = []
    dt = "KHR_materials_diffuse_transmission"
    objects = {
        "leaf": (quad(0.9, 0.9), pbr((0.25, 0.5, 0.1), 0.5, 0.0), None, (0.6, (0.6, 0.9, 0.25))),
        "lampshade": (open_cylinder(0.35, 0.55), pbr((0.9, 0.85, 0.75), 0.8, 0.0), None, (0.7, (1.0, 0.8, 0.55))),
        "leaf_blend": (quad(0.9, 0.9), pbr((0.25, 0.5, 0.1), 0.5, 0.0, alpha=0.5), "BLEND", (0.6, (0.6, 0.9, 0.25))),
    }
    for name, (mesh, material, alpha, (factor, colour)) in objects.items():
        for opaque in (True, False):
            m = json.loads(json.dumps(material))
            m["doubleSided"] = True
            if alpha:
                m["alphaMode"] = alpha
            used = ()
            if not opaque:
                m["extensions"] = {dt: {"diffuseTransmissionFactor": factor, "diffuseTransmissionColorFactor": list(colour)}}
                used = (dt,)
            file = f"{name}_opaque.glb" if opaque else f"{name}.glb"
            write_glb(out / file, Path(file).stem, mesh, m, extensions_used=used)
            written.append(f"translucency/{file}")
    return written


def thin_medium_fixtures(here):
    """D139's thin scattering medium (ThinMedium.cs): thin_medium/<object>.glb, spheres whose materials ThinMedium.cs binds to
    thin_medium/thin_medium.mtlx's programs by material name (the glTF material is a placeholder: a THIN_MEDIUM film over a base
    is a Layer, which glTF cannot write). tinted and milky: a film over a base; tinted_base and milky_base: the base alone;
    tinted_alone and milky_alone: upright double-sided quads for the film with nothing under it, seen lit from behind; blended, as a
    film alone is drawn (a bound program keeps the placeholder's phase)."""
    out = here / "thin_medium"
    out.mkdir(exist_ok=True)
    written = []
    for name in ("tinted", "tinted_base", "milky", "milky_base"):
        file = f"thin_medium_{name}.glb"
        write_glb(out / file, Path(file).stem, sphere(0.4), pbr((0.5, 0.5, 0.5), 0.5, 0.0))
        written.append(f"thin_medium/{file}")
    for name in ("tinted_alone", "milky_alone"):
        file = f"thin_medium_{name}.glb"
        material = pbr((0.5, 0.5, 0.5), 0.5, 0.0)
        material["doubleSided"] = True
        material["alphaMode"] = "BLEND"
        write_glb(out / file, Path(file).stem, quad(0.8, 0.8), material)
        written.append(f"thin_medium/{file}")
    return written


def transmission_fixtures(here):
    """OP10.9's specular transmission (Transmission.cs): transmission/<object>.glb with KHR_materials_transmission (and
    KHR_materials_volume, KHR_materials_dispersion), and <object>_opaque.glb, the same object without them. Closed, single-sided
    meshes for the thick ones (the path tracer enters and leaves them).
      glass       sphere r 0.3, clear, roughness 0, IOR 1.5, thick (thicknessFactor 0.6, no attenuation)
      frosted     sphere r 0.3, roughness 0.4, IOR 1.5, thick: the rough dielectric and its compensation (the furnace)
      absorber    box 0.5 x 0.4 x 0.4, roughness 0.05, thick, attenuation colour (0.9, 0.45, 0.2) at 0.25 m (Beer-Lambert)
      water_glass a glass box 0.5 x 0.5 x 0.5 (IOR 1.5) around a water box 0.4 x 0.4 x 0.4 (IOR 1.33, attenuation (0.7, 0.9, 0.97)
                  at 0.3 m), nested; the water's inner walls lie 5 cm inside the glass's
      pane        upright double-sided quad 0.8 x 0.8, thin-walled, roughness 0.1, base (0.8, 0.95, 1.0): straight through
      prism       sphere r 0.3, roughness 0, IOR 1.6, thick, KHR_materials_dispersion 1.0 (V_d 20): colour fringes in the path tracer
      card        the pane's material on the coverage card's quad (1.2 x 1.2), for the gate's cost case optical-transmission-gltf
                  (D163: the forward shade's refraction on a card that fills the view; card_opaque.glb is its baseline);
                  Transmission.cs does not place it
    and backdrop.glb, an upright checker card behind them."""
    out = here / "transmission"
    out.mkdir(exist_ok=True)
    written = []
    tr, vol, disp = "KHR_materials_transmission", "KHR_materials_volume", "KHR_materials_dispersion"

    def glass_material(base, roughness, ior, thickness, attenuation=None, dispersion=0.0, factor=1.0):
        m = pbr(base, roughness, 0.0)
        ext = {tr: {"transmissionFactor": factor}, "KHR_materials_ior": {"ior": ior}}
        used = [tr, "KHR_materials_ior"]
        if thickness > 0.0:
            v = {"thicknessFactor": thickness}
            if attenuation:
                v["attenuationColor"] = list(attenuation[0])
                v["attenuationDistance"] = attenuation[1]
            ext[vol] = v
            used.append(vol)
        if dispersion > 0.0:
            ext[disp] = {"dispersion": dispersion}
            used.append(disp)
        m["extensions"] = ext
        return m, tuple(used)

    def shifted(mesh, dy):
        positions, normals, uvs, indices = mesh
        return [[p[0], p[1] + dy, p[2]] for p in positions], normals, uvs, indices

    def merged(a, b):
        base = len(a[0])
        return a[0] + b[0], a[1] + b[1], a[2] + b[2], a[3] + [i + base for i in b[3]]

    objects = {
        "glass": (sphere(0.3), (1.0, 1.0, 1.0), 0.0, 1.5, 0.6, None, 0.0),
        "frosted": (sphere(0.3), (1.0, 1.0, 1.0), 0.4, 1.5, 0.6, None, 0.0),
        "absorber": (box(0.5, 0.4, 0.4), (1.0, 1.0, 1.0), 0.05, 1.5, 0.4, ((0.9, 0.45, 0.2), 0.25), 0.0),
        "pane": (quad(0.8, 0.8), (0.8, 0.95, 1.0), 0.1, 1.5, 0.0, None, 0.0),
        "prism": (sphere(0.3), (1.0, 1.0, 1.0), 0.0, 1.6, 0.6, None, 1.0),
        "card": (quad(1.2, 1.2), (0.8, 0.95, 1.0), 0.1, 1.5, 0.0, None, 0.0),
    }
    for name, (mesh, base, roughness, ior, thickness, attenuation, dispersion) in objects.items():
        for opaque in (True, False):
            if opaque:
                m, used = pbr(base, max(roughness, 0.05), 0.0), ()
            else:
                m, used = glass_material(base, roughness, ior, thickness, attenuation, dispersion)
            m["doubleSided"] = name in ("pane", "card")
            file = f"{name}_opaque.glb" if opaque else f"{name}.glb"
            write_glb(out / file, Path(file).stem, mesh, m, extensions_used=used)
            written.append(f"transmission/{file}")
    # Water in glass: two closed boxes, one file each (a node per material), placed together by the scenario.
    for name, mesh, args in (("water_glass_outer", box(0.5, 0.5, 0.5), ((1.0, 1.0, 1.0), 0.0, 1.5, 0.5, None)),
                             ("water_glass_inner", shifted(box(0.4, 0.4, 0.4), 0.05), ((1.0, 1.0, 1.0), 0.0, 1.33, 0.4, ((0.7, 0.9, 0.97), 0.3)))):
        m, used = glass_material(*args)
        m["doubleSided"] = False
        write_glb(out / f"{name}.glb", name, mesh, m, extensions_used=used)
        written.append(f"transmission/{name}.glb")
    m = pbr((0.8, 0.8, 0.8), 0.5, 0.0)
    write_glb(out / "water_glass_opaque.glb", "water_glass_opaque", box(0.5, 0.5, 0.5), m)
    written.append("transmission/water_glass_opaque.glb")
    # The backdrop the objects refract: an upright checker card 3.6 x 1.6, double-sided, rough.
    card = pbr((1.0, 1.0, 1.0), 0.8, 0.0)
    card["pbrMetallicRoughness"]["baseColorTexture"] = {"index": 0}
    card["doubleSided"] = True
    write_glb(out / "backdrop.glb", "backdrop", quad(3.6, 1.6), card, image=checker_png())
    written.append("transmission/backdrop.glb")
    return written


def box(width, height, depth):
    """A closed box, bottom face at y = 0, flat outward normals, counter-clockwise from outside."""
    w, h, d = width / 2.0, height / 2.0, depth / 2.0
    centre = [0.0, h, 0.0]
    faces = (([1, 0, 0], [0, 0, -1], [0, 1, 0], w, d, h), ([-1, 0, 0], [0, 0, 1], [0, 1, 0], w, d, h),
             ([0, 1, 0], [1, 0, 0], [0, 0, -1], h, w, d), ([0, -1, 0], [1, 0, 0], [0, 0, 1], h, w, d),
             ([0, 0, 1], [1, 0, 0], [0, 1, 0], d, w, h), ([0, 0, -1], [-1, 0, 0], [0, 1, 0], d, w, h))
    positions, normals, uvs, indices = [], [], [], []
    for n, u, v, out, su, sv in faces:
        base = len(positions)
        for a, b in ((-1, -1), (1, -1), (1, 1), (-1, 1)):
            positions.append([centre[k] + n[k] * out + u[k] * a * su + v[k] * b * sv for k in range(3)])
            normals.append(list(map(float, n)))
            uvs.append([(a + 1) / 2.0, (1 - b) / 2.0])
        indices += [base, base + 1, base + 2, base, base + 2, base + 3]
    return positions, normals, uvs, indices


def subsurface_fixtures(here):
    """OP10.6's volumetric subsurface (Subsurface.cs): subsurface/<object>.glb with ORG_materials_subsurface (weight 1), and
    <object>_fallback.glb, the same object with the local fallback as a plain material (base colour A, the subsurface's albedo).
    Closed, single-sided meshes (the path tracer's random walk runs inside them). slab: a thick box, 0.8 x 0.45 x 0.6 m, A (0.8,
    0.5, 0.3), mean free path (6, 3, 1.5) mm: thick against its mean free path, so the walk's energy is the fallback's (the
    stage's energy check); sphere: radius 0.3 m, A (0.9, 0.6, 0.4), mean free path (120, 60, 30) mm, g 0.3: light spreads through
    it (recorded, not judged against the fallback). sphere_skinned: the sphere bound to one joint at rest, which ray tracing leaves
    out of its scene. slab_blend: the slab and its fallback with alphaMode BLEND at opacity 0.5.
    mirror: a flat 6 x 6 m metal quad, roughness 0.05, for the objects' reflections."""
    out = here / "subsurface"
    out.mkdir(exist_ok=True)
    written = []
    ext = "ORG_materials_subsurface"
    objects = {
        "slab": (box(0.8, 0.45, 0.6), (0.8, 0.5, 0.3), (0.006, 0.003, 0.0015), 0.0, 0.5),
        "sphere": (sphere(0.3), (0.9, 0.6, 0.4), (0.12, 0.06, 0.03), 0.3, 0.4),
        "sphere_skinned": (sphere(0.3), (0.9, 0.6, 0.4), (0.12, 0.06, 0.03), 0.3, 0.4),
        "slab_blend": (box(0.8, 0.45, 0.6), (0.8, 0.5, 0.3), (0.006, 0.003, 0.0015), 0.0, 0.5),
    }
    write_glb(out / "mirror.glb", "mirror", quad(6.0, 6.0, upright=False), pbr((0.9, 0.9, 0.9), 0.05, 1.0))
    written.append("subsurface/mirror.glb")
    for name, (mesh, albedo, radius, g, roughness) in objects.items():
        blended = name.endswith("_blend")
        for fallback in (True, False):
            m = pbr(albedo if fallback else (0.5, 0.5, 0.5), roughness, 0.0, alpha=0.5 if blended else 1.0)
            if blended:
                m["alphaMode"] = "BLEND"
            used = ()
            if not fallback:
                m["extensions"] = {ext: {"weight": 1.0, "color": list(albedo), "radius": list(radius), "anisotropy": g}}
                used = (ext,)
            file = f"{name}_fallback.glb" if fallback else f"{name}.glb"
            write_glb(out / file, Path(file).stem, mesh, m, extensions_used=used, skinned=name.endswith("_skinned"))
            written.append(f"subsurface/{file}")
    return written


def texture_helper_fixtures(here):
    """TextureHelpers.cs: eight masked, two-sided cards whose vertex alpha is their u (vertex colour white), a material name each."""
    out = here / "texture_helpers"
    out.mkdir(exist_ok=True)
    mesh = quad(1.0, 1.0)
    written = []
    for index in range(8):
        material = pbr((1.0, 1.0, 1.0), 0.6, 0.0)
        material.update({"alphaMode": "MASK", "alphaCutoff": 0.5, "doubleSided": True})
        name = f"helper_card_{index}"
        write_glb(out / f"{name}.glb", name, mesh, material, colors=[[1.0, 1.0, 1.0, u] for u, _ in mesh[2]])
        written.append(f"texture_helpers/{name}.glb")
    return written


def checker_png(size=64, cells=8):
    """RGBA PNG: white, alpha 1 and 0 in a checker."""
    rows = []
    for y in range(size):
        row = bytearray([0])
        for x in range(size):
            on = ((x * cells // size) + (y * cells // size)) % 2 == 0
            row += bytes([235, 235, 235, 255 if on else 0])
        rows.append(bytes(row))

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)

    header = struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(b"".join(rows))) + chunk(b"IEND", b"")


def bumps_normal_png(size=128, cells=6, slope=0.9):
    """RGBA PNG: a tangent-space normal map (OpenGL, +Y up, as glTF stores them) of a sinusoidal egg-crate height field."""
    rows = []
    k = 2.0 * math.pi * cells / size
    for y in range(size):
        row = bytearray([0])
        for x in range(size):
            dx = slope * math.cos(k * x) * math.sin(k * y)
            dy = slope * math.sin(k * x) * math.cos(k * y)
            n = (-dx, dy, 1.0)
            length = math.sqrt(sum(c * c for c in n))
            row += bytes([int(round((c / length * 0.5 + 0.5) * 255)) for c in n]) + b"\xff"
        rows.append(bytes(row))

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)

    header = struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(b"".join(rows))) + chunk(b"IEND", b"")


def normal_bands_png(size=64, degrees=40.0, green_down=False):
    """RGBA PNG: a tangent-space normal map as glTF stores them, of four upright bands tilted to +x, -x, +y and -y. green_down: as
    DirectX and Skyrim store them."""
    t, z = math.sin(math.radians(degrees)), math.cos(math.radians(degrees))
    texel = [bytes([int(round((c * 0.5 + 0.5) * 255)) for c in n]) + b"\xff" for n in ((t, 0, z), (-t, 0, z), (0, -t if green_down else t, z), (0, t if green_down else -t, z))]
    data = (b"\0" + b"".join(texel[4 * x // size] for x in range(size))) * size

    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body) & 0xFFFFFFFF)

    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(data))
            + chunk(b"IEND", b""))


def tilted_bands(width=1.6, height=1.2, degrees=40.0):
    """normal_bands_png's four bands as geometry: flat upright quads whose vertex normals are tilted to +x, -x, +y and -y."""
    t, z = math.sin(math.radians(degrees)), math.cos(math.radians(degrees))
    positions, normals, uvs, indices = [], [], [], []
    for band, normal in enumerate(([t, 0.0, z], [-t, 0.0, z], [0.0, t, z], [0.0, -t, z])):
        x0, x1 = (width * (band + side) / 4.0 - width / 2.0 for side in (0, 1))
        first = len(positions)
        positions += [[x0, 0.0, 0.0], [x1, 0.0, 0.0], [x1, height, 0.0], [x0, height, 0.0]]
        normals += [normal] * 4
        uvs += [[0.0, 1.0], [1.0, 1.0], [1.0, 0.0], [0.0, 0.0]]
        indices += [first + i for i in (0, 1, 2, 0, 2, 3)]
    return positions, normals, uvs, indices


def write_glb(path, name, mesh, material, image=None, extensions_used=(), uvs1=None, scalars=None, colors=None, skinned=False):
    positions, normals, uvs, indices = mesh
    blob = bytearray()
    views, accessors = [], []

    def add_view(data, target=None):
        while len(blob) % 4:
            blob.append(0)
        view = {"buffer": 0, "byteOffset": len(blob), "byteLength": len(data)}
        if target is not None:
            view["target"] = target
        views.append(view)
        blob.extend(data)
        return len(views) - 1

    def add(values, fmt, kind, target, count):
        view = add_view(struct.pack("<" + fmt * len(values), *values), target)
        accessors.append({"bufferView": view, "componentType": {"f": FLOAT, "I": UINT32}[fmt], "count": count, "type": kind})
        return accessors[-1]

    position = add([c for p in positions for c in p], "f", "VEC3", ARRAY_BUFFER, len(positions))
    position["min"] = [min(p[i] for p in positions) for i in range(3)]
    position["max"] = [max(p[i] for p in positions) for i in range(3)]
    add([c for n in normals for c in n], "f", "VEC3", ARRAY_BUFFER, len(normals))
    add([c for t in uvs for c in t], "f", "VEC2", ARRAY_BUFFER, len(uvs))
    add(indices, "I", "SCALAR", ELEMENT_ARRAY_BUFFER, len(indices))
    attributes = {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2}
    if uvs1 is not None:
        add([c for t in uvs1 for c in t], "f", "VEC2", ARRAY_BUFFER, len(uvs1))
        attributes["TEXCOORD_1"] = 4
    if colors is not None:
        add([c for t in colors for c in t], "f", f"VEC{len(colors[0])}", ARRAY_BUFFER, len(colors))
        attributes["COLOR_0"] = len(accessors) - 1
    # Named one-component attributes ("_example.mask": a geometry stream, OP8.3), after every other accessor.
    for attribute, values in (scalars or {}).items():
        add(list(values), "f", "SCALAR", ARRAY_BUFFER, len(values))
        attributes[attribute] = len(accessors) - 1

    skin = None
    if skinned:  # one joint that never moves: a skinned mesh in its rest pose
        view = add_view(struct.pack("<4H", 0, 0, 0, 0) * len(positions), ARRAY_BUFFER)
        accessors.append({"bufferView": view, "componentType": 5123, "count": len(positions), "type": "VEC4"})
        attributes["JOINTS_0"] = len(accessors) - 1
        add([1.0, 0.0, 0.0, 0.0] * len(positions), "f", "VEC4", ARRAY_BUFFER, len(positions))
        attributes["WEIGHTS_0"] = len(accessors) - 1
        add([1.0 if i % 5 == 0 else 0.0 for i in range(16)], "f", "MAT4", None, 1)
        skin = {"joints": [1], "skeleton": 1, "inverseBindMatrices": len(accessors) - 1}

    gltf = {
        "asset": {"version": "2.0", "generator": "BasicRenderer Scripting/Scenarios/Materials/make_fixtures.py"},
        "scene": 0,
        "scenes": [{"nodes": [0]}],
        "nodes": [{"name": name, "mesh": 0}],
        "meshes": [{"name": name, "primitives": [{"attributes": attributes, "indices": 3,
                                                  "material": 0, "mode": 4}]}],
        "materials": [{"name": name, **material}],
        "accessors": accessors,
        "bufferViews": views,
        "buffers": [],
    }
    if skin is not None:
        gltf["skins"] = [skin]
        gltf["nodes"][0]["skin"] = 0
        gltf["nodes"].append({"name": "joint"})
        gltf["scenes"][0]["nodes"] = [0, 1]
    if image is not None:
        gltf["images"] = [{"bufferView": add_view(image), "mimeType": "image/png"}]
        gltf["samplers"] = [{"magFilter": 9729, "minFilter": 9987, "wrapS": 10497, "wrapT": 10497}]
        gltf["textures"] = [{"sampler": 0, "source": 0}]
    if extensions_used:
        gltf["extensionsUsed"] = list(extensions_used)
    while len(blob) % 4:
        blob.append(0)
    gltf["buffers"] = [{"byteLength": len(blob)}]
    text = json.dumps(gltf, separators=(",", ":")).encode("utf-8")
    text += b" " * (-len(text) % 4)
    with open(path, "wb") as file:
        file.write(struct.pack("<III", GLB_MAGIC, 2, 12 + 8 + len(text) + 8 + len(blob)))
        file.write(struct.pack("<II", len(text), CHUNK_JSON) + text)
        file.write(struct.pack("<II", len(blob), CHUNK_BIN) + bytes(blob))


def write_row_glb(path, mesh, materials, spacing=1.2, image=None, extensions_used=(), extensions=None):
    """One mesh's geometry under len(materials) nodes in a row along x (centred, `spacing` apart), node and material k named by
    the material's own name: a parameter sweep in one file (OP9.5c)."""
    positions, normals, uvs, indices = mesh
    blob = bytearray()
    views, accessors = [], []

    def add_view(data, target=None):
        while len(blob) % 4:
            blob.append(0)
        view = {"buffer": 0, "byteOffset": len(blob), "byteLength": len(data)}
        if target is not None:
            view["target"] = target
        views.append(view)
        blob.extend(data)
        return len(views) - 1

    def add(values, fmt, kind, target, count):
        view = add_view(struct.pack("<" + fmt * len(values), *values), target)
        accessors.append({"bufferView": view, "componentType": {"f": FLOAT, "I": UINT32}[fmt], "count": count, "type": kind})
        return accessors[-1]

    position = add([c for p in positions for c in p], "f", "VEC3", ARRAY_BUFFER, len(positions))
    position["min"] = [min(p[i] for p in positions) for i in range(3)]
    position["max"] = [max(p[i] for p in positions) for i in range(3)]
    add([c for n in normals for c in n], "f", "VEC3", ARRAY_BUFFER, len(normals))
    add([c for t in uvs for c in t], "f", "VEC2", ARRAY_BUFFER, len(uvs))
    add(indices, "I", "SCALAR", ELEMENT_ARRAY_BUFFER, len(indices))
    attributes = {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2}
    count = len(materials)
    gltf = {
        "asset": {"version": "2.0", "generator": "BasicRenderer Scripting/Scenarios/Materials/make_fixtures.py"},
        "scene": 0,
        "scenes": [{"nodes": list(range(count))}],
        "nodes": [{"name": m["name"], "mesh": k, "translation": [(k - (count - 1) / 2.0) * spacing, 0.0, 0.0]}
                  for k, m in enumerate(materials)],
        "meshes": [{"name": m["name"], "primitives": [{"attributes": attributes, "indices": 3, "material": k, "mode": 4}]}
                   for k, m in enumerate(materials)],
        "materials": materials,
        "accessors": accessors,
        "bufferViews": views,
        "buffers": [],
    }
    if image is not None:
        gltf["images"] = [{"bufferView": add_view(image), "mimeType": "image/png"}]
        gltf["samplers"] = [{"magFilter": 9729, "minFilter": 9987, "wrapS": 10497, "wrapT": 10497}]
        gltf["textures"] = [{"sampler": 0, "source": 0}]
    if extensions_used:
        gltf["extensionsUsed"] = list(extensions_used)
    if extensions:
        gltf["extensions"] = extensions
    while len(blob) % 4:
        blob.append(0)
    gltf["buffers"] = [{"byteLength": len(blob)}]
    text = json.dumps(gltf, separators=(",", ":")).encode("utf-8")
    text += b" " * (-len(text) % 4)
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "wb") as file:
        file.write(struct.pack("<III", GLB_MAGIC, 2, 12 + 8 + len(text) + 8 + len(blob)))
        file.write(struct.pack("<II", len(text), CHUNK_JSON) + text)
        file.write(struct.pack("<II", len(blob), CHUNK_BIN) + bytes(blob))


# The base of every glTF extension row (OP9.5c), and the checkerboard of KHR_texture_procedurals' specification at a tiling.
BASE_ROW = ((0.6, 0.45, 0.3), 0.35)
CHECKER_COLORS = ((1.0, 0.094118, 0.031373), (0.035294, 0.090196, 0.878431))


def checker_procedural(tiling):
    """The extension's example graph (its README's "Checkerboard Example"): nodes by node and type, inputs as objects keyed by
    name, connections by node index, values as arrays."""
    def value(kind, v):
        return {"nodetype": "input", "type": kind, "value": list(v)}

    def link(kind, node):
        return {"nodetype": "input", "type": kind, "node": node}

    def bound(kind, name):
        return {"nodetype": "input", "type": kind, "input": name}

    def node(name, nodetype, kind, inputs):
        return {"name": name, "nodetype": nodetype, "type": kind, "inputs": inputs,
                "outputs": {"out": {"nodetype": "output", "type": kind}}}

    return {
        "name": f"NG_checker_{tiling}",
        "nodetype": "nodegraph",
        "type": "color3",
        "inputs": {"uvtiling": value("vector2", (tiling, tiling)), "color1": value("color3", CHECKER_COLORS[0]),
                   "color2": value("color3", CHECKER_COLORS[1])},
        "outputs": {"out": {"nodetype": "output", "type": "color3", "node": 0}},
        "nodes": [
            node("N_mix", "mix", "color3", {"fg": bound("color3", "color1"), "bg": bound("color3", "color2"), "mix": link("float", 5)}),
            node("N_dot", "dotproduct", "float", {"in1": link("vector2", 4), "in2": value("vector2", (1.0, 1.0))}),
            node("N_mult", "multiply", "vector2", {"in1": link("vector2", 6), "in2": bound("vector2", "uvtiling")}),
            node("N_sub", "subtract", "vector2", {"in1": link("vector2", 2), "in2": value("vector2", (0.0, 0.0))}),
            node("N_floor", "floor", "vector2", {"in": link("vector2", 3)}),
            node("N_mod", "modulo", "float", {"in1": link("float", 1), "in2": value("float", (2.0,))}),
            node("Texcoord", "texcoord", "vector2", {"index": value("integer", (0,))}),
        ],
    }


HAZE_SPREAD = 0.6


def haze_mtlx():
    """haze.mtlx (OP10.3): M_haze_k, orgmlib's orgm_haze over the base row's slab (its diffuse, F0 0.04, roughness) at
    specular_haze k / 3 and specular_haze_spread HAZE_SPREAD, as orgm_material documents GltfExtensions.cs binds to haze.glb's spheres."""
    color = ", ".join(f"{c:g}" for c in BASE_ROW[0])
    out = ['<?xml version="1.0"?>', '<materialx version="1.39">',
           "  <!-- Generated by make_fixtures.py (OP10.3): a hazy specular sweep (orgm_haze) over the base row's material; GltfExtensions.cs",
           "       binds haze.glb's spheres to these for its haze-mtlx step. -->"]
    for k in range(4):
        out += [f'  <orgm_haze name="S_haze_{k}" type="orgmsurface">',
                f'    <input name="diffuse_albedo" type="color3" value="{color}" />',
                '    <input name="f0" type="color3" value="0.04, 0.04, 0.04" />',
                f'    <input name="roughness" type="float" value="{BASE_ROW[1]:g}" />',
                f'    <input name="specular_haze" type="float" value="{k / 3.0:.6g}" />',
                f'    <input name="specular_haze_spread" type="float" value="{HAZE_SPREAD:g}" />',
                '  </orgm_haze>',
                f'  <orgm_material name="M_haze_{k}" type="material">',
                f'    <input name="surface" type="orgmsurface" nodename="S_haze_{k}" />',
                '  </orgm_material>']
    out.append("</materialx>")
    return "\n".join(out) + "\n"


def checker_mtlx(names_tilings):
    """procedurals.mtlx: each checker graph as a MaterialX node graph on gltf_pbr's base_color, the base row's roughness."""
    c1, c2 = (", ".join(f"{x:g}" for x in c) for c in CHECKER_COLORS)
    out = ['<?xml version="1.0"?>', '<materialx version="1.39">',
           "  <!-- Generated by make_fixtures.py (OP9.5c): procedurals.glb's KHR_texture_procedurals graphs as MaterialX, so",
           "       GltfExtensions.cs can bind each sphere's material to its twin (the same graph through the MaterialX loader). -->"]
    for name, tiling in names_tilings:
        out += [f'  <nodegraph name="NG_{name}">',
                f'    <input name="uvtiling" type="vector2" value="{tiling:g}, {tiling:g}" />',
                f'    <input name="color1" type="color3" value="{c1}" />',
                f'    <input name="color2" type="color3" value="{c2}" />',
                '    <texcoord name="Texcoord" type="vector2"><input name="index" type="integer" value="0" /></texcoord>',
                '    <multiply name="N_mult" type="vector2"><input name="in1" type="vector2" nodename="Texcoord" />'
                '<input name="in2" type="vector2" interfacename="uvtiling" /></multiply>',
                '    <subtract name="N_sub" type="vector2"><input name="in1" type="vector2" nodename="N_mult" />'
                '<input name="in2" type="vector2" value="0, 0" /></subtract>',
                '    <floor name="N_floor" type="vector2"><input name="in" type="vector2" nodename="N_sub" /></floor>',
                '    <dotproduct name="N_dot" type="float"><input name="in1" type="vector2" nodename="N_floor" />'
                '<input name="in2" type="vector2" value="1, 1" /></dotproduct>',
                '    <modulo name="N_mod" type="float"><input name="in1" type="float" nodename="N_dot" />'
                '<input name="in2" type="float" value="2" /></modulo>',
                '    <mix name="N_mix" type="color3"><input name="fg" type="color3" interfacename="color1" />'
                '<input name="bg" type="color3" interfacename="color2" /><input name="mix" type="float" nodename="N_mod" /></mix>',
                '    <output name="out" type="color3" nodename="N_mix" />',
                '  </nodegraph>',
                f'  <gltf_pbr name="S_{name}" type="surfaceshader">',
                f'    <input name="base_color" type="color3" nodegraph="NG_{name}" output="out" />',
                '    <input name="metallic" type="float" value="0" />',
                f'    <input name="roughness" type="float" value="{BASE_ROW[1]:g}" />',
                '  </gltf_pbr>',
                f'  <surfacematerial name="M_{name}" type="material">',
                f'    <input name="surfaceshader" type="surfaceshader" nodename="S_{name}" />',
                '  </surfacematerial>']
    out.append("</materialx>")
    return "\n".join(out) + "\n"


# The procedural_images row (CS3): the sphere's place2d scale, its rotation in degrees and the tint over the image. Spheres 0
# to 2 are one graph (texcoord -> place2d -> image -> multiply) at three sets of values: one program. Sphere 3 is the graph's
# tiledimage form, a node that samples its image itself.
PLACED_IMAGES = (((1.0, 1.0), 0.0, (1.0, 1.0, 1.0)), ((0.5, 0.25), 0.0, (1.0, 0.6, 0.4)), ((0.5, 0.5), 30.0, (0.5, 0.8, 1.0)),
                 ((2.0, 4.0), None, (0.8, 1.0, 0.6)))
PLACED_IMAGE_FILE = "procedural_checker.png"  # the name the graphs give the file (the .glb's texture 0)


def placed_image_nodes(scale, rotate, tint):
    """The graph as (name, node, type, [(input, type, value, ("node", name), or ("file", path))]), its result first."""
    image = ("N_image", "image", "color3", [("file", "filename", ("file", PLACED_IMAGE_FILE)), ("texcoord", "vector2", ("node", "N_place"))])
    nodes = [("N_tint", "multiply", "color3", [("in1", "color3", ("node", "N_image")), ("in2", "color3", tint)])]
    if rotate is None:
        return nodes + [("N_image", "tiledimage", "color3", [("file", "filename", ("file", PLACED_IMAGE_FILE)), ("texcoord", "vector2", ("node", "N_uv")),
                                                             ("uvtiling", "vector2", scale)]),
                        ("N_uv", "texcoord", "vector2", [("index", "integer", 0)])]
    return nodes + [image, ("N_place", "place2d", "vector2", [("texcoord", "vector2", ("node", "N_uv")), ("scale", "vector2", scale),
                                                             ("rotate", "float", rotate), ("offset", "vector2", (0.125, 0.0))]),
                    ("N_uv", "texcoord", "vector2", [("index", "integer", 0)])]


def placed_image_procedural(k):
    nodes = placed_image_nodes(*PLACED_IMAGES[k])
    index = {name: i for i, (name, _, _, _) in enumerate(nodes)}

    def port(kind, value):
        out = {"nodetype": "input", "type": kind}
        if isinstance(value, tuple) and value and value[0] == "node":
            out["node"] = index[value[1]]
        elif isinstance(value, tuple) and value and value[0] == "file":
            out.update({"texture": 0, "colorspace": "srgb_texture"})
        else:
            out["value"] = list(value) if isinstance(value, tuple) else [value]
        return out

    return {"name": f"NG_procedural_images_{k}", "nodetype": "nodegraph", "type": "color3",
            "outputs": {"out": {"nodetype": "output", "type": "color3", "node": 0}},
            "nodes": [{"name": name, "nodetype": node, "type": kind, "inputs": {n: port(t, v) for n, t, v in inputs},
                       "outputs": {"out": {"nodetype": "output", "type": kind}}} for name, node, kind, inputs in nodes]}


def mtlx_nodes(nodes, indent="    "):
    """Nodes of the (name, node, type, inputs) form as MaterialX elements."""
    def text(kind, value):
        if kind in ("string", "integer"):
            return str(value)
        return ", ".join(f"{v:g}" for v in value) if isinstance(value, tuple) else f"{value:g}"

    out = []
    for name, node, kind, inputs in nodes:
        out.append(f'{indent}<{node} name="{name}" type="{kind}">')
        for input_name, input_kind, value in inputs:
            if isinstance(value, tuple) and value and value[0] == "node":
                out.append(f'{indent}  <input name="{input_name}" type="{input_kind}" nodename="{value[1]}" />')
            elif isinstance(value, tuple) and value and value[0] == "file":
                out.append(f'{indent}  <input name="{input_name}" type="{input_kind}" value="{value[1]}" colorspace="srgb_texture" />')
            else:
                out.append(f'{indent}  <input name="{input_name}" type="{input_kind}" value="{text(input_kind, value)}" />')
        out.append(f'{indent}</{node}>')
    return out


def extension_rows():
    """The OP9.5c rows: name -> (materials, extensions used, image, root extensions)."""
    def base(name):
        m = pbr(*BASE_ROW[:1], BASE_ROW[1], 0.0)
        m["name"] = name
        return m

    def sweep(row, values, extension, make):
        materials = []
        for k, v in enumerate(values):
            m = base(f"{row}_{k}")
            make(m, v)
            materials.append(m)
        return materials, (extension,) if extension else (), None, None

    def ext(name, body):
        return lambda m, v: m.setdefault("extensions", {}).update({name: body(v)})

    thirds = (0.0, 1.0 / 3.0, 2.0 / 3.0, 1.0)
    rows = {
        "base": sweep("base", thirds, None, lambda m, v: None),
        "clearcoat": sweep("clearcoat", thirds, "KHR_materials_clearcoat",
                           ext("KHR_materials_clearcoat", lambda v: {"clearcoatFactor": v, "clearcoatRoughnessFactor": 0.1})),
        "sheen": sweep("sheen", thirds, "KHR_materials_sheen",
                       ext("KHR_materials_sheen", lambda v: {"sheenColorFactor": [v, v, v], "sheenRoughnessFactor": 0.5})),
        "specular": sweep("specular", (1.0, 2.0 / 3.0, 1.0 / 3.0, 0.0), "KHR_materials_specular",
                          ext("KHR_materials_specular", lambda v: {"specularFactor": v})),
        "ior": sweep("ior", (1.5, 1.8, 2.1, 2.4), "KHR_materials_ior", ext("KHR_materials_ior", lambda v: {"ior": v})),
        "transmission": sweep("transmission", thirds, "KHR_materials_transmission",
                              ext("KHR_materials_transmission", lambda v: {"transmissionFactor": v})),
        "iridescence": sweep("iridescence", thirds, "KHR_materials_iridescence",
                             ext("KHR_materials_iridescence", lambda v: {"iridescenceFactor": v, "iridescenceIor": 1.3,
                                                                         "iridescenceThicknessMaximum": 400.0})),
        "anisotropy": sweep("anisotropy", thirds, "KHR_materials_anisotropy",
                            ext("KHR_materials_anisotropy", lambda v: {"anisotropyStrength": v, "anisotropyRotation": 0.0})),
        "dispersion": sweep("dispersion", thirds, "KHR_materials_dispersion",
                            ext("KHR_materials_dispersion", lambda v: {"dispersion": v})),
        "diffuse_transmission": sweep("diffuse_transmission", thirds, "KHR_materials_diffuse_transmission",
                                      ext("KHR_materials_diffuse_transmission", lambda v: {"diffuseTransmissionFactor": v})),
    }

    def emissive(m, v):
        m["emissiveFactor"] = [1.0, 0.5, 0.2]
        m["extensions"] = {"KHR_materials_emissive_strength": {"emissiveStrength": v}}
    rows["emissive_strength"] = sweep("emissive_strength", (0.0, 0.5, 1.0, 2.0), "KHR_materials_emissive_strength", emissive)

    def unlit(m, v):
        m["pbrMetallicRoughness"]["baseColorFactor"] = [c * v for c in BASE_ROW[0]] + [1.0]
        m["extensions"] = {"KHR_materials_unlit": {}}
    rows["unlit"] = sweep("unlit", (0.25, 0.5, 0.75, 1.0), "KHR_materials_unlit", unlit)

    def volume(m, v):
        m["extensions"] = {"KHR_materials_transmission": {"transmissionFactor": 1.0},
                           "KHR_materials_volume": {"thicknessFactor": 1.0, "attenuationDistance": v, "attenuationColor": [0.6, 0.9, 0.7]}}
    materials, _, _, _ = sweep("volume", (4.0, 1.0, 0.5, 0.25), None, volume)
    rows["volume"] = (materials, ("KHR_materials_transmission", "KHR_materials_volume"), None, None)

    transforms = ({}, {"scale": [2.0, 2.0]}, {"rotation": 0.5}, {"offset": [0.25, 0.0]})

    def transformed(m, t):
        m["pbrMetallicRoughness"]["baseColorFactor"] = [1.0, 1.0, 1.0, 1.0]
        m["pbrMetallicRoughness"]["baseColorTexture"] = {"index": 0, "extensions": {"KHR_texture_transform": t}}
    materials, _, _, _ = sweep("texture_transform", transforms, None, transformed)
    rows["texture_transform"] = (materials, ("KHR_texture_transform",), grey_checker_png(), None)

    tilings = (2.0, 4.0, 8.0, 16.0)

    def procedural(m, k):
        m["pbrMetallicRoughness"]["baseColorFactor"] = [1.0, 1.0, 1.0, 1.0]
        m["pbrMetallicRoughness"]["baseColorTexture"] = {"index": 0, "extensions": {"KHR_texture_procedurals": {"index": k, "output": "out"}}}
    materials, _, _, _ = sweep("procedurals", range(len(tilings)), None, procedural)
    rows["procedurals"] = (materials, ("KHR_texture_procedurals",), grey_checker_png(size=2, cells=2),
                           {"KHR_texture_procedurals": {"procedurals": [checker_procedural(t) for t in tilings]}})
    materials, _, _, _ = sweep("procedural_images", range(len(PLACED_IMAGES)), None, procedural)
    rows["procedural_images"] = (materials, ("KHR_texture_procedurals",), grey_checker_png(),
                                 {"KHR_texture_procedurals": {"procedurals": [placed_image_procedural(k) for k in range(len(PLACED_IMAGES))]}})
    rows["haze"] = sweep("haze", thirds, None, lambda m, v: None)
    return rows, [(f"procedurals_{k}", t) for k, t in enumerate(tilings)]


def write_uniform_hdr(path, radiance, width=1024, height=512):
    """A Radiance RGBE file, flat scanlines, every texel the same grey. Not smaller: a 64x32 map crashed the renderer's
    environment BC7 job (copy list Close E_INVALIDARG, 2026-12-07)."""
    if radiance <= 0.0:
        texel = bytes([0, 0, 0, 0])
    else:
        mantissa, exponent = math.frexp(radiance)  # radiance = mantissa * 2^exponent, mantissa in [0.5, 1)
        value = int(mantissa * 256.0)
        texel = bytes([value, value, value, exponent + 128])
    header = f"#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y {height} +X {width}\n".encode("ascii")
    with open(path, "wb") as file:
        file.write(header + texel * (width * height))


def write_disc_hdr(path, radiance=2000.0, elevation_degrees=45.0, radius_degrees=2.0, width=1024, height=512):
    """Black except one disc of constant radiance: a sun inside the environment map, for checking how each path integrates
    a small bright feature (the sky's sun disc carries two thirds of its irradiance)."""
    mantissa, exponent = math.frexp(radiance)
    on = bytes([int(mantissa * 256.0)] * 3 + [exponent + 128])
    off = bytes([0, 0, 0, 0])
    el = math.radians(elevation_degrees)
    centre = (math.cos(el), math.sin(el), 0.0)
    cos_radius = math.cos(math.radians(radius_degrees))
    rows = []
    for y in range(height):
        theta = math.pi * (y + 0.5) / height  # 0 at the top row: +Y
        row = bytearray()
        for x in range(width):
            phi = 2.0 * math.pi * ((x + 0.5) / width - 0.5)
            d = (math.sin(theta) * math.cos(phi), math.cos(theta), math.sin(theta) * math.sin(phi))
            row += on if d[0] * centre[0] + d[1] * centre[1] + d[2] * centre[2] >= cos_radius else off
        rows.append(bytes(row))
    header = f"#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y {height} +X {width}\n".encode("ascii")
    with open(path, "wb") as file:
        file.write(header + b"".join(rows))


def grey_checker_png(size=64, cells=8, on=230, off=40):
    """Opaque RGB PNG, a grey checker: a texture for one scalar input (read from its red channel)."""
    rows = []
    for y in range(size):
        row = bytearray([0])
        for x in range(size):
            value = on if ((x * cells // size) + (y * cells // size)) % 2 == 0 else off
            row += bytes([value, value, value])
        rows.append(bytes(row))

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)

    header = struct.pack(">IIBBBBB", size, size, 8, 2, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(b"".join(rows))) + chunk(b"IEND", b"")


def usd_value(value):
    if isinstance(value, (tuple, list)):
        return "(" + ", ".join(f"{v:g}" for v in value) + ")"
    return f"{value:g}"


def write_openpbr_usda(path, name, mesh, inputs, textured=None, shader_id="ND_open_pbr_surface_surfaceshader", transform=None):
    """One mesh bound to one OpenPBR surface (ND_open_pbr_surface_surfaceshader), metres, +Y up. `inputs` maps OpenPBR input
    names to constants; `textured` maps input names to (png file, channel) read through UsdUVTexture on primvar st, with an
    optional third entry, the texture's scale. A textured
    "displacement" input also connects the material's displacement output to the surface's."""
    positions, normals, uvs, indices = mesh
    kinds = {"base_color": "color3f", "coat_color": "color3f", "fuzz_color": "color3f", "specular_color": "color3f",
             "emission_color": "color3f", "diffuseColor": "color3f", "specularColor": "color3f", "emissiveColor": "color3f",
             "useSpecularWorkflow": "int"}

    def vec_list(values):
        return "[" + ", ".join("(" + ", ".join(f"{c:.6g}" for c in v) + ")" for v in values) + "]"

    shader_inputs = [f'                {kinds.get(k, "float")} inputs:{k} = {v if isinstance(v, int) and not isinstance(v, bool) and kinds.get(k) == "int" else usd_value(v)}'
                     for k, v in inputs.items()]
    # transform: (rotation degrees, (sx, sy), (tx, ty)) through a UsdTransform2d between the primvar reader and the textures.
    st_source = "Transform" if transform else "Uv"
    texture_prims = []
    for i, (input_name, (file, channel, *texture_scale)) in enumerate((textured or {}).items()):
        scale_line = f"\n                float4 inputs:scale = {usd_value(texture_scale[0])}" if texture_scale else ""
        # A colour input reads its texture as sRGB, a scalar or a displacement raw (UsdPreviewSurface's sourceColorSpace; the
        # importer honours it since CS2).
        color_space = "sRGB" if kinds.get(input_name) == "color3f" else "raw"
        shader_inputs.append(f'                {kinds.get(input_name, "float")} inputs:{input_name}.connect = '
                             f'</{name}/Material/Texture{i}.outputs:{channel}>')
        texture_prims.append(f'''
            def Shader "Texture{i}"
            {{
                uniform token info:id = "UsdUVTexture"
                asset inputs:file = @{file}@
                token inputs:sourceColorSpace = "{color_space}"{scale_line}
                float2 inputs:st.connect = </{name}/Material/{st_source}.outputs:result>
                {"float3" if channel == "rgb" else "float"} outputs:{channel}
            }}''')
    if texture_prims:
        texture_prims.append(f'''
            def Shader "Uv"
            {{
                uniform token info:id = "UsdPrimvarReader_float2"
                string inputs:varname = "st"
                float2 outputs:result
            }}''')
    if texture_prims and transform:
        rotation, scale, translation = transform
        texture_prims.append(f'''
            def Shader "Transform"
            {{
                uniform token info:id = "UsdTransform2d"
                float2 inputs:in.connect = </{name}/Material/Uv.outputs:result>
                float inputs:rotation = {rotation:g}
                float2 inputs:scale = {usd_value(scale)}
                float2 inputs:translation = {usd_value(translation)}
                float2 outputs:result
            }}''')
    displaced = "displacement" in (textured or {})
    displacement_output = f"\n        token outputs:displacement.connect = </{name}/Material/Surface.outputs:displacement>" if displaced else ""
    displacement_terminal = "\n            token outputs:displacement" if displaced else ""
    text = f'''#usda 1.0
(
    defaultPrim = "{name}"
    metersPerUnit = 1
    upAxis = "Y"
    doc = "Generated by BasicRenderer Scripting/Scenarios/Materials/make_fixtures.py"
)

def Xform "{name}" (
    prepend apiSchemas = ["MaterialBindingAPI"]
)
{{
    def Mesh "Mesh" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {{
        int[] faceVertexCounts = [{", ".join("3" for _ in range(len(indices) // 3))}]
        int[] faceVertexIndices = [{", ".join(str(i) for i in indices)}]
        point3f[] points = {vec_list(positions)}
        normal3f[] normals = {vec_list(normals)} (
            interpolation = "vertex"
        )
        texCoord2f[] primvars:st = {vec_list([(u, 1.0 - v) for u, v in uvs])} (
            interpolation = "vertex"
        )
        uniform token orientation = "rightHanded"
        uniform token subdivisionScheme = "none"
        rel material:binding = </{name}/Material>
    }}

    def Material "Material"
    {{
        token outputs:surface.connect = </{name}/Material/Surface.outputs:surface>{displacement_output}

        def Shader "Surface"
        {{
            uniform token info:id = "{shader_id}"
{chr(10).join(shader_inputs)}
            token outputs:surface{displacement_terminal}
        }}{"".join(texture_prims)}
    }}
}}
'''
    path.write_text(text, encoding="utf-8", newline="\n")


def pbr(base, roughness, metallic, alpha=1.0):
    return {"pbrMetallicRoughness": {"baseColorFactor": [*base, alpha], "metallicFactor": metallic, "roughnessFactor": roughness}}


def bumps_height_png(size=128, cells=4):
    """Greyscale PNG: an egg-crate height field in [0.1, 0.9] (no texel at 0 or 1)."""
    rows = []
    k = 2.0 * math.pi * cells / size
    for y in range(size):
        row = bytearray([0])
        for x in range(size):
            h = 0.5 + 0.4 * math.sin(k * (x + 0.5)) * math.sin(k * (y + 0.5))
            row.append(int(round(h * 255)))
        rows.append(bytes(row))

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)

    header = struct.pack(">IIBBBBB", size, size, 8, 0, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(b"".join(rows))) + chunk(b"IEND", b"")


# OP9.6 (UsdMaterials.cs): USD materials through the library. Each row is one USD file of four spheres in a row (the glTF rows'
# spacing), each sphere bound to its own material:
#   base, same    four grey UsdPreviewSurface spheres (same is a second file of the same: the modes' noise)
#   preview       UsdPreviewSurface with USD's own nodes: red; coat_checker.png (UsdUVTexture, sRGB, through UsdPrimvarReader);
#                 red under clearcoat 1; the specular workflow (specularColor (1, 0.7, 0.3) over a dark diffuse)
#   openpbr       ND_open_pbr_surface_surfaceshader with constants: red; gold metal; red under a coat; red with fuzz
#   network       MaterialX nodes in the mtlx render context: a texcoord checker at tilings 2, 4 and 8, and a coat whose weight is
#                 the float primvar "mask" (geompropvalue; every sphere carries it: 0 below the equator, 1 above, a ramp between)
#   network-mtlx  the same four materials, each shader's sourceAsset naming its material in usd_materials.mtlx (the equivalent
#                 document, written from the same node lists)
#   library, library-mtlx  (CS3) nodes MaterialX implements as graphs (tiledimage, place2d, checkerboard), in both forms
#   optical       (OP10.1, OP10.2) anisotropic OpenPBR and standard_surface metals, an OpenPBR metal's F82 edge tint, a dielectric
#                 under a rough OpenPBR coat
USD_ROW_SPACING = 1.2
USD_GREY = (0.5, 0.5, 0.5)
USD_RED = (0.7, 0.08, 0.05)
USD_CHECKER_COLORS = ((0.75, 0.1, 0.08), (0.9, 0.85, 0.7))
USD_SDF_TYPES = {"float": "float", "vector2": "float2", "vector3": "float3", "color3": "color3f", "color4": "color4f",
                 "integer": "int", "string": "string", "filename": "asset", "boolean": "bool"}


def usd_library_nodes(k):
    """The library row's material k (CS3): nodes MaterialX implements as graphs. tiledimage through place2d, at two sets of values;
    checkerboard; checkerboard through place2d."""
    uv = ("N_uv", "texcoord", "vector2", [("index", "integer", 0)])

    def place(scale, rotate):
        return ("N_place", "place2d", "vector2", [("texcoord", "vector2", ("node", "N_uv")), ("scale", "vector2", scale), ("rotate", "float", rotate)])

    def surface(node):
        return ("S", "open_pbr_surface", "surfaceshader", [("base_color", "color3", ("node", node)), ("specular_roughness", "float", 0.45)])

    def checker(texcoord):
        return ("N_checker", "checkerboard", "color3", [("color1", "color3", USD_CHECKER_COLORS[0]), ("color2", "color3", USD_CHECKER_COLORS[1]),
                                                        ("uvtiling", "vector2", (6.0, 4.0)), ("texcoord", "vector2", ("node", texcoord))])

    if k < 2:
        scale, rotate = (((1.0, 1.0), 0.0), ((0.5, 0.5), 30.0))[k]
        return [surface("N_image"), ("N_image", "tiledimage", "color3", [("file", "filename", ("file", "../coat_checker.png")),
                                                                        ("texcoord", "vector2", ("node", "N_place")), ("uvtiling", "vector2", (2.0, 1.0))]),
                place(scale, rotate), uv]
    return [surface("N_checker"), checker("N_uv"), uv] if k == 2 else [surface("N_checker"), checker("N_place"), place((1.0, 1.0), 45.0), uv]


def usd_network_nodes(k):
    """Network material k as MaterialX nodes: (name, category, type, [(input, type, value, ("node", name), or ("file", path))]);
    node 0 the shader."""
    if k < 3:
        t = float(2 ** (k + 1))
        return [
            ("S", "open_pbr_surface", "surfaceshader", [("base_color", "color3", ("node", "N_mix")), ("base_metalness", "float", 0.0),
                                                        ("specular_roughness", "float", 0.45)]),
            ("N_uv", "texcoord", "vector2", [("index", "integer", 0)]),
            ("N_scaled", "multiply", "vector2", [("in1", "vector2", ("node", "N_uv")), ("in2", "vector2", (t, t))]),
            ("N_cell", "floor", "vector2", [("in", "vector2", ("node", "N_scaled"))]),
            ("N_cx", "extract", "float", [("in", "vector2", ("node", "N_cell")), ("index", "integer", 0)]),
            ("N_cy", "extract", "float", [("in", "vector2", ("node", "N_cell")), ("index", "integer", 1)]),
            ("N_sum", "add", "float", [("in1", "float", ("node", "N_cx")), ("in2", "float", ("node", "N_cy"))]),
            ("N_parity", "modulo", "float", [("in1", "float", ("node", "N_sum")), ("in2", "float", 2.0)]),
            ("N_mix", "mix", "color3", [("bg", "color3", USD_CHECKER_COLORS[0]), ("fg", "color3", USD_CHECKER_COLORS[1]),
                                        ("mix", "float", ("node", "N_parity"))]),
        ]
    return [
        ("S", "open_pbr_surface", "surfaceshader", [("base_color", "color3", USD_RED), ("specular_roughness", "float", 0.5),
                                                    ("coat_weight", "float", ("node", "N_mask")), ("coat_roughness", "float", 0.05)]),
        ("N_mask", "geompropvalue", "float", [("geomprop", "string", "mask"), ("default", "float", 0.0)]),
    ]


def usd_optical_nodes(k):
    """The optical row's material k (OP10.1, OP10.2), MaterialX surface shaders in the mtlx context: an anisotropic OpenPBR metal
    (specular_roughness_anisotropy along the geometry's tangent); an anisotropic standard_surface metal turned by
    specular_rotation; an OpenPBR gold metal whose specular_color tints its edge (F82); a red OpenPBR dielectric under a rough
    coat (the base's F0 against the coat and its roughening)."""
    if k == 0:
        return [("S", "open_pbr_surface", "surfaceshader", [("base_color", "color3", (0.9, 0.9, 0.9)), ("base_metalness", "float", 1.0),
                                                            ("specular_roughness", "float", 0.4),
                                                            ("specular_roughness_anisotropy", "float", 0.8)])]
    if k == 1:
        return [("S", "standard_surface", "surfaceshader", [("base", "float", 1.0), ("base_color", "color3", (0.95, 0.8, 0.5)),
                                                            ("metalness", "float", 1.0), ("specular_roughness", "float", 0.4),
                                                            ("specular_anisotropy", "float", 0.8), ("specular_rotation", "float", 0.25)])]
    if k == 2:
        return [("S", "open_pbr_surface", "surfaceshader", [("base_color", "color3", (1.0, 0.78, 0.34)), ("base_metalness", "float", 1.0),
                                                            ("specular_roughness", "float", 0.3),
                                                            ("specular_color", "color3", (0.4, 0.6, 1.0))])]
    return [("S", "open_pbr_surface", "surfaceshader", [("base_color", "color3", USD_RED), ("specular_roughness", "float", 0.2),
                                                        ("coat_weight", "float", 1.0), ("coat_roughness", "float", 0.4)])]


def usd_nodedef(category, kind, inputs):
    if category == "open_pbr_surface":
        return "ND_open_pbr_surface_surfaceshader"
    if category == "extract":
        return f"ND_extract_{inputs[0][1]}"  # named by its input's type
    return f"ND_{category}_{kind}"


def usd_literal(kind, value):
    if kind == "string":
        return f'"{value}"'
    if kind == "integer":
        return str(int(value))
    return usd_value(value)


def usd_material_text(row, k, body):
    """A Material prim /<row>/Looks/M<k> with `body` (its shader prims and surface output lines)."""
    return f'''
        def Material "M{k}"
        {{
{body}
        }}'''


def usd_network_material(row, k, nodes):
    path = f"/{row}/Looks/M{k}"
    prims = [f'            token outputs:mtlx:surface.connect = <{path}/S.outputs:surface>']
    for name, category, kind, inputs in nodes:
        lines = [f'                uniform token info:id = "{usd_nodedef(category, kind, inputs)}"']
        for input_name, input_kind, value in inputs:
            sdf = USD_SDF_TYPES[input_kind]
            if isinstance(value, tuple) and value and value[0] == "node":
                lines.append(f'                {sdf} inputs:{input_name}.connect = <{path}/{value[1]}.outputs:out>')
            elif isinstance(value, tuple) and value and value[0] == "file":
                lines.append(f'                {sdf} inputs:{input_name} = @{value[1]}@ (colorSpace = "srgb_texture")')
            else:
                lines.append(f'                {sdf} inputs:{input_name} = {usd_literal(input_kind, value)}')
        lines.append("                token outputs:surface" if kind == "surfaceshader" else f"                {USD_SDF_TYPES[kind]} outputs:out")
        prims.append(f'''            def Shader "{name}"
            {{
{chr(10).join(lines)}
            }}''')
    return usd_material_text(row, k, "\n".join(prims))


def usd_document_material(row, k, document, material):
    path = f"/{row}/Looks/M{k}"
    return usd_material_text(row, k, f'''            token outputs:mtlx:surface.connect = <{path}/S.outputs:surface>
            def Shader "S"
            {{
                uniform token info:implementationSource = "sourceAsset"
                uniform asset info:mtlx:sourceAsset = @{document}@
                uniform token info:mtlx:sourceAsset:subIdentifier = "M_{material}_{k}"
                token outputs:surface
            }}''')


def usd_preview_material(row, k, inputs, texture=None):
    """UsdPreviewSurface with constant `inputs`; `texture` (input, file) reads the file's rgb through UsdUVTexture (sRGB) on st."""
    path = f"/{row}/Looks/M{k}"
    kinds = {"diffuseColor": "color3f", "specularColor": "color3f", "emissiveColor": "color3f", "useSpecularWorkflow": "int"}
    lines = [f'                {kinds.get(n, "float")} inputs:{n} = {usd_literal("integer" if kinds.get(n) == "int" else "float", v)}'
             for n, v in inputs.items()]
    extra = ""
    if texture:
        input_name, file = texture
        lines.append(f'                color3f inputs:{input_name}.connect = <{path}/T.outputs:rgb>')
        extra = f'''
            def Shader "T"
            {{
                uniform token info:id = "UsdUVTexture"
                asset inputs:file = @../{file}@
                token inputs:sourceColorSpace = "sRGB"
                float2 inputs:st.connect = <{path}/P.outputs:result>
                float3 outputs:rgb
            }}
            def Shader "P"
            {{
                uniform token info:id = "UsdPrimvarReader_float2"
                string inputs:varname = "st"
                float2 outputs:result
            }}'''
    return usd_material_text(row, k, f'''            token outputs:surface.connect = <{path}/S.outputs:surface>
            def Shader "S"
            {{
                uniform token info:id = "UsdPreviewSurface"
{chr(10).join(lines)}
                token outputs:surface
            }}{extra}''')


def usd_openpbr_material(row, k, inputs):
    path = f"/{row}/Looks/M{k}"
    kinds = {"base_color": "color3f", "coat_color": "color3f", "fuzz_color": "color3f"}
    lines = [f'                {kinds.get(n, "float")} inputs:{n} = {usd_value(v)}' for n, v in inputs.items()]
    return usd_material_text(row, k, f'''            token outputs:surface.connect = <{path}/S.outputs:surface>
            def Shader "S"
            {{
                uniform token info:id = "ND_open_pbr_surface_surfaceshader"
{chr(10).join(lines)}
                token outputs:surface
            }}''')


def write_usd_row(path, row, materials):
    """Four spheres at x = -1.8, -0.6, 0.6, 1.8 (metres, +Y up), sphere k bound to materials[k]; every sphere carries st and the
    float primvar mask."""
    positions, normals, uvs, indices = sphere()

    def vec_list(values):
        return "[" + ", ".join("(" + ", ".join(f"{c:.6g}" for c in v) + ")" for v in values) + "]"

    mask = [min(1.0, max(0.0, 0.5 + 2.0 * n[1])) for n in normals]
    meshes = []
    for k in range(len(materials)):
        x = (k - (len(materials) - 1) / 2.0) * USD_ROW_SPACING
        meshes.append(f'''
    def Mesh "Sphere{k}" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {{
        int[] faceVertexCounts = [{", ".join("3" for _ in range(len(indices) // 3))}]
        int[] faceVertexIndices = [{", ".join(str(i) for i in indices)}]
        point3f[] points = {vec_list([(p[0] + x, p[1], p[2]) for p in positions])}
        normal3f[] normals = {vec_list(normals)} (
            interpolation = "vertex"
        )
        texCoord2f[] primvars:st = {vec_list([(u, 1.0 - v) for u, v in uvs])} (
            interpolation = "vertex"
        )
        float[] primvars:mask = [{", ".join(f"{m:.6g}" for m in mask)}] (
            interpolation = "vertex"
        )
        uniform token orientation = "rightHanded"
        uniform token subdivisionScheme = "none"
        rel material:binding = </{row}/Looks/M{k}>
    }}''')
    text = f'''#usda 1.0
(
    defaultPrim = "{row}"
    metersPerUnit = 1
    upAxis = "Y"
    doc = "Generated by BasicRenderer Scripting/Scenarios/Materials/make_fixtures.py (OP9.6)"
)

def Xform "{row}"
{{{"".join(meshes)}

    def Scope "Looks"
    {{{"".join(materials)}
    }}
}}
'''
    path.write_text(text, encoding="utf-8", newline="\n")


def usd_materials_mtlx():
    """usd_materials.mtlx: the network and library rows' materials as a MaterialX document (M_network_<k>, M_library_<k>), from the
    same node lists."""
    out = ['<?xml version="1.0"?>', '<materialx version="1.39">',
           "  <!-- Generated by make_fixtures.py (OP9.6): network.usda's and library.usda's materials as MaterialX, which the",
           "       -mtlx rows' shaders name by their sourceAsset (the same graphs through the MaterialX loader). -->"]

    def literal(kind, value):
        if kind in ("string", "integer"):
            return str(int(value)) if kind == "integer" else value
        return ", ".join(f"{v:g}" for v in value) if isinstance(value, tuple) else f"{value:g}"

    for material, nodes in [(f"network_{k}", usd_network_nodes(k)) for k in range(4)] + [(f"library_{k}", usd_library_nodes(k)) for k in range(4)]:
        out.append(f'  <nodegraph name="NG_{material}">')
        out += mtlx_nodes(nodes[1:])
        for name, category, kind, inputs in nodes[1:]:
            if any(isinstance(v, tuple) and v and v[0] == "node" and v[1] == name for _, _, v in nodes[0][3]):
                out.append(f'    <output name="{name}_out" type="{kind}" nodename="{name}" />')
        out.append('  </nodegraph>')
        name, category, kind, inputs = nodes[0]
        out.append(f'  <{category} name="S_{material}" type="{kind}">')
        for input_name, input_kind, value in inputs:
            if isinstance(value, tuple) and value and value[0] == "node":
                out.append(f'    <input name="{input_name}" type="{input_kind}" nodegraph="NG_{material}" output="{value[1]}_out" />')
            else:
                out.append(f'    <input name="{input_name}" type="{input_kind}" value="{literal(input_kind, value)}" />')
        out.append(f'  </{category}>')
        out.append(f'  <surfacematerial name="M_{material}" type="material">'
                   f'<input name="surfaceshader" type="surfaceshader" nodename="S_{material}" /></surfacematerial>')
    out.append("</materialx>")
    return "\n".join(out) + "\n"


def rgba_png(size, texel):
    """RGBA PNG of texel(x, y) -> (r, g, b, a), 0 to 255."""
    rows = []
    for y in range(size):
        row = bytearray([0])
        for x in range(size):
            row += bytes(texel(x, y))
        rows.append(bytes(row))

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)

    header = struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(b"".join(rows))) + chunk(b"IEND", b"")


# The flag words' bits the fixtures set (BSLightingShaderProperty SLSF1 and SLSF2; ORGMaterials/Skyrim/SkyrimMaterial.h kFlag*).
SK_F1_SPECULAR, SK_F1_VERTEX_ALPHA, SK_F1_PARALLAX, SK_F1_OWN_EMIT = 1 << 0, 1 << 3, 1 << 11, 1 << 22
SK_F1_PARALLAX_OCCLUSION, SK_F1_ZBUFFER_TEST = 1 << 28, 1 << 31
SK_F2_ZBUFFER_WRITE, SK_F2_DOUBLE_SIDED, SK_F2_VERTEX_COLORS, SK_F2_GLOW_MAP = 1 << 0, 1 << 4, 1 << 5, 1 << 6
SK_F2_SOFT_LIGHTING, SK_F2_RIM_LIGHTING, SK_F2_BACK_LIGHTING = 1 << 25, 1 << 26, 1 << 27
SK_DEFAULT, SK_ENVMAP, SK_GLOWMAP, SK_PARALLAX, SK_PARALLAXOCC = 0, 1, 2, 3, 7
SK_FACE, SK_SKINTINT, SK_HAIRTINT, SK_SNOW, SK_MULTILAYERPARALLAX, SK_MULTIINDEXSNOW, SK_EYE = 4, 5, 6, 10, 11, 14, 16
SK_TEXTURES = "textures/skyrim_library/"
SK_DIFFUSE, SK_NORMAL = SK_TEXTURES + "diffuse.png", SK_TEXTURES + "normal.png"


def skyrim_shape(shader_type=SK_DEFAULT, flags1=0, flags2=0, textures=None, alpha_property=None, **lighting):
    """One shape's BRNifly metadata (BRNifly main.cpp ReadShapeMaterial's keys): (textures, shader, alpha)."""
    attributes = {"uvOffset": [0.0, 0.0], "uvScale": [1.0, 1.0], "emissiveColor": [0.0, 0.0, 0.0], "emissiveMult": 1.0,
                  "environmentMapScale": 1.0, "alpha": 1.0, "glossiness": 80.0, "specularColor": [1.0, 1.0, 1.0],
                  "specularStrength": 1.0, "refractionStrength": 0.0, "softLighting": 0.3, "rimLightPower": 2.0}
    attributes.update(lighting)
    shader = {"shaderType": shader_type, "shaderFlags1": SK_F1_ZBUFFER_TEST | flags1, "shaderFlags2": SK_F2_ZBUFFER_WRITE | flags2,
              "lightingShader": attributes}
    return (textures if textures is not None else [SK_DIFFUSE, SK_NORMAL]), shader, (alpha_property or {})


def skyrim_library_rows():
    """SkyrimLibrary.cs's rows: four shapes each, the functions OP11.4, OP11.5a and OP11.5b build and the rules they apply."""
    glow = SK_TEXTURES + "glow.png"
    height = SK_TEXTURES + "height.png"
    leaf = SK_TEXTURES + "leaf.png"
    normal_mask = SK_TEXTURES + "normal_mask.png"
    flat_normal = SK_TEXTURES + "normal_flat.png"
    env_mask = SK_TEXTURES + "envmask.png"
    soft_light = SK_TEXTURES + "softlight.png"
    layered, inner = SK_TEXTURES + "diffuse_layered.png", SK_TEXTURES + "inner.png"
    snow = SK_TEXTURES + "snow.png"
    skin, skin_sk, skin_s = SK_TEXTURES + "skin.png", SK_TEXTURES + "skin_sk.png", SK_TEXTURES + "skin_s.png"
    hair, iris, cornea = SK_TEXTURES + "hair.png", SK_TEXTURES + "iris.png", SK_TEXTURES + "cornea.png"
    rmaos, rmaos_metal = SK_TEXTURES + "rmaos.png", SK_TEXTURES + "rmaos_metal.png"
    coat_map, fuzz_map = SK_TEXTURES + "features_coat.png", SK_TEXTURES + "features_fuzz.png"
    alpha_test = {"flags": 0x20EC | 0x0200, "threshold": 128}
    return {
        # skyrim_default without the specular flag: the surface part's rough dielectric. same: base again (the launch's noise).
        "base": [skyrim_shape() for _ in range(4)],
        "same": [skyrim_shape() for _ in range(4)],
        # skyrim_base's values: no specular; specular at glossiness 80; glossy, tinted and strong; own emit.
        "default": [
            skyrim_shape(),
            skyrim_shape(flags1=SK_F1_SPECULAR, glossiness=80.0),
            skyrim_shape(flags1=SK_F1_SPECULAR, glossiness=512.0, specularColor=[1.0, 0.8, 0.4], specularStrength=3.0),
            skyrim_shape(flags1=SK_F1_OWN_EMIT, emissiveColor=[0.6, 0.25, 0.05], emissiveMult=2.0),
        ],
        # skyrim_glow: the GLOWMAP type; the glow-map flag on DEFAULT; slot 2 without either (a soft-light map: no emission, D185);
        # the GLOWMAP type with a black emissive colour (no emission, as the engine draws it).
        "glow": [
            skyrim_shape(SK_GLOWMAP, flags1=SK_F1_OWN_EMIT, flags2=SK_F2_GLOW_MAP, textures=[SK_DIFFUSE, SK_NORMAL, glow],
                         emissiveColor=[1.0, 1.0, 1.0], emissiveMult=1.0),
            skyrim_shape(flags1=SK_F1_OWN_EMIT, flags2=SK_F2_GLOW_MAP, textures=[SK_DIFFUSE, SK_NORMAL, glow],
                         emissiveColor=[1.0, 0.5, 0.1], emissiveMult=2.0),
            skyrim_shape(flags1=SK_F1_OWN_EMIT, textures=[SK_DIFFUSE, SK_NORMAL, glow]),
            skyrim_shape(SK_GLOWMAP, flags2=SK_F2_GLOW_MAP, textures=[SK_DIFFUSE, SK_NORMAL, glow]),
        ],
        # skyrim_parallax: the parallax flag (the diffuse's alpha as height); the PARALLAX and PARALLAXOCC types on slot 3's map
        # (D185: slot 3 is the height); the normal map alone.
        "parallax": [
            skyrim_shape(flags1=SK_F1_PARALLAX, textures=[SK_TEXTURES + "diffuse_height.png", SK_NORMAL]),
            skyrim_shape(SK_PARALLAX, flags1=SK_F1_PARALLAX, textures=[SK_DIFFUSE, SK_NORMAL, "", height]),
            skyrim_shape(SK_PARALLAXOCC, flags1=SK_F1_PARALLAX_OCCLUSION, textures=[SK_DIFFUSE, SK_NORMAL, "", height]),
            skyrim_shape(),
        ],
        # Sides (W267): an alpha test one-sided (no double-sided flag), two-sided by the flag, one-sided with the vertex-alpha
        # flag; a constant alpha of 0.5 (blended, two-sided).
        "alpha": [
            skyrim_shape(textures=[leaf, SK_NORMAL], alpha_property=alpha_test),
            skyrim_shape(flags2=SK_F2_DOUBLE_SIDED, textures=[leaf, SK_NORMAL], alpha_property=alpha_test),
            skyrim_shape(flags1=SK_F1_VERTEX_ALPHA, flags2=SK_F2_VERTEX_COLORS, textures=[leaf, SK_NORMAL], alpha_property=alpha_test),
            skyrim_shape(alpha_property={"flags": 0x20ED, "threshold": 0}, alpha=0.5),
        ],
        # OP11.4b's masks: the normal map's alpha as specular mask (vertical bands, a flat normal); skyrim_envmap's environment
        # mask (slot 5, horizontal bands) and scale; ENVMAP without a mask (the normal's alpha masks, scale 2); the unmasked
        # specular (the flat normal with an opaque alpha).
        "masks": [
            skyrim_shape(flags1=SK_F1_SPECULAR, textures=[SK_DIFFUSE, normal_mask], glossiness=200.0, specularStrength=4.0),
            skyrim_shape(SK_ENVMAP, textures=[SK_DIFFUSE, flat_normal, "", "", "", env_mask], environmentMapScale=4.0),
            skyrim_shape(SK_ENVMAP, flags1=SK_F1_SPECULAR, textures=[SK_DIFFUSE, normal_mask], glossiness=200.0, specularStrength=2.0,
                         environmentMapScale=2.0),
            skyrim_shape(flags1=SK_F1_SPECULAR, textures=[SK_DIFFUSE, flat_normal], glossiness=200.0, specularStrength=4.0),
        ],
        # Q8's soft-light transmission (the scenario turns skyrimSoftLightTransmission on): soft lighting without a map; with the
        # slot-2 soft-light map (an orange tint); back lighting alone (weight 0.5); none.
        "soft": [
            skyrim_shape(flags2=SK_F2_SOFT_LIGHTING, softLighting=0.6),
            skyrim_shape(flags2=SK_F2_SOFT_LIGHTING, textures=[SK_DIFFUSE, SK_NORMAL, soft_light], softLighting=0.6),
            skyrim_shape(flags2=SK_F2_BACK_LIGHTING),
            skyrim_shape(),
        ],
        # OP11.5a, skyrim_multilayer_parallax: slot 6's inner layer (a dot grid) under the diffuse's transparent stripes, deep
        # (thickness 24 / 1024, refraction 0.5, inner scale 2) and at depth 0; the cover alone (no slot 6); the default with the
        # same diffuse (its alpha unread).
        "multilayer": [
            skyrim_shape(SK_MULTILAYERPARALLAX, flags1=SK_F1_SPECULAR, textures=[layered, SK_NORMAL, "", "", "", "", inner],
                         glossiness=300.0, parallaxInnerLayerThickness=24.0, parallaxRefractionScale=0.5,
                         parallaxInnerLayerTextureScale=[2.0, 2.0], parallaxEnvmapStrength=1.0),
            skyrim_shape(SK_MULTILAYERPARALLAX, flags1=SK_F1_SPECULAR, textures=[layered, SK_NORMAL, "", "", "", "", inner],
                         glossiness=300.0, parallaxInnerLayerThickness=0.0, parallaxRefractionScale=0.0,
                         parallaxInnerLayerTextureScale=[2.0, 2.0], parallaxEnvmapStrength=1.0),
            skyrim_shape(SK_MULTILAYERPARALLAX, textures=[layered, SK_NORMAL], parallaxEnvmapStrength=1.0),
            skyrim_shape(textures=[layered, SK_NORMAL]),
        ],
        # skyrim_snow: SNOW and MULTIINDEXSNOW with the specular flag (the glint on the specular); SNOW without it; the default with
        # the same specular.
        "snow": [
            skyrim_shape(SK_SNOW, flags1=SK_F1_SPECULAR, textures=[snow, SK_NORMAL], glossiness=60.0, specularStrength=3.0),
            skyrim_shape(SK_MULTIINDEXSNOW, flags1=SK_F1_SPECULAR, textures=[snow, SK_NORMAL], glossiness=60.0, specularStrength=3.0),
            skyrim_shape(SK_SNOW, textures=[snow, SK_NORMAL]),
            skyrim_shape(flags1=SK_F1_SPECULAR, textures=[snow, SK_NORMAL], glossiness=60.0, specularStrength=3.0),
        ],
        # skyrim_skin: SKINTINT with a tint, slot 2's subsurface map and slot 7's specular map (bands); FACE with the subsurface
        # map; SKINTINT without maps; the default with the same specular.
        "skin": [
            skyrim_shape(SK_SKINTINT, flags1=SK_F1_SPECULAR, flags2=SK_F2_SOFT_LIGHTING,
                         textures=[skin, SK_NORMAL, skin_sk, "", "", "", "", skin_s], glossiness=40.0,
                         skinTintColor=[1.0, 0.85, 0.75]),
            skyrim_shape(SK_FACE, flags1=SK_F1_SPECULAR, textures=[skin, SK_NORMAL, skin_sk], glossiness=40.0),
            skyrim_shape(SK_SKINTINT, flags1=SK_F1_SPECULAR, textures=[skin, SK_NORMAL], glossiness=40.0),
            skyrim_shape(flags1=SK_F1_SPECULAR, textures=[skin, SK_NORMAL], glossiness=40.0),
        ],
        # skyrim_hair: HAIRTINT with a tint and glossy specular (anisotropic along the strands); without specular; very glossy; the
        # default with the first's specular.
        "hair": [
            skyrim_shape(SK_HAIRTINT, flags1=SK_F1_SPECULAR, textures=[hair, SK_NORMAL], glossiness=100.0, specularStrength=2.0,
                         hairTintColor=[0.6, 0.4, 0.25]),
            skyrim_shape(SK_HAIRTINT, textures=[hair, SK_NORMAL], hairTintColor=[0.6, 0.4, 0.25]),
            skyrim_shape(SK_HAIRTINT, flags1=SK_F1_SPECULAR, textures=[hair, SK_NORMAL], glossiness=400.0, specularStrength=2.0),
            skyrim_shape(flags1=SK_F1_SPECULAR, textures=[hair, SK_NORMAL], glossiness=100.0, specularStrength=2.0),
        ],
        # skyrim_eye: EYE with slot 5's cornea mask (a band) at cubemap scale 1; without a mask; at scale 0.3; the default.
        "eye": [
            skyrim_shape(SK_EYE, flags1=SK_F1_SPECULAR, textures=[iris, SK_NORMAL, "", "", "", cornea], eyeCubemapScale=1.0),
            skyrim_shape(SK_EYE, flags1=SK_F1_SPECULAR, textures=[iris, SK_NORMAL], eyeCubemapScale=1.0),
            skyrim_shape(SK_EYE, flags1=SK_F1_SPECULAR, textures=[iris, SK_NORMAL], eyeCubemapScale=0.3),
            skyrim_shape(flags1=SK_F1_SPECULAR, textures=[iris, SK_NORMAL]),
        ],
        # skyrim_pbr (OP11.5b): a Community Shaders PBR record (BRNifly's brnifly:communityShadersPbr, CS's JSON keys) over the CS
        # texture set (2 emissive, 5 RMAOS, 7 feature map 0: coat colour and weight, 6 feature map 1: fuzz). A rough dielectric with
        # roughness bands; a metal; a glossy clear coat over the rough dielectric; a pink fuzz.
        "pbr": [
            pbr_shape([SK_DIFFUSE, SK_NORMAL, "", "", "", rmaos], coatStrength=0.0),
            pbr_shape([SK_DIFFUSE, SK_NORMAL, "", "", "", rmaos_metal], coatStrength=0.0),
            pbr_shape([SK_DIFFUSE, SK_NORMAL, "", "", "", rmaos, "", coat_map], coatStrength=1.0, coatRoughness=0.05),
            pbr_shape([SK_DIFFUSE, SK_NORMAL, "", "", "", rmaos, fuzz_map], coatStrength=0.0, fuzzWeight=1.0, fuzzColor=[0.9, 0.4, 0.6]),
        ],
        # A glint on the metal; red subsurface; the emissive slot (a texture set emits it); a NIF texture record (no coat).
        "pbr2": [
            pbr_shape([SK_DIFFUSE, SK_NORMAL, "", "", "", rmaos_metal], coatStrength=0.0,
                      glint={"enabled": True, "screenSpaceScale": 1.5, "logMicrofacetDensity": 18.0, "microfacetRoughness": 0.02,
                             "densityRandomization": 2.0}),
            pbr_shape([skin, SK_NORMAL, "", "", "", rmaos], coatStrength=0.0, subsurface=True, subsurfaceOpacity=0.2,
                      subsurfaceColor=[1.0, 0.2, 0.1]),  # CS's opacity is a thickness: 0.8 of the subsurface
            pbr_shape([SK_DIFFUSE, SK_NORMAL, glow, "", "", rmaos], coatStrength=0.0),
            pbr_shape([SK_DIFFUSE, SK_NORMAL, "", "", "", rmaos], record="nifTexture"),
        ],
    }


def pbr_shape(textures, record="textureSet", **values):
    """A Community Shaders PBR shape: skyrim_shape's metadata and the record (textures, shader, alpha, record)."""
    shape = skyrim_shape(textures=textures)
    return shape + (dict({"record": record}, **values),)


def skyrim_library_textures():
    size = 128

    def bump(x, y, cells=6):
        k = 2.0 * math.pi * cells / size
        return 0.5 + 0.5 * math.sin(k * x) * math.sin(k * y)

    def diffuse(x, y, a=255):
        on = ((x * 8 // size) + (y * 8 // size)) % 2 == 0
        return (170, 150, 120, a) if on else (110, 95, 80, a)

    def glow(x, y):
        return (255, 160, 40, 255) if (x * 6 // size) % 2 == 0 else (40, 10, 0, 255)

    def leaf(x, y):
        cx, cy = (x % 32) - 16, (y % 32) - 16
        return (60, 140, 40, 0 if cx * cx + cy * cy < 64 else 255)

    return {
        "diffuse.png": rgba_png(size, diffuse),
        "diffuse_height.png": rgba_png(size, lambda x, y: diffuse(x, y, int(round(255 * bump(x, y))))),
        "normal.png": bumps_normal_png(size, 6, 0.6),
        "glow.png": rgba_png(size, glow),
        "height.png": rgba_png(size, lambda x, y: (int(round(255 * bump(x, y))),) * 3 + (255,)),
        "leaf.png": rgba_png(size, leaf),
        # OP11.4b: a flat normal with an opaque alpha and with alpha bands (the specular mask), the environment mask's bands, the
        # soft-light map's tint.
        "normal_flat.png": rgba_png(size, lambda x, y: (128, 128, 255, 255)),
        "normal_mask.png": rgba_png(size, lambda x, y: (128, 128, 255, 255 if (x * 8 // size) % 2 == 0 else 0)),
        "envmask.png": rgba_png(size, lambda x, y: (255, 255, 255, 255) if (y * 8 // size) % 2 == 0 else (0, 0, 0, 255)),
        "softlight.png": rgba_png(size, lambda x, y: (255, 150, 40, 255)),
        # OP11.5a: the multilayer diffuse (its alpha 0 on alternate vertical stripes) and the inner layer's dot grid; snow; skin, its
        # subsurface map (red) and specular map (bands); hair (strands along v); the iris and the cornea mask (a band).
        "diffuse_layered.png": rgba_png(size, lambda x, y: (200, 215, 230, 255 if (x * 8 // size) % 2 == 0 else 0)),
        "inner.png": rgba_png(size, lambda x, y: (40, 90, 200, 255) if (x % 16 < 6 and y % 16 < 6) else (220, 235, 245, 255)),
        "snow.png": rgba_png(size, lambda x, y: (235, 238, 245, 255)),
        "skin.png": rgba_png(size, lambda x, y: (205, 160, 135, 255)),
        "skin_sk.png": rgba_png(size, lambda x, y: (230, 70, 50, 255)),
        "skin_s.png": rgba_png(size, lambda x, y: (255, 255, 255, 255) if (y * 8 // size) % 2 == 0 else (40, 40, 40, 255)),
        "hair.png": rgba_png(size, lambda x, y: (150, 110, 70, 255) if (x * 32 // size) % 2 == 0 else (110, 80, 50, 255)),
        "iris.png": rgba_png(size, lambda x, y: (70, 110, 150, 255) if (x * 16 // size) % 2 == 0 else (40, 60, 90, 255)),
        "cornea.png": rgba_png(size, lambda x, y: (255, 255, 255, 255) if 3 * size // 8 <= y < 5 * size // 8 else (0, 0, 0, 255)),
        # OP11.5b: Community Shaders' RMAOS (roughness, metallic, AO, specular): a dielectric with roughness bands 0.25 and 0.8, a
        # metal at 0.3; the feature maps, white with a full weight (the coat's) and a weight band (the fuzz's, alpha 0 on alternate
        # horizontal bands).
        "rmaos.png": rgba_png(size, lambda x, y: (64 if (y * 8 // size) % 2 == 0 else 204, 0, 255, 255)),
        "rmaos_metal.png": rgba_png(size, lambda x, y: (77, 255, 255, 255)),
        "features_coat.png": rgba_png(size, lambda x, y: (255, 255, 255, 255)),
        "features_fuzz.png": rgba_png(size, lambda x, y: (255, 255, 255, 255 if (y * 8 // size) % 2 == 0 else 0)),
    }


def usd_custom_data(entries, indent):
    """A prim's customData block of JSON strings, entries ("brnifly:key", value) with empty values left out. BRNifly writes them
    with SetCustomDataByKey("brnifly:key"), a key path: a nested dictionary brnifly = {key = ...}, which GetCustomDataByKey reads."""
    lines = [f'{indent}        string {key.split(":", 1)[1]} = {json.dumps(json.dumps(value, separators=(",", ":")))}'
             for key, value in entries if value]
    return (f"{indent}customData = {{\n{indent}    dictionary brnifly = {{\n" + "\n".join(lines) + f"\n{indent}    }}\n{indent}}}")


def write_skyrim_row(path, row, shapes, mesh=None):
    """Four spheres at write_usd_row's places (or each shape on `mesh`), each shape's BRNifly metadata on its mesh and its material."""
    positions, normals, uvs, indices = mesh or sphere()

    def vec_list(values):
        return "[" + ", ".join("(" + ", ".join(f"{c:.6g}" for c in v) + ")" for v in values) + "]"

    meshes, materials = [], []
    for k, shape in enumerate(shapes):
        textures, shader, alpha = shape[:3]
        pbr = shape[3] if len(shape) > 3 else None
        x = (k - (len(shapes) - 1) / 2.0) * USD_ROW_SPACING
        mesh_custom = usd_custom_data([("brnifly:textures", textures), ("brnifly:shader", shader), ("brnifly:alphaProperty", alpha),
                                       ("brnifly:communityShadersPbr", pbr)], " " * 8)
        meshes.append(f'''
    def Mesh "Sphere{k}" (
        prepend apiSchemas = ["MaterialBindingAPI"]
{mesh_custom}
    )
    {{
        int[] faceVertexCounts = [{", ".join("3" for _ in range(len(indices) // 3))}]
        int[] faceVertexIndices = [{", ".join(str(i) for i in indices)}]
        point3f[] points = {vec_list([(p[0] + x, p[1], p[2]) for p in positions])}
        normal3f[] normals = {vec_list(normals)} (
            interpolation = "vertex"
        )
        texCoord2f[] primvars:st = {vec_list([(u, 1.0 - v) for u, v in uvs])} (
            interpolation = "vertex"
        )
        uniform token orientation = "rightHanded"
        uniform token subdivisionScheme = "none"
        rel material:binding = </{row}/Looks/M{k}>
    }}''')
        key = {"textures": textures, "shader": shader, "alpha": alpha}
        if pbr:
            key["communityShadersPbr"] = pbr
        material_custom = usd_custom_data([("brnifly:material", key), ("brnifly:textures", textures), ("brnifly:communityShadersPbr", pbr)], " " * 12)
        opacity = shader["lightingShader"]["alpha"]
        materials.append(f'''
        def Material "M{k}" (
{material_custom}
        )
        {{
            token outputs:surface.connect = </{row}/Looks/M{k}/PreviewSurface.outputs:surface>
            def Shader "PreviewSurface"
            {{
                uniform token info:id = "UsdPreviewSurface"
                float inputs:opacity = {opacity:g}
                token outputs:surface
            }}
        }}''')
    text = f'''#usda 1.0
(
    defaultPrim = "{row}"
    metersPerUnit = 1
    upAxis = "Y"
    doc = "Generated by BasicRenderer Scripting/Scenarios/Materials/make_fixtures.py (OP11.4a): Skyrim shapes as BRNifly writes them"
)

def Xform "{row}"
{{{"".join(meshes)}

    def Scope "Looks"
    {{{"".join(materials)}
    }}
}}
'''
    path.write_text(text, encoding="utf-8", newline="\n")


def skyrim_library_fixtures(here):
    out = here / "skyrim_library"
    (out / "textures" / "skyrim_library").mkdir(parents=True, exist_ok=True)
    written = []
    for name, data in skyrim_library_textures().items():
        (out / "textures" / "skyrim_library" / name).write_bytes(data)
        written.append(f"skyrim_library/textures/skyrim_library/{name}")
    for row, shapes in skyrim_library_rows().items():
        write_skyrim_row(out / f"{row}.usda", row, shapes)
        written.append(f"skyrim_library/{row}.usda")
    # D194: the pbr row with a flat normal map on the metal (SkyrimLibrary.cs SKYRIM_LIBRARY_FLAT_NORMAL=1).
    flat = skyrim_library_rows()["pbr"]
    flat[1][0][1] = SK_TEXTURES + "normal_flat.png"
    write_skyrim_row(out / "pbr_flat.usda", "pbr_flat", flat)
    written.append("skyrim_library/pbr_flat.usda")
    # OP11.5b's cost case (MaterialBaselines.cs layout skyrimpbr): a 4 x 2.5 m upright panel of the commonest Community Shaders PBR
    # material, a texture set with no coat, fuzz or subsurface (stress_panel.usda's place), so skyrim_pbr's always-present
    # structure (SkyrimPbrStructure::Full) is measured where it adds the most against Exact.
    rmaos = SK_TEXTURES + "rmaos.png"
    write_skyrim_row(out / "pbr_panel.usda", "pbr_panel", [pbr_shape([SK_DIFFUSE, SK_NORMAL, "", "", "", rmaos], coatStrength=0.0)],
                     mesh=quad(4.0, 2.5))
    written.append("skyrim_library/pbr_panel.usda")
    # normal_card.glb as a Skyrim shape: the game's normal maps are green down (NormalMap.cs).
    bands = SK_TEXTURES + "normal_bands_dx.png"
    (out / bands).write_bytes(normal_bands_png(green_down=True))
    write_skyrim_row(out / "normal_card.usda", "normal_card", [skyrim_shape(textures=[SK_DIFFUSE, bands])], mesh=quad(1.6, 1.2))
    written += [f"skyrim_library/{bands}", "skyrim_library/normal_card.usda"]
    return written


def write_usd_normal_card(here):
    """normal_card.glb as a UsdPreviewSurface quad: its normal input reads a green-up map (raw, scale 2, bias -1)."""
    (here / "normal_bands.png").write_bytes(normal_bands_png())
    positions, normals, uvs, _ = quad(1.6, 1.2)

    def vec_list(values):
        return "[" + ", ".join("(" + ", ".join(f"{c:.6g}" for c in v) + ")" for v in values) + "]"

    text = f'''#usda 1.0
(
    defaultPrim = "card"
    metersPerUnit = 1
    upAxis = "Y"
    doc = "Generated by BasicRenderer Scripting/Scenarios/Materials/make_fixtures.py: normal_card.glb as UsdPreviewSurface"
)

def Xform "card"
{{
    def Mesh "Card" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {{
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = {vec_list(positions)}
        normal3f[] normals = {vec_list(normals)} (
            interpolation = "vertex"
        )
        texCoord2f[] primvars:st = {vec_list([(u, 1.0 - v) for u, v in uvs])} (
            interpolation = "vertex"
        )
        uniform token orientation = "rightHanded"
        uniform token subdivisionScheme = "none"
        rel material:binding = </card/Material>
    }}

    def Material "Material"
    {{
        token outputs:surface.connect = </card/Material/Surface.outputs:surface>
        def Shader "Surface"
        {{
            uniform token info:id = "UsdPreviewSurface"
            color3f inputs:diffuseColor = (0.8, 0.8, 0.8)
            float inputs:roughness = 1
            normal3f inputs:normal.connect = </card/Material/Bands.outputs:rgb>
            token outputs:surface
        }}
        def Shader "Bands"
        {{
            uniform token info:id = "UsdUVTexture"
            asset inputs:file = @./normal_bands.png@
            token inputs:sourceColorSpace = "raw"
            float4 inputs:scale = (2, 2, 2, 1)
            float4 inputs:bias = (-1, -1, -1, 0)
            float2 inputs:st.connect = </card/Material/Uv.outputs:result>
            float3 outputs:rgb
        }}
        def Shader "Uv"
        {{
            uniform token info:id = "UsdPrimvarReader_float2"
            string inputs:varname = "st"
            float2 outputs:result
        }}
    }}
}}
'''
    (here / "normal_card.usda").write_text(text, encoding="utf-8", newline="\n")
    return ["normal_bands.png", "normal_card.usda"]


def usd_material_rows(here):
    rows = {
        "base": [usd_preview_material("base", k, {"diffuseColor": USD_GREY, "roughness": 0.5}) for k in range(4)],
        "same": [usd_preview_material("same", k, {"diffuseColor": USD_GREY, "roughness": 0.5}) for k in range(4)],
        "preview": [
            usd_preview_material("preview", 0, {"diffuseColor": USD_RED, "roughness": 0.5}),
            usd_preview_material("preview", 1, {"roughness": 0.5}, ("diffuseColor", "coat_checker.png")),
            usd_preview_material("preview", 2, {"diffuseColor": USD_RED, "roughness": 0.5, "clearcoat": 1.0, "clearcoatRoughness": 0.05}),
            usd_preview_material("preview", 3, {"useSpecularWorkflow": 1, "diffuseColor": (0.05, 0.05, 0.05), "specularColor": (1.0, 0.7, 0.3),
                                                "roughness": 0.3}),
        ],
        "openpbr": [
            usd_openpbr_material("openpbr", 0, {"base_color": USD_RED, "specular_roughness": 0.5}),
            usd_openpbr_material("openpbr", 1, {"base_color": (1.0, 0.78, 0.34), "base_metalness": 1.0, "specular_roughness": 0.3}),
            usd_openpbr_material("openpbr", 2, {"base_color": USD_RED, "specular_roughness": 0.5, "coat_weight": 1.0, "coat_roughness": 0.05}),
            usd_openpbr_material("openpbr", 3, {"base_color": USD_RED, "specular_roughness": 0.5, "fuzz_weight": 1.0,
                                                "fuzz_color": (0.9, 0.9, 0.9), "fuzz_roughness": 0.5}),
        ],
        "network": [usd_network_material("network", k, usd_network_nodes(k)) for k in range(4)],
        "network-mtlx": [usd_document_material("network-mtlx", k, "usd_materials.mtlx", "network") for k in range(4)],
        "library": [usd_network_material("library", k, usd_library_nodes(k)) for k in range(4)],
        "library-mtlx": [usd_document_material("library-mtlx", k, "usd_materials.mtlx", "library") for k in range(4)],
        "optical": [usd_network_material("optical", k, usd_optical_nodes(k)) for k in range(4)],
    }
    written = []
    (here / "usd_materials").mkdir(exist_ok=True)
    for row, materials in rows.items():
        write_usd_row(here / "usd_materials" / f"{row}.usda", row.replace("-", "_"), [m.replace(f"/{row}/", f"/{row.replace('-', '_')}/") for m in materials])
        written.append(f"usd_materials/{row}.usda")
    (here / "usd_materials" / "usd_materials.mtlx").write_text(usd_materials_mtlx(), encoding="utf-8", newline="\n")
    written.append("usd_materials/usd_materials.mtlx")
    return written


def main():
    here = Path(__file__).resolve().parent
    written = []

    def emit(file, *args, **kwargs):
        write_glb(here / file, Path(file).stem, *args, **kwargs)
        written.append(file)

    ball = sphere()
    for r in ROUGHNESS_SWEEP:
        emit(f"dielectric_r{r:02d}.glb", ball, pbr((0.8, 0.8, 0.8), r / 100.0, 0.0))
        emit(f"metal_r{r:02d}.glb", ball, pbr((1.0, 0.78, 0.34), r / 100.0, 1.0))
    emit("red_dielectric.glb", ball, pbr((0.7, 0.08, 0.05), 0.5, 0.0))
    for file, coat_roughness in (("coat_sphere_gltf.glb", 0.05), ("coat_rough_sphere_gltf.glb", 0.4)):
        coated = pbr((0.7, 0.08, 0.05), 0.5, 0.0)
        coated["extensions"] = {"KHR_materials_clearcoat": {"clearcoatFactor": 1.0, "clearcoatRoughnessFactor": coat_roughness}}
        emit(file, ball, coated, extensions_used=("KHR_materials_clearcoat",))
    emissive = pbr((0.1, 0.1, 0.1), 0.6, 0.0)
    emissive["emissiveFactor"] = [1.0, 0.5, 0.2]
    emissive["extensions"] = {"KHR_materials_emissive_strength": {"emissiveStrength": 4.0}}
    emit("emissive_panel.glb", quad(1.0, 1.0), emissive, extensions_used=("KHR_materials_emissive_strength",))
    # glTF KHR_materials_* (P5.2).
    bumpy = pbr((0.7, 0.08, 0.05), 0.5, 0.0)
    bumpy["normalTexture"] = {"index": 0, "scale": 1.0}
    bumpy["extensions"] = {"KHR_materials_clearcoat": {"clearcoatFactor": 1.0, "clearcoatRoughnessFactor": 0.03}}
    emit("coat_bumpy_sphere_gltf.glb", ball, bumpy, image=bumps_normal_png(), extensions_used=("KHR_materials_clearcoat",))
    banded = pbr((0.8, 0.8, 0.8), 1.0, 0.0)
    banded["normalTexture"] = {"index": 0, "scale": 1.0}
    emit("normal_card.glb", quad(1.6, 1.2), banded, image=normal_bands_png())
    written += write_usd_normal_card(here)
    emit("normal_card_geometry.glb", tilted_bands(), pbr((0.8, 0.8, 0.8), 1.0, 0.0))
    for file, ior in (("ior_one_sphere.glb", 1.0), ("ior_diamond_sphere.glb", 2.4)):
        material = pbr((0.8, 0.8, 0.8), 0.15, 0.0)
        material["extensions"] = {"KHR_materials_ior": {"ior": ior}}
        emit(file, ball, material, extensions_used=("KHR_materials_ior",))
    for file, specular in (("specular_off_sphere.glb", {"specularFactor": 0.0}),
                           ("specular_tint_sphere.glb", {"specularColorFactor": [1.0, 0.3, 0.3]})):
        material = pbr((0.8, 0.8, 0.8), 0.15, 0.0)
        material["extensions"] = {"KHR_materials_specular": specular}
        emit(file, ball, material, extensions_used=("KHR_materials_specular",))
    unlit = pbr((0.9, 0.4, 0.1), 0.5, 0.0)
    unlit["extensions"] = {"KHR_materials_unlit": {}}
    emit("unlit_panel.glb", quad(1.0, 1.0), unlit, extensions_used=("KHR_materials_unlit",))
    sheen = pbr((0.7, 0.08, 0.05), 0.5, 0.0)
    sheen["extensions"] = {"KHR_materials_sheen": {"sheenColorFactor": [0.9, 0.9, 0.9], "sheenRoughnessFactor": 0.5}}
    emit("sheen_sphere.glb", ball, sheen, extensions_used=("KHR_materials_sheen",))
    # ORG_materials_glint (P5b.2).
    for file, density, coated in (("glint_sphere.glb", 2.0e7, False), ("glint_dense_sphere.glb", 2.0e12, False),
                                  ("glint_coat_sphere.glb", 2.0e7, True)):
        glinty = pbr((1.0, 0.78, 0.34), 0.4, 1.0)
        glinty["extensions"] = {"ORG_materials_glint": {"densityFactor": density, "microRoughnessFactor": 0.02, "filterWidth": 1.0}}
        used = ("ORG_materials_glint",)
        if coated:
            glinty["extensions"]["KHR_materials_clearcoat"] = {"clearcoatFactor": 1.0, "clearcoatRoughnessFactor": 0.05}
            used += ("KHR_materials_clearcoat",)
        emit(file, ball, glinty, extensions_used=used)
    # ORG_materials_kind (P5b.5): the example registered closure kind.
    clay = pbr((0.8, 0.5, 0.3), 0.5, 0.0)
    emit("clay_sphere.glb", ball, clay)
    for file, parameters in (("kind_clay_sphere.glb", [1.0]), ("kind_tinted_sphere.glb", [0.3, 0.4, 1.0, 1.0])):
        kind = pbr((0.8, 0.5, 0.3), 0.5, 0.0)
        kind["extensions"] = {"ORG_materials_kind": {"name": "EXTERNAL_DIFFUSE", "parameters": parameters}}
        emit(file, ball, kind, extensions_used=("ORG_materials_kind",))
    transmissive = pbr((0.8, 0.8, 0.8), 0.05, 0.0)
    transmissive["extensions"] = {"KHR_materials_transmission": {"transmissionFactor": 1.0},
                                  "KHR_materials_volume": {"thicknessFactor": 1.0, "attenuationDistance": 0.5,
                                                           "attenuationColor": [0.6, 0.9, 0.7]}}
    emit("transmission_sphere.glb", ball, transmissive, extensions_used=("KHR_materials_transmission", "KHR_materials_volume"))
    for colour, base in (("red", (0.9, 0.15, 0.1)), ("green", (0.1, 0.8, 0.2))):
        glass = pbr(base, 0.1, 0.0, alpha=0.4)
        glass.update({"alphaMode": "BLEND", "doubleSided": True})
        emit(f"glass_{colour}.glb", quad(1.2, 1.2), glass)
    card = pbr((1.0, 1.0, 1.0), 0.6, 0.0)
    card["pbrMetallicRoughness"]["baseColorTexture"] = {"index": 0}
    card.update({"alphaMode": "MASK", "alphaCutoff": 0.5, "doubleSided": True})
    emit("masked_card.glb", quad(1.2, 1.2), card, image=checker_png())
    # The coverage UV set (OP6.1): the card's UVs turned a quarter, halved and offset, on TEXCOORD_1 and, for the twin, on
    # TEXCOORD_0 alone. Every alpha test of the uv1 card must sample set 1, so the two render alike.
    card_mesh = quad(1.2, 1.2)
    turned = [[0.5 * v + 0.25, 0.5 * u] for u, v in card_mesh[2]]
    card_uv1 = json.loads(json.dumps(card))
    card_uv1["pbrMetallicRoughness"]["baseColorTexture"] = {"index": 0, "texCoord": 1}
    emit("masked_card_uv1.glb", card_mesh, card_uv1, image=checker_png(), uvs1=turned)
    emit("masked_card_uv1_twin.glb", (card_mesh[0], card_mesh[1], turned, card_mesh[3]), card, image=checker_png())
    # Vertex streams for a coverage: a colour ramp up the card and normals bent apart across it.
    bent = [[-0.6 if p[0] < 0.0 else 0.6, 0.0, 0.8] for p in card_mesh[0]]
    ramp = [[p[1] / 1.2] * 3 for p in card_mesh[0]]
    emit("streams_card.glb", (card_mesh[0], bent, card_mesh[2], card_mesh[3]), card, image=checker_png(), colors=ramp)
    emit("floor.glb", quad(20.0, 20.0, upright=False), pbr((0.5, 0.5, 0.5), 0.7, 0.0))
    # A named geometry stream (OP8.3): clay_sphere with "_example.mask", one component, 0 at the bottom to 1 at the top (the
    # example providers' stream example.mask); its twin has none, so a program reading the stream takes the default there.
    mask = [min(max(p[1] / 0.5 * 0.5 + 0.5, 0.0), 1.0) for p in ball[0]]
    emit("mask_sphere.glb", ball, clay, scalars={"_example.mask": mask})
    emit("mask_sphere_twin.glb", ball, clay)
    # Raster keys from programs (OP6.5): a card facing away from the coverage scene's camera (-Z, its back seen), opaque and
    # one-sided, so only a program's keys (alpha test, two-sided) show it; and its twin, masked and two-sided, whose material
    # already has those keys. Bound to one masked two-sided program, the two must render alike.
    positions, normals, uvs, _ = quad(1.2, 1.2)
    back = (positions, [[0.0, 0.0, -1.0]] * 4, uvs, [0, 2, 1, 0, 3, 2])
    keys = pbr((1.0, 1.0, 1.0), 0.6, 0.0)
    keys["pbrMetallicRoughness"]["baseColorTexture"] = {"index": 0}
    emit("keys_card.glb", back, keys, image=checker_png())
    keys_twin = json.loads(json.dumps(keys))
    keys_twin.update({"alphaMode": "MASK", "alphaCutoff": 0.5, "doubleSided": True})
    emit("keys_card_twin.glb", back, keys_twin, image=checker_png())

    # glTF extensions through the library (OP9.5c): one row file per extension.
    rows, procedural_twins = extension_rows()
    positions, normals, uvs, indices = quad(0.9, 0.9)
    card = ([[x, y - 0.45, z] for x, y, z in positions], normals, uvs, indices)  # centred on the origin, as the spheres are
    for row, (materials, used, image, extensions) in rows.items():
        file = f"gltf_extensions/{row}.glb"
        cards = row == "diffuse_transmission"
        for material in materials if cards else ():
            material["doubleSided"] = True
        write_row_glb(here / file, card if cards else ball, materials, image=image, extensions_used=used, extensions=extensions)
        written.append(file)
    (here / "gltf_extensions" / "procedurals.mtlx").write_text(checker_mtlx(procedural_twins), encoding="utf-8")
    written.append("gltf_extensions/procedurals.mtlx")
    (here / "gltf_extensions" / "haze.mtlx").write_text(haze_mtlx(), encoding="utf-8")
    written.append("gltf_extensions/haze.mtlx")

    # USD OpenPBR: the layered inputs glTF cannot carry here (the importer reads clearcoat factors, no sheen or coat tint).
    (here / "coat_checker.png").write_bytes(grey_checker_png())
    written.append("coat_checker.png")
    base = {"base_color": (0.7, 0.08, 0.05), "specular_roughness": 0.5}
    usd = {
        "coat_sphere.usda": (ball, {**base, "coat_weight": 1.0, "coat_roughness": 0.05, "coat_ior": 1.5, "coat_color": (1, 1, 1)}, None),
        "fuzz_sphere.usda": (ball, {**base, "fuzz_weight": 1.0, "fuzz_color": (0.9, 0.9, 0.9), "fuzz_roughness": 0.5}, None),
        "coat_textured_sphere.usda": (ball, {**base, "coat_roughness": 0.05, "coat_ior": 1.5}, {"coat_weight": ("coat_checker.png", "r")}),
        "coat_tinted_sphere.usda": (ball, {**base, "coat_weight": 1.0, "coat_roughness": 0.4, "coat_ior": 1.5, "coat_color": (0.9, 0.6, 0.3)}, None),
        # The fullscreen stress material: coat and fuzz together, the coat weight textured.
        "stress_panel.usda": (quad(4.0, 2.5), {**base, "coat_roughness": 0.1, "coat_ior": 1.5, "fuzz_weight": 0.6,
                                                 "fuzz_color": (0.9, 0.9, 0.9), "fuzz_roughness": 0.5},
                              {"coat_weight": ("coat_checker.png", "r")}),
    }
    for file, (mesh, inputs, textured) in usd.items():
        write_openpbr_usda(here / file, Path(file).stem, mesh, inputs, textured)
        written.append(file)
    # UsdPreviewSurface inputs beyond metallic/roughness (P5.3).
    preview = {
        "preview_coat_sphere.usda": (ball, {"diffuseColor": (0.7, 0.08, 0.05), "roughness": 0.5, "clearcoat": 1.0,
                                            "clearcoatRoughness": 0.05}, None, None),
        "preview_specular_sphere.usda": (ball, {"useSpecularWorkflow": 1, "diffuseColor": (0.05, 0.05, 0.05),
                                                "specularColor": (1.0, 0.7, 0.3), "roughness": 0.2}, None, None),
        "preview_ior_one_sphere.usda": (ball, {"diffuseColor": (0.8, 0.8, 0.8), "roughness": 0.15, "ior": 1.0}, None, None),
        "preview_transform_panel.usda": (quad(1.0, 1.0), {"roughness": 0.6}, {"diffuseColor": ("coat_checker.png", "rgb")},
                                         (45.0, (2.0, 2.0), (0.1, 0.0))),
        # Displacement (OP6.4): bumps_height.png on the displacement terminal, scale 0.25 (min 0, max 0.25 m). The second
        # panel differs only in its surface (a checker diffuse), so its program's displacement slice equals the first's.
        "displaced_panel.usda": (quad(1.0, 1.0), {"diffuseColor": (0.6, 0.6, 0.6), "roughness": 0.5, "scale": 0.25},
                                 {"displacement": ("bumps_height.png", "r")}, None),
        "displaced_checker_panel.usda": (quad(1.0, 1.0), {"roughness": 0.5, "scale": 0.25},
                                         {"diffuseColor": ("coat_checker.png", "rgb"), "displacement": ("bumps_height.png", "r")}, None),
        "displaced_network_panel.usda": (quad(1.0, 1.0), {"diffuseColor": (0.6, 0.6, 0.6), "roughness": 0.5},
                                         {"displacement": ("bumps_height.png", "r", (0.25, 1.0, 1.0, 1.0))}, None),
    }
    for file, (mesh, inputs, textured, transform) in preview.items():
        write_openpbr_usda(here / file, Path(file).stem, mesh, inputs, textured, shader_id="UsdPreviewSurface", transform=transform)
        written.append(file)
    (here / "bumps_height.png").write_bytes(bumps_height_png())
    written.append("bumps_height.png")
    for name, radiance in (("furnace.hdr", 1.0), ("black.hdr", 0.0)):
        write_uniform_hdr(here / name, radiance)
        written.append(name)
    write_disc_hdr(here / "disc.hdr")
    written.append("disc.hdr")
    written += usd_material_rows(here)
    written += translucency_fixtures(here)
    written += subsurface_fixtures(here)
    written += transmission_fixtures(here)
    written += thin_medium_fixtures(here)
    written += texture_helper_fixtures(here)
    written += skyrim_library_fixtures(here)
    for file in written:
        print(here / file, (here / file).stat().st_size, "bytes")


if __name__ == "__main__":
    if sys.argv[1:] == ["subsurface"]:
        # OP10.6's fixtures alone.
        for file in subsurface_fixtures(Path(__file__).resolve().parent):
            print(file)
    elif sys.argv[1:] == ["transmission"]:
        # OP10.9's fixtures alone.
        for file in transmission_fixtures(Path(__file__).resolve().parent):
            print(file)
    elif sys.argv[1:] == ["texture_helpers"]:
        for file in texture_helper_fixtures(Path(__file__).resolve().parent):
            print(file)
    elif sys.argv[1:] == ["thin_medium"]:
        # D139's fixtures alone.
        for file in thin_medium_fixtures(Path(__file__).resolve().parent):
            print(file)
    elif sys.argv[1:] == ["skyrim_library"]:
        # OP11.4a's fixtures alone.
        for file in skyrim_library_fixtures(Path(__file__).resolve().parent):
            print(file)
    elif sys.argv[1:] == ["translucency"]:
        # OP10.5's fixtures alone, without rewriting the rest.
        for file in translucency_fixtures(Path(__file__).resolve().parent):
            print(file)
    else:
        main()
