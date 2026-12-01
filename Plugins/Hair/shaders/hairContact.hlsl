// Step S10b (docs/hair.md, "Guide contacts"): sparse frictional contacts between guides, for the instances with
// HAIR_SIM_FLAG_CONTACTS (hair.sim guide_contacts, near tier). Pass Hair::Contacts runs after Hair::Grid and before
// Hair::Simulate in a frame that takes a step, from the rows the frame before left (the guides' state at this frame's start).
// The arithmetic is HairContactShared.h's, which the CPU reference (HairContactCpu.h) runs too. Three dispatches over the
// guide levels' rows (one thread a guide), with a barrier between them, after one over the hash's buckets:
//   HairContactClearCS  - the buckets' heads (Hair.ContactHeads) to empty and the node count to 0;
//   HairContactListCS   - each simulated guide clears its contact load rows (Hair.ContactLoad), empties its slots when its
//                         contact rows are new (HAIR_SIM_FLAG_CONTACT_RESET), and lists each of its segments (from point 1
//                         on) in every hash cell its box touches (grown by its lock radius and the find margin, and by how far
//                         its points go in the frame at their speed): a node of Hair.ContactNodes pushed on the bucket's list;
//   HairContactFindCS   - each segment (its guide's thread) keeps its slots' contacts that are still close (a contact keeps
//                         the side it was found on), then walks the lists of its cells for segments of other guides of the
//                         instance with a higher rank (the lower rank owns a pair; tested in the first cell both boxes share)
//                         that come within their contact distance in the frame, and takes them into free slots (or a slot
//                         holding a farther contact with no force); then counts every contact on each point it touches;
//   HairContactSolveCS  - each owner sets its contacts' forces for the frame (Moreau's velocity step warm started from the
//                         last frame's, mass split by the contacts within each point's bending reach; Coulomb's cone and the
//                         static anchor) and adds the equal and opposite impulses (and the penetrations' moves, which add no
//                         velocity) to both guides' load rows by atomic adds in fixed point.
// The simulate pass moves each point by its move once before its substeps and adds its impulse over the frame as an
// acceleration (hairSimulate.hlsl).

#include "HairShaders/hairCommon.hlsli"

// HairContactPass::Record.
#define HAIR_INSTANCES UintRootConstant0            // StructuredBuffer<HairInstanceGPU>
#define HAIR_GUIDE_POINT_RANGES UintRootConstant1   // StructuredBuffer<HairGuidePointRange>
#define HAIR_GUIDE_POINTS UintRootConstant2         // StructuredBuffer<HairGuidePoint>
#define HAIR_GUIDE_REST_POINTS UintRootConstant3    // StructuredBuffer<float4>: w the fibre length a point stands for
#define HAIR_GUIDE_ROD_REST UintRootConstant4       // StructuredBuffer<HairGuideRodRest>: the rows' stiffness factor
#define HAIR_SIM_FRAME UintRootConstant5            // StructuredBuffer<HairSimFrameGPU>
#define HAIR_SIM_METRICS UintRootConstant6          // RWStructuredBuffer<uint>
#define HAIR_SIM_GROUPS UintRootConstant7           // StructuredBuffer<HairSimGroup>
#define HAIR_SIM_GROUP_FIRST UintRootConstant8      // the dispatch's first row of HAIR_SIM_GROUPS
#define HAIR_CONTACTS UintRootConstant9             // RWStructuredBuffer<float4>: HAIR_CONTACT_SLOTS slots of two a contact row
#define HAIR_CONTACT_LOAD UintRootConstant10        // RWStructuredBuffer<int4>: two a contact row (impulse and touches, move)
#define HAIR_CONTACT_HEADS UintRootConstant11       // RWStructuredBuffer<uint>: a bucket's first node; after the buckets, the node count
#define HAIR_CONTACT_NODES UintRootConstant12       // RWStructuredBuffer<uint4>: instance, rank, segment, next node
#define HAIR_GUIDE_CONTACT_RADII UintRootConstant13 // StructuredBuffer<float>: a guide's lock radius (asset guideBase + rank)
#define HAIR_CONTACT_BUCKET_COUNT UintRootConstant14
#define HAIR_CONTACT_NODE_COUNT UintRootConstant15
#define HAIR_CONTACT_CELL_SIZE UintRootConstant16   // asfloat: the hash cells' size, metres

#include "HairShaders/hairContact.hlsli"

// The most cells a segment is listed in (a box over more is listed in its middle's cell alone, and counted), and the most
// nodes a segment visits in one cell's list (the rest of the list is cut, and counted).
#define HAIR_CONTACT_SEGMENT_CELLS 27u
#define HAIR_CONTACT_CELL_VISITS 64u

