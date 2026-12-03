// Strand LOD selection and evaluation for the main view.
//
// HairSelectCS: one dispatch per groom instance, one thread per cluster. It frustum-tests the cluster, picks its detail
// level l, its drawn strand count and its drawn vertex level, appends it to the visible-cluster list and takes its range
// of the strand pool.
//
// HairEvaluateCS: one thread group per visible cluster, one thread per drawn strand. It writes the strand's drawn
// vertices into the pool in world space, for this frame and the previous one. A root's frame is worked out here
// (hairRootFrame.hlsli). Without simulation a strand follows its root rigidly. With it (HAIR_SIM_FLAG_ENABLED) a guide's vertices are its guide state, simulated or evaluated from its
// parents (hairGuideLevels.hlsl), and every other strand is skinned to its three guides; with hair.sim pgi (step S8b) a
// strand of a near cluster is instead rebuilt from its root by physically guided interpolation (HairInterpShared.h).

#include "HairShaders/hairCommon.hlsli"

// HairSelectPass::Record and HairEvaluatePass::Record. The camera and the entities' rows are bound by name.
#define HAIR_INSTANCES UintRootConstant0        // StructuredBuffer<HairInstanceGPU>
#define HAIR_CLUSTERS UintRootConstant1         // StructuredBuffer<HairClusterHeader>
#define HAIR_AGGREGATES UintRootConstant2       // StructuredBuffer<HairClusterAggregate>, select only
#define HAIR_ROOT_BINDINGS UintRootConstant3    // StructuredBuffer<HairRootBinding>
// Evaluate only. Not 0: the shadow view's evaluation (hairShadow.hlsl). The visible-cluster list and the pool bound are
// then the shadow list and the shadow pool, counted by the shadow counters.
#define HAIR_EVALUATE_SHADOW UintRootConstant4
// Select only (step S17a). Not 0: the counting dispatches, which run first and only add up the pool rows the frame's clusters ask
// for (HAIR_COUNTER_POOL_DEMAND, HAIR_COUNTER_POOL_SLACK); the selecting dispatches then scale every cluster's detail to fit.
#define HAIR_SELECT_COUNT UintRootConstant4
#define HAIR_FRAME_STATE UintRootConstant5      // StructuredBuffer<HairFrameGPU>
#define HAIR_COUNTERS UintRootConstant6         // RWStructuredBuffer<uint>
#define HAIR_VISIBLE_CLUSTERS UintRootConstant7 // RWStructuredBuffer<HairVisibleCluster> in select, read in evaluate
#define HAIR_INSTANCE_INDEX UintRootConstant8   // select only
#define HAIR_CLUSTER_SEEN UintRootConstant16    // RWStructuredBuffer<uint>, select only: the cluster state
#define HAIR_STRANDS UintRootConstant9          // StructuredBuffer<HairStrandRecord>: evaluate, and select for the guide view
#define HAIR_POINTS UintRootConstant10          // StructuredBuffer<HairPackedPoint>, evaluate only
#define HAIR_POOL_VERTICES UintRootConstant11   // RWStructuredBuffer<HairPoolVertex>, evaluate only
#define HAIR_POOL_SEGMENT_IDS UintRootConstant12 // RWStructuredBuffer<uint>, evaluate only
#define HAIR_GUIDE_POINTS UintRootConstant13       // StructuredBuffer<HairGuidePoint>, evaluate only
#define HAIR_GUIDE_POINT_RANGES UintRootConstant14 // StructuredBuffer<HairGuidePointRange>, evaluate only
#define HAIR_SIM_METRICS UintRootConstant15        // RWStructuredBuffer<uint>, evaluate only
#define HAIR_COLLIDERS UintRootConstant17          // StructuredBuffer<HairColliderStateGPU>, evaluate only: the scene's colliders (step S11d)
#define HAIR_GUIDE_FRAMES UintRootConstant18       // StructuredBuffer<float4>, evaluate only: the rod solver's material frames
#define HAIR_GUIDE_CONSTRAINTS UintRootConstant19  // StructuredBuffer<HairGuideConstraint>, evaluate only: the guides' tie parameters (step S7)
#define HAIR_MESH_COLLIDERS UintRootConstant20     // StructuredBuffer<HairMeshColliderGPU>, evaluate only: the clearance metric's mesh collider (step S8a)
#define HAIR_MESH_FIELDS UintRootConstant21        // StructuredBuffer<uint2>, evaluate only: its field
#define HAIR_COLLIDER_LISTS UintRootConstant22     // StructuredBuffer<uint>, evaluate only: the instances' collider lists (step S11d)

#include "HairShaders/hairGuideSkin.hlsli"
#include "HairShaders/hairRootFrame.hlsli"
#include "HairShaders/hairMeshField.hlsli"
#include "HairShaders/hairColliders.hlsli"

