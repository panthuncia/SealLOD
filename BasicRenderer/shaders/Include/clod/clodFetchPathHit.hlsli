#ifndef CLOD_FETCH_PATH_HIT_HLSLI
#define CLOD_FETCH_PATH_HIT_HLSLI

// The geometry fetch for DXR path hits: a CLAS hit's triangle and surface, with barycentric derivatives from a ray cone.
// The caller defines CLOD_RESOLVE_PATH_HIT and CLOD_RESOLVE_RAY_HIT and declares g_clodRtPackedCluster and
// g_clodRtHitTransformIndex before including this (pathTracingHit.hlsli does).
//
// Split in two around the host's material: ClodFetchPathHitCluster finds the cluster and its material, then
// ClodFetchPathHitSurface decodes the triangle and interpolates it once the host knows whether it wants world derivatives.

#include "include/clod/clodFetch.hlsli"
#include "CLodShaders/CLod/RootConstants/clodRayTracingSetupRootConstants.h"
#include "include/clodRayTracingScene.hlsli"
#include "host/clod_scene.hlsli"

// Barycentric derivatives for a footprint on the triangle's plane: coneWidth across the ray and stretched along it where the
// ray comes in at a grazing angle. Raster's screen derivatives have this shape, so a pixel-sized cone picks the mips it would.
BarycentricDeriv CLodPathHitBarycentrics(float2 barycentrics, float3 edge1WS, float3 edge2WS, float3 rayDirection, float coneWidth, out float3 windingNormalWS)
{
    const float3 areaVector = cross(edge1WS, edge2WS);
    const float areaLengthSq = max(dot(areaVector, areaVector), 1e-20f);
    windingNormalWS = areaVector * rsqrt(areaLengthSq);

    float3 acrossRay = cross(windingNormalWS, rayDirection);
    const float sinIncidenceSq = dot(acrossRay, acrossRay);
    // Head on, every direction on the plane is across the ray, and the cross product above has no length to normalize.
    acrossRay = sinIncidenceSq > 1e-6f ? acrossRay * rsqrt(sinIncidenceSq) : normalize(edge1WS);
    const float incidence = dot(windingNormalWS, rayDirection);
    // Raster's x and y derivatives cross to point away from the viewer, and cotangent_frame_from_derivs takes its sign from that.
    const float3 alongRay = cross(incidence < 0.0f ? -windingNormalWS : windingNormalWS, acrossRay);
    const float3 footprintX = acrossRay * coneWidth;
    const float3 footprintY = alongRay * coneWidth / max(abs(incidence), 0.05f);

    BarycentricDeriv bary;
    bary.m_lambda = float3(1.0f - barycentrics.x - barycentrics.y, barycentrics.x, barycentrics.y);
    const float x1 = dot(cross(footprintX, edge2WS), areaVector) / areaLengthSq;
    const float x2 = dot(cross(edge1WS, footprintX), areaVector) / areaLengthSq;
    const float y1 = dot(cross(footprintY, edge2WS), areaVector) / areaLengthSq;
    const float y2 = dot(cross(edge1WS, footprintY), areaVector) / areaLengthSq;
    bary.m_ddx = float3(-x1 - x2, x1, x2);
    bary.m_ddy = float3(-y1 - y2, y1, y2);
    return bary;
}

