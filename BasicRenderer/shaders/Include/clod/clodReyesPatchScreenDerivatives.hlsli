#ifndef CLOD_REYES_PATCH_SCREEN_DERIVATIVES_HLSLI
#define CLOD_REYES_PATCH_SCREEN_DERIVATIVES_HLSLI

// Screen derivatives of a value interpolated over a patch triangle: projects the corners to the culling camera's reference
// pixel grid and solves for d(value)/dx and d(value)/dy, in place of the pixel-quad derivatives a compute shader lacks.

#include "include/clod/clodReyesPatch.hlsli"

float2 ReyesProjectToReferencePixel(ClodCullingCamera camera, float3 positionWS, out bool valid)
{
    const float4 clip = mul(float4(positionWS, 1.0f), camera.viewProjection);
    valid = abs(clip.w) > 1.0e-5f;
    const float2 ndc = valid ? clip.xy / clip.w : 0.0f.xx;
    const float aspect = max(abs(camera.projY / max(camera.projX, 1.0e-5f)), 1.0e-5f);
    const float viewportHeight = ReyesViewportHeightPixels(camera);
    return float2(
        (ndc.x * 0.5f + 0.5f) * viewportHeight * aspect,
        (0.5f - ndc.y * 0.5f) * viewportHeight);
}

bool ReyesEstimateFloat2DerivativesFromPatch(
    ClodCullingCamera camera,
    float3 position0WS,
    float3 position1WS,
    float3 position2WS,
    float2 value0,
    float2 value1,
    float2 value2,
    out float2 dValueDx,
    out float2 dValueDy)
{
    dValueDx = 0.0f.xx;
    dValueDy = 0.0f.xx;

    bool valid0;
    bool valid1;
    bool valid2;
    const float2 screen0 = ReyesProjectToReferencePixel(camera, position0WS, valid0);
    const float2 screen1 = ReyesProjectToReferencePixel(camera, position1WS, valid1);
    const float2 screen2 = ReyesProjectToReferencePixel(camera, position2WS, valid2);
    if (!valid0 || !valid1 || !valid2)
    {
        return false;
    }

    const float2 screenEdge1 = screen1 - screen0;
    const float2 screenEdge2 = screen2 - screen0;
    const float det = screenEdge1.x * screenEdge2.y - screenEdge1.y * screenEdge2.x;
    if (abs(det) <= 1.0e-5f)
    {
        return false;
    }

    const float2 valueEdge1 = value1 - value0;
    const float2 valueEdge2 = value2 - value0;
    const float invDet = rcp(det);
    dValueDx = (screenEdge2.y * valueEdge1 - screenEdge1.y * valueEdge2) * invDet;
    dValueDy = (-screenEdge2.x * valueEdge1 + screenEdge1.x * valueEdge2) * invDet;

    return all(isfinite(dValueDx)) && all(isfinite(dValueDy));
}

#endif // CLOD_REYES_PATCH_SCREEN_DERIVATIVES_HLSLI
