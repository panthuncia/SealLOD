#ifndef REYES_PATCH_DOMAIN_HLSLI
#define REYES_PATCH_DOMAIN_HLSLI

// CLod's Reyes patch geometry: patch domains, dice rates, tessellation table decode and the barycentric maps between a
// micro-triangle, its patch and the source triangle. Nothing here samples a material, so the CLod geometry fetch
// (clod/clodFetch.hlsli) can include it without the host's displacement (reyesPatchCommon.hlsli) and terrain dependencies.
// The camera-derivative estimates are in clodReyesPatchCamera.hlsli and clodReyesPatchScreenDerivatives.hlsli.

#include "include/structs.hlsli"
#include "host/clod_scene.hlsli"

static const uint REYES_PATCH_BARYCENTRIC_COORD_MAX = (1u << 15u);
static const float REYES_PATCH_BARYCENTRIC_COORD_SCALE = float(REYES_PATCH_BARYCENTRIC_COORD_MAX);
static const float REYES_BARYCENTRIC_COORD_SCALE = REYES_PATCH_BARYCENTRIC_COORD_SCALE;
static const float REYES_SCREEN_SCALE_REFERENCE = 1080.0f;
static const float REYES_DICE_RATE_PIXELS = 1.0f;
static const float REYES_PROJECTED_PIXEL_TO_TESS_FACTOR_SCALE = 0.5f / REYES_DICE_RATE_PIXELS;
static const uint REYES_TESS_TABLE_LOOKUP_SIZE = 16u;
static const uint REYES_TESS_TABLE_MAX_SEGMENTS = 11u;
static const uint REYES_TESS_TABLE_FLIP_BIT = 1u << 15u;
static const uint CLodReyesMaxVisibilityMicroTrianglesPerPatch = 128u;
static const uint CLodReyesRasterBatchMicroTriangleCount = 16u;

float ReyesViewportHeightPixels(ClodCullingCamera camera)
{
    return camera.viewportHeight > 0.0f ? camera.viewportHeight : REYES_SCREEN_SCALE_REFERENCE;
}

float ReyesDiceRatePixels(ClodCullingCamera camera)
{
    return camera.reyesDiceRatePixels > 0.0f ? camera.reyesDiceRatePixels : REYES_DICE_RATE_PIXELS;
}

float3 ReyesComputeVisibilityEdgeTessFactors(float3 worldPosition0, float3 worldPosition1, float3 worldPosition2, ClodCullingCamera camera)
{
    const float distance01 = max(camera.zNear, min(length(worldPosition0 - camera.positionWorldSpace.xyz), length(worldPosition1 - camera.positionWorldSpace.xyz)));
    const float distance12 = max(camera.zNear, min(length(worldPosition1 - camera.positionWorldSpace.xyz), length(worldPosition2 - camera.positionWorldSpace.xyz)));
    const float distance20 = max(camera.zNear, min(length(worldPosition2 - camera.positionWorldSpace.xyz), length(worldPosition0 - camera.positionWorldSpace.xyz)));

    const float edge01 = length(worldPosition0 - worldPosition1);
    const float edge12 = length(worldPosition1 - worldPosition2);
    const float edge20 = length(worldPosition2 - worldPosition0);

    const float scale = camera.projY * ReyesViewportHeightPixels(camera) * (0.5f / ReyesDiceRatePixels(camera));
    return max(float3(1.0f, 1.0f, 1.0f), float3(edge01 / distance01, edge12 / distance12, edge20 / distance20) * scale);
}

float3 ReyesDecodePatchBarycentrics(uint encoded)
{
    float u = (float) (encoded & 0xFFFFu) / REYES_PATCH_BARYCENTRIC_COORD_SCALE;
    float v = (float) (encoded >> 16u) / REYES_PATCH_BARYCENTRIC_COORD_SCALE;
    return float3(1.0f - u - v, u, v);
}

float3 ReyesPatchDomainUVToBarycentrics(float2 barycentricsUV)
{
    return float3(1.0f - barycentricsUV.x - barycentricsUV.y, barycentricsUV.x, barycentricsUV.y);
}

float2 ReyesPatchBarycentricsToUV(float3 barycentrics)
{
    return barycentrics.yz;
}

