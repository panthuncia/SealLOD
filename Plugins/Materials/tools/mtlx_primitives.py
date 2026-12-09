#!/usr/bin/env python3
"""Classify MaterialX's standard-library node definitions for the material compiler (Materials_Overhaul_Plan.md §3.0, §4.3, OP0).

Reads libraries/stdlib and libraries/pbrlib of the MaterialX submodule (node definitions, node-graph implementations and the
genglsl implementation tables) and writes docs/material/Materials_Language_Primitives.md. Every node definition lands in one
class, tested in this order:

  excluded    closure and shader nodes: an output of type BSDF, EDF, VDF, a shader or material type, or node group light,
              shader or material. Surfaces are brlib's (§3.0); the standard surface shaders map at the shader node (§9).
  flattened   defined by a node graph: MaterialX's flattening reduces it to other nodes.
  provider    geometric and application nodes (node group geometric or application): satisfied by providers (§3.3).
  ours        image and texture reads (node group texture2d, texture3d, convolution2d, or a filename input named file): binding spans,
              explicit gradients and streaming feedback (§4.3).
  primitive   implemented by a function, an inline expression, or the generator's own C++: the compiler implements it.
  unresolved  none of the above (no implementation found for genglsl).

Usage: python mtlx_primitives.py [--libraries <MaterialX>/libraries] [--output <file.md>]
"""

import argparse
import collections
import os
import re
import xml.etree.ElementTree as ET

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_LIBRARIES = os.path.normpath(os.path.join(HERE, "..", "..", "..", "ThirdParty", "MaterialX", "libraries"))
DEFAULT_OUTPUT = os.path.normpath(os.path.join(HERE, "..", "..", "..", "docs", "material", "Materials_Language_Primitives.md"))

LIBRARIES = ["stdlib", "pbrlib"]
TARGET = "genglsl"
CLOSURE_TYPES = {"BSDF", "EDF", "VDF", "surfaceshader", "volumeshader", "displacementshader", "lightshader", "material"}
EXCLUDED_GROUPS = {"light", "shader", "material"}  # pbr value helpers (artistic_ior, blackbody, ...) are values, not closures
PROVIDER_GROUPS = {"geometric", "application"}
OURS_GROUPS = {"texture2d", "texture3d", "convolution2d"}
CLASSES = ["primitive", "flattened", "provider", "ours", "excluded", "unresolved"]
TITLES = {
    "primitive": "Primitives to implement",
    "flattened": "Obtained by flattening",
    "provider": "Providers (§3.3)",
    "ours": "Ours: image and texture nodes (§4.3)",
    "excluded": "Excluded: closures, shaders, materials",
    "unresolved": "Unresolved",
}


