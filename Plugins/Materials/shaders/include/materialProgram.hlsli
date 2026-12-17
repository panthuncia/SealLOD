#ifndef MATERIALS_MATERIAL_PROGRAM_HLSLI
#define MATERIALS_MATERIAL_PROGRAM_HLSLI

// Every shader that includes this names its program host (OD25): there is no default, so a shader that runs programs states whose
// fetch they read through. The compiler's include stack names the shader.
#if !defined(MATERIALS_PROGRAM_HOST_FILE)
#error "materialProgram.hlsli: this shader names no program host; define MATERIALS_PROGRAM_HOST_FILE as the host's include path (OD25)"
#endif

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
// The host implements (the file MATERIALS_PROGRAM_HOST_FILE names: BasicRenderer's MaterialsHost/materials_program_host.hlsli, or
// a contributor's that calls the kernel with its own fetch, Materials_Cutover.md stage 11), after this file's types:
//
//   struct MaterialsHostSample           what the host fetched for one sample (opaque to programs)
//   struct MaterialsHostKernelInput      what a consumer hands the kernel (a pixel, a hit; opaque)
//   MaterialsHostSample MaterialsHostFetch(MaterialsHostKernelInput input, MaterialsInstanceRow row, uint requirements)
//                                        fetches what the requirement mask (MATERIALS_REQUIRE_*) names and nothing else
//   the instance data, in one of three ways the host chooses (Storage below)
//   bool MaterialsHostInput(MaterialsHostSample s, uint source, uint id, uint slot, out float4 value, out float4 ddx,
//       out float4 ddy)                  an external value: source MATERIALS_INPUT_*, id the FNV-1a 32 hash of its name, slot
//                                        its index in the program's input table; leading components of value are used; the
//                                        gradients are read only for seeds; false: no value for this sample (the default).
//                                        MATERIALS_INPUT_STREAM: a named geometry stream (a geompropvalue the host's meshes
//                                        may carry); the host answers from the sample's mesh and returns false where that mesh
//                                        has no such stream (OP8.3: presence is per mesh, found at the fetch). Resource views
//                                        and Function providers do not reach the host: the program reads them itself
//                                        (materialProviderView.hlsli; the provider's own HLSL function)
//   float4x4 MaterialsHostSpaceMatrix(MaterialsHostSample s, uint id, uint slot)   a space matrix, row-major, row vectors
//                                        ("matrix.object_to_world", "matrix.model_to_world" by FNV-1a 32)
//   float4 MaterialsHostSampleRole(MaterialsHostSample s, MaterialBindingSpanEntry entry, uint role, uint sampleId, float2 uv,
//       float2 ddx, float2 ddy)          a texture sample of a binding role, D3D texture space, explicit gradients
//   bool MaterialsHostFieldSurface(MaterialsHostSample s, uint id, uint slot, out MaterialsClosure closure)
//                                        a surface-valued external (a field surface) as one closure; false: the default surface
//
// Storage. The instance data's three reads:
//   uint4 MaterialsHostLoadConstantRow(uint byteOffset)   16 bytes of the constant pool (byteOffset a multiple of 16)
//   MaterialBindingSpanEntry MaterialsHostLoadSpanEntry(uint index)   an entry of the binding span pool
//   bool MaterialsHostLoadDynamicRow(MaterialsHostSample s, uint constantClass, uint byteOffset, out uint4 row)
//                                        the 16 bytes holding the slot at byteOffset (the slot's own offset; the row is
//                                        byteOffset & ~15) of the sample's per-frame (MATERIALS_CONSTANT_PER_FRAME) or per-instance
//                                        (MATERIALS_CONSTANT_PER_INSTANCE) record; false when the record or that slot is absent
//                                        (the default is used). materialDynamicRecord.hlsli reads the record format.
// come from this file when the host defines, in its file:
//   MATERIALS_PROGRAM_STORAGE_MODULE     the module's program tables (Materials::Programs::Constants, Spans, DynamicOffsets,
//                                        Dynamic, InstanceRecords; the module's shader interface lists them). The host implements
//       bool MaterialsHostStableSceneId(MaterialsHostSample s, out uint instanceRow, out uint program, out uint2 stableSceneId)
//                                        the sample's instance row and program, and its object's stable scene id (what per-instance
//                                        records are keyed by); false: the sample has none (it reads no per-instance record)
//   MATERIALS_PROGRAM_STORAGE_INLINE     one instance's block compiled in: MATERIALS_PROGRAM_INLINE_BLOCK (uint4 rows, as the
//                                        compiler wrote them) and MATERIALS_PROGRAM_INLINE_ROWS; a span entry is its role id
//                                        alone. The host implements MaterialsHostLoadDynamicRow.
// and from the host otherwise (all three).
//
// Footprint feedback (materialFootprint.hlsli): a host with module storage defines MATERIALS_PROGRAM_FOOTPRINTS, and the kernel
// writes Materials::Programs::Footprints at the sample's instance row. Glints: a host defines MATERIALS_PROGRAM_GLINTS and
// implements
//   void MaterialsHostDefaultGlintUv(MaterialsHostKernelInput input, out float2 uv, out float2 dUVdx, out float2 dUVdy)
//                                        the lattice coordinate of a glint closure that names none (D3D texture space)
// and the kernel encodes the closure's glint (materialKernel.hlsli).
//
// Program namespaces define (see a generated file's header): kRequirements*, kFeedbackBaseCount, FeedbackFootprint, kClosureCount, kSplitCount, kMergeCount, the
// static split kinds and closure paths, struct Surface, EvaluateSurface, EvaluateSurfaceLite, EvaluateCoverage,
// EvaluateDisplacement, EvaluateOcclusion and EvaluateBlend.

