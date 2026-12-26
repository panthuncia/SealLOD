#ifndef HOST_MATERIALS_PROGRAM_PIXEL_HLSLI
#define HOST_MATERIALS_PROGRAM_PIXEL_HLSLI

// BasicRenderer's pixel resolve for a compiled program's bin (MaterialsShaders/include/materialProgramEvaluation.hlsli;
// docs/material/Materials_Program_Bins.md): CLod's visibility fetch with world derivatives, the instance the pixel's material
// is bound to (the row record's binding by material table row, then Materials::Programs::Rows), and the pixel's identity
// from the material table row. A program's host geometry variants (Reyes patches, voxels) compile
// this with PSO_CLOD_REYES_PATCH or PSO_CLOD_VOXEL, and its ray hit variant (stage 7) with PSO_CLOD_RAY_HIT: the sample is
// a reflection ray's hit (RayTracedReflectionsPass.h). Classification lists a pixel under a program's bin only through its binding
// (materials_classify.hlsli), so every pixel here has one.

#include "MaterialsHost/materials_program_host.hlsli"
#include "MaterialsShaders/include/slabTypes.hlsli"
#if defined(PSO_CLOD_RAY_HIT)
#include "CLodShaders/include/clodFetchPathHit.hlsli"
#endif
#if defined(PSO_CLOD_REYES_PATCH)
#include "include/materials/clodReyesDisplace.hlsli"
#include "include/materials/clodProgramDisplacement.hlsli"

// A micro-triangle corner displaced by this program (clodProgramDisplacement.hlsli), as the dicing
// (clodHostDisplacement.hlsli ClodHostProgramDisplacePatchTriangle) displaced it.
float3 MaterialsProgramDisplaceCorner(ClodGeometrySample geo, MaterialsInstanceRow row, uint instanceRow, uint uvSet,
    ClodCullingCamera camera, PerFrameBuffer perFrame, float3 position, float3 normal, float3 positionWS, float2 uv)
{
    g_materialsHostPointMissingTexture = false;
    const MaterialsHostSample s = MaterialsHostMakePoint(geo, instanceRow, row.program, position, normal, positionWS, uvSet, uv);
    const float value = MaterialsDisplacementAlongNormal(MATERIAL_PROGRAM::EvaluateDisplacement(s, row), MATERIAL_PROGRAM::kDisplacementComponents);
    const float fade = CLodReyesDisplacementFade(perFrame.heightFadeStartDistance, perFrame.heightFadeEndDistance, camera, positionWS);
    return ClodProgramDisplaceCorner(position, normal, g_materialsHostPointMissingTexture ? 0.0f : value, fade);
}

// As the dicing (clodHostDisplacement.hlsli): the row's program displacement entry names the UV set and the instance; the
// material row is not read (OP6.4). A displacement that can change by frame (kDisplacementAnimated) is evaluated again as of the
// last frame, for the motion vector: previous0..2 are those corners, and the result is true. Both use this frame's distance fade,
// so a moving camera gives a still surface no motion of its own.
bool MaterialsProgramDisplacePatch(ClodGeometrySample geo, ClodCamera cam, PerFrameBuffer perFrame, ClodProgramDisplacement program,
    inout float3 p0, inout float3 p1, inout float3 p2, out float3 previous0, out float3 previous1, out float3 previous2)
{
    const uint instanceRow = program.instanceRow;
    const ClodCullingCamera camera = ClodReyesCullingCamera(cam);
    const ClodReyesDisplacementCorners corners = ClodFetchReyesDisplacementCorners(geo, cam.view, program.uvSet);
    const MaterialsInstanceRow row = ClodProgramDisplacementRow(instanceRow);
    const uint uvSet = program.uvSet;
    previous0 = p0;
    previous1 = p1;
    previous2 = p2;
    const bool changed = MATERIAL_PROGRAM::kDisplacementAnimated != 0u
        && (perFrame.materialValuesChanged != 0u || (MATERIAL_PROGRAM::kRequirementsDisplacement & MATERIALS_REQUIRE_TIME) != 0u);
    ClodProgramBeginPatch(true, camera, corners.position0WS, corners.position1WS, corners.position2WS);
    p0 = MaterialsProgramDisplaceCorner(geo, row, instanceRow, uvSet, camera, perFrame, p0, corners.normal0OS, corners.position0WS, corners.uv0);
    ClodProgramPatchCorner(1u);
    p1 = MaterialsProgramDisplaceCorner(geo, row, instanceRow, uvSet, camera, perFrame, p1, corners.normal1OS, corners.position1WS, corners.uv1);
    ClodProgramPatchCorner(2u);
    p2 = MaterialsProgramDisplaceCorner(geo, row, instanceRow, uvSet, camera, perFrame, p2, corners.normal2OS, corners.position2WS, corners.uv2);
    if (MATERIAL_PROGRAM::kDisplacementAnimated != 0u)
    {
        [branch]
        if (changed)
        {
            g_materialsPreviousFrame = true;
            g_materialsPreviousValues = perFrame.materialValuesChanged != 0u;
            ClodProgramPatchCorner(0u);
            previous0 = MaterialsProgramDisplaceCorner(geo, row, instanceRow, uvSet, camera, perFrame, previous0, corners.normal0OS, corners.position0WS, corners.uv0);
            ClodProgramPatchCorner(1u);
            previous1 = MaterialsProgramDisplaceCorner(geo, row, instanceRow, uvSet, camera, perFrame, previous1, corners.normal1OS, corners.position1WS, corners.uv1);
            ClodProgramPatchCorner(2u);
            previous2 = MaterialsProgramDisplaceCorner(geo, row, instanceRow, uvSet, camera, perFrame, previous2, corners.normal2OS, corners.position2WS, corners.uv2);
            g_materialsPreviousFrame = false;
            g_materialsPreviousValues = false;
        }
    }
    ClodProgramEndPatch();
    return changed;
}
#endif

