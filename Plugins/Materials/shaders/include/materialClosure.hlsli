#ifndef MATERIALS_MATERIAL_CLOSURE_HLSLI
#define MATERIALS_MATERIAL_CLOSURE_HLSLI

// The in-register closure of the normal form (Materials_Normal_Form.md), apart from the program interface so code that only
// stores, fits or lights surfaces (surfaceRecord.hlsli, surfaceFit.hlsli, surfaceLighting.hlsli) needs no program host.
// materialProgram.hlsli includes it. The includer defines the slab table loaders (slabTables.hlsli).

#include "MaterialsShaders/include/slabTables.hlsli"

// The registered kinds' limits (SlabCore GenerateRegisteredKindsHlsl): how wide a registered closure's record and a closure's
// extensions are. With only the built-in glint, one 16-byte extension slot and a 16-byte record: today's storage.
#define SLAB_REGISTERED_KIND_LIMITS_ONLY
#include "MaterialsKinds/slabRegisteredKinds.hlsli"
#undef SLAB_REGISTERED_KIND_LIMITS_ONLY

// The extension slots of a closure (a form's or tree's extensionWords, extensionStrength): SLAB_EXTENSION_SLOTS of
// SLAB_EXTENSION_SLOT_UNITS 16-byte units each, slot s's unit u at s * SLAB_EXTENSION_SLOT_UNITS + u. Slot k holds the closure's
// k-th extension in storage order (Materials_Storage_Layout.md §5.6: the glint first, then the extension nodes).
#define MATERIALS_EXTENSION_SLOTS SLAB_EXTENSION_SLOTS
#define MATERIALS_EXTENSION_SLOT_UNITS SLAB_EXTENSION_SLOT_UNITS
#define MATERIALS_EXTENSION_UNITS (SLAB_EXTENSION_SLOTS * SLAB_EXTENSION_SLOT_UNITS)
// An extension's parameters before the kernel encodes them: two float4 per slot (SlabCore kExtensionParameterFloats, eight floats),
// whatever its stored size (OP10.4: the one-unit interior takes eight).
#define MATERIALS_EXTENSION_PARAMETER_VECTORS 2
// Registered extension kinds exist: closures carry an extension list, and storage, the fit and lighting take the general path.
#if SLAB_REGISTERED_EXTENSION_KIND_COUNT > 0
#define MATERIALS_REGISTERED_EXTENSIONS 1
#else
#define MATERIALS_REGISTERED_EXTENSIONS 0
#endif

// Closure flags.
#define MATERIALS_CLOSURE_MEDIUM 0x1u
#define MATERIALS_CLOSURE_GLINT 0x2u
// glintUv and glintGrad hold the glint lattice's coordinate (glint_texcoord); without it the host lays the lattice itself.
#define MATERIALS_CLOSURE_GLINT_COORD 0x4u
// With MATERIALS_CLOSURE_GLINT_COORD: glintUv and glintGrad are already in D3D texture space, so the kernel takes them as they
// are (a custom surface node with a large lattice coordinate, the terrain's, keeps its bits). A Mix keeps either side's
// coordinate flag only, so a node mixed with a graph glint should not set it.
#define MATERIALS_CLOSURE_GLINT_COORD_TEXTURE 0x8u

// A fuzz lobe below this LTC aInv is absent (slabClosureFuzz.hlsli SLAB_FUZZ_MIN_AINV, slabCoverFuzz.hlsli Transmission).
#define MATERIALS_FUZZ_MIN_AINV 1.0e-4f

// Split kinds (SlabCore SlabNormalForm.h SplitKind).
#define MATERIALS_SPLIT_MIX 0u
#define MATERIALS_SPLIT_LAYER 1u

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
    float2 glintUv;             // the glint lattice's coordinate (MaterialX texture space), with MATERIALS_CLOSURE_GLINT_COORD
    float4 glintGrad;           // its screen derivatives: d/dx in xy, d/dy in zw
    float4 record;              // a registered kind's record inputs, in record order; its record (asfloat) once the kernel encoded it
