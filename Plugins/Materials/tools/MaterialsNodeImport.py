#!/usr/bin/env python3
"""MaterialsNodeImport: MaterialX's genglsl node functions as one HLSL library (Materials_Overhaul_Plan.md §4.3, OD17).

Reads the genglsl implementation tables of the MaterialX submodule (libraries/stdlib and libraries/pbrlib) with the
classification of mtlx_primitives.py, takes every primitive node definition implemented by a function file, and translates
those functions, with every helper they reach (genglsl/lib/mx_math.glsl, mx_noise.glsl, mx_hsv.glsl, mx_flake.glsl and the
node files they include), to HLSL by a token rewrite like the one MaterialX's own Slang generator applies. Writes:

  shaders/include/mxStdlib.hlsli          the library, staged as MaterialsShaders/include/mxStdlib.hlsli. It is also valid C++
                                          after SlabCore's MaterialHlslTypes.h (HLSL's vector types and intrinsics): SlabCore
                                          compiles the same text as the float32 CPU twins.
  shaders/include/mxStdlibDispatch.hlsli  mx_stdlib_dispatch: calls an imported function by its table index on packed 32-bit
                                          words. The f64 reference's call path (C++) and the WARP test's (HLSL).
  SlabCore/src/MaterialNodeImport.inc     the table: node definition, function, source file and each parameter (the input or
                                          output it carries, or an input's screen gradient), for the compiler and reference.

Not imported (plan §4.3): image and texture nodes, geometric and application nodes, closures and shaders, and primitives
implemented by inline expressions or by the generator's C++ (the compiler's node rules).

The rewrite (Materials_Language_Reference.md §2.5, §3.7):
  - types: vecN, ivecN, uvecN, bvecN, matN to floatN, intN, uintN, boolN, floatNxN;
  - intrinsics: mix to lerp, fract to frac, inversesqrt to rsqrt, floatBitsToInt to asint, atan(y, x) to atan2, mod to the
    GLSL-semantics mx_mod (never fmod); float-to-int constructor casts int(x) to mx_int(x) (D3D's rule: NaN to 0, clamped);
  - mx_math.glsl's #define aliases resolved in place (mx_sin to sin, mx_radians to radians, ...);
  - matrices: storage stays as written (MaterialX's GLSL matrices are the transpose of the document's row-major ones, so a
    constructor keeps its arguments) and every product swaps its operands: GLSL m * v to mul(v, m), v * m to mul(m, v),
    m1 * m2 to mul(m2, m1);
  - dFdx(e), dFdy(e) of a parameter e become parameters e_ddx, e_ddy (mx_aastep), propagated to callers that pass one of
    their own parameters (or a component of one): splitlr and splittb take texcoord_ddx and texcoord_ddy;
  - out and inout parameters to MX_OUT(T) and MX_INOUT(T) (HLSL out/inout, C++ references); functions get MX_INLINE;
    global constants MX_STATIC_CONST; non-mx_ global names get an mx_ prefix (M_PI to mx_M_PI, XYZ_to_RGB to mx_XYZ_to_RGB);
  - float literals get an f suffix (C++ would otherwise evaluate in double);
  - colour swizzles rgba to xyzw; a multi-component swizzle of a variable is read through a constructor (v.xyz to
    float3(v.x, v.y, v.z)) and assigned per component, since C++ vectors have no swizzle members.
Patches (PATCHES below) change MaterialX's arithmetic where the language reference's §2.3 makes a GLSL-undefined result
total. Each must match its source exactly once, so a MaterialX upgrade that moves the code fails here instead of dropping it.

Usage: python MaterialsNodeImport.py [--libraries <MaterialX>/libraries] [--check]
  --check  compare the outputs with the checked-in files and exit 1 if any differs (the MaterialsNodeImportCheck test).
"""

import argparse
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import mtlx_primitives  # noqa: E402

MODULE = os.path.normpath(os.path.join(HERE, ".."))
OUT_LIBRARY = os.path.join(MODULE, "shaders", "include", "mxStdlib.hlsli")
OUT_DISPATCH = os.path.join(MODULE, "shaders", "include", "mxStdlibDispatch.hlsli")
OUT_TABLE = os.path.join(MODULE, "SlabCore", "src", "MaterialNodeImport.inc")

GENERATED_BY = "Plugins/Materials/tools/MaterialsNodeImport.py"

# Node definitions whose function the reference evaluates in f64 by a node rule instead (MaterialReference.cpp). They are
# imported all the same: the generated code calls them.
REFERENCE_F64 = {"smoothstep", "creatematrix", "transformmatrix"}

# (file relative to libraries/, function, GLSL text, replacement, reason). Applied to the GLSL source before translation.
PATCHES = [
    ("stdlib/genglsl/mx_normalmap.glsl", "mx_normalmap_vector2",
     "    result = normalize(value);",
     "    // Patched (Materials_Language_Reference.md §2.3): a perturbation that cancels gives the unperturbed normal, not NaN.\n"
     "    result = (dot(value, value) >= 1e-12) ? normalize(value) : normalize(N);",
     "normalmap is total: a zero-length perturbed normal returns the input normal"),
    ("stdlib/genglsl/mx_aastep.glsl", "mx_aastep",
     "    return smoothstep(threshold-afwidth, threshold+afwidth, value);",
     "    // Patched (Materials_Language_Reference.md §2.3): mx_smoothstep_float's boundary rule, so a zero footprint is a step\n"
     "    // (GLSL smoothstep with equal edges is undefined). Equal to MaterialX's for a non-zero footprint.\n"
     "    float low = threshold - afwidth;\n"
     "    float high = threshold + afwidth;\n"
     "    if (value >= high)\n"
     "        return 1.0;\n"
     "    if (value <= low)\n"
     "        return 0.0;\n"
     "    return smoothstep(low, high, value);",
     "a zero footprint (the reference, a constant coordinate) is a step by mx_smoothstep_float's rule"),
]

# mx_math.glsl's #define aliases, by target (resolved in place). mx_inverse has no HLSL intrinsic: an imported body may not use it.
ALIAS_TARGETS = {
    "mod": "mx_mod", "inverse": None, "inversesqrt": "rsqrt", "sin": "sin", "cos": "cos", "tan": "tan", "asin": "asin",
    "acos": "acos", "atan": "atan", "radians": "radians", "floatBitsToInt": "asint",
}

