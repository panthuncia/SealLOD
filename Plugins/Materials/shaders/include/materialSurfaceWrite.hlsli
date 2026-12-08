#ifndef MATERIALS_MATERIAL_SURFACE_WRITE_HLSLI
#define MATERIALS_MATERIAL_SURFACE_WRITE_HLSLI

// The surface material evaluation writes (Materials_Module_Plan.md stage 8): closure 0 in the V1 targets, the slab header,
// the cover in the payloads, the fuzz and glint planes, the pixel's identity and its record (SurfaceContract.h's
// kEvaluationWrite targets). The writers are material evaluation (materialEvaluation.hlsli) and the host's terrain region
// evaluation, which writes through MaterialWriteSurfaceSample too (MM7).
//
// The host implements (MaterialsHost/materials_surface.hlsli):
//   uint MaterialsHostSurfaceTarget(uint target)   the descriptor index of a target, a MATERIAL_SURFACE_TARGET_* value; the
//                                                  writer declares them all (unordered access)

#include "MaterialsShaders/include/materialSurface.hlsli"

#define MATERIAL_SURFACE_TARGET_BASE_COLOR_OPACITY 0u // R8G8B8A8_UNorm   (float4)
#define MATERIAL_SURFACE_TARGET_NORMAL_ROUGHNESS 1u   // R16G16B16A16_Float
#define MATERIAL_SURFACE_TARGET_SPECULAR_AO 2u        // R8G8B8A8_UNorm: sqrt(F0).rgb, AO (BF-21)
#define MATERIAL_SURFACE_TARGET_EMISSIVE 3u           // R16G16B16A16_Float
#define MATERIAL_SURFACE_TARGET_MOTION 4u             // R16G16_Float     (float2)
#define MATERIAL_SURFACE_TARGET_PAYLOAD0 5u           // R16G16B16A16_Float
#define MATERIAL_SURFACE_TARGET_PAYLOAD1 6u           // R16G16B16A16_Float
#define MATERIAL_SURFACE_TARGET_IDENTITY 7u           // R32G32_UInt      (uint2)
#define MATERIAL_SURFACE_TARGET_RECORDS 8u            // MaterialSurfaceRecord per pixel
#define MATERIAL_SURFACE_TARGET_SLAB_HEADER 9u        // R32_UInt
#define MATERIAL_SURFACE_TARGET_SLAB_FUZZ 10u         // R32G32_UInt
#define MATERIAL_SURFACE_TARGET_SLAB_GLINT 11u        // R32G32B32A32_UInt
#define MATERIAL_SURFACE_TARGET_SLAB_EXT 12u          // R32G32B32A32_UInt (materials.surface.slab-ext, layout 6)

#include "MaterialsHost/materials_surface.hlsli"

// A pixel's record (SARPSurfaceRecordV1's layout, 32 bytes: surface::kRecordStride).
struct MaterialSurfaceRecord
{
    uint2 sourceObjectId;
    uint2 sourceMaterialId;
    uint materialTableIndex;
    uint semanticFamilyAndPayload;
    uint flags;
    uint diagnosticReason;
};