struct HairContactSlot
{
    uint partner;      // the partner's rank << 10 | its segment; with distance 0 the slot is empty
    float normalForce; // mean guide point masses times m/s^2
    float s;           // closest points' parameters this frame
    float t;
    float ua;          // the static anchor's parameters
    float ub;
    float3 tangential;
    float distance;    // the contact distance (HairContactDistance); 0: empty
    float3 direction;  // the normal, from the partner to this guide
    float gap;
};

float2 HairContactOctEncode(float3 n)
{
    n /= abs(n.x) + abs(n.y) + abs(n.z);
    float2 e = n.xy;
    if (n.z < 0.0f)
    {
        e = (1.0f - abs(n.yx)) * float2(n.x >= 0.0f ? 1.0f : -1.0f, n.y >= 0.0f ? 1.0f : -1.0f);
    }
    return e;
}

float3 HairContactOctDecode(float2 e)
{
    float3 n = float3(e.x, e.y, 1.0f - abs(e.x) - abs(e.y));
    if (n.z < 0.0f)
    {
        n.xy = (1.0f - abs(n.yx)) * float2(n.x >= 0.0f ? 1.0f : -1.0f, n.y >= 0.0f ? 1.0f : -1.0f);
    }
    return HairSafeNormalize(n, float3(0.0f, 1.0f, 0.0f));
}

uint HairContactPackHalf2(float a, float b)
{
    return f32tof16(a) | (f32tof16(b) << 16u);
}

float2 HairContactUnpackHalf2(uint packed)
{
    return float2(f16tof32(packed & 0xFFFFu), f16tof32(packed >> 16u));
}

HairContactSlot HairContactLoadSlot(RWStructuredBuffer<float4> contacts, uint index)
{
    const float4 a = contacts[2u * index];
    const float4 b = contacts[2u * index + 1u];
    HairContactSlot slot;
    slot.partner = asuint(a.x);
    slot.normalForce = a.y;
    const float2 st = HairContactUnpackHalf2(asuint(a.z));
    const float2 anchors = HairContactUnpackHalf2(asuint(a.w));
    slot.s = st.x;
    slot.t = st.y;
    slot.ua = anchors.x;
    slot.ub = anchors.y;
    const float2 txy = HairContactUnpackHalf2(asuint(b.x));
    const float2 tzd = HairContactUnpackHalf2(asuint(b.y));
    slot.tangential = float3(txy.x, txy.y, tzd.x);
    slot.distance = tzd.y;
    slot.direction = HairContactOctDecode(HairContactUnpackHalf2(asuint(b.z)));
    slot.gap = b.w;
    return slot;
}

void HairContactStoreSlot(RWStructuredBuffer<float4> contacts, uint index, HairContactSlot slot)
{
    const float2 e = HairContactOctEncode(slot.direction);
    contacts[2u * index] = float4(asfloat(slot.partner), slot.normalForce, asfloat(HairContactPackHalf2(slot.s, slot.t)), asfloat(HairContactPackHalf2(slot.ua, slot.ub)));
    contacts[2u * index + 1u] = float4(asfloat(HairContactPackHalf2(slot.tangential.x, slot.tangential.y)), asfloat(HairContactPackHalf2(slot.tangential.z, slot.distance)),
        asfloat(HairContactPackHalf2(e.x, e.y)), slot.gap);
}

void HairContactClearSlot(RWStructuredBuffer<float4> contacts, uint index)
{
    contacts[2u * index] = float4(0.0f, 0.0f, 0.0f, 0.0f);
    contacts[2u * index + 1u] = float4(0.0f, 0.0f, 0.0f, 0.0f);
}

uint HairContactBucket(int3 cell, uint instanceIndex, uint buckets)
{
    const uint h = ((uint)cell.x * 73856093u) ^ ((uint)cell.y * 19349663u) ^ ((uint)cell.z * 83492791u) ^ (instanceIndex * 2654435761u);
    return HairVolumeHash(h) % buckets;
}

// A guide of the frame as the contact passes see it: its instance, rows and whether its state is live.
struct HairContactGuide
{
    HairInstanceGPU instance;
    uint instanceIndex;
    uint rank;
    uint base;     // its first Hair.GuidePoints row
    uint restBase; // its first Hair.GuideRestPoints / Hair.GuideRodRest row
    uint row;      // its first contact row
    uint count;    // points
    bool live;     // simulated this frame, its rows written the frame before
};

