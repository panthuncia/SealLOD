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

// A host that serves no resource view (the codegen test, without a descriptor heap) defines MATERIALS_HOST_NO_VIEWS.
#ifndef MATERIALS_HOST_NO_VIEWS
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

// --- Record lists (OP9.2; Materials_Overhaul_Plan.md §11.5 "Record lists") ------------------------------------------------------
// A record list is a resource view whose export is a StructuredBuffer<uint4>: rows [0, cells) are the cells' headers (x: the
// cell's first record row, y: its record count), the records follow, `stride` rows each (SlabCore LayoutRecord). The state is
// the view's ([0].x available this frame; [1], [2] the planar rows for world-planar) and [3].xy the cell grid over [0, 1]^2.
// Without the state or the export, when unavailable, or outside [0, 1]^2, the list is empty (count 0: every field reads its
// default). The generated code reads MaterialsListOpen once per read and MaterialsListRow for a field's row.
//
// A host may serve the buffers itself (the codegen test does): define MATERIALS_HOST_LIST_LOADS and
// uint4 MaterialsHostListStateRow(uint stateIndex, uint row) and uint4 MaterialsHostListRow(uint exportIndex, uint row).

#ifndef MATERIALS_HOST_LIST_LOADS
uint4 MaterialsHostListStateRow(uint stateIndex, uint row)
{
    StructuredBuffer<uint4> state = ResourceDescriptorHeap[stateIndex];
    return state[row];
}

uint4 MaterialsHostListRow(uint exportIndex, uint row)
{
    StructuredBuffer<uint4> records = ResourceDescriptorHeap[NonUniformResourceIndex(exportIndex)];
    return records[row];
}
#endif

struct MaterialsList
{
    uint records; // the export's descriptor index
    uint first;   // the cell's first record row
    uint count;   // records in the cell (0: empty)
    uint stride;  // rows per record
};

MaterialsList MaterialsListEmpty()
{
    MaterialsList l;
    l.records = MATERIALS_VIEW_ABSENT;
    l.first = 0u;
    l.count = 0u;
    l.stride = 1u;
    return l;
}

MaterialsList MaterialsListOpen(uint addressing, float4 c, uint exportIndex, uint stateIndex, uint strideRows)
{
    MaterialsList l = MaterialsListEmpty();
    if (stateIndex == MATERIALS_VIEW_ABSENT || exportIndex == MATERIALS_VIEW_ABSENT)
    {
        return l;
    }
    if (MaterialsHostListStateRow(stateIndex, 0u).x == 0u)
    {
        return l;
    }
    float2 uv;
    if (addressing == MATERIALS_VIEW_ADDRESSING_WORLD_PLANAR)
    {
        const float4 u = asfloat(MaterialsHostListStateRow(stateIndex, 1u));
        const float4 v = asfloat(MaterialsHostListStateRow(stateIndex, 2u));
        uv = float2(dot(float4(c.xyz, 1.0f), u), dot(float4(c.xyz, 1.0f), v));
    }
    else
    {
        uv = float2(c.x, 1.0f - c.y); // MaterialX texcoord, as MaterialsViewRead
    }
    if (any(uv < 0.0f) || any(uv > 1.0f))
    {
        return l;
    }
    const uint2 grid = max(MaterialsHostListStateRow(stateIndex, 3u).xy, uint2(1u, 1u));
    const uint2 cell = min(uint2(uv * float2(grid)), grid - 1u);
    const uint4 header = MaterialsHostListRow(exportIndex, cell.y * grid.x + cell.x);
    l.records = exportIndex;
    l.first = header.x;
    l.count = header.y;
    l.stride = max(strideRows, 1u);
    return l;
}

// Row `row` of record `element` (the caller checks element < l.count).
uint4 MaterialsListRow(MaterialsList l, uint element, uint row)
{
    return MaterialsHostListRow(l.records, l.first + element * l.stride + row);
}

#endif
