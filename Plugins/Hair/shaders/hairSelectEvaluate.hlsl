// Strand LOD selection and evaluation for the main view.
//
// HairSelectCS: one dispatch per groom instance, one thread per cluster. It frustum-tests the cluster, picks its detail
// level l, its drawn strand count and its drawn vertex level, appends it to the visible-cluster list and takes its range
// of the strand pool.
//
// HairEvaluateCS: one thread group per visible cluster, one thread per drawn strand. It writes the strand's drawn
// vertices into the pool in world space, for this frame and the previous one. A root's frame is worked out here
// (hairRootFrame.hlsli). Without simulation a strand follows its root rigidly. With it (HAIR_SIM_FLAG_ENABLED) a guide's vertices are its guide state, simulated or evaluated from its
// parents (hairGuideLevels.hlsl), and every other strand is skinned to its three guides.

#include "HairShaders/hairCommon.hlsli"

// HairSelectPass::Record and HairEvaluatePass::Record. The camera and the entities' rows are bound by name.
#define HAIR_INSTANCES UintRootConstant0        // StructuredBuffer<HairInstanceGPU>
#define HAIR_CLUSTERS UintRootConstant1         // StructuredBuffer<HairClusterHeader>
#define HAIR_AGGREGATES UintRootConstant2       // StructuredBuffer<HairClusterAggregate>, select only
#define HAIR_ROOT_BINDINGS UintRootConstant3    // StructuredBuffer<HairRootBinding>
// Evaluate only. Not 0: the shadow view's evaluation (hairShadow.hlsl). The visible-cluster list and the pool bound are
// then the shadow list and the shadow pool, counted by the shadow counters.
#define HAIR_EVALUATE_SHADOW UintRootConstant4
#define HAIR_FRAME_STATE UintRootConstant5      // StructuredBuffer<HairFrameGPU>
#define HAIR_COUNTERS UintRootConstant6         // RWStructuredBuffer<uint>
#define HAIR_VISIBLE_CLUSTERS UintRootConstant7 // RWStructuredBuffer<HairVisibleCluster> in select, read in evaluate
#define HAIR_INSTANCE_INDEX UintRootConstant8   // select only
#define HAIR_CLUSTER_SEEN UintRootConstant16    // RWStructuredBuffer<uint>, select only: the cluster state
#define HAIR_STRANDS UintRootConstant9          // StructuredBuffer<HairStrandRecord>, evaluate only
#define HAIR_POINTS UintRootConstant10          // StructuredBuffer<HairPackedPoint>, evaluate only
#define HAIR_POOL_VERTICES UintRootConstant11   // RWStructuredBuffer<HairPoolVertex>, evaluate only
#define HAIR_POOL_SEGMENT_IDS UintRootConstant12 // RWStructuredBuffer<uint>, evaluate only
#define HAIR_GUIDE_POINTS UintRootConstant13       // StructuredBuffer<HairGuidePoint>, evaluate only
#define HAIR_GUIDE_POINT_RANGES UintRootConstant14 // StructuredBuffer<HairGuidePointRange>, evaluate only
#define HAIR_SIM_METRICS UintRootConstant15        // RWStructuredBuffer<uint>, evaluate only
#define HAIR_COLLIDERS UintRootConstant17          // StructuredBuffer<HairColliderGPU>, evaluate only: the strand clearance metric
#define HAIR_GUIDE_FRAMES UintRootConstant18       // StructuredBuffer<float4>, evaluate only: the rod solver's material frames