// The pixel's geometry. A Reyes patch is displaced as CLod's dicing displaced it: by this program's displacement
// (EvaluateDisplacement) when the program table marks the row's program displacement live (the row record's displacement entry,
// which the dicing reads too, with its UV set; docs/material/Materials_Cutover.md stage 4c2, OP6.4), otherwise not at all. The
// patch shades with the micro-triangle's normal while CLod's object normal map blend is below 1. A voxel comes complete from the
// fetch; it has no position derivatives, so they are estimated from its UV density (a pixel's object-space size), for coordinate
// bases that read positions.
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
    g_materialsHostRayDirection = hit.direction;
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
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    float3 p0, p1, p2;
    ClodFetchSurfaceCorners(geo, p0, p1, p2);
    const uint materialRow = ClodHostMaterialDataIndex(geo.materialSlot);
    const ClodProgramDisplacement programDisplacement = ClodLoadProgramDisplacement(materialRow);
    bool displacedBefore = false;
    float3 previous0 = p0, previous1 = p1, previous2 = p2;
    if (programDisplacement.caseId != 0u)
    {
        displacedBefore = MaterialsProgramDisplacePatch(geo, cam, perFrame, programDisplacement, p0, p1, p2, previous0, previous1, previous2);
    }
    const float objectNormalMapBlend = saturate(asfloat(VISBUF_REYES_OBJECT_NORMAL_MAP_BLEND_AS_UINT));
    ClodFetchSurface(geo, cam, p0, p1, p2, true, objectNormalMapBlend < 0.999f, displacedBefore, previous0, previous1, previous2);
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
#if defined(MATERIALS_PROGRAM_PROXY)
    // The proxy's bins: the row's proxy instance. A row bound to a program whose Reyes patch or voxel variant is not live yet
    // lists those pixels under the proxy's variant (BrMaterialPrograms.cpp; Materials_Cutover.md stage 14b).
    const uint instance = MaterialsHostProgramProxyInstance(materialDataIndex);
#else
    const uint instance = MaterialsHostProgramInstance(materialDataIndex);
#endif
    if (instance == 0u)
    {
        return false;
    }
    StructuredBuffer<MaterialsInstanceRow> rows = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::Rows)];
    row = rows[instance - 1u];
    input.instanceRow = instance - 1u;
#if defined(PSO_CLOD_RAY_HIT)
    // A ray hit's back face (MaterialsHostTwoSidedFlip).
    MaterialsHostTwoSidedFlip(input.geo, MATERIAL_PROGRAM::kTwoSided, input.geo.isBackface);
#elif !defined(PSO_CLOD_VOXEL)
    MaterialsHostTwoSidedFlip(input.geo, MATERIAL_PROGRAM::kTwoSided, input.geo.derivativesBackFacing);
#endif

    info.motionVector = input.geo.motionVector;
    // The identity hook's indices (materials_surface.hlsli): the record is read at the write, after the evaluation.
    info.identity.instanceTransformIndex = input.geo.instanceTransformIndex;
    info.identity.materialTableIndex = materialDataIndex;
    return true;
}