[shader("compute")]
[numthreads(64, 1, 1)]
void HairSelectCS(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    StructuredBuffer<HairInstanceGPU> instances = ResourceDescriptorHeap[HAIR_INSTANCES];
    const HairInstanceGPU instance = instances[HAIR_INSTANCE_INDEX];
    if (dispatchThreadId.x >= instance.clusterCount)
    {
        return;
    }

    StructuredBuffer<HairClusterHeader> clusters = ResourceDescriptorHeap[HAIR_CLUSTERS];
    StructuredBuffer<HairClusterAggregate> aggregates = ResourceDescriptorHeap[HAIR_AGGREGATES];
    StructuredBuffer<HairRootBinding> rootBindings = ResourceDescriptorHeap[HAIR_ROOT_BINDINGS];
    StructuredBuffer<HairFrameGPU> frameState = ResourceDescriptorHeap[HAIR_FRAME_STATE];
    StructuredBuffer<PerObjectBuffer> perObject = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerObjectBuffer)];
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    RWStructuredBuffer<uint> counters = ResourceDescriptorHeap[HAIR_COUNTERS];
    RWStructuredBuffer<HairVisibleCluster> visibleClusters = ResourceDescriptorHeap[HAIR_VISIBLE_CLUSTERS];

    const uint clusterIndex = dispatchThreadId.x;
    const HairClusterHeader cluster = clusters[instance.clusterBase + clusterIndex];
    const HairFrameGPU frame = frameState[0];
    const Camera camera = HairLoadMainCamera();
    const bool counting = HAIR_SELECT_COUNT != 0u;
    if (!counting)
    {
        InterlockedAdd(counters[HAIR_COUNTER_CLUSTERS_TESTED], 1u);
    }
    if (cluster.strandCount == 0u)
    {
        return;
    }

    // The cluster's bounds follow its first strand's root, as its strands follow theirs. That is exact while every root
    // of the instance moves with one matrix; with a skin binding per root it is what the margin below allows for.
    const PerObjectBuffer object = perObject[instance.perObjectIndex];
    const float scale = HairModelScale(object.model);
    const HairRootBinding firstRoot = rootBindings[instance.strandBase + cluster.strandOffset];
    float4x4 skin;
    float4x4 previousSkin;
    HairLoadRootSkin(instance, firstRoot, skin, previousSkin);
    const HairRootFollow follow = HairMakeRootFollow(firstRoot, HairMakeRootFrame(firstRoot, skin, object.model, 0u), scale);
    const float3 center = HairFollowRoot(follow, cluster.boundsCenter);
    const float radius = cluster.boundsRadius * scale;

    // The frustum planes are in view space, as CLod's culling tests them.
    const float3 viewCenter = mul(float4(center, 1.0f), camera.view).xyz;
    const float cullRadius = radius * (1.0f + HAIR_CULL_RADIUS_MARGIN) + HAIR_CULL_WIDTH_MARGIN * scale;
    for (uint planeIndex = 0u; planeIndex < 6u; ++planeIndex)
    {
        const float4 plane = camera.clippingPlanes[planeIndex].plane;
        if (dot(plane.xyz, viewCenter) + plane.w < -cullRadius)
        {
            return;
        }
    }

    if (!counting && HAIR_INSTANCE_INDEX < HAIR_COUNTER_INSTANCE_MASK_WORDS * 32u)
    {
        InterlockedOr(counters[HAIR_COUNTER_INSTANCE_MASK_FIRST + (HAIR_INSTANCE_INDEX >> 5u)], 1u << (HAIR_INSTANCE_INDEX & 31u));
    }

    // Projection as CLod's ProjectedGeometricError: by view depth, not distance, at the near side of the bounds.
    const float depth = max(-viewCenter.z - radius, camera.zNear);
    const float pixelsPerMetre = HairPixelsPerMetreAtUnitDepth(camera, (float)perFrame.screenResY) / depth;

    // Strand spacing from the aggregate's density (strands per cross-section area); from the bounds when it has none.
    const HairClusterAggregate aggregate = aggregates[instance.clusterBase + clusterIndex];
    const float spacing = (aggregate.density > 0.0f
        ? rsqrt(aggregate.density)
        : 2.0f * cluster.boundsRadius * rsqrt((float)cluster.strandCount)) * scale;
    float detailLevel =
        HairLodDetailLevelPower(spacing * pixelsPerMetre, frame.lodErrorPixels, frame.minDetail, frame.detailExponent);
    // A cluster that drew no pixel in the last frames (hairRasterCulled.hlsl stamps the ones that do) is hidden: behind
    // the head, or behind hair that hides it. It stays in the pool, because the density volume is filled from the pool,
    // but with a fraction of its strands. The scale moves a step a frame, so strands come and go by the boundary
    // strand's fade, and a cluster that comes into view has all its strands within a few frames of its first pixel.
    float widthDetail = detailLevel;
    const uint seenSlot = instance.clusterSeenBase != HAIR_INVALID_INDEX && instance.clusterSeenBase + clusterIndex < frame.clusterSeenCapacity
        ? instance.clusterSeenBase + clusterIndex : HAIR_INVALID_INDEX;
    uint clusterFlags = HAIR_VISIBLE_FLAG_SEEN;
    if (seenSlot != HAIR_INVALID_INDEX && (frame.rasterFlags & HAIR_RASTER_FLAG_CULLED) != 0u)
    {
        RWStructuredBuffer<uint> clusterState = ResourceDescriptorHeap[HAIR_CLUSTER_SEEN];
        const uint stateRow = seenSlot * HAIR_CLUSTER_STATE_WORDS;
        const bool seen = frame.frameNumber - clusterState[stateRow + HAIR_CLUSTER_STATE_SEEN] <= 2u;
        const float target = seen ? 1.0f : frame.hiddenDetail;
        float scale = asfloat(clusterState[stateRow + HAIR_CLUSTER_STATE_SCALE]);
        if (!(scale > 0.0f && scale <= 1.0f))
        {
            scale = 1.0f; // a cluster drawn for the first time
        }
        if ((frame.rasterFlags & HAIR_RASTER_FLAG_HOLD_DETAIL) == 0u)
        {
            scale = target > scale ? min(target, scale + frame.detailRateUp) : max(target, scale - frame.detailRateDown);
        }
        detailLevel = max(detailLevel * scale, frame.minDetail);
        if (!seen)
        {
            clusterFlags = 0u;
        }
        // The counting dispatches work out the same scale from the same row and leave it (they run before the selecting ones).
        if (!counting)
        {
            clusterState[stateRow + HAIR_CLUSTER_STATE_SCALE] = asuint(scale);
            if (!seen)
            {
                InterlockedAdd(counters[HAIR_COUNTER_CLUSTERS_UNSEEN], 1u);
            }
            if (scale < 1.0f)
            {
                InterlockedAdd(counters[HAIR_COUNTER_CLUSTERS_REDUCED], 1u);
            }
        }
    }
    if (frame.forceDetail > 0.0f)
    {
        detailLevel = min(frame.forceDetail, 1.0f);
    }
    // Vertex level from the length of the cluster's centreline on screen.
    float strandLength = 0.0f;
    for (uint controlPoint = 1u; controlPoint < HAIR_AGGREGATE_CONTROL_POINT_COUNT; ++controlPoint)
    {
        strandLength += distance(aggregate.controlPoints[controlPoint].position,
            aggregate.controlPoints[controlPoint - 1u].position);
    }
    const float fractionalLevel =
        HairLodVertexLevel(strandLength * scale * pixelsPerMetre, frame.segmentPixels, cluster.vertexLevel);
    const uint vertexLevel = HairLodDrawnVertexLevel(fractionalLevel);
    const uint segmentsPerStrand = 1u << vertexLevel;

    // Step S17a: the pool's budget. The counting dispatches add up what the frame's clusters ask for; when that is more than the
    // pool holds, the selecting ones scale every cluster's detail by one factor that makes it fit (fewer, wider strands, the
    // coverage kept by the width scale), so no cluster is dropped. Dropping was by whichever cluster's atomic came last, which
    // changed every frame: whole clusters of the later grooms vanished and came back.
    if (frame.guideView == 0u)
    {
        const uint rowsPerStrand = segmentsPerStrand + 1u;
        if (counting)
        {
            InterlockedAdd(counters[HAIR_COUNTER_POOL_DEMAND],
                HairLodStrandCountShared(detailLevel, cluster.strandCount, cluster.randomOffset) * rowsPerStrand);
            InterlockedAdd(counters[HAIR_COUNTER_POOL_SLACK], 2u * rowsPerStrand);
            return;
        }
        // A cluster then takes at most two strands' rows over budget * its demand (ceil(x) <= x + 1, the one-strand floor, and
        // delta_c < 1 under the N cap): the slack takes those off first, so the frame always fits.
        const uint demand = counters[HAIR_COUNTER_POOL_DEMAND];
        if (demand > frame.poolVertexCapacity)
        {
            const uint slack = counters[HAIR_COUNTER_POOL_SLACK];
            const float budget = slack < frame.poolVertexCapacity ? (float)(frame.poolVertexCapacity - slack) / (float)demand : 0.0f;
            detailLevel *= budget;
            widthDetail *= budget;
        }
    }
    else if (counting)
    {
        return;
    }
    uint strandCount = HairLodStrandCountShared(detailLevel, cluster.strandCount, cluster.randomOffset);
    if (frame.guideView != 0u)
    {
        // The guide view (step S4f): a cluster's strands are in rank order and the guides are the lowest ranks, so its
        // guides are the strands before the first that is not one; every one of them, whatever the cluster's detail.
        StructuredBuffer<HairStrandRecord> guideStrands = ResourceDescriptorHeap[HAIR_STRANDS];
        strandCount = 0u;
        while (strandCount < cluster.strandCount &&
               guideStrands[instance.strandBase + cluster.strandOffset + strandCount].rank < instance.guideCount)
        {
            ++strandCount;
        }
        if (strandCount == 0u)
        {
            return;
        }
        detailLevel = 1.0f;
    }

    // Neither allocator gives anything back: once one is past its capacity, every later cluster is dropped too. With the budget
    // above the pool fills only in the guide view; the visible-cluster list can still.
    const uint poolVertexCount = strandCount * (segmentsPerStrand + 1u);
    uint poolVertexBase;
    InterlockedAdd(counters[HAIR_COUNTER_POOL_VERTICES], poolVertexCount, poolVertexBase);
    if (poolVertexBase + poolVertexCount > frame.poolVertexCapacity)
    {
        InterlockedAdd(counters[HAIR_COUNTER_OVERFLOW_CLUSTERS], 1u);
        return;
    }
    uint visibleIndex;
    InterlockedAdd(counters[HAIR_COUNTER_CLUSTERS_VISIBLE], 1u, visibleIndex);
    if (visibleIndex >= frame.visibleClusterCapacity)
    {
        InterlockedAdd(counters[HAIR_COUNTER_OVERFLOW_CLUSTERS], 1u);
        return;
    }

    HairVisibleCluster visible;
    visible.instanceIndex = HAIR_INSTANCE_INDEX;
    visible.clusterIndex = clusterIndex;
    visible.strandCount = strandCount;
    visible.poolVertexBase = poolVertexBase;
    visible.detailLevel = detailLevel;
    visible.boundaryWeight = HairLodBoundaryWeight(detailLevel, cluster.strandCount, cluster.randomOffset);
    visible.vertexLevel = vertexLevel;
    visible.geomorph = HairLodGeomorph(fractionalLevel);
    visible.seenSlot = seenSlot;
    visible.flags = clusterFlags;
    // The drawn strands keep the width of the level the cluster has in view; the volume's deposits make up the rest.
    visible.widthDetail = frame.forceDetail > 0.0f ? detailLevel : widthDetail;
    visible.densityScale = HairLodCoverageWidthScale(detailLevel, cluster.strandCount, cluster.randomOffset, frame.maxWidthScale) /
        HairLodCoverageWidthScale(visible.widthDetail, cluster.strandCount, cluster.randomOffset, frame.maxWidthScale);
    visibleClusters[visibleIndex] = visible;
    InterlockedAdd(counters[HAIR_COUNTER_STRANDS_SELECTED], strandCount);
    InterlockedAdd(counters[HAIR_COUNTER_SEGMENTS_SELECTED], strandCount * segmentsPerStrand);
}

