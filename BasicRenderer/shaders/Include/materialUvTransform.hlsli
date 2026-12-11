#ifndef MATERIAL_UV_TRANSFORM_HLSLI
#define MATERIAL_UV_TRANSFORM_HLSLI

// A material's KHR_texture_transform (MaterialUvTransform, MaterialDescription.h), applied to a material texture's UV
// after its UV set is selected. One transform covers every texture slot of the material. The coverage row stores the 2x2
// linear part minus identity and the offset (BuildMaterialUvTransformGpu), so a zeroed row is the identity:
//   u' = u + dot(delta.xy, uv) + offset.x
//   v' = v + dot(delta.zw, uv) + offset.y
// UV gradients take the linear part only.

float2 ApplyMaterialUvTransformToUv(float4 linearDelta, float2 offset, float2 uv)
{
    return uv + float2(dot(linearDelta.xy, uv), dot(linearDelta.zw, uv)) + offset;
}

float2 ApplyMaterialUvTransformToGradient(float4 linearDelta, float2 dUV)
{
    return dUV + float2(dot(linearDelta.xy, dUV), dot(linearDelta.zw, dUV));
}

// How the transform scales an isotropic UV footprint (a ray cone's): the square root of its linear part's determinant.
float MaterialUvTransformFootprintScale(float4 linearDelta)
{
    const float m00 = 1.0f + linearDelta.x;
    const float m11 = 1.0f + linearDelta.w;
    return sqrt(abs(m00 * m11 - linearDelta.y * linearDelta.z));
}

#endif // MATERIAL_UV_TRANSFORM_HLSLI