TYPE_MAP = {
    "vec2": "float2", "vec3": "float3", "vec4": "float4",
    "ivec2": "int2", "ivec3": "int3", "ivec4": "int4",
    "uvec2": "uint2", "uvec3": "uint3", "uvec4": "uint4",
    "bvec2": "bool2", "bvec3": "bool3", "bvec4": "bool4",
    "mat2": "float2x2", "mat3": "float3x3", "mat4": "float4x4",
}
SCALAR_TYPES = {"float", "int", "uint", "bool", "void"}
GLSL_TYPES = set(TYPE_MAP) | SCALAR_TYPES
MATRIX_TYPES = {"mat2", "mat3", "mat4"}
INTRINSIC_MAP = {
    "mix": "lerp", "fract": "frac", "mod": "mx_mod", "inversesqrt": "rsqrt", "floatBitsToInt": "asint", "floatBitsToUint": "asuint",
    "intBitsToFloat": "asfloat", "uintBitsToFloat": "asfloat",
}
UNSUPPORTED = {"inverse", "texture", "textureLod", "textureGrad", "dFdxFine", "dFdyFine", "fwidth", "greaterThan", "lessThan",
               "equal", "notEqual", "any", "all", "matrixCompMult", "outerProduct"}

# MaterialX types to GLSL parameter types, words in the dispatch and the C++ table's enumerator.
MTLX_TYPES = {
    "float": ("float", 1, "Float"), "integer": ("int", 1, "Integer"), "boolean": ("bool", 1, "Boolean"),
    "vector2": ("vec2", 2, "Vector2"), "vector3": ("vec3", 3, "Vector3"), "vector4": ("vec4", 4, "Vector4"),
    "color3": ("vec3", 3, "Color3"), "color4": ("vec4", 4, "Color4"),
    "matrix33": ("mat3", 9, "Matrix33"), "matrix44": ("mat4", 16, "Matrix44"),
}
GLSL_WORDS = {"float": 1, "int": 1, "uint": 1, "bool": 1, "vec2": 2, "vec3": 3, "vec4": 4, "mat3": 9, "mat4": 16}
GLSL_ENUM = {"float": "Float", "int": "Integer", "bool": "Boolean", "vec2": "Vector2", "vec3": "Vector3", "vec4": "Vector4",
             "mat3": "Matrix33", "mat4": "Matrix44"}


class ImportError_(Exception):
    pass


# --- Tokens ---

TOKEN_RE = re.compile(r"""
    (?P<comment>//[^\n]*|/\*.*?\*/)
  | (?P<pp>\#[^\n]*)
  | (?P<ws>\s+)
  | (?P<num>0[xX][0-9a-fA-F]+[uU]?|(?:\d+\.\d*|\.\d+)(?:[eE][+-]?\d+)?[fF]?|\d+[eE][+-]?\d+[fF]?|\d+[uU]?)
  | (?P<id>[A-Za-z_]\w*)
  | (?P<op><<=|>>=|\+\+|--|<<|>>|<=|>=|==|!=|&&|\|\||\+=|-=|\*=|/=|&=|\|=|\^=|%=|[-+*/%<>=!&|^~?:;,.(){}\[\]])
  | (?P<other>.)
""", re.VERBOSE | re.DOTALL)


class Tok:
    __slots__ = ("kind", "text")

    def __init__(self, kind, text):
        self.kind = kind
        self.text = text

    def sig(self):
        return self.kind not in ("ws", "comment")

    def __repr__(self):
        return "%s:%r" % (self.kind, self.text)


def tokenize(text, where):
    tokens = []
    pos = 0
    while pos < len(text):
        m = TOKEN_RE.match(text, pos)
        if not m:
            raise ImportError_("%s: cannot tokenize at %r" % (where, text[pos:pos + 40]))
        tokens.append(Tok(m.lastgroup, m.group()))
        pos = m.end()
    return tokens


def is_float_literal(t):
    return t.kind == "num" and not t.text.lower().startswith("0x") and ("." in t.text or "e" in t.text.lower())


def next_sig(tokens, i):
    i += 1
    while i < len(tokens) and not tokens[i].sig():
        i += 1
    return i


def prev_sig(tokens, i):
    i -= 1
    while i >= 0 and not tokens[i].sig():
        i -= 1
    return i


def match_close(tokens, i):
    """Index of the bracket closing tokens[i]."""
    pairs = {"(": ")", "{": "}", "[": "]"}
    open_, close = tokens[i].text, pairs[tokens[i].text]
    depth = 0
    for j in range(i, len(tokens)):
        if tokens[j].kind == "op":
            if tokens[j].text == open_:
                depth += 1
            elif tokens[j].text == close:
                depth -= 1
                if depth == 0:
                    return j
    raise ImportError_("unbalanced %s" % open_)


def split_args(tokens, open_index):
    """The arguments of the call whose '(' is tokens[open_index]: lists of token indices, split at top-level commas."""
    close = match_close(tokens, open_index)
    args, cur, depth = [], [], 0
    for j in range(open_index + 1, close):
        t = tokens[j]
        if t.kind == "op" and t.text in "([{":
            depth += 1
        elif t.kind == "op" and t.text in ")]}":
            depth -= 1
        if depth == 0 and t.kind == "op" and t.text == ",":
            args.append(cur)
            cur = []
        else:
            cur.append(j)
    if cur or args:
        args.append(cur)
    return args, close


# --- Source files and their top-level items ---

class Item:
    def __init__(self, kind, name, tokens, lead, path):
        self.kind = kind      # function, const, define, struct, include, other
        self.name = name
        self.tokens = tokens  # the item's own tokens (no leading trivia)
        self.lead = lead      # comments and whitespace before it
        self.path = path      # source file, relative to libraries/
        self.params = []      # functions: [(qualifier, glsl type, name)]
        self.ret = None
        self.signature = None  # functions: (name, (param types...)), unique per overload

    def refs(self):
        return {t.text for t in self.tokens if t.kind == "id"}


