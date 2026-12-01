"""Writes the small models the example scenarios use: cube.glb, plane.glb, sphere.glb, skinned_bar.glb, and strand hair's
test bust, bust.glb and bust_turn.glb (step S8a: see bust()), beside this script.

    python make_assets.py

The outputs are committed (a few kilobytes), so a scenario run needs no generation step. Standard library only. Each
model is one mesh at the origin, positions and normals only, with a plain base-colour material: metres, +Y up.
skinned_bar.glb is a 1 m bar with two joints, "base" and "tip", and a looping clip that swings the tip. The busts are
skinned (chest, neck, head); bust_turn.glb adds a looping clip that turns the head 60 degrees either way.
"""

import json
import math
import struct
from pathlib import Path

GLB_MAGIC, CHUNK_JSON, CHUNK_BIN = 0x46546C67, 0x4E4F534A, 0x004E4942
FLOAT, UINT32, UINT16 = 5126, 5125, 5123
ARRAY_BUFFER, ELEMENT_ARRAY_BUFFER = 34962, 34963


def cube(half=0.5):
    positions, normals, indices = [], [], []
    for axis in range(3):
        for sign in (-1.0, 1.0):
            n = [0.0, 0.0, 0.0]
            n[axis] = sign
            u = [0.0, 0.0, 0.0]
            v = [0.0, 0.0, 0.0]
            u[(axis + 1) % 3] = 1.0
            v[(axis + 2) % 3] = 1.0
            if sign < 0:
                u, v = v, u  # keep counter-clockwise winding seen from outside
            base = len(positions)
            for a, b in ((-1, -1), (1, -1), (1, 1), (-1, 1)):
                positions.append([half * (n[i] + a * u[i] + b * v[i]) for i in range(3)])
                normals.append(n)
            indices += [base, base + 1, base + 2, base, base + 2, base + 3]
    return positions, normals, indices


def plane(half=10.0):
    positions = [[-half, 0.0, half], [half, 0.0, half], [half, 0.0, -half], [-half, 0.0, -half]]
    return positions, [[0.0, 1.0, 0.0]] * 4, [0, 1, 2, 0, 2, 3]


def sphere(radius=0.5, segments=32, rings=16):
    positions, normals, indices = [], [], []
    for ring in range(rings + 1):
        theta = math.pi * ring / rings
        for segment in range(segments + 1):
            phi = 2.0 * math.pi * segment / segments
            n = [math.sin(theta) * math.cos(phi), math.cos(theta), math.sin(theta) * math.sin(phi)]
            normals.append(n)
            positions.append([radius * c for c in n])
    for ring in range(rings):
        for segment in range(segments):
            a = ring * (segments + 1) + segment
            b = a + segments + 1
            indices += [a, a + 1, b, a + 1, b + 1, b]
    return positions, normals, indices


def skinned_bar(radius=0.08, height=1.0, sides=12, rings=16):
    """An open tube along +Y. Joint 0 ("base") holds the lower part and joint 1 ("tip", at half height) the upper part,
    blended across the middle half. Returns the mesh and its skin: per-vertex joints and weights, the joints, and a
    4 s clip that swings the tip 40 degrees either way about Z."""
    positions, normals, indices, joints, weights = [], [], [], [], []
    for ring in range(rings + 1):
        y = height * ring / rings
        tip = min(1.0, max(0.0, (y / height - 0.25) / 0.5))
        for side in range(sides + 1):
            phi = 2.0 * math.pi * side / sides
            n = [math.cos(phi), 0.0, math.sin(phi)]
            normals.append(n)
            positions.append([radius * n[0], y, radius * n[2]])
            joints.append([0, 1, 0, 0])
            weights.append([1.0 - tip, tip, 0.0, 0.0])
    for ring in range(rings):
        for side in range(sides):
            a = ring * (sides + 1) + side
            b = a + sides + 1
            indices += [a, b, a + 1, a + 1, b, b + 1]
    half = 0.5 * height
    swing = math.radians(40.0)
    skin = {
        "joints": joints,
        "weights": weights,
        # name, parent (an index into this list, or None), translation from the parent
        "nodes": [("base", None, [0.0, 0.0, 0.0]), ("tip", 0, [0.0, half, 0.0])],
        # column-major inverse bind matrices: each joint's rest translation undone
        "inverse_bind": [[1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1], [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, -half, 0, 1]],
        # joint, key times, rotations (x, y, z, w)
        "clip": (1, [0.0, 1.0, 2.0, 3.0, 4.0],
                 [[0.0, 0.0, math.sin(0.5 * a), math.cos(0.5 * a)] for a in (0.0, swing, 0.0, -swing, 0.0)]),
    }
    return (positions, normals, indices), skin


