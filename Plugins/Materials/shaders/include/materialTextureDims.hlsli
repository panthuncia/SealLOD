#ifndef MATERIALS_MATERIAL_TEXTURE_DIMS_HLSLI
#define MATERIALS_MATERIAL_TEXTURE_DIMS_HLSLI

// Texture handles beyond 2D (Materials_Language_Reference.md §3.8, plan §3.1; Materials_Cutover.md W103): brlib's br_image2darray,
// br_image3d and br_imagecube sample a handle from data (a record list's brtexture2darray, brtexture3d or brtexturecube field) by
// these functions. The generated code includes this file only when a program samples one, after materialProgram.hlsli.
//
// The module samples them itself: the handle is a binding span entry (MaterialsDataTexture), its descriptor and sampler indices
// name the texture's view and its sampler in the descriptor heaps. Unlike a 2D texture these are resident: no streaming, no
// feedback, so no host function is needed. Coordinates and gradients are in D3D space (the generator flips v, as for image).
//
// A host may sample them itself (the codegen test does, without a descriptor heap): define MATERIALS_HOST_TEXTURE_DIMS and
//   float4 MaterialsHostSampleTexture2DArray(MaterialBindingSpanEntry entry, float2 uv, int layer, float2 ddx, float2 ddy)
//   float4 MaterialsHostSampleTexture3D(MaterialBindingSpanEntry entry, float3 uvw, float3 ddx, float3 ddy)
//   float4 MaterialsHostSampleTextureCube(MaterialBindingSpanEntry entry, float3 direction, float3 ddx, float3 ddy)

#ifndef MATERIALS_HOST_TEXTURE_DIMS
float4 MaterialsHostSampleTexture2DArray(MaterialBindingSpanEntry entry, float2 uv, int layer, float2 ddx, float2 ddy)
{
    Texture2DArray<float4> texture = ResourceDescriptorHeap[NonUniformResourceIndex(entry.descriptorIndex)];
    SamplerState textureSampler = SamplerDescriptorHeap[NonUniformResourceIndex(entry.samplerIndex)];
    // The array index: D3D rounds it and clamps it to the array (SampleGrad's third coordinate).
    return texture.SampleGrad(textureSampler, float3(uv, float(layer)), ddx, ddy);
}

float4 MaterialsHostSampleTexture3D(MaterialBindingSpanEntry entry, float3 uvw, float3 ddx, float3 ddy)
{
    Texture3D<float4> texture = ResourceDescriptorHeap[NonUniformResourceIndex(entry.descriptorIndex)];
    SamplerState textureSampler = SamplerDescriptorHeap[NonUniformResourceIndex(entry.samplerIndex)];
    return texture.SampleGrad(textureSampler, uvw, ddx, ddy);
}

float4 MaterialsHostSampleTextureCube(MaterialBindingSpanEntry entry, float3 direction, float3 ddx, float3 ddy)
{
    TextureCube<float4> texture = ResourceDescriptorHeap[NonUniformResourceIndex(entry.descriptorIndex)];
    SamplerState textureSampler = SamplerDescriptorHeap[NonUniformResourceIndex(entry.samplerIndex)];
    return texture.SampleGrad(textureSampler, direction, ddx, ddy);
}
#endif

// The generated code calls these on a valid handle (MaterialsTextureValid).
float4 MaterialsSampleTexture2DArray(MaterialsTexture t, float2 uv, int layer, float2 ddx, float2 ddy)
{
    return MaterialsHostSampleTexture2DArray(t.entry, uv, layer, ddx, ddy);
}

float4 MaterialsSampleTexture3D(MaterialsTexture t, float3 uvw, float3 ddx, float3 ddy)
{
    return MaterialsHostSampleTexture3D(t.entry, uvw, ddx, ddy);
}

float4 MaterialsSampleTextureCube(MaterialsTexture t, float3 direction, float3 ddx, float3 ddy)
{
    return MaterialsHostSampleTextureCube(t.entry, direction, ddx, ddy);
}

#endif // MATERIALS_MATERIAL_TEXTURE_DIMS_HLSLI