def parse_params(tokens, open_index):
    args, close = split_args(tokens, open_index)
    params = []
    for arg in args:
        words = [tokens[j].text for j in arg if tokens[j].sig()]
        if not words or words == ["void"]:
            continue
        qual = "in"
        while words and words[0] in ("in", "out", "inout", "const"):
            if words[0] in ("out", "inout"):
                qual = words[0]
            words = words[1:]
        if len(words) != 2 or words[0] not in GLSL_TYPES:
            raise ImportError_("unsupported parameter %r" % " ".join(words))
        params.append((qual, words[0], words[1]))
    return params, close


def parse_file(text, path):
    tokens = tokenize(text, path)
    items = []
    i = 0
    lead = []
    while i < len(tokens):
        t = tokens[i]
        if not t.sig():
            lead.append(t)
            i += 1
            continue
        if t.kind == "pp":
            m = re.match(r'#\s*include\s+"([^"]+)"', t.text)
            if m:
                items.append(Item("include", m.group(1), [t], lead, path))
            else:
                m = re.match(r"#\s*define\s+(\w+)\s*(.*?)\s*$", t.text)
                if m:
                    item = Item("define", m.group(1), [t], lead, path)
                    item.value = m.group(2)
                    items.append(item)
                else:
                    items.append(Item("other", None, [t], lead, path))
            lead = []
            i += 1
            continue
        if t.kind == "id" and t.text == "struct":
            j = next_sig(tokens, i)
            name = tokens[j].text
            while not (tokens[j].kind == "op" and tokens[j].text == "{"):
                j += 1
            j = match_close(tokens, j)
            while not (tokens[j].kind == "op" and tokens[j].text == ";"):
                j += 1
            items.append(Item("struct", name, tokens[i:j + 1], lead, path))
            lead = []
            i = j + 1
            continue
        # A declaration ends at ';' at depth 0; a function at the '}' closing the body after its parameter list.
        j = i
        paren_seen = None
        while True:
            u = tokens[j]
            if u.kind == "op" and u.text == "(" and paren_seen is None:
                paren_seen = j
                j = match_close(tokens, j) + 1
                continue
            if u.kind == "op" and u.text == "{" and paren_seen is not None:
                end = match_close(tokens, j)
                name_index = prev_sig(tokens, paren_seen)
                item = Item("function", tokens[name_index].text, tokens[i:end + 1], lead, path)
                head = [x.text for x in tokens[i:name_index] if x.sig()]
                item.ret = head[-1]
                rel_open = paren_seen - i
                try:
                    item.params, _ = parse_params(item.tokens, rel_open)
                except ImportError_ as e:
                    item.params, item.error = [], str(e)  # an error only if the function is imported
                item.signature = (item.name, tuple(p[1] for p in item.params))
                items.append(item)
                i = end + 1
                break
            if u.kind == "op" and u.text == ";":
                words = [x for x in tokens[i:j] if x.sig()]
                kind = "const" if words and words[0].text == "const" else "other"
                name = None
                for k, w in enumerate(words):
                    if w.kind == "op" and w.text == "=":
                        name = words[k - 1].text
                        break
                items.append(Item(kind, name, tokens[i:j + 1], lead, path))
                i = j + 1
                break
            if u.kind == "op" and u.text in "([":
                j = match_close(tokens, j) + 1
                continue
            j += 1
        lead = []
    return items, lead


class Library:
    def __init__(self, libraries_dir):
        self.root = libraries_dir
        self.files = {}  # path -> items
        self.patched = set()

    def read(self, rel):
        with open(os.path.join(self.root, rel), encoding="utf-8") as f:
            text = f.read().replace("\r\n", "\n")
        for (path, function, old, new, _reason) in PATCHES:
            if path == rel:
                count = text.count(old)
                if count != 1:
                    raise ImportError_("patch for %s in %s matches %d times (MaterialX changed: review the patch)" % (function, rel, count))
                text = text.replace(old, new)
                self.patched.add((path, function))
        return text

    def load(self, rel):
        if rel not in self.files:
            items, _ = parse_file(self.read(rel), rel)
            self.files[rel] = items
            for item in items:
                if item.kind == "include":
                    item.resolved = self.resolve(rel, item.name)
                    self.load(item.resolved)
        return self.files[rel]

    def resolve(self, including, name):
        lib = including.split("/")[0]
        candidates = [os.path.join(os.path.dirname(including), name), os.path.join(lib, "genglsl", name),
                      os.path.join("stdlib", "genglsl", name)]
        for c in candidates:
            c = os.path.normpath(c).replace("\\", "/")
            if os.path.exists(os.path.join(self.root, c)):
                return c
        raise ImportError_("%s: cannot resolve #include %r" % (including, name))


# --- The node table ---

def node_table(libraries_dir):
    """Primitive node definitions implemented by a genglsl function file: [(nodedef row, file, function)], sorted by name."""
    nodedefs, graphs, impls = mtlx_primitives.load(libraries_dir)
    import xml.etree.ElementTree as ET
    ports = {}
    for lib in mtlx_primitives.LIBRARIES:
        for path in mtlx_primitives.mtlx_files(os.path.join(libraries_dir, lib)):
            for nd in ET.parse(path).getroot().iter("nodedef"):
                ports[nd.get("name")] = ([(i.get("name"), i.get("type")) for i in nd.findall("input")],
                                         [(o.get("name"), o.get("type")) for o in nd.findall("output")])
    rows = []
    for nd in nodedefs.values():
        impl = mtlx_primitives.implementation_of(nd, nodedefs, graphs, impls)
        if mtlx_primitives.classify(nd, impl) != "primitive" or impl[0] != "function" or "generator-provided" in impl[1]:
            continue
        function, file_ = re.match(r"(\w+) \((.+)\)", impl[1]).groups()
        inputs, outputs = ports[nd["name"]]
        rel = "%s/genglsl/%s" % (nd["lib"], file_)
        rows.append({"nodedef": nd["name"], "node": nd["node"], "lib": nd["lib"], "file": rel, "function": function,
                     "inputs": inputs, "outputs": outputs})
    rows.sort(key=lambda r: r["nodedef"])
    return rows


# --- Translation ---

def mx_global_name(name):
    return name if name.startswith("mx_") else "mx_" + name