uint ReyesEncodePatchBarycentrics(float3 barycentrics)
{
    uint3 quantized = uint3(saturate(barycentrics) * REYES_PATCH_BARYCENTRIC_COORD_SCALE + 0.5f);
    if (quantized.x > max(quantized.y, quantized.z))
    {
        quantized.x = REYES_PATCH_BARYCENTRIC_COORD_MAX - quantized.y - quantized.z;
    }
    else if (quantized.y > quantized.z)
    {
        quantized.y = REYES_PATCH_BARYCENTRIC_COORD_MAX - quantized.x - quantized.z;
    }
    else
    {
        quantized.z = REYES_PATCH_BARYCENTRIC_COORD_MAX - quantized.x - quantized.y;
    }

    return quantized.y | (quantized.z << 16u);
}

uint ReyesClampTessTableFactor(uint factor)
{
    return clamp(factor, 1u, REYES_TESS_TABLE_MAX_SEGMENTS);
}

bool ReyesDomainTupleLexicographicallyLess(uint lhs0, uint lhs1, uint lhs2, uint rhs0, uint rhs1, uint rhs2)
{
    if (lhs0 != rhs0)
    {
        return lhs0 < rhs0;
    }
    if (lhs1 != rhs1)
    {
        return lhs1 < rhs1;
    }
    return lhs2 < rhs2;
}

bool ReyesDomainTupleLexicographicallyLess(float2 lhs0, float2 lhs1, float2 lhs2, float2 rhs0, float2 rhs1, float2 rhs2)
{
    return ReyesDomainTupleLexicographicallyLess(
        ReyesEncodePatchBarycentrics(ReyesPatchDomainUVToBarycentrics(lhs0)),
        ReyesEncodePatchBarycentrics(ReyesPatchDomainUVToBarycentrics(lhs1)),
        ReyesEncodePatchBarycentrics(ReyesPatchDomainUVToBarycentrics(lhs2)),
        ReyesEncodePatchBarycentrics(ReyesPatchDomainUVToBarycentrics(rhs0)),
        ReyesEncodePatchBarycentrics(ReyesPatchDomainUVToBarycentrics(rhs1)),
        ReyesEncodePatchBarycentrics(ReyesPatchDomainUVToBarycentrics(rhs2)));
}

bool ReyesHasCanonicalFactorMaxTie(uint3 factors)
{
    const uint maxFactor = max(factors.x, max(factors.y, factors.z));
    uint maxCount = 0u;
    maxCount += (factors.x == maxFactor) ? 1u : 0u;
    maxCount += (factors.y == maxFactor) ? 1u : 0u;
    maxCount += (factors.z == maxFactor) ? 1u : 0u;
    return maxCount > 1u;
}

uint ReyesSelectCanonicalFactorRotation(uint3 factors, uint domainVertex0Encoded, uint domainVertex1Encoded, uint domainVertex2Encoded)
{
    const uint maxFactor = max(factors.x, max(factors.y, factors.z));

    uint bestRotation = 0u;
    bool hasBest = false;
    uint bestDomain0 = 0u;
    uint bestDomain1 = 0u;
    uint bestDomain2 = 0u;

    if (factors.x == maxFactor)
    {
        bestRotation = 0u;
        bestDomain0 = domainVertex0Encoded;
        bestDomain1 = domainVertex1Encoded;
        bestDomain2 = domainVertex2Encoded;
        hasBest = true;
    }

    if (factors.y == maxFactor &&
        (!hasBest || ReyesDomainTupleLexicographicallyLess(domainVertex1Encoded, domainVertex2Encoded, domainVertex0Encoded, bestDomain0, bestDomain1, bestDomain2)))
    {
        bestRotation = 1u;
        bestDomain0 = domainVertex1Encoded;
        bestDomain1 = domainVertex2Encoded;
        bestDomain2 = domainVertex0Encoded;
        hasBest = true;
    }

    if (factors.z == maxFactor &&
        (!hasBest || ReyesDomainTupleLexicographicallyLess(domainVertex2Encoded, domainVertex0Encoded, domainVertex1Encoded, bestDomain0, bestDomain1, bestDomain2)))
    {
        bestRotation = 2u;
    }

    return bestRotation;
}

