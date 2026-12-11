#ifndef HOST_MATERIALS_PROGRAM_PIXEL_HLSLI
#define HOST_MATERIALS_PROGRAM_PIXEL_HLSLI

// BasicRenderer's pixel resolve for a compiled program's bin (MaterialsShaders/include/materialProgramEvaluation.hlsli;
// docs/material/Materials_Program_Bins.md): CLod's visibility fetch with world derivatives, the instance the pixel's material
// is bound to (Materials::Programs::Bindings by material table row, then Materials::Programs::Rows), and the pixel's identity
// from the material table row. A program's host geometry variants (Reyes patches, voxels) compile
// this with PSO_CLOD_REYES_PATCH or PSO_CLOD_VOXEL, and its ray hit variant (stage 7) with PSO_CLOD_RAY_HIT: the sample is
// a reflection ray's hit (RayTracedReflectionsPass.h). Classification lists a pixel under a program's bin only through its binding
// (materials_classify.hlsli), so every pixel here has one.

#include "MaterialsHost/materials_program_host.hlsli"
#if defined(PSO_CLOD_RAY_HIT)
#include "CLodShaders/include/clodFetchPathHit.hlsli"
#endif
#if defined(PSO_CLOD_REYES_PATCH)
#include "include/materials/clodReyesDisplace.hlsli"
#include "include/materials/clodProgramDisplacement.hlsli"

// A micro-triangle corner displaced by this program (clodProgramDisplacement.hlsli), as the dicing's program path
// (clodHostDisplacement.hlsli ClodHostProgramDisplacePatchTriangle) displaced it.
float3 MaterialsProgramDisplaceCorner(ClodGeometrySample geo, MaterialsInstanceRow row, uint instanceRow, uint uvSet, float scale,
    ClodCullingCamera camera, PerFrameBuffer perFrame, float3 position, float3 normal, float3 positionWS, float2 uv)
{
    g_materialsHostPointMissingTexture = false;
    const MaterialsHostSample s = MaterialsHostMakePoint(geo, instanceRow, row.program, position, normal, positionWS, uvSet, uv);
    const float value = MATERIAL_PROGRAM::EvaluateDisplacement(s, row).x;
    const float fade = CLodReyesDisplacementFade(perFrame.heightFadeStartDistance, perFrame.heightFadeEndDistance, camera, positionWS);
    return ClodProgramDisplaceCorner(position, normal, g_materialsHostPointMissingTexture ? 0.0f : value, scale, fade);
}

void MaterialsProgramDisplacePatch(ClodGeometrySample geo, ClodCamera cam, PerFrameBuffer perFrame, MaterialInfo material, uint instanceRow,
    inout float3 p0, inout float3 p1, inout float3 p2)
{
    // As the dicing: the fixed row's switches, and no displacement while the atlas height is not resident.
    if (!ReyesGeometricDisplacementEnabled(material) || material.heightMapIndex == 0u)
    {
        return;
    }
    const ClodCullingCamera camera = ClodReyesCullingCamera(cam);
    const ClodReyesDisplacementCorners corners = ClodFetchReyesDisplacementCorners(geo, cam.view, material.heightUvSetIndex);
    const MaterialsInstanceRow row = ClodProgramDisplacementRow(instanceRow);
    const float scale = ReyesGeometricDisplacementGlobalScale(material);
    const uint uvSet = material.heightUvSetIndex;
    p0 = MaterialsProgramDisplaceCorner(geo, row, instanceRow, uvSet, scale, camera, perFrame, p0, corners.normal0OS, corners.position0WS, corners.uv0);
    p1 = MaterialsProgramDisplaceCorner(geo, row, instanceRow, uvSet, scale, camera, perFrame, p1, corners.normal1OS, corners.position1WS, corners.uv1);
    p2 = MaterialsProgramDisplaceCorner(geo, row, instanceRow, uvSet, scale, camera, perFrame, p2, corners.normal2OS, corners.position2WS, corners.uv2);
}
#endif

