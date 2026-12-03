// The simulate pass's frame of one guide up to its substeps (hairSimulate.hlsl): included as text in the body of HairSimulate and of
// the team kernel's HairTeamBegin (step S12d, hairSimulateTeam.hlsli), so both take the same arithmetic. Expects `groupId`,
// `groupIndex` and `solver`, and HAIR_SIM_LEAVE: how a thread whose guide takes no frame leaves (`return` in HairSimulate).
// Step S13a: the team kernel's copy (HAIR_SIM_TEAM_FRAME) leaves out what the CPU never gives it (HairRuntime.cpp's plan.team: no trace,
// physical drag or guide contacts): HAIR_SIM_UNLESS_TEAM(condition) is false there, so those paths are not in its code at all.
#ifdef HAIR_SIM_TEAM_FRAME
#define HAIR_SIM_UNLESS_TEAM(condition) false
#else
#define HAIR_SIM_UNLESS_TEAM(condition) (condition)
#endif
    const bool rod = solver == HAIR_SOLVER_ROD;
    const bool cosserat = solver == HAIR_SOLVER_COSSERAT;
    const bool framed = rod || cosserat; // the solver keeps material frames (Hair.GuideFrames)
    const bool fast = solver == HAIR_SOLVER_FAST; // step S17c: the fast solver takes pins, locked ties, covers and the rest test as the rod does
    StructuredBuffer<HairInstanceGPU> instances = ResourceDescriptorHeap[HAIR_INSTANCES];
    StructuredBuffer<HairSimGroup> simGroups = ResourceDescriptorHeap[HAIR_SIM_GROUPS];
    const HairSimGroup simGroup = simGroups[HAIR_SIM_GROUP_FIRST + HAIR_SIM_FAST_ROW];
    const uint instanceIndex = simGroup.instanceIndex;
    const HairInstanceGPU instance = instances[instanceIndex];
    // Step S11d: the instance's colliders into the group's memory (a barrier: before any thread returns).
    HairLoadGroupColliders(instance, groupIndex);
#ifdef HAIR_SIM_TEAM_FRAME
    const uint rank = HairTeamRank(instance, simGroup, groupIndex); // step S16c (team_order)
    const uint groupSlot = groupIndex;
    const uint groupGuides = simGroup.count;
#elif defined(HAIR_SIM_FAST_KERNEL)
    // Step S17h: HAIR_SIM_FAST_LANES_LOG2 (the dispatch's) lanes a guide, consecutive (hairSimulateShared.hlsli's g_FastLanes): the
    // dispatch has that many groups a HairSimGroup row (HAIR_SIM_FAST_ROW), each with 64 >> log2 of the row's guides.
    g_FastLanes = 1u << HAIR_SIM_FAST_LANES_LOG2;
    g_FastSub = groupIndex & (g_FastLanes - 1u);
    const uint groupSlot = (HAIR_SIM_FAST_PART << (6u - HAIR_SIM_FAST_LANES_LOG2)) + (groupIndex >> HAIR_SIM_FAST_LANES_LOG2);
    const uint groupGuides = simGroup.count;
    const uint rank = simGroup.firstRank + groupSlot;
#else
    const uint rank = simGroup.firstRank + groupIndex;
    const uint groupSlot = groupIndex;
    const uint groupGuides = simGroup.count;
#endif
    if ((instance.simFlags & HAIR_SIM_FLAG_ENABLED) == 0u || instance.guidePointBase == HAIR_INVALID_INDEX ||
        groupSlot >= groupGuides || rank >= instance.guideCount)
    {
        HAIR_SIM_LEAVE;
    }
    // Step S11c: a guide asleep that stays asleep is done here (HairRestGuide). The others are counted (a group is one instance's).
    // (Step S17c: the fast solver's guides too.)
    if ((rod || fast) && HAIR_SIM_REST_INLINE != 0u)
    {
        if (!HairRestGuide(instanceIndex, rank, fast))
        {
            HAIR_SIM_LEAVE;
        }
        const uint activeLanes = WaveActiveCountBits(HAIR_LANE_LEAD);
        if (WaveIsFirstLane())
        {
            RWStructuredBuffer<uint> activeMetrics = ResourceDescriptorHeap[HAIR_SIM_METRICS];
            InterlockedAdd(activeMetrics[instanceIndex * HAIR_SIM_METRIC_COUNT + HAIR_SIM_METRIC_ACTIVE_GUIDES], activeLanes);
        }
    }

    // Whether this guide is simulated this frame: the level asks for it, or it was simulated and is being demoted.
    StructuredBuffer<HairGuideBinding> guideBindings = ResourceDescriptorHeap[HAIR_GUIDE_BINDINGS];
    StructuredBuffer<HairGuidePointRange> guidePointRanges = ResourceDescriptorHeap[HAIR_GUIDE_POINT_RANGES];
    RWStructuredBuffer<HairGuidePoint> guidePoints = ResourceDescriptorHeap[HAIR_GUIDE_POINTS];
    const HairGuideBinding binding = guideBindings[instance.guideBase + rank];
    const HairGuidePointRange range = guidePointRanges[instance.guideBase + rank];
    const uint pointCount = range.count;
    const uint base = instance.guidePointBase + range.offset;
    // Step S9: the solver's scratch rows are lent for the frame (HairInstanceGPU::simScratchBase); an instance of the far tier
    // (the fast solver) may have none (step S17d2: its bend solve then takes the sweep). The fast solver keeps the frames of an instance whose rows
    // have them (HAIR_SIM_FLAG_ROD: the frame's solver keeps frames, and the far tier carries them).
    if (framed && instance.simScratchBase == HAIR_INVALID_INDEX)
    {
        HAIR_SIM_LEAVE;
    }
    g_HairScratchShift = instance.simScratchBase - instance.guidePointBase;
    const bool keepsFrames = framed || (instance.simFlags & HAIR_SIM_FLAG_ROD) != 0u;
    const bool wanted = HairGuideIsSimulated(instance, binding);
    // The rows of an instance that starts hold nothing, or the shape it was left in.
    const bool instanceReset = (instance.simFlags & HAIR_SIM_FLAG_RESET) != 0u;
    const uint storedState = guidePoints[base].guideState;
    const bool keepShape = instanceReset && (instance.simFlags & HAIR_SIM_FLAG_KEEP_SHAPE) != 0u &&
        (storedState & HAIR_GUIDE_STATE_SIMULATED) != 0u;
    uint guideState = instanceReset ? 0u : storedState;
    float guideBlend = guidePoints[base].guideBlend;
    if (!wanted && (guideState & HAIR_GUIDE_STATE_SIMULATED) == 0u)
    {
        if (instanceReset)
        {
            guidePoints[base].guideState = 0u;
        }
        HAIR_SIM_LEAVE;
    }

    StructuredBuffer<HairClusterHeader> clusters = ResourceDescriptorHeap[HAIR_CLUSTERS];
    StructuredBuffer<HairStrandRecord> strands = ResourceDescriptorHeap[HAIR_STRANDS];
    StructuredBuffer<HairRootBinding> rootBindings = ResourceDescriptorHeap[HAIR_ROOT_BINDINGS];
    StructuredBuffer<HairPackedPoint> points = ResourceDescriptorHeap[HAIR_POINTS];
    StructuredBuffer<uint> guideStrandIndices = ResourceDescriptorHeap[HAIR_GUIDE_STRAND_INDICES];
    StructuredBuffer<HairSimFrameGPU> simFrame = ResourceDescriptorHeap[HAIR_SIM_FRAME];
    StructuredBuffer<PerObjectBuffer> perObject = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerObjectBuffer)];
    RWStructuredBuffer<uint> metrics = ResourceDescriptorHeap[HAIR_SIM_METRICS];

    const HairSimFrameGPU sim = simFrame[0];
    // Stage 4 M1: the drag in the rod solve's mass (hairRod.hlsli's HairRodSolveWeight), with the physical drag only.
    g_HairDragInSolve = rod && HAIR_SIM_UNLESS_TEAM(sim.dragModel == HAIR_DRAG_MODEL_PHYSICAL) && (sim.airFlags & HAIR_SIM_AIR_DRAG_IN_SOLVE) != 0u;
    g_HairFieldFaces = rod && (sim.testFlags & HAIR_SIM_TEST_FIELD_FACES) != 0u; // step S10e
    const uint strandRow = guideStrandIndices[instance.guideBase + rank];
    const HairStrandRecord strand = strands[instance.strandBase + strandRow];
    const HairClusterHeader cluster = clusters[instance.clusterBase + strand.clusterIndex];
    // A guide's rest points are its own rows (Hair.GuideRestPoints, step S4f), parallel to its rod rest rows.
    StructuredBuffer<float4> guideRest = ResourceDescriptorHeap[HAIR_GUIDE_REST_POINTS];
    const uint restRow = instance.guideRestBase + range.offset;
    const uint restBase = restRow;

    // The trace (hair.trace): whether this guide is the one Hair.SimTrace follows, and how far it has got.
    RWStructuredBuffer<uint> simTrace = ResourceDescriptorHeap[HAIR_SIM_TRACE];
    bool tracing = false;
    uint traceCursor = 0u;
    uint traceCapacity = 0u;
    if (HAIR_SIM_UNLESS_TEAM(sim.traceMode != HAIR_SIM_TRACE_MODE_OFF))
    {
        tracing = simTrace[0] == HAIR_SIM_TRACE_STATE_TRACING && simTrace[1] == instanceIndex && simTrace[2] == rank &&
            (simTrace[3] == 0u || simTrace[3] == pointCount);
        traceCursor = simTrace[4];
        traceCapacity = (HAIR_SIM_TRACE_ROWS - HAIR_SIM_TRACE_HEADER_ROWS) / (HAIR_SIM_TRACE_POINT_ROWS * max(pointCount, 1u));
    }

    const HairRootBinding rootBinding = rootBindings[instance.strandBase + strandRow];
    StructuredBuffer<HairSimPreviousRow> simPrevious = ResourceDescriptorHeap[HAIR_SIM_PREVIOUS];
    const PerObjectBuffer object = HairSimPreviousModel(perObject[instance.perObjectIndex], simPrevious[instanceIndex]);
    const HairRootFramePair rootFrame = HairMakeRootFramePair(instance, rootBinding, object, sim.frameNumber);
    const float scale = HairModelScale(object.model);
    const HairRootFollow follow = HairMakeRootFollow(rootBinding, rootFrame.current, scale);
    const HairRootFollow previousFollow = HairMakeRootFollow(rootBinding, rootFrame.previous, HairModelScale(object.prevModel));
    // Step S7: the guide's pins and ties (the rod solver's; steps S17c, S17g: and the fast solver's).
    HairRigGuide rig = (HairRigGuide)0;
    rig.tie = HAIR_INVALID_INDEX;
    rig.tiePoint = HAIR_INVALID_INDEX;
    rig.clampFirst = HAIR_INVALID_INDEX;
    if (rod || fast)
    {
        rig = HairLoadRigGuide(instance, rank);
    }
    // A bundle's rod collides at its radius past the margin.
    const float collisionMargin = sim.collisionMargin + rig.radius * scale;

    // A root that jumped is a teleport: the guide starts again from its rest pose.
    const bool reset = instanceReset ||
        distance(rootFrame.current.position, rootFrame.previous.position) > sim.teleportDistance;
