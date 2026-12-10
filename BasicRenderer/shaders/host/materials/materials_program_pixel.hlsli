#ifndef HOST_MATERIALS_PROGRAM_PIXEL_HLSLI
#define HOST_MATERIALS_PROGRAM_PIXEL_HLSLI

// BasicRenderer's pixel resolve for a compiled program's bin (MaterialsShaders/include/materialProgramEvaluation.hlsli;
// docs/material/Materials_Program_Bins.md): CLod's visibility fetch with world derivatives, the instance the pixel's material
// is bound to (Materials::Programs::Bindings by material table row, then Materials::Programs::Rows), and the pixel's identity
// from the material table row. Classification lists a pixel under a program's bin only through its binding
// (materials_classify.hlsli), so every pixel here has one.

#include "MaterialsHost/materials_program_host.hlsli"

#ifndef SURFACE_FLAG_SLAB
#define SURFACE_FLAG_SLAB (1u << 14u) // slabTypes.hlsli
#endif

bool MaterialsHostResolveProgramPixel(uint2 pixel, uint64_t visibility, out MaterialsHostKernelInput input, out MaterialsInstanceRow row,
    out MaterialsProgramPixel info)
{
    input = (MaterialsHostKernelInput)0;
    row = (MaterialsInstanceRow)0;
    info = (MaterialsProgramPixel)0;
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    StructuredBuffer<ClodCamera> cameras = ClodHostCameras();
    const ClodCamera cam = cameras[perFrame.mainCameraIndex];
    if (!ClodFetchVisSample(visibility, pixel, false, cam, input.geo))
    {
        return false;
    }
    const uint materialDataIndex = ClodHostMaterialDataIndex(input.geo.materialSlot);
    StructuredBuffer<uint2> bindings = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::Bindings)];
    StructuredBuffer<MaterialsInstanceRow> rows = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::Rows)];
    const uint2 binding = bindings[materialDataIndex];
    if (binding.x == 0u)
    {
        return false;
    }
    row = rows[binding.x - 1u];
    input.instanceRow = binding.x - 1u;

    StructuredBuffer<MaterialInfo> materials = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerMaterialDataBuffer)];
    const MaterialInfo material = materials[materialDataIndex];
    info.motionVector = input.geo.motionVector;
    info.semanticFamily = material.semanticFamily;
    info.record.sourceObjectId = ClodFetchStableSceneId(input.geo);
    info.record.sourceMaterialId = material.sourceMaterialId;
    info.record.materialTableIndex = materialDataIndex;
    info.record.semanticFamilyAndPayload = material.semanticFamily & 0xffffu; // payload profile 0 (layout 7)
    // The fixed writer's record flags (materialSurfaceWrite.hlsli), per material: metallic workflow (bit 8; the fixed writer
    // also clears it where a metalness texel is 0), coat (9), fuzz (10), glint (12).
    float coatWeight = 0.0f;
    float fuzzWeight = 0.0f;
    if (material.openPBRMaterialDataIndex != 0xFFFFFFFFu)
    {
        StructuredBuffer<OpenPBRMaterialInfo> openPBR = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerMaterialOpenPBRDataBuffer)];
        const OpenPBRMaterialInfo layers = openPBR[material.openPBRMaterialDataIndex];
        coatWeight = layers.coatWeight;
        fuzzWeight = layers.fuzzWeight;
    }
    const uint layerFlags = (material.metallicFactor > 0.0f ? (1u << 8u) : 0u) | (coatWeight > 0.0f ? (1u << 9u) : 0u) |
        (fuzzWeight > 0.0f ? (1u << 10u) : 0u) | (material.glintEnabled != 0u ? (1u << 12u) : 0u);
    info.record.flags = material.surfaceFlags | layerFlags | SURFACE_FLAG_SLAB;
    info.record.diagnosticReason = material.diagnosticReason;
    return true;
}

#endif // HOST_MATERIALS_PROGRAM_PIXEL_HLSLI
