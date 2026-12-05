#ifndef CLOD_FETCH_VOXEL_HLSLI
#define CLOD_FETCH_VOXEL_HLSLI

// The voxel half of the CLod geometry fetch: re-tracing a voxel cube the voxel rasterizer wrote, and sampling a normal
// from its SGGX distribution. ClodFetchVoxel (clodFetch.hlsli) builds the voxel's geometry sample from these.

#include "include/structs.hlsli"
#include "host/clod_scene.hlsli"
#include "include/sggxCommon.hlsli"

uint3 CLodDecodeVoxelCubeCoord(uint packedCoord)
{
    return uint3(packedCoord & 0x3FFu, (packedCoord >> 10u) & 0x3FFu, (packedCoord >> 20u) & 0x3FFu);
}

bool ResolveVoxelMaskTest(uint2 mask, uint bitIndex)
{
    return bitIndex < 32u ? ((mask.x & (1u << bitIndex)) != 0u) : ((mask.y & (1u << (bitIndex - 32u))) != 0u);
}

bool ResolveRayBoxIntersect(float3 rayOrigin, float3 rayDir, float3 boxMin, float3 boxMax, out float tEnter, out float tExit)
{
    tEnter = 0.0f;
    tExit = 3.402823e+38f;

    [unroll]
    for (uint axis = 0u; axis < 3u; ++axis)
    {
        const float origin = rayOrigin[axis];
        const float dir = rayDir[axis];
        const float bMin = boxMin[axis];
        const float bMax = boxMax[axis];

        if (abs(dir) <= 1.0e-8f)
        {
            if (origin < bMin || origin > bMax)
            {
                return false;
            }
            continue;
        }

        const float invDir = 1.0f / dir;
        float t0 = (bMin - origin) * invDir;
        float t1 = (bMax - origin) * invDir;
        if (t0 > t1)
        {
            const float tmp = t0;
            t0 = t1;
            t1 = tmp;
        }

        tEnter = max(tEnter, t0);
        tExit = min(tExit, t1);
        if (tExit < tEnter)
        {
            return false;
        }
    }

    return tExit >= 0.0f;
}

bool ResolveRaycastVoxelCubeDDA(float3 rayOrigin, float3 rayDir, uint2 occupancyMask, out float tHit)
{
    tHit = 0.0f;

    float tEnter = 0.0f;
    float tExit = 0.0f;
    if (!ResolveRayBoxIntersect(rayOrigin, rayDir, float3(0.0f, 0.0f, 0.0f), float3(4.0f, 4.0f, 4.0f), tEnter, tExit))
    {
        return false;
    }

    float currentT = max(tEnter, 0.0f) + 1.0e-4f;
    const float3 p = clamp(rayOrigin + rayDir * currentT, float3(0.0f, 0.0f, 0.0f), float3(3.9999f, 3.9999f, 3.9999f));
    int3 cell = int3(floor(p));
    const int3 stepDir = int3(rayDir.x >= 0.0f ? 1 : -1, rayDir.y >= 0.0f ? 1 : -1, rayDir.z >= 0.0f ? 1 : -1);

    const float largeT = 3.402823e+38f;
    float3 nextBoundary = float3(
        stepDir.x > 0 ? float(cell.x + 1) : float(cell.x),
        stepDir.y > 0 ? float(cell.y + 1) : float(cell.y),
        stepDir.z > 0 ? float(cell.z + 1) : float(cell.z));
    float3 tMax = float3(
        abs(rayDir.x) > 1.0e-8f ? (nextBoundary.x - rayOrigin.x) / rayDir.x : largeT,
        abs(rayDir.y) > 1.0e-8f ? (nextBoundary.y - rayOrigin.y) / rayDir.y : largeT,
        abs(rayDir.z) > 1.0e-8f ? (nextBoundary.z - rayOrigin.z) / rayDir.z : largeT);
    float3 tDelta = float3(
        abs(rayDir.x) > 1.0e-8f ? abs(1.0f / rayDir.x) : largeT,
        abs(rayDir.y) > 1.0e-8f ? abs(1.0f / rayDir.y) : largeT,
        abs(rayDir.z) > 1.0e-8f ? abs(1.0f / rayDir.z) : largeT);

    [loop]
    for (uint iter = 0u; iter < 16u; ++iter)
    {
        if (any(cell < 0) || any(cell >= 4))
        {
            break;
        }

        const uint cellIndex = (uint)cell.x | ((uint)cell.y << 2u) | ((uint)cell.z << 4u);
        if (ResolveVoxelMaskTest(occupancyMask, cellIndex))
        {
            tHit = currentT;
            return true;
        }

        if (tMax.x <= tMax.y && tMax.x <= tMax.z)
        {
            if (tMax.x > tExit)
            {
                break;
            }
            currentT = tMax.x + 1.0e-4f;
            cell.x += stepDir.x;
            tMax.x += tDelta.x;
        }
        else if (tMax.y <= tMax.z)
        {
            if (tMax.y > tExit)
            {
                break;
            }
            currentT = tMax.y + 1.0e-4f;
            cell.y += stepDir.y;
            tMax.y += tDelta.y;
        }
        else
        {
            if (tMax.z > tExit)
            {
                break;
            }
            currentT = tMax.z + 1.0e-4f;
            cell.z += stepDir.z;
            tMax.z += tDelta.z;
        }
    }

    return false;
}