uint ReyesSelectCanonicalFactorRotation(uint3 factors, float2 domainVertex0UV, float2 domainVertex1UV, float2 domainVertex2UV)
{
    const uint maxFactor = max(factors.x, max(factors.y, factors.z));

    uint bestRotation = 0u;
    bool hasBest = false;
    float2 bestDomain0 = float2(0.0f, 0.0f);
    float2 bestDomain1 = float2(0.0f, 0.0f);
    float2 bestDomain2 = float2(0.0f, 0.0f);

    if (factors.x == maxFactor)
    {
        bestRotation = 0u;
        bestDomain0 = domainVertex0UV;
        bestDomain1 = domainVertex1UV;
        bestDomain2 = domainVertex2UV;
        hasBest = true;
    }

    if (factors.y == maxFactor &&
        (!hasBest || ReyesDomainTupleLexicographicallyLess(domainVertex1UV, domainVertex2UV, domainVertex0UV, bestDomain0, bestDomain1, bestDomain2)))
    {
        bestRotation = 1u;
        bestDomain0 = domainVertex1UV;
        bestDomain1 = domainVertex2UV;
        bestDomain2 = domainVertex0UV;
        hasBest = true;
    }

    if (factors.z == maxFactor &&
        (!hasBest || ReyesDomainTupleLexicographicallyLess(domainVertex2UV, domainVertex0UV, domainVertex1UV, bestDomain0, bestDomain1, bestDomain2)))
    {
        bestRotation = 2u;
    }

    return bestRotation;
}

float ReyesPatchDomainSignedArea2(float2 baryUv0, float2 baryUv1, float2 baryUv2)
{
    return
        (baryUv1.x - baryUv0.x) * (baryUv2.y - baryUv0.y) -
        (baryUv1.y - baryUv0.y) * (baryUv2.x - baryUv0.x);
}
float ReyesPatchDomainSignedArea2(float3 bary0, float3 bary1, float3 bary2)
{
    return ReyesPatchDomainSignedArea2(bary0.yz, bary1.yz, bary2.yz);
}

float ReyesPatchDomainSignedArea2Encoded(uint encoded0, uint encoded1, uint encoded2)
{
    return ReyesPatchDomainSignedArea2(
        ReyesDecodePatchBarycentrics(encoded0),
        ReyesDecodePatchBarycentrics(encoded1),
        ReyesDecodePatchBarycentrics(encoded2));
}

bool ReyesPatchDomainHasValidSimplex(float3 bary0, float3 bary1, float3 bary2)
{
    return abs(ReyesPatchDomainSignedArea2(bary0, bary1, bary2)) > (1.0f / REYES_PATCH_BARYCENTRIC_COORD_SCALE);
}

bool ReyesPatchDomainHasValidSimplex(float2 baryUv0, float2 baryUv1, float2 baryUv2)
{
    return abs(ReyesPatchDomainSignedArea2(baryUv0, baryUv1, baryUv2)) > (1.0f / REYES_PATCH_BARYCENTRIC_COORD_SCALE);
}

bool ReyesPatchDomainHasValidSimplexEncoded(uint encoded0, uint encoded1, uint encoded2)
{
    return abs(ReyesPatchDomainSignedArea2Encoded(encoded0, encoded1, encoded2)) > (1.0f / REYES_PATCH_BARYCENTRIC_COORD_SCALE);
}

uint3 ReyesQuantizeTessTableFactors(float3 edgeFactors)
{
    return uint3(
        ReyesClampTessTableFactor((uint) ceil(max(edgeFactors.x, 1.0f))),
        ReyesClampTessTableFactor((uint) ceil(max(edgeFactors.y, 1.0f))),
        ReyesClampTessTableFactor((uint) ceil(max(edgeFactors.z, 1.0f))));
}

void ReyesRotatePatchDomainYZX(inout uint domainVertex0Encoded, inout uint domainVertex1Encoded, inout uint domainVertex2Encoded)
{
    const uint original0 = domainVertex0Encoded;
    domainVertex0Encoded = domainVertex1Encoded;
    domainVertex1Encoded = domainVertex2Encoded;
    domainVertex2Encoded = original0;
}