// instanceID and instanceIndex are InstanceID() and InstanceIndex(), and clasSlot is ClusterID(). clasInfoDescriptorIndex is
// the pass's CLAS info buffer. Fills the cluster's identity, decode state and material row; false if primitive is past the
// meshlet's triangles (geo.md still says which meshlet).
bool ClodFetchPathHitCluster(
    uint instanceID,
    uint instanceIndex,
    uint clasSlot,
    uint primitive,
    bool frontFace,
    uint clasInfoDescriptorIndex,
    out ClodGeometrySample geo)
{
    geo = (ClodGeometrySample)0;
    geo.isBackface = !frontFace;

    const uint drawRecord = CLodRtInstanceDraw(instanceID);
    g_clodRtHitTransformIndex = CLodRtInstanceTransform(instanceID, instanceIndex);
    StructuredBuffer<CLodRtClasInfo> clasInfo = ResourceDescriptorHeap[clasInfoDescriptorIndex];
    const CLodRtClasInfo info = clasInfo[clasSlot];
    g_clodRtPackedCluster = CLodPackVisibleCluster(0u, drawRecord, info.localMeshlet, CLodRtClasGroup(info), info.slabDescriptor,
        info.pageOffsetUnits << CLOD_PACKED_VISIBLE_CLUSTER_PAGE_OFFSET_SHIFT, CLOD_PACKED_VISIBLE_CLUSTER_INVALID_SHADOW_CLIPMAP_INDEX);

    const MeshletResolveData md = LoadMeshletResolveData(0u);
    geo.md = md;
    geo.packedVisibleCluster = g_clodRtPackedCluster;
    geo.triangleIndex = primitive;
    geo.meshletIndex = md.drawcallAndMeshlet.y;
    geo.geometryGroupIndex = CLodRtClasGroup(info);
    geo.drawRecordIndex = drawRecord;
    geo.assemblyTransformIndex = g_clodRtHitTransformIndex;
    geo.materialSlot = md.materialSlot;
    return primitive < md.triangleCount;
}

// Decodes the hit's triangle and interpolates its surface at barycentrics (the hit's). coneWidth is the footprint's width
// at the hit, in world units. geometricNormalWS is the winding normal on the interpolated normal's side; positionWS is the
// interpolated position, not the ray's.
void ClodFetchPathHitSurface(
    inout ClodGeometrySample geo,
    float2 barycentrics,
    float3 rayDirection,
    float coneWidth,
    bool computeWorldDerivatives)
{
    const uint primitive = geo.triangleIndex;
    const uint3 triIdx = DecodeTriangleCompact(primitive, geo.md);
    g_clodUvRemapTriangle = primitive; // stage 6 step 2: the triangle a UV remap is read for (clodUvRemap.hlsli)
    const ClodResolvedTriangle tri = CLodResolveLoadTriangle(triIdx, geo.md, g_clodRtHitTransformIndex);
    const ClodInstanceTransform obj = ClodHostLoadAssemblyInstanceTransformForDraw(geo.md.objAndMesh.x, g_clodRtHitTransformIndex);
    const float3 edge1WS = mul(float4(tri.p1 - tri.p0, 0.0f), obj.model).xyz;
    const float3 edge2WS = mul(float4(tri.p2 - tri.p0, 0.0f), obj.model).xyz;
    float3 windingNormalWS;
    const BarycentricDeriv bary = CLodPathHitBarycentrics(barycentrics, edge1WS, edge2WS, rayDirection, coneWidth, windingNormalWS);

    geo.triIdx = triIdx;
    geo.tri = tri;
    geo.obj = obj;
    geo.featureFlags = ClodTriangleFeatureFlags(geo.md, tri);
    geo.bary = bary;
    geo.positionBary = bary;
    ClodInterpolateSurface(
        geo,
        tri.p0,
        tri.p1,
        tri.p2,
        bary,
        bary,
        (BarycentricDeriv)0,
        false,
        computeWorldDerivatives,
        false,
        false);
    // Winding alone says nothing on mirrored instances, whose normal matrix keeps normals outward while their edges flip.
    geo.geometricNormalWS = dot(windingNormalWS, geo.normalWS) < 0.0f ? -windingNormalWS : windingNormalWS;
}

// The hit's motion vector against the main camera, from the interpolated position, not the ray's: this and last frame's
// position then differ by object motion alone, where the ray's position would add its own rounding at distance.
float2 ClodFetchPathHitMotionVector(ClodGeometrySample geo)
{
    ConstantBuffer<ClodFrameConstants> perFrame = ClodHostFrameConstants();
    StructuredBuffer<ClodCamera> cameras = ClodHostCameras();
    const ClodCamera camera = cameras[perFrame.mainCameraIndex];
    return ComputeClodMotionVector(
        geo.previousPosOS,
        geo.positionWS,
        geo.obj.prevModel,
        mul(camera.view, camera.unjitteredProjection),
        mul(camera.prevView, camera.prevUnjitteredProjection));
}

#endif // CLOD_FETCH_PATH_HIT_HLSLI
