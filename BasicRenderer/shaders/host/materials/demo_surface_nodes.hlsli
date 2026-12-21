#ifndef HOST_MATERIALS_DEMO_SURFACE_NODES_HLSLI
#define HOST_MATERIALS_DEMO_SURFACE_NODES_HLSLI

// The demo's custom surface node (Materials_Overhaul_Plan.md OP7.2; Scripting/Scenarios/Materials/custom_surface.mtlx's
// ND_demo_stripes, the scenario CustomSurface.cs): one slab whose albedo alternates in stripes along world x. A program that
// uses the node includes this file (the node definition's orgmhlsl implementation names it under the MaterialsHost/ prefix).
// The world position arrives as a dual (orgmderivative passthrough:position), so the stripes are box filtered over the sample's
// footprint, which keeps raster and path traced images of them comparable.

// The integral of a unit-period square wave that is 1 on [0.5, 1).
float DemoStripesIntegral(float x)
{
    return floor(x) * 0.5f + max(frac(x) - 0.5f, 0.0f);
}

bool DemoStripes(MaterialsHostSample s, float3 position, float3 positionDx, float3 positionDy, float scale, float3 colorA, float3 colorB,
                 float roughness, float3 normal, out MaterialsClosure c)
{
    c = MaterialsDefaultClosure();
    const float t = position.x * scale;
    const float w = max(max(abs(positionDx.x), abs(positionDy.x)) * scale, 1.0e-4f);
    const float b = saturate((DemoStripesIntegral(t + 0.5f * w) - DemoStripesIntegral(t - 0.5f * w)) / w);
    c.diffuseAlbedo = lerp(colorA, colorB, b);
    c.f0 = 0.04f.xxx;
    c.f90 = 1.0f.xxx;
    c.roughness = saturate(roughness);
    const float l = length(normal);
    c.normal = l > 1.0e-6f ? normal / l : float3(0.0f, 1.0f, 0.0f);
    return true;
}

#endif // HOST_MATERIALS_DEMO_SURFACE_NODES_HLSLI