HairContactGuide HairContactGuideOf(StructuredBuffer<HairInstanceGPU> instances, StructuredBuffer<HairGuidePointRange> ranges,
    StructuredBuffer<HairGuidePoint> guidePoints, uint instanceIndex, uint rank, uint frameNumber)
{
    HairContactGuide g;
    g.instance = instances[instanceIndex];
    g.instanceIndex = instanceIndex;
    g.rank = rank;
    g.live = false;
    g.base = 0u;
    g.restBase = 0u;
    g.row = 0u;
    g.count = 0u;
    if ((g.instance.simFlags & HAIR_SIM_FLAG_CONTACTS) == 0u || g.instance.contactBase == HAIR_INVALID_INDEX || rank >= g.instance.guideCount)
    {
        return g;
    }
    const HairGuidePointRange range = ranges[g.instance.guideBase + rank];
    g.base = g.instance.guidePointBase + range.offset;
    g.restBase = g.instance.guideRestBase + range.offset;
    g.row = g.instance.contactBase + range.offset;
    g.count = range.count;
    g.live = range.count >= 3u && (g.instance.simFlags & HAIR_SIM_FLAG_RESET) == 0u &&
        guidePoints[g.base + 1u].guideState == HAIR_GUIDE_STAMP(instanceIndex, frameNumber - 1u) &&
        (guidePoints[g.base].guideState & HAIR_GUIDE_STATE_SIMULATED) != 0u;
    return g;
}

float3 HairContactVelocity(HairGuidePoint p)
{
    return p.solverSeconds > 0.0f ? (p.position - p.solverPrevious) / p.solverSeconds : float3(0.0f, 0.0f, 0.0f);
}

// A segment's box in cells: grown by its lock radius and the find margin, and by its points' travel in the frame.
void HairContactCells(StructuredBuffer<HairGuidePoint> guidePoints, HairContactGuide g, uint k, float radius, float seconds, float cell, out int3 low, out int3 high)
{
    const HairGuidePoint p0 = guidePoints[g.base + k];
    const HairGuidePoint p1 = guidePoints[g.base + k + 1u];
    const float grow = radius * (1.0f + HAIR_CONTACT_FIND_SHARE) + max(length(HairContactVelocity(p0)), length(HairContactVelocity(p1))) * seconds;
    low = (int3)floor((min(p0.position, p1.position) - grow) / cell);
    high = (int3)floor((max(p0.position, p1.position) + grow) / cell);
}