float CLodVoxelMaxWorldUnitsPerObjectUnit(float4x4 localToWorld)
{
    const float3 axisScales = float3(
        length(mul(float4(1.0f, 0.0f, 0.0f, 0.0f), localToWorld).xyz),
        length(mul(float4(0.0f, 1.0f, 0.0f, 0.0f), localToWorld).xyz),
        length(mul(float4(0.0f, 0.0f, 1.0f, 0.0f), localToWorld).xyz));
    const float3 finiteAxisScales = float3(
        isfinite(axisScales.x) ? axisScales.x : 0.0f,
        isfinite(axisScales.y) ? axisScales.y : 0.0f,
        isfinite(axisScales.z) ? axisScales.z : 0.0f);
    return max(max(finiteAxisScales.x, finiteAxisScales.y), max(finiteAxisScales.z, 1.0e-6f));
}

float CLodVoxelEstimateObjectUnitsPerPixel(
    float3 worldPosition,
    float worldUnitsPerObjectUnit,
    float4x4 view,
    float projectionY,
    float zNear,
    bool isOrtho,
    float viewportHeight)
{
    const float projectionScale = max(abs(projectionY), 1.0e-5f) *
        (0.5f * max(viewportHeight, 1.0f));
    float worldUnitsPerPixel = rcp(max(projectionScale, 1.0e-5f));
    if (!isOrtho)
    {
        const float viewDepth = abs(mul(float4(worldPosition, 1.0f), view).z);
        worldUnitsPerPixel *= max(viewDepth, max(zNear, 1.0e-3f));
    }
    return worldUnitsPerPixel / max(worldUnitsPerObjectUnit, 1.0e-6f);
}

uint CLodVoxelHash(uint v)
{
    v ^= v >> 16u;
    v *= 0x7FEB352Du;
    v ^= v >> 15u;
    v *= 0x846CA68Bu;
    v ^= v >> 16u;
    return v;
}

float CLodVoxelHashToUnitFloat(uint v)
{
    return (float)(CLodVoxelHash(v) & 0x00FFFFFFu) / 16777216.0f;
}

uint CLodVoxelHilbertIndex(uint posX, uint posY)
{
    const uint width = 64u;
    uint index = 0u;
    posX &= width - 1u;
    posY &= width - 1u;
    for (uint curLevel = width / 2u; curLevel > 0u; curLevel /= 2u)
    {
        const uint regionX = (posX & curLevel) != 0u;
        const uint regionY = (posY & curLevel) != 0u;
        index += curLevel * curLevel * ((3u * regionX) ^ regionY);
        if (regionY == 0u)
        {
            if (regionX != 0u)
            {
                posX = (width - 1u) - posX;
                posY = (width - 1u) - posY;
            }

            const uint temp = posX;
            posX = posY;
            posY = temp;
        }
    }
    return index;
}

float2 CLodVoxelR2Sequence(uint n)
{
    return frac(float2(
        0.5f + (float)n * 0.7548776662466927f,
        0.5f + (float)n * 0.5698402909980532f));
}

float2 CLodVoxelSGGXSpatiotemporalSample(uint2 pixel, uint frameIndex, uint stableSeed)
{
    const uint hilbertIndex = CLodVoxelHilbertIndex(pixel.x, pixel.y);
    const uint temporalIndex = frameIndex & 63u;
    const float2 screenTemporal = CLodVoxelR2Sequence(hilbertIndex + 288u * temporalIndex);
    const float2 stableOffset = float2(
        CLodVoxelHashToUnitFloat(stableSeed),
        CLodVoxelHashToUnitFloat(stableSeed ^ 0xD1B54A35u));
    return frac(screenTemporal + stableOffset);
}

void CLodVoxelBuildOrthonormalBasis(float3 direction, out float3 tangent, out float3 bitangent)
{
    SGGXBuildOrthonormalBasis(direction, tangent, bitangent);
}

float3 CLodVoxelMulSGGX(float3 sDiag, float3 sOff, float3 v)
{
    return SGGXMul(sDiag, sOff, v);
}

float3 CLodVoxelDecodeOctAxis(float2 encoded)
{
    return SGGXDecodeOctAxis(encoded);
}

float3 CLodVoxelMulAxialSGGX(float4 sggxAxisAndSigmas, float3 v)
{
    return SGGXMulAxial(sggxAxisAndSigmas, v);
}

float CLodVoxelDetSGGX(float3 sDiag, float3 sOff)
{
    return SGGXDet(sDiag, sOff);
}

float3 CLodVoxelDominantSGGXNormal(float3 sDiag, float3 sOff)
{
    return SGGXDominantNormal(sDiag, sOff);
}

float3 CLodVoxelDominantAxialSGGXNormal(float4 sggxAxisAndSigmas)
{
    return SGGXDominantAxialNormal(sggxAxisAndSigmas);
}

float3 CLodVoxelSampleSGGXVNDF(float4 sggxAxisAndSigmas, float3 wi, float u1, float u2)
{
    return SGGXSampleVNDF(sggxAxisAndSigmas, wi, u1, u2);
}

float3x3 CLodAssemblyAwareNormalMatrix(ClodInstanceTransform obj)
{
    return transpose((float3x3)obj.modelInverse);
}

#endif // CLOD_FETCH_VOXEL_HLSLI
