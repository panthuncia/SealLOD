#ifndef CLOD_FETCH_HLSLI
#define CLOD_FETCH_HLSLI

// CLod's geometry fetch: what a visibility buffer pixel, a ray hit or a path hit says about the surface there, decoded from the
// cluster pages without evaluating a material. Material evaluation (BR's clodResolveCommon.hlsli and pathTracingHit.hlsli)
// consumes the ClodGeometrySample this produces. This is the seed of the CLod module's public HLSL API.
//
// It includes no material header. It still includes BR headers for the scene structs and their loaders (structs,
// instance draw records, skinning), the page, visible cluster and visibility key formats, and the visUtil root constants;
// later steps of the module plan replace those with module-owned inputs.
//
// Variants, chosen by defines the caller sets before including this:
// - Visibility key (default): ClodFetchVisKey, then ClodFetchSurface. PSO_CLOD_REYES_PATCH resolves Reyes patch keys
//   (ClodFetchReyesPatchPositions between the two), PSO_CLOD_VOXEL voxel keys (ClodFetchVisKey does the whole fetch).
// - Ray hit (CLOD_RESOLVE_RAY_HIT): the same entry points, with the cluster, transform, barycentrics and cone width taken from
//   g_clodRtPackedCluster, g_clodRtHitTransformIndex, g_clodRtBarycentrics and g_clodRtConeWidth, which the caller declares
//   and sets.
// - Path hit (CLOD_RESOLVE_PATH_HIT): clodFetchPathHit.hlsli. The visibility key entry points are not compiled.
//
// The fetch is split where the host's material decides what geometry it needs: whether world-space derivatives are worth
// computing, Reyes displacement of the patch positions, and whether a Reyes patch shades with its geometric normal. A host
// that needs none of that calls ClodFetchVisSample.

#include "include/structs.hlsli"
#include "include/cbuffers.hlsli"
#include "Common/defines.h"
#include "include/loadingUtils.hlsli"
#include "include/vertex.hlsli"
#include "include/vertexLayout.hlsli"
#include "include/clodStructs.hlsli"
#include "include/clodPageAccess.hlsli"
#include "host/clod_scene.hlsli"
#include "include/skinningCommon.hlsli"
#include "include/visibilityPacking.hlsli"
#include "include/visibleClusterPacking.hlsli"
#include "include/reyesPatchDomain.hlsli"
#include "PerPassRootConstants/visUtilRootConstants.h"
#include "include/clodUvRemap.hlsli"
#include "include/clodBarycentrics.hlsli"
#include "include/clodResolveMeshlet.hlsli"
#include "include/clodResolveReyes.hlsli"
#include "include/clod/clodFetchVoxel.hlsli"
// The material slot and ClodGeometrySample::featureFlags' bits (CLOD_GEOMETRY_FEATURE_*).
#include "include/clod/clodMaterialSlot.hlsli"

// One UV set at the sample, with its screen derivatives.
struct ClodUvSample
{
    float2 uv;
    float2 dUVdx;
    float2 dUVdy;
};

// The attributes of one triangle's three vertices, skinned under PSO_CLOD_SKINNING.
struct ClodResolvedTriangle
{
    float3 p0, p1, p2;
    float3 previousP0, previousP1, previousP2;
    float3 n0, n1, n2;
    float4 t0, t1, t2;
    float3 c0, c1, c2;
    bool hasVertexColor;
};

struct ClodGeometrySample
{
    // Which surface this is.
    float linearDepth;            // From the visibility key; 0 for path hits.
    uint2 pixel;                  // The pixel the key was read at; 0 for path hits.
    float2 winSize;               // The screen size barycentrics were computed against; 0 for path hits.
    uint visibleClusterIndex;     // Index into the visible cluster buffer (Reyes: the patch's source cluster); 0 for ray and path hits.
    uint4 packedVisibleCluster;
    uint triangleIndex;           // Meshlet-local triangle (Reyes: the source triangle; voxels: the cube in the cluster).
    uint meshletIndex;            // The cluster's meshlet in its page (voxels: the cluster in its voxel page).
    uint geometryGroupIndex;
    uint drawRecordIndex;         // The instance draw record (ClodMeshTemplate row).
    uint instanceTransformIndex;  // Vis keys only: the instance's PerInstanceTransformBuffer row (ClodFetchStableSceneId).
    uint assemblyTransformIndex;  // The part portal occurrence's assembly transform, or CLOD_ASSEMBLY_TRANSFORM_SENTINEL.
    uint featureFlags;            // CLOD_GEOMETRY_FEATURE_*.
    bool isBackface;              // The key was resolved as a back face: triangle corners 1 and 2 are swapped.
    bool derivativesBackFacing;   // The barycentric derivatives wind clockwise (double-sided resolve).

    // The material the surface draws with, as an opaque slot (clod/clodMaterialSlot.hlsli, CLodResolveMaterialSlot). The
    // host reads its material through host/clod_material.hlsli; CLod does not.
    uint materialSlot;

    // Decode state, for UV sets (ClodFetchUvSet) and other per-vertex streams read after the fetch.
    MeshletResolveData md;
    uint3 triIdx;                 // Meshlet-local vertices, in the order the barycentrics weight them.
    ClodResolvedTriangle tri;
    ClodInstanceTransform obj;          // Vis keys fill only model; path hits fill the whole row.

    // Reyes patches: the patch's domain on the source triangle, the micro-triangle's domain on the patch, and the
    // micro-triangle's corners as source triangle barycentrics.
    float3 patchDomain0, patchDomain1, patchDomain2;
    float3 microTrianglePatchDomain0, microTrianglePatchDomain1, microTrianglePatchDomain2;
    float3 sourcePatchBary0, sourcePatchBary1, sourcePatchBary2;

    // Barycentrics with their screen derivatives. bary weighs the source triangle (tri, triIdx); positionBary weighs the
    // corners positions were interpolated from (a Reyes micro-triangle; otherwise equal to bary).
    BarycentricDeriv bary;
    BarycentricDeriv positionBary;

    // The surface.
    float3 posOS;
    float3 previousPosOS;
    float3 dpdxOS;
    float3 dpdyOS;
    float3 positionWS;
    float3 positionVS;            // Vis keys and voxels only.
    float3 dpdxWS;                // Zero unless the fetch was asked for world derivatives.
    float3 dpdyWS;
    float3 normalOS;              // The shading normal (Reyes may replace the interpolated one with the geometric one).
    float3 normalWS;
    float3 interpolatedNormalWS;  // The interpolated vertex normal, before any Reyes geometric normal.
    float3 geometricNormalWS;     // The triangle's winding normal, on the same side as normalWS.
    float3x3 normalMatrix;        // Object to world for normals.
    float4 tangentWS;             // w: bitangent sign. (1, 0, 0, 0) without a tangent frame.
    float3 vertexColor;
    float2 motionVector;          // NDC, current minus previous. Path hits: ClodFetchPathHitMotionVector.

    // Voxels: the voxel's single UV set, its UV density, and its coverage.
    ClodUvSample voxelUv;
    float2 voxelUvDensity;
    float voxelOpacity;
};

