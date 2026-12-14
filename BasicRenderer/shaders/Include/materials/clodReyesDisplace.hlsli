#ifndef CLOD_REYES_DISPLACE_HLSLI
#define CLOD_REYES_DISPLACE_HLSLI

// A Reyes micro-triangle's displacement at resolve time uses the camera the dicing displaced with, so the resolve's surface
// lands on the visibility buffer's depth (the compiled program host's Reyes variant, MaterialsHost/materials_program_pixel.hlsli).
// Needs clod/clodFetch.hlsli included first.

#include "include/reyesPatchCommon.hlsli"

// The camera the dicing displaced with, from the resolve's camera (its fade and footprint estimates read it).
ClodCullingCamera ClodReyesCullingCamera(ClodCamera cam)
{
    ClodCullingCamera reyesCamera = (ClodCullingCamera)0;
    reyesCamera.positionWorldSpace = cam.positionWorldSpace;
    reyesCamera.projX = cam.projection._11;
    reyesCamera.projY = cam.projection._22;
    reyesCamera.zNear = cam.zNear;
    reyesCamera.isOrtho = cam.isOrtho ? 1u : 0u;
    reyesCamera.viewportWidth = float(cam.depthResX);
    reyesCamera.viewportHeight = float(cam.depthResY);
    reyesCamera.reyesDiceRatePixels = 1.0f;
    reyesCamera.viewRightWorld = float4(cam.viewInverse._11, cam.viewInverse._12, cam.viewInverse._13, 0.0f);
    reyesCamera.viewUpWorld = float4(cam.viewInverse._21, cam.viewInverse._22, cam.viewInverse._23, 0.0f);
    reyesCamera.viewForwardWorld = float4(cam.viewInverse._31, cam.viewInverse._32, cam.viewInverse._33, 0.0f);
    reyesCamera.viewProjection = mul(cam.view, cam.projection);
    return reyesCamera;
}

#endif // CLOD_REYES_DISPLACE_HLSLI