void MaterialWriteSurfaceSample(uint2 pixel, float2 motionVector, MaterialInputs material)
{
    RWTexture2D<float4> baseColorOpacity = ResourceDescriptorHeap[MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_BASE_COLOR_OPACITY)];
    RWTexture2D<float4> normalRoughness = ResourceDescriptorHeap[MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_NORMAL_ROUGHNESS)];
    RWTexture2D<float4> specularAo = ResourceDescriptorHeap[MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_SPECULAR_AO)];
    RWTexture2D<float4> emissiveTexture = ResourceDescriptorHeap[MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_EMISSIVE)];
    RWTexture2D<float2> motionVectorTexture = ResourceDescriptorHeap[MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_MOTION)];
    RWTexture2D<float4> payload0Texture = ResourceDescriptorHeap[MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_PAYLOAD0)];
    RWTexture2D<float4> payload1Texture = ResourceDescriptorHeap[MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_PAYLOAD1)];
    RWTexture2D<uint2> surfaceIdentity = ResourceDescriptorHeap[MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_IDENTITY)];
    RWStructuredBuffer<MaterialSurfaceRecord> surfaceRecords = ResourceDescriptorHeap[MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_RECORDS)];

    // Closure 0 from the material's OpenPBR inputs, as forward and ray hits build it (MakeSlabMaterialBase).
    const SlabMaterialBase base = MakeSlabMaterialBase(material);
    baseColorOpacity[pixel] = float4(base.diffuseAlbedo, saturate(material.opacity));
    normalRoughness[pixel] = float4(normalize(material.normalWS), saturate(material.roughness));
    // F0 square-root encoded (BF-21): RGBA8 keeps dielectric F0 to ~1% (0.04 is exact, 51/255) where linear lost 2%.
    specularAo[pixel] = float4(sqrt(saturate(base.f0)), saturate(material.ambientOcclusion));
    emissiveTexture[pixel] = float4(material.emissive, 0.0f);
    motionVectorTexture[pixel] = motionVector;

    uint width;
    uint height;
    surfaceIdentity.GetDimensions(width, height);
    const uint recordIndex = pixel.y * width + pixel.x;
    const uint hasCoat = material.coatWeight > 0.0f ? (1u << 9u) : 0u;
    const uint hasFuzz = material.fuzzWeight > 0.0f ? (1u << 10u) : 0u;
    const uint hasGlint = material.glintEnabled != 0u ? (1u << 12u) : 0u;
    const uint metallicWorkflow = material.metallic > 0.0f ? (1u << 8u) : 0u;
    // Every pixel material evaluation writes is a slab (P5b.3): the surface above is closure 0's (diffuse B(1 - m),
    // F0 lerp(F0_dielectric, B, m)), which lighting reads back. A material whose program no evaluation template writes
    // compiles as Single (SlabProgramTemplateFor), so no program writes header 0.
    const uint slab = SURFACE_FLAG_SLAB;
#if defined(PSO_SLAB_TEMPLATE)
    const uint slabTemplate = PSO_SLAB_TEMPLATE;
#else
    const uint slabTemplate = SLAB_TEMPLATE_SINGLE;
