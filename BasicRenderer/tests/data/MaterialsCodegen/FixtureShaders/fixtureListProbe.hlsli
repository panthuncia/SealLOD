#ifndef FIXTURE_LIST_PROBE_HLSLI
#define FIXTURE_LIST_PROBE_HLSLI

// record_list.mtlx's fixture_list_probe (ND_fixture_list_probe): samples its texture handle argument, a handle from data (a
// record list's field, OP9.2), at its coordinate; black where the handle names no texture. MaterialsCodegenGpuTests' CPU twin
// reads the texel fixture the same way.
void FixtureListProbe(MaterialsHostSample s, MaterialsTexture tex, float2 texcoord, out float3 color)
{
    color = 0.0f.xxx;
    if (MaterialsTextureValid(tex))
    {
        color = MaterialsHostSampleRole(s, tex.entry, tex.role, MATERIALS_SAMPLE_CUSTOM, float2(texcoord.x, 1.0f - texcoord.y), 0.0f.xx, 0.0f.xx).xyz;
    }
}

#endif