bool HairContactTooManyCells(int3 low, int3 high)
{
    const int3 span = high - low + 1;
    return (uint)(span.x * span.y * span.z) > HAIR_CONTACT_SEGMENT_CELLS;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void HairContactClearCS(uint3 dispatchId : SV_DispatchThreadID)
{
    RWStructuredBuffer<uint> heads = ResourceDescriptorHeap[HAIR_CONTACT_HEADS];
    if (dispatchId.x < HAIR_CONTACT_BUCKET_COUNT)
    {
        heads[dispatchId.x] = HAIR_INVALID_INDEX;
    }
    else if (dispatchId.x == HAIR_CONTACT_BUCKET_COUNT)
    {
        heads[dispatchId.x] = 0u; // the node count
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void HairContactListCS(uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    StructuredBuffer<HairInstanceGPU> instances = ResourceDescriptorHeap[HAIR_INSTANCES];
    StructuredBuffer<HairSimGroup> simGroups = ResourceDescriptorHeap[HAIR_SIM_GROUPS];
    StructuredBuffer<HairGuidePointRange> ranges = ResourceDescriptorHeap[HAIR_GUIDE_POINT_RANGES];
    StructuredBuffer<HairGuidePoint> guidePoints = ResourceDescriptorHeap[HAIR_GUIDE_POINTS];
    StructuredBuffer<HairSimFrameGPU> simFrame = ResourceDescriptorHeap[HAIR_SIM_FRAME];
    const HairSimGroup group = simGroups[HAIR_SIM_GROUP_FIRST + groupId.x];
    if (groupIndex >= group.count)
    {
        return;
    }
    const HairSimFrameGPU sim = simFrame[0];
    const HairContactGuide g = HairContactGuideOf(instances, ranges, guidePoints, group.instanceIndex, group.firstRank + groupIndex, sim.frameNumber);
    if (g.count == 0u)
    {
        return;
    }
    RWStructuredBuffer<int4> load = ResourceDescriptorHeap[HAIR_CONTACT_LOAD];
    RWStructuredBuffer<float4> contacts = ResourceDescriptorHeap[HAIR_CONTACTS];
    for (uint j = 0u; j < g.count; ++j)
    {
        load[2u * (g.row + j)] = int4(0, 0, 0, 0);
        load[2u * (g.row + j) + 1u] = int4(0, 0, 0, 0);
        for (uint slot = 0u; slot < HAIR_CONTACT_SLOTS && ((g.instance.simFlags & HAIR_SIM_FLAG_CONTACT_RESET) != 0u || !g.live); ++slot)
        {
            HairContactClearSlot(contacts, (g.row + j) * HAIR_CONTACT_SLOTS + slot);
        }
    }
    if (!g.live)
    {
        return;
    }
    RWStructuredBuffer<uint> heads = ResourceDescriptorHeap[HAIR_CONTACT_HEADS];
    RWStructuredBuffer<uint4> nodes = ResourceDescriptorHeap[HAIR_CONTACT_NODES];
    RWStructuredBuffer<uint> metrics = ResourceDescriptorHeap[HAIR_SIM_METRICS];
    StructuredBuffer<float> radii = ResourceDescriptorHeap[HAIR_GUIDE_CONTACT_RADII];
    StructuredBuffer<float4> guideRest = ResourceDescriptorHeap[HAIR_GUIDE_REST_POINTS];
    const uint metricBase = g.instanceIndex * HAIR_SIM_METRIC_COUNT;
    const float seconds = sim.stepSeconds * (float)sim.stepCount;
    const float cell = asfloat(HAIR_CONTACT_CELL_SIZE);
    const float radius = radii[g.instance.guideBase + g.rank] * g.instance.contactRadiusScale;
    uint dropped = 0u;
    float weight = 0.0f;
    for (uint k = 1u; k + 1u < g.count; ++k)
    {
        weight += guideRest[g.restBase + k + 1u].w * g.instance.contactMassScale;
        int3 low, high;
        HairContactCells(guidePoints, g, k, radius, seconds, cell, low, high);
        if (HairContactTooManyCells(low, high))
        {
            const int3 middle = (int3)floor(0.5f * (guidePoints[g.base + k].position + guidePoints[g.base + k + 1u].position) / cell);
            low = middle;
            high = middle;
            ++dropped;
        }
        for (int z = low.z; z <= high.z; ++z)
        for (int y = low.y; y <= high.y; ++y)
        for (int x = low.x; x <= high.x; ++x)
        {
            uint node;
            InterlockedAdd(heads[HAIR_CONTACT_BUCKET_COUNT], 1u, node);
            if (node >= HAIR_CONTACT_NODE_COUNT)
            {
                ++dropped;
                continue;
            }
            uint next;
            InterlockedExchange(heads[HairContactBucket(int3(x, y, z), g.instanceIndex, HAIR_CONTACT_BUCKET_COUNT)], node, next);
            nodes[node] = uint4(g.instanceIndex, g.rank, k, next);
        }
    }
    if (dropped != 0u)
    {
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_CONTACT_LISTINGS_DROPPED], dropped);
    }
    InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_CONTACT_WEIGHT], (uint)(weight / HAIR_SIM_METRIC_CONTACT_WEIGHT_UNIT + 0.5f));
}