def helmet(inner=0.105, outer=0.117, polar_degrees=100.0, segments=48, rings=24):
    """Step S11e (the hair demo's helmet, hair.cover): a closed spherical shell cap from the top down to `polar_degrees` from +Y, inner
    radius `inner`, outer `outer` (metres; the 9 cm sphere head's seat), the outer surface facing out, the inner facing the centre, and
    a band joining them at the rim: one closed 2-manifold, so a mesh field signs the shell's material inside and the cavity outside."""
    polar = math.radians(polar_degrees)
    positions, normals, indices = [], [], []

    def surface(radius, outward):
        base = len(positions)
        for ring in range(rings + 1):
            theta = polar * ring / rings
            for s in range(segments + 1):
                phi = 2.0 * math.pi * s / segments
                n = [math.sin(theta) * math.cos(phi), math.cos(theta), math.sin(theta) * math.sin(phi)]
                positions.append([radius * c for c in n])
                normals.append(n if outward else [-c for c in n])
        for ring in range(rings):
            for s in range(segments):
                a = base + ring * (segments + 1) + s
                b = a + segments + 1
                indices.extend([a, a + 1, b, a + 1, b + 1, b] if outward else [a, b, a + 1, a + 1, b, b + 1])
        return base

    top = surface(outer, True)
    under = surface(inner, False)
    last = rings * (segments + 1)
    for s in range(segments):
        o0, o1 = top + last + s, top + last + s + 1
        i0, i1 = under + last + s, under + last + s + 1
        indices.extend([o0, o1, i0, o1, i1, i0])
    return positions, normals, indices


def _ellipsoid_radius(d, up, down, side, front, back):
    """The distance from the centre to an ellipsoid of a different semi-axis in each half-space, along unit vector d."""
    ay = up if d[1] >= 0.0 else down
    az = back if d[2] >= 0.0 else front
    return 1.0 / math.sqrt((d[0] / side) ** 2 + (d[1] / ay) ** 2 + (d[2] / az) ** 2)


# The bust's head, in the units of the stress scenarios' head (sphere.glb's, radius 0.5; the scenarios scale the entity by
# 0.18, so 1 unit is 18 cm): 9.4 cm from the centre to the crown, 10.8 cm to the chin, 8.3 cm to each side, 9.4 cm to the
# back and 9 cm to the brow (near the 0.5 sphere the procedural grooms grow on, and the 8.8 cm sphere the Yuksel models'
# roots lie on, so that a groom fitted to the scalp moves less than a centimetre). The face looks down -z.
BUST_HEAD = dict(up=0.52, down=0.60, side=0.46, front=0.50, back=0.52)