// transpose(inverse(m)) for a row-vector model: row i of the cofactor matrix is the cross product of the other two rows.
// Equal to transpose((float3x3)modelInverse), mirrored models included; a degenerate model keeps the unscaled cofactors.
float3x3 CLodNormalMatrixFromModel(float3x3 m)
{
    const float3 c0 = cross(m[1], m[2]);
    const float3 c1 = cross(m[2], m[0]);
    const float3 c2 = cross(m[0], m[1]);
    const float det = dot(m[0], c0);
    const float invDet = abs(det) > 1.0e-30f ? rcp(det) : 1.0f;
    return float3x3(c0 * invDet, c1 * invDet, c2 * invDet);
}

// Reyes patches write a patch index to the visibility buffer. This swaps it for the source cluster
// and triangle, and finds which part of that triangle the micro-triangle covers.
bool CLodResolvePatchKey(
    inout uint clusterIndex,
    inout uint meshletTriangleIndex,
    inout float3 patchDomain0,
    inout float3 patchDomain1,
    inout float3 patchDomain2,
    inout float3 microTrianglePatchDomain0,
    inout float3 microTrianglePatchDomain1,
    inout float3 microTrianglePatchDomain2)
{
    const uint reyesMicroTriangleIndex = meshletTriangleIndex;
#if defined(PSO_CLOD_REYES_PATCH)
    if (clusterIndex < VISBUF_REYES_PATCH_INDEX_BASE || VISBUF_REYES_DICE_QUEUE_DESCRIPTOR_INDEX == 0xFFFFFFFFu)
    {
        return false;
    }
    if (clusterIndex >= VISBUF_REYES_PATCH_INDEX_BASE && VISBUF_REYES_DICE_QUEUE_DESCRIPTOR_INDEX != 0xFFFFFFFFu)
    {
        StructuredBuffer<CLodReyesDiceQueueEntry> diceQueue = ResourceDescriptorHeap[VISBUF_REYES_DICE_QUEUE_DESCRIPTOR_INDEX];
        if (VISBUF_REYES_TESS_TABLE_CONFIGS_DESCRIPTOR_INDEX == 0xFFFFFFFFu ||
            VISBUF_REYES_TESS_TABLE_VERTICES_DESCRIPTOR_INDEX == 0xFFFFFFFFu ||
            VISBUF_REYES_TESS_TABLE_TRIANGLES_DESCRIPTOR_INDEX == 0xFFFFFFFFu)
        {
            return false;
        }

        StructuredBuffer<CLodReyesTessTableConfigEntry> tessTableConfigs = ResourceDescriptorHeap[VISBUF_REYES_TESS_TABLE_CONFIGS_DESCRIPTOR_INDEX];
        StructuredBuffer<uint> tessTableVertices = ResourceDescriptorHeap[VISBUF_REYES_TESS_TABLE_VERTICES_DESCRIPTOR_INDEX];
        StructuredBuffer<uint> tessTableTriangles = ResourceDescriptorHeap[VISBUF_REYES_TESS_TABLE_TRIANGLES_DESCRIPTOR_INDEX];
        CLodReyesDiceQueueEntry diceEntry = diceQueue[clusterIndex - VISBUF_REYES_PATCH_INDEX_BASE];
        clusterIndex = diceEntry.visibleClusterIndex;
        meshletTriangleIndex = diceEntry.sourcePrimitiveAndSplitConfig & 0xFFFFu;
        patchDomain0 = ReyesDecodeBarycentrics(diceEntry.domainVertex0UV);
        patchDomain1 = ReyesDecodeBarycentrics(diceEntry.domainVertex1UV);
        patchDomain2 = ReyesDecodeBarycentrics(diceEntry.domainVertex2UV);

        const uint microTriangleCount = ReyesGetDicePatchMicroTriangleCount(tessTableConfigs, diceEntry);
        if (reyesMicroTriangleIndex >= microTriangleCount)
        {
            return false;
        }

        ReyesDecodeMicroTrianglePatchDomain(
            tessTableConfigs,
            tessTableVertices,
            tessTableTriangles,
            reyesMicroTriangleIndex,
            diceEntry,
            microTrianglePatchDomain0,
            microTrianglePatchDomain1,
            microTrianglePatchDomain2);
    }
#else
    if (clusterIndex >= VISBUF_REYES_PATCH_INDEX_BASE)
    {
        return false;
    }
#endif

    return true;
}

ClodResolvedTriangle CLodResolveLoadTriangle(uint3 triIdx, MeshletResolveData md, uint assemblyTransformIndex)
{
    ClodResolvedTriangle tri;
    tri.p0 = DecodeCompressedPosition(triIdx.x, md);
    tri.p1 = DecodeCompressedPosition(triIdx.y, md);
    tri.p2 = DecodeCompressedPosition(triIdx.z, md);
    tri.previousP0 = tri.p0;
    tri.previousP1 = tri.p1;
    tri.previousP2 = tri.p2;
    tri.n0 = DecodeCompressedNormal(triIdx.x, md);
    tri.n1 = DecodeCompressedNormal(triIdx.y, md);
    tri.n2 = DecodeCompressedNormal(triIdx.z, md);
    tri.t0 = DecodeCompressedTangentFrame(triIdx.x, tri.n0, md);
    tri.t1 = DecodeCompressedTangentFrame(triIdx.y, tri.n1, md);
    tri.t2 = DecodeCompressedTangentFrame(triIdx.z, tri.n2, md);
    tri.c0 = 1.0f.xxx;
    tri.c1 = 1.0f.xxx;
    tri.c2 = 1.0f.xxx;
#if defined(PSO_CLOD_VERTEX_COLOR)
    tri.hasVertexColor = true;
    tri.c0 = DecodeCompressedColor(triIdx.x, md);
    tri.c1 = DecodeCompressedColor(triIdx.y, md);
    tri.c2 = DecodeCompressedColor(triIdx.z, md);
#else
    tri.hasVertexColor = (md.pageAttributeMask & CLOD_PAGE_ATTRIBUTE_COLOR) != 0u;
    if (tri.hasVertexColor)
    {
        tri.c0 = DecodeCompressedColor(triIdx.x, md);
        tri.c1 = DecodeCompressedColor(triIdx.y, md);
        tri.c2 = DecodeCompressedColor(triIdx.z, md);
    }
#endif
#if defined(PSO_CLOD_SKINNING)
    ApplyPreviousClodSkinningToPosition(triIdx.x, md, assemblyTransformIndex, tri.previousP0);
    ApplyPreviousClodSkinningToPosition(triIdx.y, md, assemblyTransformIndex, tri.previousP1);
    ApplyPreviousClodSkinningToPosition(triIdx.z, md, assemblyTransformIndex, tri.previousP2);
    ApplyClodSkinningToFrame(triIdx.x, md, assemblyTransformIndex, tri.p0, tri.n0, tri.t0);
    ApplyClodSkinningToFrame(triIdx.y, md, assemblyTransformIndex, tri.p1, tri.n1, tri.t1);
    ApplyClodSkinningToFrame(triIdx.z, md, assemblyTransformIndex, tri.p2, tri.n2, tri.t2);
#endif

    return tri;
}