# The import of the function-implemented primitives (OP3 stage 1). Static text: the counts are the tool's (it prints them).
IMPORT_NOTES = """## MaterialsNodeImport

`Plugins/Materials/tools/MaterialsNodeImport.py` imports the function-implemented primitives (plan §4.3, OD17). It reads
the same `genglsl` implementation tables as this script and takes every primitive node definition implemented by a
function file: 82 definitions of 35 node names. It translates those functions and every helper they reach to HLSL. It
writes three checked-in files:

- `shaders/include/mxStdlib.hlsli`: the library, `MaterialsShaders/include/mxStdlib.hlsli` for shaders. Its header lists
  each node definition with its function and signature.
- `shaders/include/mxStdlibDispatch.hlsli`: `mx_stdlib_dispatch`, which calls a function by table index on packed 32-bit
  words. Only the reference and the WARP test use it; generated code calls the functions by name.
- `SlabCore/src/MaterialNodeImport.inc`: the table (node definition, function, source file, and each parameter's port, type
  and role), behind `SlabCore/MaterialNodeImport.h`.

`MaterialsNodeImportCheck` fails while any of the three differs from the tool's output. After a MaterialX pin change, rerun
the tool and review the diff.

**Signatures.** A function takes the node definition's inputs in order, then its outputs as out parameters. The tool
checks counts and types against the definition and fails on a mismatch. An input whose screen gradients the body needs is
followed by `<input>_ddx` and `<input>_ddy`. Today that is `texcoord` of `splitlr` and `splittb`, through `mx_aastep`.

**The rewrite.** It is a token rewrite, like MaterialX's Slang generator:

- `vecN`, `ivecN`, `uvecN`, `matN` become `floatN`, `intN`, `uintN`, `floatNxN`. `mix`, `fract`, `inversesqrt`,
  `floatBitsToInt` become `lerp`, `frac`, `rsqrt`, `asint`. Two-argument `atan` becomes `atan2`.
- `mod` becomes `mx_mod`, which keeps GLSL's semantics. HLSL `fmod` is never used.
- A float-to-int cast `int(x)` becomes `mx_int(x)`: D3D's rule (NaN gives 0, out of range clamps), also in C++.
- `mx_math.glsl`'s `#define` aliases are resolved in place. `mx_inverse` is rejected: no imported body uses it.
- Matrices keep MaterialX's storage, so constructors keep their arguments. Every product swaps its operands: GLSL `m * v`
  becomes `mul(v, m)`, `v * m` becomes `mul(m, v)` (language reference §2.5). Only products of two named values are
  accepted.
- `dFdx(e)` and `dFdy(e)` of a parameter become the parameters `e_ddx` and `e_ddy`. A caller that passes one of its own
  parameters (or a component of one) gains them too. Any other use fails the tool.
- `out` and `inout` become `MX_OUT(T)` and `MX_INOUT(T)`; functions get `MX_INLINE`; constants become `MX_STATIC_CONST`
  with an `mx_` prefix (`mx_M_PI`, `mx_XYZ_to_RGB`).
- Float literals get an `f` suffix. A one-argument vector constructor (a splat) becomes a cast. Colour swizzles become
  `xyzw`. A multi-component swizzle of a name is read through a constructor and assigned per component.
- Only functions reachable from the node functions are emitted, in GLSL's include order. Licence comments are kept.

**Patches.** Two places change MaterialX's arithmetic, both to make a GLSL-undefined result total (language reference
§2.3). Each must match its source exactly once, or the tool fails.

- `mx_normalmap_vector2`: a perturbed normal of zero length gives the input normal, not NaN.
- `mx_aastep`: `mx_smoothstep_float`'s boundary rule, so a zero footprint is a step. GLSL `smoothstep` with equal edges is
  undefined. For a non-zero footprint the result is MaterialX's.

**CPU twins.** SlabCore compiles the same generated text as C++ (`src/MaterialNodeImport.cpp`), against
`src/MaterialHlslTypes.h`: HLSL's vector and matrix types and intrinsics, with D3D's NaN rules for `min`, `max`, `clamp`
and `saturate`, and `lerp`, `smoothstep` and `normalize` as DXC lowers them. That file is compiled with wrapping signed
arithmetic. The f64 reference calls the twins for every imported node except `smoothstep`, `creatematrix` and
`transformmatrix`, which it evaluates exactly by its own rules. It passes zero gradients: it has no footprint. The twins
replaced the hand ports of OP1 (`MaterialStdlibCpu`). Measured against them on 15,200 random evaluations: equal within
float32 rounding (worst relative 1.3e-5, in `artistic_ior`'s ill-conditioned extinction).

**Checks.** `MaterialsNodeImportGpuTests` (BasicRenderer) runs every function through the dispatch on WARP, 96 samples
each, and compares with the C++ twin. It also compiles the shader at `cs_6_6`, the renderer's default. Measured
2026-12-09: floats within 0.58 of `1e-5 + 1e-5·|x|`; integers bit-exact, except `flake2d`/`flake3d`'s `id`, which can
differ by one (it is computed from a float division). Both sides share their source, so this checks the two compilations,
not MaterialX. Golden values from MaterialX's own renderer are still out of reach offline (open).

**Not imported:** image and texture nodes, geometric and application nodes, closures and shaders, inline expressions
(compiler node rules) and the generator's C++ (`transform*`).""".splitlines()