#include "MaterialsShaders/include/slabBindingSpan.hlsli"
#include "MaterialsShaders/include/slabTables.hlsli"
#include "MaterialsShaders/include/materialClosure.hlsli"
// A program's coverage statistics read each leaf's kind-aware transmittance (MaterialsKindLeafTransmittance; Materials_Cutover.md
// W84): with a registered closure kind of its own cover role, through the kinds' dispatch.
#if SLAB_REGISTERED_COVER_CLOSURE_KIND_COUNT > 0
#include "MaterialsShaders/include/surfaceKinds.hlsli"
#endif
#include "MaterialsShaders/include/mxStdlib.hlsli"
#include "MaterialsShaders/include/materialFootprint.hlsli"

// The offset along the shading normal a host displaces by, from EvaluateDisplacement and the program's kDisplacementComponents: the
// scalar, or a vector displacement's normal component (x and y lie along the tangent frame, which a host that dices patches does
// not have per corner; ProgramRuntime::Register notes such a program).
float MaterialsDisplacementAlongNormal(float4 displacement, uint components)
{
    return components == 3u ? displacement.z : displacement.x;
}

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

// A span entry's address-mode bits (packedRole 24-25, Materials/MaterialInstanceData.h): MaterialX's "constant" mode per axis,
// where a coordinate outside [0, 1] reads the image node's default (the sampler cannot express it).
#define MATERIALS_SPAN_CONSTANT_U 0x01000000u
#define MATERIALS_SPAN_CONSTANT_V 0x02000000u
// The role's view is sRGB (packedRole bit 26): the texel arrives decoded, and the program's sRGB decode is skipped.
#define MATERIALS_SPAN_SRGB_VIEW 0x04000000u

// MaterialsHostSampleRole's sampleId for a sample a custom node's function takes (not one of the program's samples).
#define MATERIALS_SAMPLE_CUSTOM 0xFFFFFFFFu
// MaterialsHostSampleRole's role for a texture handle from data (a record list's handle field, LS3), not a binding role of
// the program. Its descriptor may differ per element: the host indexes it with NonUniformResourceIndex and reports its
// streaming demand per texture (a program's footprint feedback is per binding role and does not cover it). No gradient
// comes with it beyond the sample's own coordinate derivatives.
#define MATERIALS_ROLE_DATA 0xFFFFFFFEu

// A material instance row (plan §5.2; Materials/MaterialInstanceData.h InstanceRow): 16 bytes.
struct MaterialsInstanceRow
{
    uint program;        // the program's slot in the host's program table (bins key on it)
    uint constantOffset; // byte offset of the instance's material-constant block in the constant pool (a multiple of 16)
    uint spanOffset;     // index of the instance's first binding span entry (one per binding role, in role order)
    uint flags;          // MATERIALS_ROW_* (bits 24-31; bits 0-23 are 0: a stream's presence is the host's, per mesh)
};
#define MATERIALS_ROW_PROXY 0x80000000u // the instance renders as its proxy (a required value is missing)

#include "MaterialsShaders/include/materialOverlayTypes.hlsli"
#include MATERIALS_PROGRAM_HOST_FILE

// --- Storage (see the header) ------------------------------------------------------------------------------------------------

#if defined(MATERIALS_PROGRAM_STORAGE_MODULE) && defined(MATERIALS_PROGRAM_STORAGE_INLINE)
#error "materialProgram.hlsli: the host names two storages; define one of MATERIALS_PROGRAM_STORAGE_MODULE, _INLINE"
#endif
#if defined(MATERIALS_PROGRAM_FOOTPRINTS) && !defined(MATERIALS_PROGRAM_STORAGE_MODULE)
#error "materialProgram.hlsli: footprint feedback is written at the module's instance rows; it needs MATERIALS_PROGRAM_STORAGE_MODULE"
#endif