#if SLAB_REGISTERED_RECORD_WORDS > 4
    float4 record1;             // the same for record words 4-7 (a kind with an 8-word record)
#endif
#if MATERIALS_REGISTERED_EXTENSIONS
    // Its registered extensions (the glint is MATERIALS_CLOSURE_GLINT): the count in bits 0-1, extension k's kind in the 5 bits at
    // 2 + 5k, and MATERIALS_EXTENSIONS_GLINT_LAST. Before the kernel's form, extensionParameters holds registered extension k's
    // parameters at [k * MATERIALS_EXTENSION_PARAMETER_VECTORS + u], in parameter order; the form holds their stored words.
    uint extensions;
    float4 extensionParameters[2 * MATERIALS_EXTENSION_PARAMETER_VECTORS];
#endif
};

// MaterialsClosure.extensions: the glint follows the registered extensions in storage order (a merge put it there).
#define MATERIALS_EXTENSIONS_GLINT_LAST (1u << 12)

bool MaterialsKindIsRegisteredClosure(uint kind) { return kind >= 16u && kind < 32u; }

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
    c.glintUv = 0.0f.xx;
    c.glintGrad = 0.0f.xxxx;
    c.record = 0.0f.xxxx;
#if SLAB_REGISTERED_RECORD_WORDS > 4
    c.record1 = 0.0f.xxxx;
#endif
#if MATERIALS_REGISTERED_EXTENSIONS
    c.extensions = 0u;
    [unroll]
    for (uint k = 0; k < 2u * MATERIALS_EXTENSION_PARAMETER_VECTORS; ++k)
    {
        c.extensionParameters[k] = 0.0f.xxxx;
    }
#endif
    return c;
}

// A closure that stops being a registered kind (the fit's ToSlab and merges) drops its record.
void MaterialsClearRecord(inout MaterialsClosure c)
{
    c.record = 0.0f.xxxx;
#if SLAB_REGISTERED_RECORD_WORDS > 4
    c.record1 = 0.0f.xxxx;
#endif
}

// --- Extension lists ----------------------------------------------------------------------------------------------------------
// A closure's extensions in storage order as one word: the count (0-2) in bits 0-1, extension k's kind (SLAB_EXTENSION_KIND_*,
// 0 the glint) in the 5 bits at 2 + 5k, the bits past the count zero. A Fuzz closure has none (no specular lobe for a
// Distribution extension). Without registered extension kinds it is the glint flag alone, so every use folds to it.
uint MaterialsExtensionListCount(uint list) { return list & 3u; }
uint MaterialsExtensionListKind(uint list, uint k) { return (list >> (2u + 5u * k)) & 31u; }

uint MaterialsClosureExtensionList(MaterialsClosure c)
{
    const bool glint = (c.flags & MATERIALS_CLOSURE_GLINT) != 0u && c.kind != 1u;
#if MATERIALS_REGISTERED_EXTENSIONS
    if (c.kind == 1u)
    {
        return 0u;
    }
    const uint registered = c.extensions & 0xfffu;
    const uint count = registered & 3u;
    if (!glint)
    {
        return registered;
    }
    if ((c.extensions & MATERIALS_EXTENSIONS_GLINT_LAST) != 0u)
    {
        // The glint's kind is 0: past the registered ones it adds only to the count.
        return (registered & ~3u) | min(count + 1u, 2u);
    }
    // Registered kind 0 moves to slot 1; a second one falls off.
    return min(count + 1u, 2u) | (((registered >> 2) & 31u) << 7);
#else
    return glint ? 1u : 0u;
#endif
}