// The feature flags a triangle fetch knows once its triangle is loaded.
uint ClodTriangleFeatureFlags(MeshletResolveData md, ClodResolvedTriangle tri)
{
    uint flags = 0u;
#if defined(PSO_CLOD_SKINNING)
    if ((md.meshInfo.y & VERTEX_SKINNED) != 0u)
    {
        flags |= CLOD_GEOMETRY_FEATURE_SKINNED;
    }
#endif
    if (tri.hasVertexColor)
    {
        flags |= CLOD_GEOMETRY_FEATURE_VERTEX_COLOR;
    }
    if ((md.pageAttributeMask & CLOD_PAGE_ATTRIBUTE_TANGENT_FRAME) != 0u)
    {
        flags |= CLOD_GEOMETRY_FEATURE_TANGENT_FRAME;
    }
#if defined(PSO_CLOD_REYES_PATCH)
    flags |= CLOD_GEOMETRY_FEATURE_REYES_PATCH;
#endif
#if defined(PSO_TERRAIN)
    flags |= CLOD_GEOMETRY_FEATURE_TERRAIN;
#endif
    return flags;
}

// Interpolates the surface at bary from the triangle in geo (geo.tri, geo.obj.model, geo.md). evalPos0..2 are the corners
// positionBary weighs: the triangle's own, or a Reyes micro-triangle's. computeWorldDerivatives fills dpdxWS and dpdyWS.
// useReyesGeometricNormal shades with the corners' geometric normal, turned to the interpolated normal's side.
void ClodInterpolateSurface(
    inout ClodGeometrySample geo,
    float3 evalPos0,
    float3 evalPos1,
    float3 evalPos2,
    BarycentricDeriv bary,
    BarycentricDeriv positionBary,
    BarycentricDeriv sourceDerivativeBary,
    bool useSourceDerivativeBary,
    bool computeWorldDerivatives,
    bool isReyesPatch,
    bool useReyesGeometricNormal)
{
    const ClodResolvedTriangle tri = geo.tri;

    float3 interpPosX = InterpolateWithDeriv(positionBary, evalPos0.x, evalPos1.x, evalPos2.x);
    float3 interpPosY = InterpolateWithDeriv(positionBary, evalPos0.y, evalPos1.y, evalPos2.y);
    float3 interpPosZ = InterpolateWithDeriv(positionBary, evalPos0.z, evalPos1.z, evalPos2.z);

    float3 posOS = float3(interpPosX.x, interpPosY.x, interpPosZ.x);
    // Use the same source-triangle barycentrics at the previous palette. This
    // captures skeletal deformation instead of treating the current skinned
    // object-space position as though it also existed last frame.
    float3 previousPosOS =
        tri.previousP0 * bary.m_lambda.x +
        tri.previousP1 * bary.m_lambda.y +
        tri.previousP2 * bary.m_lambda.z;
#if !defined(PSO_CLOD_SKINNING)
    // Static Reyes patches resolve the current position from the displaced
    // micro-triangle surface. Reprojecting against the undisplaced source
    // triangle gives DLSS/TAA a bogus per-frame velocity equal to the static
    // displacement offset, which shows up as jitter/swimming when camera jitter
    // is enabled. For non-skinned objects, the same displaced object-space
    // surface existed last frame; obj.prevModel still accounts for object motion.
    if (isReyesPatch)
    {
        previousPosOS = posOS;
    }
#endif
    float3 dpdxOS = float3(interpPosX.y, interpPosY.y, interpPosZ.y);
    float3 dpdyOS = float3(interpPosX.z, interpPosY.z, interpPosZ.z);
    if (useSourceDerivativeBary)
    {
        float3 sourceInterpPosX = InterpolateWithDeriv(sourceDerivativeBary, tri.p0.x, tri.p1.x, tri.p2.x);
        float3 sourceInterpPosY = InterpolateWithDeriv(sourceDerivativeBary, tri.p0.y, tri.p1.y, tri.p2.y);
        float3 sourceInterpPosZ = InterpolateWithDeriv(sourceDerivativeBary, tri.p0.z, tri.p1.z, tri.p2.z);
        dpdxOS = float3(sourceInterpPosX.y, sourceInterpPosY.y, sourceInterpPosZ.y);
        dpdyOS = float3(sourceInterpPosX.z, sourceInterpPosY.z, sourceInterpPosZ.z);
    }

    float3 worldPosition = mul(float4(posOS, 1.0f), geo.obj.model).xyz;

    float3x3 model3x3 = (float3x3)geo.obj.model;
    float3 dpdx = 0.0f.xxx;
    float3 dpdy = 0.0f.xxx;
    if (computeWorldDerivatives)
    {
        dpdx = mul(dpdxOS, model3x3);
        dpdy = mul(dpdyOS, model3x3);
    }

    float interpNX = InterpolateWithDeriv(bary, tri.n0.x, tri.n1.x, tri.n2.x).x;
    float interpNY = InterpolateWithDeriv(bary, tri.n0.y, tri.n1.y, tri.n2.y).x;
    float interpNZ = InterpolateWithDeriv(bary, tri.n0.z, tri.n1.z, tri.n2.z).x;
    float3 normalOS = normalize(float3(interpNX, interpNY, interpNZ));
    float3 vertexColor = 1.0f.xxx;
    if (tri.hasVertexColor)
    {
        vertexColor = float3(
            InterpolateWithDeriv(bary, tri.c0.x, tri.c1.x, tri.c2.x).x,
            InterpolateWithDeriv(bary, tri.c0.y, tri.c1.y, tri.c2.y).x,
            InterpolateWithDeriv(bary, tri.c0.z, tri.c1.z, tri.c2.z).x);
    }
    // The inverse transpose of the model's 3x3, as its cofactors over the determinant: from obj.model, already live, rather
    // than obj.modelInverse, which cost a load of the instance's inverse, a second load of the assembly transform, its
    // inversion and a matrix multiply, and was one of material evaluation's register peaks (Nsight, 2026-11-14).
    float3x3 normalMatrix = CLodNormalMatrixFromModel((float3x3)geo.obj.model);
    const float3 interpolatedNormalOS = normalOS;
    const float3 interpolatedWorldNormal = normalize(mul(interpolatedNormalOS, normalMatrix));
    if (useReyesGeometricNormal)
    {
        const float3 geometricNormalRawOS = cross(evalPos1 - evalPos0, evalPos2 - evalPos0);
        if (dot(geometricNormalRawOS, geometricNormalRawOS) > 1.0e-16f)
        {
            const float3 geometricNormalOS = normalize(geometricNormalRawOS);
            normalOS = dot(geometricNormalOS, normalOS) < 0.0f ? -geometricNormalOS : geometricNormalOS;
        }
    }
    float3 worldNormal = normalize(mul(normalOS, normalMatrix));
    float4 tangentWS = float4(1.0f, 0.0f, 0.0f, 0.0f);
    if ((geo.md.pageAttributeMask & CLOD_PAGE_ATTRIBUTE_TANGENT_FRAME) != 0u)
    {
        float interpTX = InterpolateWithDeriv(bary, tri.t0.x, tri.t1.x, tri.t2.x).x;
        float interpTY = InterpolateWithDeriv(bary, tri.t0.y, tri.t1.y, tri.t2.y).x;
        float interpTZ = InterpolateWithDeriv(bary, tri.t0.z, tri.t1.z, tri.t2.z).x;
        float interpTW = InterpolateWithDeriv(bary, tri.t0.w, tri.t1.w, tri.t2.w).x;
        tangentWS = float4(normalize(mul(float3(interpTX, interpTY, interpTZ), normalMatrix)), interpTW < 0.0f ? -1.0f : 1.0f);
    }

    geo.posOS = posOS;
    geo.previousPosOS = previousPosOS;
    geo.dpdxOS = dpdxOS;
    geo.dpdyOS = dpdyOS;
    geo.positionWS = worldPosition;
    geo.dpdxWS = dpdx;
    geo.dpdyWS = dpdy;
    geo.normalOS = normalOS;
    geo.vertexColor = vertexColor;
    geo.normalMatrix = normalMatrix;
    geo.interpolatedNormalWS = interpolatedWorldNormal;
    geo.normalWS = worldNormal;
    geo.tangentWS = tangentWS;
}