def bust(segments=64):
    """A head-and-shoulders test model for strand hair's mesh colliders (step S8a): one skinned mesh of three closed or
    open parts, in the stress scenarios' head units (see BUST_HEAD), the head's centre at the origin.
    - The body: one surface of stacked elliptical rings from the crown (a pole) through the head, a 5 cm neck and the
      shoulders (36 cm across) to a torso cut 61 cm under the head's centre, where it is left open (an open mesh).
    - Two ears: thin closed flaps (5 mm thick, 6 cm tall), about 3 mm off the head's sides and tilted out at the top
      (a groove narrower than two collision margins behind each).
    - A collar: a thin closed ring (1.1 cm tube) sunk into the neck 16 cm under the head's centre, standing about 7 mm out of it (a thin ridge).
    Joints: chest (0, -1.6, 0), neck (0, -1.0, 0) and head (0, -0.35, 0); the head part follows the head, the neck blends
    from the chest to the head, the shoulders, torso and collar follow the chest. Returns the mesh and its skin (no clip:
    see bust_turn)."""
    positions, normals, indices, joints, weights = [], [], [], [], []
    h = BUST_HEAD

    def head_weight(y):
        return min(1.0, max(0.0, (y + 1.1) / 0.75))  # 0 at the neck's base, 1 from the jaw up

    def add_vertex(p, n, wh):
        positions.append(p)
        length = math.sqrt(sum(c * c for c in n)) or 1.0
        normals.append([c / length for c in n])
        joints.append([0, 2, 0, 0])
        weights.append([1.0 - wh, wh, 0.0, 0.0])

    # Rings (y, half-width along x, half-depth toward the face (-z), half-depth toward the back (+z)), top to bottom.
    rings = []
    for k in range(1, 25):  # the head, by polar angle from the crown to 150 degrees
        t = math.radians(150.0 * k / 24.0)
        y = h["up"] * math.cos(t) if t <= math.pi / 2 else h["down"] * math.cos(t)
        s = math.sin(t)
        rings.append((y, h["side"] * s, h["front"] * s, h["back"] * s))
    neck = 0.30  # 5.4 cm
    y_jaw = rings[-1][0]
    for k in range(1, 7):  # the jaw into the neck
        f = k / 6.0
        e = 0.5 - 0.5 * math.cos(math.pi * f)
        y = y_jaw + (-0.95 - y_jaw) * f
        rings.append((y, rings[23][1] + (neck - rings[23][1]) * e, rings[23][2] + (neck - rings[23][2]) * e,
                      rings[23][3] + (neck - rings[23][3]) * e))
    for k in range(1, 13):  # the neck's base into the shoulders: a rounded top, 36 cm across, 22 cm deep
        f = k / 12.0
        e = math.sin(0.5 * math.pi * f)
        y = -0.95 - 0.55 * f
        rings.append((y, neck + (1.0 - neck) * e, neck + (0.55 - neck) * e, neck + (0.60 - neck) * e))
    for k in range(1, 9):  # the torso, slightly narrowing, cut open at -3.4
        f = k / 8.0
        rings.append((-1.5 - 1.9 * f, 1.0 - 0.1 * f, 0.55, 0.60))
    top = len(positions)
    add_vertex([0.0, h["up"], 0.0], [0.0, 1.0, 0.0], 1.0)
    for y, sx, szf, szb in rings:
        for segment in range(segments):
            phi = 2.0 * math.pi * segment / segments
            c, s = math.cos(phi), math.sin(phi)
            sz = szb if s >= 0.0 else szf
            add_vertex([sx * c, y, sz * s], [c / max(sx, 1e-3), 0.0, s / max(sz, 1e-3)], head_weight(y))
    first = top + 1
    for segment in range(segments):  # the crown's fan
        indices += [top, first + (segment + 1) % segments, first + segment]
    for ring in range(len(rings) - 1):
        a0 = first + ring * segments
        b0 = a0 + segments
        for segment in range(segments):
            a, a1 = a0 + segment, a0 + (segment + 1) % segments
            b, b1 = b0 + segment, b0 + (segment + 1) % segments
            indices += [a, a1, b, a1, b1, b]
    # Smooth normals over the body from its triangles (the rings' are only a guide).
    accum = [[0.0, 0.0, 0.0] for _ in range(len(positions) - top)]
    for t in range(0, len(indices), 3):
        i0, i1, i2 = indices[t:t + 3]
        p0, p1, p2 = positions[i0], positions[i1], positions[i2]
        u = [p1[i] - p0[i] for i in range(3)]
        v = [p2[i] - p0[i] for i in range(3)]
        n = [u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]]
        for i in (i0, i1, i2):
            for c in range(3):
                accum[i - top][c] += n[c]
    for i, n in enumerate(accum):
        length = math.sqrt(sum(c * c for c in n)) or 1.0
        normals[top + i] = [c / length for c in n]

    def add_ellipsoid(center, radii, tilt_z, wh, stacks=12, slices=20):
        base = len(positions)
        ct, st = math.cos(tilt_z), math.sin(tilt_z)
        for i in range(stacks + 1):
            t = math.pi * i / stacks
            for j in range(slices):
                phi = 2.0 * math.pi * j / slices
                s = 0.0 if i in (0, stacks) else math.sin(t)  # exact poles, so that a proxy welds them
                local = [radii[0] * s * math.cos(phi), radii[1] * math.cos(t), radii[2] * s * math.sin(phi)]
                ln = [local[0] / radii[0] ** 2, local[1] / radii[1] ** 2, local[2] / radii[2] ** 2]
                p = [ct * local[0] - st * local[1] + center[0], st * local[0] + ct * local[1] + center[1], local[2] + center[2]]
                n = [ct * ln[0] - st * ln[1], st * ln[0] + ct * ln[1], ln[2]]
                add_vertex(p, n, wh)
        for i in range(stacks):
            for j in range(slices):
                a, a1 = base + i * slices + j, base + i * slices + (j + 1) % slices
                b, b1 = a + slices, a1 + slices
                indices.extend([a, a1, b, a1, b1, b])
        # (The pole rings are degenerate rings of one point repeated: zero-area triangles the field skips.)

    for side in (-1.0, 1.0):  # the ears: a flap 0.03 thick (5.4 mm), 0.34 tall, 0.2 deep, its top tilted 15 degrees out
        add_ellipsoid([side * 0.50, -0.05, 0.03], [0.015, 0.17, 0.10], side * math.radians(-15.0), 1.0)

    # The collar: a torus about the vertical sunk into the neck just above its base (16 cm under the head's centre), tube radius 0.03 (5.4 mm), standing 0.04 (7 mm) out of
    # it: a thin ridge. (A first collar stood 1.5 cm off the neck: the 1 cm passage it left between the two was narrower than
    # two collision margins and two field cells, and hair hanging through it never came to rest.)
    base = len(positions)
    ring_y, major, minor, around, tube = -0.88, neck + 0.01, 0.03, 48, 10
    for i in range(around):
        phi = 2.0 * math.pi * i / around
        c, s = math.cos(phi), math.sin(phi)
        for j in range(tube):
            psi = 2.0 * math.pi * j / tube
            r = major + minor * math.cos(psi)
            add_vertex([r * c, ring_y + minor * math.sin(psi), r * s], [math.cos(psi) * c, math.sin(psi), math.cos(psi) * s], 0.0)
    for i in range(around):
        for j in range(tube):
            a = base + i * tube + j
            a1 = base + i * tube + (j + 1) % tube
            b = base + ((i + 1) % around) * tube + j
            b1 = base + ((i + 1) % around) * tube + (j + 1) % tube
            indices += [a, a1, b, a1, b1, b]

    def translate(y):
        return [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, -y, 0, 1]

    # Weights name joints 0 (chest) and 2 (head); the neck joint (1) carries the head and is where a turn clip pivots.
    skin = {
        "joints": joints,
        "weights": weights,
        "nodes": [("chest", None, [0.0, -1.6, 0.0]), ("neck", 0, [0.0, 0.6, 0.0]), ("head", 1, [0.0, 0.65, 0.0])],
        "inverse_bind": [translate(-1.6), translate(-1.0), translate(-0.35)],
        "clip": None,
    }
    return (positions, normals, indices), skin