class Translator:
    def __init__(self, library, rows):
        self.lib = library
        self.rows = rows
        self.functions = {}   # name -> [items]
        self.globals = {}     # name -> item (const, define)
        self.order = []       # files in include order
        self.aliases = {}     # mx_sin -> sin
        self.gradients = {}   # function signature -> {param index: (ddx name, ddy name)}

    def collect(self):
        seen = set()

        def visit(rel):
            if rel in seen:
                return
            seen.add(rel)
            for item in self.lib.load(rel):
                if item.kind == "include":
                    visit(item.resolved)
            self.order.append(rel)

        # MaterialX's generator includes mx_math.glsl in every shader; node files use it without an #include.
        visit("stdlib/genglsl/lib/mx_math.glsl")
        for row in self.rows:
            visit(row["file"])
        for rel in self.order:
            for item in self.lib.files[rel]:
                if item.kind == "function":
                    self.functions.setdefault(item.name, []).append(item)
                elif item.kind == "define":
                    if re.fullmatch(r"\w+", item.value or "") and not re.fullmatch(r"\d.*", item.value):
                        self.aliases[item.name] = item.value
                    else:
                        self.globals.setdefault(item.name, item)  # the first definition (mx_math.glsl's), as GLSL keeps it
                elif item.kind == "const":
                    self.globals.setdefault(item.name, item)

    def reachable(self):
        work = [row["function"] for row in self.rows]
        for name in work:
            if name not in self.functions:
                raise ImportError_("function %s not found in its sources" % name)
        used_functions, used_globals = set(), set()
        while work:
            name = work.pop()
            if name in used_functions:
                continue
            used_functions.add(name)
            for item in self.functions[name]:
                if getattr(item, "error", None):
                    raise ImportError_("%s: %s" % (name, item.error))
                for ref in item.refs():
                    ref = self.aliases.get(ref, ref)
                    if ref in self.functions and ref not in used_functions:
                        work.append(ref)
                    elif ref in self.globals and ref not in used_globals:
                        used_globals.add(ref)
                        for gref in self.globals[ref].refs():
                            if gref in self.functions:
                                work.append(gref)
        return used_functions, used_globals

    # Token rewrites of one function or constant.
    def rewrite(self, item, local_types):
        toks = [Tok(t.kind, t.text) for t in item.tokens]
        # Aliases and renames.
        for k, t in enumerate(toks):
            if t.kind != "id":
                continue
            if t.text in self.aliases:
                target = self.aliases[t.text]
                if ALIAS_TARGETS.get(target, target) is None:
                    raise ImportError_("%s uses %s (%s): no HLSL form" % (item.name, t.text, target))
                t.text = target
            if t.text in UNSUPPORTED:
                raise ImportError_("%s uses %s: not supported by the import" % (item.name, t.text))
            if t.text in self.globals:
                t.text = mx_global_name(t.text)
        # atan(y, x) -> atan2(y, x)
        for k, t in enumerate(toks):
            if t.kind == "id" and t.text == "atan":
                o = next_sig(toks, k)
                args, _ = split_args(toks, o)
                if len(args) == 2:
                    t.text = "atan2"
        # Matrix products: A * B with a matrix operand -> mul(B, A). Operands must be single identifiers.
        k = 0
        while k < len(toks):
            t = toks[k]
            if t.kind == "op" and t.text in ("*", "*="):
                a, b = prev_sig(toks, k), next_sig(toks, k)
                ta = local_types.get(toks[a].text) if toks[a].kind == "id" else None
                tb = local_types.get(toks[b].text) if toks[b].kind == "id" else None
                if (ta in MATRIX_TYPES) or (tb in MATRIX_TYPES):
                    if t.text == "*=":
                        raise ImportError_("%s: matrix *= is not supported" % item.name)
                    before, after = prev_sig(toks, a), next_sig(toks, b)
                    ok_before = before < 0 or (toks[before].kind == "op" and toks[before].text in ("(", ",", "=", "return"))
                    ok_before = ok_before or (toks[before].kind == "id" and toks[before].text == "return")
                    ok_after = toks[after].kind == "op" and toks[after].text in (")", ",", ";")
                    if not (ok_before and ok_after):
                        raise ImportError_("%s: a matrix product whose operands are not plain names" % item.name)
                    new = [Tok("id", "mul"), Tok("op", "("), Tok("id", toks[b].text), Tok("op", ","), Tok("ws", " "),
                           Tok("id", toks[a].text), Tok("op", ")")]
                    toks[a:b + 1] = new
                    k = a + len(new)
                    continue
            k += 1
        # Types, intrinsics, int() casts.
        for k, t in enumerate(toks):
            if t.kind == "id":
                if t.text in TYPE_MAP:
                    t.text = TYPE_MAP[t.text]
                elif t.text in INTRINSIC_MAP and next_sig(toks, k) < len(toks) and toks[next_sig(toks, k)].text == "(":
                    t.text = INTRINSIC_MAP[t.text]
                elif t.text == "int" and next_sig(toks, k) < len(toks) and toks[next_sig(toks, k)].text == "(":
                    t.text = "mx_int"
            elif is_float_literal(t) and not t.text.lower().endswith("f"):
                t.text += "f"
        # A vector constructor of one scalar splats in GLSL; HLSL has no such constructor. A cast splats in HLSL and calls the
        # explicit splat constructor in C++: vec3(x) -> ((float3)(x)).
        k = 0
        while k < len(toks):
            t = toks[k]
            o = next_sig(toks, k)
            if t.kind == "id" and re.fullmatch(r"(float|int|uint|bool)[234]", t.text) and o < len(toks) and toks[o].text == "(":
                args, close = split_args(toks, o)
                if len(args) == 1:
                    if t.text.startswith("bool"):
                        raise ImportError_("%s: bool vector splat" % item.name)
                    toks[k:o + 1] = [Tok("op", "("), Tok("op", "("), Tok("id", t.text), Tok("op", ")"), Tok("op", "(")]
                    close += 5 - (o + 1 - k)
                    toks.insert(close + 1, Tok("op", ")"))
            k += 1
        toks = self.rewrite_swizzles(item, toks)
        return toks

    def rewrite_swizzles(self, item, toks):
        out = []
        k = 0
        while k < len(toks):
            t = toks[k]
            if t.kind == "op" and t.text == "." and k + 1 < len(toks) and toks[k + 1].kind == "id":
                swz = toks[k + 1].text
                if re.fullmatch(r"[xyzw]{1,4}|[rgba]{1,4}", swz):
                    swz = swz.translate(str.maketrans("rgba", "xyzw"))
                    if len(swz) == 1:
                        out.append(t)
                        out.append(Tok("id", swz))
                        k += 2
                        continue
                    # A multi-component swizzle of a plain name.
                    base_index = len(out) - 1
                    while base_index >= 0 and not out[base_index].sig():
                        base_index -= 1
                    base = out[base_index]
                    before = base_index - 1
                    while before >= 0 and not out[before].sig():
                        before -= 1
                    if base.kind != "id" or (before >= 0 and out[before].kind == "op" and out[before].text == "."):
                        raise ImportError_("%s: swizzle .%s of an expression" % (item.name, toks[k + 1].text))
                    after = next_sig(toks, k + 1)
                    if after < len(toks) and toks[after].kind == "op" and toks[after].text == "=":
                        # Assignment: v.xyz = e;  ->  { float3 mx_swz = e; v.x = mx_swz.x; ... }
                        end = after
                        depth = 0
                        while True:
                            end += 1
                            u = toks[end]
                            if u.kind == "op" and u.text in "([{":
                                depth += 1
                            elif u.kind == "op" and u.text in ")]}":
                                depth -= 1
                            elif depth == 0 and u.kind == "op" and u.text == ";":
                                break
                        rhs = self.rewrite_swizzles(item, toks[after + 1:end])
                        name = base.text
                        del out[base_index:]
                        out.append(Tok("op", "{"))
                        out.append(Tok("ws", " "))
                        out.append(Tok("id", "float%d mx_swz =" % len(swz)))
                        out.extend(rhs)
                        out.append(Tok("op", ";"))
                        for c in swz:
                            out.append(Tok("id", " %s.%s = mx_swz.%s;" % (name, c, c)))
                        out.append(Tok("ws", " "))
                        out.append(Tok("op", "}"))
                        k = end + 1
                        continue
                    if after < len(toks) and toks[after].kind == "op" and toks[after].text in ("+=", "-=", "*=", "/=", "++", "--"):
                        raise ImportError_("%s: compound assignment to a swizzle" % item.name)
                    name = base.text
                    del out[base_index:]
                    out.append(Tok("id", "float%d(%s)" % (len(swz), ", ".join("%s.%s" % (name, c) for c in swz))))
                    k += 2
                    continue
            out.append(t)
            k += 1
        return out

    def types_of(self, item):
        """Declared types of the function's parameters and locals (GLSL names)."""
        types = {}
        for _, ty, name in item.params:
            types[name] = ty
        toks = [t for t in item.tokens if t.sig()]
        for k in range(len(toks) - 1):
            if toks[k].kind == "id" and toks[k].text in GLSL_TYPES and toks[k + 1].kind == "id":
                types[toks[k + 1].text] = toks[k].text
        for name in self.globals:
            g = self.globals[name]
            if g.kind == "const":
                words = [t.text for t in g.tokens if t.sig()]
                types[name] = words[1]
        return types

    # Screen-gradient parameters (dFdx/dFdy), propagated from mx_aastep to its callers.
    def gradient_pass(self, used):
        changed = True
        grads = {}  # function name -> {param name: True}
        while changed:
            changed = False
            for name in used:
                for item in self.functions[name]:
                    pnames = [p[2] for p in item.params]
                    toks = item.tokens
                    for k, t in enumerate(toks):
                        if t.kind != "id":
                            continue
                        if t.text in ("dFdx", "dFdy"):
                            args, _ = split_args(toks, next_sig(toks, k))
                            words = [toks[j].text for j in args[0] if toks[j].sig()]
                            if len(words) != 1 or words[0] not in pnames:
                                raise ImportError_("%s: %s of an expression that is not a parameter" % (name, t.text))
                            if not grads.setdefault(name, {}).get(words[0]):
                                grads[name][words[0]] = True
                                changed = True
                        elif t.text in grads and t.text != name and next_sig(toks, k) < len(toks) and toks[next_sig(toks, k)].text == "(":
                            callee = self.functions[t.text][0]
                            args, _ = split_args(toks, next_sig(toks, k))
                            for pi, p in enumerate(callee.params):
                                if p[2] in grads[t.text]:
                                    words = [toks[j].text for j in args[pi] if toks[j].sig()]
                                    if not words or words[0] not in pnames or not (len(words) == 1 or (len(words) == 3 and words[1] == ".")):
                                        raise ImportError_("%s passes %s to %s's gradient input %s" % (name, " ".join(words), t.text, p[2]))
                                    if not grads.setdefault(name, {}).get(words[0]):
                                        grads[name][words[0]] = True
                                        changed = True
        return grads

    def apply_gradients(self, item, toks, grads):
        """Adds the gradient parameters to the item's (translated) tokens and passes them at calls; dFdx(e) to e_ddx."""
        mine = grads.get(item.name, {})
        out = list(toks)
        # Calls first (argument lists), then the dFdx rewrite, then the parameter list.
        k = 0
        while k < len(out):
            t = out[k]
            if t.kind == "id" and t.text in ("dFdx", "dFdy"):
                o = next_sig(out, k)
                args, close = split_args(out, o)
                arg = [out[j].text for j in args[0] if out[j].sig()][0]
                out[k:close + 1] = [Tok("id", arg + ("_ddx" if t.text == "dFdx" else "_ddy"))]
            elif t.kind == "id" and t.text in grads and t.text != item.name and next_sig(out, k) < len(out) and out[next_sig(out, k)].text == "(":
                callee = self.functions[t.text][0]
                o = next_sig(out, k)
                args, close = split_args(out, o)
                pieces = []
                for pi, p in enumerate(callee.params):
                    text = "".join(out[j].text for j in args[pi])
                    pieces.append(text)
                    if p[2] in grads[t.text]:
                        words = [out[j].text for j in args[pi] if out[j].sig()]
                        swz = "".join(words[1:])
                        pieces.append(" %s_ddx%s" % (words[0], swz))
                        pieces.append(" %s_ddy%s" % (words[0], swz))
                out[o + 1:close] = [Tok("id", ",".join(pieces))]
            k += 1
        if mine:
            # The parameter list: after each differentiated parameter, its two gradients.
            o = next(j for j, t in enumerate(out) if t.kind == "op" and t.text == "(")
            args, close = split_args(out, o)
            pieces = []
            for pi, p in enumerate(item.params):
                text = "".join(out[j].text for j in args[pi])
                pieces.append(text)
                if p[2] in mine:
                    ty = TYPE_MAP.get(p[1], p[1])
                    pieces.append(" %s %s_ddx" % (ty, p[2]))
                    pieces.append(" %s %s_ddy" % (ty, p[2]))
            out[o + 1:close] = [Tok("id", ",".join(pieces))]
        return out

    def finish_function(self, toks):
        """Parameter qualifiers to MX_OUT/MX_INOUT; MX_INLINE before the definition."""
        out = []
        o = next(j for j, t in enumerate(toks) if t.kind == "op" and t.text == "(")
        close = match_close(toks, o)
        k = 0
        while k < len(toks):
            t = toks[k]
            if o < k < close and t.kind == "id" and t.text in ("out", "inout", "in"):
                ty_index = next_sig(toks, k)
                if t.text == "in":
                    k = ty_index
                    continue
                out.append(Tok("id", "MX_%s(%s)" % (t.text.upper(), toks[ty_index].text)))
                k = ty_index + 1
                continue
            out.append(t)
            k += 1
        return [Tok("id", "MX_INLINE"), Tok("ws", " ")] + out

    def translate(self):
        self.collect()
        used_functions, used_globals = self.reachable()
        grads = self.gradient_pass(used_functions)
        self.gradients = grads
        sections = []
        defined = set()
        for rel in self.order:
            body = []
            for item in self.lib.files[rel]:
                if item.kind == "function" and item.name in used_functions:
                    toks = self.rewrite(item, self.types_of(item))
                    toks = self.finish_function(toks)
                    toks = self.apply_gradients(item, toks, grads)
                    # Definition before use (GLSL's order, which a patch could break).
                    for ref in item.refs():
                        ref = self.aliases.get(ref, ref)
                        if ref in self.functions and ref in used_functions and ref not in defined and ref != item.name:
                            raise ImportError_("%s calls %s before its definition" % (item.name, ref))
                    defined.add(item.name)
                    body.append((item, "".join(t.text for t in toks)))
                elif item.kind == "const" and item.name in used_globals and self.globals[item.name] is item:
                    toks = self.rewrite(item, {})
                    text = "".join(t.text for t in toks)
                    text = re.sub(r"^const\s+", "MX_STATIC_CONST ", text)
                    body.append((item, text))
                elif item.kind == "define" and item.name in used_globals and self.globals[item.name] is item:
                    value = item.value
                    if not re.fullmatch(r"[0-9.]+(e-?\d+)?", value):
                        raise ImportError_("#define %s %s: only numeric constants are imported" % (item.name, value))
                    if "." not in value and "e" not in value:
                        raise ImportError_("#define %s %s: integer constants are not expected" % (item.name, value))
                    body.append((item, "MX_STATIC_CONST float %s = %sf;" % (mx_global_name(item.name), value)))
            if body:
                sections.append((rel, body))
        return sections


