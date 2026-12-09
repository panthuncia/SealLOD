#ifndef MATERIALS_MATERIAL_PROGRAM_HLSLI
#define MATERIALS_MATERIAL_PROGRAM_HLSLI

// What generated material programs build on (Materials_Overhaul_Plan.md §5.1, §5.2; docs/material/Materials_Codegen.md). A
// program's file (MaterialsPrograms/p_<key>.hlsli, written by the module's program-source registry from SlabCore's
// GenerateProgramHlsl) includes this. It holds:
//   - the instance row (§5.2) and the in-register closure of the normal form (MaterialsClosure; Materials_Normal_Form.md);
//   - the numeric rules of Materials_Language_Reference.md §2.3 as functions, so a node rule is one call;
//   - reads of the instance's constant block, binding span and dynamic records, through the host interface below.
//
// The includer defines the slab table loaders (slabTables.hlsli: SLAB_TABLE_GGX, _FON, _AVERAGE, _FUZZ) as every slab consumer
// does; a fuzz leaf's normal-incidence transmittance reads the fuzz table (as slabCoverFuzz.hlsli Transmission does).
//
// The host implements (MaterialsHost/materials_program_host.hlsli), after this file's types:
//
//   struct MaterialsHostSample           what the host fetched for one sample (opaque to programs)
//   struct MaterialsHostKernelInput      what a consumer hands the kernel (a pixel, a hit; opaque)
//   MaterialsHostSample MaterialsHostFetch(MaterialsHostKernelInput input, MaterialsInstanceRow row, uint requirements)
//                                        fetches what the requirement mask (MATERIALS_REQUIRE_*) names and nothing else
//   uint4 MaterialsHostLoadConstantRow(uint byteOffset)   16 bytes of the constant pool (byteOffset a multiple of 16)
//   MaterialBindingSpanEntry MaterialsHostLoadSpanEntry(uint index)   an entry of the binding span pool
//   bool MaterialsHostLoadDynamicRow(MaterialsHostSample s, uint constantClass, uint byteOffset, out uint4 row)
//                                        16 bytes of the sample's per-frame (MATERIALS_CONSTANT_PER_FRAME) or per-instance
//                                        (MATERIALS_CONSTANT_PER_INSTANCE) record; false when it has none (the default is used)
//   bool MaterialsHostInput(MaterialsHostSample s, uint source, uint id, uint slot, out float4 value, out float4 ddx,
//       out float4 ddy)                  an external value: source MATERIALS_INPUT_*, id the FNV-1a 32 hash of its name, slot
//                                        its index in the program's input table; leading components of value are used; the
//                                        gradients are read only for seeds; false: no value for this sample (the default)
//   float4x4 MaterialsHostSpaceMatrix(MaterialsHostSample s, uint id, uint slot)   a space matrix, row-major, row vectors
//                                        ("matrix.object_to_world", "matrix.model_to_world" by FNV-1a 32)
//   float4 MaterialsHostSampleRole(MaterialsHostSample s, MaterialBindingSpanEntry entry, uint role, uint sampleId, float2 uv,
//       float2 ddx, float2 ddy)          a texture sample of a binding role, D3D texture space, explicit gradients
//   bool MaterialsHostFieldSurface(MaterialsHostSample s, uint id, uint slot, out MaterialsClosure closure)
//                                        a surface-valued external (a field surface) as one closure; false: the default surface
//
// Program namespaces define (see a generated file's header): kRequirements*, kClosureCount, kSplitCount, kMergeCount, the
// static split kinds and closure paths, struct Surface, EvaluateSurface, EvaluateSurfaceLite, EvaluateCoverage,
// EvaluateDisplacement, EvaluateOcclusion and EvaluateBlend.

#include "MaterialsShaders/include/slabBindingSpan.hlsli"
#include "MaterialsShaders/include/slabTables.hlsli"
#include "MaterialsShaders/include/mxStdlib.hlsli"

// Requirement bits (SlabCore MaterialProviders.h RequirementBits).
#define MATERIALS_REQUIRE_POSITION 0x1u
#define MATERIALS_REQUIRE_NORMAL 0x2u
#define MATERIALS_REQUIRE_TANGENT 0x4u
#define MATERIALS_REQUIRE_TEXCOORD 0x8u
#define MATERIALS_REQUIRE_COLOR 0x10u
#define MATERIALS_REQUIRE_VIEW 0x20u
#define MATERIALS_REQUIRE_VIEW_TANGENT 0x40u
#define MATERIALS_REQUIRE_TIME 0x80u
#define MATERIALS_REQUIRE_INSTANCE 0x100u
#define MATERIALS_REQUIRE_SCREEN 0x200u
#define MATERIALS_REQUIRE_GRADIENTS 0x400u