// The pixel's geometry. A Reyes patch is displaced as CLod's dicing displaced it: by this program's displacement
// (EvaluateDisplacement) when the program table marks the row's program displacement live (Materials::Programs::Displacement,
// which the dicing reads too; docs/material/Materials_Cutover.md stage 4c2), otherwise by the fixed path's material row, through
// the same code as the dicing (clodReyesDisplace.hlsli). The patch shades with the micro-triangle's normal while CLod's object normal map blend is below 1. A voxel comes complete from the fetch; it has no position derivatives, so they are estimated from its UV
// density (a pixel's object-space size), for coordinate bases that read positions.
bool MaterialsProgramFetch(uint64_t visibility, uint2 pixel, ClodCamera cam, out ClodGeometrySample geo)
{
#if defined(PSO_CLOD_RAY_HIT)
    // A reflection ray's hit (stage 7): the hit's triangle at its barycentrics, with derivatives from the ray cone
    // (clodFetchPathHit.hlsli CLodPathHitBarycentrics: coneWidth across the ray, stretched along it at grazing angles).
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    StructuredBuffer<CLodRtReflectionHit> hits = ResourceDescriptorHeap[MATERIALS_HOST_RAY_HITS_BUFFER];
    const CLodRtReflectionHit hit = hits[pixel.y * perFrame.screenResX + pixel.x];
    geo = (ClodGeometrySample)0;
    if (hit.drawRecord == CLOD_RT_REFLECTION_NO_HIT)
    {
        return false;
    }
    g_clodRtPackedCluster = hit.packedCluster;
    g_clodRtHitTransformIndex = hit.transformIndex;
    g_clodRtBarycentrics = hit.barycentrics;
    g_clodRtConeWidth = hit.coneWidth;
    geo.isBackface = hit.frontFace == 0u;
    geo.pixel = pixel;
    const MeshletResolveData md = LoadMeshletResolveData(0u);
    geo.md = md;
    geo.packedVisibleCluster = hit.packedCluster;
    geo.triangleIndex = hit.primitive;
    geo.meshletIndex = md.drawcallAndMeshlet.y;
    geo.geometryGroupIndex = CLodVisibleClusterGroupID(hit.packedCluster);
    geo.drawRecordIndex = hit.drawRecord;
    geo.instanceTransformIndex = ClodHostLoadDrawRecord(md.objAndMesh.x).instanceTransformIndex; // ClodFetchStableSceneId
    geo.assemblyTransformIndex = hit.transformIndex;
    geo.linearDepth = hit.t;
    geo.materialSlot = md.materialSlot;
    if (hit.primitive >= md.triangleCount)
    {
        return false;
    }
    ClodFetchPathHitSurface(geo, hit.barycentrics, hit.direction, hit.coneWidth, true);
    return true;
#elif defined(PSO_CLOD_REYES_PATCH)
    if (!ClodFetchVisKey(visibility, pixel, false, cam, geo))
    {
        return false;
    }
    StructuredBuffer<MaterialInfo> materials = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerMaterialDataBuffer)];
    const MaterialInfo material = materials[ClodHostMaterialDataIndex(geo.materialSlot)];
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    float3 p0, p1, p2;
    ClodFetchSurfaceCorners(geo, p0, p1, p2);
    const uint materialRow = ClodHostMaterialDataIndex(geo.materialSlot);
    const uint2 programDisplacement = (material.materialFlags & MATERIAL_TERRAIN) == 0u ? ClodProgramDisplacementBinding(materialRow) : 0u.xx;
    if (programDisplacement.x != 0u)
    {
        MaterialsProgramDisplacePatch(geo, cam, perFrame, material, programDisplacement.y, p0, p1, p2);
    }
    else
    {
        // Content displaces only through its program (stage 14b): the fixed atlas path is terrain's (as the dicing,
        // clodHostDisplacement.hlsli ClodHostDisplacesFixed).
        ClodReyesDisplacePatch(geo, cam, perFrame,
            material.geometricDisplacementEnabled != 0u && (material.materialFlags & MATERIAL_TERRAIN) != 0u, material.heightUvSetIndex,
            ClodReyesDisplacementInfo(material), p0, p1, p2);
    }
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
    uint instance = binding.x;
#if defined(MATERIALS_PROGRAM_PROXY)
    // The proxy's bins: the row's proxy instance. A row bound to a program whose Reyes patch or voxel variant is not live yet
    // lists those pixels under the proxy's variant (BrMaterialPrograms.cpp; Materials_Cutover.md stage 14b).
    StructuredBuffer<uint> proxies = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::ProxyRows)];
    if (proxies[materialDataIndex] != 0u)
    {
        instance = proxies[materialDataIndex];
    }
#endif
    if (instance == 0u)
    {
        return false;
    }
    row = rows[instance - 1u];
    input.instanceRow = instance - 1u;
#if defined(PSO_CLOD_RAY_HIT)
    // A two-sided program's back face, hit by a ray, shades the side facing the ray: the normals turn over, as in raster below.
    if (MATERIAL_PROGRAM::kTwoSided != 0u && input.geo.isBackface)
    {
        input.geo.normalWS = -input.geo.normalWS;
        input.geo.normalOS = -input.geo.normalOS;
    }
#elif !defined(PSO_CLOD_VOXEL)
    // A two-sided program seen from behind shades the side facing the viewer: the interpolated normals turn over, and with
    // them the cotangent frames built from them, so a normal map's result turns over too (the fixed resolve's
    // VISUTIL_DOUBLE_SIDED_GBUFFER_RESOLVE; docs/material/Materials_Cutover.md stage 5b, D7).
    if (MATERIAL_PROGRAM::kTwoSided != 0u && input.geo.derivativesBackFacing)
    {
        input.geo.normalWS = -input.geo.normalWS;
        input.geo.normalOS = -input.geo.normalOS;
    }
#endif

    StructuredBuffer<MaterialInfo> materials = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerMaterialDataBuffer)];
    const MaterialInfo material = materials[materialDataIndex];
    info.motionVector = input.geo.motionVector;
    info.semanticFamily = material.semanticFamily;
    info.record.sourceObjectId = ClodFetchStableSceneId(input.geo);
    info.record.sourceMaterialId = material.sourceMaterialId;
    info.record.materialTableIndex = materialDataIndex;
    info.record.semanticFamilyAndPayload = material.semanticFamily & 0xffffu; // payload profile 0 (layout 7)
    // The record flags the fixed writer stored (deleted in stage 14d), per material: metallic workflow (bit 8; the fixed writer
    // also cleared it where a metalness texel was 0), coat (9), fuzz (10), glint (12).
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