def bust_turn_clip(degrees=60.0, seconds=4.0):
    """A looping head turn for bust(): the neck joint yaws 0, +degrees, 0, -degrees, 0 at equal intervals over `seconds`
    (the head follows it, the neck's skin twists between the chest and the head)."""
    times = [seconds * k / 8.0 for k in range(9)]
    angles = [0.0, 0.7, 1.0, 0.7, 0.0, -0.7, -1.0, -0.7, 0.0]
    return (1, times, [[0.0, math.sin(0.5 * math.radians(degrees * a)), 0.0, math.cos(0.5 * math.radians(degrees * a))] for a in angles])


def write_glb(path, name, mesh, base_color, roughness=0.6, metallic=0.0, skin=None):
    positions, normals, indices = mesh
    blob = bytearray()
    views, accessors = [], []

    def add(values, fmt, kind, target, count):
        while len(blob) % 4:
            blob.append(0)
        data = struct.pack("<" + fmt * len(values), *values)
        view = {"buffer": 0, "byteOffset": len(blob), "byteLength": len(data)}
        if target is not None:
            view["target"] = target
        views.append(view)
        blob.extend(data)
        component = {"f": FLOAT, "I": UINT32, "H": UINT16}[fmt]
        accessor = {"bufferView": len(views) - 1, "componentType": component, "count": count, "type": kind}
        accessors.append(accessor)
        return accessor

    flat_positions = [c for p in positions for c in p]
    position = add(flat_positions, "f", "VEC3", ARRAY_BUFFER, len(positions))
    position["min"] = [min(p[i] for p in positions) for i in range(3)]
    position["max"] = [max(p[i] for p in positions) for i in range(3)]
    add([c for n in normals for c in n], "f", "VEC3", ARRAY_BUFFER, len(normals))
    add(indices, "I", "SCALAR", ELEMENT_ARRAY_BUFFER, len(indices))

    attributes = {"POSITION": 0, "NORMAL": 1}
    nodes = [{"name": name, "mesh": 0}]
    scene_nodes = [0]
    extra = {}
    if skin:
        attributes["JOINTS_0"] = len(accessors)
        add([j for joint in skin["joints"] for j in joint], "H", "VEC4", ARRAY_BUFFER, len(positions))
        attributes["WEIGHTS_0"] = len(accessors)
        add([w for weight in skin["weights"] for w in weight], "f", "VEC4", ARRAY_BUFFER, len(positions))
        inverse_bind = len(accessors)
        add([m for matrix in skin["inverse_bind"] for m in matrix], "f", "MAT4", None, len(skin["inverse_bind"]))
        first_joint = len(nodes)
        for joint_name, parent, translation in skin["nodes"]:
            nodes.append({"name": joint_name, "translation": translation})
            if parent is None:
                scene_nodes.append(len(nodes) - 1)
            else:
                nodes[first_joint + parent].setdefault("children", []).append(len(nodes) - 1)
        joint_nodes = list(range(first_joint, len(nodes)))
        nodes[0]["skin"] = 0
        extra["skins"] = [{"name": name, "joints": joint_nodes, "inverseBindMatrices": inverse_bind, "skeleton": first_joint}]
        if skin["clip"] is not None:
            joint, times, rotations = skin["clip"]
            time_accessor = len(accessors)
            keys = add(times, "f", "SCALAR", None, len(times))
            keys["min"], keys["max"] = [min(times)], [max(times)]
            rotation_accessor = len(accessors)
            add([c for rotation in rotations for c in rotation], "f", "VEC4", None, len(rotations))
            extra["animations"] = [{
                "name": "swing",
                "samplers": [{"input": time_accessor, "output": rotation_accessor, "interpolation": "LINEAR"}],
                "channels": [{"sampler": 0, "target": {"node": joint_nodes[joint], "path": "rotation"}}],
            }]
    while len(blob) % 4:
        blob.append(0)

    gltf = {
        "asset": {"version": "2.0", "generator": "BasicRenderer Scripting/Scenarios/assets/make_assets.py"},
        "scene": 0,
        "scenes": [{"nodes": scene_nodes}],
        "nodes": nodes,
        "meshes": [{"name": name, "primitives": [{"attributes": attributes, "indices": 2, "material": 0, "mode": 4}]}],
        "materials": [{"name": name, "pbrMetallicRoughness": {"baseColorFactor": [*base_color, 1.0], "metallicFactor": metallic, "roughnessFactor": roughness}}],
        "accessors": accessors,
        "bufferViews": views,
        "buffers": [{"byteLength": len(blob)}],
        **extra,
    }
    text = json.dumps(gltf, separators=(",", ":")).encode("utf-8")
    text += b" " * (-len(text) % 4)
    with open(path, "wb") as file:
        file.write(struct.pack("<III", GLB_MAGIC, 2, 12 + 8 + len(text) + 8 + len(blob)))
        file.write(struct.pack("<II", len(text), CHUNK_JSON) + text)
        file.write(struct.pack("<II", len(blob), CHUNK_BIN) + bytes(blob))