// MaterialsHostInput sources (SlabCore MaterialHlsl.h HlslInputSource).
#define MATERIALS_INPUT_HOST 0u
#define MATERIALS_INPUT_STREAM 1u
#define MATERIALS_INPUT_VIEW 2u

// Slot classes of the dynamic records (SlabCore MaterialProgram.h ConstantClass).
#define MATERIALS_CONSTANT_PER_FRAME 1u
#define MATERIALS_CONSTANT_PER_INSTANCE 2u

// Closure flags.
#define MATERIALS_CLOSURE_MEDIUM 0x1u
#define MATERIALS_CLOSURE_GLINT 0x2u

// A span entry's address-mode bits (packedRole 24-25, Materials/MaterialInstanceData.h): MaterialX's "constant" mode per axis,
// where a coordinate outside [0, 1] reads the image node's default (the sampler cannot express it).
#define MATERIALS_SPAN_CONSTANT_U 0x01000000u
#define MATERIALS_SPAN_CONSTANT_V 0x02000000u

// MaterialsHostSampleRole's sampleId for a sample a custom node's function takes (not one of the program's samples).
#define MATERIALS_SAMPLE_CUSTOM 0xFFFFFFFFu

// A fuzz lobe below this LTC aInv is absent (slabClosureFuzz.hlsli SLAB_FUZZ_MIN_AINV, slabCoverFuzz.hlsli Transmission).
#define MATERIALS_FUZZ_MIN_AINV 1.0e-4f

// Split kinds (SlabCore SlabNormalForm.h SplitKind).
#define MATERIALS_SPLIT_MIX 0u
#define MATERIALS_SPLIT_LAYER 1u

// A material instance row (plan §5.2; Materials/MaterialInstanceData.h InstanceRow): 16 bytes.
struct MaterialsInstanceRow
{
    uint program;        // the program's slot in the host's program table (bins key on it)
    uint constantOffset; // byte offset of the instance's material-constant block in the constant pool (a multiple of 16)
    uint spanOffset;     // index of the instance's first binding span entry (one per binding role, in role order)
    uint flags;          // bits 0-23: geometry stream presence (bit k: the program's stream k is present); 24-31: MATERIALS_ROW_*
};
#define MATERIALS_ROW_PROXY 0x80000000u // the instance renders as its proxy (a required value is missing)

// One closure of the normal form in registers: the kind's inputs after the closure boundary's rules (finite, the kind's
// ranges, the normal's fallback), its area weight and its crossing distance. Storage encodes it (layout 7) in OP4.
struct MaterialsClosure
{
    uint kind;                  // ClosureKind id: 0 Slab, 1 Fuzz, 16-31 registered
    uint flags;                 // MATERIALS_CLOSURE_*
    float weight;               // area weight from the root
    float crossing;             // the thickness of the nearest Layer whose top holds it; < 0 in no top
    float3 normal;              // world, unit
    float3 diffuseAlbedo;       // Fuzz: its colour
    float3 f0;
    float3 f90;
    float roughness;            // perceptual; Fuzz: its roughness
    float diffuseRoughness;
    float3 emission;
    float3 mediumTransmittance; // at normal incidence through mediumDistance; 1 without a medium
    float mediumDistance;
    float4 glint;               // density, micro roughness, filter width
    float4 record;              // a registered kind's record inputs, in record order
};

MaterialsClosure MaterialsDefaultClosure()
{
    MaterialsClosure c;
    c.kind = 0u;
    c.flags = 0u;
    c.weight = 0.0f;
    c.crossing = -1.0f;
    c.normal = float3(0.0f, 0.0f, 1.0f);
    c.diffuseAlbedo = 0.8f.xxx;
    c.f0 = 0.04f.xxx;
    c.f90 = 1.0f.xxx;
    c.roughness = 0.5f;
    c.diffuseRoughness = 0.0f;
    c.emission = 0.0f.xxx;
    c.mediumTransmittance = 1.0f.xxx;
    c.mediumDistance = 1.0f;
    c.glint = 0.0f.xxxx;
    c.record = 0.0f.xxxx;
    return c;
}

#include "MaterialsHost/materials_program_host.hlsli"

// --- Numeric rules (Materials_Language_Reference.md §2.3) ------------------------------------------------------------------

#define MATERIALS_FLT_MIN 1.175494351e-38f

