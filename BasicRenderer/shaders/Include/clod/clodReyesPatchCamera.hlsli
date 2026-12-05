#ifndef CLOD_REYES_PATCH_CAMERA_HLSLI
#define CLOD_REYES_PATCH_CAMERA_HLSLI

// Reyes estimates of a culling camera's screen footprint: world units per pixel at a depth and a point's view depth, and
// stable per-point world derivatives built from them (one pixel along the view's right and up axes), for sampling that must
// give a shared edge point the same mip in every patch that touches it.

#include "include/clod/clodReyesPatch.hlsli"

float ReyesEstimateWorldUnitsPerPixel(ClodCullingCamera camera, float depth)
{
    const float projectionScale = max(abs(camera.projY), 1.0e-5f) * (0.5f * ReyesViewportHeightPixels(camera));
    if (camera.isOrtho != 0u)
    {
        return ReyesDiceRatePixels(camera) / max(projectionScale, 1.0e-5f);
    }

    return ReyesDiceRatePixels(camera) * max(depth, max(camera.zNear, 1.0e-3f)) / projectionScale;
}

float ReyesEstimatePointDepth(ClodCullingCamera camera, float3 positionWS)
{
    const float3 cameraToPoint = positionWS - camera.positionWorldSpace.xyz;
    const float viewDepth = abs(dot(cameraToPoint, normalize(camera.viewForwardWorld.xyz)));
    return max(viewDepth, max(camera.zNear, 1.0e-3f));
}

void ReyesEstimateStableTerrainDerivatives(ClodCullingCamera camera, float3 positionWS, out float3 dpdxWS, out float3 dpdyWS)
{
    const float worldUnitsPerPixel = ReyesEstimateWorldUnitsPerPixel(camera, ReyesEstimatePointDepth(camera, positionWS));
    dpdxWS = camera.viewRightWorld.xyz * worldUnitsPerPixel;
    dpdyWS = camera.viewUpWorld.xyz * worldUnitsPerPixel;
}

#endif // CLOD_REYES_PATCH_CAMERA_HLSLI
