#ifndef FIXTURE_STRIPES_HLSLI
#define FIXTURE_STRIPES_HLSLI

// MaterialsCodegenGpuTests' stand-in for custom_surface.mtlx's fixture_stripes (ND_fixture_stripes), a custom surface node
// (OP7.2): one slab whose albedo is the color_a argument and whose other parameters are the constants the f64 reference's
// twin holds (the test's customSurfaces), so the test checks the call and the closure's binding, not a stripe pattern.
bool FixtureStripes(MaterialsHostSample s, float3 position, float3 positionDx, float3 positionDy, float scale, float3 colorA, float3 colorB,
                    out MaterialsClosure c)
{
    c = MaterialsDefaultClosure();
    c.diffuseAlbedo = colorA;
    c.f0 = float3(0.05f, 0.05f, 0.05f);
    c.f90 = float3(1.0f, 1.0f, 1.0f);
    c.roughness = 0.45f;
    c.normal = float3(0.0f, 0.0f, 1.0f);
    return true;
}

#endif