#define MATERIALS_DEFINE_FLOAT_RULES(T)                                                                                       \
    T MaterialsDivide(T a, T b) { return select(b == (T)0.0f, (T)0.0f, a / select(b == (T)0.0f, (T)1.0f, b)); }               \
    T MaterialsSqrt(T x) { return sqrt(max(x, (T)0.0f)); }                                                                    \
    T MaterialsLn(T x) { return log(max(x, (T)MATERIALS_FLT_MIN)); }                                                         \
    T MaterialsAsin(T x) { return asin(clamp(x, (T)-1.0f, (T)1.0f)); }                                                        \
    T MaterialsAcos(T x) { return acos(clamp(x, (T)-1.0f, (T)1.0f)); }                                                        \
    T MaterialsFract(T x) { return x - floor(x); }                                                                            \
    T MaterialsSign(T x) { return select(x > (T)0.0f, (T)1.0f, select(x < (T)0.0f, (T)-1.0f, (T)0.0f)); }                     \
    T MaterialsModulo(T a, T b)                                                                                               \
    {                                                                                                                         \
        const T safe = select(b == (T)0.0f, (T)1.0f, b);                                                                      \
        return select(b == (T)0.0f, (T)0.0f, a - safe * floor(a / safe));                                                     \
    }                                                                                                                         \
    T MaterialsPower(T x, T y)                                                                                                \
    {                                                                                                                         \
        const T base = max(x, (T)0.0f);                                                                                       \
        return select(base == (T)0.0f, select(y == (T)0.0f, (T)1.0f, (T)0.0f), pow(select(base == (T)0.0f, (T)1.0f, base), y)); \
    }                                                                                                                         \
    T MaterialsAtan2(T y, T x) { return select(and(y == (T)0.0f, x == (T)0.0f), (T)0.0f, atan2(y, x)); }                        \
    T MaterialsMin(T a, T b) { return select(b < a, b, a); }                                                                  \
    T MaterialsMax(T a, T b) { return select(b > a, b, a); }                                                                  \
    T MaterialsClamp(T x, T low, T high) { return min(max(x, low), high); }                                                   \
    T MaterialsSmoothstep(T x, T low, T high)                                                                                 \
    {                                                                                                                         \
        const T t = saturate(MaterialsDivide(x - low, high - low));                                                           \
        return select(x >= high, (T)1.0f, select(x <= low, (T)0.0f, t * t * (3.0f - 2.0f * t)));                             \
    }                                                                                                                         \
    T MaterialsRemap(T x, T inLow, T inHigh, T outLow, T outHigh)                                                             \
    {                                                                                                                         \
        return outLow + MaterialsDivide((x - inLow) * (outHigh - outLow), inHigh - inLow);                                    \
    }                                                                                                                         \
    T MaterialsFinite(T x, T fallback) { return select(isfinite(x), x, fallback); }

MATERIALS_DEFINE_FLOAT_RULES(float)
MATERIALS_DEFINE_FLOAT_RULES(float2)
MATERIALS_DEFINE_FLOAT_RULES(float3)
MATERIALS_DEFINE_FLOAT_RULES(float4)
#undef MATERIALS_DEFINE_FLOAT_RULES

int MaterialsDivide(int a, int b) { return b == 0 ? 0 : a / b; }
int MaterialsMin(int a, int b) { return b < a ? b : a; }
int MaterialsMax(int a, int b) { return b > a ? b : a; }

// D3D's float-to-integer rule: NaN is 0, out of range clamps.
int MaterialsToInt(float x)
{
    if (isnan(x))
    {
        return 0;
    }
    if (x >= 2147483647.0f)
    {
        return 2147483647;
    }
    if (x <= -2147483648.0f)
    {
        return int(0x80000000u);
    }
    return int(x);
}

float MaterialsMagnitude(float x) { return abs(x); }
float MaterialsMagnitude(float2 x) { return sqrt(dot(x, x)); }
float MaterialsMagnitude(float3 x) { return sqrt(dot(x, x)); }
float MaterialsMagnitude(float4 x) { return sqrt(dot(x, x)); }
float2 MaterialsNormalize(float2 x) { const float l = sqrt(dot(x, x)); return l == 0.0f ? 0.0f.xx : x / l; }
float3 MaterialsNormalize(float3 x) { const float l = sqrt(dot(x, x)); return l == 0.0f ? 0.0f.xxx : x / l; }
float4 MaterialsNormalize(float4 x) { const float l = sqrt(dot(x, x)); return l == 0.0f ? 0.0f.xxxx : x / l; }