#if defined(MATERIALS_PROGRAM_STORAGE_MODULE)
#include "MaterialsShaders/include/materialDynamicRecord.hlsli"

uint4 MaterialsHostLoadConstantRow(uint byteOffset)
{
    StructuredBuffer<uint4> constants = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::Constants)];
    return constants[byteOffset / 16u];
}

MaterialBindingSpanEntry MaterialsHostLoadSpanEntry(uint index)
{
    StructuredBuffer<MaterialBindingSpanEntry> spans = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::Spans)];
    return spans[index];
}

// Per-frame records by the instance row (DynamicOffsets: its record's first row, ~0 for none), per-instance records by the
// object's stable scene id and the program (InstanceRecords).
bool MaterialsHostLoadDynamicRow(MaterialsHostSample s, uint constantClass, uint byteOffset, out uint4 row)
{
    row = uint4(0u, 0u, 0u, 0u);
    uint instanceRow;
    uint program;
    uint2 stableSceneId;
    const bool stable = MaterialsHostStableSceneId(s, instanceRow, program, stableSceneId);
    uint first = 0xFFFFFFFFu;
    if (constantClass == MATERIALS_CONSTANT_PER_FRAME)
    {
        StructuredBuffer<uint> offsets = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::DynamicOffsets)];
        first = offsets[instanceRow];
    }
    else if (constantClass == MATERIALS_CONSTANT_PER_INSTANCE && stable)
    {
        StructuredBuffer<uint4> table = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::InstanceRecords)];
        first = MaterialsFindInstanceRecord(table, 0u, stableSceneId, program);
    }
    if (first == 0xFFFFFFFFu)
    {
        return false;
    }
    StructuredBuffer<uint4> records = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::Dynamic)];
    if (!MaterialsDynamicSlotPresent(records[first], byteOffset))
    {
        return false;
    }
    row = records[first + MaterialsDynamicDataRow(byteOffset)];
    return true;
}
#elif defined(MATERIALS_PROGRAM_STORAGE_INLINE)
#if !defined(MATERIALS_PROGRAM_INLINE_ROWS) || !defined(MATERIALS_PROGRAM_INLINE_BLOCK)
#error "materialProgram.hlsli: inline storage needs MATERIALS_PROGRAM_INLINE_BLOCK and MATERIALS_PROGRAM_INLINE_ROWS"
#endif
static const uint4 kMaterialsProgramInlineBlock[MATERIALS_PROGRAM_INLINE_ROWS] = { MATERIALS_PROGRAM_INLINE_BLOCK };

uint4 MaterialsHostLoadConstantRow(uint byteOffset)
{
    return kMaterialsProgramInlineBlock[min(byteOffset / 16u, MATERIALS_PROGRAM_INLINE_ROWS - 1u)];
}

MaterialBindingSpanEntry MaterialsHostLoadSpanEntry(uint index)
{
    MaterialBindingSpanEntry entry = (MaterialBindingSpanEntry)0;
    entry.packedRole = index & 0xFFu;
    return entry;
}
#endif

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

// No texture (a record list has no handle at this sample): an image sampling it reads its default.
MaterialsTexture MaterialsNullTexture()
{
    MaterialsTexture t;
    t.entry.descriptorIndex = MATERIAL_BINDING_INVALID_INDEX;
    t.entry.samplerIndex = MATERIAL_BINDING_INVALID_INDEX;
    t.entry.streamingTextureID = 0u;
    t.entry.packedRole = 0u;
    t.role = MATERIALS_ROLE_DATA;
    return t;
}

bool MaterialsTextureValid(MaterialsTexture t)
{
    return t.entry.descriptorIndex != MATERIAL_BINDING_INVALID_INDEX && t.entry.samplerIndex != MATERIAL_BINDING_INVALID_INDEX;
}

// A texture handle from data: a record's four words laid out as a binding span entry (descriptor index, sampler index,
// streaming texture id, packed bits: the constant address modes and the sRGB view, MATERIALS_SPAN_*).
MaterialsTexture MaterialsDataTexture(uint4 words)
{
    MaterialsTexture t;
    t.entry.descriptorIndex = words.x;
    t.entry.samplerIndex = words.y;
    t.entry.streamingTextureID = words.z;
    t.entry.packedRole = words.w;
    t.role = MATERIALS_ROLE_DATA;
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

#endif // MATERIALS_MATERIAL_PROGRAM_HLSLI