// What evaluating a strand under simulation needs.
struct HairSimulatedStrand
{
    HairClusterHeader cluster;
    HairRootFollow follow;
    HairRootFollow previousFollow;
    uint pointBase;     // the strand's first HairPackedPoint
    uint segmentCount;  // stored: 2^k
    bool isGuide;       // a guide: its vertices are its own guide state
    bool rod;           // the guides are the rod solver's: offsets turn with their material frames (HAIR_SIM_FLAG_ROD)
    uint guideBases[3]; // first HairGuidePoint of each guide; for a guide, slot 0 is its own
    uint guideSegmentCounts[3];
    float guideWeights[3]; // 0 for an unused slot
    // Step S7: where the strand meets its tie or bundle (a share of its points; 0 for none), and where each guide does: the
    // strand samples a guide at its parameter mapped piecewise, [0, tie] onto [0, the guide's tie] and the rest onto the rest.
    float tieParameter;
    float guideTieParameters[3];
};

// Stored point `pointIndex` of a strand under simulation.
HairEvaluatedPoint HairEvaluateSimulatedPoint(HairSimulatedStrand strand, uint pointIndex)
{
    HairEvaluatedPoint evaluated;
    if (strand.isGuide)
    {
        StructuredBuffer<HairGuidePoint> guidePoints = ResourceDescriptorHeap[HAIR_GUIDE_POINTS];
        const HairGuidePoint state = guidePoints[strand.guideBases[0] + pointIndex];
        evaluated.position = state.position;
        evaluated.previousPosition = state.previousPosition;
        return evaluated;
    }
    StructuredBuffer<HairPackedPoint> points = ResourceDescriptorHeap[HAIR_POINTS];
    const float3 rest = HairDecodePointPosition(strand.cluster, points[strand.pointBase + pointIndex]);
    const float3 rigid = HairFollowRoot(strand.follow, rest);
    const float3 previousRigid = HairFollowRoot(strand.previousFollow, rest);
    const float parameter = (float)pointIndex / (float)strand.segmentCount;
    evaluated.position = float3(0.0f, 0.0f, 0.0f);
    evaluated.previousPosition = float3(0.0f, 0.0f, 0.0f);
    float weightSum = 0.0f;
    for (uint guide = 0u; guide < 3u; ++guide)
    {
        const float weight = strand.guideWeights[guide];
        if (weight <= 0.0f)
        {
            continue;
        }
        HairEvaluatedPoint skinned;
        const float tie = strand.tieParameter;
        const float guideTie = strand.guideTieParameters[guide];
        const float sampled = tie <= 0.0f ? parameter
            : parameter <= tie ? parameter / tie * guideTie : guideTie + (parameter - tie) / (1.0f - tie) * (1.0f - guideTie);
        if (strand.rod)
        {
            skinned = HairSkinToGuideFrames(strand.guideBases[guide], strand.guideSegmentCounts[guide], sampled, rigid, previousRigid,
                strand.follow, strand.previousFollow);
        }
        else
        {
            skinned = HairSkinToGuide(strand.guideBases[guide], strand.guideSegmentCounts[guide], sampled, rigid, previousRigid);
        }
        evaluated.position += weight * skinned.position;
        evaluated.previousPosition += weight * skinned.previousPosition;
        weightSum += weight;
    }
    if (weightSum <= 0.0f)
    {
        // No guide: the strand keeps following its root.
        evaluated.position = rigid;
        evaluated.previousPosition = previousRigid;
        return evaluated;
    }
    evaluated.position /= weightSum;
    evaluated.previousPosition /= weightSum;
    return evaluated;
}

// Step S11d: an instance's colliders as a strand meets them, from its list (HairInstanceGPU::colliderListBase) of the scene's
// colliders this frame (Hair.ColliderStates): how many, and whether any is a field that holds its cells (`fields`: the clearance
// metric then measures against the fields alone, step S8a: what a viewer sees go through) or a solid one (`solidFields`: guided
// interpolation's penalty then takes the solid fields alone, else the capsules).
struct HairStrandColliders
{
    uint listBase;
    uint count;
    bool capsules;
    bool fields;
    bool solidFields;
};

HairStrandColliders HairLoadStrandColliders(HairInstanceGPU instance)
{
    StructuredBuffer<uint> lists = ResourceDescriptorHeap[HAIR_COLLIDER_LISTS];
    StructuredBuffer<HairColliderStateGPU> states = ResourceDescriptorHeap[HAIR_COLLIDERS];
    HairStrandColliders c = (HairStrandColliders)0;
    c.listBase = instance.colliderListBase;
    c.count = min(instance.colliderListCount, HAIR_MAX_COLLIDERS_PER_INSTANCE);
    for (uint k = 0u; k < c.count; ++k)
    {
        const HairColliderStateGPU state = states[lists[c.listBase + k] & HAIR_COLLIDER_LIST_ROW];
        const bool field = state.kind == HAIR_COLLIDER_KIND_FIELD;
        c.capsules = c.capsules || !field;
        c.fields = c.fields || (field && (state.flags & (HAIR_COLLIDER_STATE_READY | HAIR_COLLIDER_STATE_FIELD_MEASURED)) != 0u);
        c.solidFields = c.solidFields || (field && (state.flags & HAIR_COLLIDER_STATE_READY) != 0u);
    }
    return c;
}

// The signed distance (metres) of a world point to a field's surface and the normal there (its gradient; with `centralNormal`
// by central differences a voxel apart, continuous across the voxels' faces where the trilinear field's own gradient jumps: the
// penalty (step S8b) pushes along it, and with the gradient's jumps a strand resting against the mesh turned a segment one way
// or the other from frame to frame); 1e6 outside the field's box. Slot 0: this frame's pose and field; 1: the frame before's
// (its start pose, a skinned field's previous slot).
float HairStrandFieldDistance(HairColliderStateGPU state, float3 position, uint slot, bool centralNormal, out float3 normal)
{
    StructuredBuffer<HairMeshColliderGPU> meshColliders = ResourceDescriptorHeap[HAIR_MESH_COLLIDERS];
    const HairMeshColliderGPU field = meshColliders[state.field];
    HairRodPose pose = HairColliderEndPose(state);
    if (slot != 0u)
    {
        pose = HairColliderStartPose(state);
    }
    const float3 p = HairRodPoseLocal(pose, position);
    const float share = slot == 0u ? 1.0f : 0.0f;
    float3 gradient;
    uint cell;
    normal = float3(0.0f, 1.0f, 0.0f);
    const float d = HairMeshFieldDistance(field, p, share, gradient, cell);
    if (d >= HAIR_MESH_FAR)
    {
        return 1.0e6f;
    }
    normal = HairSafeNormalize(HairQuatRotate(pose.rotation, gradient), normal);
    if (centralNormal)
    {
        const float h = field.voxel;
        float3 g;
        g.x = HairMeshFieldDistance(field, p + float3(h, 0.0f, 0.0f), share, gradient, cell) - HairMeshFieldDistance(field, p - float3(h, 0.0f, 0.0f), share, gradient, cell);
        g.y = HairMeshFieldDistance(field, p + float3(0.0f, h, 0.0f), share, gradient, cell) - HairMeshFieldDistance(field, p - float3(0.0f, h, 0.0f), share, gradient, cell);
        g.z = HairMeshFieldDistance(field, p + float3(0.0f, 0.0f, h), share, gradient, cell) - HairMeshFieldDistance(field, p - float3(0.0f, 0.0f, h), share, gradient, cell);
        if (all(abs(g) < 0.5f * HAIR_MESH_FAR)) // (else a sample left the field's box: the gradient's normal stays)
        {
            normal = HairSafeNormalize(HairQuatRotate(pose.rotation, g), normal);
        }
    }
    return d * pose.scale;
}

