#ifndef HOST_MATERIALS_PROGRAM_PIXEL_HLSLI
#define HOST_MATERIALS_PROGRAM_PIXEL_HLSLI

// BasicRenderer's pixel resolve for a compiled program's bin (MaterialsShaders/include/materialProgramEvaluation.hlsli;
// docs/material/Materials_Program_Bins.md): CLod's visibility fetch with world derivatives, the instance the pixel's material
// is bound to (Materials::Programs::Bindings by material table row, then Materials::Programs::Rows), and the pixel's identity
// from the material table row. A program's host geometry variants (Reyes patches, voxels) compile
// this with PSO_CLOD_REYES_PATCH or PSO_CLOD_VOXEL. Classification lists a pixel under a program's bin only through its binding
// (materials_classify.hlsli), so every pixel here has one.

#include "MaterialsHost/materials_program_host.hlsli"
#if defined(PSO_CLOD_REYES_PATCH)
#include "include/materials/clodReyesDisplace.hlsli"
#endif

// The pixel's geometry. A Reyes patch is displaced as CLod's dicing displaced it. The dicing displaces by the fixed path's
// material row (clodHostDisplacement.hlsli), so the fetch does too, through the same code (clodReyesDisplace.hlsli). Since
// stage 4c the program exports the same displacement (EvaluateDisplacement: the description's min and max, the height map), but
// nothing calls it yet: the dicing and this fetch move to it together (docs/material/Materials_Cutover.md stage 4c, "Open"), so
// the two never disagree. The patch shades with the micro-triangle's normal while CLod's object normal map blend is below 1. A voxel comes complete from the fetch; it has no position derivatives, so they are estimated from its UV
// density (a pixel's object-space size), for coordinate bases that read positions.
bool MaterialsProgramFetch(uint64_t visibility, uint2 pixel, ClodCamera cam, out ClodGeometrySample geo)
{
#if defined(PSO_CLOD_REYES_PATCH)
    if (!ClodFetchVisKey(visibility, pixel, false, cam, geo))
    {
        return false;
    }
    StructuredBuffer<MaterialInfo> materials = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerMaterialDataBuffer)];
    const MaterialInfo material = materials[ClodHostMaterialDataIndex(geo.materialSlot)];
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    float3 p0, p1, p2;
    ClodFetchSurfaceCorners(geo, p0, p1, p2);
    ClodReyesDisplacePatch(geo, cam, perFrame, material.geometricDisplacementEnabled != 0u, material.heightUvSetIndex,
        ClodReyesDisplacementInfo(material), p0, p1, p2);
    const float objectNormalMapBlend = saturate(asfloat(VISBUF_REYES_OBJECT_NORMAL_MAP_BLEND_AS_UINT));
    ClodFetchSurface(geo, cam, p0, p1, p2, true, objectNormalMapBlend < 0.999f);
    return true;
#elif defined(PSO_CLOD_VOXEL)
    if (!ClodFetchVisSample(visibility, pixel, false, cam, geo))
    {
        return false;
    }
    if (geo.voxelUvDensity.x > 0.0f && geo.voxelUv.dUVdx.x > 0.0f)
    {
        const float objectUnitsPerPixel = geo.voxelUv.dUVdx.x / geo.voxelUvDensity.x;
        const float worldUnitsPerObjectUnit = length(geo.obj.model[0].xyz);
        const float3 right = float3(cam.viewInverse._11, cam.viewInverse._12, cam.viewInverse._13);
        const float3 up = float3(cam.viewInverse._21, cam.viewInverse._22, cam.viewInverse._23);
        geo.dpdxWS = right * (objectUnitsPerPixel * worldUnitsPerObjectUnit);
        geo.dpdyWS = -up * (objectUnitsPerPixel * worldUnitsPerObjectUnit);
        geo.dpdxOS = float3(objectUnitsPerPixel, 0.0f, 0.0f);
        geo.dpdyOS = float3(0.0f, objectUnitsPerPixel, 0.0f);
    }
    return true;
#else
    return ClodFetchVisSample(visibility, pixel, false, cam, geo);
#endif
}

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
    if (!MaterialsProgramFetch(visibility, pixel, cam, input.geo))
    {
        return false;
    }
    const uint materialDataIndex = ClodHostMaterialDataIndex(input.geo.materialSlot);
    StructuredBuffer<uint4> bindings = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::Bindings)];
    StructuredBuffer<MaterialsInstanceRow> rows = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::Rows)];
    const uint4 binding = bindings[materialDataIndex];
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