// Where a contact's segments are now: the closest parameters, the gap and the normal. A kept contact keeps its side while it
// is less than its contact distance through (further, the segments have passed through each other: the contact is let go,
// gap HAIR_CONTACT_THROUGH).
#define HAIR_CONTACT_THROUGH 1.0e30f
void HairContactMeasure(inout HairContactSlot c, float3 a0, float3 a1, float3 b0, float3 b1, float3 groomed, bool kept)
{
    float s, t;
    HairContactClosest(a0, a1, b0, b1, s, t);
    c.s = s;
    c.t = t;
    const float3 d = lerp(a0, a1, s) - lerp(b0, b1, t);
    const float along = dot(d, c.direction);
    if (kept && along < 0.0f)
    {
        c.gap = along < -c.distance ? HAIR_CONTACT_THROUGH : along - c.distance;
        return;
    }
    c.direction = HairSafeNormalize(d, kept ? c.direction : HairSafeNormalize(groomed, float3(0.0f, 1.0f, 0.0f)));
    c.gap = length(d) - c.distance;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void HairContactFindCS(uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    StructuredBuffer<HairInstanceGPU> instances = ResourceDescriptorHeap[HAIR_INSTANCES];
    StructuredBuffer<HairSimGroup> simGroups = ResourceDescriptorHeap[HAIR_SIM_GROUPS];
    StructuredBuffer<HairGuidePointRange> ranges = ResourceDescriptorHeap[HAIR_GUIDE_POINT_RANGES];
    StructuredBuffer<HairGuidePoint> guidePoints = ResourceDescriptorHeap[HAIR_GUIDE_POINTS];
    StructuredBuffer<HairSimFrameGPU> simFrame = ResourceDescriptorHeap[HAIR_SIM_FRAME];
    const HairSimGroup group = simGroups[HAIR_SIM_GROUP_FIRST + groupId.x];
    if (groupIndex >= group.count)
    {
        return;
    }
    const HairSimFrameGPU sim = simFrame[0];
    const HairContactGuide g = HairContactGuideOf(instances, ranges, guidePoints, group.instanceIndex, group.firstRank + groupIndex, sim.frameNumber);
    if (!g.live)
    {
        return;
    }
    RWStructuredBuffer<float4> contacts = ResourceDescriptorHeap[HAIR_CONTACTS];
    RWStructuredBuffer<int4> load = ResourceDescriptorHeap[HAIR_CONTACT_LOAD];
    RWStructuredBuffer<uint> heads = ResourceDescriptorHeap[HAIR_CONTACT_HEADS];
    RWStructuredBuffer<uint4> nodes = ResourceDescriptorHeap[HAIR_CONTACT_NODES];
    RWStructuredBuffer<uint> metrics = ResourceDescriptorHeap[HAIR_SIM_METRICS];
    StructuredBuffer<float> radii = ResourceDescriptorHeap[HAIR_GUIDE_CONTACT_RADII];
    const uint metricBase = g.instanceIndex * HAIR_SIM_METRIC_COUNT;
    const float seconds = sim.stepSeconds * (float)sim.stepCount;
    const float cell = asfloat(HAIR_CONTACT_CELL_SIZE);
    const float radius = radii[g.instance.guideBase + g.rank] * g.instance.contactRadiusScale;
    uint released = 0u, created = 0u, cut = 0u, full = 0u, tested = 0u;
    for (uint k = 1u; k + 1u < g.count; ++k)
    {
        const HairGuidePoint a0 = guidePoints[g.base + k];
        const HairGuidePoint a1 = guidePoints[g.base + k + 1u];
        HairContactSlot slots[HAIR_CONTACT_SLOTS];
        const uint first = (g.row + k) * HAIR_CONTACT_SLOTS;
        // 1. The contacts this segment owns: kept while both guides are live and the gap has not opened with no force.
        for (uint i = 0u; i < HAIR_CONTACT_SLOTS; ++i)
        {
            slots[i] = HairContactLoadSlot(contacts, first + i);
            if (!(slots[i].distance > 0.0f))
            {
                slots[i].distance = 0.0f;
                continue;
            }
            const HairContactGuide b = HairContactGuideOf(instances, ranges, guidePoints, g.instanceIndex, slots[i].partner >> 10u, sim.frameNumber);
            const uint q = slots[i].partner & 0x3FFu;
            bool keep = b.live && q + 1u < b.count;
            if (keep)
            {
                const HairGuidePoint b0 = guidePoints[b.base + q];
                const HairGuidePoint b1 = guidePoints[b.base + q + 1u];
                HairContactMeasure(slots[i], a0.position, a1.position, b0.position, b1.position, float3(0.0f, 1.0f, 0.0f), true);
                keep = slots[i].gap < HAIR_CONTACT_THROUGH && (slots[i].normalForce > 0.0f || slots[i].gap <= HAIR_CONTACT_RELEASE_SHARE * slots[i].distance);
            }
            if (!keep)
            {
                slots[i].distance = 0.0f;
                ++released;
            }
        }
        // 2. New pairs through the cells of this segment's box (a segment whose box is over HAIR_CONTACT_SEGMENT_CELLS cells looks for none).
        uint fresh = 0u; // the slots this frame's candidates took
        int3 low, high;
        HairContactCells(guidePoints, g, k, radius, seconds, cell, low, high);
        if (!HairContactTooManyCells(low, high))
        {
            for (int z = low.z; z <= high.z; ++z)
            for (int y = low.y; y <= high.y; ++y)
            for (int x = low.x; x <= high.x; ++x)
            {
                uint node = heads[HairContactBucket(int3(x, y, z), g.instanceIndex, HAIR_CONTACT_BUCKET_COUNT)];
                uint visits = 0u;
                for (; node != HAIR_INVALID_INDEX && visits < HAIR_CONTACT_CELL_VISITS; ++visits)
                {
                    const uint4 n = nodes[node];
                    node = n.w;
                    if (n.x != g.instanceIndex || n.y <= g.rank)
                    {
                        continue;
                    }
                    const HairContactGuide b = HairContactGuideOf(instances, ranges, guidePoints, g.instanceIndex, n.y, sim.frameNumber);
                    const uint q = n.z;
                    // Tested once: in the first cell both boxes share (a hash collision with another cell is skipped).
                    const float radiusB = radii[b.instance.guideBase + b.rank] * b.instance.contactRadiusScale;
                    int3 lowB, highB;
                    HairContactCells(guidePoints, b, q, radiusB, seconds, cell, lowB, highB);
                    if (any(max(low, lowB) != int3(x, y, z)) || HairContactTooManyCells(lowB, highB))
                    {
                        continue;
                    }
                    const uint partner = (b.rank << 10u) | q;
                    bool held = false;
                    for (uint i = 0u; i < HAIR_CONTACT_SLOTS; ++i)
                    {
                        held = held || (slots[i].distance > 0.0f && slots[i].partner == partner);
                    }
                    if (held)
                    {
                        continue;
                    }
                    ++tested;
                    const HairGuidePoint b0 = guidePoints[b.base + q];
                    const HairGuidePoint b1 = guidePoints[b.base + q + 1u];
                    HairContactSlot c;
                    float s, t;
                    HairContactClosest(a0.position, a1.position, b0.position, b1.position, s, t);
                    const float3 groomed = lerp(a0.rigid, a1.rigid, s) - lerp(b0.rigid, b1.rigid, t);
                    c.partner = partner;
                    c.distance = HairContactDistance(radius + radiusB, length(groomed));
                    if (!(c.distance > 0.0f))
                    {
                        continue;
                    }
                    c.direction = float3(0.0f, 1.0f, 0.0f);
                    HairContactMeasure(c, a0.position, a1.position, b0.position, b1.position, groomed, false);
                    const float3 closing = lerp(HairContactVelocity(a0), HairContactVelocity(a1), c.s) - lerp(HairContactVelocity(b0), HairContactVelocity(b1), c.t);
                    if (!(c.gap + min(dot(closing, c.direction), 0.0f) * seconds < HAIR_CONTACT_FIND_SHARE * c.distance))
                    {
                        continue;
                    }
                    c.normalForce = 0.0f;
                    c.tangential = float3(0.0f, 0.0f, 0.0f);
                    c.ua = c.s;
                    c.ub = c.t;
                    // A free slot, or one taken by a farther candidate this frame: the nearest candidates win, and a contact
                    // already held is never pushed out (pushing out held contacts with no force made them come and go every
                    // frame: tens of thousands made and let go a frame on combed, and the groom blew up).
                    uint into = HAIR_CONTACT_SLOTS;
                    float farthest = c.gap;
                    for (uint i = 0u; i < HAIR_CONTACT_SLOTS; ++i)
                    {
                        if (!(slots[i].distance > 0.0f))
                        {
                            into = i;
                            break;
                        }
                        if (((fresh >> i) & 1u) != 0u && slots[i].gap > farthest)
                        {
                            farthest = slots[i].gap;
                            into = i;
                        }
                    }
                    if (into == HAIR_CONTACT_SLOTS)
                    {
                        ++full;
                        continue;
                    }
                    if (!(slots[into].distance > 0.0f))
                    {
                        ++created;
                    }
                    slots[into] = c;
                    fresh |= 1u << into;
                }
                cut += node != HAIR_INVALID_INDEX ? 1u : 0u;
            }
        }
        // 3. Kept, and counted on every point they touch (both guides' free points).
        for (uint i = 0u; i < HAIR_CONTACT_SLOTS; ++i)
        {
            if (!(slots[i].distance > 0.0f))
            {
                HairContactClearSlot(contacts, first + i);
                continue;
            }
            HairContactStoreSlot(contacts, first + i, slots[i]);
            const HairContactGuide b = HairContactGuideOf(instances, ranges, guidePoints, g.instanceIndex, slots[i].partner >> 10u, sim.frameNumber);
            const uint q = slots[i].partner & 0x3FFu;
            if (k >= 2u) InterlockedAdd(load[2u * (g.row + k)].w, 1);
            InterlockedAdd(load[2u * (g.row + k + 1u)].w, 1);
            if (q >= 2u) InterlockedAdd(load[2u * (b.row + q)].w, 1);
            InterlockedAdd(load[2u * (b.row + q + 1u)].w, 1);
        }
    }
    InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_CONTACTS_RELEASED], released);
    InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_CONTACTS_CREATED], created);
    InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_CONTACT_VISITS_CUT], cut);
    InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_CONTACT_SLOTS_FULL], full);
    InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_CONTACT_CANDIDATES], tested);
}