// The smallest signed distance from a point to the instance's colliders' surfaces, and the normal there: its fields alone
// (`fields`; those that hold their cells, or with `solidOnly` the solid ones), or its capsules alone; at this frame's pose (slot
// 0) or the frame before's (1). With `centralNormal`, the nearest field's normal by central differences where it is under
// `normalGap`.
float HairStrandCollidersDistance(HairStrandColliders c, float3 position, uint slot, bool fields, bool solidOnly, bool centralNormal,
    float normalGap, out float3 normal)
{
    StructuredBuffer<uint> lists = ResourceDescriptorHeap[HAIR_COLLIDER_LISTS];
    StructuredBuffer<HairColliderStateGPU> states = ResourceDescriptorHeap[HAIR_COLLIDERS];
    float least = 1.0e6f;
    normal = float3(0.0f, 1.0f, 0.0f);
    for (uint k = 0u; k < c.count; ++k)
    {
        const HairColliderStateGPU state = states[lists[c.listBase + k] & HAIR_COLLIDER_LIST_ROW];
        const bool field = state.kind == HAIR_COLLIDER_KIND_FIELD;
        if (field != fields)
        {
            continue;
        }
        float d;
        float3 n;
        if (field)
        {
            const uint wanted = solidOnly ? HAIR_COLLIDER_STATE_READY : (HAIR_COLLIDER_STATE_READY | HAIR_COLLIDER_STATE_FIELD_MEASURED);
            if ((state.flags & wanted) == 0u)
            {
                continue;
            }
            d = HairStrandFieldDistance(state, position, slot, false, n);
        }
        else
        {
            float3 nearest;
            float parameter;
            d = HairCapsuleDistance(position, slot == 0u ? state.a1 : state.a0, slot == 0u ? state.b1 : state.b0, state.radius, nearest, parameter);
            n = HairSafeNormalize(position - nearest, normal);
        }
        if (d < least)
        {
            least = d;
            normal = n;
            if (field && centralNormal && d < normalGap)
            {
                HairStrandFieldDistance(state, position, slot, true, normal);
            }
        }
    }
    return least;
}

// Step S8b: how far a cluster's strands are guided, 0 to 1. The main view's clusters drawn within pgiNearLevels vertex
// levels of their stored level (fractional level, the select pass's) are guided; one level further they fade to frame
// skinning. The shadow view keeps frame skinning.
float HairPgiWeight(HairFrameGPU frame, HairVisibleCluster visible, HairClusterHeader cluster, bool shadowView)
{
    if ((frame.pgiFlags & HAIR_PGI_FLAG_ENABLED) == 0u || shadowView)
    {
        return 0.0f;
    }
    const float level = (float)visible.vertexLevel - visible.geomorph;
    return saturate(level - ((float)cluster.vertexLevel - frame.pgiNearLevels) + 1.0f);
}

// Per drawn strand, what the evaluate pass measures of it (main view): clearance against the colliders (from the third
// stored point on), the vertices inside and their depth, the vertices' move from the previous frame's evaluation, and its
// drawn length against its drawn rest length.
struct HairStrandMeasure
{
    float clearance;
    uint inside;
    float depth;
    float motion;
    float motionMax;
    float length;
    float restLength;
    float3 last;
    float3 lastRest;
};

void HairMeasureVertex(inout HairStrandMeasure m, uint vertex, uint pointIndex, float3 position, float3 previousPosition, float3 restPosition,
    HairStrandColliders colliders)
{
    if (pointIndex >= 2u && colliders.count != 0u && (colliders.capsules || colliders.fields))
    {
        // With a mesh collider the clearance is against the meshes alone (step S8a: what a viewer sees go through).
        float3 normal;
        const float clearance = HairStrandCollidersDistance(colliders, position, 0u, colliders.fields, false, false, 0.0f, normal);
        m.clearance = min(m.clearance, clearance);
        if (clearance < 0.0f)
        {
            ++m.inside;
            m.depth -= clearance;
        }
    }
    const float moved = distance(position, previousPosition);
    m.motion += moved;
    m.motionMax = max(m.motionMax, moved);
    if (vertex > 0u)
    {
        m.length += distance(position, m.last);
        m.restLength += distance(restPosition, m.lastRest);
    }
    m.last = position;
    m.lastRest = restPosition;
}

// Step S11e (docs/hair.md, "Covering hair (helmets, hats)"): a drawn strand of an instance under a cover, after it is evaluated. Its
// first run of vertices in the capture region (HairCoverCaptures; the run the simulate pass pins on a guide) go into the cavity (HairCoverSquash, by the blend's share: the equip's, 1 while held,
// none in the release), each previous position by the same move (the motion vectors do not see it); with HAIR_COVER_CULL a vertex above
// the rim inside the shell's outer surface is hidden, and a segment between two hidden vertices is not drawn. Counted (main view):
// segments hidden, vertices moved, and of those the ones that were outside the shell above the rim.
void HairCoverStrand(HairInstanceGPU instance, uint instanceIndex, uint poolBase, uint segmentCount, bool shadowView)
{
    StructuredBuffer<uint> lists = ResourceDescriptorHeap[HAIR_COLLIDER_LISTS];
    StructuredBuffer<HairColliderStateGPU> states = ResourceDescriptorHeap[HAIR_COLLIDERS];
    RWStructuredBuffer<HairPoolVertex> poolVertices = ResourceDescriptorHeap[HAIR_POOL_VERTICES];
    RWStructuredBuffer<uint> poolSegmentIds = ResourceDescriptorHeap[HAIR_POOL_SEGMENT_IDS];
    const HairRodPose pose = HairColliderEndPose(states[lists[instance.colliderListBase + instance.coverSlot] & HAIR_COLLIDER_LIST_ROW]);
    const uint phase = instance.coverFlags & HAIR_COVER_PHASES;
    const float share = phase == HAIR_COVER_EQUIP ? saturate(instance.coverTo) : phase == HAIR_COVER_HELD ? 1.0f : 0.0f;
    const bool cull = (instance.coverFlags & HAIR_COVER_CULL) != 0u;
    uint culled = 0u;
    uint clamped = 0u;
    uint poking = 0u;
    bool hiddenBefore = false;
    // The strand's run, as the simulate pass pins a guide's: its first vertex captured, the vertices after it the run takes, and those
    // before it under the cover back toward the root (step S12c: HairCoverRunTakes, HairCoverUnder).
    uint first = HAIR_INVALID_INDEX;
    uint last = 0u;
    uint vertex;
    for (vertex = 0u; vertex <= segmentCount && share > 0.0f; ++vertex)
    {
        const float3 local = HairRodPoseLocal(pose, poolVertices[poolBase + vertex].position);
        if (HairCoverRunTakes(instance, local))
        {
            first = min(first, vertex);
            last = vertex;
        }
        else if (first != HAIR_INVALID_INDEX)
        {
            break;
        }
    }
    for (vertex = first; first != HAIR_INVALID_INDEX && vertex > 0u; --vertex)
    {
        if (!HairCoverUnder(instance, HairRodPoseLocal(pose, poolVertices[poolBase + vertex - 1u].position)))
        {
            break;
        }
        first = vertex - 1u;
    }
    for (vertex = 0u; vertex <= segmentCount; ++vertex)
    {
        HairPoolVertex poolVertex = poolVertices[poolBase + vertex];
        float3 local = HairRodPoseLocal(pose, poolVertex.position);
        const bool above = HairCoverAbove(instance, local);
        const bool captured = first != HAIR_INVALID_INDEX && vertex >= first && vertex <= last;
        if (share > 0.0f && captured)
        {
            const float3 squashed = HairCoverSquash(instance, local);
            if (any(squashed != local))
            {
                poking += HairCoverWithin(instance, local, instance.coverShell) ? 0u : 1u;
                ++clamped;
                local += (squashed - local) * share;
                const float3 moved = HairRodPoseApply(pose, local) - poolVertex.position;
                poolVertex.position += moved;
                poolVertex.previousPosition += moved;
                poolVertices[poolBase + vertex] = poolVertex;
            }
        }
        const bool hidden = cull && above && HairCoverWithin(instance, local, instance.coverShell);
        if (hidden && hiddenBefore && vertex > 0u)
        {
            poolSegmentIds[poolBase + vertex - 1u] = HAIR_INVALID_INDEX;
            ++culled;
        }
        hiddenBefore = hidden;
    }
    if (!shadowView && (culled | clamped) != 0u)
    {
        RWStructuredBuffer<uint> metrics = ResourceDescriptorHeap[HAIR_SIM_METRICS];
        const uint metricBase = instanceIndex * HAIR_SIM_METRIC_COUNT;
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_COVER_CULLED], culled);
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_COVER_CLAMPED], clamped);
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_COVER_POKING], poking);
    }
}

