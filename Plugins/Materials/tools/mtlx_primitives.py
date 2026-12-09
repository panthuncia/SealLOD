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