def mtlx_files(folder):
    return sorted(os.path.join(folder, f) for f in os.listdir(folder) if f.endswith(".mtlx"))


def load(libraries_dir):
    nodedefs = collections.OrderedDict()  # name -> dict
    graphs = {}  # nodedef name -> nodegraph name
    impls = {}  # nodedef name -> description
    for lib in LIBRARIES:
        for path in mtlx_files(os.path.join(libraries_dir, lib)):
            root = ET.parse(path).getroot()
            for nd in root.iter("nodedef"):
                outputs = [(o.get("name"), o.get("type")) for o in nd.findall("output")]
                nodedefs[nd.get("name")] = {
                    "name": nd.get("name"),
                    "node": nd.get("node"),
                    "group": nd.get("nodegroup", ""),
                    "outputs": outputs,
                    "lib": lib,
                    "inherit": nd.get("inherit"),
                    "reads_file": any(i.get("type") == "filename" and i.get("name") == "file" for i in nd.findall("input")),
                }
            for ng in root.iter("nodegraph"):
                if ng.get("nodedef"):
                    graphs[ng.get("nodedef")] = ng.get("name")
            for im in root.iter("implementation"):
                if im.get("nodegraph"):
                    graphs[im.get("nodedef")] = im.get("nodegraph")
        impl_dir = os.path.join(libraries_dir, lib, TARGET)
        for path in mtlx_files(impl_dir):
            root = ET.parse(path).getroot()
            for im in root.iter("implementation"):
                nd = im.get("nodedef")
                if im.get("sourcecode") is not None:
                    impls[nd] = ("inline", im.get("sourcecode"))
                elif im.get("file"):
                    impls[nd] = ("function", "%s (%s)" % (im.get("function"), im.get("file")))
                elif im.get("function"):
                    impls[nd] = ("function", "%s (generator-provided)" % im.get("function"))
                elif im.get("nodegraph"):
                    graphs[nd] = im.get("nodegraph")
                else:
                    impls[nd] = ("builtin", "generator C++")
    return nodedefs, graphs, impls


def implementation_of(nd, nodedefs, graphs, impls):
    """The node definition's genglsl implementation, following inherit for versioned definitions."""
    name = nd["name"]
    seen = set()
    while name and name not in seen:
        seen.add(name)
        if name in graphs:
            return ("nodegraph", graphs[name])
        if name in impls:
            return impls[name]
        name = nodedefs.get(name, {}).get("inherit")
    return (None, None)


def classify(nd, impl):
    types = {t for _, t in nd["outputs"]}
    if types & CLOSURE_TYPES or nd["group"] in EXCLUDED_GROUPS:
        return "excluded"
    if impl[0] == "nodegraph":
        return "flattened"
    if nd["group"] in PROVIDER_GROUPS:
        return "provider"
    if nd["group"] in OURS_GROUPS or nd["reads_file"]:
        return "ours"
    if impl[0] in ("inline", "function", "builtin"):
        return "primitive"
    return "unresolved"


def type_signature(nd):
    outs = nd["outputs"]
    if len(outs) == 1:
        return outs[0][1]
    return "(" + ", ".join("%s: %s" % (n, t) for n, t in outs) + ")"