void ReyesRotatePatchDomainYZX(inout float2 domainVertex0UV, inout float2 domainVertex1UV, inout float2 domainVertex2UV)
{
    const float2 original0 = domainVertex0UV;
    domainVertex0UV = domainVertex1UV;
    domainVertex1UV = domainVertex2UV;
    domainVertex2UV = original0;
}

void ReyesRotatePatchDomainZXY(inout uint domainVertex0Encoded, inout uint domainVertex1Encoded, inout uint domainVertex2Encoded)
{
    const uint original0 = domainVertex0Encoded;
    domainVertex0Encoded = domainVertex2Encoded;
    domainVertex2Encoded = domainVertex1Encoded;
    domainVertex1Encoded = original0;
}

void ReyesRotatePatchDomainZXY(inout float2 domainVertex0UV, inout float2 domainVertex1UV, inout float2 domainVertex2UV)
{
    const float2 original0 = domainVertex0UV;
    domainVertex0UV = domainVertex2UV;
    domainVertex2UV = domainVertex1UV;
    domainVertex1UV = original0;
}

void ReyesCanonicalizeTessTableFactorsAndPatchDomain(inout uint3 factors, inout uint domainVertex0Encoded, inout uint domainVertex1Encoded, inout uint domainVertex2Encoded)
{
    const uint rotation = ReyesSelectCanonicalFactorRotation(factors, domainVertex0Encoded, domainVertex1Encoded, domainVertex2Encoded);
    if (rotation == 1u)
    {
        factors = factors.yzx;
        ReyesRotatePatchDomainYZX(domainVertex0Encoded, domainVertex1Encoded, domainVertex2Encoded);
    }
    else if (rotation == 2u)
    {
        factors = factors.zxy;
        ReyesRotatePatchDomainZXY(domainVertex0Encoded, domainVertex1Encoded, domainVertex2Encoded);
    }
}

void ReyesCanonicalizeTessTableFactorsAndPatchDomain(inout uint3 factors, inout float2 domainVertex0UV, inout float2 domainVertex1UV, inout float2 domainVertex2UV)
{
    const uint rotation = ReyesSelectCanonicalFactorRotation(factors, domainVertex0UV, domainVertex1UV, domainVertex2UV);
    if (rotation == 1u)
    {
        factors = factors.yzx;
        ReyesRotatePatchDomainYZX(domainVertex0UV, domainVertex1UV, domainVertex2UV);
    }
    else if (rotation == 2u)
    {
        factors = factors.zxy;
        ReyesRotatePatchDomainZXY(domainVertex0UV, domainVertex1UV, domainVertex2UV);
    }
}

uint ReyesEncodeTessTableConfigFromFactors(uint3 factors)
{
    const uint rotation = ReyesSelectCanonicalFactorRotation(factors, 0u, 1u, 2u);
    if (rotation == 1u)
    {
        factors = factors.yzx;
    }
    else if (rotation == 2u)
    {
        factors = factors.zxy;
    }

    uint index =
        factors.x +
        factors.y * REYES_TESS_TABLE_LOOKUP_SIZE +
        factors.z * (REYES_TESS_TABLE_LOOKUP_SIZE * REYES_TESS_TABLE_LOOKUP_SIZE) -
        (1u + REYES_TESS_TABLE_LOOKUP_SIZE + REYES_TESS_TABLE_LOOKUP_SIZE * REYES_TESS_TABLE_LOOKUP_SIZE);

    if (factors.z > factors.y)
    {
        index |= REYES_TESS_TABLE_FLIP_BIT;
    }

    return index;
}

uint ReyesEncodeTessTableConfig(float3 edgeFactors)
{
    return ReyesEncodeTessTableConfigFromFactors(ReyesQuantizeTessTableFactors(edgeFactors));
}

uint ReyesEncodeCanonicalTessTableConfig(float3 edgeFactors, inout uint domainVertex0Encoded, inout uint domainVertex1Encoded, inout uint domainVertex2Encoded)
{
    uint3 factors = ReyesQuantizeTessTableFactors(edgeFactors);
    ReyesCanonicalizeTessTableFactorsAndPatchDomain(factors, domainVertex0Encoded, domainVertex1Encoded, domainVertex2Encoded);

    uint index =
        factors.x +
        factors.y * REYES_TESS_TABLE_LOOKUP_SIZE +
        factors.z * (REYES_TESS_TABLE_LOOKUP_SIZE * REYES_TESS_TABLE_LOOKUP_SIZE) -
        (1u + REYES_TESS_TABLE_LOOKUP_SIZE + REYES_TESS_TABLE_LOOKUP_SIZE * REYES_TESS_TABLE_LOOKUP_SIZE);

    if (factors.z > factors.y)
    {
        index |= REYES_TESS_TABLE_FLIP_BIT;
    }

    return index;
}