# --- Output ---

def leading_comment(lead):
    """The comments directly before an item, with blank lines collapsed."""
    text = "".join(t.text for t in lead)
    lines = [l.rstrip() for l in text.split("\n")]
    # Keep only the comment lines nearest the item (after the last blank line that precedes a comment).
    while lines and not lines[0].strip():
        lines.pop(0)
    while lines and not lines[-1].strip():
        lines.pop()
    return "\n".join(lines)


def license_comment(items_lead_first):
    for t in items_lead_first:
        if t.kind == "comment" and "Copyright" in t.text:
            return t.text
    return None


def glsl_to_hlsl_type(ty):
    return TYPE_MAP.get(ty, ty)


def function_params(translator, row):
    """[(role, nodedef port name, glsl name, glsl type)] of the row's function after the gradient rewrite."""
    items = translator.functions[row["function"]]
    if len(items) != 1:
        raise ImportError_("%s is overloaded" % row["function"])
    item = items[0]
    ins = [p for p in item.params if p[0] == "in"]
    outs = [p for p in item.params if p[0] != "in"]
    if len(ins) != len(row["inputs"]) or len(outs) != len(row["outputs"]) or any(p[0] == "inout" for p in outs):
        raise ImportError_("%s: %d inputs and %d outputs, %s has %d and %d" % (row["function"], len(ins), len(outs), row["nodedef"],
                                                                            len(row["inputs"]), len(row["outputs"])))
    if item.params[:len(ins)] != ins:
        raise ImportError_("%s: outputs before inputs" % row["function"])
    grads = translator.gradients.get(item.name, {})
    result = []
    for (port, mtype), p in zip(row["inputs"], ins):
        if MTLX_TYPES[mtype][0] != p[1]:
            raise ImportError_("%s input %s: %s, function parameter %s is %s" % (row["nodedef"], port, mtype, p[2], p[1]))
        result.append(("Input", port, p[2], p[1]))
        if p[2] in grads:
            result.append(("GradientX", port, p[2] + "_ddx", p[1]))
            result.append(("GradientY", port, p[2] + "_ddy", p[1]))
    for (port, mtype), p in zip(row["outputs"], outs):
        if MTLX_TYPES[mtype][0] != p[1]:
            raise ImportError_("%s output %s: %s, function parameter %s is %s" % (row["nodedef"], port, mtype, p[2], p[1]))
        result.append(("Output", port, p[2], p[1]))
    return result