// transformnormal's result: unit length, a zero vector kept.
float3 MaterialsNormalizeOrKeep(float3 v) { const float l = sqrt(dot(v, v)); return l == 0.0f ? v : v * (1.0f / l); }

// Surface operator inputs (MaterialReference.cpp Weight01 and Layer): a non-finite weight is 0, a weight is in [0, 1]; a
// thickness is finite and not negative.
float MaterialsWeight01(float w) { return isfinite(w) ? saturate(w) : 0.0f; }
float MaterialsThickness(float t) { return isfinite(t) ? max(t, 0.0f) : 0.0f; }
// A node's presence given its parent's (SlabNormalForm.cpp SplitTree::Fraction).
float MaterialsFraction(float w, float parent) { return parent > 0.0f ? saturate(w / parent) : 0.0f; }

// Matrices are row-major with row vectors (§2.5): a float3x3 / float4x4 whose rows are the document's rows, mul(v, M).
// The inverse; the zero matrix when singular.
float3x3 MaterialsInverse(float3x3 m)
{
    const float3 c0 = cross(m[1], m[2]);
    const float3 c1 = cross(m[2], m[0]);
    const float3 c2 = cross(m[0], m[1]);
    const float det = dot(m[0], c0);
    if (det == 0.0f)
    {
        return (float3x3)0.0f;
    }
    return transpose(float3x3(c0, c1, c2)) / det;
}

float4x4 MaterialsInverse(float4x4 m)
{
    const float a00 = m[0][0], a01 = m[0][1], a02 = m[0][2], a03 = m[0][3];
    const float a10 = m[1][0], a11 = m[1][1], a12 = m[1][2], a13 = m[1][3];
    const float a20 = m[2][0], a21 = m[2][1], a22 = m[2][2], a23 = m[2][3];
    const float a30 = m[3][0], a31 = m[3][1], a32 = m[3][2], a33 = m[3][3];
    const float b00 = a00 * a11 - a01 * a10, b01 = a00 * a12 - a02 * a10, b02 = a00 * a13 - a03 * a10;
    const float b03 = a01 * a12 - a02 * a11, b04 = a01 * a13 - a03 * a11, b05 = a02 * a13 - a03 * a12;
    const float b06 = a20 * a31 - a21 * a30, b07 = a20 * a32 - a22 * a30, b08 = a20 * a33 - a23 * a30;
    const float b09 = a21 * a32 - a22 * a31, b10 = a21 * a33 - a23 * a31, b11 = a22 * a33 - a23 * a32;
    const float det = b00 * b11 - b01 * b10 + b02 * b09 + b03 * b08 - b04 * b07 + b05 * b06;
    if (det == 0.0f)
    {
        return (float4x4)0.0f;
    }
    const float r = 1.0f / det;
    return float4x4(
        (a11 * b11 - a12 * b10 + a13 * b09) * r, (a02 * b10 - a01 * b11 - a03 * b09) * r, (a31 * b05 - a32 * b04 + a33 * b03) * r,
        (a22 * b04 - a21 * b05 - a23 * b03) * r,
        (a12 * b08 - a10 * b11 - a13 * b07) * r, (a00 * b11 - a02 * b08 + a03 * b07) * r, (a32 * b02 - a30 * b05 - a33 * b01) * r,
        (a20 * b05 - a22 * b02 + a23 * b01) * r,
        (a10 * b10 - a11 * b08 + a13 * b06) * r, (a01 * b08 - a00 * b10 - a03 * b06) * r, (a30 * b04 - a31 * b02 + a33 * b00) * r,
        (a21 * b02 - a20 * b04 - a23 * b00) * r,
        (a11 * b07 - a10 * b09 - a12 * b06) * r, (a00 * b09 - a01 * b07 + a02 * b06) * r, (a31 * b01 - a30 * b03 - a32 * b00) * r,
        (a20 * b03 - a21 * b01 + a22 * b00) * r);
}

// --- Colour decoding (Materials_Language_Reference.md §1.3) ---------------------------------------------------------------

float3 MaterialsSrgbDecode(float3 c)
{
    return select(c > 0.04045f, pow(max((c + 0.055f) / 1.055f, 0.0f), 2.4f), c / 12.92f);
}
float3 MaterialsSrgbEncode(float3 c)
{
    return select(c > 0.0031308f, 1.055f * pow(max(c, 0.0f), 1.0f / 2.4f) - 0.055f, c * 12.92f);
}
float3 MaterialsGammaDecode(float3 c, float g)
{
    return pow(max(c, 0.0f), g);
}

// --- Instance data (plan §5.2) --------------------------------------------------------------------------------------------