#endif
    // A Layer program's tops are the coat and the fuzz layer (MaterialDescriptionLowering): the coat in the payloads, the fuzz
    // in SlabFuzz (slabStorage.hlsli, layout 3). A top with no coverage is absent, never stored as a partial closure (plan
    // P3.5).
    const bool layered = slabTemplate == SLAB_TEMPLATE_LAYER || slabTemplate == SLAB_TEMPLATE_LAYER2;
    const bool storesCover = layered && material.coatWeight > 0.0f;
    const bool storesFuzz = layered && material.fuzzWeight > 0.0f;
    // Glints are a distribution variant of closure 0's specular (P5b.2), any template: its context in SlabGlint.
    const bool storesGlint = material.glintEnabled != 0u;
    const uint flags = material.surfaceFlags | hasCoat | hasFuzz | hasGlint | metallicWorkflow | slab;
    // The payloads hold the pixel's coat or nothing (its fuzz and glint are the module's private planes). Readers take them as
    // zero under profile 0; most surfaces have no coat, and the two targets were 16 of the 84 bytes a pixel.
    const uint payloadProfile = storesCover ? SURFACE_PAYLOAD_SLAB_CLOSURE : 0u;
    if (storesCover)
    {
        // The coat as a cover (slabStorage.hlsli): T(1) = sqrt(coat_color), one passage (OpenPBR's coat_color is the round
        // trip; MaterialDescriptionLowering), coverage = coat_weight, F0 from coat_ior, its own roughness, and its own
        // normal (MaterialInputs::coatNormalWS: the geometric one, unbent by the base's normal map). Layout 2 (D6):
        // NormalRoughness becomes the cover's, the top visible interface, and the base's roughness and normal go to Payload1.
        SlabStoredCover cover;
        cover.transmittance = sqrt(saturate(material.coatColor));
        cover.coverage = material.coatWeight;
        cover.f0 = base.coatF0;
        cover.roughness = material.coatRoughness;
        cover.normal = normalize(material.coatNormalWS);
        cover.baseRoughness = material.roughness;
        cover.baseNormal = normalize(material.normalWS);
        float4 coverNormalRoughness;
        float4 closure1Payload0;
        float4 closure1Payload1;
        SlabEncodeCover(cover, coverNormalRoughness, closure1Payload0, closure1Payload1);
        normalRoughness[pixel] = coverNormalRoughness;
        payload0Texture[pixel] = closure1Payload0;
        payload1Texture[pixel] = closure1Payload1;
    }
    {
        // The slab header (plan P3.5).
        RWTexture2D<uint> slabHeaderTexture = ResourceDescriptorHeap[MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_SLAB_HEADER)];
        // The tier comes from the material's slab row (P3.1), so a pixel with a cover but a tier-0 header shows the row was
        // not published with its other tables (scripts/slab_storage_decode.py checks it).
        const SlabMaterialInfo slabRow = LoadSlabMaterialInfo(material.openPBRMaterialDataIndex);
        const uint closureCount = 1u + (storesCover ? 1u : 0u) + (storesFuzz ? 1u : 0u);
        SlabStorageHeader header = SlabMakeHeader(closureCount, slabTemplate, closureCount > 1u ? slabRow.tier : 0u);
        header.coloredTransmission = storesCover && any(material.coatColor != material.coatColor.rrr);
        header.fuzz = storesFuzz;
        header.glint = storesGlint;
        // A registered closure kind (P5b.5): closure 0 is that kind, its record constant per material (the slab row's).
        header.extensionKind = slabRow.extensionKind;
        slabHeaderTexture[pixel] = SlabEncodeHeader(header);
        if (slabRow.extensionKind != 0u)
        {
            RWTexture2D<uint4> slabExtTexture = ResourceDescriptorHeap[MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_SLAB_EXT)];
            slabExtTexture[pixel] = uint4(slabRow.extensionRecord[0], slabRow.extensionRecord[1], slabRow.extensionRecord[2],
                slabRow.extensionRecord[3]);
        }
        if (storesGlint)
        {
            // The glint context (P5b.2): the material's glint at the pixel's UV footprint, the visibility buffer's gradients.
            RWTexture2D<uint4> slabGlintTexture = ResourceDescriptorHeap[MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_SLAB_GLINT)];
            slabGlintTexture[pixel] = SlabEncodeGlint(SlabGlintPrepare(SlabUnpackGlintParameters(material.glintParameters),
                material.glintUv, material.glintDUVdx, material.glintDUVdy));
        }
        if (storesFuzz)
        {
            // The fuzz layer (P5b.1): its colour, weight and roughness; lighting lays it on the top interface beneath it.
            RWTexture2D<uint2> slabFuzzTexture = ResourceDescriptorHeap[MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_SLAB_FUZZ)];
            SlabStoredFuzz fuzz;
            fuzz.color = material.fuzzColor;
            fuzz.weight = material.fuzzWeight;
            fuzz.roughness = material.fuzzRoughness;
            slabFuzzTexture[pixel] = SlabEncodeFuzz(fuzz);
        }
    }

    MaterialSurfaceRecord record = (MaterialSurfaceRecord)0;
    record.sourceObjectId = material.sourceObjectId;
    record.sourceMaterialId = material.sourceMaterialId;
    record.materialTableIndex = material.materialTableIndex;
    record.semanticFamilyAndPayload = (material.semanticFamily & 0xffffu) | ((payloadProfile & 0xffffu) << 16u);
    record.flags = flags;
    record.diagnosticReason = material.diagnosticReason;

    // One record for the lanes of a wave whose records are equal, kept at the lowest of their pixel indices. The contract
    // indexes records through identity.x, not by pixel, and a record a pixel was 32 of the 84 bytes material evaluation wrote
    // a pixel. Each pass of the loop takes the first remaining lane's record and retires the lanes that match it; waves hold
    // a few distinct records.
    const uint4 recordLo = uint4(record.sourceObjectId, record.sourceMaterialId);
    const uint4 recordHi = uint4(record.materialTableIndex, record.semanticFamilyAndPayload, record.flags, record.diagnosticReason);
    uint sharedRecordIndex = recordIndex;
    [loop]
    for (;;)
    {
        if (all(WaveReadLaneFirst(recordLo) == recordLo) && all(WaveReadLaneFirst(recordHi) == recordHi))
        {
            sharedRecordIndex = WaveActiveMin(recordIndex);
            break;
        }
    }
    surfaceIdentity[pixel] = uint2(
        sharedRecordIndex,
        (material.semanticFamily & 0xffu) | ((payloadProfile & 0xffu) << 8u) | ((flags & 0xffffu) << 16u));
    if (sharedRecordIndex == recordIndex)
    {
        surfaceRecords[recordIndex] = record;
    }
}

#endif // MATERIALS_MATERIAL_SURFACE_WRITE_HLSLI
