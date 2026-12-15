#ifndef MATERIALS_MATERIAL_PROVIDER_VIEW_HLSLI
#define MATERIALS_MATERIAL_PROVIDER_VIEW_HLSLI

// The generated accessor of a resource view provider (Materials_Overhaul_Plan.md §3.3 "Resource view", OP8.3). A program
// reading a view calls MaterialsViewRead with the coordinate its standard addressing names (read from the host: the world
// position, or UV set 0 in MaterialX space) and the descriptor indices of the provider's three resources, each named by
// OptionalResourceDescriptorIndex in the generated code so the slot scan binds them:
//   - the export, a Texture2D<float4> the producer writes (filtered here by hand: four Loads, so every host reads the same bits);
//   - the fallback, a Texture2D<float4> whose texel (0, 0) is read when the producer did not run this frame;
//   - the state, a StructuredBuffer<uint4>: [0].x non-zero when the export is valid this frame; for world-planar, [1] and [2]
//     the planar rows U and V (float4 as uint4): uv = (dot(float4(P, 1), U), dot(float4(P, 1), V)).
// Outside [0, 1]^2 the view has no value (false: the declaration's default). A resource the pass does not declare reads as
// absent: no state, no value; no export, the fallback; no fallback either, no value.

#define MATERIALS_VIEW_ADDRESSING_WORLD_PLANAR 0u // SlabCore ViewAddressing::WorldPlanar
#define MATERIALS_VIEW_ADDRESSING_UV 1u           // ViewAddressing::Uv
#define MATERIALS_VIEW_ABSENT 0xFFFFFFFFu

float4 MaterialsViewTexel(Texture2D<float4> t, int2 p, int2 size)
{
    return t.Load(int3(clamp(p, int2(0, 0), size - 1), 0));
}

bool MaterialsViewRead(uint addressing, float4 c, float4 cx, float4 cy, uint exportIndex, uint fallbackIndex, uint stateIndex, out float4 value,
    out float4 ddx, out float4 ddy)
{
    value = 0.0f.xxxx;
    ddx = 0.0f.xxxx;
    ddy = 0.0f.xxxx;
    if (stateIndex == MATERIALS_VIEW_ABSENT)
    {
        return false;
    }
    StructuredBuffer<uint4> state = ResourceDescriptorHeap[stateIndex];
    float2 uv, uvx, uvy;
    if (addressing == MATERIALS_VIEW_ADDRESSING_WORLD_PLANAR)
    {
        const float4 u = asfloat(state[1]);
        const float4 v = asfloat(state[2]);
        uv = float2(dot(float4(c.xyz, 1.0f), u), dot(float4(c.xyz, 1.0f), v));
        uvx = float2(dot(cx.xyz, u.xyz), dot(cx.xyz, v.xyz));
        uvy = float2(dot(cy.xyz, u.xyz), dot(cy.xyz, v.xyz));
    }
    else
    {
        // MaterialX texcoord is (u, 1 - v) of the stored, top-left set (Materials_Language_Reference.md §1.2).
        uv = float2(c.x, 1.0f - c.y);
        uvx = float2(cx.x, -cx.y);
        uvy = float2(cy.x, -cy.y);
    }
    if (any(uv < 0.0f) || any(uv > 1.0f))
    {
        return false;
    }
    if (state[0].x == 0u || exportIndex == MATERIALS_VIEW_ABSENT)
    {
        if (fallbackIndex == MATERIALS_VIEW_ABSENT)
        {
            return false;
        }
        Texture2D<float4> fallback = ResourceDescriptorHeap[fallbackIndex];
        value = fallback.Load(int3(0, 0, 0));
        return true;
    }
    Texture2D<float4> view = ResourceDescriptorHeap[exportIndex];
    uint width, height;
    view.GetDimensions(width, height);
    const int2 size = int2(max(width, 1u), max(height, 1u));
    const float2 t = uv * float2(size) - 0.5f;
    const float2 base = floor(t);
    const float2 f = t - base;
    const int2 p = int2(base);
    const float4 a = MaterialsViewTexel(view, p, size);
    const float4 b = MaterialsViewTexel(view, p + int2(1, 0), size);
    const float4 d = MaterialsViewTexel(view, p + int2(0, 1), size);
    const float4 e = MaterialsViewTexel(view, p + int2(1, 1), size);
    const float4 top = lerp(a, b, f.x);
    const float4 bottom = lerp(d, e, f.x);
    value = lerp(top, bottom, f.y);
    // The bilinear's own gradient, chained through the coordinate's.
    const float4 dU = lerp(b - a, e - d, f.y) * float(size.x);
    const float4 dV = (bottom - top) * float(size.y);
    ddx = dU * uvx.x + dV * uvx.y;
    ddy = dU * uvy.x + dV * uvy.y;
    return true;
}

#endif