// The decode parameters of one UV set of the sample's cluster. Invalid past the page's UV sets.
struct MeshletUvDecodeInfo
{
    CLodMeshletUvDescriptor uvDesc;
    uint uvBitstreamBase;
    bool isValid;
};

MeshletUvDecodeInfo LoadMeshletUvDecodeInfo(uint uvSetIndex, MeshletResolveData d)
{
    MeshletUvDecodeInfo uvInfo = (MeshletUvDecodeInfo)0;
    if (uvSetIndex >= d.uvSetCount)
    {
        return uvInfo;
    }

    uvInfo.uvDesc = LoadMeshletUvDescriptor(
        d.pagePoolSlabDescriptorIndex,
        d.pageByteOffset,
        d.uvDescriptorBase - d.pageByteOffset,
        d.uvSetCount,
        d.drawcallAndMeshlet.y,
        uvSetIndex);
    uvInfo.uvBitstreamBase = d.pageByteOffset + LoadPageUvBitstreamOffset(
        d.pagePoolSlabDescriptorIndex,
        d.pageByteOffset,
        d.uvBitstreamDirectoryBase - d.pageByteOffset,
        uvSetIndex);
    uvInfo.isValid = true;
    return uvInfo;
}

float2 DecodeCompressedUV(uint meshletLocalVertex, MeshletUvDecodeInfo uvInfo, MeshletResolveData d)
{
    if (!uvInfo.isValid)
    {
        return float2(0.0f, 0.0f);
    }

    const uint uvBitsU = CLodUvDescBitsU(uvInfo.uvDesc);
    const uint uvBitsV = CLodUvDescBitsV(uvInfo.uvDesc);

    uint bitsPerVertex = uvBitsU + uvBitsV;
    uint bitCursor = uvInfo.uvBitstreamBase * 8u + uvInfo.uvDesc.uvBitOffset + meshletLocalVertex * bitsPerVertex;

    ByteAddressBuffer slab = ResourceDescriptorHeap[NonUniformResourceIndex(d.pagePoolSlabDescriptorIndex)];
    const uint2 encoded = ReadPackedBitPair32_BA(slab, bitCursor, uvBitsU, uvBitsV);
    const uint encodedU = encoded.x;
    const uint encodedV = encoded.y;

    return float2(
        uvInfo.uvDesc.uvMinU + float(encodedU) * uvInfo.uvDesc.uvScaleU,
        uvInfo.uvDesc.uvMinV + float(encodedV) * uvInfo.uvDesc.uvScaleV);
}

float2 DecodeCompressedUV(uint meshletLocalVertex, uint uvSetIndex, MeshletResolveData d)
{
    return DecodeCompressedUV(meshletLocalVertex, LoadMeshletUvDecodeInfo(uvSetIndex, d), d);
}

// UV set uvSetIndex at bary on the triangle triIdx, with derivatives. A remapped cluster's UV set 0 comes from its remap
// block for the triangle g_clodUvRemapTriangle names (the fetch sets it).
ClodUvSample ClodInterpolateUvSet(MeshletResolveData md, uint3 triIdx, BarycentricDeriv bary, uint uvSetIndex, MeshletUvDecodeInfo uvInfo)
{
    float2 uv0 = DecodeCompressedUV(triIdx.x, uvInfo, md);
    float2 uv1 = DecodeCompressedUV(triIdx.y, uvInfo, md);
    float2 uv2 = DecodeCompressedUV(triIdx.z, uvInfo, md);

    float3 interpU = InterpolateWithDeriv(bary, uv0.x, uv1.x, uv2.x);
    float3 interpV = InterpolateWithDeriv(bary, uv0.y, uv1.y, uv2.y);

    ClodUvSample sample;
    sample.uv = float2(interpU.x, interpV.x);
    sample.dUVdx = float2(interpU.y, interpV.y);
    sample.dUVdy = float2(interpU.z, interpV.z);
#if CLOD_UV_REMAP
    // Stage 6 step 2: a remapped cluster's UV set 0 comes from its remap block (clodUvRemap.hlsli), derivatives through the remap.
    if (uvSetIndex == 0u && uvInfo.uvDesc.reserved0 != 0u && g_clodUvRemapTriangle != CLOD_UV_REMAP_UNKNOWN_TRIANGLE)
    {
        const bool swapped = (g_clodUvRemapTriangle & CLOD_UV_REMAP_SWAPPED_CORNERS) != 0u;
        const float3 lambda = swapped ? bary.m_lambda.xzy : bary.m_lambda;
        const float3 lambdaDdx = swapped ? bary.m_ddx.xzy : bary.m_ddx;
        const float3 lambdaDdy = swapped ? bary.m_ddy.xzy : bary.m_ddy;
        ByteAddressBuffer remapSlab = ResourceDescriptorHeap[NonUniformResourceIndex(md.pagePoolSlabDescriptorIndex)];
        const CLodUvRemapSample remap = CLodEvaluateUvRemap(
            remapSlab, md.pageByteOffset + uvInfo.uvDesc.reserved0, g_clodUvRemapTriangle & ~CLOD_UV_REMAP_SWAPPED_CORNERS, lambda.y, lambda.z);
        if (remap.remapped)
        {
            sample.uv = remap.uv;
            sample.dUVdx = remap.dUvDb1 * lambdaDdx.y + remap.dUvDb2 * lambdaDdx.z;
            sample.dUVdy = remap.dUvDb1 * lambdaDdy.y + remap.dUvDb2 * lambdaDdy.z;
        }
    }
#endif
    return sample;
}

// One UV set of a triangle sample, decoded on demand: a material reads only the sets its textures use. Voxel samples carry
// their single set in voxelUv instead.
ClodUvSample ClodFetchUvSet(ClodGeometrySample geo, uint uvSetIndex)
{
    return ClodInterpolateUvSet(geo.md, geo.triIdx, geo.bary, uvSetIndex, LoadMeshletUvDecodeInfo(uvSetIndex, geo.md));
}