uint ReyesEncodeCanonicalTessTableConfig(float3 edgeFactors, inout float2 domainVertex0UV, inout float2 domainVertex1UV, inout float2 domainVertex2UV)
{
    uint3 factors = ReyesQuantizeTessTableFactors(edgeFactors);
    ReyesCanonicalizeTessTableFactorsAndPatchDomain(factors, domainVertex0UV, domainVertex1UV, domainVertex2UV);

    uint index =
        factors.x +
        factors.y * REYES_TESS_TABLE_LOOKUP_SIZE +
        factors.z * (REYES_TESS_TABLE_LOOKUP_SIZE * REYES_TESS_TABLE_LOOKUP_SIZE) -
        (1u + REYES_TESS_TABLE_LOOKUP_SIZE + REYES_TESS_TABLE_LOOKUP_SIZE * REYES_TESS_TABLE_LOOKUP_SIZE);

    if (factors.z > factors.y)
    {
        index |= REYES_TESS_TABLE_FLIP_BIT;
    }

    return index;
}

uint ReyesGetTessTableConfigIndex(uint tessTableConfigIndex)
{
    return tessTableConfigIndex & ~REYES_TESS_TABLE_FLIP_BIT;
}

bool ReyesIsTessTableConfigFlipped(uint tessTableConfigIndex)
{
    return (tessTableConfigIndex & REYES_TESS_TABLE_FLIP_BIT) != 0u;
}

uint3 ReyesDecodeTessTableFactors(uint tessTableConfigIndex)
{
    uint index = ReyesGetTessTableConfigIndex(tessTableConfigIndex);
    index += 1u + REYES_TESS_TABLE_LOOKUP_SIZE + REYES_TESS_TABLE_LOOKUP_SIZE * REYES_TESS_TABLE_LOOKUP_SIZE;

    const uint mask = REYES_TESS_TABLE_LOOKUP_SIZE - 1u;
    return uint3(
        index & mask,
        (index / REYES_TESS_TABLE_LOOKUP_SIZE) & mask,
        (index / (REYES_TESS_TABLE_LOOKUP_SIZE * REYES_TESS_TABLE_LOOKUP_SIZE)) & mask);
}

CLodReyesTessTableConfigEntry ReyesGetTessTableConfigEntry(StructuredBuffer<CLodReyesTessTableConfigEntry> configBuffer, uint tessTableConfigIndex)
{
    return configBuffer[ReyesGetTessTableConfigIndex(tessTableConfigIndex)];
}

float3 ReyesDecodeTessTableVertexBarycentrics(uint packedVertex)
{
    const float u = float(packedVertex & 0xFFFFu) / REYES_PATCH_BARYCENTRIC_COORD_SCALE;
    const float v = float(packedVertex >> 16u) / REYES_PATCH_BARYCENTRIC_COORD_SCALE;
    return float3(1.0f - u - v, u, v);
}

uint3 ReyesDecodeTessTableTriangleIndices(uint packedTriangle)
{
    return uint3(
        packedTriangle & 0xFFu,
        (packedTriangle >> 8u) & 0xFFu,
        (packedTriangle >> 16u) & 0xFFu);
}

float3 ReyesGetTessTableConfigVertexBarycentrics(
    StructuredBuffer<CLodReyesTessTableConfigEntry> configBuffer,
    StructuredBuffer<uint> vertexBuffer,
    uint tessTableConfigIndex,
    uint vertexIndex)
{
    const CLodReyesTessTableConfigEntry configEntry = ReyesGetTessTableConfigEntry(configBuffer, tessTableConfigIndex);
    float3 barycentrics = ReyesDecodeTessTableVertexBarycentrics(vertexBuffer[configEntry.firstVertex + vertexIndex]);
    if (ReyesIsTessTableConfigFlipped(tessTableConfigIndex))
    {
        barycentrics = barycentrics.yxz;
    }

    return barycentrics;
}