#ifndef HAIR_SIM_TEAM_FRAME
    // Step S17i: a released sliding tie whose point had slid gives the slide back first (HairTieGiveBack): the guide keeps the tie's
    // pins, its tie point going back along the axis, until its slide (row 0's scratch0) is 0. (The team kernel takes no ties; a field
    // for this in HairRigGuide permuted the split kernels' phis.)
    bool tieGiving = false;
    if ((rod || fast) && !reset && rig.tie != HAIR_INVALID_INDEX && rig.tiePoint == HAIR_INVALID_INDEX && guidePoints[base].scratch0 != 0.0f)
    {
        HairInstanceGPU tied = instance;
        tied.tieReleased &= ~(1u << rig.tie);
        const HairRigGuide held = HairLoadRigGuide(tied, rank);
        if (held.sliding)
        {
            rig = held;
            tieGiving = true;
        }
    }
#endif

    // The guide's blend state for this frame. A blend that turns round keeps its pull.
    const bool promoted = !reset && (guideState & HAIR_GUIDE_STATE_SIMULATED) == 0u;
    if (reset)
    {
        if (!wanted || (instanceReset && (instance.simFlags & HAIR_SIM_FLAG_KEEP_SHAPE) != 0u && !keepShape))
        {
            // A teleport in a demotion ends it: the guide-level pass puts the guide on what its parents give it. So it
            // does a guide the solver did not own when its instance was left: the level asks for it now, and it is
            // promoted from that in the next frame, like any other.
            guidePoints[base].guideState = 0u;
            HAIR_SIM_LEAVE;
        }
        guideState = HAIR_GUIDE_STATE_SIMULATED;
        guideBlend = 0.0f;
    }
    else if (promoted)
    {
        guideState = HAIR_GUIDE_STATE_SIMULATED | HAIR_GUIDE_STATE_CHANGED |
            (sim.promoteSeconds > 0.0f ? HAIR_GUIDE_STATE_PROMOTING : 0u);
        guideBlend = 0.0f;
    }
    else
    {
        const float frameSeconds = sim.stepSeconds * (float)sim.stepCount;
        guideState &= ~HAIR_GUIDE_STATE_CHANGED;
        if (wanted && (guideState & HAIR_GUIDE_STATE_DEMOTING) != 0u)
        {
            guideBlend = HairGuideBlendMirror(guideBlend, sim.demoteSeconds, sim.promoteSeconds);
            guideState = HAIR_GUIDE_STATE_SIMULATED | (sim.promoteSeconds > 0.0f ? HAIR_GUIDE_STATE_PROMOTING : 0u);
        }
        else if (!wanted && (guideState & HAIR_GUIDE_STATE_PROMOTING) != 0u)
        {
            guideBlend = HairGuideBlendMirror(guideBlend, sim.promoteSeconds, sim.demoteSeconds);
            guideState = HAIR_GUIDE_STATE_SIMULATED | HAIR_GUIDE_STATE_DEMOTING;
        }
        else if (!wanted && (guideState & HAIR_GUIDE_STATE_DEMOTING) == 0u)
        {
            guideState |= HAIR_GUIDE_STATE_DEMOTING;
            guideBlend = 0.0f;
        }
        else if ((guideState & (HAIR_GUIDE_STATE_PROMOTING | HAIR_GUIDE_STATE_DEMOTING)) != 0u)
        {
            guideBlend += frameSeconds;
            if ((guideState & HAIR_GUIDE_STATE_PROMOTING) != 0u && guideBlend >= sim.promoteSeconds)
            {
                guideState &= ~HAIR_GUIDE_STATE_PROMOTING;
            }
        }
    }

    // The collective grid (step S5): each point's velocity changes once, before the substeps (HairGridGather,
    // hairSimulateShared.hlsli).
    uint gridPoints = 0u;
    float gridPicSum = 0.0f;
    float gridPressureSum = 0.0f;
    if (!reset && (sim.gridPicShare > 0.0f || sim.gridPressureStep > 0.0f) && instance.gridResolution != 0u && sim.stepCount != 0u &&
        pointCount >= 3u && pointCount <= HAIR_MAX_GUIDE_SEGMENTS + 1u)
    {
        StructuredBuffer<HairGridStateGPU> gridStates = ResourceDescriptorHeap[HAIR_GRID_STATE];
        const HairGridStateGPU gridState = gridStates[instanceIndex];
        if (gridState.frame == sim.frameNumber && gridState.cellBase == instance.gridCellBase &&
            gridState.resolution == instance.gridResolution)
        {
            StructuredBuffer<uint> grid = ResourceDescriptorHeap[HAIR_SIM_GRID];
            const float3 reference = HairGridReferenceVelocity(object.model, object.prevModel, sim.gridFrameSeconds);
            float unused = 0.0f;
#ifdef HAIR_SIM_TEAM_FRAME
            if (t_preGathered)
            {
                // Step S16b: worked out by the group's threads before the frame's start (HairTeamPreGather, hairSimulateTeam.hlsli).
                RWStructuredBuffer<float4> gatherScratch = ResourceDescriptorHeap[HAIR_SIM_SCRATCH];
                const float gatherSeconds = guidePoints[base + 2u].solverSeconds;
                for (uint gatherPoint = 2u; gatherPoint < pointCount; ++gatherPoint)
                {
                    const uint gatherRow = HairRodScratchSlot(base + gatherPoint);
                    const float4 gathered = gatherScratch[gatherRow];
                    gridPicSum += gathered.w;
                    gridPressureSum += gatherScratch[gatherRow + 1u].x;
                    if (any(gathered.xyz != 0.0f))
                    {
                        guidePoints[base + gatherPoint].solverPrevious -= gathered.xyz * gatherSeconds;
                    }
                }
            }
            else
#endif
            HairGridGather(guidePoints, guideRest, grid, instance, gridState, sim, reference, base, restBase, pointCount, true, gridPicSum,
                gridPressureSum, unused);
            gridPoints = pointCount - 2u;
        }
    }

    // Stage 4 M1 (docs/hair.md, "Volumetric wind and shielding (M1)"), with the physical drag: the air each point sees this frame.
    // Inside the groom the air among the fibres moves with the hair about it, and the free air's velocity relative to that
    // reaches a point by the share the grid's air pass marched to its cell, its transmittance T: u = v + T (u_free - v), v the
    // hair's local mean velocity. Both are gathered trilinearly once, from the rows as the frame starts: v from the grid's mass
    // and momentum (the point's own guide included: the air in a cell moves with all the hair in it), T from Hair.GridAir (the
    // root mean square of the corners). An
    // instance without a grid this frame (the far tier) takes its entity's velocity and its asset's measured mean
    // transmittance (HairInstanceGPU::airFarTransmittance). Kept in each point's HAIR_ROD_SCRATCH_AIR row for the substeps.
    // Stage 4 M2 (docs/hair.md, "Local airflow (M2)"): an instance with a local air field (the near tier, hair.medium airflow)
    // reads its velocity instead, by airFieldWeight (ramped as it enters or leaves the field): air = (1 - w) (v + T (u_free - v))
    // + w u_field, kept as the same row (velocity r, transmittance t) so that the substeps' arithmetic is unchanged. The field's
    // air is the air at the fibres: the exchange that made it took the momentum the hair takes from it, so no transmittance
    // applies on top (the hair's own implicit drag toward it takes what the field's air lost, HairAirExchangeShare).
    const HairAirSource airSource = HairMakeAirSource(sim, HAIR_WIND_FRAME, instanceIndex);
    const bool physicalDrag = HAIR_SIM_UNLESS_TEAM(sim.dragModel == HAIR_DRAG_MODEL_PHYSICAL);
    // Step S17f: the fast solver's too, where it has scratch rows (its lend's HAIR_ROD_SCRATCH_AIR and _POROUS rows: its bend takes the
    // first four); one without them takes the free air. Only in the fast solver's kernel (HAIR_SIM_FAST_KERNEL, its pipeline's
    // define): the entries share this body, and the expression, folded to `framed` in the others, still reshaped the rod kernel's
    // control flow (docs/hair.md, Traps).
