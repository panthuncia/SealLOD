// Mesh colliders' signed distance fields (step S8a; docs/hair.md, "Mesh collision (S8a)"; HairMeshColliderGPU,
// HairMeshFieldShared.h). Before the grid and simulate passes, each mesh collider the frame builds (a skinned entity whose
// pose changed while its instance is simulated, or a collider built for the first time) takes, with a barrier between each:
//   HairMeshSkinCS       - one thread per proxy vertex: its rest position through its four skin influences (the entity's
//                          bone palette, mesh space; the rest pose without a skin) into Hair.MeshSkinned;
//   HairMeshClearCS      - one thread per cell: the splat's seeds empty (scratch A);
//   HairMeshSplatCS      - one thread per triangle: every cell whose centre is within HAIR_MESH_BAND_VOXELS of the
//                          triangle takes the nearest such triangle (an atomic minimum of HairMeshPackSeed);
//   HairMeshSeedCS       - one thread per cell: the seeds to triangle ids;
//   HairMeshJumpCS       - one thread per cell, once per step (HairMeshFirstJump down to 1, then 1 again): the jump flood,
//                          each cell keeping the nearest of its own triangle and its 26 neighbours' at the step;
//   HairMeshClearCS      - again, on the scratch buffer the flood did not leave its ids in: the winding counts to 0;
//   HairMeshWindingCS    - one thread per triangle: its crossing with each column of cell centres under it
//                          (HairMeshColumnCrossing), added at the first cell above the crossing;
//   HairMeshWindingSumCS - one thread per column: the crossings summed up the column, each cell's winding number;
//   HairMeshFinalizeCS   - one thread per cell: the distance from its centre to its triangle, negative where its winding
//                          is above 0, into the collider's field slot.
// Step S10c, with the collider's closeRadius above 0 (gap closing, HairMeshCloseReach in HairMeshFieldShared.h):
//   HairMeshCloseSeedCS  - one thread per cell: a cell at least the radius out with a neighbour under it is its own seed
//                          (scratch A), others none;
//   HairMeshCloseJumpCS  - the jump flood again, over the cells under the radius, of the reach to the seeds' boundary
//                          points;
//   HairMeshCloseResolveCS - one thread per cell: its closed distance into the other scratch buffer;
//   HairMeshCloseApplyCS - one thread per cell: that into the field slot (after every resolve read the field as it was).
// The collider's row says where everything is; the CPU makes the row point at the slots this build writes.

#include "HairShaders/hairCommon.hlsli"

// HairMeshFieldPass::Record. The bone palettes are bound by name.
#define HAIR_MESH_COLLIDERS UintRootConstant0   // StructuredBuffer<HairMeshColliderGPU>
#define HAIR_MESH_VERTICES UintRootConstant1    // StructuredBuffer<HairMeshVertexGPU>
#define HAIR_MESH_TRIANGLES UintRootConstant2   // StructuredBuffer<HairMeshTriangleGPU>
#define HAIR_MESH_SKINNED_RW UintRootConstant3  // RWStructuredBuffer<float4>: a vertex's skinned position
#define HAIR_MESH_FIELDS_RW UintRootConstant4   // RWStructuredBuffer<uint2>: the fields' cells
#define HAIR_MESH_SCRATCH_A UintRootConstant5   // RWStructuredBuffer<uint>: a cell's seed, then the flood's ids (ping)
#define HAIR_MESH_SCRATCH_B UintRootConstant6   // RWStructuredBuffer<uint>: the flood's ids (pong)
#define HAIR_MESH_ROW UintRootConstant7         // the collider's row
// Bit 31: the flood's ids are in B (A otherwise), for HairMeshJumpCS (its source), HairMeshFinalizeCS and the winding
// passes (which use the other buffer). The low bits: HairMeshJumpCS's step; HairMeshClearCS clears the seeds with 0 and
// the winding counts otherwise.
#define HAIR_MESH_STEP UintRootConstant8

#include "HairShaders/hairRootFrame.hlsli"
#include "HairShaders/hairMeshField.hlsli" // HairMeshFieldShared.h

#define HAIR_MESH_IDS_IN_B ((HAIR_MESH_STEP & 0x80000000u) != 0u)

float3 HairMeshCellCentre(HairMeshColliderGPU field, uint3 cell)
{
    return field.origin + (float3(cell) + 0.5f) * field.voxel;
}