// Sets the closure's extensions to `list` (MaterialsClosureExtensionList's form): the glint flag and the registered ones.
void MaterialsClosureSetExtensionList(inout MaterialsClosure c, uint list)
{
    const uint count = MaterialsExtensionListCount(list);
#if MATERIALS_REGISTERED_EXTENSIONS
    uint registered = 0u;
    uint registeredCount = 0u;
    bool glint = false;
    bool glintLast = false;
    [unroll]
    for (uint k = 0; k < 2u; ++k)
    {
        const uint kind = MaterialsExtensionListKind(list, k);
        const bool present = k < count;
        glintLast = glintLast || (present && kind == 0u && registeredCount > 0u);
        glint = glint || (present && kind == 0u);
        registered |= present && kind != 0u ? kind << (2u + 5u * registeredCount) : 0u;
        registeredCount += present && kind != 0u ? 1u : 0u;
    }
    c.extensions = registered | registeredCount | (glintLast ? MATERIALS_EXTENSIONS_GLINT_LAST : 0u);
    c.flags = (c.flags & ~MATERIALS_CLOSURE_GLINT) | (glint ? MATERIALS_CLOSURE_GLINT : 0u);
#else
    c.flags = (c.flags & ~MATERIALS_CLOSURE_GLINT) | (count != 0u ? MATERIALS_CLOSURE_GLINT : 0u);
#endif
}

// The list's slot holding `kind`, or -1.
int MaterialsExtensionListFind(uint list, uint kind)
{
    int found = -1;
    [unroll]
    for (uint k = 0; k < 2u; ++k)
    {
        found = found < 0 && k < MaterialsExtensionListCount(list) && MaterialsExtensionListKind(list, k) == kind ? (int)k : found;
    }
    return found;
}

// The list with `kind` appended (the caller keeps it at 2 entries or fewer).
uint MaterialsExtensionListAppend(uint list, uint kind)
{
    const uint count = MaterialsExtensionListCount(list);
    return ((list & ~3u) | (kind << (2u + 5u * count))) | (count + 1u);
}

// An extension kind's stored size in 16-byte units (ExtensionKindModel::Units): the glint's 1, a registered kind's own.
uint MaterialsExtensionUnits(uint kind) { return kind == 0u ? 1u : SlabRegisteredExtensionKindUnits(kind); }
// Whether an extension kind is of the Interior interface (OP10.4): the medium beneath its closure, which lighting skips.
bool MaterialsExtensionIsInterior(uint kind) { return kind != 0u && SlabRegisteredExtensionKindIsInterior(kind); }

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
    // A glint whose density is not above 0 at the sample is none (Materials_Language_Reference.md §3.5, OP9.4): its presence is
    // the closure's structure, its density where it is (the land function's dominant layer).
    if ((c.flags & MATERIALS_CLOSURE_GLINT) != 0u && !(c.glint.x > 0.0f))
    {
        c.flags &= ~(MATERIALS_CLOSURE_GLINT | MATERIALS_CLOSURE_GLINT_COORD);
    }
}

// One-way normal-incidence transmittance of a leaf given it is present (N7; SlabCore SlabNormalForm.cpp LeafTransmittance).
float3 MaterialsLeafTransmittance(MaterialsClosure c)
{
    if (c.kind == 1u)
    {
        const float4 ltc = SlabLookupFuzz(saturate(c.roughness), 1.0f);
        return (1.0f - ltc.w).xxx; // the reciprocal lobe's albedo (slabCoverFuzz.hlsli Transmission)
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

#if SLAB_REGISTERED_COVER_CLOSURE_KIND_COUNT == 0
// The kind-aware leaf transmittance (surfaceKinds.hlsli, SlabNormalForm.cpp LeafTransmittance): with no registered kind of its
// own cover role, every leaf's cover is a Dielectric of its medium or a Fuzz, so it is MaterialsLeafTransmittance. With such
// kinds surfaceKinds.hlsli defines it over their dispatch (materialProgram.hlsli includes it for programs).
float3 MaterialsKindLeafTransmittance(MaterialsClosure c)
{
    return MaterialsLeafTransmittance(c);
}
#endif

#endif // MATERIALS_MATERIAL_CLOSURE_HLSLI