#ifdef HAIR_SIM_FAST_KERNEL
    const bool airSolver = framed || (fast && instance.simScratchBase != HAIR_INVALID_INDEX);
#else
    const bool airSolver = framed;
#endif
    const bool shielded = airSolver && physicalDrag && sim.airShieldScale > 0.0f;
    const bool fieldAir = airSolver && physicalDrag && (instance.airFieldFlags & HAIR_AIR_FIELD_LIVE) != 0u && instance.airFieldWeight > 0.0f;
    const bool airRows = airSolver && physicalDrag && (shielded || g_HairDragInSolve || fieldAir);
    uint fieldPoints = 0u;
    float fieldRelativeMax = 0.0f; // m/s: the fastest air relative to a point, for sleep
    uint airPoints = 0u;
    float airSum = 0.0f;
    float airSquares = 0.0f;
    uint leewardPoints = 0u;
    float leewardSum = 0.0f;
    uint innerPoints = 0u;
    float innerForce = 0.0f;
    float outerForce = 0.0f;
    float airTaken = 0.0f; // N, along the free relative flow (a measure)
    // Stage 4 M3: the porous coupling for the guides that read the local air field (HAIR_ROD_SCRATCH_POROUS).
    const bool porousAir = fieldAir && (sim.airFlags & HAIR_SIM_AIR_POROUS) != 0u;
    float airTakenSteps = 0.0f; // N s: the drag's momentum along each point's free relative flow over the substeps (a measure)
    if (airRows && pointCount >= 3u && pointCount <= HAIR_MAX_GUIDE_SEGMENTS + 1u)
    {
        RWStructuredBuffer<float4> airScratch = ResourceDescriptorHeap[HAIR_SIM_SCRATCH];
        const float3 reference = HairGridReferenceVelocity(object.model, object.prevModel, sim.gridFrameSeconds);
        HairGridStateGPU gridState = (HairGridStateGPU)0;
        bool gridded = false;
        if ((shielded || fieldAir) && !reset && instance.gridResolution != 0u)
        {
            StructuredBuffer<HairGridStateGPU> gridStates = ResourceDescriptorHeap[HAIR_GRID_STATE];
            gridState = gridStates[instanceIndex];
            gridded = gridState.frame == sim.frameNumber && gridState.cellBase == instance.gridCellBase && gridState.resolution == instance.gridResolution;
        }
        StructuredBuffer<uint> airGrid = ResourceDescriptorHeap[HAIR_SIM_GRID];
        StructuredBuffer<float> gridAir = ResourceDescriptorHeap[HAIR_GRID_AIR];
        const float3 centre = mul(float4(instance.gridCentre, 1.0f), object.model).xyz;
        const float frameTime = sim.time + sim.stepSeconds * (float)sim.stepCount;
        for (uint j = 2u; j < pointCount; ++j)
        {
            const HairGuidePoint state = guidePoints[base + j];
            float3 hairVelocity = shielded ? reference : float3(0.0f, 0.0f, 0.0f);
            float transmittance = shielded ? instance.airFarTransmittance : 1.0f;
            if (gridded && !shielded)
            {
                hairVelocity = float3(0.0f, 0.0f, 0.0f);
                transmittance = 1.0f; // M1's air without shielding: the free air
            }
            else if (gridded)
            {
                const HairGridPlace place = HairGridPlaceOf(state.position, gridState.origin, instance.gridVoxel);
                float mass = 0.0f;
                float3 momentum = float3(0.0f, 0.0f, 0.0f);
                float shade = 0.0f;
                float weights = 0.0f;
                for (uint corner = 0u; corner < 8u; ++corner)
                {
                    const uint cell = HairGridCornerCell(place.base.x, place.base.y, place.base.z, corner, instance.gridResolution);
                    if (cell == HAIR_INVALID_INDEX)
                    {
                        continue;
                    }
                    const float weight = HairVolumeCornerWeight(place.fraction.x, place.fraction.y, place.fraction.z, corner);
                    const uint row = (instance.gridCellBase + cell) * HAIR_GRID_CHANNELS;
                    mass += weight * (float)asint(airGrid[row + HAIR_GRID_MASS]);
                    momentum += weight * float3((float)asint(airGrid[row + HAIR_GRID_MOMENTUM]), (float)asint(airGrid[row + HAIR_GRID_MOMENTUM + 1u]),
                        (float)asint(airGrid[row + HAIR_GRID_MOMENTUM + 2u]));
                    const float cellShade = gridAir[instance.gridCellBase + cell];
                    shade += weight * cellShade * cellShade;
                    weights += weight;
                }
                if (mass > 0.0f)
                {
                    hairVelocity = momentum * (HAIR_GRID_VELOCITY_UNIT / mass) + reference;
                }
                // The root mean square of the corners' and not their mean: a point takes the corners' drag, which goes as T^2 in
                // the form-drag range, so its fibres take what the cells' fibres took (the mean of T loses up to half of it
                // where neighbouring cells differ, as they do across the few millimetres of hair that stop the air).
                transmittance = weights > 0.0f ? saturate(sqrt(shade / weights)) : 1.0f;
            }
            if (gridded)
            {
                // Stage 4 M2: the field's air, blended with M1's by the instance's weight (above). metricShade is the share of
                // the free air's velocity relative to the hair about the point that reaches it, for M1's measures.
                const float3 freeNow = HairAirVelocity(sim, airSource, state.position, frameTime, 1.0f);
                const float3 meanHair = hairVelocity;
                float metricShade = transmittance;
                if (fieldAir)
                {
                    const float3 field = HairAirFieldVelocity(airGrid, instance.gridCellBase, gridState.airOrigin, instance.gridVoxel,
                        instance.gridResolution, state.position, freeNow);
                    const float w = saturate(instance.airFieldWeight);
                    const float t = (1.0f - w) * transmittance;
                    hairVelocity = ((1.0f - w) * (1.0f - transmittance) * meanHair + w * field) / max(1.0f - t, 1.0e-6f);
                    transmittance = t;
                    const float3 seen = hairVelocity + t * (freeNow - hairVelocity);
                    const float3 flowFree = freeNow - meanHair;
                    const float flowSquared = dot(flowFree, flowFree);
                    metricShade = flowSquared > 1.0e-8f ? saturate(dot(seen - meanHair, flowFree) / flowSquared) : 1.0f;
                    const float3 pointVelocity = state.solverSeconds > 0.0f ? (state.position - state.solverPrevious) / state.solverSeconds : float3(0.0f, 0.0f, 0.0f);
                    fieldRelativeMax = max(fieldRelativeMax, length(seen - pointVelocity));
                    ++fieldPoints;
                    if (porousAir)
                    {
                        // Stage 4 M3: the fibre volume fraction about the point (the grid's fibre volume, trilinear; a unit is
                        // 1 / gridMassScale metres of fibre of diameter (rho_f d / mu) nu), times the field's weight so that the
                        // array's drag fades in and out with the field, and the free relative flow's direction for the measure.
                        const HairGridPlace fibrePlace = HairGridPlaceOf(state.position, gridState.origin, instance.gridVoxel);
                        float volume = 0.0f;
                        for (uint corner = 0u; corner < 8u; ++corner)
                        {
                            const uint cell = HairGridCornerCell(fibrePlace.base.x, fibrePlace.base.y, fibrePlace.base.z, corner, instance.gridResolution);
                            if (cell != HAIR_INVALID_INDEX)
                            {
                                volume += HairVolumeCornerWeight(fibrePlace.fraction.x, fibrePlace.fraction.y, fibrePlace.fraction.z, corner) *
                                    (float)max(asint(airGrid[(instance.gridCellBase + cell) * HAIR_GRID_CHANNELS + HAIR_GRID_FIBRE_VOLUME]), 0);
                            }
                        }
                        const float diameter = instance.dragReynoldsPerSpeed * sim.airKinematicViscosity;
                        const float fraction = volume * scale * 0.78539816f * diameter * diameter /
                            max(instance.gridMassScale * instance.gridVoxel * instance.gridVoxel * instance.gridVoxel, 1.0e-30f);
                        const float flowLength = sqrt(flowSquared);
                        airScratch[HairRodScratchSlot(base + j) + HAIR_ROD_SCRATCH_POROUS] =
                            float4(fraction * w, flowLength > 1.0e-4f ? flowFree / flowLength : float3(0.0f, 0.0f, 0.0f));
                    }
                }
                // The measures: where the air reaches, downwind of the groom's centre (behind the head) or not, and the drag on
                // inner and outer points (per unit mass, as on a fibre across the flow, at the point's last velocity).
                const float3 free = freeNow;
                const float3 velocity = state.solverSeconds > 0.0f ? (state.position - state.solverPrevious) / state.solverSeconds : float3(0.0f, 0.0f, 0.0f);
                const float3 relative = hairVelocity + transmittance * (free - hairVelocity) - velocity;
                const float speed = length(relative);
                StructuredBuffer<HairGuideRodRest> exposureRests = ResourceDescriptorHeap[HAIR_GUIDE_ROD_REST];
                const float exposure = (sim.airFlags & HAIR_SIM_AIR_GUIDE_EXPOSURE) != 0u ? HairRodRestExposure(exposureRests[restRow + j].mass) : instance.dragExposure;
                const float force = HairDragRateAcross(speed, instance.dragViscousRate * exposure, instance.dragReynoldsPerSpeed) * speed;
                // The point's mass: the fibre it stands for (metres, groom space) times the fibre's mass per length,
                // rho_f nu / viscousRate (mu / (mu / lambda)), at the entity's scale.
                const float3 flow = free - meanHair;
                const float flowSpeed = length(flow);
                if (flowSpeed > 1.0e-4f && speed > 0.0f)
                {
                    airTaken += guideRest[restBase + j].w * scale * sim.airDensity * sim.airKinematicViscosity / max(instance.dragViscousRate, 1.0e-12f) *
                        force * dot(relative / speed, flow / flowSpeed);
                }
                ++airPoints;
                airSum += metricShade;
                airSquares += metricShade * metricShade;
                if (dot(state.position - centre, free - reference) > 0.0f)
                {
                    ++leewardPoints;
                    leewardSum += metricShade;
                }
                if (metricShade < 0.5f)
                {
                    ++innerPoints;
                    innerForce += force;
                }
                else
                {
                    outerForce += force;
                }
            }
            if (porousAir && !gridded)
            {
                airScratch[HairRodScratchSlot(base + j) + HAIR_ROD_SCRATCH_POROUS] = float4(0.0f, 0.0f, 0.0f, 0.0f); // stage 4 M3: no fibres known
            }
            airScratch[HairRodScratchSlot(base + j) + HAIR_ROD_SCRATCH_AIR] = HairRodPackAir(hairVelocity, transmittance, 1.0f);
        }
    }

    // The frame the renderer calls previous is not always the one this guide was last simulated in: the entity's row
    // comes from a published version of the scene, and a frame can bind the version of the frame before again, or skip
    // one. So the root starts each frame from where the simulation left it, and `rootShift` is how far that is from the
    // previous root frame: the previous pose of everything else that follows the entity is moved by it too.
    float3 rootShift = float3(0.0f, 0.0f, 0.0f);
    float3 rootMove = float3(0.0f, 0.0f, 0.0f); // how far the root goes this frame
    float fastest = 0.0f;                       // the guide's fastest point, m/s
    float restChords = 0.0f;                    // the rest chords' sum (groom space): the rod's material length (step S4f)
    float3 restBefore = float3(0.0f, 0.0f, 0.0f);
    // Whether time passes this frame. A frame whose time has not filled a step yet takes none, and the hair then goes
    // with its root as it is: every point moves as the root does.
    const bool advance = sim.stepCount != 0u;
    uint pointIndex;
    for (pointIndex = 0u; pointIndex < pointCount; ++pointIndex)
    {
        const float3 rest = guideRest[restBase + pointIndex].xyz;
        restChords += pointIndex > 0u ? distance(rest, restBefore) : 0.0f;
        restBefore = rest;
        HairGuidePoint state = guidePoints[base + pointIndex];
        // The shape the instance was left in, as each point's offset from the rigid pose it had then.
        const float3 keptOffset = keepShape ? state.position - state.rigid : float3(0.0f, 0.0f, 0.0f);
        state.rigid = HairFollowRoot(follow, rest);
        state.previousRigid = HairFollowRoot(previousFollow, rest);
        if (pointIndex == 0u)
        {
            state.guideState = guideState;
            state.guideBlend = guideBlend;
        }
        else if (pointIndex == 1u)
        {
            // A guide that goes on from the state its rows hold must find them written for this instance in the frame
            // before: counted when not. Then the stamp of this frame, which the passes that read the guide check.
            if (HAIR_LANE_LEAD && !reset && state.guideState != HAIR_GUIDE_STAMP(instanceIndex, sim.frameNumber - 1u))
            {
                InterlockedAdd(metrics[instanceIndex * HAIR_SIM_METRIC_COUNT + HAIR_SIM_METRIC_STALE_GUIDES], 1u);
            }
            state.guideState = HAIR_GUIDE_STAMP(instanceIndex, sim.frameNumber);
        }
        if (reset)
        {
            state.position = state.rigid + keptOffset;
            state.solverPrevious = state.position;
            state.previousPosition = state.previousRigid + keptOffset;
            state.solverSeconds = 0.0f;
        }
        else
        {
            state.previousPosition = state.position;
            if (pointIndex == 0u)
            {
                rootShift = state.position - state.previousRigid;
                rootMove = state.rigid - state.position;
            }
            else if (pointIndex > 1u)
            {
                if (state.solverSeconds > 0.0f)
                {
                    fastest = max(fastest, distance(state.position, state.solverPrevious) / state.solverSeconds);
                }
                if (!advance)
                {
                    state.position += rootMove;
                    state.solverPrevious += rootMove;
                }
            }
        }
        guidePoints[base + pointIndex] = state;
    }

    // The instance's own transform: its attach bone's when it has one, and the entity's. Its roots' pose path (step S4d: the pins,
    // the shape pull's goal) follows it, as its own colliders do (the collider pass put those in the world from the same transforms).
    float4x4 colliderTransform = object.model;
    float4x4 previousColliderTransform = object.prevModel;
    if (instance.skinningInstanceSlot != HAIR_INVALID_INDEX && instance.attachBone != HAIR_INVALID_INDEX)
    {
        StructuredBuffer<SkinningInstanceGPUInfo> infos =
            ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SkeletonResources::SkinningInstanceInfo)];
        StructuredBuffer<HairSkinMatrix> bones =
            ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SkeletonResources::BoneTransforms)];
        const SkinningInstanceGPUInfo info = infos[instance.skinningInstanceSlot];
        if (instance.attachBone < info.boneCount)
        {
            colliderTransform = mul(bones[info.transformOffsetMatrices + instance.attachBone], object.model);
            previousColliderTransform = mul(bones[info.previousTransformOffsetMatrices + instance.attachBone], object.prevModel);
        }
    }
    // The rigid pose within the frame (step S4d's pose path; since step S4e the only path): the head's, from the frame's previous
    // pose (the root shift on it) to this one, interpolated at every substep and not the chord of every point it moves: the pins
    // and the shape pull's goal take it, and every collider takes its own transform's (HairColliderEnds). A frame whose transform
    // does not turn keeps the chord, which is then the same path.
    HairRodPose headStart = HairPoseOf(previousColliderTransform, rootShift);
    HairRodPose headEnd = HairPoseOf(colliderTransform, float3(0.0f, 0.0f, 0.0f));
    const bool headPosed = any((float3x3)colliderTransform != (float3x3)previousColliderTransform);
    // Step S11d: the guide's colliders are its group's (its instance's list, HairLoadGroupColliders). An own collider starts the
    // frame at the guide's root shift. While none of them moved, turned or was placed (`collidersStill`) the broad phase cannot
    // change whether the guide sleeps, and a guide asleep needs no mask: it is then taken only for an awake guide.
    g_HairColliderShift = rootShift;
    g_HairColliderShiftLength = length(rootShift);
    const uint colliderCount = min(instance.colliderListCount, HAIR_MAX_COLLIDERS_PER_INSTANCE);
    const uint solidColliders = HairSolidColliderMask(instance);
    const bool collidersStill = (gs_HairColliderFlags & HAIR_GROUP_COLLIDER_DISTURBING) == 0u &&
        !(any(rootShift != 0.0f) && (gs_HairColliderFlags & HAIR_GROUP_COLLIDER_OWN) != 0u);
    uint colliderIndex;

    // Step S11e, covering hair (docs/hair.md, "Covering hair (helmets, hats)"; hair.cover): a cover pins the guide's points under a
    // helmet or a hat, kept in the instance's mask (Hair.CoverPins, a guide's uint2 by rank, over S7's pins and S11a's covered points).
    // In the equip each frame adds the guide's first run of points (from 2) that lie, as the frame starts, above the rim within the
    // capture region of the covering collider where it ends the frame (HairCoverCaptures: a helmet put on at once is captured where it
    // lands; with the band under the rim its lip lands on); then the mask is fixed until the cover ends. Pinned
    // points are kinematic (rig.pins): where the frame takes them is HairCoverPinEnd's, below.
    uint2 coverPins = uint2(0u, 0u);
    // (The release needs no collider: its pins go with the head.)
    const uint coverPhase = (rod || fast) && pointCount >= 3u && instance.coverPinBase != HAIR_INVALID_INDEX &&
        (instance.coverSlot < colliderCount || (instance.coverFlags & HAIR_COVER_RELEASE) != 0u) ? instance.coverFlags & HAIR_COVER_PHASES : 0u;
    HairRodPose coverStart = (HairRodPose)0;
    HairRodPose coverEnd = (HairRodPose)0;
    bool coverPosed = false;
    bool coverMoved = false;
    if (coverPhase != 0u && !reset)
    {
        if (instance.coverSlot < colliderCount)
        {
            const HairColliderMotion cover = HairColliderOf(instance.coverSlot);
            coverStart = cover.start;
            coverEnd = cover.end;
            coverPosed = cover.posed != 0u;
            coverMoved = (HairGroupColliderFlags(instance.coverSlot) & HAIR_GROUP_COLLIDER_DISTURBING) != 0u ||
                ((HairGroupColliderFlags(instance.coverSlot) & HAIR_GROUP_COLLIDER_OWN) != 0u && any(rootShift != 0.0f));
        }
        RWStructuredBuffer<uint2> coverMasks = ResourceDescriptorHeap[HAIR_COVER_PINS];
        const uint coverRow = instance.coverPinBase + rank;
        uint2 mask = (instance.coverFlags & HAIR_COVER_START) != 0u ? uint2(0u, 0u) : coverMasks[coverRow];
        if (coverPhase == HAIR_COVER_EQUIP)
        {
            // (Step S12c: continued over points on the shell, and back toward the root under the cover: HairCoverRunTakes.)
            uint2 run = uint2(0u, 0u);
            uint first = HAIR_INVALID_INDEX;
            for (pointIndex = 2u; pointIndex < pointCount; ++pointIndex)
            {
                const float3 local = HairRodPoseLocal(coverEnd, guidePoints[base + pointIndex].previousPosition);
                if (HairCoverRunTakes(instance, local))
                {
                    run = HairRodSetBit(run, pointIndex);
                    first = min(first, pointIndex);
                }
                else if (first != HAIR_INVALID_INDEX)
                {
                    break;
                }
            }
            for (pointIndex = first; first != HAIR_INVALID_INDEX && pointIndex > 2u; --pointIndex)
            {
                if (!HairCoverUnder(instance, HairRodPoseLocal(coverEnd, guidePoints[base + pointIndex - 1u].previousPosition)))
                {
                    break;
                }
                run = HairRodSetBit(run, pointIndex - 1u);
            }
            const uint2 grown = mask | run;
            if (any(grown != mask) || (instance.coverFlags & HAIR_COVER_START) != 0u)
            {
                coverMasks[coverRow] = grown;
            }
            mask = grown;
        }
        coverPins = mask & ~rig.pins;
        rig.pins |= coverPins;
    }
    // A guide whose every simulated point is pinned has nothing to solve: one substep carries its points.
    const bool coverWhole = any(coverPins != 0u) && countbits(rig.pins.x) + countbits(rig.pins.y) >= pointCount - 2u;

    // Step S11b, the broad phase (HairBroadMask): the guide's box (its points' starts and rigid ends) grown by how far its points
    // could move besides: twice the fastest point's speed and the change of velocity air and gravity can give over the frame, the
    // head turn's bulge, the margin and HAIR_SIM_BROAD_SLACK. Every collider loop below takes only the mask's colliders, and the
    // substeps and sleep only their travel. hair.sim broad_check tests the others where contacts are tested and counts those it
    // would have touched (HAIR_SIM_METRIC_BROAD_MISSES: must stay 0).
    // (The growth's scalars; the air's at the root only when the ProceduralWind field blows, and only for a guide that takes a mask.)
    const float broadSeconds = advance ? sim.stepSeconds * (float)sim.stepCount : 0.0f;
    const float broadRelax = physicalDrag ? 1.0f : saturate(instance.drag * broadSeconds);
    float colliderTravel = 0.0f;
    uint colliderMask = 0u;
    uint keptFlags = 0u;

    // Step S9, sleep: a simulated guide whose fastest point has stayed under sleepSpeed for sleepSteps steps in a row with
    // nothing to move it (its root, its colliders and its mesh field still, no global change, the grid giving it nothing,
    // no blend) takes no substeps. Its rows keep their place at rest (the loop above made the previous position the
    // position; the velocity is zeroed below), and it wakes in the first frame anything would move it, from exactly there.
    // A frame that takes no step keeps the count. A rig's guides sleep together, by wave (a free tie's members share one).
    // (Stage 4 M0: where this guide's air comes from, airSource, is taken above.)
    // Step S11d: the broad phase is taken once, for a guide that may be awake or whose colliders moved: the sleep's other
    // conditions first, then the colliders the mask keeps (their travel, turns and placements).
    const bool wasAsleep = (guideState & HAIR_GUIDE_STATE_ASLEEP) != 0u;
    bool asleep = false;
    {
        const uint sleepSteps = sim.sleepControl & HAIR_SIM_SLEEP_STEPS_MASK;
        const bool undisturbedElse = !reset && !promoted && sim.sleepSpeed > 0.0f && sleepSteps != 0u &&
            (sim.sleepControl & (HAIR_SIM_SLEEP_WAKE_ALL | HAIR_SIM_SLEEP_GUSTY)) == 0u && (instance.simFlags & HAIR_SIM_FLAG_NO_SLEEP) == 0u &&
            !airSource.procedural && // stage 4 M0: the ProceduralWind field may change in any frame
            (guideState & (HAIR_GUIDE_STATE_PROMOTING | HAIR_GUIDE_STATE_DEMOTING | HAIR_GUIDE_STATE_CHANGED)) == 0u &&
            !headPosed && dot(rootMove, rootMove) == 0.0f && dot(rootShift, rootShift) == 0.0f &&
            (coverPhase & (HAIR_COVER_EQUIP | HAIR_COVER_RELEASE)) == 0u; // step S11e: a cover's blend moves its pins
        uint quiet = (guideState & HAIR_GUIDE_STATE_QUIET_MASK) >> HAIR_GUIDE_STATE_QUIET_SHIFT;
        if (advance)
        {
            // (Stage 4 M2: and no point sees the field's air move relative to it faster than air_sleep_speed.)
            quiet = fastest < sim.sleepSpeed && gridPicSum < sim.sleepSpeed && fieldRelativeMax < sim.airSleepSpeed
                ? min(quiet + sim.stepCount, 255u) : 0u;
        }
        // Step S11e: a guide wholly pinned under a held cover has nothing that settles: it sleeps at once while nothing moves.
        quiet = coverWhole && coverPhase == HAIR_COVER_HELD ? max(quiet, sleepSteps) : quiet;
        [branch] if (!collidersStill || !(undisturbedElse && quiet >= sleepSteps))
        {
            colliderMask = HairBroadMask(solidColliders, guidePoints, base, pointCount,
                HairBroadGrow(sim, airSource, guidePoints[base].rigid, broadSeconds, broadRelax, fieldRelativeMax, fastest, collisionMargin),
                headStart, headEnd, headPosed, colliderTravel, keptFlags);
        }
        // Step S11d: in a frame its colliders were placed (the list changed, or a kept one placed by the teleport rule), every guide
        // takes every collider: a collider put into the hair pushes points out by its depth, which the growth does not bound (one
        // pushed out of a new sphere into its neighbour was a broad_check miss).
        if ((instance.simFlags & HAIR_SIM_FLAG_COLLIDERS_PLACED) != 0u || (keptFlags & HAIR_GROUP_COLLIDER_TELEPORTED) != 0u)
        {
            colliderMask = solidColliders;
        }
        // (Step S11b: the guide's colliders only; a body's or a field's turn or placement wakes only a guide that keeps it.)
        const bool undisturbed = undisturbedElse && colliderTravel == 0.0f &&
            (keptFlags & (HAIR_COLLIDER_STATE_POSED | HAIR_GROUP_COLLIDER_TELEPORTED)) == 0u;
        quiet = undisturbed ? quiet : 0u;
        asleep = undisturbed && quiet >= sleepSteps;
        if ((instance.simFlags & HAIR_SIM_FLAG_RIG) != 0u)
        {
            asleep = WaveActiveAllTrue(asleep);
        }
        guideState = (guideState & ~(HAIR_GUIDE_STATE_QUIET_MASK | HAIR_GUIDE_STATE_ASLEEP)) | (quiet << HAIR_GUIDE_STATE_QUIET_SHIFT) |
            (asleep ? HAIR_GUIDE_STATE_ASLEEP : 0u);
        guidePoints[base].guideState = guideState;
        if (asleep)
        {
            for (pointIndex = 2u; pointIndex < pointCount; ++pointIndex)
            {
                guidePoints[base + pointIndex].solverPrevious = guidePoints[base + pointIndex].position;
            }
        }
    }

    // Step S11b's check (hair.sim broad_check): the colliders left out, tested where contacts are.
    const bool broadCheck = (sim.testFlags & HAIR_SIM_TEST_BROAD_CHECK) != 0u;
    const uint unmaskedColliders = broadCheck && !asleep ? solidColliders & ~colliderMask : 0u;
    uint broadMisses = 0u;
    float broadClosest = 1.0e6f;

    // Step S11a, covered guides (docs/hair.md, "Mesh collision" and "S11a results"): a guide whose point 1 (kinematic, on the
    // root frame) ends the frame deeper than HAIR_ROD_COVER_INSIDE inside a collider (a prop resting in the scalp: a content or
    // animation error) holds the run of its points from 2 that lie inside that collider or within HAIR_ROD_COVER_BAND of its
    // surface on the root's frame, where they are (pins, `covered`): not projected out against the root, so no push-out becomes
    // velocity for the solve or the grid, and the guide can sleep. The rest of the guide is simulated as before. Decided each
    // frame from the frame's end (the colliders' ends, the held points carried there), so when the collider leaves point 1 the
    // run is free again, from where it was held. A rig's own pins end the run.
    uint2 covered = uint2(0u, 0u);
    if ((rod || fast) && !asleep && !reset && pointCount >= 3u && colliderMask != 0u)
    {
        uint cover = HAIR_INVALID_INDEX;
        for (uint pending = colliderMask; pending != 0u && cover == HAIR_INVALID_INDEX; pending &= pending - 1u)
        {
            float3 normal;
            float3 surface;
            float parameter;
            if (HairSlotGap(firstbitlow(pending), guidePoints[base + 1u].rigid, 1.0f, 0.0f, normal, surface, parameter) < -HAIR_ROD_COVER_INSIDE)
            {
                cover = firstbitlow(pending);
            }
        }
        HairBroadCheck(unmaskedColliders, guidePoints[base + 1u].rigid, 1.0f, collisionMargin, broadMisses, broadClosest);
        for (pointIndex = 2u; pointIndex < pointCount && cover != HAIR_INVALID_INDEX && !HairRodBit(rig.pins, pointIndex); ++pointIndex)
        {
            const HairGuidePoint state = guidePoints[base + pointIndex];
            float3 normal;
            float3 surface;
            float parameter;
            if (HairSlotGap(cover, HairCoverEnd(state, state.previousPosition, rootShift, headStart, headEnd, headPosed), 1.0f, collisionMargin,
                    normal, surface, parameter) > HAIR_ROD_COVER_BAND)
            {
                break;
            }
            covered = HairRodSetBit(covered, pointIndex);
        }
        rig.pins |= covered;
    }

    // Step S10b, guide contacts (hairContact.hlsl; docs/hair.md, "Guide contacts"): the contact pass's moves (a penetration
    // pushed back with the velocity kept: the previous position moves with the point) once, before the substeps; each point's
    // impulse is taken over the frame as an acceleration in the integration (contactAcceleration). A guide asleep takes
    // neither (it holds still, as a support would).
    const bool contacts = rod && advance && !asleep && !reset && !promoted && pointCount >= 3u &&
        HAIR_SIM_UNLESS_TEAM((instance.simFlags & HAIR_SIM_FLAG_CONTACTS) != 0u) && instance.contactBase != HAIR_INVALID_INDEX;
    const uint contactRow = instance.contactBase + (base - instance.guidePointBase);
    const float contactSeconds = max(sim.stepSeconds * (float)sim.stepCount, 1.0e-6f);
    if (contacts)
    {
        StructuredBuffer<int4> contactLoad = ResourceDescriptorHeap[HAIR_CONTACT_LOAD];
        for (pointIndex = 2u; pointIndex < pointCount; ++pointIndex)
        {
            const int4 moved = contactLoad[2u * (contactRow + pointIndex) + 1u];
            if (HairRodBit(rig.pins, pointIndex) || all(moved.xyz == 0))
            {
                continue;
            }
            float3 move = float3(moved.xyz) * HAIR_CONTACT_MOVE_UNIT;
            move *= min(1.0f, HAIR_CONTACT_MOVE_LIMIT / max(length(move), 1.0e-12f));
            guidePoints[base + pointIndex].position += move;
            guidePoints[base + pointIndex].solverPrevious += move;
        }
    }

    // The rod solver's frames: last frame's become the previous ones; a guide that starts, or is promoted, takes frames
    // parallel transported along where its points are.
    RWStructuredBuffer<float4> guideFrames = ResourceDescriptorHeap[HAIR_GUIDE_FRAMES];
    StructuredBuffer<HairGuideRodRest> rodRests = ResourceDescriptorHeap[HAIR_GUIDE_ROD_REST];
    const HairQuat rootRotation = HairRodRootRotation(follow);
    const HairQuat previousRootRotation = HairRodRootRotation(previousFollow);
    if (keepsFrames && pointCount >= 3u)
    {
        if (reset || promoted || (framed && (instance.simFlags & HAIR_SIM_FLAG_TIER_ENTER) != 0u))
        {
            HairRodResetFrames(guidePoints, guideFrames, guideRest, restBase, base, pointCount, rootRotation, follow.basis[2], 0u);
            HairRodResetFrames(guidePoints, guideFrames, guideRest, restBase, base, pointCount, previousRootRotation, follow.basis[2], 1u);
        }
        else
        {
            for (pointIndex = 0u; pointIndex + 1u < pointCount; ++pointIndex)
            {
                guideFrames[2u * (base + pointIndex) + 1u] = guideFrames[2u * (base + pointIndex)];
            }
        }
    }

    // When time passes there are enough substeps for how far the root goes, how far the guide's fastest point would and
    // how far the colliders go. Otherwise one substep of no length puts the kinematic points on the root and takes the
    // rest out of the colliders, which have turned with the entity where the points only moved with the root.
    const uint askedSubsteps = advance ? sim.stepCount * max(sim.substeps, 1u) : 1u;
    // (Step S10e: a guide whose last frame could not meet the guard's tolerance leaves its fastest point out: see
    // HAIR_GUIDE_STATE_FRUSTRATED.)
    const bool frustrated = rod && (guideState & HAIR_GUIDE_STATE_FRUSTRATED) != 0u;
    const float travel = advance
        ? max(max(length(rootMove), frustrated ? 0.0f : fastest * sim.stepSeconds * (float)sim.stepCount), colliderTravel) : 0.0f;
    uint substepCount = reset || pointCount < 3u || asleep ? 0u
        : coverWhole ? 1u // step S11e: a wholly pinned guide (its points are carried, nothing is solved)
        : clamp((uint)ceil(travel / HAIR_SIM_SUBSTEP_TRAVEL), askedSubsteps, max(askedSubsteps, HAIR_SIM_MAX_SUBSTEPS));
    // Step S7: the members of a free tie project together in every substep (HairProjectFreeTies): every guide of a wave that
    // holds one takes the wave's most substeps (step S17g: the fast solver's too).
    if ((rod || fast) && WaveActiveAnyTrue(rig.freeMember))
    {
        const uint most = WaveActiveMax(substepCount);
        substepCount = substepCount != 0u ? most : 0u;
    }
    // Step S7: a sliding tie's slide (how far its point has moved along the ring's axis), kept in row 0's scratch0 between
    // frames, and the axis in the world.
    float slide = rig.sliding && !reset ? guidePoints[base].scratch0 : 0.0f;
    float3 rigAxis = float3(0.0f, -1.0f, 0.0f);
    float3 clampReaction = float3(0.0f, 0.0f, 0.0f);
    float tieWorst = 0.0f;
    if (rig.tiePoint != HAIR_INVALID_INDEX && rig.tiePoint < pointCount)
    {
        const float3 restTie = guideRest[restBase + rig.tiePoint].xyz;
        rigAxis = HairSafeNormalize(HairFollowRoot(follow, restTie + rig.axis) - HairFollowRoot(follow, restTie), rigAxis);
    }
    // (Step S10a: not const; a guarded part sets these for its own length, as the loop below does.)
    float substepSeconds = advance && substepCount != 0u
        ? sim.stepSeconds * (float)sim.stepCount / (float)substepCount
        : sim.stepSeconds / (float)max(sim.substeps, 1u);
    // The drag is the groom's (GroomPhysicalMaterial::drag; step S17c: the fast solver's too, before hair.sim damping).
    const float drag = instance.drag;
    float dragShare = 1.0f - exp(-drag * substepSeconds);
    float3 gravityStep = sim.gravity * (substepSeconds * substepSeconds);
    float stretchCompliance = sim.stretchCompliance / (substepSeconds * substepSeconds);
    // The shape pull: the frame's solver's, or the fast solver's for an instance of the far tier (step S9) or one that chose it (S17b).
    const float shapeCompliance = framed ? sim.shapeCompliance : sim.fastShapeCompliance;
    // The rod solver's: how far its rest state moves rest offsets and lengths (both scale with gravity), drag along the
    // strand at half the rate across it (a thin cylinder's, by slender-body theory), the share of the root's motion
    // each substep hands the points directly, and its material.
    const float forceScale = length(sim.gravity) / 9.81f;
    float alongDragShare = 1.0f - exp(-0.5f * drag * substepSeconds);
    float carried = substepCount != 0u ? (1.0f - saturate(sim.inertiaScale)) / (float)substepCount : 0.0f;
    RWStructuredBuffer<float4> simScratch = ResourceDescriptorHeap[HAIR_SIM_SCRATCH];
    HairRodParameters rodParameters;
    rodParameters.bendCompliance = sim.rodBendCompliance > 0.0f ? sim.rodBendCompliance : instance.rodBendCompliance;
    rodParameters.twistRatio = max(instance.rodTwistRatio, 1.0e-3f);
    rodParameters.inverseStepSquared = 1.0f / (substepSeconds * substepSeconds);
    rodParameters.substepSeconds = substepSeconds;
    rodParameters.forceScale = (sim.testFlags & HAIR_SIM_TEST_PLAIN_REST) != 0u ? 0.0f : forceScale; // 0: no sag-free rest state
    rodParameters.scale = scale;
    rodParameters.margin = collisionMargin;
    // Step S6: the guide's own friction, the instance's times its rows' factor (HairGuideRodRest::friction, 0 meaning 1).
    const float frictionFactor = rodRests[restRow].friction > 0.0f ? rodRests[restRow].friction : 1.0f;
    const float staticFriction = instance.staticFriction * frictionFactor;
    const float kineticFriction = instance.kineticFriction * frictionFactor;
    rodParameters.staticFriction = staticFriction;
    rodParameters.kineticFriction = kineticFriction;
    // Static friction in the solve as well as after it: hair.sim rod_stick, off by default (HAIR_SIM_TEST_NO_STICK set: step S1's
    // friction after the solve only; docs/hair.md, "The rod solver").
    const bool stick = (sim.testFlags & HAIR_SIM_TEST_NO_STICK) == 0u;
    // Friction through the solve and the stretch passes (step S4e, hair.sim rod_friction_solve; with rod_stick).
    const bool frictionSolve = rod && stick && (sim.testFlags & HAIR_SIM_TEST_FRICTION_SOLVE) != 0u;
    rodParameters.frictionSolve = frictionSolve ? 1.0f : 0.0f;
    rodParameters.materialLength = restChords * scale / (float)max(pointCount - 1u, 1u);
    uint frictionSlides = 0u;
    uint stretchReleases = 0u;
    uint frictionOvershoots = 0u;
    // The trace's meta rows (step S4c; HAIR_SIM_TRACE_META in HairRuntimeGPUTypes.h): what a CPU replay needs to rebuild the
    // guide without its groom, as the trace starts.
    if (tracing && rod && traceCursor == 0u && substepCount != 0u)
    {
        HairTraceStore(simTrace, HAIR_SIM_TRACE_META, float4(rodParameters.bendCompliance, rodParameters.twistRatio, rodParameters.forceScale, scale));
        HairTraceStore(simTrace, HAIR_SIM_TRACE_META + 1u, float4(sim.collisionMargin, staticFriction, kineticFriction, drag));
        HairTraceStore(simTrace, HAIR_SIM_TRACE_META + 2u, float4(sim.shapeCompliance, asfloat(sim.testFlags), sim.maxSpeed, sim.inertiaScale));
        HairTraceStore(simTrace, HAIR_SIM_TRACE_META + 3u, float4(sim.gravity, substepSeconds));
        HairTraceStore(simTrace, HAIR_SIM_TRACE_META + 4u, float4(rootRotation.v, rootRotation.w));
        HairTraceStore(simTrace, HAIR_SIM_TRACE_META + 5u, float4(follow.basis[2], asfloat(min(colliderCount, HAIR_SIM_TRACE_COLLIDERS))));
        for (colliderIndex = 0u; colliderIndex < HAIR_SIM_TRACE_COLLIDERS; ++colliderIndex)
        {
            const uint row = HAIR_SIM_TRACE_META + HAIR_SIM_TRACE_META_COLLIDERS + 2u * colliderIndex;
            HairColliderMotion collider = (HairColliderMotion)0;
            if (colliderIndex < colliderCount)
            {
                collider = HairColliderOf(colliderIndex);
            }
            const uint frame = collider.kind == HAIR_COLLIDER_KIND_FIELD ? 2u : (HairGroupColliderFlags(colliderIndex) & HAIR_GROUP_COLLIDER_OWN) != 0u ? 0u : 1u;
            HairTraceStore(simTrace, row, float4(collider.a1, collider.radius));
            HairTraceStore(simTrace, row + 1u, float4(collider.b1, asfloat(frame)));
        }
        for (pointIndex = 0u; pointIndex < pointCount; ++pointIndex)
        {
            const uint row = HAIR_SIM_TRACE_META + HAIR_SIM_TRACE_META_POINTS + 3u * pointIndex;
            const HairGuideRodRest rest = rodRests[restRow + pointIndex];
            HairTraceStore(simTrace, row, float4(guideRest[restBase + pointIndex].xyz, rest.stiffness));
            HairTraceStore(simTrace, row + 1u, float4(rest.bend, rest.tension));
            HairTraceStore(simTrace, row + 2u, float4(guidePoints[base + pointIndex].rigid, rest.twist));
        }
        simTrace[7] = HAIR_SIM_TRACE_HEADER_ROWS | (HAIR_SIM_TRACE_POINT_ROWS << 16u); // step S10a: the point rows above the header's
    }
    // The cosserat solver's: k~_bt (EI over rho A) from the bend compliance at 1 cm, its rest state for this frame, and
    // a velocity history that starts empty with the guide.
    const float cosseratBend = 1.0e-8f / max(rodParameters.bendCompliance, 1.0e-20f);
    if (cosserat && pointCount >= 3u && substepCount != 0u)
    {
        HairCosseratPrepareRest(simScratch, guideRest, restBase, base, pointCount, scale, forceScale, cosseratBend, sim.cosseratStretchRatio,
            (sim.cosseratFlags & HAIR_COSSERAT_FLAG_SAG_FREE) != 0u, follow.basis[2]);
    }
    if (cosserat && (reset || promoted || (instance.simFlags & HAIR_SIM_FLAG_SCRATCH_MOVED) != 0u))
    {
        for (pointIndex = 0u; pointIndex < pointCount; ++pointIndex)
        {
            simScratch[HairCosseratSlot(base + pointIndex, HAIR_COSSERAT_SCRATCH_VELOCITY)] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        }
    }
    uint clampedPoints = 0u;
    // Points a collider passed through (hair.sim count_tunnels), counted where it would happen: the rod solver's first
    // projection of a substep, which takes the colliders from their last substep's pose to this one's.
    const bool countTunnels = (sim.testFlags & HAIR_SIM_TEST_COUNT_TUNNELS) != 0u && advance;
    // Step S12c (hair.sim rod_segment_contact): segment contact against capsules (HairRodSegmentContacts), and the segments it pushed.
    const bool segmentContact = rod && (sim.testFlags & HAIR_SIM_TEST_SEGMENT_CONTACT) != 0u;
    uint segmentContacts = 0u;
    uint tunnels = 0u;
    uint contactReleases = 0u;
    uint contactResolves = 0u;
    uint contactAdmissions = 0u;
    float solvePenetration = 0.0f; // deepest a point ended a substep's last solve inside a collider (the first projection after it)
    uint twistIterations = 0u;
    float twistResidual = 0.0f;
    // Step S12b (measurement): the guide's serial work this frame (the pass runs at its slowest guide): solves, stretch passes,
    // the bound's strain sweeps, the frames' energy sweeps, and sweeps over its points of every kind (HAIR_SIM_METRIC_WORK_*).
    uint workSolves = 0u;
    uint workPasses = 0u;
    uint workBound = 0u;
    uint workEnergy = 0u;
    uint workSweeps = 0u;
    // Step S4d: the largest |strain| at any substep's end; stretch passes that raised the largest strain (with the bound or
    // the refinement's test), of them those the bound took shorter or left out; whether the frame refined.
    float substepStrainMax = 0.0f;
    uint stretchRaised = 0u;
    uint stretchShortened = 0u;
    uint stretchDiscarded = 0u;
    bool raisedThisFrame = false;
    const bool stretchBound = rod; // step S4d's bounded stretch correction: always, since step S4e
    // Whether a stretch pass measures the strain before and after itself: the bound.
    const bool stretchMeasure = stretchBound;
    // Step S10a, the guarded substep (hair.sim rod_guarded; HAIR_ROD_GUARD_* in HairRodShared.h has the scheme): the rod's,
    // in a frame that advances, and not for a wave holding a free tie (its members project together every substep, so they
    // take the same substeps). The frame is tickTotal ticks; a part is `ticks` of them starting at `tick`. Before each part
    // the guide's state is kept in its scratch rows (HairRodGuardSave), and a part taken back restores it.
    const bool guarded = rod && advance && substepCount != 0u && (sim.testFlags & HAIR_SIM_TEST_GUARDED) != 0u && !WaveActiveAnyTrue(rig.freeMember);
    const uint tickTotal = substepCount * HAIR_ROD_GUARD_TICKS;
    const float guardFrameSeconds = sim.stepSeconds * (float)sim.stepCount;
    uint tick = 0u;
    uint ticks = HAIR_ROD_GUARD_TICKS;
    float slideSaved = slide;
    float airTakenSaved = 0.0f;
    uint guardSubsteps = 0u;
    uint guardSplits = 0u;
    uint guardRetries = 0u;
    uint guardExtraPasses = 0u;
    uint guardCapped = 0u;
    bool guardFutile = false; // step S10e: a part of this frame started inside a collider (HairRodGuardMayHalve)
    bool guardSqueezed = false; // step S11a: ... or with a point squeezed between two (a measure)
#undef HAIR_SIM_UNLESS_TEAM