def c_string(s):
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'


def write_library(translator, sections, rows, mtlx_version):
    w = []
    a = w.append
    a("// Generated by %s from ThirdParty/MaterialX/libraries (MaterialX %s): the genglsl" % (GENERATED_BY, mtlx_version))
    a("// function bodies of the primitive value nodes and the helpers they reach, translated to HLSL. Do not edit by hand: rerun")
    a("// the script after a MaterialX pin change. MaterialsNodeImportCheck fails while this file differs from the script's output.")
    a("// Plan: docs/material/Materials_Overhaul_Plan.md §4.3; rules: Materials_Language_Reference.md §2.5, §3.7;")
    a("// the import: Materials_Language_Primitives.md \"MaterialsNodeImport\".")
    a("//")
    a("// One text, two languages. HLSL includes it as MaterialsShaders/include/mxStdlib.hlsli. C++ (SlabCore's")
    a("// MaterialNodeImport.cpp) includes it after MaterialHlslTypes.h, which supplies HLSL's vector types, intrinsics and the MX_")
    a("// macros, and gets the float32 CPU twins of the same functions.")
    a("//")
    a("// Each node definition's function takes the definition's inputs in order, then its outputs as out parameters; an input")
    a("// whose screen gradients the body needs (texcoord of splitlr and splittb) is followed by <name>_ddx and <name>_ddy.")
    a("// Node definition, function and signature:")
    a("//")
    for row in rows:
        params = function_params(translator, row)
        sig = ", ".join(("out " if r == "Output" else "") + "%s %s" % (glsl_to_hlsl_type(t), n) for r, _, n, t in params)
        a("//   %-40s %s(%s)" % (row["nodedef"], row["function"], sig))
    a("")
    a("#ifndef MX_STDLIB_HLSLI")
    a("#define MX_STDLIB_HLSLI")
    a("")
    a("#ifdef __cplusplus")
    a("namespace slab::mg::mx {")
    a("#else")
    a("#define MX_OUT(T) out T")
    a("#define MX_INOUT(T) inout T")
    a("#define MX_INLINE")
    a("#define MX_STATIC_CONST static const")
    a("")
    a("// Float to int as D3D converts (NaN to 0, out of range clamped): GLSL leaves it undefined; the C++ twin follows D3D.")
    a("int mx_int(float x) { return int(x); }")
    a("int mx_int(int x) { return x; }")
    a("int mx_int(uint x) { return int(x); }")
    a("#endif")
    a("")
    a("// GLSL mod: x - y * floor(x / y), the sign of y. Never HLSL fmod, which truncates (Materials_Language_Reference.md §2.3).")
    a("MX_INLINE float mx_mod(float x, float y) { return x - y * floor(x / y); }")
    a("MX_INLINE float2 mx_mod(float2 x, float2 y) { return x - y * floor(x / y); }")
    a("MX_INLINE float3 mx_mod(float3 x, float3 y) { return x - y * floor(x / y); }")
    a("MX_INLINE float4 mx_mod(float4 x, float4 y) { return x - y * floor(x / y); }")
    for rel, body in sections:
        a("")
        a("// " + "-" * 4 + " " + rel + " " + "-" * max(4, 110 - len(rel)))
        first_lead = body[0][0].lead if body else []
        file_items = translator.lib.files[rel]
        lic = license_comment(file_items[0].lead if file_items else [])
        if lic:
            a("")
            a(lic.strip())
        for item, text in body:
            a("")
            lead = leading_comment(item.lead)
            if lead and "Copyright" not in lead:
                a(lead)
            a(text)
    a("")
    a("#ifdef __cplusplus")
    a("} // namespace slab::mg::mx")
    a("#endif")
    a("")
    a("#endif // MX_STDLIB_HLSLI")
    return "\n".join(w) + "\n"


