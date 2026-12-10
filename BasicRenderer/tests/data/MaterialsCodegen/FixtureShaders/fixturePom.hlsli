#ifndef FIXTURE_POM_HLSLI
#define FIXTURE_POM_HLSLI

// MaterialsCodegenGpuTests' stand-in for pom_texture_handle.mtlx's fixture_pom (ND_fixture_pom): the constant outputs the f64
// reference's CPU twin returns. It takes the height map as a texture handle (MaterialsTexture) and does not sample it. Its
// texcoord is the passthrough input, so it arrives as a dual (Materials_Language_Reference.md §3.8).
void FixturePom(MaterialsHostSample s, MaterialsTexture heightmap, float2 texcoord, float2 texcoordDdx, float2 texcoordDdy, float heightScale, int steps,
    out float2 texcoordOut, out float depth)
{
    texcoordOut = float2(0.3f, 0.6f);
    depth = 0.1f;
}

#endif