// Path hits fetch through clodFetchPathHit.hlsli: they have no visibility key, and these reach Reyes and the visible
// cluster buffer.
#if !defined(CLOD_RESOLVE_PATH_HIT)
// The instance's stable scene id (lo, hi), for vis key samples. A separate read so that a host can place it after its
// texture sampling rather than hold it across it.
uint2 ClodFetchStableSceneId(ClodGeometrySample geo)
{
    StructuredBuffer<ClodInstanceTransform> sceneIdTransforms = ClodHostInstanceTransforms();
    return uint2(sceneIdTransforms[geo.instanceTransformIndex].stableSceneIdLo,
        sceneIdTransforms[geo.instanceTransformIndex].stableSceneIdHi);
}

// Re-traces a pixel the voxel rasterizer wrote and fills geo with the voxel's surface. linearDepth and primID are the key's.
bool ClodFetchVoxel(
    uint4 packedCluster,
    uint visibleClusterIndex,
    uint primID,
    float linearDepth,
    uint2 pixel,
    ClodCamera cam,
    inout ClodGeometrySample geo)
{
    StructuredBuffer<ClodMeshRecord> perMeshBuffer = ClodHostMeshRecords();
    StructuredBuffer<CLodMeshMetadata> metadataBuffer = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::CLod::MeshMetadata)];

    const uint instanceIndex = CLodVisibleClusterInstanceID(packedCluster);
    const uint localGroupId = CLodVisibleClusterGroupID(packedCluster);
    const uint localPageIndex = CLodVisibleClusterVoxelPageIndex(packedCluster);
    const uint pageLocalClusterIndex = CLodVisibleClusterLocalMeshletIndex(packedCluster);

    if (VISBUF_VISIBLE_CLUSTER_TRANSFORM_INDICES_DESCRIPTOR_INDEX == 0xFFFFFFFFu)
    {
        return false;
    }
    StructuredBuffer<uint2> visibleClusterTransformIndices =
        ResourceDescriptorHeap[VISBUF_VISIBLE_CLUSTER_TRANSFORM_INDICES_DESCRIPTOR_INDEX];
    const uint assemblyTransformIndex = visibleClusterTransformIndices[visibleClusterIndex].x;

    ClodMeshTemplate instanceData = ClodHostLoadMeshTemplateForDraw(instanceIndex);
    // Match voxel rasterization: reconstruct the hit using the same transient
    // procedural-wind palette that positioned the cube in the visibility pass.
    instanceData.skinningInstanceSlot = ClodHostResolveSkinningSlot(
        instanceIndex, instanceData.skinningInstanceSlot);
    const ClodInstanceTransform obj = ClodHostLoadAssemblyInstanceTransformForDraw(instanceIndex, assemblyTransformIndex);
    const MeshInstanceClodOffsets offsets = LoadCLodOffsetsForDraw(instanceIndex);
    const CLodMeshMetadata metadata = metadataBuffer[offsets.clodMeshMetadataIndex];

    StructuredBuffer<ClusterLODGroup> groups = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::CLod::Groups)];
    const ClusterLODGroup group = groups[localGroupId];
    if ((group.flags & CLOD_GROUP_FLAG_IS_VOXEL) == 0u ||
        localPageIndex < group.pageMapBase ||
        localPageIndex >= group.pageMapBase + group.pageCount)
    {
        return false;
    }

    GroupPageMapEntry pageEntry = CLodLoadVoxelPageMapEntry(metadata, group, localPageIndex);
    CLodVoxelPageHeader pageHeader = CLodLoadVoxelPageHeader(pageEntry.slabDescriptorIndex, pageEntry.slabByteOffset);
    if (pageHeader.formatAndKind != CLOD_VOXEL_PAGE_MAGIC ||
        pageLocalClusterIndex >= pageHeader.clusterCount)
    {
        return false;
    }

    const CLodVoxelClusterRecord voxelCluster = CLodLoadVoxelClusterFromPage(
        pageEntry.slabDescriptorIndex,
        pageEntry.slabByteOffset,
        pageHeader.descriptorOffset,
        pageLocalClusterIndex);
    const uint cubeLocalIndex = primID;
    if (cubeLocalIndex >= voxelCluster.cubeCount)
    {
        return false;
    }
    const CLodVoxelCubeRecord cube = CLodLoadVoxelCubeFromPage(
        pageEntry.slabDescriptorIndex,
        pageEntry.slabByteOffset,
        pageHeader.cubeRecordsOffset,
        voxelCluster.firstCube + cubeLocalIndex);
    const uint3 cubeCoord = CLodDecodeVoxelCubeCoord(cube.cubeCoord);
    const float voxelWidth = voxelCluster.aabbMinAndVoxelWidth.w;
    if (voxelWidth <= 0.0f)
    {
        return false;
    }
    const float3 cubeMinObject = voxelCluster.aabbMinAndVoxelWidth.xyz + float3(cubeCoord) * (voxelWidth * 4.0f);

    float4x4 skinMatrix = IdentitySkinMatrix();
    float4x4 previousSkinMatrix = IdentitySkinMatrix();
    float4x4 inverseSkinMatrix = IdentitySkinMatrix();
    if (cube.dominantBoneIndex != CLOD_VOXEL_STATIC_BONE_INDEX)
    {
        const uint expandedBoneIndex = ResolveAssemblyBoneIndex(
            cube.dominantBoneIndex,
            metadata,
            assemblyTransformIndex);
        skinMatrix = LoadAssemblyLocalBoneSkinMatrix(
            instanceData.skinningInstanceSlot, expandedBoneIndex, assemblyTransformIndex);
        previousSkinMatrix = LoadPreviousAssemblyLocalBoneSkinMatrix(
            instanceData.skinningInstanceSlot, expandedBoneIndex, assemblyTransformIndex);
        inverseSkinMatrix = LoadAssemblyLocalBoneInverseSkinMatrix(
            instanceData.skinningInstanceSlot, expandedBoneIndex, assemblyTransformIndex);
    }
    const row_major matrix localToWorld = mul(skinMatrix, obj.model);
    const row_major matrix worldToLocal = mul(obj.modelInverse, inverseSkinMatrix);

    ConstantBuffer<ClodFrameConstants> perFrame = ClodHostFrameConstants();
    const float2 winSize = float2(perFrame.screenResX, perFrame.screenResY);
    const float2 pixelUv = (float2(pixel) + 0.5f) / winSize;
    const float2 ndc = float2(pixelUv.x * 2.0f - 1.0f, 1.0f - pixelUv.y * 2.0f);
    // Match voxelSoftwareRaster's ray construction. With reverse-Z, clip Z=0
    // can be the infinite far plane; unprojecting it as a point and subtracting
    // two transformed positions loses substantial precision for large instances.
    // Clip Z=1 is finite, and transforming the ray as a vector also avoids the
    // translation/subtraction cancellation entirely.
    float4 viewNear = mul(float4(ndc, 1.0f, 1.0f), cam.projectionInverse);
    viewNear.xyz /= max(viewNear.w, 1e-6f);
    const float3 rayOriginWS = cam.positionWorldSpace.xyz;
    const float3 rayOriginObject = mul(float4(rayOriginWS, 1.0f), worldToLocal).xyz;
    const float3 rayDirWS = mul(float4(viewNear.xyz, 0.0f), cam.viewInverse).xyz;
    const float3 rayDirObject = normalize(mul(float4(rayDirWS, 0.0f), worldToLocal).xyz);
    const float3 rayOriginCube = (rayOriginObject - cubeMinObject) / voxelWidth;
    const float3 rayDirCube = rayDirObject / voxelWidth;

    float tHitCube = 0.0f;
    if (!ResolveRaycastVoxelCubeDDA(rayOriginCube, rayDirCube, cube.occupancyMask, tHitCube))
    {
        return false;
    }

    const float3 objectPosition = rayOriginObject + rayDirObject * tHitCube;
    const float3 previousSkinnedObjectPosition = mul(float4(objectPosition, 1.0f), previousSkinMatrix).xyz;
    const float3 worldPosition = mul(float4(objectPosition, 1.0f), localToWorld).xyz;

    const int3 cell = clamp(int3(floor((objectPosition - cubeMinObject) / voxelWidth)), int3(0, 0, 0), int3(3, 3, 3));
    const uint cellIndex = (uint)cell.x | ((uint)cell.y << 2u) | ((uint)cell.z << 4u);

    CLodVoxelAttributeSample attributeSample = CLodLoadVoxelAttributeSampleFromPage(pageEntry, pageHeader, cube, cellIndex);
    const float4 sggxAxisAndSigmas = float4(
        attributeSample.sggxAxisAndSigmas.xy,
        max(attributeSample.sggxAxisAndSigmas.zw, float2(1.0e-4f, 1.0e-4f)));
    const uint sampleSeed = CLodVoxelHash(
        localGroupId * 0x9E3779B9u ^
        localPageIndex * 0x85EBCA6Bu ^
        pageLocalClusterIndex * 0xC2B2AE35u ^
        cube.cubeCoord * 0x27D4EB2Fu ^
        primID * 0x68BC21EBu ^
        cellIndex * 0xB5297A4Du);
    const float2 sggxXi = CLodVoxelSGGXSpatiotemporalSample(pixel, perFrame.frameIndex, sampleSeed);
    const float3 viewDirObject = -rayDirObject;
    float3 normalOS = CLodVoxelSampleSGGXVNDF(
        sggxAxisAndSigmas,
        viewDirObject,
        sggxXi.x,
        sggxXi.y);
    normalOS = dot(normalOS, viewDirObject) >= 0.0f ? normalOS : -normalOS;
    normalOS = normalize(mul(normalOS, (float3x3)skinMatrix));
    const float3x3 normalMatrix = CLodAssemblyAwareNormalMatrix(obj);
    const float3 normalWS = normalize(mul(normalOS, normalMatrix));

    // The root's palette entry culling chose for the voxel group (its side band's .y), or the mesh's own material.
    const uint materialSlot =
        CLodResolveMaterialSlot(instanceData, visibleClusterTransformIndices[visibleClusterIndex].y);
    const float2 uvDensity = float2(
        isfinite(voxelCluster.uvDensity.x) ? max(voxelCluster.uvDensity.x, 0.0f) : 0.0f,
        isfinite(voxelCluster.uvDensity.y) ? max(voxelCluster.uvDensity.y, 0.0f) : 0.0f);
    const float worldUnitsPerObjectUnit = CLodVoxelMaxWorldUnitsPerObjectUnit(localToWorld);
    const float objectUnitsPerPixel = CLodVoxelEstimateObjectUnitsPerPixel(
        worldPosition,
        worldUnitsPerObjectUnit,
        cam.view,
        cam.projection._22,
        cam.zNear,
        cam.isOrtho,
        winSize.y);
    const float2 uvPerPixel = uvDensity * objectUnitsPerPixel;
    const float2 voxelDUdx = float2(uvPerPixel.x, 0.0f);
    const float2 voxelDUdy = float2(0.0f, uvPerPixel.y);

    geo.linearDepth = linearDepth;
    geo.pixel = pixel;
    geo.winSize = winSize;
    geo.visibleClusterIndex = visibleClusterIndex;
    geo.packedVisibleCluster = packedCluster;
    geo.triangleIndex = cubeLocalIndex;
    geo.meshletIndex = pageLocalClusterIndex;
    geo.geometryGroupIndex = localGroupId;
    geo.drawRecordIndex = instanceIndex;
    geo.assemblyTransformIndex = assemblyTransformIndex;
    geo.featureFlags |= CLOD_GEOMETRY_FEATURE_VOXEL;
    geo.materialSlot = materialSlot;
    geo.obj = obj;
    geo.posOS = objectPosition;
    geo.previousPosOS = previousSkinnedObjectPosition;
    geo.positionWS = worldPosition;
    geo.positionVS = mul(float4(worldPosition, 1.0f), cam.view).xyz;
    geo.dpdxWS = 0.0f.xxx;
    geo.dpdyWS = 0.0f.xxx;
    geo.normalOS = normalOS;
    geo.normalWS = normalWS;
    geo.interpolatedNormalWS = normalWS;
    geo.geometricNormalWS = normalWS;
    geo.normalMatrix = normalMatrix;
    geo.tangentWS = float4(1.0f, 0.0f, 0.0f, 0.0f);
    geo.vertexColor = 1.0f.xxx;
    geo.motionVector = ComputeClodMotionVector(
        previousSkinnedObjectPosition,
        worldPosition,
        obj.prevModel,
        mul(cam.view, cam.unjitteredProjection),
        mul(cam.prevView, cam.prevUnjitteredProjection));
    geo.voxelUv.uv = attributeSample.uv;
    geo.voxelUv.dUVdx = voxelDUdx;
    geo.voxelUv.dUVdy = voxelDUdy;
    geo.voxelUvDensity = uvDensity;
    geo.voxelOpacity = saturate(attributeSample.opacity);
    return true;
}