uint3 HairMeshCellOf(HairMeshColliderGPU field, uint cell)
{
    return uint3(cell % field.resolutionX, (cell / field.resolutionX) % field.resolutionY, cell / (field.resolutionX * field.resolutionY));
}

uint HairMeshCellCount(HairMeshColliderGPU field)
{
    return field.resolutionX * field.resolutionY * field.resolutionZ;
}

float3 HairMeshPosition(HairMeshColliderGPU field, uint vertex)
{
    RWStructuredBuffer<float4> skinned = ResourceDescriptorHeap[HAIR_MESH_SKINNED_RW];
    return skinned[field.skinnedBase + vertex].xyz;
}

void HairMeshCorners(HairMeshColliderGPU field, uint triangleIndex, out float3 a, out float3 b, out float3 c)
{
    StructuredBuffer<HairMeshTriangleGPU> triangles = ResourceDescriptorHeap[HAIR_MESH_TRIANGLES];
    const HairMeshTriangleGPU t = triangles[field.triangleBase + triangleIndex];
    a = HairMeshPosition(field, t.a);
    b = HairMeshPosition(field, t.b);
    c = HairMeshPosition(field, t.c);
}

float HairMeshDistanceTo(HairMeshColliderGPU field, uint triangleIndex, float3 p)
{
    float3 a, b, c;
    HairMeshCorners(field, triangleIndex, a, b, c);
    return HairMeshTriangleDistance(p, a, b, c);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void HairMeshSkinCS(uint3 dispatchId : SV_DispatchThreadID)
{
    StructuredBuffer<HairMeshColliderGPU> colliders = ResourceDescriptorHeap[HAIR_MESH_COLLIDERS];
    const HairMeshColliderGPU field = colliders[HAIR_MESH_ROW];
    const uint vertexIndex = dispatchId.x;
    if (vertexIndex >= field.vertexCount)
    {
        return;
    }
    StructuredBuffer<HairMeshVertexGPU> vertices = ResourceDescriptorHeap[HAIR_MESH_VERTICES];
    RWStructuredBuffer<float4> skinned = ResourceDescriptorHeap[HAIR_MESH_SKINNED_RW];
    const HairMeshVertexGPU vertex = vertices[field.vertexBase + vertexIndex];
    float4x4 skin = HairRootIdentity;
    if (field.skinningInstanceSlot != HAIR_INVALID_INDEX)
    {
        StructuredBuffer<SkinningInstanceGPUInfo> infos =
            ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SkeletonResources::SkinningInstanceInfo)];
        StructuredBuffer<HairRootSkinMatrix> bones = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SkeletonResources::BoneTransforms)];
        const SkinningInstanceGPUInfo info = infos[field.skinningInstanceSlot];
        float4x4 sum = (float4x4)0;
        float total = 0.0f;
        for (uint i = 0u; i < 4u; ++i)
        {
            if (vertex.weights[i] > 0.0f && vertex.joints[i] < info.boneCount)
            {
                sum += vertex.weights[i] * bones[info.transformOffsetMatrices + vertex.joints[i]];
                total += vertex.weights[i];
            }
        }
        if (total > 1.0e-8f)
        {
            skin = sum * rcp(total);
        }
    }
    skinned[field.skinnedBase + vertexIndex] = float4(mul(float4(vertex.position, 1.0f), skin).xyz, 1.0f);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void HairMeshClearCS(uint3 dispatchId : SV_DispatchThreadID)
{
    StructuredBuffer<HairMeshColliderGPU> colliders = ResourceDescriptorHeap[HAIR_MESH_COLLIDERS];
    const HairMeshColliderGPU field = colliders[HAIR_MESH_ROW];
    if (dispatchId.x >= HairMeshCellCount(field))
    {
        return;
    }
    if (HAIR_MESH_STEP == 0u)
    {
        RWStructuredBuffer<uint> seeds = ResourceDescriptorHeap[HAIR_MESH_SCRATCH_A];
        seeds[dispatchId.x] = HAIR_MESH_SEED_EMPTY;
        return;
    }
    RWStructuredBuffer<uint> winding = ResourceDescriptorHeap[HAIR_MESH_IDS_IN_B ? HAIR_MESH_SCRATCH_A : HAIR_MESH_SCRATCH_B];
    winding[dispatchId.x] = 0u;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void HairMeshSplatCS(uint3 dispatchId : SV_DispatchThreadID)
{
    StructuredBuffer<HairMeshColliderGPU> colliders = ResourceDescriptorHeap[HAIR_MESH_COLLIDERS];
    const HairMeshColliderGPU field = colliders[HAIR_MESH_ROW];
    const uint triangleIndex = dispatchId.x;
    if (triangleIndex >= field.triangleCount)
    {
        return;
    }
    RWStructuredBuffer<uint> seeds = ResourceDescriptorHeap[HAIR_MESH_SCRATCH_A];
    float3 a, b, c;
    HairMeshCorners(field, triangleIndex, a, b, c);
    const float band = HAIR_MESH_BAND_VOXELS * field.voxel;
    const int3 resolution = int3(field.resolutionX, field.resolutionY, field.resolutionZ);
    // The cells whose centres lie within the band of the triangle's bounds (HairMeshField.cpp's BuildMeshField likewise).
    const int3 first = max(int3(floor((min(min(a, b), c) - band - field.origin) / field.voxel - 0.5f)) + 1, int3(0, 0, 0));
    const int3 last = min(int3(floor((max(max(a, b), c) + band - field.origin) / field.voxel - 0.5f)), resolution - 1);
    for (int z = first.z; z <= last.z; ++z)
    {
        for (int y = first.y; y <= last.y; ++y)
        {
            for (int x = first.x; x <= last.x; ++x)
            {
                const float d = HairMeshTriangleDistance(HairMeshCellCentre(field, uint3(x, y, z)), a, b, c);
                if (d > band)
                {
                    continue;
                }
                InterlockedMin(seeds[HairMeshCell(x, y, z, field.resolutionX, field.resolutionY, field.resolutionZ)], HairMeshPackSeed(d / band, triangleIndex));
            }
        }
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void HairMeshSeedCS(uint3 dispatchId : SV_DispatchThreadID)
{
    StructuredBuffer<HairMeshColliderGPU> colliders = ResourceDescriptorHeap[HAIR_MESH_COLLIDERS];
    const HairMeshColliderGPU field = colliders[HAIR_MESH_ROW];
    if (dispatchId.x >= HairMeshCellCount(field))
    {
        return;
    }
    RWStructuredBuffer<uint> seeds = ResourceDescriptorHeap[HAIR_MESH_SCRATCH_A];
    seeds[dispatchId.x] = HairMeshSeedTriangle(seeds[dispatchId.x]);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void HairMeshJumpCS(uint3 dispatchId : SV_DispatchThreadID)
{
    StructuredBuffer<HairMeshColliderGPU> colliders = ResourceDescriptorHeap[HAIR_MESH_COLLIDERS];
    const HairMeshColliderGPU field = colliders[HAIR_MESH_ROW];
    const uint cell = dispatchId.x;
    if (cell >= HairMeshCellCount(field))
    {
        return;
    }
    const int step = (int)(HAIR_MESH_STEP & 0x7FFFFFFFu);
    RWStructuredBuffer<uint> source = ResourceDescriptorHeap[HAIR_MESH_IDS_IN_B ? HAIR_MESH_SCRATCH_B : HAIR_MESH_SCRATCH_A];
    RWStructuredBuffer<uint> target = ResourceDescriptorHeap[HAIR_MESH_IDS_IN_B ? HAIR_MESH_SCRATCH_A : HAIR_MESH_SCRATCH_B];
    const uint3 xyz = HairMeshCellOf(field, cell);
    const float3 centre = HairMeshCellCentre(field, xyz);
    uint best = source[cell];
    float bestDistance = best != HAIR_INVALID_INDEX ? HairMeshDistanceTo(field, best, centre) : 3.0e38f;
    for (uint k = 0u; k < 27u; ++k)
    {
        if (k == 13u)
        {
            continue;
        }
        const uint neighbour = HairMeshCell((int)xyz.x + ((int)(k % 3u) - 1) * step, (int)xyz.y + ((int)((k / 3u) % 3u) - 1) * step,
            (int)xyz.z + ((int)(k / 9u) - 1) * step, field.resolutionX, field.resolutionY, field.resolutionZ);
        if (neighbour == HAIR_INVALID_INDEX)
        {
            continue;
        }
        const uint candidate = source[neighbour];
        if (candidate == HAIR_INVALID_INDEX || candidate == best)
        {
            continue;
        }
        const float d = HairMeshDistanceTo(field, candidate, centre);
        if (d < bestDistance)
        {
            bestDistance = d;
            best = candidate;
        }
    }
    target[cell] = best;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void HairMeshWindingCS(uint3 dispatchId : SV_DispatchThreadID)
{
    StructuredBuffer<HairMeshColliderGPU> colliders = ResourceDescriptorHeap[HAIR_MESH_COLLIDERS];
    const HairMeshColliderGPU field = colliders[HAIR_MESH_ROW];
    const uint triangleIndex = dispatchId.x;
    if (triangleIndex >= field.triangleCount)
    {
        return;
    }
    RWStructuredBuffer<uint> winding = ResourceDescriptorHeap[HAIR_MESH_IDS_IN_B ? HAIR_MESH_SCRATCH_A : HAIR_MESH_SCRATCH_B];
    float3 a, b, c;
    HairMeshCorners(field, triangleIndex, a, b, c);
    const float3 low = min(min(a, b), c);
    const float3 high = max(max(a, b), c);
    // The columns whose centres lie in the triangle's bounds in xy (HairMeshField.cpp likewise).
    const int2 first = max(int2(ceil((low.xy - field.origin.xy) / field.voxel - 0.5f)), int2(0, 0));
    const int2 last = min(int2(floor((high.xy - field.origin.xy) / field.voxel - 0.5f)), int2(field.resolutionX, field.resolutionY) - 1);
    for (int y = first.y; y <= last.y; ++y)
    {
        for (int x = first.x; x <= last.x; ++x)
        {
            const float3 centre = HairMeshCellCentre(field, uint3(x, y, 0));
            float z;
            const int crossing = HairMeshColumnCrossing(centre.x, centre.y, a, b, c, z);
            if (crossing == 0)
            {
                continue;
            }
            const int k = max((int)floor((z - field.origin.z) / field.voxel - 0.5f) + 1, 0);
            if (k < (int)field.resolutionZ)
            {
                InterlockedAdd(winding[HairMeshCell(x, y, k, field.resolutionX, field.resolutionY, field.resolutionZ)], (uint)crossing);
            }
        }
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void HairMeshWindingSumCS(uint3 dispatchId : SV_DispatchThreadID)
{
    StructuredBuffer<HairMeshColliderGPU> colliders = ResourceDescriptorHeap[HAIR_MESH_COLLIDERS];
    const HairMeshColliderGPU field = colliders[HAIR_MESH_ROW];
    const uint column = dispatchId.x;
    if (column >= field.resolutionX * field.resolutionY)
    {
        return;
    }
    RWStructuredBuffer<uint> winding = ResourceDescriptorHeap[HAIR_MESH_IDS_IN_B ? HAIR_MESH_SCRATCH_A : HAIR_MESH_SCRATCH_B];
    const uint layer = field.resolutionX * field.resolutionY;
    int sum = 0;
    for (uint z = 0u; z < field.resolutionZ; ++z)
    {
        sum += (int)winding[column + z * layer];
        winding[column + z * layer] = (uint)sum;
    }
}

// Step S10c: a field cell's distance, its index clamped into the box.
float HairMeshFieldValue(RWStructuredBuffer<uint2> cells, HairMeshColliderGPU field, int x, int y, int z)
{
    const uint cell = HairMeshCell(clamp(x, 0, (int)field.resolutionX - 1), clamp(y, 0, (int)field.resolutionY - 1), clamp(z, 0, (int)field.resolutionZ - 1),
        field.resolutionX, field.resolutionY, field.resolutionZ);
    return asfloat(cells[field.fieldBase + cell].x);
}

// A closing seed's boundary point (HairMeshCloseSeedPoint), its gradient by central differences.
float3 HairMeshCloseSeedPointOf(RWStructuredBuffer<uint2> cells, HairMeshColliderGPU field, uint seed)
{
    const int3 c = int3(HairMeshCellOf(field, seed));
    const float3 gradient = float3(HairMeshFieldValue(cells, field, c.x + 1, c.y, c.z) - HairMeshFieldValue(cells, field, c.x - 1, c.y, c.z),
        HairMeshFieldValue(cells, field, c.x, c.y + 1, c.z) - HairMeshFieldValue(cells, field, c.x, c.y - 1, c.z),
        HairMeshFieldValue(cells, field, c.x, c.y, c.z + 1) - HairMeshFieldValue(cells, field, c.x, c.y, c.z - 1));
    return HairMeshCloseSeedPoint(HairMeshCellCentre(field, uint3(c)), gradient, asfloat(cells[field.fieldBase + seed].x), field.closeRadius);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void HairMeshCloseSeedCS(uint3 dispatchId : SV_DispatchThreadID)
{
    StructuredBuffer<HairMeshColliderGPU> colliders = ResourceDescriptorHeap[HAIR_MESH_COLLIDERS];
    const HairMeshColliderGPU field = colliders[HAIR_MESH_ROW];
    const uint cell = dispatchId.x;
    if (cell >= HairMeshCellCount(field))
    {
        return;
    }
    RWStructuredBuffer<uint2> cells = ResourceDescriptorHeap[HAIR_MESH_FIELDS_RW];
    RWStructuredBuffer<uint> ids = ResourceDescriptorHeap[HAIR_MESH_SCRATCH_A];
    const int3 c = int3(HairMeshCellOf(field, cell));
    uint seed = HAIR_INVALID_INDEX;
    if (asfloat(cells[field.fieldBase + cell].x) >= field.closeRadius)
    {
        for (uint k = 0u; k < 6u; ++k)
        {
            const int3 o = int3(k == 0u ? -1 : (k == 1u ? 1 : 0), k == 2u ? -1 : (k == 3u ? 1 : 0), k == 4u ? -1 : (k == 5u ? 1 : 0));
            const uint n = HairMeshCell(c.x + o.x, c.y + o.y, c.z + o.z, field.resolutionX, field.resolutionY, field.resolutionZ);
            if (n != HAIR_INVALID_INDEX && asfloat(cells[field.fieldBase + n].x) < field.closeRadius)
            {
                seed = cell;
                break;
            }
        }
    }
    ids[cell] = seed;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void HairMeshCloseJumpCS(uint3 dispatchId : SV_DispatchThreadID)
{
    StructuredBuffer<HairMeshColliderGPU> colliders = ResourceDescriptorHeap[HAIR_MESH_COLLIDERS];
    const HairMeshColliderGPU field = colliders[HAIR_MESH_ROW];
    const uint cell = dispatchId.x;
    if (cell >= HairMeshCellCount(field))
    {
        return;
    }
    const int step = (int)(HAIR_MESH_STEP & 0x7FFFFFFFu);
    RWStructuredBuffer<uint2> cells = ResourceDescriptorHeap[HAIR_MESH_FIELDS_RW];
    RWStructuredBuffer<uint> source = ResourceDescriptorHeap[HAIR_MESH_IDS_IN_B ? HAIR_MESH_SCRATCH_B : HAIR_MESH_SCRATCH_A];
    RWStructuredBuffer<uint> target = ResourceDescriptorHeap[HAIR_MESH_IDS_IN_B ? HAIR_MESH_SCRATCH_A : HAIR_MESH_SCRATCH_B];
    uint best = source[cell];
    // Only cells under the radius take a seed (the seeds keep their own).
    if (asfloat(cells[field.fieldBase + cell].x) >= field.closeRadius)
    {
        target[cell] = best;
        return;
    }
    const uint3 xyz = HairMeshCellOf(field, cell);
    const float3 centre = HairMeshCellCentre(field, xyz);
    float bestReach = best != HAIR_INVALID_INDEX ? HairMeshCloseReach(centre, HairMeshCloseSeedPointOf(cells, field, best)) : 3.0e38f;
    for (uint k = 0u; k < 27u; ++k)
    {
        if (k == 13u)
        {
            continue;
        }
        const uint neighbour = HairMeshCell((int)xyz.x + ((int)(k % 3u) - 1) * step, (int)xyz.y + ((int)((k / 3u) % 3u) - 1) * step,
            (int)xyz.z + ((int)(k / 9u) - 1) * step, field.resolutionX, field.resolutionY, field.resolutionZ);
        if (neighbour == HAIR_INVALID_INDEX)
        {
            continue;
        }
        const uint candidate = source[neighbour];
        if (candidate == HAIR_INVALID_INDEX || candidate == best)
        {
            continue;
        }
        const float reach = HairMeshCloseReach(centre, HairMeshCloseSeedPointOf(cells, field, candidate));
        if (reach < bestReach)
        {
            bestReach = reach;
            best = candidate;
        }
    }
    target[cell] = best;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void HairMeshCloseResolveCS(uint3 dispatchId : SV_DispatchThreadID)
{
    StructuredBuffer<HairMeshColliderGPU> colliders = ResourceDescriptorHeap[HAIR_MESH_COLLIDERS];
    const HairMeshColliderGPU field = colliders[HAIR_MESH_ROW];
    const uint cell = dispatchId.x;
    if (cell >= HairMeshCellCount(field))
    {
        return;
    }
    RWStructuredBuffer<uint2> cells = ResourceDescriptorHeap[HAIR_MESH_FIELDS_RW];
    RWStructuredBuffer<uint> ids = ResourceDescriptorHeap[HAIR_MESH_IDS_IN_B ? HAIR_MESH_SCRATCH_B : HAIR_MESH_SCRATCH_A];
    RWStructuredBuffer<uint> closed = ResourceDescriptorHeap[HAIR_MESH_IDS_IN_B ? HAIR_MESH_SCRATCH_A : HAIR_MESH_SCRATCH_B];
    const float d = asfloat(cells[field.fieldBase + cell].x);
    const uint seed = ids[cell];
    float value = d;
    if (seed != HAIR_INVALID_INDEX && d < field.closeRadius)
    {
        const float reach = HairMeshCloseReach(HairMeshCellCentre(field, HairMeshCellOf(field, cell)), HairMeshCloseSeedPointOf(cells, field, seed));
        value = HairMeshClosedDistance(d, reach, field.closeRadius, field.voxel);
    }
    closed[cell] = asuint(value);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void HairMeshCloseApplyCS(uint3 dispatchId : SV_DispatchThreadID)
{
    StructuredBuffer<HairMeshColliderGPU> colliders = ResourceDescriptorHeap[HAIR_MESH_COLLIDERS];
    const HairMeshColliderGPU field = colliders[HAIR_MESH_ROW];
    const uint cell = dispatchId.x;
    if (cell >= HairMeshCellCount(field))
    {
        return;
    }
    RWStructuredBuffer<uint2> cells = ResourceDescriptorHeap[HAIR_MESH_FIELDS_RW];
    RWStructuredBuffer<uint> closed = ResourceDescriptorHeap[HAIR_MESH_IDS_IN_B ? HAIR_MESH_SCRATCH_A : HAIR_MESH_SCRATCH_B];
    cells[field.fieldBase + cell].x = closed[cell];
}

[shader("compute")]
[numthreads(64, 1, 1)]
void HairMeshFinalizeCS(uint3 dispatchId : SV_DispatchThreadID)
{
    StructuredBuffer<HairMeshColliderGPU> colliders = ResourceDescriptorHeap[HAIR_MESH_COLLIDERS];
    const HairMeshColliderGPU field = colliders[HAIR_MESH_ROW];
    const uint cell = dispatchId.x;
    if (cell >= HairMeshCellCount(field))
    {
        return;
    }
    RWStructuredBuffer<uint> ids = ResourceDescriptorHeap[HAIR_MESH_IDS_IN_B ? HAIR_MESH_SCRATCH_B : HAIR_MESH_SCRATCH_A];
    RWStructuredBuffer<uint> winding = ResourceDescriptorHeap[HAIR_MESH_IDS_IN_B ? HAIR_MESH_SCRATCH_A : HAIR_MESH_SCRATCH_B];
    RWStructuredBuffer<uint2> cells = ResourceDescriptorHeap[HAIR_MESH_FIELDS_RW];
    const bool inside = (int)winding[cell] > 0;
    const uint triangleIndex = ids[cell];
    if (triangleIndex == HAIR_INVALID_INDEX)
    {
        cells[field.fieldBase + cell] = uint2(asuint(inside ? -HAIR_MESH_FAR : HAIR_MESH_FAR), HAIR_INVALID_INDEX);
        return;
    }
    const float d = HairMeshDistanceTo(field, triangleIndex, HairMeshCellCentre(field, HairMeshCellOf(field, cell)));
    cells[field.fieldBase + cell] = uint2(asuint(inside ? -d : d), triangleIndex);
}