uint3 ReyesGetTessTableConfigTriangleVertexIndices(
    StructuredBuffer<CLodReyesTessTableConfigEntry> configBuffer,
    StructuredBuffer<uint> triangleBuffer,
    uint tessTableConfigIndex,
    uint triangleIndex)
{
    const CLodReyesTessTableConfigEntry configEntry = ReyesGetTessTableConfigEntry(configBuffer, tessTableConfigIndex);
    uint3 indices = ReyesDecodeTessTableTriangleIndices(triangleBuffer[configEntry.firstTriangle + triangleIndex]);
    if (ReyesIsTessTableConfigFlipped(tessTableConfigIndex))
    {
        indices = indices.xzy;
    }

    return indices;
}

uint ReyesGetDicePatchSegments(CLodReyesDiceQueueEntry diceEntry)
{
    const uint3 tessFactors = ReyesDecodeTessTableFactors(diceEntry.tessTableConfigIndex);
    const uint tessSegments = max(tessFactors.x, max(tessFactors.y, tessFactors.z));
    return max(1u, tessSegments);
}

uint ReyesGetDicePatchMicroTriangleCount(StructuredBuffer<CLodReyesTessTableConfigEntry> configBuffer, CLodReyesDiceQueueEntry diceEntry)
{
    return ReyesGetTessTableConfigEntry(configBuffer, diceEntry.tessTableConfigIndex).numTriangles;
}

uint ReyesGetDicePatchVertexCount(StructuredBuffer<CLodReyesTessTableConfigEntry> configBuffer, CLodReyesDiceQueueEntry diceEntry)
{
    return ReyesGetTessTableConfigEntry(configBuffer, diceEntry.tessTableConfigIndex).numVertices;
}

float3 ReyesMakePatchGridBarycentrics(uint col, uint row, uint tessSegments)
{
    const float invSegments = 1.0f / float(max(tessSegments, 1u));
    const float u = float(col) * invSegments;
    const float v = float(row) * invSegments;
    return float3(saturate(1.0f - u - v), u, v);
}

float3 ReyesComposeSourceBarycentricsPoint(float3 patchBary, float3 domain0, float3 domain1, float3 domain2)
{
    float3 sourceBarycentrics =
        domain0 * patchBary.x +
        domain1 * patchBary.y +
        domain2 * patchBary.z;
    return sourceBarycentrics;
}

float3 ReyesInterpolateFloat3Precise(float3 value0, float3 value1, float3 value2, float3 barycentrics)
{
    float3 result =
        value0 * barycentrics.x +
        value1 * barycentrics.y +
        value2 * barycentrics.z;
    return result;
}

float2 ReyesInterpolateFloat2Precise(float2 value0, float2 value1, float2 value2, float3 barycentrics)
{
    float2 result =
        value0 * barycentrics.x +
        value1 * barycentrics.y +
        value2 * barycentrics.z;
    return result;
}

void ReyesDecodeMicroTrianglePatchDomain(
    StructuredBuffer<CLodReyesTessTableConfigEntry> configBuffer,
    StructuredBuffer<uint> vertexBuffer,
    StructuredBuffer<uint> triangleBuffer,
    uint triIndex,
    CLodReyesDiceQueueEntry diceEntry,
    out float3 bary0,
    out float3 bary1,
    out float3 bary2)
{
    const uint3 triangleIndices = ReyesGetTessTableConfigTriangleVertexIndices(configBuffer, triangleBuffer, diceEntry.tessTableConfigIndex, triIndex);
    bary0 = ReyesGetTessTableConfigVertexBarycentrics(configBuffer, vertexBuffer, diceEntry.tessTableConfigIndex, triangleIndices.x);
    bary1 = ReyesGetTessTableConfigVertexBarycentrics(configBuffer, vertexBuffer, diceEntry.tessTableConfigIndex, triangleIndices.y);
    bary2 = ReyesGetTessTableConfigVertexBarycentrics(configBuffer, vertexBuffer, diceEntry.tessTableConfigIndex, triangleIndices.z);
}

#endif // REYES_PATCH_DOMAIN_HLSLI