// The first half of a vis key fetch: decodes the key, finds its cluster and triangle (Reyes: the patch's source triangle and
// the micro-triangle's domain), and loads the triangle and the instance's model. cam is the camera the visibility buffer was
// rendered from (CameraBuffer[PerFrameBuffer::mainCameraIndex]). False for an empty key, or a key this variant doesn't
// resolve. Under PSO_CLOD_VOXEL this is the whole fetch.
bool ClodFetchVisKey(uint64_t vis, uint2 pixel, bool isBackface, ClodCamera cam, out ClodGeometrySample geo)
{
    geo = (ClodGeometrySample)0;

    if (vis == 0xFFFFFFFFFFFFFFFF)
    {
        return false;
    }

    float depth;
    uint clusterIndex;
    uint meshletTriangleIndex;
    UnpackVisKey(vis, depth, clusterIndex, meshletTriangleIndex);

#if defined(PSO_CLOD_REYES_PATCH)
    const bool isReyesPatch = true;
#else
    const bool isReyesPatch = false;
#endif
    float3 patchDomain0 = float3(1.0f, 0.0f, 0.0f);
    float3 patchDomain1 = float3(0.0f, 1.0f, 0.0f);
    float3 patchDomain2 = float3(0.0f, 0.0f, 1.0f);
    float3 microTrianglePatchDomain0 = patchDomain0;
    float3 microTrianglePatchDomain1 = patchDomain1;
    float3 microTrianglePatchDomain2 = patchDomain2;
#if defined(PSO_CLOD_REYES_PATCH)
    if (!CLodResolvePatchKey(
            clusterIndex,
            meshletTriangleIndex,
            patchDomain0,
            patchDomain1,
            patchDomain2,
            microTrianglePatchDomain0,
            microTrianglePatchDomain1,
            microTrianglePatchDomain2))
    {
        return false;
    }
#elif !defined(CLOD_RESOLVE_RAY_HIT) // A ray hit has no index into the visible cluster buffer to range check.
    if (clusterIndex >= VISBUF_REYES_PATCH_INDEX_BASE)
    {
        return false;
    }
#endif

#if defined(CLOD_RESOLVE_RAY_HIT)
    const uint4 packedVisibleCluster = g_clodRtPackedCluster;
#else
    ByteAddressBuffer visibleClusterBuffer = ResourceDescriptorHeap[VISBUF_VISIBLE_CLUSTERS_BUFFER_DESCRIPTOR_INDEX];
    const uint4 packedVisibleCluster = CLodLoadVisibleClusterPacked(visibleClusterBuffer, clusterIndex);
#endif
#if defined(PSO_CLOD_VOXEL)
    if (!CLodVisibleClusterIsVoxel(packedVisibleCluster))
    {
        return false;
    }
    return ClodFetchVoxel(
        packedVisibleCluster,
        clusterIndex,
        meshletTriangleIndex,
        depth,
        pixel,
        cam,
        geo);
#else
    if (CLodVisibleClusterIsVoxel(packedVisibleCluster))
    {
        return false;
    }
#endif

    uint assemblyTransformIndex = CLOD_ASSEMBLY_TRANSFORM_SENTINEL;
#if !defined(CLOD_RESOLVE_RAY_HIT)
    if (VISBUF_VISIBLE_CLUSTER_TRANSFORM_INDICES_DESCRIPTOR_INDEX != 0xFFFFFFFFu)
    {
        StructuredBuffer<uint2> visibleClusterTransformIndices =
            ResourceDescriptorHeap[VISBUF_VISIBLE_CLUSTER_TRANSFORM_INDICES_DESCRIPTOR_INDEX];
        assemblyTransformIndex = visibleClusterTransformIndices[clusterIndex].x;
    }
#else
    assemblyTransformIndex = g_clodRtHitTransformIndex;
#endif

    // Per lane. Lanes that share a cluster read the same lines, so the loads overlap. A loop over the wave's distinct clusters
    // (scalar loads, one cluster an iteration) waited out the whole chain of dependent loads once per cluster: material
    // evaluation on Zorah took 5.9 ms with it, 4.2 ms without.
    MeshletResolveData md = LoadMeshletResolveData(clusterIndex);
    if (meshletTriangleIndex >= md.triangleCount)
    {
        return false;
    }

    uint3 triIdx = DecodeTriangleCompact(meshletTriangleIndex, md);

    if (isBackface)
    {
        const uint triTmp = triIdx.y;
        triIdx.y = triIdx.z;
        triIdx.z = triTmp;

        const float3 patchDomainTmp = patchDomain1;
        patchDomain1 = patchDomain2;
        patchDomain2 = patchDomainTmp;

        const float3 microTrianglePatchDomainTmp = microTrianglePatchDomain1;
        microTrianglePatchDomain1 = microTrianglePatchDomain2;
        microTrianglePatchDomain2 = microTrianglePatchDomainTmp;
    }
#if !defined(PSO_CLOD_REYES_PATCH)
    // Stage 6 step 2: the triangle a UV remap is read for (clodUvRemap.hlsli). Reyes patches leave it unset.
    g_clodUvRemapTriangle = meshletTriangleIndex | (isBackface ? CLOD_UV_REMAP_SWAPPED_CORNERS : 0u);
#endif

    const ClodResolvedTriangle tri = CLodResolveLoadTriangle(triIdx, md, assemblyTransformIndex);

    // Only the model up front: the normal matrix's inverse is composed just before the surface, the previous model at the
    // motion vector, and the scene IDs are read at the end (ClodHostComposeAssemblyModel).
    const uint instanceTransformIndex = ClodHostLoadDrawRecord(md.objAndMesh.x).instanceTransformIndex;
    ClodInstanceTransform obj = (ClodInstanceTransform)0;
    obj.model = ClodHostComposeAssemblyModel(instanceTransformIndex, assemblyTransformIndex);

    geo.linearDepth = depth;
    geo.pixel = pixel;
    geo.visibleClusterIndex = clusterIndex;
    geo.packedVisibleCluster = packedVisibleCluster;
    geo.triangleIndex = meshletTriangleIndex;
    geo.meshletIndex = md.drawcallAndMeshlet.y;
    geo.geometryGroupIndex = CLodVisibleClusterGroupID(packedVisibleCluster);
    geo.drawRecordIndex = md.objAndMesh.x;
    geo.instanceTransformIndex = instanceTransformIndex;
    geo.assemblyTransformIndex = assemblyTransformIndex;
    geo.featureFlags = ClodTriangleFeatureFlags(md, tri);
    geo.isBackface = isBackface;
    geo.materialSlot = md.materialSlot;
    geo.md = md;
    geo.triIdx = triIdx;
    geo.tri = tri;
    geo.obj = obj;
    geo.patchDomain0 = patchDomain0;
    geo.patchDomain1 = patchDomain1;
    geo.patchDomain2 = patchDomain2;
    geo.microTrianglePatchDomain0 = microTrianglePatchDomain0;
    geo.microTrianglePatchDomain1 = microTrianglePatchDomain1;
    geo.microTrianglePatchDomain2 = microTrianglePatchDomain2;
    if (isReyesPatch)
    {
        geo.sourcePatchBary0 = ReyesComposeSourceBarycentricsPoint(microTrianglePatchDomain0, patchDomain0, patchDomain1, patchDomain2);
        geo.sourcePatchBary1 = ReyesComposeSourceBarycentricsPoint(microTrianglePatchDomain1, patchDomain0, patchDomain1, patchDomain2);
        geo.sourcePatchBary2 = ReyesComposeSourceBarycentricsPoint(microTrianglePatchDomain2, patchDomain0, patchDomain1, patchDomain2);
    }
    return true;
}