// A point's inverse mass for a contact (HairContactCpu.h's): 0 for the kinematic points; otherwise the contacts on the points
// within its bending reach share the mass the reach moves.
float HairContactPointInverseMass(RWStructuredBuffer<int4> load, StructuredBuffer<float4> guideRest, StructuredBuffer<HairGuideRodRest> rodRests,
    StructuredBuffer<HairGuidePoint> guidePoints, HairContactGuide g, uint j, float seconds)
{
    if (j < 2u)
    {
        return 0.0f;
    }
    const float segment = length(guidePoints[g.base + j].position - guidePoints[g.base + j - 1u].position);
    const float stiffness = rodRests[g.restBase + j].stiffness > 0.0f ? rodRests[g.restBase + j].stiffness : 1.0f;
    const float perMass = HAIR_ROD_REFERENCE_LENGTH * HAIR_ROD_REFERENCE_LENGTH * HAIR_ROD_REFERENCE_LENGTH * HAIR_ROD_REFERENCE_LENGTH * stiffness /
        max(g.instance.rodBendCompliance, 1.0e-20f);
    const float reach = min(HairContactReach(perMass, segment, seconds), (float)(g.count - 2u));
    const uint half = (uint)(0.5f * reach);
    int sharing = 0;
    const uint from = j > half + 2u ? j - half : 2u;
    const uint to = min(g.count - 1u, j + half);
    for (uint k = from; k <= to; ++k)
    {
        sharing += load[2u * (g.row + k)].w;
    }
    const float mass = max(guideRest[g.restBase + j].w * g.instance.contactMassScale, 1.0e-6f);
    return (float)max(sharing, 1) / (mass * reach);
}

