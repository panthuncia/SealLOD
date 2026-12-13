#ifndef MATERIALS_MATERIAL_CLOSURE_HLSLI
#define MATERIALS_MATERIAL_CLOSURE_HLSLI

// The in-register closure of the normal form (Materials_Normal_Form.md), apart from the program interface so code that only
// stores, fits or lights surfaces (surfaceRecord.hlsli, surfaceFit.hlsli, surfaceLighting.hlsli) needs no program host.
// materialProgram.hlsli includes it. The includer defines the slab table loaders (slabTables.hlsli).

#include "MaterialsShaders/include/slabTables.hlsli"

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
};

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
    return c;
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

#endif // MATERIALS_MATERIAL_CLOSURE_HLSLI
