#ifndef MATERIALS_MATERIAL_SURFACE_WRITE_HLSLI
#define MATERIALS_MATERIAL_SURFACE_WRITE_HLSLI

// The surface material evaluation writes (Materials_Module_Plan.md stage 8), in storage layout 7
// (docs/material/Materials_Storage_Layout.md; docs/material/Materials_Renderer_Storage.md): the guide targets, the header, a
// complex pixel's record offset and its record in the per-frame pool, the pixel's identity and its SARP record
// (SurfaceContract.h's kEvaluationWrite targets). The writer is material evaluation (materialEvaluation.hlsli). A host surface
// that is not MaterialInputs (BasicRenderer's terrain) writes through the same pieces: the record allocation, MaterialsEncodeTree,
// MaterialWriteSurfaceTargets and MaterialWriteSurfaceIdentity.
//
// This is the transitional writer: until the compiled kernel replaces it (OP5), the surface comes from the material's OpenPBR
// inputs as before. A pixel with no coat, fuzz, glint or registered kind is simple: its targets are written directly, with
// header MATERIALS_HEADER_SIMPLE_SLAB. Any other pixel builds its canonical tree directly (MaterialSurfaceTree),
//     Layer(Weight(fuzz, w_f), Layer(Weight(coat, C), base))     (absent tops left out)
// folds its emission at the view (N8) and stores it with MaterialsEncodeTree.
//
// Record allocation: one atomic per wave on the pool's cursor (surfaceRecordAllocation.hlsli; the tail-region mechanism of the
// storage spike, OD4), after the compiled program bins' records. A wave whose records do not fit stores its complex pixels as
// their simple projection (closure 0 alone) until the host has grown it.
//
// The host implements MaterialsHostSurfaceTarget and MaterialsHostSurfaceView (surfaceTargets.hlsli). The evaluation passes
// declare the closure tables (the emission fold reads them).

// The transitional surface holds at most 3 closures (base, coat, fuzz): its tree and encoder are sized for 3, not the format's 4
// (fewer slots and term slots; Materials_Renderer_Storage.md §5).
#if !defined(MATERIALS_FORM_MAX_CLOSURES)
#define MATERIALS_FORM_MAX_CLOSURES 3
#endif
#include "MaterialsShaders/include/materialSurface.hlsli"
#include "MaterialsShaders/include/surfaceTargets.hlsli"
#include "MaterialsShaders/include/slabTableLoads.hlsli"

void MaterialSurfacePoolStore(uint address, uint value)
{
    RWStructuredBuffer<uint> pool = ResourceDescriptorHeap[MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_RECORD_POOL)];
    pool[address] = value;
}
#define MATERIALS_RECORD_POOL_STORE(address, value) MaterialSurfacePoolStore(address, value)

#include "MaterialsShaders/include/surfaceRecordAllocation.hlsli"
#include "MaterialsShaders/include/surfaceLighting.hlsli"
#include "MaterialsShaders/include/materialSurfaceIdentity.hlsli"
#include "MaterialsShaders/include/materialSurfaceTree.hlsli"