void HairContactAdd(RWStructuredBuffer<int4> load, uint row, float3 momentum, float3 move)
{
    InterlockedAdd(load[2u * row].x, HairContactQuantize(momentum.x));
    InterlockedAdd(load[2u * row].y, HairContactQuantize(momentum.y));
    InterlockedAdd(load[2u * row].z, HairContactQuantize(momentum.z));
    if (any(move != 0.0f))
    {
        InterlockedAdd(load[2u * row + 1u].x, (int)round(move.x / HAIR_CONTACT_MOVE_UNIT));
        InterlockedAdd(load[2u * row + 1u].y, (int)round(move.y / HAIR_CONTACT_MOVE_UNIT));
        InterlockedAdd(load[2u * row + 1u].z, (int)round(move.z / HAIR_CONTACT_MOVE_UNIT));
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void HairContactSolveCS(uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    StructuredBuffer<HairInstanceGPU> instances = ResourceDescriptorHeap[HAIR_INSTANCES];
    StructuredBuffer<HairSimGroup> simGroups = ResourceDescriptorHeap[HAIR_SIM_GROUPS];
    StructuredBuffer<HairGuidePointRange> ranges = ResourceDescriptorHeap[HAIR_GUIDE_POINT_RANGES];
    StructuredBuffer<HairGuidePoint> guidePoints = ResourceDescriptorHeap[HAIR_GUIDE_POINTS];
    StructuredBuffer<HairSimFrameGPU> simFrame = ResourceDescriptorHeap[HAIR_SIM_FRAME];
    const HairSimGroup group = simGroups[HAIR_SIM_GROUP_FIRST + groupId.x];
    if (groupIndex >= group.count)
    {
        return;
    }
    const HairSimFrameGPU sim = simFrame[0];
    const HairContactGuide g = HairContactGuideOf(instances, ranges, guidePoints, group.instanceIndex, group.firstRank + groupIndex, sim.frameNumber);
    if (!g.live)
    {
        return;
    }
    RWStructuredBuffer<float4> contacts = ResourceDescriptorHeap[HAIR_CONTACTS];
    RWStructuredBuffer<int4> load = ResourceDescriptorHeap[HAIR_CONTACT_LOAD];
    RWStructuredBuffer<uint> metrics = ResourceDescriptorHeap[HAIR_SIM_METRICS];
    StructuredBuffer<float4> guideRest = ResourceDescriptorHeap[HAIR_GUIDE_REST_POINTS];
    StructuredBuffer<HairGuideRodRest> rodRests = ResourceDescriptorHeap[HAIR_GUIDE_ROD_REST];
    const uint metricBase = g.instanceIndex * HAIR_SIM_METRIC_COUNT;
    const float seconds = max(sim.stepSeconds * (float)sim.stepCount, 1.0e-6f);
    const float3 up = HairSafeNormalize(-sim.gravity, float3(0.0f, 1.0f, 0.0f));
    const float gravity = max(length(sim.gravity), 1.0e-6f);
    uint held = 0u, loaded = 0u, sliding = 0u;
    float lift = 0.0f;
    for (uint k = 1u; k + 1u < g.count; ++k)
    {
        const HairGuidePoint a0 = guidePoints[g.base + k];
        const HairGuidePoint a1 = guidePoints[g.base + k + 1u];
        const uint first = (g.row + k) * HAIR_CONTACT_SLOTS;
        for (uint i = 0u; i < HAIR_CONTACT_SLOTS; ++i)
        {
            HairContactSlot c = HairContactLoadSlot(contacts, first + i);
            if (!(c.distance > 0.0f))
            {
                continue;
            }
            ++held;
            const HairContactGuide b = HairContactGuideOf(instances, ranges, guidePoints, g.instanceIndex, c.partner >> 10u, sim.frameNumber);
            const uint q = c.partner & 0x3FFu;
            const HairGuidePoint b0 = guidePoints[b.base + q];
            const HairGuidePoint b1 = guidePoints[b.base + q + 1u];
            const float wA0 = HairContactPointInverseMass(load, guideRest, rodRests, guidePoints, g, k, seconds);
            const float wA1 = HairContactPointInverseMass(load, guideRest, rodRests, guidePoints, g, k + 1u, seconds);
            const float wB0 = HairContactPointInverseMass(load, guideRest, rodRests, guidePoints, b, q, seconds);
            const float wB1 = HairContactPointInverseMass(load, guideRest, rodRests, guidePoints, b, q + 1u, seconds);
            const float w = HairContactInverseMass(c.s, wA0, wA1) + HairContactInverseMass(c.t, wB0, wB1);
            const float3 n = c.direction;
            const float3 relative = lerp(HairContactVelocity(a0), HairContactVelocity(a1), c.s) - lerp(HairContactVelocity(b0), HairContactVelocity(b1), c.t);
            const bool slow = !(length(relative) > HAIR_CONTACT_SPEED_LIMIT);
            c.normalForce = w > 0.0f && slow ? HairContactNormalForce(c.normalForce, dot(relative, n), c.gap, w, seconds, 0.0f) : 0.0f;
            bool slides = false;
            if (c.normalForce > 0.0f)
            {
                const float3 slip = lerp(a0.position, a1.position, c.ua) - lerp(b0.position, b1.position, c.ub);
                const float3 friction = c.tangential - n * dot(c.tangential, n);
                c.tangential = HairContactFrictionForce(friction, relative - n * dot(relative, n), slip - n * dot(slip, n), w, seconds, c.normalForce,
                    g.instance.staticFriction, g.instance.kineticFriction, HAIR_CONTACT_BIAS, slides);
            }
            else
            {
                c.tangential = float3(0.0f, 0.0f, 0.0f);
            }
            if (c.normalForce <= 0.0f || slides)
            {
                c.ua = c.s;
                c.ub = c.t;
            }
            HairContactStoreSlot(contacts, first + i, c);
            loaded += c.normalForce > 0.0f ? 1u : 0u;
            sliding += slides ? 1u : 0u;
            const float3 impulse = (n * c.normalForce + c.tangential) * seconds;
            lift += abs(dot(n * c.normalForce + c.tangential, up)) / gravity;
            // A penetration's push back as moves that add no velocity, shared by inverse mass.
            const float3 push = w > 0.0f && c.gap < 0.0f && slow ? n * (-HAIR_CONTACT_BIAS * c.gap / w) : float3(0.0f, 0.0f, 0.0f);
            HairContactAdd(load, g.row + k, impulse * (1.0f - c.s), push * ((1.0f - c.s) * wA0));
            HairContactAdd(load, g.row + k + 1u, impulse * c.s, push * (c.s * wA1));
            HairContactAdd(load, b.row + q, -impulse * (1.0f - c.t), -push * ((1.0f - c.t) * wB0));
            HairContactAdd(load, b.row + q + 1u, -impulse * c.t, -push * (c.t * wB1));
        }
    }
    InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_CONTACTS], held);
    InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_CONTACTS_LOADED], loaded);
    InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_CONTACTS_SLIDING], sliding);
    InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_CONTACT_LIFT], (uint)(lift / HAIR_SIM_METRIC_CONTACT_WEIGHT_UNIT + 0.5f));
}