uint4 MaterialsConstantRow(MaterialsInstanceRow row, uint byteOffset)
{
    return MaterialsHostLoadConstantRow(row.constantOffset + byteOffset);
}

MaterialBindingSpanEntry MaterialsRoleEntry(MaterialsInstanceRow row, uint role)
{
    return MaterialsHostLoadSpanEntry(row.spanOffset + role);
}

bool MaterialsStreamPresent(MaterialsInstanceRow row, uint stream)
{
    return stream < 24u && ((row.flags >> stream) & 1u) != 0u; // bits 24-31 are row flags
}

float4 MaterialsSampleRole(MaterialsHostSample s, MaterialsInstanceRow row, uint role, uint sampleId, float2 uv, float2 ddx, float2 ddy)
{
    return MaterialsHostSampleRole(s, MaterialsRoleEntry(row, role), role, sampleId, uv, ddx, ddy);
}

// Whether a MaterialX texture coordinate (before the v flip) is outside the image under a "constant" address mode.
bool MaterialsRoleOutside(MaterialBindingSpanEntry entry, float2 uv)
{
    const bool u = (entry.packedRole & MATERIALS_SPAN_CONSTANT_U) != 0u && (uv.x < 0.0f || uv.x > 1.0f);
    const bool v = (entry.packedRole & MATERIALS_SPAN_CONSTANT_V) != 0u && (uv.y < 0.0f || uv.y > 1.0f);
    return u || v;
}

// A texture handle value (a filename input of a custom node, Materials_Language_Reference.md §3.8): the role's span entry.
// A custom function samples it with MaterialsHostSampleRole(s, texture.entry, texture.role, MATERIALS_SAMPLE_CUSTOM, ...).
struct MaterialsTexture
{
    MaterialBindingSpanEntry entry;
    uint role;
};

MaterialsTexture MaterialsRoleTexture(MaterialsInstanceRow row, uint role)
{
    MaterialsTexture t;
    t.role = role;
    if (role == 0xFFFFFFFFu)
    {
        t.entry.descriptorIndex = MATERIAL_BINDING_INVALID_INDEX;
        t.entry.samplerIndex = MATERIAL_BINDING_INVALID_INDEX;
        t.entry.streamingTextureID = 0u;
        t.entry.packedRole = 0u;
    }
    else
    {
        t.entry = MaterialsRoleEntry(row, role);
    }
    return t;
}

// --- Closures (Materials_Normal_Form.md) ----------------------------------------------------------------------------------

// A closure's normal input (MaterialReference.cpp MakeClosure): unit length; a near-zero vector reads the geometric normal.
float3 MaterialsClosureNormal(float3 n, float3 geometric)
{
    const float l = sqrt(dot(n, n));
    return l < 1.0e-6f ? geometric : n * (1.0f / l);
}

// A Parameter-mode Mix's normal: the normalised blend, the first side's where the blend vanishes.
float3 MaterialsBlendNormal(float3 a, float3 b, float m)
{
    const float3 n = a * (1.0f - m) + b * m;
    const float l = sqrt(dot(n, n));
    return l > 1.0e-6f ? n * (1.0f / l) : a;
}

// The form's structural rules for a closure slot (SlabNormalForm.cpp Emit): a medium slab has no diffuse lobe, a fuzz no
// emission.
void MaterialsApplyFormRules(inout MaterialsClosure c)
{
    if ((c.flags & MATERIALS_CLOSURE_MEDIUM) != 0u)
    {
        c.diffuseAlbedo = 0.0f.xxx;
    }
    if (c.kind == 1u)
    {
        c.emission = 0.0f.xxx;
    }
}

// One-way normal-incidence transmittance of a leaf given it is present (N7; SlabCore SlabNormalForm.cpp LeafTransmittance).
float3 MaterialsLeafTransmittance(MaterialsClosure c)
{
    if (c.kind == 1u)
    {
        const float4 ltc = SlabLookupFuzz(saturate(c.roughness), 1.0f);
        return (ltc.x > MATERIALS_FUZZ_MIN_AINV ? 1.0f - ltc.z : 1.0f).xxx;
    }
    if ((c.flags & MATERIALS_CLOSURE_MEDIUM) == 0u)
    {
        return 0.0f.xxx;
    }
    if (c.crossing <= 0.0f)
    {
        return 1.0f.xxx;
    }
    return pow(c.mediumTransmittance, c.crossing / max(c.mediumDistance, 1.0e-12f));
}

#endif // MATERIALS_MATERIAL_PROGRAM_HLSLI