// A Reyes micro-triangle's corners on its source triangle, in object space, before any displacement.
void ClodFetchReyesPatchPositions(ClodGeometrySample geo, out float3 patchPos0, out float3 patchPos1, out float3 patchPos2)
{
    patchPos0 = geo.tri.p0 * geo.sourcePatchBary0.x + geo.tri.p1 * geo.sourcePatchBary0.y + geo.tri.p2 * geo.sourcePatchBary0.z;
    patchPos1 = geo.tri.p0 * geo.sourcePatchBary1.x + geo.tri.p1 * geo.sourcePatchBary1.y + geo.tri.p2 * geo.sourcePatchBary1.z;
    patchPos2 = geo.tri.p0 * geo.sourcePatchBary2.x + geo.tri.p1 * geo.sourcePatchBary2.y + geo.tri.p2 * geo.sourcePatchBary2.z;
}

// The second half of a vis key fetch (not for voxels): barycentrics at the pixel, the interpolated surface, the motion vector
// and the view-space position. evalPos0..2 are the corners to interpolate positions from: geo.tri's, or for a Reyes patch the
// micro-triangle's (ClodFetchReyesPatchPositions, displaced as the host likes). cam is ClodFetchVisKey's.
void ClodFetchSurface(
    inout ClodGeometrySample geo,
    ClodCamera cam,
    float3 evalPos0,
    float3 evalPos1,
    float3 evalPos2,
    bool computeWorldDerivatives,
    bool useReyesGeometricNormal)
{
#if defined(PSO_CLOD_REYES_PATCH)
    const bool isReyesPatch = true;
#else
    const bool isReyesPatch = false;
#endif
    ConstantBuffer<ClodFrameConstants> perFrame = ClodHostFrameConstants();

    float4x4 objectToClip = mul(geo.obj.model, cam.viewProjection);
    float4 clip0 = mul(float4(evalPos0, 1.0f), objectToClip);
    float4 clip1 = mul(float4(evalPos1, 1.0f), objectToClip);
    float4 clip2 = mul(float4(evalPos2, 1.0f), objectToClip);
    BarycentricDeriv sourceDerivativeBary = (BarycentricDeriv)0;
    bool useSourceDerivativeBary = false;

    float2 winSize = float2(perFrame.screenResX, perFrame.screenResY);
    float2 pixelUv = (float2(geo.pixel) + 0.5f) / winSize;
    float2 pixelNdc = float2(pixelUv.x * 2.0f - 1.0f, (1.0f - pixelUv.y) * 2.0f - 1.0f);

#if defined(CLOD_RESOLVE_RAY_HIT)
    // Barycentrics come from the hit. Gradients come from the width of the ray cone against the triangle edges, so
    // textures pick a mip for what the ray can actually resolve.
    const float3 rayHitEdge1 = mul(float4(evalPos1 - evalPos0, 0.0f), geo.obj.model).xyz;
    const float3 rayHitEdge2 = mul(float4(evalPos2 - evalPos0, 0.0f), geo.obj.model).xyz;
    const float rayHitDx = g_clodRtConeWidth / max(length(rayHitEdge1), 1e-5f);
    const float rayHitDy = g_clodRtConeWidth / max(length(rayHitEdge2), 1e-5f);
    BarycentricDeriv bary;
    bary.m_lambda = float3(1.0f - g_clodRtBarycentrics.x - g_clodRtBarycentrics.y, g_clodRtBarycentrics.x, g_clodRtBarycentrics.y);
    bary.m_ddx = float3(-rayHitDx, rayHitDx, 0.0f);
    bary.m_ddy = float3(-rayHitDy, 0.0f, rayHitDy);
#else
    BarycentricDeriv bary = CalcFullBary(clip0, clip1, clip2, pixelNdc, winSize);
#endif
    BarycentricDeriv positionBary = bary;
    if (isReyesPatch)
    {
        sourceDerivativeBary = ReyesComposeSourceBarycentrics(bary, geo.sourcePatchBary0, geo.sourcePatchBary1, geo.sourcePatchBary2);
        useSourceDerivativeBary = true;
        bary = sourceDerivativeBary;
    }

    geo.winSize = winSize;
    geo.bary = bary;
    geo.positionBary = positionBary;
    geo.derivativesBackFacing = ClodBarycentricDerivativesAreBackFacing(bary);

    ClodInterpolateSurface(
        geo,
        evalPos0,
        evalPos1,
        evalPos2,
        bary,
        positionBary,
        sourceDerivativeBary,
        useSourceDerivativeBary,
        computeWorldDerivatives,
        isReyesPatch,
        useReyesGeometricNormal);

    {
        const float3 geometricNormalRawWS = cross(
            mul(evalPos1 - evalPos0, (float3x3)geo.obj.model),
            mul(evalPos2 - evalPos0, (float3x3)geo.obj.model));
        const float3 geometricNormalWS = normalize(geometricNormalRawWS);
        geo.geometricNormalWS = dot(geometricNormalWS, geo.normalWS) < 0.0f ? -geometricNormalWS : geometricNormalWS;
    }

    // Before the material, so that what they read (the camera's matrices, the object's previous transform, the previous
    // position) isn't held across the texture sampling. After it, they cost material evaluation ~65 registers on Zorah.
    // The matrices are read here, not through the Camera copied at the top: loaded there, all four stayed live through the
    // triangle fetch and the barycentrics.
    {
        StructuredBuffer<ClodCamera> motionCameras = ClodHostCameras();
        const uint motionCameraIndex = perFrame.mainCameraIndex;
        const float4x4 cameraView = motionCameras[motionCameraIndex].view;
        // Loaded here rather than with the model: from there its 12 floats stayed live through the triangle fetch, the
        // barycentrics and the surface, and took the common textured variant from 96 to 128 registers (five warps a
        // scheduler to four).
        const ClusterLODAssemblyTransform motionAssembly = LoadAssemblyTransformOrIdentity(geo.assemblyTransformIndex);
        geo.motionVector = ComputeClodMotionVectorFromPrevWorld(
            ClodHostAssemblyPrevWorldPosition(geo.instanceTransformIndex, motionAssembly, geo.previousPosOS),
            geo.positionWS,
            cameraView,
            motionCameras[motionCameraIndex].unjitteredProjection,
            motionCameras[motionCameraIndex].prevView,
            motionCameras[motionCameraIndex].prevUnjitteredProjection);
        geo.positionVS = mul(float4(geo.positionWS, 1.0f), cameraView).xyz;
    }
}

// The whole vis key fetch, for a host whose material changes nothing about the geometry: world derivatives always, Reyes
// patches undisplaced and shaded with their interpolated normals.
bool ClodFetchVisSample(uint64_t vis, uint2 pixel, bool isBackface, ClodCamera cam, out ClodGeometrySample geo)
{
    if (!ClodFetchVisKey(vis, pixel, isBackface, cam, geo))
    {
        return false;
    }
#if !defined(PSO_CLOD_VOXEL)
    float3 evalPos0 = geo.tri.p0;
    float3 evalPos1 = geo.tri.p1;
    float3 evalPos2 = geo.tri.p2;
#if defined(PSO_CLOD_REYES_PATCH)
    ClodFetchReyesPatchPositions(geo, evalPos0, evalPos1, evalPos2);
#endif
    ClodFetchSurface(geo, cam, evalPos0, evalPos1, evalPos2, true, false);
#endif
    return true;
}
#endif // !CLOD_RESOLVE_PATH_HIT

#endif // CLOD_FETCH_HLSLI