def describe(impl):
    kind, detail = impl
    if kind == "inline":
        return "inline `%s`" % detail.replace("|", "\\|")
    if kind == "function":
        return "function " + detail
    if kind == "nodegraph":
        return "node graph " + detail
    if kind == "builtin":
        return "generator C++"
    return "none for " + TARGET


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--libraries", default=DEFAULT_LIBRARIES)
    parser.add_argument("--output", default=DEFAULT_OUTPUT)
    args = parser.parse_args()

    nodedefs, graphs, impls = load(args.libraries)
    rows = {c: collections.OrderedDict() for c in CLASSES}  # class -> node name -> list of (signature, description, lib)
    defs_per_class = collections.Counter()
    for nd in nodedefs.values():
        impl = implementation_of(nd, nodedefs, graphs, impls)
        cls = classify(nd, impl)
        defs_per_class[cls] += 1
        rows[cls].setdefault(nd["node"], []).append((type_signature(nd), describe(impl), nd["lib"], nd["group"]))

    # A node name whose definitions split across classes (for example some types flattened, others primitive) is listed
    # in each; count those for the reader.
    classes_of_node = collections.defaultdict(set)
    for cls in CLASSES:
        for node in rows[cls]:
            classes_of_node[node].add(cls)
    split_nodes = sorted(n for n, cs in classes_of_node.items() if len(cs) > 1)

    prim = rows["primitive"]
    inline_nodes = sorted(n for n, v in prim.items() if all(d.startswith("inline") for _, d, _, _ in v))
    function_nodes = sorted(n for n, v in prim.items() if any(d.startswith("function") for _, d, _, _ in v))
    builtin_nodes = sorted(n for n, v in prim.items() if any(d == "generator C++" for _, d, _, _ in v))
    inline_helpers = sorted({h for v in prim.values() for _, d, _, _ in v if d.startswith("inline")
                             for h in re.findall(r"(mx_\w+)\(", d)})
    function_files = sorted({d.split("(")[-1].rstrip(")") for v in prim.values() for _, d, _, _ in v
                             if d.startswith("function") and "generator-provided" not in d})

    out = []
    w = out.append
    w("# Material language primitives")
    w("")
    w("Generated by `Plugins/Materials/tools/mtlx_primitives.py` from the MaterialX submodule (`ThirdParty/MaterialX`, v1.39.6):")
    w("the node definitions of `libraries/stdlib` and `libraries/pbrlib`, their node-graph implementations and the `genglsl`")
    w("implementation tables. Do not edit by hand; rerun the script. Plan: [Materials_Overhaul_Plan.md](Materials_Overhaul_Plan.md)")
    w("§3.0, §3.3, §4.3 and the OP0 row of §11.")
    w("")
    w("## Classes")
    w("")
    w("Each node definition is in exactly one class, tested in this order:")
    w("")
    w("| Class | Rule | Meaning |")
    w("|---|---|---|")
    w("| excluded | an output of a closure, shader or material type, or node group `light`, `shader`, `material` | Not imported. Surfaces are `brlib`'s; standard surface shaders map at the shader node (§9). |")
    w("| flattened | defined by a node graph | MaterialX's flattening rewrites it into other nodes. |")
    w("| provider | node group `geometric` or `application` | Satisfied by providers and the host fetch (§3.3), not by generated code. |")
    w("| ours | node group `texture2d`, `texture3d` or `convolution2d`, or a `filename` input named `file` | Texture reads with binding spans, explicit gradients and streaming feedback (§4.3). |")
    w("| primitive | a `genglsl` function file, an inline expression, or the generator's own C++ | The compiler implements it: node rules for inline expressions, `MaterialsNodeImport` for function files (§4.3). |")
    w("| unresolved | none of the above | No `genglsl` implementation was found. |")
    w("")
    w("## Counts")
    w("")
    w("| Class | Node definitions | Node names |")
    w("|---|---|---|")
    for cls in CLASSES:
        w("| %s | %d | %d |" % (cls, defs_per_class[cls], len(rows[cls])))
    w("| total | %d | %d |" % (sum(defs_per_class.values()), len(classes_of_node)))
    w("")
    w("A node name counts once per class it appears in. %d node names have definitions in more than one class: %s." %
      (len(split_nodes), ", ".join("`%s`" % n for n in split_nodes) if split_nodes else "none"))
    w("")
    w("Primitives by implementation form (node names; a name may use more than one form):")
    w("")
    w("- inline expressions only: %d (node rules in the compiler);" % len(inline_nodes))
    w("- with a function: %d, from %d source files (imported by `MaterialsNodeImport`);" % (len(function_nodes), len(function_files)))
    w("- implemented by the generator's own C++: %d (%s): rules in the compiler." % (len(builtin_nodes), ", ".join("`%s`" % n for n in builtin_nodes)))
    w("")
    w("## Against the plan's estimate")
    w("")
    n_prim = len(rows["primitive"])
    value_defs = defs_per_class["primitive"] + defs_per_class["flattened"]
    w("The plan (§3.0) says most standard-library nodes are node graphs over a smaller primitive set, and estimates the")
    w("primitives \"on the order of 80\". Measured on v1.39.6:")
    w("")
    w("- **By node name the estimate holds**: %d primitive node names (%d of them inline one-liners). Implemented once each," % (n_prim, len(inline_nodes)))
    w("  generic over types (HLSL overloads and broadcast), that is the compiler's work.")
    w("- **By node definition it does not**: of the %d value-node definitions that are either primitive or flattened, only %d"
      % (value_defs, defs_per_class["flattened"]))
    w("  are node graphs. MaterialX 1.39 keeps arithmetic, comparison, channel, compositing and noise nodes as per-type inline")
    w("  expressions or functions. Flattening removes %d node names, not most of the library." % len(rows["flattened"]))
    w("- **Function bodies to import**: %d node names use %d function source files. Inline expressions call helpers too (%s)," %
      (len(function_nodes), len(function_files), ", ".join("`%s`" % h for h in inline_helpers)))
    w("  defined in `genglsl/lib/` (`mx_math.glsl` and others), which `MaterialsNodeImport` must translate as well.")
    w("- **Space transforms** (%s) have no GLSL body: MaterialX's generator emits them from C++. They become compiler rules" %
      ", ".join("`%s`" % n for n in builtin_nodes))
    w("  over the host's space matrices (a provider requirement), not imported functions.")
    w("- **Texture-reading nodes** (class ours) include `hextilednormalmap` and `heighttonormal`, which sample neighbours or")
    w("  tile a texture inside their function. They need our sampling (gradients, spans, feedback), so they are rewritten, not")
    w("  imported as is.")
    w("- **pbrlib value helpers** (`artistic_ior`, `roughness_anisotropy`, `roughness_dual`, `blackbody`, the hair absorption")
    w("  nodes) output values, not closures, so they are classed like stdlib nodes: the OpenPBR, glTF and hair library functions")
    w("  use them (review of 2026-12-09).")
    w("")
    for line in IMPORT_NOTES:
        w(line)
    w("")
    for cls in CLASSES:
        if not rows[cls]:
            continue
        w("## %s" % TITLES[cls])
        w("")
        w("| Node | Types | Upstream implementation (%s) |" % TARGET)
        w("|---|---|---|")
        for node in sorted(rows[cls]):
            entries = rows[cls][node]
            types = ", ".join(sorted({sig for sig, _, _, _ in entries}))
            descs = []
            for _, d, _, _ in entries:
                if d not in descs:
                    descs.append(d)
            if len(descs) > 3:
                kinds = collections.Counter(d.split(" ")[0] for d in descs)
                summary = "; ".join("%d %s" % (c, k) for k, c in kinds.items())
                descs = descs[:2] + ["... (%s)" % summary]
            libs = sorted({lib for _, _, lib, _ in entries})
            name = "`%s`" % node + ("" if libs == ["stdlib"] else " (%s)" % ", ".join(libs))
            w("| %s | %s | %s |" % (name, types, "<br>".join(descs)))
        w("")

    os.makedirs(os.path.dirname(args.output), exist_ok=True)
    with open(args.output, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(out))
    print("wrote %s: %s" % (args.output, ", ".join("%s %d/%d" % (c, len(rows[c]), defs_per_class[c]) for c in CLASSES)))


if __name__ == "__main__":
    main()