def unpack(ty, word, var):
    """Statements reading parameter var of GLSL type ty from w[word...]."""
    h = glsl_to_hlsl_type(ty)
    n = GLSL_WORDS[ty]
    if ty == "int":
        return "%s %s = asint(w[%d]);" % (h, var, word)
    if ty == "bool":
        return "%s %s = w[%d] != 0u;" % (h, var, word)
    if ty == "uint":
        return "%s %s = w[%d];" % (h, var, word)
    return "%s %s = %s(%s);" % (h, var, h, ", ".join("asfloat(w[%d])" % (word + i) for i in range(n)))


def pack(ty, word, var):
    n = GLSL_WORDS[ty]
    if ty == "int":
        return ["o[%d] = asuint(%s);" % (word, var)]
    if ty == "bool":
        return ["o[%d] = %s ? 1u : 0u;" % (word, var)]
    if ty == "float":
        return ["o[%d] = asuint(%s);" % (word, var)]
    if ty in ("vec2", "vec3", "vec4"):
        return ["o[%d] = asuint(%s.%s);" % (word + i, var, "xyzw"[i]) for i in range(n)]
    size = 3 if ty == "mat3" else 4
    return ["o[%d] = asuint(%s[%d][%d]);" % (word + r * size + c, var, r, c) for r in range(size) for c in range(size)]


def words_of(params, role_in):
    return sum(GLSL_WORDS[t] for r, _, _, t in params if (r != "Output") == role_in)