// Step S14b: two kernels from one text. HairEvaluatePgiCS holds guided interpolation (step S8b); HairEvaluateCS leaves it out
// (`pgiKernel` false folds the branch away), so the frame skinning's registers are not sized by the guided sweeps': the CPU takes
// the guided kernel in a frame where some instance's pgiTierWeight is above 0 (HairFramePlan::evaluatePgi), the only frames where any
// strand takes the guided path, and in a frame that simulates nothing: the rigid path's strided reads and writes ran 30% slower at the
// plain kernel's occupancy (twice the groups an SM), the simulated paths 1.5-5% faster.
void HairEvaluate(uint3 groupId, uint strandIndex, const bool pgiKernel)
{
    StructuredBuffer<HairFrameGPU> frameState = ResourceDescriptorHeap[HAIR_FRAME_STATE];
    RWStructuredBuffer<uint> counters = ResourceDescriptorHeap[HAIR_COUNTERS];
    const HairFrameGPU frame = frameState[0];
    const uint visibleIndex = groupId.x;
    const bool shadowView = HAIR_EVALUATE_SHADOW != 0u;
    if (visibleIndex == 0u && strandIndex == 0u && !shadowView)
    {
        InterlockedAdd(counters[HAIR_COUNTER_EVALUATE_DISPATCHES], 1u);
    }
    if (visibleIndex >= (shadowView ? min(counters[HAIR_COUNTER_SHADOW_CLUSTERS], frame.shadowClusterCapacity)
        : min(counters[HAIR_COUNTER_CLUSTERS_VISIBLE], frame.visibleClusterCapacity)))
    {
        return;
    }
    StructuredBuffer<HairVisibleCluster> visibleClusters = ResourceDescriptorHeap[HAIR_VISIBLE_CLUSTERS];
    const HairVisibleCluster visible = visibleClusters[visibleIndex];
    if (strandIndex >= visible.strandCount)
    {
        return;
    }

    StructuredBuffer<HairInstanceGPU> instances = ResourceDescriptorHeap[HAIR_INSTANCES];
    StructuredBuffer<HairClusterHeader> clusters = ResourceDescriptorHeap[HAIR_CLUSTERS];
    StructuredBuffer<HairStrandRecord> strands = ResourceDescriptorHeap[HAIR_STRANDS];
    StructuredBuffer<HairRootBinding> rootBindings = ResourceDescriptorHeap[HAIR_ROOT_BINDINGS];
    StructuredBuffer<HairPackedPoint> points = ResourceDescriptorHeap[HAIR_POINTS];
    StructuredBuffer<PerObjectBuffer> perObject = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerObjectBuffer)];
    RWStructuredBuffer<HairPoolVertex> poolVertices = ResourceDescriptorHeap[HAIR_POOL_VERTICES];
    RWStructuredBuffer<uint> poolSegmentIds = ResourceDescriptorHeap[HAIR_POOL_SEGMENT_IDS];

    const HairInstanceGPU instance = instances[visible.instanceIndex];
    const HairClusterHeader cluster = clusters[instance.clusterBase + visible.clusterIndex];
    const uint strandRow = cluster.strandOffset + strandIndex;
    const HairStrandRecord strand = strands[instance.strandBase + strandRow];
    const HairRootBinding rootBinding = rootBindings[instance.strandBase + strandRow];
    const PerObjectBuffer object = perObject[instance.perObjectIndex];
    const HairRootFramePair rootFrame = HairMakeRootFramePair(instance, rootBinding, object, frame.frameNumber);
    const HairRootFollow follow = HairMakeRootFollow(rootBinding, rootFrame.current, HairModelScale(object.model));
    const HairRootFollow previousFollow =
        HairMakeRootFollow(rootBinding, rootFrame.previous, HairModelScale(object.prevModel));

    // Something that should not happen, counted: a drawn strand of an instance that is not simulated because the CPU
    // found it in no view.
    // The shadow view draws such strands on purpose, on their rigid pose (a groom out of view still casts a shadow
    // into it), and counts them as its own.
    if ((instance.simFlags & HAIR_SIM_FLAG_UNSEEN) != 0u)
    {
        InterlockedAdd(counters[shadowView ? HAIR_COUNTER_SHADOW_UNSEEN_STRANDS : HAIR_COUNTER_UNSEEN_STRANDS_DRAWN], 1u);
    }
    // A simulated instance holds guide rows. One that does not is counted and drawn rigid: nothing reads rows it was
    // not lent.
    const bool simulatedInstance = (instance.simFlags & HAIR_SIM_FLAG_ENABLED) != 0u;
    const uint staleGuideCounter = shadowView ? HAIR_COUNTER_SHADOW_STALE_GUIDES : HAIR_COUNTER_STALE_GUIDES_DRAWN;
    if (simulatedInstance && instance.guidePointBase == HAIR_INVALID_INDEX)
    {
        InterlockedAdd(counters[staleGuideCounter], 1u);
    }

    // The strand is widened to make up for the dropped ones; the cluster's last drawn strand fades in by width.
    // With coverage the scale is the exact one; without, the one-pixel floor hides the width and the rule is as it was.
    // The layered path always draws coverage, whatever the mode says.
    float width = strand.width * (frame.coverageMode != HAIR_COVERAGE_OFF || frame.renderPath == HAIR_PATH_LAYERED || shadowView
        ? HairLodCoverageWidthScale(visible.widthDetail, cluster.strandCount, cluster.randomOffset, frame.maxWidthScale)
        : HairLodWidthScale(visible.widthDetail, frame.maxWidthScale));
    if (strandIndex + 1u == visible.strandCount)
    {
        width *= visible.boundaryWeight;
    }

    // The drawn level's vertex j is the stored point j << levelShift. Its odd vertices are the ones the level below
    // drops: they move to the midpoint of their neighbours as the geomorph goes to 1.
    const uint levelShift = cluster.vertexLevel - visible.vertexLevel;
    const uint segmentCount = 1u << visible.vertexLevel;
    const uint pointBase = instance.pointBase + strand.pointOffset;
    const uint poolBase = visible.poolVertexBase + strandIndex * (segmentCount + 1u);
    uint vertex;

    if (simulatedInstance && instance.guidePointBase != HAIR_INVALID_INDEX)
    {
        StructuredBuffer<HairGuidePointRange> guidePointRanges = ResourceDescriptorHeap[HAIR_GUIDE_POINT_RANGES];
        StructuredBuffer<HairGuidePoint> guidePoints = ResourceDescriptorHeap[HAIR_GUIDE_POINTS];
        RWStructuredBuffer<uint> metrics = ResourceDescriptorHeap[HAIR_SIM_METRICS];
        // The guide rows this strand reads were written this frame, for this instance: counted when not.
        const uint guideStamp = HAIR_GUIDE_STAMP(visible.instanceIndex, frame.frameNumber);
        bool staleGuide = false;
        HairSimulatedStrand simulated;
        simulated.cluster = cluster;
        simulated.follow = follow;
        simulated.previousFollow = previousFollow;
        simulated.pointBase = pointBase;
        simulated.segmentCount = 1u << cluster.vertexLevel;
        // A guide-capable strand binds to itself. Every guide of a simulated instance has live state, whether the solver
        // or the guide-level pass wrote it.
        simulated.isGuide = strand.rank < instance.guideCount && (instance.simFlags & HAIR_SIM_FLAG_OWN_GUIDES) == 0u;
        simulated.rod = (instance.simFlags & HAIR_SIM_FLAG_ROD) != 0u;
        const bool rigged = (instance.simFlags & HAIR_SIM_FLAG_RIG) != 0u;
        simulated.tieParameter = rigged ? strand.tieParameter : 0.0f;
        for (uint guide = 0u; guide < 3u; ++guide)
        {
            const uint guideRank = strand.guideIndices[guide];
            const bool used = guideRank != HAIR_INVALID_INDEX && guideRank < instance.guideCount;
            HairGuidePointRange range;
            range.offset = 0u;
            range.count = 2u;
            if (used)
            {
                range = guidePointRanges[instance.guideBase + guideRank];
            }
            simulated.guideBases[guide] = instance.guidePointBase + range.offset;
            simulated.guideSegmentCounts[guide] = range.count - 1u;
            simulated.guideWeights[guide] = used ? strand.guideWeights[guide] : 0.0f;
            simulated.guideTieParameters[guide] = 0.0f;
            if (used && rigged)
            {
                StructuredBuffer<HairGuideConstraint> constraints = ResourceDescriptorHeap[HAIR_GUIDE_CONSTRAINTS];
                simulated.guideTieParameters[guide] = constraints[instance.guideBase + guideRank].tieParameter;
            }
            if (used && simulated.guideWeights[guide] > 0.0f && guidePoints[simulated.guideBases[guide] + 1u].guideState != guideStamp)
            {
                staleGuide = true;
            }
        }
        if (staleGuide)
        {
            InterlockedAdd(counters[staleGuideCounter], 1u);
        }

        // The strand clearance metric (main view only): drawn vertices against the instance's colliders at this
        // frame's pose, from the third stored point on (the first two are held on the root, as a guide's are); with step
        // S8a's mesh collider, against the mesh alone, in metres.
        HairStrandColliders colliders = (HairStrandColliders)0;
        if (!shadowView)
        {
            colliders = HairLoadStrandColliders(instance);
        }
        HairStrandMeasure measure = (HairStrandMeasure)0;
        measure.clearance = 1.0e6f;
        const uint metricBase = visible.instanceIndex * HAIR_SIM_METRIC_COUNT;

        // Step S8b: a render strand (not a guide, and not tied: a tied strand or a bundle's member keeps the frame
        // skinning that takes it through its tie) of a near cluster is rebuilt from its root by physically guided
        // interpolation, at its stored resolution so that its shape does not change with the drawn level, and blended with
        // its frame-skinned self by the cluster's weight. Rod guides only: the turns are their frames'.
        const bool tied = rigged && (strand.tieParameter > 0.0f || strand.bundle != HAIR_INVALID_INDEX);
        // Step S9: guided interpolation is the near tier's, faded in and out over a tier change (pgiTierWeight).
        const float pgiWeight = !pgiKernel || simulated.isGuide || tied || !simulated.rod || !(instance.pgiTierWeight > 0.0f)
            ? 0.0f : instance.pgiTierWeight * HairPgiWeight(frame, visible, cluster, shadowView);
        if (pgiWeight > 0.0f)
        {
            // The penalty's colliders: the mesh colliders when the simulation collides with one, else the capsules, at each
            // frame's pose.
            const bool penalty = frame.pgiPenalty > 0.0f && (colliders.solidFields || colliders.capsules);
            float guideWeightSum = 0.0f;
            [unroll]
            for (uint g = 0u; g < 3u; ++g)
            {
                guideWeightSum += simulated.guideWeights[g];
            }
            const float guideShare = guideWeightSum > 0.0f ? 1.0f / guideWeightSum : 0.0f;
            const uint storedSegments = simulated.segmentCount;
            const float span = 1.0f / (float)storedSegments;
            HairQuat frames[2] = { HairFollowRotation(follow), HairFollowRotation(previousFollow) };
            const float lengthScale[2] = { follow.scale, previousFollow.scale };
            const HairEvaluatedPoint root = HairEvaluateSimulatedPoint(simulated, 0u);
            // Both sweeps start on their root frames, so that the previous sweep is where the last frame's current one put
            // the strand.
            float3 x[2] = { follow.position, previousFollow.position };
            // HAIR_PGI_FLAG_FRAMES: each guide's interpolated frame at the last segment's middle (the root to start).
            const bool frameTransfer = (frame.pgiFlags & HAIR_PGI_FLAG_FRAMES) != 0u;
            HairQuat guideFrames[2][3];
            [unroll]
            for (uint g = 0u; g < 3u; ++g)
            {
                [unroll]
                for (uint slot = 0u; slot < 2u; ++slot)
                {
                    guideFrames[slot][g] = HairQuatIdentity();
                    if (frameTransfer && simulated.guideWeights[g] > 0.0f)
                    {
                        guideFrames[slot][g] = HairGuideFrameAt(simulated.guideBases[g], simulated.guideSegmentCounts[g], 0.0f, slot);
                    }
                }
            }
            float3 restAt = HairDecodePointPosition(cluster, points[pointBase]);
            uint penalties = 0u;
            float offsetSum = 0.0f;
            float offsetMax = 0.0f;
            {
                HairPoolVertex poolVertex;
                poolVertex.position = x[0];
                poolVertex.width = width * HairDecodePointWidthFraction(points[pointBase]) * follow.scale;
                poolVertex.previousPosition = x[1];
                poolVertex.previousWidth = width * HairDecodePointWidthFraction(points[pointBase]) * previousFollow.scale;
                poolVertices[poolBase] = poolVertex;
                poolSegmentIds[poolBase] = HairPackSegmentId(visibleIndex, strandIndex, 0u);
            }
            // Step S9, HAIR_PGI_FLAG_FAST: one sweep, this frame's; the previous positions are the frame-skinned strand's moved by
            // the guided strand's offset from it now (so a vertex's motion is the skinned one's plus how much the offset changed,
            // taken as none); and the drift's target, the frame-skinned strand, evaluated at the drawn vertices only, along the
            // chord between them for the stored points in between.
            const bool fast = (frame.pgiFlags & HAIR_PGI_FLAG_FAST) != 0u;
            const uint sweeps = fast ? 1u : 2u;
            // The frame-skinned strand is sampled every HAIR_PGI_SAMPLE_POINTS stored points (or the drawn stride, if longer):
            // its offset from the rigid strand is interpolated between samples and put back on the rigid strand, positions and
            // previous positions alike. (Interpolating positions along the chord cut through a strand lying on a curved body by
            // the chord's sagitta: 4 mm on `wstraight` at four 1.5 cm segments.)
            const uint stride = max(1u << levelShift, HAIR_PGI_SAMPLE_POINTS);
            HairEvaluatedPoint spanStart;
            spanStart.position = root.position - HairFollowRoot(follow, restAt);
            spanStart.previousPosition = root.previousPosition - HairFollowRoot(previousFollow, restAt);
            HairEvaluatedPoint spanEnd = spanStart;
            uint spanStartPoint = 0u;
            uint spanEndPoint = 0u;
            for (uint p = 0u; p < storedSegments; ++p)
            {
                const float3 restNext = HairDecodePointPosition(cluster, points[pointBase + p + 1u]);
                const float3 restSegment = restNext - restAt;
                const float3 rest = HairSafeNormalize(restSegment, float3(0.0f, 1.0f, 0.0f));
                HairEvaluatedPoint skinned;
                float3 targets[2];
                if (fast)
                {
                    if (p == spanEndPoint)
                    {
                        spanStart = spanEnd;
                        spanStartPoint = p;
                        spanEndPoint = min(p + stride, storedSegments);
                        spanEnd = HairEvaluateSimulatedPoint(simulated, spanEndPoint);
                        const float3 restEnd = HairDecodePointPosition(cluster, points[pointBase + spanEndPoint]);
                        spanEnd.position -= HairFollowRoot(follow, restEnd);
                        spanEnd.previousPosition -= HairFollowRoot(previousFollow, restEnd);
                    }
                    const float along = (float)(p + 1u - spanStartPoint) / (float)(spanEndPoint - spanStartPoint);
                    skinned.position = HairFollowRoot(follow, restNext) + lerp(spanStart.position, spanEnd.position, along);
                    skinned.previousPosition = HairFollowRoot(previousFollow, restNext) + lerp(spanStart.previousPosition, spanEnd.previousPosition, along);
                    targets[0] = skinned.position;
                    targets[1] = targets[0];
                }
                else
                {
                    skinned = HairEvaluateSimulatedPoint(simulated, p + 1u);
                    targets[0] = skinned.position;
                    targets[1] = skinned.previousPosition;
                }
                // Joint p, between this segment and the one before: the guides' turns there, by weight (the tie remap does
                // not apply: tied strands are skinned).
                const float parameter = (float)p * span;
                [unroll]
                for (uint slot = 0u; slot < 2u; ++slot)
                {
                    if (slot >= sweeps)
                    {
                        break;
                    }
                    float3 turn = float3(0.0f, 0.0f, 0.0f);
                    [unroll]
                    for (uint g = 0u; g < 3u; ++g)
                    {
                        if (simulated.guideWeights[g] > 0.0f)
                        {
                            if (frameTransfer)
                            {
                                // The turn of the guide's interpolated frame from the last segment's middle to this one's.
                                const HairQuat at = HairGuideFrameAt(simulated.guideBases[g], simulated.guideSegmentCounts[g], parameter + 0.5f * span, slot);
                                turn += (simulated.guideWeights[g] * guideShare) * HairPgiJointTurn(guideFrames[slot][g], at);
                                guideFrames[slot][g] = at;
                            }
                            else
                            {
                                turn += (simulated.guideWeights[g] * guideShare * span) *
                                    HairGuideTurnAt(simulated.guideBases[g], simulated.guideSegmentCounts[g], parameter, slot);
                            }
                        }
                    }
                    const HairQuat preferred = HairQuatNormalize(HairQuatMul(HairQuatFromRotationVector(turn), frames[slot]));
                    const float segmentLength = length(restSegment) * lengthScale[slot];
                    float3 force = HairPgiDriftForce(x[slot], targets[slot], HairQuatRotate(preferred, rest), segmentLength) * frame.pgiDrift;
                    HairQuat q = HairPgiSolveSegment(preferred, rest, force);
                    float3 next = x[slot] + HairQuatRotate(q, rest) * segmentLength;
                    // The penalty: solved again while the end is within the margin, up to HAIR_PGI_PENALTY_SOLVES times
                    // (each adds the force for what is left: with a gain of 1 the end comes back to the margin without the
                    // overshoot, and the sharper joint, of a single solve at a gain of 2).
                    for (uint solve = 0u; penalty && p + 1u >= 2u && solve < HAIR_PGI_PENALTY_SOLVES; ++solve)
                    {
                        float3 normal;
                        const float gap = HairStrandCollidersDistance(colliders, next, slot, colliders.solidFields, true, true, frame.pgiMargin, normal);
                        if (gap >= frame.pgiMargin)
                        {
                            break;
                        }
                        force += HairPgiPenaltyForce(gap, normal, frame.pgiMargin, frame.pgiPenalty, segmentLength);
                        q = HairPgiSolveSegment(preferred, rest, force);
                        next = x[slot] + HairQuatRotate(q, rest) * segmentLength;
                        penalties += slot == 0u ? 1u : 0u;
                    }
                    frames[slot] = q;
                    x[slot] = next;
                }
                restAt = restNext;
                if (((p + 1u) & ((1u << levelShift) - 1u)) == 0u)
                {
                    vertex = (p + 1u) >> levelShift;
                    const uint pointIndex = p + 1u;
                    const float offset = pgiWeight * distance(x[0], skinned.position);
                    offsetSum += offset;
                    offsetMax = max(offsetMax, offset);
                    const float widthFraction = HairDecodePointWidthFraction(points[pointBase + pointIndex]);
                    HairPoolVertex poolVertex;
                    poolVertex.position = lerp(skinned.position, x[0], pgiWeight);
                    poolVertex.width = width * widthFraction * follow.scale;
                    poolVertex.previousPosition = lerp(skinned.previousPosition, fast ? skinned.previousPosition + (x[0] - skinned.position) : x[1], pgiWeight);
                    poolVertex.previousWidth = width * widthFraction * previousFollow.scale;
                    poolVertices[poolBase + vertex] = poolVertex;
                    poolSegmentIds[poolBase + vertex] =
                        vertex < segmentCount ? HairPackSegmentId(visibleIndex, strandIndex, vertex) : HAIR_INVALID_INDEX;
                }
            }
            // The geomorph on the guided vertices (odd vertices toward their neighbours' midpoint), then the measures.
            for (vertex = 0u; vertex <= segmentCount; ++vertex)
            {
                const uint pointIndex = vertex << levelShift;
                HairPoolVertex poolVertex = poolVertices[poolBase + vertex];
                float3 restPosition = HairDecodePointPosition(cluster, points[pointBase + pointIndex]);
                if ((vertex & 1u) != 0u && visible.geomorph > 0.0f)
                {
                    const HairPoolVertex before = poolVertices[poolBase + vertex - 1u];
                    const HairPoolVertex after = poolVertices[poolBase + vertex + 1u];
                    poolVertex.position = lerp(poolVertex.position, 0.5f * (before.position + after.position), visible.geomorph);
                    poolVertex.previousPosition = lerp(poolVertex.previousPosition, 0.5f * (before.previousPosition + after.previousPosition), visible.geomorph);
                    const float midpointWidth = 0.5f * (HairDecodePointWidthFraction(points[pointBase + ((vertex - 1u) << levelShift)]) +
                        HairDecodePointWidthFraction(points[pointBase + ((vertex + 1u) << levelShift)]));
                    const float widthFraction = lerp(HairDecodePointWidthFraction(points[pointBase + pointIndex]), midpointWidth, visible.geomorph);
                    poolVertex.width = width * widthFraction * follow.scale;
                    poolVertex.previousWidth = width * widthFraction * previousFollow.scale;
                    poolVertices[poolBase + vertex] = poolVertex;
                    restPosition = lerp(restPosition, 0.5f * (HairDecodePointPosition(cluster, points[pointBase + ((vertex - 1u) << levelShift)]) +
                        HairDecodePointPosition(cluster, points[pointBase + ((vertex + 1u) << levelShift)])), visible.geomorph);
                }
                HairMeasureVertex(measure, vertex, pointIndex, poolVertex.position, poolVertex.previousPosition, restPosition * follow.scale,
                    colliders);
            }
            if (!shadowView)
            {
                const float3 rootError = root.position - follow.position;
                InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_STRAND_ROOTS], 1u);
                InterlockedMax(metrics[metricBase + HAIR_SIM_METRIC_STRAND_ROOT_ERROR], asuint(length(rootError)));
                InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_PGI_STRANDS], 1u);
                InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_PGI_PENALTIES], penalties);
                InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_PGI_OFFSET_SUM],
                    (uint)min(offsetSum / (float)(segmentCount) / HAIR_SIM_METRIC_OFFSET_UNIT, 1.0e5f));
                InterlockedMax(metrics[metricBase + HAIR_SIM_METRIC_PGI_OFFSET_MAX], asuint(offsetMax));
            }
        }
        else
        {
            for (vertex = 0u; vertex <= segmentCount; ++vertex)
            {
                const uint pointIndex = vertex << levelShift;
                HairEvaluatedPoint evaluated = HairEvaluateSimulatedPoint(simulated, pointIndex);
                float widthFraction = HairDecodePointWidthFraction(points[pointBase + pointIndex]);
                float3 restPosition = HairDecodePointPosition(cluster, points[pointBase + pointIndex]);
                if (vertex == 0u)
                {
                    // How far the evaluation left the root from its root frame; then the root goes exactly onto it. The
                    // previous position stays the evaluated one: where the guides say the root was a frame ago, which is
                    // not the previous root frame when the entity's frames did not follow one another (hairSimulate.hlsl).
                    const float rootError = distance(evaluated.position, follow.position);
                    if (!shadowView) // the metrics are of the strands the main view draws
                    {
                        InterlockedAdd(metrics[metricBase + (simulated.isGuide ? HAIR_SIM_METRIC_GUIDE_ROOTS : HAIR_SIM_METRIC_STRAND_ROOTS)], 1u);
                        InterlockedMax(metrics[metricBase + (simulated.isGuide ? HAIR_SIM_METRIC_GUIDE_ROOT_ERROR : HAIR_SIM_METRIC_STRAND_ROOT_ERROR)],
                            asuint(rootError));
                    }
                    evaluated.position = follow.position;
                }
                else if ((vertex & 1u) != 0u && visible.geomorph > 0.0f)
                {
                    // The geomorph, on evaluated positions: at 1 the vertex is on the segment the level below draws.
                    const HairEvaluatedPoint before = HairEvaluateSimulatedPoint(simulated, (vertex - 1u) << levelShift);
                    const HairEvaluatedPoint after = HairEvaluateSimulatedPoint(simulated, (vertex + 1u) << levelShift);
                    evaluated.position = lerp(evaluated.position, 0.5f * (before.position + after.position), visible.geomorph);
                    evaluated.previousPosition =
                        lerp(evaluated.previousPosition, 0.5f * (before.previousPosition + after.previousPosition), visible.geomorph);
                    const float midpointWidth = 0.5f * (HairDecodePointWidthFraction(points[pointBase + ((vertex - 1u) << levelShift)]) +
                        HairDecodePointWidthFraction(points[pointBase + ((vertex + 1u) << levelShift)]));
                    widthFraction = lerp(widthFraction, midpointWidth, visible.geomorph);
                    restPosition = lerp(restPosition, 0.5f * (HairDecodePointPosition(cluster, points[pointBase + ((vertex - 1u) << levelShift)]) +
                        HairDecodePointPosition(cluster, points[pointBase + ((vertex + 1u) << levelShift)])), visible.geomorph);
                }
                if (!shadowView)
                {
                    HairMeasureVertex(measure, vertex, pointIndex, evaluated.position, evaluated.previousPosition, restPosition * follow.scale,
                        colliders);
                }

                HairPoolVertex poolVertex;
                poolVertex.position = evaluated.position;
                poolVertex.width = width * widthFraction * follow.scale;
                poolVertex.previousPosition = evaluated.previousPosition;
                poolVertex.previousWidth = width * widthFraction * previousFollow.scale;
                poolVertices[poolBase + vertex] = poolVertex;
                poolSegmentIds[poolBase + vertex] =
                    vertex < segmentCount ? HairPackSegmentId(visibleIndex, strandIndex, vertex) : HAIR_INVALID_INDEX;
            }
        }
        if (instance.coverSlot < min(instance.colliderListCount, HAIR_MAX_COLLIDERS_PER_INSTANCE) && (instance.coverFlags & HAIR_COVER_PHASES) != 0u)
        {
            HairCoverStrand(instance, visible.instanceIndex, poolBase, segmentCount, shadowView); // step S11e
        }
        if (!shadowView && (colliders.capsules || colliders.fields))
        {
            const int units = (int)clamp(measure.clearance / HAIR_SIM_METRIC_DISTANCE_UNIT, -2.0e9f, 2.0e9f);
            InterlockedMin(metrics[metricBase + HAIR_SIM_METRIC_STRAND_COLLIDER_DISTANCE], (uint)units + HAIR_SIM_METRIC_DISTANCE_BIAS);
            if (measure.inside != 0u)
            {
                InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_STRAND_INSIDE_VERTICES], measure.inside);
                InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_STRAND_INSIDE_STRANDS], 1u);
                InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_STRAND_INSIDE_DEPTH], (uint)min(measure.depth / HAIR_SIM_METRIC_DISTANCE_UNIT, 1.0e8f));
            }
        }
        if (!shadowView && !simulated.isGuide)
        {
            // Step S8b's measures of an interpolated strand, guided or skinned.
            InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_VERTEX_MOTION_SUM],
                (uint)min(measure.motion / (float)(segmentCount + 1u) / HAIR_SIM_METRIC_MOTION_UNIT, HAIR_SIM_METRIC_MOTION_CAP));
            InterlockedMax(metrics[metricBase + HAIR_SIM_METRIC_VERTEX_MOTION_MAX], asuint(measure.motionMax));
            const float lengthError = measure.restLength > 0.0f ? abs(measure.length / measure.restLength - 1.0f) : 0.0f;
            InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_LENGTH_ERROR_SUM], (uint)min(lengthError / HAIR_SIM_METRIC_LENGTH_UNIT, HAIR_SIM_METRIC_LENGTH_CAP));
            InterlockedMax(metrics[metricBase + HAIR_SIM_METRIC_LENGTH_ERROR_MAX], asuint(lengthError));
        }
        return;
    }

    for (vertex = 0u; vertex <= segmentCount; ++vertex)
    {
        const HairPackedPoint packed = points[pointBase + (vertex << levelShift)];
        float3 restPosition = HairDecodePointPosition(cluster, packed);
        float widthFraction = HairDecodePointWidthFraction(packed);
        if ((vertex & 1u) != 0u && visible.geomorph > 0.0f)
        {
            const HairPackedPoint before = points[pointBase + ((vertex - 1u) << levelShift)];
            const HairPackedPoint after = points[pointBase + ((vertex + 1u) << levelShift)];
            const float3 midpoint =
                0.5f * (HairDecodePointPosition(cluster, before) + HairDecodePointPosition(cluster, after));
            const float midpointWidth =
                0.5f * (HairDecodePointWidthFraction(before) + HairDecodePointWidthFraction(after));
            restPosition = lerp(restPosition, midpoint, visible.geomorph);
            widthFraction = lerp(widthFraction, midpointWidth, visible.geomorph);
        }

        HairPoolVertex evaluated;
        evaluated.position = HairFollowRoot(follow, restPosition);
        evaluated.width = width * widthFraction * follow.scale;
        evaluated.previousPosition = HairFollowRoot(previousFollow, restPosition);
        evaluated.previousWidth = width * widthFraction * previousFollow.scale;
        poolVertices[poolBase + vertex] = evaluated;
        poolSegmentIds[poolBase + vertex] =
            vertex < segmentCount ? HairPackSegmentId(visibleIndex, strandIndex, vertex) : HAIR_INVALID_INDEX;
    }
}

[shader("compute")]
[numthreads(64, 1, 1)] // HAIR_MAX_STRANDS_PER_CLUSTER: one thread per strand of a cluster
void HairEvaluateCS(uint3 groupId : SV_GroupID, uint strandIndex : SV_GroupIndex)
{
    HairEvaluate(groupId, strandIndex, false);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void HairEvaluatePgiCS(uint3 groupId : SV_GroupID, uint strandIndex : SV_GroupIndex)
{
    HairEvaluate(groupId, strandIndex, true);
}