#include "HairShaders/hairGuideSkin.hlsli"
#include "HairShaders/hairRootFrame.hlsli"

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
    InterlockedAdd(counters[HAIR_COUNTER_CLUSTERS_TESTED], 1u);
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

    if (HAIR_INSTANCE_INDEX < HAIR_COUNTER_INSTANCE_MASK_WORDS * 32u)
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
    const float widthDetail = detailLevel;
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
        clusterState[stateRow + HAIR_CLUSTER_STATE_SCALE] = asuint(scale);
        detailLevel = max(detailLevel * scale, frame.minDetail);
        if (!seen)
        {
            clusterFlags = 0u;
            InterlockedAdd(counters[HAIR_COUNTER_CLUSTERS_UNSEEN], 1u);
        }
        if (scale < 1.0f)
        {
            InterlockedAdd(counters[HAIR_COUNTER_CLUSTERS_REDUCED], 1u);
        }
    }
    if (frame.forceDetail > 0.0f)
    {
        detailLevel = min(frame.forceDetail, 1.0f);
    }
    const uint strandCount = HairLodStrandCountShared(detailLevel, cluster.strandCount, cluster.randomOffset);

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

    // Neither allocator gives anything back: once one is past its capacity, every later cluster is dropped too.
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
        if (strand.rod)
        {
            skinned = HairSkinToGuideFrames(strand.guideBases[guide], strand.guideSegmentCounts[guide], parameter, rigid, previousRigid,
                strand.follow, strand.previousFollow);
        }
        else
        {
            skinned = HairSkinToGuide(strand.guideBases[guide], strand.guideSegmentCounts[guide], parameter, rigid, previousRigid);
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

// A collider at this frame's pose, in world space.
struct HairWorldCapsule
{
    float3 a;
    float3 b;
    float radius;
};

// The instance's colliders at this frame's pose: they follow the attach bone when the instance has one, and the entity
// (as in hairSimulate.hlsl). Returns how many there are.
uint HairLoadColliders(HairInstanceGPU instance, PerObjectBuffer object, out HairWorldCapsule capsules[HAIR_MAX_COLLIDERS_PER_INSTANCE])
{
    float4x4 transform = object.model;
    if (instance.skinningInstanceSlot != HAIR_INVALID_INDEX && instance.attachBone != HAIR_INVALID_INDEX)
    {
        StructuredBuffer<SkinningInstanceGPUInfo> infos =
            ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SkeletonResources::SkinningInstanceInfo)];
        StructuredBuffer<HairRootSkinMatrix> bones =
            ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SkeletonResources::BoneTransforms)];
        const SkinningInstanceGPUInfo info = infos[instance.skinningInstanceSlot];
        if (instance.attachBone < info.boneCount)
        {
            transform = mul(bones[info.transformOffsetMatrices + instance.attachBone], object.model);
        }
    }
    StructuredBuffer<HairColliderGPU> colliders = ResourceDescriptorHeap[HAIR_COLLIDERS];
    const uint count = min(instance.colliderCount, HAIR_MAX_COLLIDERS_PER_INSTANCE);
    const float scale = HairModelScale(object.model);
    // `body` colliders follow the instance's body entity when it has one.
    float4x4 bodyTransform = transform;
    float bodyScale = scale;
    if (instance.bodyObjectIndex != HAIR_INVALID_INDEX)
    {
        StructuredBuffer<PerObjectBuffer> perObject = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerObjectBuffer)];
        bodyTransform = perObject[instance.bodyObjectIndex].model;
        bodyScale = HairModelScale(bodyTransform);
    }
    for (uint index = 0u; index < HAIR_MAX_COLLIDERS_PER_INSTANCE; ++index)
    {
        HairWorldCapsule capsule = (HairWorldCapsule)0;
        if (index < count)
        {
            const HairColliderGPU collider = colliders[instance.colliderBase + index];
            const bool body = collider.frame == HAIR_COLLIDER_FRAME_BODY;
            capsule.a = mul(float4(collider.a, 1.0f), body ? bodyTransform : transform).xyz;
            capsule.b = mul(float4(collider.b, 1.0f), body ? bodyTransform : transform).xyz;
            capsule.radius = collider.radius * (body ? bodyScale : scale);
        }
        capsules[index] = capsule;
    }
    return count;
}

// The smallest signed distance from a point to the colliders' surfaces.
float HairCollidersDistance(float3 position, HairWorldCapsule capsules[HAIR_MAX_COLLIDERS_PER_INSTANCE], uint count)
{
    float least = 1.0e6f;
    for (uint index = 0u; index < count; ++index)
    {
        float3 nearest;
        float parameter;
        least = min(least, HairCapsuleDistance(position, capsules[index].a, capsules[index].b, capsules[index].radius, nearest, parameter));
    }
    return least;
}

[shader("compute")]
[numthreads(64, 1, 1)] // HAIR_MAX_STRANDS_PER_CLUSTER: one thread per strand of a cluster
void HairEvaluateCS(uint3 groupId : SV_GroupID, uint strandIndex : SV_GroupIndex)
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
        simulated.isGuide = strand.rank < instance.guideCount;
        simulated.rod = (instance.simFlags & HAIR_SIM_FLAG_ROD) != 0u;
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
        // frame's pose, from the third stored point on (the first two are held on the root, as a guide's are).
        HairWorldCapsule clearanceColliders[HAIR_MAX_COLLIDERS_PER_INSTANCE];
        const uint clearanceCount = shadowView ? 0u : HairLoadColliders(instance, object, clearanceColliders);
        float clearance = 1.0e6f;
        uint insideVertices = 0u;

        for (vertex = 0u; vertex <= segmentCount; ++vertex)
        {
            const uint pointIndex = vertex << levelShift;
            HairEvaluatedPoint evaluated = HairEvaluateSimulatedPoint(simulated, pointIndex);
            float widthFraction = HairDecodePointWidthFraction(points[pointBase + pointIndex]);
            if (vertex == 0u)
            {
                // How far the evaluation left the root from its root frame; then the root goes exactly onto it. The
                // previous position stays the evaluated one: where the guides say the root was a frame ago, which is
                // not the previous root frame when the entity's frames did not follow one another (hairSimulate.hlsl).
                const uint metricBase = visible.instanceIndex * HAIR_SIM_METRIC_COUNT;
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
            }

            if (pointIndex >= 2u && clearanceCount != 0u)
            {
                const float vertexClearance = HairCollidersDistance(evaluated.position, clearanceColliders, clearanceCount);
                clearance = min(clearance, vertexClearance);
                insideVertices += vertexClearance < 0.0f ? 1u : 0u;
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
        if (clearanceCount != 0u)
        {
            const uint metricBase = visible.instanceIndex * HAIR_SIM_METRIC_COUNT;
            const int units = (int)clamp(clearance / HAIR_SIM_METRIC_DISTANCE_UNIT, -2.0e9f, 2.0e9f);
            InterlockedMin(metrics[metricBase + HAIR_SIM_METRIC_STRAND_COLLIDER_DISTANCE], (uint)units + HAIR_SIM_METRIC_DISTANCE_BIAS);
            if (insideVertices != 0u)
            {
                InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_STRAND_INSIDE_VERTICES], insideVertices);
                InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_STRAND_INSIDE_STRANDS], 1u);
            }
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