def write_dispatch(translator, rows, mtlx_version):
    all_params = [function_params(translator, row) for row in rows]
    max_in = max(words_of(p, True) for p in all_params)
    max_out = max(words_of(p, False) for p in all_params)
    w = []
    a = w.append
    a("// Generated by %s (MaterialX %s). Do not edit by hand." % (GENERATED_BY, mtlx_version))
    a("//")
    a("// mx_stdlib_dispatch(fn, w, o) calls imported function `fn` (its row in SlabCore's MaterialNodeImport.inc, the order of")
    a("// mxStdlib.hlsli's table) on packed 32-bit words: its inputs (and gradient inputs) in order from w, its outputs in")
    a("// order to o. Floats are their bits, integers two's complement, booleans 0 or 1, matrices row by row. Returns false for")
    a("// an unknown index. The f64 reference calls the C++ twins through it (SlabCore's EvaluateImported) and the WARP test")
    a("// the HLSL; compiled code calls the functions directly. Include mxStdlib.hlsli first.")
    a("")
    a("#ifndef MX_STDLIB_DISPATCH_HLSLI")
    a("#define MX_STDLIB_DISPATCH_HLSLI")
    a("")
    a("#define MX_STDLIB_FUNCTION_COUNT %du" % len(rows))
    a("#define MX_STDLIB_MAX_IN_WORDS %d" % max_in)
    a("#define MX_STDLIB_MAX_OUT_WORDS %d" % max_out)
    a("")
    a("#ifdef __cplusplus")
    a("namespace slab::mg::mx {")
    a("#define MX_DISPATCH_IN const uint* w")
    a("#define MX_DISPATCH_OUT uint* o")
    a("#else")
    a("#define MX_DISPATCH_IN uint w[MX_STDLIB_MAX_IN_WORDS]")
    a("#define MX_DISPATCH_OUT out uint o[MX_STDLIB_MAX_OUT_WORDS]")
    a("#endif")
    a("")
    a("MX_INLINE bool mx_stdlib_dispatch(uint fn, MX_DISPATCH_IN, MX_DISPATCH_OUT)")
    a("{")
    a("    switch (fn)")
    a("    {")
    for index, (row, params) in enumerate(zip(rows, all_params)):
        a("    case %du: // %s" % (index, row["nodedef"]))
        a("    {")
        word = 0
        args = []
        for k, (role, _, _, ty) in enumerate(params):
            if role == "Output":
                continue
            a("        " + unpack(ty, word, "a%d" % k))
            args.append("a%d" % k)
            word += GLSL_WORDS[ty]
        outs = []
        for k, (role, _, _, ty) in enumerate(params):
            if role != "Output":
                continue
            h = glsl_to_hlsl_type(ty)
            a("        %s r%d;" % (h, k))
            args.append("r%d" % k)
            outs.append((k, ty))
        a("        %s(%s);" % (row["function"], ", ".join(args)))
        word = 0
        for k, ty in outs:
            for line in pack(ty, word, "r%d" % k):
                a("        " + line)
            word += GLSL_WORDS[ty]
        a("        return true;")
        a("    }")
    a("    default:")
    a("        return false;")
    a("    }")
    a("}")
    a("")
    a("#undef MX_DISPATCH_IN")
    a("#undef MX_DISPATCH_OUT")
    a("#ifdef __cplusplus")
    a("} // namespace slab::mg::mx")
    a("#endif")
    a("")
    a("#endif // MX_STDLIB_DISPATCH_HLSLI")
    return "\n".join(w) + "\n"


def write_table(translator, rows, mtlx_version):
    w = []
    a = w.append
    a("// Generated by %s from ThirdParty/MaterialX/libraries (MaterialX %s). Do not edit by hand:" % (GENERATED_BY, mtlx_version))
    a("// rerun the script after a MaterialX pin change. Included by MaterialNodeImport.cpp only. Row i is mx_stdlib_dispatch's")
    a("// index i (shaders/include/mxStdlibDispatch.hlsli).")
    a("")
    a("namespace slab::mg::generated {")
    a("")
    a("\tinline constexpr ImportedParam kImportedParams[] = {")
    first = 0
    spans = []
    for row in rows:
        params = function_params(translator, row)
        for role, port, name, ty in params:
            a("\t\t{ %s, %s, ImportedType::%s, ImportedRole::%s }," % (c_string(port), c_string(name), GLSL_ENUM[ty], role))
        spans.append((first, len(params), words_of(params, True), words_of(params, False)))
        first += len(params)
    a("\t};")
    a("")
    a("\tinline constexpr ImportedFunction kImportedFunctions[] = {")
    for row, (f, n, win, wout) in zip(rows, spans):
        a("\t\t{ %s, %s, %s, %s, %d, %d, %d, %d, %s }," % (c_string(row["nodedef"]), c_string(row["node"]), c_string(row["function"]),
                                                       c_string(row["file"]), f, n, win, wout,
                                                       "true" if row["node"] in REFERENCE_F64 else "false"))
    a("\t};")
    a("")
    a("} // namespace slab::mg::generated")
    return "\n".join(w) + "\n"


def mtlx_version_of(libraries_dir):
    """The release (1.39.6) from the submodule's CMakeLists.txt, else the libraries' document version."""
    cmake = os.path.join(libraries_dir, "..", "CMakeLists.txt")
    if os.path.exists(cmake):
        with open(cmake, encoding="utf-8") as f:
            text = f.read()
        parts = [re.search(r"set\(MATERIALX_%s_VERSION (\d+)\)" % k, text) for k in ("MAJOR", "MINOR", "BUILD")]
        if all(parts):
            return ".".join(m.group(1) for m in parts)
    import xml.etree.ElementTree as ET
    root = ET.parse(os.path.join(libraries_dir, "stdlib", "stdlib_defs.mtlx")).getroot()
    return root.get("version", "?")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--libraries", default=mtlx_primitives.DEFAULT_LIBRARIES)
    parser.add_argument("--check", action="store_true", help="compare with the checked-in files instead of writing them")
    args = parser.parse_args()
    libraries = os.path.normpath(args.libraries)
    version = mtlx_version_of(libraries)
    try:
        rows = node_table(libraries)
        library = Library(libraries)
        translator = Translator(library, rows)
        sections = translator.translate()
        for (path, function, _old, _new, _reason) in PATCHES:
            if (path, function) not in library.patched:
                raise ImportError_("patch for %s in %s was not applied: the file is no longer imported" % (function, path))
        outputs = {
            OUT_LIBRARY: write_library(translator, sections, rows, version),
            OUT_DISPATCH: write_dispatch(translator, rows, version),
            OUT_TABLE: write_table(translator, rows, version),
        }
    except ImportError_ as e:
        print("MaterialsNodeImport: " + str(e), file=sys.stderr)
        return 2
    stale = []
    for path, text in outputs.items():
        current = None
        if os.path.exists(path):
            with open(path, encoding="utf-8", newline="") as f:
                current = f.read().replace("\r\n", "\n")
        if current != text:
            stale.append(path)
            if not args.check:
                with open(path, "w", encoding="utf-8", newline="\n") as f:
                    f.write(text)
    if args.check:
        if stale:
            for path in stale:
                print("MaterialsNodeImport: %s differs from the tool's output (rerun %s)" % (path, GENERATED_BY), file=sys.stderr)
            return 1
        print("MaterialsNodeImport: %d node definitions, outputs up to date" % len(rows))
        return 0
    print("MaterialsNodeImport: %d node definitions; wrote %d of %d files" % (len(rows), len(stale), len(outputs)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