void MaterialWriteSurfaceSample(uint2 pixel, float2 motionVector, MaterialInputs material)
{
    const SlabMaterialBase base = MakeSlabMaterialBase(material);
    const SlabMaterialInfo slabRow = LoadSlabMaterialInfo(material.openPBRMaterialDataIndex);
#if defined(PSO_SLAB_TEMPLATE)
    const uint slabTemplate = PSO_SLAB_TEMPLATE;
#else
    const uint slabTemplate = SLAB_TEMPLATE_SINGLE;
#endif
    // A Layer program's tops are the coat and the fuzz layer (MaterialDescriptionLowering). A top with no coverage is absent,
    // never stored as a partial closure (plan P3.5). Glints are a distribution variant of the base's specular (P5b.2), any
    // template.
    const bool layered = slabTemplate == SLAB_TEMPLATE_LAYER || slabTemplate == SLAB_TEMPLATE_LAYER2;
    const bool hasCoat = layered && material.coatWeight > 0.0f;
    const bool hasFuzz = layered && material.fuzzWeight > 0.0f;
    const bool hasGlint = material.glintEnabled != 0u;
    const bool registered = slabRow.extensionKind != 0u;
    bool complexPixel = hasCoat || hasFuzz || hasGlint || registered;

    // The simple projection (closure 0 alone), today's texels bit for bit apart from Emissive.a (EON sigma, layout 7). A complex
    // pixel overwrites it with its encoding.
    float4 guideBaseColor = float4(base.diffuseAlbedo, saturate(material.opacity));
    float4 guideNormal = float4(normalize(material.normalWS), saturate(material.roughness));
    // F0 square-root encoded (BF-21): RGBA8 keeps dielectric F0 to ~1% (0.04 is exact, 51/255) where linear lost 2%.
    float4 guideSpecular = float4(sqrt(saturate(base.f0)), saturate(material.ambientOcclusion));
    float4 guideEmissive = float4(material.emissive, base.diffuseRoughness);
    uint header = MATERIALS_HEADER_SIMPLE_SLAB;
    bool hasRecord = false;
    uint recordOffset = 0u;

    // The wave's records: one atomic for its complex lanes, R the largest of their bounds.
    const uint bound = complexPixel ? MaterialSurfaceRecordWords(hasCoat, hasFuzz, hasGlint, registered, material.normalWS, material.coatNormalWS) : 0u;
    uint offset;
    [branch]
    if (MaterialSurfaceAllocateRecord(complexPixel, bound, offset))
    {
        MaterialsTree tree = MaterialSurfaceTree(material, base, slabRow, hasCoat, hasFuzz, hasGlint);
        [branch]
        if (any(material.emissive != 0.0f))
        {
            MaterialsTreeFoldEmission(tree, MaterialsHostSurfaceView(pixel));
        }
        const MaterialsEncodedSurface encoded = MaterialsEncodeTree(tree, offset);
        guideBaseColor = encoded.baseColorOpacity;
        guideNormal = encoded.normalRoughness;
        guideSpecular = encoded.specularAo;
        guideEmissive = encoded.emissive;
        header = encoded.header;
        hasRecord = encoded.recordWords > 0u;
        recordOffset = offset;
    }

    MaterialWriteSurfaceTargets(pixel, guideBaseColor, guideNormal, guideSpecular, guideEmissive, motionVector, header, hasRecord, recordOffset);

    const uint coatFlag = material.coatWeight > 0.0f ? (1u << 9u) : 0u;
    const uint fuzzFlag = material.fuzzWeight > 0.0f ? (1u << 10u) : 0u;
    const uint glintFlag = hasGlint ? (1u << 12u) : 0u;
    const uint metallicWorkflow = material.metallic > 0.0f ? (1u << 8u) : 0u;
    // Every pixel material evaluation writes is a slab (P5b.3). The payloads hold nothing since layout 7: profile 0.
    const uint flags = material.surfaceFlags | coatFlag | fuzzFlag | glintFlag | metallicWorkflow | SURFACE_FLAG_SLAB;
    const uint payloadProfile = 0u;

    MaterialSurfaceRecord record = (MaterialSurfaceRecord)0;
    record.sourceObjectId = material.sourceObjectId;
    record.sourceMaterialId = material.sourceMaterialId;
    record.materialTableIndex = material.materialTableIndex;
    record.semanticFamilyAndPayload = (material.semanticFamily & 0xffffu) | ((payloadProfile & 0xffffu) << 16u);
    record.flags = flags;
    record.diagnosticReason = material.diagnosticReason;
    MaterialWriteSurfaceIdentity(pixel, record, material.semanticFamily, payloadProfile);
}

#endif // MATERIALS_MATERIAL_SURFACE_WRITE_HLSLI