def main():
    here = Path(__file__).resolve().parent
    write_glb(here / "cube.glb", "cube", cube(), (0.8, 0.3, 0.2))
    write_glb(here / "plane.glb", "plane", plane(), (0.55, 0.55, 0.55), roughness=0.9)
    write_glb(here / "sphere.glb", "sphere", sphere(), (0.85, 0.85, 0.9), roughness=0.25, metallic=1.0)
    bar, bar_skin = skinned_bar()
    write_glb(here / "skinned_bar.glb", "skinned_bar", bar, (0.3, 0.6, 0.35), skin=bar_skin)
    bust_mesh, bust_skin = bust()
    write_glb(here / "bust.glb", "bust", bust_mesh, (0.75, 0.6, 0.5), roughness=0.5, skin=bust_skin)
    bust_skin["clip"] = bust_turn_clip()
    write_glb(here / "bust_turn.glb", "bust_turn", bust_mesh, (0.75, 0.6, 0.5), roughness=0.5, skin=bust_skin)
    write_glb(here / "helmet.glb", "helmet", helmet(), (0.25, 0.3, 0.35), roughness=0.4)
    for name in ("cube.glb", "plane.glb", "sphere.glb", "skinned_bar.glb", "bust.glb", "bust_turn.glb", "helmet.glb"):
        print(here / name, (here / name).stat().st_size, "bytes")


if __name__ == "__main__":
    main()