#if !defined(PSO_CLOD_RAY_HIT) && !defined(PSO_CLOD_REYES_PATCH) && !defined(PSO_CLOD_VOXEL)
// The terrain's depth push (Materials_Overhaul_Plan.md OP7.6b, R5's CS-1; MaterialRasterFlagsDepthOffset): a depth-pushed row's
// triangle pixel has its visibility depth pushed back (CLod's ClodRasterDepthOffset), which CLod's depth copies and culling's
// depth pyramid keep; the evaluation, after the last copy, writes its true depth into the linear depth map lighting reads.
void BrResolvePushedDepth(uint2 pixel, uint materialTableIndex)
{
    ConstantBuffer<ClodFrameConstants> clodFrame = ClodFrame();
    [branch] if (!(clodFrame.depthOffset > 0.0f))
    {
        return;
    }
    StructuredBuffer<MaterialInfo> materials = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerMaterialDataBuffer)];
    [branch] if ((materials[materialTableIndex].materialFlags & MATERIAL_DEPTH_OFFSET) == 0u)
    {
        return;
    }
    Texture2D<uint64_t> visibility = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PrimaryCamera::VisibilityTexture)];
    RWTexture2D<float> linearDepth = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PrimaryCamera::LinearDepthMap)];
    linearDepth[pixel] = ClodRasterDepthOffsetInverse(UnpackVisKeyDepth(visibility[pixel]));
}
#endif

// The identity hook (MATERIALS_HOST_SURFACE_IDENTITY; called after the program's surface write): the pixel's record, read now
// from the indices the resolve kept, then written (materials_surface.hlsli BrWriteSurfaceIdentityRecord); and a depth-pushed
// row's true depth (BrResolvePushedDepth).
void MaterialsHostWriteSurfaceIdentity(uint2 pixel, MaterialsHostSurfaceIdentity identity)
{
    StructuredBuffer<MaterialInfo> materials = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerMaterialDataBuffer)];
    const MaterialInfo material = materials[identity.materialTableIndex];
    const ClodInstanceTransform transform = ClodHostLoadInstanceTransform(identity.instanceTransformIndex);
    SARPSurfaceRecordV1 record;
    record.sourceObjectId = uint2(transform.stableSceneIdLo, transform.stableSceneIdHi); // ClodFetchStableSceneId
    record.sourceMaterialId = material.sourceMaterialId;
    record.materialTableIndex = identity.materialTableIndex;
    record.semanticFamilyAndPayload = material.semanticFamily & 0xffffu; // payload profile 0 (layout 7)
    // The record flags the fixed writer stored (deleted in stage 14d), per material: the surface's with metallic workflow (bit 8),
    // coat (9), fuzz (10) and glint (12), which the host row carries (MaterialManager::CaptureMaterialData, stage 14e).
    record.flags = material.recordFlags | SURFACE_FLAG_SLAB;
    record.diagnosticReason = material.diagnosticReason;
    BrWriteSurfaceIdentityRecord(pixel, record);
#if !defined(PSO_CLOD_RAY_HIT) && !defined(PSO_CLOD_REYES_PATCH) && !defined(PSO_CLOD_VOXEL)
    // Last, behind a uniform test, with the row's flags read here. A test on the record's `material.materialFlags` before the
    // record's loads cost +20% EvaluateMaterialGroupsPass at SaveLab's terrain pose with the push off (OP7.6b; not inspected,
    // likely the record's loads hoisted across the program's evaluation); this form measures as without the hook.
    BrResolvePushedDepth(pixel, identity.materialTableIndex);
#endif
}

#if defined(MATERIALS_PROGRAM_DEFAULTS_VIEW)
#include "include/materials/materialDebugViews.hlsli"
// The provider defaults view (materialProgramEvaluation.hlsli; the bin's debug variant, BrMaterialEvaluationProgramDefines),
// under its output type only.
void MaterialsHostWriteProgramDefaults(uint2 pixel, bool defaulted)
{
    if (BrMaterialDebugView() == MATERIALS_DEBUG_VIEW_PROVIDER_DEFAULTS)
    {
        BrWriteMaterialDebugValue(pixel, defaulted ? MATERIALS_DEBUG_DEFAULT_MARKED : MATERIALS_DEBUG_DEFAULT_CLEAR);
    }
}
#endif

#endif // HOST_MATERIALS_PROGRAM_PIXEL_HLSLI
